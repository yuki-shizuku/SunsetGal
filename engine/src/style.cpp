// style.cpp — parser for the cosmetic CSS-subset (see style.h).
//
// No external dependencies beyond the standard library + the engine's
// renderer.h (for VisualFilters / Color). Manual scanning (no regex) keeps the
// parser dependency-free and trivially unit-testable.

#include "sunset/style.h"

#include <cctype>
#include <cstdlib>

namespace sunset {

namespace {

std::string trim(const std::string& s) {
    size_t a = 0, b = s.size();
    while (a < b && std::isspace(static_cast<unsigned char>(s[a]))) ++a;
    while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) --b;
    return s.substr(a, b - a);
}

int hex1(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return 0;
}

bool parse_color(const std::string& s, Color& out) {
    std::string t = trim(s);
    if (t.empty()) return false;
    if (t[0] == '#') {
        std::string h = t.substr(1);
        if (h.size() == 3) {
            out = Color::rgb((hex1(h[0]) * 17) / 255.0f,
                             (hex1(h[1]) * 17) / 255.0f,
                             (hex1(h[2]) * 17) / 255.0f);
            return true;
        }
        if (h.size() == 6) {
            out = Color::rgb((hex1(h[0]) * 16 + hex1(h[1])) / 255.0f,
                             (hex1(h[2]) * 16 + hex1(h[3])) / 255.0f,
                             (hex1(h[4]) * 16 + hex1(h[5])) / 255.0f);
            return true;
        }
        return false;
    }
    // rgb(...) / rgba(...)
    if (t.compare(0, 3, "rgb") == 0) {
        const size_t p = t.find('(');
        const size_t q = t.find(')');
        if (p == std::string::npos || q == std::string::npos) return false;
        const std::string inner = t.substr(p + 1, q - p - 1);
        float comp[4] = {255.0f, 255.0f, 255.0f, 255.0f};
        int n = 0;
        size_t i = 0;
        while (i < inner.size() && n < 4) {
            while (i < inner.size() &&
                   (inner[i] == ',' || std::isspace(static_cast<unsigned char>(inner[i]))))
                ++i;
            if (i >= inner.size()) break;
            const size_t j = inner.find(',', i);
            const std::string num = trim(inner.substr(i, (j == std::string::npos ? inner.size() : j) - i));
            if (num.empty()) break;
            comp[n++] = static_cast<float>(std::strtod(num.c_str(), nullptr));
            if (j == std::string::npos) break;
            i = j + 1;
        }
        if (n < 3) return false;
        auto cl = [](float v) { return (std::max)(0.0f, (std::min)(255.0f, v)); };
        const float a = (n >= 4) ? (std::max)(0.0f, (std::min)(1.0f, comp[3] / 255.0f)) : 1.0f;
        out = Color::rgba(cl(comp[0]) / 255.0f, cl(comp[1]) / 255.0f,
                          cl(comp[2]) / 255.0f, a);
        return true;
    }
    return false;
}

// Parse "name(value)" filter functions out of a `filter:` declaration and fold
// them into `vf`. Unknown function names are ignored; values are clamped to the
// documented ranges.
void parse_filter_list(const std::string& s, VisualFilters& vf) {
    const size_t n = s.size();
    size_t i = 0;
    const auto cl = [](float v, float lo, float hi) { return (std::max)(lo, (std::min)(hi, v)); };
    while (i < n) {
        while (i < n && !std::isalpha(static_cast<unsigned char>(s[i])) && s[i] != '_') ++i;
        if (i >= n) break;
        const size_t a = i;
        while (i < n && (std::isalnum(static_cast<unsigned char>(s[i])) || s[i] == '_' || s[i] == '-')) ++i;
        const std::string name = s.substr(a, i - a);
        while (i < n && s[i] != '(' && s[i] != ';' && s[i] != '}') ++i;
        if (i >= n || s[i] != '(') continue;
        ++i;  // past '('
        const size_t b = i;
        while (i < n && s[i] != ')') ++i;
        const std::string val = trim(s.substr(b, i - b));
        if (i < n) ++i;  // past ')'
        const float v = static_cast<float>(std::strtod(val.c_str(), nullptr));
        if      (name == "brightness") vf.brightness = cl(v, 0.0f, 2.0f);
        else if (name == "contrast")   vf.contrast   = cl(v, 0.0f, 2.0f);
        else if (name == "saturate")   vf.saturate   = cl(v, 0.0f, 2.0f);
        else if (name == "sepia")      vf.sepia      = cl(v, 0.0f, 1.0f);
        else if (name == "vignette")   vf.vignette   = cl(v, 0.0f, 1.0f);
        else if (name == "scanlines")  vf.scanlines  = cl(v, 0.0f, 1.0f);
        else if (name == "hue-rotate" || name == "hue_rotate" || name == "hue")
                                            vf.hue   = cl(v, 0.0f, 360.0f);
        else if (name == "grayscale")  vf.grayscale  = cl(v, 0.0f, 1.0f);
        else if (name == "invert")     vf.invert     = cl(v, 0.0f, 1.0f);
        // unknown function -> ignored
    }
}

bool is_art_selector(const std::string& lower) {
    return lower == "background" || lower == "sprites";
}

bool is_dialogue_selector(const std::string& lower) {
    return lower == "ui.dialogue" || lower == "ui .dialogue" ||
           lower == ".dialogue" || lower.ends_with("dialogue");
}

}  // namespace

StyleSheet StyleSheet::parse(const std::string& text, std::string* out_error) {
    StyleSheet sheet;
    if (out_error) out_error->clear();

    // Strip /* ... */ comments (best-effort; a trailing unterminated comment
    // just eats the rest of the file).
    std::string src = text;
    size_t pos = 0;
    while ((pos = src.find("/*", pos)) != std::string::npos) {
        const size_t end = src.find("*/", pos + 2);
        if (end == std::string::npos) { src.erase(pos); break; }
        src.erase(pos, end - pos + 2);
    }

    const size_t N = src.size();
    size_t i = 0;
    while (i < N) {
        const size_t open = src.find('{', i);
        if (open == std::string::npos) break;
        const size_t close = src.find('}', open);
        if (close == std::string::npos) break;
        const std::string selectors = trim(src.substr(i, open - i));
        const std::string body = src.substr(open + 1, close - open - 1);

        // A selector group may list several comma-separated selectors; each
        // gets the same body, so later groups simply re-apply (last wins).
        size_t c = 0;
        while (c <= selectors.size()) {
            const size_t comma = selectors.find(',', c);
            const std::string raw_sel = (comma == std::string::npos)
                                            ? selectors.substr(c)
                                            : selectors.substr(c, comma - c);
            const std::string sel = trim(raw_sel);
            std::string lower = sel;
            for (auto& ch : lower) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
            const bool art = is_art_selector(lower);
            const bool dlg = is_dialogue_selector(lower);

            // Parse the declarations ("prop: value;").
            size_t d = 0;
            while (d < body.size()) {
                const size_t semi = body.find(';', d);
                const std::string decl = trim(body.substr(d, semi - d));
                d = (semi == std::string::npos) ? body.size() : semi + 1;
                if (decl.empty()) continue;
                const size_t colon = decl.find(':');
                if (colon == std::string::npos) continue;
                const std::string prop = trim(decl.substr(0, colon));
                const std::string value = trim(decl.substr(colon + 1));
                if (prop.empty() || value.empty()) continue;

                if (art && prop == "filter") {
                    parse_filter_list(value, sheet.bg_filters_);
                } else if (dlg) {
                    if (prop == "color") {
                        if (parse_color(value, sheet.dialogue_.text)) sheet.dialogue_.text_set = true;
                    } else if (prop == "box-bg" || prop == "box-background" || prop == "box_bg") {
                        if (parse_color(value, sheet.dialogue_.box_bg)) sheet.dialogue_.box_bg_set = true;
                    } else if (prop == "box-border" || prop == "box_border") {
                        if (parse_color(value, sheet.dialogue_.box_border)) sheet.dialogue_.box_border_set = true;
                    }
                }
                // unknown selector/property -> ignored
            }

            if (comma == std::string::npos) break;
            c = comma + 1;
        }
        i = close + 1;
    }
    return sheet;
}

}  // namespace sunset
