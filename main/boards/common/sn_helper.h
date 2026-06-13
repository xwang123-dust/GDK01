#pragma once

#include <cstddef>
#include <string>

namespace SnHelper {

constexpr size_t kMaxLength = 32;
constexpr size_t kDefaultTestLength = 16;

bool IsValidSn(const std::string& sn);
std::string GenerateRandomSn(size_t length);

}  // namespace SnHelper
