#include <rpm/header.h>
#include <rpm/rpmio.h>
#include <iostream>
#include "net/http.hpp"
#include "rpm.hpp"
#include "cache/cache.hpp"
#include <arpa/inet.h>
#include <cstring>
#include <fstream>
#include <regex>
namespace fs = std::filesystem;
using namespace std;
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
Package load(const fs::path &path, const Asset &a) {
    GError *error = nullptr;
    Package p(cr_package_from_rpm(path.c_str(), CR_CHECKSUM_SHA256, a.url.c_str(), nullptr, 10, nullptr,
                                  CR_HDRR_NONE, &error),
              cr_package_free);
    if (!p)
        throw runtime_error(error ? error->message : "Invalid RPM");
    return p;
}
static void report_signature(const fs::path &path) {
    auto fd = Fopen(path.c_str(), "r.ufdio");
    check(fd != nullptr, "Cannot open RPM signature header");
    auto sig = Fseek(fd, 96, SEEK_SET) == 0 ? headerRead(fd, HEADER_MAGIC_YES) : nullptr;
    Fclose(fd);
    check(sig != nullptr, "Cannot inspect RPM signature header");
    bool present = false;
    for (auto key : {RPMSIGTAG_OPENPGP, RPMSIGTAG_RSA, RPMSIGTAG_DSA, RPMSIGTAG_PGP, RPMSIGTAG_GPG})
        present |= headerIsEntry(sig, key);
    headerFree(sig);
    if (!present)
        cerr << "Warning: unsigned RPM. Default DNF signature checks will reject it.\n";
    else
        cerr << "Signature present. DNF verifies trust during installation.\n";
}
Package package(Asset a, const Cache &cache, bool full, bool inspect) {
    check(a.url.starts_with("https://") && a.url.find_first_of(" \t\r\n") == string::npos &&
              a.url.find('\0') == string::npos,
          "Expected HTTPS RPM URL");
    check(a.digest.empty() || regex_match(a.digest, regex("[0-9a-f]{64}")), "Invalid SHA-256");
    auto cached = cache.root / (a.digest + ".header");
    auto path = cache.tmp / "prefix.rpm";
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
            auto rpm = cache.tmp / "download.rpm";
            unique_ptr<FILE, decltype(&fclose)> f(fopen(rpm.c_str(), "wb"), fclose);
            check(bool(f), "Cannot open temporary RPM");
            fetch(a.url, min<uint64_t>(a.size ? a.size : 1ULL << 31, 1ULL << 31), "", 0, f.get());
            check(fclose(f.release()) == 0, "Failed to write RPM");
            check(!a.size || a.size == fs::file_size(rpm), "Size mismatch");
            a.size = fs::file_size(rpm);
            auto p = load(rpm, a);
            check(a.digest.empty() || a.digest == p->pkgId, "SHA-256 mismatch");
            a.digest = p->pkgId;
            cached = cache.root / (a.digest + ".header");
            check(p->rpm_header_end <= max_header && p->rpm_header_end > 112, "Invalid header length");
            prefix.resize(p->rpm_header_end);
            check(bool(ifstream(rpm, ios::binary).read(prefix.data(), prefix.size())), "Truncated RPM");
            fs::remove(rpm);
        }
        writefile(path, prefix);
    }
    auto p = load(path, a);
    check(a.size > fs::file_size(path) && a.size <= INT64_MAX, "Invalid RPM size");
    if (inspect)
        report_signature(path);
    if (path != cached)
        fs::rename(path, cached);
    else
        fs::last_write_time(cached, fs::file_time_type::clock::now());
    p->pkgId = g_string_chunk_insert(p->chunk, a.digest.c_str());
    p->size_package = a.size;
    return p;
}
