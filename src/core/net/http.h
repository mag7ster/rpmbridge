#pragma once
#include "common.h"

#include <ostream>

namespace rpmbridge::core {

struct SourceUnavailable : std::runtime_error {
    using std::runtime_error::runtime_error;
};

struct DocumentTooLarge : SourceUnavailable {
    using SourceUnavailable::SourceUnavailable;
};

struct RangeError : std::runtime_error {
    using std::runtime_error::runtime_error;
};

std::string fetch(const std::string& url, size_t limit = 8388608, std::string range = "", uint64_t total = 0,
                  std::ostream* out = nullptr);
void probe(Asset& asset, const std::string& header);

struct HttpDocument {
    std::string etag, body;
};

HttpDocument revalidate(const std::string& url, HttpDocument previous);

} // namespace rpmbridge::core
