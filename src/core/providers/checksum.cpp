#include "net/http.hpp"
#include "providers.hpp"
#include <curl/curl.h>
#include <openssl/evp.h>
#include <re2/re2.h>
#include <memory>
#include <algorithm>

using namespace std;
using Text = unique_ptr<char, decltype(&curl_free)>;
string encode(const string &text) {
    Text escaped(curl_easy_escape(nullptr, text.c_str(), text.size()), curl_free);
    check(bool(escaped), "URL encoding failed");
    return escaped.get();
}
string resolve(const string &base, const string &link) {
    unique_ptr<CURLU, decltype(&curl_url_cleanup)> u(curl_url(), curl_url_cleanup);
    check(u && curl_url_set(u.get(), CURLUPART_URL, base.c_str(), CURLU_DISALLOW_USER) == CURLUE_OK &&
              curl_url_set(u.get(), CURLUPART_URL, link.c_str(), CURLU_DISALLOW_USER) == CURLUE_OK,
          "Invalid source URL");
    char *raw = nullptr;
    check(curl_url_get(u.get(), CURLUPART_URL, &raw, 0) == CURLUE_OK, "Failed to resolve URL");
    Text url(raw, curl_free);
    check(string_view(raw).starts_with("https://"), "Expected HTTPS URL");
    return raw;
}
string expand(string pattern, const string &token, const string &value) {
    size_t pos = 0;
    while ((pos = pattern.find(token, pos)) != string::npos) {
        check(pattern.size() - token.size() + value.size() <= 65536, "Expanded URL too long");
        pattern.replace(pos, token.size(), value);
        pos += value.size();
    }
    return pattern;
}
static string from_file(const Asset &item, const toml::table &cfg, const Document &read) {
    auto &url = item.url;
    auto path = url.substr(0, url.find_first_of("?#"));
    Text decoded(curl_easy_unescape(nullptr, path.substr(path.rfind('/') + 1).c_str(), 0, nullptr),
                 curl_free);
    check(bool(decoded), "Invalid RPM name");
    string name = item.checksum_url.empty() ? string(decoded.get()) : item.name;
    auto target = item.checksum_url;
    if (target.empty()) {
        target = expand(cfg["checksum"]["checksum_url"].value_or(string{}), "{name}", encode(name));
        target = expand(target, "{url}", url);
    }
    string content = read(resolve(url, target));
    string pattern = cfg["checksum"]["regex"].value_or(string{});
    if (pattern.empty()) {
        string hash;
        if ((item.sidecar || (item.checksum_url.empty() &&
                              (target.ends_with(".sha256") || target.ends_with(".sha256sum")))) &&
            RE2::FullMatch(content, R"(\s*([a-fA-F0-9]{64})\s*)", &hash))
            return hash;
        auto escaped = RE2::QuoteMeta(name);
        pattern = "(?m)^(?:SHA256 \\(" + escaped +
                  "\\) = ([a-fA-F0-9]{64})|([a-fA-F0-9]{64})[ \\t]+\\*?(?:\\./)?" + escaped + ")\\r?$";
        RE2 lines(pattern);
        re2::StringPiece input(content);
        string bsd, gnu;
        check(RE2::FindAndConsume(&input, lines, &bsd, &gnu), "No SHA-256 entry for " + name);
        hash = bsd.empty() ? gnu : bsd;
        check(!RE2::FindAndConsume(&input, lines, &bsd, &gnu), "Multiple SHA-256 entries for " + name);
        return hash;
    }
    RE2 regex(pattern);
    check(regex.ok() && regex.NumberOfCapturingGroups() > 0, "checksum.regex requires a capture group");
    re2::StringPiece input(content);
    string digest;
    check(RE2::FindAndConsume(&input, regex, &digest) && !RE2::FindAndConsume(&input, regex, &digest),
          "Expected one SHA-256 entry for " + name);
    return digest;
}
void checksum(Asset &item, const toml::table &cfg, const Document &read) {
    auto section = cfg["checksum"];
    auto type = section["provider"].value_or(string("api"));
    if (auto length = section["length"].value<int64_t>())
        item.size = *length;
    if (type == "config")
        item.digest = section["sha256"].value_or(string{});
    if (type == "file" || !item.checksum_url.empty())
        item.digest = from_file(item, cfg, read);
    if (type == "header") {
        item.digest.clear();
        probe(item, section["header"].value_or(string("Content-Digest")));
        if (item.digest.starts_with("sha-256=")) {
            string data = item.digest.substr(8);
            if (data.starts_with(':') && data.ends_with(':'))
                data = data.substr(1, data.size() - 2);
            unsigned char hash[33];
            check(data.size() == 44 && data.ends_with('=') && data[42] != '=' &&
                      EVP_DecodeBlock(hash, reinterpret_cast<const unsigned char *>(data.data()), 44) == 33,
                  "Invalid SHA-256 header");
            item.digest.clear();
            for (int i = 0; i < 32; ++i) {
                item.digest += "0123456789abcdef"[hash[i] >> 4];
                item.digest += "0123456789abcdef"[hash[i] & 15];
            }
        }
    } else if (!item.size)
        probe(item, "");
    if (item.digest.starts_with("sha256:"))
        item.digest.erase(0, 7);
    transform(item.digest.begin(), item.digest.end(), item.digest.begin(),
              [](unsigned char c) { return tolower(c); });
}
