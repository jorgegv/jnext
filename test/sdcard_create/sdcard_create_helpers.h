// Shared by sdcard_create_test and sdcard_create_posix_test (GH #640).
#pragma once

#include "core/fatfs_diskio.h"
#include "core/sdcard_create.h"
#include "../row_id.h"

extern "C" {
#include "third_party/fatfs/ff.h"
}

#include <cstdint>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

namespace sdcrt {

inline int g_pass = 0, g_fail = 0, g_total = 0;

inline void check(const char* id, const char* desc, bool cond, const std::string& detail = {}) {
    report_row_id(id);
    ++g_total;
    if (cond) {
        ++g_pass;
    } else {
        ++g_fail;
        std::printf("  FAIL %s: %s", id, desc);
        if (!detail.empty()) std::printf(" [%s]", detail.c_str());
        std::printf("\n");
    }
}

/// What FatFs sees when it mounts the card's partition (LBA 63) read-only.
struct Vol {
    bool     ok = false;
    uint8_t  fs_type = 0;
    unsigned csize = 0;        // sectors per cluster
    uint32_t n_fatent = 0;     // clusters + 2
    uint32_t fsize = 0;        // sectors per FAT
    uint32_t free_clst = 0;
    std::string err;
};

inline Vol mount_info(const std::string& path, uint64_t card_bytes) {
    Vol v;
    const uint32_t sectors = static_cast<uint32_t>(card_bytes / 512) - 63;
    if (!fatfs_glue::attach(0, path, 63, sectors, v.err, nullptr, true)) return v;
    static FATFS fs;
    fs = FATFS{};
    const FRESULT r = f_mount(&fs, "0:", 1);
    if (r == FR_OK) {
        DWORD n = 0;
        FATFS* fp = nullptr;
        f_getfree("0:", &n, &fp);
        v.ok = true;
        v.fs_type = fs.fs_type;
        v.csize = fs.csize;
        v.n_fatent = fs.n_fatent;
        v.fsize = fs.fsize;
        v.free_clst = n;
    } else {
        v.err = "f_mount " + std::to_string(static_cast<int>(r));
    }
    f_mount(nullptr, "0:", 0);
    fatfs_glue::detach(0);
    return v;
}

inline std::vector<uint8_t> read_all(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    return std::vector<uint8_t>((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

}  // namespace sdcrt
