#pragma once

#include <cstddef>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace sunset {

// Phase 4: archive writer used by the CLI `build` command. Produces the
// "SGVK" container (version 1) with a file-name directory and XOR-encrypted
// data section.
struct VpkFileEntry {
    std::string            name;
    std::vector<std::byte> data;
};

bool vpk_write(const std::string& archive_path,
               const std::vector<VpkFileEntry>& files);

// Custom encrypted .vpk archive + loose-fs mount point.
class ResourceArchive {
public:
    ResourceArchive();
    ~ResourceArchive();

    ResourceArchive(const ResourceArchive&) = delete;
    ResourceArchive& operator=(const ResourceArchive&) = delete;

    // Open an encrypted .vpk file. Mutually exclusive with set_root().
    bool open(const std::string& archive_path);

    // Treat a directory as the resource root (dev / loose mode).
    void set_root(const std::string& root_dir);

    void close();

    // Read a file into memory. Returns empty optional on miss.
    std::optional<std::vector<std::byte>>
    read(const std::string& virtual_path) const;

    bool has(const std::string& virtual_path) const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace sunset
