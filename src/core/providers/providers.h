#pragma once
#include "common.h"

#include <chrono>
#include <functional>
#include <toml++/toml.hpp>
#include <vector>

namespace rpmbridge::core {
using Document = std::function<std::string(const std::string&)>;

struct Diagnostics {
    std::string project, tag;
    std::vector<std::string> candidates;
    std::string delay;
    bool tag_changed = false;
    bool html_archived = false;
};

bool archived(const std::string& body);
std::vector<Asset> discover(const toml::table& cfg, const Document& read, Diagnostics* report = nullptr,
                            std::chrono::sys_seconds now =
                                std::chrono::floor<std::chrono::seconds>(std::chrono::system_clock::now()));

std::string resolve(const std::string& base, const std::string& link);
std::string encode(const std::string& text);
std::string expand(std::string pattern, const std::string& token, const std::string& value);
void checksum(Asset& item, const toml::table& cfg, const Document& read);
std::vector<std::string> html_links(const std::string& body, const std::string& selector,
                                    const std::string& attribute);
void validate_paths(const toml::table& cfg);
void validate_expression(const std::string& path);
std::vector<Asset> latest_assets(toml::table cfg, const Document& read);
std::vector<Asset> releases(
    const toml::table& cfg, const std::string& provider, const Document& read, Diagnostics* report = nullptr,
    std::chrono::sys_seconds now = std::chrono::floor<std::chrono::seconds>(std::chrono::system_clock::now()),
    int64_t limit = 1);

} // namespace rpmbridge::core
