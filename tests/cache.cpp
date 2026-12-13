#include "cache/cache.h"

#include "metadata.h"
#include "net/http.h"

#include <gtest/gtest.h>

namespace rpmbridge::core {
TEST(GithubAuth, RestrictsCredentialsToReleaseApi) {
    EXPECT_TRUE(github_endpoint("https://api.github.com/repos/a/b"));
    EXPECT_TRUE(github_endpoint("https://api.github.com/repos/a/b/releases?per_page=30&page=1"));
    for (auto url :
         {"https://api.github.com.evil.example/repos/a/b", "https://api.github.com@evil.example/repos/a/b",
          "https://api.github.com/repos/../b", "https://api.github.com/repos/a/b/contents",
          "https://github.com/a/b/releases/download/v1/test.rpm",
          "https://api.github.com/repos/a/b?redirect=1"}) {
        EXPECT_FALSE(github_endpoint(url)) << url;
    }
}

TEST(CacheIO, PropagatesDiskFull) {
    EXPECT_THROW(writefile("/dev/full", "metadata"), std::ios_base::failure);
}

TEST(CacheIO, RejectsSubstringOnlyIndex) {
    auto digest = std::string(64, 'a');
    auto index = "<repomd><!--" + digest + "-primary.xml.gz " + digest + "-filelists.xml.gz " + digest +
                 "-other.xml.gz--></repomd>";
    EXPECT_TRUE(metadata_files(index).front().empty());
}

TEST(CacheIO, RejectsDoctypeInValidIndex) {
    std::string index = "<repomd>";
    for (std::string type : {"primary", "filelists", "other"}) {
        index += "<data type='" + type + "'><location href='repodata/" + std::string(64, 'a') + "-" + type +
                 ".xml.gz'/></data>";
    }
    index += "</repomd>";
    ASSERT_FALSE(metadata_files(index).front().empty());
    EXPECT_TRUE(metadata_files("<!DOCTYPE repomd SYSTEM 'file:///nonexistent'>" + index).front().empty());
}

namespace fs = std::filesystem;
using namespace std::chrono_literals;

TEST(CacheIO, RetainsCurrentGenerationAndTrimsOldestDocumentsFirst) {
    TemporaryDirectory tmp("/tmp/bridge-budget-XXXXXX");
    auto a = tmp.path() / "rpmbridge-a", b = tmp.path() / "rpmbridge-b";
    fs::create_directories(a / "repo-active");
    fs::create_directories(b);
    writefile(a / "lock", "");
    writefile(b / "lock", "");
    fs::create_symlink(a / "repo-active", a / "one.current");
    writefile(a / "repo-active/index", "keep");
    writefile(a / "old.http", "1234");
    writefile(b / "new.http", "1234");
    writefile(a / "test.header", "1234");
    fs::last_write_time(a / "old.http", fs::file_time_type::clock::now() - 2h);
    maintain(tmp.path(), 12);
    EXPECT_FALSE(fs::exists(a / "old.http"));
    EXPECT_TRUE(fs::exists(b / "new.http"));
    maintain(tmp.path(), 4);
    EXPECT_FALSE(fs::exists(a / "test.header"));
    EXPECT_FALSE(fs::exists(b / "new.http"));
    EXPECT_EQ(readfile(a / "one.current/index"), "keep");
}

TEST(CacheIO, SkipsBusySourcesAndPreservesCurrentHeaders) {
    TemporaryDirectory tmp("/tmp/bridge-locked-XXXXXX");
    auto root = tmp.path() / "rpmbridge-app";
    fs::create_directories(root / "repo-current");
    fs::create_directory(root / "repo-old");
    fs::create_directory(root / "tmp-crash");
    fs::create_symlink(root / "repo-current", root / "key.current");
    writefile(root / "repo-current/headers", "active\n");
    writefile(root / "active.header", "keep");
    writefile(root / "expired.header", "discard");
    for (auto name : {"active.header", "expired.header", "repo-old"}) {
        fs::last_write_time(root / name, fs::file_time_type::clock::now() - 8 * 24h);
    }
    {
        FileLock writer(root / "lock", FileLock::Mode::writer);
        maintain(tmp.path());
        EXPECT_TRUE(fs::exists(root / "tmp-crash"));
    }
    {
        FileLock reader(root, FileLock::Mode::shared);
        maintain(tmp.path());
        EXPECT_TRUE(fs::exists(root / "repo-old"));
    }
    maintain(tmp.path());
    EXPECT_FALSE(fs::exists(root / "tmp-crash"));
    EXPECT_FALSE(fs::exists(root / "repo-old"));
    EXPECT_FALSE(fs::exists(root / "expired.header"));
    EXPECT_TRUE(fs::exists(root / "active.header"));
}

TEST(CacheIO, AppliesPerSourceLimitBeforeGlobalLimit) {
    TemporaryDirectory tmp("/tmp/bridge-limit-XXXXXX");
    auto root = tmp.path() / "rpmbridge-source";
    fs::create_directory(root);
    writefile(root / "lock", "");
    writefile(root / "large.http", "x");
    fs::resize_file(root / "large.http", source_budget + 1);
    maintain(tmp.path());
    EXPECT_FALSE(fs::exists(root / "large.http"));
}

TEST(CacheIO, DropsOrphanedCacheButRetainsDisabledSources) {
    TemporaryDirectory tmp("/tmp/bridge-orphan-XXXXXX");
    auto sources = tmp.path() / "sources";
    auto root = tmp.path() / "rpmbridge-app";
    fs::create_directory(sources);
    fs::create_directory(root);
    writefile(root / "lock", "");
    writefile(root / "a.header", "data");
    writefile(sources / "app.toml.disabled", "");
    maintain(tmp.path(), total_budget, sources);
    EXPECT_TRUE(fs::exists(root / "a.header"));
    fs::remove(sources / "app.toml.disabled");
    maintain(tmp.path(), total_budget, sources);
    EXPECT_FALSE(fs::exists(root / "a.header"));
}

} // namespace rpmbridge::core
