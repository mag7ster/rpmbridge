#include "profile.hpp"
#include "providers/providers.hpp"
#include <regex>
#include <set>
using namespace std;
toml::table profile(string id) {
    check(regex_match(id, regex("[a-z][a-z0-9_-]*")), "Invalid release profile name");
    if (id == "codeberg" || id == "gitea")
        id = "forgejo";
    auto file = filesystem::path("/etc/rpmbridge/profiles.d") / (id + ".toml");
    if (!profile_dir.empty())
        file = profile_dir / (id + ".toml");
    else if (!filesystem::exists(file))
        file = filesystem::path("/usr/share/rpmbridge/profiles") / (id + ".toml");
    check(filesystem::is_regular_file(file),
          "Unknown release profile " + id + " (see /etc/rpmbridge/profiles.d)");
    auto p = toml::parse_file(file.string());
    static const set<string> keys = {"host", "path",  "tag",        "assets", "name",
                                     "link", "draft", "prerelease", "size",   "digest"};
    for (auto &[key, node] : p) {
        auto value = node.value_or(string{});
        check(keys.contains(string(key.str())) && !value.empty() && value.find('\0') == string::npos,
              "Invalid profile field " + string(key.str()));
        if (key != "host" && key != "path")
            validate_expression(value);
    }
    for (auto key : {"host", "path", "tag", "assets", "name", "link"})
        check(p.contains(key), string("Missing profile field ") + key);
    auto path = p["path"].value_or(string{});
    check(
        path.starts_with("/") && !path.starts_with("//") &&
            (path.find("{repository}") != string::npos || path.find("{repository_encoded}") != string::npos),
        "Expected profile.path starting with / and containing {repository} or {repository_encoded}");
    for (auto token : {"{repository}", "{repository_encoded}", "{page}"})
        path = expand(path, token, "1");
    check(path.find_first_of("{} \t\r\n") == string::npos, "Invalid profile.path placeholder");
    auto host = p["host"].value_or(string{});
    check(regex_match(host, regex("https://[a-zA-Z0-9.-]+(:[0-9]+)?")), "Invalid profile.host");
    resolve(host, host);
    return p;
}
toml::table from_url(string url, string provider) {
    if (url.ends_with('/'))
        url.pop_back();
    if (url.ends_with(".git"))
        url.resize(url.size() - 4);
    smatch m;
    check(regex_match(url, m, regex("https://([a-zA-Z0-9.-]+(:[0-9]+)?)/(.+)")),
          "Expected https://host/owner/project");
    string host = m[1];
    if (provider.empty()) {
        if (host == "github.com")
            provider = "github";
        else if (host == "gitlab.com")
            provider = "gitlab";
        else if (host == "codeberg.org" || host == "gitea.com")
            provider = "forgejo";
        else
            throw runtime_error(
                "Unknown platform. Specify --provider gitlab, forgejo, github or a local profile");
    }
    toml::table source{{"provider", provider}, {"repository", m[3].str()}};
    if (provider != "github" || host != "github.com")
        source.insert("host", "https://" + host + (provider == "github" ? "/api/v3" : ""));
    return source;
}
