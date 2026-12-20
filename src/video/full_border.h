#pragma once
// GH #594 - the full-border picture: jnext's 640x256 framebuffer (the 320x256
// window, doubled across) surrounded by the strip the Next's HDMI output also
// carries (VideoTiming::hdmi_window()). Pure: no Qt, no SDL, no Emulator.
#include <cstdint>
#include <cstddef>
#include <vector>
#include "video/timing.h"

namespace full_border {

constexpr int FB_W = 640;   ///< framebuffer width (Renderer::FB_WIDTH)
constexpr int FB_H = 256;   ///< framebuffer height (Renderer::FB_HEIGHT)

/// Output size for a window. The window is in 7 MHz pixels, the picture on
/// the 640 grid, so each horizontal strip is doubled.
inline int out_width(const HdmiWindow& w)  { return FB_W + 2 * (w.left + w.right); }
inline int out_height(const HdmiWindow& w) { return FB_H + w.top + w.bottom; }

/// Build the picture into @p out (out_width x out_height ARGB cells).
///  - @p fb      the 640x256 framebuffer;
///  - @p outer   one ARGB border colour per OUTPUT row (out_height entries);
///  - @p hidden  fast boot hides the screen: the whole picture is black.
/// Output row r is raw line ymin + r, framebuffer row r - top: rows that fall
/// outside the framebuffer are all border, a negative top/bottom (60 Hz HDMI)
/// crops framebuffer rows. The strips left and right of a framebuffer row are
/// that row's own border colour.
inline void compose(const uint32_t* fb, const uint32_t* outer, const HdmiWindow& w,
                    bool hidden, uint32_t* out)
{
    const int ow = out_width(w), oh = out_height(w);
    if (hidden) {
        for (size_t i = 0; i < static_cast<size_t>(ow) * static_cast<size_t>(oh); ++i)
            out[i] = 0xFF000000u;
        return;
    }
    const int lx = 2 * w.left;
    for (int r = 0; r < oh; ++r) {
        uint32_t* row = out + static_cast<size_t>(r) * static_cast<size_t>(ow);
        const int fr = r - w.top;
        if (fr < 0 || fr >= FB_H) {
            for (int x = 0; x < ow; ++x) row[x] = outer[r];
            continue;
        }
        for (int x = 0; x < lx; ++x) row[x] = outer[r];
        const uint32_t* src = fb + static_cast<size_t>(fr) * FB_W;
        for (int x = 0; x < FB_W; ++x) row[lx + x] = src[x];
        for (int x = lx + FB_W; x < ow; ++x) row[x] = outer[r];
    }
}

/// GH #642 - a border colour change inside an HDMI row: from framebuffer
/// column @p x (negative = left of the window) to the row's next segment.
/// Segments of one row are contiguous and in x order.
struct Segment { int16_t row; int16_t x; uint32_t argb; };

/// Paint the strips of @p out (made by compose()) with their segments: the
/// framebuffer columns of a framebuffer row stay what compose() put there.
inline void apply_segments(const std::vector<Segment>& segs, const HdmiWindow& w,
                           uint32_t* out)
{
    const int ow = out_width(w);
    const int lx = 2 * w.left;
    for (size_t i = 0; i < segs.size(); ++i) {
        const Segment& s = segs[i];
        const int fr = s.row - w.top;
        const bool in_window = fr >= 0 && fr < FB_H;
        int x0 = s.x + lx; if (x0 < 0) x0 = 0;
        int x1 = ow;
        if (i + 1 < segs.size() && segs[i + 1].row == s.row) {
            x1 = segs[i + 1].x + lx;
            if (x1 > ow) x1 = ow;
        }
        uint32_t* row = out + static_cast<size_t>(s.row) * static_cast<size_t>(ow);
        for (int x = x0; x < x1; ++x) {
            if (in_window && x >= lx && x < lx + FB_W) continue;
            row[x] = s.argb;
        }
    }
}

}  // namespace full_border
