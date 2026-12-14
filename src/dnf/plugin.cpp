#include "approval.h"
#include "hash.h"
#include "lock.h"
#include "run.h"
#include "temporary_directory.h"

#include <array>
#include <deque>
#include <filesystem>
#include <fstream>
#include <libdnf5/base/base.hpp>
#include <libdnf5/base/transaction.hpp>
#include <libdnf5/base/transaction_package.hpp>
#include <libdnf5/conf/vars.hpp>
#include <libdnf5/plugin/iplugin.hpp>
#include <libdnf5/repo/repo.hpp>
#include <libdnf5/repo/repo_sack.hpp>
#include <libdnf5/rpm/package.hpp>
#include <map>
#include <sstream>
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
    struct Group {
        repo::RepoWeakPtr repo;
        std::vector<fs::path> files;
        std::map<std::string, std::string> owners;
    };

    std::map<std::string, Group> groups;

    std::deque<TemporaryDirectory> snapshots;

public:
    using IPlugin2_1::IPlugin2_1;

    void goal_resolved(const base::Transaction& transaction) override {
        std::map<fs::path, std::string> destinations;
        for (auto& item : transaction.get_transaction_packages()) {
            auto pkg = item.get_package();
            auto repo = pkg.get_repo_id();
            auto group = groups.find(repo);
            if (group == groups.end()) {
                continue;
            }
            auto digest = pkg.get_checksum().get_checksum();
            auto owner = group->second.owners.find(digest);
            if (owner == group->second.owners.end()) {
                throw std::runtime_error("Unknown RPM origin for " + pkg.get_nevra());
            }
            auto& id = owner->second;
            if (digest.starts_with(pending_prefix)) {
                throw std::runtime_error(pkg.get_nevra() +
                                         " has no approved SHA-256. Run sudo dnf rpmbridge approve " + id);
            }
            fs::path dest = pkg.get_package_path();
            auto [existing, unique] = destinations.emplace(dest, id);
            if (!unique) {
                throw std::runtime_error("RPM download filename conflict between " + existing->second +
                                         " and " + id + ": " + dest.filename().string());
            }
            auto cached = approved_cache / (id + ".rpm");
            if (geteuid() != 0 || !fs::exists(cached) || pkg.is_available_locally()) {
                continue;
            }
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
            const auto& path = file.path();
            if (path.extension() != ".toml") {
                continue;
            }
            if (file.is_symlink() || !file.is_regular_file()) {
                throw std::runtime_error("Expected regular source file: " + path.string());
            }
            auto id = path.stem().string();
            if (id.empty() ||
                id.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-") !=
                    std::string::npos) {
                throw std::runtime_error("Invalid source filename " + path.string());
            }
            auto config = toml::parse_file(path.string());
            auto group =
                config["trust"]["allow_unsigned"].value_or(false) ? "rpmbridge-unsigned" : "rpmbridge";
            auto [it, added] = groups.try_emplace(group);
            if (added) {
                auto repo = get_base().get_repo_sack()->create_repo(group);
                auto& cfg = repo->get_config();
                cfg.get_name_option().set(P::PLUGINDEFAULT, group);
                cfg.get_enabled_option().set(P::PLUGINDEFAULT, true);
                cfg.get_pkg_gpgcheck_option().set(P::PLUGINDEFAULT, true);
                cfg.get_metadata_expire_option().set(P::PLUGINDEFAULT, 0);
                it->second.repo = repo;
            }
            it->second.files.push_back(path);
        }
    }

    void repos_configured() override {
        const auto& request = worker::metadata_request();
        if (groups.empty() || (request && !request(get_base()))) {
            return;
        }
        // shortcut: --refresh expires repos after this hook, use the CLI flag until libdnf5 exposes it.
        bool refresh = false;
        std::ifstream args("/proc/self/cmdline");
        for (std::string arg; std::getline(args, arg, '\0');) {
            refresh |= arg == "--refresh";
        }
        auto& main = get_base().get_config();
        const auto vars = worker::variables(*get_base().get_vars());
        const std::string mode = main.get_cacheonly_option().get_value() != "none" ? "offline"
                                 : refresh                                         ? "refresh"
                                                                                   : "normal";
        FileLock sources_guard("/etc/rpmbridge/sources.d", FileLock::Mode::shared);
        const auto parent = worker::cache_path(main, "").parent_path();
        bool changed = false;
        std::map<std::string, std::string> nevras;
        for (auto& [name, group] : groups) {
            if (!group.repo->is_enabled()) {
                continue;
            }
            bool allow_unsigned = name == "rpmbridge-unsigned";
            auto& options = group.repo->get_config();
            bool skip = options.get_skip_if_unavailable_option().get_value();
            if (!options.get_mirrorlist_option().empty() || !options.get_metalink_option().empty()) {
                throw std::runtime_error("Cannot combine rpmbridge or allow_unsigned with mirrors");
            }
            TemporaryDirectory inputs("/tmp/rpmbridge-inputs-XXXXXX");
            auto result =
                worker::collect(group.files, parent, inputs.path(), vars, mode, allow_unsigned, skip);
            changed |= result.changed;
            if (result.available.empty()) {
                group.repo->disable();
                continue;
            }
            auto dest = snapshots.emplace_back("/tmp/rpmbridge-repo-XXXXXX").path();
            auto root = worker::cache_path(main, "merged-" + name);
            std::istringstream manifest(worker::aggregate(inputs.path(), root, sha(result.identity), dest));
            for (std::string digest, id, nevra; manifest >> digest;) {
                if (!(manifest >> id >> nevra) || !result.available.contains(id) || digest.size() != 64 ||
                    digest.find_first_not_of("0123456789abcdef") != std::string::npos) {
                    throw std::runtime_error("Invalid aggregate manifest");
                }
                auto [it, added] = nevras.emplace(nevra, id);
                if (!added) {
                    throw std::runtime_error("Conflicting RPM " + nevra + " in " + it->second + " and " + id);
                }
                if (!group.owners.emplace(digest, id).second) {
                    throw std::runtime_error("Duplicate package digest in " + name);
                }
            }
            if (allow_unsigned) {
                options.get_pkg_gpgcheck_option().set(P::PLUGINCONFIG, false);
            }
            if (mode == "offline") {
                group.repo->set_sync_strategy(repo::Repo::SyncStrategy::TRY_CACHE);
            }
            options.get_baseurl_option().set(P::RUNTIME, "file://" + dest.string());
        }
        if (changed) {
            worker::maintain(parent);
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
