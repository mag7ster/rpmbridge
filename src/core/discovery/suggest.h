#pragma once
#include "providers/providers.h"
Asset suggest(toml::table& cfg, const Document& read, const std::string& arch);
std::string release_glob(std::string name, bool tag);
