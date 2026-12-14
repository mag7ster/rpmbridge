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
enum class Download { headers, fallback, pending, approve };
Package package(Asset asset, const Cache& cache, Download policy, bool inspect);
void merge(const std::filesystem::path& inputs, const std::filesystem::path& root,
           const std::string& identity);
void repository(const std::filesystem::path& dir, const std::vector<Package>& packages);

} // namespace rpmbridge::core
