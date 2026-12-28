// Compositor Subsystem Integration Test — full-Emulator fixture pinning the
// NR 0x68 bit-7 ULA-disable wiring at the render-pipeline output, both via
// a direct NR write (UDIS-01) and via a mid-frame Copper MOVE (UDIS-02).
//
// Re-homed 2026-04-24 from test/compositor/compositor_test.cpp §UDIS per
// doc/design/TASK-COMPOSITOR-NR68-BLEND-PLAN.md. The bare compositor tier
// (compositor_test.cpp) cannot construct the CPU + Copper + run_frame
// loop that these two rows require; UDIS-03 (blend-mode bits 6:5) stays
// a skip() in compositor_test.cpp pending its own plan doc.
//
// VHDL oracles:
//   * zxnext.vhd:7103 — ula_transparent <= '1' when … or (ula_en_2='0');
//   * zxnext.vhd:5445 — NR 0x68 bit 7 drives ula_en;
//   * zxnext.vhd:6809 — Copper MOVE scheduling writes nr_wr_dat at the
//     raster position specified by the preceding WAIT (copper.vhd:85-106).
//
// jnext wiring under test:
//   * src/core/emulator.cpp:816-825 — NR 0x68 handler forwards bit 7 to
//     Ula::set_ula_enabled (inverted).
//   * src/video/renderer.cpp composite_scanline_mode — when !ula_enabled,
//     the ULA is transparent to the compositor, causing composite output to
//     fall through to the NR 0x4A fallback colour (blend mode 00 excepted,
//     see the UBLD-INT group).
//   * src/core/emulator.cpp:2609-2616 — Copper::execute is driven per
//     raster position inside run_frame(), so a mid-frame MOVE takes
//     effect starting from the line where its WAIT condition is met.
//
// Run: ./build/test/compositor_integration_test

#include "core/emulator.h"
#include "core/emulator_config.h"
#include "core/saveable.h"
#include "cpu/z80_cpu.h"
#include "memory/mmu.h"
#include "memory/ram.h"
#include "port/nextreg.h"
#include "video/border_timing.h"
#include "video/palette.h"
#include "video/layer2.h"
#include "video/renderer.h"
#include "video/sprites.h"
#include "video/ula.h"

#include <array>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <initializer_list>
#include <string>
#include <vector>
#include "../row_id.h"

// ── Test infrastructure ───────────────────────────────────────────────

namespace {

int g_pass  = 0;
int g_fail  = 0;
int g_total = 0;

struct Result {
    std::string group;
    std::string id;
    std::string desc;
    bool        passed;
    std::string detail;
};

std::vector<Result> g_results;
std::string         g_group;

struct SkipNote {
    std::string id;
    std::string reason;
};
std::vector<SkipNote> g_skipped;  // always empty in this suite

void set_group(const char* name) { g_group = name; }

void check(const char* id, const char* desc, bool cond,
           const std::string& detail = {}) {
    report_row_id(id);
    ++g_total;
    Result r{g_group, id, desc, cond, detail};
    g_results.push_back(r);
    if (cond) {
        ++g_pass;
    } else {
        ++g_fail;
        std::printf("  FAIL %s: %s", id, desc);
        if (!detail.empty()) std::printf(" [%s]", detail.c_str());
        std::printf("\n");
    }
}

std::string fmt(const char* fmt_str, ...) {
    char buf[512];
    va_list ap;
    va_start(ap, fmt_str);
    std::vsnprintf(buf, sizeof(buf), fmt_str, ap);
    va_end(ap);
    return std::string(buf);
}

} // namespace

// ── Emulator construction helpers ─────────────────────────────────────

static bool build_next_emulator(Emulator& emu) {
    EmulatorConfig cfg;
    cfg.type = MachineType::ZXN_ISSUE2;
    cfg.rewind_buffer_frames = 0;
    return emu.init(cfg);
}

// Fresh-state idiom: re-init before each scenario so NR 0x68 state,
// Copper state, and the CPU registers don't leak between rows.
static void fresh(Emulator& emu) {
    build_next_emulator(emu);
}

// Park the Z80 on a HALT at 0x8000 so run_frame() does not let the boot
// ROM execute arbitrary NR writes while we observe the compositor output.
// After HALT the CPU just advances T-states without touching any port or
// NR register — this keeps the frame deterministic.
static void park_cpu_at_halt(Emulator& emu) {
    emu.mmu().write(0x8000, 0x76);  // HALT
    auto regs = emu.cpu().get_registers();
    regs.PC   = 0x8000;
    regs.SP   = 0xFFFD;
    regs.IFF1 = 0;
    regs.IFF2 = 0;
    emu.cpu().set_registers(regs);
}

// Write NR through the real port dispatch (OUT 0x243B,reg ; OUT 0x253B,val),
// mirroring the idiom used by nextreg_integration_test.cpp + ctc_int_test.
static void nr_write_port(Emulator& emu, uint8_t reg, uint8_t val) {
    emu.port().out(0x243B, reg);
    emu.port().out(0x253B, val);
}

// Poke a byte into bank 5 at the CPU-space 0x4000-relative offset —
// same as ula_integration_test's poke_bank5: the dedicated 16K VRAM
// the ULA reads (VHDL bank5_ram dpram2, zxnext.vhd:6558; Task 25
// replaced the old aliased physical-page-10 model).
static void poke_bank5(Emulator& emu, uint16_t cpu_addr_4000_based,
                       uint8_t val) {
    const uint32_t offset = cpu_addr_4000_based & 0x3FFFu;
    emu.mmu().bank5_vram()[offset] = val;
}

static void fill_pixels(Emulator& emu, uint8_t v) {
    for (uint16_t addr = 0x4000; addr < 0x5800; ++addr) {
        poke_bank5(emu, addr, v);
    }
}

static void fill_attrs(Emulator& emu, uint8_t v) {
    for (uint16_t addr = 0x5800; addr < 0x5B00; ++addr) {
        poke_bank5(emu, addr, v);
    }
}

// CPU-space offset into the primary screen for (screen_row, col) per
// zxula.vhd:218-263 (same helper as ula_integration_test).
static uint16_t emu_pixel_addr_offset(int screen_row, int col) {
    return static_cast<uint16_t>(
          ((screen_row & 0xC0) << 5)
        | ((screen_row & 0x07) << 8)
        | ((screen_row & 0x38) << 2)
        | col);
}

// Pixel access into the last-rendered framebuffer. Framebuffer pitch is
// the value returned by Emulator::get_framebuffer_width(); for the
// scenarios in this suite no hi-res layer is enabled, so it stays 320.
static uint32_t fb_pixel(Emulator& emu, int fb_row, int fb_col) {
    const int pitch = emu.get_framebuffer_width();
    return emu.get_framebuffer()[fb_row * pitch + fb_col];
}

// VHDL zxula.vhd:543-553 — std-ULA encoder produces an 8-bit ula_pixel
// that indexes the single 256-entry × 2-bank ULA palette
// (zxnext.vhd:6981).  Query the live Emulator palette so assertions
// stay in lock-step with whatever the renderer's std-ULA path emits.
static inline uint32_t emu_ink_argb(Emulator& emu, uint8_t colour) {
    const bool bank = emu.palette().read_control() & 0x02;  // NR 0x43 b1
    return emu.palette().ula_colour(bank, static_cast<uint8_t>(colour & 0x0F));
}
static inline uint32_t emu_paper_argb(Emulator& emu, uint8_t colour) {
    const bool bank = emu.palette().read_control() & 0x02;
    return emu.palette().ula_colour(bank, static_cast<uint8_t>(0x10 | (colour & 0x0F)));
}

// ══════════════════════════════════════════════════════════════════════
// Group UDIS-INT — NR 0x68 bit 7 ULA-disable end-to-end (full-frame)
// VHDL: zxnext.vhd:7103 (ula_transparent when ula_en=0), :5445 (NR decode)
// jnext: src/core/emulator.cpp:816-825, src/video/renderer.cpp composite_scanline_mode
// ══════════════════════════════════════════════════════════════════════

static void test_udis_integration(Emulator& emu) {
    set_group("UDIS-INT");

    const uint32_t WHITE = emu_ink_argb(emu, 7);
    const uint32_t BLACK = emu_paper_argb(emu, 0);

    // ── UDIS-01 — NR 0x68 bit 7 toggles whole-ULA transparency ─────────
    //
    // Plants a white marker at screen (row 0, col 0) with all-white ink
    // + black-paper attributes so that with ULA enabled the display-area
    // pixel at framebuffer (DISP_Y, DISP_X) is the boot-default ink-7
    // ARGB (WHITE) and an off-marker pixel is the boot-default paper-0
    // ARGB (BLACK).  Both values come live from the 256-entry × 2-bank
    // ULA palette (VHDL palette_utm at zxnext.vhd:6960).
    //
    // Path A — ULA enabled (NR 0x68 bit 7 = 0):
    //   Renderer::render_frame fills ula_line_ from Ula::render_scanline
    //   and composite_scanline selects u_px (ULA) since all other layers
    //   are transparent. Marker pixel = WHITE; off-marker pixel = BLACK.
    //
    // Path B — ULA disabled (NR 0x68 bit 7 = 1):
    //   VHDL zxnext.vhd:7103 forces ula_transparent regardless of
    //   display pixels; composite_scanline_mode applies the per-line
    //   enable and falls through to fallback_argb (NR 0x4A). Both marker and off-marker pixels equal the fallback.
    //   NR 0x4A is set to 0xE0 = RRR=111 GGG=000 BB=00 → pure bright red
    //   so it is distinct from both WHITE and BLACK.
    //
    // Two `fresh()` rebuilds make the two paths fully independent and
    // avoid any stale-framebuffer confusion between the two run_frame()
    // calls in a single scope.

    // Path A: ULA enabled end-to-end.
    uint32_t path_a_marker = 0;
    uint32_t path_a_offmk  = 0;
    bool     ula_en_a      = false;
    const uint8_t  kFallback = 0xE0;
    const uint32_t kRed      = Renderer::rrrgggbb_to_argb(kFallback);
    {
        fresh(emu);
        park_cpu_at_halt(emu);
        fill_pixels(emu, 0x00);
        fill_attrs(emu, 0x07);
        poke_bank5(emu, 0x4000 + emu_pixel_addr_offset(0, 0), 0xFF);
        nr_write_port(emu, 0x4A, kFallback);
        nr_write_port(emu, 0x68, 0x00);   // ULA enabled
        emu.run_frame();

        path_a_marker = fb_pixel(emu, Renderer::DISP_Y, Renderer::DISP_X);
        path_a_offmk  = fb_pixel(emu, Renderer::DISP_Y, Renderer::DISP_X + 100);
        ula_en_a      = emu.ula().ula_enabled();
    }

    // Path B: ULA disabled end-to-end (independent rebuild).
    uint32_t path_b_marker = 0;
    uint32_t path_b_offmk  = 0;
    bool     ula_en_b      = true;
    {
        fresh(emu);
        park_cpu_at_halt(emu);
        fill_pixels(emu, 0x00);
        fill_attrs(emu, 0x07);
        poke_bank5(emu, 0x4000 + emu_pixel_addr_offset(0, 0), 0xFF);
        nr_write_port(emu, 0x4A, kFallback);
        nr_write_port(emu, 0x68, 0x80);   // ULA disabled
        emu.run_frame();

        path_b_marker = fb_pixel(emu, Renderer::DISP_Y, Renderer::DISP_X);
        path_b_offmk  = fb_pixel(emu, Renderer::DISP_Y, Renderer::DISP_X + 100);
        ula_en_b      = emu.ula().ula_enabled();
    }

    {
        const bool ok_a = (path_a_marker == WHITE)
                       && (path_a_offmk  == BLACK)                  // paper-0
                       && (ula_en_a      == true);
        const bool ok_b = (path_b_marker == kRed)
                       && (path_b_offmk  == kRed)
                       && (ula_en_b      == false);

        check("UDIS-01",
              "NR 0x68 bit 7 toggles ULA transparency → display pixel "
              "switches between ULA ink and NR 0x4A fallback "
              "(zxnext.vhd:7103; emulator.cpp:816-825; renderer.cpp composite_scanline_mode)",
              ok_a && ok_b,
              fmt("A_marker=0x%08X exp WHITE 0x%08X A_offmk=0x%08X exp BLACK 0x%08X "
                  "B_marker=0x%08X B_offmk=0x%08X exp RED 0x%08X "
                  "ula_en_A=%d ula_en_B=%d",
                  path_a_marker, WHITE, path_a_offmk, BLACK,
                  path_b_marker, path_b_offmk, kRed,
                  ula_en_a, ula_en_b));
    }

    // ── UDIS-02 — Copper mid-frame MOVE flips NR 0x68 bit 7 ─────────────
    //
    // Builds a 2-instruction Copper program:
    //   [0] WAIT  vpos=100, hpos=0           → stall until cvc==100
    //   [1] MOVE  NR 0x68, 0x80               → disable ULA
    //   [2] HALT  (WAIT vpos=511)              → park the copper
    //
    // copper.vhd:20-43 / src/peripheral/copper.cpp:10-43 decode:
    //   WAIT instruction = 0x8000 | (hpos & 0x3F)<<9 | (vpos & 0x1FF)
    //   MOVE instruction = (reg & 0x7F)<<8 | (val & 0xFF)        (MSB bit clear)
    // VHDL scheduling at zxnext.vhd:6809 drives copper.vhd from cvc/hcount,
    // and Emulator::run_frame ticks Copper::execute at every raster edge
    // (src/core/emulator.cpp:2609-2616).
    //
    // Upload via the NR 0x60 (write_8 = 1) path: each successive byte
    // lands at auto-incrementing write_addr (src/peripheral/copper.cpp:180-201),
    // alternating MSB then LSB of each 16-bit word. We set write_addr to 0
    // via NR 0x61 / NR 0x62 (bits 2:0 of addr high), then push 6 bytes:
    //   MSB-of-word0, LSB-of-word0, MSB-of-word1, LSB-of-word1, MSB-of-word2, LSB-of-word2.
    //
    // Copper mode is set by NR 0x62 bits 7:6 (src/peripheral/copper.cpp:209-215):
    //   11 = reset PC each vsync + run continuously. We write NR 0x62 = 0xC0
    //   (mode=11, addr-high bits 2:0 = 0) AFTER the upload so the
    //   write_addr reset-to-0 happens before any bytes land.
    //
    // Assertion: framebuffer row DISP_Y + 99 (the line BEFORE the Copper
    // toggle fires) shows ULA content (WHITE at display col 0 from the
    // planted row-99 marker); framebuffer row DISP_Y + 101 (AFTER toggle)
    // shows the fallback colour (red) at the same x. The exact line where
    // the flip lands may be 100 or 101 depending on raster timing inside
    // the line — we sample one row before and two rows after to leave a
    // safe cushion, per the plan's "acceptable simplification".
    {
        fresh(emu);
        park_cpu_at_halt(emu);

        // Plant WHITE markers at screen rows 99 and 101 so we can
        // observe the ULA contribution separately in each raster region.
        fill_pixels(emu, 0x00);
        fill_attrs(emu, 0x07);
        for (int col = 0; col < 32; ++col) {
            poke_bank5(emu, 0x4000 + emu_pixel_addr_offset( 99, col), 0xFF);
            poke_bank5(emu, 0x4000 + emu_pixel_addr_offset(101, col), 0xFF);
        }

        // Distinct fallback colour → 0xE0 (red) so disabled-ULA rows
        // cannot be mistaken for plain black ULA paper.
        const uint8_t  kFallback = 0xE0;
        const uint32_t kRed      = Renderer::rrrgggbb_to_argb(kFallback);
        nr_write_port(emu, 0x4A, kFallback);

        // Pre-condition: ULA enabled (reset default), ensure NR 0x68 = 0.
        nr_write_port(emu, 0x68, 0x00);

        // Build the three 16-bit instructions.
        const uint16_t WAIT_V100 = static_cast<uint16_t>(0x8000u | 100u);
        const uint16_t MOVE_68_80 = static_cast<uint16_t>((0x68u << 8) | 0x80u);
        const uint16_t WAIT_HALT = static_cast<uint16_t>(0x8000u | 511u);

        // Reset the copper write address to 0 via NR 0x61 (low 8) + NR 0x62
        // (high 3 bits + mode). Use NR 0x62 = 0x00 first (mode=00, stopped,
        // addr-high=0) so auto-increment starts at 0 cleanly.
        nr_write_port(emu, 0x61, 0x00);
        nr_write_port(emu, 0x62, 0x00);

        // Push 6 bytes via NR 0x60 (write_8 = 1 → even=MSB RAM, odd=LSB RAM).
        nr_write_port(emu, 0x60, static_cast<uint8_t>((WAIT_V100 >> 8) & 0xFF));
        nr_write_port(emu, 0x60, static_cast<uint8_t>( WAIT_V100       & 0xFF));
        nr_write_port(emu, 0x60, static_cast<uint8_t>((MOVE_68_80 >> 8) & 0xFF));
        nr_write_port(emu, 0x60, static_cast<uint8_t>( MOVE_68_80       & 0xFF));
        nr_write_port(emu, 0x60, static_cast<uint8_t>((WAIT_HALT >> 8) & 0xFF));
        nr_write_port(emu, 0x60, static_cast<uint8_t>( WAIT_HALT       & 0xFF));

        // Enable copper mode 11 (restart PC each vsync + run).
        nr_write_port(emu, 0x62, 0xC0);

        // Run two frames: the first arms + advances past the WAIT on
        // line 100, firing the MOVE; the second pass has copper parked
        // on the HALT so no further writes occur.
        emu.run_frame();

        // Before-toggle: row DISP_Y+99 should still carry ULA content
        // (WHITE at col DISP_X because the marker is at screen row 99).
        const uint32_t pre_white = fb_pixel(emu,
                                            Renderer::DISP_Y + 99,
                                            Renderer::DISP_X);

        // After-toggle: row DISP_Y+101 should be the fallback colour
        // (ULA disabled). Also row DISP_Y+150 — deep in the disabled
        // region — should be fallback regardless of marker placement.
        const uint32_t post_disabled_1 = fb_pixel(emu,
                                                  Renderer::DISP_Y + 101,
                                                  Renderer::DISP_X);
        const uint32_t post_disabled_2 = fb_pixel(emu,
                                                  Renderer::DISP_Y + 150,
                                                  Renderer::DISP_X + 100);

        // The ULA-enable state at end of frame should be false (copper
        // MOVE wrote 0x80 to NR 0x68, which latched bit 7 → disable).
        const bool ula_en_end = emu.ula().ula_enabled();

        const bool ok_pre  = (pre_white == WHITE);
        const bool ok_post = (post_disabled_1 == kRed)
                          && (post_disabled_2 == kRed);
        const bool ok_end  = (ula_en_end == false);

        check("UDIS-02",
              "Copper mid-frame MOVE NR 0x68,0x80 flips ULA-enable at line 100 "
              "→ pre-rows show ULA, post-rows show NR 0x4A fallback "
              "(zxnext.vhd:7103,6809; copper.cpp:75-154; emulator.cpp:2609-2616)",
              ok_pre && ok_post && ok_end,
              fmt("pre_row99_col0=0x%08X (exp WHITE 0x%08X) "
                  "post_row101_col0=0x%08X post_row150=0x%08X (exp RED 0x%08X) "
                  "ula_en_end=%d (exp 0)",
                  pre_white, WHITE,
                  post_disabled_1, post_disabled_2, kRed,
                  ula_en_end));
    }

    // ── PSCAN-VBLANK-COALESCE-01 — Copper write during pre-display vblank ─
    //
    // Companion to UDIS-02. Confirms that a Copper MOVE at a raster
    // position ABOVE the active display window (pre-display vblank,
    // jnext raw VC < DISP_Y = 32) propagates correctly into the
    // per-scanline replay so its effect is visible from fb_row 0
    // onwards. This is the regression-guard for the G164v2 fix series:
    //
    //   * Pre-fix, vblank writes were tagged with a 0xFFFF sentinel,
    //     and the per-scanline cursor walk (`while line == log[c]`)
    //     stalled at the leading sentinel — visible-row writes never
    //     applied per-line, defeating per-scanline replay across
    //     palette / layer2 / sprites / ULA / tilemap / NR 15.
    //   * The fix coalesces vblank tag → 0 (pre-display) so the
    //     cursor walks normally, AND fixes the snapshot indexing so
    //     `ula_enabled_per_line_[fb_row]` reflects the post-write
    //     state from fb_row 0.
    //
    // Stimulus: same 3-instruction Copper program as UDIS-02, but
    // WAIT vpos chosen to fire BEFORE the active display:
    //   In jnext, `tick_copper_for_master_cycles` passes
    //     `cvc = (vc - min_vactive + lines_per_frame) mod lines_per_frame`
    //   to `Copper::execute`, which then computes
    //     `cvc_effective = (cvc + offset_) mod (c_max_vc + 1)`.
    //   With offset_=0 and lines_per_frame=312 (NEXT 50 Hz), vc=10
    //   maps to cvc=258. So WAIT vpos=258 fires at raw vc=10 — well
    //   below DISP_Y=32, in pre-display vblank.
    //
    // Assertion: with NR 0x68 bit 7 written during vblank, the entire
    // visible frame must show the fallback colour (red) — including
    // fb_row DISP_Y (the very first display row).
    {
        fresh(emu);
        park_cpu_at_halt(emu);

        // Plant a marker that would ordinarily render as WHITE at
        // (fb_row DISP_Y, fb_col DISP_X). If the vblank ULA-disable
        // doesn't propagate to fb_row 0, the marker is what we'd see.
        fill_pixels(emu, 0x00);
        fill_attrs(emu, 0x07);
        for (int col = 0; col < 32; ++col) {
            poke_bank5(emu, 0x4000 + emu_pixel_addr_offset(0, col), 0xFF);
        }

        // Distinct fallback colour so disabled-ULA pixels are obvious.
        const uint8_t  kFallback = 0xE0;          // RRR=111 GGG=000 BB=00
        const uint32_t kRed      = Renderer::rrrgggbb_to_argb(kFallback);
        nr_write_port(emu, 0x4A, kFallback);
        nr_write_port(emu, 0x68, 0x00);  // baseline: ULA enabled

        // Build Copper program: WAIT vpos=258 (= raw vc=10) → MOVE
        // NR 0x68,0x80 → HALT.
        const uint16_t WAIT_V_VBLANK = static_cast<uint16_t>(0x8000u | 258u);
        const uint16_t MOVE_68_80    = static_cast<uint16_t>((0x68u << 8) | 0x80u);
        const uint16_t WAIT_HALT     = static_cast<uint16_t>(0x8000u | 511u);

        // Reset Copper write address to 0, then push 6 bytes.
        nr_write_port(emu, 0x61, 0x00);
        nr_write_port(emu, 0x62, 0x00);
        nr_write_port(emu, 0x60, static_cast<uint8_t>((WAIT_V_VBLANK >> 8) & 0xFF));
        nr_write_port(emu, 0x60, static_cast<uint8_t>( WAIT_V_VBLANK       & 0xFF));
        nr_write_port(emu, 0x60, static_cast<uint8_t>((MOVE_68_80    >> 8) & 0xFF));
        nr_write_port(emu, 0x60, static_cast<uint8_t>( MOVE_68_80          & 0xFF));
        nr_write_port(emu, 0x60, static_cast<uint8_t>((WAIT_HALT     >> 8) & 0xFF));
        nr_write_port(emu, 0x60, static_cast<uint8_t>( WAIT_HALT           & 0xFF));

        // Mode 11: restart PC each vsync + run continuously.
        nr_write_port(emu, 0x62, 0xC0);

        emu.run_frame();

        // First display row: must already be fallback because the
        // vblank Copper write at vc=10 disabled ULA before vc=64
        // (first active line).
        const uint32_t row0_marker = fb_pixel(emu,
                                              Renderer::DISP_Y,
                                              Renderer::DISP_X);

        // Mid-display sample for confidence (independent of marker).
        const uint32_t row100_offmk = fb_pixel(emu,
                                               Renderer::DISP_Y + 100,
                                               Renderer::DISP_X + 100);

        const bool ula_en_end = emu.ula().ula_enabled();

        const bool ok_row0    = (row0_marker == kRed);
        const bool ok_row100  = (row100_offmk == kRed);
        const bool ok_end     = (ula_en_end == false);

        check("PSCAN-VBLANK-COALESCE-01",
              "Copper MOVE NR 0x68,0x80 at WAIT vpos=258 (raw vc=10, pre-display "
              "vblank) → first display row already shows NR 0x4A fallback "
              "(G164v2 vblank coalesce-to-0 + snapshot indexing fixes).",
              ok_row0 && ok_row100 && ok_end,
              fmt("row0_marker=0x%08X (exp RED 0x%08X) "
                  "row100_offmk=0x%08X ula_en_end=%d (exp 0)",
                  row0_marker, kRed, row100_offmk, ula_en_end));
    }
}

// ══════════════════════════════════════════════════════════════════════
// Group PFF-INT — port_ff_reg NR-side fan-out (G108)
// VHDL: zxnext.vhd:3610-3635 — port_ff_reg storage with four writers:
//   * port 0xFF write       -> entire byte (highest priority, :3615-3616)
//   * NR 0x69 b5:0          -> bits 5:0  (:3617-3618)
//   * NR 0x22 b2            -> bit 6     (:3619-3620)
//   * NR 0xC4 b0 (inverted) -> bit 6     (:3621-3622, polarity inverted)
//
// Re-homed 2026-04-28 from test/compositor/compositor_test.cpp §PFF
// (skip rows PFF-G108-01/02/03). The bare compositor tier cannot
// reach `Emulator::port_ff_reg_` — it does not own the NR-side
// dispatch surface — so the closure lives at the integration tier.
// ══════════════════════════════════════════════════════════════════════

static void test_pff_integration(Emulator& emu) {
    set_group("PFF-INT");

    // ── PFF-G108-01 — NR 0x69 b5:0 fan into port_ff_reg(5:0) ────────────
    //
    // Plan-row stimulus: reset; write NR 0x69 ← 0x3F; sample
    // port_ff_reg low six bits — must equal 0x3F.
    //
    // VHDL :3618 keeps bits 7:6 untouched (only b5:0 of the new
    // value flow). With reset value = 0x00 the upper bits stay 0.
    {
        fresh(emu);
        nr_write_port(emu, 0x69, 0x3F);
        const uint8_t got = emu.port_ff_reg();
        const bool ok_low_six = (got & 0x3F) == 0x3F;
        const bool ok_top_two = (got & 0xC0) == 0x00;
        check("PFF-G108-01",
              "NR 0x69 b5:0 fans into port_ff_reg(5:0); bits 7:6 unchanged "
              "(zxnext.vhd:3617-3618)",
              ok_low_six && ok_top_two,
              fmt("port_ff_reg=0x%02X (low6 expect 0x3F, top2 expect 0x00)",
                  got));
    }

    // ── PFF-G108-02 — NR 0x22 b2 fans into port_ff_reg(6) ───────────────
    //
    // VHDL :3620 — `port_ff_reg(6) <= nr_wr_dat(2)`. Reset value 0;
    // write NR 0x22 ← 0x04 sets bit 6 = 1. Lower 6 bits stay 0
    // (we drove no NR 0x69 / port-0xFF write between reset and the
    // NR 0x22 write).
    {
        fresh(emu);
        nr_write_port(emu, 0x22, 0x04);   // bit 2 = 1
        const uint8_t got = emu.port_ff_reg();
        const bool ok_bit6 = (got & 0x40) == 0x40;
        check("PFF-G108-02",
              "NR 0x22 b2 fans into port_ff_reg(6) (zxnext.vhd:3619-3620)",
              ok_bit6,
              fmt("port_ff_reg=0x%02X (bit 6 expect 1)", got));

        // Companion: a NR 0x22 write with b2=0 must clear port_ff_reg(6).
        nr_write_port(emu, 0x22, 0x00);
        const uint8_t got2 = emu.port_ff_reg();
        const bool ok_cleared = (got2 & 0x40) == 0x00;
        check("PFF-G108-02b",
              "NR 0x22 b2=0 clears port_ff_reg(6) (zxnext.vhd:3620)",
              ok_cleared,
              fmt("port_ff_reg=0x%02X (bit 6 expect 0)", got2));
    }

    // ── PFF-G108-03 — NR 0xC4 b0 fans into port_ff_reg(6) (inverted) ────
    //
    // VHDL :3622 — `port_ff_reg(6) <= NOT nr_wr_dat(0)`. The
    // polarity inverts: cpu writes b0=0 ⇒ port_ff_reg(6) = 1; cpu
    // writes b0=1 ⇒ port_ff_reg(6) = 0.
    //
    // Sequenced as: clear bit 6 first (NR 0x22 b2=0), then write
    // NR 0xC4 ← 0x00 to assert the inverted-set; then NR 0xC4 ← 0x01
    // to assert the inverted-clear.
    {
        fresh(emu);
        // Clear bit 6 baseline.
        nr_write_port(emu, 0x22, 0x00);
        // Write NR 0xC4 ← 0x00 → port_ff_reg(6) = NOT 0 = 1.
        nr_write_port(emu, 0xC4, 0x00);
        const uint8_t got_set = emu.port_ff_reg();
        const bool ok_set = (got_set & 0x40) == 0x40;

        // Write NR 0xC4 ← 0x01 → port_ff_reg(6) = NOT 1 = 0.
        nr_write_port(emu, 0xC4, 0x01);
        const uint8_t got_clr = emu.port_ff_reg();
        const bool ok_clr = (got_clr & 0x40) == 0x00;

        check("PFF-G108-03",
              "NR 0xC4 b0 fans into port_ff_reg(6) with inverted polarity "
              "(zxnext.vhd:3621-3622)",
              ok_set && ok_clr,
              fmt("after NR0xC4=0x00 port_ff=0x%02X (b6 expect 1); "
                  "after NR0xC4=0x01 port_ff=0x%02X (b6 expect 0)",
                  got_set, got_clr));
    }

    // ── PFF-G108-04 — port-0xFF write beats NR-side fan-out ─────────────
    //
    // VHDL :3614-3623 case ladder: `port_ff_wr` is the first elsif,
    // so any port 0xFF write within the same cycle wins over an
    // NR 0x69 / 0x22 / 0xC4 fan-out. We exercise the priority by
    // writing NR 0x69 = 0x00 then port 0xFF = 0xAA and confirming
    // the latched byte reflects the port write end-to-end.
    //
    // NR 0x82 bit 0 (`port_ff_io_en`) must be enabled for the port
    // 0xFF handler at emulator.cpp:1340-1357 to fire. NR 0x82 b0
    // defaults to 1 after reset (VHDL zxnext.vhd:5092-5096 reset
    // clauses leave the port-enable bit set), so no extra setup.
    {
        fresh(emu);
        nr_write_port(emu, 0x69, 0x00);
        emu.port().out(0x00FF, 0xAA);
        const uint8_t got = emu.port_ff_reg();
        check("PFF-G108-04",
              "Port 0xFF write latches the entire byte, beating any "
              "subsequent NR-side fan-out (zxnext.vhd:3615-3616)",
              got == 0xAA,
              fmt("port_ff_reg=0x%02X expect 0xAA", got));
    }
}

// ══════════════════════════════════════════════════════════════════════
// Group PLRS-INT — per-line render state (GH #256)
//
// Every register below is consumed by the hardware as the beam paints (VHDL
// citations per row), but jnext used to read it at render time — after the
// whole frame had run — so a Copper MOVE to it repainted every row with the
// frame's LAST value. Each row drives one real mid-frame Copper MOVE (or,
// for NR 0xFF, which the Copper cannot address, a CPU NEXTREG) through the
// production run_frame -> on_scanline -> render path and checks one column
// of every row. A write in the raw line of cvc N first shows on framebuffer
// row N + DISP_Y (the row the palette / Layer 2 / sprite change-logs tag it
// with). Expected colours are literals computed by hand:
//   palette RRRGGGBB 0xE0 -> 0xFFFF0000   0x1C -> 0xFF00FF00
//                    0x03 -> 0xFF0000FF   0xFC -> 0xFFFFFF00
//   NR 0x4A 0x03 (register format) -> 0xFF0000FF
// ══════════════════════════════════════════════════════════════════════

namespace {

constexpr uint32_t P_RED    = 0xFFFF0000u;
constexpr uint32_t P_GREEN  = 0xFF00FF00u;
constexpr uint32_t P_BLUE   = 0xFF0000FFu;
constexpr uint32_t P_YELLOW = 0xFFFFFF00u;
constexpr uint32_t FALLBACK = 0xFF0000FFu;   // NR 0x4A = 0x03

constexpr int kSplitCvc = 60;
constexpr int kSplitRow = kSplitCvc + Renderer::DISP_Y;   // 92

constexpr uint16_t cu_wait(int cvc) { return static_cast<uint16_t>(0x8000u | cvc); }
constexpr uint16_t cu_move(uint8_t reg, uint8_t v) {
    return static_cast<uint16_t>((reg << 8) | v);
}
constexpr uint16_t CU_HALT = static_cast<uint16_t>(0x8000u | 511u);

} // namespace

// Load a Copper program at address 0 and start it in mode 11 (restart
// every frame), exactly as UDIS-02 does by hand.
static void copper_run(Emulator& emu, std::initializer_list<uint16_t> words) {
    nr_write_port(emu, 0x61, 0x00);
    nr_write_port(emu, 0x62, 0x00);
    for (uint16_t w : words) {
        nr_write_port(emu, 0x60, static_cast<uint8_t>(w >> 8));
        nr_write_port(emu, 0x60, static_cast<uint8_t>(w & 0xFF));
    }
    nr_write_port(emu, 0x62, 0xC0);
}

// One 8-bit palette entry through NR 0x43 (write target) / 0x40 / 0x41.
static void pal8(Emulator& emu, uint8_t nr43, uint8_t idx, uint8_t rgb8) {
    nr_write_port(emu, 0x43, nr43);
    nr_write_port(emu, 0x40, idx);
    nr_write_port(emu, 0x41, rgb8);
}

// Compare column `col` of framebuffer rows [lo, hi) with expected(row).
template <typename Expected>
static bool column_ok(Emulator& emu, int col, int lo, int hi,
                      Expected expected, std::string& detail) {
    int bad = 0, first = -1;
    uint32_t got = 0, want = 0;
    for (int row = lo; row < hi; ++row) {
        const uint32_t px = fb_pixel(emu, row, col);
        if (px != expected(row)) {
            if (first < 0) { first = row; got = px; want = expected(row); }
            ++bad;
        }
    }
    detail = fmt("col %d rows %d..%d: %d wrong, first row %d got 0x%08X "
                 "want 0x%08X", col, lo, hi - 1, bad, first, got, want);
    return bad == 0;
}

// Sprite pattern `slot` (8-bit) filled with palette index `idx`.
static void sprite_pattern(Emulator& emu, uint8_t slot, uint8_t idx) {
    emu.port().out(0x303B, slot);
    for (int i = 0; i < 256; ++i) emu.port().out(0x5B, idx);
}

// Sprite `n` at 320-grid (x, y) showing 8-bit pattern `pat`, Y-scaled x8
// so it spans 128 rows (y .. y+127) across the split.
static void sprite_place(Emulator& emu, uint8_t n, int x, int y, uint8_t pat) {
    emu.port().out(0x303B, n);
    emu.port().out(0x57, static_cast<uint8_t>(x & 0xFF));
    emu.port().out(0x57, static_cast<uint8_t>(y & 0xFF));
    emu.port().out(0x57, static_cast<uint8_t>((x >> 8) & 0x01));
    emu.port().out(0x57, static_cast<uint8_t>(0xC0 | (pat & 0x3F)));
    emu.port().out(0x57, static_cast<uint8_t>((3 << 1) | ((y >> 8) & 0x01)));
}

// ULA hidden, fallback blue, sprite palette 0xE0 red / 0x1C green, pattern
// 0 = index 0xE0 and pattern 1 = index 0x1C, sprites on (NR 0x15 = 0x01).
static void sprite_fixture(Emulator& emu) {
    fresh(emu);
    park_cpu_at_halt(emu);
    nr_write_port(emu, 0x68, 0x80);
    nr_write_port(emu, 0x4A, 0x03);
    pal8(emu, 0x20, 0xE0, 0xE0);
    pal8(emu, 0x20, 0x1C, 0x1C);
    nr_write_port(emu, 0x43, 0x00);
    sprite_pattern(emu, 0, 0xE0);
    sprite_pattern(emu, 1, 0x1C);
    nr_write_port(emu, 0x15, 0x01);
}

// ULA on, all-paper pixels, every attribute `attr`.
static void ula_fixture(Emulator& emu, uint8_t attr) {
    fresh(emu);
    park_cpu_at_halt(emu);
    fill_pixels(emu, 0x00);
    fill_attrs(emu, attr);
}

static void test_plrs_integration(Emulator& emu) {
    set_group("PLRS-INT");
    // Sprite column 140 = 320-grid x 70, inside a sprite at x 64..79.
    const int SC = 140;
    const int ULA_COL = Renderer::DISP_X + 20;
    const int D0 = Renderer::DISP_Y, D1 = Renderer::DISP_Y + Renderer::DISP_H;

    // PSCAN-G04-02 — NR 0x4B sprite transparency index (the COMPOSITOR
    // plan's long-missing G04 row, closed end to end).
    {
        sprite_fixture(emu);
        sprite_place(emu, 0, 64, 40, 0);
        nr_write_port(emu, 0x4B, 0xE0);   // the sprite's index is transparent
        copper_run(emu, {cu_wait(kSplitCvc), cu_move(0x4B, 0xE3), CU_HALT});
        emu.run_frame();
        std::string d;
        const bool ok = column_ok(emu, SC, 0, Renderer::FB_HEIGHT,
            [&](int r) { return (r >= kSplitRow && r < 40 + 128) ? P_RED : FALLBACK; }, d);
        check("PSCAN-G04-02",
              "Copper MOVE NR 0x4B mid-frame: the sprite appears from the split "
              "row, not the whole frame (sprites.vhd:971-972; zxnext.vhd:4339)",
              ok, d);
    }

    // PLRS-SPR-01 — NR 0x19 sprite clip window (x1 = 0x40 -> x_s = 96).
    {
        sprite_fixture(emu);
        sprite_place(emu, 0, 64, 40, 0);
        copper_run(emu, {cu_wait(kSplitCvc), cu_move(0x1C, 0x02),
                         cu_move(0x19, 0x40), cu_move(0x19, 0xFF),
                         cu_move(0x19, 0x00), cu_move(0x19, 0xBF), CU_HALT});
        emu.run_frame();
        std::string d;
        const bool ok = column_ok(emu, SC, 0, Renderer::FB_HEIGHT,
            [&](int r) { return (r >= 40 && r < kSplitRow) ? P_RED : FALLBACK; }, d);
        check("PLRS-SPR-01",
              "Copper re-clip via NR 0x19 mid-frame clips the sprite from the "
              "split row only (sprites.vhd:1037-1067; zxnext.vhd:4366-4369)",
              ok, d);
    }

    // PLRS-SPR-02 — NR 0x15 b1 over-border: a sprite in the left border.
    {
        sprite_fixture(emu);
        sprite_place(emu, 0, 8, 40, 0);   // 320-grid x 8..23 = border
        nr_write_port(emu, 0x15, 0x03);   // sprites on, over border
        copper_run(emu, {cu_wait(kSplitCvc), cu_move(0x15, 0x01), CU_HALT});
        emu.run_frame();
        std::string d;
        const bool ok = column_ok(emu, 20, 0, Renderer::FB_HEIGHT,
            [&](int r) { return (r >= 40 && r < kSplitRow) ? P_RED : FALLBACK; }, d);
        check("PLRS-SPR-02",
              "Copper clears NR 0x15 b1 mid-frame: the border sprite is clipped "
              "from the split row only (sprites.vhd:1043-1067; zxnext.vhd:4336)",
              ok, d);
    }

    // PLRS-SPR-03 — NR 0x15 b5 border-clip enable (clip x1 = 0x40 -> 128).
    {
        sprite_fixture(emu);
        sprite_place(emu, 0, 64, 40, 0);
        nr_write_port(emu, 0x1C, 0x02);
        nr_write_port(emu, 0x19, 0x40);
        nr_write_port(emu, 0x19, 0xFF);
        nr_write_port(emu, 0x19, 0x00);
        nr_write_port(emu, 0x19, 0xFF);
        nr_write_port(emu, 0x15, 0x03);   // over border, window ignored
        copper_run(emu, {cu_wait(kSplitCvc), cu_move(0x15, 0x23), CU_HALT});
        emu.run_frame();
        std::string d;
        const bool ok = column_ok(emu, SC, 0, Renderer::FB_HEIGHT,
            [&](int r) { return (r >= 40 && r < kSplitRow) ? P_RED : FALLBACK; }, d);
        check("PLRS-SPR-03",
              "Copper sets NR 0x15 b5 mid-frame: the clip window applies from "
              "the split row only (sprites.vhd:1043-1050; zxnext.vhd:4335)",
              ok, d);
    }

    // PLRS-SPR-04 — NR 0x15 b6 zero-on-top: two overlapping sprites.
    {
        sprite_fixture(emu);
        sprite_place(emu, 0, 64, 40, 0);  // red
        sprite_place(emu, 1, 64, 40, 1);  // green, on top while b6 = 0
        copper_run(emu, {cu_wait(kSplitCvc), cu_move(0x15, 0x41), CU_HALT});
        emu.run_frame();
        std::string d;
        const bool ok = column_ok(emu, SC, 0, Renderer::FB_HEIGHT,
            [&](int r) {
                if (r < 40 || r >= 40 + 128) return FALLBACK;
                return r < kSplitRow ? P_GREEN : P_RED;
            }, d);
        check("PLRS-SPR-04",
              "Copper sets NR 0x15 b6 mid-frame: sprite 0 goes on top from the "
              "split row only (sprites.vhd:972; zxnext.vhd:4334)",
              ok, d);
    }

    // PLRS-ULA-01 — NR 0x43 b0 ULAnext enable. attr 0x38 paper: standard
    // index 0x17, ULAnext (format 0x07) index 0x80 | attr>>3 = 0x87.
    {
        ula_fixture(emu, 0x38);
        pal8(emu, 0x00, 0x17, 0xE0);
        pal8(emu, 0x00, 0x87, 0x1C);
        nr_write_port(emu, 0x43, 0x00);
        copper_run(emu, {cu_wait(kSplitCvc), cu_move(0x43, 0x01), CU_HALT});
        emu.run_frame();
        std::string d;
        const bool ok = column_ok(emu, ULA_COL, D0, D1,
            [&](int r) { return r < kSplitRow ? P_RED : P_GREEN; }, d);
        check("PLRS-ULA-01",
              "Copper sets NR 0x43 b0 mid-frame: ULAnext colours apply from the "
              "split row only (zxnext.vhd:6804-6815; zxula.vhd:485-529)",
              ok, d);
    }

    // PLRS-ULA-02 — NR 0x42 ULAnext format 0x07 -> 0x0F: paper index
    // 0x87 -> 0x80 | attr>>4 = 0x83.
    {
        ula_fixture(emu, 0x38);
        pal8(emu, 0x00, 0x87, 0x1C);
        pal8(emu, 0x00, 0x83, 0x03);
        nr_write_port(emu, 0x43, 0x01);
        nr_write_port(emu, 0x42, 0x07);
        copper_run(emu, {cu_wait(kSplitCvc), cu_move(0x42, 0x0F), CU_HALT});
        emu.run_frame();
        std::string d;
        const bool ok = column_ok(emu, ULA_COL, D0, D1,
            [&](int r) { return r < kSplitRow ? P_GREEN : P_BLUE; }, d);
        check("PLRS-ULA-02",
              "Copper changes NR 0x42 mid-frame: the new ULAnext format applies "
              "from the split row only (zxnext.vhd:6814; zxula.vhd:506-529)",
              ok, d);
    }

    // PLRS-ULA-03 — ULA+ enable via NR 0x68 b3. attr 0x38 paper: ULA+
    // index "11" & 00 & 1 & 111 = 0xCF.
    {
        ula_fixture(emu, 0x38);
        pal8(emu, 0x00, 0x17, 0xE0);
        pal8(emu, 0x00, 0xCF, 0x1C);
        nr_write_port(emu, 0x43, 0x00);
        nr_write_port(emu, 0x68, 0x00);
        copper_run(emu, {cu_wait(kSplitCvc), cu_move(0x68, 0x08), CU_HALT});
        emu.run_frame();
        std::string d;
        const bool ok = column_ok(emu, ULA_COL, D0, D1,
            [&](int r) { return r < kSplitRow ? P_RED : P_GREEN; }, d);
        check("PLRS-ULA-03",
              "Copper sets NR 0x68 b3 mid-frame: ULA+ colours apply from the "
              "split row only (zxnext.vhd:4550-4551,6815; zxula.vhd:531-541)",
              ok, d);
    }

    // PLRS-ULA-04 — shadow screen via NR 0x69 b6. Bank 5 attr 0x38 paper
    // (index 0x17), bank 7 attr 0x20 paper (index 0x14).
    {
        ula_fixture(emu, 0x38);
        uint8_t* bank7 = emu.mmu().bank7_bram();
        for (int off = 0; off < 0x1800; ++off) bank7[off] = 0x00;
        for (int off = 0x1800; off < 0x1B00; ++off) bank7[off] = 0x20;
        pal8(emu, 0x00, 0x17, 0xE0);
        pal8(emu, 0x00, 0x14, 0x1C);
        nr_write_port(emu, 0x43, 0x00);
        nr_write_port(emu, 0x69, 0x00);
        copper_run(emu, {cu_wait(kSplitCvc), cu_move(0x69, 0x40), CU_HALT});
        emu.run_frame();
        std::string d;
        const bool ok = column_ok(emu, ULA_COL, D0, D1,
            [&](int r) { return r < kSplitRow ? P_RED : P_GREEN; }, d);
        check("PLRS-ULA-04",
              "Copper sets NR 0x69 b6 mid-frame: the ULA shows bank 7 from the "
              "split row only (zxnext.vhd:3660,3768,6647-6658; zxula.vhd:191)",
              ok, d);
    }

    // PLRS-ULA-05 — LoRes reads the row's ULA+ / ULAnext enables too
    // (zxnext.vhd:4246 ulap_en_i => ulap_en_0 and not ulanext_en_0). Radastan
    // LoRes, palette offset 5, every nibble 3: index 0x53 while ULA+ is off,
    // "11" & offset(1:0) & nibble = 0xD3 once the Copper turns ULA+ on at
    // cvc 60, back to 0x53 once it turns ULAnext on at cvc 140.
    {
        ula_fixture(emu, 0x38);
        uint8_t* bank5 = emu.mmu().bank5_vram();
        for (int off = 0; off < 0x4000; ++off) bank5[off] = 0x33;
        pal8(emu, 0x00, 0x53, 0xE0);
        pal8(emu, 0x00, 0xD3, 0x1C);
        nr_write_port(emu, 0x43, 0x00);
        nr_write_port(emu, 0x68, 0x00);   // ULA on, ULA+ off
        nr_write_port(emu, 0x6A, 0x25);   // Radastan, palette offset 5
        nr_write_port(emu, 0x15, 0x80);   // LoRes on
        copper_run(emu, {cu_wait(kSplitCvc), cu_move(0x68, 0x08),
                         cu_wait(140), cu_move(0x43, 0x01), CU_HALT});
        emu.run_frame();
        const int split2 = 140 + Renderer::DISP_Y;
        std::string d;
        const bool ok = column_ok(emu, ULA_COL, D0, D1,
            [&](int r) {
                return (r >= kSplitRow && r < split2) ? P_GREEN : P_RED;
            }, d);
        check("PLRS-ULA-05",
              "LoRes Radastan follows the row's ULA+ and ULAnext enables, not "
              "the frame's last (zxnext.vhd:4246; lores.vhd:107)",
              ok, d);
    }

    // PLRS-CMP-01 — NR 0x6B b7 in the stencil gate. Stencil on; ULA paper
    // yellow AND tile cyan = green while the tilemap is on, ULA yellow once
    // the Copper switches it off. Map at bank 5 0x2000, tiles at 0x3000,
    // clear of the ULA screen.
    {
        ula_fixture(emu, 0x38);
        uint8_t* bank5 = emu.mmu().bank5_vram();
        for (int e = 0; e < 40 * 32; ++e) {
            bank5[0x2000 + e * 2]     = 1;
            bank5[0x2000 + e * 2 + 1] = 0;
        }
        for (int i = 0; i < 32; ++i) bank5[0x3000 + 32 + i] = 0x11;
        pal8(emu, 0x00, 0x17, 0xFC);
        pal8(emu, 0x30, 0x01, 0x1F);
        nr_write_port(emu, 0x43, 0x00);
        nr_write_port(emu, 0x6E, 0x20);
        nr_write_port(emu, 0x6F, 0x30);
        nr_write_port(emu, 0x6B, 0x80);
        nr_write_port(emu, 0x68, 0x01);   // ULA on, stencil on
        copper_run(emu, {cu_wait(kSplitCvc), cu_move(0x6B, 0x00), CU_HALT});
        emu.run_frame();
        std::string d;
        const bool ok = column_ok(emu, ULA_COL, D0, D1,
            [&](int r) { return r < kSplitRow ? P_GREEN : P_YELLOW; }, d);
        check("PLRS-CMP-01",
              "Copper clears NR 0x6B b7 mid-frame: the stencil AND holds until "
              "the split row (zxnext.vhd:6820,6909-6910,7069,7130)",
              ok, d);
    }

    // PLRS-PAL-01 — NR 0xFF ULA+ palette poke from the CPU. The Copper
    // cannot address NR 0xFF (MOVE carries a 7-bit register), so the CPU
    // pokes red at frame start, polls NR 0x1F until cvc = 100, pokes green.
    // attr 0x07 paper under ULA+ = index 0xC8 = port 0xBF3B index 0x08.
    {
        ula_fixture(emu, 0x07);
        emu.port().out(0xBF3B, 0x40);     // ULA+ mode group
        emu.port().out(0xFF3B, 0x01);     // enable
        emu.port().out(0xBF3B, 0x08);     // palette mode, index 8
        nr_write_port(emu, 0x43, 0x00);   // write bank 0, display bank 0
        static const uint8_t prog[] = {
            0xF3,                   // DI
            0x3E, 0xE0,             // LD A,0xE0
            0xED, 0x92, 0xFF,       // NEXTREG 0xFF,A
            0x01, 0x3B, 0x24,       // LD BC,0x243B
            0x3E, 0x1F,             // LD A,0x1F
            0xED, 0x79,             // OUT (C),A
            0x06, 0x25,             // LD B,0x25
            0xED, 0x78,             // loop: IN A,(C)
            0xFE, 100,              // CP 100
            0x20, 0xFA,             // JR NZ,loop
            0x3E, 0x1C,             // LD A,0x1C
            0xED, 0x92, 0xFF,       // NEXTREG 0xFF,A
            0x76,                   // HALT
        };
        for (size_t i = 0; i < sizeof(prog); ++i)
            emu.mmu().write(static_cast<uint16_t>(0x8000 + i), prog[i]);
        auto regs = emu.cpu().get_registers();
        regs.PC = 0x8000; regs.SP = 0xFFFD; regs.IFF1 = 0; regs.IFF2 = 0;
        emu.cpu().set_registers(regs);
        emu.run_frame();
        // The CPU's poll exits inside cvc 100's raw line, so the poke is
        // tagged row 100 + DISP_Y; the window only absorbs its loop phase.
        const int T = 100 + Renderer::DISP_Y;
        std::string d;
        const bool ok = column_ok(emu, ULA_COL, D0, D1,
            [&](int r) { return r < T ? P_RED : P_GREEN; }, d);
        check("PLRS-PAL-01",
              "NR 0xFF palette pokes made during a frame reach the screen, each "
              "from its own row (zxnext.vhd:4906,4919,6957-6958)",
              ok, d);
    }
}

// ══════════════════════════════════════════════════════════════════════
// Group EOF255-INT — the last visible row keeps the value it was drawn
// with (GH #264)
//
// At 50 Hz on the Next timing the display ends at raw line 287 = framebuffer
// row 255 and the frame runs on to raw line 310 (zxula_timing.vhd:195-204,
// c_min_vactive 64, c_max_vc 310). Nothing written in raw lines 288-310 is
// displayed: the video pipeline gathers every one of these registers from
// the live NextREGs once per pixel (zxnext.vhd:6767-6830), and no pixel of
// the frame is left to gather them. Each row drives one Copper MOVE (or, for
// port 0xFE, a CPU OUT) at cvc 230 = raw line 294 and checks that row 255
// kept the value in force when it was drawn. Until GH #264 the end-of-frame
// block re-snapshotted row 255 for every lane but the tilemap's, so each of
// these writes repainted the last row.
//
// EOF255-12 is the other branch: at 60 Hz row 255's raw line (263) is the
// frame's last, no scanline event follows it, and the end-of-frame snapshot
// is the ONLY one row 255 gets — a write made higher up must still reach it.
// ══════════════════════════════════════════════════════════════════════

namespace {
constexpr int kBelowDisplayCvc = 230;   // raw line 64 + 230 = 294 > 287
constexpr int kLastRow = Renderer::FB_HEIGHT - 1;
} // namespace

static uint8_t nr_read_port(Emulator& emu, uint8_t reg) {
    emu.port().out(0x243B, reg);
    return emu.port().in(0x253B);
}

// CPU program at 0x8000: poll NR 0x1F (cvc low byte) until it reads `cvc`,
// then OUT (0xFE),A with A = `border`, then HALT. cvc 0..255 occurs once
// per frame, so the OUT lands in cvc's raw line (PLRS-PAL-01's idiom).
static void cpu_border_at_cvc(Emulator& emu, uint8_t cvc, uint8_t border) {
    const uint8_t prog[] = {
        0xF3,                   // DI
        0x01, 0x3B, 0x24,       // LD BC,0x243B
        0x3E, 0x1F,             // LD A,0x1F
        0xED, 0x79,             // OUT (C),A
        0x06, 0x25,             // LD B,0x25
        0xED, 0x78,             // loop: IN A,(C)
        0xFE, cvc,              // CP cvc
        0x20, 0xFA,             // JR NZ,loop
        0x3E, border,           // LD A,border
        0xD3, 0xFE,             // OUT (0xFE),A
        0x76,                   // HALT
    };
    for (size_t i = 0; i < sizeof(prog); ++i)
        emu.mmu().write(static_cast<uint16_t>(0x8000 + i), prog[i]);
    auto regs = emu.cpu().get_registers();
    regs.PC = 0x8000; regs.SP = 0xFFFD; regs.IFF1 = 0; regs.IFF2 = 0;
    emu.cpu().set_registers(regs);
}

static void test_eof255_integration(Emulator& emu) {
    set_group("EOF255-INT");
    const uint16_t W = cu_wait(kBelowDisplayCvc);

    // EOF255-01 — NR 0x4A fallback. ULA hidden: every pixel is fallback.
    {
        fresh(emu);
        park_cpu_at_halt(emu);
        nr_write_port(emu, 0x68, 0x80);
        nr_write_port(emu, 0x4A, 0x03);
        copper_run(emu, {W, cu_move(0x4A, 0xE0), CU_HALT});
        emu.run_frame();
        std::string d;
        const bool px = column_ok(emu, 0, 0, Renderer::FB_HEIGHT,
                                  [](int) { return FALLBACK; }, d);
        const uint8_t row = emu.renderer().fallback_for_line(kLastRow);
        const uint8_t live = nr_read_port(emu, 0x4A);
        check("EOF255-01",
              "NR 0x4A written below the display at 50 Hz does not reach row "
              "255 (zxnext.vhd:6823; zxula_timing.vhd:195-204)",
              px && row == 0x03 && live == 0xE0,
              d + fmt("; row255=0x%02X (exp 0x03) live=0x%02X (exp 0xE0)",
                      row, live));
    }

    // EOF255-02 — NR 0x68 b7 ULA enable. ULA on, border 2; hiding the ULA
    // below the display must not turn row 255's border into fallback.
    {
        fresh(emu);
        park_cpu_at_halt(emu);
        nr_write_port(emu, 0x4A, 0x03);
        emu.port().out(0x00FE, 0x02);
        copper_run(emu, {W, cu_move(0x68, 0x80), CU_HALT});
        emu.run_frame();
        const uint32_t border = fb_pixel(emu, 0, 0);
        std::string d;
        const bool px = column_ok(emu, 0, 0, Renderer::FB_HEIGHT,
                                  [&](int) { return border; }, d);
        const bool en_end = emu.ula().ula_enabled();
        check("EOF255-02",
              "NR 0x68 b7 cleared below the display at 50 Hz: row 255 still "
              "shows the ULA border (zxnext.vhd:6809,7103; "
              "zxula_timing.vhd:195-204)",
              px && border != FALLBACK && !en_end,
              d + fmt("; border=0x%08X ula_en_end=%d (exp 0)", border, en_end));
    }

    // EOF255-03 — NR 0x68 b0 stencil mode.
    {
        fresh(emu);
        park_cpu_at_halt(emu);
        copper_run(emu, {W, cu_move(0x68, 0x01), CU_HALT});
        emu.run_frame();
        const bool row = emu.renderer().stencil_mode_for_line(kLastRow);
        const uint8_t live = nr_read_port(emu, 0x68);
        check("EOF255-03",
              "NR 0x68 b0 (stencil) written below the display at 50 Hz does "
              "not reach row 255 (zxnext.vhd:6810; zxula_timing.vhd:195-204)",
              !row && (live & 0x01) != 0,
              fmt("row255 stencil=%d (exp 0) NR68=0x%02X", row, live));
    }

    // EOF255-04 — NR 0x68 b6:5 blend mode.
    {
        fresh(emu);
        park_cpu_at_halt(emu);
        copper_run(emu, {W, cu_move(0x68, 0x60), CU_HALT});
        emu.run_frame();
        const uint8_t row = emu.renderer().blend_mode_for_line(kLastRow);
        const uint8_t live = nr_read_port(emu, 0x68);
        check("EOF255-04",
              "NR 0x68 b6:5 (blend) written below the display at 50 Hz does "
              "not reach row 255 (zxnext.vhd:6811; zxula_timing.vhd:195-204)",
              row == 0 && (live & 0x60) == 0x60,
              fmt("row255 blend=%u (exp 0) NR68=0x%02X", row, live));
    }

    // EOF255-05 — NR 0x6B b7 as the stencil gate sees it.
    {
        fresh(emu);
        park_cpu_at_halt(emu);
        copper_run(emu, {W, cu_move(0x6B, 0x80), CU_HALT});
        emu.run_frame();
        const bool row = emu.renderer().tm_enabled_for_line(kLastRow);
        const uint8_t live = nr_read_port(emu, 0x6B);
        check("EOF255-05",
              "NR 0x6B b7 written below the display at 50 Hz does not reach "
              "row 255's stencil gate (zxnext.vhd:6820; "
              "zxula_timing.vhd:195-204)",
              !row && (live & 0x80) != 0,
              fmt("row255 tm_en=%d (exp 0) NR6B=0x%02X", row, live));
    }

    // EOF255-06 — NR 0x14 global transparent RGB.
    {
        fresh(emu);
        park_cpu_at_halt(emu);
        copper_run(emu, {W, cu_move(0x14, 0x00), CU_HALT});
        emu.run_frame();
        const uint8_t row = emu.renderer().transparent_rgb_for_line(kLastRow);
        const uint8_t live = nr_read_port(emu, 0x14);
        check("EOF255-06",
              "NR 0x14 written below the display at 50 Hz does not reach row "
              "255 (zxnext.vhd:6822; zxula_timing.vhd:195-204)",
              row == 0xE3 && live == 0x00,
              fmt("row255 NR14=0x%02X (exp 0xE3) live=0x%02X", row, live));
    }

    // EOF255-07 — NR 0x1A ULA clip window (NR 0x1C b2 rewinds its index).
    {
        fresh(emu);
        park_cpu_at_halt(emu);
        copper_run(emu, {W, cu_move(0x1C, 0x04), cu_move(0x1A, 0x40),
                         cu_move(0x1A, 0x80), cu_move(0x1A, 0x10),
                         cu_move(0x1A, 0x20), CU_HALT});
        emu.run_frame();
        const Renderer::UlaClipWindow row =
            emu.renderer().ula_clip_for_line(kLastRow);
        const Ula& ula = emu.ula();
        check("EOF255-07",
              "NR 0x1A written below the display at 50 Hz does not reach row "
              "255 (zxnext.vhd:6775-6783; zxula_timing.vhd:195-204)",
              row.x1 == 0x00 && row.x2 == 0xFF && row.y1 == 0x00 &&
              row.y2 == 0xBF && ula.clip_x1() == 0x40 && ula.clip_y2() == 0x20,
              fmt("row255 clip=%02X/%02X/%02X/%02X (exp 00/FF/00/BF) "
                  "live x1=%02X y2=%02X", row.x1, row.x2, row.y1, row.y2,
                  ula.clip_x1(), ula.clip_y2()));
    }

    // EOF255-08 — LoRes NR 0x32 scroll.
    {
        fresh(emu);
        park_cpu_at_halt(emu);
        copper_run(emu, {W, cu_move(0x32, 0x10), CU_HALT});
        emu.run_frame();
        const uint8_t row =
            emu.renderer().lores().state_for_line(kLastRow).scroll_x;
        const uint8_t live = emu.renderer().lores().scroll_x();
        check("EOF255-08",
              "NR 0x32 written below the display at 50 Hz does not reach row "
              "255 (zxnext.vhd:6772; zxula_timing.vhd:195-204)",
              row == 0x00 && live == 0x10,
              fmt("row255 lores scroll_x=0x%02X (exp 0) live=0x%02X",
                  row, live));
    }

    // EOF255-09 — port 0xFE border (the Copper cannot reach a port, so the
    // CPU writes it at cvc 230).
    {
        fresh(emu);
        emu.port().out(0x00FE, 0x02);
        cpu_border_at_cvc(emu, static_cast<uint8_t>(kBelowDisplayCvc), 0x05);
        emu.run_frame();
        const uint32_t border = fb_pixel(emu, 0, 0);
        std::string d;
        const bool px = column_ok(emu, 0, 0, Renderer::FB_HEIGHT,
                                  [&](int) { return border; }, d);
        const uint8_t row = emu.ula().border_for_line(kLastRow);
        const uint8_t live = emu.ula().get_border();
        check("EOF255-09",
              "Port 0xFE written below the display at 50 Hz does not recolour "
              "row 255's border (zxnext.vhd:3587-3605; "
              "zxula_timing.vhd:195-204)",
              px && row == 0x02 && live == 0x05,
              d + fmt("; row255 border=%u (exp 2) live=%u", row, live));
    }

    // EOF255-10 — NR 0x15 b1 sprites over the border. A sprite in the left
    // border spanning rows 200..255 stays visible on row 255 when over-border
    // is cleared below the display.
    {
        sprite_fixture(emu);
        sprite_place(emu, 0, 8, 200, 0);  // 320-grid x 8..23, rows 200..327
        nr_write_port(emu, 0x15, 0x03);   // sprites on, over border
        copper_run(emu, {W, cu_move(0x15, 0x01), CU_HALT});
        emu.run_frame();
        std::string d;
        const bool px = column_ok(emu, 20, 0, Renderer::FB_HEIGHT,
            [](int r) { return r >= 200 ? P_RED : FALLBACK; }, d);
        const uint8_t live = nr_read_port(emu, 0x15);
        check("EOF255-10",
              "NR 0x15 b1 cleared below the display at 50 Hz: row 255 still "
              "shows the border sprite (sprites.vhd:1043-1067; "
              "zxnext.vhd:4336; zxula_timing.vhd:195-204)",
              px && (live & 0x02) == 0,
              d + fmt("; NR15=0x%02X", live));
    }

    // EOF255-11 — NR 0x43 b0 ULAnext enable (the ULA control lane).
    {
        fresh(emu);
        park_cpu_at_halt(emu);
        copper_run(emu, {W, cu_move(0x43, 0x01), CU_HALT});
        emu.run_frame();
        const bool row = emu.ula().ulanext_en_for_line(kLastRow);
        const uint8_t live = nr_read_port(emu, 0x43);
        check("EOF255-11",
              "NR 0x43 b0 written below the display at 50 Hz does not reach "
              "row 255 (zxnext.vhd:6813; zxula_timing.vhd:195-204)",
              !row && (live & 0x01) != 0,
              fmt("row255 ulanext=%d (exp 0) NR43=0x%02X", row, live));
    }

    // EOF255-12 — 60 Hz: row 255 is the frame's last raw line (263), so its
    // only snapshot is the end-of-frame one, and every lane written at cvc
    // 100 (raw 140, zxula_timing.vhd:229-238) must carry the new value there.
    {
        sprite_fixture(emu);
        sprite_place(emu, 0, 8, 200, 0);
        nr_write_port(emu, 0x05, 0x04);   // 60 Hz, committed at the frame edge
        emu.run_frame();
        const bool is_60 = emu.timing().lines_per_frame == 264;
        nr_write_port(emu, 0x68, 0x00);   // ULA on, stencil/blend off
        nr_write_port(emu, 0x15, 0x01);   // sprites on, NOT over border
        nr_write_port(emu, 0x4C, 0x00);   // the (zeroed) tiles NR 0x6B shows are transparent
        emu.port().out(0x00FE, 0x02);
        cpu_border_at_cvc(emu, 100, 0x05);
        copper_run(emu, {cu_wait(100),
                         cu_move(0x4A, 0xE0), cu_move(0x68, 0xE1),
                         cu_move(0x6B, 0x80), cu_move(0x14, 0x00),
                         cu_move(0x1C, 0x04), cu_move(0x1A, 0x40),
                         cu_move(0x32, 0x10), cu_move(0x15, 0x03),
                         cu_move(0x43, 0x01), CU_HALT});
        emu.run_frame();
        Renderer& r = emu.renderer();
        const bool lanes =
            r.fallback_for_line(kLastRow) == 0xE0 &&
            r.stencil_mode_for_line(kLastRow) &&
            r.blend_mode_for_line(kLastRow) == 3 &&
            r.tm_enabled_for_line(kLastRow) &&
            r.transparent_rgb_for_line(kLastRow) == 0x00 &&
            r.ula_clip_for_line(kLastRow).x1 == 0x40 &&
            r.lores().state_for_line(kLastRow).scroll_x == 0x10 &&
            emu.ula().border_for_line(kLastRow) == 0x05 &&
            emu.ula().ulanext_en_for_line(kLastRow);
        // The ULA-enable and sprite lanes have no accessor: row 255's border
        // must be the NR 0x4A fallback (ULA hidden, not border 5), and the
        // border sprite must show once over-border is on.
        const uint32_t hid = fb_pixel(emu, kLastRow, 0);
        const uint32_t spr = fb_pixel(emu, kLastRow, 20);
        check("EOF255-12",
              "60 Hz: row 255 (raw line 263, the frame's last) carries every "
              "lane's value written higher up the frame "
              "(zxula_timing.vhd:229-238; zxnext.vhd:6767-6830)",
              is_60 && lanes && hid == 0xFFFF0000u && spr == P_RED,
              fmt("lines=%d fb=%02X col0=0x%08X sten=%d blend=%u tm=%d nr14=%02X "
                  "clipx1=%02X lores_sx=%02X border=%u ulanext=%d spr=0x%08X",
                  emu.timing().lines_per_frame,
                  r.fallback_for_line(kLastRow), hid,
                  r.stencil_mode_for_line(kLastRow),
                  r.blend_mode_for_line(kLastRow),
                  r.tm_enabled_for_line(kLastRow),
                  r.transparent_rgb_for_line(kLastRow),
                  r.ula_clip_for_line(kLastRow).x1,
                  r.lores().state_for_line(kLastRow).scroll_x,
                  emu.ula().border_for_line(kLastRow),
                  emu.ula().ulanext_en_for_line(kLastRow), spr));
    }
}

// ══════════════════════════════════════════════════════════════════════
// Group SRST-INT — a soft reset in the middle of a frame (GH #263)
//
// NR 0x02 bit 0 pulses the core's one `reset` wire (zxnext.vhd:6370, :1730,
// reset_hard or reset_soft at zxnext_top_issue2.vhd:840). It returns the
// flip-flops of the master reset block (zxnext.vhd:4926-5111) and of the
// port/sprite/ULA processes to their reset values, and it touches nothing
// else:
//   * memory has no reset port — the palette RAMs (dpram2, zxnext.vhd:
//     6960-6965, 7013-7024), the sprite attribute and pattern RAMs
//     (sprites.vhd:327-449, 561-572), the Copper RAM and VRAM keep their
//     contents;
//   * the video timing has no reset at all (zxula_timing.vhd has no reset
//     input; eff_nr_05_5060 and eff_nr_03_machine_timing load only at
//     video_frame_sync, zxnext.vhd:6696-6703), so the frame goes on;
//   * the pipeline gathers every per-row register from the live NextREGs
//     once per pixel (zxnext.vhd:6767-6830): rows drawn before the reset
//     keep what they showed, rows after it show the reset values.
// jnext draws a whole row at a time; a write (and so a reset) landing in the
// raw line of cvc N applies from framebuffer row N + DISP_Y, the row every
// change log tags it with. Each row resets through a Copper MOVE NR 0x02,
// 0x01 at cvc 100 (the Copper drives the same NextREG write port,
// zxnext.vhd:4775-4777, 4839) and keeps DI; HALT in the ROM window the Z80
// restarts in (SRAM page 0 on this firmware-less machine), so nothing but
// what a row puts there runs after the reset.
//
// Before GH #263 the render history went wrong in both directions: the
// palette's log survived the reset and render_frame() replayed it over the
// reset palette, while Layer 2, sprites, tilemap, ULA and renderer reset()s
// wiped their logs and per-line arrays, repainting the rows above the reset
// with reset values.
// ══════════════════════════════════════════════════════════════════════

namespace {
constexpr int kResetCvc = 100;
constexpr int kResetRow = kResetCvc + Renderer::DISP_Y;   // 132
constexpr int kDispCol  = Renderer::DISP_X + 20;          // inside the paper
} // namespace

// DI; HALT at the start of the ROM window a soft reset jumps into, or the
// `prog` bytes when a row needs the program that runs after the reset.
static void srst_rom(Emulator& emu, std::initializer_list<uint8_t> prog = {0xF3, 0x76}) {
    uint32_t a = 0;
    for (uint8_t b : prog) emu.ram().write(a++, b);
}

// Fresh machine at 50 Hz, CPU parked, ULA paper index 0x17 (attr 0x38)
// painted red in ULA palette 0, ROM window parked. NR 0x05 has no reset
// clause (zxnext.vhd:1302-1303), so re-init keeps an earlier row's 60 Hz: put
// back the power-on 0x41, committed at the first frame edge.
static void srst_fixture(Emulator& emu) {
    ula_fixture(emu, 0x38);
    nr_write_port(emu, 0x05, 0x41);
    pal8(emu, 0x00, 0x17, 0xE0);
    nr_write_port(emu, 0x43, 0x00);
    srst_rom(emu);
}

// The Copper program that resets the machine at cvc 100, after `pre` MOVEs.
static void srst_copper(Emulator& emu, std::initializer_list<uint16_t> pre = {}) {
    std::vector<uint16_t> w(pre);
    w.push_back(cu_wait(kResetCvc));
    w.push_back(cu_move(0x02, 0x01));
    w.push_back(CU_HALT);
    nr_write_port(emu, 0x61, 0x00);
    nr_write_port(emu, 0x62, 0x00);
    for (uint16_t x : w) {
        nr_write_port(emu, 0x60, static_cast<uint8_t>(x >> 8));
        nr_write_port(emu, 0x60, static_cast<uint8_t>(x & 0xFF));
    }
    nr_write_port(emu, 0x62, 0xC0);
}

// Column `col` of display rows [DISP_Y, DISP_Y + DISP_H): `above` before the
// reset row, `below` from it.
static bool srst_split(Emulator& emu, int col, uint32_t above, uint32_t below,
                       std::string& d) {
    return column_ok(emu, col, Renderer::DISP_Y,
                     Renderer::DISP_Y + Renderer::DISP_H,
                     [&](int r) { return r < kResetRow ? above : below; }, d);
}

static void test_srst_integration(Emulator& emu) {
    set_group("SRST-INT");

    // SRST-01 — the issue's scenario, observed by the program that runs
    // after the reset: L2 palette entry 5 is written in the frame, the frame
    // resets, and the restarted code reads it back through NR 0x41.
    {
        srst_fixture(emu);
        srst_rom(emu, {
            0xF3,                   // DI
            0x01, 0x3B, 0x24,       // LD BC,0x243B
            0x3E, 0x43, 0xED, 0x79, // NR select 0x43
            0x04, 0x3E, 0x10, 0xED, 0x79,   // NR 0x43 = 0x10 (L2 palette 0)
            0x05, 0x3E, 0x40, 0xED, 0x79,   // NR select 0x40
            0x04, 0x3E, 0x05, 0xED, 0x79,   // NR 0x40 = 5
            0x05, 0x3E, 0x41, 0xED, 0x79,   // NR select 0x41
            0x04, 0xED, 0x78,       // IN A,(C) — NR 0x41 read
            0x32, 0x00, 0x90,       // LD (0x9000),A
            0x76,                   // HALT
        });
        emu.mmu().write(0x9000, 0x00);
        srst_copper(emu, {cu_wait(50), cu_move(0x43, 0x10),
                          cu_move(0x40, 0x05), cu_move(0x41, 0xFF)});
        emu.run_frame();
        const uint8_t seen = emu.mmu().read(0x9000);
        const uint32_t live = emu.palette().layer2_colour(false, 5);
        check("SRST-01",
              "L2 palette entry written in the frame survives a soft reset in "
              "the same frame: the restarted program reads it back, and it "
              "holds after the render (zxnext.vhd:6370,7013-7024; "
              "dpram2.vhd:41-46)",
              seen == 0xFF && live == 0xFFFFFFFFu,
              fmt("NR41 read after reset=0x%02X (exp 0xFF) L2[5]=0x%08X "
                  "(exp 0xFFFFFFFF)", seen, live));
    }

    // SRST-02 — a host soft reset between frames (F4 path): every palette
    // RAM keeps its contents, the palette flip-flops go to their reset values.
    {
        fresh(emu);
        park_cpu_at_halt(emu);
        pal8(emu, 0x00, 0x21, 0x11);      // ULA palette 0
        pal8(emu, 0x40, 0x22, 0x22);      // ULA palette 1
        pal8(emu, 0x10, 0x23, 0x33);      // L2 palette 0
        nr_write_port(emu, 0x44, 0x44);   // L2 palette 0 [0x24], 9-bit...
        nr_write_port(emu, 0x44, 0x81);   // ...priority bit set, blue LSB 1
        pal8(emu, 0x50, 0x25, 0x55);      // L2 palette 1
        pal8(emu, 0x20, 0x26, 0x66);      // sprite palette 0
        pal8(emu, 0x60, 0x27, 0x77);      // sprite palette 1
        pal8(emu, 0x30, 0x08, 0x88);      // tilemap palette 0
        pal8(emu, 0x70, 0x09, 0x99);      // tilemap palette 1
        nr_write_port(emu, 0x43, 0x5E);   // write select L2/1, actives 1, ULAnext
        nr_write_port(emu, 0x40, 0x77);
        nr_write_port(emu, 0x14, 0x12);
        nr_write_port(emu, 0x4B, 0x34);
        nr_write_port(emu, 0x4C, 0x05);
        emu.soft_reset();
        const PaletteManager& p = emu.palette();
        // Flip-flops first, before the read-back below writes NR 0x43/0x40.
        const bool ffs_reset =
            nr_read_port(emu, 0x43) == 0x00 && nr_read_port(emu, 0x40) == 0x00 &&
            nr_read_port(emu, 0x14) == 0xE3 && nr_read_port(emu, 0x4B) == 0xE3 &&
            nr_read_port(emu, 0x4C) == 0x0F && !p.active_layer2_palette() &&
            !p.active_ula_palette() && !p.active_sprite_palette();
        // NR 0x41 reads back the RRRGGGBB byte written (zxnext.vhd:6038-6039).
        struct Entry { uint8_t nr43, idx, val; };
        const Entry entries[] = {
            {0x00, 0x21, 0x11}, {0x40, 0x22, 0x22}, {0x10, 0x23, 0x33},
            {0x50, 0x25, 0x55}, {0x20, 0x26, 0x66}, {0x60, 0x27, 0x77},
            {0x30, 0x08, 0x88}, {0x70, 0x09, 0x99},
        };
        int lost = 0;
        for (const Entry& e : entries) {
            nr_write_port(emu, 0x43, e.nr43);
            nr_write_port(emu, 0x40, e.idx);
            if (nr_read_port(emu, 0x41) != e.val) ++lost;
        }
        // NR 0x44 read-back of the 9-bit L2 entry: priority b7, blue LSB b0.
        nr_write_port(emu, 0x43, 0x10);
        nr_write_port(emu, 0x40, 0x24);
        const uint8_t nr44 = nr_read_port(emu, 0x44);
        nr_write_port(emu, 0x43, 0x00);
        check("SRST-02",
              "A soft reset keeps all eight palette RAMs and the L2 priority "
              "bit, and resets the palette flip-flops "
              "(zxnext.vhd:4946,4999-5018,6960-6965,7013-7024)",
              lost == 0 && (nr44 & 0x81) == 0x81 && ffs_reset,
              fmt("entries lost %d (exp 0) NR44=0x%02X (exp b7,b0 set) "
                  "ffs_reset=%d", lost, nr44, ffs_reset));
    }

    // SRST-03 — Layer 2 (change-log owner). L2 on, every pixel index 5 =
    // green, over the red ULA paper; port_123b_layer2_en resets to 0
    // (zxnext.vhd:3906-3913).
    {
        srst_fixture(emu);
        pal8(emu, 0x10, 0x05, 0x1C);
        nr_write_port(emu, 0x43, 0x00);
        // NR 0x12 bank 8 lives at SRAM 16K bank 8 + 16 (layer2.vhd:172).
        for (uint32_t a = 0; a < 3u * 16384u; ++a)
            emu.ram().write(24u * 16384u + a, 0x05);
        nr_write_port(emu, 0x69, 0x80);   // Layer 2 on
        srst_copper(emu);
        emu.run_frame();
        std::string d;
        const bool ok = srst_split(emu, kDispCol, P_GREEN, P_RED, d);
        check("SRST-03",
              "Layer 2 shows on the rows drawn before a mid-frame soft reset "
              "and is off from the reset row (zxnext.vhd:3906-3913,6370)",
              ok && !emu.layer2().enabled(), d);
    }

    // SRST-04 — sprites (attribute/pattern change logs, NR 0x15 b0). The
    // sprite spans rows 40..167; NR 0x15 resets to 0 (zxnext.vhd:4948-4953).
    {
        sprite_fixture(emu);
        nr_write_port(emu, 0x05, 0x41);
        sprite_place(emu, 0, 64, 40, 0);
        srst_rom(emu);
        srst_copper(emu);
        emu.run_frame();
        const int SC = 140;
        std::string above, below;
        const bool ok_above = column_ok(emu, SC, 40, kResetRow,
            [](int) { return P_RED; }, above);
        int shown_below = 0;
        for (int r = kResetRow; r < 168; ++r)
            if (fb_pixel(emu, r, SC) == P_RED) ++shown_below;
        check("SRST-04",
              "A sprite shows on the rows drawn before a mid-frame soft reset "
              "and not from the reset row (zxnext.vhd:4948-4953,6370; "
              "sprites.vhd:327-449)",
              ok_above && shown_below == 0,
              above + fmt("; sprite rows at/after the reset: %d (exp 0)",
                          shown_below));
    }

    // SRST-05 — a host soft reset between frames (where no render history
    // can mask it): the attribute and pattern RAMs come through it, so
    // turning sprites back on shows sprite 0 with the pattern it had.
    {
        const int SC = 140;
        sprite_fixture(emu);
        nr_write_port(emu, 0x05, 0x41);
        sprite_place(emu, 0, 64, 40, 0);
        emu.run_frame();
        emu.soft_reset();
        park_cpu_at_halt(emu);
        nr_write_port(emu, 0x68, 0x80);
        nr_write_port(emu, 0x4A, 0x03);
        nr_write_port(emu, 0x15, 0x01);
        emu.run_frame();
        std::string d;
        const bool ok = column_ok(emu, SC, 0, Renderer::FB_HEIGHT,
            [](int r) { return (r >= 40 && r < 168) ? P_RED : FALLBACK; }, d);
        check("SRST-05",
              "Sprite attribute and pattern RAM survive a soft reset "
              "(sprites.vhd:327-449,561-572 — no reset port)",
              ok && emu.sprites().read_attr_byte(0, 0) == 64 &&
                  emu.sprites().read_pattern_byte(0) == 0xE0,
              d + fmt("; attr0=%u pat0=0x%02X",
                      emu.sprites().read_attr_byte(0, 0),
                      emu.sprites().read_pattern_byte(0)));
    }

    // SRST-06 — tilemap (NR 0x6B change log, fetch per-line snapshot). Map
    // at bank 5 0x2000 all tile 1, tile 1 = index 1 = green; NR 0x6B/0x6E/
    // 0x6F reset (zxnext.vhd:5036-5045).
    {
        srst_fixture(emu);
        uint8_t* bank5 = emu.mmu().bank5_vram();
        for (int e = 0; e < 40 * 32; ++e) {
            bank5[0x2000 + e * 2]     = 1;
            bank5[0x2000 + e * 2 + 1] = 0;
        }
        for (int i = 0; i < 32; ++i) bank5[0x3000 + 32 + i] = 0x11;
        pal8(emu, 0x30, 0x01, 0x1C);
        nr_write_port(emu, 0x43, 0x00);
        nr_write_port(emu, 0x6E, 0x20);
        nr_write_port(emu, 0x6F, 0x30);
        nr_write_port(emu, 0x6B, 0x80);
        srst_copper(emu);
        emu.run_frame();
        std::string d;
        const bool ok = srst_split(emu, kDispCol, P_GREEN, P_RED, d);
        check("SRST-06",
              "The tilemap shows on the rows drawn before a mid-frame soft "
              "reset and is off from the reset row (zxnext.vhd:5036-5045,6370)",
              ok, d);
    }

    // SRST-07 — port 0xFF (Timex screen mode change log). The alternate
    // display file (attr 0x20, paper index 0x14 = green) above the reset,
    // the primary (red) from it; port_ff_reg resets to 0 (zxnext.vhd:
    // 3613-3614).
    {
        srst_fixture(emu);
        uint8_t* bank5 = emu.mmu().bank5_vram();
        for (int i = 0x3800; i < 0x3B00; ++i) bank5[i] = 0x20;
        pal8(emu, 0x00, 0x14, 0x1C);
        nr_write_port(emu, 0x43, 0x00);
        emu.port().out(0x00FF, 0x01);
        srst_copper(emu);
        emu.run_frame();
        std::string d;
        const bool ok = srst_split(emu, kDispCol, P_GREEN, P_RED, d);
        check("SRST-07",
              "Port 0xFF's alternate display file shows above a mid-frame "
              "soft reset and the primary one from the reset row "
              "(zxnext.vhd:3613-3614,6370; zxula.vhd:191,218)",
              ok, d);
    }

    // SRST-08 — ULA scroll (NR 0x26 change log). Attribute column 0 red,
    // the rest green (index 0x14); NR 0x26 = 8 shows column 1 at the left
    // edge until NR 0x26 resets to 0 (zxnext.vhd:4987).
    {
        srst_fixture(emu);
        for (int row = 0; row < 24; ++row)
            for (int col = 1; col < 32; ++col)
                poke_bank5(emu, static_cast<uint16_t>(0x5800 + row * 32 + col),
                           0x20);
        pal8(emu, 0x00, 0x14, 0x1C);
        nr_write_port(emu, 0x43, 0x00);
        nr_write_port(emu, 0x26, 0x08);
        srst_copper(emu);
        emu.run_frame();
        std::string d;
        const bool ok = srst_split(emu, Renderer::DISP_X, P_GREEN, P_RED, d);
        check("SRST-08",
              "The ULA X scroll holds on the rows drawn before a mid-frame "
              "soft reset and is 0 from the reset row (zxnext.vhd:4987,6370; "
              "zxula.vhd:199)",
              ok, d);
    }

    // SRST-09 — NR 0x43 b1 active ULA palette (selector change log): ULA
    // palette 1 has index 0x17 green; NR 0x43 resets to 0 (zxnext.vhd:5008).
    {
        srst_fixture(emu);
        pal8(emu, 0x40, 0x17, 0x1C);
        nr_write_port(emu, 0x43, 0x02);   // display ULA palette 1
        srst_copper(emu);
        emu.run_frame();
        std::string d;
        const bool ok = srst_split(emu, kDispCol, P_GREEN, P_RED, d);
        check("SRST-09",
              "The NR 0x43 ULA palette select holds on the rows drawn before a "
              "mid-frame soft reset and reverts from the reset row "
              "(zxnext.vhd:5008,6825,6370)",
              ok, d);
    }

    // SRST-10 — the border (per-line snapshot). Rows above the reset keep
    // border 2; rows from it show border 0, black: the reset clears
    // port_fe_reg (zxnext.vhd:3587-3593, 3601-3605). The border is the
    // std-ULA paper pixel 0x10 | colour (zxula.vhd:543-553).
    {
        srst_fixture(emu);
        emu.port().out(0x00FE, 0x02);
        srst_copper(emu);
        emu.run_frame();
        const uint32_t pre = fb_pixel(emu, 0, 0);
        const uint32_t post = fb_pixel(emu, Renderer::FB_HEIGHT - 1, 0);
        std::string d;
        const bool px = column_ok(emu, 0, 0, Renderer::FB_HEIGHT,
            [&](int r) { return r < kResetRow ? pre : post; }, d);
        int bad = 0;
        for (int r = 0; r < Renderer::FB_HEIGHT; ++r) {
            const uint8_t want = r < kResetRow ? 0x02 : emu.ula().get_border();
            if (emu.ula().border_for_line(r) != want) ++bad;
        }
        const bool colours =
            pre  == emu.palette().ula_colour(false, 0x12) &&
            post == emu.palette().ula_colour(false, 0x10);
        check("SRST-10",
              "The border colour of the rows drawn before a mid-frame soft "
              "reset survives it; from the reset row the border is black, "
              "port_fe_reg's reset value (zxnext.vhd:3587-3605,6370)",
              px && colours && bad == 0 && emu.ula().get_border() == 0x00,
              d + fmt("; per-line mismatches %d, live border %u (exp 0), "
                      "pre 0x%08X post 0x%08X", bad, emu.ula().get_border(),
                      pre, post));
    }

    // SRST-11 — NR 0x4A fallback and NR 0x68 b7 (per-line snapshots). ULA
    // hidden above the reset shows fallback blue; ula_en resets to 1 and
    // NR 0x4A to 0xE3 (zxnext.vhd:5014,5026), so the ULA shows from it.
    {
        srst_fixture(emu);
        nr_write_port(emu, 0x68, 0x80);
        nr_write_port(emu, 0x4A, 0x03);
        srst_copper(emu);
        emu.run_frame();
        std::string d;
        const bool ok = srst_split(emu, kDispCol, FALLBACK, P_RED, d);
        check("SRST-11",
              "NR 0x4A / NR 0x68 b7 hold on the rows drawn before a mid-frame "
              "soft reset and take their reset values from the reset row "
              "(zxnext.vhd:5014,5026,6809,6823,6370)",
              ok, d);
    }

    // SRST-12 — NR 0x15 layer priority (change log). ULS puts the red ULA
    // paper over green Layer 2 above the reset; NR 0x15 and port 0x123B
    // reset (zxnext.vhd:4948-4953, 3906-3913), so the ULA shows from it too.
    {
        srst_fixture(emu);
        pal8(emu, 0x10, 0x05, 0x1C);
        nr_write_port(emu, 0x43, 0x00);
        // NR 0x12 bank 8 lives at SRAM 16K bank 8 + 16 (layer2.vhd:172).
        for (uint32_t a = 0; a < 3u * 16384u; ++a)
            emu.ram().write(24u * 16384u + a, 0x05);
        nr_write_port(emu, 0x69, 0x80);   // Layer 2 on
        nr_write_port(emu, 0x15, 0x14);   // priority 101: U over L over S
        srst_copper(emu);
        emu.run_frame();
        std::string d;
        const bool ok = srst_split(emu, kDispCol, P_RED, P_RED, d);
        // The render replays NR 0x15's history into the live register; the
        // reset must be part of it, or NR 0x15 reads back its old value.
        const uint8_t nr15 = nr_read_port(emu, 0x15);
        check("SRST-12",
              "The NR 0x15 layer priority holds on the rows drawn before a "
              "mid-frame soft reset, and reads back its reset value after "
              "the frame (zxnext.vhd:4948-4953,6799,6370)",
              ok && nr15 == 0x00, d + fmt("; NR15 after the frame 0x%02X", nr15));
    }

    // SRST-13 — every per-line lane: rows before the reset carry the values
    // written before the frame, rows from it the reset values
    // (zxnext.vhd:4946-5034).
    {
        srst_fixture(emu);
        nr_write_port(emu, 0x68, 0x61);   // stencil, blend 11, ULA on
        nr_write_port(emu, 0x14, 0x12);
        nr_write_port(emu, 0x1C, 0x04);
        nr_write_port(emu, 0x1A, 0x40);   // ULA clip x1
        nr_write_port(emu, 0x6B, 0x80);   // tilemap on (stencil gate)
        nr_write_port(emu, 0x15, 0x80);   // LoRes on
        nr_write_port(emu, 0x43, 0x01);   // ULAnext on
        nr_write_port(emu, 0x4A, 0x03);
        srst_copper(emu);
        emu.run_frame();
        Renderer& r = emu.renderer();
        int bad_pre = 0, bad_post = 0;
        for (int row = 0; row < Renderer::FB_HEIGHT; ++row) {
            const bool pre = row < kResetRow;
            const bool ok_row =
                r.stencil_mode_for_line(row) == pre &&
                r.blend_mode_for_line(row) == (pre ? 3 : 0) &&
                r.transparent_rgb_for_line(row) == (pre ? 0x12 : 0xE3) &&
                r.ula_clip_for_line(row).x1 == (pre ? 0x40 : 0x00) &&
                r.tm_enabled_for_line(row) == pre &&
                r.lores().state_for_line(row).enabled == pre &&
                emu.ula().ulanext_en_for_line(row) == pre &&
                r.fallback_for_line(row) == (pre ? 0x03 : 0xE3);
            if (!ok_row) ++(pre ? bad_pre : bad_post);
        }
        check("SRST-13",
              "Every per-line lane keeps its pre-reset value on the rows drawn "
              "before a mid-frame soft reset and its reset value from the "
              "reset row (zxnext.vhd:4946-5034,6767-6830)",
              bad_pre == 0 && bad_post == 0,
              fmt("wrong rows: %d before, %d from the reset row",
                  bad_pre, bad_post));
    }

    // SRST-14 — the debugger stops right after the reset (PC 0) and is
    // resumed: the frame the reset landed in goes on to its end, so SRST-11's
    // split survives. A soft reset keeps the clock and the scheduler; the
    // frame is still in flight (zxula_timing.vhd has no reset).
    {
        srst_fixture(emu);
        nr_write_port(emu, 0x68, 0x80);
        nr_write_port(emu, 0x4A, 0x03);
        srst_copper(emu);
        emu.debug_state().set_clients_attached(true);
        emu.debug_state().set_live_raster(true);
        emu.debug_state().breakpoints().add_pc(0x0000);
        emu.run_frame();
        const bool paused = emu.debug_state().paused() &&
                            emu.cpu().get_registers().PC == 0x0000;
        emu.debug_state().breakpoints().clear_all_pc();
        emu.debug_state().resume();
        emu.run_frame();
        emu.debug_state().set_clients_attached(false);
        emu.debug_state().set_live_raster(false);
        std::string d;
        const bool ok = srst_split(emu, kDispCol, FALLBACK, P_RED, d);
        check("SRST-14",
              "Pausing right after a mid-frame soft reset and resuming does not "
              "restart the frame: the rows above the reset keep their history "
              "(zxnext.vhd:6370; zxula_timing.vhd — no reset)",
              paused && ok, d + fmt("; paused at PC 0: %d", paused));
    }

    // SRST-15 — at 60 Hz: the reset leaves the 50/60 Hz selection and the
    // frame geometry alone (eff_nr_05_5060 loads only at video_frame_sync,
    // zxnext.vhd:6696-6703), so SRST-11's split lands on the same row —
    // cvc 100 is raw 140 = row 132 with vblank_top 8 (zxula_timing.vhd:
    // 229-238) — and the frame stays 264 lines.
    {
        srst_fixture(emu);
        nr_write_port(emu, 0x05, 0x04);   // 60 Hz, committed at the frame edge
        emu.run_frame();
        nr_write_port(emu, 0x68, 0x80);
        nr_write_port(emu, 0x4A, 0x03);
        srst_copper(emu);
        emu.run_frame();
        const int lines = emu.timing().lines_per_frame;
        std::string d;
        const bool ok = srst_split(emu, kDispCol, FALLBACK, P_RED, d);
        check("SRST-15",
              "A mid-frame soft reset at 60 Hz keeps the 60 Hz geometry: the "
              "split lands on the reset row and the frame stays 264 lines "
              "(zxnext.vhd:6696-6703; zxula_timing.vhd:229-238)",
              ok && lines == 264, d + fmt("; lines_per_frame %d", lines));
    }

    // SRST-16 — the attribute plane (G12 attribute-mux change log). The code
    // that runs after the reset repaints attribute rows 0 and 23 green (attr
    // 0x20, paper index 0x14). Row 0 (display lines 0..7) was drawn long
    // before the reset and keeps red; row 23 (184..191) is drawn after the
    // writes and shows green. The ULA fetches VRAM live (zxula.vhd:218-263),
    // and the beam does not restart at a reset.
    {
        srst_fixture(emu);
        pal8(emu, 0x00, 0x14, 0x1C);
        nr_write_port(emu, 0x43, 0x00);
        srst_rom(emu, {
            0xF3,                   // DI
            0x3E, 0x20,             // LD A,0x20
            0x21, 0x00, 0x58,       // LD HL,0x5800
            0x06, 0x20,             // LD B,32
            0x77, 0x23, 0x10, 0xFC, // LD (HL),A; INC HL; DJNZ
            0x21, 0xE0, 0x5A,       // LD HL,0x5AE0
            0x06, 0x20,             // LD B,32
            0x77, 0x23, 0x10, 0xFC, // LD (HL),A; INC HL; DJNZ
            0x76,                   // HALT
        });
        srst_copper(emu);
        emu.run_frame();
        std::string d;
        const bool ok = column_ok(emu, kDispCol, Renderer::DISP_Y,
            Renderer::DISP_Y + Renderer::DISP_H,
            [](int r) {
                return (r >= Renderer::DISP_Y + 184) ? P_GREEN : P_RED;
            }, d);
        check("SRST-16",
              "Attribute writes made after a mid-frame soft reset land on the "
              "rows drawn after them, not on rows drawn before the reset "
              "(zxula.vhd:218-263; zxnext.vhd:6370)",
              ok, d);
    }

    // SRST-17 — the flash phase runs on through a soft reset. flash_cnt is a
    // 5-bit counter bumped once a frame with no reset (zxula.vhd:474-480);
    // bit 4 swaps ink and paper of a FLASH cell (:470). The counter is bumped at
    // the start of each frame's display, the first one in frame 0 (zxula_timing
    // :111-125), so frame k is drawn with bit 4 of k + 1: frames 15..30
    // swapped. A reset after frame 19 must leave frames 20..30 swapped and
    // frame 31 back to normal.
    {
        ula_fixture(emu, 0x87);           // FLASH, paper 0, ink 7; pixels 0
        nr_write_port(emu, 0x05, 0x41);
        srst_rom(emu);
        const uint32_t paper = emu.palette().ula_colour(false, 0x10);
        const uint32_t ink   = emu.palette().ula_colour(false, 0x07);
        for (int f = 0; f < 20; ++f) emu.run_frame();
        const bool pre = fb_pixel(emu, kResetRow, kDispCol) == ink;  // frame 19
        emu.soft_reset();
        int bad = 0, first_bad = -1;
        for (int f = 20; f <= 32; ++f) {
            emu.run_frame();
            const uint32_t want = f < 31 ? ink : paper;
            if (fb_pixel(emu, kResetRow, kDispCol) != want) {
                if (first_bad < 0) first_bad = f;
                ++bad;
            }
        }
        check("SRST-17",
              "A soft reset leaves the FLASH phase running: frames 20..30 "
              "after a reset at frame 20 stay swapped, frame 31 is not "
              "(zxula.vhd:470,474-480 — no reset)",
              pre && ink != paper && bad == 0,
              fmt("frame 19 swapped=%d; %d wrong frames of 20..32, first %d",
                  pre, bad, first_bad));
    }

    // SRST-18 — a soft reset does not blank the picture. The video output
    // runs on through it (zxula_timing.vhd has no reset input; zxnext.vhd:
    // 6370 resets only flip-flops), so what the screen shows is the last
    // frame drawn until the next one is. jnext's display while the debugger
    // holds the machine mid-frame is the last rendered frame; a guest reset
    // (Copper, cvc 100) with a break at PC 0, and then a host soft reset
    // (F4) while paused, must both leave it in place.
    {
        srst_fixture(emu);
        emu.run_frame();                  // frame 0: red paper
        const uint32_t* fb = emu.get_framebuffer();
        const size_t n = static_cast<size_t>(emu.get_framebuffer_width()) *
                         Renderer::FB_HEIGHT;
        const std::vector<uint32_t> shown(fb, fb + n);
        srst_copper(emu);
        emu.debug_state().set_clients_attached(true);
        emu.debug_state().set_live_raster(true);
        emu.debug_state().breakpoints().add_pc(0x0000);
        emu.run_frame();                  // frame 1: resets at cvc 100, breaks
        const bool paused = emu.debug_state().paused() &&
                            emu.cpu().get_registers().PC == 0x0000;
        size_t diff_guest = 0;
        for (size_t i = 0; i < n; ++i)
            if (emu.get_framebuffer()[i] != shown[i]) ++diff_guest;
        emu.soft_reset();                 // F4 while paused
        size_t diff_host = 0;
        for (size_t i = 0; i < n; ++i)
            if (emu.get_framebuffer()[i] != shown[i]) ++diff_host;
        emu.debug_state().breakpoints().clear_all_pc();
        emu.debug_state().resume();
        emu.debug_state().set_clients_attached(false);
        emu.debug_state().set_live_raster(false);
        const bool not_black = shown[static_cast<size_t>(kResetRow) *
                                     emu.get_framebuffer_width() + kDispCol] == P_RED;
        check("SRST-18",
              "A soft reset does not blank the picture: after a guest reset "
              "the debugger stops on, and after F4 while paused, the screen "
              "still shows the last frame drawn (zxnext.vhd:6370; "
              "zxula_timing.vhd — no reset)",
              paused && not_black && diff_guest == 0 && diff_host == 0,
              fmt("paused at PC 0 %d; shown frame red %d; pixels changed: "
                  "%zu after the guest reset, %zu after F4", paused,
                  not_black, diff_guest, diff_host));
    }
}

// ── Main ──────────────────────────────────────────────────────────────

// ══════════════════════════════════════════════════════════════════════
// Group TRB-INT — NR 0x14 transparent colour end to end (GH #304)
// VHDL: zxnext.vhd:7100 (ULA), :7109 (text-mode tilemap), :7121 (Layer 2):
//       each compares rgb(8 downto 1) of the 9-bit palette colour.
// ══════════════════════════════════════════════════════════════════════

static void test_trb_integration(Emulator& emu) {
    set_group("TRB-INT");

    // TRB-01 — the PLOTIT-lite state. NR 0x14 = 0x02, NR 0x15 = 0x10 (mode
    // 100), NR 0x6B = 0x88 (tilemap on, text mode). The ULA paper and the
    // text-mode tile are both the palette colour 0x02 (9-bit 0x005, blue
    // 101, which no 2-bit-blue expansion reproduces), so both are
    // transparent and Layer 2 (white) shows. The fallback is a third colour.
    {
        ula_fixture(emu, 0x38);               // paper 7 = ULA palette 0x17
        uint8_t* bank5 = emu.mmu().bank5_vram();
        for (int e = 0; e < 40 * 32; ++e) {
            bank5[0x2000 + e * 2]     = 0;    // character 0
            bank5[0x2000 + e * 2 + 1] = 0x0A; // palette offset 5 -> colour 10
        }
        for (int i = 0; i < 8; ++i) bank5[0x3000 + i] = 0;   // clear glyph
        pal8(emu, 0x00, 0x17, 0x02);          // ULA paper
        pal8(emu, 0x30, 0x0A, 0x02);          // tilemap colour of the glyph
        pal8(emu, 0x10, 0x05, 0xFF);          // Layer 2 index 5 = white
        nr_write_port(emu, 0x43, 0x00);
        for (uint32_t a = 0; a < 3u * 16384u; ++a)
            emu.ram().write(24u * 16384u + a, 0x05);   // NR 0x12 bank 8
        nr_write_port(emu, 0x6E, 0x20);
        nr_write_port(emu, 0x6F, 0x30);
        nr_write_port(emu, 0x69, 0x80);       // Layer 2 on
        nr_write_port(emu, 0x14, 0x02);
        nr_write_port(emu, 0x4A, 0x1C);
        nr_write_port(emu, 0x15, 0x10);
        nr_write_port(emu, 0x6B, 0x88);
        emu.run_frame();
        const uint32_t got = fb_pixel(emu, Renderer::DISP_Y + 20,
                                      Renderer::DISP_X + 20);
        check("TRB-01",
              "NR 0x14=0x02 with ULA paper and text-mode tile both palette "
              "colour 0x02 (9-bit 0x005): both transparent, Layer 2 white "
              "shows (zxnext.vhd:7100,7109,7121)",
              got == 0xFFFFFFFFu, fmt("got 0x%08X want 0xFFFFFFFF", got));
    }
}

// ══════════════════════════════════════════════════════════════════════
// Group FBRD-INT — GH #594: the full-border picture's strip
//
// With the full border on, Emulator::display_frame() is the 640x256 framebuffer
// with the Next's HDMI strip around it (here 128K-style timing: 16/24 pixels left/
// right, 16/16 rows top/bottom, output 720x288, output row r = raw line 16 + r,
// framebuffer row r - 16, columns 0..31 the left strip). The strip is the pixel the
// real compositor emits where Layer 2, the tilemap and the sprites are clipped off
// (layer2.vhd:164-167, tilemap.vhd:416-419, sprites.vhd:1043-1067) and only the ULA
// border and the NR 0x4A fallback remain (zxnext.vhd:7100-7310).
// ══════════════════════════════════════════════════════════════════════

namespace {
constexpr int kFbTop = 16;       // output rows above framebuffer row 0

// The shown picture with the full border on.
const uint32_t* shown_full(Emulator& emu, int& w, int& h) {
    emu.set_full_border(true);
    return emu.display_frame(w, h);
}

// The strip colour of output row `r` (column 0 of the shown picture).
uint32_t strip_at(Emulator& emu, int r) {
    int w = 0, h = 0;
    const uint32_t* p = shown_full(emu, w, h);
    return p[static_cast<size_t>(r) * static_cast<size_t>(w)];
}

// The NR 0x14 byte (RRRGGGBB) of an ARGB word, as the compositor compares it.
uint8_t nr14_of(uint32_t argb) {
    return static_cast<uint8_t>((((argb >> 21) & 7) << 5) | (((argb >> 13) & 7) << 2) | ((argb >> 6) & 3));
}
} // namespace

static void test_fbrd_integration(Emulator& emu) {
    set_group("FBRD-INT");
    const uint32_t kFb1C = Renderer::fallback_to_argb(0x1C);

    // FBRD-01 — a plain border: the shown picture is 720x288 and the strip is the ULA
    // border colour on every row, equal to the framebuffer's own border pixel.
    {
        fresh(emu);
        emu.set_full_border(true);   // tracked from the first frame: off costs nothing and tracks nothing
        park_cpu_at_halt(emu);
        emu.port().out(0xFE, 2);
        emu.run_frame();
        int w = 0, h = 0;
        const uint32_t* p = shown_full(emu, w, h);
        const uint32_t want = emu_paper_argb(emu, 2);   // zxula.vhd:418, 543-553: palette 0x10|border
        int bad = 0;
        for (int r = 0; r < h; ++r) {
            const uint32_t strip = p[static_cast<size_t>(r) * w];
            const uint32_t strip_r = p[static_cast<size_t>(r) * w + (w - 1)];
            const int fr = r - kFbTop;
            const bool in_fb = fr >= 0 && fr < Renderer::FB_HEIGHT;
            if (strip != want || strip_r != want) ++bad;
            else if (in_fb && fb_pixel(emu, fr, 0) != strip) ++bad;
        }
        check("FBRD-01",
              "border colour 2: full-border picture is 720x288, every row's left and right strip is the "
              "ULA palette entry for border 2 and equals the framebuffer's border pixel "
              "(zxula.vhd:418,543-553; zxnext.vhd:7103)",
              w == 720 && h == 288 && bad == 0,
              fmt("%dx%d bad=%d want=0x%08X", w, h, bad, want));
    }

    // Two Copper programs on a ULA-disabled machine (every pixel is the NR 0x4A fallback), run for
    // two frames so the Copper's per-frame restart (cvc 0, raw line 64) has set the OLD value and
    // the WAIT's MOVE then writes the NEW one. A write in the raw line of cvc N first shows in that
    // raw line (see the PSCAN group above).
    // FBRD-02 — the split is inside the framebuffer window: every row's strip equals the
    // framebuffer's own pixel, across the split (the strip follows the in-window convention).
    {
        fresh(emu);
        emu.set_full_border(true);   // tracked from the first frame: off costs nothing and tracks nothing
        park_cpu_at_halt(emu);
        nr_write_port(emu, 0x68, 0x80);
        copper_run(emu, {cu_move(0x4A, 0xE0), cu_wait(100), cu_move(0x4A, 0x1C), CU_HALT});
        emu.run_frame();
        emu.run_frame();
        int w = 0, h = 0;
        const uint32_t* p = shown_full(emu, w, h);
        int bad = 0, red = 0, green = 0;
        for (int fr = 0; fr < Renderer::FB_HEIGHT; ++fr) {
            const uint32_t strip = p[static_cast<size_t>(fr + kFbTop) * w];
            const uint32_t pix = fb_pixel(emu, fr, 0);
            if (strip != pix) ++bad;
            if (pix == P_RED) ++red;
            if (pix == P_GREEN) ++green;
        }
        check("FBRD-02",
              "ULA off, Copper restarting at cvc 0 with the old colour and moving the new one at cvc 100: the "
              "strip equals the framebuffer pixel on every row, old on the 100 rows cvc 0..99 and new "
              "on the others (zxnext.vhd:7103; copper timing)",
              bad == 0 && red == 100 && green == Renderer::FB_HEIGHT - 100,
              fmt("bad=%d red_rows=%d green_rows=%d", bad, red, green));
    }

    // FBRD-03 — the split is in the top strip (raw line 24 = cvc 271): rows above it keep the old colour.
    {
        fresh(emu);
        emu.set_full_border(true);   // tracked from the first frame: off costs nothing and tracks nothing
        park_cpu_at_halt(emu);
        nr_write_port(emu, 0x68, 0x80);
        copper_run(emu, {cu_move(0x4A, 0xE0), cu_wait(271), cu_move(0x4A, 0x1C), CU_HALT});
        emu.run_frame();
        emu.run_frame();
        int bad = 0;
        for (int r = 0; r < 16; ++r) {   // raw lines 16..31
            const uint32_t want = (16 + r < 24) ? P_RED : P_GREEN;
            if (strip_at(emu, r) != want) ++bad;
        }
        check("FBRD-03",
              "ULA off, Copper MOVE NR 0x4A at raw line 24 (cvc 271): the top strip is the old colour on raw "
              "lines 16..23 and the new one from line 24 (zxnext.vhd:7103; zxula_timing.vhd:455-466)",
              bad == 0, fmt("bad rows=%d", bad));
    }

    // FBRD-04 — the same at the bottom strip (raw line 296 = cvc 232).
    {
        fresh(emu);
        emu.set_full_border(true);   // tracked from the first frame: off costs nothing and tracks nothing
        park_cpu_at_halt(emu);
        nr_write_port(emu, 0x68, 0x80);
        copper_run(emu, {cu_move(0x4A, 0xE0), cu_wait(232), cu_move(0x4A, 0x1C), CU_HALT});
        emu.run_frame();
        emu.run_frame();
        int bad = 0;
        for (int r = 288 - 16; r < 288; ++r) {   // output rows of raw lines 288..303
            const uint32_t want = (16 + r < 296) ? P_RED : P_GREEN;
            if (strip_at(emu, r) != want) ++bad;
        }
        check("FBRD-04",
              "ULA off, Copper MOVE NR 0x4A at raw line 296 (cvc 232): the bottom strip is the old colour on "
              "raw lines 288..295 and the new one from line 296 (zxnext.vhd:7103; zxula_timing.vhd:455-466)",
              bad == 0, fmt("bad rows=%d", bad));
    }

    // FBRD-05 — the exhaustive cross-check against the real compositor: every priority, blend mode,
    // stencil, ULA enable and NR 0x14 match. The reference is the framebuffer pixel at (0, 0), a
    // border pixel of the window with the tilemap enabled but clipped off it (NR 0x1B).
    {
        fresh(emu);
        emu.set_full_border(true);   // tracked from the first frame: off costs nothing and tracks nothing
        park_cpu_at_halt(emu);
        emu.port().out(0xFE, 2);
        nr_write_port(emu, 0x4A, 0x1C);
        const uint8_t border_rgb = nr14_of(emu_paper_argb(emu, 2));
        for (uint8_t v : {100, 101, 100, 101}) nr_write_port(emu, 0x1B, v);   // clip window off (0,0)
        int bad = 0, tried = 0, shows_fb = 0, shows_ula = 0;
        std::string first;
        for (int prio = 0; prio < 8; ++prio)
        for (int blend = 0; blend < 4; ++blend)
        for (int stencil = 0; stencil < 2; ++stencil)
        for (int ula_off = 0; ula_off < 2; ++ula_off)
        for (int match = 0; match < 2; ++match)
        for (int tm_on = 0; tm_on < 2; ++tm_on)
        for (int tiles_masked = 0; tiles_masked < 2; ++tiles_masked) {
            nr_write_port(emu, 0x6B, tm_on ? 0x80 : 0x00);   // tilemap enable (the stencil needs it: zxnext.vhd:7130)
            emu.renderer().set_layer_mask(tiles_masked ? (Renderer::LAYER_ALL & ~Renderer::LAYER_TILES)
                                                       : Renderer::LAYER_ALL);
            nr_write_port(emu, 0x15, static_cast<uint8_t>(prio << 2));
            nr_write_port(emu, 0x68, static_cast<uint8_t>((ula_off << 7) | (blend << 5) | stencil));
            nr_write_port(emu, 0x14, match ? border_rgb : 0xE3);
            emu.run_frame();
            const uint32_t ref = fb_pixel(emu, 0, 0);
            const uint32_t got = strip_at(emu, 0);
            ++tried;
            if (ref == kFb1C) ++shows_fb; else ++shows_ula;
            if (ref != got) {
                ++bad;
                if (first.empty())
                    first = fmt("prio=%d blend=%d stencil=%d ula_off=%d match=%d tm=%d tiles_masked=%d ref=0x%08X got=0x%08X",
                                prio, blend, stencil, ula_off, match, tm_on, tiles_masked, ref, got);
            }
        }
        emu.renderer().set_layer_mask(Renderer::LAYER_ALL);
        check("FBRD-05",
              "the strip equals the real compositor's border pixel for every NR 0x15 priority x NR 0x68 blend x "
              "stencil x ULA enable x NR 0x14 match x tilemap enable x tiles layer mask, both outcomes occurring (zxnext.vhd:7100-7352)",
              bad == 0 && tried == 1024 && shows_fb > 0 && shows_ula > 0,
              fmt("tried=%d bad=%d fallback=%d ula=%d %s", tried, bad, shows_fb, shows_ula, first.c_str()));
    }

    // FBRD-06 — a loaded state decides the strip: change the border after saving, load, render:
    // the published strip is the SAVED border, not the one the frame after the save ended with.
    {
        fresh(emu);
        emu.set_full_border(true);   // tracked from the first frame: off costs nothing and tracks nothing
        park_cpu_at_halt(emu);
        emu.port().out(0xFE, 2);
        emu.run_frame();
        StateWriter measure;
        emu.save_state(measure);
        std::vector<uint8_t> buf(measure.position(), 0);
        StateWriter sw(buf.data(), buf.size());
        emu.save_state(sw);
        const uint32_t saved_colour = emu_paper_argb(emu, 2);
        emu.port().out(0xFE, 5);
        emu.run_frame();
        const bool changed = strip_at(emu, 0) == emu_paper_argb(emu, 5);
        StateReader sr(buf.data(), buf.size());
        const bool loaded = emu.load_state(sr);
        emu.render_framebuffer_now();
        int bad = 0;
        for (int r = 0; r < 288; ++r)
            if (strip_at(emu, r) != saved_colour) ++bad;
        check("FBRD-06",
              "load_state() then a render: every strip row is the loaded border, not the colour the frame "
              "before the load ended with (the refill the load performs)",
              changed && loaded && bad == 0, fmt("changed=%d loaded=%d bad=%d", changed, loaded, bad));
    }

    // FBRD-07 — a frame that is not rendered publishes nothing: the strip stays the last rendered frame's.
    {
        fresh(emu);
        emu.set_full_border(true);   // tracked from the first frame: off costs nothing and tracks nothing
        park_cpu_at_halt(emu);
        emu.port().out(0xFE, 2);
        emu.run_frame();
        emu.port().out(0xFE, 5);
        emu.set_render_enabled(false);
        emu.run_frame();
        const bool held = strip_at(emu, 0) == emu_paper_argb(emu, 2) && strip_at(emu, 287) == emu_paper_argb(emu, 2);
        emu.set_render_enabled(true);
        emu.run_frame();
        const bool moved = strip_at(emu, 0) == emu_paper_argb(emu, 5) && strip_at(emu, 287) == emu_paper_argb(emu, 5);
        check("FBRD-07",
              "a frame run with rendering off leaves the strip as the last rendered frame had it; the next "
              "rendered frame shows the new border",
              held && moved, fmt("held=%d moved=%d", held, moved));
    }

    // FBRD-08 — ULAnext format 0xFF: the border is ula_select_bgnd, so the strip is the fallback.
    {
        fresh(emu);
        emu.set_full_border(true);   // tracked from the first frame: off costs nothing and tracks nothing
        park_cpu_at_halt(emu);
        emu.port().out(0xFE, 2);
        nr_write_port(emu, 0x4A, 0x1C);
        nr_write_port(emu, 0x42, 0xFF);
        nr_write_port(emu, 0x43, 0x01);
        emu.run_frame();
        check("FBRD-08",
              "ULAnext with format 0xFF: the strip is the NR 0x4A fallback, like the framebuffer's border "
              "(zxula.vhd:498-502; zxnext.vhd:6987-6991)",
              strip_at(emu, 0) == kFb1C && fb_pixel(emu, 0, 0) == kFb1C &&
              strip_at(emu, 287) == kFb1C,
              fmt("strip=0x%08X fb=0x%08X want=0x%08X", strip_at(emu, 0), fb_pixel(emu, 0, 0), kFb1C));
    }

    // FBRD-09 — Timex hi-res (port 0xFF = 0x1E: mode 110, paper 3): the border comes from the
    // Timex route. zxula.vhd:419: attr = "01" & ~paper & paper; the std encoder gives
    // ula_pixel = "00011" & attr(5:3) (:543-553) = 0x18 | 4 = 0x1C.
    {
        fresh(emu);
        emu.set_full_border(true);   // tracked from the first frame: off costs nothing and tracks nothing
        park_cpu_at_halt(emu);
        emu.port().out(0xFE, 2);
        emu.port().out(0xFF, 0x1E);
        emu.run_frame();
        const bool bank = emu.palette().read_control() & 0x02;
        const uint32_t want = emu.palette().ula_colour(bank, 0x1C);
        check("FBRD-09",
              "Timex hi-res paper 3: the strip is ULA palette entry 0x1C (zxula.vhd:419,543-553) and equals "
              "the framebuffer's border pixel",
              strip_at(emu, 0) == want && fb_pixel(emu, 0, 0) == want && strip_at(emu, 287) == want,
              fmt("strip=0x%08X fb=0x%08X want=0x%08X", strip_at(emu, 0), fb_pixel(emu, 0, 0), want));
    }

    // FBRD-10 — the host layer mask without the ULA removes the border: the strip is the fallback.
    {
        fresh(emu);
        emu.set_full_border(true);   // tracked from the first frame: off costs nothing and tracks nothing
        park_cpu_at_halt(emu);
        emu.port().out(0xFE, 2);
        nr_write_port(emu, 0x4A, 0x1C);
        emu.renderer().set_layer_mask(Renderer::LAYER_ALL & ~Renderer::LAYER_ULA);
        emu.run_frame();
        const bool masked = strip_at(emu, 0) == kFb1C && fb_pixel(emu, 0, 0) == kFb1C;
        emu.renderer().set_layer_mask(Renderer::LAYER_ALL);
        emu.run_frame();
        const bool back = strip_at(emu, 0) == emu_paper_argb(emu, 2);
        check("FBRD-10",
              "layer mask without the ULA: the strip is the NR 0x4A fallback, as the framebuffer's border "
              "is; with the mask lifted it is the border again (renderer.h LayerMask)",
              masked && back, fmt("masked=%d back=%d", masked, back));
    }

    // FBRD-11 — per Timex mode x encoder: the framebuffer's left border pixel of a DISPLAY row,
    // the strip, and Ula::border_argb() agree.
    {
        struct Mode { const char* name; uint8_t port_ff; };
        const Mode modes[] = {{"standard", 0x00}, {"hi-colour", 0x02}, {"hi-res", 0x1E}};
        std::string bad;
        for (const Mode& m : modes)
        for (int enc = 0; enc < 3; ++enc) {
            ula_fixture(emu, 0x07);
            emu.set_full_border(true);   // tracked from the first frame: off costs nothing and tracks nothing
            emu.port().out(0xFE, 2);
            nr_write_port(emu, 0x4A, 0x1C);
            emu.port().out(0xFF, m.port_ff);
            if (enc == 1) {   // ULA+
                emu.port().out(0xBF3B, 0x40);
                emu.port().out(0xFF3B, 0x01);
            } else if (enc == 2) {   // ULAnext, format 0x0F
                nr_write_port(emu, 0x42, 0x0F);
                nr_write_port(emu, 0x43, 0x01);
            }
            emu.run_frame();
            const int fr = 100;   // a display row
            const uint32_t fbpx = fb_pixel(emu, fr, 0);
            const uint32_t strip = strip_at(emu, fr + kFbTop);
            const uint32_t ula = emu.ula().border_argb(Renderer::fallback_to_argb(emu.renderer().fallback_colour()));
            if (fbpx != strip || strip != ula)
                bad += fmt("%s/enc%d fb=0x%08X strip=0x%08X ula=0x%08X; ", m.name, enc, fbpx, strip, ula);
        }
        check("FBRD-11",
              "Timex standard / hi-colour / hi-res x standard / ULA+ / ULAnext encoders: the framebuffer's "
              "left border pixel of a display row, the strip and the ULA's border colour agree "
              "(zxula.vhd:414-419,492-553)",
              bad.empty(), bad);
    }

    // FBRD-13 -- each toggle advances the framebuffer generation (frontends and the composed-picture
    // cache key on it), and on / off / on with no frame between shows the NEW live colour, not the picture
    // composed before the toggle.
    {
        fresh(emu);
        park_cpu_at_halt(emu);
        nr_write_port(emu, 0x68, 0x80);   // ULA off: the fallback colour is the border
        nr_write_port(emu, 0x4A, 0xE0);
        emu.set_full_border(true);
        emu.run_frame();
        int w = 0, h = 0;
        const uint32_t before = emu.display_frame(w, h)[0];   // composed and cached with the old colour
        const uint64_t g0 = emu.framebuffer_generation();
        emu.set_full_border(false);
        const uint64_t g1 = emu.framebuffer_generation();
        nr_write_port(emu, 0x4A, 0x1C);
        emu.set_full_border(true);
        const uint64_t g2 = emu.framebuffer_generation();
        const uint32_t after = emu.display_frame(w, h)[0];
        check("FBRD-13",
              "set_full_border() advances the framebuffer generation on each toggle, and on / off / on with the "
              "fallback colour changed in between and no frame run shows the new live colour",
              g1 > g0 && g2 > g1 && before == Renderer::fallback_to_argb(0xE0) &&
                  after == Renderer::fallback_to_argb(0x1C),
              fmt("g=%llu,%llu,%llu before=0x%08X after=0x%08X", (unsigned long long)g0, (unsigned long long)g1,
                  (unsigned long long)g2, before, after));
    }

    // FBRD-12 -- off costs nothing and tracks nothing: a split run with the setting off leaves
    // no per-line colours, so turning it on shows the live colour on every strip row until the
    // next frame records its own (the zero-cost-when-off requirement).
    {
        fresh(emu);
        park_cpu_at_halt(emu);
        nr_write_port(emu, 0x68, 0x80);   // ULA off: the fallback colour is the border
        copper_run(emu, {cu_move(0x4A, 0xE0), cu_wait(100), cu_move(0x4A, 0x1C), CU_HALT});
        emu.run_frame();
        emu.run_frame();
        int w = 0, h = 0;
        const uint32_t* off_px = emu.display_frame(w, h);
        const bool plain = w == 640 && h == Renderer::FB_HEIGHT && off_px == emu.get_framebuffer();
        const int mid = kFbTop + 40;   // inside the red part of the split (Copper restarts at framebuffer row 32)
        const uint32_t top = strip_at(emu, mid);
        const uint32_t bottom = strip_at(emu, 287);
        const uint32_t live = Renderer::fallback_to_argb(emu.renderer().fallback_colour());
        emu.run_frame();
        const bool split_now = strip_at(emu, mid) != strip_at(emu, 287);
        check("FBRD-12",
              "with the full border off the shown picture is the plain 640x256 framebuffer and no strip is tracked: "
              "switching it on shows one live colour on every row, and the next frame records the split",
              plain && top == bottom && top == live && split_now,
              fmt("plain=%d top=0x%08X bottom=0x%08X live=0x%08X split_next=%d", plain, top, bottom, live, split_now));
    }
}

// ══════════════════════════════════════════════════════════════════════
// Group BRAS-INT — the border at its raster position (GH #642)
// VHDL: zxula.vhd:368-380 (sload: one sample per 8-pixel cell), :418, :421-431,
//       :443-448 (Pentagon: per CLK_14 pixel), zxnext.vhd:3587-3605 (port_fe_reg,
//       port_fe_border). A guest program writes port 0xFE at a place the test
//       sweeps one NOP (or one INC HL) at a time; an io observer records the
//       write's bus request edge, and the picture is compared with an oracle that
//       scans the VHDL sample instants (a different formulation than the
//       closed form in border_timing.h).
// jnext: src/video/border_timing.h, Ula::border_write_at, Emulator port 0xFE handler
// ══════════════════════════════════════════════════════════════════════

namespace {
struct BrasMachine { int cpl; int min_hactive; int vblank_top; bool pentagon; };
constexpr BrasMachine kBrasNext{1824, 136, 32, false};   // zxula_timing.vhd:195-204
constexpr BrasMachine kBrasPentagon{1792, 128, 48, true}; // :160-168

struct BrasWrite { int64_t e; int div; uint8_t colour; };   // e: master cycles from the frame start

struct BrasPos { int row; int x; };
// The first framebuffer column (cell start, or Pentagon column) whose sample instant is
// after the write reaches port_fe_border: scanned, not computed.
BrasPos bras_oracle_pos(const BrasWrite& w, const BrasMachine& m) {
    const int D = w.div / 2 > 1 ? w.div / 2 : 1;      // port_fe_reg then the falling CLK_CPU edge
    const int64_t t = w.e + D;
    const int line = static_cast<int>(t / m.cpl);
    const int off = static_cast<int>(t % m.cpl);
    const int base = 4 * (m.min_hactive - 31) + 2;    // sample of column 0's cell (phc -32, CLK_14 edge)
    BrasPos p{line - m.vblank_top, 688};
    if (m.pentagon) {
        for (int c = -48; c < 688; ++c)
            if (off < base + 2 * c) { p.x = c; break; }
    } else {
        for (int j = -3; j < 43; ++j)
            if (off < base + 32 * j) { p.x = 16 * j; break; }
    }
    return p;
}

// The colour the border has at (row, column) after the writes, starting from `start`.
uint8_t bras_oracle_colour(const std::vector<BrasWrite>& ws, const BrasMachine& m, int row, int col,
                           uint8_t start = 0) {
    uint8_t c = start;
    for (const BrasWrite& w : ws) {
        const BrasPos p = bras_oracle_pos(w, m);
        if (p.row < row || (p.row == row && p.x <= col)) c = w.colour;
    }
    return c;
}

bool bras_fresh(Emulator& emu, MachineType type) {
    EmulatorConfig cfg;
    cfg.type = type;
    cfg.rewind_buffer_frames = 0;
    return emu.init(cfg);
}

struct BrasStep { int nops; bool inc_hl; uint8_t colour; };

// Guest program at 0x8000: `lead` NOPs, then per step [INC HL] NOPs LD A,c OUT (0xFE),A; then HALT.
// Records every port 0xFE write's bus request edge into `out`.
void bras_start(Emulator& emu, int lead, const std::vector<BrasStep>& steps,
                std::vector<BrasWrite>& out, const std::vector<uint8_t>& pre = {}) {
    std::vector<uint8_t> prog = pre;
    for (int i = 0; i < lead; ++i) prog.push_back(0x00);
    for (const BrasStep& st : steps) {
        if (st.inc_hl) prog.push_back(0x23);
        for (int i = 0; i < st.nops; ++i) prog.push_back(0x00);
        prog.push_back(0x3E); prog.push_back(st.colour);
        prog.push_back(0xD3); prog.push_back(0xFE);
    }
    prog.push_back(0x76);
    for (size_t i = 0; i < prog.size(); ++i)
        emu.mmu().write(static_cast<uint16_t>(0x8000 + i), prog[i]);
    auto regs = emu.cpu().get_registers();
    regs.PC = 0x8000; regs.SP = 0xFFFD; regs.IFF1 = 0; regs.IFF2 = 0;
    emu.cpu().set_registers(regs);
    size_t k = 0;
    std::vector<uint8_t> colours;
    for (const BrasStep& st : steps) colours.push_back(st.colour);
    emu.port().add_io_observer([&emu, &out, colours, k](uint16_t port, bool is_read) mutable {
        if (is_read || (port & 1) != 0 || k >= colours.size()) return;
        out.push_back({static_cast<int64_t>(emu.port_fe_write_time()) -
                       static_cast<int64_t>(emu.current_frame_cycle()),
                       emu.clock().cpu_divisor(), colours[k++]});
    });
}

// Mismatches between the framebuffer and the oracle over every row, border columns only (the paper
// columns of a display row must show the black paper); `why` names the first.
int bras_check_fb(Emulator& emu, const std::vector<BrasWrite>& ws, const BrasMachine& m, std::string& why) {
    int bad = 0;
    for (int r = 0; r < Renderer::FB_HEIGHT; ++r) {
        const bool display_row = r >= 32 && r < 224;
        for (int c = 0; c < 640; ++c) {
            uint32_t want;
            if (display_row && c >= 64 && c < 576)
                want = emu_paper_argb(emu, 0);
            else
                want = emu_paper_argb(emu, bras_oracle_colour(ws, m, r, c));
            if (fb_pixel(emu, r, c) != want) {
                if (bad++ == 0) why = fmt("row %d col %d got 0x%08X want 0x%08X", r, c, fb_pixel(emu, r, c), want);
            }
        }
    }
    return bad;
}

// The sweep: `lead` NOPs reach (about) the start of raw line `raw_line`; step counts 0..max add NOPs
// before one OUT. Returns the number of runs and the failures; `cells` counts distinct first columns seen.
struct BrasSweep { int runs = 0, bad = 0, in_row = 0, at_end = 0; std::string why; std::vector<int> xs; };
BrasSweep bras_sweep(Emulator& emu, MachineType type, const BrasMachine& m, int raw_line,
                     int from, int to, bool inc_hl, int row_mark) {
    BrasSweep sw;
    for (int s = from; s <= to; ++s) {
        bras_fresh(emu, type);
        std::vector<BrasWrite> ws;
        bras_start(emu, raw_line * m.cpl / 32, {{s, inc_hl, 5}}, ws);
        emu.run_frame();
        ++sw.runs;
        if (ws.size() != 1) { ++sw.bad; sw.why = "no write recorded"; continue; }
        const BrasPos p = bras_oracle_pos(ws[0], m);
        if (p.row == row_mark) { ++sw.in_row; sw.xs.push_back(p.x); }
        if (p.row == row_mark && p.x >= 640) ++sw.at_end;
        std::string w;
        sw.bad += bras_check_fb(emu, ws, m, w) != 0;
        if (!w.empty() && sw.why.empty()) sw.why = fmt("s=%d %s", s, w.c_str());
    }
    return sw;
}
} // namespace

[[gnu::noinline]] static void test_bras_integration_grid(Emulator& emu) {
    set_group("BRAS-INT");
    // BRAS-40 — the write shows from the first sampled cell: a sweep of one NOP (= one 3.5 MHz cell) per
    // run across top border row 10, every row of the picture checked against the oracle.
    {
        const BrasSweep sw = bras_sweep(emu, MachineType::ZXN_ISSUE2, kBrasNext, 32 + 10, 0, 52, false, 10);
        bool moved = false;
        for (size_t i = 1; i < sw.xs.size(); ++i) moved |= sw.xs[i] != sw.xs[0];
        check("BRAS-40",
              "zxula.vhd:368-380,421-431 - Next 3.5 MHz, one OUT per run in top border row 10, swept a cell "
              "at a time: the picture shows it from the oracle's cell and every other row is unchanged",
              sw.bad == 0 && sw.runs == 53 && sw.in_row >= 40 && moved,
              fmt("runs=%d bad=%d in_row=%d %s", sw.runs, sw.bad, sw.in_row, sw.why.c_str()));
    }
    // BRAS-41 — the same with INC HL (6 T-states) ahead: a half-cell phase, so the strict boundary
    // (W + D < S) is crossed from the other side.
    {
        const BrasSweep sw = bras_sweep(emu, MachineType::ZXN_ISSUE2, kBrasNext, 32 + 10, 0, 52, true, 10);
        check("BRAS-41",
              "zxnext.vhd:3601-3605 - the same sweep shifted by 6 T-states: still the oracle's cell",
              sw.bad == 0 && sw.in_row >= 40,
              fmt("runs=%d bad=%d in_row=%d %s", sw.runs, sw.bad, sw.in_row, sw.why.c_str()));
    }
    // BRAS-42 — a display row (fb row 100): left strip, paper and right strip against the oracle.
    {
        const BrasSweep sw = bras_sweep(emu, MachineType::ZXN_ISSUE2, kBrasNext, 32 + 100, 0, 52, false, 100);
        check("BRAS-42",
              "zxula.vhd:368-380,421-431 - OUT in display row 100's own time: left strip old up to the "
              "cell, right strip new from it, the paper area untouched",
              sw.bad == 0 && sw.in_row >= 40,
              fmt("runs=%d bad=%d in_row=%d %s", sw.runs, sw.bad, sw.in_row, sw.why.c_str()));
    }
    // BRAS-43 — after the row's last sample (right border / hblank) the row keeps its colour and the
    // next row starts with the new one.
    {
        const BrasSweep sw = bras_sweep(emu, MachineType::ZXN_ISSUE2, kBrasNext, 32 + 10, 48, 52, false, 10);
        bool next_row_new = false;
        {
            bras_fresh(emu, MachineType::ZXN_ISSUE2);
            std::vector<BrasWrite> ws;
            bras_start(emu, (32 + 10) * kBrasNext.cpl / 32, {{52, false, 5}}, ws);
            emu.run_frame();
            next_row_new = ws.size() == 1 && bras_oracle_pos(ws[0], kBrasNext).x >= 640 &&
                           fb_pixel(emu, 10, 639) == emu_paper_argb(emu, 0) &&
                           fb_pixel(emu, 11, 0) == emu_paper_argb(emu, 5);
        }
        check("BRAS-43",
              "zxula.vhd:368-380 - a write after the row's last sample: that row keeps the old colour, "
              "the next one starts with the new (it used to recolour its own row)",
              sw.bad == 0 && sw.at_end >= 1 && next_row_new,
              fmt("runs=%d bad=%d at_end=%d next_row_new=%d %s", sw.runs, sw.bad, sw.at_end, next_row_new, sw.why.c_str()));
    }
}

[[gnu::noinline]] static void test_bras_integration_machines(Emulator& emu) {
    set_group("BRAS-INT");
    // BRAS-44 — Next at 28 MHz: two OUTs close together in one top border row, so two splits.
    {
        int runs = 0, bad = 0, both_in_row = 0, two_cells = 0;
        std::string why;
        for (int s = 0; s <= 455; s += 29) {
            for (int gap : {0, 3, 6}) {
                bras_fresh(emu, MachineType::ZXN_ISSUE2);
                nr_write_port(emu, 0x07, 3);          // 28 MHz, committed after the first instruction
                // LD BC,n; DEC BC / LD A,B / OR C / JR NZ: 26 T-states a turn, about to raw line 42.
                const int n = (42 * kBrasNext.cpl) / 26 - 4;
                std::vector<BrasWrite> ws;
                bras_start(emu, 0, {{s, false, 5}, {gap, false, 2}}, ws,
                           {0x01, static_cast<uint8_t>(n & 0xFF), static_cast<uint8_t>(n >> 8),
                            0x0B, 0x78, 0xB1, 0x20, 0xFB});
                emu.run_frame();
                ++runs;
                if (ws.size() != 2) { ++bad; why = "writes recorded != 2"; continue; }
                const BrasPos a = bras_oracle_pos(ws[0], kBrasNext), b = bras_oracle_pos(ws[1], kBrasNext);
                if (a.row == b.row && a.row >= 0 && a.row < 256) {
                    ++both_in_row;
                    if (a.x != b.x) ++two_cells;
                }
                std::string w;
                if (bras_check_fb(emu, ws, kBrasNext, w) != 0) { ++bad; if (why.empty()) why = fmt("s=%d gap=%d %s", s, gap, w.c_str()); }
            }
        }
        check("BRAS-44",
              "zxnext.vhd:3601-3605 - Next 28 MHz (D = 1): two OUTs a few T-states apart in one row give "
              "the oracle's splits (a cell apart or in one cell)",
              bad == 0 && both_in_row >= 4 && two_cells >= 1,
              fmt("runs=%d bad=%d both_in_row=%d two_cells=%d %s", runs, bad, both_in_row, two_cells, why.c_str()));
    }
    // BRAS-45 — Pentagon timing: the split is at a COLUMN, not a cell.
    {
        const BrasSweep sw = bras_sweep(emu, MachineType::PENTAGON, kBrasPentagon, 48 + 10, 0, 52, true, 10);
        bool column = false;
        for (int x : sw.xs) column |= (x % 16) != 0 && x > 0 && x < 640;
        check("BRAS-45",
              "zxula.vhd:443-448 - Pentagon timing samples every CLK_14 edge: the split lands on a column "
              "that is not a multiple of 16",
              sw.bad == 0 && sw.in_row >= 40 && column,
              fmt("runs=%d bad=%d in_row=%d column=%d %s", sw.runs, sw.bad, sw.in_row, column, sw.why.c_str()));
    }
}

struct BrasDma { size_t writes = 0; int bad = -1; bool increasing = false; int dma_state = 0; int64_t min_gap = 0; std::string why; };

// One DMA transfer of @p n bytes (colours 5,2,6,1 repeating up to 4 bytes; 5,2 alternating beyond) from
// 0x9000 to port 0xFE; the guest's ENABLE lands about raw line 41. @p wr4 0xCD = burst mode, 0xAD = continuous mode (R4 bits 6:5, dma.vhd:92,601).
BrasDma bras_dma_run(Emulator& emu, bool prescaler, uint8_t wr4, int n) {
    BrasDma r;
    bras_fresh(emu, MachineType::ZXN_ISSUE2);
    std::vector<uint8_t> colours;
    for (int i = 0; i < n; ++i) colours.push_back(n == 4 ? static_cast<uint8_t>("\x05\x02\x06\x01"[i]) : (i & 1 ? 2 : 5));
    for (int i = 0; i < n; ++i) emu.mmu().write(static_cast<uint16_t>(0x9000 + i), colours[i]);
    std::vector<uint8_t> dma = {0x7D, 0x00, 0x90, static_cast<uint8_t>(n & 0xFF), static_cast<uint8_t>(n >> 8), 0x14};
    if (prescaler) { dma.push_back(0x68); dma.push_back(0x21); dma.push_back(0x37); }
    else           dma.push_back(0x28);
    for (uint8_t b : {wr4, uint8_t{0xFE}, uint8_t{0x00}, uint8_t{0xCF}}) dma.push_back(b);
    nr_write_port(emu, 0x82, 0xFF);     // port 0x6B enabled (NR 0x82 b5)
    for (uint8_t b : dma) emu.port().out(0x6B, b);
    std::vector<uint8_t> pre(2300, 0x00);   // NOPs to about raw line 41
    for (uint8_t b : {0x01, 0x6B, 0x00, 0x3E, 0x87, 0xED, 0x79}) pre.push_back(static_cast<uint8_t>(b));
    std::vector<BrasWrite> ws;
    bras_start(emu, 0, {}, ws, pre);
    size_t k = 0;
    emu.port().add_io_observer([&emu, &ws, &colours, &k](uint16_t port, bool is_read) {
        if (is_read || (port & 1) != 0 || k >= colours.size()) return;
        ws.push_back({static_cast<int64_t>(emu.port_fe_write_time()) - static_cast<int64_t>(emu.current_frame_cycle()),
                      emu.clock().cpu_divisor(), colours[k++]});
    });
    emu.run_frame();
    r.writes = ws.size();
    r.dma_state = static_cast<int>(emu.dma().state());
    r.increasing = ws.size() == static_cast<size_t>(n);
    r.min_gap = 1 << 30;
    for (size_t i = 1; i < ws.size(); ++i) {
        const int64_t g = ws[i].e - ws[i - 1].e;
        if (g < r.min_gap) r.min_gap = g;
        r.increasing &= g >= ws[i].div;    // at least one CPU clock (one T-state) apart
    }
    if (n == 4) r.bad = ws.size() == 4 ? bras_check_fb(emu, ws, kBrasNext, r.why) : -1;
    else r.bad = 0;
    return r;
}

[[gnu::noinline]] static void test_bras_integration_dma_state(Emulator& emu) {
    set_group("BRAS-INT");
    // BRAS-46 — a DMA transfer to port 0xFE: each byte is a write at its own time in the burst.
    {
        const BrasDma r = bras_dma_run(emu, true, 0xCD, 4);
        check("BRAS-46",
              "zxnext.vhd:1829,1834,3587-3594 - a prescaled DMA burst to port 0xFE: four writes, each placed "
              "at its own time in the burst (strictly later each), the picture matching the oracle",
              r.bad == 0 && r.increasing, fmt("writes=%zu bad=%d increasing=%d dma_state=%d %s", r.writes, r.bad,
                                              r.increasing, r.dma_state, r.why.c_str()));
    }
    // BRAS-50 — the same without the prescaler: one execute_burst() moves every byte with no clock advance
    // between them, so only the burst mark can give each its own time. Continuous (0xAD) and burst (0xCD) modes.
    {
        const BrasDma a = bras_dma_run(emu, false, 0xAD, 4);   // continuous
        const BrasDma c = bras_dma_run(emu, false, 0xCD, 4);   // burst
        check("BRAS-50",
              "zxnext.vhd:1829,1834,3587-3594 - an unprescaled continuous-mode and burst-mode DMA transfer to port 0xFE: "
              "four writes at distinct strictly increasing times (at least one CPU clock apart), picture as the oracle",
              a.bad == 0 && a.increasing && c.bad == 0 && c.increasing,
              fmt("continuous: writes=%zu bad=%d inc=%d gap=%lld; burst: writes=%zu bad=%d inc=%d gap=%lld %s %s",
                  a.writes, a.bad, a.increasing, static_cast<long long>(a.min_gap), c.writes, c.bad, c.increasing,
                  static_cast<long long>(c.min_gap), a.why.c_str(), c.why.c_str()));
    }
    // BRAS-51 — the stress variant: 4096 alternating bytes in one unprescaled transfer.
    {
        const BrasDma r = bras_dma_run(emu, false, 0xAD, 4096);
        check("BRAS-51",
              "zxnext.vhd:1829,1834,3587-3594 - 4096 alternating bytes in one unprescaled continuous-mode DMA transfer to port "
              "0xFE: every write has its own, strictly later time",
              r.writes == 4096 && r.increasing,
              fmt("writes=%zu increasing=%d gap=%lld", r.writes, r.increasing, static_cast<long long>(r.min_gap)));
    }
    // BRAS-47 — a loaded state keeps the row start colours and no split.
    {
        bras_fresh(emu, MachineType::ZXN_ISSUE2);
        std::vector<BrasWrite> ws;
        bras_start(emu, (32 + 10) * kBrasNext.cpl / 32, {{20, false, 5}}, ws);
        emu.run_frame();
        const BrasPos p = ws.size() == 1 ? bras_oracle_pos(ws[0], kBrasNext) : BrasPos{-1, -1};
        const bool split = p.row == 10 && p.x > 0 && p.x < 640 && fb_pixel(emu, 10, 639) == emu_paper_argb(emu, 5)
                           && fb_pixel(emu, 10, 0) == emu_paper_argb(emu, 0);
        StateWriter measure;
        emu.save_state(measure);
        std::vector<uint8_t> buf(measure.position(), 0);
        StateWriter sw(buf.data(), buf.size());
        emu.save_state(sw);
        StateReader sr(buf.data(), buf.size());
        const bool loaded = emu.load_state(sr);
        emu.render_framebuffer_now();
        bool row_whole = true;
        for (int c = 0; c < 640; ++c) row_whole &= fb_pixel(emu, 10, c) == fb_pixel(emu, 10, 0);
        check("BRAS-47",
              "load_state() then a render: rows keep their start colours and no split of the saved frame "
              "survives (row 10 is one colour)",
              split && loaded && row_whole && fb_pixel(emu, 12, 0) == emu_paper_argb(emu, 5),
              fmt("split=%d loaded=%d row_whole=%d", split, loaded, row_whole));
    }
    // BRAS-52 — the saved row start colours (border_per_line) cross the stream at the right rows: a state saved
    // from one Emulator and loaded into a FRESH one returns rows 0 and 255 (and 224..255) with their colours.
    {
        bras_fresh(emu, MachineType::ZXN_ISSUE2);
        Ula& u = emu.ula();
        u.set_border(0);
        u.init_border_per_line();         // a frame start: no row fixed yet, live colour black
        u.border_write_at(1, -1, 0);      // strip row -1 starts black, then 1
        u.border_write_at(2, 0, 0);       // row 0 starts 1
        u.border_write_at(3, 224, 0);     // rows 1..224 start 2
        u.border_write_at(4, 230, 0);     // rows 225..230 start 3
        u.border_write_at(5, 255, 0);     // rows 231..255 start 4
        u.border_fix_rows_through(border_timing::kRowMax);
        StateWriter measure;
        emu.save_state(measure);
        std::vector<uint8_t> buf(measure.position(), 0);
        StateWriter sw(buf.data(), buf.size());
        emu.save_state(sw);
        Emulator fresh_emu;
        bool built = build_next_emulator(fresh_emu);
        bool loaded = false;
        if (built) {
            StateReader sr(buf.data(), buf.size());
            loaded = fresh_emu.load_state(sr);
        }
        int bad = 0;
        std::string first;
        for (int r = 0; r < 256; ++r) {
            if (!built || fresh_emu.ula().border_start(r) != emu.ula().border_start(r)) {
                if (bad++ == 0) first = fmt("row %d", r);
            }
        }
        const bool distinct = emu.ula().border_start(0) == 1 && emu.ula().border_start(1) == 2 &&
                              emu.ula().border_start(224) == 2 && emu.ula().border_start(225) == 3 &&
                              emu.ula().border_start(255) == 4;
        check("BRAS-52",
              "zxula.vhd:368-380 - the serialised row start colours are framebuffer rows 0..255: a fresh "
              "Emulator loading a saved state gets rows 0, 224..255 back with their colours",
              built && loaded && distinct && bad == 0,
              fmt("built=%d loaded=%d distinct=%d bad=%d %s starts %d %d %d %d %d", built, loaded, distinct, bad, first.c_str(),
                  emu.ula().border_start(0), emu.ula().border_start(1), emu.ula().border_start(224), emu.ula().border_start(225), emu.ula().border_start(255)));
    }
    // BRAS-49 — a split of one frame does not survive into the next: the second frame has no writes, so row 10
    // starts with the colour the first ended with and is that one colour from end to end.
    {
        bras_fresh(emu, MachineType::ZXN_ISSUE2);
        std::vector<BrasWrite> ws;
        bras_start(emu, (32 + 10) * kBrasNext.cpl / 32, {{4, false, 5}, {20, false, 3}}, ws);
        emu.run_frame();
        const bool two = ws.size() == 2 && bras_oracle_pos(ws[0], kBrasNext).row == 10 &&
                         bras_oracle_pos(ws[1], kBrasNext).row == 10 &&
                         bras_oracle_pos(ws[0], kBrasNext).x < bras_oracle_pos(ws[1], kBrasNext).x &&
                         bras_oracle_pos(ws[1], kBrasNext).x < 640;
        emu.run_frame();   // the CPU is halted: no write
        bool whole = true;
        for (int c = 0; c < 640; ++c) whole &= fb_pixel(emu, 10, c) == emu_paper_argb(emu, 3);
        check("BRAS-49",
              "zxula.vhd:368-380 - the frame start re-baselines the border: the splits of the previous "
              "frame are gone, row 10 of a frame with no write is the live colour end to end",
              two && whole, fmt("two=%d whole=%d", two, whole));
    }
}

[[gnu::noinline]] static void test_bras_integration_strip(Emulator& emu) {
    set_group("BRAS-INT");
    // BRAS-48 — full border on: the strips follow the splits. Rows outside the framebuffer
    // (raw line 24 = fb row -8) and the left strip of fb row 10; the window is the framebuffer.
    int runs = 0, bad = 0, bad_window = 0, strip_split = 0;
    std::string why;
    auto run = [&](int raw_line, int s) {
        bras_fresh(emu, MachineType::ZXN_ISSUE2);
        emu.set_full_border(true);
        std::vector<BrasWrite> ws;
        bras_start(emu, raw_line * kBrasNext.cpl / 32, {{s, false, 5}}, ws);
        emu.run_frame();
        ++runs;
        if (ws.size() != 1) { ++bad; why = "no write"; return; }
        int w = 0, h = 0;
        const uint32_t* p = emu.display_frame(w, h);
        const int lx = 32, top = 16;   // the window: 16 left, 24 right (HDMIW-03), 16 top
        if (w != 720 || h != 288) { ++bad; why = fmt("size %dx%d", w, h); return; }
        for (int r = 0; r < h; ++r) {
            for (int c = 0; c < w; ++c) {
                const int fr = r - top, fc = c - lx;
                const bool in_fb = fr >= 0 && fr < 256 && fc >= 0 && fc < 640;
                if (in_fb) {
                    if (p[static_cast<size_t>(r) * w + c] != fb_pixel(emu, fr, fc)) ++bad_window;
                    continue;
                }
                const uint32_t want = emu_paper_argb(emu, bras_oracle_colour(ws, kBrasNext, fr, fc));
                if (p[static_cast<size_t>(r) * w + c] != want) {
                    if (bad++ == 0) why = fmt("raw %d s=%d out(%d,%d) got 0x%08X want 0x%08X", raw_line, s, r, c,
                                              p[static_cast<size_t>(r) * w + c], want);
                }
            }
        }
        const BrasPos q = bras_oracle_pos(ws[0], kBrasNext);
        if ((q.row < 0 || q.row >= 256 || q.x < 0 || q.x >= 640) && q.row > -16 && q.row < 272) ++strip_split;
    };
    for (int s = 0; s <= 52; s += 4) run(24, s);
    for (int s = 0; s <= 12; ++s) run(32 + 10, s);
    check("BRAS-48",
          "zxula.vhd:368-380 - full border on: the strip rows above the framebuffer and the left strip of a "
          "framebuffer row follow the splits like the oracle; the in-window pixels are the framebuffer's",
          bad == 0 && bad_window == 0 && strip_split >= 10,
          fmt("runs=%d bad=%d bad_window=%d strip_split=%d %s", runs, bad, bad_window, strip_split, why.c_str()));
}

// ══════════════════════════════════════════════════════════════════════
// Group UBLD-INT — the ULA as Layer 2 blend colour with NR 0x68 bit 7 set
// VHDL: zxnext.vhd:7100-7101 (ula_mix_transparent: NR 0x14 match or clipped,
//       no ula_en_2) feeds blend 00 (:7142-7144); :7103 (ula_transparent,
//       which adds ula_en_2) feeds every other consumer.
// Colours by hand (zxnext.vhd:7201-7203, 7286-7338): Layer 2 0x49 = (2,2,3),
// ULA paper 0x92 = (4,4,5), border 0x6D = (3,3,3), NR 0x14 key 0xE3.
// ══════════════════════════════════════════════════════════════════════

namespace {
constexpr uint32_t UB_L2       = 0xFF49496Du;   // Layer 2 alone
constexpr uint32_t UB_ADD      = 0xFFDBDBFFu;   // 110: L2 + paper
constexpr uint32_t UB_SUB      = 0xFF24246Du;   // 111: L2 + paper - 5
constexpr uint32_t UB_ADD_BRD  = 0xFFB6B6DBu;   // 110: L2 + border
constexpr uint32_t UB_SUB_BRD  = 0xFF000024u;   // 111: L2 + border - 5
constexpr uint32_t UB_ULA      = 0xFF9292B6u;   // the ULA paper itself
constexpr uint32_t UB_FALLBACK = 0xFFFF0000u;   // NR 0x4A = 0xE0

constexpr int UB_ROW     = Renderer::DISP_Y + 20;    // a display row
constexpr int UB_PAPER_X = Renderer::DISP_X + 40;    // left half: paper 7
constexpr int UB_KEY_X   = Renderer::DISP_X + 400;   // right half: paper 5 (the key)
constexpr int UB_SIDE_X  = 10;                       // side border
constexpr int UB_TOP_ROW = 5;                        // top border
} // namespace

// Left half paper 7 (ULA palette 0x17 = 0x92), right half paper 5 (0x15 =
// the NR 0x14 key 0xE3), border 2 (0x12 = 0x6D), Layer 2 index 5 = 0x49,
// NR 0x4A = 0xE0. `wide` selects 320x256 Layer 2 (else 256x192).
static void ublend_fixture(Emulator& emu, bool wide = true) {
    ula_fixture(emu, 0x38);
    for (uint16_t addr = 0x5800; addr < 0x5B00; ++addr) {
        if ((addr & 31) >= 16) poke_bank5(emu, addr, 0x28);
    }
    pal8(emu, 0x00, 0x17, 0x92);
    pal8(emu, 0x00, 0x15, 0xE3);
    pal8(emu, 0x00, 0x12, 0x6D);
    pal8(emu, 0x10, 0x05, 0x49);
    nr_write_port(emu, 0x43, 0x00);
    emu.port().out(0xFE, 2);
    for (uint32_t a = 0; a < 5u * 16384u; ++a)
        emu.ram().write(24u * 16384u + a, 0x05);   // NR 0x12 bank 8
    if (wide) {
        nr_write_port(emu, 0x70, 0x10);
        for (uint8_t v : {0, 255, 0, 255}) nr_write_port(emu, 0x18, v);
    }
    nr_write_port(emu, 0x69, 0x80);
    nr_write_port(emu, 0x14, 0xE3);
    nr_write_port(emu, 0x4A, 0xE0);
}

// Set NR 0x15 (order in bits 4:2, LoRes in bit 7) and NR 0x68, render a frame.
static void ublend_frame(Emulator& emu, int order, uint8_t nr68, uint8_t nr15_extra = 0) {
    nr_write_port(emu, 0x15, static_cast<uint8_t>((order << 2) | nr15_extra));
    nr_write_port(emu, 0x68, nr68);
    emu.run_frame();
}

static void test_ubld_integration(Emulator& emu) {
    set_group("UBLD-INT");
    std::string d;

    // UBLD-01/02 — the ULA is off and its paper still is the blend colour.
    ublend_fixture(emu);
    ublend_frame(emu, 6, 0x80);
    {
        const uint32_t got = fb_pixel(emu, UB_ROW, UB_PAPER_X);
        check("UBLD-01", "order 110, blend 00, ULA off: opaque paper is added to Layer 2 "
              "(zxnext.vhd:7142-7144,7286-7298)",
              got == UB_ADD, fmt("got 0x%08X want 0x%08X", got, UB_ADD));
    }
    ublend_frame(emu, 7, 0x80);
    {
        const uint32_t got = fb_pixel(emu, UB_ROW, UB_PAPER_X);
        check("UBLD-02", "order 111, blend 00, ULA off: opaque paper enters the subtractive mix "
              "(zxnext.vhd:7142-7144,7314-7338)",
              got == UB_SUB, fmt("got 0x%08X want 0x%08X", got, UB_SUB));
    }

    // UBLD-03/04 — the border inside the window is a blend colour too (never clipped).
    ublend_frame(emu, 6, 0x80);
    {
        const uint32_t side = fb_pixel(emu, UB_ROW, UB_SIDE_X);
        const uint32_t top = fb_pixel(emu, UB_TOP_ROW, UB_PAPER_X);
        check("UBLD-03", "order 110, blend 00, ULA off: side and top border are added to Layer 2 "
              "(zxnext.vhd:7100; zxula.vhd:415,562)",
              side == UB_ADD_BRD && top == UB_ADD_BRD,
              fmt("side 0x%08X top 0x%08X want 0x%08X", side, top, UB_ADD_BRD));
    }
    ublend_frame(emu, 7, 0x80);
    {
        const uint32_t side = fb_pixel(emu, UB_ROW, UB_SIDE_X);
        const uint32_t top = fb_pixel(emu, UB_TOP_ROW, UB_PAPER_X);
        check("UBLD-04", "order 111, blend 00, ULA off: side and top border enter the subtractive "
              "mix (zxnext.vhd:7100; zxula.vhd:415,562)",
              side == UB_SUB_BRD && top == UB_SUB_BRD,
              fmt("side 0x%08X top 0x%08X want 0x%08X", side, top, UB_SUB_BRD));
    }

    // UBLD-05 — paper of the NR 0x14 colour stays out of the mix: no "minus 5".
    {
        ublend_frame(emu, 6, 0x80);
        const uint32_t add = fb_pixel(emu, UB_ROW, UB_KEY_X);
        ublend_frame(emu, 7, 0x80);
        const uint32_t sub = fb_pixel(emu, UB_ROW, UB_KEY_X);
        check("UBLD-05", "orders 110/111, blend 00, ULA off: paper matching NR 0x14 leaves Layer 2 "
              "as it is (zxnext.vhd:7100,7314)",
              add == UB_L2 && sub == UB_L2,
              fmt("110 0x%08X 111 0x%08X want 0x%08X", add, sub, UB_L2));
    }

    // UBLD-06 — NR 0x1A still clips the hidden ULA; the border is never clipped.
    {
        ublend_fixture(emu);
        for (uint8_t v : {100, 101, 0, 191}) nr_write_port(emu, 0x1A, v);
        ublend_frame(emu, 6, 0x80);
        const uint32_t add = fb_pixel(emu, UB_ROW, UB_PAPER_X);
        const uint32_t add_b = fb_pixel(emu, UB_ROW, UB_SIDE_X);
        ublend_frame(emu, 7, 0x80);
        const uint32_t sub = fb_pixel(emu, UB_ROW, UB_PAPER_X);
        const uint32_t sub_b = fb_pixel(emu, UB_ROW, UB_SIDE_X);
        check("UBLD-06", "orders 110/111, ULA off, NR 0x1A clip: clipped paper is not mixed, the "
              "border of the same row is (zxnext.vhd:7100; zxula.vhd:562)",
              add == UB_L2 && sub == UB_L2 && add_b == UB_ADD_BRD && sub_b == UB_SUB_BRD,
              fmt("paper 0x%08X/0x%08X border 0x%08X/0x%08X", add, sub, add_b, sub_b));
    }

    // UBLD-07 — a LoRes pixel is the ULA slot, so it is the blend colour too.
    {
        ublend_fixture(emu, false);
        for (uint32_t a = 0; a < 0x4000; ++a)
            emu.mmu().bank5_vram()[a] = 0x99;
        pal8(emu, 0x00, 0x99, 0x92);
        nr_write_port(emu, 0x43, 0x00);
        ublend_frame(emu, 6, 0x80, 0x80);
        const uint32_t add = fb_pixel(emu, UB_ROW, UB_PAPER_X);
        ublend_frame(emu, 7, 0x80, 0x80);
        const uint32_t sub = fb_pixel(emu, UB_ROW, UB_PAPER_X);
        check("UBLD-07", "orders 110/111, blend 00, ULA off, LoRes on: the LoRes pixel is the blend "
              "colour (zxnext.vhd:6980-6981,7100)",
              add == UB_ADD && sub == UB_SUB,
              fmt("110 0x%08X 111 0x%08X", add, sub));
    }

    // UBLD-08/09/10 — the other blends use ula_transparent, which ULA off raises.
    struct OnOff { uint32_t on6, off6, on7, off7; };
    auto on_off = [&](uint8_t blend) {
        ublend_fixture(emu);
        OnOff r{};
        ublend_frame(emu, 6, static_cast<uint8_t>(blend));
        r.on6 = fb_pixel(emu, UB_ROW, UB_PAPER_X);
        ublend_frame(emu, 6, static_cast<uint8_t>(0x80 | blend));
        r.off6 = fb_pixel(emu, UB_ROW, UB_PAPER_X);
        ublend_frame(emu, 7, static_cast<uint8_t>(blend));
        r.on7 = fb_pixel(emu, UB_ROW, UB_PAPER_X);
        ublend_frame(emu, 7, static_cast<uint8_t>(0x80 | blend));
        r.off7 = fb_pixel(emu, UB_ROW, UB_PAPER_X);
        d = fmt("110 on 0x%08X off 0x%08X, 111 on 0x%08X off 0x%08X",
                r.on6, r.off6, r.on7, r.off7);
        return r;
    };
    {
        const OnOff r = on_off(0x20);
        check("UBLD-08", "orders 110/111, blend 01: the ULA shows on top when on and is gone when "
              "off (zxnext.vhd:7163-7176)",
              r.on6 == UB_ULA && r.off6 == UB_L2 && r.on7 == UB_ULA && r.off7 == UB_L2, d);
    }
    {
        const OnOff r = on_off(0x40);
        check("UBLD-09", "orders 110/111, blend 10: ULA on is blended, off leaves Layer 2 "
              "(zxnext.vhd:7149-7151,7115)",
              r.on6 == UB_ADD && r.off6 == UB_L2 && r.on7 == UB_SUB && r.off7 == UB_L2, d);
    }
    {
        const OnOff r = on_off(0x60);
        check("UBLD-10", "orders 110/111, blend 11: the ULA shows over the mix when on and is gone "
              "when off (zxnext.vhd:7156-7162)",
              r.on6 == UB_ULA && r.off6 == UB_L2 && r.on7 == UB_ULA && r.off7 == UB_L2, d);
    }

    // UBLD-11 — blend 00 with Layer 2 off: the ULA never shows by itself.
    {
        ublend_fixture(emu);
        nr_write_port(emu, 0x69, 0x00);
        int bad = 0;
        for (int order : {6, 7}) {
            for (uint8_t nr68 : {0x00, 0x80}) {
                ublend_frame(emu, order, nr68);
                if (fb_pixel(emu, UB_ROW, UB_PAPER_X) != UB_FALLBACK) ++bad;
                if (fb_pixel(emu, UB_ROW, UB_SIDE_X) != UB_FALLBACK) ++bad;
            }
        }
        check("UBLD-11", "orders 110/111, blend 00, Layer 2 off, ULA on and off: paper and border "
              "show the NR 0x4A fallback (zxnext.vhd:7300-7352)",
              bad == 0, fmt("bad=%d", bad));
    }

    // UBLD-12/13/14 — Copper switches NR 0x68 bit 7 on at cvc 60 of each frame.
    auto split = [&](int order, uint8_t blend) {
        ublend_fixture(emu);
        nr_write_port(emu, 0x15, static_cast<uint8_t>(order << 2));
        copper_run(emu, {cu_move(0x68, blend), cu_wait(kSplitCvc),
                         cu_move(0x68, static_cast<uint8_t>(0x80 | blend)), CU_HALT});
        emu.run_frame();
        emu.run_frame();
    };
    constexpr int kBottom = Renderer::DISP_Y + Renderer::DISP_H;
    {
        split(6, 0x00);
        const bool col = column_ok(emu, UB_PAPER_X, Renderer::DISP_Y, kBottom,
                                   [](int) { return UB_ADD; }, d);
        const uint8_t nr68 = emu.nextreg().read(0x68);
        check("UBLD-12", "order 110, blend 00, Copper turns the ULA off mid-frame: the blend does "
              "not change on any display row (zxnext.vhd:6809,7142-7144)",
              col && (nr68 & 0x80), d + fmt(" nr68=0x%02X", nr68));
    }
    {
        split(7, 0x00);
        const bool col = column_ok(emu, UB_PAPER_X, Renderer::DISP_Y, kBottom,
                                   [](int) { return UB_SUB; }, d);
        const uint8_t nr68 = emu.nextreg().read(0x68);
        check("UBLD-13", "order 111, blend 00, Copper turns the ULA off mid-frame: the blend does "
              "not change on any display row (zxnext.vhd:6809,7142-7144)",
              col && (nr68 & 0x80), d + fmt(" nr68=0x%02X", nr68));
    }
    {
        bool ok = true;
        std::string both;
        for (int order : {6, 7}) {
            split(order, 0x60);
            ok = column_ok(emu, UB_PAPER_X, Renderer::DISP_Y, kBottom,
                           [](int row) { return row < kSplitRow ? UB_ULA : UB_L2; }, d) && ok;
            both += d + "; ";
        }
        check("UBLD-14", "orders 110/111, blend 11, same Copper split: the ULA shows above the "
              "split row and Layer 2 from it (zxnext.vhd:6809,7103,7159-7162)",
              ok, both);
    }

    // UBLD-15 — orders 000..101: the ULA off is absent.
    {
        int bad = 0;
        for (int l2_on = 0; l2_on < 2; ++l2_on) {
            ublend_fixture(emu);
            nr_write_port(emu, 0x69, l2_on ? 0x80 : 0x00);
            const uint32_t want = l2_on ? UB_L2 : UB_FALLBACK;
            for (int order = 0; order < 6; ++order) {
                ublend_frame(emu, order, 0x80);
                if (fb_pixel(emu, UB_ROW, UB_PAPER_X) != want) ++bad;
                if (fb_pixel(emu, UB_ROW, UB_SIDE_X) != want) ++bad;
            }
        }
        check("UBLD-15", "orders 000..101, ULA off, Layer 2 on and off: paper and border pixels "
              "are Layer 2 or the fallback (zxnext.vhd:7103,7218-7284)",
              bad == 0, fmt("bad=%d", bad));
    }
}

int main() {
    std::printf("Compositor Subsystem Integration Tests\n");
    std::printf("=======================================\n\n");

    Emulator emu;
    if (!build_next_emulator(emu)) {
        std::printf("FATAL: could not construct Emulator\n");
        return 1;
    }
    std::printf("  Emulator constructed (ZXN_ISSUE2)\n\n");

    test_udis_integration(emu);
    std::printf("  Group: UDIS-INT — done\n");

    test_pff_integration(emu);
    std::printf("  Group: PFF-INT — done\n");

    test_plrs_integration(emu);
    std::printf("  Group: PLRS-INT — done\n");

    test_eof255_integration(emu);
    std::printf("  Group: EOF255-INT — done\n");

    test_srst_integration(emu);
    std::printf("  Group: SRST-INT — done\n");

    test_trb_integration(emu);
    std::printf("  Group: TRB-INT — done\n");

    test_fbrd_integration(emu);
    std::printf("  Group: FBRD-INT — done\n");

    test_bras_integration_grid(emu);
    test_bras_integration_machines(emu);
    test_bras_integration_dma_state(emu);
    test_bras_integration_strip(emu);
    std::printf("  Group: BRAS-INT — done\n");

    test_ubld_integration(emu);
    std::printf("  Group: UBLD-INT — done\n");

    std::printf("\n=======================================\n");
    std::printf("Total: %4d  Passed: %4d  Failed: %4d  Skipped: %4zu\n",
                g_total + static_cast<int>(g_skipped.size()),
                g_pass, g_fail, g_skipped.size());

    // Per-group breakdown.
    std::printf("\nPer-group breakdown (live rows only):\n");
    std::string last;
    int gp = 0, gf = 0;
    for (const auto& r : g_results) {
        if (r.group != last) {
            if (!last.empty())
                std::printf("  %-22s %d/%d\n", last.c_str(), gp, gp + gf);
            last = r.group;
            gp   = gf = 0;
        }
        if (r.passed) ++gp; else ++gf;
    }
    if (!last.empty())
        std::printf("  %-22s %d/%d\n", last.c_str(), gp, gp + gf);

    if (!g_skipped.empty()) {
        std::printf("\nSkipped plan rows:\n");
        for (const auto& s : g_skipped) {
            std::printf("  %-22s %s\n", s.id.c_str(), s.reason.c_str());
        }
        std::printf("  (%zu skipped)\n", g_skipped.size());
    }

    return g_fail > 0 ? 1 : 0;
}
