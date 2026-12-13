#include "cache.h"

#include "hash.h"
#include "metadata.h"
#include "net/http.h"

#include <chrono>
#include <fstream>
#include <set>
#include <sys/stat.h>
#include <vector>

namespace rpmbridge::core {

namespace fs = std::filesystem;

std::string readfile(fs::path p) {
    const auto size = fs::file_size(p);
    check(size <= 64ULL << 20, "File exceeds 64 MiB: " + p.string());
    std::ifstream f(p, std::ios::binary);
    std::string data(size, '\0');
    check(f.read(data.data(), static_cast<std::streamsize>(size)) &&
              f.peek() == std::char_traits<char>::eof() && !f.bad(),
          "Cannot read entire file " + p.string());
    return data;
}

void writefile(const fs::path& p, std::string_view data) {
    std::ofstream out;
    out.exceptions(std::ios::failbit | std::ios::badbit);
    out.open(p, std::ios::binary);
    out.write(data.data(), data.size());
    out.close();
}

Cache::Cache(const fs::path& dir, const std::string& key) : current(dir / (key + ".current")), root(dir) {
    umask(0077);
    fs::create_directories(root);
    lock.emplace(root / "lock", FileLock::Mode::writer);
}

using namespace std::chrono_literals;

namespace {
// last_write_time follows symlinks. Cache expiry depends on the pointer's own timestamp.
std::optional<std::chrono::sys_seconds> modified(const fs::path& path) {
    struct stat st{};
    if (::lstat(path.c_str(), &st) != 0) {
        return std::nullopt;
    }
    return std::chrono::sys_seconds{std::chrono::seconds(st.st_mtime)};
}

} // namespace

bool Cache::complete(const fs::path& repo) {
    auto dir = repo / "repodata";
    if (!fs::is_regular_file(dir / "repomd.xml") || fs::file_size(dir / "repomd.xml") > 1024 * 1024) {
        return false;
    }
    auto index = readfile(dir / "repomd.xml");
    auto digest = repo / "repomd.sha256";
    if (!fs::is_regular_file(digest) || fs::file_size(digest) != 64 || readfile(digest) != sha(index)) {
        return false;
    }
    for (const auto& name : metadata_files(index)) {
        if (name.empty() || !fs::is_regular_file(dir / name) || fs::is_empty(dir / name) ||
            fs::file_size(dir / name) > (64ULL << 20) || !name.starts_with(sha(readfile(dir / name)))) {
            return false;
        }
    }
    return true;
}

fs::path Cache::generation(const std::string& identity) const {
    auto base = prefix + sha(identity);
    auto dest = root / base;
    // Keep using a repaired generation even after the damaged original is pruned.
    if (fs::is_symlink(current)) {
        auto active = fs::read_symlink(current);
        if (active.parent_path() == root && active.filename().string().starts_with(base + "-") &&
            !fs::is_symlink(active) && complete(active)) {
            return active;
        }
    }
    if (!fs::exists(dest) || (!fs::is_symlink(dest) && complete(dest))) {
        return dest;
    }
    return root / (base + "-" + workdir().filename().string());
}

bool Cache::begin(PrepareMode mode, std::string_view profile) {
    prefix = profile.empty() ? "repo-" : "repo-v2-" + sha(profile) + "-";
    const auto timestamp = modified(current);
    if (timestamp && fs::is_symlink(current) &&
        fs::read_symlink(current).filename().string().starts_with(prefix) &&
        (mode == PrepareMode::offline ||
         (mode == PrepareMode::normal && std::chrono::system_clock::now() - *timestamp < 1h)) &&
        complete(current)) {
        return false;
    }
    check(mode != PrepareMode::offline, "No cached metadata, run dnf makecache");
    for (const auto& entry : fs::directory_iterator(root)) {
        if (entry.path().filename().string().starts_with("tmp-")) {
            fs::remove_all(entry.path());
        }
    }
    staging.emplace(root / "tmp-XXXXXX");
    return true;
}

void Cache::publish(const fs::path& dest) const {
    for (auto& entry : fs::directory_iterator(workdir())) {
        if (entry.path().extension() == ".http") {
            fs::rename(entry.path(), root / entry.path().filename());
        }
    }
    fs::create_symlink(dest, workdir() / "next");
    fs::rename(workdir() / "next", current);
    prune();
}

std::string Cache::document(const std::string& url, std::chrono::seconds lifetime) const {
    const auto name = sha(url) + ".http";
    const auto path = root / name;
    HttpDocument old;
    if (fs::exists(path)) {
        auto saved = readfile(path);
        auto pos = saved.find('\n');
        if (pos != std::string::npos) {
            old = {saved.substr(0, pos), saved.substr(pos + 1)};
            if (lifetime > 0s && fs::file_time_type::clock::now() - fs::last_write_time(path) < lifetime) {
                return old.body;
            }
        }
    }
    auto response = revalidate(url, std::move(old));
    if (lifetime > 0s || !response.etag.empty()) {
        writefile(workdir() / name, response.etag + "\n" + response.body);
    }
    return std::move(response.body);
}

void Cache::prune() const {
    // Each active DNF reader holds a shared lock on this directory.
    if (FileLock guard{root, FileLock::Mode::try_exclusive}) {
        std::error_code ec;
        const auto cutoff = std::chrono::system_clock::now() - std::chrono::days{7};
        std::set<fs::path> keep;
        std::vector<fs::path> expired;
        for (auto it = fs::directory_iterator(root, ec); !ec && it != fs::directory_iterator();
             it.increment(ec)) {
            const auto& path = it->path();
            const auto timestamp = modified(path);
            if (!timestamp) {
                continue;
            }
            if (path.extension() == ".status" && *timestamp < cutoff &&
                !fs::exists(root / (path.stem().string() + ".current"))) {
                fs::remove(path, ec);
            } else if (path.extension() == ".current") {
                if (path != current && *timestamp < cutoff) {
                    fs::remove(path, ec);
                } else {
                    keep.insert(fs::read_symlink(path, ec));
                }
            } else if (*timestamp < cutoff && (path.extension() == ".header" || path.extension() == ".http" ||
                                               path.filename().string().starts_with("repo-"))) {
                expired.push_back(path);
            }
            if (ec) {
                break;
            }
        }
        if (!ec) {
            for (auto& path : expired) {
                if (!keep.contains(path)) {
                    fs::remove_all(path, ec);
                }
            }
        }
    }
}

} // namespace rpmbridge::core
