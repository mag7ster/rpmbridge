#include "providers.h"

#include "config.h"
#include "github.h"
#include "net/http.h"
#include "profiles/profile.h"

#include <algorithm>
#include <fnmatch.h>
#include <format>
#include <glib.h>
#include <iostream>
#include <jsoncons/json.hpp>
#include <jsoncons_ext/jsonpath/jsonpath.hpp>
#include <map>
#include <ranges>
#include <re2/re2.h>

namespace rpmbridge::core {

using jsoncons::json;

namespace {
json parse_document(const std::string& raw) {
    try {
        return json::parse(raw);
    } catch (const jsoncons::ser_error&) {
        throw SourceUnavailable("Invalid API JSON");
    }
}

std::string asset_digest(const json& digest) {
    if (!digest.is_null() && !digest.is_string()) {
        throw SourceUnavailable("Expected string digest");
    }
    return digest.is_null() ? "" : digest.as<std::string>();
}

uint64_t asset_size(const json& size) {
    if (!size.is_null() && !size.is<uint64_t>()) {
        throw SourceUnavailable("Expected unsigned package size");
    }
    return size.is_null() ? 0 : size.as<uint64_t>();
}

json release_field(const toml::table& p, const json& row, const std::string& key) {
    if (p.contains(key)) {
        auto values = jsoncons::jsonpath::json_query(row, p[key].value_or(std::string{}));
        if (values.size() > 1) {
            throw SourceUnavailable("Multiple matches for profile." + key);
        }
        if (!values.empty() && !values.at(0).is_null()) {
            auto& value = values.at(0);
            if (key == "tag" || key == "name" || key == "link") {
                if (!value.is_string()) {
                    throw SourceUnavailable("Expected string for profile." + key);
                }
                auto text = value.as<std::string>();
                if (text.empty() || text.size() > 8192 ||
                    std::ranges::any_of(text, [](unsigned char c) { return c < 32 || c == 127; })) {
                    throw SourceUnavailable("Invalid release field " + key);
                }
            }
            return value;
        }
    }
    if (key == "name" || key == "link" || key == "tag") {
        throw SourceUnavailable("Missing profile." + key + " in release API");
    }
    return json(jsoncons::null_type{});
}

struct ReleaseFilter {
    const std::string& tag;
    const std::string& asset;
    Diagnostics* report;
    int64_t remaining;
    std::vector<Asset> selected_assets{};

    bool skip(bool other_tag) const {
        return other_tag && (!report || !report->tag.empty() || asset == "*.rpm" || asset == "*");
    }

    bool matches(const std::string& version, bool other_tag, const std::string& name) const {
        bool other_asset = fnmatch(asset.c_str(), name.c_str(), 0);
        if (report && name.ends_with(".rpm") && (other_tag ? !other_asset : other_asset) &&
            (report->tag.empty() || report->tag == version)) {
            if (report->tag != version) {
                report->candidates.clear();
                report->tag = version;
                report->tag_changed = other_tag;
            }
            if (report->candidates.size() < 6) {
                report->candidates.push_back(name);
            }
        }
        return !other_tag && !other_asset;
    }

    bool append(const std::string& version, std::vector<Asset> files) {
        if (report && report->tag == version) {
            report->tag.clear();
            report->candidates.clear();
        }
        // Older releases must not trigger rename or delay diagnostics.
        report = nullptr;
        check(files.size() + selected_assets.size() <= 100,
              "Narrow source.asset or reduce source.release_limit to at most 100 RPMs");
        selected_assets.append_range(std::views::as_rvalue(files));
        return --remaining == 0;
    }
};

std::vector<Asset> github_html(const std::string& repo, bool include_prereleases, ReleaseFilter filter,
                               const Document& read) {
    auto web = "https://github.com/" + repo + "/releases";
    int fragments = 0;
    const auto budget = std::max<int64_t>(4, filter.remaining);
    bool archived = false;
    auto releases = github_releases(read(web), repo, archived);
    if (filter.report) {
        filter.report->html_archived = archived;
    }
    for (const auto& release : releases) {
        if (release.prerelease && !include_prereleases) {
            continue;
        }
        const auto& version = release.tag;
        bool other_tag = fnmatch(filter.tag.c_str(), version.c_str(), 0);
        if (filter.skip(other_tag)) {
            continue;
        }
        // Bound extra page requests before falling back to paginated REST discovery.
        if (++fragments > budget) {
            break;
        }
        std::vector<Asset> files;
        try {
            files = github_assets(read(web + "/expanded_assets/" + version), repo, version);
        } catch (const std::runtime_error& error) {
            if (filter.selected_assets.empty()) {
                throw;
            }
            std::cerr << "Stopping GitHub release history at " << version << ": " << error.what() << '\n';
            break;
        }
        std::erase_if(files,
                      [&](const Asset& file) { return !filter.matches(version, other_tag, file.name); });
        if (!files.empty() && filter.append(version, std::move(files))) {
            break;
        }
    }
    return std::move(filter.selected_assets);
}

void find_checksums(const toml::table& p, const json& entries, std::vector<Asset>& result) {
    if (std::ranges::none_of(result, [](const auto& a) { return a.digest.empty(); })) {
        return;
    }
    static const RE2 manifest(R"((?i)(?:.*[._-])?(?:sha256sums?|checksums)(?:[.]txt|[.]sha256)?)");
    std::vector<std::string> files;
    std::map<std::string, std::vector<std::string>> sidecars;
    for (auto& entry : entries.array_range()) {
        auto name = release_field(p, entry, "name").as<std::string>();
        if (name.ends_with(".rpm.sha256") || name.ends_with(".rpm.sha256sum")) {
            sidecars[name.substr(0, name.rfind('.'))].push_back(
                release_field(p, entry, "link").as<std::string>());
        } else if (RE2::FullMatch(name, manifest)) {
            files.push_back(release_field(p, entry, "link").as<std::string>());
        }
    }
    for (auto& item : result) {
        if (!item.digest.empty()) {
            continue;
        }
        auto match = sidecars.find(item.name);
        item.sidecar = match != sidecars.end();
        const auto& matches = item.sidecar ? match->second : files;
        check(matches.size() <= 1, "Multiple checksum files for " + item.name + ". Specify --checksum-url");
        if (!matches.empty()) {
            check(matches.front().starts_with("https://"), "Expected HTTPS checksum URL");
            item.checksum_url = matches.front();
        }
    }
}
} // namespace

void validate_paths(const toml::table& cfg) {
    for (auto key : {"items", "link", "digest", "size_path"}) {
        if (auto path = cfg["source"][key].value<std::string>()) {
            try {
                validate_expression(*path);
            } catch (const std::exception& e) {
                throw std::runtime_error(std::string("Invalid source.") + key + " JSONPath: " + e.what());
            }
        }
    }
}

void validate_expression(const std::string& path) {
    jsoncons::jsonpath::make_expression<json>(path);
}

bool archived(const std::string& body) {
    auto project = json::parse(body);
    check(project.contains("archived") && project.at("archived").is_bool(), "Missing archived flag");
    return project.at("archived").as<bool>();
}

std::vector<Asset> releases(const toml::table& cfg, const std::string& provider, const Document& read,
                            Diagnostics* report, std::chrono::sys_seconds now, int64_t limit) {
    auto src = cfg["source"];
    auto p = profile(provider);
    auto age = min_release_age(cfg);
    auto repo = src["repository"].value_or(std::string{});
    auto url = src["host"].value_or(p["host"].value_or(std::string{})) + p["path"].value_or(std::string{});
    url = expand(expand(url, "{repository}", repo), "{repository_encoded}", encode(repo));
    if (report && p.contains("project")) {
        auto path = expand(expand(p["project"].value_or(std::string{}), "{repository}", repo),
                           "{repository_encoded}", encode(repo));
        report->project = src["host"].value_or(p["host"].value_or(std::string{})) + path;
    }
    auto tag = src["tag"].value_or(std::string("*"));
    const bool include_prereleases = src["include_prereleases"].value_or(false);
    auto asset = src["asset"].value_or(std::string("*.rpm"));
    ReleaseFilter filter{tag, asset, report, limit};
    // HTML can show the last edit instead of the publication time.
    if (provider == "github" && !src["host"] &&
        p["host"].value_or(std::string{}) == "https://api.github.com" && src["github_html"].value_or(true) &&
        !age.count()) {
        Diagnostics candidate;
        try {
            auto files = github_html(repo, include_prereleases,
                                     {tag, asset, report ? &candidate : nullptr, limit}, read);
            if (!files.empty()) {
                if (report) {
                    *report = std::move(candidate);
                }
                return files;
            }
        } catch (const GithubLayoutError& error) {
            std::cerr << "GitHub HTML (" << repo << "): " << error.what()
                      << ". Report unexpected markup at https://github.com/mag7ster/rpmbridge/issues\n";
        } catch (const DocumentMissing&) {
            // The web UI may have removed the asset fragment endpoint.
        } catch (const DocumentTooLarge&) {
            // The release API can request smaller pages.
        }
    }
    std::string previous;
    int page = 1;
    for (int request = 0; request < 10; ++request) {
        std::string raw;
        try {
            raw = read(expand(url, "{page}", std::to_string(page)));
        } catch (const DocumentTooLarge&) {
            // Resume at the same offset for projects publishing many assets per release.
            constexpr std::string_view suffix = "?per_page=30&page={page}";
            if (!url.ends_with(suffix) || request == 9) {
                throw;
            }
            url.replace(url.size() - suffix.size(), suffix.size(), "?per_page=10&page={page}");
            page = (page - 1) * 3 + 1;
            continue;
        }
        ++page;
        if (raw == previous) {
            break;
        }
        auto rows = parse_document(raw);
        if (!rows.is_array()) {
            throw SourceUnavailable("Expected release array");
        }
        if (rows.empty()) {
            break;
        }
        for (auto& release : rows.array_range()) {
            auto draft = release_field(p, release, "draft"), pre = release_field(p, release, "prerelease");
            if ((!draft.is_null() && !draft.is_bool()) || (!pre.is_null() && !pre.is_bool())) {
                throw SourceUnavailable("Expected boolean release flags");
            }
            if ((!draft.is_null() && draft.as<bool>()) ||
                (!include_prereleases && !pre.is_null() && pre.as<bool>())) {
                continue;
            }
            auto version = release_field(p, release, "tag").as<std::string>();
            bool other_tag = fnmatch(filter.tag.c_str(), version.c_str(), 0);
            if (filter.skip(other_tag)) {
                continue;
            }
            auto entries = jsoncons::jsonpath::json_query(release, p["assets"].value_or(std::string{}));
            std::vector<Asset> result;
            for (auto& entry : entries.array_range()) {
                auto name = release_field(p, entry, "name").as<std::string>();
                if (!filter.matches(version, other_tag, name)) {
                    continue;
                }
                auto digest = release_field(p, entry, "digest"), size = release_field(p, entry, "size");
                result.push_back({release_field(p, entry, "link").as<std::string>(), asset_digest(digest),
                                  asset_size(size), name, version});
            }
            if (result.empty()) {
                continue;
            }
            if (age.count()) {
                auto date = release_field(p, release, "published_at");
                auto text = date.is_string() ? date.as<std::string>() : "";
                std::unique_ptr<GDateTime, decltype(&g_date_time_unref)> published{
                    text.contains('\0') ? nullptr : g_date_time_new_from_iso8601(text.c_str(), nullptr),
                    g_date_time_unref};
                if (!published) {
                    if (filter.report && report->delay.empty()) {
                        report->delay = "Invalid publication date for " + version;
                    }
                    continue;
                }
                auto eligible =
                    std::chrono::sys_seconds{std::chrono::seconds(g_date_time_to_unix(published.get()))} +
                    age;
                if (g_date_time_get_microsecond(published.get())) {
                    eligible += std::chrono::seconds(1);
                }
                if (eligible > now) {
                    if (filter.report && report->delay.empty()) {
                        report->delay = std::format("Waiting for {} until {:%F %T} UTC", version, eligible);
                    }
                    continue;
                }
            }
            check(result.size() <= 100, "Narrow source.asset to at most 100 packages");
            if (!cfg["checksum"]["provider"]) {
                find_checksums(p, entries, result);
            }
            if (filter.append(version, std::move(result))) {
                break;
            }
        }
        // Do not spend extra API requests just to fill the history window.
        if (!filter.selected_assets.empty()) {
            return std::move(filter.selected_assets);
        }
        if (url.find("{page}") == std::string::npos) {
            break;
        }
        previous = std::move(raw);
    }
    return {};
}

std::vector<Asset> latest_assets(toml::table cfg, const Document& read) {
    cfg["source"].as_table()->insert_or_assign("release_limit", 1);
    return discover(cfg, read);
}

std::vector<Asset> discover(const toml::table& cfg, const Document& read, Diagnostics* report,
                            std::chrono::sys_seconds now) {
    auto src = cfg["source"];
    auto provider = src["provider"].value_or(std::string{});
    auto url = src["url"].value_or(std::string{});
    auto pattern = src["template"].value_or(std::string("{url}"));
    std::vector<Asset> result;
    if (provider == "direct") {
        result.push_back({url, "", 0});
    } else if (provider != "json" && provider != "html" && provider != "regex") {
        result = releases(cfg, provider, read, report, now, release_limit(cfg));
    } else {
        auto body = read(url);
        auto link = [&](const std::string& value) { return resolve(url, expand(pattern, "{url}", value)); };
        if (provider == "json") {
            auto doc = parse_document(body);
            auto rows = jsoncons::jsonpath::json_query(doc, src["items"].value_or(std::string{}));
            for (auto& row : rows.array_range()) {
                auto get = [&](const std::string& name) {
                    if (!src[name]) {
                        return json(jsoncons::null_type{});
                    }
                    auto values = jsoncons::jsonpath::json_query(row, src[name].value_or(std::string{}));
                    if (values.size() != 1) {
                        throw SourceUnavailable("Expected one match for source." + name);
                    }
                    return values.at(0);
                };
                auto digest = get("digest"), size = get("size_path");
                auto href = get("link");
                if (!href.is_string() || href.as<std::string>().empty()) {
                    throw SourceUnavailable("Expected JSON link");
                }
                result.push_back({link(href.as<std::string>()), asset_digest(digest), asset_size(size)});
            }
        } else {
            std::vector<std::string> values;
            if (provider == "html") {
                values = html_links(body, src["selector"].value_or(std::string{}),
                                    src["attribute"].value_or(std::string("href")));
            } else {
                RE2 expression(src["regex"].value_or(std::string{}));
                check(expression.ok() && expression.NumberOfCapturingGroups() > 0,
                      "source.regex requires a capture group");
                re2::StringPiece input(body);
                std::string match;
                while (!input.empty()) {
                    auto before = input.size();
                    if (!RE2::FindAndConsume(&input, expression, &match)) {
                        break;
                    }
                    check(input.size() < before, "source.regex matched empty input");
                    values.push_back(match);
                }
            }
            auto asset = src["asset"].value_or(std::string("*.rpm"));
            for (auto& value : values) {
                auto target = link(value);
                auto path = target.substr(0, target.find_first_of("?#"));
                if (!fnmatch(asset.c_str(), path.substr(path.rfind('/') + 1).c_str(), 0)) {
                    result.push_back({target, "", 0});
                }
            }
        }
    }
    check(result.size() <= 100, "Narrow source.asset to at most 100 packages");
    std::string last_url, manifest;
    for (auto& item : result) {
        try {
            if (item.checksum_url.empty() || item.sidecar) {
                checksum(item, cfg, read);
            } else {
                checksum(item, cfg, [&](const std::string& url) {
                    if (url != last_url) {
                        manifest = read(url);
                        last_url = url;
                    }
                    return manifest;
                });
            }
        } catch (const SourceUnavailable& error) {
            if (item.tag == result.front().tag) {
                throw;
            }
            std::cerr << "Skipping older release " << item.tag << ": " << error.what() << '\n';
            item.digest.clear();
        }
    }
    return result;
}

} // namespace rpmbridge::core
