#pragma once
#include "variables.h"

#include <chrono>
#include <toml++/toml.hpp>

namespace rpmbridge::core {

toml::table validate(const toml::table& cfg);

void expand_variables(toml::table& cfg, const Variables& vars);
std::chrono::seconds min_release_age(const toml::table& cfg);

} // namespace rpmbridge::core
