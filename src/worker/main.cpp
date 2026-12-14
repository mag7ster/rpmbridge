#include "cache/cache.h"
#include "config.h"
#include "hash.h"
#include "net/http.h"
#include "prepare.h"
#include "profiles/profile.h"
#include "rpm/rpm.h"
#include "sandbox.h"

#include <algorithm>
#include <iostream>
#include <sstream>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sysexits.h>
#include <system_error>
#include <unistd.h>

namespace {
void limit_resource(int resource, rlim_t limit) {
    rlimit current{};
    if (getrlimit(resource, &current) != 0) {
        throw std::system_error(errno, std::generic_category(), "Read worker limits");
    }
    current.rlim_max = current.rlim_cur = std::min(current.rlim_cur, limit);
    if (setrlimit(resource, &current) != 0) {
        throw std::system_error(errno, std::generic_category(), "Set worker limits");
    }
}
} // namespace

int main(int argc, char** argv) {
    namespace core = rpmbridge::core;
    namespace fs = std::filesystem;
    std::string mode = argc > 1 ? argv[1] : "";
    try {
        umask(0077);
        alarm(180);
        limit_resource(RLIMIT_CPU, 120);
        limit_resource(RLIMIT_FSIZE, 2ULL << 30);
        // AddressSanitizer reserves a large virtual shadow mapping.
#if defined(__has_feature)
#if __has_feature(address_sanitizer)
#define RPMBRIDGE_ASAN
#endif
#endif
#if !defined(__SANITIZE_ADDRESS__) && !defined(RPMBRIDGE_ASAN)
        limit_resource(RLIMIT_AS, 1ULL << 30);
#endif
        rpmbridge::Variables vars;
        if (argc >= 5 && std::string_view(argv[argc - 3]) == "--target") {
            vars = {argv[argc - 2], argv[argc - 1]};
            argc -= 3;
        }
        if (mode == "--merge" && argc == 5) {
            fs::create_directories(argv[3]);
            restrict_writes({argv[3]});
            core::merge(argv[2], argv[3], argv[4]);
        } else if (mode == "--prune" && argc == 3) {
            restrict_writes({argv[2]});
            core::maintain(argv[2], core::total_budget, "/etc/rpmbridge/sources.d");
        } else if (mode == "--check" && (argc == 3 || argc == 4)) {
            restrict_writes({});
            if (argc == 4) {
                core::profile_dir = argv[3];
            }
            auto cfg = toml::parse_file(argv[2]);
            core::expand_variables(cfg, vars);
            core::validate(cfg);
        } else if (mode == "--suggest" && argc == 9) {
            fs::path root = argv[2];
            restrict_writes({root});
            auto source = core::from_url(argv[3], argv[4]);
            if (*argv[5]) {
                source.insert("asset", argv[5]);
            }
            if (*argv[6]) {
                source.insert("tag", argv[6]);
            }
            toml::table cfg{{"source", source}};
            if (std::string_view(argv[8]) == "--allow-unsigned") {
                cfg.insert("trust", toml::table{{"allow_unsigned", true}});
            }
            if (*argv[7]) {
                cfg.insert("checksum", toml::table{{"provider", "file"}, {"checksum_url", argv[7]}});
            }
            std::ostringstream text;
            text << cfg;
            auto file = root / "source.toml";
            core::writefile(file, text.str());
            core::prepare(file, root / "cache", core::PrepareMode::suggest,
                          rpmbridge::source_key(text.str(), vars), vars);
        } else if ((mode == "--inspect" || mode == "--approve") && argc == 5) {
            fs::create_directories(argv[3]);
            restrict_writes({argv[3], fs::path(argv[4]).parent_path()});
            core::prepare(argv[2], argv[3],
                          mode == "--approve" ? core::PrepareMode::approve : core::PrepareMode::inspect,
                          rpmbridge::source_key(core::readfile(argv[2]), vars), vars, argv[4]);
        } else if (argc == 5) {
            const std::string_view action = argv[3];
            if (action != "normal" && action != "refresh" && action != "offline") {
                throw std::invalid_argument("Expected normal, refresh or offline");
            }
            fs::create_directories(argv[2]);
            restrict_writes({argv[2]});
            auto policy = action == "normal"    ? core::PrepareMode::normal
                          : action == "offline" ? core::PrepareMode::offline
                                                : core::PrepareMode::refresh;
            core::prepare(argv[1], argv[2], policy, argv[4], vars);
        } else {
            throw std::runtime_error("Usage: prepare --check FILE | prepare FILE CACHE MODE SHA256");
        }
        return 0;
    } catch (const core::SourceUnavailable& error) {
        std::cerr << mode << ": " << error.what() << '\n';
        return EX_UNAVAILABLE;
    } catch (const std::exception& error) {
        std::cerr << (mode == "--check" && argc >= 3 ? argv[2] : mode) << ": " << error.what() << '\n';
        return 1;
    }
}
