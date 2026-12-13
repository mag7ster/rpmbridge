#include "http.h"

#include <charconv>
#include <curl/curl.h>
#include <format>
#include <memory>
#include <re2/re2.h>

namespace rpmbridge::core {

RateLimited::RateLimited(std::chrono::sys_seconds until)
    : SourceUnavailable(std::format("HTTP rate limit, retry after {:%F %T} UTC", until)), retry(until) {
}

namespace {
using namespace std::chrono_literals;

std::string_view response_header(CURL* handle, const char* name) {
    curl_header* h = nullptr;
    if (curl_easy_header(handle, name, 0, CURLH_HEADER, -1, &h) == CURLHE_OK && h->amount == 1) {
        return h->value;
    }
    return {};
}

void check_limit(CURL* handle, long status) {
    auto delay = response_header(handle, "Retry-After");
    bool exhausted = response_header(handle, "X-RateLimit-Remaining") == "0";
    if (status != 429 && !(status == 403 && (exhausted || !delay.empty()))) {
        return;
    }
    auto now = std::chrono::floor<std::chrono::seconds>(std::chrono::system_clock::now());
    auto seconds = [](std::string_view value) {
        int64_t number = 0;
        if (!value.empty()) {
            const auto* end = value.data() + value.size();
            auto parsed = std::from_chars(value.data(), end, number);
            if (parsed.ec == std::errc{} && parsed.ptr == end && number > 0) {
                return std::chrono::seconds(number);
            }
        }
        return 0s;
    };
    auto wait = seconds(delay);
    if (!delay.empty() && wait == 0s) {
        auto date = curl_getdate(delay.data(), nullptr);
        if (date > 0) {
            wait = std::chrono::seconds(date) - now.time_since_epoch();
        }
    }
    if (exhausted) {
        wait = std::max(wait, seconds(response_header(handle, "X-RateLimit-Reset")) - now.time_since_epoch());
    }
    // Do not let a remote server disable a source indefinitely.
    throw RateLimited(now + std::min(wait > 0s ? wait : 60s, 86400s));
}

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
                    HttpDocument* document = nullptr, const std::string& token = {}) {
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
    if (!token.empty()) {
        check(document && github_endpoint(url), "Refusing credentials outside the GitHub release API");
        set(CURLOPT_HTTPAUTH, static_cast<long>(CURLAUTH_BEARER));
        set(CURLOPT_XOAUTH2_BEARER, token.c_str());
    } else {
        set(CURLOPT_FOLLOWLOCATION, 1L);
    }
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
    if (!token.empty() && (status == 401 || (status >= 300 && status < 400 && status != 304))) {
        throw SourceUnavailable(
            "GitHub authorization failed or repository moved. Check github.token and source.repository");
    }
    if (status == 403 || status == 429) {
        check_limit(c.get(), status);
        throw SourceUnavailable("HTTP 403 Forbidden");
    }
    if (document && (status == 404 || status == 410)) {
        throw DocumentMissing("HTTP " + std::to_string(status));
    }
    if ((status >= 500 && !(asset && range.empty() && status == 501)) || status == 404 || status == 410 ||
        status == 408 || code == CURLE_COULDNT_RESOLVE_HOST || code == CURLE_COULDNT_RESOLVE_PROXY ||
        code == CURLE_COULDNT_CONNECT || code == CURLE_OPERATION_TIMEDOUT || code == CURLE_RECV_ERROR ||
        code == CURLE_SEND_ERROR || code == CURLE_GOT_NOTHING) {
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

bool github_endpoint(const std::string& url) {
    static const RE2 api(
        R"(https://api[.]github[.]com/repos/[a-zA-Z0-9_.-]+/[a-zA-Z0-9_.-]+(/releases[?]per_page=(10|30)&page=[0-9]+)?)");
    return !url.contains("/../") && !url.contains("/./") && !url.ends_with("/..") && !url.ends_with("/.") &&
           RE2::FullMatch(url, api);
}

HttpDocument revalidate(const std::string& url, HttpDocument previous, const std::string& token) {
    previous.body = request(url, document_limit, "", 0, nullptr, nullptr, "", &previous, token);
    return previous;
}

} // namespace rpmbridge::core
