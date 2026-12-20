#pragma once

// The decisions behind the OpenGL CRT display filter (doc/design/CRT-GL-FILTER.md).
//
// Pure: no Qt, no OpenGL, no I/O — so every rule here is pinned row by row in
// test/gui/crt_shader_policy_test.cpp without a GPU, a display or a context.
// The widget that uses them (gui/crt_gl_overlay.cpp) can only be exercised on
// a machine with OpenGL; these rules are the part that must be right everywhere.

#include <algorithm>
#include <cstddef>
#include <cstdint>

namespace crt_shader {

/// Which crtemu preset is drawn. The numbers are persisted (app_config) and
/// shown in Preferences, and match crtemu_type_t (TV=0, PC=1, LITE=2) so the
/// overlay can hand the value straight through — pinned by CRT-POL-02.
enum class Style : int {
    Tv   = 0,   ///< full effect: curvature, bloom, scanlines, shadow mask, noise
    Pc   = 1,   ///< flatter monitor: scanlines and mask, little curvature
    Lite = 2,   ///< scanlines only: the "Soft scanlines" choice (GPU)
};

inline constexpr int STYLE_COUNT   = 3;
inline constexpr Style STYLE_DEFAULT = Style::Tv;

/// Persisted value -> style. Anything out of range (a hand-edited or newer
/// config) yields the default rather than an invalid enum that crtemu_create()
/// would index a shader table with.
constexpr Style style_from_int(int v) {
    return (v >= 0 && v < STYLE_COUNT) ? static_cast<Style>(v) : STYLE_DEFAULT;
}

/// What the display shows after start-up: the shader, the soft scanlines or nothing.
enum class Effect { Off, Scanlines, Shader };

/// The one start-up rule, shared by the Qt window (MainWindow::apply_startup_config and
/// its runtime-failure path) and the browser build. The shader wins over the scanlines;
/// a shader that cannot run (`shader_ok` false) continues as the scanlines when the style
/// is the soft one ("Soft scanlines") or when the plain scanlines are also asked, else
/// the display is plain.
constexpr Effect resolve(bool filter, bool shader, Style style, bool shader_ok) {
    if (shader && shader_ok) return Effect::Shader;
    if (filter || (shader && style == Style::Lite)) return Effect::Scanlines;
    return Effect::Off;
}

/// A GL viewport rectangle (origin bottom-left).
struct GlRect { int x, y, w, h; };

/// SDL's letterbox rectangle (origin top-left, output pixels) as a GL viewport on a
/// drawing buffer `out_h` rows high: the filtered picture then occupies exactly the
/// rectangle the unfiltered one does.
constexpr GlRect gl_viewport(int x, int y, int w, int h, int out_h) {
    return GlRect{x, out_h - y - h, w, h};
}

/// The colour modulation and the colour outside the curved screen the display passes
/// to crtemu_present(): no modulation, black.
inline constexpr uint32_t PRESENT_MODULATE = 0xffffffffu;
inline constexpr uint32_t PRESENT_BORDER   = 0xff000000u;

/// The largest integer scale at which NATIVE_W x DISPLAY_H fits a physical
/// pw x ph, never below 1. This is the fullscreen rule EmulatorWidget::prescale()
/// has always used (G104 Phase 7: an integer scale keeps the pixels square);
/// the GL overlay is placed by the SAME function, so the filtered picture and
/// the unfiltered one occupy the identical rectangle.
constexpr int fullscreen_scale(int pw, int ph, int native_w, int display_h) {
    if (native_w <= 0 || display_h <= 0) return 1;
    return std::max(1, std::min(pw / native_w, ph / display_h));
}

/// GH #594 -- the rectangle the fullscreen picture occupies in a physical
/// pw x ph screen: x, y, w, h. A picture of native_w x display_h is drawn
///  - `fit` off: at the largest whole-number scale (fullscreen_scale(), the
///    default: square pixels, black bars);
///  - `fit` on: at the largest size of the SAME aspect ratio, so it fills the
///    screen on one axis whatever its resolution.
/// Centred either way. Degenerate sizes give the 1x rectangle at the origin.
struct FsRect { int x, y, w, h; };
constexpr FsRect fullscreen_rect(int pw, int ph, int native_w, int display_h, bool fit) {
    if (native_w <= 0 || display_h <= 0) return FsRect{0, 0, std::max(native_w, 0), std::max(display_h, 0)};
    int tw = 0, th = 0;
    if (!fit) {
        const int s = fullscreen_scale(pw, ph, native_w, display_h);
        tw = native_w * s;
        th = display_h * s;
    } else if (static_cast<long long>(pw) * display_h <= static_cast<long long>(ph) * native_w) {
        tw = pw;                                                   // width-limited
        th = static_cast<int>(static_cast<long long>(pw) * display_h / native_w);
    } else {
        th = ph;                                                   // height-limited
        tw = static_cast<int>(static_cast<long long>(ph) * native_w / display_h);
    }
    return FsRect{(pw - tw) / 2, (ph - th) / 2, tw, th};
}

/// Convert one ARGB32 framebuffer (what the emulator produces: 0xAARRGGBB as a
/// native-endian word) into the word crtemu uploads as GL_RGBA/GL_UNSIGNED_BYTE
/// (R first in memory, i.e. 0xAABBGGRR on a little-endian host). Without this the
/// red and blue channels arrive swapped. `dst` may not alias `src` partially;
/// full aliasing (in place) is fine.
inline void argb_to_abgr(const uint32_t* src, uint32_t* dst, std::size_t n) {
    for (std::size_t i = 0; i < n; ++i) {
        const uint32_t p = src[i];
        dst[i] = (p & 0xFF00FF00u) | ((p >> 16) & 0xFFu) | ((p & 0xFFu) << 16);
    }
}

}  // namespace crt_shader
