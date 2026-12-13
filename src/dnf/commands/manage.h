#pragma once
#include <dnf5/context.hpp>
#include <libdnf5/conf/option_string.hpp>

namespace rpmbridge::dnf::commands {

struct Management : dnf5::Command {
    Management(dnf5::Context& ctx, const std::string& name) : Command(ctx, name), action(name) {}

    std::string action;
    std::unique_ptr<libdnf5::cli::session::StringArgumentList> target;
    std::unique_ptr<libdnf5::cli::session::BoolOption> dry, allow_unsigned;
    libdnf5::OptionString provider{""}, asset{""}, tag{""}, checksum{""};
    void set_parent_command() override;
    void set_argument_parser() override;
    void register_subcommands() override;
    void pre_configure() override;
    void run() override;
};

} // namespace rpmbridge::dnf::commands
