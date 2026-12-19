#pragma once

#include "tripole/report.hpp"
#include <cstdint>
#include <string>

namespace tripole {

// One directory per run, one writer. Exceptions indicate that durability
// could not be confirmed (a rename may already be visible to readers).
class Archive {
public:
    explicit Archive(const std::string& root);
    ~Archive();
    Archive(const Archive&) = delete;
    Archive& operator=(const Archive&) = delete;

    void publish(const Bytes& frame, const Report& report);

private:
    int run_fd_;
    std::uint64_t seq_ = 0;
};

} // namespace tripole
