#include "http.h"

#include <charconv>
#include <curl/curl.h>
#include <memory>

namespace rpmbridge::core {

namespace {
struct Response {
    CURL* handle;
    size_t limit;
    std::string range, body;
    std::ostream* file;
    size_t received = 0;
    bool too_large = false;
};

size_t consume(char* data, size_t size, size_t n, void* arg) noexcept {
    auto& r = *static_cast<Response*>(arg);
    long status = 0;
    curl_easy_getinfo(r.handle, CURLINFO_RESPONSE_CODE, &status);
    auto bytes = size * n;
    if (status != (r.range.empty() ? 200 : 206)) {
        return 0;
    }
    if (bytes > r.limit - r.received) {
        r.too_large = true;
        return 0;
    }
    r.received += bytes;
    try {
        if (r.file) {
            r.file->write(data, static_cast<std::streamsize>(bytes));
            return *r.file ? bytes : 0;
        }
        r.body.append(data, bytes);
    } catch (...) {
        return 0;
    }
    return bytes;
}

std::string request(const std::string& url, size_t limit, std::string range, uint64_t total,
                    std::ostream* out, Asset* asset, const std::string& header,
                    HttpDocument* document = nullptr) {
    check(url.starts_with("https://") && url.find_first_of(" \r\n\t") == std::string::npos &&
              url.find('\0') == std::string::npos,
          "Expected HTTPS URL");
    std::unique_ptr<CURL, decltype(&curl_easy_cleanup)> c(curl_easy_init(), curl_easy_cleanup);
    check(c != nullptr, "curl initialization failed");
    Response r{c.get(), limit, range, {}, out};
    auto set = [&](CURLoption key, auto value) {
        check(curl_easy_setopt(c.get(), key, value) == CURLE_OK, "curl option failed");
    };
    std::unique_ptr<curl_slist, decltype(&curl_slist_free_all)> headers(nullptr, curl_slist_free_all);
    if (document && !document->etag.empty()) {
        auto& tag = document->etag;
        check(tag.find_first_of("\r\n") == std::string::npos && tag.size() <= 4096, "Invalid cached ETag");
        headers.reset(curl_slist_append(nullptr, ("If-None-Match: " + tag).c_str()));
        check(headers != nullptr, "Cannot allocate request headers");
        set(CURLOPT_HTTPHEADER, headers.get());
    }
    set(CURLOPT_URL, url.c_str());
    set(CURLOPT_USERAGENT, "rpmbridge/" RPMBRIDGE_VERSION);
    set(CURLOPT_FOLLOWLOCATION, 1L);
    set(CURLOPT_MAXREDIRS, 6L);
    set(CURLOPT_PROTOCOLS_STR, "https");
    set(CURLOPT_REDIR_PROTOCOLS_STR, "https");
    set(CURLOPT_DISALLOW_USERNAME_IN_URL, 1L);
    set(CURLOPT_CONNECTTIMEOUT, 10L);
    set(CURLOPT_TIMEOUT, out ? 120L : 30L);
    set(CURLOPT_WRITEFUNCTION, consume);
    set(CURLOPT_WRITEDATA, &r);
    if (!range.empty()) {
        set(CURLOPT_RANGE, range.c_str());
    }
    if (asset && range.empty()) {
        set(CURLOPT_NOBODY, 1L);
    }
    auto code = curl_easy_perform(c.get());
    long status = 0;
    curl_easy_getinfo(c.get(), CURLINFO_RESPONSE_CODE, &status);
    if ((status >= 500 && !(asset && range.empty() && status == 501)) || status == 404 || status == 410 ||
        status == 408 || status == 429 || code == CURLE_COULDNT_RESOLVE_HOST ||
        code == CURLE_COULDNT_RESOLVE_PROXY || code == CURLE_COULDNT_CONNECT ||
        code == CURLE_OPERATION_TIMEDOUT || code == CURLE_RECV_ERROR || code == CURLE_SEND_ERROR ||
        code == CURLE_GOT_NOTHING) {
        throw SourceUnavailable(status >= 400 ? "HTTP " + std::to_string(status)
                                              : std::string(curl_easy_strerror(code)));
    }
    if (document && r.too_large) {
        throw DocumentTooLarge("Metadata response exceeds " + std::to_string(limit) + " bytes");
    }
    if (document && code == CURLE_OK) {
        if (status == 304 && !document->etag.empty()) {
            return std::move(document->body);
        }
        curl_header* h = nullptr;
        document->etag.clear();
        if (status == 200 && curl_easy_header(c.get(), "ETag", 0, CURLH_HEADER, -1, &h) == CURLHE_OK &&
            h->amount == 1) {
            std::string tag = h->value;
            if (tag.size() <= 4096 && (tag.starts_with('"') || tag.starts_with("W/\"")) &&
                tag.ends_with('"') && tag.find_first_of("\r\n") == std::string::npos) {
                document->etag = tag;
            }
        }
    }
    if (asset) {
        if (range.empty()) {
            if (status == 405 || status == 501) {
                return {};
            }
            check(code == CURLE_OK && status == 200, "HEAD failed, HTTP " + std::to_string(status));
            curl_off_t size = 0;
            curl_easy_getinfo(c.get(), CURLINFO_CONTENT_LENGTH_DOWNLOAD_T, &size);
            if (!asset->size && size > 0) {
                asset->size = size;
            }
            curl_header* h = nullptr;
            if (!header.empty() &&
                curl_easy_header(c.get(), header.c_str(), 0, CURLH_HEADER, -1, &h) == CURLHE_OK) {
                check(h->amount == 1, "Multiple checksum headers");
                asset->digest = h->value;
            }
        } else if (status == 206) {
            curl_header* h = nullptr;
            check(code == CURLE_OK && r.received == 1 &&
                      curl_easy_header(c.get(), "Content-Range", 0, CURLH_HEADER, -1, &h) == CURLHE_OK,
                  "Failed size probe");
            std::string_view value(h->value);
            check(value.starts_with("bytes 0-0/"), "Invalid Content-Range");
            auto end = value.data() + value.size();
            auto parsed = std::from_chars(value.data() + 10, end, asset->size);
            check(parsed.ec == std::errc{} && parsed.ptr == end, "Invalid Range size");
        } else {
            check(status == 200 || status == 416, "Size probe failed, HTTP " + std::to_string(status));
        }
        return {};
    }
    if (!range.empty()) {
        curl_header* h = nullptr;
        if (status == 200 || status == 416) {
            throw RangeError("Server refused Range, HTTP " + std::to_string(status));
        }
        if (status == 206 &&
            (curl_easy_header(c.get(), "Content-Range", 0, CURLH_HEADER, -1, &h) != CURLHE_OK ||
             h->amount != 1 || h->value != "bytes " + range + "/" + std::to_string(total) ||
             r.received != limit)) {
            throw RangeError("Invalid Content-Range or response length");
        }
    }
    check(code == CURLE_OK && status == (range.empty() ? 200 : 206),
          "HTTP " + std::to_string(status) + " " + curl_easy_strerror(code));
    return r.body;
}

} // namespace

std::string fetch(const std::string& url, size_t limit, std::string range, uint64_t total,
                  std::ostream* out) {
    return request(url, limit, std::move(range), total, out, nullptr, "");
}

void probe(Asset& asset, const std::string& header) {
    request(asset.url, 0, "", 0, nullptr, &asset, header);
    if (!asset.size) {
        request(asset.url, 1, "0-0", 0, nullptr, &asset, "");
    }
}

HttpDocument revalidate(const std::string& url, HttpDocument previous) {
    previous.body = request(url, document_limit, "", 0, nullptr, nullptr, "", &previous);
    return previous;
}

} // namespace rpmbridge::core
