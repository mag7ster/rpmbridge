#include "../run.h"
#include "manage.h"

#include <array>
#include <dnf5/iplugin.hpp>
#include <libdnf5/conf/vars.hpp>
#include <map>

namespace rpmbridge::dnf::commands {
using namespace dnf5;

namespace {
const std::map<std::string, std::string> descriptions = {
    {"add", "Inspect a release and save a new source"},
    {"list", "Show enabled and disabled sources"},
    {"info", "Print a source file"},
    {"approve", "Download and confirm one signed RPM without a published checksum"},
    {"check", "Inspect RPM metadata and diagnose source changes"},
    {"repair", "Review and apply a release filter change"},
    {"validate", "Validate configuration offline"},
    {"enable", "Validate and enable a source"},
    {"disable", "Disable a source without deleting its configuration"},
    {"remove", "Delete a source configuration"}};

} // namespace

void Management::set_parent_command() {
    if (action == "rpmbridge") {
        get_session().get_argument_parser().get_root_command()->register_command(
            get_argument_parser_command());
    }
}

void Management::set_argument_parser() {
    auto cmd = get_argument_parser_command();
    if (action == "rpmbridge") {
        cmd->set_description("Manage external RPM sources");
        return;
    }
    cmd->set_description(descriptions.at(action));
    if (action != "list") {
        target = std::make_unique<libdnf5::cli::session::StringArgumentList>(
            *this, action == "add" ? "URL" : "ID",
            action == "add" ? "HTTPS project URL" : "Source ID from dnf rpmbridge list", 1);
    }
    if (action != "add" && action != "repair") {
        return;
    }
    dry = std::make_unique<libdnf5::cli::session::BoolOption>(*this, "dry-run", 0, "Preview without saving",
                                                              false);
    if (action == "repair") {
        return;
    }
    allow_unsigned = std::make_unique<libdnf5::cli::session::BoolOption>(
        *this, "allow-unsigned", 0, "Disable RPM signature checks for this source and future updates", false);
    auto option = [&](const char* name, libdnf5::OptionString& opt, const char* desc) {
        auto arg = get_session().get_argument_parser().add_new_named_arg(name);
        arg->set_long_name(name);
        arg->set_description(desc);
        arg->set_has_value(true);
        arg->link_value(&opt);
        cmd->register_named_arg(arg);
    };
    option("provider", provider, "Release profile for self-hosted platforms");
    option("asset", asset, "RPM filename glob");
    option("tag", tag, "Release tag glob");
    option("checksum-url", checksum, "SHA-256 manifest URL or relative path");
}

void Management::register_subcommands() {
    if (action == "rpmbridge") {
        for (auto& [name, description] : descriptions) {
            register_subcommand(std::make_unique<Management>(get_context(), name));
        }
    }
}

void Management::pre_configure() {
    get_context().get_base().get_vars()->set("rpmbridge_management", "1");
}

namespace {
class Commands final : public IPlugin {
public:
    explicit Commands(Context& context) : IPlugin(context) {
        worker::metadata_request() = [&context](const libdnf5::Base& base) {
            return &context.get_base() != &base ||
                   context.get_load_available_repos() != Context::LoadAvailableRepos::NONE;
        };
    }

    ~Commands() override { worker::metadata_request() = {}; }

    PluginAPIVersion get_api_version() const noexcept override { return PLUGIN_API_VERSION; }

    const char* get_name() const noexcept override { return "rpmbridge"; }

    PluginVersion get_version() const noexcept override {
        return {RPMBRIDGE_MAJOR, RPMBRIDGE_MINOR, RPMBRIDGE_PATCH};
    }

    const char* const* get_attributes() const noexcept override {
        static constexpr std::array<const char*, 1> attrs{};
        return attrs.data();
    }

    const char* get_attribute(const char*) const noexcept override { return nullptr; }

    std::vector<std::unique_ptr<Command>> create_commands() override {
        std::vector<std::unique_ptr<Command>> commands;
        commands.push_back(std::make_unique<Management>(get_context(), "rpmbridge"));
        return commands;
    }

    void finish() noexcept override {}
};

std::exception_ptr failure;
} // namespace

} // namespace rpmbridge::dnf::commands

extern "C" {

dnf5::PluginAPIVersion dnf5_plugin_get_api_version() {
    return dnf5::PLUGIN_API_VERSION;
}

const char* dnf5_plugin_get_name() {
    return "rpmbridge";
}

dnf5::PluginVersion dnf5_plugin_get_version() {
    return {RPMBRIDGE_MAJOR, RPMBRIDGE_MINOR, RPMBRIDGE_PATCH};
}

dnf5::IPlugin* dnf5_plugin_new_instance(dnf5::ApplicationVersion, dnf5::Context& ctx) {
    try {
        return new rpmbridge::dnf::commands::Commands(ctx);
    } catch (...) {
        rpmbridge::dnf::commands::failure = std::current_exception();
        return nullptr;
    }
}

void dnf5_plugin_delete_instance(dnf5::IPlugin* p) {
    delete p;
}

std::exception_ptr* dnf5_plugin_get_last_exception() {
    return &rpmbridge::dnf::commands::failure;
}
}
