// ===========================================================================
// Full border picture (GH #594): the pure compose, src/video/full_border.h.
//
// No Qt, no SDL, no Emulator: a 640x256 framebuffer, the strip colours per
// output row and an HdmiWindow go in, the shown picture comes out. The windows
// are the ones VideoTiming::hdmi_window() gives (videotiming_test HDMIW-01..07),
// from zxula_timing.vhd c_hdmi_*; the oracle for each row is the geometry
// they define: output row r is raw line ymin + r, framebuffer row r - top, the
// framebuffer starts 2*left columns in (the framebuffer is the 7 MHz window
// doubled across), and a negative top/bottom is HDMI cropping rows.
//
// The integration with the real compositor (what the strip colours ARE) is
// compositor_integration_test FBRD-01..11.
//
// Run: ./build/test/full_border_test
// ===========================================================================
#include "video/full_border.h"
#include "../row_id.h"

#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

namespace {

int g_total = 0, g_pass = 0, g_fail = 0;

void check(const char* id, const char* desc, bool cond, const std::string& detail = {}) {
    report_row_id(id);
    ++g_total;
    if (cond) {
        ++g_pass;
        std::printf("  PASS %s: %s\n", id, desc);
    } else {
        ++g_fail;
        std::printf("  FAIL %s: %s", id, desc);
        if (!detail.empty()) std::printf(" [%s]", detail.c_str());
        std::printf("\n");
    }
}

// A framebuffer whose every pixel is unique: row in the high half, column in the low.
std::vector<uint32_t> make_fb() {
    std::vector<uint32_t> fb(static_cast<size_t>(full_border::FB_W) * full_border::FB_H);
    for (int y = 0; y < full_border::FB_H; ++y)
        for (int x = 0; x < full_border::FB_W; ++x)
            fb[static_cast<size_t>(y) * full_border::FB_W + x] =
                0xFF000000u | (static_cast<uint32_t>(y) << 12) | static_cast<uint32_t>(x);
    return fb;
}

// One distinct colour per output row, outside the framebuffer's colour range.
std::vector<uint32_t> make_outer(int rows) {
    std::vector<uint32_t> o(static_cast<size_t>(rows));
    for (int r = 0; r < rows; ++r) o[static_cast<size_t>(r)] = 0xFE000000u | static_cast<uint32_t>(r * 3 + 1);
    return o;
}

std::vector<uint32_t> run(const HdmiWindow& w, bool hidden = false) {
    const auto fb = make_fb();
    const int ow = full_border::out_width(w), oh = full_border::out_height(w);
    const auto outer = make_outer(oh);
    std::vector<uint32_t> out(static_cast<size_t>(ow) * oh, 0xDEADBEEFu);
    full_border::compose(fb.data(), outer.data(), w, hidden, out.data());
    return out;
}

}  // namespace

int main() {
    std::printf("Full border picture (GH #594)\n");
    std::printf("=========================================================================\n\n");

    const HdmiWindow w50{16, 24, 16, 16, 16, 303};   // 48K / 128K / +3 at 50 Hz: zxula_timing.vhd:274-277, :208-211
    const HdmiWindow w60{16, 24, -8, -8, 16, 255};   // 60 Hz: ymax 255, vact 40 (:302-305, :242-245)
    const HdmiWindow wpe{20, 20, 24, 8, 24, 311};    // Pentagon: :172-175

    check("FBC-01", "the 50 Hz window gives a 720x288 picture, the 60 Hz one 720x240, Pentagon 720x288",
          full_border::out_width(w50) == 720 && full_border::out_height(w50) == 288 &&
          full_border::out_width(w60) == 720 && full_border::out_height(w60) == 240 &&
          full_border::out_width(wpe) == 720 && full_border::out_height(wpe) == 288);

    {
        const auto out = run(w50);
        const auto fb = make_fb();
        const auto outer = make_outer(288);
        const int W = 720;
        bool ok = out[static_cast<size_t>(16) * W + 32] == fb[0];   // fb(0,0) at (32,16)
        for (int r = 16; r < 16 + 256 && ok; ++r) {
            for (int x = 0; x < 32; ++x)  ok = ok && out[static_cast<size_t>(r) * W + x] == outer[static_cast<size_t>(r)];
            for (int x = 672; x < 720; ++x) ok = ok && out[static_cast<size_t>(r) * W + x] == outer[static_cast<size_t>(r)];
        }
        check("FBC-02", "50 Hz: framebuffer (0,0) lands at output (32,16); columns 0..31 and 672..719 of each framebuffer row are that row's strip colour",
              ok);
    }
    {
        const auto out = run(w60);
        const auto fb = make_fb();
        const int W = 720;
        // 240 rows: output row 0 is framebuffer row 8; framebuffer rows 0..7 and 248..255 are cropped.
        bool ok = out[32] == fb[static_cast<size_t>(8) * 640];
        ok = ok && out[static_cast<size_t>(239) * W + 32] == fb[static_cast<size_t>(247) * 640];
        ok = ok && out[static_cast<size_t>(239) * W + 32 + 639] == fb[static_cast<size_t>(247) * 640 + 639];
        check("FBC-03", "60 Hz: 720x240, output row 0 is framebuffer row 8 and the last row is framebuffer row 247 (8 rows cropped each side)",
              ok);
    }
    {
        const auto out = run(w50);
        const auto outer = make_outer(288);
        const int W = 720;
        bool ok = true;
        for (int r = 0; r < 288; ++r) {
            if (r >= 16 && r < 272) continue;   // framebuffer rows: strips only, FBC-02
            for (int x = 0; x < W; ++x) ok = ok && out[static_cast<size_t>(r) * W + x] == outer[static_cast<size_t>(r)];
        }
        check("FBC-04", "50 Hz: output rows 0..15 and 272..287 are uniformly that row's own strip colour, distinct per row",
              ok && outer[0] != outer[1] && outer[272] != outer[273]);
    }
    {
        const auto out = run(wpe);
        const auto fb = make_fb();
        const int W = 720;
        check("FBC-05", "Pentagon (20/20, 24/8): framebuffer (0,0) lands at output (40,24) and the picture is 720x288",
              out[static_cast<size_t>(24) * W + 40] == fb[0] &&
              out[static_cast<size_t>(24) * W + 40 + 639 + 0] == fb[639] &&
              out[static_cast<size_t>(24 + 255) * W + 40] == fb[static_cast<size_t>(255) * 640] &&
              out.size() == static_cast<size_t>(720) * 288);
    }
    {
        const auto out = run(w50, /*hidden=*/true);
        bool ok = true;
        for (uint32_t p : out) ok = ok && p == 0xFF000000u;
        check("FBC-06", "a hidden picture (fast boot, GH #544) is black everywhere, strips included", ok);
    }
    {
        const auto out = run(w50);
        const auto fb = make_fb();
        bool ok = true;
        for (int y = 0; y < 256 && ok; ++y)
            for (int x = 0; x < 640; ++x)
                if (out[static_cast<size_t>(y + 16) * 720 + 32 + x] != fb[static_cast<size_t>(y) * 640 + x]) { ok = false; break; }
        check("FBC-07", "50 Hz: the framebuffer area of the picture is the framebuffer, byte for byte", ok);
    }

    std::printf("\nTotal: %4d  Passed: %4d  Failed: %4d  Skipped: %4d\n", g_total, g_pass, g_fail, 0);
    return g_fail == 0 ? 0 : 1;
}
