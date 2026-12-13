#include "providers.hpp"
#include <jsoncons/json.hpp>
#include <jsoncons_ext/jsonpath/jsonpath.hpp>
#include <fnmatch.h>
#include <regex>
#include <re2/re2.h>
#include <set>
#include <map>
using namespace std;
using jsoncons::json;
void validate(const toml::table &cfg) {
    using Keys = set<string>;
    static const map<string, Keys> sources = {
        {"github", {"repository", "asset", "tag"}},
        {"direct", {"url"}},
        {"forgejo", {"host", "repository", "asset", "tag"}},
        {"gitlab", {"host", "repository", "asset", "tag"}},
        {"html", {"url", "selector", "attribute", "template", "asset"}},
        {"regex", {"url", "regex", "template", "asset"}},
        {"json", {"url", "items", "link", "digest", "size_path", "template"}}};
    static const map<string, Keys> sums = {
        {"config", {"sha256"}}, {"api", {}}, {"file", {"checksum_url", "regex"}}, {"header", {"header"}}};
    auto src = cfg["source"]["provider"].value_or(string{});
    auto sum = cfg["checksum"]["provider"].value_or(string("api"));
    check(sources.contains(src),
          "Set source.provider to github, direct, gitlab, forgejo, html, json or regex");
    check(sums.contains(sum), "Set checksum.provider to api, config, file or header");
    for (auto &[key, node] : cfg) {
        string table(key.str());
        check(node.is_table() && Keys{"source", "metadata", "trust", "checksum"}.contains(table),
              "Invalid table " + table);
        for (auto &[field, value] : *node.as_table()) {
            string k(field.str());
            bool ok = false;
            if (table == "metadata" || table == "trust")
                ok = value.is_boolean() && k == (table == "trust" ? "allow_unsigned" : "allow_full_download");
            else if (table == "checksum" && k == "length")
                ok = value.is_integer() && value.value_or(int64_t(0)) > 0;
            else
                ok = value.is_string() && !value.as_string()->get().empty() &&
                     (k == "provider" || (table == "source" ? sources.at(src) : sums.at(sum)).contains(k));
            check(ok, "Invalid or unknown " + table + "." + k);
        }
    }
    auto need = [&](string t, string k) { check(cfg[t][k].is_string(), "Set " + t + "." + k); };
    need("source", sources.at(src).contains("repository") ? "repository" : "url");
    if (src == "forgejo")
        need("source", "host");
    if (src == "html")
        need("source", "selector");
    if (src == "regex")
        need("source", "regex");
    if (src == "json") {
        need("source", "items");
        need("source", "link");
    }
    if (sum == "file")
        need("checksum", "checksum_url");
    if (src == "github")
        check(regex_match(cfg["source"]["repository"].value_or(string{}),
                          regex("[A-Za-z0-9_.-]+/[A-Za-z0-9_.-]+")),
              "Expected owner/project");
    if (sum == "header") {
        auto key = cfg["checksum"]["header"].value_or(string("Content-Digest"));
        check(!regex_match(key, regex("etag|if-none-match", regex::icase)), "ETag is not a SHA-256 checksum");
    }
    if (sum == "config")
        check(regex_match(cfg["checksum"]["sha256"].value_or(string{}), regex("[0-9a-f]{64}")),
              "Set checksum.sha256 to 64 lowercase hex characters");
    if (src == "direct")
        check(cfg["source"]["url"].value_or(string{}).starts_with("https://"), "Expected HTTPS source.url");
    if (cfg["trust"]["allow_unsigned"].value_or(false))
        check(src == "direct" && sum == "config",
              "Unsigned packages require a direct URL and a pinned lowercase SHA-256");
}

static string field(const json &obj, const string &key) {
    return obj.contains(key) && !obj.at(key).is_null() ? obj.at(key).as<string>() : "";
}
static vector<Asset> releases(const toml::table &cfg, const string &provider) {
    auto src = cfg["source"];
    auto repo = src["repository"].value_or(string{});
    check(regex_match(repo, regex("[A-Za-z0-9_.-]+(/[A-Za-z0-9_.-]+)+")), "Expected owner/project");
    auto host = src["host"].value_or(string("https://gitlab.com"));
    auto tag = src["tag"].value_or(string("*"));
    auto asset = src["asset"].value_or(string("*.rpm"));
    string url;
    if (provider == "github")
        url = "https://api.github.com/repos/" + repo + "/releases?per_page=30";
    else if (provider == "gitlab")
        url = host + "/api/v4/projects/" + encode(repo) + "/releases?per_page=30";
    else
        url = host + "/api/v1/repos/" + repo + "/releases?limit=30";
    string previous;
    for (int page = 1; page <= 10; page++) {
        auto raw = fetch(url + "&page=" + to_string(page));
        if (raw == previous)
            break;
        auto rows = json::parse(raw);
        check(rows.is_array(), "Expected release array");
        if (rows.empty())
            break;
        for (auto &release : rows.array_range()) {
            if (release.get_value_or<bool>("draft", false) ||
                release.get_value_or<bool>("prerelease", false) ||
                fnmatch(tag.c_str(), field(release, "tag_name").c_str(), 0))
                continue;
            auto &assets = release.at("assets");
            auto &links = provider == "gitlab" ? assets.at("links") : assets;
            vector<Asset> result;
            for (auto &entry : links.array_range()) {
                if (fnmatch(asset.c_str(), field(entry, "name").c_str(), 0))
                    continue;
                auto link = field(entry, "browser_download_url");
                if (link.empty())
                    link = field(entry, "url");
                result.push_back({link, field(entry, "digest"), entry.get_value_or<uint64_t>("size", 0)});
            }
            if (!result.empty())
                return result;
        }
        previous = std::move(raw);
    }
    return {};
}

vector<Asset> discover(const toml::table &cfg) {
    auto src = cfg["source"];
    auto provider = src["provider"].value_or(string{});
    auto url = src["url"].value_or(string{});
    auto pattern = src["template"].value_or(string("{url}"));
    vector<Asset> result;
    if (provider == "direct")
        result.push_back({url, "", 0});
    else if (provider == "github" || provider == "forgejo" || provider == "gitlab")
        result = releases(cfg, provider);
    else {
        auto body = fetch(url);
        auto link = [&](const string &value) { return resolve(url, expand(pattern, "{url}", value)); };
        if (provider == "json") {
            auto doc = json::parse(body);
            auto rows = jsoncons::jsonpath::json_query(doc, src["items"].value_or(string{}));
            for (auto &row : rows.array_range()) {
                auto get = [&](const string &name) {
                    if (!src[name])
                        return json(jsoncons::null_type{});
                    auto values = jsoncons::jsonpath::json_query(row, src[name].value_or(string{}));
                    check(values.size() == 1, "Expected one match for source." + name);
                    return values.at(0);
                };
                auto digest = get("digest"), size = get("size_path");
                result.push_back({link(get("link").as<string>()), digest.is_null() ? "" : digest.as<string>(),
                                  size.is_null() ? 0 : size.as<uint64_t>()});
            }
        } else {
            vector<string> values;
            if (provider == "html")
                values = html_links(body, src["selector"].value_or(string{}),
                                    src["attribute"].value_or(string("href")));
            else {
                RE2 regex(src["regex"].value_or(string{}));
                check(regex.ok() && regex.NumberOfCapturingGroups() > 0,
                      "source.regex requires a capture group");
                re2::StringPiece input(body);
                string match;
                while (!input.empty()) {
                    auto before = input.size();
                    if (!RE2::FindAndConsume(&input, regex, &match))
                        break;
                    check(input.size() < before, "source.regex matched empty input");
                    values.push_back(match);
                }
            }
            auto asset = src["asset"].value_or(string("*.rpm"));
            for (auto &value : values) {
                auto target = link(value);
                auto path = target.substr(0, target.find_first_of("?#"));
                if (!fnmatch(asset.c_str(), path.substr(path.rfind('/') + 1).c_str(), 0))
                    result.push_back({target, "", 0});
            }
        }
    }
    check(result.size() <= 100, "Narrow source.asset to at most 100 packages");
    for (auto &item : result)
        checksum(item, cfg);
    return result;
}
