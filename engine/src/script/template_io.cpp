// template_io.cpp — Phase: scene template I/O for 5 on-disk formats.
// See template_io.h for the data model and format overview.

#include "sunset/script/template_io.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include <spdlog/spdlog.h>

namespace {
std::string trim_copy(const std::string& s) {
    std::size_t a = 0, b = s.size();
    while (a < b && std::isspace(static_cast<unsigned char>(s[a]))) ++a;
    while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) --b;
    return s.substr(a, b - a);
}
}  // namespace

namespace sunset {

// ---------------------------------------------------------------------------
// File helpers
// ---------------------------------------------------------------------------
std::vector<std::uint8_t> read_file_bytes(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return {};
    return std::vector<std::uint8_t>((std::istreambuf_iterator<char>(in)),
                                     std::istreambuf_iterator<char>());
}

bool write_file_bytes(const std::string& path, const std::vector<std::uint8_t>& bytes) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out) return false;
    out.write(reinterpret_cast<const char*>(bytes.data()),
              static_cast<std::streamsize>(bytes.size()));
    return static_cast<bool>(out);
}

// ---------------------------------------------------------------------------
// CRC32 (identical polynomial to vpk.cpp) + position-dependent XOR key
// ---------------------------------------------------------------------------
static std::uint32_t tpl_crc32(const std::uint8_t* data, std::size_t size) {
    static std::uint32_t table[256];
    static bool init = false;
    if (!init) {
        for (std::uint32_t i = 0; i < 256; ++i) {
            std::uint32_t c = i;
            for (int k = 0; k < 8; ++k)
                c = (c & 1) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
            table[i] = c;
        }
        init = true;
    }
    std::uint32_t c = 0xFFFFFFFFu;
    for (std::size_t i = 0; i < size; ++i)
        c = table[(c ^ data[i]) & 0xFF] ^ (c >> 8);
    return c ^ 0xFFFFFFFFu;
}

static std::uint8_t tpl_key(std::uint64_t pos) {
    return static_cast<std::uint8_t>((0x5A + pos * 31 + 7) & 0xFF);
}

// ---------------------------------------------------------------------------
// Format detection
// ---------------------------------------------------------------------------
TemplateFormat detect_template_format(const std::string& path,
                                       const std::vector<std::uint8_t>& head) {
    const auto starts = [&](const char* magic, std::size_t n) {
        return head.size() >= n && std::memcmp(head.data(), magic, n) == 0;
    };
    if (starts("SGTP", 4)) return TemplateFormat::Encrypted;
    if (starts("SGBI", 4)) return TemplateFormat::Binary;

    // Peek at the path extension first (cheap, author-intended).
    const std::string ext = [&] {
        const std::size_t d = path.find_last_of('.');
        if (d == std::string::npos) return std::string();
        return path.substr(d + 1);
    }();
    if (ext == "json") return TemplateFormat::Json;
    if (ext == "txt")  return TemplateFormat::Txt;
    if (ext == "cfg")  return TemplateFormat::Cfg;
    if (ext == "bin")  return TemplateFormat::Binary;
    if (ext == "xor" || ext == "sgtp") return TemplateFormat::Encrypted;

    // Fall back to content sniffing.
    std::string s(reinterpret_cast<const char*>(head.data()), head.size());
    // Trim leading whitespace.
    std::size_t p = s.find_first_not_of(" \t\r\n");
    if (p != std::string::npos && s[p] == '{') return TemplateFormat::Json;
    if (s.find("[SGTEMPLATE]") != std::string::npos) return TemplateFormat::Cfg;
    if (s.find('(') != std::string::npos && s.find(')') != std::string::npos)
        return TemplateFormat::Cfg;
    return TemplateFormat::Txt;
}

TemplateFormat parse_format_name(const std::string& fmt) {
    if (fmt == "json")      return TemplateFormat::Json;
    if (fmt == "txt")       return TemplateFormat::Txt;
    if (fmt == "cfg")       return TemplateFormat::Cfg;
    if (fmt == "binary")    return TemplateFormat::Binary;
    if (fmt == "encrypted" || fmt == "xor") return TemplateFormat::Encrypted;
    return TemplateFormat::Auto;
}

// ---------------------------------------------------------------------------
// Tiny JSON reader (object / array / string / number / bool / null)
// ---------------------------------------------------------------------------
namespace json {
struct Reader {
    const std::string s;
    std::size_t i = 0;
    explicit Reader(std::string txt) : s(std::move(txt)) {}

    void ws() { while (i < s.size() && std::isspace(static_cast<unsigned char>(s[i]))) ++i; }

    bool parse_string(std::string& out) {
        ws();
        if (i >= s.size() || s[i] != '"') return false;
        ++i;
        out.clear();
        while (i < s.size() && s[i] != '"') {
            char c = s[i++];
            if (c == '\\' && i < s.size()) {
                char e = s[i++];
                switch (e) {
                    case '"': out += '"'; break;
                    case '\\': out += '\\'; break;
                    case '/': out += '/'; break;
                    case 'n': out += '\n'; break;
                    case 't': out += '\t'; break;
                    case 'r': out += '\r'; break;
                    case 'b': out += '\b'; break;
                    case 'f': out += '\f'; break;
                    case 'u': {
                        // Minimal: copy the 4 hex digits verbatim (BMP only).
                        if (i + 4 <= s.size()) { out += "\\u"; out.append(s, i, 4); i += 4; }
                        break;
                    }
                    default: out += e; break;
                }
            } else {
                out += c;
            }
        }
        if (i >= s.size()) return false;
        ++i;  // closing quote
        return true;
    }

    bool parse_number(float& out) {
        ws();
        std::size_t start = i;
        if (i < s.size() && (s[i] == '-' || s[i] == '+')) ++i;
        while (i < s.size() &&
               (std::isdigit(static_cast<unsigned char>(s[i])) || s[i] == '.' ||
                s[i] == 'e' || s[i] == 'E' || s[i] == '-' || s[i] == '+'))
            ++i;
        if (i == start) return false;
        out = static_cast<float>(std::atof(s.substr(start, i - start).c_str()));
        return true;
    }

    // Parse a "key": value pair; returns false on EOF.
    bool next_field(std::string& key) {
        ws();
        if (i >= s.size() || s[i] == '}') return false;
        if (s[i] == ',') { ++i; ws(); }
        if (!parse_string(key)) return false;
        ws();
        if (i >= s.size() || s[i] != ':') return false;
        ++i;  // ':'
        return true;
    }

    bool parse_char(TemplateChar& c) {
        ws();
        if (i >= s.size() || s[i] != '{') return false;
        ++i;
        std::string k;
        while (next_field(k)) {
            if (k == "name") parse_string(c.name);
            else if (k == "path") parse_string(c.path);
            else if (k == "x") parse_number(c.x);
            else if (k == "y") parse_number(c.y);
            else if (k == "scale") parse_number(c.scale);
            else skip_value();
        }
        ws();
        if (i < s.size() && s[i] == '}') ++i;
        return true;
    }

    bool parse_music(TemplateMusic& m) {
        ws();
        if (i >= s.size()) return false;
        if (s[i] == '{') {
            ++i;
            std::string k;
            while (next_field(k)) {
                if (k == "path") parse_string(m.path);
                else if (k == "volume") parse_number(m.volume);
                else skip_value();
            }
            ws();
            if (i < s.size() && s[i] == '}') ++i;
        } else if (s[i] == '"') {
            parse_string(m.path);
        } else {
            return false;
        }
        return true;
    }

    void skip_value() {
        ws();
        if (i >= s.size()) return;
        char c = s[i];
        if (c == '"') { std::string tmp; parse_string(tmp); }
        else if (c == '{') { ++i; std::string k; while (next_field(k)) skip_value(); ws(); if (i < s.size() && s[i] == '}') ++i; }
        else if (c == '[') { ++i; ws(); while (i < s.size() && s[i] != ']') { skip_value(); ws(); if (i < s.size() && s[i] == ',') ++i; ws(); } if (i < s.size()) ++i; }
        else if (c == 't' || c == 'f' || c == 'n') { while (i < s.size() && s[i] != ',' && s[i] != '}' && s[i] != ']') ++i; }
        else { float tmp; parse_number(tmp); }
    }
};
}  // namespace json

static TemplateData parse_json(const std::vector<std::uint8_t>& bytes) {
    TemplateData tpl;
    json::Reader r(std::string(reinterpret_cast<const char*>(bytes.data()), bytes.size()));
    r.ws();
    if (r.i >= r.s.size() || r.s[r.i] != '{') return tpl;
    ++r.i;
    std::string k;
    while (r.next_field(k)) {
        if (k == "name") r.parse_string(tpl.name);
        else if (k == "background") r.parse_string(tpl.background);
        else if (k == "characters") {
            r.ws();
            if (r.i < r.s.size() && r.s[r.i] == '[') {
                ++r.i;
                r.ws();
                while (r.i < r.s.size() && r.s[r.i] != ']') {
                    TemplateChar c;
                    if (r.parse_char(c)) tpl.characters.push_back(c);
                    r.ws();
                    if (r.i < r.s.size() && r.s[r.i] == ',') ++r.i;
                    r.ws();
                }
                if (r.i < r.s.size() && r.s[r.i] == ']') ++r.i;
            } else {
                r.skip_value();
            }
        } else if (k == "music") {
            r.ws();
            if (r.i < r.s.size() && r.s[r.i] == '[') {
                ++r.i;
                r.ws();
                while (r.i < r.s.size() && r.s[r.i] != ']') {
                    TemplateMusic m;
                    if (r.parse_music(m)) tpl.music.push_back(m);
                    r.ws();
                    if (r.i < r.s.size() && r.s[r.i] == ',') ++r.i;
                    r.ws();
                }
                if (r.i < r.s.size() && r.s[r.i] == ']') ++r.i;
            } else {
                r.skip_value();
            }
        } else {
            r.skip_value();
        }
    }
    return tpl;
}

// ---------------------------------------------------------------------------
// TXT (KEY: value) + CFG (ident(args)) parsers
// ---------------------------------------------------------------------------
static TemplateData parse_txt(const std::vector<std::uint8_t>& bytes) {
    TemplateData tpl;
    std::istringstream in(std::string(reinterpret_cast<const char*>(bytes.data()), bytes.size()));
    std::string line;
    while (std::getline(in, line)) {
        // strip comments / trailing whitespace.
        const std::size_t hash = line.find('#');
        if (hash != std::string::npos) line = line.substr(0, hash);
        const std::size_t colon = line.find(':');
        if (colon == std::string::npos) continue;
        const std::string key = trim_copy(line.substr(0, colon));
        const std::string val = trim_copy(line.substr(colon + 1));
        if (key == "NAME") tpl.name = val;
        else if (key == "BG") tpl.background = val;
        else if (key == "CHAR") {
            std::istringstream v(val);
            TemplateChar c;
            v >> c.name >> c.path >> c.x >> c.y >> c.scale;
            tpl.characters.push_back(c);
        } else if (key == "MUSIC") {
            std::istringstream v(val);
            TemplateMusic m;
            v >> m.path >> m.volume;
            if (m.volume == 0.0f) m.volume = 1.0f;
            tpl.music.push_back(m);
        }
    }
    return tpl;
}

// Parse "ident(arg1,arg2,...)" — returns ident and the comma-split args.
static bool parse_call(const std::string& line, std::string& ident, std::vector<std::string>& args) {
    const std::size_t lp = line.find('(');
    const std::size_t rp = line.find(')');
    if (lp == std::string::npos || rp == std::string::npos || rp < lp) return false;
    ident = trim_copy(line.substr(0, lp));
    const std::string inner = line.substr(lp + 1, rp - lp - 1);
    std::istringstream iss(inner);
    std::string tok;
    while (std::getline(iss, tok, ',')) args.push_back(trim_copy(tok));
    return true;
}

static TemplateData parse_cfg(const std::vector<std::uint8_t>& bytes) {
    TemplateData tpl;
    std::istringstream in(std::string(reinterpret_cast<const char*>(bytes.data()), bytes.size()));
    std::string line;
    while (std::getline(in, line)) {
        const std::size_t hash = line.find('#');
        if (hash != std::string::npos) line = line.substr(0, hash);
        std::string ident;
        std::vector<std::string> args;
        if (!parse_call(line, ident, args)) continue;
        if (ident == "name" && !args.empty()) tpl.name = args[0];
        else if (ident == "bg" && !args.empty()) tpl.background = args[0];
        else if (ident == "char" && args.size() >= 1) {
            TemplateChar c;
            c.name = args[0];
            if (args.size() >= 2) c.path = args[1];
            if (args.size() >= 5) {
                c.x = static_cast<float>(std::atof(args[2].c_str()));
                c.y = static_cast<float>(std::atof(args[3].c_str()));
                c.scale = static_cast<float>(std::atof(args[4].c_str()));
            }
            tpl.characters.push_back(c);
        } else if (ident == "music" && args.size() >= 1) {
            TemplateMusic m;
            m.path = args[0];
            if (args.size() >= 2) m.volume = static_cast<float>(std::atof(args[1].c_str()));
            if (m.volume == 0.0f) m.volume = 1.0f;
            tpl.music.push_back(m);
        }
    }
    return tpl;
}

// ---------------------------------------------------------------------------
// Binary (SGBI) + Encrypted (SGTP) — little-endian structured blob
// ---------------------------------------------------------------------------
static void put_u16(std::vector<std::uint8_t>& b, std::uint16_t v) {
    b.push_back(static_cast<std::uint8_t>(v & 0xFF));
    b.push_back(static_cast<std::uint8_t>((v >> 8) & 0xFF));
}
static void put_u32(std::vector<std::uint8_t>& b, std::uint32_t v) {
    for (int i = 0; i < 4; ++i) b.push_back(static_cast<std::uint8_t>((v >> (8 * i)) & 0xFF));
}
static void put_f32(std::vector<std::uint8_t>& b, float v) {
    std::uint32_t bits;
    std::memcpy(&bits, &v, sizeof(bits));
    put_u32(b, bits);
}
static void put_str(std::vector<std::uint8_t>& b, const std::string& s) {
    put_u16(b, static_cast<std::uint16_t>(s.size()));
    b.insert(b.end(), s.begin(), s.end());
}

static std::vector<std::uint8_t> serialize_binary(const TemplateData& tpl) {
    std::vector<std::uint8_t> b;
    b.push_back('S'); b.push_back('G'); b.push_back('B'); b.push_back('I');  // magic
    put_u32(b, 1);  // version
    put_str(b, tpl.name);
    put_str(b, tpl.background);
    put_u32(b, static_cast<std::uint32_t>(tpl.characters.size()));
    for (const auto& c : tpl.characters) {
        put_str(b, c.name);
        put_str(b, c.path);
        put_f32(b, c.x); put_f32(b, c.y); put_f32(b, c.scale);
    }
    put_u32(b, static_cast<std::uint32_t>(tpl.music.size()));
    for (const auto& m : tpl.music) {
        put_str(b, m.path);
        put_f32(b, m.volume);
    }
    return b;
}

static bool get_u16(const std::uint8_t* p, std::uint16_t& v) {
    v = static_cast<std::uint16_t>(p[0] | (p[1] << 8)); return true;
}
static bool get_u32(const std::uint8_t* p, std::uint32_t& v) {
    v = 0; for (int i = 0; i < 4; ++i) v |= static_cast<std::uint32_t>(p[i]) << (8 * i); return true;
}
static bool get_f32(const std::uint8_t* p, float& v) {
    std::uint32_t bits = 0; for (int i = 0; i < 4; ++i) bits |= static_cast<std::uint32_t>(p[i]) << (8 * i);
    std::memcpy(&v, &bits, sizeof(v)); return true;
}

static TemplateData parse_binary(const std::vector<std::uint8_t>& bytes) {
    TemplateData tpl;
    const std::size_t n = bytes.size();
    if (n < 8 || bytes[0] != 'S' || bytes[1] != 'G' || bytes[2] != 'B' || bytes[3] != 'I')
        return tpl;
    std::size_t i = 4;
    std::uint32_t version = 0;
    if (i + 4 <= n) { get_u32(&bytes[i], version); i += 4; }
    auto read_str = [&](std::string& out) -> bool {
        if (i + 2 > n) return false;
        std::uint16_t len = 0; get_u16(&bytes[i], len); i += 2;
        if (i + len > n) return false;
        out.assign(reinterpret_cast<const char*>(&bytes[i]), len); i += len;
        return true;
    };
    if (!read_str(tpl.name)) return tpl;
    if (!read_str(tpl.background)) return tpl;
    std::uint32_t nchar = 0;
    if (i + 4 <= n) { get_u32(&bytes[i], nchar); i += 4; }
    for (std::uint32_t k = 0; k < nchar && i + 2 <= n; ++k) {
        TemplateChar c;
        if (!read_str(c.name)) break;
        if (!read_str(c.path)) break;
        if (i + 12 <= n) {
            get_f32(&bytes[i], c.x); i += 4;
            get_f32(&bytes[i], c.y); i += 4;
            get_f32(&bytes[i], c.scale); i += 4;
        }
        tpl.characters.push_back(c);
    }
    std::uint32_t nmusic = 0;
    if (i + 4 <= n) { get_u32(&bytes[i], nmusic); i += 4; }
    for (std::uint32_t k = 0; k < nmusic && i + 2 <= n; ++k) {
        TemplateMusic m;
        if (!read_str(m.path)) break;
        if (i + 4 <= n) { get_f32(&bytes[i], m.volume); i += 4; }
        tpl.music.push_back(m);
    }
    return tpl;
}

// ---------------------------------------------------------------------------
// Encrypted envelope (SGTP = XOR+CRC wrapper around the SGBI blob)
// ---------------------------------------------------------------------------
std::vector<std::uint8_t> template_encrypt(const std::vector<std::uint8_t>& plain) {
    std::vector<std::uint8_t> out;
    out.push_back('S'); out.push_back('G'); out.push_back('T'); out.push_back('P');  // magic
    put_u32(out, 1);  // version
    const std::uint32_t crc = tpl_crc32(plain.data(), plain.size());
    put_u32(out, crc);
    out.insert(out.end(), plain.begin(), plain.end());
    for (std::size_t i = 0; i < out.size() - 12; ++i)
        out[12 + i] ^= tpl_key(static_cast<std::uint64_t>(i));
    return out;
}

std::vector<std::uint8_t> template_decrypt(const std::vector<std::uint8_t>& cipher) {
    std::vector<std::uint8_t> out;
    if (cipher.size() < 12 || cipher[0] != 'S' || cipher[1] != 'G' ||
        cipher[2] != 'T' || cipher[3] != 'P')
        return out;
    std::size_t payload = cipher.size() - 12;
    out.resize(payload);
    for (std::size_t i = 0; i < payload; ++i)
        out[i] = cipher[12 + i] ^ tpl_key(static_cast<std::uint64_t>(i));
    const std::uint32_t crc = tpl_crc32(out.data(), out.size());
    std::uint32_t stored = 0;
    get_u32(&cipher[8], stored);
    if (crc != stored)
        spdlog::warn("[Template] CRC mismatch on decrypt (stored={:08X} calc={:08X})", stored, crc);
    return out;
}

// ---------------------------------------------------------------------------
// Text serializers
// ---------------------------------------------------------------------------
static std::string json_escape(const std::string& s) {
    std::string out = "\"";
    for (char c : s) {
        switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n"; break;
            case '\t': out += "\\t"; break;
            case '\r': out += "\\r"; break;
            default: out += c; break;
        }
    }
    out += "\"";
    return out;
}

static std::vector<std::uint8_t> serialize_json(const TemplateData& tpl) {
    std::ostringstream o;
    o << "{\n";
    o << "  \"name\": " << json_escape(tpl.name) << ",\n";
    o << "  \"background\": " << json_escape(tpl.background) << ",\n";
    o << "  \"characters\": [\n";
    for (std::size_t i = 0; i < tpl.characters.size(); ++i) {
        const auto& c = tpl.characters[i];
        o << "    {\"name\": " << json_escape(c.name)
          << ", \"path\": " << json_escape(c.path)
          << ", \"x\": " << c.x << ", \"y\": " << c.y << ", \"scale\": " << c.scale << "}";
        o << (i + 1 < tpl.characters.size() ? ",\n" : "\n");
    }
    o << "  ],\n";
    o << "  \"music\": [\n";
    for (std::size_t i = 0; i < tpl.music.size(); ++i) {
        const auto& m = tpl.music[i];
        o << "    {\"path\": " << json_escape(m.path) << ", \"volume\": " << m.volume << "}";
        o << (i + 1 < tpl.music.size() ? ",\n" : "\n");
    }
    o << "  ]\n";
    o << "}\n";
    const std::string s = o.str();
    return std::vector<std::uint8_t>(s.begin(), s.end());
}

static std::vector<std::uint8_t> serialize_txt(const TemplateData& tpl) {
    std::ostringstream o;
    o << "NAME: " << tpl.name << "\n";
    o << "BG: " << tpl.background << "\n";
    for (const auto& c : tpl.characters)
        o << "CHAR: " << c.name << " " << c.path << " " << c.x << " " << c.y << " " << c.scale << "\n";
    for (const auto& m : tpl.music)
        o << "MUSIC: " << m.path << " " << m.volume << "\n";
    const std::string s = o.str();
    return std::vector<std::uint8_t>(s.begin(), s.end());
}

static std::vector<std::uint8_t> serialize_cfg(const TemplateData& tpl) {
    std::ostringstream o;
    o << "[SGTEMPLATE]\n";
    o << "name(" << tpl.name << ")\n";
    o << "bg(" << tpl.background << ")\n";
    for (const auto& c : tpl.characters)
        o << "char(" << c.name << "," << c.path << "," << c.x << "," << c.y << "," << c.scale << ")\n";
    for (const auto& m : tpl.music)
        o << "music(" << m.path << "," << m.volume << ")\n";
    const std::string s = o.str();
    return std::vector<std::uint8_t>(s.begin(), s.end());
}

// ---------------------------------------------------------------------------
// Public parse / serialize dispatch
// ---------------------------------------------------------------------------
TemplateData parse_template(const std::vector<std::uint8_t>& bytes, TemplateFormat fmt) {
    switch (fmt) {
        case TemplateFormat::Json:      return parse_json(bytes);
        case TemplateFormat::Txt:       return parse_txt(bytes);
        case TemplateFormat::Cfg:       return parse_cfg(bytes);
        case TemplateFormat::Binary:    return parse_binary(bytes);
        default:                        return TemplateData{};
    }
}

std::vector<std::uint8_t> serialize_template(const TemplateData& tpl, TemplateFormat fmt) {
    switch (fmt) {
        case TemplateFormat::Json:   return serialize_json(tpl);
        case TemplateFormat::Txt:    return serialize_txt(tpl);
        case TemplateFormat::Cfg:    return serialize_cfg(tpl);
        case TemplateFormat::Binary: return serialize_binary(tpl);
        default:                     return serialize_json(tpl);
    }
}

}  // namespace sunset
