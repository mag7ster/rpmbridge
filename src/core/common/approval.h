#pragma once

#include <filesystem>
#include <regex>
#include <toml++/toml.hpp>

namespace rpmbridge {

// Reserved package IDs keep pending filelists joinable without authorizing a download.
inline constexpr std::string_view pending_prefix = "00000000000000000000000000000000";
inline const std::filesystem::path approvals = "/etc/rpmbridge/approvals.d";
inline const std::filesystem::path approved_cache = "/var/cache/rpmbridge/approved";

inline void validate_approval(const toml::table& record) {
    if (record.size() != 4 || !record["url"].value_or(std::string{}).starts_with("https://") ||
        record["nevra"].value_or(std::string{}).empty()) {
        throw std::runtime_error("Expected approval with url, nevra, header_sha256 and sha256");
    }
    for (auto key : {"header_sha256", "sha256"}) {
        if (!std::regex_match(record[key].value_or(std::string{}), std::regex("[a-f0-9]{64}"))) {
            throw std::runtime_error(std::string("Invalid approval ") + key);
        }
    }
    for (const auto& [key, value] : record) {
        if (std::regex_search(value.as_string()->get(), std::regex("[[:cntrl:]]"))) {
            throw std::runtime_error("Invalid control character in approval");
        }
    }
}

inline toml::table read_approval(const std::filesystem::path& file) {
    auto path = approvals / (file.extension() == ".disabled" ? file.stem() : file.filename());
    if (!std::filesystem::exists(path)) {
        return {};
    }
    if (std::filesystem::file_size(path) > (64ULL << 20)) {
        throw std::runtime_error("Approval file exceeds 64 MiB");
    }
    auto record = toml::parse_file(path.string());
    validate_approval(record);
    return record;
}
} // namespace rpmbridge
