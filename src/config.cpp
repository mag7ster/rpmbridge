#include "config.hpp"
#include "providers/providers.hpp"
#include <re2/re2.h>
#include <map>
#include <set>
#include <regex>
using namespace std;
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
        if (table == "version") {
            check(node.is_integer() && node.value_or(int64_t(0)) == 1, "Expected version = 1");
            continue;
        }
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
                     value.as_string()->get().find('\0') == string::npos &&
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
    if (auto repo = cfg["source"]["repository"].value<string>()) {
        auto pattern =
            src == "gitlab" ? "[A-Za-z0-9_.-]+(/[A-Za-z0-9_.-]+)+" : "[A-Za-z0-9_.-]+/[A-Za-z0-9_.-]+";
        check(regex_match(*repo, regex(pattern)), "Expected source.repository = owner/project");
    }
    for (auto key : {"url", "host"})
        if (auto url = cfg["source"][key].value<string>()) {
            check(url->starts_with("https://") && url->find_first_of(" \r\n\t") == string::npos,
                  string("Expected HTTPS source.") + key);
            resolve(*url, *url);
        }
    for (auto section : {"source", "checksum"})
        if (auto pattern = cfg[section]["regex"].value<string>()) {
            RE2 re(*pattern);
            check(re.ok() && re.NumberOfCapturingGroups() > 0,
                  string(section) + ".regex requires a valid RE2 capture group");
        }
    if (src == "html")
        html_links("<html></html>", cfg["source"]["selector"].value_or(string{}), "href");
    if (src == "json")
        validate_paths(cfg);
    if (sum == "header") {
        auto key = cfg["checksum"]["header"].value_or(string("Content-Digest"));
        check(regex_match(key, regex("[A-Za-z0-9_-]+")), "Invalid checksum.header");
        check(!regex_match(key, regex("etag|if-none-match", regex::icase)), "ETag is not a SHA-256 checksum");
    }
    if (sum == "config")
        check(regex_match(cfg["checksum"]["sha256"].value_or(string{}), regex("[0-9a-f]{64}")),
              "Set checksum.sha256 to 64 lowercase hex characters");

    if (cfg["trust"]["allow_unsigned"].value_or(false))
        check(src == "direct" && sum == "config",
              "Unsigned packages require a direct URL and a pinned lowercase SHA-256");
}
