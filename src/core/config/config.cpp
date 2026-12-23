#include "config.h"

#include "profiles/profile.h"
#include "providers/providers.h"

#include <charconv>
#include <map>
#include <re2/re2.h>
#include <regex>
#include <set>

namespace rpmbridge::core {

std::chrono::seconds min_release_age(const toml::table& cfg) {
    auto field = cfg["trust"]["min_release_age"];
    if (!field) {
        return {};
    }
    auto value = field.value_or(std::string{});
    constexpr auto message = "Expected trust.min_release_age like '30m', '5h', '3d' or '2w'";
    check(value.size() >= 2, message);
    auto end = value.data() + value.size() - 1;
    uint64_t count{};
    auto [pos, error] = std::from_chars(value.data(), end, count);
    int unit = *end == 'm' ? 60 : *end == 'h' ? 3600 : *end == 'd' ? 86400 : *end == 'w' ? 604800 : 0;
    constexpr auto max_age = std::chrono::duration_cast<std::chrono::seconds>(std::chrono::years(9999));
    check(error == std::errc{} && pos == end && unit &&
              count <= static_cast<uint64_t>(max_age.count()) / unit,
          message);
    return std::chrono::seconds(count * unit);
}

int64_t release_limit(const toml::table& cfg) {
    const bool single = cfg["trust"]["missing_checksum"] || cfg["checksum"]["length"] ||
                        cfg["checksum"]["provider"].value_or(std::string{}) == "config";
    auto field = cfg["source"]["release_limit"];
    if (!field) {
        return single ? 1 : 3;
    }
    auto count = field.value_or(int64_t{0});
    check(field.is_integer() && count >= 1 && count <= 10,
          "Set source.release_limit to an integer from 1 to 10");
    check(!single || count == 1,
          "Use source.release_limit = 1 with a pinned checksum, fixed length or manual approval");
    return count;
}

toml::table validate(const toml::table& cfg) {
    using Keys = std::set<std::string>;
    static const std::map<std::string, Keys> sources = {
        {"direct", {"url"}},
        {"html", {"url", "selector", "attribute", "template", "asset"}},
        {"regex", {"url", "regex", "template", "asset"}},
        {"json", {"url", "items", "link", "digest", "size_path", "template"}}};
    static const std::map<std::string, Keys> sums = {
        {"config", {"sha256"}}, {"api", {}}, {"file", {"checksum_url", "regex"}}, {"header", {"header"}}};
    auto src = cfg["source"]["provider"].value_or(std::string{});
    auto sum = cfg["checksum"]["provider"].value_or(std::string("api"));
    bool release = !sources.contains(src);
    const Keys release_keys = {"host", "repository", "asset", "tag", "package"};
    const auto& fields = release ? release_keys : sources.at(src);
    auto age = min_release_age(cfg);
    check(!age.count() || release, "trust.min_release_age requires a release provider");
    toml::table release_profile;
    if (release) {
        release_limit(cfg);
        release_profile = profile(src);
        check(!age.count() || release_profile.contains("published_at"), "Profile has no published_at field");
        if (cfg["source"]["include_prereleases"]) {
            check(
                release_profile.contains("prerelease"),
                "This profile has no prerelease field. Remove source.include_prereleases and use source.tag");
        }
    }
    check(sums.contains(sum), "Set checksum.provider to api, config, file or header");
    for (auto& [key, node] : cfg) {
        std::string table(key.str());
        if (table == "version") {
            check(node.is_integer() && node.value_or(int64_t{0}) == 1, "Expected version = 1");
            continue;
        }
        check(node.is_table() && Keys{"source", "metadata", "trust", "checksum"}.contains(table),
              "Invalid table " + table);
        for (auto& [field, value] : *node.as_table()) {
            std::string k(field.str());
            bool ok = false;
            if (release && table == "source" && k == "release_limit") {
                continue;
            }
            if (table == "trust" && k == "min_release_age") {
                continue;
            }
            if (table == "trust" && k == "missing_checksum") {
                check(value.value_or(std::string{}) == "manual" && sum == "api" &&
                          !cfg["metadata"]["allow_full_download"].value_or(false) &&
                          !cfg["trust"]["allow_unsigned"].value_or(false),
                      "trust.missing_checksum = 'manual' requires API checksums, signed RPMs and "
                      "allow_full_download = false");
                continue;
            }
            if (table == "metadata" || table == "trust") {
                ok = value.is_boolean() && k == (table == "trust" ? "allow_unsigned" : "allow_full_download");
            } else if (src == "github" && table == "source" && k == "github_html") {
                check(value.is_boolean() && !cfg["source"]["host"] &&
                          release_profile["host"].value_or(std::string{}) == "https://api.github.com",
                      "Set source.github_html to true or false only for public GitHub without source.host");
                continue;
            } else if (release && table == "source" && k == "include_prereleases") {
                check(value.is_boolean(), "Set source.include_prereleases to true or false");
                continue;
            } else if (table == "checksum" && k == "length") {
                ok = value.is_integer() && value.value_or(int64_t{0}) > 0;
            } else {
                ok = value.is_string() && !value.as_string()->get().empty() &&
                     value.as_string()->get().find('\0') == std::string::npos &&
                     (k == "provider" || (table == "source" ? fields : sums.at(sum)).contains(k));
            }
            if (!ok && table == "source" && !fields.contains(k) && k != "provider") {
                std::string allowed = "provider";
                for (const auto& field : fields) {
                    allowed += ", " + field;
                }
                if (release) {
                    allowed += ", release_limit";
                }
                if (release && release_profile.contains("prerelease")) {
                    allowed += ", include_prereleases";
                }
                throw std::runtime_error("Unknown source." + k + " for " + src + ". Use one of: " + allowed);
            }
            check(ok, "Invalid or unknown " + table + "." + k);
        }
    }
    auto need = [&](std::string t, std::string k) { check(cfg[t][k].is_string(), "Set " + t + "." + k); };
    need("source", fields.contains("repository") ? "repository" : "url");
    if (src == "gitea" || src == "forgejo") {
        need("source", "host");
    }
    if (src == "html") {
        need("source", "selector");
    }
    if (src == "regex") {
        need("source", "regex");
    }
    if (src == "json") {
        need("source", "items");
        need("source", "link");
    }
    if (sum == "file") {
        need("checksum", "checksum_url");
    }
    if (auto name = cfg["source"]["package"].value<std::string>()) {
        check(std::regex_match(*name, std::regex("[A-Za-z0-9_][A-Za-z0-9_.+-]*")), "Invalid source.package");
    }
    if (auto repo = cfg["source"]["repository"].value<std::string>()) {
        auto pattern = src != "github" && src != "forgejo" && src != "codeberg" && src != "gitea"
                           ? "[A-Za-z0-9_.-]+(/[A-Za-z0-9_.-]+)+"
                           : "[A-Za-z0-9_.-]+/[A-Za-z0-9_.-]+";
        check(!std::regex_search(*repo, std::regex("(^|/)[.]{1,2}(/|$)")), "Invalid repository component");
        check(std::regex_match(*repo, std::regex(pattern)), "Expected source.repository = owner/project");
    }
    for (auto key : {"url", "host"}) {
        if (auto url = cfg["source"][key].value<std::string>()) {
            check(url->starts_with("https://") && url->find_first_of(" \r\n\t") == std::string::npos,
                  std::string("Expected HTTPS source.") + key);
            if (std::string_view(key) == "host") {
                check(
                    std::regex_match(*url, std::regex("https://[a-zA-Z0-9.-]+(:[0-9]+)?(/[a-zA-Z0-9_-]+)*")),
                    "Expected HTTPS API host without trailing slash");
            }
            resolve(*url, *url);
        }
    }
    for (auto section : {"source", "checksum"}) {
        if (auto pattern = cfg[section]["regex"].value<std::string>()) {
            RE2 re(*pattern);
            check(re.ok() && re.NumberOfCapturingGroups() > 0,
                  std::string(section) + ".regex requires a valid RE2 capture group");
        }
    }
    if (src == "html") {
        html_links("<html></html>", cfg["source"]["selector"].value_or(std::string{}), "href");
    }
    if (src == "json") {
        validate_paths(cfg);
    }
    if (sum == "header") {
        auto key = cfg["checksum"]["header"].value_or(std::string("Content-Digest"));
        check(std::regex_match(key, std::regex("[A-Za-z0-9_-]+")), "Invalid checksum.header");
        check(!std::regex_match(key, std::regex("etag|if-none-match", std::regex::icase)),
              "ETag is not a SHA-256 checksum");
    }
    if (sum == "config") {
        check(std::regex_match(cfg["checksum"]["sha256"].value_or(std::string{}), std::regex("[0-9a-f]{64}")),
              "Set checksum.sha256 to 64 lowercase hex characters");
    }

    if (cfg["trust"]["allow_unsigned"].value_or(false)) {
        check(release || (src == "direct" && sum == "config"),
              "trust.allow_unsigned requires a release profile or a direct URL with pinned checksum.sha256");
    }
    return release_profile;
}

void expand_variables(toml::table& cfg, const Variables& vars) {
    auto expand_field = [&](const char* section, const char* field) {
        auto* node = cfg[section][field].as_string();
        if (!node) {
            return;
        }
        auto& text = node->get();
        size_t pos = 0;
        while ((pos = text.find("${", pos)) != std::string::npos) {
            auto end = text.find('}', pos + 2);
            check(end != std::string::npos, std::string("Unclosed variable in ") + section + "." + field);
            auto name = text.substr(pos + 2, end - pos - 2);
            check(name == "releasever" || name == "basearch",
                  "Unknown variable ${" + name + "}. Use ${releasever} or ${basearch}");
            const auto& value = name == "releasever" ? vars.releasever : vars.basearch;
            check(!value.empty(),
                  "Missing " + name + ". Run dnf rpmbridge validate with the correct DNF settings");
            check(value != "." && value != ".." &&
                      value.find_first_not_of(
                          "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789._-") ==
                          std::string::npos,
                  "Invalid DNF " + name);
            text.replace(pos, end - pos + 1, value);
            pos += value.size();
        }
    };
    for (auto field : {"asset", "tag", "url", "template", "repository", "host"}) {
        expand_field("source", field);
    }
    expand_field("checksum", "checksum_url");
}

} // namespace rpmbridge::core
