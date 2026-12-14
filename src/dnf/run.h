#pragma once
#include "variables.h"

#include <filesystem>
#include <functional>
#include <set>
#include <string>
#include <vector>

namespace libdnf5 {
class Base;
class Vars;
class ConfigMain;
} // namespace libdnf5

namespace rpmbridge::dnf::worker {
// Only the CLI has a Context. Other libdnf5 clients retain normal preparation.
using MetadataRequest = std::function<bool(const libdnf5::Base&)>;
MetadataRequest& metadata_request();

std::filesystem::path cache_path(const libdnf5::ConfigMain& config, const std::string& repo_id);
std::string output(const std::filesystem::path& path, bool optional = false);

struct Collection {
    std::string identity;
    std::set<std::string> available;
    bool changed = false;
};

Collection collect(std::vector<std::filesystem::path>& files, const std::filesystem::path& parent,
                   const std::filesystem::path& inputs, const Variables& vars, const std::string& mode,
                   bool allow_unsigned, bool skip);

std::string snapshot(const std::filesystem::path& generation, const std::filesystem::path& dest);
std::string aggregate(const std::filesystem::path& inputs, const std::filesystem::path& root,
                      const std::string& identity, const std::filesystem::path& dest);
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
