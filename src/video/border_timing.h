#pragma once
// GH #642 - where a port 0xFE write first shows in the picture. Pure integer
// arithmetic: no Qt, no SDL, no Emulator, so it is tested on its own.
//
// The ULA samples the border colour once per 8-pixel cell: attr_reg takes
// border_clr on `sload`, hc_ula(3:0) = 0xC or 0x4 (zxula.vhd:368-380, load at
// :429, border_clr = "00" & border & border at :418). On Pentagon timing it is
// sampled on every CLK_14 edge (:443-448), i.e. per framebuffer column. The
// write reaches the ULA through port_fe_reg (CLK_28 edge of the IORQ/WR cycle,
// zxnext.vhd:3587-3594) and port_fe_border (falling CLK_CPU edge,
// zxnext.vhd:3601-3605).
#include <cstdint>

namespace border_timing {

/// A position in the extended border space: `row` in framebuffer-row space
/// (raw line - vblank_top), `x` in framebuffer columns (14 MHz).
struct BorderPos { int row; int x; };

/// Extent of the space the HDMI strip around the framebuffer needs.
constexpr int kRowMin = -32, kRowMax = 288;   ///< rows [kRowMin, kRowMax)
constexpr int kXMin   = -48, kXMax   = 688;   ///< columns [kXMin, kXMax)

inline int floor_div(int64_t a, int64_t b)
{
    int64_t q = a / b;
    if ((a % b != 0) && ((a < 0) != (b < 0))) --q;
    return static_cast<int>(q);
}

/// First (row, x) from which a write shows.
///  - e: master cycles from the frame start to the write's bus request edge;
///  - cpu_divisor: master cycles per CPU clock (8, 4, 2, 1);
///  - cycles_per_line: master cycles per raw line;
///  - min_hactive: VHDL c_min_hactive; vblank_top: raw lines above row 0.
/// Non-Pentagon: x is a multiple of 16 (the cell's first column). Pentagon: the
/// first column. A write shows when `e + D < S`, S the sample instant (a tie
/// is not visible: the CLK_14 edge samples first), D = max(cpu_divisor/2, 1).
inline BorderPos write_pos(int64_t e, int cpu_divisor, int cycles_per_line,
                           int min_hactive, int vblank_top, bool pentagon)
{
    const int D = cpu_divisor / 2 > 1 ? cpu_divisor / 2 : 1;
    const int64_t t = e + D;
    const int line = floor_div(t, cycles_per_line);
    const int64_t off = t - static_cast<int64_t>(line) * cycles_per_line;
    // Sample instant of framebuffer column 0's cell: raw hc c_min_hactive - 31
    // (phc = -32, zxula_timing.vhd:476-490), one CLK_14 edge (2 master cycles)
    // into the raw hc period.
    const int64_t base = 4 * static_cast<int64_t>(min_hactive - 31) + 2;
    const int x = pentagon ? floor_div(off - base, 2) + 1
                           : 16 * (floor_div(off - base, 32) + 1);
    return { line - vblank_top, x };
}

}  // namespace border_timing
