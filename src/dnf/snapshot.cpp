#include "hash.h"
#include "metadata.h"
#include "run.h"
#include "workspace.h"

#include <array>
#include <fcntl.h>
#include <fstream>
#include <glib.h>
#include <linux/openat2.h>
#include <memory>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>

namespace rpmbridge::dnf::worker {
namespace fs = std::filesystem;

std::string copy_rpm(const fs::path& source, const fs::path& dest) {
    open_how how{.flags = O_RDONLY | O_CLOEXEC | O_NONBLOCK, .resolve = RESOLVE_NO_SYMLINKS};
    int fd = static_cast<int>(syscall(SYS_openat2, AT_FDCWD, source.c_str(), &how, sizeof(how)));
    struct stat st{};
    if (fd < 0 || fstat(fd, &st) || !S_ISREG(st.st_mode) || st.st_nlink != 1 || st.st_size <= 0 ||
        st.st_size > (1LL << 31)) {
        if (fd >= 0) {
            close(fd);
        }
        throw std::runtime_error("Invalid staged RPM");
    }
    std::unique_ptr<FILE, decltype(&fclose)> input(fdopen(fd, "rb"), fclose);
    if (!input) {
        close(fd);
        throw std::runtime_error("Cannot open staged RPM");
    }
    std::ofstream out;
    out.exceptions(std::ios::failbit | std::ios::badbit);
    out.open(dest, std::ios::binary);
    std::unique_ptr<GChecksum, decltype(&g_checksum_free)> sum(g_checksum_new(G_CHECKSUM_SHA256),
                                                               g_checksum_free);
    std::array<unsigned char, 65536> bytes;
    for (auto left = st.st_size; left > 0;) {
        auto n = fread(bytes.data(), 1, std::min<size_t>(left, bytes.size()), input.get());
        if (!n) {
            throw std::runtime_error("Incomplete staged RPM");
        }
        g_checksum_update(sum.get(), bytes.data(), n);
        out.write(reinterpret_cast<const char*>(bytes.data()), n);
        left -= n;
    }
    out.close();
    return g_checksum_get_string(sum.get());
}

// All path components below the worker cache are untrusted, even after the child exits.
std::string output(const fs::path& path, bool optional) {
    open_how how{.flags = O_RDONLY | O_CLOEXEC | O_NONBLOCK, .resolve = RESOLVE_NO_SYMLINKS};
    int fd = static_cast<int>(syscall(SYS_openat2, AT_FDCWD, path.c_str(), &how, sizeof(how)));
    if (fd < 0) {
        if (optional && errno == ENOENT) {
            return {};
        }
        throw std::system_error(errno, std::generic_category(), path.string());
    }
    struct stat st{};
    if (fstat(fd, &st) || !S_ISREG(st.st_mode) || st.st_nlink != 1 || st.st_size > (64 << 20)) {
        close(fd);
        throw std::runtime_error("Invalid worker output: " + path.string());
    }
    std::string text(st.st_size, '\0');
    auto count = read(fd, text.data(), text.size());
    close(fd);
    if (count != st.st_size) {
        throw std::runtime_error("Incomplete worker output: " + path.string());
    }
    return text;
}

void save(const fs::path& path, const std::string& data) {
    std::ofstream out;
    out.exceptions(std::ios::failbit | std::ios::badbit);
    out.open(path, std::ios::binary);
    out << data;
    out.close();
}

void snapshot(const fs::path& root, const std::string& key, const fs::path& dest) {
    auto generation = fs::read_symlink(root / (key + ".current"));
    if (generation.parent_path() != root || !generation.filename().string().starts_with("repo-")) {
        throw std::runtime_error("Invalid repository cache pointer");
    }
    auto dir = generation / "repodata";
    auto index = output(dir / "repomd.xml");
    if (sha(index) != output(generation / "repomd.sha256")) {
        throw std::runtime_error("Repository index checksum mismatch");
    }
    fs::create_directory(dest / "repodata");
    for (const auto& name : metadata_files(index)) {
        if (name.empty()) {
            throw std::runtime_error("Invalid repository index");
        }
        auto data = output(dir / name);
        if (data.empty() || !name.starts_with(sha(data))) {
            throw std::runtime_error("Repository metadata checksum mismatch");
        }
        save(dest / "repodata" / name, data);
    }
    save(dest / "repodata/repomd.xml", index);
}

} // namespace rpmbridge::dnf::worker
