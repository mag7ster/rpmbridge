#pragma once
#include "lock.h"
#include "prepare.h"
#include "temporary_directory.h"

#include <chrono>
#include <filesystem>
#include <optional>
#include <stdexcept>
#include <string>

namespace rpmbridge::core {

class Cache {
    std::filesystem::path current;
    std::optional<FileLock> lock;
    std::optional<TemporaryDirectory> staging;
    std::string prefix;
    std::string github_token;
    mutable bool warned_about_quota = false;

public:
    const std::filesystem::path root;

    [[nodiscard]] const std::filesystem::path& workdir() const {
        if (!staging) {
            throw std::logic_error("Cache refresh not started");
        }
        return staging->path();
    }

    Cache(const std::filesystem::path& root, const std::string& key);
    Cache(const Cache&) = delete;
    static bool complete(const std::filesystem::path& repo);

    void authenticate_github(std::string token) { github_token = std::move(token); }

    bool begin(PrepareMode mode, std::string_view profile = {});
    std::filesystem::path generation(const std::string& identity) const;
    std::string document(const std::string& url, std::chrono::seconds lifetime = {}) const;
    void publish(const std::filesystem::path& dest) const;
};

inline constexpr uintmax_t source_budget = 64ULL << 20;
inline constexpr uintmax_t total_budget = 512ULL << 20;
void trim_source(const std::filesystem::path& root, const std::filesystem::path& current);
void maintain(const std::filesystem::path& parent, uintmax_t budget = total_budget,
              const std::filesystem::path& sources = {});
void writefile(const std::filesystem::path& path, std::string_view data);
std::string readfile(std::filesystem::path path);

} // namespace rpmbridge::core
