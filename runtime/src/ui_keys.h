// ui_keys.h — project-customizable key bindings.
//
// Every core interaction key the runtime handles (advance dialogue, cancel,
// menu navigation, slot-page flipping, quick-save) is looked up through
// KeyBindings. The built-in defaults match the classic layout; a project
// overrides any binding through the "keys" object in sg_project.json:
//
//   {
//     "keys": {
//       "advance":      ["Enter", "Space"],   // string or array of key names
//       "advance_click": true,                // mouse-left also advances
//       "cancel":        "Esc",
//       "up":            "Up",   "down":  "Down",
//       "left":          "Left", "right": "Right",
//       "page_prev":     "PageUp", "page_next": "PageDown",
//       "quick_save":    "F5",   "quick_load": "",
//       "delete_slot":   "Delete",                    // P2: delete a save slot
//       "skip":          "Tab",  "skip_hold": "Ctrl",   // player skip mode
//       "history":       "H",                          // dialogue backlog
//       "fullscreen":    "F11"                         // player fullscreen toggle
//     }
//   }
//
// The fullscreen toggle (default F11) lets the player switch between windowed
// and borderless fullscreen at any time. The author disables it by setting the
// binding to an empty string ("fullscreen": "") — exactly like unbinding any
// other slot. The *initial* fullscreen state is a separate, author-only knob:
// the "window.fullscreen" boolean in sg_project.json (see application.h).
//
// Recognized key names (case-insensitive):
//   Enter/Return, Space, Esc/Escape, Tab, Backspace, Delete, Insert,
//   Home, End, PageUp, PageDown, Up/Down/Left/Right,
//   Ctrl, Shift, Alt, F1..F12, A..Z, 0..9.
// Unknown names are ignored (the binding keeps its current/default value);
// an empty string unbinds that slot. `advance` accepts up to 3 keys; only
// the first valid key of the other single bindings is used.
//
// Header-only + namespaced so the unit tests can exercise it exactly like
// ui_strings.h / ui_geometry.h.

#pragma once

#include <windows.h>

#include <array>
#include <string>
#include <vector>

namespace sunset_runtime {

class KeyBindings {
public:
    // Defaults: Enter/Space advance, Esc cancels, arrows navigate, PageUp/
    // PageDown flip slot pages, F5 quick-saves, mouse-left advances.
    static KeyBindings with_defaults() { return KeyBindings{}; }

    // Applies an object BODY like `{ "advance": [...], "cancel": "Esc", ... }`
    // (the exact string returned by json_object_value()). Only known keys are
    // updated; empty/unrecognized values are ignored.
    void apply_json(const std::string& obj_body);

    // VK code for the advance slots (0 = unbound).
    std::array<int, 3> advance{ VK_RETURN, VK_SPACE, 0 };
    bool  advance_click = true;  // left mouse button also advances/confirms
    int   cancel      = VK_ESCAPE;
    int   up          = VK_UP;
    int   down        = VK_DOWN;
    int   left        = VK_LEFT;
    int   right       = VK_RIGHT;
    int   page_prev   = VK_PRIOR;
    int   page_next   = VK_NEXT;
    int   quick_save  = VK_F5;
    int   quick_load  = 0;  // unbound by default
    // P2: delete a save slot from the Load/Save picker (default Delete).
    int   del_slot    = VK_DELETE;
    // Player freedom (Phase G2): `skip` toggles skip mode (default Tab);
    // `skip_hold` is the hold-to-skip key, probed with GetAsyncKeyState each
    // frame (default Ctrl). `history` opens the dialogue backlog (default H).
    int   skip        = VK_TAB;
    int   skip_hold   = VK_CONTROL;
    // Auto mode toggle (default 'A'). When auto mode is on, dialogue advances
    // automatically after a short delay once the line is fully streamed in.
    int   auto_toggle  = 'A';
    int   history     = 'H';
    // Player fullscreen toggle (default F11). Set to 0 (e.g. "fullscreen": "")
    // to disable the runtime toggle entirely; the author can still force an
    // initial fullscreen state via "window.fullscreen" in sg_project.json.
    int   fullscreen  = VK_F11;
};

// Parses a key name (case-insensitive) to a virtual-key code; 0 if unknown.
inline int parse_key_name(const std::string& name) {
    std::string n;
    n.reserve(name.size());
    for (char c : name) n += static_cast<char>(
        (c >= 'A' && c <= 'Z') ? (c - 'A' + 'a') : c);
    if (n == "enter" || n == "return") return VK_RETURN;
    if (n == "space")   return VK_SPACE;
    if (n == "esc" || n == "escape") return VK_ESCAPE;
    if (n == "tab")     return VK_TAB;
    if (n == "backspace") return VK_BACK;
    if (n == "delete")  return VK_DELETE;
    if (n == "insert")  return VK_INSERT;
    if (n == "home")    return VK_HOME;
    if (n == "end")     return VK_END;
    if (n == "pageup")  return VK_PRIOR;
    if (n == "pagedown") return VK_NEXT;
    if (n == "up")      return VK_UP;
    if (n == "down")    return VK_DOWN;
    if (n == "left")    return VK_LEFT;
    if (n == "right")   return VK_RIGHT;
    if (n == "ctrl")    return VK_CONTROL;
    if (n == "shift")   return VK_SHIFT;
    if (n == "alt")     return VK_MENU;
    if (n.size() == 2 && n[0] == 'f' && n[1] >= '1' && n[1] <= '9')
        return VK_F1 + (n[1] - '1');
    if (n.size() == 3 && n[0] == 'f' && n[1] == '1' && n[2] >= '0' && n[2] <= '2')
        return VK_F1 + 9 + (n[2] - '0');
    if (n.size() == 1) {
        const char c = n[0];
        if (c >= 'a' && c <= 'z') return 'A' + (c - 'a');
        if (c >= '0' && c <= '9') return c;
    }
    return 0;
}

inline void KeyBindings::apply_json(const std::string& s) {
    size_t i = 0;
    const size_t n = s.size();
    while (i < n) {
        i = s.find('"', i);
        if (i == std::string::npos) break;
        // --- key ---
        ++i;
        std::string key;
        for (; i < n; ++i) {
            if (s[i] == '\\') { if (i + 1 < n) key += s[i + 1]; ++i; continue; }
            if (s[i] == '"') break;
            key += s[i];
        }
        if (i >= n) break;
        const size_t colon = s.find(':', i);
        if (colon == std::string::npos) break;

        // advance_click is a boolean (quoted or bare).
        if (key == "advance_click") {
            size_t j = colon + 1;
            while (j < n && (s[j] == ' ' || s[j] == '\t' ||
                             s[j] == '\r' || s[j] == '\n')) ++j;
            if (j < n && s[j] == '"') ++j;  // optional surrounding quotes
            if (s.compare(j, 4, "true") == 0) advance_click = true;
            else if (s.compare(j, 5, "false") == 0) advance_click = false;
            i = colon + 1;
            continue;
        }

        // Collect the value: a quoted string or an array of quoted strings.
        size_t v = colon + 1;
        while (v < n && (s[v] == ' ' || s[v] == '\t' ||
                         s[v] == '\r' || s[v] == '\n')) ++v;
        std::vector<std::string> vals;
        if (v < n && s[v] == '[') {
            size_t j = v + 1;
            while (j < n && s[j] != ']') {
                if (s[j] == '"') {
                    ++j;
                    std::string el;
                    for (; j < n; ++j) {
                        if (s[j] == '\\') { if (j + 1 < n) el += s[j + 1]; ++j; continue; }
                        if (s[j] == '"') break;
                        el += s[j];
                    }
                    vals.push_back(el);  // empty elements are meaningful (unbind)
                }
                ++j;
            }
            i = j + 1;  // skip ']'
        } else if (v < n && s[v] == '"') {
            ++v;
            std::string val;
            for (; v < n; ++v) {
                if (s[v] == '\\') { if (v + 1 < n) val += s[v + 1]; ++v; continue; }
                if (s[v] == '"') break;
                val += s[v];
            }
            vals.push_back(val);  // empty string = unbind that slot
            i = v + 1;
        } else {
            i = colon + 1;  // non-string value (number etc.) — skip
            continue;
        }

        auto first_valid = [&](int& dst) {
            for (const auto& e : vals) {
                const int vk = parse_key_name(e);
                if (vk != 0) { dst = vk; return; }
            }
            // An explicitly-empty string unbinds the slot.
            if (vals.size() == 1 && vals[0].empty()) dst = 0;
        };

        if (key == "advance") {
            advance = {0, 0, 0};
            size_t k = 0;
            for (const auto& e : vals) {
                const int vk = parse_key_name(e);
                if (vk != 0 && k < advance.size()) advance[k++] = vk;
            }
        } else if (key == "cancel")      first_valid(cancel);
        else if (key == "up")            first_valid(up);
        else if (key == "down")          first_valid(down);
        else if (key == "left")          first_valid(left);
        else if (key == "right")         first_valid(right);
        else if (key == "page_prev")     first_valid(page_prev);
        else if (key == "page_next")     first_valid(page_next);
        else if (key == "quick_save")    first_valid(quick_save);
        else if (key == "quick_load")    first_valid(quick_load);
        else if (key == "delete_slot")   first_valid(del_slot);
        else if (key == "skip")          first_valid(skip);
        else if (key == "skip_hold")     first_valid(skip_hold);
        else if (key == "auto")          first_valid(auto_toggle);
        else if (key == "history")       first_valid(history);
        else if (key == "fullscreen")    first_valid(fullscreen);
        // Unknown key: ignore.
    }
}

}  // namespace sunset_runtime
