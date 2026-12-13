#include "prepare.h"

#include "cache/cache.h"
#include "config.h"
#include "discovery/suggest.h"
#include "hash.h"
#include "providers/providers.h"
#include "rpm/rpm.h"

#include <format>
#include <iostream>
#include <set>
#include <sstream>
#include <sys/utsname.h>

namespace fs = std::filesystem;

void prepare(fs::path file, fs::path root, PrepareMode mode, std::string key) {
    auto text = readfile(file);
    check(key == sha(text), "Configuration changed, retry");
    auto cfg = toml::parse(text);
    validate(cfg);
    Cache cache(root, key);
    if (!cache.begin(mode)) {
        return;
    }
    auto read = [&](const std::string& url) { return cache.document(url); };
    std::vector<Asset> assets;
    utsname machine{};
    if (mode == PrepareMode::suggest) {
        check(uname(&machine) == 0, "Cannot determine architecture");
        assets.push_back(suggest(cfg, read, machine.machine));
        validate(cfg);
        std::ostringstream output;
        output << cfg << '\n';
        writefile(file, output.str());
    } else {
        assets = discover(cfg, read);
    }
    check(!assets.empty() && assets.size() <= 100, "Expected 1-100 RPMs, check source.asset and source.tag");
    cr_package_parser_init();
    cr_xml_dump_init();
    std::vector<Package> packages;
    std::set<std::string> names;
    std::string identity;
    const bool inspect = mode == PrepareMode::inspect || mode == PrepareMode::suggest;
    const bool allow_unsigned = cfg["trust"]["allow_unsigned"].value_or(false);
    if (inspect && allow_unsigned) {
        std::cerr
            << "Warning: RPM signature checks disabled for all packages and future updates from this source. "
               "A compromised source can replace both an RPM and its SHA-256.\n";
    }
    for (auto& asset : assets) {
        if (allow_unsigned) {
            check(!asset.digest.empty(), "trust.allow_unsigned requires an external SHA-256 for each RPM");
        }
        auto p = package(asset, cache, cfg["metadata"]["allow_full_download"].value_or(false), inspect);
        std::unique_ptr<char, decltype(&g_free)> name{cr_package_nevra(p.get()), g_free};
        check(name != nullptr, "Missing RPM NEVRA");
        check(names.insert(name.get()).second, "Duplicate NEVRA, narrow source.asset");
        if (inspect) {
            std::cerr << name.get() << "  " << asset.url << '\n';
            if (mode == PrepareMode::suggest) {
                check(std::string_view(p->arch) == machine.machine || std::string_view(p->arch) == "noarch",
                      "Selected RPM does not match the host architecture");
                std::string id = p->name;
                for (auto& c : id) {
                    if (!std::isalnum(static_cast<unsigned char>(c)) && c != '-') {
                        c = '_';
                    }
                }
                writefile(file.parent_path() / "id", id + "\n" + p->name + "\n");
                std::cerr << "Source ID: " << id << '\n';
            }
        }

        identity += std::format("{} {} {}\n", p->pkgId, p->size_package, asset.url);
        packages.push_back(std::move(p));
    }
    auto dest = root / ("repo-" + sha(identity));
    if (!fs::exists(dest)) {
        repository(cache.workdir() / "repo/repodata", packages);
        fs::rename(cache.workdir() / "repo", dest);
    }
    cache.publish(dest);
}
