// SPDX-License-Identifier: GPL-3.0-or-later
// Private to the medium: building tracks byte by byte, finding marks, and the
// access of the image code to the private parts of Disk and Track.
#pragma once

#include <cstdint>
#include <vector>

#include "crc.h"
#include "layout.h"
#include "upd765/medium.h"

namespace upd765::detail {

struct ImageAccess {
    using Source = Track::Source;
    static std::vector<TrackByte>& bytes(Track& t) { return t.bytes_; }
    static Source& source(Track& t) { return t.source_; }
    static const Source& source(const Track& t) { return t.source_; }
    static std::vector<std::uint8_t>& header(Disk& d) { return d.header_; }
    static const std::vector<std::uint8_t>& header(const Disk& d) { return d.header_; }
    static std::vector<Track>& tracks(Disk& d) { return d.tracks_; }
    using Region = Track::Region;
    static std::vector<Region>& regions(Track& t) { return t.regions_; }
    static void set_offset_info(Disk& d, bool on) { d.offset_info_ = on; }
    static bool offset_info(const Disk& d) { return d.offset_info_; }
    static void set_format(Disk& d, Format f) { d.format_ = f; }
    static void set_modified(Disk& d, bool m) { d.modified_ = m; }
};

// Is there an address mark whose first sync byte (FM: mark byte) is at unit i?
// Gives the mark byte. MFM needs exactly the three A1 just before it.
inline bool mark_at(const Track& track, std::uint32_t i, bool mfm, std::uint8_t& value)
{
    const auto sync = [&](std::uint32_t at) {
        const TrackByte b = track.at(at);
        return b.value == 0xA1 && (b.flags & (kMark | kFm | kFmTail)) == kMark;
    };
    if (!mfm) {
        const TrackByte b = track.at(i);
        value = b.value;
        return (b.flags & (kMark | kFm)) == (kMark | kFm);
    }
    if (!sync(i) || !sync(i + 1) || !sync(i + 2) || sync(i + 3))
        return false;
    value = track.at(i + 3).value;
    return true;
}

// Appends the parts of a track in one encoding. The track never grows past
// Track::kMaxBytes: what does not fit is dropped and `overflowed` is set.
class TrackBuilder {
public:
    explicit TrackBuilder(bool mfm) : mfm_(mfm), lay_(layout(mfm)) {}
    std::vector<TrackByte> out;
    bool overflowed = false;

    std::uint32_t units() const { return static_cast<std::uint32_t>(out.size()); }
    std::uint32_t unit() const { return mfm_ ? 1 : 2; }  // units per byte

    void byte(std::uint8_t value, std::uint8_t flags = 0)
    {
        if (units() + unit() > Track::kMaxBytes) {
            overflowed = true;
            return;
        }
        if (out.empty())
            out.reserve(Track::kMaxBytes);  // one allocation per track
        if (mfm_) {
            out.push_back({value, flags});
        } else {
            out.push_back({value, static_cast<std::uint8_t>(flags | kFm)});
            out.push_back({0, kFmTail});
        }
        crc_ = crc_byte(crc_, value);
    }
    void fill(std::uint32_t count, std::uint8_t value)
    {
        for (std::uint32_t i = 0; i < count; ++i)
            byte(value);
    }
    void gap(std::uint32_t count) { fill(count, lay_.gap_byte); }
    // Sync, mark and the start of the CRC.
    void mark(std::uint8_t value)
    {
        fill(lay_.sync, 0);
        for (std::uint32_t i = 0; i < lay_.marks; ++i)
            byte(0xA1, kMark);
        crc_ = crc_sync(mfm_);
        byte(value, mfm_ ? std::uint8_t{0} : std::uint8_t{kMark});
    }
    void crc(bool bad)
    {
        const std::uint16_t c = static_cast<std::uint16_t>(bad ? ~crc_ : crc_);
        byte(static_cast<std::uint8_t>(c >> 8));
        byte(static_cast<std::uint8_t>(c));
    }
    // GAP4a, index mark and GAP1; or the shortest start a full track can have.
    void preamble(bool full)
    {
        if (!full) {
            gap(16);
            return;
        }
        gap(lay_.gap4a);
        fill(lay_.sync, 0);
        for (std::uint32_t i = 0; i < lay_.marks; ++i)
            byte(0xC2, kMark);
        byte(0xFC, mfm_ ? std::uint8_t{0} : std::uint8_t{kMark});
        gap(lay_.gap1);
    }
    // Lengths in bytes.
    std::uint32_t preamble_length(bool full) const
    {
        return full ? lay_.gap4a + lay_.sync + lay_.marks + 1 + lay_.gap1 : 16;
    }
    std::uint32_t id_length() const { return lay_.sync + lay_.marks + 1 + 4 + 2 + lay_.gap2; }
    std::uint32_t data_length(std::uint32_t bytes) const
    {
        return lay_.sync + lay_.marks + 1 + bytes + 2;
    }

private:
    bool mfm_;
    const TrackLayout& lay_;
    std::uint16_t crc_ = 0;
};

}  // namespace upd765::detail
