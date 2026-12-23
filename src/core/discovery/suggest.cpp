#include "suggest.h"

#include <iostream>
#include <regex>

namespace rpmbridge::core {

Asset suggest(toml::table& cfg, const Document& read, const std::string& arch) {
    auto& source = *cfg["source"].as_table();
    auto candidates = releases(cfg, source["provider"].value_or(std::string{}), read);
    check(!candidates.empty(), "No RPM found. Check --tag and --asset");
    if (!source.contains("asset")) {
        static const std::regex other(
            "(^|[._-])(x86_64|x86-64|amd64|arm64|aarch64|i[3-6]86|ppc64le|s390x|riscv64|src|"
            "nosrc|debuginfo|debugsource)(?=[._-]|$)");
        std::erase_if(candidates, [&](const Asset& a) {
            for (std::sregex_iterator it(a.name.begin(), a.name.end(), other), end; it != end; ++it) {
                auto token = (*it)[2].str();
                if (token != arch && !(arch == "x86_64" && (token == "amd64" || token == "x86-64")) &&
                    !(arch == "aarch64" && token == "arm64")) {
                    return true;
                }
            }
            return false;
        });
    }
    check(!candidates.empty(), "No native RPM found. Specify --asset");
    if (candidates.size() != 1) {
        std::string names;
        for (auto& a : candidates) {
            if (names.size() < 1024) {
                names += " " + a.name;
            }
        }
        throw std::runtime_error("Multiple RPMs. Select one with --asset:" + names);
    }
    auto item = candidates.front();
    if (!source.contains("asset")) {
        source.insert("asset", release_glob(item.name, false));
    }
    if (!source.contains("tag")) {
        source.insert("tag", release_glob(item.tag, true));
    }
    for (auto key : {"asset", "tag"}) {
        auto pattern = source[key].value_or(std::string{});
        if (pattern.find_first_of("*?[") == std::string::npos) {
            std::cerr << "Exact source." << key << " filter may prevent future updates: " << pattern << '\n';
        }
    }
    checksum(item, cfg, read);
    if (item.digest.empty()) {
        cfg.insert("trust", toml::table{});
        cfg["trust"].as_table()->insert_or_assign("missing_checksum", "manual");
    }
    auto matches = latest_assets(cfg, read);
    check(matches.size() == 1 && matches.front().url == item.url && matches.front().tag == item.tag &&
              matches.front().digest == item.digest,
          "Ambiguous generated filters. Specify --asset and --tag");
    return item;
}

std::string release_glob(std::string name, bool tag) {
    check(name.find_first_of("*?[\\\r\n") == std::string::npos,
          "Unusual filename or tag. Specify globs manually");
    std::smatch m;
    if (std::regex_search(name, m, std::regex("([0-9]+([.][0-9]+)+|[0-9]{8})(-[0-9]+)?"))) {
        name.replace(m.position(), m.length(), "*");
    } else if (tag && std::regex_search(name, m, std::regex("[0-9]+$"))) {
        name.replace(m.position(), std::string::npos, "*");
    }
    return name;
}

} // namespace rpmbridge::core
