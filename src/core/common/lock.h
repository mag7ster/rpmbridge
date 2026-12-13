#pragma once
#include <fcntl.h>
#include <filesystem>
#include <sys/file.h>
#include <system_error>
#include <unistd.h>
#include <utility>

namespace rpmbridge {

class FileLock {
public:
    enum class Mode { shared, exclusive, try_exclusive, writer, try_writer };

    FileLock(const std::filesystem::path& path, Mode mode) {
        const bool writer = mode == Mode::writer || mode == Mode::try_writer;
        const bool attempt = mode == Mode::try_exclusive || mode == Mode::try_writer;
        const auto flags = writer ? (attempt ? O_RDWR : O_CREAT | O_RDWR) : O_RDONLY | O_DIRECTORY;
        fd = ::open(path.c_str(), flags | O_CLOEXEC | O_NOFOLLOW, 0600);
        const auto operation = mode == Mode::shared ? LOCK_SH : attempt ? LOCK_EX | LOCK_NB : LOCK_EX;
        if (fd < 0 || ::flock(fd, operation) != 0) {
            const auto code = errno;
            if (fd >= 0) {
                ::close(std::exchange(fd, -1));
            }
            if (!attempt) {
                throw std::system_error(code, std::generic_category(), "Cannot lock " + path.string());
            }
        }
    }

    FileLock(const FileLock&) = delete;
    FileLock& operator=(const FileLock&) = delete;

    FileLock(FileLock&& other) noexcept : fd(std::exchange(other.fd, -1)) {}

    ~FileLock() {
        if (fd >= 0) {
            ::close(fd);
        }
    }

    explicit operator bool() const noexcept { return fd >= 0; }

private:
    int fd;
};

} // namespace rpmbridge
