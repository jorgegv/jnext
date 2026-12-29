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
    std::vector<std::uint32_t> positions;  // of each sector's ID, on the track
};

// Was the sector's ID field written since the image was read (a FORMAT)? Then it
// is not the sector the image listed, whatever its C H R N.
bool id_written(const Track& t, const Sector& s, std::uint32_t unit)
{
    const std::uint32_t length = (detail::layout(unit == 1).marks + 7) * unit;
    for (std::uint32_t i = 0; i < length; ++i)
        if (t.at(s.id_offset + i).flags & kWritten)
            return true;
    return false;
}

bool touched(const Track& t)
{
    for (std::uint32_t i = 0; i < t.size(); ++i)
        if (t.at(i).flags & kWritten)
            return true;
    return false;
}

// Was anything written in the sector's own part of the track: from the ID mark
// to the end of what the image stored for it, but not past where the next
// sector (`next`) starts? So a short or long sector keeps its description when
// only its neighbours were written.
bool written_within(const Track& t, const Sector& s, const Sector& next, std::uint32_t unit,
                    std::uint32_t stored)
{
    const detail::TrackLayout& lay = detail::layout(unit == 1);
    std::uint32_t length = (lay.marks + 7) * unit;
    if (s.has_data) {
        const std::uint32_t full = detail::sector_length(s.id.n);
        const std::uint32_t bytes =
            std::min(static_cast<std::uint32_t>(s.data.size()), stored) + (stored >= full ? 2 : 0);
        length = (s.data_offset + bytes * unit + t.size() - s.id_offset) % t.size();
    } else {
        // No data mark now: a write where one would stand changed the sector too
        // (an N = 0 MFM write leaves a field the chip cannot find, 6128 P46).
        // The MFM window, the wider of the two, serves FM too.
        length += (detail::kMarkCloseMfm + lay.marks + 1) * unit;
    }
    const std::uint32_t room =
        (next.id_offset + 2 * t.size() - lay.sync * unit - s.id_offset - 1) % t.size() + 1;
    length = std::min(length, room);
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
        for (std::size_t i = 0; i < source.entries.size(); ++i) {
            d.sectors.push_back(from_source(source, i));
            d.positions.push_back(source.entries[i].id_position);
        }
        return d;
    }

    // A sector the image listed that found no room on the track.
    const auto unplaced = [&source](std::size_t i) {
        return !source.entries[i].id_position &&
               (source.offsets.size() <= i + 1 || source.offsets[i + 1] != 0);
    };
    std::size_t placed = 0;
    for (std::size_t i = 0; i < source.entries.size(); ++i)
        placed += !unplaced(i);

    const std::vector<Sector> found = t.sectors();
    bool fm = false;
    bool all_kept = !source.block.empty() && found.size() == placed;
    bool any_kept = false;
    for (std::size_t k = 0; k < found.size(); ++k) {
        const Sector& s = found[k];
        const std::uint32_t unit = (t.at(s.id_offset).flags & kFm) ? 2 : 1;
        fm = unit == 2;
        std::size_t match = source.entries.size();
        for (std::size_t i = 0; i < source.entries.size(); ++i)
            if (source.entries[i].id_position == s.id_offset && !unplaced(i))
                match = i;
        const bool listed = match < source.entries.size();
        const std::uint32_t stored = listed ? source.entries[match].data_length : ~0u;
        if (listed && !written_within(t, s, found[(k + 1) % found.size()], unit, stored)) {
            d.sectors.push_back(from_source(source, match));
            any_kept = true;
        } else {
            all_kept = all_kept && listed && s.has_data;
            d.sectors.push_back(from_bytes(s));
            const std::uint32_t full = detail::sector_length(s.id.n);
            // GAP3 bytes the image stored past the CRC are still on the track, up to
            // where the next sector starts. A length that would read as copies is one
            // byte shorter.
            if (listed && s.has_data && stored >= full + 2 && stored % full != 0 &&
                !id_written(t, s, unit)) {
                const Sector& next = found[(k + 1) % found.size()];
                const std::uint32_t sync = detail::layout(unit == 1).sync * unit;
                const std::uint32_t room =
                    (next.id_offset + 2 * t.size() - sync - s.data_offset) % t.size() / unit;
                std::uint32_t keep = std::min(stored, room);
                keep -= keep % full == 0;
                if (keep >= full + 2) {
                    std::vector<std::uint8_t>& data = d.sectors.back().data;
                    data.resize(keep);
                    for (std::uint32_t i = 0; i < keep; ++i)
                        data[i] = t.at(s.data_offset + i * unit).value;
                }
            }
        }
        d.positions.push_back(s.id_offset);
    }
    // What was never on the track cannot have been written: keep it too.
    for (std::size_t i = 0; any_kept && i < source.entries.size(); ++i)
        if (unplaced(i)) {
            d.sectors.push_back(from_source(source, i));
            d.positions.push_back(0);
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
// `offsets` receives the track's Offset-Info entry.
std::optional<std::vector<std::uint8_t>> block_of(const Track& t, unsigned cylinder, unsigned head,
                                                  Format format, Format source_format,
                                                  std::vector<std::uint16_t>& offsets,
                                                  std::vector<Note>& notes)
{
    const detail::ImageAccess::Source& source = detail::ImageAccess::source(t);
    if (!source.block.empty() && source_format == format && !touched(t)) {
        std::vector<std::uint8_t> block = source.block;
        block.resize((block.size() + 255) / 256 * 256, 0);
        offsets = source.offsets;
        return block;
    }
    Described d = describe(t, cylinder, head);
    const std::size_t count = std::min<std::size_t>(d.sectors.size(), 255);
    if (count < d.sectors.size())
        notes.push_back({ImageNote::SectorOverflow, static_cast<std::uint8_t>(cylinder),
                         static_cast<std::uint8_t>(head), 0});
    d.header[0x15] = static_cast<std::uint8_t>(count);
    if (!touched(t) && source.offsets.size() == count + 1) {
        offsets = source.offsets;
    } else {  // in bytes of the track's encoding
        const std::uint32_t unit = d.header[0x13] == 1 ? 2 : 1;
        offsets = {static_cast<std::uint16_t>(t.size() / unit)};
        for (std::size_t i = 0; i < count; ++i)
            offsets.push_back(static_cast<std::uint16_t>(d.positions[i] / unit));
    }
    const std::uint32_t slot =
        d.header[0x14] == 6 ? 0x1800 : detail::sector_length(d.header[0x14]);
    std::vector<std::uint8_t> block = d.header;
    block.resize((0x18 + 8 * count + 255) / 256 * 256, 0);
    for (std::size_t i = 0; i < count; ++i) {
        Entry& e = d.sectors[i];
        const bool has_data = !(e.info[4] & 0x01) && !(e.info[5] & 0x01);
        const std::uint32_t full = detail::sector_length(e.info[3]);
        // A DSK slot is not the sector's length: store what its reader takes from
        // the slot (DSKW), or an EDSK would read the rest as copies or a short sector.
        if (format == Format::Edsk && source_format == Format::Dsk && has_data)
            e.data.resize(full, d.header[0x17]);
        if (format == Format::Dsk) {
            // Only a DSK's own slots may hold more than their sector: from another
            // source that is copies or GAP3, which a DSK reader would drop.
            if (e.data.size() != slot || (source_format != Format::Dsk && full != slot))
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
    const bool offset_info = detail::ImageAccess::offset_info(disk);
    if ((extended && cylinders * heads > 256 - 0x34) || (!extended && offset_info))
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
    std::vector<std::uint16_t> offsets;  // the Offset-Info entries, track by track
    for (unsigned t = 0; t < cylinders * heads; ++t) {
        const Track& track = *disk.track(t / heads, t % heads);
        if (track.size() == 0) {
            if (!extended)
                return fail(ImageError::BadGeometry);
            out[0x34 + t] = 0;
            continue;
        }
        std::vector<std::uint16_t> entry;
        const auto block = block_of(track, t / heads, t % heads, format, disk.source_format(),
                                    entry, result.notes);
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
        offsets.insert(offsets.end(), entry.begin(), entry.end());
    }
    if (offset_info) {  // EDSKX: after the last track
        static constexpr char kHead[15] = "Offset-Info\r\n";
        out.insert(out.end(), kHead, kHead + sizeof kHead);
        for (const std::uint16_t o : offsets) {
            out.push_back(static_cast<std::uint8_t>(o));
            out.push_back(static_cast<std::uint8_t>(o >> 8));
        }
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
