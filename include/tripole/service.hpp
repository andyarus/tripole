#pragma once
#include <string>
#include <cstdint>
namespace tripole {
int serve(std::uint16_t port, const std::string& archive, int timeout_ms);
}
