#include "cache/cache.h"
#include "rpm.h"

#include <array>

namespace rpmbridge::core {

namespace fs = std::filesystem;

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
