// main.cpp — run.exe host.
//
// Usage:
//   run.exe [project_dir] [--shot out.png] [--frames N] [--title T] [--novsync]
//           [--pause]
//
// Phase 3 behavior: the project's script/main.py (a generator `main()`) drives
// the scene through the embedded Python host. Space/Enter advances dialogue,
// Up/Down navigate menus. `--shot` renders N frames, auto-advancing dialogue,
// and writes a PNG via GPU readback (verification path). `--pause` starts in
// the pause menu (used with `--shot` to verify the overlay headlessly).
//
// Phase 6: handles audio commands from sg.* (play_bgm, stop_bgm, play_sfx),
// screen effects (fade overlay, shake offset), and timer-based interactions.

#include "sunset/sunset.h"
#include "sunset/persist.h"
#include "sunset/style.h"   // cosmetic CSS-subset (VisualFilters + dialogue colours)
#include "png_writer.h"
#include "ui_geometry.h"
#include "ui_strings.h"
#include "ui_keys.h"
#include "ui_backlog.h"
#include "crash_handler.h"

#include "sunset/video/video_player.h"

#include <Python.h>

#include <windows.h>

#include <cstdio>
#include <cstdlib>
#include <cstdint>
#include <ctime>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>
#include <unordered_map>
#include <chrono>

#include <spdlog/spdlog.h>

namespace fs = std::filesystem;

using sunset::Application;
using sunset::ApplicationConfig;
using sunset::AudioEngine;
using sunset::Color;
using sunset::FontHandle;
using sunset::FontRenderer;
using sunset::NineSlice;
using sunset::Renderer;
using sunset::ResourceArchive;
using sunset::StyleSheet;       // cosmetic CSS-subset (VisualFilters + dialogue colours)
using sunset::VisualFilters;
using sunset::ScriptHost;
using sunset::SoundHandle;
using sunset::SoundType;
using sunset::TextureHandle;
using sunset::Settings;
using sunset::load_settings;
using sunset::save_settings;
using sunset::slot_path;
using sunset::slot_exists;
using sunset::newest_slot;
using sunset::save_slot;
using sunset::load_slot;
using sunset::delete_slot;
using sunset::choose_quick_slot;
using sunset::load_read_flags;
using sunset::save_read_flags;

namespace {

// ============================================================================
// Font sizing constants — edit these at the code level to tune text.
// ============================================================================
// Base rasterization size (px). Glyphs are rasterized at this size (then
// ×kFontSupersample inside the engine), so a larger value yields more source
// pixels = crisper text. This is the primary knob for "text looks low-res".
// No layout change — on-screen size is governed by the k*FontPx draw sizes below.
constexpr float kBaseFontPx     = 40.0f;

// On-screen draw sizes (px) for each UI text element.
constexpr float kTitleFontPx    = 34.0f;  // top title (e.g. "test_demo")
constexpr float kTagFontPx      = 14.0f;  // small "SunsetGal" tag
constexpr float kSpeakerFontPx  = 24.0f;  // speaker name in the name tag
constexpr float kDialogueFontPx = 28.0f;  // dialogue body text
constexpr float kMenuPromptPx   = 28.0f;  // menu prompt line
constexpr float kMenuOptSelPx   = 26.0f;  // selected menu option
constexpr float kMenuOptUnselPx = 24.0f;  // unselected menu option
constexpr float kStreamDefaultCps = 40.0f; // default dialogue streaming speed (code points / second)

// ---------------------------------------------------------------------------
// Dynamic UI scaling (Phase 7.5): text size & rasterization pixels scale with
// the window/fullscreen resolution so text never looks low-res on big screens.
// ---------------------------------------------------------------------------
// Reference backbuffer height the UI layout was designed for. The rest of the
// layout is already expressed relative to w/h, so text scales in lockstep.
inline constexpr float kDesignHeight       = 720.0f;
inline constexpr float kMinUiScale         = 0.5f;  // never shrink below half
inline constexpr float kMaxUiScale         = 3.0f;  // cap to protect atlas memory
// Only re-rasterize the font when the scale moves more than this fraction
// (avoids thrashing the glyph atlas while the user drags the window border).
inline constexpr float kFontScaleHysteresis = 0.06f;

std::wstring utf8_to_wide(const std::string& s) {
    if (s.empty()) return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, nullptr, 0);
    if (n <= 0) return {};
    std::wstring w(static_cast<size_t>(n - 1), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, w.data(), n);
    return w;
}

std::string wide_to_utf8(const std::wstring& w) {
    if (w.empty()) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, nullptr, 0, nullptr, nullptr);
    if (n <= 0) return {};
    std::string s(static_cast<size_t>(n - 1), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, s.data(), n, nullptr, nullptr);
    return s;
}

// Maps a textual spdlog level ("trace"/"debug"/"info"/"warn"/"error"/...) to
// the enum. Used by `--log-level`. Unknown strings fall back to info.
spdlog::level::level_enum parse_log_level(const std::string& s) {
    const std::string l = s;  // already lowercase input expected; normalize anyway
    std::string low;
    low.reserve(l.size());
    for (char c : l) low.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
    if (low == "trace")   return spdlog::level::trace;
    if (low == "debug")   return spdlog::level::debug;
    if (low == "info")    return spdlog::level::info;
    if (low == "warn" || low == "warning") return spdlog::level::warn;
    if (low == "error" || low == "err")     return spdlog::level::err;
    if (low == "critical" || low == "crit") return spdlog::level::critical;
    if (low == "off")      return spdlog::level::off;
    return spdlog::level::info;
}

struct Options {
    std::string  project_dir;
    std::string  shot_path;
    int          frames = -1;   // -1 = run until window closed
    std::wstring title  = L"SunsetGal";
    bool         vsync  = true;
    bool         vsync_overridden = false;  // --novsync beats "window.vsync"
    bool         fullscreen = false;        // initial fullscreen (author-config / --fullscreen)
    bool         fullscreen_overridden = false;  // --fullscreen / --windowed beat "window.fullscreen"
    bool         loose  = false;  // force loose files, ignore assets.vpk

    // Phase 7.5: window size overrides (also used to verify dynamic scaling).
    int          win_w = 0;      // --width  (0 = default 1280)
    int          win_h = 0;      // --height (0 = default 720)

    // Phase 7: enhanced CLI options.
    std::string  font_path;      // --font <path.ttf>  (overrides sg_project.json)
    float        font_size = 0;  // --font-size <px>   (0 = use default)
    bool         has_bg_color = false;
    float        bg_color_r = 0.02f, bg_color_g = 0.03f, bg_color_b = 0.06f;
    int          text_speed = 0; // --text-speed <cps>
    int          fps_cap   = 0;  // --fps <N> (0 = unlimited; default 60 when --novsync)
    bool         fps_cap_overridden = false; // --fps N was explicitly passed
    bool         pause      = false; // --pause: start in the pause menu (shot verification)
    std::string  start_mode;         // --start-mode <save|load>: force-open the slot
                                     // picker so `--shot` can verify the thumbnail grid
    bool         auto_quick_save = false; // --auto-quick-save: quick-save to slot 1 on the
    bool         crossfade = false;      // --crossfade: headless verify-ui hook (crossfade
                                         // BG.jpg -> title.png at story start)
                                     // first Story frame (headless thumbnail generation)

    // ---- Debug options (Phase 12) ---------------------------------------
    bool         debug      = false; // --debug: show the debug HUD by default
    bool         no_audio   = false; // --no-audio: mute all audio (no BGM/SFX/voice)
    bool         trace      = false; // --trace: log each new script step to the console
    std::string  log_level;          // --log-level <trace|debug|info|warn|error>

    // Phase 7 (art filters): author-configurable DEFAULTS for the player's
    // "Vignette / Sepia / Scanlines" checkboxes in the Settings overlay.
    // These seed the player's initial toggle state on a FIRST run (no
    // save/settings.json yet). Once the player flips a checkbox, their choice
    // is persisted in settings.json and overrides the author default. They are
    // purely cosmetic — they never touch game logic (see the "禁止CSS介入判定"
    // constraint). CSS file filters (assets/style.css) are applied on top,
    // gated by these same player toggles.
    bool         fx_vignette   = false; // author default for the Vignette checkbox
    bool         fx_sepia      = false; // author default for the Sepia checkbox
    bool         fx_scanlines  = false; // author default for the Scanlines checkbox
    bool         fx_hue        = false; // author default for the Hue-rotate checkbox
    bool         fx_grayscale  = false; // author default for the Grayscale checkbox
    bool         fx_invert     = false; // author default for the Invert checkbox
                                      // -v / --verbose => "debug"
};

struct Scene {
    TextureHandle bg  = sunset::kInvalidTexture;
    TextureHandle ch  = sunset::kInvalidTexture;
    TextureHandle box = sunset::kInvalidTexture;
    TextureHandle panel_tex = sunset::kInvalidTexture;  // rounded slot-card panel (9-slice)
    TextureHandle orb = sunset::kInvalidTexture;
    TextureHandle main_bg = sunset::kInvalidTexture;  // main-page background (gradient fallback)
    // Phase 8: customizable menu option-button images. Loaded from the
    // "menu" section of ui/dialogue.json. When unset, the menu falls back to
    // the solid-color button look (backward compatible).
    TextureHandle menu_btn_normal   = sunset::kInvalidTexture;
    TextureHandle menu_btn_selected = sunset::kInvalidTexture;
    NineSlice     menu_btn_slice{0, 0, 0, 0};
    FontHandle    font = sunset::kInvalidFont;  // DirectWrite-loaded font handle
    std::string   font_path;   // absolute path to the TTF font file (kept for script reload)
    std::string   last_bg, last_ch;
    // Phase 6: per-slot character texture caches (keyed by slot name).
    std::unordered_map<std::string, TextureHandle> char_tex_;
    std::unordered_map<std::string, std::string>  last_char_path_;
    // P2 crossfade: independent cache handles/paths for the two backgrounds
    // that are blended simultaneously (old fades out, new fades in).
    TextureHandle xfade_prev_tex = sunset::kInvalidTexture;
    TextureHandle xfade_new_tex  = sunset::kInvalidTexture;
    std::string   xfade_prev_path;
    std::string   xfade_new_path;
    std::string   title;
    float         angle = 0.0f;

    // CSS `ui.dialogue` colour overrides (cosmetic only). Defaults match the
    // built-in look; a parsed stylesheet may override any of them. These are
    // applied to the dialogue box texture + text draw and never touch logic.
    Color dialogue_text        = Color::kWhite;
    Color dialogue_box_bg      = Color::rgb(0.062f, 0.055f, 0.118f);  // ~#10101e
    Color dialogue_box_border  = Color::rgb(0.353f, 0.196f, 0.627f);  // ~#5a32a0

    // Phase 7.5: window-driven UI scaling. `ui_scale` is recomputed each frame
    // from the backbuffer height (1.0 == 720p design baseline) and used to scale
    // BOTH the on-screen text size AND the glyph rasterization size, so text
    // gains pixels as the window / fullscreen grows.
    float         ui_scale     = 1.0f;
    float         font_size_px = 0.0f;  // last rasterized size (reload hysteresis)

    // Phase 9: dialogue streaming (typewriter) state. `stream_line` is the full
    // line currently being revealed; `stream_chars` is the number of Unicode
    // code points revealed so far (float for smooth timing); `stream_cp_offsets`
    // maps each code point to its byte offset so we can slice UTF-8 safely.
    std::string         stream_line;
    float               stream_chars   = 0.0f;
    bool                stream_done    = true;
    bool                stream_instant = false;  // screenshots show full text
    std::vector<size_t> stream_cp_offsets;

    // Phase 6: audio handles (managed by the runtime).
    SoundHandle   bgm_handle = sunset::kInvalidSound;
    SoundHandle   sfx_handle = sunset::kInvalidSound;
    SoundHandle   voice_handle = sunset::kInvalidSound;  // Phase G3: voice

    // P2 audio: smooth BGM volume modulation state. The runtime computes a
    // combined modulation each frame (voice duck * screen-transition dip *
    // sg.bgm_fade() sweep) and applies it on top of the commanded BGM volume
    // (bgm_cmd_vol * master). Keeping it here (not in the engine) means one
    // source of truth for "what should the BGM level be right now".
    float   bgm_base_vol     = 1.0f;  // commanded BGM volume at play time
    float   bgm_mod          = 1.0f;  // last applied combined modulation
    float   bgm_duck         = 1.0f;  // current duck multiplier (1 = full)
    float   bgm_duck_target  = 1.0f;  // duck target while a voice line plays
    bool    bgm_fade_out     = false; // sg.bgm_fade() sweep in progress
    float   bgm_fade_out_t   = 0.0f;  // elapsed seconds of the sweep
    float   bgm_fade_out_dur = 1.0f;  // requested sweep duration

    // P2 BGM crossfade (sg.bgm_crossfade()): a second BGM handle is loaded and
    // faded in while the primary BGM fades out; on completion the primary is
    // stopped/released and the incoming handle is promoted to primary. Both
    // handles share the same modulation maths (duck * transition * sweep).
    SoundHandle   bgm2_handle    = sunset::kInvalidSound; // incoming BGM
    float         bgm2_base_vol  = 1.0f;  // commanded volume of incoming BGM
    float         bgm2_mod       = 1.0f;  // last applied combined modulation
    bool          bgm_xfade      = false; // crossfade sweep in progress
    float         bgm_xfade_t    = 0.0f;  // elapsed seconds of the crossfade
    float         bgm_xfade_dur  = 1.0f;  // requested crossfade duration

    // Author-configurable auto-advance (sg_project.json "auto_advance" seconds
    // per fully-revealed line; 0 = off). Timer counts up while a line is fully
    // shown and the story is waiting for input; any manual advance resets it.
    float         auto_advance = 0.0f;
    float         auto_timer   = 0.0f;

    // Phase G2: player skip mode. `skip_active` toggles via keys.skip (Tab);
    // holding keys.skip_hold (Ctrl) is a temporary skip. Fast-forwards lines
    // that are marked read (or any line while nothing is read yet) and stops
    // at the first unread line / menu / script end.
    bool          skip_active  = false;

    // Phase G3: transient on-screen toast (quick-save / quick-load feedback).
    std::string   toast_text;
    float         toast_timer = 0.0f;  // seconds remaining (0 = hidden)

    // Phase G3.1: save-slot thumbnails. `save_pending_slot` (>0) requests a
    // frame capture right after this frame is presented (the SaveSlots
    // overlay is skipped that one frame so the shot shows the frozen scene);
    // `thumb_tex` caches the loaded slot thumbnail textures per slot so the
    // picker does not re-decode PNGs every frame.
    int       save_pending_slot = 0;
    std::unordered_map<int, sunset::TextureHandle> thumb_tex;

    // Video playback (OP/ED).
    sunset::TextureHandle video_tex = sunset::kInvalidTexture;
    bool  video_playing = false;
    int   video_w = 0;
    int   video_h = 0;
    double video_fps = 30.0;
    double video_frame_timer = 0.0;

    // ---- Image layers (independent of character slots) --------------------
    // sg.image(name, path, x, y, w, h, z) adds/replaces a layer;
    // sg.remove_image(name) hides it; sg.clear_images() removes all.
    // Drawn in z-order (low z = background, high z = foreground).
    struct ImageLayer {
        std::string name;
        std::string path;
        sunset::TextureHandle tex = sunset::kInvalidTexture;
        float x = 0.0f, y = 0.0f;   // 0..1 normalized position (top-left)
        float w = 0.0f, h = 0.0f;   // 0..1 normalized size (0 = auto)
        int z = 0;                   // layer depth (higher = on top)
        bool visible = false;
    };
    std::vector<ImageLayer> image_layers;

    // ---- Background animation (pan / zoom / Ken Burns) --------------------
    struct BgAnimState {
        // Pan: slide the background texture by (dx, dy) over duration seconds.
        float pan_x = 0.0f, pan_y = 0.0f;
        float pan_target_x = 0.0f, pan_target_y = 0.0f;
        float pan_timer = 0.0f, pan_duration = 0.0f;
        bool  pan_active = false;
        // Zoom: scale the background texture over duration seconds.
        float zoom_scale = 1.0f;
        float zoom_target = 1.0f;
        float zoom_timer = 0.0f, zoom_duration = 0.0f;
        bool  zoom_active = false;
    };
    BgAnimState bg_anim;

    // ---- Screen filter effects ---------------------------------------------
    // sg.set_filter(type, intensity) changes the full-screen overlay.
    // Types: "none", "grayscale", "sepia", "vignette".
    enum class FilterType { None, Grayscale, Sepia, Vignette };
    FilterType filter_type = FilterType::None;
    float      filter_intensity = 1.0f;
};

// CG Gallery entry (viewed in the CG Gallery overlay).
struct CgEntry {
    std::string label;
    std::string image;
    bool unlocked = false;
};

// Music Room track entry.
struct MusicTrack {
    std::string label;
    std::string path;
};

// Voice Gallery entry (voice clip for replay).
struct VoiceEntry {
    std::string label;
    std::string path;
    bool unlocked = false;
};

// Minimal JSON string lookup ("key": "value") — enough for sg_project.json.
std::string json_str_value(const std::string& json, const std::string& key) {
    const std::string pat = "\"" + key + "\"";
    auto pos = json.find(pat);
    if (pos == std::string::npos) return {};
    pos = json.find(':', pos);
    if (pos == std::string::npos) return {};
    pos = json.find('"', pos);
    if (pos == std::string::npos) return {};
    const auto end = json.find('"', pos + 1);
    if (end == std::string::npos) return {};
    return json.substr(pos + 1, end - pos - 1);
}

// Extracts the "[ ... ]" array value for `key` (balanced brackets). Returns
// "" if not found. Used for the top-level "buttons" array in main_page.json.
std::string json_array_value(const std::string& json, const std::string& key) {
    const std::string pat = "\"" + key + "\"";
    auto pos = json.find(pat);
    if (pos == std::string::npos) return {};
    pos = json.find('[', pos);
    if (pos == std::string::npos) return {};
    int depth = 0;
    for (size_t i = pos; i < json.size(); ++i) {
        if (json[i] == '[') ++depth;
        else if (json[i] == ']') {
            --depth;
            if (depth == 0) return json.substr(pos, i - pos + 1);
        }
    }
    return {};
}

// Splits an array text ("[ {...}, {...} ]") into its top-level {...} objects.
std::vector<std::string> json_extract_objects(const std::string& arr) {
    std::vector<std::string> out;
    int depth = 0;
    size_t start = 0;
    for (size_t i = 0; i < arr.size(); ++i) {
        if (arr[i] == '{') {
            if (depth == 0) start = i;
            ++depth;
        } else if (arr[i] == '}') {
            --depth;
            if (depth == 0) out.push_back(arr.substr(start, i - start + 1));
        }
    }
    return out;
}

// Parses "#RRGGBB" or "#AARRGGBB" (alpha ignored) into a Color. Returns
// `fallback` if the string is not a recognizable hex color.
sunset::Color parse_hex_color(const std::string& hex, sunset::Color fallback) {
    if (hex.size() < 7 || hex[0] != '#') return fallback;
    auto hv = [](char c) -> int {
        c = static_cast<char>(tolower(static_cast<unsigned char>(c)));
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        return 0;
    };
    int r, g, b;
    if (hex.size() >= 9) {  // #AARRGGBB
        r = (hv(hex[3]) << 4) | hv(hex[4]);
        g = (hv(hex[5]) << 4) | hv(hex[6]);
        b = (hv(hex[7]) << 4) | hv(hex[8]);
    } else {  // #RRGGBB
        r = (hv(hex[1]) << 4) | hv(hex[2]);
        g = (hv(hex[3]) << 4) | hv(hex[4]);
        b = (hv(hex[5]) << 4) | hv(hex[6]);
    }
    return sunset::Color::rgb(r / 255.0f, g / 255.0f, b / 255.0f);
}

// Soft drop shadow faked with a few stacked, offset, low-alpha dark rects
// (the renderer has no blur / gradient primitive). Purely additive — it never
// moves or resizes anything, so hit-testing is unaffected. `strength` ~0.5..1.5
// scales the offset distance and darkness.
static void draw_soft_shadow(Renderer& ren, float x, float y, float w, float h,
                             float F, float strength = 1.0f) {
    const float step   = 4.0f * F * strength;
    const float base_a = 0.15f * strength;
    for (int i = 4; i >= 1; --i) {
        const float o = step * static_cast<float>(i);
        const float a = base_a / static_cast<float>(i);
        ren.draw_rect(x + o * 0.5f, y + o, w, h, Color::rgba(0.0f, 0.0f, 0.0f, a));
    }
}

int json_int_value(const std::string& json, const std::string& key, int default_val) {
    const std::string pat = "\"" + key + "\"";
    auto pos = json.find(pat);
    if (pos == std::string::npos) return default_val;
    pos = json.find(':', pos);
    if (pos == std::string::npos) return default_val;
    pos = json.find_first_of("0123456789-", pos);
    if (pos == std::string::npos) return default_val;
    char* end = nullptr;
    const long val = std::strtol(json.c_str() + pos, &end, 10);
    if (end == json.c_str() + pos) return default_val;
    return static_cast<int>(val);
}

float json_float_value(const std::string& json, const std::string& key, float default_val) {
    const std::string pat = "\"" + key + "\"";
    auto pos = json.find(pat);
    if (pos == std::string::npos) return default_val;
    pos = json.find(':', pos);
    if (pos == std::string::npos) return default_val;
    pos = json.find_first_of("0123456789.-", pos);
    if (pos == std::string::npos) return default_val;
    char* end = nullptr;
    const double val = std::strtod(json.c_str() + pos, &end);
    if (end == json.c_str() + pos) return default_val;
    return static_cast<float>(val);
}

// Parses a top-level boolean "key": true|false (quoted or unquoted).
bool json_bool_value(const std::string& json, const std::string& key, bool default_val) {
    const std::string pat = "\"" + key + "\"";
    auto pos = json.find(pat);
    if (pos == std::string::npos) return default_val;
    pos = json.find(':', pos);
    if (pos == std::string::npos) return default_val;
    size_t i = pos + 1;
    while (i < json.size() && (json[i] == ' ' || json[i] == '\t')) ++i;
    if (i >= json.size()) return default_val;
    if (json[i] == '"') {  // quoted "true" / "false"
        size_t e = json.find('"', i + 1);
        if (e == std::string::npos) return default_val;
        std::string v = json.substr(i + 1, e - i - 1);
        return v == "true" || v == "True" || v == "1";
    }
    if (json.compare(i, 4, "true") == 0)  return true;
    if (json.compare(i, 5, "false") == 0) return false;
    return default_val;
}

// Parses a top-level integer array "key": [a, b, c] into a vector.
std::vector<int> json_int_array(const std::string& json, const std::string& key) {
    std::vector<int> out;
    std::string arr = json_array_value(json, key);
    if (arr.empty()) return out;
    const size_t s = arr.find('[');
    const size_t e = arr.find(']', s);
    if (s == std::string::npos || e == std::string::npos) return out;
    std::string body = arr.substr(s + 1, e - s - 1);
    std::stringstream ss(body);
    std::string tok;
    while (std::getline(ss, tok, ',')) {
        const auto b = tok.find_first_not_of(" \t\r\n");
        if (b == std::string::npos) continue;
        const auto en = tok.find_last_not_of(" \t\r\n");
        tok = tok.substr(b, en - b + 1);
        try { out.push_back(std::stoi(tok)); } catch (...) {}
    }
    return out;
}

// ---------------------------------------------------------------------------

// Extracts the "{ ... }" object value for `key` (balanced braces). Returns
// "" if not found. Used for nested config blocks like "menu" / "nine_slice".
std::string json_object_value(const std::string& json, const std::string& key) {
    const std::string pat = "\"" + key + "\"";
    auto pos = json.find(pat);
    if (pos == std::string::npos) return {};
    pos = json.find('{', pos);
    if (pos == std::string::npos) return {};
    int depth = 0;
    for (size_t i = pos; i < json.size(); ++i) {
        if (json[i] == '{') ++depth;
        else if (json[i] == '}') {
            --depth;
            if (depth == 0) return json.substr(pos, i - pos + 1);
        }
    }
    return {};
}

std::string read_file(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    if (!in) return {};
    std::ostringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

// ---------------------------------------------------------------------------
// Phase 6: handle audio commands from the script host.
// ---------------------------------------------------------------------------
void handle_audio_commands(AudioEngine& audio, ResourceArchive& res, Scene& scene,
                           ScriptHost& script, bool audio_enabled = true) {
    // --no-audio: drain the script command queues without producing sound so
    // they don't pile up, then bail out (the scene stays silent).
    if (!audio_enabled) {
        script.pop_bgm_command();
        script.pop_sfx_command();
        script.pop_voice_command();
        script.pop_bgm_fade_command();
        script.pop_bgm_xfade_command();
        return;
    }
    // BGM command.
    std::string bgm_cmd = script.pop_bgm_command();
    if (!bgm_cmd.empty()) {
        if (bgm_cmd == "stop") {
            if (scene.bgm_handle != sunset::kInvalidSound) {
                audio.stop(scene.bgm_handle);
                audio.release(scene.bgm_handle);
                scene.bgm_handle = sunset::kInvalidSound;
                // P2: clear modulation state so a later BGM starts clean.
                scene.bgm_base_vol = 1.0f;
                scene.bgm_mod = 1.0f;
                scene.bgm_duck = 1.0f;
                scene.bgm_duck_target = 1.0f;
                scene.bgm_fade_out = false;
                spdlog::info("[Demo] BGM stopped by script");
            }
            // P2: also cancel any in-flight crossfade (incoming BGM).
            if (scene.bgm2_handle != sunset::kInvalidSound) {
                audio.stop(scene.bgm2_handle);
                audio.release(scene.bgm2_handle);
                scene.bgm2_handle = sunset::kInvalidSound;
            }
            scene.bgm_xfade = false;
        } else if (bgm_cmd.compare(0, 5, "play:") == 0) {
            const std::string path = bgm_cmd.substr(5);
            const float vol = script.bgm_volume();

            // Stop current BGM first.
            if (scene.bgm_handle != sunset::kInvalidSound) {
                audio.stop(scene.bgm_handle);
                audio.release(scene.bgm_handle);
                scene.bgm_handle = sunset::kInvalidSound;
            }
            // P2: cancel any in-flight crossfade before loading the new primary.
            if (scene.bgm2_handle != sunset::kInvalidSound) {
                audio.stop(scene.bgm2_handle);
                audio.release(scene.bgm2_handle);
                scene.bgm2_handle = sunset::kInvalidSound;
            }
            scene.bgm_xfade = false;

            // Try loading from archive, then loose files.
            if (auto data = res.read(path)) {
                scene.bgm_handle = audio.load_mem(data->data(), data->size(), SoundType::BGM);
            } else {
                scene.bgm_handle = audio.load(path, SoundType::BGM);
            }
            if (scene.bgm_handle != sunset::kInvalidSound) {
                const float master = script.master_volume();
                // P2: record the commanded volume; a fresh BGM also clears any
                // lingering duck / fade-out so modulation starts clean.
                scene.bgm_base_vol    = vol * master;
                scene.bgm_mod         = 1.0f;
                scene.bgm_duck        = 1.0f;
                scene.bgm_duck_target = 1.0f;
                scene.bgm_fade_out    = false;
                audio.set_volume(scene.bgm_handle, scene.bgm_base_vol);
                audio.play(scene.bgm_handle, true);
                spdlog::info("[Demo] BGM '{}' playing (vol={})", path, vol);
            } else {
                spdlog::warn("[Demo] BGM '{}' not found", path);
            }
        }
    }

    // P2: BGM fade-out request (sg.bgm_fade()). Start a sweep that the per-frame
    // modulation update drives to silence and then stops the handle.
    {
        std::string bgm_fade_cmd = script.pop_bgm_fade_command();
        if (!bgm_fade_cmd.empty() && bgm_fade_cmd == "out") {
            if (scene.bgm_handle != sunset::kInvalidSound) {
                scene.bgm_fade_out     = true;
                scene.bgm_fade_out_t   = 0.0f;
                scene.bgm_fade_out_dur = (std::max)(0.05f, script.bgm_fade_secs());
                spdlog::info("[Demo] BGM fade-out requested ({}s)", scene.bgm_fade_out_dur);
            } else {
                spdlog::info("[Demo] bgm_fade ignored: no BGM playing");
            }
        }
    }

    // P2: BGM crossfade request (sg.bgm_crossfade()). The old primary BGM keeps
    // playing; we load the new track into bgm2 at volume 0 and sweep both: old
    // fades to silence, new fades up to bgm_xfade_vol. When no BGM is playing
    // the runtime falls back to an immediate (no-sweep) play of the new track.
    {
        std::string bgm_xfade_cmd = script.pop_bgm_xfade_command();
        if (!bgm_xfade_cmd.empty() && bgm_xfade_cmd.compare(0, 6, "xfade:") == 0) {
            const std::string path = bgm_xfade_cmd.substr(6);

            if (scene.bgm_handle == sunset::kInvalidSound) {
                // No current BGM: behave like an immediate play (no sweep).
                const float vol = script.bgm_xfade_vol();
                // Stop any dangling incoming handle first.
                if (scene.bgm2_handle != sunset::kInvalidSound) {
                    audio.stop(scene.bgm2_handle);
                    audio.release(scene.bgm2_handle);
                    scene.bgm2_handle = sunset::kInvalidSound;
                }
                SoundHandle h = sunset::kInvalidSound;
                if (auto data = res.read(path)) {
                    h = audio.load_mem(data->data(), data->size(), SoundType::BGM);
                } else {
                    h = audio.load(path, SoundType::BGM);
                }
                if (h != sunset::kInvalidSound) {
                    const float master = script.master_volume();
                    scene.bgm_handle    = h;
                    scene.bgm_base_vol  = vol * master;
                    scene.bgm_mod       = 1.0f;
                    scene.bgm_duck      = 1.0f;
                    scene.bgm_duck_target = 1.0f;
                    scene.bgm_fade_out  = false;
                    scene.bgm_xfade     = false;
                    audio.set_volume(h, scene.bgm_base_vol);
                    audio.play(h, true);
                    spdlog::info("[Demo] BGM crossfade -> immediate play '{}' (no prior BGM)", path);
                } else {
                    spdlog::warn("[Demo] BGM crossfade target '{}' not found", path);
                }
            } else {
                // There is a primary BGM: cancel any previous incoming handle,
                // load the new track at vol 0, and start the crossfade sweep.
                if (scene.bgm2_handle != sunset::kInvalidSound) {
                    audio.stop(scene.bgm2_handle);
                    audio.release(scene.bgm2_handle);
                    scene.bgm2_handle = sunset::kInvalidSound;
                }
                SoundHandle h = sunset::kInvalidSound;
                if (auto data = res.read(path)) {
                    h = audio.load_mem(data->data(), data->size(), SoundType::BGM);
                } else {
                    h = audio.load(path, SoundType::BGM);
                }
                if (h != sunset::kInvalidSound) {
                    const float vol   = script.bgm_xfade_vol();
                    const float master = script.master_volume();
                    scene.bgm2_handle   = h;
                    scene.bgm2_base_vol = vol * master;
                    scene.bgm2_mod      = 1.0f;
                    audio.set_volume(h, 0.0f);  // start silent, sweep up
                    audio.play(h, true);
                    scene.bgm_xfade      = true;
                    scene.bgm_xfade_t    = 0.0f;
                    scene.bgm_xfade_dur  = (std::max)(0.05f, script.bgm_xfade_secs());
                    // A crossfade supersedes a pending fade-out on the primary.
                    scene.bgm_fade_out   = false;
                    spdlog::info("[Demo] BGM crossfade '{}' started ({}s)", path, scene.bgm_xfade_dur);
                } else {
                    spdlog::warn("[Demo] BGM crossfade target '{}' not found", path);
                }
            }
        }
    }

    // SFX command.
    std::string sfx_cmd = script.pop_sfx_command();
    if (!sfx_cmd.empty() && sfx_cmd.compare(0, 5, "play:") == 0) {
        const std::string path = sfx_cmd.substr(5);
        const float vol = script.sfx_volume();

        if (scene.sfx_handle != sunset::kInvalidSound) {
            audio.stop(scene.sfx_handle);
            audio.release(scene.sfx_handle);
        }

        SoundHandle h = sunset::kInvalidSound;
        if (auto data = res.read(path)) {
            h = audio.load_mem(data->data(), data->size(), SoundType::SE);
        } else {
            h = audio.load(path, SoundType::SE);
        }
        if (h != sunset::kInvalidSound) {
            const float master = script.master_volume();
            audio.set_volume(h, vol * master);
            audio.play(h, false);
            scene.sfx_handle = h;
            spdlog::info("[Demo] SFX '{}' playing (vol={})", path, vol);
        } else {
            spdlog::warn("[Demo] SFX '{}' not found", path);
        }
    }

    // Voice command (Phase G3): one-shot character voice on its own channel.
    // A new voice line replaces any still-playing one.
    std::string voice_cmd = script.pop_voice_command();
    if (!voice_cmd.empty() && voice_cmd.compare(0, 5, "play:") == 0) {
        const std::string path = voice_cmd.substr(5);
        if (scene.voice_handle != sunset::kInvalidSound) {
            audio.stop(scene.voice_handle);
            audio.release(scene.voice_handle);
        }
        SoundHandle h = sunset::kInvalidSound;
        if (auto data = res.read(path)) {
            h = audio.load_mem(data->data(), data->size(), SoundType::SE);
        } else {
            h = audio.load(path, SoundType::SE);
        }
        if (h != sunset::kInvalidSound) {
            const float master = script.master_volume();
            audio.set_volume(h, master);
            audio.play(h, false);
            scene.voice_handle = h;
            // P2: duck the BGM while this voice line plays; the per-frame
            // modulation restores it to full once the voice finishes.
            scene.bgm_duck_target = 0.35f;
            spdlog::info("[Demo] Voice '{}' playing", path);
        } else {
            spdlog::warn("[Demo] Voice '{}' not found", path);
        }
    }
}

// ---------------------------------------------------------------------------
// P2: per-frame BGM volume modulation (audio fade / BGM cross).
// Combines the following factors into the final BGM level(s):
//   1. duck       — BGM dips while a character voice line plays, restored after.
//   2. transition  — during a screen fade (to/from black) the BGM follows the
//                    picture (音画同步淡入淡出). A background crossfade leaves the
//                    BGM untouched (it carries no black frame to sync against).
//   3. crossfade   — sg.bgm_crossfade(): old primary fades out (1-s) while the
//                    new track fades in (s); on completion the new track is
//                    promoted to primary and the old handle is stopped+released.
//   4. fade-out    — sg.bgm_fade(secs) sweeps the current BGM to silence, then
//                    stops it. A crossfade supersedes a pending fade-out.
// Results are applied on top of the commanded BGM volume and only pushed to the
// voice when they actually change (avoids per-frame churn).
// ---------------------------------------------------------------------------
void update_audio_modulation(AudioEngine& audio, Scene& scene, ScriptHost& script,
                             float dt, bool audio_enabled) {
    if (!audio_enabled) return;
    if (scene.bgm_handle == sunset::kInvalidSound) return;

    // 1. Voice duck: keep BGM ducked while the voice line is still rendering;
    //    once it finishes, restore the duck target to full.
    if (scene.voice_handle != sunset::kInvalidSound &&
        !audio.is_playing(scene.voice_handle)) {
        scene.bgm_duck_target = 1.0f;  // voice finished -> unduck
    }
    // Exponential smoothing toward the duck target (time constant ~50ms).
    const float k = 1.0f - std::exp(-dt / 0.05f);
    scene.bgm_duck += (scene.bgm_duck_target - scene.bgm_duck) * k;
    if (scene.bgm_duck < 0.0f) scene.bgm_duck = 0.0f;
    else if (scene.bgm_duck > 1.0f) scene.bgm_duck = 1.0f;

    // 2. Screen-transition dip (solid fade_out / fade_in only; crossfade keeps BGM).
    float trans = 1.0f;
    if (script.fade_active() && !script.fade_crossfade()) {
        trans = 1.0f - script.fade_alpha();
    }

    // Defensive: a crossfade with no incoming handle is meaningless — cancel it
    // so the primary keeps playing at full (better than fading to silence).
    if (scene.bgm_xfade && scene.bgm2_handle == sunset::kInvalidSound) {
        scene.bgm_xfade = false;
    }

    // 3. Crossfade envelope s (0 = old only, 1 = new only). smoothstep.
    float s = 1.0f;
    if (scene.bgm_xfade) {
        scene.bgm_xfade_t += dt;
        const float t = (std::min)(1.0f, scene.bgm_xfade_t / scene.bgm_xfade_dur);
        s = t * t * (3.0f - 2.0f * t);  // smoothstep
        if (t >= 1.0f) {
            // Sweep done: stop + release the old primary, promote incoming -> primary.
            if (scene.bgm_handle != sunset::kInvalidSound) {
                audio.stop(scene.bgm_handle);
                audio.release(scene.bgm_handle);
            }
            scene.bgm_handle   = scene.bgm2_handle;
            scene.bgm_base_vol = scene.bgm2_base_vol;
            scene.bgm_mod      = 1.0f;
            scene.bgm2_handle  = sunset::kInvalidSound;
            scene.bgm_xfade    = false;
            spdlog::info("[Demo] BGM crossfade completed; new track promoted to primary");
        }
    }

    // 4. sg.bgm_fade() sweep on the *current* primary (silence + stop). A
    //    crossfade supersedes it, so only run when no crossfade is active.
    float fadeout = 1.0f;
    if (scene.bgm_fade_out && !scene.bgm_xfade) {
        scene.bgm_fade_out_t += dt;
        const float t = (std::min)(1.0f, scene.bgm_fade_out_t / scene.bgm_fade_out_dur);
        const float sm = t * t * (3.0f - 2.0f * t);  // smoothstep
        fadeout = 1.0f - sm;
        if (t >= 1.0f) {
            audio.stop(scene.bgm_handle);
            audio.release(scene.bgm_handle);
            scene.bgm_handle = sunset::kInvalidSound;
            scene.bgm_fade_out = false;
            scene.bgm_duck = 1.0f;
            scene.bgm_duck_target = 1.0f;
            scene.bgm_mod = 1.0f;
            spdlog::info("[Demo] BGM faded out and stopped");
            return;  // handle now invalid; nothing more to apply this frame
        }
    }

    // 5. Combine + apply (clamped to [0,1], only on real change). During a
    //    crossfade the old BGM uses (1-s) and the incoming new BGM uses s;
    //    otherwise just the primary at fadeout.
    const float bus = scene.bgm_duck * trans;
    if (scene.bgm_xfade && scene.bgm2_handle != sunset::kInvalidSound) {
        const float old_mod = bus * (1.0f - s) * fadeout;
        const float new_mod = bus * s;
        if (std::fabs(old_mod - scene.bgm_mod) > 0.001f) {
            scene.bgm_mod = old_mod;
            const float v = (std::max)(0.0f, (std::min)(1.0f, scene.bgm_base_vol * old_mod));
            audio.set_volume(scene.bgm_handle, v);
        }
        if (std::fabs(new_mod - scene.bgm2_mod) > 0.001f) {
            scene.bgm2_mod = new_mod;
            const float v = (std::max)(0.0f, (std::min)(1.0f, scene.bgm2_base_vol * new_mod));
            audio.set_volume(scene.bgm2_handle, v);
        }
    } else {
        const float mod = bus * fadeout;
        if (std::fabs(mod - scene.bgm_mod) > 0.001f) {
            scene.bgm_mod = mod;
            const float v = (std::max)(0.0f, (std::min)(1.0f, scene.bgm_base_vol * mod));
            audio.set_volume(scene.bgm_handle, v);
        }
    }
}

// ---------------------------------------------------------------------------
// Phase 12: debug HUD overlay (--debug / F3 toggle).
// Draws a semi-transparent panel with live engine + script state for debugging.
// ---------------------------------------------------------------------------
void draw_debug_hud(Renderer& ren, Scene& scene, ScriptHost& script,
                    const Options& opt, const char* mode_name, float fps) {
    if (scene.font == sunset::kInvalidFont) return;  // need a font to draw text
    const float us = scene.ui_scale;
    const float pad = 10.0f * us;
    const float lh  = 18.0f * us;     // line height
    const float fs  = 15.0f * us;     // font size
    const float x   = pad;
    const float y0  = pad;

    const auto v = sunset::engine_version();
    std::vector<std::string> lines;
    char buf[128];

    std::snprintf(buf, sizeof(buf), "SunsetGal %d.%d.%d  [%s]",
                  v.major, v.minor, v.patch, mode_name);
    lines.push_back(buf);

    std::snprintf(buf, sizeof(buf), "FPS %.1f  res %dx%d  vsync %s",
                  fps, ren.width(), ren.height(), opt.vsync ? "on" : "off");
    lines.push_back(buf);

    std::snprintf(buf, sizeof(buf), "step %d  read %zu  skip %s",
                  script.step_index(), script.read_count(),
                  scene.skip_active ? "on" : "off");
    lines.push_back(buf);

    lines.push_back("script: " + fs::path(script.script_path()).filename().string());
    lines.push_back("speaker: " + script.speaker());
    std::string line = script.line();
    if (line.size() > 60) line = line.substr(0, 60) + "...";
    lines.push_back("line: " + line);
    lines.push_back("bg: " + scene.last_bg + "  char: " + scene.last_ch);
    if (script.menu_active())
        lines.push_back(std::to_string(script.menu_choices().size()) + " menu options");

    const auto vars = script.vars();
    if (!vars.empty()) {
        std::string vs;
        for (size_t i = 0; i < vars.size() && i < 6; ++i) {
            if (i) vs += ", ";
            vs += vars[i].first + "=" + std::to_string(vars[i].second);
        }
        lines.push_back("vars: " + vs);
    }
    lines.push_back(std::string("audio ") + (opt.no_audio ? "muted" : "on") +
                    "  trace " + (opt.trace ? "on" : "off"));
    lines.push_back("F3: toggle HUD");

    // Panel size from the longest line.
    float maxw = 0.0f;
    for (const auto& l : lines)
        maxw = (std::max)(maxw, ren.text_width(scene.font, l.c_str(), fs));
    const float panel_w = maxw + pad * 2.0f;
    const float panel_h = lh * static_cast<float>(lines.size()) + pad * 2.0f;
    ren.draw_rect(x, y0, panel_w, panel_h, Color::rgba(0.0f, 0.0f, 0.0f, 0.55f));
    float yy = y0 + pad;
    for (const auto& l : lines) {
        ren.draw_text(scene.font, l.c_str(), x + pad, yy, fs,
                      Color::rgba(0.7f, 1.0f, 0.8f, 0.95f));  // light green debug text
        yy += lh;
    }
}

// ---------------------------------------------------------------------------
// Phase 7: handle script commands (font, window title, screenshot, etc.)
// ---------------------------------------------------------------------------
void handle_script_commands(ScriptHost& script, Renderer& ren,
                            FontRenderer& fonts, Scene& scene,
                            const fs::path& project_root) {
    // Font change.
    std::string font_cmd = script.pop_font_command();
    if (!font_cmd.empty()) {
        // Format: "path|size"
        const auto pipe = font_cmd.find('|');
        std::string font_path = font_cmd.substr(0, pipe);
        float size_px = kBaseFontPx;
        if (pipe != std::string::npos) {
            size_px = static_cast<float>(std::atoi(font_cmd.c_str() + pipe + 1));
            if (size_px < 8.0f) size_px = 26.0f;
        }
        // Resolve relative path against project root.
        fs::path resolved = font_path;
        if (!resolved.is_absolute()) {
            resolved = project_root / font_path;
        }
        // Convert the resolved wide path back to UTF-8. The FontRenderer then
        // converts UTF-8 -> UTF-16 via CP_UTF8, so CJK directories round-trip
        // correctly. resolved.string() would return the system code page (GBK)
        // on this machine, breaking CreateFontFileReference.
        scene.font_path = wide_to_utf8(resolved.wstring());
        // Keep the rasterization size in lockstep with the current window scale.
        size_px *= scene.ui_scale;
        const FontHandle h = fonts.load_font(scene.font_path.c_str(), size_px);
        if (h == sunset::kInvalidFont) {
            spdlog::error("[Runtime] Failed to reload font: {}", scene.font_path);
        } else {
            scene.font = h;
            scene.font_size_px = size_px;
            spdlog::info("[Runtime] Font changed to '{}' @ {:.1f}px (scale {:.2f})",
                         font_path, size_px, scene.ui_scale);
        }
    }

    // Window title change.
    std::string title_cmd = script.pop_window_title_command();
    if (!title_cmd.empty()) {
        scene.title = title_cmd;
        spdlog::info("[Runtime] Window title set to '{}'", title_cmd);
    }

    // Screenshot request from script (Phase 7).
    std::string ss_path = script.pop_screenshot_path();
    if (!ss_path.empty()) {
        // Resolve relative path against project root.
        fs::path ss_file = ss_path;
        if (!ss_file.is_absolute()) {
            ss_file = project_root / ss_path;
        }
        std::vector<std::uint8_t> px;
        if (ren.capture_frame(px)) {
            const bool ok = sunset_runtime::save_png_rgba(
                ss_file.wstring(), ren.width(), ren.height(), px);
            if (ok) {
                spdlog::info("[Runtime] script screenshot saved: {}", ss_file.string());
            } else {
                spdlog::error("[Runtime] failed to write script screenshot: {}", ss_file.string());
            }
        } else {
            spdlog::error("[Runtime] failed to capture frame for screenshot");
        }
    }

    // Video command (OP/ED playback).
    std::string video_cmd = script.pop_video_command();
    if (!video_cmd.empty()) {
        if (video_cmd.substr(0, 5) == "play:") {
            std::string vpath = video_cmd.substr(5);
            // Resolve relative path against project root.
            fs::path video_file = vpath;
            if (!video_file.is_absolute()) {
                video_file = project_root / vpath;
            }
            // Close any previous video.
            if (scene.video_tex != sunset::kInvalidTexture) {
                ren.release_texture(scene.video_tex);
                scene.video_tex = sunset::kInvalidTexture;
            }
            sunset::video::close_video();

            sunset::video::VideoInfo vinfo;
            if (sunset::video::open_video(video_file.string(), vinfo)) {
                // Create a black RGBA texture of the video's dimensions.
                std::vector<std::uint8_t> black(
                    static_cast<size_t>(vinfo.width) * vinfo.height * 4, 0);
                scene.video_tex = ren.create_texture_rgba(
                    vinfo.width, vinfo.height, black.data());
                scene.video_w = vinfo.width;
                scene.video_h = vinfo.height;
                scene.video_fps = vinfo.fps;
                scene.video_frame_timer = 0.0;
                scene.video_playing = true;
                spdlog::info("[Runtime] Video started: {} ({}x{} @ {:.2f} fps)",
                             vpath, vinfo.width, vinfo.height, vinfo.fps);
            } else {
                spdlog::error("[Runtime] Failed to open video: {}", vpath);
            }
        } else if (video_cmd == "stop") {
            sunset::video::close_video();
            scene.video_playing = false;
            if (scene.video_tex != sunset::kInvalidTexture) {
                ren.release_texture(scene.video_tex);
                scene.video_tex = sunset::kInvalidTexture;
            }
        }
    }
}

// ---------------------------------------------------------------------------
// Phase 7.5: window-driven font scaling.
// ---------------------------------------------------------------------------
float clampf(float v, float lo, float hi) {
    return v < lo ? lo : (v > hi ? hi : v);
}

// Map a backbuffer height to a UI scale factor. 1.0 == kDesignHeight; grows
// with the window / fullscreen, clamped so extremes don't blow up the atlas.
float compute_ui_scale(int height) {
    const float s = (height > 0) ? static_cast<float>(height) / kDesignHeight : 1.0f;
    return clampf(s, kMinUiScale, kMaxUiScale);
}

// (Re)load the scene font at a window-scaled rasterization size. Because the
// glyph atlas resolution scales with the window, text stays crisp (more source
// pixels) at any on-screen size.
bool reload_scene_font(FontRenderer& fonts, Scene& s, const Options& opt, float scale) {
    const float base = (opt.font_size > 0.0f) ? opt.font_size : kBaseFontPx;
    const float size = base * scale;
    const FontHandle h = fonts.load_font(s.font_path.c_str(), size);
    if (h == sunset::kInvalidFont) {
        spdlog::error("[Runtime] font reload failed @ {:.1f}px (scale {:.2f})", size, scale);
        return false;
    }
    s.font = h;
    s.font_size_px = size;
    spdlog::info("[Runtime] font reloaded: {} @ {:.1f}px (scale {:.2f})",
                 s.font_path, size, scale);
    return true;
}

// Procedural fallbacks ------------------------------------------------------

TextureHandle make_gradient_bg(Renderer& ren, int w, int h) {
    std::vector<std::uint8_t> px(static_cast<size_t>(w) * h * 4);
    const float cx_f = static_cast<float>(w) * 0.5f;
    const float cy_f = static_cast<float>(h) * 0.35f;
    const float max_dist = std::sqrt(cx_f * cx_f + cy_f * cy_f);
    for (int y = 0; y < h; ++y) {
        const float t = static_cast<float>(y) / static_cast<float>(h);
        // Sky gradient: warmer at top, cooler at bottom.
        float r = 0.18f + 0.50f * (1.0f - t);
        float g = 0.08f + 0.30f * (1.0f - t * t);
        float b = 0.35f + 0.40f * (1.0f - t);
        for (int x = 0; x < w; ++x) {
            // Vignette: darken edges.
            const float dx = static_cast<float>(x) - cx_f;
            const float dy = static_cast<float>(y) - cy_f;
            const float dist = std::sqrt(dx * dx + dy * dy);
            const float vig = 1.0f - 0.45f * (dist / max_dist);
            auto* p = px.data() + (static_cast<size_t>(y) * w + x) * 4;
            p[0] = static_cast<std::uint8_t>((std::min)(255.0f, r * 255.0f * vig));
            p[1] = static_cast<std::uint8_t>((std::min)(255.0f, g * 255.0f * vig));
            p[2] = static_cast<std::uint8_t>((std::min)(255.0f, b * 255.0f * vig));
            p[3] = 255;
        }
    }
    // Decorative light orb (warm glow).
    const int cx = w / 2, cy = h / 3, rad = 80;
    for (int y = cy - rad; y < cy + rad; ++y) {
        for (int x = cx - rad; x < cx + rad; ++x) {
            if (x < 0 || x >= w || y < 0 || y >= h) continue;
            const float dx = static_cast<float>(x - cx);
            const float dy = static_cast<float>(y - cy);
            const float d2 = dx * dx + dy * dy;
            if (d2 <= static_cast<float>(rad * rad)) {
                const float falloff = 1.0f - std::sqrt(d2) / static_cast<float>(rad);
                auto* p = px.data() + (static_cast<size_t>(y) * w + x) * 4;
                p[0] = static_cast<std::uint8_t>((std::min)(255, p[0] + static_cast<int>(falloff * 60)));
                p[1] = static_cast<std::uint8_t>((std::min)(255, p[1] + static_cast<int>(falloff * 40)));
                p[2] = static_cast<std::uint8_t>((std::min)(255, p[2] + static_cast<int>(falloff * 15)));
            }
        }
    }
    return ren.create_texture_rgba(w, h, px.data());
}

TextureHandle make_dialogue_box(Renderer& ren, int w, int h, int corner,
                                Color box_bg = Color::rgb(0.062f, 0.055f, 0.118f),
                                Color box_border = Color::rgb(0.353f, 0.196f, 0.627f)) {
    std::vector<std::uint8_t> px(static_cast<size_t>(w) * h * 4);
    const auto rr = [](int x, int y, int cx, int cy, int r) {
        const int dx = x - cx, dy = y - cy;
        return dx * dx + dy * dy <= r * r;
    };
    // Border glow colour (from the CSS `ui.dialogue { box-border }` override,
    // or the built-in purple).
    const int br = static_cast<int>(box_border.r * 255.0f);
    const int bg = static_cast<int>(box_border.g * 255.0f);
    const int bb = static_cast<int>(box_border.b * 255.0f);
    for (int y = 0; y < h; ++y) {
        const float t = static_cast<float>(y) / static_cast<float>(h);
        for (int x = 0; x < w; ++x) {
            auto* p = px.data() + (static_cast<size_t>(y) * w + x) * 4;
            // Distance to nearest edge (for anti-aliasing and glow).
            const int dxe = (std::min)(x, w - 1 - x);
            const int dye = (std::min)(y, h - 1 - y);
            const int edge_dist = (std::min)(dxe, dye);
            // Check if pixel is inside the rounded rectangle.
            bool inside = true;
            if (x < corner && y < corner)
                inside = rr(x, y, corner, corner, corner);
            else if (x >= w - corner && y < corner)
                inside = rr(x, y, w - corner - 1, corner, corner);
            else if (x < corner && y >= h - corner)
                inside = rr(x, y, corner, h - corner - 1, corner);
            else if (x >= w - corner && y >= h - corner)
                inside = rr(x, y, w - corner - 1, h - corner - 1, corner);
            if (!inside) {
                p[0] = p[1] = p[2] = p[3] = 0;
                continue;
            }
            // Background: gradient from slightly lighter at top to darker at bottom.
            const float bg_t = 0.3f + 0.7f * t;
            const int r0 = static_cast<int>(box_bg.r * 255.0f);
            const int g0 = static_cast<int>(box_bg.g * 255.0f);
            const int b0 = static_cast<int>(box_bg.b * 255.0f);
            const int r1 = static_cast<int>(box_bg.r * 255.0f * 0.57f);
            const int g1 = static_cast<int>(box_bg.g * 255.0f * 0.57f);
            const int b1 = static_cast<int>(box_bg.b * 255.0f * 0.57f);
            int r_chan = static_cast<int>(r0 + (r1 - r0) * bg_t);
            int gg = static_cast<int>(g0 + (g1 - g0) * bg_t);
            int bb2 = static_cast<int>(b0 + (b1 - b0) * bg_t);
            // Soft inner top sheen: a thin lit band just under the top border.
            const float sheen = (edge_dist > 3)
                                   ? (std::max)(0.0f, 1.0f - static_cast<float>(y) / (h * 0.18f))
                                   : 0.0f;
            r_chan = static_cast<int>(r_chan + (72 - r_chan) * sheen * 0.45f);
            gg = static_cast<int>(gg + (66 - gg) * sheen * 0.45f);
            bb2 = static_cast<int>(bb2 + (112 - bb2) * sheen * 0.45f);
            p[0] = static_cast<std::uint8_t>(r_chan);
            p[1] = static_cast<std::uint8_t>(gg);
            p[2] = static_cast<std::uint8_t>(bb2);
            // Base alpha (more translucent for a floating, glassy look).
            float base_alpha = 0.80f;
            // Border glow: brighter near the edge.
            if (edge_dist <= 3) {
                const float glow = 1.0f - static_cast<float>(edge_dist) / 3.0f;
                p[0] = static_cast<std::uint8_t>(p[0] + (br - p[0]) * glow * 0.5f);
                p[1] = static_cast<std::uint8_t>(p[1] + (bg - p[1]) * glow * 0.5f);
                p[2] = static_cast<std::uint8_t>(p[2] + (bb - p[2]) * glow * 0.5f);
                base_alpha = 0.86f + 0.10f * glow;
            }
            p[3] = static_cast<std::uint8_t>(base_alpha * 255.0f);
        }
    }
    return ren.create_texture_rgba(w, h, px.data());
}

// Rounded, near-white UI panel used (9-sliced + tinted) for the save/load slot
// cards so they get true rounded corners instead of sharp rectangles. White
// base so any tint colour shows through; a 2px brighter border band reads as a
// subtle rim after tinting.
TextureHandle make_round_panel(Renderer& ren, int w, int h, int corner) {
    std::vector<std::uint8_t> px(static_cast<size_t>(w) * h * 4);
    const auto rr = [](int x, int y, int cx, int cy, int r) {
        const int dx = x - cx, dy = y - cy;
        return dx * dx + dy * dy <= r * r;
    };
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            auto* p = px.data() + (static_cast<size_t>(y) * w + x) * 4;
            bool inside = true;
            if (x < corner && y < corner)
                inside = rr(x, y, corner, corner, corner);
            else if (x >= w - corner && y < corner)
                inside = rr(x, y, w - corner - 1, corner, corner);
            else if (x < corner && y >= h - corner)
                inside = rr(x, y, corner, h - corner - 1, corner);
            else if (x >= w - corner && y >= h - corner)
                inside = rr(x, y, w - corner - 1, h - corner - 1, corner);
            if (!inside) { p[0] = p[1] = p[2] = p[3] = 0; continue; }
            const int dxe = (std::min)(x, w - 1 - x);
            const int dye = (std::min)(y, h - 1 - y);
            const int edge = (std::min)(dxe, dye);
            const int v = (edge <= 2) ? 255 : 232;
            p[0] = p[1] = p[2] = static_cast<std::uint8_t>(v);
            p[3] = 255;
        }
    }
    return ren.create_texture_rgba(w, h, px.data());
}

TextureHandle make_orb(Renderer& ren, int size) {
    std::vector<std::uint8_t> px(static_cast<size_t>(size) * size * 4);
    const int c = size / 2;
    const int rad = size / 2 - 2;
    for (int y = 0; y < size; ++y) {
        for (int x = 0; x < size; ++x) {
            auto* p = px.data() + (static_cast<size_t>(y) * size + x) * 4;
            const int dx = x - c, dy = y - c;
            const float d2 = static_cast<float>(dx * dx + dy * dy);
            if (d2 > rad * rad) continue;
            const float t = d2 / static_cast<float>(rad * rad);
            p[0] = 255; p[1] = static_cast<std::uint8_t>(220 - t * 60);
            p[2] = 90;  p[3] = 235;
        }
    }
    return ren.create_texture_rgba(size, size, px.data());
}

// Keep a named texture cached in the scene. Sources read through the resource
// archive (loose files or .vpk) and are decoded from memory (Phase 4).
TextureHandle load_cached(Renderer& ren, ResourceArchive& res,
                          TextureHandle current, const std::string& path,
                          std::string& last_path) {
    if (path.empty()) return current;
    if (path == last_path && current != sunset::kInvalidTexture) return current;
    auto data = res.read(path);
    if (!data) return current;
    const TextureHandle tex = ren.load_texture_mem(data->data(), data->size());
    if (tex != sunset::kInvalidTexture) {
        last_path = path;
        return tex;
    }
    return current;
}

// ---------------------------------------------------------------------------
// Mouse-hit geometry lives in ui_geometry.h (shared with the unit tests so
// the tested logic is exactly what the runtime uses).
// ---------------------------------------------------------------------------
using sunset_runtime::dialogue_box_hit;
using sunset_runtime::menu_option_at;
using sunset_runtime::main_page_button_at;
using sunset_runtime::pause_button_at;
using sunset_runtime::load_slot_grid_at;
using sunset_runtime::slot_page_nav_at;
using sunset_runtime::slot_grid_nav;
using sunset_runtime::MainPageButtonGeo;

// ===========================================================================
// Main page (title screen) — configurable background + user-defined buttons.
// The default look is a clean TEXT UI: a centered title with a vertical stack
// of text menu entries (selected = gold + underline). The title itself may be
// either plain text (title) OR a PNG image (title_image); the image wins when
// present. A button may still opt into an image (legacy path); otherwise it is
// pure text. Horizontal alignment: 0 = left, 1 = center (default), 2 = right.
// ===========================================================================
struct MainPageButton {
    std::string   label;                                   // text shown on the button
    std::string   action = "start";                        // "start" | "quit"
    int           align  = 1;                              // 0 left, 1 center, 2 right
    TextureHandle img_normal   = sunset::kInvalidTexture;   // optional button image
    TextureHandle img_selected = sunset::kInvalidTexture;   // optional selected image
    NineSlice     slice{0, 0, 0, 0};                       // 9-slice insets for the image
    PyObject*     py_callback = nullptr;                  // optional Python on_click (owned via INCREF)
};

struct MainPage {
    bool          loaded = false;   // true if main_page.json was found & parsed
    TextureHandle bg     = sunset::kInvalidTexture;
    std::string   title;            // big title text (optional; used if no title_image)
    Color         title_color = Color::rgb(1.0f, 0.86f, 0.55f);
    TextureHandle title_img = sunset::kInvalidTexture;  // optional PNG title
    int           title_img_w = 0, title_img_h = 0;     // native PNG size
    std::vector<MainPageButton> buttons;
    int           cursor = 0;       // currently highlighted button
    int8_t        grayscale = 0;    // saturation control: -128=gray .. 0=original .. +127=vivid
};

// Reads width/height straight from a PNG's IHDR chunk (8-byte signature +
// 4-byte length + 4-byte "IHDR" tag + 4-byte width BE + 4-byte height BE).
// Used so a title PNG can be drawn with its own aspect ratio without adding a
// texture-size query to the Renderer API. Returns false on a too-small buffer.
static bool png_dimensions(const unsigned char* data, std::size_t size,
                           int& out_w, int& out_h) {
    if (size < 24) return false;
    auto rd = [&](std::size_t off) -> std::uint32_t {
        return (static_cast<std::uint32_t>(data[off]) << 24) |
               (static_cast<std::uint32_t>(data[off + 1]) << 16) |
               (static_cast<std::uint32_t>(data[off + 2]) << 8) |
               (static_cast<std::uint32_t>(data[off + 3]));
    };
    out_w = static_cast<int>(rd(16));
    out_h = static_cast<int>(rd(20));
    return out_w > 0 && out_h > 0;
}

// ===========================================================================
// Python-driven main page (sg_main module)
// ---------------------------------------------------------------------------
// If `ui/main_page.py` exists it is executed at startup and populates `mp`
// through the injected `sg_main` module, taking precedence over the JSON
// config. Authors write REAL Python: button on_click handlers may return a
// built-in action string, or "" / None to stay on the page.
// ===========================================================================
namespace {

struct MpPyButton {
    std::string label;
    std::string action;
    int        align = 1;        // 0 left, 1 center, 2 right
    PyObject*  on_click = nullptr;  // INCREF'd at registration; owned by us
};

struct MpScriptState {
    bool        loaded     = false;
    std::string title;
    std::string title_color;
    std::string title_image;
    std::string background;
    std::string bg_color;
    int8_t      grayscale  = 0;
    std::vector<MpPyButton> buttons;
};

MpScriptState g_mp_py;

int mp_align_from_str(const std::string& s) {
    if (s == "left")  return 0;
    if (s == "right") return 2;
    return 1;
}

PyObject* mp_set_title(PyObject*, PyObject* args, PyObject* kw) {
    const char* text  = "";
    const char* color = nullptr;
    const char* image = nullptr;
    static const char* kwlist[] = {"text", "color", "image", nullptr};
    if (!PyArg_ParseTupleAndKeywords(args, kw, "|sss", (char**)kwlist,
                                     &text, &color, &image))
        return nullptr;
    g_mp_py.title = text ? text : "";
    if (color) g_mp_py.title_color = color;
    if (image) g_mp_py.title_image = image;
    PyErr_Clear();
    Py_RETURN_NONE;
}

PyObject* mp_set_title_image(PyObject*, PyObject* args) {
    const char* path = nullptr;
    if (!PyArg_ParseTuple(args, "s", &path)) return nullptr;
    if (path) g_mp_py.title_image = path;
    PyErr_Clear();
    Py_RETURN_NONE;
}

PyObject* mp_set_background(PyObject*, PyObject* args, PyObject* kw) {
    const char* path  = nullptr;
    const char* color = nullptr;
    static const char* kwlist[] = {"path", "color", nullptr};
    if (!PyArg_ParseTupleAndKeywords(args, kw, "|ss", (char**)kwlist,
                                     &path, &color))
        return nullptr;
    if (path)  g_mp_py.background = path;
    if (color) g_mp_py.bg_color   = color;
    PyErr_Clear();
    Py_RETURN_NONE;
}

PyObject* mp_set_grayscale(PyObject*, PyObject* args) {
    int v = 0;
    if (!PyArg_ParseTuple(args, "i", &v)) return nullptr;
    // Clamp to a single signed byte: -128 .. +127.
    if (v < -128) v = -128;
    if (v >  127) v =  127;
    g_mp_py.grayscale = static_cast<int8_t>(v);
    PyErr_Clear();
    Py_RETURN_NONE;
}

PyObject* mp_button(PyObject*, PyObject* args, PyObject* kw) {
    const char* label = "";
    const char* action = "";
    const char* align = "center";
    PyObject*  on_click = nullptr;
    static const char* kwlist[] = {"label", "action", "align", "on_click", nullptr};
    if (!PyArg_ParseTupleAndKeywords(args, kw, "s|ssO", (char**)kwlist,
                                     &label, &action, &align, &on_click))
        return nullptr;
    MpPyButton b;
    b.label = label ? label : "";
    b.action = action ? action : "";
    b.align = mp_align_from_str(align ? align : "center");
    if (on_click && on_click != Py_None && PyCallable_Check(on_click)) {
        b.on_click = on_click;
        Py_INCREF(on_click);
    }
    g_mp_py.buttons.push_back(std::move(b));
    PyErr_Clear();
    Py_RETURN_NONE;
}

PyObject* mp_log(PyObject*, PyObject* args) {
    const char* msg = "";
    if (!PyArg_ParseTuple(args, "s", &msg)) return nullptr;
    spdlog::info("[MainPage:Python] {}", msg ? msg : "");
    PyErr_Clear();
    Py_RETURN_NONE;
}

PyMethodDef sg_main_methods[] = {
    {"set_title",       (PyCFunction)mp_set_title,       METH_VARARGS | METH_KEYWORDS, "Set title text/color/image."},
    {"set_title_image", mp_set_title_image,             METH_VARARGS, "Set a PNG title image (wins over text)."},
    {"set_background",  (PyCFunction)mp_set_background,  METH_VARARGS | METH_KEYWORDS, "Set background path/color."},
    {"set_grayscale",   mp_set_grayscale,               METH_VARARGS, "Set saturation control (-128=gray .. 0=original .. +127=vivid)."},
    {"button",          (PyCFunction)mp_button,         METH_VARARGS | METH_KEYWORDS, "Register a main-page button."},
    {"log",             mp_log,                         METH_VARARGS, "Log a message from the main-page script."},
    {nullptr, nullptr, 0, nullptr},
};

PyModuleDef sg_main_module_def = {
    PyModuleDef_HEAD_INIT, "sg_main",
    "SunsetGal main-page Python API.", -1, sg_main_methods,
};

}  // namespace

// Executes the main-page script and fills `mp` from the declarations.
// Returns true if a Python main page was loaded (precedence over JSON).
//
// Two sources are supported:
//   * Packaging model — when `root/game.pyd` exists, the main page is imported
//     from `main_page_module` (default "ui.main_page") inside that compiled
//     container; importing runs its module-level `sg_main.*` calls.
//   * Dev fallback — `root/ui/main_page.py` is compiled and exec'd.
bool load_main_page_script(Renderer& ren, ResourceArchive& res,
                           const fs::path& root, MainPage& mp,
                           const std::string& main_page_module) {
    const fs::path pyd = root / "game.pyd";
    const fs::path pyd_dir = root / "game";
    const bool use_pkg = fs::exists(pyd) || fs::is_directory(pyd_dir);
    // Plaintext fallback requires the .py file to exist.
    if (!use_pkg && !fs::exists(root / "ui" / "main_page.py")) return false;
    if (!Py_IsInitialized()) Py_Initialize();

    g_mp_py = MpScriptState{};

    // The sg_main module must exist in sys.modules before any author code
    // (file or container submodule) does `import sg_main`.
    PyObject* mod = PyModule_Create(&sg_main_module_def);
    if (!mod) { PyErr_Print(); return false; }
    PyObject* sys_modules = PySys_GetObject("modules");  // borrowed
    if (sys_modules) PyDict_SetItemString(sys_modules, "sg_main", mod);
    Py_DECREF(mod);  // stays alive in sys.modules

    if (use_pkg) {
        // Register the compiled container (game.pyd zip OR game/ directory of
        // real .pyd) on sys.path and import the module; its top-level code
        // populates g_mp_py via sg_main.* calls.
        const fs::path container = fs::exists(pyd) ? pyd : pyd_dir;
        const std::string up = wide_to_utf8(container.wstring());
        PyObject* sys_path = PySys_GetObject("path");  // borrowed
        PyObject* entry = PyUnicode_FromString(up.c_str());
        if (sys_path && entry) PyList_Insert(sys_path, 0, entry);
        Py_XDECREF(entry);

        PyObject* mp_mod = PyImport_ImportModule(main_page_module.c_str());
        if (!mp_mod) {
            PyErr_Print();
            spdlog::error("[MainPage] failed to import '{}' from container",
                          main_page_module);
            return false;
        }
        // Inject `sg` into the module globals (as in the file branch) so the
        // main-page script can use `sg.*` without an explicit import.
        PyObject* sgmod = PyImport_ImportModule("sg");
        if (sgmod) {
            PyObject* mg = PyModule_GetDict(mp_mod);
            if (mg) PyDict_SetItemString(mg, "sg", sgmod);
            Py_DECREF(sgmod);
        }
        Py_DECREF(mp_mod);
        spdlog::info("[MainPage] imported '{}' from container", main_page_module);
    } else {
        const fs::path path = root / "ui" / "main_page.py";
        std::ifstream in(path, std::ios::binary);
        if (!in) { spdlog::warn("[MainPage] cannot open '{}'", path.string()); return false; }
        std::ostringstream ss; ss << in.rdbuf();
        const std::string src = ss.str();

        // Make the script's own directory importable for sibling modules.
        const fs::path dir = path.parent_path();
        {
            const std::string spath = wide_to_utf8(dir.wstring());
            PyObject* sys_path = PySys_GetObject("path");  // borrowed
            PyObject* entry = PyUnicode_FromString(spath.c_str());
            if (sys_path && entry) PyList_Insert(sys_path, 0, entry);
            Py_XDECREF(entry);
        }

        const std::string py_path = wide_to_utf8(path.wstring());
        PyObject* code = Py_CompileString(src.c_str(), py_path.c_str(), Py_file_input);
        if (!code) { PyErr_Print(); return false; }
        PyObject* globals = PyDict_New();
        PyObject* builtins = PyImport_ImportModule("builtins");
        if (globals && builtins) PyDict_SetItemString(globals, "__builtins__", builtins);
        Py_XDECREF(builtins);
        PyObject* sgmod = PyImport_ImportModule("sg");  // story API (optional)
        if (sgmod) PyDict_SetItemString(globals, "sg", sgmod);
        Py_XDECREF(sgmod);
        PyDict_SetItemString(globals, "sg_main", mod);

        PyObject* exec_res = PyEval_EvalCode(code, globals, globals);
        Py_DECREF(code);
        const bool ok = (exec_res != nullptr);
        if (!ok) PyErr_Print();
        Py_XDECREF(exec_res);
        Py_XDECREF(globals);
        if (!ok) return false;
    }

    mp.loaded = true;
    mp.title = g_mp_py.title;
    if (!g_mp_py.title_color.empty())
        mp.title_color = parse_hex_color(g_mp_py.title_color, mp.title_color);
    if (!g_mp_py.title_image.empty()) {
        if (auto d = res.read(g_mp_py.title_image)) {
            mp.title_img = ren.load_texture_mem(d->data(), d->size());
            int pw = 0, ph = 0;
            if (png_dimensions(reinterpret_cast<const unsigned char*>(d->data()),
                               d->size(), pw, ph)) {
                mp.title_img_w = pw; mp.title_img_h = ph;
            }
        } else spdlog::warn("[MainPage] title_image not found: {}", g_mp_py.title_image);
    }
    if (!g_mp_py.background.empty()) {
        if (auto d = res.read(g_mp_py.background))
            mp.bg = ren.load_texture_mem(d->data(), d->size());
        else spdlog::warn("[MainPage] background not found: {}", g_mp_py.background);
    }
    if (!g_mp_py.bg_color.empty()) {
        float r = 0, g = 0, b = 0;
        if (std::sscanf(g_mp_py.bg_color.c_str(), "%f,%f,%f", &r, &g, &b) >= 3)
            ren.set_clear_color(Color::rgb(
                (std::max)(0.0f, (std::min)(1.0f, r)),
                (std::max)(0.0f, (std::min)(1.0f, g)),
                (std::max)(0.0f, (std::min)(1.0f, b))));
    }
    mp.grayscale = g_mp_py.grayscale;
    for (auto& pb : g_mp_py.buttons) {
        MainPageButton b;
        b.label      = pb.label;
        b.action     = pb.action;
        b.align      = pb.align;
        b.py_callback = pb.on_click;   // ownership transferred (already INCREF'd)
        mp.buttons.push_back(std::move(b));
    }
    spdlog::info("[MainPage] loaded Python ({} mode) with {} button(s)",
                 use_pkg ? "package" : "file", mp.buttons.size());
    return true;
}

// Reads ui/main_page.json and fills `mp`. Textures are loaded through the
// resource archive (loose files OR .vpk). A missing background falls back to
// the procedural gradient at draw time.
void parse_main_page(Renderer& ren, ResourceArchive& res, const fs::path& root,
                     MainPage& mp) {
    const fs::path cfg_path = root / "ui" / "main_page.json";
    if (!fs::exists(cfg_path)) return;
    const std::string json = read_file(cfg_path);
    if (json.empty()) return;
    mp.loaded = true;

    // Background (optional). Resolved via the resource archive so both loose
    // and packed modes work.
    const std::string bg = json_str_value(json, "background");
    if (!bg.empty()) {
        if (auto d = res.read(bg)) {
            mp.bg = ren.load_texture_mem(d->data(), d->size());
            spdlog::info("[MainPage] background: {}", bg);
        } else {
            spdlog::warn("[MainPage] background not found: {}", bg);
        }
    }

    // Title text + color (used only when no title_image is configured).
    mp.title = json_str_value(json, "title");
    const std::string tc = json_str_value(json, "title_color");
    if (!tc.empty()) mp.title_color = parse_hex_color(tc, mp.title_color);

    // Title image (optional) — a PNG used INSTEAD of the text title.
    const std::string ti = json_str_value(json, "title_image");
    if (!ti.empty()) {
        if (auto d = res.read(ti)) {
            mp.title_img = ren.load_texture_mem(d->data(), d->size());
            int pw = 0, ph = 0;
            if (png_dimensions(reinterpret_cast<const unsigned char*>(d->data()),
                               d->size(), pw, ph)) {
                mp.title_img_w = pw;
                mp.title_img_h = ph;
            }
            spdlog::info("[MainPage] title_image: {} ({}x{})", ti, mp.title_img_w, mp.title_img_h);
        } else {
            spdlog::warn("[MainPage] title_image not found: {}", ti);
        }
    }

    // Background clear color (e.g. "0.05,0.04,0.12").
    const std::string bc = json_str_value(json, "bg_color");
    if (!bc.empty()) {
        float r = 0.0f, g = 0.0f, b = 0.0f;
        if (std::sscanf(bc.c_str(), "%f,%f,%f", &r, &g, &b) >= 3) {
            ren.set_clear_color(Color::rgb(
                (std::max)(0.0f, (std::min)(1.0f, r)),
                (std::max)(0.0f, (std::min)(1.0f, g)),
                (std::max)(0.0f, (std::min)(1.0f, b))));
        }
    }

    // Saturation control: single signed byte (-128=gray .. 0=original .. +127=vivid).
    // Kept in the JSON under "grayscale" for backward compatibility with the
    // original boolean key; values other than 0/1 are now honored as the byte.
    {
        int g = json_int_value(json, "grayscale", 0);
        if (g < -128) g = -128;
        if (g >  127) g =  127;
        mp.grayscale = static_cast<int8_t>(g);
    }

    // Buttons array.
    const std::string arr = json_array_value(json, "buttons");
    if (!arr.empty()) {
        for (const std::string& o : json_extract_objects(arr)) {
            MainPageButton b;
            b.label = json_str_value(o, "label");
            const std::string act = json_str_value(o, "action");
            if (!act.empty()) b.action = act;
            const std::string al = json_str_value(o, "align");
            if (al == "left")       b.align = 0;
            else if (al == "right") b.align = 2;
            else                    b.align = 1;   // default = center
            const std::string in = json_str_value(o, "image");
            const std::string is = json_str_value(o, "image_selected");
            if (!in.empty()) {
                if (auto d = res.read(in))
                    b.img_normal = ren.load_texture_mem(d->data(), d->size());
                else
                    spdlog::warn("[MainPage] image not found: {}", in);
            }
            if (!is.empty()) {
                if (auto d = res.read(is))
                    b.img_selected = ren.load_texture_mem(d->data(), d->size());
                else
                    spdlog::warn("[MainPage] image_selected not found: {}", is);
            }
            const std::string sl = json_object_value(o, "nine_slice");
            if (!sl.empty()) {
                b.slice.left   = json_int_value(sl, "left", 0);
                b.slice.top    = json_int_value(sl, "top", 0);
                b.slice.right  = json_int_value(sl, "right", 0);
                b.slice.bottom = json_int_value(sl, "bottom", 0);
            }
            mp.buttons.push_back(std::move(b));
        }
    }
    spdlog::info("[MainPage] loaded '{}' with {} button(s)", cfg_path.string(), mp.buttons.size());
}

// Draws the main page as a clean, TEXT-BASED UI: the user-defined background
// plus a centered title and a vertical stack of text menu entries. The
// highlighted entry is drawn in gold with an underline; the rest are dim white.
// An entry may still carry an image (legacy path) — in that case the image is
// drawn and the label, if any, is overlaid; otherwise it is pure text.
// MUST stay in sync with main_page_button_at() in ui_geometry.h
// (same btn_h / gap / start_y math and the centered hit band).
// `mp_min_y(mp, w, h, F)` returns the y just below the title block (image or
// text); passing it to main_page_layout / main_page_button_at via `min_y`
// keeps the menu stack clear of the title on every window size.
static float mp_min_y(const MainPage& mp, int w, int h, float F) {
    constexpr float kTitleGapPx = 16.0f;
    float title_bottom = 0.0f;
    if (mp.title_img != sunset::kInvalidTexture && mp.title_img_w > 0) {
        const float ar = static_cast<float>(mp.title_img_h) /
                         static_cast<float>(mp.title_img_w);
        const float max_w  = static_cast<float>(w) * 0.60f;
        const float max_h  = static_cast<float>(h) * 0.20f;
        float dh = max_w * ar;  // try fitting to width first
        if (dh > max_h) dh = max_h;   // then clamp to max height
        title_bottom = static_cast<float>(h) * 0.06f + dh;
    } else if (!mp.title.empty()) {
        const float title_px = kTitleFontPx * 1.5f * F;
        title_bottom = static_cast<float>(h) * 0.16f + title_px;
    }
    return title_bottom + kTitleGapPx * F;
}

void draw_main_page(Renderer& ren, Scene& s, const MainPage& mp, int w, int h, float F,
                    float clock = 0.0f) {
    const Color gold = Color::rgb(1.0f, 0.86f, 0.55f);

    // Background (user-defined image, or procedural gradient fallback).
    TextureHandle bg = mp.bg;
    if (bg == sunset::kInvalidTexture) {
        if (s.main_bg == sunset::kInvalidTexture) s.main_bg = make_gradient_bg(ren, w, h);
        bg = s.main_bg;
    }
    ren.draw_texture(bg, 0.0f, 0.0f, static_cast<float>(w), static_cast<float>(h));

    // Soft dark wash behind the menu so the text stays readable over any
    // background image.
    ren.draw_rect(0.0f, static_cast<float>(h) * 0.30f,
                  static_cast<float>(w), static_cast<float>(h) * 0.42f,
                  Color::rgba(0.0f, 0.0f, 0.0f, 0.35f));

    // Title: a PNG if configured, otherwise the text title.
    if (mp.title_img != sunset::kInvalidTexture && mp.title_img_w > 0) {
        const float ar = static_cast<float>(mp.title_img_h) /
                         static_cast<float>(mp.title_img_w);
        const float max_w  = static_cast<float>(w) * 0.60f;
        const float max_h  = static_cast<float>(h) * 0.20f;   // keep above menu band
        float dw = max_w;
        float dh = dw * ar;
        if (dh > max_h) { dh = max_h; dw = dh / ar; }   // keep aspect ratio
        ren.draw_texture(mp.title_img,
                         (static_cast<float>(w) - dw) / 2.0f,
                         static_cast<float>(h) * 0.06f, dw, dh);
    } else if (!mp.title.empty() && s.font != sunset::kInvalidFont) {
        const float title_px = kTitleFontPx * 1.5f * F;
        const float tw = ren.text_width(s.font, mp.title.c_str(), title_px);
        ren.draw_text(s.font, mp.title.c_str(),
                      (static_cast<float>(w) - tw) / 2.0f,
                      static_cast<float>(h) * 0.16f, title_px, mp.title_color);
    }

    // Menu entries. Layout comes from the shared helper so the drawn menu and
    // the click hit-test stay perfectly in sync (and auto-shrink when the stack
    // would overflow the screen). min_y is the title block's bottom edge:
    // passing it in keeps the stack from colliding with the title on short
    // windows (the helper only uses it when the centred stack would overlap).
    const int n = static_cast<int>(mp.buttons.size());
    const float mp_min = mp_min_y(mp, w, h, F);
    const sunset_runtime::MainPageLayout L = sunset_runtime::main_page_layout(n, h, F, mp_min);
    const float btn_h   = L.btn_h;
    const float gap     = L.gap;
    const float start_y = L.start_y;
    const float btn_w = static_cast<float>(w) * 0.30f;  // only used by image entries

    for (int i = 0; i < n; ++i) {
        const MainPageButton& b = mp.buttons[i];
        if (b.label.empty()) continue;
        const float by = start_y + static_cast<float>(i) * (btn_h + gap);
        const bool sel = (i == mp.cursor);

        // Legacy image-button path (kept for backward compatibility).
        if (b.img_normal != sunset::kInvalidTexture) {
            const TextureHandle img =
                (sel && b.img_selected != sunset::kInvalidTexture) ? b.img_selected : b.img_normal;
            float bx;
            if (b.align == 0)      bx = static_cast<float>(w) * 0.08f;
            else if (b.align == 2) bx = static_cast<float>(w) * 0.92f - btn_w;
            else                   bx = (static_cast<float>(w) - btn_w) / 2.0f;
            const bool sliced = (b.slice.left + b.slice.top + b.slice.right + b.slice.bottom) > 0;
            if (sliced) ren.draw_nine_slice(img, bx, by, btn_w, btn_h, b.slice);
            else        ren.draw_texture(img, bx, by, btn_w, btn_h);
            if (sel && b.img_selected == sunset::kInvalidTexture)
                ren.draw_rect(bx - 3.0f * F, by - 3.0f * F,
                              btn_w + 6.0f * F, btn_h + 6.0f * F, gold);
            const float lp = kMenuOptSelPx * F;
            const float tw = ren.text_width(s.font, b.label.c_str(), lp);
            ren.draw_text(s.font, b.label.c_str(), bx + (btn_w - tw) / 2.0f,
                          by + (btn_h - lp * 0.72f) / 2.0f, lp, Color::kWhite);
            continue;
        }

        // Pure-text entry.
        const float lp = (sel ? kMenuOptSelPx : kMenuOptUnselPx) * F * 1.15f;
        const float tw = ren.text_width(s.font, b.label.c_str(), lp);
        float tx;
        if (b.align == 0)      tx = static_cast<float>(w) * 0.15f;
        else if (b.align == 2) tx = static_cast<float>(w) * 0.85f - tw;
        else                   tx = (static_cast<float>(w) - tw) / 2.0f;
        const float baseline = by + (btn_h - lp * 0.72f) / 2.0f;

        if (sel) {
            // Gentle "breathing" so the active entry feels alive without
            // distracting from the text.
            const float pulse = 0.6f + 0.4f * (0.5f + 0.5f * std::sin(clock * 2.2f));
            // Soft gold glow behind the selected entry.
            ren.draw_rect(tx - 12.0f * F, by + (btn_h - lp * 1.18f) / 2.0f,
                          tw + 24.0f * F, lp * 1.18f,
                          Color::rgba(1.0f, 0.86f, 0.55f, 0.05f + 0.06f * pulse));
            ren.draw_text(s.font, b.label.c_str(), tx, baseline, lp, gold);
            // Breathing underline.
            ren.draw_rect(tx, baseline + lp * 0.78f, tw, 2.0f * F,
                          Color::rgba(1.0f, 0.86f, 0.55f, 0.55f + 0.45f * pulse));
        } else {
            ren.draw_text(s.font, b.label.c_str(), tx, baseline, lp,
                          Color::rgba(1.0f, 1.0f, 1.0f, 0.80f));
        }
    }

}

// Phase 10: settings overlay (drawn on top of the main page).
// Shared overlay background: a solid color, or a user-specified image stretched
// to fill. Falls back to the solid color if the image fails to load. Used by the
// save / load / settings overlays so all three share one background policy
// ("背景为纯色或用户所指定的图片").
static void draw_overlay_background(Renderer& ren, ResourceArchive& res,
                                    int w, int h, Color bg, const std::string& img) {
    if (!img.empty()) {
        static TextureHandle bg_tex = sunset::kInvalidTexture;
        static std::string bg_last;
        bg_tex = load_cached(ren, res, bg_tex, img, bg_last);
        if (bg_tex != sunset::kInvalidTexture) {
            ren.draw_texture(bg_tex, 0.0f, 0.0f, static_cast<float>(w), static_cast<float>(h));
            return;
        }
    }
    ren.draw_rect(0.0f, 0.0f, static_cast<float>(w), static_cast<float>(h), bg);
}

// Shared left side-tab bar for the Save / Load / Settings overlays. active_tab:
// 0 = Save, 1 = Load, 2 = Settings. Hit-testing lives in side_tab_at().
static void draw_side_tabs(Renderer& ren, const Scene& s, int h, float F,
                           int active_tab, bool save_enabled = true) {
    if (s.font == sunset::kInvalidFont) return;
    const Color gold = Color::rgb(1.0f, 0.86f, 0.55f);
    const sunset_runtime::SideTabGeo g = sunset_runtime::side_tab_geo(h, F);
    const char* labels[3] = {"存档", "读档", "设置"};
    for (int i = 0; i < g.n; ++i) {
        const float yy = g.y + i * (g.item_h + g.gap);
        const bool on = (i == active_tab);
        const bool disabled = (i == 0 && !save_enabled);  // 存档 disabled pre-start
        draw_soft_shadow(ren, g.x, yy, g.w, g.item_h, F, 0.7f);
        ren.draw_rect(g.x, yy, g.w, g.item_h,
                      on ? Color::rgba(0.30f, 0.22f, 0.55f, 0.95f)
                         : Color::rgba(0.16f, 0.16f, 0.26f, 0.80f));
        const Color rim = on ? gold
                             : (disabled ? Color::rgba(0.30f, 0.30f, 0.38f, 0.40f)
                                         : Color::rgba(0.45f, 0.40f, 0.65f, 0.50f));
        ren.draw_rect(g.x, yy, g.w, 2.0f * F, rim);
        ren.draw_rect(g.x, yy + g.item_h - 2.0f * F, g.w, 2.0f * F, rim);
        ren.draw_rect(g.x, yy, 2.0f * F, g.item_h, rim);
        ren.draw_rect(g.x + g.w - 2.0f * F, yy, 2.0f * F, g.item_h, rim);
        const float sp = 26.0f * F;
        const float sw = ren.text_width(s.font, labels[i], sp);
        ren.draw_text(s.font, labels[i], g.x + (g.w - sw) / 2.0f,
                      yy + (g.item_h - sp * 0.72f) / 2.0f, sp,
                      disabled ? Color::rgba(0.55f, 0.55f, 0.62f, 0.45f)
                               : (on ? gold : Color::rgba(1.0f, 1.0f, 1.0f, 0.85f)));
    }
}

// Settings-overlay row geometry, shared by draw_settings_overlay() and the
// Settings input handler so DRAW == HIT. Row i sits in a horizontal band. A
// horizontal slider track occupies the right-middle of the band and can be
// dragged with the mouse (or nudged with ←→); the numeric value is shown to
// the right of the track and is also directly editable by typing. Continuous
// fields (volume / text speed / font scale) use the slider + numeric readout;
// the boolean skip-mode row snaps the slider to 0/1; the categorical language
// row is edited by cycling (‹ lang ›). All coordinates are backbuffer pixels.
struct SettingsRowLayout {
    float y = 0;          // row center (px)
    float label_x = 0;    // left x for the field label (px)
    float track_x0 = 0;   // slider track left (px)
    float track_x1 = 0;   // slider track right (px)
    float half_h  = 0;    // row band half-height (px)
};
static SettingsRowLayout settings_row_layout(int i, int w, int h, float F, int scroll = 0) {
    const float tabW    = sunset_runtime::side_tab_width(F);
    const float panel_w = static_cast<float>(w) - tabW;
    SettingsRowLayout L{};
    // `scroll` shifts the whole list up so a tall (12-row) panel fits a 720px
    // window; row `scroll` always sits at the panel top (0.30h). DRAW == HIT:
    // both draw and hit-test go through this, so scroll stays consistent.
    L.y        = static_cast<float>(h) * 0.30f + (i - scroll) * 56.0f * F;
    L.label_x  = tabW + 30.0f * F;
    L.track_x0 = tabW + panel_w * 0.42f;
    L.track_x1 = tabW + panel_w * 0.80f;
    L.half_h   = 22.0f * F;
    return L;
}
// Row index under (mx,my), or -1. `fullscreen_enabled` controls whether the
// 6th (fullscreen) row is present; `scroll` is the settings-list scroll offset.
static int settings_row_at(int mx, int my, int w, int h, float F, bool fullscreen_enabled, int scroll) {
    (void)mx;
    // 0..3 sliders, 4 language cycle, 5 fullscreen (checkbox, if enabled),
    // 6/7/8 art-effect checkboxes (vignette / sepia / scanlines),
    // 9/10/11 art-effect checkboxes (hue / grayscale / invert).
    const int rows = fullscreen_enabled ? 12 : 11;
    for (int i = scroll; i < rows; ++i) {   // only the visible (scrolled) rows
        const SettingsRowLayout L = settings_row_layout(i, w, h, F, scroll);
        const float dy = static_cast<float>(my) - L.y;
        if (dy > -L.half_h && dy < L.half_h) return i;
    }
    return -1;
}
// Slider-track hit test for `row`: returns the normalized fraction [0,1] under
// (mx,my) on the track (clamped), or -1 if outside the (slightly enlarged) band.
static float settings_slider_frac_at(int mx, int my, int w, int h, float F, int row, int scroll) {
    if (row < 0) return -1.0f;
    const SettingsRowLayout L = settings_row_layout(row, w, h, F, scroll);
    const float dy = static_cast<float>(my) - L.y;
    if (dy <= -L.half_h * 1.8f || dy >= L.half_h * 1.8f) return -1.0f;
    const float fx = (static_cast<float>(mx) - L.track_x0) / (L.track_x1 - L.track_x0);
    if (fx < -0.12f || fx > 1.12f) return -1.0f;
    return (std::max)(0.0f, (std::min)(1.0f, fx));
}
// Normalized fill fraction [0,1] for the slider of field `cursor`.
// `fullscreen_on` is the live window state for the fullscreen row (cursor 5).
static float setting_fill_frac(int cursor, const Settings& st, bool fullscreen_on) {
    if (cursor == 0) return st.master_volume;                 // 0..1
    if (cursor == 1) return st.text_speed / 120.0f;           // 0..120 cps
    if (cursor == 2) return (st.font_scale - 0.5f) / 2.5f;     // 0.5..3.0
    if (cursor == 3) return st.skip_mode ? 1.0f : 0.0f;        // 0/1 snap
    if (cursor == 5) return fullscreen_on ? 1.0f : 0.0f;       // fullscreen 0/1
    return 0.0f;
}
// Numeric readout text for field `cursor`.
static std::string setting_value_text(int cursor, const Settings& st,
                                      const sunset_runtime::UiStrings& ui,
                                      bool fullscreen_on) {
    if (cursor == 0) return std::to_string(static_cast<int>(st.master_volume * 100.0f)) + ui.get("settings.percent");
    if (cursor == 1) return st.text_speed > 0.0f
                              ? (std::to_string(static_cast<int>(st.text_speed)) + ui.get("settings.cps"))
                              : ui.get("settings.text_speed_default");
    if (cursor == 2) return std::to_string(st.font_scale) + ui.get("settings.scale_suffix");
    if (cursor == 3) return ui.get(st.skip_mode == 1 ? "settings.skip_mode_all" : "settings.skip_mode_read");
    if (cursor == 5) return ui.get(fullscreen_on ? "settings.fullscreen_on" : "settings.fullscreen_off");
    return ui.current_lang_display();
}

void draw_settings_overlay(Renderer& ren, ResourceArchive& res, const Scene& s,
                           const Settings& st, const sunset_runtime::UiStrings& ui,
                           int cursor, int w, int h, float F, bool save_enabled,
                           int num_entry_field, const std::string& num_buf,
                           Color slot_bg_color, const std::string& slot_bg_image,
                           bool fullscreen_enabled, bool fullscreen_on,
                           int settings_scroll = 0) {
    const Color gold = Color::rgb(1.0f, 0.86f, 0.55f);
    const float tabW = sunset_runtime::side_tab_width(F);
    draw_overlay_background(ren, res, w, h, slot_bg_color, slot_bg_image);
    // Foreground colour adapts to the background luminance (white bg -> dark text).
    const auto lum = [](const Color& c) { return 0.299f * c.r + 0.587f * c.g + 0.114f * c.b; };
    const Color ink = (lum(slot_bg_color) > 0.6f) ? Color::rgb(0.12f, 0.12f, 0.18f)
                                                  : Color::rgba(1.0f, 1.0f, 1.0f, 0.85f);
    const Color accent = (lum(slot_bg_color) > 0.6f) ? Color::rgb(0.45f, 0.30f, 0.75f) : gold;
    if (s.font == sunset::kInvalidFont) return;
    {
        const std::string t = ui.get("settings.title");
        const float ttlp = 44.0f * F;
        const float tw = ren.text_width(s.font, t.c_str(), ttlp);
        const float cx = tabW + (static_cast<float>(w) - tabW) * 0.5f;
        ren.draw_text(s.font, t.c_str(), cx - tw / 2.0f,
                      static_cast<float>(h) * 0.16f, ttlp, ink);
    }
    // Selection plate behind the active row so it's obvious which field is
    // being edited. Geometry matches the input handler via settings_row_layout().
    {
        const SettingsRowLayout L = settings_row_layout(cursor, w, h, F, settings_scroll);
        const float plate_x = tabW + 10.0f * F;
        const float plate_w = static_cast<float>(w) - tabW - 20.0f * F;
        ren.draw_rect(plate_x, L.y - 22.0f * F, plate_w, 44.0f * F,
                      Color::rgba(accent.r, accent.g, accent.b, 0.16f));
    }
    const auto draw_row = [&](int i) {
        const SettingsRowLayout L = settings_row_layout(i, w, h, F, settings_scroll);
        const bool sel = (i == cursor);
        const Color dim = Color::rgba(ink.r, ink.g, ink.b, 0.45f);
        const Color c  = sel ? accent : ink;
        // Left-aligned field label.
        const std::string key = (i == 0) ? "settings.master_volume"
                               : (i == 1) ? "settings.text_speed"
                               : (i == 2) ? "settings.font_scale"
                               : (i == 3) ? "settings.skip_mode"
                               : (i == 5) ? "settings.fullscreen"
                               : (i == 6) ? "settings.vignette"
                               : (i == 7) ? "settings.sepia"
                               : (i == 8) ? "settings.scanlines"
                               : (i == 9)  ? "settings.hue"
                               : (i == 10) ? "settings.grayscale"
                               : (i == 11) ? "settings.invert"
                                          : "settings.language";
        const float lp = 26.0f * F;
        ren.draw_text(s.font, ui.get(key.c_str()).c_str(), L.label_x, L.y - lp * 0.5f, lp, c);
        if (i == 4) {
            // Language is categorical: render a ‹ lang › cycle control.
            const std::string lv = ui.current_lang_display();
            const float vp = 26.0f * F;
            const float vw = ren.text_width(s.font, lv.c_str(), vp);
            const float g  = 24.0f * F;
            const float gw = ren.text_width(s.font, "\u2039", g);
            const float cx = (L.track_x0 + L.track_x1) * 0.5f;
            ren.draw_text(s.font, "\u2039", cx - vw / 2.0f - g * 1.4f - gw / 2.0f, L.y - g * 0.5f, g, sel ? accent : dim);
            ren.draw_text(s.font, lv.c_str(), cx - vw / 2.0f, L.y - vp * 0.5f, vp, c);
            ren.draw_text(s.font, "\u203a", cx + vw / 2.0f + g * 1.4f - gw / 2.0f, L.y - g * 0.5f, g, sel ? accent : dim);
            return;
        }
        // Checkbox rows: fullscreen (5) + the six art-effect toggles (6..11).
        if (i == 5 || (i >= 6 && i <= 11)) {
            const bool checked = (i == 5)  ? fullscreen_on
                                : (i == 6)  ? st.fx_vignette
                                : (i == 7)  ? st.fx_sepia
                                : (i == 8)  ? st.fx_scanlines
                                : (i == 9)  ? st.fx_hue
                                : (i == 10) ? st.fx_grayscale
                                            : st.fx_invert;
            const float bsz = 22.0f * F;
            const float bx  = L.track_x0 + 4.0f * F;
            const float bby = L.y - bsz * 0.5f;
            // Unchecked box outline (subtle) + filled check square when ON.
            ren.draw_rect(bx, bby, bsz, bsz, Color::rgba(ink.r, ink.g, ink.b, 0.20f));
            const Color chk = sel ? accent : Color::rgba(accent.r, accent.g, accent.b, 0.75f);
            if (checked) {
                const float ip = 4.0f * F;
                ren.draw_rect(bx + ip, bby + ip, bsz - 2.0f * ip, bsz - 2.0f * ip, chk);
            }
            // On/Off readout to the right of the box.
            const std::string val = ui.get(checked ? "settings.fullscreen_on" : "settings.fullscreen_off");
            const float vp = 24.0f * F;
            ren.draw_text(s.font, val.c_str(), L.track_x1 + 16.0f * F, L.y - vp * 0.5f, vp, c);
            return;
        }
        // Slider track (background).
        const float th = 6.0f * F;
        ren.draw_rect(L.track_x0, L.y - th * 0.5f, L.track_x1 - L.track_x0, th,
                      Color::rgba(ink.r, ink.g, ink.b, 0.18f));
        // Fill + handle (accent when this row is selected).
        const float frac   = setting_fill_frac(i, st, fullscreen_on);
        const float fill_w = (L.track_x1 - L.track_x0) * frac;
        const Color  fill_c = sel ? accent : Color::rgba(accent.r, accent.g, accent.b, 0.6f);
        if (fill_w > 0.5f)
            ren.draw_rect(L.track_x0, L.y - th * 0.5f, fill_w, th, fill_c);
        const float kx = (std::max)(L.track_x0, (std::min)(L.track_x1, L.track_x0 + fill_w));
        const float kr = 8.0f * F;
        ren.draw_rect(kx - kr, L.y - kr, kr * 2.0f, kr * 2.0f, sel ? accent : fill_c);
        // Numeric readout to the right of the track (editable by typing).
        std::string val = (i == num_entry_field && !num_buf.empty()) ? (num_buf + "_")
                         : setting_value_text(i, st, ui, fullscreen_on);
        const float vp = 24.0f * F;
        const float vx = L.track_x1 + 16.0f * F;
        ren.draw_text(s.font, val.c_str(), vx, L.y - vp * 0.5f, vp, c);
    };
    const int rows = fullscreen_enabled ? 12 : 11;
    // Draw only rows within the viewport (scroll pushes the rest above/below).
    const float bottom = static_cast<float>(h) - 8.0f * F;
    for (int i = settings_scroll; i < rows; ++i) {
        const SettingsRowLayout L = settings_row_layout(i, w, h, F, settings_scroll);
        if (L.y - L.half_h > bottom) break;   // past the bottom edge
        if (L.y + L.half_h < static_cast<float>(h) * 0.30f) continue;  // above the list top
        draw_row(i);
    }
    // Scrollbar: vertical track + draggable thumb.
    {
        const float sb_x = static_cast<float>(w) - 18.0f * F;
        const float sb_y = static_cast<float>(h) * 0.30f;
        const float sb_h = static_cast<float>(h) * 0.70f - 24.0f * F;
        const float sb_w = 6.0f * F;
        const int s_rows = fullscreen_enabled ? 12 : 11;
        const float s_avail = static_cast<float>(h) * 0.70f - 24.0f * F;
        const int s_maxvis = (std::max)(1, (int)((s_avail / (56.0f * F)) + 1.0f));
        const int s_maxscroll = (std::max)(0, s_rows - s_maxvis);
        // Track.
        ren.draw_rect(sb_x, sb_y, sb_w, sb_h,
                      Color::rgba(ink.r, ink.g, ink.b, 0.10f));
        // Thumb.
        if (s_maxscroll > 0) {
            const float thumb_h = (std::max)(20.0f * F, sb_h * static_cast<float>(s_maxvis) / static_cast<float>(s_rows));
            const float thumb_y = sb_y + (sb_h - thumb_h) * static_cast<float>(settings_scroll) / static_cast<float>(s_maxscroll);
            ren.draw_rect(sb_x, thumb_y, sb_w, thumb_h,
                          Color::rgba(ink.r, ink.g, ink.b, 0.35f));
        }
    }
    // Left side-tab bar (Save / Load / Settings) — drawn last so it stays on top.
    draw_side_tabs(ren, s, h, F, 2 /*Settings*/, save_enabled);
}

// Phase 10 (paginated): shared Ren'Py-style slot grid renderer used by both
// the load and save pickers. `cursor` is the GLOBAL slot index
// (0..kSlotTotal-1); the page is derived from it. Each page shows
// kSlotCols x kSlotRows = 6 cards (2 columns, 3 rows).
void draw_slot_grid(Renderer& ren, ResourceArchive& res, Scene& s, const fs::path& root,
                    const sunset_runtime::UiStrings& ui,
                    const std::string& title_key, const std::string& fmt_key,
                    const std::string& empty_key, const std::string& hint_key,
                    int active_tab, int cursor, int w, int h, float F, bool save_enabled,
                    Color slot_bg_color, const std::string& slot_bg_image,
                    int mx = -1, int my = -1) {
    (void)fmt_key;  // reserved: per-card label format for occupied slots
    const Color gold = Color::rgb(1.0f, 0.86f, 0.55f);
    const float tabW = sunset_runtime::side_tab_width(F);
    // Background: a solid color, or a user-specified image stretched to fill
    // (Honors "背景为纯色或用户所指定的图片"). Falls back to the solid color
    // if the image fails to load.
    draw_overlay_background(ren, res, w, h, slot_bg_color, slot_bg_image);
    // Foreground text colour adapts to the background luminance so titles stay
    // legible on a white (or light) background as well as a dark one.
    const auto lum = [](const Color& c) { return 0.299f * c.r + 0.587f * c.g + 0.114f * c.b; };
    const Color ink = (lum(slot_bg_color) > 0.6f) ? Color::rgb(0.10f, 0.10f, 0.16f) : gold;
    if (s.font == sunset::kInvalidFont) return;
    const int page  = cursor / sunset_runtime::kSlotsPerPage;
    const int pages = (sunset_runtime::kSlotTotal + sunset_runtime::kSlotsPerPage - 1) /
                      sunset_runtime::kSlotsPerPage;
    // Mouse hover (purely cosmetic): which local card the cursor is over.
    const int hover_local = (mx >= 0)
        ? sunset_runtime::load_slot_grid_at(mx, my, w, h, F, page, tabW)
        : -1;
    // Title
    {
        const std::string t = ui.get(title_key.c_str());
        const float ttlp = 44.0f * F;
        const float tw = ren.text_width(s.font, t.c_str(), ttlp);
        const float cx = tabW + (static_cast<float>(w) - tabW) * 0.5f;
        ren.draw_text(s.font, t.c_str(), cx - tw / 2.0f,
                      static_cast<float>(h) * 0.13f, ttlp, ink);
    }
    const sunset_runtime::SlotGridGeo G = sunset_runtime::slot_grid_geo(w, h, F, tabW);
    const float pad = 12.0f * F;
    // Fit `str` into max_w at size `sz`, appending "…" if it would overflow.
    const auto fit = [&](const std::string& str, float sz, float max_w) -> std::string {
        if (ren.text_width(s.font, str.c_str(), sz) <= max_w) return str;
        std::string out = str;
        while (out.size() > 1 &&
               ren.text_width(s.font, (out + "…").c_str(), sz) > max_w)
            out.pop_back();
        return out + "…";
    };
    for (int r = 0; r < G.rows; ++r) {
        for (int c = 0; c < G.cols; ++c) {
            const int local = r * G.cols + c;
            const int slot  = page * sunset_runtime::kSlotsPerPage + local + 1;  // 1-based
            if (slot > sunset_runtime::kSlotTotal) continue;  // beyond capacity
            float x, y;
            sunset_runtime::slot_card_rect(G, r, c, x, y);
            const bool sel = (page * sunset_runtime::kSlotsPerPage + local == cursor);
            const bool hovered = (hover_local == local);
            const Color plate = sel ? Color::rgba(0.26f, 0.17f, 0.46f, 0.94f)
                                    : (hovered ? Color::rgba(0.16f, 0.14f, 0.26f, 0.88f)
                                               : Color::rgba(0.10f, 0.10f, 0.18f, 0.80f));
            draw_soft_shadow(ren, x, y, G.card_w, G.card_h, F);
            // Rounded card via 9-slice of a cached white panel, tinted per state.
            if (s.panel_tex != sunset::kInvalidTexture) {
                ren.draw_nine_slice(s.panel_tex, x, y, G.card_w, G.card_h,
                                   NineSlice{18, 18, 18, 18}, plate);
            } else {
                ren.draw_rect(x, y, G.card_w, G.card_h, plate);
            }
            // Selection / hover glow ring sits just outside the rounded card.
            if (sel) {
                ren.draw_rect(x - 3.0f * F, y - 3.0f * F, G.card_w + 6.0f * F,
                              G.card_h + 6.0f * F,
                              Color::rgba(1.0f, 0.86f, 0.55f, 0.40f));
            } else if (hovered) {
                ren.draw_rect(x - 2.0f * F, y - 2.0f * F, G.card_w + 4.0f * F,
                              G.card_h + 4.0f * F,
                              Color::rgba(1.0f, 0.86f, 0.55f, 0.22f));
            }
            const float inner_x = x + pad;
            const float inner_w = G.card_w - 2.0f * pad;
            // Header: "槽 N"
            {
                const std::string hdr = "槽 " + std::to_string(slot);
                const float hp = 22.0f * F;
                ren.draw_text(s.font, hdr.c_str(), inner_x, y + pad, hp,
                              sel ? gold : Color::rgba(1.0f, 1.0f, 1.0f, 0.90f));
            }
            const bool exists = slot_exists(root, slot);
            const float body_y = y + pad + 30.0f * F;
            const float body_h = G.card_h - (body_y - y) - pad;
            const float thumb_h = body_h * 0.55f;
            // Thumbnail: show the saved screenshot (save/slot_<N>.png) when
            // present; otherwise a placeholder plate. Textures are cached per
            // slot in Scene::thumb_tex so we don't re-decode PNGs every frame.
            sunset::TextureHandle thumb = sunset::kInvalidTexture;
            if (exists) {
                const auto it = s.thumb_tex.find(slot);
                if (it != s.thumb_tex.end()) {
                    thumb = it->second;
                } else {
                    const fs::path png =
                        root / "save" / ("slot_" + std::to_string(slot) + ".png");
                    if (fs::exists(png)) {
                        const std::string bytes = read_file(png);
                        if (!bytes.empty()) {
                            thumb = ren.load_texture_mem(bytes.data(), bytes.size());
                            s.thumb_tex[slot] = thumb;  // cache (kInvalid if decode failed)
                        }
                    }
                }
            }
            if (thumb != sunset::kInvalidTexture) {
                int tw = 0, th = 0;
                ren.texture_size(thumb, tw, th);
                const float scale = (std::min)(inner_w / static_cast<float>(tw),
                                               thumb_h / static_cast<float>(th));
                const float dw = static_cast<float>(tw) * scale;
                const float dh = static_cast<float>(th) * scale;
                const float dx = inner_x + (inner_w - dw) * 0.5f;
                const float dy = body_y + (thumb_h - dh) * 0.5f;
                ren.draw_texture(thumb, dx, dy, dw, dh);
            } else {
                // Placeholder plate (no saved screenshot).
                ren.draw_rect(inner_x, body_y, inner_w, thumb_h,
                              Color::rgba(0.0f, 0.0f, 0.0f, 0.35f));
            }
            ren.draw_rect(inner_x, body_y, inner_w, 1.5f * F,
                          Color::rgba(0.45f, 0.40f, 0.65f, 0.40f));
            ren.draw_rect(inner_x, body_y + thumb_h - 1.5f * F, inner_w, 1.5f * F,
                          Color::rgba(0.45f, 0.40f, 0.65f, 0.40f));
            const float info_y = body_y + thumb_h + 8.0f * F;
            if (exists) {
                const std::string j    = read_file(slot_path(root, slot));
                const std::string line = json_str_value(j, "line");
                const std::string tm   = json_str_value(j, "time");
                const float ip = 16.0f * F;
                if (!line.empty()) {
                    const std::string shown = fit(line, ip, inner_w);
                    ren.draw_text(s.font, shown.c_str(), inner_x, info_y, ip,
                                  Color::rgba(0.85f, 0.85f, 0.95f, 0.95f));
                }
                const float tp = 14.0f * F;
                ren.draw_text(s.font, tm.c_str(), inner_x,
                              info_y + (line.empty() ? 0.0f : 22.0f * F), tp,
                              Color::rgba(1.0f, 1.0f, 1.0f, 0.55f));
            } else {
                const std::string empty = ui.empty_slot_label(empty_key.c_str(), slot);
                const float ep = 16.0f * F;
                ren.draw_text(s.font, empty.c_str(), inner_x, info_y, ep,
                              Color::rgba(1.0f, 1.0f, 1.0f, 0.45f));
            }
        }
    }
    // Page navigation (prev / next + "第 X / Y 页" indicator centred between).
    if (pages > 1) {
        sunset_runtime::SlotNavRect prev, next;
        sunset_runtime::slot_page_nav_rects(w, h, F, page, sunset_runtime::kSlotTotal,
                                            prev, next, tabW);
        const auto draw_nav = [&](const sunset_runtime::SlotNavRect& b,
                                  const std::string& label) {
            ren.draw_rect(b.x, b.y, b.w, b.h,
                          b.enabled ? Color::rgba(0.24f, 0.16f, 0.42f, 0.90f)
                                    : Color::rgba(0.10f, 0.10f, 0.18f, 0.45f));
            ren.draw_rect(b.x, b.y, b.w, 2.0f * F,
                          b.enabled ? gold : Color::rgba(0.45f, 0.40f, 0.65f, 0.40f));
            ren.draw_rect(b.x, b.y + b.h - 2.0f * F, b.w, 2.0f * F,
                          b.enabled ? gold : Color::rgba(0.45f, 0.40f, 0.65f, 0.40f));
            const float np = 20.0f * F;
            const float nw = ren.text_width(s.font, label.c_str(), np);
            ren.draw_text(s.font, label.c_str(), b.x + (b.w - nw) / 2.0f,
                          b.y + (b.h - np * 0.72f) / 2.0f, np,
                          b.enabled ? gold : Color::rgba(1.0f, 1.0f, 1.0f, 0.35f));
        };
        draw_nav(prev, "‹ 上一页");
        draw_nav(next, "下一页 ›");
        const std::string ind = "第 " + std::to_string(page + 1) + " / " +
                                std::to_string(pages) + " 页";
        const float ip2 = 22.0f * F;
        const float iw = ren.text_width(s.font, ind.c_str(), ip2);
        const float icx = tabW + (static_cast<float>(w) - tabW) * 0.5f;
        ren.draw_text(s.font, ind.c_str(), icx - iw / 2.0f,
                      static_cast<float>(h) * 0.90f - ip2 * 0.5f, ip2,
                      Color::rgba(ink.r, ink.g, ink.b, 0.80f));
    }
    // Bottom hint.
    const std::string hint = ui.get(hint_key.c_str());
    if (!hint.empty()) {
        const float hp = 20.0f * F;
        const float hw = ren.text_width(s.font, hint.c_str(), hp);
        const float hcx = tabW + (static_cast<float>(w) - tabW) * 0.5f;
        ren.draw_text(s.font, hint.c_str(), hcx - hw / 2.0f,
                      static_cast<float>(h) * 0.955f, hp, Color::rgba(ink.r, ink.g, ink.b, 0.5f));
    }
    // Left side-tab bar (Save / Load / Settings) — drawn last so it stays on top.
    draw_side_tabs(ren, s, h, F, active_tab, save_enabled);
}

// P2: slot delete / overwrite confirmation dialog. Shared by the Load and
// Save pickers — both set `slot_confirm` and let this dialog gate the
// destructive action behind an explicit Yes/No so a mis-press can't wipe a
// save. `choice` 0 = No (safe default), 1 = Yes.
enum class SlotConfirm : int { None = 0, Delete = 1, Overwrite = 2 };

struct ConfirmBtnRect { float x = 0, y = 0, w = 0, h = 0; };
inline void confirm_button_rects(int w, int h, float F,
                                 ConfirmBtnRect& no, ConfirmBtnRect& yes) {
    const float bw = 180.0f * F;
    const float bh = 52.0f * F;
    const float gap = 30.0f * F;
    const float total_w = bw * 2.0f + gap;
    const float cx = static_cast<float>(w) * 0.5f;
    const float cy = static_cast<float>(h) * 0.5f + 44.0f * F;  // below message
    no.x  = cx - total_w / 2.0f;          no.y = cy; no.w = bw; no.h = bh;
    yes.x = cx + total_w / 2.0f - bw;     yes.y = cy; yes.w = bw; yes.h = bh;
}

// Returns 0 (No), 1 (Yes), or -1 (outside either button).
inline int confirm_button_at(int mx, int my, int w, int h, float F) {
    ConfirmBtnRect no, yes;
    confirm_button_rects(w, h, F, no, yes);
    const auto hit = [&](const ConfirmBtnRect& b) {
        return mx >= b.x && mx <= b.x + b.w && my >= b.y && my <= b.y + b.h;
    };
    if (hit(yes)) return 1;
    if (hit(no))  return 0;
    return -1;
}

inline void draw_slot_confirm(Renderer& ren, Scene& s,
                              const sunset_runtime::UiStrings& ui,
                              int w, int h, float F,
                              SlotConfirm kind, int slot, int choice) {
    ren.draw_rect(0.0f, 0.0f, static_cast<float>(w), static_cast<float>(h),
                  Color::rgba(0.0f, 0.0f, 0.0f, 0.55f));
    if (s.font == sunset::kInvalidFont) return;
    const Color gold = Color::rgb(1.0f, 0.86f, 0.55f);
    const float pw = (std::min)(560.0f * F, static_cast<float>(w) * 0.7f);
    const float ph = 220.0f * F;
    const float px = (static_cast<float>(w) - pw) / 2.0f;
    const float py = (static_cast<float>(h) - ph) / 2.0f;
    ren.draw_rect(px, py, pw, ph, Color::rgba(0.10f, 0.10f, 0.18f, 0.96f));
    ren.draw_rect(px, py, pw, 2.0f * F, gold);
    ren.draw_rect(px, py + ph - 2.0f * F, pw, 2.0f * F, gold);
    std::string msg = (kind == SlotConfirm::Delete)
                          ? ui.get("load.confirm_delete")
                          : ui.get("save.confirm_overwrite");
    const size_t sp = msg.find("{slot}");
    if (sp != std::string::npos) msg.replace(sp, 6, std::to_string(slot));
    const float mp = 26.0f * F;
    const float mw = ren.text_width(s.font, msg.c_str(), mp);
    ren.draw_text(s.font, msg.c_str(), (static_cast<float>(w) - mw) / 2.0f,
                  py + ph * 0.30f, mp, gold);
    ConfirmBtnRect no, yes;
    confirm_button_rects(w, h, F, no, yes);
    const auto draw_btn = [&](const ConfirmBtnRect& b, const std::string& label,
                              bool sel) {
        ren.draw_rect(b.x, b.y, b.w, b.h,
                      sel ? Color::rgba(0.24f, 0.16f, 0.42f, 0.95f)
                          : Color::rgba(0.10f, 0.10f, 0.18f, 0.80f));
        ren.draw_rect(b.x, b.y, b.w, 2.0f * F,
                      sel ? gold : Color::rgba(0.45f, 0.40f, 0.65f, 0.5f));
        ren.draw_rect(b.x, b.y + b.h - 2.0f * F, b.w, 2.0f * F,
                      sel ? gold : Color::rgba(0.45f, 0.40f, 0.65f, 0.5f));
        const float lp = 22.0f * F;
        const float lw = ren.text_width(s.font, label.c_str(), lp);
        ren.draw_text(s.font, label.c_str(), b.x + (b.w - lw) / 2.0f,
                      b.y + (b.h - lp * 0.72f) / 2.0f, lp,
                      sel ? gold : Color::rgba(1.0f, 1.0f, 1.0f, 0.85f));
    };
    draw_btn(no,  ui.get("confirm.no"),  choice == 0);
    draw_btn(yes, ui.get("confirm.yes"), choice == 1);
}


// Load-slot picker overlay (drawn on top of the main page). Delegates to the
// shared paginated grid renderer.
void draw_load_slots_overlay(Renderer& ren, ResourceArchive& res, Scene& s,
                             const fs::path& root, const sunset_runtime::UiStrings& ui,
                             int cursor, int w, int h, float F, bool save_enabled,
                             Color slot_bg_color, const std::string& slot_bg_image,
                             int mx = -1, int my = -1) {
    draw_slot_grid(ren, res, s, root, ui, "load.title", "load.slot_format",
                   "load.slot_empty", "load.hint", 1 /*Load tab*/, cursor, w, h, F, save_enabled,
                   slot_bg_color, slot_bg_image, mx, my);
}

// Pause menu (Story mode + ESC). A centered vertical stack of text buttons
// over a dimmed, FROZEN copy of the live scene (draw_scene is called with
// frozen=true while in Pause). MUST mirror pause_button_at() in
// ui_geometry.h exactly (same main_page_layout geometry + hit band), so the
// keyboard cursor and the mouse hit-test always agree with what is drawn.
void draw_pause_overlay(Renderer& ren, const Scene& s,
                        const sunset_runtime::UiStrings& ui,
                        int cursor, int w, int h, float F, bool save_enabled = true) {
    constexpr int kPauseCount = 6;
    const std::string kPauseItems[kPauseCount] = {
        ui.get("pause.continue"), ui.get("pause.save"), ui.get("pause.load"),
        ui.get("pause.settings"), ui.get("pause.mainmenu"), ui.get("pause.quit"),
    };
    const Color gold = Color::rgb(1.0f, 0.86f, 0.55f);
    // Dim the scene (a touch lighter than the settings overlay so the frozen
    // story remains readable behind the menu).
    ren.draw_rect(0.0f, 0.0f, static_cast<float>(w), static_cast<float>(h),
                  Color::rgba(0.0f, 0.0f, 0.0f, 0.60f));
    if (s.font == sunset::kInvalidFont) return;
    {
        const std::string t = ui.get("pause.title");
        const float ttlp = 44.0f * F;
        const float tw = ren.text_width(s.font, t.c_str(), ttlp);
        ren.draw_text(s.font, t.c_str(), (static_cast<float>(w) - tw) / 2.0f,
                      static_cast<float>(h) * 0.12f, ttlp, gold);
    }
    // Centered vertical stack, shared geometry with the main page so the
    // mouse hit-test (pause_button_at) stays exact. A keyboard cursor on the
    // left, then the label; selected entry is gold like the main page.
    const sunset_runtime::MainPageLayout L = sunset_runtime::main_page_layout(
        kPauseCount, h, F);
    const float btn_w = static_cast<float>(w) * 0.34f;
    const float btn_x = (static_cast<float>(w) - btn_w) / 2.0f;
    for (int i = 0; i < kPauseCount; ++i) {
        const float by = L.start_y + static_cast<float>(i) * (L.btn_h + L.gap);
        const bool sel = (i == cursor);
        const bool disabled = (i == 1 && !save_enabled);  // 存档 disabled pre-start
        draw_soft_shadow(ren, btn_x, by, btn_w, L.btn_h, F);
        // Button plate: soft dark fill, gold rim when selected.
        ren.draw_rect(btn_x, by, btn_w, L.btn_h,
                      sel ? Color::rgba(0.24f, 0.16f, 0.42f, 0.90f)
                          : Color::rgba(0.10f, 0.10f, 0.18f, 0.80f));
        const Color rim = sel ? gold
                              : (disabled ? Color::rgba(0.30f, 0.30f, 0.38f, 0.40f)
                                          : Color::rgba(0.45f, 0.40f, 0.65f, 0.5f));
        ren.draw_rect(btn_x, by, btn_w, 2.0f * F, rim);
        ren.draw_rect(btn_x, by + L.btn_h - 2.0f * F, btn_w, 2.0f * F, rim);
        if (sel) {
            ren.draw_rect(btn_x - 3.0f * F, by - 3.0f * F,
                          btn_w + 6.0f * F, L.btn_h + 6.0f * F,
                          Color::rgba(1.0f, 0.86f, 0.55f, 0.45f));
        }
        const float lp = (sel ? kMenuOptSelPx : kMenuOptUnselPx) * F;
        const float tw = ren.text_width(s.font, kPauseItems[i].c_str(), lp);
        ren.draw_text(s.font, kPauseItems[i].c_str(),
                      btn_x + (btn_w - tw) / 2.0f,
                      by + (L.btn_h - lp * 0.72f) / 2.0f, lp,
                      disabled ? Color::rgba(0.55f, 0.55f, 0.62f, 0.45f)
                               : (sel ? gold : Color::rgba(1.0f, 1.0f, 1.0f, 0.85f)));
    }
    const std::string hint = ui.get("pause.hint");
    if (!hint.empty()) {
        const float hp = 22.0f * F;
        const float hw = ren.text_width(s.font, hint.c_str(), hp);
        ren.draw_text(s.font, hint.c_str(), (static_cast<float>(w) - hw) / 2.0f,
                      static_cast<float>(h) * 0.90f, hp, Color::rgba(1.0f, 1.0f, 1.0f, 0.5f));
    }
}

// Truncate a UTF-8 string to at most `max_cp` code points without splitting a
// multi-byte sequence (CJK-safe). Used by the backlog rows so one entry fits
// a single row.
std::string truncate_utf8(const std::string& s, size_t max_cp) {
    size_t cp = 0, i = 0;
    const size_t n = s.size();
    while (i < n && cp < max_cp) {
        const unsigned char c = static_cast<unsigned char>(s[i]);
        const size_t len = (c < 0x80) ? 1 : (c < 0xE0) ? 2 : (c < 0xF0) ? 3 : 4;
        if (i + len > n) break;
        i += len;
        ++cp;
    }
    return s.substr(0, i);
}

// Backlog row geometry: rows start below the title band, 30*F tall, spanning
// the central list column. Shared by draw_backlog_overlay and the input
// hit-test so the mouse and the drawn rows always agree. Returns -1 outside
// the list area (or past the visible window bottom).
int backlog_row_at(int mx, int my, int w, int h, float F, size_t n) {
    const float y0   = static_cast<float>(h) * 0.06f + 56.0f * F;
    const float row_h = 30.0f * F;
    const float left  = static_cast<float>(w) * 0.06f;
    const float row_w = static_cast<float>(w) * 0.88f;
    if (n == 0 || my < y0) return -1;
    if (static_cast<float>(mx) < left || static_cast<float>(mx) > left + row_w)
        return -1;
    const int i = static_cast<int>((static_cast<float>(my) - y0) / row_h);
    if (i < 0 || static_cast<size_t>(i) >= n) return -1;
    if (static_cast<float>(y0) + static_cast<float>(i + 1) * row_h >
        static_cast<float>(h) * 0.94f) {
        return -1;  // past the visible window bottom
    }
    return i;
}

// Dialogue history overlay (Phase G2 player freedom). A dimmed full-screen
// list of every line the player has seen; the cursor row highlights. The
// scroll window hugs the cursor (see backlog_window_start). Enter / click
// jumps back to the selected line.
void draw_backlog_overlay(Renderer& ren, const Scene& s,
                          const sunset_runtime::UiStrings& ui,
                          const sunset_runtime::Backlog& backlog,
                          size_t cursor, int w, int h, float F) {
    ren.draw_rect(0.0f, 0.0f, static_cast<float>(w), static_cast<float>(h),
                  Color::rgba(0.0f, 0.0f, 0.0f, 0.72f));
    if (s.font == sunset::kInvalidFont) return;
    const Color gold = Color::rgb(1.0f, 0.86f, 0.55f);
    const std::string title = ui.get("history.title");
    if (!title.empty()) {
        const float ttlp = 40.0f * F;
        const float tw = ren.text_width(s.font, title.c_str(), ttlp);
        ren.draw_text(s.font, title.c_str(), (static_cast<float>(w) - tw) / 2.0f,
                      static_cast<float>(h) * 0.06f, ttlp, gold);
    }
    const size_t n = backlog.size();
    if (n == 0) {
        const std::string empty = ui.get("history.empty");
        if (!empty.empty()) {
            const float ep = 22.0f * F;
            const float ew = ren.text_width(s.font, empty.c_str(), ep);
            ren.draw_text(s.font, empty.c_str(), (static_cast<float>(w) - ew) / 2.0f,
                          static_cast<float>(h) * 0.5f, ep,
                          Color::rgba(1.0f, 1.0f, 1.0f, 0.6f));
        }
        return;
    }
    const float y0   = static_cast<float>(h) * 0.06f + 56.0f * F;
    const float row_h = 30.0f * F;
    const float left  = static_cast<float>(w) * 0.06f;
    const float row_w = static_cast<float>(w) * 0.88f;
    const size_t visible = static_cast<size_t>(
        (static_cast<float>(h) * 0.88f - y0) / row_h);
    const size_t start = sunset_runtime::backlog_window_start(n, cursor, visible);
    for (size_t i = start; i < n; ++i) {
        const float y = y0 + static_cast<float>(i - start) * row_h;
        if (y + row_h > static_cast<float>(h) * 0.94f) break;
        const bool sel = (i == cursor);
        if (sel) {
            ren.draw_rect(left, y, row_w, row_h,
                          Color::rgba(1.0f, 0.86f, 0.55f, 0.16f));
        }
        const auto* e = backlog.at(i);
        if (!e) continue;
        std::string text = e->speaker.empty() ? e->line : (e->speaker + ": " + e->line);
        text = truncate_utf8(text, 48);
        const float lp = 20.0f * F;
        ren.draw_text(s.font, text.c_str(), left + 6.0f * F,
                      y + (row_h - lp * 0.72f) / 2.0f, lp,
                      sel ? gold : Color::rgba(1.0f, 1.0f, 1.0f, 0.85f));
    }
    const std::string hint = ui.get("history.hint");
    if (!hint.empty()) {
        const float hp = 22.0f * F;
        const float hw = ren.text_width(s.font, hint.c_str(), hp);
        ren.draw_text(s.font, hint.c_str(), (static_cast<float>(w) - hw) / 2.0f,
                      static_cast<float>(h) * 0.90f, hp,
                      Color::rgba(1.0f, 1.0f, 1.0f, 0.5f));
    }
}

// Save-slot picker (pause menu > 保存游戏). Same paginated grid as the load
// overlay; Enter writes the current play position into the highlighted slot
// instead of restoring one.
void draw_save_slots_overlay(Renderer& ren, ResourceArchive& res, Scene& s,
                             const fs::path& root, const sunset_runtime::UiStrings& ui,
                             int cursor, int w, int h, float F, bool save_enabled,
                             Color slot_bg_color, const std::string& slot_bg_image,
                             int mx = -1, int my = -1) {
    draw_slot_grid(ren, res, s, root, ui, "save.title", "save.slot_format",
                   "save.slot_empty", "save.hint", 0 /*Save tab*/, cursor, w, h, F, save_enabled,
                   slot_bg_color, slot_bg_image, mx, my);
}

// Computes the byte offset of every Unicode code-point boundary in `s`.
// out[0] == 0 and out.back() == s.size(); out.size() == (#code points) + 1.
// Lets us slice a UTF-8 string at character boundaries for streaming text
// (so CJK / mixed text never truncates a multi-byte glyph mid-stream).
void utf8_cp_offsets(const std::string& s, std::vector<size_t>& out) {
    out.clear();
    out.push_back(0);
    const unsigned char* p = reinterpret_cast<const unsigned char*>(s.data());
    const size_t n = s.size();
    for (size_t i = 0; i < n; ) {
        const unsigned char c = p[i];
        const int len = (c < 0x80) ? 1 : (c < 0xE0) ? 2 : (c < 0xF0) ? 3 : 4;
        i += static_cast<size_t>(len);
        out.push_back(i);
    }
    if (out.back() != n) out.push_back(n);
}

// Draw the auto/skip mode indicator in the top-right corner of the story.
static void draw_auto_skip_indicator(Renderer& ren, const Scene& s,
                                     bool auto_mode, int skip_mode,
                                     int w, float F) {
    if (s.font == sunset::kInvalidFont) return;
    if (!auto_mode && skip_mode == 0) return;
    const float hp = 24.0f * F;
    const std::string text = auto_mode ? "AUTO" : "SKIP";
    const Color col = auto_mode
        ? Color::rgba(0.3f, 0.8f, 1.0f, 0.85f)  // cyan for auto
        : Color::rgba(1.0f, 0.7f, 0.2f, 0.85f);  // orange for skip
    const float tw = ren.text_width(s.font, text.c_str(), hp);
    const float x = static_cast<float>(w) - tw - 20.0f * F;
    const float y = 12.0f * F;
    // Soft background pill.
    const float pill_w = tw + 20.0f * F;
    const float pill_h = hp + 8.0f * F;
    ren.draw_rect(x - 8.0f * F, y - 2.0f * F, pill_w, pill_h,
                  Color::rgba(0.0f, 0.0f, 0.0f, 0.45f));
    ren.draw_text(s.font, text.c_str(), x, y + 2.0f * F, hp, col);
}

// CG Gallery overlay: a grid of thumbnails with lock/unlock state.
static void draw_cg_gallery(Renderer& ren, ResourceArchive& res, Scene& s,
                            const std::vector<CgEntry>& cg_list,
                            int cursor, int scroll,
                            int w, int h, float F, bool fullscreen_view) {
    const Color gold = Color::rgb(1.0f, 0.86f, 0.55f);
    // Dark background.
    ren.draw_rect(0.0f, 0.0f, static_cast<float>(w), static_cast<float>(h),
                  Color::rgba(0.05f, 0.05f, 0.12f, 0.95f));
    if (s.font == sunset::kInvalidFont) return;
    // Title.
    {
        const std::string t = "CG Gallery";
        const float ttlp = 40.0f * F;
        const float tw = ren.text_width(s.font, t.c_str(), ttlp);
        ren.draw_text(s.font, t.c_str(), (static_cast<float>(w) - tw) / 2.0f,
                      static_cast<float>(h) * 0.06f, ttlp, gold);
    }
    if (cg_list.empty()) {
        const std::string empty = "暂无 CG";
        const float ep = 22.0f * F;
        const float ew = ren.text_width(s.font, empty.c_str(), ep);
        ren.draw_text(s.font, empty.c_str(), (static_cast<float>(w) - ew) / 2.0f,
                      static_cast<float>(h) * 0.5f, ep,
                      Color::rgba(1.0f, 1.0f, 1.0f, 0.5f));
        return;
    }
    const int cols = 4;
    const float cell_w = static_cast<float>(w) * 0.20f;
    const float cell_h = cell_w * 0.5625f;  // 16:9
    const float gap_x = static_cast<float>(w) * 0.04f;
    const float gap_y = 16.0f * F;
    const float grid_x = (static_cast<float>(w) - cols * cell_w - (cols - 1) * gap_x) / 2.0f;
    const float grid_y = static_cast<float>(h) * 0.12f;
    for (int i = scroll; i < static_cast<int>(cg_list.size()); ++i) {
        const int col = (i - scroll) % cols;
        const int row = (i - scroll) / cols;
        const float cx = grid_x + col * (cell_w + gap_x);
        const float cy = grid_y + row * (cell_h + gap_y);
        if (cy + cell_h > static_cast<float>(h) * 0.90f) break;
        const bool sel = (i == cursor);
        const auto& e = cg_list[i];
        // Thumbnail or locked placeholder.
        if (e.unlocked) {
            TextureHandle tex = sunset::kInvalidTexture;
            static std::string last_cg;
            static TextureHandle cached_tex = sunset::kInvalidTexture;
            if (!e.image.empty()) {
                tex = load_cached(ren, res, cached_tex, e.image, last_cg);
            }
            if (tex != sunset::kInvalidTexture) {
                ren.draw_texture(tex, cx, cy, cell_w, cell_h);
            } else {
                ren.draw_rect(cx, cy, cell_w, cell_h,
                              Color::rgba(0.15f, 0.15f, 0.25f, 0.8f));
            }
        } else {
            // Locked: dark rectangle with a lock icon.
            ren.draw_rect(cx, cy, cell_w, cell_h,
                          Color::rgba(0.08f, 0.08f, 0.15f, 0.9f));
            const std::string lock = "\xF0\x9F\x94\x92";  // lock emoji
            const float lp = 32.0f * F;
            const float lw = ren.text_width(s.font, lock.c_str(), lp);
            ren.draw_text(s.font, lock.c_str(), cx + (cell_w - lw) / 2.0f,
                          cy + (cell_h - lp * 0.72f) / 2.0f, lp,
                          Color::rgba(0.5f, 0.5f, 0.6f, 0.6f));
        }
        // Selection border.
        if (sel) {
            ren.draw_rect(cx - 2.0f * F, cy - 2.0f * F,
                          cell_w + 4.0f * F, cell_h + 4.0f * F, gold);
        }
        // Label below the cell.
        const float lvp = 18.0f * F;
        const float lw = ren.text_width(s.font, e.label.c_str(), lvp);
        ren.draw_text(s.font, e.label.c_str(), cx + (cell_w - lw) / 2.0f,
                      cy + cell_h + 4.0f * F, lvp,
                      sel ? gold : Color::rgba(1.0f, 1.0f, 1.0f, 0.7f));
    }
    // Hint.
    const std::string hint = "点击查看  Esc 返回";
    const float hp = 20.0f * F;
    const float hw = ren.text_width(s.font, hint.c_str(), hp);
    ren.draw_text(s.font, hint.c_str(), (static_cast<float>(w) - hw) / 2.0f,
                  static_cast<float>(h) * 0.94f, hp,
                  Color::rgba(1.0f, 1.0f, 1.0f, 0.5f));
}

// Music Room overlay: a list of tracks with play/stop controls.
static void draw_music_room(Renderer& ren, const Scene& s,
                            const std::vector<MusicTrack>& music_list,
                            int cursor, int scroll,
                            bool playing, bool paused, float progress,
                            int w, int h, float F) {
    const Color gold = Color::rgb(1.0f, 0.86f, 0.55f);
    ren.draw_rect(0.0f, 0.0f, static_cast<float>(w), static_cast<float>(h),
                  Color::rgba(0.05f, 0.05f, 0.12f, 0.95f));
    if (s.font == sunset::kInvalidFont) return;
    // Title.
    {
        const std::string t = "Music Room";
        const float ttlp = 40.0f * F;
        const float tw = ren.text_width(s.font, t.c_str(), ttlp);
        ren.draw_text(s.font, t.c_str(), (static_cast<float>(w) - tw) / 2.0f,
                      static_cast<float>(h) * 0.06f, ttlp, gold);
    }
    if (music_list.empty()) {
        const std::string empty = "暂无音乐";
        const float ep = 22.0f * F;
        const float ew = ren.text_width(s.font, empty.c_str(), ep);
        ren.draw_text(s.font, empty.c_str(), (static_cast<float>(w) - ew) / 2.0f,
                      static_cast<float>(h) * 0.5f, ep,
                      Color::rgba(1.0f, 1.0f, 1.0f, 0.5f));
        return;
    }
    const float list_x = static_cast<float>(w) * 0.10f;
    const float list_w = static_cast<float>(w) * 0.65f;
    const float row_h = 44.0f * F;
    const float start_y = static_cast<float>(h) * 0.14f;
    const int n = static_cast<int>(music_list.size());
    for (int i = scroll; i < n; ++i) {
        const float y = start_y + (i - scroll) * row_h;
        if (y + row_h > static_cast<float>(h) * 0.85f) break;
        const bool sel = (i == cursor);
        const bool is_playing = (playing && sel);
        // Row background.
        if (sel) {
            ren.draw_rect(list_x, y, list_w, row_h,
                          Color::rgba(gold.r, gold.g, gold.b, 0.12f));
        }
        // Play indicator.
        const std::string play_mark = is_playing ? "\u25B6 " : "  ";
        const float lp = 22.0f * F;
        const float lw = ren.text_width(s.font, (play_mark + music_list[i].label).c_str(), lp);
        ren.draw_text(s.font, (play_mark + music_list[i].label).c_str(),
                      list_x, y + (row_h - lp * 0.72f) / 2.0f, lp,
                      is_playing ? gold
                                 : (sel ? Color::kWhite
                                        : Color::rgba(1.0f, 1.0f, 1.0f, 0.8f)));
    }
    // Progress bar for the currently playing track.
    if (playing && cursor >= 0 && cursor < n) {
        const float pb_x = static_cast<float>(w) * 0.10f;
        const float pb_y = static_cast<float>(h) * 0.86f;
        const float pb_w = static_cast<float>(w) * 0.65f;
        const float pb_h = 6.0f * F;
        // Track.
        ren.draw_rect(pb_x, pb_y, pb_w, pb_h,
                      Color::rgba(1.0f, 1.0f, 1.0f, 0.15f));
        // Fill.
        if (progress > 0.0f) {
            ren.draw_rect(pb_x, pb_y, pb_w * progress, pb_h, gold);
        }
        // Now-playing label.
        const std::string now = "\u25B6 " + music_list[cursor].label;
        const float np = 20.0f * F;
        const float nw = ren.text_width(s.font, now.c_str(), np);
        ren.draw_text(s.font, now.c_str(), (static_cast<float>(w) - nw) / 2.0f,
                      pb_y + pb_h + 8.0f * F, np, gold);
    }
    // Hint.
    const std::string hint = "点击播放  Esc 返回";
    const float hp = 20.0f * F;
    const float hw = ren.text_width(s.font, hint.c_str(), hp);
    ren.draw_text(s.font, hint.c_str(), (static_cast<float>(w) - hw) / 2.0f,
                  static_cast<float>(h) * 0.94f, hp,
                  Color::rgba(1.0f, 1.0f, 1.0f, 0.5f));
}

static void draw_voice_gallery(Renderer& ren, const Scene& s,
                               const std::vector<VoiceEntry>& voice_list,
                               int cursor, int scroll,
                               int playing_index,
                               int w, int h, float F) {
    const Color gold = Color::rgb(1.0f, 0.86f, 0.55f);
    ren.draw_rect(0.0f, 0.0f, static_cast<float>(w), static_cast<float>(h),
                  Color::rgba(0.05f, 0.05f, 0.12f, 0.95f));
    if (s.font == sunset::kInvalidFont) return;
    // Title.
    {
        const std::string t = "Voice Gallery";
        const float ttlp = 40.0f * F;
        const float tw = ren.text_width(s.font, t.c_str(), ttlp);
        ren.draw_text(s.font, t.c_str(), (static_cast<float>(w) - tw) / 2.0f,
                      static_cast<float>(h) * 0.06f, ttlp, gold);
    }
    if (voice_list.empty()) {
        const std::string empty = "暂无语音";
        const float ep = 22.0f * F;
        const float ew = ren.text_width(s.font, empty.c_str(), ep);
        ren.draw_text(s.font, empty.c_str(), (static_cast<float>(w) - ew) / 2.0f,
                      static_cast<float>(h) * 0.5f, ep,
                      Color::rgba(1.0f, 1.0f, 1.0f, 0.5f));
        return;
    }
    const float list_x = static_cast<float>(w) * 0.10f;
    const float list_w = static_cast<float>(w) * 0.65f;
    const float row_h = 44.0f * F;
    const float start_y = static_cast<float>(h) * 0.14f;
    const int n = static_cast<int>(voice_list.size());
    for (int i = scroll; i < n; ++i) {
        const float y = start_y + (i - scroll) * row_h;
        if (y + row_h > static_cast<float>(h) * 0.85f) break;
        const bool sel = (i == cursor);
        const bool is_playing = (playing_index == i);
        const bool locked = !voice_list[i].unlocked;
        // Row background.
        if (sel) {
            ren.draw_rect(list_x, y, list_w, row_h,
                          Color::rgba(gold.r, gold.g, gold.b, 0.12f));
        }
        // Lock/unlock indicator.
        const std::string mark = locked ? "[LOCKED] " : (is_playing ? "\u25B6 " : "  ");
        const float lp = 22.0f * F;
        const float lw = ren.text_width(s.font, (mark + voice_list[i].label).c_str(), lp);
        const Color text_col = locked
            ? Color::rgba(0.5f, 0.5f, 0.5f, 0.5f)
            : (is_playing ? gold
                          : (sel ? Color::kWhite
                                 : Color::rgba(1.0f, 1.0f, 1.0f, 0.8f)));
        ren.draw_text(s.font, (mark + voice_list[i].label).c_str(),
                      list_x, y + (row_h - lp * 0.72f) / 2.0f, lp, text_col);
    }
    // Hint.
    const std::string hint = "点击播放语音  Esc 返回";
    const float hp = 20.0f * F;
    const float hw = ren.text_width(s.font, hint.c_str(), hp);
    ren.draw_text(s.font, hint.c_str(), (static_cast<float>(w) - hw) / 2.0f,
                  static_cast<float>(h) * 0.94f, hp,
                  Color::rgba(1.0f, 1.0f, 1.0f, 0.5f));
}

void draw_scene(Renderer& ren, ResourceArchive& res, Scene& s,
                ScriptHost& script, int w, int h,
                float dt, float stream_cps, bool frozen = false) {
    // Apply shake offset (Phase 6).
    const float shx = script.shake_offset_x();
    const float shy = script.shake_offset_y();

    // Phase 7.5: window-driven scale. 1.0 at the 720p design baseline; grows
    // with the backbuffer so text (and its rasterization pixels) scale with the
    // window / fullscreen size.
    const float F = s.ui_scale;
    const float title_px    = kTitleFontPx    * F;
    const float tag_px      = kTagFontPx      * F;
    const float speaker_px  = kSpeakerFontPx  * F;
    const float dialogue_px = kDialogueFontPx * F;
    const float menu_prompt_px    = kMenuPromptPx    * F;
    const float menu_opt_sel_px   = kMenuOptSelPx    * F;
    const float menu_opt_unsel_px = kMenuOptUnselPx  * F;
    // Inner padding / container sizes also scale so the (already window-scaled)
    // text fits the dialogue box instead of overflowing it.
    const float pad_x      = 34.0f * F;
    const float pad_top    = 20.0f * F;
    const float tag_pad_x  = 28.0f * F;
    const float tag_pad_y  = 7.0f  * F;
    const float tag_w      = 140.0f * F;
    const float tag_h      = 38.0f  * F;

    // Background (script-driven with procedural fallback).
    // Apply background animation (pan/zoom) transform.
    const float bg_zoom = s.bg_anim.zoom_active ? s.bg_anim.zoom_scale : 1.0f;
    const float bg_pan_x = s.bg_anim.pan_active ? s.bg_anim.pan_x : 0.0f;
    const float bg_pan_y = s.bg_anim.pan_active ? s.bg_anim.pan_y : 0.0f;
    const float bg_zw = static_cast<float>(w) * bg_zoom;
    const float bg_zh = static_cast<float>(h) * bg_zoom;
    const float bg_ox = (bg_zw - static_cast<float>(w)) * bg_pan_x * 0.5f;
    const float bg_oy = (bg_zh - static_cast<float>(h)) * bg_pan_y * 0.5f;
    const float bg_draw_x = shx - bg_ox;
    const float bg_draw_y = shy - bg_oy;

    if (script.fade_crossfade()) {
        // True crossfade: the OLD background fades out while the NEW one
        // fades in (no black flash). Both are cached independently so each
        // loads only once.
        const float t = script.fade_progress();
        TextureHandle prev = sunset::kInvalidTexture;
        if (!script.fade_prev_bg().empty()) {
            prev = load_cached(ren, res, s.xfade_prev_tex,
                               script.fade_prev_bg(), s.xfade_prev_path);
            if (prev != sunset::kInvalidTexture) s.xfade_prev_tex = prev;
        }
        TextureHandle nw = sunset::kInvalidTexture;
        if (!script.fade_new_bg().empty()) {
            nw = load_cached(ren, res, s.xfade_new_tex,
                            script.fade_new_bg(), s.xfade_new_path);
            if (nw != sunset::kInvalidTexture) s.xfade_new_tex = nw;
        }
        // Old at (1 - t), then new at t on top — a real dissolve.
        if (prev != sunset::kInvalidTexture) {
            ren.draw_texture(prev, bg_draw_x, bg_draw_y, bg_zw, bg_zh,
                            Color::rgba(1.0f, 1.0f, 1.0f, 1.0f - t));
        }
        if (nw != sunset::kInvalidTexture) {
            ren.draw_texture(nw, bg_draw_x, bg_draw_y, bg_zw, bg_zh,
                            Color::rgba(1.0f, 1.0f, 1.0f, t));
        }
    } else {
        TextureHandle bg = s.bg;
        if (!script.background().empty()) {
            bg = load_cached(ren, res, s.bg, script.background(), s.last_bg);
        }
        if (bg == sunset::kInvalidTexture) {
            if (s.bg == sunset::kInvalidTexture) s.bg = make_gradient_bg(ren, 1280, 720);
            bg = s.bg;
        } else {
            s.bg = bg;
        }
        ren.draw_texture(bg, bg_draw_x, bg_draw_y, bg_zw, bg_zh);
    }

    // ---- Image layers (drawn in z-order, above bg, below characters) -------
    {
        // Sort layers by z ascending.
        auto sorted = s.image_layers;
        std::sort(sorted.begin(), sorted.end(),
            [](const auto& a, const auto& b) { return a.z < b.z; });
        for (auto& layer : sorted) {
            if (!layer.visible || layer.path.empty()) continue;
            // Load texture if needed.
            TextureHandle tex = layer.tex;
            if (tex == sunset::kInvalidTexture) {
                auto data = res.read(layer.path);
                if (data) {
                    tex = ren.load_texture_mem(data->data(), data->size());
                    if (tex != sunset::kInvalidTexture) {
                        // Update the cached texture in the scene (using name lookup).
                        for (auto& sl : s.image_layers) {
                            if (sl.name == layer.name) { sl.tex = tex; break; }
                        }
                    }
                }
            }
            if (tex == sunset::kInvalidTexture) continue;
            // Compute position and size. w/h = 0 means auto-size from texture.
            const float lx = layer.x * static_cast<float>(w) + shx;
            const float ly = layer.y * static_cast<float>(h) + shy;
            float lw = layer.w * static_cast<float>(w);
            float lh = layer.h * static_cast<float>(h);
            if (lw <= 0.0f || lh <= 0.0f) {
                // Auto-size: use texture's native size (rendered at 1:1 pixel).
                // Since we don't have a texture size query, use a reasonable default.
                lw = static_cast<float>(w) * 0.5f;
                lh = static_cast<float>(h) * 0.5f;
            }
            ren.draw_texture(tex, lx, ly, lw, lh);
        }
    }

    // Title bar with gradient overlay (height scales with the UI scale).
    ren.draw_rect(shx, shy, static_cast<float>(w), 56.0f * F, Color::rgba(0, 0, 0, 0.40f));
    // Title text with shadow (DirectWrite atlas).
    if (s.font != sunset::kInvalidFont) {
        ren.draw_text(s.font, s.title.c_str(), 19.0f * F + shx, 13.0f * F + shy, title_px,
                      Color::rgba(0, 0, 0, 0.50f));
        ren.draw_text(s.font, s.title.c_str(), 18.0f * F + shx, 12.0f * F + shy, title_px,
                      Color::rgb(1.0f, 0.86f, 0.55f));
        ren.draw_text(s.font, "SunsetGal", 19.0f * F + shx, 39.0f * F + shy, tag_px,
                      Color::rgba(0, 0, 0, 0.40f));
        ren.draw_text(s.font, "SunsetGal", 18.0f * F + shx, 38.0f * F + shy, tag_px,
                      Color::rgba(1, 1, 1, 0.55f));
    }

    // Rotating orb (demonstrates draw_texture_rot). Skipped while frozen so the
    // paused background is truly static (not just input-frozen).
    if (s.orb != sunset::kInvalidTexture) {
        ren.draw_texture_rot(s.orb, static_cast<float>(w) * 0.82f + shx, 90.0f + shy,
                             56.0f, 56.0f, s.angle, Color::rgba(1, 1, 1, 0.85f));
        if (!frozen) {
            s.angle += 0.8f;
            if (s.angle > 360.0f) s.angle -= 360.0f;
        }
    }

    // Character sprites (script-driven, layered by z ascending). Each named
    // slot is drawn back-to-front with its own tint and scale.
    {
        bool primary_set = false;
        for (const auto& cv : script.characters()) {
            if (!cv.visible || cv.path.empty()) continue;
            TextureHandle& th = s.char_tex_[cv.name];
            std::string& lp = s.last_char_path_[cv.name];
            const TextureHandle tex = load_cached(ren, res, th, cv.path, lp);
            if (tex != sunset::kInvalidTexture) {
                th = tex;
                int cw = 0, chh = 0;
                ren.texture_size(tex, cw, chh);
                if (cw > 0 && chh > 0) {
                    const float scale = static_cast<float>(h) * cv.h /
                                        static_cast<float>(chh) * cv.scale;
                    const float x = static_cast<float>(w) * cv.x + shx;
                    const float ybot = static_cast<float>(h) * (1.0f - cv.y) + shy;
                    const float y = ybot - chh * scale;
                    ren.draw_texture(tex, x, y, cw * scale, chh * scale,
                                     Color::rgba(cv.tint_r, cv.tint_g, cv.tint_b, cv.tint_a));
                }
            }
            if (!primary_set) { s.last_ch = cv.path; primary_set = true; }
        }
    }

    // Dialogue box (9-slice).
    const float bx = static_cast<float>(w) * 0.07f + shx;
    const float by = static_cast<float>(h) * 0.64f + shy;
    const float bw = static_cast<float>(w) * 0.86f;
    const float bh = static_cast<float>(h) * 0.30f;
    // Lift the box off the scene with a soft shadow (additive only).
    draw_soft_shadow(ren, bx, by, bw, bh, F);
    if (s.box != sunset::kInvalidTexture) {
        ren.draw_nine_slice(s.box, bx, by, bw, bh, NineSlice{24, 24, 24, 24});
    } else {
        ren.draw_rect(bx, by, bw, bh, Color::rgba(0.08f, 0.08f, 0.15f, 0.9f));
    }

    if (s.font != sunset::kInvalidFont) {
        const bool menu = script.menu_active();
        const std::string& spk = script.speaker();
        const std::string& line = script.line();

        // ---- Dialogue streaming (typewriter) -----------------------------
        // Reveal `line` one Unicode code point at a time so subtitles are not
        // shown instantly. State lives in Scene and survives across frames.
        bool stream_done = true;
        std::string visible;
        if (!menu && !line.empty()) {
            if (s.stream_line != line) {
                s.stream_line = line;
                utf8_cp_offsets(line, s.stream_cp_offsets);
                s.stream_chars = 0.0f;
                s.stream_done  = false;
            }
            stream_done = s.stream_done;
            if (!stream_done) {
                if (s.stream_instant) {
                    s.stream_chars = static_cast<float>(s.stream_cp_offsets.size() - 1);
                    s.stream_done  = true;
                    stream_done    = true;
                } else if (!frozen) {
                    s.stream_chars += stream_cps * dt;
                    const float total = static_cast<float>(s.stream_cp_offsets.size() - 1);
                    if (s.stream_chars >= total) {
                        s.stream_chars = total;
                        s.stream_done  = true;
                        stream_done    = true;
                    }
                }
            }
            const size_t vis = (s.stream_cp_offsets.empty())
                                   ? 0
                                   : static_cast<size_t>(s.stream_chars);
            // `vis` is a code-point count; map it to the byte offset of that
            // code-point boundary so we always slice valid UTF-8 (never a
            // partial multi-byte glyph).
            const size_t byte_len = (vis < s.stream_cp_offsets.size())
                                       ? s.stream_cp_offsets[vis]
                                       : line.size();
            visible = line.substr(0, byte_len);
        }

        // ---- Speaker name tag (improved) ---------------------------------
        if (!menu && !spk.empty()) {
            const float tag_x = bx + tag_pad_x;
            const float tag_y = by - tag_h;
            draw_soft_shadow(ren, tag_x, tag_y, tag_w, tag_h, F, 0.6f);
            // Speaker tag background (rounded via 9-slice-like approach).
            ren.draw_rect(tag_x, tag_y, tag_w, tag_h,
                          Color::rgba(0.50f, 0.25f, 0.80f, 0.95f));
            // Small triangle pointing down to the dialogue box.
            const float tri_size = 8.0f * F;
            ren.draw_rect(tag_x + 28.0f * F, tag_y + tag_h, tri_size, tri_size,
                          Color::rgba(0.50f, 0.25f, 0.80f, 0.95f));
            // Speaker name text with shadow (DirectWrite atlas).
            ren.draw_text(s.font, spk.c_str(), tag_x + 16.0f * F + 1.0f * F, tag_y + tag_pad_y + 1.0f * F,
                          speaker_px, Color::rgba(0, 0, 0, 0.40f));
            ren.draw_text(s.font, spk.c_str(), tag_x + 16.0f * F, tag_y + tag_pad_y,
                          speaker_px, Color::kWhite);
        }

        // ---- Dialogue text (with shadow) ----------------------------------
        if (!menu && !line.empty()) {
            // Use draw_text_box with the DirectWrite atlas (word wrapping
            // handled internally by the glyph-layout engine). `visible` is the
            // streamed prefix of `line`, so text types out instead of popping in.
            const float max_w = bw - 68.0f * F;
            const float text_size = dialogue_px;
            const float txt_x = bx + pad_x;
            const float txt_y = by + pad_top;
            const char* txt = visible.c_str();

            // Shadow layer (offset by 1px, scaled with the UI).
            ren.draw_text_box(s.font, txt, txt_x + 1.0f * F, txt_y + 1.0f * F,
                              max_w, text_size, Color::rgba(0, 0, 0, 0.45f));
            // Main text layer (colour comes from the CSS `ui.dialogue` override
            // when set, otherwise the built-in near-white).
            ren.draw_text_box(s.font, txt, txt_x, txt_y,
                              max_w, text_size, s.dialogue_text);
        }

        // ---- Menu: choices rendered as on-screen buttons (NOT inside the
        //      dialogue box). The dialogue box is left empty during a choice. --
        if (menu) {
            const auto& choices = script.menu_choices();
            const int cursor = script.menu_cursor();
            const std::string& prompt = script.menu_prompt();
            const bool has_prompt = !prompt.empty();

            // Dim the whole scene so the buttons read clearly and the (empty)
            // dialogue box recedes into the background.
            ren.draw_rect(0.0f, 0.0f, static_cast<float>(w), static_cast<float>(h),
                          Color::rgba(0.02f, 0.02f, 0.06f, 0.55f));

            // Centered vertical stack of buttons. MUST mirror menu_option_at()
            // in ui_geometry.h EXACTLY (same btn_w/btn_h/gap/prompt_h math).
            const float btn_w   = static_cast<float>(w) * 0.46f;
            const float btn_h   = 58.0f * F;
            const float gap     = 20.0f * F;
            const float prompt_h = has_prompt ? 44.0f * F : 0.0f;
            const float n = static_cast<float>(choices.size());
            const float stack_h = prompt_h + n * btn_h + (n > 1.0f ? (n - 1.0f) * gap : 0.0f);
            const float start_y = (static_cast<float>(h) - stack_h) / 2.0f;
            const float btn_x   = (static_cast<float>(w) - btn_w) / 2.0f;

            // Prompt line, centered above the buttons.
            if (has_prompt) {
                const float pw = ren.text_width(s.font, prompt.c_str(), menu_prompt_px);
                const float px = btn_x + (btn_w - pw) / 2.0f;
                ren.draw_text(s.font, prompt.c_str(), px, start_y + 8.0f * F,
                              menu_prompt_px, Color::rgb(1.0f, 0.86f, 0.55f));
            }

            // Buttons.
            for (size_t i = 0; i < choices.size(); ++i) {
                const bool sel = (static_cast<int>(i) == cursor);
                const float btn_y = start_y + prompt_h + static_cast<float>(i) * (btn_h + gap);
                draw_soft_shadow(ren, btn_x, btn_y, btn_w, btn_h, F);

                // Button background: draw a custom image when configured,
                // otherwise fall back to the solid-color look. The button
                // geometry is unchanged so menu_option_at() hit-testing stays
                // exact regardless of which path is taken.
                const TextureHandle btn_img =
                    (sel && s.menu_btn_selected != sunset::kInvalidTexture)
                        ? s.menu_btn_selected
                        : s.menu_btn_normal;
                if (btn_img != sunset::kInvalidTexture) {
                    const bool sliced =
                        (s.menu_btn_slice.left + s.menu_btn_slice.top +
                         s.menu_btn_slice.right + s.menu_btn_slice.bottom) > 0;
                    if (sliced) {
                        ren.draw_nine_slice(btn_img, btn_x, btn_y, btn_w, btn_h,
                                            s.menu_btn_slice);
                    } else {
                        ren.draw_texture(btn_img, btn_x, btn_y, btn_w, btn_h);
                    }
                    // When only a single (normal) image is configured, keep the
                    // gold selection outline so the cursor is still visible.
                    if (sel && s.menu_btn_selected == sunset::kInvalidTexture) {
                        ren.draw_rect(btn_x - 3.0f * F, btn_y - 3.0f * F,
                                      btn_w + 6.0f * F, btn_h + 6.0f * F,
                                      Color::rgb(1.0f, 0.86f, 0.55f));
                        ren.draw_rect(btn_x, btn_y, 6.0f * F, btn_h,
                                      Color::rgb(1.0f, 0.86f, 0.55f));
                    }
                } else {
                    // Outer border / glow.
                    if (sel) {
                        ren.draw_rect(btn_x - 3.0f * F, btn_y - 3.0f * F,
                                      btn_w + 6.0f * F, btn_h + 6.0f * F,
                                      Color::rgb(1.0f, 0.86f, 0.55f));
                    } else {
                        ren.draw_rect(btn_x - 2.0f * F, btn_y - 2.0f * F,
                                      btn_w + 4.0f * F, btn_h + 4.0f * F,
                                      Color::rgba(0.45f, 0.40f, 0.65f, 0.45f));
                    }
                    // Button fill.
                    ren.draw_rect(btn_x, btn_y, btn_w, btn_h,
                                  sel ? Color::rgba(0.55f, 0.28f, 0.85f, 0.92f)
                                      : Color::rgba(0.18f, 0.18f, 0.30f, 0.82f));
                    // Left accent bar (selected only).
                    if (sel) {
                        ren.draw_rect(btn_x, btn_y, 6.0f * F, btn_h,
                                      Color::rgb(1.0f, 0.86f, 0.55f));
                    }
                }

                // Label, horizontally centered within the button.
                const float label_px = sel ? menu_opt_sel_px : menu_opt_unsel_px;
                const float tw = ren.text_width(s.font, choices[i].c_str(), label_px);
                const float tx = btn_x + (btn_w - tw) / 2.0f;
                const float ty = btn_y + (btn_h - label_px * 0.72f) / 2.0f;
                ren.draw_text(s.font, choices[i].c_str(), tx, ty, label_px,
                              sel ? Color::kWhite : Color::rgba(1, 1, 1, 0.88f));
            }

        }

    }

    // Phase 6: fade overlay (drawn on top of everything). Skipped while a
    // crossfade is active — the crossfade IS the background blend, and its
    // fade_alpha is intentionally 0 so no solid color is drawn.
    const float fade_alpha = script.fade_alpha();
    if (!script.fade_crossfade() && fade_alpha > 0.001f) {
        ren.draw_rect(0.0f, 0.0f, static_cast<float>(w), static_cast<float>(h),
                      Color::rgba(script.fade_r(), script.fade_g(), script.fade_b(), fade_alpha));
    }
}

}  // namespace

int main(int argc, char** argv) {
    spdlog::set_level(spdlog::level::info);
    spdlog::flush_on(spdlog::level::info);  // visible under pipes/redirection

    // MiniDump crash reporting (Phase 5).
    sunset_runtime::install_crash_handler();

    // --- Self-contained embedded Python bootstrap (Phase 11) -------------
    // Locate python310.dll from (in order of preference):
    //   1. <exedir>/python/     — shipped bundle (fully self-contained distro)
    //   2. <exedir>/            — dll placed directly next to the executable
    //   3. SG_PYTHON_DLL_DIR    — build-time fallback (developer machine)
    // Set PYTHONHOME to that directory (which must contain Lib/) so the
    // interpreter finds its standard library without any host Python install.
    {
        wchar_t exe_path[MAX_PATH] = {0};
        const DWORD n = GetModuleFileNameW(nullptr, exe_path, MAX_PATH);
        fs::path exedir;
        if (n > 0) exedir = fs::path(exe_path).parent_path();

        fs::path chosen;
        // A usable embedded Python needs BOTH python310.dll AND its standard
        // library (Lib/encodings). Requiring Lib/ here converts a partial
        // deploy or AV-quarantined bundle into a clear early diagnostic
        // instead of the cryptic "No module named 'encodings'" fatal that
        // Py_Initialize raises when PYTHONHOME has no stdlib.
        if (!exedir.empty() &&
            fs::exists(exedir / "python" / "python310.dll") &&
            fs::exists(exedir / "python" / "Lib" / "encodings")) {
            chosen = exedir / "python";
        }
        // 2) dll + stdlib next to the exe (developer layout)
        else if (!exedir.empty() &&
                 fs::exists(exedir / "python310.dll") &&
                 fs::exists(exedir / "Lib" / "encodings")) {
            chosen = exedir;
        }
#ifdef SG_PYTHON_DLL_DIR
        // 3) build-time fallback (developer machine install)
        else if (fs::exists(fs::path(utf8_to_wide(SG_PYTHON_DLL_DIR)) / "python310.dll") &&
                 fs::exists(fs::path(utf8_to_wide(SG_PYTHON_DLL_DIR)) / "Lib" / "encodings")) {
            chosen = fs::path(utf8_to_wide(SG_PYTHON_DLL_DIR));
        }
#endif

        if (!chosen.empty()) {
            SetDefaultDllDirectories(LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
            AddDllDirectory(chosen.wstring().c_str());
            // PYTHONHOME must point at the dir containing Lib/ so the embedded
            // interpreter can import the standard library on any machine.
            SetEnvironmentVariableW(L"PYTHONHOME", chosen.wstring().c_str());
            spdlog::info("[Python] using Python bundle at '{}'", chosen.string());
        } else {
            spdlog::critical(
                "[Python] No usable embedded Python: expected <exedir>/python/ "
                "(or next to the exe) to contain python310.dll AND Lib/encodings. "
                "Re-deploy with scripts/sg_build_driver.py run.");
            return 2;
        }
    }

    Options opt;
    // Detect project root: honors command-line arg first, then checks the
    // current directory and the run.exe directory (for double-click use).
    fs::path project_root;
    bool project_root_from_arg = false;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--crash-test") {
            spdlog::critical("[Crash] --crash-test: forcing a crash");
            fflush(nullptr);
            volatile int* p = nullptr;
            *p = 1;
        } else if (a == "--shot" && i + 1 < argc) {
            opt.shot_path = argv[++i];
        } else if (a == "--frames" && i + 1 < argc) {
            opt.frames = std::atoi(argv[++i]);
        } else if (a == "--title" && i + 1 < argc) {
            opt.title = utf8_to_wide(argv[++i]);
        } else if (a == "--novsync") {
            opt.vsync = false;
            opt.vsync_overridden = true;
        } else if (a == "--fullscreen") {
            opt.fullscreen = true;
            opt.fullscreen_overridden = true;   // beat "window.fullscreen"
        } else if (a == "--windowed") {
            opt.fullscreen = false;
            opt.fullscreen_overridden = true;   // beat "window.fullscreen"
        } else if (a == "--loose") {
            opt.loose = true;
        } else if (a == "--width" && i + 1 < argc) {
            opt.win_w = std::atoi(argv[++i]);
        } else if (a == "--height" && i + 1 < argc) {
            opt.win_h = std::atoi(argv[++i]);
        } else if (a == "--font" && i + 1 < argc) {
            opt.font_path = argv[++i];
        } else if (a == "--font-size" && i + 1 < argc) {
            opt.font_size = static_cast<float>(std::atof(argv[++i]));
        } else if (a == "--bg-color" && i + 1 < argc) {
            // Format: R,G,B  (0..255 or 0.0..1.0)
            const std::string rgb = argv[++i];
            float r = 0, g = 0, b = 0;
            if (std::sscanf(rgb.c_str(), "%f,%f,%f", &r, &g, &b) >= 3) {
                if (r > 1.0f || g > 1.0f || b > 1.0f) {
                    r /= 255.0f; g /= 255.0f; b /= 255.0f;
                }
                opt.bg_color_r = (std::max)(0.0f, (std::min)(1.0f, r));
                opt.bg_color_g = (std::max)(0.0f, (std::min)(1.0f, g));
                opt.bg_color_b = (std::max)(0.0f, (std::min)(1.0f, b));
                opt.has_bg_color = true;
            }
        } else if (a == "--text-speed" && i + 1 < argc) {
            opt.text_speed = std::atoi(argv[++i]);
        } else if (a == "--pause") {
            opt.pause = true;
        } else if (a == "--start-mode" && i + 1 < argc) {
            opt.start_mode = argv[++i];   // "save" | "load" | "settings"
        } else if (a == "--auto-quick-save") {
            opt.auto_quick_save = true;   // headless quick-save to slot 1 (thumbnail gen)
        } else if (a == "--crossfade") {
            opt.crossfade = true;         // headless crossfade render verification
        } else if (a == "--debug") {
            opt.debug = true;       // show the debug HUD overlay (also toggle live with F3)
        } else if (a == "--no-audio") {
            opt.no_audio = true;    // silence BGM / SFX / voice
        } else if (a == "--fps" && i + 1 < argc) {
            opt.fps_cap = std::atoi(argv[++i]);
            opt.fps_cap_overridden = true;
        } else if (a == "--trace") {
            opt.trace = true;       // log every script step to the console
        } else if (a == "--log-level" && i + 1 < argc) {
            opt.log_level = argv[++i];
        } else if (a == "-v" || a == "--verbose") {
            opt.log_level = "debug";   // shorthand for --log-level debug
        } else if (a == "--help" || a == "-h") {
            printf("Usage: run.exe [project_dir] [--shot out.png] [--frames N] "
                   "[--title T] [--novsync] [--fps N] [--width W] [--height H] "
                   "[--font path.ttf] [--font-size px] "
                   "[--bg-color R,G,B] [--text-speed cps] [--pause]\n"
                   "  Window:\n"
                   "    --fullscreen        Start in borderless fullscreen (beats window.fullscreen).\n"
                   "    --windowed          Start windowed (beats window.fullscreen).\n"
                   "                       Players can toggle at runtime with F11 unless the author\n"
                   "                       disables it via \"keys.fullscreen\": \"\" in sg_project.json.\n"
                   "    --novsync           Disable vsync (uses --fps 60 by default to spare CPU).\n"
                   "    --fps N             Cap frame rate to N FPS (0 = unlimited; default 60 when\n"
                   "                       --novsync, unlimited when vsync is on).\n"
                   "  Slot picker:\n"
                   "    --start-mode save|load|settings  Force-open the save/load picker or\n"
                   "                             Settings overlay (use with --shot to verify).\n"
                   "    --auto-quick-save        Quick-save to slot 1 on the first story frame\n"
                   "    --crossfade              Crossfade BG.jpg -> title.png at start (verify)\n"
                   "                             (headless: generates a real slot_1.png).\n"
                   "  Debug options:\n"
                   "    --debug            Show the live debug HUD (FPS, step, scene state). Toggle at runtime with F3.\n"
                   "    --log-level L      Set log verbosity: trace|debug|info|warn|error (default info).\n"
                   "    -v, --verbose      Alias for --log-level debug.\n"
                   "    --no-audio         Mute all audio (BGM/SFX/voice).\n"
                   "    --trace            Log every new script step (speaker/line/step) to the console.\n");
            return 0;
        } else if (!a.empty() && a[0] != '-') {
            project_root = fs::path(a);
            project_root_from_arg = true;
        }
    }
    // Apply --log-level / -v / --verbose (overrides the default `info` set above).
    if (!opt.log_level.empty()) {
        const auto lvl = parse_log_level(opt.log_level);
        spdlog::set_level(lvl);
        spdlog::flush_on(lvl);
        spdlog::info("[Debug] log level set to '{}'", spdlog::level::to_string_view(lvl));
    }
    if (!project_root_from_arg) {
        // No project dir from command line — try current directory,
        // then the run.exe location (for double-click convenience).
        if (fs::exists(fs::current_path() / "sg_project.json")) {
            project_root = fs::current_path();
        } else {
            const fs::path exe_dir = fs::path(argv[0]).parent_path();
            if (fs::exists(exe_dir / "sg_project.json")) {
                project_root = exe_dir;
            } else {
                project_root = fs::current_path();
            }
        }
    }
    opt.project_dir = project_root.string();

    // Phase 10: load persisted user settings (volume / text speed / font scale).
    Settings settings = load_settings(project_root);

    const auto v = sunset::engine_version();
    spdlog::info("SunsetGal runtime {}.{}.{}", v.major, v.minor, v.patch);
    spdlog::info("project root: {}", project_root.string());

    const fs::path manifest_path = project_root / "sg_project.json";
    const std::string manifest = fs::exists(manifest_path) ? read_file(manifest_path) : "";
    // Whether the author explicitly set window.fullscreen in sg_project.json
    // (vs. leaving it absent). An explicit author choice beats the player's
    // persisted fullscreen preference at launch.
    bool config_fullscreen_present = false;
    // Whether the player fullscreen toggle is available at all. False when the
    // author unbinds it via "keys.fullscreen": "" (disables both the F11 key
    // and the Settings-overlay row). Computed after the key bindings are parsed.
    bool fullscreen_enabled = false;
    // Project-customizable UI text: every overlay string lives in UiStrings
    // and can be overridden via the "ui_strings" object in sg_project.json.
    // Missing keys keep the built-in defaults (see ui_strings.h).
    sunset_runtime::UiStrings ui_strings = sunset_runtime::UiStrings::with_defaults();
    // Project-customizable key bindings ("keys" object, see ui_keys.h).
    sunset_runtime::KeyBindings key_bindings = sunset_runtime::KeyBindings::with_defaults();
    // Author-configurable auto-advance (seconds per fully-shown line, 0 = off).
    float auto_advance = 0.0f;
    // Slot-picker background: solid color, or a user-specified image (stretched
    // to fill). Honors the request "背景为纯色或用户所指定的图片".
    Color slot_bg_color = Color::rgb(1.0f, 1.0f, 1.0f);  // pure white by default
    std::string slot_bg_image;
    if (!manifest.empty()) {
        ui_strings.apply_json(json_object_value(manifest, "ui_strings"));
        key_bindings.apply_json(json_object_value(manifest, "keys"));
        // Player fullscreen toggle availability: the author can disable it by
        // unbinding the key ("keys.fullscreen": ""); that hides both the F11
        // hotkey and the Settings-overlay row.
        fullscreen_enabled = (key_bindings.fullscreen != 0);
        const auto name = json_str_value(manifest, "name");
        if (!name.empty()) opt.title = utf8_to_wide(name);
        // Phase 7: read font settings from sg_project.json. The font *path*
        // comes from the manifest; the font *size* comes from "font_size"
        // (px, overrides the kBaseFontPx code constant) unless --font-size
        // was passed on the command line.
        if (opt.font_path.empty()) {
            opt.font_path = json_str_value(manifest, "font");
        }
        // Resolve font path to project root immediately (helps with relative paths)
        if (!opt.font_path.empty()) {
            fs::path fp = opt.font_path;
            if (!fp.is_absolute()) {
                fp = project_root / opt.font_path;
                opt.font_path = fp.string();
            }
        }
        if (opt.font_size <= 0.0f) {
            const int fs = json_int_value(manifest, "font_size", 0);
            if (fs > 0) opt.font_size = static_cast<float>(fs);
        }
        if (opt.text_speed <= 0) {
            opt.text_speed = json_int_value(manifest, "text_speed", 0);
        }
        auto_advance = json_float_value(manifest, "auto_advance", 0.0f);
        if (auto_advance < 0.0f) auto_advance = 0.0f;
        const std::string sbc = json_str_value(manifest, "slot_bg_color");
        if (!sbc.empty()) slot_bg_color = parse_hex_color(sbc, slot_bg_color);
        slot_bg_image = json_str_value(manifest, "slot_bg_image");
        // Phase 7 (art filters): author defaults for the player's three
        // cosmetic checkboxes. Read from an optional "art_filters" object:
        //   "art_filters": { "vignette": true, "sepia": false, "scanlines": false }
        // Absent keys fall back to false. These only seed a first-run; a
        // persisted player choice always wins afterwards.
        const std::string art_filters = json_object_value(manifest, "art_filters");
        if (!art_filters.empty()) {
            opt.fx_vignette  = json_bool_value(art_filters, "vignette",  opt.fx_vignette);
            opt.fx_sepia     = json_bool_value(art_filters, "sepia",     opt.fx_sepia);
            opt.fx_scanlines = json_bool_value(art_filters, "scanlines", opt.fx_scanlines);
            opt.fx_hue       = json_bool_value(art_filters, "hue",       opt.fx_hue);
            opt.fx_grayscale = json_bool_value(art_filters, "grayscale", opt.fx_grayscale);
            opt.fx_invert    = json_bool_value(art_filters, "invert",    opt.fx_invert);
        }
        // "window" block: title / width / height / vsync / bg_color. CLI flags
        // (--title/--width/--height/--novsync/--bg-color) take precedence.
        const std::string win = json_object_value(manifest, "window");
        // Whether the author explicitly set window.fullscreen (vs. leaving it
        // absent). Used so an explicit author choice beats the player's
        // persisted preference (see cfg.fullscreen below).
        config_fullscreen_present = (win.find("\"fullscreen\"") != std::string::npos);
        if (!win.empty()) {
            const std::string wt = json_str_value(win, "title");
            if (!wt.empty()) opt.title = utf8_to_wide(wt);
            const int ww = json_int_value(win, "width", 0);
            const int wh = json_int_value(win, "height", 0);
            if (opt.win_w <= 0 && ww > 0) opt.win_w = ww;
            if (opt.win_h <= 0 && wh > 0) opt.win_h = wh;
            if (!opt.vsync_overridden) {
                opt.vsync = json_bool_value(win, "vsync", opt.vsync);
            }
            if (!opt.fullscreen_overridden) {
                opt.fullscreen = json_bool_value(win, "fullscreen", opt.fullscreen);
            }
            if (!opt.has_bg_color) {
                const std::string bc = json_str_value(win, "bg_color");
                if (!bc.empty()) {
                    const Color c = parse_hex_color(bc, Color::rgb(0.02f, 0.03f, 0.06f));
                    opt.has_bg_color = true;
                    opt.bg_color_r = c.r;
                    opt.bg_color_g = c.g;
                    opt.bg_color_b = c.b;
                }
            }
        }
    }

    // Phase 7 (art filters): on a FIRST run (no save/settings.json yet) the
    // player's three cosmetic checkboxes start from the author's
    // sg_project.json "art_filters" defaults (parsed just above). Once the
    // player toggles them, their choice is written to settings.json and
    // overrides the author default on subsequent launches. This keeps the
    // author in control of the baseline look while still letting the player
    // opt in/out at runtime. Purely cosmetic — never touches game logic.
    {
        const bool fresh_run = !fs::exists(project_root / "save" / "settings.json");
        if (fresh_run) {
            settings.fx_vignette  = opt.fx_vignette;
            settings.fx_sepia     = opt.fx_sepia;
            settings.fx_scanlines = opt.fx_scanlines;
            settings.fx_hue       = opt.fx_hue;
            settings.fx_grayscale = opt.fx_grayscale;
            settings.fx_invert    = opt.fx_invert;
            if (opt.fx_vignette || opt.fx_sepia || opt.fx_scanlines ||
                opt.fx_hue || opt.fx_grayscale || opt.fx_invert) {
                spdlog::info("[ArtFilters] first-run defaults from sg_project.json: "
                             "vignette={} sepia={} scanlines={} hue={} grayscale={} invert={}",
                             opt.fx_vignette, opt.fx_sepia, opt.fx_scanlines,
                             opt.fx_hue, opt.fx_grayscale, opt.fx_invert);
            }
        }
    }

    // Apply the persisted UI language (defaults to "zh"; set_lang() is a
    // no-op for unknown locales, so an out-of-range saved value is safe).
    ui_strings.set_lang(settings.lang);

    ApplicationConfig cfg;
    cfg.title       = opt.title;
    cfg.width       = opt.win_w > 0 ? opt.win_w : 1280;
    cfg.height      = opt.win_h > 0 ? opt.win_h : 720;
    cfg.vsync       = opt.vsync;
    // When vsync is off, default to a 60fps cap to prevent 100% CPU usage.
    // The user can override with --fps 0 (unlimited) or --fps N (custom cap).
    if (!opt.vsync && !opt.fps_cap_overridden) opt.fps_cap = 60;
    // Initial fullscreen precedence: CLI flag > author "window.fullscreen" >
    // the player's persisted choice (save/settings.json) > default (windowed).
    // An explicit author config wins over the persisted value so the author's
    // baseline is always honored; only when the author stays silent do we
    // remember the player's last F11 toggle.
    if (opt.fullscreen_overridden)      cfg.fullscreen = opt.fullscreen;
    else if (config_fullscreen_present) cfg.fullscreen = opt.fullscreen;
    else                                 cfg.fullscreen = settings.fullscreen;
    cfg.projectRoot = opt.project_dir;

    // Packaging model: prefer a compiled game.pyd container, then a game/
    // directory of real Cython-compiled .pyd modules (optional --method cython).
    // When either is present, the story + main page are imported from it (see
    // ApplicationConfig). Otherwise fall back to plaintext author code
    // (script/main.py) for development.
    const fs::path pyd_path = project_root / "game.pyd";
    const fs::path pyd_dir  = project_root / "game";
    if (fs::exists(pyd_path)) {
        cfg.scriptContainer = wide_to_utf8(pyd_path.wstring());
        cfg.scriptModule    = "script.main";
        cfg.mainPageModule  = "ui.main_page";
        spdlog::info("script mode: game.pyd (compiled package)");
    } else if (fs::is_directory(pyd_dir)) {
        cfg.scriptContainer = wide_to_utf8(pyd_dir.wstring());
        cfg.scriptModule    = "script.main";
        cfg.mainPageModule  = "ui.main_page";
        spdlog::info("script mode: game/ (real .pyd package)");
    } else {
        cfg.scriptPath = fs::exists(project_root / "script" / "main.py")
                             ? (project_root / "script" / "main.py").string()
                             : std::string();
        spdlog::info("script mode: {}",
                     cfg.scriptPath.empty() ? std::string("none") : std::string("plaintext .py"));
    }

    // Resource archives: prefer the new .rpa (SGRP) art package, then the
    // legacy .vpk. Both are engine-native readable. --loose forces loose files.
    const fs::path rpa_path = project_root / "assets.rpa";
    const fs::path vpk_path = project_root / "assets.vpk";
    if (!opt.loose && fs::exists(rpa_path)) {
        cfg.archivePath = rpa_path.string();  // GBK (ifstream in vpk.cpp uses ANSI)
        spdlog::info("resource mode: assets.rpa");
    } else if (!opt.loose && fs::exists(vpk_path)) {
        cfg.archivePath = vpk_path.string();
        spdlog::info("resource mode: assets.vpk");
    } else {
        spdlog::info("resource mode: loose files");
    }

    Application app;
    if (!app.init(cfg)) {
        spdlog::critical("Failed to initialize SunsetGal runtime");
        return 1;
    }

    auto& ren = app.renderer();
    // Phase 7: set background color from CLI if provided.
    if (opt.has_bg_color) {
        ren.set_clear_color(Color::rgb(opt.bg_color_r, opt.bg_color_g, opt.bg_color_b));
    } else {
        ren.set_clear_color(Color::rgb(0.02f, 0.03f, 0.06f));
    }

    Scene scene;
    scene.auto_advance = auto_advance;  // author-config (sg_project.json)
    ResourceArchive& res = app.resources();

    // Main page (title screen). If ui/main_page.json exists with >=1 button,
    // we start on the main page; otherwise we go straight into the story
    // (backward compatible).
    MainPage mp;
    // Python-driven main page (ui/main_page.py or game.pyd) takes precedence over JSON.
    const bool mp_from_python = load_main_page_script(ren, res, project_root, mp,
                                                      cfg.mainPageModule);
    if (!mp_from_python) parse_main_page(ren, res, project_root, mp);
    ren.set_grayscale(mp.grayscale);

    // ------------------------------------------------------------------------
    // Cosmetic CSS stylesheet (`assets/style.css`) — ART OPTIMIZATION ONLY.
    // It can NEVER affect game logic; the renderer is its sole consumer. A bad
    // file is logged and ignored (best-effort parse), so authoring mistakes
    // never crash the runtime.
    // ------------------------------------------------------------------------
    StyleSheet style_sheet;
    if (auto css = res.read("assets/style.css")) {
        std::string err;
        style_sheet = StyleSheet::parse(
            std::string(reinterpret_cast<const char*>(css->data()), css->size()), &err);
        if (!err.empty()) spdlog::warn("[Style] assets/style.css: {}", err);
        spdlog::info("[Style] assets/style.css parsed (filters {})",
                     style_sheet.background_filters().active() ? "active" : "identity");
    }
    // Fold the CSS dialogue colours into the scene (opt-in per field).
    if (style_sheet.dialogue().text_set)        scene.dialogue_text       = style_sheet.dialogue().text;
    if (style_sheet.dialogue().box_bg_set)      scene.dialogue_box_bg     = style_sheet.dialogue().box_bg;
    if (style_sheet.dialogue().box_border_set)  scene.dialogue_box_border = style_sheet.dialogue().box_border;

    // Compose the active visual-filter stack: CSS defaults, gated by the
    // player's effect checkboxes (Settings overlay). When a checkbox is OFF the
    // effect is forced to 0; when ON it uses the CSS strength (or a sensible
    // default if the file didn't set it). Called again whenever a checkbox flips.
    const auto apply_visual_filters = [&]() {
        VisualFilters vf = style_sheet.background_filters();
        // Preserve the author's startup saturation unless the CSS overrides it.
        const float author_sat = 1.0f + static_cast<float>(mp.grayscale) / 128.0f;
        if (vf.saturate == 1.0f && author_sat != 1.0f) vf.saturate = author_sat;
        vf.vignette  = settings.fx_vignette  ? (vf.vignette  > 0.0f ? vf.vignette  : 0.5f)  : 0.0f;
        vf.sepia     = settings.fx_sepia     ? (vf.sepia     > 0.0f ? vf.sepia     : 0.5f)  : 0.0f;
        vf.scanlines = settings.fx_scanlines ? (vf.scanlines > 0.0f ? vf.scanlines : 0.35f) : 0.0f;
        // hue-rotate / grayscale / invert — same "CSS wins, else checkbox default" rule.
        vf.hue       = settings.fx_hue       ? (vf.hue       != 0.0f ? vf.hue       : 15.0f) : 0.0f;
        vf.grayscale = settings.fx_grayscale ? (vf.grayscale > 0.0f ? vf.grayscale : 1.0f)  : 0.0f;
        vf.invert    = settings.fx_invert    ? (vf.invert    > 0.0f ? vf.invert    : 1.0f)  : 0.0f;
        ren.set_visual_filters(vf);
    };
    apply_visual_filters();

    enum class RunMode { MainPage, Story, Settings, LoadSlots, Pause, SaveSlots, Backlog, CG, Music, Voice };
    RunMode mode = (mp.loaded && !mp.buttons.empty()) ? RunMode::MainPage : RunMode::Story;
    int mp_settings_cursor = 0;  // which setting field is selected
    int mp_settings_scroll = 0;  // settings-list scroll offset (keeps tall panels on-screen)
    bool mp_settings_dragging = false;  // slider drag in progress on the selected field
    bool mp_settings_scroll_dragging = false;  // scrollbar drag in progress
    bool mp_num_entry = false;    // numeric-entry mode for the selected continuous field
    std::string mp_num_buf;       // digits typed during numeric entry (drag slider + numeric input)
    int mp_slot_cursor = 0;      // which save slot is highlighted
    int pause_cursor = 0;        // pause-menu entry (0..5)
    bool audio_paused_for_pause = false;  // freeze audio while the pause menu is open
    int save_slot_cursor = 0;    // save-slot picker highlight
    // P2: slot delete / overwrite confirmation dialog state. While a dialog is
    // open, the Load/Save picker input is suspended and only the dialog handles
    // keys/clicks. `confirm_choice` defaults to 0 (No) so a stray Enter is safe.
    SlotConfirm slot_confirm = SlotConfirm::None;
    int         confirm_slot   = 0;  // 1-based slot the dialog acts on
    int         confirm_choice = 0;  // 0 = No/Cancel, 1 = Yes/Confirm
    // Phase G2: dialogue history (every seen line + menu) and its cursor.
    sunset_runtime::Backlog backlog;
    size_t backlog_cursor = 0;
    // Last-input-device priority (hover vs keyboard). While the pointer is
    // moving (or parked over a button) its hover drives the highlighted item;
    // any navigation-key press hands control back to the keyboard until the
    // pointer moves again. This fixes "mouse hover steals the keyboard
    // cursor" — the trap that broke headless key-injection during the
    // thumbnail bring-up.
    bool hover_active = true;
    int  last_mx = app.window().mouse_x();
    int  last_my = app.window().mouse_y();

    // Auto mode state.
    bool auto_mode = false;
    float auto_timer = 0.0f;
    float auto_delay = 2.5f;  // seconds after stream done before auto-advance

    // CG Gallery state.
    std::vector<CgEntry> cg_list;
    int cg_cursor = 0;
    int cg_scroll = 0;
    bool cg_fullscreen = false;  // true = show selected CG fullscreen
    TextureHandle cg_view_tex = sunset::kInvalidTexture;
    TextureHandle cg_fullscreen_tex = sunset::kInvalidTexture;
    std::string cg_fullscreen_last;

    // Music Room state.
    std::vector<MusicTrack> music_list;
    int music_cursor = 0;
    int music_scroll = 0;
    bool music_playing = false;
    bool music_paused = false;
    int music_current_index = -1;  // index of the currently playing track, -1 = none
    SoundHandle music_bgm_handle = sunset::kInvalidSound;
    float music_progress = 0.0f;

    // Right-click quick menu (shown during Story mode).
    bool quick_menu = false;

    // Voice Gallery state.
    std::vector<VoiceEntry> voice_list;
    int voice_cursor = 0;
    int voice_scroll = 0;
    SoundHandle voice_play_handle = sunset::kInvalidSound;  // currently playing voice
    int voice_playing_index = -1;  // index of the playing voice, -1 = none

    // Where Settings / LoadSlots / SaveSlots return when the user presses Esc.
    // From the main page they go back to the main page; from the pause menu
    // they go back to the pause menu (the pause stays "open" underneath).
    RunMode overlay_return_to = RunMode::MainPage;
    // --pause: force-start in the pause menu so `--shot` can verify the
    // overlay headlessly (bypasses the main page and story intro).
    if (opt.pause) {
        mode = RunMode::Pause;
        pause_cursor = 0;
        overlay_return_to = RunMode::Story;  // Esc from the forced pause resumes
    }
    // --start-mode save|load: force-open the slot picker so `--shot` can
    // verify the thumbnail grid headlessly (same idea as --pause).
    if (opt.start_mode == "save") {
        mode = RunMode::SaveSlots;
        save_slot_cursor = 0;
        overlay_return_to = RunMode::Story;
    } else if (opt.start_mode == "load") {
        mode = RunMode::LoadSlots;
        mp_slot_cursor = 0;
        overlay_return_to = RunMode::Story;
    } else if (opt.start_mode == "settings") {
        // --start-mode settings: force-open the Settings overlay so `--shot`
        // can verify the 6th (fullscreen) row + the rest of the panel
        // headlessly (same idea as --pause / --start-mode save|load).
        mode = RunMode::Settings;
        mp_settings_cursor = 0;
        overlay_return_to = RunMode::Story;
    }
    // --auto-quick-save: skip the main page so the story runs immediately and
    // the first-frame quick-save hook below fires (headless thumbnail gen).
    bool auto_quick_saved = false;
    bool crossfade_started = false;
    if (opt.auto_quick_save || opt.crossfade) {
        mode = RunMode::Story;
        overlay_return_to = RunMode::Story;
    }
    // Main-page transition state: mp_alpha 1 = fully visible, 0 = covered by
    // black. Fades in on entry; fades out before start/quit mode switches. In
    // --shot mode we force alpha = 1 so screenshots show the full page.
    float mp_alpha = opt.shot_path.empty() ? 0.0f : 1.0f;
    bool  mp_leaving = false;
    std::string mp_pending_action;
    float       mp_clock = 0.0f;   // animation clock for the main page (pulse effects)
    // Geometry-only mirror of mp.buttons, used for hit-testing.
    std::vector<MainPageButtonGeo> geo_buttons;
    for (const auto& b : mp.buttons) geo_buttons.push_back({b.align});

    // Dialogue-box panel (9-slice) from the resource archive.
    if (auto box = res.read("assets/ui/dialogue_box.png")) {
        scene.box = ren.load_texture_mem(box->data(), box->size());
    }
    if (scene.box == sunset::kInvalidTexture)
        scene.box = make_dialogue_box(ren, 320, 180, 20, scene.dialogue_box_bg, scene.dialogue_box_border);
    if (scene.panel_tex == sunset::kInvalidTexture)
        scene.panel_tex = make_round_panel(ren, 240, 160, 18);
    scene.orb = make_orb(ren, 64);

    // Phase 8: customizable menu option-button images, read from the "menu"
    // section of ui/dialogue.json. Both vpk and loose resource modes are
    // supported because we go through ResourceArchive::read().
    {
        const fs::path ui_cfg = project_root / "ui" / "dialogue.json";
        const std::string menu_cfg = fs::exists(ui_cfg)
            ? json_object_value(read_file(ui_cfg), "menu") : std::string{};
        std::string btn_n, btn_s;
        NineSlice slice{0, 0, 0, 0};
        if (!menu_cfg.empty()) {
            btn_n = json_str_value(menu_cfg, "button_normal");
            btn_s = json_str_value(menu_cfg, "button_selected");
            const std::string sl = json_object_value(menu_cfg, "nine_slice");
            if (!sl.empty()) {
                slice.left   = json_int_value(sl, "left", 0);
                slice.top    = json_int_value(sl, "top", 0);
                slice.right  = json_int_value(sl, "right", 0);
                slice.bottom = json_int_value(sl, "bottom", 0);
            }
        }
        if (!btn_n.empty()) {
            if (auto d = res.read(btn_n)) {
                scene.menu_btn_normal = ren.load_texture_mem(d->data(), d->size());
                spdlog::info("[Runtime] menu button (normal) image: {}", btn_n);
            } else {
                spdlog::warn("[Runtime] menu button (normal) image not found: {}", btn_n);
            }
        }
        if (!btn_s.empty()) {
            if (auto d = res.read(btn_s)) {
                scene.menu_btn_selected = ren.load_texture_mem(d->data(), d->size());
                spdlog::info("[Runtime] menu button (selected) image: {}", btn_s);
            } else {
                spdlog::warn("[Runtime] menu button (selected) image not found: {}", btn_s);
            }
        }
        scene.menu_btn_slice = slice;
    }

    // Phase 7: load font from project config or CLI arg.
    // CRITICAL: if no font is specified, the engine exits with a fatal error.
    {
        std::string load_font_path;
        // Phase 7.5: apply the initial window scale to the rasterization size so
        // the very first frame is already crisp at the chosen resolution.
        const float start_scale = compute_ui_scale(ren.height());
        float load_font_size = (opt.font_size > 0.0f ? opt.font_size : kBaseFontPx)
                                * start_scale * settings.font_scale;
        if (!opt.font_path.empty()) {
            fs::path fp = opt.font_path;
            if (!fp.is_absolute()) fp = project_root / opt.font_path;
            if (fs::exists(fp)) {
                // Convert the resolved wide path back to UTF-8 so DirectWrite can
                // resolve CJK directories via CP_UTF8.
                load_font_path = wide_to_utf8(fp.wstring());
                spdlog::info("[Runtime] Using font: {}", load_font_path);
            } else {
                spdlog::critical("[Runtime] Font '{}' not found (specified in sg_project.json or --font)",
                                 opt.font_path);
                return 1;
            }
        }
        if (load_font_path.empty()) {
            spdlog::critical("[Runtime] No font specified! Add \"font\": \"path/to/font.ttf\" to sg_project.json or pass --font <path.ttf>");
            return 1;
        }
        // Store the font path (kept for potential script reload).
        scene.font_path = load_font_path;
        // Load the font via DirectWrite FontRenderer (glyph-atlas approach).
        scene.font = app.fonts().load_font(load_font_path.c_str(), load_font_size);
        if (scene.font == sunset::kInvalidFont) {
            spdlog::critical("[Runtime] Failed to load font: {} @ {}px",
                             load_font_path, load_font_size);
            return 1;
        }
        spdlog::info("[Runtime] Font loaded: {} @ {}px (handle {})",
                     load_font_path, load_font_size, scene.font);
        // Phase 7.5: seed the dynamic-scale state so the main loop doesn't
        // immediately re-rasterize on frame 0.
        scene.ui_scale     = start_scale;
        scene.font_size_px = load_font_size;
    }
    scene.title = wide_to_utf8(cfg.title);

    // Phase 4: background music from the archive (looping).
    if (!opt.no_audio) {
        if (auto bgm = res.read("assets/audio/bgm/theme.wav")) {
            scene.bgm_handle = app.audio().load_mem(bgm->data(), bgm->size(), SoundType::BGM);
            if (scene.bgm_handle != sunset::kInvalidSound) {
                // P2: record the commanded volume so the per-frame modulation
                // (duck / transition sync / fade-out) has a correct baseline.
                scene.bgm_base_vol = 0.6f;
                app.audio().set_volume(scene.bgm_handle, scene.bgm_base_vol);
                app.audio().play(scene.bgm_handle, true);
                spdlog::info("[Demo] BGM playing (handle {})", scene.bgm_handle);
            }
        }
    } else {
        spdlog::info("[Debug] audio disabled (--no-audio); skipping BGM");
    }

    ScriptHost& script = app.script();

    // Phase 10: apply persisted settings.
    script.set_master_volume(settings.master_volume);

    // Phase G2: restore the player's read flags (skip-mode "skip read only").
    script.set_read_steps(sunset::load_read_flags(project_root));

    // Push the real backbuffer size so `sg.get_window_size()` returns the
    // truth instead of the 1280x720 fallback. Re-pushed every frame below
    // to keep up with resizes.
    script.set_window_size(app.window().width(), app.window().height());

    // Dialogue streaming speed (code points / second). Priority:
    // --text-speed > settings.text_speed > sg_project.json > engine default.
    // Screenshots (--shot) render the full line immediately.
    // Effective dialogue streaming speed (code points / second). Wrapped in
    // compute_cps() so the Settings overlay can re-derive it live when the user
    // changes text speed. Priority: --text-speed > settings > sg_project.json > default.
    auto compute_cps = [&]() -> float {
        if (opt.text_speed > 0)         return static_cast<float>(opt.text_speed);
        if (settings.text_speed > 0.0f) return settings.text_speed;
        const long mf = json_int_value(manifest, "text_speed", 0);
        if (mf > 0)                      return static_cast<float>(mf);
        return kStreamDefaultCps;
    };
    float stream_cps = compute_cps();
    scene.stream_instant = !opt.shot_path.empty();  // screenshots show full text

    // Key helpers — everything below goes through the author-configurable
    // KeyBindings table (sg_project.json "keys") instead of hardcoded VK_*.
    // `kb(vk)` returns true while `vk` is held (0 = unbound = never);
    // `kb_any({..})` ORs several slots (used for multi-key advance).
    const auto kb = [&](int vk) {
        return vk != 0 && app.window().key_pressed(vk);
    };
    const auto kb_advance = [&]() {
        return kb(key_bindings.advance[0]) || kb(key_bindings.advance[1]) ||
               kb(key_bindings.advance[2]);
    };

    // ---- Main loop --------------------------------------------------------
    int frames = 0;
    int last_trace_step = -1;        // --trace: last step already logged
    bool hud_visible    = opt.debug; // --debug shows HUD; toggle live with F3
    bool f3_was_down    = false;     // edge-detect F3 so holding it doesn't flip every frame
    bool fullscreen_key_was_down = false;  // edge-detect F11 toggle (author-config key)
    float  ema_fps      = 60.0f;     // smoothed FPS for the debug HUD
    auto prev_frame_t   = std::chrono::steady_clock::now();
    auto last_frame_end = prev_frame_t; // frame limiter: when the last frame finished
    while (!app.window().should_close()) {
        app.window().poll_events();
        // If WM_CLOSE was processed during poll_events, exit immediately.
        // Do NOT continue to render — the swap chain may be invalid.
        if (app.window().should_close()) break;
        // Keep the script-visible window size in sync with the real backbuffer
        // (cheap: two int assignments; covers resizes / DPI changes).
        script.set_window_size(app.window().width(), app.window().height());

        if (frames < 5) spdlog::info("[Frame] begin frame={}", frames);
        // Phase 6: handle audio commands from the script.
        handle_audio_commands(app.audio(), res, scene, script, !opt.no_audio);
        // Phase 7: handle enhanced API commands (font, window title, etc.).
        handle_script_commands(script, ren, app.fonts(), scene, project_root);

        // Input: main-page navigation OR dialogue / menu advance.
        int mx = 0, my = 0;
        const bool clicked = app.window().pop_click(mx, my);
        int rmx = 0, rmy = 0;
        const bool right_clicked = app.window().pop_right_click(rmx, rmy);
        // In story mode, right-click toggles the quick menu.
        if (right_clicked && mode == RunMode::Story) {
            quick_menu = !quick_menu;
        }

        // Last-input-device priority: mouse motion (or a parked hover) drives
        // the highlighted item; any navigation-key press yields to the
        // keyboard until the pointer moves again. Read BEFORE the mode
        // branches so the same frame's hover test sees the updated state.
        const int mx_now = app.window().mouse_x();
        const int my_now = app.window().mouse_y();
        if (mx_now != last_mx || my_now != last_my) hover_active = true;
        last_mx = mx_now; last_my = my_now;
        if (kb(key_bindings.up)        || kb(key_bindings.down)  ||
            kb(key_bindings.left)      || kb(key_bindings.right) ||
            kb_advance()               || kb(key_bindings.cancel) ||
            kb(key_bindings.page_prev) || kb(key_bindings.page_next) ||
            kb(key_bindings.history)) {
            hover_active = false;
        }

        // Debug HUD toggle (F3). Edge-detect against the previous frame so
        // holding the key doesn't flip the panel every frame.
        {
            const bool f3 = kb(VK_F3);
            if (f3 && !f3_was_down) hud_visible = !hud_visible;
            f3_was_down = f3;
        }

        // Player fullscreen toggle (default F11, configurable via keys.fullscreen
        // in sg_project.json; set to "" to disable). Edge-detected so a held key
        // flips exactly once. Works in every mode (title / story / overlays).
        {
            const bool fs_key = kb(key_bindings.fullscreen);
            if (fs_key && !fullscreen_key_was_down) {
                app.window().toggle_fullscreen();
                // Remember the player's choice across runs (author config still
                // wins at next launch via the precedence above).
                settings.fullscreen = app.window().is_fullscreen();
                save_settings(project_root, settings);
            }
            fullscreen_key_was_down = fs_key;
        }

        // Whether the player currently has a real play position worth saving.
        // Saving is blocked before the story actually starts (title screen /
        // a not-yet-run script) so we never write a broken empty slot that
        // then fails to load. Drives the 存档 side-tab / pause-button grey-out.
        const bool save_enabled = script.step_index() > 0 &&
                                  (!scene.last_bg.empty() || !script.line().empty());

        if (mode == RunMode::MainPage) {
            // Main-page buttons: ↑↓ move the cursor, click / advance keys
            // activate the highlighted (or clicked) button.
            if (!mp.buttons.empty()) {
                if (kb(key_bindings.up) && mp.cursor > 0) mp.cursor--;
                if (kb(key_bindings.down)) {
                    const int n = static_cast<int>(mp.buttons.size());
                    if (mp.cursor < n - 1) mp.cursor++;
                }
                // Hover: when the pointer is over the menu, let it drive the
                // highlighted button. Keyboard ↑/↓ still works everywhere.
                const int hover = main_page_button_at(geo_buttons,
                                                     app.window().mouse_x(),
                                                     app.window().mouse_y(),
                                                     app.window().width(),
                                                     app.window().height(),
                                                     scene.ui_scale,
                                                     mp_min_y(mp, app.window().width(),
                                                              app.window().height(),
                                                              scene.ui_scale));
                if (hover >= 0 && hover_active) mp.cursor = hover;
                bool confirmed =
                    clicked ||
                    kb_advance();
                if (confirmed) {
                    int choice = mp.cursor;
                    if (clicked) {
                        const int hit = main_page_button_at(geo_buttons, mx, my,
                                                            app.window().width(),
                                                            app.window().height(),
                                                            scene.ui_scale,
                                                            mp_min_y(mp, app.window().width(),
                                                                     app.window().height(),
                                                                     scene.ui_scale));
                        if (hit >= 0) { choice = hit; mp.cursor = hit; }
                        else confirmed = false;  // click outside any button
                    }
                    if (confirmed) {
                        // Resolve the action. A Python on_click handler may
                        // override it by returning a built-in action string
                        // ("start"/"settings"/...). Returning "" or None means it
                        // already ran custom logic and we should stay on the page.
                        std::string act = mp.buttons[choice].action;
                        const bool has_py =
                            (mp.buttons[choice].py_callback != nullptr);
                        if (has_py) {
                            PyObject* ret = PyObject_CallObject(
                                mp.buttons[choice].py_callback, nullptr);
                            if (ret) {
                                if (PyUnicode_Check(ret)) {
                                    const char* s = PyUnicode_AsUTF8(ret);
                                    if (s && *s) act = s;
                                }
                                Py_DECREF(ret);
                            }
                            if (PyErr_Occurred()) { PyErr_Print(); PyErr_Clear(); }
                        }
                        // "start" / "quit" leave the title screen entirely, so
                        // begin a fade-out; the actual switch/close happens once
                        // mp_alpha reaches 0 (see the transition block below).
                        // settings/load/continue stay on the title screen (their
                        // overlays draw on top), so they switch immediately.
                        // A Python handler that returned ""/None keeps us here.
                        if (has_py && act.empty()) {
                            confirmed = false;  // custom handler done; stay
                        } else if (act == "quit" || act == "start" ||
                            (act != "settings" && act != "load" && act != "continue" &&
                             act != "cg" && act != "music")) {
                            mp_pending_action = act;
                            mp_leaving = true;
                        } else if (act == "settings") {
                            mp_settings_cursor = 0;
                            overlay_return_to = RunMode::MainPage;
                            mode = RunMode::Settings;
                        } else if (act == "load") {
                            mp_slot_cursor = 0;
                            overlay_return_to = RunMode::MainPage;
                            mode = RunMode::LoadSlots;
                        } else if (act == "continue") {
                            const int slot = newest_slot(project_root);
                            if (slot > 0 && load_slot(project_root, slot, script)) {
                                mode = RunMode::Story;
                            } else {
                                spdlog::info("[MainPage] no save slot to continue from");
                            }
                        } else if (act == "cg") {
                            mode = RunMode::CG;
                        } else if (act == "music") {
                            mode = RunMode::Music;
                        } else if (act == "voice") {
                            mode = RunMode::Voice;
                        }
                    }
                }
            }
        } else if (mode == RunMode::Settings) {
            // Settings overlay — every field is editable. Continuous fields
            // (volume / text speed / font scale) use a draggable slider plus a
            // directly-typed numeric entry; skip mode snaps the slider 0/1; the
            // language row cycles. Leaving the overlay auto-saves. Geometry is
            // shared with draw_settings_overlay() via settings_row_layout() so
            // DRAW == HIT.
            const int kW = ren.width(), kH = ren.height();
            const float kF = scene.ui_scale;

            // Per-field range + side-effecting setter (slider drag & numeric
            // entry both route through set_setting so they behave identically).
            const auto minmax = [&](int c) -> std::pair<float, float> {
                if (c == 0) return {0.0f, 1.0f};
                if (c == 1) return {0.0f, 120.0f};
                if (c == 2) return {0.5f, 3.0f};
                return {0.0f, 1.0f};  // skip mode 0/1
            };
            const auto set_setting = [&](int c, float v) {
                const auto [lo, hi] = minmax(c);
                v = (std::max)(lo, (std::min)(hi, v));
                if (c == 0) {                          // master volume
                    settings.master_volume = v;
                    script.set_master_volume(v);
                } else if (c == 1) {                   // text speed (cps), 0 = default
                    settings.text_speed = v;
                    stream_cps = compute_cps();         // live feedback in dialogue
                } else if (c == 2) {                   // font scale 0.5..3.0x
                    settings.font_scale = v;
                    // Live-reload the scene font so the new scale is visible at once.
                    reload_scene_font(app.fonts(), scene, opt, scene.ui_scale * settings.font_scale);
                } else if (c == 3) {                   // skip mode — snap to 0/1
                    settings.skip_mode = (v >= 0.5f) ? 1 : 0;
                }
            };
            const auto adjust_setting = [&](int dir) {
                const int c = mp_settings_cursor;
                if (c == 4) {                          // UI language — cycle
                    const auto langs = ui_strings.available_langs();
                    const int nlangs = static_cast<int>(langs.size());
                    if (nlangs > 1) {
                        int idx = 0;
                        for (int li = 0; li < nlangs; ++li)
                            if (langs[li] == settings.lang) { idx = li; break; }
                        idx = (idx + dir + nlangs) % nlangs;
                        settings.lang = langs[idx];
                        ui_strings.set_lang(settings.lang);  // live update
                    }
                    return;
                }
                if (c == 5) {                          // Fullscreen — ←/→ toggles
                    app.window().toggle_fullscreen();
                    settings.fullscreen = app.window().is_fullscreen();
                    save_settings(project_root, settings);
                    return;
                }
                if (c == 6) {                          // Art effect: vignette
                    settings.fx_vignette = !settings.fx_vignette;
                    apply_visual_filters();
                    save_settings(project_root, settings);
                    return;
                }
                if (c == 7) {                          // Art effect: sepia
                    settings.fx_sepia = !settings.fx_sepia;
                    apply_visual_filters();
                    save_settings(project_root, settings);
                    return;
                }
                if (c == 8) {                          // Art effect: scanlines
                    settings.fx_scanlines = !settings.fx_scanlines;
                    apply_visual_filters();
                    save_settings(project_root, settings);
                    return;
                }
                if (c == 9) {                          // Art effect: hue-rotate
                    settings.fx_hue = !settings.fx_hue;
                    apply_visual_filters();
                    save_settings(project_root, settings);
                    return;
                }
                if (c == 10) {                         // Art effect: grayscale
                    settings.fx_grayscale = !settings.fx_grayscale;
                    apply_visual_filters();
                    save_settings(project_root, settings);
                    return;
                }
                if (c == 11) {                         // Art effect: invert
                    settings.fx_invert = !settings.fx_invert;
                    apply_visual_filters();
                    save_settings(project_root, settings);
                    return;
                }
                if (c == 3) { set_setting(3, settings.skip_mode ? 0.0f : 1.0f); return; }
                const float step = (c == 0) ? 0.05f : (c == 1) ? 5.0f : 0.1f;
                const float cur  = (c == 0) ? settings.master_volume
                                  : (c == 1) ? settings.text_speed
                                             : settings.font_scale;
                set_setting(c, cur + static_cast<float>(dir) * step);
            };

            // Mouse: side-tab jumps; click a row to select; click the slider
            // track to jump the value and begin a drag.
            if (clicked) {
                const int tab = sunset_runtime::side_tab_at(
                    static_cast<float>(mx), static_cast<float>(my),
                    app.window().height(), scene.ui_scale);
                if (tab == 0 && save_enabled && mode != RunMode::SaveSlots) {
                    mp_settings_dragging = false; mp_settings_scroll_dragging = false; mp_num_entry = false; mp_num_buf.clear();
                    save_slot_cursor = 0; mode = RunMode::SaveSlots;
                } else if (tab == 1 && mode != RunMode::LoadSlots) {
                    mp_settings_dragging = false; mp_settings_scroll_dragging = false; mp_num_entry = false; mp_num_buf.clear();
                    mp_slot_cursor = 0; mode = RunMode::LoadSlots;
                } else {
                    const int row = settings_row_at(mx, my, kW, kH, kF, fullscreen_enabled, mp_settings_scroll);
                    if (row >= 0) {
                        mp_settings_scroll_dragging = false;
                        mp_settings_cursor = row;
                        mp_num_entry = false; mp_num_buf.clear();
                        if (row == 4) {               // language: ‹ / › halves cycle
                            const SettingsRowLayout L = settings_row_layout(row, kW, kH, kF, mp_settings_scroll);
                            adjust_setting(mx < (L.track_x0 + L.track_x1) * 0.5f ? -1 : +1);
                        } else if (row == 5) {        // fullscreen: click toggles
                            app.window().toggle_fullscreen();
                            settings.fullscreen = app.window().is_fullscreen();
                            save_settings(project_root, settings);
                        } else if (row == 6) {        // art effect: vignette
                            settings.fx_vignette = !settings.fx_vignette;
                            apply_visual_filters();
                            save_settings(project_root, settings);
                        } else if (row == 7) {        // art effect: sepia
                            settings.fx_sepia = !settings.fx_sepia;
                            apply_visual_filters();
                            save_settings(project_root, settings);
                        } else if (row == 8) {        // art effect: scanlines
                            settings.fx_scanlines = !settings.fx_scanlines;
                            apply_visual_filters();
                            save_settings(project_root, settings);
                        } else if (row == 9) {        // art effect: hue-rotate
                            settings.fx_hue = !settings.fx_hue;
                            apply_visual_filters();
                            save_settings(project_root, settings);
                        } else if (row == 10) {       // art effect: grayscale
                            settings.fx_grayscale = !settings.fx_grayscale;
                            apply_visual_filters();
                            save_settings(project_root, settings);
                        } else if (row == 11) {       // art effect: invert
                            settings.fx_invert = !settings.fx_invert;
                            apply_visual_filters();
                            save_settings(project_root, settings);
                        } else {                      // slider: jump + start drag
                            const float frac = settings_slider_frac_at(mx, my, kW, kH, kF, row, mp_settings_scroll);
                            if (frac >= 0.0f) {
                                mp_settings_dragging = true;
                                const auto [lo, hi] = minmax(row);
                                set_setting(row, lo + frac * (hi - lo));
                            }
                        }
                    }
                }
            }

            // Scrollbar: click on the track to jump to a position.
            // We check the scrollbar area after the normal row click so that
            // a click on a row that also overlaps the scrollbar area is treated
            // as a row click (the scrollbar is narrower).
            if (clicked && !mp_settings_scroll_dragging) {
                const float sb_x = static_cast<float>(kW) - 18.0f * kF;
                const float sb_y = static_cast<float>(kH) * 0.30f;
                const float sb_h = static_cast<float>(kH) * 0.70f - 24.0f * kF;
                const float sb_w = 6.0f * kF;
                const int s_rows = fullscreen_enabled ? 12 : 11;
                const float s_avail = static_cast<float>(kH) * 0.70f - 24.0f * kF;
                const int s_maxvis = (std::max)(1, (int)((s_avail / (56.0f * kF)) + 1.0f));
                const int s_maxscroll = (std::max)(0, s_rows - s_maxvis);
                if (mx >= sb_x - 4.0f * kF && mx <= sb_x + sb_w + 4.0f * kF &&
                    my >= sb_y && my <= sb_y + sb_h && s_maxscroll > 0) {
                    const float frac = (static_cast<float>(my) - sb_y) / sb_h;
                    mp_settings_scroll = static_cast<int>(frac * s_maxscroll + 0.5f);
                    mp_settings_scroll = (std::max)(0, (std::min)(mp_settings_scroll, s_maxscroll));
                    mp_settings_scroll_dragging = true;
                }
            }
            // Scrollbar drag continuation.
            if (mp_settings_scroll_dragging) {
                if (app.window().is_mouse_down()) {
                    const float sb_y = static_cast<float>(kH) * 0.30f;
                    const float sb_h = static_cast<float>(kH) * 0.70f - 24.0f * kF;
                    const int s_rows = fullscreen_enabled ? 12 : 11;
                    const float s_avail = static_cast<float>(kH) * 0.70f - 24.0f * kF;
                    const int s_maxvis = (std::max)(1, (int)((s_avail / (56.0f * kF)) + 1.0f));
                    const int s_maxscroll = (std::max)(0, s_rows - s_maxvis);
                    if (s_maxscroll > 0) {
                        const float frac = (static_cast<float>(app.window().mouse_y()) - sb_y) / sb_h;
                        mp_settings_scroll = static_cast<int>(frac * s_maxscroll + 0.5f);
                        mp_settings_scroll = (std::max)(0, (std::min)(mp_settings_scroll, s_maxscroll));
                    }
                } else {
                    mp_settings_scroll_dragging = false;
                }
            }

            // Drag continuation: while the button is held, map the pointer x to
            // a value on the track (y is ignored so the drag stays smooth).
            if (mp_settings_dragging && mp_settings_cursor <= 3) {
                if (app.window().is_mouse_down()) {
                    const SettingsRowLayout L = settings_row_layout(mp_settings_cursor, kW, kH, kF, mp_settings_scroll);
                    float fx = (static_cast<float>(app.window().mouse_x()) - L.track_x0) / (L.track_x1 - L.track_x0);
                    fx = (std::max)(0.0f, (std::min)(1.0f, fx));
                    const auto [lo, hi] = minmax(mp_settings_cursor);
                    set_setting(mp_settings_cursor, lo + fx * (hi - lo));
                } else {
                    mp_settings_dragging = false;
                }
            }

            // Keyboard: ↑↓ select (cancels any numeric entry), ←→ nudge.
            {
                // Mouse wheel: nudge the cursor by the accumulated notch count
                // before the clamp+scroll-adjust below, so the list follows
                // the wheel in the same frame (no one-frame lag). Cancels any
                // in-progress numeric entry, matching the ↑↓ handler below.
                const int wn = app.window().consume_wheel();
                if (wn != 0) {
                    mp_settings_cursor += wn;
                    mp_num_entry = false; mp_num_buf.clear();
                }
                const int s_rows = fullscreen_enabled ? 12 : 11;
                const float s_avail = static_cast<float>(kH) * 0.70f - 24.0f * kF;
                const int s_maxvis = (std::max)(1, (int)((s_avail / (56.0f * kF)) + 1.0f));
                const int s_maxscroll = (std::max)(0, s_rows - s_maxvis);
                // Keep the selected row on-screen as the list scrolls.
                if (mp_settings_cursor < 0) mp_settings_cursor = 0;
                if (mp_settings_cursor >= s_rows) mp_settings_cursor = s_rows - 1;
                if (mp_settings_cursor < mp_settings_scroll) mp_settings_scroll = mp_settings_cursor;
                if (mp_settings_cursor >= mp_settings_scroll + s_maxvis)
                    mp_settings_scroll = mp_settings_cursor - s_maxvis + 1;
                mp_settings_scroll = (std::max)(0, (std::min)(mp_settings_scroll, s_maxscroll));
            }
            // Numeric entry for the continuous fields (drag slider + numeric input).
            // Type digits to replace the value, '.' for decimals, Enter commits,
            // Backspace deletes, Esc cancels. Left/right are ignored while typing.
            // Capture entry state first so Enter/Esc closing the entry this frame
            // does NOT also dismiss the whole overlay.
            const bool was_entry = mp_num_entry;
            if (mp_settings_cursor <= 2) {
                const auto typed_digit = [&]() -> int {
                    for (int d = 0; d < 10; ++d)
                        if (kb(0x30 + d) || kb(0x60 + d)) return d;  // 0-9 / numpad
                    return -1;
                };
                if (mp_num_entry) {
                    const int dig = typed_digit();
                    if (dig >= 0) { if ((int)mp_num_buf.size() < 6) mp_num_buf += static_cast<char>('0' + dig); }
                    else if (kb(VK_OEM_PERIOD) || kb(VK_DECIMAL)) { if (mp_num_buf.find('.') == std::string::npos) mp_num_buf += '.'; }
                    else if (kb(VK_BACK)) { if (!mp_num_buf.empty()) mp_num_buf.pop_back(); }
                    else if (kb(VK_RETURN)) {
                        if (!mp_num_buf.empty()) set_setting(mp_settings_cursor, std::strtof(mp_num_buf.c_str(), nullptr));
                        mp_num_entry = false; mp_num_buf.clear();
                    } else if (kb(VK_ESCAPE)) { mp_num_entry = false; mp_num_buf.clear(); }
                } else {
                    const int dig = typed_digit();
                    if (dig >= 0) { mp_num_entry = true; mp_num_buf = static_cast<char>('0' + dig); }
                }
            } else if (mp_num_entry) { mp_num_entry = false; mp_num_buf.clear(); }

            if (!mp_num_entry) {
                if (kb(key_bindings.left))  adjust_setting(-1);
                if (kb(key_bindings.right)) adjust_setting(+1);
            }

            // Exit (auto-save). Suppressed on the frame a numeric entry closes
            // via Enter/Esc so those keys don't also dismiss the overlay.
            const bool entry_closed = was_entry && !mp_num_entry;
            if ((kb(key_bindings.cancel) || kb_advance()) && !entry_closed) {
                save_settings(project_root, settings);
                mp_settings_dragging = false; mp_num_entry = false; mp_num_buf.clear();
                mode = overlay_return_to;
            }
        } else if (mode == RunMode::LoadSlots) {
            // Mouse wheel: drain always (so confirm-dialog time doesn't
            // accumulate wheel events), but only flip pages when not in a
            // confirm sub-dialog. Page-flip keeps the local offset so the
            // cursor lands on the same relative slot on the next page.
            {
                const int wn = app.window().consume_wheel();
                if (wn != 0 && slot_confirm == SlotConfirm::None) {
                    const int per   = sunset_runtime::kSlotsPerPage;
                    const int pages = (sunset_runtime::kSlotTotal + per - 1) / per;
                    int page = mp_slot_cursor / per;
                    page = (std::max)(0, (std::min)(pages - 1, page + wn));
                    mp_slot_cursor = page * per + (mp_slot_cursor % per);
                }
            }
            // P2: a delete confirmation dialog suspends normal navigation.
            if (slot_confirm != SlotConfirm::None) {
                if (kb(key_bindings.left) || kb(key_bindings.up))   confirm_choice = 0;
                if (kb(key_bindings.right) || kb(key_bindings.down)) confirm_choice = 1;
                if (kb(key_bindings.cancel)) {
                    slot_confirm = SlotConfirm::None;
                } else if (kb_advance()) {
                    if (confirm_choice == 1 && delete_slot(project_root, confirm_slot)) {
                        scene.thumb_tex.erase(confirm_slot);
                        scene.toast_text = ui_strings.get("toast.deleted");
                        scene.toast_timer = 2.0f;
                    }
                    slot_confirm = SlotConfirm::None;
                } else if (clicked) {
                    const int b = confirm_button_at(mx, my, app.window().width(),
                                                    app.window().height(), scene.ui_scale);
                    if (b == 1 && delete_slot(project_root, confirm_slot)) {
                        scene.thumb_tex.erase(confirm_slot);
                        scene.toast_text = ui_strings.get("toast.deleted");
                        scene.toast_timer = 2.0f;
                    }
                    if (b == 0 || b == 1) slot_confirm = SlotConfirm::None;
                }
            } else {
            // Paginated slot grid: arrows move the highlight WITHIN the page;
            // PageUp/PageDown (or the prev/next buttons) flip pages. Enter/
            // Space/click loads an existing slot; Esc backs out.
            const int per   = sunset_runtime::kSlotsPerPage;
            const int pages = (sunset_runtime::kSlotTotal + per - 1) / per;
            if (kb(key_bindings.page_prev) && (mp_slot_cursor / per) > 0)
                mp_slot_cursor = (mp_slot_cursor / per - 1) * per + (mp_slot_cursor % per);
            if (kb(key_bindings.page_next) && (mp_slot_cursor / per) < pages - 1)
                mp_slot_cursor = (mp_slot_cursor / per + 1) * per + (mp_slot_cursor % per);
            mp_slot_cursor = slot_grid_nav(mp_slot_cursor,
                kb(key_bindings.up), kb(key_bindings.down),
                kb(key_bindings.left), kb(key_bindings.right),
                sunset_runtime::kSlotTotal);
            const int page = mp_slot_cursor / per;
            // Hover: pointer drives the highlighted card on the current page.
            const int local_hover = load_slot_grid_at(app.window().mouse_x(),
                                                      app.window().mouse_y(),
                                                      app.window().width(),
                                                      app.window().height(),
                                                      scene.ui_scale, page,
                                                      sunset_runtime::side_tab_width(scene.ui_scale));
            if (local_hover >= 0 && hover_active) {
                const int g = page * per + local_hover;
                if (g < sunset_runtime::kSlotTotal) mp_slot_cursor = g;
            }
            bool side_tab_clicked = false;
            bool slot_clicked     = false;  // set only when a card was clicked
            if (clicked) {
                const int tab = sunset_runtime::side_tab_at(
                    static_cast<float>(mx), static_cast<float>(my),
                    app.window().height(), scene.ui_scale);
                if (tab >= 0) {
                    // A click on the left tab bar is fully consumed by the
                    // switch itself — it must NOT also load/save the highlighted
                    // slot on the same frame (that would jump back to the story).
                    side_tab_clicked = true;
                    if (tab == 0 && save_enabled && mode != RunMode::SaveSlots) {
                        save_slot_cursor = 0; mode = RunMode::SaveSlots;
                    } else if (tab == 1 && mode != RunMode::LoadSlots) {
                        mp_slot_cursor = 0; mode = RunMode::LoadSlots;
                    } else if (tab == 2 && mode != RunMode::Settings) {
                        mp_settings_cursor = 0; mode = RunMode::Settings;
                    }
                } else {
                    const int nav = slot_page_nav_at(mx, my, app.window().width(),
                                                     app.window().height(), scene.ui_scale,
                                                     page, sunset_runtime::kSlotTotal,
                                                     sunset_runtime::side_tab_width(scene.ui_scale));
                    if (nav == 0 && page > 0)
                        mp_slot_cursor = (page - 1) * per + (mp_slot_cursor % per);
                    else if (nav == 1 && page < pages - 1)
                        mp_slot_cursor = (page + 1) * per + (mp_slot_cursor % per);
                    else {
                        const int hit = load_slot_grid_at(mx, my, app.window().width(),
                                                          app.window().height(), scene.ui_scale,
                                                          page, sunset_runtime::side_tab_width(scene.ui_scale));
                        if (hit >= 0) {
                            const int g = page * per + hit;
                            if (g < sunset_runtime::kSlotTotal) {
                                mp_slot_cursor = g;
                                slot_clicked = true;  // a real card click
                            }
                        }
                    }
                }
            }
            // A mouse click only loads the slot whose card was actually clicked;
            // page-nav / side-tab / empty-area clicks are consumed above and must
            // NOT also load a save (that previously made every page flip load a
            // phantom slot). Keyboard confirm still loads the highlighted slot.
            const bool sel = slot_clicked || kb_advance();
            if (sel && !side_tab_clicked) {
                const int slot = mp_slot_cursor + 1;
                if (slot_exists(project_root, slot) && load_slot(project_root, slot, script)) {
                    mode = RunMode::Story;
                }
            }
            // P2: Delete key opens a confirmation dialog for an occupied slot.
            if (kb(key_bindings.del_slot)) {
                const int slot = mp_slot_cursor + 1;
                if (slot_exists(project_root, slot)) {
                    slot_confirm   = SlotConfirm::Delete;
                    confirm_slot   = slot;
                    confirm_choice = 0;  // safe default: No
                }
            }
            if (kb(key_bindings.cancel)) {
                mode = overlay_return_to;
            }
            }  // end LoadSlots (no confirm dialog)
        } else if (mode == RunMode::Pause) {
            // Pause menu (opened with Esc from the story). The story script is
            // NOT ticked while paused, so everything below the overlay is a
            // frozen frame of the current scene. Input is ignored while the
            // fade-out to the title screen / quit is playing.
            if (!mp_leaving) {
            // Mouse wheel: move the pause-menu cursor (6 entries: 0..5).
            // Consumed here only while input is accepted; during the leaving
            // fade the existing !mp_leaving guard already blocks ↑↓, so the
            // wheel waits for the next non-leaving frame.
            {
                const int wn = app.window().consume_wheel();
                if (wn != 0) {
                    pause_cursor = (std::max)(0, (std::min)(5, pause_cursor + wn));
                }
            }
            if (kb(key_bindings.up)   && pause_cursor > 0) pause_cursor--;
            if (kb(key_bindings.down) && pause_cursor < 5) pause_cursor++;
            const int hover = pause_button_at(6,
                                              app.window().mouse_x(),
                                              app.window().mouse_y(),
                                              app.window().width(),
                                              app.window().height(),
                                              scene.ui_scale);
            if (hover >= 0 && hover_active) pause_cursor = hover;
            bool confirmed =
                clicked ||
                kb_advance();
            if (confirmed) {
                int choice = pause_cursor;
                if (clicked) {
                    const int hit = pause_button_at(6, mx, my,
                                                    app.window().width(),
                                                    app.window().height(),
                                                    scene.ui_scale);
                    if (hit >= 0) { choice = hit; pause_cursor = hit; }
                    else confirmed = false;  // click outside any button
                }
                if (confirmed) {
                    switch (choice) {
                        case 0:  // 继续游戏
                            mode = RunMode::Story;
                            if (audio_paused_for_pause) { app.audio().resume_all(); audio_paused_for_pause = false; }
                            break;
                        case 1:  // 保存游戏
                            if (save_enabled) {
                                save_slot_cursor = 0;
                                overlay_return_to = RunMode::Pause;
                                mode = RunMode::SaveSlots;
                            } else {
                                scene.toast_text = ui_strings.get("toast.cannot_save");
                                scene.toast_timer = 2.0f;
                            }
                            break;
                        case 2:  // 读取存档
                            mp_slot_cursor = 0;
                            overlay_return_to = RunMode::Pause;
                            mode = RunMode::LoadSlots;
                            break;
                        case 3:  // 设置
                            mp_settings_cursor = 0;
                            overlay_return_to = RunMode::Pause;
                            mode = RunMode::Settings;
                            break;
                        case 4:  // 返回主菜单（淡出后回标题页）
                            mp.cursor = 0;
                            mp_pending_action = "mainmenu";
                            mp_leaving = true;
                            audio_paused_for_pause = false;  // story audio abandoned; leave frozen
                            break;
                        default: // 退出游戏
                            mp_pending_action = "quit";
                            mp_leaving = true;
                            audio_paused_for_pause = false;  // story audio abandoned; leave frozen
                            break;
                    }
                }
            }
            // Esc/cancel resumes directly (no-op while the fade-out is playing).
            if (!mp_leaving && kb(key_bindings.cancel)) {
                mode = RunMode::Story;
                if (audio_paused_for_pause) { app.audio().resume_all(); audio_paused_for_pause = false; }
            }
            }
        } else if (mode == RunMode::SaveSlots) {
            // Mouse wheel: drain always, page-flip only outside confirm.
            // Same logic as the LoadSlots handler — see the comment there.
            {
                const int wn = app.window().consume_wheel();
                if (wn != 0 && slot_confirm == SlotConfirm::None) {
                    const int per   = sunset_runtime::kSlotsPerPage;
                    const int pages = (sunset_runtime::kSlotTotal + per - 1) / per;
                    int page = save_slot_cursor / per;
                    page = (std::max)(0, (std::min)(pages - 1, page + wn));
                    save_slot_cursor = page * per + (save_slot_cursor % per);
                }
            }
            // Saving is blocked before the story actually starts (title screen
            // / a not-yet-run script) so we never write a broken empty slot
            // (bg:"", step:0) that then fails to load. `save_enabled` is the
            // frame-level progress flag shared with the side-tab grey-out.
            // P2: an overwrite (or delete) confirmation dialog suspends normal
            // navigation until the player explicitly confirms the action.
            if (slot_confirm != SlotConfirm::None) {
                if (kb(key_bindings.left) || kb(key_bindings.up))   confirm_choice = 0;
                if (kb(key_bindings.right) || kb(key_bindings.down)) confirm_choice = 1;
                if (kb(key_bindings.cancel)) {
                    slot_confirm = SlotConfirm::None;
                } else if (kb_advance()) {
                    if (confirm_choice == 1) {
                        const int slot = confirm_slot;
                        if (save_enabled &&
                            save_slot(project_root, slot, script, scene.last_bg, scene.last_ch)) {
                            scene.save_pending_slot = slot;  // capture a clean thumbnail
                            spdlog::info("[Runtime] saved slot {} from pause menu", slot);
                        } else if (!save_enabled) {
                            scene.toast_text = ui_strings.get("toast.cannot_save");
                            scene.toast_timer = 2.0f;
                        }
                    }
                    slot_confirm = SlotConfirm::None;
                } else if (clicked) {
                    const int b = confirm_button_at(mx, my, app.window().width(),
                                                    app.window().height(), scene.ui_scale);
                    if (b == 1) {
                        const int slot = confirm_slot;
                        if (save_enabled &&
                            save_slot(project_root, slot, script, scene.last_bg, scene.last_ch)) {
                            scene.save_pending_slot = slot;  // capture a clean thumbnail
                            spdlog::info("[Runtime] saved slot {} from pause menu", slot);
                        } else if (!save_enabled) {
                            scene.toast_text = ui_strings.get("toast.cannot_save");
                            scene.toast_timer = 2.0f;
                        }
                    }
                    if (b == 0 || b == 1) slot_confirm = SlotConfirm::None;
                }
            } else {
            // Paginated slot grid: arrows move the highlight WITHIN the page;
            // PageUp/PageDown (or the prev/next buttons) flip pages. All slots
            // are selectable (saving to an empty slot is valid). Enter/Space/
            // click writes the current play position into the highlighted slot.
            const int per   = sunset_runtime::kSlotsPerPage;
            const int pages = (sunset_runtime::kSlotTotal + per - 1) / per;
            if (kb(key_bindings.page_prev) && (save_slot_cursor / per) > 0)
                save_slot_cursor = (save_slot_cursor / per - 1) * per + (save_slot_cursor % per);
            if (kb(key_bindings.page_next) && (save_slot_cursor / per) < pages - 1)
                save_slot_cursor = (save_slot_cursor / per + 1) * per + (save_slot_cursor % per);
            save_slot_cursor = slot_grid_nav(save_slot_cursor,
                kb(key_bindings.up), kb(key_bindings.down),
                kb(key_bindings.left), kb(key_bindings.right),
                sunset_runtime::kSlotTotal);
            const int page = save_slot_cursor / per;
            // Hover: pointer drives the highlighted card on the current page.
            const int local_hover = load_slot_grid_at(app.window().mouse_x(),
                                                      app.window().mouse_y(),
                                                      app.window().width(),
                                                      app.window().height(),
                                                      scene.ui_scale, page,
                                                      sunset_runtime::side_tab_width(scene.ui_scale));
            if (local_hover >= 0 && hover_active) {
                const int g = page * per + local_hover;
                if (g < sunset_runtime::kSlotTotal) save_slot_cursor = g;
            }
            bool side_tab_clicked = false;
            bool slot_clicked     = false;  // set only when a card was clicked
            if (clicked) {
                const int tab = sunset_runtime::side_tab_at(
                    static_cast<float>(mx), static_cast<float>(my),
                    app.window().height(), scene.ui_scale);
                if (tab >= 0) {
                    // A click on the left tab bar is fully consumed by the
                    // switch itself — it must NOT also save the highlighted slot
                    // on the same frame.
                    side_tab_clicked = true;
                    if (tab == 0 && save_enabled && mode != RunMode::SaveSlots) {
                        save_slot_cursor = 0; mode = RunMode::SaveSlots;
                    } else if (tab == 1 && mode != RunMode::LoadSlots) {
                        mp_slot_cursor = 0; mode = RunMode::LoadSlots;
                    } else if (tab == 2 && mode != RunMode::Settings) {
                        mp_settings_cursor = 0; mode = RunMode::Settings;
                    }
                } else {
                    const int nav = slot_page_nav_at(mx, my, app.window().width(),
                                                     app.window().height(), scene.ui_scale,
                                                     page, sunset_runtime::kSlotTotal,
                                                     sunset_runtime::side_tab_width(scene.ui_scale));
                    if (nav == 0 && page > 0)
                        save_slot_cursor = (page - 1) * per + (save_slot_cursor % per);
                    else if (nav == 1 && page < pages - 1)
                        save_slot_cursor = (page + 1) * per + (save_slot_cursor % per);
                    else {
                        const int hit = load_slot_grid_at(mx, my, app.window().width(),
                                                          app.window().height(), scene.ui_scale,
                                                          page, sunset_runtime::side_tab_width(scene.ui_scale));
                        if (hit >= 0) {
                            const int g = page * per + hit;
                            if (g < sunset_runtime::kSlotTotal) {
                                save_slot_cursor = g;
                                slot_clicked = true;  // a real card click
                            }
                        }
                    }
                }
            }
            // A mouse click only saves the slot whose card was actually clicked;
            // page-nav / side-tab / empty-area clicks are consumed above and must
            // NOT also write a save (that previously made every page flip save a
            // phantom slot). Keyboard confirm still saves the highlighted slot.
            const bool sel = slot_clicked || kb_advance();
            if (sel && !side_tab_clicked) {
                const int slot = save_slot_cursor + 1;
                if (slot_exists(project_root, slot)) {
                    if (save_enabled) {
                        // P2: overwriting an existing slot needs explicit confirmation.
                        slot_confirm   = SlotConfirm::Overwrite;
                        confirm_slot   = slot;
                        confirm_choice = 0;  // safe default: No
                    } else {
                        scene.toast_text = ui_strings.get("toast.cannot_save");
                        scene.toast_timer = 2.0f;
                    }
                } else if (save_enabled &&
                           save_slot(project_root, slot, script, scene.last_bg, scene.last_ch)) {
                    scene.save_pending_slot = slot;  // capture a clean thumbnail
                    spdlog::info("[Runtime] saved slot {} from pause menu", slot);
                } else if (!save_enabled) {
                    scene.toast_text = ui_strings.get("toast.cannot_save");
                    scene.toast_timer = 2.0f;
                }
            }
            // P2: Delete key removes an existing slot (with confirmation).
            if (kb(key_bindings.del_slot)) {
                const int slot = save_slot_cursor + 1;
                if (slot_exists(project_root, slot)) {
                    slot_confirm   = SlotConfirm::Delete;
                    confirm_slot   = slot;
                    confirm_choice = 0;
                }
            }
            if (kb(key_bindings.cancel)) {
                mode = overlay_return_to;
            }
            }  // end SaveSlots (no confirm dialog)
        } else if (mode == RunMode::Backlog) {
            // Phase G2: dialogue history. Esc returns to the story; ↑/↓ (or
            // mouse hover) move the cursor; Enter / click jumps back to the
            // selected line via replay_to (deterministic re-entry — the same
            // mechanism save/load uses, so the scene reconstructs exactly).
            // Mouse wheel: scroll the history list. The visible window hugs
            // the cursor via backlog_window_start, so a wheel burst flies
            // through older/newer entries automatically.
            {
                const int wn = app.window().consume_wheel();
                if (wn != 0 && !backlog.empty()) {
                    if (wn > 0) {
                        backlog_cursor = (std::min)(
                            backlog_cursor + static_cast<size_t>(wn),
                            backlog.size() - 1);
                    } else {
                        const size_t dec = static_cast<size_t>(-wn);
                        backlog_cursor = backlog_cursor > dec
                            ? backlog_cursor - dec : size_t{0};
                    }
                }
            }
            if (kb(key_bindings.cancel)) {
                mode = RunMode::Story;
            }
            if (kb(key_bindings.up) && backlog_cursor > 0) --backlog_cursor;
            if (kb(key_bindings.down) && backlog_cursor + 1 < backlog.size())
                ++backlog_cursor;
            const int row = backlog_row_at(app.window().mouse_x(),
                                           app.window().mouse_y(),
                                           app.window().width(),
                                           app.window().height(),
                                           scene.ui_scale,
                                           backlog.size());
            if (row >= 0 && hover_active) backlog_cursor = static_cast<size_t>(row);
            const bool sel = clicked || kb_advance();
            if (sel) {
                const auto* e = backlog.at(backlog_cursor);
                if (e && e->step > 0) {
                    spdlog::info("[Runtime] backlog jump -> step {} ({} choices)",
                                 e->step, e->choices.size());
                    script.replay_to(e->step, e->choices);
                    mode = RunMode::Story;
                }
            }
        } else if (mode == RunMode::CG) {
            // CG Gallery: ↑↓←→ navigate the grid, Enter/click to view
            // fullscreen, Esc to return. Mouse wheel scrolls the grid.
            const int cols = 4;
            const int wn = app.window().consume_wheel();
            if (wn != 0 && !cg_list.empty()) {
                if (wn > 0) {
                    cg_scroll = (std::min)(cg_scroll + wn,
                                           (std::max)(0, static_cast<int>(cg_list.size()) - cols * 4));
                } else {
                    cg_scroll = (std::max)(0, cg_scroll + wn);
                }
                if (cg_cursor < cg_scroll) cg_cursor = cg_scroll;
            }
            if (kb(key_bindings.cancel)) {
                mode = RunMode::MainPage;
            }
            if (kb(key_bindings.right)) {
                if (cg_cursor + 1 < static_cast<int>(cg_list.size())) ++cg_cursor;
            }
            if (kb(key_bindings.left)) {
                if (cg_cursor > 0) --cg_cursor;
            }
            if (kb(key_bindings.down)) {
                const int next = cg_cursor + cols;
                if (next < static_cast<int>(cg_list.size())) cg_cursor = next;
            }
            if (kb(key_bindings.up)) {
                const int prev = cg_cursor - cols;
                if (prev >= 0) cg_cursor = prev;
            }
            // Ensure cursor is in the visible window.
            if (cg_cursor < cg_scroll) cg_scroll = cg_cursor;
            {
                const int max_visible_rows = 4;
                if (cg_cursor >= cg_scroll + cols * max_visible_rows)
                    cg_scroll = cg_cursor - cols * (max_visible_rows - 1);
            }
            // Hover: mouse over a thumbnail selects it.
            {
                const float F = scene.ui_scale;
                const float cell_w = static_cast<float>(ren.width()) * 0.20f;
                const float cell_h = cell_w * 0.5625f;
                const float gap_x = static_cast<float>(ren.width()) * 0.04f;
                const float gap_y = 16.0f * F;
                const float grid_x = (static_cast<float>(ren.width()) - cols * cell_w - (cols - 1) * gap_x) / 2.0f;
                const float grid_y = static_cast<float>(ren.height()) * 0.12f;
                const float hx = app.window().mouse_x();
                const float hy = app.window().mouse_y();
                for (int i = cg_scroll; i < static_cast<int>(cg_list.size()); ++i) {
                    const int col = (i - cg_scroll) % cols;
                    const int row = (i - cg_scroll) / cols;
                    const float cx = grid_x + col * (cell_w + gap_x);
                    const float cy = grid_y + row * (cell_h + gap_y);
                    if (cy + cell_h > static_cast<float>(ren.height()) * 0.90f) break;
                    if (hx >= cx && hx <= cx + cell_w && hy >= cy && hy <= cy + cell_h + 4.0f * F + 18.0f * F * 0.72f) {
                        if (hover_active) cg_cursor = i;
                        break;
                    }
                }
            }
            // In fullscreen view, click or Esc returns to the grid.
            if (cg_fullscreen && (kb(key_bindings.cancel) || clicked)) {
                cg_fullscreen = false;
            } else if (clicked && cg_cursor >= 0 && cg_cursor < static_cast<int>(cg_list.size())) {
                if (cg_list[cg_cursor].unlocked) {
                    // Enter fullscreen view.
                    cg_fullscreen = true;
                    spdlog::info("[CG] view fullscreen: {}", cg_list[cg_cursor].label);
                }
            }
        } else if (mode == RunMode::Music) {
            // Music Room: ↑↓ navigate the list, Enter/click to play/pause
            // the selected track, Esc to return. Mouse wheel scrolls.
            const int wn = app.window().consume_wheel();
            if (wn != 0 && !music_list.empty()) {
                const int n = static_cast<int>(music_list.size());
                if (wn > 0) {
                    music_scroll = (std::min)(music_scroll + wn, (std::max)(0, n - 12));
                } else {
                    music_scroll = (std::max)(0, music_scroll + wn);
                }
                if (music_cursor < music_scroll) music_cursor = music_scroll;
            }
            if (kb(key_bindings.cancel)) {
                if (music_playing) {
                    if (music_bgm_handle != sunset::kInvalidSound) {
                        app.audio().stop(music_bgm_handle);
                        app.audio().release(music_bgm_handle);
                        music_bgm_handle = sunset::kInvalidSound;
                    }
                    music_playing = false;
                    music_paused = false;
                    music_current_index = -1;
                }
                mode = RunMode::MainPage;
            }
            if (kb(key_bindings.up) && music_cursor > 0) {
                --music_cursor;
                if (music_cursor < music_scroll) music_scroll = music_cursor;
            }
            if (kb(key_bindings.down)) {
                const int n = static_cast<int>(music_list.size());
                if (music_cursor + 1 < n) {
                    ++music_cursor;
                    if (music_cursor >= music_scroll + 12) music_scroll = music_cursor - 11;
                }
            }
            // Hover.
            {
                const float F = scene.ui_scale;
                const float list_x = static_cast<float>(ren.width()) * 0.10f;
                const float list_w = static_cast<float>(ren.width()) * 0.65f;
                const float row_h = 44.0f * F;
                const float start_y = static_cast<float>(ren.height()) * 0.14f;
                const float hx = app.window().mouse_x();
                const float hy = app.window().mouse_y();
                for (int i = music_scroll; i < static_cast<int>(music_list.size()); ++i) {
                    const float y = start_y + (i - music_scroll) * row_h;
                    if (y + row_h > static_cast<float>(ren.height()) * 0.85f) break;
                    if (hx >= list_x && hx <= list_x + list_w && hy >= y && hy <= y + row_h) {
                        if (hover_active) music_cursor = i;
                        break;
                    }
                }
            }
            if (clicked && music_cursor >= 0 &&
                music_cursor < static_cast<int>(music_list.size())) {
                // Toggle play/pause for the selected track.
                const auto& track = music_list[music_cursor];
                if (music_playing && music_current_index == music_cursor) {
                    // Toggle pause for the currently playing track.
                    if (music_paused) {
                        app.audio().resume_all();
                        music_paused = false;
                    } else {
                        app.audio().pause_all();
                        music_paused = true;
                    }
                } else {
                    // Stop current and play the new track.
                    if (music_playing && music_bgm_handle != sunset::kInvalidSound) {
                        app.audio().stop(music_bgm_handle);
                        app.audio().release(music_bgm_handle);
                        music_bgm_handle = sunset::kInvalidSound;
                    }
                    music_playing = false;
                    music_paused = false;
                    music_current_index = -1;
                    music_progress = 0.0f;
                    if (!track.path.empty()) {
                        // Try loading from archive, then loose file.
                        if (auto data = res.read(track.path)) {
                            music_bgm_handle = app.audio().load_mem(data->data(), data->size(), SoundType::BGM);
                        } else {
                            music_bgm_handle = app.audio().load(track.path, SoundType::BGM);
                        }
                        if (music_bgm_handle != sunset::kInvalidSound) {
                            app.audio().play(music_bgm_handle, true);
                            music_playing = true;
                            music_current_index = music_cursor;
                        }
                    }
                }
            }
        } else if (mode == RunMode::Voice) {
            // Voice Gallery: ↑↓ navigate the list, Enter/click to play the
            // selected voice clip, Esc to return. Mouse wheel scrolls.
            const int wn = app.window().consume_wheel();
            if (wn != 0 && !voice_list.empty()) {
                const int n = static_cast<int>(voice_list.size());
                if (wn > 0) {
                    voice_scroll = (std::min)(voice_scroll + wn, (std::max)(0, n - 12));
                } else {
                    voice_scroll = (std::max)(0, voice_scroll + wn);
                }
                if (voice_cursor < voice_scroll) voice_cursor = voice_scroll;
            }
            if (kb(key_bindings.cancel)) {
                if (voice_play_handle != sunset::kInvalidSound) {
                    app.audio().stop(voice_play_handle);
                    app.audio().release(voice_play_handle);
                    voice_play_handle = sunset::kInvalidSound;
                }
                voice_playing_index = -1;
                mode = RunMode::MainPage;
            }
            if (kb(key_bindings.up) && voice_cursor > 0) {
                --voice_cursor;
                if (voice_cursor < voice_scroll) voice_scroll = voice_cursor;
            }
            if (kb(key_bindings.down)) {
                const int n = static_cast<int>(voice_list.size());
                if (voice_cursor + 1 < n) {
                    ++voice_cursor;
                    if (voice_cursor >= voice_scroll + 12) voice_scroll = voice_cursor - 11;
                }
            }
            // Hover.
            {
                const float F = scene.ui_scale;
                const float list_x = static_cast<float>(ren.width()) * 0.10f;
                const float list_w = static_cast<float>(ren.width()) * 0.65f;
                const float row_h = 44.0f * F;
                const float start_y = static_cast<float>(ren.height()) * 0.14f;
                const float hx = app.window().mouse_x();
                const float hy = app.window().mouse_y();
                for (int i = voice_scroll; i < static_cast<int>(voice_list.size()); ++i) {
                    const float y = start_y + (i - voice_scroll) * row_h;
                    if (y + row_h > static_cast<float>(ren.height()) * 0.85f) break;
                    if (hx >= list_x && hx <= list_x + list_w && hy >= y && hy <= y + row_h) {
                        if (hover_active) voice_cursor = i;
                        break;
                    }
                }
            }
            if (clicked && voice_cursor >= 0 &&
                voice_cursor < static_cast<int>(voice_list.size())) {
                const auto& entry = voice_list[voice_cursor];
                if (entry.unlocked && !entry.path.empty()) {
                    // Stop any currently playing voice.
                    if (voice_play_handle != sunset::kInvalidSound) {
                        app.audio().stop(voice_play_handle);
                        app.audio().release(voice_play_handle);
                        voice_play_handle = sunset::kInvalidSound;
                    }
                    voice_playing_index = -1;
                    // Play the selected voice clip (non-looping).
                    if (auto data = res.read(entry.path)) {
                        voice_play_handle = app.audio().load_mem(data->data(), data->size(), SoundType::Voice);
                    } else {
                        voice_play_handle = app.audio().load(entry.path, SoundType::Voice);
                    }
                    if (voice_play_handle != sunset::kInvalidSound) {
                        app.audio().play(voice_play_handle, false);
                        voice_playing_index = voice_cursor;
                    }
                }
            }
        } else if (mode == RunMode::Story) {
            // Right-click quick menu: suspend all story input while open.
            if (quick_menu) {
                // Esc or right-click dismisses the quick menu.
                if (kb(key_bindings.cancel) || right_clicked) {
                    quick_menu = false;
                }
                // Quick menu options: Continue, Save, Load, Settings, Back to Title.
                constexpr int kQuickCount = 5;
                const std::string kQuickItems[kQuickCount] = {
                    "继续游戏", "保存游戏", "读取存档", "设置", "返回标题"
                };
                // Hover: track which item the mouse is over.
                constexpr float kQuickBtnW = 200.0f;
                constexpr float kQuickBtnH = 48.0f;
                constexpr float kQuickGap  = 8.0f;
                const float qx = (static_cast<float>(app.window().width()) - kQuickBtnW) / 2.0f;
                const float qy0 = static_cast<float>(app.window().height()) * 0.30f;
                int hover = -1;
                for (int i = 0; i < kQuickCount; ++i) {
                    const float by = qy0 + static_cast<float>(i) * (kQuickBtnH + kQuickGap);
                    if (mx >= qx && mx <= qx + kQuickBtnW &&
                        my >= by && my <= by + kQuickBtnH) {
                        hover = i;
                    }
                }
                if (hover >= 0 && hover_active) {
                    // cursor follows hover
                }
                if (clicked) {
                    if (hover >= 0) {
                        quick_menu = false;
                        switch (hover) {
                            case 0:  // 继续游戏
                                break;
                            case 1:  // 保存游戏
                                if (save_enabled) {
                                    save_slot_cursor = 0;
                                    overlay_return_to = RunMode::Story;
                                    mode = RunMode::SaveSlots;
                                } else {
                                    scene.toast_text = ui_strings.get("toast.cannot_save");
                                    scene.toast_timer = 2.0f;
                                }
                                break;
                            case 2:  // 读取存档
                                mp_slot_cursor = 0;
                                overlay_return_to = RunMode::Story;
                                mode = RunMode::LoadSlots;
                                break;
                            case 3:  // 设置
                                mp_settings_cursor = 0;
                                overlay_return_to = RunMode::Story;
                                mode = RunMode::Settings;
                                break;
                            case 4:  // 返回标题
                                script.reload();
                                mp_pending_action.clear();
                                mode = RunMode::MainPage;
                                break;
                        }
                    } else {
                        // Click outside the menu dismisses it.
                        quick_menu = false;
                    }
                }
            } else {
            // Video skip: advance key or click during OP/ED playback stops
            // the video immediately and continues the script.
            if (scene.video_playing) {
                if (kb_advance() || clicked) {
                    sunset::video::close_video();
                    scene.video_playing = false;
                    if (scene.video_tex != sunset::kInvalidTexture) {
                        ren.release_texture(scene.video_tex);
                        scene.video_tex = sunset::kInvalidTexture;
                    }
                    script.set_video_ended();
                }
            }
            // Esc opens the pause menu at ANY time in the story — both while
            // waiting for an interaction and while a choice is on screen.
            if (kb(key_bindings.cancel)) {
                pause_cursor = 0;
                overlay_return_to = RunMode::Pause;
                mode = RunMode::Pause;
                if (!audio_paused_for_pause) { app.audio().pause_all(); audio_paused_for_pause = true; }
            } else if (kb(key_bindings.history) && !backlog.empty()) {
                // Phase G2: open the dialogue history at its newest entry.
                backlog_cursor = backlog.size() - 1;
                mode = RunMode::Backlog;
            } else if (script.interaction_waiting()) {
            if (script.menu_active()) {
                if (kb(key_bindings.up) && script.menu_cursor() > 0) {
                    script.set_menu_cursor(script.menu_cursor() - 1);
                }
                if (kb(key_bindings.down)) {
                    const int n = static_cast<int>(script.menu_choices().size());
                    if (n > 0 && script.menu_cursor() < n - 1) {
                        script.set_menu_cursor(script.menu_cursor() + 1);
                    }
                }
                // Hover: while the pointer is over the button stack it drives
                // the highlighted option, so the menu is fully mouse-friendly.
                // Keyboard ↑/↓ still works everywhere (matching the main page).
                const int hover = menu_option_at(script.menu_choices(),
                                                 app.window().mouse_x(),
                                                 app.window().mouse_y(),
                                                 app.window().width(),
                                                 app.window().height(),
                                                 scene.ui_scale,
                                                 !script.menu_prompt().empty());
                if (hover >= 0 && hover_active) script.set_menu_cursor(hover);
                bool confirmed =
                    clicked ||
                    kb_advance();
                if (confirmed) {
                    int choice = script.menu_cursor();
                    if (clicked) {
                        const int hit = menu_option_at(script.menu_choices(),
                                                       mx, my,
                                                       app.window().width(),
                                                       app.window().height(),
                                                       scene.ui_scale,
                                                       !script.menu_prompt().empty());
                        if (hit >= 0) {
                            choice = hit;
                            script.set_menu_cursor(hit);
                        } else {
                            confirmed = false;  // click outside any option
                        }
                    }
                    if (confirmed) {
                        script.record_choice(choice);  // Phase 10: for save / load
                        script.advance(choice);
                    }
                }
            } else {
                // Author-configurable auto-advance: when the current line is
                // fully revealed and the story waits for input, advance after
                // `auto_advance` seconds (0 = off). Any manual advance resets.
                if (scene.auto_advance > 0.0f && scene.stream_done &&
                    !script.fade_active()) {
                    scene.auto_timer += (1.0f / 60.0f);
                    if (scene.auto_timer >= scene.auto_advance) {
                        scene.auto_timer = 0.0f;
                        script.advance();
                    }
                }
                // Phase G2: player skip mode. Toggle via keys.skip (default
                // Tab) or hold keys.skip_hold (default Ctrl). Fast-forward
                // lines that are already read — or any line while NOTHING is
                // read yet (fresh playthrough / post-load, so skip still
                // works) — and stop at the first unread line (auto-cancels
                // the toggle), at a menu, or at the script end.
                if (kb(key_bindings.skip)) scene.skip_active = !scene.skip_active;
                // Auto mode toggle.
                if (kb(key_bindings.auto_toggle)) {
                    auto_mode = !auto_mode;
                    if (auto_mode) auto_timer = 0.0f;
                }
                const bool skip_hold =
                    (key_bindings.skip_hold != 0) &&
                    (GetAsyncKeyState(key_bindings.skip_hold) & 0x8000) != 0;
                if ((scene.skip_active || skip_hold) && scene.stream_done &&
                    !script.fade_active()) {
                    scene.auto_timer = 0.0f;  // skip wins over auto-advance
                    // Skip policy from the Settings UI: skip_mode==1 skips
                    // EVERYTHING (menus still stop — handled by the menu
                    // branch above); skip_mode==0 only skips already-read
                    // lines, or any line while nothing is read yet.
                    if (settings.skip_mode == 1 || script.read_count() == 0 ||
                        script.is_read(script.step_index())) {
                        script.advance();
                    } else {
                        scene.skip_active = false;  // unread line → stop
                    }
                }
                // Auto mode: automatically advance when the line is fully
                // streamed in and the auto-timer expires.
                if (auto_mode && scene.stream_done && !script.fade_active() &&
                    !script.interaction_waiting()) {
                    auto_timer += (1.0f / 60.0f);
                    if (auto_timer >= auto_delay) {
                        auto_timer = 0.0f;
                        // Check for menu interaction—auto mode stops at menus.
                        if (!script.menu_active()) {
                            script.advance();
                        } else {
                            auto_mode = false;  // stop at menus
                        }
                    }
                } else if (!scene.stream_done || script.fade_active()) {
                    auto_timer = 0.0f;  // reset timer while line is streaming
                }
                const bool advance =
                    (key_bindings.advance_click && clicked &&
                     dialogue_box_hit(mx, my, app.window().width(),
                                      app.window().height())) ||
                    kb_advance();
                if (advance) {
                    scene.auto_timer = 0.0f;  // restart the auto timer
                    // While the dialogue is still streaming in, the first
                    // click / key reveals the full line instead of advancing.
                    if (!scene.stream_done) {
                        scene.stream_done = true;
                        scene.stream_chars = static_cast<float>(
                            scene.stream_cp_offsets.empty()
                                ? 0 : scene.stream_cp_offsets.size() - 1);
                    } else {
                        script.advance();
                    }
                }
            }
        }
        // Phase G2: snapshot the currently visible interaction into the
        // dialogue history — text lines AND menus (the entry carries the
        // choice path, so jumping back re-enters at the exact spot). Runs
        // every frame; the step guard keeps one entry per interaction.
        if (mode == RunMode::Story && script.interaction_waiting()) {
            const int st = script.step_index();
            if (backlog.empty() || backlog.last()->step != st) {
                sunset_runtime::BacklogEntry e;
                e.step    = st;
                e.choices = script.choice_path();
                if (script.menu_active()) {
                    e.line = script.menu_prompt();
                    for (const auto& c : script.menu_choices()) {
                        e.line += "  [" + c + "]";
                    }
                } else {
                    e.speaker = script.speaker();
                    e.line    = script.line();
                }
                backlog.push(e);
                // --trace: log each new script step once (speaker/line/bg/char).
                if (opt.trace && st != last_trace_step) {
                    last_trace_step = st;
                    const std::string& line = e.line;
                    const std::string shown = line.size() > 80 ? line.substr(0, 80) + "..." : line;
                    spdlog::debug("[Trace] step {} | speaker='{}' | bg='{}' char='{}' | {}",
                                  st, e.speaker, scene.last_bg, scene.last_ch, shown);
                }
            }
        }
        // --auto-quick-save: on the first Story frame, perform a quick save
        // to slot 1 (F5 equivalent). Headless hook so `--shot` can generate a
        // real slot thumbnail without GUI key injection.
        if (opt.auto_quick_save && mode == RunMode::Story && !auto_quick_saved) {
            auto_quick_saved = true;
            const bool has_progress = script.step_index() > 0 &&
                                      (!scene.last_bg.empty() || !script.line().empty());
            if (has_progress) {
                save_slot(project_root, 1, script, scene.last_bg, scene.last_ch);
                scene.save_pending_slot = 1;  // capture a clean thumbnail
                scene.toast_text = ui_strings.get("toast.quick_save");
                scene.toast_timer = 2.0f;
            }
        }
        // --crossfade: headless hook — play a true crossfade BG.jpg ->
        // title.png at story start so verify-ui can capture the blended
        // frame. The runtime tick advances the transition on its own.
        if (opt.crossfade && mode == RunMode::Story && !crossfade_started) {
            crossfade_started = true;
            script.start_crossfade("assets/bg/BG.jpg", "assets/ui/title.png", 2.5);
        }
        // Phase 10: quick-save the current position (binding, default F5).
        // P2: auto-rotation — fill the lowest empty slot first, then recycle the
        // oldest existing one (ring buffer of kSlotTotal saves). The matching
        // quick-load reads the newest slot so "most recent N" stays consistent.
        if (mode == RunMode::Story && kb(key_bindings.quick_save)) {
            const bool has_progress = script.step_index() > 0 &&
                                      (!scene.last_bg.empty() || !script.line().empty());
            const int qslot = choose_quick_slot(project_root, sunset_runtime::kSlotTotal);
            if (has_progress &&
                save_slot(project_root, qslot, script, scene.last_bg, scene.last_ch)) {
                scene.save_pending_slot = qslot;  // capture a clean thumbnail
                spdlog::info("[Runtime] quick-saved to slot {}", qslot);
                scene.toast_text = ui_strings.get("toast.quick_save");
            } else if (!has_progress) {
                scene.toast_text = ui_strings.get("toast.cannot_save");
            }
            scene.toast_timer = 2.0f;
        }
        // P2: quick-load reads the NEWEST slot (matches F5 auto-rotation).
        if (mode == RunMode::Story && kb(key_bindings.quick_load)) {
            const int qslot = newest_slot(project_root);
            if (qslot > 0 && slot_exists(project_root, qslot)) {
                load_slot(project_root, qslot, script);
                scene.toast_text = ui_strings.get("toast.quick_load");
                scene.toast_timer = 2.0f;
            } else {
                scene.toast_text = ui_strings.get("toast.no_slot");
                scene.toast_timer = 2.0f;
            }
        }
        app.window().clear_keys();
        app.window().clear_clicks();

        const int ww = app.window().width();
        const int wh = app.window().height();
        if (ww != ren.width() || wh != ren.height()) ren.resize(ww, wh);

        // Phase 7.5: scale text size + rasterization pixels with the window /
        // fullscreen resolution. Re-rasterize only when the scale moves past a
        // hysteresis threshold to avoid thrashing the glyph atlas during drags.
        {
            const float us = compute_ui_scale(wh);
            float d = (scene.ui_scale > 0.0f) ? (us - scene.ui_scale) / scene.ui_scale : 1.0f;
            if (d < 0.0f) d = -d;
            if (scene.font_size_px <= 0.0f || d > kFontScaleHysteresis) {
                scene.ui_scale = us;
                reload_scene_font(app.fonts(), scene, opt, us);
            }
        }

        if (mode == RunMode::Story) {
            app.script().tick(1.0 / 60.0);
        }

        // Process CG Gallery commands from Python script.
        {
            std::string cg_cmd = app.script().pop_cg_command();
            if (!cg_cmd.empty()) {
                if (cg_cmd.find("register:") == 0) {
                    // Format: "register:label|path"
                    const std::string payload = cg_cmd.substr(9);
                    const auto sep = payload.find('|');
                    if (sep != std::string::npos) {
                        const std::string label = payload.substr(0, sep);
                        const std::string image = payload.substr(sep + 1);
                        // Check if already registered.
                        bool found = false;
                        for (auto& e : cg_list) {
                            if (e.label == label) { found = true; break; }
                        }
                        if (!found) {
                            cg_list.push_back({label, image, false});
                            spdlog::info("[CG] registered: {} -> {}", label, image);
                        }
                    }
                } else if (cg_cmd.find("unlock:") == 0) {
                    const std::string label = cg_cmd.substr(7);
                    for (auto& e : cg_list) {
                        if (e.label == label) {
                            e.unlocked = true;
                            spdlog::info("[CG] unlocked: {}", label);
                            break;
                        }
                    }
                }
            }
        }

        // Process Voice Gallery commands from Python script.
        {
            std::string voice_cmd = app.script().pop_voice_gallery_command();
            if (!voice_cmd.empty()) {
                if (voice_cmd.find("register:") == 0) {
                    // Format: "register:label|path"
                    const std::string payload = voice_cmd.substr(9);
                    const auto sep = payload.find('|');
                    if (sep != std::string::npos) {
                        const std::string label = payload.substr(0, sep);
                        const std::string path = payload.substr(sep + 1);
                        bool found = false;
                        for (auto& e : voice_list) {
                            if (e.label == label) { found = true; break; }
                        }
                        if (!found) {
                            voice_list.push_back({label, path, false});
                            spdlog::info("[Voice] registered: {} -> {}", label, path);
                        }
                    }
                } else if (voice_cmd.find("unlock:") == 0) {
                    const std::string label = voice_cmd.substr(7);
                    for (auto& e : voice_list) {
                        if (e.label == label) {
                            e.unlocked = true;
                            spdlog::info("[Voice] unlocked: {}", label);
                            break;
                        }
                    }
                }
            }
        }

        // Process Image layer commands from Python script.
        {
            std::string img_cmd = app.script().pop_image_command();
            if (!img_cmd.empty()) {
                if (img_cmd == "clear") {
                    scene.image_layers.clear();
                    spdlog::info("[Image] cleared all layers");
                } else if (img_cmd.find("remove:") == 0) {
                    const std::string name = img_cmd.substr(7);
                    auto it = std::remove_if(scene.image_layers.begin(), scene.image_layers.end(),
                        [&](const auto& l) { return l.name == name; });
                    if (it != scene.image_layers.end()) {
                        scene.image_layers.erase(it, scene.image_layers.end());
                        spdlog::info("[Image] removed: {}", name);
                    }
                } else if (img_cmd.find("show:") == 0) {
                    // Format: "show:name|path|x|y|w|h|z"
                    const std::string payload = img_cmd.substr(5);
                    auto p1 = payload.find('|'); if (p1 == std::string::npos) goto img_done;
                    auto p2 = payload.find('|', p1+1); if (p2 == std::string::npos) goto img_done;
                    auto p3 = payload.find('|', p2+1); if (p3 == std::string::npos) goto img_done;
                    auto p4 = payload.find('|', p3+1); if (p4 == std::string::npos) goto img_done;
                    auto p5 = payload.find('|', p4+1); if (p5 == std::string::npos) goto img_done;
                    auto p6 = payload.find('|', p5+1); if (p6 == std::string::npos) goto img_done;
                    const std::string name = payload.substr(0, p1);
                    const std::string path = payload.substr(p1+1, p2-p1-1);
                    const float x = static_cast<float>(std::atof(payload.substr(p2+1, p3-p2-1).c_str()));
                    const float y = static_cast<float>(std::atof(payload.substr(p3+1, p4-p3-1).c_str()));
                    const float w = static_cast<float>(std::atof(payload.substr(p4+1, p5-p4-1).c_str()));
                    const float h = static_cast<float>(std::atof(payload.substr(p5+1, p6-p5-1).c_str()));
                    const int   z = std::atoi(payload.substr(p6+1).c_str());
                    // Find or create layer.
                    auto it = std::find_if(scene.image_layers.begin(), scene.image_layers.end(),
                        [&](const auto& l) { return l.name == name; });
                    if (it != scene.image_layers.end()) {
                        // Update existing layer.
                        it->path = path;
                        it->x = x; it->y = y; it->w = w; it->h = h; it->z = z;
                        it->visible = true;
                        // Reload texture (mark for re-load).
                        it->tex = sunset::kInvalidTexture;
                    } else {
                        // Add new layer.
                        Scene::ImageLayer layer;
                        layer.name = name; layer.path = path;
                        layer.x = x; layer.y = y; layer.w = w; layer.h = h; layer.z = z;
                        layer.visible = true;
                        layer.tex = sunset::kInvalidTexture;
                        scene.image_layers.push_back(std::move(layer));
                    }
                    spdlog::info("[Image] show: {} -> {}", name, path);
                }
            }
            img_done:;
        }

        // Process Background animation commands from Python script.
        {
            std::string bg_cmd = app.script().pop_bg_anim_command();
            if (!bg_cmd.empty()) {
                if (bg_cmd.find("pan:") == 0) {
                    const std::string payload = bg_cmd.substr(4);
                    auto p1 = payload.find('|'); if (p1 == std::string::npos) goto bg_done;
                    auto p2 = payload.find('|', p1+1); if (p2 == std::string::npos) goto bg_done;
                    const float tx = static_cast<float>(std::atof(payload.substr(0, p1).c_str()));
                    const float ty = static_cast<float>(std::atof(payload.substr(p1+1, p2-p1-1).c_str()));
                    const float dur = static_cast<float>(std::atof(payload.substr(p2+1).c_str()));
                    scene.bg_anim.pan_target_x = tx;
                    scene.bg_anim.pan_target_y = ty;
                    scene.bg_anim.pan_duration = (dur > 0.0f) ? dur : 1.0f;
                    scene.bg_anim.pan_timer = 0.0f;
                    scene.bg_anim.pan_active = true;
                } else if (bg_cmd.find("zoom:") == 0) {
                    const std::string payload = bg_cmd.substr(5);
                    auto p1 = payload.find('|'); if (p1 == std::string::npos) goto bg_done;
                    const float scale = static_cast<float>(std::atof(payload.substr(0, p1).c_str()));
                    const float dur = static_cast<float>(std::atof(payload.substr(p1+1).c_str()));
                    scene.bg_anim.zoom_target = (scale > 0.0f) ? scale : 1.0f;
                    scene.bg_anim.zoom_duration = (dur > 0.0f) ? dur : 1.0f;
                    scene.bg_anim.zoom_timer = 0.0f;
                    scene.bg_anim.zoom_active = true;
                }
            }
            bg_done:;
        }

        // Process Screen filter commands from Python script.
        {
            std::string filter_cmd = app.script().pop_filter_command();
            if (!filter_cmd.empty()) {
                if (filter_cmd.find("filter:") == 0) {
                    const std::string payload = filter_cmd.substr(7);
                    auto p1 = payload.find('|');
                    const std::string type = payload.substr(0, p1);
                    const float intensity = (p1 != std::string::npos)
                        ? static_cast<float>(std::atof(payload.substr(p1+1).c_str()))
                        : 1.0f;
                    if (type == "none")       scene.filter_type = Scene::FilterType::None;
                    else if (type == "grayscale") scene.filter_type = Scene::FilterType::Grayscale;
                    else if (type == "sepia")     scene.filter_type = Scene::FilterType::Sepia;
                    else if (type == "vignette")  scene.filter_type = Scene::FilterType::Vignette;
                    scene.filter_intensity = std::clamp(intensity, 0.0f, 1.0f);
                    spdlog::info("[Filter] set: {} (intensity={})", type, scene.filter_intensity);
                }
            }
        }

        // Process Notification commands from Python script.
        {
            std::string notify_cmd = app.script().pop_notify_command();
            if (!notify_cmd.empty()) {
                if (notify_cmd.find("notify:") == 0) {
                    const std::string payload = notify_cmd.substr(7);
                    auto p1 = payload.find('|');
                    const std::string text = (p1 != std::string::npos) ? payload.substr(0, p1) : payload;
                    const float dur = (p1 != std::string::npos)
                        ? static_cast<float>(std::atof(payload.substr(p1+1).c_str()))
                        : 2.0f;
                    scene.toast_text = text;
                    scene.toast_timer = dur;
                    spdlog::info("[Notify] {}", text);
                }
            }
        }

        // Main-page transition: fade in on entry, fade out (to black) before
        // start/quit. Skipped in --shot mode (alpha forced to 1 above).
        if (opt.shot_path.empty()) {
            const float dt = 1.0f / 60.0f;
            const float kFade = 1.0f / 0.35f;  // ~0.35s each way
            if (mp_leaving) {
                mp_alpha -= kFade * dt;
                if (mp_alpha <= 0.0f) {
                    mp_alpha = 0.0f;
                    mp_leaving = false;
                    if (mp_pending_action == "quit") {
                        app.window().set_should_close(true);
                        break;
                    } else if (mp_pending_action == "mainmenu") {
                        // Pause menu → title screen: reset the story so the
                        // next "start" is a fresh playthrough, then fade the
                        // title back in (alpha grows via the MainPage branch).
                        script.reload();
                        mp_pending_action.clear();
                        mode = RunMode::MainPage;
                    } else {
                        // "start" or any other → fresh playthrough.
                        script.reload();
                        mode = RunMode::Story;
                        mp_alpha = 1.0f;  // story screen starts fully visible
                    }
                }
            } else if (mode == RunMode::MainPage) {
                mp_alpha += kFade * dt;
                if (mp_alpha > 1.0f) mp_alpha = 1.0f;
            }
        }

        // Video frame decoding (OP/ED playback). Drives the video player
        // independently of scene rendering. When the video reaches EOS, the
        // script generator is advanced past the "play_video" yield.
        if (scene.video_playing && sunset::video::is_open()) {
            const double frame_dur = 1.0 / scene.video_fps;
            scene.video_frame_timer += 1.0 / 60.0;  // approximate dt
            bool eos = false;
            while (scene.video_frame_timer >= frame_dur && !eos) {
                scene.video_frame_timer -= frame_dur;
                std::vector<std::uint8_t> rgba;
                if (sunset::video::read_frame(rgba)) {
                    if (scene.video_tex != sunset::kInvalidTexture) {
                        ren.update_texture_rgba(scene.video_tex, rgba.data());
                    }
                } else {
                    // End of stream or error.
                    sunset::video::close_video();
                    scene.video_playing = false;
                    eos = true;
                    script.set_video_ended();
                }
            }
        }

        ren.begin_frame();
        if (mode == RunMode::MainPage || mode == RunMode::Settings || mode == RunMode::LoadSlots) {
            draw_main_page(ren, scene, mp, ren.width(), ren.height(), scene.ui_scale,
                           mp_clock);
        } else if (mode == RunMode::CG) {
            if (cg_fullscreen && cg_cursor >= 0 &&
                cg_cursor < static_cast<int>(cg_list.size()) &&
                cg_list[cg_cursor].unlocked && !cg_list[cg_cursor].image.empty()) {
                // Fullscreen view: load and display the CG image.
                TextureHandle fs_tex = load_cached(ren, res, cg_fullscreen_tex,
                    cg_list[cg_cursor].image, cg_fullscreen_last);
                ren.draw_rect(0, 0, static_cast<float>(ren.width()),
                              static_cast<float>(ren.height()),
                              Color::rgba(0, 0, 0, 1));
                if (fs_tex != sunset::kInvalidTexture) {
                    ren.draw_texture(fs_tex, 0, 0,
                                     static_cast<float>(ren.width()),
                                     static_cast<float>(ren.height()));
                }
                // Hint text.
                const std::string hint = "点击或按 Esc 返回";
                const float hp = 20.0f * scene.ui_scale;
                const float hw = ren.text_width(scene.font, hint.c_str(), hp);
                ren.draw_text(scene.font, hint.c_str(),
                              (static_cast<float>(ren.width()) - hw) / 2.0f,
                              static_cast<float>(ren.height()) * 0.94f, hp,
                              Color::rgba(1, 1, 1, 0.5f));
            } else {
                draw_cg_gallery(ren, res, scene, cg_list, cg_cursor, cg_scroll,
                                ren.width(), ren.height(), scene.ui_scale, false);
            }
        } else if (mode == RunMode::Music) {
            draw_music_room(ren, scene, music_list, music_cursor, music_scroll,
                            music_playing, music_paused, music_progress,
                            ren.width(), ren.height(), scene.ui_scale);
        } else if (mode == RunMode::Voice) {
            draw_voice_gallery(ren, scene, voice_list, voice_cursor, voice_scroll,
                               voice_playing_index,
                               ren.width(), ren.height(), scene.ui_scale);
        } else if (scene.video_playing) {
            // OP/ED video playback: draw the video frame full-screen, with
            // neutral visual filters (no post-processing on the video).
            ren.set_visual_filters(VisualFilters{});
            if (scene.video_tex != sunset::kInvalidTexture) {
                ren.draw_texture(scene.video_tex, 0, 0,
                                 static_cast<float>(ren.width()),
                                 static_cast<float>(ren.height()));
            }
        } else {
            // Story + Pause + SaveSlots all draw the live scene. While paused
            // the scene is FROZEN (frozen=true): no typewriter advance, no orb
            // rotation — the pause/save overlays sit on a static frame.
            const bool frozen = (mode == RunMode::Pause || mode == RunMode::SaveSlots);
            draw_scene(ren, res, scene, script, ren.width(), ren.height(),
                       1.0f / 60.0f, stream_cps, frozen);
        }
        // Auto/skip indicator: shown during Story mode when auto or skip is active.
        if (mode == RunMode::Story) {
            draw_auto_skip_indicator(ren, scene, auto_mode, settings.skip_mode,
                                     ren.width(), scene.ui_scale);
        }
        // Right-click quick menu overlay.
        if (mode == RunMode::Story && quick_menu) {
            constexpr float kQuickBtnW = 200.0f;
            constexpr float kQuickBtnH = 48.0f;
            constexpr float kQuickGap  = 8.0f;
            constexpr int kQuickCount = 5;
            const std::string kQuickItems[kQuickCount] = {
                "继续游戏", "保存游戏", "读取存档", "设置", "返回标题"
            };
            const Color gold = Color::rgb(1.0f, 0.86f, 0.55f);
            // Dim background.
            ren.draw_rect(0.0f, 0.0f, static_cast<float>(ren.width()),
                          static_cast<float>(ren.height()),
                          Color::rgba(0.0f, 0.0f, 0.0f, 0.50f));
            const float qx = (static_cast<float>(ren.width()) - kQuickBtnW) / 2.0f;
            const float qy0 = static_cast<float>(ren.height()) * 0.30f;
            // Draw title.
            const std::string title = "快捷菜单";
            const float ttlp = 36.0f * scene.ui_scale;
            const float tw = ren.text_width(scene.font, title.c_str(), ttlp);
            ren.draw_text(scene.font, title.c_str(),
                          (static_cast<float>(ren.width()) - tw) / 2.0f,
                          qy0 - 60.0f * scene.ui_scale, ttlp, gold);
            // Draw buttons.
            const float mx = static_cast<float>(app.window().mouse_x());
            const float my = static_cast<float>(app.window().mouse_y());
            for (int i = 0; i < kQuickCount; ++i) {
                const float by = qy0 + static_cast<float>(i) * (kQuickBtnH + kQuickGap);
                const bool hover = (mx >= qx && mx <= qx + kQuickBtnW &&
                                    my >= by && my <= by + kQuickBtnH);
                // Button plate.
                ren.draw_rect(qx, by, kQuickBtnW, kQuickBtnH,
                              hover ? Color::rgba(0.24f, 0.16f, 0.42f, 0.90f)
                                    : Color::rgba(0.10f, 0.10f, 0.18f, 0.80f));
                // Gold rim for hover.
                if (hover) {
                    ren.draw_rect(qx, by, kQuickBtnW, 2.0f * scene.ui_scale, gold);
                    ren.draw_rect(qx, by + kQuickBtnH - 2.0f * scene.ui_scale,
                                  kQuickBtnW, 2.0f * scene.ui_scale, gold);
                }
                const float lp = 24.0f * scene.ui_scale;
                const float lw = ren.text_width(scene.font, kQuickItems[i].c_str(), lp);
                ren.draw_text(scene.font, kQuickItems[i].c_str(),
                              qx + (kQuickBtnW - lw) / 2.0f,
                              by + (kQuickBtnH - lp * 0.72f) / 2.0f, lp,
                              hover ? gold : Color::rgba(1.0f, 1.0f, 1.0f, 0.85f));
            }
            // Hint.
            const std::string hint = "点击选项或按 Esc 关闭";
            const float hp = 18.0f * scene.ui_scale;
            const float hw = ren.text_width(scene.font, hint.c_str(), hp);
            ren.draw_text(scene.font, hint.c_str(),
                          (static_cast<float>(ren.width()) - hw) / 2.0f,
                          qy0 + kQuickCount * (kQuickBtnH + kQuickGap) + 20.0f * scene.ui_scale,
                          hp, Color::rgba(1.0f, 1.0f, 1.0f, 0.5f));
        }
        // Screen filter overlay (Story mode only).
        if (mode == RunMode::Story && scene.filter_type != Scene::FilterType::None) {
            const int fw = ren.width();
            const int fh = ren.height();
            const float fi = scene.filter_intensity;
            switch (scene.filter_type) {
            case Scene::FilterType::Grayscale:
                // Semi-transparent gray overlay to simulate grayscale.
                ren.draw_rect(0.0f, 0.0f, static_cast<float>(fw), static_cast<float>(fh),
                              Color::rgba(0.5f, 0.5f, 0.5f, fi * 0.3f));
                break;
            case Scene::FilterType::Sepia:
                // Warm brown overlay for sepia effect.
                ren.draw_rect(0.0f, 0.0f, static_cast<float>(fw), static_cast<float>(fh),
                              Color::rgba(0.44f, 0.26f, 0.08f, fi * 0.25f));
                break;
            case Scene::FilterType::Vignette:
                // Dark edges: draw a large semi-transparent rect with a
                // smaller clear rect in the center (simulated via four rects).
                {
                    const float vw = static_cast<float>(fw) * 0.7f;
                    const float vh = static_cast<float>(fh) * 0.7f;
                    const float vx = (static_cast<float>(fw) - vw) * 0.5f;
                    const float vy = (static_cast<float>(fh) - vh) * 0.5f;
                    const Color vc = Color::rgba(0.0f, 0.0f, 0.0f, fi * 0.35f);
                    // Top
                    ren.draw_rect(0.0f, 0.0f, static_cast<float>(fw), vy, vc);
                    // Bottom
                    ren.draw_rect(0.0f, vy + vh, static_cast<float>(fw), static_cast<float>(fh) - vy - vh, vc);
                    // Left
                    ren.draw_rect(0.0f, vy, vx, vh, vc);
                    // Right
                    ren.draw_rect(vx + vw, vy, static_cast<float>(fw) - vx - vw, vh, vc);
                }
                break;
            default: break;
            }
        }
        if (mode == RunMode::Settings)
            draw_settings_overlay(ren, res, scene, settings, ui_strings, mp_settings_cursor,
                                  ren.width(), ren.height(), scene.ui_scale, save_enabled,
                                  mp_num_entry ? mp_settings_cursor : -1, mp_num_buf,
                                  slot_bg_color, slot_bg_image,
                                  fullscreen_enabled, app.window().is_fullscreen(),
                                  mp_settings_scroll);
        if (mode == RunMode::LoadSlots)
            draw_load_slots_overlay(ren, res, scene, project_root, ui_strings, mp_slot_cursor,
                                    ren.width(), ren.height(), scene.ui_scale, save_enabled,
                                    slot_bg_color, slot_bg_image,
                                    app.window().mouse_x(), app.window().mouse_y());
        if (mode == RunMode::Pause)
            draw_pause_overlay(ren, scene, ui_strings, pause_cursor,
                               ren.width(), ren.height(), scene.ui_scale, save_enabled);
        if (mode == RunMode::SaveSlots && scene.save_pending_slot == 0)
            draw_save_slots_overlay(ren, res, scene, project_root, ui_strings, save_slot_cursor,
                                    ren.width(), ren.height(), scene.ui_scale, save_enabled,
                                    slot_bg_color, slot_bg_image,
                                    app.window().mouse_x(), app.window().mouse_y());
        // P2: slot delete / overwrite confirmation dialog, drawn on top of the
        // Load/Save picker overlays.
        if (slot_confirm != SlotConfirm::None) {
            draw_slot_confirm(ren, scene, ui_strings, ren.width(), ren.height(),
                              scene.ui_scale, slot_confirm, confirm_slot, confirm_choice);
        }
        if (mode == RunMode::Backlog)
            draw_backlog_overlay(ren, scene, ui_strings, backlog, backlog_cursor,
                                 ren.width(), ren.height(), scene.ui_scale);
        // Transition overlay: a black plate whose opacity is (1 - mp_alpha).
        // Fades the title screen in on entry and out before start/quit. Also
        // covers the fade-out triggered from the pause menu (mp_leaving while
        // mode is still Pause).
        if ((mp_leaving || mode == RunMode::MainPage ||
             mode == RunMode::Settings || mode == RunMode::LoadSlots) &&
            mp_alpha < 0.999f) {
            ren.draw_rect(0.0f, 0.0f,
                          static_cast<float>(ren.width()),
                          static_cast<float>(ren.height()),
                          Color::rgba(0.0f, 0.0f, 0.0f, 1.0f - mp_alpha));
        }
        // Update background animation timers.
        {
            const float ba_dt = 1.0f / 60.0f;
            if (scene.bg_anim.pan_active) {
                scene.bg_anim.pan_timer += ba_dt;
                const float t = std::min(scene.bg_anim.pan_timer / scene.bg_anim.pan_duration, 1.0f);
                // Smoothstep interpolation for natural motion.
                const float s = t * t * (3.0f - 2.0f * t);
                scene.bg_anim.pan_x = scene.bg_anim.pan_target_x * s;
                if (t >= 1.0f) {
                    scene.bg_anim.pan_x = scene.bg_anim.pan_target_x;
                    scene.bg_anim.pan_y = scene.bg_anim.pan_target_y;
                    scene.bg_anim.pan_active = false;
                }
            }
            if (scene.bg_anim.zoom_active) {
                scene.bg_anim.zoom_timer += ba_dt;
                const float t = std::min(scene.bg_anim.zoom_timer / scene.bg_anim.zoom_duration, 1.0f);
                const float s = t * t * (3.0f - 2.0f * t);
                scene.bg_anim.zoom_scale = 1.0f + (scene.bg_anim.zoom_target - 1.0f) * s;
                if (t >= 1.0f) {
                    scene.bg_anim.zoom_scale = scene.bg_anim.zoom_target;
                    scene.bg_anim.zoom_active = false;
                }
            }
        }
        // Phase G3: transient toast (quick-save / quick-load feedback),
        // drawn above everything, fading out over the last half second.
        if (scene.toast_timer > 0.0f) {
            scene.toast_timer -= 1.0f / 60.0f;
            if (scene.toast_timer <= 0.0f) {
                scene.toast_text.clear();
            } else if (!scene.toast_text.empty() &&
                       scene.font != sunset::kInvalidFont) {
                const float a = (scene.toast_timer < 0.5f)
                                    ? scene.toast_timer * 2.0f : 1.0f;
                const float tp = 26.0f * scene.ui_scale;
                const float tw = ren.text_width(
                    scene.font, scene.toast_text.c_str(), tp);
                ren.draw_text(scene.font, scene.toast_text.c_str(),
                              (static_cast<float>(ren.width()) - tw) / 2.0f,
                              static_cast<float>(ren.height()) * 0.86f, tp,
                              Color::rgba(1.0f, 1.0f, 1.0f, a));
            }
        }
        // ---- FPS sampling + debug HUD (--debug / F3) --------------------
        {
            const auto now_t = std::chrono::steady_clock::now();
            const double frame_ms = std::chrono::duration<double, std::milli>(
                now_t - prev_frame_t).count();
            if (frame_ms > 0.0) ema_fps = static_cast<float>(ema_fps * 0.9 + (1000.0 / frame_ms) * 0.1);
            prev_frame_t = now_t;
            // P2: drive the per-frame BGM volume modulation with the real frame
            // delta (duck / transition sync / fade-out sweep).
            update_audio_modulation(app.audio(), scene, script,
                                     static_cast<float>(frame_ms) / 1000.0f,
                                     !opt.no_audio);
        }
        if (hud_visible) {
            const char* mode_name = "?";
            switch (mode) {
                case RunMode::MainPage:  mode_name = "MainPage";  break;
                case RunMode::Story:     mode_name = "Story";     break;
                case RunMode::Settings:  mode_name = "Settings";  break;
                case RunMode::LoadSlots: mode_name = "LoadSlots"; break;
                case RunMode::Pause:     mode_name = "Pause";     break;
                case RunMode::SaveSlots: mode_name = "SaveSlots"; break;
                case RunMode::Backlog:   mode_name = "Backlog";   break;
                case RunMode::CG:        mode_name = "CG";        break;
                case RunMode::Music:     mode_name = "Music";     break;
                case RunMode::Voice:     mode_name = "Voice";     break;
            }
            draw_debug_hud(ren, scene, script, opt, mode_name, ema_fps);
        }
        ren.end_frame();
        // Frame rate limiter: when vsync is off, sleep to cap FPS and avoid
        // burning 100% CPU.  The cap is set in Options (default 60 for --novsync,
        // overridable via --fps N; 0 = unlimited).
        if (opt.fps_cap > 0) {
            const auto now = std::chrono::steady_clock::now();
            const auto elapsed = std::chrono::duration<double, std::milli>(
                now - last_frame_end).count();
            const double target_ms = 1000.0 / opt.fps_cap;
            if (elapsed < target_ms) {
                const int sleep_ms = static_cast<int>(target_ms - elapsed);
                if (sleep_ms > 0) Sleep(static_cast<DWORD>(sleep_ms));
            }
            last_frame_end = std::chrono::steady_clock::now();
        }
        // Phase G3.1: after the frame is presented, if a save was confirmed
        // this frame, capture it as the slot thumbnail. The back buffer holds
        // the just-presented CLEAN scene (the SaveSlots overlay was skipped
        // above for this one frame), so the shot matches what the player saw
        // when they saved — like Ren'Py's screenshot saves.
        if (scene.save_pending_slot > 0) {
            const int slot = scene.save_pending_slot;
            scene.save_pending_slot = 0;
            std::vector<std::uint8_t> px;
            if (ren.capture_frame(px)) {
                if (sunset::save_slot_thumbnail(project_root, slot, px.data(),
                                                ren.width(), ren.height())) {
                    spdlog::info("[Runtime] wrote thumbnail for slot {}", slot);
                } else {
                    spdlog::warn("[Runtime] failed to write thumbnail for slot {}", slot);
                }
            }
            scene.thumb_tex.erase(slot);  // evict the stale cached texture
        }
        ++frames;
        mp_clock += 1.0f / 60.0f;

        // Screenshot mode: auto-advance the script so later frames show later
        // dialogue/menu states. Also auto-skips OP/ED videos.
        // Skipped while paused (the pause menu verifies the overlay itself —
        // the story behind it stays frozen).
        if (!opt.shot_path.empty() && mode == RunMode::Story) {
            if (scene.video_playing) {
                // Auto-skip the video after a few frames.
                if (frames > 10) {
                    sunset::video::close_video();
                    scene.video_playing = false;
                    if (scene.video_tex != sunset::kInvalidTexture) {
                        ren.release_texture(scene.video_tex);
                        scene.video_tex = sunset::kInvalidTexture;
                    }
                    script.set_video_ended();
                }
            } else if (frames % 20 == 0 && script.interaction_waiting() &&
                !script.fade_active()) {
                if (script.menu_active()) {
                    const int n = static_cast<int>(script.menu_choices().size());
                    script.set_menu_cursor((frames / 20) % (n > 0 ? n : 1));
                    script.advance(script.menu_cursor());
                } else {
                    script.advance();
                }
            }
        }
        // Screenshot capture + exit runs in EVERY mode (so --pause can verify
        // the overlay; the story auto-advance above stays Story-only).
        if (!opt.shot_path.empty() && frames >= opt.frames) {
                std::vector<std::uint8_t> px;
                if (ren.capture_frame(px)) {
                    // --- Text visibility verification (log-only; no PNG inspection needed) ---
                    // Only meaningful on the story screen (dialogue band at the
                    // bottom). On the main page there is no dialogue, so skip it.
                    if (mode == RunMode::Story) {
                        const int VW = ren.width(), VH = ren.height();
                        long long white_band = 0, white_total = 0;
                        const int y0 = VH * 5 / 8;  // bottom ~3/8 of screen = dialogue band
                        for (int y = 0; y < VH; ++y) {
                            const auto* row = px.data() + static_cast<size_t>(y) * VW * 4;
                            for (int x = 0; x < VW; ++x) {
                                const std::uint8_t* p = row + x * 4;
                                if (p[0] > 200 && p[1] > 200 && p[2] > 200) {
                                    ++white_total;
                                    if (y >= y0) ++white_band;
                                }
                            }
                        }
                        spdlog::info("[Verify] near-white dialogue-band pixels: {} (image total {}) -> text {}",
                                     white_band, white_total,
                                     white_band > 200 ? "VISIBLE" : "MISSING");
                    }
                    // argv paths arrive in the system code page (GBK on this
                    // machine); route through fs::path so the native wide path is
                    // correct (utf8_to_wide would mis-decode the Chinese dir).
                    const std::wstring wpath = fs::path(opt.shot_path).wstring();
                    if (sunset_runtime::save_png_rgba(wpath, ren.width(), ren.height(), px)) {
                        spdlog::info("screenshot saved: {} ({}x{}, frame {})",
                                     opt.shot_path, ren.width(), ren.height(), frames);
                    } else {
                        spdlog::error("failed to write screenshot {}", opt.shot_path);
                    }
                } else {
                    spdlog::error("capture_frame failed");
                }
                PostMessageW(app.window().native_handle(), WM_CLOSE, 0, 0);
                break;
            }
    }
    // Phase G2: persist the player's read flags on exit (skip-mode state).
    save_read_flags(project_root, script.read_steps());
    app.shutdown();
    // Embedded Python (python310.dll) can wedge CRT cleanup on process exit;
    // bypass it deliberately — all engine resources are already released.
    ExitProcess(0);
    return 0;
    }  // close while loop
}  // close if-else chain
}  // close main