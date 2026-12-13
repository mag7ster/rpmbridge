#pragma once
#include "profiles/profile.h"

#include <gtest/gtest.h>

namespace rpmbridge::core {

class SourceTest : public testing::Test {
protected:
    void SetUp() override { profile_dir = "profiles"; }

    static toml::table config(const std::string& name) {
        return toml::parse_file("tests/fixtures/config/" + name + ".toml");
    }
};

} // namespace rpmbridge::core
