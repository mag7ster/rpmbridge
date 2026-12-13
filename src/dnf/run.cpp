#include "run.h"

#include "metadata.h"
#include "temporary_directory.h"

#include <array>
#include <fcntl.h>
#include <format>
#include <fstream>
#include <glib.h>
#include <libdnf5/conf/config_main.hpp>
#include <libdnf5/conf/vars.hpp>
#include <linux/openat2.h>
#include <memory>
#include <optional>
#include <pwd.h>
#include <stdexcept>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sysexits.h>
#include <unistd.h>

namespace rpmbridge::dnf::worker {
namespace fs = std::filesystem;

fs::path cache_path(const libdnf5::ConfigMain& config, const std::string& repo_id) {
    auto root = geteuid() == 0 ? fs::path("/var/cache/rpmbridge/work")
                               : fs::absolute(config.get_cachedir_option().get_value()) / "rpmbridge";
    return root / repo_id;
}

// All path components below the worker cache are untrusted, even after the child exits.
std::string output(const fs::path& path, bool optional) {
    open_how how{.flags = O_RDONLY | O_CLOEXEC | O_NONBLOCK, .resolve = RESOLVE_NO_SYMLINKS};
    int fd = static_cast<int>(syscall(SYS_openat2, AT_FDCWD, path.c_str(), &how, sizeof(how)));
    if (fd < 0) {
        if (optional && errno == ENOENT) {
            return {};
        }
        throw std::system_error(errno, std::generic_category(), path.string());
    }
    struct stat st{};
    if (fstat(fd, &st) || !S_ISREG(st.st_mode) || st.st_nlink != 1 || st.st_size > (64 << 20)) {
        close(fd);
        throw std::runtime_error("Invalid worker output: " + path.string());
    }
    std::string text(st.st_size, '\0');
    auto count = read(fd, text.data(), text.size());
    close(fd);
    if (count != st.st_size) {
        throw std::runtime_error("Incomplete worker output: " + path.string());
    }
    return text;
}

namespace {
void save(const fs::path& path, const std::string& data) {
    std::ofstream out;
    out.exceptions(std::ios::failbit | std::ios::badbit);
    out.open(path, std::ios::binary);
    out << data;
    out.close();
}

} // namespace

void snapshot(const fs::path& root, const std::string& key, const fs::path& dest) {
    auto generation = fs::read_symlink(root / (key + ".current"));
    if (generation.parent_path() != root || !generation.filename().string().starts_with("repo-")) {
        throw std::runtime_error("Invalid repository cache pointer");
    }
    auto dir = generation / "repodata";
    auto index = output(dir / "repomd.xml");
    fs::create_directory(dest / "repodata");
    for (const auto& name : metadata_files(index)) {
        if (name.empty()) {
            throw std::runtime_error("Invalid repository index");
        }
        save(dest / "repodata" / name, output(dir / name));
    }
    save(dest / "repodata/repomd.xml", index);
}

namespace {
struct Account {
    uid_t uid;
    gid_t gid;
};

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
struct Input {
    std::optional<TemporaryDirectory> tmp;
    fs::path path;

    explicit Input(const fs::path& file) : path(file) {
        if (geteuid() != 0) {
            return;
        }
        auto group = account().gid;
        tmp.emplace("/tmp/rpmbridge-input-XXXXXX");
        path = tmp->path() / file.filename();
        fs::copy_file(file, path);
        if (chown(path.c_str(), 0, group) || chmod(path.c_str(), 0640) ||
            chown(tmp->path().c_str(), 0, group) || chmod(tmp->path().c_str(), 0710)) {
            throw std::system_error(errno, std::generic_category(), "Cannot share source");
        }
    }
};

} // namespace

Variables variables(const libdnf5::Vars& vars) {
    auto get = [&](const std::string& name) {
        return vars.contains(name) ? vars.get_value(name) : std::string{};
    };
    return {get("releasever"), get("basearch")};
}

namespace {
constexpr auto executable = "/usr/libexec/rpmbridge/prepare";

// GLib takes a null-terminated array. Keep argument storage alive through the synchronous call.
bool invoke(Variables vars, bool skip_unavailable, auto... args) {
    std::string target{"--target"};
    std::string program{executable};
    std::string setpriv = "/usr/bin/setpriv", uid, gid, clear = "--clear-groups", nnp = "--no-new-privs";
    if (geteuid() == 0) {
        uid = "--reuid=" + std::to_string(account().uid);
        gid = "--regid=" + std::to_string(account().gid);
    }
    std::array<char*, sizeof...(args) + 10> argv{setpriv.data(),       uid.data(),    gid.data(),
                                                 clear.data(),         nnp.data(),    program.data(),
                                                 args.data()...,       target.data(), vars.releasever.data(),
                                                 vars.basearch.data(), nullptr};
    int status{};
    std::unique_ptr<GError, decltype(&g_error_free)> error{nullptr, g_error_free};
    if (!g_spawn_sync("/", argv.data() + (geteuid() == 0 ? 0 : 5), nullptr, G_SPAWN_DEFAULT, nullptr, nullptr,
                      nullptr, nullptr, &status, std::out_ptr(error))) {
        throw std::runtime_error(std::format("Cannot start {}: {}", executable, error->message));
    }
    if (g_spawn_check_wait_status(status, std::out_ptr(error))) {
        return true;
    }
    if (skip_unavailable && g_error_matches(error.get(), G_SPAWN_EXIT_ERROR, EX_UNAVAILABLE)) {
        return false;
    }
    throw std::runtime_error(std::format("{}: {}", executable, error->message));
}
} // namespace

using std::string_literals::operator""s;

void suggest(const Variables& vars, const std::filesystem::path& directory, const Suggestion& options) {
    TemporaryDirectory scratch("/tmp/rpmbridge-suggest-XXXXXX");
    const auto& work = scratch.path();
    workspace(work);
    invoke(vars, false, "--suggest"s, work.string(), options.url, options.provider, options.asset,
           options.tag, options.checksum_url, options.allow_unsigned ? "--allow-unsigned"s : "--signed"s);
    for (auto name : {"id", "source.toml"}) {
        save(directory / name, output(work / name));
    }
}

void validate(const Variables& vars, const std::filesystem::path& source) {
    invoke(vars, false, "--check"s, Input(source).path.string());
}

void inspect(const Variables& vars, const std::filesystem::path& source,
             const std::filesystem::path& directory, const std::filesystem::path& proposal) {
    workspace(directory);
    if (!proposal.empty()) {
        workspace(proposal.parent_path());
    }
    invoke(vars, false, "--inspect"s, Input(source).path.string(), directory.string(), proposal.string());
}

bool prepare(const Variables& vars, const std::filesystem::path& source, const std::filesystem::path& cache,
             const std::string& mode, const std::string& key, bool skip_unavailable) {
    workspace(cache);
    return invoke(vars, skip_unavailable, Input(source).path.string(), cache.string(), mode, key);
}
} // namespace rpmbridge::dnf::worker
