#include "cache/cache.h"
#include "hash.h"
#include "rpm.h"

#include <algorithm>
#include <array>
#include <map>

namespace rpmbridge::core {

namespace fs = std::filesystem;

void merge(const fs::path& inputs, const fs::path& root, const std::string& identity) {
    Cache cache(root, "group");
    cache.begin(PrepareMode::refresh, identity);
    cr_xml_dump_init();
    std::vector<fs::path> sources;
    for (const auto& entry : fs::directory_iterator(inputs)) {
        sources.push_back(entry.path());
    }
    std::ranges::sort(sources);
    std::vector<Package> packages;
    std::map<std::string, std::pair<std::string, std::string>> seen;
    std::string owners;
    for (const auto& path : sources) {
        auto id = path.filename().string();
        std::unique_ptr<cr_Metadata, decltype(&cr_metadata_free)> data(
            cr_metadata_new(CR_HT_KEY_HASH, 0, nullptr), cr_metadata_free);
        std::unique_ptr<GError, decltype(&g_error_free)> error(nullptr, g_error_free);
        check(data != nullptr, "Cannot allocate RPM metadata");
        if (cr_metadata_locate_and_load_xml(data.get(), path.c_str(), std::out_ptr(error)) != 0) {
            throw std::runtime_error(id + ": " + (error ? error->message : "invalid source metadata"));
        }
        GHashTableIter iter;
        g_hash_table_iter_init(&iter, cr_metadata_hashtable(data.get()));
        gpointer value;
        while (g_hash_table_iter_next(&iter, nullptr, &value)) {
            auto* p = static_cast<cr_Package*>(value);
            std::unique_ptr<char, decltype(&g_free)> name(cr_package_nevra(p), g_free);
            check(name && p->pkgId && p->location_href &&
                      std::string_view(p->location_href).starts_with("https://"),
                  "Invalid RPM identity in " + id);
            auto [it, added] = seen.try_emplace(name.get(), p->pkgId, id);
            check(added || it->second.first == p->pkgId,
                  "Conflicting checksums for " + it->first + " in " + it->second.second + " and " + id);
            if (!added) {
                continue;
            }
            owners += std::string(p->pkgId) + " " + id + " " + it->first + "\n";
            packages.emplace_back(cr_package_copy(p), cr_package_free);
            check(packages.back() != nullptr, "Cannot copy package metadata");
        }
    }
    check(!packages.empty(), "Empty merged repository");
    auto staging = cache.workdir() / "repo";
    repository(staging / "repodata", packages);
    writefile(staging / "repomd.sha256", sha(readfile(staging / "repodata/repomd.xml")));
    writefile(staging / "owners", owners);
    auto dest = cache.generation(owners);
    if (fs::exists(dest)) {
        dest += "-" + cache.workdir().filename().string();
    }
    fs::rename(staging, dest);
    cache.publish(dest);
    for (const auto& entry : fs::directory_iterator(root)) {
        if (entry.path() != dest && entry.path().filename().string().starts_with("repo-")) {
            fs::remove_all(entry.path());
        }
    }
}

void repository(const fs::path& dir, const std::vector<Package>& packages) {
    fs::create_directories(dir);
    std::unique_ptr<cr_Repomd, decltype(&cr_repomd_free)> metadata{cr_repomd_new(), cr_repomd_free};
    std::unique_ptr<GError, decltype(&g_error_free)> error{nullptr, g_error_free};
    auto ensure = [&](bool ok) {
        if (!ok || error) {
            throw std::runtime_error(error ? error->message : "Failed to generate repodata");
        }
    };
    auto call = [&](auto function, auto... args) {
        const auto result = function(args..., std::out_ptr(error));
        ensure(result == 0);
    };
    ensure(metadata != nullptr);
    constexpr std::array sections{std::pair{"primary", CR_XMLFILE_PRIMARY},
                                  std::pair{"filelists", CR_XMLFILE_FILELISTS},
                                  std::pair{"other", CR_XMLFILE_OTHER}};
    for (auto [name, type] : sections) {
        auto path = dir / (std::string(name) + ".xml.gz");
        auto close = [](cr_XmlFile* file) { cr_xmlfile_close(file, nullptr); };
        std::unique_ptr<cr_XmlFile, decltype(close)> file{
            cr_xmlfile_open(path.c_str(), type, CR_CW_GZ_COMPRESSION, std::out_ptr(error))};
        ensure(file != nullptr);
        call(cr_xmlfile_set_num_of_pkgs, file.get(), packages.size());
        for (const auto& pkg : packages) {
            call(cr_xmlfile_add_pkg, file.get(), pkg.get());
        }
        call(cr_xmlfile_close, file.release());
        std::unique_ptr<cr_RepomdRecord, decltype(&cr_repomd_record_free)> record{
            cr_repomd_record_new(name, path.c_str()), cr_repomd_record_free};
        ensure(record != nullptr);
        call(cr_repomd_record_fill, record.get(), CR_CHECKSUM_SHA256);
        call(cr_repomd_record_rename_file, record.get());
        cr_repomd_set_record(metadata.get(), record.release());
    }
    std::unique_ptr<char, decltype(&g_free)> xml{cr_xml_dump_repomd(metadata.get(), std::out_ptr(error)),
                                                 g_free};
    ensure(xml != nullptr);
    writefile(dir / "repomd.xml", xml.get());
}

} // namespace rpmbridge::core
