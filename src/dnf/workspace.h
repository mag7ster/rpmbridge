#pragma once
#include "temporary_directory.h"

#include <optional>
#include <sys/types.h>

namespace rpmbridge::dnf::worker {
struct Account {
    uid_t uid;
    gid_t gid;
};

Account account();
void workspace(const std::filesystem::path& dir);

struct Input {
    std::optional<TemporaryDirectory> tmp;
    std::filesystem::path path;
    explicit Input(const std::filesystem::path& file);
};

void save(const std::filesystem::path& path, const std::string& data);
} // namespace rpmbridge::dnf::worker
