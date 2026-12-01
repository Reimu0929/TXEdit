#pragma once

#include <filesystem>
#include <optional>
#include <string>
#include <sys/stat.h>

namespace fs = std::filesystem;
constexpr size_t document_limit = 16 * 1024 * 1024;

struct FileVersion {
    struct stat info{};
    bool exists = false;
    bool operator==(const FileVersion& other) const;
};

struct Snapshot {
    fs::path path;
    std::string text;
    size_t cursor = 0;
    size_t top = 0;
    size_t horizontal = 0;
    unsigned long long document_id = 0;
    unsigned long long generation = 0;
    FileVersion version;
};

FileVersion file_version(const fs::path& path);
std::string read_text(const fs::path& path);
FileVersion save_document(const Snapshot& snapshot);
void save_recovery(const fs::path& destination, const Snapshot& snapshot);
std::optional<Snapshot> load_recovery(const fs::path& path);
