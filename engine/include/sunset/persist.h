// persist.h — Phase 10 save / load + settings storage.
//
// Pure, dependency-free persistence for the engine. Lives in the engine
// (not the runtime host) so it can be unit-tested headlessly via sg_tests.
// The runtime consumes it through <sunset/persist.h>.
//
// Design: a save slot records only the *deterministic* play position —
// the script path, the step index of the current interaction, and the
// choice path (the list of menu indices already taken). Restoring a slot
// replays the script from the top, feeding the recorded choices back at
// each menu, which deterministically reaches the same point. This avoids
// pickling a live Python generator (fragile) and keeps saves tiny + robust.

#pragma once

#include <filesystem>
#include <string>
#include <vector>

namespace fs = std::filesystem;

namespace sunset {

class ScriptHost;  // forward declaration; full type in script/script_host.h

// User preferences persisted between sessions in <project>/save/settings.json.
struct Settings {
    float master_volume = 1.0f;  // 0.0 .. 1.0
    float text_speed    = 0.0f;  // cps; 0 = engine default
    float font_scale     = 1.0f;  // multiplies the base rasterization size
    int   skip_mode      = 0;    // 0 = skip read-only lines, 1 = skip everything
    std::string lang     = "zh"; // active UI language (see ui_strings.h)
    bool  fullscreen     = false;// player's last fullscreen choice (remembered across runs)
    // Player art-effect checkboxes (Settings overlay). These only gate the
    // cosmetic post-process — they can NEVER change game logic. When ON the
    // matching effect uses the strength from assets/style.css (or a sensible
    // default when the file doesn't set it); when OFF the effect is forced to 0.
    //   vignette/sepia/scanlines default 0.5/0.5/0.35 (from style.css or built-in)
    //   hue default 15° (mild rotation); grayscale/invert default 1.0 (full)
    bool  fx_vignette    = false;
    bool  fx_sepia       = false;
    bool  fx_scanlines   = false;
    bool  fx_hue         = false;  // hue-rotate toggle (author CSS wins; else 15°)
    bool  fx_grayscale   = false;  // grayscale toggle (author CSS wins; else full)
    bool  fx_invert      = false;  // colour-invert toggle (author CSS wins; else full)
};

// --- slot file paths / queries ----------------------------------------------
fs::path slot_path(const fs::path& root, int slot);
bool     slot_exists(const fs::path& root, int slot);
// Highest-numbered existing slot (for "continue"). Returns 0 if none.
int      newest_slot(const fs::path& root);

// --- settings ---------------------------------------------------------------
Settings load_settings(const fs::path& root);          // defaults if absent
void     save_settings(const fs::path& root, const Settings& s);

// --- read flags (Phase G2) --------------------------------------------------
// The set of script steps the player has actually seen, persisted between
// sessions so skip mode ("skip read only") keeps working across runs. Stored
// in <project>/save/read_flags.json as a sorted int array.
std::vector<int> load_read_flags(const fs::path& root);   // empty if absent
void             save_read_flags(const fs::path& root, const std::vector<int>& steps);

// --- save / load ------------------------------------------------------------
// Serialize the current play position (deterministic choice path) to a slot.
// `bg` / `ch` are the last background / character image keys (UI display only).
bool save_slot(const fs::path& root, int slot, const ScriptHost& script,
               const std::string& bg, const std::string& ch);

// Restore a slot by replaying the recorded choice path from the script top.
bool load_slot(const fs::path& root, int slot, ScriptHost& script);

// --- slot management (P2: delete / overwrite / auto-rotation) --------------
// Delete a slot's JSON + thumbnail (best-effort). Returns true when the slot
// no longer exists afterwards (i.e. it was removed, or was already absent) —
// so callers can treat it as "the slot is now free" unconditionally.
bool delete_slot(const fs::path& root, int slot);

// Lightweight metadata for a slot, used by the UI (labels) and by the
// auto-rotation picker below without re-parsing the whole JSON.
struct SlotMeta {
    bool      exists   = false;  // slot_<slot>.json present
    long long mtime_ms = 0;      // last-modified time (ms since epoch)
    std::string time;            // human-readable "time" field from the JSON
};
SlotMeta slot_meta(const fs::path& root, int slot);

// Oldest existing slot among 1..total (by file mtime), or 0 if none exist.
// Used by the quick-save ring buffer so the least-recently-written slot is
// recycled first.
int oldest_slot(const fs::path& root, int total);

// Pick the slot a quick-save (F5) should write to: the lowest-numbered EMPTY
// slot (1..total), or — when every slot is occupied — the OLDEST existing
// slot (ring-buffer rotation). Guarantees a valid 1..total result.
int choose_quick_slot(const fs::path& root, int total);

// --- slot thumbnails --------------------------------------------------------
// Save-slot screenshots: a small PNG per slot at <root>/save/slot_<N>.png
// (written next to the slot JSON, loaded by the runtime picker with
// Renderer::load_texture_mem). Pure CPU work — a RGBA8 frame is downscaled
// with a box filter, then WIC-encoded. Kept in persist (not the runtime) so
// it is unit-testable headlessly.
constexpr int kThumbWidth  = 480;
constexpr int kThumbHeight = 270;

// Box-filter downscale of an RGBA8 `src` (sw x sh) into `dst` (dw x dh).
// `dst` must hold dw*dh*4 bytes. Handles arbitrary (non-integer) ratios.
void downscale_rgba(const std::uint8_t* src, int sw, int sh,
                    std::uint8_t* dst, int dw, int dh);

// WIC-encode an RGBA8 image (w x h) as PNG bytes into `out`.
// Returns false on invalid input / encoder failure.
bool encode_png(const std::uint8_t* rgba, int w, int h,
                std::vector<std::uint8_t>& out);

// Downscale a full frame (rgba, w x h) to kThumbWidth x kThumbHeight, encode
// it as PNG, and write <root>/save/slot_<slot>.png. Returns false on failure.
bool save_slot_thumbnail(const fs::path& root, int slot,
                         const std::uint8_t* rgba, int w, int h);

}  // namespace sunset
