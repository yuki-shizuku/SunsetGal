// ui_strings.h — project-customizable, multi-language UI text.
//
// Every user-facing string the runtime draws (pause menu, settings, load/save
// slot pickers, their titles and hints) is looked up through UiStrings. The
// built-in defaults below ship in two languages — Chinese (zh, the classic
// look) and English (en). A project overrides or extends them through the
// "ui_strings" object in sg_project.json.
//
// Two JSON shapes are accepted:
//
//   flat (single-language, applied to the default language "zh"):
//   {
//     "ui_strings": {
//       "pause.title":   "PAUSED",
//       "pause.hint":    ""                // empty string = draw nothing
//     }
//   }
//
//   nested (per-locale tables; unknown locales are simply added):
//   {
//     "ui_strings": {
//       "zh": { "pause.title": "暂停" },
//       "en": { "pause.title": "Paused" }
//     }
//   }
//
// The active language is chosen at runtime (Settings overlay, persisted in
// save/settings.json) via set_lang(). get() resolves from the active locale
// and falls back to the default locale ("zh") when a key is missing, so a
// partial translation still renders. An explicitly empty override is honored
// (it clears the default text). Unknown keys in the JSON are ignored; unknown
// keys at runtime return "".
//
// Slot labels support {slot} / {step} / {time} placeholders:
//   "load.slot_format": "Slot {slot}  [step {step}]  {time}"
//
// Header-only + namespaced so the unit tests can exercise it exactly like
// ui_geometry.h (drawing code and hit-tests share the same source of truth).

#pragma once

#include <string>
#include <unordered_map>
#include <vector>

namespace sunset_runtime {

class UiStrings {
public:
    // Builds the table pre-filled with every built-in default (zh + en).
    static UiStrings with_defaults();

    // Applies a "ui_strings" JSON object from sg_project.json. Accepts both
    // the flat shape (applied to the default language; unknown keys ignored)
    // and the nested shape ({ "zh": {...}, "en": {...} }) where each locale
    // table is applied separately — unknown locales are added, so a partial
    // translation declares only the keys it overrides. Empty values clear text.
    void apply_json(const std::string& obj_body);

    // Applies a flat string-table object to a specific locale. Unknown keys
    // are ignored (flat mode); empty values clear text. `allow_new` enables
    // partial locales declared through the nested shape to insert keys into a
    // freshly-created table (e.g. { "fr": { "pause.title": "Pause FR" } }).
    void apply_json_locale(const std::string& locale, const std::string& obj_body,
                           bool allow_new = false);

    // Selects the active language. No-op if the locale is not loaded.
    void set_lang(const std::string& locale);
    const std::string& current_lang() const { return lang_; }

    // Friendly display name (endonym) for a locale: zh -> 中文, en -> English.
    // Unknown locales fall back to the raw code.
    std::string lang_display(const std::string& locale) const;
    std::string current_lang_display() const { return lang_display(lang_); }

    // All locales currently loaded (built-in zh/en plus any author additions).
    std::vector<std::string> available_langs() const;

    // Effective text for `key` (never null; "" for unknown keys / missing in
    // both the active and default locales).
    const std::string& get(const char* key) const;

    // Formats a slot label, replacing {slot}/{step}/{time} placeholders.
    std::string slot_label(const char* key, int slot,
                           const std::string& step,
                           const std::string& tm) const;

    // Formats an empty-slot label, replacing the {slot} placeholder only.
    std::string empty_slot_label(const char* key, int slot) const;

private:
    void parse_nested(const std::string& obj_body);

    std::string default_lang_ = "zh";
    std::string lang_         = "zh";
    // locale -> (key -> value)
    std::unordered_map<std::string, std::unordered_map<std::string, std::string>> langs_;
};

// ---------------------------------------------------------------------------

namespace detail {
struct UiStringDef {
    const char* key;
    const char* value;
};
// Keys are "section.name". Keep sorted for readability; order is irrelevant.
inline constexpr UiStringDef kUiStringDefaults[] = {
    // Settings overlay (title screen).
    {"settings.title",            "\u8bbe\u7f6e"},                    // 设置
    {"settings.language",         "\u8bed\u8a00"},                    // 语言
    {"settings.master_volume",    "\u4e3b\u97f3\u91cf"},              // 主音量
    {"settings.percent",          "%"},
    {"settings.text_speed",       "\u6587\u5b57\u901f\u5ea6"},        // 文字速度
    {"settings.cps",              " cps"},
    {"settings.text_speed_default", "\u9ed8\u8ba4"},                  // 默认
    {"settings.font_scale",       "\u5b57\u4f53\u7f29\u653e"},        // 字体缩放
    {"settings.scale_suffix",     "x"},
    {"settings.skip_mode",        "\u5feb\u8fdb\u6a21\u5f0f"},        // 快进模式
    {"settings.skip_mode_read",   "\u5df2\u8bfb\u53ea\u8df3"},        // 已读只跳
    {"settings.skip_mode_all",    "\u5168\u90e8\u8df3\u8fc7"},        // 全部跳过
    {"settings.fullscreen",       "\u5168\u5c4f"},                    // 全屏
    {"settings.fullscreen_on",    "\u5f00"},                          // 开
    {"settings.fullscreen_off",   "\u5173"},                          // 关
    {"settings.vignette",   "\u6697\u89d2"},                          // 暗角
    {"settings.sepia",      "\u68d5\u8910"},                         // 棕褐
    {"settings.scanlines",  "\u626b\u63cf\u7ebf"},                   // 扫描线
    {"settings.hue",        "\u8272\u76f8\u65cb\u8f6c"},             // 色相旋转
    {"settings.grayscale",  "\u7070\u5ea6"},                         // 灰度
    {"settings.invert",     "\u53cd\u8272"},                         // 反色
    {"settings.hint",             "\u2191\u2193 \u9009\u62e9   \u62d6\u62fd/\u2190\u2192 \u8c03\u6574   \u76f4\u63a5\u8f93\u5165\u6570\u5b57   Esc \u8fd4\u56de"},  // controls hint

    // Load-slot picker (title screen > 读取存档).
    {"load.title",                "\u8bfb\u53d6\u5b58\u6863"},        // 读取存档
    {"load.slot_format",          "\u69fd {slot}  [\u6b65 {step}]  {time}"},  // 槽 {slot}  [步 {step}]  {time}
    {"load.slot_empty",           "\u69fd {slot}  (\u7a7a)"},         // 槽 {slot}  (空)
    {"load.hint",                 ""},

    // Pause menu (Story mode + ESC).
    {"pause.title",               "\u6682\u505c"},                    // 暂停
    {"pause.continue",            "\u7ee7\u7eed\u6e38\u620f"},        // 继续游戏
    {"pause.save",                "\u4fdd\u5b58\u6e38\u620f"},        // 保存游戏
    {"pause.load",                "\u8bfb\u53d6\u5b58\u6863"},        // 读取存档
    {"pause.settings",            "\u8bbe\u7f6e"},                    // 设置
    {"pause.mainmenu",            "\u8fd4\u56de\u4e3b\u83dc\u5355"},  // 返回主菜单
    {"pause.quit",                "\u9000\u51fa\u6e38\u620f"},        // 退出游戏
    {"pause.hint",                ""},

    // Transient toast (quick-save / quick-load feedback, Phase G3).
    {"toast.quick_save",          "\u5df2\u4fdd\u5b58"},              // 已保存
    {"toast.quick_load",          "\u5df2\u8bfb\u53d6"},              // 已读取
    {"toast.no_slot",             "\u65e0\u5feb\u901f\u5b58\u6863"},  // 无快速存档
    {"toast.deleted",             "\u5df2\u5220\u9664"},              // 已删除
    {"toast.cannot_save",        "\u8bf7\u5148\u5f00\u59cb\u6e38\u620f\u518d\u4fdd\u5b58"},  // 请先开始游戏再存档

    // P2: slot delete / overwrite confirmation dialog.
    {"save.confirm_overwrite",    "\u8986\u76d6\u5b58\u6863 \u69fd {slot} \uff1f"},   // 覆盖存档 槽 {slot}？
    {"load.confirm_delete",       "\u5220\u9664\u5b58\u6863 \u69fd {slot} \uff1f"},   // 删除存档 槽 {slot}？
    {"confirm.yes",               "\u786e\u5b9a"},                  // 确定
    {"confirm.no",                "\u53d6\u6d88"},                  // 取消

    // Save-slot picker (pause menu > 保存游戏).
    {"save.title",                "\u4fdd\u5b58\u6e38\u620f"},        // 保存游戏
    {"save.slot_format",          "\u69fd {slot}  [\u6b65 {step}]  {time}"},
    {"save.slot_empty",           "\u69fd {slot}  (\u7a7a)"},
    {"save.hint",                 ""},

    // Dialogue history (Phase G2 player freedom, keys.history default H).
    {"history.title",             "\u5386\u53f2\u8bb0\u5f55"},        // 历史记录
    {"history.empty",             "\u6682\u65e0\u5386\u53f2"},        // 暂无历史
    {"history.hint",              ""},
};

// English mirror of the above (built-in second language). Placeholders
// {slot}/{step}/{time} are intentionally identical to the zh table so
// slot_label() works in any language.
inline constexpr UiStringDef kUiStringEn[] = {
    {"settings.title",            "Settings"},
    {"settings.language",         "Language"},
    {"settings.master_volume",    "Master Volume"},
    {"settings.percent",          "%"},
    {"settings.text_speed",       "Text Speed"},
    {"settings.cps",              " cps"},
    {"settings.text_speed_default", "Default"},
    {"settings.font_scale",       "Font Scale"},
    {"settings.scale_suffix",     "x"},
    {"settings.skip_mode",        "Skip Mode"},
    {"settings.skip_mode_read",   "Read Only"},
    {"settings.skip_mode_all",    "Skip All"},
    {"settings.fullscreen",       "Fullscreen"},
    {"settings.fullscreen_on",    "On"},
    {"settings.fullscreen_off",    "Off"},
    {"settings.vignette",   "Vignette"},
    {"settings.sepia",      "Sepia"},
    {"settings.scanlines",  "Scanlines"},
    {"settings.hue",        "Hue Rotate"},
    {"settings.grayscale",  "Grayscale"},
    {"settings.invert",     "Invert"},
    {"settings.hint",             "\u2191\u2193 select   drag/\u2190\u2192 adjust   type number   Esc back"},

    {"load.title",                "Load Game"},
    {"load.slot_format",          "Slot {slot}  [step {step}]  {time}"},
    {"load.slot_empty",           "Slot {slot}  (empty)"},
    {"load.hint",                 ""},

    {"pause.title",               "Paused"},
    {"pause.continue",            "Resume"},
    {"pause.save",                "Save Game"},
    {"pause.load",                "Load Game"},
    {"pause.settings",            "Settings"},
    {"pause.mainmenu",            "Main Menu"},
    {"pause.quit",                "Quit"},
    {"pause.hint",                ""},

    {"toast.quick_save",          "Saved"},
    {"toast.quick_load",          "Loaded"},
    {"toast.no_slot",             "No Quick Save"},
    {"toast.deleted",             "Deleted"},
    {"toast.cannot_save",        "Start the game before saving"},

    {"save.confirm_overwrite",    "Overwrite Slot {slot}?"},
    {"load.confirm_delete",       "Delete Slot {slot}?"},
    {"confirm.yes",               "Confirm"},
    {"confirm.no",                "Cancel"},

    {"save.title",                "Save Game"},
    {"save.slot_format",          "Slot {slot}  [step {step}]  {time}"},
    {"save.slot_empty",           "Slot {slot}  (empty)"},
    {"save.hint",                 ""},

    {"history.title",             "History"},
    {"history.empty",             "No History"},
    {"history.hint",              ""},
};
}  // namespace detail

inline UiStrings UiStrings::with_defaults() {
    UiStrings u;
    for (const auto& d : detail::kUiStringDefaults) u.langs_["zh"][d.key] = d.value;
    for (const auto& d : detail::kUiStringEn)      u.langs_["en"][d.key] = d.value;
    return u;
}

inline const std::string& UiStrings::get(const char* key) const {
    static const std::string kEmpty;
    const auto lit = langs_.find(lang_);
    if (lit != langs_.end()) {
        const auto it = lit->second.find(key);
        if (it != lit->second.end()) return it->second;
    }
    const auto dit = langs_.find(default_lang_);
    if (dit != langs_.end()) {
        const auto it = dit->second.find(key);
        if (it != dit->second.end()) return it->second;
    }
    return kEmpty;
}

inline void UiStrings::set_lang(const std::string& locale) {
    if (langs_.count(locale)) lang_ = locale;
}

inline std::vector<std::string> UiStrings::available_langs() const {
    std::vector<std::string> v;
    v.reserve(langs_.size());
    for (const auto& kv : langs_) v.push_back(kv.first);
    return v;
}

inline std::string UiStrings::lang_display(const std::string& locale) const {
    static const std::unordered_map<std::string, std::string> kNames = {
        {"zh", "\u4e2d\u6587"},  // 中文
        {"en", "English"},
    };
    const auto it = kNames.find(locale);
    if (it != kNames.end()) return it->second;
    return locale;  // unknown locale -> raw code
}

// Flat string-table parser: scans "key": "value" pairs (string values only;
// non-string values like true/42/arrays are skipped so a later pair's key is
// never mistaken for this value). Applies only known keys; empty values clear.
inline void UiStrings::apply_json_locale(const std::string& locale,
                                         const std::string& s,
                                         bool allow_new) {
    auto& m = langs_[locale];
    const size_t n = s.size();
    size_t i = 0;
    while (i < n) {
        i = s.find('"', i);
        if (i == std::string::npos) break;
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
        size_t vq = colon + 1;
        while (vq < n && (s[vq] == ' ' || s[vq] == '\t')) ++vq;
        if (vq >= n || s[vq] != '"') { i = colon + 1; continue; }
        i = vq + 1;
        std::string val;
        for (; i < n; ++i) {
            if (s[i] == '\\') { if (i + 1 < n) val += s[i + 1]; ++i; continue; }
            if (s[i] == '"') break;
            val += s[i];
        }
        const auto it = m.find(key);
        if (it != m.end()) it->second = val;              // known keys only
        else if (allow_new) m.emplace(key, val);          // partial locales add keys
        ++i;
    }
}

inline void UiStrings::parse_nested(const std::string& s) {
    const size_t n = s.size();
    size_t i = s.find('{');
    if (i == std::string::npos) return;
    ++i;  // skip outer '{'
    while (i < n) {
        while (i < n && (s[i] == ' ' || s[i] == '\t' || s[i] == '\n' ||
                         s[i] == '\r' || s[i] == ',')) ++i;
        if (i < n && s[i] == '}') break;
        if (i >= n || s[i] != '"') { ++i; continue; }
        std::string loc;
        ++i;
        for (; i < n; ++i) {
            if (s[i] == '\\') { if (i + 1 < n) loc += s[i + 1]; ++i; continue; }
            if (s[i] == '"') break;
            loc += s[i];
        }
        const size_t colon = s.find(':', i);
        if (colon == std::string::npos) break;
        size_t v = colon + 1;
        while (v < n && (s[v] == ' ' || s[v] == '\t' || s[v] == '\n' ||
                         s[v] == '\r')) ++v;
        if (v < n && s[v] == '{') {
            int depth = 0;
            size_t end = v;
            for (; end < n; ++end) {
                if (s[end] == '{') ++depth;
                else if (s[end] == '}') { --depth; if (depth == 0) break; }
            }
            apply_json_locale(loc, s.substr(v, end - v + 1), true);
            i = end + 1;
        } else {
            // Skip a non-object value (not part of our schema).
            i = v;
            while (i < n && s[i] != ',' && s[i] != '}') ++i;
        }
    }
}

inline void UiStrings::apply_json(const std::string& s) {
    const size_t n = s.size();
    const size_t i = s.find('{');
    if (i == std::string::npos) return;
    const size_t k = s.find('"', i);
    if (k == std::string::npos) return;
    const size_t colon = s.find(':', k);
    if (colon == std::string::npos) return;
    size_t v = colon + 1;
    while (v < n && (s[v] == ' ' || s[v] == '\t' || s[v] == '\n' ||
                     s[v] == '\r')) ++v;
    if (v < n && s[v] == '{') parse_nested(s);
    else                       apply_json_locale(default_lang_, s);
}

inline std::string UiStrings::slot_label(const char* key, int slot,
                                         const std::string& step,
                                         const std::string& tm) const {
    std::string s = get(key);
    const auto replace = [&](const std::string& ph, const std::string& to) {
        size_t p = 0;
        while ((p = s.find(ph, p)) != std::string::npos) {
            s.replace(p, ph.size(), to);
            p += to.size();
        }
    };
    replace("{slot}", std::to_string(slot));
    replace("{step}", step);
    replace("{time}", tm);
    return s;
}

inline std::string UiStrings::empty_slot_label(const char* key, int slot) const {
    std::string s = get(key);
    size_t p = 0;
    const std::string ph = "{slot}";
    const std::string to = std::to_string(slot);
    while ((p = s.find(ph, p)) != std::string::npos) {
        s.replace(p, ph.size(), to);
        p += to.size();
    }
    return s;
}

}  // namespace sunset_runtime
