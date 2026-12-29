// SPDX-License-Identifier: GPL-3.0-or-later
// DSK and EDSK files written byte by byte from the published layouts (DSKW,
// EDSKX), for the suites; nothing of the library is used.
#pragma once

#include <cstdint>
#include <cstring>
#include <vector>

namespace make_disk {

using Bytes = std::vector<std::uint8_t>;

struct Sector {
    std::uint8_t c = 0, h = 0, r = 1, n = 2, st1 = 0, st2 = 0;
    Bytes data;  // as stored; its size is the EDSK data length
};

struct Track {
    std::vector<Sector> sectors;  // empty and !formatted: unformatted (EDSK)
    std::uint8_t cylinder = 0, side = 0, rate = 0, mode = 0, n = 2, gap3 = 0x52, filler = 0xE5;
    bool formatted = true;
};

inline Bytes track_block(const Track& t)
{
    Bytes b((0x18 + 8 * t.sectors.size() + 255) / 256 * 256, 0);
    std::memcpy(b.data(), "Track-Info\r\n", 12);
    b[0x10] = t.cylinder;
    b[0x11] = t.side;
    b[0x12] = t.rate;
    b[0x13] = t.mode;
    b[0x14] = t.n;
    b[0x15] = static_cast<std::uint8_t>(t.sectors.size());
    b[0x16] = t.gap3;
    b[0x17] = t.filler;
    for (std::size_t i = 0; i < t.sectors.size(); ++i) {
        const Sector& s = t.sectors[i];
        const std::uint8_t info[8] = {s.c,   s.h,
                                      s.r,   s.n,
                                      s.st1, s.st2,
                                      static_cast<std::uint8_t>(s.data.size()),
                                      static_cast<std::uint8_t>(s.data.size() >> 8)};
        std::memcpy(b.data() + 0x18 + 8 * i, info, 8);
    }
    for (const Sector& s : t.sectors)
        b.insert(b.end(), s.data.begin(), s.data.end());
    b.resize((b.size() + 255) / 256 * 256, 0);
    return b;
}

inline Bytes header(const char* magic, unsigned cylinders, unsigned heads)
{
    Bytes h(256, 0);
    std::memcpy(h.data(), magic, 34);
    std::memcpy(h.data() + 0x22, "test-suite", 10);
    h[0x30] = static_cast<std::uint8_t>(cylinders);
    h[0x31] = static_cast<std::uint8_t>(heads);
    return h;
}

// Tracks cylinder by cylinder, side by side; all blocks of the first's size.
inline Bytes dsk(unsigned cylinders, unsigned heads, const std::vector<Track>& tracks)
{
    Bytes out = header("MV - CPCEMU Disk-File\r\nDisk-Info\r\n", cylinders, heads);
    std::size_t size = 0;
    for (const Track& t : tracks) {
        Bytes b = track_block(t);
        for (std::size_t i = 0; i < t.sectors.size(); ++i)
            b[0x18 + 8 * i + 6] = b[0x18 + 8 * i + 7] = 0;  // no length field in a DSK
        size = b.size();
        out.insert(out.end(), b.begin(), b.end());
    }
    out[0x32] = static_cast<std::uint8_t>(size);
    out[0x33] = static_cast<std::uint8_t>(size >> 8);
    return out;
}

inline Bytes edsk(unsigned cylinders, unsigned heads, const std::vector<Track>& tracks)
{
    Bytes out = header("EXTENDED CPC DSK File\r\nDisk-Info\r\n", cylinders, heads);
    for (std::size_t i = 0; i < tracks.size(); ++i) {
        if (!tracks[i].formatted)
            continue;
        const Bytes b = track_block(tracks[i]);
        out[0x34 + i] = static_cast<std::uint8_t>(b.size() / 256);
        out.insert(out.end(), b.begin(), b.end());
    }
    return out;
}

// An EDSK's Offset-Info block: one entry per formatted track, the track
// length and then a position per sector (EDSKX).
inline Bytes with_offsets(Bytes file, const std::vector<std::vector<std::uint16_t>>& entries)
{
    const char head[15] = "Offset-Info\r\n";
    file.insert(file.end(), head, head + 15);
    for (const auto& entry : entries)
        for (const std::uint16_t v : entry) {
            file.push_back(static_cast<std::uint8_t>(v));
            file.push_back(static_cast<std::uint8_t>(v >> 8));
        }
    return file;
}

// A uniform track: sectors R = first_id.. of 128 << n bytes, sector r of
// cylinder c, side h filled with c * 16 + h * 8 + r.
inline Track uniform(unsigned c, unsigned h, unsigned sectors = 9, unsigned n = 2,
                     unsigned first_id = 1)
{
    Track t;
    t.cylinder = static_cast<std::uint8_t>(c);
    t.side = static_cast<std::uint8_t>(h);
    t.n = static_cast<std::uint8_t>(n);
    for (unsigned i = 0; i < sectors; ++i) {
        Sector s;
        s.c = static_cast<std::uint8_t>(c);
        s.h = static_cast<std::uint8_t>(h);
        s.r = static_cast<std::uint8_t>(first_id + i);
        s.n = static_cast<std::uint8_t>(n);
        s.data = Bytes(128u << n, static_cast<std::uint8_t>(c * 16 + h * 8 + s.r));
        t.sectors.push_back(s);
    }
    return t;
}

}  // namespace make_disk
