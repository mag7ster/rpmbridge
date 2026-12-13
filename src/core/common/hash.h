#pragma once
#include "variables.h"

#include <array>
#include <openssl/sha.h>
#include <string>
#include <string_view>

namespace rpmbridge {

inline std::string sha(std::string_view data) {
    std::array<unsigned char, SHA256_DIGEST_LENGTH> bytes{};
    SHA256(reinterpret_cast<const unsigned char*>(data.data()), data.size(), bytes.data());
    std::string result;
    result.reserve(bytes.size() * 2);
    for (auto b : bytes) {
        result += "0123456789abcdef"[b >> 4];
        result += "0123456789abcdef"[b & 15];
    }
    return result;
}

inline std::string source_key(std::string_view text, const Variables& vars) {
    if (!text.contains("${")) {
        return sha(text);
    }
    return sha(std::string(text) + '\0' + vars.releasever + '\0' + vars.basearch);
}

} // namespace rpmbridge
