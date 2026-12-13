#include "github.h"
#include "providers.h"

#include <algorithm>
#include <lexbor/css/css.h>
#include <lexbor/html/html.h>
#include <lexbor/selectors/selectors.h>
#include <memory>
#include <re2/re2.h>
#include <set>

namespace rpmbridge::core {
namespace {
using Node = lxb_dom_node_t;

const lxb_char_t* bytes(std::string_view s) {
    return reinterpret_cast<const lxb_char_t*>(s.data());
}

auto parse(const std::string& body) {
    std::unique_ptr<lxb_html_document_t, decltype(&lxb_html_document_destroy)> doc(lxb_html_document_create(),
                                                                                   lxb_html_document_destroy);
    check(doc && lxb_html_document_parse(doc.get(), bytes(body), body.size()) == LXB_STATUS_OK,
          "HTML parser initialization failed");
    return doc;
}

std::string_view attribute(Node* node, std::string_view name) {
    size_t size = 0;
    auto value =
        lxb_dom_element_get_attribute(lxb_dom_interface_element(node), bytes(name), name.size(), &size);
    return value ? std::string_view(reinterpret_cast<const char*>(value), size) : std::string_view{};
}

std::vector<Node*> select(Node* root, std::string_view selector) {
    auto free_parser = [](lxb_css_parser_t* p) { lxb_css_parser_destroy(p, true); };
    auto free_matcher = [](lxb_selectors_t* s) { lxb_selectors_destroy(s, true); };
    std::unique_ptr<lxb_css_parser_t, decltype(free_parser)> parser(lxb_css_parser_create(), free_parser);
    std::unique_ptr<lxb_selectors_t, decltype(free_matcher)> matcher(lxb_selectors_create(), free_matcher);
    check(parser && matcher && lxb_css_parser_init(parser.get(), nullptr) == LXB_STATUS_OK &&
              lxb_selectors_init(matcher.get()) == LXB_STATUS_OK,
          "CSS parser initialization failed");
    std::unique_ptr<lxb_css_selector_list_t, decltype(&lxb_css_selector_list_destroy_memory)> list(
        lxb_css_selectors_parse(parser.get(), bytes(selector), selector.size()),
        lxb_css_selector_list_destroy_memory);
    check(list && parser->status == LXB_STATUS_OK, "Invalid source.selector");
    std::vector<Node*> result;
    auto collect = [](Node* node, lxb_css_selector_specificity_t, void* context) noexcept -> lxb_status_t {
        try {
            static_cast<std::vector<Node*>*>(context)->push_back(node);
        } catch (...) {
            return LXB_STATUS_ERROR_MEMORY_ALLOCATION;
        }
        return LXB_STATUS_OK;
    };
    check(lxb_selectors_find(matcher.get(), root, list.get(), collect, &result) == LXB_STATUS_OK,
          "CSS selector failed");
    return result;
}

void expect(bool valid, const char* field) {
    if (!valid) {
        throw GithubLayoutError(field);
    }
}

std::string text_content(Node* node) {
    size_t length = 0;
    auto* text = lxb_dom_node_text_content(node, &length);
    expect(text != nullptr, "missing text");
    std::string value(reinterpret_cast<const char*>(text), length);
    constexpr auto space = " \t\n\r";
    auto first = value.find_first_not_of(space);
    expect(first != std::string::npos, "empty text");
    return value.substr(first, value.find_last_not_of(space) - first + 1);
}
} // namespace

std::vector<std::string> html_links(const std::string& body, const std::string& selector,
                                    const std::string& name) {
    auto doc = parse(body);
    std::vector<std::string> result;
    for (auto* node : select(lxb_dom_interface_node(doc.get()), selector)) {
        auto value = attribute(node, name);
        if (value.data()) {
            result.emplace_back(value);
        }
    }
    return result;
}

std::vector<GithubRelease> github_releases(const std::string& body, const std::string& repo, bool& archived) {
    auto doc = parse(body);
    auto* root = lxb_dom_interface_node(doc.get());
    archived = std::ranges::any_of(select(root, "div.flash.flash-warn"), [](Node* notice) {
        return text_content(notice).starts_with("This repository was archived");
    });
    auto sections = select(root, "section[aria-label='Releases results'] section");
    expect(!sections.empty() && sections.size() <= 10, "release sections");
    constexpr auto fragment_selector = "include-fragment[src*='/expanded_assets/'], "
                                       "include-fragment[data-deferred-src*='/expanded_assets/']";
    expect(select(root, fragment_selector).size() == sections.size(), "incomplete release list");
    std::vector<GithubRelease> result;
    static const RE2 safe("[a-zA-Z0-9_+-][a-zA-Z0-9_.+-]*(/[a-zA-Z0-9_+-][a-zA-Z0-9_.+-]*)*");
    for (auto* section : sections) {
        auto anchor = attribute(section, "data-release-anchor");
        expect(anchor.starts_with("release-") && attribute(section, "id") == anchor, "release anchor");
        std::string tag(anchor.substr(8));
        expect(RE2::FullMatch(tag, safe), "unsupported tag");
        auto links = select(section, "a.Link--primary[href*='/releases/tag/']");
        expect(links.size() == 1 && attribute(links.front(), "href") == "/" + repo + "/releases/tag/" + tag,
               "release link");
        auto fragments = select(section, fragment_selector);
        expect(fragments.size() == 1, "asset fragment");
        auto url = attribute(fragments.front(), "src");
        if (url.empty()) {
            url = attribute(fragments.front(), "data-deferred-src");
        }
        expect(url == "https://github.com/" + repo + "/releases/expanded_assets/" + tag, "asset tag");
        bool pre = false;
        for (auto* label : select(section, ".Label")) {
            const auto badge = text_content(label);
            if (badge == "Expired" && attribute(label, "class").contains("Label--accent")) {
                continue; // GitHub also labels expired signing keys.
            }
            expect(badge == "Pre-release" || badge == "Latest", "unknown release badge");
            pre |= badge == "Pre-release";
        }
        expect(pre == !select(section, ".Label--warning").empty(), "prerelease badge");
        // A renamed badge class must not silently promote a preview to stable.
        expect(pre || !text_content(section).contains("Pre-release"), "unrecognized prerelease badge");
        result.push_back({tag, pre});
    }
    return result;
}

std::vector<Asset> github_assets(const std::string& body, const std::string& repo, const std::string& tag) {
    auto doc = parse(body);
    auto* root = lxb_dom_interface_node(doc.get());
    auto rows = select(root, "ul > li");
    expect(!rows.empty() && rows.size() <= 1002, "asset rows");
    const auto prefix = "/" + repo + "/releases/download/" + tag + "/";
    std::vector<Asset> result;
    std::set<std::string> seen;
    static const RE2 filename("[a-zA-Z0-9_.+-]+[.]rpm");
    static const RE2 digest("sha256:[0-9a-f]{64}");
    for (auto* row : rows) {
        auto links = select(row, "a");
        expect(links.size() == 1, "asset link");
        auto href = attribute(links.front(), "href");
        if (href.starts_with("/" + repo + "/archive/refs/tags/") ||
            href.starts_with("/" + repo + "/attestations/")) {
            continue;
        }
        expect(href.starts_with(prefix), "asset origin or tag");
        if (!href.ends_with(".rpm")) {
            continue;
        }
        std::string name(href.substr(prefix.size()));
        expect(RE2::FullMatch(name, filename) && seen.insert(name).second, "RPM filename");
        auto sums = select(row, "clipboard-copy");
        expect(sums.size() == 1 && attribute(sums.front(), "aria-label") ==
                                       "Copy to clipboard digest for " + text_content(links.front()),
               "RPM digest association");
        auto sum = attribute(sums.front(), "value");
        expect(RE2::FullMatch(sum, digest), "RPM SHA-256");
        result.push_back({"https://github.com" + std::string(href), std::string(sum), 0, name, tag});
    }
    expect(select(root, "a[href$='.rpm']").size() == result.size(), "unpaired RPM");
    return result;
}
} // namespace rpmbridge::core
