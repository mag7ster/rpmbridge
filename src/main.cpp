#include "prepare.hpp"
#include "config.hpp"
#include <iostream>
#include <string_view>
#include <unistd.h>

int main(int argc, char **argv) {
    const bool check_only = argc == 3 && std::string_view(argv[1]) == "--check";
    if (!check_only && argc != 5) {
        std::cerr << "Usage: prepare --check FILE | prepare FILE CACHE MODE SHA256\n";
        return 2;
    }
    const char *file = argv[check_only ? 2 : 1];
    try {
        if (check_only) {
            validate(toml::parse_file(file));
        } else {
            alarm(180);
            prepare(file, argv[2], argv[3], argv[4]);
        }
        return 0;
    } catch (const std::exception &error) {
        std::cerr << file << ": " << error.what() << '\n';
        return 1;
    }
}
