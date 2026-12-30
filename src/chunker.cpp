#include "chunker.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <stdexcept>
#include <vector>

namespace snapbox {
namespace {

// A cut needs 18 zero bits, so one turns up every 256 KiB on average.
constexpr int kCutBits = 18;
constexpr std::size_t kWindow = 64;

// These values decide where files are cut. Changing the seed means old and new
// backups will no longer share chunks.
std::array<std::uint64_t, 256> make_gear_table() {
    std::array<std::uint64_t, 256> table{};
    std::uint64_t seed = 0x736e6170626f7831;
    for (auto& value : table) {
        seed += 0x9e3779b97f4a7c15;
        std::uint64_t z = seed;
        z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9;
        z = (z ^ (z >> 27)) * 0x94d049bb133111eb;
        value = z ^ (z >> 31);
    }
    return table;
}

const std::array<std::uint64_t, 256> kGear = make_gear_table();

}  // namespace

std::size_t find_cut(const unsigned char* data, std::size_t size) {
    if (size <= kMinChunk) return size;
    const std::size_t end = std::min(size, kMaxChunk);

    // Each shift pushes old bytes out, so the hash only depends on the last 64
    // bytes. Fill that window first, then start looking for a cut.
    std::uint64_t hash = 0;
    for (std::size_t i = kMinChunk - kWindow; i < kMinChunk; ++i) hash = (hash << 1) + kGear[data[i]];
    for (std::size_t i = kMinChunk; i < end; ++i) {
        if ((hash >> (64 - kCutBits)) == 0) return i;
        hash = (hash << 1) + kGear[data[i]];
    }
    return end;
}

void split_stream(std::istream& in,
                  const std::function<void(const unsigned char*, std::size_t)>& sink) {
    std::vector<unsigned char> buffer(4 * kMaxChunk);
    std::size_t begin = 0, end = 0;
    bool eof = false;

    while (true) {
        if (!eof && end - begin < kMaxChunk) {
            std::memmove(buffer.data(), buffer.data() + begin, end - begin);
            end -= begin;
            begin = 0;
            in.read(reinterpret_cast<char*>(buffer.data() + end),
                    static_cast<std::streamsize>(buffer.size() - end));
            end += static_cast<std::size_t>(in.gcount());
            if (in.bad()) throw std::runtime_error("read error");
            eof = in.eof();
        }
        if (begin == end) return;
        const std::size_t n = find_cut(buffer.data() + begin, end - begin);
        sink(buffer.data() + begin, n);
        begin += n;
    }
}

}  // namespace snapbox
