#pragma once
#include <cstdint>
#include <stdexcept>
#include <string>

struct Asset {
    std::string url, digest;
    uint64_t size;
    std::string name, tag;
    std::string checksum_url;
    bool sidecar = false;
};

inline void check(bool ok, const std::string& message) {
    if (!ok) {
        throw std::runtime_error(message);
    }
}
