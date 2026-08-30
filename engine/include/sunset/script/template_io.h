#pragma once
// template_io.h — Phase: scene templates for multi-music / multi-scene /
// multi-character stories. A "template" is a small scene snapshot that can be
// applied instantly (set background + show several characters + pick a BGM
// track) or saved from the current engine scene. Five on-disk formats are
// supported: JSON, plain TXT, an unconventional CFG dialect, a structured
// binary blob, and an XOR+CRC encrypted blob (reusing vpk's obfuscation scheme).
//
// The engine is the single source of truth for the "current scene" (Impl::bg,
// Impl::chars_, active BGM path), so save_template() simply serializes that
// state — no runtime involvement required.

#include <cstdint>
#include <string>
#include <vector>

namespace sunset {

// One character slot in a template.
struct TemplateChar {
    std::string name;   // slot name (multi-character: distinct names render at once)
    std::string path;   // sprite image path (empty = slot not shown)
    float x = 0.5f;     // 0..1 horizontal anchor (left..right)
    float y = 1.0f;     // 0..1 vertical anchor (bottom aligned)
    float scale = 1.0f; // size multiplier
};

// One BGM track in a template's music list (multi-music, single bus, crossfade).
struct TemplateMusic {
    std::string path;
    float volume = 1.0f;
};

struct TemplateData {
    std::string name;
    std::string background;
    std::vector<TemplateChar> characters;
    std::vector<TemplateMusic> music;
};

enum class TemplateFormat {
    Auto,       // sniff by extension / magic / content
    Json,       // {"name":..,"background":..,"characters":[..],"music":[..]}
    Txt,        // "KEY: value" line dialect (NAME/BG/CHAR/MUSIC)
    Cfg,        // unconventional ident(args) dialect, [SGTEMPLATE] marker
    Binary,     // "SGBI" little-endian structured blob
    Encrypted,  // "SGTP" XOR+CRC wrapper around the Binary blob
};

// Read a whole file as bytes (binary). Returns empty on failure.
std::vector<std::uint8_t> read_file_bytes(const std::string& path);
// Write a whole file as bytes (binary, truncate). Returns true on success.
bool write_file_bytes(const std::string& path, const std::vector<std::uint8_t>& bytes);

// Sniff the format from a path hint + the leading bytes.
TemplateFormat detect_template_format(const std::string& path,
                                       const std::vector<std::uint8_t>& head);

// Map a format name string ("auto"/"json"/"txt"/"cfg"/"binary"/"encrypted")
// to TemplateFormat. Unknown / "auto" -> Auto.
TemplateFormat parse_format_name(const std::string& fmt);

// Parse already-loaded bytes (plaintext; for Encrypted, call template_decrypt
// first) into TemplateData. `fmt` must be Json/Txt/Cfg/Binary (not Auto/Encrypted).
TemplateData parse_template(const std::vector<std::uint8_t>& bytes, TemplateFormat fmt);

// Serialize TemplateData to plaintext bytes (Json/Txt/Cfg/Binary).
std::vector<std::uint8_t> serialize_template(const TemplateData& tpl, TemplateFormat fmt);

// XOR+CRC envelope (round-trips). Plaintext is the Binary blob.
std::vector<std::uint8_t> template_encrypt(const std::vector<std::uint8_t>& plain);
std::vector<std::uint8_t> template_decrypt(const std::vector<std::uint8_t>& cipher);

}  // namespace sunset
