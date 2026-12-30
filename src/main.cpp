#include <cstdio>
#include <ctime>
#include <exception>
#include <iostream>
#include <map>
#include <stdexcept>
#include <string>
#include <vector>

#include "operations.h"

#ifdef _WIN32
#define NOMINMAX
#include <windows.h>
#endif

using namespace snapbox;

namespace {

const char kUsage[] =
    "usage: snapbox <command> <repo> [arguments]\n"
    "\n"
    "  init    <repo>                           create an empty repository\n"
    "  backup  <repo> <folder> [--exclude P]... save the folder as a new snapshot\n"
    "  list    <repo>                           show all snapshots\n"
    "  files   <repo> <id>                      show the files in a snapshot\n"
    "  diff    <repo> <id> <id>                 show what changed between two snapshots\n"
    "  restore <repo> <id> <target> [--only P]  copy a snapshot into an empty folder\n"
    "  verify  <repo> [--quarantine]            read everything back and check it\n"
    "  forget  <repo> <id>...                   delete snapshots\n"
    "  forget  <repo> --keep N                  keep the newest N of each folder\n"
    "  prune   <repo>                           delete data no snapshot uses\n"
    "\n"
    "<id> can be a full id, the start of one, or \"latest\".\n";

struct UsageError : std::runtime_error {
    using std::runtime_error::runtime_error;
};

std::string format_size(std::uint64_t bytes) {
    if (bytes < 1024) return std::to_string(bytes) + " B";
    const char* units[] = {"KiB", "MiB", "GiB", "TiB"};
    double value = static_cast<double>(bytes) / 1024;
    int unit = 0;
    while (value >= 1024 && unit < 3) {
        value /= 1024;
        ++unit;
    }
    char buf[32];
    std::snprintf(buf, sizeof buf, "%.1f %s", value, units[unit]);
    return buf;
}

std::string format_time(std::int64_t t) {
    const auto time = static_cast<std::time_t>(t);
    char buf[32];
    std::strftime(buf, sizeof buf, "%Y-%m-%d %H:%M:%S", std::localtime(&time));
    return buf;
}

void warn(const std::string& message) { std::cerr << "warning: " << message << '\n'; }

struct Args {
    std::vector<std::string> positional;
    std::map<std::string, std::vector<std::string>> options;

    bool has(const std::string& name) const { return options.count(name) > 0; }
    std::vector<std::string> all(const std::string& name) const {
        const auto it = options.find(name);
        return it == options.end() ? std::vector<std::string>{} : it->second;
    }
};

// allowed maps each option to whether it takes a value.
Args parse(const std::vector<std::string>& argv, const std::map<std::string, bool>& allowed,
           std::size_t min_args, std::size_t max_args) {
    Args args;
    for (std::size_t i = 0; i < argv.size(); ++i) {
        if (argv[i].compare(0, 2, "--") != 0) {
            args.positional.push_back(argv[i]);
            continue;
        }
        const auto option = allowed.find(argv[i]);
        if (option == allowed.end()) throw UsageError("unknown option " + argv[i]);
        auto& values = args.options[argv[i]];
        if (option->second) {
            if (++i == argv.size()) throw UsageError(option->first + " needs a value");
            values.push_back(argv[i]);
        }
    }
    if (args.positional.size() < min_args) throw UsageError("missing arguments");
    if (args.positional.size() > max_args) throw UsageError("too many arguments");
    return args;
}

int cmd_init(const std::vector<std::string>& argv) {
    const Args args = parse(argv, {}, 1, 1);
    Repository::create(fs::u8path(args.positional[0]));
    std::cout << "created repository in " << args.positional[0] << '\n';
    return 0;
}

int cmd_backup(const std::vector<std::string>& argv) {
    const Args args = parse(argv, {{"--exclude", true}}, 2, 2);
    Repository repo(fs::u8path(args.positional[0]));
    BackupStats stats;
    const Snapshot snap =
        backup(repo, fs::u8path(args.positional[1]), args.all("--exclude"), stats, warn);
    std::cout << "snapshot " << snap.id << '\n'
              << "  files    " << stats.files << " (" << stats.reused_files << " unchanged)\n"
              << "  size     " << format_size(stats.bytes) << '\n'
              << "  written  " << format_size(stats.new_bytes) << " in " << stats.new_chunks
              << " new chunks\n";
    if (stats.skipped > 0) std::cout << "  skipped  " << stats.skipped << '\n';
    return stats.skipped > 0 ? 1 : 0;
}

int cmd_list(const std::vector<std::string>& argv) {
    const Args args = parse(argv, {}, 1, 1);
    const Repository repo(fs::u8path(args.positional[0]));
    int result = 0;
    for (const auto& id : repo.snapshot_ids()) {
        try {
            const Snapshot snap = repo.load_snapshot(id);
            std::cout << id << "  " << format_time(snap.time) << "  " << snap.file_count()
                      << " files  " << format_size(snap.total_size()) << "  " << snap.root << '\n';
        } catch (const std::exception& e) {
            warn(e.what());
            result = 1;
        }
    }
    return result;
}

int cmd_files(const std::vector<std::string>& argv) {
    const Args args = parse(argv, {}, 2, 2);
    const Repository repo(fs::u8path(args.positional[0]));
    for (const auto& e : repo.load_snapshot(repo.resolve_id(args.positional[1])).entries) {
        std::cout << e.path;
        if (e.type == EntryType::Directory) std::cout << '/';
        else if (e.type == EntryType::Symlink) std::cout << " -> " << e.target;
        else std::cout << "  " << format_size(e.size);
        std::cout << '\n';
    }
    return 0;
}

int cmd_diff(const std::vector<std::string>& argv) {
    const Args args = parse(argv, {}, 3, 3);
    const Repository repo(fs::u8path(args.positional[0]));
    const Snapshot before = repo.load_snapshot(repo.resolve_id(args.positional[1]));
    const Snapshot after = repo.load_snapshot(repo.resolve_id(args.positional[2]));
    for (const auto& change : diff(before, after)) {
        std::cout << change.kind << ' ' << change.path << '\n';
    }
    return 0;
}

int cmd_restore(const std::vector<std::string>& argv) {
    const Args args = parse(argv, {{"--only", true}}, 3, 3);
    const Repository repo(fs::u8path(args.positional[0]));
    const Snapshot snap = repo.load_snapshot(repo.resolve_id(args.positional[1]));
    std::string only = args.has("--only") ? args.all("--only").back() : "";
#ifdef _WIN32
    for (char& c : only) {
        if (c == '\\') c = '/';
    }
#endif
    while (!only.empty() && only.back() == '/') only.pop_back();
    const RestoreStats stats = restore(repo, snap, fs::u8path(args.positional[2]), only, warn);
    std::cout << "restored " << stats.files << " files, " << format_size(stats.bytes) << '\n';
    return stats.failed > 0 ? 1 : 0;
}

int cmd_verify(const std::vector<std::string>& argv) {
    const Args args = parse(argv, {{"--quarantine", false}}, 1, 1);
    Repository repo(fs::u8path(args.positional[0]));
    const VerifyStats stats = verify(repo, args.has("--quarantine"), warn);
    std::cout << "checked " << stats.snapshots << " snapshots and " << stats.chunks << " chunks, "
              << stats.problems << " problems\n";
    return stats.problems > 0 ? 1 : 0;
}

int cmd_forget(const std::vector<std::string>& argv) {
    const Args args = parse(argv, {{"--keep", true}}, 1, 1000);
    Repository repo(fs::u8path(args.positional[0]));
    const std::vector<std::string> names(args.positional.begin() + 1, args.positional.end());
    if (names.empty() != args.has("--keep")) throw UsageError("give either snapshot ids or --keep N");

    RepositoryLock lock(repo);
    std::vector<std::string> doomed;
    if (args.has("--keep")) {
        const std::string value = args.all("--keep").back();
        if (value.empty() || value.size() > 6 ||
            value.find_first_not_of("0123456789") != std::string::npos || std::stoi(value) == 0) {
            throw UsageError("--keep needs a number, 1 or more");
        }
        const int keep = std::stoi(value);
        std::map<std::string, int> seen;
        const auto ids = repo.snapshot_ids();
        for (auto it = ids.rbegin(); it != ids.rend(); ++it) {
            if (++seen[repo.load_snapshot(*it).root] > keep) doomed.push_back(*it);
        }
    } else {
        for (const auto& name : names) doomed.push_back(repo.resolve_id(name));
    }
    for (const auto& id : doomed) {
        repo.remove_snapshot(id);
        std::cout << "deleted snapshot " << id << '\n';
    }
    if (!doomed.empty()) std::cout << "run prune to free the space\n";
    return 0;
}

int cmd_prune(const std::vector<std::string>& argv) {
    const Args args = parse(argv, {}, 1, 1);
    Repository repo(fs::u8path(args.positional[0]));
    const PruneStats stats = prune(repo);
    std::cout << "removed " << stats.removed << " chunks (" << format_size(stats.freed) << "), kept "
              << stats.kept << '\n';
    return 0;
}

// Exit codes: 0 all good, 1 finished with problems, 2 could not run.
int run(std::vector<std::string> argv) {
    const std::map<std::string, int (*)(const std::vector<std::string>&)> commands = {
        {"init", cmd_init},     {"backup", cmd_backup},   {"list", cmd_list},
        {"files", cmd_files},   {"diff", cmd_diff},       {"restore", cmd_restore},
        {"verify", cmd_verify}, {"forget", cmd_forget},   {"prune", cmd_prune}};

    if (argv.empty() || argv[0] == "help" || argv[0] == "--help" || argv[0] == "-h") {
        std::cout << kUsage;
        return argv.empty() ? 2 : 0;
    }
    try {
        const auto command = commands.find(argv[0]);
        if (command == commands.end()) throw UsageError("unknown command " + argv[0]);
        argv.erase(argv.begin());
        return command->second(argv);
    } catch (const UsageError& e) {
        std::cerr << "error: " << e.what() << "\nrun \"snapbox help\" to see how to use it\n";
    } catch (const std::exception& e) {
        std::cerr << "error: " << e.what() << '\n';
    }
    return 2;
}

}  // namespace

#ifdef _WIN32
int wmain(int argc, wchar_t** argv) {
    SetConsoleOutputCP(CP_UTF8);
    std::vector<std::string> args;
    for (int i = 1; i < argc; ++i) args.push_back(fs::path(argv[i]).u8string());
    return run(std::move(args));
}
#else
int main(int argc, char** argv) { return run({argv + 1, argv + argc}); }
#endif
