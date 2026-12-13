#pragma once
#include <filesystem>
#include <string>

namespace worker {
struct Suggestion {
    std::string url, provider, asset, tag, checksum_url;
    bool allow_unsigned;
};

void suggest(const std::filesystem::path& directory, const Suggestion& options);
void validate(const std::filesystem::path& source);
void inspect(const std::filesystem::path& source, const std::filesystem::path& directory);
[[nodiscard]] bool prepare(const std::filesystem::path& source, const std::filesystem::path& cache,
                           const std::string& mode, const std::string& key, bool skip_unavailable);
} // namespace worker
