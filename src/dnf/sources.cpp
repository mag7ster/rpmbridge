#include "generation.h"
#include "lock.h"
#include "run.h"

#include <algorithm>
#include <atomic>
#include <future>
#include <iostream>
#include <sys/stat.h>
#include <vector>

namespace rpmbridge::dnf::worker {
namespace fs = std::filesystem;

namespace {
struct Source {
    fs::path file, root;
    std::string key, prefix, index;
    bool changed = false;

    std::string collect(const fs::path& dest, bool fresh) const {
        FileLock reader(root, FileLock::Mode::shared);
        auto pointer = root / (key + ".current");
        if (fresh) {
            struct stat st{};
            if (lstat(pointer.c_str(), &st) ||
                std::chrono::system_clock::now() - std::chrono::system_clock::from_time_t(st.st_mtime) >=
                    generation_lifetime) {
                return {};
            }
        }
        auto generation = fs::read_symlink(pointer);
        if (generation.parent_path() != root || !generation.filename().string().starts_with(prefix)) {
            throw std::runtime_error("Invalid or outdated source generation");
        }
        return worker::snapshot(generation, dest);
    }

    void prepare(const Variables& vars, const fs::path& inputs, const std::string& mode, bool skip) {
        auto dest = inputs / file.stem();
        if (mode != "refresh") {
            try {
                index = collect(dest, mode == "normal");
                if (!index.empty()) {
                    return;
                }
            } catch (const std::runtime_error&) {
                // Let the worker repair damage or report an offline cache miss.
                fs::remove_all(dest);
            }
        }
        changed = mode != "offline";
        if (worker::prepare(vars, file, root, mode, key, skip)) {
            index = collect(dest, false);
        }
    }
};

std::string prefix_for(const toml::table& cfg, const fs::path& file) {
    auto provider = cfg["source"]["provider"].value_or(std::string{});
    toml::table profile, approval;
    if (provider != "direct" && provider != "json" && provider != "html" && provider != "regex") {
        if (provider.empty() ||
            provider.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789_-") != std::string::npos) {
            throw std::runtime_error("Invalid provider");
        }
        profile = toml::parse_file(profile_path(provider).string());
    }
    bool manual = cfg["trust"]["missing_checksum"].is_string();
    if (manual) {
        approval = read_approval(file);
    }
    return generation_prefix(generation_mapping(profile, manual, approval));
}

} // namespace

Collection collect(std::vector<fs::path>& files, const fs::path& parent, const fs::path& inputs,
                   const Variables& vars, const std::string& mode, bool allow_unsigned, bool skip) {
    std::vector<Source> jobs;
    std::ranges::sort(files);
    for (const auto& file : files) {
        auto text = worker::output(file);
        auto config = toml::parse(text);
        if (config["trust"]["allow_unsigned"].value_or(false) != allow_unsigned) {
            throw std::runtime_error("Source trust changed, retry");
        }
        auto root = parent / ("rpmbridge-" + file.stem().string());
        jobs.push_back({file, root, source_key(text, vars), prefix_for(config, file), {}});
    }
    std::atomic_size_t next{};
    std::vector<std::future<void>> workers;
    for (size_t i = 0; i < jobs.size() && i < 4; ++i) {
        workers.push_back(std::async(std::launch::async, [&] {
            for (auto index = next++; index < jobs.size(); index = next++) {
                auto& job = jobs[index];
                try {
                    job.prepare(vars, inputs, mode, skip);
                } catch (const std::exception& e) {
                    throw std::runtime_error(job.file.string() + ": " + e.what());
                }
            }
        }));
    }
    for (auto& task : workers) {
        task.get();
    }
    Collection result;
    for (auto& job : jobs) {
        result.changed |= job.changed;
        auto id = job.file.stem().string();
        if (job.index.empty()) {
            std::cerr << "Skipping unavailable source " << id << " for this operation.\n";
            continue;
        }
        result.available.insert(id);
        result.identity += id + " " + job.index + "\n";
    }
    return result;
}
} // namespace rpmbridge::dnf::worker
