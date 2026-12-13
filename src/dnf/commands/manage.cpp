#include "manage.hpp"
#include "../run.hpp"
#include <libdnf5-cli/utils/userconfirm.hpp>
#include <filesystem>
#include <iostream>
#include <fstream>
#include <regex>
#include <sys/file.h>
#include <sys/stat.h>
namespace fs = std::filesystem;
using namespace std;
static const fs::path dir = "/etc/rpmbridge/sources.d";
static const string worker = "/usr/libexec/rpmbridge/prepare";
struct Temp {
    string path = "/tmp/rpmbridge-XXXXXX";
    Temp() {
        if (!mkdtemp(path.data()))
            throw runtime_error(strerror(errno));
    }
    ~Temp() {
        error_code ec;
        fs::remove_all(path, ec);
    }
};
void Management::run() {
    auto &config = get_context().get_base().get_config();
    if (config.get_installroot_option().get_value() != "/")
        throw runtime_error("rpmbridge management requires the host root");
    if (action == "rpmbridge")
        throw runtime_error("Select a subcommand with dnf rpmbridge --help");
    if (action == "list") {
        for (auto &entry : fs::directory_iterator(dir)) {
            auto file = entry.path().filename();
            bool off = file.string().ends_with(".toml.disabled");
            if (off)
                file = file.stem();
            if (file.extension() == ".toml")
                cout << file.stem().string() << "\t" << (off ? "disabled" : "enabled") << '\n';
        }
        return;
    }
    auto id = target->get_value().at(0);
    string package_name;
    Temp tmp;
    auto suggested = fs::path(tmp.path) / "source.toml";
    if (action == "add") {
        ::run({worker, "--suggest", tmp.path, id, provider.get_value(), asset.get_value(), tag.get_value(),
               checksum.get_value(), allow_unsigned->get_value() ? "--allow-unsigned" : "--signed"});
        ifstream result(tmp.path + "/id");
        if (!getline(result, id) || !getline(result, package_name) ||
            !regex_match(package_name, regex("[A-Za-z0-9_][A-Za-z0-9_.+-]*")))
            throw runtime_error("Invalid source ID or RPM package name");
        cout << ifstream(suggested).rdbuf() << flush;
        if (dry->get_value())
            return;
    }
    if (!regex_match(id, regex("[A-Za-z0-9_-]+")))
        throw runtime_error("Invalid source ID");
    auto on = dir / (id + ".toml"), off = dir / (id + ".toml.disabled");
    unique_ptr<FILE, decltype(&fclose)> lock(fopen(dir.c_str(), "re"), fclose);
    bool modify = action == "add" || action == "enable" || action == "disable" || action == "remove";
    if (modify && (!lock || flock(fileno(lock.get()), LOCK_EX)))
        throw runtime_error("Cannot lock source directory");
    if (fs::is_symlink(on) || fs::is_symlink(off) || (fs::exists(on) && fs::exists(off)))
        throw runtime_error("Conflicting source files or symlink: " + id);
    auto file = fs::exists(on) ? on : off;
    if (action == "add") {
        if (fs::exists(file))
            throw runtime_error("Source already exists: " + id);
        cout << "Enable " << on << "? " << flush;
        if (!libdnf5::cli::utils::userconfirm::userconfirm(config, false))
            return;
        auto staging = dir / (".add-" + to_string(getpid()));
        fs::copy_file(suggested, staging);
        try {
            fs::permissions(staging, fs::perms::owner_read | fs::perms::owner_write | fs::perms::group_read |
                                         fs::perms::others_read);
            fs::create_hard_link(staging, on);
        } catch (...) {
            fs::remove(staging);
            throw;
        }
        fs::remove(staging);
        cout << "Added repository rpmbridge-" << id << ".\nTo install the package, run\n  sudo dnf install "
             << package_name << '\n';
        return;
    }
    if (!fs::is_regular_file(file))
        throw runtime_error("Unknown source: " + id);
    if (action == "info")
        cout << file << '\n' << ifstream(file).rdbuf();
    else if (action == "validate")
        ::run({worker, "--check", file});
    else if (action == "check")
        ::run({worker, "--inspect", file, tmp.path});
    else if (action == "remove") {
        cout << "Remove " << file << "? " << flush;
        if (libdnf5::cli::utils::userconfirm::userconfirm(config, false))
            fs::remove(file);
    } else {
        auto dest = action == "enable" ? on : off;
        if (action == "enable")
            ::run({worker, "--check", file});
        if (file != dest && renameat2(AT_FDCWD, file.c_str(), AT_FDCWD, dest.c_str(), RENAME_NOREPLACE))
            throw runtime_error(strerror(errno));
    }
}
