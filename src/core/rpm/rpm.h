#pragma once
#include "common.h"

#include <filesystem>
#include <memory>
#include <vector>
// The C API uses the C++20 keyword requires as a field name.
#define requires cr_requires
#include <createrepo_c/createrepo_c.h>
#undef requires

namespace rpmbridge::core {

class Cache;
using Package = std::unique_ptr<cr_Package, decltype(&cr_package_free)>;
Package package(Asset asset, const Cache& cache, bool full, bool inspect);
void repository(const std::filesystem::path& dir, const std::vector<Package>& packages);

} // namespace rpmbridge::core
