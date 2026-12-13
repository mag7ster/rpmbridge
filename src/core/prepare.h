#pragma once
#include "variables.h"

#include <filesystem>
#include <string>

enum class PrepareMode { normal, refresh, offline, inspect, suggest };
void prepare(std::filesystem::path file, std::filesystem::path root, PrepareMode mode, std::string key,
             const Variables& vars, const std::filesystem::path& proposal = {});
