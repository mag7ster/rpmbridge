#pragma once
#include "variables.h"

#include <filesystem>
#include <string>

namespace libdnf5 {
class Vars;
class ConfigMain;
} // namespace libdnf5

namespace rpmbridge::dnf::worker {
std::filesystem::path cache_path(const libdnf5::ConfigMain& config, const std::string& repo_id);
std::string output(const std::filesystem::path& path, bool optional = false);

void snapshot(const std::filesystem::path& root, const std::string& key, const std::filesystem::path& dest);
void maintain(const std::filesystem::path& parent);
Variables variables(const libdnf5::Vars& vars);

struct Suggestion {
    std::string url, provider, asset, tag, checksum_url;
    bool allow_unsigned;
};

void suggest(const Variables& vars, const std::filesystem::path& directory, const Suggestion& options);
void approve(const Variables& vars, const std::filesystem::path& source,
             const std::filesystem::path& directory);
std::string copy_rpm(const std::filesystem::path& source, const std::filesystem::path& dest);
void validate(const Variables& vars, const std::filesystem::path& source);
void inspect(const Variables& vars, const std::filesystem::path& source,
             const std::filesystem::path& directory, const std::filesystem::path& proposal = {});
[[nodiscard]] bool prepare(const Variables& vars, const std::filesystem::path& source,
                           const std::filesystem::path& cache, const std::string& mode,
                           const std::string& key, bool skip_unavailable);
} // namespace rpmbridge::dnf::worker
