// A new empty SD card image (GH #640): src/core/sdcard_create, src/core/sparse_file and the sparse
// default_copy_file of src/core/sdcard_provisioner.
//
// Oracles:
//   - The issue and its plan: a size grammar of whole MiB/GiB between 64 MiB and 32 GiB, an exclusive
//     create that never touches what is there, an empty FAT32 volume, a sparse copy with the bytes of
//     a full one.
//   - FatFs R0.15b (third_party/fatfs/ff.c f_mkfs, the library family the firmware runs): its
//     automatic cluster size for FAT32 (the cst32 table, in 64 MiB steps of the volume size:
//     64 MiB -> 512 B, 1 GiB -> 8 KiB, 2 GiB -> 16 KiB, 4 GiB and up -> 32 KiB) and the rule that
//     FAT32 needs more than 65 525 clusters.
//   - The distribution's own MBR (read from its image: one entry 80 01 01 00 0C FE 3F 82, LBA 63).
//   - The FAT specification for the boot-sector fields.
// Built at run time; never a NextZXOS image, in any form.
//
//   Total: %4d  Passed: %4d  Failed: %4d  Skipped: %4d
#include "sdcard_create_helpers.h"

#include "core/fat32_image.h"
#include "core/sdcard_card_ops.h"
#include "core/sdcard_provisioner.h"
#include "../scratch_dir.h"

#include <cstring>
#include <filesystem>

namespace fs = std::filesystem;
using namespace sdcrt;
using sdcard::FileAddStatus;

namespace {

bool parses(const char* text, uint64_t want) {
    uint64_t b = 0;
    std::string e;
    return sdcard::parse_card_size(text, b, e) && b == want;
}
bool refused(const char* text, std::string& why) {
    uint64_t b = 0;
    return !sdcard::parse_card_size(text, b, why) && !why.empty();
}

std::vector<uint8_t> pattern(size_t n, uint8_t seed) {
    std::vector<uint8_t> v(n);
    for (size_t i = 0; i < n; ++i) v[i] = static_cast<uint8_t>(1 + (i * 7 + seed) % 250);   // never 0
    return v;
}
void put(const std::string& p, const std::vector<uint8_t>& d) {
    std::ofstream o(p, std::ios::binary | std::ios::trunc);
    o.write(reinterpret_cast<const char*>(d.data()), static_cast<std::streamsize>(d.size()));
}

}  // namespace

int main() {
    const fs::path dir = make_scratch_dir("sdcrt");
    const std::string D = dir.string();
    constexpr uint64_t MiB = 1ull << 20, GiB = 1ull << 30;

    check("SDCRT-01", "parse '64M' is exactly 64 MiB (the lower bound is accepted)", parses("64M", 64 * MiB));
    check("SDCRT-02", "parse '64MB' is 64 MiB (MB is binary)", parses("64MB", 64 * MiB));
    check("SDCRT-03", "parse '64 MiB' is 64 MiB (spaces before the unit)", parses("64 MiB", 64 * MiB));
    check("SDCRT-04", "parse '1G' is 1 GiB, not 1 MiB", parses("1G", GiB));
    check("SDCRT-05", "parse '1 gb' is 1 GiB (any case)", parses("1 gb", GiB));
    check("SDCRT-06", "parse '32GiB' is exactly 32 GiB (the upper bound is accepted)", parses("32GiB", 32 * GiB));

    std::string why;
    check("SDCRT-07", "parse '' is refused with a reason", refused("", why));
    check("SDCRT-08", "parse '64' (no unit) is refused: a bare number is never read as MiB", refused("64", why));
    check("SDCRT-09", "parse '1T' is refused (another unit)", refused("1T", why));
    check("SDCRT-10", "parse '512K' is refused (another unit)", refused("512K", why));
    check("SDCRT-11", "parse '1.5G' is refused (a fraction)", refused("1.5G", why));
    check("SDCRT-12", "parse '-1G' is refused (a sign)", refused("-1G", why));
    check("SDCRT-13", "parse '63M' is refused (below 64 MiB)", refused("63M", why));
    check("SDCRT-14", "parse '33G' is refused (above 32 GiB)", refused("33G", why));
    check("SDCRT-14b", "parse '99999999999999999999G' and '18446744073709552640M' (2^64 + 1024, which wraps to an in-range 1024 if the digits are not checked) are refused (overflow)",
          refused("99999999999999999999G", why) && refused("18446744073709552640M", why));
    check("SDCRT-14c", "parse '64M x', '1 G B' and '2G 512M' are refused: nothing may follow the unit",
          refused("64M x", why) && refused("1 G B", why) && refused("2G 512M", why));

    // ---- the card itself
    {
        const std::string p = D + "/c64.img";
        std::string err;
        sdcard::CreatedCard cc;
        const FileAddStatus st = sdcard::create_card(p, 64 * MiB, err, &cc);
        std::error_code ec;
        const bool len = fs::file_size(p, ec) == 64 * MiB;
        const auto b = read_all(p);
        bool mbr = b.size() >= 512 && b[0x1BE] == 0x80 && b[0x1BF] == 0x01 && b[0x1C0] == 0x01 && b[0x1C1] == 0x00 &&
                   b[0x1C2] == 0x0C &&
                   // end CHS of LBA 131071 at 255 heads x 63 sectors: cylinder 8, head 40, sector 32
                   b[0x1C3] == 40 && b[0x1C4] == 32 && b[0x1C5] == 8 &&
                   b[0x1C6] == 63 && b[0x1C7] == 0 && b[0x1C8] == 0 && b[0x1C9] == 0 &&
                   // 131072 - 63 = 131009 = 0x0001FFC1
                   b[0x1CA] == 0xC1 && b[0x1CB] == 0xFF && b[0x1CC] == 0x01 && b[0x1CD] == 0x00 &&
                   b[510] == 0x55 && b[511] == 0xAA;
        for (size_t i = 0; mbr && i < 0x1BE; ++i) mbr = b[i] == 0;
        for (size_t i = 0x1CE; mbr && i < 510; ++i) mbr = b[i] == 0;
        const Vol v = mount_info(p, 64 * MiB);
        check("SDCRT-15", "create 64M: Ok, length 67108864, the distribution's MBR (active, 0C, LBA 63, 131009 sectors, 55AA, nothing else), FatFs mounts FAT32 with 512 B clusters and >= 65525 clusters",
              st == FileAddStatus::Ok && len && mbr && v.ok && v.fs_type == FS_FAT32 && v.csize == 1 &&
              v.n_fatent - 2 >= 65525 && cc.cluster_bytes == 512 && cc.clusters == v.n_fatent - 2,
              err + " " + v.err + " csize=" + std::to_string(v.csize));
    }
    {
        const std::string p = D + "/c1g.img";
        std::string err;
        const FileAddStatus st = sdcard::create_card(p, 1 * GiB, err);
        const Vol v = mount_info(p, 1 * GiB);
        check("SDCRT-16", "create 1G: FatFs's table gives 8 KiB clusters (16 sectors); free clusters = all but the root's one",
              st == FileAddStatus::Ok && v.ok && v.fs_type == FS_FAT32 && v.csize == 16 && v.n_fatent - 2 >= 65525 &&
              v.free_clst == v.n_fatent - 2 - 1, err + " csize=" + std::to_string(v.csize));
        std::error_code ec;
        fs::remove(p, ec);
    }
    {
        const std::string p = D + "/c2g.img";
        std::string err;
        const FileAddStatus st = sdcard::create_card(p, 2 * GiB, err);
        const Vol v = mount_info(p, 2 * GiB);
        check("SDCRT-17", "create 2G: 16 KiB clusters (32 sectors) and more than 65525 clusters",
              st == FileAddStatus::Ok && v.ok && v.fs_type == FS_FAT32 && v.csize == 32 && v.n_fatent - 2 >= 65525,
              err + " csize=" + std::to_string(v.csize));
        std::error_code ec;
        fs::remove(p, ec);
    }
    {
        const std::string p = D + "/c32g.img";
        std::string err;
        const FileAddStatus st = sdcard::create_card(p, 32 * GiB, err);
        std::error_code ec;
        const bool len = fs::file_size(p, ec) == 32 * GiB;
        const Vol v = mount_info(p, 32 * GiB);
        sdcard::cardops::CardInfo ci;
        std::string e2;
        const FileAddStatus ps = sdcard::cardops::probe(p, ci, e2);
        std::vector<sdcard::cardops::CardEntry> ents;
        const FileAddStatus ls = sdcard::cardops::list_dir(p, "/", ents, e2);
        uint32_t lba = 0;
        const bool found = fat32_find_partition(p, lba);
        check("SDCRT-18", "create 32G: exact length, 32 KiB clusters, probe says writable, the root lists empty, the partition is found at LBA 63",
              st == FileAddStatus::Ok && len && v.ok && v.csize == 64 && ps == FileAddStatus::Ok && ci.writable &&
              ls == FileAddStatus::Ok && ents.empty() && found && lba == 63, err + " " + e2);
        fs::remove(p, ec);
    }
    {
        // an existing regular file, a directory: left untouched, nothing else created
        const std::string pf = D + "/exists.img";
        const auto known = pattern(5000, 3);
        put(pf, known);
        const std::string pd = D + "/existsdir";
        fs::create_directory(pd);
        std::string e1, e2;
        const FileAddStatus s1 = sdcard::create_card(pf, 64 * MiB, e1);
        const FileAddStatus s2 = sdcard::create_card(pd, 64 * MiB, e2);
        size_t entries = 0;
        for (const auto& e : fs::directory_iterator(pd)) { (void)e; ++entries; }
        check("SDCRT-19", "a path that exists (a file with known bytes; a directory): DestExists, the file's bytes and the directory unchanged",
              s1 == FileAddStatus::DestExists && s2 == FileAddStatus::DestExists && read_all(pf) == known &&
              fs::is_directory(pd) && entries == 0, e1 + " | " + e2);
    }
    {
        const std::string pm = D + "/nodir/c.img";
        const std::string ps = D + "/small.img";
        const std::string pb = D + "/big.img";
        std::string e1, e2, e3;
        const FileAddStatus s1 = sdcard::create_card(pm, 64 * MiB, e1);
        const FileAddStatus s2 = sdcard::create_card(ps, 63 * MiB, e2);
        const FileAddStatus s3 = sdcard::create_card(pb, 33 * GiB, e3);
        check("SDCRT-20", "a path in a missing directory, and a size out of range (both ends): DestInvalid and no file exists afterwards",
              s1 == FileAddStatus::DestInvalid && s2 == FileAddStatus::DestInvalid && s3 == FileAddStatus::DestInvalid &&
              !fs::exists(pm) && !fs::exists(ps) && !fs::exists(pb), e1 + " | " + e2 + " | " + e3);
    }
    {
        // default_copy_file: byte-identical to the source, whatever its zeros and tail
        std::vector<std::pair<std::string, std::vector<uint8_t>>> cases;
        cases.push_back({"len0", {}});
        for (size_t n : {size_t{1}, size_t{4095}, size_t{4096}, size_t{4097}})
            cases.push_back({"len" + std::to_string(n), pattern(n, static_cast<uint8_t>(n))});
        cases.push_back({"zero3m", std::vector<uint8_t>(3 * MiB, 0)});
        {
            std::vector<uint8_t> v(3 * MiB, 0);
            const auto p = pattern(100, 5);
            std::copy(p.begin(), p.end(), v.begin());
            cases.push_back({"start", v});
        }
        {
            std::vector<uint8_t> v(3 * MiB, 0);
            const auto p = pattern(100, 6);
            std::copy(p.begin(), p.end(), v.end() - 100);
            cases.push_back({"end", v});
        }
        {
            std::vector<uint8_t> v(3 * MiB, 0);
            v[MiB + MiB / 2 + 17] = 0x5A;
            cases.push_back({"mid", v});
        }
        bool all = true;
        std::string detail;
        for (const auto& c : cases) {
            const std::string s = D + "/cp-" + c.first + ".src", d = D + "/cp-" + c.first + ".dst";
            put(s, c.second);
            std::string err;
            const bool ok = sdcard::default_copy_file(s, d, err);
            std::error_code ec;
            const bool same = ok && fs::file_size(d, ec) == c.second.size() && read_all(d) == c.second;
            if (!same) { all = false; detail += c.first + " "; }
        }
        check("SDCRT-21", "default_copy_file of 0, 1, 4095, 4096, 4097 bytes, an all-zero 3 MiB, data only at the start, only at the end, one byte mid-way: each copy is byte-identical and of the source's length",
              all, detail);
    }

    std::error_code ec;
    fs::remove_all(dir, ec);
    std::printf("Total: %4d  Passed: %4d  Failed: %4d  Skipped: %4d\n", g_total, g_pass, g_fail, 0);
    return g_fail == 0 ? 0 : 1;
}
