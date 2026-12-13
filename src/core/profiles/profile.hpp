#pragma once
#include <toml++/toml.hpp>
#include <filesystem>
inline std::filesystem::path profile_dir = "/usr/share/rpmbridge/profiles";
toml::table profile(std::string id);
toml::table from_url(std::string url, std::string provider);
