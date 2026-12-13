#pragma once
#include "providers/providers.h"
#include "variables.h"

#include <filesystem>

namespace rpmbridge::core {

class Cache;

void review_candidates(const Diagnostics& report, const toml::table& cfg, const Document& read, Cache& cache,
                       const Variables& vars, const std::string& previous, const std::string& text,
                       const std::filesystem::path& proposal);

} // namespace rpmbridge::core
