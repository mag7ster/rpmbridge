#include "config.h"

#include "fixtures.h"

class Validation : public SourceTest {};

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
