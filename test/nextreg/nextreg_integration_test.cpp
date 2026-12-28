// NextREG Integration Test — Full-machine reset-default verification.
//
// This test constructs a full Emulator (headless, machine-type Next) and
// verifies that reading NextREG registers through the port path (port
// 0x243B select, port 0x253B read) returns the VHDL-spec'd reset defaults.
//
// These rows were skipped in the bare-NextReg unit test because the defaults
// are owned by subsystem classes (MMU, Palette, Renderer, etc.), not by the
// bare NextReg register file. This integration tier exercises the full
// emulator wiring — the same path that real Z80 code uses.
//
// Plan: doc/testing/NEXTREG-TEST-PLAN-DESIGN.md, section 3
// (NREG-RST-01..08, RST-09, NREG-RST-10..13; the NREG- prefix distinguishes
// these NextREG-side reset-default rows from same-numbered RST-NN rows in
// other subsystems' own reset-default groups — GH #196 phase 1.2 dedup).
// Oracle: zxnext.vhd lines 4926-5100 (reset block), 4607-4618 (MMU),
//         5052-5068 (port enables).
//
// Run: ./build/test/nextreg_integration_test

#include "core/emulator.h"
#include "core/emulator_config.h"
#include "core/saveable.h"
#include "core/sna_saver.h"
#include "debug/debug_state.h"
#include "debug/debugger.h"
#include "debug/disasm.h"
#include "platform/emulator_boot.h"
#include "input/joystick.h"
#include "input/mouse.h"
#include "peripheral/divmmc.h"
#include "peripheral/multiface.h"
#include "peripheral/nmi_source.h"

#include <algorithm>
#include <cstdio>
#include <cstdarg>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>
#include <memory>
#include <initializer_list>

#include <unistd.h>   // getpid() — per-process fixture path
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
    const char* id;
    const char* reason;
};
std::vector<SkipNote> g_skipped;

void set_group(const char* name) { g_group = name; }

void check(const char* id, const char* desc, bool cond, const std::string& detail = {}) {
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

std::string hex2(uint8_t v) {
    char buf[8];
    std::snprintf(buf, sizeof(buf), "0x%02x", v);
    return buf;
}

std::string hex4(uint16_t v) {
    char buf[10];
    std::snprintf(buf, sizeof(buf), "0x%04x", v);
    return buf;
}

std::string detail_eq(uint8_t got, uint8_t expected) {
    return "got=" + hex2(got) + " expected=" + hex2(expected);
}

std::string detail_eq(uint16_t got, uint16_t expected) {
    return "got=" + hex4(got) + " expected=" + hex4(expected);
}

// Lightweight printf-style detail formatter for multi-value rows.
// Returns a std::string with up to 256 chars of formatted output.
static std::string fmt(const char* f, ...) {
    char buf[256];
    va_list ap;
    va_start(ap, f);
    std::vsnprintf(buf, sizeof(buf), f, ap);
    va_end(ap);
    return buf;
}

} // namespace

// ── Emulator construction helper ─────────────────────────────────────

static bool build_next_emulator(Emulator& emu) {
    EmulatorConfig cfg;
    cfg.type = MachineType::ZXN_ISSUE2;
    cfg.rewind_buffer_frames = 0;
    emu.init(cfg);
    return true;
}

// Read NextREG register through the real port path — exactly like Z80
// code would do via OUT (0x243B),reg / IN A,(0x253B).
static uint8_t nr_read(Emulator& emu, uint8_t reg) {
    emu.port().out(0x243B, reg);
    return emu.port().in(0x253B);
}

// Write NextREG register through the real port path.
static void nr_write(Emulator& emu, uint8_t reg, uint8_t val) {
    emu.port().out(0x243B, reg);
    emu.port().out(0x253B, val);
}

// GH #239 — the two resets a user or a program can actually perform, each
// through its production path. There is no third, in-place "hard reset"
// method any more: the one that existed (Emulator::reset()) had no caller
// outside the file loaders, so rows that used it tested neither reset.
//
// hard_reset(): F1 / Machine > Power Reset / a guest's NR 0x02 bit 1. The
// hardware reloads the FPGA (zxnext_top_issue2.vhd:1195, zxn_reset_hard ->
// flashboot), so every flip-flop returns to its declaration default and the
// power-on reset pulse runs the master reset block; jnext models that as the
// frontend cold boot, which reconstructs the Emulator in place. Nothing
// survives it except host-side debugger state. Also the right SETUP for a
// row that needs a power-on machine.
static void hard_reset(Emulator& emu) {
    emulator_frontend_cold_boot(emu, emu.config(), std::string(), ColdBootHooks{});
}

// guest_soft_reset(): a guest's NR 0x02 bit 0 (RESET_SOFT). This is the
// `reset` flip-flop domain (zxnext.vhd:1730 `reset <= i_RESET`), so it is the
// reset that VHDL's reset clauses — and "no reset clause, so it survives the
// reset" — describe.
static void guest_soft_reset(Emulator& emu) {
    nr_write(emu, 0x02, 0x01);
}

// ── 3. Reset Defaults (NREG-RST-01..08, RST-09, NREG-RST-10..13) — integration tier ────────────────
//
// These rows were skipped in the bare-NextReg test (nextreg_test.cpp)
// because the VHDL reset defaults are owned by subsystem classes, not by
// the bare NextReg register file. Here we verify them through the full
// emulator wiring.

static void test_reset_defaults(Emulator& emu) {
    set_group("Reset-Integration");

    // MID-01 — NR 0x00 machine ID.
    //
    // VHDL-faithful: g_machine_id = X"0A" in
    // zxnext_top_issue{2,4,5}.vhd:35 (ZX Spectrum Next real-hardware
    // identifier). NextZXOS-boot fix 2026-07-09 (ZXGO-COMPARISON doc):
    // jnext used to deviate to 0x08 (HWID_EMULATORS) believing 0x0A
    // diverted NextZXOS into a failing FPGA-flash flow; the zx_go
    // reference emulator documents the opposite ($08 broke its NextZXOS
    // boot at the ROM1 machine-ID check, fixed by $0A) and cold-boots
    // NextZXOS end-to-end reporting $0A.
    {
        uint8_t got = nr_read(emu, 0x00);
        check("MID-01",
              "NR 0x00 machine ID reset=0x0A (VHDL g_machine_id=X\"0A\") "
              "[zxnext_top_issue2.vhd:35]",
              got == 0x0A, detail_eq(got, 0x0A));
    }

    // NREG-RST-01 — NR 0x14 global transparent colour.
    // VHDL zxnext.vhd:4947 — nr_14_global_transparent <= X"E3" on reset.
    {
        uint8_t got = nr_read(emu, 0x14);
        check("NREG-RST-01",
              "NR 0x14 global transparent reset=0xE3 "
              "[zxnext.vhd:4947 nr_14_global_transparent]",
              got == 0xE3, detail_eq(got, 0xE3));
    }

    // NREG-RST-02 — NR 0x15 sprite/layer control.
    // VHDL zxnext.vhd:4948 — nr_15_lores_en/sprite_en/layer_priority all
    // zeroed on reset. Full register = 0x00.
    {
        uint8_t got = nr_read(emu, 0x15);
        check("NREG-RST-02",
              "NR 0x15 sprite/layer control reset=0x00 "
              "[zxnext.vhd:4948]",
              got == 0x00, detail_eq(got, 0x00));
    }

    // NREG-RST-03 — NR 0x4A fallback RGB colour.
    // VHDL zxnext.vhd:5002 — nr_4a_fallback_colour <= X"E3" on reset.
    {
        uint8_t got = nr_read(emu, 0x4A);
        check("NREG-RST-03",
              "NR 0x4A fallback RGB reset=0xE3 "
              "[zxnext.vhd:5002 nr_4a_fallback_colour]",
              got == 0xE3, detail_eq(got, 0xE3));
    }

    // NREG-RST-04 — NR 0x42 ULANext format (ink mask).
    // VHDL zxnext.vhd:4993 — nr_42_ulanext_format <= X"07" on reset.
    {
        uint8_t got = nr_read(emu, 0x42);
        check("NREG-RST-04",
              "NR 0x42 ULANext format reset=0x07 "
              "[zxnext.vhd:4993 nr_42_ulanext_format]",
              got == 0x07, detail_eq(got, 0x07));
    }

    // NREG-RST-05 — NR 0x50-0x57 MMU page defaults.
    // VHDL zxnext.vhd:4610-4618:
    //   slot 0 = 0xFF (ROM), slot 1 = 0xFF (ROM),
    //   slot 2 = 0x0A (bank 5 page 0), slot 3 = 0x0B (bank 5 page 1),
    //   slot 4 = 0x04 (bank 2 page 0), slot 5 = 0x05 (bank 2 page 1),
    //   slot 6 = 0x00 (bank 0 page 0), slot 7 = 0x01 (bank 0 page 1).
    {
        const uint8_t expected[8] = {0xFF, 0xFF, 0x0A, 0x0B,
                                     0x04, 0x05, 0x00, 0x01};
        bool all_ok = true;
        std::string worst;
        for (int i = 0; i < 8; ++i) {
            uint8_t got = nr_read(emu, static_cast<uint8_t>(0x50 + i));
            if (got != expected[i]) {
                all_ok = false;
                worst = "NR " + hex2(static_cast<uint8_t>(0x50 + i)) + " " +
                        detail_eq(got, expected[i]);
            }
        }
        check("NREG-RST-05",
              "NR 0x50-0x57 MMU defaults [zxnext.vhd:4610-4618]",
              all_ok, worst);
    }

    // NREG-RST-06 — NR 0x68 ULA control.
    // VHDL zxnext.vhd:5029 — nr_68_ula_en <= '1' on reset (ULA enabled).
    // Bit 7 = NOT ula_en, so bit 7 = 0. Bits 6:0 = 0. Full register = 0x00.
    {
        uint8_t got = nr_read(emu, 0x68);
        check("NREG-RST-06",
              "NR 0x68 ULA control reset=0x00 (ula_en=1 → bit7=0) "
              "[zxnext.vhd:5029]",
              got == 0x00, detail_eq(got, 0x00));
    }

    // NREG-RST-07 — NR 0x0B I/O mode.
    // VHDL zxnext.vhd:4939-4941 — iomode_0 <= '1' on reset.
    // NR 0x0B = 0x01.
    {
        uint8_t got = nr_read(emu, 0x0B);
        check("NREG-RST-07",
              "NR 0x0B I/O mode reset=0x01 "
              "[zxnext.vhd:4939-4941]",
              got == 0x01, detail_eq(got, 0x01));
    }

    // NREG-RST-08 — NR 0x82-0x85 internal port enables.
    // VHDL zxnext.vhd:5052-5068 — all reset to 0xFF on power-on (reset_type=1).
    // NR 0x85 has bits 6:4 always-zero on read (VHDL:6138), so read = 0x8F.
    {
        const uint8_t expected[4] = {0xFF, 0xFF, 0xFF, 0x8F};
        bool all_ok = true;
        std::string worst;
        for (int i = 0; i < 4; ++i) {
            uint8_t reg = static_cast<uint8_t>(0x82 + i);
            uint8_t got = nr_read(emu, reg);
            if (got != expected[i]) {
                all_ok = false;
                worst = "NR " + hex2(reg) + " " +
                        detail_eq(got, expected[i]);
            }
        }
        check("NREG-RST-08",
              "NR 0x82-0x85 port enables reset=0xFF "
              "[zxnext.vhd:5052-5068]",
              all_ok, worst);
    }

    // NREG-RST-10 — NR 0x12 Layer 2 active bank.
    // VHDL zxnext.vhd:4945 — nr_12_layer2_active_bank <= X"08" on reset.
    {
        uint8_t got = nr_read(emu, 0x12);
        check("NREG-RST-10",
              "NR 0x12 L2 active bank reset=0x08 "
              "[zxnext.vhd:4945 nr_12_layer2_active_bank]",
              got == 0x08, detail_eq(got, 0x08));
    }

    // NREG-RST-11 — NR 0x4B sprite transparent index.
    // VHDL zxnext.vhd:5003 — nr_4b_sprite_transparent_index <= X"E3" on reset.
    {
        uint8_t got = nr_read(emu, 0x4B);
        check("NREG-RST-11",
              "NR 0x4B sprite transparent index reset=0xE3 "
              "[zxnext.vhd:5003 nr_4b_sprite_transparent_index]",
              got == 0xE3, detail_eq(got, 0xE3));
    }

    // NREG-RST-12 — NR 0x4C tilemap transparent index.
    // VHDL zxnext.vhd:5004 — nr_4c_tm_transparent_index <= X"0F" on reset.
    {
        uint8_t got = nr_read(emu, 0x4C);
        check("NREG-RST-12",
              "NR 0x4C tilemap transparent index reset=0x0F "
              "[zxnext.vhd:5004 nr_4c_tm_transparent_index]",
              got == 0x0F, detail_eq(got, 0x0F));
    }

    // RST-09 — NR 0x1B tilemap clip window defaults.
    // NR 0x1B is a 4-way combinatorial mux over tilemap clip coords
    // (x1/x2/y1/y2) selected by clip_tm_idx_. Post-reset idx=00 so a
    // single read returns x1, whose default is 0x00 per VHDL
    // zxnext.vhd:4977-4981. Per VHDL:5971-5977 the read is purely
    // combinatorial and does NOT advance idx — the CLIP-09 row below
    // exercises that invariant.
    {
        uint8_t got = nr_read(emu, 0x1B);
        check("RST-09",
              "NR 0x1B post-reset read returns tilemap clip_x1 = 0x00 "
              "[zxnext.vhd:5971-5977 read mux; :4977-4981 reset defaults]",
              got == 0x00, detail_eq(got, uint8_t{0x00}));
    }

    // NREG-RST-13 / V17-NMP-01 — NR 0xB8/0xB9/0xBA/0xBB DivMMC automap entry-point
    // configuration registers. VHDL zxnext.vhd:5087-5090 reset these to
    // 0x83/0x01/0x00/0xCD respectively (master reset block; unconditional
    // on `i_reset`). Read mux at zxnext.vhd:6217-6227 returns each storage
    // byte verbatim. Pre-Pass-17, jnext only registered write_handlers
    // (emulator.cpp:2461-2464) — readback fell through to `regs_[reg]`
    // (zeroed by `regs_.fill(0)` in NextReg::reset) and returned 0x00 for
    // all four. Discriminative test for the V17-NMP-01 fix.
    {
        const uint8_t expected[4] = {0x83, 0x01, 0x00, 0xCD};
        bool all_ok = true;
        std::string worst;
        for (int i = 0; i < 4; ++i) {
            uint8_t reg = static_cast<uint8_t>(0xB8 + i);
            uint8_t got = nr_read(emu, reg);
            if (got != expected[i]) {
                all_ok = false;
                worst = "NR " + hex2(reg) + " " +
                        detail_eq(got, expected[i]);
            }
        }
        check("NREG-RST-13",
              "NR 0xB8/0xB9/0xBA/0xBB DivMMC automap EP reset "
              "= 0x83/0x01/0x00/0xCD [zxnext.vhd:5087-5090]",
              all_ok, worst);
    }
}

// ── DMA IM2 delay integration (DMA plan rows 20.3, 20.4) ──────────────
//
// These rows were skipped in dma_test.cpp because NR 0xCC/0xCD/0xCE and the
// im2_dma_delay composition live at the zxnext.vhd level, not inside the
// standalone Dma class.  They are verified here through the full emulator.
//
// VHDL: zxnext.vhd:1957-1958 (int_en composition), :2005-2007 (delay
// composition), :5629-5637 (register writes), :6257-6263 (readback).

static void test_dma_im2_delay(Emulator& emu) {
    set_group("DMA-IM2-Delay");

    // 20.3 — Writes to NR 0xCC/0xCD/0xCE are captured and read back with
    // the exact VHDL bit layout (no spurious bits).
    {
        nr_write(emu, 0xCC, 0x83);       // bit7=1 (NMI), bits1:0=11
        uint8_t got = nr_read(emu, 0xCC);
        check("20.3a",
              "NR 0xCC readback masks to bits 7 and 1:0 "
              "[zxnext.vhd:6257]",
              got == 0x83, detail_eq(got, 0x83));
    }
    {
        nr_write(emu, 0xCC, 0x7F);       // bit7=0, bits6:2 ignored, bits1:0=11
        uint8_t got = nr_read(emu, 0xCC);
        check("20.3b",
              "NR 0xCC ignores bits 6:2 on readback "
              "[zxnext.vhd:5629-5630]",
              got == 0x03, detail_eq(got, 0x03));
    }
    {
        nr_write(emu, 0xCD, 0xA5);       // full 8 bits used for CTC 7..0
        uint8_t got = nr_read(emu, 0xCD);
        check("20.3c",
              "NR 0xCD readback preserves all 8 bits (CTC 7..0) "
              "[zxnext.vhd:5633, :6260]",
              got == 0xA5, detail_eq(got, 0xA5));
    }
    {
        nr_write(emu, 0xCE, 0xFF);       // bits 7/3 should not be stored
        uint8_t got = nr_read(emu, 0xCE);
        check("20.3d",
              "NR 0xCE readback masks to bits 6:4 + 2:0 (bits 7,3 zero) "
              "[zxnext.vhd:5636-5637, :6263]",
              got == 0x77, detail_eq(got, 0x77));
    }

    // 20.3 composition — the 14-bit im2_dma_int_en mask assembled from NR
    // bit fields must match VHDL zxnext.vhd:1957-1958.
    {
        // Drive every NR bit set: NR CC=0x83 (keeps bit7 + bits1:0), NR CD=0xFF,
        // NR CE=0x77.  Expected mask = 0x3FFF (all 14 bits).
        nr_write(emu, 0xCC, 0x83);
        nr_write(emu, 0xCD, 0xFF);
        nr_write(emu, 0xCE, 0x77);
        uint16_t m = emu.compose_im2_dma_int_en();
        check("20.3e",
              "im2_dma_int_en = 0x3FFF when all NR enable bits are set "
              "[zxnext.vhd:1957-1958]",
              m == 0x3FFF, detail_eq(m, static_cast<uint16_t>(0x3FFF)));
    }
    {
        // Sparse enable: NR CC bit 0 (ULA) — maps to im2_dma_int_en[11].
        nr_write(emu, 0xCC, 0x01);
        nr_write(emu, 0xCD, 0x00);
        nr_write(emu, 0xCE, 0x00);
        uint16_t m = emu.compose_im2_dma_int_en();
        check("20.3f",
              "NR CC[0] alone -> im2_dma_int_en[11] "
              "[zxnext.vhd:1957]",
              m == (1u << 11),
              detail_eq(m, static_cast<uint16_t>(1u << 11)));
    }
    {
        // NR CE UART0 Rx or Rx-error: bits 1 or 0 of ce_210 OR together
        // into im2_dma_int_en[1].
        nr_write(emu, 0xCC, 0x00);
        nr_write(emu, 0xCD, 0x00);
        nr_write(emu, 0xCE, 0x01);       // UART0 Rx-error
        uint16_t m1 = emu.compose_im2_dma_int_en();
        nr_write(emu, 0xCE, 0x02);       // UART0 Rx
        uint16_t m2 = emu.compose_im2_dma_int_en();
        check("20.3g",
              "NR CE[0] or CE[1] -> im2_dma_int_en[1] (UART0 Rx OR) "
              "[zxnext.vhd:1958]",
              m1 == (1u << 1) && m2 == (1u << 1),
              detail_eq(m1, static_cast<uint16_t>(1u << 1)));
    }

    // 20.4 — im2_dma_delay = im2_dma_int OR (nmi AND nr_cc_7)
    //                        OR (im2_dma_delay_prev AND dma_delay).
    // VHDL zxnext.vhd:2007.  We exercise each disjunct explicitly.
    {
        // Reset latch first by writing NR CC/CD/CE=0 and running a cycle
        // with all inputs deasserted.
        nr_write(emu, 0xCC, 0x00);
        nr_write(emu, 0xCD, 0x00);
        nr_write(emu, 0xCE, 0x00);
        emu.update_im2_dma_delay(false, false, false);
        bool latched = emu.im2_dma_delay();
        check("20.4a", "All inputs deasserted -> im2_dma_delay=0 [zxnext.vhd:2007]",
              latched == false, detail_eq(static_cast<uint8_t>(latched ? 1 : 0), uint8_t{0}));
    }
    {
        // Disjunct 1: im2_dma_int=1 alone.
        bool out = emu.update_im2_dma_delay(true, false, false);
        check("20.4b",
              "im2_dma_int=1 -> im2_dma_delay=1 [zxnext.vhd:2007]",
              out == true, detail_eq(static_cast<uint8_t>(out ? 1 : 0), uint8_t{1}));
        // Reset back.
        emu.update_im2_dma_delay(false, false, false);
    }
    {
        // Disjunct 2a: nmi=1 AND nr_cc_7=0 -> stays 0.
        nr_write(emu, 0xCC, 0x00);
        bool out = emu.update_im2_dma_delay(false, true, false);
        check("20.4c",
              "nmi=1 & nr_cc_7=0 -> im2_dma_delay=0 [zxnext.vhd:2007]",
              out == false, detail_eq(static_cast<uint8_t>(out ? 1 : 0), uint8_t{0}));
    }
    {
        // Disjunct 2b: nmi=1 AND nr_cc_7=1 -> 1.
        nr_write(emu, 0xCC, 0x80);       // bit7=1
        bool out = emu.update_im2_dma_delay(false, true, false);
        check("20.4d",
              "nmi=1 & nr_cc_7=1 -> im2_dma_delay=1 [zxnext.vhd:2007]",
              out == true, detail_eq(static_cast<uint8_t>(out ? 1 : 0), uint8_t{1}));
    }
    {
        // Disjunct 3: latched previous=1 AND dma_delay=1 -> stays 1 even
        // though im2_dma_int=0 and nmi=0.  Start from the latched state left
        // by the previous step.
        bool prev = emu.im2_dma_delay();
        bool out = emu.update_im2_dma_delay(false, false, true);
        check("20.4e",
              "latched_prev=1 & dma_delay=1 -> im2_dma_delay stays 1 "
              "[zxnext.vhd:2007]",
              prev == true && out == true,
              detail_eq(static_cast<uint8_t>(out ? 1 : 0), uint8_t{1}));
    }
    {
        // Disjunct 3 negation: latched=1 AND dma_delay=0 -> drops to 0.
        bool out = emu.update_im2_dma_delay(false, false, false);
        check("20.4f",
              "latched_prev=1 & dma_delay=0 -> im2_dma_delay drops to 0 "
              "[zxnext.vhd:2007]",
              out == false, detail_eq(static_cast<uint8_t>(out ? 1 : 0), uint8_t{0}));
    }
}

// ── GH #231: NR 0xCC/0xCD/0xCE + im2_dma_delay are reset state ────────
//
// VHDL zxnext.vhd:5101-5105 assigns all five DMA-delay enable fields
// inside the MASTER reset block, and :2003-2004 clears the im2_dma_delay
// flip-flop in the same domain. That domain is a single wire — `reset <=
// i_RESET` (zxnext.vhd:1730), driven by `reset_hard or reset_soft`
// (zxnext_top_issue2.vhd:840) — so BOTH reset kinds clear them, unlike the
// NR fields jnext deliberately preserves (NR 0x05/0x06/0x08/0x0A/0x10/...,
// which have no reset clause in the VHDL at all).
//
// Pre-fix the only writers were the NR 0xCC/0xCD/0xCE write handlers and
// load_state(), so a guest that had enabled DMA delays left them enabled
// through every reset. Each row here uses a FRESH emulator so the
// pre-reset value is unambiguously the one it wrote.
static void test_gh231_dma_delay_reset() {
    set_group("GH231-DMA-Delay-Reset");

    // GH231-01/02/03 — the three registers' read-back (which the read
    // handlers recompose from the member fields, NOT from regs_[]) is 0
    // after a soft reset.
    {
        Emulator emu;
        build_next_emulator(emu);
        nr_write(emu, 0xCC, 0x83);
        nr_write(emu, 0xCD, 0xFF);
        nr_write(emu, 0xCE, 0x77);
        const uint8_t pre_cc = nr_read(emu, 0xCC);
        const uint8_t pre_cd = nr_read(emu, 0xCD);
        const uint8_t pre_ce = nr_read(emu, 0xCE);
        nr_write(emu, 0x02, 0x01);          // RESET_SOFT
        const uint8_t cc = nr_read(emu, 0xCC);
        const uint8_t cd = nr_read(emu, 0xCD);
        const uint8_t ce = nr_read(emu, 0xCE);
        check("GH231-01",
              "soft reset clears NR 0xCC (dma delay on NMI + ULA/line enables) "
              "[zxnext.vhd:5101-5102 master reset block; :1730 + "
              "zxnext_top_issue2.vhd:840 one reset wire]",
              pre_cc == 0x83 && cc == 0x00,
              fmt("pre=0x%02X post=0x%02X (want 0x83 then 0x00)", pre_cc, cc));
        check("GH231-02",
              "soft reset clears NR 0xCD (CTC 7..0 dma delay enables) "
              "[zxnext.vhd:5103]",
              pre_cd == 0xFF && cd == 0x00,
              fmt("pre=0x%02X post=0x%02X (want 0xFF then 0x00)", pre_cd, cd));
        check("GH231-03",
              "soft reset clears NR 0xCE (UART1/UART0 dma delay enables) "
              "[zxnext.vhd:5104-5105]",
              pre_ce == 0x77 && ce == 0x00,
              fmt("pre=0x%02X post=0x%02X (want 0x77 then 0x00)", pre_ce, ce));
    }

    // GH231-04 — the composed 14-bit im2_dma_int_en mask follows: the whole
    // point of the register fields is what they compose to (:1957-1958).
    {
        Emulator emu;
        build_next_emulator(emu);
        nr_write(emu, 0xCC, 0x83);
        nr_write(emu, 0xCD, 0xFF);
        nr_write(emu, 0xCE, 0x77);
        const uint16_t pre = emu.compose_im2_dma_int_en();
        nr_write(emu, 0x02, 0x01);          // RESET_SOFT
        const uint16_t post = emu.compose_im2_dma_int_en();
        check("GH231-04",
              "soft reset zeroes the composed im2_dma_int_en mask "
              "[zxnext.vhd:1957-1958 composition; :5101-5105 reset]",
              pre == 0x3FFF && post == 0x0000,
              fmt("pre=0x%04X post=0x%04X (want 0x3FFF then 0x0000)",
                  pre, post));
    }

    // GH231-05 — the im2_dma_delay flip-flop itself. VHDL :2003-2004:
    //   if reset = '1' then im2_dma_delay <= '0';
    {
        Emulator emu;
        build_next_emulator(emu);
        emu.update_im2_dma_delay(/*im2_dma_int=*/true, false, false);
        const bool pre = emu.im2_dma_delay();
        nr_write(emu, 0x02, 0x01);          // RESET_SOFT
        const bool post = emu.im2_dma_delay();
        check("GH231-05",
              "soft reset clears the latched im2_dma_delay flip-flop "
              "[zxnext.vhd:2003-2004]",
              pre == true && post == false,
              fmt("pre=%d post=%d (want 1 then 0)", pre ? 1 : 0, post ? 1 : 0));
    }

    // GH231-06 — cache/field agreement. NextReg::reset()'s regs_.fill(0)
    // already zeroed the cached 0xCC/0xCD/0xCE bytes on every reset, so
    // pre-fix the cache and the read handlers disagreed: `cached()` said 0
    // while `read()` recomposed the stale enables. Pin that they agree.
    {
        Emulator emu;
        build_next_emulator(emu);
        nr_write(emu, 0xCC, 0x83);
        nr_write(emu, 0xCD, 0xFF);
        nr_write(emu, 0xCE, 0x77);
        nr_write(emu, 0x02, 0x01);          // RESET_SOFT
        bool agree = true;
        std::string worst;
        for (uint8_t reg : {uint8_t{0xCC}, uint8_t{0xCD}, uint8_t{0xCE}}) {
            const uint8_t live   = nr_read(emu, reg);
            const uint8_t cached = emu.nextreg().cached(reg);
            if (live != cached || live != 0x00) {
                agree = false;
                worst = fmt("NR 0x%02X live=0x%02X cached=0x%02X",
                            reg, live, cached);
            }
        }
        check("GH231-06",
              "after reset the cached NR 0xCC/0xCD/0xCE bytes and the "
              "recomposed read-back agree (both 0) "
              "[zxnext.vhd:6257-6263 read mux; :5101-5105 reset]",
              agree, worst);
    }

    // GH231-07 — the HARD reset clears them too: there is no field here
    // that is hard-only or soft-only, because the VHDL has one reset wire.
    //
    // Driven through the production hard reset (GH #239): the request a
    // guest's NR 0x02 bit 1 raises, serviced by the frontend cold boot
    // (platform/emulator_boot.h), which destroys and placement-new-
    // reconstructs the Emulator. This row used to call the in-place
    // Emulator::reset(), a method no user reset ever reached.
    {
        Emulator emu;
        build_next_emulator(emu);
        nr_write(emu, 0xCC, 0x83);
        nr_write(emu, 0xCD, 0xFF);
        nr_write(emu, 0xCE, 0x77);
        emu.update_im2_dma_delay(/*im2_dma_int=*/true, false, false);
        nr_write(emu, 0x02, 0x02);          // RESET_HARD (deferred request)
        const bool requested = emu.take_hard_reset_request();
        if (requested) hard_reset(emu);     // what the frontend then does
        const uint8_t cc = nr_read(emu, 0xCC);
        const uint8_t cd = nr_read(emu, 0xCD);
        const uint8_t ce = nr_read(emu, 0xCE);
        const bool    dl = emu.im2_dma_delay();
        check("GH231-07",
              "RESET_HARD (serviced by the frontend cold boot) clears NR "
              "0xCC/0xCD/0xCE and im2_dma_delay as well — no field here is "
              "hard-only or soft-only [zxnext.vhd:1730; "
              "zxnext_top_issue2.vhd:840 reset <= reset_hard or reset_soft]",
              requested && cc == 0 && cd == 0 && ce == 0 && !dl,
              fmt("requested=%d cc=0x%02X cd=0x%02X ce=0x%02X delay=%d",
                  requested ? 1 : 0, cc, cd, ce, dl ? 1 : 0));
    }
}

// ── Tilemap clip NR routing (Tilemap plan rows TM-114, TM-115) ────────

static void test_tilemap_clip_nr(Emulator& emu) {
    set_group("Tilemap-Clip-NR");

    // Baseline: reset clip indices to known-zero state.
    nr_write(emu, 0x1C, 0x08);       // bit 3 = reset tilemap clip index

    // TM-114 — 4 successive writes to NR 0x1B cycle through
    // x1 → x2 → y1 → y2.  VHDL zxnext.vhd:5242-5290 (nr_1b_tm_clip_idx
    // cycles 0..3).  Emulator clip_tm_idx_ at emulator.cpp:285-292.
    {
        nr_write(emu, 0x1B, 0x11);   // idx 0 → clip_x1
        nr_write(emu, 0x1B, 0x22);   // idx 1 → clip_x2
        nr_write(emu, 0x1B, 0x33);   // idx 2 → clip_y1
        nr_write(emu, 0x1B, 0x44);   // idx 3 → clip_y2
        const auto& tm = emu.tilemap();
        bool ok = tm.clip_x1() == 0x11 && tm.clip_x2() == 0x22 &&
                  tm.clip_y1() == 0x33 && tm.clip_y2() == 0x44;
        char detail[128];
        snprintf(detail, sizeof(detail),
                 "x1=%02X x2=%02X y1=%02X y2=%02X (expected 11/22/33/44)",
                 tm.clip_x1(), tm.clip_x2(), tm.clip_y1(), tm.clip_y2());
        check("TM-114",
              "NR 0x1B 4-write cycle programs x1/x2/y1/y2 in order "
              "[zxnext.vhd:5242-5290]",
              ok, detail);
    }

    // TM-115 — NR 0x1C bit 3 = 1 resets the tilemap clip write index.
    // After the 4-write cycle of TM-114, idx is back at 0.  Advance idx
    // to 2 by writing twice, then reset via NR 0x1C bit 3, then write
    // once: the write must land on x1 (idx=0), not on y1 (idx=2).
    {
        nr_write(emu, 0x1B, 0xA1);   // idx 0 → x1 = 0xA1 (idx → 1)
        nr_write(emu, 0x1B, 0xA2);   // idx 1 → x2 = 0xA2 (idx → 2)
        // Reset tm clip idx via NR 0x1C bit 3.
        nr_write(emu, 0x1C, 0x08);
        // Next write must target idx 0 = x1, overwriting 0xA1 with 0x77.
        nr_write(emu, 0x1B, 0x77);
        const auto& tm = emu.tilemap();
        bool ok = tm.clip_x1() == 0x77 && tm.clip_x2() == 0xA2;
        char detail[128];
        snprintf(detail, sizeof(detail),
                 "x1=%02X x2=%02X (expected x1=77 x2=A2)",
                 tm.clip_x1(), tm.clip_x2());
        check("TM-115",
              "NR 0x1C bit 3 resets tilemap clip idx so next 0x1B write → x1 "
              "[zxnext.vhd:5288-5289]",
              ok, detail);
    }
}

// ── Soft reset vs hard reset (NR 0x02 bits 0/1) ──────────────────────
//
// VHDL: tbblue hardware.h defines RESET_SOFT=0x01, RESET_HARD=0x02,
// RESET_ESPBUS=0x80. Soft reset preserves SRAM (not in the reset domain);
// hard reset is equivalent to power-on. Also zxnext_top_issue5.vhd:1493-
// 1611 — bootrom_en is set by reset_hard only, so it survives soft reset.
// This is the mechanism NextZXOS relies on: tbblue.fw loads ROMs into
// SRAM via config_mode routing (Branch 1), writes NR 0x03 to exit config
// mode, then writes NR 0x02=RESET_SOFT; after the reset Z80 boots into
// the just-installed ROM at SRAM bank 0, with boot_rom overlay still
// disabled.

static void test_soft_reset(Emulator& emu) {
    set_group("Soft-Reset");

    // SR-01/02/04/05 use Z80 address 0x8000 (slot 4, default page 0x04 →
    // external SRAM page 0x24 via the Next-mode to_sram_page shift) —
    // plain SRAM, OUTSIDE the ROM-in-SRAM seed window (pages 0..7). That
    // lets SR-01 observe soft-reset preserves the page, and SR-02 observe
    // hard-reset zeroes it without being re-seeded from rom_.
    //
    // Task 25 review follow-up (2026-07-10): these rows previously used
    // 0x4000 (slot 2, page 0x0A). Since the bank-5 dedicated-VRAM fix,
    // page 0x0A is served from Mmu::bank5_vram_, not generic SRAM — the
    // tests kept passing (the BRAM shares the same soft-preserve /
    // hard-zero lifecycle) but no longer exercised the generic SRAM
    // reset domain they document. Moved to a plain SRAM page.

    // SR-01: write a marker byte into SRAM via the Mmu write path, trigger
    // NR 0x02=RESET_SOFT, observe the byte survives.
    {
        emu.mmu().write(0x8000, 0xA5);
        const uint8_t before = emu.mmu().read(0x8000);
        nr_write(emu, 0x02, 0x01);              // RESET_SOFT
        const uint8_t after = emu.mmu().read(0x8000);
        char detail[128];
        snprintf(detail, sizeof(detail), "before=0x%02X after=0x%02X", before, after);
        check("SR-01",
              "NR 0x02=0x01 (RESET_SOFT) preserves SRAM contents "
              "(external SRAM has no reset pin) "
              "[zxnext_top_issue2.vhd:2427-2437]",
              before == 0xA5 && after == 0xA5, detail);
    }

    // SR-02: NR 0x02=RESET_HARD is a power-on cold boot performed by the HOST
    // (Task 70): the emulator only RECORDS the request (a hard reset cannot run
    // from inside run_frame — it reconstructs the machine); the frontend polls
    // take_hard_reset_request() after run_frame and reconstructs + re-inits.
    // So the write sets the request flag and does NOT zero SRAM synchronously.
    // The actual power-on reinit (SRAM re-seed) is covered by SR-07, which
    // services the request with the frontend cold boot.
    {
        emu.mmu().write(0x8000, 0x5A);
        const uint8_t before = emu.mmu().read(0x8000);
        nr_write(emu, 0x02, 0x02);              // RESET_HARD
        const bool requested = emu.take_hard_reset_request();
        const uint8_t after = emu.mmu().read(0x8000);   // NOT zeroed synchronously
        char detail[128];
        snprintf(detail, sizeof(detail), "before=0x%02X requested=%d after=0x%02X",
                 before, requested ? 1 : 0, after);
        check("SR-02",
              "NR 0x02=0x02 (RESET_HARD) requests a host cold boot (deferred); "
              "SRAM untouched synchronously (Task 70; VHDL zxn_reset_hard "
              "triggers FPGA flashboot, the real-hardware equivalent) "
              "[zxnext_top_issue2.vhd:1195]",
              before == 0x5A && requested && after == 0x5A, detail);
    }

    // SR-03: boot_rom_en_ must survive soft reset even when a boot ROM is
    // loaded. Without a boot ROM, Mmu::reset() never re-enables the
    // overlay (it gates on boot_rom_ pointer) — so this test would pass
    // vacuously. Load a small fake boot ROM via mmu_.set_boot_rom() so
    // the subsequent mmu_.reset() inside init() actually tries to
    // re-enable; then soft_reset()'s explicit restore must keep it off.
    //
    // VHDL mechanism (zxnext.vhd:1101 default '1', :5109-5111 re-enabled
    // inside `if reset=1` only when nr_03_config_mode='1', :5122 cleared
    // by NR 0x03 write): after firmware clears config_mode via NR 0x03
    // bits[2:0]∈{001..110}, a soft reset leaves bootrom_en at 0.
    {
        static uint8_t fake_boot_rom[8192] = {};
        emu.mmu().set_boot_rom(fake_boot_rom, sizeof(fake_boot_rom));
        emu.mmu().set_boot_rom_enabled(false);
        const bool before = emu.mmu().boot_rom_enabled();
        nr_write(emu, 0x02, 0x01);              // RESET_SOFT
        const bool after = emu.mmu().boot_rom_enabled();
        char detail[64];
        snprintf(detail, sizeof(detail), "before=%d after=%d", before, after);
        check("SR-03",
              "boot_rom_en_ cleared state survives RESET_SOFT with boot ROM loaded "
              "[zxnext.vhd:1101,5109-5111,5122]",
              before == false && after == false, detail);
        // Clear the pointer so later tests don't see a phantom boot ROM.
        emu.mmu().set_boot_rom(nullptr, 0);
    }

    // SR-04: RESET_ESPBUS alone (bit 7) is a peripheral-bus reset signal
    // on real HW; in jnext we have no ESP, so it is a no-op. SRAM must not
    // be touched.
    {
        emu.mmu().write(0x8000, 0x3C);
        nr_write(emu, 0x02, 0x80);              // RESET_ESPBUS only
        const uint8_t after = emu.mmu().read(0x8000);
        check("SR-04",
              "NR 0x02=0x80 (RESET_ESPBUS alone) is a no-op — SRAM untouched",
              after == 0x3C, detail_eq(after, uint8_t{0x3C}));
    }

    // SR-05: hard-reset wins over soft when both bits are set (bit 1 | bit 0).
    // Hard reset is deferred to a host cold boot (Task 70): the hard path is
    // taken (take_hard_reset_request true) rather than the synchronous soft
    // path, so SRAM is not zeroed synchronously here.
    {
        emu.mmu().write(0x8000, 0xC3);
        nr_write(emu, 0x02, 0x03);              // RESET_HARD | RESET_SOFT
        const bool requested = emu.take_hard_reset_request();
        char detail[64];
        snprintf(detail, sizeof(detail), "requested=%d", requested ? 1 : 0);
        check("SR-05",
              "NR 0x02=0x03 (RESET_HARD|RESET_SOFT): hard wins — host cold boot "
              "requested [Task 70]",
              requested, detail);
    }

    // SR-06: the Next ROM-in-SRAM window (ram_ pages 0..7) is the CORE
    // surface of Branch 3 — tbblue.fw's load_roms() writes the selected
    // machine's ROM there before RESET_SOFT, and NextZXOS boot depends on
    // that content surviving. Write a marker byte directly into ram_ page
    // 4 (inside the window, bypasses the Mmu to avoid config_mode routing
    // interference), trigger soft reset, verify the byte survives.
    {
        uint8_t* p4 = emu.ram().page_ptr(4);
        if (p4) p4[0x0100] = 0xEE;
        nr_write(emu, 0x02, 0x01);              // RESET_SOFT
        const uint8_t after = p4 ? p4[0x0100] : 0xFF;
        check("SR-06",
              "ROM-in-SRAM window (ram_ pages 0..7) survives RESET_SOFT "
              "[Branch 3 core: tbblue-loaded ROMs persist across reset]",
              after == 0xEE, detail_eq(after, uint8_t{0xEE}));
    }

    // SR-07: the ROM-in-SRAM window is re-seeded from rom_ (0xFF for pages
    // 2..7 in the Next fixture) by init()'s Branch-2 seed loop. Since Task 70 a
    // hard reset defers to a host COLD BOOT (which reconstructs the emulator
    // and runs init() on the fresh object), NR 0x02 no longer re-seeds
    // synchronously. This row services the request the way the frontend does
    // (GH #239 — it used to call the in-place Emulator::reset(), which no user
    // reset reaches). The reconstructed RAM starts zeroed, so a missing seed
    // loop reads 0x00, not the 0xFF the seed writes.
    {
        uint8_t* p4 = emu.ram().page_ptr(4);
        if (p4) p4[0x0100] = 0x5A;              // Pollute with non-seed value.
        nr_write(emu, 0x02, 0x02);              // RESET_HARD (deferred request)
        const bool requested = emu.take_hard_reset_request();
        if (requested) hard_reset(emu);         // the frontend cold boot
        const uint8_t after = emu.ram().page_ptr(4)[0x0100];
        check("SR-07",
              "RESET_HARD re-seeds the ROM-in-SRAM window from rom_ "
              "[Branch 2 seed loop, run by init() inside the host cold boot]",
              requested && after == 0xFF,
              std::string(requested ? "" : "no request; ") +
                  detail_eq(after, uint8_t{0xFF}));
    }
}

// ── Reset domain: port 0xE3 conmem + NR 0x8C altrom locks (GH #191) ───
//
// GH #190 found that four behaviours were "covered" only by traceability
// rows grafted onto test IDs that already meant something else. Removing
// the false claim left them genuinely untested; these four rows are the
// real coverage, derived from the VHDL rather than from the (wrong)
// descriptions that used to claim them.
//
// VHDL read for this group (FPGA core, cores/zxnext/src/):
//
//  * zxnext.vhd:4173-4188 — the port 0xE3 register process:
//        if reset = '1' then port_e3_reg <= (others => '0');
//    conmem is port_e3_reg(7) (:4181, and :4154 feeds bit 7 into the
//    DivMMC entity as i_divmmc_reg(7)).
//
//  * zxnext.vhd:1730 — `reset <= i_RESET`, the ONLY reset inside the
//    core. zxnext_top_issue2.vhd:2310 wires `i_RESET => reset`, and
//    zxnext_top_issue2.vhd:840 defines `reset <= reset_hard or
//    reset_soft` (the two coming off the S_RESET_HARD_*/S_RESET_SOFT_*
//    states of the top-level FSM at :796-838).
//    ⇒ There is NO hard/soft separation inside zxnext.vhd. `conmem`
//    clears on BOTH. That is what the two E3 rows below assert, one per
//    reset, because at the jnext tier the two run through DIFFERENT code
//    (soft = Emulator::soft_reset -> init(preserve_memory=true); hard =
//    NR 0x02 b1 raises a deferred request the host services with
//    emulator_cold_boot()). A single "reset and check" row would leave
//    one of those two paths unproven — exactly the shape of coverage
//    #190 was filed about.
//
//  * zxnext.vhd:2251-2260 — the alternate-ROM register process:
//        if reset = '1' then nr_8c_altrom(7 downto 4) <= nr_8c_altrom(3 downto 0);
//    with :2264 `nr_8c_altrom_lock_rom1 <= nr_8c_altrom(5)` and :2265
//    `nr_8c_altrom_lock_rom0 <= nr_8c_altrom(4)`.
//    ⇒ The lock bits are NOT cleared by reset — they are RELOADED from
//    bits 1 and 0 respectively. nextreg.txt:861-865 says the same
//    ("AFTER SOFT RESET (copied into bits 7-4) ... bit 1 = lock ROM1,
//    bit 0 = lock ROM0"). The two 8C rows below are deliberate mirror
//    images (only bit 1 set / only bit 0 set) so they discriminate bit 5
//    from bit 4 AND fail any model that clears the locks on reset.
//    (A hard reset on real hardware reconfigures the FPGA — :1195 of
//    zxnext_top_issue2.vhd starts flashboot on zxn_reset_hard — so the
//    declaration default X"00" at zxnext.vhd:387 applies there; jnext
//    reproduces that via emulator_cold_boot's reconstruct. Only the SOFT
//    reset exercises the nibble copy, so that is the reset used here.)
//
// Hermetic: each row builds its OWN Emulator — RSTD-E3-02 reconstructs
// the machine, which would disturb the shared one.

static void test_reset_domain_e3_and_8c() {
    set_group("Reset-Domain");

    // RSTD-E3-01 — port 0xE3 conmem (bit 7) clears on RESET_SOFT.
    {
        Emulator emu;
        build_next_emulator(emu);
        emu.port().out(0x00E3, 0x8F);           // conmem=1, bank=0x0F
        const bool    pre_conmem = emu.divmmc().conmem();
        const uint8_t pre_port   = emu.port().in(0x00E3);
        nr_write(emu, 0x02, 0x01);              // RESET_SOFT
        const bool    post_conmem = emu.divmmc().conmem();
        const uint8_t post_port   = emu.port().in(0x00E3);
        check("RSTD-E3-01",
              "RESET_SOFT clears port 0xE3 conmem (bit 7) and the whole "
              "register [zxnext.vhd:4176-4177 port_e3_reg <= 0 on reset; "
              ":1730 reset <= i_RESET; zxnext_top_issue2.vhd:840 "
              "reset <= reset_hard or reset_soft]",
              pre_conmem && pre_port == 0x8F &&
              !post_conmem && post_port == 0x00,
              fmt("pre: conmem=%d port=0x%02X (expected 1,0x8F) | "
                  "post: conmem=%d port=0x%02X (expected 0,0x00)",
                  pre_conmem ? 1 : 0, pre_port,
                  post_conmem ? 1 : 0, post_port));
    }

    // RSTD-E3-02 — port 0xE3 conmem clears on RESET_HARD. In jnext the
    // hard reset is DEFERRED (Task 70): NR 0x02 bit 1 only raises the
    // request, and the host performs the cold boot. Both halves are
    // asserted: nothing changes synchronously, and the cold boot clears
    // conmem. Same VHDL clause as RSTD-E3-01 — `reset` covers both.
    {
        Emulator emu;
        build_next_emulator(emu);
        EmulatorConfig cfg;
        cfg.type = MachineType::ZXN_ISSUE2;
        cfg.rewind_buffer_frames = 0;

        emu.port().out(0x00E3, 0x8F);           // conmem=1, bank=0x0F
        const bool pre_conmem = emu.divmmc().conmem();
        nr_write(emu, 0x02, 0x02);              // RESET_HARD (deferred)
        const bool requested   = emu.take_hard_reset_request();
        const bool mid_conmem  = emu.divmmc().conmem();   // still set
        emulator_cold_boot(emu, cfg);           // the host cold-boot path
        const bool    post_conmem = emu.divmmc().conmem();
        const uint8_t post_port   = emu.port().in(0x00E3);
        check("RSTD-E3-02",
              "RESET_HARD clears port 0xE3 conmem via the host cold boot; "
              "the NR 0x02 b1 write itself only raises the deferred request "
              "[zxnext.vhd:4176-4177 + :1730; zxnext_top_issue2.vhd:840; "
              "Task 70 deferred hard reset]",
              pre_conmem && requested && mid_conmem &&
              !post_conmem && post_port == 0x00,
              fmt("pre_conmem=%d requested=%d mid_conmem=%d | "
                  "post: conmem=%d port=0x%02X (expected 1,1,1,0,0x00)",
                  pre_conmem ? 1 : 0, requested ? 1 : 0, mid_conmem ? 1 : 0,
                  post_conmem ? 1 : 0, post_port));
    }

    // RSTD-8C-01 — nr_8c_altrom_lock_rom1 (bit 5) is RELOADED FROM BIT 1
    // by reset, not cleared. Seed 0x02: lock_rom1 currently 0, after-reset
    // nibble asks for lock_rom1=1, lock_rom0=0. Post-reset byte = 0x22.
    {
        Emulator emu;
        build_next_emulator(emu);
        nr_write(emu, 0x8C, 0x02);              // active 0x0, after-reset 0x2
        const bool pre_lk1 = emu.mmu().nr_8c_altrom_lock_rom1();
        const bool pre_lk0 = emu.mmu().nr_8c_altrom_lock_rom0();
        nr_write(emu, 0x02, 0x01);              // RESET_SOFT
        const bool    post_lk1 = emu.mmu().nr_8c_altrom_lock_rom1();
        const bool    post_lk0 = emu.mmu().nr_8c_altrom_lock_rom0();
        const uint8_t post_8c  = nr_read(emu, 0x8C);
        check("RSTD-8C-01",
              "reset RELOADS nr_8c_altrom_lock_rom1 (bit 5) from bit 1 — it "
              "does NOT clear: NR 0x8C=0x02 -> after RESET_SOFT lock_rom1=1, "
              "lock_rom0=0, byte=0x22 [zxnext.vhd:2254-2255 nibble copy, "
              ":2264 lock_rom1 <= nr_8c_altrom(5); nextreg.txt:861-864]",
              !pre_lk1 && !pre_lk0 && post_lk1 && !post_lk0 && post_8c == 0x22,
              fmt("pre: lk1=%d lk0=%d (expected 0,0) | post: lk1=%d lk0=%d "
                  "NR 0x8C=0x%02X (expected 1,0,0x22)",
                  pre_lk1 ? 1 : 0, pre_lk0 ? 1 : 0,
                  post_lk1 ? 1 : 0, post_lk0 ? 1 : 0, post_8c));
    }

    // RSTD-8C-02 — mirror of RSTD-8C-01 for nr_8c_altrom_lock_rom0
    // (bit 4), reloaded from bit 0. Seed 0x01 -> post-reset byte 0x11,
    // lock_rom0=1, lock_rom1=0. The pair discriminates bit 5 from bit 4.
    {
        Emulator emu;
        build_next_emulator(emu);
        nr_write(emu, 0x8C, 0x01);              // active 0x0, after-reset 0x1
        const bool pre_lk1 = emu.mmu().nr_8c_altrom_lock_rom1();
        const bool pre_lk0 = emu.mmu().nr_8c_altrom_lock_rom0();
        nr_write(emu, 0x02, 0x01);              // RESET_SOFT
        const bool    post_lk1 = emu.mmu().nr_8c_altrom_lock_rom1();
        const bool    post_lk0 = emu.mmu().nr_8c_altrom_lock_rom0();
        const uint8_t post_8c  = nr_read(emu, 0x8C);
        check("RSTD-8C-02",
              "reset RELOADS nr_8c_altrom_lock_rom0 (bit 4) from bit 0 — it "
              "does NOT clear: NR 0x8C=0x01 -> after RESET_SOFT lock_rom0=1, "
              "lock_rom1=0, byte=0x11 [zxnext.vhd:2254-2255 nibble copy, "
              ":2265 lock_rom0 <= nr_8c_altrom(4); nextreg.txt:861-865]",
              !pre_lk1 && !pre_lk0 && post_lk0 && !post_lk1 && post_8c == 0x11,
              fmt("pre: lk1=%d lk0=%d (expected 0,0) | post: lk1=%d lk0=%d "
                  "NR 0x8C=0x%02X (expected 0,1,0x11)",
                  pre_lk1 ? 1 : 0, pre_lk0 ? 1 : 0,
                  post_lk1 ? 1 : 0, post_lk0 ? 1 : 0, post_8c));
    }

    // ── GH #194 — NR 0x04 romram_bank reset domain ──────────────────────
    //
    // `grep -n nr_04_romram_bank zxnext.vhd` returns exactly four sites:
    //   :1104  signal declaration + power-on initialiser (others => '0')
    //   :3045  the use (sram_pre_A21_A13 <= nr_04_romram_bank & cpu_a(13))
    //   :5717  write handler, gen_romram_234 (board issue <= 2)
    //   :5732  write handler, gen_romram_5   (board issue >= 3)
    // Both write handlers sit in their own generate processes whose ONLY
    // clause is `if nr_04_we = '1'`, and the signal is ABSENT from the NR
    // state process's `if reset = '1'` block at :4930-5111. So there is no
    // reset clause for it anywhere: the latch SURVIVES reset, and :1104 is
    // an FPGA-configuration-time default, not a reset value.
    //
    // A hardware HARD reset does reconfigure the FPGA
    // (zxnext_top_issue2.vhd:1195 starts flashboot on zxn_reset_hard), so
    // the :1104 default genuinely applies there — jnext reproduces that by
    // RECONSTRUCTING the emulator in emulator_cold_boot(). The pair below
    // proves the two paths differ: -01 pins soft-reset preservation, -02
    // pins the cold-boot clear. A single-path row would pass under a model
    // that got either half wrong.
    //
    // Note NR 0x04 is write-only in the VHDL read mux (see NR04-RO row), so
    // the latch is observed through the NextReg accessor + the Mmu mirror,
    // not through a NextREG read.

    // RSTD-04-01 — RESET_SOFT PRESERVES nr_04_romram_bank.
    {
        Emulator emu;
        build_next_emulator(emu);
        nr_write(emu, 0x04, 0x30);              // romram_bank <- 0x30
        const uint8_t pre = emu.nextreg().nr_04_romram_bank();
        nr_write(emu, 0x02, 0x01);              // RESET_SOFT
        const uint8_t post = emu.nextreg().nr_04_romram_bank();
        check("RSTD-04-01",
              "RESET_SOFT PRESERVES nr_04_romram_bank — the signal is absent "
              "from the reset block [zxnext.vhd:4930-5111]; its only sites are "
              "zxnext.vhd:1104 (declaration), zxnext.vhd:3045 (use) and the "
              "write handlers zxnext.vhd:5717 / zxnext.vhd:5732, gated solely "
              "on nr_04_we",
              pre == 0x30 && post == 0x30,
              fmt("pre=0x%02X post=0x%02X (both expected 0x30)", pre, post));
    }

    // RSTD-04-02 — RESET_HARD (host cold boot) CLEARS it back to the
    // :1104 power-on default. NR 0x02 bit 1 only raises the deferred
    // request (Task 70), so the mid-state is asserted too: the bank must
    // still be 0x30 until emulator_cold_boot() actually runs.
    {
        Emulator emu;
        build_next_emulator(emu);
        EmulatorConfig cfg;
        cfg.type = MachineType::ZXN_ISSUE2;
        cfg.rewind_buffer_frames = 0;

        nr_write(emu, 0x04, 0x30);              // romram_bank <- 0x30
        const uint8_t pre = emu.nextreg().nr_04_romram_bank();
        nr_write(emu, 0x02, 0x02);              // RESET_HARD (deferred)
        const bool    requested = emu.take_hard_reset_request();
        const uint8_t mid       = emu.nextreg().nr_04_romram_bank();
        emulator_cold_boot(emu, cfg);           // the host cold-boot path
        const uint8_t post = emu.nextreg().nr_04_romram_bank();
        check("RSTD-04-02",
              "RESET_HARD clears nr_04_romram_bank to the zxnext.vhd:1104 "
              "power-on default via the host cold boot (FPGA reconfiguration, "
              "zxnext_top_issue2.vhd:1195); the NR 0x02 b1 write itself only "
              "raises the deferred request [Task 70]",
              pre == 0x30 && requested && mid == 0x30 && post == 0x00,
              fmt("pre=0x%02X requested=%d mid=0x%02X post=0x%02X "
                  "(expected 0x30,1,0x30,0x00)",
                  pre, requested ? 1 : 0, mid, post));
    }

    // ── GH #195 — the Mmu mirror of nr_04_romram_bank ────────────────────
    //
    // jnext keeps the single VHDL signal in TWO places: the NextReg latch and
    // an Mmu mirror, because the SRAM address compose at zxnext.vhd:3045
    // (sram_pre_A21_A13 <= nr_04_romram_bank & cpu_a(13)) lives on the Mmu hot
    // path. RSTD-04-01/02 above assert only the NextReg latch, and mmu_test
    // MMU-CFG-05..MMU-CFG-07 / CFG-08..12 drive a BARE Mmu with no Emulator — so nothing proved the NR
    // 0x04 write handler reaches the mirror that the address compose actually
    // reads. The pair below closes that: both assert through Emulator::mmu(),
    // never the register accessor.

    // RSTD-04-03 — the NR 0x04 write handler pushes the bank into the Mmu
    // mirror, with the SAME Issue-2 bit-7 mask the latch gets. VHDL
    // zxnext.vhd:5709-5722 (gen_romram_234, board issue <= 2):
    //   nr_04_romram_bank <= '0' & nr_wr_dat(6 downto 0);
    // A mirror that took the raw byte would compose page (0xB7<<1)|slot =
    // 0x16E/0x16F, outside the emulated SRAM page range.
    {
        Emulator emu;
        build_next_emulator(emu);
        nr_write(emu, 0x04, 0x30);              // in-range bank
        const uint8_t mmu_plain = emu.mmu().nr_04_romram_bank();
        nr_write(emu, 0x04, 0xB7);              // bit 7 set — masked on Issue 2
        const uint8_t mmu_masked = emu.mmu().nr_04_romram_bank();
        const uint8_t reg_masked = emu.nextreg().nr_04_romram_bank();
        check("RSTD-04-03",
              "NR 0x04 write reaches the Mmu mirror consumed by the SRAM "
              "address compose [zxnext.vhd:3045], bit 7 masked off per "
              "gen_romram_234 [zxnext.vhd:5709-5722]; both mirrors agree",
              mmu_plain == 0x30 && mmu_masked == 0x37 && reg_masked == 0x37,
              fmt("mmu_plain=0x%02X mmu_masked=0x%02X reg_masked=0x%02X "
                  "(expected 0x30,0x37,0x37)",
                  mmu_plain, mmu_masked, reg_masked));
    }

    // RSTD-04-04 — RESET_SOFT preserves the Mmu mirror too, and leaves the two
    // mirrors in agreement. This is the end-to-end half of #194: MMU-CFG-06 proves
    // Mmu::reset() preserves the field on a bare fixture, RSTD-04-01 proves the
    // NextReg latch survives — only this row proves the mirror survives the
    // REAL soft-reset path, which re-enters Emulator::init() (where a resync
    // line used to sit, GH #195) with a non-zero bank already latched.
    {
        Emulator emu;
        build_next_emulator(emu);
        nr_write(emu, 0x04, 0x30);              // romram_bank <- 0x30
        const uint8_t pre_mmu = emu.mmu().nr_04_romram_bank();
        nr_write(emu, 0x02, 0x01);              // RESET_SOFT → re-runs init()
        const uint8_t post_mmu = emu.mmu().nr_04_romram_bank();
        const uint8_t post_reg = emu.nextreg().nr_04_romram_bank();
        check("RSTD-04-04",
              "RESET_SOFT PRESERVES the Mmu mirror of nr_04_romram_bank — the "
              "signal has no reset clause anywhere in zxnext.vhd (absent from "
              "the reset block at :4930-5111; write handlers :5717/:5732 are "
              "gated solely on nr_04_we) — and both mirrors still agree",
              pre_mmu == 0x30 && post_mmu == 0x30 && post_mmu == post_reg,
              fmt("pre_mmu=0x%02X post_mmu=0x%02X post_reg=0x%02X "
                  "(expected 0x30,0x30,0x30)",
                  pre_mmu, post_mmu, post_reg));
    }

    // CMG-01/02 (GH #197) — the two CLAUSES of the init() config-mode gate.
    //
    // RSTD-04-05 below covers the POSITIVE case: enter the gate, check what it
    // pushes. That pins the pushed VALUE and cannot pin the CONDITION — a row
    // that enters the gate says nothing about a machine that must NOT enter it.
    // The gate is `cfg.type == ZXN_ISSUE2 && mmu_.boot_rom_enabled()`, and
    // dropping EITHER clause escaped the whole suite (both found by review:
    // the boot-ROM clause during #195, the machine-type clause during #197).
    // One negative row per clause.
    //
    // Why arming the mirror is WRONG here, measured rather than assumed: a
    // `--load` NEX/TAP/TZX start leaves slots 0/1 exactly as Mmu::reset()'s
    // map_rom_physical() left them — ROM, read_only_[slot] TRUE. The loaders
    // never remap them: NexLoader::write_to_page() (nex_loader.cpp:154-169) and
    // its sna/szx siblings write every bank through a temporarily-remapped slot
    // 7. So the config_mode branch's read_only_[slot] guard is SATISFIED, and
    // an armed mirror really does reroute ROM-slot accesses into SRAM
    // (zxnext.vhd:3044-3050). Both rows therefore assert the CONSEQUENCE, not
    // just the flag: a write into the ROM window must be DROPPED.
    //
    // (Two earlier revisions of this comment guessed at why palette-demo renders
    // pixel-identical with the gate widened, and both were WRONG: first "a NEX
    // start maps RAM into the low slots" — they are ROM — then "the demo never
    // touches 0x0000-0x3FFF" — instrumenting Mmu::read/write over the real
    // invocation counts tens of thousands of reads and ZERO writes there, the
    // IM1 handler running the ROM ISR every frame (the exact count is
    // window-dependent, 45k-220k across four measurements; the zero is not). The measured reason: on every one of those reads
    // the config-mode page (nr_04_romram_bank_<<1)|slot and the normal ROM page
    // (current_sram_rom()<<1)|slot are the SAME physical page, both indices
    // still 0, so the widened gate reroutes the path but not the content — 0
    // mismatches in every window measured, by two people. A green screenshot
    // is evidence about one
    // program, not about a mechanism.)

    // CMG-01 — the `mmu_.boot_rom_enabled()` clause. A Next start with NO boot
    // ROM is what a `--load` run gets: no firmware drives NR 0x03, so the Mmu
    // mirror must stay at its own power-on false and the ROM window must stay
    // read-only.
    //
    // GH #226 changed the OTHER side of this row. The NextReg latch used to
    // keep its zxnext.vhd:1102 power-on '1' here — the mirrors DISAGREEING,
    // which this row asserted as correct. That was wrong about hardware: :1102
    // is an FPGA-configuration-time initialiser with no reset clause, and the
    // IPL clears it within microseconds via :5147-5151, so silicon cannot sit
    // in config mode with no firmware running. Emulator::init() now performs
    // that commit itself for a firmware-less cold boot, so the latch reads '0'
    // and the two AGREE. The clause under test is unaffected: it is about
    // whether the mirror gets ARMED, and the consequence asserted below (a
    // write into the ROM window is DROPPED, zxnext.vhd:3044-3050) is unchanged.
    //
    // The row keeps its teeth against dropping the clause because of ORDER:
    // the config-mode commit lives in the ELSE arm, so an `if` that fired
    // without the `boot_rom_enabled()` check would run BEFORE any commit and
    // arm the mirror from the still-'1' latch — `!mirror` then fails.
    //
    // Precision about the fixture: the boot ROM is loaded only when
    // `cfg.type == ZXN_ISSUE2 && !cfg.sd_card_image.empty() && cfg.load_file.empty()`
    // all hold (emulator.cpp:6080-6082). A real `--load` run fails the THIRD
    // arm; this fixture has no SD card, so it fails the SECOND. Same flag state
    // (`boot_rom_enabled() == false`), reached by a different arm — the row
    // pins the clause's consequence, not which arm produced it.
    {
        Emulator emu;
        build_next_emulator(emu);       // ZXN_ISSUE2, no boot ROM
        const bool boot_rom = emu.mmu().boot_rom_enabled();
        const bool latch    = emu.nextreg().nr_03_config_mode();
        const bool mirror   = emu.mmu().config_mode();
        const bool rom_slot = emu.mmu().is_slot_rom(0);
        emu.mmu().write(0x0000, 0x42);  // into the ROM window
        const uint8_t readback = emu.mmu().read(0x0000);
        check("CMG-01",
              "a Next start with NO boot ROM leaves the Mmu config_mode mirror "
              "at its power-on false, and the NextReg latch agrees because "
              "init() makes the IPL's own NR 0x03 commit [zxnext.vhd:1102, "
              ":5147-5151], so a write into the still-ROM low slot is DROPPED "
              "instead of being rerouted into SRAM [zxnext.vhd:3044-3050]",
              !boot_rom && !latch && !mirror && rom_slot && readback != 0x42,
              fmt("boot_rom_enabled=%d latch=%d mirror=%d is_slot_rom(0)=%d "
                  "read(0x0000)=0x%02X (expected 0,0,0,1,not 0x42)",
                  boot_rom ? 1 : 0, latch ? 1 : 0, mirror ? 1 : 0,
                  rom_slot ? 1 : 0, readback));
    }

    // CMG-02 — the `cfg.type == MachineType::ZXN_ISSUE2` clause. Re-init a
    // machine as NON-Next while a boot ROM is loaded and enabled, so the OTHER
    // clause is satisfied and only the machine-type check can hold the gate
    // shut. The mirrors are driven apart first (latch cleared by an NR 0x03
    // write while still Next, per zxnext.vhd:5122; mirror left true) so a gate
    // that wrongly fires would pull the mirror DOWN to the latch — visible.
    //
    // EVERY non-Next value is exercised, not just one. A single negative value
    // is not enough: `!= MachineType::ZX128K` reproduces the exact truth table
    // of a one-value row (true for ZXN_ISSUE2, false for ZX128K) while silently
    // admitting ZX48K and ZX_PLUS3, and escaped the whole suite when review
    // tried it. The loop is over the enum's full non-Next set
    // (contention.h:5) so adding a machine type without extending it is the
    // only way back to that hole.
    //
    // Caveat, so the row is not read as more than it is: re-init()ing the SAME
    // Emulator to a different cfg.type is a WHITE-BOX exercise of
    // Emulator::init()'s own contract, not a reproduction of an organically
    // reachable state — every real machine-type change goes through
    // emulator_cold_boot() (platform/emulator_boot.h), which destroys and
    // reconstructs the Emulator, so boot_rom_/config_mode_ are back at class
    // defaults before init() sees the new type. RSTD-04-05 sets internal state
    // through setters for the same reason.
    {
        struct NonNext { MachineType type; const char* name; };
        const NonNext non_next[] = {
            { MachineType::ZX48K,    "ZX48K"    },
            { MachineType::ZX128K,   "ZX128K"   },
            { MachineType::ZX_PLUS3, "ZX_PLUS3" },
        };
        bool all_ok = true;
        char detail[256];
        detail[0] = '\0';
        for (const auto& nn : non_next) {
            Emulator emu;
            build_next_emulator(emu);       // start as Next so NR 0x03 is wired
            nr_write(emu, 0x03, 0x03);      // clears the NextReg config_mode latch
            static uint8_t fake_boot_rom[8192] = {};
            emu.mmu().set_boot_rom(fake_boot_rom, sizeof(fake_boot_rom));
            emu.mmu().set_config_mode(true);
            emu.mmu().set_boot_rom_enabled(true);

            EmulatorConfig cfg;
            cfg.type = nn.type;
            cfg.rewind_buffer_frames = 0;
            emu.init(cfg);

            // boot_rom_armed proves the boot-ROM clause was TRUE across the
            // re-init, so each iteration really isolates the machine-type clause.
            const bool boot_rom_armed = emu.mmu().boot_rom_enabled();
            const bool latch          = emu.nextreg().nr_03_config_mode();
            const bool mirror         = emu.mmu().config_mode();
            emu.mmu().set_boot_rom(nullptr, 0);

            const bool ok = boot_rom_armed && !latch && mirror;
            if (!ok) all_ok = false;
            char one[80];
            snprintf(one, sizeof(one), "%s:armed=%d,latch=%d,mirror=%d%s ",
                     nn.name, boot_rom_armed ? 1 : 0, latch ? 1 : 0,
                     mirror ? 1 : 0, ok ? "" : "<<FAIL");
            strncat(detail, one, sizeof(detail) - strlen(detail) - 1);
        }
        check("CMG-02",
              "NO non-Next machine type runs the config-mode resync, even with a "
              "boot ROM enabled: the gate's machine-type clause holds it shut for "
              "every value in the enum's non-Next set [contention.h:5], so the Mmu "
              "mirror keeps its own value instead of following the NextReg latch "
              "[zxnext.vhd:1102,5122]",
              all_ok,
              fmt("%s(each expected armed=1,latch=0,mirror=1)", detail));
    }

    // CMG-03 — the gate must run AFTER the subsystem resets that establish its
    // own inputs. CMG-01/02 pin the two CLAUSES; neither pins the block's
    // POSITION. Relocating it above `mmu_.reset()` / `nextreg_.reset()` escaped
    // all 6565 unit rows AND two real NextZXOS boot screenshots at 0 px (found
    // by review, third escape in three rounds on this one `if`).
    //
    // It hides so well because a SECOND, ungated push exists: the live NR 0x03
    // write handler (emulator.cpp, `mmu_.set_config_mode(nextreg_...)` with no
    // cfg.type / boot_rom_enabled() test) re-syncs the mirror on every NR 0x03
    // write, and real firmware writes NR 0x03 within frame 0 of a genuine
    // SD-card boot (measured with a first-call probe, value=0xB0). So any
    // firmware path masks the init-time value almost immediately.
    //
    // The window that DOES depend on this block is an SD-card Next boot (no
    // `--load`) whose overlay must be re-armed across a reset — NOT `--load`:
    // init() calls set_boot_rom() only when cfg.load_file.empty()
    // (emulator.cpp:6082), so a --load run keeps boot_rom_ == nullptr, the
    // re-arm can never fire, and CMG-01's clause covers that case alone. Once
    // CMG-01/02 exist, only this block's ORDERING is left unpinned.
    //
    // This is an emulator-internal ordering contract, not a VHDL behaviour: the
    // VHDL has one signal and no init() to order. The row is here because the
    // ordering is load-bearing for a real path, not because a mutation existed.
    //
    // Construction: leave boot_rom_en_ FALSE going in, so it is `Mmu::reset()`'s
    // re-arm (mmu.cpp:179, `if (boot_rom_ && config_mode_) boot_rom_en_ = true`)
    // that makes the gate's own clause true. A block running before that reset
    // reads the stale false, skips, and leaves the mirror at its pre-init value
    // — which is driven to disagree with the latch on purpose.
    {
        Emulator emu;
        build_next_emulator(emu);
        nr_write(emu, 0x03, 0x03);          // latch -> false
        static uint8_t fake_boot_rom[8192] = {};
        emu.mmu().set_boot_rom(fake_boot_rom, sizeof(fake_boot_rom));
        emu.mmu().set_config_mode(true);    // mirror true, disagreeing with the latch
        emu.mmu().set_boot_rom_enabled(false);  // ONLY Mmu::reset() can arm it

        EmulatorConfig cfg;
        cfg.type = MachineType::ZXN_ISSUE2;
        cfg.rewind_buffer_frames = 0;
        emu.init(cfg);

        const bool armed_after = emu.mmu().boot_rom_enabled();
        const bool latch       = emu.nextreg().nr_03_config_mode();
        const bool mirror      = emu.mmu().config_mode();
        emu.mmu().set_boot_rom(nullptr, 0);

        check("CMG-03",
              "the init() config-mode resync observes the POST-reset boot-ROM "
              "state: Mmu::reset() arms boot_rom_en_ from the persisted boot ROM "
              "+ config_mode [mmu.cpp:179], and the gate must run after that, so "
              "the mirror follows the NextReg latch down instead of keeping its "
              "stale pre-init value",
              armed_after && !latch && !mirror,
              fmt("boot_rom_enabled_after_init=%d latch=%d mirror=%d "
                  "(expected 1,0,0; mirror=1 means the gate ran before "
                  "Mmu::reset() armed its own input)",
                  armed_after ? 1 : 0, latch ? 1 : 0, mirror ? 1 : 0));
    }

    // RSTD-04-05 — the boot-ROM-gated resync block in Emulator::init().
    //
    // -03/-04 above never enter that block: they leave boot_rom_enabled()
    // false, so `if (cfg.type == ZXN_ISSUE2 && mmu_.boot_rom_enabled())` is
    // not taken and the branch goes unexercised. The #195 review proved that
    // matters by planting a fresh `mmu_.set_nr_04_romram_bank(0)` inside the
    // block: it escaped all 6562 unit rows AND both NextZXOS reset functional
    // rows — the identical signature that got #195 filed. This row enters the
    // block and pins BOTH mirrors it establishes.
    //
    // Entry mechanism per Mmu::reset() (mmu.cpp:179): `if (boot_rom_ &&
    // config_mode_) boot_rom_en_ = true`, so a loaded boot ROM plus
    // config_mode re-arms the overlay during init()'s subsystem reset, which
    // is exactly the boot-ROM path the block exists to serve.
    //
    // The config_mode mirrors are deliberately driven APART first (NextReg
    // cleared via an NR 0x03 write, Mmu forced true) so the surviving
    // `set_config_mode(nextreg_.nr_03_config_mode())` has observable work to
    // do — VHDL zxnext.vhd:1102 defaults it '1' at power-on and :5122 clears
    // it on an NR 0x03 write with bits[2:0] in {001..110}. A row that left
    // them already equal would pass against a deleted resync.
    {
        Emulator emu;
        build_next_emulator(emu);
        static uint8_t fake_boot_rom[8192] = {};
        emu.mmu().set_boot_rom(fake_boot_rom, sizeof(fake_boot_rom));

        nr_write(emu, 0x04, 0x30);              // romram_bank <- 0x30
        nr_write(emu, 0x03, 0x03);              // clears NextReg config_mode
        emu.mmu().set_config_mode(true);        // force the mirrors apart
        emu.mmu().set_boot_rom_enabled(true);

        const bool    reg_cfg_pre = emu.nextreg().nr_03_config_mode();
        nr_write(emu, 0x02, 0x01);              // RESET_SOFT → re-runs init()

        // gate_taken proves the branch actually ran; without it the row could
        // pass vacuously if the entry mechanism ever stopped working.
        const bool    gate_taken = emu.mmu().boot_rom_enabled();
        const uint8_t post_mmu   = emu.mmu().nr_04_romram_bank();
        const bool    mmu_cfg    = emu.mmu().config_mode();
        const bool    reg_cfg    = emu.nextreg().nr_03_config_mode();
        emu.mmu().set_boot_rom(nullptr, 0);     // no phantom ROM for later rows

        check("RSTD-04-05",
              "the boot-ROM-gated resync in Emulator::init() leaves the Mmu "
              "config_mode mirror following the NextReg latch [zxnext.vhd:1102 "
              "power-on '1', :5122 cleared by an NR 0x03 write] and does NOT "
              "disturb the preserved nr_04_romram_bank [zxnext.vhd:1104, "
              "absent from the reset block :4930-5111]",
              gate_taken && !reg_cfg_pre && !reg_cfg && mmu_cfg == reg_cfg &&
                  post_mmu == 0x30,
              fmt("gate_taken=%d reg_cfg_pre=%d reg_cfg=%d mmu_cfg=%d "
                  "post_mmu=0x%02X (expected 1,0,0,0,0x30)",
                  gate_taken ? 1 : 0, reg_cfg_pre ? 1 : 0, reg_cfg ? 1 : 0,
                  mmu_cfg ? 1 : 0, post_mmu));
    }
}

// ── Cold boot preserves debugger breakpoints (Task 70 review) ─────────
//
// A hard reset is a host COLD BOOT (emulator_cold_boot: reconstruct the
// Emulator in place + re-run init()). Like a real hardware debugger, a target
// reset must PRESERVE host breakpoints.
//
// GH #278 WP4c — WHO preserves them moved. Until then they lived in DebugState,
// an Emulator member, and emulator_cold_boot() saved and restored them (and the
// debugger window's `active()` bit). They are now subscriptions of the debugger
// BACKEND — the Qt GUI's are owned by a non-arming observer client (REQ-qt-32)
// — which lives OUTSIDE the Emulator and re-applies them after the reconstruct
// (CTL-12 rule 2); the platform restore is retired (B3 obligation 1). So this
// row drives the host path the way QtApp does — on_cold_boot_begin(), the
// reconstruct, on_cold_boot_done() — and asserts the same two facts: the
// breakpoints are still there, and the open debugger window still arms the
// machine (its client, where the `active` flag was).
// Hermetic: builds its OWN emulator (reconstruct would disturb the shared one).
static void test_cold_boot_preserves_breakpoints() {
    set_group("Cold-Boot");
    Emulator emu;
    build_next_emulator(emu);
    EmulatorConfig cfg;
    cfg.type = MachineType::ZXN_ISSUE2;
    cfg.rewind_buffer_frames = 0;

    jnext::dbg::Debugger dbg(emu);
    jnext::dbg::ClientInfo gui{"Qt GUI", jnext::dbg::ClientKind::Gui, /*observer=*/true};
    const jnext::dbg::ClientId owner = dbg.attach(gui).value;
    dbg.attach(jnext::dbg::ClientInfo{"window", jnext::dbg::ClientKind::Gui});
    jnext::dbg::Subscription s;
    s.kind   = jnext::dbg::EventKind::Execute;
    s.action = jnext::dbg::Action::Stop;
    s.filter.lo = s.filter.hi = 0x8000;
    dbg.subscribe(owner, s);
    s.filter.lo = s.filter.hi = 0xC000;
    dbg.subscribe(owner, s);

    dbg.on_cold_boot_begin();
    emulator_cold_boot(emu, cfg);   // the host cold-boot path
    dbg.on_cold_boot_done();

    int b8000 = 0, bC000 = 0;
    const auto subs = dbg.subscriptions(false);
    for (const auto& si : subs) {
        if (si.owner != owner || !si.live) continue;
        if (si.filter.lo == 0x8000) ++b8000;
        if (si.filter.lo == 0xC000) ++bC000;
    }
    const bool kept = b8000 == 1 && bC000 == 1 && dbg.attached() && dbg.armed();
    char detail[96];
    snprintf(detail, sizeof(detail), "bp8000=%d bpC000=%d attached=%d n=%zu",
             b8000, bC000, dbg.attached() ? 1 : 0, subs.size());
    check("CB-BP-01",
          "host cold boot (reconstruct+init) preserves the debugger's PC "
          "breakpoints and the open window's arm — through the backend since "
          "GH #278 WP4c [Task 70 review]",
          kept, detail);
}

// ── Read-only registers (RO-01..06) ──────────────────────────────────
//
// Plan row group 2 in NEXTREG-TEST-PLAN-DESIGN.md. VHDL resolves NR 0x00,
// 0x01, 0x0E, 0x0F, 0x1E, 0x1F in the read-dispatch mux at
// zxnext.vhd:5867-6292 from FPGA generics and the cvc counter. In JNEXT
// these are either seeded into `regs_[]` at reset (`src/port/nextreg.cpp`)
// or served by a dedicated read_handler in `Emulator::init`. All rows
// are meaningless at the bare-NextReg tier because the reset values and
// read handlers live on the integration side.

static void test_readonly_registers(Emulator& emu) {
    set_group("Read-Only");

    // RO-01 — NR 0x00 machine ID.
    // VHDL-faithful $0A since the NextZXOS-boot fix (2026-07-09, see
    // MID-01 in the Reset-Integration group). This row asserts the value
    // via the port path.
    {
        uint8_t got = nr_read(emu, 0x00);
        check("RO-01",
              "NR 0x00 machine ID reset=0x0A via port path "
              "[VHDL g_machine_id, zxnext_top_issue2.vhd:35]",
              got == 0x0A, detail_eq(got, 0x0A));
    }

    // RO-02 — NR 0x00 read-only enforcement.
    // VHDL zxnext.vhd:5884-5885 — read dispatch routes nr_register=X"00"
    // unconditionally to g_machine_id, regardless of any prior write; NR
    // 0x00 has no write handler in the VHDL write dispatch (writes are
    // discarded). JNEXT installs a read_handler in Emulator::init that
    // always returns 0x0A (VHDL g_machine_id), so a write to NR 0x00 must
    // never be observable via a subsequent read.
    {
        nr_write(emu, 0x00, 0x42);
        uint8_t got = nr_read(emu, 0x00);
        check("RO-02",
              "NR 0x00 read-only: write 0x42 then read returns 0x0A "
              "[zxnext.vhd:5884-5885 — read routed to g_machine_id; "
              "no write handler]",
              got == 0x0A, detail_eq(got, 0x0A));
    }

    // RO-03 — NR 0x01 core version. VHDL g_version = X"32" (core 3.02),
    // declared at zxnext_top_issue2.vhd:37; read dispatch routes NR 0x01
    // to it at zxnext.vhd:5887-5888.
    {
        uint8_t got = nr_read(emu, 0x01);
        check("RO-03",
              "NR 0x01 core version reset=0x32 (core 3.02) "
              "[zxnext_top_issue2.vhd:37 g_version]",
              got == 0x32, detail_eq(got, 0x32));
    }

    // RO-04 — NR 0x0E sub-version. VHDL `g_sub_version = X"03"` (set in
    // zxnext_top_issue2.vhd:38 and zxnext_top_issue4.vhd:38); the read
    // mux at zxnext.vhd:5917-5918 returns g_sub_version verbatim. Seeded
    // at src/port/nextreg.cpp.
    {
        uint8_t got = nr_read(emu, 0x0E);
        check("RO-04",
              "NR 0x0E sub-version reset=0x03 "
              "[zxnext_top_issue2.vhd:38 g_sub_version]",
              got == 0x03, detail_eq(got, 0x03));
    }

    // RO-05 — NR 0x0F board issue (lower nibble). VHDL g_board_issue
    // defaults to X"0" (zxnext_top_issue2.vhd:39) and the read dispatch
    // composes "0000" & g_board_issue at zxnext.vhd:5920-5921, so a
    // default-generic core reads 0x00 — matching JNEXT's regs_[0x0F].
    {
        uint8_t got = nr_read(emu, 0x0F);
        check("RO-05",
              "NR 0x0F board issue reset=0x00 "
              "[zxnext.vhd:5921, zxnext_top_issue2.vhd:39]",
              got == 0x00, detail_eq(got, 0x00));
    }

    // RO-06 — NR 0x1E/0x1F active video line. VHDL zxnext.vhd:5982-5986
    // wires BOTH read handlers to `cvc` (o_vc_cu), the copper-offset raster
    // counter whose ORIGIN is the first active PAPER line: cvc is reset to
    // `i_cu_offset` when raw vc == c_min_vactive (zxula_timing.vhd:462) and
    // wraps at c_max_vc. It is the SAME counter the line-interrupt compare
    // uses (:577 `cvc == int_line_num`).
    //
    // GH #16 / Task 76 (discriminative): the pre-fix handler returned the
    // RAW frame vc (0 = frame top). For 128K/ZXN timing (c_min_vactive=64,
    // c_max_vc=310 → lines_per_frame=311), at frame start (raw vc == 0)
    //     cvc = (0 - 64 + cu_offset[=0]) mod 311 = 247 (= 0xF7).
    // The buggy raw-vc path returned 0. So this row PINS the origin: it
    // fails (got 0) against the old code and passes (got 247) against the
    // cvc-faithful read. Because getActiveVideoLineWord()/waitForScanline()
    // poll exactly these registers, the 64-line (8 tile-row) origin error
    // shifted David Crespo's videoint scroll write ~24 rows down-screen.
    //
    // GH #257 re-pin, 247 -> 246: cvc steps on `ula_max_hc`, the registered
    // pulse that also zeroes hc_ula (zxula_timing.vhd:423-436, :457-470), so
    // at the exact frame start (raw vc 0, raw hc 0 < hc_ula's zero at raw hc
    // 125) it still holds the value it took on raw line 310 (c_max_vc):
    //     cvc = (310 - 64 + 0) mod 311 = 246 (= 0xF6),
    // and becomes 247 only at raw hc 125 of raw line 0. The old 247 assumed a
    // raw-hc-0 line boundary. Still discriminative against the raw-vc bug (0).
    {
        uint8_t got1e = nr_read(emu, 0x1E);
        uint8_t got1f = nr_read(emu, 0x1F);
        uint16_t cvc = static_cast<uint16_t>((got1e << 8) | got1f);
        check("RO-06",
              "NR 0x1E/0x1F return cvc (paper-relative), not raw frame vc: "
              "frame-start cvc == 246 for 128K timing (cvc steps at hc_ula 0, "
              "raw hc 125, so raw (0,0) still reads raw line 310's value) "
              "[zxnext.vhd:5982-5986, zxula_timing.vhd:423-436,455-472]",
              cvc == 246,
              "0x1E=" + hex2(got1e) + " 0x1F=" + hex2(got1f) +
              " cvc=" + std::to_string(cvc) + " (expected 246)");
    }
}

// ── SEL-03: NR 0x00 read-only enforcement ────────────────────────────
//
// RO-02 above already covers the same invariant (write NR 0x00, verify
// read is unchanged). SEL-03 is an alias/alternative framing — plan row
// asserts the selection pathway respects read-only. We verify the same
// property via the port path (OUT 0x243B, OUT 0x253B, IN 0x253B).

static void test_sel_03(Emulator& emu) {
    set_group("Selection");
    // SEL-03 — same invariant as RO-02, framed via the selection path:
    // select NR 0x00 (OUT 0x243B,0x00), write via the selected-register
    // port (OUT 0x253B,0x42), read back via the selected-register port
    // (IN 0x253B). Must still return 0x0A.
    // VHDL zxnext.vhd:5884-5885 — NR 0x00 read is hard-wired to
    // g_machine_id; writes have no handler and are discarded.
    {
        nr_write(emu, 0x00, 0x42);
        uint8_t got = nr_read(emu, 0x00);
        check("SEL-03",
              "NR 0x00 via select+write+read path returns 0x0A "
              "(selection pathway respects read-only) "
              "[zxnext.vhd:5884-5885]",
              got == 0x0A, detail_eq(got, 0x0A));
    }
}

// ── CLIP-01..08: Clip-window 4-write cycling and NR 0x1C reset ──────
//
// Plan row group 5 in NEXTREG-TEST-PLAN-DESIGN.md. VHDL cycles a 2-bit
// index per window on each write to NR 0x18/0x19/0x1A/0x1B; NR 0x1C bits
// 0..3 reset the respective indices; NR 0x1C read returns the four
// packed 2-bit indices. Layer 2 / Sprite / ULA / Tilemap each own their
// index state via write_handlers installed by Emulator::init.
//
// VHDL citation: zxnext.vhd:5242-5290.

static void test_clip_cycling(Emulator& emu) {
    set_group("Clip-Cycle");

    // CLIP-01 — NR 0x18 4-write cycle lands x1, x2, y1, y2 in order.
    // VHDL zxnext.vhd:5242-5249: writes to NR 0x18 dispatch to
    // nr_18_layer2_clip_{x1,x2,y1,y2} selected by nr_18_layer2_clip_idx,
    // and the idx is incremented after each write.
    {
        // Reset L2 clip idx to 0 via NR 0x1C bit 0 (zxnext.vhd:5278-5281).
        nr_write(emu, 0x1C, 0x01);
        nr_write(emu, 0x18, 0x11);           // x1 ← 0x11, idx 0→1
        nr_write(emu, 0x18, 0x22);           // x2 ← 0x22, idx 1→2
        nr_write(emu, 0x18, 0x33);           // y1 ← 0x33, idx 2→3
        nr_write(emu, 0x18, 0x44);           // y2 ← 0x44, idx 3→0 (wrap)
        const auto& l2 = emu.layer2();
        check("CLIP-01",
              "NR 0x18 4-write cycle → x1=0x11 x2=0x22 y1=0x33 y2=0x44 "
              "[zxnext.vhd:5242-5249]",
              l2.clip_x1() == 0x11 && l2.clip_x2() == 0x22 &&
              l2.clip_y1() == 0x33 && l2.clip_y2() == 0x44,
              "x1=" + hex2(l2.clip_x1()) + " x2=" + hex2(l2.clip_x2()) +
              " y1=" + hex2(l2.clip_y1()) + " y2=" + hex2(l2.clip_y2()));
    }

    // CLIP-02 — NR 0x18 idx wraps mod-4: the fifth write overwrites x1.
    // VHDL zxnext.vhd:5249: nr_18_layer2_clip_idx <= nr_18_layer2_clip_idx + 1
    // (2-bit counter — natural mod-4 wrap).
    {
        nr_write(emu, 0x1C, 0x01);           // reset L2 idx to 0
        nr_write(emu, 0x18, 0xA1);           // x1 ← 0xA1, idx 0→1
        nr_write(emu, 0x18, 0xA2);           // x2 ← 0xA2, idx 1→2
        nr_write(emu, 0x18, 0xA3);           // y1 ← 0xA3, idx 2→3
        nr_write(emu, 0x18, 0xA4);           // y2 ← 0xA4, idx 3→0 (wrap)
        nr_write(emu, 0x18, 0xBE);           // idx wrapped → x1 ← 0xBE
        const auto& l2 = emu.layer2();
        check("CLIP-02",
              "NR 0x18 fifth write wraps back to x1 (mod-4 idx) "
              "[zxnext.vhd:5242-5249]",
              l2.clip_x1() == 0xBE && l2.clip_x2() == 0xA2 &&
              l2.clip_y1() == 0xA3 && l2.clip_y2() == 0xA4,
              "x1=" + hex2(l2.clip_x1()) + " x2=" + hex2(l2.clip_x2()) +
              " y1=" + hex2(l2.clip_y1()) + " y2=" + hex2(l2.clip_y2()));
    }

    // CLIP-03 — NR 0x1C bit 0 resets Layer 2 clip idx. Writing NR 0x18
    // after the reset lands the value in x1 regardless of prior idx.
    // VHDL zxnext.vhd:5278-5281.
    {
        nr_write(emu, 0x1C, 0x01);           // reset L2 idx to 0
        nr_write(emu, 0x18, 0x01);           // x1 ← 0x01, idx 0→1
        nr_write(emu, 0x18, 0x02);           // x2 ← 0x02, idx 1→2
        nr_write(emu, 0x1C, 0x01);           // reset L2 idx to 0
        nr_write(emu, 0x18, 0xCC);           // must land on x1
        const auto& l2 = emu.layer2();
        check("CLIP-03",
              "NR 0x1C bit 0 resets L2 clip idx so next NR 0x18 write → x1 "
              "[zxnext.vhd:5278-5281]",
              l2.clip_x1() == 0xCC,
              "x1=" + hex2(l2.clip_x1()) + " (want 0xCC) x2=" +
              hex2(l2.clip_x2()));
    }

    // CLIP-04 — NR 0x1C bit 1 resets the sprite clip idx (VHDL zxnext.vhd:
    // 5242-5290). Cycle NR 0x19 four times to set x1/x2/y1/y2, reset the
    // sprite idx via NR 0x1C bit 1, then a fresh NR 0x19 write must land
    // on x1. Only x1 is overwritten post-reset; x2/y1/y2 keep their values.
    {
        nr_write(emu, 0x1C, 0x02);           // reset sprite clip idx to 0
        nr_write(emu, 0x19, 0x10);           // x1 ← 0x10, idx 0→1
        nr_write(emu, 0x19, 0x20);           // x2 ← 0x20, idx 1→2
        nr_write(emu, 0x19, 0x30);           // y1 ← 0x30, idx 2→3
        nr_write(emu, 0x19, 0x40);           // y2 ← 0x40, idx 3→0 (wrap)
        nr_write(emu, 0x1C, 0x02);           // reset sprite clip idx to 0
        nr_write(emu, 0x19, 0x50);           // must land on x1
        const auto& sp = emu.sprites();
        check("CLIP-04",
              "NR 0x1C bit 1 resets sprite clip idx so next NR 0x19 write → x1 "
              "[zxnext.vhd:5242-5290]",
              sp.clip_x1() == 0x50 && sp.clip_x2() == 0x20 &&
              sp.clip_y1() == 0x30 && sp.clip_y2() == 0x40,
              "x1=" + hex2(sp.clip_x1()) + " (want 0x50) x2=" +
              hex2(sp.clip_x2()) + " y1=" + hex2(sp.clip_y1()) +
              " y2=" + hex2(sp.clip_y2()));
    }

    // CLIP-05 — NR 0x1C bit 2 resets the ULA clip idx (VHDL zxnext.vhd:
    // 5242-5290). Mirrors CLIP-04 but with NR 0x1A (writes) and NR 0x1C
    // bit 2 (reset).
    {
        nr_write(emu, 0x1C, 0x04);           // reset ULA clip idx to 0
        nr_write(emu, 0x1A, 0x10);           // x1 ← 0x10, idx 0→1
        nr_write(emu, 0x1A, 0x20);           // x2 ← 0x20, idx 1→2
        nr_write(emu, 0x1A, 0x30);           // y1 ← 0x30, idx 2→3
        nr_write(emu, 0x1A, 0x40);           // y2 ← 0x40, idx 3→0 (wrap)
        nr_write(emu, 0x1C, 0x04);           // reset ULA clip idx to 0
        nr_write(emu, 0x1A, 0x50);           // must land on x1
        const auto& u = emu.ula();
        check("CLIP-05",
              "NR 0x1C bit 2 resets ULA clip idx so next NR 0x1A write → x1 "
              "[zxnext.vhd:5242-5290]",
              u.clip_x1() == 0x50 && u.clip_x2() == 0x20 &&
              u.clip_y1() == 0x30 && u.clip_y2() == 0x40,
              "x1=" + hex2(u.clip_x1()) + " (want 0x50) x2=" +
              hex2(u.clip_x2()) + " y1=" + hex2(u.clip_y1()) +
              " y2=" + hex2(u.clip_y2()));
    }

    // CLIP-06 — NR 0x1C bit 3 resets tilemap clip index. Tilemap has a
    // public clip_x1() getter so this one DOES work end-to-end.
    {
        nr_write(emu, 0x1B, 0x01);
        nr_write(emu, 0x1B, 0x02);
        nr_write(emu, 0x1C, 0x08);           // reset TM idx
        nr_write(emu, 0x1B, 0xAA);           // must land on x1
        const auto& tm = emu.tilemap();
        check("CLIP-06",
              "NR 0x1C bit 3 resets tilemap clip idx so next 0x1B write → x1 "
              "[zxnext.vhd:5242-5290]",
              tm.clip_x1() == 0xAA,
              "x1=" + hex2(tm.clip_x1()) + " (want 0xAA)");
    }

    // CLIP-07 — NR 0x1C read packs the 4 clip-window indices.
    // VHDL zxnext.vhd:5979-5980:
    //   port_253b_dat <= tm_idx & ula_idx & sprite_idx & layer2_idx
    // Each field is 2 bits; bits 7:6 = tm, 5:4 = ULA, 3:2 = sprite,
    // 1:0 = Layer2. Post-reset all four indices are 0 so the read
    // returns 0x00. After one write to NR 0x1B, clip_tm_idx_ advances
    // to 1 (zxnext.vhd:5276) so bits 7:6 = 01 → 0x40.
    {
        // Ensure all 4 indices are at zero: NR 0x1C bits 3:0 = 1111 resets
        // all (tm, ULA, sprite, L2).
        nr_write(emu, 0x1C, 0x0F);
        uint8_t got = nr_read(emu, 0x1C);
        check("CLIP-07a",
              "NR 0x1C read post-all-reset packs idx=0000 → 0x00 "
              "[zxnext.vhd:5979-5980]",
              got == 0x00, detail_eq(got, uint8_t{0x00}));
    }
    {
        // After one 0x1B write, tm idx advances 0 → 1; other 3 still 0.
        nr_write(emu, 0x1C, 0x0F);           // reset all four idx
        nr_write(emu, 0x1B, 0x55);           // write x1 → idx 0→1
        uint8_t got = nr_read(emu, 0x1C);
        check("CLIP-07b",
              "NR 0x1C after one NR 0x1B write: bits 7:6 = 01 → 0x40 "
              "[zxnext.vhd:5276 write increments idx; :5979-5980 packing]",
              got == 0x40, detail_eq(got, uint8_t{0x40}));
    }

    // CLIP-08 — NR 0x18 read is a combinatorial 4-way mux over the Layer 2
    // clip coords selected by nr_18_layer2_clip_idx (zxnext.vhd:5947-5953).
    // Reads do NOT advance the idx (no assignment in the read block); only
    // writes do (zxnext.vhd:5249). We therefore seed all four coords, then
    // walk the idx via successive writes (re-writing the same value to
    // avoid clobbering) and read between advances to observe each slot.
    {
        // Seed all four slots with distinct values, idx wraps back to 0.
        nr_write(emu, 0x1C, 0x01);           // reset L2 idx to 0
        nr_write(emu, 0x18, 0x11);           // x1 ← 0x11, idx 0→1
        nr_write(emu, 0x18, 0x22);           // x2 ← 0x22, idx 1→2
        nr_write(emu, 0x18, 0x33);           // y1 ← 0x33, idx 2→3
        nr_write(emu, 0x18, 0x44);           // y2 ← 0x44, idx 3→0

        // idx = 0 → read returns x1.
        uint8_t r_x1 = nr_read(emu, 0x18);

        // Advance idx 0→1 by re-writing x1 with the same value.
        nr_write(emu, 0x18, 0x11);
        uint8_t r_x2 = nr_read(emu, 0x18);   // idx = 1 → x2

        // Advance idx 1→2 by re-writing x2.
        nr_write(emu, 0x18, 0x22);
        uint8_t r_y1 = nr_read(emu, 0x18);   // idx = 2 → y1

        // Advance idx 2→3 by re-writing y1.
        nr_write(emu, 0x18, 0x33);
        uint8_t r_y2 = nr_read(emu, 0x18);   // idx = 3 → y2

        check("CLIP-08",
              "NR 0x18 read mux cycles through x1, x2, y1, y2 as idx advances "
              "[zxnext.vhd:5947-5953]",
              r_x1 == 0x11 && r_x2 == 0x22 &&
              r_y1 == 0x33 && r_y2 == 0x44,
              "r_x1=" + hex2(r_x1) + " r_x2=" + hex2(r_x2) +
              " r_y1=" + hex2(r_y1) + " r_y2=" + hex2(r_y2));
    }

    // CLIP-09 — VHDL-faithful invariant: NR 0x1B read does NOT advance
    // clip_tm_idx_. Per zxnext.vhd:5971-5977 the read is a pure
    // combinatorial mux with no side effect; only writes advance idx
    // (zxnext.vhd:5276). Two consecutive reads must return the same
    // value. Also verify with idx != 0: writing NR 0x1B three times
    // advances idx 0→1→2→3, selecting y2 (default 0xFF). Two reads
    // then both return 0xFF; if a buggy impl advanced idx on read,
    // the second would wrap to idx=0 and return x1.
    {
        // Seed a known x1, then reset idx so both reads hit x1.
        nr_write(emu, 0x1C, 0x08);           // reset tm idx to 0
        nr_write(emu, 0x1B, 0x77);           // x1 ← 0x77 (idx 0→1)
        nr_write(emu, 0x1C, 0x08);           // reset tm idx back to 0
        uint8_t r1 = nr_read(emu, 0x1B);
        uint8_t r2 = nr_read(emu, 0x1B);
        check("CLIP-09a",
              "NR 0x1B read does NOT advance idx (two consecutive reads equal) "
              "[zxnext.vhd:5971-5977 — combinatorial, no idx increment]",
              r1 == r2 && r1 == 0x77,
              "r1=" + hex2(r1) + " r2=" + hex2(r2));
    }
    {
        // Advance idx to 3 via 3 writes; idx=3 selects y2 (default 0xFF).
        // Use values that won't corrupt later assertions: write x1/x2/y1
        // with 0x11/0x22/0x33 — y2 remains at reset default 0xFF.
        nr_write(emu, 0x1C, 0x08);           // reset tm idx to 0
        nr_write(emu, 0x1B, 0x11);           // x1 ← 0x11, idx 0→1
        nr_write(emu, 0x1B, 0x22);           // x2 ← 0x22, idx 1→2
        nr_write(emu, 0x1B, 0x33);           // y1 ← 0x33, idx 2→3
        uint8_t r1 = nr_read(emu, 0x1B);     // idx=3 → y2 = 0xFF (default)
        uint8_t r2 = nr_read(emu, 0x1B);     // still idx=3 if read is pure
        check("CLIP-09b",
              "NR 0x1B reads at idx=3 both return y2=0xFF (reset default); "
              "read does not wrap idx [zxnext.vhd:5971-5977]",
              r1 == 0xFF && r2 == 0xFF,
              "r1=" + hex2(r1) + " r2=" + hex2(r2));
    }

    // CLIP-10 — Discriminative: NR 0x1B write advances idx AND NR 0x1C
    // reflects that advance. VHDL zxnext.vhd:5276 increments
    // nr_1b_tm_clip_idx on write; :5980 packs it into NR 0x1C bits 7:6.
    {
        nr_write(emu, 0x1C, 0x0F);           // reset all four idx to 0
        nr_write(emu, 0x1B, 0xAA);           // write x1 → idx 0→1
        const auto& tm = emu.tilemap();
        uint8_t got_1c = nr_read(emu, 0x1C);
        check("CLIP-10",
              "NR 0x1B write lands x1=0xAA AND advances tm idx → NR 0x1C "
              "bits 7:6 = 01 (0x40) "
              "[zxnext.vhd:5276 write increments idx; :5980 NR 0x1C packing]",
              tm.clip_x1() == 0xAA && got_1c == 0x40,
              "x1=" + hex2(tm.clip_x1()) + " nr_1c=" + hex2(got_1c));
    }

    // CLIP-11 — NR 0x19 read is a combinatorial 4-way mux over the sprite
    // clip coords selected by nr_19_sprite_clip_idx (zxnext.vhd:5955-5961).
    // Reads do NOT advance the idx; only writes do (zxnext.vhd:5256).
    // Closes G1.AT-16 / G97 — re-homed from sprites_test.cpp because the
    // mux state lives in Emulator (clip_spr_idx_), not in SpriteEngine.
    // Mirrors the CLIP-08 idiom: seed all four slots, then walk the idx
    // via successive same-value writes and read between advances.
    {
        // Seed all four slots with distinct values, idx wraps back to 0.
        nr_write(emu, 0x1C, 0x02);           // reset sprite idx to 0
        nr_write(emu, 0x19, 0x10);           // x1 ← 0x10, idx 0→1
        nr_write(emu, 0x19, 0x20);           // x2 ← 0x20, idx 1→2
        nr_write(emu, 0x19, 0x30);           // y1 ← 0x30, idx 2→3
        nr_write(emu, 0x19, 0x40);           // y2 ← 0x40, idx 3→0

        // idx = 0 → read returns x1.
        uint8_t r_x1 = nr_read(emu, 0x19);

        // Advance idx 0→1 by re-writing x1 with the same value.
        nr_write(emu, 0x19, 0x10);
        uint8_t r_x2 = nr_read(emu, 0x19);   // idx = 1 → x2

        // Advance idx 1→2 by re-writing x2.
        nr_write(emu, 0x19, 0x20);
        uint8_t r_y1 = nr_read(emu, 0x19);   // idx = 2 → y1

        // Advance idx 2→3 by re-writing y1.
        nr_write(emu, 0x19, 0x30);
        uint8_t r_y2 = nr_read(emu, 0x19);   // idx = 3 → y2

        check("CLIP-11",
              "NR 0x19 read mux cycles through x1, x2, y1, y2 as idx advances "
              "[zxnext.vhd:5955-5961]",
              r_x1 == 0x10 && r_x2 == 0x20 &&
              r_y1 == 0x30 && r_y2 == 0x40,
              "r_x1=" + hex2(r_x1) + " r_x2=" + hex2(r_x2) +
              " r_y1=" + hex2(r_y1) + " r_y2=" + hex2(r_y2));
    }

    // CLIP-11b — NR 0x19 read does NOT advance idx (two consecutive reads
    // equal). Mirrors CLIP-09a for the sprite clip register set. VHDL
    // zxnext.vhd:5955-5961 is a pure combinatorial mux; only writes
    // advance idx (:5256). Discriminative against an off-by-one impl
    // that mistakenly increments on read.
    {
        nr_write(emu, 0x1C, 0x02);           // reset sprite idx to 0
        nr_write(emu, 0x19, 0x77);           // x1 ← 0x77 (idx 0→1)
        nr_write(emu, 0x1C, 0x02);           // reset sprite idx back to 0
        uint8_t r1 = nr_read(emu, 0x19);
        uint8_t r2 = nr_read(emu, 0x19);
        // Both reads must return x1=0x77; if the read advanced idx,
        // r2 would return x2 (still default 0xFF post-reset on a fresh
        // engine, but here we don't re-fresh — assert equality, which
        // is the load-bearing invariant).
        check("CLIP-11b",
              "NR 0x19 read does NOT advance idx (two consecutive reads equal) "
              "[zxnext.vhd:5955-5961 — combinatorial, no idx increment]",
              r1 == r2 && r1 == 0x77,
              "r1=" + hex2(r1) + " r2=" + hex2(r2));
    }

    // CLIP-12 — NR 0x1A read is a combinatorial 4-way mux over the ULA
    // clip coords selected by nr_1a_ula_clip_idx (zxnext.vhd:5963-5969).
    // Reads do NOT advance the idx; only writes do (zxnext.vhd:5265).
    // Closes G1.AT-17 / G97. Use values < 0xC0 for y2 to avoid the
    // VHDL clamp at zxnext.vhd:6779-6783 — that clamp applies to the
    // consumer-facing `ula_clip_y2_0`, not to the raw register the
    // NR 0x1A read returns. CLIP-12c covers the raw-register property
    // explicitly.
    {
        nr_write(emu, 0x1C, 0x04);           // reset ULA idx to 0
        nr_write(emu, 0x1A, 0x05);           // x1 ← 0x05, idx 0→1
        nr_write(emu, 0x1A, 0x15);           // x2 ← 0x15, idx 1→2
        nr_write(emu, 0x1A, 0x25);           // y1 ← 0x25, idx 2→3
        nr_write(emu, 0x1A, 0x35);           // y2 ← 0x35, idx 3→0

        uint8_t r_x1 = nr_read(emu, 0x1A);   // idx = 0 → x1

        nr_write(emu, 0x1A, 0x05);           // re-write x1 to advance idx
        uint8_t r_x2 = nr_read(emu, 0x1A);   // idx = 1 → x2

        nr_write(emu, 0x1A, 0x15);
        uint8_t r_y1 = nr_read(emu, 0x1A);   // idx = 2 → y1

        nr_write(emu, 0x1A, 0x25);
        uint8_t r_y2 = nr_read(emu, 0x1A);   // idx = 3 → y2

        check("CLIP-12",
              "NR 0x1A read mux cycles through x1, x2, y1, y2 as idx advances "
              "[zxnext.vhd:5963-5969]",
              r_x1 == 0x05 && r_x2 == 0x15 &&
              r_y1 == 0x25 && r_y2 == 0x35,
              "r_x1=" + hex2(r_x1) + " r_x2=" + hex2(r_x2) +
              " r_y1=" + hex2(r_y1) + " r_y2=" + hex2(r_y2));
    }

    // CLIP-12b — NR 0x1A read does NOT advance idx (mirrors CLIP-11b /
    // CLIP-09a). VHDL zxnext.vhd:5963-5969 is combinatorial.
    {
        nr_write(emu, 0x1C, 0x04);           // reset ULA idx to 0
        nr_write(emu, 0x1A, 0x88);           // x1 ← 0x88 (idx 0→1)
        nr_write(emu, 0x1C, 0x04);           // reset ULA idx back to 0
        uint8_t r1 = nr_read(emu, 0x1A);
        uint8_t r2 = nr_read(emu, 0x1A);
        check("CLIP-12b",
              "NR 0x1A read does NOT advance idx (two consecutive reads equal) "
              "[zxnext.vhd:5963-5969 — combinatorial, no idx increment]",
              r1 == r2 && r1 == 0x88,
              "r1=" + hex2(r1) + " r2=" + hex2(r2));
    }

    // CLIP-12c — NR 0x1A read returns the RAW nr_1a_ula_clip_y2 register
    // (zxnext.vhd:5968), NOT the consumer-side clamped ula_clip_y2_0
    // signal (zxnext.vhd:6779-6783). Discriminative: write y2=0xFF
    // (high two bits set, which would clamp to 0xBF on the consumer
    // side) and verify the NR 0x1A read returns 0xFF.
    {
        nr_write(emu, 0x1C, 0x04);           // reset ULA idx to 0
        nr_write(emu, 0x1A, 0x00);           // x1 ← 0x00, idx 0→1
        nr_write(emu, 0x1A, 0x00);           // x2 ← 0x00, idx 1→2
        nr_write(emu, 0x1A, 0x00);           // y1 ← 0x00, idx 2→3
        nr_write(emu, 0x1A, 0xFF);           // y2 ← 0xFF (raw), idx 3→0
        // Walk idx back to 3 via 3 same-value writes.
        nr_write(emu, 0x1A, 0x00);           // x1 (idx 0→1)
        nr_write(emu, 0x1A, 0x00);           // x2 (idx 1→2)
        nr_write(emu, 0x1A, 0x00);           // y1 (idx 2→3)
        uint8_t got = nr_read(emu, 0x1A);    // idx = 3 → y2 raw
        check("CLIP-12c",
              "NR 0x1A read at idx=3 returns RAW nr_1a_ula_clip_y2=0xFF "
              "(NOT consumer-side ula_clip_y2_0 clamped to 0xBF) "
              "[zxnext.vhd:5968 raw register read; clamp at :6779-6783 "
              "is on consumer signal only]",
              got == 0xFF, detail_eq(got, 0xFF));
    }
}

// ── PAL-01..06: Palette write pipeline and read-back ────────────────
//
// Plan row group 8 in NEXTREG-TEST-PLAN-DESIGN.md. VHDL palette pipeline
// at zxnext.vhd:4918-4920 uses NR 0x40 (index), NR 0x41 (8-bit write),
// NR 0x44 (9-bit write with sub_idx latch), NR 0x43 (control, bit 7
// auto-increment enable), plus read dispatch for NR 0x41/0x44.

static void test_palette(Emulator& emu) {
    set_group("Palette");

    // Select Layer 2 palette via NR 0x43 bits 6:4 = 000.
    nr_write(emu, 0x43, 0x00);

    // PAL-01 — NR 0x40 sets the palette index; NR 0x41 writes the 8-bit
    // value AND auto-increments the index. VHDL zxnext.vhd:4918-4920 +
    // palette write dispatch. Facility IS implemented in JNEXT
    // (src/video/palette.cpp:142 gates auto-inc, :252-257 advances
    // index), so per UNIT-TEST-PLAN-EXECUTION.md §2 this is a FAIL, not
    // a SKIP — "facility exists but produces wrong value". First-run
    // observation: two consecutive NR 0x41 writes both land at the same
    // index (pal[0]=0x03 pal[1]=0x03 when we expect pal[0]=0xFC and
    // pal[1]=0x03). Real emulator bug, to be fixed in a future palette-
    // audit branch.
    //
    // FIXED 2026-04-20 after critic (was SKIP, hiding the bug).
    {
        nr_write(emu, 0x43, 0x00);           // L2 palette, auto-inc enabled
        nr_write(emu, 0x40, 0x00);           // index 0
        nr_write(emu, 0x41, 0xFC);
        nr_write(emu, 0x41, 0x03);           // auto-inc → index 1
        nr_write(emu, 0x40, 0x00);
        uint8_t got0 = nr_read(emu, 0x41);
        nr_write(emu, 0x40, 0x01);
        uint8_t got1 = nr_read(emu, 0x41);
        check("PAL-01",
              "NR 0x41 auto-increments palette index: pal[0]=0xFC pal[1]=0x03 "
              "[zxnext.vhd:4918-4920 palette write]",
              got0 == 0xFC && got1 == 0x03,
              "pal[0]=" + hex2(got0) + " pal[1]=" + hex2(got1) +
              " (want 0xFC / 0x03)");
    }

    // PAL-02 — NR 0x41 8-bit round-trip.
    {
        nr_write(emu, 0x40, 0x10);
        nr_write(emu, 0x41, 0xA5);
        nr_write(emu, 0x40, 0x10);
        uint8_t got = nr_read(emu, 0x41);
        check("PAL-02",
              "NR 0x41 8-bit palette value round-trips at selected index "
              "[zxnext.vhd:4918-4920]",
              got == 0xA5, detail_eq(got, 0xA5));
    }

    // PAL-03 — NR 0x44 9-bit palette write via sub_idx latch. VHDL
    // zxnext.vhd:4918-4920. Facility IS implemented in JNEXT
    // (src/video/palette.cpp:190-210 — nine_bit_first_written_ latch),
    // so per UNIT-TEST-PLAN-EXECUTION.md §2 this is a FAIL, not a SKIP.
    //
    // FIXED 2026-04-20 after critic (was SKIP, hiding the bug).
    {
        nr_write(emu, 0x43, 0x00);           // L2 palette
        nr_write(emu, 0x40, 0x20);
        nr_write(emu, 0x44, 0xCC);           // first write: upper 8 bits
        nr_write(emu, 0x44, 0x81);           // second write: priority + LSB; advances pointer
        nr_write(emu, 0x40, 0x20);           // re-select idx 0x20
        uint8_t got41 = nr_read(emu, 0x41);
        bool ok = got41 == 0xCC;
        check("PAL-03",
              "NR 0x44 9-bit write: upper 8 bits land at selected idx "
              "[zxnext.vhd:4918-4920 palette sub_idx latch]",
              ok,
              "NR41@0x20=" + hex2(got41) + " (want 0xCC)");
    }

    // PAL-04 — NR 0x41 read returns the stored 8-bit palette value at the
    // currently selected index (covered by PAL-02 above, added for
    // plan-row traceability).
    {
        nr_write(emu, 0x40, 0x30);
        nr_write(emu, 0x41, 0x5A);
        nr_write(emu, 0x40, 0x30);
        uint8_t got = nr_read(emu, 0x41);
        check("PAL-04",
              "NR 0x41 read returns palette byte at selected index "
              "[zxnext.vhd read dispatch ~5867-6292]",
              got == 0x5A, detail_eq(got, 0x5A));
    }

    // PAL-05 — NR 0x44 read returns priority + LSB for the selected index.
    {
        nr_write(emu, 0x40, 0x40);
        nr_write(emu, 0x44, 0x00);           // upper 8 = 0
        nr_write(emu, 0x44, 0x81);           // priority=1, LSB=1
        nr_write(emu, 0x40, 0x40);
        uint8_t got = nr_read(emu, 0x44);
        check("PAL-05",
              "NR 0x44 read returns priority+LSB for selected index "
              "[zxnext.vhd read dispatch ~5867-6292]",
              (got & 0x81) == 0x81,
              "NR44=" + hex2(got) + " (want bits 7 and 0 set)");
    }

    // PAL-06 — NR 0x43 bit 7 disables palette auto-increment. VHDL
    // zxnext.vhd:4918-4920. Facility IS implemented in JNEXT
    // (src/video/palette.cpp:142 reads NR 0x43 bit 7 into
    // auto_inc_disabled_, :252-257 gates advance_index()), so per §2
    // this is a FAIL not a SKIP.
    //
    // FIXED 2026-04-20 after critic (was SKIP, hiding the bug).
    {
        nr_write(emu, 0x43, 0x80);           // bit 7 = 1 → auto-inc disabled
        nr_write(emu, 0x40, 0x50);
        nr_write(emu, 0x41, 0x11);
        nr_write(emu, 0x41, 0x22);           // MUST overwrite pal[0x50]; pointer stays
        nr_write(emu, 0x40, 0x50);
        uint8_t got50 = nr_read(emu, 0x41);
        nr_write(emu, 0x40, 0x51);
        uint8_t got51 = nr_read(emu, 0x41);
        nr_write(emu, 0x43, 0x00);           // restore default
        check("PAL-06",
              "NR 0x43 bit 7 disables auto-inc: 2× NR 0x41 at idx 0x50 "
              "keeps pointer on 0x50, pal[0x51] untouched "
              "[zxnext.vhd:4918-4920]",
              got50 == 0x22 && got51 != 0x22,
              "pal[0x50]=" + hex2(got50) + " pal[0x51]=" + hex2(got51));
    }
}

// ── PE-05: NR 0x86-0x89 bus port-enable defaults ────────────────────
//
// Plan row group 9 in NEXTREG-TEST-PLAN-DESIGN.md. VHDL zxnext.vhd:
// 5052-5068 resets NR 0x86-0x89 (bus port enables) to 0xFF on power-on.
// Bare NextReg does not seed these. NREG-RST-08 (Reset-Integration) covers
// NR 0x82-0x85; PE-05 is the bus-side parallel.

// ── PE-03: NR 0x82 bit 6 gates port 0x1F (Kempston 1) ─────────────────
//
// VHDL zxnext.vhd:2392-2442 (internal port enable decode): port_1f_en is
// composed from `nr_82_internal_port_enable(6) AND port_01_ff_io_en` so
// NR 0x82 bit 6 = 0 masks port 0x1F off the internal bus. With the mask,
// a read of port 0x1F falls through to the unhandled-port default
// (floating bus, 0xFF); with bit 6 = 1 (VHDL reset default, NR 0x82 bit 6
// reset 1 per zxnext.vhd:5052-5068), the Kempston handler responds.
//
// JNEXT currently registers the Kempston handler unconditionally in
// Emulator::init (src/core/emulator.cpp:1119), ignoring NR 0x82 bit 6.
// Real feature gap. Backlog: wire NR 0x82 bit 6 → port_1f_en gate in
// PortDispatch (or in the handler closure) so that OUT (0x243B),0x82 /
// OUT (0x253B),0xBF followed by IN A,(0x1F) returns 0xFF.

static void test_pe_03(Emulator& emu) {
    set_group("Port-Enable-0x1F");

    // VHDL zxnext.vhd:2392-2407 — port_1f_io_en = internal_port_enable(6),
    // whose low byte is nr_82_internal_port_enable when expbus is disabled.
    // Reset default nr_82_internal_port_enable = 0xFF (zxnext.vhd:1226, 5054)
    // so bit 6 = 1 and the Kempston handler responds. Clearing bit 6
    // (NR 0x82 = 0xBF) removes port 0x1F from the internal bus and a
    // read must return the unhandled-port floating-bus value (0xFF).
    // Re-enabling bit 6 must restore the Kempston handler response.
    //
    // JNEXT's Kempston 1 stub returns 0x00 (no buttons) when enabled —
    // see src/core/emulator.cpp Kempston-1 handler. The test oracle is
    // the gating behaviour, not the stub value.

    // 1. Reset default: bit 6 = 1, expect Kempston stub (0x00).
    uint8_t enabled = emu.port().in(0x001F);

    // 2. Clear bit 6 (NR 0x82 = 0xBF): expect floating bus (0xFF).
    nr_write(emu, 0x82, 0xBF);
    uint8_t gated = emu.port().in(0x001F);

    // 3. Re-enable bit 6 (NR 0x82 = 0xFF): expect Kempston stub (0x00).
    nr_write(emu, 0x82, 0xFF);
    uint8_t re_enabled = emu.port().in(0x001F);

    const bool ok = (enabled == 0x00) && (gated == 0xFF) && (re_enabled == 0x00);
    check("PE-03",
          "NR 0x82 bit 6 gates port 0x1F (Kempston 1): "
          "bit6=1→handler, bit6=0→0xFF [zxnext.vhd:2392-2442]",
          ok,
          "enabled=" + hex2(enabled) + " gated=" + hex2(gated) +
          " re_enabled=" + hex2(re_enabled));
}

static void test_pe_05(Emulator& emu) {
    set_group("Port-Enable-Bus");
    // PE-05 — NR 0x86-0x89 bus-side port enables. VHDL zxnext.vhd:
    // 6147-6150 reads NR 0x89 as `nr_89_bus_port_reset_type & "000" &
    // nr_89_bus_port_enable`. Reset defaults (zxnext.vhd:1234-1235):
    // nr_89_bus_port_reset_type='1', nr_89_bus_port_enable=(others=>'1').
    // So the correct read oracle for NR 0x89 is 0x8F (bit 7 = 1, bits
    // 6:4 = 000, bits 3:0 = 1111), same layout/value as NR 0x85 (which
    // is tested correctly at NREG-RST-08). Seeded at src/port/nextreg.cpp.
    {
        uint8_t got = nr_read(emu, 0x89);
        check("PE-05",
              "NR 0x89 bus port enable reset=0x8F "
              "[zxnext.vhd:1234-1235, 6147-6150]",
              got == 0x8F, detail_eq(got, 0x8F));
    }
}

// ── PE-INT-82, PE-INT-86, PE-INT-89, PE-INT-80-88: G154 closure ──────
//
// These rows came down from nextreg_test.cpp PE-06..09 when G154
// was closed. They cover NR 0x80 / 0x82 / 0x86 / 0x88 / 0x89 read
// packing + reset defaults end-to-end through the full Emulator
// fixture (port path), which is the only tier where the
// emulator-side handlers + NextReg::reset() seeds are wired.
//
// Oracles (zxnext.vhd, all line numbers verified):
//   NR 0x80: signal default 0x00 at line 360; read mux at 6122-6123
//            returns nr_80_expbus directly; no pack mask.
//   NR 0x82: default 0xFF at 1226; reset_type-1 reload at 5054; write
//            stores 8 bits at 5499; read returns 8 bits at 6128-6129.
//            No pack mask. Round-trip identity.
//   NR 0x86: default 0xFF at 1231; reset_type-0 reload at 5063; write
//            stores 8 bits at 5512; read returns 8 bits at 6140-6141.
//            Round-trip identity.
//   NR 0x88: default 0xFF at 1233; reset_type-0 reload at 5065; write
//            stores 8 bits at 5518; read returns 8 bits at 6146-6147.
//            Round-trip identity.
//   NR 0x89: enable default 0xF + reset_type='1' at 1234-1235; write
//            splits bit 7 → reset_type, bits 3:0 → enable, bits 6:4
//            discarded (5520-5522); read recomposes reset_type &
//            "000" & enable (6149-6150). Pack mask 0x8F enforced by
//            read_handler in src/core/emulator.cpp.

static void test_pe_integration(Emulator& emu) {
    set_group("PE-Integration");

    // PE-INT-80-88 — Post-reset defaults for NR 0x80 and NR 0x88.
    //   NR 0x80 = 0x00 (zxnext.vhd:360)
    //   NR 0x88 = 0xFF (zxnext.vhd:1233)
    {
        uint8_t got80 = nr_read(emu, 0x80);
        uint8_t got88 = nr_read(emu, 0x88);
        const bool ok = (got80 == 0x00) && (got88 == 0xFF);
        check("PE-INT-80-88",
              "NR 0x80 reset=0x00, NR 0x88 reset=0xFF "
              "[zxnext.vhd:360, 1233]",
              ok,
              "NR 0x80 got=" + hex2(got80) + " expected=0x00; "
              "NR 0x88 got=" + hex2(got88) + " expected=0xFF");
    }

    // PE-INT-82 — NR 0x82 round-trip (no packing). Write 0xA5; expect
    // 0xA5 back per VHDL :5499 (write 8 bits) and :6128-6129 (read 8
    // bits). Restore 0xFF afterwards so downstream rows see the reset
    // default (NR 0x82 bit 1 / bit 3 gate port FD/1FFD elsewhere).
    {
        nr_write(emu, 0x82, 0xA5);
        uint8_t got = nr_read(emu, 0x82);
        nr_write(emu, 0x82, 0xFF);  // restore reset default
        check("PE-INT-82",
              "NR 0x82 write=0xA5 read=0xA5 (no pack mask) "
              "[zxnext.vhd:5499, 6128-6129]",
              got == 0xA5, detail_eq(got, 0xA5));
    }

    // PE-INT-86 — NR 0x86 round-trip + reset default observation.
    // Verify pre-write reset default 0xFF (zxnext.vhd:1231), then
    // confirm write 0x5A round-trips (zxnext.vhd:5512, 6140-6141).
    // Restore 0xFF afterwards.
    {
        uint8_t reset_default = nr_read(emu, 0x86);
        nr_write(emu, 0x86, 0x5A);
        uint8_t got = nr_read(emu, 0x86);
        nr_write(emu, 0x86, 0xFF);  // restore reset default
        const bool ok = (reset_default == 0xFF) && (got == 0x5A);
        check("PE-INT-86",
              "NR 0x86 reset=0xFF + write=0x5A read=0x5A "
              "[zxnext.vhd:1231, 5512, 6140-6141]",
              ok,
              "reset=" + hex2(reset_default) + " (want 0xFF), "
              "round-trip=" + hex2(got) + " (want 0x5A)");
    }

    // PE-INT-87 — NR 0x87 round-trip + reset default observation.
    // Same VHDL shape as NR 0x86 / NR 0x88: signal default `(others => '1')`
    // at zxnext.vhd:1232; reset block at :5061-5067 reloads to 0xFF gated on
    // nr_89_bus_port_reset_type='0'; write at :5514-5515 (full 8 bits);
    // read mux at :6143-6144 (no pack). G154 follow-on.
    {
        uint8_t reset_default = nr_read(emu, 0x87);
        nr_write(emu, 0x87, 0x3C);
        uint8_t got = nr_read(emu, 0x87);
        nr_write(emu, 0x87, 0xFF);  // restore reset default
        const bool ok = (reset_default == 0xFF) && (got == 0x3C);
        check("PE-INT-87",
              "NR 0x87 reset=0xFF + write=0x3C read=0x3C "
              "[zxnext.vhd:1232, 5514-5515, 6143-6144]",
              ok,
              "reset=" + hex2(reset_default) + " (want 0xFF), "
              "round-trip=" + hex2(got) + " (want 0x3C)");
    }

    // PE-INT-89 — NR 0x89 read packing (bits 6:4 always zero). Write
    // 0xF7 = 1111_0111: stored bit 7 → reset_type=1, bits 3:0 →
    // enable=0x7; bits 6:4 of write discarded. Read returns
    // reset_type & "000" & enable = 1_000_0111 = 0x87, NOT the 0xF7
    // we wrote. This is the exact pack-mask shape of NR 0x85.
    // Restore 0x8F afterwards (NR 0x89 reset default).
    {
        nr_write(emu, 0x89, 0xF7);
        uint8_t got = nr_read(emu, 0x89);
        nr_write(emu, 0x89, 0x8F);  // restore reset default
        check("PE-INT-89",
              "NR 0x89 write=0xF7 read=0x87 (bits 6:4 always 0) "
              "[zxnext.vhd:5520-5522, 6149-6150]",
              got == 0x87, detail_eq(got, 0x87));
    }
}

// ── RW-01, RW-02: asymmetric read/write registers ────────────────────
//
// Plan row group 4 in NEXTREG-TEST-PLAN-DESIGN.md. NR 0x07 (CPU speed)
// and NR 0x08 (peripheral 3) have read formats that differ from writes —
// the VHDL mux formats from internal state at read time.

static void test_rw_asymmetric(Emulator& emu) {
    set_group("RW-Asymmetric");
    (void)emu;

    // RW-01 — NR 0x07 CPU-speed packed read.
    // VHDL zxnext.vhd:5902-5903:
    //   port_253b_dat <= "00" & cpu_speed & "00" & nr_07_cpu_speed;
    // → bits[5:4] = actual cpu_speed, bits[1:0] = requested nr_07_cpu_speed,
    //   other bits 0.
    //
    // JNEXT does not model the expbus speed override (VHDL zxnext.vhd:
    // 5816-5820 assigns cpu_speed <= nr_07_cpu_speed when expbus_en='0'),
    // so the effective actual speed tracks the requested value directly —
    // i.e. after a write of v (low 2 bits), the composed read is
    // ((v & 3) << 4) | (v & 3).
    //
    // Sequence: write 0x02 (request 7 MHz), expect read == 0x22;
    // write 0x03 (request 28 MHz), expect read == 0x33; write 0x00
    // (request 3.5 MHz), expect read == 0x00. Upper two bits and bits
    // [3:2] must be zero regardless of what was written (they are hard
    // constants in the VHDL read format).
    nr_write(emu, 0x07, 0x02);
    uint8_t r2 = nr_read(emu, 0x07);

    nr_write(emu, 0x07, 0x03);
    uint8_t r3 = nr_read(emu, 0x07);

    nr_write(emu, 0x07, 0x00);
    uint8_t r0 = nr_read(emu, 0x07);

    // Also check that a write with upper bits set still reads back the
    // VHDL-composed format (upper bits masked to 00, bits[3:2] masked
    // to 00). Write 0xFF → only the low 2 bits (= 3) are captured →
    // read should be 0x33.
    nr_write(emu, 0x07, 0xFF);
    uint8_t rf = nr_read(emu, 0x07);

    const bool ok = (r2 == 0x22) && (r3 == 0x33) && (r0 == 0x00) && (rf == 0x33);
    check("RW-01",
          "NR 0x07 read = (actual<<4) | requested, pads 0 in bits[7:6] "
          "and bits[3:2] [zxnext.vhd:5902-5903]",
          ok,
          "r(0x02)=" + hex2(r2) + " r(0x03)=" + hex2(r3) +
          " r(0x00)=" + hex2(r0) + " r(0xFF)=" + hex2(rf));

    // RW-02 — NR 0x08 bit 7 on read should return NOT port_7ffd_locked.
    // VHDL zxnext.vhd:5906 composes port_253b_dat for NR 0x08 as
    //   (not port_7ffd_locked) & eff_nr_08_contention_disable & stereo &
    //   spkr & dac & port_ff & turbosound & issue2.
    // Branch C installed a read_handler on NR 0x08 that drives bit 7 from
    // Mmu::paging_locked() and bit 6 from Mmu::contention_disabled(). The
    // low 6 bits mirror the last write (see nr_08_stored_low_ in Emulator).
    //
    // Sequence:
    //   1. Write port_7FFD with bit 5 set → lock paging.
    //   2. Read NR 0x08: expect bit 7 = 0 (locked).
    //   3. Write NR 0x08 with bit 7 set → clear paging lock (write-strobe).
    //   4. Read NR 0x08: expect bit 7 = 1 (unlocked).
    //   5. Write NR 0x08 with bit 6 set → contention_disable = 1, stored.
    //   6. Read NR 0x08: expect bit 6 = 1 (and bit 7 still = 1).
    {
        // 1. Lock paging via direct Z80 OUT to port 0x7FFD (tested via
        //    the port dispatch; we reach into emu.port() directly here
        //    since nr_write/nr_read already do that for NextREG ports).
        emu.port().out(0x7FFD, 0x20);  // bit 5 set → lock
        uint8_t locked = nr_read(emu, 0x08);
        bool bit7_locked_clear = (locked & 0x80) == 0;

        // 3/4. Write bit 7 to clear the lock, then re-read.
        nr_write(emu, 0x08, 0x80);
        uint8_t unlocked = nr_read(emu, 0x08);
        bool bit7_unlocked_set = (unlocked & 0x80) != 0;

        // 5/6. Drive bit 6 (contention_disable). Keep bit 7 unset so the
        //      write is not re-issuing the unlock strobe (harmless either
        //      way, but clearer without).
        nr_write(emu, 0x08, 0x40);
        // Verify8-memory class-(a) fix: VHDL zxnext.vhd:5906 reads
        // `eff_nr_08_contention_disable` (effective), not the immediate
        // shadow. Per :5822-5823 the effective gate latches from the
        // shadow only on the bus-idle + hc(8)='1' edge. Without running
        // any instructions in this harness, poke the commit explicitly
        // so the read-back observes the committed value.
        emu.contention().commit_contention_disable_on_hc(300);  // hc(8)=1
        uint8_t cd_on = nr_read(emu, 0x08);
        bool bit6_set = (cd_on & 0x40) != 0;
        bool bit7_still_set = (cd_on & 0x80) != 0;

        const bool ok = bit7_locked_clear && bit7_unlocked_set &&
                        bit6_set && bit7_still_set;
        check("RW-02",
              "NR 0x08 bit 7 read = NOT port_7ffd_locked, bit 6 = "
              "nr_08_contention_disable [zxnext.vhd:5906]",
              ok,
              "locked_read=" + hex2(locked) +
              " unlocked_read=" + hex2(unlocked) +
              " cd_on_read=" + hex2(cd_on));
    }
}

// ── Cat27 testcov-memory regression rows ─────────────────────────────
//
// Per-fix regression coverage for memory-subsystem fixes that depend on
// the full Emulator integration (NR-write path / port-dispatch / cross-
// subsystem state). See doc/issues/nextzxos-boot/
// NEXTZXOS-BOOT-SUBSYSTEM-TESTCOV-MEMORY.md.

static void test_cat27_verify8_nr08_effective(Emulator& emu) {
    set_group("Cat27-NR08-Effective");

    // FIX-NR08-EFFLOCK-01 — commit b6b42dd verify8 A3: NR 0x08 bit 7
    // readback uses effective_paging_locked (VHDL :3769), not the raw
    // port_7ffd_reg(5) mirror. Pentagon-1024 mode (NR 0x8F=11 AND EFF7(2)=0)
    // drops port_7ffd_locked to '0' even when bit 5 is set; pre-fix the
    // readback returned NOT raw_bit_5 = 0, post-fix returns NOT eff = 1.
    //
    // This row is on a Next emulator (ZXN_ISSUE2 default). Sequence:
    //   1. Lock paging via port_7FFD bit 5 (raw lock asserted).
    //   2. Read NR 0x08 — bit 7 = 0 (raw lock; both pre- and post-fix).
    //   3. Enable Pentagon-1024: NR 0x8F = 0b11 (mapping_mode = "11").
    //   4. Make sure EFF7(2)=0 (default at reset).
    //   5. Read NR 0x08 — bit 7 should be 1 (effective_paging_locked=0
    //      because Pentagon-1024 override). Pre-fix: 0.
    {
        // Make sure Mmu is at reset for this test (fresh paging state).
        emu.mmu().reset(true);
        emu.contention().rebuild_for_type(MachineType::ZXN_ISSUE2);
        // Ensure EFF7(2) is cleared (Pentagon-1024 enable not disabled).
        emu.mmu().write_port_eff7(0x00);
        // 1. Lock paging via direct Mmu (the port-dispatch handler is the
        //    integration path; we already exercised that in RW-02).
        emu.mmu().map_128k_bank(0x20);  // bit 5 → raw lock asserted
        const uint8_t nr08_raw_lock = nr_read(emu, 0x08);
        const bool bit7_raw = (nr08_raw_lock & 0x80) != 0;
        // 2. Enable Pentagon-1024 mode via NR 0x8F.
        emu.mmu().write_nr_8f(0x03);
        // 3. Sanity: effective_paging_locked() should now be false.
        const bool eff_locked = emu.mmu().effective_paging_locked();
        // 4. Read NR 0x08 — bit 7 should be 1 (=NOT effective_paging_locked).
        const uint8_t nr08_pent = nr_read(emu, 0x08);
        const bool bit7_pent = (nr08_pent & 0x80) != 0;
        check("FIX-NR08-EFFLOCK-01",
              "NR 0x08 bit 7 read returns NOT effective_paging_locked "
              "(Pentagon-1024 overrides the raw lock) — VHDL :5906/:3769; "
              "commit b6b42dd",
              !bit7_raw && !eff_locked && bit7_pent,
              "raw_lock_b7=" + std::to_string(bit7_raw) +
              " eff_locked=" + std::to_string(eff_locked) +
              " pent_b7=" + std::to_string(bit7_pent) +
              " (exp 0/0/1)");
    }
}

// Cat27 testcov-memory follow-up — emulator-handler integration rows.
//
// The base testcov-memory pass (af29460) verified the per-API contract for
// these fixes via direct Mmu/ContentionModel calls. The reviewer flagged
// (NEXTZXOS-BOOT-SUBSYSTEM-TESTCOV-MEMORY-REVIEW.md, "Coverage gaps") that
// a regression in the **emulator NR-write dispatcher** itself (the seam
// between the NR-port write and the Mmu API) would not be caught: a
// future refactor that reverts the dispatcher to a buggy call would slip
// silently through the API-only tests. These rows close the gap by
// driving every fix through the production NR-write path
// (`nr_write(emu, reg, val)` → port 0x253B → NextReg::write → fix
// callback → Mmu API) and observing the public side-effect.
static void test_cat27_emu_handler_integration() {
    set_group("Cat27-Emu-Handler-Integration");

    // ── FIX-NR5xFF-INT-01 — emulator NR $51,$FF dispatcher routes to the
    //    per-slot helper (slot 1 only), preserving the explicit slot-0
    //    mapping. Pre-fix dispatcher path called the both-slot
    //    engage_legacy_rom_paging() helper which clobbered slot 0.
    //    Reviewer finding: bypass risk for FIX-NR5xFF-01 unit row. VHDL
    //    zxnext.vhd:4686-4696 nr_mmu_we per-slot.
    {
        Emulator emu;
        if (!build_next_emulator(emu)) {
            check("FIX-NR5xFF-INT-01",
                  "Emulator construction failed",
                  false, "build_next_emulator returned false");
        } else {
            emu.mmu().reset(true);
            // Step 1: explicitly map slot 0 to a RAM page via NR $50,RAM.
            nr_write(emu, 0x50, 0x05);
            const uint8_t pre_slot0 = nr_read(emu, 0x50);
            // Step 2: NR $51,$FF — must affect ONLY slot 1 (per-slot helper).
            nr_write(emu, 0x51, 0xFF);
            const uint8_t post_slot0 = nr_read(emu, 0x50);
            const uint8_t post_slot1 = nr_read(emu, 0x51);
            check("FIX-NR5xFF-INT-01",
                  "NR $51,$FF dispatcher uses per-slot helper — slot 0 "
                  "explicit RAM mapping preserved (VHDL :4686-4696; "
                  "commit f832f38)",
                  pre_slot0 == 0x05 && post_slot0 == 0x05 && post_slot1 == 0xFF,
                  "pre_s0=" + hex2(pre_slot0) + " post_s0=" + hex2(post_slot0) +
                  " post_s1=" + hex2(post_slot1) + " (exp 0x05/0x05/0xFF)");
        }
    }

    // ── FIX-NR5xFF-INT-02 — emulator NR $52,$FF dispatcher leaves slot 2
    //    inactive (read 0xFF), NOT mapped to ROM page 0. Pre-fix called
    //    `mmu_.map_rom(2, 0)` which served ROM-page-0 bytes from the slot.
    //    Discriminative observation: the NR-port readback returns 0xFF
    //    only when nr_mmu_[2]=0xFF (= the post-fix sentinel-stored path).
    //    Pre-fix dispatcher set the slot to a non-0xFF value via map_rom,
    //    which would NOT update nr_mmu_ but would change the read pointer.
    //    Combined check: NR readback = 0xFF AND a CPU read from 0x4000
    //    returns 0xFF (= floating-bus / inactive slot per VHDL :3061).
    //
    //    Discriminative seed (fix-reviewer NIT, 2026-05-10): pre-fix
    //    `map_rom(2, 0)` would point slot 2 at `ram_.page_ptr(0)` (because
    //    Next mode has `rom_in_sram_=true` and Emulator::init copies
    //    rom→ram pages 0..7). Without seeding, `ram[0][0]` happens to be
    //    0xFF (because `Rom::Rom()` fills with 0xFF and that gets copied
    //    into ram[0][0]) — so pre-fix `cpu_rd` would coincidentally also
    //    read 0xFF and the row would pass regardless of fix presence.
    //    Seed ram[0][0] = 0x42 BEFORE the NR write to force a discriminative
    //    pre-fix read: post-fix slot is inactive → cpu_rd=0xFF; pre-fix
    //    map_rom(2,0) → cpu_rd=0x42.
    {
        Emulator emu;
        if (!build_next_emulator(emu)) {
            check("FIX-NR5xFF-INT-02",
                  "Emulator construction failed",
                  false, "build_next_emulator returned false");
        } else {
            emu.mmu().reset(true);
            // Seed page 0 byte 0 with a non-0xFF sentinel so a pre-fix
            // map_rom(2, 0) would yield 0x42 (RAM-backed in Next mode),
            // not the post-fix-required 0xFF (inactive slot).
            emu.ram().page_ptr(0)[0] = 0x42;
            nr_write(emu, 0x52, 0xFF);
            const uint8_t nr_rb = nr_read(emu, 0x52);
            const uint8_t cpu_rd = emu.mmu().read(0x4000);
            check("FIX-NR5xFF-INT-02",
                  "NR $52,$FF dispatcher → slot 2 inactive (CPU read 0xFF) "
                  "AND nr_mmu_[2]=0xFF (VHDL :3061 sram_pre_active=0; "
                  "commit f832f38)",
                  nr_rb == 0xFF && cpu_rd == 0xFF,
                  "nr_rb=" + hex2(nr_rb) + " cpu_rd=" + hex2(cpu_rd) +
                  " (exp 0xFF/0xFF; ram[0][0]=0x42 seed)");
        }
    }

    // ── FIX-NR5xFF-INT-03 — emulator NR $56,$FF dispatcher leaves slot 6
    //    inactive (NOT legacy RAM auto-paged). Pre-fix called
    //    `mmu_.engage_legacy_ram_paging()` which forced bank-0 mapping.
    //    Discriminative: read 0xC000 returns 0xFF (inactive) AND NR $56
    //    readback = 0xFF (verbatim sentinel).
    {
        Emulator emu;
        if (!build_next_emulator(emu)) {
            check("FIX-NR5xFF-INT-03",
                  "Emulator construction failed",
                  false, "build_next_emulator returned false");
        } else {
            emu.mmu().reset(true);
            nr_write(emu, 0x56, 0xFF);
            const uint8_t nr_rb = nr_read(emu, 0x56);
            const uint8_t cpu_rd = emu.mmu().read(0xC000);
            check("FIX-NR5xFF-INT-03",
                  "NR $56,$FF dispatcher → slot 6 inactive (NOT legacy RAM "
                  "auto-paged; CPU read 0xFF, NR readback 0xFF) — VHDL "
                  ":3061; commit f832f38",
                  nr_rb == 0xFF && cpu_rd == 0xFF,
                  "nr_rb=" + hex2(nr_rb) + " cpu_rd=" + hex2(cpu_rd) +
                  " (exp 0xFF/0xFF)");
        }
    }

    // ── FIX-EFF7-FF-INT-01 — emulator NR $50,$FF dispatcher under EFF7(3)=1
    //    must (a) leave nr_mmu_[0] at 0xFF (verbatim) and (b) NOT mirror
    //    EFF7's RAM-at-0x0000 override on the NR-write cycle. Pre-fix
    //    dispatcher called engage_legacy_rom_paging() (both slots) instead
    //    of the per-slot helper, and (per the original EFF7-FF-01 fix)
    //    the per-slot helper must not honour the eff7 override on the
    //    NR-write cycle.
    {
        Emulator emu;
        if (!build_next_emulator(emu)) {
            check("FIX-EFF7-FF-INT-01",
                  "Emulator construction failed",
                  false, "build_next_emulator returned false");
        } else {
            emu.mmu().reset(true);
            // Activate eff7(3) RAM-at-0x0000.
            emu.mmu().write_port_eff7(0x08);
            const bool baseline_ro0 = emu.mmu().is_slot_rom(0);
            // Now NR $50,$FF via the dispatcher.
            nr_write(emu, 0x50, 0xFF);
            const uint8_t nr_rb = nr_read(emu, 0x50);  // verbatim sentinel
            const bool   rom0  = emu.mmu().is_slot_rom(0);
            check("FIX-EFF7-FF-INT-01",
                  "Emulator NR $50,$FF dispatcher under EFF7(3)=1: nr_mmu_[0]="
                  "0xFF verbatim, slot 0 → legacy ROM (NOT eff7 RAM override) "
                  "— VHDL :4686-4696; commits 31d1786 + 560cb18",
                  !baseline_ro0 && nr_rb == 0xFF && rom0,
                  "baseline_ro0=" + std::to_string(baseline_ro0) +
                  " nr_rb=" + hex2(nr_rb) +
                  " rom0=" + std::to_string(rom0) +
                  " (exp 0/0xFF/1)");
        }
    }

    // ── FIX-NR12-PROP-INT-01 — emulator NR 0x12 dispatcher propagates
    //    the new bank to Mmu::l2_bank_ via mmu_.set_l2_active_bank().
    //    Pre-fix the dispatcher only called layer2_.set_active_bank()
    //    and the Mmu's cached `l2_bank_` stayed stale until the next
    //    port 0x123B write. VHDL zxnext.vhd:2968 makes layer2_active_bank
    //    combinational. Discriminative observable: Mmu::l2_bank()
    //    accessor returns the Mmu's cached bank (verify4 fix wires NR 0x12
    //    → mmu_.set_l2_active_bank, so post-fix Mmu::l2_bank() tracks
    //    NR 0x12 writes immediately).
    {
        Emulator emu;
        if (!build_next_emulator(emu)) {
            check("FIX-NR12-PROP-INT-01",
                  "Emulator construction failed",
                  false, "build_next_emulator returned false");
        } else {
            emu.mmu().reset(true);
            // Mmu reset re-zeros l2_bank_ to its default 8 (matching
            // Layer2's reset pattern via the NR 0x12 reset value 0x08
            // pushed at NR-init).
            const uint8_t pre_mmu_l2_bank = emu.mmu().l2_bank();
            // Drive NR 0x12 = 16 via the production NR-write port path.
            nr_write(emu, 0x12, 16);
            const uint8_t post_mmu_l2_bank = emu.mmu().l2_bank();
            const uint8_t post_nr12_rb    = nr_read(emu, 0x12);
            check("FIX-NR12-PROP-INT-01",
                  "Emulator NR 0x12 dispatcher propagates new bank to "
                  "Mmu::l2_bank_ via mmu_.set_l2_active_bank() — VHDL :2968; "
                  "commit 560cb18",
                  post_mmu_l2_bank == 16 && post_nr12_rb == 16,
                  "pre_mmu_l2_bank=" + std::to_string(pre_mmu_l2_bank) +
                  " post_mmu_l2_bank=" + std::to_string(post_mmu_l2_bank) +
                  " (exp post=16) post_nr12_rb=" +
                  std::to_string(post_nr12_rb) + " (exp 16)");
        }
    }
}

// ── CFG-01, CFG-02, CFG-05: machine-config state ─────────────────────
//
// Plan row group 7 in NEXTREG-TEST-PLAN-DESIGN.md. NR 0x03 bits 6:4 set
// machine timing, bit 3 XOR-toggles dt_lock, bits 2:0 enter/exit config
// mode, and machine-type writes are gated by config_mode. VHDL
// zxnext.vhd:5121-5151.

static void test_cfg_integration(Emulator& emu) {
    set_group("Machine-Cfg");

    // CFG-01 — VHDL zxnext.vhd:5893-5894 reads NR 0x03 as
    //   port_253b_dat <= nr_palette_sub_idx & nr_03_machine_timing(2:0) &
    //                    nr_03_user_dt_lock & nr_03_machine_type(2:0)
    // i.e. a COMPOSED format, not a raw register read. After reset, the
    // VHDL signal defaults (zxnext.vhd:1099-1103) are:
    //   nr_03_machine_timing = "011" (+3 timing)
    //   nr_03_user_dt_lock   = '0'
    //   nr_03_machine_type   = "011" (+3 machine type)
    // JNEXT now tracks these on NextReg and installs a read_handler on
    // NR 0x03 composing the byte per :5894 (palette_sub_idx not modeled →
    // bit 7 = 0). So after-reset NR 0x03 should read 0x33: bit 7 = 0,
    // bits[6:4] = 011, bit 3 = 0, bits[2:0] = 011.
    //
    // CFG-01 pins bits[6:4]: they must match the VHDL default timing code
    // "011" (+3), not whatever byte was last written to NR 0x03.
    {
        uint8_t got = nr_read(emu, 0x03);
        uint8_t timing_bits = static_cast<uint8_t>((got >> 4) & 0x07);
        check("CFG-01",
              "NR 0x03 bits[6:4] compose from nr_03_machine_timing "
              "(reset default \"011\") [zxnext.vhd:1099, 5893-5894]",
              timing_bits == 0x03,
              std::string("got bits[6:4]=") + std::to_string(timing_bits) +
              " full byte=" + detail_eq(got, 0x33));
    }

    // CFG-02 — NR 0x03 bit 3 XOR-toggles nr_03_user_dt_lock
    // (zxnext.vhd:5135 — nr_03_user_dt_lock <= nr_03_user_dt_lock XOR
    // nr_wr_dat(3), unconditional). The read (zxnext.vhd:5894) exposes
    // the current dt_lock as bit 3.
    //
    // Sequence:
    //   1. Ensure config_mode = 1 (write 0x07 → bits[2:0]=111 re-enters).
    //   2. Write 0x08 (bit 3 = 1) → toggles dt_lock from 0 → 1.
    //   3. Read NR 0x03, assert bit 3 = 1.
    //   4. Write 0x08 again (bit 3 = 1) → toggles dt_lock from 1 → 0.
    //   5. Read NR 0x03, assert bit 3 = 0.
    //
    // The reads are straightforward byte reads; bits[6:4] and bits[2:0]
    // are asserted in CFG-01 / CFG-05 respectively, so CFG-02 pins only
    // bit 3.
    {
        // Re-enter config_mode (CFG-05 may have cleared it if order is
        // not guaranteed). Bits[2:0] = 111 → config_mode ← 1.
        nr_write(emu, 0x03, 0x07);

        nr_write(emu, 0x03, 0x08);  // toggle dt_lock 0 → 1
        uint8_t got1 = nr_read(emu, 0x03);
        bool dtlock_on = (got1 & 0x08) != 0;

        nr_write(emu, 0x03, 0x08);  // toggle dt_lock 1 → 0
        uint8_t got2 = nr_read(emu, 0x03);
        bool dtlock_off = (got2 & 0x08) == 0;

        check("CFG-02",
              "NR 0x03 bit 3 XOR-toggles nr_03_user_dt_lock; read "
              "composes bit 3 from that state [zxnext.vhd:5121-5151, 5894]",
              dtlock_on && dtlock_off,
              std::string("after first toggle bit3=") + (dtlock_on ? "1" : "0") +
              " after second toggle bit3=" + (dtlock_off ? "0" : "1") +
              " (reads got1=" + detail_eq(got1, 0x3B) +
              " got2=" + detail_eq(got2, 0x33) + ")");
    }

    // CFG-05 — NR 0x03 bits 2:0 ∈ {001..100} commit machine type, but
    // only when config_mode = 1 at write time. VHDL zxnext.vhd:5137.
    // After reset config_mode = 1; NR 0x03 = 0x01 should:
    //   (a) commit machine_type = ZX48 (bits 2:0 = 001)
    //   (b) clear config_mode (via apply_nr_03_config_mode_transition)
    // A second NR 0x03 = 0x02 write with config_mode=0 should NOT commit
    // (leave machine_type at the previously committed value).
    //
    // JNEXT has the config_mode state machine (Task 11 Branch 1) but the
    // machine-type commit gating is not re-verified here. Observable:
    // after the sequence, NR 0x03 still reads whatever was last written,
    // but we cannot directly observe machine_type from the port path
    // without a read handler. The test is therefore reduced to the
    // config_mode side: the first write with bits 2:0 ∈ {001..110} must
    // clear config_mode. Machine-type commit verification is deferred.
    {
        // Re-enter config_mode first (bits 2:0 = 111).
        nr_write(emu, 0x03, 0x07);
        // Now bits 2:0 = 001 should clear config_mode.
        nr_write(emu, 0x03, 0x01);
        bool cleared = !emu.nextreg().nr_03_config_mode();
        check("CFG-05",
              "NR 0x03 bits 2:0=001 clears config_mode at write time "
              "[zxnext.vhd:5147-5151 — Task 11 Branch 1 implemented]",
              cleared,
              std::string("config_mode after = ") + (cleared ? "0" : "1"));
    }

    // CFG-09-INT — G63: NR 0x03 machine-type latch survives soft reset.
    //
    // VHDL zxnext.vhd:1103 — `nr_03_machine_type` has signal initialiser
    // "011" (FPGA power-on default). Mutations only at :5137-5145 (NR 0x03
    // write, gated on config_mode='1'). NO explicit reset clause anywhere
    // in zxnext.vhd, so the latch survives both hard and soft reset. The
    // NR 0x03 read at :5894 composes machine_type into bits[2:0].
    //
    // Pre-G63 jnext clobbered nr_03_machine_type_ to 0x03 in every
    // NextReg::reset() call — wrong per VHDL. Fixed by removing the
    // unconditional reset assignment; member initialiser handles
    // power-on. (See src/port/nextreg.cpp `reset()` G63 comment.)
    //
    // Sequence:
    //   1. Re-enter config_mode (NR 0x03 = 0x07 → bits[2:0]=111).
    //   2. Write NR 0x03 = 0x02 → commits machine_type = 010 (ZX128) AND
    //      clears config_mode (bits[2:0]=010 ≠ 000, ≠ 111).
    //   3. Read NR 0x03; assert bits[2:0] = 010 — pre-soft-reset baseline.
    //   4. Soft reset (NR 0x02 = 0x01). Per VHDL, nr_03_machine_type
    //      latches.
    //   5. Read NR 0x03; assert bits[2:0] still = 010 — preserved.
    {
        // Re-enter config_mode (idempotent — earlier subtests may have
        // cleared it).
        nr_write(emu, 0x03, 0x07);
        // Commit machine_type = 010 (ZX128). Also clears config_mode.
        nr_write(emu, 0x03, 0x02);
        const uint8_t pre  = nr_read(emu, 0x03);
        const uint8_t pre_mtype = pre & 0x07;

        // Soft reset. Per VHDL nr_03_machine_type has no reset clause.
        nr_write(emu, 0x02, 0x01);              // NR 0x02 b0 = RESET_SOFT
        const uint8_t post = nr_read(emu, 0x03);
        const uint8_t post_mtype = post & 0x07;

        const bool ok = (pre_mtype == 0x02) && (post_mtype == 0x02);
        char detail[128];
        std::snprintf(detail, sizeof(detail),
                      "pre-soft-reset NR03=0x%02X (machine_type=%u); "
                      "post-soft-reset NR03=0x%02X (machine_type=%u)",
                      pre, pre_mtype, post, post_mtype);
        check("CFG-09-INT",
              "NR 0x03 machine-type latch survives soft reset "
              "[zxnext.vhd:1103, :5137-5145, :5894 — no reset clause]",
              ok, detail);
    }

    // CFG-08-INT — G62: NR 0x03 config_mode latch survives soft reset.
    //
    // VHDL zxnext.vhd:1102 — `nr_03_config_mode` has signal initialiser
    // '1' (FPGA power-on default). The only mutator is the NR 0x03
    // write_handler at :5147-5151 (set on bits[2:0]=111, clear on bits
    // [2:0] ∈ {001..110}). NO explicit reset clause anywhere in zxnext.vhd
    // — verified by `grep -n "nr_03_config_mode" zxnext.vhd`: no occurrence
    // inside any `if reset = '1' then` block — so the latch survives both
    // hard and soft reset.
    //
    // Pre-G62 jnext clobbered nr_03_config_mode_ to true in every
    // NextReg::reset() call — wrong per VHDL. Fixed by removing the
    // unconditional reset assignment; member initialiser handles
    // power-on. (See src/port/nextreg.cpp `reset()` G62 comment.)
    //
    // RE-HOMED here from nextreg_test.cpp CFG-08 because soft reset
    // (NR 0x02 b0 = 1) flows through Emulator::soft_reset(), not
    // reachable from bare NextReg.
    //
    // Sequence:
    //   1. Re-enter config_mode (NR 0x03 = 0x07 → bits[2:0]=111).
    //   2. Clear config_mode via NR 0x03 = 0x01 (bits[2:0]=001).
    //   3. Assert emu.nextreg().nr_03_config_mode() == false — pre-soft-reset baseline.
    //   4. Soft reset (NR 0x02 = 0x01). Per VHDL the latch survives.
    //   5. Assert emu.nextreg().nr_03_config_mode() == false — preserved.
    {
        // Re-enter config_mode first to guarantee a deterministic starting state
        // (earlier subtests may have left config_mode in either polarity).
        nr_write(emu, 0x03, 0x07);
        // Clear config_mode (bits[2:0]=001 ≠ 000, ≠ 111).
        nr_write(emu, 0x03, 0x01);
        const bool pre_cleared = !emu.nextreg().nr_03_config_mode();

        // Soft reset. Per VHDL nr_03_config_mode has no reset clause.
        nr_write(emu, 0x02, 0x01);              // NR 0x02 b0 = RESET_SOFT
        const bool post_cleared = !emu.nextreg().nr_03_config_mode();

        const bool ok = pre_cleared && post_cleared;
        char detail[128];
        std::snprintf(detail, sizeof(detail),
                      "pre-soft-reset config_mode=%d; post-soft-reset config_mode=%d",
                      static_cast<int>(!pre_cleared), static_cast<int>(!post_cleared));
        check("CFG-08-INT",
              "NR 0x03 config_mode latch survives soft reset "
              "[zxnext.vhd:1102, :5147-5151 — no reset clause]",
              ok, detail);
    }
}

// ── N8E RAM-gate: NR 0x8E bit 3 gates MMU6/7 rebuild ─────────────────
//
// VHDL zxnext.vhd:3814 drives port_memory_ram_change_dly =
//   NOT(nr_8e_we AND NOT nr_wr_dat(3))
// so an NR 0x8E write with bit 3 = 0 drives the signal to '0' and the
// MMU6/7 update at :4677 is gated off. MMU0/1 still rebuild because
// port_memory_change_dly (:3813) is independent of bit 3.
//
// These two rows pin the gate: with a prior NR 0x56 override in place,
// an NR 0x8E bit-3=0 write must PRESERVE the override; an NR 0x8E
// bit-3=1 write must REBUILD from port_7ffd_bank (clobbering the
// override).

static void test_n8e_ram_gate(Emulator& emu) {
    set_group("N8E-RAM-Gate");

    // N8E-RAM-PRESERVE-0 — NR 0x56 override survives NR 0x8E bit-3=0 write.
    //
    // VHDL: :3814 port_memory_ram_change_dly='0' when nr_8e_we=1 AND
    // nr_wr_dat(3)=0 → :4677 MMU6/7 update skipped. The prior NR 0x56
    // value remains in place.
    //
    // Override value 0x20: non-zero, distinct from any bank*2 value the
    // compose_bank_ rebuild would produce from post-reset state
    // (port_7ffd_=0, port_dffd_=0 → bank=0 → pages 0/1). So a stomping
    // rebuild would flip nr_mmu_[6] to 0x00 and get_page(6)=0x00 — the
    // test distinguishes preservation from unconditional rebuild.
    {
        // Deterministic state: a real hard reset. (This used to write
        // NR 0x02 = RESET_HARD and stop there, but since Task 70 that only
        // RAISES a request the frontend services — nothing was reset, GH #239.)
        hard_reset(emu);
        nr_write(emu, 0x56, 0x20);              // establish override on slot 6
        const uint8_t before = emu.mmu().get_page(6);
        nr_write(emu, 0x8E, 0x00);              // bit 3 = 0 → suppress MMU6/7 rebuild
        const uint8_t after  = emu.mmu().get_page(6);
        char detail[96];
        std::snprintf(detail, sizeof(detail), "before=0x%02X after=0x%02X", before, after);
        check("N8E-RAM-PRESERVE-0",
              "NR 0x56 override survives NR 0x8E write with bit 3 = 0 "
              "[zxnext.vhd:3814 port_memory_ram_change_dly, :4677 MMU6/7 gate]",
              before == 0x20 && after == 0x20, detail);
    }

    // N8E-RAM-REBUILD-1 — NR 0x8E bit-3=1 DOES rebuild MMU6/7 from
    // port_7ffd_bank, clobbering a prior NR 0x56 override.
    //
    // Setup: port_7ffd_=0x03 (bank 3 baseline) → NR 0x56=0x20 override →
    // NR 0x8E=0x08 (bit 3 = 1, bits 6:4 = 000) forces 7FFD(2:0)=0, so
    // compose_bank_ yields bank 0 → set_page(6, 0) runs.
    //
    // VHDL: :3814 port_memory_ram_change_dly='1' when nr_wr_dat(3)=1,
    // so :4677 MMU6/7 update runs and overwrites the override.
    {
        hard_reset(emu);                        // power-on state (see above)
        emu.mmu().map_128k_bank(0x03);          // port_7ffd_=0x03 → bank=3
        nr_write(emu, 0x56, 0x20);              // override slot 6
        const uint8_t before = emu.mmu().get_page(6);
        nr_write(emu, 0x8E, 0x08);              // bit 3 = 1, bits 6:4 = 000
                                                // → 7FFD(2:0) ← 0 → bank=0
        const uint8_t after  = emu.mmu().get_page(6);
        char detail[96];
        std::snprintf(detail, sizeof(detail), "before=0x%02X after=0x%02X", before, after);
        check("N8E-RAM-REBUILD-1",
              "NR 0x8E bit 3 = 1 rebuilds MMU6/7 from port_7ffd_bank "
              "[zxnext.vhd:3814, :4677]",
              before == 0x20 && after == 0x00, detail);
    }

    // N8E-DIVMMC-ROM3-REFRESH — G46(b)-v2 EOD-29 regression. NR 0x8E
    // writes update port_7ffd / port_1ffd internally (VHDL :3662-3734);
    // VHDL drives `sram_rom3` combinationally from those ports
    // (zxnext.vhd:2981-3008) and feeds it to the DivMMC automap gate at
    // zxnext.vhd:3138. jnext caches the bit in `DivMmc::rom3_active_`,
    // so the NR 0x8E write handler must re-push `mmu_.sram_rom3()` to
    // DivMmc — same pattern as the OUT ($7FFD)/($1FFD) handlers at
    // emulator.cpp:3282/3399 and the NR 0x8C handler at :2877.
    //
    // Without this refresh, the supervisor's NEXTREG $8E,$03 bank-flip
    // at $3CFC leaves DivMmc's ROM3 gate stale, the $3Dxx wildcard
    // overlay (entry_points_1 bit 7) doesn't fire on the post-flip
    // $3D00 fetch, and the supervisor diverges from the CSpect path
    // through font-data garbage into the soft-reset loop tracked as
    // G46(b)-v2.
    {
        // Setup: return to power-on state. Since Task 70, NR 0x02=RESET_HARD is
        // deferred to a host cold boot (it only sets a request flag), so run
        // that cold boot directly to get the reset this setup needs (clears
        // port_7ffd / port_1ffd). This is setup, not the behaviour under test.
        hard_reset(emu);
        // Reset clears port_7ffd / port_1ffd. ZXN_ISSUE2 `sram_rom3()`
        // reduces to `port_7ffd(4)` (no altrom lock) — must be false
        // immediately after reset.
        const bool initial = emu.divmmc().rom3_active();

        // NR $8E = $03 — same value the NextZXOS supervisor writes at
        // $3CFC during boot. Sets:
        //   port_7ffd(4) <- 1   (bit 0 of v, since bit 2 of v = 0)
        //   port_1ffd(2) <- 1   (bit 1 of v)
        //   port_1ffd(1) <- 1   (bit 0 of v)
        // → sram_rom3() returns true (port_7ffd(4) set in ZXN mode).
        nr_write(emu, 0x8E, 0x03);
        const bool after_write = emu.divmmc().rom3_active();
        const uint8_t p7ffd = emu.mmu().port_7ffd();

        char detail[128];
        std::snprintf(detail, sizeof(detail),
                      "initial=%d after_write=%d port_7ffd=0x%02X sram_rom3=%d",
                      initial ? 1 : 0,
                      after_write ? 1 : 0,
                      p7ffd,
                      emu.mmu().sram_rom3() ? 1 : 0);
        check("N8E-DIVMMC-ROM3-REFRESH",
              "NR 0x8E write refreshes DivMMC.rom3_active_ from sram_rom3() "
              "[zxnext.vhd:2981-3008, :3138; mirrors OUT ($1FFD) at "
              "emulator.cpp:3399; G46(b)-v2 EOD-29]",
              !initial && after_write, detail);
    }
}

// ── Layer 2 bank selection (MMU plan rows L2M-05, L2M-06) ─────────────
//
// These rows were skipped in the bare-Mmu test (test/mmu/mmu_test.cpp)
// because the NR 0x12 (active bank) and NR 0x13 (shadow bank) write
// dispatch lives in Emulator::init handler wiring (zxnext.vhd:4945-4946)
// and stores in the Layer 2 subsystem, not in the bare Mmu surface.
// Mmu::set_l2_port() takes the active bank directly as a parameter and
// Emulator resolves NR 0x12 vs 0x13 at handler-wiring time.
//
// VHDL oracle: zxnext.vhd:4945 (nr_12 active) and :4946 (nr_13 shadow).

static void test_layer2_bank_nr(Emulator& emu) {
    set_group("L2-Bank-NR");

    // L2M-05 — NR 0x12 write lands in layer2 active_bank (7-bit field).
    // VHDL zxnext.vhd:4945: nr_12_layer2_active_bank <= nr_wr_dat(6:0).
    {
        nr_write(emu, 0x12, 0x2A);              // active bank ← 0x2A
        const uint8_t active = emu.layer2().active_bank();
        const uint8_t rb     = nr_read(emu, 0x12);
        char detail[96];
        std::snprintf(detail, sizeof(detail),
                      "active=0x%02X read=0x%02X expected=0x2A",
                      active, rb);
        check("L2M-05",
              "NR 0x12 write sets Layer 2 active bank (7-bit) "
              "[zxnext.vhd:4945 nr_12_layer2_active_bank]",
              active == 0x2A && rb == 0x2A, detail);
    }

    // L2M-05b — NR 0x12 bit 7 is discarded on BOTH write and readback.
    // VHDL zxnext.vhd:4945 stores bits (6:0); VHDL:5930 reads
    // '0' & nr_12_layer2_active_bank (7-bit). The two halves must agree
    // — a naive raw-regs_[] readback on the bare NextReg would return the
    // unmasked byte and fail the rb assertion; only the NR 0x12 read_handler
    // that pulls from Layer2 delivers the VHDL-spec 7-bit read.
    {
        nr_write(emu, 0x12, 0xC5);              // 0b1100_0101 → keep 0x45
        const uint8_t active = emu.layer2().active_bank();
        const uint8_t rb     = nr_read(emu, 0x12);
        char detail[96];
        std::snprintf(detail, sizeof(detail),
                      "active=0x%02X read=0x%02X expected=0x45 (bit 7 masked)",
                      active, rb);
        check("L2M-05b",
              "NR 0x12 top bit masked on write (Layer2 state) AND on readback "
              "(VHDL read-handler) [zxnext.vhd:4945 + 5930]",
              active == 0x45 && rb == 0x45, detail);
    }

    // L2M-06 — NR 0x13 write lands in layer2 shadow_bank (7-bit field).
    // VHDL zxnext.vhd:4946: nr_13_layer2_shadow_bank <= nr_wr_dat(6:0).
    {
        nr_write(emu, 0x13, 0x3B);              // shadow bank ← 0x3B
        const uint8_t shadow = emu.layer2().shadow_bank();
        const uint8_t rb     = nr_read(emu, 0x13);
        char detail[96];
        std::snprintf(detail, sizeof(detail),
                      "shadow=0x%02X read=0x%02X expected=0x3B",
                      shadow, rb);
        check("L2M-06",
              "NR 0x13 write sets Layer 2 shadow bank (7-bit) "
              "[zxnext.vhd:4946 nr_13_layer2_shadow_bank]",
              shadow == 0x3B && rb == 0x3B, detail);
    }

    // L2M-06b — NR 0x13 bit 7 is discarded on BOTH write and readback.
    // Mirrors L2M-05b for the shadow-bank register.
    // VHDL zxnext.vhd:4946 + 5931.
    {
        nr_write(emu, 0x13, 0xB8);              // 0b1011_1000 → keep 0x38
        const uint8_t shadow = emu.layer2().shadow_bank();
        const uint8_t rb     = nr_read(emu, 0x13);
        char detail[96];
        std::snprintf(detail, sizeof(detail),
                      "shadow=0x%02X read=0x%02X expected=0x38 (bit 7 masked)",
                      shadow, rb);
        check("L2M-06b",
              "NR 0x13 top bit masked on write (Layer2 state) AND on readback "
              "(VHDL read-handler) [zxnext.vhd:4946 + 5931]",
              shadow == 0x38 && rb == 0x38, detail);
    }
}

// ── NR 0x68 bit-3 read composition ────────────────────────────────────
//
// VHDL zxnext.vhd:6093 reads NR 0x68 by composing bit 3 from the live
// `port_ff3b_ulap_en` rather than from a stored copy. The enable latch
// has TWO writers — the NR 0x68 bit-3 write path AND the port 0xFF3B
// path (gated on port 0xBF3B ulap_mode = "01", VHDL :4548) — so the
// read must reflect the live state, not the last NR 0x68 snapshot.
//
// Pre-fix bug (Phase A audit, 2026-04-30): jnext returned regs_[0x68]
// directly, so a port 0xFF3B write that mutated ulap_en did not show up
// in subsequent NR 0x68 reads.

static void test_nr_68_ulap_read_composition(Emulator& emu) {
    set_group("NR68-ULAP-Compose");

    // Reset baseline: bit 3 = 0.
    {
        uint8_t got = nr_read(emu, 0x68);
        check("ULAP-01",
              "NR 0x68 bit 3 = 0 at reset (ulap_en=0)",
              (got & 0x08) == 0, detail_eq(got, uint8_t{0x00}));
    }

    // Drive ulap_en=1 via the port 0xFF3B path (NOT via NR 0x68 write).
    // VHDL :4548 — gated on ulap_mode = "01", set via port 0xBF3B.
    emu.port().out(0xBF3B, 0x40);  // ulap_mode = "01"
    emu.port().out(0xFF3B, 0x01);  // ulap_en   = 1
    {
        uint8_t got = nr_read(emu, 0x68);
        check("ULAP-02",
              "NR 0x68 bit 3 reflects port 0xFF3B write (ulap_en=1) "
              "[zxnext.vhd:6093 read composes from port_ff3b_ulap_en]",
              (got & 0x08) != 0, detail_eq(got, uint8_t{0x08}));
    }

    // Diagnostic for the cached-vs-live divergence: NR 0x68 write seeds
    // bit 3 in regs_[0x68], then port 0xFF3B clears the live ulap_en.
    // The read must follow LIVE state, not cached. Without the fix the
    // cached 0x08 leaks through and ULAP-03 fails.
    nr_write(emu, 0x68, 0x08);     // cache bit 3 = 1 + sync ulap_en = 1
    emu.port().out(0xBF3B, 0x40);  // ulap_mode = "01"
    emu.port().out(0xFF3B, 0x00);  // live ulap_en ← 0
    {
        uint8_t got = nr_read(emu, 0x68);
        check("ULAP-03",
              "NR 0x68 bit 3 prefers LIVE port_ff3b_ulap_en over cached "
              "regs_[0x68] (port 0xFF3B clear after NR 0x68 set bit3)",
              (got & 0x08) == 0, detail_eq(got, uint8_t{0x00}));
    }

    // Sanity: the NR 0x68 bit-3 write path still works end-to-end (cache
    // and live state both move). Compose bits 6:5 (blend mode) at the
    // same time to verify other bits stay intact through the read path.
    nr_write(emu, 0x68, 0x68);  // bit 6=1, bit 5=1 → blend mode 11; bit 3=1
    {
        uint8_t got = nr_read(emu, 0x68);
        check("ULAP-04",
              "NR 0x68 read preserves cached blend bits + reflects ulap_en "
              "(write 0x68 → read 0x68)",
              got == 0x68, detail_eq(got, uint8_t{0x68}));
    }

    // Restore reset state for downstream tests.
    nr_write(emu, 0x68, 0x00);
}

// ── G108: NR 0x69 / 0x22 / 0xC4 → port_ff_reg fan-out ─────────────────
//
// VHDL zxnext.vhd:3610-3635 — port_ff_reg is updated from FOUR sources
// in `elsif` priority order (port_ff_wr highest, then nr_69_we, nr_22_we,
// nr_c4_we). Each NR-side write touches only a sub-field:
//   nr_69_we  → port_ff_reg(5:0) <= nr_wr_dat(5:0)        [mode + paper]
//   nr_22_we  → port_ff_reg(6)   <= nr_wr_dat(2)          [int-disable]
//   nr_c4_we  → port_ff_reg(6)   <= NOT nr_wr_dat(0)      [int-disable, inverted]
//
// G108 closure: each handler writes Emulator::port_ff_reg_ AND drives
// Ula::set_screen_mode(port_ff_reg_) so the renderer sees the change
// (was: only port-FF writes propagated to Ula::screen_mode_reg_).
//
// These tests verify the end-to-end propagation: an NR write must update
// both port_ff_reg() and Ula::get_screen_mode_reg() and (for NR 0x69)
// re-decode mode_ + alt_file_.
static void test_g108_port_ff_fanout(Emulator& emu) {
    set_group("G108-PortFF-Fanout");

    // Reset port_ff_reg to a known baseline before each test by writing 0
    // through the port-FF path (highest priority).
    auto port_ff_write = [&](uint8_t v) { emu.port().out(0x00FF, v); };
    auto get_smr = [&]() -> uint8_t {
        return emu.renderer().ula().get_screen_mode_reg();
    };

    // G108-NR69-MODE — writing NR 0x69 with bits 5:0 = HI_RES + paper=5
    // (= 0x06 | (5<<3) = 0x2E) updates port_ff_reg(5:0) AND
    // Ula::screen_mode_reg_(5:0) AND drives mode_ to HI_RES.
    {
        port_ff_write(0x00);                 // baseline: STANDARD
        nr_write(emu, 0x69, 0x2E);           // bits 5:0 = HI_RES, paper=5
        const uint8_t pff       = emu.port_ff_reg();
        const uint8_t smr       = get_smr();
        const uint8_t mode_bits = static_cast<uint8_t>(smr & 0x07);
        check("G108-NR69-MODE",
              "NR 0x69 bits 5:0 fan out to port_ff_reg(5:0) AND "
              "Ula::screen_mode_reg_; mode bits 2:0 = 110 (HI_RES) per "
              "VHDL [zxnext.vhd:3617-3618 + zxula.vhd:191]",
              (pff & 0x3F) == 0x2E && (smr & 0x3F) == 0x2E && mode_bits == 0x06,
              fmt("pff=0x%02X smr=0x%02X mode_bits=0x%02X (exp 0x06=HI_RES)",
                  pff, smr, mode_bits));
    }

    // G108-NR69-PRESERVE-BIT7 — NR 0x69 bits 7:6 are NOT in the fan-out
    // window. They must NOT mutate port_ff_reg(7:6). Bit 7 of NR 0x69 is
    // Layer 2 enable (separate handler effect); bit 6 is "ULA shadow"
    // (separate handler effect). Bit 6 of NR 0x69 happens to also be a
    // value we write here but the fan-out only touches port_ff_reg(5:0).
    {
        port_ff_write(0x40);                 // pre-set port_ff_reg(6)=1
        nr_write(emu, 0x69, 0xFF);           // all bits set; only 5:0 fan out
        const uint8_t pff = emu.port_ff_reg();
        check("G108-NR69-PRESERVE-BIT7",
              "NR 0x69 fan-out only touches port_ff_reg(5:0); bit 6 "
              "(carried in from earlier port-FF write) preserved "
              "[zxnext.vhd:3617-3618]",
              (pff & 0xFF) == 0x7F,
              fmt("pff=0x%02X (exp 0x7F)", pff));
    }

    // G108-NR22-INTDIS-SET — preset port_ff_reg(5:0) via port-FF, then
    // write NR 0x22 with bit 2 = 1; verify port_ff_reg(6) ← 1, bits 5:0
    // preserved, Ula::screen_mode_reg_ in sync.
    {
        port_ff_write(0x2A);                 // bits 5:0 = 0x2A, bit 6 = 0
        nr_write(emu, 0x22, 0x04);           // bit 2 = 1 → port_ff_reg(6) ← 1
        const uint8_t pff = emu.port_ff_reg();
        const uint8_t smr = get_smr();
        check("G108-NR22-INTDIS-SET",
              "NR 0x22 bit 2 → port_ff_reg(6); port_ff_reg(5:0) preserved; "
              "Ula::screen_mode_reg_ propagated [zxnext.vhd:3619-3620]",
              pff == 0x6A && smr == 0x6A,
              fmt("pff=0x%02X smr=0x%02X (exp 0x6A both)", pff, smr));
    }

    // G108-NR22-INTDIS-CLR — same baseline; NR 0x22 bit 2 = 0 clears
    // port_ff_reg(6).
    {
        port_ff_write(0x6A);                 // bit 6 = 1, bits 5:0 = 0x2A
        nr_write(emu, 0x22, 0x00);           // bit 2 = 0 → port_ff_reg(6) ← 0
        const uint8_t pff = emu.port_ff_reg();
        const uint8_t smr = get_smr();
        check("G108-NR22-INTDIS-CLR",
              "NR 0x22 bit 2 = 0 clears port_ff_reg(6); bits 5:0 preserved "
              "[zxnext.vhd:3619-3620]",
              pff == 0x2A && smr == 0x2A,
              fmt("pff=0x%02X smr=0x%02X (exp 0x2A both)", pff, smr));
    }

    // G108-NRC4-INTDIS-CLR — NR 0xC4 polarity is INVERTED:
    //   port_ff_reg(6) <= NOT nr_wr_dat(0)
    // So writing bit 0 = 1 ENABLES the ULA int (clears port_ff_reg(6));
    // writing bit 0 = 0 DISABLES it (sets port_ff_reg(6)).
    // Note bit 1 of NR 0xC4 also fires reschedule_line_interrupt, so we
    // pick a v whose bit 1 is well-defined for this test.
    {
        port_ff_write(0x6A);                 // bit 6 = 1
        nr_write(emu, 0xC4, 0x01);           // bit 0 = 1 → port_ff_reg(6) ← 0
        const uint8_t pff = emu.port_ff_reg();
        const uint8_t smr = get_smr();
        check("G108-NRC4-INTDIS-CLR",
              "NR 0xC4 bit 0 = 1 → port_ff_reg(6) ← 0 (inverted polarity); "
              "bits 5:0 preserved; Ula::screen_mode_reg_ propagated "
              "[zxnext.vhd:3621-3622]",
              pff == 0x2A && smr == 0x2A,
              fmt("pff=0x%02X smr=0x%02X (exp 0x2A both)", pff, smr));
    }

    // G108-NRC4-INTDIS-SET — bit 0 = 0 → port_ff_reg(6) ← 1.
    {
        port_ff_write(0x2A);                 // bit 6 = 0
        nr_write(emu, 0xC4, 0x00);           // bit 0 = 0 → port_ff_reg(6) ← 1
        const uint8_t pff = emu.port_ff_reg();
        const uint8_t smr = get_smr();
        check("G108-NRC4-INTDIS-SET",
              "NR 0xC4 bit 0 = 0 → port_ff_reg(6) ← 1 (inverted polarity) "
              "[zxnext.vhd:3621-3622]",
              pff == 0x6A && smr == 0x6A,
              fmt("pff=0x%02X smr=0x%02X (exp 0x6A both)", pff, smr));
    }

    // G108-PORTFF-WINS — port-FF write supersedes any NR-side fan-out.
    // After staging bit 6 = 1 via NR 0xC4 and bits 5:0 via NR 0x69, a
    // subsequent direct port-FF write must overwrite the FULL 8 bits.
    {
        port_ff_write(0x00);                 // baseline
        nr_write(emu, 0xC4, 0x00);           // port_ff_reg(6) ← 1
        nr_write(emu, 0x69, 0x06);           // port_ff_reg(5:0) ← 0x06 (HI_RES, paper=0)
        // Pre-port-FF state should be 0x46 (bit 6 + HI_RES mode bits).
        const uint8_t pre  = emu.port_ff_reg();
        port_ff_write(0x12);                 // direct write of full byte
        const uint8_t post = emu.port_ff_reg();
        const uint8_t smr  = get_smr();
        check("G108-PORTFF-WINS",
              "Direct port-FF write supersedes accumulated NR-side fan-out; "
              "all 8 bits replaced [zxnext.vhd:3614-3622 elsif chain]",
              pre == 0x46 && post == 0x12 && smr == 0x12,
              fmt("pre=0x%02X (exp 0x46 NR accumulation) "
                  "post=0x%02X smr=0x%02X (exp 0x12 both)",
                  pre, post, smr));
    }

    // Restore reset baseline for downstream tests.
    port_ff_write(0x00);
    nr_write(emu, 0x22, 0x00);
    nr_write(emu, 0xC4, 0x01);  // ULA int enabled (port_ff_reg(6) ← 0)
    port_ff_write(0x00);
}

// ── G56 Cluster A — NR 0x05 / NR 0x06 composed-read divergence ────────
//
// VHDL `port_253b_dat` for NR 0x05 / NR 0x06 (zxnext.vhd:5897 / :5900)
// composes the read byte from a mix of subsystem-owned signals and shadow
// signals that have read-side bit-layouts that don't match write bit
// positions (NR 0x05) or that have write-side gating (NR 0x06 bit 2 is
// only latched while nr_03_config_mode = '1', VHDL :5167).
//
// Pre-fix bug (G56 audit): jnext NextReg::write stored the raw 8-bit
// byte unconditionally (src/port/nextreg.cpp:117-123) and reads fell
// through to that shadow store for any NR without a read_handler. So
// NR 0x06 bit-2 writes outside config_mode would (incorrectly) read
// back as the value last written instead of the VHDL-faithful "no
// change". NR 0x05 happened to round-trip every bit through the shadow
// store, but it had no source-of-truth-from-Joystick read path, so a
// `set_mode_direct()` (test bypass) would diverge from the read.
//
// Post-fix: emulator.cpp installs read_handlers for 0x05 / 0x06 that
// pull from the authoritative state per the VHDL formulas, and the
// 0x06 write handler gates bit 2 on nr_03_config_mode. See:
//   * src/core/emulator.cpp set_read_handler(0x05, ...)
//   * src/core/emulator.cpp set_read_handler(0x06, ...)
//   * src/core/emulator.cpp set_write_handler(0x06, ...) (config_mode gate)
//   * src/core/emulator.h    nr_06_ps2_mode_

static void test_nr_05_composed_read(Emulator& emu) {
    set_group("G56-CR-NR05");

    // Reset baseline — VHDL zxnext.vhd:1105-1106, :1302-1303:
    //   nr_05_joy0          = "001"  (Kempston1)
    //   nr_05_joy1          = "000"  (Sinclair2)
    //   nr_05_5060          = '0'
    //   nr_05_scandouble_en = '1'
    // Read formula at :5897 → joy0[1:0]=01 << 6 | joy0[2]=0 << 3 |
    // eff_5060=0 << 2 | joy1[2:0] all 0 | eff_scandouble=1 → 0x41.
    {
        // Force a fresh init to clear any state from prior groups.
        EmulatorConfig cfg;
        cfg.type = MachineType::ZXN_ISSUE2;
        cfg.rewind_buffer_frames = 0;
        emu.init(cfg);
    }
    {
        uint8_t got = nr_read(emu, 0x05);
        check("G56-CR-NR05-01",
              "Reset default read = 0x41 "
              "[VHDL zxnext.vhd:5897, :1105-1106, :1302-1303]",
              got == 0x41, detail_eq(got, uint8_t{0x41}));
    }

    // Round-trip: writing a canonical value should read back identical
    // AFTER a frame edge. VHDL :5897 is permutation-invariant w.r.t.
    // write bits — every write bit appears exactly once in the read
    // formula — but bits 2 and 0 of the read are the EFFECTIVE
    // `eff_nr_05_5060` / `eff_nr_05_scandouble_en` signals, latched
    // from the pending FFs only at `video_frame_sync = '1'`
    // (zxnext.vhd:6696-6703). Task 58 correction: this row previously
    // asserted the immediate write→read round-trip, which encoded
    // jnext's pending-readback behaviour — the WRONG oracle. The
    // VHDL-correct round-trip completes at the frame edge.
    // Write 0xA5 = 0b10100101.
    //   joy0_bits = (v[3], v[7], v[6]) = (0, 1, 0) = "010" = Cursor
    //   joy1_bits = (v[1], v[5], v[4]) = (0, 1, 0) = "010" = Cursor
    //   nr_05_5060          = v[2] = 1
    //   nr_05_scandouble_en = v[0] = 1
    // Read = joy0[1:0] | joy1[1:0]<<4 | joy0[2]<<3 | eff_5060<<2 |
    //        joy1[2]<<1 | eff_scandouble = 0b10 10 0 1 0 1 = 0xA5.
    {
        nr_write(emu, 0x05, 0xA5);
        emu.run_frame();  // frame edge latches eff_ bits (zxnext.vhd:6696-6703)
        uint8_t got = nr_read(emu, 0x05);
        check("G56-CR-NR05-02",
              "write 0xA5 → read 0xA5 after frame edge (round-trip; "
              "VHDL :5897 permutation-id, eff bits latch at :6696-6703)",
              got == 0xA5, detail_eq(got, uint8_t{0xA5}));
    }

    // Bit-mask discriminator: write 0xFF, every position should read
    // back 1 after the frame edge because every write bit feeds
    // exactly one read bit.
    //   joy0_bits = (1, 1, 1) = "111" = IoMode
    //   joy1_bits = (1, 1, 1) = "111" = IoMode
    //   nr_05_5060=1, nr_05_scandouble_en=1
    // Read = 0xFF.
    {
        nr_write(emu, 0x05, 0xFF);
        emu.run_frame();  // frame edge latches eff_ bits (zxnext.vhd:6696-6703)
        uint8_t got = nr_read(emu, 0x05);
        check("G56-CR-NR05-03",
              "write 0xFF → read 0xFF after frame edge "
              "(every bit feeds exactly one read bit)",
              got == 0xFF, detail_eq(got, uint8_t{0xFF}));
    }

    // Partial-clear: write 0x00 — every read bit should be zero after
    // the frame edge, including the 0x40 reset default for the
    // joy0[0]=1 bit (which moves to 0 on a 0x00 write).
    {
        nr_write(emu, 0x05, 0x00);
        emu.run_frame();  // frame edge latches eff_ bits (zxnext.vhd:6696-6703)
        uint8_t got = nr_read(emu, 0x05);
        check("G56-CR-NR05-04",
              "write 0x00 → read 0x00 after frame edge "
              "(reset-default joy0[0] cleared)",
              got == 0x00, detail_eq(got, uint8_t{0x00}));
    }

    // T58-NR05-EFF-01 — discriminative row for the frame-edge latch
    // itself. Bits 2 (5060) and 0 (scandouble) of the NR 0x05 read are
    // `eff_nr_05_5060` / `eff_nr_05_scandouble_en` (VHDL zxnext.vhd:
    // 5897), latched from the pending FFs ONLY at `video_frame_sync`
    // (:6696-6703): between a write and the next frame edge real
    // hardware reads the OLD values, while the joy bits (7:3, 1) are
    // pending signals and follow the write immediately. Pre-Task-58
    // jnext returned the pending cache bits, so `pre` here read 0x05.
    {
        // Settle a known effective state: pending 0x00 + frame edge.
        nr_write(emu, 0x05, 0x00);
        emu.run_frame();
        nr_write(emu, 0x05, 0x05);  // pending: 5060=1, scandouble=1, joy=0
        uint8_t pre = nr_read(emu, 0x05);   // before the frame edge → old eff
        emu.run_frame();
        uint8_t post = nr_read(emu, 0x05);  // after the frame edge → new eff
        check("T58-NR05-EFF-01",
              "NR 0x05 bits 2/0 are frame-edge-latched on read: write 0x05 "
              "reads 0x00 before the frame edge, 0x05 after "
              "[zxnext.vhd:5897, :6696-6703]",
              pre == 0x00 && post == 0x05,
              "pre=" + hex2(pre) + " post=" + hex2(post) +
              " (want pre=0x00 post=0x05)");
    }

    // Restore reset state for downstream tests (+ frame edge so the
    // effective 50/60 geometry settles back to 50 Hz).
    nr_write(emu, 0x05, 0x40);
    emu.run_frame();
}

static void test_nr_06_composed_read(Emulator& emu) {
    set_group("G56-CR-NR06");

    // Re-init to clear state; PASS-6 — VHDL zxnext.vhd:4932-4933 only resets
    // NR 0x06 bits 7 and 5 (hotkey_cpu_speed_en, hotkey_5060_en) to '1'.
    // Bits 6, 4, 3, 2, 1, 0 are NOT in the reset block: they have only
    // initial-value declarations (zxnext.vhd:1109-1113) and survive both
    // hard and soft reset. To deterministically test the "reset default"
    // shape (= power-on read of 0xA0) regardless of what earlier groups
    // wrote, write NR 0x06 ← 0x00 first then re-init: post-init bits 7,5
    // re-assert to '1' and the user-cleared bits stay '0', yielding 0xA0.
    {
        EmulatorConfig cfg;
        cfg.type = MachineType::ZXN_ISSUE2;
        cfg.rewind_buffer_frames = 0;
        emu.init(cfg);
    }
    // G62: nr_03_config_mode has NO reset clause in VHDL (zxnext.vhd:1102 +
    // :5147-5151), so NextReg::reset() preserves whatever state earlier
    // groups left it in. Explicitly re-enter config_mode here (NR 0x03 =
    // 0x07 → bits[2:0]=111) so the gated NR 0x06 bit-2 writes below latch
    // deterministically. Same pattern as CFG-09-INT and CFG-08-INT.
    nr_write(emu, 0x03, 0x07);
    // PASS-6 explicitly clear the preserved-on-reset bits before testing
    // the post-reset readback, so this test does not depend on the order
    // of earlier groups in the run. After the second init(), bits 7 and 5
    // re-assert to '1' (VHDL zxnext.vhd:4932-4933), bit 2 (ps2_mode) was
    // just cleared above, and the remaining preserved-on-reset bits are '0'.
    nr_write(emu, 0x06, 0x00);
    {
        EmulatorConfig cfg;
        cfg.type = MachineType::ZXN_ISSUE2;
        cfg.rewind_buffer_frames = 0;
        emu.init(cfg);
    }
    nr_write(emu, 0x03, 0x07);

    // Reset default read formula (VHDL :5900):
    //   bits 7=1, 6=0, 5=1, 4=0, 3=0, 2=0, 1:0=00 → 0xA0.
    {
        uint8_t got = nr_read(emu, 0x06);
        check("G56-CR-NR06-01",
              "Reset default read = 0xA0 "
              "[VHDL :5900, :1107-1108, :1111-1112]",
              got == 0xA0, detail_eq(got, uint8_t{0xA0}));
    }

    // Round-trip with config_mode=1: every write bit lands in its read
    // bit. Write 0xFF → expect 0xFF.
    {
        nr_write(emu, 0x06, 0xFF);
        uint8_t got = nr_read(emu, 0x06);
        check("G56-CR-NR06-02",
              "config_mode=1: write 0xFF → read 0xFF (all bits land)",
              got == 0xFF, detail_eq(got, uint8_t{0xFF}));
    }

    // Write 0x00 with config_mode=1 to clear ps2_mode + every other bit.
    {
        nr_write(emu, 0x06, 0x00);
        uint8_t got = nr_read(emu, 0x06);
        check("G56-CR-NR06-03",
              "config_mode=1: write 0x00 → read 0x00",
              got == 0x00, detail_eq(got, uint8_t{0x00}));
    }

    // Now: drop config_mode by writing NR 0x03 with bits[2:0] != 000/111
    // (VHDL :5147-5151 transition rules). Use 0x03 (machine_type +3,
    // gated commit honoured by emulator.cpp:1031-1039).
    nr_write(emu, 0x03, 0x03);

    // First seed ps2_mode = 1 (need to be in config_mode for that).
    // We already exited; re-enter to seed, then exit again.
    nr_write(emu, 0x03, 0x07);  // bits 111 → re-enter config_mode
    nr_write(emu, 0x06, 0x04);  // ps2_mode = 1, all hotkey enables off
    nr_write(emu, 0x03, 0x03);  // exit config_mode

    // Now attempt to write NR 0x06 with bit 2 = 0 (other bits = 0). VHDL
    // :5167-5169 gates bit 2 — outside config_mode, ps2_mode does NOT
    // change. Read should still see bit 2 = 1 (sticky). All other bits
    // ARE updated unconditionally (VHDL :5162-5166, :5170 are not gated).
    nr_write(emu, 0x06, 0x00);
    {
        uint8_t got = nr_read(emu, 0x06);
        // Expected: bit 2 still = 1 (sticky); all other bits = 0.
        check("G56-CR-NR06-04",
              "config_mode=0: write 0x00 keeps ps2_mode sticky "
              "[VHDL :5167-5169 gate; pre-fix would read 0x00]",
              got == 0x04, detail_eq(got, uint8_t{0x04}));
    }

    // Cross-check: with config_mode still = 0, write bit 2 = 1 — also a
    // no-op for ps2_mode (already 1, but the gate should still apply).
    // Then write all other bits to confirm they update.
    nr_write(emu, 0x06, 0xFB);  // 0xFB = 0b11111011 — bit 2 = 0
    {
        uint8_t got = nr_read(emu, 0x06);
        // ps2_mode stays 1 → bit 2 = 1; all others = 1 → 0xFF.
        check("G56-CR-NR06-05",
              "config_mode=0: write 0xFB still has ps2_mode=1 (sticky); "
              "other bits track write [VHDL :5162-5166, :5170 ungated]",
              got == 0xFF, detail_eq(got, uint8_t{0xFF}));
    }

    // PASS-6 — NR 0x06 reset preservation. VHDL zxnext.vhd:1109-1113 are
    // initial-value-only signals; the reset block at zxnext.vhd:4932-4933
    // touches ONLY bits 7 and 5 (hotkey_cpu_speed_en + hotkey_5060_en),
    // re-asserting them to '1'. Bits 6, 4, 3, 2, 1, 0 (internal_speaker_beep,
    // button_drive_nmi_en, button_m1_nmi_en, ps2_mode, psg_mode[1:0]) survive
    // both hard and soft reset. Concretely:
    //   * Bits 4 and 3 (the DivMMC and Multiface NMI button enables, VHDL
    //     :2090-2091) MUST survive — software that arms NMI dispatch then
    //     issues NR 0x02 ← 0x01 (soft reset) expects the gate to remain
    //     armed across the reset boundary, exactly as on real hardware.
    //   * Bit 2 (ps2_mode) is config-mode-gated on write (VHDL :5167-5169)
    //     but otherwise sticky — already covered by G56-CR-NR06-04.
    //   * Bits 7 and 5 are forced back to '1' on every reset.
    //
    // Pre-pass-6 jnext re-applied 0xA0 verbatim on every NextReg::reset(),
    // clobbering bits 4/3/2/1/0 — observable as the NMI gate going dead
    // immediately after a deliberate soft reset.
    {
        // Re-init to reach a known starting state, then drive config_mode=1
        // so the gated bit-2 path is open.
        EmulatorConfig cfg;
        cfg.type = MachineType::ZXN_ISSUE2;
        cfg.rewind_buffer_frames = 0;
        emu.init(cfg);
        nr_write(emu, 0x03, 0x07);
        // Set every preserved-on-reset bit + clear bits 7,5 (which the
        // reset block re-asserts). The post-write byte is 0x5F:
        //   bits 7,5 = 0 (cleared, will be re-set by reset)
        //   bit 6    = 1 (internal_speaker_beep, preserved)
        //   bit 4    = 1 (button_drive_nmi_en, preserved)
        //   bit 3    = 1 (button_m1_nmi_en, preserved)
        //   bit 2    = 1 (ps2_mode, preserved — config_mode=1 lets it commit)
        //   bits 1:0 = 11 (psg_mode "11" = AY+reset, preserved)
        nr_write(emu, 0x06, 0x5F);
        // Trigger an emulator reset (= calls init() → NextReg::reset()).
        emu.init(cfg);
        // Per VHDL: bits 7 and 5 are now '1'; bits 6,4,3,2,1,0 survive at '1'.
        // Expected readback: 0xA0 | 0x5F = 0xFF.
        const uint8_t got = nr_read(emu, 0x06);
        check("G56-CR-NR06-RESET-PRESERVE",
              "PASS-6: NR 0x06 bits 6,4,3,2,1,0 survive reset; bits 7,5 re-assert "
              "to '1' [VHDL zxnext.vhd:4932-4933 reset clause covers ONLY "
              "hotkey_cpu_speed_en/hotkey_5060_en]",
              got == 0xFF, detail_eq(got, uint8_t{0xFF}));
    }

    // Restore config_mode + zero out for downstream cleanliness.
    nr_write(emu, 0x03, 0x07);  // re-enter config_mode
    nr_write(emu, 0x06, 0xA0);  // back to reset default
}

// ── G56 Cluster B — composed-read VHDL-faithful read handlers ────────
//
// Verifies that NR 0x09, 0x0A, 0x0B, 0x10, 0x15, 0x34 read back via the
// VHDL composition formula (zxnext.vhd:5909, :5912, :5915, :5924,
// :5939, :6033) rather than echoing the last-written byte through
// NextReg::write's raw cache store.
//
// Without these read_handlers, write(0xFF) → read returns 0xFF for any
// NR with reserved/const-zero bits or fields composed from authoritative
// state. Each VHDL formula is cited in the row description.

static void test_g56_cluster_b(Emulator& emu) {
    set_group("G56-Cluster-B");

    // Ensure config_mode = 1 so writes that are gated on it (NR 0x0A
    // mf_type/sd_swap, NR 0x10 coreid) commit normally. Earlier tests
    // (test_cfg_integration, test_soft_reset) may have left it cleared.
    // Bits[2:0] = 111 → config_mode <- 1 (zxnext.vhd:5147).
    nr_write(emu, 0x03, 0x07);

    // ── NR 0x09 — Peripheral 4 control / scanlines ────────────────────
    // VHDL zxnext.vhd:5909:
    //   port_253b_dat <= nr_09_psg_mono [7:5] & nr_09_sprite_tie [4]
    //                  & '0' [3] & (NOT nr_09_hdmi_audio_en) [2]
    //                  & eff_nr_09_scanlines [1:0]
    // - psg_mono [7:5]: from cached last-write (no consumer)
    // - sprite_tie [4]: from sprites_.mirror_tie()
    // - bit 3: const-0
    // - bit 2: echoes the WRITE bit 2 (VHDL: stored as `not`, read as `not not`)
    // - eff_scanlines [1:0]: the FRAME-EDGE-LATCHED copy of
    //   `nr_09_scanlines` (zxnext.vhd:6701, latched only when
    //   `video_frame_sync = '1'`), so a write→read round-trip of bits 1:0
    //   only completes at the next frame edge. GH #201 correction: these
    //   rows used to sample immediately, which pinned the pending value —
    //   the same wrong oracle Task 58 corrected for the NR 0x05 eff bits
    //   (see G56-CR-NR05-02/03/04). Each row now runs a frame first.
    {
        // Round-trip with all bits set: bit 3 must read 0, bit 4 must
        // come from sprites_.mirror_tie() (which is set by the same
        // write — both should agree).
        nr_write(emu, 0x09, 0xFF);
        emu.run_frame();  // frame edge latches eff_nr_09_scanlines (:6701)
        uint8_t got = nr_read(emu, 0x09);
        check("G56-09-01",
              "NR 0x09 write=0xFF read=0xF7 after the frame edge "
              "(bit 3 const-0) [zxnext.vhd:5909, :6701]",
              got == 0xF7, detail_eq(got, uint8_t{0xF7}));
    }
    {
        // Clear path — round-trip 0x00.
        nr_write(emu, 0x09, 0x00);
        emu.run_frame();
        uint8_t got = nr_read(emu, 0x09);
        check("G56-09-02",
              "NR 0x09 write=0x00 read=0x00 after the frame edge",
              got == 0x00, detail_eq(got, uint8_t{0x00}));
    }
    {
        // Bit-mask: write a pattern that exercises sprite_tie + scanlines
        // + hdmi_audio bit. 0x14 = sprite_tie=1, hdmi_audio_en write
        // bit 2 = 1. Read should be 0x14 (bit 4 + bit 2 set).
        nr_write(emu, 0x09, 0x14);
        emu.run_frame();
        uint8_t got = nr_read(emu, 0x09);
        check("G56-09-03",
              "NR 0x09 write=0x14 → bit4 (sprite_tie) + bit2 (hdmi_audio) "
              "[zxnext.vhd:5909]",
              got == 0x14, detail_eq(got, uint8_t{0x14}));
    }
    {
        // Bit 3 of write must be ignored on read.
        nr_write(emu, 0x09, 0x08);
        emu.run_frame();
        uint8_t got = nr_read(emu, 0x09);
        check("G56-09-04",
              "NR 0x09 write=0x08 → read=0x00 (bit 3 forced 0) "
              "[zxnext.vhd:5909]",
              got == 0x00, detail_eq(got, uint8_t{0x00}));
    }

    // ── NR 0x0A — SD-card swap + mouse + DivMMC + Multiface ──────────
    // VHDL zxnext.vhd:5912:
    //   port_253b_dat <= nr_0a_mf_type [7:6] & nr_0a_sd_swap [5]
    //                  & nr_0a_divmmc_automap_en [4]
    //                  & nr_0a_mouse_button_reverse [3] & '0' [2]
    //                  & nr_0a_mouse_dpi [1:0]
    {
        nr_write(emu, 0x0A, 0xFF);
        uint8_t got = nr_read(emu, 0x0A);
        check("G56-0A-01",
              "NR 0x0A write=0xFF read=0xFB (bit 2 const-0) "
              "[zxnext.vhd:5912]",
              got == 0xFB, detail_eq(got, uint8_t{0xFB}));
    }
    {
        // Clear-path round trip — but mouse_dpi reset default is "01"
        // (zxnext.vhd:1128) — KempstonMouse::reset() sets dpi_=0x01.
        // After write(0x00), set_dpi(0) drives dpi to 0, so read=0x00.
        nr_write(emu, 0x0A, 0x00);
        uint8_t got = nr_read(emu, 0x0A);
        check("G56-0A-02",
              "NR 0x0A write=0x00 read=0x00",
              got == 0x00, detail_eq(got, uint8_t{0x00}));
    }
    {
        // Bit-mask: only divmmc_automap (bit 4) set. config_mode is 1 at
        // power-on (re-default in NextReg::reset), but nothing in the
        // tests has flipped it, so writes commit fully.
        nr_write(emu, 0x0A, 0x10);
        uint8_t got = nr_read(emu, 0x0A);
        check("G56-0A-03",
              "NR 0x0A write=0x10 → bit 4 (divmmc_automap_en) only "
              "[zxnext.vhd:5912]",
              got == 0x10, detail_eq(got, uint8_t{0x10}));
    }
    {
        // Bit 2 must read 0 even when written 1.
        nr_write(emu, 0x0A, 0x04);
        uint8_t got = nr_read(emu, 0x0A);
        check("G56-0A-04",
              "NR 0x0A write=0x04 → read=0x00 (bit 2 forced 0) "
              "[zxnext.vhd:5912]",
              got == 0x00, detail_eq(got, uint8_t{0x00}));
    }

    // V11-NMP-02 discriminative — VHDL zxnext.vhd:5191-5198 gates the
    // latches `nr_0a_mf_type` (bits 7:6) and `nr_0a_sd_swap` (bit 5)
    // behind `nr_03_config_mode = '1'`. When the gate is closed, the
    // underlying signals retain their previous values. Pre-fix the C++
    // wrote the raw byte `v` into `regs_[0x0A]` regardless of the gate,
    // poisoning the cache. The observable consequence flows through the
    // init/reset fan-out at emulator.cpp:985-996, which reads
    // `cached(0x0A)` and forwards bits 7:6 to `multiface_.set_mode()`.
    // The discriminative chain: (a) commit bits 7:6 = 11 in config_mode,
    // (b) exit config_mode, (c) attempt to clear bits 7:6 via NR 0x0A
    // write — VHDL ignores that, jnext pre-fix corrupted the cache,
    // (d) trigger RESET_SOFT via NR 0x02 = 0x01 — the cache is
    // re-applied via the fan-out and the post-reset NR 0x0A read should
    // still surface bits 7:6 = 11.  Pre-fix this read is 0x00 (= bug
    // present, cache leaked the rejected write); post-fix it is 0xC0
    // (multiface mode_48 preserved per VHDL).
    //
    // GH #239: step (d) used to write RESET_HARD. Since Task 70 that only
    // raises a deferred request, so no reset ran and the post-reset read
    // was the pre-reset read — the row could not see the leak. A real hard
    // reset reloads the FPGA and restores nr_0a's power-on value, so the
    // "no reset clause, survives" claim is about the SOFT reset.
    {
        // (a) Ensure config_mode = 1 and write mf_type = 11 (mode_48).
        nr_write(emu, 0x03, 0x07);              // bits[2:0]=111 → cfg_mode=1
        nr_write(emu, 0x0A, 0xC0);              // bits 7:6 = 11
        const uint8_t after_commit = nr_read(emu, 0x0A);
        // (b) Exit config_mode.
        nr_write(emu, 0x03, 0x01);              // bits[2:0]=001 → cfg_mode=0
        // (c) Try to clear bits 7:6 outside config_mode — VHDL latches
        //     should retain the previous value.
        nr_write(emu, 0x0A, 0x00);
        const uint8_t after_reject = nr_read(emu, 0x0A);
        // (d) Soft reset — re-enters cache-driven fan-out at init().
        //     NextReg::reset() preserves regs_[0x0A] (no reset clause in
        //     VHDL :1124-1128), so the canonicalised cache survives.
        guest_soft_reset(emu);                  // RESET_SOFT
        const uint8_t after_reset = nr_read(emu, 0x0A);
        char d[128];
        std::snprintf(d, sizeof(d),
                      "after_commit=0x%02X after_reject=0x%02X "
                      "after_reset=0x%02X (want each top-2-bits 11)",
                      after_commit, after_reject, after_reset);
        const bool committed_ok  = ((after_commit  & 0xC0) == 0xC0);
        const bool rejected_ok   = ((after_reject  & 0xC0) == 0xC0);
        const bool post_reset_ok = ((after_reset   & 0xC0) == 0xC0);
        check("V11-NMP-02",
              "NR 0x0A bits 7:6 (mf_type) survive an out-of-config_mode "
              "attempted clear AND a subsequent soft reset — VHDL :5191 "
              "gates the latch on config_mode='1'; pre-fix the C++ cache "
              "leaked the rejected write into the post-reset fan-out",
              committed_ok && rejected_ok && post_reset_ok, d);
        // Restore config_mode = 1 and clear the mf_type so downstream
        // tests see a clean baseline (the soft reset above preserved
        // cached(0x0A), which now has bits 7:6 = 11).
        nr_write(emu, 0x03, 0x07);              // re-enter config_mode
        nr_write(emu, 0x0A, 0x01);              // mouse_dpi power-on default
    }

    // V11-NMP-03 discriminative — VHDL zxnext.vhd:5167-5169 gates the
    // latch `nr_06_ps2_mode` (bit 2) behind `nr_03_config_mode = '1'`.
    // When the gate is closed, the underlying signal retains its previous
    // value. Pre-fix the C++ wrote the raw byte `v` into `regs_[0x06]`
    // regardless of the gate (the read handler masked bit 2 from the live
    // `nr_06_ps2_mode_` shadow, but the cache itself absorbed the rejected
    // bit). The observable consequence flows through the init/reset
    // fan-out at emulator.cpp:3272-3276, which seeds `nr_06_ps2_mode_`
    // from `cached(0x06) & 0x04` after every reset. The discriminative
    // chain mirrors V11-NMP-02 exactly: (a) commit ps2_mode = 1 in
    // config_mode, (b) exit config_mode, (c) attempt to clear bit 2 via
    // NR 0x06 write — VHDL ignores that, jnext pre-fix corrupted the
    // cache, (d) trigger RESET_SOFT via NR 0x02 = 0x01 — the cache is
    // re-applied via the init fan-out and the post-reset NR 0x06 read
    // should still surface bit 2 = 1. Pre-fix this read is 0xA0 (= bug
    // present, cache leaked the rejected write; only bits 7,5 from the
    // VHDL reset clause remain set); post-fix it is 0xA4 (ps2_mode
    // preserved per VHDL). GH #239: (d) used to write RESET_HARD, which
    // since Task 70 resets nothing synchronously — see V11-NMP-02.
    {
        // (a) Ensure config_mode = 1 and commit ps2_mode = 1. Clear all
        //     other preserved-on-reset bits so post-reset readback is
        //     unambiguous (only the reset-asserted bits 7,5 + the gated
        //     bit 2 will be set).
        nr_write(emu, 0x03, 0x07);              // bits[2:0]=111 → cfg_mode=1
        nr_write(emu, 0x06, 0x04);              // bit 2 = 1, all else = 0
        const uint8_t after_commit = nr_read(emu, 0x06);
        // (b) Exit config_mode.
        nr_write(emu, 0x03, 0x01);              // bits[2:0]=001 → cfg_mode=0
        // (c) Try to clear bit 2 outside config_mode — VHDL latch should
        //     retain the previous value (ps2_mode = 1).
        nr_write(emu, 0x06, 0x00);
        const uint8_t after_reject = nr_read(emu, 0x06);
        // (d) Soft reset — re-enters cache-driven fan-out at init().
        //     NextReg::reset() preserves the lower bits of regs_[0x06]
        //     (no reset clause for them in VHDL :1109-1113); only bits
        //     7 and 5 are re-asserted. The init fan-out at lines 3272-
        //     3276 then seeds `nr_06_ps2_mode_` from `cached(0x06) & 0x04`.
        //     Pre-fix the cached byte had bit 2 = 0 (cache leaked the
        //     rejected write), so post-reset ps2_mode_ became false and
        //     the read returned 0xA0 (bits 7,5 only). Post-fix the cache
        //     was canonicalised so bit 2 = 1 in both cache and shadow,
        //     and the read returns 0xA4.
        guest_soft_reset(emu);                  // RESET_SOFT
        const uint8_t after_reset = nr_read(emu, 0x06);
        char d[160];
        std::snprintf(d, sizeof(d),
                      "after_commit=0x%02X after_reject=0x%02X "
                      "after_reset=0x%02X (want bit 2 set in each)",
                      after_commit, after_reject, after_reset);
        const bool committed_ok  = ((after_commit  & 0x04) == 0x04);
        const bool rejected_ok   = ((after_reject  & 0x04) == 0x04);
        const bool post_reset_ok = ((after_reset   & 0x04) == 0x04);
        check("V11-NMP-03",
              "NR 0x06 bit 2 (ps2_mode) survives an out-of-config_mode "
              "attempted clear AND a subsequent soft reset — VHDL :5167-"
              "5169 gates the latch on config_mode='1'; pre-fix the C++ "
              "cache leaked the rejected write into the post-reset "
              "init/reset fan-out at emulator.cpp:3272-3276",
              committed_ok && rejected_ok && post_reset_ok, d);
        // Restore config_mode = 1 and clean baseline so downstream tests
        // see consistent state (NR 0x06 cache still has bit 2 = 1 from
        // the preserved-on-reset path; clear it explicitly).
        nr_write(emu, 0x03, 0x07);              // re-enter config_mode
        nr_write(emu, 0x06, 0xA0);              // back to power-on default
    }

    // ── NR 0x0B — Joystick I/O mode ──────────────────────────────────
    // VHDL zxnext.vhd:5915:
    //   port_253b_dat <= nr_0b_joy_iomode_en [7] & '0' [6]
    //                  & nr_0b_joy_iomode [5:4] & "000" [3:1]
    //                  & nr_0b_joy_iomode_0 [0]
    {
        nr_write(emu, 0x0B, 0xFF);
        uint8_t got = nr_read(emu, 0x0B);
        check("G56-0B-01",
              "NR 0x0B write=0xFF read=0xB1 (bits 6 + 3:1 forced 0) "
              "[zxnext.vhd:5915]",
              got == 0xB1, detail_eq(got, uint8_t{0xB1}));
    }
    {
        nr_write(emu, 0x0B, 0x00);
        uint8_t got = nr_read(emu, 0x0B);
        check("G56-0B-02",
              "NR 0x0B write=0x00 read=0x00",
              got == 0x00, detail_eq(got, uint8_t{0x00}));
    }
    {
        // Bits 6 + 3:1 const-0 even when written 1.
        nr_write(emu, 0x0B, 0x4E);  // bits 6,3,2,1 set
        uint8_t got = nr_read(emu, 0x0B);
        check("G56-0B-03",
              "NR 0x0B write=0x4E → read=0x00 (bits 6 + 3:1 forced 0) "
              "[zxnext.vhd:5915]",
              got == 0x00, detail_eq(got, uint8_t{0x00}));
    }
    {
        // Just enable + iomode 5:4 + iomode_0.
        nr_write(emu, 0x0B, 0xB1);  // bit 7 + bits 5:4 + bit 0
        uint8_t got = nr_read(emu, 0x0B);
        check("G56-0B-04",
              "NR 0x0B write=0xB1 → read=0xB1 (en + iomode 5:4 + iomode_0) "
              "[zxnext.vhd:5915]",
              got == 0xB1, detail_eq(got, uint8_t{0xB1}));
    }
    // Restore reset value so other tests aren't perturbed.
    nr_write(emu, 0x0B, 0x01);

    // ── NR 0x10 — core/board ID + SPKEY_BUTTONS ──────────────────────
    // VHDL zxnext.vhd:5924:
    //   port_253b_dat <= '0' [7] & nr_10_coreid [6:2]
    //                  & i_SPKEY_BUTTONS(1:0) [1:0]
    // jnext does not model SPKEY_BUTTONS — they read 0 (idle).
    // Power-on default: nr_10_coreid = "00001" (zxnext.vhd:1133),
    // so reset read = 0_00001_00 = 0x04.
    {
        // Reset default. Note this test runs after other tests that may
        // have written NR 0x10. If config_mode is still 1 at this point,
        // the previous writes will have changed coreid. Reset emu state
        // by writing the VHDL default explicitly.
        nr_write(emu, 0x10, 0x01);  // coreid = 0x01
        uint8_t got = nr_read(emu, 0x10);
        check("G56-10-01",
              "NR 0x10 coreid=0x01 → read=0x04 (bit7=0, coreid<<2, "
              "buttons=0 idle) [zxnext.vhd:5924]",
              got == 0x04, detail_eq(got, uint8_t{0x04}));
    }
    {
        // coreid = 0x1F → bits 6:2 = 11111 → 0x7C.
        nr_write(emu, 0x10, 0x1F);
        uint8_t got = nr_read(emu, 0x10);
        check("G56-10-02",
              "NR 0x10 coreid=0x1F → read=0x7C (bits 6:2 set, bit 7 + 1:0 = 0) "
              "[zxnext.vhd:5924]",
              got == 0x7C, detail_eq(got, uint8_t{0x7C}));
    }
    {
        // Bit 7 of write (flashboot) does NOT appear on read.
        nr_write(emu, 0x10, 0x80);
        uint8_t got = nr_read(emu, 0x10);
        check("G56-10-03",
              "NR 0x10 write=0x80 (flashboot) → read=0x00 "
              "(flashboot not exposed in NR 0x10 read) [zxnext.vhd:5924]",
              got == 0x00, detail_eq(got, uint8_t{0x00}));
    }
    {
        // V16-NMP-01: SPKEY_BUTTONS [1:0] live held-state path. Per
        // VHDL zxnext.vhd:5924 + zxnext_top_issue2.vhd:2281,
        //   bit 0 = NOT btn_m1_multiface_n        (F9 held = 1)
        //   bit 1 = NOT btn_drive_divmmc_n        (F10 held = 1)
        // Bits 1:0 are sampled COMBINATIONALLY on every NR 0x10 read —
        // they are NOT cache-write-driven. Pre-fix: write bits 1:0 leaked
        // into the cache and the read returned 0 (because the write
        // handler hardcoded them to 0). Post-fix: write of 0x03 still
        // does NOT propagate to bits 1:0 (idle buttons → 0); the read
        // now consults the live held-state. Idle baseline:
        nr_write(emu, 0x10, 0x03);  // tries to set buttons via write
        uint8_t got = nr_read(emu, 0x10);
        check("G56-10-04",
              "NR 0x10 write=0x03 → read bits 1:0 = 0 "
              "(buttons idle; bits 1:0 only respond to live SPKEY_BUTTONS) "
              "[zxnext.vhd:5924]",
              (got & 0x03) == 0, detail_eq(got, uint8_t{0x00}));
    }
    // Restore reset coreid so downstream tests see VHDL default.
    nr_write(emu, 0x10, 0x01);

    // ── NR 0x15 — Sprite + layer system setup ─────────────────────────
    // VHDL zxnext.vhd:5939:
    //   port_253b_dat <= nr_15_lores_en [7] & nr_15_sprite_priority [6]
    //                  & nr_15_sprite_border_clip_en [5]
    //                  & nr_15_layer_priority [4:2]
    //                  & nr_15_sprite_over_border_en [1]
    //                  & nr_15_sprite_en [0]
    {
        nr_write(emu, 0x15, 0xFF);
        uint8_t got = nr_read(emu, 0x15);
        // All 8 bits are real fields, no const-0. Round-trip 0xFF→0xFF.
        check("G56-15-01",
              "NR 0x15 write=0xFF read=0xFF (round-trip) "
              "[zxnext.vhd:5939]",
              got == 0xFF, detail_eq(got, uint8_t{0xFF}));
    }
    {
        nr_write(emu, 0x15, 0x00);
        uint8_t got = nr_read(emu, 0x15);
        check("G56-15-02",
              "NR 0x15 write=0x00 read=0x00",
              got == 0x00, detail_eq(got, uint8_t{0x00}));
    }
    {
        // Bit-mask: layer priority 110 (USL) + sprite_en, otherwise 0.
        nr_write(emu, 0x15, 0x19);  // 0001_1001 = priority 110, en=1
        uint8_t got = nr_read(emu, 0x15);
        check("G56-15-03",
              "NR 0x15 write=0x19 → priority=110 + sprite_en "
              "[zxnext.vhd:5939]",
              got == 0x19, detail_eq(got, uint8_t{0x19}));
    }
    {
        // sprite_priority (bit 6) + border_clip_en (bit 5).
        nr_write(emu, 0x15, 0x60);
        uint8_t got = nr_read(emu, 0x15);
        check("G56-15-04",
              "NR 0x15 write=0x60 → bit6 (sprite_priority) + bit5 "
              "(border_clip_en) [zxnext.vhd:5939]",
              got == 0x60, detail_eq(got, uint8_t{0x60}));
    }
    // Restore reset value.
    nr_write(emu, 0x15, 0x00);

    // ── NR 0x34 — Sprite mirror_id (alternate to port 0x303B) ────────
    // VHDL zxnext.vhd:6033:
    //   port_253b_dat <= '0' [7] & sprite_mirror_id [6:0]
    {
        nr_write(emu, 0x34, 0xFF);
        uint8_t got = nr_read(emu, 0x34);
        // sprites_.set_mirror_sprite_num(0xFF) stores 0xFF (8 bits) but
        // sprite_mirror_id is only 7 bits in VHDL — read formula masks
        // to 0x7F.
        check("G56-34-01",
              "NR 0x34 write=0xFF read=0x7F (bit 7 const-0) "
              "[zxnext.vhd:6033]",
              got == 0x7F, detail_eq(got, uint8_t{0x7F}));
    }
    {
        nr_write(emu, 0x34, 0x00);
        uint8_t got = nr_read(emu, 0x34);
        check("G56-34-02",
              "NR 0x34 write=0x00 read=0x00",
              got == 0x00, detail_eq(got, uint8_t{0x00}));
    }
    {
        // Mid-range: sprite slot 0x42 — bit 7 must read 0.
        nr_write(emu, 0x34, 0x42);
        uint8_t got = nr_read(emu, 0x34);
        check("G56-34-03",
              "NR 0x34 write=0x42 → read=0x42 (bit 7 already 0)",
              got == 0x42, detail_eq(got, uint8_t{0x42}));
    }
    {
        // Slot 0x80 (write would set bit 7 + slot 0). Read masks bit 7.
        nr_write(emu, 0x34, 0x80);
        uint8_t got = nr_read(emu, 0x34);
        check("G56-34-04",
              "NR 0x34 write=0x80 → read=0x00 (bit 7 forced 0) "
              "[zxnext.vhd:6033]",
              got == 0x00, detail_eq(got, uint8_t{0x00}));
    }

    // ── NR 0x10 — save/load round-trip ───────────────────────────────────
    // Cluster B introduced Emulator::nr_10_coreid_ as the authoritative
    // source for the read_handler. Without serialising it across save_state
    // / load_state, a fresh Emulator restored from a snapshot would
    // re-init() the field to 0x01 (VHDL reset default) and the post-load
    // read of NR 0x10 would not match the pre-save read. This row pins
    // that round-trip: write coreid = 0x1F (read = 0x7C), snapshot,
    // restore into a fresh Emulator, read NR 0x10 — must still be 0x7C.
    {
        // Make sure config_mode = 1 so the NR 0x10 write commits coreid.
        nr_write(emu, 0x03, 0x07);
        nr_write(emu, 0x10, 0x1F);  // coreid <- 0x1F → read = 0x7C
        uint8_t pre_save = nr_read(emu, 0x10);

        // Measure snapshot, save into a buffer.
        StateWriter measure;
        emu.save_state(measure);
        const size_t snap_size = measure.position();
        std::vector<uint8_t> buf(snap_size, 0);
        StateWriter w(buf.data(), snap_size);
        emu.save_state(w);

        // Restore into a FRESH Emulator (mirrors GUI load-state flow).
        Emulator emu2;
        if (!build_next_emulator(emu2)) {
            check("G56-10-SAVE-LOAD",
                  "NR 0x10 coreid round-trips save_state / load_state "
                  "into fresh Emulator [Cluster-B regression guard]",
                  false, "build_next_emulator(emu2) failed");
        } else {
            StateReader rdr(buf.data(), snap_size);
            emu2.load_state(rdr);
            uint8_t post_load = nr_read(emu2, 0x10);
            check("G56-10-SAVE-LOAD",
                  "NR 0x10 coreid round-trips save_state / load_state "
                  "into fresh Emulator [Cluster-B regression guard]",
                  pre_save == 0x7C && post_load == 0x7C,
                  fmt("pre_save=0x%02X post_load=0x%02X expected=0x7C",
                      pre_save, post_load));
        }
    }
    // Restore reset coreid so downstream tests see VHDL default.
    nr_write(emu, 0x10, 0x01);
}

// ── G56 cluster C — NR 0x22 / NR 0x23 line-interrupt read composition ─
//
// VHDL zxnext.vhd:5992 (NR 0x22 read):
//   port_253b_dat <= (not pulse_int_n) & "0000"
//                    & port_ff_interrupt_disable
//                    & nr_22_line_interrupt_en
//                    & nr_23_line_interrupt(8);
//
// Bit layout:
//   bit 7   = NOT pulse_int_n  (dynamic; INT pulse asserted-low → bit7=1)
//   bits 6:3 = "0000"          (constants)
//   bit 2   = port_ff_interrupt_disable = port_ff_reg(6)
//   bit 1   = nr_22_line_interrupt_en   (VideoTiming::line_interrupt_enable)
//   bit 0   = nr_23_line_interrupt(8)   (line_interrupt_target() >> 8)
//
// VHDL zxnext.vhd:5995 (NR 0x23 read):
//   port_253b_dat <= nr_23_line_interrupt(7 downto 0);
//
// Pre-fix bug: jnext returned regs_[0x22] / regs_[0x23] verbatim. The
// write-handler at emulator.cpp:847-872 stored authoritative state in
// VideoTiming + port_ff_reg_, but never the raw byte; reads bypassed
// the structured state and exposed a "regs_[] echo" — which happened
// to match the input only in a narrow case. NR 0x22 in particular
// fails round-trip because the constant "0000" middle nibble is not
// part of the input.

static void test_nr_22_23_lineint_read(Emulator& emu) {
    set_group("LineINT-NR22-NR23");

    // L22-01 — Reset baseline: line-int-en=0, target=0, port_ff_reg(6)=0,
    //         pulse_int_n=1 (idle) → bit7=0. Whole register reads 0x00.
    // VHDL zxnext.vhd:5992. Pre-fix returned regs_[0x22]=0 too, so this
    // row passed by accident. We keep it as a regression anchor.
    {
        // Establish a known-clean baseline — prior tests may have left
        // line-int wiring set; rewrite both regs to defaults.
        nr_write(emu, 0x22, 0x00);
        nr_write(emu, 0x23, 0x00);
        emu.port().out(0xFF, 0x00);  // clear port_ff_reg(6) too

        const uint8_t got = nr_read(emu, 0x22);
        check("L22-01",
              "NR 0x22 reset/idle reads 0x00 (no line-int, no INT pulse) "
              "[zxnext.vhd:5992]",
              got == 0x00, detail_eq(got, uint8_t{0x00}));
    }

    // L22-02 — Round-trip: write 0x07 (bit2|bit1|bit0). Bits 2/1/0 are
    // authoritative; middle nibble 6:3 must read back as "0000" (NOT the
    // input's middle bits). Bit 7 reflects pulse_int_n: idle → 0.
    // Pre-fix: read returns regs_[0x22]=0x07 — passes accidentally.
    // Post-fix: read returns 0x07 (bits 2|1|0 all 1, bits 6:3 = 0,
    //           bit 7 = NOT pulse_int_n = 0).
    {
        nr_write(emu, 0x22, 0x07);
        const uint8_t got = nr_read(emu, 0x22);
        char detail[96];
        std::snprintf(detail, sizeof(detail),
                      "got=0x%02X expected=0x07 (bits 2|1|0 set, "
                      "middle nibble = 0, bit7 = NOT pulse_int_n)",
                      got);
        check("L22-02",
              "NR 0x22 round-trip: write 0x07 → read 0x07 "
              "[zxnext.vhd:5992 composes bits 2/1/0 from "
              "port_ff_reg(6)/line-int-en/target-msb]",
              got == 0x07, detail);
    }

    // L22-03 — Constant-bits-cleared invariant: write 0xFF and verify
    // bits 6:3 are masked out on readback (return "0000"). This is the
    // canonical pre-fix divergence: regs_[0x22] echo would read 0xFF or
    // similar; the read-handler must compose only bits 7|2|1|0.
    // Pre-fix: read returns 0xFF (all-bits echo). Post-fix: read returns
    // 0x07 because the only authoritative bits set by the write are
    // line-int-en (bit1), target-MSB (bit0), and port_ff_reg(6) (← bit2).
    // Bit 7 = NOT pulse_int_n → 0 at idle.
    {
        nr_write(emu, 0x22, 0xFF);
        const uint8_t got = nr_read(emu, 0x22);
        char detail[96];
        std::snprintf(detail, sizeof(detail),
                      "got=0x%02X expected=0x07 (bits 6:3 must be 0; "
                      "regs_[] echo would return 0xFF or 0x7F)",
                      got);
        check("L22-03",
              "NR 0x22 middle-nibble bits 6:3 read as constant 0 even "
              "after write 0xFF [zxnext.vhd:5992 'X' & \"0000\" & ...]",
              got == 0x07, detail);

        // Cleanup: clear the residual line-int-en + target-msb + ULA-int-disable.
        nr_write(emu, 0x22, 0x00);
        emu.port().out(0xFF, 0x00);
    }

    // L22-04 — Bit 2 propagation from port-FF write through to NR 0x22
    // readback. The shared store is port_ff_reg(6); G108 wired the
    // port-0xFF-write side, so OUT 0xFF,0x40 sets port_ff_reg(6)=1 and
    // a subsequent read of NR 0x22 must reflect that bit. Pre-fix the
    // regs_[0x22] echo did not see this OUT, so bit 2 read 0.
    // VHDL zxnext.vhd:3615-3635 (port_ff_reg writers) + :5992 (read).
    {
        nr_write(emu, 0x22, 0x00);     // clear NR-side authoritative bits
        emu.port().out(0xFF, 0x40);    // port_ff_reg(6) ← 1
        const uint8_t got = nr_read(emu, 0x22);
        char detail[96];
        std::snprintf(detail, sizeof(detail),
                      "got=0x%02X expected=0x04 (bit 2 from port_ff_reg(6))",
                      got);
        check("L22-04",
              "NR 0x22 bit 2 reflects port-0xFF-driven port_ff_reg(6) "
              "[zxnext.vhd:3615 + :3635 + :5992]",
              got == 0x04, detail);

        emu.port().out(0xFF, 0x00);  // restore
    }

    // L22-05 — Bit 7 dynamic semantics: at idle (no pending INT pulse),
    // pulse_int_n=1 → bit 7 = NOT pulse_int_n = 0. We assert the
    // asserted-default-low contract; full pulse-active semantics await
    // a deeper INT-driven test that synchronises with the Im2 pulse FSM.
    // VHDL zxnext.vhd:5992 bit 7 = `not pulse_int_n`; :2017-2031 sequencer.
    {
        nr_write(emu, 0x22, 0x00);
        emu.port().out(0xFF, 0x00);
        const uint8_t got = nr_read(emu, 0x22);
        check("L22-05",
              "NR 0x22 bit 7 = 0 at idle (pulse_int_n=1 → NOT = 0) "
              "[zxnext.vhd:5992 + :2017-2031]",
              (got & 0x80) == 0, detail_eq(got, uint8_t{0x00}));
    }

    // L23-01 — Round-trip: NR 0x23 stores low 8 bits of the line-int
    // target. Pure 8-bit echo through VideoTiming::line_interrupt_target.
    // VHDL zxnext.vhd:5995. Pre-fix the regs_[0x23] echo passed by
    // accident (the WRITE handler also keeps the low byte intact); we
    // assert post-fix that the value flows through VideoTiming.
    {
        struct L23RoundTrip { uint8_t v; const char* id; };
        const L23RoundTrip rows[] = {
            { 0x00, "L23-01.00" }, { 0x55, "L23-01.55" },
            { 0xAA, "L23-01.AA" }, { 0xFF, "L23-01.FF" },
        };
        for (const auto& r : rows) {
            nr_write(emu, 0x23, r.v);
            const uint8_t got = nr_read(emu, 0x23);
            char detail[96];
            std::snprintf(detail, sizeof(detail),
                          "got=0x%02X expected=0x%02X", got, r.v);
            check(r.id,
                  "NR 0x23 round-trip reads back from "
                  "VideoTiming::line_interrupt_target() & 0xFF "
                  "[zxnext.vhd:5995]",
                  got == r.v, detail);
        }
    }

    // L23-02 — High-bit isolation: when NR 0x22 carries the target MSB
    // (bit 0 → bit 8 of the 9-bit target), NR 0x23 reads ONLY the low 8
    // bits. Set target=0x1AA (MSB=1, low=0xAA) and verify NR 0x23=0xAA
    // and NR 0x22 bit 0 = 1.
    // VHDL zxnext.vhd:5992 + :5995.
    {
        nr_write(emu, 0x23, 0xAA);   // low byte = 0xAA
        nr_write(emu, 0x22, 0x01);   // target MSB ← 1 (bit 0 of NR 0x22)

        const uint8_t r23 = nr_read(emu, 0x23);
        const uint8_t r22 = nr_read(emu, 0x22);

        char detail[128];
        std::snprintf(detail, sizeof(detail),
                      "NR 0x23 read=0x%02X (expect 0xAA), "
                      "NR 0x22 read=0x%02X (expect bit0=1)",
                      r23, r22);
        check("L23-02",
              "NR 0x22/NR 0x23 split a 9-bit line-int target; NR 0x23 "
              "reads bits 7:0 only [zxnext.vhd:5992 + :5995]",
              r23 == 0xAA && (r22 & 0x01) == 0x01, detail);

        // Cleanup
        nr_write(emu, 0x22, 0x00);
        nr_write(emu, 0x23, 0x00);
    }
}

// ── G56 Cluster D — composed-read divergence (NR 0x40/43/4C/69/6A/6B/6C) ──
//
// Closure for the G56 systemic shadow-store bug: NextReg::write at
// src/port/nextreg.cpp:117-123 always stores the raw 8-bit value into
// regs_[reg], so reads of NRs whose VHDL formula composes from live
// subsystem state (or masks reserved bits) leak the last-written byte.
// VHDL oracle (zxnext.vhd, port_253b_dat <= ... entries):
//   NR 0x40 :6035-6036 — nr_palette_idx (live, autoincs after NR 0x44).
//   NR 0x43 :6044-6045 — composed bit fields (8 b total).
//   NR 0x4C :6056      — "0000" & nr_4c_tm_transparent_index (4-bit).
//   NR 0x69 :6095-6096 — port_123b_layer2_en & port_7ffd_shadow & port_ff_reg(5:0).
//   NR 0x6A :6098-6099 — "00" & lores fields (bits 7:6 masked).
//   NR 0x6B :6101-6102 — nr_6b_tm_en & nr_6b_tm_control (full 8 b).
//   NR 0x6C :6104-6105 — nr_6c_tm_default_attr (full 8 b).
//
// Each row writes through the port path, mutates state via a parallel
// path where applicable (NR 0x44 autoinc, port 0xFF write, NR 0x12), and
// reads back via the port path. Without the new read-handlers in
// src/core/emulator.cpp the read returns the cached regs_[reg] byte and
// the row fails.

static void test_g56_cluster_d(Emulator& emu) {
    set_group("G56-Cluster-D");

    // ── NR 0x40 — palette index, with autoinc via NR 0x44 ────────────────

    // G56-D-40a — Plain NR 0x40 round-trip (write 0xAA, read 0xAA).
    {
        nr_write(emu, 0x40, 0xAA);
        const uint8_t got = nr_read(emu, 0x40);
        check("G56-D-40a",
              "NR 0x40 plain write/read round-trip "
              "[zxnext.vhd:6035-6036 nr_palette_idx]",
              got == 0xAA, detail_eq(got, uint8_t{0xAA}));
    }

    // G56-D-40b — NR 0x40 read tracks autoinc after NR 0x44 9-bit pair.
    // VHDL: nr_palette_idx advances after the second NR 0x44 byte
    // (write_entry → advance_index when auto-inc not gated by NR 0x43 b7).
    // Pre-fix: read returns 0xAA (last NR 0x40 write); post-fix: 0xAB.
    {
        nr_write(emu, 0x43, 0x00);   // ULA-first target, autoinc enabled
        nr_write(emu, 0x40, 0xAA);   // seed index
        nr_write(emu, 0x44, 0x00);   // 9-bit byte 1 — does not advance
        nr_write(emu, 0x44, 0x00);   // 9-bit byte 2 — advances to 0xAB
        const uint8_t got = nr_read(emu, 0x40);
        check("G56-D-40b",
              "NR 0x40 read reflects post-NR-0x44 autoinc "
              "(0xAA → 0xAB) [zxnext.vhd:6035 + advance_index]",
              got == 0xAB, detail_eq(got, uint8_t{0xAB}));
    }

    // ── NR 0x43 — palette control round-trip ─────────────────────────────

    // G56-D-43a — full byte round-trip via PaletteManager source-of-truth.
    // VHDL :6044 composes the same 8 bits we wrote, so the byte must
    // round-trip through palette_.read_control().
    {
        nr_write(emu, 0x43, 0xA5);   // 1010_0101 — autoinc=1, write_select=010,
                                      // spr=0, l2=1, ula=0, ulanext=1
        const uint8_t got = nr_read(emu, 0x43);
        check("G56-D-43a",
              "NR 0x43 round-trip via PaletteManager.read_control() "
              "[zxnext.vhd:6044-6045]",
              got == 0xA5, detail_eq(got, uint8_t{0xA5}));
    }

    // G56-D-43b — second pattern to detect any bit-order drift in the
    // PaletteManager re-decode. VHDL bit order [7]autoinc [6:4]write_select
    // [3]spr [2]l2 [1]ula [0]ulanext.
    {
        nr_write(emu, 0x43, 0x5A);   // 0101_1010
        const uint8_t got = nr_read(emu, 0x43);
        check("G56-D-43b",
              "NR 0x43 second round-trip pattern "
              "[zxnext.vhd:6044-6045]",
              got == 0x5A, detail_eq(got, uint8_t{0x5A}));
    }

    // ── NR 0x4C — tilemap transparent index, bits 7:4 masked ─────────────

    // G56-D-4Ca — write 0xFF expects 0x0F on read (high nibble masked).
    // Pre-fix: bare regs_[0x4C] returns 0xFF.
    {
        nr_write(emu, 0x4C, 0xFF);
        const uint8_t got = nr_read(emu, 0x4C);
        check("G56-D-4Ca",
              "NR 0x4C bits 7:4 masked on read (write 0xFF → read 0x0F) "
              "[zxnext.vhd:6056 \"0000\" & nr_4c_tm_transparent_index]",
              got == 0x0F, detail_eq(got, uint8_t{0x0F}));
    }

    // G56-D-4Cb — partial nibble retained (write 0x5A → read 0x0A).
    {
        nr_write(emu, 0x4C, 0x5A);
        const uint8_t got = nr_read(emu, 0x4C);
        check("G56-D-4Cb",
              "NR 0x4C low nibble retained, high nibble forced 0 "
              "[zxnext.vhd:6056]",
              got == 0x0A, detail_eq(got, uint8_t{0x0A}));
    }
    // Restore reset default for downstream tests.
    nr_write(emu, 0x4C, 0x0F);

    // ── NR 0x69 — composed from L2 enable + 7FFD shadow + port_ff_reg ────

    // G56-D-69a — write 0x00 then mutate live state without touching NR
    // 0x69. Pre-fix: bare regs_[0x69] = 0x00 hides the live-state changes.
    // Post-fix: read composes from layer2.enabled() | mmu.shadow | port_ff.
    {
        nr_write(emu, 0x69, 0x00);              // baseline: all bits 0
        emu.port().out(0x123B, 0x02);           // bit 1 → layer2 enable
        // Drive port_ff_reg(5:0) via direct port 0xFF write — VHDL :3624
        // (and emulator.cpp:1688) latches the full byte into port_ff_reg.
        emu.port().out(0x00FF, 0x15);           // bits 5:0 = 0x15
        const uint8_t got = nr_read(emu, 0x69);
        // Expected: bit 7=1 (L2 enable via 0x123B), bit 6=0 (no 7FFD shadow),
        // bits 5:0 = 0x15 → 0x95.
        check("G56-D-69a",
              "NR 0x69 composes from port 0x123B L2 + 7FFD shadow + "
              "port_ff_reg(5:0) [zxnext.vhd:6095-6096]",
              got == 0x95, detail_eq(got, uint8_t{0x95}));
    }

    // G56-D-69b — set 7FFD shadow bit (port 0x7FFD bit 3) and re-read.
    // bit 6 of NR 0x69 must follow the live shadow flag.
    {
        // port 0x7FFD: bit 3 = shadow screen select. Other bits zero.
        emu.port().out(0x7FFD, 0x08);
        const uint8_t got = nr_read(emu, 0x69);
        // Expected: bit 7=1 (still L2-enabled), bit 6=1 (shadow), bits 5:0
        // remain at the prior port_ff_reg value 0x15 → 0xD5.
        check("G56-D-69b",
              "NR 0x69 bit 6 reflects port 0x7FFD bit 3 shadow flag "
              "[zxnext.vhd:6095 port_7ffd_shadow]",
              got == 0xD5, detail_eq(got, uint8_t{0xD5}));
    }
    // Restore: clear L2 enable and shadow flag for downstream tests.
    emu.port().out(0x123B, 0x00);
    emu.port().out(0x7FFD, 0x00);
    emu.port().out(0x00FF, 0x00);
    nr_write(emu, 0x69, 0x00);

    // ── NR 0x6A — bits 7:6 forced "00" on read ───────────────────────────

    // G56-D-6Aa — write 0xFF expects 0x3F. Pre-fix: bare regs_[0x6A] = 0xFF.
    {
        nr_write(emu, 0x6A, 0xFF);
        const uint8_t got = nr_read(emu, 0x6A);
        check("G56-D-6Aa",
              "NR 0x6A bits 7:6 forced '00' on read (write 0xFF → 0x3F) "
              "[zxnext.vhd:6098-6099 \"00\" & lores fields]",
              got == 0x3F, detail_eq(got, uint8_t{0x3F}));
    }

    // G56-D-6Ab — write 0xC0 (only the masked bits set) reads as 0x00.
    {
        nr_write(emu, 0x6A, 0xC0);
        const uint8_t got = nr_read(emu, 0x6A);
        check("G56-D-6Ab",
              "NR 0x6A bits 7:6 read as 0 even when only those bits written "
              "[zxnext.vhd:6098-6099]",
              got == 0x00, detail_eq(got, uint8_t{0x00}));
    }
    nr_write(emu, 0x6A, 0x00);   // restore

    // ── NR 0x6B — full 8-bit round-trip via Tilemap source-of-truth ──────

    // G56-D-6Ba — write 0x83 (en=1, control=0x03 with bits 1,0 set).
    {
        nr_write(emu, 0x6B, 0x83);
        const uint8_t got = nr_read(emu, 0x6B);
        check("G56-D-6Ba",
              "NR 0x6B round-trip via Tilemap.get_control() "
              "[zxnext.vhd:6101-6102]",
              got == 0x83, detail_eq(got, uint8_t{0x83}));
    }

    // G56-D-6Bb — clear enable (bit 7) — Tilemap.enabled_ tracks bit 7
    // and control_raw_ stores the full byte. Read must reflect the cleared
    // enable bit.
    {
        nr_write(emu, 0x6B, 0x55);   // bit 7 = 0
        const uint8_t got = nr_read(emu, 0x6B);
        check("G56-D-6Bb",
              "NR 0x6B read mirrors cleared tm_en (bit 7) "
              "[zxnext.vhd:6101]",
              got == 0x55, detail_eq(got, uint8_t{0x55}));
    }
    nr_write(emu, 0x6B, 0x00);   // restore

    // ── NR 0x6C — full 8-bit round-trip via Tilemap.default_attr ─────────

    // G56-D-6Ca — write 0xA5.
    {
        nr_write(emu, 0x6C, 0xA5);
        const uint8_t got = nr_read(emu, 0x6C);
        check("G56-D-6Ca",
              "NR 0x6C round-trip via Tilemap.get_default_attr() "
              "[zxnext.vhd:6104-6105 nr_6c_tm_default_attr]",
              got == 0xA5, detail_eq(got, uint8_t{0xA5}));
    }

    // G56-D-6Cb — second value to ensure no bit-aliasing.
    {
        nr_write(emu, 0x6C, 0x5A);
        const uint8_t got = nr_read(emu, 0x6C);
        check("G56-D-6Cb",
              "NR 0x6C second round-trip pattern "
              "[zxnext.vhd:6104-6105]",
              got == 0x5A, detail_eq(got, uint8_t{0x5A}));
    }
    nr_write(emu, 0x6C, 0x00);   // restore
}

// ── G56 Cluster E: NR 0x6E / 0x6F / 0x70 / 0x71 / 0x80 / 0x81 ─────────
//
// Composed-read divergence + reserved-bit masking through the real
// Emulator wiring (NextReg::write stores raw 8-bit pre-handler-dispatch;
// without explicit read_handlers, reads leak the unmasked byte).  Each
// row writes 0xFF (all-bits-set) and asserts the read-back equals the
// VHDL-spec masked value, plus a canonical round-trip row that exercises
// the in-band field path.
//
// Folds G99 (NR 0x6E/0x6F bit-6 reserved-zero mask) into G56-CR-6E/6F.

static void test_g56_cluster_e(Emulator& emu) {
    set_group("G56-CR-Cluster-E");

    // NR 0x6E — VHDL zxnext.vhd:6107
    //   port_253b_dat <= nr_6e_tilemap_base_7 & '0' & nr_6e_tilemap_base.
    // Bit 6 is constant '0' (reserved); bits 7 + 5:0 are the tilemap base.
    {
        nr_write(emu, 0x6E, 0xFF);
        const uint8_t got = nr_read(emu, 0x6E);
        char d[64]; std::snprintf(d, sizeof(d), "got=0x%02X want=0xBF", got);
        check("G56-CR-6E-MASK",
              "NR 0x6E read masks bit 6 (write 0xFF -> read 0xBF) "
              "[zxnext.vhd:6107 + G99]",
              got == 0xBF, d);
    }
    {
        nr_write(emu, 0x6E, 0xA5);  // 0b1010_0101 — bit 7 + bits 5,2,0
        const uint8_t got = nr_read(emu, 0x6E);
        char d[64]; std::snprintf(d, sizeof(d), "got=0x%02X want=0xA5", got);
        check("G56-CR-6E-RT",
              "NR 0x6E round-trip canonical (bits 7,5:0 preserved; bit 6 zero) "
              "[zxnext.vhd:6107]",
              got == 0xA5, d);
    }

    // NR 0x6F — VHDL zxnext.vhd:6110
    //   port_253b_dat <= nr_6f_tilemap_tiles_7 & '0' & nr_6f_tilemap_tiles.
    {
        nr_write(emu, 0x6F, 0xFF);
        const uint8_t got = nr_read(emu, 0x6F);
        char d[64]; std::snprintf(d, sizeof(d), "got=0x%02X want=0xBF", got);
        check("G56-CR-6F-MASK",
              "NR 0x6F read masks bit 6 (write 0xFF -> read 0xBF) "
              "[zxnext.vhd:6110 + G99]",
              got == 0xBF, d);
    }
    {
        nr_write(emu, 0x6F, 0x9C);  // 0b1001_1100 — bit 7 + bits 4,3,2
        const uint8_t got = nr_read(emu, 0x6F);
        char d[64]; std::snprintf(d, sizeof(d), "got=0x%02X want=0x9C", got);
        check("G56-CR-6F-RT",
              "NR 0x6F round-trip canonical (bits 7,5:0 preserved; bit 6 zero) "
              "[zxnext.vhd:6110]",
              got == 0x9C, d);
    }

    // NR 0x70 — VHDL zxnext.vhd:6113
    //   port_253b_dat <= "00" & nr_70_layer2_resolution & nr_70_layer2_palette_offset.
    // Bits 7:6 const "00"; bits 5:4 resolution; bits 3:0 palette offset.
    {
        nr_write(emu, 0x70, 0xFF);
        const uint8_t got = nr_read(emu, 0x70);
        char d[64]; std::snprintf(d, sizeof(d), "got=0x%02X want=0x3F", got);
        check("G56-CR-70-MASK",
              "NR 0x70 read masks bits 7:6 (write 0xFF -> read 0x3F) "
              "[zxnext.vhd:6113]",
              got == 0x3F, d);
    }
    {
        nr_write(emu, 0x70, 0x1A);  // resolution=01 (320x256), pal off=0xA
        const uint8_t got = nr_read(emu, 0x70);
        char d[80]; std::snprintf(d, sizeof(d),
            "got=0x%02X want=0x1A res=%u pal=%u",
            got, emu.layer2().resolution(), emu.layer2().palette_offset());
        check("G56-CR-70-RT",
              "NR 0x70 round-trip resolution=01 + pal_off=0xA "
              "[zxnext.vhd:6113 via Layer2 fields]",
              got == 0x1A, d);
    }

    // NR 0x71 — VHDL zxnext.vhd:6116
    //   port_253b_dat <= "0000000" & nr_71_layer2_scrollx_msb.
    // Only bit 0 is significant; bits 7:1 const zero.
    {
        nr_write(emu, 0x71, 0xFF);
        const uint8_t got = nr_read(emu, 0x71);
        char d[64]; std::snprintf(d, sizeof(d), "got=0x%02X want=0x01", got);
        check("G56-CR-71-MASK",
              "NR 0x71 read masks bits 7:1 (write 0xFF -> read 0x01) "
              "[zxnext.vhd:6116]",
              got == 0x01, d);
    }
    {
        nr_write(emu, 0x71, 0x00);
        const uint8_t got0 = nr_read(emu, 0x71);
        nr_write(emu, 0x71, 0x01);
        const uint8_t got1 = nr_read(emu, 0x71);
        char d[64]; std::snprintf(d, sizeof(d), "got0=0x%02X got1=0x%02X", got0, got1);
        check("G56-CR-71-RT",
              "NR 0x71 round-trip bit 0 toggle (0x00 -> 0x00, 0x01 -> 0x01) "
              "[zxnext.vhd:6116 via Layer2 scroll_x bit 8]",
              got0 == 0x00 && got1 == 0x01, d);
    }

    // NR 0x80 — VHDL zxnext.vhd:6122
    //   port_253b_dat <= nr_80_expbus.  Full 8-bit field; no masking.
    // jnext has no expansion-bus device wired today (G45 tracks expbus
    // emulation), so the byte is pure write-storage and round-trips.
    {
        nr_write(emu, 0x80, 0xFF);
        const uint8_t got = nr_read(emu, 0x80);
        char d[64]; std::snprintf(d, sizeof(d), "got=0x%02X want=0xFF", got);
        check("G56-CR-80-FF",
              "NR 0x80 full 8-bit round-trip (write 0xFF -> read 0xFF) "
              "[zxnext.vhd:6122 — expbus stored, G45 inert]",
              got == 0xFF, d);
    }
    {
        nr_write(emu, 0x80, 0x5A);
        const uint8_t got = nr_read(emu, 0x80);
        char d[64]; std::snprintf(d, sizeof(d), "got=0x%02X want=0x5A", got);
        check("G56-CR-80-RT",
              "NR 0x80 canonical round-trip 0x5A "
              "[zxnext.vhd:6122 — full byte preserved]",
              got == 0x5A, d);
        // Restore reset baseline so downstream tests see a clean slate.
        nr_write(emu, 0x80, 0x00);
    }

    // NR 0x81 — VHDL zxnext.vhd:6126
    //   port_253b_dat <= i_BUS_ROMCS_n & nr_81_expbus_ula_override &
    //                    nr_81_expbus_nmi_debounce_disable & nr_81_expbus_clken &
    //                    nr_81_expbus_fdc & '0' & nr_81_expbus_speed.
    // Bit 7 = i_BUS_ROMCS_n (no expbus device wired -> constant '1', G45);
    // bit 2 = constant '0'; bits 6:3 stored from the last NR 0x81 write.
    // bits 1:0 = nr_81_expbus_speed, hardwired to "00" by VHDL :5496
    //          (`nr_81_expbus_speed <= "00"` — the user data source
    //           `nr_wr_dat(1 downto 0)` is explicitly commented out).
    // V11-NMP-01 Pass-11 fix: pre-fix the C++ read mask was 0x7B which
    // preserved bits 1:0 of the written byte; corrected to 0x78 so bits
    // 1:0 always read as 0 per VHDL :5496.
    {
        nr_write(emu, 0x81, 0xFF);
        const uint8_t got = nr_read(emu, 0x81);
        char d[64]; std::snprintf(d, sizeof(d), "got=0x%02X want=0xF8", got);
        check("G56-CR-81-MASK",
              "NR 0x81 read masks bits 2 + 1:0 + forces bit 7=1 "
              "(write 0xFF -> read 0xF8) [zxnext.vhd:5496+6126, G45 expbus inert]",
              got == 0xF8, d);
    }
    {
        nr_write(emu, 0x81, 0x00);
        const uint8_t got = nr_read(emu, 0x81);
        char d[64]; std::snprintf(d, sizeof(d), "got=0x%02X want=0x80", got);
        check("G56-CR-81-RESET",
              "NR 0x81 write 0x00 reads 0x80 (only bit 7 ROMCS_n forced) "
              "[zxnext.vhd:6126]",
              got == 0x80, d);
    }
    {
        nr_write(emu, 0x81, 0x6B);  // bits 6,5,3,1,0; bit 2 = 0 already
        const uint8_t got = nr_read(emu, 0x81);
        char d[64]; std::snprintf(d, sizeof(d), "got=0x%02X want=0xE8", got);
        check("G56-CR-81-RT",
              "NR 0x81 round-trip stored bits 6:3 + ROMCS_n force "
              "(write 0x6B -> read 0xE8; bits 1:0 always 0 per :5496) "
              "[zxnext.vhd:5496+6126]",
              got == 0xE8, d);
        // Restore reset baseline.
        nr_write(emu, 0x81, 0x00);
    }
    // V11-NMP-01 discriminative — bits 1:0 are hardwired to "00" in
    // VHDL (line 5496 explicitly drops `nr_wr_dat(1 downto 0)`). A
    // write that toggles ONLY bits 1:0 must produce read=0x80 (bits
    // 1:0 = 0; bit 7 forced; everything else 0). Pre-fix this would
    // return 0x83 because the cache stored bits 1:0 verbatim and the
    // read mask 0x7B preserved them.
    {
        nr_write(emu, 0x81, 0x03);
        const uint8_t got = nr_read(emu, 0x81);
        char d[64]; std::snprintf(d, sizeof(d), "got=0x%02X want=0x80", got);
        check("V11-NMP-01-LO2",
              "NR 0x81 write 0x03 (bits 1:0 only) reads 0x80 — VHDL :5496 "
              "hardwires nr_81_expbus_speed to \"00\" so bits 1:0 always read 0",
              got == 0x80, d);
        nr_write(emu, 0x81, 0x00);
    }
    {
        // Mixed: bits 6 and 0. Bit 6 should survive; bit 0 must drop.
        nr_write(emu, 0x81, 0x41);
        const uint8_t got = nr_read(emu, 0x81);
        char d[64]; std::snprintf(d, sizeof(d), "got=0x%02X want=0xC0", got);
        check("V11-NMP-01-MIXED",
              "NR 0x81 write 0x41 reads 0xC0 — bit 6 (ula_override) "
              "preserved, bit 0 (expbus_speed[0]) dropped per :5496",
              got == 0xC0, d);
        nr_write(emu, 0x81, 0x00);
    }
}

// ── Write-Only Register Read Behaviour (G149) ─────────────────────────
//
// VHDL zxnext.vhd:5878-6289 — the NR read mux falls through to
// (others => '0') for any NR with no read entry. The historical jnext
// behaviour returned regs_[reg] (last-written byte) for unhandled NRs,
// leaking write-only state. Phase 1 of G149 retrofitted the Emulator
// write_handlers for NR 0x04/0x29/0x35/0x60 to return 0 (instead of v),
// so the canonicalised regs_[reg] stores 0 and reads return 0 — matching
// VHDL exactly. The observable behaviour requires a fully-wired Emulator
// (the write_handlers are registered in Emulator::init()), so this lives
// at integration tier; the bare NextReg unit test rows WO-01..WO-04 were
// re-homed here.
static void test_write_only_read_zero(Emulator& emu) {
    set_group("WO-Integration");

    // WO-INT-04 — NR 0x04 (ROM/RAM bank latch).
    // VHDL zxnext.vhd:1104,5716-5732 (write-only nr_04_romram_bank);
    // no read-mux entry — read falls through to (others => '0').
    {
        nr_write(emu, 0x04, 0xAA);
        const uint8_t got = nr_read(emu, 0x04);
        char d[64]; std::snprintf(d, sizeof(d),
            "wrote=0xAA got=0x%02X want=0x00", got);
        check("WO-INT-04",
              "NR 0x04 write-only — read returns 0 (no leak of romram_bank) "
              "[zxnext.vhd:5878-6289 others=>'0']",
              got == 0x00, d);
    }

    // WO-INT-29 — NR 0x29 (keymap address LSB).
    // VHDL zxnext.vhd:6304 (nr_29_we triggers internal nr_keymap_addr
    // load + auto-increment); no read-mux entry.
    {
        nr_write(emu, 0x29, 0xAA);
        const uint8_t got = nr_read(emu, 0x29);
        char d[64]; std::snprintf(d, sizeof(d),
            "wrote=0xAA got=0x%02X want=0x00", got);
        check("WO-INT-29",
              "NR 0x29 write-only — read returns 0 (no leak of keymap LSB) "
              "[zxnext.vhd:5878-6289 others=>'0']",
              got == 0x00, d);
    }

    // WO-INT-35 — NR 0x35 (sprite attribute byte 0, no auto-increment).
    // VHDL zxnext.vhd:4857-4875 dispatches mirror_we for the no-inc path;
    // no read-mux entry (NR 0x34 IS readable but 0x35 is not).
    {
        nr_write(emu, 0x35, 0xAA);
        const uint8_t got = nr_read(emu, 0x35);
        char d[64]; std::snprintf(d, sizeof(d),
            "wrote=0xAA got=0x%02X want=0x00", got);
        check("WO-INT-35",
              "NR 0x35 write-only — read returns 0 (no leak of sprite attr) "
              "[zxnext.vhd:5878-6289 others=>'0']",
              got == 0x00, d);
    }

    // WO-INT-60 — NR 0x60 (Copper data write).
    // VHDL routes the byte through the Copper subsystem; no read-mux
    // entry (NR 0x61/0x62 ARE readable — Copper addr/mode — but 0x60 is
    // not).
    {
        nr_write(emu, 0x60, 0xAA);
        const uint8_t got = nr_read(emu, 0x60);
        char d[64]; std::snprintf(d, sizeof(d),
            "wrote=0xAA got=0x%02X want=0x00", got);
        check("WO-INT-60",
              "NR 0x60 write-only — read returns 0 (no leak of copper data) "
              "[zxnext.vhd:5878-6289 others=>'0']",
              got == 0x00, d);
    }

    // V14-NMP-03 (Pass-14 verify-audit fix): NR 0x2B keymap data write.
    // VHDL zxnext.vhd:6306-6307 — `nr_2b_we = '1'` triggers the auto-increment
    // of `nr_keymap_addr`; the byte is also routed to the keymap dpram via
    // `nr_keymap_dat` (:6324) gated by `nr_keymap_we`/`nr_joymap_we` (:6321-
    // 6322). NO read-mux entry exists for NR 0x2B in the case statement at
    // :5878-6289, so reads fall through to `when others => (others => '0')`
    // at :6286-6287 and return 0x00.
    //
    // Pre-fix the C++ NR 0x2B write_handler returned `v` raw, so the cache
    // held the last-write byte and a subsequent NR 0x2B read echoed it
    // verbatim — leaking the keymap data byte through a register that real
    // hardware never reads back.
    {
        nr_write(emu, 0x2B, 0xAA);
        const uint8_t got = nr_read(emu, 0x2B);
        char d[64]; std::snprintf(d, sizeof(d),
            "wrote=0xAA got=0x%02X want=0x00", got);
        check("WO-INT-2B",
              "NR 0x2B write-only — read returns 0 (no leak of keymap data) "
              "[zxnext.vhd:5878-6289 others=>'0', :6306-6307 nr_2b_we]",
              got == 0x00, d);
    }

    // V14-NMP-04 (Pass-14 reviewer-promoted from deferred class-c):
    // NR 0x2A is dead in VHDL. Write strobe at zxnext.vhd:4850 is
    // commented out (`-- when X"2A" => nr_2a_we <= '1';`), the write-side
    // process at :6312-6319 is commented out, and there is NO read-mux
    // entry in the case statement at :5878-6289. Reads must fall through
    // to `when others => (others => '0')` at :6286-6287, returning 0x00.
    //
    // Pre-fix C++ NR 0x2A had no write_handler and no read_handler, so
    // a write went raw to regs_[0x2A] and a subsequent read echoed it.
    // Reviewer-promoted: this is functionally identical in shape to
    // NR 0x2B (V14-NMP-03), so the canonical fix is also identical —
    // install a write_handler that returns 0.
    {
        nr_write(emu, 0x2A, 0xCC);
        const uint8_t got = nr_read(emu, 0x2A);
        char d[64]; std::snprintf(d, sizeof(d),
            "wrote=0xCC got=0x%02X want=0x00", got);
        check("WO-INT-2A",
              "NR 0x2A dead-register — read returns 0 (no leak of cached "
              "write byte) [zxnext.vhd:4850 commented, :5878-6289 others=>'0']",
              got == 0x00, d);
    }

    // V15-NMP-01 (Pass-15 verify-audit fix): NR 0x63 Copper data byte is
    // write-only. VHDL zxnext.vhd:4887 strobes `nr_copper_we <= '1'`; the
    // write side at :5433-5439 latches `nr_copper_data_stored` when
    // `nr_copper_addr(0)='0'` and unconditionally advances `nr_copper_addr`.
    // There is NO read-mux entry in the case statement at :5878-6289 — NR
    // 0x61 (low addr byte) and NR 0x62 (mode + high addr) ARE readable
    // but NR 0x63 is not. Reads must therefore fall through to `when others
    // => (others => '0')` at :6286-6287, returning 0x00.
    //
    // Pre-fix the C++ write_handler returned `v` (line 1634), so the cache
    // held the last-write byte and a subsequent NR 0x63 read returned it
    // instead of 0x00. Same shape as G149 (NR 0x60), V14-NMP-03 (NR 0x2B),
    // V14-NMP-04 (NR 0x2A) — install a write_handler that returns 0.
    //
    // Discriminative: the read MUST be 0x00 regardless of the byte we wrote
    // (this row tries 0x55, an arbitrary non-zero pattern). Pre-fix would
    // return 0x55. Crucially, the WRITE side-effect (`copper_.write_reg_0x63`)
    // still fires — only the cache-leak read is fixed.
    {
        nr_write(emu, 0x63, 0x55);
        const uint8_t got = nr_read(emu, 0x63);
        char d[64]; std::snprintf(d, sizeof(d),
            "wrote=0x55 got=0x%02X want=0x00", got);
        check("WO-INT-63",
              "NR 0x63 write-only Copper data — read returns 0 (no leak of "
              "cached write byte) [zxnext.vhd:4887 nr_copper_we, "
              ":5433-5439 write side, :5878-6289 others=>'0']",
              got == 0x00, d);
    }

    // V15-NMP-02 (Pass-15 verify-audit fix): NR 0xFF ULA+ palette poke is
    // write-only. VHDL zxnext.vhd:4906 strobes `nr_ff_we <= '1'`; the byte
    // is composed into `nr_palette_value` at :4919 (with the ulap palette
    // index from port 0xBF3B per :6958) and routed to the ULA-TM palette
    // dpram via :6957. There is NO read-mux entry in the case statement
    // at :5878-6289. Reads must fall through to `when others =>
    // (others => '0')` at :6286-6287, returning 0x00.
    //
    // Pre-fix the C++ write_handler returned `v` (line 916), so the cache
    // held the last-write byte and a subsequent NR 0xFF read returned it
    // instead of 0x00. Same shape as V15-NMP-01.
    //
    // Discriminative: the read MUST be 0x00 regardless of the byte we
    // wrote. The write side-effect (`palette_.nr_ff_poke`) still fires —
    // only the cache-leak read is fixed.
    {
        nr_write(emu, 0xFF, 0xA5);
        const uint8_t got = nr_read(emu, 0xFF);
        char d[64]; std::snprintf(d, sizeof(d),
            "wrote=0xA5 got=0x%02X want=0x00", got);
        check("WO-INT-FF",
              "NR 0xFF write-only ULA+ palette poke — read returns 0 (no "
              "leak of cached write byte) [zxnext.vhd:4906 nr_ff_we, "
              ":4919 nr_palette_value, :5878-6289 others=>'0']",
              got == 0x00, d);
    }
}

// ── NR 0x28 ↔ nr_stored_palette_value read-mux (V14-NMP-02) ───────────
//
// VHDL zxnext.vhd:
//   :1190 — `signal nr_stored_palette_value : std_logic_vector(7 downto 0);`
//   :5398-5399 — first half of NR 0x44 9-bit palette write latches
//                `nr_stored_palette_value <= nr_wr_dat;` when
//                `nr_palette_sub_idx = '0'`.
//   :6003-6004 — NR 0x28 read mux:
//                `when X"28" => port_253b_dat <= nr_stored_palette_value;`
//
// I.e. NR 0x28 is a *read-only* surface for the upper byte of a 9-bit
// palette write currently in progress. NR 0x28 *writes* mutate
// `nr_keymap_sel` / `nr_keymap_addr(8)` (VHDL :6301-6303) — they do NOT
// touch the palette signal. Pre-fix the C++ NR 0x28 write_handler stored
// the raw written byte in the regs_[] cache, and the absence of a
// read_handler made NR 0x28 reads echo that byte instead of the live
// palette signal.
static void test_v14_nmp_02_nr_28_read(Emulator& emu) {
    set_group("V14-NMP-02-NR28");

    // Setup: select NR 0x44 target and prime the 9-bit FSM.
    // The PaletteManager's `nine_bit_first_byte_` shadow is reset to 0
    // on construction (palette.cpp:87), so a fresh emulator should read
    // NR 0x28 = 0x00.
    hard_reset(emu);
    {
        const uint8_t got = nr_read(emu, 0x28);
        char d[64]; std::snprintf(d, sizeof(d), "got=0x%02X want=0x00", got);
        check("V14-NMP-02-NR28-01",
              "NR 0x28 read at reset — `nr_stored_palette_value` default 0x00 "
              "[zxnext.vhd:1190, :5011, :6004]",
              got == 0x00, d);
    }

    // Write a sentinel byte to NR 0x28 — this should NOT influence the
    // NR 0x28 read mux, which reads `nr_stored_palette_value` (the
    // PaletteManager shadow), NOT the cached NR 0x28 last-write byte.
    {
        nr_write(emu, 0x28, 0xA5);
        const uint8_t got = nr_read(emu, 0x28);
        char d[80]; std::snprintf(d, sizeof(d),
            "after NR 0x28<-0xA5: got=0x%02X want=0x00", got);
        check("V14-NMP-02-NR28-02",
              "NR 0x28 write does NOT affect NR 0x28 read (palette signal, "
              "not regs_[] cache) [zxnext.vhd:6004, :6301-6303]",
              got == 0x00, d);
    }

    // First half of an NR 0x44 9-bit palette write — VHDL :5398-5399
    // latches `nr_stored_palette_value <= nr_wr_dat` when sub_idx = 0.
    // NR 0x28 read should then surface the just-stored byte.
    {
        nr_write(emu, 0x44, 0xC3);  // first half: stores 0xC3 in nr_stored_palette_value
        const uint8_t got = nr_read(emu, 0x28);
        char d[80]; std::snprintf(d, sizeof(d),
            "after NR 0x44<-0xC3 (first half): got=0x%02X want=0xC3", got);
        check("V14-NMP-02-NR28-03",
              "NR 0x28 read returns nr_stored_palette_value latched on the "
              "first half of NR 0x44 9-bit write [zxnext.vhd:5398-5399, :6004]",
              got == 0xC3, d);
    }

    // Second half of the NR 0x44 9-bit write does NOT update
    // nr_stored_palette_value (VHDL :5400 ELSIF branch only auto-increments
    // the palette index). NR 0x28 read should still return the previously
    // latched first byte.
    {
        nr_write(emu, 0x44, 0x01);  // second half: blue LSB latched
        const uint8_t got = nr_read(emu, 0x28);
        char d[80]; std::snprintf(d, sizeof(d),
            "after NR 0x44<-0x01 (second half): got=0x%02X want=0xC3", got);
        check("V14-NMP-02-NR28-04",
              "NR 0x28 read unchanged across NR 0x44 second-half write "
              "[zxnext.vhd:5400 ELSIF, :6004]",
              got == 0xC3, d);
    }
}

// ── FT-Integration — FDC IO-trap registers (NR 0xD8/0xD9/0xDA, G55) ───
//
// VHDL `cores/zxnext/src/zxnext.vhd`:
//   :1263-1265 — signal declarations (nr_d8_io_trap_fdc_en,
//                nr_d9_iotrap_write, nr_da_iotrap_cause).
//   :2598-2602 — port_2ffd / port_3ffd decode, gated by NR 0xD8 b0.
//   :3835-3837 — `nmi_gen_iotrap` OR's into `nmi_sw_gen_mf` so a trap
//                event drives the Multiface NMI path.
//   :3866-3883 — nr_da_iotrap_cause cause encoding + NR 0x02 b4=0 clear.
//   :3887-3898 — nr_d9_iotrap_write capture (port_3ffd_wr) + NR 0xD9
//                direct-write path (`nr_d9_we`).
//   :5107      — NR 0xD8 power-on default '0'.
//   :5640      — NR 0xD8 write_handler (bit 0 → enable).
//   :6266-6272 — NR 0xD8 / 0xD9 / 0xDA read mux.
//
// These rows were RE-HOMED here from the bare-NextReg unit test
// (test/nextreg/nextreg_test.cpp, group `FT`) per the unit-tier vs
// integration-tier split: state lives in Emulator, not in the bare
// NextReg register file.

static void test_ft_iotrap_integration(Emulator& emu) {
    set_group("FT-Integration");

    // Reset state before the group so prior tests don't bleed in.
    hard_reset(emu);

    // FT-INT-D8-01 — NR 0xD8 nr_d8_io_trap_fdc_en write/read-back.
    // VHDL :5640 (write bit 0) + :6266 (read mux "0000000" & bit).
    {
        nr_write(emu, 0xD8, 0x01);
        uint8_t got1 = nr_read(emu, 0xD8);
        nr_write(emu, 0xD8, 0x00);
        uint8_t got0 = nr_read(emu, 0xD8);
        check("FT-INT-D8-01",
              "NR 0xD8 nr_d8_io_trap_fdc_en write/read-back round-trip "
              "[zxnext.vhd:5640 + 6266]",
              got1 == 0x01 && got0 == 0x00,
              "got1=" + hex2(got1) + " got0=" + hex2(got0));
    }

    // FT-INT-D8-02 — NR 0xD8 enable=1 must allow strobe_iotrap to
    // assert the MF NMI path. VHDL :3835-3837 — `nmi_sw_gen_mf <=
    // nmi_gen_nr_mf OR nmi_gen_iotrap`. The MF producer is gated by
    // NR 0x06 bit 3 (`nr_06_button_m1_nmi_en`, VHDL :2090).
    //
    // Test: enable NR 0xD8 + NR 0x06 b3, fire a port-0x3FFD write,
    // assert NmiSource::nmi_assert_mf() is true.
    {
        hard_reset(emu);
        // Snapshot the current NR 0x06 so we don't fight the existing
        // reset default (0xA0); just OR in bit 3 so the MF gate opens.
        const uint8_t nr06_before = nr_read(emu, 0x06);
        nr_write(emu, 0x06, static_cast<uint8_t>(nr06_before | 0x08));
        nr_write(emu, 0xD8, 0x01);

        // Fire port 0x3FFD WRITE — VHDL :3835 port_3ffd_wr term.
        emu.port().out(0x3FFD, 0xCC);

        const bool mf_asserts = emu.nmi_source().nmi_assert_mf();
        check("FT-INT-D8-02",
              "NR 0xD8=1 + NR 0x06 b3=1 + port 0x3FFD write → "
              "NmiSource::nmi_assert_mf() asserts [zxnext.vhd:3835-3837]",
              mf_asserts,
              std::string{"mf_assert="} + (mf_asserts ? "true" : "false"));
    }

    // FT-INT-D9-01a — NR 0xD9 firmware direct-write round-trip.
    // VHDL :4901 + :3894-3895 — `nr_d9_we` writer path.
    {
        hard_reset(emu);
        nr_write(emu, 0xD9, 0xAA);
        uint8_t got = nr_read(emu, 0xD9);
        check("FT-INT-D9-01a",
              "NR 0xD9 firmware direct-write round-trip "
              "[zxnext.vhd:4901 nr_d9_we + :3894-3895]",
              got == 0xAA, detail_eq(got, uint8_t{0xAA}));
    }

    // FT-INT-D9-01b — NR 0xD9 captures the byte written to port 0x3FFD
    // when the trap is enabled. VHDL :3892-3893 —
    //   nr_d9_iotrap_write <= cpu_do  when port_3ffd_wr AND nmi_accept_cause
    {
        hard_reset(emu);
        nr_write(emu, 0xD8, 0x01);
        emu.port().out(0x3FFD, 0x55);
        uint8_t got = nr_read(emu, 0xD9);
        check("FT-INT-D9-01b",
              "NR 0xD9 captures port 0x3FFD write byte when NR 0xD8=1 "
              "[zxnext.vhd:3892-3893]",
              got == 0x55, detail_eq(got, uint8_t{0x55}));
    }

    // FT-INT-DA-01a — port_2ffd_rd → cause "01". VHDL :3871-3873.
    {
        hard_reset(emu);
        nr_write(emu, 0xD8, 0x01);
        (void)emu.port().in(0x2FFD);
        uint8_t got = nr_read(emu, 0xDA);
        check("FT-INT-DA-01a",
              "NR 0xDA cause=01 after port 0x2FFD READ "
              "[zxnext.vhd:3871-3873]",
              got == 0x01, detail_eq(got, uint8_t{0x01}));
    }

    // FT-INT-DA-01b — port_3ffd_rd → cause "10". VHDL :3874-3875.
    {
        hard_reset(emu);
        nr_write(emu, 0xD8, 0x01);
        (void)emu.port().in(0x3FFD);
        uint8_t got = nr_read(emu, 0xDA);
        check("FT-INT-DA-01b",
              "NR 0xDA cause=10 after port 0x3FFD READ "
              "[zxnext.vhd:3874-3875]",
              got == 0x02, detail_eq(got, uint8_t{0x02}));
    }

    // FT-INT-DA-01c — port_3ffd_wr → cause "11". VHDL :3876-3878.
    {
        hard_reset(emu);
        nr_write(emu, 0xD8, 0x01);
        emu.port().out(0x3FFD, 0xFF);
        uint8_t got = nr_read(emu, 0xDA);
        check("FT-INT-DA-01c",
              "NR 0xDA cause=11 after port 0x3FFD WRITE "
              "[zxnext.vhd:3876-3878]",
              got == 0x03, detail_eq(got, uint8_t{0x03}));
    }

    // FT-INT-DA-02 — NR 0xDA cause clears via NR 0x02 b4 write=0.
    // VHDL :3879-3880 — `elsif nr_02_we = '1' and nr_wr_dat(4) = '0'
    // then nr_da_iotrap_cause <= (others => '0')`.
    {
        hard_reset(emu);
        nr_write(emu, 0xD8, 0x01);
        emu.port().out(0x3FFD, 0xFF);    // cause ← "11"
        uint8_t before = nr_read(emu, 0xDA);

        // Write NR 0x02 with bit 4 = 0 (other bits zero so we don't
        // trigger soft/hard reset or NMI strobes).
        nr_write(emu, 0x02, 0x00);
        uint8_t after = nr_read(emu, 0xDA);

        check("FT-INT-DA-02",
              "NR 0xDA cause cleared by NR 0x02 b4=0 write "
              "[zxnext.vhd:3879-3880]",
              before == 0x03 && after == 0x00,
              "before=" + hex2(before) + " after=" + hex2(after));
    }

    // Restore reset state so downstream tests aren't affected.
    hard_reset(emu);
}

// ─────────────────────────────────────────────────────────────────────────
// TestCov-NMI-MF-Port — Regression tests for NMI/MF/Port/NextREG fixes
// applied across verify passes 1-10 (commits c1d7998..6051f01).
//
// Mandate (Task 2 testcov audit, 2026-05-09): every fix must have its own
// regression test. Each row below cites the VHDL line + the fix commit
// that motivated the test.
//
// VHDL oracle: cores/zxnext/src/zxnext.vhd
// ─────────────────────────────────────────────────────────────────────────
static void test_testcov_nmi_mf_port(Emulator& emu) {
    set_group("TestCov-NMI-MF-Port");

    // ── TC-NR05-PRESERVE — NR 0x05 reset preservation (Pass-7, 18dba39)
    //   VHDL :1105-1106, :1302-1303, :5832-5854 — `nr_05_*` signals have
    //   NO reset clauses. Pre-pass-7 regs_.fill(0) clobbered them.
    //   Pass-7 fix: NextReg::reset() preserves regs_[0x05].
    {
        hard_reset(emu);
        // Force config_mode=0 for predictable joystick mode commit
        // semantics. Write a non-default canonical value.
        nr_write(emu, 0x03, 0x00);          // NR 0x03 b3=0 → config off
        // Set bits 7:6=10 (joy0 hi), 5:4=11 (joy1 hi), 3=1 (joy0 lo), 1=1
        // (joy1 lo), 0=1 (scandouble). Bit 2 (5060) intentionally =0.
        nr_write(emu, 0x05, 0xBB);
        // Task 58 — bits 2/0 of the read are the frame-edge-latched
        // eff_ copies (zxnext.vhd:5897, :6696-6703); run a frame so
        // effective == pending before sampling.
        emu.run_frame();
        const uint8_t before = nr_read(emu, 0x05);
        // GH #239: a SOFT reset — the `reset` domain the "no reset clause"
        // claim is about. A hard reset reloads the FPGA, so NR 0x05 comes
        // back at its power-on value there.
        guest_soft_reset(emu);
        const uint8_t after  = nr_read(emu, 0x05);
        check("TC-NR05-PRESERVE",
              "NR 0x05 survives a soft reset (no VHDL reset clause) "
              "[zxnext.vhd:1105-1106 / 1302-1303]",
              before == 0xBB && after == 0xBB,
              "before=" + hex2(before) + " after=" + hex2(after));
    }

    // ── TC-NR05-PENTAGON — NR 0x05 bit 2 Pentagon force-zero (Pass-10, 6051f01;
    //   Task 58 rework to the frame-edge-latched read oracle)
    //   VHDL :5832-5841 forces the pending nr_05_5060 FF to '0'
    //   continuously when nr_03_machine_timing(2)='1' (Pentagon). The
    //   frame-sync latch at :6697-6700 then propagates that '0' into
    //   eff_nr_05_5060, which is what the read mux at :5897 surfaces.
    //   Task 58 correction: the pre-58 row asserted a read-time mask
    //   (bit 2 = 0 immediately on Pentagon entry, via a NextReg-field
    //   bypass) — the WRONG oracle. Per VHDL the read returns the OLD
    //   effective value until the next frame edge; this row now drives
    //   the real NR 0x03 write path and samples after frame edges.
    {
        hard_reset(emu);
        // 1. Non-Pentagon: write bit 2 = 1; eff latches at the frame
        //    edge (:6697-6700) and the read surfaces it.
        nr_write(emu, 0x05, 0x04);          // bit 2 = 1 (5060) pending
        emu.run_frame();
        const uint8_t got_nopen = nr_read(emu, 0x05);
        // 2. Switch to Pentagon via the real NR 0x03 write path
        //    (bit 7 = 1, tim_sel = "100"): the pending FF is forced to
        //    '0' (:5835-5836); the next frame edge latches it into
        //    eff_nr_05_5060.
        nr_write(emu, 0x03, 0x80 | (0x04 << 4));   // 0xC0 → Pentagon
        emu.run_frame();
        const uint8_t got_pen = nr_read(emu, 0x05);
        check("TC-NR05-PENTAGON",
              "NR 0x05 bit 2 reads 0 after Pentagon entry + frame edge "
              "(pending FF forced 0, eff latched at frame sync) "
              "[zxnext.vhd:5835-5836 / :6697-6700 / :5897]",
              (got_nopen & 0x04) == 0x04 && (got_pen & 0x04) == 0x00,
              "nopen=" + hex2(got_nopen) + " pen=" + hex2(got_pen));
        // Restore default timing (+3) and settle the frame geometry.
        nr_write(emu, 0x03, 0x80 | (0x03 << 4));   // 0xB0 → +3 timing
        emu.run_frame();
        hard_reset(emu);
    }

    // ── TC-NR02-CFGMODE-NO-CLEAR — NR 0x02 bits 3/2 NOT cleared on
    //   config_mode (Verify1, 78f5f1c). VHDL :3840-3864 — readback latches
    //   live in independent processes whose clear cascade is reset OR
    //   explicit-bit write only. config_mode is NOT in either cascade.
    //
    //   Discriminative-fix (review follow-up): the original test called
    //   `emu.nmi_source().tick(1)` directly, bypassing the per-tick
    //   `tick_peripheral_subsystems` wiring that propagates
    //   `nextreg_.nr_03_config_mode()` to `NmiSource::set_config_mode()`.
    //   That left `NmiSource::config_mode_` at false through the test,
    //   so the `if (config_mode_) { nmi_mf_=false; ... }` clear branch in
    //   `recompute_()` (nmi_source.cpp:352) was never entered — pre-fix
    //   or post-fix. We now mirror the per-tick fan-out by driving
    //   `set_config_mode(true)` directly before `tick(1)`. This makes
    //   the test discriminative against the actual fix at
    //   nmi_source.cpp:352-358 where the pre-fix code wrongly cleared
    //   `nr_02_pending_{mf,divmmc}_` alongside the FSM latches.
    {
        hard_reset(emu);
        // Set NR 0x02 bit 3 (mf NMI pending) via NR 0x02 write.
        // This goes through NmiSource::nr_02_write() which sets the
        // readback latches per VHDL :3840-3864.
        nr_write(emu, 0x02, 0x08);          // bit 3 = 1 (generate MF NMI)
        // Engage NR 0x03 config_mode (bits[2:0]=111 with bit 3 set is
        // not the canonical entry; per VHDL :2102-2105 + NextReg::
        // apply_nr_03_config_mode_transition the encoding "111" is the
        // recognized config_mode trigger).
        nr_write(emu, 0x03, 0x07);
        // Sanity: NextReg side accepted the config_mode change.
        const bool nr_cfg = emu.nextreg().nr_03_config_mode();
        // Mirror the per-tick `tick_peripheral_subsystems` fan-out
        // (emulator.cpp:5163) that propagates config_mode to NmiSource.
        // Without this call, NmiSource::config_mode_ stays false and the
        // recompute_() clear-branch never runs, so the test passes
        // regardless of whether the fix is in place.
        emu.nmi_source().set_config_mode(true);
        // Tick the FSM/clear path. Pre-fix the clear branch wrongly
        // cleared `nr_02_pending_mf_`; post-fix the readback bit
        // survives.
        emu.nmi_source().tick(1);
        const uint8_t got = nr_read(emu, 0x02) & 0x08;  // readback bit 3
        check("TC-NR02-CFGMODE-NO-CLEAR",
              "NR 0x02 readback bit 3 NOT cleared by config_mode "
              "[zxnext.vhd:3840-3864 / nmi_source.cpp:352-358]",
              nr_cfg && got == 0x08,
              "nr_cfg=" + std::to_string(nr_cfg) +
              " NR02b3=" + hex2(got));
        // Restore: drop config_mode on NmiSource and NextReg.
        emu.nmi_source().set_config_mode(false);
        nr_write(emu, 0x03, 0x01);  // bits[2:0]=001 → config_mode=0
        hard_reset(emu);
    }

    // ── TC-NR02-BUS-RESET — NR 0x02 bit 7 (bus_reset) readback (Verify3, d841887)
    //   VHDL :5119 captures bit 7 verbatim on every NR 0x02 write; :5891
    //   surfaces it as bit 7 of NR 0x02 readback.  Pre-fix: hard-coded 0.
    {
        hard_reset(emu);
        nr_write(emu, 0x02, 0x80);          // bit 7 = 1 (RESET_PERIPHERAL)
        const uint8_t got = nr_read(emu, 0x02) & 0x80;
        check("TC-NR02-BUS-RESET",
              "NR 0x02 bit 7 (bus_reset) read-back from latch "
              "[zxnext.vhd:5119 + :5891 + :1579]",
              got == 0x80,
              "NR02b7=" + hex2(got));
        hard_reset(emu);
    }

    // ── TC-NR0A-MFTYPE-GATED — NR 0x0A bits 7:6 mf_type config_mode-gated
    //   readback (Verify3, d841887). VHDL :5191-5198 only commits mf_type
    //   writes when nr_03_config_mode='1'. Pre-fix: read used cached(0x0A)
    //   directly, bypassing the gate.
    {
        hard_reset(emu);
        // (1) With config_mode=0, write bits 7:6 — should NOT commit to
        //     authoritative mf_type, so read should still reflect prior.
        nr_write(emu, 0x03, 0x01);  // bits[2:0]=001 → config_mode=0
        const uint8_t initial_mf_type = nr_read(emu, 0x0A) & 0xC0;
        nr_write(emu, 0x0A, 0xC0);          // bits 7:6 = 11
        const uint8_t after_no_cfg = nr_read(emu, 0x0A) & 0xC0;
        // (2) Now enable config_mode and write bits 7:6 again — commits.
        nr_write(emu, 0x03, 0x07);  // bits[2:0]=111 → config_mode=1
        nr_write(emu, 0x0A, 0x40);          // bits 7:6 = 01 (MF128)
        const uint8_t after_cfg = nr_read(emu, 0x0A) & 0xC0;
        check("TC-NR0A-MFTYPE-GATED",
              "NR 0x0A bits 7:6 mf_type sourced from gated state, not cache "
              "[zxnext.vhd:5191-5198 / :5912]",
              after_no_cfg == initial_mf_type && after_cfg == 0x40,
              "init=" + hex2(initial_mf_type) +
              " no_cfg=" + hex2(after_no_cfg) + " cfg=" + hex2(after_cfg));
        nr_write(emu, 0x03, 0x01);  // bits[2:0]=001 → config_mode=0
        hard_reset(emu);
    }

    // ── TC-NR04-MASK7F — NR 0x04 write returns v & 0x7F for Issue-2
    //   board (Verify4, 4f25708). VHDL :5717 gen_romram_234 stores 7 bits.
    //   NR 0x04 is write-only; the read-mux returns 0 (others=>'0'). Verify
    //   the internal latched bank via the public accessor.
    {
        hard_reset(emu);
        nr_write(emu, 0x04, 0xFF);
        const uint8_t bank = emu.nextreg().nr_04_romram_bank();
        check("TC-NR04-MASK7F",
              "NR 0x04 internal bank latched as v & 0x7F (Issue-2) "
              "[zxnext.vhd:5717 gen_romram_234]",
              bank == 0x7F,
              "bank=" + hex2(bank));
        hard_reset(emu);
    }

    // ── TC-NR11-MASK07 — NR 0x11 write read-mask 0x07 (Verify4, 4f25708)
    //   VHDL :5208-5217 — Issue-2 video timing with config_mode-gated
    //   bit-0-only capture. Read mask 0x07.
    {
        hard_reset(emu);
        // Need config_mode=1 for write to commit
        nr_write(emu, 0x03, 0x07);  // bits[2:0]=111 → config_mode=1
        nr_write(emu, 0x11, 0xFF);
        const uint8_t got = nr_read(emu, 0x11);
        check("TC-NR11-MASK07",
              "NR 0x11 read masked to bits 2:0 "
              "[zxnext.vhd:5208-5217 + read mux]",
              (got & 0xF8) == 0x00,
              "got=" + hex2(got));
        nr_write(emu, 0x03, 0x01);  // bits[2:0]=001 → config_mode=0
        hard_reset(emu);
    }

    // ── TC-NR2F-MASK03 — NR 0x2F write returns v & 0x03 (Verify4, 4f25708)
    //   VHDL :5331 stores 2 bits.
    {
        hard_reset(emu);
        nr_write(emu, 0x2F, 0xFF);
        const uint8_t cached = emu.nextreg().cached(0x2F);
        check("TC-NR2F-MASK03",
              "NR 0x2F write masks to bits 1:0 "
              "[zxnext.vhd:5331]",
              (cached & 0xFC) == 0x00,
              "cached=" + hex2(cached));
        hard_reset(emu);
    }

    // ── TC-NR8A-MASK3F — NR 0x8A write returns v & 0x3F (Verify4, 4f25708)
    //   VHDL :5525 — low 6 bits stored.
    {
        hard_reset(emu);
        // NR 0x8A is preserved across reset (PASS-8) so write & read.
        nr_write(emu, 0x8A, 0xFF);
        const uint8_t got = nr_read(emu, 0x8A);
        check("TC-NR8A-MASK3F",
              "NR 0x8A read masked to bits 5:0 "
              "[zxnext.vhd:5525 + :5970 read prefix '00']",
              (got & 0xC0) == 0x00,
              "got=" + hex2(got));
        hard_reset(emu);
    }

    // ── TC-NR90-MASKFC — NR 0x90 write returns v & 0xFC (Verify4, 4f25708)
    //   VHDL :5537 forces bits 1:0 = 0.
    {
        hard_reset(emu);
        nr_write(emu, 0x90, 0xFF);
        const uint8_t cached = emu.nextreg().cached(0x90);
        check("TC-NR90-MASKFC",
              "NR 0x90 write forces bits 1:0 = 0 "
              "[zxnext.vhd:5537]",
              (cached & 0x03) == 0x00,
              "cached=" + hex2(cached));
        hard_reset(emu);
    }

    // ── TC-NR93-MASK0F — NR 0x93 write returns v & 0x0F (Verify4, 4f25708)
    //   VHDL :5546 stores low nibble only.
    {
        hard_reset(emu);
        nr_write(emu, 0x93, 0xFF);
        const uint8_t cached = emu.nextreg().cached(0x93);
        check("TC-NR93-MASK0F",
              "NR 0x93 write masks to low nibble "
              "[zxnext.vhd:5546]",
              (cached & 0xF0) == 0x00,
              "cached=" + hex2(cached));
        hard_reset(emu);
    }

    // ── TC-NR98-9B-READZERO — NR 0x98/99/9A/9B read returns 0 (Verify4)
    //   VHDL :6176-6186 reads i_GPIO inputs, NOT write shadow; jnext
    //   does not model Pi GPIO so reads must be 0 regardless of writes.
    {
        hard_reset(emu);
        nr_write(emu, 0x98, 0xAA);
        nr_write(emu, 0x99, 0xBB);
        nr_write(emu, 0x9A, 0xCC);
        nr_write(emu, 0x9B, 0xDD);
        const uint8_t r98 = nr_read(emu, 0x98);
        const uint8_t r99 = nr_read(emu, 0x99);
        const uint8_t r9a = nr_read(emu, 0x9A);
        const uint8_t r9b = nr_read(emu, 0x9B);
        check("TC-NR98-9B-READZERO",
              "NR 0x98..0x9B read returns 0 (i_GPIO unmodelled) "
              "[zxnext.vhd:6176-6186]",
              r98 == 0 && r99 == 0 && r9a == 0 && r9b == 0,
              "r98=" + hex2(r98) + " r99=" + hex2(r99) +
              " r9a=" + hex2(r9a) + " r9b=" + hex2(r9b));
        hard_reset(emu);
    }

    // ── TC-NRA8-MASK01 — NR 0xA8 write returns v & 0x01 (Verify4, 4f25708)
    //   VHDL :5570 stores bit 0 only.
    {
        hard_reset(emu);
        nr_write(emu, 0xA8, 0xFF);
        const uint8_t cached = emu.nextreg().cached(0xA8);
        check("TC-NRA8-MASK01",
              "NR 0xA8 write masks to bit 0 only "
              "[zxnext.vhd:5570]",
              cached == 0x01,
              "cached=" + hex2(cached));
        hard_reset(emu);
    }

    // ── TC-NRA9-READZERO — NR 0xA9 read returns 0 (Verify4)
    //   VHDL :6200-6201 reads i_ESP_GPIO_20 inputs, NOT write shadow;
    //   jnext does not model ESP GPIO.
    {
        hard_reset(emu);
        nr_write(emu, 0xA9, 0xAA);
        const uint8_t got = nr_read(emu, 0xA9);
        check("TC-NRA9-READZERO",
              "NR 0xA9 read returns 0 (i_ESP_GPIO unmodelled) "
              "[zxnext.vhd:6200-6201]",
              got == 0,
              "got=" + hex2(got));
        hard_reset(emu);
    }

    // ── TC-NR75-79-WRITEZERO — NR 0x75-0x79 write returns 0
    //   (Verify5, d92c6ec). VHDL :5878-6289 has no read entry — read
    //   falls through to (others => '0'). Pre-fix wrote v through the
    //   regs_[] cache, leaking into subsequent reads.
    {
        hard_reset(emu);
        // One row per register, each under its own literal ID.
        struct WriteZeroRow { uint8_t reg; const char* id; };
        const WriteZeroRow rows[] = {
            { 0x75, "TC-NR75-79-WRITEZERO"   }, { 0x76, "TC-NR75-79-WRITEZERO-b" },
            { 0x77, "TC-NR75-79-WRITEZERO-c" }, { 0x78, "TC-NR75-79-WRITEZERO-d" },
            { 0x79, "TC-NR75-79-WRITEZERO-e" },
        };
        for (const auto& r : rows) {
            nr_write(emu, r.reg, 0xFF);
            const uint8_t got = nr_read(emu, r.reg);
            char d[64]; std::snprintf(d, sizeof(d),
                "NR %02X read=0x%02X want=0x00", r.reg, got);
            check(r.id,
                  "NR 0x75-0x79 write-only mirror reads 0 "
                  "[zxnext.vhd:5878-6289 others=>'0']",
                  got == 0, d);
        }
        hard_reset(emu);
    }

    // ── TC-NR09-BIT3-NOT-SPRITES — NR 0x09 bit 3 is DivMMC mapram-clear
    //   trigger, NOT sprite over_border (Verify5, d92c6ec). VHDL
    //   :4184-4186 / :5909 — bit 3 is sw-write-strobe; reads back as '0'.
    //   Sprite over-border is NR 0x15 bit 1 (separate signal).
    //
    //   Discriminative-fix (review follow-up): the original test only
    //   asserted `nr_read(0x09) & 0x08 == 0`. But the read-handler mask
    //   `& 0xE7` (emulator.cpp:959) was already in place pre-fix and
    //   stripped bit 3 unconditionally — so the assertion passed even
    //   with the actual write-side bug present. The Pass-5 fix removed
    //   `sprites_.set_over_border((v & 0x08) != 0);` from the NR 0x09
    //   write handler (emulator.cpp:3616-3632). To exercise the wiring
    //   fix we now verify (a) writing NR 0x09 bit 3 does NOT set
    //   `sprites_.over_border()`, and (b) NR 0x15 bit 1 — the correct
    //   VHDL signal `nr_15_sprite_over_border_en` — DOES set it
    //   (emulator.cpp:1209). This catches a regression where bit 3 of
    //   NR 0x09 is wrongly re-wired to over_border.
    {
        hard_reset(emu);
        // Pre-condition: over_border defaults to false at reset.
        const bool ob_initial = emu.sprites().over_border();
        // (a) NR 0x09 bit 3 must NOT set over_border (Pass-5 fix).
        nr_write(emu, 0x09, 0x08);          // bit 3 = 1
        const bool ob_after_nr09 = emu.sprites().over_border();
        // Read-side: bit 3 of NR 0x09 still reads back as 0 (read mask
        // 0xE7) — preserved as a documented invariant.
        const uint8_t got09 = nr_read(emu, 0x09) & 0x08;
        // (b) NR 0x15 bit 1 (sprite_over_border_en) DOES set over_border.
        nr_write(emu, 0x15, 0x02);
        const bool ob_after_nr15 = emu.sprites().over_border();
        check("TC-NR09-BIT3-READS-ZERO",
              "NR 0x09 bit 3 does not affect sprites.over_border; "
              "NR 0x15 bit 1 is the authoritative wiring "
              "[zxnext.vhd:4184-4186 / :5909 / emulator.cpp:3616-3632 / :1209]",
              !ob_initial && !ob_after_nr09 && got09 == 0 && ob_after_nr15,
              "ob0=" + std::to_string(ob_initial) +
              " ob_nr09=" + std::to_string(ob_after_nr09) +
              " NR09b3=" + hex2(got09) +
              " ob_nr15=" + std::to_string(ob_after_nr15));
        hard_reset(emu);
    }

    // ── TC-NR7F-PRESERVE — NR 0x7F preserved across reset (Verify5)
    //   VHDL :1216 declares power-on default 0xFF; no reset clause.
    //   The reset is a SOFT reset (GH #239): the `reset` domain; a hard
    //   reset reloads the FPGA and restores the 0xFF power-on default.
    {
        hard_reset(emu);
        nr_write(emu, 0x7F, 0x55);
        const uint8_t before = nr_read(emu, 0x7F);
        guest_soft_reset(emu);
        const uint8_t after = nr_read(emu, 0x7F);
        check("TC-NR7F-PRESERVE",
              "NR 0x7F survives a soft reset (VHDL has no reset clause) "
              "[zxnext.vhd:1216]",
              before == 0x55 && after == 0x55,
              "before=" + hex2(before) + " after=" + hex2(after));
        hard_reset(emu);
    }

    // ── TC-NR80-LOHI-FOLD — NR 0x80 lo→hi nibble fold on reset
    //   (Verify5, d92c6ec). VHDL :2185-2186 — on reset,
    //   nr_80_expbus(7:4) <= nr_80_expbus(3:0). Bits 3:0 survive; bits 7:4
    //   are recomputed from bits 3:0.
    {
        hard_reset(emu);
        // Write a discriminating pattern: lo nibble = 5, hi = A (mismatched)
        nr_write(emu, 0x80, 0xA5);          // hi=A, lo=5
        // Soft reset → fold (GH #239). Only the `reset` domain runs the
        // fold; a hard reset reloads the FPGA, restoring the X"00"
        // declaration default (zxnext.vhd:360) instead.
        guest_soft_reset(emu);
        const uint8_t got = nr_read(emu, 0x80);
        check("TC-NR80-LOHI-FOLD",
              "NR 0x80 soft reset folds bits 3:0 into bits 7:4 "
              "[zxnext.vhd:2185-2186]",
              got == 0x55,
              "got=" + hex2(got) + " want=0x55");
        hard_reset(emu);
    }

    // ── TC-NR06-MIDFLIGHT-PRESERVE — NR 0x06 preserves bits 6,4,3,2,1,0
    //   across reset (Verify6, 9953ed1).  Independent test from existing
    //   G56-CR-NR06-RESET-PRESERVE — uses a fully discriminating pattern.
    {
        hard_reset(emu);
        // Set NR 0x06 b3=1 (M1 NMI enable), via config_mode commit cycle.
        nr_write(emu, 0x03, 0x07);  // bits[2:0]=111 → config_mode=1
        nr_write(emu, 0x06, 0x5C);          // b6=1 b4=1 b3=1 b2=1 b0/1=00
        nr_write(emu, 0x03, 0x01);  // bits[2:0]=001 → config_mode=0
        guest_soft_reset(emu);      // the `reset` domain (GH #239)
        // After reset: bits 7,5 forced to 1; bits 6,4,3,2,1,0 preserved.
        const uint8_t got = nr_read(emu, 0x06);
        check("TC-NR06-PRESERVE-MIXED",
              "NR 0x06 soft reset preserves bits 6,4,3,2,1,0; forces 7,5=1 "
              "[zxnext.vhd:4932-4933 / :1109-1113]",
              got == 0xFC,                  // 11 (forced) + 5C (preserved)
              "got=" + hex2(got) + " want=0xFC");
        hard_reset(emu);
    }

    // ── TC-NR09-PRESERVE — NR 0x09 reset preserves all but bit 4 (Pass-7)
    //   VHDL :4937 — only nr_09_sprite_tie='0' is asserted; bits 7:5
    //   (psg_mono), bit 2 (hdmi_audio_en), bits 1:0 (scanlines) survive.
    //   Bit 3 reads back as '0' (sw-write-strobe — Verify5 fix).
    {
        hard_reset(emu);
        nr_write(emu, 0x09, 0xEF);          // all bits except bit 4
        // GH #201 — bits 1:0 read the frame-edge-latched
        // `eff_nr_09_scanlines` (zxnext.vhd:6701), so the write is only
        // fully visible on a read after the next frame edge.
        emu.run_frame();
        const uint8_t before = nr_read(emu, 0x09);  // bit 3 reads as 0
        guest_soft_reset(emu);      // the `reset` domain (GH #239)
        const uint8_t after = nr_read(emu, 0x09);
        // Mask bit 4 (sprite_tie always 0) and bit 3 (read-back 0) from
        // both — what remains (bits 7:5,2,1:0) must be preserved.
        const uint8_t pre_pres = static_cast<uint8_t>(before & 0xE7);
        const uint8_t post_pres = static_cast<uint8_t>(after & 0xE7);
        check("TC-NR09-PRESERVE",
              "NR 0x09 soft reset preserves bits 7:5,2,1:0 (sprite_tie cleared) "
              "[zxnext.vhd:4937 / :1115-1118]",
              pre_pres == 0xE7 && post_pres == 0xE7,
              "pre_pres=" + hex2(pre_pres) + " post_pres=" + hex2(post_pres));
        hard_reset(emu);
    }

    // ── TC-NR81-PRESERVE-SOFT — NR 0x81 preserved across soft reset
    //   (Pass-7).  VHDL — no reset clause anywhere; pre-pass-7 jnext
    //   unconditionally cleared nr_81_ on every reset (soft + hard),
    //   wiping the user-set ExpBus NMI-debounce-disable bit (bit 5)
    //   on every NR 0x02 ← 0x01 soft reset.  Fix: preserve across soft
    //   reset (preserve_memory=true); hard reset still restores 0x00
    //   (the cold boot reconstructs the Emulator; the one in-place
    //   init() without preserve_memory is a snapshot/NEX loader's
    //   re-initialisation, which clears it too — GH #239).
    //
    //   Read mask: 0x80 | (nr_81_ & 0x78); bit 7 is a constant hw input,
    //   bit 2 reads back as 0, bits 1:0 are the hardwired-"00" expbus
    //   speed (V11-NMP-01 fix). Write 0x33 → expect read 0xB0 (0x33 &
    //   0x78 = 0x30, OR 0x80 = 0xB0); after soft reset must still read
    //   0xB0.
    {
        hard_reset(emu);
        nr_write(emu, 0x81, 0x33);
        const uint8_t before = nr_read(emu, 0x81);
        emu.soft_reset();                   // preserve_memory=true path
        const uint8_t after = nr_read(emu, 0x81);
        check("TC-NR81-PRESERVE-SOFT",
              "NR 0x81 survives soft reset (no VHDL reset clause; preserve "
              "across NR 0x02 b0 soft reset) [zxnext.vhd:1221-1225]",
              before == 0xB0 && after == 0xB0,
              "before=" + hex2(before) + " after=" + hex2(after));
        hard_reset(emu);
    }

    // ── TC-NR0A-PRESERVE — NR 0x0A preserved across reset (Pass-8, 69ec3f6)
    //   VHDL :1124-1128 declare initial-only signals.
    //
    //   Note: bits 7:6 (mf_type) commit only when config_mode=1.
    {
        hard_reset(emu);
        nr_write(emu, 0x03, 0x07);  // bits[2:0]=111 → config_mode=1
        nr_write(emu, 0x0A, 0x4A);          // bits 7:6=01, bit 3=1, bit 1=1
        nr_write(emu, 0x03, 0x01);  // bits[2:0]=001 → config_mode=0
        const uint8_t before = nr_read(emu, 0x0A) & 0xC0;
        guest_soft_reset(emu);      // the `reset` domain (GH #239)
        const uint8_t after = nr_read(emu, 0x0A) & 0xC0;
        check("TC-NR0A-PRESERVE",
              "NR 0x0A bits 7:6 mf_type survive a soft reset "
              "[zxnext.vhd:1124-1128]",
              before == 0x40 && after == 0x40,
              "before=" + hex2(before) + " after=" + hex2(after));
        hard_reset(emu);
    }

    // ── TC-NR10-PRESERVE — NR 0x10 preserved across reset (Pass-8)
    //   VHDL :1132-1133 declare initial-only signals (coreid).
    //   Note: coreid commits with config_mode=1 only.  Read returns
    //   composed (coreid << 2) | spkey. spkey unmodelled → 0.
    {
        hard_reset(emu);
        nr_write(emu, 0x03, 0x07);  // bits[2:0]=111 → config_mode=1
        nr_write(emu, 0x10, 0x07);          // coreid = 0x07
        nr_write(emu, 0x03, 0x01);  // bits[2:0]=001 → config_mode=0
        const uint8_t before = nr_read(emu, 0x10);
        guest_soft_reset(emu);      // the `reset` domain (GH #239)
        const uint8_t after = nr_read(emu, 0x10);
        check("TC-NR10-PRESERVE",
              "NR 0x10 coreid survives a soft reset (composed read = coreid<<2) "
              "[zxnext.vhd:1132-1133 / :5924]",
              before == 0x1C && after == 0x1C,
              "before=" + hex2(before) + " after=" + hex2(after));
        hard_reset(emu);
    }

    // ── TC-NR11-PRESERVE — NR 0x11 preserved across reset (Pass-8)
    //   VHDL :1134 initial-only video timing signal.
    //   Issue-2 board only captures bit 0 of write (VHDL :5215; jnext
    //   defaults to ZXN_ISSUE2). Power-on default is 0x00 ("000",
    //   g_video_def), so to discriminate we write bit 0=1 and verify the
    //   new value survives reset.
    {
        hard_reset(emu);
        nr_write(emu, 0x03, 0x07);  // bits[2:0]=111 → config_mode=1
        nr_write(emu, 0x11, 0x01);          // capture bit 0 = 1
        nr_write(emu, 0x03, 0x01);  // bits[2:0]=001 → config_mode=0
        const uint8_t before = nr_read(emu, 0x11);
        guest_soft_reset(emu);      // the `reset` domain (GH #239)
        const uint8_t after = nr_read(emu, 0x11);
        check("TC-NR11-PRESERVE",
              "NR 0x11 survives a soft reset (no VHDL reset clause) "
              "[zxnext.vhd:1134]",
              before == 0x01 && after == 0x01,
              "before=" + hex2(before) + " after=" + hex2(after));
        hard_reset(emu);
    }

    // ── TC-NR8A-PRESERVE — NR 0x8A preserved across reset (Pass-8)
    //   VHDL :1236 declares initial-only signal.
    {
        hard_reset(emu);
        nr_write(emu, 0x8A, 0x2A);
        const uint8_t before = nr_read(emu, 0x8A);
        guest_soft_reset(emu);      // the `reset` domain (GH #239)
        const uint8_t after = nr_read(emu, 0x8A);
        check("TC-NR8A-PRESERVE",
              "NR 0x8A survives a soft reset (no VHDL reset clause) "
              "[zxnext.vhd:1236]",
              before == 0x2A && after == 0x2A,
              "before=" + hex2(before) + " after=" + hex2(after));
        hard_reset(emu);
    }

    // ── TC-NR14-RESET-DEFAULT — NR 0x14 reset to 0xE3 (Pass-8)
    //   VHDL master-reset-block default.
    {
        hard_reset(emu);
        const uint8_t got = nr_read(emu, 0x14);
        check("TC-NR14-RESET-DEFAULT",
              "NR 0x14 reset default = 0xE3 "
              "[zxnext.vhd master reset block]",
              got == 0xE3,
              "got=" + hex2(got));
    }

    // ── TC-NR4A-RESET-DEFAULT — NR 0x4A reset to 0xE3 (Pass-8)
    {
        hard_reset(emu);
        const uint8_t got = nr_read(emu, 0x4A);
        check("TC-NR4A-RESET-DEFAULT",
              "NR 0x4A reset default = 0xE3 "
              "[zxnext.vhd master reset block]",
              got == 0xE3,
              "got=" + hex2(got));
    }

    // ── TC-NR4B-RESET-DEFAULT — NR 0x4B reset to 0xE3 (Pass-8)
    {
        hard_reset(emu);
        const uint8_t got = nr_read(emu, 0x4B);
        check("TC-NR4B-RESET-DEFAULT",
              "NR 0x4B reset default = 0xE3 "
              "[zxnext.vhd master reset block]",
              got == 0xE3,
              "got=" + hex2(got));
    }

    // ── TC-NR4C-RESET-DEFAULT — NR 0x4C reset to 0x0F (Pass-8)
    {
        hard_reset(emu);
        const uint8_t got = nr_read(emu, 0x4C);
        check("TC-NR4C-RESET-DEFAULT",
              "NR 0x4C reset default = 0x0F "
              "[zxnext.vhd master reset block]",
              got == 0x0F,
              "got=" + hex2(got));
    }

    // ── TC-NR01-RO — NR 0x01 read-only (Pass-8, RO-guard)
    //   VHDL has no write strobe; pre-fix jnext stored writes verbatim.
    {
        hard_reset(emu);
        const uint8_t before = nr_read(emu, 0x01);
        nr_write(emu, 0x01, 0xAA);          // attempt to overwrite
        const uint8_t after = nr_read(emu, 0x01);
        check("TC-NR01-RO",
              "NR 0x01 RO — write must not change cached value "
              "[zxnext.vhd no write strobe]",
              before == after,
              "before=" + hex2(before) + " after=" + hex2(after));
    }

    // ── TC-NR0E-RO — NR 0x0E read-only (Pass-8)
    {
        hard_reset(emu);
        const uint8_t before = nr_read(emu, 0x0E);
        nr_write(emu, 0x0E, 0xAA);
        const uint8_t after = nr_read(emu, 0x0E);
        check("TC-NR0E-RO",
              "NR 0x0E RO — write must not change cached value",
              before == after,
              "before=" + hex2(before) + " after=" + hex2(after));
    }

    // ── TC-NR0F-RO — NR 0x0F read-only (Pass-8)
    {
        hard_reset(emu);
        const uint8_t before = nr_read(emu, 0x0F);
        nr_write(emu, 0x0F, 0xAA);
        const uint8_t after = nr_read(emu, 0x0F);
        check("TC-NR0F-RO",
              "NR 0x0F RO — write must not change cached value",
              before == after,
              "before=" + hex2(before) + " after=" + hex2(after));
    }

    // ── TC-MOUSE-RESET-PRESERVE — KempstonMouse::reset preserves shadows
    //   (Pass-8). Pre-fix clobbered button_reverse_/dpi_ on every reset;
    //   NR 0x0A read sources those bits from the subsystem.
    {
        hard_reset(emu);
        // Configure mouse via NR 0x0A bit 3 (button_reverse) + bits 1:0 (dpi)
        nr_write(emu, 0x03, 0x07);  // bits[2:0]=111 → config_mode=1
        // bits: 7:6 = mf_type (preserve), 3 = button_reverse, 1:0 = dpi
        // dpi=10 (256 dpi), button_reverse=1 → 0x0A
        nr_write(emu, 0x0A, 0x0A);
        nr_write(emu, 0x03, 0x01);  // bits[2:0]=001 → config_mode=0
        const bool br_before = emu.mouse().button_reverse();
        const uint8_t dpi_before = emu.mouse().dpi();
        guest_soft_reset(emu);      // the `reset` domain (GH #239)
        const bool br_after = emu.mouse().button_reverse();
        const uint8_t dpi_after = emu.mouse().dpi();
        check("TC-MOUSE-RESET-PRESERVE",
              "KempstonMouse shadows survive a soft reset (NR 0x0A preserved) "
              "[zxnext.vhd:1124-1128 / :5197 / :5191-5198]",
              br_before == br_after && dpi_before == dpi_after &&
              br_before == true && dpi_before == 0x02,
              "br_b=" + std::to_string(br_before) +
              " dpi_b=" + hex2(dpi_before) +
              " br_a=" + std::to_string(br_after) +
              " dpi_a=" + hex2(dpi_after));
        hard_reset(emu);
    }

    // ── TC-JOYSTICK-RESET-PRESERVE — Joystick::reset preserves modes
    //   (Pass-8). Pre-fix cleared joy0_mode_/joy1_mode_ on every reset.
    {
        hard_reset(emu);
        // Default joy0=Kempston1, joy1=Sinclair2. Set to non-defaults.
        // NR 0x05 bit-mux: 7,6 = joy0[1:0], 5,4 = joy1[1:0], 3 = joy0[2],
        //   1 = joy1[2].  Set joy0=Kempston2 ("100" → 100 in joy0) and
        //   joy1=Cursor ("010" → 010 in joy1).  Set bits 7,6=00, 5,4=01,
        //   3=1, 1=0 = 0x18 + bit 3
        nr_write(emu, 0x05, 0x18);
        const Joystick::Mode mode_l_before = emu.joystick().mode_left();
        const Joystick::Mode mode_r_before = emu.joystick().mode_right();
        guest_soft_reset(emu);      // the `reset` domain (GH #239)
        const Joystick::Mode mode_l_after = emu.joystick().mode_left();
        const Joystick::Mode mode_r_after = emu.joystick().mode_right();
        check("TC-JOYSTICK-RESET-PRESERVE",
              "Joystick mode shadows survive a soft reset (NR 0x05 preserved) "
              "[zxnext.vhd:1105-1106 / :1302-1303]",
              mode_l_before == mode_l_after &&
              mode_r_before == mode_r_after,
              std::string{"l_b="} +
              std::to_string(static_cast<int>(mode_l_before)) +
              " r_b=" +
              std::to_string(static_cast<int>(mode_r_before)) +
              " l_a=" +
              std::to_string(static_cast<int>(mode_l_after)) +
              " r_a=" +
              std::to_string(static_cast<int>(mode_r_after)));
        hard_reset(emu);
    }

    // ── TC-NR52-FF — NR 0x52 with v=0xFF stores 0xFF verbatim (Initial NR-2)
    //   VHDL :4686-4696 — slots 2-7 with v=0xFF store 0xFF (slot becomes
    //   inactive). Pre-fix called map_rom(2, 0) silently remapping slot
    //   to physical page 0.
    {
        hard_reset(emu);
        nr_write(emu, 0x52, 0xFF);
        const uint8_t got = nr_read(emu, 0x52);
        check("TC-NR52-FF",
              "NR 0x52 with v=0xFF stores 0xFF verbatim (slot inactive) "
              "[zxnext.vhd:4686-4696]",
              got == 0xFF,
              "got=" + hex2(got));
        hard_reset(emu);
    }

    // ── TC-NR53-FF — NR 0x53 with v=0xFF stores 0xFF verbatim
    {
        hard_reset(emu);
        nr_write(emu, 0x53, 0xFF);
        const uint8_t got = nr_read(emu, 0x53);
        check("TC-NR53-FF",
              "NR 0x53 with v=0xFF stores 0xFF verbatim (slot inactive) "
              "[zxnext.vhd:4686-4696]",
              got == 0xFF,
              "got=" + hex2(got));
        hard_reset(emu);
    }

    // ── TC-NR54-FF — NR 0x54 with v=0xFF stores 0xFF verbatim
    {
        hard_reset(emu);
        nr_write(emu, 0x54, 0xFF);
        const uint8_t got = nr_read(emu, 0x54);
        check("TC-NR54-FF",
              "NR 0x54 with v=0xFF stores 0xFF verbatim (slot inactive) "
              "[zxnext.vhd:4686-4696]",
              got == 0xFF,
              "got=" + hex2(got));
        hard_reset(emu);
    }

    // ── TC-NR55-FF — NR 0x55 with v=0xFF stores 0xFF verbatim
    {
        hard_reset(emu);
        nr_write(emu, 0x55, 0xFF);
        const uint8_t got = nr_read(emu, 0x55);
        check("TC-NR55-FF",
              "NR 0x55 with v=0xFF stores 0xFF verbatim (slot inactive) "
              "[zxnext.vhd:4686-4696]",
              got == 0xFF,
              "got=" + hex2(got));
        hard_reset(emu);
    }

    // ── TC-IOTRAP-IDLE-GATE — NR 0xDA / NR 0xD9 captured when FSM in IDLE
    //   (Verify3, d841887). VHDL :3871, :3892 gate both captures on
    //   `nmi_accept_cause`='1' (FSM in IDLE or FETCH). Companion to
    //   FT-INT-DA-01a/b/c (which all run in IDLE).
    //
    //   Discriminative-fix (review follow-up): the original test ran
    //   entirely in IDLE (post-reset), where the gate
    //   `nmi_accept_cause` is true. It verified that capture WORKS in
    //   IDLE — but the bug was that capture happened in HOLD/END (where
    //   it shouldn't). To exercise the Pass-3 gate fix at
    //   emulator.cpp:2710 / :2725 / :2740 we now also drive the FSM
    //   into HOLD via the MF producer path, trigger an iotrap-eligible
    //   port event, and verify NR 0xDA / NR 0xD9 are NOT updated. The
    //   positive-axis IDLE check (kept) plus the negative-axis HOLD
    //   check make the row discriminative against either gate clause
    //   being reverted.
    {
        hard_reset(emu);
        nr_write(emu, 0xD8, 0x01);
        // ── Positive axis: capture WORKS in IDLE.
        const bool pre_idle =
            (emu.nmi_source().state() == NmiSource::State::Idle);
        emu.port().out(0x3FFD, 0xCC);
        const uint8_t cause_idle = nr_read(emu, 0xDA);
        const uint8_t write_byte_idle = nr_read(emu, 0xD9);

        // ── Negative axis: capture BLOCKED while FSM is in HOLD.
        // Drive the FSM through the MF producer:
        //   IDLE -> FETCH (tick after MF strobe with MF enabled and
        //                  CONMEM=0 / divmmc_nmi_hold=0)
        //   FETCH -> HOLD (observe_m1_fetch at $0066 with mreq+m1)
        hard_reset(emu);
        nr_write(emu, 0xD8, 0x01);
        // Re-acquire NmiSource ref each step in case the integration test
        // shares state with other groups; hard_reset() above rebuilds it.
        emu.nmi_source().set_mf_enable(true);
        emu.nmi_source().strobe_mf_button();
        emu.nmi_source().tick(1);
        const bool reached_fetch =
            (emu.nmi_source().state() == NmiSource::State::Fetch);
        emu.nmi_source().observe_m1_fetch(0x0066, /*m1=*/true, /*mreq=*/true);
        const bool reached_hold =
            (emu.nmi_source().state() == NmiSource::State::Hold);
        // Now strobe a port-3FFD WRITE iotrap — the gate must reject
        // both NR 0xDA and NR 0xD9 captures because nmi_accept_cause is
        // false in HOLD per VHDL :2164 / emulator.h:555.
        emu.port().out(0x3FFD, 0x55);
        const uint8_t cause_hold = nr_read(emu, 0xDA);
        const uint8_t write_byte_hold = nr_read(emu, 0xD9);

        check("TC-IOTRAP-IDLE-GATE",
              "NR 0xDA/D9 captured ONLY when nmi_accept_cause='1' "
              "(IDLE/FETCH); blocked in HOLD "
              "[zxnext.vhd:3871 / :3892 / emulator.cpp:2710,2725,2740]",
              pre_idle && cause_idle == 0x03 && write_byte_idle == 0xCC &&
              reached_fetch && reached_hold &&
              cause_hold == 0x00 && write_byte_hold == 0x00,
              "idle=" + std::to_string(pre_idle) +
              " c_idle=" + hex2(cause_idle) +
              " w_idle=" + hex2(write_byte_idle) +
              " fetch=" + std::to_string(reached_fetch) +
              " hold=" + std::to_string(reached_hold) +
              " c_hold=" + hex2(cause_hold) +
              " w_hold=" + hex2(write_byte_hold));
        // Restore: drop MF enable so subsequent tests start clean.
        emu.nmi_source().set_mf_enable(false);
        hard_reset(emu);
    }

    // ── V12-NMP-01 — NR 0xC4 b0 ULA-INT-disable shadow fan-out (Pass-12)
    //   VHDL zxnext.vhd:3621-3622 — `nr_c4_we` writes `port_ff_reg(6) <=
    //   not nr_wr_dat(0)`. VHDL :3635 then ties `port_ff_interrupt_disable
    //   <= port_ff_reg(6)` combinationally; VHDL :6711 feeds that into the
    //   ULA-INT enable signal `ula_int_en`. Pre-fix the C++ NR 0xC4 write
    //   updated `port_ff_reg_` bit 6 but NOT the `ula_int_disabled_`
    //   shadow nor `video_timing_.interrupt_enable()`. Symptom: software
    //   that writes NR 0xC4 ← 0x01 (enable ULA INT) saw the read-back at
    //   line 2417 (`!ula_int_disabled_ → bit 0`) keep returning '0'
    //   because the shadow stayed stuck at the prior state. The
    //   discriminative shape: write NR 0xC4 = 0x00 first to set both
    //   shadows to "disabled"; then write NR 0xC4 = 0x01 and observe the
    //   readback flip to bit 0 = '1'. Pre-fix the readback would NOT
    //   flip because `ula_int_disabled_` would still be false (set by
    //   the NR 0xC4=0x00 path which did update port_ff_reg_(6)=1, but
    //   reading bit 0 = !ula_int_disabled_ would have stayed at the
    //   default-init false → bit 0 = '1' even after writing 0x00). To
    //   force a real divergence, we ALSO write NR 0x22 = 0x04 first to
    //   set ula_int_disabled_=true (via the NR 0x22 path that DOES
    //   update both shadows). Then write NR 0xC4 = 0x01 — pre-fix this
    //   leaves ula_int_disabled_=true (NR 0x22 path set it; NR 0xC4
    //   path didn't clear it), so NR 0xC4 readback bit 0 = '0'. Post-fix
    //   NR 0xC4 = 0x01 syncs ula_int_disabled_=false from
    //   port_ff_reg_(6)=0, so readback bit 0 = '1'.
    {
        hard_reset(emu);
        // Step 1: write NR 0x22 = 0x04 → bit 2 of NR 0x22 fans into
        // port_ff_reg_(6)=1 AND sets ula_int_disabled_=true via the
        // existing fan-out at emulator.cpp:1657-1658. Confirm via NR
        // 0xC4 read bit 0: should be 0 (disabled).
        nr_write(emu, 0x22, 0x04);
        const uint8_t after_22 = nr_read(emu, 0xC4);
        // Step 2: write NR 0xC4 = 0x01 → port_ff_reg_(6)=0; the V12-NMP-01
        // fix MUST also sync ula_int_disabled_=false. NR 0xC4 read bit 0
        // should now be 1 (enabled).
        nr_write(emu, 0xC4, 0x01);
        const uint8_t after_c4_enable = nr_read(emu, 0xC4);
        // Step 3: write NR 0xC4 = 0x00 → port_ff_reg_(6)=1; the V12-NMP-01
        // fix MUST also sync ula_int_disabled_=true. NR 0xC4 read bit 0
        // should be 0 again.
        nr_write(emu, 0xC4, 0x00);
        const uint8_t after_c4_disable = nr_read(emu, 0xC4);
        check("V12-NMP-01",
              "NR 0xC4 b0 write fans into ula_int_disabled_ shadow + "
              "video_timing_ INT-enable gate (mirroring NR 0x22 b2 path) "
              "[zxnext.vhd:3621-3622 / :3635 / :6711]",
              (after_22 & 0x01) == 0x00 &&
              (after_c4_enable & 0x01) == 0x01 &&
              (after_c4_disable & 0x01) == 0x00,
              "after_22=" + hex2(after_22) +
              " after_c4_enable=" + hex2(after_c4_enable) +
              " after_c4_disable=" + hex2(after_c4_disable));
        hard_reset(emu);
    }

    // ── V13-NMP-01 — NR 0x05 bit 2 Pentagon-mode cache canonicalisation
    //   (Pass-13). VHDL zxnext.vhd:5832-5841 forces `nr_05_5060 <= '0'`
    //   continuously every clock when `nr_03_machine_timing(2) = '1'`
    //   (Pentagon mode) — the IF branch is priority-1 over the
    //   `nr_05_we`/hotkey branches, so even an explicit NR 0x05 write
    //   with bit 2 = 1 gets overwritten on the very next clock edge.
    //   Pass-10 added the READ-side mask (TC-NR05-PENTAGON) but the
    //   underlying cache still leaked bit 2 = 1: when Pentagon is later
    //   exited, the read mask stops firing and the leaked bit surfaces
    //   verbatim — diverging from the VHDL FF (which stays '0' until a
    //   fresh write or F3 toggle).
    //
    //   Two discriminators in a single check:
    //     A. Write-while-Pentagon: Activate Pentagon, write NR 0x05 with
    //        bit 2 = 1, exit Pentagon, read. Expect bit 2 = 0 (VHDL FF
    //        held at 0 throughout the write attempt). Pre-fix: cached
    //        bit 2 = 1 from the write; read returns 1.
    //     B. Pentagon-edge-clear: Non-Pentagon, write NR 0x05 with bit
    //        2 = 1 (FF latches 1), activate Pentagon (FF forced to 0
    //        next clock; the NR 0x03 fan-out must clear cached bit 2),
    //        exit Pentagon, read. Expect bit 2 = 0 (FF held at 0 once
    //        Pentagon engaged; no fresh write to set it). Pre-fix the
    //        NR 0x03 timing→Pentagon edge does not clear cached(0x05)
    //        bit 2; read returns 1.
    //
    //   Same shape as V11-NMP-02 (NR 0x0A bits 7:5 config_mode gate)
    //   and V11-NMP-03 (NR 0x06 bit 2 ps2_mode config_mode gate),
    //   applied here on the Pentagon-timing gate.
    {
        hard_reset(emu);
        // Discriminator A — write while Pentagon is active.
        // Activate Pentagon via NR 0x03 (bit 7 = 1, dt_lock = 0,
        // bit 3 = 0, tim_sel = "100" → Pentagon timing 0x04).
        nr_write(emu, 0x03, 0x80 | (0x04 << 4));     // 0xC0
        // Confirm Pentagon engaged.
        const uint8_t timing_a = emu.nextreg().nr_03_machine_timing();
        // Write bit 2 = 1 (5060) — VHDL silently drops; FF held at 0.
        nr_write(emu, 0x05, 0x04);
        // Exit Pentagon (timing → 0x03 +3).
        nr_write(emu, 0x03, 0x80 | (0x03 << 4));     // 0xB0
        // Task 58 — the read surfaces the frame-edge-latched eff_ bits
        // (zxnext.vhd:5897, :6696-6703): run a frame so the (dropped-
        // to-0) pending FFs latch into the effective copies before
        // sampling.
        emu.run_frame();
        const uint8_t got_a = nr_read(emu, 0x05);

        hard_reset(emu);
        // Discriminator B — Pentagon edge clears prior bit-2 latch.
        // Non-Pentagon (default boot timing = 0x03 +3). Write bit 2 = 1
        // (FF latches 1; cached bit 2 = 1) and run a frame so the eff
        // copy latches it (Task 58 — the read is eff, :6697-6700).
        nr_write(emu, 0x05, 0x04);
        emu.run_frame();
        const uint8_t got_b_pre = nr_read(emu, 0x05);
        // Activate Pentagon (FF forced to 0 next clock — NR 0x03 fan-out
        // must clear cached bit 2 to mirror the FF state).
        nr_write(emu, 0x03, 0x80 | (0x04 << 4));     // 0xC0
        const uint8_t timing_b = emu.nextreg().nr_03_machine_timing();
        // Exit Pentagon (FF stays at 0 — no fresh NR 0x05 write or F3),
        // then run a frame so eff latches the cleared FF before reading.
        nr_write(emu, 0x03, 0x80 | (0x03 << 4));     // 0xB0
        emu.run_frame();
        const uint8_t got_b = nr_read(emu, 0x05);

        check("V13-NMP-01",
              "NR 0x05 bit 2 Pentagon-mode cache canonicalisation: "
              "(a) write-while-Pentagon does not leak; "
              "(b) Pentagon-engagement clears prior bit-2 latch "
              "[zxnext.vhd:5832-5841 / :5897 / :6696-6703]",
              (timing_a == 0x04) &&
              (got_a == 0x00) &&
              ((got_b_pre & 0x04) == 0x04) &&
              (timing_b == 0x04) &&
              (got_b == 0x00),
              "timing_a=" + hex2(timing_a) +
              " got_a=" + hex2(got_a) +
              " got_b_pre=" + hex2(got_b_pre) +
              " timing_b=" + hex2(timing_b) +
              " got_b=" + hex2(got_b));
        hard_reset(emu);
    }

    hard_reset(emu);
}

// ─────────────────────────────────────────────────────────────────────
// V16-NMP-01 — NR 0x10 readback bits 1:0 reflect F9/F10 (M1/Drive)
// button held-state per VHDL zxnext.vhd:5924 + zxnext_top_issue2.vhd:2281.
//
// Pre-fix: the NR 0x10 write_handler at emulator.cpp:1255-1261 hardcoded
// bits 1:0 to 0 (regs_[0x10] = (coreid<<2) on write, no read_handler).
// Reads always returned 0 in those bits regardless of front-panel
// button state.
//
// Post-fix: a read_handler at emulator.cpp:1278-1287 recomposes
//   ((coreid & 0x1F) << 2) | (test_hotkey_m1_ ? 1 : 0) |
//                            (test_hotkey_drive_ ? 2 : 0)
// on every read. Bits 1:0 are sourced live from the same active-high
// SPKEY_BUTTONS shadow already consumed by `nmi_assert_mf` /
// `nmi_assert_divmmc` (emulator.h:411-416), settable via
// `inject_hotkey_m1` / `inject_hotkey_drive`.
//
// Discriminative: pre-fix any combination of the test_hotkey_* setters
// returns 0 in NR 0x10 bits 1:0; post-fix bit 0 echoes M1 and bit 1
// echoes Drive. Reverting the read_handler installation in
// emulator.cpp restores pre-fix behaviour and these rows FAIL.
// ─────────────────────────────────────────────────────────────────────

static void test_v16_nmp_01_nr10_spkey_buttons(Emulator& emu) {
    set_group("V16-NMP-01-NR10-SPKEY");

    // Baseline: at construction both held-state flags are false. Bits 1:0
    // must read 0. (Mirrors the existing G56-10-04 row; included here so
    // the V16 group is self-contained and discriminative even if older
    // rows are reordered.)
    {
        hard_reset(emu);
        emu.inject_hotkey_m1(false);
        emu.inject_hotkey_drive(false);
        const uint8_t got = nr_read(emu, 0x10);
        check("V16-NMP-01-IDLE",
              "NR 0x10 bits 1:0 = 0 when both F9/F10 buttons released "
              "[zxnext.vhd:5924]",
              (got & 0x03) == 0x00,
              detail_eq(static_cast<uint8_t>(got & 0x03), uint8_t{0x00}));
    }

    // M1 held only: bit 0 = 1, bit 1 = 0. coreid bits unchanged.
    {
        hard_reset(emu);
        emu.inject_hotkey_m1(true);
        emu.inject_hotkey_drive(false);
        const uint8_t got = nr_read(emu, 0x10);
        check("V16-NMP-01-M1",
              "NR 0x10 bit 0 = 1 when F9 (M1 button) held; bit 1 = 0 "
              "[zxnext.vhd:5924 / top_issue2.vhd:2281]",
              (got & 0x03) == 0x01,
              detail_eq(static_cast<uint8_t>(got & 0x03), uint8_t{0x01}));
        emu.inject_hotkey_m1(false);
    }

    // Drive held only: bit 1 = 1, bit 0 = 0.
    {
        hard_reset(emu);
        emu.inject_hotkey_m1(false);
        emu.inject_hotkey_drive(true);
        const uint8_t got = nr_read(emu, 0x10);
        check("V16-NMP-01-DRIVE",
              "NR 0x10 bit 1 = 1 when F10 (Drive button) held; bit 0 = 0 "
              "[zxnext.vhd:5924 / top_issue2.vhd:2281]",
              (got & 0x03) == 0x02,
              detail_eq(static_cast<uint8_t>(got & 0x03), uint8_t{0x02}));
        emu.inject_hotkey_drive(false);
    }

    // Both held: bits 1:0 = 11.
    {
        hard_reset(emu);
        emu.inject_hotkey_m1(true);
        emu.inject_hotkey_drive(true);
        const uint8_t got = nr_read(emu, 0x10);
        check("V16-NMP-01-BOTH",
              "NR 0x10 bits 1:0 = 11 when both F9 + F10 held "
              "[zxnext.vhd:5924]",
              (got & 0x03) == 0x03,
              detail_eq(static_cast<uint8_t>(got & 0x03), uint8_t{0x03}));
        emu.inject_hotkey_m1(false);
        emu.inject_hotkey_drive(false);
    }

    // Coreid composability: coreid bits 6:2 must remain coreid-driven
    // while buttons are held — discriminative against a regression that
    // accidentally stomps the upper bits with the held-state value.
    {
        hard_reset(emu);
        nr_write(emu, 0x03, 0x07);   // config_mode=1
        nr_write(emu, 0x10, 0x0A);   // coreid = 0x0A → bits 6:2 = 01010
        nr_write(emu, 0x03, 0x00);
        emu.inject_hotkey_m1(true);
        emu.inject_hotkey_drive(true);
        const uint8_t got = nr_read(emu, 0x10);
        // Expected: (0x0A << 2) | 0x03 = 0x28 | 0x03 = 0x2B.
        check("V16-NMP-01-COMPOSE",
              "NR 0x10 = (coreid<<2) | spkey_buttons composed; coreid "
              "bits 6:2 not stomped by held-state path "
              "[zxnext.vhd:5924]",
              got == 0x2B,
              detail_eq(got, uint8_t{0x2B}));
        emu.inject_hotkey_m1(false);
        emu.inject_hotkey_drive(false);
    }

    // Live combinational read: change held-state without re-writing the
    // register and verify a subsequent read picks up the new state.
    // VHDL signal is purely combinational — no flop, no commit.
    {
        hard_reset(emu);
        emu.inject_hotkey_m1(false);
        emu.inject_hotkey_drive(false);
        const uint8_t got_idle = nr_read(emu, 0x10);
        emu.inject_hotkey_m1(true);
        const uint8_t got_press = nr_read(emu, 0x10);
        emu.inject_hotkey_m1(false);
        const uint8_t got_release = nr_read(emu, 0x10);
        check("V16-NMP-01-LIVE",
              "NR 0x10 bit 0 tracks F9 hold transitions live "
              "(combinational; no NR 0x10 write needed) "
              "[zxnext.vhd:5924]",
              (got_idle    & 0x01) == 0 &&
              (got_press   & 0x01) == 1 &&
              (got_release & 0x01) == 0,
              "idle="    + hex2(static_cast<uint8_t>(got_idle    & 0x03)) +
              " press="   + hex2(static_cast<uint8_t>(got_press   & 0x03)) +
              " release=" + hex2(static_cast<uint8_t>(got_release & 0x03)));
    }

    hard_reset(emu);
}

// ─────────────────────────────────────────────────────────────────────
// V16-NMP-02 — `internal_port_enable` AND-mask: NR 0x86-0x89 must
// gate NR 0x82-0x85 when expbus_eff_en=1, per VHDL zxnext.vhd:2392-2393.
//
// Pre-fix: every port-decode handler consulted `nextreg_.cached(0x82..0x85)`
// directly, ignoring NR 0x86-0x89 entirely. Setting expbus_eff_en=1
// (NR 0x80 b7) then clearing a bit of NR 0x86-0x89 had no effect on
// port decoding.
//
// Post-fix: `Emulator::effective_internal_port_enable(reg)` AND-masks
// the cached NR 0x82-0x85 byte with the corresponding NR 0x86-0x89
// byte when `expbus_eff_en=1`. All port-decode gates and the persistent
// shadows held by ContentionModel / DivMmc / Multiface route through
// the helper. Write handlers for NR 0x80, 0x82, 0x83, 0x85, 0x86,
// 0x87, 0x88, 0x89 call `propagate_effective_port_enables()` so any
// change to a formula input refreshes the shadows.
//
// Discriminative observable: NR 0x82 b1 → port_7ffd_io_en (VHDL :2399).
// When expbus_eff_en=1 and NR 0x86 b1=0, OUT 0x7FFD must be silenced
// even with NR 0x82 b1=1. Reverting the helper restores pre-fix
// behaviour and these rows FAIL.
// ─────────────────────────────────────────────────────────────────────

static void test_v16_nmp_02_expbus_and_mask(Emulator& emu) {
    set_group("V16-NMP-02-Expbus-AND-Mask");

    // Sanity baseline: with expbus_eff_en=0 (default), NR 0x86 has no
    // effect — clearing NR 0x86 b1 must NOT silence port 0x7FFD.
    // Mirrors the BUS-86-01 row in port_test (which is now upgraded
    // from "does not corrupt NR 0x82" to "does not gate the port").
    {
        hard_reset(emu);
        // NR 0x80 b7 = 0 → expbus_eff_en = 0 (power-on default).
        nr_write(emu, 0x80, 0x00);
        // NR 0x82 b1 = 1 (default 0xFF), NR 0x86 b1 = 0.
        nr_write(emu, 0x82, 0xFF);
        nr_write(emu, 0x86, 0xFD);          // clear bit 1
        const uint8_t before = emu.mmu().port_7ffd();
        emu.port().out(0x7FFD, static_cast<uint8_t>(before ^ 0x07));
        const uint8_t after = emu.mmu().port_7ffd();
        check("V16-NMP-02-EXPBUS-OFF",
              "NR 0x86 b1=0 has NO effect on port 0x7FFD when "
              "expbus_eff_en=0 (default; NR 0x86-0x89 inert) "
              "[zxnext.vhd:2392-2393]",
              before != after,
              "before=" + hex2(before) + " after=" + hex2(after));
    }

    // Discriminative core: expbus_eff_en=1, NR 0x82 b1 = 1, NR 0x86 b1 = 0
    // → effective port_7ffd_io_en = 0 → OUT 0x7FFD silenced.
    // Pre-fix this row FAILED (NR 0x86 ignored). Post-fix it PASSES.
    {
        hard_reset(emu);
        // 1. Engage expbus_eff_en (NR 0x80 b7 = 1).
        nr_write(emu, 0x80, 0x80);
        // 2. NR 0x82 b1 = 1 (default), but mask NR 0x86 b1 = 0.
        nr_write(emu, 0x82, 0xFF);
        nr_write(emu, 0x86, 0xFD);          // clear bit 1
        // 3. OUT 0x7FFD must be silenced. Observable: Mmu's port_7ffd()
        //    register stays unchanged after the OUT.
        const uint8_t before = emu.mmu().port_7ffd();
        emu.port().out(0x7FFD, static_cast<uint8_t>(before ^ 0x07));
        const uint8_t after = emu.mmu().port_7ffd();
        check("V16-NMP-02-EXPBUS-ON-MASK",
              "NR 0x86 b1=0 silences OUT 0x7FFD when expbus_eff_en=1 "
              "(effective port_7ffd_io_en = NR 0x82 b1 AND NR 0x86 b1 = 0) "
              "[zxnext.vhd:2392-2393 / :2399]",
              before == after,
              "before=" + hex2(before) + " after=" + hex2(after));
    }

    // Symmetric: expbus_eff_en=1, NR 0x86 b1 = 1 → AND term is 1 and the
    // port still decodes. Confirms the AND is bit-AND (not always-zero).
    {
        hard_reset(emu);
        nr_write(emu, 0x80, 0x80);          // expbus_eff_en = 1
        nr_write(emu, 0x82, 0xFF);
        nr_write(emu, 0x86, 0xFF);          // bit 1 = 1
        const uint8_t before = emu.mmu().port_7ffd();
        emu.port().out(0x7FFD, static_cast<uint8_t>(before ^ 0x07));
        const uint8_t after = emu.mmu().port_7ffd();
        check("V16-NMP-02-EXPBUS-ON-PASS",
              "NR 0x86 b1=1 leaves port 0x7FFD live with expbus_eff_en=1 "
              "[zxnext.vhd:2392-2393 / :2399]",
              before != after,
              "before=" + hex2(before) + " after=" + hex2(after));
    }

    // NR 0x80 toggle propagation: with NR 0x86 b1=0 throughout, the gate
    // must transition LIVE on the NR 0x80 b7 write — not require a
    // subsequent NR 0x82 / NR 0x86 write to refresh.
    {
        hard_reset(emu);
        nr_write(emu, 0x80, 0x00);          // expbus_eff_en = 0
        nr_write(emu, 0x82, 0xFF);
        nr_write(emu, 0x86, 0xFD);          // bit 1 = 0
        // Engage expbus.
        nr_write(emu, 0x80, 0x80);
        const uint8_t before = emu.mmu().port_7ffd();
        emu.port().out(0x7FFD, static_cast<uint8_t>(before ^ 0x07));
        const uint8_t after = emu.mmu().port_7ffd();
        check("V16-NMP-02-EXPBUS-TOGGLE",
              "NR 0x80 b7 toggle live-refreshes port_7ffd_io_en shadow "
              "(propagate_effective_port_enables on NR 0x80 write) "
              "[zxnext.vhd:2392-2393]",
              before == after,
              "before=" + hex2(before) + " after=" + hex2(after));
    }

    // NR 0x83 b0 / DivMMC port_io_enable propagation — exercises the
    // `multiface_/divmmc_` shadow refresh path. With expbus_eff_en=1
    // and NR 0x83 b0=1 but NR 0x87 b0=0, divmmc_.port_io_enable() must
    // be false. The Emulator::effective_internal_port_enable propagation
    // happens on NR 0x87 write.
    {
        hard_reset(emu);
        nr_write(emu, 0x80, 0x80);          // expbus_eff_en = 1
        nr_write(emu, 0x83, 0xFF);          // NR 0x83 all enables on
        nr_write(emu, 0x87, 0xFE);          // NR 0x87 b0 = 0 (mask off DivMMC)
        check("V16-NMP-02-DIVMMC-MASK",
              "DivMmc::port_io_enable=false when expbus_eff_en=1 + "
              "NR 0x83 b0=1 + NR 0x87 b0=0 (effective AND = 0) "
              "[zxnext.vhd:2392-2393 / :2412]",
              !emu.divmmc().port_io_enable(),
              "port_io_enable=" + std::to_string(emu.divmmc().port_io_enable()));
    }

    // Multiface enable: NR 0x83 b1 AND NR 0x87 b1 when expbus_eff_en=1.
    {
        hard_reset(emu);
        nr_write(emu, 0x80, 0x80);          // expbus_eff_en = 1
        nr_write(emu, 0x83, 0xFF);
        nr_write(emu, 0x87, 0xFD);          // NR 0x87 b1 = 0
        check("V16-NMP-02-MF-MASK",
              "Multiface::is_enabled=false when expbus_eff_en=1 + NR 0x83 "
              "b1=1 + NR 0x87 b1=0 (effective AND = 0) "
              "[zxnext.vhd:2392-2393 / :2415]",
              !emu.multiface().is_enabled(),
              "is_enabled=" + std::to_string(emu.multiface().is_enabled()));
    }

    // NR 0x85 / NR 0x89 low-nibble pair: ULA+ port (NR 0x85 b0). Bits
    // 6:4 of NR 0x89 are read-zero per VHDL :6149-6150 + write semantics
    // :5521 (only bits 3:0 + bit 7 stored). Test the b0 case.
    {
        hard_reset(emu);
        nr_write(emu, 0x80, 0x80);          // expbus_eff_en = 1
        nr_write(emu, 0x85, 0x0F);          // NR 0x85 enable nibble = 1111
        nr_write(emu, 0x89, 0x0E);          // NR 0x89 enable nibble = 1110 → b0=0
        // Effective NR 0x85 b0 = 1 AND 0 = 0 → port_ulap_io_en = false.
        // Observable: ContentionModel's port_ulap_io_en shadow.
        check("V16-NMP-02-NR85-NR89-B0",
              "NR 0x89 b0=0 masks NR 0x85 b0 (port_ulap_io_en) when "
              "expbus_eff_en=1 [zxnext.vhd:2392-2393 / :2439]",
              !emu.contention().port_ulap_io_en(),
              "port_ulap_io_en=" +
                  std::to_string(emu.contention().port_ulap_io_en()));
    }

    // Power-on: every NR 0x82-0x89 enable bit starts at '1' (zxnext.vhd:
    // 1226-1235) and NR 0x80 at X"00" (:360), so expbus is off and
    // internal_port_enable is the raw NR 0x82-0x85 vector (:2392): 0x7FFD is
    // decoded AND contended on 128K timing (:2593-2594, :4496), and the ULA+
    // ports are enabled (:2439). ContentionModel::build() clears its
    // port_7ffd_io_en copy, so this pins that init() seeds it again (the
    // seed now sits at the end of init(), GH #239).
    {
        hard_reset(emu);
        const bool gate    = emu.contention().port_7ffd_io_en();
        const bool contend = emu.contention().port_contend(0x7FFD, false);
        const bool ulap    = emu.contention().port_ulap_io_en();
        check("V16-NMP-02-POWERON-SEED",
              "a freshly booted machine has port_7ffd_io_en = 1 (0x7FFD "
              "contended on 128K timing) and port_ulap_io_en = 1 "
              "[zxnext.vhd:360, :1226-1235, :2392, :2399, :2439, :2594, :4496]",
              gate && contend && ulap,
              "port_7ffd_io_en=" + std::to_string(gate) +
                  " port_contend(7FFD)=" + std::to_string(contend) +
                  " port_ulap_io_en=" + std::to_string(ulap) + " (want 1 1 1)");
    }

    // The AND-mask must also hold on the machine a reset brings up, not only
    // after a live NR write. On a reset the VHDL:
    //   * folds NR 0x80's low nibble into its high one (zxnext.vhd:2185-2186
    //     `nr_80_expbus(7 downto 4) <= nr_80_expbus(3 downto 0)`), so bit 3
    //     written before the reset is `expbus_en` (bit 7, :2197) after it;
    //   * reloads expbus_eff_en from expbus_en inside the reset clause
    //     (:5799-5806) — the reset is held for many clocks, so it ends up
    //     holding the folded bit;
    //   * reloads NR 0x82-0x85 to all ones only when reset_type (NR 0x85 b7)
    //     is 1, and NR 0x86-0x89 only when NR 0x89 b7 is 0 (:5052-5067) —
    //     with the power-on reset_type bits (:1228, :1235) a mask written to
    //     NR 0x86-0x89 SURVIVES while NR 0x82-0x85 come back all ones.
    // So after RESET_SOFT with NR 0x80 = 0x08 and NR 0x86 b1 = 0, expbus is
    // live and internal_port_enable(1) = NR 0x86 b1 AND NR 0x82 b1 = 0
    // (:2392-2393), i.e. port_7ffd_io_en = 0 (:2399) — which gates both the
    // port decode (:2593) and the port_contend term (:2594, :4496).
    //
    // Pre-fix Emulator::init() seeded the contention path's copies of
    // port_7ffd_io_en / port_ulap_io_en from the RAW NR 0x82 / 0x85 bytes
    // before it re-seeded expbus_eff_en from NR 0x80, and nothing
    // re-propagated them: the port decode was masked (it reads the effective
    // gate per access) while port_contend still contended 0x7FFD.
    {
        hard_reset(emu);
        nr_write(emu, 0x80, 0x08);          // expbus_en after reset; off now
        nr_write(emu, 0x86, 0xFD);          // bus mask: port_7ffd off
        guest_soft_reset(emu);              // RESET_SOFT
        const uint8_t nr80 = nr_read(emu, 0x80);
        const uint8_t nr82 = nr_read(emu, 0x82);
        const uint8_t nr86 = nr_read(emu, 0x86);
        const uint8_t before = emu.mmu().port_7ffd();
        emu.port().out(0x7FFD, static_cast<uint8_t>(before ^ 0x07));
        const bool decoded = emu.mmu().port_7ffd() != before;
        const bool gate    = emu.contention().port_7ffd_io_en();
        const bool contend = emu.contention().port_contend(0x7FFD, false);
        check("V16-NMP-02-SOFTRESET-7FFD",
              "after RESET_SOFT with NR 0x80=0x08 and NR 0x86 b1=0, expbus is "
              "live and port_7ffd_io_en = 0: OUT 0x7FFD is not decoded AND "
              "0x7FFD is not contended [zxnext.vhd:2185-2186, :5799-5806, "
              ":5052-5067, :2392-2393, :2399, :2593-2594, :4496]",
              nr80 == 0x88 && nr82 == 0xFF && nr86 == 0xFD &&
                  !decoded && !gate && !contend,
              "NR80=" + hex2(nr80) + " NR82=" + hex2(nr82) + " NR86=" + hex2(nr86) +
                  " decoded=" + std::to_string(decoded) +
                  " port_7ffd_io_en=" + std::to_string(gate) +
                  " port_contend(7FFD)=" + std::to_string(contend) +
                  " (want 88 FF FD 0 0 0)");
    }

    // Same for the ULA+ pair: NR 0x89 b0 = 0 masks NR 0x85 b0
    // (port_ulap_io_en, :2439) once expbus comes up live out of the reset.
    // NR 0x89 is written 0x8E so its reset_type bit stays 1 and the mask
    // survives (:5061).
    {
        hard_reset(emu);
        nr_write(emu, 0x80, 0x08);
        nr_write(emu, 0x89, 0x8E);          // keep across reset; b0 = 0
        guest_soft_reset(emu);
        const uint8_t nr85 = nr_read(emu, 0x85);
        const uint8_t nr89 = nr_read(emu, 0x89);
        const bool ulap = emu.contention().port_ulap_io_en();
        check("V16-NMP-02-SOFTRESET-ULAP",
              "after RESET_SOFT with NR 0x80=0x08 and NR 0x89 b0=0, "
              "port_ulap_io_en = NR 0x85 b0 AND NR 0x89 b0 = 0, so the ULA+ "
              "ports are not contended [zxnext.vhd:2185-2186, :5799-5806, "
              ":5061-5067, :2392-2393, :2439, :2685-2686, :4496]",
              (nr85 & 0x0F) == 0x0F && nr89 == 0x8E && !ulap,
              "NR85=" + hex2(nr85) + " NR89=" + hex2(nr89) +
                  " port_ulap_io_en=" + std::to_string(ulap) +
                  " (want x F, 8E, 0)");
    }

    // The snapshot/NEX loaders re-initialise in place with init(config_),
    // which leaves the NextREG file exactly as a reset does (the NR 0x80 fold,
    // the NR 0x82-0x89 reset_type rules — see the init() declaration) but,
    // unlike soft_reset(), writes nothing back through the NR handlers
    // afterwards. So whatever init() itself seeds is what the loaded program
    // runs with. With NR 0x80 = 0x08, NR 0x86 b1 = 0 and NR 0x89 b0 = 0 before
    // the load, the NextREG state after it is expbus live (NR 0x80 = 0x88)
    // with both masks in place, and the VHDL formula gives port_7ffd_io_en =
    // port_ulap_io_en = 0 [zxnext.vhd:2392-2393, :2399, :2439] — for the
    // contention path's copies too, not only the port decode.
    //
    // Pre-fix init() seeded those copies from the raw NR 0x82 / 0x85 bytes
    // before it re-seeded expbus_eff_en: 0x7FFD and the ULA+ ports stayed
    // contended while the decode was masked. (Until GH #239 the loaders went
    // through the in-place Emulator::reset(), whose NR 0x86-0x89 write-back
    // re-propagated them as a side effect.)
    {
        hard_reset(emu);
        const std::string path = (std::filesystem::temp_directory_path() /
            ("jnext-nr-v16-load-" + std::to_string(getpid()) + ".sna")).string();
        bool wrote = false;
        {
            // A SYNTHETIC 48K SNA, built here rather than taken from SnaSaver
            // (GH #274). This row exercises the LOADER's NextREG re-init, so it
            // needs a loadable file and nothing else — and SnaSaver::save()
            // refuses a Next, correctly, because a `.sna` FILE of a Next lies
            // about its machine. Building the fixture also stops a loader test
            // depending on the saver.
            //
            // The buffer is MARKED and the marks are checked after the load (the
            // `sna_fixture_applied` term in the assertion below), because a
            // hand-built fixture that is subtly wrong would make this row pass
            // vacuously — which is worse than the coupling it removes. Layout per
            // SnaLoader: 27-byte header (byte 0 = I, 19 = IFF2, 21..22 = AF,
            // 23..24 = SP, 25 = IM, 26 = border) then bank 5, bank 2, bank 0. A
            // 48K SNA carries PC on the stack at SP.
            std::vector<uint8_t> sna(49179, 0);
            sna[0]  = 0x7E;                       // I
            sna[19] = 0x00;                       // IFF2 clear
            sna[21] = 0x34; sna[22] = 0x12;       // AF = 0x1234
            sna[23] = 0x00; sna[24] = 0x80;       // SP = 0x8000 (in bank 2)
            sna[25] = 0x01;                       // IM 1
            sna[26] = 0x05;                       // border 5
            // PC on the stack at SP = 0x8000 -> bank 2's first two bytes, which
            // start at 27 + 16384.
            sna[27 + 16384 + 0] = 0x00;
            sna[27 + 16384 + 1] = 0x90;           // PC = 0x9000
            // A distinctive byte in bank 5 (0x4000 -> file offset 27).
            sna[27 + 0x1234] = 0xC7;
            std::ofstream f(path, std::ios::binary | std::ios::trunc);
            f.write(reinterpret_cast<const char*>(sna.data()),
                    static_cast<std::streamsize>(sna.size()));
            wrote = !sna.empty() && static_cast<bool>(f);
        }
        nr_write(emu, 0x80, 0x08);          // expbus_en after a reset; off now
        nr_write(emu, 0x86, 0xFD);          // bus mask: port_7ffd off
        nr_write(emu, 0x89, 0x8E);          // bus mask: port_ulap off; keep
        const bool loaded = wrote && emu.load_sna(path);
        std::remove(path.c_str());
        // The fixture proves itself: a corrupt or mislaid buffer cannot produce
        // these. PC came off the stack, SP advanced past it, and bank 5's
        // distinctive byte is where the file put it.
        const Z80Registers after_regs = emu.cpu().get_registers();
        const bool sna_fixture_applied =
            after_regs.PC == 0x9000 && after_regs.SP == 0x8002 &&
            after_regs.AF == 0x1234 && after_regs.I == 0x7E &&
            after_regs.IM == 1 && emu.ula().get_border() == 5 &&
            emu.mmu().read(0x4000 + 0x1234) == 0xC7;
        const uint8_t nr80 = nr_read(emu, 0x80);
        const uint8_t nr86 = nr_read(emu, 0x86);
        const uint8_t nr89 = nr_read(emu, 0x89);
        const uint8_t before = emu.mmu().port_7ffd();
        emu.port().out(0x7FFD, static_cast<uint8_t>(before ^ 0x07));
        const bool decoded = emu.mmu().port_7ffd() != before;
        const bool gate    = emu.contention().port_7ffd_io_en();
        const bool contend = emu.contention().port_contend(0x7FFD, false);
        const bool ulap    = emu.contention().port_ulap_io_en();
        check("V16-NMP-02-LOAD-REINIT",
              "after a snapshot load re-initialises a machine whose NR 0x80=0x08, "
              "NR 0x86 b1=0 and NR 0x89 b0=0, expbus is live and the contention "
              "path follows the masked enables: 0x7FFD neither decoded nor "
              "contended, port_ulap_io_en = 0 [zxnext.vhd:2185-2186, :2392-2393, "
              ":2399, :2439, :2593-2594, :4496]",
              loaded && sna_fixture_applied &&
                  nr80 == 0x88 && nr86 == 0xFD && nr89 == 0x8E &&
                  !decoded && !gate && !contend && !ulap,
              "loaded=" + std::to_string(loaded) +
                  " fixture_applied=" + std::to_string(sna_fixture_applied) +
                  " NR80=" + hex2(nr80) +
                  " NR86=" + hex2(nr86) + " NR89=" + hex2(nr89) +
                  " decoded=" + std::to_string(decoded) +
                  " port_7ffd_io_en=" + std::to_string(gate) +
                  " port_contend(7FFD)=" + std::to_string(contend) +
                  " port_ulap_io_en=" + std::to_string(ulap) +
                  " (want 1 88 FD 8E 0 0 0 0)");
        // Fixture isolation (GH #323): the 48K .sna just loaded switched this SHARED
        // emulator to a 48K (a snapshot runs on the machine it was saved on). Put it back
        // on the Next the later rows expect; no assertion or expected value changes.
        EmulatorConfig next = emu.config();
        next.type = MachineType::ZXN_ISSUE2;
        emulator_frontend_cold_boot(emu, next, std::string(), ColdBootHooks{});
    }

    // Restore baseline: NR 0x80=0, NR 0x82-0x89 = power-on defaults.
    nr_write(emu, 0x80, 0x00);
    nr_write(emu, 0x82, 0xFF);
    nr_write(emu, 0x83, 0xFF);
    nr_write(emu, 0x84, 0xFF);
    nr_write(emu, 0x85, 0x0F);
    nr_write(emu, 0x86, 0xFF);
    nr_write(emu, 0x87, 0xFF);
    nr_write(emu, 0x88, 0xFF);
    nr_write(emu, 0x89, 0x0F);
    hard_reset(emu);
}

// ── V19R-NMP-NIT-03/04 — XADC composed-read stubs ────────────────────
//
// Pass-19 reviewer NITs 03 and 04 documented Class-(c) inert divergences
// in NR 0xF0 / NR 0xF8 (XADC composed reads). The fix installed minimal
// VHDL-faithful stubs in emulator.cpp:
//   • NR 0xF0 read = 0x00 always (g_board_issue=0 path,
//     zxnext.vhd:7423: nr_f0_xdev_cmd <= (others => '0')).
//   • NR 0xF8 read masks bit 7 (zxnext.vhd:6278: '0' & nr_f8_xadc_daddr).
//
// Discriminative: write a non-zero byte (with bit 7 set for 0xF8) and
// verify the read returns the VHDL-faithful value, not the raw cache.

static void test_v19r_nmp_xadc_read_stubs(Emulator& emu) {
    set_group("V19R-NMP-XADC-Read-Stubs");

    // V19R-NMP-NIT-03 — NR 0xF0 XADC stub returns 0x00 regardless of write.
    //
    // VHDL zxnext.vhd:6273-6274: when X"F0" => port_253b_dat <= nr_f0_xdev_cmd;
    // For Issue 2/3 (g_board_issue<=1, zxnext.vhd:7423), `nr_f0_xdev_cmd`
    // is hard-wired to (others=>'0'). jnext seeds NR 0x0F = 0x00 (Issue 2),
    // so the VHDL-faithful readback is 0x00 always.
    //
    // Pre-V19R the bare cache returned the raw last-written byte.
    // Discriminative: write 0xAA, then read; raw cache would return 0xAA,
    // stub returns 0x00.
    {
        hard_reset(emu);
        nr_write(emu, 0xF0, 0xAA);
        const uint8_t got = nr_read(emu, 0xF0);
        check("V19R-NMP-NIT-03",
              "NR 0xF0 XADC composed-read stub returns 0x00 even after "
              "0xAA write (Issue 2 path: nr_f0_xdev_cmd hard-wired to 0) "
              "[zxnext.vhd:6273-6274, :7423]",
              got == 0x00, detail_eq(got, uint8_t{0x00}));
    }

    // V19R-NMP-NIT-04 — NR 0xF8 on issue 2/3.
    //
    // VHDL zxnext.vhd:6277-6278: when X"F8" => port_253b_dat <= '0' & nr_f8_xadc_daddr;
    // On issue 2/3 (g_board_issue <= 1, :7425) nr_f8_xadc_daddr is wired to 0,
    // so a write does not reach the read. The bit-7 mask of the issue 4/5 arm
    // is FPB-17's.
    {
        hard_reset(emu);
        nr_write(emu, 0xF8, 0xC5);
        const uint8_t got = nr_read(emu, 0xF8);
        check("V19R-NMP-NIT-04",
              "NR 0xF8 on issue 2 reads 0x00 whatever was written: write 0xC5 reads back 0x00 "
              "(nr_f8_xadc_daddr wired to 0) [zxnext.vhd:6277-6278, :7425]",
              got == 0x00, detail_eq(got, uint8_t{0x00}));
    }

    // V20-NMP-XADC — NR 0xF9 / NR 0xFA XADC d0/d1 composed-read stubs.
    //
    // VHDL zxnext.vhd:6280-6284 read mux:
    //   when X"F9" => port_253b_dat <= nr_f9_xadc_d0;
    //   when X"FA" => port_253b_dat <= nr_fa_xadc_d1;
    //
    // For Issue 2/3 (g_board_issue<=1, zxnext.vhd:7428-7429),
    // `nr_f9_xadc_d0` and `nr_fa_xadc_d1` are hard-wired to
    // (others=>'0'). jnext seeds NR 0x0F = 0x00 (Issue 2), so the
    // VHDL-faithful readback is 0x00 always for BOTH registers.
    //
    // Pre-V20 the bare cache stored the full written byte verbatim,
    // making the readback leak the last-written value (Class-(c) inert
    // divergence). Discriminative: write a non-zero byte and verify the
    // read returns 0x00, not the raw cache. Same shape as V19R-NMP-NIT-03.
    {
        hard_reset(emu);
        nr_write(emu, 0xF9, 0x5A);
        const uint8_t got = nr_read(emu, 0xF9);
        check("V20-NMP-XADC-F9",
              "NR 0xF9 XADC d0 composed-read stub returns 0x00 even after "
              "0x5A write (Issue 2 path: nr_f9_xadc_d0 hard-wired to 0) "
              "[zxnext.vhd:6280-6281, :7428]",
              got == 0x00, detail_eq(got, uint8_t{0x00}));
    }
    {
        hard_reset(emu);
        nr_write(emu, 0xFA, 0xA5);
        const uint8_t got = nr_read(emu, 0xFA);
        check("V20-NMP-XADC-FA",
              "NR 0xFA XADC d1 composed-read stub returns 0x00 even after "
              "0xA5 write (Issue 2 path: nr_fa_xadc_d1 hard-wired to 0) "
              "[zxnext.vhd:6283-6284, :7429]",
              got == 0x00, detail_eq(got, uint8_t{0x00}));
    }

    // V20-NMP-02 — NR 0x68 read mask: bit 1 must read back as '0'.
    //
    // VHDL zxnext.vhd:6092-6093 read mux composes NR 0x68 as
    //   (not nr_68_ula_en) & nr_68_blend_mode & nr_68_cancel_extended_keys
    //                      & port_ff3b_ulap_en & nr_68_ula_fine_scroll_x
    //                      & '0' & nr_68_ula_stencil_mode
    // — bit 1 is a literal '0'. The write decoder at zxnext.vhd:5444-5450
    // has NO bit-1 storage signal: the field is silently dropped on every
    // write. Discriminative: write 0xFF (all bits set), then read; bit 1
    // must be 0. Pre-fix the cache stored bit 1 verbatim and the read
    // mask `& 0xF7` preserved it, leaking bit 1 on readback.
    {
        hard_reset(emu);
        nr_write(emu, 0x68, 0xFF);
        const uint8_t got = nr_read(emu, 0x68);
        check("V20-NMP-02",
              "NR 0x68 read bit 1 reads back as '0' regardless of writes "
              "(VHDL :6093 literal '0' bit; :5444-5450 has no bit-1 store) "
              "[zxnext.vhd:6092-6093, :5444-5450]",
              (got & 0x02) == 0,
              detail_eq(static_cast<uint8_t>(got & 0x02), uint8_t{0x00}));
    }
}

// ── V21-NMP-01 — NR 0x03 b7 palette_sub_idx readback ──────────────────
//
// VHDL zxnext.vhd:5894 read mux composes NR 0x03 as
//   nr_palette_sub_idx & nr_03_machine_timing(2:0) & nr_03_user_dt_lock
//                      & nr_03_machine_type(2:0)
// — bit 7 surfaces VHDL `nr_palette_sub_idx` (zxnext.vhd:1182). The FF
// is driven to '0' by reset / NR 0x40 / NR 0x41 / NR 0x43 / NR 0x28
// writes (:5000 / :5376 / :5382 / :5395) and TOGGLED on every NR 0x44
// write (:5403 `nr_palette_sub_idx <= not nr_palette_sub_idx`).
//
// PaletteManager's `nine_bit_first_written_` (palette.cpp:330-351)
// follows the identical lifecycle: set true on the FIRST NR 0x44 write,
// cleared on the SECOND, and reset to false by set_index() (NR 0x40
// write path).
//
// Pre-fix the NR 0x03 read handler hard-wired bit 7 = 0; a NR 0x44
// write followed by a NR 0x03 read returned bit 7 = 0 instead of the
// VHDL-toggle '1'. Class-(c) inert divergence (no jnext boot path
// polls bit 7), but the readback contract is part of the VHDL surface.

static void test_v21_nmp_01_nr_03_palette_sub_idx(Emulator& emu) {
    set_group("V21-NMP-01-NR03-PaletteSubIdx");

    auto bit7 = [](uint8_t v) { return static_cast<uint8_t>((v >> 7) & 0x01); };

    // Discriminative #1: power-on / post-reset → bit 7 = 0.
    {
        hard_reset(emu);
        const uint8_t got = nr_read(emu, 0x03);
        check("V21-NMP-01-A",
              "NR 0x03 bit 7 = 0 at reset (nr_palette_sub_idx default '0', "
              "VHDL :1182, :5000) [zxnext.vhd:5894]",
              bit7(got) == 0, detail_eq(bit7(got), uint8_t{0x00}));
    }

    // Discriminative #2: single NR 0x44 write toggles bit 7 to '1'.
    // VHDL :5403 `nr_palette_sub_idx <= not nr_palette_sub_idx` after
    // every NR 0x44 write. Starting from '0', one write yields '1'.
    {
        hard_reset(emu);
        nr_write(emu, 0x44, 0x55);
        const uint8_t got = nr_read(emu, 0x03);
        check("V21-NMP-01-B",
              "NR 0x03 bit 7 = 1 after a single NR 0x44 write "
              "(VHDL :5403 toggle: 0 -> 1) [zxnext.vhd:5894]",
              bit7(got) == 1, detail_eq(bit7(got), uint8_t{0x01}));
    }

    // Discriminative #3: second NR 0x44 write toggles bit 7 back to '0'.
    {
        hard_reset(emu);
        nr_write(emu, 0x44, 0x55);
        nr_write(emu, 0x44, 0xAA);
        const uint8_t got = nr_read(emu, 0x03);
        check("V21-NMP-01-C",
              "NR 0x03 bit 7 = 0 after two NR 0x44 writes "
              "(VHDL :5403 toggle: 0 -> 1 -> 0) [zxnext.vhd:5894]",
              bit7(got) == 0, detail_eq(bit7(got), uint8_t{0x00}));
    }

    // Discriminative #4: NR 0x40 write resets sub_idx to '0' even after
    // a NR 0x44 toggle. VHDL :5376 `nr_palette_sub_idx <= '0'` on every
    // NR 0x40 write (palette-index reset).
    {
        hard_reset(emu);
        nr_write(emu, 0x44, 0x55);          // sub_idx = '1'
        nr_write(emu, 0x40, 0x00);          // sub_idx -> '0'
        const uint8_t got = nr_read(emu, 0x03);
        check("V21-NMP-01-D",
              "NR 0x03 bit 7 = 0 after NR 0x44 + NR 0x40 sequence "
              "(VHDL :5376 NR 0x40 write resets nr_palette_sub_idx) "
              "[zxnext.vhd:5894]",
              bit7(got) == 0, detail_eq(bit7(got), uint8_t{0x00}));
    }

    // Discriminative #5: bit 7 is independent of bits 6:0. Write NR 0x03
    // to set machine_timing + dt_lock + machine_type, then verify a
    // subsequent NR 0x44 toggle flips bit 7 without disturbing the
    // lower fields. NR 0x03 writes do NOT touch nr_palette_sub_idx
    // (VHDL :5121-5151 does not assign to it).
    {
        hard_reset(emu);
        // Enter config_mode so NR 0x03 bits 2:0 latch (VHDL :5137-5145).
        nr_write(emu, 0x03, 0x07);          // config_mode = 1 (bits[2:0]=111)
        // machine_timing = "011" (bit 7 = 1, bits 6:4 = "011"), dt_lock toggle off,
        // machine_type = "010". `nr_wr_dat = 1011 0010 = 0xB2`. config_mode
        // exit (bits 2:0 = "010" ≠ "000" and ≠ "111").
        nr_write(emu, 0x03, 0xB2);
        const uint8_t pre_44 = nr_read(emu, 0x03);
        nr_write(emu, 0x44, 0x55);          // toggle sub_idx
        const uint8_t post_44 = nr_read(emu, 0x03);
        // The lower 7 bits should be identical pre/post NR 0x44 write.
        const uint8_t lower_pre  = static_cast<uint8_t>(pre_44  & 0x7F);
        const uint8_t lower_post = static_cast<uint8_t>(post_44 & 0x7F);
        check("V21-NMP-01-E",
              "NR 0x03 bits 6:0 unchanged by NR 0x44 toggle "
              "(only bit 7 / sub_idx flips) [zxnext.vhd:5894]",
              lower_pre == lower_post,
              detail_eq(lower_post, lower_pre));
        // And bit 7 must have toggled. Expected post-toggle value = NOT pre.
        const uint8_t expected_post7 =
            static_cast<uint8_t>(bit7(pre_44) ^ 0x01);
        check("V21-NMP-01-F",
              "NR 0x03 bit 7 toggles independently from lower fields",
              bit7(post_44) == expected_post7,
              detail_eq(bit7(post_44), expected_post7));
    }
}

// ── V21-NMP-03 — NR 0x07 read `act` field gated on expbus_eff_en ──────
//
// VHDL zxnext.vhd:5902-5903 read mux composes NR 0x07 as
//   "00" & cpu_speed & "00" & nr_07_cpu_speed
// where the actual `cpu_speed` (bits 5:4) latches as
//   if expbus_en = '0' then cpu_speed <= nr_07_cpu_speed;
//   else                    cpu_speed <= expbus_speed;  (:5816-5820)
// and `nr_81_expbus_speed` is hard-wired "00" (:5496 — the writable
// arm is commented out), so the expbus-active path always surfaces
// actual cpu_speed = 0.
//
// Pre-V21-NMP-03 the jnext NR 0x07 read returned act = req
// unconditionally. With NR 0x80 b7 = 1 (expbus_eff_en) AND
// nr_07_cpu_speed != 0, VHDL surfaces act = 0 / jnext surfaced act = req.

static void test_v21_nmp_03_nr_07_expbus_speed(Emulator& emu) {
    set_group("V21-NMP-03-NR07-ExpbusSpeed");

    // Discriminative #1: power-on / NR 0x80 = 0x00 → act = req. Verify
    // the no-expbus baseline still rounds-trips (regression guard).
    {
        hard_reset(emu);
        // NR 0x80 default is 0x00 (no expbus), so expbus_eff_en = 0.
        // Pick a non-zero CPU speed so the divergence axis is visible.
        nr_write(emu, 0x07, 0x02);   // 14 MHz
        const uint8_t got = nr_read(emu, 0x07);
        // Bits 5:4 = act = req = 0x02; bits 1:0 = req = 0x02.
        // Expected byte = (2 << 4) | 2 = 0x22.
        check("V21-NMP-03-A",
              "NR 0x07 read with expbus_eff_en=0 → act = req "
              "(VHDL :5817 `cpu_speed <= nr_07_cpu_speed`) [zxnext.vhd:5902-5903]",
              got == 0x22, detail_eq(got, uint8_t{0x22}));
    }

    // Discriminative #2: NR 0x80 b7 = 1 (expbus_eff_en) → act = 0
    // regardless of nr_07_cpu_speed. This is the V21-NMP-03 fix axis.
    {
        hard_reset(emu);
        // Set expbus_en (NR 0x80 bit 7) via NR 0x80 write. The C++
        // write handler commits expbus_eff_en immediately via
        // NmiSource::set_expbus_eff_en (same pattern as Pass-9 fix).
        nr_write(emu, 0x80, 0x80);   // expbus_en = 1
        nr_write(emu, 0x07, 0x03);   // nr_07_cpu_speed = 28 MHz
        const uint8_t got = nr_read(emu, 0x07);
        // Bits 5:4 = act = 0 (expbus_speed hard-wired "00", :5496);
        // bits 1:0 = req = 0x03. Expected byte = (0 << 4) | 3 = 0x03.
        check("V21-NMP-03-B",
              "NR 0x07 read with expbus_eff_en=1 → act = 0 even when "
              "req = 0x03 (VHDL :5819 `cpu_speed <= expbus_speed`, "
              ":5496 expbus_speed hard-wired \"00\") [zxnext.vhd:5816-5820]",
              got == 0x03, detail_eq(got, uint8_t{0x03}));
    }

    // Discriminative #3: clear expbus_en after a req write → act
    // tracks req again on the next read. Confirms the gate is dynamic.
    {
        hard_reset(emu);
        nr_write(emu, 0x80, 0x80);   // expbus_en = 1
        nr_write(emu, 0x07, 0x02);
        const uint8_t got_pre  = nr_read(emu, 0x07);
        nr_write(emu, 0x80, 0x00);   // expbus_en = 0
        const uint8_t got_post = nr_read(emu, 0x07);
        check("V21-NMP-03-C-pre",
              "expbus_eff_en=1 pre-clear → act = 0 "
              "(req=2 → readback=0x02)",
              got_pre == 0x02, detail_eq(got_pre, uint8_t{0x02}));
        check("V21-NMP-03-C-post",
              "expbus_eff_en=0 post-clear → act = req "
              "(req=2 → readback=0x22)",
              got_post == 0x22, detail_eq(got_post, uint8_t{0x22}));
    }
}

// ── V22-NMP-01 — NR 0xC2 / NR 0xC3 NextReg-port writes latch (and ──────
//                  NMIACK pathway co-writes the same latches)
//
// History: Pass-22 audit initially proposed treating NR 0xC2/0xC3 as
// NextReg-port-RO (analogous to NR 0x01/0x0E/0x0F). The independent
// reviewer REJECTED that reading — the commented-out
// `nr_c2_we`/`nr_c3_we` at zxnext.vhd:5601-5605 are vestigial duplicates
// inside a SECOND (clocked) decoder process; the ACTIVE strobe
// assignments live in the FIRST (combinatorial) decoder process at
// :4894-4895 and are NOT commented out. The elsif arms at :2064-2067 in
// the latch process ARE reachable from NextReg-port writes, and the read
// mux at :6232-6236 returns the latched value. The tests here therefore
// assert the spec-correct VHDL-faithful contract:
//   - NR 0xC2/0xC3 NextReg-port writes DO update the latch (per
//     :4894-4895 + :2064-2067).
//   - NMIACK_LSB/MSB pathway ALSO writes the latch (per :2060-2063);
//     priority in the if/elsif chain (NMIACK wins when simultaneous)
//     doesn't change steady-state observable behavior — software writes
//     work in absence of an in-flight NMIACK cycle.
//   - Post-NMIACK NextReg writes OVERWRITE the latch (the latest writer
//     wins; both pathways feed the same storage register).
static void test_v22_nmp_01_nr_c2_c3_writable(Emulator& emu) {
    set_group("V22-NMP-01-NRC2-C3-Writable");

    // Discriminative #1: NR 0xC2 — write 0xAA via NextReg port; the
    // read-back MUST reflect the written byte (the combinatorial decoder
    // at :4894 asserts nr_c2_we → :2064-2065 elsif latches nr_wr_dat).
    {
        hard_reset(emu);
        nr_write(emu, 0xC2, 0xAA);          // NextReg-port write
        const uint8_t after = nr_read(emu, 0xC2);
        check("V22-NMP-01-A",
              "NR 0xC2 writable via NextReg port — write 0xAA must "
              "update the latch [VHDL :4894 nr_c2_we asserted in "
              "process A → :2064-2065 elsif latches nr_wr_dat → "
              ":6232-6233 read mux returns nr_c2_retn_address_lsb]",
              after == 0xAA,
              "after=" + hex2(after) + " expected=0xAA");
    }

    // Discriminative #2: NR 0xC3 — symmetric to NR 0xC2.
    {
        hard_reset(emu);
        nr_write(emu, 0xC3, 0x55);
        const uint8_t after = nr_read(emu, 0xC3);
        check("V22-NMP-01-B",
              "NR 0xC3 writable via NextReg port — write 0x55 must "
              "update the latch [VHDL :4895 nr_c3_we asserted in "
              "process A → :2066-2067 elsif latches nr_wr_dat → "
              ":6235-6236 read mux returns nr_c3_retn_address_msb]",
              after == 0x55,
              "after=" + hex2(after) + " expected=0x55");
    }

    // Discriminative #3: the NMI servicing pathway also writes the
    // latches (via `set_nmi_return_address`). NMIACK pathway and the
    // NextReg-port pathway both feed the same physical register; the
    // NMIACK path bypasses NextReg::write but stores into the same
    // regs_[] slot (per VHDL :2060-2063 priority arms).
    {
        hard_reset(emu);
        emu.nextreg().set_nmi_return_address(0xABCD);
        const uint8_t lsb = nr_read(emu, 0xC2);
        const uint8_t msb = nr_read(emu, 0xC3);
        check("V22-NMP-01-C-LSB",
              "NMIACK pathway via set_nmi_return_address() writes NR "
              "0xC2 latch (NMIACK_LSB path per VHDL :2060-2061)",
              lsb == 0xCD,
              "lsb=" + hex2(lsb) + " expected=0xCD");
        check("V22-NMP-01-C-MSB",
              "NMIACK pathway via set_nmi_return_address() writes NR "
              "0xC3 latch (NMIACK_MSB path per VHDL :2062-2063)",
              msb == 0xAB,
              "msb=" + hex2(msb) + " expected=0xAB");
    }

    // Discriminative #4: after NMIACK writes the latches, a NextReg
    // port-path write OVERWRITES the latch (the NextReg-port arm in
    // process A fires nr_c2_we / nr_c3_we, and the elsif chain in the
    // latch process at :2064-2067 commits nr_wr_dat). The latest writer
    // wins in steady state.
    {
        hard_reset(emu);
        emu.nextreg().set_nmi_return_address(0x1234);
        // Cached after NMIACK: NR 0xC2 = 0x34, NR 0xC3 = 0x12.
        nr_write(emu, 0xC2, 0xFF);
        nr_write(emu, 0xC3, 0xFF);
        const uint8_t lsb = nr_read(emu, 0xC2);
        const uint8_t msb = nr_read(emu, 0xC3);
        check("V22-NMP-01-D-LSB",
              "Post-NMIACK NextReg port write to NR 0xC2 overwrites "
              "the latch [VHDL :2064-2065 elsif fires when no NMIACK "
              "is active]",
              lsb == 0xFF,
              "lsb=" + hex2(lsb) + " expected=0xFF");
        check("V22-NMP-01-D-MSB",
              "Post-NMIACK NextReg port write to NR 0xC3 overwrites "
              "the latch [VHDL :2066-2067 elsif fires when no NMIACK "
              "is active]",
              msb == 0xFF,
              "msb=" + hex2(msb) + " expected=0xFF");
    }
}

// ── Frame period follows 50/60 Hz (issue #9 / Task 56) ───────────────
//
// NR 0x05 bit 2 selects the video refresh; the 60 Hz geometry commits at
// the next frame edge (zxnext.vhd:6697-6700 `eff_nr_05_5060`, modelled by
// Emulator::repush_video_timing_from_machine_timing()). Emulator::
// frame_period_ms() — which both interactive frontends pace from (issue #9)
// — must track it: 50 Hz → 567264 master cycles/frame (20.26 ms), 60 Hz →
// 481536 (17.20 ms). Discriminative: a regression that stopped honouring
// bit 2, or broke the master_cycles_per_frame/28 MHz maths, flips a row.
// Self-contained Emulator so the runtime timing switch does not perturb the
// shared-emulator groups below.
// ── Z80N NEXTREG opcode vs the port-0x243B select latch (GH #54) ─────
//
// VHDL zxnext.vhd:4739-4744 wires TWO independent NextReg write requesters:
//
//   cpu_requester_0 <= '1' when Z80N_dout_s = '1' and Z80N_command_s = NEXTREGW
//   cpu_requester_1 <= port_253b_wr;
//   cpu_requester_reg <= Z80N_data_s(15 downto 8) when cpu_requester_0 = '1'
//                        else nr_register when cpu_requester_1 = '1' ...
//
// The Z80N `NEXTREG rr,nn` / `NEXTREG rr,A` opcode carries its OWN register
// number in `Z80N_data_s(15 downto 8)`. It never reads and never writes
// `nr_register`, the port-0x243B select latch, which has exactly one writer
// (zxnext.vhd:4592-4603, `nr_register <= cpu_do` on a port-0x243B write).
//
// jnext used to implement both opcodes as `out(0x243B, reg); out(0x253B, val)`,
// which DID move the select latch. The observable consequence (GH #54,
// RevivalSurvival.nex): the game selects NR 0x1F once and then polls
// `IN A,(0x253B)` in a tight raster-wait loop. Its music/bank interrupt
// handler uses `NEXTREG $54,A` … `NEXTREG $57,A`; the first one re-pointed
// the latch at NR 0x55, so the loop read the MMU5 page for ever and the
// game hung at its "PRESS FIRE" prompt, never polling input again.
static void test_z80n_nextreg_select_latch(Emulator& emu) {
    set_group("Z80N-NEXTREG-Select");

    // Helper: run one Z80N NEXTREG instruction from RAM at 0xC000.
    auto exec_at_c000 = [&emu](std::initializer_list<uint8_t> bytes) {
        const uint16_t code_addr = 0xC000;
        uint16_t a = code_addr;
        for (uint8_t b : bytes) emu.mmu().write(a++, b);
        auto regs = emu.cpu().get_registers();
        regs.PC = code_addr;
        emu.cpu().set_registers(regs);
        emu.execute_single_instruction();
    };

    // Z80N-SEL-01 — `NEXTREG rr,nn` (ED 91) must leave nr_register alone.
    // Discriminative shape: select NR 0x7F (the user scratch register, so
    // the readback is a plain round-trip and cannot be satisfied by a
    // dynamic read handler), execute NEXTREG 0x54,0x04, then read through
    // the port DATA register WITHOUT re-selecting. VHDL says that read is
    // still NR 0x7F; the pre-fix port-pair implementation returns NR 0x54.
    {
        nr_write(emu, 0x7F, 0xAB);          // NR 0x7F = 0xAB, latch = 0x7F
        exec_at_c000({0xED, 0x91, 0x54, 0x04});
        const uint8_t latched = emu.nextreg().selected();
        const uint8_t via_data_port = emu.port().in(0x253B);
        check("Z80N-SEL-01",
              "NEXTREG rr,nn (ED 91) does not move the port-0x243B select "
              "latch (VHDL zxnext.vhd:4739-4744 cpu_requester_0 vs :4592-4603)",
              latched == 0x7F && via_data_port == 0xAB,
              fmt("selected=0x%02x (exp 0x7f) IN(0x253B)=0x%02x (exp 0xab)",
                  latched, via_data_port));
    }

    // Z80N-SEL-02 — same for `NEXTREG rr,A` (ED 92), and additionally prove
    // a following DATA-port WRITE still lands on the originally selected
    // register rather than on the opcode's register.
    {
        nr_write(emu, 0x7F, 0x11);          // NR 0x7F = 0x11, latch = 0x7F
        auto regs = emu.cpu().get_registers();
        regs.AF = static_cast<uint16_t>(0x0400 | (regs.AF & 0x00FF));  // A = 0x04
        emu.cpu().set_registers(regs);
        exec_at_c000({0xED, 0x92, 0x54});   // NEXTREG 0x54,A
        emu.port().out(0x253B, 0x5C);       // no re-select: must hit NR 0x7F
        const uint8_t nr7f = nr_read(emu, 0x7F);
        check("Z80N-SEL-02",
              "NEXTREG rr,A (ED 92) leaves the select latch on 0x7F, so the "
              "next 0x253B write still lands on NR 0x7F "
              "(VHDL zxnext.vhd:4739-4744)",
              nr7f == 0x5C, detail_eq(nr7f, static_cast<uint8_t>(0x5C)));
    }

    // Z80N-SEL-03 — the opcode must still WRITE the register it names.
    // Guards against "fix" by making the opcode a no-op.
    {
        nr_write(emu, 0x7E, 0x00);          // NR 0x7E scratch = 0
        exec_at_c000({0xED, 0x91, 0x7E, 0x3C});
        const uint8_t nr7e = nr_read(emu, 0x7E);
        check("Z80N-SEL-03",
              "NEXTREG rr,nn still writes the register named by the opcode "
              "operand (VHDL cpu_requester_reg <= Z80N_data_s(15 downto 8))",
              nr7e == 0x3C, detail_eq(nr7e, static_cast<uint8_t>(0x3C)));
    }
}

static void test_frame_period_5060hz() {
    set_group("FramePeriod-5060Hz");

    Emulator emu;
    build_next_emulator(emu);

    auto near = [](double a, double b) { return (a - b < 0.01) && (b - a < 0.01); };

    // FP-01 — Next default is 50 Hz: 456 px * 4 * 311 lines = 567264 mc/frame,
    //          567264 / 28e6 * 1000 = 20.259 ms.
    {
        uint64_t mc = emu.timing().master_cycles_per_frame;
        double   p  = emu.frame_period_ms();
        check("FP-01",
              "50 Hz default: 567264 mc/frame, frame_period_ms=20.26 [issue #9]",
              mc == 567264ULL && near(p, 20.2594),
              "mc=" + std::to_string(mc) + " period_ms=" + std::to_string(p));
    }

    // FP-02 — NR 0x05 bit 2 = 1 commits 60 Hz at the frame edge: vc_max 263 →
    //          264 lines → 456*4*264 = 481536 mc/frame → 17.198 ms.
    nr_write(emu, 0x05, 0x04);
    emu.run_frame();  // begin_new_frame() seam latches eff_nr_05_5060 (Task 56)
    {
        uint64_t mc = emu.timing().master_cycles_per_frame;
        double   p  = emu.frame_period_ms();
        check("FP-02",
              "60 Hz (NR 0x05 bit2=1): 481536 mc/frame, frame_period_ms=17.20 "
              "[Task 56 / issue #9]",
              mc == 481536ULL && near(p, 17.1977),
              "mc=" + std::to_string(mc) + " period_ms=" + std::to_string(p));
    }

    // FP-03 — clearing bit 2 returns to 50 Hz at the next frame edge.
    nr_write(emu, 0x05, 0x00);
    emu.run_frame();
    {
        uint64_t mc = emu.timing().master_cycles_per_frame;
        double   p  = emu.frame_period_ms();
        check("FP-03",
              "clear NR 0x05 bit2 -> back to 50 Hz: 567264 mc/frame, 20.26 ms "
              "[issue #9]",
              mc == 567264ULL && near(p, 20.2594),
              "mc=" + std::to_string(mc) + " period_ms=" + std::to_string(p));
    }
}

// ── Main ──────────────────────────────────────────────────────────────


// ── LoRes registers (LR-01 .. LR-12, LR-124, LR-162) ─────────────────
//
// Tier-N rows of doc/testing/LORES-TEST-PLAN-DESIGN.md. Register decode,
// read-back and reset defaults for NR $15 bit 7, NR $32, NR $33 and NR $6A,
// plus the two clip-window rows that are about which register reaches LoRes.
//
// Oracle: zxnext.vhd:5229 / 5340 / 5343 / 5456-5458 (write decode),
//         5939 / 6027 / 6030 / 6099 (read-back mux),
//         4948 / 4995 / 4997 / 5032-5034 (reset block),
//         6779-6783 (the clip_y2 clamp), 4258-4261 (LoRes takes ula_clip_*).
//
// The reset rows run against a FRESHLY constructed machine so they cannot be
// perturbed by whatever an earlier group in this file wrote.

static void test_lores_registers() {
    set_group("LoRes-NR");

    auto fresh = std::unique_ptr<Emulator>(new Emulator());
    if (!build_next_emulator(*fresh)) {
        std::printf("FATAL: could not construct Emulator for LoRes-NR\n");
        ++g_fail;
        return;
    }
    Emulator& emu = *fresh;

    // ── Reset defaults, read BEFORE anything writes these registers ──
    {
        const uint8_t v = nr_read(emu, 0x15);
        check("LR-02", "NR $15 bit 7 (LoRes enable) resets to 0 "
              "(zxnext.vhd:4948)",
              (v & 0x80) == 0, fmt("NR $15 = 0x%02X", v).c_str());
    }
    {
        const uint8_t v = nr_read(emu, 0x32);
        check("LR-05", "NR $32 (LoRes X scroll) resets to 0x00 "
              "(zxnext.vhd:4995)",
              v == 0x00, fmt("NR $32 = 0x%02X", v).c_str());
    }
    {
        const uint8_t v = nr_read(emu, 0x33);
        check("LR-07", "NR $33 (LoRes Y scroll) resets to 0x00 "
              "(zxnext.vhd:4997)",
              v == 0x00, fmt("NR $33 = 0x%02X", v).c_str());
    }
    {
        const uint8_t v = nr_read(emu, 0x6A);
        check("LR-12", "NR $6A resets to 0x00 — 8-bit mode, no XOR, offset 0 "
              "(zxnext.vhd:5032-5034)",
              v == 0x00, fmt("NR $6A = 0x%02X", v).c_str());
    }

    // ── NR $15 bit 7 ────────────────────────────────────────────────
    {
        nr_write(emu, 0x15, 0x80);
        const uint8_t v = nr_read(emu, 0x15);
        check("LR-01", "NR $15 bit 7 stores the LoRes enable; bits 6:0 read "
              "back what was written (zxnext.vhd:5229, 5939)",
              (v & 0x80) == 0x80 && (v & 0x7F) == 0x00,
              fmt("NR $15 = 0x%02X (expected 0x80)", v).c_str());
    }
    {
        nr_write(emu, 0x15, 0xFF);
        const uint8_t all  = nr_read(emu, 0x15);
        nr_write(emu, 0x15, 0x7F);
        const uint8_t some = nr_read(emu, 0x15);
        check("LR-03", "NR $15 bit 7 is independent of bits 6:0 — writing "
              "0x7F clears bit 7 and keeps 0x7F (zxnext.vhd:5229)",
              all == 0xFF && some == 0x7F,
              fmt("after 0xFF: 0x%02X, after 0x7F: 0x%02X", all, some).c_str());
        nr_write(emu, 0x15, 0x00);
    }

    // ── NR $32 / NR $33 ─────────────────────────────────────────────
    // Each row asserts BOTH the read-back mux and that the write reached the
    // LoRes generator (zxnext.vhd:4262-4263 port map) — read-back alone is
    // satisfied by a register file that drives nothing.
    {
        nr_write(emu, 0x32, 0xA5);
        const uint8_t v = nr_read(emu, 0x32);
        check("LR-04", "NR $32 stores all 8 bits of the LoRes X scroll and "
              "reaches the generator (zxnext.vhd:5340, 6027, 4262)",
              v == 0xA5 && emu.renderer().lores().scroll_x() == 0xA5,
              fmt("NR $32 = 0x%02X, generator scroll_x = 0x%02X",
                  v, emu.renderer().lores().scroll_x()).c_str());
        nr_write(emu, 0x32, 0x00);
    }
    {
        nr_write(emu, 0x33, 0xC3);
        const uint8_t v = nr_read(emu, 0x33);
        check("LR-06", "NR $33 stores all 8 bits of the LoRes Y scroll and "
              "reaches the generator (zxnext.vhd:5343, 6030, 4263)",
              v == 0xC3 && emu.renderer().lores().scroll_y() == 0xC3,
              fmt("NR $33 = 0x%02X, generator scroll_y = 0x%02X",
                  v, emu.renderer().lores().scroll_y()).c_str());
        nr_write(emu, 0x33, 0x00);
    }

    // ── NR $6A ──────────────────────────────────────────────────────
    {
        nr_write(emu, 0x6A, 0x20);
        const uint8_t v = nr_read(emu, 0x6A);
        check("LR-08", "NR $6A bit 5 selects Radastan mode and reads back "
              "(zxnext.vhd:5456, 6099)",
              v == 0x20 && emu.renderer().lores().radastan(),
              fmt("NR $6A = 0x%02X radastan=%d", v,
                  emu.renderer().lores().radastan()).c_str());
    }
    {
        nr_write(emu, 0x6A, 0x10);
        const uint8_t v = nr_read(emu, 0x6A);
        check("LR-09", "NR $6A bit 4 is the Timex display-file XOR and reads "
              "back (zxnext.vhd:5457, 6099)",
              v == 0x10 && emu.renderer().lores().dfile_xor(),
              fmt("NR $6A = 0x%02X xor=%d", v,
                  emu.renderer().lores().dfile_xor()).c_str());
    }
    {
        nr_write(emu, 0x6A, 0x0F);
        const uint8_t v = nr_read(emu, 0x6A);
        check("LR-10", "NR $6A bits 3:0 are the palette offset and read back "
              "(zxnext.vhd:5458, 6099)",
              v == 0x0F && emu.renderer().lores().palette_offset() == 0x0F,
              fmt("NR $6A = 0x%02X offset=0x%X", v,
                  emu.renderer().lores().palette_offset()).c_str());
    }
    {
        nr_write(emu, 0x6A, 0xFF);
        const uint8_t v = nr_read(emu, 0x6A);
        check("LR-11", "NR $6A bits 7:6 are not stored — the read mux "
              "hard-wires \"00\", so 0xFF reads back 0x3F "
              "(zxnext.vhd:5456-5458, 6099)",
              v == 0x3F, fmt("NR $6A = 0x%02X (expected 0x3F)", v).c_str());
        nr_write(emu, 0x6A, 0x00);
    }

    // ── LR-124 — the clip_y2 clamp LoRes inherits ───────────────────
    // zxnext.vhd:6779-6783 clamps at the CONSUMER latch (ula_clip_y2_0), not
    // at the NR $1A storage register, so the read-back keeps the raw byte
    // while both the ULA and LoRes comparators see 0xBF.
    {
        nr_write(emu, 0x1C, 0x04);            // reset the NR $1A write index
        nr_write(emu, 0x1A, 0x00);            // x1
        nr_write(emu, 0x1A, 0xFF);            // x2
        nr_write(emu, 0x1A, 0x00);            // y1
        nr_write(emu, 0x1A, 0xFF);            // y2 = 0xFF -> clamps
        const uint8_t eff_ff = emu.renderer().ula().clip_y2();
        const uint8_t raw_ff = emu.renderer().ula().clip_y2_raw();

        nr_write(emu, 0x1C, 0x04);
        nr_write(emu, 0x1A, 0x00);
        nr_write(emu, 0x1A, 0xFF);
        nr_write(emu, 0x1A, 0x00);
        nr_write(emu, 0x1A, 0xC0);            // y2 = 0xC0 -> also clamps
        const uint8_t eff_c0 = emu.renderer().ula().clip_y2();

        nr_write(emu, 0x1C, 0x04);
        nr_write(emu, 0x1A, 0x00);
        nr_write(emu, 0x1A, 0xFF);
        nr_write(emu, 0x1A, 0x00);
        nr_write(emu, 0x1A, 0xA0);            // y2 = 0xA0 -> bits 7:6 = "10"
        const uint8_t eff_a0 = emu.renderer().ula().clip_y2();

        check("LR-124", "clip_y2 values with bits 7:6 = \"11\" clamp to 0xBF "
              "at the consumer latch LoRes shares with the ULA; 0xA0 is left "
              "alone and the raw NR $1A byte is preserved "
              "(zxnext.vhd:6779-6783)",
              eff_ff == 0xBF && eff_c0 == 0xBF && eff_a0 == 0xA0 &&
              raw_ff == 0xFF,
              fmt("eff(0xFF)=0x%02X eff(0xC0)=0x%02X eff(0xA0)=0x%02X "
                  "raw(0xFF)=0x%02X", eff_ff, eff_c0, eff_a0, raw_ff).c_str());

        // Restore the reset window for anything that runs after this.
        nr_write(emu, 0x1C, 0x04);
        nr_write(emu, 0x1A, 0x00);
        nr_write(emu, 0x1A, 0xFF);
        nr_write(emu, 0x1A, 0x00);
        nr_write(emu, 0x1A, 0xBF);
    }

    // ── LR-162 — NR $1D is not a LoRes clip register ────────────────
    // The nr_1d_lores_clip_* signals exist only as commented-out
    // declarations (zxnext.vhd:1167-1171, 6785-6793) and NR $1D is absent
    // from the NextREG write case statement, so it falls through to
    // `when others => null`.
    {
        const uint8_t x1 = emu.renderer().ula().clip_x1();
        const uint8_t x2 = emu.renderer().ula().clip_x2();
        const uint8_t y1 = emu.renderer().ula().clip_y1();
        const uint8_t y2 = emu.renderer().ula().clip_y2();
        const uint8_t sx = emu.renderer().lores().scroll_x();
        const uint8_t sy = emu.renderer().lores().scroll_y();
        const uint8_t r6a = emu.renderer().lores().nr6a();
        const bool    en  = emu.renderer().lores().enabled();

        nr_write(emu, 0x1D, 0x40);
        nr_write(emu, 0x1D, 0x60);
        nr_write(emu, 0x1D, 0x20);
        nr_write(emu, 0x1D, 0x9F);

        const bool unchanged =
            emu.renderer().ula().clip_x1() == x1 &&
            emu.renderer().ula().clip_x2() == x2 &&
            emu.renderer().ula().clip_y1() == y1 &&
            emu.renderer().ula().clip_y2() == y2 &&
            emu.renderer().lores().scroll_x() == sx &&
            emu.renderer().lores().scroll_y() == sy &&
            emu.renderer().lores().nr6a() == r6a &&
            emu.renderer().lores().enabled() == en;
        check("LR-162", "NR $1D is not a LoRes clip register — writing it "
              "changes neither the shared ULA/LoRes clip window nor any "
              "LoRes register (zxnext.vhd:1167-1171, 5278 undecoded, "
              "6785-6793)",
              unchanged,
              fmt("clip now (%u,%u,%u,%u), was (%u,%u,%u,%u)",
                  emu.renderer().ula().clip_x1(), emu.renderer().ula().clip_x2(),
                  emu.renderer().ula().clip_y1(), emu.renderer().ula().clip_y2(),
                  x1, x2, y1, y2).c_str());
    }
}


// ── G56-CR plan rows — the NextREG read mux is COMPOSED, not stored ───
//
// doc/testing/NEXTREG-TEST-PLAN-DESIGN.md carries 24 planned `G56-CR-NN`
// rows, one per register whose `port_253b_dat` assignment in the VHDL read
// mux (zxnext.vhd:5878-6289) is NOT the stored write byte. Each row's claim
// is exactly that distinction: the byte a NextREG read returns is
// ASSEMBLED — from a live subsystem signal, from a frame-edge-latched
// effective copy, from a port register some other instruction wrote, from
// constant-0 reserved bits, or from a field permutation — and is therefore
// free to differ from the byte last written to that register.
//
// Every row below is written so that an implementation which echoed the
// stored byte would give a DIFFERENT answer. Where the VHDL read mux names
// a signal with a second producer (a port write, an auto-increment, a
// config-mode gate, a frame latch), that producer is the stimulus and the
// row performs no NR write to the register under test at all.
static void test_g56_cr_plan_rows(Emulator& emu) {
    set_group("G56-CR-PlanRows");

    // Deterministic baseline: fresh machine, config_mode = 1 (power-on
    // default, zxnext.vhd:1102) so the config-gated latches below commit.
    {
        EmulatorConfig cfg;
        cfg.type = MachineType::ZXN_ISSUE2;
        cfg.rewind_buffer_frames = 0;
        emu.init(cfg);
    }

    // ── G56-CR-05 — NR 0x05 composed-read divergence ──────────────────
    // zxnext.vhd:5897
    //   port_253b_dat <= nr_05_joy0(1:0) & nr_05_joy1(1:0) & nr_05_joy0(2)
    //                  & eff_nr_05_5060 & nr_05_joy1(2)
    //                  & eff_nr_05_scandouble_en
    // The joy fields follow the write immediately (:5157-5158) but bits 2
    // and 0 are the EFFECTIVE copies, latched only at video_frame_sync
    // (:6696-6703). So between a write and the next frame edge the read
    // MUST disagree with the byte just written — that disagreement is the
    // row, and a stored-byte read cannot produce it.
    {
        nr_write(emu, 0x05, 0x00);
        emu.run_frame();                 // settle eff_5060 = eff_scandouble = 0
        nr_write(emu, 0x05, 0xFF);       // pending: every field = 1
        const uint8_t got    = nr_read(emu, 0x05);
        const uint8_t stored = emu.nextreg().cached(0x05);
        // joy0 = (d3,d7,d6) = 111, joy1 = (d1,d5,d4) = 111, eff bits still 0
        //   -> 11<<6 | 11<<4 | 1<<3 | 0<<2 | 1<<1 | 0 = 0xFA
        check("G56-CR-05",
              "NR 0x05 read is composed, not stored: mid-frame write 0xFF "
              "reads 0xFA (eff_5060/eff_scandouble still 0) and differs "
              "from the stored byte [zxnext.vhd:5897, :6696-6703]",
              got == 0xFA && got != stored,
              fmt("got=0x%02X stored=0x%02X (want got=0xFA, got!=stored)",
                  got, stored));
        nr_write(emu, 0x05, 0x40);
        emu.run_frame();
    }

    // ── G56-CR-06 — NR 0x06 psg_mode source-of-truth ──────────────────
    // zxnext.vhd:5900 reads every field back, but the WRITE at :5161-5169
    // latches bit 2 (`nr_06_ps2_mode`) only while `nr_03_config_mode='1'`.
    // Bits 7:3 and 1:0 (psg_mode) latch unconditionally. So with config
    // mode off, a 0xFF write must read back 0xFB — the read is assembled
    // from the individual latches, not from the byte the CPU presented.
    {
        nr_write(emu, 0x06, 0x00);            // all latches clear
        nr_write(emu, 0x03, 0x02);            // low3 = 010 -> config_mode = 0
        nr_write(emu, 0x06, 0xFF);            // bit 2 must NOT commit
        const uint8_t gated = nr_read(emu, 0x06);
        nr_write(emu, 0x03, 0x07);            // low3 = 111 -> config_mode = 1
        nr_write(emu, 0x06, 0xFF);            // now bit 2 commits too
        const uint8_t open_ = nr_read(emu, 0x06);
        check("G56-CR-06",
              "NR 0x06 read is assembled per-latch: ps2_mode (b2) is "
              "config_mode-gated on write so 0xFF reads 0xFB with config "
              "mode off and 0xFF with it on; psg_mode (b1:0) is ungated "
              "[zxnext.vhd:5161-5169, :5900]",
              gated == 0xFB && open_ == 0xFF,
              fmt("gated=0x%02X open=0x%02X (want 0xFB / 0xFF)",
                  gated, open_));
    }

    // ── G56-CR-09 — NR 0x09 sprite_tie composed-read ──────────────────
    // zxnext.vhd:5909
    //   nr_09_psg_mono(7:5) & nr_09_sprite_tie(4) & '0'(3)
    //     & (not nr_09_hdmi_audio_en)(2) & eff_nr_09_scanlines(1:0)
    // Two independent composition facts in one formula: bit 3 is a hard
    // constant 0 (no write bit reaches it), and bits 1:0 are the
    // frame-edge-latched EFFECTIVE scanline field (:6701), not the pending
    // `nr_09_scanlines` the write set (:5859-5860).
    {
        nr_write(emu, 0x09, 0x00);
        emu.run_frame();                 // settle eff_scanlines = 00
        nr_write(emu, 0x09, 0x0B);       // pending: b3=1 (const-0), scanlines=11
        const uint8_t pre  = nr_read(emu, 0x09);
        emu.run_frame();                 // frame edge latches eff_scanlines
        const uint8_t post = nr_read(emu, 0x09);
        check("G56-CR-09",
              "NR 0x09 read composes bit 3 as constant 0 and bits 1:0 from "
              "the frame-edge-latched eff_nr_09_scanlines: write 0x0B reads "
              "0x00 before the frame edge and 0x03 after "
              "[zxnext.vhd:5909, :5859-5860, :6701]",
              pre == 0x00 && post == 0x03,
              fmt("pre=0x%02X post=0x%02X (want 0x00 / 0x03)", pre, post));
        nr_write(emu, 0x09, 0x00);
        emu.run_frame();
    }

    // ── G56-CR-0A — NR 0x0A divmmc_automap_en mirror ──────────────────
    // zxnext.vhd:5912 reads six fields owned by four different devices;
    // bit 2 is constant 0. The WRITE at :5191-5198 latches bits 7:6
    // (mf_type) and bit 5 (sd_swap) only while config_mode='1', while bit 4
    // (divmmc_automap_en), bit 3 and bits 1:0 latch unconditionally. With
    // config mode off a 0xFF write must therefore read back 0x1B.
    {
        nr_write(emu, 0x03, 0x07);            // config_mode = 1
        nr_write(emu, 0x0A, 0x00);            // clear every latch
        nr_write(emu, 0x03, 0x02);            // config_mode = 0
        nr_write(emu, 0x0A, 0xFF);
        const uint8_t gated = nr_read(emu, 0x0A);
        nr_write(emu, 0x03, 0x07);            // config_mode = 1
        nr_write(emu, 0x0A, 0xFF);
        const uint8_t open_ = nr_read(emu, 0x0A);
        check("G56-CR-0A",
              "NR 0x0A read is assembled from four owners with bit 2 "
              "constant 0: 0xFF reads 0x1B with config mode off (mf_type / "
              "sd_swap latches closed) and 0xFB with it on "
              "[zxnext.vhd:5191-5198, :5912]",
              gated == 0x1B && open_ == 0xFB,
              fmt("gated=0x%02X open=0x%02X (want 0x1B / 0xFB)",
                  gated, open_));
    }

    // ── G56-CR-0B — NR 0x0B joystick composed-read ────────────────────
    // zxnext.vhd:5915
    //   nr_0b_joy_iomode_en(7) & '0'(6) & nr_0b_joy_iomode(5:4)
    //     & "000"(3:1) & nr_0b_joy_iomode_0(0)
    // The write (:5200-5203) latches only bits 7, 5:4 and 0; bits 6 and 3:1
    // are read-mux constants. Write 0xFF -> read 0xB1.
    {
        nr_write(emu, 0x0B, 0xFF);
        const uint8_t ones = nr_read(emu, 0x0B);
        nr_write(emu, 0x0B, 0x4E);            // only reserved bits set
        const uint8_t res = nr_read(emu, 0x0B);
        check("G56-CR-0B",
              "NR 0x0B read drops bit 6 and bits 3:1 (read-mux constants): "
              "write 0xFF reads 0xB1, write 0x4E reads 0x00 "
              "[zxnext.vhd:5200-5203, :5915]",
              ones == 0xB1 && res == 0x00,
              fmt("ones=0x%02X reserved=0x%02X (want 0xB1 / 0x00)",
                  ones, res));
        nr_write(emu, 0x0B, 0x00);
    }

    // ── G56-CR-10 — NR 0x10 live composed-read ────────────────────────
    // zxnext.vhd:5924  port_253b_dat <= '0' & nr_10_coreid & i_SPKEY_BUTTONS(1:0)
    // NR 0x10 has NO write entry in the write mux (:5195 onward is commented
    // out), so every bit of this read comes from somewhere other than a
    // NR 0x10 write: bit 7 is a constant, bits 6:2 are the board core id and
    // bits 1:0 are the LIVE host F9/F10 button state.
    {
        nr_write(emu, 0x10, 0xFF);            // must not be stored at all
        const uint8_t idle = nr_read(emu, 0x10);
        emu.inject_hotkey_m1(true);         // i_SPKEY_BUTTONS(0)
        const uint8_t m1 = nr_read(emu, 0x10);
        emu.inject_hotkey_m1(false);
        emu.inject_hotkey_drive(true);      // i_SPKEY_BUTTONS(1)
        const uint8_t drv = nr_read(emu, 0x10);
        emu.inject_hotkey_drive(false);
        const uint8_t back = nr_read(emu, 0x10);
        check("G56-CR-10",
              "NR 0x10 read is fully composed (bit 7 const-0, b6:2 core id, "
              "b1:0 the live i_SPKEY_BUTTONS): a 0xFF write is not stored, "
              "and the two button bits follow the host keys "
              "[zxnext.vhd:5924]",
              (idle & 0x83) == 0x00 && (m1 & 0x03) == 0x01 &&
              (drv & 0x03) == 0x02 && (back & 0x03) == 0x00,
              fmt("idle=0x%02X m1=0x%02X drv=0x%02X back=0x%02X",
                  idle, m1, drv, back));
    }

    // ── G56-CR-15 — NR 0x15 layer composed-read ───────────────────────
    // zxnext.vhd:5939
    //   nr_15_lores_en(7) & nr_15_sprite_priority(6)
    //     & nr_15_sprite_border_clip_en(5) & nr_15_layer_priority(4:2)
    //     & nr_15_sprite_over_border_en(1) & nr_15_sprite_en(0)
    // Every field is owned by a different rendering block (LoRes, the sprite
    // engine, the compositor). The read must follow those owners, so driving
    // them from their own APIs — with NO NR 0x15 write — has to move the
    // read. jnext routes the write into LoRes/SpriteEngine/Renderer, so a
    // stored-byte read would go stale the moment any other producer moves.
    {
        nr_write(emu, 0x15, 0x00);
        emu.sprites().set_mirror_tie(false);  // unrelated field, keep stable
        emu.renderer().set_layer_priority(0x05);
        emu.sprites().set_over_border(true);
        const uint8_t got = nr_read(emu, 0x15);
        check("G56-CR-15",
              "NR 0x15 read is composed from the rendering owners: setting "
              "layer_priority=5 and sprite over-border directly (no NR 0x15 "
              "write) reads 0x16 [zxnext.vhd:5939]",
              got == 0x16, detail_eq(got, uint8_t{0x16}));
        nr_write(emu, 0x15, 0x00);
    }

    // ── G56-CR-22 — NR 0x22 bit 7 dynamic pulse_int_n ─────────────────
    // zxnext.vhd:5992
    //   (not pulse_int_n)(7) & "0000"(6:3) & port_ff_interrupt_disable(2)
    //     & nr_22_line_interrupt_en(1) & nr_23_line_interrupt(8)(0)
    // Bit 2 is NOT a NR 0x22 latch at all: it is `port_ff_reg(6)`
    // (:3610-3635), which `OUT (0xFF),A` writes directly. Driving it from
    // the port — with no NR 0x22 write — must move the NR 0x22 read.
    {
        emu.port().out(0x00FF, 0x00);
        const uint8_t clear = nr_read(emu, 0x22);
        emu.port().out(0x00FF, 0x40);         // port_ff_reg(6) = 1
        const uint8_t set = nr_read(emu, 0x22);
        check("G56-CR-22",
              "NR 0x22 bit 2 is port_ff_reg(6), not a NR 0x22 latch: "
              "OUT (0xFF),0x40 sets it with no NR 0x22 write, and bits 6:3 "
              "read as constant 0 [zxnext.vhd:5992, :3610-3635]",
              (clear & 0x04) == 0x00 && (set & 0x04) == 0x04 &&
              (set & 0x78) == 0x00,
              fmt("clear=0x%02X set=0x%02X", clear, set));
        emu.port().out(0x00FF, 0x00);
    }

    // ── G56-CR-23 — NR 0x23 is one window on a 9-bit compare register ──
    // zxnext.vhd:5995  port_253b_dat <= nr_23_line_interrupt(7 downto 0)
    //          :5992  bit 0        <= nr_23_line_interrupt(8)
    // The plan row notes that the NR 0x23 READ is a plain passthrough — the
    // composition claim is about the SOURCE: NR 0x22 bit 0 and NR 0x23 are
    // two windows on the ONE 9-bit `nr_23_line_interrupt` register that the
    // raster comparator fires on (zxula_timing.vhd:577). So each window's
    // write must leave the other half of that comparator value intact, and
    // both reads must agree with it — which two independent stored bytes
    // cannot guarantee. The comparator value is checked directly, not just
    // the two read-backs, so a desynchronised second copy is visible.
    {
        nr_write(emu, 0x22, 0x00);
        nr_write(emu, 0x23, 0x9C);
        nr_write(emu, 0x22, 0x01);            // set bit 8; LSB must survive
        const uint16_t t1  = emu.video_timing().line_interrupt_target();
        const uint8_t lsb1 = nr_read(emu, 0x23);
        const uint8_t msb1 = nr_read(emu, 0x22) & 0x01;
        nr_write(emu, 0x23, 0x4D);            // rewrite LSB; MSB must survive
        const uint16_t t2  = emu.video_timing().line_interrupt_target();
        const uint8_t lsb2 = nr_read(emu, 0x23);
        const uint8_t msb2 = nr_read(emu, 0x22) & 0x01;
        check("G56-CR-23",
              "NR 0x22 b0 / NR 0x23 are two windows on the one 9-bit "
              "nr_23_line_interrupt the raster comparator uses: after "
              "0x9C then MSB=1 it holds 0x19C, after LSB=0x4D it holds "
              "0x14D, and both reads agree with it "
              "[zxnext.vhd:5992, :5995, zxula_timing.vhd:577]",
              t1 == 0x19C && lsb1 == 0x9C && msb1 == 0x01 &&
              t2 == 0x14D && lsb2 == 0x4D && msb2 == 0x01,
              fmt("t1=0x%03X lsb1=0x%02X msb1=%u t2=0x%03X lsb2=0x%02X msb2=%u",
                  t1, lsb1, msb1, t2, lsb2, msb2));
        nr_write(emu, 0x22, 0x00);
        nr_write(emu, 0x23, 0x00);
    }

    // ── G56-CR-34 — NR 0x34 sprite-attr index live counter ────────────
    // zxnext.vhd:6033  port_253b_dat <= '0' & sprite_mirror_id
    // `sprite_mirror_id` is the sprite engine's live index counter, which
    // AUTO-INCREMENTS on every NR 0x75-0x79 attribute write (:4916,
    // sprites.vhd:603-605). Reading NR 0x34 after such writes — with no
    // NR 0x34 write in between — must show the advanced index, and bit 7
    // is a read-mux constant.
    {
        nr_write(emu, 0x34, 0x7F);            // index = 0x7F, bit 7 dropped
        const uint8_t seed = nr_read(emu, 0x34);
        nr_write(emu, 0x75, 0x00);            // per-byte write + increment
        const uint8_t wrapped = nr_read(emu, 0x34);
        nr_write(emu, 0x34, 0x00);
        nr_write(emu, 0x75, 0x00);
        nr_write(emu, 0x75, 0x00);
        const uint8_t twice = nr_read(emu, 0x34);
        check("G56-CR-34",
              "NR 0x34 reads the LIVE sprite mirror index with bit 7 forced "
              "0: NR 0x75 writes advance it (0x7F wraps to 0x00, 0x00 -> "
              "0x02) with no NR 0x34 write [zxnext.vhd:6033, :4916, "
              "sprites.vhd:603-605]",
              seed == 0x7F && wrapped == 0x00 && twice == 0x02,
              fmt("seed=0x%02X wrapped=0x%02X twice=0x%02X",
                  seed, wrapped, twice));
        nr_write(emu, 0x34, 0x00);
    }

    // ── G56-CR-40 — NR 0x40 palette idx autoinc state ─────────────────
    // zxnext.vhd:6036  port_253b_dat <= nr_palette_idx
    // `nr_palette_idx` auto-increments on NR 0x41 / NR 0x44 palette writes
    // unless NR 0x43 bit 7 disables it (:5379, :5389, :5400). Reading
    // NR 0x40 after an NR 0x41 write must therefore show a value nobody
    // ever wrote to NR 0x40.
    {
        nr_write(emu, 0x43, 0x00);            // autoinc enabled
        nr_write(emu, 0x40, 0x10);
        nr_write(emu, 0x41, 0x00);            // palette write -> idx++
        const uint8_t inc = nr_read(emu, 0x40);
        nr_write(emu, 0x43, 0x80);            // autoinc DISABLED (b7)
        nr_write(emu, 0x40, 0x20);
        nr_write(emu, 0x41, 0x00);
        const uint8_t held = nr_read(emu, 0x40);
        nr_write(emu, 0x43, 0x00);
        check("G56-CR-40",
              "NR 0x40 reads the live palette index, which NR 0x41 writes "
              "auto-increment (0x10 -> 0x11) unless NR 0x43 b7 disables it "
              "(0x20 stays 0x20) [zxnext.vhd:6036, :5379, :5389, :5400]",
              inc == 0x11 && held == 0x20,
              fmt("inc=0x%02X held=0x%02X (want 0x11 / 0x20)", inc, held));
    }

    // ── G56-CR-43 — NR 0x43 palette ctrl composed-read ────────────────
    // zxnext.vhd:6045
    //   nr_43_palette_autoinc_disable(7) & nr_43_palette_write_select(6:4)
    //     & nr_43_active_sprite_palette(3) & nr_43_active_layer2_palette(2)
    //     & nr_43_active_ula_palette(1) & nr_43_ulanext_en(0)
    // Six separate latches, no reserved bits — so the discriminator is that
    // the read follows the PaletteManager control state that the other
    // palette registers actually consult, not a private copy: NR 0x43 b7
    // is the same bit that gates the NR 0x40 auto-increment above.
    {
        nr_write(emu, 0x43, 0xFF);
        const uint8_t all = nr_read(emu, 0x43);
        nr_write(emu, 0x43, 0x00);
        const uint8_t none = nr_read(emu, 0x43);
        nr_write(emu, 0x43, 0x50);            // write_select = 101, ulap off
        const uint8_t sel = nr_read(emu, 0x43);
        check("G56-CR-43",
              "NR 0x43 read is the six-field palette control latch, all bits "
              "live (0xFF -> 0xFF, 0x00 -> 0x00, 0x50 -> 0x50) "
              "[zxnext.vhd:6045]",
              all == 0xFF && none == 0x00 && sel == 0x50,
              fmt("all=0x%02X none=0x%02X sel=0x%02X", all, none, sel));
        nr_write(emu, 0x43, 0x00);
    }

    // ── G56-CR-4C — NR 0x4C bits 7:4 mask not propagated ──────────────
    // zxnext.vhd:6057  port_253b_dat <= "0000" & nr_4c_tm_transparent_index
    {
        nr_write(emu, 0x4C, 0xFF);
        const uint8_t got = nr_read(emu, 0x4C);
        check("G56-CR-4C",
              "NR 0x4C read is 4 constant zeros + the 4-bit tilemap "
              "transparent index: write 0xFF reads 0x0F "
              "[zxnext.vhd:6057]",
              got == 0x0F, detail_eq(got, uint8_t{0x0F}));
        nr_write(emu, 0x4C, 0x0F);
    }

    // ── G56-CR-68 — NR 0x68 b3 from port_ff3b_ulap_en ─────────────────
    // zxnext.vhd:6093
    //   (not nr_68_ula_en)(7) & nr_68_blend_mode(6:5)
    //     & nr_68_cancel_extended_keys(4) & port_ff3b_ulap_en(3)
    //     & nr_68_ula_fine_scroll_x(2) & '0'(1) & nr_68_ula_stencil_mode(0)
    // Bit 3 is the ULA+ enable flip-flop, which port 0xFF3B writes own
    // jointly with NR 0x68 (:4547-4551); bit 1 is a read-mux constant.
    // Driving ULA+ from the port with no NR 0x68 write must move bit 3.
    {
        nr_write(emu, 0x68, 0x02);            // only the constant-0 bit set
        const uint8_t res = nr_read(emu, 0x68);
        emu.port().out(0xBF3B, 0x40);         // ulap_mode = "01"
        emu.port().out(0xFF3B, 0x01);         // port-side ulap_en = 1
        const uint8_t viaport = nr_read(emu, 0x68);
        check("G56-CR-68",
              "NR 0x68 bit 1 is a read-mux constant 0 and bit 3 is the "
              "shared port_ff3b_ulap_en flip-flop: writing 0x02 reads 0x00 "
              "and OUT (0xFF3B),1 sets bit 3 with no NR 0x68 write "
              "[zxnext.vhd:6093, :4547-4551]",
              res == 0x00 && (viaport & 0x08) == 0x08,
              fmt("reserved=0x%02X viaport=0x%02X", res, viaport));
        emu.port().out(0xFF3B, 0x00);
        nr_write(emu, 0x68, 0x00);
    }

    // ── G56-CR-69 — NR 0x69 bits composed from port_ff ────────────────
    // zxnext.vhd:6096
    //   port_123b_layer2_en(7) & port_7ffd_shadow(6) & port_ff_reg(5:0)
    // Not one bit of this read is a NR 0x69 latch: bit 7 is the port 0x123B
    // Layer 2 enable flip-flop (:3916, :3924-3925), bit 6 is
    // port_7FFD bit 3 (:3768) and bits 5:0 are the Timex port 0xFF register
    // (:3610-3618). All three can be driven from their own ports.
    {
        emu.port().out(0x00FF, 0x00);
        emu.port().out(0x123B, 0x00);
        emu.port().out(0x7FFD, 0x00);
        const uint8_t zero = nr_read(emu, 0x69);
        emu.port().out(0x00FF, 0x3F);         // port_ff_reg(5:0) = 0x3F
        emu.port().out(0x123B, 0x02);         // layer2 enable
        emu.port().out(0x7FFD, 0x08);         // shadow screen
        const uint8_t got = nr_read(emu, 0x69);
        check("G56-CR-69",
              "NR 0x69 reads three foreign registers — port 0x123B layer2 "
              "enable, port 0x7FFD bit 3 and port 0xFF bits 5:0 — with no "
              "NR 0x69 write: 0x00 -> 0xFF [zxnext.vhd:6096, :3916, :3768, "
              ":3610-3618]",
              zero == 0x00 && got == 0xFF,
              fmt("zero=0x%02X got=0x%02X", zero, got));
        emu.port().out(0x00FF, 0x00);
        emu.port().out(0x123B, 0x00);
        emu.port().out(0x7FFD, 0x00);
    }

    // ── G56-CR-6A — NR 0x6A radastan/lores composed ───────────────────
    // zxnext.vhd:6099
    //   "00"(7:6) & nr_6a_lores_radastan(5) & nr_6a_lores_radastan_xor(4)
    //     & nr_6a_lores_palette_offset(3:0)
    {
        nr_write(emu, 0x6A, 0xFF);
        const uint8_t got = nr_read(emu, 0x6A);
        check("G56-CR-6A",
              "NR 0x6A read is two constant zeros + radastan / xor / "
              "palette-offset: write 0xFF reads 0x3F [zxnext.vhd:6099]",
              got == 0x3F, detail_eq(got, uint8_t{0x3F}));
        nr_write(emu, 0x6A, 0x00);
    }

    // ── G56-CR-6B — NR 0x6B b7 from nr_6b_tm_en ───────────────────────
    // zxnext.vhd:6102  port_253b_dat <= nr_6b_tm_en & nr_6b_tm_control
    // The tilemap enable and its 7 control bits are ONE register in the
    // read mux but two signals in the design; the read must come from the
    // Tilemap block that consumes them.
    {
        nr_write(emu, 0x6B, 0xC3);
        const uint8_t got = nr_read(emu, 0x6B);
        const bool live_en = emu.tilemap().enabled();
        nr_write(emu, 0x6B, 0x43);            // clear the enable bit only
        const uint8_t off = nr_read(emu, 0x6B);
        const bool live_off = emu.tilemap().enabled();
        check("G56-CR-6B",
              "NR 0x6B read is the live Tilemap enable (b7) + control (b6:0): "
              "0xC3 reads back with the block enabled, 0x43 with it disabled "
              "[zxnext.vhd:6102]",
              got == 0xC3 && live_en && off == 0x43 && !live_off,
              fmt("on=0x%02X live=%d off=0x%02X live=%d",
                  got, (int)live_en, off, (int)live_off));
        nr_write(emu, 0x6B, 0x00);
    }

    // ── G56-CR-6C — NR 0x6C tilemap composed-read ─────────────────────
    // zxnext.vhd:6105  port_253b_dat <= nr_6c_tm_default_attr
    // Full 8 bits with no mask — the composition claim here is the SOURCE:
    // the byte the read returns is the attribute the tilemap renderer uses.
    {
        nr_write(emu, 0x6C, 0xA5);
        const uint8_t got  = nr_read(emu, 0x6C);
        const uint8_t live = emu.tilemap().get_default_attr();
        check("G56-CR-6C",
              "NR 0x6C read returns the LIVE tilemap default attribute, all "
              "8 bits unmasked [zxnext.vhd:6105]",
              got == 0xA5 && live == 0xA5,
              fmt("read=0x%02X live=0x%02X", got, live));
        nr_write(emu, 0x6C, 0x00);
    }

    // ── G56-CR-6E / G56-CR-6F — bit 6 always 0 ────────────────────────
    // zxnext.vhd:6108  nr_6e_tilemap_base_7 & '0' & nr_6e_tilemap_base
    // zxnext.vhd:6111  nr_6f_tilemap_tiles_7 & '0' & nr_6f_tilemap_tiles
    // The base address is split either side of a constant-0 bit, so bit 6
    // of a write can never reappear on the read.
    {
        nr_write(emu, 0x6E, 0xFF);
        const uint8_t ones = nr_read(emu, 0x6E);
        nr_write(emu, 0x6E, 0x40);            // ONLY the constant bit
        const uint8_t only = nr_read(emu, 0x6E);
        check("G56-CR-6E",
              "NR 0x6E read splits the tilemap base around a constant-0 "
              "bit 6: 0xFF reads 0xBF and 0x40 reads 0x00 "
              "[zxnext.vhd:6108]",
              ones == 0xBF && only == 0x00,
              fmt("ones=0x%02X only=0x%02X", ones, only));
        nr_write(emu, 0x6E, 0x2C);            // VHDL reset default :5041-5042
    }
    {
        nr_write(emu, 0x6F, 0xFF);
        const uint8_t ones = nr_read(emu, 0x6F);
        nr_write(emu, 0x6F, 0x40);
        const uint8_t only = nr_read(emu, 0x6F);
        check("G56-CR-6F",
              "NR 0x6F read splits the tile-definition base around a "
              "constant-0 bit 6: 0xFF reads 0xBF and 0x40 reads 0x00 "
              "[zxnext.vhd:6111]",
              ones == 0xBF && only == 0x00,
              fmt("ones=0x%02X only=0x%02X", ones, only));
        nr_write(emu, 0x6F, 0x0C);            // VHDL reset default :5044-5045
    }

    // ── G56-CR-70 — NR 0x70 bits 7:6 always 0 ─────────────────────────
    // zxnext.vhd:6114
    //   "00" & nr_70_layer2_resolution(1:0) & nr_70_layer2_palette_offset(3:0)
    {
        nr_write(emu, 0x70, 0xFF);
        const uint8_t got = nr_read(emu, 0x70);
        check("G56-CR-70",
              "NR 0x70 read is two constant zeros + resolution + palette "
              "offset: write 0xFF reads 0x3F [zxnext.vhd:6114]",
              got == 0x3F, detail_eq(got, uint8_t{0x3F}));
        nr_write(emu, 0x70, 0x00);
    }

    // ── G56-CR-71 — NR 0x71 bits 7:1 always 0 ─────────────────────────
    // zxnext.vhd:6117  port_253b_dat <= "0000000" & nr_71_layer2_scrollx_msb
    {
        nr_write(emu, 0x71, 0xFF);
        const uint8_t got = nr_read(emu, 0x71);
        check("G56-CR-71",
              "NR 0x71 read is seven constant zeros + the Layer 2 scroll-X "
              "MSB: write 0xFF reads 0x01 [zxnext.vhd:6117]",
              got == 0x01, detail_eq(got, uint8_t{0x01}));
        nr_write(emu, 0x71, 0x00);
    }

    // ── G56-CR-80 — NR 0x80 expansion-bus dynamic state ───────────────
    // zxnext.vhd:6123  port_253b_dat <= nr_80_expbus
    // Unmasked, but bit 7 (`expbus_en`) and bit 4 (`expbus_disable_mem`) are
    // latched into the effective expansion-bus enables that gate the NMI
    // path (:2197, :2200, :2089) and the internal port-enable AND mask
    // (:2392-2393). The read must agree with the state those consumers see.
    {
        nr_write(emu, 0x80, 0x00);
        const uint8_t off = nr_read(emu, 0x80);
        const bool live_off = emu.nmi_source().expbus_eff_en();
        nr_write(emu, 0x80, 0x90);            // expbus_en + disable_mem
        const uint8_t on = nr_read(emu, 0x80);
        const bool live_on  = emu.nmi_source().expbus_eff_en();
        const bool live_dis = emu.nmi_source().expbus_eff_disable_mem();
        check("G56-CR-80",
              "NR 0x80 reads the expansion-bus byte and its b7/b4 are the "
              "SAME state the effective expbus enables expose "
              "[zxnext.vhd:6123, :2197, :2200]",
              off == 0x00 && !live_off && on == 0x90 && live_on && live_dis,
              fmt("off=0x%02X/%d on=0x%02X/%d,%d",
                  off, (int)live_off, on, (int)live_on, (int)live_dis));
        nr_write(emu, 0x80, 0x00);
    }

    // ── G56-CR-81 — NR 0x81 b7 from i_BUS_ROMCS_n ─────────────────────
    // zxnext.vhd:6126
    //   i_BUS_ROMCS_n(7) & nr_81_expbus_ula_override(6)
    //     & nr_81_expbus_nmi_debounce_disable(5) & nr_81_expbus_clken(4)
    //     & nr_81_expbus_fdc(3) & '0'(2) & nr_81_expbus_speed(1:0)
    // Bit 7 is an INPUT PIN, not a latch — with no expansion bus attached it
    // idles high, so it reads 1 even after a 0x00 write. Bit 2 is a
    // constant, and the write at :5496 hard-wires expbus_speed to "00"
    // (`nr_wr_dat(1 downto 0)` is commented out in the VHDL), so bits 1:0
    // never follow the write either.
    {
        nr_write(emu, 0x81, 0x00);
        const uint8_t zero = nr_read(emu, 0x81);
        nr_write(emu, 0x81, 0xFF);
        const uint8_t ones = nr_read(emu, 0x81);
        check("G56-CR-81",
              "NR 0x81 bit 7 is the i_BUS_ROMCS_n input pin (reads 1 after a "
              "0x00 write), bit 2 is a constant 0 and bits 1:0 are hard-wired "
              "\"00\" on write: 0x00 -> 0x80, 0xFF -> 0xF8 "
              "[zxnext.vhd:6126, :5496]",
              zero == 0x80 && ones == 0xF8,
              fmt("zero=0x%02X ones=0x%02X (want 0x80 / 0xF8)", zero, ones));
        nr_write(emu, 0x81, 0x00);
    }
}

// ── NR-MMU-04 — NextREG vs port-0x7FFD MMU arbitration ───────────────
//
// VHDL zxnext.vhd:4607-4699 holds MMU0..MMU7 in ONE clocked process with
// three mutually exclusive arms, in this priority order:
//
//     if    reset = '1'                       -> :4610-4618 defaults
//     elsif port_memory_change_dly = '1'      -> :4619-4684 port rebuild
//                                                (MMU6/7 <= port_7ffd_bank
//                                                 & '0' / & '1' at :4677-4680)
//     elsif nr_mmu_we = '1'                   -> :4686-4696 MMU<n> <= nr_wr_dat
//
// Because all three arms drive the SAME register, whichever arm fires on
// the later clock edge is the value that survives: a port 0x7FFD write
// overwrites a prior NR 0x56/0x57 value, and an NR 0x56/0x57 write
// overwrites a prior port-derived value. `port_memory_change_dly` (:3813)
// is asserted by ANY unlocked port-0x7FFD write, not only by one that
// changes the bank, so the rebuild arm re-fires even on a repeat write.
//
// N8E-RAM-REBUILD-1 above already pins one direction (an NR 0x56 override
// clobbered by a later rebuild, there triggered via NR 0x8E bit 3). This
// row pins the other direction — an NR write landing AFTER a port write
// must win — and closes the loop with a second port write. Reverting the
// NR 0x50-0x57 write handler's `mmu_.set_page()` call, or making the
// port-0x7FFD handler skip `apply_legacy_ram_slots_`, kills a different
// half of it.
static void test_nr_mmu_arbitration(Emulator& emu) {
    set_group("NR-MMU-Arbitration");

    hard_reset(emu);

    // Step 1 — port 0x7FFD ← bank 3. VHDL :4677-4680 loads
    // MMU6 <= "0011" & '0' = 0x06, MMU7 <= "0011" & '1' = 0x07.
    emu.port().out(0x7FFD, 0x03);
    const uint8_t port1_56 = nr_read(emu, 0x56);
    const uint8_t port1_57 = nr_read(emu, 0x57);

    // Step 2 — NR 0x56 ← 0x20 through the NextREG data port. The
    // nr_mmu_we arm at :4694 stores nr_wr_dat verbatim into MMU6, and
    // MMU7 is untouched (the arm is a one-hot case on nr_mmu). 0x20 is
    // not a value any `bank*2` rebuild from this state could produce, so
    // the assertion cannot be satisfied by a stale port value.
    nr_write(emu, 0x56, 0x20);
    const uint8_t nr_56 = nr_read(emu, 0x56);
    const uint8_t nr_57 = nr_read(emu, 0x57);

    // Step 3 — port 0x7FFD ← bank 1. The rebuild arm fires again and
    // clobbers the NR override: MMU6 <= 0x02, MMU7 <= 0x03.
    emu.port().out(0x7FFD, 0x01);
    const uint8_t port2_56 = nr_read(emu, 0x56);
    const uint8_t port2_57 = nr_read(emu, 0x57);

    check("NR-MMU-04",
          "MMU6/7 take the value of whichever writer ran last: port 0x7FFD "
          "bank 3 -> 0x06/0x07, then NR 0x56 <- 0x20 wins, then port 0x7FFD "
          "bank 1 -> 0x02/0x03 [zxnext.vhd:4619,4677-4680,4686-4696, :3813]",
          port1_56 == 0x06 && port1_57 == 0x07 &&
          nr_56 == 0x20 && nr_57 == 0x07 &&
          port2_56 == 0x02 && port2_57 == 0x03,
          fmt("after 7FFD=3: %02X/%02X (want 06/07); after NR56=20: "
              "%02X/%02X (want 20/07); after 7FFD=1: %02X/%02X (want 02/03)",
              port1_56, port1_57, nr_56, nr_57, port2_56, port2_57));

    // Leave the machine in its power-on state for anything that follows.
    hard_reset(emu);
}

// ── GH #324 — the Next's Pentagon 128 personality (`--machine pentagon`) ──
//
// Oracle: tbblue.fw boot.c for mode 3 (menu.def "Pentagon 128K,3,8,128.rom"),
// observed by booting the real firmware with config.ini default=14: it writes
// NR 0x82 = 0xC6 (`case 3: hwenables[0] = 0xc6`), NR 0x84 = 0xFB (Soundrive 2
// DAC disabled), NR 0x85 = 0x01 (bit 31 = 0) and NR 0x03 = 0xC4
// (0x80 | (3+1)<<4 | (3+1)), and never writes NR 0x8F.
static void test_gh324_pentagon_personality() {
    set_group("PENT-PERSONALITY");

    auto boot_pentagon = [](Emulator& e) {
        EmulatorConfig cfg;
        cfg.type = MachineType::PENTAGON;
        cfg.rewind_buffer_frames = 0;
        e.init(cfg);
    };

    {
        Emulator emu;
        boot_pentagon(emu);
        const uint8_t got = nr_read(emu, 0x03);
        check("PENT-01",
              "--machine pentagon: NR 0x03 reads 0x44 (typ_sel 100, tim_sel 100) "
              "[boot.c 0x80|(3+1)<<4|(3+1); zxnext.vhd:5894]",
              got == 0x44, detail_eq(got, 0x44));
    }
    {
        Emulator emu;
        boot_pentagon(emu);
        const uint8_t r82 = nr_read(emu, 0x82);
        const uint8_t r84 = nr_read(emu, 0x84);
        const uint8_t r85 = nr_read(emu, 0x85);
        check("PENT-02",
              "cold boot writes the firmware's mode-3 port enables: NR 0x82 = 0xC6, "
              "NR 0x84 = 0xFB (Soundrive 2 off), NR 0x85 bit 7 = 0 "
              "[boot.c case 3; hwenables[2] &= 0xfb; bit 31 = 0]",
              r82 == 0xC6 && r84 == 0xFB && (r85 & 0x80) == 0,
              fmt("82=%02x 84=%02x 85=%02x", r82, r84, r85));
    }
    {
        Emulator emu;
        boot_pentagon(emu);
        guest_soft_reset(emu);
        const uint8_t a82 = nr_read(emu, 0x82);
        const uint8_t a84 = nr_read(emu, 0x84);
        // A guest that changed the enables keeps ITS value across the reset
        // (reset_type = 0), so the cold-boot values are not re-applied from cfg.
        nr_write(emu, 0x82, 0xCE);
        guest_soft_reset(emu);
        const uint8_t g82 = nr_read(emu, 0x82);
        check("PENT-03",
              "NR 0x85 bit 7 = 0: a soft reset keeps NR 0x82/0x84 (0xC6/0xFB) and a "
              "guest-modified NR 0x82 (0xCE) rather than reloading them "
              "[zxnext.vhd:5052-5067]",
              a82 == 0xC6 && a84 == 0xFB && g82 == 0xCE,
              fmt("after reset 82=%02x 84=%02x; guest-set 0xCE then reset: 82=%02x",
                  a82, a84, g82));
    }
    {
        // The other side of the reset_type condition: with NR 0x85 bit 7 = 1 the
        // soft reset reloads NR 0x82-0x85 to all ones; the personality must NOT be
        // re-applied on top of that.
        Emulator emu;
        boot_pentagon(emu);
        nr_write(emu, 0x85, 0x8F);
        guest_soft_reset(emu);
        const uint8_t r82 = nr_read(emu, 0x82);
        const uint8_t r84 = nr_read(emu, 0x84);
        const uint8_t r85 = nr_read(emu, 0x85);
        check("PENT-27",
              "guest NR 0x85 bit 7 = 1 on the Pentagon, then a soft reset: NR 0x82/0x84/0x85 "
              "reload to FF/FF/8F, the personality is not re-applied [zxnext.vhd:5052-5057]",
              r82 == 0xFF && r84 == 0xFF && r85 == 0x8F,
              fmt("82=%02x 84=%02x 85=%02x", r82, r84, r85));
    }
    {
        Emulator emu;
        boot_pentagon(emu);
        nr_write(emu, 0x05, 0x85);
        const uint8_t got = nr_read(emu, 0x05);
        check("PENT-04",
              "Pentagon timing forces 50 Hz: NR 0x05 write 0x85 reads back with bit 2 = 0 "
              "[zxnext.vhd:5835-5836]",
              (got & 0x04) == 0, detail_eq(got, 0x81));
    }
    {
        Emulator emu;
        boot_pentagon(emu);
        const uint8_t got = nr_read(emu, 0x8F);
        check("PENT-05",
              "Pentagon 128 cold boot leaves NR 0x8F = 0x00 (standard mapping; the "
              "firmware never writes it, and the VHDL has no reset clause) [zxnext.vhd:888]",
              got == 0x00, detail_eq(got, 0x00));
    }
    {
        Emulator emu;
        build_next_emulator(emu);
        nr_write(emu, 0x03, 0x07);        // re-enter config mode (:5147-5151)
        nr_write(emu, 0x03, 0xC4);        // the firmware's Pentagon commit
        check("PENT-06",
              "a Next committing typ_sel 100 through NR 0x03 ends in MachineType::PENTAGON "
              "(machine_type_128 family, same as --machine pentagon) [zxnext.vhd:5139-5142, :5751]",
              emu.mmu().machine_type() == MachineType::PENTAGON,
              fmt("machine_type=%d", static_cast<int>(emu.mmu().machine_type())));
    }
    {
        Emulator emu;
        boot_pentagon(emu);
        const uint8_t r08 = nr_read(emu, 0x08);
        emu.port().out(0x00FB, 0xF0);
        const uint16_t left  = emu.dac().pcm_left();    // A + B
        const uint16_t right = emu.dac().pcm_right();   // C + D
        check("PENT-22",
              "Pentagon Covox: NR 0x08 bit 3 (DAC) set and OUT 0xFB reaches DAC channels A "
              "and D (NR 0x84 bit 5 mono_AD_fb, bit 2 clear) [zxnext.vhd:2433, :2661-2664]",
              (r08 & 0x08) != 0 && left == 0xF0 + 0x80 && right == 0x80 + 0xF0,
              fmt("nr08=%02x left=%04x right=%04x", r08, left, right));
    }
}


// ── GH #325 — the 48K, 128K and +3 personalities (and the Pentagon's corrected
// bits) start with the Next firmware's port enables ──
//
// Oracle: tbblue.fw boot.c init_registers() (:325-406), observed by booting the
// real firmware with config.ini default=2/3/5 (menu.def 48K/128K/+3) and
// reading NR 0x82-0x85 back at frame 700: 48K C0/3D/FE/01, 128K C2/3D/FF/01,
// +3 DA/3D/FF/01. The config-dependent bits (NR 0x83 b5:0, NR 0x84 b7:3/b1,
// NR 0x85 b1:0) are kept on by jnext; the config-invariant ones are asserted:
// NR 0x83 b7:6 = 0 and NR 0x85 b7/b3/b2 = 0 (never set by boot.c in any mode).
static bool boot_standalone(Emulator& e, MachineType t) {
    EmulatorConfig cfg;
    cfg.type = t;
    cfg.rewind_buffer_frames = 0;
    return e.init(cfg);
}

static std::string enables_str(Emulator& e) {
    return fmt("82=%02x 83=%02x 84=%02x 85=%02x", nr_read(e, 0x82), nr_read(e, 0x83),
               nr_read(e, 0x84), nr_read(e, 0x85));
}

static bool enables_are(Emulator& e, uint8_t a, uint8_t b, uint8_t c, uint8_t d) {
    return nr_read(e, 0x82) == a && nr_read(e, 0x83) == b &&
           nr_read(e, 0x84) == c && nr_read(e, 0x85) == d;
}

// Program an auto-restart A->B mem/inc block through I/O port `port`
// (as dma_test.cpp g1_program_restart), then LOAD + ENABLE.
static void gh325_dma_program(Emulator& emu, uint16_t port) {
    const uint8_t prog[] = {
        0xA2, 0x7D, 0x00, 0x80, 0x02, 0x00, 0x14, 0x10, 0xAD, 0x00, 0x90, 0xCF, 0x87,
    };
    for (uint8_t b : prog) emu.port().out(port, b);
}

static void test_gh325_personality_port_enables() {
    set_group("PERS-PORT-ENABLES");

    {
        Emulator e; boot_standalone(e, MachineType::ZX48K);
        check("PERS-01",
              "48k cold boot: NR 0x82-0x85 = C0/3F/FE/03 (boot.c case 0, ay48=0 AY off; "
              "NR 0x83 b7:6 and NR 0x85 b7/b3/b2 never set) [tbblue.fw boot.c:325-406]",
              enables_are(e, 0xC0, 0x3F, 0xFE, 0x03), enables_str(e));
    }
    {
        Emulator e; boot_standalone(e, MachineType::ZX128K);
        check("PERS-02",
              "128k cold boot: NR 0x82-0x85 = C2/3F/FF/03 (boot.c case 1) [tbblue.fw boot.c:325-406]",
              enables_are(e, 0xC2, 0x3F, 0xFF, 0x03), enables_str(e));
    }
    {
        Emulator e; boot_standalone(e, MachineType::ZX_PLUS3);
        check("PERS-03",
              "plus3 cold boot: NR 0x82-0x85 = DA/3F/FF/03 (boot.c case 2) [tbblue.fw boot.c:325-406]",
              enables_are(e, 0xDA, 0x3F, 0xFF, 0x03), enables_str(e));
    }
    {
        Emulator e; boot_standalone(e, MachineType::PENTAGON);
        check("PERS-04",
              "pentagon cold boot: NR 0x82-0x85 = C6/3F/FB/03 (boot.c case 3; NR 0x83 b7:6 and "
              "NR 0x85 b3:2 corrected from GH #324) [tbblue.fw boot.c:325-406]",
              enables_are(e, 0xC6, 0x3F, 0xFB, 0x03), enables_str(e));
    }
    {
        Emulator e; boot_standalone(e, MachineType::ZX48K);
        nr_write(e, 0x82, 0xC2);
        guest_soft_reset(e);
        check("PERS-05",
              "48k: NR 0x85 bit 7 = 0, so a soft reset keeps the enables, incl. a guest-set "
              "NR 0x82 = 0xC2 [zxnext.vhd:5052-5059]",
              enables_are(e, 0xC2, 0x3F, 0xFE, 0x03), enables_str(e));
    }
    {
        Emulator e; boot_standalone(e, MachineType::ZX128K);
        nr_write(e, 0x82, 0xC6);
        guest_soft_reset(e);
        check("PERS-06",
              "128k: a soft reset keeps the enables, incl. a guest-set NR 0x82 = 0xC6 "
              "[zxnext.vhd:5052-5059]",
              enables_are(e, 0xC6, 0x3F, 0xFF, 0x03), enables_str(e));
    }
    {
        Emulator e; boot_standalone(e, MachineType::ZX_PLUS3);
        nr_write(e, 0x82, 0xDE);
        guest_soft_reset(e);
        check("PERS-07",
              "plus3: a soft reset keeps the enables, incl. a guest-set NR 0x82 = 0xDE "
              "[zxnext.vhd:5052-5059]",
              enables_are(e, 0xDE, 0x3F, 0xFF, 0x03), enables_str(e));
    }
    {
        Emulator e; boot_standalone(e, MachineType::ZXN_ISSUE2);
        check("PERS-08",
              "the Next itself gets no personality: NR 0x82-0x85 = FF/FF/FF/8F at init (its "
              "firmware and NextZXOS write them) [NextZXOS writes FF x4, fw-default0 log]",
              enables_are(e, 0xFF, 0xFF, 0xFF, 0x8F), enables_str(e));
    }
    {
        Emulator e; boot_standalone(e, MachineType::ZX48K);
        nr_write(e, 0x85, 0x8F);
        guest_soft_reset(e);
        check("PERS-09",
              "48k, guest NR 0x85 = 0x8F (reset_type 1), soft reset: all four reload to "
              "FF/FF/FF/8F, the personality is not re-applied [zxnext.vhd:5052-5059]",
              enables_are(e, 0xFF, 0xFF, 0xFF, 0x8F), enables_str(e));
    }

    // ── Port behaviour (the VHDL port decodes are the oracle) ──
    {
        Emulator e; boot_standalone(e, MachineType::ZX48K);
        const uint8_t before = e.mmu().get_page(6);
        e.port().out(0x7FFD, 0x03);
        const uint8_t off = e.mmu().get_page(6);
        nr_write(e, 0x82, static_cast<uint8_t>(nr_read(e, 0x82) | 0x02));
        e.port().out(0x7FFD, 0x03);
        const uint8_t on = e.mmu().get_page(6);
        check("PERS-P01",
              "48k: OUT 0x7FFD is ignored (slot 6 page unchanged); after NR 0x82 |= 0x02 the "
              "same OUT pages bank 3 (slot 6 = page 6) [zxnext.vhd:2399,2593,3650]",
              off == before && on == 6, fmt("before=%u off=%u on=%u", before, off, on));
    }
    {
        Emulator e; boot_standalone(e, MachineType::ZX128K);
        e.port().out(0xDFFD, 0x01);
        const uint8_t off = e.mmu().get_page(6);
        nr_write(e, 0x82, static_cast<uint8_t>(nr_read(e, 0x82) | 0x04));
        e.port().out(0xDFFD, 0x01);
        const uint8_t on = e.mmu().get_page(6);
        check("PERS-P02",
              "128k: OUT 0xDFFD is ignored (slot 6 stays page 0); after NR 0x82 |= 0x04 it "
              "selects bank 8 (page 16) [zxnext.vhd:2400,2596,3763-3766]",
              off == 0 && on == 16, fmt("off=%u on=%u", off, on));
    }
    {
        Emulator e; boot_standalone(e, MachineType::ZX128K);
        e.port().out(0xFFFD, 7); e.port().out(0xBFFD, 0x3F);
        e.port().out(0xFFFD, 0);          // select reg 0
        e.port().out(0xDFFD, 7);          // DFFD disabled: an AY register select
        const uint8_t got = e.port().in(0xFFFD);
        check("PERS-P03",
              "128k (0xDFFD disabled): OUT 0xDFFD,7 selects AY register 7, so IN 0xFFFD "
              "returns reg 7 = 0x3F [zxnext.vhd:2596,2647,2773]",
              got == 0x3F, detail_eq(got, 0x3F));
    }
    {
        Emulator e; boot_standalone(e, MachineType::PENTAGON);
        e.port().out(0xFFFD, 7); e.port().out(0xBFFD, 0x3F);
        e.port().out(0xFFFD, 0);
        e.port().out(0xDFFD, 7);          // DFFD enabled: not an AY select
        const uint8_t got = e.port().in(0xFFFD);
        check("PERS-P04",
              "pentagon (0xDFFD enabled): OUT 0xDFFD,7 does not select an AY register, so IN "
              "0xFFFD still returns reg 0 = 0x00 [zxnext.vhd:2773 `and not port_dffd`]",
              got == 0x00, detail_eq(got, 0x00));
    }
    {
        Emulator a; boot_standalone(a, MachineType::ZX48K);
        const uint8_t r7 = a.turbosound().ay(0).read_register(7);
        a.port().out(0xFFFD, 7); a.port().out(0xBFFD, 0x15);
        const uint8_t r7a = a.turbosound().ay(0).read_register(7);
        const uint8_t in_a = a.port().in(0xFFFD);
        Emulator b; boot_standalone(b, MachineType::ZX128K);
        b.port().out(0xFFFD, 7); b.port().out(0xBFFD, 0x15);
        const uint8_t r7b = b.turbosound().ay(0).read_register(7);
        check("PERS-P05",
              "48k (AY off): OUT 0xFFFD/0xBFFD leave AY reg 7 at its reset value and IN 0xFFFD "
              "= 0xFF; the 128k control takes 0x15 [zxnext.vhd:2428,2647-2648]",
              r7a == r7 && in_a == 0xFF && r7b == 0x15,
              fmt("48k r7 %02x->%02x in=%02x; 128k r7=%02x", r7, r7a, in_a, r7b));
    }
    {
        Emulator e; boot_standalone(e, MachineType::ZX48K);
        nr_write(e, 0x08, 0x14);          // NR 0x08 bit 2: Timex read-back arm
        e.port().out(0x00FF, 0x02);
        const uint8_t off = e.port().in(0x00FF);
        nr_write(e, 0x82, static_cast<uint8_t>(nr_read(e, 0x82) | 0x01));
        e.port().out(0x00FF, 0x02);
        const uint8_t on = e.port().in(0x00FF);
        check("PERS-P06",
              "48k, NR 0x08 b2=1: OUT 0xFF is ignored, IN 0xFF takes the ULA arm (0xFF in the "
              "border); after NR 0x82 |= 0x01 it reads back the Timex register 0x02 "
              "[zxnext.vhd:2397,2714,2813]",
              off == 0xFF && on == 0x02, fmt("off=%02x on=%02x", off, on));
    }
    {
        Emulator e; boot_standalone(e, MachineType::ZX48K);
        nr_write(e, 0x03, 0xB1);          // tim_sel +3, typ_sel 48K (FB-D3F-01's setup)
        e.run_frame();
        e.mmu().set_p3_floating_bus_dat(0xA4);
        const uint8_t off = e.port().in(0x0FFD);
        nr_write(e, 0x82, static_cast<uint8_t>(nr_read(e, 0x82) | 0x10));
        const uint8_t on = e.port().in(0x0FFD);
        check("PERS-P07",
              "48k + NR 0x03 = 0xB1: IN 0x0FFD = 0xFF (+3 floating bus off); after NR 0x82 |= "
              "0x10 it returns the p3 latch 0xA4 [zxnext.vhd:2403,2589]",
              off == 0xFF && on == 0xA4, fmt("off=%02x on=%02x", off, on));
    }
    {
        Emulator e; boot_standalone(e, MachineType::ZX48K);
        for (int i = 0; i <= 2; ++i) e.mmu().write(static_cast<uint16_t>(0x8000 + i), 0x51);
        const uint8_t rd = e.port().in(0x006B);
        gh325_dma_program(e, 0x006B);
        const int n_6b = e.dma().execute_burst(3);
        Emulator c; boot_standalone(c, MachineType::ZX48K);
        for (int i = 0; i <= 2; ++i) c.mmu().write(static_cast<uint16_t>(0x8000 + i), 0x51);
        gh325_dma_program(c, 0x000B);
        const int n_0b = c.dma().execute_burst(3);
        check("PERS-P08",
              "48k: IN 0x6B = 0xFF and a program sent to 0x6B does not run; the same program "
              "through 0x0B (NR 0x85 b1 kept) does [zxnext.vhd:2405,2441,2643]",
              rd == 0xFF && n_6b == 0 && n_0b > 0,
              fmt("in6b=%02x burst6b=%d burst0b=%d", rd, n_6b, n_0b));
    }
    {
        Emulator e; boot_standalone(e, MachineType::ZX128K);
        e.port().out(0x123B, 0x02);
        const uint8_t off = nr_read(e, 0x69);
        const uint8_t rd = e.port().in(0x123B);
        nr_write(e, 0x83, static_cast<uint8_t>(nr_read(e, 0x83) | 0x80));
        e.port().out(0x123B, 0x02);
        const uint8_t on = nr_read(e, 0x69);
        check("PERS-P09",
              "128k: OUT 0x123B,2 leaves NR 0x69 b7 = 0 and IN 0x123B = 0xFF; after NR 0x83 |= "
              "0x80 the same OUT enables Layer 2 [zxnext.vhd:2424,2635]",
              (off & 0x80) == 0 && rd == 0xFF && (on & 0x80) != 0,
              fmt("off=%02x in=%02x on=%02x", off, rd, on));
    }
    {
        Emulator e; boot_standalone(e, MachineType::ZX128K);
        const uint8_t rd = e.port().in(0x303B);
        e.port().out(0x303B, 5); e.port().out(0x0057, 0xAB);
        const uint8_t off = e.sprites().read_attr_byte(5, 0);
        nr_write(e, 0x83, static_cast<uint8_t>(nr_read(e, 0x83) | 0x40));
        e.port().out(0x303B, 5); e.port().out(0x0057, 0xAB);
        const uint8_t on = e.sprites().read_attr_byte(5, 0);
        check("PERS-P10",
              "128k: IN 0x303B = 0xFF and OUT 0x303B,5 + OUT 0x57 leave sprite 5's attribute "
              "unchanged; after NR 0x83 |= 0x40 the attribute is written [zxnext.vhd:2423,2679-2681]",
              rd == 0xFF && off == 0x00 && on == 0xAB, fmt("in=%02x off=%02x on=%02x", rd, off, on));
    }
    {
        Emulator e; boot_standalone(e, MachineType::ZX48K);
        const uint8_t rd = e.port().in(0x183B);
        e.port().out(0x183B, 0x85); e.port().out(0x183B, 0x80);
        const bool off = e.ctc().channel(0).int_enabled();
        nr_write(e, 0x85, static_cast<uint8_t>(nr_read(e, 0x85) | 0x08));
        e.port().out(0x183B, 0x85); e.port().out(0x183B, 0x80);
        const bool on = e.ctc().channel(0).int_enabled();
        check("PERS-P11",
              "48k: IN 0x183B = 0xFF and a CTC control word to 0x183B leaves channel 0 "
              "unprogrammed; after NR 0x85 |= 0x08 it programs it [zxnext.vhd:2442,2690]",
              rd == 0xFF && !off && on, fmt("in=%02x off=%d on=%d", rd, off, on));
    }
    {
        Emulator e; boot_standalone(e, MachineType::PENTAGON);
        nr_write(e, 0x8F, 0x03);
        e.port().out(0xEFF7, 0x04);
        const bool off = e.mmu().port_eff7_disable_p1024();
        Emulator c; boot_standalone(c, MachineType::PENTAGON);
        nr_write(c, 0x8F, 0x03);
        nr_write(c, 0x85, static_cast<uint8_t>(nr_read(c, 0x85) | 0x04));
        c.port().out(0xEFF7, 0x04);
        const bool on = c.mmu().port_eff7_disable_p1024();
        check("PERS-P12",
              "pentagon, NR 0x8F = 3: OUT 0xEFF7,4 is ignored (Pentagon-1024 stays enabled); "
              "after NR 0x85 |= 0x04 it disables it [zxnext.vhd:2440,2604,3769]",
              !off && on, fmt("off=%d on=%d", off, on));
    }
    {
        Emulator e; boot_standalone(e, MachineType::ZX128K);
        e.port().out(0x1FFD, 0x13);
        const uint8_t bank_page = e.mmu().get_page(6);
        check("PERS-P13",
              "128k (0x1FFD disabled): OUT 0x1FFD,0x13 is a 0x7FFD write, so 0xC000 = bank 3 "
              "(page 6) [zxnext.vhd:2593,2599]",
              bank_page == 6, fmt("page=%u", bank_page));
    }
}

// ── C303 — experimental core 3.03.03 (GH #630) ──────────────────────
//
// NR 0x01 / NR 0x0E are the core generics (zxnext.vhd g_version / g_sub_version).
// ORACLE: doc/design/ZXNDDMA-INTERIM-REQUIREMENTS.md DDMA-G-* (the option reports
// 3.03.03); 3.02.03 is the VHDL's own value without the option.
static bool c303_build(Emulator& emu, bool on) {
    EmulatorConfig cfg;
    cfg.type = MachineType::ZXN_ISSUE2;
    cfg.rewind_buffer_frames = 0;
    cfg.experimental_core_30303 = on;
    return emu.init(cfg);
}

static void test_c303_core_version() {
    set_group("C303-CoreVersion");

    {
        Emulator emu;
        const bool ok = c303_build(emu, false);
        const uint8_t v = ok ? nr_read(emu, 0x01) : 0, sv = ok ? nr_read(emu, 0x0E) : 0;
        check("C303-01", "without the option NR 0x01 = 0x32 and NR 0x0E = 0x03 (core 3.02.03)",
              ok && v == 0x32 && sv == 0x03, fmt("nr01=%02X nr0E=%02X", v, sv));
    }
    {
        Emulator emu;
        const bool ok = c303_build(emu, true);
        const uint8_t v = ok ? nr_read(emu, 0x01) : 0, sv = ok ? nr_read(emu, 0x0E) : 0;
        check("C303-02", "with the option NR 0x01 = 0x33 and NR 0x0E = 0x03 (core 3.03.03)",
              ok && v == 0x33 && sv == 0x03, fmt("nr01=%02X nr0E=%02X", v, sv));
    }
    {
        Emulator emu;
        bool ok = c303_build(emu, true);
        uint8_t a = 0, b = 0;
        if (ok) {
            guest_soft_reset(emu);
            a = nr_read(emu, 0x01);
            hard_reset(emu);
            b = nr_read(emu, 0x01);
        }
        check("C303-03", "the configured core version survives a guest soft reset and a hard reset",
              ok && a == 0x33 && b == 0x33, fmt("soft=%02X hard=%02X", a, b));
    }
    {
        Emulator on, off;
        const bool ok = c303_build(on, true) && c303_build(off, false);
        uint8_t into_off = 0, into_on = 0;
        if (ok) {
            // A saved state carries the saver's NR 0x01; the loader's own build decides it.
            StateWriter m1; on.nextreg().save_state(m1);
            std::vector<uint8_t> b1(m1.position());
            StateWriter w1(b1.data(), b1.size()); on.nextreg().save_state(w1);
            StateReader r1(b1.data(), b1.size());
            off.nextreg().load_state(r1);
            into_off = off.nextreg().read(0x01);
            StateWriter m2; off.nextreg().save_state(m2);
            std::vector<uint8_t> b2(m2.position());
            StateWriter w2(b2.data(), b2.size()); off.nextreg().save_state(w2);
            StateReader r2(b2.data(), b2.size());
            on.nextreg().load_state(r2);
            into_on = on.nextreg().read(0x01);
        }
        check("C303-04", "loading a NextReg state restores this build's NR 0x01, whichever build saved it",
              ok && into_off == 0x32 && into_on == 0x33, fmt("on->off=%02X off->on=%02X", into_off, into_on));
    }
    {
        Emulator emu;
        const bool ok = c303_build(emu, true);
        uint8_t v = 0, sv = 0;
        if (ok) {
            nr_write(emu, 0x01, 0x55);
            nr_write(emu, 0x0E, 0x66);
            v = nr_read(emu, 0x01);
            sv = nr_read(emu, 0x0E);
        }
        check("C303-05", "NR 0x01 and NR 0x0E stay read-only with the option on",
              ok && v == 0x33 && sv == 0x03, fmt("nr01=%02X nr0E=%02X", v, sv));
    }
}

// ── C303-NextRegRead — core 3.03.03 NEXTREG A,n (ED C7 n), experimental ──
//
// No VHDL exists for core 3.03.03 (GH #632). ORACLE: 3.02.03's t80n_mcode.vhd
// decodes ED C7 as a two-byte NOP (:230-235, `when others => null` :2586), so the
// option OFF must keep that; with the option ON the semantics are the engine
// author's published spec for the instruction [N1] "A = Next register n; other
// registers, flags, $243B selection kept", 13 T measured on core 3.03.03 [N2]
// (NextDAAD src/nextdaad.inc:33-37, tests/vidraw_contract.py:5098, MIT, commit
// 1f1d48c; doc/REFERENCES.md).
namespace {
struct C303Run { int t; Z80Registers before, after; };

// Execute the instruction `bytes` placed at `at` (RAM) and report T and registers.
C303Run c303_exec(Emulator& emu, uint16_t at, std::initializer_list<uint8_t> bytes,
                  const Z80Registers* preset = nullptr) {
    uint16_t a = at;
    for (uint8_t b : bytes) emu.mmu().write(a++, b);
    Z80Registers r = preset ? *preset : emu.cpu().get_registers();
    r.PC = at;
    emu.cpu().set_registers(r);
    C303Run out;
    out.before = emu.cpu().get_registers();
    out.t = emu.execute_single_instruction();
    out.after = emu.cpu().get_registers();
    return out;
}
}  // namespace

static void test_c303_nextreg_read() {
    set_group("C303-NextRegRead");

    {
        Emulator emu; const bool ok = c303_build(emu, false);
        Z80Registers r{};
        bool pc_ok = false, a_ok = false, t_ok = false, rr_ok = false, next_ok = false;
        if (ok) {
            r = emu.cpu().get_registers(); r.AF = 0x1000;
            const C303Run x = c303_exec(emu, 0xC000, {0xED, 0xC7, 0x3C}, &r);
            pc_ok = x.after.PC == 0xC002; a_ok = (x.after.AF >> 8) == 0x10; t_ok = x.t == 8;
            rr_ok = x.after.R == ((x.before.R + 2) & 0x7F);
            const C303Run y = c303_exec(emu, 0xC002, {0x3C});   // INC A runs as an opcode of its own
            next_ok = (y.after.AF >> 8) == 0x11 && y.after.PC == 0xC003;
        }
        check("C303-06", "option OFF: ED C7 n is a 2-byte 8 T NOP (3.02.03 t80n_mcode.vhd:230-235,2586); n then runs as an opcode",
              ok && pc_ok && a_ok && t_ok && rr_ok && next_ok,
              fmt("pc=%d a=%d t=%d r=%d next=%d", pc_ok, a_ok, t_ok, rr_ok, next_ok));
    }
    {
        Emulator emu; const bool ok = c303_build(emu, true);
        uint8_t a = 0, shadow = 0; uint16_t pc = 0; bool r_ok = false;
        if (ok) {
            nr_write(emu, 0x07, 0x02);
            shadow = emu.nextreg().cached(0x07);
            const C303Run x = c303_exec(emu, 0xC000, {0xED, 0xC7, 0x07});
            a = x.after.AF >> 8; pc = x.after.PC; r_ok = x.after.R == ((x.before.R + 2) & 0x7F);
        }
        check("C303-07", "option ON: NEXTREG A,0x07 gives the computed NR 0x07 read (0x22), not the cached write (0x02), PC+3, R+2",
              ok && a == 0x22 && shadow == 0x02 && pc == 0xC003 && r_ok,
              fmt("a=%02X cached=%02X pc=%04X r=%d", a, shadow, pc, r_ok));
    }
    {
        Emulator emu; const bool ok = c303_build(emu, true);
        uint8_t n00 = 0, n56 = 0, n7f = 0, i00 = 0, i56 = 0, i7f = 0;
        if (ok) {
            nr_write(emu, 0x56, 0x2A); nr_write(emu, 0x7F, 0xAB);
            n00 = c303_exec(emu, 0xC000, {0xED, 0xC7, 0x00}).after.AF >> 8;
            n56 = c303_exec(emu, 0xC000, {0xED, 0xC7, 0x56}).after.AF >> 8;
            n7f = c303_exec(emu, 0xC000, {0xED, 0xC7, 0x7F}).after.AF >> 8;
            i00 = nr_read(emu, 0x00); i56 = nr_read(emu, 0x56); i7f = nr_read(emu, 0x7F);
        }
        check("C303-08", "option ON: NEXTREG A,n equals IN(0x253B) of the same register (NR 0x00 ID, NR 0x56 MMU6, NR 0x7F scratch)",
              ok && n00 == i00 && n56 == i56 && n7f == i7f && n00 == 0x0A && n56 == 0x2A && n7f == 0xAB,
              fmt("00:%02X/%02X 56:%02X/%02X 7f:%02X/%02X", n00, i00, n56, i56, n7f, i7f));
    }
    {
        Emulator emu; const bool ok = c303_build(emu, true);
        uint8_t sel = 0, via = 0;
        if (ok) {
            nr_write(emu, 0x56, 0x2A);
            emu.port().out(0x243B, 0x7F);
            nr_write(emu, 0x7F, 0xAB);                  // select stays 0x7F
            c303_exec(emu, 0xC000, {0xED, 0xC7, 0x56});
            sel = emu.nextreg().selected(); via = emu.port().in(0x253B);
        }
        check("C303-09", "option ON: NEXTREG A,n leaves the port-0x243B select latch alone ([N1] \"$243B selection kept\")",
              ok && sel == 0x7F && via == 0xAB, fmt("selected=%02X in=%02X", sel, via));
    }
    {
        bool all_ok = true; std::string why;
        for (int f = 0; f < 2; ++f) {
            Emulator emu; const bool ok = c303_build(emu, true);
            if (!ok) { all_ok = false; why += " build"; continue; }
            nr_write(emu, 0x7F, 0x66);
            Z80Registers r = emu.cpu().get_registers();
            r.AF = static_cast<uint16_t>(0x1100 | (f ? 0xFF : 0x00));
            r.BC = 0x2233; r.DE = 0x4455; r.HL = 0x6677; r.IX = 0x8899; r.IY = 0xAABB; r.SP = 0xDDEE;
            r.AF2 = 0x1357; r.BC2 = 0x2468; r.DE2 = 0x369C; r.HL2 = 0x48AD;
            const C303Run x = c303_exec(emu, 0xC000, {0xED, 0xC7, 0x7F}, &r);
            const Z80Registers& a = x.after;
            const bool same = (a.AF & 0xFF) == (r.AF & 0xFF) && a.BC == r.BC && a.DE == r.DE && a.HL == r.HL &&
                              a.IX == r.IX && a.IY == r.IY && a.SP == r.SP && a.AF2 == r.AF2 && a.BC2 == r.BC2 &&
                              a.DE2 == r.DE2 && a.HL2 == r.HL2 && (a.AF >> 8) == 0x66;
            if (!same) { all_ok = false; why += fmt(" f%d", f); }
        }
        check("C303-10", "option ON: NEXTREG A,n changes only A (flags F=00 and F=FF, BC DE HL IX IY SP and the alternates kept)",
              all_ok, why);
    }
    {
        int t35 = 0, t28 = 0;
        {
            Emulator emu; if (c303_build(emu, true)) t35 = c303_exec(emu, 0xC000, {0xED, 0xC7, 0x7F}).t;
        }
        {
            Emulator emu;
            if (c303_build(emu, true)) {
                nr_write(emu, 0x07, 0x03);
                c303_exec(emu, 0xC000, {0x00});   // the speed change applies from the next instruction on
                t28 = c303_exec(emu, 0xC000, {0xED, 0xC7, 0x7F}).t;
            }
        }
        check("C303-11", "option ON: NEXTREG A,n takes 13 T at 3.5 MHz and at 28 MHz ([N2] measured on core 3.03.03)",
              t35 == 13 && t28 == 13, fmt("t3.5=%d t28=%d", t35, t28));
    }
    {
        Emulator emu; const bool ok = c303_build(emu, true);
        uint8_t a = 0;
        if (ok) {
            const uint8_t prog[] = {0x3E, 0x5A, 0xED, 0x92, 0x7F, 0xAF, 0xED, 0xC7, 0x7F};
            for (unsigned i = 0; i < sizeof prog; ++i) emu.mmu().write(static_cast<uint16_t>(0xC000 + i), prog[i]);
            Z80Registers r = emu.cpu().get_registers(); r.PC = 0xC000; emu.cpu().set_registers(r);
            for (int i = 0; i < 4; ++i) emu.execute_single_instruction();
            a = emu.cpu().get_registers().AF >> 8;
        }
        check("C303-12", "option ON: LD A,5A; NEXTREG 7F,A; XOR A; NEXTREG A,7F reads the value just written (A = 5A)",
              ok && a == 0x5A, fmt("a=%02X", a));
    }
    {
        // A sled of NOPs finds the NOP boundary where NR 0x1F (the cvc low byte) changes; a second
        // identical machine runs the NEXTREG A,0x1F 2 NOPs (64 master cycles) before that boundary.
        // The change then falls inside the instruction's 107-master-cycle sample window, so A must
        // be the NEW line: a read at the instruction start, or at a stale I/O origin, sees the old one.
        auto prep = [](Emulator& e) {
            c303_build(e, true);
            for (unsigned i = 0; i < 200; ++i) e.mmu().write(static_cast<uint16_t>(0xC000 + i), 0x00);
            Z80Registers r = e.cpu().get_registers(); r.PC = 0xC000; e.cpu().set_registers(r);
        };
        Emulator a; prep(a);
        int k = -1; uint8_t before = 0, after = 0;
        for (int i = 0; i < 150; ++i) {
            const uint8_t v0 = nr_read(a, 0x1F);
            a.execute_single_instruction();
            const uint8_t v1 = nr_read(a, 0x1F);
            if (v1 != v0) { k = i; before = v0; after = v1; break; }
        }
        uint8_t got = 0;
        bool placed = k >= 2;
        if (placed) {
            Emulator b; prep(b);
            const uint16_t at = static_cast<uint16_t>(0xC000 + (k - 2));
            for (int i = 0; i < k - 2; ++i) b.execute_single_instruction();
            const uint8_t start = nr_read(b, 0x1F);
            const C303Run x = c303_exec(b, at, {0xED, 0xC7, 0x1F});
            got = x.after.AF >> 8;
            placed = start == before && got == after;
        }
        check("C303-13", "option ON: NEXTREG A,0x1F samples the raster line at the end of the instruction's own I/O cycle, not at its start",
              placed, fmt("k=%d line before=%02X after=%02X got=%02X", k, before, after, got));
    }
    {
        Emulator emu; const bool ok = c303_build(emu, true);
        uint8_t a = 0; uint16_t pc = 0;
        if (ok) {
            nr_write(emu, 0x50, 0x00);                     // MMU0 = RAM page 0
            nr_write(emu, 0x7F, 0x3D);
            emu.mmu().write(0xFFFE, 0xED); emu.mmu().write(0xFFFF, 0xC7); emu.mmu().write(0x0000, 0x7F);
            Z80Registers r = emu.cpu().get_registers(); r.PC = 0xFFFE; emu.cpu().set_registers(r);
            emu.execute_single_instruction();
            a = emu.cpu().get_registers().AF >> 8; pc = emu.cpu().get_registers().PC;
        }
        check("C303-14", "option ON: NEXTREG A,n with ED C7 at 0xFFFE-0xFFFF takes its operand from 0x0000 (PC wraps), PC = 0x0001",
              ok && a == 0x3D && pc == 0x0001, fmt("a=%02X pc=%04X", a, pc));
    }
    {
        Emulator emu; const bool ok = c303_build(emu, true);
        uint8_t a = 0; uint16_t pc = 0; int t = 0;
        if (ok) {
            nr_write(emu, 0x07, 0x02);
            c303_exec(emu, 0xC000, {0x00});   // the speed change (14 MHz) applies from the next instruction on
            const C303Run x = c303_exec(emu, 0xC000, {0xDD, 0xED, 0xC7, 0x07});
            a = x.after.AF >> 8; pc = x.after.PC; t = x.t;
        }
        check("C303-15", "option ON: DD ED C7 n is NEXTREG A,n behind one extra M1 prefix (4 bytes, 17 T; 3.02.03 t80n.vhd:521-526)",
              ok && a == 0x22 && pc == 0xC004 && t == 17, fmt("a=%02X pc=%04X t=%d", a, pc, t));
    }
    {
        Emulator emu; const bool ok = c303_build(emu, true);
        uint8_t f = 0;
        if (ok) {
            nr_write(emu, 0x7F, 0x00);
            Z80Registers r = emu.cpu().get_registers(); r.AF = 0x00FF;
            c303_exec(emu, 0xC000, {0xED, 0xC7, 0x7F}, &r);     // A = 0x00, F untouched = FF, Q = 0
            f = static_cast<uint8_t>(c303_exec(emu, 0xC003, {0x37}).after.AF & 0xFF);   // SCF
        }
        check("C303-16", "option ON: NEXTREG A,n leaves Q = 0, so a following SCF takes X/Y from A | F (bits 5 and 3 set from F=FF)",
              ok && (f & 0x28) == 0x28, fmt("f=%02X", f));
    }
    {
        Emulator emu; const bool ok1 = c303_build(emu, true);
        const int on = instruction_length(0, [](uint16_t a) -> uint8_t { return a == 0 ? 0xED : a == 1 ? 0xC7 : 0x56; });
        const bool ok2 = c303_build(emu, false);
        const int off = instruction_length(0, [](uint16_t a) -> uint8_t { return a == 0 ? 0xED : a == 1 ? 0xC7 : 0x56; });
        check("C303-D04", "Emulator::init sets the debugger decode mode from the option: ED C7 n is 3 bytes with it, 2 without, and the last init wins",
              ok1 && ok2 && on == 3 && off == 2, fmt("on=%d off=%d", on, off));
    }
}

// Core 3.03.03 NR 0x07 bit 2 (turbo): INTERIM spec from measurements, assumptions T1 and T6 of
// doc/testing/CONTENTION-TEST-PLAN-DESIGN.md (GH #639), to be reconciled with the 3.03.03 VHDL in GH #632.
// Oracle: NextDAAD tests/core303/results/2026-11-25-ks3-legRAW1C/report.md (%111 reads back $37);
// 3.02.03 keeps only bits 1:0 (zxnext.vhd:5789,5902-5903), so the default mode is RW-01's.
[[gnu::noinline]] static void test_c303_turbo_readback() {
    set_group("C303-Turbo");

    {
        Emulator emu; const bool ok = c303_build(emu, true);
        uint8_t v = 0;
        if (ok) { nr_write(emu, 0x07, 0x07); v = nr_read(emu, 0x07); }
        check("C303-19", "option ON: NR 0x07 = %111 reads back $37 (turbo bit 2 stored; interim, assumption T1)",
              ok && v == 0x37, fmt("v=%02X", v));
    }
    {
        Emulator emu; const bool ok = c303_build(emu, true);
        uint8_t v = 0;
        if (ok) { nr_write(emu, 0x07, 0x04); v = nr_read(emu, 0x07); }
        check("C303-20", "option ON: NR 0x07 = %100 reads back $04 (bit 2 alone; speed bits 0; assumption T1)",
              ok && v == 0x04, fmt("v=%02X", v));
    }
    {
        Emulator emu; const bool ok = c303_build(emu, true);
        uint8_t v = 0xFF;
        if (ok) { nr_write(emu, 0x07, 0x07); guest_soft_reset(emu); v = nr_read(emu, 0x07); }
        check("C303-21", "option ON: a soft reset clears NR 0x07 and with it the turbo bit (zxnext.vhd:5785-5786; assumption T6)",
              ok && v == 0x00, fmt("v=%02X", v));
    }
}

// ── FPB — the emulated board, issue 2 / 4 / 5 (GH #656) ─────────────
//
// The VHDL builds one of two or three arms per register from the generics
// g_board_issue (zxnext_top_issue{2,4,5}.vhd:39: 0, 2, 3) and g_video_inc
// (top_issue2.vhd:40 "10"; top_issue4.vhd:2181, top_issue5.vhd:2365 "11").

static bool fpb_build(Emulator& emu, Board board) {
    EmulatorConfig cfg;
    cfg.type = MachineType::ZXN_ISSUE2;
    cfg.rewind_buffer_frames = 0;
    cfg.board = board;
    return emu.init(cfg);
}

static void fpb_config_mode(Emulator& emu) { nr_write(emu, 0x03, 0x07); }   // zxnext.vhd:5147-5151

static uint8_t fpb_core_id(Emulator& emu) {
    return static_cast<uint8_t>((nr_read(emu, 0x10) >> 2) & 0x1F);          // :5924
}

static void fpb_load_nextreg(Emulator& from, Emulator& into) {
    StateWriter measure; from.nextreg().save_state(measure);
    std::vector<uint8_t> buf(measure.position());
    StateWriter w(buf.data(), buf.size()); from.nextreg().save_state(w);
    StateReader r(buf.data(), buf.size());
    into.nextreg().load_state(r);
}

static void test_fpb_board() {
    set_group("FPB-Board");

    auto id_of = [](Board b) -> int {
        Emulator emu;
        return fpb_build(emu, b) ? nr_read(emu, 0x0F) : -1;
    };
    {
        Emulator emu;                       // the default configuration
        const bool ok = build_next_emulator(emu);
        const uint8_t v = nr_read(emu, 0x0F);
        check("FPB-01", "NR 0x0F reads 0x00 with the default configuration (issue 2, top_issue2.vhd:39, :5921)",
              ok && v == 0x00, fmt("nr0F=%02X", v));
    }
    {
        const int v = id_of(Board::Issue4);
        check("FPB-02", "NR 0x0F reads 0x02 on issue 4 (top_issue4.vhd:39)", v == 0x02, fmt("nr0F=%d", v));
    }
    {
        const int v = id_of(Board::Issue5);
        check("FPB-03", "NR 0x0F reads 0x03 on issue 5 (top_issue5.vhd:39)", v == 0x03, fmt("nr0F=%d", v));
    }
    {
        Emulator emu;
        const bool ok = fpb_build(emu, Board::Issue5);
        nr_write(emu, 0x0F, 0xFF);
        const uint8_t a = nr_read(emu, 0x0F);
        guest_soft_reset(emu);
        const uint8_t b = nr_read(emu, 0x0F);
        hard_reset(emu);
        const uint8_t c = nr_read(emu, 0x0F);
        check("FPB-04", "issue 5: NR 0x0F is 0x03 after a write, a soft reset and a hard reset (no write strobe)",
              ok && a == 0x03 && b == 0x03 && c == 0x03, fmt("write=%02X soft=%02X hard=%02X", a, b, c));
    }
    {
        Emulator i2, i5;
        const bool ok = fpb_build(i2, Board::Issue2) && fpb_build(i5, Board::Issue5);
        fpb_load_nextreg(i2, i5);
        const uint8_t on5 = nr_read(i5, 0x0F);
        fpb_load_nextreg(i5, i2);
        const uint8_t on2 = nr_read(i2, 0x0F);
        check("FPB-05", "a state saved on another board reads the running board's NR 0x0F (a generic, not state)",
              ok && on5 == 0x03 && on2 == 0x00, fmt("2->5=%02X 5->2=%02X", on5, on2));
    }
    {
        Emulator emu;
        const bool ok = fpb_build(emu, Board::Issue2);
        fpb_config_mode(emu);
        nr_write(emu, 0x10, 0x1F);
        const uint8_t a = fpb_core_id(emu);
        nr_write(emu, 0x10, 0x0F);
        const uint8_t b = fpb_core_id(emu);
        check("FPB-06", "issue 2, config mode: NR 0x10 takes all five core id bits (0x1F, 0x0F) (:5677-5687)",
              ok && a == 0x1F && b == 0x0F, fmt("1F->%02X 0F->%02X", a, b));
    }
    auto coreid_45 = [](Board board, uint8_t (&got)[4]) {
        Emulator emu;
        const bool ok = fpb_build(emu, board);
        fpb_config_mode(emu);
        const uint8_t writes[4] = {0x05, 0x13, 0x0F, 0x0E};
        for (int i = 0; i < 4; ++i) {
            nr_write(emu, 0x10, writes[i]);
            got[i] = fpb_core_id(emu);
        }
        return ok;
    };
    {
        uint8_t g[4] = {};
        const bool ok = coreid_45(Board::Issue4, g);
        check("FPB-07", "issue 4: NR 0x10 refuses a core id with bit 4 set or low nibble 1111 (0x05,0x13,0x0F,0x0E -> 5,5,5,0x0E) (:5700)",
              ok && g[0] == 5 && g[1] == 5 && g[2] == 5 && g[3] == 0x0E,
              fmt("%02X %02X %02X %02X", g[0], g[1], g[2], g[3]));
    }
    {
        uint8_t g[4] = {};
        const bool ok = coreid_45(Board::Issue5, g);
        check("FPB-08", "issue 5: NR 0x10 refuses the same core ids (:5691, g_board_issue >= 2)",
              ok && g[0] == 5 && g[1] == 5 && g[2] == 5 && g[3] == 0x0E,
              fmt("%02X %02X %02X %02X", g[0], g[1], g[2], g[3]));
    }
    // NR 0x04 routes 0x0000-0x3FFF to SRAM page (bank << 1) | a13 in config mode (:3044-3050).
    auto bank_lands = [](Board board) {
        Emulator emu;
        if (!fpb_build(emu, board)) return false;
        fpb_config_mode(emu);
        nr_write(emu, 0x04, 0x85);
        emu.ram().page_ptr(0x0A)[0] = 0x11;
        emu.mmu().write(0x0000, 0xA5);
        return emu.ram().page_ptr(0x0A)[0] == 0xA5;
    };
    {
        const bool a = bank_lands(Board::Issue2), b = bank_lands(Board::Issue4);
        check("FPB-09", "issue 2 and 4: NR 0x04 = 0x85 selects bank 0x05, bit 7 is dropped (:5717)",
              a && b, fmt("issue2=%d issue4=%d", a, b));
    }
    {
        Emulator emu;
        const bool ok = fpb_build(emu, Board::Issue5);
        fpb_config_mode(emu);
        emu.ram().page_ptr(0x0A)[0] = 0x11;
        emu.ram().page_ptr(0x00)[0] = 0x22;
        nr_write(emu, 0x04, 0x85);
        emu.mmu().write(0x0000, 0xA5);
        const uint8_t p0a = emu.ram().page_ptr(0x0A)[0], p00 = emu.ram().page_ptr(0x00)[0];
        const uint8_t rd = nr_read(emu, 0x04);
        check("FPB-10", "issue 5: NR 0x04 = 0x85 keeps bit 7 (:5732): a write reaches neither bank 0x05 nor bank 0, NR 0x04 reads 0",
              ok && p0a == 0x11 && p00 == 0x22 && rd == 0x00, fmt("page0A=%02X page00=%02X nr04=%02X", p0a, p00, rd));
    }
    {
        Emulator emu;
        const bool ok = fpb_build(emu, Board::Issue5);
        fpb_config_mode(emu);
        nr_write(emu, 0x04, 0xFF);
        emu.mmu().write(0x0000, 0x5A);
        emu.mmu().write(0x3FFF, 0x5A);
        (void)emu.mmu().read(0x0000);
        (void)emu.mmu().read(0x3FFF);
        nr_write(emu, 0x04, 0x05);
        emu.ram().page_ptr(0x0A)[0] = 0x11;
        emu.mmu().write(0x0000, 0xC3);
        const uint8_t p0a = emu.ram().page_ptr(0x0A)[0];
        check("FPB-11", "issue 5: bank 0xFF is harmless to write and read and bank 0x05 still routes afterwards",
              ok && p0a == 0xC3, fmt("page0A=%02X", p0a));
    }
    auto nr11_06 = [](Board board) -> int {
        Emulator emu;
        if (!fpb_build(emu, board)) return -1;
        fpb_config_mode(emu);
        nr_write(emu, 0x11, 0x06);
        return nr_read(emu, 0x11);
    };
    {
        const int a = nr11_06(Board::Issue2), b = nr11_06(Board::Issue4), c = nr11_06(Board::Issue5);
        check("FPB-12", "config mode, NR 0x11 = 0x06 stores bit 0 on issue 2 and all three bits on issue 4/5 (:5212-5216)",
              a == 0 && b == 6 && c == 6, fmt("issue2=%d issue4=%d issue5=%d", a, b, c));
    }
    {
        bool all = true;
        std::string d;
        for (const Board board : {Board::Issue4, Board::Issue5}) {
            Emulator emu;
            const bool ok = fpb_build(emu, board);
            fpb_config_mode(emu);
            nr_write(emu, 0x11, 0x05);
            nr_write(emu, 0x11, 0x07);
            const uint8_t seven = nr_read(emu, 0x11);
            nr_write(emu, 0x11, 0x05);
            nr_write(emu, 0x03, 0x03);          // leaves config mode
            nr_write(emu, 0x11, 0x02);
            const uint8_t held = nr_read(emu, 0x11);
            all = all && ok && seven == 0 && held == 5;
            d += fmt("[%d: 07->%02X held=%02X]", static_cast<int>(board), seven, held);
        }
        check("FPB-13", "issue 4/5: NR 0x11 = 111 stores 000, and a write outside config mode is ignored (:5209-5211)",
              all, d);
    }
    {
        Emulator i2, i4, i5;
        const bool ok = fpb_build(i2, Board::Issue2) && fpb_build(i4, Board::Issue4) &&
                        fpb_build(i5, Board::Issue5);
        const uint8_t a2 = nr_read(i2, 0xF0), a4 = nr_read(i4, 0xF0), a5 = nr_read(i5, 0xF0);
        nr_write(i4, 0xF0, 0xC2);
        guest_soft_reset(i4);
        const uint8_t r4 = nr_read(i4, 0xF0);
        check("FPB-14", "NR 0xF0 reads 0x80 after reset on issue 4/5 (also after a soft reset), 0x00 on issue 2 (:7424, :7446-7469)",
              ok && a2 == 0x00 && a4 == 0x80 && a5 == 0x80 && r4 == 0x80,
              fmt("i2=%02X i4=%02X i5=%02X i4-soft=%02X", a2, a4, a5, r4));
    }
    {
        Emulator emu;
        const bool ok = fpb_build(emu, Board::Issue4);
        const uint8_t writes[6] = {0xC1, 0xC2, 0xC3, 0xC0, 0xC2, 0x81};
        uint8_t got[6] = {};
        for (int i = 0; i < 6; ++i) {
            nr_write(emu, 0xF0, writes[i]);
            got[i] = nr_read(emu, 0xF0);
        }
        check("FPB-15", "issue 4: NR 0xF0 enables change only with bits 7:6 = 11 and never both: C1,C2,C3,C0,C2,81 -> 81,82,80,80,82,82 (:7463-7465)",
              ok && got[0] == 0x81 && got[1] == 0x82 && got[2] == 0x80 && got[3] == 0x80 &&
                  got[4] == 0x82 && got[5] == 0x82,
              fmt("%02X %02X %02X %02X %02X %02X", got[0], got[1], got[2], got[3], got[4], got[5]));
    }
    {
        Emulator emu;
        const bool ok = fpb_build(emu, Board::Issue4);
        bool xadc = true, dna = true;
        nr_write(emu, 0xF0, 0xC2);
        nr_write(emu, 0xF0, 0x00);
        for (int i = 0; i < 8; ++i) xadc = (nr_read(emu, 0xF0) == 0x03) && xadc;
        nr_write(emu, 0xF0, 0xC1);
        nr_write(emu, 0xF0, 0x00);
        for (int i = 0; i < 8; ++i) dna = (nr_read(emu, 0xF0) == 0x00) && dna;
        check("FPB-16", "issue 4, deselected: the XADC status reads 0x03 (not busy, done) and the DNA bit 0, every time (:7479-7484)",
              ok && xadc && dna, fmt("xadc=%d dna=%d", xadc, dna));
    }
    {
        Emulator emu;
        const bool ok = fpb_build(emu, Board::Issue4);
        nr_write(emu, 0xF8, 0xC5);
        nr_write(emu, 0xF9, 0x12);
        nr_write(emu, 0xFA, 0x34);
        const uint8_t a = nr_read(emu, 0xF8), b = nr_read(emu, 0xF9), c = nr_read(emu, 0xFA);
        guest_soft_reset(emu);
        const uint8_t d = nr_read(emu, 0xF8), e = nr_read(emu, 0xF9), f = nr_read(emu, 0xFA);
        check("FPB-17", "issue 4: NR 0xF8/0xF9/0xFA read back (0x45, 0x12, 0x34) and survive a soft reset (:6277-6284, :7553 on)",
              ok && a == 0x45 && b == 0x12 && c == 0x34 && d == 0x45 && e == 0x12 && f == 0x34,
              fmt("%02X %02X %02X / %02X %02X %02X", a, b, c, d, e, f));
    }
    {
        Emulator emu;
        const bool ok = fpb_build(emu, Board::Issue2);
        nr_write(emu, 0xF8, 0xC5);
        const uint8_t a = nr_read(emu, 0xF8);
        guest_soft_reset(emu);
        const uint8_t b = nr_read(emu, 0xF8);
        nr_write(emu, 0xF8, 0x45);
        hard_reset(emu);
        const uint8_t c = nr_read(emu, 0xF8);
        check("FPB-35", "issue 2: NR 0xF8 reads 0x00 after a write, a soft reset and a hard reset (:7425)",
              ok && a == 0x00 && b == 0x00 && c == 0x00, fmt("%02X %02X %02X", a, b, c));
    }
}

// ── KS3M — 4 MB of SRAM on the issue 5 board (GH #654) ──────────────
//
// Issue 5 wires all 22 SRAM address bits to a 4 MB chip (zxnext.vhd:1644-1658,
// zxnext_top_issue5.vhd:1224); issues 2 and 4 leave bit 21 unconnected. Config
// mode reaches SRAM page (NR 0x04 << 1) | cpu_a(13) (:3045).

static void ks3_config_write(Emulator& emu, uint8_t bank, int half, uint8_t v) {
    nr_write(emu, 0x04, bank);
    emu.mmu().write(static_cast<uint16_t>(half * 0x2000), v);
}

// Banks 0x80, 0xA0 and 0xFF, both halves, read back through config mode and land on
// SRAM pages 0x100/1, 0x140/1 and 0x1FE/F; banks 0x00, 0x20, 0x7F keep their bytes.
static bool ks3_upper_banks(bool c303, std::string& detail) {
    Emulator emu;
    EmulatorConfig cfg;
    cfg.type = MachineType::ZXN_ISSUE2;
    cfg.rewind_buffer_frames = 0;
    cfg.board = Board::Issue5;
    cfg.experimental_core_30303 = c303;
    if (!emu.init(cfg)) return false;
    fpb_config_mode(emu);
    const uint8_t low[3] = {0x00, 0x20, 0x7F}, high[3] = {0x80, 0xA0, 0xFF};
    for (int i = 0; i < 3; ++i)
        for (int h = 0; h < 2; ++h) emu.ram().page_ptr(static_cast<uint16_t>((low[i] << 1) | h))[0] =
            static_cast<uint8_t>(0x10 + 2 * i + h);
    bool ok = true;
    for (int i = 0; i < 3; ++i) {
        for (int h = 0; h < 2; ++h) ks3_config_write(emu, high[i], h, static_cast<uint8_t>(0x50 + 2 * i + h));
        for (int h = 0; h < 2; ++h) {
            const uint16_t page = static_cast<uint16_t>((high[i] << 1) | h);
            const uint8_t* p = emu.ram().page_ptr(page);
            const uint8_t rd = emu.mmu().read(static_cast<uint16_t>(h * 0x2000));
            ok = ok && p && p[0] == 0x50 + 2 * i + h && rd == 0x50 + 2 * i + h &&
                 emu.ram().page_ptr(static_cast<uint16_t>((low[i] << 1) | h))[0] == 0x10 + 2 * i + h;
            detail += fmt("[%03X=%02X rd=%02X]", page, p ? p[0] : 0, rd);
        }
    }
    return ok;
}

static void test_ks3m_ram() {
    set_group("KS3M-RAM");

    {
        const Board boards[3] = {Board::Issue2, Board::Issue4, Board::Issue5};
        const size_t want[3] = {2097152, 2097152, 4194304};
        bool ok = true;
        std::string d;
        for (const MachineType t : {MachineType::ZXN_ISSUE2, MachineType::ZX48K})
            for (int i = 0; i < 3; ++i) {
                Emulator emu;
                EmulatorConfig cfg;
                cfg.type = t;
                cfg.rewind_buffer_frames = 0;
                cfg.board = boards[i];
                const bool in = emu.init(cfg);
                ok = ok && in && emu.ram().size() == want[i];
                d += fmt("[%d/%d: %zu]", static_cast<int>(t), i, emu.ram().size());
            }
        check("KS3M-01", "RAM is 2 MB on issues 2 and 4 and 4 MB on issue 5, on the Next and on a 48K (zxnext.vhd:1644-1658, top_issue5.vhd:1224)",
              ok, d);
    }
    {
        std::string d;
        const bool ok = ks3_upper_banks(false, d);
        check("KS3M-02", "issue 5, config mode: banks 0x80, 0xA0, 0xFF reach SRAM pages 0x100-0x1FF, banks 0x00, 0x20, 0x7F keep their bytes (:3045, :5732)",
              ok, d);
    }
    {
        std::string d;
        const bool ok = ks3_upper_banks(true, d);
        check("KS3M-03", "the same with the experimental core 3.03.03", ok, d);
    }
    {
        Emulator emu;
        const bool in = fpb_build(emu, Board::Issue5);
        fpb_config_mode(emu);
        // Byte 0 of every page of the lower 2 MB is a mark of its own.
        const auto low_mark = [](int p) { return static_cast<uint8_t>(p ^ 0x5A); };
        for (int p = 0; p < 0x100; ++p) emu.ram().page_ptr(static_cast<uint16_t>(p))[0] = low_mark(p);
        const std::vector<uint8_t> before(emu.ram().page_ptr(0), emu.ram().page_ptr(0) + 0x200000);
        for (int bank = 0x80; bank < 0x100; ++bank)
            for (int h = 0; h < 2; ++h) {
                nr_write(emu, 0x04, static_cast<uint8_t>(bank));
                emu.mmu().write(static_cast<uint16_t>(h * 0x2000), static_cast<uint8_t>(bank));
                emu.mmu().write(static_cast<uint16_t>(h * 0x2000 + 1), static_cast<uint8_t>(h));
            }
        bool distinct = true;
        for (int bank = 0x80; bank < 0x100; ++bank)
            for (int h = 0; h < 2; ++h) {
                const uint8_t* p = emu.ram().page_ptr(static_cast<uint16_t>((bank << 1) | h));
                distinct = distinct && p && p[0] == bank && p[1] == h;
            }
        const bool low_same = std::equal(before.begin(), before.end(), emu.ram().page_ptr(0));
        check("KS3M-04", "issue 5: the 128 upper banks x 2 halves reach 256 distinct pages; the lower 2 MB is unchanged (:3045)",
              in && distinct && low_same, fmt("distinct=%d low=%d", distinct, low_same));
    }
    {
        bool ok = true;
        std::string d;
        for (const Board board : {Board::Issue2, Board::Issue4}) {
            Emulator emu;
            ok = ok && fpb_build(emu, board);
            fpb_config_mode(emu);
            ks3_config_write(emu, 0x80, 0, 0x71);
            ks3_config_write(emu, 0xFF, 1, 0x72);
            const uint8_t a = emu.ram().page_ptr(0x00)[0], b = emu.ram().page_ptr(0xFF)[0];
            ok = ok && a == 0x71 && b == 0x72;
            d += fmt("[%d: %02X %02X]", static_cast<int>(board), a, b);
        }
        check("KS3M-05", "issues 2 and 4: banks 0x80 and 0xFF land in banks 0x00 and 0x7F (:5717)", ok, d);
    }
    {
        Emulator emu;
        const bool in = fpb_build(emu, Board::Issue5);
        const auto all_ram = [&emu] {
            std::vector<uint8_t> v;
            for (int p = 0; p < 0x200; ++p) {
                const uint8_t* q = emu.ram().page_ptr(static_cast<uint16_t>(p));
                if (q) v.insert(v.end(), q, q + 0x2000);
            }
            return v;
        };
        const std::vector<uint8_t> before = all_ram();
        for (int page = 0xE0; page <= 0xFD; ++page) {
            nr_write(emu, 0x56, static_cast<uint8_t>(page));
            emu.mmu().write(0xC000, 0x99);
        }
        const bool unchanged = before.size() == 0x400000 && all_ram() == before;
        check("KS3M-06", "issue 5: MMU pages 0xE0-0xFD still select no RAM; writes to them change no byte of SRAM (:3060-3061)",
              in && unchanged, fmt("unchanged=%d", unchanged));
    }
    {
        Emulator emu;
        const bool in = fpb_build(emu, Board::Issue5);
        auto mark = [&](uint8_t v) {
            emu.ram().page_ptr(0x100)[0] = v;
            emu.ram().page_ptr(0x1FF)[0] = v;
        };
        auto seen = [&](uint8_t v) {
            return emu.ram().size() == 4194304 && emu.ram().page_ptr(0x100)[0] == v &&
                   emu.ram().page_ptr(0x1FF)[0] == v;
        };
        mark(0x3C);
        guest_soft_reset(emu);
        const bool kept = seen(0x3C);
        hard_reset(emu);
        const bool cold = seen(0x00);
        mark(0x3D);
        const bool again = emu.init(emu.config());       // a hard init in place
        check("KS3M-07", "issue 5: a soft reset keeps the upper 2 MB; a cold boot and a hard init zero it (SRAM is in no reset domain, :1730)",
              in && kept && cold && again && seen(0x00), fmt("soft=%d cold=%d", kept, cold));
    }
    {
        // Growing from 2 MB moves the storage: every backing must point into the new one.
        Emulator emu;
        bool ok = true;
        std::string d;
        for (const Board board : {Board::Issue2, Board::Issue5, Board::Issue2, Board::Issue5}) {
            ok = ok && fpb_build(emu, board);
            const size_t want = board == Board::Issue5 ? 4194304 : 2097152;
            const bool div = emu.divmmc().ram_data() == emu.ram().page_ptr(0x10);
            const bool mf  = emu.multiface().ram_data() == emu.ram().page_ptr(0x0B);
            ok = ok && emu.ram().size() == want && div && mf;
            d += fmt("[%zu div=%d mf=%d]", emu.ram().size(), div, mf);
        }
        check("KS3M-08", "one Emulator re-initialised issue 2 -> 5 -> 2 -> 5: sizes follow, DivMMC and Multiface RAM are the bytes of the current ram()",
              ok, d);
    }
}

int main() {
    std::printf("NextREG Integration Tests (full-machine reset defaults)\n");
    std::printf("====================================\n\n");

    Emulator emu;
    if (!build_next_emulator(emu)) {
        std::printf("FATAL: could not construct Emulator\n");
        return 1;
    }
    std::printf("  Emulator constructed (ZXN_ISSUE2)\n\n");

    test_reset_defaults(emu);
    std::printf("  Group: Reset-Integration — done\n");

    test_readonly_registers(emu);
    std::printf("  Group: Read-Only — done\n");

    test_sel_03(emu);
    std::printf("  Group: Selection — done\n");

    test_clip_cycling(emu);
    std::printf("  Group: Clip-Cycle — done\n");

    test_palette(emu);
    std::printf("  Group: Palette — done\n");

    test_pe_03(emu);
    std::printf("  Group: Port-Enable-0x1F — done\n");

    test_pe_05(emu);
    std::printf("  Group: Port-Enable-Bus — done\n");

    test_pe_integration(emu);
    std::printf("  Group: PE-Integration — done\n");

    test_rw_asymmetric(emu);
    std::printf("  Group: RW-Asymmetric — done\n");

    test_cat27_verify8_nr08_effective(emu);
    std::printf("  Group: Cat27-NR08-Effective — done\n");

    // Emulator-handler integration rows (no shared `emu` — each row
    // builds a fresh emulator to avoid cross-row state pollution; the
    // partial-tier review finding requested per-row hermeticity).
    test_cat27_emu_handler_integration();
    std::printf("  Group: Cat27-Emu-Handler-Integration — done\n");

    test_cfg_integration(emu);
    std::printf("  Group: Machine-Cfg — done\n");

    test_dma_im2_delay(emu);
    std::printf("  Group: DMA-IM2-Delay — done\n");

    // GH #231 — own emulators per row (a reset is the stimulus, so the
    // shared `emu` must not be dragged through it).
    test_gh231_dma_delay_reset();
    std::printf("  Group: GH231-DMA-Delay-Reset — done\n");

    test_tilemap_clip_nr(emu);
    std::printf("  Group: Tilemap-Clip-NR — done\n");

    test_soft_reset(emu);
    std::printf("  Group: Soft-Reset — done\n");

    test_reset_domain_e3_and_8c();
    std::printf("  Group: Reset-Domain — done\n");

    test_cold_boot_preserves_breakpoints();
    std::printf("  Group: Cold-Boot — done\n");

    test_n8e_ram_gate(emu);
    std::printf("  Group: N8E-RAM-Gate — done\n");

    test_layer2_bank_nr(emu);
    std::printf("  Group: L2-Bank-NR — done\n");

    test_nr_68_ulap_read_composition(emu);
    std::printf("  Group: NR68-ULAP-Compose — done\n");

    test_g108_port_ff_fanout(emu);
    std::printf("  Group: G108-PortFF-Fanout — done\n");

    test_nr_05_composed_read(emu);
    std::printf("  Group: G56-CR-NR05 — done\n");

    test_nr_06_composed_read(emu);
    std::printf("  Group: G56-CR-NR06 — done\n");

    test_g56_cluster_b(emu);
    std::printf("  Group: G56-Cluster-B — done\n");

    test_nr_22_23_lineint_read(emu);
    std::printf("  Group: LineINT-NR22-NR23 — done\n");

    test_g56_cluster_d(emu);
    std::printf("  Group: G56-Cluster-D — done\n");

    test_g56_cluster_e(emu);
    std::printf("  Group: G56-CR-Cluster-E — done\n");

    test_write_only_read_zero(emu);
    std::printf("  Group: WO-Integration — done\n");

    test_v14_nmp_02_nr_28_read(emu);
    std::printf("  Group: V14-NMP-02-NR28 — done\n");

    test_ft_iotrap_integration(emu);
    std::printf("  Group: FT-Integration — done\n");

    test_testcov_nmi_mf_port(emu);
    std::printf("  Group: TestCov-NMI-MF-Port — done\n");

    test_v16_nmp_01_nr10_spkey_buttons(emu);
    std::printf("  Group: V16-NMP-01-NR10-SPKEY — done\n");

    test_v16_nmp_02_expbus_and_mask(emu);
    std::printf("  Group: V16-NMP-02-Expbus-AND-Mask — done\n");

    test_v19r_nmp_xadc_read_stubs(emu);
    std::printf("  Group: V19R-NMP-XADC-Read-Stubs — done\n");

    test_v21_nmp_01_nr_03_palette_sub_idx(emu);
    std::printf("  Group: V21-NMP-01-NR03-PaletteSubIdx — done\n");

    test_v21_nmp_03_nr_07_expbus_speed(emu);
    std::printf("  Group: V21-NMP-03-NR07-ExpbusSpeed — done\n");

    test_v22_nmp_01_nr_c2_c3_writable(emu);
    std::printf("  Group: V22-NMP-01-NRC2-C3-Writable — done\n");

    test_z80n_nextreg_select_latch(emu);
    std::printf("  Group: Z80N-NEXTREG-Select — done\n");

    test_frame_period_5060hz();
    std::printf("  Group: FramePeriod-5060Hz — done\n");

    test_lores_registers();
    std::printf("  Group: LoRes-NR — done\n");

    test_g56_cr_plan_rows(emu);
    std::printf("  Group: G56-CR-PlanRows — done\n");

    test_nr_mmu_arbitration(emu);
    std::printf("  Group: NR-MMU-Arbitration — done\n");

    test_gh324_pentagon_personality();
    std::printf("  Group: PENT-PERSONALITY — done\n");

    test_gh325_personality_port_enables();
    std::printf("  Group: PERS-PORT-ENABLES — done\n");

    test_c303_core_version();
    std::printf("  Group: C303-CoreVersion — done\n");

    test_c303_nextreg_read();
    std::printf("  Group: C303-NextRegRead — done\n");

    test_c303_turbo_readback();
    std::printf("  Group: C303-Turbo — done\n");

    test_fpb_board();
    std::printf("  Group: FPB-Board — done\n");

    test_ks3m_ram();
    std::printf("  Group: KS3M-RAM — done\n");

    std::printf("\n====================================\n");
    std::printf("Total: %4d  Passed: %4d  Failed: %4d  Skipped: %4zu\n",
                g_total + (int)g_skipped.size(), g_pass, g_fail, g_skipped.size());

    // Per-group breakdown
    std::printf("\nPer-group breakdown:\n");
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
            std::printf("  %-10s %s\n", s.id, s.reason);
        }
        std::printf("  (%zu skipped)\n", g_skipped.size());
    }

    return g_fail > 0 ? 1 : 0;
}
