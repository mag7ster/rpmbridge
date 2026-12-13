#pragma once
#include <filesystem>
#include <stdlib.h>
#include <system_error>
#include <utility>

namespace rpmbridge {

class TemporaryDirectory {
public:
    explicit TemporaryDirectory(const std::filesystem::path& pattern) {
        auto buffer = pattern.string();
        if (!::mkdtemp(buffer.data())) {
            throw std::system_error(errno, std::generic_category(), "Cannot create temporary directory");
        }
        directory = std::move(buffer);
    }

    TemporaryDirectory(const TemporaryDirectory&) = delete;
    TemporaryDirectory& operator=(const TemporaryDirectory&) = delete;

    ~TemporaryDirectory() {
        std::error_code ignored;
        std::filesystem::remove_all(directory, ignored);
    }

    [[nodiscard]] const std::filesystem::path& path() const noexcept { return directory; }

private:
    std::filesystem::path directory;
};

} // namespace rpmbridge
