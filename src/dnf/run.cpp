#include "run.h"

#include "workspace.h"

#include <array>
#include <format>
#include <glib.h>
#include <iostream>
#include <libdnf5/conf/config_main.hpp>
#include <libdnf5/conf/vars.hpp>
#include <memory>
#include <stdexcept>
#include <sysexits.h>
#include <unistd.h>

namespace rpmbridge::dnf::worker {
namespace fs = std::filesystem;

fs::path cache_path(const libdnf5::ConfigMain& config, const std::string& repo_id) {
    auto root = geteuid() == 0 ? fs::path("/var/cache/rpmbridge/work")
                               : fs::absolute(config.get_cachedir_option().get_value()) / "rpmbridge";
    return root / repo_id;
}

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

void maintain(const fs::path& parent) {
    try {
        invoke({}, false, "--prune"s, parent.string());
    } catch (const std::exception& e) {
        std::cerr << "rpmbridge: cache maintenance skipped: " << e.what() << '\n';
    }
}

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

void approve(const Variables& vars, const fs::path& source, const fs::path& directory) {
    workspace(directory);
    invoke(vars, false, "--approve"s, Input(source).path.string(), directory.string(), ""s);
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
