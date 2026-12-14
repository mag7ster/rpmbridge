#include "manage.h"

#include "../run.h"
#include "../workspace.h"
#include "approval.h"
#include "hash.h"
#include "lock.h"
#include "temporary_directory.h"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <libdnf5-cli/utils/userconfirm.hpp>
#include <libdnf5/conf/vars.hpp>
#include <optional>
#include <regex>
#include <sstream>
#include <sys/stat.h>
#include <system_error>
#include <toml++/toml.hpp>
#include <vector>

namespace rpmbridge::dnf::commands {

namespace fs = std::filesystem;

namespace {
const fs::path dir = "/etc/rpmbridge/sources.d";

std::string contents(const fs::path& path) {
    std::ifstream input(path);
    if (!input) {
        throw std::runtime_error("Cannot read " + path.string());
    }
    return std::string(std::istreambuf_iterator<char>(input), {});
}

void apply_repair(const fs::path& file, const std::string& original, const std::string& proposed,
                  bool dry_run, libdnf5::ConfigMain& config) {
    auto before = toml::parse(original);
    auto after = toml::parse(proposed);
    bool filter_only = false;
    for (auto key : {"asset", "tag"}) {
        auto expected = before;
        if (auto* filter = after["source"][key].as_string(); filter && expected["source"][key].is_string()) {
            expected["source"].as_table()->insert_or_assign(key, filter->get());
            filter_only |= expected == after;
        }
    }
    if (!filter_only) {
        throw std::runtime_error("Unexpected changes in worker proposal");
    }
    if (dry_run) {
        return;
    }
    std::cout << "Apply changes to " << file << "? " << std::flush;
    if (!libdnf5::cli::utils::userconfirm::userconfirm(config, false)) {
        return;
    }
    FileLock lock(dir, FileLock::Mode::exclusive);
    if (fs::is_symlink(file) || contents(file) != original) {
        throw std::runtime_error("Source changed, retry repair");
    }
    TemporaryDirectory staging(dir / ".repair-XXXXXX");
    auto next = staging.path() / "source.toml";
    std::ofstream out;
    out.exceptions(std::ios::failbit | std::ios::badbit);
    out.open(next);
    out << proposed;
    out.close();
    fs::permissions(next, fs::status(file).permissions());
    fs::rename(next, file);
}
} // namespace

void Management::run() {
    auto& config = get_context().get_base().get_config();
    if (config.get_installroot_option().get_value() != "/") {
        throw std::runtime_error("rpmbridge management requires the host root");
    }
    if (action == "rpmbridge") {
        throw std::runtime_error("Select a subcommand with dnf rpmbridge --help");
    }
    const auto vars = worker::variables(*get_context().get_base().get_vars());
    auto cache = [&](const std::string& id) { return worker::cache_path(config, "rpmbridge-" + id); };
    if (action == "list") {
        if (!get_context().get_quiet()) {
            std::cout << "ID\tState\tRepository\tStatus (" << (geteuid() == 0 ? "system" : "user")
                      << " cache)\n";
        }
        std::vector<fs::directory_entry> entries(fs::directory_iterator(dir), fs::directory_iterator{});
        std::ranges::sort(entries);
        for (const auto& entry : entries) {
            auto file = entry.path().filename();
            bool off = file.string().ends_with(".toml.disabled");
            if (off) {
                file = file.stem();
            }
            if (file.extension() == ".toml") {
                auto id = file.stem().string();
                std::string state, repository = "-";
                if (!entry.is_symlink() && entry.is_regular_file()) {
                    auto text = contents(entry.path());
                    auto key = source_key(text, vars);
                    try {
                        auto config = toml::parse(text);
                        repository = config["trust"]["allow_unsigned"].value_or(false) ? "rpmbridge-unsigned"
                                                                                       : "rpmbridge";
                    } catch (const toml::parse_error&) {
                        state = "Invalid TOML";
                    }
                    std::istringstream input(worker::output(cache(id) / (key + ".status"), true));
                    if (state.empty()) {
                        std::getline(input, state);
                    }
                }
                std::cout << id << "\t" << (off ? "disabled" : "enabled") << '\t' << repository << '\t'
                          << (state.empty() ? "Unchecked" : state) << '\n';
            }
        }
        return;
    }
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
        auto generated = contents(tmp->path() / "source.toml");
        auto suggestion = toml::parse(generated);
        if (suggestion["source"]["package"].value_or(std::string{}) != package_name ||
            suggestion["trust"]["allow_unsigned"].value_or(false) != allow_unsigned->get_value() ||
            suggestion.contains("metadata")) {
            throw std::runtime_error("Unexpected trust or download policy in worker output");
        }
        std::cout << generated << std::flush;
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
        std::cout << "Added source " << id << ".\nTo install the package, run\n  sudo dnf install "
                  << package_name << '\n';
        return;
    }
    if (!fs::is_regular_file(file)) {
        throw std::runtime_error("Unknown source: " + id);
    }
    if (action == "approve") {
        if (geteuid() != 0 || config.get_assumeyes_option().get_value()) {
            throw std::runtime_error("Run sudo dnf rpmbridge approve without -y to review the checksum");
        }
        FileLock guard(dir, FileLock::Mode::exclusive);
        std::cout << "Download one complete RPM for " << id << " to calculate its SHA-256? " << std::flush;
        if (!libdnf5::cli::utils::userconfirm::userconfirm(config, false)) {
            return;
        }
        TemporaryDirectory scratch("/tmp/rpmbridge-XXXXXX");
        worker::approve(vars, file, scratch.path());
        auto record = toml::parse(worker::output(scratch.path() / "approval.toml"));
        validate_approval(record);
        TemporaryDirectory stage(approved_cache / ".approve-XXXXXX");
        auto rpm = stage.path() / "package.rpm";
        auto digest = worker::copy_rpm(scratch.path() / "approved.rpm", rpm);
        if (digest != record["sha256"].value_or(std::string{})) {
            throw std::runtime_error("Staged RPM digest mismatch");
        }
        std::cout << record << "\n"
                  << fs::file_size(rpm)
                  << " bytes. A local hash does not verify the publisher. DNF will check the "
                     "signature.\nTrust these bytes and replace the previous approval? "
                  << std::flush;
        if (!libdnf5::cli::utils::userconfirm::userconfirm(config, false)) {
            return;
        }
        TemporaryDirectory staging(approvals / ".approve-XXXXXX");
        auto next = staging.path() / "approval.toml";
        std::ostringstream text;
        text << record << '\n';
        worker::save(next, text.str());
        if (chown(next.c_str(), 0, worker::account().gid)) {
            throw std::system_error(errno, std::generic_category(), "Cannot share approval with worker");
        }
        auto permissions = fs::perms::owner_read | fs::perms::owner_write | fs::perms::group_read;
        fs::permissions(next, permissions | (fs::status(file).permissions() & fs::perms::others_read));
        fs::permissions(rpm, fs::perms::owner_read | fs::perms::owner_write);
        fs::rename(rpm, approved_cache / (id + ".rpm"));
        fs::rename(next, approvals / (id + ".toml"));
        std::cout << "Approved " << id << ". Retry the DNF transaction.\n";
        return;
    }
    if (action == "info") {
        std::cout << file << '\n' << std::ifstream(file).rdbuf();
    } else if (action == "validate") {
        worker::validate(vars, file);
        read_approval(file);
    } else if (action == "check") {
        FileLock guard(dir, FileLock::Mode::shared);
        worker::inspect(vars, file, cache(id));
        worker::maintain(cache(id).parent_path());
    } else if (action == "repair") {
        TemporaryDirectory scratch("/tmp/rpmbridge-XXXXXX");
        auto proposal = scratch.path() / "proposal.toml";
        auto original = contents(file);
        {
            FileLock guard(dir, FileLock::Mode::shared);
            worker::inspect(vars, file, cache(id), proposal);
            worker::maintain(cache(id).parent_path());
        }
        auto proposed = worker::output(proposal, true);
        if (proposed.empty()) {
            std::cout << "No unambiguous filter change available.\n";
            return;
        }
        apply_repair(file, original, proposed, dry->get_value(), config);
    } else if (action == "remove") {
        std::cout << "Remove " << file << "? " << std::flush;
        if (libdnf5::cli::utils::userconfirm::userconfirm(config, false)) {
            fs::remove(approvals / (id + ".toml"));
            fs::remove(approved_cache / (id + ".rpm"));
            fs::remove(file);
            auto root = cache(id);
            if (fs::is_directory(fs::symlink_status(root))) {
                // Only the unprivileged worker traverses cache contents.
                worker::maintain(root.parent_path());
                std::error_code error;
                fs::remove(root, error);
                if (error) {
                    std::cerr << "Source removed but cache cleanup failed: " << error.message() << '\n';
                }
            }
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

} // namespace rpmbridge::dnf::commands
