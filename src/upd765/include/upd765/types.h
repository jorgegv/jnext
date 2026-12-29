// SPDX-License-Identifier: GPL-3.0-or-later
// Basic types shared by the layers of the upd765 library.
#pragma once

#include <cstdint>

namespace upd765 {

// Time, in periods of the controller's CLK pin (4 MHz in the usual 3-inch
// machines, so 1 us is 4 clocks), counted from any origin the caller picks.
// Every time the library takes or returns is one of these.
using Clock = std::uint64_t;

// "No such instant".
inline constexpr Clock kNever = ~Clock{0};

// The latest time the library works with (at 4 MHz, 73,000 years). A later one
// counts as this, which keeps every sum on a Clock from wrapping.
inline constexpr Clock kTimeLimit = Clock{1} << 63;

// Recording method of a track: FM (single density) or MFM (double density).
enum class Encoding : std::uint8_t { FM = 0, MFM = 1 };

}  // namespace upd765
