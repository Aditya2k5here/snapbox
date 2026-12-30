#pragma once

#include <cstddef>
#include <functional>
#include <istream>

namespace snapbox {

constexpr std::size_t kMinChunk = 64 * 1024;
constexpr std::size_t kMaxChunk = 1024 * 1024;

// Length of the first chunk in data. Returns size if no cut point is found.
std::size_t find_cut(const unsigned char* data, std::size_t size);

// Reads the stream to the end and calls sink once per chunk, in order.
void split_stream(std::istream& in,
                  const std::function<void(const unsigned char*, std::size_t)>& sink);

}  // namespace snapbox
