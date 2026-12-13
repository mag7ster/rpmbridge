#include "cache.h"

#include <algorithm>
#include <chrono>
#include <fstream>
#include <iostream>
#include <set>
#include <sys/stat.h>
#include <tuple>
#include <vector>

namespace rpmbridge::core {
namespace fs = std::filesystem;

namespace {
using namespace std::chrono_literals;
using Clock = fs::file_time_type::clock;

enum class Kind { generation, http, header, active_header };

struct Item {
    fs::path path;
    Kind kind;
    fs::file_time_type used;
    uintmax_t bytes;
};

struct Inventory {
    std::vector<Item> items;
    uintmax_t bytes = 0;

    void trim(uintmax_t limit) {
        if (bytes <= limit) {
            return;
        }
        std::ranges::sort(items, [](const Item& a, const Item& b) {
            return std::tie(a.kind, a.used) < std::tie(b.kind, b.used);
        });
        for (auto& item : items) {
            if (bytes <= limit) {
                break;
            }
            std::error_code ec;
            fs::remove_all(item.path, ec);
            if (!ec) {
                bytes -= item.bytes;
                item.bytes = 0;
            }
        }
        if (bytes > limit) {
            std::cerr << "rpmbridge: cache exceeds soft limit; keeping current repository metadata.\n";
        }
    }
};

uintmax_t size_of(const fs::path& path) {
    if (!fs::is_directory(path)) {
        return fs::file_size(path);
    }
    uintmax_t bytes = 0;
    for (const auto& file : fs::recursive_directory_iterator(path)) {
        if (fs::is_regular_file(file.symlink_status())) {
            bytes += file.file_size();
        }
    }
    return bytes;
}

// Both the source writer and the exclusive directory lock must be held.
Inventory scan(const fs::path& root, const fs::path& current) {
    Inventory result;
    std::set<fs::path> keep;
    std::set<std::string> headers;
    const auto now = Clock::now();
    for (const auto& file : fs::directory_iterator(root)) {
        const auto& path = file.path();
        if (path.extension() != ".current" || !file.is_symlink()) {
            continue;
        }
        auto target = fs::read_symlink(path);
        if (target.parent_path() != root || !target.filename().string().starts_with("repo-") ||
            fs::is_symlink(target)) {
            continue;
        }
        if (!current.empty() && path != current) {
            struct stat st{};
            if (::lstat(path.c_str(), &st) == 0 &&
                std::chrono::system_clock::now() - std::chrono::system_clock::from_time_t(st.st_mtime) >
                    7 * 24h) {
                fs::remove(path);
                continue;
            }
        }
        keep.insert(target);
        auto manifest = target / "headers";
        if (fs::is_regular_file(fs::symlink_status(manifest)) && fs::file_size(manifest) <= 6500) {
            std::ifstream input(manifest);
            for (std::string line; std::getline(input, line);) {
                headers.insert(line);
            }
        }
    }
    for (const auto& file : fs::directory_iterator(root)) {
        const auto& path = file.path();
        if (file.is_symlink() || (!file.is_regular_file() && !file.is_directory())) {
            continue;
        }
        auto name = path.filename().string();
        if (name.starts_with("tmp-")) {
            if (current.empty()) {
                fs::remove_all(path);
            }
            continue;
        }
        auto used = file.last_write_time();
        auto age = now - used;
        if ((path.extension() == ".retry" && age > 0s) ||
            (path.extension() == ".status" && age > 7 * 24h &&
             !fs::exists(root / (path.stem().string() + ".current")))) {
            fs::remove(path);
            continue;
        }
        Kind kind;
        if (file.is_directory() && name.starts_with("repo-") && !keep.contains(path)) {
            kind = Kind::generation;
        } else if (file.is_regular_file() && path.extension() == ".http") {
            kind = Kind::http;
        } else if (file.is_regular_file() && path.extension() == ".header") {
            kind = headers.contains(path.stem().string()) ? Kind::active_header : Kind::header;
        } else {
            result.bytes += size_of(path);
            continue;
        }
        if (kind != Kind::active_header && age > (kind == Kind::generation ? 24h : 7 * 24h)) {
            fs::remove_all(path);
            continue;
        }
        auto bytes = size_of(path);
        result.bytes += bytes;
        result.items.push_back({path, kind, used, bytes});
    }
    return result;
}
} // namespace

void trim_source(const fs::path& root, const fs::path& current) {
    try {
        if (FileLock reader{root, FileLock::Mode::try_exclusive}) {
            scan(root, current).trim(source_budget);
        }
    } catch (const fs::filesystem_error& e) {
        std::cerr << "rpmbridge: cache cleanup skipped: " << e.what() << '\n';
    }
}

void maintain(const fs::path& parent, uintmax_t budget, const fs::path& sources) {
    FileLock maintenance(parent, FileLock::Mode::try_exclusive);
    if (!maintenance) {
        return;
    }
    Inventory all;
    std::vector<FileLock> locks;
    const bool check_orphans = !sources.empty() && fs::is_directory(sources);
    for (const auto& dir : fs::directory_iterator(parent)) {
        const auto& root = dir.path();
        if (!root.filename().string().starts_with("rpmbridge-") || !fs::is_directory(dir.symlink_status())) {
            continue;
        }
        FileLock writer(root / "lock", FileLock::Mode::try_writer);
        if (!writer) {
            continue;
        }
        FileLock reader(root, FileLock::Mode::try_exclusive);
        if (!reader) {
            continue;
        }
        try {
            auto id = root.filename().string().substr(std::string_view("rpmbridge-").size());
            if (check_orphans && !fs::exists(fs::symlink_status(sources / (id + ".toml"))) &&
                !fs::exists(fs::symlink_status(sources / (id + ".toml.disabled")))) {
                for (const auto& item : fs::directory_iterator(root)) {
                    auto name = item.path().filename().string();
                    if (name.starts_with("repo-") || name.starts_with("tmp-") || name.ends_with(".header") ||
                        name.ends_with(".retry") || name.ends_with(".http") || name.ends_with(".current") ||
                        name.ends_with(".status")) {
                        fs::remove_all(item.path());
                    }
                }
                fs::remove(root / "lock");
                // System cache directories belong to a root-owned parent.
                std::error_code ignored;
                fs::remove(root, ignored);
                continue;
            }
            auto source = scan(root, {});
            source.trim(source_budget);
            all.bytes += source.bytes;
            for (auto& item : source.items) {
                if (item.bytes) {
                    all.items.push_back(std::move(item));
                }
            }
            locks.push_back(std::move(writer));
            locks.push_back(std::move(reader));
        } catch (const fs::filesystem_error& e) {
            std::cerr << "rpmbridge: cache cleanup skipped: " << e.what() << '\n';
        }
    }
    all.trim(budget);
}
} // namespace rpmbridge::core
