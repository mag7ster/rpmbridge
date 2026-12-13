#include "net/http.hpp"
#include "config.hpp"
#include "providers/providers.hpp"
#include <map>
using namespace std;

static map<string, string> replies;
string fixture(const string &url) {
    check(replies.contains(url), "Unexpected URL " + url);
    return replies.at(url);
}
void probe(Asset &item, const string &header) {
    if (!item.size)
        item.size = 777;
    if (header == "Content-Digest")
        item.digest = "sha-256=:AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA=:";
}
int main() {
    auto invalid = [](const string &cfg) {
        try {
            validate(toml::parse(cfg));
        } catch (const exception &) {
            return;
        }
        throw runtime_error("Unexpectedly accepted " + cfg);
    };
    const string direct = "[source]\nprovider='direct'\nurl='https://example.org/a.rpm'\n";
    validate(toml::parse("version=1\n" + direct));
    invalid("version=2\n" + direct);
    invalid(direct + "unexpected=true");
    invalid("[source]\nprovider='json'\nurl='https://example.org/'\nitems='$['\nlink='$.url'");
    invalid("[source]\nprovider='regex'\nurl='https://example.org/'\nregex='.*'");
    const string base = "https://example.org/downloads/";
    const string sha(64, 'a');
    auto verify = [&](string source, string digest = "", string sum = "", uint64_t size = 777) {
        auto cfg = toml::parse("[source]\n" + source + "\n" + sum);
        validate(cfg);
        auto rows = discover(cfg, fixture);
        check(rows.size() == 1 && rows[0].url == base + "app.rpm" && rows[0].digest == digest &&
                  rows[0].size == size,
              "Mismatch: " + source);
    };
    string url = "url='" + base + "index'\n";
    replies[base + "index"] = R"(<div><a href="ignore">other</a><a class="pkg" href="app.rpm">rpm</a></div>)";
    replies[base + "SHA256SUMS"] = sha + "  app.rpm\n";
    verify(url + "provider='html'\nselector='div > a.pkg[href]'", sha,
           "[checksum]\nprovider='file'\nchecksum_url='SHA256SUMS'");
    verify(url + "provider='regex'\nregex='href=\"(app)\\.rpm\"'\ntemplate='{url}.rpm'", string(64, '0'),
           "[checksum]\nprovider='header'");
    verify("provider='direct'\nurl='" + base + "app.rpm'", sha,
           "[checksum]\nprovider='config'\nsha256='" + sha + "'\nlength=1234", 1234);
    replies[base + "index"] = R"({"files":[{"link":"app.rpm","bytes":999,"sum":"sha256:)" + sha + R"("}]})";
    verify(url + "provider='json'\nitems='$.files[*]'\nlink='$.link'\nsize_path='$.bytes'\ndigest='$.sum'",
           sha, "", 999);
    string releases =
        R"([{"tag_name":"v1","assets":[{"name":"app.rpm","browser_download_url":")" + base + "app.rpm\"}]}]";
    replies["https://api.github.com/repos/a/b/releases?per_page=30&page=1"] = releases;
    verify("provider='github'\nrepository='a/b'");
    replies["https://example.org/api/v1/repos/a/b/releases?limit=30&page=1"] = releases;
    verify("provider='forgejo'\nhost='https://example.org'\nrepository='a/b'");
    replies["https://gitlab.com/api/v4/projects/a%2Fb/releases?per_page=30&page=1"] =
        R"([{"tag_name":"v2","assets":{"links":[{"name":"app.rpm","url":"https://example.org/downloads/app.rpm"}]}}])";
    verify("provider='gitlab'\nrepository='a/b'");
}
