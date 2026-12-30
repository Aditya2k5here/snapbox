#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "repository.h"

namespace snapbox {

using Warn = std::function<void(const std::string&)>;

// '*' matches any run of characters, including '/', and '?' matches one.
bool glob_match(const std::string& pattern, const std::string& text);

struct BackupStats {
    std::size_t files = 0;
    std::size_t reused_files = 0;  // unchanged since the last snapshot, not read again
    std::size_t skipped = 0;
    std::uint64_t bytes = 0;
    std::size_t new_chunks = 0;
    std::uint64_t new_bytes = 0;
};

Snapshot backup(Repository& repo, const fs::path& source, const std::vector<std::string>& excludes,
                BackupStats& stats, const Warn& warn);

struct RestoreStats {
    std::size_t files = 0;
    std::size_t failed = 0;
    std::uint64_t bytes = 0;
};

// Restores into an empty or new folder. only may name one file or folder
// inside the snapshot; empty means everything.
RestoreStats restore(const Repository& repo, const Snapshot& snapshot, const fs::path& target,
                     const std::string& only, const Warn& warn);

struct VerifyStats {
    std::size_t snapshots = 0;
    std::size_t chunks = 0;
    std::size_t problems = 0;
};

// Reads every chunk back and checks that all snapshots can be restored.
VerifyStats verify(Repository& repo, bool quarantine, const Warn& warn);

struct PruneStats {
    std::size_t kept = 0;
    std::size_t removed = 0;
    std::uint64_t freed = 0;
};

PruneStats prune(Repository& repo);

struct Change {
    char kind;  // '+', '-' or 'M'
    std::string path;
};

std::vector<Change> diff(const Snapshot& before, const Snapshot& after);

}  // namespace snapbox
