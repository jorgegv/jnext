// SPDX-License-Identifier: GPL-3.0-or-later
// Writing DSK and EDSK images. An untouched track goes back as it was read; a
// written one is described again from its bytes, keeping the description of
// the sectors nobody wrote.

#include <algorithm>
#include <cstring>
#include <optional>

#include "build.h"
#include "upd765/image.h"

namespace upd765 {
namespace {

constexpr std::size_t kMaxBlock = 0xFF00;  // the EDSK size table holds 256-byte units
constexpr char kCreator[14] = "upd765";

struct Entry {
    std::uint8_t info[8] = {};
    std::vector<std::uint8_t> data;
};

struct Described {
    std::vector<std::uint8_t> header;  // the first 18h bytes of the Track-Info block
    std::vector<Entry> sectors;
};

bool touched(const Track& t)
{
    for (std::uint32_t i = 0; i < t.size(); ++i)
        if (t.at(i).flags & kWritten)
            return true;
    return false;
}

// Was anything written between the ID mark and the end of the data CRC?
bool written_within(const Track& t, const Sector& s, std::uint32_t unit)
{
    std::uint32_t length = (detail::layout(unit == 1).marks + 7) * unit;
    if (s.has_data) {
        const std::uint32_t end =
            s.data_offset + (static_cast<std::uint32_t>(s.data.size()) + 2) * unit;
        length = (end + t.size() - s.id_offset) % t.size();
    }
    for (std::uint32_t i = 0; i < length; ++i)
        if (t.at(s.id_offset + i).flags & kWritten)
            return true;
    return false;
}

Entry from_source(const detail::ImageAccess::Source& source, std::size_t i)
{
    Entry e;
    std::copy_n(source.block.data() + 0x18 + 8 * i, 8, e.info);
    const auto* data = source.block.data() + source.entries[i].data_offset;
    e.data.assign(data, data + source.entries[i].data_length);
    return e;
}

Entry from_bytes(const Sector& s)
{
    Entry e;
    e.info[0] = s.id.c;
    e.info[1] = s.id.h;
    e.info[2] = s.id.r;
    e.info[3] = s.id.n;
    if (!s.id_crc_ok)
        e.info[4] = 0x20;
    if (!s.has_data) {
        e.info[4] |= 0x01;
        e.info[5] = 0x01;
    } else {
        if (!s.data_crc_ok) {
            e.info[4] |= 0x20;
            e.info[5] |= 0x20;
        }
        if (s.deleted)
            e.info[5] |= 0x40;
        e.data = s.data;
    }
    return e;
}

Described describe(const Track& t, unsigned cylinder, unsigned head)
{
    const detail::ImageAccess::Source& source = detail::ImageAccess::source(t);
    Described d;
    if (!source.block.empty())
        d.header.assign(source.block.begin(), source.block.begin() + 0x18);
    if (!source.block.empty() && !touched(t)) {
        for (std::size_t i = 0; i < source.entries.size(); ++i)
            d.sectors.push_back(from_source(source, i));
        return d;
    }

    const std::vector<Sector> found = t.sectors();
    bool fm = false;
    bool all_kept = !source.block.empty() && found.size() == source.entries.size();
    std::vector<std::uint32_t> ends;
    for (const Sector& s : found) {
        const std::uint32_t unit = (t.at(s.id_offset).flags & kFm) ? 2 : 1;
        fm = unit == 2;
        std::size_t match = source.entries.size();
        for (std::size_t i = 0; i < source.entries.size(); ++i)
            if (source.entries[i].id_position == s.id_offset)
                match = i;
        if (match < source.entries.size() && !written_within(t, s, unit)) {
            d.sectors.push_back(from_source(source, match));
        } else {
            all_kept = all_kept && match < source.entries.size() && s.has_data;
            d.sectors.push_back(from_bytes(s));
        }
    }
    if (all_kept)
        return d;  // the layout is unchanged: the header still describes it

    // A new layout: take N and GAP3 from what is on the track.
    std::uint8_t n = d.header.empty() ? 2 : d.header[0x14];
    std::uint32_t gap3 = d.header.empty() ? 0x52 : d.header[0x16];
    const std::uint8_t filler = d.header.empty() ? 0xE5 : d.header[0x17];
    const std::uint8_t rate = d.header.empty() ? 0 : d.header[0x12];
    if (!found.empty())
        n = found[0].id.n;
    if (found.size() > 1 && found[0].has_data) {
        const std::uint32_t unit = fm ? 2 : 1;
        const std::uint32_t sync = detail::layout(!fm).sync;
        const std::uint32_t end =
            found[0].data_offset + (static_cast<std::uint32_t>(found[0].data.size()) + 2) * unit;
        if (found[1].id_offset >= end + sync * unit)
            gap3 = std::min<std::uint32_t>((found[1].id_offset - end) / unit - sync, 255);
    }
    d.header.assign(0x18, 0);
    std::memcpy(d.header.data(), "Track-Info\r\n", 12);
    d.header[0x10] = static_cast<std::uint8_t>(cylinder);
    d.header[0x11] = static_cast<std::uint8_t>(head);
    d.header[0x12] = rate;
    d.header[0x13] = fm ? 1 : 2;
    d.header[0x14] = n;
    d.header[0x16] = static_cast<std::uint8_t>(gap3);
    d.header[0x17] = filler;
    return d;
}

// The Track-Info block; nullopt when a DSK cannot hold the track's sectors.
std::optional<std::vector<std::uint8_t>> block_of(const Track& t, unsigned cylinder, unsigned head,
                                                  Format format, Format source_format,
                                                  std::vector<Note>& notes)
{
    const detail::ImageAccess::Source& source = detail::ImageAccess::source(t);
    if (!source.block.empty() && source_format == format && !touched(t)) {
        std::vector<std::uint8_t> block = source.block;
        block.resize((block.size() + 255) / 256 * 256, 0);
        return block;
    }
    Described d = describe(t, cylinder, head);
    const std::size_t count = std::min<std::size_t>(d.sectors.size(), 255);
    if (count < d.sectors.size())
        notes.push_back({ImageNote::SectorOverflow, static_cast<std::uint8_t>(cylinder),
                         static_cast<std::uint8_t>(head), 0});
    d.header[0x15] = static_cast<std::uint8_t>(count);
    const std::uint32_t slot =
        d.header[0x14] == 6 ? 0x1800 : detail::sector_length(d.header[0x14]);
    std::vector<std::uint8_t> block = d.header;
    block.resize((0x18 + 8 * count + 255) / 256 * 256, 0);
    for (std::size_t i = 0; i < count; ++i) {
        Entry& e = d.sectors[i];
        if (format == Format::Dsk) {
            if (e.data.size() != slot)
                return std::nullopt;
            e.info[6] = e.info[7] = 0;
        } else {
            e.info[6] = static_cast<std::uint8_t>(e.data.size());
            e.info[7] = static_cast<std::uint8_t>(e.data.size() >> 8);
        }
        std::copy_n(e.info, 8, block.begin() + static_cast<std::ptrdiff_t>(0x18 + 8 * i));
    }
    for (std::size_t i = 0; i < count; ++i)
        block.insert(block.end(), d.sectors[i].data.begin(), d.sectors[i].data.end());
    block.resize((block.size() + 255) / 256 * 256, 0);
    return block;
}

WriteResult write_as(const Disk& disk, Format format)
{
    WriteResult result;
    const bool extended = format == Format::Edsk;
    const unsigned cylinders = disk.cylinders(), heads = disk.heads();
    const auto fail = [&result](ImageError e) {
        result.error = e;
        result.bytes.clear();
        return std::move(result);
    };
    if (extended && cylinders * heads > 256 - 0x34)
        return fail(ImageError::BadGeometry);

    std::vector<std::uint8_t>& out = result.bytes;
    out.assign(256, 0);
    const std::vector<std::uint8_t>& kept = detail::ImageAccess::header(disk);
    if (kept.size() == 256 && disk.source_format() == format)
        out = kept;
    else
        std::memcpy(out.data(),
                    extended ? "EXTENDED CPC DSK File\r\nDisk-Info\r\n"
                             : "MV - CPCEMU Disk-File\r\nDisk-Info\r\n",
                    34);
    std::memcpy(out.data() + 0x22, kCreator, sizeof kCreator);
    out[0x30] = static_cast<std::uint8_t>(cylinders);
    out[0x31] = static_cast<std::uint8_t>(heads);

    std::size_t size = 0;
    for (unsigned t = 0; t < cylinders * heads; ++t) {
        const Track& track = *disk.track(t / heads, t % heads);
        if (track.size() == 0) {
            if (!extended)
                return fail(ImageError::BadGeometry);
            out[0x34 + t] = 0;
            continue;
        }
        const auto block =
            block_of(track, t / heads, t % heads, format, disk.source_format(), result.notes);
        if (!block)
            return fail(ImageError::BadGeometry);
        if (block->size() > kMaxBlock)
            return fail(ImageError::TooLarge);
        if (extended) {
            out[0x34 + t] = static_cast<std::uint8_t>(block->size() / 256);
        } else if (t == 0) {
            size = block->size();
            out[0x32] = static_cast<std::uint8_t>(size);
            out[0x33] = static_cast<std::uint8_t>(size >> 8);
        } else if (block->size() != size) {
            return fail(ImageError::BadGeometry);
        }
        out.insert(out.end(), block->begin(), block->end());
    }
    return result;
}

}  // namespace

WriteResult write_dsk(const Disk& disk, Format format)
{
    if (format != Format::Smallest)
        return write_as(disk, format);
    WriteResult result = write_as(disk, Format::Dsk);
    if (result.error == ImageError::None)
        return result;
    return write_as(disk, Format::Edsk);
}

}  // namespace upd765
