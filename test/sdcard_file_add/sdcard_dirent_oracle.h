// Test-local FAT32 directory-entry oracle (GH #647). Reads the RAW 32-byte
// entry of a path from a card image, written from the Microsoft FAT32
// specification (directory entry: CrtTime offset 14, CrtDate 16, WrtTime 22,
// WrtDate 24; date = (year-1980)<<9 | month<<5 | day; time = hour<<11 |
// min<<5 | sec/2), NOT with fat32_read_tree or FatFs (the writer's own
// libraries). Also sets a host file time at a given LOCAL date and packs the
// expectation with the bit layout spelled out. Include after <filesystem>,
// <fstream>, <vector>, <string>, <chrono>, <ctime>, <cstdint>.
#pragma once

#include <array>

namespace {

struct RawDirent {
    bool found = false;
    uint8_t attr = 0;
    uint16_t crt_time = 0, crt_date = 0, wrt_time = 0, wrt_date = 0;
    std::array<uint8_t, 32> raw{};
};

inline uint32_t dent_u32(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) | (static_cast<uint32_t>(p[3]) << 24);
}
inline uint16_t dent_u16(const uint8_t* p) {
    return static_cast<uint16_t>(p[0] | (p[1] << 8));
}
inline std::string dent_upper(std::string s) {
    for (char& c : s) if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
    return s;
}

// The raw entry named by `path` ("/A/B/c.txt": LFN or 8.3 name, any case).
inline RawDirent raw_dirent(const std::filesystem::path& image, const std::string& path) {
    RawDirent out;
    std::ifstream f(image, std::ios::binary);
    if (!f) return out;
    uint8_t mbr[512];
    f.read(reinterpret_cast<char*>(mbr), 512);
    if (!f.good()) return out;
    const uint64_t lba = dent_u32(mbr + 446 + 8);
    uint8_t bpb[512];
    f.seekg(static_cast<std::streamoff>(lba * 512));
    f.read(reinterpret_cast<char*>(bpb), 512);
    if (!f.good()) return out;
    const uint32_t spc = bpb[13], reserved = dent_u16(bpb + 14), nfats = bpb[16];
    const uint32_t fatsz = dent_u32(bpb + 36), root = dent_u32(bpb + 44);
    if (spc == 0) return out;
    const uint64_t fat_off = (lba + reserved) * 512;
    const uint64_t data_off = (lba + reserved + static_cast<uint64_t>(nfats) * fatsz) * 512;
    auto fat_next = [&](uint32_t c) {
        uint8_t b[4];
        f.clear();
        f.seekg(static_cast<std::streamoff>(fat_off + static_cast<uint64_t>(c) * 4));
        f.read(reinterpret_cast<char*>(b), 4);
        return dent_u32(b) & 0x0FFFFFFFu;
    };
    std::vector<std::string> parts;
    std::string comp;
    for (char c : path) {
        if (c == '/') { if (!comp.empty()) parts.push_back(comp); comp.clear(); }
        else comp.push_back(c);
    }
    if (!comp.empty()) parts.push_back(comp);

    uint32_t cluster = root;
    for (std::size_t depth = 0; depth < parts.size(); ++depth) {
        const std::string want = dent_upper(parts[depth]);
        bool matched = false;
        std::string lfn;
        for (uint32_t c = cluster; c >= 2 && c < 0x0FFFFFF8u && !matched; c = fat_next(c)) {
            std::vector<uint8_t> buf(static_cast<std::size_t>(spc) * 512);
            f.clear();
            f.seekg(static_cast<std::streamoff>(data_off + static_cast<uint64_t>(c - 2) * spc * 512));
            f.read(reinterpret_cast<char*>(buf.data()), static_cast<std::streamsize>(buf.size()));
            if (!f.good()) return out;
            for (std::size_t o = 0; o + 32 <= buf.size(); o += 32) {
                const uint8_t* e = buf.data() + o;
                if (e[0] == 0x00) { c = 0x0FFFFFFF; break; }       // end of directory
                if (e[0] == 0xE5) { lfn.clear(); continue; }
                if (e[11] == 0x0F) {                                // an LFN piece (ASCII names only)
                    std::string piece;
                    static const int offs[] = {1, 3, 5, 7, 9, 14, 16, 18, 20, 22, 24, 28, 30};
                    for (int i : offs) {
                        const uint16_t ch = dent_u16(e + i);
                        if (ch == 0 || ch == 0xFFFF) break;
                        piece.push_back(static_cast<char>(ch));
                    }
                    lfn = piece + lfn;
                    continue;
                }
                std::string sfn(reinterpret_cast<const char*>(e), 8);
                while (!sfn.empty() && sfn.back() == ' ') sfn.pop_back();
                std::string ext(reinterpret_cast<const char*>(e + 8), 3);
                while (!ext.empty() && ext.back() == ' ') ext.pop_back();
                if (!ext.empty()) sfn += "." + ext;
                const bool hit = dent_upper(lfn) == want || dent_upper(sfn) == want;
                lfn.clear();
                if (!hit) continue;
                if (depth + 1 == parts.size()) {
                    out.found = true;
                    out.attr = e[11];
                    out.crt_time = dent_u16(e + 14);
                    out.crt_date = dent_u16(e + 16);
                    out.wrt_time = dent_u16(e + 22);
                    out.wrt_date = dent_u16(e + 24);
                    std::copy(e, e + 32, out.raw.begin());
                    return out;
                }
                cluster = (static_cast<uint32_t>(dent_u16(e + 20)) << 16) | dent_u16(e + 26);
                matched = true;
                break;
            }
        }
        if (!matched) return out;
    }
    return out;
}

// date/time words of a LOCAL calendar instant, bit layout spelled out here.
inline uint16_t dent_date(int y, int mo, int d) {
    return static_cast<uint16_t>(((y - 1980) << 9) | (mo << 5) | d);
}
inline uint16_t dent_time(int h, int mi, int s) {
    return static_cast<uint16_t>((h << 11) | (mi << 5) | (s / 2));
}

// The file_time_type of the LOCAL instant y-mo-d h:mi:s plus `ms` milliseconds
// (default 250: FAT rounds to the second, and a filesystem that stores whole
// seconds, wine's, would otherwise land a second early, as
// esxdos_hostfs_rows.cpp documents).
inline std::filesystem::file_time_type ft_local(int y, int mo, int d, int h, int mi, int s,
                                                int ms = 250) {
    std::tm tm{};
    tm.tm_year = y - 1900; tm.tm_mon = mo - 1; tm.tm_mday = d;
    tm.tm_hour = h; tm.tm_min = mi; tm.tm_sec = s; tm.tm_isdst = -1;
    const std::time_t t = std::mktime(&tm);
    namespace fs = std::filesystem;
    const auto target = std::chrono::system_clock::from_time_t(t) + std::chrono::milliseconds(ms);
    return std::chrono::time_point_cast<fs::file_time_type::duration>(
        target - std::chrono::system_clock::now() + fs::file_time_type::clock::now());
}

// Set the modification time of `p` to a local instant. False when refused.
// Windows goes through SetFileTime on a handle opened with backup semantics:
// std::filesystem::last_write_time cannot set a DIRECTORY's time there
// (permission denied) and silently drops a time past 2106 under MinGW.
#ifdef _WIN32
}  // namespace
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
namespace {
inline bool set_host_mtime(const std::filesystem::path& p, int y, int mo, int d, int h,
                           int mi, int s, int ms = 250) {
    std::tm tm{};
    tm.tm_year = y - 1900; tm.tm_mon = mo - 1; tm.tm_mday = d;
    tm.tm_hour = h; tm.tm_min = mi; tm.tm_sec = s; tm.tm_isdst = -1;
    const long long t = static_cast<long long>(std::mktime(&tm));
    if (t < 0) return false;
    const unsigned long long ft = (static_cast<unsigned long long>(t) + 11644473600ull) * 10000000ull +
                                  static_cast<unsigned long long>(ms) * 10000ull;
    FILETIME w;
    w.dwLowDateTime = static_cast<DWORD>(ft & 0xFFFFFFFFu);
    w.dwHighDateTime = static_cast<DWORD>(ft >> 32);
    HANDLE hd = CreateFileW(p.c_str(), FILE_WRITE_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                            nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (hd == INVALID_HANDLE_VALUE) return false;
    const BOOL ok = SetFileTime(hd, nullptr, nullptr, &w);
    CloseHandle(hd);
    return ok != 0;
}
#else
inline bool set_host_mtime(const std::filesystem::path& p, int y, int mo, int d, int h,
                           int mi, int s, int ms = 250) {
    std::error_code ec;
    std::filesystem::last_write_time(p, ft_local(y, mo, d, h, mi, s, ms), ec);
    return !ec;
}
#endif

inline bool stamped(const RawDirent& e, uint16_t date, uint16_t time) {
    return e.found && e.wrt_date == date && e.wrt_time == time &&
           e.crt_date == date && e.crt_time == time;
}

inline std::string stamp_detail(const RawDirent& e) {
    char b[96];
    std::snprintf(b, sizeof b, "found=%d wrt=%04x/%04x crt=%04x/%04x", e.found,
                  e.wrt_date, e.wrt_time, e.crt_date, e.crt_time);
    return b;
}

}  // namespace
