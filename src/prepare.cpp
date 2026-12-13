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
    auto assets = discover(cfg, [&](const string &url) { return cache.document(url); });
    check(!assets.empty() && assets.size() <= 100, "Expected 1-100 RPMs, check source.asset and source.tag");
    cr_package_parser_init();
    cr_xml_dump_init();
    vector<Package> packages;
    set<string> names;
    string identity;
    for (auto &asset : assets) {
        auto p = package(asset, cache, cfg["metadata"]["allow_full_download"].value_or(false));
        auto name = cr_package_nevra(p.get());
        check(names.insert(name).second, "Duplicate NEVRA, narrow source.asset");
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
