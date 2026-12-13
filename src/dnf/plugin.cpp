#include "hash.h"
#include "lock.h"
#include "run.h"
#include "temporary_directory.h"

#include <array>
#include <deque>
#include <filesystem>
#include <format>
#include <fstream>
#include <future>
#include <iostream>
#include <libdnf5/base/base.hpp>
#include <libdnf5/conf/vars.hpp>
#include <libdnf5/plugin/iplugin.hpp>
#include <libdnf5/repo/repo.hpp>
#include <libdnf5/repo/repo_sack.hpp>
#include <map>
#include <stdexcept>
#include <toml++/toml.hpp>
#include <unistd.h>
#include <vector>

namespace fs = std::filesystem;
using namespace libdnf5;
using P = Option::Priority;
static std::exception_ptr last_error;

class Rpmbridge final : public plugin::IPlugin {
    std::map<fs::path, repo::RepoWeakPtr> sources;

    std::deque<TemporaryDirectory> snapshots;

public:
    using IPlugin::IPlugin;

    PluginAPIVersion get_api_version() const noexcept override { return PLUGIN_API_VERSION; }

    const char* get_name() const noexcept override { return "rpmbridge"; }

    plugin::Version get_version() const noexcept override { return {0, 2, 0}; }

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
            cfg.get_skip_if_unavailable_option().set(P::PLUGINDEFAULT, true);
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
            std::future<bool> available;
        };

        std::deque<PendingSource> jobs;
        auto finish_one = [&] {
            auto job = std::move(jobs.front());
            jobs.pop_front();
            if (!job.available.get()) {
                std::cerr << std::format("Skipping unavailable repository {} for this operation.\n",
                                         job.repo->get_id());
                job.repo->disable();
                return;
            }
            FileLock reader(job.root, FileLock::Mode::shared);
            auto& snapshot = snapshots.emplace_back("/tmp/rpmbridge-repo-XXXXXX");
            worker::snapshot(job.root, job.key, snapshot.path());
            auto dest = snapshot.path();
            auto& options = job.repo->get_config();
            if (job.allow_unsigned) {
                options.get_pkg_gpgcheck_option().set(P::PLUGINCONFIG, false);
            }
            options.get_baseurl_option().set(P::RUNTIME, "file://" + dest.string());
        };
        const auto vars = worker::variables(*get_base().get_vars());
        for (auto& [file, repo] : sources) {
            if (!repo->is_enabled()) {
                continue;
            }
            auto& cfg = repo->get_config();
            auto& main = get_base().get_config();
            auto root =
                (geteuid() == 0 ? fs::path("/var/cache/rpmbridge/work")
                                : fs::absolute(main.get_cachedir_option().get_value()) / "rpmbridge") /
                repo->get_id();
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
                auto mode = main.get_cacheonly_option().get_value() != "none" ? "offline"
                            : (refresh || repo->is_expired())                 ? "refresh"
                                                                              : "normal";
                bool skip = cfg.get_skip_if_unavailable_option().get_value();
                auto task = std::async(std::launch::async, [file = file, root, mode, key, skip, vars] {
                    try {
                        return worker::prepare(vars, file, root, mode, key, skip);
                    } catch (const std::exception& e) {
                        throw std::runtime_error(file.string() + ": " + e.what());
                    }
                });
                jobs.push_back({repo, std::move(root), std::move(key), allow_unsigned, std::move(task)});
            } catch (const std::exception& e) {
                throw std::runtime_error(file.string() + ": " + e.what());
            }
            if (jobs.size() == 4) {
                finish_one();
            }
        }
        while (!jobs.empty()) {
            finish_one();
        }
    }
};

extern "C" {
PluginAPIVersion libdnf_plugin_get_api_version() {
    return PLUGIN_API_VERSION;
}

const char* libdnf_plugin_get_name() {
    return "rpmbridge";
}

plugin::Version libdnf_plugin_get_version() {
    return {0, 2, 0};
}

plugin::IPlugin* libdnf_plugin_new_instance(LibraryVersion, plugin::IPluginData& data, ConfigParser&) {
    try {
        return new Rpmbridge(data);
    } catch (...) {
        last_error = std::current_exception();
        return nullptr;
    }
}

void libdnf_plugin_delete_instance(plugin::IPlugin* p) {
    delete p;
}

std::exception_ptr* libdnf_plugin_get_last_exception() {
    return &last_error;
}
}
