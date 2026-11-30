// Test-only NEX builder: a NEX file in memory from a spec, for suites that
// need a loadable file with chosen header fields and bank contents. Layout per
// the NEX format (doc/REFERENCES.md, wiki NEX_file_format): 512-byte header
// (8 RAM, 9 num_banks, 10 screen flags, 11 border, 12 SP, 14 PC, 18-129 bank
// bitmap, 130-134 bar/delays/preserve, 139 entry bank, 140 file handle, V1.3:
// 144 banks_offset, 148/150 CLI buffer), then the screen blocks, then the
// present banks in loader order (5, 2, 0, 1, 3, 4, 6, 7, ...). Screens: 0,
// ULA (6912 bytes), LoRes/HiRes/HiColour (12288) only. Every bank's two 8K
// halves hold different bytes, so a half-bank mix-up changes the content.
#pragma once

#include <cstdint>
#include <cstring>
#include <fstream>
#include <string>
#include <utility>
#include <vector>

namespace nexw {

struct Spec {
    const char* version = "V1.2";
    std::vector<int> banks = {2};          // present 16K banks (bitmap bits)
    uint16_t pc = 0x8000;
    uint16_t sp = 0xBFF0;
    uint8_t  ram_required = 0;            // header byte 8: 0 = 768 KB, 1 = 1792 KB, 2 = 2048 KB
    uint8_t  entry_bank = 0;
    uint16_t file_handle = 0;
    uint8_t  screen_flags = 0;
    uint8_t  border = 0;
    uint8_t  loading_bar = 0;
    uint8_t  bar_colour = 0x2A;
    uint8_t  start_delay = 0;
    uint8_t  preserve = 0;
    uint16_t cli_addr = 0;                 // V1.3 only
    uint16_t cli_size = 0;                 // V1.3 only
    int      num_banks = -1;               // header byte 9; -1 = banks.size()
    std::vector<std::pair<size_t, uint8_t>> raw;   // header byte overrides, applied last
    int64_t  truncate_to = -1;             // final file length; -1 = whole file
};

// The byte a bank holds at `offset` (0..16383): distinct per bank and per 8K half.
inline uint8_t bank_byte(int bank, size_t offset) {
    return static_cast<uint8_t>((bank * 7 + (offset >= 0x2000 ? 0x55 : 0x11) + (offset & 0xFF)) | 0x01);
}

inline std::vector<uint8_t> build(const Spec& o) {
    std::vector<uint8_t> f(512, 0x00);
    std::memcpy(f.data(), "Next", 4);
    std::memcpy(f.data() + 4, o.version, 4);
    f[8]  = o.ram_required;
    f[9]  = static_cast<uint8_t>(o.num_banks >= 0 ? o.num_banks : static_cast<int>(o.banks.size()));
    f[10] = o.screen_flags;
    f[11] = o.border;
    f[12] = static_cast<uint8_t>(o.sp);  f[13] = static_cast<uint8_t>(o.sp >> 8);
    f[14] = static_cast<uint8_t>(o.pc);  f[15] = static_cast<uint8_t>(o.pc >> 8);
    for (int b : o.banks) f[18 + b] = 1;
    f[130] = o.loading_bar;
    f[131] = o.bar_colour;
    f[133] = o.start_delay;
    f[134] = o.preserve;
    f[139] = o.entry_bank;
    f[140] = static_cast<uint8_t>(o.file_handle);
    f[141] = static_cast<uint8_t>(o.file_handle >> 8);
    size_t screen = 0;
    if (o.screen_flags == 0x02) screen = 6912;
    else if (o.screen_flags == 0x04 || o.screen_flags == 0x08 || o.screen_flags == 0x10) screen = 12288;
    if (std::memcmp(o.version, "V1.3", 4) == 0) {
        const uint32_t off = static_cast<uint32_t>(512 + screen);
        for (int i = 0; i < 4; ++i) f[144 + i] = static_cast<uint8_t>(off >> (8 * i));
        f[148] = static_cast<uint8_t>(o.cli_addr); f[149] = static_cast<uint8_t>(o.cli_addr >> 8);
        f[150] = static_cast<uint8_t>(o.cli_size); f[151] = static_cast<uint8_t>(o.cli_size >> 8);
    }
    f.resize(f.size() + screen, 0x11);
    static const int order[] = {5, 2, 0, 1, 3, 4};
    auto present = [&](int b) { for (int w : o.banks) if (w == b) return true; return false; };
    auto put_bank = [&](int b) { for (size_t i = 0; i < 16384; ++i) f.push_back(bank_byte(b, i)); };
    for (int b : order) if (present(b)) put_bank(b);
    for (int b = 6; b < 112; ++b) if (present(b)) put_bank(b);
    if (o.file_handle != 0) for (int i = 0; i < 64; ++i) f.push_back(static_cast<uint8_t>(i));
    for (const auto& r : o.raw) if (r.first < f.size()) f[r.first] = r.second;
    if (o.truncate_to >= 0 && static_cast<size_t>(o.truncate_to) < f.size())
        f.resize(static_cast<size_t>(o.truncate_to));
    return f;
}

inline bool write(const std::string& path, const Spec& o) {
    const std::vector<uint8_t> f = build(o);
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out) return false;
    out.write(reinterpret_cast<const char*>(f.data()), static_cast<std::streamsize>(f.size()));
    return static_cast<bool>(out);
}

}  // namespace nexw
