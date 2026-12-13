#pragma once
#include "variables.h"

#include <filesystem>
#include <string>

namespace rpmbridge::core {

enum class PrepareMode { normal, refresh, offline, inspect, suggest, approve };
void prepare(std::filesystem::path file, std::filesystem::path root, PrepareMode mode, std::string key,
             const Variables& vars, const std::filesystem::path& proposal = {});

} // namespace rpmbridge::core
