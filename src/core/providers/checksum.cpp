#include "net/http.h"
#include "providers.h"

#include <algorithm>
#include <array>
#include <curl/curl.h>
#include <memory>
#include <openssl/evp.h>
#include <re2/re2.h>

namespace rpmbridge::core {

using Text = std::unique_ptr<char, decltype(&curl_free)>;

std::string encode(const std::string& text) {
    Text escaped(curl_easy_escape(nullptr, text.c_str(), text.size()), curl_free);
    check(escaped != nullptr, "URL encoding failed");
    return escaped.get();
}

std::string resolve(const std::string& base, const std::string& link) {
    std::unique_ptr<CURLU, decltype(&curl_url_cleanup)> u(curl_url(), curl_url_cleanup);
    check(u && curl_url_set(u.get(), CURLUPART_URL, base.c_str(), CURLU_DISALLOW_USER) == CURLUE_OK &&
              curl_url_set(u.get(), CURLUPART_URL, link.c_str(), CURLU_DISALLOW_USER) == CURLUE_OK,
          "Invalid source URL");
    char* raw = nullptr;
    check(curl_url_get(u.get(), CURLUPART_URL, &raw, 0) == CURLUE_OK, "Failed to resolve URL");
    Text url(raw, curl_free);
    check(std::string_view(raw).starts_with("https://"), "Expected HTTPS URL");
    return raw;
}

std::string expand(std::string pattern, const std::string& token, const std::string& value) {
    size_t pos = 0;
    while ((pos = pattern.find(token, pos)) != std::string::npos) {
        check(pattern.size() - token.size() + value.size() <= 65536, "Expanded URL too long");
        pattern.replace(pos, token.size(), value);
        pos += value.size();
    }
    return pattern;
}

namespace {
std::string from_file(const Asset& item, const toml::table& cfg, const Document& read) {
    auto& url = item.url;
    auto path = url.substr(0, url.find_first_of("?#"));
    Text decoded(curl_easy_unescape(nullptr, path.substr(path.rfind('/') + 1).c_str(), 0, nullptr),
                 curl_free);
    check(decoded != nullptr, "Invalid RPM name");
    std::string name = item.checksum_url.empty() ? std::string(decoded.get()) : item.name;
    auto target = item.checksum_url;
    if (target.empty()) {
        target = expand(cfg["checksum"]["checksum_url"].value_or(std::string{}), "{name}", encode(name));
        target = expand(target, "{url}", url);
    }
    std::string content = read(resolve(url, target));
    std::string pattern = cfg["checksum"]["regex"].value_or(std::string{});
    if (pattern.empty()) {
        std::string hash;
        if ((item.sidecar || (item.checksum_url.empty() &&
                              (target.ends_with(".sha256") || target.ends_with(".sha256sum")))) &&
            RE2::FullMatch(content, R"(\s*([a-fA-F0-9]{64})\s*)", &hash)) {
            return hash;
        }
        auto escaped = RE2::QuoteMeta(name);
        pattern = "(?m)^(?:SHA256 \\(" + escaped +
                  "\\) = ([a-fA-F0-9]{64})|([a-fA-F0-9]{64})[ \\t]+\\*?(?:\\./)?" + escaped + ")\\r?$";
        RE2 lines(pattern);
        re2::StringPiece input(content);
        std::string bsd, gnu;
        check(RE2::FindAndConsume(&input, lines, &bsd, &gnu), "No SHA-256 entry for " + name);
        hash = bsd.empty() ? gnu : bsd;
        check(!RE2::FindAndConsume(&input, lines, &bsd, &gnu), "Multiple SHA-256 entries for " + name);
        return hash;
    }
    RE2 expression(pattern);
    check(expression.ok() && expression.NumberOfCapturingGroups() > 0,
          "checksum.regex requires a capture group");
    re2::StringPiece input(content);
    std::string digest;
    check(RE2::FindAndConsume(&input, expression, &digest) &&
              !RE2::FindAndConsume(&input, expression, &digest),
          "Expected one SHA-256 entry for " + name);
    return digest;
}

} // namespace

void checksum(Asset& item, const toml::table& cfg, const Document& read) {
    auto section = cfg["checksum"];
    auto type = section["provider"].value_or(std::string("api"));
    if (auto length = section["length"].value<int64_t>()) {
        item.size = *length;
    }
    if (type == "config") {
        item.digest = section["sha256"].value_or(std::string{});
    }
    if (type == "file" || !item.checksum_url.empty()) {
        item.digest = from_file(item, cfg, read);
    }
    if (type == "header") {
        item.digest.clear();
        probe(item, section["header"].value_or(std::string("Content-Digest")));
        if (item.digest.starts_with("sha-256=")) {
            std::string data = item.digest.substr(8);
            if (data.starts_with(':') && data.ends_with(':')) {
                data = data.substr(1, data.size() - 2);
            }
            std::array<unsigned char, 33> hash{};
            check(data.size() == 44 && data.ends_with('=') && data[42] != '=' &&
                      EVP_DecodeBlock(hash.data(), reinterpret_cast<const unsigned char*>(data.data()), 44) ==
                          33,
                  "Invalid SHA-256 header");
            item.digest.clear();
            for (int i = 0; i < 32; ++i) {
                item.digest += "0123456789abcdef"[hash[i] >> 4];
                item.digest += "0123456789abcdef"[hash[i] & 15];
            }
        }
    } else if (!item.size) {
        probe(item, "");
    }
    if (item.digest.starts_with("sha256:")) {
        item.digest.erase(0, 7);
    }
    std::transform(item.digest.begin(), item.digest.end(), item.digest.begin(),
                   [](unsigned char c) { return std::tolower(c); });
}

} // namespace rpmbridge::core
