#include "manage.h"

#include "../run.h"
#include "lock.h"
#include "temporary_directory.h"

#include <filesystem>
#include <fstream>
#include <iostream>
#include <libdnf5-cli/utils/userconfirm.hpp>
#include <libdnf5/conf/vars.hpp>
#include <optional>
#include <regex>
#include <sys/stat.h>
#include <system_error>

namespace fs = std::filesystem;

static const fs::path dir = "/etc/rpmbridge/sources.d";

void Management::run() {
    auto& config = get_context().get_base().get_config();
    if (config.get_installroot_option().get_value() != "/") {
        throw std::runtime_error("rpmbridge management requires the host root");
    }
    if (action == "rpmbridge") {
        throw std::runtime_error("Select a subcommand with dnf rpmbridge --help");
    }
    if (action == "list") {
        for (auto& entry : fs::directory_iterator(dir)) {
            auto file = entry.path().filename();
            bool off = file.string().ends_with(".toml.disabled");
            if (off) {
                file = file.stem();
            }
            if (file.extension() == ".toml") {
                std::cout << file.stem().string() << "\t" << (off ? "disabled" : "enabled") << '\n';
            }
        }
        return;
    }
    const auto vars = worker::variables(*get_context().get_base().get_vars());
    auto id = target->get_value().at(0);
    std::string package_name;
    std::optional<TemporaryDirectory> tmp;
    if (action == "add") {
        tmp.emplace("/tmp/rpmbridge-XXXXXX");
        worker::suggest(vars, tmp->path(),
                        {.url = id,
                         .provider = provider.get_value(),
                         .asset = asset.get_value(),
                         .tag = tag.get_value(),
                         .checksum_url = checksum.get_value(),
                         .allow_unsigned = allow_unsigned->get_value()});
        std::ifstream result(tmp->path() / "id");
        if (!std::getline(result, id) || !std::getline(result, package_name) ||
            !std::regex_match(package_name, std::regex("[A-Za-z0-9_][A-Za-z0-9_.+-]*"))) {
            throw std::runtime_error("Invalid source ID or RPM package name");
        }
        std::cout << std::ifstream(tmp->path() / "source.toml").rdbuf() << std::flush;
        if (dry->get_value()) {
            return;
        }
    }
    if (!std::regex_match(id, std::regex("[A-Za-z0-9_-]+"))) {
        throw std::runtime_error("Invalid source ID");
    }
    auto on = dir / (id + ".toml"), off = dir / (id + ".toml.disabled");
    std::optional<FileLock> lock;
    if (action == "add" || action == "enable" || action == "disable" || action == "remove") {
        lock.emplace(dir, FileLock::Mode::exclusive);
    }
    if (fs::is_symlink(on) || fs::is_symlink(off) || (fs::exists(on) && fs::exists(off))) {
        throw std::runtime_error("Conflicting source files or symlink: " + id);
    }
    auto file = fs::exists(on) ? on : off;
    if (tmp) {
        if (fs::exists(file)) {
            throw std::runtime_error("Source already exists: " + id);
        }
        std::cout << "Enable " << on << "? " << std::flush;
        if (!libdnf5::cli::utils::userconfirm::userconfirm(config, false)) {
            return;
        }
        auto staging = dir / (".add-" + std::to_string(getpid()));
        fs::copy_file(tmp->path() / "source.toml", staging);
        try {
            fs::permissions(staging, fs::perms::owner_read | fs::perms::owner_write | fs::perms::group_read |
                                         fs::perms::others_read);
            fs::create_hard_link(staging, on);
        } catch (...) {
            fs::remove(staging);
            throw;
        }
        fs::remove(staging);
        std::cout << "Added repository rpmbridge-" << id
                  << ".\nTo install the package, run\n  sudo dnf install " << package_name << '\n';
        return;
    }
    if (!fs::is_regular_file(file)) {
        throw std::runtime_error("Unknown source: " + id);
    }
    if (action == "info") {
        std::cout << file << '\n' << std::ifstream(file).rdbuf();
    } else if (action == "validate") {
        worker::validate(vars, file);
    } else if (action == "check") {
        TemporaryDirectory scratch("/tmp/rpmbridge-XXXXXX");
        worker::inspect(vars, file, scratch.path());
    } else if (action == "remove") {
        std::cout << "Remove " << file << "? " << std::flush;
        if (libdnf5::cli::utils::userconfirm::userconfirm(config, false)) {
            fs::remove(file);
        }
    } else {
        auto dest = action == "enable" ? on : off;
        if (action == "enable") {
            worker::validate(vars, file);
        }
        if (file != dest && renameat2(AT_FDCWD, file.c_str(), AT_FDCWD, dest.c_str(), RENAME_NOREPLACE)) {
            throw std::system_error(errno, std::generic_category(), "Cannot rename source");
        }
    }
}
