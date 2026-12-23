#include "config.h"

#include "approval.h"
#include "fixtures.h"

namespace rpmbridge::core {

class Validation : public SourceTest {};

TEST_F(Validation, ReleasePoliciesAreIndependent) {
    for (bool full : {false, true}) {
        for (bool unsigned_rpm : {false, true}) {
            for (auto age : {"0h", "72h"}) {
                toml::table cfg{
                    {"source", from_url("https://github.com/a/b", "")},
                    {"metadata", toml::table{{"allow_full_download", full}}},
                    {"trust", toml::table{{"allow_unsigned", unsigned_rpm}, {"min_release_age", age}}}};
                EXPECT_NO_THROW(validate(cfg));
                EXPECT_EQ(min_release_age(cfg), std::chrono::hours(age[0] == '0' ? 0 : 72));
            }
        }
    }
}

TEST_F(Validation, ManualApprovalRequiresSignatureAndExplicitDownload) {
    toml::table cfg{{"source", from_url("https://github.com/a/b", "")},
                    {"trust", toml::table{{"missing_checksum", "manual"}}}};
    EXPECT_NO_THROW(validate(cfg));
    auto& trust = *cfg["trust"].as_table();
    trust.insert("allow_unsigned", true);
    EXPECT_THROW(validate(cfg), std::runtime_error);
    trust.erase("allow_unsigned");
    cfg.insert("metadata", toml::table{{"allow_full_download", true}});
    EXPECT_THROW(validate(cfg), std::runtime_error);
    cfg.erase("metadata");
    trust.insert_or_assign("missing_checksum", "ignore");
    EXPECT_THROW(validate(cfg), std::runtime_error);
}

TEST_F(Validation, ApprovalRequiresBothHashesAndExactFields) {
    toml::table record{{"url", "https://example.org/a.rpm"},
                       {"nevra", "a-1-1.noarch"},
                       {"sha256", std::string(64, 'a')},
                       {"header_sha256", std::string(64, 'b')}};
    EXPECT_NO_THROW(validate_approval(record));
    record.insert("extra", true);
    EXPECT_THROW(validate_approval(record), std::runtime_error);
    record.erase("extra");
    record.insert_or_assign("sha256", "bad");
    EXPECT_THROW(validate_approval(record), std::runtime_error);
}

TEST_F(Validation, ReleaseHistoryBoundsAndPins) {
    toml::table cfg{{"source", from_url("https://github.com/a/b", "")}};
    auto& source = *cfg["source"].as_table();
    for (auto count : {0, -1, 11}) {
        source.insert_or_assign("release_limit", count);
        EXPECT_THROW(validate(cfg), std::runtime_error);
    }
    source.insert_or_assign("release_limit", "3");
    EXPECT_THROW(validate(cfg), std::runtime_error);
    source.insert_or_assign("release_limit", 10);
    EXPECT_NO_THROW(validate(cfg));
    cfg.insert("checksum", toml::table{{"provider", "config"}, {"sha256", std::string(64, 'a')}});
    EXPECT_THROW(validate(cfg), std::runtime_error);
    source.insert_or_assign("release_limit", 1);
    EXPECT_NO_THROW(validate(cfg));
    auto direct = config("direct");
    direct["source"].as_table()->insert("release_limit", 2);
    EXPECT_THROW(validate(direct), std::runtime_error);
}

TEST_F(Validation, AcceptsVersionOne) {
    EXPECT_NO_THROW(validate(config("direct")));
}

TEST_F(Validation, RejectsUnknownVersion) {
    auto cfg = config("direct");
    cfg.insert_or_assign("version", 2);
    EXPECT_THROW(validate(cfg), std::runtime_error);
}

TEST_F(Validation, RejectsUnknownSourceField) {
    auto cfg = config("direct");
    cfg["source"].as_table()->insert("unexpected", true);
    EXPECT_THROW(validate(cfg), std::runtime_error);
}

TEST_F(Validation, RejectsMalformedJsonPath) {
    auto cfg = config("json");
    cfg["source"].as_table()->insert_or_assign("items", "$[");
    EXPECT_THROW(validate(cfg), std::runtime_error);
}

TEST_F(Validation, RequiresRegexCaptureGroup) {
    auto cfg = config("regex");
    cfg["source"].as_table()->insert_or_assign("regex", ".*");
    EXPECT_THROW(validate(cfg), std::runtime_error);
}

TEST_F(Validation, RejectsEtagAsChecksum) {
    auto cfg = config("regex");
    cfg["checksum"].as_table()->insert("header", "ETag");
    EXPECT_THROW(validate(cfg), std::runtime_error);
}

TEST_F(Validation, UnsignedDirectRequiresPin) {
    auto cfg = config("direct");
    cfg.insert("trust", toml::table{{"allow_unsigned", true}});
    EXPECT_NO_THROW(validate(cfg));
    cfg.erase("checksum");
    EXPECT_THROW(validate(cfg), std::runtime_error);
}

TEST_F(Validation, RejectsUnsignedHtml) {
    auto cfg = config("html");
    cfg.insert("trust", toml::table{{"allow_unsigned", true}});
    EXPECT_THROW(validate(cfg), std::runtime_error);
}

TEST_F(Validation, AllowsExplicitUnsignedRelease) {
    toml::table cfg{{"source", from_url("https://github.com/a/b", "")},
                    {"trust", toml::table{{"allow_unsigned", true}}}};
    EXPECT_NO_THROW(validate(cfg));
}

TEST_F(Validation, RejectsProfileTraversal) {
    toml::table cfg{{"source", from_url("https://github.com/a/b", "../github")}};
    EXPECT_THROW(validate(cfg), std::runtime_error);
}

TEST_F(Validation, RejectsRepositoryTraversal) {
    toml::table cfg{{"source", from_url("https://github.com/../b", "")}};
    EXPECT_THROW(validate(cfg), std::runtime_error);
}

TEST_F(Validation, RejectsHostCredentials) {
    auto source = from_url("https://gitlab.com/a/b", "");
    source.insert_or_assign("host", "https://user@example.com");
    EXPECT_THROW(validate(toml::table{{"source", source}}), std::runtime_error);
}

TEST_F(Validation, ExpandsReleaseAndArchitectureInSourceAndChecksum) {
    auto cfg = config("sidecar");
    cfg["source"].as_table()->insert_or_assign("url",
                                               "https://example.org/fc${releasever}/app.${basearch}.rpm");
    cfg["checksum"].as_table()->insert_or_assign("checksum_url", "fc${releasever}/{name}.sha256");
    expand_variables(cfg, {"44", "x86_64"});
    validate(cfg);
    EXPECT_EQ(cfg["source"]["url"].value_or(std::string{}), "https://example.org/fc44/app.x86_64.rpm");
    EXPECT_EQ(cfg["checksum"]["checksum_url"].value_or(std::string{}), "fc44/{name}.sha256");
}

TEST_F(Validation, RejectsInvalidVariableNamesAndValues) {
    for (auto asset : {"app.${arch}.rpm", "app.${basearch.rpm", "app.${HOME}.rpm"}) {
        auto cfg = config("html");
        cfg["source"].as_table()->insert("asset", asset);
        EXPECT_THROW(expand_variables(cfg, {"44", "x86_64"}), std::runtime_error);
    }
    auto cfg = config("html");
    cfg["source"].as_table()->insert("asset", "app.${basearch}.rpm");
    EXPECT_THROW(expand_variables(cfg, {"44", "*"}), std::runtime_error);
    EXPECT_THROW(expand_variables(cfg, {}), std::runtime_error);
}

TEST_F(Validation, RejectsAgeWithoutReleaseTimestamp) {
    auto cfg = config("direct");
    cfg.insert("trust", toml::table{{"min_release_age", "5h"}});
    EXPECT_THROW(validate(cfg), std::runtime_error);
    cfg["trust"].as_table()->insert_or_assign("min_release_age", 5);
    EXPECT_THROW(validate(cfg), std::runtime_error);
}

} // namespace rpmbridge::core
