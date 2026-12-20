#pragma once
// GH #594 - the full-border picture: jnext's 640x256 framebuffer (the 320x256
// window, doubled across) surrounded by the strip the Next's HDMI output also
// carries (VideoTiming::hdmi_window()). Pure: no Qt, no SDL, no Emulator.
#include <cstdint>
#include <cstddef>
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

}  // namespace full_border
