#include "providers.h"

#include <lexbor/css/css.h>
#include <lexbor/html/html.h>
#include <lexbor/selectors/selectors.h>
#include <memory>

namespace rpmbridge::core {

namespace {
const lxb_char_t* bytes(const std::string& s) {
    return reinterpret_cast<const lxb_char_t*>(s.data());
}

struct Links {
    const std::string& attribute;
    std::vector<std::string> values;
};

lxb_status_t collect(lxb_dom_node_t* node, lxb_css_selector_specificity_t, void* context) noexcept {
    auto& links = *static_cast<Links*>(context);
    size_t size = 0;
    auto value = lxb_dom_element_get_attribute(lxb_dom_interface_element(node), bytes(links.attribute),
                                               links.attribute.size(), &size);
    if (value) {
        try {
            links.values.emplace_back(reinterpret_cast<const char*>(value), size);
        } catch (...) {
            return LXB_STATUS_ERROR_MEMORY_ALLOCATION;
        }
    }
    return LXB_STATUS_OK;
}
} // namespace

std::vector<std::string> html_links(const std::string& body, const std::string& selector,
                                    const std::string& attribute) {
    std::unique_ptr<lxb_html_document_t, decltype(&lxb_html_document_destroy)> doc(lxb_html_document_create(),
                                                                                   lxb_html_document_destroy);
    auto free_parser = [](lxb_css_parser_t* p) { lxb_css_parser_destroy(p, true); };
    auto free_matcher = [](lxb_selectors_t* s) { lxb_selectors_destroy(s, true); };
    std::unique_ptr<lxb_css_parser_t, decltype(free_parser)> parser(lxb_css_parser_create(), free_parser);
    std::unique_ptr<lxb_selectors_t, decltype(free_matcher)> matcher(lxb_selectors_create(), free_matcher);
    check(doc && parser && matcher &&
              lxb_html_document_parse(doc.get(), bytes(body), body.size()) == LXB_STATUS_OK &&
              lxb_css_parser_init(parser.get(), nullptr) == LXB_STATUS_OK &&
              lxb_selectors_init(matcher.get()) == LXB_STATUS_OK,
          "HTML parser initialization failed");
    std::unique_ptr<lxb_css_selector_list_t, decltype(&lxb_css_selector_list_destroy_memory)> list(
        lxb_css_selectors_parse(parser.get(), bytes(selector), selector.size()),
        lxb_css_selector_list_destroy_memory);
    check(list && parser->status == LXB_STATUS_OK, "Invalid source.selector");
    Links result{attribute, {}};
    check(lxb_selectors_find(matcher.get(), lxb_dom_interface_node(doc.get()), list.get(), collect,
                             &result) == LXB_STATUS_OK,
          "CSS selector failed");
    return std::move(result.values);
}

} // namespace rpmbridge::core
