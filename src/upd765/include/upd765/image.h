// SPDX-License-Identifier: GPL-3.0-or-later
// DSK and EDSK disk images: reading into a Disk and writing back. The library
// does no file access; you pass and get the bytes of the file.
//
// An image read and written back without writes to the disk comes out equal,
// except for the creator field and except bytes after the last track (an
// Offset-Info block is kept).
#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

#include "upd765/medium.h"

namespace upd765 {

enum class ImageError : std::uint8_t {
    None,
    TooShort,     // shorter than the image header
    NotADisk,     // not a DSK or EDSK
    BadGeometry,  // cylinder or side count unusable; or a disk the asked format cannot hold
    TooLarge      // over 16 MiB; or a track too large for the format
};

// Something worth telling the user about one track or sector. The disk is
// still usable.
enum class ImageNote : std::uint8_t {
    TrackMissing,      // the file ends before the track: unformatted
    TrackHeaderBad,    // the track block is not a track block: unformatted
    SectorTruncated,   // less data stored than the sector's size: padded
    SectorOverflow,    // the sectors do not fit on the track: the end is cut off
    HighDensityTrack,  // a controller running at double density cannot read it
    SingleWeakCopy,    // a data error sector stored once: it reads the same every time
    OffsetsIgnored,    // sector positions in the file do not fit the track
    TrailingData,      // bytes after the last track, which are not written back
    WeakBytesAssumed   // ReadOptions::speedlock_weak made bytes of a sector vary
};

struct Note {
    ImageNote what;
    std::uint8_t cylinder = 0, head = 0, sector = 0;
};

struct ReadOptions {
    // A Speedlock disk stored with one copy of its weak sector does not say
    // which bytes vary. With this, the documented layout (cylinder 0, side 0:
    // nine MFM sectors of 512, the second with R = 2 and a data CRC error) gets
    // bytes 336 to 511 of that sector weak (SAM). No other layout is touched.
    bool speedlock_weak = false;
};

// Either `disk` or an `error`, never both. Damaged tracks give a disk and
// notes; at most 1024 notes are kept.
struct ReadResult {
    ImageError error = ImageError::None;
    std::optional<Disk> disk;
    std::vector<Note> notes;
};

struct WriteResult {
    ImageError error = ImageError::None;
    std::vector<std::uint8_t> bytes;  // empty when there is an error
    std::vector<Note> notes;
};

inline constexpr std::size_t kMaxImageBytes = 16u * 1024 * 1024;

// Does the file start as a DSK or EDSK?
bool looks_like_dsk(const std::uint8_t* data, std::size_t size);
ReadResult read_dsk(const std::uint8_t* data, std::size_t size, ReadOptions options = {});
// Format::Smallest writes a DSK when a DSK can hold the disk exactly, else an
// EDSK. To keep a file's own format pass disk.source_format(), and if that
// answers BadGeometry (the disk no longer fits a DSK), Format::Edsk.
WriteResult write_dsk(const Disk& disk, Format format = Format::Smallest);

// Plain English, static strings.
const char* text(ImageError error);
const char* text(ImageNote note);

}  // namespace upd765
