#include "cache/cache.h"
#include "config.h"
#include "hash.h"
#include "net/http.h"
#include "prepare.h"
#include "profiles/profile.h"

#include <iostream>
#include <sstream>
#include <sysexits.h>
#include <unistd.h>

namespace fs = std::filesystem;

int main(int argc, char** argv) {
    std::string mode = argc > 1 ? argv[1] : "";
    try {
        alarm(180);
        Variables vars;
        if (argc >= 5 && std::string_view(argv[argc - 3]) == "--target") {
            vars = {argv[argc - 2], argv[argc - 1]};
            argc -= 3;
        }
        if (mode == "--check" && (argc == 3 || argc == 4)) {
            if (argc == 4) {
                profile_dir = argv[3];
            }
            auto cfg = toml::parse_file(argv[2]);
            expand_variables(cfg, vars);
            validate(cfg);
        } else if (mode == "--suggest" && argc == 9) {
            fs::path root = argv[2];
            auto source = from_url(argv[3], argv[4]);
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
            writefile(file, text.str());
            prepare(file, root / "cache", PrepareMode::suggest, source_key(text.str(), vars), vars);
        } else if (mode == "--inspect" && argc == 5) {
            prepare(argv[2], argv[3], PrepareMode::inspect, source_key(readfile(argv[2]), vars), vars,
                    argv[4]);
        } else if (argc == 5) {
            const std::string_view action = argv[3];
            if (action != "normal" && action != "refresh" && action != "offline") {
                throw std::invalid_argument("Expected normal, refresh or offline");
            }
            auto policy = action == "normal"    ? PrepareMode::normal
                          : action == "offline" ? PrepareMode::offline
                                                : PrepareMode::refresh;
            prepare(argv[1], argv[2], policy, argv[4], vars);
        } else {
            throw std::runtime_error("Usage: prepare --check FILE | prepare FILE CACHE MODE SHA256");
        }
        return 0;
    } catch (const SourceUnavailable& error) {
        std::cerr << mode << ": " << error.what() << '\n';
        return EX_UNAVAILABLE;
    } catch (const std::exception& error) {
        std::cerr << (mode == "--check" && argc >= 3 ? argv[2] : mode) << ": " << error.what() << '\n';
        return 1;
    }
}
