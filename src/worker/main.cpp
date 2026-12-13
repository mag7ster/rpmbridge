#include <sysexits.h>
#include "net/http.hpp"
#include "profiles/profile.hpp"
#include "prepare.hpp"
#include "cache/cache.hpp"
#include "hash.hpp"
#include "config.hpp"
#include <iostream>
#include <unistd.h>
using namespace std;
namespace fs = filesystem;
int main(int argc, char **argv) {
    string mode = argc > 1 ? argv[1] : "";
    try {
        alarm(180);
        if (mode == "--check" && (argc == 3 || argc == 4)) {
            if (argc == 4)
                profile_dir = argv[3];
            validate(toml::parse_file(argv[2]));
        } else if (mode == "--suggest" && argc == 9) {
            fs::path root = argv[2];
            auto source = from_url(argv[3], argv[4]);
            if (*argv[5])
                source.insert("asset", argv[5]);
            if (*argv[6])
                source.insert("tag", argv[6]);
            toml::table cfg{{"source", source}};
            if (string_view(argv[8]) == "--allow-unsigned")
                cfg.insert("trust", toml::table{{"allow_unsigned", true}});
            if (*argv[7])
                cfg.insert("checksum", toml::table{{"provider", "file"}, {"checksum_url", argv[7]}});
            ostringstream text;
            text << cfg;
            auto file = root / "source.toml";
            writefile(file, text.str());
            prepare(file, root / "cache", "suggest", sha(text.str()));
        } else if (mode == "--inspect" && argc == 4) {
            prepare(argv[2], argv[3], "inspect", sha(readfile(argv[2])));
        } else if (argc == 5) {
            prepare(argv[1], argv[2], argv[3], argv[4]);
        } else
            throw runtime_error("Usage: prepare --check FILE | prepare FILE CACHE MODE SHA256");
        return 0;
    } catch (const SourceUnavailable &error) {
        cerr << mode << ": " << error.what() << '\n';
        return EX_UNAVAILABLE;
    } catch (const exception &error) {
        cerr << (mode == "--check" && argc >= 3 ? argv[2] : mode) << ": " << error.what() << '\n';
        return 1;
    }
}
