#include <libdnf5/plugin/iplugin.hpp>
#include <libdnf5/base/base.hpp>
#include <libdnf5/repo/repo_sack.hpp>
#include <libdnf5/repo/repo.hpp>
#include <filesystem>
#include <map>
#include <stdexcept>
#include "run.hpp"
#include "hash.hpp"
#include <toml++/toml.hpp>
#include <fstream>

namespace fs = std::filesystem;
using namespace libdnf5;
using P = Option::Priority;
static std::exception_ptr last_error;
class External final : public plugin::IPlugin {
    std::map<fs::path, repo::RepoWeakPtr> sources;

  public:
    using IPlugin::IPlugin;
    PluginAPIVersion get_api_version() const noexcept override { return PLUGIN_API_VERSION; }
    const char *get_name() const noexcept override { return "external_rpm"; }
    plugin::Version get_version() const noexcept override { return {0, 2, 0}; }
    const char *const *get_attributes() const noexcept override {
        static const char *attrs[] = {nullptr};
        return attrs;
    }
    const char *get_attribute(const char *) const noexcept override { return nullptr; }
    void post_base_setup() override {
        const fs::path dir = "/etc/dnf/external-rpm.d";
        if (!fs::exists(dir) || get_base().get_config().get_installroot_option().get_value() != "/")
            return;
        for (auto &file : fs::directory_iterator(dir)) {
            auto path = file.path();
            if (path.extension() != ".toml")
                continue;
            auto id = "external-" + path.stem().string();
            if (id == "external-" ||
                id.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-") !=
                    std::string::npos)
                throw std::runtime_error("Invalid source filename " + path.string());
            auto repo = get_base().get_repo_sack()->create_repo(id);
            auto &cfg = repo->get_config();
            cfg.get_name_option().set(P::PLUGINDEFAULT, id);
            cfg.get_enabled_option().set(P::PLUGINDEFAULT, true);
            cfg.get_pkg_gpgcheck_option().set(P::PLUGINDEFAULT, true);
            cfg.get_skip_if_unavailable_option().set(P::PLUGINDEFAULT, false);
            cfg.get_metadata_expire_option().set(P::PLUGINDEFAULT, 0);
            sources.emplace(path, repo);
        }
    }
    void repos_configured() override {
        // shortcut: --refresh expires repos after this hook, use the CLI flag until libdnf5 exposes it.
        bool refresh = false;
        std::ifstream args("/proc/self/cmdline");
        for (std::string arg; std::getline(args, arg, '\0');)
            if (arg == "--refresh")
                refresh = true;
        for (auto &[file, repo] : sources) {
            if (!repo->is_enabled())
                continue;
            auto &cfg = repo->get_config();
            auto &main = get_base().get_config();
            auto root =
                fs::absolute(main.get_cachedir_option().get_value()) / "external-rpm" / repo->get_id();
            try {
                std::ifstream input(file);
                std::string text(std::istreambuf_iterator<char>(input), {});
                auto key = sha(text);
                auto config = toml::parse(text);
                auto pin = config["trust"]["allow_unsigned"].value_or(false);
                if (pin &&
                    (config["source"]["provider"] != "direct" || config["checksum"]["provider"] != "config" ||
                     !config["checksum"]["sha256"].is_string()))
                    throw std::runtime_error(
                        "trust.allow_unsigned requires direct and pinned checksum.sha256");
                if (pin && (!cfg.get_mirrorlist_option().empty() || !cfg.get_metalink_option().empty()))
                    throw std::runtime_error("Cannot combine allow_unsigned with mirrors");
                auto mode = main.get_cacheonly_option().get_value() != "none" ? "offline"
                            : (refresh || repo->is_expired())                 ? "refresh"
                                                                              : "normal";
                run({"/usr/libexec/dnf5-external-rpm/prepare", file.string(), root.string(), mode, key});
                auto dest = fs::canonical(root / (key + ".current"));
                if (pin)
                    cfg.get_pkg_gpgcheck_option().set(P::PLUGINCONFIG, false);
                cfg.get_baseurl_option().set(P::RUNTIME, "file://" + dest.string());
            } catch (const std::exception &e) {
                throw std::runtime_error(file.string() + ": " + e.what());
            }
        }
    }
};
extern "C" {
PluginAPIVersion libdnf_plugin_get_api_version() { return PLUGIN_API_VERSION; }
const char *libdnf_plugin_get_name() { return "external_rpm"; }
plugin::Version libdnf_plugin_get_version() { return {0, 2, 0}; }
plugin::IPlugin *libdnf_plugin_new_instance(LibraryVersion, plugin::IPluginData &data, ConfigParser &) {
    try {
        return new External(data);
    } catch (...) {
        last_error = std::current_exception();
        return nullptr;
    }
}
void libdnf_plugin_delete_instance(plugin::IPlugin *p) { delete p; }
std::exception_ptr *libdnf_plugin_get_last_exception() { return &last_error; }
}
