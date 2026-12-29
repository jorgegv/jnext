// SPDX-License-Identifier: GPL-3.0-or-later
// Reading DSK and EDSK images (DSKW, EDSKX). The file is not trusted: nothing
// indexes it except through File::bytes.

#include <algorithm>
#include <cstring>

#include "build.h"
#include "upd765/image.h"

namespace upd765 {
namespace {

constexpr std::size_t kMaxNotes = 1024;  // our choice: bounds a hostile image
constexpr std::uint32_t kTrackHeader = 256;

struct File {
    const std::uint8_t* data;
    std::size_t size;
    // `count` bytes at `offset`, or nullptr when the file does not have them.
    const std::uint8_t* bytes(std::size_t offset, std::size_t count) const
    {
        if (offset > size || count > size - offset)
            return nullptr;
        return data + offset;
    }
};

std::uint32_t le16(const std::uint8_t* p) { return p[0] | (p[1] << 8); }

bool starts(const std::uint8_t* data, std::size_t size, const char* magic)
{
    const std::size_t length = std::strlen(magic);
    return size >= length && std::memcmp(data, magic, length) == 0;
}

// One sector as the image describes it.
struct Described {
    const std::uint8_t* info;  // C H R N ST1 ST2
    const std::uint8_t* data;
    std::uint32_t stored;
};

bool has_data(const std::uint8_t* info) { return !(info[4] & 0x01) && !(info[5] & 0x01); }
bool good(const std::uint8_t* info) { return !(info[4] & 0x20) && !(info[5] & 0x20); }

struct TrackContext {
    std::vector<Note>& notes;
    std::uint8_t cylinder, head;
    void note(ImageNote what, std::uint8_t sector = 0)
    {
        if (notes.size() < kMaxNotes)
            notes.push_back({what, cylinder, head, sector});
    }
};

// What goes on the track for one sector: how its stored bytes are read (EDSKX).
struct Plan {
    std::uint32_t take = 0;    // bytes of the data field (and, as stored, past it)
    std::uint32_t tail = 0;    // 2: the CRC follows, worked out here
    std::uint32_t over = 0;    // gap bytes the image stored: the gap shrinks by them
    std::uint32_t copies = 1;  // several: read in turn
    bool field = false;        // there is a data field
};

Plan plan_of(const Described& s, bool extended)
{
    Plan p;
    p.field = has_data(s.info);
    if (!p.field)
        return p;
    const std::uint32_t full = detail::sector_length(s.info[3]);
    p.take = full;
    p.tail = 2;
    if (!extended)
        return p;
    if (s.stored < full && (s.info[5] & 0x20)) {
        // Less than the size, with a data error: the track goes on after what
        // is there, so a read runs into the next sector (EDSKX: clipped where
        // the data overlaps; our choice to take DD as the sign).
        p.take = s.stored;
        p.tail = 0;
    } else if (s.stored > full && s.stored % full == 0) {
        p.copies = s.stored / full;
    } else if (s.stored >= full + 2) {  // the CRC and GAP3 are stored too
        p.take = s.stored;
        p.tail = 0;
        p.over = s.stored - full - 2;
    }
    return p;
}

// One sector's ID field, gap 2 and data field. Returns where the data starts
// in the builder, in units.
std::uint32_t emit(detail::TrackBuilder& b, const Described& s, const Plan& plan,
                   std::uint8_t filler, bool mfm)
{
    b.mark(0xFE);
    for (int k = 0; k < 4; ++k)
        b.byte(s.info[k]);
    b.crc((s.info[4] & 0x20) && !(s.info[5] & 0x20));  // DE without DD: the ID
    b.gap(detail::layout(mfm).gap2);
    if (!plan.field)
        return 0;
    b.mark((s.info[5] & 0x40) ? 0xF8 : 0xFB);  // CM
    const std::uint32_t at = b.units();
    for (std::uint32_t k = 0; k < plan.take; ++k)
        b.byte(k < s.stored ? s.data[k] : filler);
    if (plan.tail)
        b.crc((s.info[4] & 0x20) && (s.info[5] & 0x20));
    return at;
}

// Make the data field that starts at `start` vary as the sector asks: several
// copies, each with its own CRC, or weak bytes (Speedlock). `room` is what of
// the field, in units, went on the track.
void make_varying(Track& track, const Described& s, const Plan& plan, std::uint32_t start,
                  std::uint32_t room, bool mfm, bool speedlock)
{
    constexpr std::uint32_t kWeakFrom = 336, kWeakBytes = 176;  // SAM
    auto& bytes = detail::ImageAccess::bytes(track);
    detail::ImageAccess::Region g;
    g.unit = mfm ? 1 : 2;
    g.start = start;
    const std::uint32_t full = detail::sector_length(s.info[3]);
    if (speedlock) {
        if (room < (kWeakFrom + kWeakBytes) * g.unit)
            return;
        g.start = static_cast<std::uint32_t>((start + kWeakFrom * g.unit) % bytes.size());
        g.count = kWeakBytes;
        for (std::uint32_t k = 0; k < g.count; ++k)
            bytes[(g.start + k * g.unit) % bytes.size()].flags |= kWeak;
    } else {
        g.count = std::min(full + plan.tail, room / g.unit);
        g.stride = full + 2;
        const std::uint8_t mark = (s.info[5] & 0x40) ? 0xF8 : 0xFB;
        const bool bad = (s.info[4] & 0x20) && (s.info[5] & 0x20);
        g.data.reserve(std::size_t{plan.copies} * g.stride);
        for (std::uint32_t c = 0; c < plan.copies; ++c) {
            const std::uint8_t* copy = s.data + std::size_t{c} * full;
            std::uint16_t crc = detail::crc_byte(detail::crc_sync(mfm), mark);
            for (std::uint32_t k = 0; k < full; ++k)
                crc = detail::crc_byte(crc, copy[k]);
            if (bad)
                crc = static_cast<std::uint16_t>(~crc);
            g.data.insert(g.data.end(), copy, copy + full);
            g.data.push_back(static_cast<std::uint8_t>(crc >> 8));
            g.data.push_back(static_cast<std::uint8_t>(crc));
        }
    }
    detail::ImageAccess::regions(track).push_back(std::move(g));
}

// The sector positions of an Offset-Info entry (track length, then one per
// sector, in bytes; EDSKX). Taken as the first byte of each ID mark, our
// choice. False when they cannot be this track.
bool place_at_offsets(const std::uint8_t* offsets, const std::vector<Described>& list,
                      const std::vector<Plan>& plans, bool mfm,
                      std::vector<std::uint32_t>& positions, std::uint32_t& length)
{
    const detail::TrackLayout& lay = detail::layout(mfm);
    const std::uint32_t unit = mfm ? 1 : 2;
    length = le16(offsets) * unit;
    if (list.empty() || length < Track::kMinBytes || length > Track::kMaxBytes)
        return false;
    for (std::size_t i = 0; i < list.size(); ++i) {
        positions[i] = le16(offsets + 2 + 2 * i) * unit;
        if (positions[i] >= length || (i && positions[i] <= positions[i - 1]))
            return false;
    }
    detail::TrackBuilder measure(mfm);
    for (std::size_t i = 0; i < list.size(); ++i) {
        const std::uint32_t next = i + 1 < list.size() ? positions[i + 1] : positions[0] + length;
        // The ID field must be whole, and so must a data field without errors. That
        // one may run into the next sector's sync, as a sector written there does.
        std::uint32_t need = lay.sync + lay.marks + 7;
        if (plans[i].field && good(list[i].info))
            need = measure.id_length() + lay.marks + 1 + plans[i].take + plans[i].tail;
        if (next - positions[i] < need * unit)
            return false;
    }
    return true;
}

// Lay the described sectors out on a track (NEC87 5-19 fig. 3) and give each
// sector's ID position. `offsets` is its Offset-Info entry, or nullptr.
void build_track(Track& track, const std::uint8_t* header, const std::vector<Described>& list,
                 bool extended, const std::uint8_t* offsets, bool speedlock,
                 std::vector<std::uint32_t>& positions, TrackContext& context)
{
    const std::uint8_t rate = header[0x12];
    const bool mfm = header[0x13] != 1;
    const detail::TrackLayout& lay = detail::layout(mfm);
    detail::TrackBuilder measure(mfm);
    const std::uint32_t unit = measure.unit();
    const std::uint32_t nominal = Track::kNominalBytes / unit, most = Track::kMaxBytes / unit;
    const std::uint8_t filler = header[0x17];
    const std::uint32_t mark = lay.sync + lay.marks + 1;
    const std::size_t count = list.size();

    std::vector<Plan> plans;
    for (const Described& s : list)
        plans.push_back(plan_of(s, extended));

    // A sector with a data error that no track can hold is the one cut: its
    // bytes run to the end of the longest track (SAM: OperaSoft's 32K sector).
    std::size_t huge = count;
    std::uint32_t wanted = 0, fixed = 0, needed_good = measure.preamble_length(false);
    for (std::size_t i = 0; i < count; ++i) {
        Plan& p = plans[i];
        if (p.field && !good(list[i].info) &&
            p.take > most - measure.preamble_length(false) - measure.id_length() - mark) {
            if (huge == count) {
                huge = i;
                wanted = p.take;
            }
            p.take = p.tail = p.over = 0;
        }
        const std::uint32_t length = measure.id_length() + (p.field ? mark + p.take + p.tail : 0);
        fixed += length;
        if (good(list[i].info))
            needed_good += length + 1;
    }

    const auto gap_of = [&plans](std::size_t i, std::uint32_t gap) {
        const std::uint32_t over = plans[i].over;
        return !over ? gap : gap > over ? gap - over : 1u;
    };
    const auto total = [&](bool full, std::uint32_t gap) {
        std::uint32_t sum = measure.preamble_length(full) + fixed;
        for (std::size_t i = 0; i < count; ++i)
            sum += gap_of(i, gap);
        return sum;
    };
    // Shorter gaps first, then a shorter start, then a longer track.
    const auto gap_for = [&](bool full) {
        std::uint32_t gap = header[0x16];
        while (gap > 1 && total(full, gap) > nominal)
            --gap;
        return total(full, gap) > nominal ? 1u : gap;
    };
    bool full = true;
    std::uint32_t gap = header[0x16];
    if (count && total(full, gap) > nominal) {
        gap = gap_for(full);
        if (total(full, gap) > nominal) {
            full = false;
            gap = gap_for(full);
        }
    }
    if (huge < count) {
        const std::uint32_t used = total(full, gap) - (huge + 1 == count ? gap_of(huge, gap) : 0);
        plans[huge].take = std::min(wanted, used < most ? most - used : 0);
        if (plans[huge].take < wanted)
            context.note(ImageNote::SectorOverflow, list[huge].info[2]);
    }

    positions.assign(count, 0);
    std::vector<std::uint32_t> starts(count, 0), room(count, 0);  // data fields, in units
    detail::TrackBuilder b(mfm);
    bool placed = false;
    const bool high_density = rate >= 2 || needed_good > most;
    if (high_density) {
        context.note(ImageNote::HighDensityTrack);
    } else if (offsets) {
        // Offsets are used with the sectors as stored, the cut one included.
        std::vector<Plan> stored = plans;
        if (huge < count)
            stored[huge].take = wanted;
        std::uint32_t length = 0;
        placed = place_at_offsets(offsets, list, stored, mfm, positions, length);
        if (!placed) {
            context.note(ImageNote::OffsetsIgnored);
            positions.assign(count, 0);
        } else {
            b.preamble(true);
            while (b.units() + unit <= length)
                b.gap(1);
            // Where the CRC of the sector before ends, from the first one's sync.
            std::uint32_t taken = 0;
            for (std::size_t i = 0; i < count; ++i) {
                detail::TrackBuilder sector(mfm);
                const std::uint32_t data = emit(sector, list[i], stored[i], filler, mfm);
                const std::uint32_t next =
                    i + 1 < count ? positions[i + 1] : positions[0] + length;
                const std::uint32_t window = next - positions[i];
                const std::uint32_t from = (positions[i] + length - lay.sync * unit) % length;
                // A sector runs up to the next one's ID mark. The next one's sync goes
                // over what follows the CRC of this one, not over the CRC itself.
                std::uint32_t units = std::min(sector.units(), window + lay.sync * unit);
                const std::uint32_t full = detail::sector_length(list[i].info[3]);
                const std::uint32_t crc_end =
                    data + std::min(stored[i].take + stored[i].tail, full + 2) * unit;
                const std::uint32_t at = positions[i] - positions[0];
                // The first one is on the track already: the last one leaves its
                // sync, but for its own CRC.
                if (i + 1 == count) {
                    const bool own = crc_end > window && crc_end <= units;  // 0 with no data
                    units = std::min(units, own ? crc_end : window);
                }
                for (std::uint32_t k = taken > at ? taken - at : 0; k < units; ++k)
                    b.out[(from + k) % length] = sector.out[k];
                // A sector cut before its CRC keeps nothing from the next one's sync.
                taken = at + (stored[i].field && crc_end <= units ? crc_end : 0);
                if (stored[i].field && units > data) {
                    starts[i] = (from + data) % length;
                    room[i] = units - data;
                }
            }
            plans = stored;
        }
    }
    if (!high_density && !placed) {
        b.preamble(full);
        std::size_t i = 0;
        for (; i < count && !b.overflowed; ++i) {
            // A mark that will not fit has no position (0).
            const std::uint32_t at = b.units() + lay.sync * unit;
            if (at < Track::kMaxBytes)
                positions[i] = at;
            starts[i] = emit(b, list[i], plans[i], filler, mfm);
            if (plans[i].field && b.units() > starts[i])
                room[i] = b.units() - starts[i];
            if (i != huge || i + 1 < count)
                b.gap(gap_of(i, gap));
        }
        if (b.overflowed)
            context.note(ImageNote::SectorOverflow, list[i - 1].info[2]);
    }
    if (!placed)
        while (b.units() + unit <= Track::kNominalBytes)
            b.gap(1);
    detail::ImageAccess::bytes(track) = std::move(b.out);

    for (std::size_t i = 0; i < count; ++i) {
        const std::uint8_t* info = list[i].info;
        const bool whole = plans[i].field && plans[i].copies == 1 &&
                           list[i].stored == detail::sector_length(info[3]);
        const bool weaken = speedlock && i == 1 && whole;
        if (room[i] && (plans[i].copies > 1 || weaken))
            make_varying(track, list[i], plans[i], starts[i], room[i], mfm, weaken);
        if (weaken)
            context.note(ImageNote::WeakBytesAssumed, info[2]);
        else if (whole && (info[5] & 0x20))
            context.note(ImageNote::SingleWeakCopy, info[2]);
    }
}

// The documented Speedlock layout with one stored copy (SAM): cylinder 0,
// side 0, nine MFM sectors of 512, the second R = 2 with a data CRC error and
// none of the others with one.
bool speedlock_shape(const std::uint8_t* header, const std::vector<Described>& list)
{
    if (header[0x12] >= 2 || header[0x13] == 1 || list.size() != 9)
        return false;
    for (std::size_t i = 0; i < list.size(); ++i)
        if (list[i].info[3] != 2 || (i != 1 && (list[i].info[5] & 0x20)))
            return false;
    const std::uint8_t* info = list[1].info;
    return info[2] == 2 && has_data(info) && (info[4] & 0x20) && (info[5] & 0x20) &&
           list[1].stored == 512;
}

// Where the Offset-Info entries begin, or nullptr; `end` is set past them.
// They follow the last track block, in the order and number of the blocks.
const std::uint8_t* offset_info(const File& file, unsigned tracks, std::size_t& end, bool& broken)
{
    constexpr std::size_t kHeader = 15;  // "Offset-Info\r\n", its 0 and a spare byte
    std::size_t at = 256, need = 0;
    bool whole = true;
    for (unsigned t = 0; t < tracks; ++t) {
        const std::size_t block = file.data[0x34 + t] * std::size_t{256};
        if (!block)
            continue;
        const std::uint8_t* track = file.bytes(at, 0x100);
        if (track && std::memcmp(track, "Track-Info", 10) == 0)
            need += 2 + 2 * std::size_t{track[0x15]};
        else
            whole = false;
        at += block;
    }
    const std::uint8_t* head = file.bytes(at, kHeader);
    if (!head || std::memcmp(head, "Offset-Info\r\n", 13) != 0)
        return nullptr;
    if (!whole || !file.bytes(at + kHeader, need)) {
        broken = true;
        return nullptr;
    }
    end = at + kHeader + need;
    return head + kHeader;
}

}  // namespace

bool looks_like_dsk(const std::uint8_t* data, std::size_t size)
{
    return data && (starts(data, size, "MV - CPC") || starts(data, size, "EXTENDED CPC DSK"));
}

ReadResult read_dsk(const std::uint8_t* data, std::size_t size, ReadOptions options)
{
    ReadResult result;
    const auto fail = [&result](ImageError e) {
        result.error = e;
        return std::move(result);
    };
    if (size > kMaxImageBytes)
        return fail(ImageError::TooLarge);
    if (!data || size < kTrackHeader)
        return fail(ImageError::TooShort);
    if (!looks_like_dsk(data, size))
        return fail(ImageError::NotADisk);
    const File file{data, size};
    const bool extended = data[0] == 'E';
    const unsigned cylinders = data[0x30], heads = data[0x31];
    if (cylinders < 1 || cylinders > Disk::kMaxCylinders || heads < 1 || heads > Disk::kMaxHeads ||
        (extended && cylinders * heads > 256 - 0x34))
        return fail(ImageError::BadGeometry);

    Disk disk(cylinders, heads);
    detail::ImageAccess::header(disk).assign(data, data + 256);
    detail::ImageAccess::set_format(disk, extended ? Format::Edsk : Format::Dsk);

    std::size_t offset = 256;
    std::size_t offsets_end = 0;
    bool offsets_broken = false;
    const std::uint8_t* offsets =
        extended ? offset_info(file, cylinders * heads, offsets_end, offsets_broken) : nullptr;
    detail::ImageAccess::set_offset_info(disk, offsets != nullptr);
    if (offsets_broken && result.notes.size() < kMaxNotes)
        result.notes.push_back({ImageNote::OffsetsIgnored, 0, 0, 0});
    for (unsigned t = 0; t < cylinders * heads; ++t) {
        TrackContext context{result.notes, static_cast<std::uint8_t>(t / heads),
                             static_cast<std::uint8_t>(t % heads)};
        const std::size_t block = extended ? data[0x34 + t] * std::size_t{256} : le16(data + 0x32);
        if (extended && block == 0)
            continue;  // unformatted: no block at all
        const std::size_t available =
            offset < size ? std::min(block, size - offset) : std::size_t{0};
        const std::uint8_t* track = file.bytes(offset, available);
        offset += block;
        if (!track || available == 0) {
            context.note(ImageNote::TrackMissing);
            continue;
        }
        if (available < kTrackHeader || std::memcmp(track, "Track-Info", 10) != 0) {
            context.note(ImageNote::TrackHeaderBad);
            continue;
        }
        const std::uint32_t count = track[0x15];
        const std::uint8_t* entry = offsets;
        if (offsets)
            offsets += 2 + 2 * std::size_t{count};
        // Over 29 sectors the list runs on, to the next 256 bytes (EDSKX).
        const std::uint32_t header = (0x18 + 8 * count + 255) / 256 * 256;
        if (header > available) {
            context.note(ImageNote::TrackHeaderBad);
            continue;
        }
        const std::uint8_t track_n = track[0x14];
        // DSK: every slot has the track's size; 8K sectors keep 1800h (DSKW).
        const std::uint32_t slot = track_n == 6 ? 0x1800 : detail::sector_length(track_n);

        Track& out = disk.edit(context.cylinder, context.head);
        detail::ImageAccess::Source& source = detail::ImageAccess::source(out);
        source.block.assign(track, track + available);

        std::vector<Described> list;
        std::size_t at = header;
        for (std::uint32_t i = 0; i < count; ++i) {
            const std::uint8_t* info = track + 0x18 + 8 * i;
            const std::size_t length = extended ? le16(info + 6) : slot;
            const std::size_t have = at < available ? std::min(length, available - at) : 0;
            const std::uint32_t full = detail::sector_length(info[3]);
            // Less than the size is meant with a data error (see plan_of); DSK
            // keeps 1800h of an 8K sector (DSKW).
            if (have < length ||
                (has_data(info) && have < full && !(extended && (info[5] & 0x20)) &&
                 !(!extended && track_n == 6 && have == slot)))
                context.note(ImageNote::SectorTruncated, info[2]);
            source.entries.push_back({static_cast<std::uint32_t>(have ? at : 0),
                                      static_cast<std::uint32_t>(have), 0});
            list.push_back({info, have ? track + at : track, static_cast<std::uint32_t>(have)});
            at += length;
        }
        if (entry) {
            for (std::uint32_t i = 0; i <= count; ++i)
                source.offsets.push_back(static_cast<std::uint16_t>(le16(entry + 2 * i)));
        }
        const bool speedlock = options.speedlock_weak && context.cylinder == 0 &&
                               context.head == 0 && speedlock_shape(track, list);
        std::vector<std::uint32_t> positions;
        build_track(out, track, list, extended, entry, speedlock, positions, context);
        for (std::size_t i = 0; i < positions.size(); ++i)
            source.entries[i].id_position = positions[i];
    }
    if ((offsets_end ? offsets_end : offset) < size && result.notes.size() < kMaxNotes)
        result.notes.push_back({ImageNote::TrailingData, 0, 0, 0});
    detail::ImageAccess::set_modified(disk, false);
    result.disk = std::move(disk);
    return result;
}

const char* text(ImageError error)
{
    switch (error) {
    case ImageError::None: return "no error";
    case ImageError::TooShort: return "the file is shorter than a disk image header";
    case ImageError::NotADisk: return "not a DSK or EDSK disk image";
    case ImageError::BadGeometry: return "the number of cylinders or sides cannot be used";
    case ImageError::TooLarge: return "too large for a disk image";
    }
    return "unknown error";
}

const char* text(ImageNote note)
{
    switch (note) {
    case ImageNote::TrackMissing: return "the file ends before this track";
    case ImageNote::TrackHeaderBad: return "the track header is damaged";
    case ImageNote::SectorTruncated: return "a sector has less data than its size";
    case ImageNote::SectorOverflow: return "the sectors do not fit on the track";
    case ImageNote::HighDensityTrack: return "a high density track, which cannot be read";
    case ImageNote::SingleWeakCopy:
        return "a sector with a data error is stored once: it reads the same every time";
    case ImageNote::OffsetsIgnored: return "the sector positions do not fit the track";
    case ImageNote::TrailingData: return "data after the last track will not be saved";
    case ImageNote::WeakBytesAssumed:
        return "a Speedlock weak sector stored once: bytes 336 to 511 are made to vary";
    }
    return "unknown";
}

}  // namespace upd765
