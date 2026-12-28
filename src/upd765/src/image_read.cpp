// SPDX-License-Identifier: GPL-3.0-or-later
// Reading DSK and EDSK images (DSKW, EDSKX). The file is not trusted: nothing
// indexes it except through File::bytes.

#include <algorithm>
#include <cstring>

#include "build.h"
#include "upd765/image.h"

namespace upd765 {
namespace {

constexpr std::size_t kMaxNotes = 1024;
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

// Lay the described sectors out on a track (NEC87 5-19 fig. 3); returns the
// bytes and gives each sector's ID position.
std::vector<TrackByte> build_track(const std::uint8_t* header, const std::vector<Described>& list,
                                   std::vector<std::uint32_t>& positions, TrackContext& context)
{
    const std::uint8_t rate = header[0x12];
    const bool mfm = header[0x13] != 1;
    detail::TrackBuilder measure(mfm);
    const std::uint32_t unit = measure.unit();
    const std::uint32_t nominal = Track::kNominalBytes / unit, most = Track::kMaxBytes / unit;
    const std::uint8_t filler = header[0x17];

    std::uint32_t fixed = 0, needed_good = measure.preamble_length(false);
    for (const Described& s : list) {
        const std::uint32_t length =
            measure.id_length() +
            (has_data(s.info) ? measure.data_length(detail::sector_length(s.info[3])) : 0);
        fixed += length;
        if (good(s.info))
            needed_good += length + 1;
    }
    const std::uint32_t count = static_cast<std::uint32_t>(list.size());
    bool full = true;
    std::uint32_t gap = header[0x16];
    if (count && measure.preamble_length(full) + fixed + count * gap > nominal) {
        // Shorter gaps first, then a shorter start, then a longer track.
        const auto room = [&] {
            const std::uint32_t used = measure.preamble_length(full) + fixed;
            return used < nominal ? (nominal - used) / count : 0;
        };
        gap = std::max(room(), 1u);
        if (measure.preamble_length(full) + fixed + count * gap > nominal) {
            full = false;
            gap = std::max(std::min<std::uint32_t>(room(), header[0x16]), 1u);
        }
    }

    const bool high_density = rate >= 2 || needed_good > most;
    detail::TrackBuilder b(mfm);
    positions.assign(list.size(), 0);
    if (high_density) {
        context.note(ImageNote::HighDensityTrack);
    } else {
        b.preamble(full);
        std::size_t i = 0;
        for (const Described& s : list) {
            if (b.units() >= Track::kMaxBytes) {
                context.note(ImageNote::SectorOverflow, s.info[2]);
                break;
            }
            positions[i++] = b.units() + detail::layout(mfm).sync * unit;
            b.mark(0xFE);
            for (int k = 0; k < 4; ++k)
                b.byte(s.info[k]);
            b.crc((s.info[4] & 0x20) && !(s.info[5] & 0x20));  // DE without DD: the ID
            b.gap(detail::layout(mfm).gap2);
            if (has_data(s.info)) {
                const std::uint32_t length = detail::sector_length(s.info[3]);
                b.mark((s.info[5] & 0x40) ? 0xF8 : 0xFB);  // CM
                for (std::uint32_t k = 0; k < length; ++k)
                    b.byte(k < s.stored ? s.data[k] : filler);
                b.crc((s.info[4] & 0x20) && (s.info[5] & 0x20));
            }
            b.gap(gap);
        }
        if (b.units() > Track::kMaxBytes) {
            context.note(ImageNote::SectorOverflow, list.back().info[2]);
            b.out.resize(Track::kMaxBytes);
        }
    }
    while (b.units() + unit <= Track::kNominalBytes)
        b.gap(1);
    return std::move(b.out);
}

}  // namespace

bool looks_like_dsk(const std::uint8_t* data, std::size_t size)
{
    return data && (starts(data, size, "MV - CPC") || starts(data, size, "EXTENDED CPC DSK"));
}

ReadResult read_dsk(const std::uint8_t* data, std::size_t size, ReadOptions)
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
            if (have < length ||
                (has_data(info) && have < full && !(!extended && track_n == 6 && have == slot)))
                context.note(ImageNote::SectorTruncated, info[2]);
            source.entries.push_back({static_cast<std::uint32_t>(have ? at : 0),
                                      static_cast<std::uint32_t>(have), 0});
            list.push_back({info, have ? track + at : track, static_cast<std::uint32_t>(have)});
            at += length;
        }
        std::vector<std::uint32_t> positions;
        detail::ImageAccess::bytes(out) = build_track(track, list, positions, context);
        for (std::size_t i = 0; i < positions.size(); ++i)
            source.entries[i].id_position = positions[i];
    }
    if (offset < size && result.notes.size() < kMaxNotes)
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
    case ImageNote::SingleWeakCopy: return "a weak sector with only one copy";
    case ImageNote::OffsetsIgnored: return "the sector positions do not fit the track";
    case ImageNote::TrailingData: return "data after the last track will not be saved";
    }
    return "unknown";
}

}  // namespace upd765
