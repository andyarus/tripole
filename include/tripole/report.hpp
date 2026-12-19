#pragma once
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace tripole {
using Bytes = std::vector<std::uint8_t>;
struct Report {
    int exit_code;
    std::string json; // Single object without newline.
};
// A valid full header determines the total frame size. No allocation.
std::size_t frame_size(const Bytes& header); // zero if invalid or too short
Report analyze(const Bytes& frame, bool timed_out = false);
Report io_error();
}
