#include "run.h"

#include <array>
#include <format>
#include <glib.h>
#include <libdnf5/conf/vars.hpp>
#include <memory>
#include <stdexcept>
#include <sysexits.h>

namespace worker {
Variables variables(const libdnf5::Vars& vars) {
    auto get = [&](const std::string& name) {
        return vars.contains(name) ? vars.get_value(name) : std::string{};
    };
    return {get("releasever"), get("basearch")};
}

namespace {
constexpr auto executable = "/usr/libexec/rpmbridge/prepare";

// GLib takes a null-terminated array. Keep argument storage alive through the synchronous call.
bool invoke(Variables vars, bool skip_unavailable, auto... args) {
    std::string target{"--target"};
    std::string program{executable};
    std::array<char*, sizeof...(args) + 5> argv{program.data(),         args.data()...,       target.data(),
                                                vars.releasever.data(), vars.basearch.data(), nullptr};
    int status{};
    std::unique_ptr<GError, decltype(&g_error_free)> error{nullptr, g_error_free};
    if (!g_spawn_sync(nullptr, argv.data(), nullptr, G_SPAWN_DEFAULT, nullptr, nullptr, nullptr, nullptr,
                      &status, std::out_ptr(error))) {
        throw std::runtime_error(std::format("Cannot start {}: {}", executable, error->message));
    }
    if (g_spawn_check_wait_status(status, std::out_ptr(error))) {
        return true;
    }
    if (skip_unavailable && g_error_matches(error.get(), G_SPAWN_EXIT_ERROR, EX_UNAVAILABLE)) {
        return false;
    }
    throw std::runtime_error(std::format("{}: {}", executable, error->message));
}
} // namespace

using std::string_literals::operator""s;

void suggest(const Variables& vars, const std::filesystem::path& directory, const Suggestion& options) {
    invoke(vars, false, "--suggest"s, directory.string(), options.url, options.provider, options.asset,
           options.tag, options.checksum_url, options.allow_unsigned ? "--allow-unsigned"s : "--signed"s);
}

void validate(const Variables& vars, const std::filesystem::path& source) {
    invoke(vars, false, "--check"s, source.string());
}

void inspect(const Variables& vars, const std::filesystem::path& source,
             const std::filesystem::path& directory, const std::filesystem::path& proposal) {
    invoke(vars, false, "--inspect"s, source.string(), directory.string(), proposal.string());
}

bool prepare(const Variables& vars, const std::filesystem::path& source, const std::filesystem::path& cache,
             const std::string& mode, const std::string& key, bool skip_unavailable) {
    return invoke(vars, skip_unavailable, source.string(), cache.string(), mode, key);
}
} // namespace worker
