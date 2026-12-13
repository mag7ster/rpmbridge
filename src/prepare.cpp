#include <sys/stat.h>
#include "engine.hpp"
#include "hash.hpp"
#include <unistd.h>
#include <cstring>
#include <toml++/toml.hpp>
#include <sys/file.h>
#include <arpa/inet.h>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <set>
#include <regex>
#include <memory>
// C API field name conflicts with the C++20 keyword.
#define requires cr_requires
#include <createrepo_c/createrepo_c.h>
#undef requires
namespace fs = std::filesystem;
using namespace std;
string readfile(fs::path p) {
    ifstream f(p, ios::binary);
    check(bool(f), "Cannot read " + p.string());
    return {istreambuf_iterator<char>(f), {}};
}
void writefile(fs::path p, string_view data) {
    ofstream out;
    out.exceptions(ios::failbit | ios::badbit);
    out.open(p, ios::binary);
    out.write(data.data(), data.size());
    out.close();
}
constexpr size_t max_header = 16 << 20;
string header(const Asset &a) {
    string data;
    auto extend = [&](uint64_t end) {
        auto start = data.size();
        check(start < end && end < a.size && end <= max_header, "Invalid RPM header size or exceeded 16 MiB");
        data += fetch(a.url, end - start, to_string(start) + "-" + to_string(end - 1), a.size);
    };
    auto boundary = [&](size_t offset) {
        extend(offset + 16);
        auto word = [&](int pos) {
            uint32_t x;
            memcpy(&x, data.data() + offset + pos, 4);
            return uint64_t(ntohl(x));
        };
        check(word(0) == 0x8eade801, "Invalid RPM header magic");
        return offset + 16 + 16 * word(8) + word(12);
    };
    auto start = (boundary(96) + 7) & ~uint64_t(7);
    extend(boundary(start));
    return data;
}
using Package = unique_ptr<cr_Package, decltype(&cr_package_free)>;
Package load(const fs::path &path, const Asset &a) {
    GError *error = nullptr;
    Package p(cr_package_from_rpm(path.c_str(), CR_CHECKSUM_SHA256, a.url.c_str(), nullptr, 10, nullptr,
                                  CR_HDRR_NONE, &error),
              cr_package_free);
    if (!p)
        throw runtime_error(error ? error->message : "Invalid RPM");
    return p;
}
Package package(Asset a, const fs::path &root, const fs::path &tmp, bool full) {
    check(a.url.starts_with("https://") && a.url.find_first_of(" \t\r\n") == string::npos &&
              a.url.find('\0') == string::npos,
          "Expected HTTPS RPM URL");
    check(a.digest.empty() || regex_match(a.digest, regex("[0-9a-f]{64}")), "Invalid SHA-256");
    auto cached = root / (a.digest + ".header");
    auto path = tmp / "prefix.rpm";
    if (!a.digest.empty() && a.size && fs::exists(cached))
        path = cached;
    else {
        string prefix;
        if (a.size && !a.digest.empty()) {
            try {
                prefix = header(a);
            } catch (const RangeError &) {
                if (!full)
                    throw;
            }
        }
        if (prefix.empty()) {
            check(full, "Missing SHA-256 or size, configure [checksum]");
            auto rpm = tmp / "download.rpm";
            unique_ptr<FILE, decltype(&fclose)> f(fopen(rpm.c_str(), "wb"), fclose);
            check(bool(f), "Cannot open temporary RPM");
            fetch(a.url, min<uint64_t>(a.size ? a.size : 1ULL << 31, 1ULL << 31), "", 0, f.get());
            check(fclose(f.release()) == 0, "Failed to write RPM");
            check(!a.size || a.size == fs::file_size(rpm), "Size mismatch");
            a.size = fs::file_size(rpm);
            auto p = load(rpm, a);
            check(a.digest.empty() || a.digest == p->pkgId, "SHA-256 mismatch");
            a.digest = p->pkgId;
            cached = root / (a.digest + ".header");
            check(p->rpm_header_end <= max_header && p->rpm_header_end > 112, "Invalid header length");
            prefix.resize(p->rpm_header_end);
            check(bool(ifstream(rpm, ios::binary).read(prefix.data(), prefix.size())), "Truncated RPM");
            fs::remove(rpm);
        }
        writefile(path, prefix);
    }
    auto p = load(path, a);
    check(a.size > fs::file_size(path) && a.size <= INT64_MAX, "Invalid RPM size");
    if (path != cached)
        fs::rename(path, cached);
    p->pkgId = g_string_chunk_insert(p->chunk, a.digest.c_str());
    p->size_package = a.size;
    return p;
}
void repository(const fs::path &dir, const vector<Package> &packages) {
    fs::create_directories(dir);
    auto md = cr_repomd_new();
    GError *err = nullptr;
    auto ensure = [&](bool ok) {
        if (!ok || err)
            throw runtime_error(err ? err->message : "Failed to generate repodata");
    };
    for (auto [name, type] : {pair{"primary", CR_XMLFILE_PRIMARY}, pair{"filelists", CR_XMLFILE_FILELISTS},
                              pair{"other", CR_XMLFILE_OTHER}}) {
        auto path = dir / (string(name) + ".xml.gz");
        auto file = cr_xmlfile_open(path.c_str(), type, CR_CW_GZ_COMPRESSION, &err);
        ensure(file);
        ensure(!cr_xmlfile_set_num_of_pkgs(file, packages.size(), &err));
        for (auto &pkg : packages)
            ensure(!cr_xmlfile_add_pkg(file, pkg.get(), &err));
        ensure(!cr_xmlfile_close(file, &err));
        auto rec = cr_repomd_record_new(name, path.c_str());
        ensure(!cr_repomd_record_fill(rec, CR_CHECKSUM_SHA256, &err));
        ensure(!cr_repomd_record_rename_file(rec, &err));
        cr_repomd_set_record(md, rec);
    }
    auto xml = cr_xml_dump_repomd(md, &err);
    ensure(xml);
    writefile(dir / "repomd.xml", xml);
    g_free(xml);
    cr_repomd_free(md);
}
struct Temp {
    fs::path dir;
    ~Temp() {
        error_code ec;
        fs::remove_all(dir, ec);
    }
};
void prepare(fs::path file, fs::path root, string mode, string key) {
    auto text = readfile(file);
    check(key == sha(text), "Configuration changed, retry");
    auto cfg = toml::parse(text);
    validate(cfg);
    umask(0077);
    fs::create_directories(root);
    auto lock = open((root / "lock").c_str(), O_CREAT | O_RDWR | O_CLOEXEC, 0600);
    check(lock >= 0 && !flock(lock, LOCK_EX), "Cannot lock cache");
    // A previous worker may have been interrupted before its temporary directory was removed.
    for (const auto &entry : fs::directory_iterator(root))
        if (entry.path().filename().string().starts_with("tmp-"))
            fs::remove_all(entry.path());
    auto current = root / (key + ".current");
    struct stat st{};
    if (!lstat(current.c_str(), &st) && fs::exists(current / "repodata/repomd.xml") &&
        (mode == "offline" || (mode == "normal" && time(nullptr) - st.st_mtime < 3600)))
        return;
    check(mode != "offline", "No cached metadata, run dnf makecache");
    string pattern = (root / "tmp-XXXXXX").string();
    check(mkdtemp(pattern.data()), "Cannot create temporary directory");
    Temp tmp{pattern};
    auto assets = discover(cfg);
    check(!assets.empty() && assets.size() <= 100, "Expected 1-100 RPMs, check source.asset and source.tag");
    cr_package_parser_init();
    cr_xml_dump_init();
    vector<Package> packages;
    set<string> names;
    string identity;
    for (auto &asset : assets) {
        auto p = package(asset, root, tmp.dir, cfg["metadata"]["allow_full_download"].value_or(false));
        auto name = cr_package_nevra(p.get());
        check(names.insert(name).second, "Duplicate NEVRA, narrow source.asset");
        g_free(name);
        identity += string(p->pkgId) + " " + to_string(p->size_package) + " " + asset.url + "\n";
        packages.push_back(std::move(p));
    }
    auto dest = root / ("repo-" + sha(identity));
    if (!fs::exists(dest)) {
        repository(tmp.dir / "repo/repodata", packages);
        fs::rename(tmp.dir / "repo", dest);
    }
    fs::create_symlink(dest, tmp.dir / "next");
    fs::rename(tmp.dir / "next", current);
}
int main(int argc, char **argv) {
    if (argc == 3 && string(argv[1]) == "--check") {
        try {
            validate(toml::parse_file(argv[2]));
            return 0;
        } catch (const exception &e) {
            cerr << argv[2] << ": " << e.what() << endl;
            return 1;
        }
    }
    if (argc != 5)
        return 2;
    alarm(180);
    try {
        prepare(argv[1], argv[2], argv[3], argv[4]);
        return 0;
    } catch (const exception &e) {
        cerr << argv[1] << ": " << e.what() << endl;
        return 1;
    }
}
