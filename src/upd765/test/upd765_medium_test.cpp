// SPDX-License-Identifier: GPL-3.0-or-later
// The medium and the image files alone.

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
    return t765::summary();
}
