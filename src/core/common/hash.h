#pragma once
#include <array>
#include <openssl/sha.h>
#include <string>
#include <string_view>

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
