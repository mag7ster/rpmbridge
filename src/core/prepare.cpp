#include "discovery/suggest.hpp"
#include <iostream>
#include <sys/utsname.h>
#include "prepare.hpp"
#include "config.hpp"
#include "providers/providers.hpp"
#include "cache/cache.hpp"
#include "hash.hpp"
#include "rpm/rpm.hpp"
#include <set>
namespace fs = std::filesystem;
using namespace std;
void prepare(fs::path file, fs::path root, string mode, string key) {
    auto text = readfile(file);
    check(key == sha(text), "Configuration changed, retry");
    auto cfg = toml::parse(text);
    validate(cfg);
    Cache cache(root, key);
    if (!cache.begin(mode))
        return;
    auto read = [&](const string &url) { return cache.document(url); };
    vector<Asset> assets;
    utsname machine{};
    if (mode == "suggest") {
        check(uname(&machine) == 0, "Cannot determine architecture");
        assets.push_back(suggest(cfg, read, machine.machine));
        validate(cfg);
        ostringstream output;
        output << cfg << '\n';
        writefile(file, output.str());
    } else
        assets = discover(cfg, read);
    check(!assets.empty() && assets.size() <= 100, "Expected 1-100 RPMs, check source.asset and source.tag");
    cr_package_parser_init();
    cr_xml_dump_init();
    vector<Package> packages;
    set<string> names;
    string identity;
    const bool inspect = mode == "inspect" || mode == "suggest";
    const bool allow_unsigned = cfg["trust"]["allow_unsigned"].value_or(false);
    if (inspect && allow_unsigned)
        cerr
            << "Warning: RPM signature checks disabled for all packages and future updates from this source. "
               "A compromised source can replace both an RPM and its SHA-256.\n";
    for (auto &asset : assets) {
        if (allow_unsigned)
            check(!asset.digest.empty(), "trust.allow_unsigned requires an external SHA-256 for each RPM");
        auto p = package(asset, cache, cfg["metadata"]["allow_full_download"].value_or(false), inspect);
        auto name = cr_package_nevra(p.get());
        check(names.insert(name).second, "Duplicate NEVRA, narrow source.asset");
        if (inspect) {
            cerr << name << "  " << asset.url << '\n';
            if (mode == "suggest") {
                check(string(p->arch) == machine.machine || string(p->arch) == "noarch",
                      "Selected RPM does not match the host architecture");
                string id = p->name;
                for (auto &c : id)
                    if (!isalnum((unsigned char)c) && c != '-')
                        c = '_';
                writefile(file.parent_path() / "id", id + "\n" + p->name + "\n");
                cerr << "Source ID: " << id << '\n';
            }
        }
        g_free(name);
        identity += string(p->pkgId) + " " + to_string(p->size_package) + " " + asset.url + "\n";
        packages.push_back(std::move(p));
    }
    auto dest = root / ("repo-" + sha(identity));
    if (!fs::exists(dest)) {
        repository(cache.tmp / "repo/repodata", packages);
        fs::rename(cache.tmp / "repo", dest);
    }
    cache.publish(dest);
}
