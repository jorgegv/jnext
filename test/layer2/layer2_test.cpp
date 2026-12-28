// Layer 2 Compliance Test Runner — VHDL-derived rewrite
// =====================================================
//
// Every expected value below is justified by an inline citation to the
// authoritative VHDL sources at
//   cores/zxnext/src/
// in the form "// VHDL: <file>:<line>  <short rationale>".
//
// This file replaces the previous Layer 2 test suite that was flagged as
// coverage theatre (see doc/testing/LAYER2-TEST-PLAN-DESIGN.md retraction
// notice). Tests are grouped and named by the plan's G<group>-<id> IDs.
//
// Scope note — what is NOT tested here (and why):
//   The C++ Layer2 class (src/video/layer2.h) is a pure pixel generator.
//   The port 0x123B bit-map, the NR 0x69 enable alias, NR register read-
//   back, NR 0x18 clip auto-index, NR 0x1C reset, NR 0x4A fallback-colour
//   compositing, and the one-pixel `layer2_en_qq` latch all live in other
//   subsystems (port dispatch, NextREG bank, compositor). Plan IDs that
//   depend on those subsystems are explicitly listed as DEFERRED below and
//   belong to the integration / full-machine test tier rather than this
//   unit test. This mirrors the structure already used by dma_test.cpp.
//
// VHDL DISAGREEMENT flagged for Task 3 backlog:
//   layer2.vhd:172-173 specifies
//     layer2_bank_eff = (('0' & active_bank(6:4)) + 1) & active_bank(3:0)
//   i.e. a `+1` added to the top 3 bits of NR 0x12. The C++
//   compute_ram_addr() in src/video/layer2.cpp:52 uses `active_bank +
//   sub_bank` with no such transform. Group G7 tests below assert the VHDL
//   identity and will FAIL until the emulator is fixed; that is intentional
//   (the tests are the specification, not the implementation).

#include "video/layer2.h"
#include "video/palette.h"
#include "video/renderer.h"
#include "memory/ram.h"
#include "memory/rom.h"
#include "memory/mmu.h"
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>
#include "../row_id.h"

// ── Test infrastructure (same style as dma_test.cpp) ─────────────────────

static int g_pass = 0;
static int g_fail = 0;
static int g_total = 0;
static std::string g_group;

struct TestResult {
    std::string group;
    std::string id;
    std::string description;
    bool        passed;
    std::string detail;
};

static std::vector<TestResult> g_results;

static void set_group(const char* name) { g_group = name; }

static void check(const char* id, const char* desc, bool cond,
                  const char* detail = "") {
    report_row_id(id);
    g_total++;
    TestResult r{ g_group, id, desc, cond, detail };
    g_results.push_back(r);
    if (cond) {
        g_pass++;
    } else {
        g_fail++;
        printf("  FAIL %s: %s", id, desc);
        if (detail[0]) printf(" [%s]", detail);
        printf("\n");
    }
}

// skip() records a plan row as unreachable on the Layer2 unit surface.
// Does NOT affect g_pass/g_fail counters (same semantic as copper_test.cpp
// and the other Phase 2 rewrites). Printed at the end of a run so the
// row is visible in the binary's SKIP section, and picked up by the
// traceability matrix extractor via its first-arg string literal.
static std::vector<std::pair<const char*, const char*>> g_skips;

static char g_buf[512];
#define DETAIL(...) (snprintf(g_buf, sizeof(g_buf), __VA_ARGS__), g_buf)

// ── Helpers ──────────────────────────────────────────────────────────────
//
// Narrow 256x192 display-area row mapping (layer2.cpp render_scanline):
//   The canonical 640-wide framebuffer (G104 Phase 1) places the 256-mode
//   Layer 2 image at DISP_X = 64 (left border = 64 cells) and pixel-doubles
//   each source column into two adjacent destination cells. Single-pixel
//   probes use `buf[DISP_X_NARROW + 2*x]` for the LEFT cell of the doubled
//   pair (or just `buf[DISP_X_NARROW + 2*x + 1]` for the right cell);
//   DISP_Y is unchanged at 32.
static constexpr int DISP_X_NARROW = 64;  // src/video/layer2.cpp (G104 Phase 3)
static constexpr int DISP_Y_NARROW = 32;  // src/video/layer2.cpp
static constexpr int BUF_WIDTH     = 640;

// Compute the RAM byte address that the VHDL bank-transform should read.
// This is the VHDL oracle (layer2.vhd:172-175), not the current C++ impl.
// active_bank is NR 0x12 (7 bits). l2_addr is the 17/18-bit layer-2 linear
// address computed by layer2.vhd:160.
static uint32_t vhdl_ram_addr(uint8_t active_bank, uint32_t l2_addr) {
    // VHDL: layer2_bank_eff = (('0' & bank(6:4)) + 1) & bank(3:0)   (8-bit)
    // So `eff_bank_16k` is an SRAM 16K page number.
    uint8_t top3  = (active_bank >> 4) & 0x07;
    uint8_t low4  = active_bank & 0x0F;
    uint8_t eff   = static_cast<uint8_t>(((top3 + 1) & 0x0F) << 4) | low4;
    // layer2_addr_eff = (eff_bank & addr(16:14)) & addr(13:0)
    uint32_t sub_bank = (l2_addr >> 14) & 0x07;
    uint32_t off14    = l2_addr & 0x3FFFu;
    return (static_cast<uint32_t>(eff) + sub_bank) * 16384u + off14;
}

// Mirror of the currently-implemented (possibly buggy) C++ addressing used
// by Layer2::render_scanline. We use this to *populate* RAM so that, under
// the current emulator behaviour, a given l2_addr produces a given byte.
// Tests that care about the VHDL bank-transform (G7-01..G7-03) also write
// the same bytes into the vhdl_ram_addr() location; if the emulator ever
// gets fixed, the cross-check in those tests will still pass. Tests that
// expose the disagreement read from the vhdl_ram_addr() location only.
static uint32_t cpp_ram_addr(uint8_t active_bank, uint32_t l2_addr) {
    uint32_t sub_bank = (l2_addr >> 14) & 0x07;
    uint32_t off14    = l2_addr & 0x3FFFu;
    return (static_cast<uint32_t>(active_bank) + sub_bank) * 16384u + off14;
}

// Write a byte into RAM at *both* the C++ and the VHDL computed addresses
// for a given (bank, l2_addr). Under a correct bank transform the two
// addresses coincide; under the current C++ bug they differ, and the
// emulator will still pick up the value because we wrote to both.
// Tests that specifically probe the bank transform use write_vhdl_only().
static void write_both(Ram& ram, uint8_t bank, uint32_t l2_addr, uint8_t v) {
    ram.write(cpp_ram_addr(bank, l2_addr),  v);
    ram.write(vhdl_ram_addr(bank, l2_addr), v);
}

// Fill the 256x192 narrow-mode VRAM with a row-major pattern. Pattern
// function takes (x, y) and returns the byte to write.
template <typename F>
static void fill_256x192(Ram& ram, uint8_t bank, F pat) {
    for (int y = 0; y < 192; ++y)
        for (int x = 0; x < 256; ++x) {
            uint32_t addr = static_cast<uint32_t>(y) * 256u + static_cast<uint32_t>(x);
            write_both(ram, bank, addr, pat(x, y));
        }
}

// Fill the 320x256 wide-mode VRAM with a column-major pattern.
template <typename F>
static void fill_320x256(Ram& ram, uint8_t bank, F pat) {
    for (int x = 0; x < 320; ++x)
        for (int y = 0; y < 256; ++y) {
            uint32_t addr = static_cast<uint32_t>(x) * 256u + static_cast<uint32_t>(y);
            write_both(ram, bank, addr, pat(x, y));
        }
}

// Fill the 640x256 4-bit VRAM. Each byte holds 2 pixels (high=left).
template <typename F>
static void fill_640x256(Ram& ram, uint8_t bank, F pat) {
    for (int col = 0; col < 320; ++col)
        for (int y = 0; y < 256; ++y) {
            uint32_t addr = static_cast<uint32_t>(col) * 256u + static_cast<uint32_t>(y);
            write_both(ram, bank, addr, pat(col, y));
        }
}

// Render a scanline at the given framebuffer row.
//
// G104 Phase 3: render_scanline always emits 640 (the legacy `render_width`
// argument is gone). Tests that previously distinguished 320 vs 640 calls
// now share a single path; res-2/3 (640×256 4bpp) is native, res-0/1 are
// pixel-doubled into the same 640-wide buffer.
// GH #163: the active L2 palette bank (NR 0x43 b2) is a render-time
// PARAMETER now, not something render_scanline reads back off the palette —
// the renderer feeds it the per-scanline-replayed selector. This helper
// stands in for the renderer, so it passes the live NR 0x43 b2 value, which
// is what these single-row tests set up with select_l2_palette().
static void render_row(const Layer2& l2, Ram& ram, PaletteManager& pal,
                       uint32_t* buf, int fb_row) {
    memset(buf, 0, sizeof(uint32_t) * BUF_WIDTH);
    l2.render_scanline(buf, fb_row, ram, pal, pal.global_transparency(),
                       /*rom_in_sram=*/false, /*priority_dst=*/nullptr,
                       pal.active_layer2_palette());
}

// Render a scanline with the Next-mode SRAM mapping ENGAGED
// (`rom_in_sram = true`).
//
// This is the only call shape under which the VHDL bank transform at
// layer2.vhd:172 is observable: it is the flag that tells the renderer the
// CPU-side MMU is also serving ROM out of the shared SRAM, which is the
// hardware condition the unconditional `+1` on the bank's high nibble
// exists to skip past. `render_row` above passes false and therefore reads
// the untransformed bank, which is why every other row in this file writes
// its VRAM through `write_both()`.
static void render_row_sram(const Layer2& l2, Ram& ram, PaletteManager& pal,
                            uint32_t* buf, int fb_row) {
    memset(buf, 0, sizeof(uint32_t) * BUF_WIDTH);
    l2.render_scanline(buf, fb_row, ram, pal, pal.global_transparency(),
                       /*rom_in_sram=*/true, /*priority_dst=*/nullptr,
                       pal.active_layer2_palette());
}

// Program a single palette entry (8-bit RRRGGGBB) into the currently-active
// Layer 2 palette (NR 0x43[2] drives active_l2_second_).
static void set_l2_palette_8bit(PaletteManager& pal, uint8_t idx, uint8_t rgb8) {
    // NR 0x43: target = LAYER2_FIRST (001 in bits 6:4), clear bit2 so writes
    // and display both go to palette 0. (Bit 2 = active, bits 6:4 = target;
    // for simple unit tests we keep them aligned.) VHDL: zxnext.vhd:5392.
    pal.write_control(0x10);  // target = LAYER2_FIRST, active_l2_second=0
    pal.set_index(idx);
    pal.write_8bit(rgb8);
}

static void set_l2_palette_8bit_second(PaletteManager& pal, uint8_t idx, uint8_t rgb8) {
    // target = LAYER2_SECOND (101 in bits 6:4) = 0x50; active_l2_second=1
    pal.write_control(0x54);
    pal.set_index(idx);
    pal.write_8bit(rgb8);
}

// Convenience: force the Layer 2 active palette select (NR 0x43[2]).
static void select_l2_palette(PaletteManager& pal, bool second) {
    // Keep target = LAYER2_FIRST so subsequent writes still go somewhere
    // sensible; only bit 2 (active select) matters for rendering.
    pal.write_control(second ? 0x14 : 0x10);
}

// Produce a dummy known-opaque palette entry: any 8-bit RGB that does not
// match NR 0x14 (default 0xE3). We use 0x40.
static constexpr uint8_t OPAQUE_RGB   = 0x40;

// =========================================================================
// Group 1 — Reset defaults
// =========================================================================
//
// Only the fields exposed by Layer2::reset() are directly observable from
// this unit test. NR 0x14 / NR 0x4A / NR 0x70 / NR 0x71 / port 0x123B
// read-backs live outside the Layer2 class and are covered at the
// integration tier. The defaults we *can* observe are asserted here
// against their explicit VHDL lines.
//
//   G1-01 NR 0x12 = 0x08         — observed via Layer2::active_bank()
//   G1-02 NR 0x13 = 0x0B         — observed via Layer2::shadow_bank()
//   G1-09 NR 0x70 = 0x00         — observed via Layer2::resolution()==0
//                                   and via is_wide()==false
//   G1-12 L2 off after reset     — observed via Layer2::enabled()==false
//                                   and by rendering a row: no writes
// DEFERRED (need NR/port dispatch): G1-03, G1-04, G1-05, G1-06, G1-07,
//                                   G1-08, G1-10, G1-11.
static void test_group1_reset_defaults() {
    set_group("G1 reset defaults");
    Layer2 l2; l2.reset();

    // VHDL: zxnext.vhd:4943  nr_12_layer2_active_bank := "0001000" (bank 8)
    check("G1-01", "NR 0x12 default = 8 (layer2 active bank)",
          l2.active_bank() == 8,
          DETAIL("got %u", l2.active_bank()));

    // VHDL: zxnext.vhd:4944  nr_13_layer2_shadow_bank := "0001011" (bank 11)
    check("G1-02", "NR 0x13 default = 11 (layer2 shadow bank)",
          l2.shadow_bank() == 11,
          DETAIL("got %u", l2.shadow_bank()));

    // VHDL: zxnext.vhd:5047-5048  nr_70_layer2_resolution := "00",
    //                             nr_70_layer2_palette_offset := "0000"
    check("G1-09a", "NR 0x70 default resolution = 00 (256x192)",
          l2.resolution() == 0,
          DETAIL("got %u", l2.resolution()));
    check("G1-09b", "NR 0x70 default resolution => is_wide()==false",
          l2.is_wide() == false);

    // VHDL: zxnext.vhd:3908  port_123b_layer2_en := '0'
    check("G1-12a", "Layer 2 disabled after reset",
          l2.enabled() == false);

    // VHDL: layer2.vhd:175  layer2_en = layer2_en_q AND ... ; when disabled,
    // the renderer must not emit any pixels at all. Probe every row.
    Ram ram; PaletteManager pal;
    fill_256x192(ram, 8, [](int x, int y){ (void)x; (void)y; return 0xAA; });
    uint32_t buf[BUF_WIDTH];
    bool any_written = false;
    for (int row = 0; row < 256 && !any_written; ++row) {
        render_row(l2, ram, pal, buf, row);
        for (int i = 0; i < BUF_WIDTH; ++i)
            if (buf[i] != 0) { any_written = true; break; }
    }
    check("G1-12b", "Disabled L2 writes zero pixels (VHDL layer2.vhd:175)",
          any_written == false);
}

// =========================================================================
// Group 2 — Resolution modes and address generation
// =========================================================================

static void test_group2_resolution_modes() {
    set_group("G2 resolution/address");
    Ram ram; PaletteManager pal;
    Layer2 l2; l2.reset(); l2.set_enabled(true);

    // Make the default-transparent colour 0xE3 opaque in the palette by
    // remapping entry 0xE3 to something else (0x00). Otherwise a pattern
    // that happens to produce index 0xE3 would read as transparent under
    // VHDL: zxnext.vhd:7121 (palette-RGB transparency compare).
    // For identity probing we want every index to be visible, so set NR
    // 0x14 to a value unreachable by our patterns.
    pal.set_global_transparency(0x01);  // VHDL: zxnext.vhd:5226
    // And make sure palette[0x01] does not match 0x01 so that indices in
    // our pattern that resolve to 1 are not accidentally transparent.
    set_l2_palette_8bit(pal, 0x01, 0xFC);  // any non-0x01 RGB

    // ---------- G2-01: 256x192 row-major address ----------
    // VHDL: layer2.vhd:160 (narrow)  addr = '0' & y & x
    // Pattern: byte = y XOR x.
    l2.set_control(0x00);
    fill_256x192(ram, 8, [](int x, int y){ return static_cast<uint8_t>(y ^ x); });

    uint32_t buf[BUF_WIDTH];

    // (0,0): index = 0 XOR 0 = 0
    render_row(l2, ram, pal, buf, DISP_Y_NARROW + 0);
    check("G2-01a", "narrow (0,0) = palette[0]",
          buf[DISP_X_NARROW + 0] == pal.layer2_colour(0),
          DETAIL("got 0x%08X", buf[DISP_X_NARROW + 0]));

    // (1,0): index = 0 XOR 1 = 1; pixel-doubled into dst[DISP_X_NARROW + 2*1].
    check("G2-01b", "narrow (1,0) = palette[1]",
          buf[DISP_X_NARROW + 2] == pal.layer2_colour(1),
          DETAIL("got 0x%08X", buf[DISP_X_NARROW + 2]));

    // (0,1): index = 1 XOR 0 = 1
    render_row(l2, ram, pal, buf, DISP_Y_NARROW + 1);
    check("G2-01c", "narrow (0,1) = palette[1]",
          buf[DISP_X_NARROW + 0] == pal.layer2_colour(1),
          DETAIL("got 0x%08X", buf[DISP_X_NARROW + 0]));

    // (255,191): index = 191 XOR 255 = 0x40 (64); pixel-doubled at 2*255.
    render_row(l2, ram, pal, buf, DISP_Y_NARROW + 191);
    check("G2-01d", "narrow (255,191) = palette[191 XOR 255]",
          buf[DISP_X_NARROW + 2 * 255] ==
              pal.layer2_colour(static_cast<uint8_t>(191 ^ 255)),
          DETAIL("got 0x%08X", buf[DISP_X_NARROW + 2 * 255]));

    // ---------- G2-02: row pitch is exactly 256 ----------
    // VHDL: layer2.vhd:160  stepping y by 1 advances the linear address
    // by 0x100. Two identical pixel positions sourced from row y and
    // row y+1 must differ by exactly the y XOR x change.
    render_row(l2, ram, pal, buf, DISP_Y_NARROW + 0);
    uint32_t y0_x5 = buf[DISP_X_NARROW + 2 * 5];
    render_row(l2, ram, pal, buf, DISP_Y_NARROW + 1);
    uint32_t y1_x5 = buf[DISP_X_NARROW + 2 * 5];
    check("G2-02", "narrow: y=1,x=5 differs from y=0,x=5 (row pitch acts)",
          y0_x5 != y1_x5 &&
          y0_x5 == pal.layer2_colour(5) &&
          y1_x5 == pal.layer2_colour(4),
          DETAIL("y0_x5=0x%08X y1_x5=0x%08X", y0_x5, y1_x5));

    // ---------- G2-03: narrow y>=192 is invisible ----------
    // VHDL: layer2.vhd:165  vc_valid narrow = vc_eff(8)='0' AND vc_eff(7:6)/="11"
    // i.e. rows 192..255 are killed. Fill rows 192+ with a marker; render
    // framebuffer row corresponding to src_y=192..255 and verify no L2.
    // The emulator offsets by DISP_Y_NARROW so fb rows 224+ would be the
    // "out of range" region. Render framebuffer row 224 (src_y=192):
    render_row(l2, ram, pal, buf, DISP_Y_NARROW + 192);
    bool row192_clear = true;
    for (int i = 0; i < BUF_WIDTH; ++i)
        if (buf[i] != 0) { row192_clear = false; break; }
    check("G2-03", "narrow src_y=192 produces no L2 pixels",
          row192_clear);

    // ---------- G2-05: 320x256 column-major address ----------
    // VHDL: layer2.vhd:160 (wide)  addr = x(8:0) & y(7:0)
    l2.reset(); l2.set_enabled(true);
    pal.set_global_transparency(0x01);
    set_l2_palette_8bit(pal, 0x01, 0xFC);
    l2.set_control(0x10);  // resolution = 01 (320x256)
    // Widen clip_y2 to 0xFF: VHDL default 0xBF (191) clips wide-mode rows
    // 192..255. These tests exercise address arithmetic for the full
    // 256-row span, so disable the y-clip explicitly.
    l2.set_clip_y2(0xFF);
    fill_320x256(ram, 8, [](int x, int y){ return static_cast<uint8_t>(y ^ x); });

    // G104 Phase 3: 320-mode source pixels are pixel-doubled into the
    // 640 framebuffer; source x lives at buf[2*x].
    render_row(l2, ram, pal, buf, 0);
    check("G2-05a", "wide (0,0) = palette[0]",
          buf[2 * 0] == pal.layer2_colour(0),
          DETAIL("got 0x%08X", buf[0]));
    check("G2-05b", "wide (1,0) = palette[1]",
          buf[2 * 1] == pal.layer2_colour(1),
          DETAIL("got 0x%08X", buf[2 * 1]));
    render_row(l2, ram, pal, buf, 1);
    check("G2-05c", "wide (0,1) = palette[1]",
          buf[2 * 0] == pal.layer2_colour(1),
          DETAIL("got 0x%08X", buf[0]));
    render_row(l2, ram, pal, buf, 255);
    check("G2-05d", "wide (319,255) = palette[255 XOR 319 & 0xFF]",
          buf[2 * 319] ==
              pal.layer2_colour(static_cast<uint8_t>(255 ^ (319 & 0xFF))),
          DETAIL("got 0x%08X", buf[2 * 319]));

    // ---------- G2-06: wide column pitch is 256 ----------
    // VHDL: layer2.vhd:160 wide — stepping x by 1 advances addr by 0x100.
    // For fixed y, (x=0) and (x=1) bytes must decode as bytes at offsets
    // differing by 256. Because our pattern is y^x, the indices at (0,y)
    // and (1,y) differ by exactly 1.  G104 Phase 3: probe source pixels
    // 0 and 1 at framebuffer cells 0 and 2 (each source pixel doubled).
    render_row(l2, ram, pal, buf, 10);
    check("G2-06", "wide: (0,10) and (1,10) indices differ by 1 (column pitch)",
          buf[2 * 0] == pal.layer2_colour(static_cast<uint8_t>(10)) &&
          buf[2 * 1] == pal.layer2_colour(static_cast<uint8_t>(0xA ^ 1)),
          DETAIL("b0=0x%08X b2=0x%08X", buf[2 * 0], buf[2 * 1]));

    // ---------- G2-08: wide y=255 visible ----------
    // VHDL: layer2.vhd:165 wide  vc_valid = vc_eff(8)='0' (rows 0..255).
    render_row(l2, ram, pal, buf, 255);
    // Pattern: (0,255) byte = 255 XOR 0 = 0xFF.  G104 Phase 3: source pixel
    // 0 is pixel-doubled into buf[0..1]; probe buf[0] for the left cell.
    check("G2-08", "wide y=255 row is visible",
          buf[2 * 0] == pal.layer2_colour(0xFF),
          DETAIL("got 0x%08X", buf[0]));

    // ---------- G2-09: 4-bit mode high nibble is left pixel ----------
    // VHDL: layer2.vhd:202  hires: high nibble when i_sc(1)='0' (left pixel)
    l2.reset(); l2.set_enabled(true);
    pal.set_global_transparency(0x01);
    set_l2_palette_8bit(pal, 0x01, 0xFC);
    l2.set_control(0x20);  // 640x256, palette offset 0
    // Place 0x5A at column 0, row 0. High nibble = 5, low = A.
    fill_640x256(ram, 8, [](int c, int y){ (void)c; (void)y; return 0x00; });
    write_both(ram, 8, 0u, 0x5A);  // col 0, row 0
    render_row(l2, ram, pal, buf, 0);
    check("G2-09a", "640: left pixel at (0,0) = palette[0x05] (high nibble)",
          buf[0] == pal.layer2_colour(0x05),
          DETAIL("got 0x%08X", buf[0]));
    check("G2-09b", "640: right pixel at (1,0) = palette[0x0A] (low nibble)",
          buf[1] == pal.layer2_colour(0x0A),
          DETAIL("got 0x%08X", buf[1]));

    // ---------- G2-10: 4-bit pre-offset index is only 0..15 ----------
    // VHDL: layer2.vhd:202  pixel_pre = "0000" & nibble. With offset 0 no
    // rendered index can exceed 0x0F. Verify over every byte value.
    {
        bool all_ok = true;
        int  first_bad_byte = -1;
        uint32_t first_bad_got = 0;
        uint8_t  first_bad_want = 0;
        for (int byte = 0; byte < 256; ++byte) {
            write_both(ram, 8, 0u, static_cast<uint8_t>(byte));
            render_row(l2, ram, pal, buf, 0);
            // High nibble index is byte>>4; left pixel palette index is
            // that 4-bit value with palette_offset=0 → must live in 0..15.
            uint8_t left_expected = static_cast<uint8_t>((byte >> 4) & 0x0F);
            if (buf[0] != pal.layer2_colour(left_expected)) {
                all_ok = false;
                first_bad_byte = byte;
                first_bad_got = buf[0];
                first_bad_want = left_expected;
                break;
            }
        }
        check("G2-10", "640 pre-offset left pixel ∈ palette[0..15] for all 256 byte values",
              all_ok,
              first_bad_byte < 0 ? "" :
              DETAIL("byte=0x%02X got 0x%08X want palette[0x%02X]",
                     first_bad_byte, first_bad_got, first_bad_want));
    }
}

// =========================================================================
// Group 3 — Scrolling
// =========================================================================
//
// The emulator collapses the `hc_eff = hc+1` lookahead into the address
// formula (layer2.vhd:148). G2-12 is a pipeline probe that the renderer
// intentionally aliases away — see the plan Open Questions section. We
// DEFER G2-12 and G9-06 to the cycle-accurate integration tier.
static void test_group3_scroll() {
    set_group("G3 scrolling");
    Ram ram; PaletteManager pal;
    Layer2 l2;

    auto setup_narrow = [&]() {
        l2.reset(); l2.set_enabled(true);
        l2.set_control(0x00);
        pal.set_global_transparency(0x00);   // 0x00 is the transparent key
        set_l2_palette_8bit(pal, 0x00, 0xFC); // make 0x00 opaque anyway
        // Pattern D narrow: left half (x<128) = 0x11, right half = 0x22.
        fill_256x192(ram, 8, [](int x, int y){
            (void)y; return x < 128 ? uint8_t{0x11} : uint8_t{0x22};
        });
    };

    uint32_t buf[BUF_WIDTH];

    // ---------- G3-01: narrow scroll X = 128 ----------
    // VHDL: layer2.vhd:152-154 narrow  x_pre = hc_eff + scroll_x, addr
    // uses x(7:0). With scroll=128, col 0 sources src_x=128 (right half).
    setup_narrow();
    l2.set_scroll_x_lsb(128);
    render_row(l2, ram, pal, buf, DISP_Y_NARROW + 0);
    check("G3-01a", "narrow scroll_x=128: col 0 = 0x22 (right half)",
          buf[DISP_X_NARROW + 0] == pal.layer2_colour(0x22),
          DETAIL("got 0x%08X", buf[DISP_X_NARROW + 0]));
    check("G3-01b", "narrow scroll_x=128: col 127 = 0x22",
          buf[DISP_X_NARROW + 2 * 127] == pal.layer2_colour(0x22));
    check("G3-01c", "narrow scroll_x=128: col 128 = 0x11 (wrap to left half)",
          buf[DISP_X_NARROW + 2 * 128] == pal.layer2_colour(0x11));
    check("G3-01d", "narrow scroll_x=128: col 255 = 0x11",
          buf[DISP_X_NARROW + 2 * 255] == pal.layer2_colour(0x11));

    // ---------- G3-02: narrow scroll X = 255 ----------
    // VHDL: layer2.vhd:152  x_pre = 0 + 255 = 255; src_x=255 → right half.
    setup_narrow();
    l2.set_scroll_x_lsb(255);
    render_row(l2, ram, pal, buf, DISP_Y_NARROW + 0);
    check("G3-02", "narrow scroll_x=255: col 0 = 0x22",
          buf[DISP_X_NARROW + 0] == pal.layer2_colour(0x22));

    // ---------- G3-03: narrow Y wrap with y_pre=191 ----------
    // VHDL: layer2.vhd:157  y_pre(7:6)="10" at 191, no +1 branch.
    // Pattern E narrow: top half (y<96) = 0x11, bottom half = 0x22.
    l2.reset(); l2.set_enabled(true); l2.set_control(0x00);
    pal.set_global_transparency(0x00);
    set_l2_palette_8bit(pal, 0x00, 0xFC);
    fill_256x192(ram, 8, [](int x, int y){
        (void)x; return y < 96 ? uint8_t{0x11} : uint8_t{0x22};
    });
    l2.set_scroll_y(191);
    render_row(l2, ram, pal, buf, DISP_Y_NARROW + 0);
    // src_y = (0 + 191) % 192 = 191 → bottom half 0x22.
    check("G3-03", "narrow scroll_y=191: row 0 sources y=191 (0x22)",
          buf[DISP_X_NARROW + 0] == pal.layer2_colour(0x22),
          DETAIL("got 0x%08X", buf[DISP_X_NARROW + 0]));

    // ---------- G3-04: narrow Y wrap with y_pre=193 ----------
    // VHDL: layer2.vhd:157  y_pre(7:6)="11" at 193 → +1 branch, y(7:6)→"00";
    //       low 6 bits pass through: 193 & 0x3F = 1 → row 1 of source.
    // The emulator takes 192 off the sum once: 193 - 192 = 1 too.
    l2.set_scroll_y(193);
    render_row(l2, ram, pal, buf, DISP_Y_NARROW + 0);
    check("G3-04", "narrow scroll_y=193: row 0 sources y=1 (0x11)",
          buf[DISP_X_NARROW + 0] == pal.layer2_colour(0x11),
          DETAIL("got 0x%08X", buf[DISP_X_NARROW + 0]));

    // ---------- G3-05: narrow Y=96 ----------
    // VHDL: layer2.vhd:156-158. row 0 sources y=96 (bottom=0x22); row 95
    // sources y=191 (bottom=0x22); row 96 hits +1 wrap branch, sources
    // y=0 → 0x11.
    l2.set_scroll_y(96);
    render_row(l2, ram, pal, buf, DISP_Y_NARROW + 0);
    check("G3-05a", "narrow scroll_y=96 row 0 = 0x22 (y=96)",
          buf[DISP_X_NARROW + 0] == pal.layer2_colour(0x22));
    render_row(l2, ram, pal, buf, DISP_Y_NARROW + 95);
    check("G3-05b", "narrow scroll_y=96 row 95 = 0x22 (y=191)",
          buf[DISP_X_NARROW + 0] == pal.layer2_colour(0x22));
    render_row(l2, ram, pal, buf, DISP_Y_NARROW + 96);
    check("G3-05c", "narrow scroll_y=96 row 96 = 0x11 (wrap y=0)",
          buf[DISP_X_NARROW + 0] == pal.layer2_colour(0x11));

    // ---------- G3-13..G3-16: the Y sum wraps once, not modulo 192 ----------
    // VHDL layer2.vhd:156-158: y_pre = vc + scroll_y (up to 446). Below 192
    // it is the source row; from 192 up, y(7:6) = y_pre(7:6) + 1, which is
    // y_pre - 192 in 8 bits: 384..446 give rows 192..254.
    {
        Ram r; PaletteManager p;
        Layer2 l; l.reset(); l.set_enabled(true); l.set_control(0x00);
        p.set_global_transparency(0xE3);   // none of the rows read below
        // Every source row holds its own number, rows 192..255 included.
        for (int y = 0; y < 256; ++y)
            for (int x = 0; x < 256; ++x)
                write_both(r, 8, static_cast<uint32_t>(y) * 256u + x, static_cast<uint8_t>(y));
        uint32_t b[BUF_WIDTH];
        auto row = [&](int sy, int y) -> uint32_t {
            l.set_scroll_y(static_cast<uint8_t>(sy));
            render_row(l, r, p, b, DISP_Y_NARROW + y);
            return b[DISP_X_NARROW];
        };
        auto src = [&](int n) { return p.layer2_colour(static_cast<uint8_t>(n)); };
        const uint32_t s383 = row(255, 128);
        check("G3-13", "narrow Y sum 383 sources row 191 (VHDL layer2.vhd:156-158)",
              s383 == src(191), DETAIL("got %08X want %08X", s383, src(191)));
        const uint32_t s384 = row(255, 129);
        check("G3-14", "narrow Y sum 384 sources row 192, not row 0 (VHDL layer2.vhd:156-158)",
              s384 == src(192), DETAIL("got %08X want %08X", s384, src(192)));
        const uint32_t s446 = row(255, 191);
        check("G3-15", "narrow Y sum 446 sources row 254, not row 62 (VHDL layer2.vhd:156-158)",
              s446 == src(254), DETAIL("got %08X want %08X", s446, src(254)));

        // NR 0x17 rewritten mid-line, taking the sum from 129 to 384.
        l.set_scroll_y(0);
        l.start_frame();
        l.set_current_line(DISP_Y_NARROW + 129);
        l.set_current_hpos(65);      // column 67
        l.set_scroll_y(255);
        l.rewind_to_baseline();
        for (int line = 0; line <= DISP_Y_NARROW + 129; ++line) l.apply_changes_for_line(line);
        render_row(l, r, p, b, DISP_Y_NARROW + 129);
        const uint32_t left  = b[DISP_X_NARROW + 2 * 66];
        const uint32_t right = b[DISP_X_NARROW + 2 * 67];
        check("G3-16", "narrow NR 0x17 rewritten mid-line into the 384..446 sums: row 129 to "
                       "column 66, row 192 from column 67",
              left == src(129) && right == src(192), DETAIL("left=%08X right=%08X", left, right));
    }

    // ---------- G3-06: narrow scroll X MSB has no effect ----------
    // VHDL: layer2.vhd:160 narrow uses only x(7:0). scroll_x = 256 aliases
    // to scroll_x = 0 in the visible column lookup.
    setup_narrow();
    l2.set_scroll_x_lsb(0);
    l2.set_scroll_x_msb(1);  // full scroll_x = 256
    render_row(l2, ram, pal, buf, DISP_Y_NARROW + 0);
    check("G3-06", "narrow scroll_x MSB has no effect (col 0 still 0x11)",
          buf[DISP_X_NARROW + 0] == pal.layer2_colour(0x11),
          DETAIL("got 0x%08X", buf[DISP_X_NARROW + 0]));

    // ---------- G3-07: wide scroll X = 160 ----------
    // VHDL: layer2.vhd:152-154 wide. Pattern D wide: left half (x<160)
    // = 0x11, right half = 0x22.
    auto setup_wide = [&](int split) {
        l2.reset(); l2.set_enabled(true); l2.set_control(0x10);
        pal.set_global_transparency(0x00);
        set_l2_palette_8bit(pal, 0x00, 0xFC);
        fill_320x256(ram, 8, [split](int x, int y){
            (void)y; return x < split ? uint8_t{0x11} : uint8_t{0x22};
        });
    };
    setup_wide(160);
    l2.set_scroll_x_lsb(160);
    render_row(l2, ram, pal, buf, 0);
    // G104 Phase 3: 320-mode source pixels live at buf[2*x].
    check("G3-07a", "wide scroll_x=160 col 0 = 0x22",
          buf[2 * 0] == pal.layer2_colour(0x22),
          DETAIL("got 0x%08X", buf[0]));
    check("G3-07b", "wide scroll_x=160 col 159 = 0x22",
          buf[2 * 159] == pal.layer2_colour(0x22));
    check("G3-07c", "wide scroll_x=160 col 160 = 0x11",
          buf[2 * 160] == pal.layer2_colour(0x11));

    // ---------- G3-08: wide scroll X = 319 ----------
    // VHDL: layer2.vhd:152 with scroll_x=319 (bits: 100111111).
    setup_wide(160);
    l2.set_scroll_x_lsb(63);
    l2.set_scroll_x_msb(1);   // full = 319
    render_row(l2, ram, pal, buf, 0);
    // src_col for col 0 = (0 + 319) mod 320 = 319 → right half.
    check("G3-08", "wide scroll_x=319 col 0 sources src=319 (0x22)",
          buf[2 * 0] == pal.layer2_colour(0x22));

    // ---------- G3-10: wide scroll Y = 128 ----------
    // VHDL: layer2.vhd:157 wide — no +1 branch; plain 8-bit wrap.
    // Pattern E wide: top half (y<128) = 0x11, bottom half = 0x22.
    l2.reset(); l2.set_enabled(true); l2.set_control(0x10);
    pal.set_global_transparency(0x00);
    set_l2_palette_8bit(pal, 0x00, 0xFC);
    fill_320x256(ram, 8, [](int x, int y){
        (void)x; return y < 128 ? uint8_t{0x11} : uint8_t{0x22};
    });
    l2.set_scroll_y(128);
    render_row(l2, ram, pal, buf, 0);
    check("G3-10a", "wide scroll_y=128 row 0 sources y=128 (0x22)",
          buf[2 * 0] == pal.layer2_colour(0x22));
    render_row(l2, ram, pal, buf, 128);
    check("G3-10b", "wide scroll_y=128 row 128 sources y=0 (0x11)",
          buf[2 * 0] == pal.layer2_colour(0x11));

    // ---------- G3-12: wide scroll X < 320 does not take wrap branch ----------
    // VHDL: layer2.vhd:153 (wrap branch condition). With scroll_x=100 and
    // hc_eff=0, x_pre=100 < 320 → src_col = 100 → left-half 0x11.
    setup_wide(200);
    l2.set_scroll_x_lsb(100);
    render_row(l2, ram, pal, buf, 0);
    check("G3-12", "wide scroll_x=100 col 0 sources src=100 (0x11, no wrap)",
          buf[2 * 0] == pal.layer2_colour(0x11));

    // G2-12 (lookahead probe) and G3-09 (wide scroll wrap branch
    // arithmetic) and G3-11 (640 byte-level scroll) are DEFERRED:
    //   - G2-12 requires distinguishing the renderer's pipeline stage.
    //     The emulator collapses `hc_eff=hc+1` into its address formula,
    //     so the test would read like a tautology here. See plan Open
    //     Question #1.
    //   - G3-09 requires the VHDL's explicit >=320 wide wrap branch which
    //     the emulator implements as a single subtract; the probe at
    //     scroll_x=200, hc_eff=120 lands at src_col 0 under both
    //     implementations, which does not prove the VHDL branch (it is a
    //     tautology on the collapsed implementation). Logged for the
    //     cycle-accurate integration tier.
    //   - G3-11 requires nibble-level byte placement which is covered by
    //     G4-12 (clip doubling) and G5-05..07 (4-bit unpack) already.
}

// =========================================================================
// Group 4 — Clip window
// =========================================================================
//
// DEFERRED: G4-01a..d, G4-02, G4-03, G4-04 — NR 0x18 auto-index and
// NR 0x1C reset live in the NextREG bank, not in Layer2. The Layer2 class
// exposes the final four clip registers directly via set_clip_x1/x2/y1/y2.
// The auto-index plumbing is covered at the integration / nextreg test
// tier. The coordinate semantics (inclusive, doubling, empty) are covered
// below against layer2.vhd.
static void test_group4_clip() {
    set_group("G4 clip window");
    Ram ram; PaletteManager pal;
    Layer2 l2;
    uint32_t buf[BUF_WIDTH];

    // ---------- G4-05: narrow default clip shows full area ----------
    // VHDL: zxnext.vhd:4959-4962 defaults clip_x1=0x00, clip_x2=0xFF,
    // clip_y1=0x00, clip_y2=0xBF (191) + layer2.vhd:167 inclusive compare.
    l2.reset(); l2.set_enabled(true); l2.set_control(0x00);
    pal.set_global_transparency(0x00);
    set_l2_palette_8bit(pal, 0x00, 0xFC);
    fill_256x192(ram, 8, [](int x, int y){ (void)x; (void)y; return uint8_t{0x5A}; });
    // VHDL-faithful default values must match zxnext.vhd:4959-4962 exactly.
    check("G4-05-defaults",
          "post-reset clip defaults are 0x00/0xFF/0x00/0xBF",
          l2.clip_x1() == 0x00 && l2.clip_x2() == 0xFF &&
          l2.clip_y1() == 0x00 && l2.clip_y2() == 0xBF);
    render_row(l2, ram, pal, buf, DISP_Y_NARROW + 0);
    check("G4-05a", "narrow default clip: (0,0) visible",
          buf[DISP_X_NARROW + 0] == pal.layer2_colour(0x5A));
    check("G4-05b", "narrow default clip: (255,0) visible",
          buf[DISP_X_NARROW + 2 * 255] == pal.layer2_colour(0x5A));
    render_row(l2, ram, pal, buf, DISP_Y_NARROW + 191);
    check("G4-05c", "narrow default clip: (0,191) visible",
          buf[DISP_X_NARROW + 0] == pal.layer2_colour(0x5A));

    // ---------- G4-06: narrow clip to 64x64 centre ----------
    // VHDL: layer2.vhd:167 inclusive.
    l2.set_clip_x1(96); l2.set_clip_x2(159);
    l2.set_clip_y1(64); l2.set_clip_y2(127);
    render_row(l2, ram, pal, buf, DISP_Y_NARROW + 64);
    check("G4-06a", "clip 96..159 x 64..127: (96,64) visible",
          buf[DISP_X_NARROW + 2 * 96] == pal.layer2_colour(0x5A));
    check("G4-06b", "clip 96..159 x 64..127: (95,64) clipped",
          buf[DISP_X_NARROW + 2 * 95] == 0);
    check("G4-06c", "clip: (159,64) visible, (160,64) clipped",
          buf[DISP_X_NARROW + 2 * 159] == pal.layer2_colour(0x5A) &&
          buf[DISP_X_NARROW + 2 * 160] == 0);
    render_row(l2, ram, pal, buf, DISP_Y_NARROW + 63);
    check("G4-06d", "clip y1=64: row 63 has no L2",
          buf[DISP_X_NARROW + 2 * 100] == 0);
    render_row(l2, ram, pal, buf, DISP_Y_NARROW + 128);
    check("G4-06e", "clip y2=127: row 128 has no L2",
          buf[DISP_X_NARROW + 2 * 100] == 0);

    // ---------- G4-07: clip x1==x2 = single column ----------
    // VHDL: layer2.vhd:167 inclusive: x >= x1 AND x <= x2.
    l2.set_clip_x1(100); l2.set_clip_x2(100);
    l2.set_clip_y1(0);   l2.set_clip_y2(191);
    render_row(l2, ram, pal, buf, DISP_Y_NARROW + 10);
    check("G4-07a", "clip x1=x2=100: col 100 visible",
          buf[DISP_X_NARROW + 2 * 100] == pal.layer2_colour(0x5A));
    check("G4-07b", "clip x1=x2=100: col 99 clipped",
          buf[DISP_X_NARROW + 2 * 99] == 0);
    check("G4-07c", "clip x1=x2=100: col 101 clipped",
          buf[DISP_X_NARROW + 2 * 101] == 0);

    // ---------- G4-08: clip x1>x2 → empty ----------
    // VHDL: layer2.vhd:167 AND of two compares — both must hold.
    l2.set_clip_x1(100); l2.set_clip_x2(50);
    render_row(l2, ram, pal, buf, DISP_Y_NARROW + 10);
    bool empty = true;
    for (int i = 0; i < BUF_WIDTH; ++i)
        if (buf[i] != 0) { empty = false; break; }
    check("G4-08", "narrow clip x1>x2 produces no L2",
          empty);

    // ---------- G4-09: wide clip X is doubled ----------
    // VHDL: layer2.vhd:133-134  clip_x1_q = x1&'0', clip_x2_q = x2&'1'
    // clip x1=50, x2=99 → effective source-column range 100..199.
    // G104 Phase 3: source pixel x lives at buf[2*x] (and buf[2*x+1]).
    l2.reset(); l2.set_enabled(true); l2.set_control(0x10);
    pal.set_global_transparency(0x00);
    set_l2_palette_8bit(pal, 0x00, 0xFC);
    fill_320x256(ram, 8, [](int x, int y){ (void)x; (void)y; return uint8_t{0x5A}; });
    l2.set_clip_x1(50); l2.set_clip_x2(99);
    l2.set_clip_y1(0);  l2.set_clip_y2(255);
    render_row(l2, ram, pal, buf, 10);
    check("G4-09a", "wide clip x1=50: col 99 clipped (99 < 100)",
          buf[2 * 99] == 0);
    check("G4-09b", "wide clip x1=50: col 100 visible",
          buf[2 * 100] == pal.layer2_colour(0x5A));
    check("G4-09c", "wide clip x2=99: col 199 visible (2*99+1)",
          buf[2 * 199] == pal.layer2_colour(0x5A));
    check("G4-09d", "wide clip x2=99: col 200 clipped",
          buf[2 * 200] == 0);

    // ---------- G4-10: wide clip Y is NOT doubled ----------
    // VHDL: layer2.vhd:137-138 — y1/y2 are used as-is.
    l2.set_clip_x1(0); l2.set_clip_x2(255);  // wide: effective 0..511
    l2.set_clip_y1(50); l2.set_clip_y2(99);
    render_row(l2, ram, pal, buf, 49);
    check("G4-10a", "wide clip y1=50: row 49 clipped",
          buf[2 * 0] == 0);
    render_row(l2, ram, pal, buf, 50);
    check("G4-10b", "wide clip y1=50: row 50 visible",
          buf[2 * 0] == pal.layer2_colour(0x5A));
    render_row(l2, ram, pal, buf, 99);
    check("G4-10c", "wide clip y2=99: row 99 visible",
          buf[2 * 0] == pal.layer2_colour(0x5A));
    render_row(l2, ram, pal, buf, 100);
    check("G4-10d", "wide clip y2=99: row 100 clipped",
          buf[2 * 0] == 0);

    // ---------- G4-11: wide clip x1=x2=0 → 2-source-pixel strip ----------
    // VHDL: layer2.vhd:133-134 effective source-column range = 0..1
    // (clip_x1_q = 0, clip_x2_q = 1).  G104 Phase 3: each source pixel
    // emits 2 framebuffer cells, so the visible band is buf[0..3] and
    // buf[4..] is clipped.  Probe one cell per source-column.
    l2.set_clip_x1(0); l2.set_clip_x2(0);
    l2.set_clip_y1(0); l2.set_clip_y2(255);
    render_row(l2, ram, pal, buf, 10);
    check("G4-11a", "wide clip 0,0: src col 0 visible",
          buf[2 * 0] == pal.layer2_colour(0x5A));
    check("G4-11b", "wide clip 0,0: src col 1 visible",
          buf[2 * 1] == pal.layer2_colour(0x5A));
    check("G4-11c", "wide clip 0,0: src col 2 clipped",
          buf[2 * 2] == 0);

    // ---------- G4-12: 640 clip uses same doubling ----------
    // VHDL: layer2.vhd:133-134 — applies whenever i_resolution /= "00".
    l2.reset(); l2.set_enabled(true); l2.set_control(0x20);
    pal.set_global_transparency(0x00);
    set_l2_palette_8bit(pal, 0x00, 0xFC);
    // Fill with 0x55 (both nibbles = 5) so every pixel index = 5.
    fill_640x256(ram, 8, [](int c, int y){ (void)c; (void)y; return uint8_t{0x55}; });
    l2.set_clip_x1(10); l2.set_clip_x2(19);
    l2.set_clip_y1(0);  l2.set_clip_y2(255);
    render_row(l2, ram, pal, buf, 10);
    // Effective src_col range per VHDL = 20..39 inclusive. The 640-mode
    // renderer writes buf[src_col*2] (left pixel from high nibble) and
    // buf[src_col*2+1] (right pixel from low nibble). So the visible
    // output cells are buf[40..79]. (G104 Phase 3 dropped the legacy
    // 320-down-sampled fallback path; 640-mode is now native unconditionally.)
    check("G4-12a", "640 clip x1=10,x2=19: buf[40] visible (src_col 20 left)",
          buf[40] == pal.layer2_colour(0x05),
          DETAIL("got 0x%08X", buf[40]));
    check("G4-12b", "640 clip x1=10,x2=19: buf[79] visible (src_col 39 right)",
          buf[79] == pal.layer2_colour(0x05),
          DETAIL("got 0x%08X", buf[79]));
    check("G4-12c", "640 clip x1=10,x2=19: buf[38] clipped (src_col 19)",
          buf[38] == 0);
    check("G4-12d", "640 clip x1=10,x2=19: buf[80] clipped (src_col 40)",
          buf[80] == 0);

    // ---------- G4-13: clip is inclusive on both edges ----------
    // VHDL: layer2.vhd:167 ">=" and "<=" used.
    l2.reset(); l2.set_enabled(true); l2.set_control(0x00);
    pal.set_global_transparency(0x00);
    set_l2_palette_8bit(pal, 0x00, 0xFC);
    fill_256x192(ram, 8, [](int x, int y){ (void)x; (void)y; return uint8_t{0x5A}; });
    l2.set_clip_x1(10); l2.set_clip_x2(20);
    l2.set_clip_y1(30); l2.set_clip_y2(40);
    render_row(l2, ram, pal, buf, DISP_Y_NARROW + 30);
    check("G4-13a", "narrow clip inclusive: (10,30) visible",
          buf[DISP_X_NARROW + 2 * 10] == pal.layer2_colour(0x5A));
    check("G4-13b", "narrow clip inclusive: (9,30) clipped",
          buf[DISP_X_NARROW + 2 * 9] == 0);
    render_row(l2, ram, pal, buf, DISP_Y_NARROW + 40);
    check("G4-13c", "narrow clip inclusive: (20,40) visible",
          buf[DISP_X_NARROW + 2 * 20] == pal.layer2_colour(0x5A));
    check("G4-13d", "narrow clip inclusive: (21,40) clipped",
          buf[DISP_X_NARROW + 2 * 21] == 0);
}

// =========================================================================
// Group 5 — Palette offset, selection, and 4-bit mode
// =========================================================================
static void test_group5_palette() {
    set_group("G5 palette offset / select");
    Ram ram; PaletteManager pal;
    Layer2 l2;
    uint32_t buf[BUF_WIDTH];

    // Common setup: make the transparent colour unreachable by our tests,
    // use narrow mode, fill a single byte at offset 0.
    auto narrow_single = [&](uint8_t control, uint8_t byte_val) {
        l2.reset(); l2.set_enabled(true); l2.set_control(control);
        pal.reset();
        pal.set_global_transparency(0xFE);  // unreachable by our tests
        fill_256x192(ram, 8, [](int x, int y){ (void)x; (void)y; return uint8_t{0x00}; });
        write_both(ram, 8, 0u, byte_val);   // row 0 col 0
    };

    // ---------- G5-01: offset 0 identity ----------
    // VHDL: layer2.vhd:203  (high+0) & low.
    narrow_single(0x00, 0x00);
    set_l2_palette_8bit(pal, 0x00, 0x04);  // blue-ish
    set_l2_palette_8bit(pal, 0x10, 0xE0);  // red-ish
    render_row(l2, ram, pal, buf, DISP_Y_NARROW + 0);
    check("G5-01", "offset=0, byte 0x00 → palette[0x00]",
          buf[DISP_X_NARROW + 0] == pal.layer2_colour(0x00),
          DETAIL("got 0x%08X", buf[DISP_X_NARROW + 0]));

    // ---------- G5-02: offset 1 shifts high nibble ----------
    // VHDL: layer2.vhd:203  0x00 + 0x10 = 0x10.
    narrow_single(0x01, 0x00);
    set_l2_palette_8bit(pal, 0x00, 0x04);
    set_l2_palette_8bit(pal, 0x10, 0xE0);
    render_row(l2, ram, pal, buf, DISP_Y_NARROW + 0);
    check("G5-02", "offset=1, byte 0x00 → palette[0x10]",
          buf[DISP_X_NARROW + 0] == pal.layer2_colour(0x10),
          DETAIL("got 0x%08X", buf[DISP_X_NARROW + 0]));

    // ---------- G5-03: offset 15, high nibble 0 ----------
    // VHDL: layer2.vhd:203  0x00 + 0xF0 = 0xF0; low nibble 5 → 0xF5.
    narrow_single(0x0F, 0x05);
    set_l2_palette_8bit(pal, 0xF5, 0x1C);
    render_row(l2, ram, pal, buf, DISP_Y_NARROW + 0);
    check("G5-03", "offset=15, byte 0x05 → palette[0xF5]",
          buf[DISP_X_NARROW + 0] == pal.layer2_colour(0xF5));

    // ---------- G5-04: offset 15, high nibble 1 → wraps ----------
    // VHDL: layer2.vhd:203  4-bit add: 0x1 + 0xF = 0x10, truncated to 0x0.
    narrow_single(0x0F, 0x15);
    set_l2_palette_8bit(pal, 0x05, 0xFC);
    render_row(l2, ram, pal, buf, DISP_Y_NARROW + 0);
    check("G5-04", "offset=15, byte 0x15 → palette[0x05] (4-bit wrap)",
          buf[DISP_X_NARROW + 0] == pal.layer2_colour(0x05),
          DETAIL("got 0x%08X want 0x%08X",
                 buf[DISP_X_NARROW + 0], pal.layer2_colour(0x05)));

    // ---------- G5-05: 4-bit mode, high nibble is pre-offset 0..15 ----------
    // VHDL: layer2.vhd:202  pixel_pre = "0000" & nibble.
    l2.reset(); l2.set_enabled(true); l2.set_control(0x20);  // 640 + offset=0
    pal.reset();
    pal.set_global_transparency(0xFE);
    set_l2_palette_8bit(pal, 0x05, 0x1C);
    fill_640x256(ram, 8, [](int c, int y){ (void)c; (void)y; return uint8_t{0x00}; });
    write_both(ram, 8, 0u, 0x50);  // high=5 low=0
    render_row(l2, ram, pal, buf, 0);
    check("G5-05", "640 offset=0 byte=0x50 left pixel = palette[0x05]",
          buf[0] == pal.layer2_colour(0x05),
          DETAIL("got 0x%08X", buf[0]));

    // ---------- G5-06: 4-bit mode offset shifts into upper nibble ----------
    // VHDL: layer2.vhd:202-203 pixel_pre=0x05, +0x30 = 0x35.
    l2.set_control(0x23);  // res=10 → 640, offset=3
    set_l2_palette_8bit(pal, 0x35, 0x9C);
    render_row(l2, ram, pal, buf, 0);
    check("G5-06", "640 offset=3 byte=0x50 left pixel = palette[0x35]",
          buf[0] == pal.layer2_colour(0x35),
          DETAIL("got 0x%08X", buf[0]));

    // ---------- G5-07: 4-bit mode low nibble is right pixel ----------
    // VHDL: layer2.vhd:202 `i_sc(1)='1'` branch.
    l2.set_control(0x20);
    write_both(ram, 8, 0u, 0x5A);
    set_l2_palette_8bit(pal, 0x0A, 0xE3 ^ 0xFF);  // any non-transparent
    render_row(l2, ram, pal, buf, 0);
    check("G5-07", "640 byte=0x5A right pixel = palette[0x0A]",
          buf[1] == pal.layer2_colour(0x0A),
          DETAIL("got 0x%08X", buf[1]));

    // ---------- G5-08: palette 0 vs palette 1 ----------
    // VHDL: zxnext.vhd:6827  palette-select bit drives lookup, is_sprite=0
    // path for L2. Programming: set the same index in both palettes to
    // different colours, then flip NR 0x43[2].
    l2.reset(); l2.set_enabled(true); l2.set_control(0x00);
    pal.reset();
    pal.set_global_transparency(0xFE);
    set_l2_palette_8bit(pal, 0x40, 0xE0);         // palette 0: red-ish
    set_l2_palette_8bit_second(pal, 0x40, 0x03);  // palette 1: blue-ish
    fill_256x192(ram, 8, [](int x, int y){ (void)x; (void)y; return uint8_t{0x40}; });

    select_l2_palette(pal, false);
    render_row(l2, ram, pal, buf, DISP_Y_NARROW + 0);
    uint32_t c_first = buf[DISP_X_NARROW + 0];
    select_l2_palette(pal, true);
    render_row(l2, ram, pal, buf, DISP_Y_NARROW + 0);
    uint32_t c_second = buf[DISP_X_NARROW + 0];
    check("G5-08a", "L2 palette 0 vs 1 produce different colours",
          c_first != c_second && c_first != 0 && c_second != 0,
          DETAIL("first=0x%08X second=0x%08X", c_first, c_second));
    // Palette 0 was programmed to 0xE0 (red-ish RRRGGGBB), palette 1 to
    // 0x03 (blue-ish). The exact ARGB is determined by the palette manager
    // from those programmed RGB bytes — compute the expected values via
    // the manager's own conversion (which is the path the renderer uses).
    select_l2_palette(pal, false);
    uint32_t want_first = pal.layer2_colour(0x40);
    select_l2_palette(pal, true);
    uint32_t want_second = pal.layer2_colour(0x40);
    check("G5-08b", "L2 palette 0 renders programmed palette-0 colour",
          c_first == want_first,
          DETAIL("got 0x%08X want 0x%08X", c_first, want_first));
    check("G5-08c", "L2 palette 1 renders programmed palette-1 colour",
          c_second == want_second,
          DETAIL("got 0x%08X want 0x%08X", c_second, want_second));
    // DEFERRED: G5-09 (palette select leaves ULA alone) — requires the
    // ULA renderer; covered in ula_test.
}

// =========================================================================
// Group 6 — Transparency (critical — historical bug class)
// =========================================================================
static void test_group6_transparency() {
    set_group("G6 transparency");
    Ram ram; PaletteManager pal;
    Layer2 l2;
    uint32_t buf[BUF_WIDTH];

    auto fill_solid = [&](uint8_t val) {
        fill_256x192(ram, 8, [val](int x, int y){ (void)x; (void)y; return val; });
    };

    // ---------- G6-01: index ne 0xE3, RGB = 0xE3 → transparent ----------
    // VHDL: zxnext.vhd:7121  compare is layer2_rgb_2(8:1) vs transparent_rgb.
    // This is the historical bug probe: an impl that compared the palette
    // *index* against 0xE3 would render 0x40 as opaque here.
    l2.reset(); l2.set_enabled(true); l2.set_control(0x00);
    pal.reset();  // global_transparency_ = 0xE3 (VHDL: zxnext.vhd:4946)
    // Reprogram palette[0x40] so its RGB value equals 0xE3, and reprogram
    // palette[0xE3] so its RGB value does NOT equal 0xE3.
    set_l2_palette_8bit(pal, 0x40, 0xE3);
    set_l2_palette_8bit(pal, 0xE3, 0x00);
    fill_solid(0x40);
    render_row(l2, ram, pal, buf, DISP_Y_NARROW + 0);
    check("G6-01", "idx 0x40 with RGB 0xE3 is TRANSPARENT (RGB compare)",
          buf[DISP_X_NARROW + 0] == 0,
          DETAIL("got 0x%08X", buf[DISP_X_NARROW + 0]));

    // ---------- G6-02: index = 0xE3, RGB ne 0xE3 → opaque ----------
    // VHDL: zxnext.vhd:7121  same rule, opposite side.
    fill_solid(0xE3);
    render_row(l2, ram, pal, buf, DISP_Y_NARROW + 0);
    check("G6-02", "idx 0xE3 with RGB 0x00 is OPAQUE (RGB compare)",
          buf[DISP_X_NARROW + 0] == pal.layer2_colour(0xE3),
          DETAIL("got 0x%08X want 0x%08X",
                 buf[DISP_X_NARROW + 0], pal.layer2_colour(0xE3)));

    // ---------- G6-03: identity palette, default NR 0x14 ----------
    // VHDL: zxnext.vhd:7121 + 4946. In identity palette index==RGB, so
    // byte 0xE3 reads transparent. Confirms the identity path.
    l2.reset(); l2.set_enabled(true); l2.set_control(0x00);
    pal.reset();  // identity + default NR 0x14 = 0xE3
    fill_solid(0xE3);
    render_row(l2, ram, pal, buf, DISP_Y_NARROW + 0);
    check("G6-03", "identity palette: byte 0xE3 is transparent",
          buf[DISP_X_NARROW + 0] == 0,
          DETAIL("got 0x%08X", buf[DISP_X_NARROW + 0]));

    // ---------- G6-04: change NR 0x14 to 0x00 ----------
    // VHDL: zxnext.vhd:5226 and 7121. Now 0xE3 is opaque and 0x00 is
    // transparent.
    pal.set_global_transparency(0x00);
    fill_solid(0xE3);
    render_row(l2, ram, pal, buf, DISP_Y_NARROW + 0);
    check("G6-04a", "NR 0x14=0x00: byte 0xE3 now opaque",
          buf[DISP_X_NARROW + 0] == pal.layer2_colour(0xE3));
    fill_solid(0x00);
    render_row(l2, ram, pal, buf, DISP_Y_NARROW + 0);
    check("G6-04b", "NR 0x14=0x00: byte 0x00 now transparent",
          buf[DISP_X_NARROW + 0] == 0);

    // ---------- G6-05: clip outside => transparent regardless of colour ----------
    // VHDL: layer2.vhd:167+175, zxnext.vhd:7121 (layer2_pixel_en_2='0').
    pal.reset();
    pal.set_global_transparency(0xFE);  // unreachable
    fill_solid(0x5A);
    l2.set_clip_x1(0); l2.set_clip_x2(0);
    l2.set_clip_y1(0); l2.set_clip_y2(0);
    render_row(l2, ram, pal, buf, DISP_Y_NARROW + 100);
    check("G6-05", "clip to (0,0) kills pixel at (100,100) regardless",
          buf[DISP_X_NARROW + 2 * 100] == 0);

    // ---------- G6-06: L2 disabled => all transparent ----------
    // VHDL: layer2.vhd:175 layer2_en_q='0' => layer2_en=0.
    l2.reset();  // enabled_ = false
    l2.set_control(0x00);
    fill_solid(0x5A);
    render_row(l2, ram, pal, buf, DISP_Y_NARROW + 0);
    bool any = false;
    for (int i = 0; i < BUF_WIDTH; ++i) if (buf[i]) { any = true; break; }
    check("G6-06", "L2 disabled: renderer emits nothing",
          any == false);

    // DEFERRED (belong to compositor test tier):
    //   G6-07 fallback 0xE3 when every layer transparent
    //   G6-08 NR 0x4A follows write
    //   G6-09 priority bit gated by transparency

    // ---------- G6-10: NR 0x44 second-write captures palette priority ----------
    // VHDL zxnext.vhd:4920 -- nr_palette_priority <= nr_wr_dat(7 downto 6)
    // when nr_44_we = '1'. The 2-bit slot is then stored in bits 15:14
    // of the L2/sprite dpram word at zxnext.vhd:7025; Layer2 reads bit
    // 15 (priority(1)) as layer2_priority_2 at line 7050.
    {
        PaletteManager pp; pp.reset();
        pp.write_control(0x10);   // target = LAYER2_FIRST, active_l2_second=0
        pp.set_index(0x40);
        pp.write_9bit(0x55);      // first NR 0x44 byte (RRRGGGBB)
        pp.write_9bit(0xC0);      // second: bits 7:6 = 11 -> priority = 3
        check("G6-10",
              "NR 0x44 b7:6 latched into palette priority slot (= 0b11)",
              pp.layer2_priority(0x40) == 0x03,
              DETAIL("priority(0x40)=%u, expected 3",
                     unsigned(pp.layer2_priority(0x40))));
    }

    // ---------- G6-11: 8-bit (NR 0x41) writes leave priority = 0 ----------
    // VHDL zxnext.vhd:4920 else-branch -- when the write is NOT NR 0x44,
    // nr_palette_priority forces `(others => '0')`. Partner check to
    // G6-10. The compositor-edge layer2_priority_[] propagation is
    // owned by the compositor test plan; the layer2 unit suite verifies
    // the palette-side capture only -- the only surface the L2 unit
    // owns.
    {
        PaletteManager pp; pp.reset();
        pp.write_control(0x10);
        pp.set_index(0x80);
        // Pre-poison the slot via a 9-bit write.
        pp.write_9bit(0x55);
        pp.write_9bit(0xC0);   // priority := 11
        if (pp.layer2_priority(0x80) != 0x03) {
            check("G6-11", "preconditions: 9-bit write set priority", false,
                  DETAIL("priority(0x80)=%u", unsigned(pp.layer2_priority(0x80))));
        } else {
            // Now overwrite with an 8-bit (NR 0x41) write.  Per VHDL
            // 4920 else-branch, priority must be cleared to 0.
            pp.set_index(0x80);
            pp.write_8bit(0x55);
            check("G6-11",
                  "NR 0x41 8-bit write clears priority slot (per 4920 else)",
                  pp.layer2_priority(0x80) == 0x00,
                  DETAIL("priority(0x80)=%u, expected 0",
                         unsigned(pp.layer2_priority(0x80))));
        }
    }
}

// =========================================================================
// Group 7 — Bank selection and port 0x123B mapping
// =========================================================================
//
// These tests exercise the `+1` bank transform required by
// layer2.vhd:172. The current C++ compute_ram_addr() (src/video/layer2.cpp
// line 52) omits the transform. Under the VHDL oracle, a pixel must be
// fetched from vhdl_ram_addr(), not cpp_ram_addr(). We assert that
// rendering the image with data placed ONLY at the VHDL address yields
// the expected pixel — this will FAIL on the current buggy emulator and
// PASS once the bank transform is fixed (Task 3 item).
//
// DEFERRED: G7-07..G7-16 — port 0x123B bit map, NR 0x69 routing, segment
// selection and read-back all live in the port dispatcher and the
// NextREG bank, not in Layer2. They belong to the integration tier.
static void test_group7_bank_transform() {
    set_group("G7 bank transform");
    Ram ram; PaletteManager pal;

    // ---------- G7-01: default bank, VHDL-only write ----------
    // VHDL: layer2.vhd:172  layer2_bank_eff = (('0'&bank(6:4))+1) & bank(3:0)
    //                       default bank 8 (001_1000) → (001+1)&1000 = 011_1000 = 24
    // G7-01..G7-03 and G7-05a..c test the VHDL +1 bank transform from
    // layer2.vhd:172.  In the real FPGA, all SRAM accesses (MMU, Layer2,
    // DMA) go through: sram_page = page + 32  (the +1 on upper 3 bits of
    // an 8-bit page number equals +32 in 8K pages).  This skips 256KB of
    // ROM at the bottom of the shared 2MB SRAM chip.
    //
    // In the emulator, RAM and ROM are separate objects.  The MMU's
    // page_ptr() uses raw page numbers without the +32, and Layer2's
    // compute_ram_addr() also uses raw page numbers.  Both sides agree,
    // so NEX data written via MMU is read correctly by Layer2.  Applying
    // +1 to only one path (as attempted 2026-04-16) makes the renderer
    // read from a different bank than where data was written, producing
    // all-black output.
    //
    // The +1 transform is a physical SRAM layout artifact invisible at
    // our abstraction level.  No game or firmware can observe the
    // difference because both write and read paths use the same raw page
    // numbers.  Matching VHDL strictly would require applying +32 inside
    // Ram::page_ptr() (affecting all RAM access) plus growing RAM from
    // 2048KB to 2304KB — significant refactor for zero functional benefit.

    // ---- G7-01 / G7-02 / G7-03 / G7-05 (GH #201) ------------------------
    //
    // The block comment above is the 2026-04-16 audit's conclusion that
    // these rows are unobservable. That conclusion was TRUE THEN and is
    // STALE NOW: on 2026-05-16 the renderer gained the `rom_in_sram`
    // parameter and `compute_ram_addr()` applies the VHDL `+16` (in 16K
    // bank units) whenever it is set — src/video/layer2.cpp, citing
    // layer2.vhd:172. So the transform has been modelled, and directly
    // falsifiable, for four months while these four plan rows kept
    // publishing as `missing`. The comment is kept above because its
    // account of WHY the offset exists (one shared 2 MB SRAM, 256 KB of
    // ROM at the bottom, every accessor skipping it) is still the right
    // reading of the hardware; only its "cannot be falsified" verdict is
    // superseded.
    //
    // Every row below writes the probe byte ONLY at the VHDL-transformed
    // address and a DIFFERENT byte at the untransformed one, so a renderer
    // that dropped the `+16` would read the decoy and fail. `write_both()`
    // — used by the rest of this file, which renders with rom_in_sram=false
    // — deliberately is not used here: writing both addresses is exactly
    // what makes the transform invisible.
    {
        Ram r7; PaletteManager p7;
        Layer2 l7; l7.reset(); l7.set_enabled(true);
        // Keep NR 0x14 away from every index we probe so nothing reads as
        // transparent (zxnext.vhd:7121).
        p7.set_global_transparency(0xFF);
        uint32_t b7[BUF_WIDTH];

        // Distinct opaque palette entries for probe vs decoy.
        constexpr uint8_t IDX_HIT   = 0x21;
        constexpr uint8_t IDX_DECOY = 0x42;
        set_l2_palette_8bit(p7, IDX_HIT,   0x1C);
        set_l2_palette_8bit(p7, IDX_DECOY, 0x03);

        // Plant (hit at the VHDL bank, decoy at the raw bank) for one
        // (bank, l2_addr) pair and render the row that reads it.
        auto probe = [&](uint8_t bank, int fb_row, uint32_t l2_addr) -> uint32_t {
            r7.write(vhdl_ram_addr(bank, l2_addr), IDX_HIT);
            r7.write(cpp_ram_addr(bank, l2_addr),  IDX_DECOY);
            l7.set_active_bank(bank);
            render_row_sram(l7, r7, p7, b7, fb_row);
            return b7[DISP_X_NARROW + 0];
        };

        // G7-01: NR 0x12 = 0x08 (the reset default, zxnext.vhd:4943).
        //        bank_eff = ("000"+1) & "1000" = "00011000" = 24.
        check("G7-01", "NR 0x12=0x08 (default): display sources SRAM 16K page 24 "
                       "(VHDL layer2.vhd:172 bank_eff = (bank(6:4)+1)&bank(3:0))",
              probe(0x08, DISP_Y_NARROW + 0, 0u) == p7.layer2_colour(IDX_HIT),
              DETAIL("got 0x%08X hit 0x%08X decoy 0x%08X",
                     b7[DISP_X_NARROW + 0], p7.layer2_colour(IDX_HIT),
                     p7.layer2_colour(IDX_DECOY)));

        // G7-02: NR 0x12 = 0x18 = "0011000" → ("001"+1)&"1000" = 40.
        check("G7-02", "NR 0x12=0x18: nonzero high 3 bits → SRAM 16K page 40 "
                       "(VHDL layer2.vhd:172)",
              probe(0x18, DISP_Y_NARROW + 0, 0u) == p7.layer2_colour(IDX_HIT),
              DETAIL("got 0x%08X hit 0x%08X decoy 0x%08X",
                     b7[DISP_X_NARROW + 0], p7.layer2_colour(IDX_HIT),
                     p7.layer2_colour(IDX_DECOY)));

        // G7-03: NR 0x12 = 0x68 = "1101000" → ("110"+1)&"1000" = 120, the
        //        largest bank whose transformed address still has bit 21 = 0
        //        (120 * 16 KB = 0x1E0000), so layer2_en stays asserted and the
        //        pixel is VISIBLE — VHDL layer2.vhd:173-175.
        {
            const uint32_t got = probe(0x68, DISP_Y_NARROW + 0, 0u);
            const uint32_t addr_eff = 120u * 16384u;      // layer2_addr_eff
            check("G7-03", "NR 0x12=0x68 (max legal): SRAM 16K page 120, "
                           "addr_eff bit 21 = 0 so the pixel is visible "
                           "(VHDL layer2.vhd:172-175)",
                  got == p7.layer2_colour(IDX_HIT) && ((addr_eff >> 21) & 1u) == 0u,
                  DETAIL("got 0x%08X hit 0x%08X addr_eff 0x%06X",
                         got, p7.layer2_colour(IDX_HIT), addr_eff));
        }

        // G7-05: layer2_addr(16:14) is ADDED to bank_eff, so the three
        //        64-row thirds of the 256x192 bitmap come out of three
        //        CONSECUTIVE 16K pages — VHDL layer2.vhd:173
        //        `layer2_addr_eff <= (bank_eff + addr(16:14)) & addr(13:0)`.
        //        With NR 0x12 = 0x08 that is pages 24 / 25 / 26.
        {
            constexpr uint8_t IDX_T0 = 0x11, IDX_T1 = 0x22, IDX_T2 = 0x33;
            set_l2_palette_8bit(p7, IDX_T0, 0x1C);
            set_l2_palette_8bit(p7, IDX_T1, 0x03);
            set_l2_palette_8bit(p7, IDX_T2, 0xE0);
            l7.set_active_bank(0x08);
            // y = 0 / 64 / 128 at x = 0 → l2_addr 0 / 16384 / 32768, i.e.
            // addr(16:14) = 0 / 1 / 2 with offset 0 in each.
            r7.write(vhdl_ram_addr(0x08, 0u),     IDX_T0);   // page 24
            r7.write(vhdl_ram_addr(0x08, 16384u), IDX_T1);   // page 25
            r7.write(vhdl_ram_addr(0x08, 32768u), IDX_T2);   // page 26
            // Decoys at the untransformed pages 8 / 9 / 10.
            r7.write(cpp_ram_addr(0x08, 0u),      IDX_DECOY);
            r7.write(cpp_ram_addr(0x08, 16384u),  IDX_DECOY);
            r7.write(cpp_ram_addr(0x08, 32768u),  IDX_DECOY);
            render_row_sram(l7, r7, p7, b7, DISP_Y_NARROW + 0);
            const uint32_t got0 = b7[DISP_X_NARROW + 0];
            render_row_sram(l7, r7, p7, b7, DISP_Y_NARROW + 64);
            const uint32_t got1 = b7[DISP_X_NARROW + 0];
            render_row_sram(l7, r7, p7, b7, DISP_Y_NARROW + 128);
            const uint32_t got2 = b7[DISP_X_NARROW + 0];
            check("G7-05", "addr(16:14) selects the 16K page within the 48K "
                           "bitmap: rows 0-63 / 64-127 / 128-191 come from "
                           "pages 24 / 25 / 26 (VHDL layer2.vhd:173)",
                  got0 == p7.layer2_colour(IDX_T0) &&
                  got1 == p7.layer2_colour(IDX_T1) &&
                  got2 == p7.layer2_colour(IDX_T2),
                  DETAIL("got %08X/%08X/%08X exp %08X/%08X/%08X",
                         got0, got1, got2,
                         p7.layer2_colour(IDX_T0), p7.layer2_colour(IDX_T1),
                         p7.layer2_colour(IDX_T2)));
        }
    }

    // G7-04, G7-21..G7-29 (the VHDL SRAM bit-21 guard) are in
    // test_group7_sram_limit(). G7-06 (320x256 uses 5 pages) is G7-20's.

    // ---- G7-17 / G7-18 / G7-19 (Task 8 Tier 1 Wave 2 — G92 / G144 / G145)
    //
    // These three rows exercise the Mmu surface (port 0x123B latches and
    // read-back) — the Layer2 renderer's own state is unchanged. We bring
    // a bare Ram/Rom/Mmu fixture into scope to drive the latches and probe
    // the visible composition. This mirrors the L2M-* group inside
    // test/mmu/mmu_test.cpp without duplicating its Cat-1 slot-assignment
    // surface; the cross-suite read remains a Layer2 plan-row asserting
    // VHDL zxnext.vhd:3914-3935 / :2966-2969 from the L2 control angle.
    {
        Ram ram_l2;
        Rom rom_l2;
        Mmu mmu_l2(ram_l2, rom_l2);
        mmu_l2.reset();

        // ---------- G7-17: bit 4 = 1 latches offset, leaves other latches.
        // VHDL zxnext.vhd:3914-3923. First seed the non-offset state with a
        // known control word (en=1, wr_en=1, rd_en=1, shadow=1, seg=11),
        // then issue an offset-mode write (bit 4 = 1, bits 2:0 = 010) and
        // confirm only l2_offset_ moved.
        mmu_l2.set_l2_port(0xCF, 8);   // 1100_1111: seg=11, shadow=1, rd=1, en=1, wr=1
        const bool   en_before = mmu_l2.l2_port_readback() & 0x02;
        const bool   wr_before = mmu_l2.l2_port_readback() & 0x01;
        const bool   rd_before = mmu_l2.l2_port_readback() & 0x04;
        const bool   sh_before = mmu_l2.l2_map_shadow();
        const uint8_t seg_before = (mmu_l2.l2_port_readback() >> 6) & 0x03;
        mmu_l2.set_l2_port(0x12, 8);   // 0001_0010: bit 4 = 1, bits 2:0 = 010
        const uint8_t off_after = mmu_l2.l2_offset();
        check("G7-17",
              "port 0x123B bit 4 = 1 latches offset only — VHDL zxnext.vhd:3914-3923",
              off_after == 0x02 &&
              (mmu_l2.l2_port_readback() & 0x02) == (en_before ? 0x02 : 0x00) &&
              (mmu_l2.l2_port_readback() & 0x01) == (wr_before ? 0x01 : 0x00) &&
              (mmu_l2.l2_port_readback() & 0x04) == (rd_before ? 0x04 : 0x00) &&
              mmu_l2.l2_map_shadow() == sh_before &&
              ((mmu_l2.l2_port_readback() >> 6) & 0x03) == seg_before,
              DETAIL("offset=%u readback=0x%02X (expected offset=2; en/wr/rd/shadow/seg unchanged)",
                     off_after, mmu_l2.l2_port_readback()));

        // ---------- G7-18: bit 3 = 1 routes CPU writes to shadow bank.
        // VHDL zxnext.vhd:2968 — layer2_active_bank = nr_13 when
        // port_123b_layer2_map_shadow = '1'. Set NR 0x12 active = 8 (page
        // 0x10), NR 0x13 shadow = 11 (page 0x16). With map_shadow=1 + seg=00
        // + wr_en=1, a write to 0x0000 must land on physical page 0x16
        // (shadow), not page 0x10 (active).
        mmu_l2.reset();
        mmu_l2.set_l2_shadow_bank(11);  // NR 0x13 mirror — page 0x16
        ram_l2.page_ptr(0x10)[0] = 0xAA; // active sentinel
        ram_l2.page_ptr(0x16)[0] = 0xBB; // shadow sentinel
        mmu_l2.set_l2_port(0x09, 8);    // bits: wr_en=1, shadow=1, seg=00, bank=8 (NR 0x12)
        mmu_l2.write(0x0000, 0xCD);
        const uint8_t shadow_after = ram_l2.page_ptr(0x16)[0];
        const uint8_t active_after = ram_l2.page_ptr(0x10)[0];
        check("G7-18",
              "port 0x123B bit 3 routes CPU writes through NR 0x13 shadow bank — VHDL zxnext.vhd:2968",
              shadow_after == 0xCD && active_after == 0xAA,
              DETAIL("active page 0x10[0]=0x%02X (must stay 0xAA), shadow page 0x16[0]=0x%02X (must be 0xCD)",
                     active_after, shadow_after));

        // ---------- G7-19: read-back composition.
        // VHDL zxnext.vhd:3933 — port_123b_dat = segment & "00" & shadow &
        // rd_en & en & wr_en. With seg=01, shadow=1, rd_en=0, en=0, wr_en=1
        // we expect 0100_1001 = 0x49 (matches plan row stimulus).
        mmu_l2.reset();
        mmu_l2.set_l2_port(0x49, 8);
        const uint8_t got = mmu_l2.l2_port_readback();
        check("G7-19",
              "port 0x123B read returns formatted control word (0x49, not 0xFF) — VHDL zxnext.vhd:3933",
              got == 0x49,
              DETAIL("readback=0x%02X expected=0x49", got));
    }

    // ---------- G7-20: bank-stride +16 applies to ALL sub-banks (not just <16) ----------
    //
    // VHDL layer2.vhd:172 applies `bank_eff = active_bank + 16` UNCONDITIONALLY
    // on every pixel fetch. A previous form of compute_ram_addr gated the +16
    // with `final_bank < 16`, so for NR $12 ≥ 12 the high sub-banks
    // (sub_bank 2..4 in 320×256 mode, since 12+4=16 fails the guard) stayed
    // at physical SRAM banks 16..18 instead of 32..34 — landing on ZX RAM
    // banks 0..2 (CPU code/heap) instead of the L2 buffer. The visible
    // symptom was animated noise on the right half of any 320×256 demo
    // that defaulted NR $12 to a value ≥ 11 (e.g. `odemo.nex` using bank 14).
    //
    // This test passes pixel data at the VHDL-correct address ONLY (no
    // write to the pre-fix `cpp_ram_addr` location), and uses `rom_in_sram=true`
    // to exercise the same code path Next-mode boots take.
    {
        Ram ram_g720; PaletteManager pal_g720;
        Layer2 l2_g720;
        uint32_t buf_g720[BUF_WIDTH];
        l2_g720.reset(); l2_g720.set_enabled(true);
        pal_g720.reset();
        pal_g720.set_global_transparency(0xFE);
        set_l2_palette_8bit(pal_g720, 0x42, 0x1C);
        set_l2_palette_8bit(pal_g720, 0x43, 0x9C);
        set_l2_palette_8bit(pal_g720, 0x44, 0x5C);
        l2_g720.set_control(0x10);          // resolution = 01 (320×256)
        l2_g720.set_clip_y2(0xFF);
        l2_g720.set_active_bank(14);        // NR $12 = 14 (matches odemo.nex)
        // For each sub_bank 2/3/4, place a distinct palette index ONLY at
        // the VHDL-mapped physical address — NOT at the pre-fix cpp_ram_addr.
        // If the renderer reads from the pre-fix location it will see zero
        // (or whatever happens to be in RAM bank 0/1/2 at that offset).
        auto write_subbank_probe = [&](int sub_bank, uint8_t val) {
            int src_x = sub_bank * 64;        // first column in this sub_bank
            int src_y = 50;                   // mid-bank row
            uint32_t l2_addr = static_cast<uint32_t>(src_x) * 256u + src_y;
            ram_g720.write(vhdl_ram_addr(14, l2_addr), val);
        };
        write_subbank_probe(2, 0x42);
        write_subbank_probe(3, 0x43);
        write_subbank_probe(4, 0x44);

        // Render row 50 with rom_in_sram=true (Next-mode SRAM layout).
        memset(buf_g720, 0, sizeof(buf_g720));
        l2_g720.render_scanline(buf_g720, 50, ram_g720, pal_g720,
                                pal_g720.global_transparency(),
                                /*rom_in_sram=*/true);

        // sub_bank 2 → src_x=128 → buf[256] (pixel-doubled).
        // sub_bank 3 → src_x=192 → buf[384].
        // sub_bank 4 → src_x=256 → buf[512].
        const uint32_t got_sb2 = buf_g720[2 * 128];
        const uint32_t got_sb3 = buf_g720[2 * 192];
        const uint32_t got_sb4 = buf_g720[2 * 256];
        const uint32_t want_sb2 = pal_g720.layer2_colour(0x42);
        const uint32_t want_sb3 = pal_g720.layer2_colour(0x43);
        const uint32_t want_sb4 = pal_g720.layer2_colour(0x44);
        check("G7-20",
              "320×256 sub_banks 2/3/4 fetch from VHDL-shifted SRAM bank (NR$12=14, "
              "+16 unconditional per layer2.vhd:172; pre-fix the < 16 guard left them "
              "reading ZX RAM banks 0..2 instead of the L2 buffer)",
              got_sb2 == want_sb2 && got_sb3 == want_sb3 && got_sb4 == want_sb4,
              DETAIL("sb2 got=0x%08X want=0x%08X, sb3 got=0x%08X want=0x%08X, "
                     "sb4 got=0x%08X want=0x%08X",
                     got_sb2, want_sb2, got_sb3, want_sb3, got_sb4, want_sb4));
    }
}

// VHDL layer2.vhd:173-175: layer2_en needs layer2_addr_eff(21) = '0', on every
// board, so a pixel whose SRAM address is $200000 or above is transparent and
// the SRAM is not read. Issue 5 has RAM up there, issues 2/4 do not. Without
// the SRAM layout (48K/128K/+3) `ram` starts at SRAM $040000, so the same
// limit is RAM offset $1C0000.
static void test_group7_sram_limit() {
    set_group("G7 SRAM bit-21 guard");

    constexpr uint8_t IDX = 0x21;
    constexpr uint32_t MB4 = 4096u * 1024u;
    constexpr int WIDE_ROW = 10;
    PaletteManager pal;
    pal.set_global_transparency(0xFF);
    set_l2_palette_8bit(pal, IDX, 0x1C);
    uint32_t buf[BUF_WIDTH];

    // Fill 16K pages first..first+count-1 of `ram` (RAM offsets) with IDX.
    auto fill_pages = [&](Ram& ram, uint32_t first, uint32_t count) {
        for (uint32_t a = first * 16384u; a < (first + count) * 16384u; ++a)
            ram.write(a, IDX);
    };
    // A Layer 2 in resolution `res` (NR 0x70 b5:4) showing NR 0x12 = `bank`.
    auto setup = [](Layer2& l2, int res, uint8_t bank) {
        l2.reset();
        l2.set_enabled(true);
        l2.set_control(static_cast<uint8_t>(res << 4));
        if (res != 0) l2.set_clip_y2(0xFF);
        l2.set_active_bank(bank);
    };
    auto drawn = [&]() {
        int n = 0;
        for (int i = 0; i < BUF_WIDTH; ++i) n += buf[i] != 0;
        return n;
    };

    // NR 0x12 = 0x78: bank_eff = 136, so every page of the bitmap is above 2 MB.
    auto wholly_above = [&](const char* id, const char* desc, int res) {
        Ram ram(MB4); Layer2 l2;
        fill_pages(ram, 136, 5);
        setup(l2, res, 0x78);
        const int rows = res == 0 ? 192 : 256;
        const int top  = res == 0 ? DISP_Y_NARROW : 0;
        int n = 0;
        for (int y = 0; y < rows; ++y) {
            render_row_sram(l2, ram, pal, buf, top + y);
            n += drawn();
        }
        check(id, desc, n == 0, DETAIL("%d pixels drawn", n));
    };
    wholly_above("G7-04", "NR 0x12=0x78, 256x192, 4 MB SRAM: bank_eff 136 has address "
                          "bit 21 set, no pixel (VHDL layer2.vhd:173-175)", 0);
    wholly_above("G7-21", "NR 0x12=0x78, 320x256, 4 MB SRAM: no pixel "
                          "(VHDL layer2.vhd:173-175)", 1);
    wholly_above("G7-22", "NR 0x12=0x78, 640x256, 4 MB SRAM: no pixel "
                          "(VHDL layer2.vhd:173-175)", 2);

    // NR 0x12 = 0x6F: bank_eff = 127, the last 16K page below 2 MB; the rest of
    // the bitmap is in pages 128 and up.
    {
        Ram ram(MB4); Layer2 l2;
        fill_pages(ram, 127, 3);
        setup(l2, 0, 0x6F);
        render_row_sram(l2, ram, pal, buf, DISP_Y_NARROW + 63);
        const uint32_t last = buf[DISP_X_NARROW + 2 * 255];       // $1FFFFF
        render_row_sram(l2, ram, pal, buf, DISP_Y_NARROW + 64);   // $200000
        const int above = drawn();
        check("G7-23", "256x192 bitmap crossing 2 MB (NR 0x12=0x6F): the byte at $1FFFFF "
                       "is shown, row 64 at $200000 is transparent (VHDL layer2.vhd:173-175)",
              last == pal.layer2_colour(IDX) && above == 0,
              DETAIL("last=%08X above=%d", last, above));
    }
    {
        Ram ram(MB4); Layer2 l2;
        fill_pages(ram, 127, 5);
        setup(l2, 1, 0x6F);
        render_row_sram(l2, ram, pal, buf, WIDE_ROW);
        const uint32_t last = buf[2 * 63];
        const uint32_t first_above = buf[2 * 64];
        check("G7-24", "320x256 bitmap crossing 2 MB (NR 0x12=0x6F): columns 0-63 are "
                       "shown, 64-319 are transparent (VHDL layer2.vhd:173-175)",
              last == pal.layer2_colour(IDX) && first_above == 0 && drawn() == 128,
              DETAIL("col63=%08X col64=%08X drawn=%d", last, first_above, drawn()));
    }
    {
        Ram ram(MB4); Layer2 l2;
        fill_pages(ram, 127, 5);
        setup(l2, 2, 0x6F);
        render_row_sram(l2, ram, pal, buf, WIDE_ROW);
        const uint32_t last = buf[2 * 63 + 1];
        const uint32_t first_above = buf[2 * 64];
        check("G7-25", "640x256 bitmap crossing 2 MB (NR 0x12=0x6F): byte columns 0-63 are "
                       "shown, 64-319 are transparent (VHDL layer2.vhd:173-175)",
              last == pal.layer2_colour(IDX & 0x0F) && first_above == 0 && drawn() == 128,
              DETAIL("col63=%08X col64=%08X drawn=%d", last, first_above, drawn()));
    }
    {
        // 2 MB: issues 2 and 4. A fetch past the RAM reads 0xFF, the group's
        // transparent colour, so this row uses the reset one (NR 0x14 = 0xE3):
        // only a refused fetch draws nothing.
        pal.set_global_transparency(0xE3);
        Ram ram; Layer2 l2;
        fill_pages(ram, 127, 1);
        setup(l2, 0, 0x6F);
        render_row_sram(l2, ram, pal, buf, DISP_Y_NARROW + 63);
        const uint32_t last = buf[DISP_X_NARROW + 2 * 255];
        render_row_sram(l2, ram, pal, buf, DISP_Y_NARROW + 64);
        const int above = drawn();
        setup(l2, 1, 0x6F);
        render_row_sram(l2, ram, pal, buf, WIDE_ROW);
        const int wide = drawn();
        setup(l2, 2, 0x6F);
        render_row_sram(l2, ram, pal, buf, WIDE_ROW);
        const int hires = drawn();
        check("G7-26", "2 MB SRAM (issues 2/4): the part of the bitmap past $1FFFFF is "
                       "transparent too, in the three modes (VHDL layer2.vhd:173-175)",
              last == pal.layer2_colour(IDX) && above == 0 && wide == 128 && hires == 128,
              DETAIL("last=%08X above=%d wide=%d hires=%d", last, above, wide, hires));
        pal.set_global_transparency(0xFF);
    }
    {
        // No SRAM layout: RAM offset = SRAM address - $040000 and no +16, so
        // NR 0x12 = 0x6F is RAM page 111 and page 112 is SRAM $200000.
        Ram ram(MB4); Layer2 l2;
        fill_pages(ram, 111, 3);
        setup(l2, 0, 0x6F);
        render_row(l2, ram, pal, buf, DISP_Y_NARROW + 63);
        const uint32_t last = buf[DISP_X_NARROW + 2 * 255];
        render_row(l2, ram, pal, buf, DISP_Y_NARROW + 64);
        const int above = drawn();
        check("G7-27", "without the SRAM layout (48K/128K/+3) the limit is RAM offset "
                       "$1C0000: page 111 shown, page 112 transparent "
                       "(VHDL layer2.vhd:172-175)",
              last == pal.layer2_colour(IDX) && above == 0,
              DETAIL("last=%08X above=%d", last, above));
    }
    {
        // NR 0x12 changes mid-line from 0x78 (above 2 MB) to 0x08 (below):
        // only the columns of the first bank are transparent.
        Ram ram(MB4); Layer2 l2;
        fill_pages(ram, 136, 1);
        fill_pages(ram, 24, 1);
        setup(l2, 0, 0x78);
        l2.start_frame();
        l2.set_current_line(DISP_Y_NARROW);
        l2.set_current_hpos(65);      // column 67
        l2.set_active_bank(0x08);
        l2.rewind_to_baseline();
        for (int row = 0; row <= DISP_Y_NARROW; ++row) l2.apply_changes_for_line(row);
        render_row_sram(l2, ram, pal, buf, DISP_Y_NARROW);
        const uint32_t left  = buf[DISP_X_NARROW + 2 * 66];
        const uint32_t right = buf[DISP_X_NARROW + 2 * 67];
        check("G7-28", "256x192, NR 0x12 rewritten mid-line from a bank above 2 MB to one "
                       "below: transparent to column 66, shown from column 67",
              left == 0 && right == pal.layer2_colour(IDX) && drawn() == 2 * (256 - 67),
              DETAIL("left=%08X right=%08X drawn=%d", left, right, drawn()));
    }
    {
        // NR 0x12 = 0x6D: bank_eff = 125, so the first three 16 KB banks are
        // below 2 MB and the fourth, rows 192..254, is not.
        Ram ram(MB4); Layer2 l2;
        fill_pages(ram, 125, 4);
        setup(l2, 0, 0x6D);
        l2.set_scroll_y(255);
        render_row_sram(l2, ram, pal, buf, DISP_Y_NARROW + 128);   // row 191
        const uint32_t last = buf[DISP_X_NARROW];
        render_row_sram(l2, ram, pal, buf, DISP_Y_NARROW + 129);   // row 192
        const int above = drawn();
        check("G7-29", "256x192 Y scroll into the fourth bank past 2 MB: row 191 is shown, "
                       "row 192 is transparent (VHDL layer2.vhd:156-158, 173-175)",
              last == pal.layer2_colour(IDX) && above == 0,
              DETAIL("last=%08X above=%d", last, above));
    }
}

// =========================================================================
// Group 8 — Layer priority at the L2 boundary
// =========================================================================
//
// DEFERRED: all of G8-01..G8-05 require the compositor and sprite engine
// wired together. The Layer2 unit test cannot drive those paths.
// G8 coverage is the compositor test plan's responsibility.

// =========================================================================
// Group 9 — Negative / boundary / retracted-tautology cases
// =========================================================================
static void test_group9_boundary() {
    set_group("G9 negative/boundary");
    Ram ram; PaletteManager pal;
    Layer2 l2;
    uint32_t buf[BUF_WIDTH];

    // ---------- G9-03: clip y1 > y2 empties display ----------
    // VHDL: layer2.vhd:167 AND of two compares.
    l2.reset(); l2.set_enabled(true); l2.set_control(0x00);
    pal.reset();
    pal.set_global_transparency(0xFE);
    fill_256x192(ram, 8, [](int x, int y){ (void)x; (void)y; return uint8_t{0x5A}; });
    set_l2_palette_8bit(pal, 0x5A, 0x1C);
    l2.set_clip_x1(0);   l2.set_clip_x2(255);
    l2.set_clip_y1(200); l2.set_clip_y2(100);
    bool any = false;
    for (int row = 0; row < 256 && !any; ++row) {
        render_row(l2, ram, pal, buf, row);
        for (int i = 0; i < BUF_WIDTH; ++i)
            if (buf[i] != 0) { any = true; break; }
    }
    check("G9-03", "narrow clip y1=200 > y2=100 ⇒ no L2 pixels anywhere",
          any == false);

    // ---------- G9-05: wide mode clip x2=0xFF covers all 320 source cols ----------
    // VHDL: layer2.vhd:134  clip_x2_q = x2 & '1' = 0x1FF = 511, covers 0..319.
    // G104 Phase 3: 320-mode source pixels are pixel-doubled into the full
    // 640-wide framebuffer, so all 640 cells should be opaque.
    l2.reset(); l2.set_enabled(true); l2.set_control(0x10);
    pal.reset();
    pal.set_global_transparency(0xFE);
    fill_320x256(ram, 8, [](int x, int y){ (void)x; (void)y; return uint8_t{0x5A}; });
    set_l2_palette_8bit(pal, 0x5A, 0x1C);
    l2.set_clip_x1(0); l2.set_clip_x2(0xFF);
    l2.set_clip_y1(0); l2.set_clip_y2(255);
    render_row(l2, ram, pal, buf, 0);
    bool all_visible = true;
    for (int col = 0; col < BUF_WIDTH; ++col) {
        if (buf[col] != pal.layer2_colour(0x5A)) {
            all_visible = false;
            break;
        }
    }
    check("G9-05", "wide clip x2=0xFF renders all 640 framebuffer cells (320 src cols ×2)",
          all_visible);

    // G9-04 — COVERED ELSEWHERE (not a skip). RETIRED in the plan doc
    // 2026-09-24 (GH #201).
    // The "wide branch" is the WIDE-MODE-ONLY wrap correction
    // `x(8 downto 6) <= x_pre(8 downto 6) + "011"` at layer2.vhd:152.
    // G3-12 runs in wide mode — setup_wide(200) — with scroll_x = 100, so
    // x_pre = 100 < 320, the branch guard holds and the correction is NOT
    // applied; the row only passes if column 0 sources source-column 100.
    // That IS G9-04's claim. Re-running the same stimulus under a second
    // ID adds no signal. (An earlier wording here called G3-12 a
    // "narrow-scroll path" — backwards; G3-12 is a wide-mode row.)

    // G9-06 — UNOBSERVABLE (not a skip).
    // `hc_eff <= hc + 1` at layer2.vhd:148 is a VHDL internal pipeline
    // signal. The C++ Layer2 class has no per-hcount observable — it
    // renders whole rows via render_row(). There is no surface at which
    // the one-pixel hc lookahead can be compared against a reference.

    // DEFERRED (tracked separately via log_deferred):
    //   G9-01 (NR 0x69 disable path) — not modelled in Layer2 class.
    //   G9-02 (port 0x123B read-back 0x00 at reset) — port dispatcher test.

    // L2-G17-01 — RESOLVED 2026-05-01.
    // The "two-copies" symptom was three independent VHDL-faithfulness
    // coordinate-space bugs cancelling each other (G164v2 fix series,
    // commits cde0a45 / f5bed99 / 8fcb345 / 460fac6): per-scanline
    // change-log tag space, Copper cvc origin, Layer2 clip-on-source,
    // and per-line snapshot indexing all needed `min_vactive`-based
    // coordinates rather than raw VC. parallax.nex now visually matches
    // CSpect end-to-end.
    //
    // No skip(): the row is intentionally retired. Live coverage, by REAL
    // row ID and file (an earlier wording here used "G10/G10b/G10c/G10d/
    // G10e", which are this file's FUNCTION names rather than row IDs, and
    // put PSCAN-VBLANK-COALESCE-01 in the wrong suite):
    //   - PSCAN-VBLANK-COALESCE-01
    //     test/compositor/compositor_integration_test.cpp:498
    //   - PSCAN-G10-01 .. PSCAN-G10-05
    //     test/compositor/compositor_test.cpp:4052-4400
    //   - this suite's per-scanline change-log rows: G10-01..G10-05,
    //     G10-G05-01a..G10-G05-02, G10-G09-01a..G10-G09-02
    //   - the pinned 100-frame parallax-demo screenshot baseline.

    // WONT G9-G28-01 — VHDL layer2.vhd:148 `hc_eff <= hc + 1` column-pipeline
    // observable. Today's Layer 2 renderer is scanline-granular: the +1 lift
    // folds into the address formula and cannot be observed standalone. The
    // gating dependency is NOT G117 (Copper cycle-accurate scheduler — already
    // CLOSED via copper_integration_test G117-MPC-01); it is a separate
    // pixel-granular Layer 2 renderer refactor (architectural-grade, touches
    // the renderer hot path every scanline). Practical demand for per-pixel
    // L2 timing observability in jnext-target software (NextZXOS + modern
    // Next demos) is essentially zero. Revisit only if a specific demo or
    // program demonstrates per-pixel L2 timing sensitivity that cannot be
    // resolved through other means. See G28.
}

// =========================================================================
// Deferred / integration coverage summary
// =========================================================================
// Emitted at the end of a run for anyone looking at the numbers. Kept as
// a single logged line per deferred ID so the counts line up with the
// plan's 94-test total.
// =========================================================================
// Group 12 — beam-time fetch (GH #362)
// =========================================================================
//
// ORACLE (layer2.vhd + zxula_timing.vhd, re-derived here, NOT taken from the
// emulator): Layer 2 requests one byte per 7 MHz tick, one pixel ahead of the
// one being drawn - layer2.vhd `hc_eff <= hc + 1`, the SRAM address register
// and request toggle update at sc = "00" - so the pixel at column X is fetched
// while the counter reads X - 1. The counter is phc (256x192) or whc
// (320x256 and 640x256), which read p / w at raw hc c_min_hactive + 1 + p /
// c_min_hactive - 31 + w (zxula_timing.vhd:476-522). With c_min_hactive = 128
// (origin 116):
//   256x192   fetch of column X  = raw hc 128 + X
//   320x256   fetch of column X  = raw hc  96 + X
//   640x256   fetch of byte col  = raw hc  96 + col
// A write is seen by a fetch when its (line, hc) tag is at or before the
// instant. Every write below is 2 ticks from the instant it is compared with.

namespace {
constexpr int kBeamOrigin = 116;

struct L2BeamBed {
    Ram ram;
    Rom rom;
    Mmu mmu;
    PaletteManager pal;
    Layer2 l2;
    uint32_t buf[BUF_WIDTH];
    explicit L2BeamBed(uint8_t control) : ram(), rom(), mmu(ram, rom) {
        mmu.reset();
        pal.reset();
        pal.set_global_transparency(0x01);
        set_l2_palette_8bit(pal, 0x01, 0xFC);
        set_l2_palette_8bit(pal, 0x02, 0x1C);
        set_l2_palette_8bit(pal, 0x03, 0x03);
        l2.reset();
        l2.set_enabled(true);
        l2.set_control(control);
        l2.set_beam_log(&mmu.sram_log());
    }
    // Frame-start content (what the RAM holds when the frame begins).
    void put(uint32_t l2_addr, uint8_t v) { ram.write(cpp_ram_addr(8, l2_addr), v); }
    void begin(bool arm = true) {
        mmu.attr_mux_start_frame(kBeamOrigin, 0);
        if (arm) mmu.sram_log_arm();
        l2.start_frame();
    }
    // A write by a non-CPU writer (coarse tag) to the SRAM byte of l2_addr,
    // through a normal MMU slot.
    void wr(uint32_t l2_addr, uint8_t v, int line, int hc) {
        const uint32_t a = cpp_ram_addr(8, l2_addr);
        mmu.set_page(4, static_cast<uint8_t>(a >> 13));
        mmu.attr_mux_set_current_line(line);
        mmu.attr_mux_set_current_hc(hc);
        mmu.write(static_cast<uint16_t>(0x8000u + (a & 0x1FFFu)), v);
    }
    uint32_t px(int fb_row, int dst_idx) {
        mmu.attr_mux_rewind_to_baseline();
        mmu.attr_mux_apply_line(fb_row);
        l2.rewind_to_baseline();
        l2.apply_changes_for_line(fb_row);
        render_row(l2, ram, pal, buf, fb_row);
        return buf[dst_idx];
    }
    uint32_t col(uint8_t idx) const { return pal.layer2_colour(idx); }

    // put() / wr() / px() at an absolute SRAM address, any 16 KB bank (bank =
    // address >> 14), and px() with the Next SRAM layout (rom_in_sram:
    // bank_eff = NR 0x12 + 16, layer2.vhd:172).
    void put_sram(uint32_t a, uint8_t v) { ram.write(a, v); }
    void wr_sram(uint32_t a, uint8_t v, int line, int hc) {
        mmu.set_page(4, static_cast<uint8_t>(a >> 13));
        mmu.attr_mux_set_current_line(line);
        mmu.attr_mux_set_current_hc(hc);
        mmu.write(static_cast<uint16_t>(0x8000u + (a & 0x1FFFu)), v);
    }
    uint32_t px_sram(int fb_row, int dst_idx) {
        mmu.attr_mux_rewind_to_baseline();
        mmu.attr_mux_apply_line(fb_row);
        l2.rewind_to_baseline();
        l2.apply_changes_for_line(fb_row);
        render_row_sram(l2, ram, pal, buf, fb_row);
        return buf[dst_idx];
    }
};
} // namespace

static void test_group12_beam_fetch() {
    set_group("G12 beam fetch");

    // L2-BR-01 (256x192, pixel x=50, y=10): a write after the beam passed the
    // row (post-display line 260) is for the next frame.
    {
        const uint32_t a = 10u * 256u + 50u;
        const int row = DISP_Y_NARROW + 10, dst = DISP_X_NARROW + 2 * 50;
        L2BeamBed b(0x00);
        b.put(a, 2);
        b.begin();
        b.wr(a, 3, 260, 0);
        const bool now_old = b.px(row, dst) == b.col(2);
        b.begin();
        const bool next_new = b.px(row, dst) == b.col(3);
        check("L2-BR-01", "layer2.vhd hc_eff = hc + 1 - a byte written in the "
              "post-display lines is seen by the next frame only",
              now_old && next_new && b.col(2) != b.col(3),
              DETAIL("this frame old=%d next frame new=%d", now_old, next_new));
    }

    // L2-BR-02: same row, 2 ticks after / before pixel 50's fetch (raw hc 178).
    {
        const uint32_t a = 10u * 256u + 50u;
        const int row = DISP_Y_NARROW + 10, dst = DISP_X_NARROW + 2 * 50;
        L2BeamBed late(0x00), early(0x00);
        late.put(a, 2); early.put(a, 2);
        late.begin(); early.begin();
        late.wr(a, 3, row, 128 + 50 + 2);
        early.wr(a, 3, row, 128 + 50 - 2);
        const bool late_old = late.px(row, dst) == late.col(2);
        const bool early_new = early.px(row, dst) == early.col(3);
        check("L2-BR-02", "layer2.vhd hc_eff = hc + 1, zxula_timing.vhd:510-522 "
              "- 256x192: pixel 50 is fetched at raw hc 178; a write 2 ticks "
              "after is old, 2 ticks before is new",
              late_old && early_new,
              DETAIL("late old=%d early new=%d", late_old, early_new));
    }

    // L2-BR-03: 320x256, column 100 of row 20 (address x*256+y): raw hc 196.
    {
        const uint32_t a = 100u * 256u + 20u;
        L2BeamBed late(0x10), early(0x10);
        late.put(a, 2); early.put(a, 2);
        late.begin(); early.begin();
        late.wr(a, 3, 20, 96 + 100 + 2);
        early.wr(a, 3, 20, 96 + 100 - 2);
        const bool late_old = late.px(20, 2 * 100) == late.col(2);
        const bool early_new = early.px(20, 2 * 100) == early.col(3);
        check("L2-BR-03", "layer2.vhd hc_eff = hc + 1, zxula_timing.vhd:476-492 "
              "- 320x256: column 100 is fetched at raw hc 196 (whc origin, not "
              "phc); a write 2 ticks after is old, 2 ticks before is new",
              late_old && early_new,
              DETAIL("late old=%d early new=%d", late_old, early_new));
    }

    // L2-BR-04: 640x256, byte column 100 (two pixels per byte): raw hc 196.
    {
        const uint32_t a = 100u * 256u + 20u;
        L2BeamBed late(0x20), early(0x20);
        late.put(a, 0x23); early.put(a, 0x23);
        late.begin(); early.begin();
        late.wr(a, 0x32, 20, 96 + 100 + 2);
        early.wr(a, 0x32, 20, 96 + 100 - 2);
        const bool late_old = late.px(20, 2 * 100) == late.col(2);
        const bool early_new = early.px(20, 2 * 100) == early.col(3);
        check("L2-BR-04", "layer2.vhd hc_eff = hc + 1, zxula_timing.vhd:476-492 "
              "- 640x256: one byte (two pixels) per tick, byte column 100 is "
              "fetched at raw hc 196; the left pixel is old after, new before",
              late_old && early_new,
              DETAIL("late old=%d early new=%d", late_old, early_new));
    }

    // L2-BR-05: an address written twice in the frame (rows 30 and 80), read
    // by row 50: the first value; a neighbour written once, at row 80, shows
    // the frame-start value (the first write's `prev`), not the live one.
    {
        const uint32_t a0 = 18u * 256u + 60u, a1 = 18u * 256u + 61u;
        const int row = DISP_Y_NARROW + 18;   // 50
        L2BeamBed b(0x00);
        b.put(a0, 2); b.put(a1, 2);
        b.begin();
        b.wr(a0, 3, 30, 0);
        b.wr(a0, 1, 80, 0);
        b.wr(a1, 3, 80, 0);
        const uint32_t twice = b.px(row, DISP_X_NARROW + 2 * 60);
        const uint32_t once  = b.px(row, DISP_X_NARROW + 2 * 61);
        check("L2-BR-05", "layer2.vhd hc_eff = hc + 1 - an address written at "
              "rows 30 and 80 shows the row-30 value on row 50; one written "
              "only at row 80 shows its frame-start value",
              twice == b.col(3) && once == b.col(2),
              DETAIL("twice=0x%08X (want 0x%08X) once=0x%08X (want 0x%08X)",
                     twice, b.col(3), once, b.col(2)));
    }

    // L2-BR-06: Layer 2 disabled at row 60 and enabled again at row 120, one
    // write at row 90 and none after: row 40 (before the disable) shows the
    // frame-start value; row 130 (after the enable) shows the row-90 value.
    {
        const uint32_t early_a = 10u * 256u + 40u, late_a = 10u * 256u + 130u;
        L2BeamBed b(0x10);
        b.put(early_a, 2); b.put(late_a, 2);
        b.begin();
        b.l2.set_current_line(60);  b.l2.set_enabled(false);
        b.l2.set_current_line(120); b.l2.set_enabled(true);
        b.wr(early_a, 3, 90, 0);
        b.wr(late_a, 3, 90, 0);
        const uint32_t r40  = b.px(40, 2 * 10);
        const uint32_t r130 = b.px(130, 2 * 10);
        check("L2-BR-06", "layer2.vhd hc_eff = hc + 1 - recording does not "
              "depend on Layer 2 being enabled: with the layer off from row 60 "
              "to 119, a row-90 write is old on row 40 and new on row 130",
              r40 == b.col(2) && r130 == b.col(3),
              DETAIL("row40=0x%08X (want 0x%08X) row130=0x%08X (want 0x%08X)",
                     r40, b.col(2), r130, b.col(3)));
    }

    // L2-BR-07: logging armed mid-frame (Layer 2 turned on at row 60): a write
    // BEFORE the arming (row 30) is not logged, yet rows after it are right -
    // the first logged write's `prev` is the byte at the arming.
    {
        const uint32_t a = 10u * 256u + 100u;
        L2BeamBed b(0x10);
        b.put(a, 2);
        b.begin(/*arm=*/false);
        b.wr(a, 3, 30, 0);          // before the arming: not logged
        b.mmu.sram_log_arm();
        b.wr(a, 1, 150, 0);         // after the beam passed row 100
        const uint32_t got = b.px(100, 2 * 10);
        check("L2-BR-07", "layer2.vhd hc_eff = hc + 1 - logging armed at row "
              "60: a row-30 write is seen by row 100 (via the next write's "
              "prev), the row-150 write is not",
              got == b.col(3),
              DETAIL("got=0x%08X (want 0x%08X)", got, b.col(3)));
    }

    // L2-BR-08: a frame with no writes shows the RAM as it now is, however it
    // got there (loader, state load): the previous frame's log is gone.
    {
        const uint32_t a = 10u * 256u + 50u;
        const int row = DISP_Y_NARROW + 10, dst = DISP_X_NARROW + 2 * 50;
        L2BeamBed b(0x00);
        b.put(a, 2);
        b.begin();
        b.wr(a, 3, 260, 0);
        (void)b.px(row, dst);
        b.begin();
        b.put(a, 1);                // poked outside any write path
        const uint32_t got = b.px(row, dst);
        check("L2-BR-08", "layer2.vhd hc_eff = hc + 1 - the log restarts every "
              "frame: a frame without writes shows the RAM as it is",
              got == b.col(1), DETAIL("got=0x%08X (want 0x%08X)", got, b.col(1)));
    }

    // L2-BR-09..13: which 16 KB SRAM banks a span fetches (layer2.vhd:160
    // address, :172-173 bank_eff + addr(16:14)). A 256x192 row reads one
    // bank, `'0' & y & x(7:0)` with y fixed; a wide row reads x*256 + y with
    // x up to 511, so x(8:6) picks one of eight. A write the replay must show
    // is in the bank the span fetches, wherever else the frame wrote.

    // L2-BR-09 (256x192, bank 8 = SRAM banks 8-10): a write after the beam
    // passed row 100 (y(7:6) = 01: bank 9), between writes to banks 30 and
    // 31, which Layer 2 does not show; row 10 (bank 8, never written) shows
    // its byte.
    {
        const uint32_t a = 100u * 256u + 50u, c = 10u * 256u + 50u;
        const int dst = DISP_X_NARROW + 2 * 50;
        L2BeamBed b(0x00);
        b.put(a, 2); b.put(c, 1);
        b.begin();
        b.wr_sram(30u * 16384u + 7u, 0x11, 5, 0);
        b.wr(a, 3, 260, 0);
        b.wr_sram(31u * 16384u + 7u, 0x22, 270, 0);
        const uint32_t r100 = b.px(DISP_Y_NARROW + 100, dst);
        const uint32_t r10  = b.px(DISP_Y_NARROW + 10, dst);
        check("L2-BR-09", "layer2.vhd:160, 172-173: 256x192 row 100 (bank 9) "
              "shows the old byte of a write made after the beam passed, "
              "between writes to banks 30 and 31; row 10 (bank 8) shows its byte",
              r100 == b.col(2) && r10 == b.col(1),
              DETAIL("row100=0x%08X (want 0x%08X) row10=0x%08X (want 0x%08X)",
                     r100, b.col(2), r10, b.col(1)));
    }

    // L2-BR-10 (320x256): column 300 of row 20 is x*256 + y = 76820, sub-bank
    // 4 (bank 12); written 2 ticks after its fetch (raw hc 396) between writes
    // to banks 30 and 31, it is old; column 10 (bank 8, never written) shows
    // its byte.
    {
        const uint32_t a = 300u * 256u + 20u, c = 10u * 256u + 20u;
        L2BeamBed b(0x10);
        b.put(a, 2); b.put(c, 1);
        b.begin();
        b.wr_sram(30u * 16384u + 7u, 0x11, 5, 0);
        b.wr(a, 3, 20, 96 + 300 + 2);
        b.wr_sram(31u * 16384u + 7u, 0x22, 270, 0);
        const uint32_t late = b.px(20, 2 * 300);
        const uint32_t clean = b.px(20, 2 * 10);
        check("L2-BR-10", "layer2.vhd:160, 172-173: 320x256 column 300 (sub-bank "
              "4) written 2 ticks after its fetch, between writes to banks 30 "
              "and 31, is old; column 10 (sub-bank 0) shows its byte",
              late == b.col(2) && clean == b.col(1),
              DETAIL("col300=0x%08X (want 0x%08X) col10=0x%08X (want 0x%08X)",
                     late, b.col(2), clean, b.col(1)));
    }

    // L2-BR-11 (640x256, Next SRAM layout): bank_eff = NR 0x12 + 16, so byte
    // column 100 of row 20 (sub-bank 1) is SRAM bank 8 + 16 + 1 = 25: a write
    // 2 ticks after its fetch is old, 2 ticks before is new.
    {
        const uint32_t a = (8u + 16u) * 16384u + 100u * 256u + 20u;
        L2BeamBed late(0x20), early(0x20);
        late.put_sram(a, 0x23); early.put_sram(a, 0x23);
        late.begin(); early.begin();
        late.wr_sram(a, 0x32, 20, 96 + 100 + 2);
        early.wr_sram(a, 0x32, 20, 96 + 100 - 2);
        const bool late_old  = late.px_sram(20, 2 * 100) == late.col(2);
        const bool early_new = early.px_sram(20, 2 * 100) == early.col(3);
        check("L2-BR-11", "layer2.vhd:172-173: 640x256 with bank_eff = NR 0x12 "
              "+ 16 (rom_in_sram): byte column 100 is SRAM bank 25; the left "
              "pixel is old after its fetch, new before",
              late_old && early_new,
              DETAIL("late old=%d early new=%d", late_old, early_new));
    }

    // L2-BR-12 (320x256, X scroll 511): column 300's x_pre = 811 wraps to
    // x = 491 (x(8:6) + 3), address 491*256 + 20 in sub-bank 7 (bank 15): a
    // write 2 ticks after its fetch (raw hc 396) is old, 2 ticks before is new.
    {
        const uint32_t a = 491u * 256u + 20u;
        L2BeamBed late(0x10), early(0x10);
        for (L2BeamBed* p : {&late, &early}) {
            p->l2.set_scroll_x_lsb(0xFF);
            p->l2.set_scroll_x_msb(0x01);
            p->put(a, 2);
            p->begin();
        }
        late.wr(a, 3, 20, 96 + 300 + 2);
        early.wr(a, 3, 20, 96 + 300 - 2);
        const bool late_old  = late.px(20, 2 * 300) == late.col(2);
        const bool early_new = early.px(20, 2 * 300) == early.col(3);
        check("L2-BR-12", "layer2.vhd:152-153, 160, 172-173: 320x256 X scroll "
              "511, column 300 fetches x = 491 (sub-bank 7); a write 2 ticks "
              "after the fetch is old, 2 ticks before is new",
              late_old && early_new,
              DETAIL("late old=%d early new=%d", late_old, early_new));
    }

    // L2-BR-13 (256x192): NR 0x12 8 -> 0x10 at hpos 65 of display line 10, so
    // the bank is resampled from column 67 (seg_first_col, GH #270). A write
    // behind the beam to column 100 (bank 16) is old; in another frame one to
    // column 20 (bank 8, before the switch) is old.
    {
        const int row = DISP_Y_NARROW + 10;
        const uint32_t a_hi = 16u * 16384u + 10u * 256u + 100u;
        const uint32_t a_lo =  8u * 16384u + 10u * 256u + 20u;
        L2BeamBed second(0x00), first(0x00);
        second.put_sram(a_hi, 2); first.put_sram(a_lo, 2);
        for (L2BeamBed* p : {&second, &first}) {
            p->begin();
            p->l2.set_current_line(row);
            p->l2.set_current_hpos(65);
            p->l2.set_active_bank(0x10);
        }
        second.wr_sram(a_hi, 3, row, 128 + 100 + 2);
        first.wr_sram(a_lo, 3, row, 128 + 20 + 2);
        const uint32_t hi = second.px(row, DISP_X_NARROW + 2 * 100);
        const uint32_t lo = first.px(row, DISP_X_NARROW + 2 * 20);
        check("L2-BR-13", "layer2.vhd:120, 172-173: 256x192 with NR 0x12 8 -> "
              "0x10 from column 67: a write 2 ticks after the fetch is old both "
              "in the second span (column 100, bank 16) and the first (column 20, bank 8)",
              hi == second.col(2) && lo == first.col(2),
              DETAIL("col100=0x%08X (want 0x%08X) col20=0x%08X (want 0x%08X)",
                     hi, second.col(2), lo, first.col(2)));
    }

    // L2-BR-14 (640x256, X scroll 511): L2-BR-12's case in the 4-bit mode,
    // whose counter is also whc (layer2.vhd:147): byte column 300's x_pre =
    // 811 wraps to x = 491 (x(8:6) + 3), address 491*256 + 20 in sub-bank 7
    // (bank 15). A write 2 ticks after its fetch (raw hc 396) is old, 2 ticks
    // before is new (the left pixel is the high nibble).
    {
        const uint32_t a = 491u * 256u + 20u;
        L2BeamBed late(0x20), early(0x20);
        for (L2BeamBed* p : {&late, &early}) {
            p->l2.set_scroll_x_lsb(0xFF);
            p->l2.set_scroll_x_msb(0x01);
            p->put(a, 0x23);
            p->begin();
        }
        late.wr(a, 0x32, 20, 96 + 300 + 2);
        early.wr(a, 0x32, 20, 96 + 300 - 2);
        const bool late_old  = late.px(20, 2 * 300) == late.col(2);
        const bool early_new = early.px(20, 2 * 300) == early.col(3);
        check("L2-BR-14", "layer2.vhd:152-153, 160, 172-173: 640x256 X scroll "
              "511, byte column 300 fetches x = 491 (sub-bank 7); the left pixel "
              "is old after the fetch, new before",
              late_old && early_new,
              DETAIL("late old=%d early new=%d", late_old, early_new));
    }

    // L2-BR-15 (640x256, no scroll): byte column 200 of row 20 is 200*256 + 20
    // = 51220, sub-bank 3 (bank 11): a write 2 ticks after its fetch (raw hc
    // 296) is old, 2 ticks before is new.
    {
        const uint32_t a = 200u * 256u + 20u;
        L2BeamBed late(0x20), early(0x20);
        late.put(a, 0x23); early.put(a, 0x23);
        late.begin(); early.begin();
        late.wr(a, 0x32, 20, 96 + 200 + 2);
        early.wr(a, 0x32, 20, 96 + 200 - 2);
        const bool late_old  = late.px(20, 2 * 200) == late.col(2);
        const bool early_new = early.px(20, 2 * 200) == early.col(3);
        check("L2-BR-15", "layer2.vhd:160, 172-173: 640x256 byte column 200 "
              "(sub-bank 3); the left pixel is old after the fetch, new before",
              late_old && early_new,
              DETAIL("late old=%d early new=%d", late_old, early_new));
    }

    // L2-BR-16 / L2-BR-17 (320x256 / 640x256): L2-BR-13 in the wide modes.
    // NR 0x12 8 -> 0x10 at hpos 65 of row 20; the bank is resampled every
    // 7 MHz period (layer2.vhd:120) and the wide counter whc runs 32 ahead of
    // phc (zxula_timing.vhd:476-522), so the new bank applies from column 99
    // (seg_first_col, GH #270). A write 2 ticks after the fetch of column 20
    // (bank 8, the first span) is old; in another frame one 2 ticks after the
    // fetch of column 100 (x*256 + y in sub-bank 1, so SRAM bank 16 + 1 = 17,
    // layer2.vhd:173: the second span) is old. 320x256 shows the byte, 640x256
    // its high nibble, so the old pixel is palette entry 2 in both.
    for (const uint8_t mode : {uint8_t{0x10}, uint8_t{0x20}}) {
        const int row = 20;
        const uint8_t v_old = mode == 0x10 ? 0x02 : 0x23;
        const uint8_t v_new = mode == 0x10 ? 0x03 : 0x32;
        const uint32_t a_lo =  8u * 16384u + 20u * 256u + 20u;
        const uint32_t a_hi = 17u * 16384u + ((100u * 256u + 20u) & 0x3FFFu);
        L2BeamBed second(mode), first(mode);
        second.put_sram(a_hi, v_old); first.put_sram(a_lo, v_old);
        for (L2BeamBed* p : {&second, &first}) {
            p->begin();
            p->l2.set_current_line(row);
            p->l2.set_current_hpos(65);
            p->l2.set_active_bank(0x10);
        }
        second.wr_sram(a_hi, v_new, row, 96 + 100 + 2);
        first.wr_sram(a_lo, v_new, row, 96 + 20 + 2);
        const uint32_t hi = second.px(row, 2 * 100);
        const uint32_t lo = first.px(row, 2 * 20);
        const bool ok = hi == second.col(2) && lo == first.col(2) && first.col(2) != first.col(3);
        if (mode == 0x10)
            check("L2-BR-16", "layer2.vhd:120, 172-173: 320x256 with NR 0x12 8 -> "
                  "0x10 from column 99: a write 2 ticks after the fetch is old both in "
                  "the first span (column 20, bank 8) and the second (column 100, bank 17)",
                  ok, DETAIL("col20=0x%08X col100=0x%08X (want 0x%08X)",
                             lo, hi, first.col(2)));
        else
            check("L2-BR-17", "layer2.vhd:120, 172-173: 640x256 with NR 0x12 8 -> "
                  "0x10 from byte column 99: a write 2 ticks after the fetch is old both "
                  "in the first span (column 20, bank 8) and the second (column 100, bank 17)",
                  ok, DETAIL("col20=0x%08X col100=0x%08X (want 0x%08X)",
                             lo, hi, first.col(2)));
    }

    // L2-BR-18 (320x256, Next SRAM layout): L2-BR-11's case in 320x256 —
    // bank_eff = NR 0x12 + 16 (layer2.vhd:172), so column 100 of row 20
    // (sub-bank 1) is SRAM bank 8 + 16 + 1 = 25: a write 2 ticks after its
    // fetch is old, 2 ticks before is new.
    {
        const uint32_t a = (8u + 16u) * 16384u + 100u * 256u + 20u;
        L2BeamBed late(0x10), early(0x10);
        late.put_sram(a, 2); early.put_sram(a, 2);
        late.begin(); early.begin();
        late.wr_sram(a, 3, 20, 96 + 100 + 2);
        early.wr_sram(a, 3, 20, 96 + 100 - 2);
        const bool late_old  = late.px_sram(20, 2 * 100) == late.col(2);
        const bool early_new = early.px_sram(20, 2 * 100) == early.col(3);
        check("L2-BR-18", "layer2.vhd:172-173: 320x256 with bank_eff = NR 0x12 "
              "+ 16 (rom_in_sram): column 100 is SRAM bank 25; old after its "
              "fetch, new before",
              late_old && early_new,
              DETAIL("late old=%d early new=%d", late_old, early_new));
    }
}

static void log_deferred() {
    set_group("deferred (integration tier)");
    const char* deferred[] = {
        // Group 1 — NR register read-back through NextREG bank
        "G1-03", "G1-04", "G1-05", "G1-06", "G1-07", "G1-08", "G1-10", "G1-11",
        // Group 2 — one-pixel lookahead probe
        "G2-04", "G2-07", "G2-11", "G2-12",
        // Group 3 — pipeline/branch probes and 640 byte-level scroll
        "G3-09", "G3-11",
        // Group 4 — clip auto-index and NR 0x1C reset
        "G4-01a", "G4-01b", "G4-01c", "G4-01d", "G4-02", "G4-03", "G4-04",
        // Group 5 — palette-select isolation from ULA
        "G5-09",
        // Group 6 — compositor fallback / priority gate
        "G6-07", "G6-08", "G6-09",
        // Group 7 — port 0x123B bit map, out-of-range guard, 5-page wide fill
        "G7-06", "G7-07", "G7-08", "G7-09", "G7-10", "G7-11",
        "G7-12", "G7-13", "G7-14", "G7-15", "G7-16",
        // Group 8 — compositor test plan
        "G8-01", "G8-02", "G8-03", "G8-04", "G8-05",
        // Group 9 — NR 0x69, port 0x123B read-back
        "G9-01", "G9-02",
    };
    for (const char* id : deferred) {
        TestResult r{ g_group, id, "deferred to integration tier", true,
                      "not reachable from Layer2 unit harness" };
        g_results.push_back(r);
        // These are tracked but NOT counted as pass/fail so g_pass/g_fail
        // reflect the unit-testable subset only.
    }
}

// =========================================================================
// Group G10: per-scanline scroll snapshot
// =========================================================================
//
// Mirrors the per-scanline palette pattern. Beast.nex bottom-band parallax
// (Copper writes NR 0x16 at scanlines 163, 165, 169, 173, 179 with
// progressively higher values) requires the renderer to see each line's
// scroll value at render time, not the end-of-frame snapshot.
static void test_group10_per_scanline_scroll() {
    set_group("G10 per-scanline scroll");
    Layer2 l2;
    l2.reset();

    // Baseline: scroll values at frame start. Leave scroll_y=0 so the
    // reference and actual fixtures sample the same source row.
    l2.set_scroll_x_lsb(0x10);
    l2.start_frame();
    // G10-01 — the frame-start baseline snapshots exactly the two registers a
    // mid-frame Copper write moves. The citation sits in THIS comment and not
    // in the check() below for a historical reason: log_deferred()'s
    // `deferred[]` table above lists 43 IDs with no call of their own, and the
    // then-unbounded `next` tier handed all 43 the citation of the first
    // check() below the table — this one — measured. GH #189 bounded the tier
    // (it now refuses a call that spells a row out), so that leak is closed at
    // source; the citation stays here because moving it changes nothing.
    // VHDL zxnext.vhd:5237,5240
    check("G10-01",
          "start_frame baseline captures scroll_x_/y_",
          l2.change_log_size() == 0);

    // Mid-frame writes append to log tagged with current line.
    l2.set_current_line(50);
    l2.set_scroll_x_lsb(0x40);
    l2.set_current_line(100);
    l2.set_scroll_x_lsb(0x80);
    l2.set_current_line(150);
    l2.set_scroll_x_lsb(0xC0);
    check("G10-02",
          "three scroll writes recorded in change log (zxnext.vhd:5237)",
          l2.change_log_size() == 3);

    // After rewind, live scroll_x snaps back to baseline (0x10).
    l2.rewind_to_baseline();
    check("G10-03",
          "rewind_to_baseline restores live scroll_x to baseline "
          "(layer2.vhd:152-154)",
          l2.scroll_x() == 0x10);

    // Per-line replay walks the change-log forward; live scroll_x must
    // reflect the most recent change <= line.
    l2.apply_changes_for_line(0);
    check("G10-04a", "line 0: no change applied -> scroll_x == baseline (0x10) "
          "(layer2.vhd:152-154)",
          l2.scroll_x() == 0x10);
    l2.apply_changes_for_line(49);
    check("G10-04b", "line 49 (before first change at 50): scroll_x == 0x10 "
          "(layer2.vhd:152-154)",
          l2.scroll_x() == 0x10);
    l2.apply_changes_for_line(50);
    check("G10-04c", "line 50 (first change): scroll_x == 0x40 (layer2.vhd:152-154)",
          l2.scroll_x() == 0x40);
    l2.apply_changes_for_line(99);
    check("G10-04d", "line 99 (between 50 and 100): scroll_x == 0x40 (held) "
          "(layer2.vhd:152-154)",
          l2.scroll_x() == 0x40);
    l2.apply_changes_for_line(100);
    check("G10-04e", "line 100: scroll_x == 0x80 (layer2.vhd:152-154)",
          l2.scroll_x() == 0x80);
    l2.apply_changes_for_line(150);
    check("G10-04f", "line 150: scroll_x == 0xC0 (layer2.vhd:152-154)",
          l2.scroll_x() == 0xC0);

    // Cap honoured: changes beyond MAX_CHANGES_PER_FRAME silently dropped.
    l2.reset();
    l2.start_frame();
    for (size_t i = 0; i < Layer2::MAX_CHANGES_PER_FRAME + 5; ++i) {
        l2.set_scroll_x_lsb(static_cast<uint8_t>(i & 0xFF));
    }
    check("G10-05", "change log capped at MAX_CHANGES_PER_FRAME",
          l2.change_log_size() == Layer2::MAX_CHANGES_PER_FRAME);
}

// =========================================================================
// Group G10b: per-scanline NR 0x15 replay (G02)
// =========================================================================
//
// Renderer now mirrors PaletteManager / Layer2 per-scanline change-log
// pattern via Renderer::write_nr15 + start_frame_nr15 / rewind /
// apply_changes_for_line_nr15.  The L2 unit test verifies the *driver*
// surface (write capture + replay).  Compositor-edge validation that
// the per-line layer_priority and sprite_en actually propagate into
// the composited frame is owned by the Compositor test plan.
static void test_group10b_per_scanline_nr15() {
    set_group("G10b per-scanline NR 0x15");

    // ---------- L2P-G02-01: NR 0x15 write logged with current line ----------
    // VHDL zxnext.vhd:5232 (capture), 6799 (per-line oracle).  Two
    // writes at lines 50 and 100 must produce two log entries holding
    // the raw byte (=0x01 then =0x14) tagged with their lines.
    {
        Renderer rr; rr.reset();
        rr.start_frame_nr15();
        rr.set_current_line_nr15(50);
        rr.write_nr15(0x01);   // sprite_en=1, priority=0
        rr.set_current_line_nr15(100);
        rr.write_nr15(0x14);   // sprite_en=0, priority=0b101 = ULS
        check("L2P-G02-01a", "two NR 0x15 writes appended to log",
              rr.nr15_change_log_size() == 2,
              DETAIL("nr15_change_log_size=%zu, expected 2",
                     rr.nr15_change_log_size()));
        // After write_nr15, live state reflects last write.
        check("L2P-G02-01b", "live state after writes: nr15_raw=0x14, prio=5, sprite_en=0",
              rr.nr15_raw() == 0x14
              && rr.layer_priority() == 5
              && rr.sprite_en() == false,
              DETAIL("raw=0x%02X prio=%u sprite_en=%d",
                     rr.nr15_raw(), rr.layer_priority(), rr.sprite_en()));
    }

    // ---------- L2P-G02-02: renderer apply_changes_for_line replays NR 0x15 ----------
    // VHDL zxnext.vhd:6799 — layer_priorities_0 / sprite_en_0 latched
    // on each scanline.  Sweep rows 0..150 and verify the replay path
    // exposes the correct per-line live state.
    {
        Renderer rr; rr.reset();
        rr.start_frame_nr15();
        rr.set_current_line_nr15(50);
        rr.write_nr15(0x01);
        rr.set_current_line_nr15(100);
        rr.write_nr15(0x14);

        rr.rewind_to_baseline_nr15();

        bool ok_pre  = false; // rows 0..49: (sprite_en=0, prio=0)
        bool ok_mid  = false; // rows 50..99: (sprite_en=1, prio=0)
        bool ok_post = false; // rows 100..150: (sprite_en=0, prio=5)
        for (int row = 0; row <= 150; ++row) {
            rr.apply_changes_for_line_nr15(row);
            if (row == 25) {
                ok_pre = (rr.sprite_en() == false
                       && rr.layer_priority() == 0);
            } else if (row == 75) {
                ok_mid = (rr.sprite_en() == true
                       && rr.layer_priority() == 0);
            } else if (row == 125) {
                ok_post = (rr.sprite_en() == false
                        && rr.layer_priority() == 5);
            }
        }
        check("L2P-G02-02",
              "per-line replay: rows pre/mid/post show (0,0)/(1,0)/(0,5)",
              ok_pre && ok_mid && ok_post,
              DETAIL("ok_pre=%d ok_mid=%d ok_post=%d",
                     ok_pre, ok_mid, ok_post));
    }
}

// =========================================================================
// Group G10c: per-scanline clip-window replay (G05)
// =========================================================================
//
// Layer2::set_clip_x1/x2/y1/y2 (layer2.h:86-89) now log a 4-coord
// snapshot on every write into clip_change_log_ (mirrors the scroll
// log pattern). apply_changes_for_line replays the snapshot at the
// matching line tag.
static void test_group10c_per_scanline_clip() {
    set_group("G10c per-scanline clip");

    // ---------- G10-G05-01: clip-window snapshot logged with line ----------
    // VHDL zxnext.vhd:5243, 5278 — NR 0x18 rotating-index writes feed
    // the four clip coordinates.  At line=50 we drive all four with a
    // single virtual frame to verify the log captures one entry per
    // setter call (4 entries) plus that the final 4th call's snapshot
    // matches the expected (x1=0x10, x2=0xF0, y1=0x20, y2=0xC0).
    {
        Layer2 l2; l2.reset();
        l2.start_frame();
        l2.set_current_line(50);
        l2.set_clip_x1(0x10);
        l2.set_clip_x2(0xF0);
        l2.set_clip_y1(0x20);
        l2.set_clip_y2(0xC0);
        // Each setter logs once (rotating NR 0x18 dispatches the
        // setters in sequence on the emulator side, so 4 writes => 4
        // log entries; the LAST entry holds all four target values).
        check("G10-G05-01a", "four NR 0x18 writes append four log entries",
              l2.clip_change_log_size() == 4,
              DETAIL("clip_change_log_size=%zu, expected 4",
                     l2.clip_change_log_size()));

        // Replay at line 49 — no log entry yet, so live state should be
        // baseline default (0x00, 0xFF, 0x00, 0xBF).
        l2.rewind_to_baseline();
        l2.apply_changes_for_line(49);
        check("G10-G05-01b", "line 49: baseline clip (default 0x00,0xFF,0x00,0xBF)",
              l2.clip_x1() == 0x00 && l2.clip_x2() == 0xFF
              && l2.clip_y1() == 0x00 && l2.clip_y2() == 0xBF,
              DETAIL("clip=(0x%02X,0x%02X,0x%02X,0x%02X)",
                     l2.clip_x1(), l2.clip_x2(), l2.clip_y1(), l2.clip_y2()));

        // Replay at line 50 — all 4 entries land, ending at the
        // requested (0x10, 0xF0, 0x20, 0xC0).
        l2.apply_changes_for_line(50);
        check("G10-G05-01c", "line 50: clip = (0x10, 0xF0, 0x20, 0xC0)",
              l2.clip_x1() == 0x10 && l2.clip_x2() == 0xF0
              && l2.clip_y1() == 0x20 && l2.clip_y2() == 0xC0,
              DETAIL("clip=(0x%02X,0x%02X,0x%02X,0x%02X)",
                     l2.clip_x1(), l2.clip_x2(), l2.clip_y1(), l2.clip_y2()));
    }

    // ---------- G10-G05-02: renderer replays clip per scanline ----------
    // VHDL layer2.vhd:134, 167 — clip applied per pixel via the live
    // clip_xN_q regs.  rows above the change use baseline; rows from
    // the change line onward use the new clip.
    {
        Ram ram; PaletteManager pal;
        Layer2 l2; l2.reset();
        l2.set_enabled(true);
        l2.set_control(0x00);  // 256x192 mode
        pal.reset();
        pal.set_global_transparency(0xFE);  // ensure 0x5A is opaque
        // Fill all rows uniformly with palette idx 0x5A.
        fill_256x192(ram, 8, [](int x, int y){ (void)x; (void)y; return uint8_t{0x5A}; });
        set_l2_palette_8bit(pal, 0x5A, 0x1C);

        // Schedule a per-line clip change at scanline 50.
        // We move x1 from 0x00 to 0x10 (clip narrows from the left).
        l2.start_frame();
        l2.set_current_line(50);
        l2.set_clip_x1(0x10);
        l2.set_clip_x2(0xF0);
        l2.set_clip_y1(0x00);
        l2.set_clip_y2(0xBF);

        l2.rewind_to_baseline();

        // Sweep rows 0..lines_per_frame, applying log entries in
        // monotonic order (mirrors the live render-frame loop).
        // We only render the two diagnostic rows (49 and 82) but must
        // call apply_changes_for_line for every intervening row so the
        // cursor advances past line 50.
        uint32_t buf[BUF_WIDTH];
        bool row49_left_visible = false;
        bool row82_left_clipped = false;
        bool row82_right_visible = false;
        for (int row = 0; row < 100; ++row) {
            l2.apply_changes_for_line(row);
            if (row == 49) {
                render_row(l2, ram, pal, buf, row);
                // fb row 49 = display row 17 — visible content under
                // baseline clip.
                row49_left_visible = (buf[DISP_X_NARROW + 0]
                                     == pal.layer2_colour(0x5A));
            } else if (row == 82) {
                // Framebuffer row 82 = display row 50, post-clip-change.
                // X clip 0x10..0xF0 blocks col 0..0x0F => display col 0
                // (framebuffer col 32) transparent; col 0x10 visible.
                render_row(l2, ram, pal, buf, row);
                row82_left_clipped  = (buf[DISP_X_NARROW + 0] == 0);
                row82_right_visible = (buf[DISP_X_NARROW + 2 * 0x10]
                                      == pal.layer2_colour(0x5A));
            }
        }

        check("G10-G05-02",
              "row<change uses baseline clip; row>=change uses new clip",
              row49_left_visible && row82_left_clipped
                && row82_right_visible,
              DETAIL("row49_left_vis=%d row82_left_clip=%d row82_right_vis=%d",
                     row49_left_visible, row82_left_clipped,
                     row82_right_visible));
    }
}

// =========================================================================
// Group G10d: per-scanline NR 0x12/0x13 active-bank replay (G09)
// =========================================================================
//
// Layer2::set_active_bank / set_shadow_bank now log to bank_change_log_
// (parallel struct to ScrollChange). apply_changes_for_line replays
// the snapshot at the matching line tag.
static void test_group10d_per_scanline_bank() {
    set_group("G10d per-scanline NR 0x12/0x13");

    // ---------- G10-G09-01: bank write logged with line tag ----------
    // VHDL zxnext.vhd:5220, 1135 — NR 0x12 captures into
    // nr_12_layer2_active_bank.  Layer2::set_active_bank logs a
    // (line, active_bank, shadow_bank) snapshot.
    {
        Layer2 l2; l2.reset();   // baseline NR 0x12 = 0x08
        l2.start_frame();
        l2.set_current_line(64);
        l2.set_active_bank(0x10);
        check("G10-G09-01a", "NR 0x12 write logged once at line=64",
              l2.bank_change_log_size() == 1,
              DETAIL("bank_change_log_size=%zu, expected 1",
                     l2.bank_change_log_size()));

        // Replay-side: rewind, then apply lines 0..200. Line 64 fires
        // the change; before that, baseline (0x08); after, new (0x10).
        l2.rewind_to_baseline();
        l2.apply_changes_for_line(63);
        bool baseline_held = (l2.active_bank() == 0x08);
        l2.apply_changes_for_line(64);
        bool new_after = (l2.active_bank() == 0x10);
        l2.apply_changes_for_line(100);
        bool still_held = (l2.active_bank() == 0x10);
        check("G10-G09-01b",
              "rewind+replay: lines<64 baseline 0x08; lines>=64 new 0x10",
              baseline_held && new_after && still_held,
              DETAIL("active_bank live=0x%02X (baseline=%d, new=%d, held=%d)",
                     l2.active_bank(), baseline_held, new_after, still_held));
    }

    // ---------- G10-G09-02: renderer fetches per-line active bank ----------
    // VHDL layer2.vhd:172 — bank flop on CLK_7.  Render: above line 64
    // sample old bank (0x08); from line 64 sample new (0x10).  Both
    // banks are pre-populated with distinct markers so a wrong bank
    // produces a distinguishable colour.
    {
        Ram ram; PaletteManager pal;
        Layer2 l2; l2.reset();
        l2.set_enabled(true);
        l2.set_control(0x00);  // 256x192
        pal.reset();
        pal.set_global_transparency(0xFE);
        // Bank 0x08: marker 0x5A; bank 0x10: marker 0x6B.
        fill_256x192(ram, 0x08, [](int x, int y){ (void)x; (void)y; return uint8_t{0x5A}; });
        fill_256x192(ram, 0x10, [](int x, int y){ (void)x; (void)y; return uint8_t{0x6B}; });
        // Both palette entries opaque (ne 0xFE).
        set_l2_palette_8bit(pal, 0x5A, 0x1C);
        set_l2_palette_8bit(pal, 0x6B, 0x38);

        l2.start_frame();
        l2.set_current_line(64);
        l2.set_active_bank(0x10);
        l2.rewind_to_baseline();

        uint32_t buf[BUF_WIDTH];
        bool above_old = false;
        bool below_new = false;
        for (int row = 0; row < 200; ++row) {
            l2.apply_changes_for_line(row);
            if (row == 50) {     // pre-change: bank 0x08 -> 0x5A
                render_row(l2, ram, pal, buf, row);
                above_old = (buf[DISP_X_NARROW + 0]
                            == pal.layer2_colour(0x5A));
            } else if (row == 150) {  // post-change: bank 0x10 -> 0x6B
                render_row(l2, ram, pal, buf, row);
                below_new = (buf[DISP_X_NARROW + 0]
                            == pal.layer2_colour(0x6B));
            }
        }
        check("G10-G09-02",
              "rows<64 sample old bank 0x08; rows>=64 sample new 0x10",
              above_old && below_new,
              DETAIL("above_old=%d below_new=%d", above_old, below_new));
    }
}

// ============================================================================
// Group G10f: mid-line bank / scroll segmentation (GH #270)
// ============================================================================
//
// The bank (NR 0x12) and scroll (NR 0x16/0x17/0x71) change logs carry the
// COLUMN each write landed at, not just its scanline, and render_scanline
// draws the line as one span per segment. Before GH #270 the last write on
// a line won and the whole line came from it.
//
// The hpos -> first-affected-source-column mapping under test is derived in
// seg_first_col() in src/video/layer2.cpp from copper.vhd:94,
// zxnext.vhd:4709-4731, layer2.vhd:110-122,145-148 and
// zxula_timing.vhd:476-520; it is `hpos + 2` narrow and `hpos + 34` wide.
// Its external check is MAME 0.289 (`tbblue`), which puts the boundary of
// the reporter's WAIT(line, hpos=8) case at display column 67 — the same
// column these rows assert, reached here by setting hpos directly.
static void test_group10f_midline_segments() {
    set_group("G10f mid-line segments");

    // Column 67 is the MAME-checked boundary of the GH #270 repro; these are
    // the hpos values that land a write there in each mode.
    constexpr int kHposCol67Narrow = 67 - 2;    // 65
    constexpr int kHposCol99Wide   = 99 - 34;   // 65 — the same physical spot

    // ---------- GH270-01: the hpos -> column mapping itself ----------
    // layer2.vhd:145-148 `hc_eff = (phc|whc) + 1` plus the CLK_7 resample at
    // :110-122, with whc = phc + 32 (zxula_timing.vhd:476-520). One write,
    // read back through both mode mappings: narrow +2, wide +34.
    {
        Layer2 l2; l2.reset();
        l2.start_frame();
        l2.set_current_line(100);
        l2.set_current_hpos(kHposCol67Narrow);
        l2.set_active_bank(0x10);
        l2.rewind_to_baseline();
        l2.apply_changes_for_line(100);
        const bool two_segments = (l2.line_segment_count() == 2);
        const int narrow_col = l2.segment_first_column(1, /*wide=*/false);
        const int wide_col   = l2.segment_first_column(1, /*wide=*/true);
        check("L2-GH270-01",
              "hpos 65 -> source column 67 narrow / 99 wide (the 32-column "
              "wide-mode overscan apart)",
              two_segments && narrow_col == 67 && wide_col == 99,
              DETAIL("segments=%zu narrow=%d wide=%d",
                     l2.line_segment_count(), narrow_col, wide_col));
    }

    // ---------- GH270-02: two bank writes on one line, 256x192 ----------
    // THE FILED DEFECT. zxnext.vhd:5220 latches NR 0x12; layer2.vhd:113-121
    // resamples it every CLK_7, so the second write cannot retro-actively
    // repaint the columns the first one owned.
    {
        Ram ram; PaletteManager pal;
        Layer2 l2; l2.reset();
        l2.set_enabled(true);
        l2.set_control(0x00);            // 256x192 8bpp
        pal.reset();
        pal.set_global_transparency(0xFE);
        fill_256x192(ram, 0x08, [](int, int){ return uint8_t{0x5A}; });
        fill_256x192(ram, 0x10, [](int, int){ return uint8_t{0x6B}; });
        set_l2_palette_8bit(pal, 0x5A, 0x1C);
        set_l2_palette_8bit(pal, 0x6B, 0x38);

        l2.start_frame();
        l2.set_current_line(132);   // fb row 132 = display line 100
        l2.set_current_hpos(kHposCol67Narrow);
        l2.set_active_bank(0x10);        // takes over at column 67
        l2.set_current_hpos(300);        // past the right edge — next line only
        l2.set_active_bank(0x08);
        l2.rewind_to_baseline();

        uint32_t buf[BUF_WIDTH];
        for (int row = 0; row <= 132; ++row) l2.apply_changes_for_line(row);
        render_row(l2, ram, pal, buf, 132);   // fb row 132 = display line 100
        const bool left_old  = buf[DISP_X_NARROW + 2 * 66]
                            == pal.layer2_colour(0x5A);
        const bool right_new = buf[DISP_X_NARROW + 2 * 67]
                            == pal.layer2_colour(0x6B);
        const bool tail_new  = buf[DISP_X_NARROW + 2 * 255]
                            == pal.layer2_colour(0x6B);
        check("L2-GH270-02",
              "two NR 0x12 writes on one line: bank 0x08 to column 66, "
              "bank 0x10 from 67 - the second write does not repaint the line",
              left_old && right_new && tail_new,
              DETAIL("left_old=%d right_new=%d tail_new=%d",
                     left_old, right_new, tail_new));
    }

    // ---------- GH270-03: same, 320x256 wide mode ----------
    // layer2.vhd:147 selects i_whc for every wide resolution, so the same
    // write lands 32 columns further right in the 320-wide source space.
    {
        Ram ram; PaletteManager pal;
        Layer2 l2; l2.reset();
        l2.set_enabled(true);
        l2.set_control(0x10);            // 320x256 8bpp
        pal.reset();
        pal.set_global_transparency(0xFE);
        fill_320x256(ram, 0x08, [](int, int){ return uint8_t{0x5A}; });
        fill_320x256(ram, 0x10, [](int, int){ return uint8_t{0x6B}; });
        set_l2_palette_8bit(pal, 0x5A, 0x1C);
        set_l2_palette_8bit(pal, 0x6B, 0x38);

        l2.start_frame();
        l2.set_current_line(100);
        l2.set_current_hpos(kHposCol99Wide);
        l2.set_active_bank(0x10);
        l2.rewind_to_baseline();

        uint32_t buf[BUF_WIDTH];
        for (int row = 0; row <= 100; ++row) l2.apply_changes_for_line(row);
        render_row(l2, ram, pal, buf, 100);
        const bool left_old  = buf[2 * 98] == pal.layer2_colour(0x5A);
        const bool right_new = buf[2 * 99] == pal.layer2_colour(0x6B);
        check("L2-GH270-03",
              "320x256: the same write splits the line at source column 99",
              left_old && right_new,
              DETAIL("left_old=%d right_new=%d", left_old, right_new));
    }

    // ---------- GH270-04: same, 640x256 4bpp ----------
    // The byte column IS hc_eff here too (two 14 MHz pixels per 7 MHz
    // period), so the split lands on the same column index as 320-mode.
    {
        Ram ram; PaletteManager pal;
        Layer2 l2; l2.reset();
        l2.set_enabled(true);
        l2.set_control(0x20);            // 640x256 4bpp
        pal.reset();
        pal.set_global_transparency(0xFE);
        fill_640x256(ram, 0x08, [](int, int){ return uint8_t{0x55}; });
        fill_640x256(ram, 0x10, [](int, int){ return uint8_t{0x66}; });
        set_l2_palette_8bit(pal, 0x05, 0x1C);
        set_l2_palette_8bit(pal, 0x06, 0x38);

        l2.start_frame();
        l2.set_current_line(100);
        l2.set_current_hpos(kHposCol99Wide);
        l2.set_active_bank(0x10);
        l2.rewind_to_baseline();

        uint32_t buf[BUF_WIDTH];
        for (int row = 0; row <= 100; ++row) l2.apply_changes_for_line(row);
        render_row(l2, ram, pal, buf, 100);
        const bool left_old  = buf[98 * 2] == pal.layer2_colour(0x05)
                            && buf[98 * 2 + 1] == pal.layer2_colour(0x05);
        const bool right_new = buf[99 * 2] == pal.layer2_colour(0x06)
                            && buf[99 * 2 + 1] == pal.layer2_colour(0x06);
        check("L2-GH270-04",
              "640x256 4bpp: the split lands on byte column 99, both nibbles",
              left_old && right_new,
              DETAIL("left_old=%d right_new=%d", left_old, right_new));
    }

    // ---------- GH270-05: mid-line NR 0x16 (X scroll) ----------
    // layer2.vhd:116 resamples i_scroll_x on the same CLK_7 edge as the
    // bank, so a mid-line X-scroll write segments the line identically.
    {
        Ram ram; PaletteManager pal;
        Layer2 l2; l2.reset();
        l2.set_enabled(true);
        l2.set_control(0x00);
        pal.reset();
        pal.set_global_transparency(0xFE);
        fill_256x192(ram, 0x08,
                     [](int x, int){ return static_cast<uint8_t>(x); });
        for (int i = 0; i < 256; ++i)
            set_l2_palette_8bit(pal, static_cast<uint8_t>(i),
                                static_cast<uint8_t>((i * 7) | 1));

        l2.start_frame();
        l2.set_current_line(132);   // fb row 132 = display line 100
        l2.set_current_hpos(kHposCol67Narrow);
        l2.set_scroll_x_lsb(4);
        l2.rewind_to_baseline();

        uint32_t buf[BUF_WIDTH];
        for (int row = 0; row <= 132; ++row) l2.apply_changes_for_line(row);
        render_row(l2, ram, pal, buf, 132);
        const bool distinct = pal.layer2_colour(100) != pal.layer2_colour(104);
        const bool post = buf[DISP_X_NARROW + 2 * 100] == pal.layer2_colour(104);
        const bool pre  = buf[DISP_X_NARROW + 2 *  66] == pal.layer2_colour(66);
        check("L2-GH270-05",
              "mid-line NR 0x16: columns before 67 unscrolled, from 67 on "
              "shifted by 4",
              distinct && pre && post,
              DETAIL("distinct=%d col66_unscrolled=%d col100_scrolled=%d",
                     distinct, pre, post));
    }

    // ---------- GH270-06: mid-line NR 0x17 (Y scroll) ----------
    // layer2.vhd:117 - i_scroll_y is resampled per CLK_7 too, and feeds
    // y_pre per pixel (:156), so the source ROW changes part-way along.
    {
        Ram ram; PaletteManager pal;
        Layer2 l2; l2.reset();
        l2.set_enabled(true);
        l2.set_control(0x00);
        pal.reset();
        pal.set_global_transparency(0xFE);
        fill_256x192(ram, 0x08,
                     [](int, int y){ return static_cast<uint8_t>(y); });
        set_l2_palette_8bit(pal, 100, 0x1C);
        set_l2_palette_8bit(pal, 105, 0x38);

        l2.start_frame();
        l2.set_current_line(132);   // fb row 132 = display line 100
        l2.set_current_hpos(kHposCol67Narrow);
        l2.set_scroll_y(5);
        l2.rewind_to_baseline();

        uint32_t buf[BUF_WIDTH];
        for (int row = 0; row <= 132; ++row) l2.apply_changes_for_line(row);
        render_row(l2, ram, pal, buf, 132);
        const bool pre  = buf[DISP_X_NARROW + 2 * 66] == pal.layer2_colour(100);
        const bool post = buf[DISP_X_NARROW + 2 * 67] == pal.layer2_colour(105);
        check("L2-GH270-06",
              "mid-line NR 0x17: source row 100 to column 66, row 105 from 67",
              pre && post,
              DETAIL("pre=%d post=%d", pre, post));
    }

    // ---------- GH270-07: off-line hpos clamps both ways ----------
    // A write before the line's first pixel owns the whole line; one past
    // the last pixel owns none of it but is still the next line's state
    // (the live registers keep advancing - that is what makes the banded
    // rows of the repro start in the PREVIOUS line's bank).
    {
        Ram ram; PaletteManager pal;
        Layer2 l2; l2.reset();
        l2.set_enabled(true);
        l2.set_control(0x00);
        pal.reset();
        pal.set_global_transparency(0xFE);
        fill_256x192(ram, 0x08, [](int, int){ return uint8_t{0x5A}; });
        fill_256x192(ram, 0x10, [](int, int){ return uint8_t{0x6B}; });
        fill_256x192(ram, 0x18, [](int, int){ return uint8_t{0x7C}; });
        set_l2_palette_8bit(pal, 0x5A, 0x1C);
        set_l2_palette_8bit(pal, 0x6B, 0x38);
        set_l2_palette_8bit(pal, 0x7C, 0xC0);

        l2.start_frame();
        l2.set_current_line(132);   // fb row 132 = display line 100
        l2.set_current_hpos(-120);       // left border: owns the whole line
        l2.set_active_bank(0x10);
        l2.set_current_hpos(300);        // right border: owns none of it
        l2.set_active_bank(0x18);
        l2.rewind_to_baseline();

        uint32_t buf[BUF_WIDTH];
        for (int row = 0; row <= 132; ++row) l2.apply_changes_for_line(row);
        render_row(l2, ram, pal, buf, 132);
        const bool head = buf[DISP_X_NARROW + 0]        == pal.layer2_colour(0x6B);
        const bool tail = buf[DISP_X_NARROW + 2 * 255]  == pal.layer2_colour(0x6B);
        l2.apply_changes_for_line(133);
        render_row(l2, ram, pal, buf, 133);
        const bool next_line = buf[DISP_X_NARROW + 0] == pal.layer2_colour(0x7C);
        check("L2-GH270-07",
              "hpos before the line owns all of it; hpos past it owns none "
              "but still becomes the next line's starting bank",
              head && tail && next_line,
              DETAIL("head=%d tail=%d next_line=%d", head, tail, next_line));
    }

    // ---------- GH270-08: writes sharing a column coalesce ----------
    // The usual Copper idiom is two MOVEs 2x28 MHz cycles apart, i.e. the
    // same 7 MHz column. They must produce ONE segment carrying the LAST
    // value, not two adjacent ones - which is also what keeps the segment
    // count bounded by the column count.
    {
        Layer2 l2; l2.reset();
        l2.start_frame();
        l2.set_current_line(100);
        l2.set_current_hpos(kHposCol67Narrow);
        l2.set_active_bank(0x10);
        l2.set_current_hpos(kHposCol67Narrow);
        l2.set_active_bank(0x18);
        l2.rewind_to_baseline();
        l2.apply_changes_for_line(100);
        check("L2-GH270-08",
              "two writes at one column coalesce into one segment, last wins",
              l2.line_segment_count() == 2 && l2.active_bank() == 0x18,
              DETAIL("segments=%zu bank=0x%02X",
                     l2.line_segment_count(), l2.active_bank()));
    }

    // ---------- GH270-09: a backwards hpos is clamped forward ----------
    // An instruction straddling a raw-line boundary has its whole Copper
    // window replayed under one line tag, so the tail carries next-line
    // columns. The stray write must not apply EARLIER than the one before
    // it: clamping it forward lands it on the SAME column, where it merges
    // into that segment rather than opening one to its left.
    {
        Ram ram; PaletteManager pal;
        Layer2 l2; l2.reset();
        l2.set_enabled(true);
        l2.set_control(0x00);
        pal.reset();
        pal.set_global_transparency(0xFE);
        fill_256x192(ram, 0x08, [](int, int){ return uint8_t{0x5A}; });
        fill_256x192(ram, 0x10, [](int, int){ return uint8_t{0x6B}; });
        fill_256x192(ram, 0x18, [](int, int){ return uint8_t{0x7C}; });
        set_l2_palette_8bit(pal, 0x5A, 0x1C);
        set_l2_palette_8bit(pal, 0x6B, 0x38);
        set_l2_palette_8bit(pal, 0x7C, 0xC0);

        l2.start_frame();
        l2.set_current_line(132);
        l2.set_current_hpos(148);        // column 150
        l2.set_active_bank(0x10);
        l2.set_current_hpos(18);         // column 20 - out of order
        l2.set_active_bank(0x18);
        l2.rewind_to_baseline();

        uint32_t buf[BUF_WIDTH];
        for (int row = 0; row <= 132; ++row) l2.apply_changes_for_line(row);
        render_row(l2, ram, pal, buf, 132);
        const int first = l2.segment_first_column(1, /*wide=*/false);
        // Column 30 is to the RIGHT of the stray write's own column (20) and
        // to the LEFT of the one it was clamped to, so it is exactly where a
        // missing clamp would show: it must still be the baseline bank.
        const bool col30  = buf[DISP_X_NARROW + 2 *  30] == pal.layer2_colour(0x5A);
        const bool col200 = buf[DISP_X_NARROW + 2 * 200] == pal.layer2_colour(0x7C);
        check("L2-GH270-09",
              "out-of-order hpos is clamped forward onto the previous "
              "segment, never applied earlier",
              l2.line_segment_count() == 2 && first == 150 && col30 && col200,
              DETAIL("segments=%zu first=%d col30=%d col200=%d",
                     l2.line_segment_count(), first, col30, col200));
    }

    // ---------- GH270-10: set_current_line re-arms the column tag ----------
    // Anything that writes without positioning itself (a soft reset, a
    // loader, any NextREG path that does not call set_current_hpos) must
    // behave exactly as it did before segmentation existed: one span, the
    // whole line. A write at the line start merges INTO segment 0, so the
    // segment count stays 1 and every column carries the new value.
    {
        Ram ram; PaletteManager pal;
        Layer2 l2; l2.reset();
        l2.set_enabled(true);
        l2.set_control(0x00);
        pal.reset();
        pal.set_global_transparency(0xFE);
        fill_256x192(ram, 0x08, [](int, int){ return uint8_t{0x5A}; });
        fill_256x192(ram, 0x10, [](int, int){ return uint8_t{0x6B}; });
        set_l2_palette_8bit(pal, 0x5A, 0x1C);
        set_l2_palette_8bit(pal, 0x6B, 0x38);

        l2.start_frame();
        l2.set_current_line(100);
        l2.set_current_hpos(200);        // a column deep inside line 100
        l2.set_current_line(132);        // new line - tag re-armed
        l2.set_active_bank(0x10);
        l2.rewind_to_baseline();

        uint32_t buf[BUF_WIDTH];
        for (int row = 0; row <= 132; ++row) l2.apply_changes_for_line(row);
        render_row(l2, ram, pal, buf, 132);
        const bool head = buf[DISP_X_NARROW + 0]       == pal.layer2_colour(0x6B);
        const bool tail = buf[DISP_X_NARROW + 2 * 255] == pal.layer2_colour(0x6B);
        check("L2-GH270-10",
              "a new scanline re-arms the column tag: an unpositioned write "
              "is one span covering the whole line",
              l2.line_segment_count() == 1 && head && tail,
              DETAIL("segments=%zu head=%d tail=%d",
                     l2.line_segment_count(), head, tail));
    }

    // ---------- GH270-11: the two logs merge by COLUMN, not by log ----------
    // Scroll and bank are separate logs; the renderer needs one ordered
    // sequence of spans, so they are merged on hpos. Here the scroll write
    // is logged FIRST but belongs to the RIGHT of the bank write.
    {
        Ram ram; PaletteManager pal;
        Layer2 l2; l2.reset();
        l2.set_enabled(true);
        l2.set_control(0x00);
        pal.reset();
        pal.set_global_transparency(0xFE);
        // Bank 0x08 -> index = x; bank 0x10 -> index = x + 0x80.
        fill_256x192(ram, 0x08,
                     [](int x, int){ return static_cast<uint8_t>(x); });
        fill_256x192(ram, 0x10,
                     [](int x, int){ return static_cast<uint8_t>(x + 0x80); });
        for (int i = 0; i < 256; ++i)
            set_l2_palette_8bit(pal, static_cast<uint8_t>(i),
                                static_cast<uint8_t>((i * 7) | 1));

        l2.start_frame();
        l2.set_current_line(132);   // fb row 132 = display line 100
        l2.set_current_hpos(148);        // scroll from column 150
        l2.set_scroll_x_lsb(4);
        l2.set_current_hpos(48);         // bank from column 50 - logged later
        l2.set_active_bank(0x10);
        l2.rewind_to_baseline();

        uint32_t buf[BUF_WIDTH];
        for (int row = 0; row <= 132; ++row) l2.apply_changes_for_line(row);
        render_row(l2, ram, pal, buf, 132);
        // col 40: old bank, no scroll.  col 100: new bank, no scroll.
        // col 200: new bank, scrolled by 4.
        const bool c40  = buf[DISP_X_NARROW + 2 *  40] == pal.layer2_colour(40);
        const bool c100 = buf[DISP_X_NARROW + 2 * 100] == pal.layer2_colour(100 + 0x80);
        // The bank was filled with uint8_t(x + 0x80), so pixel 204 holds index 76:
        // spell the 8-bit wrap instead of narrowing 332 implicitly.
        const bool c200 = buf[DISP_X_NARROW + 2 * 200]
                          == pal.layer2_colour(static_cast<uint8_t>(204 + 0x80));
        check("L2-GH270-11",
              "bank and scroll segments interleave by column even when the "
              "logs disagree with that order",
              c40 && c100 && c200,
              DETAIL("c40=%d c100=%d c200=%d", c40, c100, c200));
    }

    // ---------- GH270-12: no replay at all -> live registers ----------
    // Every direct render_scanline caller (unit tests, the debugger's
    // Layer 2 views) renders without a segment list; that path must keep
    // reading the live registers.
    {
        Ram ram; PaletteManager pal;
        Layer2 l2; l2.reset();
        l2.set_enabled(true);
        l2.set_control(0x00);
        pal.reset();
        pal.set_global_transparency(0xFE);
        fill_256x192(ram, 0x10, [](int, int){ return uint8_t{0x6B}; });
        set_l2_palette_8bit(pal, 0x6B, 0x38);
        l2.set_active_bank(0x10);

        uint32_t buf[BUF_WIDTH];
        render_row(l2, ram, pal, buf, 132);
        check("L2-GH270-12",
              "render_scanline with no segment list uses the live registers",
              l2.line_segment_count() == 0
                && buf[DISP_X_NARROW + 0] == pal.layer2_colour(0x6B)
                && buf[DISP_X_NARROW + 2 * 255] == pal.layer2_colour(0x6B),
              DETAIL("segments=%zu head=0x%08X tail=0x%08X",
                     l2.line_segment_count(), buf[DISP_X_NARROW],
                     buf[DISP_X_NARROW + 2 * 255]));
    }

    // ---------- GH270-13: the debug view ignores the segments ----------
    // render_scanline_debug FORCES one bank for the whole row (that is what
    // the debugger's "Layer2 active / shadow" panes show), so a segment
    // list carrying per-segment banks must not contradict it.
    {
        Ram ram; PaletteManager pal;
        Layer2 l2; l2.reset();
        l2.set_enabled(true);
        l2.set_control(0x00);
        pal.reset();
        pal.set_global_transparency(0xFE);
        fill_256x192(ram, 0x08, [](int, int){ return uint8_t{0x5A}; });
        fill_256x192(ram, 0x10, [](int, int){ return uint8_t{0x6B}; });
        set_l2_palette_8bit(pal, 0x5A, 0x1C);
        set_l2_palette_8bit(pal, 0x6B, 0x38);

        l2.start_frame();
        l2.set_current_line(132);   // fb row 132 = display line 100
        l2.set_current_hpos(kHposCol67Narrow);
        l2.set_active_bank(0x10);
        l2.rewind_to_baseline();
        for (int row = 0; row <= 132; ++row) l2.apply_changes_for_line(row);

        uint32_t buf[BUF_WIDTH];
        memset(buf, 0, sizeof(buf));
        l2.render_scanline_debug(buf, 132, ram, pal, /*bank=*/0x08,
                                 pal.global_transparency(),
                                 /*rom_in_sram=*/false,
                                 pal.active_layer2_palette());
        const bool uniform = buf[DISP_X_NARROW + 0] == pal.layer2_colour(0x5A)
                          && buf[DISP_X_NARROW + 2 * 255] == pal.layer2_colour(0x5A);
        // and the list survives the call for the renderer that owns it
        const bool restored = (l2.line_segment_count() == 2);
        check("L2-GH270-13",
              "render_scanline_debug draws its forced bank across the whole "
              "row and leaves the segment list intact",
              uniform && restored,
              DETAIL("uniform=%d restored=%d (segments=%zu)",
                     uniform, restored, l2.line_segment_count()));
    }

    // ---------- GH270-14: rewind_to_baseline drops the list ----------
    // rewind_to_baseline() puts the live registers back to the frame
    // baseline. A segment list built from a LATER row would then contradict
    // them, so it goes with them — otherwise a render between the rewind and
    // the next apply_changes_for_line() draws the baseline row from the
    // wrong frame position.
    {
        Ram ram; PaletteManager pal;
        Layer2 l2; l2.reset();
        l2.set_enabled(true);
        l2.set_control(0x00);
        pal.reset();
        pal.set_global_transparency(0xFE);
        fill_256x192(ram, 0x08, [](int, int){ return uint8_t{0x5A}; });
        fill_256x192(ram, 0x10, [](int, int){ return uint8_t{0x6B}; });
        set_l2_palette_8bit(pal, 0x5A, 0x1C);
        set_l2_palette_8bit(pal, 0x6B, 0x38);

        l2.start_frame();
        l2.set_current_line(132);
        l2.set_current_hpos(kHposCol67Narrow);
        l2.set_active_bank(0x10);
        l2.rewind_to_baseline();
        for (int row = 0; row <= 132; ++row) l2.apply_changes_for_line(row);
        const bool built = (l2.line_segment_count() == 2);

        l2.rewind_to_baseline();          // start of the next frame's render
        uint32_t buf[BUF_WIDTH];
        render_row(l2, ram, pal, buf, 132);
        const bool dropped = (l2.line_segment_count() == 0);
        const bool baseline_everywhere =
            buf[DISP_X_NARROW + 0]       == pal.layer2_colour(0x5A)
         && buf[DISP_X_NARROW + 2 * 255] == pal.layer2_colour(0x5A);
        check("L2-GH270-14",
              "rewind_to_baseline drops the segment list, so a render before "
              "the next replay uses the rewound live registers",
              built && dropped && baseline_everywhere,
              DETAIL("built=%d dropped=%d baseline=%d (segments=%zu)",
                     built, dropped, baseline_everywhere,
                     l2.line_segment_count()));
    }

    // ---------- GH270-15: a hard reset drops the list ----------
    // Same contract at the other lifecycle boundary: reset(hard) wipes the
    // change logs, and the segment list is derived from them.
    {
        Layer2 l2; l2.reset();
        l2.start_frame();
        l2.set_current_line(132);
        l2.set_current_hpos(kHposCol67Narrow);
        l2.set_active_bank(0x10);
        l2.rewind_to_baseline();
        for (int row = 0; row <= 132; ++row) l2.apply_changes_for_line(row);
        const bool built = (l2.line_segment_count() == 2);
        l2.reset(/*hard=*/true);
        check("L2-GH270-15",
              "a hard reset drops the segment list with the change logs it "
              "is derived from",
              built && l2.line_segment_count() == 0,
              DETAIL("built=%d segments_after_reset=%zu",
                     built, l2.line_segment_count()));
    }

    // ---------- GH270-16: start_frame clears the before-display flag ----------
    // set_current_line(line, before_display=true) makes set_current_hpos()
    // a no-op for the vblank lines Emulator::on_scanline folds onto row 0.
    // start_frame() resets the other recording coordinates (line, hpos), so
    // it resets that flag too: a frame, or a load_state (which goes through
    // start_frame), does not inherit "before display" from the previous
    // frame's last on_scanline call.
    {
        Layer2 l2; l2.reset();
        l2.set_current_line(0, /*before_display=*/true);
        l2.start_frame();
        l2.set_current_hpos(kHposCol67Narrow);
        l2.set_active_bank(0x10);
        l2.rewind_to_baseline();
        l2.apply_changes_for_line(0);
        const size_t segs = l2.line_segment_count();
        const int col = segs > 1 ? l2.segment_first_column(1, /*wide=*/false) : -1;
        check("L2-GH270-16",
              "start_frame clears the before-display flag: a positioned "
              "write after it still splits its line",
              segs == 2 && col == 67,
              DETAIL("segments=%zu col=%d", segs, col));
    }

    // ---------- GH270-17/18: vblank writes own row 0, wide modes ----------
    // The pixel side of GH270-HPOS-04/05 (copper_integration_test). Bank and
    // X scroll writes made on raw lines above row 0 (on_scanline passes
    // before_display=true and tag 0) precede row 0's first fetch, so all of
    // row 0 uses them, whatever column they were made at in their own line
    // and in whatever column order. A write on row 0 itself
    // (before_display=false) still splits row 0 at its own column. Checked
    // pixel for pixel against single-segment renders of each part.
    //
    // hpos 305 is raw hc 441 on the last vblank line (wide column 339, past
    // the right edge: without the flag the whole of row 0 kept the old bank
    // and scroll); 250 and 200 are earlier on that line, so the writes go
    // backwards in column. hpos 65 is wide column 99.
    for (int mode = 0; mode < 2; ++mode) {
        const uint8_t control = mode == 0 ? 0x10 : 0x20;   // 320x256 / 640x256
        Ram ram; PaletteManager pal;
        pal.reset();
        pal.set_global_transparency(0xFE);
        auto pat_old = [](int x, int y){ return uint8_t(0x80 + (x + y) % 90); };
        auto pat_new = [](int x, int y){ return uint8_t(0x01 + (x * 3 + y) % 200); };
        if (mode == 0) {
            fill_320x256(ram, 0x08, pat_old);
            fill_320x256(ram, 0x10, pat_new);
        } else {
            fill_640x256(ram, 0x08, pat_old);
            fill_640x256(ram, 0x10, pat_new);
        }

        // One segment with the given bank and scroll: what each part of
        // row 0 must look like.
        auto reference = [&](uint8_t bank, uint16_t scroll, uint32_t* buf) {
            Layer2 r; r.reset();
            r.set_enabled(true);
            r.set_control(control);
            r.set_active_bank(bank);
            r.set_scroll_x_lsb(scroll & 0xFF);
            r.set_scroll_x_msb(scroll >> 8);
            r.start_frame();
            r.rewind_to_baseline();
            r.apply_changes_for_line(0);
            render_row(r, ram, pal, buf, 0);
        };

        Layer2 l2; l2.reset();
        l2.set_enabled(true);
        l2.set_control(control);
        l2.start_frame();
        l2.set_current_line(0, /*before_display=*/true);   // raw line 31
        l2.set_current_hpos(305);
        l2.set_active_bank(0x10);
        l2.set_current_hpos(250);
        l2.set_scroll_x_lsb(0x23);
        l2.set_current_hpos(200);
        l2.set_scroll_x_msb(0x01);       // scroll 0x123 = 291
        l2.set_current_line(0);          // raw line 32 = fb row 0
        l2.set_current_hpos(kHposCol99Wide);
        l2.set_active_bank(0x08);
        l2.rewind_to_baseline();
        l2.apply_changes_for_line(0);
        const size_t segs = l2.line_segment_count();
        const int col = segs > 1 ? l2.segment_first_column(1, /*wide=*/true) : -1;

        uint32_t buf[BUF_WIDTH], left[BUF_WIDTH], right[BUF_WIDTH];
        render_row(l2, ram, pal, buf, 0);
        reference(0x10, 0x123, left);
        reference(0x08, 0x123, right);
        int bad = -1;
        for (int i = 0; i < BUF_WIDTH && bad < 0; ++i)
            if (buf[i] != (i < 2 * 99 ? left[i] : right[i])) bad = i;
        const bool ok = segs == 2 && col == 99 && bad < 0;
        if (mode == 0)
            check("L2-GH270-17",
                  "320x256: vblank bank + X scroll writes (columns 339, 284, "
                  "234 of their line) own row 0 from column 0; a row-0 write "
                  "still splits it at column 99",
                  ok, DETAIL("segments=%zu col=%d first_bad_pixel=%d",
                             segs, col, bad));
        else
            check("L2-GH270-18",
                  "640x256: vblank bank + X scroll writes own row 0 from "
                  "column 0; a row-0 write still splits it at column 99",
                  ok, DETAIL("segments=%zu col=%d first_bad_pixel=%d",
                             segs, col, bad));
    }
}

// =========================================================================
// Group G10e: per-scanline L2 enable replay (G14)
// =========================================================================
//
// Layer2::set_enabled (layer2.h:82) now logs to enable_change_log_.
// apply_changes_for_line replays the snapshot at the matching line tag.
static void test_group10e_per_scanline_enable() {
    set_group("G10e per-scanline L2 enable");

    // ---------- G10-G14-01: enable write logged with line tag ----------
    // VHDL zxnext.vhd:3916, 3924-3925 — port 0x123B b1 / NR 0x69 b7
    // both feed the same enable flop.  Layer2::set_enabled logs a
    // (line, enabled) snapshot.
    {
        Layer2 l2; l2.reset();    // baseline enabled_=false
        l2.start_frame();
        l2.set_current_line(50);
        l2.set_enabled(true);
        l2.set_current_line(150);
        l2.set_enabled(false);
        check("G10-G14-01a", "two enable writes appended to log",
              l2.enable_change_log_size() == 2,
              DETAIL("enable_change_log_size=%zu, expected 2",
                     l2.enable_change_log_size()));

        // Replay-side: walk the cursor by line.
        l2.rewind_to_baseline();
        l2.apply_changes_for_line(0);
        bool r0   = (l2.enabled() == false);
        l2.apply_changes_for_line(49);
        bool r49  = (l2.enabled() == false);
        l2.apply_changes_for_line(50);
        bool r50  = (l2.enabled() == true);
        l2.apply_changes_for_line(149);
        bool r149 = (l2.enabled() == true);
        l2.apply_changes_for_line(150);
        bool r150 = (l2.enabled() == false);
        check("G10-G14-01b",
              "rewind+replay matches per-line enable transitions",
              r0 && r49 && r50 && r149 && r150,
              DETAIL("r0=%d r49=%d r50=%d r149=%d r150=%d",
                     r0, r49, r50, r149, r150));
    }

    // ---------- G10-G14-02: renderer applies enable per scanline ----------
    // VHDL layer2.vhd:175, 197-198 (layer2_en_qq pipeline).  rows
    // 0..49 hidden (enable=false at baseline), rows 50..149 visible
    // (enable flips true at line 50), rows 150..200 hidden again.
    // The Layer2::render_scanline() short-circuits on `if (!enabled_)`
    // at the very top, so per-line replay of the enable flag is
    // sufficient to gate the output.
    {
        Ram ram; PaletteManager pal;
        Layer2 l2; l2.reset();
        // Note: do NOT pre-call set_enabled(true) here -- we want the
        // baseline to be `false` to match the test's "rows above 50
        // hidden" expectation.
        l2.set_control(0x00);
        pal.reset();
        pal.set_global_transparency(0xFE);
        fill_256x192(ram, 8, [](int x, int y){ (void)x; (void)y; return uint8_t{0x5A}; });
        set_l2_palette_8bit(pal, 0x5A, 0x1C);

        l2.start_frame();
        l2.set_current_line(50);
        l2.set_enabled(true);
        l2.set_current_line(150);
        l2.set_enabled(false);
        l2.rewind_to_baseline();

        uint32_t buf[BUF_WIDTH];
        // Test points: row 40 (hidden), row 100 (visible), row 200
        // (hidden again).  Display-Y window is fb 32..223; row 40 is
        // display row 8, row 100 is display row 68, row 200 is display
        // row 168 — all inside the 192-line display.
        bool r40_hidden  = false;
        bool r100_visible = false;
        bool r200_hidden = false;
        for (int row = 0; row < 220; ++row) {
            l2.apply_changes_for_line(row);
            if (row == 40 || row == 100 || row == 200) {
                render_row(l2, ram, pal, buf, row);
                bool any = false;
                for (int i = 0; i < BUF_WIDTH; ++i)
                    if (buf[i] != 0) { any = true; break; }
                if (row == 40)  r40_hidden  = !any;
                if (row == 100) r100_visible = any;
                if (row == 200) r200_hidden = !any;
            }
        }
        check("G10-G14-02",
              "rows<50 hidden; 50<=row<150 visible; row>=150 hidden",
              r40_hidden && r100_visible && r200_hidden,
              DETAIL("r40_hid=%d r100_vis=%d r200_hid=%d",
                     r40_hidden, r100_visible, r200_hidden));
    }
}

// =========================================================================
// Group 11 — Per-pixel layer2_priority_dst propagation (g179, Issue #3)
// =========================================================================
//
// VHDL reference: zxnext.vhd:7050
//   `layer2_priority_2 <= nr_palette_priority(1) when …`
// i.e. the L2 palette priority bit 1 (latched from NR 0x44 b7 — see VHDL
// zxnext.vhd:4920) is fanned out per-pixel to the compositor, where it
// drives the L2-over-sprites promotion at zxnext.vhd:7220.
//
// Until g179, Renderer::layer2_priority_[] was zero-filled at frame start
// and never updated — Layer2::render_scanline emitted only `dst[]`. The
// compositor read the (always-false) array, so promotion silently never
// fired regardless of palette content. This group asserts the fix:
//
//   - Opaque emitted L2 pixels write the palette's priority-high bit
//     (`PaletteManager::layer2_priority_high(idx)`) into `priority_dst[x]`.
//   - Transparent pixels (skipped via `continue`) leave `priority_dst[x]`
//     untouched — keeping the renderer's pre-fill `false` intact.
//   - Coverage spans all three resolution modes (256x192, 320x256,
//     640x256), since each has its own emit loop.
//   - Priority is propagated to BOTH framebuffer cells per source pixel
//     in res-2/3 (640px native: col*2 and col*2+1) and would for res-0/1
//     after the renderer's 320->640 doubling pass (which copies
//     layer2_priority_[x] alongside layer2_line_[x]).
//
// Helper: program a Layer2 palette entry with both colour and priority
// bit. Mirrors VHDL zxnext.vhd:4920: priority is captured ONLY on NR 0x44
// (9-bit) writes — bit 7 of the second NR 0x44 byte drives priority(1),
// which is the bit `layer2_priority_high` returns. `set_priority` here
// writes 0x80 (priority=11, bit 1 set) for true, 0x00 for false.
static void set_l2_palette_with_priority(PaletteManager& pal, uint8_t idx,
                                          uint8_t rgb8, bool priority) {
    pal.write_control(0x10);      // target = LAYER2_FIRST, active_l2_second=0
    pal.set_index(idx);
    pal.write_9bit(rgb8);         // first NR 0x44 byte: RRRGGGBB
    // Second NR 0x44 byte: bit 0 = blue LSB (we use 0), bit 7 = priority(1).
    pal.write_9bit(priority ? 0x80 : 0x00);
}

static void test_group11_priority_propagation() {
    set_group("G11 priority propagation");

    // ---------- G11-01: narrow 256x192 propagates priority bit ----------
    // VHDL zxnext.vhd:7050 — every opaque emitted L2 pixel must drive
    // its palette-priority bit into the per-pixel buffer the compositor
    // reads (renderer.cpp layer2_priority_[]).
    {
        Ram ram; PaletteManager pal;
        Layer2 l2; l2.reset(); l2.set_enabled(true);
        // Make NR 0x14 unreachable so our index 0 / 1 / 2 are all opaque.
        pal.set_global_transparency(0xFF);  // VHDL zxnext.vhd:5226
        // Plant 3 palette entries:
        //   K   = 0x40 with priority bit set (true)
        //   K+1 = 0x41 without priority (false)
        //   K+2 = 0x42 with priority bit set (true) -- adjacency check
        constexpr uint8_t K = 0x40;
        set_l2_palette_with_priority(pal, K + 0, OPAQUE_RGB,    /*prio*/ true);
        set_l2_palette_with_priority(pal, K + 1, OPAQUE_RGB+1,  /*prio*/ false);
        set_l2_palette_with_priority(pal, K + 2, OPAQUE_RGB+2,  /*prio*/ true);

        // Sanity: palette captured the priority bit correctly. This
        // is what G6-10 already asserts for one entry; we re-check our
        // helper here so a mis-encoding of the second byte fails fast.
        check("G11-00a", "palette layer2_priority_high(K) == true",
              pal.layer2_priority_high(K + 0) == true);
        check("G11-00b", "palette layer2_priority_high(K+1) == false",
              pal.layer2_priority_high(K + 1) == false);
        check("G11-00c", "palette layer2_priority_high(K+2) == true",
              pal.layer2_priority_high(K + 2) == true);

        // Plant pixel (0,0)=K, (1,0)=K+1, (2,0)=K+2 in narrow VRAM.
        // Other pixels stay 0; palette[0] default = transparent (and
        // even if not, we only inspect the 3 columns we wrote).
        fill_256x192(ram, 8, [](int, int){ return uint8_t(0); });
        write_both(ram, 8, /*l2_addr*/ 0u * 256u + 0u, K + 0);
        write_both(ram, 8, /*l2_addr*/ 0u * 256u + 1u, K + 1);
        write_both(ram, 8, /*l2_addr*/ 0u * 256u + 2u, K + 2);

        uint32_t buf[BUF_WIDTH];
        bool prio[BUF_WIDTH];
        // Pre-fill priority buffer with TRUE so we can detect both
        // "should be true and got true" and "should be false and got
        // overwritten to false" — i.e. the renderer pre-fills with
        // false at frame start (renderer.cpp:143), then any opaque
        // emitted pixel must overwrite. Pre-fill TRUE here makes
        // "false-after-emit" assertions meaningful.
        memset(buf, 0, sizeof(buf));
        std::fill_n(prio, BUF_WIDTH, true);

        l2.render_scanline(buf, DISP_Y_NARROW + 0, ram, pal,
                           pal.global_transparency(),
                           /*rom_in_sram*/ false,
                           /*priority_dst*/ prio);

        // G104 Phase 3: each 256-mode source pixel writes 2 framebuffer cells
        // (pixel-doubled). Source pixel x lives at DISP_X_NARROW + 2*x AND
        // DISP_X_NARROW + 2*x + 1 — both should reflect the same priority.
        check("G11-01a",
              "narrow: priority bit on (idx K) propagates to priority_dst (doubled)",
              prio[DISP_X_NARROW + 0] == true && prio[DISP_X_NARROW + 1] == true,
              DETAIL("prio[%d]=%d prio[%d]=%d", DISP_X_NARROW + 0,
                     int(prio[DISP_X_NARROW + 0]), DISP_X_NARROW + 1,
                     int(prio[DISP_X_NARROW + 1])));
        check("G11-01b",
              "narrow: priority bit off (idx K+1) overwrites priority_dst false (doubled)",
              prio[DISP_X_NARROW + 2] == false && prio[DISP_X_NARROW + 3] == false,
              DETAIL("prio[%d]=%d prio[%d]=%d", DISP_X_NARROW + 2,
                     int(prio[DISP_X_NARROW + 2]), DISP_X_NARROW + 3,
                     int(prio[DISP_X_NARROW + 3])));
        check("G11-01c",
              "narrow: priority bit on (idx K+2) propagates to priority_dst (doubled)",
              prio[DISP_X_NARROW + 4] == true && prio[DISP_X_NARROW + 5] == true,
              DETAIL("prio[%d]=%d prio[%d]=%d", DISP_X_NARROW + 4,
                     int(prio[DISP_X_NARROW + 4]), DISP_X_NARROW + 5,
                     int(prio[DISP_X_NARROW + 5])));
    }

    // ---------- G11-02: narrow transparent pixels leave priority untouched ----------
    // VHDL zxnext.vhd:7121 — a transparency match (palette RRRGGGBB ==
    // NR 0x14) suppresses L2 pixel emission. Our impl `continue`s, so
    // priority_dst[x] must keep whatever value the caller pre-filled. The
    // renderer relies on this to keep transparent positions at the frame-
    // start zero-fill (false).
    {
        Ram ram; PaletteManager pal;
        Layer2 l2; l2.reset(); l2.set_enabled(true);
        pal.set_global_transparency(0xE3);  // VHDL default
        // Plant entry K with priority TRUE but its palette colour matches
        // NR 0x14 → transparent. The pixel must NOT update priority_dst.
        constexpr uint8_t K = 0x70;
        set_l2_palette_with_priority(pal, K, /*RGB=transp*/ 0xE3, /*prio*/ true);
        // Sanity: the palette's RGB8 lookup must equal NR 0x14 so the
        // L2 transparency check fires.
        check("G11-02a-PRECOND",
              "palette layer2_rgb8(K) == NR 0x14 (= 0xE3)",
              pal.layer2_rgb8(K) == 0xE3,
              DETAIL("rgb8(K)=0x%02X", unsigned(pal.layer2_rgb8(K))));

        fill_256x192(ram, 8, [](int, int){ return uint8_t(0); });
        write_both(ram, 8, /*l2_addr*/ 0u * 256u + 0u, K);

        uint32_t buf[BUF_WIDTH];
        bool prio[BUF_WIDTH];
        memset(buf, 0, sizeof(buf));
        // Sentinel: pre-fill priority TRUE everywhere. After render, the
        // pixel position should still be TRUE (untouched) since the L2
        // pixel was suppressed by transparency. If the impl wrote the
        // priority bit anyway, this assertion catches it.
        std::fill_n(prio, BUF_WIDTH, true);

        l2.render_scanline(buf, DISP_Y_NARROW + 0, ram, pal,
                           pal.global_transparency(), false, prio);

        check("G11-02b",
              "narrow: transparent L2 pixel leaves priority_dst untouched",
              prio[DISP_X_NARROW + 0] == true,
              DETAIL("prio[%d]=%d", DISP_X_NARROW + 0,
                     int(prio[DISP_X_NARROW + 0])));
    }

    // ---------- G11-03: 320x256 wide-mode propagation ----------
    // VHDL: layer2.vhd:160 — wide column-major emit. Same priority
    // semantic as narrow.
    {
        Ram ram; PaletteManager pal;
        Layer2 l2; l2.reset(); l2.set_enabled(true);
        pal.set_global_transparency(0xFF);
        l2.set_control(0x10);     // resolution = 01 (320x256)
        l2.set_clip_y2(0xFF);     // disable y-clip for full coverage
        constexpr uint8_t K = 0x50;
        set_l2_palette_with_priority(pal, K + 0, OPAQUE_RGB,    /*prio*/ true);
        set_l2_palette_with_priority(pal, K + 1, OPAQUE_RGB+1,  /*prio*/ false);

        // Plant pixel at (col=0, y=0)=K and (col=1, y=0)=K+1 (column-major).
        fill_320x256(ram, 8, [](int, int){ return uint8_t(0); });
        write_both(ram, 8, /*l2_addr*/ 0u * 256u + 0u, K + 0);  // col=0, y=0
        write_both(ram, 8, /*l2_addr*/ 1u * 256u + 0u, K + 1);  // col=1, y=0

        uint32_t buf[BUF_WIDTH];
        bool prio[BUF_WIDTH];
        memset(buf, 0, sizeof(buf));
        std::fill_n(prio, BUF_WIDTH, true);

        l2.render_scanline(buf, /*row*/ 0, ram, pal,
                           pal.global_transparency(), false, prio);

        // G104 Phase 3: 320-mode pixel-doubles → source pixel x at cells [2x, 2x+1].
        check("G11-03a",
              "wide: priority bit on (idx K) propagates at cols 0..1 (doubled)",
              prio[0] == true && prio[1] == true,
              DETAIL("prio[0]=%d prio[1]=%d", int(prio[0]), int(prio[1])));
        check("G11-03b",
              "wide: priority bit off (idx K+1) overwrites false at cols 2..3 (doubled)",
              prio[2] == false && prio[3] == false,
              DETAIL("prio[2]=%d prio[3]=%d", int(prio[2]), int(prio[3])));
    }

    // ---------- G11-04: 640x256 native (res-2) propagates to BOTH cells ----------
    // VHDL: layer2.vhd:160 — 640x256 packs 2 pixels per byte (high nibble
    // = left, low nibble = right). When render_width=640, BOTH framebuffer
    // cells must receive the priority bit. (Tested both nibbles of the
    // same source byte to verify the code paths are independent.)
    {
        Ram ram; PaletteManager pal;
        Layer2 l2; l2.reset(); l2.set_enabled(true);
        pal.set_global_transparency(0xFF);
        l2.set_control(0x20);     // resolution = 10 (640x256, 4bpp)
        l2.set_clip_y2(0xFF);
        // 4bpp uses palette_offset (NR 0x70 b3:0) << 4 | nibble for the
        // index. NR 0x70 = 0x20 sets palette_offset = 0, so nibble N
        // selects palette index 0x0N. Plant entries 0x01 and 0x02:
        set_l2_palette_with_priority(pal, 0x01, OPAQUE_RGB,    /*prio*/ true);
        set_l2_palette_with_priority(pal, 0x02, OPAQUE_RGB+1,  /*prio*/ false);

        // Plant byte 0x12 at (col=0, y=0): high nibble = 1 (priority TRUE),
        // low nibble = 2 (priority FALSE). With render_width=640 these
        // emit at framebuffer cells col*2=0 and col*2+1=1.
        fill_640x256(ram, 8, [](int, int){ return uint8_t(0); });
        write_both(ram, 8, /*l2_addr*/ 0u * 256u + 0u, 0x12);

        uint32_t buf[BUF_WIDTH];
        bool prio[BUF_WIDTH];
        memset(buf, 0, sizeof(buf));
        std::fill_n(prio, BUF_WIDTH, true);

        l2.render_scanline(buf, /*row*/ 0, ram, pal,
                           pal.global_transparency(), false, prio);

        check("G11-04a",
              "640px: left nibble (idx 0x01) writes priority TRUE at col*2",
              prio[0] == true,
              DETAIL("prio[0]=%d", int(prio[0])));
        check("G11-04b",
              "640px: right nibble (idx 0x02) writes priority FALSE at col*2+1",
              prio[1] == false,
              DETAIL("prio[1]=%d", int(prio[1])));
    }

    // ---------- G11-05: 640x256 in 320 fallback emits left nibble only ----------
    // When render_width=320 in res-2/3, only the left pixel of each
    // source byte is emitted (at column `col`, not `col*2`). Priority
    // propagation must follow the same path.
    {
        Ram ram; PaletteManager pal;
        Layer2 l2; l2.reset(); l2.set_enabled(true);
        pal.set_global_transparency(0xFF);
        l2.set_control(0x20);     // resolution = 10
        l2.set_clip_y2(0xFF);
        set_l2_palette_with_priority(pal, 0x01, OPAQUE_RGB,    /*prio*/ true);
        set_l2_palette_with_priority(pal, 0x02, OPAQUE_RGB+1,  /*prio*/ false);

        fill_640x256(ram, 8, [](int, int){ return uint8_t(0); });
        // col=0 byte = 0x12, col=1 byte = 0x21
        //   col=0 left nibble = 1 (prio TRUE)
        //   col=1 left nibble = 2 (prio FALSE)
        write_both(ram, 8, /*l2_addr*/ 0u * 256u + 0u, 0x12);
        write_both(ram, 8, /*l2_addr*/ 1u * 256u + 0u, 0x21);

        uint32_t buf[BUF_WIDTH];
        bool prio[BUF_WIDTH];
        memset(buf, 0, sizeof(buf));
        std::fill_n(prio, BUF_WIDTH, true);

        l2.render_scanline(buf, /*row*/ 0, ram, pal,
                           pal.global_transparency(), false, prio);

        check("G11-05a",
              "640@320: col=0 left nibble (idx 0x01) writes prio TRUE at col 0",
              prio[0] == true,
              DETAIL("prio[0]=%d", int(prio[0])));
        check("G11-05b",
              "640@320: col=1 left nibble (idx 0x02) writes prio FALSE at col 1",
              prio[1] == false,
              DETAIL("prio[1]=%d", int(prio[1])));
    }

    // ---------- G11-06: nullptr priority_dst is honoured (no crash) ----------
    // The debugger video panel calls render_scanline_debug, which forwards
    // nullptr. This must not crash and must not write anywhere.
    {
        Ram ram; PaletteManager pal;
        Layer2 l2; l2.reset(); l2.set_enabled(true);
        pal.set_global_transparency(0xFF);
        constexpr uint8_t K = 0x40;
        set_l2_palette_with_priority(pal, K, OPAQUE_RGB, true);
        fill_256x192(ram, 8, [](int, int){ return uint8_t(0); });
        write_both(ram, 8, /*l2_addr*/ 0u * 256u + 0u, K);

        uint32_t buf[BUF_WIDTH];
        memset(buf, 0, sizeof(buf));
        // Pass nullptr explicitly. The fact this returns is the assertion;
        // the colour buffer is also checked to confirm rendering still
        // worked.
        l2.render_scanline(buf, DISP_Y_NARROW + 0, ram, pal,
                           pal.global_transparency(), false,
                           /*priority_dst*/ nullptr);
        check("G11-06",
              "nullptr priority_dst: render still emits colour, no crash",
              buf[DISP_X_NARROW + 0] == pal.layer2_colour(K),
              DETAIL("buf[%d]=0x%08X", DISP_X_NARROW + 0,
                     buf[DISP_X_NARROW + 0]));
    }
}

// ── main ─────────────────────────────────────────────────────────────────
int main() {
    printf("Layer 2 Compliance Tests (VHDL-derived rewrite)\n");
    printf("================================================\n\n");

    test_group1_reset_defaults();
    printf("  Group: G1 reset defaults — done\n");
    test_group2_resolution_modes();
    printf("  Group: G2 resolution/address — done\n");
    test_group3_scroll();
    printf("  Group: G3 scrolling — done\n");
    test_group4_clip();
    printf("  Group: G4 clip window — done\n");
    test_group5_palette();
    printf("  Group: G5 palette — done\n");
    test_group6_transparency();
    printf("  Group: G6 transparency — done\n");
    test_group7_bank_transform();
    test_group7_sram_limit();
    printf("  Group: G7 bank transform — done\n");
    test_group9_boundary();
    printf("  Group: G9 boundary — done\n");
    test_group10_per_scanline_scroll();
    printf("  Group: G10 per-scanline scroll — done\n");
    test_group10b_per_scanline_nr15();
    printf("  Group: G10b per-scanline NR 0x15 — done\n");
    test_group10c_per_scanline_clip();
    printf("  Group: G10c per-scanline clip — done\n");
    test_group10d_per_scanline_bank();
    printf("  Group: G10d per-scanline NR 0x12/0x13 — done\n");
    test_group10e_per_scanline_enable();
    printf("  Group: G10e per-scanline L2 enable — done\n");
    test_group10f_midline_segments();
    printf("  Group: G10f mid-line segments — done\n");
    test_group11_priority_propagation();
    printf("  Group: G11 priority propagation — done\n");
    test_group12_beam_fetch();
    printf("  Group: G12 beam-time fetch — done\n");
    log_deferred();

    printf("\n================================================\n");
    printf("Total: %4d  Passed: %4d  Failed: %4d  Skipped: %4zu\n",
           g_total + (int)g_skips.size(), g_pass, g_fail, g_skips.size());

    if (!g_skips.empty()) {
        printf("\nSkipped plan rows:\n");
        for (const auto& p : g_skips) {
            printf("  SKIP %-8s %s\n", p.first, p.second);
        }
    }

    printf("\nPer-group breakdown:\n");
    std::string last_group;
    int gp = 0, gf = 0;
    for (const auto& r : g_results) {
        if (r.group == "deferred (integration tier)") continue;
        if (r.group != last_group) {
            if (!last_group.empty())
                printf("  %-30s %d/%d\n", last_group.c_str(), gp, gp + gf);
            last_group = r.group;
            gp = gf = 0;
        }
        if (r.passed) gp++; else gf++;
    }
    if (!last_group.empty())
        printf("  %-30s %d/%d\n", last_group.c_str(), gp, gp + gf);

    // Count deferred separately.
    int deferred_count = 0;
    for (const auto& r : g_results)
        if (r.group == "deferred (integration tier)") ++deferred_count;
    printf("  %-30s %d deferred to integration tier\n",
           "(outside Layer2 unit scope)", deferred_count);

    return g_fail > 0 ? 1 : 0;
}
