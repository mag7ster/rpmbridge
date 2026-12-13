#include "profiles/profile.hpp"
#include "providers.hpp"
#include <jsoncons/json.hpp>
#include <jsoncons_ext/jsonpath/jsonpath.hpp>
#include <fnmatch.h>
#include <algorithm>
#include <map>

#include <re2/re2.h>
using namespace std;
using jsoncons::json;
void validate_paths(const toml::table &cfg) {
    for (auto key : {"items", "link", "digest", "size_path"})
        if (auto path = cfg["source"][key].value<string>()) {
            try {
                validate_expression(*path);
            } catch (const exception &e) {
                throw runtime_error(string("Invalid source.") + key + " JSONPath: " + e.what());
            }
        }
}
void validate_expression(const string &path) { jsoncons::jsonpath::make_expression<json>(path); }
vector<Asset> releases(const toml::table &cfg, const string &provider, const Document &read) {
    auto src = cfg["source"];
    auto p = profile(provider);
    auto repo = src["repository"].value_or(string{});
    auto url = src["host"].value_or(p["host"].value_or(string{})) + p["path"].value_or(string{});
    url = expand(expand(url, "{repository}", repo), "{repository_encoded}", encode(repo));
    auto tag = src["tag"].value_or(string("*"));
    auto asset = src["asset"].value_or(string("*.rpm"));
    auto field = [&](const json &row, const string &key) {
        if (p.contains(key)) {
            auto values = jsoncons::jsonpath::json_query(row, p[key].value_or(string{}));
            check(values.size() <= 1, "Multiple matches for profile." + key);
            if (!values.empty() && !values.at(0).is_null()) {
                auto &value = values.at(0);
                if (key == "tag" || key == "name" || key == "link") {
                    check(value.is_string(), "Expected string for profile." + key);
                    auto text = value.as<string>();
                    check(!text.empty() && text.size() <= 8192 &&
                              text.find_first_of("\x7f") == string::npos &&
                              none_of(text.begin(), text.end(), [](unsigned char c) { return c < 32; }),
                          "Invalid release field " + key);
                }
                return value;
            }
        }
        check(key != "name" && key != "link" && key != "tag", "Missing profile." + key + " in release API");
        return json(jsoncons::null_type{});
    };
    string previous;
    for (int page = 1; page <= 10; ++page) {
        auto raw = read(expand(url, "{page}", to_string(page)));
        if (raw == previous)
            break;
        auto rows = json::parse(raw);
        check(rows.is_array(), "Expected release array");
        if (rows.empty())
            break;
        for (auto &release : rows.array_range()) {
            auto version = field(release, "tag").as<string>();
            auto draft = field(release, "draft"), pre = field(release, "prerelease");
            if ((!draft.is_null() && draft.as<bool>()) || (!pre.is_null() && pre.as<bool>()) ||
                fnmatch(tag.c_str(), version.c_str(), 0))
                continue;
            auto entries = jsoncons::jsonpath::json_query(release, p["assets"].value_or(string{}));
            vector<Asset> result;
            for (auto &entry : entries.array_range()) {
                auto name = field(entry, "name").as<string>();
                if (fnmatch(asset.c_str(), name.c_str(), 0))
                    continue;
                auto digest = field(entry, "digest"), size = field(entry, "size");
                result.push_back({field(entry, "link").as<string>(),
                                  digest.is_null() ? "" : digest.as<string>(),
                                  size.is_null() ? 0 : size.as<uint64_t>(), name, version});
            }
            if (result.empty())
                continue;
            check(result.size() <= 100, "Narrow source.asset to at most 100 packages");
            if (!cfg["checksum"]["provider"] &&
                any_of(result.begin(), result.end(), [](auto &a) { return a.digest.empty(); })) {
                static const RE2 manifest(
                    R"((?i)(?:.*[._-])?(?:sha256sums?|checksums)(?:[.]txt|[.]sha256)?)");
                vector<string> files;
                map<string, vector<string>> sidecars;
                for (auto &entry : entries.array_range()) {
                    auto name = field(entry, "name").as<string>();
                    if (name.ends_with(".rpm.sha256") || name.ends_with(".rpm.sha256sum"))
                        sidecars[name.substr(0, name.rfind('.'))].push_back(
                            field(entry, "link").as<string>());
                    else if (RE2::FullMatch(name, manifest))
                        files.push_back(field(entry, "link").as<string>());
                }
                for (auto &item : result) {
                    if (!item.digest.empty())
                        continue;
                    auto match = sidecars.find(item.name);
                    item.sidecar = match != sidecars.end();
                    const auto &matches = item.sidecar ? match->second : files;
                    check(matches.size() <= 1,
                          "Multiple checksum files for " + item.name + ". Specify --checksum-url");
                    if (!matches.empty()) {
                        check(matches.front().starts_with("https://"), "Expected HTTPS checksum URL");
                        item.checksum_url = matches.front();
                    }
                }
            }
            return result;
        }
        if (url.find("{page}") == string::npos)
            break;
        previous = std::move(raw);
    }
    return {};
}
vector<Asset> discover(const toml::table &cfg, const Document &read) {
    auto src = cfg["source"];
    auto provider = src["provider"].value_or(string{});
    auto url = src["url"].value_or(string{});
    auto pattern = src["template"].value_or(string("{url}"));
    vector<Asset> result;
    if (provider == "direct")
        result.push_back({url, "", 0});
    else if (provider != "json" && provider != "html" && provider != "regex")
        result = releases(cfg, provider, read);
    else {
        auto body = read(url);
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
    string last_url, manifest;
    for (auto &item : result) {
        if (item.checksum_url.empty() || item.sidecar)
            checksum(item, cfg, read);
        else
            checksum(item, cfg, [&](const string &url) {
                if (url != last_url) {
                    manifest = read(url);
                    last_url = url;
                }
                return manifest;
            });
    }
    return result;
}
