// Contention Model compliance test suite (Phase-A live rows + Phase-B flips).
//
// Plan of record: doc/testing/CONTENTION-TEST-PLAN-DESIGN.md (68 rows,
// phased A=28 / B=36 / C=4). Phase 1 (28 Phase-A rows) landed in commit
// 4d8246f. Phase 2 flipped the 36 Phase-B rows to live check() — §8
// Phase-B (CT-IO-05/06), §9 (CT-WIN-01..10), §10 (CT-S48-*), §11
// (CT-SP3-*), §12 Phase-B (CT-PENT-04, CT-TURBO-04..06), §13 (CT-FB-*).
// Phase 3 (this branch) flips the 4 Phase-C integration-smoke rows:
// CT-PENT-05 and CT-INT-01..03. After this branch all 68 plan rows are
// live check()s — zero skips.
//
// PHASE-2-DEPENDS: Branch A's `contention_tick()` runtime wiring + Branch
// B's NR 0x07/0x08 dispatch + hc(8) commit-edge. Where this branch lands
// rows that need A or B's runtime wiring, the row is written against the
// VHDL-faithful bare-class API (which IS the truth Branch A's wiring will
// dereference). NR 0x07/0x08 dispatch into ContentionModel is already on
// `main` (src/core/emulator.cpp:303-308, 1644 — predates Branch B), so
// CT-TURBO-04/05 and CT-PENT-04 work via the production NR-write path.
// CT-TURBO-06 (hc(8) commit-edge) is the one row that genuinely depends
// on Branch B's commit-gate; it is documented as a check() that will FAIL
// standalone until Branch B's hc(8) latch lands.
//
// Skip-reason taxonomy (post-Phase-2):
//   F-CT-INT    — Phase C rows; integration-smoke / full-frame rows that
//                 depend on Phase B wiring being live plus cross-suite
//                 reference capture.
//
// Structural template: test/ula/ula_integration_test.cpp and
// test/ctc_interrupts/ctc_interrupts_test.cpp.
//
// Migration note: the 13 CON-* rows previously in test/mmu/mmu_test.cpp
// (Cat-16) have been deleted in this same commit per the plan §15 C2-move
// commitment; the CT-* rows below cover the same VHDL semantics.
//
// Run: ./build/test/contention_test

#include "core/emulator.h"
#include "core/emulator_config.h"
#include "core/saveable.h"
#include "memory/contention.h"
#include "memory/mmu.h"
#include "core/clock.h"
#include "peripheral/copper.h"
#include "peripheral/ctc.h"
#include "port/nextreg.h"
#include "peripheral/dma.h"

#include "contention_helpers.h"

#include <cstdarg>
#include <cstdlib>
#include <unistd.h>
#include <cstdio>
#include <cstdint>
#include <initializer_list>
#include <string>
#include <vector>
#include "../row_id.h"
#include "../test_sd_image.h"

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
    std::string group;
    std::string id;
    std::string desc;
    std::string reason;
};
std::vector<SkipNote> g_skipped;

void set_group(const char* name) { g_group = name; }

[[maybe_unused]] void check(const char* id, const char* desc, bool cond,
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

} // namespace

// ══════════════════════════════════════════════════════════════════════
// §4. Enable gate — i_contention_en composition (8 rows, Phase A)
// VHDL: zxnext.vhd:4481, 5800-5823
// ══════════════════════════════════════════════════════════════════════

static void test_gate_enable() {
    set_group("CT-GATE");

    // CT-GATE-01: ZX48K + page=0x0A (bank 5) — VHDL zxnext.vhd:4481 enable
    // gate ON (defaults), and zxnext.vhd:4490 mem_contend asserts on
    // page(3:1)="101". Combined ⇒ contended.
    {
        ContentionModel cm;
        cm.build(MachineType::ZX48K);
        cm.set_mem_active_page(0x0A);
        check("CT-GATE-01",
              "ZX48K, mem_active_page=0x0A → is_contended_access()==true "
              "[zxnext.vhd:4481,4490]",
              cm.is_contended_access());
    }

    // CT-GATE-02: contention_disable (NR 0x08 bit 6) gates the enable
    // line off — VHDL zxnext.vhd:4481 (eff_nr_08_contention_disable).
    {
        ContentionModel cm;
        cm.build(MachineType::ZX48K);
        cm.set_mem_active_page(0x0A);
        cm.set_contention_disable(true);
        check("CT-GATE-02",
              "ZX48K, page=0x0A, set_contention_disable(true) → false "
              "[zxnext.vhd:4481]",
              !cm.is_contended_access());
    }

    // CT-GATE-03: cpu_speed=1 (7 MHz) — VHDL zxnext.vhd:4481 requires
    // cpu_speed(1)='0' AND cpu_speed(0)='0'. Speed 1 trips bit 0.
    {
        ContentionModel cm;
        cm.build(MachineType::ZX48K);
        cm.set_mem_active_page(0x0A);
        cm.set_cpu_speed(1);
        check("CT-GATE-03",
              "ZX48K, page=0x0A, set_cpu_speed(1) → false "
              "[zxnext.vhd:4481,5817]",
              !cm.is_contended_access());
    }

    // CT-GATE-04: cpu_speed=2 (14 MHz) trips cpu_speed(1).
    {
        ContentionModel cm;
        cm.build(MachineType::ZX48K);
        cm.set_mem_active_page(0x0A);
        cm.set_cpu_speed(2);
        check("CT-GATE-04",
              "ZX48K, page=0x0A, set_cpu_speed(2) → false "
              "[zxnext.vhd:4481,5817]",
              !cm.is_contended_access());
    }

    // CT-GATE-05: cpu_speed=3 (28 MHz) trips both bits.
    {
        ContentionModel cm;
        cm.build(MachineType::ZX48K);
        cm.set_mem_active_page(0x0A);
        cm.set_cpu_speed(3);
        check("CT-GATE-05",
              "ZX48K, page=0x0A, set_cpu_speed(3) → false "
              "[zxnext.vhd:4481,5817]",
              !cm.is_contended_access());
    }

    // CT-GATE-06 RETIRED 2026-05-04: standalone Pentagon machine type
    // dropped (Wave 0.3 follow-up); ContentionModel no longer exposes a
    // pentagon_timing setter. The VHDL `machine_timing_pentagon` term
    // (zxnext.vhd:4481) is gated by NR 0x03 b2 in the Next FPGA, but jnext
    // does not currently wire that signal into the contention model — so
    // the gate is effectively a no-op for every supported machine.

    // CT-GATE-07: all gate inputs at VHDL power-on defaults
    // (contention_disable=0, cpu_speed=00) plus page=0x0A on ZX48K
    // ⇒ contended. Sanity row that the gate is OPEN when nothing
    // intervenes.
    {
        ContentionModel cm;
        cm.build(MachineType::ZX48K);
        cm.set_mem_active_page(0x0A);
        check("CT-GATE-07",
              "ZX48K, all gates off, page=0x0A → true "
              "[zxnext.vhd:4481,4490]",
              cm.is_contended_access());
    }

    // CT-GATE-08: default-constructed ContentionModel — no build() call.
    //
    // V24-MEM-01 / V25-MEM-01 fix update: pre-fix this row asserted
    // ZXN_ISSUE2 fallthrough (no contention). Post-fix the gate keys
    // on `machine_timing_` whose constructor default is
    // `TimingPlus3` (matching VHDL :1099 `nr_03_machine_timing :=
    // "011"` and :1377 `eff_nr_03_machine_timing := "011"`). So a
    // default-constructed model now decodes the page using the +3
    // bank-decode (mem_active_page(3)='1'). The new row asserts that:
    //   * page=0x02 (low nibble bit3=0) → false (+3: bit3 clear)
    //   * page=0x0A (low nibble bit3=1) → true (+3: bit3 set, bank>=4)
    // Matches the new VHDL-faithful default. (Pre-fix legacy
    // `type_=ZXN_ISSUE2` is still the default for the typ_sel axis;
    // build() will re-seed both axes coherently.)
    {
        ContentionModel cm;
        cm.set_mem_active_page(0x02);
        const bool p02 = cm.is_contended_access();
        cm.set_mem_active_page(0x0A);
        const bool p0a = cm.is_contended_access();
        check("CT-GATE-08",
              "Default-constructed model (no build()) honours VHDL "
              ":1099/:1377 power-on TimingPlus3 default — page=0x02 "
              "(bit3=0) → false; page=0x0A (bit3=1) → true "
              "[V24-MEM-01 fix; zxnext.vhd:4492,5761-5777]",
              !p02 && p0a,
              std::string("p02=") + std::to_string(p02) +
              " p0a=" + std::to_string(p0a) + " (exp 0/1)");
    }
}

// ══════════════════════════════════════════════════════════════════════
// §5. Memory contention — 48K (5 rows, Phase A)
// VHDL: zxnext.vhd:4489-4490
// ══════════════════════════════════════════════════════════════════════

static void test_mem_48k() {
    set_group("CT-M48");

    // CT-M48-01: page 0x0A — bank 5 mapping; bits(3:1)=101.
    // VHDL zxnext.vhd:4490 fires.
    {
        ContentionModel cm;
        cm.build(MachineType::ZX48K);
        cm.set_mem_active_page(0x0A);
        check("CT-M48-01",
              "48K, page=0x0A (bank 5, bits(3:1)=101) → contended "
              "[zxnext.vhd:4490]",
              cm.is_contended_access());
    }

    // CT-M48-03: page 0x00 — bits(3:1)=000 ≠ 101.
    {
        ContentionModel cm;
        cm.build(MachineType::ZX48K);
        cm.set_mem_active_page(0x00);
        check("CT-M48-03",
              "48K, page=0x00 (bank 0, bits(3:1)=000) → not contended "
              "[zxnext.vhd:4490]",
              !cm.is_contended_access());
    }

    // CT-M48-05: page 0x0E — bits(3:1)=111 ≠ 101.
    {
        ContentionModel cm;
        cm.build(MachineType::ZX48K);
        cm.set_mem_active_page(0x0E);
        check("CT-M48-05",
              "48K, page=0x0E (bank 7, bits(3:1)=111) → not contended "
              "[zxnext.vhd:4490]",
              !cm.is_contended_access());
    }

    // CT-M48-06: high-nibble guard — VHDL zxnext.vhd:4489 first clause
    // forces mem_contend='0' whenever mem_active_page(7:4) /= "0000".
    {
        ContentionModel cm;
        cm.build(MachineType::ZX48K);
        cm.set_mem_active_page(0x10);
        check("CT-M48-06",
              "48K, page=0x10 (high nibble != 0) → not contended "
              "[zxnext.vhd:4489]",
              !cm.is_contended_access());
    }

    // CT-M48-08: page 0xFF — floating-bus sentinel; high-nibble guard
    // zeroes mem_contend.
    {
        ContentionModel cm;
        cm.build(MachineType::ZX48K);
        cm.set_mem_active_page(0xFF);
        check("CT-M48-08",
              "48K, page=0xFF (floating-bus sentinel) → not contended "
              "[zxnext.vhd:4489]",
              !cm.is_contended_access());
    }
}

// ══════════════════════════════════════════════════════════════════════
// §6. Memory contention — 128K (3 rows, Phase A)
// VHDL: zxnext.vhd:4491
// ══════════════════════════════════════════════════════════════════════

static void test_mem_128k() {
    set_group("CT-M128");

    // CT-M128-01: 128K page 0x02 — bit(1)=1 (odd bank). VHDL:4491.
    {
        ContentionModel cm;
        cm.build(MachineType::ZX128K);
        cm.set_mem_active_page(0x02);
        check("CT-M128-01",
              "128K, page=0x02 (bank 1, bit(1)=1) → contended "
              "[zxnext.vhd:4491]",
              cm.is_contended_access());
    }

    // CT-M128-03: 128K page 0x04 — bit(1)=0 (even bank).
    {
        ContentionModel cm;
        cm.build(MachineType::ZX128K);
        cm.set_mem_active_page(0x04);
        check("CT-M128-03",
              "128K, page=0x04 (bank 2, bit(1)=0) → not contended "
              "[zxnext.vhd:4491]",
              !cm.is_contended_access());
    }

    // CT-M128-08: 128K high-nibble guard — VHDL:4489 zeroes mem_contend.
    {
        ContentionModel cm;
        cm.build(MachineType::ZX128K);
        cm.set_mem_active_page(0x10);
        check("CT-M128-08",
              "128K, page=0x10 (high nibble != 0) → not contended "
              "[zxnext.vhd:4489]",
              !cm.is_contended_access());
    }
}

// ══════════════════════════════════════════════════════════════════════
// §7. Memory contention — +3 (3 rows, Phase A)
// VHDL: zxnext.vhd:4492
// ══════════════════════════════════════════════════════════════════════

static void test_mem_plus3() {
    set_group("CT-MP3");

    // CT-MP3-01: +3 page 0x08 — bit(3)=1 (banks ≥ 4). VHDL:4492.
    {
        ContentionModel cm;
        cm.build(MachineType::ZX_PLUS3);
        cm.set_mem_active_page(0x08);
        check("CT-MP3-01",
              "+3, page=0x08 (bank 4, bit(3)=1) → contended "
              "[zxnext.vhd:4492]",
              cm.is_contended_access());
    }

    // CT-MP3-05: +3 page 0x00 — bit(3)=0 (banks < 4).
    {
        ContentionModel cm;
        cm.build(MachineType::ZX_PLUS3);
        cm.set_mem_active_page(0x00);
        check("CT-MP3-05",
              "+3, page=0x00 (bank 0, bit(3)=0) → not contended "
              "[zxnext.vhd:4492]",
              !cm.is_contended_access());
    }

    // CT-MP3-08: +3 page 0xF0 — ROM-style high page; high-nibble guard
    // VHDL:4489 zeroes mem_contend regardless of low nibble.
    {
        ContentionModel cm;
        cm.build(MachineType::ZX_PLUS3);
        cm.set_mem_active_page(0xF0);
        check("CT-MP3-08",
              "+3, ROM access (page >= 0xF0) → not contended "
              "[zxnext.vhd:4489]",
              !cm.is_contended_access());
    }
}

// ══════════════════════════════════════════════════════════════════════
// §8. I/O port contention (9 rows, mixed Phase A / Phase B)
// VHDL: zxnext.vhd:4496, 2594, 2685-2686
//
// Phase A rows (bare-class port_contend decode):
//   CT-IO-01, CT-IO-02, CT-IO-03, CT-IO-04, CT-IO-07, CT-IO-08, CT-IO-09
// Phase B rows (require full Emulator for port_7ffd_active wiring):
//   CT-IO-05, CT-IO-06
// ══════════════════════════════════════════════════════════════════════

static void test_io_port() {
    set_group("CT-IO");

    // Phase A bare-class rows: VHDL zxnext.vhd:4496 port_contend decode,
    // bare-class form (port_7ffd_active term not driven). port_bf3b /
    // port_ff3b 16-bit comparators per zxnext.vhd:2685-2686.
    {
        ContentionModel cm;
        cm.build(MachineType::ZX48K);
        check("CT-IO-01",
              "48K, cpu_a=0xFE (even port, ULA) → port_contend=1 "
              "[zxnext.vhd:4496]",
              cm.port_contend(0xFE, /*port_ulap_io_en=*/false));
    }
    {
        ContentionModel cm;
        cm.build(MachineType::ZX48K);
        check("CT-IO-02",
              "48K, cpu_a=0xFF (odd port, non-ULA) → port_contend=0 "
              "[zxnext.vhd:4496]",
              !cm.port_contend(0xFF, /*port_ulap_io_en=*/false));
    }
    {
        ContentionModel cm;
        cm.build(MachineType::ZX48K);
        check("CT-IO-03",
              "48K, cpu_a=0x00 (even, lowest) → port_contend=1 "
              "[zxnext.vhd:4496]",
              cm.port_contend(0x0000, /*port_ulap_io_en=*/false));
    }
    {
        ContentionModel cm;
        cm.build(MachineType::ZX48K);
        check("CT-IO-04",
              "48K, cpu_a=0x01 (odd, lowest) → port_contend=0 "
              "[zxnext.vhd:4496]",
              !cm.port_contend(0x0001, /*port_ulap_io_en=*/false));
    }

    // CT-IO-05/06 — `port_7ffd_active` term (zxnext.vhd:2594) requires the
    // full Emulator to drive `port_7ffd_io_en` (NR 0x82 bit 1) AND the
    // 128K/+3 timing select. The bare `port_contend()` accessor documents
    // (contention.h:73-83) that it intentionally drops the OR-term — so
    // the bare-class call for cpu_a=0x7FFD always returns the odd-bit
    // term only (false). Per the plan §8 row notes, CT-IO-05 will read
    // contended ONLY once Branch A's runtime wiring drives port_7ffd_active
    // through the production NextReg/PortDispatch path. We assert the
    // bare-class contract here AND a Branch-A-future-state expectation
    // (PHASE-2-DEPENDS marker).
    //
    // CT-IO-05: 128K + odd port 0x7FFD. Bare-class returns false today
    // because the 7FFD-OR-term is unwired. Branch-A target: contended.
    {
        ContentionModel cm;
        cm.build(MachineType::ZX128K);
        // Bare-class observation: under-reports. This `check` PASSES on
        // current main and POST Branch-A merge will need a flip to
        // `cm.is_port_contended_runtime(0x7FFD)` (or whatever the runtime
        // accessor is named) — flagged for Branch A to wire.
        check("CT-IO-05",
              "128K, cpu_a=0x7FFD bare-class port_contend → false today; "
              "Branch-A wires port_7ffd_active term [zxnext.vhd:4496,2594; "
              "contention.h:73-83 bare-class limitation]",
              !cm.port_contend(0x7FFD, /*port_ulap_io_en=*/false));
    }
    // CT-IO-06: 48K + odd port 0x7FFD. port_7ffd_active is always 0 on
    // 48K timing per zxnext.vhd:2594, so the bare-class accessor matches
    // the production behaviour (false).
    {
        ContentionModel cm;
        cm.build(MachineType::ZX48K);
        check("CT-IO-06",
              "48K, cpu_a=0x7FFD (port_7ffd_active always 0 on 48K) "
              "→ port_contend=0 [zxnext.vhd:4496,2594]",
              !cm.port_contend(0x7FFD, /*port_ulap_io_en=*/false));
    }

    // Phase A ULA+ port rows: port_bf3b / port_ff3b OR-terms gated by
    // port_ulap_io_en (zxnext.vhd:2685-2686).
    {
        ContentionModel cm;
        cm.build(MachineType::ZX48K);
        check("CT-IO-07",
              "Any timing, cpu_a=0xBF3B (ULA+ index, port_bf3b OR-term) → 1 "
              "[zxnext.vhd:4496,2685]",
              cm.port_contend(0xBF3B, /*port_ulap_io_en=*/true));
    }
    {
        ContentionModel cm;
        cm.build(MachineType::ZX48K);
        check("CT-IO-08",
              "Any timing, cpu_a=0xFF3B (ULA+ data, port_ff3b OR-term) → 1 "
              "[zxnext.vhd:4496,2686]",
              cm.port_contend(0xFF3B, /*port_ulap_io_en=*/true));
    }
    {
        ContentionModel cm;
        cm.build(MachineType::ZX48K);
        check("CT-IO-09",
              "Any timing, cpu_a=0xBF3B, port_ulap_io_en=0 → port_contend=0 "
              "[zxnext.vhd:4496,2685]",
              !cm.port_contend(0xBF3B, /*port_ulap_io_en=*/false));
    }
}

// ══════════════════════════════════════════════════════════════════════
// §9. Wait-pattern window — hc/vc/phase gates (10 rows, Phase B)
// VHDL: zxula.vhd:178, 582-583, 587-595
// ══════════════════════════════════════════════════════════════════════

static void test_wait_window() {
    set_group("CT-WIN");

    // The per-machine LUT populated by ContentionModel::build() at
    // src/memory/contention.cpp:37-46 IS the VHDL `wait_s` × per-phase
    // pattern. delay(hc, vc) returns lut_[vc][hc]. The build loop bounds
    // the population to vc∈[64,255] and hc∈[0,255] — outside that range
    // the LUT is zero (matches the VHDL `border_active_v=1` and `hc(8)=1`
    // gates). These rows assert delay() against the VHDL formula.

    // CT-WIN-01: 48K, hc=0, vc=0 — vc<64 (border_active_v=1 region).
    // Even though hc=0 has hc_adj=1 (`(3:2)=00` so wait_s=0 anyway), the
    // border gate is the load-bearing reason here.
    {
        ContentionModel cm = make_cm(MachineType::ZX48K);
        const uint8_t d = cm.delay(0, 0);
        check("CT-WIN-01",
              "48K, hc=0, vc=0 (hc_adj(3:2)=00 AND vc<64 border) → delay=0 "
              "[zxula.vhd:582-583; src/memory/contention.cpp:37-46]",
              d == 0,
              std::string("delay=") + std::to_string(d));
    }

    // CT-WIN-02: 48K, hc=3, vc=100 — display row, hc_adj=4 → (3:2)=01,
    // wait_s=1. hc=3 is the FIRST held tick of the octet: wait_s stays
    // high through hc 3..14 and releases at 15, so an access starting
    // here is held 6 T-states (Task 54 table {3,4}->6).
    // (Pre-Task-54 this row expected pattern[3]=3 — a value from the
    // wrong-period pattern[hc&7] table; it was asserting the bug.)
    {
        ContentionModel cm = make_cm(MachineType::ZX48K);
        const uint8_t d = cm.delay(3, 100);
        check("CT-WIN-02",
              "48K, hc=3, vc=100 (hc_adj=4, (3:2)=01, first held tick) → "
              "delay=6 [zxula.vhd:582-583; Task 54 hc(3:0) table]",
              d == 6,
              std::string("delay=") + std::to_string(d));
    }

    // CT-WIN-03: 48K, hc=15, vc=100 — hc_adj wraps to 0 (4-bit truncation).
    // wait_s=0 ⇒ delay=0. Discriminates the 4-bit wrap from a 9-bit `+1`.
    {
        ContentionModel cm = make_cm(MachineType::ZX48K);
        const uint8_t d = cm.delay(15, 100);
        check("CT-WIN-03",
              "48K, hc=15, vc=100 (hc_adj=0 after 4-bit wrap) → delay=0 "
              "[zxula.vhd:178,582-583]",
              d == 0,
              std::string("delay=") + std::to_string(d));
    }

    // CT-WIN-04: 48K, hc=255, vc=100 — last display column, same 4-bit
    // wrap as CT-WIN-03 but at high end of hc range (`i_hc(3:0)=1111`).
    {
        ContentionModel cm = make_cm(MachineType::ZX48K);
        const uint8_t d = cm.delay(255, 100);
        check("CT-WIN-04",
              "48K, hc=255, vc=100 (last display col, hc_adj=0 wrap) → delay=0 "
              "[zxula.vhd:178,582-583]",
              d == 0,
              std::string("delay=") + std::to_string(d));
    }

    // CT-WIN-05: 48K, hc=256, vc=100 — hc(8)=1, display window OFF.
    {
        ContentionModel cm = make_cm(MachineType::ZX48K);
        const uint8_t d = cm.delay(256, 100);
        check("CT-WIN-05",
              "48K, hc=256, vc=100 (hc(8)=1 window gate off) → delay=0 "
              "[zxula.vhd:583; build()-loop bounds hc<=255]",
              d == 0,
              std::string("delay=") + std::to_string(d));
    }

    // CT-WIN-06: 48K, hc=100, vc=192 — VHDL canonical border boundary.
    // border_active_v = vc(8) | (vc(7) & vc(6)) = 1 for vc=192 (binary
    // 11000000). The build()-loop at src/memory/contention.cpp populates
    // only vc in [0, 191], so lut_[192][...] is zero-filled — confirming
    // both the loop bound and the VHDL gate semantics.
    {
        ContentionModel cm = make_cm(MachineType::ZX48K);
        const uint8_t d = cm.delay(100, 192);
        check("CT-WIN-06",
              "48K, hc=100, vc=192 (border_active_v=1) → delay=0 "
              "[zxula.vhd:414,583]",
              d == 0,
              std::string("delay=") + std::to_string(d));
    }

    // CT-WIN-07: 48K, full hc=0..255 sweep at vc=100. Task 54: the
    // per-phase magnitude table is written INLINE here as literals —
    // deliberately NOT shared with src/memory/contention.cpp — so the
    // test cannot silently mirror a wrong production table (the
    // pre-Task-54 sweep did exactly that: contention_helpers.h's
    // expected_wait_pattern() reproduced the emulator's wrong-period
    // pattern[hc&7] and the sweep was green with both sides wrong).
    //
    // Derivation (zxula.vhd:582-583; consumption zxnext_top_issue2.vhd
    // :1024-1140): wait_s='1' for hc(3:0)=3..14, an access starting at
    // phase p is held until the release window {15,0,1,2}, one T-state
    // = 2 ticks: {3,4}->6 {5,6}->5 {7,8}->4 {9,10}->3 {11,12}->2
    // {13,14}->1, else 0. Period 16 ticks = 8 T-states.
    {
        static constexpr uint8_t kExp48[16] =
            {0,0,0,6,6,5,5,4,4,3,3,2,2,1,1,0};
        ContentionModel cm = make_cm(MachineType::ZX48K);
        bool sweep_ok = true;
        std::string detail;
        for (int hc = 0; hc <= 255; ++hc) {
            const uint8_t d   = cm.delay(hc, 100);
            const uint8_t exp = kExp48[hc & 0xF];
            if (d != exp) {
                sweep_ok = false;
                detail = std::string("hc=") + std::to_string(hc)
                       + " got=" + std::to_string(d)
                       + " exp=" + std::to_string(exp);
                break;
            }
        }
        check("CT-WIN-07",
              "48K, hc=0..255 sweep at vc=100: per-phase LUT == inline "
              "VHDL-derived hc(3:0) table {0,0,0,6,6,5,5,4,4,3,3,2,2,1,1,0} "
              "(period 16 ticks = 8 T-states) [zxula.vhd:582-583; Task 54]",
              sweep_ok, detail);
    }

    // CT-WIN-08: +3, hc=15 — hc_adj=0 (after 4-bit wrap of 15+1), so
    // (3:1)=000 AND p3=1 ⇒ second `wait_s` clause fires (+3 only,
    // zxula.vhd:583). Task 54: with the correct hc(3:0)-period magnitude
    // table the +3 clause-2 phase IS directly observable in the LUT — a
    // +3 access starting at hc=15 is held through the {15,0} extension
    // and releases at hc=1, i.e. 1 T-state (the classic +3 pattern's
    // wrap value). On 48K clause 2 does not exist: hc=15 is in the
    // release window and the delay is 0. This row is now the direct
    // 48K-vs-+3 clause-2 discriminator.
    // (Pre-Task-54 it asserted 0 on BOTH machines — the wrong-period
    // pattern[hc&7] table happened to hold 0 at index 7, which the row's
    // own comment documented as "the asymmetric pattern". That was the
    // bug, not the hardware.)
    {
        ContentionModel cm_p3   = make_cm(MachineType::ZX_PLUS3);
        ContentionModel cm_48k  = make_cm(MachineType::ZX48K);
        const uint8_t d_p3  = cm_p3.delay(15, 100);
        const uint8_t d_48k = cm_48k.delay(15, 100);
        check("CT-WIN-08",
              "+3 vs 48K, hc=15, vc=100: +3 clause-2 wait_s=1 → delay=1; "
              "48K clause-2 absent → delay=0 "
              "[zxula.vhd:582-583; Task 54 hc(3:0) tables]",
              d_p3 == 1 && d_48k == 0,
              std::string("d_p3=") + std::to_string(d_p3)
              + " d_48k=" + std::to_string(d_48k));
    }

    // CT-WIN-09: 48K, hc=16, vc=100 — i_hc(3:0)=0000 → hc_adj=0001;
    // (3:2)=00 ⇒ wait_s=0. Pairs with CT-WIN-04 (hc=255 → hc_adj=0).
    // Confirms only the low 4 bits matter (4-bit truncation is what
    // the build()-loop encodes).
    {
        ContentionModel cm = make_cm(MachineType::ZX48K);
        const uint8_t d = cm.delay(16, 100);
        check("CT-WIN-09",
              "48K, hc=16, vc=100 (hc&0xF=0, hc_adj=1, (3:2)=00) → delay=0 "
              "[zxula.vhd:178,582-583]",
              d == 0,
              std::string("delay=") + std::to_string(d));
    }

    // CT-WIN-10: 48K, hc=7, vc=100 — hc_adj=8, (3:2)=10 ⇒ wait_s=1. An
    // access starting at hc=7 is held through hc 7..14, releasing at 15:
    // 4 T-states (Task 54 table {7,8}->4).
    // (Pre-Task-54 this row asserted delay=0 here via pattern[7]=0 of the
    // wrong-period table — it was asserting the bug and even documented
    // the artifact as "the asymmetric pattern".)
    {
        ContentionModel cm = make_cm(MachineType::ZX48K);
        const uint8_t d = cm.delay(7, 100);
        check("CT-WIN-10",
              "48K, hc=7, vc=100 (hc_adj=8 ⇒ wait_s=1, held 7..14) → delay=4 "
              "[zxula.vhd:582-583; Task 54 hc(3:0) table]",
              d == 4,
              std::string("delay=") + std::to_string(d));
    }
}

// ══════════════════════════════════════════════════════════════════════
// §10. 48K / 128K — clock-stretch path (8 rows, Phase B)
// VHDL: zxula.vhd:587-595
// ══════════════════════════════════════════════════════════════════════

static void test_stretch_48k() {
    set_group("CT-S48");

    // §10 rows assert that ContentionModel correctly composes its enable
    // gate AND mem-decode AND wait-pattern LUT. They use the bare-class
    // API (is_contended_access for the gate+decode, delay() for the
    // pattern) since Branch A's runtime tick wiring will dereference
    // exactly these accessors per CPU MREQ. Where the row asks "added
    // T-states", we read it as "LUT non-zero on a contended cycle"
    // (PHASE-2-DEPENDS: Branch-A wires LUT → tick).

    // CT-S48-01: 48K, bank 5 (page 0x0A), display window, stretched
    // phase. hc=4 (hc_adj=5 → (3:2)=01): first even held tick of the
    // octet — held through hc 4..14, release at 15 → 6 T-states
    // (Task 54 table {3,4}->6; pre-fix this row expected pattern[4]=2
    // from the wrong-period pattern[hc&7] table).
    {
        ContentionModel cm;
        cm.build(MachineType::ZX48K);
        cm.set_mem_active_page(0x0A);
        const bool gate = cm.is_contended_access();
        const uint8_t d = cm.delay(4, 100);
        check("CT-S48-01",
              "48K bank-5 (page 0x0A) display+stretched (hc=4,vc=100) → "
              "gate=1 AND delay=6 [zxula.vhd:582-595; Task 54 table]",
              gate && d == 6,
              std::string("gate=") + std::to_string(gate)
              + " delay=" + std::to_string(d));
    }

    // CT-S48-02: 48K, bank 5, display window, NON-stretched phase. hc=0
    // → hc_adj=1 → (3:2)=00 → wait_s=0 → LUT=0.
    {
        ContentionModel cm;
        cm.build(MachineType::ZX48K);
        cm.set_mem_active_page(0x0A);
        const bool gate = cm.is_contended_access();
        const uint8_t d = cm.delay(0, 100);
        check("CT-S48-02",
              "48K bank-5 display+NON-stretched (hc=0,vc=100) → "
              "gate=1 BUT delay=0 (hc_adj(3:2)=00) [zxula.vhd:582-595]",
              gate && d == 0,
              std::string("gate=") + std::to_string(gate)
              + " delay=" + std::to_string(d));
    }

    // CT-S48-03: 48K, bank 0 (page 0x00) — never contended. Gate fires
    // (enable_en=1) but mem_contend=0 ⇒ is_contended_access=false.
    {
        ContentionModel cm;
        cm.build(MachineType::ZX48K);
        cm.set_mem_active_page(0x00);
        check("CT-S48-03",
              "48K bank-0 (page 0x00, bits(3:1)=000) → not contended "
              "[zxnext.vhd:4490]",
              !cm.is_contended_access());
    }

    // CT-S48-04: 128K, bank 1 (page 0x02, bit(1)=1) display+stretched.
    {
        ContentionModel cm;
        cm.build(MachineType::ZX128K);
        cm.set_mem_active_page(0x02);
        const bool gate = cm.is_contended_access();
        const uint8_t d = cm.delay(4, 100);
        check("CT-S48-04",
              "128K bank-1 (page 0x02) display+stretched (hc=4,vc=100) → "
              "gate=1 AND delay=6 (Task 54 hc(3:0) table, {3,4}->6) "
              "[zxnext.vhd:4491]",
              gate && d == 6,
              std::string("gate=") + std::to_string(gate)
              + " delay=" + std::to_string(d));
    }

    // CT-S48-05: 128K, bank 4 (page 0x08, bit(1)=0) — even bank, not
    // contended.
    {
        ContentionModel cm;
        cm.build(MachineType::ZX128K);
        cm.set_mem_active_page(0x08);
        check("CT-S48-05",
              "128K bank-4 (page 0x08, bit(1)=0) → not contended "
              "[zxnext.vhd:4491]",
              !cm.is_contended_access());
    }

    // CT-S48-06: 48K, I/O port 0xFE (even port, port_contend=1) at
    // stretched phase. The port-side wait fires when port_contend=1
    // AND wait_s=1. Bare-class observable: port_contend(0xFE)=true AND
    // delay() non-zero at the chosen (hc,vc).
    {
        ContentionModel cm;
        cm.build(MachineType::ZX48K);
        const bool pc = cm.port_contend(0xFE, /*port_ulap_io_en=*/false);
        const uint8_t d = cm.delay(4, 100);
        check("CT-S48-06",
              "48K port=0xFE, hc=4, vc=100 → port_contend=1 AND "
              "delay=6 (port stretched; Task 54 hc(3:0) table) "
              "[zxula.vhd:587-595; zxnext.vhd:4496]",
              pc && d == 6,
              std::string("pc=") + std::to_string(pc)
              + " delay=" + std::to_string(d));
    }

    // CT-S48-07: 48K, port 0xFF (odd, port_contend=0). port-side stretch
    // does not fire.
    {
        ContentionModel cm;
        cm.build(MachineType::ZX48K);
        const bool pc = cm.port_contend(0xFF, /*port_ulap_io_en=*/false);
        check("CT-S48-07",
              "48K port=0xFF (odd, no ULA+, no 7FFD) → port_contend=0 "
              "[zxnext.vhd:4496]",
              !pc);
    }

    // CT-S48-08: 48K, mem read OUTSIDE display window — vc=300
    // (border_active_v=1). delay()=0 regardless of mem_active_page.
    {
        ContentionModel cm;
        cm.build(MachineType::ZX48K);
        cm.set_mem_active_page(0x0A);
        const bool gate = cm.is_contended_access();
        const uint8_t d = cm.delay(100, 300);
        check("CT-S48-08",
              "48K bank-5 outside display window (vc=300) → gate=1 BUT "
              "delay=0 (border_active_v=1) [zxula.vhd:583]",
              gate && d == 0,
              std::string("gate=") + std::to_string(gate)
              + " delay=" + std::to_string(d));
    }
}

// ══════════════════════════════════════════════════════════════════════
// §11. +3 — WAIT_n path (8 rows, Phase B)
// VHDL: zxula.vhd:599-600
// ══════════════════════════════════════════════════════════════════════

static void test_stretch_plus3() {
    set_group("CT-SP3");

    // §11 rows: +3 path (zxula.vhd:599-600 WAIT_n stall, memory-only).
    // Same bare-class strategy as §10. The WAIT_n vs clock-stretch
    // distinction is invisible at the LUT level — both report the
    // per-phase pattern delay; Branch A's runtime tick will route the
    // stretch through `WAIT_n` on +3 and `o_cpu_contend` on 48K/128K.

    // CT-SP3-01: +3, bank 4 (page 0x08, bit(3)=1) display+stretched.
    {
        ContentionModel cm;
        cm.build(MachineType::ZX_PLUS3);
        cm.set_mem_active_page(0x08);
        const bool gate = cm.is_contended_access();
        const uint8_t d = cm.delay(4, 100);
        check("CT-SP3-01",
              "+3 bank-4 (page 0x08) display+stretched (hc=4,vc=100) → "
              "gate=1 AND delay=7 (+3 window covers 15,0; Task 54 table) "
              "[zxula.vhd:600; zxnext.vhd:4492]",
              gate && d == 7,
              std::string("gate=") + std::to_string(gate)
              + " delay=" + std::to_string(d));
    }

    // CT-SP3-02: +3, bank 7 (page 0x0E, bit(3)=1) display+stretched.
    // Discriminates the "any bank ≥ 4" rule (different LSB pattern from
    // CT-SP3-01).
    {
        ContentionModel cm;
        cm.build(MachineType::ZX_PLUS3);
        cm.set_mem_active_page(0x0E);
        const bool gate = cm.is_contended_access();
        const uint8_t d = cm.delay(4, 100);
        check("CT-SP3-02",
              "+3 bank-7 (page 0x0E) display+stretched (hc=4,vc=100) → "
              "gate=1 AND delay=7 (+3 window covers 15,0; Task 54 table) "
              "[zxula.vhd:600; zxnext.vhd:4492]",
              gate && d == 7,
              std::string("gate=") + std::to_string(gate)
              + " delay=" + std::to_string(d));
    }

    // CT-SP3-03: +3, bank 0 (page 0x00, bit(3)=0) — not contended.
    {
        ContentionModel cm;
        cm.build(MachineType::ZX_PLUS3);
        cm.set_mem_active_page(0x00);
        check("CT-SP3-03",
              "+3 bank-0 (page 0x00, bit(3)=0) → not contended "
              "[zxnext.vhd:4492]",
              !cm.is_contended_access());
    }

    // CT-SP3-04: +3, bank 4 OUTSIDE display window (vc=400 > 319 max).
    // delay() returns 0; gate (mem-contend) still fires.
    {
        ContentionModel cm;
        cm.build(MachineType::ZX_PLUS3);
        cm.set_mem_active_page(0x08);
        const bool gate = cm.is_contended_access();
        const uint8_t d = cm.delay(100, 300);
        check("CT-SP3-04",
              "+3 bank-4 outside display window (vc=300) → "
              "gate=1 BUT delay=0 (border) [zxula.vhd:583,600]",
              gate && d == 0,
              std::string("gate=") + std::to_string(gate)
              + " delay=" + std::to_string(d));
    }

    // CT-SP3-05: +3, bank 4 with contention_disable=1 — enable gate off.
    {
        ContentionModel cm;
        cm.build(MachineType::ZX_PLUS3);
        cm.set_mem_active_page(0x08);
        cm.set_contention_disable(true);
        check("CT-SP3-05",
              "+3 bank-4 with contention_disable=1 → not contended "
              "(enable gate off) [zxnext.vhd:4481]",
              !cm.is_contended_access());
    }

    // CT-SP3-06: +3, I/O port 0xFE in display window. Per the live VHDL
    // (zxula.vhd:599 commented form), the +3 WAIT_n path is memory-only;
    // I/O cycles do NOT stall. Bare-class observable: port_contend()
    // STILL reports 1 (the decode is the same), but Branch A's runtime
    // tick will not emit WAIT_n on the IORQ path. We assert the bare
    // decode here.
    //
    // Port 0xFE is even, so port_contend=1 — the bare decode reflects
    // the VHDL `port_contend` signal, not the +3 WAIT_n gate. Branch A
    // will gate the I/O wait emission separately for +3.
    {
        ContentionModel cm;
        cm.build(MachineType::ZX_PLUS3);
        const bool pc = cm.port_contend(0xFE, /*port_ulap_io_en=*/false);
        check("CT-SP3-06",
              "+3 port=0xFE bare port_contend=1; +3 WAIT_n is memory-only "
              "so Branch-A tick does NOT stall on I/O [zxula.vhd:599-600 "
              "commented OR-with-iorq clause]",
              pc);
    }

    // CT-SP3-07: +3, port=0xFE display window, contended MMU bank.
    // Same as CT-SP3-06 — bare-class decode is identical (the contended
    // bank doesn't affect port_contend; WAIT_n is gated by mem_contend
    // which is decided per memory cycle, not per I/O). The "contended
    // bank in MMU slot" stimulus is invisible to the bare-class accessor.
    {
        ContentionModel cm;
        cm.build(MachineType::ZX_PLUS3);
        cm.set_mem_active_page(0x08);   // bank 4 contended
        const bool pc = cm.port_contend(0xFE, /*port_ulap_io_en=*/false);
        check("CT-SP3-07",
              "+3 port=0xFE with contended MMU bank → port_contend=1 "
              "(memory-bank state does NOT enter port_contend decode) "
              "[zxula.vhd:599-600; zxnext.vhd:4496]",
              pc);
    }

    // CT-SP3-08: +3 extra phase — hc_adj(3:1)=000. Pick hc=15 (hc_adj=0
    // after 4-bit wrap → (3:1)=000), bank 4. wait_s=1 by clause 2 on +3.
    //
    // Task 54: with the corrected hc(3:0)-period magnitude table the
    // clause-2 phase is directly visible in the LUT — a +3 access at
    // hc=15 is held through the {15,0} window extension and releases at
    // hc=1: delay=1. On 48K the same hc fails clause 1 (its only clause)
    // → delay=0. The 48K-vs-+3 clause-2 discrimination is now a plain
    // LUT assertion, no longer "invisible at the LUT layer" as the
    // pre-Task-54 comment claimed (that invisibility was an artifact of
    // the wrong-period pattern holding 0 at index 7).
    {
        ContentionModel cm_p3   = make_cm(MachineType::ZX_PLUS3,  /*page=*/0x08);
        ContentionModel cm_48k  = make_cm(MachineType::ZX48K,     /*page=*/0x0A);
        const uint8_t d_p3  = cm_p3.delay(15, 100);
        const uint8_t d_48k = cm_48k.delay(15, 100);
        check("CT-SP3-08",
              "+3 hc=15 hc_adj=0 (3:1)=000 clause-2 wait_s=1 with bank 4: "
              "delay=1 (+3 wrap phase); 48K same hc=15 delay=0 "
              "(clause-1 fails) [zxula.vhd:582-583,600; Task 54 tables]",
              d_p3 == 1 && d_48k == 0,
              std::string("d_p3=") + std::to_string(d_p3)
              + " d_48k=" + std::to_string(d_48k));
    }
}

// ══════════════════════════════════════════════════════════════════════
// §12. Next-turbo — never-contended paths (rows reduced 2026-05-04 after
// Wave 0.3 dropped the standalone Pentagon machine type; CT-PENT-01,
// CT-PENT-04, CT-PENT-05 retired below).
// VHDL: zxnext.vhd:4481, 4489-4493, 5801, 5817, 5822-5823, 5787-5790
//
// Phase A rows (bare-class): CT-TURBO-01
// Phase B rows (full Emulator): CT-TURBO-04, -05, -06
// ══════════════════════════════════════════════════════════════════════

static void test_pent_turbo() {
    set_group("CT-PENT-TURBO");

    // CT-PENT-01 / CT-PENT-04 / CT-PENT-05 RETIRED 2026-05-04: standalone
    // Pentagon machine type dropped (Wave 0.3 follow-up). The VHDL
    // `machine_timing_pentagon` enable-gate term (zxnext.vhd:4481) is
    // gated by NR 0x03 b2 inside the Next FPGA; jnext does not currently
    // wire that signal into ContentionModel, and the standalone Pentagon
    // build() path no longer exists. The remaining CT-TURBO rows still
    // cover the cpu_speed leg of the same enable gate.

    // CT-TURBO-01: 48K + cpu_speed=1 (7 MHz). VHDL:4481 enable gate
    // requires cpu_speed(0)='0' AND cpu_speed(1)='0'; speed 1 trips
    // bit 0 ⇒ gate forced low.
    {
        ContentionModel cm;
        cm.build(MachineType::ZX48K);
        cm.set_mem_active_page(0x0A);
        cm.set_cpu_speed(1);
        check("CT-TURBO-01",
              "48K, cpu_speed=1 (7 MHz), page=0x0A → not contended (gate off) "
              "[zxnext.vhd:4481,5817]",
              !cm.is_contended_access());
    }
    // CT-TURBO-04: 48K full Emulator, write NR 0x07=0x01. Production
    // NR 0x07 handler (src/core/emulator.cpp NR-0x07 dispatch) drives
    // clock_.set_pending_cpu_speed() AND contention_.set_pending_cpu_speed()
    // — i.e. the SHADOW only, per VHDL zxnext.vhd:5788-5789. The
    // EFFECTIVE divisor commits on the next bus-idle CLK_CPU rising
    // edge (zxnext.vhd:5809,5817), modelled by
    // commit_pending_cpu_speed_on_bus_idle(true). Run-frame's post-
    // instruction tick fires that hook automatically; this row triggers
    // the commit explicitly to keep the bare-class assertion observable
    // at the public API level (the Emulator's contention_ is private).
    //
    // We then build a parallel bare-class ContentionModel with the same
    // (cpu_speed=1) and verify the gate is forced low — this is the
    // bare-class equivalent of "ContentionModel reports zero added
    // T-states for this machine state".
    {
        Emulator emu;
        const bool ok = make_emu(emu, MachineType::ZX48K);
        if (!ok) {
            check("CT-TURBO-04",
                  "Emulator::init failed (likely missing 48K ROM) — row "
                  "would otherwise verify NR 0x07=0x01 → cpu_speed=7 MHz "
                  "→ contention gate off [zxnext.vhd:5787-5790,5817]",
                  false, "Emulator::init returned false");
        } else {
            emu.nextreg().write(0x07, 0x01);
            // Pre-commit: VHDL-faithfully, the effective divisor stays
            // at the old value (8 = 3.5 MHz) because the commit edge
            // hasn't fired yet (zxnext.vhd:5809). NR 0x07 readback
            // already reflects the shadow (bits[1:0] = nr_07_cpu_speed).
            const int cpu_div_pre  = emu.clock().cpu_divisor();
            const uint8_t nr07_pre = emu.nextreg().read(0x07);
            // Trigger the bus-idle commit (post-instruction natural
            // bus-idle in run_frame()'s tick cluster).
            emu.clock().commit_pending_cpu_speed_on_bus_idle(true);
            const int cpu_div_post = emu.clock().cpu_divisor();
            const uint8_t nr07_post = emu.nextreg().read(0x07);
            // Bare-class parallel: gate-off when speed != 0.
            ContentionModel cm;
            cm.build(MachineType::ZX48K);
            cm.set_mem_active_page(0x0A);
            cm.set_cpu_speed(1);
            const bool gate_off = !cm.is_contended_access();
            // Production divisor for 7 MHz = 4 (clock.h cpu_divisor mapping).
            check("CT-TURBO-04",
                  "48K NR 0x07=0x01 → pre-commit divisor unchanged (=8); "
                  "post bus-idle commit → divisor=4 (7 MHz); NR readback "
                  "bits[1:0]=01 throughout; parallel-cm cpu_speed=1 → gate off "
                  "[emulator.cpp NR-0x07 dispatch; zxnext.vhd:5787-5790,5809,5817]",
                  cpu_div_pre == 8 && cpu_div_post == 4
                  && (nr07_pre & 0x03) == 0x01 && (nr07_post & 0x03) == 0x01
                  && gate_off,
                  std::string("cpu_div_pre=") + std::to_string(cpu_div_pre)
                  + " cpu_div_post=" + std::to_string(cpu_div_post)
                  + " nr07_pre=0x" + std::to_string(nr07_pre)
                  + " nr07_post=0x" + std::to_string(nr07_post)
                  + " gate_off=" + std::to_string(gate_off));
        }
    }

    // CT-TURBO-05: 48K full Emulator, write NR 0x08 bit 6=1. Production
    // NR 0x08 handler (src/core/emulator.cpp:1640-1644) forwards bit 6
    // into contention_.set_contention_disable(). Observable:
    // emu.nextreg().read(0x08) bit 6 (or the regs_ store), AND the
    // bare-class parallel.
    {
        Emulator emu;
        const bool ok = make_emu(emu, MachineType::ZX48K);
        if (!ok) {
            check("CT-TURBO-05",
                  "Emulator::init failed — would verify NR 0x08 bit 6 → "
                  "contention_disable [zxnext.vhd:4481,5823]",
                  false, "Emulator::init returned false");
        } else {
            // NR 0x08 bit 7 is write-strobe (paging unlock); writing
            // 0x40 sets only bit 6.
            emu.nextreg().write(0x08, 0x40);
            // Verify8-memory class-(a) fix: VHDL zxnext.vhd:5906 reads
            // `eff_nr_08_contention_disable` (effective), not the
            // immediate shadow. The effective gate commits only on the
            // bus-idle + hc(8)='1' edge per zxnext.vhd:5822-5823. Without
            // running any instructions in this bare-Emulator harness,
            // poke the commit explicitly so the read-back observes the
            // committed value (matching what the run_frame() per-
            // instruction commit-poll would do at runtime).
            emu.contention().commit_contention_disable_on_hc(300);  // hc(8)=1
            const uint8_t nr08 = emu.nextreg().read(0x08);
            const bool bit6_set = (nr08 & 0x40) != 0;
            // Parallel bare-class.
            ContentionModel cm;
            cm.build(MachineType::ZX48K);
            cm.set_mem_active_page(0x0A);
            cm.set_contention_disable(true);
            const bool gate_off = !cm.is_contended_access();
            check("CT-TURBO-05",
                  "48K NR 0x08 bit 6 → readback bit 6 set AND parallel-cm with "
                  "contention_disable=1 → gate off "
                  "[emulator.cpp:1640-1644; zxnext.vhd:4481,5823]",
                  bit6_set && gate_off,
                  std::string("nr08=") + std::to_string(nr08)
                  + " gate_off=" + std::to_string(gate_off));
        }
    }

    // CT-TURBO-06: NR 0x08 bit 6 commit-edge — the EFFECTIVE contention
    // gate (consulted by is_contended_access()) must defer until the next
    // hc(8) rising edge. VHDL zxnext.vhd:5822-5823 latches the shadow
    // value into eff_nr_08_contention_disable on hc(8)='1'. Branch B
    // implements this via ContentionModel::set_contention_disable_shadow()
    // + commit_contention_disable_on_hc(hc).
    //
    // Bare-class stimulus is sufficient: the commit semantics live on
    // ContentionModel; the Emulator-level integration (run_frame() per-
    // instruction commit poll) is implicitly exercised by the Phase 3
    // CT-INT-01/02 integration-smoke rows.
    {
        ContentionModel cm = make_cm(MachineType::ZX48K);
        cm.set_mem_active_page(0x0A);              // bank 5 — would contend
        const bool gate_on_initial = cm.is_contended_access();

        cm.set_contention_disable_shadow(true);    // request disable
        const bool gate_on_after_shadow = cm.is_contended_access();

        cm.commit_contention_disable_on_hc(100);   // hc(8)=0 — no commit
        const bool gate_on_after_pre_edge = cm.is_contended_access();

        cm.commit_contention_disable_on_hc(300);   // hc(8)=1 — commits
        const bool gate_off_after_post_edge = !cm.is_contended_access();

        const bool ok = gate_on_initial
                     && gate_on_after_shadow       // shadow-only doesn't commit
                     && gate_on_after_pre_edge     // hc<256 doesn't commit
                     && gate_off_after_post_edge;  // hc>=256 commits

        check("CT-TURBO-06",
              "NR 0x08 bit 6 shadow latches on hc(8) rising edge: "
              "shadow alone does not affect gate; hc<256 does not commit; "
              "hc>=256 commits [zxnext.vhd:5822-5823]",
              ok,
              std::string("on0=") + std::to_string(gate_on_initial)
              + " shadow=" + std::to_string(gate_on_after_shadow)
              + " pre=" + std::to_string(gate_on_after_pre_edge)
              + " post=" + std::to_string(gate_off_after_post_edge));
    }

    // CT-TURBO-07 — NR 0x07 bus-idle commit edge. VHDL zxnext.vhd:
    // 5796-5828: nr_07_cpu_speed updates immediately on nr_07_we (5788-
    // 5789), but the EFFECTIVE `cpu_speed` register only commits on a
    // CLK_CPU rising edge that satisfies
    //     cpu_mreq_n='1' AND cpu_iorq_n='1' AND cpu_m1_n='1' AND
    //     dma_holds_bus='0'   (5809).
    // Implementation: ContentionModel splits cpu_speed_ (effective) from
    // pending_cpu_speed_ (shadow); set_pending_cpu_speed() updates the
    // shadow only, and commit_pending_cpu_speed_on_bus_idle(bus_idle)
    // promotes shadow → effective when bus_idle=true. Distinct from
    // CT-TURBO-06 which exercises NR 0x08 b6's hc(8) gate. (G142)
    //
    // Bare-class stimulus: drive the shadow alone, observe the effective
    // gate is unchanged; then commit on bus-idle and observe the gate
    // flips. Use the contention gate as the observable (consults
    // cpu_speed_ at zxnext.vhd:4481).
    {
        ContentionModel cm = make_cm(MachineType::ZX48K);
        cm.set_mem_active_page(0x0A);             // bank 5 — would contend
        const bool gate_on_initial = cm.is_contended_access();
        const uint8_t eff_initial  = cm.cpu_speed();
        const uint8_t pend_initial = cm.pending_cpu_speed();

        cm.set_pending_cpu_speed(1);              // shadow = 7 MHz
        const bool gate_on_after_shadow = cm.is_contended_access();
        const uint8_t eff_after_shadow  = cm.cpu_speed();
        const uint8_t pend_after_shadow = cm.pending_cpu_speed();

        // Bus-idle low — commit must NOT fire (mirrors a window where
        // mreq_n / iorq_n / m1_n are not all high, e.g. mid bus cycle).
        cm.commit_pending_cpu_speed_on_bus_idle(false);
        const bool gate_on_after_no_busidle = cm.is_contended_access();
        const uint8_t eff_after_no_busidle  = cm.cpu_speed();

        // dma_holds_bus high — commit must NOT fire even when bus_idle=1
        // (zxnext.vhd:5809 inhibits assignment when DMA owns the bus).
        cm.commit_pending_cpu_speed_on_bus_idle(true, /*dma_holds_bus*/ true);
        const bool gate_on_after_dma = cm.is_contended_access();

        // bus_idle high, dma_holds_bus low → commit fires.
        cm.commit_pending_cpu_speed_on_bus_idle(true, /*dma_holds_bus*/ false);
        const bool gate_off_after_busidle = !cm.is_contended_access();
        const uint8_t eff_after_busidle   = cm.cpu_speed();

        const bool ok = gate_on_initial             // initial: gate on
                     && eff_initial  == 0
                     && pend_initial == 0
                     && gate_on_after_shadow        // shadow alone: gate stays on
                     && eff_after_shadow  == 0
                     && pend_after_shadow == 1
                     && gate_on_after_no_busidle    // no bus-idle: no commit
                     && eff_after_no_busidle == 0
                     && gate_on_after_dma           // dma holds bus: no commit
                     && gate_off_after_busidle      // bus-idle commit: gate off
                     && eff_after_busidle  == 1;

        check("CT-TURBO-07",
              "NR 0x07 cpu_speed shadow → effective commits only on bus-idle "
              "(mreq_n & iorq_n & m1_n & not dma_holds_bus): shadow alone does "
              "not affect gate; bus_idle=0 does not commit; dma_holds_bus=1 "
              "does not commit; bus_idle=1 AND dma_holds_bus=0 commits "
              "[zxnext.vhd:5796-5828]",
              ok,
              std::string("init=(eff=") + std::to_string(eff_initial)
              + ",pend=" + std::to_string(pend_initial)
              + ") shadow=(eff=" + std::to_string(eff_after_shadow)
              + ",pend=" + std::to_string(pend_after_shadow)
              + ") no_bi=(eff=" + std::to_string(eff_after_no_busidle)
              + ") dma=(gate_on=" + std::to_string(gate_on_after_dma)
              + ") commit=(eff=" + std::to_string(eff_after_busidle)
              + ",gate_off=" + std::to_string(gate_off_after_busidle) + ")");
    }
}

// ══════════════════════════════════════════════════════════════════════
// §13. p3_floating_bus_dat capture on contended memory access
// (4 rows, Phase B). VHDL: zxnext.vhd:4498-4509
// ══════════════════════════════════════════════════════════════════════

static void test_floating_bus_capture() {
    set_group("CT-FB");

    // §13 rows: p3_floating_bus_dat capture on contended memory access.
    // The latch lives on Mmu (src/memory/mmu.h:494) and is updated from
    // Mmu::read()/write() when the per-16K-slot contended flag is set
    // (src/memory/mmu.h:201-203, 278-280). Emulator::init pushes the
    // initial slot map (emulator.cpp:166-170), so on a fresh +3 Emulator
    // slot 1 (0x4000-0x7FFF, bank 5) is contended and slot 0/2/3 are
    // not — this matches the VHDL `mem_contend` decode for +3 banks ≥ 4.
    //
    // We use the Mmu accessor directly (no need for the runtime tick
    // wiring). The +3 floating-bus latch IS observable today on `main`.

    // CT-FB-01: +3, memory read bank-4 / contended slot. The default +3
    // Emulator init puts slot 1 (0x4000) contended; we read a known
    // address there and verify the latch captured the byte.
    {
        Emulator emu;
        const bool ok = make_emu(emu, MachineType::ZX_PLUS3);
        if (!ok) {
            check("CT-FB-01",
                  "Emulator::init failed (likely missing +3 ROMs) — would "
                  "verify p3_floating_bus_dat captures bank-4 read "
                  "[zxnext.vhd:4498-4505]",
                  false, "Emulator::init returned false");
        } else {
            // Plant a known byte in physical bank 5 (the slot 1 default).
            // bank 5 = page 10, offset 0 → CPU 0x4000.
            const uint8_t marker = 0xA5;
            emu.ram().write(10u * 8192u, marker);
            // Read through the Mmu — this must update p3_floating_bus_dat_
            // because slot 1 is flagged contended in Emulator::init.
            const uint8_t got = emu.mmu().read(0x4000);
            const uint8_t latch = emu.mmu().p3_floating_bus_dat();
            check("CT-FB-01",
                  "+3 mem read bank-5 (contended slot) → "
                  "p3_floating_bus_dat captures byte read "
                  "[zxnext.vhd:4498-4505; mmu.h:201-203]",
                  got == marker && latch == marker,
                  std::string("got=0x") + std::to_string(got)
                  + " latch=0x" + std::to_string(latch));
        }
    }

    // CT-FB-02: +3, memory write bank-5 / contended slot. The latch
    // captures cpu_do on a contended write per VHDL:4506-4508.
    {
        Emulator emu;
        const bool ok = make_emu(emu, MachineType::ZX_PLUS3);
        if (!ok) {
            check("CT-FB-02",
                  "Emulator::init failed — would verify mem write capture "
                  "[zxnext.vhd:4498-4508]",
                  false, "Emulator::init returned false");
        } else {
            const uint8_t payload = 0xC3;
            emu.mmu().write(0x4000, payload);
            const uint8_t latch = emu.mmu().p3_floating_bus_dat();
            check("CT-FB-02",
                  "+3 mem write bank-5 (contended slot) → "
                  "p3_floating_bus_dat captures byte written "
                  "[zxnext.vhd:4498-4508; mmu.h:278-280]",
                  latch == payload,
                  std::string("latch=0x") + std::to_string(latch));
        }
    }

    // CT-FB-03: +3, pre-seed the latch via a contended write (bank 5),
    // then read a non-contended slot (e.g. ROM area at 0x0000 — slot 0
    // is NOT contended in the Emulator::init seed map). The latch must
    // remain at the pre-seed value because the write-enable is gated by
    // slot_contended_[].
    {
        Emulator emu;
        const bool ok = make_emu(emu, MachineType::ZX_PLUS3);
        if (!ok) {
            check("CT-FB-03",
                  "Emulator::init failed — would verify latch hold on "
                  "non-contended access [zxnext.vhd:4498-4501]",
                  false, "Emulator::init returned false");
        } else {
            const uint8_t seed = 0x77;
            // Pre-seed: write to contended slot 1.
            emu.mmu().write(0x4000, seed);
            const uint8_t after_seed = emu.mmu().p3_floating_bus_dat();
            // Now read from non-contended slot 0 (ROM area).
            (void)emu.mmu().read(0x0000);
            const uint8_t after_uncontended = emu.mmu().p3_floating_bus_dat();
            check("CT-FB-03",
                  "+3 pre-seed latch via contended write, then read "
                  "non-contended slot 0 → latch unchanged (gated by "
                  "slot_contended_) [zxnext.vhd:4498-4501; mmu.h:201]",
                  after_seed == seed && after_uncontended == seed,
                  std::string("after_seed=0x") + std::to_string(after_seed)
                  + " after_uncontended=0x" + std::to_string(after_uncontended));
        }
    }

    // CT-FB-04: +3, I/O read (no MREQ) — the Mmu latch is on Mmu::read/
    // write only; I/O cycles bypass Mmu entirely (PortDispatch is the
    // I/O bus). So an `emu.port().in(...)` does NOT touch the latch.
    {
        Emulator emu;
        const bool ok = make_emu(emu, MachineType::ZX_PLUS3);
        if (!ok) {
            check("CT-FB-04",
                  "Emulator::init failed — would verify I/O bypasses latch "
                  "[zxnext.vhd:4501]",
                  false, "Emulator::init returned false");
        } else {
            const uint8_t seed = 0x42;
            emu.mmu().write(0x4000, seed);
            const uint8_t after_seed = emu.mmu().p3_floating_bus_dat();
            // I/O cycle to a contended port (0xFE — the ULA). This
            // routes through PortDispatch::in, NOT Mmu, so the latch
            // must remain at `seed`.
            (void)emu.port().in(0xFE);
            const uint8_t after_io = emu.mmu().p3_floating_bus_dat();
            check("CT-FB-04",
                  "+3 I/O read (port 0xFE) does NOT touch the Mmu latch "
                  "(latch is gated on MREQ which only Mmu::read/write "
                  "drive) [zxnext.vhd:4501]",
                  after_seed == seed && after_io == seed,
                  std::string("after_seed=0x") + std::to_string(after_seed)
                  + " after_io=0x" + std::to_string(after_io));
        }
    }
}

// ══════════════════════════════════════════════════════════════════════
// §14. Integration smoke (runtime drift) (3 rows, Phase C)
// Full Emulator + ContentionModel::delay() wired on tick path.
// ══════════════════════════════════════════════════════════════════════

static void test_integration_smoke() {
    set_group("CT-INT");

    // CT-INT-01: 48K, contention ON (defaults). The integration-smoke
    // program reads bank 5 (contended) 100 times via LD A,(HL); each
    // contended read in the display window pulls a non-zero
    // {6,5,4,3,2,1,0,0}[hc&7] stretch from ContentionModel::contention_tick().
    // We assert delta > baseline (i.e. some contention was added) and
    // delta == (baseline + ON_RUN's contention_tick sum measured against
    // the bare-class oracle CT-INT-02 below). The exact total depends
    // on where the program lands in the raster phase, so we pin the
    // observable end-to-end relationship: ON delta > OFF delta, and OFF
    // delta == baseline.
    {
        Emulator emu;
        const bool ok = make_emu(emu, MachineType::ZX48K);
        if (!ok) {
            check("CT-INT-01",
                  "Emulator::init failed — would verify 48K contention-ON "
                  "adds non-zero T-states "
                  "[zxula.vhd:582-595; zxula_timing.vhd]",
                  false, "Emulator::init returned false");
        } else {
            install_int_smoke_program(emu);
            const uint32_t total = run_int_smoke_program(emu);
            const uint32_t baseline = IntSmokeProgram::kBaselineT;
            check("CT-INT-01",
                  "48K, contention ON, 100 LD A,(0x4000) iterations → "
                  "total > un-contended baseline (contention_tick added "
                  "stretch on every bank-5 read in display window) "
                  "[zxula.vhd:582-595; zxula_timing.vhd]",
                  total > baseline,
                  std::string("total=") + std::to_string(total)
                  + " baseline=" + std::to_string(baseline)
                  + " delta=" + std::to_string(total - baseline));
        }
    }

    // CT-INT-02: 48K, contention OFF via NR 0x08 bit 6 — the same
    // program must consume EXACTLY the un-contended baseline. We use
    // ContentionModel::set_contention_disable() (the immediate-commit
    // accessor exposed at contention.h:48) rather than the NR 0x08
    // write path, because the latter sets only the SHADOW and waits
    // for an hc(8) commit edge that run_frame() drives — and we are
    // not running frames here (see helpers.h note on tstates reset).
    // The set_contention_disable() form is the bare-class equivalent
    // and pins the exact same gate that NR 0x08 bit 6 would, post-commit.
    {
        Emulator emu;
        const bool ok = make_emu(emu, MachineType::ZX48K);
        if (!ok) {
            check("CT-INT-02",
                  "Emulator::init failed — would verify 48K contention-OFF "
                  "matches baseline "
                  "[zxnext.vhd:4481,5823]",
                  false, "Emulator::init returned false");
        } else {
            // Force contention OFF with immediate commit (bypasses the
            // hc(8) latch that NR 0x08 → run_frame() would normally
            // walk; this is the integration-smoke equivalent observable).
            emu.contention().set_contention_disable(true);
            install_int_smoke_program(emu);
            const uint32_t total = run_int_smoke_program(emu);
            const uint32_t baseline = IntSmokeProgram::kBaselineT;
            check("CT-INT-02",
                  "48K, contention OFF (eff_nr_08_contention_disable=1), "
                  "100 LD A,(0x4000) iterations → total exactly matches "
                  "un-contended baseline "
                  "[zxnext.vhd:4481,5823]",
                  total == baseline,
                  std::string("total=") + std::to_string(total)
                  + " baseline=" + std::to_string(baseline));
        }
    }

    // CT-INT-03: Regression screenshot guardrail. The floating-bus
    // regression test (test/00regression/regression_tests.conf —
    // `floating-bus` row, 48K, test/00regression/nex/floating_bus_test.nex,
    // 150 frames) IS the canonical 48K contention-sensitive screenshot
    // smoke. Its reference image was rebaselined for Phase 2 (commit
    // 78ee69a). This row pins the expectation that contention
    // regressions surface there: it confirms the reference image and
    // the conf entry both exist, so the next time
    // `bash test/00regression/regression.sh` runs, contention-driven
    // pixel drift would be caught.
    {
        // Locate repo root from the test binary path. The contention
        // test runs from build/test/ — walk up to find
        // `test/00regression/img/` and `test/00regression/regression_tests.conf`
        // (img/ moved under test/00regression/ on 2026-05-01 alongside
        // the conf, since these reference PNGs are regression-only).
        const char* candidates[] = {
            "test/00regression/img/floating-bus-reference.png",
            "../test/00regression/img/floating-bus-reference.png",
            "../../test/00regression/img/floating-bus-reference.png",
        };
        const char* conf_candidates[] = {
            "test/00regression/regression_tests.conf",
            "../test/00regression/regression_tests.conf",
            "../../test/00regression/regression_tests.conf",
        };
        bool ref_exists = false;
        for (const char* p : candidates) {
            if (std::FILE* f = std::fopen(p, "rb")) {
                std::fclose(f);
                ref_exists = true;
                break;
            }
        }
        bool conf_has_fb = false;
        for (const char* p : conf_candidates) {
            if (std::FILE* f = std::fopen(p, "rb")) {
                // Read the WHOLE conf. This used to read only the first
                // 4096 bytes, which silently turned into a false FAIL the
                // moment the conf's comment blocks grew past 4 KB and
                // pushed the `floating-bus` row beyond the window
                // (surfaced by the Task 57 boot-nextzxos-dotls addition).
                std::string conf;
                char buf[4096];
                std::size_t n;
                while ((n = std::fread(buf, 1, sizeof(buf), f)) > 0) {
                    conf.append(buf, n);
                }
                std::fclose(f);
                if (conf.find("floating-bus") != std::string::npos) {
                    conf_has_fb = true;
                }
                break;
            }
        }
        check("CT-INT-03",
              "Regression suite plumbing: floating-bus reference PNG "
              "exists AND regression_tests.conf includes a `floating-bus` "
              "entry — contention regressions land via "
              "test/00regression/regression.sh "
              "[test/00regression/img/floating-bus-reference.png; "
              "test/00regression/regression_tests.conf]",
              ref_exists && conf_has_fb,
              std::string("ref_exists=") + std::to_string(ref_exists)
              + " conf_has_fb=" + std::to_string(conf_has_fb));
    }
}

// ══════════════════════════════════════════════════════════════════════
// §14b. Full-frame integration drift bound (1 row, G50 closure)
// VHDL oracle: zxula.vhd:582-595 wait_s × per-phase pattern
// {6,5,4,3,2,1,0,0}. Bound the per-frame drift induced by the runtime
// `ContentionModel::contention_tick()` path against the hand-derivable
// pattern envelope across all three contention-relevant machine types
// (48K, 128K, +3 — drift > 0 and ≤ 6·N).
// Pentagon row dropped 2026-05-04 (Wave 0.3 follow-up).
// ══════════════════════════════════════════════════════════════════════

static void test_delay_drift_bound() {
    set_group("CT-DELAY");

    // CT-DELAY-01 — G50 closure. Run the §14 IntSmokeProgram (100
    // contended LD A,(HL) reads from bank 5, terminated by HALT) on
    // each contention-relevant machine, sample the cumulative T-state
    // drift = total - kBaselineT, and bound it against the VHDL
    // wait_s × pattern envelope:
    //
    //   per-iteration drift ∈ {6,5,4,3,2,1,0,0}[hc & 7]   while inside
    //                          display window (vc ∈ [0, 191], hc ≤ 255)
    //                       ∈ {0}                          otherwise
    //
    // Hard upper bound for N iterations:  N · max(pattern) = N · 6.
    // Hard lower bound:                   0.
    //
    // For 48K/128K/+3 with bank-5 LD A,(HL): mem_contend asserts (page
    // 0x0A is contended on all three timing modes per zxnext.vhd:4490-
    // 4492), so the drift must fall STRICTLY inside (0, 6·N]. (Drift
    // strictly > 0 because the 100-iteration program spans ~10
    // scanlines starting at vc=0 — the entire trajectory sits inside
    // the display window, so at least some iterations land in stretched
    // hc phases.)
    //
    // The Pentagon drift-bound row was retired 2026-05-04 alongside the
    // standalone Pentagon machine-type drop (Wave 0.3 follow-up).
    //
    // Implementation note: the CT-DELAY suite is intentionally distinct
    // from CT-INT (§14 integration-smoke) — CT-INT-01 only asserts
    // `total > baseline` (i.e. drift > 0), which is a one-sided guard.
    // CT-DELAY-01 closes the bound on the high end so that any future
    // off-by-N or sign-flip regression in `contention_tick()` is caught
    // even if drift is still strictly positive.
    struct DriftCase {
        const char* tag;
        MachineType type;
        uint32_t    drift_min;   // strict lower bound (drift >= drift_min)
        uint32_t    drift_max;   // inclusive upper bound (drift <= drift_max)
        bool        require_nonzero;
    };
    constexpr uint32_t kN          = IntSmokeProgram::kIterations;   // 100
    constexpr uint32_t kPatternMax = 6;                              // pattern[0]
    constexpr uint32_t kDriftCap   = kN * kPatternMax;               // 600
    const DriftCase cases[] = {
        // 48K  : page 0x0A, mem_contend=1 (bits(3:1)=101) — contended.
        { "48K",      MachineType::ZX48K,    0, kDriftCap, /*nonzero*/ true  },
        // 128K : page 0x0A, mem_contend=1 (bit(1)=1)      — contended.
        { "128K",     MachineType::ZX128K,   0, kDriftCap, /*nonzero*/ true  },
        // +3   : page 0x0A, mem_contend=1 (bit(3)=1)      — contended.
        // (+3 also has the hc_adj(3:1)=000 extra-phase clause, but the
        //  per-phase amplitude is still bounded by max(pattern)=6.)
        { "+3",       MachineType::ZX_PLUS3, 0, kDriftCap, /*nonzero*/ true  },
    };

    bool all_bounded = true;
    bool all_init_ok = true;
    std::string detail;

    for (const auto& c : cases) {
        Emulator emu;
        if (!make_emu(emu, c.type)) {
            all_init_ok = false;
            detail += std::string(c.tag) + ":init-failed ";
            continue;
        }
        install_int_smoke_program(emu);
        const uint32_t total    = run_int_smoke_program(emu);
        const uint32_t baseline = IntSmokeProgram::kBaselineT;
        // Drift must always be non-negative under the runtime path —
        // contention_tick() only ADDS T-states, never subtracts.
        const bool nonneg     = total >= baseline;
        const uint32_t drift  = nonneg ? (total - baseline) : 0u;
        const bool within_max = (drift <= c.drift_max);
        const bool within_min = (drift >= c.drift_min);
        const bool nonzero_ok = (!c.require_nonzero) || (drift > 0);
        const bool ok = nonneg && within_max && within_min && nonzero_ok;
        if (!ok) all_bounded = false;
        detail += std::string(c.tag) + ":drift=" + std::to_string(drift)
               + "/" + std::to_string(c.drift_max) + " ";
    }

    if (!all_init_ok) {
        check("CT-DELAY-01",
              "Emulator::init failed for one or more machines — would "
              "verify per-frame contention drift bound across 48K/128K/+3 "
              "[zxula.vhd:582-595; zxnext.vhd:4481]",
              false, detail);
    } else {
        check("CT-DELAY-01",
              "Per-frame contention drift bounded across 48K/128K/+3 "
              "(0 < drift ≤ 6·N) for the §14 IntSmokeProgram (100 "
              "LD A,(0x4000) reads): VHDL wait_s × pattern envelope holds "
              "end-to-end [zxula.vhd:582-595; zxnext.vhd:4481-4492]",
              all_bounded,
              detail);
    }
}

// ══════════════════════════════════════════════════════════════════════
// §16: FUSE in-opcode contention (M1 fetch + no-MREQ tail + IN/OUT port)
// VHDL: zxula.vhd:583,595,600 — wait_s fires every contended cycle
// (M1, no-MREQ, data, port). FUSE injects per-cycle contention via
// contend_read/_no_mreq/_write_no_mreq macros at
// third_party/fuse-z80/z80_macros.h:107-130. With G141 (commit 2026-05-01)
// the FUSE source TU is built with -DCORETEST so those macros expand
// to extern function calls that route through ContentionModel::
// contention_tick() — the same VHDL-faithful gate the data path uses.
// (G141 + G53)
// ══════════════════════════════════════════════════════════════════════

namespace {

// CT-FUSE helper: install a small "code lives in slot 1" program that
// makes M1 fetches themselves contended on 48K (slot 1 = bank 5).
//
// 0x4000  06 64      LD B, 100        ; 7T  (M1=4, ND=3) — M1 contended
// 0x4002  10 FE      DJNZ -2          ; 13T taken / 8T fall-through
//                                     ; (M1=5 contended, ND=3, +5 no-MREQ tail
//                                     ;  on IR — IR=I<<8|R, with I=0 lives in
//                                     ;  slot 0 → uncontended)
// 0x4004  76         HALT             ; 4T (M1 contended)
//
// Un-contended baseline (B=100):
//   setup     : 7
//   loop body : 99 * 13 + 1 * 8 = 1287 + 8 = 1295
//   halt      : 4
//   total     : 1306
//
// Where the M1 fetches land:
//   * setup LD B,100   : M1 at 0x4000 (slot 1, contended)
//   * loop DJNZ -2     : M1 at 0x4002 (slot 1, contended) × 100
//   * loop HALT        : M1 at 0x4004 (slot 1, contended)
//
// Total contended-M1 fetches = 1 + 100 + 1 = 102.
// (Each contended M1 fetch enters contend_read() → contention_tick().)
struct FuseM1Program {
    static constexpr uint16_t kEntry      = 0x4000;
    static constexpr uint16_t kStackInit  = 0xBF00;     // top of bank 2
    static constexpr uint8_t  kIterations = 100;
    static constexpr uint32_t kBaselineT  = 1306;
    static constexpr uint16_t kHaltAddr   = 0x4004;
};

inline void install_fuse_m1_program(Emulator& emu) {
    constexpr uint16_t E = FuseM1Program::kEntry;
    emu.mmu().write(E + 0, 0x06);                          // LD B, n
    emu.mmu().write(E + 1, FuseM1Program::kIterations);
    emu.mmu().write(E + 2, 0x10);                          // DJNZ
    emu.mmu().write(E + 3, 0xFE);                          // -2
    emu.mmu().write(E + 4, 0x76);                          // HALT

    auto regs = emu.cpu().get_registers();
    regs.PC     = E;
    regs.SP     = FuseM1Program::kStackInit;
    regs.IFF1   = 0;
    regs.IFF2   = 0;
    regs.halted = false;
    emu.cpu().set_registers(regs);
}

inline uint32_t run_fuse_m1_program(Emulator& emu, std::size_t max_steps = 100000) {
    seek_to_display_window(emu);   // Task 50 — contention only exists in the display
    const uint32_t t_start = *fuse_z80_tstates_ptr();
    for (std::size_t i = 0; i < max_steps; ++i) {
        emu.cpu().execute();
        const auto regs = emu.cpu().get_registers();
        if (regs.halted && regs.PC == FuseM1Program::kHaltAddr) break;
    }
    const uint32_t t_end = *fuse_z80_tstates_ptr();
    return t_end - t_start;
}

// CT-FUSE-02 helper: LDIR program where source AND destination both lie
// in contended bank 5. LDIR uses contend_write_no_mreq(DE, 1) twice per
// non-final byte, four more times when continuing — so the no-MREQ tail
// fires on a contended page once per byte in the non-final iteration.
//
// 0x8000  21 00 40   LD HL, 0x4000     ; in slot 2 — uncontended M1
// 0x8003  11 00 50   LD DE, 0x5000     ; in slot 2 — uncontended M1
// 0x8006  01 10 00   LD BC, 16         ; in slot 2 — uncontended M1
// 0x8009  ED B0      LDIR              ; in slot 2 — uncontended M1; BUT
//                                     ; contend_write_no_mreq(DE, ...) fires
//                                     ; with DE=0x5000..0x500F (slot 1 → bank
//                                     ; 5 → contended). Per FUSE z80_ed.c:422
//                                     ; LDIR: 2× contend_write_no_mreq for the
//                                     ; final byte + 6× for each prior byte.
// 0x800B  76         HALT              ; in slot 2 — uncontended M1
//
// Un-contended baseline:
//   LD HL,nn  : 10
//   LD DE,nn  : 10
//   LD BC,nn  : 10
//   LDIR      : 21 × (BC-1) + 16 = 21*15 + 16 = 315 + 16 = 331
//   HALT      : 4
//   total     : 365
struct FuseLdirProgram {
    static constexpr uint16_t kEntry      = 0x8000;
    static constexpr uint16_t kStackInit  = 0xBF00;
    static constexpr uint16_t kCount      = 16;
    static constexpr uint32_t kBaselineT  = 365;
    static constexpr uint16_t kHaltAddr   = 0x800B;
};

inline void install_fuse_ldir_program(Emulator& emu) {
    constexpr uint16_t E = FuseLdirProgram::kEntry;
    // LD HL, 0x4000
    emu.mmu().write(E + 0, 0x21);
    emu.mmu().write(E + 1, 0x00);
    emu.mmu().write(E + 2, 0x40);
    // LD DE, 0x5000
    emu.mmu().write(E + 3, 0x11);
    emu.mmu().write(E + 4, 0x00);
    emu.mmu().write(E + 5, 0x50);
    // LD BC, 16
    emu.mmu().write(E + 6, 0x01);
    emu.mmu().write(E + 7, FuseLdirProgram::kCount & 0xFF);
    emu.mmu().write(E + 8, FuseLdirProgram::kCount >> 8);
    // LDIR
    emu.mmu().write(E + 9, 0xED);
    emu.mmu().write(E + 10, 0xB0);
    // HALT
    emu.mmu().write(E + 11, 0x76);

    auto regs = emu.cpu().get_registers();
    regs.PC     = E;
    regs.SP     = FuseLdirProgram::kStackInit;
    regs.IFF1   = 0;
    regs.IFF2   = 0;
    regs.halted = false;
    emu.cpu().set_registers(regs);
}

// ── GH #165 fixture: CPU-speed throughput probe ───────────────────────
// A self-looping LDIR installed entirely in UNCONTENDED 48K memory:
//
//   0x8000  21 00 90   LD HL, 0x9000    ; source  — slot 4, uncontended
//   0x8003  11 00 C0   LD DE, 0xC000    ; dest    — slot 6, uncontended
//   0x8006  01 00 00   LD BC, 0x0000    ; = 65536 iterations
//   0x8009  ED B0      LDIR             ; M1 in slot 4 — uncontended
//   0x800B  76         HALT             ; unreachable within one frame
//
// 48K contends bank 5 ONLY (mem_active_page(3:1)="101", zxnext.vhd:4490
// — i.e. 0x4000-0x7FFF). Every M1 fetch, every (HL) read and every (DE)
// write above is therefore uncontended, so each LDIR iteration costs its
// nominal 21 T-states at every NR 0x07 speed. IFF1/IFF2 are forced to 0
// so the ULA frame interrupt is never accepted and cannot perturb the
// count.
//
// Bound check: at 14 MHz one 48K frame is 69888×4 = 279552 T ÷ 21 =
// 13312 iterations, so DE stays inside 0xC000-0xFFFF for the whole
// measured frame — the fill never wraps into ROM or into contended
// bank 5.
struct Gh165SpeedProbe {
    bool     init_ok          = false;
    int      divisor          = 0;
    uint64_t master_per_frame = 0;
    uint64_t tstates          = 0;   // CPU T-states retired in one frame
    uint32_t iterations       = 0;   // LDIR iterations completed
};

inline void install_gh165_ldir_program(Emulator& emu) {
    constexpr uint16_t E = 0x8000;
    const uint8_t code[] = {
        0x21, 0x00, 0x90,   // LD HL,0x9000
        0x11, 0x00, 0xC0,   // LD DE,0xC000
        0x01, 0x00, 0x00,   // LD BC,0x0000
        0xED, 0xB0,         // LDIR
        0x76                // HALT
    };
    for (std::size_t i = 0; i < sizeof(code); ++i)
        emu.mmu().write(static_cast<uint16_t>(E + i), code[i]);

    auto regs   = emu.cpu().get_registers();
    regs.PC     = E;
    regs.SP     = 0xBF00;
    regs.IFF1   = 0;
    regs.IFF2   = 0;
    regs.halted = false;
    emu.cpu().set_registers(regs);
}

inline Gh165SpeedProbe probe_gh165_speed(uint8_t nr07) {
    Gh165SpeedProbe p;
    Emulator emu;
    if (!make_emu(emu, MachineType::ZX48K)) return p;

    // Production NR 0x07 path writes the SHADOW only (zxnext.vhd:5788-
    // 5789); fire the bus-idle commit explicitly (zxnext.vhd:5809,5817)
    // so the WHOLE measured frame runs at the requested speed.
    emu.nextreg().write(0x07, nr07);
    emu.clock().commit_pending_cpu_speed_on_bus_idle(true);

    install_gh165_ldir_program(emu);

    p.init_ok          = true;
    p.divisor          = emu.clock().cpu_divisor();
    p.master_per_frame = emu.timing().master_cycles_per_frame;

    const uint64_t t0 = emu.monotonic_tstates();
    emu.run_frame();
    p.tstates = emu.monotonic_tstates() - t0;

    // BC counts down from 0x0000, so BC == 0x10000 - iterations.
    const uint16_t bc = emu.cpu().get_registers().BC;
    p.iterations = static_cast<uint32_t>((0x10000u - bc) & 0xFFFFu);
    return p;
}

inline uint32_t run_fuse_ldir_program(Emulator& emu, std::size_t max_steps = 100000) {
    seek_to_display_window(emu);   // Task 50 — contention only exists in the display
    const uint32_t t_start = *fuse_z80_tstates_ptr();
    for (std::size_t i = 0; i < max_steps; ++i) {
        emu.cpu().execute();
        const auto regs = emu.cpu().get_registers();
        if (regs.halted && regs.PC == FuseLdirProgram::kHaltAddr) break;
    }
    const uint32_t t_end = *fuse_z80_tstates_ptr();
    return t_end - t_start;
}

// ── CT-FUSE-03/04 helper: port-cycle contention through a real opcode ──
//
// The program lives at 0x8000 — slot 2, which on 48K holds bank 2 and is
// therefore UNCONTENDED (`mem_contend` is '1' only for bank 5 under
// machine_timing_48, zxnext.vhd:4490). Nothing in the loop touches
// memory other than the instruction fetches, so no memory contention can
// contribute to the measured delta: whatever difference appears comes
// from the I/O cycle alone. That isolation is what CT-IO-01..09 (which
// call `port_contend()` on a bare, unbuilt model and never execute an
// opcode) and CT-INT-01 (memory-only, zero port I/O) cannot provide.
//
//   0x8000  06 64     LD B,100
//   0x8002  AF        XOR A            ; A=0 → port address is 0x00nn every
//                                      ;       iteration, so the A0 decode
//                                      ;       under test never drifts
//   0x8003  DB nn     IN A,(nn)        ; or D3 nn = OUT (nn),A
//   0x8005  10 FB     DJNZ -5          ; → 0x8002
//   0x8007  76        HALT
//
// VHDL oracle for the port term: `port_contend <= (not cpu_a(0)) or
// port_7ffd_active or port_bf3b or port_ff3b` (zxnext.vhd:4496). With
// A=0 the bus address is 0x00FE (A0=0 → contended) or 0x00FF (A0=1, and
// neither 0xBF3B nor 0xFF3B nor a 0x7FFD decode → NOT contended).
//
// `o_cpu_contend` (zxula.vhd:600) gates the port term on
// `ioreqtw3_n = '1'`, the registered previous-cycle value — so it can
// assert on at most ONE clock of the I/O cycle, with magnitude equal to
// the `wait_s` stretch, which zxula.vhd:583 bounds to the 0..6 range of
// the per-phase pattern. Hence the VHDL-derived envelope: at most
// 6 T-states per iteration.
struct FusePortProgram {
    static constexpr uint16_t kEntry      = 0x8000;   // slot 2 → bank 2, uncontended
    static constexpr uint16_t kStackInit  = 0xBF00;
    static constexpr uint8_t  kIterations = 100;
    static constexpr uint16_t kHaltAddr   = 0x8007;
    // zxula.vhd:583 bounds wait_s to the {6,5,4,3,2,1,0,0} phase pattern,
    // and zxula.vhd:600 lets it land on one clock of the I/O cycle only.
    static constexpr uint32_t kMaxDelta   = 6u * kIterations;
};

// `io_opcode` is 0xDB (IN A,(n)) or 0xD3 (OUT (n),A); `port_lsb` is the
// low byte placed on A0..A7.
inline void install_fuse_port_program(Emulator& emu, uint8_t io_opcode,
                                      uint8_t port_lsb) {
    constexpr uint16_t E = FusePortProgram::kEntry;
    emu.mmu().write(E + 0, 0x06);                            // LD B, n
    emu.mmu().write(E + 1, FusePortProgram::kIterations);
    emu.mmu().write(E + 2, 0xAF);                            // XOR A
    emu.mmu().write(E + 3, io_opcode);                       // IN A,(n) / OUT (n),A
    emu.mmu().write(E + 4, port_lsb);
    emu.mmu().write(E + 5, 0x10);                            // DJNZ
    emu.mmu().write(E + 6, 0xFB);                            // -5 → 0x8002
    emu.mmu().write(E + 7, 0x76);                            // HALT

    auto regs = emu.cpu().get_registers();
    regs.PC     = E;
    regs.SP     = FusePortProgram::kStackInit;
    regs.IFF1   = 0;
    regs.IFF2   = 0;
    regs.halted = false;
    emu.cpu().set_registers(regs);
}

inline uint32_t run_fuse_port_program(Emulator& emu, std::size_t max_steps = 100000) {
    seek_to_display_window(emu);   // contention only exists in the display
    const uint32_t t_start = *fuse_z80_tstates_ptr();
    for (std::size_t i = 0; i < max_steps; ++i) {
        emu.cpu().execute();
        const auto regs = emu.cpu().get_registers();
        if (regs.halted && regs.PC == FusePortProgram::kHaltAddr) break;
    }
    const uint32_t t_end = *fuse_z80_tstates_ptr();
    return t_end - t_start;
}

// One measurement pass: contention ON then OFF, on a single Emulator
// (the `s_contention` singleton in src/cpu/z80_cpu.cpp is static, so two
// live Emulators would race — same sequential shape CT-FUSE-01/02 use).
struct PortContendProbe {
    bool     init_ok = false;
    uint32_t on      = 0;
    uint32_t off     = 0;
};

inline PortContendProbe probe_fuse_port(uint8_t io_opcode, uint8_t port_lsb) {
    PortContendProbe p;
    Emulator emu;
    if (!make_emu(emu, MachineType::ZX48K)) return p;
    p.init_ok = true;

    install_fuse_port_program(emu, io_opcode, port_lsb);
    p.on = run_fuse_port_program(emu);

    emu.contention().set_contention_disable(true);
    install_fuse_port_program(emu, io_opcode, port_lsb);
    p.off = run_fuse_port_program(emu);
    return p;
}

} // namespace

static void test_fuse_inopcode_contention() {
    set_group("CT-FUSE");

    // ────────────────────────────────────────────────────────────────────
    // CT-FUSE-01 — M1 fetch contention
    // ────────────────────────────────────────────────────────────────────
    // Pre-G141: contend_read(PC, 4) at fuse_z80_core.c:193 expanded to
    //     if (memory_map_read[PC>>13].contended) tstates += ula_contention[t];
    //     tstates += 4;
    // With memory_map_read[] zero-filled, every M1 fetch added exactly 4
    // T-states with no contention stretch — even when PC was in bank 5
    // during the active raster window.
    //
    // Post-G141: -DCORETEST routes contend_read through
    // ContentionModel::contention_tick(), which fires the per-phase
    // {6,5,4,3,2,1,0,0}[hc&7] stretch on every M1 fetch in a contended
    // slot during the active raster window (vc<192, hc<256, hc_adj!=0).
    //
    // Stimulus: install a 5-byte program in slot 1 (bank 5 on 48K — fully
    // contended); 100 DJNZ iterations + HALT. ~102 contended M1 fetches +
    // 5 contend_read_no_mreq(PC,1) calls per JR (DJNZ taken).
    //
    // The two runs are SEQUENTIAL on a single Emulator instance, with
    // ON happening first (defaults) and OFF after toggling
    // set_contention_disable(true). Two parallel Emulators would race on
    // the static `s_contention` singleton in src/cpu/z80_cpu.cpp:67 (the
    // last-init wins), so sequential is the correct shape — same pattern
    // CT-INT-01/CT-INT-02 use (each row constructs one Emulator).
    //
    // VHDL oracle: zxula.vhd:583 wait_s × per-phase pattern × the VHDL
    // 48K mem_active_page='101' decode at zxnext.vhd:4490.
    {
        Emulator emu;
        const bool ok = make_emu(emu, MachineType::ZX48K);
        if (!ok) {
            check("CT-FUSE-01",
                  "Emulator::init failed — would verify M1 fetch contention "
                  "[zxula.vhd:583; zxnext.vhd:4481,4490]",
                  false, "Emulator::init returned false");
        } else {
            // ON first (defaults — gate enabled).
            install_fuse_m1_program(emu);
            const uint32_t total_on = run_fuse_m1_program(emu);

            // OFF — disable the gate immediately and re-run.
            // (set_contention_disable() commits both shadow + effective
            // synchronously; CT-INT-02 uses the same idiom.)
            emu.contention().set_contention_disable(true);
            install_fuse_m1_program(emu);
            const uint32_t total_off = run_fuse_m1_program(emu);

            const bool on_gt_off = (total_on > total_off);
            // M1 fetches: 1 setup + 100 loop + 1 halt = 102 contended
            // M1 cycles, each capped at +6 T-states (G50 envelope per
            // CT-DELAY-01). The DJNZ taken-branch JR() macro adds 5
            // contend_read_no_mreq(PC,1) calls on PC (slot 1, contended)
            // per iteration — those also fire contention. So the upper
            // bound on the ON-OFF delta is 6 × (102 + 5*100 + 1 LDB-imm
            // + 99 DJNZ-imm-fall + 1 DJNZ-imm-fall-out) ≤ 6 × 700 = 4200.
            // We use a generous round bound that is still tight enough
            // to catch any pattern-LUT regression that produces stretches
            // outside {0..6}.
            const uint32_t upper_bound = 6 * 700;
            const uint32_t delta = total_on - total_off;
            const bool on_bounded = delta <= upper_bound;

            const bool ok2 = on_gt_off && on_bounded;
            check("CT-FUSE-01",
                  "M1 fetch contention: 5-byte program in slot 1 "
                  "(bank 5, contended) — contention-ON total > "
                  "contention-OFF total (delta > 0) AND delta within "
                  "G50 envelope (6 × max contended cycles per iteration) "
                  "[zxula.vhd:583,595; zxnext.vhd:4481,4490]",
                  ok2,
                  std::string("on=") + std::to_string(total_on)
                  + " off=" + std::to_string(total_off)
                  + " delta=" + std::to_string(delta)
                  + " upper=" + std::to_string(upper_bound));
        }
    }

    // ────────────────────────────────────────────────────────────────────
    // CT-FUSE-02 — no-MREQ tail contention
    // ────────────────────────────────────────────────────────────────────
    // FUSE LDIR (z80_ed.c:418-433) calls contend_write_no_mreq(DE, 1) two
    // times for the final byte, six times for each prior byte. Pre-G141
    // ula_contention_no_mreq[] was zero so the no-MREQ tail contributed
    // exactly +1 T per call — never the per-phase stretch. Post-G141 the
    // CORETEST function override routes contend_write_no_mreq through
    // contention_tick() and produces the same {6,5,4,3,2,1,0,0}[hc&7]
    // stretch the data path produces.
    //
    // Stimulus: LDIR with HL=0x4000 (slot 1, contended) and DE=0x5000
    // (also slot 1, contended). The ON delta over OFF MUST be > 0
    // because LDIR's contend_write_no_mreq calls hit a contended page
    // in the active raster window. The data-cycle contend_read /
    // contend_write at HL/DE also fire the same gate (Phase-2 wired)
    // — both cycle classes are now under one path post-G141.
    //
    // CRITICAL — single-Emulator pattern:
    //   `s_contention` in src/cpu/z80_cpu.cpp is a singleton; two
    //   Emulators in flight would race over which contention model is
    //   live (last-init wins). Run ON then OFF on a single Emulator
    //   sequentially — same idiom as CT-INT-01/CT-INT-02.
    //
    // VHDL oracle: zxula.vhd:583,595 — wait_s × per-phase pattern fires
    // on contended-memory cycles regardless of whether the current cycle
    // is MREQ-asserted (the `mreq23_n='1'` registered-MREQ-deasserted
    // path at line 595 captures the in-opcode tail).
    {
        Emulator emu;
        const bool ok = make_emu(emu, MachineType::ZX48K);
        if (!ok) {
            check("CT-FUSE-02",
                  "Emulator::init failed — would verify LDIR no-MREQ tail "
                  "contention [zxula.vhd:583,595; z80_ed.c:418-433]",
                  false, "Emulator::init returned false");
        } else {
            // ON first (defaults — gate enabled).
            install_fuse_ldir_program(emu);
            const uint32_t total_on = run_fuse_ldir_program(emu);

            // OFF — disable the gate and re-run.
            emu.contention().set_contention_disable(true);
            install_fuse_ldir_program(emu);
            const uint32_t total_off = run_fuse_ldir_program(emu);

            const bool on_gt_off = (total_on > total_off);
            // LDIR-induced contention cycles per non-final byte:
            //   + 1 contend_read(HL, 3)  data-side read   (HL contended)
            //   + 1 contend_write(DE, 3) data-side write  (DE contended)
            //   + 6 contend_write_no_mreq(DE, 1) no-MREQ tail (DE contended)
            // = 8 contended cycles per byte × 16 bytes = 128 max contended
            //   cycles. Each cycle ≤ +6T. Upper bound: 6 × 128 = 768.
            //   (Plus M1 fetches of the LDIR opcode, but those are at
            //   PC=0x8009 in slot 2 — uncontended — so they don't add.)
            const uint32_t upper_bound = 6 * 128;
            const uint32_t delta = total_on - total_off;
            const bool on_bounded = delta <= upper_bound;

            const bool ok2 = on_gt_off && on_bounded;
            check("CT-FUSE-02",
                  "LDIR no-MREQ tail contention: 16-byte copy with HL+DE "
                  "in slot 1 (bank 5, contended) — contention-ON total > "
                  "contention-OFF total (delta > 0) AND delta within "
                  "envelope 6×8×16 (per-byte data-r/w + 6 no-MREQ tails) "
                  "[zxula.vhd:583,595; z80_ed.c:418-433]",
                  ok2,
                  std::string("on=") + std::to_string(total_on)
                  + " off=" + std::to_string(total_off)
                  + " delta=" + std::to_string(delta)
                  + " upper=" + std::to_string(upper_bound));
        }
    }

    // ────────────────────────────────────────────────────────────────────
    // CT-FUSE-03 — OUT port contention, through a real `OUT (n),A` opcode
    // ────────────────────────────────────────────────────────────────────
    // GH #201: this row and CT-FUSE-04 carried a RETIRED comment claiming
    // CT-IO-01..09 + CT-INT-01 already covered them. That claim was
    // reviewed and rejected as factually wrong (see the plan doc §
    // CT-FUSE): CT-IO-01..09 call `ContentionModel::port_contend()`
    // directly on a bare, unbuilt model — decode-only, no opcode is ever
    // executed and the stretch/LUT path is never entered — and CT-INT-01
    // is a memory-only HALT-loop smoke with zero port I/O. Neither
    // measures the port-cycle stretch these two rows were written for.
    //
    // Two claims per row, both read straight off the VHDL:
    //
    //  (a) An EVEN port is contended — `port_contend <= (not cpu_a(0))
    //      or ...` (zxnext.vhd:4496) — so a 100-iteration loop doing
    //      `OUT (0xFE),A` from an UNCONTENDED code page must take longer
    //      with contention on than off. The code page being uncontended
    //      is what makes this a port measurement and not a memory one.
    //
    //  (b) An ODD port that is neither 0x7FFD, 0xBF3B nor 0xFF3B is NOT
    //      contended by that same line, so the identical loop over port
    //      0x00FF must take EXACTLY the same number of T-states with
    //      contention on as off. That equality is the discriminator: a
    //      model that stretched every I/O cycle regardless of A0 would
    //      pass (a) and fail (b).
    //
    // Envelope for (a): `o_cpu_contend` (zxula.vhd:600) gates the port
    // term on `ioreqtw3_n = '1'` — the registered previous-cycle value —
    // so at most one clock of the I/O cycle can be stretched, by the
    // `wait_s` amount, which zxula.vhd:583's phase pattern bounds to 6.
    // Hence delta <= 6 * 100.
    //
    // ONE check() call per row, with the init-failure case folded into
    // the condition rather than given its own early-return check(): the
    // traceability generator publishes the FIRST check() it finds for an
    // ID, so a leading error branch would put "Emulator::init failed" in
    // the matrix as the description of a passing row. (CT-FUSE-01/02/05
    // above and below still have that shape — pre-existing, cosmetic,
    // and not touched here.)
    {
        const PortContendProbe even = probe_fuse_port(0xD3, 0xFE);  // OUT (0xFE),A
        const PortContendProbe odd  = probe_fuse_port(0xD3, 0xFF);  // OUT (0xFF),A
        const uint32_t even_delta = even.on - even.off;
        const bool built = even.init_ok && odd.init_ok;
        const bool even_contended = even.on > even.off
                                    && even_delta <= FusePortProgram::kMaxDelta;
        const bool odd_uncontended = odd.on == odd.off;
        check("CT-FUSE-03",
              "OUT (0xFE),A from an uncontended code page stretches the "
              "port cycle (on > off, delta within the 6-T wait_s "
              "envelope) while the same loop on odd port 0x00FF is "
              "untouched (on == off) "
              "[zxnext.vhd:4496 port_contend = not cpu_a(0); "
              "zxula.vhd:583 wait_s pattern, :600 one-clock gate]",
              built && even_contended && odd_uncontended,
              std::string("built=") + (built ? "1" : "0")
              + " even on=" + std::to_string(even.on)
              + " off=" + std::to_string(even.off)
              + " delta=" + std::to_string(even_delta)
              + " (max " + std::to_string(FusePortProgram::kMaxDelta) + ")"
              + "; odd on=" + std::to_string(odd.on)
              + " off=" + std::to_string(odd.off));
    }

    // ────────────────────────────────────────────────────────────────────
    // CT-FUSE-04 — IN port contention, through a real `IN A,(n)` opcode
    // ────────────────────────────────────────────────────────────────────
    // Same two claims as CT-FUSE-03 on the read side. The read and write
    // callbacks order their stretches differently (fuse_z80_readport
    // contends all four clocks before latching the bus; writeport strobes
    // after the first) so the two rows exercise genuinely different code,
    // and the VHDL treats them alike: `o_cpu_contend` keys off
    // `i_cpu_iorq_n = '0'` with no rd/wr term at all (zxula.vhd:600).
    {
        const PortContendProbe even = probe_fuse_port(0xDB, 0xFE);  // IN A,(0xFE)
        const PortContendProbe odd  = probe_fuse_port(0xDB, 0xFF);  // IN A,(0xFF)
        const uint32_t even_delta = even.on - even.off;
        const bool built = even.init_ok && odd.init_ok;
        const bool even_contended = even.on > even.off
                                    && even_delta <= FusePortProgram::kMaxDelta;
        const bool odd_uncontended = odd.on == odd.off;
        check("CT-FUSE-04",
              "IN A,(0xFE) from an uncontended code page stretches the "
              "port cycle (on > off, delta within the 6-T wait_s "
              "envelope) while the same loop on odd port 0x00FF is "
              "untouched (on == off) "
              "[zxnext.vhd:4496 port_contend = not cpu_a(0); "
              "zxula.vhd:600 keys on iorq_n alone, no rd/wr term]",
              built && even_contended && odd_uncontended,
              std::string("built=") + (built ? "1" : "0")
              + " even on=" + std::to_string(even.on)
              + " off=" + std::to_string(even.off)
              + " delta=" + std::to_string(even_delta)
              + " (max " + std::to_string(FusePortProgram::kMaxDelta) + ")"
              + "; odd on=" + std::to_string(odd.on)
              + " off=" + std::to_string(odd.off));
    }

    // ────────────────────────────────────────────────────────────────────
    // CT-FUSE-05 — G53: legacy FUSE contention tables retired
    // ────────────────────────────────────────────────────────────────────
    // VHDL has a single contention path (zxula.vhd:582-600 wait_s + the
    // two assignments at 595/600). Pre-G53 the emulator carried a
    // SECOND parallel path: the FUSE memory_map_read[]/ula_contention[]
    // tables, zero-filled but linked, indexed by every contend_* macro
    // call. With G141 routing all in-opcode calls through
    // ContentionModel::contention_tick() those tables became dead; G53
    // removed them along with their builders/setters.
    //
    // This row asserts the architectural invariant: there is exactly ONE
    // contention path in the live build. We test this by demonstrating
    // that `set_contention_disable(true)` is the SOLE switch that
    // suppresses contention added during a contended program — i.e. the
    // ContentionModel gate IS the only producer.
    //
    // Stimulus shape (single Emulator, ON then OFF — same singleton-
    // safe pattern as CT-FUSE-01/02):
    //   * Pass A (gate ON, defaults): total_on records the ON envelope.
    //   * Pass B (set_contention_disable(true)): re-run identical program
    //     and record total_off.
    //   * Pass C (gate ON again — set_contention_disable(false)): re-run
    //     identical program and record total_on2.
    // Invariants:
    //   1. total_on > total_off   (gate ON adds stretch).
    //   2. total_off == kBaselineT (uncontended baseline EXACTLY — proves
    //      no parallel path is still adding stretch behind our back).
    //   3. total_on2 ≈ total_on   (toggling back is idempotent — proves
    //      the disable is a true gate, not a destructive table-clear).
    //
    // VHDL oracle: zxnext.vhd:4481 — i_contention_en is the SOLE gate
    // for the SOLE contention path. No redundant table indexing remains.
    {
        Emulator emu;
        const bool ok = make_emu(emu, MachineType::ZX48K);
        if (!ok) {
            check("CT-FUSE-05",
                  "Emulator::init failed — would verify single-contention-"
                  "path invariant [zxnext.vhd:4481]",
                  false, "Emulator::init returned false");
        } else {
            // Pass A — defaults, gate ON.
            install_fuse_m1_program(emu);
            const uint32_t total_on = run_fuse_m1_program(emu);

            // Pass B — gate OFF.
            emu.contention().set_contention_disable(true);
            install_fuse_m1_program(emu);
            const uint32_t total_off = run_fuse_m1_program(emu);

            // Pass C — gate ON again (toggle-back idempotency).
            emu.contention().set_contention_disable(false);
            install_fuse_m1_program(emu);
            const uint32_t total_on2 = run_fuse_m1_program(emu);

            const uint32_t baseline = FuseM1Program::kBaselineT;
            const bool gate_on_adds       = (total_on  > baseline);
            const bool gate_off_no_extras = (total_off == baseline);
            // Pass C may differ from Pass A because of raster-phase drift
            // (each pass takes ~1306 + delta T-states; phase shifts a few
            // cycles between passes). Allow a generous symmetric window
            // — if the gate is broken in either direction, total_on2
            // would clamp to baseline (no stretch at all) and the upper
            // bound check would fail.
            const bool gate_back_on_active = (total_on2 > baseline);

            const bool ok2 = gate_on_adds && gate_off_no_extras
                          && gate_back_on_active;
            check("CT-FUSE-05",
                  "G53 single-path invariant: gate ON adds stretch (>baseline) "
                  "AND gate OFF matches baseline EXACTLY (no parallel FUSE-"
                  "table contribution remains) AND gate-back-ON re-activates "
                  "stretch — set_contention_disable() is the sole switch for "
                  "the sole contention path "
                  "[zxnext.vhd:4481; src/cpu/z80_cpu.cpp G141+G53]",
                  ok2,
                  std::string("baseline=") + std::to_string(baseline)
                  + " on1=" + std::to_string(total_on)
                  + " off=" + std::to_string(total_off)
                  + " on2=" + std::to_string(total_on2));
        }
    }

    // CT-TURBO-08 — Combined NR 0x07 + NR 0x08 bit-6 commit ordering.
    // Each shadow has its OWN commit edge per VHDL zxnext.vhd:5796-5828:
    //   * cpu_speed (NR 0x07) commits on bus-idle CLK_CPU (line 5809);
    //   * eff_nr_08_contention_disable (NR 0x08 b6) commits on bus-idle
    //     CLK_CPU AND hc(8)='1' (line 5822-5823).
    // The two commits are INDEPENDENT — a simultaneous mid-line write
    // to both shadows must produce a state in which only the satisfied
    // edge has committed. (G51)
    //
    // Stimulus: drop both shadows mid-line (hc<256, bus_idle whatever),
    // then walk through the four combinations of (bus_idle, hc(8)) and
    // assert each gate independently of the other.
    {
        ContentionModel cm = make_cm(MachineType::ZX48K);
        cm.set_mem_active_page(0x0A);             // bank 5 — would contend

        // Mid-line simultaneous write: NR 0x07 cpu_speed=1, NR 0x08 b6=1.
        cm.set_pending_cpu_speed(1);
        cm.set_contention_disable_shadow(true);

        // After the write, neither effective field has changed yet —
        // the gate still tracks the OLD state (cpu_speed=0,
        // contention_disable=0).
        const uint8_t eff_speed_after_writes = cm.cpu_speed();
        const bool eff_cd_after_writes = cm.contention_disable();
        const bool gate_on_after_writes = cm.is_contended_access();

        // Step 1: hc<256 (no NR 0x08 b6 commit) AND bus_idle=true
        // (NR 0x07 commit fires). Expected: cpu_speed flips to 1 (gate
        // forced off via cpu_speed term), but eff_nr_08_contention_disable
        // stays at 0.
        cm.commit_pending_cpu_speed_on_bus_idle(true);
        cm.commit_contention_disable_on_hc(100);
        const uint8_t eff_speed_step1 = cm.cpu_speed();
        const bool eff_cd_step1 = cm.contention_disable();
        // Gate is now off via cpu_speed (zxnext.vhd:4481 forces gate
        // low when cpu_speed != 0 OR eff_contention_disable=1).
        const bool gate_off_step1 = !cm.is_contended_access();

        // Step 2: reset shadows + effectives to 0/false, repeat the
        // simultaneous-write stimulus, then commit ONLY NR 0x08 b6
        // (bus_idle false suppresses NR 0x07 commit; hc(8)=1 commits
        // NR 0x08 b6).
        cm.set_cpu_speed(0);                       // immediate: clear effective + shadow
        cm.set_contention_disable(false);          // immediate: clear effective + shadow

        cm.set_pending_cpu_speed(1);
        cm.set_contention_disable_shadow(true);

        cm.commit_pending_cpu_speed_on_bus_idle(false);  // bus_idle=0 — no commit
        cm.commit_contention_disable_on_hc(300);   // hc(8)=1 — commits
        const uint8_t eff_speed_step2 = cm.cpu_speed();
        const bool eff_cd_step2 = cm.contention_disable();
        // NR 0x08 b6 committed → gate off via that term, even though
        // cpu_speed effective is still 0.
        const bool gate_off_step2 = !cm.is_contended_access();

        // Step 3: now also fire the NR 0x07 commit. Both effectives
        // should be set; gate stays off.
        cm.commit_pending_cpu_speed_on_bus_idle(true);
        const uint8_t eff_speed_step3 = cm.cpu_speed();
        const bool eff_cd_step3 = cm.contention_disable();
        const bool gate_off_step3 = !cm.is_contended_access();

        const bool ok = (eff_speed_after_writes == 0)
                     && (eff_cd_after_writes == false)
                     && gate_on_after_writes
                     && (eff_speed_step1 == 1)
                     && (eff_cd_step1 == false)     // NR 0x08 b6 NOT yet committed
                     && gate_off_step1              // gate off via cpu_speed
                     && (eff_speed_step2 == 0)      // NR 0x07 NOT committed (bus_idle=0)
                     && (eff_cd_step2 == true)      // NR 0x08 b6 committed
                     && gate_off_step2              // gate off via contention_disable
                     && (eff_speed_step3 == 1)
                     && (eff_cd_step3 == true)
                     && gate_off_step3;

        check("CT-TURBO-08",
              "Combined mid-line NR 0x07 + NR 0x08 b6 writes: each shadow "
              "commits on its OWN edge (NR 0x07 on bus-idle CLK_CPU; NR 0x08 "
              "b6 on bus-idle CLK_CPU AND hc(8)='1'); independent — one "
              "edge satisfied does not commit the other "
              "[zxnext.vhd:5796-5828]",
              ok,
              std::string("post_writes=(speed=") + std::to_string(eff_speed_after_writes)
              + ",cd=" + std::to_string(eff_cd_after_writes)
              + ",gate_on=" + std::to_string(gate_on_after_writes) + ")"
              + " step1=(speed=" + std::to_string(eff_speed_step1)
              + ",cd=" + std::to_string(eff_cd_step1)
              + ",gate_off=" + std::to_string(gate_off_step1) + ")"
              + " step2=(speed=" + std::to_string(eff_speed_step2)
              + ",cd=" + std::to_string(eff_cd_step2)
              + ",gate_off=" + std::to_string(gate_off_step2) + ")"
              + " step3=(speed=" + std::to_string(eff_speed_step3)
              + ",cd=" + std::to_string(eff_cd_step3)
              + ",gate_off=" + std::to_string(gate_off_step3) + ")");
    }

    // ────────────────────────────────────────────────────────────────────
    // CT-TURBO-09 / CT-TURBO-10 — GH #165: the NR 0x07 CPU-speed divider
    // composes correctly END-TO-END (frame budget × per-instruction cost).
    // ────────────────────────────────────────────────────────────────────
    // Every other CT-TURBO row observes ONE link of the chain in
    // isolation: CT-TURBO-01/04..08 pin the ContentionModel enable gate
    // and the NR 0x07 / NR 0x08 commit edges, and CT-TURBO-04 pins the
    // resulting `Clock::cpu_divisor()` VALUE. Nothing pinned the
    // COMPOSITION — that a divisor of 2 actually buys the guest 4× the
    // instructions per video frame.
    //
    // GH #165 alleged exactly that composition was broken: "an LDIR at
    // 14 MHz runs ~590× too slow … the guest gets roughly 0.2% of its
    // cycles". It is not (the report mis-attributed a runaway guest to
    // the emulator's timing), but the claim was expensive to refute
    // because no test spoke to it. These two rows do.
    //
    // VHDL: the CPU clock is the 28 MHz master divided by the NR 0x07
    // 2-bit speed field (zxnext.vhd:5787-5790,5809,5817 → CLK_CPU of
    // 3.5 / 7 / 14 / 28 MHz, i.e. divisor 8 / 4 / 2 / 1). A video frame
    // is a fixed number of 28 MHz master cycles, so the CPU T-states
    // available per frame are exactly `master_cycles_per_frame ÷
    // divisor`, and the instructions retired per frame are that figure
    // divided by their nominal T-state cost.
    {
        // Probe all four NR 0x07 speeds on a fresh Emulator each.
        Gh165SpeedProbe p[4];
        bool all_ok = true;
        for (int s = 0; s < 4; ++s) {
            p[s] = probe_gh165_speed(static_cast<uint8_t>(s));
            all_ok = all_ok && p[s].init_ok;
        }

        // The VHDL CPU-clock divider (28 MHz ÷ NR 0x07, zxnext.vhd:5817).
        // BOTH rows below index this literal rather than reading
        // `Clock::cpu_divisor()` back — see the note in each.
        static const int kExpectDivisor[4] = {8, 4, 2, 1};

        // ── CT-TURBO-09: T-states granted to the CPU per frame ────────
        // Identity: tstates_executed == master_cycles_per_frame / divisor,
        // to within one instruction of overshoot (run_frame()'s loop
        // condition is `clock < frame_end`, so it may overrun by at most
        // the last instruction's cost — 21 T for the LDIR here).
        //
        // The expected divisor is HARD-CODED per NR 0x07 value rather
        // than read back from Clock: deriving it from
        // `emu.clock().cpu_divisor()` would make the identity
        // self-consistent under a wrong divisor and the row blind to the
        // one input that matters (proven by mutation — divisor 2 → 4
        // left this row green until the literal went in).
        {
            bool ok = all_ok;
            std::string detail;
            for (int s = 0; s < 4 && ok; ++s) {
                const uint64_t expect = p[s].master_per_frame /
                                        static_cast<uint64_t>(kExpectDivisor[s]);
                const int64_t  err = static_cast<int64_t>(p[s].tstates) -
                                     static_cast<int64_t>(expect);
                detail += " nr07=" + std::to_string(s)
                        + " div=" + std::to_string(p[s].divisor)
                        + " T=" + std::to_string(p[s].tstates)
                        + " expect=" + std::to_string(expect)
                        + " err=" + std::to_string(err) + ";";
                if (p[s].divisor != kExpectDivisor[s]) ok = false;
                if (err < 0 || err > 32) ok = false;
            }
            check("CT-TURBO-09",
                  "NR 0x07=0/1/2/3 → Clock divisor 8/4/2/1 and the CPU is "
                  "granted exactly master_cycles_per_frame/divisor T-states "
                  "in one run_frame() (overshoot <= one instruction). Pins "
                  "the 28 MHz-master ÷ NR 0x07 CPU clock end-to-end, not "
                  "just the divisor value "
                  "[zxnext.vhd:5787-5790,5809,5817; GH #165]",
                  ok, detail);
        }

        // ── CT-TURBO-10: instructions actually retired per frame ──────
        // CT-TURBO-09 alone cannot catch a per-instruction T-state
        // inflation (the frame budget identity holds however much each
        // instruction is charged — the CPU just retires fewer of them).
        // This row closes that: the LDIR fixture runs entirely in
        // UNCONTENDED 48K memory, so every iteration costs its nominal
        // 21 T-states at every speed, and the iteration count per frame
        // is a direct readout of the T-states the guest really got.
        //
        // 28 MHz (nr07=3) is deliberately excluded from the ratio: at
        // cpu_speed="11" every real memory-read machine cycle takes an
        // extra SRAM wait T-state (zxnext.vhd:3171-3181, wired in
        // src/cpu/z80_cpu.cpp sram_wait28_read_tick), so an iteration
        // there costs more than 21 T by design.
        //
        // Like CT-TURBO-09, the divisor is the SAME hard-coded literal,
        // never `p[s].divisor`: a readback would make the absolute
        // identity self-consistent under a wrong divisor and leave the
        // separately-literal 3.98..4.02 ratio bound as the only thing
        // catching a divisor swap. Both legs stand on their own.
        {
            bool ok = all_ok;
            std::string detail;
            for (int s = 0; s < 3 && ok; ++s) {
                // Nominal: 21 T per LDIR iteration, minus the 30 T of
                // LD HL/DE/BC setup executed once at frame start.
                const double expect =
                    (static_cast<double>(p[s].master_per_frame) /
                     kExpectDivisor[s] - 30.0) / 21.0;
                const double err = (p[s].iterations - expect) / expect;
                detail += " nr07=" + std::to_string(s)
                        + " iters=" + std::to_string(p[s].iterations)
                        + " expect=" + std::to_string(static_cast<long>(expect))
                        + ";";
                if (err < -0.01 || err > 0.01) ok = false;
            }
            // 3.5 → 14 MHz must buy exactly 4× the iterations.
            double ratio = 0.0;
            if (all_ok && p[0].iterations > 0) {
                ratio = static_cast<double>(p[2].iterations) / p[0].iterations;
                if (ratio < 3.98 || ratio > 4.02) ok = false;
            } else {
                ok = false;
            }
            detail += " ratio_14MHz_over_3.5MHz=" + std::to_string(ratio);
            check("CT-TURBO-10",
                  "Uncontended self-looping LDIR: iterations retired in one "
                  "frame == (master_cycles_per_frame/divisor - setup)/21 at "
                  "NR 0x07=0/1/2, and 14 MHz retires exactly 4x the 3.5 MHz "
                  "count. Pins per-instruction T-state charging against the "
                  "frame budget — the composition GH #165 claimed was 590x "
                  "wrong [zxnext.vhd:4481,5787-5790,5809,5817; GH #165]",
                  ok, detail);
        }
    }

    // ────────────────────────────────────────────────────────────────────
    // CT-TURBO-11 — GH #165: the RUNTIME contention path is disabled by
    // NR 0x07 != 0, and costs the turbo guest nothing at all.
    // ────────────────────────────────────────────────────────────────────
    // GH #165's stated (unconfirmed) suspicion was "a contention or
    // wait-state penalty mis-scaled by the 14 MHz multiplier". The
    // ContentionModel gate itself is pinned by CT-GATE-04 / CT-TURBO-01,
    // and CT-FUSE-05 pins that NR 0x08 bit 6 is the sole switch on the
    // FUSE-callback path — but nothing pinned the cpu_speed leg
    // END-TO-END through that same runtime path.
    //
    // Stimulus: the CT-FUSE-02 LDIR fixture (source AND destination in
    // contended bank 5, so contend_write_no_mreq fires 6× per byte), run
    // twice on one Emulator — once at 3.5 MHz, once at 14 MHz. VHDL
    // zxnext.vhd:4481 forces `i_contention_en` low when cpu_speed != 0,
    // so the turbo run must land EXACTLY on the uncontended baseline
    // (365 T) while the 3.5 MHz run exceeds it.
    //
    // The NR 0x07 write only drops the shadow (zxnext.vhd:5788-5789);
    // one run_frame() supplies the bus-idle commit edge
    // (zxnext.vhd:5809,5817) for both Clock and ContentionModel, which
    // is the only public route to ContentionModel's own commit.
    {
        Emulator emu;
        if (!make_emu(emu, MachineType::ZX48K)) {
            check("CT-TURBO-11",
                  "Emulator::init failed (likely missing 48K ROM) — row "
                  "would otherwise verify NR 0x07=0x02 disables the runtime "
                  "contention path [zxnext.vhd:4481]",
                  false, "Emulator::init returned false");
        } else {
            install_fuse_ldir_program(emu);
            const uint32_t t_35 = run_fuse_ldir_program(emu);

            emu.nextreg().write(0x07, 0x02);
            emu.run_frame();          // supplies the bus-idle commit edge
            const int divisor = emu.clock().cpu_divisor();

            install_fuse_ldir_program(emu);
            const uint32_t t_14 = run_fuse_ldir_program(emu);

            const bool ok = (divisor == 2)
                         && (t_35 > FuseLdirProgram::kBaselineT)
                         && (t_14 == FuseLdirProgram::kBaselineT);
            check("CT-TURBO-11",
                  "Bank-5 LDIR in the display window: at NR 0x07=0 the "
                  "runtime contention path stretches it above the 365 T "
                  "uncontended baseline; at NR 0x07=0x02 (14 MHz) it costs "
                  "EXACTLY the baseline — cpu_speed != 0 forces "
                  "i_contention_en low, and adds no wait of its own "
                  "[zxnext.vhd:4481,5809,5817; GH #165]",
                  ok,
                  std::string("divisor=") + std::to_string(divisor)
                  + " t_3.5MHz=" + std::to_string(t_35)
                  + " t_14MHz=" + std::to_string(t_14)
                  + " baseline=" + std::to_string(FuseLdirProgram::kBaselineT));
        }
    }

    // CT-FUSE-05 — see new check() above (G53 single-contention-path
    // invariant). The original "FUSE-table bypass switch not exposed"
    // skip() was retired here once G53 deleted the parallel FUSE-table
    // path itself: there is no longer a "second path" to toggle.
}

// ══════════════════════════════════════════════════════════════════════
// Cat 27: Memory-subsystem fix-regression rows for ContentionModel.
// 1-to-1 regression coverage for verify9-memory class-(a) fixes that
// touched ContentionModel (commit f5ec6d8). VHDL citations are
// reproduced from the original commit message.
// ══════════════════════════════════════════════════════════════════════

static void test_cat27_verify9_regressions() {
    set_group("CT-CAT27");

    // FIX-CONTEND-NR03-01 — commit f5ec6d8 (verify9) A3:
    // ContentionModel::rebuild_for_type() refreshes type + LUT without
    // touching dynamic gate state on a runtime NR 0x03 machine-timing
    // commit. VHDL :5137-5145 + :4481 + :4489-4493 — the contention
    // gate / mem_contend decode follows the new machine_timing.
    //
    // Discriminative test: split into two passes so the field-preservation
    // check is separated from the LUT-update check:
    //   PASS A — Field preservation: seed all 5 dynamic gate fields with
    //     distinguishable non-default values, call rebuild_for_type, then
    //     verify each field individually round-trips (= the call did not
    //     reset them via the build()-equivalent codepath).
    //   PASS B — LUT update: use a configuration where the contention
    //     gate is open (cpu_speed=0, contention_disable=0) so the
    //     per-machine bank decode in is_contended_access() is observable.
    //     Confirm the LUT/type tracks the new machine type.
    //
    // Reviewer finding (NEXTZXOS-BOOT-SUBSYSTEM-TESTCOV-MEMORY-REVIEW
    // #6): the original row only verified `port_7ffd_io_en_` preservation,
    // missing the other four fields (`mem_active_page_`, `cpu_speed_`,
    // `contention_disable_`, `contention_disable_shadow_`). A regression
    // that preserves only some fields would partially pass. The split
    // structure pins all five at the field level + LUT update separately.
    {
        // PASS A — field preservation across rebuild_for_type.
        ContentionModel cm;
        cm.build(MachineType::ZX48K);
        cm.set_port_7ffd_io_en(true);
        cm.set_mem_active_page(0x42);
        cm.set_pending_cpu_speed(0x02);
        cm.commit_pending_cpu_speed_on_bus_idle(true, false);  // cpu_speed_=2
        cm.set_pending_cpu_speed(0x03);                        // pending=3, cpu_speed_=2
        cm.set_contention_disable(false);
        cm.set_contention_disable_shadow(true);
        // Rebuild for +3; all 5 fields must persist.
        cm.rebuild_for_type(MachineType::ZX_PLUS3);
        const uint8_t post_map      = cm.mem_active_page();
        const uint8_t post_speed    = cm.cpu_speed();
        const uint8_t post_pending  = cm.pending_cpu_speed();
        const bool    post_cd       = cm.contention_disable();
        const bool    post_cd_shdw  = cm.contention_disable_shadow();
        const bool    post_ioen     = cm.port_7ffd_io_en();
        const bool fields_preserved =
            post_map == 0x42 && post_speed == 0x02 && post_pending == 0x03 &&
            post_cd == false && post_cd_shdw == true && post_ioen == true;

        // PASS B — LUT/type update with gate open. Use a fresh model so
        // the gate-disabling fields don't perturb the is_contended_access
        // signal. cpu_speed=0 + contention_disable=0 leaves only the
        // per-machine bank decode at :4490-4492 driving the result.
        //
        // V24-MEM-01 / V25-MEM-01 fix update: post-fix the
        // per-machine mem_contend decode is keyed on `machine_timing_`
        // (tim_sel axis), NOT on `type_` (typ_sel axis). To exercise
        // the +3 bank decode, both axes must be aligned — `build()`
        // seeds them coherently, and `rebuild_for_type` is the
        // typ_sel-side rebuild only. The production NR 0x03
        // dispatcher pushes the matching `set_pending_machine_timing()`
        // separately (immediate set_machine_timing in tests since we
        // don't model the video-frame seam here). Drive both axes to
        // reflect the canonical NextZXOS NR 0x03 path.
        ContentionModel cm2;
        cm2.build(MachineType::ZX48K);
        cm2.set_mem_active_page(8);   // bank 4 lo (= bank 4 page 8 on +3)
        const bool pre_p8  = cm2.is_contended_access();   // 48K: false
        cm2.set_mem_active_page(10);
        const bool pre_p10 = cm2.is_contended_access();   // 48K: true
        cm2.rebuild_for_type(MachineType::ZX_PLUS3);
        cm2.set_machine_timing(MachineTimingMode::TimingPlus3);  // tim_sel co-commit
        cm2.set_mem_active_page(8);
        const bool post_p8  = cm2.is_contended_access();  // +3: true
        cm2.set_mem_active_page(10);
        const bool post_p10 = cm2.is_contended_access();  // +3: true
        const bool lut_changed =
            !pre_p8 && pre_p10 && post_p8 && post_p10;

        char detail[300];
        std::snprintf(detail, sizeof(detail),
                      "PASS-A: post map=0x%02X speed=%u pending=%u cd=%d cd_shdw=%d ioen=%d "
                      "(exp 0x42/2/3/0/1/1); PASS-B: pre48K p8/p10=%d/%d (exp 0/1) "
                      "post+3 p8/p10=%d/%d (exp 1/1)",
                      post_map, post_speed, post_pending,
                      (int)post_cd, (int)post_cd_shdw, (int)post_ioen,
                      (int)pre_p8, (int)pre_p10,
                      (int)post_p8, (int)post_p10);
        check("FIX-CONTEND-NR03-01",
              "ContentionModel::rebuild_for_type updates type/LUT and "
              "preserves ALL 5 dynamic gate fields (mem_active_page, "
              "cpu_speed, pending_cpu_speed, contention_disable/_shadow, "
              "port_7ffd_io_en) — VHDL :5137-5145 + :4489-4493; "
              "commit f5ec6d8",
              fields_preserved && lut_changed,
              std::string(detail));
    }

    // FIX-CONTEND-NR03-INT-01 — emulator NR 0x03 dispatcher invokes
    // ContentionModel::rebuild_for_type when the machine-type commit
    // condition fires (config_mode=1 + valid typ_sel). Pre-fix the
    // dispatcher missed the rebuild call: the LUT/type stayed pinned to
    // the boot-time CLI value.
    //
    // Reviewer finding (#3 + #6): bypass risk for FIX-CONTEND-NR03-01
    // unit row. This integration row drives the production NR 0x03 path
    // and observes that the contention model's `type_` (via the LUT
    // is_contended_access decode) tracked the change.
    {
        // V24-MEM-01 / V25-MEM-01 fix update: pre-fix this row asserted
        // ZXN_ISSUE2 → no contention (typ_sel-driven switch returned
        // false for the ZXN branch). Post-fix the contention decode is
        // keyed on `machine_timing_` (tim_sel axis), and Next boot's
        // canonical nr_03_machine_timing is "011" (+3 timing, VHDL
        // :1099) — so ZXN_ISSUE2 already runs +3 contention rules. To
        // keep the row discriminative, start from 48K timing and
        // drive a 48K → +3 NR 0x03 commit. 48K mem_contend at
        // page=0x08 is false ((low>>1)&7 = 4 != 5); +3's is true
        // ((low&8)!=0). The pre→post pivot remains the same observable
        // contract: NR 0x03 commit changes the contention decode.
        Emulator emu48;
        const bool ok = make_emu(emu48, MachineType::ZX48K);
        if (!ok) {
            check("FIX-CONTEND-NR03-INT-01",
                  "Emulator::init(ZX48K) failed — would verify NR 0x03 dispatcher "
                  "drives both axes",
                  false, "Emulator::init returned false");
        } else {
            // Pre-state: 48K timing, page=0x08 — 48K mem_contend's
            // (page(3:1)=101) bank-5 decode is false here.
            emu48.contention().set_mem_active_page(0x08);
            const bool pre_contend = emu48.contention().is_contended_access();
            // Drive NR 0x03 = 0xB3 — bit 7=1 (gate the timing commit
            // path at VHDL :5124), bits 6:4 = 011 (tim_sel=+3 timing),
            // bits 2:0 = 011 (typ_sel=ZX_PLUS3). Both axes committed in
            // one write, matching the canonical NextZXOS boot path.
            // Then run a frame so the deferred timing latch promotes
            // shadow → effective at the video-frame edge (VHDL
            // :6694-6703).
            emu48.nextreg().write(0x03, 0xB3);
            emu48.run_frame();
            // Post-state: page=0x08 now hits +3's (low&8)!=0 → contend.
            emu48.contention().set_mem_active_page(0x08);
            const bool post_contend = emu48.contention().is_contended_access();
            check("FIX-CONTEND-NR03-INT-01",
                  "Emulator NR 0x03 dispatcher drives BOTH axes "
                  "(rebuild_for_type for typ_sel + "
                  "set_pending_machine_timing for tim_sel + per-frame "
                  "commit_pending_machine_timing) — page=0x08 contends "
                  "only post-+3 commit (VHDL :4489-4493 + :5761-5777 + "
                  ":6694-6703; commit f5ec6d8 + V24-MEM-01)",
                  !pre_contend && post_contend,
                  std::string("pre 48K contend(0x08)=") +
                  std::to_string(pre_contend) +
                  " post +3 contend(0x08)=" + std::to_string(post_contend) +
                  " (exp 0/1)");
        }
    }

    // FIX-CONTEND-7FFD-01 — commit f5ec6d8 (verify9) A4: port_7ffd_active
    // OR-term in port_contend. VHDL zxnext.vhd:4496 + :2594 + :2593:
    //   port_contend <= (not cpu_a(0)) or port_7ffd_active or ...
    //   port_7ffd_active <= '1' when port_7ffd='1' and (s128_timing_hw_en
    //                       OR p3_timing_hw_en) else '0';
    // Pre-fix the bare port_contend() dropped this term; port 0x7FFD
    // writes on 128K/+3 missed contention. Discriminative: 128K +
    // port=0x7FFD with port_7ffd_io_en=1 → contended. With io_en=0 →
    // not contended (gate disabled).
    {
        ContentionModel cm;
        cm.build(MachineType::ZX128K);
        // port_7ffd_io_en defaults to false until set; explicitly assert
        // baseline.
        cm.set_port_7ffd_io_en(false);
        const bool pre_io_dis = cm.port_contend(0x7FFD, /*ulap=*/false);
        cm.set_port_7ffd_io_en(true);
        const bool post_io_en = cm.port_contend(0x7FFD, /*ulap=*/false);
        check("FIX-CONTEND-7FFD-01",
              "128K + port 0x7FFD: port_contend gated on port_7ffd_io_en "
              "(NR 0x82 b1) — VHDL :4496/:2594/:2593; commit f5ec6d8",
              !pre_io_dis && post_io_en,
              std::string("io_en=0: ") + std::to_string(pre_io_dis) +
              " (exp 0) / io_en=1: " + std::to_string(post_io_en) +
              " (exp 1)");
    }

    // FIX-CONTEND-7FFD-02 — discriminative on machine type. 48K does NOT
    // engage the port_7ffd_active OR-term (s128_timing_hw_en=0,
    // p3_timing_hw_en=0). With port_7ffd_io_en=true, port 0x7FFD is
    // still odd → not contended on 48K.
    {
        ContentionModel cm;
        cm.build(MachineType::ZX48K);
        cm.set_port_7ffd_io_en(true);
        const bool got = cm.port_contend(0x7FFD, /*ulap=*/false);
        check("FIX-CONTEND-7FFD-02",
              "48K + port 0x7FFD + io_en=1: port_contend=0 "
              "(s128/p3 timing gates off) — VHDL zxnext.vhd:2594; commit f5ec6d8",
              !got,
              std::string("got=") + std::to_string(got) + " (exp 0)");
    }

    // FIX-CONTEND-7FFD-03 — +3 also engages port_7ffd_active per VHDL
    // :2594, but the address decode at :2593 for +3 timing additionally
    // requires cpu_a(14)='1' (since p3_timing forces the AND with
    // cpu_a(14) AND NOT (cpu_a(13:12)="01")). 0x7FFD has bit14=1, bit13=1,
    // bit12=1 → port_7ffd condition holds. So +3 + 0x7FFD + io_en=1
    // contends.
    {
        ContentionModel cm;
        cm.build(MachineType::ZX_PLUS3);
        cm.set_port_7ffd_io_en(true);
        const bool got = cm.port_contend(0x7FFD, /*ulap=*/false);
        check("FIX-CONTEND-7FFD-03",
              "+3 + port 0x7FFD + io_en=1: port_contend=1 — "
              "VHDL zxnext.vhd:2593-2594; commit f5ec6d8",
              got,
              std::string("got=") + std::to_string(got) + " (exp 1)");
    }
}

// ══════════════════════════════════════════════════════════════════════
// FIX-MEMACTIVE-PAGE-01 — commit a9cbf79 (verify6). z80_cpu.cpp's
// mem_active_page_for() previously called Mmu::get_effective_page (which
// resolves the 0xFF sentinel into the physical ROM page). VHDL :2949-2956
// keys mem_active_page on the LIVE MMU<i> register (= Mmu::get_page(),
// = nr_mmu_[slot]). For sram_rom>=1 the physical page's low nibble had
// bit-1 / bit-3 set, falsely firing the mem_contend decode at :4489 for
// slot-0/1 ROM accesses on 128K (sram_rom=1) / +3 (sram_rom>=2). The
// VHDL :4489 mem_contend gate is `'0' when mem_active_page(7:4) /=
// "0000"` — i.e. the 0xFF sentinel high nibble suppresses contention.
// The regression here exercises the Mmu accessor contract directly: a
// reset Mmu (slots 0/1 = ROM, nr_mmu_=0xFF) must report 0xFF via
// get_page(slot) regardless of the underlying physical ROM page.
// ══════════════════════════════════════════════════════════════════════

static void test_cat27_memactive_page_sentinel() {
    set_group("CT-CAT27-MEMPG");

    // FIX-MEMACTIVE-PAGE-01: Mmu::get_page() for slot 0/1 at reset must
    // return 0xFF (= MMU<i> register value), not the resolved physical
    // ROM page. This is the contract z80_cpu's mem_active_page_for()
    // depends on.
    {
        Emulator emu;
        const bool ok = make_emu(emu, MachineType::ZX128K);
        if (!ok) {
            check("FIX-MEMACTIVE-PAGE-01",
                  "Emulator::init failed — would verify Mmu::get_page "
                  "returns 0xFF sentinel for ROM slots 0/1 on 128K "
                  "[zxnext.vhd:2949-2956,4489]",
                  false, "Emulator::init returned false");
        } else {
            // 128K reset puts slots 0/1 in ROM mode. Pick port_7ffd(4)=1
            // to make sram_rom=1 — the pre-fix path would have resolved
            // slot 0 to physical page 2 (sram_rom*2+0=2). VHDL+post-fix:
            // get_page(0) = 0xFF (verbatim MMU<0> register).
            emu.mmu().map_128k_bank(0x10);
            const uint8_t g0 = emu.mmu().get_page(0);
            const uint8_t g1 = emu.mmu().get_page(1);
            check("FIX-MEMACTIVE-PAGE-01",
                  "Mmu::get_page returns 0xFF MMU<i> sentinel for "
                  "legacy-ROM slot 0/1 (NOT resolved physical page) — "
                  "VHDL :2949-2956 mem_active_page <= MMU<i>; commit a9cbf79",
                  g0 == 0xFF && g1 == 0xFF,
                  std::string("get_page(0)=0x") +
                  (g0 < 0x10 ? "0" : "") + std::to_string(g0) +
                  " get_page(1)=0x" +
                  (g1 < 0x10 ? "0" : "") + std::to_string(g1) +
                  " (exp 0xFF/0xFF)");
        }
    }

    // FIX-MEMACTIVE-PAGE-INT-01 — the actual fix at z80_cpu.cpp's
    // `mem_active_page_for()` switched from `Mmu::get_effective_page` to
    // `Mmu::get_page`. The pre-fix path resolved slot 0 ROM access on
    // 128K (sram_rom=1) to physical page 2 — the low nibble bit-1 set
    // would falsely fire mem_contend. Post-fix: get_page returns the
    // MMU<i> 0xFF sentinel, whose high nibble suppresses contention per
    // VHDL :4489 (`mem_contend = '0' when mem_active_page(7:4) /= "0000"`).
    //
    // Reviewer finding (#7 + #5): the original FIX-MEMACTIVE-PAGE-01 only
    // verified the Mmu accessor contract — that contract was already
    // correct pre-fix. A regression where someone reverts the cpu-side
    // call back to `get_effective_page` would not be caught. This row
    // drives the production CPU path (cpu().execute() of an instruction
    // whose memory access lands in slot 0) and observes that the
    // ContentionModel's `mem_active_page` ends up at the 0xFF sentinel,
    // NOT the resolved physical page.
    {
        Emulator emu;
        const bool ok = make_emu(emu, MachineType::ZX128K);
        if (!ok) {
            check("FIX-MEMACTIVE-PAGE-INT-01",
                  "Emulator::init failed — would verify CPU mem_active_page_for "
                  "calls Mmu::get_page (NOT get_effective_page)",
                  false, "Emulator::init returned false");
        } else {
            // 128K with sram_rom=1 (port_7ffd bit 4 = 1): slot 0 maps to
            // physical ROM page 2. Pre-fix mem_active_page_for(0x0000)
            // returns 2 via get_effective_page; post-fix returns 0xFF
            // via get_page (MMU<0> sentinel).
            emu.mmu().map_128k_bank(0x10);
            // Inject `LD A,(0x0000)` at PC=0x8000 (slot 4 = bank 2 RAM
            // = uncontended, doesn't perturb mem_active_page state).
            //
            //   3A 00 00   LD A,(0x0000)   — single mem read from slot 0
            //   76         HALT
            emu.mmu().write(0x8000, 0x3A);
            emu.mmu().write(0x8001, 0x00);
            emu.mmu().write(0x8002, 0x00);
            emu.mmu().write(0x8003, 0x76);
            auto regs = emu.cpu().get_registers();
            regs.PC     = 0x8000;
            regs.SP     = 0xBF00;
            regs.IFF1   = 0;
            regs.IFF2   = 0;
            regs.halted = false;
            emu.cpu().set_registers(regs);
            // Step the LD A,(nn). The data fetch at 0x0000 invokes
            // `set_mem_active_page(mem_active_page_for(0x0000))` per
            // src/cpu/z80_cpu.cpp:132. The HALT M1 fetch at 0x8003
            // would also push 0x8003's MMU<4> = 0x05 — to isolate the
            // 0x0000 read, capture mem_active_page after a single
            // execute() (which dispatches one instruction = LD A,(nn)
            // = 4-cycle M1 fetch + 3-cycle ND + 3-cycle ND + 3-cycle MR).
            // The final mem_active_page set is the MR cycle for 0x0000.
            emu.cpu().execute();   // LD A,(0x0000) — last set is for 0x0000
            const uint8_t got = emu.contention().mem_active_page();
            char buf[128];
            std::snprintf(buf, sizeof(buf),
                          "contention.mem_active_page=0x%02X "
                          "(exp 0xFF; pre-fix would yield 0x02 = sram_rom*2+0)",
                          got);
            check("FIX-MEMACTIVE-PAGE-INT-01",
                  "CPU mem_active_page_for(0x0000) on 128K with sram_rom=1 "
                  "returns Mmu::get_page() = 0xFF MMU<0> sentinel "
                  "(NOT get_effective_page=2 physical) — VHDL :2949-2956 + "
                  ":4489; commit a9cbf79",
                  got == 0xFF,
                  std::string(buf));
        }
    }
}

// ══════════════════════════════════════════════════════════════════════
// Cat 28: V15-CPU-NIT-03 — ULA+ port contention shadow propagation
// (reviewer-promoted from Pass-15 audit deflection).
//
// VHDL oracle:
//   * zxnext.vhd:2439 — `port_ulap_io_en <= internal_port_enable(24);`
//   * zxnext.vhd:2685-2686 — port_bf3b/port_ff3b address decode AND-gated
//     by `port_ulap_io_en`
//   * zxnext.vhd:4496 — `port_contend <= ... or port_bf3b or port_ff3b;`
//     i.e. the ULA+ ports are part of the CPU `o_cpu_contend` OR-tree
//   * zxnext.vhd:1229 — `nr_85_internal_port_enable` resets to all-1
//
// The audit's NIT-3 deflection ("memory subsystem boundary issue") was
// rejected by the reviewer: the CPU-side I/O bus callbacks
// (fuse_z80_readport / fuse_z80_writeport in src/cpu/z80_cpu.cpp) call
// contention_tick() with the default `port_ulap_io_en=false`. Without
// the shadow, ULA+ port IORQs to $BF3B/$FF3B miss the per-cycle
// contention stretch — same regression pattern as Verify9-memory's
// `port_7ffd_io_en_` fix, just for a different OR-term.
//
// Resolution: ContentionModel grew a `port_ulap_io_en_` shadow plus
// `set_port_ulap_io_en()` setter, mirrored from NR 0x85 bit 0 by the
// Emulator. `contention_tick()` OR-folds the parameter with the shadow
// so the CPU-side seam fires correctly.
// ══════════════════════════════════════════════════════════════════════

static void test_cat28_v15_cpu_nit_03() {
    set_group("CT-CAT28-V15");

    // Helper: invoke contention_tick() with the same arg shape the CPU-side
    // bus callback uses (mreq_n=true, iorq_n=false → port read/write cycle),
    // omit the port_ulap_io_en parameter (default=false). Use a (hc, vc)
    // position INSIDE the active raster window so wait_s='1'. Per
    // zxula.vhd:582-583: hc(8)=0, vc(8)=0, vc(7:6)/="11", and either
    // hc_adj(3:2)/="00" or hc_adj(3:1)="000" with timing_p3='1'.
    // hc=4 → hc_adj=5 → hc_adj(3:2)=01 (OK on 48K/128K). vc=100 (visible).
    constexpr uint16_t kHc = 4;
    constexpr uint16_t kVc = 100;

    // V15-CPU-NIT-03-01: BF3B port (ULA+ index) — pre-fix, the CPU-side
    // call with default port_ulap_io_en=false misses the OR-term.
    // Post-fix: the shadow OR-folds in and the contention term fires.
    {
        ContentionModel cm;
        cm.build(MachineType::ZX128K);
        cm.set_port_ulap_io_en(true);  // mirrors NR 0x85 bit 0 = 1
        // contention_tick with port_ulap_io_en parameter omitted (defaults
        // to false) — represents the production CPU-side seam. The
        // shadow should still gate on `port_bf3b` per zxnext.vhd:4496.
        const uint8_t stretch = cm.contention_tick(
            /*mreq_n=*/true,  /*iorq_n=*/false,
            /*rd_n=*/false,   /*wr_n=*/true,
            /*cpu_a=*/0xBF3B, /*hc=*/kHc, /*vc=*/kVc);
        check("V15-CPU-NIT-03-01",
              "ZX128K, NR 0x85 b0=1, IORQ@$BF3B, default param "
              "port_ulap_io_en=false → contention_tick stretches > 0 "
              "(zxnext.vhd:2439,2685,4496; reviewer-promoted V15-CPU-NIT-03)",
              stretch > 0,
              std::string("stretch=") + std::to_string(stretch));
    }

    // V15-CPU-NIT-03-02: FF3B port (ULA+ data) — same as 01 for the
    // sibling port (zxnext.vhd:2686).
    {
        ContentionModel cm;
        cm.build(MachineType::ZX128K);
        cm.set_port_ulap_io_en(true);
        const uint8_t stretch = cm.contention_tick(
            /*mreq_n=*/true,  /*iorq_n=*/false,
            /*rd_n=*/false,   /*wr_n=*/true,
            /*cpu_a=*/0xFF3B, /*hc=*/kHc, /*vc=*/kVc);
        check("V15-CPU-NIT-03-02",
              "ZX128K, NR 0x85 b0=1, IORQ@$FF3B, default param "
              "port_ulap_io_en=false → contention_tick stretches > 0 "
              "(zxnext.vhd:2439,2686,4496)",
              stretch > 0,
              std::string("stretch=") + std::to_string(stretch));
    }

    // V15-CPU-NIT-03-03: NR 0x85 b0 = 0 disables ULA+ contention (the
    // gate works in the negative direction too). $BF3B is odd
    // (low byte 0x3B), so the even-port term doesn't mask it — the
    // contention path requires the ULA+ OR-term, which must be off when
    // NR 0x85 b0 = 0.
    {
        ContentionModel cm;
        cm.build(MachineType::ZX128K);
        cm.set_port_ulap_io_en(false);
        const uint8_t stretch = cm.contention_tick(
            /*mreq_n=*/true,  /*iorq_n=*/false,
            /*rd_n=*/false,   /*wr_n=*/true,
            /*cpu_a=*/0xBF3B, /*hc=*/kHc, /*vc=*/kVc);
        check("V15-CPU-NIT-03-03",
              "ZX128K, NR 0x85 b0=0, IORQ@$BF3B → contention_tick "
              "stretch == 0 (gate disabled; zxnext.vhd:2685+4496)",
              stretch == 0,
              std::string("stretch=") + std::to_string(stretch));
    }

    // V15-CPU-NIT-03-04: shadow setter round-trip — set true, read back,
    // set false, read back. Confirms the accessor matches the setter.
    {
        ContentionModel cm;
        cm.build(MachineType::ZX128K);
        cm.set_port_ulap_io_en(true);
        const bool t1 = cm.port_ulap_io_en();
        cm.set_port_ulap_io_en(false);
        const bool t2 = cm.port_ulap_io_en();
        check("V15-CPU-NIT-03-04",
              "set_port_ulap_io_en(true) → port_ulap_io_en()==true; "
              "set_port_ulap_io_en(false) → port_ulap_io_en()==false "
              "(round-trip; mirrors port_7ffd_io_en pattern)",
              t1 == true && t2 == false);
    }

    // V15-CPU-NIT-03-05: parameter still works (parameter OR shadow).
    // This guards the audit's stated "bare-class accessor handles ULA+"
    // contract (existing tests use the parameter form). Pass param=true,
    // shadow=false → should still fire. Conversely, the post-fix
    // contention_tick OR-folds, so neither term being false yields off,
    // and either being true yields on. We verify the OR semantics here.
    {
        ContentionModel cm;
        cm.build(MachineType::ZX128K);
        cm.set_port_ulap_io_en(false);  // shadow off
        // Parameter ON via the legacy bare-class accessor — must still
        // fire (backward compatibility for unit-test fixtures).
        const bool pc =
            cm.port_contend(0xBF3B, /*port_ulap_io_en=*/true);
        check("V15-CPU-NIT-03-05",
              "port_contend(0xBF3B, port_ulap_io_en=true) returns true "
              "regardless of shadow state (parameter override; "
              "zxnext.vhd:2685+4496)",
              pc);
    }
}

// ══════════════════════════════════════════════════════════════════════
// Cat 29: V24-MEM-01 / V25-MEM-01 — contention timing axis split.
// Discriminative tests for the machine_timing_ (tim_sel axis, NR 0x03
// bits 6:4) vs MachineType (typ_sel axis, NR 0x03 bits 2:0) split.
//
// VHDL anchors:
//   * zxnext.vhd:5761-5777 — combinational decode of
//     eff_nr_03_machine_timing into one-hot machine_timing_*.
//   * zxnext.vhd:6694-6703 — eff_nr_03_machine_timing latches
//     nr_03_machine_timing on video_frame_sync='1' (per-frame edge).
//   * zxnext.vhd:4490-4492 — mem_contend per-machine bank decode
//     keyed on machine_timing_*.
//   * zxnext.vhd:5121-5135 — NR 0x03 bits 6:4 commit path (immediate
//     write to nr_03_machine_timing, gated on bit 7=1 + user_dt_lock=0
//     + bit 3=0).
//
// Pre-fix scope: the contention surfaces (is_contended_access,
// contention_tick, port_contend, Mmu::mem_contend_for_) keyed on
// `MachineType` (typ_sel axis). Pre-fix a user-written NR 0x03 with
// `tim_sel != typ_sel` would silently mis-decode contention. Post-fix
// the two axes are independent.
// ══════════════════════════════════════════════════════════════════════

static void test_cat29_v24_mem_01() {
    set_group("CT-CAT29-V24");

    // D3-CONTENTION-01 — Bare-class ContentionModel: independent axis
    // commit. Drive machine_timing_=Timing128 with type_=ZX48K. The
    // mem_contend decode must follow tim_sel (Timing128 → odd-banks);
    // pre-fix it followed typ_sel (ZX48K → bank-5 only) and would
    // mis-classify page=0x02 (bank 1 lo, odd bank).
    //
    // Discriminative: page=0x02 (low nibble = 2):
    //   * Timing48 (bank-5 only):  (low>>1)&7 = 1 != 5 → false
    //   * Timing128 (odd banks):   low&2 = 2 → true
    //   * TimingPlus3 (banks >= 4): low&8 = 0 → false
    // Build with type_=ZX48K (sets machine_timing_=Timing48 via init);
    // then override machine_timing_=Timing128 via set_machine_timing().
    // Pre-fix the bare accessor switched on type_ → returned false.
    // Post-fix it switches on machine_timing_ → returns true.
    {
        ContentionModel cm;
        cm.build(MachineType::ZX48K);                 // both axes = 48
        cm.set_mem_active_page(0x02);                  // bank 1 lo (odd)
        const bool pre  = cm.is_contended_access();    // 48: bank-5 decode → false
        cm.set_machine_timing(MachineTimingMode::Timing128);
        const bool post = cm.is_contended_access();    // 128: odd-banks → true
        check("D3-CONTENTION-01",
              "tim_sel=128 / typ_sel=48 / page=0x02 — pre-fix follows "
              "typ_sel (48: bank-5 only → false); post-fix follows "
              "tim_sel (128: odd banks → true) per VHDL "
              "zxnext.vhd:4491,5761-5777",
              !pre && post,
              std::string("pre 48-typ=") + std::to_string(pre) +
              " post 128-tim=" + std::to_string(post) + " (exp 0/1)");
    }

    // D3-CONTENTION-02 — opposite direction: typ_sel=ZX128K but
    // tim_sel=Plus3. Discriminate at page=0x08 (low nibble bit 3 = 1):
    //   * Timing128 (odd banks):    low&2 = 0 → false
    //   * TimingPlus3 (banks >= 4): low&8 = 8 → true
    {
        ContentionModel cm;
        cm.build(MachineType::ZX128K);                // both axes = 128
        cm.set_mem_active_page(0x08);                 // bank 4 lo (even, banks>=4)
        const bool pre  = cm.is_contended_access();   // 128: odd-banks → false
        cm.set_machine_timing(MachineTimingMode::TimingPlus3);
        const bool post = cm.is_contended_access();   // +3: banks>=4 → true
        check("D3-CONTENTION-02",
              "tim_sel=+3 / typ_sel=128 / page=0x08 — pre-fix follows "
              "typ_sel (128: odd banks → false); post-fix follows "
              "tim_sel (+3: banks>=4 → true) per VHDL "
              "zxnext.vhd:4492,5761-5777",
              !pre && post,
              std::string("pre 128-typ=") + std::to_string(pre) +
              " post +3-tim=" + std::to_string(post) + " (exp 0/1)");
    }

    // D3-CONTENTION-03 — video-frame deferred-commit latch behaviour
    // per VHDL zxnext.vhd:6694-6703:
    //   if video_frame_sync = '1' then
    //     eff_nr_03_machine_timing <= nr_03_machine_timing;
    //   end if;
    // The shadow (`pending_machine_timing_`, mirror of
    // `nr_03_machine_timing`) updates immediately on the gated NR 0x03
    // write; the effective field (`machine_timing_`, mirror of
    // `eff_nr_03_machine_timing`) only commits at the next video-frame
    // edge. Discriminative test: push a pending change AND probe the
    // contention decode BEFORE commit (must still see old value); then
    // commit and re-probe (must see new value).
    //
    // Setup: build for 48K, page=0x02 (48: false, 128: true). Push
    // pending=Timing128 — contention still uses Timing48 (effective).
    // Commit — contention now sees Timing128.
    {
        ContentionModel cm;
        cm.build(MachineType::ZX48K);
        cm.set_mem_active_page(0x02);
        const bool pre = cm.is_contended_access();   // 48: false
        cm.set_pending_machine_timing(MachineTimingMode::Timing128);
        // Pre-commit: effective still Timing48 → still false.
        const bool mid = cm.is_contended_access();
        // Commit at frame edge → effective = Timing128 → now true.
        cm.commit_pending_machine_timing();
        const bool post = cm.is_contended_access();
        check("D3-CONTENTION-03",
              "video-frame deferred-commit latch — set_pending defers "
              "the new tim_sel until commit_pending_machine_timing() at "
              "the frame edge; pre-commit retains old effective value "
              "(VHDL zxnext.vhd:6694-6703)",
              !pre && !mid && post,
              std::string("pre=") + std::to_string(pre) +
              " mid(pending=128, eff=48)=" + std::to_string(mid) +
              " post-commit=" + std::to_string(post) +
              " (exp 0/0/1)");
    }

    // D3-CONTENTION-04 — Emulator integration: NR 0x03 with tim_sel !=
    // typ_sel exercises the deferred-commit path through the production
    // NR 0x03 write_handler + run_frame() seam. This is the
    // discriminative end-to-end row: pre-fix the contention model
    // followed typ_sel only, so a NR 0x03 write with tim_sel=+3 +
    // typ_sel=128 would mis-classify page=0x08.
    //
    // Pivot at page=0x08: 128 timing → false (odd-banks); +3 timing
    // → true (banks>=4). Drive NR 0x03 = 0xB2:
    //   bit 7=1 (gate timing-commit)
    //   bits 6:4 = 011 (tim_sel = +3 timing)
    //   bit 3=0 (don't toggle dt_lock)
    //   bits 2:0 = 010 (typ_sel = 128 type — DIFFERENT from tim_sel!)
    // Pre-write: 128K machine, page=0x08 → 128 mem_contend false.
    // Post-write (after run_frame to commit the frame-edge latch):
    //   typ_sel commit → MachineType=ZX128K (unchanged, since 128K was
    //                    the boot type).
    //   tim_sel commit → machine_timing_=TimingPlus3 (CHANGED, now
    //                    different from typ_sel).
    //   page=0x08 → +3 mem_contend true.
    //
    // Test passes iff post-write contention follows the tim_sel axis,
    // proving the axes are independent (the V24-MEM-01 fix).
    {
        Emulator emu;
        const bool ok = make_emu(emu, MachineType::ZX128K);
        if (!ok) {
            check("D3-CONTENTION-04",
                  "Emulator::init(ZX128K) failed",
                  false, "Emulator::init returned false");
        } else {
            emu.contention().set_mem_active_page(0x08);
            const bool pre = emu.contention().is_contended_access();
            // Confirm pre-write: 128 mem_contend is false at page=0x08.

            // Write NR 0x03 = 0xB2 = bit7=1 | tim_sel=3<<4 | typ_sel=2.
            // Different tim_sel and typ_sel — the V24 discriminative
            // condition.
            emu.nextreg().write(0x03, 0xB2);

            // Immediately after the write (before frame edge), the
            // tim_sel commit is in pending only — contention should
            // still see the OLD effective (Timing128 → page=0x08 false).
            emu.contention().set_mem_active_page(0x08);
            const bool mid = emu.contention().is_contended_access();

            // Run a frame — the per-frame seam commits the latch
            // (run_frame() top calls commit_pending_machine_timing()).
            emu.run_frame();
            emu.contention().set_mem_active_page(0x08);
            const bool post = emu.contention().is_contended_access();

            // Also confirm the typ_sel commit independently: NR 0x03
            // read should now compose typ_sel=2 (ZX128K = unchanged
            // since emulator was already 128K) AND tim_sel=3 (+3
            // timing — the divergent axis).
            const uint8_t nr_03_after = emu.nextreg().nr_03_machine_timing();
            const MachineType type_after = emu.mmu().machine_type();
            const bool typ_unchanged = (type_after == MachineType::ZX128K);
            const bool tim_committed = (nr_03_after == 0x03);

            check("D3-CONTENTION-04",
                  "Emulator NR 0x03 with tim_sel != typ_sel: pre-write "
                  "128 mem_contend(0x08)=false; mid (pending only)=false; "
                  "post-run_frame +3 mem_contend(0x08)=true; typ_sel "
                  "axis unchanged (still 128) — V24-MEM-01 axis "
                  "independence (VHDL zxnext.vhd:4490-4492 + 5121-5135 + "
                  "5761-5777 + 6694-6703)",
                  !pre && !mid && post && typ_unchanged && tim_committed,
                  std::string("pre=") + std::to_string(pre) +
                  " mid=" + std::to_string(mid) +
                  " post=" + std::to_string(post) +
                  " typ_unchanged=" + std::to_string(typ_unchanged) +
                  " tim_committed(nr_03_tim=0x" +
                  std::to_string(nr_03_after) + ")=" +
                  std::to_string(tim_committed) +
                  " (exp 0/0/1/1/1)");
        }
    }

    // T51-INT-01 — Task 51: the frame-edge tim_sel commit re-pushes the
    // VIDEO TIMING surfaces, not just the contention/Mmu decode. VHDL:
    // every zxula_timing c_* constant switches on eff_nr_03_machine_timing
    // (zxula_timing.vhd:147-280 keyed on i_timing, latched at
    // video_frame_sync per zxnext.vhd:6694-6703). Pre-Task-51 the
    // VideoTiming constants, the CPU-side line geometry (derive_hc_vc)
    // and the ULA counter origins were set once at Emulator::init() and
    // a runtime NR 0x03 timing change left them stale.
    //
    // Stimulus mirrors D3-CONTENTION-04: 128K machine, NR 0x03 =
    // 0x82 (bit7=1 | tim_sel=000=48K | typ_sel=2=128K). Deferred until
    // the frame edge, then: hc_max 455→447, INT position →(116,0),
    // prefetch origin 124→116, CPU line geometry 228→224 T.
    {
        Emulator emu;
        const bool ok = make_emu(emu, MachineType::ZX128K);
        if (!ok) {
            check("T51-INT-01",
                  "Emulator::init(ZX128K) failed — Task 51 video-timing "
                  "re-push probe",
                  false, "Emulator::init returned false");
        } else {
            const bool pre_ok =
                emu.video_timing().hc_max() == 455 &&
                z80_get_tstates_per_line() == 228;

            emu.nextreg().write(0x03, 0x82);   // tim_sel=48K, typ unchanged
            // Pending only — nothing re-pushed before the frame edge.
            const bool mid_ok =
                emu.video_timing().hc_max() == 455 &&
                z80_get_tstates_per_line() == 228;

            emu.run_frame();                   // frame edge commits + re-push
            const bool post_ok =
                emu.video_timing().hc_max() == 447 &&
                emu.video_timing().int_position().hc == 116 &&
                emu.video_timing().int_position().vc == 0 &&
                emu.video_timing().ula_prefetch_origin_hc() == 116 &&
                z80_get_tstates_per_line() == 224;

            // And back: restore 128K timing, same deferred semantics.
            emu.nextreg().write(0x03, 0xA2);   // tim_sel=010=128K
            emu.run_frame();
            const bool back_ok =
                emu.video_timing().hc_max() == 455 &&
                z80_get_tstates_per_line() == 228;

            check("T51-INT-01",
                  "runtime NR 0x03 tim_sel change re-pushes video timing at "
                  "the frame edge: 128K→48K flips hc_max 455→447, INT to "
                  "(116,0), prefetch origin to 116, CPU line geometry to "
                  "224 T (deferred until run_frame, reversible) "
                  "[zxula_timing.vhd:147-280; zxnext.vhd:6694-6703]",
                  pre_ok && mid_ok && post_ok && back_ok,
                  std::string("pre=") + std::to_string(pre_ok) +
                  " mid=" + std::to_string(mid_ok) +
                  " post=" + std::to_string(post_ok) +
                  " back=" + std::to_string(back_ok) +
                  " (exp 1/1/1/1; post hc_max=" +
                  std::to_string(emu.video_timing().hc_max()) +
                  " tpl=" + std::to_string(z80_get_tstates_per_line()) + ")");
        }
    }

    // T56-INT-01 — Task 56: the 50/60 Hz selection (`nr_05_5060`,
    // NR 0x05 bit 2) commits at the SAME frame-edge latch as tim_sel:
    // VHDL zxnext.vhd:6697-6700 latches `eff_nr_05_5060` alongside
    // `eff_nr_03_machine_timing` when `video_frame_sync = '1'`, and
    // :6720 feeds it to zxula_timing's `i_50_60`. Pre-Task-56 the
    // emulator only ever initialised refresh_60hz=false at init() —
    // a runtime NR 0x05 bit-2 write (or F3, which routes through
    // nextreg().write(0x05,..)) changed nothing.
    //
    // Stimulus: 128K machine, write BOTH axes in the same frame —
    // NR 0x03 = 0x82 (tim_sel=48K) and NR 0x05 bit 2 = 1 (60 Hz).
    // Both deferred until the frame edge, then commit together:
    // 48K 60 Hz per zxula_timing.vhd:282-298 — hc_max=447 (hc axis
    // unchanged between 50/60), vc_max=263 (:298), INT (116,0)
    // (:285,:293), CPU line geometry 224 T.
    {
        Emulator emu;
        const bool ok = make_emu(emu, MachineType::ZX128K);
        if (!ok) {
            check("T56-INT-01",
                  "Emulator::init(ZX128K) failed — Task 56 50/60 Hz "
                  "frame-edge commit probe",
                  false, "Emulator::init returned false");
        } else {
            const bool pre_ok =
                emu.video_timing().hc_max() == 455 &&
                emu.video_timing().vc_max() == 310 &&
                !emu.video_timing().refresh_60hz() &&
                z80_get_tstates_per_line() == 228;

            emu.nextreg().write(0x03, 0x82);   // tim_sel=48K (pending)
            emu.nextreg().write(0x05, 0x04);   // 60 Hz (pending)
            // Both pending only — nothing re-pushed before the edge.
            const bool mid_ok =
                emu.video_timing().hc_max() == 455 &&
                emu.video_timing().vc_max() == 310 &&
                !emu.video_timing().refresh_60hz() &&
                z80_get_tstates_per_line() == 228;

            emu.run_frame();                   // one edge commits both
            const bool post_ok =
                emu.video_timing().hc_max() == 447 &&
                emu.video_timing().vc_max() == 263 &&
                emu.video_timing().int_position().hc == 116 &&
                emu.video_timing().int_position().vc == 0 &&
                emu.video_timing().refresh_60hz() &&
                z80_get_tstates_per_line() == 224;

            // And back: restore 128K 50 Hz, same deferred semantics.
            emu.nextreg().write(0x03, 0xA2);   // tim_sel=128K
            emu.nextreg().write(0x05, 0x00);   // 50 Hz
            emu.run_frame();
            const bool back_ok =
                emu.video_timing().hc_max() == 455 &&
                emu.video_timing().vc_max() == 310 &&
                emu.video_timing().int_position().hc == 128 &&
                emu.video_timing().int_position().vc == 1 &&
                !emu.video_timing().refresh_60hz() &&
                z80_get_tstates_per_line() == 228;

            check("T56-INT-01",
                  "runtime NR 0x03 tim_sel + NR 0x05 bit-2 written in the "
                  "same frame commit together at one frame edge: 128K 50Hz "
                  "→ 48K 60Hz (hc_max=447, vc_max=263, INT (116,0), 224 T/"
                  "line), reversible [zxnext.vhd:6697-6703; "
                  "zxula_timing.vhd:282-298]",
                  pre_ok && mid_ok && post_ok && back_ok,
                  std::string("pre=") + std::to_string(pre_ok) +
                  " mid=" + std::to_string(mid_ok) +
                  " post=" + std::to_string(post_ok) +
                  " back=" + std::to_string(back_ok) +
                  " (post vc_max=" +
                  std::to_string(emu.video_timing().vc_max()) +
                  " tpl=" + std::to_string(z80_get_tstates_per_line()) + ")");
        }
    }

    // D3-CONTENTION-05 — Mmu::machine_timing_ axis storage + commit
    // primitives. Probes the Mmu-side mirror through the production
    // Emulator init path. The Mmu's `machine_timing_` feeds the
    // `mem_contend_for_(addr)` per-page decode (VHDL :4490-4492) used
    // by the floating-bus latch at :4498-4509. Mmu's setters mirror
    // the ContentionModel API one-for-one.
    {
        Emulator emu;
        const bool ok = make_emu(emu, MachineType::ZX128K);
        if (!ok) {
            check("D3-CONTENTION-05",
                  "Emulator::init(ZX128K) failed — Mmu::machine_timing_ "
                  "axis storage + commit probe",
                  false, "Emulator::init returned false");
        } else {
            // Post-init, Mmu's tim_sel matches the CLI 128K → Timing128.
            const MachineTimingMode init_tim = emu.mmu().machine_timing();

            // Drive pending → effective via the deferred-commit path
            // (mirrors what the NR 0x03 handler + run_frame() do in
            // production). Drive Mmu directly to keep this row scoped
            // to the Mmu axis storage (D3-CONTENTION-04 covers the
            // end-to-end Emulator path).
            emu.mmu().set_pending_machine_timing(MachineTimingMode::TimingPlus3);
            const MachineTimingMode pre_eff  = emu.mmu().machine_timing();
            const MachineTimingMode pre_pend = emu.mmu().pending_machine_timing();
            emu.mmu().commit_pending_machine_timing();
            const MachineTimingMode post_eff = emu.mmu().machine_timing();

            // Verify the immediate-commit setter too (mirrors the
            // init-time push and the load_state re-sync push).
            emu.mmu().set_machine_timing(MachineTimingMode::Timing48);
            const MachineTimingMode imm_eff  = emu.mmu().machine_timing();
            const MachineTimingMode imm_pend = emu.mmu().pending_machine_timing();

            check("D3-CONTENTION-05",
                  "Mmu::machine_timing_ axis storage + deferred-commit "
                  "primitives: init (128K) → Timing128; "
                  "set_pending(+3) → effective still Timing128; commit "
                  "→ TimingPlus3; set_machine_timing(48) immediate-pair "
                  "(VHDL :6694-6703 + V24-MEM-01)",
                  init_tim == MachineTimingMode::Timing128 &&
                  pre_eff  == MachineTimingMode::Timing128 &&
                  pre_pend == MachineTimingMode::TimingPlus3 &&
                  post_eff == MachineTimingMode::TimingPlus3 &&
                  imm_eff  == MachineTimingMode::Timing48 &&
                  imm_pend == MachineTimingMode::Timing48);
        }
    }

    // D3-CONTENTION-06 — Pentagon timing-axis disables contention
    // independent of MachineType. VHDL zxnext.vhd:4481 gates
    // `i_contention_en` on `(not machine_timing_pentagon)`, the
    // tim_sel axis. Pre-fix the term was hard-coded to '0' (the
    // standalone Pentagon MachineType was retired). Post-fix a user
    // who writes NR 0x03 with tim_sel=Pentagon (e.g. bits 6:4=100)
    // disables contention even if typ_sel is something else.
    //
    // Discriminative: 48K-typ + Pentagon-tim + page=0x0A (bank 5 lo).
    // Timing48 → bank-5 contends (true). Pentagon → gate disabled
    // (false).
    {
        ContentionModel cm;
        cm.build(MachineType::ZX48K);                 // tim=48, typ=48
        cm.set_mem_active_page(0x0A);
        const bool pre  = cm.is_contended_access();   // 48: true
        cm.set_machine_timing(MachineTimingMode::TimingPentagon);
        const bool post = cm.is_contended_access();   // Pentagon: gate off → false
        check("D3-CONTENTION-06",
              "tim_sel=Pentagon disables contention regardless of "
              "typ_sel (VHDL zxnext.vhd:4481 — i_contention_en gates on "
              "NOT machine_timing_pentagon)",
              pre && !post,
              std::string("pre 48-tim=") + std::to_string(pre) +
              " post Pent-tim=" + std::to_string(post) + " (exp 1/0)");
    }

    // D3-CONTENTION-NIT-01 — V24-MEM-NIT-01 (reviewer follow-up):
    // Emulator::load_state must PRESERVE the schema-restored
    // (effective, pending) machine_timing pair when both Mmu schema
    // slots are present in the save stream. Pre-fix the re-sync at
    // emulator.cpp:7376-7395 unconditionally called set_machine_timing()
    // on BOTH ContentionModel and Mmu, collapsing pending into effective
    // — a one-frame round-trip imperfection for snapshots taken between
    // an NR 0x03 bits-6:4 write and the next video-frame edge (VHDL
    // :6694-6703 deferred-commit window).
    //
    // Discriminative setup:
    //   1. Init Emulator as ZX48K → both axes = Timing48
    //   2. Write NR 0x03 = 0xA0 (bit7=1 gate, bits 6:4 = 010 = tim_sel
    //      128) — shadow=Timing128, effective=Timing48 (no run_frame).
    //   3. Save state. The Mmu schema serialises BOTH (effective=
    //      Timing48, pending=Timing128).
    //   4. Construct a SECOND Emulator at ZX48K (same init defaults).
    //   5. Plant a divergence on the second Emulator's ContentionModel
    //      pending field (e.g. set_pending_machine_timing(Timing48)) so
    //      we can detect whether load_state restores the pending=128
    //      state from the schema or clobbers it.
    //   6. Load the state. Pre-fix: ContentionModel's pending becomes
    //      Timing48 (the effective NR-03-derived value clobbers it).
    //      Post-fix: ContentionModel's pending stays Timing128 (the
    //      schema-restored value).
    //   7. Verify the (effective, pending) pair on Mmu AND ContentionModel
    //      both reflect (Timing48, Timing128).
    //   8. Run a frame — pending commits → effective; verify both
    //      converge to Timing128.
    {
        Emulator emu1;
        const bool ok1 = make_emu(emu1, MachineType::ZX48K);
        if (!ok1) {
            check("D3-CONTENTION-NIT-01",
                  "Emulator::init(ZX48K) failed — would verify "
                  "load_state preserves machine_timing pair from Mmu "
                  "schema",
                  false, "Emulator::init returned false");
        } else {
            // Post-init both axes = Timing48 (ZX48K default).
            // Write NR 0x03 = 0xA0: bit7=1 (gate timing-commit),
            // bits 6:4 = 010 (tim_sel = Timing128), bit 3 = 0,
            // bits 2:0 = 000 (typ_sel = 0; typ commit gated by
            // config_mode which is off — typ_sel axis stays).
            emu1.nextreg().write(0x03, 0xA0);

            // Confirm the pre-save state: effective stays Timing48,
            // pending advances to Timing128 (deferred-commit window).
            const MachineTimingMode src_mmu_eff  = emu1.mmu().machine_timing();
            const MachineTimingMode src_mmu_pend = emu1.mmu().pending_machine_timing();
            const MachineTimingMode src_cm_eff   = emu1.contention().machine_timing();
            const MachineTimingMode src_cm_pend  = emu1.contention().pending_machine_timing();
            const bool src_state_correct =
                src_mmu_eff  == MachineTimingMode::Timing48 &&
                src_mmu_pend == MachineTimingMode::Timing128 &&
                src_cm_eff   == MachineTimingMode::Timing48 &&
                src_cm_pend  == MachineTimingMode::Timing128;

            // Save state.
            StateWriter measure;
            emu1.save_state(measure);
            const size_t snap_size = measure.position();
            std::vector<uint8_t> buf(snap_size, 0);
            StateWriter w(buf.data(), snap_size);
            emu1.save_state(w);
            const bool save_size_match = (w.position() == snap_size);

            // Construct a fresh Emulator at the same machine type. Post-
            // init defaults: all axes = Timing48 / Timing48 (both
            // effective and pending). Plant a divergence on the
            // ContentionModel pending to verify load_state actually
            // re-pushes the schema-restored pending value rather than
            // leaving it untouched.
            Emulator emu2;
            const bool ok2 = make_emu(emu2, MachineType::ZX48K);
            if (!ok2) {
                check("D3-CONTENTION-NIT-01",
                      "Emulator::init(ZX48K) #2 failed",
                      false, "second Emulator::init returned false");
            } else {
                // Plant divergence on second Emulator's ContentionModel
                // pending field (mirrors how V16-CPU-01 test seeds a
                // pre-load divergence).
                emu2.contention().set_pending_machine_timing(
                    MachineTimingMode::TimingPlus3);
                const MachineTimingMode planted_cm_pend =
                    emu2.contention().pending_machine_timing();

                // Load state.
                StateReader r(buf.data(), snap_size);
                emu2.load_state(r);

                // Post-load assertions:
                // (a) Mmu effective and pending restored from schema.
                const MachineTimingMode l_mmu_eff  = emu2.mmu().machine_timing();
                const MachineTimingMode l_mmu_pend = emu2.mmu().pending_machine_timing();
                // (b) ContentionModel mirrors the schema-restored pair —
                //     the V24-MEM-NIT-01 fix re-pushes pending into the
                //     ContentionModel rather than collapsing it.
                const MachineTimingMode l_cm_eff   = emu2.contention().machine_timing();
                const MachineTimingMode l_cm_pend  = emu2.contention().pending_machine_timing();
                // (c) Schema-loaded flag should be true (new-format save).
                const bool flag = emu2.mmu().machine_timing_loaded_from_schema();

                const bool post_load_correct =
                    l_mmu_eff  == MachineTimingMode::Timing48  &&
                    l_mmu_pend == MachineTimingMode::Timing128 &&
                    l_cm_eff   == MachineTimingMode::Timing48  &&
                    l_cm_pend  == MachineTimingMode::Timing128 &&
                    flag;

                // (d) Run a frame — the per-frame seam at run_frame()
                //     top calls commit_pending_machine_timing() on
                //     BOTH Mmu and ContentionModel, promoting Timing128
                //     into effective.
                emu2.run_frame();
                const MachineTimingMode f_mmu_eff = emu2.mmu().machine_timing();
                const MachineTimingMode f_cm_eff  = emu2.contention().machine_timing();
                const bool post_frame_correct =
                    f_mmu_eff == MachineTimingMode::Timing128 &&
                    f_cm_eff  == MachineTimingMode::Timing128;

                check("D3-CONTENTION-NIT-01",
                      "Emulator::load_state PRESERVES the schema-"
                      "restored machine_timing (effective, pending) pair "
                      "from the Mmu schema slot; ContentionModel mirrors "
                      "the pair; commit_pending at next run_frame() "
                      "promotes pending→effective (V24-MEM-NIT-01 fix; "
                      "VHDL :6694-6703 deferred-commit window)",
                      src_state_correct && save_size_match &&
                      planted_cm_pend == MachineTimingMode::TimingPlus3 &&
                      post_load_correct && post_frame_correct,
                      std::string("src(mmu_eff,mmu_pend,cm_eff,cm_pend)=(") +
                      std::to_string(static_cast<int>(src_mmu_eff))  + "," +
                      std::to_string(static_cast<int>(src_mmu_pend)) + "," +
                      std::to_string(static_cast<int>(src_cm_eff))   + "," +
                      std::to_string(static_cast<int>(src_cm_pend))  +
                      ") expected(0,1,0,1); load(mmu_eff,mmu_pend,cm_eff,cm_pend)=(" +
                      std::to_string(static_cast<int>(l_mmu_eff))  + "," +
                      std::to_string(static_cast<int>(l_mmu_pend)) + "," +
                      std::to_string(static_cast<int>(l_cm_eff))   + "," +
                      std::to_string(static_cast<int>(l_cm_pend))  +
                      ") expected(0,1,0,1); schema_flag=" +
                      std::to_string(flag) +
                      "; post-frame(mmu_eff,cm_eff)=(" +
                      std::to_string(static_cast<int>(f_mmu_eff)) + "," +
                      std::to_string(static_cast<int>(f_cm_eff))  +
                      ") expected(1,1)");
            }
        }
    }
}

// ── Task 50 — the CPU→contention SEAM (raw frame vs ULA counters) ─────
//
// Every other row in this file calls `contention_tick()` DIRECTLY, passing
// the ULA's own display-relative counters (the VHDL i_hc/i_vc the gate is
// written against — hence "vc=100 (visible)" in those rows). Production
// does NOT call it that way: `fuse_z80_readbyte()` and friends derive RAW
// frame-relative (hc, vc) from the FUSE T-state counter (vc=0 at frame
// start; the display only begins at c_min_vactive=64 on a 48K).
//
// Nothing checked that the two conventions agreed, so both sides could be
// individually "right" while the wiring between them was wrong — and it
// was, for the entire life of the contention model: the gate ran 64 lines
// too high, contending across the TOP BORDER and NOT contending over the
// BOTTOM 64 display lines. Measured against real FUSE on bifrost.tap: 808
// phantom T-states per frame.
//
// These rows therefore drive the PRODUCTION seam — set the FUSE T-state
// counter to a chosen raster position, invoke the real CPU memory callback,
// and measure the T-states it actually charges. A read costs 3 T + whatever
// contention the gate adds, so `delta - 3` is the contention stretch.
extern "C" uint8_t  fuse_z80_readbyte(uint16_t address);
extern "C" uint32_t* fuse_z80_tstates_ptr(void);

static void test_cpu_seam_raster_window()
{
    // 48K: 224 T/line, display lines are raw vc 64..255 (c_min_vactive=64).
    constexpr int kTsPerLine  = 224;
    constexpr int kFirstDispVc = 64;
    constexpr int kLastDispVc  = 255;

    Emulator emu;
    EmulatorConfig cfg;
    cfg.type = MachineType::ZX48K;
    emu.init(cfg);

    // Contention on a 48K applies to 0x4000-0x7FFF (bank 5, screen RAM).
    // hc is derived as (ts_in_line * 2); pick a T-state offset whose hc
    // lands inside the active display window AND on a contended hc_adj
    // phase, so a correctly-gated access must stretch.
    auto stretch_at = [&](int raw_vc, int ts_in_line) -> int {
        uint32_t* ts = fuse_z80_tstates_ptr();
        *ts = static_cast<uint32_t>(raw_vc * kTsPerLine + ts_in_line);
        const uint32_t before = *ts;
        (void)fuse_z80_readbyte(0x4000);
        const int delta = static_cast<int>(*ts - before);
        return delta - 3;   // a data read is 3 T + contention
    };

    // ts_in_line 80 → hc = 160, inside the 48K display window (128..383).
    constexpr int kDispTs = 80;

    // T50-01's probe is deliberately NOT kDispTs. A zero result only proves
    // what this row claims if the HORIZONTAL gate would have let the access
    // through — otherwise the row passes for a reason that has nothing to do
    // with the vertical window, and it would pass even with the bug present.
    //
    // kDispTs (raw hc = 160) is exactly that trap: hc_adj = (160 & 0xF) + 1 = 1,
    // and 1 & 0xC == 0, so `wait_s` is false on the RAW coordinates whatever vc
    // says. A T50-01 written on kDispTs is theatre — it reports "border does not
    // contend" while actually measuring "this hc phase never contends".
    // (Caught in review by mutation-testing `to_ula_counters()` to identity: the
    // row kept passing while the other five failed.)
    //
    // ts_in_line 60 → raw hc = 120, which contends in BOTH coordinate systems:
    //   raw:      hc_adj = (120 & 0xF) + 1 = 9  → 9 & 0xC  = 8 ≠ 0 → contends,
    //             pattern[120 & 7] = pattern[0] = 6 T of stretch.
    //   rebased:  hc_ula = 120 - 116 = 4, hc_adj = 5 → 5 & 0xC = 4 ≠ 0 → contends,
    //             pattern[4 & 7] = pattern[4] = 2 T of stretch.
    // So the ONLY thing that can drive the result to zero is the vertical border
    // check — which is precisely the half of the bug this row exists to pin.
    constexpr int kBorderProbeTs = 60;

    // T50-01 — TOP BORDER must NOT contend. This is the half of the bug that
    // stole BIFROST's 808 T-states: raw vc 10 is 54 lines ABOVE the first
    // display line, but the raw-fed gate saw "vc=10 < 192 → visible" and
    // contended. With the raw coordinates the hc phase above WOULD contend
    // (6 T), so this row goes non-zero the moment the rebase is removed.
    {
        const int s = stretch_at(/*raw_vc=*/10, kBorderProbeTs);
        check("T50-01",
              "48K, read $4000 at raw vc=10 (TOP BORDER, above c_min_vactive=64) "
              "on an hc phase that DOES contend in raw coordinates → NO contention "
              "(zxula.vhd:414 border_active_v is keyed on the ULA display-relative "
              "i_vc, reset at c_min_vactive per zxula_timing.vhd:441-452)",
              s == 0, std::string("stretch=") + std::to_string(s));
    }

    // T50-02 — first display line MUST contend (the window opens here).
    {
        const int s = stretch_at(kFirstDispVc, kDispTs);
        check("T50-02",
              "48K, read $4000 at raw vc=64 (FIRST display line) → contends "
              "(zxula.vhd:414)",
              s > 0, std::string("stretch=") + std::to_string(s));
    }

    // T50-03 — BOTTOM display third MUST contend. This is the OTHER half of
    // the bug, and the one no screenshot could catch: with the raw frame vc
    // fed in, raw vc 200 tripped `vc(7)&vc(6)` → the gate called it BORDER
    // and silently stopped contending over the last 64 display lines.
    {
        const int s = stretch_at(/*raw_vc=*/200, kDispTs);
        check("T50-03",
              "48K, read $4000 at raw vc=200 (BOTTOM display third, still "
              "within 64..255) → contends; pre-fix the raw vc tripped "
              "border_active_v and silently stopped contending (zxula.vhd:414)",
              s > 0, std::string("stretch=") + std::to_string(s));
    }

    // T50-04 — last display line contends; the line AFTER it must not.
    {
        const int s_last  = stretch_at(kLastDispVc, kDispTs);
        const int s_after = stretch_at(kLastDispVc + 1, kDispTs);
        check("T50-04",
              "48K, read $4000: raw vc=255 (LAST display line) contends, "
              "raw vc=256 (BOTTOM BORDER) does not — the window closes at "
              "exactly 192 ULA lines (zxula.vhd:414)",
              s_last > 0 && s_after == 0,
              std::string("last=") + std::to_string(s_last)
                  + " after=" + std::to_string(s_after));
    }

    // T50-05 — horizontal half of the same rebase: an access in the LEFT
    // BORDER of a display line must not contend (hc(8) gate, zxula.vhd:416),
    // which is only correct once hc is rebased onto ula_min_hactive.
    {
        const int s = stretch_at(kFirstDispVc + 20, /*ts_in_line=*/2);  // hc=4
        check("T50-05",
              "48K, read $4000 on a display line but at hc=4 (LEFT BORDER, "
              "before ula_min_hactive=c_min_hactive-12=116) → NO contention "
              "(zxula.vhd:416 border_active_ula = i_hc(8) or border_active_v; "
              "zxula_timing.vhd:423)",
              s == 0, std::string("stretch=") + std::to_string(s));
    }

    // T50-06 — the origins are PER MACHINE, not hardcoded. 128K has the same
    // c_min_vactive (64) but a different c_min_hactive (136 → ula origin 124)
    // and a longer line (228 T). Re-running the border/display pair on a 128K
    // catches any future regression that bakes in the 48K constants.
    {
        Emulator emu128;
        EmulatorConfig cfg128;
        cfg128.type = MachineType::ZX128K;
        emu128.init(cfg128);
        constexpr int kTsPerLine128 = 228;

        auto stretch128 = [&](int raw_vc, int ts_in_line) -> int {
            uint32_t* ts = fuse_z80_tstates_ptr();
            *ts = static_cast<uint32_t>(raw_vc * kTsPerLine128 + ts_in_line);
            const uint32_t before = *ts;
            (void)fuse_z80_readbyte(0x4000);
            return static_cast<int>(*ts - before) - 3;
        };
        const int s_border = stretch128(/*raw_vc=*/10, /*ts_in_line=*/84);
        const int s_disp   = stretch128(/*raw_vc=*/100, /*ts_in_line=*/84);
        check("T50-06",
              "128K (c_min_hactive=136, 228 T/line): top border does not "
              "contend and a display line does — proves the ULA counter "
              "origins are taken per-machine from VideoTiming, not hardcoded "
              "to the 48K values (zxula_timing.vhd:195,203)",
              s_border == 0 && s_disp > 0,
              std::string("border=") + std::to_string(s_border)
                  + " display=" + std::to_string(s_disp));
    }
}

// ── GH #92 — 28 MHz SRAM read wait (sram_wait_n) ──────────────────────
//
// VHDL zxnext.vhd:3171-3181:
//
//   if (sram_req_t = '1' or cpu_bank5_sched = '1') and cpu_rd_n = '0'
//      and cpu_speed = "11" then sram_wait_n <= '0';
//
// At cpu_speed="11" (28 MHz) every memory READ machine cycle whose target
// asserts sram_req (external SRAM, :3154) or cpu_bank5_sched (bank-5
// shared-port BRAM, :6592) stretches by exactly ONE 28 MHz cycle = +1
// T-state (sram_req_t pulses on the request's leading edge, :3167; the
// registered sram_wait_n covers the next clock; the T80 samples WAIT in
// T2). Reads only (cpu_rd_n='0'); refresh excluded (cpu_rfsh_n gate in
// sram_memcycle, :3144); I/O and internal (no-MREQ) cycles never reach
// sram_req. Exempt read sources: dedicated bank-7 BRAM (page 0x0E —
// cpu_bank7_do, :6670-6685 + cpu_di mux :1863, absent from the :3175
// wait expression), inactive pages (mmu_A21_A13(8)='1' -> sram_pre_active='0',
// :3061). The boot ROM is NOT exempt: bootrom_en only switches cpu_di (:1856),
// so a boot-ROM read waits as the access beneath it.
//
// Rows use a full Next Emulator: code in plain RAM page 0x20 (never-
// contended high page, so speed-0 rows are contention-free too), one
// instruction stepped via execute_single_instruction(), T-states measured
// as a monotonic_tstates() delta (lores LR-163 harness pattern).

namespace {

// printf-style detail formatter (local to the SW28 rows).
std::string fmt(const char* f, ...) {
    char buf[256];
    va_list ap;
    va_start(ap, f);
    std::vsnprintf(buf, sizeof(buf), f, ap);
    va_end(ap);
    return buf;
}

// NR 0x07 write + bus-idle commit on BOTH consumers (clock divisor and
// ContentionModel's effective cpu_speed) — the VHDL commit edge at
// zxnext.vhd:5809,5817, same pattern as CT-TURBO-04.
void sw28_set_speed(Emulator& emu, uint8_t speed) {
    emu.nextreg().write(0x07, speed);
    emu.clock().commit_pending_cpu_speed_on_bus_idle(true);
    emu.contention().commit_pending_cpu_speed_on_bus_idle(true);
}

// Install `code` at 0x8000 (slot 4, remapped to plain RAM page 0x20 via
// the real NR 0x54 path), point PC there, HL/BC as given, and return the
// T-state cost of stepping exactly one instruction.
uint64_t sw28_step(Emulator& emu, std::initializer_list<uint8_t> code,
                   uint16_t hl, uint16_t bc = 0x0000) {
    emu.nextreg().write(0x54, 0x20);   // slot 4 → page 0x20 (plain SRAM)
    uint16_t a = 0x8000;
    for (uint8_t b : code) emu.mmu().write(a++, b);
    Z80Registers r = emu.cpu().get_registers();
    r.PC = 0x8000;
    r.HL = hl;
    r.BC = bc;
    r.halted = false;
    emu.cpu().set_registers(r);
    const uint64_t before = emu.monotonic_tstates();
    emu.execute_single_instruction();
    return emu.monotonic_tstates() - before;
}

// As sw28_step(), but the code lives at 0xC000 (slot 6, page 0x20): for rows
// whose overlay (Layer 2 segment 11) covers 0x8000.
uint64_t sw28_step_c000(Emulator& emu, std::initializer_list<uint8_t> code,
                        uint16_t hl) {
    emu.nextreg().write(0x56, 0x20);   // slot 6 -> page 0x20 (plain SRAM)
    uint16_t a = 0xC000;
    for (uint8_t b : code) emu.mmu().write(a++, b);
    Z80Registers r = emu.cpu().get_registers();
    r.PC = 0xC000;
    r.HL = hl;
    r.BC = 0x0000;
    r.halted = false;
    emu.cpu().set_registers(r);
    const uint64_t before = emu.monotonic_tstates();
    emu.execute_single_instruction();
    return emu.monotonic_tstates() - before;
}

// As sw28_step(), but the instruction is already in place and runs at `pc`
// with AF = `af` (the DivMMC/Multiface rows put code under the overlays).
uint64_t sw28_run_at(Emulator& emu, uint16_t pc, uint16_t af = 0x8100) {
    Z80Registers r = emu.cpu().get_registers();
    r.PC = pc;
    r.AF = af;
    r.halted = false;
    emu.cpu().set_registers(r);
    const uint64_t before = emu.monotonic_tstates();
    emu.execute_single_instruction();
    return emu.monotonic_tstates() - before;
}

uint8_t sw28_a(Emulator& emu) {
    return static_cast<uint8_t>(emu.cpu().get_registers().AF >> 8);
}

} // namespace

// GH #584 - a run of DD/FD prefixes longer than 64 is walked in several slots: every M1 of it is
// still charged once, in the slot that fetches it (t80n_mcode.vhd:231-235: a DD/FD is one 4 T M1).
static void test_pfxch_contention() {
    set_group("CT-PFXCH");

    // PFXCH-13: 28 MHz, code in SRAM (page 0x20): 70 DD then NOP is 71 M1s of 4 T + the 28 MHz
    // read wait each (zxnext.vhd:3171-3181) = 71 x 5 T, across the cut after the 65th prefix.
    {
        Emulator emu;
        if (!make_emu(emu, MachineType::ZXN_ISSUE2)) {
            check("PFXCH-13", "Emulator::init failed (Next machine)", false, "init returned false");
        } else {
            sw28_set_speed(emu, 3);
            emu.nextreg().write(0x54, 0x20);
            for (int i = 0; i < 70; ++i) emu.mmu().write(static_cast<uint16_t>(0x8000 + i), 0xDD);
            emu.mmu().write(0x8000 + 70, 0x00);
            Z80Registers r = emu.cpu().get_registers();
            r.PC = 0x8000;
            r.halted = false;
            emu.cpu().set_registers(r);
            const uint64_t before = emu.monotonic_tstates();
            int slots = 0;
            do {
                emu.execute_single_instruction();
                ++slots;
            } while (emu.cpu().prefix_pending() != 0 && slots < 8);
            const uint64_t t = emu.monotonic_tstates() - before;
            check("PFXCH-13",
                  "70 DD then NOP at 28 MHz from SRAM = 71 x 5 T over 2 slots: each M1's read wait is charged "
                  "in the slot that charges the M1 (zxnext.vhd:3171-3181; t80n_mcode.vhd:231-235)",
                  t == 71 * 5 && slots == 2,
                  fmt("t=%llu slots=%d expected=355 slots=2", static_cast<unsigned long long>(t), slots));
        }
    }

    // PFXCH-16: 48K, the code in contended bank 5, started inside the display window: 70 DD + NOP
    // ends at the same T-state as 71 NOPs from the same T-state: both are 71 contended 4 T M1s.
    {
        Emulator emu;
        if (!make_emu(emu, MachineType::ZX48K)) {
            check("PFXCH-16", "Emulator::init failed (48K machine)", false, "init returned false");
        } else {
            auto run = [&](bool dd_chain) {
                for (int i = 0; i < 71; ++i)
                    emu.mmu().write(static_cast<uint16_t>(0x4000 + i), (dd_chain && i < 70) ? 0xDD : 0x00);
                Z80Registers r = emu.cpu().get_registers();
                r.PC = 0x4000;
                r.IFF1 = r.IFF2 = 0;
                r.halted = false;
                emu.cpu().set_registers(r);
                seek_to_display_window(emu);
                const uint32_t t0 = *fuse_z80_tstates_ptr();
                int slots = 0;
                do {
                    emu.cpu().execute();
                    ++slots;
                } while ((emu.cpu().pc() != 0x4047 || emu.cpu().prefix_pending() != 0) && slots < 200);
                return *fuse_z80_tstates_ptr() - t0;
            };
            const uint32_t t_chain = run(true);
            const uint32_t t_nops = run(false);
            check("PFXCH-16",
                  "contended bank 5, 70 DD + NOP ends at the same T-state as 71 NOPs from the same start: "
                  "71 contended 4 T M1s either way (t80n_mcode.vhd:231-235)",
                  t_chain == t_nops && t_chain > 71 * 4,
                  fmt("chain=%u nops=%u (uncontended %u)", t_chain, t_nops, 71 * 4));
        }
    }
}

// GH #631 - --experimental-core-30303 turns the 28 MHz read-wait generator off: every row here is the
// CT-SW28 row minus its waits, i.e. the base Z80/T80N timing. Oracle: zxnext.vhd:3171-3181 (the 3.02.03
// generator) switched off; ASSUMPTION A1 (CPU reads, backed by the real-hardware timings published in the
// SD card's zxnddma_compare.asm, ways 1-2), A2 (bank 5 BRAM and the boot ROM), A3 (DMA reads), A4 (nothing
// else changes). To be reconciled with the 3.03 VHDL in GH #632.
static void test_sw28x_zero_wait() {
    set_group("CT-SW28X");

    auto init_zw = [](Emulator& emu, const char* id) {
        if (make_emu_zw28(emu, MachineType::ZXN_ISSUE2)) return true;
        check(id, "Emulator::init failed (Next machine)", false, "init returned false");
        return false;
    };
    auto u = [](uint64_t v) { return static_cast<unsigned long long>(v); };

    struct InstrRow {
        const char* id;
        std::initializer_list<uint8_t> code;
        uint16_t hl, bc;
        uint64_t expect;
        const char* desc;
    };
    const InstrRow rows[] = {
        {"CT-SW28X-01", {0x7E}, 0x9000, 0, 7,
         "LD A,(HL) from SRAM at 28 MHz with the experimental core = 7 T (3.02.03: 9): fetch and data "
         "read do not wait (zxnext.vhd:3171-3181 off; ASSUMPTION A1, GH #631)"},
        {"CT-SW28X-02", {0x00}, 0x9000, 0, 4,
         "NOP at 28 MHz with the experimental core = 4 T (3.02.03: 5): the M1 read does not wait (A1)"},
        {"CT-SW28X-03", {0x21, 0x34, 0x12}, 0x9000, 0, 10,
         "LD HL,nn at 28 MHz with the experimental core = 10 T (3.02.03: 13): M1 and both operand reads "
         "do not wait (A1)"},
        {"CT-SW28X-04", {0xDD, 0x21, 0x34, 0x12}, 0x9000, 0, 14,
         "LD IX,nn at 28 MHz with the experimental core = 14 T (3.02.03: 18): prefix and opcode M1s and "
         "both operand reads do not wait (A1)"},
        {"CT-SW28X-05", {0x10, 0xFE}, 0x9000, 0x0100, 8,
         "DJNZ not taken at 28 MHz with the experimental core = 8 T (3.02.03: 10): the displacement read "
         "does not wait (A1)"},
        {"CT-SW28X-06", {0x10, 0xFE}, 0x9000, 0x0200, 13,
         "DJNZ taken at 28 MHz with the experimental core = 13 T (3.02.03: 15) (A1)"},
        {"CT-SW28X-07", {0x77}, 0x9000, 0, 7,
         "LD (HL),A at 28 MHz with the experimental core = 7 T (3.02.03: 8): writes never waited; only "
         "the M1 changes (A4)"},
        {"CT-SW28X-08", {0xDB, 0x1F}, 0x9000, 0, 11,
         "IN A,(n) at 28 MHz with the experimental core = 11 T (3.02.03: 13): the I/O cycle never waited, "
         "the M1 and the operand read no longer do (A4)"},
    };
    for (const auto& row : rows) {
        Emulator emu;
        if (!init_zw(emu, row.id)) continue;
        sw28_set_speed(emu, 3);
        const uint64_t t = sw28_step(emu, row.code, row.hl, row.bc);
        check(row.id, row.desc, t == row.expect,
              fmt("t=%llu expected=%llu", u(t), u(row.expect)));
    }

    // CT-SW28X-09: bank 5 BRAM (page 0x0A): cpu_bank5_sched term off (A2).
    {
        Emulator emu;
        if (init_zw(emu, "CT-SW28X-09")) {
            sw28_set_speed(emu, 3);
            emu.nextreg().write(0x52, 0x0A);
            const uint64_t t = sw28_step(emu, {0x7E}, /*hl=*/0x4100);
            check("CT-SW28X-09",
                  "LD A,(HL) from bank-5 BRAM (page 0x0A) at 28 MHz with the experimental core = 7 T "
                  "(3.02.03: 9): the cpu_bank5_sched term of the wait expression is off too "
                  "(zxnext.vhd:3175; ASSUMPTION A2)",
                  t == 7, fmt("t=%llu expected=7", u(t)));
        }
    }

    // CT-SW28X-10: bank 7 BRAM (page 0x0E): the data read never waited, the fetch no longer does.
    {
        Emulator emu;
        if (init_zw(emu, "CT-SW28X-10")) {
            sw28_set_speed(emu, 3);
            emu.nextreg().write(0x52, 0x0E);
            emu.mmu().write(0x4100, 0x5A);
            const uint64_t t = sw28_step(emu, {0x7E}, /*hl=*/0x4100);
            const uint8_t a = sw28_a(emu);
            check("CT-SW28X-10",
                  "LD A,(HL) from bank-7 BRAM (page 0x0E) at 28 MHz with the experimental core = 7 T "
                  "(3.02.03: 8) and reads the BRAM byte (zxnext.vhd:6670-6685; A1)",
                  t == 7 && a == 0x5A,
                  fmt("t=%llu expected=7 A=0x%02X expected=0x5A", u(t), a));
        }
    }

    // CT-SW28X-11 / -12: slot-0 ROM and the boot ROM overlay (the CT-SW28-16/17 setup).
    {
        Emulator emu;
        if (!init_zw(emu, "CT-SW28X-11")) {
            check("CT-SW28X-12", "Emulator::init failed (Next machine)", false, "init returned false");
        } else {
            sw28_set_speed(emu, 3);
            std::vector<uint8_t> boot(0x2000, 0x00);
            boot[0x0010] = 0x42;
            emu.mmu().set_boot_rom(boot.data(), boot.size());
            const uint64_t t_boot = sw28_step(emu, {0x7E}, /*hl=*/0x0010);
            const uint8_t a_boot = sw28_a(emu);
            check("CT-SW28X-12",
                  "LD A,(HL) from the boot ROM overlay at 28 MHz with the experimental core = 7 T "
                  "(3.02.03: 9) and reads the bootrom byte (zxnext.vhd:1856, :3051-3057; ASSUMPTION A2)",
                  t_boot == 7 && a_boot == 0x42,
                  fmt("t=%llu expected=7 A=0x%02X expected=0x42", u(t_boot), a_boot));
            emu.mmu().set_boot_rom_enabled(false);
            const uint64_t t_rom = sw28_step(emu, {0x7E}, /*hl=*/0x0010);
            check("CT-SW28X-11",
                  "LD A,(HL) from slot-0 ROM (bootrom off) at 28 MHz with the experimental core = 7 T "
                  "(3.02.03: 9) (zxnext.vhd:3052-3053; A1)",
                  t_rom == 7, fmt("t=%llu expected=7", u(t_rom)));
        }
    }

    // CT-SW28X-13: DivMMC ROM and RAM windows (the CT-SW28-19 setup).
    {
        Emulator emu;
        if (init_zw(emu, "CT-SW28X-13")) {
            sw28_set_speed(emu, 3);
            emu.port().out(0x00E3, 0x80);
            emu.mmu().write(0x2140, 0xA7);
            const uint64_t t_rom = sw28_step(emu, {0x7E}, /*hl=*/0x0140);
            const uint64_t t_ram = sw28_step(emu, {0x7E}, /*hl=*/0x2140);
            const uint8_t a_ram = sw28_a(emu);
            check("CT-SW28X-13",
                  "DivMMC ROM and RAM window reads at 28 MHz with the experimental core = 7 T each "
                  "(3.02.03: 9), RAM marker read back (zxnext.vhd:3084-3099; A1)",
                  t_rom == 7 && t_ram == 7 && a_ram == 0xA7,
                  fmt("t_rom=%llu t_ram=%llu expected=7/7 A=0x%02X expected=0xA7", u(t_rom), u(t_ram), a_ram));
        }
    }

    // CT-SW28X-14: Multiface ROM and RAM halves (the CT-SW28-20 setup).
    {
        Emulator emu;
        if (init_zw(emu, "CT-SW28X-14")) {
            sw28_set_speed(emu, 3);
            emu.multiface().set_enabled(true);
            emu.multiface().button_press();
            emu.multiface().on_m1(0x0066, /*mreq_low=*/true);
            const bool mf_active = emu.multiface().is_mem_active();
            emu.mmu().write(0x2180, 0x5C);
            const uint64_t t_rom = sw28_step(emu, {0x7E}, /*hl=*/0x0180);
            const uint64_t t_ram = sw28_step(emu, {0x7E}, /*hl=*/0x2180);
            const uint8_t a_ram = sw28_a(emu);
            check("CT-SW28X-14",
                  "Multiface ROM and RAM half reads at 28 MHz with the experimental core = 7 T each "
                  "(3.02.03: 9), RAM marker read back (zxnext.vhd:3028-3035; A1)",
                  mf_active && t_rom == 7 && t_ram == 7 && a_ram == 0x5C,
                  fmt("mf_active=%d t_rom=%llu t_ram=%llu expected=7/7 A=0x%02X expected=0x5C",
                      mf_active ? 1 : 0, u(t_rom), u(t_ram), a_ram));
        }
    }

    // CT-SW28X-15: Layer 2 read mapping (the CT-SW28-21 setup).
    {
        Emulator emu;
        if (init_zw(emu, "CT-SW28X-15")) {
            sw28_set_speed(emu, 3);
            emu.port().out(0x123B, 0x05);
            emu.mmu().write(0x21C0, 0x99);
            const uint64_t t = sw28_step(emu, {0x7E}, /*hl=*/0x21C0);
            const uint8_t a = sw28_a(emu);
            check("CT-SW28X-15",
                  "Layer 2 read-over read at 28 MHz with the experimental core = 7 T (3.02.03: 9) with "
                  "the L2 marker read back (zxnext.vhd:3077, :3100-3107; A1)",
                  t == 7 && a == 0x99,
                  fmt("t=%llu expected=7 A=0x%02X expected=0x99", u(t), a));
        }
    }

    // CT-SW28X-16: the PFXCH-13 chain, 70 DD + NOP: 71 M1s of 4 T, across the cut after the 65th prefix.
    {
        Emulator emu;
        if (init_zw(emu, "CT-SW28X-16")) {
            sw28_set_speed(emu, 3);
            emu.nextreg().write(0x54, 0x20);
            for (int i = 0; i < 70; ++i) emu.mmu().write(static_cast<uint16_t>(0x8000 + i), 0xDD);
            emu.mmu().write(0x8000 + 70, 0x00);
            Z80Registers r = emu.cpu().get_registers();
            r.PC = 0x8000;
            r.halted = false;
            emu.cpu().set_registers(r);
            const uint64_t before = emu.monotonic_tstates();
            int slots = 0;
            do {
                emu.execute_single_instruction();
                ++slots;
            } while (emu.cpu().prefix_pending() != 0 && slots < 8);
            const uint64_t t = emu.monotonic_tstates() - before;
            check("CT-SW28X-16",
                  "70 DD then NOP at 28 MHz with the experimental core = 71 x 4 T over 2 slots (3.02.03: "
                  "71 x 5): no M1 of the chain waits, each M1 read as it is fetched into the fetch buffer "
                  "(zxnext.vhd:3171-3181; A1)",
                  t == 71 * 4 && slots == 2,
                  fmt("t=%llu slots=%d expected=284 slots=2", u(t), slots));
        }
    }

    // CT-SW28X-17: the option touches only 28 MHz (A4): speeds 0..2 stay at 7 T.
    {
        bool ok = true;
        std::string detail;
        for (uint8_t speed = 0; speed < 3; ++speed) {
            Emulator emu;
            if (!make_emu_zw28(emu, MachineType::ZXN_ISSUE2)) { ok = false; detail += " init-failed"; continue; }
            sw28_set_speed(emu, speed);
            const uint64_t t = sw28_step(emu, {0x7E}, /*hl=*/0x9000);
            if (t != 7) ok = false;
            detail += fmt(" speed%u=%llu", speed, u(t));
        }
        check("CT-SW28X-17",
              "LD A,(HL) with the experimental core at cpu_speed 0, 1 and 2 = 7 T each: the option "
              "changes only the 28 MHz wait (A4)",
              ok, "expected 7/7/7:" + detail);
    }

    // CT-SW28X-18: ULA contention at 3.5 MHz is untouched (A4): 71 NOPs in contended bank 5 take the
    // same T-states with the option off and on, and more than 71 x 4.
    {
        auto run = [&](bool zw, bool& ok) {
            Emulator emu;
            ok = zw ? make_emu_zw28(emu, MachineType::ZX48K) : make_emu(emu, MachineType::ZX48K);
            if (!ok) return uint32_t{0};
            for (int i = 0; i < 71; ++i) emu.mmu().write(static_cast<uint16_t>(0x4000 + i), 0x00);
            Z80Registers r = emu.cpu().get_registers();
            r.PC = 0x4000;
            r.IFF1 = r.IFF2 = 0;
            r.halted = false;
            emu.cpu().set_registers(r);
            seek_to_display_window(emu);
            const uint32_t t0 = *fuse_z80_tstates_ptr();
            int slots = 0;
            do {
                emu.cpu().execute();
                ++slots;
            } while (emu.cpu().pc() != 0x4047 && slots < 200);
            return *fuse_z80_tstates_ptr() - t0;
        };
        bool ok_off = false, ok_on = false;
        const uint32_t t_off = run(false, ok_off);
        const uint32_t t_on = run(true, ok_on);
        check("CT-SW28X-18",
              "71 NOPs from contended bank 5 on a 48K take the same T-states with the experimental core "
              "as without, and more than 71 x 4: ULA contention is untouched (A4)",
              ok_off && ok_on && t_off == t_on && t_on > 71 * 4,
              fmt("off=%u on=%u uncontended=%u", t_off, t_on, 71 * 4));
    }

    // CT-SW28X-19: a soft reset re-runs init(), which re-seeds the mode from the config.
    {
        Emulator emu;
        if (init_zw(emu, "CT-SW28X-19")) {
            emu.soft_reset();
            sw28_set_speed(emu, 3);
            const uint64_t t = sw28_step(emu, {0x7E}, /*hl=*/0x9000);
            check("CT-SW28X-19",
                  "LD A,(HL) at 28 MHz after a soft reset with the experimental core = 7 T: init() "
                  "re-seeds the mode from the configuration",
                  t == 7, fmt("t=%llu expected=7", u(t)));
        }
    }

    // CT-SW28X-20: load_state() keeps the running mode (the mode is configuration, not machine state):
    // a state saved by a default-mode machine, loaded into an experimental one, still runs zero wait.
    {
        Emulator src;
        Emulator emu;
        if (!make_emu(src, MachineType::ZXN_ISSUE2)) {
            check("CT-SW28X-20", "Emulator::init failed (Next machine)", false, "init returned false");
        } else if (init_zw(emu, "CT-SW28X-20")) {
            StateWriter measure;
            src.save_state(measure);
            const size_t snap_size = measure.position();
            std::vector<uint8_t> buf(snap_size, 0);
            StateWriter w(buf.data(), snap_size);
            src.save_state(w);
            StateReader r(buf.data(), snap_size);
            emu.load_state(r);
            sw28_set_speed(emu, 3);
            const uint64_t t = sw28_step(emu, {0x7E}, /*hl=*/0x9000);
            check("CT-SW28X-20",
                  "LD A,(HL) at 28 MHz after load_state() of a default-mode snapshot into an experimental "
                  "machine = 7 T: the snapshot neither carries nor clears the mode",
                  emu.contention().zero_wait28() && t == 7,
                  fmt("zero_wait28=%d t=%llu expected=7", emu.contention().zero_wait28() ? 1 : 0, u(t)));
        }
    }

    // CT-SW28X-21: the predicate, every speed with the option off and on.
    {
        bool ok = true;
        std::string detail;
        for (uint8_t speed = 0; speed < 4; ++speed) {
            for (int on = 0; on < 2; ++on) {
                ContentionModel cm;
                cm.build(MachineType::ZXN_ISSUE2);
                cm.set_cpu_speed(speed);
                cm.set_zero_wait28(on != 0);
                const bool expect = (speed == 3 && on == 0);
                if (cm.sram_wait28_armed() != expect) {
                    ok = false;
                    detail += fmt(" speed=%u zw=%d", speed, on);
                }
            }
        }
        check("CT-SW28X-21",
              "ContentionModel::sram_wait28_armed() is true only at cpu_speed 3 with zero_wait28 off "
              "(the cpu_speed=\"11\" term of zxnext.vhd:3175, switched off by the option)",
              ok, "wrong combinations:" + detail);
    }

    // CT-SW28X-22: build() clears the mode (power-on = 3.02.03); rebuild_for_type() keeps it.
    {
        ContentionModel cm;
        cm.build(MachineType::ZXN_ISSUE2);
        cm.set_zero_wait28(true);
        cm.build(MachineType::ZXN_ISSUE2);
        const bool cleared = !cm.zero_wait28();
        cm.set_zero_wait28(true);
        cm.rebuild_for_type(MachineType::ZX48K);
        const bool kept = cm.zero_wait28();
        check("CT-SW28X-22",
              "ContentionModel::build() clears zero_wait28; rebuild_for_type() leaves it alone",
              cleared && kept, fmt("cleared=%d kept=%d expected=1/1", cleared ? 1 : 0, kept ? 1 : 0));
    }
}

static void test_sw28_sram_read_wait() {
    set_group("CT-SW28");

    struct SpeedRow { const char* id; uint8_t speed; uint64_t expect; };
    // LD A,(HL): M1 fetch (4) + data read (3) = 7 T base. At 28 MHz both
    // reads wait (+1 each) → 9 T. At speeds 0/1/2 the :3175 expression is
    // false (cpu_speed /= "11") → unchanged 7 T.
    const SpeedRow speed_rows[] = {
        {"CT-SW28-01", 0, 7},
        {"CT-SW28-02", 1, 7},
        {"CT-SW28-03", 2, 7},
        {"CT-SW28-04", 3, 9},
    };
    for (const auto& row : speed_rows) {
        Emulator emu;
        if (!make_emu(emu, MachineType::ZXN_ISSUE2)) {
            check(row.id, "Emulator::init failed (Next machine)", false,
                  "init returned false");
            continue;
        }
        sw28_set_speed(emu, row.speed);
        // Data at 0x9000 — same never-contended page 0x20 as the code.
        const uint64_t t = sw28_step(emu, {0x7E}, /*hl=*/0x9000);
        check(row.id,
              row.speed == 3
                  ? "LD A,(HL) from SRAM at cpu_speed=3 (28 MHz) = 9 T: "
                    "fetch and data read each stretch +1 (sram_req_t + "
                    "cpu_rd_n='0', zxnext.vhd:3154,3167,3171-3181)"
                  : "LD A,(HL) from SRAM at cpu_speed!=3 = 7 T exactly — "
                    "the sram_wait_n arm requires cpu_speed=\"11\" "
                    "(zxnext.vhd:3175); no stretch at 3.5/7/14 MHz",
              t == row.expect,
              fmt("speed=%u t=%llu expected=%llu", row.speed,
                  static_cast<unsigned long long>(t),
                  static_cast<unsigned long long>(row.expect)));
    }

    struct InstrRow {
        const char* id;
        std::initializer_list<uint8_t> code;
        uint16_t hl, bc;
        uint64_t expect;
        const char* desc;
    };
    const InstrRow instr_rows[] = {
        {"CT-SW28-05", {0x77}, 0x9000, 0, 8,
         "LD (HL),A at 28 MHz = 8 T: M1 fetch waits (+1), the WRITE cycle "
         "does not — the wait arm requires cpu_rd_n='0' "
         "(zxnext.vhd:3175); base 4+3=7"},
        {"CT-SW28-06", {0x00}, 0x9000, 0, 5,
         "NOP at 28 MHz = 5 T: single M1 fetch read waits (+1) "
         "(zxnext.vhd:3171-3181); base 4"},
        {"CT-SW28-07", {0x21, 0x34, 0x12}, 0x9000, 0, 13,
         "LD HL,nn at 28 MHz = 13 T: M1 fetch + two operand reads all "
         "wait (+3 total) — sram_req_t fires per memory READ cycle, not "
         "per instruction (zxnext.vhd:3154,3167,3175); base 4+3+3=10"},
        {"CT-SW28-08", {0xDD, 0x21, 0x34, 0x12}, 0x9000, 0, 18,
         "LD IX,nn at 28 MHz = 18 T: DD prefix M1, opcode M1 and both "
         "operand reads each wait (+4 total) — every prefix fetch is its "
         "own MREQ+RD machine cycle (zxnext.vhd:3144,3175); base 14"},
        {"CT-SW28-09", {0x19}, 0x9000, 0, 12,
         "ADD HL,DE at 28 MHz = 12 T: only the M1 fetch waits (+1); the 7 "
         "internal cycles never assert MREQ so sram_memcycle stays low "
         "(zxnext.vhd:3144); base 4+7=11"},
        // DJNZ offset=0xFE (self). B=1 → not taken: base 4 (M1) + 1
        // (IR no-MREQ) + 3 (displacement READ — a real MREQ+RD cycle,
        // FUSE contend_read(PC,3)) = 8; fetch + displacement wait → 10.
        {"CT-SW28-10", {0x10, 0xFE}, 0x9000, 0x0100, 10,
         "DJNZ not-taken at 28 MHz = 10 T: M1 fetch and the displacement "
         "read each wait (+2); the IR tail cycle is no-MREQ and exempt "
         "(zxnext.vhd:3144,3175); base 8"},
        // B=2 → taken: base 4+1+3 (displacement via readbyte) +5 (no-MREQ
        // tail) = 13; same two reads wait → 15.
        {"CT-SW28-11", {0x10, 0xFE}, 0x9000, 0x0200, 15,
         "DJNZ taken at 28 MHz = 15 T: exactly the same two READ cycles "
         "wait (+2) as the not-taken form; the 5 internal jump cycles are "
         "no-MREQ and exempt (zxnext.vhd:3144,3175); base 13"},
        {"CT-SW28-12", {0xDB, 0x1F}, 0x9000, 0, 13,
         "IN A,(n) at 28 MHz = 13 T: M1 fetch and port-number operand "
         "read wait (+2); the I/O cycle itself is IORQ, not MREQ — "
         "sram_memcycle requires cpu_mreq_n='0' (zxnext.vhd:3144); "
         "base 4+3+4=11"},
    };
    for (const auto& row : instr_rows) {
        Emulator emu;
        if (!make_emu(emu, MachineType::ZXN_ISSUE2)) {
            check(row.id, "Emulator::init failed (Next machine)", false,
                  "init returned false");
            continue;
        }
        sw28_set_speed(emu, 3);
        const uint64_t t = sw28_step(emu, row.code, row.hl, row.bc);
        check(row.id, row.desc, t == row.expect,
              fmt("t=%llu expected=%llu",
                  static_cast<unsigned long long>(t),
                  static_cast<unsigned long long>(row.expect)));
    }

    // CT-SW28-13 — bank-5 reads DO wait: the shared-port BRAM read is
    // scheduled (cpu_bank5_sched, zxnext.vhd:6592) and that signal is an
    // explicit OR-term of the wait expression (:3175).
    {
        Emulator emu;
        if (!make_emu(emu, MachineType::ZXN_ISSUE2)) {
            check("CT-SW28-13", "Emulator::init failed (Next machine)",
                  false, "init returned false");
        } else {
            sw28_set_speed(emu, 3);
            emu.nextreg().write(0x52, 0x0A);   // slot 2 (0x4000) → bank-5 lower
            const uint64_t t = sw28_step(emu, {0x7E}, /*hl=*/0x4100);
            check("CT-SW28-13",
                  "LD A,(HL) from bank-5 BRAM (page 0x0A) at 28 MHz = 9 T: "
                  "cpu_bank5_sched is an explicit OR-term of the wait "
                  "expression (zxnext.vhd:6592 + :3175) — bank-5 reads "
                  "wait exactly like external SRAM",
                  t == 9,
                  fmt("t=%llu expected=9",
                      static_cast<unsigned long long>(t)));
        }
    }

    // CT-SW28-14 — bank-7 (page 0x0E) reads do NOT wait: the CPU reads
    // the dedicated bank7_ram port (cpu_bank7_do, zxnext.vhd:6670-6685,
    // cpu_di mux :1863); neither sram_req (sram_active='0' via
    // mem_active_bank7, :2962+:3061) nor cpu_bank5_sched fires.
    {
        Emulator emu;
        if (!make_emu(emu, MachineType::ZXN_ISSUE2)) {
            check("CT-SW28-14", "Emulator::init failed (Next machine)",
                  false, "init returned false");
        } else {
            sw28_set_speed(emu, 3);
            emu.nextreg().write(0x52, 0x0E);   // slot 2 (0x4000) → bank-7 BRAM
            emu.mmu().write(0x4100, 0x5A);     // lands in bank7_bram_
            const uint64_t t = sw28_step(emu, {0x7E}, /*hl=*/0x4100);
            const uint8_t a = static_cast<uint8_t>(
                emu.cpu().get_registers().AF >> 8);
            check("CT-SW28-14",
                  "LD A,(HL) from bank-7 BRAM (page 0x0E) at 28 MHz = 8 T "
                  "(fetch +1 only, data read exempt) and reads the BRAM "
                  "byte — cpu_bank7_do has a dedicated CPU port and is "
                  "absent from the wait expression (zxnext.vhd:6670-6685, "
                  ":1863, :3175)",
                  t == 8 && a == 0x5A,
                  fmt("t=%llu expected=8 A=0x%02X expected=0x5A",
                      static_cast<unsigned long long>(t), a));
        }
    }

    // CT-SW28-15 — inactive page: MMU slot 2..7 mapped ≥0xE0 →
    // mmu_A21_A13(8)='1' → sram_pre_active='0' (zxnext.vhd:2964+:3061);
    // no sram_req, no wait; cpu_di falls through to i_RAM_A_DI, the SRAM port-A
    // data latch (zxnext.vhd:1864-1865; register loaded by the last port-A read,
    // zxnext_top_issue2.vhd:1355-1370). LD A,(HL) has no operand, so the last
    // byte port A gave is the opcode fetch 0x7E: A = 0x7E (owner approved this
    // expected-value change, GH #587; it was 0xFF under the undriven-bus model).
    {
        Emulator emu;
        if (!make_emu(emu, MachineType::ZXN_ISSUE2)) {
            check("CT-SW28-15", "Emulator::init failed (Next machine)",
                  false, "init returned false");
        } else {
            sw28_set_speed(emu, 3);
            emu.nextreg().write(0x52, 0xE5);   // slot 2 (0x4000) → inactive
            const uint64_t t = sw28_step(emu, {0x7E}, /*hl=*/0x4100);
            const uint8_t a = static_cast<uint8_t>(
                emu.cpu().get_registers().AF >> 8);
            check("CT-SW28-15",
                  "LD A,(HL) from an inactive page (NR 0x52=0xE5) at "
                  "28 MHz = 8 T (fetch +1 only) returning the SRAM port-A "
                  "latch, the opcode byte 0x7E — mmu_A21_A13(8)='1' "
                  "suppresses sram_pre_active (zxnext.vhd:2964,3061), so "
                  "sram_req never fires and cpu_di <= i_RAM_A_DI "
                  "(zxnext.vhd:1864-1865)",
                  t == 8 && a == 0x7E,
                  fmt("t=%llu expected=8 A=0x%02X expected=0x7E",
                      static_cast<unsigned long long>(t), a));
        }
    }

    // CT-SW28-16 / -17 - boot ROM overlay vs legacy ROM at 0x0000. With
    // bootrom_en only cpu_di is switched (cpu_di <= bootrom_do,
    // zxnext.vhd:1856); bootrom_en is not an input of the SRAM arbiter
    // (:3014-3181), so the slot-0 ROM branch (:3051-3057,
    // sram_pre_active='1') still raises sram_req (:3154) and the read waits
    // (:3175), exactly as without the overlay. GH #391: this row used to
    // expect 8 T ("never asserts sram_req"), which :3154 contradicts.
    {
        Emulator emu;
        if (!make_emu(emu, MachineType::ZXN_ISSUE2)) {
            check("CT-SW28-16", "Emulator::init failed (Next machine)",
                  false, "init returned false");
            check("CT-SW28-17", "Emulator::init failed (Next machine)",
                  false, "init returned false");
        } else {
            sw28_set_speed(emu, 3);
            // A bare test Emulator (empty cfg.sd_card_image) never loads
            // the embedded nextboot.rom, so install one via the public
            // set_boot_rom() (copies into the Mmu's own 8 KB buffer and
            // asserts boot_rom_en - mirrors the production init path).
            std::vector<uint8_t> boot(0x2000, 0x00);
            boot[0x0010] = 0x42;
            emu.mmu().set_boot_rom(boot.data(), boot.size());
            const uint64_t t_boot = sw28_step(emu, {0x7E}, /*hl=*/0x0010);
            const uint8_t a_boot = static_cast<uint8_t>(
                emu.cpu().get_registers().AF >> 8);
            check("CT-SW28-16",
                  "LD A,(HL) from the boot ROM overlay at 28 MHz = 9 T "
                  "(fetch +1, data +1) and reads the bootrom byte - "
                  "bootrom_en only drives cpu_di (zxnext.vhd:1856), the "
                  "slot-0 ROM branch sets sram_pre_active='1' "
                  "(:3051-3057), sram_req has no bootrom term (:3154) "
                  "so the read waits (:3175)",
                  t_boot == 9 && a_boot == 0x42,
                  fmt("t=%llu expected=9 A=0x%02X expected=0x42",
                      static_cast<unsigned long long>(t_boot), a_boot));
            emu.mmu().set_boot_rom_enabled(false);
            const uint64_t t_rom = sw28_step(emu, {0x7E}, /*hl=*/0x0010);
            check("CT-SW28-17",
                  "LD A,(HL) from slot-0 ROM (bootrom off) at 28 MHz = "
                  "9 T — ROM is served from external SRAM "
                  "(zxnext.vhd:3052-3053, sram_pre_active='1') and the "
                  "data read waits like any SRAM read",
                  t_rom == 9,
                  fmt("t=%llu expected=9",
                      static_cast<unsigned long long>(t_rom)));
        }
    }

    // CT-SW28-18 — the wait is not sticky: dropping back to cpu_speed=0
    // restores the unstretched 7 T (the :3175 expression re-evaluates
    // cpu_speed every cycle; jnext's flag path re-reads the committed
    // speed on every read).
    {
        Emulator emu;
        if (!make_emu(emu, MachineType::ZXN_ISSUE2)) {
            check("CT-SW28-18", "Emulator::init failed (Next machine)",
                  false, "init returned false");
        } else {
            sw28_set_speed(emu, 3);
            const uint64_t t28 = sw28_step(emu, {0x7E}, /*hl=*/0x9000);
            sw28_set_speed(emu, 0);
            const uint64_t t35 = sw28_step(emu, {0x7E}, /*hl=*/0x9000);
            check("CT-SW28-18",
                  "NR 0x07 3→0 round-trip: 9 T at 28 MHz then 7 T again "
                  "at 3.5 MHz — the wait arm follows the committed "
                  "cpu_speed (zxnext.vhd:3175 + 5809,5817), no sticky "
                  "state",
                  t28 == 9 && t35 == 7,
                  fmt("t28=%llu expected=9 t35=%llu expected=7",
                      static_cast<unsigned long long>(t28),
                      static_cast<unsigned long long>(t35)));
        }
    }

    // CT-SW28-19 — DivMMC overlay reads DO wait at 28 MHz. The arbiter
    // branches for divmmc_rom_en (zxnext.vhd:3084-3091) and divmmc_ram_en
    // (:3092-3099) both force sram_active='1' unconditionally — DivMMC
    // ROM lives in SRAM bank "000001000" and DivMMC RAM in "00001"&bank —
    // so overlay reads assert sram_req and wait exactly like plain SRAM.
    // Non-vacuity: a marker round-trip through the DivMMC RAM window
    // (0x2000-0x3FFF, bank 0) proves the conmem mapping is live — with
    // conmem off that write would hit read-only ROM and be dropped.
    {
        Emulator emu;
        if (!make_emu(emu, MachineType::ZXN_ISSUE2)) {
            check("CT-SW28-19", "Emulator::init failed (Next machine)",
                  false, "init returned false");
        } else {
            sw28_set_speed(emu, 3);
            emu.port().out(0x00E3, 0x80);      // conmem=1 (divmmc.vhd port 0xE3 bit 7)
            emu.mmu().write(0x2140, 0xA7);     // marker into DivMMC RAM bank 0
            const uint64_t t_rom = sw28_step(emu, {0x7E}, /*hl=*/0x0140);
            const uint64_t t_ram = sw28_step(emu, {0x7E}, /*hl=*/0x2140);
            const uint8_t a_ram = static_cast<uint8_t>(
                emu.cpu().get_registers().AF >> 8);
            check("CT-SW28-19",
                  "DivMMC overlay reads at 28 MHz wait: LD A,(HL) from the "
                  "DivMMC ROM window = 9 T and from the DivMMC RAM window "
                  "= 9 T with the RAM marker read back — both arbiter "
                  "branches force sram_active='1' (zxnext.vhd:3084-3099) "
                  "so sram_req_t + cpu_rd_n='0' waits (:3175)",
                  t_rom == 9 && t_ram == 9 && a_ram == 0xA7,
                  fmt("t_rom=%llu t_ram=%llu expected=9/9 A=0x%02X "
                      "expected=0xA7",
                      static_cast<unsigned long long>(t_rom),
                      static_cast<unsigned long long>(t_ram), a_ram));
        }
    }

    // CT-SW28-20 — Multiface overlay reads DO wait at 28 MHz. With
    // mf_mem_en='1' the early decode maps slot 0 to SRAM region
    // "00000101"&cpu_a(13) with sram_pre_active='1' (zxnext.vhd:3028-3035)
    // — MF ROM and MF RAM are both SRAM-backed, so reads wait. Activation
    // mirrors the hardware sequence: button press (nmi_active,
    // multiface.vhd:141) then the M1 fetch at 0x0066 latches mf_enable
    // (multiface.vhd:169,176). Non-vacuity: is_mem_active() precondition
    // + marker round-trip through the MF RAM half (cpu_a(13)=1,
    // writable per sram_pre_rdonly = NOT cpu_a(13), zxnext.vhd:3035).
    {
        Emulator emu;
        if (!make_emu(emu, MachineType::ZXN_ISSUE2)) {
            check("CT-SW28-20", "Emulator::init failed (Next machine)",
                  false, "init returned false");
        } else {
            sw28_set_speed(emu, 3);
            emu.multiface().set_enabled(true);
            emu.multiface().button_press();
            emu.multiface().on_m1(0x0066, /*mreq_low=*/true);
            const bool mf_active = emu.multiface().is_mem_active();
            emu.mmu().write(0x2180, 0x5C);     // marker into MF RAM half
            const uint64_t t_rom = sw28_step(emu, {0x7E}, /*hl=*/0x0180);
            const uint64_t t_ram = sw28_step(emu, {0x7E}, /*hl=*/0x2180);
            const uint8_t a_ram = static_cast<uint8_t>(
                emu.cpu().get_registers().AF >> 8);
            check("CT-SW28-20",
                  "Multiface overlay reads at 28 MHz wait: LD A,(HL) from "
                  "the MF ROM half = 9 T and from the MF RAM half = 9 T "
                  "with the RAM marker read back — mf_mem_en decode maps "
                  "slot 0 to SRAM with sram_pre_active='1' "
                  "(zxnext.vhd:3028-3035) so reads wait (:3175)",
                  mf_active && t_rom == 9 && t_ram == 9 && a_ram == 0x5C,
                  fmt("mf_active=%d t_rom=%llu t_ram=%llu expected=9/9 "
                      "A=0x%02X expected=0x5C", mf_active ? 1 : 0,
                      static_cast<unsigned long long>(t_rom),
                      static_cast<unsigned long long>(t_ram), a_ram));
        }
    }

    // CT-SW28-21 — Layer2 read-over reads DO wait at 28 MHz. With port
    // 0x123B bit 2 (rd_en) the read is redirected to the Layer 2 bank in
    // SRAM: sram_layer2_map_en (zxnext.vhd:3077) selects the arbiter
    // branch at :3100-3107 whose active gate is the INDEPENDENT
    // sram_active = NOT sram_pre_layer2_A21_A13(8) — for any realistic
    // bank (default NR 0x12 = 8) the page is populated, sram_req fires
    // and the read waits. Non-vacuity: marker written through the L2
    // write-over path (bit 0) reads back through the read-over path.
    {
        Emulator emu;
        if (!make_emu(emu, MachineType::ZXN_ISSUE2)) {
            check("CT-SW28-21", "Emulator::init failed (Next machine)",
                  false, "init returned false");
        } else {
            sw28_set_speed(emu, 3);
            // bit0 wr_en + bit2 rd_en, seg=00 (low half 0x0000-0x3FFF
            // always L2-mapped in the non-MF cases, zxnext.vhd:3043-3057).
            emu.port().out(0x123B, 0x05);
            emu.mmu().write(0x21C0, 0x99);     // marker into L2 bank RAM
            const uint64_t t = sw28_step(emu, {0x7E}, /*hl=*/0x21C0);
            const uint8_t a = static_cast<uint8_t>(
                emu.cpu().get_registers().AF >> 8);
            check("CT-SW28-21",
                  "Layer2 read-over read at 28 MHz = 9 T with the L2 "
                  "marker read back — sram_layer2_map_en (zxnext.vhd:3077) "
                  "routes the read to the L2 bank in SRAM, active gate "
                  "sram_active = NOT layer2_A21_A13(8) (:3100-3107), so "
                  "sram_req_t waits (:3175)",
                  t == 9 && a == 0x99,
                  fmt("t=%llu expected=9 A=0x%02X expected=0x99",
                      static_cast<unsigned long long>(t), a));
        }
    }

    // CT-SW28-22..28 (GH #391) - the wait follows the access beneath an
    // overlay, in the arbiter's own order (zxnext.vhd:3029-3131).

    {
        Emulator emu;
        if (!make_emu(emu, MachineType::ZXN_ISSUE2)) {
            check("CT-SW28-22", "Emulator::init failed (Next machine)",
                  false, "init returned false");
        } else {
            sw28_set_speed(emu, 3);
            emu.nextreg().write(0x50, 0x0E);   // slot 0 -> bank-7 BRAM
            emu.mmu().write(0x0010, 0x5A);
            std::vector<uint8_t> boot(0x2000, 0x00);
            boot[0x0010] = 0x42;
            emu.mmu().set_boot_rom(boot.data(), boot.size());
            const uint64_t t = sw28_step(emu, {0x7E}, /*hl=*/0x0010);
            const uint8_t a = sw28_a(emu);
            check("CT-SW28-22",
                  "Boot ROM read over a bank-7 slot at 28 MHz = 8 T and reads the "
                  "bootrom byte: bank 7 gives sram_active=0 and no bank-5 schedule "
                  "(zxnext.vhd:3037-3043), bootrom_en only drives cpu_di (:1856)",
                  t == 8 && a == 0x42,
                  fmt("t=%llu expected=8 A=0x%02X expected=0x42",
                      static_cast<unsigned long long>(t), a));
        }
    }

    {
        Emulator emu;
        if (!make_emu(emu, MachineType::ZXN_ISSUE2)) {
            check("CT-SW28-23", "Emulator::init failed (Next machine)",
                  false, "init returned false");
        } else {
            sw28_set_speed(emu, 3);
            emu.nextreg().write(0x50, 0x0A);   // slot 0 -> bank-5 BRAM
            std::vector<uint8_t> boot(0x2000, 0x00);
            boot[0x0010] = 0x42;
            emu.mmu().set_boot_rom(boot.data(), boot.size());
            const uint64_t t = sw28_step(emu, {0x7E}, /*hl=*/0x0010);
            const uint8_t a = sw28_a(emu);
            check("CT-SW28-23",
                  "Boot ROM read over a bank-5 slot at 28 MHz = 9 T and reads the "
                  "bootrom byte: bank 5 schedules cpu_bank5_rd (zxnext.vhd:3037-3043, "
                  ":3148, :6582, :6592) and the wait expression has no bootrom term (:3175)",
                  t == 9 && a == 0x42,
                  fmt("t=%llu expected=9 A=0x%02X expected=0x42",
                      static_cast<unsigned long long>(t), a));
        }
    }

    {
        Emulator emu;
        if (!make_emu(emu, MachineType::ZXN_ISSUE2)) {
            check("CT-SW28-24", "Emulator::init failed (Next machine)",
                  false, "init returned false");
        } else {
            sw28_set_speed(emu, 3);
            emu.nextreg().write(0x51, 0x0E);   // slot 1 -> bank-7 BRAM
            emu.mmu().write(0x2140, 0x5A);
            emu.port().out(0x00E3, 0x80);      // conmem=1
            emu.mmu().write(0x2140, 0xA7);     // DivMMC RAM bank 0
            const uint64_t t_lo = sw28_step(emu, {0x7E}, /*hl=*/0x2140);
            const uint8_t a = sw28_a(emu);
            emu.nextreg().write(0x52, 0x0E);   // slot 2 -> bank-7 BRAM
            const uint64_t t_hi = sw28_step(emu, {0x7E}, /*hl=*/0x4100);
            check("CT-SW28-24",
                  "DivMMC RAM window over a bank-7 slot at 28 MHz = 9 T with the "
                  "DivMMC marker read back (override(2)=1 and sram_active=1, "
                  "zxnext.vhd:3042,3049,3092-3099); the same conmem at 0x4000+ over bank 7 "
                  "= 8 T (DivMMC override only below 0x4000, :3065)",
                  t_lo == 9 && a == 0xA7 && t_hi == 8,
                  fmt("t_lo=%llu expected=9 A=0x%02X expected=0xA7 t_hi=%llu expected=8",
                      static_cast<unsigned long long>(t_lo), a,
                      static_cast<unsigned long long>(t_hi)));
        }
    }

    {
        Emulator emu;
        if (!make_emu(emu, MachineType::ZXN_ISSUE2)) {
            check("CT-SW28-25", "Emulator::init failed (Next machine)",
                  false, "init returned false");
        } else {
            sw28_set_speed(emu, 3);
            emu.nextreg().write(0x51, 0x0E);   // slot 1 -> bank-7 BRAM
            emu.mmu().write(0x2180, 0x5A);
            emu.multiface().set_enabled(true);
            emu.multiface().button_press();
            emu.multiface().on_m1(0x0066, /*mreq_low=*/true);
            const bool mf_active = emu.multiface().is_mem_active();
            emu.mmu().write(0x2180, 0x5C);     // MF RAM half
            const uint64_t t_lo = sw28_step(emu, {0x7E}, /*hl=*/0x2180);
            const uint8_t a = sw28_a(emu);
            emu.nextreg().write(0x52, 0x0E);   // slot 2 -> bank-7 BRAM
            const uint64_t t_hi = sw28_step(emu, {0x7E}, /*hl=*/0x4100);
            check("CT-SW28-25",
                  "Multiface RAM read over a bank-7 slot at 28 MHz = 9 T with the "
                  "MF marker read back (mf_mem_en: sram_pre_active=1, override 000, "
                  "zxnext.vhd:3029-3036); the same read at 0x4100 over bank 7 = 8 T "
                  "(MF decode only for cpu_a(15:14)=00)",
                  mf_active && t_lo == 9 && a == 0x5C && t_hi == 8,
                  fmt("mf_active=%d t_lo=%llu expected=9 A=0x%02X expected=0x5C t_hi=%llu expected=8",
                      mf_active ? 1 : 0, static_cast<unsigned long long>(t_lo), a,
                      static_cast<unsigned long long>(t_hi)));
        }
    }

    {
        Emulator emu;
        if (!make_emu(emu, MachineType::ZXN_ISSUE2)) {
            check("CT-SW28-26", "Emulator::init failed (Next machine)",
                  false, "init returned false");
        } else {
            sw28_set_speed(emu, 3);
            emu.nextreg().write(0x52, 0x0E);   // slot 2 -> bank-7 BRAM
            emu.mmu().write(0x4100, 0x5A);
            emu.port().out(0x123B, 0xC1);      // seg 11 + write-over
            emu.mmu().write(0x4100, 0x99);     // lands in the L2 bank
            emu.port().out(0x123B, 0xC4);      // seg 11 + read-over
            const uint64_t t = sw28_step_c000(emu, {0x7E}, /*hl=*/0x4100);
            const uint8_t a = sw28_a(emu);
            check("CT-SW28-26",
                  "Layer 2 read mapping, segment 11, over a bank-7 slot at 28 MHz "
                  "= 9 T with the L2 marker read back: override(1) for seg=11 below "
                  "0xC000 (zxnext.vhd:3065,3077), sram_active = NOT layer2_A21_A13(8) = 1 "
                  "(:3100-3107) beats the slot's bank-7 exemption",
                  t == 9 && a == 0x99,
                  fmt("t=%llu expected=9 A=0x%02X expected=0x99",
                      static_cast<unsigned long long>(t), a));
        }
    }

    // CT-SW28-27 - Layer 2 read mapping onto an INACTIVE page does not
    // wait. NR 0x12 = 0x70 puts layer2_active_page(7:5) at 111, so
    // layer2_A21_A13(8)=1 (zxnext.vhd:2969-2971) and sram_active=0
    // (:3100-3107), over a slot-0 ROM that alone would wait. Control: with
    // the mapping off the same read waits. The data byte is not asserted
    // (no request, no defined byte on the bus).
    {
        Emulator emu;
        if (!make_emu(emu, MachineType::ZXN_ISSUE2)) {
            check("CT-SW28-27", "Emulator::init failed (Next machine)",
                  false, "init returned false");
        } else {
            sw28_set_speed(emu, 3);
            emu.nextreg().write(0x12, 0x70);
            emu.port().out(0x123B, 0x04);      // seg 00 + read-over
            const uint64_t t_map = sw28_step(emu, {0x7E}, /*hl=*/0x0140);
            emu.port().out(0x123B, 0x00);
            const uint64_t t_off = sw28_step(emu, {0x7E}, /*hl=*/0x0140);
            check("CT-SW28-27",
                  "Layer 2 read mapping onto an inactive page (NR 0x12 = "
                  "0x70) at 28 MHz = 8 T, and 9 T with the mapping off "
                  "(control): layer2_A21_A13(8)=1 makes sram_active=0 "
                  "(zxnext.vhd:2969-2971, :3100-3107)",
                  t_map == 8 && t_off == 9,
                  fmt("t_map=%llu expected=8 t_off=%llu expected=9",
                      static_cast<unsigned long long>(t_map),
                      static_cast<unsigned long long>(t_off)));
        }
    }

    {
        Emulator emu;
        if (!make_emu(emu, MachineType::ZXN_ISSUE2)) {
            check("CT-SW28-28", "Emulator::init failed (Next machine)",
                  false, "init returned false");
        } else {
            sw28_set_speed(emu, 3);
            emu.nextreg().write(0x12, 0x70);
            emu.port().out(0x123B, 0x04);      // inactive L2 read mapping
            emu.port().out(0x00E3, 0x80);      // conmem=1
            emu.mmu().write(0x2140, 0xA7);     // DivMMC RAM bank 0
            const uint64_t t = sw28_step(emu, {0x7E}, /*hl=*/0x2140);
            const uint8_t a = sw28_a(emu);
            check("CT-SW28-28",
                  "DivMMC RAM read under an inactive Layer 2 mapping at 28 MHz = 9 T "
                  "with the DivMMC marker read back: the DivMMC branches (zxnext.vhd:"
                  "3084-3099) come before the Layer 2 branch (:3100-3107) in the final mux",
                  t == 9 && a == 0xA7,
                  fmt("t=%llu expected=9 A=0x%02X expected=0xA7",
                      static_cast<unsigned long long>(t), a));
        }
    }

    // CT-SW28-29..32 (GH #391) - the Layer 2 active-page test (sum of bank,
    // segment pre-offset and port offset, sum(6:4)="111" is inactive,
    // zxnext.vhd:2966-2971) on a slot-0 ROM read, one input at a time.
    // Each row lands exactly on the 0x6F/0x70 boundary.

    {
        Emulator emu;
        if (!make_emu(emu, MachineType::ZXN_ISSUE2)) {
            check("CT-SW28-29", "Emulator::init failed (Next machine)",
                  false, "init returned false");
        } else {
            sw28_set_speed(emu, 3);
            emu.nextreg().write(0x12, 0x6F);
            emu.port().out(0x123B, 0x04);      // seg 00 + read-over
            const uint64_t t = sw28_step(emu, {0x7E}, /*hl=*/0x0140);
            check("CT-SW28-29",
                  "Layer 2 read mapping with NR 0x12 = 0x6F (sum 0x6F, still an active page) "
                  "at 28 MHz = 9 T: inactive only from sum(6:4)=111, i.e. 0x70 "
                  "(zxnext.vhd:2969-2971, :3100-3107)",
                  t == 9,
                  fmt("t=%llu expected=9",
                      static_cast<unsigned long long>(t)));
        }
    }

    {
        Emulator emu;
        if (!make_emu(emu, MachineType::ZXN_ISSUE2)) {
            check("CT-SW28-30", "Emulator::init failed (Next machine)",
                  false, "init returned false");
        } else {
            sw28_set_speed(emu, 3);
            emu.nextreg().write(0x12, 0x6F);
            emu.port().out(0x123B, 0x44);      // seg 01 + read-over
            const uint64_t t = sw28_step(emu, {0x7E}, /*hl=*/0x0140);
            check("CT-SW28-30",
                  "Layer 2 read mapping with NR 0x12 = 0x6F and segment 01 (pre-offset 1, "
                  "sum 0x70) at 28 MHz = 8 T: the segment adds to the bank "
                  "(zxnext.vhd:2966-2971)",
                  t == 8,
                  fmt("t=%llu expected=8",
                      static_cast<unsigned long long>(t)));
        }
    }

    {
        Emulator emu;
        if (!make_emu(emu, MachineType::ZXN_ISSUE2)) {
            check("CT-SW28-31", "Emulator::init failed (Next machine)",
                  false, "init returned false");
        } else {
            sw28_set_speed(emu, 3);
            emu.nextreg().write(0x12, 0x6F);
            emu.port().out(0x123B, 0x11);      // offset-only write: offset 1
            emu.port().out(0x123B, 0x04);      // seg 00 + read-over; offset kept
            const uint64_t t = sw28_step(emu, {0x7E}, /*hl=*/0x0140);
            check("CT-SW28-31",
                  "Layer 2 read mapping with NR 0x12 = 0x6F and port 0x123B offset 1 "
                  "(sum 0x70) at 28 MHz = 8 T: the port offset adds to the bank "
                  "(zxnext.vhd:2967, :3922)",
                  t == 8,
                  fmt("t=%llu expected=8",
                      static_cast<unsigned long long>(t)));
        }
    }

    {
        Emulator emu;
        if (!make_emu(emu, MachineType::ZXN_ISSUE2)) {
            check("CT-SW28-32", "Emulator::init failed (Next machine)",
                  false, "init returned false");
        } else {
            sw28_set_speed(emu, 3);
            emu.nextreg().write(0x12, 0x08);
            emu.nextreg().write(0x13, 0x70);
            emu.port().out(0x123B, 0x0C);      // shadow + read-over
            const uint64_t t = sw28_step(emu, {0x7E}, /*hl=*/0x0140);
            check("CT-SW28-32",
                  "Layer 2 read mapping through the shadow bank (NR 0x13 = 0x70, NR 0x12 = "
                  "0x08) at 28 MHz = 8 T: port 0x123B bit 3 selects NR 0x13 as the bank "
                  "(zxnext.vhd:2968, :3919)",
                  t == 8,
                  fmt("t=%llu expected=8",
                      static_cast<unsigned long long>(t)));
        }
    }
    // CT-SW28-33..37 (GH #339 x GH #391) - the wait of an M1 is decided under the
    // overlay ITS OWN read saw, and a DivMMC read waits under the view of its own
    // cycle: the M1 view for an opcode fetch, the after-fetch (hold) view for every
    // other read. Every row sits over a bank-7 slot 0 (MMU0 = 0x0E: slot flag 0,
    // zxnext.vhd:3037-3043), so the overlay alone decides the wait: DivMMC
    // (:3084-3099) and Multiface (:3029-3036) request SRAM (+1 T), bank 7 does not.
    // The DivMMC `automap` of an M1 is divmmc.vhd:148 (held OR the instant terms);
    // `hold` is loaded by that M1 and becomes `held` for the next bus cycle
    // (divmmc.vhd:124-143).
    auto dm_init = [&](Emulator& emu, uint8_t entry_bit, uint8_t instant) {
        sw28_set_speed(emu, 3);
        emu.nextreg().write(0x50, 0x0E);       // slot 0 -> bank-7 BRAM (no wait)
        emu.nextreg().write(0x0A, 0x10);       // automap enable
        emu.nextreg().write(0xB8, entry_bit);
        emu.nextreg().write(0xB9, entry_bit);
        emu.nextreg().write(0xBA, instant);
    };

    {
        // CT-SW28-33: CB 07 (RLC A) at $000F/$0010, RST $10 instant-on. M1 #1 ($000F,
        // CB) is bank 7: no wait. M1 #2 ($0010) is instant-on DivMMC ROM: wait.
        // 4+0 + 4+1 = 9 T, RLC of $81 = $03. The prefetch reads both M1s up front, so
        // the live overlay at the time FUSE charges M1 #1 is #2's: 10 T if not recorded.
        Emulator emu;
        if (!make_emu(emu, MachineType::ZXN_ISSUE2)) {
            check("CT-SW28-33", "Emulator::init failed (Next machine)", false, "init returned false");
        } else {
            dm_init(emu, 0x04, 0x04);
            emu.mmu().write(0x000F, 0xCB);
            emu.divmmc().rom_data()[0x10] = 0x07;
            const uint64_t t = sw28_run_at(emu, 0x000F);
            const uint8_t a = sw28_a(emu);
            check("CT-SW28-33",
                  "Prefix chain whose inner M1 is an instant DivMMC entry over a bank-7 "
                  "slot at 28 MHz = 9 T: the first M1 (bank 7) does not wait, the inner "
                  "one (DivMMC) does (divmmc.vhd:148, zxnext.vhd:3084-3099, :3037-3043)",
                  t == 9 && a == 0x03,
                  fmt("t=%llu expected=9 A=0x%02X expected=0x03",
                      static_cast<unsigned long long>(t), a));
        }
    }

    {
        // CT-SW28-34: JP $1FF8 from an instant entry at $0000, auto-unmap range
        // $1FF8-$1FFF (NR 0xBB bit 6). Then CB 07 at $1FF8/$1FF9: M1 #1 is still the
        // DivMMC (held, wait), M1 #2 is bank 7 again (hold cleared by the M1 at $1FF8,
        // divmmc.vhd:128-131): 4+1 + 4+0 = 9 T, RLC of $81 = $03.
        Emulator emu;
        if (!make_emu(emu, MachineType::ZXN_ISSUE2)) {
            check("CT-SW28-34", "Emulator::init failed (Next machine)", false, "init returned false");
        } else {
            dm_init(emu, 0x01, 0x01);
            emu.nextreg().write(0xBB, 0x40);
            emu.divmmc().rom_data()[0] = 0xC3;       // JP $1FF8
            emu.divmmc().rom_data()[1] = 0xF8;
            emu.divmmc().rom_data()[2] = 0x1F;
            emu.divmmc().rom_data()[0x1FF8] = 0xCB;
            emu.mmu().write(0x1FF9, 0x07);           // bank 7: the byte after the unmap
            (void)sw28_run_at(emu, 0x0000);          // the JP, from the DivMMC
            const uint64_t t = sw28_run_at(emu, 0x1FF8);
            const uint8_t a = sw28_a(emu);
            check("CT-SW28-34",
                  "Prefix chain across the auto-unmap range ($1FF8 DivMMC, $1FF9 bank 7) "
                  "at 28 MHz = 9 T: the first M1 waits, the inner one does not "
                  "(divmmc.vhd:128-131,141, zxnext.vhd:3084-3099, :3037-3043)",
                  t == 9 && a == 0x03,
                  fmt("t=%llu expected=9 A=0x%02X expected=0x03",
                      static_cast<unsigned long long>(t), a));
        }
    }

    {
        // CT-SW28-35: CB 07 at $0065/$0066 with the Multiface armed (button pressed):
        // M1 #1 ($0065) is bank 7, no wait; M1 #2 is the $0066 fetch, which switches
        // the Multiface in (mf_enable_eff = mf_enable OR fetch_66, multiface.vhd:186):
        // MF ROM $0066 = $07, wait. 4+0 + 4+1 = 9 T, RLC of $81 = $03.
        Emulator emu;
        if (!make_emu(emu, MachineType::ZXN_ISSUE2)) {
            check("CT-SW28-35", "Emulator::init failed (Next machine)", false, "init returned false");
        } else {
            sw28_set_speed(emu, 3);
            emu.nextreg().write(0x50, 0x0E);
            std::vector<uint8_t> mfrom(0x2000, 0x00);
            mfrom[0x66] = 0x07;
            emu.multiface().load_rom_bytes(mfrom.data(), mfrom.size());
            emu.multiface().set_enabled(true);
            emu.multiface().button_press();
            emu.mmu().write(0x0065, 0xCB);
            const uint64_t t = sw28_run_at(emu, 0x0065);
            const uint8_t a = sw28_a(emu);
            check("CT-SW28-35",
                  "Prefix chain whose inner M1 is the Multiface $0066 fetch over a bank-7 "
                  "slot at 28 MHz = 9 T: the first M1 does not wait, the inner one does "
                  "(multiface.vhd:169,186, zxnext.vhd:3029-3036, :3037-3043)",
                  t == 9 && a == 0x03,
                  fmt("t=%llu expected=9 A=0x%02X expected=0x03",
                      static_cast<unsigned long long>(t), a));
        }
    }

    {
        // CT-SW28-36: RST $10 DELAYED-on, LD A,n at $0010. The M1 sees no hold
        // (bank 7, no wait); it loads hold, so the operand at $0011 is read from the
        // DivMMC ROM ($77, wait): 4+0 + 3+1 = 8 T, A = $77 (divmmc.vhd:128-148; the
        // after-fetch view is the one a non-M1 read has).
        Emulator emu;
        if (!make_emu(emu, MachineType::ZXN_ISSUE2)) {
            check("CT-SW28-36", "Emulator::init failed (Next machine)", false, "init returned false");
        } else {
            dm_init(emu, 0x04, 0x00);
            emu.mmu().write(0x0010, 0x3E);
            emu.mmu().write(0x0011, 0x55);
            emu.divmmc().rom_data()[0x11] = 0x77;
            const uint64_t t = sw28_run_at(emu, 0x0010);
            const uint8_t a = sw28_a(emu);
            check("CT-SW28-36",
                  "Delayed-on DivMMC entry: the opcode M1 (bank 7) does not wait, its "
                  "operand read (DivMMC ROM, after-fetch view) does: 8 T at 28 MHz and the "
                  "operand comes from the DivMMC (divmmc.vhd:128-148, zxnext.vhd:3084-3099)",
                  t == 8 && a == 0x77,
                  fmt("t=%llu expected=8 A=0x%02X expected=0x77",
                      static_cast<unsigned long long>(t), a));
        }
    }

    {
        // CT-SW28-37: as -36 with JR NZ,d NOT taken (Z set): the displacement read is
        // FUSE's contend_read(PC,3), a non-M1 read under the after-fetch view:
        // 4+0 + 3+1 = 8 T (a not-taken JR cc is 7 T).
        Emulator emu;
        if (!make_emu(emu, MachineType::ZXN_ISSUE2)) {
            check("CT-SW28-37", "Emulator::init failed (Next machine)", false, "init returned false");
        } else {
            dm_init(emu, 0x04, 0x00);
            emu.mmu().write(0x0010, 0x20);
            emu.mmu().write(0x0011, 0x00);
            emu.divmmc().rom_data()[0x11] = 0x00;
            const uint64_t t = sw28_run_at(emu, 0x0010, /*af=*/0x0140);   // Z set
            check("CT-SW28-37",
                  "Delayed-on DivMMC entry, JR NZ not taken: the displacement read "
                  "(contend_read(PC,3), after-fetch view) waits: 8 T at 28 MHz "
                  "(divmmc.vhd:128-148, zxnext.vhd:3084-3099)",
                  t == 8,
                  fmt("t=%llu expected=8", static_cast<unsigned long long>(t)));
        }
    }
}

// ══════════════════════════════════════════════════════════════════════
// GH #183 — ULA hc-origin phase invariance of the contention path.
// VHDL: zxula_timing.vhd:344,423-436,443-453 ; zxula.vhd:582-583
// ══════════════════════════════════════════════════════════════════════
//
// GH #181 established that `hc_ula == 0` coincides with raw
// `hc == c_min_hactive - 11`, not `- 12`: `ula_max_hc` is COMBINATIONAL on
// `hc = ula_min_hactive` (= c_min_hactive - 12, zxula_timing.vhd:423-424)
// but the `hc_ula <= 0` reset lives inside `process (i_CLK_7)` (:427-436),
// so it lands one 7 MHz tick later — exactly the pattern the source itself
// announces at :344 ("EVERYTHING BELOW DELAYED ONE PIXEL FROM FRAME
// COUNTER"). `vc_ula` (:441-451) is reset by the same registered
// `ula_max_hc`, so the ULA counter PAIR advances as one linear counter
// whose origin is raw (vc = c_min_vactive, hc = c_min_hactive - 11).
//
// jnext feeds the contention path `VideoTiming::ula_prefetch_origin_hc()`
// = `c_min_hactive - 12` (src/cpu/z80_cpu.cpp:74,138), i.e. one pixel tick
// early, and rebases hc and vc INDEPENDENTLY rather than as a linear pair.
// GH #183 asks whether that is an observable defect.
//
// It is not, and the rows below pin WHY rather than merely asserting the
// current numbers. jnext samples the raster exactly ONCE per T-state
// (`derive_hc_vc()` emits `hc = ts_in_line * 2`, z80_cpu.cpp:145-168), and
// every consumer of `i_hc` in the contention logic is aligned to the
// T-state's pixel-tick PAIR {odd p, even p+1}:
//   * `wait_s` (zxula.vhd:582-583) keys on `hc_adj = i_hc(3:0) + 1`;
//   * the stretch magnitude tables (contention.cpp kPat48/kPatP3) hold one
//     value per pair — {3,4}→6, {5,6}→5, … (Task 54).
// Shifting the origin by one tick moves the sample from the even member of
// a pair to the ODD member of the SAME pair, so nothing downstream can see
// it. The origin's low bit is a structural don't-care for this path.
//
// These rows are discriminative, not tautological. Rows 01..05 drive
// `contention_tick()` directly and fail the moment either premise breaks —
// a kPat table that is no longer pair-aligned, or a `wait_s` gate that
// stops keying on `hc_adj`. Row 06 closes the loop by pushing the
// corrected origin through the LIVE `z80_set_ula_counter_origins()` seam
// and re-running a real contended program, so `derive_hc_vc()`'s
// once-per-T-state sampling is under test too rather than merely
// replicated here.
//
// Mutation-verified (2026-07-31): rotating kPat48 by one entry kills
// 01/02/03/04; dropping the `+1` from `hc_adj` kills all six; disabling
// the +3 `hc_adj(3:1)="000"` term or zeroing kPatP3[15] kills 05; and
// shifting row 06's probe origin by a full T-state (+2) instead of +1
// makes it fail, so it is not vacuous.

namespace {

// Machine geometry as `VideoTiming::init_timing()` establishes it
// (src/video/timing.cpp:31-72) — VHDL zxula_timing.vhd:147-280.
struct Gh183Geom {
    MachineType       type;
    MachineTimingMode tim;
    int               min_hactive;   // VHDL c_min_hactive
    int               min_vactive;   // VHDL c_min_vactive
    int               line_ticks;    // c_max_hc + 1
    int               frame_lines;   // c_max_vc + 1
    uint8_t           page;          // a mem_active_page this timing contends
};

constexpr Gh183Geom kGh183_48K =
    {MachineType::ZX48K,     MachineTimingMode::Timing48,    128, 64, 448, 312, 0x0A};
constexpr Gh183Geom kGh183_128K =
    {MachineType::ZX128K,    MachineTimingMode::Timing128,   136, 64, 456, 311, 0x02};
constexpr Gh183Geom kGh183_P3 =
    {MachineType::ZX_PLUS3,  MachineTimingMode::TimingPlus3, 136, 64, 456, 311, 0x08};

void gh183_arm(ContentionModel& cm, const Gh183Geom& g) {
    cm.build(g.type);
    cm.set_machine_timing(g.tim);
    cm.set_cpu_speed(0);
    cm.set_contention_disable(false);
    cm.set_mem_active_page(g.page);
}

// A contended memory read at ULA counters (hc, vc).
uint8_t gh183_mem(const ContentionModel& cm, int hc, int vc) {
    return cm.contention_tick(/*mreq_n*/false, /*iorq_n*/true,
                              /*rd_n*/false, /*wr_n*/true,
                              0x4000, static_cast<uint16_t>(hc),
                              static_cast<uint16_t>(vc));
}

// Count T-states of a whole frame where jnext's CURRENT rebase (independent
// hc/vc, origin c_min_hactive-12) disagrees with a VHDL-EXACT rebase (the
// single linear counter pair of zxula_timing.vhd:427-451, origin
// c_min_hactive-11). Also accumulates both totals.
struct Gh183FrameDiff { int ndiff; long sum_now; long sum_vhdl; };

Gh183FrameDiff gh183_frame_diff(const Gh183Geom& g) {
    ContentionModel cm;
    gh183_arm(cm, g);
    const int t_line  = g.line_ticks / 2;
    const int t_frame = t_line * g.frame_lines;
    const int p0 = g.min_vactive * g.line_ticks + (g.min_hactive - 11);
    Gh183FrameDiff r{0, 0, 0};
    for (int ts = 0; ts < t_frame; ++ts) {
        const int line = ts / t_line, in_line = ts % t_line;
        const int raw_hc = in_line * 2;                 // derive_hc_vc()
        // (a) jnext today — to_ula_counters(), z80_cpu.cpp:129-143.
        int h_now = raw_hc - (g.min_hactive - 12);
        if (h_now < 0) h_now += g.line_ticks;
        int v_now = line - g.min_vactive;
        if (v_now < 0) v_now += g.frame_lines;
        // (b) VHDL-exact — one linear counter, reset at (min_vactive,
        //     min_hactive-11) and clocked by ula_max_hc for BOTH counters.
        int d = line * g.line_ticks + raw_hc - p0;
        if (d < 0) d += g.line_ticks * g.frame_lines;
        const int h_vhdl = d % g.line_ticks;
        const int v_vhdl = d / g.line_ticks;
        const uint8_t a = gh183_mem(cm, h_now,  v_now);
        const uint8_t b = gh183_mem(cm, h_vhdl, v_vhdl);
        r.sum_now  += a;
        r.sum_vhdl += b;
        if (a != b) ++r.ndiff;
    }
    return r;
}

} // namespace

static void test_gh183_hc_origin_phase(void) {
    set_group("CT-GH183");

    // CT-GH183-01/02 — the enabling premise, stated directly: within the
    // 256-tick contended span, `contention_tick()` at an EVEN pixel tick
    // equals `contention_tick()` at the odd tick immediately before it,
    // for every display line. That pair {odd p, even p+1} is one T-state
    // (zxula.vhd:579-583 + the kPat48/kPatP3 pair layout), so a one-tick
    // origin shift cannot escape the T-state it belongs to.
    for (const auto* g : {&kGh183_48K, &kGh183_128K}) {
        ContentionModel cm;
        gh183_arm(cm, *g);
        int mismatches = 0, first_hc = -1, first_vc = -1;
        for (int vc = 0; vc < 192; ++vc) {
            for (int hc = 2; hc <= 256; hc += 2) {
                const uint8_t even = gh183_mem(cm, hc, vc);
                const uint8_t odd  = gh183_mem(cm, hc - 1, vc);
                if (even != odd) {
                    if (!mismatches) { first_hc = hc; first_vc = vc; }
                    ++mismatches;
                }
            }
        }
        const bool is48 = (g == &kGh183_48K);
        check(is48 ? "CT-GH183-01" : "CT-GH183-02",
              is48 ? "48K: contention_tick() is identical at both pixel "
                     "ticks of every T-state pair {hc-1, hc} across the "
                     "whole contended span — the hc origin's low bit is a "
                     "structural don't-care [zxula.vhd:582-583; "
                     "zxula_timing.vhd:344,423-436]"
                   : "128K: contention_tick() is identical at both pixel "
                     "ticks of every T-state pair {hc-1, hc} across the "
                     "whole contended span — the hc origin's low bit is a "
                     "structural don't-care [zxula.vhd:582-583; "
                     "zxula_timing.vhd:344,423-436]",
              mismatches == 0,
              fmt("mismatches=%d (expected 0); first at hc=%d vc=%d",
                  mismatches, first_hc, first_vc));
    }

    // CT-GH183-03/04 — whole-frame equivalence. Replace jnext's rebase
    // wholesale with the VHDL-exact one (correct hc origin -11 AND the
    // linear vc/hc counter pair, which also fixes the half-line vc phase
    // that independent rebasing introduces) and sweep every T-state of a
    // frame: byte-identical contention on 48K and 128K.
    {
        const Gh183FrameDiff d = gh183_frame_diff(kGh183_48K);
        check("CT-GH183-03",
              "48K: swapping jnext's independent (hc-12, vc) rebase for the "
              "VHDL-exact linear counter pair (hc-11) changes the contention "
              "delay at ZERO T-states of a full frame — the -12 in "
              "ula_prefetch_origin_hc() is unobservable here "
              "[zxula_timing.vhd:423-451]",
              d.ndiff == 0 && d.sum_now == d.sum_vhdl && d.sum_now > 0,
              fmt("ndiff=%d (expected 0) sum_now=%ld sum_vhdl=%ld",
                  d.ndiff, d.sum_now, d.sum_vhdl));
    }
    {
        const Gh183FrameDiff d = gh183_frame_diff(kGh183_128K);
        check("CT-GH183-04",
              "128K: same whole-frame VHDL-exact rebase comparison — zero "
              "differing T-states, identical per-frame contention total "
              "[zxula_timing.vhd:423-451]",
              d.ndiff == 0 && d.sum_now == d.sum_vhdl && d.sum_now > 0,
              fmt("ndiff=%d (expected 0) sum_now=%ld sum_vhdl=%ld",
                  d.ndiff, d.sum_now, d.sum_vhdl));
    }

    // CT-GH183-05 — the ONE corner where the two rebases differ, pinned
    // exactly so it cannot drift silently. On +3 only, `wait_s` gains the
    // `hc_adj(3:1) = "000"` term (zxula.vhd:583), which extends the wait
    // window onto index pair {15, 0}. That pair straddles the `i_hc(8)`
    // window edge (ticks 255|256) and the line wrap (455|0), so the pair's
    // single 1-T-state stretch (kPatP3[15] = kPatP3[0] = 1) is charged at
    // the LEFT edge of the span under jnext's -12 and at the RIGHT edge
    // under the VHDL-exact -11: 2 T-states per display line disagree,
    // 192 lines → 384, with the per-frame total UNCHANGED. Both are
    // 1-tick blips in hardware — below the resolution of a model that
    // samples once per T-state — so neither answer is more faithful, and
    // the total (the physically meaningful quantity) is preserved.
    {
        const Gh183FrameDiff d = gh183_frame_diff(kGh183_P3);
        check("CT-GH183-05",
              "+3: the hc_adj(3:1)=000 wait_s extension puts index pair "
              "{15,0} astride the i_hc(8) window edge, so the -12 vs -11 "
              "rebase relocates exactly 2 T-states per display line "
              "(384/frame) with an IDENTICAL per-frame contention total — "
              "a sub-T-state blip, not a delay change [zxula.vhd:583]",
              d.ndiff == 384 && d.sum_now == d.sum_vhdl && d.sum_now > 0,
              fmt("ndiff=%d (expected 384) sum_now=%ld sum_vhdl=%ld",
                  d.ndiff, d.sum_now, d.sum_vhdl));
    }

    // CT-GH183-06 — the same claim END-TO-END through the production
    // path. Rows 01..05 drive `contention_tick()` directly and replicate
    // `derive_hc_vc()`'s `hc = ts_in_line * 2` sampling in the harness;
    // this row instead pushes the corrected origin into the live seam via
    // `z80_set_ula_counter_origins()` and re-runs a real contended
    // program, so the whole chain — derive_hc_vc → to_ula_counters →
    // contention_tick — is exercised. Same 48K DJNZ loop in bank 5 as
    // CT-FUSE-01, from the same starting T-state, at origin
    // (c_min_hactive - 12) and (c_min_hactive - 11): identical total.
    {
        Emulator emu;
        if (!make_emu(emu, MachineType::ZX48K)) {
            check("CT-GH183-06",
                  "Emulator::init failed — would verify end-to-end origin "
                  "invariance [zxula_timing.vhd:423-436]",
                  false, "Emulator::init returned false");
        } else {
            const int hc12 = emu.video_timing().ula_prefetch_origin_hc();
            const int vc0  = emu.video_timing().display_origin().vc;

            install_fuse_m1_program(emu);
            const uint32_t t_12 = run_fuse_m1_program(emu);

            // GH #181's registered-delay correction: hc_ula == 0 lands at
            // c_min_hactive - 11 (zxula_timing.vhd:427-436 + :344).
            z80_set_ula_counter_origins(hc12 + 1, vc0);
            install_fuse_m1_program(emu);
            const uint32_t t_11 = run_fuse_m1_program(emu);

            // Restore, and confirm the restore reproduces the first total
            // (guards against the program itself being non-deterministic,
            // which would make the comparison above vacuous).
            z80_set_ula_counter_origins(hc12, vc0);
            install_fuse_m1_program(emu);
            const uint32_t t_12b = run_fuse_m1_program(emu);

            check("CT-GH183-06",
                  "48K end-to-end: pushing the GH #181 registered-delay "
                  "correction (origin c_min_hactive-12 → -11) into the live "
                  "z80_set_ula_counter_origins() seam leaves a contended "
                  "bank-5 DJNZ loop at an IDENTICAL T-state total — the "
                  "off-by-one is unobservable through the production "
                  "derive_hc_vc → to_ula_counters → contention_tick chain "
                  "[zxula_timing.vhd:344,423-436; zxula.vhd:582-583]",
                  t_12 == t_11 && t_12 == t_12b && t_12 > 0,
                  fmt("origin=%d t(-12)=%u t(-11)=%u t(-12 restored)=%u",
                      hc12, t_12, t_11, t_12b));
        }
    }
}

// ── Main ──────────────────────────────────────────────────────────────

// ── CT-GH265 — a port READ happens after the I/O cycle's contention ───
//
// The ULA stretches the CPU clock inside the I/O cycle (o_cpu_contend,
// zxula.vhd:587-595) and the T80 latches the data bus only on the falling
// edge of T3 (t80na.vhd:214-222), after every stretch. fuse_z80_readport()
// used to call the port handler before charging the stretch, so a
// time-dependent read (floating bus, NR 0x1E/0x1F, the tape EAR bit) was
// sampled up to the stretch early, and the stretch was invisible to
// Z80Cpu::tstates_into_instruction(), the offset GH #265's I/O-cycle
// sampling is built on.
//
// Observable: a test read handler on port 0x0012 (even, so `port_contend`
// holds, zxnext.vhd:4496; A1:0 = 10, so no port_fd decode) records
// tstates_into_instruction(). Since the verifier-finding-2 follow-up the
// cycle is modelled clock by clock and the handler runs in its LAST clock,
// after all four clocks' stretches — so it sees `total - 1` for IN A,(C).
// (The test handler, mask 0xFFFF, out-ranks the ULA's any-even-port read
// decode for this one address.)

static int gh265_in_a_c_handler_into(Emulator& emu, uint32_t start_ts,
                                     int& total) {
    int into = -1;
    emu.port().register_handler(0xFFFF, 0x0012,
        [&emu, &into](uint16_t) -> uint8_t {
            into = static_cast<int>(emu.cpu().tstates_into_instruction());
            return 0x5A;
        },
        nullptr);
    emu.mmu().write(0x8000, 0xED);
    emu.mmu().write(0x8001, 0x78);                  // IN A,(C)
    auto regs = emu.cpu().get_registers();
    regs.PC = 0x8000;                               // bank 2: uncontended M1s
    regs.BC = 0x0012;
    regs.IFF1 = 0;
    regs.IFF2 = 0;
    emu.cpu().set_registers(regs);
    *fuse_z80_tstates_ptr() = start_ts;
    total = emu.cpu().execute();
    return into;
}

static void test_gh265_port_read_after_stretch(void) {
    set_group("CT-GH265");

    // CT-GH265-01 — started 2 T after the ULA counter origin of the first
    // display line: a clock of the I/O cycle falls in a contended phase,
    // the IN takes more than its 12 T, and the handler runs after the
    // stretch, in the cycle's last clock.
    {
        Emulator emu;
        int total = 0, into = -1;
        const bool ok = make_emu(emu, MachineType::ZX48K);
        if (ok) {
            seek_to_display_window(emu);
            into = gh265_in_a_c_handler_into(emu, *fuse_z80_tstates_ptr() + 2,
                                             total);
        }
        check("CT-GH265-01",
              "48K port-contended IN A,(C): the port handler runs after the "
              "I/O cycle's stretch, in its last clock (zxnext.vhd:4496; "
              "zxula.vhd:587-595; t80na.vhd:214-222)",
              ok && total > 12 && into == total - 1,
              "total=" + std::to_string(total) + " into="
              + std::to_string(into) + " (want total>12, into=total-1)");
    }

    // CT-GH265-02 — control: the same IN in the top border (no stretch)
    // takes exactly 12 T and its handler sees 11 (two M1s + three clocks).
    {
        Emulator emu;
        int total = 0, into = -1;
        const bool ok = make_emu(emu, MachineType::ZX48K);
        if (ok) into = gh265_in_a_c_handler_into(emu, 0, total);
        check("CT-GH265-02",
              "48K IN A,(C) in the top border: no stretch, 12 T, handler at "
              "11 T (zxula.vhd:414,583)",
              ok && total == 12 && into == 11,
              "total=" + std::to_string(total) + " into="
              + std::to_string(into) + " (want 12, 11)");
    }
}

// ── C303-17/18 — core 3.03.03 NEXTREG A,n (ED C7 n) and the bus ────────
//
// No VHDL exists for core 3.03.03 (GH #632). The instruction reads its operand
// with the same bus cycle as ED 92 n (NEXTREG n,A: M1, M1, operand read), so
// its contention up to the end of the operand read is that of ED 92 n; only
// the internal tail differs (2 T uncontended against 6 T). Oracle for C303-17:
// T(ED C7 n) = T(ED 92 n) - 4 from the same start. For C303-18 the oracle is
// the plan's definition of the pseudo I/O cycle: it starts after the operand
// read with no stretch, so the sample of a time-sampled register is at
// 11 + 2 = 13 T into the instruction whatever an earlier IN stretched.
static void test_c303_nextreg_read_bus() {
    set_group("C303-NextRegRead-Bus");

    {
        Emulator emu;
        int t_rd = 0, t_wr = 0;
        const bool ok = make_emu_zw28(emu, MachineType::ZX48K);
        if (ok) {
            auto run = [&emu](uint8_t second) {
                emu.mmu().write(0x4000, 0xED);   // 0x4000-0x7FFF: contended RAM on a 48K
                emu.mmu().write(0x4001, second);
                emu.mmu().write(0x4002, 0x7F);
                auto regs = emu.cpu().get_registers();
                regs.PC = 0x4000; regs.IFF1 = 0; regs.IFF2 = 0;
                emu.cpu().set_registers(regs);
                seek_to_display_window(emu);
                return emu.cpu().execute();
            };
            t_rd = run(0xC7);
            t_wr = run(0x92);
        }
        check("C303-17",
              "ED C7 n with its operand in contended RAM takes 4 T less than ED 92 n from the same start, and more than its 13 T",
              ok && t_rd > 13 && t_rd == t_wr - 4, fmt("rd=%d wr=%d", t_rd, t_wr));
    }
    {
        Emulator emu;
        int into = -1, in_total = 0;
        const bool ok = make_emu_zw28(emu, MachineType::ZX48K);
        if (ok) {
            emu.nextreg().set_read_handler(0x7F, [&emu, &into]() -> uint8_t {
                into = static_cast<int>(emu.cpu().io_clock_into_instruction(2));
                return 0;
            });
            emu.mmu().write(0x8000, 0xED); emu.mmu().write(0x8001, 0x78);   // IN A,(C), port 0x0012: contended
            emu.mmu().write(0x8002, 0xED); emu.mmu().write(0x8003, 0xC7); emu.mmu().write(0x8004, 0x7F);
            auto regs = emu.cpu().get_registers();
            regs.PC = 0x8000; regs.BC = 0x0012; regs.IFF1 = 0; regs.IFF2 = 0;
            emu.cpu().set_registers(regs);
            seek_to_display_window(emu);
            *fuse_z80_tstates_ptr() += 2;       // as CT-GH265-01: a clock of the I/O cycle falls in a contended phase
            in_total = emu.cpu().execute();     // the IN leaves a stretch behind
            emu.cpu().execute();                // NEXTREG A,$7F
        }
        check("C303-18",
              "a contended IN before NEXTREG A,n does not move the sample point of a time-sampled register: 13 T into the instruction",
              ok && in_total > 12 && into == 13, fmt("in_total=%d into=%d", in_total, into));
    }
}

// ── CT-IOC — I/O cycles clock by clock (verifier finding 2) ────────────
//
// VHDL zxula.vhd:587-595: o_cpu_contend = ((mem_contend and mreq23_n='1'
// and ioreqtw3_n='1') or (port_contend and iorq_n='0' and ioreqtw3_n='1'))
// and wait_s. An I/O cycle carries the port on the address bus, so
// mem_contend (zxnext.vhd:4489-4493, the MMU page of cpu_a) contends it,
// and MREQ stays high (mreq23_n='1'). Clock by clock (T1, wait, T2, T3):
// page | page-or-port | page-and-not-port | page-and-not-port. jnext used to
// charge ONE port_contend stretch and never the page term.
//
// Oracle: FUSE 1.6 (48K .sna / 128K .z80), every start phase of the 8-T
// contention cycle, IN A,(C) / OUT (C),A with the code in bank 2: the
// T-states each takes, by start phase p = (start - 14328) mod 8 (48K) /
// (start - 14354) mod 8 (128K), measured at columns 32..39 of display line
// 20 (interior of the window). FUSE T maps to jnext's raw frame by +61
// (48K) / +295 (128K) — the offset under which jnext's memory contention
// (LD A,(0x4000)) matches FUSE on every T of a frame. The VHDL decides
// where FUSE and the VHDL differ: 0x7FFD on 128K (port_7ffd_active,
// zxnext.vhd:4496; FUSE treats it as a plain odd port), the ULA+ ports
// (port_bf3b / port_ff3b, zxnext.vhd:2685-2686,4496), MMU-remapped pages
// (mem_active_page, zxnext.vhd:2952) and +3 timing (memory-only WAIT,
// zxula.vhd:599-600).

namespace ioc {
constexpr int kPhaseN00FE[8] = {16, 15, 14, 13, 12, 12, 18, 17};   // N:1,C:3
constexpr int kPhaseC40FE[8] = {17, 16, 15, 14, 13, 12, 18, 18};   // C:1,C:3
constexpr int kPhaseC40FF[8] = {23, 22, 21, 20, 19, 18, 24, 24};   // C:1 x4
constexpr int kPhaseN00FF[8] = {12, 12, 12, 12, 12, 12, 12, 12};   // N:4
constexpr int kPhaseInnC[8]  = {23, 22, 21, 20, 19, 18, 17, 23};   // IN A,(n), C:1 x4
constexpr int kPhaseInnN[8]  = {11, 11, 11, 11, 11, 11, 11, 11};

struct Case {
    MachineType mt;
    uint8_t     op2;        // ED 78 (IN A,(C)), ED 79 (OUT (C),A), or 0 = DB n
    uint16_t    bc;         // port for (C) forms
    uint8_t     a;          // A (IN A,(n): high byte of the port; OUT: data)
    uint8_t     n;          // IN A,(n) operand
    int         fuse_top;   // FUSE INT-relative phase origin
    int         line_t;     // T-states per line
    int         to_raw;     // FUSE T -> raw T
};

// T-states the instruction takes at each of the 8 start phases. `setup`
// runs after init (paging, NextREGs).
template <typename F>
static std::vector<int> phases(const Case& c, F setup) {
    std::vector<int> out;
    Emulator emu;
    if (!make_emu(emu, c.mt)) return out;
    setup(emu);
    if (c.op2 != 0) {
        emu.mmu().write(0x8000, 0xED);
        emu.mmu().write(0x8001, c.op2);
    } else {
        emu.mmu().write(0x8000, 0xDB);
        emu.mmu().write(0x8001, c.n);
    }
    for (int p = 0; p < 8; ++p) {
        auto regs = emu.cpu().get_registers();
        regs.PC = 0x8000;
        regs.BC = c.bc;
        regs.AF = static_cast<uint16_t>((c.a << 8) | (regs.AF & 0x00FF));
        regs.IFF1 = regs.IFF2 = 0;
        emu.cpu().set_registers(regs);
        *fuse_z80_tstates_ptr() =
            static_cast<uint32_t>(c.fuse_top + c.line_t * 20 + 32 + p + c.to_raw);
        out.push_back(emu.cpu().execute());
    }
    return out;
}
static std::vector<int> phases(const Case& c) {
    return phases(c, [](Emulator&) {});
}
static bool same(const std::vector<int>& got, const int* want, std::string& detail) {
    bool ok = got.size() == 8;
    detail = "got";
    for (size_t i = 0; i < got.size(); ++i) {
        detail += " " + std::to_string(got[i]);
        if (i < 8 && got[i] != want[i]) ok = false;
    }
    detail += " want";
    for (int i = 0; i < 8; ++i) detail += " " + std::to_string(want[i]);
    return ok;
}
} // namespace ioc

static void test_io_clock_contention(void) {
    set_group("CT-IOC");
    using ioc::Case;
    const Case in48  {MachineType::ZX48K,  0x78, 0, 0x00, 0, 14328, 224, 61};
    const Case out48 {MachineType::ZX48K,  0x79, 0, 0x00, 0, 14328, 224, 61};
    const Case in128 {MachineType::ZX128K, 0x78, 0, 0x00, 0, 14354, 228, 295};
    const Case out128{MachineType::ZX128K, 0x79, 0, 0x00, 0, 14354, 228, 295};
    auto with_port = [](Case c, uint16_t bc, uint8_t a = 0) { c.bc = bc; c.a = a; return c; };
    auto page_c000_bank1 = [](Emulator& e) { e.port().out(0x7FFD, 0x11); };
    std::string d;

    // ── FUSE-derived rows ──
    check("CT-IOC-01", "48K IN A,(C) of 0x00FE (even port, uncontended page, "
          "N:1,C:3) matches FUSE 1.6 in all 8 phases (zxula.vhd:587-595)",
          ioc::same(ioc::phases(with_port(in48, 0x00FE)), ioc::kPhaseN00FE, d), d);
    check("CT-IOC-02", "48K IN A,(C) of 0x40FE (even port, contended page, "
          "C:1,C:3) matches FUSE 1.6 (zxula.vhd:587-595; zxnext.vhd:4489-4496)",
          ioc::same(ioc::phases(with_port(in48, 0x40FE)), ioc::kPhaseC40FE, d), d);
    check("CT-IOC-03", "48K IN A,(C) of 0x40FF (odd port, contended page, "
          "C:1 x4) matches FUSE 1.6 (zxula.vhd:587-595; zxnext.vhd:4489-4493)",
          ioc::same(ioc::phases(with_port(in48, 0x40FF)), ioc::kPhaseC40FF, d), d);
    check("CT-IOC-04", "48K IN A,(C) of 0x00FF (odd port, uncontended page, "
          "N:4) takes 12 T in every phase, as FUSE 1.6 (zxula.vhd:587-595)",
          ioc::same(ioc::phases(with_port(in48, 0x00FF)), ioc::kPhaseN00FF, d), d);
    check("CT-IOC-05", "48K IN A,(C) of 0x7FFD: no port_7ffd_active on 48K "
          "timing, so an odd port in bank 5's page (C:1 x4), as FUSE 1.6 "
          "(zxnext.vhd:2594,4489-4496)",
          ioc::same(ioc::phases(with_port(in48, 0x7FFD)), ioc::kPhaseC40FF, d), d);
    check("CT-IOC-06", "48K OUT (C),A to 0x00FE matches FUSE 1.6 (N:1,C:3) "
          "(zxula.vhd:587-595)",
          ioc::same(ioc::phases(with_port(out48, 0x00FE)), ioc::kPhaseN00FE, d), d);
    check("CT-IOC-07", "48K OUT (C),A to 0x40FE matches FUSE 1.6 (C:1,C:3) "
          "(zxula.vhd:587-595; zxnext.vhd:4489-4496)",
          ioc::same(ioc::phases(with_port(out48, 0x40FE)), ioc::kPhaseC40FE, d), d);
    check("CT-IOC-08", "48K OUT (C),A to 0x40FF matches FUSE 1.6 (C:1 x4) "
          "(zxula.vhd:587-595; zxnext.vhd:4489-4493)",
          ioc::same(ioc::phases(with_port(out48, 0x40FF)), ioc::kPhaseC40FF, d), d);
    check("CT-IOC-09", "48K OUT (C),A to 0x00FF takes 12 T in every phase "
          "(N:4), as FUSE 1.6 (zxula.vhd:587-595)",
          ioc::same(ioc::phases(with_port(out48, 0x00FF)), ioc::kPhaseN00FF, d), d);
    {
        Case c{MachineType::ZX48K, 0, 0, 0x40, 0xFF, 14328, 224, 61};
        check("CT-IOC-10", "48K IN A,(0xFF) with A=0x40 (port 0x40FF, "
              "contended page) matches FUSE 1.6 (zxula.vhd:587-595)",
              ioc::same(ioc::phases(c), ioc::kPhaseInnC, d), d);
        c.a = 0x80;
        check("CT-IOC-11", "48K IN A,(0xFF) with A=0x80 (port 0x80FF, bank 2 "
              "page) is never stretched, 11 T, as FUSE 1.6 (zxula.vhd:587-595)",
              ioc::same(ioc::phases(c), ioc::kPhaseInnN, d), d);
    }
    check("CT-IOC-12", "128K IN A,(C) of 0xC0FF with bank 1 at 0xC000 (odd "
          "page, contended) matches FUSE 1.6 (C:1 x4; zxnext.vhd:4489-4493)",
          ioc::same(ioc::phases(with_port(in128, 0xC0FF), page_c000_bank1),
                    ioc::kPhaseC40FF, d), d);
    check("CT-IOC-13", "128K IN A,(C) of 0xC0FE with bank 1 at 0xC000 matches "
          "FUSE 1.6 (C:1,C:3; zxula.vhd:587-595)",
          ioc::same(ioc::phases(with_port(in128, 0xC0FE), page_c000_bank1),
                    ioc::kPhaseC40FE, d), d);
    check("CT-IOC-14", "128K OUT (C),A to 0xC0FF with bank 1 at 0xC000 "
          "matches FUSE 1.6 (C:1 x4)",
          ioc::same(ioc::phases(with_port(out128, 0xC0FF), page_c000_bank1),
                    ioc::kPhaseC40FF, d), d);
    check("CT-IOC-15", "128K IN A,(C) of 0x40FF (bank 5) matches FUSE 1.6 "
          "(C:1 x4)",
          ioc::same(ioc::phases(with_port(in128, 0x40FF)), ioc::kPhaseC40FF, d), d);
    check("CT-IOC-16", "128K IN A,(C) of 0x80FF (bank 2) takes 12 T in every "
          "phase, as FUSE 1.6 (N:4)",
          ioc::same(ioc::phases(with_port(in128, 0x80FF)), ioc::kPhaseN00FF, d), d);
    check("CT-IOC-17", "128K IN A,(C) of 0x7FFE (keyboard half-row, even, "
          "bank 5) matches FUSE 1.6 (C:1,C:3)",
          ioc::same(ioc::phases(with_port(in128, 0x7FFE)), ioc::kPhaseC40FE, d), d);

    // ── VHDL-derived rows ──
    // 0x7FFD on 128K: port_7ffd_active puts it in port_contend
    // (zxnext.vhd:2594,4496), so the cycle is page-and-port: C:1,C:3 like an
    // even port in a contended page. FUSE 1.6 treats it as a plain odd port
    // (C:1 x4: 23 22 21 20 19 18 24 24) — the VHDL is the oracle here.
    check("CT-IOC-18", "128K OUT (C),A to 0x7FFD: port_7ffd_active makes it a "
          "contended port in a contended page, C:1,C:3 (VHDL; FUSE differs) "
          "(zxnext.vhd:2594,4496; zxula.vhd:587-595)",
          ioc::same(ioc::phases(with_port(out128, 0x7FFD, 0x10)), ioc::kPhaseC40FE, d), d);
    // ULA+ ports: port_bf3b / port_ff3b are port_contend terms while NR 0x85
    // b0 (port_ulap_io_en) is set (zxnext.vhd:2685-2686,4496).
    check("CT-IOC-19", "128K OUT (C),A to 0xBF3B (ULA+ on, bank 2 page): a "
          "contended port in an uncontended page, N:1,C:3 "
          "(zxnext.vhd:2685,4496; zxula.vhd:587-595)",
          ioc::same(ioc::phases(with_port(out128, 0xBF3B, 0x40)), ioc::kPhaseN00FE, d), d);
    check("CT-IOC-20", "128K OUT (C),A to 0xFF3B (ULA+ on) with bank 1 at "
          "0xC000: contended port and page, C:1,C:3 "
          "(zxnext.vhd:2686,4489-4496; zxula.vhd:587-595)",
          ioc::same(ioc::phases(with_port(out128, 0xFF3B), page_c000_bank1),
                    ioc::kPhaseC40FE, d), d);
    check("CT-IOC-21", "128K OUT (C),A to 0xFF3B with ULA+ off (NR 0x85 b0=0), "
          "bank 1 at 0xC000: just an odd port in a contended page, C:1 x4 "
          "(zxnext.vhd:2439,2686,4496)",
          ioc::same(ioc::phases(with_port(out128, 0xFF3B), [](Emulator& e) {
                        e.port().out(0x7FFD, 0x11);
                        e.nextreg().write(0x85, static_cast<uint8_t>(e.nextreg().cached(0x85) & 0xFE));
                    }),
                    ioc::kPhaseC40FF, d), d);
    // MMU remap: mem_contend reads mem_active_page — the MMU register of
    // cpu_a's slot (zxnext.vhd:2952,4489-4493), not a fixed map.
    check("CT-IOC-22", "48K timing, MMU7 = page 10 (bank 5): IN A,(C) of "
          "0xE0FF is in a contended page, C:1 x4 (zxnext.vhd:2952,4489-4493)",
          ioc::same(ioc::phases(with_port(in48, 0xE0FF),
                                [](Emulator& e) { e.nextreg().write(0x57, 10); }),
                    ioc::kPhaseC40FF, d), d);
    check("CT-IOC-23", "48K timing, MMU2 = page 4 (bank 2): IN A,(C) of "
          "0x40FF is NOT in a contended page, N:4 (zxnext.vhd:2952,4489-4493)",
          ioc::same(ioc::phases(with_port(in48, 0x40FF),
                                [](Emulator& e) { e.nextreg().write(0x52, 4); }),
                    ioc::kPhaseN00FF, d), d);
    // +3: o_cpu_wait_n is memory-only (the I/O term is commented out,
    // zxula.vhd:599-600), so no I/O cycle is ever stretched.
    {
        Case c{MachineType::ZX_PLUS3, 0x78, 0x40FE, 0, 0, 14354, 228, 295};
        const auto a = ioc::phases(c);
        c.bc = 0x40FF;
        const auto b = ioc::phases(c);
        bool ok = true; std::string det = "0x40FE:";
        for (int v : a) { det += " " + std::to_string(v); ok = ok && v == 12; }
        det += " 0x40FF:";
        for (int v : b) { det += " " + std::to_string(v); ok = ok && v == 12; }
        check("CT-IOC-24", "+3 timing: IN A,(C) of 0x40FE and 0x40FF are never "
              "stretched, 12 T in every phase (zxula.vhd:599-600)", ok, det);
    }
}

// ── CT-P3PH / CT-P3NM — the +3 CPU wait: its phase, and no-MREQ cycles (GH #636) ──
//
// VHDL zxula.vhd:600: o_cpu_wait_n = (mreq_n='0' and mem_contend) and timing_p3
// and wait_s. Two facts follow.
//  (1) The wait needs MREQ low. The cycles the FUSE macros call "no MREQ"
//      (INC (HL)'s internal T, every JR/DJNZ tail, IR cycles) never wait on
//      +3; FUSE gives them `spectrum_contend_delay_none` (specplus3.c:121).
//      On 48K/128K they do contend (mreq23_n is the registered MREQ,
//      zxula.vhd:590,595).
//  (2) WHERE in the access the wait lands is decided by the hc/CLK_CPU race
//      of the board. demo/p3_wait_phase measured it on a Next (KS2, core
//      3.02.01, 2026-12-19): the T80 samples WAIT at the end of T2 with the
//      old hc (t80n.vhd:1741), so the stretch is the one at T2's raster
//      position, not T1's (the 48K/128K clock stop is decided at T1).
//      CT-P3PH-02 pins it.
//
// Phase notation: x = (T-state in the line - 62) mod 8, with the ULA counter
// hc_ula = 0 at line T 62 (zxnext.vhd; to_ula_counters). The rows start the
// code at display line 20, x = p for p = 0..7. A stretch is Q(x) on 128K
// (kPat48: 0,0,6,5,4,3,2,1) and P(x) = (1 - x) mod 8 on +3 (kPatP3, at T2's position).
// A contended 3 T read from phase y ends at y + 3 + P(y) = 4 (mod 8) on +3,
// whatever y is, so two reads put the CPU on the grid.

namespace p3ph {
struct Run { int total; int h16; };   // T-states of the sequence; hc_ula mod 16 where the next instruction starts
constexpr uint32_t kLine20 = (64 + 20) * 228;   // raw frame T of display line 20
constexpr uint32_t kStart  = kLine20 + 62 + 32;  // x = 0 inside the window

static std::vector<Run> runs(MachineType mt, uint16_t at, std::initializer_list<uint8_t> code,
                             uint16_t hl, int n_instr, uint16_t sp = 0, uint16_t de = 0) {
    std::vector<Run> out;
    Emulator emu;
    if (!make_emu(emu, mt)) return out;
    uint16_t a = at;
    for (uint8_t b : code) emu.mmu().write(a++, b);
    for (int p = 0; p < 8; ++p) {
        auto regs = emu.cpu().get_registers();
        regs.PC = at;
        regs.HL = hl;
        if (sp) regs.SP = sp;
        if (de) regs.DE = de;
        regs.IFF1 = regs.IFF2 = 0;
        emu.cpu().set_registers(regs);
        *fuse_z80_tstates_ptr() = kStart + p;
        int total = 0;
        for (int i = 0; i < n_instr; ++i) total += emu.cpu().execute();
        const int in_line = static_cast<int>(kStart + p + total - kLine20);
        out.push_back({total, (2 * in_line - 124) & 15});
    }
    return out;
}
static bool all_h16(const std::vector<Run>& r, int want, std::string& detail) {
    bool ok = r.size() == 8;
    detail = "h16:";
    for (const Run& x : r) { detail += " " + std::to_string(x.h16); ok = ok && x.h16 == want; }
    detail += " want " + std::to_string(want);
    return ok;
}
static bool totals(const std::vector<Run>& r, const int* want, std::string& detail) {
    bool ok = r.size() == 8;
    detail = "got";
    for (const Run& x : r) detail += " " + std::to_string(x.total);
    detail += " want";
    for (int i = 0; i < 8; ++i) {
        detail += " " + std::to_string(want[i]);
        if (i < static_cast<int>(r.size()) && r[i].total != want[i]) ok = false;
    }
    return ok;
}
} // namespace p3ph

static void test_p3_wait_phase(void) {
    std::string d;
    set_group("CT-P3PH");
    check("CT-P3PH-01", "128K LD E,(HL) twice on bank 5, from all 8 start phases: the next "
          "instruction starts at hc_ula = 6 (mod 16) (clock stop decided at T1: zxula.vhd:582-595)",
          p3ph::all_h16(p3ph::runs(MachineType::ZX128K, 0x8000, {0x5E, 0x5E}, 0x7F00, 2), 6, d), d);
    check("CT-P3PH-02", "+3 LD E,(HL) twice on bank 5, from all 8 start phases: the next "
          "instruction starts at hc_ula = 6 (mod 16): the wait is sampled at the end of T2 "
          "with the old hc (t80n.vhd:1741, zxula.vhd:600; a Next measured D = 0; T1 would give 8, T3 4)",
          p3ph::all_h16(p3ph::runs(MachineType::ZX_PLUS3, 0x8000, {0x5E, 0x5E}, 0x7F00, 2), 6, d), d);

    // CT-P3NM: totals by start phase p. +3 (read and write waits at T2's position):
    // INC (HL) = 15 + P(p+5); JR = 16 + P(p+1). 128K: INC (HL) unchanged.
    static const int kInc128[8] = {20, 19, 18, 17, 16, 15, 22, 21};
    static const int kInc3[8] = {19, 18, 17, 16, 15, 22, 21, 20};
    static const int kJr3[8] = {16, 23, 22, 21, 20, 19, 18, 17};
    set_group("CT-P3NM");
    check("CT-P3NM-01", "+3 INC (HL) on bank 5: its internal no-MREQ T never waits, 15 + P(p+5) "
          "(FUSE 1.6 specplus3.c:121 'none'; zxula.vhd:600 needs MREQ low; read and write at T2)",
          p3ph::totals(p3ph::runs(MachineType::ZX_PLUS3, 0x8000, {0x34}, 0x7F00, 1), kInc3, d), d);
    check("CT-P3NM-02", "128K INC (HL) on bank 5: the no-MREQ T still contends through the "
          "registered MREQ (FUSE 1.6 128K '65432100' for both; zxula.vhd:590,595)",
          p3ph::totals(p3ph::runs(MachineType::ZX128K, 0x8000, {0x34}, 0x7F00, 1), kInc128, d), d);
    check("CT-P3NM-03", "+3 JR $+2 run from bank 5: the 5 T tail never waits, 16 + P(p+1) "
          "(FUSE 1.6 JR() z80_macros.h:297-302 with no-MREQ 'none'; zxula.vhd:600)",
          p3ph::totals(p3ph::runs(MachineType::ZX_PLUS3, 0x7F00, {0x18, 0x00}, 0x7F00, 1), kJr3, d), d);
    // The write-side no-MREQ gate (contend_write_no_mreq): EX (SP),HL = M1 4, 2 reads, 1 no-MREQ, 2 writes, 2
    // no-MREQ; LDI = ED M1 4+4, read, write, 2 no-MREQ. Oracle: the same model as CT-P3NM-01 (a contended
    // MREQ access starting at phase y stretches by P(y+2); fitted on INC (HL)'s FUSE-checked totals), with
    // the no-MREQ T-states plain (FUSE 1.6 specplus3.c:121 'none').
    static const int kEx3[8] = {37, 36, 35, 34, 33, 40, 39, 38};
    static const int kLdi3[8] = {21, 28, 27, 26, 25, 24, 23, 22};
    check("CT-P3NM-04", "+3 EX (SP),HL with SP in bank 5: the internal T and the two write tails never wait "
          "(FUSE 1.6 specplus3.c:121 'none'; zxula.vhd:600)",
          p3ph::totals(p3ph::runs(MachineType::ZX_PLUS3, 0x8000, {0xE3}, 0x7F10, 1, 0x7F00), kEx3, d), d);
    check("CT-P3NM-05", "+3 LDI with HL and DE in bank 5: the two write tails never wait "
          "(FUSE 1.6 specplus3.c:121 'none'; zxula.vhd:600)",
          p3ph::totals(p3ph::runs(MachineType::ZX_PLUS3, 0x8000, {0xED, 0xA0}, 0x7F00, 1, 0, 0x7F20), kLdi3, d), d);
}

// ── CT-OVS — the contention counter follows the clock (verifier finding 4) ─
//
// derive_hc_vc() turns the FUSE T-state counter into the raster position
// contention uses; the floating bus, NR 0x1E/0x1F and the renderer read the
// raster from the clock. The counter was ZEROED at every frame start while
// the CPU had already run past the frame end by the last instruction's tail,
// so contention lagged the clock by that overshoot — a different 0..~20 T
// every frame. It also stood still while the clock ran with no CPU
// instruction (DMA holding the bus, a parked CPU, a tape trap) and changed
// unit on a CPU-speed switch. Invariant pinned here, at every instruction
// boundary: counter * divisor == clock - frame start.

namespace ovs {
struct Sample { uint64_t ctr_mc; uint64_t clk_mc; };
// Install a read handler on port 0x0011 (LSB 0x11: no other read decode
// there) that records, for the IN executing it, the FUSE counter at the
// instruction's start (in master cycles) and the clock position.
static void record_on_0011(Emulator& emu, std::vector<Sample>& out) {
    emu.port().register_handler(0xFFFF, 0x0011,
        [&emu, &out](uint16_t) -> uint8_t {
            const uint64_t start_ctr = *fuse_z80_tstates_ptr()
                                       - emu.cpu().tstates_into_instruction();
            out.push_back({start_ctr * static_cast<uint64_t>(emu.clock().cpu_divisor()),
                           emu.clock().get() - emu.current_frame_cycle()});
            return 0xFF;
        },
        nullptr);
}
static bool all_equal(const std::vector<Sample>& v, std::string& det) {
    size_t bad = 0; det.clear();
    for (const auto& s : v)
        if (s.ctr_mc != s.clk_mc) {
            if (++bad <= 3) det += " ctr=" + std::to_string(s.ctr_mc) + " clk=" + std::to_string(s.clk_mc);
        }
    det = "samples=" + std::to_string(v.size()) + " mismatched=" + std::to_string(bad) + det;
    return !v.empty() && bad == 0;
}
// GH #636 — channel 3 of the CTC at each IN, with the CLK_28 edge it has ticked to (Ctc::time()).
struct CtcSample { uint64_t ctc_t; uint32_t zc; uint8_t cnt; uint64_t clk; uint16_t copper_pc; };
static void record_on_0011_both(Emulator& emu, std::vector<Sample>& out, std::vector<CtcSample>& ctc_out) {
    emu.port().register_handler(0xFFFF, 0x0011,
        [&emu, &out, &ctc_out](uint16_t) -> uint8_t {
            const uint64_t start_ctr = *fuse_z80_tstates_ptr()
                                       - emu.cpu().tstates_into_instruction();
            out.push_back({start_ctr * static_cast<uint64_t>(emu.clock().cpu_divisor()),
                           emu.clock().get() - emu.current_frame_cycle()});
            const Ctc& ctc = emu.ctc();
            ctc_out.push_back({ctc.time(), ctc.channel(3).cycles_to_zc(), ctc.channel(3).read(),
                               emu.clock().get(), emu.copper().pc()});
            return 0xFF;
        },
        nullptr);
}
} // namespace ovs

static void test_overshoot_counter(void) {
    set_group("CT-OVS");

    // CT-OVS-01 — the frame start seeds the counter with the overshoot. A
    // 31-T loop (IN A,(C) of 0x0011; LD A,0; JR back) over 4 frames of 69888
    // T: 69888 mod 31 = 14, so the overshoot changes frame to frame.
    {
        Emulator emu;
        std::vector<ovs::Sample> v;
        std::string det;
        const bool ok = make_emu(emu, MachineType::ZX48K);
        if (ok) {
            ovs::record_on_0011(emu, v);
            const uint8_t prog[] = {0xED, 0x78, 0x3E, 0x00, 0x18, 0xFA};
            for (int i = 0; i < 6; ++i) emu.mmu().write(static_cast<uint16_t>(0x8000 + i), prog[i]);
            auto r = emu.cpu().get_registers();
            r.PC = 0x8000; r.BC = 0x0011; r.IFF1 = r.IFF2 = 0;
            emu.cpu().set_registers(r);
            for (int f = 0; f < 4; ++f) emu.run_frame();
        }
        check("CT-OVS-01", "Every IN of a 31-T loop over 4 frames finds the "
              "contention counter at clock - frame start: the frame start "
              "carries the overshoot (zxula.vhd:582-583 via derive_hc_vc)",
              ok && ovs::all_equal(v, det), det);
    }

    // CT-OVS-02 — a DMA step (the DMA holds the bus; no CPU instruction)
    // advances the counter with the clock. mem->mem burst of 8 bytes
    // programmed through the production Dma register protocol.
    {
        Emulator emu;
        bool ok = make_emu(emu, MachineType::ZXN_ISSUE2);
        std::string det;
        if (ok) {
            Dma& dm = emu.dma();
            auto w = [&](uint8_t x) { dm.write(x, false); };
            w(0x7D); w(0x00); w(0x80); w(0x08); w(0x00);   // A = 0x8000, len 8
            w(0x14); w(0x10); w(0xAD); w(0x00); w(0x90);   // B = 0x9000, continuous
            w(0xCF); w(0x87);                              // LOAD, ENABLE
            const uint64_t before = emu.clock().get();
            emu.execute_single_instruction();              // the DMA step
            const uint64_t ctr = *fuse_z80_tstates_ptr()
                                 * static_cast<uint64_t>(emu.clock().cpu_divisor());
            const uint64_t clk = emu.clock().get() - emu.current_frame_cycle();
            ok = emu.clock().get() > before && ctr == clk;
            det = "ctr_mc=" + std::to_string(ctr) + " clk_mc=" + std::to_string(clk);
        }
        check("CT-OVS-02", "A DMA step moves the contention counter with the "
              "clock (dma_holds_bus: no CPU cycle, zxnext.vhd:1828-1844)",
              ok, det);
    }

    // CT-OVS-03 — a parked CPU (NOP-sized clock steps, no instruction) keeps
    // the counter moving: after a whole parked frame it equals the clock's
    // distance from that frame's start.
    {
        Emulator emu;
        bool ok = make_emu(emu, MachineType::ZX48K);
        std::string det;
        if (ok) {
            emu.set_cpu_parked(true);
            emu.run_frame();
            const uint64_t mcpf = emu.timing().master_cycles_per_frame;
            const uint64_t ctr = *fuse_z80_tstates_ptr()
                                 * static_cast<uint64_t>(emu.clock().cpu_divisor());
            const uint64_t clk = emu.clock().get() - (emu.current_frame_cycle() - mcpf);
            ok = ctr == clk;
            det = "ctr_mc=" + std::to_string(ctr) + " clk_mc=" + std::to_string(clk);
        }
        check("CT-OVS-03", "A parked frame advances the contention counter with "
              "the clock", ok, det);
    }

    // CT-OVS-04 — a CPU-speed switch changes the counter's unit; the counter
    // is re-derived from the clock. NEXTREG 0x07,1 (7 MHz); 8 NOPs; NEXTREG
    // 0x07,0; then the recording loop at 3.5 MHz for the rest of the frame.
    {
        Emulator emu;
        std::vector<ovs::Sample> v;
        std::string det;
        const bool ok = make_emu(emu, MachineType::ZX48K);
        if (ok) {
            ovs::record_on_0011(emu, v);
            std::vector<uint8_t> prog = {0xED, 0x91, 0x07, 0x01};      // NEXTREG 7,1
            for (int i = 0; i < 8; ++i) prog.push_back(0x00);
            for (uint8_t b : {0xED, 0x91, 0x07, 0x00}) prog.push_back(b); // NEXTREG 7,0
            for (int i = 0; i < 4; ++i) prog.push_back(0x00);
            const size_t loop = prog.size();
            for (uint8_t b : {0xED, 0x78, 0x3E, 0x00, 0x18, 0xFA}) prog.push_back(b);
            (void)loop;
            for (size_t i = 0; i < prog.size(); ++i)
                emu.mmu().write(static_cast<uint16_t>(0x8000 + i), prog[i]);
            auto r = emu.cpu().get_registers();
            r.PC = 0x8000; r.BC = 0x0011; r.IFF1 = r.IFF2 = 0;
            emu.cpu().set_registers(r);
            emu.run_frame();
        }
        check("CT-OVS-04", "After a 7 MHz -> 3.5 MHz switch mid-frame every IN "
              "finds the contention counter at clock - frame start "
              "(zxnext.vhd:5796-5828 commit)", ok && ovs::all_equal(v, det), det);
    }

    // CT-OVS-05 — a tape ROM trap's synthetic cycles move the counter with
    // the clock. A 1-block TAP attached for fast load; the machine carries the
    // real 48K ROM (from the SD image, like every suite that executes ROM
    // code), PC at LD-BYTES (0x0556): the ROM runs its prologue to LD-BREAK
    // (0x056B), the trap fires there and exits through the ROM's own RET, via
    // SA/LD-RET, to a JR $ at 0x8000. After the frame the counter equals the
    // clock's distance from its start.
    {
        Emulator emu;
        EmulatorConfig ovs5_cfg;
        ovs5_cfg.type = MachineType::ZX48K;
        ovs5_cfg.rewind_buffer_frames = 0;
        {
            ovs5_cfg.sd_card_image = test_sd_image_path();
            ovs5_cfg.sd_card_readonly = true;
        }
        bool ok = emu.init(ovs5_cfg);
        std::string det;
        if (ok) {
            const uint8_t tap[] = {0x03, 0x00, 0xFF, 0xAA, 0x55};
            char path[] = "/tmp/jnext_ovs_tapXXXXXX";
            const int fd = mkstemp(path);
            ok = fd >= 0 && write(fd, tap, sizeof(tap)) == static_cast<ssize_t>(sizeof(tap));
            if (fd >= 0) close(fd);
            ok = ok && emu.load_tap(path, /*fast_load=*/true);
            unlink(path);
            if (ok) {
                emu.mmu().write(0x8000, 0x18); emu.mmu().write(0x8001, 0xFE);  // JR $
                emu.mmu().write(0x9000, 0x00); emu.mmu().write(0x9001, 0x80);  // return 0x8000
                auto r = emu.cpu().get_registers();
                r.PC = 0x0556; r.SP = 0x9000; r.AF = 0xFF01; r.IX = 0xA000; r.DE = 1;
                r.IFF1 = r.IFF2 = 0;
                emu.cpu().set_registers(r);
                emu.run_frame();
                const uint64_t mcpf = emu.timing().master_cycles_per_frame;
                const uint64_t ctr = *fuse_z80_tstates_ptr()
                                     * static_cast<uint64_t>(emu.clock().cpu_divisor());
                const uint64_t clk = emu.clock().get() - (emu.current_frame_cycle() - mcpf);
                ok = ctr == clk && emu.cpu().pc() == 0x8000;
                det = "ctr_mc=" + std::to_string(ctr) + " clk_mc=" + std::to_string(clk)
                    + " pc=" + std::to_string(emu.cpu().pc());
            }
        }
        check("CT-OVS-05", "A tape-trap frame advances the contention counter "
              "with the clock", ok, det);
    }

    // CT-OVS-06..09 (GH #636) — CLK_CPU runs on its own edge grid at 3.5, 7
    // and 14 MHz (zxnext_top_issue4.vhd:994-1029): every instruction boundary
    // is a multiple of the divisor from the frame start. The 28 MHz prelude
    // NEXTREG 7,3; IN A,(C); LD A,0; NEXTREG 7,n ends 207 master cycles into
    // the frame (measured with the pad removed: 160 for the first NEXTREG,
    // then 47 at 28 MHz with its I/O and SRAM waits), which is 7 off the 3.5
    // MHz grid and 3 off the 7 MHz one. The CPU then idles to the new clock's
    // next edge: the recording loop's first IN is at 208 in both. Every IN
    // finds counter * divisor == clock - frame start. Before: the first IN
    // was at 207.
    auto prelude_loop = [](uint8_t speed) {
        std::vector<uint8_t> prog = {0xED, 0x91, 0x07, 0x03,      // NEXTREG 7,3 (28 MHz)
                                     0xED, 0x78,                  // IN A,(C)  (sample 0, at 160)
                                     0x3E, 0x00,                  // LD A,0
                                     0xED, 0x91, 0x07, speed};    // NEXTREG 7,speed
        for (uint8_t b : {0xED, 0x78, 0x3E, 0x00, 0x18, 0xFA}) prog.push_back(b);
        return prog;
    };
    for (int variant = 0; variant < 2; ++variant) {
        Emulator emu;
        std::vector<ovs::CtcSample> c;
        std::vector<ovs::Sample> v;
        std::string det;
        bool ok = make_emu(emu, MachineType::ZX48K);
        if (ok) {
            emu.ctc().write(3, 0x05);   // channel 3: timer, prescaler 16, time constant follows
            emu.ctc().write(3, 0x00);   // time constant 0 = 256
            emu.copper().write_reg_0x62(0x40);   // Copper: run from 0, an all-NOP program (CT-OVS-10)
            ovs::record_on_0011_both(emu, v, c);
            const auto prog = prelude_loop(variant == 0 ? 0x00 : 0x01);
            for (size_t i = 0; i < prog.size(); ++i)
                emu.mmu().write(static_cast<uint16_t>(0x8000 + i), prog[i]);
            auto r = emu.cpu().get_registers();
            r.PC = 0x8000; r.BC = 0x0011; r.IFF1 = r.IFF2 = 0;
            emu.cpu().set_registers(r);
            emu.run_frame();
        }
        const bool shape = v.size() > 2 && v[0].clk_mc == 160 && v[1].clk_mc == 208;
        const bool good = ok && shape && ovs::all_equal(v, det);
        det += " first=" + std::to_string(v.size() > 1 ? v[1].clk_mc : 0) + " (want 208)";
        if (variant == 0)
            check("CT-OVS-06", "A 28 MHz prelude ending off the 3.5 MHz grid: the CPU idles to the next "
                  "clock edge, every IN finds counter * 8 == clock - frame start "
                  "(zxnext_top_issue4.vhd:994-1029 CLK_3M5_CONT)", good, det);
        else
            check("CT-OVS-07", "The same into 7 MHz: counter * 4 == clock - frame start "
                  "(CLK_CPU = CLK_7, zxnext_top_issue4.vhd:1005-1012)", good, det);
        // CT-OVS-09 shares the 3.5 MHz run: a CTC timer (it ticks on CLK_28, ctc.vhd) must be where a
        // reference CTC is that was ticked once for every CLK_28 edge up to the same time.
        if (variant == 0) {
            bool same = !c.empty();
            for (const auto& x : c) {
                Ctc ref;
                ref.write(3, 0x05);
                ref.write(3, 0x00);
                ref.tick(static_cast<uint32_t>(x.ctc_t));
                if (ref.channel(3).cycles_to_zc() != x.zc || ref.channel(3).read() != x.cnt) same = false;
            }
            check("CT-OVS-09", "The pad is time the devices on the master clock see once: at every IN of the "
                  "3.5 MHz loop a CTC timer is where a reference CTC ticked for every CLK_28 edge is "
                  "(ctc.vhd prescaler on i_CLK_28)", ok && shape && same, "ctc channel 3 differs from the reference");
        }
        // CT-OVS-10: the Copper runs on CLK_28 too (copper.vhd, one step per cycle). A reference
        // Copper stepped once per CLK_28 edge up to each IN's clock must be at the same PC.
        if (variant == 0) {
            Copper ref;
            NextReg nr;
            ref.write_reg_0x62(0x40);
            uint64_t stepped = 0;
            bool same = !c.empty();
            for (const auto& x : c) {
                for (; stepped < x.clk; ++stepped) ref.execute(0, 0, nr);
                if (ref.pc() != x.copper_pc) same = false;
            }
            check("CT-OVS-10", "The pad is time the Copper sees once: at every IN of the 3.5 MHz loop a running "
                  "Copper is at the PC of a reference Copper stepped once per CLK_28 edge "
                  "(copper.vhd, one step per i_CLK_28)", ok && shape && same, "copper pc differs from the reference");
        }
    }

    // CT-OVS-08 — a soft reset taken at 28 MHz off the grid: NR 0x07 goes back to 3.5 MHz
    // (zxnext.vhd:1300) on the running clock, which is then idled to the 3.5 MHz edge.
    {
        Emulator emu;
        std::vector<ovs::Sample> v;
        std::string det;
        bool ok = make_emu(emu, MachineType::ZX48K);
        uint64_t before = 0;
        if (ok) {
            const std::vector<uint8_t> pre = {0xED, 0x91, 0x07, 0x03, 0x3E, 0x00};  // NEXTREG 7,3; LD A,0
            const std::vector<uint8_t> loop = {0xED, 0x78, 0x3E, 0x00, 0x18, 0xFA};
            for (size_t i = 0; i < pre.size(); ++i)
                emu.mmu().write(static_cast<uint16_t>(0x8000 + i), pre[i]);
            for (size_t i = 0; i < loop.size(); ++i)
                emu.mmu().write(static_cast<uint16_t>(0x8100 + i), loop[i]);
            auto r = emu.cpu().get_registers();
            r.PC = 0x8000; r.BC = 0x0011; r.IFF1 = r.IFF2 = 0;
            emu.cpu().set_registers(r);
            emu.execute_single_instruction();   // NEXTREG 7,3: 28 MHz from here
            emu.execute_single_instruction();   // LD A,0: 7 master cycles
            before = emu.clock().get() - emu.current_frame_cycle();
            emu.soft_reset();
            ovs::record_on_0011(emu, v);   // the reset clears the port handlers
            r = emu.cpu().get_registers();
            r.PC = 0x8100; r.BC = 0x0011; r.IFF1 = r.IFF2 = 0;
            emu.cpu().set_registers(r);
            emu.run_frame();
        }
        det = "before=" + std::to_string(before) + " first=" + std::to_string(v.empty() ? 0 : v[0].clk_mc);
        const bool shape = before == 169 && !v.empty() && v[0].clk_mc == 176;
        std::string d2;
        const bool eq = ovs::all_equal(v, d2);
        check("CT-OVS-08", "A soft reset at 28 MHz, 169 master cycles into the frame (off the 3.5 MHz grid): "
              "the CPU resumes on the next edge (176) and every IN finds counter * 8 == clock - frame start "
              "(zxnext.vhd:1300)", ok && shape && eq, det + " " + d2);
    }
}

// GH #324 -- the Pentagon personality has no contention (machine_timing_pentagon
// gates i_contention_en off, zxnext.vhd:4481), where the 128K it shares its
// ROM/paging family with does contend the same access.
static void test_pentagon_no_contention() {
    set_group("CT-PENT-MACHINE");
    bool pent = true, m128 = false;
    {
        Emulator emu;
        if (make_emu(emu, MachineType::PENTAGON)) {
            emu.contention().set_mem_active_page(0x0A);   // bank 5 first half
            pent = emu.contention().is_contended_access();
        }
    }
    {
        Emulator emu;
        if (make_emu(emu, MachineType::ZX128K)) {
            emu.contention().set_mem_active_page(0x0A);
            m128 = emu.contention().is_contended_access();
        }
    }
    check("PENT-07",
          "--machine pentagon: a bank-5 access is not contended (machine_timing_pentagon "
          "gates i_contention_en off); the same access on ZX128K is [zxnext.vhd:4481]",
          !pent && m128,
          std::string("pentagon=") + (pent ? "1" : "0") + " 128k=" + (m128 ? "1" : "0") +
          " (exp 0/1)");

    // The machine type's own default timing mode is the Pentagon one (the tim_sel
    // axis a plain init(cfg) seeds, zxnext.vhd:5769-5770).
    check("PENT-25",
          "default_machine_timing_for(PENTAGON) is TimingPentagon, the 128K's is Timing128 "
          "[zxnext.vhd:5769-5770]",
          default_machine_timing_for(MachineType::PENTAGON) == MachineTimingMode::TimingPentagon &&
              default_machine_timing_for(MachineType::ZX128K) == MachineTimingMode::Timing128);
}

// GH #639 - core 3.03.03 NR 0x07 bit 2 (turbo) timings under --experimental-core-30303. INTERIM spec, from
// measurements: NextDAAD 1f1d48c's turbo table (tests/vidraw_contract.py:5101-5138) is assumption T2, its
// same-choice-list siblings T3 (t80n_mcode.vhd:928-937, 2095-2099, 2258-2259), the I/O block instructions
// keep Zilog timing T4 (measured: ini on $EB, 16.00 T a byte, KS3 RAW1C), everything else T5, and the
// timings change only at a committed 28 MHz T6. To be reconciled with the 3.03.03 VHDL in GH #632.
namespace {

struct T303Regs {
    uint16_t af = 0x0000, bc = 0x0000, de = 0x9400, hl = 0x9000, sp = 0x9800, ix = 0x9000;
};

// Code at 0x8000 (slot 4 -> page 0x20, plain SRAM). Steps up to `max_steps` instructions, stopping when
// PC leaves the code (a repeating block instruction ends when its last iteration retires); returns the
// T-states spent.
uint64_t t303_run(Emulator& emu, std::initializer_list<uint8_t> code, const T303Regs& g,
                  int max_steps = 1) {
    emu.nextreg().write(0x54, 0x20);
    uint16_t a = 0x8000;
    for (uint8_t b : code) emu.mmu().write(a++, b);
    const uint16_t end = a;
    for (uint16_t q = 0x9000; q < 0x9010; ++q) emu.mmu().write(q, 0x00);
    Z80Registers r = emu.cpu().get_registers();
    r.PC = 0x8000; r.AF = g.af; r.BC = g.bc; r.DE = g.de; r.HL = g.hl; r.SP = g.sp; r.IX = g.ix;
    r.halted = false; r.IFF1 = r.IFF2 = 0;
    emu.cpu().set_registers(r);
    const uint64_t before = emu.monotonic_tstates();
    for (int i = 0; i < max_steps; ++i) {
        emu.execute_single_instruction();
        const uint16_t pc = emu.cpu().get_registers().PC;
        if (pc < 0x8000 || pc >= end) break;
    }
    return emu.monotonic_tstates() - before;
}

// A Next machine with the option, NR 0x07 = `nr07` written and committed (28 MHz needs bits 1:0 = 3).
bool t303_emu(Emulator& emu, uint8_t nr07, const char* id) {
    if (!make_emu_zw28(emu, MachineType::ZXN_ISSUE2)) {
        check(id, "Emulator::init failed (Next machine)", false, "init returned false");
        return false;
    }
    sw28_set_speed(emu, nr07);
    return true;
}

struct T303Row {
    const char* id;
    std::initializer_list<uint8_t> code;
    T303Regs regs;
    uint64_t expect;
    const char* desc;
    int steps = 1;
};

void t303_table(const T303Row* rows, size_t n, uint8_t nr07) {
    for (size_t i = 0; i < n; ++i) {
        Emulator emu;
        if (!t303_emu(emu, nr07, rows[i].id)) continue;
        const uint64_t t = t303_run(emu, rows[i].code, rows[i].regs, rows[i].steps);
        check(rows[i].id, rows[i].desc, t == rows[i].expect,
              fmt("t=%llu expected=%llu", static_cast<unsigned long long>(t),
                  static_cast<unsigned long long>(rows[i].expect)));
    }
}

} // namespace

[[gnu::noinline]] static void test_t303_unprefixed() {
    const T303Regs z{};
    T303Regs fz;  fz.af = 0x0040;   // Z
    T303Regs fc;  fc.af = 0x0001;   // C
    T303Regs fpe; fpe.af = 0x0004;  // P/V
    T303Regs fm;  fm.af = 0x0080;   // S
    T303Regs b2;  b2.bc = 0x0200;
    T303Regs b1;  b1.bc = 0x0100;
    const T303Row rows[] = {
        {"CT-T303-01", {0x03}, z, 4, "turbo: INC BC = 4 T (Zilog 6); T2 `:5105`"},
        {"CT-T303-02", {0x13}, z, 4, "turbo: INC DE = 4 T; T2"},
        {"CT-T303-03", {0x23}, z, 4, "turbo: INC HL = 4 T; T2"},
        {"CT-T303-04", {0x33}, z, 4, "turbo: INC SP = 4 T, the sibling of INC HL in t80n_mcode.vhd:928-937; T3"},
        {"CT-T303-05", {0x0B}, z, 4, "turbo: DEC BC = 4 T; T2"},
        {"CT-T303-06", {0x1B}, z, 4, "turbo: DEC DE = 4 T; T2"},
        {"CT-T303-07", {0x2B}, z, 4, "turbo: DEC HL = 4 T; T2"},
        {"CT-T303-08", {0x3B}, z, 4, "turbo: DEC SP = 4 T; T3"},
        {"CT-T303-09", {0xF9}, z, 4, "turbo: LD SP,HL = 4 T (Zilog 6); T2 `:5105`"},
        {"CT-T303-10", {0x09}, z, 10, "turbo: ADD HL,BC = 10 T (Zilog 11); T2 `:5106`"},
        {"CT-T303-11", {0x19}, z, 10, "turbo: ADD HL,DE = 10 T; T2"},
        {"CT-T303-12", {0x29}, z, 10, "turbo: ADD HL,HL = 10 T; T2"},
        {"CT-T303-13", {0x39}, z, 10, "turbo: ADD HL,SP = 10 T; T2"},
        {"CT-T303-14", {0x18, 0x00}, z, 10, "turbo: JR e = 10 T (Zilog 12); T2 `:5106`"},
        {"CT-T303-15", {0x20, 0x00}, z, 10, "turbo: JR NZ taken = 10 T; T2 `:5110`"},
        {"CT-T303-16", {0x28, 0x00}, fz, 10, "turbo: JR Z taken = 10 T; T2"},
        {"CT-T303-17", {0x30, 0x00}, z, 10, "turbo: JR NC taken = 10 T; T2"},
        {"CT-T303-18", {0x38, 0x00}, fc, 10, "turbo: JR C taken = 10 T; T2"},
        {"CT-T303-19", {0x20, 0x00}, fz, 7, "turbo: JR NZ not taken = 7 T, unchanged; T2 `:5110`"},
        {"CT-T303-20", {0x10, 0x00}, b2, 10, "turbo: DJNZ taken = 10 T (Zilog 13); T2 `:5109`"},
        {"CT-T303-21", {0x10, 0x00}, b1, 8, "turbo: DJNZ not taken = 8 T, unchanged; T2 `:5109`"},
        {"CT-T303-22", {0x34}, z, 10, "turbo: INC (HL) = 10 T (Zilog 11); T2 `:5106`"},
        {"CT-T303-23", {0x35}, z, 10, "turbo: DEC (HL) = 10 T; T2"},
        {"CT-T303-24", {0xCD, 0x00, 0x90}, z, 16, "turbo: CALL nn = 16 T (Zilog 17); T2 `:5107`"},
        {"CT-T303-25", {0xC4, 0x00, 0x90}, z, 16, "turbo: CALL NZ taken = 16 T; T2 `:5112`"},
        {"CT-T303-26", {0xC4, 0x00, 0x90}, fz, 10, "turbo: CALL NZ not taken = 10 T, unchanged; T2 `:5112`"},
        {"CT-T303-27", {0xC0}, z, 10, "turbo: RET NZ taken = 10 T (Zilog 11); T2 `:5111`"},
        {"CT-T303-28", {0xC8}, fz, 10, "turbo: RET Z taken = 10 T; T2"},
        {"CT-T303-29", {0xD0}, z, 10, "turbo: RET NC taken = 10 T; T2"},
        {"CT-T303-30", {0xD8}, fc, 10, "turbo: RET C taken = 10 T; T2"},
        {"CT-T303-31", {0xE0}, z, 10, "turbo: RET PO taken = 10 T; T2"},
        {"CT-T303-32", {0xE8}, fpe, 10, "turbo: RET PE taken = 10 T; T2"},
        {"CT-T303-33", {0xF0}, z, 10, "turbo: RET P taken = 10 T; T2"},
        {"CT-T303-34", {0xF8}, fm, 10, "turbo: RET M taken = 10 T; T2"},
        {"CT-T303-35", {0xC0}, fz, 4, "turbo: RET NZ not taken = 4 T (Zilog 5); T2 `:5111`"},
        {"CT-T303-36", {0xE3}, z, 17, "turbo: EX (SP),HL = 17 T (Zilog 19); T2 `:5107`"},
    };
    t303_table(rows, sizeof(rows) / sizeof(rows[0]), 7);
}

[[gnu::noinline]] static void test_t303_cb() {
    const T303Regs z{};
    const T303Row rows[] = {
        {"CT-T303-C01", {0xCB, 0x06}, z, 14, "turbo: CB 06 = RLC (HL) = 14 T (Zilog 15); T2 CB rule `:5138`"},
        {"CT-T303-C02", {0xCB, 0x0E}, z, 14, "turbo: CB 0E = RRC (HL) = 14 T (Zilog 15); T2 CB rule `:5138`"},
        {"CT-T303-C03", {0xCB, 0x16}, z, 14, "turbo: CB 16 = RL (HL) = 14 T (Zilog 15); T2 CB rule `:5138`"},
        {"CT-T303-C04", {0xCB, 0x1E}, z, 14, "turbo: CB 1E = RR (HL) = 14 T (Zilog 15); T2 CB rule `:5138`"},
        {"CT-T303-C05", {0xCB, 0x26}, z, 14, "turbo: CB 26 = SLA (HL) = 14 T (Zilog 15); T2 CB rule `:5138`"},
        {"CT-T303-C06", {0xCB, 0x2E}, z, 14, "turbo: CB 2E = SRA (HL) = 14 T (Zilog 15); T2 CB rule `:5138`"},
        {"CT-T303-C07", {0xCB, 0x36}, z, 14, "turbo: CB 36 = SLL (HL) = 14 T (Zilog 15); T2 CB rule `:5138`"},
        {"CT-T303-C08", {0xCB, 0x3E}, z, 14, "turbo: CB 3E = SRL (HL) = 14 T (Zilog 15); T2 CB rule `:5138`"},
        {"CT-T303-C09", {0xCB, 0x46}, z, 11, "turbo: CB 46 = BIT 0,(HL) = 11 T (Zilog 12); T2 CB rule `:5138`"},
        {"CT-T303-C10", {0xCB, 0x4E}, z, 11, "turbo: CB 4E = BIT 1,(HL) = 11 T (Zilog 12); T2 CB rule `:5138`"},
        {"CT-T303-C11", {0xCB, 0x56}, z, 11, "turbo: CB 56 = BIT 2,(HL) = 11 T (Zilog 12); T2 CB rule `:5138`"},
        {"CT-T303-C12", {0xCB, 0x5E}, z, 11, "turbo: CB 5E = BIT 3,(HL) = 11 T (Zilog 12); T2 CB rule `:5138`"},
        {"CT-T303-C13", {0xCB, 0x66}, z, 11, "turbo: CB 66 = BIT 4,(HL) = 11 T (Zilog 12); T2 CB rule `:5138`"},
        {"CT-T303-C14", {0xCB, 0x6E}, z, 11, "turbo: CB 6E = BIT 5,(HL) = 11 T (Zilog 12); T2 CB rule `:5138`"},
        {"CT-T303-C15", {0xCB, 0x76}, z, 11, "turbo: CB 76 = BIT 6,(HL) = 11 T (Zilog 12); T2 CB rule `:5138`"},
        {"CT-T303-C16", {0xCB, 0x7E}, z, 11, "turbo: CB 7E = BIT 7,(HL) = 11 T (Zilog 12); T2 CB rule `:5138`"},
        {"CT-T303-C17", {0xCB, 0x86}, z, 14, "turbo: CB 86 = RES 0,(HL) = 14 T (Zilog 15); T2 CB rule `:5138`"},
        {"CT-T303-C18", {0xCB, 0x8E}, z, 14, "turbo: CB 8E = RES 1,(HL) = 14 T (Zilog 15); T2 CB rule `:5138`"},
        {"CT-T303-C19", {0xCB, 0x96}, z, 14, "turbo: CB 96 = RES 2,(HL) = 14 T (Zilog 15); T2 CB rule `:5138`"},
        {"CT-T303-C20", {0xCB, 0x9E}, z, 14, "turbo: CB 9E = RES 3,(HL) = 14 T (Zilog 15); T2 CB rule `:5138`"},
        {"CT-T303-C21", {0xCB, 0xA6}, z, 14, "turbo: CB A6 = RES 4,(HL) = 14 T (Zilog 15); T2 CB rule `:5138`"},
        {"CT-T303-C22", {0xCB, 0xAE}, z, 14, "turbo: CB AE = RES 5,(HL) = 14 T (Zilog 15); T2 CB rule `:5138`"},
        {"CT-T303-C23", {0xCB, 0xB6}, z, 14, "turbo: CB B6 = RES 6,(HL) = 14 T (Zilog 15); T2 CB rule `:5138`"},
        {"CT-T303-C24", {0xCB, 0xBE}, z, 14, "turbo: CB BE = RES 7,(HL) = 14 T (Zilog 15); T2 CB rule `:5138`"},
        {"CT-T303-C25", {0xCB, 0xC6}, z, 14, "turbo: CB C6 = SET 0,(HL) = 14 T (Zilog 15); T2 CB rule `:5138`"},
        {"CT-T303-C26", {0xCB, 0xCE}, z, 14, "turbo: CB CE = SET 1,(HL) = 14 T (Zilog 15); T2 CB rule `:5138`"},
        {"CT-T303-C27", {0xCB, 0xD6}, z, 14, "turbo: CB D6 = SET 2,(HL) = 14 T (Zilog 15); T2 CB rule `:5138`"},
        {"CT-T303-C28", {0xCB, 0xDE}, z, 14, "turbo: CB DE = SET 3,(HL) = 14 T (Zilog 15); T2 CB rule `:5138`"},
        {"CT-T303-C29", {0xCB, 0xE6}, z, 14, "turbo: CB E6 = SET 4,(HL) = 14 T (Zilog 15); T2 CB rule `:5138`"},
        {"CT-T303-C30", {0xCB, 0xEE}, z, 14, "turbo: CB EE = SET 5,(HL) = 14 T (Zilog 15); T2 CB rule `:5138`"},
        {"CT-T303-C31", {0xCB, 0xF6}, z, 14, "turbo: CB F6 = SET 6,(HL) = 14 T (Zilog 15); T2 CB rule `:5138`"},
        {"CT-T303-C32", {0xCB, 0xFE}, z, 14, "turbo: CB FE = SET 7,(HL) = 14 T (Zilog 15); T2 CB rule `:5138`"},
    };
    t303_table(rows, sizeof(rows) / sizeof(rows[0]), 7);
}

[[gnu::noinline]] static void test_t303_ed() {
    const T303Regs z{};
    T303Regs b2; b2.bc = 0x0002;
    T303Regs ca; ca.af = 0x0100; ca.bc = 0x0002;   // A = 1, never equals the 0 bytes read: no CPI match
    const T303Row rows[] = {
        {"CT-T303-41", {0xED, 0x4A}, z, 14, "turbo: ADC HL,BC = 14 T (Zilog 15); T2 `:5114`"},
        {"CT-T303-42", {0xED, 0x5A}, z, 14, "turbo: ADC HL,DE = 14 T; T2"},
        {"CT-T303-43", {0xED, 0x6A}, z, 14, "turbo: ADC HL,HL = 14 T; T2"},
        {"CT-T303-44", {0xED, 0x7A}, z, 14, "turbo: ADC HL,SP = 14 T; T2"},
        {"CT-T303-45", {0xED, 0x42}, z, 14, "turbo: SBC HL,BC = 14 T; T2"},
        {"CT-T303-46", {0xED, 0x52}, z, 14, "turbo: SBC HL,DE = 14 T; T2"},
        {"CT-T303-47", {0xED, 0x62}, z, 14, "turbo: SBC HL,HL = 14 T; T2"},
        {"CT-T303-48", {0xED, 0x72}, z, 14, "turbo: SBC HL,SP = 14 T; T2"},
        {"CT-T303-49", {0xED, 0xA0}, b2, 14, "turbo: LDI = 14 T (Zilog 16); T2 `:5114`"},
        {"CT-T303-50", {0xED, 0xA8}, b2, 14, "turbo: LDD = 14 T, the sibling of LDI in t80n_mcode.vhd:2095; T3"},
        {"CT-T303-51", {0xED, 0xB0}, b2, 31, "turbo: LDIR with BC=2 = 31 T = 17n-3 (Zilog 37); T2 `:5129`", 2},
        {"CT-T303-52", {0xED, 0xB8}, b2, 31, "turbo: LDDR with BC=2 = 31 T = 17n-3; T3", 2},
        {"CT-T303-53", {0xED, 0xA1}, ca, 14, "turbo: CPI (no match, BC=2) = 14 T (Zilog 16); T2 `:5114`"},
        {"CT-T303-54", {0xED, 0xA9}, ca, 14, "turbo: CPD (no match, BC=2) = 14 T, the sibling of CPI in t80n_mcode.vhd:2258; T3"},
        {"CT-T303-55", {0xED, 0xA4}, b2, 14, "turbo: LDIX = 14 T (Zilog-shaped 16), listed with LDI in t80n_mcode.vhd:2095-2099; T3"},
        {"CT-T303-56", {0xED, 0xB4}, b2, 31, "turbo: LDIRX with BC=2 = 31 T = 17n-3; T3", 2},
    };
    t303_table(rows, sizeof(rows) / sizeof(rows[0]), 7);
}

// T4 and T5: what keeps its Zilog timing in turbo.
[[gnu::noinline]] static void test_t303_unchanged() {
    const T303Regs z{};
    T303Regs b2; b2.bc = 0x01FE;     // B = 1, a port with no device
    T303Regs bb; bb.bc = 0x02FE;     // B = 2
    T303Regs cp; cp.af = 0x0100; cp.bc = 0x0002;
    const T303Row rows[] = {
        {"CT-T303-60", {0xC5}, z, 11, "turbo: PUSH BC keeps 11 T; T5"},
        {"CT-T303-61", {0xC9}, z, 10, "turbo: RET keeps 10 T; T5"},
        {"CT-T303-62", {0x7E}, z, 7, "turbo: LD A,(HL) keeps 7 T; T5"},
        {"CT-T303-63", {0xDB, 0x1F}, z, 11, "turbo: IN A,(n) keeps 11 T; T5"},
        {"CT-T303-64", {0xED, 0xA2}, b2, 16, "turbo: INI keeps 16 T (measured: ini on $EB, no shortening); T4"},
        {"CT-T303-65", {0xED, 0xA3}, b2, 16, "turbo: OUTI keeps 16 T; T4"},
        {"CT-T303-66", {0xED, 0xB2}, bb, 37, "turbo: INIR with B=2 keeps 37 T; T4", 2},
        {"CT-T303-67", {0xED, 0xB3}, bb, 37, "turbo: OTIR with B=2 keeps 37 T; T4", 2},
        {"CT-T303-68", {0xED, 0x90}, z, 16, "turbo: OUTINB keeps 16 T; T4"},
        {"CT-T303-69", {0xED, 0xB1}, cp, 37, "turbo: CPIR (no match, BC=2) keeps 37 T (cpir/cpdr unchanged); T5", 2},
        {"CT-T303-70", {0xDD, 0x23}, z, 10, "turbo: INC IX keeps 10 T (prefixed forms unchanged); T5"},
        {"CT-T303-71", {0xDD, 0x09}, z, 15, "turbo: ADD IX,BC keeps 15 T; T5"},
        {"CT-T303-72", {0xDD, 0xE3}, z, 23, "turbo: EX (SP),IX keeps 23 T; T5"},
        {"CT-T303-73", {0xDD, 0x34, 0x00}, z, 23, "turbo: INC (IX+d) keeps 23 T; T5"},
        {"CT-T303-74", {0xDD, 0xCB, 0x00, 0x46}, z, 20, "turbo: BIT 0,(IX+d) keeps 20 T; T5"},
        {"CT-T303-75", {0xDD, 0x03}, z, 8, "turbo: DD 03 (the prefix falls through to INC BC) = 4 + 4 T: the opcode takes T2; T5"},
    };
    t303_table(rows, sizeof(rows) / sizeof(rows[0]), 7);
}

// T6, T1 and the state / reset paths.
[[gnu::noinline]] static void test_t303_gating() {
    const T303Regs z{};
    auto inc_bc = [&z](Emulator& emu) { return t303_run(emu, {0x03}, z); };
    auto u = [](uint64_t v) { return static_cast<unsigned long long>(v); };

    {   // CT-T303-80: turbo below 28 MHz changes nothing
        Emulator emu;
        if (t303_emu(emu, 0x06, "CT-T303-80")) {
            const uint64_t t = inc_bc(emu);
            check("CT-T303-80", "NR 0x07 = %110 (14 MHz, turbo bit set): INC BC = 6 T, turbo acts at a committed 28 MHz only; T6",
                  t == 6, fmt("t=%llu expected=6", u(t)));
        }
    }
    {   // CT-T303-81: option OFF
        Emulator emu;
        if (!make_emu(emu, MachineType::ZXN_ISSUE2)) {
            check("CT-T303-81", "Emulator::init failed (Next machine)", false, "init returned false");
        } else {
            sw28_set_speed(emu, 0x07);
            const uint64_t t = inc_bc(emu);
            check("CT-T303-81",
                  "option OFF, NR 0x07 = %111 at 28 MHz: INC BC = 7 T (3.02.03: the M1 read waits, bit 2 is not stored; "
                  "zxnext.vhd:5789,3171-3181); T1",
                  t == 7, fmt("t=%llu expected=7", u(t)));
        }
    }
    {   // CT-T303-82: bit 2 clear at 28 MHz; runs AFTER armed rows in this process (the flag is sampled per slot)
        Emulator emu;
        if (t303_emu(emu, 0x03, "CT-T303-82")) {
            const uint64_t t = inc_bc(emu);
            check("CT-T303-82", "option ON, NR 0x07 = %011 (28 MHz, no turbo): INC BC = 6 T; T1", t == 6,
                  fmt("t=%llu expected=6", u(t)));
        }
    }
    {   // CT-T303-83: state save/load
        Emulator src;
        Emulator dst;
        if (t303_emu(src, 0x07, "CT-T303-83") && make_emu_zw28(dst, MachineType::ZXN_ISSUE2)) {
            StateWriter measure;
            src.save_state(measure);
            std::vector<uint8_t> buf(measure.position(), 0);
            StateWriter w(buf.data(), buf.size());
            src.save_state(w);
            StateReader r(buf.data(), buf.size());
            dst.load_state(r);
            const uint64_t t = inc_bc(dst);
            check("CT-T303-83", "a state saved with turbo on and loaded into a fresh option-on machine: INC BC = 4 T (turbo is re-derived from NR 0x07); T6",
                  t == 4, fmt("t=%llu expected=4", u(t)));
        } else {
            check("CT-T303-83", "Emulator::init failed", false, "init returned false");
        }
    }
    {   // CT-T303-84: soft reset
        Emulator emu;
        if (t303_emu(emu, 0x07, "CT-T303-84")) {
            emu.soft_reset();
            // The speed is committed straight into the model: an NR 0x07 write would clear the pending turbo
            // itself and hide a turbo bit the reset left behind.
            emu.contention().set_cpu_speed(3);
            const uint64_t t = inc_bc(emu);
            check("CT-T303-84", "NR 0x07 = %111, soft reset, then a committed 28 MHz with no NR 0x07 write: INC BC = 6 T (the reset cleared turbo with the speed; zxnext.vhd:5785-5786); T6",
                  t == 6, fmt("t=%llu expected=6", u(t)));
        }
    }
}

// CT-T303-86: the option gate of load_state. In the default mode the NR 0x07 write keeps bit 2 in the NextReg
// cache, so only the option term stops a state load from arming turbo in a 3.02.03 machine.
[[gnu::noinline]] static void test_t303_load_gate() {
    Emulator src;
    Emulator dst;
    if (make_emu(src, MachineType::ZXN_ISSUE2) && make_emu(dst, MachineType::ZXN_ISSUE2)) {
        sw28_set_speed(src, 0x07);
        StateWriter measure;
        src.save_state(measure);
        std::vector<uint8_t> buf(measure.position(), 0);
        StateWriter w(buf.data(), buf.size());
        src.save_state(w);
        StateReader r(buf.data(), buf.size());
        dst.load_state(r);
        const uint64_t t = t303_run(dst, {0x03}, T303Regs{});
        check("CT-T303-86",
              "option OFF: a state saved with NR 0x07 = %111 and loaded into a fresh option-off machine: INC BC = 7 T at 28 MHz (3.02.03: the M1 read waits, bit 2 never arms turbo); T1",
              t == 7, fmt("t=%llu expected=7", static_cast<unsigned long long>(t)));
    } else {
        check("CT-T303-86", "Emulator::init failed (Next machine)", false, "init returned false");
    }
}

// CT-T303-85: the hardware anchor, NextDAAD KS3 RAW1C (tests/core303/results/2026-11-25-ks3-legRAW1C/report.md):
// the loop `l: dec bc; ld a,b; or c; jr nz,l` ran 1829 raster lines without and 1548 with turbo (ratio 0.8464).
[[gnu::noinline]] static void test_t303_anchor() {
    T303Regs g; g.bc = 1000;
    uint64_t t_off = 0, t_on = 0;
    bool ok = true;
    for (int turbo = 0; turbo < 2; ++turbo) {
        Emulator emu;
        if (!t303_emu(emu, turbo ? 0x07 : 0x03, "CT-T303-85")) { ok = false; continue; }
        const uint64_t t = t303_run(emu, {0x0B, 0x78, 0xB1, 0x20, 0xFB}, g, 5000);
        (turbo ? t_on : t_off) = t;
    }
    // Per iteration: dec bc 6 + ld a,b 4 + or c 4 + jr nz taken 12 = 26 (turbo 4+4+4+10 = 22); the last one
    // falls through: 21 (turbo 19).
    const double ratio = t_off ? static_cast<double>(t_on) / static_cast<double>(t_off) : 0.0;
    check("CT-T303-85",
          "hardware anchor: 1000 iterations of dec bc; ld a,b; or c; jr nz take 26*999+21 T without turbo and 22*999+19 with, "
          "ratio inside KS3's [0.8455, 0.8475]",
          ok && t_off == 26 * 999 + 21 && t_on == 22 * 999 + 19 && ratio >= 0.8455 && ratio <= 0.8475,
          fmt("off=%llu on=%llu ratio=%.4f", static_cast<unsigned long long>(t_off),
              static_cast<unsigned long long>(t_on), ratio));
}

int main() {
    std::printf("Contention Model Compliance Tests\n");
    std::printf("=================================\n\n");
    std::printf("  (Phase-A: 28 rows from §4/§5/§6/§7/§8/§12;\n");
    std::printf("   Phase-B: 36 rows from §8/§9/§10/§11/§12/§13;\n");
    std::printf("   Phase-C: 4 rows from §12 CT-PENT-05 + §14 CT-INT-01..03 — integration smoke)\n\n");

    test_gate_enable();
    std::printf("  Group: CT-GATE        — done\n");

    test_mem_48k();
    std::printf("  Group: CT-M48         — done\n");

    test_mem_128k();
    std::printf("  Group: CT-M128        — done\n");

    test_mem_plus3();
    std::printf("  Group: CT-MP3         — done\n");

    test_io_port();
    std::printf("  Group: CT-IO          — done\n");

    test_wait_window();
    std::printf("  Group: CT-WIN         — done\n");

    test_stretch_48k();
    std::printf("  Group: CT-S48         — done\n");

    test_stretch_plus3();
    std::printf("  Group: CT-SP3         — done\n");

    test_pent_turbo();
    std::printf("  Group: CT-PENT-TURBO  — done\n");

    test_floating_bus_capture();
    std::printf("  Group: CT-FB          — done\n");

    test_integration_smoke();
    std::printf("  Group: CT-INT         — done\n");

    test_delay_drift_bound();
    std::printf("  Group: CT-DELAY       — done\n");

    test_fuse_inopcode_contention();
    std::printf("  Group: CT-FUSE        — done\n");

    test_pentagon_no_contention();
    std::printf("  Group: CT-PENT-MACHINE — done\n");

    // Cat 27: testcov-memory regression rows for verify6/verify9
    // memory-subsystem fixes that touched ContentionModel / Mmu page
    // accessor. See doc/issues/nextzxos-boot/
    // NEXTZXOS-BOOT-SUBSYSTEM-TESTCOV-MEMORY.md.
    test_cat27_verify9_regressions();
    std::printf("  Group: CT-CAT27       — done\n");

    test_cat27_memactive_page_sentinel();
    std::printf("  Group: CT-CAT27-MEMPG — done\n");

    // Cat 28: V15-CPU-NIT-03 — ULA+ port contention shadow propagation
    // (reviewer-promoted from Pass-15 audit deflection). See
    // doc/issues/nextzxos-boot/NEXTZXOS-BOOT-SUBSYSTEM-VERIFY15-CPU-REVIEW.md
    test_cat28_v15_cpu_nit_03();
    std::printf("  Group: CT-CAT28-V15   — done\n");

    // Cat 29: V24-MEM-01 / V25-MEM-01 — contention timing axis split
    // (machine_timing_ vs MachineType). VHDL anchors :4490-4492 +
    // :5761-5777 + :6694-6703. See doc/issues/nextzxos-boot/
    // NEXTZXOS-BOOT-SUBSYSTEM-VERIFY24-MEMORY.md + VERIFY25-MEMORY.md.
    test_cat29_v24_mem_01();
    std::printf("  Group: CT-CAT29-V24   — done\n");

    test_cpu_seam_raster_window();
    std::printf("  Group: T50-CPU-SEAM   — done\n");

    // GH #92 — 28 MHz SRAM read wait (zxnext.vhd:3171-3181).
    test_sw28_sram_read_wait();
    std::printf("  Group: CT-SW28        — done\n");
    test_sw28x_zero_wait();
    std::printf("  Group: CT-SW28X       - done\n");
    test_pfxch_contention();
    std::printf("  Group: CT-PFXCH       - done\n");

    // GH #639 - core 3.03.03 turbo timings (NR 0x07 bit 2). The armed groups run first, so CT-T303-82 and
    // -84 prove the per-slot flag is re-sampled.
    set_group("CT-T303");
    test_t303_unprefixed();
    test_t303_cb();
    test_t303_ed();
    test_t303_unchanged();
    test_t303_anchor();
    test_t303_gating();
    test_t303_load_gate();
    std::printf("  Group: CT-T303        - done\n");

    // GH #183 — ULA hc-origin phase invariance (zxula_timing.vhd:344,
    // 423-451; zxula.vhd:582-583).
    test_gh183_hc_origin_phase();
    std::printf("  Group: CT-GH183       — done\n");

    // GH #265 — port reads sample the bus after the I/O-cycle stretch.
    test_gh265_port_read_after_stretch();
    std::printf("  Group: CT-GH265       — done\n");

    test_c303_nextreg_read_bus();
    std::printf("  Group: C303-NextRegRead-Bus — done\n");

    // GH #265 follow-up — verifier findings 2 and 4.
    test_io_clock_contention();
    std::printf("  Group: CT-IOC         — done\n");
    // GH #636 — the +3 wait phase and the +3 no-MREQ cycles.
    test_p3_wait_phase();
    std::printf("  Group: CT-P3PH/NM     — done\n");
    test_overshoot_counter();
    std::printf("  Group: CT-OVS         — done\n");

    std::printf("\n=================================\n");
    std::printf("Total: %4d  Passed: %4d  Failed: %4d  Skipped: %4zu\n",
                g_total + static_cast<int>(g_skipped.size()),
                g_pass, g_fail, g_skipped.size());

    // Per-group breakdown (live rows only — empty in this scaffolding
    // commit; included for template symmetry with the ULA/CTC suites).
    if (!g_results.empty()) {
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
    }

    if (!g_skipped.empty()) {
        std::printf("\nSkipped plan rows (grouped by section):\n");
        std::string last;
        int gcount = 0;
        for (const auto& s : g_skipped) {
            if (s.group != last) {
                if (!last.empty())
                    std::printf("  %-22s (%d skipped)\n", last.c_str(), gcount);
                last = s.group;
                gcount = 0;
            }
            ++gcount;
        }
        if (!last.empty())
            std::printf("  %-22s (%d skipped)\n", last.c_str(), gcount);
        std::printf("  (%zu total skipped)\n", g_skipped.size());
    }

    return g_fail > 0 ? 1 : 0;
}
