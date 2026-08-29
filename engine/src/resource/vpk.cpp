// vpk.cpp — Phase 4: custom encrypted resource archive ("SGVK").
//
// Format (version 1):
//   Header : magic "SGVK" | version u32 | flags u32 | file_count u32 | data_offset u64
//   Entries: per file — name_len u16 | name (UTF-8) | offset u64 | size u64 | crc32 u32
//   Data   : per file — XOR-encrypted bytes (key derived from byte position)
//
// ResourceArchive::open() loads only the directory; read() seeks lazily.

#include "sunset/resource/vpk.h"

#include <spdlog/spdlog.h>

#include <cstdint>
#include <cstring>
#include <fstream>

namespace sunset {

namespace {

constexpr std::uint32_t kMagic = 0x4B564753u;  // "SGVK"
constexpr std::uint32_t kMagicRpa = 0x50524753u;  // "SGRP" — SunsetGal .rpa art archive
constexpr std::uint32_t kVersion = 1;

// Position-dependent XOR key (cheap obfuscation, not real crypto).
std::uint8_t vpk_key(std::uint64_t pos) {
    return static_cast<std::uint8_t>((0x5A + pos * 31 + 7) & 0xFF);
}

std::uint32_t crc32(const std::uint8_t* data, std::size_t size) {
    static std::uint32_t table[256];
    static bool init = false;
    if (!init) {
        for (std::uint32_t i = 0; i < 256; ++i) {
            std::uint32_t c = i;
            for (int k = 0; k < 8; ++k) {
                c = (c & 1) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
            }
            table[i] = c;
        }
        init = true;
    }
    std::uint32_t c = 0xFFFFFFFFu;
    for (std::size_t i = 0; i < size; ++i) {
        c = table[(c ^ data[i]) & 0xFF] ^ (c >> 8);
    }
    return c ^ 0xFFFFFFFFu;
}

bool read_exact(std::ifstream& in, void* dst, std::size_t n) {
    in.read(static_cast<char*>(dst), static_cast<std::streamsize>(n));
    return in.gcount() == static_cast<std::streamsize>(n);
}

}  // namespace

// ---------------------------------------------------------------------------
// Writer (CLI `build`)
// ---------------------------------------------------------------------------
bool vpk_write(const std::string& archive_path,
               const std::vector<VpkFileEntry>& files) {
    std::ofstream out(archive_path, std::ios::binary | std::ios::trunc);
    if (!out) {
        spdlog::error("[Vpk] cannot open '{}' for writing", archive_path);
        return false;
    }

    std::uint64_t header_size = 24;
    for (const auto& f : files) {
        header_size += 2 + f.name.size() + 8 + 8 + 4;
    }
    const std::uint64_t data_offset = header_size;

    const auto put_u32 = [&](std::uint32_t v) {
        out.write(reinterpret_cast<const char*>(&v), 4);
    };
    const auto put_u64 = [&](std::uint64_t v) {
        out.write(reinterpret_cast<const char*>(&v), 8);
    };
    const auto put_u16 = [&](std::uint16_t v) {
        out.write(reinterpret_cast<const char*>(&v), 2);
    };

    // Header.
    put_u32(kMagic);
    put_u32(kVersion);
    put_u32(0);
    put_u32(static_cast<std::uint32_t>(files.size()));
    put_u64(data_offset);

    // Directory.
    std::uint64_t cur = data_offset;
    for (const auto& f : files) {
        const auto* raw = reinterpret_cast<const std::uint8_t*>(f.data.data());
        put_u16(static_cast<std::uint16_t>(f.name.size()));
        out.write(f.name.data(), static_cast<std::streamsize>(f.name.size()));
        put_u64(cur);
        put_u64(f.data.size());
        put_u32(crc32(raw, f.data.size()));
        cur += f.data.size();
    }

    // Encrypted data. Each file is XOR'd with a key derived from its own
    // absolute data position (a cursor that advances per file).
    std::uint64_t dpos = data_offset;
    for (const auto& f : files) {
        const auto* raw = reinterpret_cast<const std::uint8_t*>(f.data.data());
        for (std::size_t i = 0; i < f.data.size(); ++i) {
            const std::uint8_t b = static_cast<std::uint8_t>(
                raw[i] ^ vpk_key(dpos + i));
            out.put(static_cast<char>(b));
        }
        dpos += f.data.size();
    }

    spdlog::info("[Vpk] wrote '{}' ({} files, {} bytes payload)",
                 archive_path, files.size(), cur - data_offset);
    return true;
}

// ---------------------------------------------------------------------------
// ResourceArchive
// ---------------------------------------------------------------------------
struct ResourceArchive::Impl {
    struct Entry {
        std::string name;
        std::uint64_t offset = 0;
        std::uint64_t size = 0;
        std::uint32_t crc = 0;
    };
    std::string           root;         // loose-fs root
    std::string           archive_path; // .vpk file
    std::vector<Entry>    entries;
    std::uint64_t         data_offset = 0;
    bool                  use_archive = false;

    const Entry* find(const std::string& name) const {
        for (const auto& e : entries) {
            if (e.name == name) return &e;
        }
        return nullptr;
    }
};

ResourceArchive::ResourceArchive() = default;
ResourceArchive::~ResourceArchive() { close(); }

bool ResourceArchive::open(const std::string& archive_path) {
    impl_ = std::make_unique<Impl>();
    auto& d = *impl_;
    d.archive_path = archive_path;
    d.use_archive = true;

    std::ifstream in(archive_path, std::ios::binary);
    if (!in) {
        spdlog::warn("[Resource] cannot open archive '{}'", archive_path);
        return false;
    }
    std::uint32_t magic = 0, version = 0, flags = 0, count = 0;
    std::uint64_t data_offset = 0;
    if (!read_exact(in, &magic, 4) || !read_exact(in, &version, 4) ||
        !read_exact(in, &flags, 4) || !read_exact(in, &count, 4) ||
        !read_exact(in, &data_offset, 8)) {
        spdlog::warn("[Resource] truncated archive header '{}'", archive_path);
        return false;
    }
    if ((magic != kMagic && magic != kMagicRpa) || version != kVersion) {
        spdlog::warn("[Resource] unsupported archive '{}' (magic={:08X} v={})",
                     archive_path, magic, version);
        return false;
    }
    d.data_offset = data_offset;
    d.entries.reserve(count);
    for (std::uint32_t i = 0; i < count; ++i) {
        std::uint16_t name_len = 0;
        if (!read_exact(in, &name_len, 2)) return false;
        std::string name(name_len, '\0');
        if (name_len > 0 && !read_exact(in, name.data(), name_len)) return false;
        Impl::Entry e;
        e.name = std::move(name);
        if (!read_exact(in, &e.offset, 8) || !read_exact(in, &e.size, 8) ||
            !read_exact(in, &e.crc, 4)) {
            return false;
        }
        d.entries.push_back(std::move(e));
    }
    spdlog::info("[Resource] opened '{}' ({} entries)", archive_path, count);
    return true;
}

void ResourceArchive::set_root(const std::string& root_dir) {
    impl_ = std::make_unique<Impl>();
    impl_->root = root_dir;
    impl_->use_archive = false;
    spdlog::info("[Resource] set_root (loose): {}", root_dir);
}

void ResourceArchive::close() {
    if (impl_) impl_.reset();
}

std::optional<std::vector<std::byte>>
ResourceArchive::read(const std::string& virtual_path) const {
    if (!impl_) return std::nullopt;
    const auto& d = *impl_;

    if (d.use_archive) {
        const Impl::Entry* e = d.find(virtual_path);
        if (!e) return std::nullopt;
        std::ifstream in(d.archive_path, std::ios::binary);
        if (!in) return std::nullopt;
        // Directory offsets are absolute positions in the file (the first
        // entry starts exactly at data_offset), so no extra offset is added.
        in.seekg(static_cast<std::streamoff>(e->offset));
        std::vector<std::byte> out(e->size);
        if (!read_exact(in, out.data(), out.size())) return std::nullopt;
        // Decrypt in place with the same absolute-position key as the writer.
        for (std::size_t i = 0; i < out.size(); ++i) {
            out[i] = std::byte(
                static_cast<std::uint8_t>(out[i]) ^
                vpk_key(e->offset + i));
        }
        return out;
    }

    // Loose mode.
    const std::string full = d.root.empty() ? virtual_path
                                            : d.root + "/" + virtual_path;
    std::ifstream in(full, std::ios::binary);
    if (!in) return std::nullopt;
    in.seekg(0, std::ios::end);
    const auto len = in.tellg();
    if (len <= 0) return std::nullopt;
    in.seekg(0, std::ios::beg);
    std::vector<std::byte> out(static_cast<std::size_t>(len));
    if (!read_exact(in, out.data(), out.size())) return std::nullopt;
    return out;
}

bool ResourceArchive::has(const std::string& virtual_path) const {
    if (!impl_) return false;
    const auto& d = *impl_;
    if (d.use_archive) return d.find(virtual_path) != nullptr;
    const std::string full = d.root.empty() ? virtual_path
                                            : d.root + "/" + virtual_path;
    std::ifstream in(full, std::ios::binary);
    return in.good();
}

}  // namespace sunset
