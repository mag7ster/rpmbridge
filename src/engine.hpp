#pragma once
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <stdexcept>
#include <string>
#include <vector>
#include <toml++/toml.hpp>

struct Asset {
    std::string url, digest;
    uint64_t size;
};
struct RangeError : std::runtime_error {
    using std::runtime_error::runtime_error;
};
inline void check(bool ok, const std::string &message) {
    if (!ok)
        throw std::runtime_error(message);
}
std::string readfile(std::filesystem::path path);
std::string fetch(const std::string &url, size_t limit = 8388608, std::string range = "", uint64_t total = 0,
                  FILE *out = nullptr);
void validate(const toml::table &cfg);
std::vector<Asset> discover(const toml::table &cfg);
void probe(Asset &asset, const std::string &header);
