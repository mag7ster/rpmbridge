#pragma once
#include "variables.h"

#include <filesystem>
#include <string>

namespace libdnf5 {
class Vars;
}

namespace worker {
Variables variables(const libdnf5::Vars& vars);

struct Suggestion {
    std::string url, provider, asset, tag, checksum_url;
    bool allow_unsigned;
};

void suggest(const Variables& vars, const std::filesystem::path& directory, const Suggestion& options);
void validate(const Variables& vars, const std::filesystem::path& source);
void inspect(const Variables& vars, const std::filesystem::path& source,
             const std::filesystem::path& directory, const std::filesystem::path& proposal = {});
[[nodiscard]] bool prepare(const Variables& vars, const std::filesystem::path& source,
                           const std::filesystem::path& cache, const std::string& mode,
                           const std::string& key, bool skip_unavailable);
} // namespace worker
