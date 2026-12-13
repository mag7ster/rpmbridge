#include "prepare.h"

#include "cache/cache.h"
#include "config.h"
#include "discovery/diagnostics.h"
#include "discovery/suggest.h"
#include "hash.h"
#include "net/http.h"
#include "providers/providers.h"
#include "rpm/rpm.h"

#include <format>
#include <fstream>
#include <iostream>
#include <map>
#include <set>
#include <sstream>

namespace fs = std::filesystem;

void prepare(fs::path file, fs::path root, PrepareMode mode, std::string key, const Variables& vars,
             const fs::path& proposal) {
    auto text = readfile(file);
    check(key == source_key(text, vars), "Configuration changed, retry");
    auto cfg = toml::parse(text);
    expand_variables(cfg, vars);
    validate(cfg);
    Cache cache(root, key);
    if (!cache.begin(mode)) {
        return;
    }
    const bool checking = mode == PrepareMode::inspect;
    std::map<std::string, std::string> pages;
    auto read = [&](const std::string& url) {
        if (!checking && mode != PrepareMode::suggest) {
            return cache.document(url);
        }
        auto it = pages.find(url);
        if (it != pages.end()) {
            return it->second;
        }
        auto body = cache.document(url);
        if (pages.size() < 10) {
            pages.emplace(url, body);
        }
        return body;
    };
    Diagnostics report;
    auto status = root / (key + ".status");
    std::string old, tag, previous;
    std::ifstream history(status);
    std::getline(history, old);
    std::getline(history, tag);
    std::getline(history, previous);
    auto record = [&](const std::string& state) {
        writefile(cache.workdir() / "status", state + "\n" + tag + "\n" + previous + "\n");
        fs::rename(cache.workdir() / "status", status);
        if (state != "OK" && (checking || old != state || mode == PrepareMode::refresh)) {
            auto id = file.extension() == ".disabled" ? file.stem().stem() : file.stem();
            std::cerr << file.filename().string() << ": " << state;
            if (!tag.empty() || !previous.empty()) {
                std::cerr << ". Last match: " << tag << " " << previous;
            }
            if (!checking || (!report.tag.empty() && proposal.empty())) {
                std::cerr << ". Run dnf rpmbridge " << (checking ? "repair " : "check ") << id.string()
                          << (checking ? " --dry-run" : "");
            }
            std::cerr << '\n';
        }
    };
    std::vector<Asset> assets;
    if (mode == PrepareMode::suggest) {
        check(!vars.basearch.empty(), "Missing DNF basearch");
        assets.push_back(suggest(cfg, read, vars.basearch));
        validate(cfg);
        std::ostringstream output;
        auto original = toml::parse(text);
        auto& source = *original["source"].as_table();
        for (auto field : {"asset", "tag"}) {
            if (!source.contains(field)) {
                source.insert(field, cfg["source"][field].value_or(std::string{}));
            }
        }
        output << original << '\n';
        writefile(file, output.str());
    } else {
        try {
            assets = discover(cfg, read, &report);
        } catch (const SourceUnavailable&) {
            record("Unavailable");
            throw;
        }
    }
    std::string state;
    if (!report.project.empty()) {
        try {
            if (archived(cache.document(report.project, mode == PrepareMode::normal
                                                            ? std::chrono::hours(24)
                                                            : std::chrono::hours(0)))) {
                state = "Archived";
            }
        } catch (const std::exception& e) {
            if (checking) {
                std::cerr << "Archive status unknown: " << e.what() << '\n';
            }
            if (old.starts_with("Archived")) {
                state = "Archived (last known)";
            }
        }
    }
    if (!report.tag.empty()) {
        if (!state.empty()) {
            state += ", ";
        }
        state += std::string(report.tag_changed ? "Tag mismatch: " : "Asset mismatch: ") + report.tag +
                 " / " + report.candidates.front();
    }
    if (!report.delay.empty()) {
        if (!state.empty()) {
            state += ", ";
        }
        state += report.delay;
    }
    check(assets.size() <= 100, "Expected at most 100 RPMs");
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
    if (assets.empty()) {
        if (checking) {
            review_candidates(report, cfg, read, cache, vars, previous, text, proposal);
        }
        if (state.empty()) {
            state = "No matching RPMs";
        }
        record(state);
        if (!proposal.empty() && fs::exists(proposal)) {
            return;
        }
        throw SourceUnavailable(report.delay.empty() ? "No matching RPMs. Check source.asset and source.tag"
                                                     : report.delay);
    }
    for (auto& asset : assets) {
        if (allow_unsigned) {
            check(!asset.digest.empty(), "trust.allow_unsigned requires an external SHA-256 for each RPM");
        }
        auto p = [&] {
            try {
                return package(asset, cache, cfg["metadata"]["allow_full_download"].value_or(false), inspect);
            } catch (const SourceUnavailable&) {
                record("Unavailable");
                throw;
            }
        }();
        std::unique_ptr<char, decltype(&g_free)> name{cr_package_nevra(p.get()), g_free};
        check(name != nullptr, "Missing RPM NEVRA");
        check(names.insert(name.get()).second, "Duplicate NEVRA, narrow source.asset");
        if (inspect) {
            std::cerr << name.get() << "  " << asset.url << '\n';
            if (mode == PrepareMode::suggest) {
                check(std::string_view(p->arch) == vars.basearch || std::string_view(p->arch) == "noarch",
                      "Selected RPM does not match the DNF target architecture");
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
    if (mode != PrepareMode::suggest) {
        tag = assets.front().tag;
        if (packages.size() == 1 && !previous.empty() && previous != packages.front()->name) {
            if (!state.empty()) {
                state += ", ";
            }
            state += "Package name changed from " + previous + " to " + packages.front()->name;
        }
        previous = packages.size() == 1 ? packages.front()->name : "";
        if (checking) {
            record(state.empty() ? "OK" : state);
            review_candidates(report, cfg, read, cache, vars, previous, text, proposal);
            return;
        }
    }
    auto dest = root / ("repo-" + sha(identity));
    if (fs::exists(dest) && !Cache::complete(dest)) {
        // Keep the damaged generation in place for existing readers.
        dest += "-" + cache.workdir().filename().string();
    }
    if (!fs::exists(dest)) {
        repository(cache.workdir() / "repo/repodata", packages);
        fs::rename(cache.workdir() / "repo", dest);
    }
    cache.publish(dest);
    if (mode != PrepareMode::suggest) {
        record(state.empty() ? "OK" : state);
    }
}
