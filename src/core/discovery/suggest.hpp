#pragma once
#include "providers/providers.hpp"
Asset suggest(toml::table &cfg, const Document &read, const std::string &arch);
