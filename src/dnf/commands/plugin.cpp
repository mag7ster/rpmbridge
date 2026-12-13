#include "manage.hpp"
#include <map>
#include <dnf5/iplugin.hpp>
#include <libdnf5/conf/vars.hpp>
using namespace dnf5;
using namespace std;

static const map<string, string> descriptions = {
    {"add", "Inspect a release and save a new source"},
    {"list", "Show enabled and disabled sources"},
    {"info", "Print a source file"},
    {"check", "Fetch and inspect RPM metadata without updating the cache"},
    {"validate", "Validate configuration offline"},
    {"enable", "Validate and enable a source"},
    {"disable", "Disable a source without deleting its configuration"},
    {"remove", "Delete a source configuration"}};
void Management::set_parent_command() {
    if (action == "rpmbridge")
        get_session().get_argument_parser().get_root_command()->register_command(
            get_argument_parser_command());
}
void Management::set_argument_parser() {
    auto cmd = get_argument_parser_command();
    if (action == "rpmbridge") {
        cmd->set_description("Manage external RPM sources");
        return;
    }
    cmd->set_description(descriptions.at(action));
    if (action != "list")
        target = make_unique<libdnf5::cli::session::StringArgumentList>(*this, action == "add" ? "URL" : "ID",
                                                                        "Source", 1);
    if (action != "add")
        return;
    dry =
        make_unique<libdnf5::cli::session::BoolOption>(*this, "dry-run", 0, "Preview without saving", false);
    allow_unsigned = make_unique<libdnf5::cli::session::BoolOption>(
        *this, "allow-unsigned", 0, "Disable RPM signature checks for this source and future updates", false);
    auto option = [&](const char *name, libdnf5::OptionString &opt, const char *desc) {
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
    if (action == "rpmbridge")
        for (auto &[name, description] : descriptions)
            register_subcommand(make_unique<Management>(get_context(), name));
}
void Management::pre_configure() { get_context().get_base().get_vars()->set("rpmbridge_management", "1"); }

class Commands final : public IPlugin {
  public:
    using IPlugin::IPlugin;
    PluginAPIVersion get_api_version() const noexcept override { return PLUGIN_API_VERSION; }
    const char *get_name() const noexcept override { return "rpmbridge"; }
    PluginVersion get_version() const noexcept override { return {0, 2, 0}; }
    const char *const *get_attributes() const noexcept override {
        static const char *attrs[] = {nullptr};
        return attrs;
    }
    const char *get_attribute(const char *) const noexcept override { return nullptr; }
    vector<unique_ptr<Command>> create_commands() override {
        vector<unique_ptr<Command>> commands;
        commands.push_back(make_unique<Management>(get_context(), "rpmbridge"));
        return commands;
    }
    void finish() noexcept override {}
};
static exception_ptr failure;
extern "C" {
PluginAPIVersion dnf5_plugin_get_api_version() { return PLUGIN_API_VERSION; }
const char *dnf5_plugin_get_name() { return "rpmbridge"; }
PluginVersion dnf5_plugin_get_version() { return {0, 2, 0}; }
IPlugin *dnf5_plugin_new_instance(ApplicationVersion, Context &ctx) {
    try {
        return new Commands(ctx);
    } catch (...) {
        failure = current_exception();
        return nullptr;
    }
}
void dnf5_plugin_delete_instance(IPlugin *p) { delete p; }
exception_ptr *dnf5_plugin_get_last_exception() { return &failure; }
}
