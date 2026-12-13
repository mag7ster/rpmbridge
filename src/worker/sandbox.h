#pragma once
#include <filesystem>
#include <initializer_list>

void restrict_writes(std::initializer_list<std::filesystem::path> directories);
