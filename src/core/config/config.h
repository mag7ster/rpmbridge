#pragma once
#include "variables.h"

#include <toml++/toml.hpp>

void validate(const toml::table& cfg);

void expand_variables(toml::table& cfg, const Variables& vars);
