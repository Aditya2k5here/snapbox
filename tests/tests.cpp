#include <algorithm>
#include <chrono>
#include <fstream>
#include <functional>
#include <iostream>
#include <iterator>
#include <random>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

#include "chunker.h"
#include "operations.h"
#include "sha256.h"

using namespace snapbox;

#define CHECK(cond)                                                                       \
    do {                                                                                  \
        if (!(cond))                                                                      \
            throw std::runtime_error("line " + std::to_string(__LINE__) + ": " + #cond); \
    } while (0)

#define CHECK_THROWS(expr)                                                                         \
    do {                                                                                           \
        bool threw = false;                                                                        \
        try {                                                                                      \
            (void)(expr);                                                                          \
        } catch (const std::exception&) {                                                          \
            threw = true;                                                                          \
        }                                                                                          \
        if (!threw)                                                                                \
            throw std::runtime_error("line " + std::to_string(__LINE__) + ": no error: " + #expr); \
    } while (0)

namespace {

const Warn quiet = [](const std::string&) {};

std::string random_data(std::size_t size, unsigned seed) {
    std::mt19937 rng(seed);
    std::string out(size, '\0');
    for (char& c : out) c = static_cast<char>(rng() & 0xff);
    return out;
}

void write_file(const fs::path& path, const std::string& data) {
    fs::create_directories(path.parent_path());
    std::ofstream(path, std::ios::binary) << data;
}

std::string read_file(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

void make_old(const fs::path& path) {
    fs::last_write_time(path, fs::file_time_type::clock::now() - std::chrono::hours(1));
}

// A scratch folder with a repository and a source folder in it.
struct Sandbox {
    fs::path dir, source;
    Sandbox() {
        static int counter = 0;
        std::random_device rd;
        dir = fs::temp_directory_path() /
              ("snapbox-test-" + std::to_string(rd()) + "-" + std::to_string(counter++));
        source = dir / "source";
        fs::create_directories(source);
        Repository::create(dir / "repo");
    }
    ~Sandbox() {
        std::error_code ec;
        fs::remove_all(dir, ec);
    }
    Repository repo() const { return Repository(dir / "repo"); }
    Snapshot save(BackupStats& stats, const std::vector<std::string>& excludes = {}) const {
        Repository r = repo();
        return backup(r, source, excludes, stats, quiet);
    }
    Snapshot save() const {
        BackupStats stats;
        return save(stats);
    }
};

std::vector<std::string> split(const std::string& data) {
    std::istringstream in(data);
    std::vector<std::string> out;
    split_stream(in, [&](const unsigned char* p, std::size_t n) {
        out.emplace_back(reinterpret_cast<const char*>(p), n);
    });
    return out;
}

void test_sha256() {
    CHECK(sha256_hex("", 0) == "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
    CHECK(sha256_hex("abc", 3) == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    const std::string two_blocks = "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq";
    CHECK(sha256_hex(two_blocks.data(), two_blocks.size()) ==
          "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1");
    const std::string million(1000000, 'a');
    CHECK(sha256_hex(million.data(), million.size()) ==
          "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0");

    const std::string data = random_data(1000, 1);
    for (std::size_t step : {1, 7, 63, 64, 65}) {
        Sha256 h;
        for (std::size_t i = 0; i < data.size(); i += step) {
            h.update(data.data() + i, std::min(step, data.size() - i));
        }
        CHECK(h.hex_digest() == sha256_hex(data.data(), data.size()));
    }
}

void test_chunks_cover_input() {
    for (std::size_t size : {std::size_t(0), std::size_t(1), kMinChunk, kMinChunk + 1, kMaxChunk,
                             4 * kMaxChunk, 9 * kMaxChunk + 123}) {
        for (const std::string& data : {random_data(size, 2), std::string(size, 'x')}) {
            const auto chunks = split(data);
            std::string joined;
            for (std::size_t i = 0; i < chunks.size(); ++i) {
                CHECK(chunks[i].size() <= kMaxChunk);
                CHECK(i + 1 == chunks.size() || chunks[i].size() >= kMinChunk);
                joined += chunks[i];
            }
            CHECK(joined == data);
        }
    }
}

void test_insert_changes_few_chunks() {
    const std::string data = random_data(16 * 1024 * 1024, 3);
    std::string edited = data;
    edited.insert(5000000, "a few extra bytes");
    const auto before = split(data);
    const std::set<std::string> known(before.begin(), before.end());
    std::size_t fresh = 0;
    for (const auto& c : split(edited)) fresh += known.count(c) == 0;
    CHECK(before.size() > 20);
    CHECK(fresh >= 1 && fresh <= 4);
}

void test_glob() {
    CHECK(glob_match("*.o", "main.o"));
    CHECK(!glob_match("*.o", "main.obj"));
    CHECK(glob_match("a?c*", "abcdef"));
    CHECK(glob_match("*ab*ab", "abxabab"));
    CHECK(glob_match("*", ""));
    CHECK(!glob_match("", "a"));
    CHECK(glob_match("build/*", "build/x/y"));
}

void test_snapshot_format() {
    Snapshot snap;
    snap.root = "/home/me/100% mine";
    snap.time = 1700000000;
    Entry file;
    file.path = "tab\tand\nnewline %25";
    file.mode = 0644;
    file.mtime_ns = -5;
    file.size = 3;
    file.chunks.push_back({sha256_hex("abc", 3), 3});
    Entry link;
    link.type = EntryType::Symlink;
    link.path = "link";
    link.target = "../some where";
    snap.entries = {file, link};

    const std::string text = serialize(snap);
    const Snapshot back = parse_snapshot(text);
    CHECK(back.root == snap.root && back.time == snap.time && back.entries.size() == 2);
    CHECK(back.entries[0].path == file.path && back.entries[0].mtime_ns == -5);
    CHECK(back.entries[0].chunks[0].id == file.chunks[0].id);
    CHECK(back.entries[1].target == link.target);

    std::string changed = text;
    changed[30] ^= 1;
    CHECK_THROWS(parse_snapshot(changed));
    CHECK_THROWS(parse_snapshot(text.substr(0, text.size() - 10)));

    for (const char* path : {"../evil", "/etc/passwd", "a/../../b", "", "a//b", "a/"}) {
        snap.entries[0].path = path;
        CHECK_THROWS(parse_snapshot(serialize(snap)));
    }
}

void test_round_trip() {
    Sandbox box;
    const std::string big = random_data(3000000, 4);
    write_file(box.source / "big.bin", big);
    write_file(box.source / "empty.txt", "");
    write_file(box.source / "a/b/c/deep.txt", "deep");
    write_file(box.source / fs::u8path(u8"\u0cb9\u0cc6\u0cb8\u0cb0\u0cc1 name.txt"), "unicode");
    fs::create_directories(box.source / "empty folder");
    make_old(box.source / "big.bin");

    const Snapshot snap = box.save();
    const Repository repo = box.repo();
    const fs::path out = box.dir / "out";
    const RestoreStats stats = restore(repo, repo.load_snapshot(snap.id), out, "", quiet);
    CHECK(stats.files == 4 && stats.failed == 0);
    CHECK(read_file(out / "big.bin") == big);
    CHECK(fs::exists(out / "empty.txt") && fs::file_size(out / "empty.txt") == 0);
    CHECK(read_file(out / "a/b/c/deep.txt") == "deep");
    CHECK(read_file(out / fs::u8path(u8"\u0cb9\u0cc6\u0cb8\u0cb0\u0cc1 name.txt")) == "unicode");
    CHECK(fs::is_directory(out / "empty folder"));
    CHECK(fs::last_write_time(out / "big.bin") == fs::last_write_time(box.source / "big.bin"));

    CHECK_THROWS(restore(repo, snap, out, "", quiet));
    const fs::path part = box.dir / "part";
    CHECK(restore(repo, snap, part, "a/b", quiet).files == 1);
    CHECK(fs::exists(part / "a/b/c/deep.txt") && !fs::exists(part / "big.bin"));
    CHECK_THROWS(restore(repo, snap, box.dir / "none", "a/b/c/dee", quiet));
}

#ifndef _WIN32
void test_links_and_permissions() {
    Sandbox box;
    write_file(box.source / "locked/run.sh", "#!/bin/sh\n");
    fs::permissions(box.source / "locked/run.sh", fs::perms(0750));
    fs::permissions(box.source / "locked", fs::perms(0555));
    fs::create_symlink("locked/run.sh", box.source / "link");
    fs::create_symlink("nowhere", box.source / "broken");

    const Snapshot snap = box.save();
    const fs::path out = box.dir / "out";
    CHECK(restore(box.repo(), snap, out, "", quiet).failed == 0);
    CHECK(fs::read_symlink(out / "link") == "locked/run.sh");
    CHECK(fs::read_symlink(out / "broken") == "nowhere");
    CHECK(fs::status(out / "locked/run.sh").permissions() == fs::perms(0750));
    CHECK(fs::status(out / "locked").permissions() == fs::perms(0555));
    fs::permissions(out / "locked", fs::perms(0755));
    fs::permissions(box.source / "locked", fs::perms(0755));
}
#endif

void test_same_data_is_stored_once() {
    Sandbox box;
    const std::string data = random_data(2000000, 5);
    write_file(box.source / "one.bin", data);
    write_file(box.source / "two.bin", data);
    BackupStats first;
    box.save(first);
    CHECK(first.bytes == 4000000 && first.new_bytes == 2000000);

    BackupStats second;
    box.save(second);
    CHECK(second.new_chunks == 0);
}

void test_unchanged_files_are_not_read() {
    Sandbox box;
    write_file(box.source / "old.txt", "first");
    write_file(box.source / "new.txt", "fresh");
    make_old(box.source / "old.txt");
    box.save();
    BackupStats stats;
    box.save(stats);
    // new.txt was saved too close to the first backup to be trusted.
    CHECK(stats.files == 2 && stats.reused_files == 1);

    write_file(box.source / "old.txt", "third");
    const Snapshot snap = box.save(stats);
    restore(box.repo(), snap, box.dir / "out", "", quiet);
    CHECK(read_file(box.dir / "out/old.txt") == "third");
}

void test_excludes_and_nested_repo() {
    Sandbox box;
    write_file(box.source / "keep.txt", "x");
    write_file(box.source / "main.o", "x");
    write_file(box.source / "build/out.txt", "x");
    Repository::create(box.source / "inner");
    Repository inner(box.source / "inner");
    BackupStats stats;
    const Snapshot snap = backup(inner, box.source, {"*.o", "build"}, stats, quiet);
    CHECK(snap.entries.size() == 1 && snap.entries[0].path == "keep.txt");
    CHECK_THROWS(backup(inner, box.source / "inner", {}, stats, quiet));
}

void test_diff() {
    Sandbox box;
    write_file(box.source / "same", "1");
    write_file(box.source / "edit", "1");
    write_file(box.source / "gone", "1");
    const Snapshot a = box.save();
    write_file(box.source / "edit", "2");
    write_file(box.source / "added", "1");
    fs::remove(box.source / "gone");
    std::string summary;
    for (const auto& c : diff(a, box.save())) summary += c.kind + c.path + " ";
    CHECK(summary == "+added Medit -gone ");
}

void test_damage_is_found_and_repaired() {
    Sandbox box;
    const std::string data = random_data(500, 6);
    write_file(box.source / "file", data);
    write_file(box.source / "other", "fine");
    make_old(box.source / "file");
    const Snapshot snap = box.save();
    Repository repo = box.repo();
    CHECK(verify(repo, false, quiet).problems == 0);

    const std::string id = sha256_hex(data.data(), data.size());
    std::string damaged = data;
    damaged[250] ^= 1;
    write_file(repo.root() / "objects" / id.substr(0, 2) / id, damaged);

    const RestoreStats stats = restore(repo, snap, box.dir / "out", "", quiet);
    CHECK(stats.files == 1 && stats.failed == 1);
    CHECK(!fs::exists(box.dir / "out/file"));

    CHECK(verify(repo, true, quiet).problems == 2);
    box.save();
    CHECK(verify(repo, false, quiet).problems == 0);
    CHECK(restore(repo, snap, box.dir / "again", "", quiet).failed == 0);
    CHECK(read_file(box.dir / "again/file") == data);
}

void test_prune() {
    Sandbox box;
    write_file(box.source / "a", random_data(1000, 7));
    const Snapshot first = box.save();
    write_file(box.source / "a", random_data(2000, 8));
    const Snapshot second = box.save();
    Repository repo = box.repo();
    CHECK(prune(repo).removed == 0);

    repo.remove_snapshot(first.id);
    write_file(repo.root() / "tmp/leftover", "x");
    const PruneStats stats = prune(repo);
    CHECK(stats.removed == 1 && stats.freed == 1000 && stats.kept == 1);
    CHECK(fs::is_empty(repo.root() / "tmp"));
    CHECK(restore(repo, second, box.dir / "out", "", quiet).failed == 0);

    write_file(repo.root() / "snapshots" / second.id, "garbage");
    CHECK_THROWS(prune(repo));
    CHECK(repo.list_chunks().size() == 1);
}

void test_ids_and_lock() {
    Sandbox box;
    write_file(box.source / "a", "a");
    std::vector<std::string> ids;
    for (int i = 0; i < 12; ++i) ids.push_back(box.save().id);
    Repository repo = box.repo();
    CHECK(repo.snapshot_ids() == ids);
    CHECK(repo.resolve_id("latest") == ids.back());
    CHECK(repo.resolve_id(ids[0]) == ids[0]);
    CHECK_THROWS(repo.resolve_id("2"));
    CHECK_THROWS(repo.resolve_id("nope"));

    {
        RepositoryLock lock(repo);
        CHECK_THROWS(box.save());
        CHECK_THROWS(prune(repo));
    }
    box.save();
    CHECK_THROWS(Repository::create(repo.root()));
    CHECK_THROWS(Repository(box.source));
}

}  // namespace

int main() {
    const std::vector<std::pair<const char*, std::function<void()>>> tests = {
        {"sha256", test_sha256},
        {"chunks cover input", test_chunks_cover_input},
        {"insert changes few chunks", test_insert_changes_few_chunks},
        {"glob", test_glob},
        {"snapshot format", test_snapshot_format},
        {"round trip", test_round_trip},
#ifndef _WIN32
        {"links and permissions", test_links_and_permissions},
#endif
        {"same data is stored once", test_same_data_is_stored_once},
        {"unchanged files are not read", test_unchanged_files_are_not_read},
        {"excludes and nested repo", test_excludes_and_nested_repo},
        {"diff", test_diff},
        {"damage is found and repaired", test_damage_is_found_and_repaired},
        {"prune", test_prune},
        {"ids and lock", test_ids_and_lock},
    };
    int failed = 0;
    for (const auto& [name, test] : tests) {
        try {
            test();
            std::cout << "ok    " << name << '\n';
        } catch (const std::exception& e) {
            std::cout << "FAIL  " << name << ": " << e.what() << '\n';
            ++failed;
        }
    }
    return failed == 0 ? 0 : 1;
}
