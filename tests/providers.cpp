#include "config.h"
#include "discovery/suggest.h"
#include "fixtures.h"
#include "net/http.h"

#include <fstream>
#include <map>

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
    expectPackage(toml::table{{"source", from_url("https://github.com/a/b", "")}});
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

TEST_F(Discovery, SuggestedGlobsSelectOnlyNativeArchitecture) {
    replies["https://api.github.com/repos/a/b/releases?per_page=30&page=1"] =
        fixture("api/architectures.json");
    toml::table cfg{{"source", from_url("https://github.com/a/b", "")}};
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
    toml::table cfg{{"source", from_url("https://github.com/a/b", "")}};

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
