#pragma once

#include <array>
#include <cstdint>
#include <string>

namespace snp_contest {

std::array<uint8_t, 32> sha256(const std::string& data);
std::array<uint8_t, 32> hmacSha256(const std::string& key, const std::string& message);
std::string toHex(const uint8_t* data, size_t len);
std::string fromHex(const std::string& hex);

} // namespace snp_contest
