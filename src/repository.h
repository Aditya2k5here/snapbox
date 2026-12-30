#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

#include "snapshot.h"

namespace snapbox {

namespace fs = std::filesystem;

// Layout on disk:
//   snapbox.txt      marks the folder as a repository
//   objects/ab/...   chunks, named by the SHA-256 of their content
//   snapshots/<id>   one text file per backup
//   tmp/             files that are still being written
class Repository {
public:
    static void create(const fs::path& root);
    explicit Repository(const fs::path& root);

    const fs::path& root() const { return root_; }

    // Returns true if the chunk was new, false if it was already stored.
    bool put_chunk(const std::string& id, const unsigned char* data, std::size_t size);
    // Throws if the chunk is missing or its content does not match its id.
    std::vector<unsigned char> get_chunk(const ChunkRef& ref) const;
    bool has_chunk(const ChunkRef& ref) const;
    std::vector<ChunkRef> list_chunks() const;
    void remove_chunk(const std::string& id);
    void quarantine_chunk(const std::string& id);

    void save_snapshot(Snapshot& snapshot);  // fills in snapshot.id
    Snapshot load_snapshot(const std::string& id) const;
    std::vector<std::string> snapshot_ids() const;  // oldest first
    void remove_snapshot(const std::string& id);
    // Accepts a full id, the start of one, or "latest".
    std::string resolve_id(const std::string& name) const;

    void clear_tmp();

private:
    fs::path chunk_path(const std::string& id) const;
    void write_atomic(const fs::path& target, const void* data, std::size_t size);

    fs::path root_;
};

// Held by commands that change the repository, so that a prune cannot delete
// chunks that a running backup is about to use.
class RepositoryLock {
public:
    explicit RepositoryLock(const Repository& repo);
    ~RepositoryLock();
    RepositoryLock(const RepositoryLock&) = delete;
    RepositoryLock& operator=(const RepositoryLock&) = delete;

private:
    fs::path path_;
};

}  // namespace snapbox
