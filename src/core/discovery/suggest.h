#pragma once
#include "providers/providers.h"

namespace rpmbridge::core {
Asset suggest(toml::table& cfg, const Document& read, const std::string& arch);
std::string release_glob(std::string name, bool tag);

} // namespace rpmbridge::core
