#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace snapbox {

struct ChunkRef {
    std::string id;
    std::uint64_t size = 0;
};

enum class EntryType { Directory, File, Symlink };

struct Entry {
    EntryType type = EntryType::File;
    std::string path;  // relative to the snapshot root, UTF-8, '/' separated
    unsigned mode = 0;
    std::int64_t mtime_ns = 0;  // files only
    std::uint64_t size = 0;     // files only
    std::vector<ChunkRef> chunks;
    std::string target;  // symlinks only
};

struct Snapshot {
    std::string id;
    std::string root;
    std::int64_t time = 0;  // seconds since 1970, UTC
    std::vector<Entry> entries;

    std::uint64_t total_size() const;
    std::size_t file_count() const;
};

std::string serialize(const Snapshot& snapshot);

// Throws std::runtime_error if the text was changed or cut short, or if it
// holds a path that would escape the restore folder.
Snapshot parse_snapshot(const std::string& text);

bool is_safe_path(const std::string& path);

}  // namespace snapbox
