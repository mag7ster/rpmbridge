#pragma once
#include <openssl/sha.h>
#include <string>
inline std::string sha(std::string_view data) {
    unsigned char bytes[32];
    SHA256(reinterpret_cast<const unsigned char *>(data.data()), data.size(), bytes);
    std::string result;
    for (auto b : bytes) {
        result += "0123456789abcdef"[b >> 4];
        result += "0123456789abcdef"[b & 15];
    }
    return result;
}
