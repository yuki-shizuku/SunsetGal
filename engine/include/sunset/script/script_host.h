#pragma once

#include <memory>
#include <string>
#include <vector>

namespace sunset {

// A single call/return frame (Phase B2). `call(name)` pushes a frame recording
// where execution should resume after the called routine `return`s; the resume
// point is the interaction step just after the `call` yield, together with the
// choice path prefix in effect at the call site so replay can reconstruct the
// exact branch taken.
struct CallFrame {
    int                resume_step    = 0;  // 1-based step to resume at
    std::vector<int>   resume_choices;       // choice_path_ prefix at call time
};

// Snapshot of one named character slot, handed to the renderer. `path` is the
// current (animation-aware) image; the vector is returned sorted by `z` so the
// runtime draws back-to-front.
struct CharSpriteView {
    std::string name;
    std::string path;     // current image path (animation-aware)
    float x = 0.06f;      // 0..1 horizontal position (left edge fraction)
    float y = 0.0f;       // 0..1 vertical raise (0 = bottom-aligned)
    float h = 0.72f;      // 0..1 height fraction of the screen
    float scale = 1.0f;
    float tint_r = 1.0f, tint_g = 1.0f, tint_b = 1.0f, tint_a = 1.0f;
    int  z = 0;
    bool visible = false;
};

// Embedded Python 3.10+ scripting host (Phase 3).
//
// Script contract: the entry file must define a generator function `main()`.
// The engine drives it with `.send(None)`; every `yield` must hand back one of
// the interaction objects produced by `sg.say(...)` / `sg.menu(...)`, which
// pause the script until `advance()` is called (optionally with a menu choice).
// `sg.background()` / `sg.show()` / `sg.log()` take effect immediately and the
// scene getters below expose the current state to the renderer.
//
// New interaction types (Phase 6):
//   sg.wait(secs)         → ("wait", secs)
//   sg.fade_out(secs, r,  → ("fade_out", secs, r, g, b)
//                g, b)
//   sg.fade_in(secs)      → ("fade_in", secs)
//   sg.shake(secs, inten) → ("shake", secs, intensity)
//
// Control flow (Phase B):
//   sg.label(name)  → ("label", name)   no-op marker; the engine records it
//   sg.jump(name)   → ("jump", name)    restart + fast-forward to the label
//   sg.choice(...)  → alias for sg.menu(...)
//
// Audio commands are queued via sg.* and dequeued by the runtime each frame.

// Opaque state for the script host. Defined in script_host.cpp; kept at
// namespace scope (not nested) so the sg.* C API functions can reach it.
struct ScriptHostImpl;

class ScriptHost {
public:
    ScriptHost();
    ~ScriptHost();

    ScriptHost(const ScriptHost&) = delete;
    ScriptHost& operator=(const ScriptHost&) = delete;

    bool init();
    void shutdown();

    // Load and start executing a Python entry script (finds `main()`).
    bool load_file(const std::string& path);

    // Packaging model: import the story entry function `main()` from `module`
    // (e.g. "script.main") inside a compiled `game.pyd` zipimport archive at
    // `pyd_path`. The archive must already be a valid .pyd (zip) on disk; the
    // engine never executes project Python during packaging — only at runtime.
    // `reload()`/`jump()`/`replay_to()` re-dispatch to this loader.
    bool load_from_package(const std::string& pyd_path,
                           const std::string& module);

    // Called once per logic tick (~60 Hz). Drives the generator while no
    // interaction is waiting.
    void tick(double dt_seconds);

    // Re-evaluate the most recent script (hot-reload tooling).
    bool reload();

    // ---- Phase 3: script-driven scene ------------------------------------
    // Advance past a waiting interaction. `menu_choice` is sent back into the
    // generator as the value of the `yield` expression when a menu was shown.
    bool advance(int menu_choice = -1);

    bool    interaction_waiting() const;  // a say/menu is on screen
    bool    finished() const;             // script ran to completion
    std::string last_error() const;

    // Scene state written by sg.* calls (UTF-8).
    const std::string& background() const;
    const std::string& character() const;
    float character_x() const;   // 0..1 fraction of screen width
    float character_h() const;   // 0..1 fraction of screen height

    // ---- Phase 6: multi-character layered scene -------------------------
    // All visible character slots, sorted by `z` ascending (back-to-front).
    std::vector<CharSpriteView> characters() const;
    const std::string& speaker() const;
    const std::string& line() const;

    bool menu_active() const;
    const std::string& menu_prompt() const;
    const std::vector<std::string>& menu_choices() const;
    int  menu_cursor() const;
    void set_menu_cursor(int i);

    // ---- Phase 6: enriched API state -------------------------------------

    // Audio command queue (consumed by the runtime main loop).
    // Returns the pending command and clears it.
    std::string pop_bgm_command();        // "play:/path" / "stop" / ""
    std::string pop_sfx_command();        // "play:/path" / ""
    std::string pop_voice_command();      // "play:/path" / "" (Phase G3 voice)
    float       bgm_volume() const;       // 0.0..1.0
    float       sfx_volume() const;       // 0.0..1.0
    float       master_volume() const;
    // P2: BGM fade-out request (sg.bgm_fade()). Returns "out" / "" and clears
    // the command; bgm_fade_secs() reports the requested duration.
    std::string pop_bgm_fade_command();
    float       bgm_fade_secs() const;
    // P2: BGM crossfade request (sg.bgm_crossfade()). Returns "xfade:/path" / ""
    // and clears the command; bgm_xfade_secs()/bgm_xfade_vol() report params.
    std::string pop_bgm_xfade_command();
    float       bgm_xfade_secs() const;
    float       bgm_xfade_vol() const;

    // Timer-based interaction state.
    double wait_remaining() const;        // seconds left for a "wait" interaction
    bool   wait_active() const;

    // Screen effects.
    float  fade_alpha() const;           // 0.0 = transparent, 1.0 = opaque
    float  fade_r() const;
    float  fade_g() const;
    float  fade_b() const;
    bool        fade_crossfade() const;     // true while a crossfade transition is active
    bool        fade_active() const;        // true while any fade/transition is playing
    float       fade_progress() const;      // 0..1 progress of an active fade/transition
    const std::string& fade_prev_bg() const;  // bg shown at t=0 of a crossfade
    const std::string& fade_new_bg() const;   // bg shown at t=1 of a crossfade
    // Headless/test hook: start a true crossfade from `from` to `to` over `dur`
    // seconds (old fades out while new fades in; no black). Commits `to` as the
    // active background when the transition completes. Does not pause the
    // generator, so the runtime tick advances it on its own.
    void        start_crossfade(const std::string& from, const std::string& to,
                                double dur);
    float  shake_offset_x() const;
    float  shake_offset_y() const;

    // Text speed (chars/second, 0 = instant).
    float  text_speed() const;

    // ---- Phase 10: save / load (replay-based) ----------------------------
    // Monotonic 1-based index of the interaction the player is currently
    // looking at; bumped every time step_generator yields a pausing
    // interaction (say / menu / wait / fade / shake / transition).
    int step_index() const;
    // The sequence of menu choices made so far (one entry per menu reached).
    const std::vector<int>& choice_path() const;
    // Record a menu choice made during normal play (for later save / load).
    void record_choice(int c);
    // Absolute path of the currently loaded script entry file.
    const std::string& script_path() const;
    // Set the master volume (0.0..1.0) used when audio is played.
    void set_master_volume(float v);
    // Reload the script from the top and fast-forward to `target_step`,
    // feeding the recorded `choices` at each menu encountered. Returns true
    // if the target interaction was reached (or the script finished first).
    // Robust for generator-based scripts: we never pickle the live generator,
    // we replay it deterministically from the recorded choice path.
    bool replay_to(int target_step, const std::vector<int>& choices);

    // ---- Phase G2: player read flags --------------------------------------
    // Monotonic steps the player has actually *seen*. A step is marked read
    // only when it is reached during normal play (advance()); replay_to() /
    // jump() / call() fast-forwards never mark — the player did not watch
    // those lines, and marking them would let skip mode race through
    // brand-new content right after a save/load or rollback.
    bool is_read(int step) const;
    size_t read_count() const;
    // Sorted snapshot of every read step (for persistence).
    std::vector<int> read_steps() const;
    // Restore persisted read flags (replaces the current set).
    void set_read_steps(const std::vector<int>& steps);

    // ---- Phase G3: script variables ---------------------------------------
    // Author-facing variable table (string -> int64). Written by
    // `yield sg.set_var(name, value)` and by `sg.menu(..., var=name)` (the
    // selected choice index is auto-recorded). Read synchronously from the
    // author script via `sg.get_var(name)` — so conditional branches are just
    // plain Python: `if sg.get_var("route") == 1: yield sg.jump("good")`.
    // Because replay_to() re-runs the script from the top, every set_var on
    // the recorded path is re-executed and the table is rebuilt determinis-
    // tically — save files therefore do NOT need to persist variables.
    long get_var(const std::string& name) const;                 // 0 if unset
    void set_var(const std::string& name, long value);           // external set
    std::vector<std::pair<std::string, long>> vars() const;      // inspection

    // ---- Window size (pushed by the runtime) ------------------------------
    // The runtime calls set_window_size() on init and on every frame (so
    // resize is reflected). `sg.get_window_size()` reads from these fields
    // instead of returning a hard-coded fallback. Default 1280x720 keeps
    // any pre-init script query (e.g. inside a generator's first yield)
    // returning a sensible value.
    void set_window_size(int w, int h);
    int  window_width()  const;  // 1280 until set
    int  window_height() const;

    // ---- Phase B: label / jump control flow -------------------------------
    // Jump to a named label defined in the script via `yield sg.label(name)`.
    // Implemented by restarting the generator and fast-forwarding to the label
    // (deterministic replay), so no live-generator pickling is needed. Returns
    // true if the label was reached (or the script finished first).
    bool jump(const std::string& label);

    // ---- Phase B2: call / return subroutines ------------------------------
    // `sg.call(name)` pushes a return frame and transfers control to the named
    // label (restart + fast-forward, like jump). `sg.ret()` (alias
    // `sg.return_()`) pops the frame and resumes just after the call site.
    // The call stack is part of the replay state, so save/load reconstructs it.
    const std::vector<CallFrame>& call_stack() const;
    void set_call_stack(const std::vector<CallFrame>& frames);

    // ---- Phase 7: enhanced API state --------------------------------------

    // Font command queue: "path|size_px" or "".
    std::string pop_font_command();

    // Window title command queue: new title or "".
    std::string pop_window_title_command();

    // Background color set via sg.set_background_color().
    float bg_color_r() const;
    float bg_color_g() const;
    float bg_color_b() const;

    // Screenshot request: returns the path (cleared after read).
    std::string pop_screenshot_path();

    // Auto-advance delay in ms (0 = disabled).
    int auto_advance_ms() const;

    // Character position override (set via sg.set_character_pos()).
    // Returns true if an override is active.
    bool char_pos_active() const;
    float char_pos_x() const;
    float char_pos_y() const;
    float char_pos_h() const;

    // ---- Video playback (OP/ED) -------------------------------------------
    // Video command queue: "play:/path" / "stop" / "".
    std::string pop_video_command();
    // True while a video is being decoded by the runtime.
    bool video_playing() const;
    // Called by the runtime when the video reaches end-of-stream, so the
    // script generator can advance past the "play_video" yield.
    void set_video_ended();

    // ---- CG Gallery / Music Room commands ---------------------------------
    // Returns "register:label|path" / "unlock:label" / "" and clears the cmd.
    std::string pop_cg_command();
    // Voice Gallery command (sg.voice_register / sg.voice_unlock).
    std::string pop_voice_gallery_command();

    // ---- Image layer commands ----------------------------------------------
    // Returns "show:name|path|x|y|w|h|z" / "remove:name" / "clear" / "".
    std::string pop_image_command();

    // ---- Background animation commands -------------------------------------
    // Returns "pan:x|y|dur" / "zoom:scale|dur" / "".
    std::string pop_bg_anim_command();

    // ---- Screen filter commands --------------------------------------------
    // Returns "filter:type|intensity" / "".
    std::string pop_filter_command();

    // ---- Notification commands ---------------------------------------------
    // Returns "notify:text|duration" / "".
    std::string pop_notify_command();

    // ---- Visited label tracking (synchronous, no queue) --------------------
    // True if the label was reached during normal play (not replay).
    bool is_label_visited(const std::string& label) const;
    // Number of times the label was reached during normal play.
    int  label_visit_count(const std::string& label) const;

private:
    std::unique_ptr<ScriptHostImpl> impl_;
};

}  // namespace sunset