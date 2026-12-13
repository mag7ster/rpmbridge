#include "metadata.h"

#include <algorithm>
#include <libxml/parser.h>
#include <memory>

namespace rpmbridge {
namespace {
std::string attribute(xmlNode* node, const char* key) {
    std::unique_ptr<xmlChar, xmlFreeFunc> value(xmlGetProp(node, BAD_CAST key), xmlFree);
    return value ? reinterpret_cast<const char*>(value.get()) : "";
}
} // namespace

std::array<std::string, 3> metadata_files(std::string_view index) {
    if (index.size() > 1024 * 1024) {
        return {};
    }
    std::unique_ptr<xmlParserCtxt, decltype(&xmlFreeParserCtxt)> parser(xmlNewParserCtxt(),
                                                                        xmlFreeParserCtxt);
    if (!parser) {
        return {};
    }
    int options = XML_PARSE_NONET | XML_PARSE_NOERROR | XML_PARSE_NOWARNING;
#if LIBXML_VERSION >= 21300
    options |= XML_PARSE_NO_XXE;
#else
    // Fedora 44 lacks XML_PARSE_NO_XXE. Stop at DOCTYPE before parsing any entity declarations.
    parser->sax->internalSubset = [](void* ctx, const xmlChar*, const xmlChar*, const xmlChar*) {
        xmlStopParser(static_cast<xmlParserCtxt*>(ctx));
    };
#endif
    std::unique_ptr<xmlDoc, decltype(&xmlFreeDoc)> doc(xmlCtxtReadMemory(parser.get(), index.data(),
                                                                         static_cast<int>(index.size()),
                                                                         nullptr, nullptr, options),
                                                       xmlFreeDoc);
    if (!doc || doc->intSubset || doc->extSubset) {
        return {};
    }
    auto root = xmlDocGetRootElement(doc.get());
    if (!root || !xmlStrEqual(root->name, BAD_CAST "repomd")) {
        return {};
    }
    constexpr std::array types{"primary", "filelists", "other"};
    std::array<std::string, 3> names;
    for (auto data = xmlFirstElementChild(root); data; data = xmlNextElementSibling(data)) {
        if (!xmlStrEqual(data->name, BAD_CAST "data")) {
            continue;
        }
        auto type = attribute(data, "type");
        auto it = std::ranges::find(types, type);
        if (it == types.end()) {
            return {};
        }
        auto& name = names[it - types.begin()];
        if (!name.empty()) {
            return {};
        }
        for (auto child = xmlFirstElementChild(data); child; child = xmlNextElementSibling(child)) {
            if (!xmlStrEqual(child->name, BAD_CAST "location")) {
                continue;
            }
            auto href = attribute(child, "href");
            if (!name.empty() || !href.starts_with("repodata/") || child->nsDef || !child->properties ||
                child->properties->next) {
                return {};
            }
            name = href.substr(9);
            if (name.size() < 64 || name.substr(64) != "-" + type + ".xml.gz" ||
                name.find_first_not_of("0123456789abcdef") < 64) {
                return {};
            }
        }
        if (name.empty()) {
            return {};
        }
    }
    if (std::ranges::any_of(names, [](const auto& name) { return name.empty(); })) {
        return {};
    }
    return names;
}
} // namespace rpmbridge
