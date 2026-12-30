#include "operations.h"

#include <algorithm>
#include <chrono>
#include <fstream>
#include <map>
#include <stdexcept>
#include <unordered_map>
#include <unordered_set>

#include "chunker.h"
#include "sha256.h"

namespace snapbox {
namespace {

using std::chrono::duration_cast;
using std::chrono::milliseconds;
using std::chrono::nanoseconds;
using std::chrono::seconds;

// C++17 does not say when the file clock starts, and every library picks a
// different date. The gap to the system clock is a whole number of seconds, so
// it can be measured once and rounded.
//
// Windows counts from the year 1601, which does not fit in 64 bits as
// nanoseconds. Whole seconds are therefore handled apart from the rest.
seconds file_clock_offset() {
    static const seconds offset = [] {
        const auto sys = duration_cast<milliseconds>(std::chrono::system_clock::now().time_since_epoch());
        const auto file = duration_cast<milliseconds>(fs::file_time_type::clock::now().time_since_epoch());
        return std::chrono::round<seconds>(sys - file);
    }();
    return offset;
}

std::int64_t to_unix_ns(fs::file_time_type t) {
    const auto since_epoch = t.time_since_epoch();
    const auto whole = std::chrono::floor<seconds>(since_epoch);
    const auto rest = duration_cast<nanoseconds>(since_epoch - whole);
    return (nanoseconds(whole + file_clock_offset()) + rest).count();
}

fs::file_time_type from_unix_ns(std::int64_t ns) {
    using FileDuration = fs::file_time_type::duration;
    const auto whole = std::chrono::floor<seconds>(nanoseconds(ns));
    const auto rest = nanoseconds(ns) - whole;
    return fs::file_time_type(duration_cast<FileDuration>(whole - file_clock_offset()) +
                              duration_cast<FileDuration>(rest));
}

unsigned mode_of(const fs::file_status& status) {
    return static_cast<unsigned>(status.permissions() & fs::perms::mask);
}

// Not derived from std::exception, so the per-file handler in scan() lets it
// through. A full backup disk must stop the backup, not skip every file.
struct RepositoryError {
    std::string message;
};

class BackupRun {
public:
    BackupRun(Repository& repo, const std::vector<std::string>& excludes, BackupStats& stats,
              const Warn& warn)
        : repo_(repo), excludes_(excludes), stats_(stats), warn_(warn) {}

    Snapshot run(const fs::path& source) {
        snap_.root = source.u8string();
        snap_.time = duration_cast<seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
        load_previous();
        scan(source, "");
        repo_.save_snapshot(snap_);
        return std::move(snap_);
    }

private:
    void load_previous() {
        const auto ids = repo_.snapshot_ids();
        for (auto it = ids.rbegin(); it != ids.rend(); ++it) {
            Snapshot old;
            try {
                old = repo_.load_snapshot(*it);
            } catch (const std::exception& e) {
                warn_(e.what());
                continue;
            }
            if (old.root != snap_.root) continue;
            previous_time_ = old.time;
            for (auto& e : old.entries) {
                if (e.type != EntryType::File) continue;
                std::string path = e.path;
                previous_.emplace(std::move(path), std::move(e));
            }
            return;
        }
    }

    void skip(const std::string& path, const std::string& why) {
        ++stats_.skipped;
        warn_("skipped " + path + ": " + why);
    }

    bool excluded(const std::string& path, const std::string& name) const {
        return std::any_of(excludes_.begin(), excludes_.end(), [&](const std::string& pattern) {
            return glob_match(pattern, name) || glob_match(pattern, path);
        });
    }

    void scan(const fs::path& dir, const std::string& prefix) {
        std::vector<fs::path> children;
        std::error_code ec;
        fs::directory_iterator it(dir, ec);
        while (!ec && it != fs::directory_iterator()) {
            children.push_back(it->path());
            it.increment(ec);
        }
        if (ec) {
            if (prefix.empty()) throw std::runtime_error("cannot read " + dir.u8string() + ": " + ec.message());
            skip(prefix, ec.message());
        }
        std::sort(children.begin(), children.end());

        for (const auto& child : children) {
            const std::string name = child.filename().u8string();
            const std::string path = prefix + name;
            if (excluded(path, name)) continue;
            try {
                add(child, path);
            } catch (const std::exception& e) {
                skip(path, e.what());
            }
        }
    }

    void add(const fs::path& file, const std::string& path) {
        const fs::file_status status = fs::symlink_status(file);
        Entry e;
        e.path = path;
        e.mode = mode_of(status);
        if (fs::is_symlink(status)) {
            e.type = EntryType::Symlink;
            e.target = fs::read_symlink(file).u8string();
            snap_.entries.push_back(std::move(e));
        } else if (fs::is_directory(status)) {
            if (fs::equivalent(file, repo_.root())) return;
            e.type = EntryType::Directory;
            snap_.entries.push_back(std::move(e));
            scan(file, path + "/");
        } else if (fs::is_regular_file(status)) {
            add_file(file, std::move(e));
        } else {
            skip(path, "not a regular file");
        }
    }

    void add_file(const fs::path& file, Entry e) {
        e.size = fs::file_size(file);
        e.mtime_ns = to_unix_ns(fs::last_write_time(file));
        if (!reuse_previous(e)) {
            store_content(file, e);
            const auto mtime = to_unix_ns(fs::last_write_time(file));
            if (mtime != e.mtime_ns) {
                warn_(e.path + " changed while it was being read");
                e.mtime_ns = mtime;
            }
        }
        ++stats_.files;
        stats_.bytes += e.size;
        snap_.entries.push_back(std::move(e));
    }

    bool reuse_previous(Entry& e) {
        const auto it = previous_.find(e.path);
        if (it == previous_.end()) return false;
        const Entry& old = it->second;
        if (old.size != e.size || old.mtime_ns != e.mtime_ns) return false;
        // A file saved around the time of the last backup could have been
        // changed again without its timestamp moving. FAT drives only store
        // times to 2 seconds.
        const std::int64_t safe_before = (previous_time_ - 2) * 1000000000;
        if (e.mtime_ns >= safe_before) return false;
        const bool stored = std::all_of(old.chunks.begin(), old.chunks.end(),
                                        [&](const ChunkRef& c) { return repo_.has_chunk(c); });
        if (!stored) return false;
        e.chunks = old.chunks;
        ++stats_.reused_files;
        return true;
    }

    void store_content(const fs::path& file, Entry& e) {
        std::ifstream in(file, std::ios::binary);
        if (!in) throw std::runtime_error("cannot open file");
        e.size = 0;
        bool repo_failed = false;
        try {
            split_stream(in, [&](const unsigned char* data, std::size_t size) {
                ChunkRef c{sha256_hex(data, size), size};
                repo_failed = true;
                if (repo_.put_chunk(c.id, data, size)) {
                    ++stats_.new_chunks;
                    stats_.new_bytes += size;
                }
                repo_failed = false;
                e.size += size;
                e.chunks.push_back(std::move(c));
            });
        } catch (const std::exception& ex) {
            if (repo_failed) throw RepositoryError{ex.what()};
            throw;
        }
    }

    Repository& repo_;
    const std::vector<std::string>& excludes_;
    BackupStats& stats_;
    const Warn& warn_;
    Snapshot snap_;
    std::unordered_map<std::string, Entry> previous_;
    std::int64_t previous_time_ = 0;
};

void restore_file(const Repository& repo, const Entry& e, const fs::path& path) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out) throw std::runtime_error("cannot create file");
    for (const auto& c : e.chunks) {
        const auto data = repo.get_chunk(c);
        out.write(reinterpret_cast<const char*>(data.data()), static_cast<std::streamsize>(data.size()));
    }
    out.close();
    if (!out) throw std::runtime_error("write failed");
    fs::last_write_time(path, from_unix_ns(e.mtime_ns));
    fs::permissions(path, static_cast<fs::perms>(e.mode));
}

void restore_symlink(const Entry& e, const fs::path& path) {
    const fs::path target = fs::u8path(e.target);
    std::error_code ec;
    if (fs::is_directory(path.parent_path() / target, ec)) {
        fs::create_directory_symlink(target, path);
    } else {
        fs::create_symlink(target, path);
    }
}

bool selected(const std::string& path, const std::string& only) {
    return only.empty() || path == only ||
           (path.size() > only.size() && path.compare(0, only.size(), only) == 0 &&
            path[only.size()] == '/');
}

bool same_entry(const Entry& a, const Entry& b) {
    return a.type == b.type && a.mode == b.mode && a.size == b.size && a.target == b.target &&
           std::equal(a.chunks.begin(), a.chunks.end(), b.chunks.begin(), b.chunks.end(),
                      [](const ChunkRef& x, const ChunkRef& y) { return x.id == y.id; });
}

}  // namespace

bool glob_match(const std::string& pattern, const std::string& text) {
    std::size_t p = 0, t = 0, star = std::string::npos, resume = 0;
    while (t < text.size()) {
        if (p < pattern.size() && pattern[p] == '*') {
            star = p++;
            resume = t;
        } else if (p < pattern.size() && (pattern[p] == '?' || pattern[p] == text[t])) {
            ++p;
            ++t;
        } else if (star != std::string::npos) {
            p = star + 1;
            t = ++resume;
        } else {
            return false;
        }
    }
    while (p < pattern.size() && pattern[p] == '*') ++p;
    return p == pattern.size();
}

Snapshot backup(Repository& repo, const fs::path& source, const std::vector<std::string>& excludes,
                BackupStats& stats, const Warn& warn) {
    if (!fs::is_directory(source)) throw std::runtime_error(source.u8string() + " is not a folder");
    if (fs::equivalent(source, repo.root())) throw std::runtime_error("cannot back up a repository into itself");
    RepositoryLock lock(repo);
    try {
        return BackupRun(repo, excludes, stats, warn).run(fs::canonical(source));
    } catch (const RepositoryError& e) {
        throw std::runtime_error(e.message);
    }
}

RestoreStats restore(const Repository& repo, const Snapshot& snapshot, const fs::path& target,
                     const std::string& only, const Warn& warn) {
    if (fs::exists(target) && !(fs::is_directory(target) && fs::is_empty(target))) {
        throw std::runtime_error(target.u8string() + " is not an empty folder");
    }
    std::vector<const Entry*> dirs, files, links;
    for (const auto& e : snapshot.entries) {
        if (!selected(e.path, only)) continue;
        if (e.type == EntryType::Directory) dirs.push_back(&e);
        else if (e.type == EntryType::File) files.push_back(&e);
        else links.push_back(&e);
    }
    if (!only.empty() && dirs.empty() && files.empty() && links.empty()) {
        throw std::runtime_error(only + " is not in snapshot " + snapshot.id);
    }

    RestoreStats stats;
    const auto attempt = [&](const Entry& e, const auto& action) {
        try {
            action(target / fs::u8path(e.path));
            return true;
        } catch (const std::exception& ex) {
            ++stats.failed;
            warn("could not restore " + e.path + ": " + ex.what());
            return false;
        }
    };

    fs::create_directories(target);
    for (const Entry* e : dirs) attempt(*e, [](const fs::path& p) { fs::create_directories(p); });
    for (const Entry* e : files) {
        const bool ok = attempt(*e, [&](const fs::path& p) {
            fs::create_directories(p.parent_path());
            try {
                restore_file(repo, *e, p);
            } catch (...) {
                std::error_code ec;
                fs::remove(p, ec);
                throw;
            }
        });
        if (ok) {
            ++stats.files;
            stats.bytes += e->size;
        }
    }
    // Links come after files so that no file is ever written through one.
    for (const Entry* e : links) {
        attempt(*e, [&](const fs::path& p) {
            fs::create_directories(p.parent_path());
            restore_symlink(*e, p);
        });
    }
    // Permissions come last, deepest folder first, because a read-only folder
    // could not be filled.
    for (auto it = dirs.rbegin(); it != dirs.rend(); ++it) {
        attempt(**it, [&](const fs::path& p) { fs::permissions(p, static_cast<fs::perms>((*it)->mode)); });
    }
    return stats;
}

VerifyStats verify(Repository& repo, bool quarantine, const Warn& warn) {
    RepositoryLock lock(repo);
    VerifyStats stats;
    std::unordered_set<std::string> good;
    for (const auto& c : repo.list_chunks()) {
        ++stats.chunks;
        try {
            repo.get_chunk(c);
            good.insert(c.id);
        } catch (const std::exception& e) {
            ++stats.problems;
            warn(e.what());
            if (quarantine) repo.quarantine_chunk(c.id);
        }
    }
    for (const auto& id : repo.snapshot_ids()) {
        ++stats.snapshots;
        try {
            for (const auto& e : repo.load_snapshot(id).entries) {
                const bool complete = std::all_of(e.chunks.begin(), e.chunks.end(),
                                                  [&](const ChunkRef& c) { return good.count(c.id) > 0; });
                if (complete) continue;
                ++stats.problems;
                warn("snapshot " + id + ": " + e.path + " cannot be restored");
            }
        } catch (const std::exception& e) {
            ++stats.problems;
            warn(e.what());
        }
    }
    return stats;
}

PruneStats prune(Repository& repo) {
    RepositoryLock lock(repo);
    // An unreadable snapshot throws here, before anything is deleted. Its
    // chunks would look unused otherwise.
    std::unordered_set<std::string> used;
    for (const auto& id : repo.snapshot_ids()) {
        for (const auto& e : repo.load_snapshot(id).entries) {
            for (const auto& c : e.chunks) used.insert(c.id);
        }
    }
    PruneStats stats;
    for (const auto& c : repo.list_chunks()) {
        if (used.count(c.id)) {
            ++stats.kept;
        } else {
            repo.remove_chunk(c.id);
            ++stats.removed;
            stats.freed += c.size;
        }
    }
    repo.clear_tmp();
    return stats;
}

std::vector<Change> diff(const Snapshot& before, const Snapshot& after) {
    std::map<std::string, std::pair<const Entry*, const Entry*>> paths;
    for (const auto& e : before.entries) paths[e.path].first = &e;
    for (const auto& e : after.entries) paths[e.path].second = &e;

    std::vector<Change> changes;
    for (const auto& [path, pair] : paths) {
        const auto& [old_entry, new_entry] = pair;
        if (!old_entry) changes.push_back({'+', path});
        else if (!new_entry) changes.push_back({'-', path});
        else if (!same_entry(*old_entry, *new_entry)) changes.push_back({'M', path});
    }
    return changes;
}

}  // namespace snapbox
