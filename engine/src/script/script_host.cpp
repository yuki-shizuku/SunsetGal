// script_host.cpp — Phase 3: embedded CPython scripting host.
//
// Registers a `sg` module (background/show/say/menu/end/log) and drives the
// script's generator `main()` via .send(). Interaction objects yielded by
// sg.say()/sg.menu() pause the script until ScriptHost::advance() resumes it.
// All Python calls happen on the main thread, which owns the GIL after
// Py_Initialize(), so no extra locking is needed.
//
// Phase 6: enriched sg.* API — audio control, hide, wait, fade, shake,
// text speed, random utilities.

#include "sunset/script/script_host.h"
#include "sunset/script/template_io.h"

#include <set>
#include <map>
#include <algorithm>

#include <Python.h>

#include <spdlog/spdlog.h>

#ifdef _WIN32
#include <windows.h>
#endif

#include <filesystem>
#include <fstream>
#include <sstream>
#include <cstdlib>

namespace sunset {

namespace fs = std::filesystem;

namespace {

// Python APIs expect filenames in UTF-8: Py_CompileString decodes its
// `filename` argument with PyUnicode_DecodeFSDefault (UTF-8 on Windows),
// and PyUnicode_FromString assumes UTF-8. On a GBK console the paths this
// host receives are ANSI bytes, so convert before handing them to Python.
std::string ansi_to_utf8(const std::string& s) {
#ifdef _WIN32
    if (s.empty()) return s;
    const int wn = MultiByteToWideChar(CP_ACP, 0, s.data(),
                                       static_cast<int>(s.size()), nullptr, 0);
    if (wn <= 0) return s;
    std::wstring w(static_cast<size_t>(wn), L'\0');
    MultiByteToWideChar(CP_ACP, 0, s.data(), static_cast<int>(s.size()), w.data(), wn);
    const int un = WideCharToMultiByte(CP_UTF8, 0, w.data(), wn,
                                       nullptr, 0, nullptr, nullptr);
    if (un <= 0) return s;
    std::string out(static_cast<size_t>(un), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), wn, out.data(), un, nullptr, nullptr);
    return out;
#else
    return s;  // POSIX paths are already UTF-8
#endif
}

}  // namespace

// One named character slot. The script drives these via sg.show()/sg.char()
// etc.; the renderer reads them through ScriptHost::characters() (sorted by z).
struct CharSprite {
    std::string path;          // current image (animation-aware)
    float x = 0.06f, y = 0.0f, h = 0.72f;
    float scale = 1.0f;
    float tint_r = 1.0f, tint_g = 1.0f, tint_b = 1.0f, tint_a = 1.0f;
    int z = 0;
    std::vector<std::string> frames;   // animation frame image paths
    float anim_fps = 0.0f;
    bool anim_loop = true;
    double anim_t = 0.0;
    int anim_idx = 0;
    bool anim_active = false;
};

struct ScriptHostImpl {
    PyObject* main_gen   = nullptr;  // generator returned by main()
    bool      waiting    = false;
    bool      finished   = false;
    std::string last_err;
    std::string script_path;

    // Scene state written by sg.* calls.
    std::string bg, ch;
    std::map<std::string, CharSprite> chars_;   // Phase 6: named character slots
    float ch_x = 0.06f;
    float ch_h = 0.72f;
    std::string speaker, line;
    std::string prompt;
    std::vector<std::string> choices;
    bool menu_flag = false;
    int  cursor    = 0;

    // ---- Phase 6: enriched API state -------------------------------------

    // Audio command queue (single-entry, consumed by runtime each frame).
    std::string bgm_cmd;       // "play:/path" / "stop" / ""
    float       bgm_cmd_vol = 1.0f;
    std::string sfx_cmd;       // "play:/path" / ""
    float       sfx_cmd_vol = 1.0f;
    std::string voice_cmd;     // "play:/path" / ""  (Phase G3: character voice)
    float       master_vol = 1.0f;

    // Voice Gallery command (sg.voice_register / sg.voice_unlock).
    std::string voice_gallery_cmd;  // "register:label|path" / "unlock:label" / ""

    // P2: BGM fade-out request (sg.bgm_fade()). "out" = fade current BGM to
    // silence over bgm_fade_secs then stop it; "" = no request pending.
    std::string bgm_fade_cmd;
    float       bgm_fade_secs = 1.0f;

    // P2: BGM crossfade request (sg.bgm_crossfade()). "xfade:/path" = smoothly
    // fade the current BGM out while the new path fades in over bgm_xfade_secs;
    // the runtime keeps the old handle playing during the sweep, then stops it.
    // When no BGM is playing the runtime falls back to an immediate (no-sweep)
    // play. "" = no request pending.
    std::string bgm_xfade_cmd;
    float       bgm_xfade_secs = 1.0f;
    float       bgm_xfade_vol  = 1.0f;

    // Phase: scene templates (multi-music / multi-scene / multi-character).
    // When a template is applied, its music list is remembered so the author
    // can crossfade between tracks via sg.template_music()/sg.template_next_music().
    TemplateData  active_template_;
    std::vector<TemplateMusic> template_music_;
    int           template_music_idx_ = 0;
    std::string   active_bgm_path_;   // current BGM path (for save_template capture)

    // Timer-based interaction.
    double wait_timer  = 0.0;   // seconds remaining
    bool   wait_flag   = false;

    // Screen effects.
    float fade_alpha   = 0.0f;  // 0 = transparent, 1 = opaque
    float fade_r       = 0.0f;
    float fade_g       = 0.0f;
    float fade_b       = 0.0f;
    double fade_timer  = 0.0;
    double fade_dur    = 0.0;
    bool   fade_active = false;
    bool   fade_fade_in = false;  // true = fading in (alpha->0), false = fading out (alpha->1)
    bool   fade_crossfade = false;  // true = crossfade old->new bg (no solid black)
    std::string fade_prev_bg;       // bg displayed at t=0 of a crossfade
    std::string fade_new_bg;        // bg displayed at t=1 (committed at completion)

    double shake_timer = 0.0;
    double shake_dur   = 0.0;
    float  shake_intensity = 0.0f;
    bool   shake_active = false;
    float  shake_off_x = 0.0f;
    float  shake_off_y = 0.0f;

    // Text speed.
    float  text_speed = 0.0f;  // 0 = instant

    // ---- Phase 7: enhanced API state -------------------------------------

    // Font command queue (single-entry).
    std::string font_cmd;       // "path|size_px" or ""
    float       font_cmd_size = 26.0f;

    // Window title command queue.
    std::string window_title_cmd;  // new title or ""

    // Background color.
    float bg_r = 0.02f;
    float bg_g = 0.03f;
    float bg_b = 0.06f;

    // Window dimensions (pushed by the runtime each frame; default 1280x720).
    int window_w = 1280;
    int window_h = 720;

    // Screenshot request.
    std::string screenshot_cmd;  // path or ""

    // Auto-advance.
    int auto_adv_ms = 0;  // 0 = disabled

    // Character position override.
    bool   char_override = false;
    float  char_ox = 0.0f;
    float  char_oy = 0.0f;
    float  char_oh = 0.0f;

    // ---- Phase 10: save / load (replay) state ----------------------------
    int  step_index_ = 0;             // current interaction index (1-based)
    std::vector<int> choice_path_;     // menu choices made so far

    // ---- label / jump control flow (Phase B) ----------------------------
    std::string jump_target_;   // non-empty while fast-forwarding to a label
    bool        replaying_ = false;  // true while replay_to() fast-forwards

    // ---- call / return subroutines (Phase B2) ---------------------------
    std::vector<CallFrame> call_stack_;  // LIFO return addresses
    bool        preserve_call_stack_ = false;  // keep stack across internal restarts

    // ---- packaging model (Phase F): load source -------------------------
    bool        from_package_ = false;  // true when loaded from a game.pyd
    std::string pkg_path_;     // path to the compiled game.pyd container
    std::string pkg_module_;   // module imported for the entry (e.g. "script.main")

    // ---- Phase G2: player read flags ------------------------------------
    std::set<int> read_steps_;  // steps actually seen during normal play

    // ---- Phase G3: script variables -------------------------------------
    std::map<std::string, long> vars_;  // author flags / route values

    // Set by a menu interaction that carries a `var=` argument; when the next
    // advance(choice) arrives with choice >= 0 the chosen index is recorded
    // into vars_[pending_menu_var] before the generator resumes.
    std::string pending_menu_var;

    // ---- Video playback (OP/ED) -------------------------------------------
    std::string video_cmd;       // "play:/path" / "stop" / ""

    // ---- Image layer commands ---------------------------------------------
    std::string image_cmd;       // "show:name|path|x|y|w|h|z" / "remove:name" / "clear" / ""

    // ---- Background animation commands ------------------------------------
    std::string bg_anim_cmd;     // "pan:x|y|dur" / "zoom:scale|dur" / ""

    // ---- Screen filter commands -------------------------------------------
    std::string filter_cmd;      // "filter:type|intensity" / ""

    // ---- Notification commands --------------------------------------------
    std::string notify_cmd;      // "notify:text|duration" / ""

    // ---- Visited label tracking -------------------------------------------
    std::set<std::string> visited_labels_;
    std::map<std::string, int>  label_visit_count_;
    bool video_playing = false;  // true while video is being decoded by the runtime
    bool video_eos = false;      // set to true by the runtime when EOS is reached

    // ---- CG Gallery / Music Room -------------------------------------------
    std::string cg_cmd;          // "register:label|path" / "unlock:label" / ""
};

namespace {

ScriptHostImpl* g_impl = nullptr;
ScriptHost*     g_host = nullptr;  // current ScriptHost instance (for sg.jump re-entry)

// Strong reference to the sg module (kept alive independently of sys.modules
// so the script globals injection below can never miss it).
PyObject* g_sg_module = nullptr;

// ---------------------------------------------------------------------------
// sg.* module functions
// ---------------------------------------------------------------------------
PyObject* sg_background(PyObject*, PyObject* args) {
    const char* path = nullptr;
    if (!PyArg_ParseTuple(args, "s", &path)) return nullptr;
    if (g_impl) g_impl->bg = path ? path : "";
    PyErr_Clear();
    Py_RETURN_NONE;
}

PyObject* sg_show(PyObject*, PyObject* args, PyObject* kw) {
    const char* path = nullptr;
    double x = 0.06, h = 0.72, scale = 1.0;
    int z = 0;
    static const char* kwlist[] = {"path", "x", "h", "scale", "z", nullptr};
    if (!PyArg_ParseTupleAndKeywords(args, kw, "s|dddi", (char**)kwlist,
                                     &path, &x, &h, &scale, &z)) {
        return nullptr;
    }
    if (g_impl) {
        auto& c = g_impl->chars_["main"];
        c.path = path ? path : "";
        c.x = static_cast<float>(x);
        c.y = 0.0f;
        c.h = static_cast<float>(h);
        c.scale = static_cast<float>(scale);
        c.z = z;
        g_impl->ch = c.path;          // mirror for legacy getters
        g_impl->ch_x = c.x;
        g_impl->ch_h = c.h;
    }
    PyErr_Clear();
    Py_RETURN_NONE;
}

PyObject* sg_say(PyObject*, PyObject* args) {
    const char* who = nullptr;
    const char* text = nullptr;
    if (!PyArg_ParseTuple(args, "ss", &who, &text)) {
        spdlog::warn("[Script] sg.say parse failed (args type '{}', size {})",
                     args ? Py_TYPE(args)->tp_name : "<null>",
                     args && PyTuple_Check(args) ? PyTuple_Size(args) : -1);
        return nullptr;
    }
    PyErr_Clear();
    return Py_BuildValue("(sss)", "say", who ? who : "", text ? text : "");
}

PyObject* sg_menu(PyObject*, PyObject* args, PyObject* kw) {
    const char* prompt = nullptr;
    PyObject* list = nullptr;
    const char* var = nullptr;  // optional: auto-record the chosen index
    static const char* kwlist[] = {"prompt", "choices", "var", nullptr};
    if (!PyArg_ParseTupleAndKeywords(args, kw, "sO|s", (char**)kwlist,
                                     &prompt, &list, &var)) {
        return nullptr;
    }
    if (!PyList_Check(list)) {
        PyErr_SetString(PyExc_TypeError, "menu choices must be a list");
        return nullptr;
    }
    const Py_ssize_t n = PyList_Size(list);
    PyObject* tup = PyTuple_New(n);
    if (!tup) return nullptr;
    for (Py_ssize_t i = 0; i < n; ++i) {
        PyObject* item = PyList_GetItem(list, i);  // borrowed
        // Keep as str object so step_generator can use PyUnicode_AsUTF8().
        Py_INCREF(item);
        PyTuple_SetItem(tup, i, item);  // steals reference
    }
    PyErr_Clear();
    return Py_BuildValue("(ssOs)", "menu", prompt ? prompt : "", tup,
                         var ? var : "");
}

// ---- Phase G3: script variables -------------------------------------------
// `yield sg.set_var(name, value)` — recorded in the engine's variable table.
// The engine handles it without pausing (like a label marker), so it neither
// creates a player-visible step nor breaks step alignment during replay.
PyObject* sg_set_var(PyObject*, PyObject* args) {
    const char* name = nullptr;
    long value = 0;
    if (!PyArg_ParseTuple(args, "sL", &name, &value)) return nullptr;
    PyErr_Clear();
    return Py_BuildValue("(ssL)", "setvar", name ? name : "", value);
}

// `sg.get_var(name)` / `sg.var(name)` — synchronous read of the table, so
// authors can write plain-Python conditionals:
//     if sg.get_var("route") == 1: yield sg.jump("good")
// During a replay the table is rebuilt by the re-executed set_var()s, so the
// branch taken is identical to the original playthrough.
PyObject* sg_get_var(PyObject*, PyObject* args) {
    const char* name = nullptr;
    if (!PyArg_ParseTuple(args, "s", &name)) return nullptr;
    PyErr_Clear();
    if (!g_impl || !name) return PyLong_FromLong(0);
    auto it = g_impl->vars_.find(name);
    return PyLong_FromLong(it != g_impl->vars_.end() ? it->second : 0);
}

// ---- Phase B: label / jump control flow -----------------------------------
// Both return a sentinel interaction object that the engine handles specially:
//   ("label", name) — a no-op marker; the engine records it and keeps stepping
//                      without pausing the script.
//   ("jump",  name) — transfers control to the named label by restarting the
//                      script and fast-forwarding to that label.
PyObject* sg_label(PyObject*, PyObject* args) {
    const char* name = nullptr;
    if (!PyArg_ParseTuple(args, "s", &name)) return nullptr;
    PyErr_Clear();
    // A label is normally a PLAIN call (`sg.label("sub")`, return value
    // discarded), not a yield — so the C++ side never sees it as an
    // interaction. When we are fast-forwarding toward an active jump/call
    // target, reaching this line IS the landing point: clear jump_target_
    // so the fast-forward loop stops right after the label instead of
    // running past it (through any trailing ret()/end()) and tripping the
    // 1<<20 safety guard with a stale waiting=false state.
    if (g_impl && name && !g_impl->jump_target_.empty() &&
        g_impl->jump_target_ == name) {
        g_impl->jump_target_.clear();
    }
    return Py_BuildValue("(ss)", "label", name ? name : "");
}

PyObject* sg_jump(PyObject*, PyObject* args) {
    const char* name = nullptr;
    if (!PyArg_ParseTuple(args, "s", &name)) return nullptr;
    PyErr_Clear();
    return Py_BuildValue("(ss)", "jump", name ? name : "");
}

// ---- Phase B2: call / return subroutines ---------------------------------
// Both yield a sentinel the engine handles specially:
//   ("call",  name) — push a return frame, then transfer to `name` (restart +
//                     fast-forward to the label), exactly like jump but with a
//                     recorded resume point.
//   ("return",)      — pop the top return frame and resume just after the
//                     matching call. `return` is a Python keyword, so the API
//                     is exposed as `sg.ret()` (with `sg.return_()` as an alias).
PyObject* sg_call(PyObject*, PyObject* args) {
    const char* name = nullptr;
    if (!PyArg_ParseTuple(args, "s", &name)) return nullptr;
    PyErr_Clear();
    return Py_BuildValue("(ss)", "call", name ? name : "");
}

PyObject* sg_ret(PyObject*, PyObject*) {
    PyErr_Clear();
    return Py_BuildValue("(s)", "return");
}

PyObject* sg_end(PyObject*, PyObject*) {
    PyErr_Clear();
    return Py_BuildValue("(s)", "end");
}

PyObject* sg_log(PyObject*, PyObject* args) {
    const char* msg = nullptr;
    if (!PyArg_ParseTuple(args, "s", &msg)) return nullptr;
    spdlog::info("[Script] {}", msg ? msg : "");
    PyErr_Clear();
    Py_RETURN_NONE;
}

// ===========================================================================
// Phase 6: enriched API
// ===========================================================================

// ---- Audio control --------------------------------------------------------

PyObject* sg_play_bgm(PyObject*, PyObject* args, PyObject* kw) {
    const char* path = nullptr;
    double vol = 1.0;
    PyObject* loop = Py_True;
    static const char* kwlist[] = {"path", "volume", "loop", nullptr};
    if (!PyArg_ParseTupleAndKeywords(args, kw, "s|dO", (char**)kwlist,
                                     &path, &vol, &loop)) {
        return nullptr;
    }
    if (g_impl && path) {
        g_impl->bgm_cmd = "play:" + std::string(path);
        g_impl->bgm_cmd_vol = static_cast<float>(vol);
        g_impl->active_bgm_path_ = path;
    }
    PyErr_Clear();
    Py_RETURN_NONE;
}

PyObject* sg_stop_bgm(PyObject*, PyObject*) {
    if (g_impl) g_impl->bgm_cmd = "stop";
    PyErr_Clear();
    Py_RETURN_NONE;
}

// P2: sg.bgm_fade(secs=1.0) — smoothly fade the currently-playing BGM to
// silence over `secs`, then stop and release it. The runtime owns the actual
// volume sweep + stop (so it can keep BGM ducking / transition sync correct).
PyObject* sg_bgm_fade(PyObject*, PyObject* args, PyObject* kw) {
    double secs = 1.0;
    static const char* kwlist[] = {"secs", nullptr};
    if (!PyArg_ParseTupleAndKeywords(args, kw, "|d", (char**)kwlist, &secs)) {
        return nullptr;
    }
    if (g_impl) {
        g_impl->bgm_fade_cmd = "out";
        g_impl->bgm_fade_secs = static_cast<float>(secs);
    }
    PyErr_Clear();
    Py_RETURN_NONE;
}

// P2: sg.bgm_fade_out(secs=1.0) — explicit alias for sg.bgm_fade().
PyObject* sg_bgm_fade_out(PyObject*, PyObject* args, PyObject* kw) {
    double secs = 1.0;
    static const char* kwlist[] = {"secs", nullptr};
    if (!PyArg_ParseTupleAndKeywords(args, kw, "|d", (char**)kwlist, &secs)) {
        return nullptr;
    }
    if (g_impl) {
        g_impl->bgm_fade_cmd = "out";
        g_impl->bgm_fade_secs = static_cast<float>(secs);
    }
    PyErr_Clear();
    Py_RETURN_NONE;
}

// P2: sg.bgm_crossfade(path, *, secs=1.0, volume=1.0) — crossfade to a new BGM.
// The runtime fades the current BGM out while the new one fades in (no hard
// cut). When no BGM is currently playing it behaves like an immediate play.
PyObject* sg_bgm_crossfade(PyObject*, PyObject* args, PyObject* kw) {
    const char* path = nullptr;
    double secs = 1.0;
    double vol = 1.0;
    static const char* kwlist[] = {"path", "secs", "volume", nullptr};
    if (!PyArg_ParseTupleAndKeywords(args, kw, "s|dd", (char**)kwlist,
                                     &path, &secs, &vol)) {
        return nullptr;
    }
    if (g_impl && path) {
        g_impl->bgm_xfade_cmd = "xfade:" + std::string(path);
        g_impl->bgm_xfade_secs = static_cast<float>(secs);
        g_impl->bgm_xfade_vol  = static_cast<float>(vol);
    }
    PyErr_Clear();
    Py_RETURN_NONE;
}

// ---------------------------------------------------------------------------
// Phase: scene templates — apply_template / template_music / template_next_music
// / save_template. Multi-music, multi-scene, multi-character snapshots.
// ---------------------------------------------------------------------------

// Push a crossfade to the given BGM track (reuses the existing xfade channel).
static void push_template_bgm(const std::string& path, float vol) {
    if (!g_impl || path.empty()) return;
    g_impl->bgm_xfade_cmd = "xfade:" + path;
    g_impl->bgm_xfade_secs = 1.0f;
    g_impl->bgm_xfade_vol  = vol;
    g_impl->active_bgm_path_ = path;
}

PyObject* sg_apply_template(PyObject*, PyObject* args, PyObject* kw) {
    const char* path = nullptr;
    const char* fmt = "auto";
    static const char* kwlist[] = {"path", "fmt", nullptr};
    if (!PyArg_ParseTupleAndKeywords(args, kw, "s|s", (char**)kwlist, &path, &fmt)) {
        return nullptr;
    }
    if (!g_impl || !path) Py_RETURN_NONE;

    auto bytes = read_file_bytes(path);
    if (bytes.empty()) {
        spdlog::warn("[Template] apply_template: cannot read '{}'", path);
        Py_RETURN_NONE;
    }

    TemplateFormat f = parse_format_name(fmt);
    if (f == TemplateFormat::Auto)
        f = detect_template_format(path, bytes);
    if (f == TemplateFormat::Encrypted) {
        bytes = template_decrypt(bytes);
        f = TemplateFormat::Binary;  // inner payload is always the binary blob
    }

    TemplateData tpl = parse_template(bytes, f);
    g_impl->active_template_ = tpl;
    g_impl->template_music_ = tpl.music;
    g_impl->template_music_idx_ = 0;

    // Apply background + characters (runtime consumes Impl::bg / chars_ each frame).
    g_impl->bg = tpl.background;
    g_impl->chars_.clear();
    for (const auto& c : tpl.characters) {
        auto& s = g_impl->chars_[c.name];
        s.path = c.path;  // sprite image comes from the template
        s.x = c.x;
        s.y = c.y;
        s.scale = c.scale;
    }

    // Apply first BGM track (crossfade from any current BGM).
    if (!tpl.music.empty()) push_template_bgm(tpl.music[0].path, tpl.music[0].volume);

    spdlog::info("[Template] applied '{}': bg='{}', {} chars, {} music tracks",
                 tpl.name, tpl.background, tpl.characters.size(), tpl.music.size());
    Py_RETURN_NONE;
}

PyObject* sg_template_music(PyObject*, PyObject* args, PyObject* kw) {
    int index = 0;
    static const char* kwlist[] = {"index", nullptr};
    if (!PyArg_ParseTupleAndKeywords(args, kw, "|i", (char**)kwlist, &index)) {
        return nullptr;
    }
    if (g_impl && !g_impl->template_music_.empty()) {
        const int n = static_cast<int>(g_impl->template_music_.size());
        if (index < 0) index = 0;
        if (index >= n) index = n - 1;
        g_impl->template_music_idx_ = index;
        const auto& m = g_impl->template_music_[index];
        push_template_bgm(m.path, m.volume);
        spdlog::info("[Template] music[{}] = '{}'", index, m.path);
    }
    Py_RETURN_NONE;
}

PyObject* sg_template_next_music(PyObject*, PyObject*) {
    if (g_impl && !g_impl->template_music_.empty()) {
        const int n = static_cast<int>(g_impl->template_music_.size());
        int idx = (g_impl->template_music_idx_ + 1) % n;
        g_impl->template_music_idx_ = idx;
        const auto& m = g_impl->template_music_[idx];
        push_template_bgm(m.path, m.volume);
        spdlog::info("[Template] next music[{}] = '{}'", idx, m.path);
    }
    Py_RETURN_NONE;
}

PyObject* sg_save_template(PyObject*, PyObject* args, PyObject* kw) {
    const char* path = nullptr;
    const char* fmt = "json";
    const char* name = nullptr;
    static const char* kwlist[] = {"path", "fmt", "name", nullptr};
    if (!PyArg_ParseTupleAndKeywords(args, kw, "s|ss", (char**)kwlist, &path, &fmt, &name)) {
        return nullptr;
    }
    if (!g_impl || !path) Py_RETURN_NONE;

    TemplateData tpl;
    tpl.name = name ? std::string(name) : g_impl->active_template_.name;
    if (tpl.name.empty()) tpl.name = "snapshot";
    tpl.background = g_impl->bg;
    for (const auto& kv : g_impl->chars_) {
        if (kv.second.path.empty()) continue;  // skip empty slots
        TemplateChar c;
        c.name = kv.first;
        c.x = kv.second.x;
        c.y = kv.second.y;
        c.scale = kv.second.scale;
        tpl.characters.push_back(c);
    }
    // Keep the active template's music list if one was applied; otherwise capture
    // the single currently-playing track.
    tpl.music = g_impl->template_music_;
    if (tpl.music.empty() && !g_impl->active_bgm_path_.empty())
        tpl.music.push_back({g_impl->active_bgm_path_, 1.0f});

    TemplateFormat f = parse_format_name(fmt);
    if (f == TemplateFormat::Auto) f = TemplateFormat::Json;  // default for save
    auto plain = serialize_template(tpl, f);
    if (f == TemplateFormat::Encrypted) plain = template_encrypt(plain);

    if (write_file_bytes(path, plain))
        spdlog::info("[Template] saved '{}' ({} chars, {} music) -> {}",
                     tpl.name, tpl.characters.size(), tpl.music.size(), path);
    else
        spdlog::warn("[Template] save_template failed: '{}'", path);
    Py_RETURN_NONE;
}

PyObject* sg_play_sfx(PyObject*, PyObject* args, PyObject* kw) {
    const char* path = nullptr;
    double vol = 1.0;
    static const char* kwlist[] = {"path", "volume", nullptr};
    if (!PyArg_ParseTupleAndKeywords(args, kw, "s|d", (char**)kwlist,
                                     &path, &vol)) {
        return nullptr;
    }
    if (g_impl && path) {
        g_impl->sfx_cmd = "play:" + std::string(path);
        g_impl->sfx_cmd_vol = static_cast<float>(vol);
    }
    PyErr_Clear();
    Py_RETURN_NONE;
}

PyObject* sg_set_volume(PyObject*, PyObject* args) {
    double vol = 1.0;
    if (!PyArg_ParseTuple(args, "d", &vol)) return nullptr;
    if (g_impl) g_impl->master_vol = static_cast<float>((std::min)(1.0, (std::max)(0.0, vol)));
    PyErr_Clear();
    Py_RETURN_NONE;
}

// Phase G3: character voice. One-shot, immediately played by the runtime via
// a dedicated voice channel (new voice replaces the previous one). A sync
// side-effect (like sg.background) so replay re-executes it identically.
PyObject* sg_voice(PyObject*, PyObject* args) {
    const char* path = nullptr;
    if (!PyArg_ParseTuple(args, "s", &path)) return nullptr;
    if (g_impl && path) g_impl->voice_cmd = "play:" + std::string(path);
    PyErr_Clear();
    Py_RETURN_NONE;
}

PyObject* sg_stop_audio(PyObject*, PyObject*) {
    if (g_impl) {
        g_impl->bgm_cmd = "stop";
        g_impl->sfx_cmd = "";
        g_impl->voice_cmd = "";
    }
    PyErr_Clear();
    Py_RETURN_NONE;
}

// ---- Character / scene (Phase 6: multi-character) -----------------------

PyObject* sg_hide(PyObject*, PyObject* args) {
    const char* name = nullptr;
    if (!PyArg_ParseTuple(args, "|s", &name)) return nullptr;
    if (g_impl) {
        std::string n = (name && *name) ? name : "main";
        g_impl->chars_.erase(n);
        if (n == "main") g_impl->ch.clear();
    }
    PyErr_Clear();
    Py_RETURN_NONE;
}

// Show / update a named character slot (multi-character scenes). If `path` is
// omitted the slot is only repositioned (a no-op if it does not yet exist).
PyObject* sg_char(PyObject*, PyObject* args, PyObject* kw) {
    const char* name = nullptr;
    const char* path = nullptr;
    if (!PyArg_ParseTuple(args, "s|s", &name, &path)) return nullptr;
    if (g_impl) {
        bool slot_exists = g_impl->chars_.count(name) > 0;
        // Documented contract: a path-less call only repositions an existing
        // slot; calling it on a non-existent slot is a no-op.
        if (!path && !slot_exists) {
            PyErr_Clear();
            Py_RETURN_NONE;
        }
        auto& c = g_impl->chars_[name];
        if (path && *path) c.path = path;
        // Only overwrite position fields explicitly supplied as keywords
        // (presence in kw == intent to change). Missing fields keep their
        // current value (or the CharSprite default for a brand-new slot).
        auto getf = [&](const char* k, float& out) {
            PyObject* v = (kw && PyDict_Check(kw)) ? PyDict_GetItemString(kw, k) : nullptr;
            if (!v) return;
            if (PyFloat_Check(v)) out = static_cast<float>(PyFloat_AsDouble(v));
            else if (PyLong_Check(v)) out = static_cast<float>(PyLong_AsLong(v));
        };
        getf("x", c.x);
        getf("y", c.y);
        getf("h", c.h);
        getf("scale", c.scale);
        PyObject* zv = (kw && PyDict_Check(kw)) ? PyDict_GetItemString(kw, "z") : nullptr;
        if (zv && PyLong_Check(zv)) c.z = static_cast<int>(PyLong_AsLong(zv));
        if (std::string(name) == "main") {   // mirror for legacy getters
            g_impl->ch = c.path;
            g_impl->ch_x = c.x;
            g_impl->ch_h = c.h;
        }
    }
    PyErr_Clear();
    Py_RETURN_NONE;
}

PyObject* sg_clear_characters(PyObject*, PyObject*) {
    if (g_impl) { g_impl->chars_.clear(); g_impl->ch.clear(); }
    PyErr_Clear();
    Py_RETURN_NONE;
}

// Reposition an existing slot; only the fields actually passed are changed.
PyObject* sg_move_character(PyObject*, PyObject* args, PyObject* kw) {
    const char* name = nullptr;
    if (!PyArg_ParseTuple(args, "s", &name)) return nullptr;
    if (g_impl) {
        auto it = g_impl->chars_.find(name);
        if (it != g_impl->chars_.end() && kw) {
            auto& c = it->second;
            auto getf = [&](const char* k, float& out) {
                PyObject* v = PyDict_GetItemString(kw, k);
                if (!v) return;
                if (PyFloat_Check(v)) out = static_cast<float>(PyFloat_AsDouble(v));
                else if (PyLong_Check(v)) out = static_cast<float>(PyLong_AsLong(v));
            };
            if (PyDict_GetItemString(kw, "x")) getf("x", c.x);
            if (PyDict_GetItemString(kw, "y")) getf("y", c.y);
            if (PyDict_GetItemString(kw, "h")) getf("h", c.h);
            if (PyDict_GetItemString(kw, "scale")) getf("scale", c.scale);
            PyObject* zv = PyDict_GetItemString(kw, "z");
            if (zv && PyLong_Check(zv)) c.z = static_cast<int>(PyLong_AsLong(zv));
            if (std::string(name) == "main") { g_impl->ch_x = c.x; g_impl->ch_h = c.h; }
        }
    }
    PyErr_Clear();
    Py_RETURN_NONE;
}

// Swap the image of an existing slot (expression change).
PyObject* sg_set_expression(PyObject*, PyObject* args) {
    const char* name = nullptr, *path = nullptr;
    if (!PyArg_ParseTuple(args, "ss", &name, &path)) return nullptr;
    if (g_impl) {
        auto it = g_impl->chars_.find(name);
        if (it != g_impl->chars_.end()) {
            it->second.path = path ? path : "";
            if (std::string(name) == "main") g_impl->ch = it->second.path;
        }
    }
    PyErr_Clear();
    Py_RETURN_NONE;
}

// Per-slot tint (0..1 RGBA). Passing all four resets to white.
PyObject* sg_set_tint(PyObject*, PyObject* args, PyObject* kw) {
    const char* name = nullptr;
    double r = 1.0, g = 1.0, b = 1.0, a = 1.0;
    static const char* kwlist[] = {"name", "r", "g", "b", "a", nullptr};
    if (!PyArg_ParseTupleAndKeywords(args, kw, "s|dddd", (char**)kwlist,
                                     &name, &r, &g, &b, &a)) {
        return nullptr;
    }
    if (g_impl) {
        auto it = g_impl->chars_.find(name);
        if (it != g_impl->chars_.end()) {
            it->second.tint_r = static_cast<float>(r);
            it->second.tint_g = static_cast<float>(g);
            it->second.tint_b = static_cast<float>(b);
            it->second.tint_a = static_cast<float>(a);
        }
    }
    PyErr_Clear();
    Py_RETURN_NONE;
}

// Loop a list of image paths as a frame animation on a slot.
PyObject* sg_anim(PyObject*, PyObject* args, PyObject* kw) {
    const char* name = nullptr;
    PyObject* frames = nullptr;
    double fps = 8.0;
    int loop = 1;
    static const char* kwlist[] = {"name", "frames", "fps", "loop", nullptr};
    if (!PyArg_ParseTupleAndKeywords(args, kw, "sO|di", (char**)kwlist,
                                     &name, &frames, &fps, &loop)) {
        return nullptr;
    }
    if (g_impl && PyList_Check(frames)) {
        auto it = g_impl->chars_.find(name);
        if (it != g_impl->chars_.end()) {
            auto& c = it->second;
            c.frames.clear();
            for (Py_ssize_t i = 0; i < PyList_Size(frames); ++i) {
                PyObject* o = PyList_GetItem(frames, i);
                if (PyUnicode_Check(o)) c.frames.push_back(PyUnicode_AsUTF8(o));
            }
            c.anim_fps = static_cast<float>(fps);
            c.anim_loop = (loop != 0);
            c.anim_t = 0.0;
            c.anim_idx = 0;
            c.anim_active = (c.frames.size() > 1);
            if (!c.frames.empty()) c.path = c.frames.front();
        }
    }
    PyErr_Clear();
    Py_RETURN_NONE;
}

PyObject* sg_stop_anim(PyObject*, PyObject* args) {
    const char* name = nullptr;
    if (!PyArg_ParseTuple(args, "s", &name)) return nullptr;
    if (g_impl) {
        auto it = g_impl->chars_.find(name);
        if (it != g_impl->chars_.end()) {
            it->second.anim_active = false;
            it->second.frames.clear();
        }
    }
    PyErr_Clear();
    Py_RETURN_NONE;
}

// ---- Timing (yield-based) -------------------------------------------------

PyObject* sg_wait(PyObject*, PyObject* args) {
    double secs = 0.0;
    if (!PyArg_ParseTuple(args, "d", &secs)) return nullptr;
    if (secs < 0.0) secs = 0.0;
    PyErr_Clear();
    return Py_BuildValue("(sd)", "wait", secs);
}

// ---- Video playback (yield-based) -----------------------------------------

PyObject* sg_play_video(PyObject*, PyObject* args) {
    const char* path = nullptr;
    if (!PyArg_ParseTuple(args, "s", &path)) return nullptr;
    if (g_impl && path) g_impl->video_cmd = "play:" + std::string(path);
    PyErr_Clear();
    return Py_BuildValue("(ss)", "play_video", path ? path : "");
}

// ---- CG Gallery (immediate, no yield) --------------------------------------

PyObject* sg_cg_register(PyObject*, PyObject* args) {
    const char* label = nullptr;
    const char* image = nullptr;
    if (!PyArg_ParseTuple(args, "ss", &label, &image)) return nullptr;
    if (g_impl && label && image)
        g_impl->cg_cmd = "register:" + std::string(label) + "|" + std::string(image);
    PyErr_Clear();
    Py_RETURN_NONE;
}

PyObject* sg_cg_unlock(PyObject*, PyObject* args) {
    const char* label = nullptr;
    if (!PyArg_ParseTuple(args, "s", &label)) return nullptr;
    if (g_impl && label)
        g_impl->cg_cmd = "unlock:" + std::string(label);
    PyErr_Clear();
    Py_RETURN_NONE;
}

// ---- Voice Gallery API -----------------------------------------------------

PyObject* sg_voice_register(PyObject*, PyObject* args) {
    const char* label = nullptr;
    const char* path = nullptr;
    if (!PyArg_ParseTuple(args, "ss", &label, &path)) return nullptr;
    if (g_impl && label && path)
        g_impl->voice_gallery_cmd = "register:" + std::string(label) + "|" + std::string(path);
    PyErr_Clear();
    Py_RETURN_NONE;
}

PyObject* sg_voice_unlock(PyObject*, PyObject* args) {
    const char* label = nullptr;
    if (!PyArg_ParseTuple(args, "s", &label)) return nullptr;
    if (g_impl && label)
        g_impl->voice_gallery_cmd = "unlock:" + std::string(label);
    PyErr_Clear();
    Py_RETURN_NONE;
}

// ---- Image layer API --------------------------------------------------------

PyObject* sg_image(PyObject*, PyObject* args, PyObject* kw) {
    const char* name = nullptr;
    const char* path = nullptr;
    double x = 0.0, y = 0.0, w = 0.0, h = 0.0;
    int z = 0;
    static const char* kwlist[] = {"name", "path", "x", "y", "w", "h", "z", nullptr};
    if (!PyArg_ParseTupleAndKeywords(args, kw, "ss|ddddi", (char**)kwlist,
                                     &name, &path, &x, &y, &w, &h, &z))
        return nullptr;
    PyErr_Clear();
    if (g_impl && name && path) {
        std::string cmd = "show:" + std::string(name) + "|" + std::string(path)
                        + "|" + std::to_string(x) + "|" + std::to_string(y)
                        + "|" + std::to_string(w) + "|" + std::to_string(h)
                        + "|" + std::to_string(z);
        g_impl->image_cmd = cmd;
    }
    Py_RETURN_NONE;
}

PyObject* sg_remove_image(PyObject*, PyObject* args) {
    const char* name = nullptr;
    if (!PyArg_ParseTuple(args, "s", &name)) return nullptr;
    PyErr_Clear();
    if (g_impl && name)
        g_impl->image_cmd = "remove:" + std::string(name);
    Py_RETURN_NONE;
}

PyObject* sg_clear_images(PyObject*, PyObject*) {
    if (g_impl) g_impl->image_cmd = "clear";
    Py_RETURN_NONE;
}

// ---- Background animation API -----------------------------------------------

PyObject* sg_bg_pan(PyObject*, PyObject* args, PyObject* kw) {
    double x = 0.0, y = 0.0, dur = 1.0;
    static const char* kwlist[] = {"x", "y", "duration", nullptr};
    if (!PyArg_ParseTupleAndKeywords(args, kw, "|ddd", (char**)kwlist, &x, &y, &dur))
        return nullptr;
    PyErr_Clear();
    if (g_impl)
        g_impl->bg_anim_cmd = "pan:" + std::to_string(x) + "|" + std::to_string(y)
                            + "|" + std::to_string(dur);
    Py_RETURN_NONE;
}

PyObject* sg_bg_zoom(PyObject*, PyObject* args, PyObject* kw) {
    double scale = 1.0, dur = 1.0;
    static const char* kwlist[] = {"scale", "duration", nullptr};
    if (!PyArg_ParseTupleAndKeywords(args, kw, "|dd", (char**)kwlist, &scale, &dur))
        return nullptr;
    PyErr_Clear();
    if (g_impl)
        g_impl->bg_anim_cmd = "zoom:" + std::to_string(scale) + "|" + std::to_string(dur);
    Py_RETURN_NONE;
}

// ---- Screen filter API ------------------------------------------------------

PyObject* sg_set_filter(PyObject*, PyObject* args, PyObject* kw) {
    const char* type = nullptr;
    double intensity = 1.0;
    static const char* kwlist[] = {"type", "intensity", nullptr};
    if (!PyArg_ParseTupleAndKeywords(args, kw, "s|d", (char**)kwlist, &type, &intensity))
        return nullptr;
    PyErr_Clear();
    if (g_impl && type)
        g_impl->filter_cmd = std::string("filter:") + type + "|" + std::to_string(intensity);
    Py_RETURN_NONE;
}

// ---- Notification API -------------------------------------------------------

PyObject* sg_notify(PyObject*, PyObject* args, PyObject* kw) {
    const char* text = nullptr;
    double duration = 2.0;
    static const char* kwlist[] = {"text", "duration", nullptr};
    if (!PyArg_ParseTupleAndKeywords(args, kw, "s|d", (char**)kwlist, &text, &duration))
        return nullptr;
    PyErr_Clear();
    if (g_impl && text)
        g_impl->notify_cmd = "notify:" + std::string(text) + "|" + std::to_string(duration);
    Py_RETURN_NONE;
}

// ---- Visited label API (synchronous, no yield needed) -----------------------

PyObject* sg_if_visited(PyObject*, PyObject* args) {
    const char* label = nullptr;
    if (!PyArg_ParseTuple(args, "s", &label)) return nullptr;
    PyErr_Clear();
    if (g_impl && label && g_impl->visited_labels_.count(label)) {
        Py_RETURN_TRUE;
    }
    Py_RETURN_FALSE;
}

PyObject* sg_visited_count(PyObject*, PyObject* args) {
    const char* label = nullptr;
    if (!PyArg_ParseTuple(args, "s", &label)) return nullptr;
    PyErr_Clear();
    int count = 0;
    if (g_impl && label) {
        auto it = g_impl->label_visit_count_.find(label);
        if (it != g_impl->label_visit_count_.end()) count = it->second;
    }
    return PyLong_FromLong(static_cast<long>(count));
}

// ---- Screen effects (yield-based) -----------------------------------------

PyObject* sg_fade_out(PyObject*, PyObject* args, PyObject* kw) {
    double secs = 0.5;
    double r = 0.0, g = 0.0, b = 0.0;
    static const char* kwlist[] = {"duration", "r", "g", "b", nullptr};
    if (!PyArg_ParseTupleAndKeywords(args, kw, "|dddd", (char**)kwlist,
                                     &secs, &r, &g, &b)) {
        return nullptr;
    }
    if (secs < 0.001) secs = 0.001;
    PyErr_Clear();
    return Py_BuildValue("(sdddd)", "fade_out", secs, r, g, b);
}

PyObject* sg_fade_in(PyObject*, PyObject* args, PyObject* kw) {
    double secs = 0.5;
    static const char* kwlist[] = {"duration", nullptr};
    if (!PyArg_ParseTupleAndKeywords(args, kw, "|d", (char**)kwlist, &secs)) {
        return nullptr;
    }
    if (secs < 0.001) secs = 0.001;
    PyErr_Clear();
    return Py_BuildValue("(sd)", "fade_in", secs);
}

PyObject* sg_shake(PyObject*, PyObject* args, PyObject* kw) {
    double secs = 0.3;
    double intensity = 5.0;
    static const char* kwlist[] = {"duration", "intensity", nullptr};
    if (!PyArg_ParseTupleAndKeywords(args, kw, "|dd", (char**)kwlist,
                                     &secs, &intensity)) {
        return nullptr;
    }
    if (secs < 0.001) secs = 0.001;
    if (intensity < 0.0) intensity = 0.0;
    PyErr_Clear();
    return Py_BuildValue("(sdd)", "shake", secs, intensity);
}

// ---- Utility --------------------------------------------------------------

PyObject* sg_set_text_speed(PyObject*, PyObject* args) {
    double speed = 0.0;
    if (!PyArg_ParseTuple(args, "d", &speed)) return nullptr;
    if (g_impl) g_impl->text_speed = static_cast<float>((std::max)(0.0, speed));
    PyErr_Clear();
    Py_RETURN_NONE;
}

PyObject* sg_random_int(PyObject*, PyObject* args) {
    int lo = 0, hi = 100;
    if (!PyArg_ParseTuple(args, "|ii", &lo, &hi)) return nullptr;
    if (lo > hi) std::swap(lo, hi);
    if (lo == hi) { PyErr_Clear(); return PyLong_FromLong(lo); }
    PyErr_Clear();
    return PyLong_FromLong(lo + std::rand() % (hi - lo + 1));
}

PyObject* sg_random_float(PyObject*, PyObject* args) {
    double lo = 0.0, hi = 1.0;
    if (!PyArg_ParseTuple(args, "|dd", &lo, &hi)) return nullptr;
    if (lo > hi) std::swap(lo, hi);
    const double val = lo + static_cast<double>(std::rand()) / RAND_MAX * (hi - lo);
    PyErr_Clear();
    return PyFloat_FromDouble(val);
}

// ---- Phase 7: enhanced API ------------------------------------------------

PyObject* sg_set_font(PyObject*, PyObject* args) {
    const char* path = nullptr;
    double size = 26.0;
    if (!PyArg_ParseTuple(args, "s|d", &path, &size)) return nullptr;
    if (g_impl && path) {
        g_impl->font_cmd = path;
        g_impl->font_cmd_size = static_cast<float>((std::max)(8.0, size));
    }
    PyErr_Clear();
    Py_RETURN_NONE;
}

PyObject* sg_set_window_title(PyObject*, PyObject* args) {
    const char* title = nullptr;
    if (!PyArg_ParseTuple(args, "s", &title)) return nullptr;
    if (g_impl && title) g_impl->window_title_cmd = title;
    PyErr_Clear();
    Py_RETURN_NONE;
}

PyObject* sg_set_background_color(PyObject*, PyObject* args) {
    double r = 0.0, g = 0.0, b = 0.0;
    if (!PyArg_ParseTuple(args, "ddd", &r, &g, &b)) return nullptr;
    if (g_impl) {
        g_impl->bg_r = static_cast<float>((std::max)(0.0, (std::min)(1.0, r)));
        g_impl->bg_g = static_cast<float>((std::max)(0.0, (std::min)(1.0, g)));
        g_impl->bg_b = static_cast<float>((std::max)(0.0, (std::min)(1.0, b)));
    }
    PyErr_Clear();
    Py_RETURN_NONE;
}

PyObject* sg_get_window_size(PyObject* /*self*/, PyObject* /*args*/) {
    // Read from the impl's window_w/window_h (pushed by the runtime). The
    // global pointer is non-null while Python is alive.
    PyErr_Clear();
    if (g_impl) return Py_BuildValue("(ii)", g_impl->window_w, g_impl->window_h);
    return Py_BuildValue("(ii)", 1280, 720);
}

PyObject* sg_set_auto_advance(PyObject*, PyObject* args) {
    int ms = 0;
    if (!PyArg_ParseTuple(args, "i", &ms)) return nullptr;
    if (g_impl) g_impl->auto_adv_ms = (std::max)(0, ms);
    PyErr_Clear();
    Py_RETURN_NONE;
}

PyObject* sg_screenshot(PyObject*, PyObject* args) {
    const char* path = nullptr;
    if (!PyArg_ParseTuple(args, "s", &path)) return nullptr;
    if (g_impl && path) g_impl->screenshot_cmd = path;
    PyErr_Clear();
    Py_RETURN_NONE;
}

PyObject* sg_get_script_path(PyObject*, PyObject* /*args*/) {
    if (g_impl) {
        PyErr_Clear();
        return PyUnicode_FromString(g_impl->script_path.c_str());
    }
    PyErr_Clear();
    Py_RETURN_NONE;
}

PyObject* sg_set_character_pos(PyObject*, PyObject* args) {
    double x = 0.0, y = 0.0, h = 0.72;
    if (!PyArg_ParseTuple(args, "ddd", &x, &y, &h)) return nullptr;
    if (g_impl) {
        auto& c = g_impl->chars_["main"];
        c.x = static_cast<float>((std::max)(0.0, (std::min)(1.0, x)));
        c.y = static_cast<float>((std::max)(0.0, (std::min)(1.0, y)));
        c.h = static_cast<float>((std::max)(0.01, (std::min)(1.0, h)));
        g_impl->char_override = true;
        g_impl->char_ox = c.x; g_impl->char_oy = c.y; g_impl->char_oh = c.h;
        g_impl->ch_x = c.x; g_impl->ch_h = c.h;
    }
    PyErr_Clear();
    Py_RETURN_NONE;
}

PyObject* sg_transition(PyObject*, PyObject* args) {
    const char* type = nullptr;
    double duration = 0.5;
    const char* target = nullptr;
    if (!PyArg_ParseTuple(args, "s|ds", &type, &duration, &target)) return nullptr;
    if (duration < 0.001) duration = 0.001;
    PyErr_Clear();
    // target (optional) is the incoming background for a true crossfade:
    //   sg.transition("crossfade", 1.0, "new.png")
    return Py_BuildValue("(ssds)", "transition", type ? type : "crossfade",
                         duration, target ? target : "");
}

PyMethodDef sg_methods[] = {
    {"background",    sg_background,    METH_VARARGS,
     "Set the background image path."},
    {"show",          (PyCFunction)sg_show, METH_VARARGS | METH_KEYWORDS,
     "Show a character sprite on the 'main' slot (path, x=0.06, h=0.72, scale=1.0, z=0)."},
    {"say",           sg_say,           METH_VARARGS,
     "Dialogue line; yield this value."},
    {"menu",          (PyCFunction)sg_menu, METH_VARARGS | METH_KEYWORDS,
     "Choice menu (prompt, choices, var=None); yield this value."},
    {"choice",        (PyCFunction)sg_menu, METH_VARARGS | METH_KEYWORDS,
     "Alias for menu()."},
    {"set_var",       sg_set_var,       METH_VARARGS,
     "Set a script variable (name, value); yield this value."},
    {"get_var",       sg_get_var,       METH_VARARGS,
     "Read a script variable (name) -> int, 0 if unset."},
    {"var",           sg_get_var,       METH_VARARGS,
     "Alias for get_var()."},
    {"label",         sg_label,         METH_VARARGS,
     "Mark a jump target (yield this)."},
    {"jump",          sg_jump,          METH_VARARGS,
     "Jump to a label (yield this)."},
    {"call",          sg_call,          METH_VARARGS,
     "Call a subroutine at a label (yield this)."},
    {"ret",           sg_ret,           METH_NOARGS,
     "Return from a called subroutine (yield this)."},
    {"return_",       sg_ret,           METH_NOARGS,
     "Alias for ret()."},
    {"end",           sg_end,           METH_NOARGS,
     "End the script."},
    {"log",           sg_log,           METH_VARARGS,
     "Log a message to the engine console."},

    // Phase 6: audio control
    {"play_bgm",      (PyCFunction)sg_play_bgm,  METH_VARARGS | METH_KEYWORDS,
     "Play background music (path, volume=1.0, loop=True)."},
    {"stop_bgm",      sg_stop_bgm,      METH_NOARGS,
     "Stop background music."},
    {"bgm_fade",      (PyCFunction)sg_bgm_fade, METH_VARARGS | METH_KEYWORDS,
     "Fade the current BGM to silence over secs (default 1.0) then stop it."},
    {"bgm_fade_out",  (PyCFunction)sg_bgm_fade_out, METH_VARARGS | METH_KEYWORDS,
     "Alias for bgm_fade(): fade the current BGM to silence over secs then stop it."},
    {"bgm_crossfade", (PyCFunction)sg_bgm_crossfade, METH_VARARGS | METH_KEYWORDS,
     "Crossfade to a new BGM (path, secs=1.0, volume=1.0): old BGM fades out while the new one fades in."},
    {"play_sfx",      (PyCFunction)sg_play_sfx,  METH_VARARGS | METH_KEYWORDS,
     "Play a sound effect (path, volume=1.0)."},

    // Phase: scene templates (multi-music / multi-scene / multi-character)
    {"apply_template",     (PyCFunction)sg_apply_template, METH_VARARGS | METH_KEYWORDS,
     "Apply a scene template (path, fmt='auto'): set background + show characters + crossfade to its first BGM track. Supports json/txt/cfg/binary/encrypted."},
    {"template_music",     (PyCFunction)sg_template_music, METH_VARARGS | METH_KEYWORDS,
     "Crossfade to music[index] of the active template (index=0)."},
    {"template_next_music", sg_template_next_music, METH_NOARGS,
     "Crossfade to the next track in the active template's music list (wraps around)."},
    {"save_template",      (PyCFunction)sg_save_template, METH_VARARGS | METH_KEYWORDS,
     "Save the current scene as a template (path, fmt='json', name=None). Formats: json/txt/cfg/binary/encrypted."},
    {"voice",         sg_voice,         METH_VARARGS,
     "Play a character voice line (path); one-shot voice channel."},
    {"play_voice",    sg_voice,         METH_VARARGS,
     "Alias for voice()."},
    {"set_volume",    sg_set_volume,    METH_VARARGS,
     "Set master volume 0.0..1.0."},
    {"stop_audio",    sg_stop_audio,    METH_NOARGS,
     "Stop all audio."},

    // Phase 6: character / scene (multi-character)
    {"char",          (PyCFunction)sg_char, METH_VARARGS | METH_KEYWORDS,
     "Show/update a named character slot (name, path=None, x=0.06, y=0.0, h=0.72, scale=1.0, z=0)."},
    {"hide",          sg_hide,          METH_VARARGS,
     "Hide a character slot (name='main')."},
    {"clear_characters", sg_clear_characters, METH_NOARGS,
     "Remove all character slots."},
    {"move_character",(PyCFunction)sg_move_character, METH_VARARGS | METH_KEYWORDS,
     "Reposition an existing slot by name (kwargs: x, y, h, scale, z)."},
    {"set_expression", sg_set_expression, METH_VARARGS,
     "Swap a slot's image (name, path) — expression change."},
    {"set_tint",      (PyCFunction)sg_set_tint, METH_VARARGS | METH_KEYWORDS,
     "Per-slot tint (name, r=1, g=1, b=1, a=1)."},
    {"anim",          (PyCFunction)sg_anim, METH_VARARGS | METH_KEYWORDS,
     "Play frames[name, [paths], fps=8, loop=True] as a frame animation."},
    {"stop_anim",     sg_stop_anim,     METH_VARARGS,
     "Stop a slot's frame animation."},

    // Phase 6: timing (yield-based)
    {"wait",          sg_wait,          METH_VARARGS,
     "Wait for N seconds (yield this value)."},

    // Phase 6: screen effects (yield-based)
    {"fade_out",      (PyCFunction)sg_fade_out, METH_VARARGS | METH_KEYWORDS,
     "Fade to color (duration=0.5, r=0, g=0, b=0). Yield this value."},
    {"fade_in",       (PyCFunction)sg_fade_in,  METH_VARARGS | METH_KEYWORDS,
     "Fade in from black (duration=0.5). Yield this value."},
    {"shake",         (PyCFunction)sg_shake,    METH_VARARGS | METH_KEYWORDS,
     "Screen shake (duration=0.3, intensity=5.0). Yield this value."},

    // Phase 6: utility
    {"set_text_speed", sg_set_text_speed, METH_VARARGS,
     "Set text speed in chars/second (0 = instant)."},
    {"random_int",    sg_random_int,    METH_VARARGS,
     "Random integer in [lo, hi] (default 0..100)."},
    {"random_float",  sg_random_float,  METH_VARARGS,
     "Random float in [lo, hi] (default 0..1)."},

    // Phase 7: enhanced API
    {"set_font",              sg_set_font,              METH_VARARGS,
     "Change font at runtime (path, size=26)."},
    {"set_window_title",      sg_set_window_title,      METH_VARARGS,
     "Set the window title (title)."},
    {"set_background_color",  sg_set_background_color,  METH_VARARGS,
     "Set background color (r, g, b in 0..1)."},
    {"get_window_size",       sg_get_window_size,       METH_NOARGS,
     "Get window dimensions (width, height)."},
    {"set_auto_advance",      sg_set_auto_advance,      METH_VARARGS,
     "Set auto-advance delay in ms (0 = disabled)."},
    {"screenshot",            sg_screenshot,            METH_VARARGS,
     "Save a screenshot to the given path."},
    {"get_script_path",       sg_get_script_path,       METH_NOARGS,
     "Get the current script file path."},
    {"set_character_pos",     sg_set_character_pos,     METH_VARARGS,
     "Set character position (x, y, h in 0..1)."},
    {"transition",            sg_transition,            METH_VARARGS,
     "Scene transition (type, duration). Yield this value."},

    // Video playback (OP/ED)
    {"play_video",    sg_play_video,    METH_VARARGS,
     "Play a video file (OP/ED). The script yields until the video ends."},

    // CG Gallery
    {"cg_register",   sg_cg_register,   METH_VARARGS,
     "Register a CG entry (label, image_path)."},
    {"cg_unlock",     sg_cg_unlock,     METH_VARARGS,
     "Unlock a CG entry (label)."},

    {"voice_register", sg_voice_register, METH_VARARGS,
     "Register a voice gallery entry (label, path)."},
    {"voice_unlock",   sg_voice_unlock,   METH_VARARGS,
     "Unlock a voice gallery entry (label)."},

    // Image layer API
    {"image",         (PyCFunction)sg_image,         METH_VARARGS | METH_KEYWORDS,
     "Show an image layer (name, path, x=0, y=0, w=0, h=0, z=0)."},
    {"remove_image",  sg_remove_image,  METH_VARARGS,
     "Remove an image layer by name."},
    {"clear_images",  sg_clear_images,  METH_NOARGS,
     "Remove all image layers."},

    // Background animation API
    {"bg_pan",        (PyCFunction)sg_bg_pan,        METH_VARARGS | METH_KEYWORDS,
     "Pan the background (x, y, duration=1.0)."},
    {"bg_zoom",       (PyCFunction)sg_bg_zoom,       METH_VARARGS | METH_KEYWORDS,
     "Zoom the background (scale, duration=1.0)."},

    // Screen filter API
    {"set_filter",    (PyCFunction)sg_set_filter,    METH_VARARGS | METH_KEYWORDS,
     "Set screen filter (type='none', intensity=1.0). Types: none, grayscale, sepia, vignette."},

    // Notification API
    {"notify",        (PyCFunction)sg_notify,        METH_VARARGS | METH_KEYWORDS,
     "Show a toast notification (text, duration=2.0)."},

    // Visited label API (synchronous)
    {"if_visited",    sg_if_visited,    METH_VARARGS,
     "Check if a label was visited during normal play (bool)."},
    {"visited_count", sg_visited_count, METH_VARARGS,
     "Number of times a label was visited (int)."},

    {nullptr, nullptr, 0, nullptr},
};

PyModuleDef sg_module_def = {
    PyModuleDef_HEAD_INIT,
    "sg",
    "SunsetGal script API (Phase 6).",
    -1,
    sg_methods,
};

}  // namespace

// ---------------------------------------------------------------------------
// ScriptHost
// ---------------------------------------------------------------------------
ScriptHost::ScriptHost() { g_host = this; }
ScriptHost::~ScriptHost() {
    if (g_host == this) g_host = nullptr;
    shutdown();
}

bool ScriptHost::init() {
    impl_ = std::make_unique<ScriptHostImpl>();

    if (!Py_IsInitialized()) {
        Py_Initialize();
    }
    if (!Py_IsInitialized()) {
        spdlog::error("[Script] Py_Initialize failed");
        return false;
    }

    PyObject* module = PyModule_Create(&sg_module_def);
    if (!module) {
        PyErr_Print();
        return false;
    }
    // Register as a top-level module in sys.modules so `import sg` and
    // PyImport_ImportModule("sg") both resolve it.
    PyObject* sys_modules = PySys_GetObject("modules");  // borrowed
    if (sys_modules) {
        PyDict_SetItemString(sys_modules, "sg", module);
    }
    g_sg_module = module;      // strong extra ref for script-globals injection
    Py_INCREF(g_sg_module);
    Py_DECREF(module);  // module stays alive via sys.modules + g_sg_module

    g_impl = impl_.get();
    spdlog::info("[Script] Python {} embedded", Py_GetVersion());
    return true;
}

void ScriptHost::shutdown() {
    if (!impl_) return;
    Py_XDECREF(impl_->main_gen);
    impl_->main_gen = nullptr;
    Py_XDECREF(g_sg_module);
    g_sg_module = nullptr;
    g_impl = nullptr;
    if (Py_IsInitialized()) {
        Py_Finalize();
    }
    impl_.reset();
}

namespace {

// Record that the generator reached a pausing interaction. During replay /
// jump / call fast-forwards (replaying_ or jump_target_ set) the player never
// actually saw the line, so it must NOT be marked read — otherwise skip mode
// would fast-forward through brand-new content right after a save/load.
inline void note_interaction(ScriptHostImpl& d) {
    d.step_index_++;
    if (!d.replaying_ && d.jump_target_.empty()) d.read_steps_.insert(d.step_index_);
}

// Drive the generator until it yields an interaction object (or ends).
void step_generator(ScriptHostImpl& d, int choice) {
    int rc = choice;
    // A choice being sent to a waiting menu: record it into the menu's var
    // slot (if any) BEFORE resuming the generator, so the auto-recorded
    // variable is identical during normal play and replay.
    if (rc >= 0 && !d.pending_menu_var.empty()) {
        d.vars_[d.pending_menu_var] = rc;
        d.pending_menu_var.clear();
    }
    for (;;) {
        PyObject* arg = (rc >= 0) ? PyLong_FromLong(rc) : Py_NewRef(Py_None);
        PyObject* res = PyObject_CallMethod(d.main_gen, "send", "O", arg);
        Py_DECREF(arg);
        rc = -1;  // subsequent iterations have no menu choice to send back

        if (!res) {
            if (PyErr_ExceptionMatches(PyExc_StopIteration)) {
                PyErr_Clear();
                d.finished = true;
                d.waiting = false;
                d.menu_flag = false;
                spdlog::info("[Script] script finished");
            } else {
                PyErr_Print();
                d.last_err = "script raised an exception";
                d.finished = true;
                d.waiting = false;
            }
            return;
        }

        // If .send() succeeded but there is a stale exception left on the thread
        // state (e.g. from the yield-from protocol in Python 3.10), clear it so
        // that subsequent sg.* calls do not trip the "returned a result with an
        // exception set" guard.
        if (PyErr_Occurred()) {
            spdlog::debug("[Script] step_generator cleared stale exception after .send()");
            PyErr_Clear();
        }

        // Expected interaction objects: ("say", who, text) / ("menu", prompt,
        // (choices...)) / ("end",) / ("wait", secs) / ("fade_out", ...) /
        // ("fade_in", secs) / ("shake", secs, intensity) / ("label", name) /
        // ("jump", name).
        if (PyTuple_Check(res) && PyTuple_Size(res) >= 1) {
            PyObject* kind_obj = PyTuple_GetItem(res, 0);
            const char* kind = PyUnicode_AsUTF8(kind_obj);
            if (kind) {
                const std::string k(kind);
                if (k == "say" && PyTuple_Size(res) >= 3) {
                    const char* who  = PyUnicode_AsUTF8(PyTuple_GetItem(res, 1));
                    const char* text = PyUnicode_AsUTF8(PyTuple_GetItem(res, 2));
                    d.speaker = who  ? who  : "";
                    d.line    = text ? text : "";
                    d.menu_flag = false;
                    note_interaction(d);
                    d.waiting = true;
                    Py_DECREF(res);
                    return;
                }
                if (k == "menu" && PyTuple_Size(res) >= 3) {
                    const char* p = PyUnicode_AsUTF8(PyTuple_GetItem(res, 1));
                    d.prompt = p ? p : "";
                    d.choices.clear();
                    PyObject* lst = PyTuple_GetItem(res, 2);
                    if (PyTuple_Check(lst)) {
                        const Py_ssize_t n = PyTuple_Size(lst);
                        for (Py_ssize_t i = 0; i < n; ++i) {
                            const char* cs = PyUnicode_AsUTF8(PyTuple_GetItem(lst, i));
                            d.choices.emplace_back(cs ? cs : "");
                        }
                    }
                    // Optional var= argument: auto-record the chosen index.
                    d.pending_menu_var.clear();
                    if (PyTuple_Size(res) >= 4) {
                        const char* var = PyUnicode_AsUTF8(PyTuple_GetItem(res, 3));
                        if (var && var[0]) d.pending_menu_var = var;
                    }
                    d.cursor = 0;
                    d.menu_flag = true;
                    note_interaction(d);
                    d.waiting = true;
                    Py_DECREF(res);
                    return;
                }
                if (k == "setvar" && PyTuple_Size(res) >= 3) {
                    // Phase G3: variable assignment — no player-visible step,
                    // keep driving the generator (like a label marker).
                    const char* name = PyUnicode_AsUTF8(PyTuple_GetItem(res, 1));
                    const long value = PyLong_AsLong(PyTuple_GetItem(res, 2));
                    if (name && name[0]) d.vars_[name] = value;
                    Py_DECREF(res);
                    continue;
                }
                if (k == "end") {
                    // During a replay / fast-forward (jump or call), `end` only
                    // terminates the *main* flow; a subroutine placed after it is
                    // still reachable via call(), so keep stepping instead of
                    // setting finished (which would abort the fast-forward before
                    // the target label is reached).
                    d.waiting = false;
                    d.menu_flag = false;
                    d.line.clear();
                    Py_DECREF(res);
                    if (d.replaying_) continue;  // keep stepping past end toward the target label
                    d.finished = true;
                    return;
                }
                // ---- Phase 6: timer-based interactions --------------------
                if (k == "wait" && PyTuple_Size(res) >= 2) {
                    const double secs = PyFloat_AsDouble(PyTuple_GetItem(res, 1));
                    d.wait_timer = (std::max)(0.0, secs);
                    d.wait_flag  = d.wait_timer > 0.0;
                    note_interaction(d);
                    d.waiting    = d.wait_flag;
                    d.menu_flag  = false;
                    Py_DECREF(res);
                    return;
                }
                if (k == "fade_out" && PyTuple_Size(res) >= 5) {
                    const double secs = PyFloat_AsDouble(PyTuple_GetItem(res, 1));
                    const double r = PyFloat_AsDouble(PyTuple_GetItem(res, 2));
                    const double g = PyFloat_AsDouble(PyTuple_GetItem(res, 3));
                    const double b = PyFloat_AsDouble(PyTuple_GetItem(res, 4));
                    d.fade_dur   = (std::max)(0.001, secs);
                    d.fade_timer = d.fade_dur;
                    d.fade_r = static_cast<float>(r);
                    d.fade_g = static_cast<float>(g);
                    d.fade_b = static_cast<float>(b);
                    d.fade_alpha = 0.0f;
                    d.fade_fade_in = false;  // fading out → alpha goes to 1
                    d.fade_active = true;
                    note_interaction(d);
                    d.waiting = true;
                    d.menu_flag = false;
                    Py_DECREF(res);
                    return;
                }
                if (k == "fade_in" && PyTuple_Size(res) >= 2) {
                    const double secs = PyFloat_AsDouble(PyTuple_GetItem(res, 1));
                    d.fade_dur   = (std::max)(0.001, secs);
                    d.fade_timer = d.fade_dur;
                    d.fade_r = 0.0f;
                    d.fade_g = 0.0f;
                    d.fade_b = 0.0f;
                    d.fade_alpha = 1.0f;
                    d.fade_fade_in = true;  // fading in → alpha goes to 0
                    d.fade_active = true;
                    note_interaction(d);
                    d.waiting = true;
                    d.menu_flag = false;
                    Py_DECREF(res);
                    return;
                }
                if (k == "shake" && PyTuple_Size(res) >= 3) {
                    const double secs = PyFloat_AsDouble(PyTuple_GetItem(res, 1));
                    const double intensity = PyFloat_AsDouble(PyTuple_GetItem(res, 2));
                    d.shake_dur   = (std::max)(0.001, secs);
                    d.shake_timer = d.shake_dur;
                    d.shake_intensity = static_cast<float>(intensity);
                    d.shake_active = true;
                    note_interaction(d);
                    d.waiting = true;
                    d.menu_flag = false;
                    Py_DECREF(res);
                    return;
                }
                // ---- Video playback (yield-based) -------------------------
                if (k == "play_video" && PyTuple_Size(res) >= 2) {
                    const char* path = PyUnicode_AsUTF8(PyTuple_GetItem(res, 1));
                    d.video_cmd = path ? ("play:" + std::string(path)) : "";
                    d.video_playing = !d.video_cmd.empty();
                    d.video_eos = false;
                    note_interaction(d);
                    d.waiting = true;
                    d.menu_flag = false;
                    Py_DECREF(res);
                    return;
                }
                // ---- Phase 7: transition (yield-based) --------------------
                if (k == "transition" && PyTuple_Size(res) >= 3) {
                    const char* ttype = PyUnicode_AsUTF8(PyTuple_GetItem(res, 1));
                    const double secs = PyFloat_AsDouble(PyTuple_GetItem(res, 2));
                    const char* target = (PyTuple_Size(res) >= 4)
                        ? PyUnicode_AsUTF8(PyTuple_GetItem(res, 3)) : nullptr;
                    const bool cross = ttype && std::strcmp(ttype, "crossfade") == 0
                                       && target && target[0] != '\0';
                    // Reuse the fade system. A crossfade with a target blends the
                    // OLD background out while the NEW one fades in (no black).
                    // Without a target it behaves like fade_to_black.
                    d.fade_dur   = (std::max)(0.001, secs);
                    d.fade_timer = d.fade_dur;
                    d.fade_r = 0.0f;
                    d.fade_g = 0.0f;
                    d.fade_b = 0.0f;
                    d.fade_alpha = 0.0f;
                    if (cross) {
                        d.fade_crossfade = true;
                        d.fade_prev_bg = d.bg;     // currently displayed bg
                        d.fade_new_bg  = target;   // incoming bg
                        d.fade_fade_in = false;
                    } else {
                        d.fade_crossfade = false;
                        d.fade_fade_in = false;   // solid fade toward black
                    }
                    d.fade_active = true;
                    note_interaction(d);
                    d.waiting = true;
                    d.menu_flag = false;
                    Py_DECREF(res);
                    return;
                }
                // ---- Phase B: label / jump control flow ------------------
                if (k == "label" && PyTuple_Size(res) >= 2) {
                    const char* name = PyUnicode_AsUTF8(PyTuple_GetItem(res, 1));
                    const std::string lname = name ? name : "";
                    if (!d.jump_target_.empty() && d.jump_target_ == lname) {
                        // Reached the active jump destination: stop fast-
                        // forwarding and land on the next real interaction after
                        // the label (drive past it).
                        d.jump_target_.clear();
                        Py_DECREF(res);
                        continue;
                    }
                    // A label is otherwise a no-op marker: keep stepping to the
                    // next interaction without pausing the script.
                    // Track visited labels during normal play (not replay).
                    if (!d.replaying_) {
                        d.visited_labels_.insert(lname);
                        d.label_visit_count_[lname]++;
                    }
                    Py_DECREF(res);
                    continue;
                }
                if (k == "jump" && PyTuple_Size(res) >= 2) {
                    const char* name = PyUnicode_AsUTF8(PyTuple_GetItem(res, 1));
                    const std::string lname = name ? name : "";
                    Py_DECREF(res);
                    if (d.jump_target_.empty() && !d.replaying_) {
                        // Fresh jump: restart the script and fast-forward to
                        // the named label (reuses the replay machinery).
                        if (g_host) g_host->jump(lname);
                        return;  // jump() ran the fast-forward synchronously; step_generator is done
                    }
                    // Replaying / fast-forwarding (a jump in progress, or a
                    // replay): redirect to the new target and keep stepping so
                    // the jump loop does not stall on it.
                    d.jump_target_ = lname;
                    continue;
                }
                // ---- Phase B2: call / return subroutines ------------------
                if (k == "call" && PyTuple_Size(res) >= 2) {
                    const char* name = PyUnicode_AsUTF8(PyTuple_GetItem(res, 1));
                    const std::string lname = name ? name : "";
                    Py_DECREF(res);
                    // LIVE call: push a resume frame, then restart + fast-
                    // forward to the label (reuses jump()). While a jump/return
                    // replay is in progress (jump_target_ set or replaying_) we
                    // are merely fast-forwarding, so skip without pushing or
                    // restarting — the stack is reconstructed by the replay.
                    if (d.jump_target_.empty() && !d.replaying_) {
                        CallFrame f;
                        f.resume_step    = d.step_index_ + 1;  // interaction after this call
                        f.resume_choices = d.choice_path_;
                        d.call_stack_.push_back(f);
                        // Keep the frame across jump()'s internal restart+reload
                        // (reset_script_state() would otherwise clear it).
                        d.preserve_call_stack_ = true;
                        if (g_host) g_host->jump(lname);
                        d.preserve_call_stack_ = false;
                        return;  // jump() ran the fast-forward synchronously; step_generator is done
                    }
                    // Replaying / fast-forwarding to a label: a call is a
                    // transparent marker. Keep stepping so the jump loop does
                    // not stall on it.
                    continue;
                }
                if (k == "return" && PyTuple_Size(res) >= 1) {
                    Py_DECREF(res);
                    // LIVE return: pop the frame and resume just after the call
                    // site by restarting + replaying to resume_step (the stack
                    // is preserved across that internal restart). During a
                    // jump/return replay we skip the pop — the replay rebuilds
                    // the call stack deterministically on its own.
                    if (g_host && d.jump_target_.empty() && !d.replaying_ && !d.call_stack_.empty()) {
                        CallFrame f = d.call_stack_.back();
                        d.call_stack_.pop_back();
                        d.preserve_call_stack_ = true;
                        const bool ok = d.from_package_
                            ? g_host->load_from_package(d.pkg_path_, d.pkg_module_)
                            : (!d.script_path.empty() && g_host->load_file(d.script_path));
                        d.preserve_call_stack_ = false;
                        if (ok && !d.finished) {
                            d.replaying_ = true;
                            int menu_i = 0, guard = 0;
                            const int guard_max = f.resume_step
                                + static_cast<int>(f.resume_choices.size()) + 32;
                            while (d.step_index_ < f.resume_step && !d.finished) {
                                if (d.menu_flag) {
                                    const int c = (menu_i < static_cast<int>(f.resume_choices.size()))
                                        ? f.resume_choices[menu_i++] : 0;
                                    d.choice_path_.push_back(c);
                                    g_host->advance(c);
                                } else {
                                    g_host->advance(-1);
                                }
                                if (++guard > guard_max) {
                                    spdlog::error("[Script] ret() guard tripped at step {}",
                                                  d.step_index_);
                                    break;
                                }
                            }
                            d.replaying_ = false;
                        }
                    }
                    return;
                }
            }
        }
        // Unknown yield value: pause without a visible interaction.
        note_interaction(d);
        d.waiting = true;
        Py_DECREF(res);
        return;
    }
}

}  // namespace

// Reset all per-load script state (shared by load_file / load_from_package).
// Keeps impl_ alive; clears the generator and flags so a fresh load starts
// from a clean slate.
void reset_script_state(ScriptHostImpl& d) {
    Py_XDECREF(d.main_gen);
    d.main_gen = nullptr;
    d.waiting = false;
    d.finished = false;
    d.last_err.clear();
    d.line.clear();
    d.menu_flag = false;
    d.chars_.clear();   // Phase 6: drop all character slots on a fresh load
    d.step_index_ = 0;
    d.choice_path_.clear();
    d.jump_target_.clear();
    d.replaying_ = false;
    // Preserve the call stack across internal restarts triggered by call()/ret()
    // (those carry the stack explicitly); a genuine fresh load clears it.
    if (!d.preserve_call_stack_) d.call_stack_.clear();
    d.script_path.clear();
    d.from_package_ = false;
    d.pkg_path_.clear();
    d.pkg_module_.clear();

    // Reset Phase 6 state.
    d.bgm_cmd.clear();
    d.sfx_cmd.clear();
    d.voice_cmd.clear();
    d.bgm_fade_cmd.clear();
    d.bgm_fade_secs = 1.0f;
    d.bgm_xfade_cmd.clear();
    d.bgm_xfade_secs = 1.0f;
    d.bgm_xfade_vol = 1.0f;
    d.active_template_ = TemplateData{};
    d.template_music_.clear();
    d.template_music_idx_ = 0;
    d.active_bgm_path_.clear();
    d.wait_timer = 0.0;
    d.wait_flag = false;
    d.fade_active = false;
    d.fade_alpha = 0.0f;
    d.fade_crossfade = false;
    d.fade_prev_bg.clear();
    d.fade_new_bg.clear();
    d.shake_active = false;
    d.shake_off_x = 0.0f;
    d.shake_off_y = 0.0f;
    d.text_speed = 0.0f;
    d.vars_.clear();          // Phase G3: variables are rebuilt by replay
    d.pending_menu_var.clear();
    // NOTE: do NOT reset window_w / window_h here — those are pushed by the
    // runtime every frame, and clearing them would force the next load_file
    // to read a stale 1280x720 until the runtime gets a chance to push
    // again. Tests that need to observe a specific size should set it
    // BEFORE load_file (or use the C++-side public API).
}

bool ScriptHost::load_file(const std::string& path) {
    if (!impl_ || !Py_IsInitialized()) return false;
    auto& d = *impl_;
    // Capture a local copy FIRST. Callers may pass impl_->script_path BY
    // REFERENCE (replay_to / jump restart), and reset_script_state() below
    // clears d.script_path — aliasing it would otherwise empty `path` before
    // the file is opened. This was a latent regression that broke replay_to.
    const std::string p = path;
    spdlog::info("[Script] load_file '{}' (g_sg_module={})",
                 p, static_cast<void*>(g_sg_module));

    reset_script_state(d);
    d.script_path = p;
    d.from_package_ = false;

    std::ifstream in(p, std::ios::binary);
    if (!in) {
        spdlog::warn("[Script] cannot open '{}'", p);
        return false;
    }
    std::ostringstream ss;
    ss << in.rdbuf();
    const std::string src = ss.str();

    // Put the script's directory on sys.path so relative asset paths and
    // sibling imports work from the script's own location.
    const fs::path script_dir = fs::path(p).parent_path();
    if (!script_dir.empty()) {
        const std::string spath = ansi_to_utf8(script_dir.string());
        PyObject* sys_path = PySys_GetObject("path");  // borrowed
        PyObject* entry = PyUnicode_FromString(spath.c_str());
        if (sys_path && entry) {
            PyList_Insert(sys_path, 0, entry);
        }
        Py_XDECREF(entry);
    }

    // filename must be UTF-8 (Python decodes it as such on Windows).
    const std::string py_path = ansi_to_utf8(p);
    PyObject* code = Py_CompileString(src.c_str(), py_path.c_str(), Py_file_input);
    if (!code) {
        PyErr_Print();
        d.last_err = "compile error";
        return false;
    }
    PyObject* globals = PyDict_New();
    PyObject* builtins = PyImport_ImportModule("builtins");
    if (!globals || !builtins) {
        Py_XDECREF(code);
        Py_XDECREF(globals);
        Py_XDECREF(builtins);
        PyErr_Print();
        return false;
    }
    PyDict_SetItemString(globals, "__builtins__", builtins);
    Py_DECREF(builtins);

    // Inject the sg module into the script's globals so `sg.log(...)` etc.
    // work without an explicit `import sg`. Direct pointer injection — no
    // dependence on the import machinery.
    if (g_sg_module) {
        PyDict_SetItemString(globals, "sg", g_sg_module);
        spdlog::info("[Script] sg module injected into script globals");
    } else {
        spdlog::warn("[Script] g_sg_module is null; injection skipped");
    }

    PyObject* exec_result = PyEval_EvalCode(code, globals, globals);
    Py_DECREF(code);
    if (!exec_result) {
        Py_DECREF(globals);
        PyErr_Print();
        d.last_err = "exec error";
        return false;
    }
    Py_DECREF(exec_result);

    PyObject* main_fn = PyDict_GetItemString(globals, "main");  // borrowed
    if (!main_fn || !PyFunction_Check(main_fn)) {
        Py_DECREF(globals);
        d.last_err = "script must define a function main()";
        spdlog::error("[Script] {}: {}", p, d.last_err);
        return false;
    }
    PyObject* gen = PyObject_CallFunction(main_fn, nullptr);
    Py_DECREF(globals);
    if (!gen) {
        PyErr_Print();
        d.last_err = "main() call failed";
        return false;
    }
    d.main_gen = gen;
    spdlog::info("[Script] loaded '{}'", p);

    // Run until the first interaction (or the script ends immediately).
    tick(0.0);
    return true;
}

bool ScriptHost::load_from_package(const std::string& pyd_path,
                                   const std::string& module_name) {
    if (!impl_ || !Py_IsInitialized()) return false;
    auto& d = *impl_;
    // Capture local copies FIRST (same aliasing hazard as load_file): callers
    // may pass impl_->pkg_path_ / impl_->pkg_module_ by reference, and
    // reset_script_state() below clears both members.
    const std::string pyd_p = pyd_path;
    const std::string mod_name = module_name;
    spdlog::info("[Script] load_from_package '{}' module='{}'",
                 pyd_p, mod_name);

    reset_script_state(d);
    d.from_package_ = true;
    d.pkg_path_ = pyd_p;
    d.pkg_module_ = mod_name;
    d.script_path = mod_name;  // identity for reload/jump/replay dispatch

    // Register the compiled container on sys.path so `import script` /
    // `import ui.main_page` resolve to the zipimport archive. `pyd_p` is
    // supplied as UTF-8 by the runtime (use wide_to_utf8 on CJK paths).
    {
        PyObject* sys_path = PySys_GetObject("path");  // borrowed
        PyObject* entry = PyUnicode_FromString(pyd_p.c_str());
        if (sys_path && entry) {
            PyList_Insert(sys_path, 0, entry);
        }
        Py_XDECREF(entry);
    }

    // The `sg` module is already in sys.modules (registered by init()), so
    // author scripts using `import sg` work without injection. We also inject
    // it into the module's globals to mirror load_file() — authors may use
    // `sg.*` without an explicit `import sg`.
    PyObject* mod = PyImport_ImportModule(mod_name.c_str());
    if (!mod) {
        PyErr_Print();
        d.last_err = "import '" + mod_name + "' failed";
        spdlog::error("[Script] {}", d.last_err);
        return false;
    }
    if (g_sg_module) {
        PyObject* mod_globals = PyModule_GetDict(mod);  // borrowed
        if (mod_globals) PyDict_SetItemString(mod_globals, "sg", g_sg_module);
    }

    // The story entry function `main()` lives in the imported module. Accept
    // ANY callable: CPython bytecode modules expose `main` as a `function`,
    // but Cython-compiled extension modules (--method cython) expose it as a
    // `cyfunction` object that FAILS PyFunction_Check — so we must not require
    // PyFunction_Type here.
    PyObject* main_fn = PyObject_GetAttrString(mod, "main");  // new ref
    Py_DECREF(mod);
    if (!main_fn || !PyCallable_Check(main_fn)) {
        Py_XDECREF(main_fn);
        d.last_err = mod_name + " must define a function main()";
        spdlog::error("[Script] {}", d.last_err);
        return false;
    }
    PyObject* gen = PyObject_CallFunction(main_fn, nullptr);
    Py_DECREF(main_fn);
    if (!gen) {
        PyErr_Print();
        d.last_err = "main() call failed";
        return false;
    }
    d.main_gen = gen;
    spdlog::info("[Script] loaded package module '{}'", mod_name);

    // Run until the first interaction (or the script ends immediately).
    tick(0.0);
    return true;
}

void ScriptHost::tick(double dt_seconds) {
    if (!impl_ || !impl_->main_gen || impl_->finished) return;
    auto& d = *impl_;

    // Phase 6: advance character sprite frame animations every tick so idle
    // animations keep playing during dialogue. Paused mode skips tick(), so
    // animations freeze naturally.
    for (auto& kv : d.chars_) {
        auto& c = kv.second;
        if (c.anim_active && c.frames.size() > 1 && c.anim_fps > 0.0f) {
            c.anim_t += dt_seconds;
            int idx = static_cast<int>(c.anim_t * c.anim_fps);
            if (c.anim_loop) idx %= static_cast<int>(c.frames.size());
            else idx = (std::min)(idx, static_cast<int>(c.frames.size()) - 1);
            if (idx != c.anim_idx) { c.anim_idx = idx; c.path = c.frames[idx]; }
        }
    }

    // If waiting on a timer-based interaction, update it.
    if (d.waiting && d.wait_flag) {
        d.wait_timer -= dt_seconds;
        if (d.wait_timer <= 0.0) {
            d.wait_timer = 0.0;
            d.wait_flag = false;
            d.waiting = false;
            step_generator(d, -1);
        }
        return;
    }

    // Advance any active fade / transition (driven by the runtime tick every
    // frame, independent of whether the generator is suspended at a yield).
    if (d.fade_active) {
        d.fade_timer -= dt_seconds;
        const bool was_waiting = d.waiting;
        if (d.fade_timer <= 0.0) {
            d.fade_timer = 0.0;
            if (d.fade_crossfade) {
                // Commit the new background at the end of the crossfade.
                if (!d.fade_new_bg.empty()) d.bg = d.fade_new_bg;
                d.fade_crossfade = false;
                d.fade_alpha = 0.0f;
            } else if (d.fade_fade_in) {
                d.fade_alpha = 0.0f;  // fully transparent
            } else {
                d.fade_alpha = 1.0f;  // fully opaque
            }
            d.fade_active = false;
            if (was_waiting) {
                d.waiting = false;
                step_generator(d, -1);
            }
        } else {
            const double t = 1.0 - d.fade_timer / d.fade_dur;
            if (d.fade_crossfade) {
                // Crossfade: fade_alpha stays 0; the runtime reads
                // fade_progress() to blend old (1-t) and new (t).
            } else if (d.fade_fade_in) {
                d.fade_alpha = 1.0f - static_cast<float>(t);
            } else {
                d.fade_alpha = static_cast<float>(t);
            }
        }
        return;
    }

    // If waiting on a shake, update the offset.
    if (d.waiting && d.shake_active) {
        d.shake_timer -= dt_seconds;
        if (d.shake_timer <= 0.0) {
            d.shake_timer = 0.0;
            d.shake_active = false;
            d.shake_off_x = 0.0f;
            d.shake_off_y = 0.0f;
            d.waiting = false;
            step_generator(d, -1);
        } else {
            // Random-ish shake offset using sinusoidal jitter.
            const double t = d.shake_dur - d.shake_timer;
            const float intensity = d.shake_intensity;
            d.shake_off_x = static_cast<float>(std::sin(t * 47.0) * intensity);
            d.shake_off_y = static_cast<float>(std::cos(t * 53.0) * intensity);
        }
        return;
    }

    // If waiting on video playback, check if EOS reached.
    if (d.waiting && d.video_playing) {
        if (d.video_eos) {
            d.video_playing = false;
            d.video_eos = false;
            d.waiting = false;
            step_generator(d, -1);
        }
        return;
    }

    // Normal tick: drive the generator if not waiting.
    if (!d.waiting) {
        step_generator(d, -1);
    }
}

bool ScriptHost::advance(int menu_choice) {
    if (!impl_ || !impl_->main_gen || impl_->finished) return false;
    if (!impl_->waiting) return false;
    impl_->waiting = false;
    // Clear all timer-based interaction flags so tick() doesn't
    // double-step the generator after an external advance() call.
    impl_->wait_flag = false;
    impl_->fade_active = false;
    impl_->shake_active = false;
    step_generator(*impl_, menu_choice);
    return true;
}

bool ScriptHost::reload() {
    if (!impl_) return false;
    if (impl_->from_package_)
        return load_from_package(impl_->pkg_path_, impl_->pkg_module_);
    if (impl_->script_path.empty()) return false;
    return load_file(impl_->script_path);
}

bool ScriptHost::interaction_waiting() const {
    return impl_ && impl_->waiting;
}

bool ScriptHost::finished() const {
    return impl_ && impl_->finished;
}

std::string ScriptHost::last_error() const {
    return impl_ ? impl_->last_err : "";
}

const std::string& ScriptHost::background() const {
    static const std::string empty;
    return impl_ ? impl_->bg : empty;
}

const std::string& ScriptHost::character() const {
    static const std::string empty;
    if (!impl_) return empty;
    auto it = impl_->chars_.find("main");
    return it != impl_->chars_.end() ? it->second.path : empty;
}

float ScriptHost::character_x() const {
    if (impl_) {
        auto it = impl_->chars_.find("main");
        if (it != impl_->chars_.end()) return it->second.x;
    }
    return 0.06f;
}
float ScriptHost::character_h() const {
    if (impl_) {
        auto it = impl_->chars_.find("main");
        if (it != impl_->chars_.end()) return it->second.h;
    }
    return 0.72f;
}

std::vector<CharSpriteView> ScriptHost::characters() const {
    std::vector<CharSpriteView> out;
    if (!impl_) return out;
    out.reserve(impl_->chars_.size());
    for (const auto& kv : impl_->chars_) {
        const auto& c = kv.second;
        if (c.path.empty()) continue;   // skip empty slots
        CharSpriteView v;
        v.name = kv.first;
        v.path = c.path;
        v.x = c.x; v.y = c.y; v.h = c.h; v.scale = c.scale;
        v.tint_r = c.tint_r; v.tint_g = c.tint_g; v.tint_b = c.tint_b; v.tint_a = c.tint_a;
        v.z = c.z;
        v.visible = true;
        out.push_back(v);
    }
    std::sort(out.begin(), out.end(), [](const CharSpriteView& a, const CharSpriteView& b) {
        return a.z < b.z;
    });
    return out;
}

const std::string& ScriptHost::speaker() const {
    static const std::string empty;
    return impl_ ? impl_->speaker : empty;
}

const std::string& ScriptHost::line() const {
    static const std::string empty;
    return impl_ ? impl_->line : empty;
}

bool ScriptHost::menu_active() const { return impl_ && impl_->menu_flag; }

const std::string& ScriptHost::menu_prompt() const {
    static const std::string empty;
    return impl_ ? impl_->prompt : empty;
}

const std::vector<std::string>& ScriptHost::menu_choices() const {
    static const std::vector<std::string> empty;
    return impl_ ? impl_->choices : empty;
}

int ScriptHost::menu_cursor() const { return impl_ ? impl_->cursor : 0; }

void ScriptHost::set_menu_cursor(int i) {
    if (impl_) impl_->cursor = i;
}

// ---- Phase 6: getters -----------------------------------------------------

std::string ScriptHost::pop_bgm_command() {
    if (!impl_) return {};
    std::string cmd = impl_->bgm_cmd;
    impl_->bgm_cmd.clear();
    return cmd;
}

std::string ScriptHost::pop_sfx_command() {
    if (!impl_) return {};
    std::string cmd = impl_->sfx_cmd;
    impl_->sfx_cmd.clear();
    return cmd;
}

std::string ScriptHost::pop_voice_command() {
    if (!impl_) return {};
    std::string cmd = impl_->voice_cmd;
    impl_->voice_cmd.clear();
    return cmd;
}

std::string ScriptHost::pop_bgm_fade_command() {
    if (!impl_) return {};
    std::string cmd = impl_->bgm_fade_cmd;
    impl_->bgm_fade_cmd.clear();
    return cmd;
}

float ScriptHost::bgm_fade_secs() const {
    return impl_ ? impl_->bgm_fade_secs : 1.0f;
}

std::string ScriptHost::pop_bgm_xfade_command() {
    if (!impl_) return {};
    std::string cmd = impl_->bgm_xfade_cmd;
    impl_->bgm_xfade_cmd.clear();
    return cmd;
}

float ScriptHost::bgm_xfade_secs() const {
    return impl_ ? impl_->bgm_xfade_secs : 1.0f;
}

float ScriptHost::bgm_xfade_vol() const {
    return impl_ ? impl_->bgm_xfade_vol : 1.0f;
}

float ScriptHost::bgm_volume() const {
    return impl_ ? impl_->bgm_cmd_vol : 1.0f;
}

float ScriptHost::sfx_volume() const {
    return impl_ ? impl_->sfx_cmd_vol : 1.0f;
}

float ScriptHost::master_volume() const {
    return impl_ ? impl_->master_vol : 1.0f;
}

double ScriptHost::wait_remaining() const {
    return impl_ ? impl_->wait_timer : 0.0;
}

bool ScriptHost::wait_active() const {
    return impl_ && impl_->wait_flag;
}

float ScriptHost::fade_alpha() const {
    return impl_ ? impl_->fade_alpha : 0.0f;
}

float ScriptHost::fade_r() const { return impl_ ? impl_->fade_r : 0.0f; }
float ScriptHost::fade_g() const { return impl_ ? impl_->fade_g : 0.0f; }
float ScriptHost::fade_b() const { return impl_ ? impl_->fade_b : 0.0f; }

bool ScriptHost::fade_crossfade() const {
    return impl_ ? impl_->fade_crossfade : false;
}

bool ScriptHost::fade_active() const {
    return impl_ ? impl_->fade_active : false;
}

float ScriptHost::fade_progress() const {
    if (!impl_ || !impl_->fade_active || impl_->fade_dur <= 0.0) return 0.0f;
    const double t = 1.0 - impl_->fade_timer / impl_->fade_dur;
    return static_cast<float>((std::max)(0.0, (std::min)(1.0, t)));
}

const std::string& ScriptHost::fade_prev_bg() const {
    static const std::string empty;
    return impl_ ? impl_->fade_prev_bg : empty;
}

const std::string& ScriptHost::fade_new_bg() const {
    static const std::string empty;
    return impl_ ? impl_->fade_new_bg : empty;
}

void ScriptHost::start_crossfade(const std::string& from, const std::string& to,
                                 double dur) {
    if (!impl_) return;
    auto& d = *impl_;
    d.fade_dur   = (std::max)(0.001, dur);
    d.fade_timer = d.fade_dur;
    d.fade_r = 0.0f; d.fade_g = 0.0f; d.fade_b = 0.0f;
    d.fade_alpha = 0.0f;
    d.fade_crossfade = true;
    d.fade_prev_bg = from;
    d.fade_new_bg  = to;
    d.fade_fade_in = false;
    d.fade_active = true;
    // Intentionally leaves d.waiting unchanged: the runtime tick advances the
    // crossfade timer on its own, so a script-driven yield is not required.
}

float ScriptHost::shake_offset_x() const {
    return impl_ ? impl_->shake_off_x : 0.0f;
}

float ScriptHost::shake_offset_y() const {
    return impl_ ? impl_->shake_off_y : 0.0f;
}

float ScriptHost::text_speed() const {
    return impl_ ? impl_->text_speed : 0.0f;
}

// ---- Phase 7: enhanced API getters ----------------------------------------

std::string ScriptHost::pop_font_command() {
    if (!impl_) return {};
    std::string cmd = impl_->font_cmd;
    if (!cmd.empty()) {
        cmd += "|" + std::to_string(static_cast<int>(impl_->font_cmd_size));
        impl_->font_cmd.clear();
    }
    return cmd;
}

std::string ScriptHost::pop_window_title_command() {
    if (!impl_) return {};
    std::string cmd = std::move(impl_->window_title_cmd);
    impl_->window_title_cmd.clear();
    return cmd;
}

float ScriptHost::bg_color_r() const { return impl_ ? impl_->bg_r : 0.02f; }
float ScriptHost::bg_color_g() const { return impl_ ? impl_->bg_g : 0.03f; }
float ScriptHost::bg_color_b() const { return impl_ ? impl_->bg_b : 0.06f; }

std::string ScriptHost::pop_screenshot_path() {
    if (!impl_) return {};
    std::string p = std::move(impl_->screenshot_cmd);
    impl_->screenshot_cmd.clear();
    return p;
}

int ScriptHost::auto_advance_ms() const {
    return impl_ ? impl_->auto_adv_ms : 0;
}

void ScriptHost::set_window_size(int w, int h) {
    if (!impl_) return;
    if (w < 0) w = 0;
    if (h < 0) h = 0;
    impl_->window_w = w;
    impl_->window_h = h;
}

int ScriptHost::window_width()  const { return impl_ ? impl_->window_w : 1280; }
int ScriptHost::window_height() const { return impl_ ? impl_->window_h : 720; }

bool ScriptHost::char_pos_active() const {
    return impl_ ? impl_->chars_.count("main") > 0 : false;
}

float ScriptHost::char_pos_x() const {
    if (impl_) {
        auto it = impl_->chars_.find("main");
        if (it != impl_->chars_.end()) return it->second.x;
    }
    return 0.0f;
}

float ScriptHost::char_pos_y() const {
    if (impl_) {
        auto it = impl_->chars_.find("main");
        if (it != impl_->chars_.end()) return it->second.y;
    }
    return 0.0f;
}

float ScriptHost::char_pos_h() const {
    if (impl_) {
        auto it = impl_->chars_.find("main");
        if (it != impl_->chars_.end()) return it->second.h;
    }
    return 0.72f;
}

// ---- Phase 10: save / load (replay-based) ----------------------------------

int ScriptHost::step_index() const {
    return impl_ ? impl_->step_index_ : 0;
}

const std::vector<int>& ScriptHost::choice_path() const {
    static const std::vector<int> empty;
    return impl_ ? impl_->choice_path_ : empty;
}

void ScriptHost::record_choice(int c) {
    if (impl_) impl_->choice_path_.push_back(c);
}

const std::string& ScriptHost::script_path() const {
    static const std::string empty;
    return impl_ ? impl_->script_path : empty;
}

bool ScriptHost::is_read(int step) const {
    return impl_ && impl_->read_steps_.count(step) > 0;
}

size_t ScriptHost::read_count() const {
    return impl_ ? impl_->read_steps_.size() : 0;
}

std::vector<int> ScriptHost::read_steps() const {
    std::vector<int> out;
    if (!impl_) return out;
    out.reserve(impl_->read_steps_.size());
    for (int s : impl_->read_steps_) out.push_back(s);  // std::set iterates sorted
    return out;
}

void ScriptHost::set_read_steps(const std::vector<int>& steps) {
    if (!impl_) return;
    impl_->read_steps_.clear();
    for (int s : steps) {
        if (s > 0) impl_->read_steps_.insert(s);
    }
}

// ---- Phase G3: script variables -------------------------------------------
long ScriptHost::get_var(const std::string& name) const {
    if (!impl_) return 0;
    auto it = impl_->vars_.find(name);
    return it != impl_->vars_.end() ? it->second : 0;
}

void ScriptHost::set_var(const std::string& name, long value) {
    if (impl_) impl_->vars_[name] = value;
}

std::vector<std::pair<std::string, long>> ScriptHost::vars() const {
    std::vector<std::pair<std::string, long>> out;
    if (!impl_) return out;
    out.reserve(impl_->vars_.size());
    for (const auto& kv : impl_->vars_) out.push_back(kv);  // sorted by name
    return out;
}

void ScriptHost::set_master_volume(float v) {
    if (!impl_) return;
    impl_->master_vol = (std::max)(0.0f, (std::min)(1.0f, v));
}

bool ScriptHost::replay_to(int target_step, const std::vector<int>& choices) {
    if (!impl_) return false;
    // Restart the script from the top. load_file()/load_from_package() reset
    // the generator, step_index_ (0 → driven to 1 by its internal tick) and
    // choice_path_.
    if (impl_->from_package_) {
        if (!load_from_package(impl_->pkg_path_, impl_->pkg_module_)) return false;
    } else {
        if (impl_->script_path.empty() || !load_file(impl_->script_path)) return false;
    }
    if (impl_->finished) return false;  // script ended immediately
    impl_->replaying_ = true;  // jumps redirect (no restart) during replay

    int menu_i = 0;
    int guard = 0;
    const int guard_max = target_step + static_cast<int>(choices.size()) + 32;
    while (impl_->step_index_ < target_step && !impl_->finished) {
        if (impl_->menu_flag) {
            const int c = (menu_i < static_cast<int>(choices.size()))
                              ? choices[menu_i++]
                              : 0;
            impl_->choice_path_.push_back(c);
            advance(c);
        } else {
            advance(-1);  // fast-forward non-menu interactions instantly
        }
        if (++guard > guard_max) {
            spdlog::error("[Script] replay_to guard tripped at step {}",
                          impl_->step_index_);
            break;
        }
    }
    impl_->replaying_ = false;
    return !impl_->finished;
}

bool ScriptHost::jump(const std::string& label) {
    if (!impl_) return false;
    // Restart the script and fast-forward to the named label. Because the
    // generator is deterministic, replaying from the top re-registers every
    // label at the same step, so we simply run forward until we hit `label`.
    // NOTE: load_file()/load_from_package() clear jump_target_, so set the
    // target AFTER restart.
    if (impl_->from_package_) {
        if (!load_from_package(impl_->pkg_path_, impl_->pkg_module_)) return false;
    } else {
        if (impl_->script_path.empty() || !load_file(impl_->script_path)) return false;
    }
    impl_->jump_target_ = label;
    impl_->replaying_ = true;  // fast-forward as a replay so call/jump/end are transparent
    int guard = 0;
    const int guard_max = 1 << 20;
    while (!impl_->jump_target_.empty() && !impl_->finished) {
        if (impl_->menu_flag) {
            advance(0);  // auto-pick the first option while fast-forwarding
        } else {
            advance(-1);
        }
        if (++guard > guard_max) {
            spdlog::error("[Script] jump('{}') guard tripped", label);
            break;
        }
    }
    // If the fast-forward ran to the end of the script without ever landing
    // on `label`, jump_target_ is still set: the label does not exist (typo),
    // or it is only reachable via a non-first menu choice (the fast-forward
    // auto-picks option 0 at every menu). Surface the miss loudly — a silent
    // failure used to look exactly like "the story just ended".
    const bool reached = impl_->jump_target_.empty();
    impl_->replaying_ = false;
    impl_->jump_target_.clear();
    if (!reached) {
        spdlog::warn("[Script] jump('{}') ran to end of script without reaching the label "
                     "(typo, or only reachable via a non-first menu choice)",
                     label);
    }
    return !impl_->finished;
}

const std::vector<CallFrame>& ScriptHost::call_stack() const {
    static const std::vector<CallFrame> empty;
    return impl_ ? impl_->call_stack_ : empty;
}

void ScriptHost::set_call_stack(const std::vector<CallFrame>& frames) {
    if (impl_) impl_->call_stack_ = frames;
}

// ---- Video playback (OP/ED) ------------------------------------------------

std::string ScriptHost::pop_video_command() {
    if (!impl_) return {};
    std::string cmd = std::move(impl_->video_cmd);
    impl_->video_cmd.clear();
    return cmd;
}

bool ScriptHost::video_playing() const {
    return impl_ && impl_->video_playing;
}

void ScriptHost::set_video_ended() {
    if (impl_) impl_->video_eos = true;
}

// ---- CG Gallery commands ---------------------------------------------------

std::string ScriptHost::pop_cg_command() {
    if (!impl_) return {};
    std::string cmd = std::move(impl_->cg_cmd);
    impl_->cg_cmd.clear();
    return cmd;
}

// ---- Voice Gallery commands -------------------------------------------------

std::string ScriptHost::pop_voice_gallery_command() {
    if (!impl_) return {};
    std::string cmd = std::move(impl_->voice_gallery_cmd);
    impl_->voice_gallery_cmd.clear();
    return cmd;
}

// ---- Image layer commands ----------------------------------------------------

std::string ScriptHost::pop_image_command() {
    if (!impl_) return {};
    std::string cmd = std::move(impl_->image_cmd);
    impl_->image_cmd.clear();
    return cmd;
}

// ---- Background animation commands -------------------------------------------

std::string ScriptHost::pop_bg_anim_command() {
    if (!impl_) return {};
    std::string cmd = std::move(impl_->bg_anim_cmd);
    impl_->bg_anim_cmd.clear();
    return cmd;
}

// ---- Screen filter commands --------------------------------------------------

std::string ScriptHost::pop_filter_command() {
    if (!impl_) return {};
    std::string cmd = std::move(impl_->filter_cmd);
    impl_->filter_cmd.clear();
    return cmd;
}

// ---- Notification commands ----------------------------------------------------

std::string ScriptHost::pop_notify_command() {
    if (!impl_) return {};
    std::string cmd = std::move(impl_->notify_cmd);
    impl_->notify_cmd.clear();
    return cmd;
}

// ---- Visited label tracking --------------------------------------------------

bool ScriptHost::is_label_visited(const std::string& label) const {
    return impl_ && impl_->visited_labels_.count(label) > 0;
}

int ScriptHost::label_visit_count(const std::string& label) const {
    if (!impl_) return 0;
    auto it = impl_->label_visit_count_.find(label);
    return (it != impl_->label_visit_count_.end()) ? it->second : 0;
}

}  // namespace sunset