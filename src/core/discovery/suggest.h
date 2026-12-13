#pragma once
#include "providers/providers.h"
Asset suggest(toml::table& cfg, const Document& read, const std::string& arch);
