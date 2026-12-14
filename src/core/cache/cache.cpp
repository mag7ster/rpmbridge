#include "cache.h"

#include "generation.h"
#include "hash.h"
#include "metadata.h"
#include "net/http.h"

#include <array>
#include <chrono>
#include <fstream>
#include <iostream>
#include <memory>
#include <sys/stat.h>
#include <zlib.h>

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
    prefix = generation_prefix(profile);
    const auto timestamp = modified(current);
    if (timestamp && fs::is_symlink(current) &&
        fs::read_symlink(current).filename().string().starts_with(prefix) &&
        (mode == PrepareMode::offline ||
         (mode == PrepareMode::normal &&
          std::chrono::system_clock::now() - *timestamp < generation_lifetime))) {
        if (complete(current)) {
            return false;
        }
        check(mode != PrepareMode::offline, "No cached metadata, damaged snapshot, run dnf makecache");
    }
    if (mode == PrepareMode::offline) {
        throw SourceUnavailable("No cached metadata, run dnf makecache");
    }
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
    trim_source(root, current);
}

namespace {
// gzread also understands uncompressed entries from earlier releases.
HttpDocument cached_document(const fs::path& path) {
    std::unique_ptr<gzFile_s, decltype(&gzclose)> file(gzopen(path.c_str(), "rb"), gzclose);
    if (!file) {
        return {};
    }
    std::string saved;
    std::array<char, 32768> chunk{};
    for (;;) {
        int n = gzread(file.get(), chunk.data(), chunk.size());
        if (n < 0 || saved.size() + n > document_limit + 4097) {
            return {};
        }
        if (!n) {
            break;
        }
        saved.append(chunk.data(), n);
    }
    auto pos = saved.find('\n');
    if (gzclose(file.release()) != Z_OK || pos > 4096 || saved.size() - pos - 1 > document_limit ||
        saved.substr(0, pos).find_first_of("\r\0", 0, 2) != std::string::npos) {
        return {};
    }
    return {saved.substr(0, pos), saved.substr(pos + 1)};
}

void store_document(const fs::path& path, const HttpDocument& doc) {
    std::unique_ptr<gzFile_s, decltype(&gzclose)> file(gzopen(path.c_str(), "wb1"), gzclose);
    check(file && gzputs(file.get(), doc.etag.c_str()) >= 0 && gzputc(file.get(), '\n') >= 0 &&
              gzwrite(file.get(), doc.body.data(), doc.body.size()) == static_cast<int>(doc.body.size()) &&
              gzclose(file.release()) == Z_OK,
          "Cannot save HTTP cache entry");
}
} // namespace

std::string Cache::document(const std::string& url, std::chrono::seconds lifetime) const {
    bool authenticated = !github_token.empty() && github_endpoint(url);
    const auto name = sha(authenticated ? "authenticated:" + url : url) + ".http";
    const auto path = root / name;
    HttpDocument old;
    if (fs::is_regular_file(fs::symlink_status(path)) && fs::file_size(path) <= document_limit + 65536) {
        old = cached_document(path);
        if (!old.body.empty() && lifetime > 0s &&
            fs::file_time_type::clock::now() - fs::last_write_time(path) < lifetime) {
            return old.body;
        }
    }
    // Per-source writers already hold the lock. Keep cooldowns outside failed staging generations.
    const auto origin = url.substr(0, url.find_first_of("/?#", 8));
    const auto marker = sha(authenticated ? "authenticated:" + origin : origin) + ".retry";
    auto retry = root / marker;
    if (fs::is_regular_file(fs::symlink_status(retry))) {
        auto until = modified(retry);
        if (until && *until > std::chrono::system_clock::now()) {
            throw RateLimited(*until);
        }
        fs::remove(retry);
    }
    if (!authenticated && !warned_about_quota && github_endpoint(url)) {
        warned_about_quota = true;
        std::cerr << "Warning: using the anonymous GitHub REST API for " << url
                  << ". Requests count against the shared IP rate limit.\n";
    }
    HttpDocument response;
    try {
        response = revalidate(url, std::move(old), authenticated ? github_token : std::string{});
    } catch (const RateLimited& limit) {
        const auto temp = workdir() / marker;
        writefile(temp, "");
        fs::last_write_time(temp, fs::file_time_type::clock::from_sys(limit.retry));
        fs::rename(temp, retry);
        throw;
    }
    if (lifetime > 0s || !response.etag.empty()) {
        store_document(workdir() / name, response);
    } else {
        fs::remove(path);
    }
    return std::move(response.body);
}

} // namespace rpmbridge::core
