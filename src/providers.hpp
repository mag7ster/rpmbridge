#pragma once
#include "engine.hpp"

std::string resolve(const std::string &base, const std::string &link);
std::string encode(const std::string &text);
std::string expand(std::string pattern, const std::string &token, const std::string &value);
void checksum(Asset &item, const toml::table &cfg);
std::vector<std::string> html_links(const std::string &body, const std::string &selector,
                                    const std::string &attribute);
