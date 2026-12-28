// SPDX-License-Identifier: GPL-3.0-or-later
// The IBM System 34 (MFM) and 3740 (FM) track layouts (NEC87 5-19 fig. 3),
// shared by the controller, which writes them, and the medium, which builds
// and decodes them. Lengths in bytes of the encoding in use.
#pragma once

#include <cstdint>

namespace upd765::detail {

struct TrackLayout {
    std::uint32_t gap4a, sync, marks, gap1;  // start of the track
    std::uint32_t gap2;                      // between the ID field and the data sync
    std::uint8_t gap_byte;
};

// marks = the number of sync bytes before a mark byte.
inline constexpr TrackLayout kMfmLayout{80, 12, 3, 50, 22, 0x4E};
inline constexpr TrackLayout kFmLayout{40, 6, 0, 26, 11, 0xFF};

inline constexpr const TrackLayout& layout(bool mfm) { return mfm ? kMfmLayout : kFmLayout; }

// The data mark's first sync byte begins this many bytes after the ID's CRC
// (measured, 6128 P44, MFM). FM: the same scaled, our choice.
inline constexpr std::uint32_t kMarkOpenMfm = 29, kMarkCloseMfm = 41;
inline constexpr std::uint32_t kMarkOpenFm = 14, kMarkCloseFm = 20;

// Sector length for a size code; codes over 8 count as 8 (EDSKX).
inline constexpr std::uint32_t sector_length(unsigned n) { return 128u << (n > 8 ? 8 : n); }

}  // namespace upd765::detail
