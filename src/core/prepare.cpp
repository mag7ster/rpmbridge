#include "prepare.h"

#include "approval.h"
#include "cache/cache.h"
#include "config.h"
#include "discovery/diagnostics.h"
#include "discovery/suggest.h"
#include "generation.h"
#include "hash.h"
#include "net/http.h"
#include "providers/providers.h"
#include "rpm/rpm.h"

#include <format>
#include <fstream>
#include <grp.h>
#include <iostream>
#include <map>
#include <re2/re2.h>
#include <set>
#include <sstream>
#include <sys/stat.h>
#include <unistd.h>

namespace rpmbridge::core {

namespace fs = std::filesystem;

namespace {
std::string github_token() {
    constexpr auto path = "/etc/rpmbridge/github.token";
    struct stat info{};
    if (lstat(path, &info) != 0) {
        if (errno == ENOENT || errno == EACCES) {
            return {};
        }
        throw SourceUnavailable("Cannot inspect /etc/rpmbridge/github.token");
    }
    auto* group = getgrnam("rpmbridge");
    if (!group || (geteuid() != 0 && getegid() != group->gr_gid)) {
        return {};
    }
    if (!S_ISREG(info.st_mode) || info.st_uid != 0 || info.st_gid != group->gr_gid ||
        (info.st_mode & 07777) != 0640 || info.st_size > 512) {
        throw SourceUnavailable(
            "Expected a regular /etc/rpmbridge/github.token owned by root:rpmbridge with mode 0640");
    }
    auto token = readfile(path);
    if (token.ends_with('\n')) {
        token.pop_back();
    }
    if (!RE2::FullMatch(token, "github_pat_[a-zA-Z0-9_]+")) {
        throw SourceUnavailable("Expected a fine-grained GitHub token in /etc/rpmbridge/github.token");
    }
    return token;
}

struct History {
    fs::path status;
    std::string old, tag, previous;

    explicit History(fs::path path) : status(std::move(path)) {
        std::ifstream history(status);
        std::getline(history, old);
        std::getline(history, tag);
        std::getline(history, previous);
    }

    void save(const Cache& cache, const std::string& state) const {
        writefile(cache.workdir() / "status", state + "\n" + tag + "\n" + previous + "\n");
        fs::rename(cache.workdir() / "status", status);
    }
};

std::string source_status(const Diagnostics& report, Cache& cache, PrepareMode mode, const std::string& old) {
    std::string state = report.html_archived ? "Archived" : "";
    if (!report.project.empty()) {
        try {
            if (archived(cache.document(report.project, mode == PrepareMode::normal
                                                            ? std::chrono::hours(24)
                                                            : std::chrono::hours(0)))) {
                state = "Archived";
            }
        } catch (const std::exception& e) {
            if (mode == PrepareMode::inspect) {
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

    return state;
}

void publish(const Cache& cache, const std::vector<Package>& packages, const std::string& identity) {
    auto dest = cache.generation(identity);
    if (!fs::exists(dest)) {
        auto staging = cache.workdir() / "repo";
        repository(staging / "repodata", packages);
        writefile(staging / "repomd.sha256", sha(readfile(staging / "repodata/repomd.xml")));
        std::string headers;
        for (const auto& pkg : packages) {
            headers += std::string(pkg->pkgId) + "\n";
        }
        writefile(staging / "headers", headers);
        fs::rename(staging, dest);
    }
    cache.publish(dest);
}

void save_suggestion(const fs::path& file, const std::string& text, const toml::table& cfg,
                     const std::string& name) {
    std::ostringstream output;
    auto original = toml::parse(text);
    auto& source = *original["source"].as_table();
    for (auto field : {"asset", "tag"}) {
        if (!source.contains(field)) {
            source.insert(field, cfg["source"][field].value_or(std::string{}));
        }
    }
    source.insert("package", name);
    if (cfg["trust"]["missing_checksum"]) {
        original.insert_or_assign("trust", *cfg["trust"].as_table());
    }
    output << original << '\n';
    writefile(file, output.str());
    std::string id = name;
    for (auto& c : id) {
        if (!std::isalnum(static_cast<unsigned char>(c)) && c != '-') {
            c = '_';
        }
    }
    writefile(file.parent_path() / "id", id + "\n" + name + "\n");
    std::cerr << "Source ID: " << id << '\n';
}
} // namespace

void prepare(fs::path file, fs::path root, PrepareMode mode, std::string key, const Variables& vars,
             const fs::path& proposal) {
    auto text = readfile(file);
    check(key == source_key(text, vars), "Configuration changed, retry");
    auto cfg = toml::parse(text);
    expand_variables(cfg, vars);
    auto profile = validate(cfg);
    const bool approving = mode == PrepareMode::approve;
    toml::table approval;
    if (!approving && cfg["trust"]["missing_checksum"]) {
        approval = read_approval(file);
    }
    Cache cache(root, key);
    if (!cache.begin(mode,
                     generation_mapping(profile, cfg["trust"]["missing_checksum"].is_string(), approval))) {
        return;
    }
    if (cfg["source"]["provider"].value_or(std::string{}) == "github" && !cfg["source"]["host"] &&
        profile["host"].value_or(std::string{}) == "https://api.github.com") {
        auto token = github_token();
        if (!token.empty()) {
            cache.authenticate_github(std::move(token));
            cfg["source"].as_table()->insert_or_assign("github_html", false);
        }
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
    History history(root / (key + ".status"));
    auto record = [&](const std::string& state) {
        history.save(cache, state);
        if (state != "OK" && (checking || history.old != state || mode == PrepareMode::refresh)) {
            auto id = file.extension() == ".disabled" ? file.stem().stem() : file.stem();
            std::cerr << file.filename().string() << ": " << state;
            if (!history.tag.empty() || !history.previous.empty()) {
                std::cerr << ". Last match: " << history.tag << " " << history.previous;
            }
            if (!checking || (!report.tag.empty() && proposal.empty())) {
                std::cerr << ". Run dnf rpmbridge " << (checking ? "repair " : "check ") << id.string()
                          << (checking ? " --dry-run" : "");
            }
            std::cerr << '\n';
        }
    };
    auto from_source = [&](auto&& operation) {
        try {
            return operation();
        } catch (const SourceUnavailable&) {
            record("Unavailable");
            throw;
        }
    };
    std::vector<Asset> assets;
    if (mode == PrepareMode::suggest) {
        check(!vars.basearch.empty(), "Missing DNF basearch");
        assets.push_back(suggest(cfg, read, vars.basearch));
        validate(cfg);
    } else {
        assets = from_source([&] { return discover(cfg, read, &report); });
    }
    const bool manual = cfg["trust"]["missing_checksum"].is_string();
    check(!manual || assets.size() <= 1, "Manual approval requires a single RPM. Narrow source.asset");
    check(!approving || (manual && assets.size() == 1 && assets.front().digest.empty()),
          "Approval requires trust.missing_checksum = 'manual' and one RPM without a checksum");
    auto state = source_status(report, cache, mode, history.old);
    check(assets.size() <= 100, "Expected at most 100 RPMs");
    cr_package_parser_init();
    cr_xml_dump_init();
    std::vector<Package> packages;
    std::map<std::string, std::string> names;
    std::set<std::pair<std::string, std::string>> current;

    // Separate generations with an index checksum from older cache entries.
    std::string identity = "repomd-sha256\n";
    const bool inspect = mode == PrepareMode::inspect || mode == PrepareMode::suggest;
    const bool allow_unsigned = cfg["trust"]["allow_unsigned"].value_or(false);
    if (inspect && allow_unsigned) {
        std::cerr
            << "Warning: RPM signature checks disabled for all packages and future updates from this source. "
               "A compromised source can replace both an RPM and its SHA-256.\n";
    }
    if (assets.empty()) {
        if (checking) {
            review_candidates(report, cfg, read, cache, vars, history.previous, text, proposal);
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
        const bool older = asset.tag != assets.front().tag;
        if (older && asset.digest.empty()) {
            std::cerr << "Skipping older RPM without SHA-256: " << asset.url << '\n';
            continue;
        }
        if (allow_unsigned) {
            check(!asset.digest.empty(), "trust.allow_unsigned requires an external SHA-256 for each RPM");
        }
        const bool missing = asset.digest.empty();
        auto policy = approving                                                          ? Download::approve
                      : manual && missing                                                ? Download::pending
                      : !older && cfg["metadata"]["allow_full_download"].value_or(false) ? Download::fallback
                                                                                         : Download::headers;
        Package p(nullptr, cr_package_free);
        try {
            p = package(asset, cache, policy, inspect || approving);
        } catch (const SourceUnavailable& error) {
            if (!older) {
                record("Unavailable");
                throw;
            }
            std::cerr << "Skipping unavailable older RPM " << asset.url << ": " << error.what() << '\n';
            continue;
        } catch (const RangeError& error) {
            if (!older) {
                throw;
            }
            std::cerr << "Skipping older RPM " << asset.url << ": " << error.what() << '\n';
            continue;
        }
        std::unique_ptr<char, decltype(&g_free)> name{cr_package_nevra(p.get()), g_free};
        check(name != nullptr, "Missing RPM NEVRA");
        if (!older) {
            current.emplace(p->name, p->arch);
        } else if (!current.contains({p->name, p->arch})) {
            continue;
        }
        auto [seen, added] = names.emplace(name.get(), p->pkgId);
        if (!added && older && seen->second == p->pkgId) {
            continue;
        }
        check(added, "Duplicate NEVRA, narrow source.asset or reduce source.release_limit");
        if (auto expected = cfg["source"]["package"].value<std::string>(); expected && *expected != p->name) {
            auto mismatch = std::string("Expected package ") + *expected + ", got " + p->name;
            record(mismatch);
            throw SourceUnavailable(mismatch);
        }
        if (approving) {
            toml::table record{{"url", asset.url},
                               {"nevra", std::string(name.get())},
                               {"sha256", std::string(p->pkgId)},
                               {"header_sha256", sha(readfile(root / (std::string(p->pkgId) + ".header")))}};
            validate_approval(record);
            std::ostringstream result;
            result << record << '\n';
            writefile(root / "approval.toml", result.str());
            return;
        }
        if (policy == Download::pending) {
            std::string header = p->pkgId;
            std::string digest;
            if (approval["url"].value_or(std::string{}) == asset.url &&
                approval["nevra"].value_or(std::string{}) == name.get() &&
                approval["header_sha256"].value_or(std::string{}) == header) {
                digest = approval["sha256"].value_or(std::string{});
            } else {
                digest = std::string(pending_prefix) + header.substr(pending_prefix.size());
                if (inspect) {
                    std::cerr << "No SHA-256. Run dnf rpmbridge approve ID before installation.\n";
                }
            }
            p->pkgId = g_string_chunk_insert(p->chunk, digest.c_str());
        }
        if (inspect) {
            std::cerr << name.get() << "  " << asset.url << '\n';
            if (mode == PrepareMode::suggest) {
                check(std::string_view(p->arch) == vars.basearch || std::string_view(p->arch) == "noarch",
                      "Selected RPM does not match the DNF target architecture");
                save_suggestion(file, text, cfg, p->name);
            }
        }

        identity += std::format("{} {} {}\n", p->pkgId, p->size_package, asset.url);
        packages.push_back(std::move(p));
    }
    if (mode == PrepareMode::suggest) {
        return;
    }
    history.tag = assets.front().tag;
    if (current.size() == 1 && !history.previous.empty() && history.previous != packages.front()->name) {
        if (!state.empty()) {
            state += ", ";
        }
        state += "Package name changed from " + history.previous + " to " + packages.front()->name;
    }
    history.previous = current.size() == 1 ? packages.front()->name : "";
    if (!checking) {
        publish(cache, packages, identity);
    }
    record(state.empty() ? "OK" : state);
    if (checking) {
        review_candidates(report, cfg, read, cache, vars, history.previous, text, proposal);
    }
}

} // namespace rpmbridge::core
