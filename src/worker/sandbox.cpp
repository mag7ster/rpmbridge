#include "sandbox.h"

#include <fcntl.h>
#include <iostream>
#include <linux/landlock.h>
#include <sys/prctl.h>
#include <sys/syscall.h>
#include <unistd.h>

namespace {
struct Descriptor {
    int fd;

    ~Descriptor() {
        if (fd >= 0) {
            close(fd);
        }
    }
};
} // namespace

void restrict_writes(std::initializer_list<std::filesystem::path> directories) {
    const auto abi = syscall(SYS_landlock_create_ruleset, nullptr, 0, LANDLOCK_CREATE_RULESET_VERSION);
    if (abi < 3) {
        if (abi < 0 && errno != ENOSYS && errno != EOPNOTSUPP && errno != EPERM) {
            throw std::system_error(errno, std::generic_category(), "Query Landlock");
        }
        std::cerr << "rpmbridge: Landlock ABI 3 unavailable; worker writes are limited only by system "
                     "permissions.\n";
        return;
    }
    constexpr auto writes = LANDLOCK_ACCESS_FS_WRITE_FILE | LANDLOCK_ACCESS_FS_TRUNCATE |
                            LANDLOCK_ACCESS_FS_REMOVE_DIR | LANDLOCK_ACCESS_FS_REMOVE_FILE |
                            LANDLOCK_ACCESS_FS_MAKE_DIR | LANDLOCK_ACCESS_FS_MAKE_REG |
                            LANDLOCK_ACCESS_FS_MAKE_SYM | LANDLOCK_ACCESS_FS_REFER;
    landlock_ruleset_attr rules{};
    rules.handled_access_fs = writes | LANDLOCK_ACCESS_FS_MAKE_CHAR | LANDLOCK_ACCESS_FS_MAKE_BLOCK |
                              LANDLOCK_ACCESS_FS_MAKE_FIFO | LANDLOCK_ACCESS_FS_MAKE_SOCK;
    Descriptor set{static_cast<int>(syscall(SYS_landlock_create_ruleset, &rules, sizeof(rules), 0))};
    if (set.fd < 0) {
        throw std::system_error(errno, std::generic_category(), "Create Landlock ruleset");
    }
    for (const auto& path : directories) {
        if (path.empty()) {
            continue;
        }
        Descriptor dir{open(path.c_str(), O_PATH | O_CLOEXEC | O_DIRECTORY | O_NOFOLLOW)};
        if (dir.fd < 0) {
            throw std::system_error(errno, std::generic_category(), path.string());
        }
        const landlock_path_beneath_attr rule{.allowed_access = writes, .parent_fd = dir.fd};
        if (syscall(SYS_landlock_add_rule, set.fd, LANDLOCK_RULE_PATH_BENEATH, &rule, 0)) {
            throw std::system_error(errno, std::generic_category(), "Allow worker directory");
        }
    }
    if (prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) || syscall(SYS_landlock_restrict_self, set.fd, 0)) {
        throw std::system_error(errno, std::generic_category(), "Restrict worker writes");
    }
}
