#include "config.h"
#include "discovery/suggest.h"
#include "fixtures.h"
#include "net/http.h"

#include <fstream>
#include <map>

namespace rpmbridge::core {

using namespace std;

// Stand in for HTTP HEAD so unit tests never contact a server.
void probe(Asset& item, const string& header) {
    if (!item.size) {
        item.size = 777;
    }
    if (header == "Content-Digest") {
        item.digest = "sha-256=:AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA=:";
    }
}

class Discovery : public SourceTest {
protected:
    const string base = "https://example.org/downloads/";
    const string sha256 = string(64, 'a');
    map<string, string> replies;
    Document read = [this](const string& url) {
        if (!replies.contains(url)) {
            throw runtime_error("Unexpected URL " + url);
        }
        return replies.at(url);
    };

    static toml::table github_api() {
        auto source = from_url("https://github.com/a/b", "");
        source.insert("github_html", false);
        return source;
    }

    static string fixture(const string& path) {
        ifstream file("tests/fixtures/" + path);
        if (!file) {
            throw runtime_error("Cannot open fixture " + path);
        }
        return {istreambuf_iterator<char>(file), {}};
    }

    void expectPackage(const toml::table& cfg, const string& digest = "", uint64_t size = 777) {
        validate(cfg);
        auto assets = discover(cfg, read);
        ASSERT_EQ(assets.size(), 1u);
        EXPECT_EQ(assets.front().url, base + "app.rpm");
        EXPECT_EQ(assets.front().digest, digest);
        EXPECT_EQ(assets.front().size, size);
    }
};

TEST_F(Discovery, GithubHtmlKeepsEachDigestWithItsOwnAsset) {
    auto cfg = config("github-html");
    validate(cfg);
    const string web = "https://github.com/a/b/releases";
    replies[web] = fixture("api/github-releases.html");
    replies[web + "/expanded_assets/v1"] = fixture("api/github-assets.html");
    Diagnostics report;
    auto assets = discover(cfg, read, &report);
    ASSERT_EQ(assets.size(), 2u);
    EXPECT_EQ(assets.front().digest, string(64, 'b'));
    EXPECT_EQ(assets.back().digest, sha256);
    EXPECT_EQ(assets.back().size, 777u);
    EXPECT_EQ(assets.back().url, web + "/download/v1/app.rpm");
    EXPECT_TRUE(report.project.empty());
    EXPECT_FALSE(report.html_archived);
    replies[web] = fixture("api/github-archive.html") + replies[web];
    discover(cfg, read, &report);
    EXPECT_TRUE(report.html_archived);
    auto& source = *cfg["source"].as_table();
    source.insert("include_prereleases", true);
    source.insert("asset", "app*.rpm");
    replies[web + "/expanded_assets/v2"] = expand(fixture("api/github-assets.html"), "/v1/", "/v2/");
    assets = discover(cfg, read);
    ASSERT_EQ(assets.size(), 2u);
    EXPECT_EQ(assets.front().tag, "v2");
    EXPECT_EQ(assets.back().tag, "v1");
    source.insert("release_limit", 1);
    EXPECT_EQ(discover(cfg, read).size(), 1u);
}

TEST_F(Discovery, GithubHtmlChecksEachTagPathComponent) {
    const string web = "https://github.com/a/b/releases";
    auto cfg = config("github-html");
    auto page = fixture("api/github-releases.html");
    replies[web] = expand(page, "v1", "desktop/v1");
    replies[web + "/expanded_assets/desktop/v1"] =
        expand(fixture("api/github-assets.html"), "v1", "desktop/v1");
    auto assets = discover(cfg, read);
    ASSERT_EQ(assets.size(), 2u);
    EXPECT_EQ(assets.back().tag, "desktop/v1");
    replies[web] = expand(page, "v1", "desktop/../v1");
    replies["https://api.github.com/repos/a/b/releases?per_page=30&page=1"] = fixture("api/releases.json");
    expectPackage(cfg);
}

TEST_F(Discovery, GithubHtmlRestartsFromRestWhenMarkupIsAmbiguous) {
    const string web = "https://github.com/a/b/releases";
    const string api = "https://api.github.com/repos/a/b/releases?per_page=30&page=1";
    auto cfg = config("github-html");
    replies[api] = fixture("api/releases.json");
    auto page = fixture("api/github-releases.html");
    replies[web] = page;
    auto fragment = fixture("api/github-assets.html");
    for (const auto& bad :
         {expand(fragment, "for app.rpm", "for other.rpm"), expand(fragment, "/a/b/", "/elsewhere/b/"),
          expand(fragment, "sha256:", "md5:"), expand(fragment, "/download/v1/", "/download/v3/")}) {
        replies[web + "/expanded_assets/v1"] = bad;
        expectPackage(cfg);
    }
    replies[web + "/expanded_assets/v1"] = fragment;
    replies[web] = expand(page, "Label Label--warning", "NewBadge");
    expectPackage(cfg);
    replies[web] = expand(page, "Pre-release", "Preview");
    expectPackage(cfg);
    replies[web] = expand(page, "/expanded_assets/v1", "/expanded_assets/v3");
    expectPackage(cfg);
    replies[web] = page;
    cfg["source"].as_table()->insert("tag", "missing");
    replies["https://api.github.com/repos/a/b/releases?per_page=30&page=2"] = "[]";
    EXPECT_TRUE(discover(cfg, read).empty());
}

TEST_F(Discovery, GithubHtmlKeepsNetworkErrorsAndPublicationAgeSeparate) {
    auto cfg = config("github-html");
    EXPECT_THROW(discover(cfg,
                          [](const string& url) -> string {
                              EXPECT_EQ(url, "https://github.com/a/b/releases");
                              throw SourceUnavailable("HTTP 429");
                          }),
                 SourceUnavailable);
    cfg.insert("trust", toml::table{{"min_release_age", "1h"}});
    replies["https://api.github.com/repos/a/b/releases?per_page=30&page=1"] = "[]";
    EXPECT_TRUE(discover(cfg, read).empty());
    cfg["source"].as_table()->insert("host", "https://example.org");
    EXPECT_NO_THROW(validate(cfg));
    cfg["source"].as_table()->insert("github_html", true);
    EXPECT_THROW(validate(cfg), runtime_error);
    cfg["source"].as_table()->erase("host");
    cfg["source"].as_table()->insert_or_assign("github_html", "yes");
    EXPECT_THROW(validate(cfg), runtime_error);
}

TEST_F(Discovery, HtmlSelectsPackageAndMatchingManifestEntry) {
    replies[base + "index"] = fixture("api/index.html");
    replies[base + "SHA256SUMS"] = fixture("checksums/SHA256SUMS");
    expectPackage(config("html"), sha256);
}

TEST_F(Discovery, RejectsDuplicateManifestEntries) {
    replies[base + "index"] = fixture("api/index.html");
    auto manifest = fixture("checksums/SHA256SUMS");
    replies[base + "SHA256SUMS"] = manifest + manifest;
    EXPECT_THROW(discover(config("html"), read), runtime_error);
}

TEST_F(Discovery, ReadsBareDigestFromPerPackageFile) {
    replies[base + "app.rpm.sha256"] = fixture("checksums/app.rpm.sha256");
    expectPackage(config("sidecar"), sha256);
}

TEST_F(Discovery, RegexExpandsLinkAndDecodesContentDigest) {
    replies[base + "index"] = fixture("api/index.html");
    expectPackage(config("regex"), string(64, '0'));
}

TEST_F(Discovery, DirectUsesPinnedSizeAndSha256) {
    expectPackage(config("direct"), sha256, 1234);
}

TEST_F(Discovery, JsonReadsSizeAndDigest) {
    replies[base + "index"] = fixture("api/index.json");
    expectPackage(config("json"), sha256, 999);
}

TEST_F(Discovery, GitHubUsesPublicApi) {
    replies["https://api.github.com/repos/a/b/releases?per_page=30&page=1"] = fixture("api/releases.json");
    expectPackage(toml::table{{"source", github_api()}});
}

TEST_F(Discovery, ForgejoUsesCustomHost) {
    replies["https://example.org/api/v1/repos/a/b/releases?limit=30&page=1"] = fixture("api/releases.json");
    expectPackage(toml::table{{"source", from_url("https://example.org/a/b", "forgejo")}});
}

TEST_F(Discovery, CodebergAliasAndUrlUseForgejo) {
    replies["https://codeberg.org/api/v1/repos/a/b/releases?limit=30&page=1"] = fixture("api/releases.json");
    auto source = from_url("https://codeberg.org/a/b.git", "");
    EXPECT_EQ(source["provider"].value_or(string{}), "forgejo");
    expectPackage(toml::table{{"source", source}});
    expectPackage(toml::table{{"source", toml::table{{"provider", "codeberg"}, {"repository", "a/b"}}}});
}

TEST_F(Discovery, GitLabUsesReleaseLinks) {
    replies["https://gitlab.com/api/v4/projects/a%2Fb/releases?per_page=30&page=1"] =
        fixture("api/gitlab.json");
    expectPackage(toml::table{{"source", from_url("https://gitlab.com/a/b", "")}});
}

TEST_F(Discovery, SelfHostedGitLabEncodesSubgroups) {
    replies["https://git.example.org/api/v4/projects/a%2Fsub%2Fb/releases?per_page=30&page=1"] =
        fixture("api/gitlab.json");
    expectPackage(toml::table{{"source", from_url("https://git.example.org/a/sub/b.git", "gitlab")}});
}

TEST_F(Discovery, SmallerReleasePagesKeepTheOffset) {
    auto source = github_api();
    source.insert("tag", "v1");
    int calls = 0;
    Document pages = [&](const std::string& url) {
        ++calls;
        if (calls == 1) {
            return std::string(R"([{"tag_name":"v9","assets":[]}])");
        }
        if (calls == 2) {
            EXPECT_TRUE(url.ends_with("?per_page=30&page=2"));
            throw DocumentTooLarge("limit");
        }
        EXPECT_TRUE(url.ends_with("?per_page=10&page=4"));
        return fixture("api/releases.json");
    };
    auto assets = discover(toml::table{{"source", source}}, pages);
    EXPECT_EQ(assets.at(0).tag, "v1");
    EXPECT_EQ(calls, 3);
}

TEST_F(Discovery, ArchitectureAliasesAndNoarch) {
    auto url = "https://api.github.com/repos/a/b/releases?per_page=30&page=1";
    for (auto alias : {"amd64", "x86-64", "noarch"}) {
        auto body = fixture("api/architectures.json");
        body.replace(body.find("x86_64"), 6, alias);
        replies[url] = body;
        toml::table cfg{{"source", github_api()}};
        EXPECT_EQ(suggest(cfg, read, "x86_64").url, "https://example.org/app.rpm");
    }
    auto body = fixture("api/architectures.json");
    body.replace(body.find("aarch64"), 7, "arm64");
    body.insert(body.find("\"name\": \"app-1.0-1.arm64"), "\"digest\":\"" + sha256 + "\",");
    replies[url] = body;
    toml::table cfg{{"source", github_api()}};
    EXPECT_EQ(suggest(cfg, read, "aarch64").url, "https://example.org/arm.rpm");
}

TEST_F(Discovery, SuggestedGlobsSelectOnlyNativeArchitecture) {
    replies["https://api.github.com/repos/a/b/releases?per_page=30&page=1"] =
        fixture("api/architectures.json");
    toml::table cfg{{"source", github_api()}};
    suggest(cfg, read, "x86_64");
    EXPECT_EQ(cfg["source"]["asset"].value_or(string{}), "app-*.x86_64.rpm");
    EXPECT_EQ(cfg["source"]["tag"].value_or(string{}), "v*");
    validate(cfg);
    auto assets = discover(cfg, read);
    ASSERT_EQ(assets.size(), 1u);
    EXPECT_EQ(assets.front().url, "https://example.org/app.rpm");
}

class ReleaseChecksums : public Discovery {
protected:
    const string api = "https://api.github.com/repos/a/b/releases?per_page=30&page=1";
    toml::table cfg{{"source", github_api()}};

    void SetUp() override {
        Discovery::SetUp();
        replies[api] = fixture("api/checksums.json");
        replies["https://example.org/manifest"] = fixture("checksums/SHA256SUMS");
    }
};

TEST_F(ReleaseChecksums, FindsVersionedManifestOnAddAndRefresh) {
    auto item = suggest(cfg, read, "x86_64");
    EXPECT_EQ(item.digest, sha256);
    EXPECT_FALSE(cfg.contains("checksum"));
    expectPackage(cfg, sha256);
}

TEST_F(ReleaseChecksums, ParsesBsdFormat) {
    replies["https://example.org/manifest"] = "SHA256 (app.rpm) = " + sha256 + "\n";
    expectPackage(cfg, sha256);
}

TEST_F(ReleaseChecksums, NeverUsesBareHashFromSharedManifest) {
    replies["https://example.org/manifest"] = sha256;
    EXPECT_THROW(discover(cfg, read), runtime_error);
}

TEST_F(ReleaseChecksums, ExplicitApiDisablesFallback) {
    cfg.insert("checksum", toml::table{{"provider", "api"}});
    expectPackage(cfg);
}

TEST_F(ReleaseChecksums, ExplicitFileOverridesDiscovery) {
    cfg.insert("checksum", toml::table{{"provider", "file"}, {"checksum_url", "{name}.sha256"}});
    replies[base + "app.rpm.sha256"] = string(64, 'b') + "\n";
    expectPackage(cfg, string(64, 'b'));
}

TEST_F(Discovery, ReportsSkippedReleaseWithoutChangingSelection) {
    replies["https://api.github.com/repos/a/b/releases?per_page=30&page=1"] = fixture("api/diagnostics.json");
    auto source = github_api();
    source.insert("tag", "v*");
    source.insert("asset", "app.rpm");
    Diagnostics report;
    auto assets = discover(toml::table{{"source", source}}, read, &report);
    ASSERT_EQ(assets.size(), 1u);
    EXPECT_EQ(assets.front().tag, "v1");
    EXPECT_EQ(report.project, "https://api.github.com/repos/a/b");
    EXPECT_EQ(report.tag, "v2");
    EXPECT_EQ(report.candidates, vector<string>{"renamed.rpm"});
    source.erase("asset");
    Diagnostics broad;
    assets = discover(toml::table{{"source", source}}, read, &broad);
    EXPECT_EQ(assets.at(0).tag, "v2");
    EXPECT_TRUE(broad.tag.empty());
}

TEST_F(Discovery, IncludesPrereleasesOnlyOnRequestAndAlwaysSkipsDrafts) {
    replies["https://api.github.com/repos/a/b/releases?per_page=30&page=1"] = fixture("api/diagnostics.json");
    auto source = github_api();
    source.insert("tag", "v*");
    for (bool enabled : {false, true}) {
        source.insert_or_assign("include_prereleases", enabled);
        toml::table cfg{{"source", source}};
        validate(cfg);
        Diagnostics report;
        auto assets = discover(cfg, read, &report);
        EXPECT_EQ(assets.at(0).tag, enabled ? "v4" : "v2");
        EXPECT_TRUE(report.tag.empty());
        cfg["source"].as_table()->insert("asset", "app.rpm");
        Diagnostics skipped;
        EXPECT_EQ(discover(cfg, read, &skipped).at(0).tag, "v1");
        EXPECT_EQ(skipped.tag, enabled ? "v4" : "v2");
    }
    source.insert_or_assign("include_prereleases", "true");
    EXPECT_THROW(validate(toml::table{{"source", source}}), runtime_error);
    source.insert_or_assign("include_prereleases", true);
    source.erase("github_html");
    source.insert_or_assign("provider", "gitlab");
    EXPECT_THROW(validate(toml::table{{"source", source}}), runtime_error);
}

TEST_F(Discovery, ReleaseHistoryRespectsLimitAndFilters) {
    auto source = github_api();
    source.insert("tag", "v*");
    source.insert("include_prereleases", true);
    replies["https://api.github.com/repos/a/b/releases?per_page=30&page=1"] = fixture("api/diagnostics.json");
    toml::table cfg{{"source", source}};
    Diagnostics report;
    auto all = discover(cfg, read, &report);
    ASSERT_EQ(all.size(), 3u);
    EXPECT_EQ(all[0].tag, "v4");
    EXPECT_EQ(all[1].tag, "v2");
    EXPECT_EQ(all[2].tag, "v1");
    EXPECT_TRUE(report.tag.empty());
    cfg["source"].as_table()->insert("release_limit", 2);
    EXPECT_EQ(discover(cfg, read).size(), 2u);
    EXPECT_EQ(latest_assets(cfg, read).size(), 1u);
    cfg["source"].as_table()->erase("release_limit");
    cfg.insert("trust", toml::table{{"missing_checksum", "manual"}});
    EXPECT_EQ(discover(cfg, read).size(), 1u);
}

TEST_F(Discovery, RequiresBooleanArchiveFlag) {
    EXPECT_TRUE(archived(R"({"archived":true})"));
    EXPECT_FALSE(archived(R"({"archived":false})"));
    EXPECT_THROW(archived(R"({"archived":"false"})"), runtime_error);
    EXPECT_THROW(archived("{}"), runtime_error);
}

TEST_F(ReleaseChecksums, RejectsGlobThatAlsoMatchesForeignArchitecture) {
    auto data = fixture("api/architectures.json");
    data.erase(data.find(".x86_64"), 7);
    replies[api] = data;
    EXPECT_THROW(suggest(cfg, read, "x86_64"), runtime_error);
}

TEST_F(ReleaseChecksums, MinimumAge) {
    using namespace chrono;
    auto now = sys_days{2026y / January / 4};
    replies[api] =
        R"([{"tag_name":"v2","published_at":"2026-01-01T01:00:00+01:00","assets":[{"name":"app.rpm","browser_download_url":"https://example.org/new.rpm","size":123}]},
                       {"tag_name":"v1","published_at":"2025-01-01T00:00:00Z","assets":[{"name":"app.rpm","browser_download_url":"https://example.org/old.rpm","size":123}]}])";
    cfg.insert("trust", toml::table{{"min_release_age", "72h"}});
    validate(cfg);
    Diagnostics report;
    EXPECT_EQ(discover(cfg, read, &report, now - 1s).at(0).tag, "v1");
    EXPECT_TRUE(report.delay.contains("v2"));
    EXPECT_EQ(discover(cfg, read, nullptr, now).at(0).tag, "v2");
    auto& age = cfg["trust"]["min_release_age"].as_string()->get();
    age = "3d";
    EXPECT_EQ(min_release_age(cfg), 72h);
    age = "5h";
    EXPECT_EQ(min_release_age(cfg), 5h);
    for (auto invalid : {"-3d", "1.5d", "72", "1h30m", "x", "18446744073709551615w"}) {
        age = invalid;
        EXPECT_THROW(validate(cfg), runtime_error);
    }
    age = "1w";
    replies[api] = fixture("api/architectures.json");
    replies["https://api.github.com/repos/a/b/releases?per_page=30&page=2"] = "[]";
    EXPECT_TRUE(discover(cfg, read, nullptr, now).empty());
    age = "0m";
    EXPECT_FALSE(discover(cfg, read, nullptr, now).empty());
}

TEST_F(ReleaseChecksums, InvalidReleaseResponseIsUnavailable) {
    for (auto body : {"<html>", "{}", "[{}]"}) {
        replies[api] = body;
        EXPECT_THROW(discover(cfg, read), SourceUnavailable);
    }
}

TEST_F(ReleaseChecksums, NoEligibleRelease) {
    using namespace chrono;
    auto now = sys_days{2026y / January / 4};
    cfg.insert("trust", toml::table{{"min_release_age", "30m"}});
    replies["https://api.github.com/repos/a/b/releases?per_page=30&page=2"] = "[]";
    for (auto date : {"bad", "2026-01-03T23:30:00.001Z", "2026-01-05T00:00:00Z"}) {
        replies[api] =
            string(R"([{"tag_name":"v1","published_at":")") + date +
            R"(","assets":[{"name":"app.rpm","browser_download_url":"https://example.org/app.rpm"}]}])";
        Diagnostics report;
        EXPECT_TRUE(discover(cfg, read, &report, now).empty());
        EXPECT_FALSE(report.delay.empty());
    }
}

TEST_F(Discovery, InvalidRemoteJsonIsUnavailable) {
    for (auto body : {"<html>", R"({"files":[{}]})", R"({"files":[{"link":42,"sum":"x","bytes":123}]})",
                      R"({"files":[{"link":"a","sum":"x","bytes":-1}]})"}) {
        replies[base + "index"] = body;
        EXPECT_THROW(discover(config("json"), read), SourceUnavailable);
    }
}

TEST_F(Discovery, KeepsChannelAndMatchesDatedAssets) {
    EXPECT_EQ(release_glob("v1.2.3-stable", true), "v*-stable");
    EXPECT_EQ(release_glob("app-20261213.x86_64.rpm", false), "app-*.x86_64.rpm");
    EXPECT_EQ(release_glob("app-1.2.3-1.fc45.x86_64.rpm", false), "app-*.fc45.x86_64.rpm");
}

TEST_F(Discovery, ValidatesPackageConstraint) {
    auto source = github_api();
    source.insert("package", "my-app.x");
    EXPECT_NO_THROW(validate(toml::table{{"source", source}}));
    source.insert_or_assign("package", "app*");
    EXPECT_THROW(validate(toml::table{{"source", source}}), runtime_error);
}

} // namespace rpmbridge::core
