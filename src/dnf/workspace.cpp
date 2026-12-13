#include "workspace.h"

#include <array>
#include <fcntl.h>
#include <pwd.h>
#include <sys/stat.h>
#include <unistd.h>

namespace rpmbridge::dnf::worker {
namespace fs = std::filesystem;

Account account() {
    static const Account result = [] {
        passwd entry{}, *found = nullptr;
        std::array<char, 16384> buf{};
        if (getpwnam_r("rpmbridge", &entry, buf.data(), buf.size(), &found) || !found || !entry.pw_uid ||
            !entry.pw_gid) {
            throw std::runtime_error("Missing or invalid rpmbridge system account");
        }
        return Account{entry.pw_uid, entry.pw_gid};
    }();
    return result;
}

void workspace(const fs::path& dir) {
    if (geteuid() != 0) {
        return;
    }
    auto user = account();
    fs::create_directories(dir);
    int fd = open(dir.c_str(), O_NOFOLLOW | O_DIRECTORY | O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        throw std::system_error(errno, std::generic_category(), dir.string());
    }
    if (fchmod(fd, 0700) || fchown(fd, user.uid, user.gid)) {
        auto error = errno;
        close(fd);
        throw std::system_error(error, std::generic_category(), dir.string());
    }
    close(fd);
}

// Give the worker a read-only copy even for root-only source files.
Input::Input(const fs::path& file) : path(file) {
    if (geteuid() != 0) {
        return;
    }
    auto group = account().gid;
    tmp.emplace("/tmp/rpmbridge-input-XXXXXX");
    path = tmp->path() / file.filename();
    fs::copy_file(file, path);
    if (chown(path.c_str(), 0, group) || chmod(path.c_str(), 0640) || chown(tmp->path().c_str(), 0, group) ||
        chmod(tmp->path().c_str(), 0710)) {
        throw std::system_error(errno, std::generic_category(), "Cannot share source");
    }
}

} // namespace rpmbridge::dnf::worker
