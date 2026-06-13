#include "sn_helper.h"

#include <esp_random.h>

namespace SnHelper {

namespace {

constexpr char kAllowedChars[] =
    "0123456789"
    "ABCDEFGHIJKLMNOPQRSTUVWXYZ"
    "abcdefghijklmnopqrstuvwxyz"
    "-_.@#";

constexpr size_t kAllowedCharCount = sizeof(kAllowedChars) - 1;

bool IsValidLength(size_t length) {
    return length > 0 && length <= kMaxLength;
}

bool IsValidChar(char ch) {
    for (size_t i = 0; i < kAllowedCharCount; ++i) {
        if (kAllowedChars[i] == ch) {
            return true;
        }
    }
    return false;
}

}  // namespace

bool IsValidSn(const std::string& sn) {
    if (!IsValidLength(sn.size())) {
        return false;
    }

    for (char ch : sn) {
        if (!IsValidChar(ch)) {
            return false;
        }
    }
    return true;
}

std::string GenerateRandomSn(size_t length) {
    if (!IsValidLength(length)) {
        return std::string();
    }

    std::string sn(length, '\0');
    for (size_t i = 0; i < length; ++i) {
        uint8_t random_byte = 0;
        esp_fill_random(&random_byte, sizeof(random_byte));
        sn[i] = kAllowedChars[random_byte % kAllowedCharCount];
    }
    return sn;
}

}  // namespace SnHelper
