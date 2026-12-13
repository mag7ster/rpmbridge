#pragma once
#include "common.hpp"
#include <filesystem>
#include <vector>
#include <memory>
// The C API uses the C++20 keyword requires as a field name.
#define requires cr_requires
#include <createrepo_c/createrepo_c.h>
#undef requires

class Cache;
using Package = std::unique_ptr<cr_Package, decltype(&cr_package_free)>;
Package package(Asset asset, const Cache &cache, bool full, bool inspect);
void repository(const std::filesystem::path &dir, const std::vector<Package> &packages);
