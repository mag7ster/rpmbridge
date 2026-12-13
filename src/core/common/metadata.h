#pragma once
#include <array>
#include <string>
#include <string_view>

namespace rpmbridge {

inline std::array<std::string, 3> metadata_files(std::string_view index) {
    std::array<std::string, 3> names{"-primary.xml.gz", "-filelists.xml.gz", "-other.xml.gz"};
    for (auto& suffix : names) {
        auto end = index.find(suffix);
        if (end == std::string_view::npos || end < 64) {
            return {};
        }
        auto digest = index.substr(end - 64, 64);
        if (digest.find_first_not_of("0123456789abcdef") != std::string_view::npos) {
            return {};
        }
        suffix.insert(0, digest);
    }
    return names;
}

} // namespace rpmbridge
