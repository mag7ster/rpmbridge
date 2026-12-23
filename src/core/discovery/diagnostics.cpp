#include "diagnostics.h"

#include "cache/cache.h"
#include "config.h"
#include "rpm/rpm.h"
#include "suggest.h"

#include <iostream>
#include <regex>

namespace rpmbridge::core {

namespace {
// Replace just the quoted value. Reparse and compare the entire table before offering the edit.
std::string replace_filter(std::string text, const char* key, const std::string& pattern) {
    auto original = toml::parse(text);
    auto* node = original["source"][key].as_string();
    check(node != nullptr, "Missing filter, edit the source manually");
    auto region = node->source();
    check(region.begin.line == region.end.line, "Edit multiline filters manually");
    size_t start = 0;
    for (unsigned line = 1; line < region.begin.line; ++line) {
        start = text.find('\n', start) + 1;
    }
    auto first = start + region.begin.column - 1;
    auto length = region.end.column - region.begin.column;
    text.replace(first, length, "'" + pattern + "'");
    node->get() = pattern;
    check(toml::parse(text) == original, "Cannot preserve TOML formatting, edit manually");
    return text;
}
} // namespace

void review_candidates(const Diagnostics& report, const toml::table& cfg, const Document& read, Cache& cache,
                       const Variables& vars, const std::string& previous, const std::string& text,
                       const std::filesystem::path& proposal) {
    if (report.candidates.empty()) {
        return;
    }
    if (report.candidates.size() > 5) {
        std::cerr << "More than five RPM candidates in " << report.tag << ". Narrow the filters manually.\n";
        return;
    }
    const std::regex safe("[A-Za-z0-9._+/-]+");
    if (!std::regex_match(report.tag, safe) ||
        cfg["checksum"]["provider"].value_or(std::string{}) == "config") {
        std::cerr << "Review release " << report.tag << " and any pinned checksum manually.\n";
        return;
    }
    Cache scratch(cache.workdir() / "candidates", "review");
    scratch.begin(PrepareMode::inspect);
    for (const auto& name : report.candidates) {
        std::cerr << "Candidate " << report.tag << " / " << name << '\n';
        if (!std::regex_match(name, safe)) {
            continue;
        }
        try {
            auto exact = cfg;
            auto& source = *exact["source"].as_table();
            source.insert_or_assign("tag", report.tag);
            source.insert_or_assign("asset", name);
            auto assets = latest_assets(exact, read);
            check(assets.size() == 1 && !assets.front().digest.empty(),
                  "Expected one RPM with external SHA-256");
            auto p = package(assets.front(), scratch, Download::headers, true);
            std::cerr << "  " << p->name << "-" << p->version << "-" << p->release << "." << p->arch << '\n';
            if (auto expected = source["package"].value<std::string>(); expected && *expected != p->name) {
                std::cerr << "Expected package " << *expected << ", review the source manually.\n";
                continue;
            }
            if (!previous.empty() && previous != p->name) {
                std::cerr << "Package name changed from " << previous << " to " << p->name
                          << ". DNF may not upgrade the installed package.\n";
            }
            if (proposal.empty() || report.candidates.size() != 1) {
                continue;
            }
            check(vars.basearch == p->arch || std::string_view(p->arch) == "noarch",
                  "Wrong target architecture");
            auto key = report.tag_changed ? "tag" : "asset";
            auto pattern = release_glob(report.tag_changed ? report.tag : name, report.tag_changed);
            check(pattern != "*", "Cannot suggest an unrestricted filter");
            auto raw = toml::parse(text)["source"][key].value_or(std::string{});
            if (raw.contains("${")) {
                auto expanded = cfg["source"][key].value_or(std::string{});
                auto star = raw.rfind('*');
                auto suffix = expanded.substr(expanded.rfind('*') + 1);
                check(star != std::string::npos && !raw.substr(0, star).contains("${") && !suffix.empty() &&
                          pattern.ends_with(suffix),
                      "Cannot preserve template variables, edit manually");
                pattern.replace(pattern.size() - suffix.size(), suffix.size(), raw.substr(star + 1));
            }
            auto updated = replace_filter(text, key, pattern);
            auto candidate = toml::parse(updated);
            expand_variables(candidate, vars);
            validate(candidate);
            auto matches = latest_assets(candidate, read);
            check(matches.size() == 1 && matches.front().url == assets.front().url &&
                      matches.front().tag == report.tag && matches.front().digest == assets.front().digest,
                  "Suggested pattern is ambiguous");
            std::cout << "- " << key << " = " << *toml::parse(text)["source"][key].as_string() << "\n+ "
                      << key << " = '" << pattern << "'\n"
                      << std::flush;
            writefile(proposal.string() + ".tmp", updated);
            std::filesystem::rename(proposal.string() + ".tmp", proposal);
        } catch (const std::exception& e) {
            std::cerr << "Cannot propose this candidate: " << e.what() << '\n';
        }
    }
}

} // namespace rpmbridge::core
