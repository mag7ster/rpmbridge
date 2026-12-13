#include "cache/cache.h"

#include "metadata.h"

#include <gtest/gtest.h>

namespace rpmbridge::core {
TEST(CacheIO, PropagatesDiskFull) {
    EXPECT_THROW(writefile("/dev/full", "metadata"), std::ios_base::failure);
}

TEST(CacheIO, RejectsSubstringOnlyIndex) {
    auto digest = std::string(64, 'a');
    auto index = "<repomd><!--" + digest + "-primary.xml.gz " + digest + "-filelists.xml.gz " + digest +
                 "-other.xml.gz--></repomd>";
    EXPECT_TRUE(metadata_files(index).front().empty());
}

} // namespace rpmbridge::core
