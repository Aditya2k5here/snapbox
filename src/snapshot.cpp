#include "snapshot.h"

#include <algorithm>
#include <sstream>
#include <stdexcept>

#include "sha256.h"

namespace snapbox {
namespace {

const char kHeader[] = "snapbox-snapshot 1";

[[noreturn]] void bad(const std::string& why) {
    throw std::runtime_error("bad snapshot file: " + why);
}

// Newlines and tabs are separators in the file format, so names holding them
// have to be escaped.
std::string escape(const std::string& s) {
    std::string out;
    for (char c : s) {
        switch (c) {
            case '%': out += "%25"; break;
            case '\t': out += "%09"; break;
            case '\n': out += "%0A"; break;
            case '\r': out += "%0D"; break;
            default: out += c;
        }
    }
    return out;
}

std::string unescape(const std::string& s) {
    std::string out;
    for (std::size_t i = 0; i < s.size(); ++i) {
        if (s[i] != '%') {
            out += s[i];
            continue;
        }
        const std::string code = s.substr(i + 1, 2);
        if (code == "25") out += '%';
        else if (code == "09") out += '\t';
        else if (code == "0A") out += '\n';
        else if (code == "0D") out += '\r';
        else bad("unknown escape");
        i += 2;
    }
    return out;
}

bool is_chunk_id(const std::string& s) {
    return s.size() == 64 && s.find_first_not_of("0123456789abcdef") == std::string::npos;
}

std::string next_line(std::istream& in) {
    std::string line;
    if (!std::getline(in, line)) bad("ends too early");
    return line;
}

std::string rest_of(std::istream& in) {
    std::string s;
    in.get();
    std::getline(in, s);
    return s;
}

}  // namespace

bool is_safe_path(const std::string& path) {
    if (path.empty() || path.front() == '/') return false;
#ifdef _WIN32
    if (path.find_first_of("\\:") != std::string::npos) return false;
#endif
    std::istringstream parts(path);
    std::string part;
    while (std::getline(parts, part, '/')) {
        if (part.empty() || part == "." || part == "..") return false;
    }
    return path.back() != '/';
}

std::uint64_t Snapshot::total_size() const {
    std::uint64_t total = 0;
    for (const auto& e : entries) total += e.size;
    return total;
}

std::size_t Snapshot::file_count() const {
    return static_cast<std::size_t>(std::count_if(
        entries.begin(), entries.end(), [](const Entry& e) { return e.type == EntryType::File; }));
}

std::string serialize(const Snapshot& snapshot) {
    std::ostringstream out;
    out << kHeader << '\n';
    out << "root " << escape(snapshot.root) << '\n';
    out << "time " << snapshot.time << '\n';
    for (const auto& e : snapshot.entries) {
        switch (e.type) {
            case EntryType::Directory:
                out << "d " << e.mode << ' ' << escape(e.path) << '\n';
                break;
            case EntryType::Symlink:
                out << "l " << escape(e.path) << '\t' << escape(e.target) << '\n';
                break;
            case EntryType::File:
                out << "f " << e.mode << ' ' << e.mtime_ns << ' ' << e.size << ' '
                    << e.chunks.size() << ' ' << escape(e.path) << '\n';
                for (const auto& c : e.chunks) out << c.id << ' ' << c.size << '\n';
                break;
        }
    }
    std::string text = out.str();
    text += "sha256 " + sha256_hex(text.data(), text.size()) + '\n';
    return text;
}

Snapshot parse_snapshot(const std::string& text) {
    const std::size_t tail_size = 7 + 64 + 1;
    if (text.size() < tail_size) bad("too short");
    const std::size_t body_size = text.size() - tail_size;
    if (text.substr(body_size) != "sha256 " + sha256_hex(text.data(), body_size) + '\n') {
        bad("checksum does not match");
    }

    std::istringstream in(text.substr(0, body_size));
    if (next_line(in) != kHeader) bad("unknown format");

    Snapshot snap;
    std::string line = next_line(in);
    if (line.rfind("root ", 0) != 0) bad("no root");
    snap.root = unescape(line.substr(5));
    std::istringstream time_line(next_line(in));
    std::string word;
    if (!(time_line >> word >> snap.time) || word != "time") bad("no time");

    while (std::getline(in, line)) {
        std::istringstream fields(line);
        Entry e;
        char type = 0;
        fields >> type;
        if (type == 'd') {
            e.type = EntryType::Directory;
            fields >> e.mode;
            e.path = unescape(rest_of(fields));
        } else if (type == 'l') {
            e.type = EntryType::Symlink;
            const std::string rest = rest_of(fields);
            const std::size_t tab = rest.find('\t');
            if (tab == std::string::npos) bad("link without a target");
            e.path = unescape(rest.substr(0, tab));
            e.target = unescape(rest.substr(tab + 1));
        } else if (type == 'f') {
            std::size_t count = 0;
            if (!(fields >> e.mode >> e.mtime_ns >> e.size >> count)) bad("broken file entry");
            e.path = unescape(rest_of(fields));
            std::uint64_t sum = 0;
            for (std::size_t i = 0; i < count; ++i) {
                std::istringstream chunk_line(next_line(in));
                ChunkRef c;
                if (!(chunk_line >> c.id >> c.size) || !is_chunk_id(c.id)) bad("broken chunk entry");
                sum += c.size;
                e.chunks.push_back(std::move(c));
            }
            if (sum != e.size) bad("chunk sizes do not add up for " + e.path);
        } else {
            bad("unknown entry type");
        }
        if (!is_safe_path(e.path)) bad("unsafe path " + e.path);
        snap.entries.push_back(std::move(e));
    }
    return snap;
}

}  // namespace snapbox
