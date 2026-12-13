#pragma once
#include "common.h"

#include <vector>

namespace rpmbridge::core {
struct GithubLayoutError : std::runtime_error {
    using std::runtime_error::runtime_error;
};

struct GithubRelease {
    std::string tag;
    bool prerelease;
};

std::vector<GithubRelease> github_releases(const std::string& body, const std::string& repo, bool& archived);
std::vector<Asset> github_assets(const std::string& body, const std::string& repo, const std::string& tag);
} // namespace rpmbridge::core
