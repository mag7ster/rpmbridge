#include "rpm.h"

#include "cache/cache.h"
#include "net/http.h"

#include <bit>
#include <cstring>
#include <format>
#include <fstream>
#include <iostream>
#include <regex>
#include <rpm/header.h>
#include <rpm/rpmio.h>
#include <utility>

namespace rpmbridge::core {

namespace fs = std::filesystem;

namespace {
constexpr size_t max_header = 16 << 20;

std::string header(const Asset& a) {
    std::string data;
    auto extend = [&](uint64_t end) {
        auto start = data.size();
        check(start < end && end < a.size && end <= max_header, "Invalid RPM header size or exceeded 16 MiB");
        data += fetch(a.url, end - start, std::format("{}-{}", start, end - 1), a.size);
    };
    auto boundary = [&](size_t offset) {
        extend(offset + 16);
        auto word = [&](int pos) {
            uint32_t x;
            memcpy(&x, data.data() + offset + pos, 4);
            if constexpr (std::endian::native == std::endian::little) {
                x = std::byteswap(x);
            }
            return static_cast<uint64_t>(x);
        };
        check(word(0) == 0x8eade801, "Invalid RPM header magic");
        return offset + 16 + 16 * word(8) + word(12);
    };
    auto start = (boundary(96) + 7) & ~uint64_t{7};
    extend(boundary(start));
    return data;
}

Package load(const fs::path& path, const Asset& a) {
    std::unique_ptr<GError, decltype(&g_error_free)> error{nullptr, g_error_free};
    Package p(cr_package_from_rpm(path.c_str(), CR_CHECKSUM_SHA256, a.url.c_str(), nullptr, 10, nullptr,
                                  CR_HDRR_NONE, std::out_ptr(error)),
              cr_package_free);
    if (!p) {
        throw std::runtime_error(error ? error->message : "Invalid RPM");
    }
    return p;
}

void report_signature(const fs::path& path, bool approving) {
    auto fd = Fopen(path.c_str(), "r.ufdio");
    check(fd != nullptr, "Cannot open RPM signature header");
    auto sig = Fseek(fd, 96, SEEK_SET) == 0 ? headerRead(fd, HEADER_MAGIC_YES) : nullptr;
    Fclose(fd);
    check(sig != nullptr, "Cannot inspect RPM signature header");
    bool present = false;
    for (auto key : {RPMSIGTAG_OPENPGP, RPMSIGTAG_RSA, RPMSIGTAG_DSA, RPMSIGTAG_PGP, RPMSIGTAG_GPG}) {
        present |= headerIsEntry(sig, key);
    }
    headerFree(sig);
    if (!present) {
        check(!approving, "Manual approval requires a signed RPM");
        std::cerr << "Warning: unsigned RPM. Default DNF signature checks will reject it.\n";
    } else {
        std::cerr << "Signature present. Trust has not been verified.\n";
    }
}

} // namespace

Package package(Asset a, const Cache& cache, Download policy, bool inspect) {
    const bool full = policy == Download::fallback || policy == Download::approve;
    check(policy != Download::headers || !a.digest.empty(),
          "Missing SHA-256 or size, configure [checksum] or trust.missing_checksum = 'manual'");
    check((policy != Download::approve && policy != Download::pending) || a.digest.empty(),
          "Expected an RPM without a checksum");
    check(a.url.starts_with("https://") && a.url.find_first_of(" \t\r\n") == std::string::npos &&
              a.url.find('\0') == std::string::npos,
          "Expected HTTPS RPM URL");
    check(a.digest.empty() || std::regex_match(a.digest, std::regex("[0-9a-f]{64}")), "Invalid SHA-256");
    auto cached = cache.root / (a.digest + ".header");
    auto path = cache.workdir() / "prefix.rpm";
    Package p(nullptr, cr_package_free);
    if (!a.digest.empty() && a.size && fs::exists(cached)) {
        try {
            auto bytes = fs::file_size(cached);
            check(bytes <= max_header && a.size > bytes, "Invalid cached RPM size");
            p = load(cached, a);
            check(std::cmp_equal(p->rpm_header_end, bytes), "Invalid cached RPM header length");
            path = cached;
        } catch (const std::runtime_error& e) {
            std::cerr << "Discarding damaged RPM header: " << e.what() << '\n';
            p.reset();
            fs::remove(cached);
        }
    }
    if (!p) {
        std::string prefix;
        if (a.size && (!a.digest.empty() || policy == Download::pending)) {
            try {
                prefix = header(a);
            } catch (const RangeError&) {
                if (!full) {
                    throw;
                }
            }
        }
        if (prefix.empty()) {
            check(full, "Missing SHA-256 or size, configure [checksum]");
            auto rpm = cache.workdir() / "download.rpm";
            std::ofstream output;
            output.exceptions(std::ios::failbit | std::ios::badbit);
            output.open(rpm, std::ios::binary);
            fetch(a.url, std::min<uint64_t>(a.size ? a.size : 1ULL << 31, 1ULL << 31), "", 0, &output);
            output.close();
            check(!a.size || a.size == fs::file_size(rpm), "Size mismatch");
            a.size = fs::file_size(rpm);
            p = load(rpm, a);
            check(a.digest.empty() || a.digest == p->pkgId, "SHA-256 mismatch");
            a.digest = p->pkgId;
            cached = cache.root / (a.digest + ".header");
            check(std::cmp_less_equal(p->rpm_header_end, max_header) && p->rpm_header_end > 112,
                  "Invalid header length");
            prefix.resize(p->rpm_header_end);
            check(!std::ifstream(rpm, std::ios::binary).read(prefix.data(), prefix.size()).fail(),
                  "Truncated RPM");
            if (policy != Download::approve) {
                fs::remove(rpm);
            } else {
                fs::rename(rpm, cache.root / "approved.rpm");
            }
        }
        writefile(path, prefix);
        p = load(path, a);
    }
    check(a.size > fs::file_size(path) && a.size <= INT64_MAX, "Invalid RPM size");
    if (inspect) {
        report_signature(path, policy == Download::approve);
    }
    p->size_package = a.size;
    if (policy == Download::pending) {
        return p;
    }
    if (path != cached) {
        fs::rename(path, cached);
    } else {
        fs::last_write_time(cached, fs::file_time_type::clock::now());
    }
    p->pkgId = g_string_chunk_insert(p->chunk, a.digest.c_str());
    return p;
}

} // namespace rpmbridge::core
