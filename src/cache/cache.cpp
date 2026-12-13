#include "cache.hpp"
#include "net/http.hpp"
#include "hash.hpp"
#include <fstream>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>
#include <set>
#include <vector>
namespace fs = std::filesystem;
using namespace std;
string readfile(fs::path p) {
    ifstream f(p, ios::binary);
    check(bool(f), "Cannot read " + p.string());
    return {istreambuf_iterator<char>(f), {}};
}
void writefile(const fs::path &p, string_view data) {
    ofstream out;
    out.exceptions(ios::failbit | ios::badbit);
    out.open(p, ios::binary);
    out.write(data.data(), data.size());
    out.close();
}

Cache::Cache(const fs::path &dir, const string &key) : current(dir / (key + ".current")), root(dir) {
    umask(0077);
    fs::create_directories(root);
    lock = open((root / "lock").c_str(), O_CREAT | O_RDWR | O_CLOEXEC, 0600);
    if (lock < 0 || flock(lock, LOCK_EX)) {
        if (lock >= 0)
            close(lock);
        throw runtime_error("Cannot lock cache");
    }
}
Cache::~Cache() {
    error_code ec;
    if (!tmp.empty())
        fs::remove_all(tmp, ec);
    close(lock);
}
bool Cache::begin(const string &mode) {
    struct stat st{};
    if (!lstat(current.c_str(), &st) && fs::exists(current / "repodata/repomd.xml") &&
        (mode == "offline" || (mode == "normal" && time(nullptr) - st.st_mtime < 3600)))
        return false;
    check(mode != "offline", "No cached metadata, run dnf makecache");
    for (const auto &entry : fs::directory_iterator(root))
        if (entry.path().filename().string().starts_with("tmp-"))
            fs::remove_all(entry.path());
    string pattern = (root / "tmp-XXXXXX").string();
    check(mkdtemp(pattern.data()), "Cannot create temporary directory");
    tmp = pattern;
    return true;
}
void Cache::publish(const fs::path &dest) const {
    for (auto &entry : fs::directory_iterator(tmp))
        if (entry.path().extension() == ".http")
            fs::rename(entry.path(), root / entry.path().filename());
    fs::create_symlink(dest, tmp / "next");
    fs::rename(tmp / "next", current);
    prune();
}

string Cache::document(const string &url) const {
    const auto name = sha(url) + ".http";
    const auto path = root / name;
    HttpDocument old;
    if (fs::exists(path)) {
        auto saved = readfile(path);
        auto pos = saved.find('\n');
        if (pos != string::npos)
            old = {saved.substr(0, pos), saved.substr(pos + 1)};
    }
    auto response = revalidate(url, std::move(old));
    if (!response.etag.empty())
        writefile(tmp / name, response.etag + "\n" + response.body);
    return std::move(response.body);
}

void Cache::prune() const {
    // Each active DNF reader holds a shared lock on this directory.
    const int fd = open(root.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (fd < 0)
        return;
    if (!flock(fd, LOCK_EX | LOCK_NB)) {
        error_code ec;
        const auto cutoff = time(nullptr) - 7 * 24 * 3600;
        set<fs::path> keep;
        vector<fs::path> expired;
        for (auto it = fs::directory_iterator(root, ec); !ec && it != fs::directory_iterator();
             it.increment(ec)) {
            const auto &path = it->path();
            struct stat st{};
            if (lstat(path.c_str(), &st))
                continue;
            if (path.extension() == ".current") {
                if (path != current && st.st_mtime < cutoff)
                    fs::remove(path, ec);
                else
                    keep.insert(fs::read_symlink(path, ec));
            } else if (st.st_mtime < cutoff &&
                       (path.extension() == ".header" || path.extension() == ".http" ||
                        path.filename().string().starts_with("repo-")))
                expired.push_back(path);
            if (ec)
                break;
        }
        if (!ec)
            for (auto &path : expired)
                if (!keep.contains(path))
                    fs::remove_all(path, ec);
    }
    close(fd);
}
