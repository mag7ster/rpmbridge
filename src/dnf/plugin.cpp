#include "approval.h"
#include "hash.h"
#include "lock.h"
#include "run.h"
#include "temporary_directory.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <deque>
#include <filesystem>
#include <format>
#include <fstream>
#include <future>
#include <iostream>
#include <libdnf5/base/base.hpp>
#include <libdnf5/base/transaction.hpp>
#include <libdnf5/base/transaction_package.hpp>
#include <libdnf5/conf/vars.hpp>
#include <libdnf5/plugin/iplugin.hpp>
#include <libdnf5/repo/repo.hpp>
#include <libdnf5/repo/repo_sack.hpp>
#include <libdnf5/rpm/package.hpp>
#include <map>
#include <stdexcept>
#include <toml++/toml.hpp>
#include <unistd.h>
#include <vector>

namespace rpmbridge::dnf {

namespace fs = std::filesystem;
using namespace libdnf5;
using P = Option::Priority;

namespace {
std::exception_ptr last_error;

class Rpmbridge final : public plugin::IPlugin2_1 {
    std::map<fs::path, repo::RepoWeakPtr> sources;

    std::deque<TemporaryDirectory> snapshots;

public:
    using IPlugin2_1::IPlugin2_1;

    void goal_resolved(const base::Transaction& transaction) override {
        for (auto& item : transaction.get_transaction_packages()) {
            auto pkg = item.get_package();
            auto repo = pkg.get_repo_id();
            if (!repo.starts_with("rpmbridge-")) {
                continue;
            }
            auto id = repo.substr(10);
            if (!sources.contains(fs::path("/etc/rpmbridge/sources.d") / (id + ".toml"))) {
                continue;
            }
            auto digest = pkg.get_checksum().get_checksum();
            if (digest.starts_with(pending_prefix)) {
                throw std::runtime_error(pkg.get_nevra() +
                                         " has no approved SHA-256. Run sudo dnf rpmbridge approve " + id);
            }
            auto cached = approved_cache / (id + ".rpm");
            if (geteuid() != 0 || !fs::exists(cached) || pkg.is_available_locally()) {
                continue;
            }
            fs::path dest = pkg.get_package_path();
            if (dest.parent_path() != fs::path(pkg.get_repo()->get_cachedir()) / "packages" ||
                dest.filename() == "." || dest.filename() == ".." || dest.filename().empty()) {
                continue;
            }
            fs::create_directories(dest.parent_path());
            TemporaryDirectory tmp(dest.parent_path() / ".rpmbridge-XXXXXX");
            auto copy = tmp.path() / "package.rpm";
            if (worker::copy_rpm(cached, copy) == digest) {
                fs::rename(copy, dest);
            }
        }
    }

    PluginAPIVersion get_api_version() const noexcept override { return PLUGIN_API_VERSION; }

    const char* get_name() const noexcept override { return "rpmbridge"; }

    plugin::Version get_version() const noexcept override {
        return {RPMBRIDGE_MAJOR, RPMBRIDGE_MINOR, RPMBRIDGE_PATCH};
    }

    const char* const* get_attributes() const noexcept override {
        static constexpr std::array<const char*, 1> attrs{};
        return attrs.data();
    }

    const char* get_attribute(const char*) const noexcept override { return nullptr; }

    void post_base_setup() override {

        auto vars = get_base().get_vars();
        if (vars->contains("rpmbridge_management") &&
            vars->get("rpmbridge_management").priority == Vars::Priority::RUNTIME) {
            return;
        }
        const fs::path dir = "/etc/rpmbridge/sources.d";
        if (!fs::exists(dir) || get_base().get_config().get_installroot_option().get_value() != "/") {
            return;
        }
        for (auto& file : fs::directory_iterator(dir)) {
            auto path = file.path();
            if (path.extension() != ".toml") {
                continue;
            }
            if (file.is_symlink() || !file.is_regular_file()) {
                throw std::runtime_error("Expected regular source file: " + path.string());
            }
            auto id = "rpmbridge-" + path.stem().string();
            if (id == "rpmbridge-" ||
                id.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-") !=
                    std::string::npos) {
                throw std::runtime_error("Invalid source filename " + path.string());
            }
            auto repo = get_base().get_repo_sack()->create_repo(id);
            auto& cfg = repo->get_config();
            cfg.get_name_option().set(P::PLUGINDEFAULT, id);
            cfg.get_enabled_option().set(P::PLUGINDEFAULT, true);
            cfg.get_pkg_gpgcheck_option().set(P::PLUGINDEFAULT, true);
            cfg.get_metadata_expire_option().set(P::PLUGINDEFAULT, 0);
            sources.emplace(path, repo);
        }
    }

    void repos_configured() override {

        // shortcut: --refresh expires repos after this hook, use the CLI flag until libdnf5 exposes it.
        bool refresh = false;
        std::ifstream args("/proc/self/cmdline");
        for (std::string arg; std::getline(args, arg, '\0');) {
            if (arg == "--refresh") {
                refresh = true;
            }
        }

        // Only the helper processes run concurrently. All libdnf5 access stays on this thread.
        struct PendingSource {
            repo::RepoWeakPtr repo;
            fs::path root;
            std::string key;
            bool allow_unsigned;
            fs::path file;
            std::string mode;
            bool skip;
            bool available = false;
            bool changed = false;
        };

        if (sources.empty()) {
            return;
        }
        FileLock sources_guard("/etc/rpmbridge/sources.d", FileLock::Mode::shared);
        std::vector<PendingSource> jobs;
        const auto vars = worker::variables(*get_base().get_vars());
        for (auto& [file, repo] : sources) {
            if (!repo->is_enabled()) {
                continue;
            }
            auto& cfg = repo->get_config();
            auto& main = get_base().get_config();
            auto root = worker::cache_path(main, repo->get_id());
            try {
                std::ifstream input(file);
                std::string text(std::istreambuf_iterator<char>(input), {});
                auto key = source_key(text, vars);
                auto config = toml::parse(text);
                auto allow_unsigned = config["trust"]["allow_unsigned"].value_or(false);
                if (allow_unsigned &&
                    (!cfg.get_mirrorlist_option().empty() || !cfg.get_metalink_option().empty())) {
                    throw std::runtime_error("Cannot combine allow_unsigned with mirrors");
                }
                // DNF expires the local snapshot on every operation. Only an explicit
                // refresh should bypass the worker's independent freshness check.
                auto mode = main.get_cacheonly_option().get_value() != "none" ? "offline"
                            : refresh                                         ? "refresh"
                                                                              : "normal";
                bool skip = cfg.get_skip_if_unavailable_option().get_value();
                jobs.push_back({repo, std::move(root), std::move(key), allow_unsigned, file, mode, skip});
            } catch (const std::exception& e) {
                throw std::runtime_error(file.string() + ": " + e.what());
            }
        }
        std::atomic_size_t next{};
        std::vector<std::future<void>> workers;
        for (size_t i = 0; i < jobs.size() && i < 4; ++i) {
            workers.push_back(std::async(std::launch::async, [&] {
                for (auto index = next++; index < jobs.size(); index = next++) {
                    auto& job = jobs[index];
                    try {
                        std::error_code ec;
                        const auto before = fs::last_write_time(job.root, ec);
                        job.available =
                            worker::prepare(vars, job.file, job.root, job.mode, job.key, job.skip);
                        job.changed = job.mode != "offline" &&
                                      (!job.available || before != fs::last_write_time(job.root, ec));
                    } catch (const std::exception& e) {
                        throw std::runtime_error(job.file.string() + ": " + e.what());
                    }
                }
            }));
        }
        for (auto& task : workers) {
            task.get();
        }
        for (auto& job : jobs) {
            if (!job.available) {
                std::cerr << std::format("Skipping unavailable repository {} for this operation.\n",
                                         job.repo->get_id());
                job.repo->disable();
                continue;
            }
            FileLock reader(job.root, FileLock::Mode::shared);
            auto& snapshot = snapshots.emplace_back("/tmp/rpmbridge-repo-XXXXXX");
            worker::snapshot(job.root, job.key, snapshot.path());
            auto dest = snapshot.path();
            auto& options = job.repo->get_config();
            if (job.allow_unsigned) {
                options.get_pkg_gpgcheck_option().set(P::PLUGINCONFIG, false);
            }
            if (job.mode == "offline" && options.get_mirrorlist_option().empty() &&
                options.get_metalink_option().empty()) {
                // The worker has already required a cache hit. DNF can read the fresh local snapshot.
                job.repo->set_sync_strategy(repo::Repo::SyncStrategy::TRY_CACHE);
            }
            options.get_baseurl_option().set(P::RUNTIME, "file://" + dest.string());
        }
        if (std::ranges::any_of(jobs, &PendingSource::changed)) {
            worker::maintain(jobs.front().root.parent_path());
        }
    }
};

} // namespace

} // namespace rpmbridge::dnf

extern "C" {

libdnf5::PluginAPIVersion libdnf_plugin_get_api_version() {
    return libdnf5::PLUGIN_API_VERSION;
}

const char* libdnf_plugin_get_name() {
    return "rpmbridge";
}

libdnf5::plugin::Version libdnf_plugin_get_version() {
    return {RPMBRIDGE_MAJOR, RPMBRIDGE_MINOR, RPMBRIDGE_PATCH};
}

libdnf5::plugin::IPlugin* libdnf_plugin_new_instance(libdnf5::LibraryVersion,
                                                     libdnf5::plugin::IPluginData& data,
                                                     libdnf5::ConfigParser&) {
    try {
        return new rpmbridge::dnf::Rpmbridge(data);
    } catch (...) {
        rpmbridge::dnf::last_error = std::current_exception();
        return nullptr;
    }
}

void libdnf_plugin_delete_instance(libdnf5::plugin::IPlugin* p) {
    delete p;
}

std::exception_ptr* libdnf_plugin_get_last_exception() {
    return &rpmbridge::dnf::last_error;
}
}
