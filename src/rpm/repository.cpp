#include "rpm.hpp"
#include "cache/cache.hpp"
namespace fs = std::filesystem;
using namespace std;
void repository(const fs::path &dir, const vector<Package> &packages) {
    fs::create_directories(dir);
    auto md = cr_repomd_new();
    GError *err = nullptr;
    auto ensure = [&](bool ok) {
        if (!ok || err)
            throw runtime_error(err ? err->message : "Failed to generate repodata");
    };
    for (auto [name, type] : {pair{"primary", CR_XMLFILE_PRIMARY}, pair{"filelists", CR_XMLFILE_FILELISTS},
                              pair{"other", CR_XMLFILE_OTHER}}) {
        auto path = dir / (string(name) + ".xml.gz");
        auto file = cr_xmlfile_open(path.c_str(), type, CR_CW_GZ_COMPRESSION, &err);
        ensure(file);
        ensure(!cr_xmlfile_set_num_of_pkgs(file, packages.size(), &err));
        for (auto &pkg : packages)
            ensure(!cr_xmlfile_add_pkg(file, pkg.get(), &err));
        ensure(!cr_xmlfile_close(file, &err));
        auto rec = cr_repomd_record_new(name, path.c_str());
        ensure(!cr_repomd_record_fill(rec, CR_CHECKSUM_SHA256, &err));
        ensure(!cr_repomd_record_rename_file(rec, &err));
        cr_repomd_set_record(md, rec);
    }
    auto xml = cr_xml_dump_repomd(md, &err);
    ensure(xml);
    writefile(dir / "repomd.xml", xml);
    g_free(xml);
    cr_repomd_free(md);
}
