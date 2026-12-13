#pragma once
#include "common.h"

#include <chrono>
#include <ostream>

namespace rpmbridge::core {

struct SourceUnavailable : std::runtime_error {
    using std::runtime_error::runtime_error;
};

struct RateLimited : SourceUnavailable {
    explicit RateLimited(std::chrono::sys_seconds retry);
    std::chrono::sys_seconds retry;
};

struct DocumentMissing : SourceUnavailable {
    using SourceUnavailable::SourceUnavailable;
};

struct DocumentTooLarge : SourceUnavailable {
    using SourceUnavailable::SourceUnavailable;
};

struct RangeError : std::runtime_error {
    using std::runtime_error::runtime_error;
};

inline constexpr size_t document_limit = 8 << 20;
std::string fetch(const std::string& url, size_t limit = document_limit, std::string range = "",
                  uint64_t total = 0, std::ostream* out = nullptr);
void probe(Asset& asset, const std::string& header);

struct HttpDocument {
    std::string etag, body;
};

bool github_endpoint(const std::string& url);
HttpDocument revalidate(const std::string& url, HttpDocument previous, const std::string& token = {});

} // namespace rpmbridge::core
