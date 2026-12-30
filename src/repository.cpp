#include "repository.h"

#include <algorithm>
#include <ctime>
#include <fstream>
#include <iterator>
#include <stdexcept>

#include "sha256.h"

namespace snapbox {
namespace {

const char kMarker[] = "snapbox.txt";
const char kMarkerText[] = "snapbox repository, format 1\n";

std::string format_id(std::time_t t) {
    char buf[32];
    std::strftime(buf, sizeof buf, "%Y%m%d-%H%M%S", std::gmtime(&t));
    return buf;
}

std::string read_text(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) throw std::runtime_error("cannot open " + path.u8string());
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

}  // namespace

void Repository::create(const fs::path& root) {
    if (fs::exists(root) && !fs::is_empty(root)) {
        throw std::runtime_error(root.u8string() + " already exists and is not empty");
    }
    fs::create_directories(root / "objects");
    fs::create_directories(root / "snapshots");
    fs::create_directories(root / "tmp");
    std::ofstream out(root / kMarker, std::ios::binary);
    out << kMarkerText;
    out.close();
    if (!out) throw std::runtime_error("cannot write to " + root.u8string());
}

Repository::Repository(const fs::path& root) {
    if (!fs::exists(root / kMarker)) {
        throw std::runtime_error(root.u8string() + " is not a snapbox repository");
    }
    if (read_text(root / kMarker) != kMarkerText) {
        throw std::runtime_error("unknown repository format in " + root.u8string());
    }
    root_ = fs::canonical(root);
}

fs::path Repository::chunk_path(const std::string& id) const {
    return root_ / "objects" / id.substr(0, 2) / id;
}

// The file only gets its final name once it is complete, so a crash in the
// middle leaves something in tmp/ and nothing half written elsewhere.
void Repository::write_atomic(const fs::path& target, const void* data, std::size_t size) {
    const fs::path tmp = root_ / "tmp" / target.filename();
    {
        std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
        out.write(static_cast<const char*>(data), static_cast<std::streamsize>(size));
        out.close();
        if (!out) throw std::runtime_error("cannot write to repository (is the disk full?)");
    }
    fs::create_directories(target.parent_path());
    fs::rename(tmp, target);
}

bool Repository::has_chunk(const ChunkRef& ref) const {
    std::error_code ec;
    const auto size = fs::file_size(chunk_path(ref.id), ec);
    return !ec && size == ref.size;
}

bool Repository::put_chunk(const std::string& id, const unsigned char* data, std::size_t size) {
    if (has_chunk({id, size})) return false;
    write_atomic(chunk_path(id), data, size);
    return true;
}

std::vector<unsigned char> Repository::get_chunk(const ChunkRef& ref) const {
    std::ifstream in(chunk_path(ref.id), std::ios::binary);
    if (!in) throw std::runtime_error("chunk " + ref.id + " is missing");
    if (!has_chunk(ref)) throw std::runtime_error("chunk " + ref.id + " has the wrong size");
    std::vector<unsigned char> data(static_cast<std::size_t>(ref.size));
    in.read(reinterpret_cast<char*>(data.data()), static_cast<std::streamsize>(data.size()));
    if (!in || sha256_hex(data.data(), data.size()) != ref.id) {
        throw std::runtime_error("chunk " + ref.id + " is damaged");
    }
    return data;
}

std::vector<ChunkRef> Repository::list_chunks() const {
    std::vector<ChunkRef> out;
    for (const auto& item : fs::recursive_directory_iterator(root_ / "objects")) {
        if (item.is_regular_file()) out.push_back({item.path().filename().u8string(), item.file_size()});
    }
    return out;
}

void Repository::remove_chunk(const std::string& id) { fs::remove(chunk_path(id)); }

void Repository::quarantine_chunk(const std::string& id) {
    fs::create_directories(root_ / "damaged");
    fs::rename(chunk_path(id), root_ / "damaged" / id);
}

void Repository::save_snapshot(Snapshot& snapshot) {
    const std::string base = format_id(static_cast<std::time_t>(snapshot.time));
    snapshot.id = base;
    for (int n = 2; fs::exists(root_ / "snapshots" / snapshot.id); ++n) {
        snapshot.id = base + "-" + std::to_string(n);
    }
    const std::string text = serialize(snapshot);
    write_atomic(root_ / "snapshots" / snapshot.id, text.data(), text.size());
}

Snapshot Repository::load_snapshot(const std::string& id) const {
    try {
        Snapshot snap = parse_snapshot(read_text(root_ / "snapshots" / id));
        snap.id = id;
        return snap;
    } catch (const std::exception& e) {
        throw std::runtime_error("snapshot " + id + ": " + e.what());
    }
}

std::vector<std::string> Repository::snapshot_ids() const {
    std::vector<std::string> ids;
    for (const auto& item : fs::directory_iterator(root_ / "snapshots")) {
        ids.push_back(item.path().filename().u8string());
    }
    // Shorter first within the same second, so "-10" comes after "-9".
    const std::size_t base = format_id(0).size();
    std::sort(ids.begin(), ids.end(), [base](const std::string& a, const std::string& b) {
        const int order = a.compare(0, base, b, 0, base);
        if (order != 0) return order < 0;
        return a.size() != b.size() ? a.size() < b.size() : a < b;
    });
    return ids;
}

void Repository::remove_snapshot(const std::string& id) { fs::remove(root_ / "snapshots" / id); }

std::string Repository::resolve_id(const std::string& name) const {
    const auto ids = snapshot_ids();
    if (ids.empty()) throw std::runtime_error("the repository has no snapshots");
    if (name == "latest") return ids.back();

    std::vector<std::string> matches;
    for (const auto& id : ids) {
        if (id == name) return id;
        if (id.compare(0, name.size(), name) == 0) matches.push_back(id);
    }
    if (matches.empty()) throw std::runtime_error("no snapshot matches " + name);
    if (matches.size() > 1) throw std::runtime_error("more than one snapshot matches " + name);
    return matches.front();
}

void Repository::clear_tmp() {
    for (const auto& item : fs::directory_iterator(root_ / "tmp")) fs::remove(item.path());
}

// Creating a directory either succeeds or reports that it exists, in one step,
// on every platform.
RepositoryLock::RepositoryLock(const Repository& repo) : path_(repo.root() / "lock") {
    if (!fs::create_directory(path_)) {
        throw std::runtime_error("the repository is in use. If no other snapbox is running, delete " +
                                 path_.u8string());
    }
}

RepositoryLock::~RepositoryLock() {
    std::error_code ec;
    fs::remove(path_, ec);
}

}  // namespace snapbox
