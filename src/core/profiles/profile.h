#pragma once
#include <filesystem>
#include <toml++/toml.hpp>

namespace rpmbridge::core {
inline std::filesystem::path profile_dir;
toml::table profile(std::string id);
toml::table from_url(std::string url, std::string provider);

} // namespace rpmbridge::core
