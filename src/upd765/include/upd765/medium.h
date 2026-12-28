// SPDX-License-Identifier: GPL-3.0-or-later
// A floppy disk in memory, made of tracks of bytes. Usable on its own.
//
// A track is a ring of byte positions, counted from the index hole, in MFM
// units: 6250 of them at 300 rpm and 250 kbit/s. An FM byte takes two units
// (flags kFm, then kFmTail). Address marks are exact (kMark = the missing
// clock); the phase of single bits is not modelled.
//
// Disk is a movable and copyable value that owns all its bytes.
#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

#include "upd765/types.h"

namespace upd765 {

struct TrackByte {
    std::uint8_t value = 0;
    std::uint8_t flags = 0;  // the bits below
};
enum : std::uint8_t {
    kMark = 1,     // written with a missing clock: part of an address mark
    kFm = 2,       // first unit of an FM byte
    kFmTail = 4,   // second unit of an FM byte; its value means nothing
    kWeak = 8,     // reads differently from one pass to the next
    kWritten = 16  // changed since the track was loaded
};

struct SectorId {
    std::uint8_t c = 0, h = 0, r = 0, n = 0;
};

// A sector decoded from the bytes of a track.
struct Sector {
    SectorId id;
    bool id_crc_ok = false;
    bool has_data = false;  // a data mark follows the ID closely enough
    bool deleted = false;   // the data mark is F8
    bool data_crc_ok = false;
    bool weak = false;
    std::uint32_t id_offset = 0;    // position of the first byte of the ID mark
    std::uint32_t data_offset = 0;  // position of the first byte of the data field
    std::vector<std::uint8_t> data;  // 128 << min(n, 8) bytes, fewer if the track is shorter
};

namespace detail {
struct ImageAccess;
}

class Track {
public:
    static constexpr std::uint32_t kNominalBytes = 6250, kMinBytes = 6000, kMaxBytes = 6500;

    std::uint32_t size() const { return static_cast<std::uint32_t>(bytes_.size()); }  // 0: unformatted
    // Position i, taken modulo size(). An unformatted track gives {0, 0}.
    TrackByte at(std::uint32_t i) const;
    // The value one read of position i sees; `pass` numbers the reads of a
    // byte that varies. Without such bytes it is at(i).value.
    std::uint8_t value_for_read(std::uint32_t i, std::uint32_t pass) const;
    // How many different contents position i can have: 0 = it never varies.
    std::uint32_t alternatives_at(std::uint32_t i) const;
    // Overwrite position i (modulo size(); ignored when unformatted). Marks the
    // byte kWritten and clears kWeak.
    void put(std::uint32_t i, std::uint8_t value, std::uint8_t flags);
    // Make the track `bytes` long (at most kMaxBytes), all `fill`, no marks.
    void reset(std::uint32_t bytes, std::uint8_t fill);
    // The sectors found on the track, in order from the index hole.
    std::vector<Sector> sectors() const;

private:
    friend class Disk;
    friend struct detail::ImageAccess;
    // What the image file said about this track, kept so that an untouched
    // track is written back as it was.
    struct Source {
        struct Entry {
            std::uint32_t data_offset = 0;  // into `block`
            std::uint32_t data_length = 0;
            std::uint32_t id_position = 0;  // on the track
        };
        std::vector<std::uint8_t> block;  // the Track-Info block with its data
        std::vector<Entry> entries;
    };
    std::vector<TrackByte> bytes_;
    Source source_;
};

// A disk with `sectors` equal sectors on each track, IDs C H first_id.. N.
struct Layout {
    unsigned cylinders = 40;
    unsigned heads = 1;
    unsigned sectors = 9;
    unsigned n = 2;          // sector length 128 << n
    unsigned first_id = 1;
    unsigned gap3 = 0x52;
    std::uint8_t filler = 0xE5;
    Encoding encoding = Encoding::MFM;
};

// The image file format a disk came from, or is to be written in (image.h).
// Smallest: not from a file / choose DSK when it can hold the disk exactly.
enum class Format : std::uint8_t { Smallest, Dsk, Edsk };

class Disk {
public:
    static constexpr unsigned kMaxCylinders = 128, kMaxHeads = 2;

    // Clamped to 1..max; all tracks unformatted.
    Disk(unsigned cylinders, unsigned heads);
    static Disk formatted(const Layout& layout);

    unsigned cylinders() const { return cylinders_; }
    unsigned heads() const { return heads_; }
    // nullptr outside the disk.
    const Track* track(unsigned cylinder, unsigned head) const;
    // To change a track. Adds cylinders up to kMaxCylinders; `cylinder` and
    // `head` outside the limits are clamped. Sets modified().
    Track& edit(unsigned cylinder, unsigned head);

    bool write_protected = false;
    bool modified() const { return modified_; }
    void mark_saved() { modified_ = false; }
    Format source_format() const { return format_; }

    // The whole disk, image descriptions included, as bytes.
    std::vector<std::uint8_t> save_state() const;
    // nullopt when `data` is not a valid saved disk, or is over 64 MiB.
    static std::optional<Disk> load_state(const std::uint8_t* data, std::size_t size);

private:
    friend struct detail::ImageAccess;
    unsigned cylinders_;
    unsigned heads_;
    bool modified_ = false;
    Format format_ = Format::Smallest;
    std::vector<std::uint8_t> header_;  // the 256-byte header of the image file
    std::vector<Track> tracks_;         // cylinders x heads, head by head within a cylinder
};

}  // namespace upd765
