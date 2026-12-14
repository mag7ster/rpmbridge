#pragma once
#include "approval.h"
#include "hash.h"

#include <chrono>
#include <sstream>

namespace rpmbridge {
inline constexpr auto generation_lifetime = std::chrono::hours(1);

inline std::filesystem::path profile_path(std::string id, const std::filesystem::path& override_dir = {}) {
    if (id == "codeberg" || id == "gitea") {
        id = "forgejo";
    }
    if (!override_dir.empty()) {
        return override_dir / (id + ".toml");
    }
    auto local = std::filesystem::path("/etc/rpmbridge/profiles.d") / (id + ".toml");
    return std::filesystem::exists(local)
               ? local
               : std::filesystem::path("/usr/share/rpmbridge/profiles") / (id + ".toml");
}

inline std::string generation_prefix(std::string_view mapping) {
    return mapping.empty() ? "repo-" : "repo-v2-" + sha(mapping) + "-";
}

inline std::string generation_mapping(const toml::table& profile, bool manual, const toml::table& approval) {
    std::ostringstream mapping;
    if (!profile.empty()) {
        mapping << profile;
    }
    if (manual) {
        mapping << "\nmanual-v1\n" << approval;
    }
    return mapping.str();
}
} // namespace rpmbridge
