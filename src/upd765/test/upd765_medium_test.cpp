// SPDX-License-Identifier: GPL-3.0-or-later
// The medium and the image files alone.

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <new>

#include "crc.h"
#include "make_disk.h"
#include "t765.h"
#include "upd765/image.h"
#include "upd765/medium.h"

// Live heap bytes, to bound what an image can make the reader allocate.
static std::size_t g_live = 0, g_peak = 0;
[[gnu::noinline]] void* operator new(std::size_t size)
{
    void* p = std::malloc(size + 16);
    if (!p)
        throw std::bad_alloc();
    std::memcpy(p, &size, sizeof size);
    g_live += size;
    if (g_live > g_peak)
        g_peak = g_live;
    return static_cast<char*>(p) + 16;
}
[[gnu::noinline]] void operator delete(void* p) noexcept
{
    if (!p)
        return;
    char* base = static_cast<char*>(p) - 16;
    std::size_t size = 0;
    std::memcpy(&size, base, sizeof size);
    g_live -= size;
    std::free(base);
}
[[gnu::noinline]] void operator delete(void* p, std::size_t) noexcept { operator delete(p); }

using make_disk::Bytes;
using t765::check;
using t765::hex;
using upd765::Disk;
using upd765::Format;
using upd765::ImageError;
using upd765::ImageNote;
using upd765::Layout;
using upd765::ReadResult;
using upd765::Sector;
using upd765::Track;

namespace {

ReadResult read(const Bytes& file) { return upd765::read_dsk(file.data(), file.size()); }

bool noted(const ReadResult& r, ImageNote what)
{
    for (const auto& n : r.notes)
        if (n.what == what)
            return true;
    return false;
}

std::vector<Sector> sectors(const ReadResult& r, unsigned c = 0, unsigned h = 0)
{
    const Track* t = r.disk ? r.disk->track(c, h) : nullptr;
    return t ? t->sectors() : std::vector<Sector>{};
}

// Is the sector good, with all its bytes equal to v?
bool holds(const Sector& s, std::uint8_t v)
{
    if (!s.id_crc_ok || !s.has_data || !s.data_crc_ok || s.data.empty())
        return false;
    for (const auto b : s.data)
        if (b != v)
            return false;
    return true;
}

Bytes two_bytes(const Track& t, std::uint32_t at) { return {t.at(at).value, t.at(at + 1).value}; }

void crc_rows()
{
    std::uint16_t c = 0xFFFF;
    for (const char* p = "123456789"; *p; ++p)
        c = upd765::detail::crc_byte(c, static_cast<std::uint8_t>(*p));
    check("F7M-CRC-01", "the CRC after A1 A1 A1 is CDB4; of \"123456789\" 29B1 (CRC-CCITT)",
          upd765::detail::crc_sync(true) == 0xCDB4 && c == 0x29B1);

    Layout one;
    one.cylinders = 1;
    const Disk disk = Disk::formatted(one);
    const auto found = disk.track(0, 0)->sectors();
    Bytes id, data;
    if (!found.empty()) {
        id = two_bytes(*disk.track(0, 0), found[0].id_offset + 8);
        data = two_bytes(*disk.track(0, 0), found[0].data_offset + 512);
    }
    check("F7M-CRC-02", "ID FE 00 00 01 02 carries CA 6F", id == Bytes{0xCA, 0x6F}, hex(id));
    check("F7M-CRC-03", "FB and 512 x E5 carry C4 0B", data == Bytes{0xC4, 0x0B}, hex(data));

    make_disk::Track t = make_disk::uniform(0, 0, 1);
    t.sectors[0].st2 = 0x40;
    t.sectors[0].data.assign(512, 0xE5);
    const ReadResult r = read(make_disk::edsk(1, 1, {t}));
    const auto del = sectors(r);
    Bytes crc;
    if (!del.empty() && del[0].deleted)
        crc = two_bytes(*r.disk->track(0, 0), del[0].data_offset + 512);
    check("F7M-CRC-04", "F8 and 512 x E5 carry 65 6C", crc == Bytes{0x65, 0x6C}, hex(crc));

    Layout fm;
    fm.cylinders = 1;
    fm.sectors = 2;
    fm.encoding = upd765::Encoding::FM;
    const Disk single = Disk::formatted(fm);
    const auto f = single.track(0, 0)->sectors();
    Bytes fid;
    if (!f.empty()) {  // FM: two units per byte; the CRC follows FE C H R N
        const std::uint32_t at = f[0].id_offset + 5 * 2;
        fid = {single.track(0, 0)->at(at).value, single.track(0, 0)->at(at + 2).value};
    }
    check("F7M-CRC-05", "FM ID FE 00 00 01 02 carries F2 81 (no A1)", fid == Bytes{0xF2, 0x81},
          hex(fid));
}

void track_rows()
{
    const Disk disk = Disk::formatted(Layout{});
    const Track& t = *disk.track(0, 0);
    bool gap = true;
    for (std::uint32_t i = 0; i < 80; ++i)
        gap = gap && t.at(i).value == 0x4E && t.at(i).flags == 0;
    const auto found = t.sectors();
    bool ids = found.size() == 9;
    for (std::size_t i = 0; ids && i < 9; ++i)
        ids = found[i].id.r == i + 1 && found[i].id.n == 2 && holds(found[i], 0xE5);
    check("F7M-TRK-01", "formatted 9 x 512 GAP3 52h: 6250 bytes, 9 sectors, 80 x 4E first",
          t.size() == 6250 && gap && t.at(80).value == 0 && ids && disk.cylinders() == 40 &&
              disk.heads() == 1 && !disk.modified());

    // Turn the track so that the last sector runs over the index.
    Track turned;
    turned.reset(t.size(), 0);
    const std::uint32_t shift = t.size() - found[8].data_offset - 100;
    for (std::uint32_t i = 0; i < t.size(); ++i)
        turned.put(i + shift, t.at(i).value, t.at(i).flags);
    bool wrapped = false;
    for (const Sector& s : turned.sectors())
        if (s.id.r == 9)
            wrapped = holds(s, 0xE5) && s.data_offset + 512 > turned.size();
    check("F7M-TRK-04", "a sector across the end of the track is decoded",
          turned.sectors().size() == 9 && wrapped);
}

void dsk_rows()
{
    {
        const Bytes file = make_disk::dsk(2, 1, {make_disk::uniform(0, 0), make_disk::uniform(1, 0)});
        const ReadResult r = read(file);
        bool ok = r.error == ImageError::None && r.disk && r.disk->cylinders() == 2 &&
                  r.disk->heads() == 1 && r.notes.empty() && !r.disk->modified() &&
                  r.disk->source_format() == Format::Dsk && upd765::looks_like_dsk(file.data(), 256);
        for (unsigned c = 0; ok && c < 2; ++c) {
            const auto s = sectors(r, c);
            ok = s.size() == 9;
            for (unsigned i = 0; ok && i < 9; ++i)
                ok = s[i].id.c == c && s[i].id.r == i + 1 &&
                     holds(s[i], static_cast<std::uint8_t>(c * 16 + i + 1));
        }
        check("F7M-DSK-01", "a 2 x 1 x 9 DSK: its sectors and data (DSKW)", ok);
    }
    {
        const Bytes file = make_disk::dsk(2, 2,
                                          {make_disk::uniform(0, 0), make_disk::uniform(0, 1),
                                           make_disk::uniform(1, 0), make_disk::uniform(1, 1)});
        const ReadResult r = read(file);
        std::string got;
        for (unsigned c = 0; c < 2; ++c)
            for (unsigned h = 0; h < 2; ++h) {
                const auto s = sectors(r, c, h);
                got += std::to_string(s.empty() ? -1 : s[0].data[0]) + " ";
            }
        check("F7M-DSK-02", "two sides: T0S0 T0S1 T1S0 T1S1 (DSKW)", got == "1 9 17 25 ", got);
    }
    {
        make_disk::Track big = make_disk::uniform(0, 0, 1);
        big.n = 6;
        big.sectors[0].n = 6;
        big.sectors[0].st1 = big.sectors[0].st2 = 0x20;
        big.sectors[0].data.assign(0x1800, 0x66);
        make_disk::Track next = big;
        next.cylinder = next.sectors[0].c = 1;
        next.sectors[0].data.assign(0x1800, 0x77);
        const Bytes file = make_disk::dsk(2, 1, {big, next});
        const ReadResult r = read(file);
        const auto a = sectors(r, 0), b = sectors(r, 1);
        check("F7M-DSK-03", "N = 6 stores 1800h per sector (DSKW)",
              a.size() == 1 && b.size() == 1 && a[0].data.size() > 6000 && a[0].data[6000] == 0x66 &&
                  b[0].data[0] == 0x77 && !a[0].data_crc_ok && !noted(r, ImageNote::SectorTruncated) &&
                  noted(r, ImageNote::SectorOverflow) && r.disk->track(0, 0)->size() == 6500);
    }
}

void edsk_rows()
{
    {
        make_disk::Track none;
        none.formatted = false;
        const Bytes file =
            make_disk::edsk(3, 1, {make_disk::uniform(0, 0), none, make_disk::uniform(2, 0)});
        const ReadResult r = read(file);
        const auto s = sectors(r, 2);
        check("F7M-EDS-01", "an unformatted track has no block in the file (DSKW)",
              r.disk && r.disk->track(1, 0)->size() == 0 && s.size() == 9 && holds(s[0], 33) &&
                  r.notes.empty() && r.disk->source_format() == Format::Edsk);
    }
    {
        make_disk::Track t = make_disk::uniform(0, 0, 8, 1);
        const std::uint8_t st[8][2] = {{0x20, 0},    {0x20, 0x20}, {0, 0x40}, {0x01, 0},
                                       {0, 0x01},    {0x01, 0x01}, {0x04, 0}, {0, 0}};
        for (int i = 0; i < 8; ++i) {
            t.sectors[i].st1 = st[i][0];
            t.sectors[i].st2 = st[i][1];
        }
        t.sectors[5].data.clear();
        const ReadResult r = read(make_disk::edsk(1, 1, {t}));
        const auto s = sectors(r);
        std::string got;
        for (const Sector& x : s)
            got += std::string(x.id_crc_ok ? "I" : "i") + (x.has_data ? "D" : "-") +
                   (x.deleted ? "X" : ".") + (x.data_crc_ok ? "C " : "c ");
        check("F7M-EDS-02", "ST1/ST2 give the CRC and the marks: DE, DE+DD, CM, MA, MD, ND",
              got == "iD.C ID.c IDXC I-.c I-.c I-.c ID.C ID.C ", got);
    }
    {
        make_disk::Track t = make_disk::uniform(0, 0, 18);
        t.rate = 2;
        const ReadResult r = read(make_disk::edsk(1, 1, {t}));
        check("F7M-EDS-10", "a high density track: a note, and no marks to read (DSKW)",
              r.disk && noted(r, ImageNote::HighDensityTrack) && sectors(r).empty() &&
                  r.disk->track(0, 0)->size() == 6250);
    }
}

// `file` with the creator the library writes.
Bytes recreated(Bytes file)
{
    const std::uint8_t creator[14] = {'u', 'p', 'd', '7', '6', '5'};
    for (std::size_t i = 0; i < sizeof creator && 0x22 + i < file.size(); ++i)
        file[0x22 + i] = creator[i];
    return file;
}

// The file the library writes for `disk` must be `file` with its own creator.
bool same(const Bytes& file, const upd765::WriteResult& w)
{
    return w.error == ImageError::None && w.bytes == recreated(file);
}

void round_trip_rows()
{
    {
        const Bytes file = make_disk::dsk(2, 1, {make_disk::uniform(0, 0), make_disk::uniform(1, 0)});
        const ReadResult r = read(file);
        check("F7M-RND-01", "DSK read and written: equal but the creator",
              r.disk && same(file, upd765::write_dsk(*r.disk, Format::Dsk)) &&
                  same(file, upd765::write_dsk(*r.disk)));
    }
    {
        make_disk::Track t = make_disk::uniform(0, 0, 5, 1);
        t.sectors[1].st1 = 0x20;
        t.sectors[2].data.resize(100);
        t.sectors[3].data.resize(2 * 256, 0x3C);
        const Bytes file = make_disk::edsk(2, 1, {t, make_disk::uniform(1, 0)});
        const ReadResult r = read(file);
        check("F7M-RND-02", "EDSK read and written: equal but the creator",
              r.disk && same(file, upd765::write_dsk(*r.disk, Format::Edsk)) &&
                  same(file, upd765::write_dsk(*r.disk, r.disk->source_format())));
    }
    {
        const Bytes file = make_disk::edsk(1, 1, {make_disk::uniform(0, 0, 40, 0)});
        const ReadResult r = read(file);
        check("F7M-RND-06", "40 sectors of 128 and a 512-byte header: equal (EDSKX)",
              r.disk && same(file, upd765::write_dsk(*r.disk, Format::Edsk)));
    }
    {
        make_disk::Track t = make_disk::uniform(0, 0);
        t.sectors[2].st1 = 0x04;  // says nothing about the track's bytes
        const Bytes file = make_disk::edsk(1, 1, {t});
        ReadResult r = read(file);
        Bytes got, want = recreated(file);
        if (r.disk) {
            Track& track = r.disk->edit(0, 0);
            const Sector s = track.sectors()[4];
            std::uint16_t crc = upd765::detail::crc_byte(upd765::detail::crc_sync(true), 0xFB);
            for (std::uint32_t i = 0; i < 512; ++i) {
                track.put(s.data_offset + i, 0x99, 0);
                crc = upd765::detail::crc_byte(crc, 0x99);
            }
            track.put(s.data_offset + 512, static_cast<std::uint8_t>(crc >> 8), 0);
            track.put(s.data_offset + 513, static_cast<std::uint8_t>(crc), 0);
            got = upd765::write_dsk(*r.disk, Format::Edsk).bytes;
            std::memset(want.data() + 0x200 + 4 * 512, 0x99, 512);
        }
        check("F7M-RND-07", "one sector written: only its data changes, the others keep their entry",
              r.disk && r.disk->modified() && got == want,
              std::to_string(got.size()) + " " + std::to_string(want.size()));
    }
    {
        const Bytes file = make_disk::edsk(2, 1, {make_disk::uniform(0, 0, 9), make_disk::uniform(1, 0, 4)});
        const ReadResult r = read(file);
        upd765::WriteResult w, s;
        if (r.disk) {
            w = upd765::write_dsk(*r.disk, Format::Dsk);
            s = upd765::write_dsk(*r.disk);
        }
        check("F7M-RND-08", "a disk a DSK cannot hold: BadGeometry; Smallest writes an EDSK",
              w.error == ImageError::BadGeometry && w.bytes.empty() && same(file, s));
    }
    {
        Layout two;
        two.cylinders = 2;
        two.heads = 2;
        const Disk disk = Disk::formatted(two);
        const Bytes e = upd765::write_dsk(disk, Format::Edsk).bytes;
        const Bytes d = upd765::write_dsk(disk, Format::Dsk).bytes;
        const Bytes s = upd765::write_dsk(disk).bytes;
        bool ok = e.size() == 256 + 4 * 0x1300 && d.size() == e.size() && s == d;
        ok = ok && std::memcmp(e.data(), "EXTENDED CPC DSK File\r\nDisk-Info\r\n", 34) == 0 &&
             std::memcmp(d.data(), "MV - CPCEMU Disk-File\r\nDisk-Info\r\n", 34) == 0 &&
             std::memcmp(e.data() + 0x22, "upd765\0\0\0\0\0\0\0\0", 14) == 0 && e[0x30] == 2 &&
             e[0x31] == 2 && e[0x34] == 0x13 && e[0x37] == 0x13 && d[0x32] == 0 && d[0x33] == 0x13;
        if (ok) {
            const std::uint8_t* t = e.data() + 256 + 3 * 0x1300;  // cylinder 1, side 1
            const std::uint8_t head[] = {1, 1, 0, 2, 2, 9, 0x52, 0xE5};
            const std::uint8_t first[] = {1, 1, 1, 2, 0, 0, 0x00, 0x02};
            ok = std::memcmp(t, "Track-Info\r\n", 12) == 0 && std::memcmp(t + 0x10, head, 8) == 0 &&
                 std::memcmp(t + 0x18, first, 8) == 0 && t[0x100] == 0xE5 && d[256 + 0x18 + 7] == 0;
        }
        check("F7M-RND-09", "the headers written at the published offsets (DSKW)", ok,
              std::to_string(e.size()));
    }
}

void state_rows()
{
    make_disk::Track t = make_disk::uniform(0, 0, 5, 1);
    t.sectors[1].st1 = t.sectors[1].st2 = 0x20;
    ReadResult r = read(make_disk::edsk(2, 1, {t, make_disk::uniform(1, 0)}));
    Disk disk = r.disk ? std::move(*r.disk) : Disk(1, 1);
    disk.edit(0, 0).put(10, 0x12, upd765::kMark);
    disk.write_protected = true;
    const Bytes state = disk.save_state();
    std::optional<Disk> back = Disk::load_state(state.data(), state.size());
    check("F7M-ST-01", "a disk through save_state and load_state: equal, writes and descriptions",
          back && back->save_state() == state && back->write_protected && back->modified() &&
              back->source_format() == Format::Edsk && back->cylinders() == 2 &&
              back->track(0, 0)->at(10).flags == (upd765::kMark | upd765::kWritten) &&
              upd765::write_dsk(*back, Format::Edsk).bytes ==
                  upd765::write_dsk(disk, Format::Edsk).bytes);

    std::string bad;
    for (int i = 0; i < 200; ++i) {
        const std::size_t cut = state.size() * static_cast<std::size_t>(i) / 200;
        if (Disk::load_state(state.data(), cut))
            bad += "cut " + std::to_string(cut) + " ";
    }
    // Offsets: 0 tag, 4 version, 6 cylinders, 7 heads, 8 protect, 9 modified,
    // 10 format, 11 header length (32 bit), 271 first track length (32 bit).
    struct Change {
        std::size_t at;
        std::uint8_t value;
    };
    const Change changes[] = {{0, 'X'},  {4, 9},    {6, 0},     {6, 200},  {7, 0},    {7, 3},
                              {8, 2},    {9, 2},    {10, 3},    {12, 0xFF}, {14, 0xFF}, {273, 0xFF},
                              {274, 0xFF}};
    for (const Change& c : changes) {
        Bytes copy = state;
        copy[c.at] = c.value;
        g_peak = g_live;
        const std::size_t before = g_live;
        if (Disk::load_state(copy.data(), copy.size()))
            bad += std::to_string(c.at) + "=" + std::to_string(c.value) + " ";
        if (g_peak - before > 4 * copy.size() + (1u << 20))
            bad += "alloc " + std::to_string(c.at) + " ";
    }
    Bytes longer = state;
    longer.push_back(0);
    if (Disk::load_state(longer.data(), longer.size()))
        bad += "trailing ";
    check("F7M-ST-02", "a cut or changed state: nullopt, without large allocations", bad.empty(),
          bad);
}

std::size_t read_peak(const Bytes& file, ReadResult* out = nullptr)
{
    g_peak = g_live;
    const std::size_t before = g_live;
    ReadResult r = read(file);
    const std::size_t peak = g_peak - before;
    if (out)
        *out = std::move(r);
    return peak;
}

std::size_t bound(const Bytes& file) { return 4 * file.size() + 256 * 13 * 1024 + 64 * 1024; }

void hostile_rows()
{
    make_disk::Track small = make_disk::uniform(0, 0, 3, 0);
    make_disk::Track second = make_disk::uniform(1, 0, 3, 0);
    const Bytes files[] = {make_disk::dsk(2, 1, {small, second}),
                           make_disk::edsk(2, 1, {small, second})};
    {
        // Each file ends in 128 bytes of padding, which may be cut silently.
        std::string bad;
        for (const Bytes& file : files)
            for (std::size_t n = 0; n <= file.size(); ++n) {
                // A buffer of exactly n bytes, so that a read past it shows.
                const Bytes cut(file.begin(), file.begin() + static_cast<std::ptrdiff_t>(n));
                const ReadResult r = read(cut);
                const bool error = r.error != ImageError::None;
                if (error == r.disk.has_value() || (n < 256 && !error) ||
                    (n >= 256 && error) || (n >= 256 && n + 128 < file.size() && r.notes.empty()))
                    bad += std::to_string(n) + " ";
            }
        check("F7M-HOS-01", "every prefix of a DSK and an EDSK: an error, or a disk with notes",
              bad.empty(), bad.substr(0, 200));
    }
    {
        std::string bad;
        for (const Bytes& file : files) {
            const std::pair<int, int> cases[] = {{0x30, 0}, {0x30, 129}, {0x30, 255},
                                                 {0x31, 0}, {0x31, 3},   {0x31, 255}};
            for (const auto& c : cases) {
                Bytes copy = file;
                copy[static_cast<std::size_t>(c.first)] = static_cast<std::uint8_t>(c.second);
                const ReadResult r = read(copy);
                if (r.error != ImageError::BadGeometry || r.disk)
                    bad += std::to_string(c.first) + "=" + std::to_string(c.second) + " ";
            }
        }
        Bytes table = files[1];
        table[0x30] = 103;  // 206 tracks do not fit the size table
        table[0x31] = 2;
        if (read(table).error != ImageError::BadGeometry)
            bad += "table ";
        check("F7M-HOS-02", "cylinders 0, 129, 255; sides 0, 3, 255: BadGeometry", bad.empty(), bad);
    }
    {
        std::string bad;
        for (const int size : {0, 1, 0xFFFF}) {
            Bytes copy = files[0];
            copy[0x32] = static_cast<std::uint8_t>(size);
            copy[0x33] = static_cast<std::uint8_t>(size >> 8);
            const ReadResult r = read(copy);
            if (!r.disk || r.notes.empty())
                bad += std::to_string(size) + " ";
        }
        Bytes past = files[1];
        past[0x34] = 0xFF;
        past[0x35] = 0xFF;
        const ReadResult r = read(past);
        if (!r.disk || !noted(r, ImageNote::TrackMissing))
            bad += "table ";
        check("F7M-HOS-03", "track size 0, 1, FFFF; a size table past the file: notes", bad.empty(),
              bad);
    }
    {
        // 255 sectors of N = 255, each claiming FFFF bytes.
        make_disk::Track t = make_disk::uniform(0, 0, 255, 0);
        for (auto& s : t.sectors) {
            s.n = 255;
            s.data.clear();
        }
        Bytes file = make_disk::edsk(1, 1, {t});
        for (std::size_t i = 0; i < 255; ++i)
            file[0x100 + 0x18 + 8 * i + 6] = file[0x100 + 0x18 + 8 * i + 7] = 0xFF;
        ReadResult r;
        const std::size_t peak = read_peak(file, &r);
        Bytes dsk = file;
        std::memcpy(dsk.data(), "MV - CPCEMU", 11);
        dsk[0x32] = dsk[0x33] = 0xFF;
        dsk[0x100 + 0x14] = 255;
        ReadResult d;
        const std::size_t peak2 = read_peak(dsk, &d);
        check("F7M-HOS-04", "N 255, 255 sectors, lengths FFFF: a bounded track and notes",
              r.disk && d.disk && r.disk->track(0, 0)->size() <= 6500 &&
                  d.disk->track(0, 0)->size() <= 6500 && noted(r, ImageNote::SectorTruncated) &&
                  noted(d, ImageNote::SectorTruncated) && peak < bound(file) && peak2 < bound(dsk),
              std::to_string(peak) + " " + std::to_string(peak2));
    }
    {
        std::uint32_t seed = 1;
        const auto next = [&seed] {
            seed = seed * 1103515245u + 12345u;
            return seed >> 16;
        };
        make_disk::Track many = make_disk::uniform(0, 0, 40, 0);
        const Bytes bases[] = {files[0], files[1], make_disk::edsk(1, 1, {many})};
        std::size_t disks = 0;
        std::string bad;
        for (int i = 0; i < 200000; ++i) {
            Bytes copy = bases[next() % 3];
            const unsigned changes = 1 + next() % 4;
            for (unsigned k = 0; k < changes; ++k) {
                const std::size_t at = (next() % 4) ? next() % 0x240 : next() % copy.size();
                if (at >= 10 && at < copy.size())
                    copy[at] = static_cast<std::uint8_t>(next());
            }
            ReadResult r;
            if (read_peak(copy, &r) > bound(copy))
                bad = "allocation at " + std::to_string(i);
            if ((r.error == ImageError::None) != r.disk.has_value())
                bad = "error and disk at " + std::to_string(i);
            disks += r.disk.has_value();
            if (r.disk && i % 10 == 0) {
                const Bytes state = r.disk->save_state();
                if (!Disk::load_state(state.data(), state.size()))
                    bad = "not loadable at " + std::to_string(i);
            }
            if (i % 1000 == 0 && r.disk) {  // what was read can be written and decoded
                (void)upd765::write_dsk(*r.disk);
                (void)sectors(r);
            }
        }
        check("F7M-HOS-06", "200,000 changed images: no crash, allocation under the bound",
              bad.empty() && disks > 10000, bad + " " + std::to_string(disks));
    }
    {
        Bytes big = files[1];
        big.resize(16u * 1024 * 1024 + 1);
        const ReadResult over = read(big);
        big.resize(16u * 1024 * 1024);
        const ReadResult at = read(big);
        check("F7M-HOS-07", "16 MiB + 1: TooLarge; 16 MiB is read",
              over.error == ImageError::TooLarge && !over.disk && at.disk &&
                  noted(at, ImageNote::TrailingData));
    }
}

// --- Every disk that is read can be saved ----------------------------------

bool keeps(const Disk& disk)
{
    const Bytes state = disk.save_state();
    const std::optional<Disk> back = Disk::load_state(state.data(), state.size());
    return back && back->save_state() == state;
}

void kept_rows()
{
    // A track whose last ID would start past its end: 8 x 512, 7 x 128 with
    // bad data, then 13 IDs of 512 without data.
    make_disk::Track t;
    for (int i = 0; i < 28; ++i) {
        make_disk::Sector s;
        s.r = static_cast<std::uint8_t>(i + 1);
        s.n = i >= 8 && i < 15 ? 0 : 2;
        if (i >= 8 && i < 15)
            s.st1 = s.st2 = 0x20;
        if (i >= 15)
            s.st1 = s.st2 = 0x01;
        else
            s.data.assign(128u << s.n, 0x5A);
        t.sectors.push_back(s);
    }
    const ReadResult r = read(make_disk::edsk(1, 1, {t}));
    check("F7M-HOS-08", "sectors that run off the track: the disk still saves and loads",
          r.disk && noted(r, ImageNote::SectorOverflow) && keeps(*r.disk));

    const ReadResult one = read(make_disk::edsk(1, 1, {make_disk::uniform(0, 0, 1)}));
    Bytes state = one.disk ? one.disk->save_state() : Bytes(4, 0);
    // The last number of the state is the ID position of the last sector.
    const auto with = [&state](std::uint32_t at) {
        Bytes copy = state;
        for (int k = 0; k < 4; ++k)
            copy[copy.size() - 4 + static_cast<std::size_t>(k)] =
                static_cast<std::uint8_t>(at >> (8 * k));
        return Disk::load_state(copy.data(), copy.size()).has_value();
    };
    check("F7M-ST-03", "an ID position past the longest track: nullopt",
          one.disk && with(Track::kMaxBytes - 1) && !with(Track::kMaxBytes));

    // 20 x 256 need 6396 bytes with the shortest gaps, 21 need 6715.
    std::string got;
    for (const unsigned count : {20u, 21u}) {
        const ReadResult h = read(make_disk::edsk(1, 1, {make_disk::uniform(0, 0, count, 1)}));
        got += h.disk ? std::to_string(h.disk->track(0, 0)->sectors().size()) +
                            (noted(h, ImageNote::HighDensityTrack) ? "H " : " ")
                      : "? ";
    }
    check("F7M-EDS-12", "a track is high density only when its sectors need over 6500 bytes",
          got == "20 0H ", got);
}

// --- The layouts of copy-protected disks ------------------------------------

// A sector of 128 << n bytes of `v` with the given status bytes.
make_disk::Sector spec(std::uint8_t r, std::uint8_t n, std::uint8_t v, std::uint8_t st = 0)
{
    make_disk::Sector s;
    s.r = r;
    s.n = n;
    s.st1 = s.st2 = st;
    s.data.assign(128u << n, v);
    return s;
}

make_disk::Track of(const std::vector<make_disk::Sector>& sectors)
{
    make_disk::Track t;
    t.sectors = sectors;
    return t;
}

// Three copies of sector 2 (256 bytes of 11h, 22h, 33h).
make_disk::Sector three_copies(std::uint8_t st)
{
    make_disk::Sector s = spec(2, 1, 0x11, st);
    s.data.insert(s.data.end(), 256, 0x22);
    s.data.insert(s.data.end(), 256, 0x33);
    return s;
}

// The Speedlock layout with its weak sector stored once (SAM).
make_disk::Track speedlock()
{
    make_disk::Track t = make_disk::uniform(0, 0);
    t.sectors[1] = spec(2, 2, 0x5A, 0x20);
    return t;
}

// OperaSoft's track (SAM): sectors 0 to 7 of 256 bytes, then a sector 8 of
// size code 8 with a data error and all of its 32K stored.
make_disk::Track operasoft()
{
    make_disk::Track t = make_disk::uniform(0, 0, 8, 1, 0);
    for (unsigned i = 0; i < 8; ++i)
        t.sectors[i].data.assign(256, static_cast<std::uint8_t>(0x40 + i));
    t.sectors.push_back(spec(8, 8, 0x99, 0x20));
    return t;
}

// The CRC of a data field as one read of the track sees it.
bool crc_good(const Track& t, const Sector& s, std::uint32_t pass, std::uint8_t mark = 0xFB)
{
    std::uint16_t crc = upd765::detail::crc_byte(upd765::detail::crc_sync(true), mark);
    for (std::uint32_t i = 0; i < s.data.size() + 2; ++i)
        crc = upd765::detail::crc_byte(crc, t.value_for_read(s.data_offset + i, pass));
    return crc == 0;
}

std::uint32_t varying_bytes(const Track& t)
{
    std::uint32_t n = 0;
    for (std::uint32_t i = 0; i < t.size(); ++i)
        n += t.alternatives_at(i) != 0;
    return n;
}

void protection_rows()
{
    {
        std::string got;
        bool ok = true;
        for (const std::uint8_t st : {0x00, 0x20}) {
            const ReadResult r = read(make_disk::edsk(1, 1, {of({three_copies(st), spec(3, 1, 7)})}));
            const auto s = sectors(r);
            if (s.size() != 2 || !s[0].weak || s[1].weak || s[0].data.size() != 256) {
                ok = false;
                continue;
            }
            const Track& t = *r.disk->track(0, 0);
            for (std::uint32_t pass = 0; pass < 4; ++pass) {
                got += hex(Bytes{t.value_for_read(s[0].data_offset + 200, pass)});
                ok = ok && crc_good(t, s[0], pass) == (st == 0);
            }
            ok = ok && t.alternatives_at(s[0].data_offset) == 3 &&
                 t.alternatives_at(s[0].data_offset + 257) == 3 &&
                 t.alternatives_at(s[0].data_offset - 1) == 0 && holds(s[1], 7) && r.notes.empty();
        }
        check("F7M-EDS-03", "three copies: passes 0 to 3 give copies 1 2 3 1, each with its CRC "
              "(EDSKX)", ok && got == "11 22 33 11 11 22 33 11 ", got);
    }
    {
        make_disk::Sector cut = spec(1, 2, 0x5A, 0x20), padded = spec(3, 2, 0x6B);
        cut.data.resize(100);
        padded.data.resize(100);
        const ReadResult r = read(make_disk::edsk(1, 1, {of({cut, spec(2, 1, 7), padded})}));
        const auto s = sectors(r);
        bool ok = s.size() == 3 && r.notes.size() == 1 && r.notes[0].what == ImageNote::SectorTruncated &&
                  r.notes[0].sector == 3;
        if (ok) {
            // Cut: after 100 bytes the gap, and the next sector's ID 82 + 12 on.
            ok = !s[0].data_crc_ok && s[0].data[99] == 0x5A && s[0].data[100] == 0x4E &&
                 s[1].id_offset == s[0].data_offset + 100 + 0x52 + 12 && holds(s[1], 7) &&
                 s[2].data_crc_ok && s[2].data[99] == 0x6B && s[2].data[100] == 0xE5 &&
                 s[2].data[511] == 0xE5;
        }
        check("F7M-EDS-04", "less data than the size: with DD the track goes on after it; without, "
              "filler, a good CRC and a note (EDSKX)", ok, std::to_string(r.notes.size()));
    }
    {
        make_disk::Sector gap = spec(1, 1, 0x5A);
        std::uint16_t crc = upd765::detail::crc_byte(upd765::detail::crc_sync(true), 0xFB);
        for (const std::uint8_t b : gap.data)
            crc = upd765::detail::crc_byte(crc, b);
        gap.data.push_back(static_cast<std::uint8_t>(crc >> 8));
        gap.data.push_back(static_cast<std::uint8_t>(crc));
        gap.data.insert(gap.data.end(), 40, 0xB7);
        const ReadResult r = read(make_disk::edsk(1, 1, {of({gap, spec(2, 1, 7)})}));
        const auto s = sectors(r);
        bool ok = s.size() == 2 && r.notes.empty() && holds(s[0], 0x5A) && holds(s[1], 7);
        if (ok) {
            const Track& t = *r.disk->track(0, 0);
            const std::uint32_t at = s[0].data_offset;
            ok = t.at(at + 258).value == 0xB7 && t.at(at + 297).value == 0xB7 &&
                 t.at(at + 298).value == 0x4E && s[1].id_offset == at + 298 + (0x52 - 40) + 12 &&
                 varying_bytes(t) == 0;
        }
        check("F7M-EDS-05", "more than the size, no multiple: CRC and GAP3 as stored, then the rest "
              "of the gap (EDSKX)", ok);
    }
    {
        const make_disk::Track two = of({spec(1, 2, 0x11), spec(2, 2, 0x22)});
        const Bytes file = make_disk::with_offsets(make_disk::edsk(2, 1, {two, two}),
                                                   {{6250, 200, 3000}, {6400, 20, 700}});
        const ReadResult r = read(file);
        const auto a = sectors(r, 0), b = sectors(r, 1);
        const bool ok = a.size() == 2 && b.size() == 2 && r.notes.empty() &&
                        r.disk->track(0, 0)->size() == 6250 && r.disk->track(1, 0)->size() == 6400 &&
                        a[0].id_offset == 200 && a[1].id_offset == 3000 && b[0].id_offset == 20 &&
                        b[1].id_offset == 700 && holds(a[0], 0x11) && holds(a[1], 0x22) &&
                        holds(b[0], 0x11) && holds(b[1], 0x22);
        check("F7M-EDS-06", "Offset-Info: the IDs at their places, the track its length (EDSKX)",
              ok, std::to_string(a.size()) + " " + std::to_string(r.notes.size()));
    }
    {
        make_disk::Track t = make_disk::uniform(0, 0, 32, 0);
        const ReadResult r = read(make_disk::edsk(1, 1, {t}));
        const auto s = sectors(r);
        bool ok = s.size() == 32 && r.notes.empty();
        for (unsigned i = 0; ok && i < 32; ++i)
            ok = holds(s[i], static_cast<std::uint8_t>(i + 1));
        check("F7M-EDS-07", "32 sectors of 128: the data follows a 512-byte header (EDSKX)", ok,
              std::to_string(s.size()));
    }
    {
        const ReadResult r = read(make_disk::edsk(1, 1, {operasoft()}));
        const auto s = sectors(r);
        bool ok = s.size() == 9 && noted(r, ImageNote::SectorOverflow) &&
                  r.disk->track(0, 0)->size() == 6500;
        for (unsigned i = 0; ok && i < 8; ++i)
            ok = holds(s[i], static_cast<std::uint8_t>(0x40 + i)) &&
                 s[i].id_offset == (i ? s[i - 1].data_offset + 256 + 2 + 0x52 + 12 : 158);
        ok = ok && s[8].id.n == 8 && !s[8].data_crc_ok && s[8].data[2000] == 0x99;
        check("F7M-EDS-08", "OperaSoft's 32K sector: cut at the end of the longest track, the others "
              "whole with their gaps (SAM)", ok, std::to_string(s.size()));
    }
    {
        make_disk::Sector big = spec(1, 6, 0x66, 0x20);
        big.data.assign(6305, 0x66);
        big.data[6304] = 0x67;
        const ReadResult r = read(make_disk::edsk(1, 1, {of({big})}));
        const auto s = sectors(r);
        const bool ok = s.size() == 1 && r.notes.empty() && r.disk->track(0, 0)->size() >= 6305 &&
                        r.disk->track(0, 0)->size() <= 6500 && s[0].data.size() > 6305 &&
                        s[0].data[0] == 0x66 && s[0].data[6304] == 0x67 && !s[0].data_crc_ok;
        check("F7M-EDS-09", "one 8K sector with 6305 bytes stored: a track long enough for them "
              "(SAM)", ok, r.disk ? std::to_string(r.disk->track(0, 0)->size()) : "no disk");
    }
    {
        const Bytes file = make_disk::edsk(1, 1, {speedlock()});
        const ReadResult off = read(file);
        upd765::ReadOptions options;
        options.speedlock_weak = true;
        const ReadResult on = upd765::read_dsk(file.data(), file.size(), options);
        const auto s = sectors(on);
        bool ok = off.disk && s.size() == 9 && varying_bytes(*off.disk->track(0, 0)) == 0 &&
                  off.notes.size() == 1 && off.notes[0].what == ImageNote::SingleWeakCopy &&
                  off.notes[0].sector == 2 && on.notes.size() == 1 &&
                  on.notes[0].what == ImageNote::WeakBytesAssumed && on.notes[0].sector == 2;
        if (ok) {
            const Track& t = *on.disk->track(0, 0);
            const std::uint32_t at = s[1].data_offset;
            ok = varying_bytes(t) == 176 && t.alternatives_at(at + 336) == 256 &&
                 t.alternatives_at(at + 511) == 256 && t.alternatives_at(at + 335) == 0 &&
                 t.alternatives_at(at + 512) == 0 && s[1].weak && !s[0].weak && !s[2].weak;
        }
        check("F7M-EDS-11", "the Speedlock layout with one copy: bytes 336 to 511 weak, only with "
              "the option (SAM)", ok);
    }
    {
        // What differs from that layout in one respect is left alone.
        std::vector<std::pair<const char*, Bytes>> cases;
        const auto one = [&cases](const char* name, const make_disk::Track& t) {
            cases.push_back({name, make_disk::edsk(1, 1, {t})});
        };
        make_disk::Track t = speedlock();
        cases.push_back({"cyl1", make_disk::edsk(2, 1, {make_disk::uniform(0, 0), t})});
        cases.push_back({"side1", make_disk::edsk(1, 2, {make_disk::uniform(0, 0), t})});
        t.sectors.pop_back();
        one("8", t);
        t = speedlock();
        t.sectors.push_back(spec(10, 2, 1));
        t.gap3 = 4;
        one("10", t);
        t = speedlock();
        t.sectors[8] = spec(9, 1, 1);
        one("n", t);
        t = speedlock();
        t.sectors[1].r = 3;
        one("r", t);
        t = speedlock();
        t.sectors[1].st1 = t.sectors[1].st2 = 0;
        one("clean", t);
        t = speedlock();
        t.sectors[1].st2 = 0;
        one("id-crc", t);
        t = speedlock();
        std::swap(t.sectors[1], t.sectors[2]);
        one("order", t);
        t = speedlock();
        t.sectors[1].data.resize(100);
        one("short", t);
        t = speedlock();
        t.mode = 1;
        one("fm", t);
        t = speedlock();
        t.sectors[3].st1 = t.sectors[3].st2 = 0x20;
        one("two", t);
        t = speedlock();
        for (make_disk::Sector& s : t.sectors)
            s.st1 = s.st2 = 0x20;
        one("all", t);
        t = speedlock();
        t.sectors[1].data.resize(1024, 0x5A);
        one("copies", t);
        one("plain", make_disk::uniform(0, 0));
        upd765::ReadOptions options;
        options.speedlock_weak = true;
        std::string bad;
        for (const auto& [name, file] : cases) {
            const ReadResult r = upd765::read_dsk(file.data(), file.size(), options);
            bool weak = !r.disk || noted(r, ImageNote::WeakBytesAssumed);
            for (unsigned c = 0; r.disk && c < r.disk->cylinders(); ++c)
                for (unsigned h = 0; h < r.disk->heads(); ++h) {
                    const Track& track = *r.disk->track(c, h);
                    for (std::uint32_t i = 0; i < track.size(); ++i)
                        weak = weak || track.alternatives_at(i) == 256;
                }
            if (weak)
                bad += std::string(name) + " ";
        }
        check("F7M-EDS-13", "a near miss of the Speedlock layout gets no weak bytes", bad.empty(),
              bad);
    }
    {
        upd765::ReadOptions options;
        options.speedlock_weak = true;
        const Bytes file = make_disk::edsk(1, 1, {speedlock()});
        ReadResult r = upd765::read_dsk(file.data(), file.size(), options);
        const auto s = sectors(r);
        std::uint32_t changed = 0;
        bool same = s.size() == 9;
        if (same) {
            const Track& t = *r.disk->track(0, 0);
            for (std::uint32_t i = 336; i < 512; ++i) {
                const std::uint32_t at = s[1].data_offset + i;
                same = same && t.value_for_read(at, 5) == t.value_for_read(at, 5);
                changed += t.value_for_read(at, 5) != t.value_for_read(at, 6);
            }
        }
        check("F7M-TRK-02", "weak bytes: the same pass gives the same values, another pass others",
              same && changed > 150, std::to_string(changed));

        bool ok = s.size() == 9;
        if (ok) {
            Track& t = r.disk->edit(0, 0);
            const std::uint32_t at = s[1].data_offset + 400;
            t.put(at, 0x42, 0);
            for (std::uint32_t pass = 0; pass < 8; ++pass)
                ok = ok && t.value_for_read(at, pass) == 0x42;
            ok = ok && t.alternatives_at(at) == 0 && !(t.at(at).flags & upd765::kWeak) &&
                 varying_bytes(t) == 0;
        }
        check("F7M-TRK-03", "a byte written on a weak one is plain, and the field varies no more", ok);
    }
    {
        const Bytes file = make_disk::edsk(1, 1, {of({three_copies(0x20), spec(3, 1, 7)})});
        const ReadResult r = read(file);
        check("F7M-RND-03", "copies: read and written, equal",
              r.disk && same(file, upd765::write_dsk(*r.disk, Format::Edsk)) &&
                  same(file, upd765::write_dsk(*r.disk)));
    }
    {
        make_disk::Sector cut = spec(1, 2, 0x5A, 0x20), gap = spec(2, 1, 0x6B);
        cut.data.resize(100);
        gap.data.insert(gap.data.end(), 30, 0x4E);
        make_disk::Track last = operasoft();
        last.cylinder = 1;
        const Bytes file = make_disk::edsk(2, 1, {of({cut, gap, spec(3, 1, 7, 0x20)}), last});
        const ReadResult r = read(file);
        check("F7M-RND-04", "short, long and error sectors and the 32K one: equal",
              r.disk && same(file, upd765::write_dsk(*r.disk, Format::Edsk)));
    }
    {
        make_disk::Track none;
        none.formatted = false;
        const make_disk::Track two = of({spec(1, 2, 0x11), spec(2, 2, 0x22)});
        const Bytes file = make_disk::with_offsets(
            make_disk::edsk(3, 1, {two, none, two}), {{6300, 200, 3000}, {6250, 500, 400}});
        const ReadResult r = read(file);
        const bool ok = r.disk && same(file, upd765::write_dsk(*r.disk, Format::Edsk)) &&
                        same(file, upd765::write_dsk(*r.disk)) &&
                        upd765::write_dsk(*r.disk, Format::Dsk).error == ImageError::BadGeometry;
        // Tracks a DSK could hold but for the positions.
        const Bytes plain = make_disk::with_offsets(
            make_disk::edsk(1, 1, {make_disk::uniform(0, 0)}),
            {{6250, 200, 850, 1500, 2150, 2800, 3450, 4100, 4750, 5400}});
        const ReadResult p = read(plain);
        const bool kept = p.disk &&
                          upd765::write_dsk(*p.disk, Format::Dsk).error == ImageError::BadGeometry &&
                          same(plain, upd765::write_dsk(*p.disk));
        check("F7M-RND-05", "Offset-Info, one entry of it unusable: equal; a DSK cannot hold it",
              ok && kept);
    }
    {
        // Sector 1 written on a protected track: the others stay as they were.
        make_disk::Sector cut = spec(3, 2, 0x5A, 0x20);
        cut.data.resize(100);
        make_disk::Sector gap = spec(5, 1, 0x6B);
        gap.data.insert(gap.data.end(), 30, 0x4E);
        const make_disk::Track t = of({spec(1, 1, 1), three_copies(0x20), cut, spec(4, 1, 4), gap});
        const Bytes file = make_disk::with_offsets(make_disk::edsk(1, 1, {t}),
                                                   {{6250, 200, 900, 1700, 2100, 2700}});
        ReadResult r = read(file);
        const auto write = [&r](unsigned which, std::uint8_t v) {
            Track& track = r.disk->edit(0, 0);
            const Sector s = track.sectors()[which];
            std::uint16_t crc = upd765::detail::crc_byte(upd765::detail::crc_sync(true), 0xFB);
            for (std::uint32_t i = 0; i < s.data.size(); ++i) {
                track.put(s.data_offset + i, v, 0);
                crc = upd765::detail::crc_byte(crc, v);
            }
            track.put(s.data_offset + 256, static_cast<std::uint8_t>(crc >> 8), 0);
            track.put(s.data_offset + 257, static_cast<std::uint8_t>(crc), 0);
        };
        Bytes first, second, want = recreated(file);
        if (r.disk && r.disk->track(0, 0)->sectors().size() == 5) {
            write(0, 0x99);
            first = upd765::write_dsk(*r.disk, Format::Edsk).bytes;
            std::memset(want.data() + 0x200, 0x99, 256);
        }
        check("F7M-RND-10", "a write beside copies, a short and a long sector and offsets: only the "
              "written sector's data changes", !first.empty() && first == want,
              std::to_string(first.size()) + " " + std::to_string(want.size()));
        Bytes after;
        ReadResult back;
        if (!first.empty()) {
            write(1, 0x44);  // the copies' own sector
            write(4, 0x45);  // the one with GAP3 stored
            after = upd765::write_dsk(*r.disk, Format::Edsk).bytes;
            back = read(after);
        }
        const auto s = sectors(back);
        bool ok = s.size() == 5 && holds(s[1], 0x44) && !s[1].weak && holds(s[4], 0x45) &&
                  holds(s[0], 0x99) && s[3].id_offset == 2100 && s[2].data[99] == 0x5A;
        if (ok) {
            const Track& track = *back.disk->track(0, 0);
            ok = track.at(s[4].data_offset + 258).value == 0x4E && varying_bytes(track) == 0 &&
                 after[0x100 + 0x18 + 8 * 4 + 6] == 0x1E && after[0x100 + 0x18 + 8 * 4 + 7] == 1 &&
                 after[0x100 + 0x18 + 8 * 1 + 6] == 0 && after[0x100 + 0x18 + 8 * 1 + 7] == 1;
        }
        check("F7M-RND-11", "the copies' sector written: one copy of the new data; stored GAP3 and "
              "positions stay", ok, std::to_string(s.size()));
    }
    {
        // Every byte of a track moved 10 on: its entry gives the new places.
        const Bytes file = make_disk::with_offsets(
            make_disk::edsk(1, 1, {of({spec(1, 2, 0x11), spec(2, 2, 0x22)})}), {{6250, 200, 900}});
        ReadResult r = read(file);
        Bytes out;
        if (r.disk) {
            Track& track = r.disk->edit(0, 0);
            std::vector<upd765::TrackByte> was;
            for (std::uint32_t i = 0; i < track.size(); ++i)
                was.push_back(track.at(i));
            for (std::uint32_t i = 0; i < track.size(); ++i)
                track.put(i + 10, was[i].value, was[i].flags);
            out = upd765::write_dsk(*r.disk, Format::Edsk).bytes;
        }
        const Bytes entry{0x6A, 0x18, 210, 0, 0x8E, 0x03};  // 6250, 210, 910
        check("F7M-RND-13", "a track whose sectors moved: the Offset-Info entry gives the new places",
              out.size() > 6 && Bytes(out.end() - 6, out.end()) == entry, std::to_string(out.size()));
    }
    {
        // The next ID stands inside an error sector's data: writing the data
        // behind that ID is not a write to the sector before it.
        const Bytes file = make_disk::with_offsets(
            make_disk::edsk(1, 1, {of({spec(1, 2, 0x11, 0x20), spec(2, 2, 0x22)})}),
            {{6250, 200, 500}});
        ReadResult r = read(file);
        Bytes out, want = recreated(file);
        if (r.disk && r.disk->track(0, 0)->sectors().size() == 2) {
            Track& track = r.disk->edit(0, 0);
            const Sector s = track.sectors()[1];
            std::uint16_t crc = upd765::detail::crc_byte(upd765::detail::crc_sync(true), 0xFB);
            for (std::uint32_t i = 0; i < 512; ++i) {
                track.put(s.data_offset + i, 0x44, 0);
                crc = upd765::detail::crc_byte(crc, 0x44);
            }
            track.put(s.data_offset + 512, static_cast<std::uint8_t>(crc >> 8), 0);
            track.put(s.data_offset + 513, static_cast<std::uint8_t>(crc), 0);
            out = upd765::write_dsk(*r.disk, Format::Edsk).bytes;
            std::memset(want.data() + 0x400, 0x44, 512);
        }
        check("F7M-RND-14", "a write behind an ID that stands in another sector's data leaves that one",
              !out.empty() && out == want, std::to_string(out.size()));
    }
    {
        // A sector the track had no room for stays in the file of a written track.
        make_disk::Track t = make_disk::uniform(0, 0, 8);
        for (int i = 0; i < 7; ++i)
            t.sectors.push_back(spec(static_cast<std::uint8_t>(9 + i), 0, 3, 0x20));
        for (int i = 0; i < 13; ++i) {
            make_disk::Sector s = spec(static_cast<std::uint8_t>(16 + i), 2, 0, 0x01);
            s.data.clear();
            t.sectors.push_back(s);
        }
        ReadResult r = read(make_disk::edsk(1, 1, {t}));
        ReadResult back;
        std::size_t on_track = 0;
        if (r.disk) {
            on_track = sectors(r).size();
            Track& track = r.disk->edit(0, 0);
            const Sector s = track.sectors()[0];
            track.put(s.data_offset, 1, 0);
            const Bytes w = upd765::write_dsk(*r.disk, Format::Edsk).bytes;
            back = read(w);
        }
        check("F7M-RND-12", "a written track keeps the sectors that never fitted on it",
              on_track && on_track < 28 && back.disk && sectors(back).size() == on_track &&
                  back.notes.size() == r.notes.size() && noted(back, ImageNote::SectorOverflow),
              std::to_string(on_track));
    }
}

// The data byte k of a sector's field in FM or MFM, as one read sees it.
std::uint8_t seen(const Track& t, const Sector& s, std::uint32_t k, std::uint32_t pass,
                  std::uint32_t unit = 1)
{
    return t.value_for_read((s.data_offset + k * unit) % t.size(), pass);
}

void layout_rows()
{
    {
        // 562 bytes from one ID mark to the next hold a sector of 512 and its
        // CRC, running into the next one's sync; 561 do not.
        const make_disk::Track two = of({spec(1, 2, 0x11), spec(2, 2, 0x22)});
        const ReadResult in = read(make_disk::with_offsets(make_disk::edsk(1, 1, {two}),
                                                           {{6250, 200, 762}}));
        const ReadResult out = read(make_disk::with_offsets(make_disk::edsk(1, 1, {two}),
                                                            {{6250, 200, 761}}));
        const auto s = sectors(in);
        const bool ok = in.notes.empty() && s.size() == 2 && holds(s[0], 0x11) &&
                        holds(s[1], 0x22) && s[1].id_offset == 762 &&
                        noted(out, ImageNote::OffsetsIgnored);
        check("F7M-EDS-14", "a good sector may run into the next one's sync, its CRC kept", ok,
              std::to_string(s.size()));
    }
    {
        // An error sector with 300 bytes to the next ID, which is one of 128:
        // behind that one lies gap, not the rest of the first one's data.
        const make_disk::Track t = of({spec(1, 2, 0x5A, 0x20), spec(2, 0, 0x22)});
        const ReadResult r =
            read(make_disk::with_offsets(make_disk::edsk(1, 1, {t}), {{6250, 200, 500}}));
        const auto s = sectors(r);
        const bool ok = !noted(r, ImageNote::OffsetsIgnored) && s.size() == 2 && holds(s[1], 0x22) &&
                        s[0].data.size() == 512 && s[0].data[239] == 0x5A && s[0].data[240] == 0 && s[0].data[252] == 0xA1 &&
                        s[0].data[440] == 0x4E;
        check("F7M-EDS-15", "a sector longer than the way to the next one is cut there", ok,
              s.size() == 2 ? hex(Bytes{s[0].data[240], s[0].data[440]}) : "");
    }
    {
        make_disk::Sector a = spec(1, 8, 0x11, 0x20), b = spec(2, 8, 0x22, 0x20);
        a.data.assign(6500, 0x11);
        b.data.assign(6500, 0x22);
        const ReadResult r = read(make_disk::edsk(1, 1, {of({a, b})}));
        const auto s = sectors(r);
        const bool ok = s.size() == 2 && noted(r, ImageNote::SectorOverflow) &&
                        r.disk->track(0, 0)->size() == 6500 && s[0].data[5000] == 0x11 &&
                        s[1].id.r == 2;
        check("F7M-EDS-16", "two sectors no track can hold: one is cut, both IDs are there", ok,
              std::to_string(s.size()));
    }
    {
        make_disk::Track t = of({spec(1, 0, 0x11), spec(2, 0, 0x22, 0x20)});
        t.mode = 1;
        t.sectors[1].data.resize(128);
        t.sectors[1].data.resize(256, 0x33);  // two copies
        const Bytes file = make_disk::with_offsets(make_disk::edsk(1, 1, {t}), {{3125, 200, 900}});
        ReadResult r = read(file);
        const auto s = sectors(r);
        bool ok = r.notes.empty() && s.size() == 2 && s[0].id_offset == 400 &&
                  s[1].id_offset == 1800 && holds(s[0], 0x11) &&
                  same(file, upd765::write_dsk(*r.disk, Format::Edsk));
        if (ok) {
            const Track& a = *r.disk->track(0, 0);
            ok = seen(a, s[1], 100, 0, 2) == 0x22 && seen(a, s[1], 100, 1, 2) == 0x33 &&
                 a.alternatives_at(s[1].data_offset + 200) == 2;
        }
        check("F7M-EDS-17", "FM: Offset-Info places the IDs, and copies are read in turn", ok,
              std::to_string(s.size()));

        Bytes out;
        if (ok) {
            Track& w = r.disk->edit(0, 0);
            w.put(s[0].data_offset, 0x12, upd765::kFm);
            out = upd765::write_dsk(*r.disk, Format::Edsk).bytes;
        }
        const Bytes entry{0x35, 0x0C, 200, 0, 0x84, 0x03};  // 3125, 200, 900
        check("F7M-RND-19", "FM, a written track: the Offset-Info entry is in bytes",
              out.size() > 6 && Bytes(out.end() - 6, out.end()) == entry, std::to_string(out.size()));
    }
    {
        // The data field of the last sector crosses the index hole.
        const Bytes file = make_disk::with_offsets(
            make_disk::edsk(1, 1, {of({spec(1, 1, 1), three_copies(0x20)})}), {{6250, 500, 6100}});
        const ReadResult r = read(file);
        const auto s = sectors(r);
        bool ok = r.notes.empty() && s.size() == 2 && s[1].id_offset == 6100;
        std::string got;
        if (ok) {
            const Track& t = *r.disk->track(0, 0);
            for (std::uint32_t pass = 0; pass < 3; ++pass)
                got += hex(Bytes{seen(t, s[1], 50, pass), seen(t, s[1], 200, pass)});
            ok = s[1].data_offset + 200 > t.size() &&
                 t.alternatives_at((s[1].data_offset + 200) % t.size()) == 3;
        }
        check("F7M-EDS-18", "copies in a field that crosses the index hole",
              ok && got == "11 11 22 22 33 33 ", got);
    }
    {
        make_disk::Sector cut = spec(1, 2, 0x5A);
        cut.st1 = 0x20;  // DE without DD: the ID's CRC
        cut.data.resize(100);
        const ReadResult r = read(make_disk::edsk(1, 1, {of({cut})}));
        const auto s = sectors(r);
        const bool ok = s.size() == 1 && !s[0].id_crc_ok && s[0].data_crc_ok &&
                        s[0].data[99] == 0x5A && s[0].data[100] == 0xE5 && s[0].data[511] == 0xE5;
        check("F7M-EDS-19", "DE without DD on a short sector: filled up, not run on", ok);
    }
    {
        const ReadResult r = read(make_disk::edsk(1, 1, {speedlock()}));
        upd765::ReadOptions options;
        options.speedlock_weak = true;
        const Bytes file = make_disk::edsk(1, 1, {speedlock()});
        const ReadResult w = upd765::read_dsk(file.data(), file.size(), options);
        const auto s = sectors(w);
        unsigned differ[3] = {};
        if (s.size() == 9)
            for (std::uint32_t k = 336; k < 512; ++k) {
                const Track& t = *w.disk->track(0, 0);
                differ[0] += seen(t, s[1], k, 0) != seen(t, s[1], k, 1);
                differ[1] += seen(t, s[1], k, 0) != seen(t, s[1], k, 2);
                differ[2] += seen(t, s[1], k, 1) != seen(t, s[1], k, 2);
            }
        check("F7M-TRK-05", "weak bytes: the first three passes all differ",
              differ[0] > 150 && differ[1] > 150 && differ[2] > 150,
              std::to_string(differ[0]) + " " + std::to_string(differ[1]) + " " +
                  std::to_string(differ[2]));
    }
    {
        // A region's stride patched below its count: reading would pass the copies.
        const ReadResult r = read(make_disk::edsk(1, 1, {of({three_copies(0x20)})}));
        Bytes state = r.disk ? r.disk->save_state() : Bytes{};
        // count 258, unit 1, stride 258, length 774
        const Bytes region{2, 1, 0, 0, 1, 2, 1, 0, 0, 6, 3, 0, 0};
        const auto at = std::search(state.begin(), state.end(), region.begin(), region.end());
        bool ok = at != state.end() && Disk::load_state(state.data(), state.size()).has_value();
        if (ok) {
            at[5] = 129;
            at[6] = 0;
            ok = !Disk::load_state(state.data(), state.size());
        }
        check("F7M-ST-06", "copies closer together than a copy is long: nullopt", ok);
    }
    {
        // An error sector with 700 bytes stored and 540 to the next ID's sync.
        make_disk::Sector wide = spec(1, 2, 0x5A, 0x20);
        wide.data.resize(700, 0x4E);
        const Bytes file = make_disk::with_offsets(
            make_disk::edsk(1, 1, {of({wide, spec(2, 2, 0x22)})}), {{6250, 200, 800}});
        ReadResult r = read(file);
        Bytes out;
        if (r.notes.empty() && sectors(r).size() == 2) {
            Track& track = r.disk->edit(0, 0);
            const Sector s = track.sectors()[0];
            std::uint16_t crc = upd765::detail::crc_byte(upd765::detail::crc_sync(true), 0xFB);
            for (std::uint32_t i = 0; i < 512; ++i) {
                track.put(s.data_offset + i, 0x44, 0);
                crc = upd765::detail::crc_byte(crc, 0x44);
            }
            track.put(s.data_offset + 512, static_cast<std::uint8_t>(crc >> 8), 0);
            track.put(s.data_offset + 513, static_cast<std::uint8_t>(crc), 0);
            out = upd765::write_dsk(*r.disk, Format::Edsk).bytes;
        }
        const ReadResult back = read(out);
        const auto s = sectors(back);
        check("F7M-RND-15", "stored gap bytes end where the next sector starts",
              back.notes.empty() && s.size() == 2 && holds(s[0], 0x44) && holds(s[1], 0x22) &&
                  out[0x100 + 0x18 + 6] == 0x1C && out[0x100 + 0x18 + 7] == 2,  // 540
              std::to_string(out.size()));
    }
    {
        // Exactly the CRC stored, and not the computed one.
        make_disk::Sector odd = spec(1, 2, 0x5A, 0x20);
        odd.data.push_back(0x12);
        odd.data.push_back(0x34);
        ReadResult r = read(make_disk::edsk(1, 1, {of({odd})}));
        Bytes out;
        if (sectors(r).size() == 1) {
            Track& track = r.disk->edit(0, 0);
            track.put(track.sectors()[0].data_offset, 0x44, 0);
            out = upd765::write_dsk(*r.disk, Format::Edsk).bytes;
        }
        check("F7M-RND-16", "a stored CRC stays in the file when its sector is written",
              out.size() > 0x200 + 513 && out[0x100 + 0x18 + 6] == 2 &&
                  out[0x100 + 0x18 + 7] == 2 && out[0x200] == 0x44 && out[0x200 + 512] == 0x12 &&
                  out[0x200 + 513] == 0x34,
              std::to_string(out.size()));
    }
    {
        // A DSK: slots of 512, sectors of 256, 512 and, with DD, 1024.
        const make_disk::Track t =
            of({spec(1, 1, 0x11), spec(2, 2, 0x22), spec(3, 3, 0x33, 0x20)});
        make_disk::Track cut = t;
        cut.sectors[0].data.resize(512, 0);
        cut.sectors[2].data.resize(512);
        const ReadResult r = read(make_disk::dsk(1, 1, {cut}));
        Bytes out;
        if (r.disk)
            out = upd765::write_dsk(*r.disk, Format::Edsk).bytes;
        const ReadResult back = read(out);
        bool ok = r.disk && back.disk;
        if (ok) {
            const Track &a = *r.disk->track(0, 0), &b = *back.disk->track(0, 0);
            ok = a.size() == b.size() && varying_bytes(b) == 0;
            for (std::uint32_t i = 0; ok && i < a.size(); ++i)
                ok = a.at(i).value == b.at(i).value;
        }
        check("F7M-RND-17", "a DSK saved as an EDSK: the same track, no sector read as copies", ok);
    }
    {
        // Two copies of 256 bytes fill the slot of a track whose N is 2.
        make_disk::Sector two = spec(1, 1, 0x11, 0x20);
        two.data.resize(512, 0x22);
        const ReadResult r = read(make_disk::edsk(1, 1, {of({two, spec(2, 2, 0x33)})}));
        ReadResult back;
        if (r.disk) {
            const upd765::WriteResult w = upd765::write_dsk(*r.disk);
            back = read(w.bytes);
        }
        const auto s = sectors(back);
        check("F7M-RND-18", "Smallest writes an EDSK when a DSK would drop copies",
              back.disk && back.disk->source_format() == Format::Edsk && s.size() == 2 &&
                  back.disk->track(0, 0)->alternatives_at(s[0].data_offset) == 2);
    }
}

// Are the 12 bytes before position `at` zeros, a sync?
bool sync_before(const Track& t, std::uint32_t at)
{
    for (std::uint32_t k = 1; k <= 12; ++k)
        if (t.at((at + t.size() - k) % t.size()).value != 0)
            return false;
    return true;
}

void overlap_rows()
{
    // Two sectors of 512, `first` with 900 bytes stored or both, at these places.
    const auto two = [](std::uint16_t a, std::uint16_t b, std::size_t one, std::size_t other,
                        std::uint8_t st) {
        make_disk::Sector x = spec(1, 2, 0x11, st), y = spec(2, 2, 0x22, st);
        x.data.resize(one, 0x4E);
        y.data.resize(other, 0x4E);
        return read(make_disk::with_offsets(make_disk::edsk(1, 1, {of({x, y})}), {{6250, a, b}}));
    };
    const auto synced = [](const ReadResult& r, unsigned which) {
        const auto s = sectors(r);
        return s.size() == 2 && !noted(r, ImageNote::OffsetsIgnored) &&
               sync_before(*r.disk->track(0, 0), s[which].id_offset);
    };
    check("F7M-EDS-20", "stored gap bytes past the CRC give way to the next sector's sync",
          synced(two(300, 1250, 900, 512, 0x20), 1));
    check("F7M-EDS-21", "the last sector leaves the first one's sync, cut short or not",
          synced(two(300, 5900, 900, 900, 0x20), 0) && synced(two(400, 6100, 512, 512, 0x20), 0));
    const ReadResult r = two(400, 6088, 512, 512, 0);
    const auto s = sectors(r);
    check("F7M-EDS-22", "the last sector keeps its CRC where it runs into the first one's sync",
          r.notes.empty() && s.size() == 2 && holds(s[1], 0x22) && holds(s[0], 0x11));

    // 600 bytes stored for the last one, with room to spare.
    make_disk::Sector x = spec(1, 2, 0x11), y = spec(2, 2, 0x22, 0x20);
    y.data.resize(600, 0xB7);
    const ReadResult g =
        read(make_disk::with_offsets(make_disk::edsk(1, 1, {of({x, y})}), {{6250, 200, 900}}));
    const auto k = sectors(g);
    check("F7M-EDS-23", "the last sector's stored gap bytes are on the track",
          k.size() == 2 && g.disk->track(0, 0)->at(k[1].data_offset + 599).value == 0xB7);
}

void offset_hostile_rows()
{
    const make_disk::Track two = of({spec(1, 2, 0x11), spec(2, 2, 0x22)});
    const Bytes plain = make_disk::edsk(1, 1, {two});
    const auto list_placed = [](const ReadResult& r) {
        const auto s = sectors(r);
        return s.size() == 2 && holds(s[0], 0x11) && holds(s[1], 0x22) && s[0].id_offset == 158 &&
               noted(r, ImageNote::OffsetsIgnored);
    };
    {
        // Repeated, past the track, descending, too close; the length too
        // short and too long.
        const std::vector<std::vector<std::uint16_t>> entries = {
            {6250, 200, 200},   {6250, 200, 6250}, {6250, 200, 65535}, {6250, 3000, 200},
            {6250, 200, 210},   {5999, 200, 3000}, {6501, 200, 3000},  {0, 200, 3000},
            {65535, 200, 3000}, {6250, 200, 700}};
        std::string bad;
        for (std::size_t i = 0; i < entries.size(); ++i)
            if (!list_placed(read(make_disk::with_offsets(plain, {entries[i]}))))
                bad += std::to_string(i) + " ";
        // A block cut short, and one after a damaged track header.
        Bytes cut = make_disk::with_offsets(plain, {{6250, 200, 3000}});
        cut.resize(cut.size() - 1);
        const ReadResult r = read(cut);
        if (!list_placed(r) || !noted(r, ImageNote::TrailingData))
            bad += "cut ";
        Bytes damaged = make_disk::with_offsets(make_disk::edsk(2, 1, {two, two}),
                                                {{6250, 200, 3000}, {6250, 200, 3000}});
        damaged[0x100] = 'X';
        const ReadResult d = read(damaged);
        if (!d.disk || !noted(d, ImageNote::OffsetsIgnored) || sectors(d, 1).size() != 2 ||
            sectors(d, 1)[0].id_offset != 158)
            bad += "header ";
        check("F7M-HOS-05", "positions repeated, past the track, descending, or a cut block: ignored, "
              "the list order used", bad.empty(), bad);
    }
    {
        make_disk::Track zero = make_disk::uniform(0, 0, 30, 0);
        const ReadResult r = read(make_disk::with_offsets(
            make_disk::edsk(1, 1, {zero}), {std::vector<std::uint16_t>(31, 0xFFFF)}));
        make_disk::Track none = make_disk::uniform(0, 0, 0);
        const ReadResult e = read(make_disk::with_offsets(make_disk::edsk(1, 1, {none}), {{6250}}));
        make_disk::Sector many = spec(1, 0, 0, 0x20);
        many.data.assign(0xFE00, 0x3C);  // 508 copies of 128 bytes
        const Bytes file = make_disk::edsk(1, 1, {of({many})});
        ReadResult m;
        const std::size_t peak = read_peak(file, &m);
        check("F7M-HOS-09", "every position past the end, no sector at all, 508 copies: bounded",
              r.disk && noted(r, ImageNote::OffsetsIgnored) && e.disk && m.disk &&
                  peak < bound(file) && sectors(m).size() == 1 &&
                  m.disk->track(0, 0)->alternatives_at(sectors(m)[0].data_offset) == 508 &&
                  same(file, upd765::write_dsk(*m.disk, Format::Edsk)),
              std::to_string(peak));
    }
    {
        std::uint32_t seed = 7;
        const auto next = [&seed] {
            seed = seed * 1103515245u + 12345u;
            return seed >> 16;
        };
        make_disk::Sector cut = spec(3, 2, 0x5A, 0x20);
        cut.data.resize(100);
        const Bytes bases[] = {
            make_disk::with_offsets(
                make_disk::edsk(1, 1, {of({spec(1, 1, 1), three_copies(0x20), cut})}),
                {{6250, 200, 900, 1700}}),
            make_disk::edsk(1, 1, {speedlock()}), make_disk::edsk(1, 1, {operasoft()})};
        upd765::ReadOptions options;
        options.speedlock_weak = true;
        std::string bad;
        std::size_t disks = 0;
        for (int i = 0; i < 20000; ++i) {
            Bytes copy = bases[next() % 3];
            const unsigned changes = 1 + next() % 4;
            for (unsigned k = 0; k < changes; ++k) {
                const std::size_t at = (next() % 4) ? 0x100 + next() % 0x60
                                       : (next() % 2) ? copy.size() - 1 - next() % 40
                                                      : next() % copy.size();
                if (at >= 10 && at < copy.size())
                    copy[at] = static_cast<std::uint8_t>(next());
            }
            ReadResult r = upd765::read_dsk(copy.data(), copy.size(), options);
            if (!r.disk)
                continue;
            ++disks;
            const Track* t = r.disk->track(0, 0);
            unsigned sum = 0;
            for (std::uint32_t k = 0; t && k < t->size(); ++k)
                sum += t->value_for_read(k, next());
            (void)sum;
            if (i % 10)
                continue;
            if (!keeps(*r.disk))
                bad = "state at " + std::to_string(i);
            Track& w = r.disk->edit(0, 0);
            w.put(next(), 1, 0);
            const upd765::WriteResult out = upd765::write_dsk(*r.disk, Format::Edsk);
            if (out.error == ImageError::None && !upd765::read_dsk(out.bytes.data(),
                                                                   out.bytes.size()).disk)
                bad = "reread at " + std::to_string(i);
        }
        check("F7M-HOS-10", "20,000 changed protected images: read, written and read again",
              bad.empty() && disks > 10000, bad + " " + std::to_string(disks));
    }
}

void protected_state_row()
{
    upd765::ReadOptions options;
    options.speedlock_weak = true;
    make_disk::Track second = of({spec(1, 1, 1), three_copies(0x20)});
    second.cylinder = 1;
    const Bytes file = make_disk::with_offsets(make_disk::edsk(2, 1, {speedlock(), second}),
                                               {{6250, 158, 800, 1500, 2200, 2900, 3600, 4300, 5000,
                                                 5600},
                                                {6300, 200, 900}});
    const ReadResult r = upd765::read_dsk(file.data(), file.size(), options);
    std::string bad;
    if (!r.disk) {
        bad = "no disk";
    } else {
        const Bytes state = r.disk->save_state();
        const std::optional<Disk> back = Disk::load_state(state.data(), state.size());
        bool ok = back && back->save_state() == state && state[4] == 2 &&
                  upd765::write_dsk(*back, Format::Edsk).bytes ==
                      upd765::write_dsk(*r.disk, Format::Edsk).bytes;
        for (unsigned c = 0; ok && c < 2; ++c) {
            const Track &a = *r.disk->track(c, 0), &b = *back->track(c, 0);
            for (std::uint32_t i = 0; ok && i < a.size(); ++i)
                for (std::uint32_t pass = 0; pass < 3; ++pass)
                    ok = ok && a.value_for_read(i, pass) == b.value_for_read(i, pass);
        }
        if (!ok)
            bad = "round trip ";
        // A disk without any of this is still saved as version 1.
        if (Disk::formatted(Layout{}).save_state()[4] != 1)
            bad += "version ";
        // Every byte of the state set to FFh in turn, and every cut.
        for (std::size_t i = 0; i < state.size(); i += i < 300 ? 1 : 7) {
            Bytes copy = state;
            copy[i] = 0xFF;
            const std::optional<Disk> d = Disk::load_state(copy.data(), copy.size());
            if (d) {
                const Track* t = d->track(0, 0);
                unsigned sum = 0;
                for (std::uint32_t k = 0; t && k < t->size(); k += 3)
                    sum += t->value_for_read(k, 9) + t->alternatives_at(k);
                (void)sum;
            }
        }
        for (std::size_t n = 0; n < state.size(); n += 11)
            if (Disk::load_state(state.data(), n))
                bad += "cut ";
    }
    check("F7M-ST-04", "copies, weak bytes and positions through save_state and load_state", bad.empty(),
          bad);
    {
        // Copies and nothing else: no positions that would ask for version 2.
        const ReadResult one = read(make_disk::edsk(1, 1, {of({three_copies(0x20)})}));
        bool ok = false;
        if (one.disk && one.disk->track(0, 0)->sectors().size() == 1) {
            const Bytes state = one.disk->save_state();
            const std::optional<Disk> back = Disk::load_state(state.data(), state.size());
            const std::uint32_t at = one.disk->track(0, 0)->sectors()[0].data_offset;
            ok = back && back->track(0, 0)->alternatives_at(at) == 3 &&
                 back->track(0, 0)->value_for_read(at, 2) ==
                     one.disk->track(0, 0)->value_for_read(at, 2) &&
                 one.disk->track(0, 0)->value_for_read(at, 2) !=
                     one.disk->track(0, 0)->value_for_read(at, 0);
        }
        check("F7M-ST-05", "a disk with copies and no positions keeps them through its state", ok);
    }
}

}  // namespace

int main()
{
    crc_rows();
    track_rows();
    dsk_rows();
    edsk_rows();
    round_trip_rows();
    state_rows();
    hostile_rows();
    kept_rows();
    protection_rows();
    layout_rows();
    overlap_rows();
    offset_hostile_rows();
    protected_state_row();
    return t765::summary();
}
