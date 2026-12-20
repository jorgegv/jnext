// A new empty SD card image (GH #640): the rows that need POSIX facilities. They measure disk
// ALLOCATION (st_blocks, which wine cannot answer), plant symlinks, lower RLIMIT_FSIZE, and use a
// UTF-8 file name through the narrow API (the Windows executable gets that from its manifest, a
// test exe under wine does not).
//
// Oracles: POSIX stat(2) st_blocks for what the host really allocated; the plan's bounds (the FAT
// copies, the first 64 sectors, one cluster and 1 MiB of slack, plus the data the test added); the
// exclusive-create contract of src/core/sdcard_create.h.
//
//   Total: %4d  Passed: %4d  Failed: %4d  Skipped: %4d
#include "sdcard_create_helpers.h"

#include "core/sparse_file.h"
#include "core/sdcard_card_ops.h"
#include "core/sdcard_file_add.h"
#include "core/sdcard_provisioner.h"
#include "../scratch_dir.h"

#include <csignal>
#include <filesystem>
#include <sys/resource.h>
#include <sys/stat.h>
#include <unistd.h>

namespace fs = std::filesystem;
using namespace sdcrt;
using sdcard::FileAddStatus;

namespace {

uint64_t allocated(const std::string& p) {
    struct stat st {};
    return ::stat(p.c_str(), &st) == 0 ? static_cast<uint64_t>(st.st_blocks) * 512 : ~0ull;
}

void put(const std::string& p, const std::vector<uint8_t>& d) {
    std::ofstream o(p, std::ios::binary | std::ios::trunc);
    o.write(reinterpret_cast<const char*>(d.data()), static_cast<std::streamsize>(d.size()));
}

}  // namespace

int main() {
    const fs::path dir = make_scratch_dir("sdcrtp");
    const std::string D = dir.string();
    constexpr uint64_t MiB = 1ull << 20, GiB = 1ull << 30;

    // P01: the control: this directory's filesystem keeps holes, or the rows below prove nothing.
    {
        const std::string p = D + "/hole.bin";
        { std::ofstream o(p, std::ios::binary); }
        std::string err;
        const bool ok = set_sparse_length(p, 64 * MiB, err);
        const uint64_t a = allocated(p);
        check("SDCRT-P01", "control: a 64 MiB file given its length without writing allocates at most 64 KiB (the test directory supports holes)",
              ok && a <= 64 * 1024, err + " allocated=" + std::to_string(a) + " in " + D);
    }

    // P02/P03: a 2 GiB card allocates about its metadata; with data added, about the data plus that.
    uint64_t bound_meta = 0;
    {
        const std::string p = D + "/c2g.img";
        std::string err;
        const FileAddStatus st = sdcard::create_card(p, 2 * GiB, err);
        const Vol v = mount_info(p, 2 * GiB);
        bound_meta = 2ull * v.fsize * 512 + 64 * 512 + static_cast<uint64_t>(v.csize) * 512 + MiB;
        const uint64_t a = allocated(p);
        check("SDCRT-P02", "a new 2 GiB card allocates at most both FATs + 64 sectors + one cluster + 1 MiB (about 2 MiB), not 2 GiB",
              st == FileAddStatus::Ok && v.ok && a <= bound_meta, err + " allocated=" + std::to_string(a) +
              " bound=" + std::to_string(bound_meta));

        constexpr uint64_t kAdd = 64 * MiB;
        std::vector<uint8_t> blob(kAdd);
        for (size_t i = 0; i < blob.size(); ++i) blob[i] = static_cast<uint8_t>(1 + (i * 13) % 250);
        const std::string host = D + "/payload.bin";
        put(host, blob);
        std::string e2;
        const FileAddStatus as = sdcard::add_to_image(p, host, "/PAYLOAD.BIN", false, e2);
        const uint64_t a2 = allocated(p);
        // The data really is on the card: listed with its size (a lower bound on st_blocks would depend on
        // the host filesystem's accounting: ZFS reports dirty blocks late).
        std::vector<sdcard::cardops::CardEntry> ents;
        std::string e3;
        const FileAddStatus ls = sdcard::cardops::list_dir(p, "/", ents, e3);
        const bool listed = ls == FileAddStatus::Ok && ents.size() == 1 && ents[0].size == kAdd;
        check("SDCRT-P03", "a 2 GiB card with 64 MiB of files added holds the file and allocates at most the data + the empty card's bound + 2 MiB, not 2 GiB",
              as == FileAddStatus::Ok && listed && a2 <= kAdd + bound_meta + 2 * MiB,
              e2 + " " + e3 + " allocated=" + std::to_string(a2));
        std::error_code ec;
        fs::remove(p, ec);
        fs::remove(host, ec);
    }

    // P04: the sparse copy allocates only its non-zero blocks.
    {
        const std::string s = D + "/src64.img", d = D + "/dst64.img";
        { std::ofstream o(s, std::ios::binary); }
        std::string err;
        set_sparse_length(s, 64 * MiB, err);
        {
            std::fstream f(s, std::ios::binary | std::ios::in | std::ios::out);
            std::vector<char> blk(4096, 0x55);
            for (uint64_t off : {uint64_t{0}, 32 * MiB, 64 * MiB - 4096}) {
                f.seekp(static_cast<std::streamoff>(off));
                f.write(blk.data(), 4096);
            }
        }
        std::string e2;
        const bool ok = sdcard::default_copy_file(s, d, e2);
        const uint64_t a = allocated(d);
        check("SDCRT-P04", "default_copy_file of a 64 MiB source with 3 non-zero 4 KiB blocks and holes between: byte-identical, allocates at most 3 blocks + 1 MiB",
              ok && read_all(d) == read_all(s) && a <= 3 * 4096 + MiB, e2 + " allocated=" + std::to_string(a));
    }

    // P05: symlinks at FILE are an existing entry; a host that refuses the length leaves nothing behind.
    {
        const std::string target = D + "/target.bin";
        const std::vector<uint8_t> known(777, 0x42);
        put(target, known);
        const std::string l1 = D + "/dangling.img", l2 = D + "/tolink.img";
        std::error_code ec;
        fs::create_symlink(D + "/does-not-exist", l1, ec);
        fs::create_symlink(target, l2, ec);
        std::string e1, e2;
        const FileAddStatus s1 = sdcard::create_card(l1, 64 * MiB, e1);
        const FileAddStatus s2 = sdcard::create_card(l2, 64 * MiB, e2);
        const bool links_ok = fs::is_symlink(l1) && !fs::exists(D + "/does-not-exist") && fs::is_symlink(l2) &&
                              read_all(target) == known;

        struct rlimit old {};
        getrlimit(RLIMIT_FSIZE, &old);
        void (*oldsig)(int) = std::signal(SIGXFSZ, SIG_IGN);
        struct rlimit lim = old;
        lim.rlim_cur = 1 * GiB;
        setrlimit(RLIMIT_FSIZE, &lim);
        const std::string big = D + "/big.img";
        std::string e3;
        const FileAddStatus s3 = sdcard::create_card(big, 2 * GiB, e3);
        setrlimit(RLIMIT_FSIZE, &old);
        std::signal(SIGXFSZ, oldsig);
        check("SDCRT-P05", "a dangling symlink and a symlink to a file at FILE: DestExists, link and target untouched; with RLIMIT_FSIZE at 1 GiB a 2 GiB create fails DestInvalid and leaves no file",
              s1 == FileAddStatus::DestExists && s2 == FileAddStatus::DestExists && links_ok &&
              s3 == FileAddStatus::DestInvalid && !fs::exists(big), e1 + " | " + e2 + " | " + e3);
    }

    // SDCRT-22: a UTF-8 name is created under exactly that name.
    {
        const std::string name = "tarjeta-\xc3\xb1-\xc3\xbc.img";
        const std::string p = D + "/" + name;
        std::string err;
        const FileAddStatus st = sdcard::create_card(p, 64 * MiB, err);
        bool listed = false;
        for (const auto& e : fs::directory_iterator(dir)) {
            if (e.path().filename().u8string() == name) listed = true;   // C++17: u8string() is a std::string
        }
        const Vol v = mount_info(p, 64 * MiB);
        check("SDCRT-22", "a UTF-8 file name (n-tilde, u-diaeresis) is created under exactly that name and the card mounts as FAT32",
              st == FileAddStatus::Ok && listed && v.ok && v.fs_type == FS_FAT32, err);
    }

    std::error_code ec;
    fs::remove_all(dir, ec);
    std::printf("Total: %4d  Passed: %4d  Failed: %4d  Skipped: %4d\n", g_total, g_pass, g_fail, 0);
    return g_fail == 0 ? 0 : 1;
}
