#pragma once
#include <array>
#include <string>
#include <string_view>

namespace rpmbridge {

std::array<std::string, 3> metadata_files(std::string_view index);
}
