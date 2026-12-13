#include "profile.h"

#include "providers/providers.h"

#include <regex>
#include <set>

namespace rpmbridge::core {

toml::table profile(std::string id) {
    check(std::regex_match(id, std::regex("[a-z][a-z0-9_-]*")), "Invalid release profile name");
    if (id == "codeberg" || id == "gitea") {
        id = "forgejo";
    }
    auto file = std::filesystem::path("/etc/rpmbridge/profiles.d") / (id + ".toml");
    if (!profile_dir.empty()) {
        file = profile_dir / (id + ".toml");
    } else if (!std::filesystem::exists(file)) {
        file = std::filesystem::path("/usr/share/rpmbridge/profiles") / (id + ".toml");
    }
    check(std::filesystem::is_regular_file(file),
          "Unknown release profile " + id + " (see /etc/rpmbridge/profiles.d)");
    auto p = toml::parse_file(file.string());
    static const std::set<std::string> keys = {"host", "path",   "tag",     "assets",
                                               "name", "link",   "draft",   "prerelease",
                                               "size", "digest", "project", "published_at"};
    for (auto& [key, node] : p) {
        auto value = node.value_or(std::string{});
        check(keys.contains(std::string(key.str())) && !value.empty() &&
                  value.find('\0') == std::string::npos,
              "Invalid profile field " + std::string(key.str()));
        if (key != "host" && key != "path" && key != "project") {
            validate_expression(value);
        }
    }
    for (auto key : {"host", "path", "tag", "assets", "name", "link"}) {
        check(p.contains(key), std::string("Missing profile field ") + key);
    }
    for (auto field : {"path", "project"}) {
        if (!p.contains(field)) {
            continue;
        }
        auto path = p[field].value_or(std::string{});
        check(path.starts_with("/") && !path.starts_with("//") &&
                  (path.find("{repository}") != std::string::npos ||
                   path.find("{repository_encoded}") != std::string::npos),
              "Expected profile.path starting with / and containing {repository} or {repository_encoded}");
        for (auto token : {"{repository}", "{repository_encoded}", "{page}"}) {
            path = expand(path, token, "1");
        }
        check(path.find_first_of("{} \t\r\n") == std::string::npos, "Invalid profile.path placeholder");
    }
    auto host = p["host"].value_or(std::string{});
    check(std::regex_match(host, std::regex("https://[a-zA-Z0-9.-]+(:[0-9]+)?")), "Invalid profile.host");
    resolve(host, host);
    return p;
}

toml::table from_url(std::string url, std::string provider) {
    if (url.ends_with('/')) {
        url.pop_back();
    }
    if (url.ends_with(".git")) {
        url.resize(url.size() - 4);
    }
    std::smatch m;
    check(std::regex_match(url, m, std::regex("https://([a-zA-Z0-9.-]+(:[0-9]+)?)/(.+)")),
          "Expected https://host/owner/project");
    std::string host = m[1];
    if (provider.empty()) {
        if (host == "github.com") {
            provider = "github";
        } else if (host == "gitlab.com") {
            provider = "gitlab";
        } else if (host == "codeberg.org" || host == "gitea.com") {
            provider = "forgejo";
        } else {
            throw std::runtime_error(
                "Unknown platform. Specify --provider gitlab, forgejo, github or a local profile");
        }
    }
    toml::table source{{"provider", provider}, {"repository", m[3].str()}};
    if (provider != "github" || host != "github.com") {
        source.insert("host", "https://" + host + (provider == "github" ? "/api/v3" : ""));
    }
    return source;
}

} // namespace rpmbridge::core
