// MMU Integration Test — full-Emulator + port-dispatch verification.
//
// Hosts plan rows whose observable lives at the port-dispatch tier rather
// than inside the bare Mmu register file.  Each row drives the real Z80
// port path (port::out / port::in to ports 0xEFF7, 0x243B, 0x253B) so the
// gating that VHDL applies above the Mmu module is exercised end-to-end —
// the bare mmu_test.cpp cannot model these without bypassing the gate.
//
// Plan reference: KNOWN-FUNCTIONALITY-GAPS-AND-PLAN.md G143 (re-home).
//
// Run: ./build/test/mmu_integration_test
//
// VHDL oracle: zxnext.vhd:2441,2604 (port_eff7_io_en gate).

#include "core/emulator.h"
#include "core/emulator_config.h"
#include "core/rzx.h"
#include "core/saveable.h"
#include "core/szx_saver.h"
#include "core/sna_saver.h"
#include "core/nex_saver.h"
#include "memory/contention.h"
// G12-TAG (GH #278 WP4d round 1) — the non-CPU writers of an attribute byte.
#include "core/tap_loader.h"
#include "debug/debugger.h"
#include "memory/mmu.h"
#include "peripheral/dma.h"

#include <algorithm>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <cstring>
#include <string>
#include <unordered_map>
#include <vector>

#include <unistd.h>   // mkstemp (POSIX) — temp files for saver round-trip tests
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

// Lightweight printf-style detail formatter.
std::string fmt(const char* f, ...) {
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

// NR 0x03 read-back layout (VHDL zxnext.vhd:5894):
//   port_253b_dat <= palette_sub_idx & nr_03_machine_timing(2:0)
//                    & nr_03_user_dt_lock & nr_03_machine_type(2:0)
// so tim_sel is bits 6:4. Read through the real port path.
static uint8_t nextreg_tim_sel(Emulator& emu);

// NextREG read/write through the real port path — exactly like Z80
// code would do via OUT (0x243B),reg / IN A,(0x253B) / OUT (0x253B),val.
static uint8_t nr_read(Emulator& emu, uint8_t reg) {
    emu.port().out(0x243B, reg);
    return emu.port().in(0x253B);
}

static void nr_write(Emulator& emu, uint8_t reg, uint8_t val) {
    emu.port().out(0x243B, reg);
    emu.port().out(0x253B, val);
}

static uint8_t nextreg_tim_sel(Emulator& emu) {
    return static_cast<uint8_t>((nr_read(emu, 0x03) >> 4) & 0x07);
}

// ── Port 0xEFF7 NR 0x85 b2 gate (G143 re-home) ───────────────────────
//
// Observable (G143 src/ fix at emulator.cpp:2222-2227): Port 0xEFF7
// writes are forwarded to Mmu::write_port_eff7 only when NR 0x85 bit 2
// (port_eff7_io_en) is set.  When the bit is clear the write is silently
// dropped — port_eff7_disable_p1024() and port_eff7_ram_at_0000() must
// retain their previous values.
//
// VHDL oracle:
//   zxnext.vhd:2604  — port_eff7 <= port_eff7_lsb AND port_eff7_io_en
//   zxnext.vhd:2441  — port_eff7_io_en <= internal_port_enable(26)
//   zxnext.vhd:2392  — internal_port_enable <= (nr_85 & nr_84 & nr_83 & nr_82)
//                       so bit 26 = NR 0x85 bit 2 (high concat → high indices)
//   zxnext.vhd:5508  — nr_85_internal_port_enable <= nr_wr_dat(3 downto 0)
// Cross-ref: doc/testing/IO-PORT-DISPATCH-TEST-PLAN-DESIGN.md:191 and
// test/port/port_test.cpp NR85-02 (0xEFF7 / VHDL:2441).
//
// The two rows below are a discriminative pair: same port write (0x0C, =
// b2|b3 = disable_p1024 AND ram_at_0000), differing only in NR 0x85 b2 —
// must produce opposite Mmu state.  This is the exact predicate the
// bare mmu_test.cpp cannot exercise because it would have to bypass the
// gate by calling Mmu::write_port_eff7 directly.
//
// NB: NR 0x85 read returns reset_type & "000" & enable(3 downto 0)
// (zxnext.vhd:6138) — only the low nibble is the enable byte.  We
// preserve the reset_type bit (b7) on every write so soft-reset
// semantics are not perturbed by the gate exercise.

static void test_eff7_io_en_gate(Emulator& emu) {
    set_group("EF7-IO-EN");

    // Helper to set NR 0x85 b2 to the given value while preserving the
    // reset_type bit (b7) and the other enable bits in the low nibble.
    auto set_eff7_gate = [&](Emulator& e, bool open) {
        const uint8_t cur = nr_read(e, 0x85);
        const uint8_t enable_low =
            static_cast<uint8_t>((cur & 0x0Fu) & ~0x04u);     // clear b2
        const uint8_t enable_open = open ? (enable_low | 0x04u) : enable_low;
        const uint8_t reset_type = cur & 0x80u;
        nr_write(e, 0x85, static_cast<uint8_t>(reset_type | enable_open));
    };

    // Bring the Mmu's port-EFF7 latches to a known-clear baseline by
    // writing 0x00 with the gate explicitly OPEN, then verify both flags
    // are false before exercising the gate-closed case.
    {
        set_eff7_gate(emu, true);
        emu.port().out(0xEFF7, 0x00);
        const bool b_dis = emu.mmu().port_eff7_disable_p1024();
        const bool b_ram = emu.mmu().port_eff7_ram_at_0000();
        check("MMU-EF7-IO-EN-00",
              "baseline: gate-open + EFF7=0x00 clears disable_p1024 + ram_at_0000 "
              "[zxnext.vhd:3780-3782 storage]",
              !b_dis && !b_ram,
              fmt("disable_p1024=%d ram_at_0000=%d", b_dis, b_ram));
    }

    // MMU-EF7-IO-EN-01: gate CLOSED (NR 0x85 b2 = 0).  Write 0x0C to
    // 0xEFF7 — the b2|b3 bits would normally flip both flags true, but
    // the AND-gate at zxnext.vhd:2604 must drop the write so both
    // flags stay false.
    {
        set_eff7_gate(emu, false);
        const uint8_t verify_85 = nr_read(emu, 0x85);
        emu.port().out(0xEFF7, 0x0C);
        const bool b_dis = emu.mmu().port_eff7_disable_p1024();
        const bool b_ram = emu.mmu().port_eff7_ram_at_0000();
        check("MMU-EF7-IO-EN-01",
              "NR 0x85 b2=0 — write 0x0C to 0xEFF7 dropped "
              "[zxnext.vhd:2604 port_eff7=lsb AND io_en, :2441/:2392 io_en=NR 0x85 b2]",
              !b_dis && !b_ram && (verify_85 & 0x04u) == 0,
              fmt("NR85=0x%02X disable_p1024=%d ram_at_0000=%d "
                  "(expected 0,0 with NR85 b2 clear)",
                  verify_85, b_dis, b_ram));
    }

    // MMU-EF7-IO-EN-02: gate OPEN (NR 0x85 b2 = 1).  Same write 0x0C
    // must now flip both flags true — discriminative pair vs row 01.
    {
        set_eff7_gate(emu, true);
        const uint8_t verify_85 = nr_read(emu, 0x85);
        emu.port().out(0xEFF7, 0x0C);
        const bool b_dis = emu.mmu().port_eff7_disable_p1024();
        const bool b_ram = emu.mmu().port_eff7_ram_at_0000();
        check("MMU-EF7-IO-EN-02",
              "NR 0x85 b2=1 — write 0x0C to 0xEFF7 sets disable_p1024 + ram_at_0000 "
              "[zxnext.vhd:2604 gate open, mmu.cpp:398 write_port_eff7 stores b2/b3]",
              b_dis && b_ram && (verify_85 & 0x04u) != 0,
              fmt("NR85=0x%02X disable_p1024=%d ram_at_0000=%d "
                  "(expected 1,1 with NR85 b2 set)",
                  verify_85, b_dis, b_ram));
    }
}

// ── V12-MEM-01: NR 0x8C / set_machine_type must NOT clobber nr_mmu_[] ─
//
// VHDL oracle:
//   * zxnext.vhd:4607-4700 — MMU<i> register process. The register is
//     written ONLY on three triggers:
//       - reset (line 4610)
//       - port_memory_change_dly='1' (line 4619)
//       - nr_mmu_we='1' (line 4686)
//   * zxnext.vhd:3813 — port_memory_change_dly composition. NR 0x8C is
//     NOT in the OR list, so an NR 0x8C write does NOT pulse the rebuild.
//   * zxnext.vhd:4880-4881 — nr_mmu_we fires ONLY on NR 0x50..0x57.
//   * zxnext.vhd:6075-6082 — NR 0x50..0x57 read-back returns the live
//     MMU<i> register byte verbatim.
//
// Pre-fix: jnext's `set_nr_8c()` / `set_machine_type()` called
// `engage_legacy_rom_paging_slot()` which unconditionally clobbered
// `nr_mmu_[slot]` to the 0xFF sentinel. This caused NR 0x50/0x51
// read-back to drop a previously-stored verbatim 0xE0..0xFE value (or
// the EFF7(3)=1-derived 0x00/0x01 value) on any NR 0x8C / NR 0x03
// machine-type-change write — diverging from the VHDL register surface.
//
// Discriminative test below: write NR 0x50 = 0xE5 (high-page legacy-ROM
// trigger), read back 0xE5; THEN write NR 0x8C with lock bits set;
// read NR 0x50 again — must STILL return 0xE5 (not 0xFF).

static void test_nr_8c_preserves_nr_mmu(Emulator& emu) {
    set_group("V12-MEM-01-NR8C");

    // Baseline: write NR 0x50 = 0xE5 (high-page mapping, mmu_A21_A13(8)=1
    // routes slot 0 to legacy ROM via sram_rom; nr_mmu_ stores 0xE5
    // verbatim per VHDL :4686-4699).
    nr_write(emu, 0x50, 0xE5);
    const uint8_t pre = nr_read(emu, 0x50);
    check("V12-MEM-01-A",
          "NR 0x50 read-back returns verbatim 0xE5 after high-page write "
          "[zxnext.vhd:4686-4699,6059-6060]",
          pre == 0xE5,
          fmt("expected 0xE5, got 0x%02X", pre));

    // NR 0x8C write: flip lock bits. VHDL leaves MMU0 alone (no
    // nr_mmu_we, no port_memory_change_dly). NR 0x50 read-back must
    // still return 0xE5.
    const uint8_t prev_8c = nr_read(emu, 0x8C);
    nr_write(emu, 0x8C, static_cast<uint8_t>(prev_8c | 0x10)); // set lock_rom0
    const uint8_t post_8c = nr_read(emu, 0x50);
    check("V12-MEM-01-B",
          "NR 0x8C write does NOT clobber NR 0x50 verbatim value "
          "[zxnext.vhd:3813 NR 0x8C absent from port_memory_change_dly, "
          ":4607-4700 MMU<i> only updates on listed triggers]",
          post_8c == 0xE5,
          fmt("expected 0xE5, got 0x%02X (NR 0x8C clobbered the verbatim NR-write)", post_8c));

    // Restore NR 0x8C to its prior value (avoids leaking lock bits to
    // subsequent tests).
    nr_write(emu, 0x8C, prev_8c);

    // V12-MEM fix-of-reviewer NIT-2: V12-MEM-01-A wrote NR 0x50=0xE5
    // (high-page legacy-ROM trigger). Restore slot 0 to its constructor
    // default so subsequent V12-MEM-02 / V12-MEM-03 tests start from a
    // clean MMU register surface. Writing the 0xFF "engage legacy ROM
    // paging" sentinel mirrors the boot-time default (per VHDL :4686-4699,
    // NR 0x50/0x51 with 0xFF re-engages the legacy auto-paging path) and
    // discards the verbatim 0xE5 written above.
    nr_write(emu, 0x50, 0xFF);
}

// ── V12-MEM-02: ContentionModel state survives save/load round-trip ──
//
// VHDL oracle:
//   * zxnext.vhd:5786-5828 — NR 0x07 cpu_speed shadow (line 5789, latched
//     immediately on write) and effective (line 5817, committed on
//     bus-idle CLK_CPU edge). Both flip-flops persist across any
//     non-reset edge.
//   * zxnext.vhd:5800-5823 — NR 0x08 bit 6 nr_08_contention_disable
//     shadow (line 5805) and eff_nr_08_contention_disable effective
//     (line 5823, committed on bus-idle hc(8)='1' edge).
//   * zxnext.vhd:1099-1103 / :2399 — NR 0x82 bit 1 port_7ffd_io_en gate.
//   * zxnext.vhd:5906 — NR 0x08 read returns
//       (NOT port_7ffd_locked) & eff_nr_08_contention_disable & ...
//
// jnext's ContentionModel is intentionally NOT in the save_state
// stream — it owns derived-from-NextReg state (cpu_speed, contention_
// disable shadow/effective, port_7ffd_io_en, mem_active_page latch).
// Pre-Verify12 these gates revert to constructor defaults on
// load_state, so the post-load NR 0x08 read returned bit 6 = 0 even
// when the saved snapshot had bit 6 = 1. The fix re-pushes the gates
// from canonical loaded NextReg / Mmu state in load_state(), mirroring
// the divmmc_.set_rom3_active / spi_.set_flash_cs_enable re-sync
// pattern used elsewhere in load_state.

static void test_contention_state_round_trip(Emulator& emu) {
    set_group("V12-MEM-02-CONT");

    // Set NR 0x08 bit 6 = 1 (contention disable). The write puts bit 6
    // into the SHADOW; per VHDL :5822-5823 the EFFECTIVE field commits
    // on bus-idle hc(8)='1'. Drive that commit explicitly so the
    // NR 0x08 read (which observes the effective field per :5906)
    // sees the bit.
    const uint8_t initial_08 = nr_read(emu, 0x08);
    nr_write(emu, 0x08, 0x40);                     // bit 6 only (no other writes)
    emu.contention().commit_contention_disable_on_hc(0x100);
    const uint8_t pre_save = nr_read(emu, 0x08);
    check("V12-MEM-02-A",
          "NR 0x08 bit 6 (contention_disable) reads back 1 after write+commit "
          "[zxnext.vhd:5176,5800-5823,5906]",
          (pre_save & 0x40) != 0,
          fmt("expected bit 6 set, got 0x%02X", pre_save));

    // Sanity check: the underlying ContentionModel field on the live
    // emulator is true post-commit.
    check("V12-MEM-02-B",
          "ContentionModel.contention_disable() is true post-commit on live emu "
          "[zxnext.vhd:5822-5823 commit on hc(8)='1' propagates shadow→effective]",
          emu.contention().contention_disable(),
          fmt("expected effective contention_disable=1, got %d",
              static_cast<int>(emu.contention().contention_disable())));

    // Measure save size, then save into a sized buffer.
    size_t need = 0;
    {
        StateWriter measure(nullptr, 0);
        emu.save_state(measure);
        need = measure.position();
    }
    std::vector<uint8_t> blob(need, 0);
    {
        StateWriter w(blob.data(), blob.size());
        emu.save_state(w);
    }

    // Construct a NEW Emulator + load the saved state. Use a fresh
    // EmulatorConfig so the ContentionModel is built from defaults
    // (cpu_speed=0, contention_disable=false, port_7ffd_io_en=false).
    Emulator fresh;
    EmulatorConfig cfg;
    cfg.type = MachineType::ZXN_ISSUE2;
    cfg.rewind_buffer_frames = 0;
    fresh.init(cfg);
    {
        StateReader r(blob.data(), blob.size());
        fresh.load_state(r);
    }

    // Pre-fix: ContentionModel.contention_disable_ stays false (default)
    // → NR 0x08 read returns bit 6 = 0. Post-fix: re-pushed during
    // load_state via contention_.set_contention_disable(mmu_.contention_disabled()).
    const uint8_t post_load = nr_read(fresh, 0x08);
    check("V12-MEM-02-C",
          "NR 0x08 bit 6 survives save/load round-trip "
          "[ContentionModel re-sync from Mmu.contention_disabled() in load_state]",
          (post_load & 0x40) != 0,
          fmt("expected bit 6 set post-load, got 0x%02X "
              "(ContentionModel reverted to default; load_state re-sync missing)",
              post_load));

    // Direct assertion on the model: effective field must match what
    // VHDL would have committed on a `hc(8)='1'` edge with the shadow set.
    check("V12-MEM-02-D",
          "ContentionModel.contention_disable() (effective) is true post-load "
          "[zxnext.vhd:5823 effective committed value persists across non-reset edges]",
          fresh.contention().contention_disable(),
          fmt("contention_disable=%d (expected 1)",
              static_cast<int>(fresh.contention().contention_disable())));

    // Restore NR 0x08 to original on the live emu so other tests aren't
    // perturbed by the disabled-contention bit.
    nr_write(emu, 0x08, initial_08);
}

// ── V12-MEM-03: ContentionModel rebuild_for_type on machine_type save/load ──
//
// VHDL oracle:
//   * zxnext.vhd:5741-5757 — `machine_type_48 / machine_type_128 /
//     machine_type_p3` derived from `nr_03_machine_type`.
//   * zxnext.vhd:4489-4493 — mem_contend per-machine bank decode:
//       48K  → page(3:1)="101"
//       128K → page(1)='1'
//       +3   → page(3)='1'
//
// Pre-Verify12: a snapshot taken with machine_type=ZX48K (committed via
// NR 0x03 typ_sel=$01) and loaded onto a fresh emulator initialised
// with cfg.type=ZXN_ISSUE2 left ContentionModel pinned to ZXN_ISSUE2
// because ContentionModel is rebuilt by `build()` only at init() time.
// Mmu's machine_type_ field WAS round-tripped (saved/loaded), but the
// derived ContentionModel.type_ was not. The fix re-runs
// `rebuild_for_type(mmu_.machine_type())` in load_state.
//
// V12-MEM fix-of-reviewer NIT-1: the original V12-MEM-03-B was
// non-discriminative. The live emu is ZXN_ISSUE2, so the saved
// `machine_type` is `ZXN_ISSUE2`, and `is_contended_access()` short-
// circuits to `false` at `contention.cpp:31` (`if (type == ZXN_ISSUE2)
// return;`) regardless of whether the V12-MEM-03 fix is present —
// the test passed even with the fix reverted.
//
// The discriminative form below switches the live emu's machine_type to
// ZX48K via `Mmu.set_machine_type(ZX48K)` BEFORE saving, then loads onto
// a fresh ZXN_ISSUE2-initialised emu, sets `mem_active_page=0x0A`
// (bits[3:1]=101 = bank 5, contended on 48K per VHDL :4490), and asserts
// `is_contended_access()==true`. Pre-Verify12 ContentionModel.type_ stays
// ZXN_ISSUE2 (init-time value) — `is_contended_access()` returns false.
// Post-fix `rebuild_for_type(ZX48K)` is called from `load_state`,
// flipping type_ to ZX48K — `is_contended_access()` correctly returns
// true.

static void test_machine_type_round_trip(Emulator& emu) {
    set_group("V12-MEM-03-MT");

    // Stash the live emu's original machine_type so we can restore it
    // after the test; switching it here would otherwise leak into any
    // subsequent test rows running on the same `emu`.
    const MachineType original_mt = emu.mmu().machine_type();

    // Switch the live emu to ZX48K. The `set_machine_type` call path is
    // the same one NR 0x03 typ_sel commits use (per Mmu.h:803), so this
    // exercises the V12-MEM-03 round-trip exactly as a runtime NR 0x03
    // commit would.
    emu.mmu().set_machine_type(MachineType::ZX48K);

    // Sanity check: live ContentionModel still pinned to ZXN_ISSUE2 at
    // this point because nothing has called rebuild_for_type on the live
    // emu (Mmu.set_machine_type does NOT touch ContentionModel — that
    // wiring lives in NR 0x03 commit at emulator.cpp:2019). The live
    // emu's contention type is irrelevant to this test; we exercise the
    // load_state path on a fresh emu.

    size_t need = 0;
    {
        StateWriter measure(nullptr, 0);
        emu.save_state(measure);
        need = measure.position();
    }
    std::vector<uint8_t> blob(need, 0);
    {
        StateWriter w(blob.data(), blob.size());
        emu.save_state(w);
    }

    // Fresh emulator, initialised at ZXN_ISSUE2 (so its ContentionModel
    // .type_ starts as ZXN_ISSUE2). Loading the ZX48K snapshot must
    // re-run rebuild_for_type(ZX48K) on the fresh ContentionModel —
    // that is exactly what the V12-MEM-03 fix wires up at
    // emulator.cpp:6292.
    Emulator fresh;
    EmulatorConfig cfg;
    cfg.type = MachineType::ZXN_ISSUE2;
    cfg.rewind_buffer_frames = 0;
    fresh.init(cfg);
    {
        StateReader r(blob.data(), blob.size());
        fresh.load_state(r);
    }

    // V12-MEM-03-A — Mmu's machine_type_ field round-trip (sanity, was
    // already plumbed pre-Verify12; this row guards against a future
    // regression of the underlying Mmu serialisation).
    check("V12-MEM-03-A",
          "Mmu.machine_type() round-trips ZX48K through save/load",
          fresh.mmu().machine_type() == MachineType::ZX48K,
          fmt("Mmu.machine_type=%d (expected ZX48K=%d)",
              static_cast<int>(fresh.mmu().machine_type()),
              static_cast<int>(MachineType::ZX48K)));

    // V12-MEM-03-B — discriminative behavioural assertion on the
    // ContentionModel.type_ recovery. We pick mem_active_page = 0x0A:
    //   bits[7:4] = 0  (mem_contend gate at VHDL :4489 open)
    //   bits[3:1] = 101 (= 5)
    // VHDL :4490 — 48K contend iff page(3:1) = "101" → contended.
    // VHDL :4491 — 128K contend iff page(1) = '1' → 0x0A bit 1 = 1 →
    //              would also contend on 128K, but bank-decode pattern
    //              "101" is the canonical 48K bank-5 contention case.
    // ZXN_ISSUE2 short-circuits to `false` at contention.cpp:31 — so
    // this is what the post-load decode would return WITHOUT the fix.
    //
    // Pre-fix (rebuild_for_type not called from load_state): fresh
    // ContentionModel keeps init-time type_ = ZXN_ISSUE2 → returns
    // FALSE → assertion FAILS.
    //
    // Post-fix (rebuild_for_type wired into load_state): fresh
    // ContentionModel.type_ flips to ZX48K → returns TRUE → assertion
    // PASSES.
    fresh.contention().set_mem_active_page(0x0A);
    check("V12-MEM-03-B",
          "ContentionModel.type_ tracks Mmu.machine_type() across load_state — "
          "ZX48K + page=0x0A (bank 5) contends "
          "[zxnext.vhd:4490 mem_contend 48K bank-decode; "
          "rebuild_for_type wired into Emulator::load_state]",
          fresh.contention().is_contended_access() == true,
          fmt("expected ZX48K bank-5 → contended; got is_contended=%d "
              "(ContentionModel.type_ likely still ZXN_ISSUE2 — "
              "rebuild_for_type missing from load_state)",
              static_cast<int>(fresh.contention().is_contended_access())));

    // Restore the live emu's original machine_type so we don't leak
    // into any subsequent tests that share `emu`.
    emu.mmu().set_machine_type(original_mt);
}

// ── V13-MEM-01: NR 0x69 bit 7 must fan out into port 0x123B bit 1 ─────
//
// VHDL oracle:
//   * zxnext.vhd:3924-3925 — NR 0x69 write fans `nr_wr_dat(7)` into the
//     SAME `port_123b_layer2_en` flip-flop that port 0x123B bit 1 latches
//     at :3916. There is one and only one FF for "Layer2 display enable";
//     both writers feed it.
//   * zxnext.vhd:3933 — port_123b_dat read-back composition surfaces this
//     FF as bit 1 of the port 0x123B read byte (port_123b_dat layout:
//     {seg(7:6), "00", shadow(3), rd_en(2), enable(1), wr_en(0)}).
//
// Pre-fix: jnext mirrored the FF in TWO places:
//   * `Layer2::enabled_` (used by NR 0x69 read handler at :2179-2185)
//   * `Mmu::l2_enable_` (used by `Mmu::l2_port_readback()` at :1046-1054,
//     in turn used by the port 0x123B read handler at :2634-2638)
//
// The port 0x123B WRITE handler updated BOTH (Mmu via `set_l2_port`,
// Layer2 via `layer2_.set_enabled` at :2651-2653). The NR 0x69 write
// handler updated ONLY Layer2 — leaving `Mmu::l2_enable_` stale until
// the next port 0x123B write. So a `NEXTREG $69,$80` followed by
// `IN A,(0x123B)` returned bit 1 = 0 even though VHDL would return 1.
//
// V13-MEM-01 fix (mmu.h `set_l2_enable` + emulator.cpp NR 0x69 handler):
// the NR 0x69 write handler now mirrors bit 7 into both shadows.
//
// Discriminative test:
//   1. Reset state — NR 0x69 = 0x00 → port 0x123B bit 1 = 0 (Mmu
//      mirror) AND NR 0x69 read bit 7 = 0 (Layer2 mirror).
//   2. Write NR 0x69 = 0x80 (bit 7 = 1).
//   3. Read port 0x123B bit 1 → must be 1 (the bug surface).
//   4. Read NR 0x69 bit 7 → must be 1 (parallel verification — has
//      always worked).
//   5. Write NR 0x69 = 0x00 (bit 7 = 0, sweep back).
//   6. Re-read port 0x123B bit 1 → must be 0 (sweep verification —
//      confirms the fix isn't a one-shot raise).

static void test_nr_69_b7_to_port_123b_b1(Emulator& emu) {
    set_group("V13-MEM-01-L2EN");

    // Baseline: clear NR 0x69 and any prior port-0x123B latches.
    nr_write(emu, 0x69, 0x00);
    emu.port().out(0x123B, 0x00);

    const uint8_t base_123b = emu.port().in(0x123B);
    check("V13-MEM-01-A",
          "Baseline port 0x123B bit 1 = 0 after clearing both NR 0x69 "
          "and port 0x123B [zxnext.vhd:3933 read-back]",
          (base_123b & 0x02) == 0,
          fmt("expected bit 1 = 0, got 0x%02X", base_123b));

    // Bug surface: write NR 0x69 bit 7 = 1 (display-enable on).
    // VHDL :3924-3925 sets port_123b_layer2_en <= 1.
    nr_write(emu, 0x69, 0x80);

    const uint8_t after_set_123b = emu.port().in(0x123B);
    check("V13-MEM-01-B",
          "NR 0x69 bit 7 = 1 fans out into port 0x123B bit 1 = 1 "
          "[zxnext.vhd:3924-3925 nr_69_we drives port_123b_layer2_en]",
          (after_set_123b & 0x02) != 0,
          fmt("expected bit 1 = 1, got 0x%02X (Mmu::l2_enable_ stale "
              "after NR 0x69 fan-out)", after_set_123b));

    // Parallel verification: NR 0x69 read uses Layer2's mirror, which
    // has always tracked NR 0x69 writes. This row guards that the
    // V13-MEM-01 fix did not regress the existing path.
    const uint8_t nr69_after_set = nr_read(emu, 0x69);
    check("V13-MEM-01-C",
          "NR 0x69 bit 7 read-back = 1 after NR 0x69 = 0x80 write "
          "(Layer2 mirror — pre-fix path, regression guard) "
          "[zxnext.vhd:6095-6096]",
          (nr69_after_set & 0x80) != 0,
          fmt("expected bit 7 = 1, got 0x%02X", nr69_after_set));

    // Sweep back: clear bit 7. Both mirrors must follow.
    nr_write(emu, 0x69, 0x00);

    const uint8_t after_clear_123b = emu.port().in(0x123B);
    check("V13-MEM-01-D",
          "NR 0x69 bit 7 = 0 clears port 0x123B bit 1 (sweep guard — "
          "fix must not be a one-shot raise) [zxnext.vhd:3924-3925]",
          (after_clear_123b & 0x02) == 0,
          fmt("expected bit 1 = 0, got 0x%02X", after_clear_123b));

    // Discriminative independence guard: the OTHER bits in port 0x123B
    // (seg, shadow, rd_en, wr_en) must NOT be perturbed by NR 0x69
    // writes — VHDL :3924-3925 touches only port_123b_layer2_en. We
    // pre-load segment=11 + shadow + rd_en + wr_en via a non-offset-mode
    // port 0x123B write, then write NR 0x69 = 0x80 and verify the other
    // bits round-trip unchanged.
    //
    // Pre-load: bit 0 (wr_en) | bit 2 (rd_en) | bit 3 (shadow) | seg "11"
    //   = 0xC0 | 0x08 | 0x04 | 0x01 = 0xCD
    emu.port().out(0x123B, 0xCD);
    const uint8_t pre_other = emu.port().in(0x123B);
    // Clear NR 0x69 bit 7 first so the test of "NR 0x69 toggles only
    // bit 1" sees a 0→1 transition, not a 1→1 idempotent write.
    nr_write(emu, 0x69, 0x00);
    // The above 0x123B port write (without bit 4) just set bit 1 = 0
    // (display-enable cleared) and re-set the segment/shadow/rd/wr bits.
    // Re-read to capture the canonical pre-state.
    (void)pre_other;
    const uint8_t pre_69 = emu.port().in(0x123B);
    nr_write(emu, 0x69, 0x80);
    const uint8_t post_69 = emu.port().in(0x123B);
    // Mask bits except bit 1 — they must be identical.
    const uint8_t other_mask = static_cast<uint8_t>(~0x02u);
    check("V13-MEM-01-E",
          "NR 0x69 fan-out only touches port 0x123B bit 1 (other bits "
          "unchanged) [zxnext.vhd:3924-3925 port_123b_layer2_en is the "
          "ONLY field nr_69_we writes]",
          (pre_69 & other_mask) == (post_69 & other_mask),
          fmt("expected (pre & ~0x02)=0x%02X == (post & ~0x02)=0x%02X",
              pre_69 & other_mask, post_69 & other_mask));

    // Restore reset defaults so downstream tests start clean.
    nr_write(emu, 0x69, 0x00);
    emu.port().out(0x123B, 0x00);
}

// ── Main ─────────────────────────────────────────────────────────────


// ── Live machine-type switch: rom_in_sram must clear (review 2026-07-10) ──
//
// The GUI's on_machine_type() re-init()s the SAME Emulator object with a
// different cfg.type. Pre-fix, Emulator::init set mmu_.rom_in_sram(true)
// for ZXN_ISSUE2 with no else-branch, so a live Next→128K switch left the
// flag stuck true: every to_sram_page() translation (and the bank-7 BRAM
// gate, which now depends on the same flag) kept behaving as Next mode on
// a standalone machine — bank-7 writes were split away from where the
// (correctly re-wired) ULA/tilemap read. Discriminative: revert the
// `else { mmu_.set_rom_in_sram(false); }` in Emulator::init → SWITCH-01/02
// FAIL.

static void test_machine_switch_clears_rom_in_sram() {
    Emulator emu;
    EmulatorConfig cfg;
    cfg.type = MachineType::ZXN_ISSUE2;
    cfg.rewind_buffer_frames = 0;
    emu.init(cfg);
    const bool next_flag = emu.mmu().rom_in_sram();

    // Live switch to a standalone 128K on the SAME object.
    cfg.type = MachineType::ZX128K;
    emu.init(cfg);
    const bool legacy_flag = emu.mmu().rom_in_sram();
    check("SWITCH-01",
          "live Next→128K machine switch clears Mmu::rom_in_sram",
          next_flag && !legacy_flag,
          fmt("next_flag=%d legacy_flag=%d", next_flag, legacy_flag));

    // Bank-7 content lands in flat RAM pages 0x0E/0x0F, not the BRAM.
    emu.mmu().map_128k_bank(0x07);
    emu.mmu().write(0xC000, 0xAB);
    emu.mmu().write(0xE000, 0xCD);
    const uint8_t lo   = emu.ram().page_ptr(0x0E)[0];
    const uint8_t hi   = emu.ram().page_ptr(0x0F)[0];
    const uint8_t bram = emu.mmu().bank7_bram()[0];
    check("SWITCH-02",
          "post-switch standalone bank-7 writes land in flat RAM, not the "
          "Next-only BRAM buffer",
          lo == 0xAB && hi == 0xCD && bram != 0xAB,
          fmt("ram[0x0E][0]=0x%02X ram[0x0F][0]=0x%02X bram[0]=0x%02X",
              lo, hi, bram));
}

// ── Task 26 P3: NR $03 machine-type cold-boot default ────────────────
//
// VHDL zxnext.vhd:1103 —
//   signal nr_03_machine_type : std_logic_vector(2 downto 0) := "011";
// This FPGA power-on value is machine-agnostic and is NOT re-asserted by
// the soft/hard reset block (zxnext.vhd:4926-5111 contains no
// nr_03_machine_type assignment), so on real hardware NR $03 machine-type
// reads "011" (=+3) at cold boot until firmware commits a value while
// config_mode=1 (:5137-5145). The prior jnext code pushed 0x04 for the
// Next at hard reset, so NR $03 read-back was "100" (=128K per the
// :5741-5757 decode) — a "works by luck" divergence masked on the boot
// path only because NextZXOS commits the real type early.
//
// Discriminative: with the pre-fix `ZXN_ISSUE2 → 0x04`, MT-DEF-01 sees
// mtype==0x04 and FAILS. NR $03 machine-type is read-back-only state
// (its sole consumer is the NR $03 read handler at emulator.cpp:2584);
// MMU routing is driven by cfg.type independently, so this changes only
// the register surface, not memory decode.
static void test_nr03_machine_type_cold_boot_default() {
    Emulator next_emu;
    EmulatorConfig ncfg;
    ncfg.type = MachineType::ZXN_ISSUE2;
    ncfg.rewind_buffer_frames = 0;
    next_emu.init(ncfg);
    const uint8_t next_mt = nr_read(next_emu, 0x03) & 0x07;
    check("MT-DEF-01",
          "Next (ZXN_ISSUE2) cold-boot NR $03 machine-type = 011 (+3) "
          "per the zxnext.vhd:1103 signal initialiser (the power-on default)",
          next_mt == 0x03,
          fmt("nr03_mtype=0x%02X (want 0x03)", next_mt));

    Emulator p3_emu;
    EmulatorConfig pcfg;
    pcfg.type = MachineType::ZX_PLUS3;
    pcfg.rewind_buffer_frames = 0;
    p3_emu.init(pcfg);
    const uint8_t p3_mt = nr_read(p3_emu, 0x03) & 0x07;
    check("MT-DEF-02",
          "+3 (ZX_PLUS3) cold-boot NR $03 machine-type = 011 (+3)",
          p3_mt == 0x03,
          fmt("nr03_mtype=0x%02X (want 0x03)", p3_mt));
}

// ── GH #232: a soft reset re-derives from NR 0x03, not from the CLI ───
//
// There is no machine-type input pin in the VHDL. Both NR 0x03 axes are
// plain flip-flops with initial values only —
//   nr_03_machine_timing : ... := "011"   (zxnext.vhd:1099)
//   nr_03_machine_type   : ... := "011"   (zxnext.vhd:1103)
// — neither appears anywhere in the master reset block (:4926-5111), and
// the single reset wire covers hard and soft alike (`reset <= i_RESET`
// :1730; `reset <= reset_hard or reset_soft` zxnext_top_issue2.vhd:840).
// So a reset PRESERVES both, and only firmware writing NR 0x03 changes
// them (:5124-5135 tim_sel, :5137-5145 typ_sel gated on config_mode).
//
// jnext models exactly that — mmu_.set_machine_type() in Emulator::init()
// is hard-reset-only, and both the NR 0x03 commit path and load_state()
// take the Mmu's value as canonical for ContentionModel. init()'s
// `contention_.build(cfg.type)` and its `is_48_or_p3` derivation were the
// two places that went back to the CLI type instead, so a soft reset
// unwound guest-committed state that the guest could no longer re-commit
// (the typ_sel write clears config_mode by construction).
static void test_gh232_soft_reset_uses_nextreg_state() {
    set_group("GH232-SOFT-RESET-AXES");

    // GH232-01/02/03 — machine TYPE (typ_sel). Boot a Next, let the guest
    // commit +3 through the real NR 0x03 config-mode path, soft-reset.
    {
        Emulator emu;
        EmulatorConfig cfg;
        cfg.type = MachineType::ZXN_ISSUE2;
        cfg.rewind_buffer_frames = 0;
        emu.init(cfg);

        // A firmware-less cold boot performs the IPL's own NR 0x03 commit
        // and leaves config_mode clear (GH #226), so re-enter it first —
        // VHDL :5147-5151 sets the mode on bits[2:0] = "111". Then commit
        // typ_sel = "011" (+3). The SAME write clears config_mode again,
        // which is precisely why the guest cannot re-commit afterwards to
        // reconcile a machine type the reset unwound.
        nr_write(emu, 0x03, 0x07);        // re-enter config mode
        nr_write(emu, 0x03, 0x03);        // commit +3, exit config mode
        const bool committed = emu.mmu().machine_type() == MachineType::ZX_PLUS3;
        const bool cfg_mode_off = !emu.nextreg().nr_03_config_mode();

        nr_write(emu, 0x02, 0x01);        // RESET_SOFT

        check("GH232-01",
              "the NR 0x03 typ_sel commit survives a soft reset in the Mmu "
              "(no reset clause for nr_03_machine_type) "
              "[zxnext.vhd:1103, :4926-5111]",
              committed && cfg_mode_off &&
                  emu.mmu().machine_type() == MachineType::ZX_PLUS3,
              fmt("committed=%d cfg_mode_off=%d post=%d",
                  committed ? 1 : 0, cfg_mode_off ? 1 : 0,
                  static_cast<int>(emu.mmu().machine_type())));

        // Pre-fix: init() rebuilt from cfg.type = ZXN_ISSUE2, whose LUT is
        // all-zero and whose per-machine bank decode leaves slot 1
        // uncontended — so the model disagreed with the Mmu it is paired
        // with. Post-fix: rebuilt from the preserved +3 type.
        check("GH232-02",
              "soft reset rebuilds the contention bank decode from the "
              "PRESERVED machine type, not the CLI one "
              "[zxnext.vhd:4490-4492 mem_contend; :2981-3008 machine_type_*]",
              emu.contention().is_contended_address(0x4000) == true,
              fmt("is_contended(0x4000)=%d (want 1)",
                  emu.contention().is_contended_address(0x4000) ? 1 : 0));

        // hc(3:0)=3 → hc_adj=4 → wait_s via hc_adj(3:2)/=0 on every
        // machine; the magnitude is the discriminator (zxula.vhd:582-583 +
        // the +3 pattern): +3 → 7, 128K/48K → 6, Next → 0 (no LUT).
        const uint8_t d = emu.contention().delay(/*hc=*/3, /*vc=*/100);
        check("GH232-03",
              "soft reset rebuilds the contention LUT with the +3 pattern "
              "the preserved machine type selects [zxula.vhd:582-583]",
              d == 7, fmt("delay(hc=3,vc=100)=%u (want 7; 6=48K/128K, "
                          "0=Next-typed LUT)", static_cast<unsigned>(d)));
    }

    // GH232-04/05 — machine TIMING (tim_sel) → the pulse-mode /INT width
    // gate. VHDL :2033 reads machine_timing_48 / machine_timing_p3, which
    // come from eff_nr_03_machine_timing (:5761-5776) — never from
    // machine_type_*. Boot 128K (tim_sel "010" → 36 cycles), have the guest
    // select +3 timing (→ 32), soft-reset, then let a frame edge pass.
    //
    // GH #263 follow-up — eff_nr_03_machine_timing is loaded only at
    // video_frame_sync (:6696-6703) and has no reset clause, so the gate
    // moves at the next frame edge: NOT at the NR 0x03 write, NOT at the
    // soft reset. These rows used to assert both of those (the code's
    // behaviour, against their own :5761-5776 citation).
    {
        Emulator emu;
        EmulatorConfig cfg;
        cfg.type = MachineType::ZX128K;
        cfg.rewind_buffer_frames = 0;
        emu.init(cfg);
        const bool boot_gate = emu.cpu().machine_timing_48_or_p3();

        // bit7=1 arms the tim_sel commit (:5124), dt_lock is 0 at boot and
        // bit3=0 keeps it there, bits 2:0 = 000 is VHDL's "no change" for
        // typ_sel (:5143) so only the timing axis moves.
        nr_write(emu, 0x03, 0xB0);
        const bool after_write = emu.cpu().machine_timing_48_or_p3();

        nr_write(emu, 0x02, 0x01);        // RESET_SOFT
        const uint8_t tim = nextreg_tim_sel(emu);
        const bool after_reset = emu.cpu().machine_timing_48_or_p3();
        const bool im2_after_reset = emu.im2().machine_timing_48_or_p3();

        emu.run_frame();                  // the next video_frame_sync
        const bool after_edge = emu.cpu().machine_timing_48_or_p3();

        check("GH232-04",
              "the pulse-mode /INT width gate follows the NR 0x03 tim_sel "
              "written before a soft reset at the next frame edge — not at "
              "the write, not at the reset, and not the CLI machine type "
              "[zxnext.vhd:2033 pulse_count_end; :5761-5776 machine_timing_*; "
              ":6696-6703 eff_nr_03_machine_timing]",
              boot_gate == false && after_write == false && tim == 0x03 &&
                  after_reset == false && after_edge == true,
              fmt("boot=%d after_write=%d tim_sel=0x%02X post_reset=%d "
                  "post_edge=%d (want 0 0 03 0 1)",
                  boot_gate ? 1 : 0, after_write ? 1 : 0, tim,
                  after_reset ? 1 : 0, after_edge ? 1 : 0));

        check("GH232-05",
              "Im2Controller's copy of that same gate stays in lock-step "
              "with Z80Cpu's across the soft reset and the frame edge "
              "[zxnext.vhd:2033 — one VHDL signal, two jnext consumers]",
              im2_after_reset == after_reset &&
                  emu.im2().machine_timing_48_or_p3() == after_edge &&
                  after_edge == true,
              fmt("post_reset im2=%d cpu=%d; post_edge im2=%d cpu=%d",
                  im2_after_reset ? 1 : 0, after_reset ? 1 : 0,
                  emu.im2().machine_timing_48_or_p3() ? 1 : 0,
                  after_edge ? 1 : 0));
    }

    // GH232-06 — the same seam at cold boot. The Next's NR 0x03 tim_sel
    // powers on at "011" (+3) per zxnext.vhd:1099, and jnext seeds exactly
    // that in init(); the gate must agree with the register on the very
    // first cycle. Pre-fix it did not, so a guest writing NR 0x03 back with
    // the value already in the register changed the pulse width.
    {
        Emulator emu;
        EmulatorConfig cfg;
        cfg.type = MachineType::ZXN_ISSUE2;
        cfg.rewind_buffer_frames = 0;
        emu.init(cfg);
        const uint8_t tim = nextreg_tim_sel(emu);
        check("GH232-06",
              "Next cold boot: the /INT pulse-width gate agrees with the "
              "NR 0x03 tim_sel it booted with (011 = +3 → 32 cycles) "
              "[zxnext.vhd:1099 initialiser; :2033 gate]",
              tim == 0x03 && emu.cpu().machine_timing_48_or_p3() == true &&
                  emu.im2().machine_timing_48_or_p3() == true,
              fmt("tim_sel=0x%02X cpu=%d im2=%d", tim,
                  emu.cpu().machine_timing_48_or_p3() ? 1 : 0,
                  emu.im2().machine_timing_48_or_p3() ? 1 : 0));
    }
}

// ── Task 26 item 5: Multiface window backed by external SRAM 0x0A/0x0B ─
//
// VHDL zxnext.vhd:3029-3036 hard-wires the MF memory window
// ($0000-$3FFF when mf_mem_en=1) to external SRAM: ROM half → page 0x0A
// (read-only), RAM half → page 0x0B, with sram_pre_bank5 forced '0' so it
// is the external SRAM chip, not the bank-5 VRAM. The Emulator wires the
// backing Next-only (mirroring DivMmc set_ram_backing); standalone
// machines keep the private Multiface buffers (a real standalone MF had
// its own RAM/ROM chip).
//
// Helper: force the MF memory overlay active (mf_enable) without a CPU
// run — enable the peripheral, arm NMI via the button, then present the
// 0x0066 M1 fetch which latches mf_enable per multiface.vhd:169-176.
static void mf_activate(Emulator& emu) {
    emu.multiface().set_enabled(true);
    emu.multiface().button_press();          // nmi_active=1, invisible=0
    emu.multiface().on_m1(0x0066, true);      // fetch_66 → mf_enable=1
    emu.mmu().set_boot_rom_enabled(false);    // lift the higher-priority bootrom
}

static void test_task26_mf_sram_backing() {
    // Leg A — Next: MF window reads/writes physical SRAM pages 0x0A/0x0B.
    {
        Emulator emu;
        EmulatorConfig cfg;
        cfg.type = MachineType::ZXN_ISSUE2;
        cfg.rewind_buffer_frames = 0;
        emu.init(cfg);

        // Seed the external SRAM pages the MF window should be wired to.
        emu.ram().page_ptr(0x0A)[0] = 0xA5;   // ROM half sentinel
        emu.ram().page_ptr(0x0B)[0] = 0x5A;   // RAM half sentinel
        mf_activate(emu);

        const bool active   = emu.multiface().is_mem_active();
        const uint8_t rd_rom = emu.mmu().read(0x0000);   // ROM half → page 0x0A
        const uint8_t rd_ram = emu.mmu().read(0x2000);   // RAM half → page 0x0B

        // RAM half is writable and lands in page 0x0B.
        emu.mmu().write(0x2000, 0x77);
        const uint8_t ram_after = emu.ram().page_ptr(0x0B)[0];
        // ROM half is read-only (VHDL sram_pre_rdonly = NOT cpu_a(13)) —
        // a write must NOT reach page 0x0A.
        emu.mmu().write(0x0000, 0x11);
        const uint8_t rom_after = emu.ram().page_ptr(0x0A)[0];

        check("MF-SRAM-01",
              "Next MF window reads external SRAM pages 0x0A (ROM half) / "
              "0x0B (RAM half) per VHDL :3029-3036",
              active && rd_rom == 0xA5 && rd_ram == 0x5A,
              fmt("active=%d rd_rom=0x%02X rd_ram=0x%02X", active, rd_rom, rd_ram));
        check("MF-SRAM-02",
              "Next MF RAM half writes reach SRAM page 0x0B; ROM half is "
              "read-only (page 0x0A unchanged)",
              ram_after == 0x77 && rom_after == 0xA5,
              fmt("ram[0x0B][0]=0x%02X rom[0x0A][0]=0x%02X (want 0x77/0xA5)",
                  ram_after, rom_after));
    }

    // Leg B — standalone 128K: MF window is NOT backed by SRAM (private
    // buffers). Writing the SRAM pages must not be visible through the MF
    // window, and MF RAM writes must not reach the SRAM pages.
    {
        Emulator emu;
        EmulatorConfig cfg;
        cfg.type = MachineType::ZX128K;
        cfg.rewind_buffer_frames = 0;
        emu.init(cfg);

        emu.ram().page_ptr(0x0A)[0] = 0xA5;
        emu.ram().page_ptr(0x0B)[0] = 0x5A;
        mf_activate(emu);

        const uint8_t rd_rom = emu.mmu().read(0x0000);   // private ROM (0xFF fill)
        emu.mmu().write(0x2000, 0x77);                    // private RAM, not SRAM
        const uint8_t sram_0b = emu.ram().page_ptr(0x0B)[0];

        check("MF-SRAM-03",
              "standalone (128K) MF window is unaffected by SRAM pages "
              "0x0A/0x0B — reads the private buffer, not page 0x0A",
              rd_rom != 0xA5,
              fmt("rd_rom=0x%02X (must NOT be 0xA5)", rd_rom));
        check("MF-SRAM-04",
              "standalone (128K) MF RAM write stays in the private buffer, "
              "does NOT reach SRAM page 0x0B",
              sram_0b == 0x5A,
              fmt("sram[0x0B][0]=0x%02X (want 0x5A, unchanged)", sram_0b));
    }
}

static void test_g156_boot_hold() {
    set_group("G156-HOLD");

    Emulator emu;
    EmulatorConfig cfg;
    cfg.type = MachineType::ZXN_ISSUE2;
    cfg.rewind_buffer_frames = 0;
    emu.init(cfg);

    // HOLD-01 — set_boot_hold_frames() is reflected immediately.
    emu.set_boot_hold_frames(5);
    check("G156-HOLD-01",
          "boot_hold_frames_remaining() reflects set_boot_hold_frames()",
          emu.boot_hold_frames_remaining() == 5,
          fmt("remaining=%u (want 5)", emu.boot_hold_frames_remaining()));

    // HOLD-02 — decrements by EXACTLY 1 per completed run_frame() call.
    for (int i = 0; i < 3; ++i) emu.run_frame();
    check("G156-HOLD-02",
          "boot_hold_frames_remaining() decrements by exactly 1 per run_frame()",
          emu.boot_hold_frames_remaining() == 2,
          fmt("remaining=%u after 3 run_frame() calls (want 2)",
              emu.boot_hold_frames_remaining()));

    const auto regs_mid_hold = emu.cpu().get_registers();

    // HOLD-03 — the remaining 2 frames exhaust it to exactly 0.
    for (int i = 0; i < 2; ++i) emu.run_frame();
    check("G156-HOLD-03",
          "boot_hold_frames_remaining() reaches exactly 0 after the full "
          "hold count of run_frame() calls",
          emu.boot_hold_frames_remaining() == 0,
          fmt("remaining=%u (want 0)", emu.boot_hold_frames_remaining()));

    // HOLD-04 — PC and R (Z80 refresh counter, incremented on every M1
    // fetch) are frozen across every held frame: no CPU instruction was
    // fetched/executed while boot_hold_frames_remaining_ > 0. R is the
    // key discriminator — even an instruction that happens to leave PC
    // unchanged (e.g. a self-loop already at that address) still bumps R
    // on real/FUSE Z80 hardware.
    const auto regs_end_hold = emu.cpu().get_registers();
    check("G156-HOLD-04",
          "PC and R are frozen across every held frame (no instruction "
          "executed while boot_hold_frames_remaining_ > 0)",
          regs_mid_hold.PC == regs_end_hold.PC && regs_mid_hold.R == regs_end_hold.R,
          fmt("PC %04X->%04X R %02X->%02X (expected unchanged)",
              regs_mid_hold.PC, regs_end_hold.PC, regs_mid_hold.R, regs_end_hold.R));

    // HOLD-05 — positive control: once the hold ends the CPU DOES resume
    // real execution (PC/R change over subsequent frames). Without this,
    // a "CPU never runs at all" mutation would also freeze PC/R forever
    // and slip past HOLD-04 undetected.
    for (int i = 0; i < 5; ++i) emu.run_frame();
    const auto regs_resumed = emu.cpu().get_registers();
    check("G156-HOLD-05",
          "CPU resumes real execution once the hold ends — PC/R change "
          "over post-hold frames (the hold is not permanent)",
          regs_resumed.PC != regs_end_hold.PC || regs_resumed.R != regs_end_hold.R,
          fmt("PC %04X->%04X R %02X->%02X (expected a change)",
              regs_end_hold.PC, regs_resumed.PC, regs_end_hold.R, regs_resumed.R));

    // HOLD-06/07/08/09 — save_state()/load_state() round-trip TAKEN
    // MID-HOLD preserves boot_hold_frames_remaining_ exactly and the
    // restored hold resumes correctly (not silently reset to 0, which
    // would make a rewind mid-hold jump straight into the loaded
    // program — the scenario the review flagged as untested rewind
    // correctness).
    Emulator emu2;
    EmulatorConfig cfg2;
    cfg2.type = MachineType::ZXN_ISSUE2;
    cfg2.rewind_buffer_frames = 0;
    emu2.init(cfg2);
    emu2.set_boot_hold_frames(10);
    emu2.run_frame();
    emu2.run_frame();
    check("G156-HOLD-06",
          "pre-save remaining is genuinely mid-hold (neither the initial "
          "value nor zero)",
          emu2.boot_hold_frames_remaining() == 8,
          fmt("remaining=%u (want 8)", emu2.boot_hold_frames_remaining()));

    size_t need = 0;
    {
        StateWriter measure(nullptr, 0);
        emu2.save_state(measure);
        need = measure.position();
    }
    std::vector<uint8_t> blob(need, 0);
    {
        StateWriter w(blob.data(), blob.size());
        emu2.save_state(w);
    }

    Emulator emu3;
    EmulatorConfig cfg3;
    cfg3.type = MachineType::ZXN_ISSUE2;
    cfg3.rewind_buffer_frames = 0;
    emu3.init(cfg3);
    {
        StateReader r(blob.data(), blob.size());
        emu3.load_state(r);
    }
    check("G156-HOLD-07",
          "save_state()/load_state() round-trip preserves "
          "boot_hold_frames_remaining_ exactly",
          emu3.boot_hold_frames_remaining() == 8,
          fmt("remaining after load=%u (want 8)", emu3.boot_hold_frames_remaining()));

    const auto regs_pre_resume = emu3.cpu().get_registers();
    for (int i = 0; i < 8; ++i) emu3.run_frame();
    check("G156-HOLD-08",
          "the restored hold correctly resumes: exactly the restored "
          "remaining count of run_frame() calls exhausts it to 0",
          emu3.boot_hold_frames_remaining() == 0,
          fmt("remaining=%u (want 0)", emu3.boot_hold_frames_remaining()));

    const auto regs_post_resume = emu3.cpu().get_registers();
    check("G156-HOLD-09",
          "PC/R stayed frozen for the entire restored hold — no "
          "instruction executed while resuming a mid-hold snapshot",
          regs_pre_resume.PC == regs_post_resume.PC &&
          regs_pre_resume.R == regs_post_resume.R,
          fmt("PC %04X->%04X R %02X->%02X (expected unchanged)",
              regs_pre_resume.PC, regs_post_resume.PC,
              regs_pre_resume.R, regs_post_resume.R));
}


// ── Snapshot saver full-pipeline round trip (Task 13b, G35) ────────────
//
// Complements the structural byte-layout checks in mmu_test.cpp
// (BOOT-SNAPSAVE-02/02B/02C/03/03B/03C), which cannot link jnext_core and
// so cannot call the real Emulator::load_szx()/load_nex() consumer path.
// Here we DO have a full Emulator on both ends: build a known machine
// state, save it, reload it into a FRESH Emulator via the exact same
// path the GUI's File > Save Snapshot... / Load... menu items use, and
// compare live state — registers, classic paging ports, RAM content,
// and border.

static bool write_temp_file(const std::vector<uint8_t>& bytes, std::string& path_out) {
    char tmpl[] = "/tmp/jnext-snapsave-rt-XXXXXX";
    int fd = mkstemp(tmpl);
    if (fd < 0) return false;
    ssize_t written = write(fd, bytes.data(), bytes.size());
    close(fd);
    path_out = tmpl;
    return written == static_cast<ssize_t>(bytes.size());
}

static uint32_t ru32le(const std::vector<uint8_t>& b, size_t off) {
    return static_cast<uint32_t>(b[off]) | (static_cast<uint32_t>(b[off + 1]) << 8)
         | (static_cast<uint32_t>(b[off + 2]) << 16) | (static_cast<uint32_t>(b[off + 3]) << 24);
}

// Independent, from-scratch .szx chunk walker — deliberately NOT using
// SzxLoader (which has no page-set/upper-bound validation of its own, so
// a loader-only round trip cannot catch a wrong page SET, only wrong
// content). Walks every ZXSTBLOCK exactly per the published zx-state
// format (dwId + dwSize header, skip dwSize bytes to the next block),
// records every ZXSTRAMPAGE chPageNo seen, and (belt-and-braces) asserts
// none exceeds 63 — the real-world ceiling libspectrum's
// szx.c:read_ramp_chunk enforces for every machine ID. This is what an
// independent reviewer's "assert on file contents against the published
// spec, not jnext's own loader" demands.
struct SzxRampScan {
    bool     ok = true;
    unsigned ramp_chunk_count = 0;
    unsigned max_page_seen = 0;
    bool     page_seen[256] = {};
    std::string detail;
};

static SzxRampScan scan_szx_ramp_pages(const std::vector<uint8_t>& b) {
    SzxRampScan r;
    if (b.size() < 8 || b[0]!='Z' || b[1]!='X' || b[2]!='S' || b[3]!='T') {
        r.ok = false; r.detail = "bad/missing ZXST header"; return r;
    }
    size_t pos = 8;
    while (pos + 8 <= b.size()) {
        char id[5] = {static_cast<char>(b[pos]), static_cast<char>(b[pos+1]),
                      static_cast<char>(b[pos+2]), static_cast<char>(b[pos+3]), 0};
        uint32_t sz = ru32le(b, pos + 4);
        if (pos + 8 + sz > b.size()) {
            r.ok = false; r.detail = fmt("chunk '%s' at %zu overruns file", id, pos);
            return r;
        }
        if (std::string(id) == "RAMP") {
            ++r.ramp_chunk_count;
            if (sz < 3) { r.ok = false; r.detail = "RAMP chunk too small"; return r; }
            uint8_t page = b[pos + 8 + 2];  // wFlags(2) + chPageNo(1)
            r.page_seen[page] = true;
            if (page > r.max_page_seen) r.max_page_seen = page;
            if (page > 63) {
                r.ok = false;
                r.detail = fmt("RAMP chPageNo=%u > 63 at file offset %zu — "
                                "REJECTED by real libspectrum (szx.c:read_ramp_chunk)",
                                page, pos);
                return r;
            }
        }
        pos += 8 + sz;
    }
    return r;
}

static void test_snapsave_szx_roundtrip() {
    set_group("SNAPSAVE-SZX-RT");

    // +3 exercises both classic paging ports (7FFD + 1FFD) — the fullest
    // classic-paging path SzxSaver/SzxLoader support.
    Emulator emu1;
    EmulatorConfig cfg;
    cfg.type = MachineType::ZX_PLUS3;
    cfg.rewind_buffer_frames = 0;
    emu1.init(cfg);

    Z80Registers regs = emu1.cpu().get_registers();
    regs.AF = 0x2244; regs.BC = 0x6688; regs.DE = 0xAACC; regs.HL = 0xEE11;
    regs.AF2 = 0x3355; regs.BC2 = 0x7799; regs.DE2 = 0xBBDD; regs.HL2 = 0xFF22;
    regs.IX = 0x4466; regs.IY = 0x8899; regs.SP = 0x7000; regs.PC = 0x6500;
    regs.I = 0x21; regs.R = 0x43; regs.IFF1 = 1; regs.IFF2 = 1; regs.IM = 1;
    regs.halted = false;
    emu1.cpu().set_registers(regs);

    // Distinctive RAM content in all 8 physical banks — a supported
    // machine (+3) now saves its FULL RAM (all 8 banks), not a truncated
    // subset (see SzxSaver class doc-comment SCOPE — the redesign this
    // replaces the old 64-bank-ceiling-clamp contract with).
    for (int bank = 0; bank < 8; ++bank) {
        for (int half = 0; half < 2; ++half) {
            uint8_t* p = emu1.ram().page_ptr(static_cast<uint16_t>(bank * 2 + half));
            for (int i = 0; i < 8192; ++i)
                p[i] = static_cast<uint8_t>(bank * 17 + half * 3 + i);
        }
    }

    emu1.port().out(0x7FFD, 0x05);   // bank 5 at 0xC000, ROM0, screen=normal
    emu1.port().out(0x1FFD, 0x01);   // +3 special paging bit set
    emu1.port().out(0x00FE, 0x04);   // border = 4

    auto save_result = SzxSaver::save(emu1);
    auto& bytes = save_result.data;
    check("SNAPSAVE-SZX-RT-00", "SzxSaver::save() returns a non-empty buffer "
          "and reports success for a supported machine (+3)",
          save_result.ok && !bytes.empty(), fmt("ok=%d size=%zu", save_result.ok, bytes.size()));

    std::string path;
    bool wrote = write_temp_file(bytes, path);
    check("SNAPSAVE-SZX-RT-01", "saved .szx bytes written to disk", wrote);
    if (!wrote) return;

    Emulator emu2;
    EmulatorConfig cfg2;
    cfg2.type = MachineType::ZX_PLUS3;
    cfg2.rewind_buffer_frames = 0;
    emu2.init(cfg2);

    bool loaded = emu2.load_szx(path);
    std::remove(path.c_str());
    check("SNAPSAVE-SZX-RT-02", "Emulator::load_szx() accepts the saved file", loaded);
    if (!loaded) return;

    Z80Registers r2 = emu2.cpu().get_registers();
    bool regs_ok = r2.AF==regs.AF && r2.BC==regs.BC && r2.DE==regs.DE && r2.HL==regs.HL
        && r2.AF2==regs.AF2 && r2.BC2==regs.BC2 && r2.DE2==regs.DE2 && r2.HL2==regs.HL2
        && r2.IX==regs.IX && r2.IY==regs.IY && r2.SP==regs.SP && r2.PC==regs.PC
        && r2.I==regs.I && r2.R==regs.R && r2.IFF1==regs.IFF1 && r2.IFF2==regs.IFF2
        && r2.IM==regs.IM && r2.halted==regs.halted;
    check("SNAPSAVE-SZX-RT-REGS",
          "full register set (both AF/BC/DE/HL sets, IX/IY/SP/PC, I/R/IFF/IM/halted) "
          "round-trips through save()->file->Emulator::load_szx()",
          regs_ok,
          fmt("AF %04X/%04X PC %04X/%04X SP %04X/%04X halted %d/%d",
              r2.AF, regs.AF, r2.PC, regs.PC, r2.SP, regs.SP, r2.halted, regs.halted));

    bool paging_ok = emu2.mmu().port_7ffd() == 0x05 && emu2.mmu().port_1ffd() == 0x01;
    check("SNAPSAVE-SZX-RT-PAGING",
          "classic paging ports (0x7FFD/0x1FFD) round-trip via ZXSTSPECREGS",
          paging_ok,
          fmt("7ffd=0x%02X 1ffd=0x%02X (want 0x05/0x01)",
              emu2.mmu().port_7ffd(), emu2.mmu().port_1ffd()));

    bool ram_ok = true;
    for (int bank = 0; bank < 8 && ram_ok; ++bank) {
        for (int half = 0; half < 2 && ram_ok; ++half) {
            const uint8_t* p = emu2.ram().page_ptr(static_cast<uint16_t>(bank * 2 + half));
            for (int i = 0; i < 8192; ++i) {
                if (p[i] != static_cast<uint8_t>(bank * 17 + half * 3 + i)) { ram_ok = false; break; }
            }
        }
    }
    check("SNAPSAVE-SZX-RT-RAM",
          "all 8 physical RAM banks (0-7) round-trip byte-for-byte via "
          "ZXSTRAMPAGE — a +3 save now carries its full RAM, not a "
          "truncated subset",
          ram_ok);

    bool border_ok = emu2.ula().get_border() == 4;
    check("SNAPSAVE-SZX-RT-BORDER",
          "border colour round-trips via ZXSTSPECREGS.chFe",
          border_ok, fmt("border=%d (want 4)", emu2.ula().get_border()));
}

// SNAPSAVE-SZX-RT-REFUSED — the Emulator-level refusal case (Task 13b
// redesign, 2026-07-13): jnext's DEFAULT machine (Next, ZXN_ISSUE2) has no
// ZXSTMID_* representation and its RAM cannot be described by the
// classic-Spectrum-8-bank .szx model — SzxSaver::save() MUST refuse
// outright (ok=false, empty data, non-empty error), never truncate or
// write a misrepresenting file. See SzxSaver class doc-comment
// SCOPE/REFUSAL. This is the common path in practice, since Next is
// jnext's default --machine.
static void test_snapsave_szx_refused_for_next() {
    set_group("SNAPSAVE-SZX-RT");

    Emulator emu;
    EmulatorConfig cfg;
    cfg.type = MachineType::ZXN_ISSUE2;
    cfg.rewind_buffer_frames = 0;
    emu.init(cfg);

    auto result = SzxSaver::save(emu);

    check("SNAPSAVE-SZX-RT-REFUSED",
          "SzxSaver::save() refuses outright for a Next machine: ok=false, "
          "no data written, a non-empty error explaining why",
          !result.ok && result.data.empty() && !result.error.empty(),
          fmt("ok=%d size=%zu error='%s'",
              result.ok, result.data.size(), result.error.c_str()));
}

// SNAPSAVE-SZX-RT-48K — 48K round trip through the REAL Emulator/SzxLoader
// pipeline (not just the structural byte checks in mmu_test.cpp), proving
// the {5,2,0} page-set redesign (BOOT-SNAPSAVE-02C) actually restores a
// live 48K machine correctly. Also independently scans the raw saved bytes
// (scan_szx_ramp_pages(), not SzxLoader) for the exact page set, since a
// loader-only round trip would not catch a wrong SET if both sides shared
// the same (wrong) assumption.
static void test_snapsave_szx_roundtrip_48k() {
    set_group("SNAPSAVE-SZX-RT");

    Emulator emu1;
    EmulatorConfig cfg;
    cfg.type = MachineType::ZX48K;
    cfg.rewind_buffer_frames = 0;
    emu1.init(cfg);

    Z80Registers regs = emu1.cpu().get_registers();
    regs.AF = 0x1357; regs.BC = 0x2468; regs.HL = 0xACE0; regs.SP = 0x5C00; regs.PC = 0x8000;
    regs.IFF1 = 1; regs.IFF2 = 1; regs.IM = 1; regs.halted = false;
    emu1.cpu().set_registers(regs);

    // Distinctive content in banks 0, 2, 5 (48K's real RAM) AND in a bank
    // outside that set (1) — bank 1 must NOT survive the round trip, since
    // a real 48K's RAM has no such bank.
    for (int bank : {0, 1, 2, 5}) {
        for (int half = 0; half < 2; ++half) {
            uint8_t* p = emu1.ram().page_ptr(static_cast<uint16_t>(bank * 2 + half));
            for (int i = 0; i < 8192; ++i)
                p[i] = static_cast<uint8_t>(0x40 + bank * 5 + half * 2 + i);
        }
    }
    emu1.port().out(0x00FE, 0x06);   // border = 6

    auto save_result = SzxSaver::save(emu1);
    check("SNAPSAVE-SZX-RT-48K-00", "SzxSaver::save() succeeds for 48K",
          save_result.ok && !save_result.data.empty(),
          fmt("ok=%d size=%zu", save_result.ok, save_result.data.size()));

    auto scan = scan_szx_ramp_pages(save_result.data);
    bool page_set_ok = scan.ok && scan.ramp_chunk_count == 3
        && scan.page_seen[0] && scan.page_seen[2] && scan.page_seen[5]
        && !scan.page_seen[1] && !scan.page_seen[3] && !scan.page_seen[4]
        && !scan.page_seen[6] && !scan.page_seen[7];
    check("SNAPSAVE-SZX-RT-48K-PAGESET",
          "the SAVED FILE's ZXSTRAMPAGE chPageNo set is exactly {0,2,5} — "
          "independently scanned from raw bytes, not via SzxLoader",
          page_set_ok,
          fmt("ok=%d ramp_chunks=%u seen={%d,%d,%d,%d,%d,%d,%d,%d} detail='%s'",
              scan.ok, scan.ramp_chunk_count,
              scan.page_seen[0], scan.page_seen[1], scan.page_seen[2], scan.page_seen[3],
              scan.page_seen[4], scan.page_seen[5], scan.page_seen[6], scan.page_seen[7],
              scan.detail.c_str()));

    std::string path;
    bool wrote = write_temp_file(save_result.data, path);
    check("SNAPSAVE-SZX-RT-48K-01", "saved 48K .szx bytes written to disk", wrote);
    if (!wrote) return;

    Emulator emu2;
    EmulatorConfig cfg2;
    cfg2.type = MachineType::ZX48K;
    cfg2.rewind_buffer_frames = 0;
    emu2.init(cfg2);

    bool loaded = emu2.load_szx(path);
    std::remove(path.c_str());
    check("SNAPSAVE-SZX-RT-48K-02", "Emulator::load_szx() accepts the saved 48K file", loaded);
    if (!loaded) return;

    Z80Registers r2 = emu2.cpu().get_registers();
    bool regs_ok = r2.AF==regs.AF && r2.BC==regs.BC && r2.HL==regs.HL
        && r2.SP==regs.SP && r2.PC==regs.PC && r2.IFF1==regs.IFF1 && r2.halted==regs.halted;
    check("SNAPSAVE-SZX-RT-48K-REGS",
          "register set round-trips through save()->file->Emulator::load_szx() for 48K",
          regs_ok, fmt("AF %04X/%04X PC %04X/%04X", r2.AF, regs.AF, r2.PC, regs.PC));

    bool ram_ok = true;
    for (int bank : {0, 2, 5}) {
        for (int half = 0; half < 2 && ram_ok; ++half) {
            const uint8_t* p = emu2.ram().page_ptr(static_cast<uint16_t>(bank * 2 + half));
            for (int i = 0; i < 8192; ++i) {
                if (p[i] != static_cast<uint8_t>(0x40 + bank * 5 + half * 2 + i)) { ram_ok = false; break; }
            }
        }
    }
    check("SNAPSAVE-SZX-RT-48K-RAM",
          "banks 0/2/5 (48K's real RAM) round-trip byte-for-byte via ZXSTRAMPAGE",
          ram_ok);

    // Bank 1 was never saved (48K page set is {0,2,5} only). load_szx()
    // re-runs init() (which zero-fills RAM) before applying the
    // snapshot's RAMP chunks, so bank 1 must read back as all-zero — if
    // the {0,1,2}-first-N-banks bug this test guards against were
    // present, chPageNo=1's payload would carry emu1's distinctive bank-1
    // pattern (set above) and land right back in physical bank 1, making
    // this assertion fail.
    bool bank1_untouched = true;
    for (int half = 0; half < 2 && bank1_untouched; ++half) {
        const uint8_t* p = emu2.ram().page_ptr(static_cast<uint16_t>(1 * 2 + half));
        for (int i = 0; i < 8192; ++i) {
            if (p[i] != 0x00) { bank1_untouched = false; break; }
        }
    }
    check("SNAPSAVE-SZX-RT-48K-BANK1-UNTOUCHED",
          "bank 1 (not part of a 48K's RAM) is never written by load_szx() "
          "— reads back as the re-initialisation's all-zero fill, not the "
          "distinctive pattern emu1's physical bank 1 was seeded with",
          bank1_untouched);

    bool border_ok = emu2.ula().get_border() == 6;
    check("SNAPSAVE-SZX-RT-48K-BORDER",
          "border colour round-trips via ZXSTSPECREGS.chFe for 48K",
          border_ok, fmt("border=%d (want 6)", emu2.ula().get_border()));
}

// ── LOADER-REINIT — every snapshot/NEX loader re-initialises first ────────
//
// GH #239. load_nex / load_sna / load_szx / load_z80 each return the machine
// to its power-on state before applying the file, "regardless of whether the
// emulator was already running or freshly started" (Emulator::load_nex). They
// do it with an in-place init(config_) — they used to call the in-place
// Emulator::reset(), removed by GH #239; the init() declaration says why a
// loader cannot cold-boot itself. Nothing pinned it: every other loader row
// loads into a freshly initialised machine, where the re-initialisation is a
// no-op, and deleting it from any loader left the whole unit suite green.
//
// It is reachable on a RUNNING machine in the product: Play RZX Recording...
// (File menu) calls load_rzx() on the live machine, and an RZX with an
// embedded snapshot goes through load_sna() / load_szx().
//
// Each row dirties RAM the file does not carry, then loads. init() zero-fills
// RAM, so that RAM can only read back zero if the loader re-initialised.
// Mutation-tested: deleting init(config_) from load_sna / load_szx /
// load_z80 turns exactly that loader's row red.

namespace {

EmulatorConfig reinit_cfg(MachineType t) {
    EmulatorConfig c;
    c.type = t;
    c.rewind_buffer_frames = 0;
    return c;
}

/// Fill physical 8K pages [first, first+count) with `v`.
void fill_pages(Emulator& emu, int first, int count, uint8_t v) {
    for (int pg = first; pg < first + count; ++pg)
        std::fill(emu.ram().page_ptr(static_cast<uint16_t>(pg)),
                  emu.ram().page_ptr(static_cast<uint16_t>(pg)) + 8192, v);
}

/// Number of non-zero bytes in physical 8K pages [first, first+count).
int nonzero_bytes(Emulator& emu, int first, int count) {
    int n = 0;
    for (int pg = first; pg < first + count; ++pg) {
        const uint8_t* p = emu.ram().page_ptr(static_cast<uint16_t>(pg));
        for (int i = 0; i < 8192; ++i) n += p[i] != 0;
    }
    return n;
}

/// A 48K machine with recognisable RAM and a runnable PC, the source of the
/// SNA / SZX / Z80 fixtures.
void make_48k_source(Emulator& src) {
    src.init(reinit_cfg(MachineType::ZX48K));
    for (uint16_t a = 0x4000; a != 0x0000; ++a)
        src.mmu().write(a, static_cast<uint8_t>(a ^ (a >> 8)));
    Z80Registers r = src.cpu().get_registers();
    r.PC = 0x8000; r.SP = 0xFF00; r.IFF1 = r.IFF2 = 0; r.IM = 1;
    src.cpu().set_registers(r);
}

/// A minimal version-1, uncompressed .z80 of `src`'s 48K RAM (the canonical
/// .z80 FAQ layout: 30-byte header, PC at offset 6 non-zero, flags1 bit 5
/// clear = uncompressed, then 0x4000-0xFFFF verbatim).
std::vector<uint8_t> make_z80_v1(Emulator& src) {
    std::vector<uint8_t> f(30, 0);
    const Z80Registers r = src.cpu().get_registers();
    f[6] = static_cast<uint8_t>(r.PC); f[7] = static_cast<uint8_t>(r.PC >> 8);
    f[8] = static_cast<uint8_t>(r.SP); f[9] = static_cast<uint8_t>(r.SP >> 8);
    f[12] = 0x00;                                   // border 0, uncompressed
    f[29] = 0x01;                                   // IM 1
    for (uint32_t a = 0x4000; a <= 0xFFFF; ++a)
        f.push_back(src.mmu().read(static_cast<uint16_t>(a)));
    return f;
}

/// Load `bytes` through `load` into a DIRTY 48K machine and report how much of
/// bank 1 (physical pages 2/3 — RAM a 48K snapshot never carries) survived.
template <class Load>
bool reinit_48k_row(const char* id, const char* desc,
                    const std::vector<uint8_t>& bytes, Load load) {
    std::string path;
    if (bytes.empty() || !write_temp_file(bytes, path)) {
        check(id, desc, false, "fixture could not be written");
        return false;
    }
    Emulator dst;
    dst.init(reinit_cfg(MachineType::ZX48K));
    for (int i = 0; i < 3; ++i) dst.run_frame();        // a running machine
    fill_pages(dst, 2, 2, 0xC3);                        // dirt the file lacks
    const int dirt_before = nonzero_bytes(dst, 2, 2);
    const bool loaded = load(dst, path);
    std::remove(path.c_str());
    const int dirt_after = nonzero_bytes(dst, 2, 2);
    check(id, desc, loaded && dirt_before == 16384 && dirt_after == 0,
          fmt("loaded=%d bank-1 non-zero bytes before=%d after=%d (want 16384, 0)",
              loaded ? 1 : 0, dirt_before, dirt_after));
    return loaded;
}

}  // namespace

static void test_loader_reinit() {
    set_group("LOADER-REINIT");

    Emulator src;
    make_48k_source(src);

    reinit_48k_row("LOADER-REINIT-SNA",
                   "load_sna() re-initialises a running machine before applying "
                   "the snapshot: RAM the .sna does not carry reads back zero",
                   SnaSaver::save(src),
                   [](Emulator& e, const std::string& p) { return e.load_sna(p); });

    const auto szx = SzxSaver::save(src);
    reinit_48k_row("LOADER-REINIT-SZX",
                   "load_szx() re-initialises a running machine before applying "
                   "the snapshot: RAM the .szx does not carry reads back zero",
                   szx.ok ? szx.data : std::vector<uint8_t>{},
                   [](Emulator& e, const std::string& p) { return e.load_szx(p); });

    reinit_48k_row("LOADER-REINIT-Z80",
                   "load_z80() re-initialises a running machine before applying "
                   "the snapshot: RAM the .z80 does not carry reads back zero",
                   make_z80_v1(src),
                   [](Emulator& e, const std::string& p) { return e.load_z80(p); });

    // load_nex() has the same contract; its row is LOADER-REINIT-NEX in
    // nex_loader_test, because NexSaver writes EVERY RAM bank into the file,
    // so a NEX round-tripped through it carries no RAM to leave dirty.
}

// SNAPSAVE-SNA — the .sna saver, per machine type (GH #274). SnaSaver used to
// write the 48K form for EVERY machine and exit 0: on a Next that silently
// dropped 700+ KB of RAM, the NextREGs and every Next video layer; on a 128K or
// a +3 it dropped five banks and the paging register. The form now follows the
// machine, and a machine neither form can describe is refused loudly.
//
// THE ORACLE IS SnaLoader, deliberately. The saver is written to be its exact
// inverse, so the rows that matter here are ROUND TRIPS that compare what the
// old code silently dropped — all eight banks, the paging register, PC/SP — and
// not file sizes or header fields alone, which is what a test could check while
// passing the very bug this closes. The two forms' offsets ARE checked from the
// raw bytes as well, because a loader-only round trip cannot catch a wrong
// offset both sides agree on.
//
// BOTH SIDES OF EVERY BOUNDARY: each machine that saves has a row proving it
// round-trips, and each refusal has a row proving it refuses with a reason.
//
// No VHDL citation: this is a host-side FILE FORMAT boundary, not hardware. The
// one hardware fact it leans on — port 0x1FFD bit 0 is +3 special paging and
// bit 2 the ROM-high bit — is Mmu's own (map_plus3_bank(), rebuild_rom_slots()).
namespace {

/// Fill every 16K bank 0-7 with a per-bank recognisable pattern.
void fill_all_banks(Emulator& emu) {
    for (int bank = 0; bank < 8; ++bank)
        for (int half = 0; half < 2; ++half) {
            uint8_t* p = emu.ram().page_ptr(static_cast<uint16_t>(bank * 2 + half));
            for (int i = 0; i < 8192; ++i)
                p[i] = static_cast<uint8_t>(bank * 31 + half * 7 + i * 3);
        }
}

/// All 128 KB of RAM, bank 0 first — bank N's 16K block starts at N * 16384.
/// Taken from the SOURCE machine AFTER the save, so the 48K form's destructive
/// PC push at SP-2 is part of what the round trip has to reproduce rather than
/// something the comparison has to be told to ignore.
std::vector<uint8_t> capture_banks(Emulator& emu) {
    std::vector<uint8_t> out(8 * 16384);
    for (int pg = 0; pg < 16; ++pg)
        std::copy(emu.ram().page_ptr(static_cast<uint16_t>(pg)),
                  emu.ram().page_ptr(static_cast<uint16_t>(pg)) + 8192,
                  out.begin() + pg * 8192);
    return out;
}

/// True when each of `banks` matches `want` byte for byte in `emu`.
/// `first_bad` names the first bank that does not, or -1.
bool banks_match(const std::vector<uint8_t>& want, Emulator& emu,
                 const std::vector<int>& banks, int& first_bad) {
    first_bad = -1;
    for (int bank : banks)
        for (int half = 0; half < 2; ++half) {
            const uint8_t* p = emu.ram().page_ptr(static_cast<uint16_t>(bank * 2 + half));
            const uint8_t* w = want.data() + bank * 16384 + half * 8192;
            for (int i = 0; i < 8192; ++i)
                if (p[i] != w[i]) { first_bad = bank; return false; }
        }
    return true;
}

const std::vector<int> ALL_EIGHT_BANKS{0, 1, 2, 3, 4, 5, 6, 7};

/// Recognisable register state, with IFF1 == IFF2 because the SNA format has
/// ONE interrupt-enable bit (header byte 19 bit 2) and SnaLoader restores both
/// from it — a source machine with IFF1 != IFF2 could not round-trip for a
/// reason that is the format's, not the saver's.
Z80Registers marked_regs(Emulator& emu, uint16_t pc, uint16_t sp) {
    Z80Registers r = emu.cpu().get_registers();
    r.AF = 0x1234; r.BC = 0x5678; r.DE = 0x9ABC; r.HL = 0xDEF0;
    r.AF2 = 0x0FED; r.BC2 = 0xCBA9; r.DE2 = 0x8765; r.HL2 = 0x4321;
    r.IX = 0x1357; r.IY = 0x2468;
    r.PC = pc; r.SP = sp;
    r.I = 0x3F; r.R = 0x29; r.IM = 2;
    r.IFF1 = 1; r.IFF2 = 1; r.halted = false;
    return r;
}

/// Everything about a machine an SNA is meant to bring back.
struct SnaState {
    uint16_t AF, BC, DE, HL, AF2, BC2, DE2, HL2, IX, IY, PC, SP;
    uint8_t  I, R, IM, IFF1, IFF2, border, port_7ffd;
};

SnaState sna_state(Emulator& emu) {
    const Z80Registers r = emu.cpu().get_registers();
    return SnaState{r.AF, r.BC, r.DE, r.HL, r.AF2, r.BC2, r.DE2, r.HL2,
                    r.IX, r.IY, r.PC, r.SP,
                    r.I, r.R, r.IM, r.IFF1, r.IFF2,
                    static_cast<uint8_t>(emu.ula().get_border() & 0x07),
                    emu.mmu().port_7ffd()};
}

bool same_cpu_and_border(const SnaState& a, const SnaState& b) {
    return a.AF == b.AF && a.BC == b.BC && a.DE == b.DE && a.HL == b.HL
        && a.AF2 == b.AF2 && a.BC2 == b.BC2 && a.DE2 == b.DE2 && a.HL2 == b.HL2
        && a.IX == b.IX && a.IY == b.IY && a.PC == b.PC && a.SP == b.SP
        && a.I == b.I && a.R == b.R && a.IM == b.IM
        && a.IFF1 == b.IFF1 && a.IFF2 == b.IFF2 && a.border == b.border;
}

}  // namespace

static void test_snapsave_sna_machine_boundary() {
    set_group("SNAPSAVE-SNA");

    constexpr size_t SNA_48K_SIZE  = 49179;    // 27 + 49152
    constexpr size_t SNA_128K_SIZE = 131103;   // + 4 + 5 * 16384
    constexpr size_t SNA_128K_DUP  = 147487;   // + 4 + 6 * 16384

    // ── NEXT: refused ─────────────────────────────────────────────────
    {
        Emulator emu;
        emu.init(reinit_cfg(MachineType::ZXN_ISSUE2));

        // The 48K form carries PC on the STACK, so it writes two bytes at
        // SP-2. A refusal must happen BEFORE that: a save that says no must not
        // have modified the machine on its way out. SP is put where the mapping
        // makes writable RAM and the two bytes below it seeded, so the push is
        // observable if it happens.
        emu.cpu().set_registers(marked_regs(emu, 0x8000, 0x9000));
        emu.mmu().write(0x8FFE, 0xA5);
        emu.mmu().write(0x8FFF, 0x5A);

        std::string error;
        const std::vector<uint8_t> sna = SnaSaver::save(emu, &error);

        check("SNAPSAVE-SNA-REFUSED-NEXT",
              "SnaSaver::save() refuses a Next outright: no data, plus an error "
              "that names the machine and points at '.jns'",
              sna.empty() && !error.empty()
                  && error.find(".jns") != std::string::npos
                  && error.find("Next") != std::string::npos,
              fmt("size=%zu error='%s'", sna.size(), error.c_str()));

        check("SNAPSAVE-SNA-REFUSED-NO-PUSH",
              "the refused save left the machine untouched — it never reached "
              "the 48K form's destructive PC push at SP-2",
              emu.mmu().read(0x8FFE) == 0xA5 && emu.mmu().read(0x8FFF) == 0x5A,
              fmt("[8FFE]=%02X [8FFF]=%02X (want A5 5A)",
                  emu.mmu().read(0x8FFE), emu.mmu().read(0x8FFF)));

        // The unchecked CPU-view entry point that used to be asserted here is
        // GONE with its only caller. It existed for the RZX recorder's Next
        // embed, and RZX now REFUSES on a Next (GH #274, owner decision
        // 2026-09-26 — the format carries a 48K/128K/+3 snapshot plus an input
        // log of values without ports, so a Next recording is either lossy or
        // desynchronised). Nothing wants a lossy dump of a machine the format
        // cannot describe, and there is no route to one:
        // emulator_boot_test EB-52 asserts the refusal.
    }

    // ── 48K: the 48K form, and it round-trips ─────────────────────────
    {
        Emulator src;
        src.init(reinit_cfg(MachineType::ZX48K));
        fill_all_banks(src);
        src.cpu().set_registers(marked_regs(src, 0x8123, 0xBF00));
        src.port().out(0x00FE, 0x03);          // border 3
        const SnaState before = sna_state(src);

        std::string error;
        const std::vector<uint8_t> sna = SnaSaver::save(src, &error);
        const std::vector<uint8_t> want = capture_banks(src);   // push included
        check("SNAPSAVE-SNA-48K-FORM",
              "a 48K saves the 48K form: exactly 49179 bytes, no error, and the "
              "header's SP is the pushed SP-2 with PC on the stack there",
              sna.size() == SNA_48K_SIZE && error.empty()
                  && static_cast<uint16_t>(sna[23] | (sna[24] << 8)) == 0xBEFE
                  && sna[26] == 3,
              fmt("size=%zu hdr_sp=%04X border=%u err='%s'", sna.size(),
                  sna.size() > 24 ? (sna[23] | (sna[24] << 8)) : 0,
                  sna.size() > 26 ? sna[26] : 0, error.c_str()));

        std::string path;
        if (sna.size() == SNA_48K_SIZE && write_temp_file(sna, path)) {
            Emulator dst;
            dst.init(reinit_cfg(MachineType::ZX48K));
            for (int i = 0; i < 3; ++i) dst.run_frame();     // a dirty machine
            fill_pages(dst, 0, 16, 0x5C);
            const bool loaded = dst.load_sna(path);
            std::remove(path.c_str());
            const SnaState after = sna_state(dst);
            // Banks 5, 2, 0 are the 48K machine's RAM and must come back byte-
            // exact — INCLUDING the two bytes the format's PC push wrote at
            // SP-2, which is why the expectation is the source's RAM after the
            // save. The 48K form carries no other bank, so only these three are
            // compared (LOADER-REINIT-SNA pins that bank 1 reads back zero).
            int  bad    = -1;
            const bool ram_ok = banks_match(want, dst, {0, 2, 5}, bad);
            check("SNAPSAVE-SNA-48K-ROUNDTRIP",
                  "a 48K .sna loads back into a dirty 48K with banks 5, 2 and 0 "
                  "byte-exact and every register, PC, SP and the border restored",
                  loaded && ram_ok && same_cpu_and_border(before, after),
                  fmt("loaded=%d first_bad_bank=%d pc=%04X/%04X sp=%04X/%04X "
                      "border=%u/%u im=%u/%u",
                      loaded ? 1 : 0, bad, before.PC, after.PC, before.SP, after.SP,
                      before.border, after.border, before.IM, after.IM));
        } else {
            check("SNAPSAVE-SNA-48K-ROUNDTRIP", "a 48K .sna loads back into a dirty 48K",
                  false, "fixture could not be written");
        }
    }

    // ── 128K: the 128K form, and it round-trips ALL EIGHT BANKS ───────
    // This is the row the old saver could not have passed: it wrote 49179
    // bytes for this machine, so five banks and the paging register were
    // simply absent from the file.
    {
        Emulator src;
        src.init(reinit_cfg(MachineType::ZX128K));
        fill_all_banks(src);
        // Bank 3 at 0xC000, ROM 1, the SHADOW screen selected: three separate
        // 0x7FFD fields, so a saver that dropped or masked the byte cannot
        // pass. Bit 5 (paging lock) is deliberately clear — it would stop the
        // loader paging on restore.
        src.port().out(0x7FFD, 0x1B);
        src.cpu().set_registers(marked_regs(src, 0x7654, 0xC800));
        src.port().out(0x00FE, 0x06);          // border 6
        const SnaState before = sna_state(src);
        const uint8_t  stack_lo = src.mmu().read(0xC7FE);
        const uint8_t  stack_hi = src.mmu().read(0xC7FF);

        std::string error;
        const std::vector<uint8_t> sna = SnaSaver::save(src, &error);
        const std::vector<uint8_t> want = capture_banks(src);
        check("SNAPSAVE-SNA-128K-FORM",
              "a 128K saves the 128K form: 131103 bytes, and the extended header "
              "at offset 49179 carries PC and the real port 0x7FFD",
              sna.size() == SNA_128K_SIZE && error.empty()
                  && static_cast<uint16_t>(sna[49179] | (sna[49180] << 8)) == 0x7654
                  && sna[49181] == 0x1B && sna[49182] == 0,
              fmt("size=%zu ext_pc=%04X ext_7ffd=%02X trdos=%u err='%s'", sna.size(),
                  sna.size() > 49180 ? (sna[49179] | (sna[49180] << 8)) : 0,
                  sna.size() > 49181 ? sna[49181] : 0,
                  sna.size() > 49182 ? sna[49182] : 0, error.c_str()));

        // The 128K form puts PC in the extended header, so unlike the 48K form
        // it must NOT push: the header's SP is the real SP and the guest's
        // stack is untouched. A saver that shared the 48K path would fail both.
        check("SNAPSAVE-SNA-128K-NO-STACK-CLOBBER",
              "the 128K form writes the REAL SP and leaves the guest stack "
              "alone — no PC is pushed at SP-2",
              sna.size() == SNA_128K_SIZE
                  && static_cast<uint16_t>(sna[23] | (sna[24] << 8)) == 0xC800
                  && src.mmu().read(0xC7FE) == stack_lo
                  && src.mmu().read(0xC7FF) == stack_hi,
              fmt("hdr_sp=%04X (want C800) stack=%02X%02X (want %02X%02X)",
                  sna.size() > 24 ? (sna[23] | (sna[24] << 8)) : 0,
                  src.mmu().read(0xC7FE), src.mmu().read(0xC7FF), stack_lo, stack_hi));

        std::string path;
        if (sna.size() == SNA_128K_SIZE && write_temp_file(sna, path)) {
            Emulator dst;
            dst.init(reinit_cfg(MachineType::ZX128K));
            for (int i = 0; i < 3; ++i) dst.run_frame();
            fill_pages(dst, 0, 16, 0x5C);        // dirt in every bank
            const bool loaded = dst.load_sna(path);
            std::remove(path.c_str());
            int  bad    = -1;
            const bool ram_ok = banks_match(want, dst, ALL_EIGHT_BANKS, bad);
            const SnaState after = sna_state(dst);
            check("SNAPSAVE-SNA-128K-ROUNDTRIP",
                  "a 128K .sna loads back with ALL EIGHT banks byte-exact, the "
                  "0x7FFD paging register, and every register, PC, SP and border",
                  loaded && ram_ok && after.port_7ffd == 0x1B
                      && same_cpu_and_border(before, after),
                  fmt("loaded=%d first_bad_bank=%d 7ffd=%02X/%02X pc=%04X/%04X "
                      "sp=%04X/%04X border=%u/%u",
                      loaded ? 1 : 0, bad, before.port_7ffd, after.port_7ffd,
                      before.PC, after.PC, before.SP, after.SP,
                      before.border, after.border));
        } else {
            check("SNAPSAVE-SNA-128K-ROUNDTRIP", "a 128K .sna loads back with all eight banks",
                  false, "fixture could not be written");
        }
    }

    // ── 128K with bank 5 paged at 0xC000: SIX remaining banks ─────────
    // The file's three named blocks are banks 5, 2 and the paged bank. When
    // the paged bank IS 2 or 5 that set has two members, so six banks remain
    // and the file is 147487 bytes. SnaLoader computes the same skip set from
    // the 0x7FFD byte, so this is the same rule, not a special case — but a
    // saver that hard-coded "five banks" would write a file its own loader
    // then reads short.
    {
        Emulator src;
        src.init(reinit_cfg(MachineType::ZX128K));
        fill_all_banks(src);
        src.port().out(0x7FFD, 0x05);          // bank 5 at 0xC000
        src.cpu().set_registers(marked_regs(src, 0x4242, 0xBFFE));
        std::string error;
        const std::vector<uint8_t> sna = SnaSaver::save(src, &error);
        const std::vector<uint8_t> want = capture_banks(src);
        check("SNAPSAVE-SNA-128K-PAGED-DUP-FORM",
              "a 128K with bank 5 paged at 0xC000 writes the six-remaining-bank "
              "form (147487 bytes), matching SnaLoader's own skip set",
              sna.size() == SNA_128K_DUP && error.empty(),
              fmt("size=%zu (want %zu) err='%s'", sna.size(), SNA_128K_DUP, error.c_str()));

        std::string path;
        if (sna.size() == SNA_128K_DUP && write_temp_file(sna, path)) {
            Emulator dst;
            dst.init(reinit_cfg(MachineType::ZX128K));
            fill_pages(dst, 0, 16, 0x5C);
            const bool loaded = dst.load_sna(path);
            std::remove(path.c_str());
            int bad = -1;
            const bool ram_ok = banks_match(want, dst, ALL_EIGHT_BANKS, bad);
            check("SNAPSAVE-SNA-128K-PAGED-DUP-ROUNDTRIP",
                  "and it round-trips: all eight banks byte-exact with bank 5 "
                  "paged, so the duplicated block is read back consistently",
                  loaded && ram_ok && dst.mmu().port_7ffd() == 0x05,
                  fmt("loaded=%d first_bad_bank=%d 7ffd=%02X",
                      loaded ? 1 : 0, bad, dst.mmu().port_7ffd()));
        } else {
            check("SNAPSAVE-SNA-128K-PAGED-DUP-ROUNDTRIP",
                  "a 147487-byte .sna round-trips", false, "fixture could not be written");
        }
    }

    // ── +3 in NORMAL paging: saved as a 128K SNA, and round-trips ─────
    {
        Emulator src;
        src.init(reinit_cfg(MachineType::ZX_PLUS3));
        fill_all_banks(src);
        // bit 1: a special-paging config bit, inert while bit 0 is clear
        // (zxnext.vhd:4623-4625). NOT special paging, NOT ROM-high.
        src.port().out(0x1FFD, 0x02);
        src.port().out(0x7FFD, 0x04);          // bank 4 at 0xC000
        src.cpu().set_registers(marked_regs(src, 0x9001, 0xFF00));
        src.port().out(0x00FE, 0x01);
        const SnaState before = sna_state(src);

        std::string error;
        const std::vector<uint8_t> sna = SnaSaver::save(src, &error);
        const std::vector<uint8_t> want = capture_banks(src);
        check("SNAPSAVE-SNA-PLUS3-NORMAL-FORM",
              "a +3 in normal paging saves the 128K form (131103 bytes) — port "
              "0x1FFD bit 3 is the +3 disk motor (zxnext.vhd:3757), which no SNA of "
              "any machine carries",
              sna.size() == SNA_128K_SIZE && error.empty(),
              fmt("size=%zu err='%s'", sna.size(), error.c_str()));

        std::string path;
        if (sna.size() == SNA_128K_SIZE && write_temp_file(sna, path)) {
            Emulator dst;
            dst.init(reinit_cfg(MachineType::ZX_PLUS3));
            fill_pages(dst, 0, 16, 0x5C);
            const bool loaded = dst.load_sna(path);
            std::remove(path.c_str());
            int bad = -1;
            const bool ram_ok = banks_match(want, dst, ALL_EIGHT_BANKS, bad);
            const SnaState after = sna_state(dst);
            check("SNAPSAVE-SNA-PLUS3-ROUNDTRIP",
                  "and it round-trips on a +3: all eight banks, 0x7FFD, the "
                  "registers, PC, SP and the border",
                  loaded && ram_ok && after.port_7ffd == 0x04
                      && same_cpu_and_border(before, after),
                  fmt("loaded=%d first_bad_bank=%d 7ffd=%02X/%02X pc=%04X/%04X",
                      loaded ? 1 : 0, bad, before.port_7ffd, after.port_7ffd,
                      before.PC, after.PC));
        } else {
            check("SNAPSAVE-SNA-PLUS3-ROUNDTRIP", "a +3 .sna round-trips",
                  false, "fixture could not be written");
        }
    }

    // ── EXTENDED PAGING (port 0xDFFD): refused, on both forms ─────────
    // The review case. `port_7ffd_bank` composes bits 6:3 of the bank at
    // 0xC000 from `port_dffd_reg` on every non-Pentagon machine
    // (zxnext.vhd:3763-3766, Mmu::compose_bank_()), and an SNA's extended
    // header carries only 0x7FFD. So the file cannot describe the machine even
    // with every byte right: the MAPPING comes back wrong, and a bank above 7
    // has no block to live in. Before this check the saver wrote the bank
    // `port_7ffd & 7` names — the WRONG bytes for 0xC000 — and exited 0.
    //
    // The marker pair is the reviewer's reproduction: 0xAA into the bank 0x7FFD
    // names, 0xBB into the bank extended paging actually selects. A saver that
    // does not refuse writes 0xAA where the machine has 0xBB.
    {
        Emulator emu;
        emu.init(reinit_cfg(MachineType::ZX128K));
        emu.port().out(0x7FFD, 0x00);          // 0x7FFD names bank 0
        emu.mmu().write(0xC000, 0xAA);
        emu.nextreg().write(0x82, static_cast<uint8_t>(emu.nextreg().cached(0x82) | 0x04));  // GH #325: enable 0xDFFD
        emu.port().out(0xDFFD, 0x01);          // extended paging: bank 8 at 0xC000
        emu.mmu().write(0xC000, 0xBB);
        const uint8_t slot6 = emu.mmu().get_page(6);
        const uint8_t visible = emu.mmu().read(0xC000);

        std::string error;
        const std::vector<uint8_t> sna = SnaSaver::save(emu, &error);
        check("SNAPSAVE-SNA-128K-DFFD-REFUSED",
              "a 128K with extended paging active is refused: 0x7FFD alone cannot "
              "name the bank at 0xC000, so no file is written at all",
              sna.empty() && error.find("EXTENDED PAGING") != std::string::npos
                  && error.find(".jns") != std::string::npos,
              fmt("size=%zu slot6_page=%u visible@C000=%02X error='%s'",
                  sna.size(), slot6, visible, error.c_str()));

        // The fixture has to actually move the window, or the row above proves
        // nothing: page 16 is bank 8, the bank 0x7FFD cannot name.
        check("SNAPSAVE-SNA-128K-DFFD-MOVED-WINDOW",
              "and the fixture really did move the window out of 0x7FFD's reach: "
              "slot 6 holds bank 8 and 0xC000 reads the byte written after the switch",
              slot6 == 16 && visible == 0xBB,
              fmt("slot6_page=%u (want 16) visible=%02X (want BB)", slot6, visible));

        // The message must NOT send the user to '.szx': ZXSTSPECREGS has
        // ch7ffd and ch1ffd and no field for 0xDFFD, so `.szx` cannot carry
        // this state either (SzxSaver::SpecRegs). Only `.jns` can.
        check("SNAPSAVE-SNA-128K-DFFD-NOT-SZX",
              "the refusal does not recommend '.szx', which has no 0xDFFD field "
              "and could not carry this state either",
              error.find("'.szx' has no") != std::string::npos
                  || error.find(".szx has no") != std::string::npos,
              fmt("error='%s'", error.c_str()));
    }

    // The OTHER side of that axis: an EXPLICIT port 0xDFFD = 0 — written, not
    // merely left at its reset value — still saves and still round-trips, so
    // the refusal is the state and not the mere existence of the port.
    {
        Emulator src;
        src.init(reinit_cfg(MachineType::ZX128K));
        fill_all_banks(src);
        src.port().out(0xDFFD, 0x00);
        src.port().out(0x7FFD, 0x06);          // bank 6 at 0xC000
        src.cpu().set_registers(marked_regs(src, 0x8080, 0xBFF0));
        const SnaState before = sna_state(src);

        std::string error;
        const std::vector<uint8_t> sna = SnaSaver::save(src, &error);
        const std::vector<uint8_t> want = capture_banks(src);
        std::string path;
        bool loaded = false, ram_ok = false;
        int  bad = -1;
        SnaState after{};
        if (sna.size() == SNA_128K_SIZE && write_temp_file(sna, path)) {
            Emulator dst;
            dst.init(reinit_cfg(MachineType::ZX128K));
            fill_pages(dst, 0, 16, 0x5C);
            loaded = dst.load_sna(path);
            std::remove(path.c_str());
            ram_ok = banks_match(want, dst, ALL_EIGHT_BANKS, bad);
            after = sna_state(dst);
        }
        check("SNAPSAVE-SNA-128K-DFFD-ZERO-SAVES",
              "a 128K with port 0xDFFD explicitly 0 still saves the 128K form and "
              "round-trips all eight banks, 0x7FFD and the registers",
              sna.size() == SNA_128K_SIZE && error.empty() && loaded && ram_ok
                  && after.port_7ffd == 0x06 && same_cpu_and_border(before, after),
              fmt("size=%zu err='%s' loaded=%d first_bad_bank=%d 7ffd=%02X/%02X",
                  sna.size(), error.c_str(), loaded ? 1 : 0, bad,
                  before.port_7ffd, after.port_7ffd));
    }

    // The 48K form has the same exposure and the same answer: its third block
    // ALWAYS reloads into bank 0, so bank 0 is the only thing it can honestly
    // have at 0xC000 — whatever moved the window.
    {
        Emulator emu;
        emu.init(reinit_cfg(MachineType::ZX48K));
        emu.nextreg().write(0x82, static_cast<uint8_t>(emu.nextreg().cached(0x82) | 0x04));  // GH #325: enable 0xDFFD
        emu.port().out(0xDFFD, 0x01);
        const uint8_t slot6 = emu.mmu().get_page(6);
        std::string error;
        const std::vector<uint8_t> sna = SnaSaver::save(emu, &error);
        // MEASURED, not assumed: port 0xDFFD is live on `--machine 48k` once
        // NR 0x82 bit 2 enables it (GH #325; off by default there) —
        // compose_bank_() does not branch on machine type, only on Pentagon
        // mode — so slot 6 really does move to page 16 (bank 8) here, and the
        // refusal is asserted unconditionally rather than "if it moved".
        check("SNAPSAVE-SNA-48K-DFFD-REFUSED",
              "a 48K is exposed the same way and refused the same way: port 0xDFFD "
              "moves 0xC000 to bank 8, which the 48K form's third block — always "
              "reloaded as bank 0 — cannot describe",
              slot6 == 16 && sna.empty()
                  && error.find("0x4000-0xFFFF") != std::string::npos,
              fmt("slot6_page=%u (want 16) size=%zu error='%s'",
                  slot6, sna.size(), error.c_str()));
    }

    // The OTHER half of the same predicate: the window at 0x4000/0x8000. Those
    // two blocks are DEFINED as banks 5 and 2, and the Next MMU registers
    // (NR 0x50-0x57) are not gated on machine type — the VHDL writes MMU<i> on
    // `nr_mmu_we` whatever NR 0x03 says (zxnext.vhd:4686) — so a program on a
    // 128K can move them. Then the file's second block is not bank 2 and the
    // mapping cannot be reconstructed, exactly as with extended paging.
    {
        Emulator emu;
        emu.init(reinit_cfg(MachineType::ZX128K));
        emu.nextreg().write(0x54, 20);         // slot 4 (0x8000) -> physical page 20
        const uint8_t slot4 = emu.mmu().get_page(4);
        std::string error;
        const std::vector<uint8_t> sna = SnaSaver::save(emu, &error);
        check("SNAPSAVE-SNA-128K-SLOT-REMAP-REFUSED",
              "a 128K whose 0x8000 window an NR 0x50-0x57 write moved off bank 2 is "
              "refused: the form's second block can only reload as bank 2",
              slot4 == 20 && sna.empty()
                  && error.find("0x4000-0xFFFF") != std::string::npos,
              fmt("slot4_page=%u (want 20) size=%zu error='%s'",
                  slot4, sna.size(), error.c_str()));
    }

    // The PENTAGON-MODE axis of the same predicate. With NR 0x8F = "10" the
    // bank at 0xC000 composes bits 4:3 from `port_7ffd` bits 7:6 instead of
    // from `port_dffd_reg` (zxnext.vhd:3764-3765, `Mmu::compose_bank_()`'s
    // pentagon branch). The predicate catches it for the same reason it catches
    // extended paging — it compares the WINDOW, not the mechanism — and this
    // row is here so that is verified rather than reasoned about.
    {
        Emulator emu;
        emu.init(reinit_cfg(MachineType::ZX128K));
        emu.mmu().write_nr_8f(0x02);           // Pentagon mapping mode
        emu.port().out(0x7FFD, 0x40);          // bits 7:6 = 01 -> bank 8, low bits 0
        const uint8_t slot6 = emu.mmu().get_page(6);
        std::string error;
        const std::vector<uint8_t> sna = SnaSaver::save(emu, &error);
        check("SNAPSAVE-SNA-128K-PENTAGON-REFUSED",
              "Pentagon mapping mode composes the bank at 0xC000 from 0x7FFD bits "
              "7:6, which the format's 3-bit field cannot name, and is refused by "
              "the same window check — mechanism-independent by construction",
              emu.mmu().pentagon_en() && slot6 == 16 && sna.empty()
                  && error.find("0x4000-0xFFFF") != std::string::npos,
              fmt("pentagon_en=%d slot6_page=%u (want 16) size=%zu error='%s'",
                  emu.mmu().pentagon_en() ? 1 : 0, slot6, sna.size(), error.c_str()));
    }

    // And its other side: Pentagon mode with the extra bits CLEAR still saves,
    // so the refusal is the state and not the mode.
    {
        Emulator src;
        src.init(reinit_cfg(MachineType::ZX128K));
        fill_all_banks(src);
        src.mmu().write_nr_8f(0x02);
        src.port().out(0x7FFD, 0x02);          // bank 2 at 0xC000, extra bits 0
        src.cpu().set_registers(marked_regs(src, 0x9100, 0xBF00));
        std::string error;
        const std::vector<uint8_t> sna = SnaSaver::save(src, &error);
        const std::vector<uint8_t> want = capture_banks(src);
        std::string path;
        bool loaded = false, ram_ok = false;
        int  bad = -1;
        // Bank 2 paged at 0xC000 is the six-remaining-bank form, so this also
        // exercises that arithmetic under Pentagon composition.
        if (sna.size() == SNA_128K_DUP && write_temp_file(sna, path)) {
            Emulator dst;
            dst.init(reinit_cfg(MachineType::ZX128K));
            fill_pages(dst, 0, 16, 0x5C);
            loaded = dst.load_sna(path);
            std::remove(path.c_str());
            ram_ok = banks_match(want, dst, ALL_EIGHT_BANKS, bad);
        }
        check("SNAPSAVE-SNA-128K-PENTAGON-CLEAR-SAVES",
              "Pentagon mode with 0x7FFD bits 7:6 clear still saves and round-trips "
              "all eight banks — the refusal is the window, not the mapping mode",
              sna.size() == SNA_128K_DUP && error.empty() && loaded && ram_ok,
              fmt("size=%zu (want %zu) err='%s' loaded=%d first_bad_bank=%d",
                  sna.size(), SNA_128K_DUP, error.c_str(), loaded ? 1 : 0, bad));
    }

    // ── +3 states the format cannot describe: refused ─────────────────
    {
        Emulator emu;
        emu.init(reinit_cfg(MachineType::ZX_PLUS3));
        emu.port().out(0x1FFD, 0x01);          // special paging: 4 RAM banks, no ROM
        std::string error;
        const std::vector<uint8_t> sna = SnaSaver::save(emu, &error);
        check("SNAPSAVE-SNA-PLUS3-SPECIAL-REFUSED",
              "a +3 in SPECIAL PAGING is refused: the format's three blocks are "
              "banks 5, 2 and the paged bank, which is not that layout at all",
              sna.empty() && error.find("SPECIAL PAGING") != std::string::npos
                  && error.find(".szx") != std::string::npos,
              fmt("size=%zu 1ffd=%02X error='%s'", sna.size(), emu.mmu().port_1ffd(),
                  error.c_str()));
    }
    {
        Emulator emu;
        emu.init(reinit_cfg(MachineType::ZX_PLUS3));
        emu.port().out(0x1FFD, 0x04);          // ROM-high: ROM 2 or 3 paged
        std::string error;
        const std::vector<uint8_t> sna = SnaSaver::save(emu, &error);
        check("SNAPSAVE-SNA-PLUS3-ROMHIGH-REFUSED",
              "a +3 with ROM 2 or 3 paged is refused: the format carries only "
              "0x7FFD bit 4, so it would come back on a different ROM",
              sna.empty() && error.find("ROM 2 or ROM 3") != std::string::npos
                  && error.find(".szx") != std::string::npos,
              fmt("size=%zu 1ffd=%02X error='%s'", sna.size(), emu.mmu().port_1ffd(),
                  error.c_str()));
    }
}

// SNAPSAVE-SZX-AY — GH #484: the .szx saver writes the ZXSTAY ('AY\0\0')
// chunk. Oracle: libspectrum 1.5.0 szx.c write_ay_chunk() (18 bytes: chFlags,
// chCurrentRegister, chAyRegs[16]; written for every machine with the AY
// capability, 128K/+2A/+3/Pentagon, never for a 48K) and read_ay_chunk().
static uint8_t ay_test_value(int r) {
    // Distinct per register, and legal for the narrow ones (R1/3/5/13 are 4 bits,
    // R6/8-10 5 bits), so the chip stores exactly what was written.
    const bool wide = (r == 0 || r == 2 || r == 4 || r == 7 || r == 12 || r == 14 || r == 15);
    return static_cast<uint8_t>((r + 1) | (wide ? 0x40 : 0));
}

static void ay_test_program(Emulator& emu, uint8_t selected) {
    for (int r = 0; r < 16; ++r) {
        emu.port().out(0xFFFD, static_cast<uint8_t>(r));
        emu.port().out(0xBFFD, ay_test_value(r));
    }
    emu.port().out(0xFFFD, selected);
}

// The payload offset of the first chunk with `id` (4 chars), or -1; counts
// every chunk with that id in *count.
static long szx_find_chunk(const std::vector<uint8_t>& b, const char* id, int* count) {
    long found = -1;
    int n = 0;
    size_t pos = 8;
    while (pos + 8 <= b.size()) {
        const uint32_t sz = ru32le(b, pos + 4);
        if (std::memcmp(&b[pos], id, 4) == 0) { if (found < 0) found = static_cast<long>(pos + 8); ++n; }
        pos += 8 + sz;
    }
    if (count) *count = n;
    return found;
}

static bool ay_chunk_matches(const std::vector<uint8_t>& b, uint8_t selected, std::string& why) {
    int n = 0;
    const long off = szx_find_chunk(b, "AY\0\0", &n);   // 4 bytes compared: id is "AY\0\0"
    if (off < 0 || n != 1) { why = fmt("AY chunks=%d", n); return false; }
    if (ru32le(b, static_cast<size_t>(off) - 4) != 18) { why = "dwSize != 18"; return false; }
    if (b[off] != 0) { why = fmt("chFlags=0x%02X (want 0)", b[off]); return false; }
    if (b[off + 1] != selected) { why = fmt("chCurrentRegister=%u (want %u)", b[off + 1], selected); return false; }
    for (int r = 0; r < 16; ++r)
        if (b[off + 2 + r] != ay_test_value(r)) {
            why = fmt("chAyRegs[%d]=0x%02X (want 0x%02X)", r, b[off + 2 + r], ay_test_value(r));
            return false;
        }
    return true;
}

static void test_snapsave_szx_ay() {
    set_group("SNAPSAVE-SZX-AY");

    // 128K: chunk bytes, then save -> fresh machine -> load.
    {
        Emulator emu1;
        EmulatorConfig cfg;
        cfg.type = MachineType::ZX128K;
        cfg.rewind_buffer_frames = 0;
        emu1.init(cfg);
        ay_test_program(emu1, 9);
        auto res = SzxSaver::save(emu1);
        std::string why;
        check("SNAPSAVE-SZX-AY-CHUNK-128K",
              "a 128K save carries exactly one 18-byte AY chunk: chFlags 0 (no Fuller Box/"
              "Melodik), chCurrentRegister = the selected register, all 16 registers "
              "(libspectrum szx.c write_ay_chunk)",
              res.ok && ay_chunk_matches(res.data, 9, why), why);

        std::string path;
        bool loaded = false;
        Emulator emu2;
        if (res.ok && write_temp_file(res.data, path)) {
            emu2.init(cfg);
            loaded = emu2.load_szx(path);
            std::remove(path.c_str());
        }
        bool regs_ok = loaded;
        std::string bad;
        for (int r = 0; r < 16 && regs_ok; ++r)
            if (emu2.turbosound().ay(0).read_register(static_cast<uint8_t>(r)) != ay_test_value(r)) {
                regs_ok = false;
                bad = fmt("R%d=0x%02X want 0x%02X", r,
                          emu2.turbosound().ay(0).read_register(static_cast<uint8_t>(r)), ay_test_value(r));
            }
        check("SNAPSAVE-SZX-AY-RT-REGS",
              "all 16 AY registers survive save -> .szx -> load into a fresh 128K",
              regs_ok, bad.empty() ? fmt("loaded=%d", loaded) : bad);
        check("SNAPSAVE-SZX-AY-RT-SEL",
              "the selected AY register (9) survives save -> .szx -> load",
              loaded && emu2.turbosound().ay(0).selected_register() == 9,
              fmt("selected=%u", emu2.turbosound().ay(0).selected_register()));
    }

    // +3 and Pentagon 128: same chunk.
    {
        Emulator emu;
        EmulatorConfig cfg;
        cfg.type = MachineType::ZX_PLUS3;
        cfg.rewind_buffer_frames = 0;
        emu.init(cfg);
        ay_test_program(emu, 14);
        auto res = SzxSaver::save(emu);
        std::string why;
        check("SNAPSAVE-SZX-AY-CHUNK-P3",
              "a +3 save (machine id 5) carries the AY chunk with selected register 14",
              res.ok && res.data[6] == 5 && ay_chunk_matches(res.data, 14, why), why);
    }
    {
        Emulator emu;
        EmulatorConfig cfg;
        cfg.type = MachineType::PENTAGON;
        cfg.rewind_buffer_frames = 0;
        emu.init(cfg);
        ay_test_program(emu, 0);
        auto res = SzxSaver::save(emu);
        std::string why;
        check("SNAPSAVE-SZX-AY-CHUNK-PENT",
              "a Pentagon 128 save (machine id 7) carries the AY chunk with selected register 0",
              res.ok && res.data[6] == 7 && ay_chunk_matches(res.data, 0, why), why);
    }

    // 48K: no AY (libspectrum gates the chunk on the AY capability).
    {
        Emulator emu;
        EmulatorConfig cfg;
        cfg.type = MachineType::ZX48K;
        cfg.rewind_buffer_frames = 0;
        emu.init(cfg);
        auto res = SzxSaver::save(emu);
        int n = -1;
        szx_find_chunk(res.data, "AY\0\0", &n);
        check("SNAPSAVE-SZX-AY-NONE-48K",
              "a 48K save carries no AY chunk (libspectrum writes none without the AY capability)",
              res.ok && n == 0, fmt("ok=%d AY chunks=%d", res.ok, n));
    }

    // TurboSound: the chip a classic program reaches (the selected one) is saved.
    {
        Emulator emu;
        EmulatorConfig cfg;
        cfg.type = MachineType::ZX128K;
        cfg.rewind_buffer_frames = 0;
        emu.init(cfg);
        emu.turbosound().set_enabled(true);
        emu.port().out(0xFFFD, 0xFF);                 // select AY#0 (0xFF & 3 = 3)
        emu.port().out(0xFFFD, 0x00);
        emu.port().out(0xBFFD, 0x77);                 // AY#0 R0 = 0x77
        emu.port().out(0xFFFD, 0xFE);                 // select AY#1 (0xFE & 3 = 2)
        ay_test_program(emu, 3);                      // AY#1 gets the test registers
        auto res = SzxSaver::save(emu);
        std::string why;
        check("SNAPSAVE-SZX-AY-TURBOSOUND",
              "with TurboSound on and AY#1 selected, the chunk holds AY#1's registers and "
              "selected register, not AY#0's (the chip ports 0xFFFD/0xBFFD reach)",
              res.ok && ay_chunk_matches(res.data, 3, why), why);
    }
}

static void test_snapsave_nex_roundtrip() {
    set_group("SNAPSAVE-NEX-RT");

    // Next is the format's primary real-world target.
    Emulator emu1;
    EmulatorConfig cfg;
    cfg.type = MachineType::ZXN_ISSUE2;
    cfg.rewind_buffer_frames = 0;
    emu1.init(cfg);

    // Bank 20 mapped contiguously (pages 40/41) at slots 6/7 — the entry
    // point NEX resumes into.
    emu1.mmu().set_page(6, 40);
    emu1.mmu().set_page(7, 41);
    for (int i = 0; i < 8192; ++i) {
        emu1.ram().page_ptr(40)[i] = static_cast<uint8_t>(0x10 + (i & 0xFF));
        emu1.ram().page_ptr(41)[i] = static_cast<uint8_t>(0x20 + (i & 0xFF));
    }

    Z80Registers regs = emu1.cpu().get_registers();
    regs.PC = 0xC100;   // inside the bank-20 window (0xC000-0xFFFF)
    regs.SP = 0xC500;
    emu1.cpu().set_registers(regs);
    emu1.port().out(0x00FE, 0x02);   // border = 2

    auto result = NexSaver::save(emu1);
    check("SNAPSAVE-NEX-RT-00", "NexSaver::save() returns a non-empty buffer",
          !result.data.empty(), fmt("size=%zu", result.data.size()));

    std::string path;
    bool wrote = write_temp_file(result.data, path);
    check("SNAPSAVE-NEX-RT-01", "saved .nex bytes written to disk", wrote);
    if (!wrote) return;

    Emulator emu2;
    EmulatorConfig cfg2;
    cfg2.type = MachineType::ZXN_ISSUE2;
    cfg2.rewind_buffer_frames = 0;
    emu2.init(cfg2);

    bool loaded = emu2.load_nex(path);
    std::remove(path.c_str());
    check("SNAPSAVE-NEX-RT-02", "Emulator::load_nex() accepts the saved file", loaded);
    if (!loaded) return;

    // HONEST LIMITATION (see NexSaver class doc-comment): only PC/SP
    // survive — Emulator::load_nex() re-runs init() before apply(), so every
    // other register is reset-baseline, not the original value.
    Z80Registers r2 = emu2.cpu().get_registers();
    check("SNAPSAVE-NEX-RT-PCSP",
          "PC/SP round-trip through save()->file->Emulator::load_nex() "
          "(the only two registers NEX's header carries)",
          r2.PC == regs.PC && r2.SP == regs.SP,
          fmt("PC %04X/%04X SP %04X/%04X", r2.PC, regs.PC, r2.SP, regs.SP));

    const uint8_t* p6 = emu2.ram().page_ptr(40);
    const uint8_t* p7 = emu2.ram().page_ptr(41);
    bool ram_ok = true;
    for (int i = 0; i < 8192 && ram_ok; ++i) {
        if (p6[i] != static_cast<uint8_t>(0x10 + (i & 0xFF))) ram_ok = false;
        if (p7[i] != static_cast<uint8_t>(0x20 + (i & 0xFF))) ram_ok = false;
    }
    check("SNAPSAVE-NEX-RT-RAM",
          "bank-20 (pages 40/41) content round-trips byte-for-byte through "
          "the .nex bank payload",
          ram_ok);

    // The border does NOT round-trip: the saved file has no loading screen,
    // and the V1.0-V1.2 loader sets the border to 0 (nexload.asm:319) and
    // writes the header border only past `or a:jp z,.skpbmp` on LOADSCR
    // (:424-:425, :512). Measured on the real nexload (GH #454).
    bool border_ok = emu2.ula().get_border() == 0;
    check("SNAPSAVE-NEX-RT-BORDER",
          "border is 0 after reload: a .nex without a loading screen does not "
          "carry the border (nexload.asm:319 sets 0, :424-:425 skip the header value)",
          border_ok, fmt("border=%d (want 0)", emu2.ula().get_border()));

    bool entry_bank_ok = emu2.mmu().get_page(6) == 40 && emu2.mmu().get_page(7) == 41;
    check("SNAPSAVE-NEX-RT-ENTRYBANK",
          "entry_bank re-establishes the CPU-executable mapping at "
          "0xC000-0xFFFF (MMU slots 6/7) in the freshly loaded Emulator",
          entry_bank_ok,
          fmt("slot6=%d slot7=%d (want 40/41)", emu2.mmu().get_page(6), emu2.mmu().get_page(7)));
}


// ── G33 Phase 1 — SA-BYTES tape-SAVE trap (Task 57) ──────────────────
//
// Exercises the full-Emulator tier of the tape-SAVE feature: the trap
// handler itself (TapSaver::handle_sa_bytes_trap) and the run_frame()
// arming gate — --tape-save active + ROM in slot 0 + PC==0x04C2 + the
// 48K SA-BYTES ROM-identity signature (21 3F 05 E5 = LD HL,0x053F /
// PUSH HL, bytes verified against the extracted 48.rom). The identity
// check exists because a plain PC gate fired during an ordinary
// NextZXOS boot and corrupted it (Task 57 review finding); row 03 is
// the discriminative negative: same PC, same ROM-in-slot-0, same armed
// saver, different ROM bytes — trap must NOT fire.
//
// Expected TAP bytes are hand-computed from the TAP container spec
// (LE length = payload+2, flag, payload, XOR checksum), never from
// TapSaver's own output. mkstemp temp files, unlinked per row.

static const uint8_t g33_payload[5] = { 0xDE, 0xAD, 0xBE, 0xEF, 0x01 };
// Hand-computed data block, flag 0xFF:
// checksum FF^DE=0x21 ^AD=0x8C ^BE=0x32 ^EF=0xDD ^01=0xDC.
static const uint8_t g33_expected_block[9] = {
    0x07, 0x00, 0xFF, 0xDE, 0xAD, 0xBE, 0xEF, 0x01, 0xDC,
};

// Shared per-row setup: fresh Emulator, saver armed on a mkstemp path,
// payload at 0x9000, return address 0x8123 planted at SP 0x7FF0, JR $
// (18 FE) at 0x8123 to park the CPU after the trap.
static bool g33_setup(Emulator& emu, char* tmp_path) {
    EmulatorConfig cfg;
    cfg.type = MachineType::ZXN_ISSUE2;
    cfg.rewind_buffer_frames = 0;
    emu.init(cfg);
    int fd = mkstemp(tmp_path);
    if (fd < 0) return false;
    close(fd);
    if (!emu.tap_saver().set_output(tmp_path)) return false;
    for (size_t i = 0; i < sizeof(g33_payload); ++i)
        emu.mmu().write(static_cast<uint16_t>(0x9000 + i), g33_payload[i]);
    emu.mmu().write(0x7FF0, 0x23);   // return address LE @ SP
    emu.mmu().write(0x7FF1, 0x81);
    emu.mmu().write(0x8123, 0x18);   // JR $
    emu.mmu().write(0x8124, 0xFE);
    auto regs = emu.cpu().get_registers();
    regs.AF   = 0xFF00;              // A = flag 0xFF, carry clear
    regs.IX   = 0x9000;
    regs.DE   = 0x0005;
    regs.SP   = 0x7FF0;
    regs.IFF1 = 0;                   // no frame-interrupt redirect
    regs.IFF2 = 0;
    emu.cpu().set_registers(regs);
    return true;
}

static std::vector<uint8_t> g33_read_file(const char* path) {
    std::vector<uint8_t> bytes;
    std::ifstream f(path, std::ios::binary | std::ios::ate);
    if (f) {
        bytes.resize(static_cast<size_t>(f.tellg()));
        f.seekg(0);
        f.read(reinterpret_cast<char*>(bytes.data()),
               static_cast<std::streamsize>(bytes.size()));
    }
    return bytes;
}

static void test_g33_tapesave_trap() {
    set_group("G33-TAPESAVE-TRAP");

    // MMU-G33-TRAP-01 — the trap handler itself, called directly:
    // reads A/IX/DE, appends the hand-computed TAP block, and exits with
    // the LD-BYTES-trap return mechanics (IX advanced, DE=0, carry set,
    // return address popped into PC, SP+=2).
    {
        Emulator emu;
        char tmp_path[] = "/tmp/jnext-mmu-int-tapesave-XXXXXX";
        bool ok = g33_setup(emu, tmp_path);
        bool handled = ok && emu.tap_saver().handle_sa_bytes_trap(emu);
        auto file = g33_read_file(tmp_path);
        auto regs = emu.cpu().get_registers();
        bool file_ok = file.size() == sizeof(g33_expected_block) &&
                       std::memcmp(file.data(), g33_expected_block,
                                   sizeof(g33_expected_block)) == 0;
        bool regs_ok = regs.PC == 0x8123 && regs.SP == 0x7FF2 &&
                       regs.IX == 0x9005 && regs.DE == 0x0000 &&
                       (regs.AF & 0x0001) != 0;
        check("MMU-G33-TRAP-01",
              "handle_sa_bytes_trap: A/IX/DE -> hand-computed TAP block on "
              "file; exit state PC=popped ret, SP+=2, IX+=DE, DE=0, carry set "
              "(mirrors the LD-BYTES trap return mechanics)",
              ok && handled && file_ok && regs_ok,
              fmt("ok=%d handled=%d file_size=%zu file_ok=%d PC=0x%04X SP=0x%04X "
                  "IX=0x%04X DE=0x%04X carry=%d",
                  static_cast<int>(ok), static_cast<int>(handled), file.size(),
                  static_cast<int>(file_ok), regs.PC, regs.SP, regs.IX, regs.DE,
                  static_cast<int>(regs.AF & 1)));
        unlink(tmp_path);
    }

    // MMU-G33-TRAP-02 — run_frame() gate, positive: slot-0 ROM carries
    // the genuine SA-BYTES prologue at 0x04C2 (boot-ROM overlay used as
    // the controllable ROM image; is_slot_rom(0) holds at reset). With
    // PC=0x04C2 the trap must fire exactly once and park at the ret.
    {
        Emulator emu;
        char tmp_path[] = "/tmp/jnext-mmu-int-tapesave-XXXXXX";
        bool ok = g33_setup(emu, tmp_path);
        std::vector<uint8_t> fake_rom(0x2000, 0x00);
        fake_rom[0x04C2] = 0x21; fake_rom[0x04C3] = 0x3F;   // LD HL,0x053F
        fake_rom[0x04C4] = 0x05; fake_rom[0x04C5] = 0xE5;   // PUSH HL
        emu.mmu().set_boot_rom(fake_rom.data(), fake_rom.size());
        emu.mmu().set_boot_rom_enabled(true);
        auto regs = emu.cpu().get_registers();
        regs.PC = TapSaver::SA_BYTES_ADDR;
        emu.cpu().set_registers(regs);
        emu.run_frame();
        auto file = g33_read_file(tmp_path);
        auto post = emu.cpu().get_registers();
        bool file_ok = file.size() == sizeof(g33_expected_block) &&
                       std::memcmp(file.data(), g33_expected_block,
                                   sizeof(g33_expected_block)) == 0;
        check("MMU-G33-TRAP-02",
              "run_frame gate positive: SA-BYTES signature in slot-0 ROM + "
              "PC=0x04C2 + armed saver -> trap fires once, block on file, "
              "CPU parked at popped return address",
              ok && emu.tap_saver().blocks_written() == 1 && file_ok &&
                  post.PC == 0x8123,
              fmt("ok=%d blocks=%zu file_size=%zu file_ok=%d PC=0x%04X",
                  static_cast<int>(ok), emu.tap_saver().blocks_written(),
                  file.size(), static_cast<int>(file_ok), post.PC));
        unlink(tmp_path);
    }

    // MMU-G33-TRAP-03 — run_frame() gate negative (the NextZXOS-boot
    // false-fire class): everything identical to row 02 EXCEPT the ROM
    // bytes at 0x04C2 are not the SA-BYTES prologue (JR $ here — any
    // non-48K ROM). The trap must NOT fire: zero blocks, empty file,
    // and the CPU actually executes the ROM code at 0x04C2.
    {
        Emulator emu;
        char tmp_path[] = "/tmp/jnext-mmu-int-tapesave-XXXXXX";
        bool ok = g33_setup(emu, tmp_path);
        std::vector<uint8_t> fake_rom(0x2000, 0x00);
        fake_rom[0x04C2] = 0x18; fake_rom[0x04C3] = 0xFE;   // JR $
        emu.mmu().set_boot_rom(fake_rom.data(), fake_rom.size());
        emu.mmu().set_boot_rom_enabled(true);
        auto regs = emu.cpu().get_registers();
        regs.PC = TapSaver::SA_BYTES_ADDR;
        emu.cpu().set_registers(regs);
        emu.run_frame();
        auto file = g33_read_file(tmp_path);
        auto post = emu.cpu().get_registers();
        check("MMU-G33-TRAP-03",
              "run_frame gate negative: non-48K ROM bytes at 0x04C2 with the "
              "saver armed and PC=0x04C2 -> trap does NOT fire (zero blocks, "
              "empty file, CPU executes the real ROM code) — the ungated trap "
              "corrupted a plain NextZXOS boot (Task 57 review)",
              ok && emu.tap_saver().blocks_written() == 0 && file.empty() &&
                  post.PC == TapSaver::SA_BYTES_ADDR,
              fmt("ok=%d blocks=%zu file_size=%zu PC=0x%04X",
                  static_cast<int>(ok), emu.tap_saver().blocks_written(),
                  file.size(), post.PC));
        unlink(tmp_path);
    }
}


// ── G12-TAG: an attribute write is tagged with ITS OWN beam position ────
//
// GH #278 WP4d review round 1. The attribute mux (G12, Nirvana class) tags
// every write to the attribute plane with the beam line and column it landed
// at, so the ULA shows the new byte from the right scanline. A CPU write states
// its exact position (fuse_z80_writebyte -> Mmu::attr_mux_set_write_pos) and
// every other writer — the DMA, a tape loader's trap, the debugger's poke —
// takes the coarse one, the line Emulator::on_scanline() is on, at column 0.
//
// THE DEFECT these rows pin: the CPU's position used to outlive its write. It
// was cleared only by the NEXT write that reached the attribute plane, so after
// a CPU write anywhere else the next NON-CPU attribute write was tagged with that
// CPU write's line and column instead of its own: a DMA transfer at line 150,
// after a CALL's push at line 20, recoloured the cell from line 21.
//
// The scene: a CPU write to 0x9000 late in raw line vblank_top+20 (so both its
// line and its column are wrong for anything later), the machine paused at line
// 150, and then the writer under test puts NEW into attribute byte 448 (column 0
// of character row 14 = framebuffer rows 144..151). The row reads the mux back:
// the first framebuffer row whose column-0 fetch sees NEW must be 150.
// G12-TAG-04/05 are the IDENTITY half: a CPU write still carries its own line
// and its own column.

namespace {

constexpr uint16_t G12TAG_OFF  = 14 * 32;   // column 0, character row 14
constexpr uint8_t  G12TAG_BASE = 0x38;
constexpr uint8_t  G12TAG_NEW  = 0x07;
constexpr int      G12TAG_ROW  = 150;

// Returns false if the machine did not pause where the scene needs it.
bool g12tag_scene(Emulator& emu) {
    build_next_emulator(emu);
    // 8000: JR $          — the parked loop.
    // 8100: LD A,0x55 ; LD (0x9000),A ; JR $   — one CPU write, not an attribute.
    const uint8_t park[] = {0x18, 0xFE};
    const uint8_t cpuw[] = {0x3E, 0x55, 0x32, 0x00, 0x90, 0x18, 0xFE};
    for (size_t i = 0; i < sizeof(park); ++i) emu.mmu().write(static_cast<uint16_t>(0x8000 + i), park[i]);
    for (size_t i = 0; i < sizeof(cpuw); ++i) emu.mmu().write(static_cast<uint16_t>(0x8100 + i), cpuw[i]);
    emu.mmu().write(0x5800 + G12TAG_OFF, G12TAG_BASE);
    auto regs = emu.cpu().get_registers();
    regs.PC = 0x8000; regs.SP = 0xFF00; regs.IFF1 = 0; regs.IFF2 = 0;
    emu.cpu().set_registers(regs);
    emu.run_frame();                                        // settle

    const uint64_t fs  = emu.current_frame_cycle();
    const uint64_t mcl = emu.timing().master_cycles_per_line;
    const int      vbt = emu.video_timing().vblank_top();
    // GH #278 WP4c retired DebugState::active(); the window's arm is now a
    // client's arm plus its live raster (as WP4c re-pinned every such row).
    emu.debug_state().set_clients_attached(true);
    emu.debug_state().set_live_raster(true);
    // Late in raw line vbt+20: the CPU write lands at about 3/4 of the line.
    emu.debug_state().run_to_cycle(fs + static_cast<uint64_t>(vbt + 20) * mcl + mcl * 3 / 4);
    emu.run_frame();
    regs = emu.cpu().get_registers();
    regs.PC = 0x8100;
    emu.cpu().set_registers(regs);
    emu.debug_state().run_to_cycle(fs + static_cast<uint64_t>(vbt + G12TAG_ROW) * mcl + 300);
    emu.run_frame();
    emu.snapshot_raster();
    return emu.debug_state().paused() &&
           static_cast<int>(emu.paused_vc()) - vbt == G12TAG_ROW &&
           emu.mmu().read(0x9000) == 0x55;
}

// The first framebuffer row whose column-0 fetch resolves attribute byte
// G12TAG_OFF to `value` (the renderer's own rewind/apply walk), or -1.
int g12tag_first_row(Emulator& emu, uint8_t value) {
    Mmu& mmu = emu.mmu();
    mmu.attr_mux_rewind_to_baseline();
    int found = -1;
    for (int row = 0; row < 256 && found < 0; ++row) {
        mmu.attr_mux_apply_line(row);
        if (mmu.attr_mux5().current(G12TAG_OFF) == value) found = row;
    }
    mmu.attr_mux_flush_remaining();
    return found;
}


// GH #305 — the CPU write tag at every CPU speed. The beam runs on the master
// clock whatever NR 0x07 says (zxula_timing.vhd:318-341, i_CLK_7), and bank 5
// is a dual-port BRAM the ULA reads on its own port (zxnext.vhd:6562-6578), so
// the expected row is the master-clock one: (landing cycle - frame start) /
// master_cycles_per_line - vblank_top. It is derived from the clock, never
// from derive_hc_vc(). The pre-fix tag divided the CPU T-state counter by the
// 3.5 MHz line length, so at divisor d it put a write at line ~ d * (true
// line), modulo the frame: each stimulus line is one where that is a
// DIFFERENT on-screen row (the failure message prints the row it gave).
//
// Prepares an emulator parked at 0x8000 with `LD (attr),A ; JR $` at 0x8200.
void g12tag_prepare(Emulator& emu) {
    build_next_emulator(emu);
    const uint8_t park[] = {0x18, 0xFE};
    const uint16_t dst = 0x5800 + G12TAG_OFF;
    const uint8_t ld[] = {0x32, static_cast<uint8_t>(dst & 0xFF),
                          static_cast<uint8_t>(dst >> 8), 0x18, 0xFE};  // LD (dst),A
    for (size_t i = 0; i < sizeof(park); ++i) emu.mmu().write(static_cast<uint16_t>(0x8000 + i), park[i]);
    for (size_t i = 0; i < sizeof(ld); ++i) emu.mmu().write(static_cast<uint16_t>(0x8200 + i), ld[i]);
    emu.mmu().write(dst, G12TAG_BASE);
    auto regs = emu.cpu().get_registers();
    regs.PC = 0x8000; regs.SP = 0xFF00; regs.IFF1 = 0; regs.IFF2 = 0;
    regs.AF = static_cast<uint16_t>(G12TAG_NEW << 8);
    emu.cpu().set_registers(regs);
}

// Single-steps the parked JR $ to the last boundary before `offset` master
// cycles from the start of raw line vbt+ROW, then runs LD (attr),A there. The
// instruction starts less than one loop pass before `offset` and (the rows
// assert it) ends after it. Returns the
// first row that sees NEW; `at_rel` / `end_rel` are the cycles it began and
// ended on, relative to the line start.
int g12tag_run_at(Emulator& emu, int64_t offset, int64_t& at_rel, int64_t& end_rel) {
    const uint64_t fs  = emu.current_frame_cycle();
    const uint64_t mcl = emu.timing().master_cycles_per_line;
    const int      vbt = emu.video_timing().vblank_top();
    const uint64_t line_start = fs + static_cast<uint64_t>(vbt + G12TAG_ROW) * mcl;
    emu.debug_state().set_clients_attached(true);
    emu.debug_state().set_live_raster(true);
    const int64_t d    = emu.clock().cpu_divisor();
    const int64_t goal = static_cast<int64_t>(line_start) + offset;
    emu.debug_state().run_to_cycle(static_cast<uint64_t>(goal - 40 * d));
    emu.run_frame();
    // One JR $ step measures the loop's length L (28 MHz adds wait states).
    const int64_t t0 = static_cast<int64_t>(emu.clock().get());
    emu.execute_single_instruction();
    const int64_t L = static_cast<int64_t>(emu.clock().get()) - t0;
    while (static_cast<int64_t>(emu.clock().get()) + L < goal)
        emu.execute_single_instruction();
    const uint64_t at = emu.clock().get();
    auto regs = emu.cpu().get_registers();
    regs.PC = 0x8200;
    emu.cpu().set_registers(regs);
    emu.execute_single_instruction();
    at_rel  = static_cast<int64_t>(at) - static_cast<int64_t>(line_start);
    end_rel = static_cast<int64_t>(emu.clock().get()) - static_cast<int64_t>(line_start);
    return g12tag_first_row(emu, G12TAG_NEW);
}

}  // namespace

static void test_g12_attribute_write_tags() {
    set_group("G12-TAG");

    // G12-TAG-01 — the DMA (dma_.write_memory -> Mmu::write), programmed
    // through its register protocol exactly as dma_test's G23 rows do.
    {
        Emulator emu;
        const bool scene = g12tag_scene(emu);
        emu.mmu().write(0x9100, G12TAG_NEW);                // the DMA's source byte
        Dma& d = emu.dma();
        auto w = [&](uint8_t v) { d.write(v, false); };
        const uint16_t dst = 0x5800 + G12TAG_OFF;
        w(0x7D); w(0x00); w(0x91); w(0x01); w(0x00);        // R0: A=0x9100, len 1
        w(0x14); w(0x10);                                   // R1/R2: memory, increment
        w(0xAD); w(dst & 0xFF); w(dst >> 8);                // R4: continuous, B=dst
        w(0xCF); w(0x87);                                   // LOAD, ENABLE
        emu.execute_single_instruction();
        const int row = g12tag_first_row(emu, G12TAG_NEW);
        check("G12-TAG-01",
              "a DMA write to an attribute, after a CPU write elsewhere in the frame, "
              "is tagged with the DMA's own line (visible from row 150, not 21)",
              scene && emu.mmu().read(dst) == G12TAG_NEW && row == G12TAG_ROW,
              fmt("scene=%d byte=0x%02X first row=%d (want %d)", int(scene),
                  emu.mmu().read(dst), row, G12TAG_ROW));
    }

    // G12-TAG-02 — the debugger backend's poke(Cpu) (Mmu::write, §4.2a).
    {
        Emulator emu;
        const bool scene = g12tag_scene(emu);
        jnext::dbg::Debugger dbg(emu);
        const uint8_t v = G12TAG_NEW;
        const auto r = dbg.poke(1, jnext::dbg::MemSpace::cpu(), 0x5800 + G12TAG_OFF, 1, &v);
        const int row = g12tag_first_row(emu, G12TAG_NEW);
        check("G12-TAG-02",
              "the debugger's poke(Cpu) to an attribute is tagged with the current line",
              scene && r.status == jnext::dbg::Result::Ok && row == G12TAG_ROW,
              fmt("scene=%d first row=%d (want %d)", int(scene), row, G12TAG_ROW));
    }

    // G12-TAG-03 — a tape loader: the LD-BYTES fast-load trap
    // (TapLoader::handle_ld_bytes_trap -> Mmu::write), loading one data byte.
    {
        Emulator emu;
        const bool scene = g12tag_scene(emu);
        char path[] = "/tmp/jnext_g12tag_XXXXXX";
        const int fd = mkstemp(path);
        bool loaded = false, trapped = false;
        if (fd >= 0) {
            const uint8_t tap[] = {0x03, 0x00, 0xFF, G12TAG_NEW,
                                   static_cast<uint8_t>(0xFF ^ G12TAG_NEW)};
            loaded = write(fd, tap, sizeof(tap)) == static_cast<ssize_t>(sizeof(tap));
            close(fd);
            TapLoader tl;
            loaded = loaded && tl.load(path);
            emu.mmu().write(0xFF00, 0x00);                  // the trap's return address
            emu.mmu().write(0xFF01, 0x80);
            auto regs = emu.cpu().get_registers();
            regs.AF2 = static_cast<uint16_t>((0xFF << 8) | 0x01);  // LD-BREAK: A' = flag, F' carry = LOAD
            regs.IX = 0x5800 + G12TAG_OFF;
            regs.DE = 1;
            regs.SP = 0xFF00;
            emu.cpu().set_registers(regs);
            trapped = loaded && tl.handle_ld_bytes_trap(emu);
            std::remove(path);
        }
        const int row = g12tag_first_row(emu, G12TAG_NEW);
        check("G12-TAG-03",
              "a tape loader's LD-BYTES trap writing an attribute is tagged with the "
              "current line",
              scene && trapped && emu.mmu().read(0x5800 + G12TAG_OFF) == G12TAG_NEW &&
                  row == G12TAG_ROW,
              fmt("scene=%d trapped=%d first row=%d (want %d)", int(scene), int(trapped),
                  row, G12TAG_ROW));
    }

    // G12-TAG-04 — IDENTITY: a CPU write is still tagged with its OWN position.
    // The instruction starts in raw line vbt+149 and its write lands just past
    // the start of line vbt+150, so the coarse tag (on_scanline, still 149 when
    // the instruction began) and the true one differ by a line: a CPU write that
    // lost its position would show from row 149.
    {
        Emulator emu;
        build_next_emulator(emu);
        const uint8_t park[] = {0x18, 0xFE};
        const uint16_t dst = 0x5800 + G12TAG_OFF;
        const uint8_t ld[] = {0x32, static_cast<uint8_t>(dst & 0xFF),
                              static_cast<uint8_t>(dst >> 8), 0x18, 0xFE};  // LD (dst),A
        for (size_t i = 0; i < sizeof(park); ++i) emu.mmu().write(static_cast<uint16_t>(0x8000 + i), park[i]);
        for (size_t i = 0; i < sizeof(ld); ++i) emu.mmu().write(static_cast<uint16_t>(0x8200 + i), ld[i]);
        emu.mmu().write(dst, G12TAG_BASE);
        auto regs = emu.cpu().get_registers();
        regs.PC = 0x8000; regs.SP = 0xFF00; regs.IFF1 = 0; regs.IFF2 = 0;
        regs.AF = static_cast<uint16_t>(G12TAG_NEW << 8);
        emu.cpu().set_registers(regs);
        emu.run_frame();
        const uint64_t fs  = emu.current_frame_cycle();
        const uint64_t mcl = emu.timing().master_cycles_per_line;
        const int      vbt = emu.video_timing().vblank_top();
        const uint64_t line_start = fs + static_cast<uint64_t>(vbt + G12TAG_ROW) * mcl;
        emu.debug_state().set_clients_attached(true);   // was set_active(true): WP4c
        emu.debug_state().set_live_raster(true);
        emu.debug_state().run_to_cycle(line_start - 100);
        emu.run_frame();
        const uint64_t at = emu.clock().get();
        regs = emu.cpu().get_registers();
        regs.PC = 0x8200;
        emu.cpu().set_registers(regs);
        emu.execute_single_instruction();                   // LD (dst),A: 13 T = 104 cycles
        const int row = g12tag_first_row(emu, G12TAG_NEW);
        check("G12-TAG-04",
              "a CPU attribute write that straddles a line start is tagged with the line "
              "it LANDED on, not the line its instruction began in",
              at < line_start && at + 104 > line_start && emu.mmu().read(dst) == G12TAG_NEW &&
                  row == G12TAG_ROW,
              fmt("start %lld cycles before the line, first row=%d (want %d)",
                  static_cast<long long>(line_start) - static_cast<long long>(at), row,
                  G12TAG_ROW));
    }

    // G12-TAG-05 — IDENTITY, the column half: a CPU write late in line 150
    // (after column 0's fetch at c_min_hactive, attribute_mux.h) keeps its OWN
    // column, so column 0 only sees it from the NEXT line, 151. A CPU write
    // that lost its column (the coarse hc 0) would show from 150.
    {
        Emulator emu;
        build_next_emulator(emu);
        const uint8_t park[] = {0x18, 0xFE};
        const uint16_t dst = 0x5800 + G12TAG_OFF;
        const uint8_t ld[] = {0x32, static_cast<uint8_t>(dst & 0xFF),
                              static_cast<uint8_t>(dst >> 8), 0x18, 0xFE};  // LD (dst),A
        for (size_t i = 0; i < sizeof(park); ++i) emu.mmu().write(static_cast<uint16_t>(0x8000 + i), park[i]);
        for (size_t i = 0; i < sizeof(ld); ++i) emu.mmu().write(static_cast<uint16_t>(0x8200 + i), ld[i]);
        emu.mmu().write(dst, G12TAG_BASE);
        auto regs = emu.cpu().get_registers();
        regs.PC = 0x8000; regs.SP = 0xFF00; regs.IFF1 = 0; regs.IFF2 = 0;
        regs.AF = static_cast<uint16_t>(G12TAG_NEW << 8);
        emu.cpu().set_registers(regs);
        emu.run_frame();
        const uint64_t fs  = emu.current_frame_cycle();
        const uint64_t mcl = emu.timing().master_cycles_per_line;
        const int      vbt = emu.video_timing().vblank_top();
        const uint64_t line_start = fs + static_cast<uint64_t>(vbt + G12TAG_ROW) * mcl;
        emu.debug_state().set_clients_attached(true);   // was set_active(true): WP4c
        emu.debug_state().set_live_raster(true);
        emu.debug_state().run_to_cycle(line_start + mcl * 3 / 4);
        emu.run_frame();
        const uint64_t at = emu.clock().get();
        regs = emu.cpu().get_registers();
        regs.PC = 0x8200;
        emu.cpu().set_registers(regs);
        emu.execute_single_instruction();
        const int row = g12tag_first_row(emu, G12TAG_NEW);
        check("G12-TAG-05",
              "a CPU attribute write late in a line keeps its own column: column 0, "
              "already fetched on that line, shows it from the next line",
              at + 104 < line_start + mcl && emu.mmu().read(dst) == G12TAG_NEW &&
                  row == G12TAG_ROW + 1,
              fmt("first row=%d (want %d)", row, G12TAG_ROW + 1));
    }

    // G12-TAG-06..08 (GH #305) — the same straddle as TAG-04 at 7, 14 and 28 MHz.
    // The instruction (13 CPU T-states) starts just before raw line vbt+150 and
    // lands 4 master cycles into it, so NEW is visible from row 150.
    {
        Emulator emu;
        g12tag_prepare(emu);
        nr_write(emu, 0x07, 0x01);                          // 7 MHz
        emu.run_frame();
        int64_t at = 0, end = 0;
        const int d = emu.clock().cpu_divisor();
        const int row = g12tag_run_at(emu, 0, at, end);
        check("G12-TAG-06",
              "a CPU attribute write at 7 MHz straddling a line start is tagged with the "
              "master-clock line it landed on (the 3.5 MHz formula puts it elsewhere)",
              d == 4 && at < 0 && end > 0 && emu.mmu().read(0x5800 + G12TAG_OFF) == G12TAG_NEW &&
                  row == G12TAG_ROW,
              fmt("divisor=%d start=%lld end=%lld first row=%d (want %d)", d,
                  static_cast<long long>(at), static_cast<long long>(end), row, G12TAG_ROW));
    }
    {
        Emulator emu;
        g12tag_prepare(emu);
        nr_write(emu, 0x07, 0x02);                          // 14 MHz
        emu.run_frame();
        int64_t at = 0, end = 0;
        const int d = emu.clock().cpu_divisor();
        const int row = g12tag_run_at(emu, 0, at, end);
        check("G12-TAG-07",
              "a CPU attribute write at 14 MHz straddling a line start is tagged with the "
              "master-clock line it landed on",
              d == 2 && at < 0 && end > 0 && emu.mmu().read(0x5800 + G12TAG_OFF) == G12TAG_NEW &&
                  row == G12TAG_ROW,
              fmt("divisor=%d start=%lld end=%lld first row=%d (want %d)", d,
                  static_cast<long long>(at), static_cast<long long>(end), row, G12TAG_ROW));
    }
    {
        Emulator emu;
        g12tag_prepare(emu);
        nr_write(emu, 0x07, 0x03);                          // 28 MHz
        emu.run_frame();
        int64_t at = 0, end = 0;
        const int d = emu.clock().cpu_divisor();
        const int row = g12tag_run_at(emu, 0, at, end);
        check("G12-TAG-08",
              "a CPU attribute write at 28 MHz straddling a line start is tagged with the "
              "master-clock line it landed on",
              d == 1 && at < 0 && end > 0 && emu.mmu().read(0x5800 + G12TAG_OFF) == G12TAG_NEW &&
                  row == G12TAG_ROW,
              fmt("divisor=%d start=%lld end=%lld first row=%d (want %d)", d,
                  static_cast<long long>(at), static_cast<long long>(end), row, G12TAG_ROW));
    }

    // G12-TAG-09 — the column half at 28 MHz: a write late in line 150 keeps
    // its own column, so column 0 (fetched earlier in that line) shows it from
    // row 151 (TAG-05's analogue).
    {
        Emulator emu;
        g12tag_prepare(emu);
        nr_write(emu, 0x07, 0x03);
        emu.run_frame();
        int64_t at = 0, end = 0;
        const int64_t mcl = static_cast<int64_t>(emu.timing().master_cycles_per_line);
        const int row = g12tag_run_at(emu, mcl * 3 / 4, at, end);
        check("G12-TAG-09",
              "a CPU attribute write late in a line at 28 MHz keeps its own column: "
              "column 0, already fetched on that line, shows it from the next line",
              emu.clock().cpu_divisor() == 1 && at > 0 && end < mcl &&
                  emu.mmu().read(0x5800 + G12TAG_OFF) == G12TAG_NEW && row == G12TAG_ROW + 1,
              fmt("start=%lld end=%lld first row=%d (want %d)", static_cast<long long>(at),
                  static_cast<long long>(end), row, G12TAG_ROW + 1));
    }

    // G12-TAG-10 — 3.5 MHz switched to 28 MHz mid-frame (around line 100); the
    // counter's unit changes there (rebase_fuse_tstates_), and a write at line
    // 150 of the same frame must still be placed on the master clock.
    {
        Emulator emu;
        g12tag_prepare(emu);
        emu.run_frame();                                    // settle at 3.5 MHz
        const uint64_t fs  = emu.current_frame_cycle();
        const uint64_t mcl = emu.timing().master_cycles_per_line;
        const int      vbt = emu.video_timing().vblank_top();
        emu.debug_state().set_clients_attached(true);
        emu.debug_state().set_live_raster(true);
        emu.debug_state().run_to_cycle(fs + static_cast<uint64_t>(vbt + 100) * mcl);
        emu.run_frame();
        nr_write(emu, 0x07, 0x03);
        emu.execute_single_instruction();                   // commits at the bus-idle edge
        int64_t at = 0, end = 0;
        const int d = emu.clock().cpu_divisor();
        const int row = g12tag_run_at(emu, 0, at, end);
        check("G12-TAG-10",
              "after a 3.5 -> 28 MHz switch mid-frame the CPU attribute write tag follows the "
              "new unit at once",
              d == 1 && at < 0 && end > 0 && emu.mmu().read(0x5800 + G12TAG_OFF) == G12TAG_NEW &&
                  row == G12TAG_ROW,
              fmt("divisor=%d start=%lld end=%lld first row=%d (want %d)", d,
                  static_cast<long long>(at), static_cast<long long>(end), row, G12TAG_ROW));
    }

    // G12-TAG-11 — state saved at 28 MHz and loaded into a fresh machine (which
    // starts at 3.5 MHz): the tag must follow the restored clock.
    {
        Emulator src;
        g12tag_prepare(src);
        nr_write(src, 0x07, 0x03);
        src.run_frame();
        size_t need = 0;
        {
            StateWriter measure(nullptr, 0);
            src.save_state(measure);
            need = measure.position();
        }
        std::vector<uint8_t> blob(need, 0);
        {
            StateWriter w(blob.data(), blob.size());
            src.save_state(w);
        }
        Emulator emu;
        build_next_emulator(emu);
        {
            StateReader r(blob.data(), blob.size());
            emu.load_state(r);
        }
        int64_t at = 0, end = 0;
        const int d = emu.clock().cpu_divisor();
        const int row = g12tag_run_at(emu, 0, at, end);
        check("G12-TAG-11",
              "after a state load at 28 MHz the CPU attribute write tag follows the restored "
              "CPU speed",
              d == 1 && at < 0 && end > 0 && emu.mmu().read(0x5800 + G12TAG_OFF) == G12TAG_NEW &&
                  row == G12TAG_ROW,
              fmt("divisor=%d start=%lld end=%lld first row=%d (want %d)", d,
                  static_cast<long long>(at), static_cast<long long>(end), row, G12TAG_ROW));
    }

    // G12-TAG-12 — a SOFT reset at 28 MHz mid-frame (NR 0x02 bit 0): cpu_speed
    // goes back to 3.5 MHz (zxnext.vhd:5800) while the clock, the frame start
    // and the FUSE counter all keep running (zxula_timing.vhd has no reset), so
    // the counter's unit changes and must be re-derived. Without that the tag
    // uses counter*8 on a counter still in 28 MHz units (row 141 here).
    {
        Emulator emu;
        g12tag_prepare(emu);
        nr_write(emu, 0x07, 0x03);
        emu.run_frame();
        const uint64_t fs  = emu.current_frame_cycle();
        const uint64_t mcl = emu.timing().master_cycles_per_line;
        const int      vbt = emu.video_timing().vblank_top();
        emu.debug_state().set_clients_attached(true);
        emu.debug_state().set_live_raster(true);
        emu.debug_state().run_to_cycle(fs + static_cast<uint64_t>(vbt + 100) * mcl);
        emu.run_frame();
        nr_write(emu, 0x02, 0x01);                          // soft reset
        auto regs = emu.cpu().get_registers();
        regs.PC = 0x8000; regs.SP = 0xFF00; regs.IFF1 = 0; regs.IFF2 = 0;
        regs.AF = static_cast<uint16_t>(G12TAG_NEW << 8);
        emu.cpu().set_registers(regs);
        const int d = emu.clock().cpu_divisor();
        const uint64_t inv_ts  = static_cast<uint64_t>(*fuse_z80_tstates_ptr()) * d;
        const uint64_t inv_clk = emu.clock().get() - emu.current_frame_cycle();
        int64_t at = 0, end = 0;
        const int row = g12tag_run_at(emu, 0, at, end);
        check("G12-TAG-12",
              "after a soft reset at 28 MHz mid-frame the FUSE counter is re-derived for 3.5 MHz "
              "(counter x divisor = clock - frame start, to a whole T-state) and the write tag follows",
              d == 8 && inv_clk >= inv_ts && inv_clk - inv_ts < static_cast<uint64_t>(d) && at < 0 && end > 0 &&
                  emu.mmu().read(0x5800 + G12TAG_OFF) == G12TAG_NEW && row == G12TAG_ROW,
              fmt("divisor=%d counter*div=%llu clock-fs=%llu start=%lld end=%lld first row=%d (want %d)",
                  d, static_cast<unsigned long long>(inv_ts),
                  static_cast<unsigned long long>(inv_clk), static_cast<long long>(at),
                  static_cast<long long>(end), row, G12TAG_ROW));
    }
}

// ── GH #324 -- Pentagon 128 machine type + the 0x1FFD/0x3FFD aliasing of 0x7FFD ──
//
// VHDL: typ_sel 100 decodes to machine_type_128 (zxnext.vhd:5751), so a
// Pentagon is the 128K family on every ROM/paging axis (:2997-3007).
// NR 0x8F selects the Pentagon 512/1024 mapping (:3764-3801).
static bool boot_machine(Emulator& emu, MachineType t) {
    EmulatorConfig cfg;
    cfg.type = t;
    cfg.rewind_buffer_frames = 0;
    return emu.init(cfg);
}

static void test_gh324_pentagon_paging() {
    set_group("PENT-PAGING");

    {
        Emulator emu;
        boot_machine(emu, MachineType::PENTAGON);
        emu.port().out(0x7FFD, 0x10);
        const bool ok = emu.mmu().machine_type() == MachineType::PENTAGON &&
                        emu.mmu().current_sram_rom() == 1 && emu.mmu().sram_rom3();
        check("PENT-09",
              "Pentagon is the 128K family: OUT 0x7FFD 0x10 selects ROM 1 and sram_rom3 "
              "[zxnext.vhd:5751, :2997-3007]",
              ok, fmt("rom=%d rom3=%d", emu.mmu().current_sram_rom(),
                      emu.mmu().sram_rom3() ? 1 : 0));
    }
    {
        Emulator emu;
        boot_machine(emu, MachineType::PENTAGON);
        emu.port().out(0x7FFD, 0x43);
        const uint8_t pg = emu.mmu().get_page(6);
        check("PENT-10",
              "NR 0x8F = 00 (standard): OUT 0x7FFD 0x43 pages bank 3 at 0xC000 "
              "(bits 7:6 ignored) [zxnext.vhd:3764]",
              pg == 6, fmt("slot6 page=%d (exp 6)", pg));
    }
    {
        Emulator emu;
        boot_machine(emu, MachineType::PENTAGON);
        nr_write(emu, 0x8F, 0x02);
        emu.port().out(0x7FFD, 0x43);
        const uint8_t pg = emu.mmu().get_page(6);
        check("PENT-11",
              "NR 0x8F = 02 (Pentagon 512): OUT 0x7FFD 0x43 pages bank 0b01_011 = 11 "
              "(page 22) [zxnext.vhd:3764, :3798]",
              pg == 22, fmt("slot6 page=%d (exp 22)", pg));
    }
    {
        Emulator emu;
        boot_machine(emu, MachineType::PENTAGON);
        nr_write(emu, 0x8F, 0x03);
        emu.port().out(0x7FFD, 0x20);
        const uint8_t first = emu.mmu().get_page(6);
        emu.port().out(0x7FFD, 0x01);
        const uint8_t second = emu.mmu().get_page(6);
        check("PENT-12",
              "NR 0x8F = 03 (Pentagon 1024): OUT 0x7FFD 0x20 pages bank 32 (page 64) and "
              "the lock bit does not lock, so a second write pages bank 1 (page 2) "
              "[zxnext.vhd:3765, :3769, :3801]",
              first == 64 && second == 2, fmt("first=%d (exp 64) second=%d (exp 2)", first, second));
    }

    // PENT-F1-xx: port 0x1FFD / 0x3FFD decode in parallel with 0x7FFD.
    {
        Emulator emu;
        boot_machine(emu, MachineType::PENTAGON);
        emu.port().out(0x1FFD, 0x13);
        const uint8_t pg = emu.mmu().get_page(6);
        check("PENT-F1-01",
              "port_1ffd_io_en = 0 (NR 0x82 bit 3, Pentagon): OUT 0x1FFD 0x13 is a 0x7FFD "
              "write, bank 3 at 0xC000 [zxnext.vhd:2593, :2599]",
              pg == 6, fmt("slot6 page=%d (exp 6)", pg));
    }
    {
        Emulator emu;
        boot_machine(emu, MachineType::ZX_PLUS3);
        nr_write(emu, 0x82, 0xC6);   // 0x1FFD decode off, 0x7FFD on
        emu.port().out(0x1FFD, 0x13);
        const uint8_t pg = emu.mmu().get_page(6);
        check("PENT-F1-02",
              "+3 timing needs A14 = 1 for 0x7FFD: with 0x1FFD disabled, OUT 0x1FFD 0x13 "
              "pages nothing [zxnext.vhd:2593 p3_timing_hw_en term]",
              pg == 0, fmt("slot6 page=%d (exp 0)", pg));
    }
    {
        Emulator emu;
        boot_machine(emu, MachineType::ZX_PLUS3);
        emu.port().out(0x7FFD, 0x01);
        emu.port().out(0x1FFD, 0x04);
        const uint8_t pg = emu.mmu().get_page(6);
        const uint8_t rom = emu.mmu().current_rom_bank();
        check("PENT-F1-03",
              "port_1ffd_io_en = 1 (+3): OUT 0x1FFD 0x04 selects +3 ROM bank 2 and leaves "
              "the 0x7FFD bank alone [zxnext.vhd:2599]",
              rom == 2 && pg == 2 && emu.mmu().port_7ffd() == 0x01,
              fmt("rom=%d slot6 page=%d p7ffd=%02x", rom, pg, emu.mmu().port_7ffd()));
    }
    {
        Emulator emu;
        boot_machine(emu, MachineType::ZX128K);
        nr_write(emu, 0xD8, 0x01);   // FDC trap on
        emu.port().out(0x3FFD, 0x13);
        const uint8_t pg = emu.mmu().get_page(6);
        const uint8_t cap = nr_read(emu, 0xD9);
        const uint8_t cause = nr_read(emu, 0xDA);
        check("PENT-F1-04",
              "128K timing: OUT 0x3FFD 0x13 is both the FDC trap write (NR 0xD9 = 0x13, "
              "cause 11) and a 0x7FFD write (bank 3) [zxnext.vhd:2593, :2601]",
              pg == 6 && cap == 0x13 && (cause & 0x03) == 0x03,
              fmt("slot6 page=%d (exp 6) d9=%02x da=%02x", pg, cap, cause));
    }
}

// ── GH #324 -- Pentagon 128 in the savers + the extended-paging refusal (F3) ──
//
// ZXSTMID_PENTAGON128 = 7 (libspectrum szx.c:41-57; ram_page_set(7) = banks
// 0-7, szx.c:2645). A 128K SNA is the form FUSE reads as Pentagon 128 too.
// F3: an .szx carries banks 0-7, ch7ffd and ch1ffd only, so a map whose 0xC000
// bank is above 7 (port 0xDFFD bits, NR 0x8F Pentagon 512/1024 --
// zxnext.vhd:3763-3766) cannot be described and must be refused.
static void test_gh324_pentagon_savers() {
    set_group("PENT-SAVERS");

    {
        Emulator emu;
        boot_machine(emu, MachineType::PENTAGON);
        const auto r = SzxSaver::save(emu);
        const auto scan = scan_szx_ramp_pages(r.data);
        bool all8 = scan.ok && scan.ramp_chunk_count == 8;
        for (int p = 0; p < 8; ++p) all8 = all8 && scan.page_seen[p];
        check("PENT-14",
              "SzxSaver on PENTAGON writes chMachineId 7 and RAM pages 0-7 "
              "[libspectrum szx.c:41-57, :2645]",
              r.ok && r.data.size() > 8 && r.data[6] == 7 && all8,
              fmt("ok=%d id=%d ramp=%d", r.ok, r.data.size() > 6 ? r.data[6] : -1,
                  scan.ramp_chunk_count));
    }
    {
        Emulator emu;
        boot_machine(emu, MachineType::PENTAGON);
        emu.port().out(0x7FFD, 0x03);   // bank 3 at 0xC000: not 5/2, so no duplicate block
        std::string error;
        const std::vector<uint8_t> sna = SnaSaver::save(emu, &error);
        check("PENT-15",
              "SnaSaver on PENTAGON writes the 128K form (131103 bytes) with the 0x7FFD "
              "byte [SNA 128K layout; FUSE reads it as Pentagon 128]",
              sna.size() == 131103 && sna[49179 + 2] == 0x03,
              fmt("size=%zu 7ffd=%02x error='%s'", sna.size(),
                  sna.size() > 49181 ? sna[49181] : 0, error.c_str()));
    }
    {
        std::vector<uint8_t> szx(8, 0);
        std::memcpy(szx.data(), "ZXST", 4);
        MachineType m_szx7 = MachineType::ZXN_ISSUE2;
        szx[6] = 7;
        const bool a = rzx::snapshot_machine(szx, "szx", m_szx7) && m_szx7 == MachineType::PENTAGON;
        MachineType unused = MachineType::ZXN_ISSUE2;
        szx[6] = 13;
        const bool b = !rzx::snapshot_machine(szx, "szx", unused);   // Pentagon 512 stays unmapped
        std::vector<uint8_t> z80(86, 0);
        z80[30] = 54;   // v3 header
        z80[34] = 9;    // hardware mode: Pentagon (libspectrum z80.c:81)
        MachineType m_z80 = MachineType::ZXN_ISSUE2;
        const bool c = rzx::snapshot_machine(z80, "z80", m_z80) && m_z80 == MachineType::PENTAGON;
        check("PENT-16",
              "rzx::snapshot_machine identifies SZX id 7 and .z80 v3 hardware 9 as PENTAGON; "
              "SZX id 13 (Pentagon 512) stays unrecognised [libspectrum szx.c:41-57, z80.c:81]",
              a && b && c, fmt("szx7=%d szx13_refused=%d z80_9=%d", a, b, c));
    }
    {
        Emulator emu;
        boot_machine(emu, MachineType::ZX128K);
        emu.nextreg().write(0x82, static_cast<uint8_t>(emu.nextreg().cached(0x82) | 0x04));  // GH #325: enable 0xDFFD
        emu.port().out(0xDFFD, 0x01);          // bank 8 at 0xC000
        const auto r = SzxSaver::save(emu);
        check("SZXW-EXT-01",
              "128K with OUT 0xDFFD 0x01 (bank 8 at 0xC000): SzxSaver refuses, naming .jns "
              "[zxnext.vhd:3763-3766]",
              !r.ok && r.data.empty() && r.error.find(".jns") != std::string::npos,
              fmt("ok=%d size=%zu error='%s'", r.ok, r.data.size(), r.error.c_str()));
    }
    {
        Emulator ext;
        boot_machine(ext, MachineType::PENTAGON);
        nr_write(ext, 0x8F, 0x02);
        ext.port().out(0x7FFD, 0x40);          // bank 0b01_000 = 8 at 0xC000
        const auto refused = SzxSaver::save(ext);

        Emulator std_;
        boot_machine(std_, MachineType::PENTAGON);
        std_.port().out(0x7FFD, 0x03);         // standard mapping, bank 3
        const auto saved = SzxSaver::save(std_);
        check("SZXW-EXT-02",
              "PENTAGON with NR 0x8F = 02 and 0x7FFD 0x40 (bank 8): SzxSaver refuses; the "
              "same machine in the standard mapping with bank 3 saves (control) "
              "[zxnext.vhd:3764]",
              !refused.ok && refused.data.empty() && saved.ok && !saved.data.empty(),
              fmt("ext ok=%d std ok=%d", refused.ok, saved.ok));
    }
}

// ── L2LOG-TAG: an SRAM write is logged for Layer 2 with ITS OWN position ──
//
// GH #362. Layer 2 fetches the SRAM bitmap at beam time (layer2.vhd: one pixel
// ahead, hc_eff = hc + 1), so Mmu::write() logs every SRAM store with the beam
// position of the write (sram_beam_log.h). The position comes from the same
// source the VRAM mux uses: a CPU write carries its own (line, hc)
// (attr_mux_set_write_pos), every other writer the coarse one. Bare Mmu, one
// SRAM byte at bank 8 offset 0x0123 (the first 16K of Layer 2 at NR 0x12 = 8).
// The log is read back through SramBeamLog::read(): the value a fetch at
// (line, hc) sees.

namespace {
constexpr uint32_t kL2Sram = 8u * 16384u + 0x0123u;
constexpr int      kL2Origin = 116, kL2Vbt = 32;

struct L2LogBed {
    Ram ram;
    Rom rom;
    Mmu mmu;
    L2LogBed() : ram(), rom(), mmu(ram, rom) {
        mmu.reset();
        ram.write(kL2Sram, 0x11);
        mmu.attr_mux_start_frame(kL2Origin, kL2Vbt);
        mmu.sram_log_arm();
    }
    uint8_t seen(int line, int hc) {
        mmu.attr_mux_rewind_to_baseline();
        mmu.attr_mux_apply_line(line);
        return mmu.sram_log().read(kL2Sram, static_cast<uint16_t>(hc), ram);
    }
    void cpu_write(uint16_t addr, uint8_t v, int line, int hc) {
        mmu.attr_mux_set_write_pos(kL2Vbt + line, hc);
        mmu.write(addr, v);
        mmu.attr_mux_end_write();
    }
};
}  // namespace

static void test_l2log_tags() {
    set_group("L2LOG-TAG");

    // L2LOG-TAG-01 — a CPU write through the Layer 2 write-over path (port
    // 0x123B bit 0; zxnext.vhd:2966-2969) is logged at the CPU's own position.
    {
        L2LogBed b;
        b.mmu.set_l2_port(0x01, 8);
        b.cpu_write(0x0123, 0x22, 50, 200);
        const uint8_t before = b.seen(50, 199), at = b.seen(50, 200);
        check("L2LOG-TAG-01",
              "zxnext.vhd:2966-2969 - a CPU write through the Layer 2 write-over "
              "path is logged at the CPU's own (line, hc)",
              before == 0x11 && at == 0x22,
              fmt("before=0x%02X (want 0x11) at=0x%02X (want 0x22)", before, at));
    }

    // L2LOG-TAG-02 — a CPU write through a normal MMU slot, same.
    {
        L2LogBed b;
        b.mmu.set_page(4, static_cast<uint8_t>(kL2Sram >> 13));
        b.cpu_write(static_cast<uint16_t>(0x8000u + (kL2Sram & 0x1FFFu)), 0x22, 50, 200);
        const uint8_t before = b.seen(50, 199), at = b.seen(50, 200);
        check("L2LOG-TAG-02",
              "layer2.vhd hc_eff = hc + 1 - a CPU write through a normal MMU "
              "slot is logged at the CPU's own (line, hc)",
              before == 0x11 && at == 0x22,
              fmt("before=0x%02X (want 0x11) at=0x%02X (want 0x22)", before, at));
    }

    // L2LOG-TAG-03 — a non-CPU writer (the DMA: dma_.write_memory -> Mmu::write,
    // a loader, a debugger poke) is logged with the coarse (line, hc).
    {
        L2LogBed b;
        b.mmu.set_page(4, static_cast<uint8_t>(kL2Sram >> 13));
        b.mmu.attr_mux_set_current_line(70);
        b.mmu.attr_mux_set_current_hc(40);
        b.mmu.write(static_cast<uint16_t>(0x8000u + (kL2Sram & 0x1FFFu)), 0x33);
        const uint8_t before = b.seen(70, 39), at = b.seen(70, 40);
        check("L2LOG-TAG-03",
              "layer2.vhd hc_eff = hc + 1 - a non-CPU writer (DMA, loader, "
              "debugger) is logged at the coarse (line, hc)",
              before == 0x11 && at == 0x33,
              fmt("before=0x%02X (want 0x11) at=0x%02X (want 0x33)", before, at));
    }

    // L2LOG-TAG-05 — a machine re-initialisation leaves the log off until the
    // next frame starts: a NEX loader writes every bank through Mmu::write()
    // after init() and before frame 1, and with Layer 2 armed each byte used to
    // be logged (+41 MB resident on a Layer 2 loading-screen NEX).
    {
        Emulator emu;
        build_next_emulator(emu);
        emu.mmu().attr_mux_start_frame(kL2Origin, kL2Vbt);
        emu.mmu().sram_log_arm();
        const bool armed = emu.mmu().sram_log().recording();
        build_next_emulator(emu);                       // the re-init a load performs
        emu.mmu().sram_log_arm();                       // port 0x123B handler, mid-load
        const uint16_t a = static_cast<uint16_t>(0x8000u);
        emu.mmu().write(a, 0x5A);
        emu.mmu().write(static_cast<uint16_t>(a + 1), 0x5B);
        const size_t during_load = emu.mmu().sram_log().log_size();
        const bool rec_load = emu.mmu().sram_log().recording();
        emu.mmu().attr_mux_start_frame(kL2Origin, kL2Vbt);   // frame 1 begins
        emu.mmu().sram_log_arm();
        emu.mmu().write(a, 0x5C);
        const size_t in_frame = emu.mmu().sram_log().log_size();
        check("L2LOG-TAG-05",
              "layer2.vhd hc_eff = hc + 1 - after a re-init the SRAM log is off "
              "until the first frame starts (loader writes are not logged), then "
              "records again",
              armed && !rec_load && during_load == 0 && in_frame == 1,
              fmt("armed=%d recording after re-init+arm=%d log size during load=%zu "
                  "(want 0) in frame 1=%zu (want 1)", int(armed), int(rec_load),
                  during_load, in_frame));
    }

    // L2LOG-TAG-06 — the warm start of a Next `--load` is init(), then
    // load_state(), then the loader's bank writes, all before frame 1:
    // load_state() restarts the VRAM mux and must leave the SRAM log off too
    // (Pixel Wheels: +41 MB resident otherwise).
    {
        Emulator src;
        build_next_emulator(src);
        size_t need = 0;
        { StateWriter measure(nullptr, 0); src.save_state(measure); need = measure.position(); }
        std::vector<uint8_t> blob(need, 0);
        { StateWriter w(blob.data(), blob.size()); src.save_state(w); }
        Emulator emu;
        build_next_emulator(emu);
        { StateReader r(blob.data(), blob.size()); emu.load_state(r); }
        emu.mmu().sram_log_arm();                        // port 0x123B handler, mid-load
        emu.mmu().write(0x8000, 0x5A);
        emu.mmu().write(0x8001, 0x5B);
        const size_t during_load = emu.mmu().sram_log().log_size();
        const bool rec_load = emu.mmu().sram_log().recording();
        emu.mmu().attr_mux_start_frame(kL2Origin, kL2Vbt);
        emu.mmu().sram_log_arm();
        emu.mmu().write(0x8000, 0x5C);
        const size_t in_frame = emu.mmu().sram_log().log_size();
        check("L2LOG-TAG-06",
              "layer2.vhd hc_eff = hc + 1 - init() then load_state() (the warm "
              "start of a --load) leaves the SRAM log off until the first frame "
              "starts, then it records again",
              !rec_load && during_load == 0 && in_frame == 1,
              fmt("recording after load_state+arm=%d log size during load=%zu "
                  "(want 0) in frame 1=%zu (want 1)", int(rec_load), during_load, in_frame));
    }

    // L2LOG-TAG-07 — a soft reset (init with preserve_memory) can land in the
    // middle of a frame, and the VHDL keeps SRAM and beam (zxnext.vhd:3905-3911
    // clears only the Layer 2 enable): the log keeps running through it.
    {
        Emulator emu;
        build_next_emulator(emu);
        emu.mmu().attr_mux_start_frame(kL2Origin, kL2Vbt);
        emu.mmu().sram_log_arm();
        emu.mmu().write(0x8000, 0x5A);
        EmulatorConfig cfg;
        cfg.type = MachineType::ZXN_ISSUE2;
        cfg.rewind_buffer_frames = 0;
        emu.init(cfg, /*preserve_memory=*/true);
        const bool rec = emu.mmu().sram_log().recording();
        emu.mmu().write(0x8001, 0x5B);
        const size_t n = emu.mmu().sram_log().log_size();
        check("L2LOG-TAG-07",
              "zxnext.vhd:3905-3911 - a soft reset keeps the SRAM and the beam, so "
              "the SRAM log keeps recording through it",
              rec && n >= 1,
              fmt("recording=%d log size after the reset+write=%zu (want >= 1)", int(rec), n));
    }

    // L2LOG-TAG-04 — a non-CPU write right after a CPU write does not inherit
    // the CPU's position (mirrors G12-TAG-01..03 for the VRAM mux).
    {
        L2LogBed b;
        b.mmu.set_page(4, static_cast<uint8_t>(kL2Sram >> 13));
        const uint16_t cpu = static_cast<uint16_t>(0x8000u + (kL2Sram & 0x1FFFu));
        b.cpu_write(cpu, 0x22, 50, 200);
        b.mmu.attr_mux_set_current_line(70);
        b.mmu.attr_mux_set_current_hc(0);
        b.mmu.write(cpu, 0x33);
        const uint8_t row50 = b.seen(50, 400), row69 = b.seen(69, 400), row70 = b.seen(70, 0);
        check("L2LOG-TAG-04",
              "layer2.vhd hc_eff = hc + 1 - a DMA/debugger write after a CPU "
              "write takes the coarse position, not the CPU's",
              row50 == 0x22 && row69 == 0x22 && row70 == 0x33,
              fmt("row50=0x%02X row69=0x%02X row70=0x%02X (want 22 22 33)",
                  row50, row69, row70));
    }

    // L2LOG-TAG-08 — the log restarts with every frame, and a frame that logs
    // fewer writes than the one before must see none of the earlier frame's
    // entries or slots. A fetch reads the SRAM as it is at its instant
    // (layer2.vhd:177-188) and a frame boundary resets nothing, so a byte the
    // earlier frame wrote reads back what that frame left. Frame 1 writes A
    // twice and B, C once (4 entries, 3 addresses); frame 2 writes A once;
    // frame 3 writes nothing. Coarse tags (line, hc 0); reads at hc 0.
    {
        L2LogBed b;
        b.mmu.set_page(4, static_cast<uint8_t>(kL2Sram >> 13));
        const uint16_t cpu = static_cast<uint16_t>(0x8000u + (kL2Sram & 0x1FFFu));
        const uint32_t sa = kL2Sram, sb = kL2Sram + 1, sc = kL2Sram + 2;
        b.ram.write(sb, 0x21);
        b.ram.write(sc, 0x31);
        auto put = [&](uint16_t addr, uint8_t v, int line) {
            b.mmu.attr_mux_set_current_line(line);
            b.mmu.attr_mux_set_current_hc(0);
            b.mmu.write(addr, v);
        };
        auto at = [&](uint32_t sram, int line) {
            b.mmu.attr_mux_rewind_to_baseline();
            b.mmu.attr_mux_apply_line(line);
            return b.mmu.sram_log().read(sram, 0, b.ram);
        };
        put(cpu, 0x12, 100);
        put(static_cast<uint16_t>(cpu + 1), 0x22, 100);
        put(static_cast<uint16_t>(cpu + 2), 0x32, 100);
        put(cpu, 0x13, 150);
        const size_t n1 = b.mmu.sram_log().log_size();
        const uint8_t a1 = at(sa, 120), b1 = at(sb, 50);
        b.mmu.attr_mux_start_frame(kL2Origin, kL2Vbt);   // frame 2
        b.mmu.sram_log_arm();
        put(cpu, 0x14, 120);
        const size_t n2 = b.mmu.sram_log().log_size();
        const uint8_t a2e = at(sa, 50), a2l = at(sa, 130), b2 = at(sb, 50), c2 = at(sc, 50);
        b.mmu.attr_mux_start_frame(kL2Origin, kL2Vbt);   // frame 3
        b.mmu.sram_log_arm();
        const size_t n3 = b.mmu.sram_log().log_size();
        const bool w3 = b.mmu.sram_log().any_writes();
        const uint8_t a3 = at(sa, 50);
        check("L2LOG-TAG-08",
              "layer2.vhd:177-188 - a fetch reads the SRAM as it is at its instant and "
              "a frame boundary resets nothing: a frame logging fewer writes than the "
              "one before sees only its own, over the bytes the earlier frame left",
              n1 == 4 && a1 == 0x12 && b1 == 0x21 && n2 == 1 && a2e == 0x13
                  && a2l == 0x14 && b2 == 0x22 && c2 == 0x32 && n3 == 0 && !w3
                  && a3 == 0x14,
              fmt("f1: log %zu (4) A@120 %02X (12) B@50 %02X (21); f2: log %zu (1) "
                  "A@50 %02X (13) A@130 %02X (14) B@50 %02X (22) C@50 %02X (32); "
                  "f3: log %zu (0) writes %d (0) A@50 %02X (14)",
                  n1, a1, b1, n2, a2e, a2l, b2, c2, n3, int(w3), a3));
    }

    // L2LOG-TAG-09 — a frame that logs more writes than the log's storage
    // holds: every fetch still reads the last write at or before its instant
    // (layer2.vhd:177-188), and a write chain begun before the storage grew is
    // continued after it. Two 8 KB pages of bank 8 (16 384 addresses) are each
    // written at rows 20 and 40: 32 768 entries and 16 384 addresses, past
    // every doubling of the storage up to that size. Then a re-initialisation
    // frees the log (sram_log_stop()) and the next frame logs 3 writes into new
    // storage: an address the earlier frame wrote and this one does not reads
    // what the earlier frame left.
    {
        L2LogBed b;
        constexpr uint32_t kBase = 16u * 8192u;   // SRAM of pages 16 and 17
        constexpr uint32_t kN = 16384;
        b.mmu.set_page(4, 16);
        b.mmu.set_page(5, 17);
        auto val = [](uint32_t i, uint32_t pass) {   // distinct per pass, varies with i
            return static_cast<uint8_t>(((i ^ (i >> 6) ^ (i >> 12)) & 0x3Fu) | (pass << 6));
        };
        auto put = [&](uint32_t i, uint8_t v, int line) {
            b.mmu.attr_mux_set_current_line(line);
            b.mmu.attr_mux_set_current_hc(0);
            b.mmu.write(static_cast<uint16_t>(0x8000u + i), v);
        };
        for (uint32_t i = 0; i < kN; ++i) b.ram.write(kBase + i, val(i, 0));
        for (uint32_t i = 0; i < kN; ++i) put(i, val(i, 1), 20);
        for (uint32_t i = 0; i < kN; ++i) put(i, val(i, 2), 40);
        const size_t n1 = b.mmu.sram_log().log_size();
        const bool w1 = b.mmu.sram_log().any_writes();
        // One render pass: rewind once, then rows in order (as Renderer does).
        uint32_t bad = 0, first_bad = kN;
        b.mmu.attr_mux_rewind_to_baseline();
        const int rows[3] = {10, 30, 50};
        for (uint32_t r = 0; r < 3; ++r) {
            b.mmu.attr_mux_apply_line(rows[r]);
            for (uint32_t i = 0; i < kN; ++i) {
                if (b.mmu.sram_log().read(kBase + i, 0, b.ram) != val(i, r)) {
                    if (bad++ == 0) first_bad = i;
                }
            }
        }
        b.mmu.sram_log_stop();                            // machine re-initialisation
        const size_t n_stop = b.mmu.sram_log().log_size();
        const bool w_stop = b.mmu.sram_log().any_writes();
        const bool rec_stop = b.mmu.sram_log().recording();
        b.mmu.attr_mux_start_frame(kL2Origin, kL2Vbt);    // the next frame
        b.mmu.sram_log_arm();
        const uint32_t hit[3] = {0, 5000, kN - 1}, miss[3] = {1, 4999, kN - 2};
        for (uint32_t i : hit) put(i, val(i, 3), 60);
        const size_t n2 = b.mmu.sram_log().log_size();
        uint32_t bad2 = 0;
        b.mmu.attr_mux_rewind_to_baseline();
        b.mmu.attr_mux_apply_line(55);
        for (uint32_t k = 0; k < 3; ++k) {
            bad2 += b.mmu.sram_log().read(kBase + hit[k], 0, b.ram) != val(hit[k], 2);
            bad2 += b.mmu.sram_log().read(kBase + miss[k], 0, b.ram) != val(miss[k], 2);
        }
        b.mmu.attr_mux_apply_line(65);
        for (uint32_t k = 0; k < 3; ++k) {
            bad2 += b.mmu.sram_log().read(kBase + hit[k], 0, b.ram) != val(hit[k], 3);
            bad2 += b.mmu.sram_log().read(kBase + miss[k], 0, b.ram) != val(miss[k], 2);
        }
        check("L2LOG-TAG-09",
              "layer2.vhd:177-188 - every fetch reads the last write at or before its "
              "instant however many writes a frame holds (32768 entries, 16384 "
              "addresses), and after a re-init frees the log the next frame records again",
              n1 == 2 * kN && w1 && bad == 0 && n_stop == 0 && !w_stop && !rec_stop
                  && n2 == 3 && bad2 == 0,
              fmt("log %zu (32768) writes %d; wrong reads %u (0, first at %u); after "
                  "stop: log %zu (0) writes %d rec %d; next frame: log %zu (3) wrong %u (0)",
                  n1, int(w1), bad, first_bad, n_stop, int(w_stop), int(rec_stop), n2,
                  bad2));
    }

    // L2LOG-TAG-10 — render passes interleaved with writes in one frame: a
    // debugger view (or a rewind's re-render) while the machine is paused
    // mid-frame, then the frame's own render. A fetch reads the last write at
    // or before its instant (layer2.vhd:177-188); a render pass is not a
    // hardware event, so no pass may change what a later one reads. Each
    // seen() is one pass (rewind, then the row), as Renderer and the debugger
    // replay make it. A is written at (30, 0); a pass reads it at (50, 100);
    // the machine runs on and writes it again at (45, 0); the next pass reads
    // (50, 100) again, and later passes fetch it at earlier instants. Coarse tags.
    {
        L2LogBed b;
        b.mmu.set_page(4, static_cast<uint8_t>(kL2Sram >> 13));
        const uint16_t cpu = static_cast<uint16_t>(0x8000u + (kL2Sram & 0x1FFFu));
        auto put = [&](uint8_t v, int line) {
            b.mmu.attr_mux_set_current_line(line);
            b.mmu.attr_mux_set_current_hc(0);
            b.mmu.write(cpu, v);
        };
        put(0x22, 30);
        const uint8_t p1 = b.seen(50, 100);   // the view, paused at line 40
        put(0x33, 45);                         // the machine runs on
        const uint8_t p2 = b.seen(50, 100);   // the frame's own render
        const uint8_t p3 = b.seen(40, 100);   // later passes, earlier instants
        const uint8_t p4 = b.seen(20, 100);
        check("L2LOG-TAG-10",
              "layer2.vhd:177-188 - a fetch reads the last write at or before its instant "
              "whatever render passes ran earlier in the frame: a write after a pass "
              "that read the byte is seen by the next pass, and a pass that fetches it "
              "at an earlier instant sees the earlier value",
              p1 == 0x22 && p2 == 0x33 && p3 == 0x22 && p4 == 0x11,
              fmt("@50 %02X (22), then write: @50 %02X (33) @40 %02X (22) @20 %02X (11)",
                  p1, p2, p3, p4));
    }

    // L2LOG-TAG-11 (GH #388) - a CPU write through the CONFIG window (NR 0x03 config
    // mode, SRAM page (NR 0x04 << 1) | cpu_a(13), zxnext.vhd:3044-3050) reaches the
    // same SRAM Layer 2 fetches from, so it is logged at the CPU's own position like
    // the write-over and the slot writes. The refactor merged this arm into a shared
    // one and nothing pinned that it kept the log.
    {
        L2LogBed b;
        b.mmu.set_config_mode(true);
        b.mmu.set_nr_04_romram_bank(8);        // SRAM page 16: the byte at kL2Sram
        b.cpu_write(0x0123, 0x22, 50, 200);
        const uint8_t before = b.seen(50, 199), at = b.seen(50, 200);
        check("L2LOG-TAG-11",
              "zxnext.vhd:3044-3050 - a CPU write through the config window is logged for "
              "Layer 2 at the CPU's own (line, hc)",
              before == 0x11 && at == 0x22,
              fmt("before=0x%02X (want 0x11) at=0x%02X (want 0x22)", before, at));
    }
}

// ── GH #339 FSRC: the read arbiter names the store, and the fetch records it ──
//
// Mmu::route(addr) says WHAT supplied a read: a MemSpace, an offset in it, the
// byte (route.ptr). FSRC-09 checks that statement against the memory map of the
// FPGA core -- which store a given (space, index) is -- resolved HERE from
// zxnext.vhd:2920-2927 and never through the Mmu, for every address of the 64 KB
// map in every configuration that makes the arbiter pick a different source. The
// stores are filled with per-store hash signatures, so a byte from the wrong
// store (or the right store at the wrong offset) cannot match by accident.
// FSRC-10 and FSRC-16 check what the CPU's fetch RECORDS (Mmu::last_m1()).

namespace {

using jnext::dbg::MemSpace;

uint8_t fsrc_sig(uint32_t store, uint32_t i) {
    uint32_t h = (store + 1u) * 0x9E3779B1u ^ (i * 0x85EBCA6Bu);
    h ^= h >> 15;
    h *= 0x2C1B3C6Du;
    h ^= h >> 12;
    return static_cast<uint8_t>(h >> 7);
}

// The byte the FPGA core's memory map assigns to (space, offset): zxnext.vhd:
//   :2920-2927  external SRAM: ROM 0x000000, DivMMC ROM 0x010000 (page 0x08),
//               Multiface 0x014000 (0x0A/0x0B), Alt ROM0 0x018000 (0x0C/0x0D),
//               Alt ROM1 0x01C000 (0x0E/0x0F), DivMMC RAM 0x020000 (0x10-0x1F),
//               Spectrum RAM 0x040000 (page 0x20+)
//   :2964       mmu_A21_A13 = MMU page + 0x20 (an MMU page n is SRAM page n+0x20)
//   :2961-2962, :6562, :6670   MMU pages 0x0A/0x0B/0x0E are the bank-5 / bank-7 BRAMs
//   :2971       layer2_A21_A13 = the same +0x20, external SRAM only
//   :3031       the Multiface window, :3045 the config window (nr_04 << 1 | a13),
//   :3085/:3093 DivMMC ROM / RAM bank, :3117 the alternate ROM
// On the standalone 48K/128K/+3 the Spectrum RAM is SRAM page n itself (no
// shift), the ROM is the Rom object, and the DivMMC ROM and Multiface are
// private buffers (DivMMC RAM is SRAM 16-31 on every machine).
const uint8_t* fsrc_store_byte(Emulator& emu, bool next, const std::vector<uint8_t>& boot,
                               const Mmu::Route& r) {
    const uint32_t off = r.offset;
    auto sram = [&](uint32_t page, uint32_t o) -> const uint8_t* {
        return emu.ram().page_ptr(static_cast<uint16_t>(page)) + o;
    };
    switch (r.space.kind) {
        case MemSpace::Kind::Page: {
            const uint32_t n = r.space.index;
            if (!next) return sram(n, off);
            if (n == 0x0A || n == 0x0B)
                return emu.mmu().bank5_vram() + (n & 1) * 0x2000 + off;
            if (n == 0x0E) return emu.mmu().bank7_bram() + off;
            return sram((n + 0x20) & 0xFF, off);
        }
        case MemSpace::Kind::Rom:
            return next ? sram(2u * r.space.index, off)
                        : emu.mmu().rom_image_ptr(static_cast<uint8_t>(r.space.index)) + off;
        case MemSpace::Kind::BootRom:      return boot.data() + off;
        case MemSpace::Kind::MultifaceRom:
            return next ? sram(0x0A, off) : emu.multiface().rom_data() + off;
        case MemSpace::Kind::MultifaceRam:
            return next ? sram(0x0B, off) : emu.multiface().ram_data() + off;
        case MemSpace::Kind::DivMmcRom:
            return next ? sram(0x08, off) : emu.divmmc().rom_data() + off;
        case MemSpace::Kind::DivMmcRam:    return sram(0x10u + r.space.index, off);
        case MemSpace::Kind::AltRom:       return sram(0x0Cu + 2u * r.space.index, off);
        case MemSpace::Kind::Layer2:
            return sram(next ? (r.space.index + 0x20u) & 0xFF : r.space.index, off);
        case MemSpace::Kind::Config:       return sram(2u * r.space.index, off);
        case MemSpace::Kind::Sram:         // never a route
        case MemSpace::Kind::Floating:
        case MemSpace::Kind::Cpu:          return nullptr;
    }
    return nullptr;
}

#define FSRC_K(k) (1u << static_cast<unsigned>(MemSpace::Kind::k))

struct FsrcCfg {
    const char* name;
    MachineType type;
    void (*setup)(Emulator&);
    unsigned must_see;   // the kinds this configuration exists to reach
};

const FsrcCfg kFsrcCfgs[] = {
    {"C0 Next as initialised (no SD image)", MachineType::ZXN_ISSUE2,
     [](Emulator&) {},
     FSRC_K(Rom) | FSRC_K(Page)},
    {"C1 Next boot ROM + MMU2-7 {0A,0B,0E,40,E5,DF}", MachineType::ZXN_ISSUE2,
     [](Emulator& e) {
         e.mmu().set_boot_rom_enabled(true);
         const uint8_t pg[] = {0x0A, 0x0B, 0x0E, 0x40, 0xE5, 0xDF};
         for (int i = 0; i < 6; ++i) e.mmu().set_page(2 + i, pg[i]);
     },
     FSRC_K(BootRom) | FSRC_K(Page) | FSRC_K(Floating)},
    {"C2 Next 7FFD=0x10 + MMU2-7 {0B,0E,0A,21,00,FF}", MachineType::ZXN_ISSUE2,
     [](Emulator& e) {
         e.mmu().set_config_mode(false);
         e.mmu().map_128k_bank(0x10);
         const uint8_t pg[] = {0x0B, 0x0E, 0x0A, 0x21, 0x00, 0xFF};
         for (int i = 0; i < 6; ++i) e.mmu().set_page(2 + i, pg[i]);
     },
     FSRC_K(Rom) | FSRC_K(Page) | FSRC_K(Floating)},
    {"C3a Next DivMMC E3=0x85 over MMU0=0x20", MachineType::ZXN_ISSUE2,
     [](Emulator& e) {
         e.mmu().set_config_mode(false);
         e.mmu().set_page(0, 0x20);
         e.divmmc().write_control(0x85);
     },
     FSRC_K(DivMmcRom) | FSRC_K(DivMmcRam) | FSRC_K(Page)},
    {"C3b Next DivMMC E3=0xC5 (MAPRAM)", MachineType::ZXN_ISSUE2,
     [](Emulator& e) {
         e.mmu().set_config_mode(false);
         e.mmu().set_page(0, 0x20);
         e.divmmc().write_control(0xC5);
     },
     FSRC_K(DivMmcRam) | FSRC_K(Page)},
    {"C4 Next Multiface + DivMMC conmem + Layer 2 segment 00", MachineType::ZXN_ISSUE2,
     [](Emulator& e) {
         e.mmu().set_config_mode(false);
         e.multiface().set_enabled(true);
         e.multiface().button_press();
         e.multiface().on_m1(0x0066, true);
         e.divmmc().write_control(0x85);
         e.mmu().set_l2_port(0x04, 8);
     },
     FSRC_K(MultifaceRom) | FSRC_K(MultifaceRam) | FSRC_K(Page)},
    {"C5a Next Layer 2 bank 5 segment 11 over MMU2=0A, MMU4=0E", MachineType::ZXN_ISSUE2,
     [](Emulator& e) {
         e.mmu().set_config_mode(false);
         e.mmu().set_page(2, 0x0A);
         e.mmu().set_page(4, 0x0E);
         e.mmu().set_l2_port(0xC4, 5);
     },
     FSRC_K(Layer2) | FSRC_K(Page)},
    {"C5b Next Layer 2 bank 0x6E segment 11", MachineType::ZXN_ISSUE2,
     [](Emulator& e) {
         e.mmu().set_config_mode(false);
         e.mmu().set_l2_port(0xC4, 0x6E);
     },
     FSRC_K(Layer2) | FSRC_K(Floating) | FSRC_K(Page)},
    {"C6a Next alternate ROM, 7FFD=0x00", MachineType::ZXN_ISSUE2,
     [](Emulator& e) {
         e.mmu().set_config_mode(false);
         e.mmu().set_nr_8c(0x80);
     },
     FSRC_K(AltRom) | FSRC_K(Page)},
    {"C6a' Next alternate ROM, 7FFD=0x10", MachineType::ZXN_ISSUE2,
     [](Emulator& e) {
         e.mmu().set_config_mode(false);
         e.mmu().map_128k_bank(0x10);
         e.mmu().set_nr_8c(0x80);
     },
     FSRC_K(AltRom) | FSRC_K(Page)},
    {"C6b Next config mode NR 0x04=9", MachineType::ZXN_ISSUE2,
     [](Emulator& e) {
         e.mmu().set_config_mode(true);
         e.mmu().set_nr_04_romram_bank(9);
     },
     FSRC_K(Config) | FSRC_K(Page)},
    {"C7a +3 standalone 1FFD=0x04 7FFD=0x17", MachineType::ZX_PLUS3,
     [](Emulator& e) { e.mmu().map_plus3_bank(0x04); e.mmu().map_128k_bank(0x17); },
     FSRC_K(Rom) | FSRC_K(Page)},
    {"C7b +3 standalone special paging 1FFD=0x07", MachineType::ZX_PLUS3,
     [](Emulator& e) { e.mmu().map_plus3_bank(0x07); },
     FSRC_K(Page)},
    {"C8 48K standalone", MachineType::ZX48K,
     [](Emulator&) {},
     FSRC_K(Rom) | FSRC_K(Page)},
};

}  // namespace

static void test_fsrc09_store_identity() {
    set_group("FSRC fetch identity (GH #339)");

    unsigned seen_all = 0;
    long addresses = 0;
    bool ok = true;
    std::string why;

    for (const FsrcCfg& c : kFsrcCfgs) {
        Emulator emu;
        EmulatorConfig cfg;
        cfg.type = c.type;
        cfg.rewind_buffer_frames = 0;
        emu.init(cfg);
        const bool next = c.type == MachineType::ZXN_ISSUE2;

        // Every store gets its own signature.
        Ram& ram = emu.ram();
        const uint32_t sram_bytes = static_cast<uint32_t>(ram.size());
        for (uint32_t i = 0; i < sram_bytes; ++i) ram.page_ptr(0)[i] = fsrc_sig(1, i);
        for (uint32_t i = 0; i < 0x4000; ++i) emu.mmu().bank5_vram()[i] = fsrc_sig(2, i);
        for (uint32_t i = 0; i < 0x2000; ++i) emu.mmu().bank7_bram()[i] = fsrc_sig(3, i);
        std::vector<uint8_t> boot(0x2000);
        for (uint32_t i = 0; i < boot.size(); ++i) boot[i] = fsrc_sig(4, i);
        emu.mmu().set_boot_rom(boot.data(), boot.size());
        emu.mmu().set_boot_rom_enabled(false);
        if (!next) {
            for (uint32_t i = 0; i < 0x2000; ++i) emu.divmmc().rom_data()[i] = fsrc_sig(5, i);
            std::vector<uint8_t> mfrom(0x2000);
            for (uint32_t i = 0; i < mfrom.size(); ++i) mfrom[i] = fsrc_sig(6, i);
            emu.multiface().load_rom_bytes(mfrom.data(), mfrom.size());
            for (uint32_t i = 0; i < 0x2000; ++i) emu.multiface().ram_data()[i] = fsrc_sig(7, i);
            // The Rom object: its four 16 KB images (the const is the Mmu seam's, not the store's).
            for (uint8_t img = 0; img < 4; ++img) {
                uint8_t* p = const_cast<uint8_t*>(emu.mmu().rom_image_ptr(img));
                if (p) for (uint32_t i = 0; i < 0x4000; ++i) p[i] = fsrc_sig(8u + img, i);
            }
        }
        emu.divmmc().set_port_io_enable(true);
        emu.divmmc().set_nr_0a_4_enable(true);

        c.setup(emu);

        unsigned seen = 0;
        for (uint32_t a = 0; a < 0x10000; ++a) {
            const Mmu::Route r = emu.mmu().route(static_cast<uint16_t>(a));
            const unsigned kind = static_cast<unsigned>(r.space.kind);
            const uint8_t* want = fsrc_store_byte(emu, next, boot, r);
            const uint8_t peeked = emu.mmu().peek(static_cast<uint16_t>(a));
            const uint8_t want_byte = want ? *want : 0xFF;
            ++addresses;
            seen |= 1u << kind;
            // The boot ROM is the one store the Mmu keeps a COPY of (set_boot_rom() materialises
            // its own 8 KB buffer), so for it the byte is compared and not the address.
            const bool same_store = r.space.kind == MemSpace::Kind::BootRom
                                        ? (r.ptr && want && *r.ptr == *want)
                                        : r.ptr == want;
            const bool bad = kind == 0 || kind > 15 || r.space.index > 0xFF || !same_store ||
                             peeked != want_byte;
            if (bad) {
                ok = false;
                if (why.size() < 600)
                    why += fmt("[%s] %04X: kind%u idx%u off%04X same_store=%d peek=%02X want=%02X; ",
                               c.name, a, kind, unsigned(r.space.index), unsigned(r.offset),
                               int(same_store), peeked, want_byte);
                break;   // one address names the defect; the rest would only repeat it
            }
        }
        if ((seen & c.must_see) != c.must_see) {
            ok = false;
            why += fmt("[%s] reached kinds %04X, needed %04X; ", c.name, seen, c.must_see);
        }
        seen_all |= seen;
    }
    const unsigned every_kind = FSRC_K(Page) | FSRC_K(Rom) | FSRC_K(BootRom) | FSRC_K(MultifaceRom) |
                                FSRC_K(MultifaceRam) | FSRC_K(DivMmcRom) | FSRC_K(DivMmcRam) |
                                FSRC_K(AltRom) | FSRC_K(Layer2) | FSRC_K(Config) | FSRC_K(Floating);
    if (seen_all != every_kind) {
        ok = false;
        why += fmt("the sweep reached kinds %04X of %04X; ", seen_all, every_kind);
    }
    check("FSRC-09",
          "for all 64 K addresses of 14 configurations (boot ROM, legacy and 7FFD ROM, MMU RAM, BRAM "
          "pages, floating pages, DivMMC ROM/RAM, MAPRAM, Multiface, Layer 2 incl. bank 5 over the "
          "BRAM page numbers, alternate ROM, config mode, +3 and 48K standalone) route(a) names the store "
          "the FPGA memory map assigns it -- same byte pointer, peek(a) equal to the byte there -- with "
          "kind <= 15 and index <= 0xFF, and the sweep reaches all eleven kinds -- VHDL zxnext.vhd:"
          "2920-2927, 2964, 2971, 3031, 3045, 3085, 3093, 3117, 6562, 6670",
          ok, why.empty() ? fmt("%ld addresses", addresses) : why);
}

// ── GH #388 (E23-25) FSRC-17 / FSRC-19: the arbiter's WRITE direction ─────────
//
// `Mmu::write_route()` is route_bits_ given the access direction, and
// `write_landed()` is that route plus the store. FSRC-17 checks where a write
// lands against the same memory map FSRC-09 pinned (fsrc_store_byte), with the
// direction-dependent rules of the VHDL's one SRAM process stated here from the
// VHDL and never read back from the Mmu:
//   * the boot ROM is in the READ data mux only (zxnext.vhd:1856-1857): a write
//     is routed as if it were off;
//   * the Multiface ROM half, the DivMMC ROM and a read-only DivMMC RAM page are
//     `sram_rdonly` (:3035, :3089, :3097, divmmc.vhd:100), a ROM slot too (:3056)
//     and an inactive page / floating slot is not `sram_active` (:3061, :3101):
//     DROPPED (:3154);
//   * Layer 2 tests its WRITE enable (:3077), the alt ROM takes a write only with
//     en+rw (:3078, :3056);
//   * everything else lands in the store the READ route of the same mapping names
//     (FSRC-09). That is the "twin" of a configuration whose read and write
//     enables differ: the same mapping with both enables on.
// Every one of the 64 K writes of a configuration is made in turn, and at the end
// every byte of every store is compared with its snapshot, so a write that lands
// ANYWHERE else is seen too.

namespace {

struct Fsrc17Extra {
    const char* name;
    void (*setup)(Emulator&);   // the configuration under test
    void (*twin)(Emulator&);    // the mapping with read and write enables alike (the oracle)
};

const Fsrc17Extra kFsrc17Extra[] = {
    {"E1 Next Layer 2 WRITE-enable only, bank 9 segment 11",
     [](Emulator& e) { e.mmu().set_config_mode(false); e.mmu().set_l2_port(0xC1, 9); },
     [](Emulator& e) { e.mmu().set_config_mode(false); e.mmu().set_l2_port(0xC5, 9); }},
    {"E2 Next alternate ROM en+rw (write-over)",
     [](Emulator& e) { e.mmu().set_config_mode(false); e.mmu().set_nr_8c(0xC0); },
     [](Emulator& e) { e.mmu().set_config_mode(false); e.mmu().set_nr_8c(0x80); }},
    {"E4 Next Layer 2 read+write, bank 5 segment 11 over MMU2=0A, MMU4=0E",
     [](Emulator& e) {
         e.mmu().set_config_mode(false);
         e.mmu().set_page(2, 0x0A);
         e.mmu().set_page(4, 0x0E);
         e.mmu().set_l2_port(0xC5, 5);
     },
     nullptr},
    {"E5 Next Layer 2 read+write, segment 00, over Multiface + DivMMC conmem",
     [](Emulator& e) {
         e.mmu().set_config_mode(false);
         e.multiface().set_enabled(true);
         e.multiface().button_press();
         e.multiface().on_m1(0x0066, true);
         e.divmmc().write_control(0x85);
         e.mmu().set_l2_port(0x05, 8);
     },
     nullptr},
    {"E6 Next Layer 2 read+write, bank 0x6E segment 11 (inactive pages)",
     [](Emulator& e) {
         e.mmu().set_config_mode(false);
         e.mmu().set_l2_port(0xC5, 0x6E);
     },
     nullptr},
    {"E3 Next DivMMC MAPRAM bank 3",
     [](Emulator& e) {
         e.mmu().set_config_mode(false);
         e.mmu().set_page(0, 0x20);
         e.divmmc().write_control(0xC3);
     },
     nullptr},
};

struct StoreRegion { uint8_t* p; size_t n; };

}  // namespace

// The Layer 2 mapping of a configuration that maps it for READS only (C4, C5a, C5b): a
// write is not Layer 2's (:3077, the write enable is clear), so the oracle for its
// writes is the same configuration with the mapping off.
static void fsrc17_l2_off(Emulator& e) { e.mmu().set_l2_port(0x00, 0); }
// Likewise C6a / C6a': the alternate ROM is read-visible (en, rw clear), so a write
// to a ROM slot is not the alt ROM's (:3078 needs sram_pre_rdonly = 0) and is dropped
// as the plain ROM's is: the oracle is the configuration with the alt ROM off.
static void fsrc17_alt_off(Emulator& e) { e.mmu().set_nr_8c(0x00); }

static void fsrc17_run(Emulator& emu, bool next, const char* name, std::vector<uint8_t>& boot,
                       void (*twin)(Emulator&), bool twin_replaces, void (*setup)(Emulator&), bool& ok,
                       std::string& why, long& writes, long& landed_n) {
    std::vector<StoreRegion> regions;
    regions.push_back({emu.ram().page_ptr(0), emu.ram().size()});
    regions.push_back({emu.mmu().bank5_vram(), 0x4000});
    regions.push_back({emu.mmu().bank7_bram(), 0x2000});
    if (!next) {
        regions.push_back({emu.multiface().ram_data(), 0x2000});
        regions.push_back({const_cast<uint8_t*>(emu.multiface().rom_data()), 0x2000});
        regions.push_back({emu.divmmc().rom_data(), 0x2000});
        for (uint8_t img = 0; img < 4; ++img)
            if (const uint8_t* p = emu.mmu().rom_image_ptr(img))
                regions.push_back({const_cast<uint8_t*>(p), 0x4000});
    }
    // The oracle, from the READ route of the twin mapping with the boot ROM off.
    if (!twin || !twin_replaces) setup(emu);   // the mapping is its own oracle (or the twin's base)
    const bool boot_on = emu.mmu().boot_rom_enabled();
    emu.mmu().set_boot_rom_enabled(false);
    if (twin) twin(emu);
    std::vector<uint8_t*> want(0x10000, nullptr);
    for (uint32_t a = 0; a < 0x10000; ++a) {
        const Mmu::Route r = emu.mmu().route(static_cast<uint16_t>(a));
        const uint8_t* store = fsrc_store_byte(emu, next, boot, r);
        bool lands = false;
        switch (r.space.kind) {
            case MemSpace::Kind::Page:
            case MemSpace::Kind::MultifaceRam:
            case MemSpace::Kind::Layer2:
            case MemSpace::Kind::AltRom:
            case MemSpace::Kind::Config:
                lands = true; break;
            case MemSpace::Kind::DivMmcRam:   // divmmc.vhd:100
                lands = !(a < 0x2000 || (emu.divmmc().mapram() && emu.divmmc().bank() == 3));
                break;
            default: break;                   // MultifaceRom, DivMmcRom, Rom, Floating: dropped
        }
        want[a] = lands ? const_cast<uint8_t*>(store) : nullptr;
    }
    emu.mmu().set_boot_rom_enabled(boot_on);
    if (twin) setup(emu);                       // back to the configuration under test

    std::vector<std::vector<uint8_t>> snap;
    for (const StoreRegion& rg : regions) snap.emplace_back(rg.p, rg.p + rg.n);

    std::unordered_map<const uint8_t*, uint8_t> shadow;
    for (uint32_t a = 0; a < 0x10000 && ok; ++a) {
        uint8_t* w = want[a];
        const uint8_t v = w ? static_cast<uint8_t>(*w ^ 0xFF) : 0x5A;
        const Mmu::Route wr = emu.mmu().write_route(static_cast<uint16_t>(a));
        const bool landed = emu.mmu().write_landed(static_cast<uint16_t>(a), v);
        ++writes;
        if (landed) ++landed_n;
        const bool route_says = wr.ptr != nullptr;
        if (landed != (w != nullptr) || route_says != landed || (w && *w != v)) {
            ok = false;
            why += fmt("[%s] %04X: landed=%d route.ptr=%d want_lands=%d byte=%02X v=%02X; ", name, a,
                       int(landed), int(route_says), int(w != nullptr), w ? *w : 0, v);
        }
        if (w) shadow[w] = v;
    }
    // Nothing else changed in any store.
    for (size_t k = 0; k < regions.size() && ok; ++k) {
        for (size_t i = 0; i < regions[k].n; ++i) {
            const uint8_t* q = regions[k].p + i;
            const auto it = shadow.find(q);
            const uint8_t expect = it != shadow.end() ? it->second : snap[k][i];
            if (*q != expect) {
                ok = false;
                why += fmt("[%s] store %zu byte %zu = %02X, want %02X (stray write); ", name, k, i,
                           *q, expect);
                break;
            }
        }
    }
}

static void test_fsrc17_write_route() {
    set_group("FSRC fetch identity (GH #339)");
    bool ok = true;
    std::string why;
    long writes = 0, landed_n = 0;

    auto make = [&](MachineType t, bool& next, Emulator& emu, std::vector<uint8_t>& boot) {
        EmulatorConfig cfg;
        cfg.type = t;
        cfg.rewind_buffer_frames = 0;
        emu.init(cfg);
        next = t == MachineType::ZXN_ISSUE2;
        Ram& ram = emu.ram();
        for (uint32_t i = 0; i < static_cast<uint32_t>(ram.size()); ++i)
            ram.page_ptr(0)[i] = fsrc_sig(1, i);
        for (uint32_t i = 0; i < 0x4000; ++i) emu.mmu().bank5_vram()[i] = fsrc_sig(2, i);
        for (uint32_t i = 0; i < 0x2000; ++i) emu.mmu().bank7_bram()[i] = fsrc_sig(3, i);
        boot.assign(0x2000, 0);
        for (uint32_t i = 0; i < boot.size(); ++i) boot[i] = fsrc_sig(4, i);
        emu.mmu().set_boot_rom(boot.data(), boot.size());
        emu.mmu().set_boot_rom_enabled(false);
        if (!next) {
            for (uint32_t i = 0; i < 0x2000; ++i) emu.divmmc().rom_data()[i] = fsrc_sig(5, i);
            std::vector<uint8_t> mfrom(0x2000);
            for (uint32_t i = 0; i < mfrom.size(); ++i) mfrom[i] = fsrc_sig(6, i);
            emu.multiface().load_rom_bytes(mfrom.data(), mfrom.size());
            for (uint32_t i = 0; i < 0x2000; ++i) emu.multiface().ram_data()[i] = fsrc_sig(7, i);
            for (uint8_t img = 0; img < 4; ++img) {
                uint8_t* p = const_cast<uint8_t*>(emu.mmu().rom_image_ptr(img));
                if (p) for (uint32_t i = 0; i < 0x4000; ++i) p[i] = fsrc_sig(8u + img, i);
            }
        }
        emu.divmmc().set_port_io_enable(true);
        emu.divmmc().set_nr_0a_4_enable(true);
    };

    for (const FsrcCfg& c : kFsrcCfgs) {
        Emulator emu;
        std::vector<uint8_t> boot;
        bool next = false;
        make(c.type, next, emu, boot);
        const bool l2_read_only = c.name[0] == 'C' && (c.name[1] == '4' || c.name[1] == '5');
        const bool alt_read_only = c.name[0] == 'C' && c.name[1] == '6' && c.name[2] == 'a';
        fsrc17_run(emu, next, c.name, boot,
                   l2_read_only ? fsrc17_l2_off : alt_read_only ? fsrc17_alt_off : nullptr,
                   /*twin_replaces=*/false, c.setup, ok, why, writes, landed_n);
        if (!ok) break;
    }
    for (const Fsrc17Extra& x : kFsrc17Extra) {
        if (!ok) break;
        Emulator emu;
        std::vector<uint8_t> boot;
        bool next = false;
        make(MachineType::ZXN_ISSUE2, next, emu, boot);
        fsrc17_run(emu, next, x.name, boot, x.twin, /*twin_replaces=*/true, x.setup, ok, why, writes,
                   landed_n);
    }
    check("FSRC-17",
          "write() lands exactly where the write route names: for all 64 K addresses of the 14 FSRC-09 "
          "configurations plus Layer 2 write-enable only, alt ROM en+rw and MAPRAM bank 3, one write "
          "each changes the byte of the store the VHDL memory map resolves and no other byte of any "
          "store, and write_landed() is false exactly where sram_rdonly or not sram_active (the "
          "Multiface ROM half, DivMMC ROM and read-only RAM, a ROM slot, an inactive page, a floating "
          "slot); the boot ROM does not take a write -- VHDL zxnext.vhd:1856-1857, 2920-2927, 3029-3066, "
          "3077-3078, 3081-3132, 3154; divmmc.vhd:100",
          ok, why.empty() ? fmt("%ld writes, %ld landed", writes, landed_n) : why);
}

// FSRC-19: every route's offset is the byte's offset within the store its space
// names: space_offset(space, addr) (& 0x3FFF for the 16 KB Rom, AltRom and
// Config, & 0x1FFF for everything else), in both directions. The coverage
// panels and the Source tab turn a logical address into a coverage offset with
// it. zxnext.vhd:3052, 3117, 3045 (the half is cpu_a(13)).
static void test_fsrc19_route_offsets() {
    set_group("FSRC fetch identity (GH #339)");
    bool ok = true;
    std::string why;
    long checked = 0;
    for (const FsrcCfg& c : kFsrcCfgs) {
        Emulator emu;
        EmulatorConfig cfg;
        cfg.type = c.type;
        cfg.rewind_buffer_frames = 0;
        emu.init(cfg);
        std::vector<uint8_t> boot(0x2000, 0x11);
        emu.mmu().set_boot_rom(boot.data(), boot.size());
        emu.mmu().set_boot_rom_enabled(false);
        emu.divmmc().set_port_io_enable(true);
        emu.divmmc().set_nr_0a_4_enable(true);
        c.setup(emu);
        for (uint32_t a = 0; a < 0x10000 && ok; ++a) {
            const Mmu::Route r = emu.mmu().route(static_cast<uint16_t>(a));
            const Mmu::Route w = emu.mmu().write_route(static_cast<uint16_t>(a));
            checked += 2;
            if (r.offset != jnext::dbg::space_offset(r.space, static_cast<uint16_t>(a)) ||
                w.offset != jnext::dbg::space_offset(w.space, static_cast<uint16_t>(a))) {
                ok = false;
                why += fmt("[%s] %04X: read kind%u idx%u off%04X, write kind%u idx%u off%04X; ", c.name,
                           a, unsigned(r.space.kind), unsigned(r.space.index), unsigned(r.offset),
                           unsigned(w.space.kind), unsigned(w.space.index), unsigned(w.offset));
            }
        }
        if (!ok) break;
    }
    check("FSRC-19",
          "for all 64 K addresses of the 14 FSRC-09 configurations, the offset of the read route and of "
          "the write route is space_offset(space, addr) -- & 0x3FFF for Rom, AltRom and Config, & 0x1FFF "
          "for every other space -- VHDL zxnext.vhd:3045, 3052, 3117 (the half is cpu_a(13))",
          ok, why.empty() ? fmt("%ld routes", checked) : why);
}

#undef FSRC_K

// FSRC-10: the fetch RECORDS what supplied it, and the record is the ground
// truth a prediction is compared with. DivMMC's RST $08 entry (NR 0xB8/B9/BA
// bit 1: enabled, main path, instant-on), set up the way NextZXOS's esxdos
// does: the RST itself is fetched from RAM; the instruction at 0x0008 is
// fetched from the DivMMC ROM, because the 0x0008 M1 maps it in the same cycle
// (zxnext.vhd:2892, divmmc.vhd:148 `automap` = held OR instant-on).
static void test_fsrc10_recorded_fetch() {
    set_group("FSRC fetch identity (GH #339)");
    Emulator emu;
    build_next_emulator(emu);
    emu.mmu().set_boot_rom_enabled(false);
    emu.mmu().set_config_mode(false);
    nr_write(emu, 0x50, 10);                 // MMU0 = RAM page 10: 0x0008 is RAM unless DivMMC maps over it
    nr_write(emu, 0x0A, 0x10);               // NR 0x0A bit 4: automap enable
    nr_write(emu, 0xB8, 0x02);               // RST 0x08 is an entry point
    nr_write(emu, 0xB9, 0x02);               //   on the main path
    nr_write(emu, 0xBA, 0x02);               //   instant-on
    emu.divmmc().set_port_io_enable(true);
    emu.divmmc().rom_data()[8] = 0x00;       // NOP at DivMMC ROM 0x0008
    emu.mmu().write(0x0008, 0x00);           // NOP at RAM page 10 0x0008
    emu.mmu().write(0x8000, 0xCF);           // RST $08
    emu.mmu().write(0x8001, 0x00);
    Z80Registers r = emu.cpu().get_registers();
    r.PC = 0x8000;
    r.SP = 0xFF00;
    r.IFF1 = r.IFF2 = 0;
    emu.cpu().set_registers(r);

    const MemSpace before = emu.mmu().last_m1();
    const MemSpace predicted_rst = emu.predict_fetch(0x8000);
    emu.execute_single_instruction();
    const MemSpace after_rst = emu.mmu().last_m1();
    const bool fetched_rst = emu.cpu().fetched_opcode_last_execute();
    const uint16_t pc_after_rst = emu.cpu().pc();
    const MemSpace predicted_nop = emu.predict_fetch(0x0008);
    emu.execute_single_instruction();
    const MemSpace after_nop = emu.mmu().last_m1();
    // MMU4 resets to 0x04 (zxnext.vhd:4611-4618): the RST at 0x8000 comes from MMU page 4.
    check("FSRC-10",
          "an instruction's fetch records its source: the RST at 0x8000 from MMU RAM page 4, then the "
          "instruction at 0x0008 from the DivMMC ROM that its own M1 mapped in (RST 0x08 instant-on) -- "
          "recorded by the fetch, and equal to what was predicted before each -- VHDL zxnext.vhd:4611-4618, "
          "2892; divmmc.vhd:148",
          before == MemSpace::cpu() && after_rst == MemSpace::page(0x04) && fetched_rst &&
              pc_after_rst == 0x0008 && after_nop == MemSpace::divmmc_rom() &&
              predicted_rst == after_rst && predicted_nop == after_nop,
          fmt("before=%u after_rst=%u/%u pc=%04X after_nop=%u/%u predicted=%u/%u,%u/%u",
              unsigned(before.kind), unsigned(after_rst.kind), unsigned(after_rst.index), pc_after_rst,
              unsigned(after_nop.kind), unsigned(after_nop.index), unsigned(predicted_rst.kind),
              unsigned(predicted_rst.index), unsigned(predicted_nop.kind), unsigned(predicted_nop.index)));
}

// FSRC-16: "none recorded" is MemSpace::cpu() -- after construction, after a
// reset, after a state restore -- until the next fetch, so nothing reads the
// previous machine's last fetch as this one's. Mmu::reset() and Mmu::load_state()
// clear it; an instruction sets it; an accepted interrupt fetches no opcode
// (fetched_opcode_last_execute() is false) and leaves it as it was.
static void test_fsrc16_none_recorded() {
    set_group("FSRC fetch identity (GH #339)");
    Emulator emu;
    build_next_emulator(emu);
    emu.mmu().set_boot_rom_enabled(false);
    emu.mmu().set_config_mode(false);
    emu.mmu().write(0x8000, 0x00);
    auto at8000 = [&] {
        Z80Registers r = emu.cpu().get_registers();
        r.PC = 0x8000;
        r.SP = 0xFF00;
        r.IFF1 = r.IFF2 = 0;
        emu.cpu().set_registers(r);
    };
    const bool fresh = emu.mmu().last_m1() == MemSpace::cpu();
    at8000();
    emu.execute_single_instruction();
    const bool set_by_instruction = emu.mmu().last_m1() != MemSpace::cpu();
    emu.mmu().reset(false);
    const bool cleared_by_reset = emu.mmu().last_m1() == MemSpace::cpu();
    emu.mmu().set_boot_rom_enabled(false);
    emu.mmu().set_config_mode(false);
    emu.mmu().set_page(4, 0x04);
    at8000();
    emu.execute_single_instruction();
    const MemSpace recorded = emu.mmu().last_m1();
    // An accepted NMI fetches no opcode: the record stays what the last fetch made it.
    emu.cpu().request_nmi();
    emu.execute_single_instruction();
    const bool nmi_slot = !emu.cpu().fetched_opcode_last_execute();
    const bool kept_over_nmi = emu.mmu().last_m1() == recorded;
    StateWriter measure;
    emu.save_state(measure);
    std::vector<uint8_t> snap(measure.position());
    StateWriter w(snap.data(), snap.size());
    emu.save_state(w);
    at8000();
    emu.execute_single_instruction();
    const bool set_again = emu.mmu().last_m1() != MemSpace::cpu();
    StateReader rd(snap.data(), snap.size());
    const bool loaded = emu.load_state(rd);
    const bool cleared_by_load = emu.mmu().last_m1() == MemSpace::cpu();
    check("FSRC-16",
          "last_m1() is 'none recorded' (MemSpace::cpu()) after construction, after a reset and after a "
          "state restore, set by an instruction fetch, and left alone by an accepted NMI (no opcode "
          "fetched) -- the record belongs to the fetch that made it",
          fresh && set_by_instruction && cleared_by_reset && recorded == MemSpace::page(0x04) &&
              nmi_slot && kept_over_nmi && set_again && loaded && cleared_by_load,
          fmt("fresh=%d set=%d reset=%d recorded=%u/%u nmi_slot=%d kept=%d again=%d loaded=%d load=%d",
              fresh, set_by_instruction, cleared_by_reset, unsigned(recorded.kind),
              unsigned(recorded.index), nmi_slot, kept_over_nmi, set_again, loaded, cleared_by_load));
}

// ── GH #587: the SRAM port-A data latch, seen from the CPU and the DMA ─────
//
// A floating read (an MMU page >= 0xE0 in slots 2-7) returns `sram_port_a_dat`,
// the last byte any port-A SRAM read gave, whoever asked: VHDL
// zxnext_top_issue2.vhd:1355-1370, zxnext.vhd:1864-1865, 3060-3061. The Z80's
// bus order is the standard one: opcode, displacement, then the data cycle.
static void test_srl_cpu_dma() {
    set_group("SRL SRAM port-A latch (GH #587)");

    // SRL-13: `LD B,(IX+6)` through a floating page. The displacement byte 0x06
    // is the last port-A read before the data cycle, so B = 6 (what the
    // hardware gives the NextDAW player's channel count), whatever the earlier
    // data read left: here 0x5A, from `LD A,(0x9000)`.
    {
        Emulator emu;
        build_next_emulator(emu);
        nr_write(emu, 0x55, 0xF3);                           // MMU5 = 0xF3: 0xA000 floats
        const uint8_t code[] = {0x3A, 0x00, 0x90,            // LD A,(0x9000)
                                0xDD, 0x21, 0x00, 0xA0,      // LD IX,0xA000
                                0xDD, 0x46, 0x06,            // LD B,(IX+6)
                                0x18, 0xFE};                 // JR $
        for (size_t i = 0; i < sizeof(code); ++i)
            emu.mmu().write(static_cast<uint16_t>(0x8000 + i), code[i]);
        emu.mmu().write(0x9000, 0x5A);
        auto regs = emu.cpu().get_registers();
        regs.PC = 0x8000; regs.SP = 0xFF00; regs.IFF1 = 0; regs.IFF2 = 0;
        emu.cpu().set_registers(regs);
        for (int i = 0; i < 3; ++i) emu.execute_single_instruction();
        regs = emu.cpu().get_registers();
        const uint8_t b = static_cast<uint8_t>(regs.BC >> 8);
        const uint8_t a = static_cast<uint8_t>(regs.AF >> 8);
        check("SRL-13",
              "LD B,(IX+6) through a floating page loads B with the displacement byte 0x06, the last "
              "port-A read before the data cycle (the opcode fetch, the operand and the earlier data "
              "read 0x5A all load the latch) -- VHDL zxnext_top_issue2.vhd:1355-1370, zxnext.vhd:"
              "1864-1865, 3155",
              a == 0x5A && b == 0x06, fmt("A=0x%02X B=0x%02X (want 0x5A, 0x06)", a, b));
    }

    // SRL-14: the DMA reads through the same port A. A memory-to-memory copy of two bytes
    // from 0x9FFF (an SRAM byte, 0x77) and 0xA000 (floating, MMU5 = 0xF3) moves the SRAM byte
    // twice: the second read returns what the DMA's own first read left in the latch. The
    // CPU's fetches are not in play, so the order of the DMA and the CPU does not matter.
    {
        Emulator emu;
        build_next_emulator(emu);
        nr_write(emu, 0x55, 0xF3);
        for (uint16_t a = 0x8000; a < 0x8010; ++a) emu.mmu().write(a, 0x40);   // LD B,B
        emu.mmu().write(0x9FFF, 0x77);
        emu.mmu().write(0x9100, 0x00);
        emu.mmu().write(0x9101, 0x00);
        auto regs = emu.cpu().get_registers();
        regs.PC = 0x8000; regs.SP = 0xFF00; regs.IFF1 = 0; regs.IFF2 = 0;
        emu.cpu().set_registers(regs);
        Dma& d = emu.dma();
        auto w = [&](uint8_t v) { d.write(v, false); };
        w(0x7D); w(0xFF); w(0x9F); w(0x02); w(0x00);         // R0: A = 0x9FFF, len 2
        w(0x14); w(0x10);                                    // R1/R2: memory, increment
        w(0xAD); w(0x00); w(0x91);                           // R4: continuous, B = 0x9100
        w(0xCF); w(0x87);                                    // LOAD, ENABLE
        emu.execute_single_instruction();
        const uint8_t b0 = emu.mmu().peek(0x9100), b1 = emu.mmu().peek(0x9101);
        check("SRL-14",
              "a DMA copy of 0x9FFF (SRAM, 0x77) and 0xA000 (floating, MMU5 = 0xF3) moves 0x77 twice: "
              "the DMA's SRAM read loads the latch and its floating read returns it, not 0xFF -- VHDL "
              "zxnext.vhd:1864-1865 (cpu_di on the shared bus), zxnext_top_issue2.vhd:1355-1370",
              b0 == 0x77 && b1 == 0x77, fmt("copied 0x%02X 0x%02X (want 0x77 0x77)", b0, b1));
    }
}

// SRL-16: a HOST-side read of guest memory is not a bus cycle. A snapshot saved
// while the guest runs (NexSaver::save reads the slots through the Mmu) must not
// load the SRAM port-A latch, or the next floating read of the program would
// depend on whether the user saved: no VHDL oracle (the FPGA has no host), the
// invariant is the one SRL-10 states for the debugger.
static void test_srl_host_reads() {
    set_group("SRL SRAM port-A latch (GH #587)");
    Emulator emu;
    build_next_emulator(emu);
    nr_write(emu, 0x55, 0xF3);                           // MMU5 = 0xF3: 0xA000 floats
    emu.mmu().write(0x9000, 0x5A);
    (void)emu.mmu().read(0x9000);                        // the guest's last port-A byte: 0x5A
    auto result = NexSaver::save(emu);                   // reads every mapped 8 KB slot
    const uint8_t latch = emu.mmu().sram_a_dat();
    const uint8_t fl = emu.mmu().read(0xA000);
    check("SRL-16",
          "saving a .nex (host-side reads of the whole map) leaves the SRAM port-A latch at the "
          "guest's last byte 0x5A, so the next floating read still returns it",
          !result.data.empty() && latch == 0x5A && fl == 0x5A,
          fmt("saved=%zu latch=0x%02X floating read 0x%02X", result.data.size(), latch, fl));
}

// GH #587 review 1 (F3, F4): the debugger's predictions follow the CPU through a floating slot,
// and every host-side reader of guest memory leaves the SRAM port-A latch alone (the siblings of
// SRL-16). The latch is primed through the seam to 0x5A, which none of the bytes read holds.
static EmulatorConfig srl_cfg(MachineType t) {
    EmulatorConfig cfg;
    cfg.type = t;
    cfg.rewind_buffer_frames = 0;
    return cfg;
}

static void test_srl_more() {
    set_group("SRL SRAM port-A latch (GH #587)");

    // SRL-21: `LD A,n` at 0x9FFF with MMU5 = 0xF3: the operand byte is read from a floating slot, so it is
    // the last byte port A gave, the opcode 0x3E. The debugger's prediction (the bytes, the data reader and
    // the trace entry's opcode bytes) says what the CPU then does. VHDL zxnext_top_issue2.vhd:1355-1370,
    // zxnext.vhd:1864-1865.
    {
        Emulator emu;
        build_next_emulator(emu);
        nr_write(emu, 0x55, 0xF3);
        emu.mmu().write(0x9FFF, 0x3E);                       // LD A,n
        auto regs = emu.cpu().get_registers();
        regs.PC = 0x9FFF; regs.SP = 0xFF00; regs.IFF1 = 0; regs.IFF2 = 0; regs.AF = 0x0000;
        emu.cpu().set_registers(regs);
        emu.mmu().set_sram_a_dat(0x11);                      // the latch before the instruction
        uint8_t pred[4] = {};
        emu.predict_instruction_bytes(0x9FFF, pred);
        const auto reader = emu.predict_data_reader(0x9FFF);
        const uint8_t data_pred = reader(0xA000);
        emu.execute_single_instruction();
        const uint8_t a = static_cast<uint8_t>(emu.cpu().get_registers().AF >> 8);
        check("SRL-21",
              "LD A,n at 0x9FFF with MMU5=0xF3 loads A with the opcode byte 0x3E (the last port-A byte), "
              "and the debugger's prediction of the instruction bytes agrees with the CPU; the data "
              "reader answers the latch as it stood before the instruction (0x11)",
              a == 0x3E && pred[0] == 0x3E && pred[1] == 0x3E && data_pred == 0x11,
              fmt("A=0x%02X predicted %02X %02X data=%02X (want 3E 3E 3E / 0x11)", a, pred[0], pred[1], data_pred));
    }

    // SRL-27: an instruction fetched from a floating slot: every byte of it is the latch (0x40 = LD B,B), and
    // the prediction says so before the CPU runs it.
    {
        Emulator emu;
        build_next_emulator(emu);
        nr_write(emu, 0x55, 0xF3);
        auto regs = emu.cpu().get_registers();
        regs.PC = 0xA000; regs.SP = 0xFF00; regs.IFF1 = 0; regs.IFF2 = 0;
        emu.cpu().set_registers(regs);
        emu.mmu().set_sram_a_dat(0x40);
        uint8_t pred[4] = {};
        emu.predict_instruction_bytes(0xA000, pred);
        emu.execute_single_instruction();
        const uint16_t pc = emu.cpu().get_registers().PC;
        check("SRL-27",
              "PC in a floating slot executes the latch (0x40, LD B,B: PC advances by one) and the "
              "prediction of its first byte is that latch -- VHDL zxnext.vhd:1864-1865",
              pc == 0xA001 && pred[0] == 0x40 && pred[1] == 0x40,
              fmt("PC=0x%04X predicted %02X %02X (want 0xA001, 40 40)", pc, pred[0], pred[1]));
    }

    // SRL-28: code in bank 5 (the BRAM): its opcode fetch leaves the latch alone, so the operand read from the
    // floating slot after it is the PRIMED latch, and the debugger's prediction (which must not load the
    // latch from a BRAM byte) says the same as the CPU does. VHDL zxnext.vhd:2961 (bank5 = MMU pages 0x0A/0x0B),
    // :3061 (sram_pre_active excludes it, so no sram_req), :1860-1861 (cpu_di from cpu_bank5_do).
    {
        Emulator emu;
        build_next_emulator(emu);
        nr_write(emu, 0x54, 0xF3);                           // MMU4 = 0xF3: 0x8000 floats
        emu.mmu().write(0x7FFF, 0x3E);                       // LD A,n in slot 3 = page 0x0B, the bank-5 BRAM
        auto regs = emu.cpu().get_registers();
        regs.PC = 0x7FFF; regs.SP = 0xFF00; regs.IFF1 = 0; regs.IFF2 = 0; regs.AF = 0x0000;
        emu.cpu().set_registers(regs);
        emu.mmu().set_sram_a_dat(0x11);
        uint8_t pred[4] = {};
        emu.predict_instruction_bytes(0x7FFF, pred);
        emu.execute_single_instruction();
        const uint8_t a = static_cast<uint8_t>(emu.cpu().get_registers().AF >> 8);
        check("SRL-28",
              "LD A,n at 0x7FFF in the bank-5 BRAM with MMU4=0xF3: the BRAM fetch leaves the latch at 0x11, so A = 0x11 "
              "and the prediction of the bytes is 3E 11, like the CPU",
              a == 0x11 && pred[0] == 0x3E && pred[1] == 0x11,
              fmt("A=0x%02X predicted %02X %02X (want 0x11 / 3E 11)", a, pred[0], pred[1]));
    }

    // SRL-22 / SRL-23: the SZX and SNA savers read the whole map of a 48K machine.
    {
        Emulator emu;
        emu.init(srl_cfg(MachineType::ZX48K));
        emu.mmu().set_sram_a_dat(0x5A);
        auto r = SzxSaver::save(emu);
        check("SRL-22", "SzxSaver::save() of a 48K machine (host-side reads of every slot) leaves the SRAM port-A latch at 0x5A",
              !r.data.empty() && emu.mmu().sram_a_dat() == 0x5A,
              fmt("saved=%zu latch=0x%02X", r.data.size(), emu.mmu().sram_a_dat()));
    }
    std::vector<uint8_t> sna;
    {
        Emulator emu;
        emu.init(srl_cfg(MachineType::ZX48K));
        emu.mmu().set_sram_a_dat(0x5A);
        std::string error;
        sna = SnaSaver::save(emu, &error);
        check("SRL-23", "SnaSaver::save() of a 48K machine leaves the SRAM port-A latch at 0x5A",
              !sna.empty() && emu.mmu().sram_a_dat() == 0x5A,
              fmt("saved=%zu latch=0x%02X", sna.size(), emu.mmu().sram_a_dat()));
    }

    // SRL-24: loading a .sna pops its PC from the stack through the Mmu; that is a host read.
    {
        std::string path;
        const bool wrote = !sna.empty() && write_temp_file(sna, path);
        Emulator emu;
        emu.init(srl_cfg(MachineType::ZX48K));
        emu.mmu().set_sram_a_dat(0x5A);
        const bool loaded = wrote && emu.load_sna(path);
        if (wrote) std::remove(path.c_str());
        check("SRL-24", "load_sna() (the loader's read of the stacked PC) leaves the SRAM port-A latch at 0x5A",
              loaded && emu.mmu().sram_a_dat() == 0x5A,
              fmt("wrote=%d loaded=%d latch=0x%02X", int(wrote), int(loaded), emu.mmu().sram_a_dat()));
    }

    // SRL-25: the SAVE trap (SA-BYTES) reads the block and the stacked return address.
    {
        Emulator emu;
        char tmp_path[] = "/tmp/jnext-srl-tapesave-XXXXXX";
        const bool ok = g33_setup(emu, tmp_path);
        emu.mmu().set_sram_a_dat(0x5A);
        const bool handled = ok && emu.tap_saver().handle_sa_bytes_trap(emu);
        check("SRL-25", "handle_sa_bytes_trap() (the block and the return address read host-side) leaves the SRAM port-A latch at 0x5A",
              handled && emu.mmu().sram_a_dat() == 0x5A,
              fmt("handled=%d latch=0x%02X", int(handled), emu.mmu().sram_a_dat()));
        unlink(tmp_path);
    }

    // SRL-26: the esxDOS stand-in reads the guest's filespec and the F_WRITE buffer host-side.
    {
        namespace fsys = std::filesystem;
        const fsys::path root = fsys::temp_directory_path() / ("jnext-srl26-" + std::to_string(getpid()));
        std::error_code ec;
        fsys::remove_all(root, ec);
        fsys::create_directories(root, ec);
        EmulatorConfig cfg = srl_cfg(MachineType::ZXN_ISSUE2);
        cfg.esxdos_stub = true;
        cfg.esxdos_stub_root = root.string();
        cfg.esxdos_stub_writable = true;
        Emulator emu;
        emu.init(cfg);
        const char* name = "w.bin";
        for (size_t i = 0; i <= std::strlen(name); ++i)
            emu.mmu().write(static_cast<uint16_t>(0x8000 + i), static_cast<uint8_t>(name[i]));
        emu.mmu().set_sram_a_dat(0x5A);
        Z80Registers r = emu.cpu().get_registers();
        r.AF = static_cast<uint16_t>('*' << 8); r.IX = 0x8000; r.BC = static_cast<uint16_t>((0x02 | 0x0C) << 8);
        const bool opened = emu.cpu().on_esxdos_call && emu.cpu().on_esxdos_call(0x9A, r);
        const uint8_t handle = static_cast<uint8_t>(r.AF >> 8);
        Z80Registers w = emu.cpu().get_registers();
        w.AF = static_cast<uint16_t>(handle << 8); w.IX = 0x8200; w.BC = 16;
        const bool wrote = opened && emu.cpu().on_esxdos_call(0x9E, w);
        check("SRL-26", "F_OPEN (the filespec) and F_WRITE (the buffer) of the esxDOS stand-in leave the SRAM port-A latch at 0x5A",
              opened && wrote && emu.mmu().sram_a_dat() == 0x5A,
              fmt("opened=%d wrote=%d latch=0x%02X", int(opened), int(wrote), emu.mmu().sram_a_dat()));
        fsys::remove_all(root, ec);
    }
}

int main() {
    std::printf("MMU Integration Tests (full-Emulator + port-dispatch)\n");
    std::printf("====================================================\n\n");

    Emulator emu;
    if (!build_next_emulator(emu)) {
        std::printf("FATAL: could not construct Emulator\n");
        return 1;
    }
    std::printf("  Emulator constructed (ZXN_ISSUE2)\n\n");

    test_l2log_tags();
    std::printf("  Group: L2LOG-TAG (SRAM beam log tags) — done\n");

    test_eff7_io_en_gate(emu);
    std::printf("  Group: EF7-IO-EN — done\n");

    test_nr_8c_preserves_nr_mmu(emu);
    std::printf("  Group: V12-MEM-01-NR8C — done\n");

    test_contention_state_round_trip(emu);
    std::printf("  Group: V12-MEM-02-CONT — done\n");

    test_machine_type_round_trip(emu);
    std::printf("  Group: V12-MEM-03-MT — done\n");

    test_nr_69_b7_to_port_123b_b1(emu);
    std::printf("  Group: V13-MEM-01-L2EN — done\n");

    test_machine_switch_clears_rom_in_sram();
    std::printf("  Group: SWITCH (live machine-type re-init) — done\n");

    test_nr03_machine_type_cold_boot_default();
    std::printf("  Group: MT-DEF (NR $03 cold-boot machine-type) — done\n");

    test_task26_mf_sram_backing();
    std::printf("  Group: MF-SRAM (Task 26 MF external-SRAM backing) — done\n");

    test_g156_boot_hold();
    std::printf("  Group: G156-HOLD (NEX boot-hold run_frame() branch) — done\n");

    test_snapsave_szx_roundtrip();
    std::printf("  Group: SNAPSAVE-SZX-RT (Task 13b .szx +3 full round trip) — done\n");

    test_gh324_pentagon_paging();
    std::printf("  Group: PENT-PAGING (GH #324) — done\n");

    test_gh324_pentagon_savers();
    std::printf("  Group: PENT-SAVERS (GH #324) — done\n");

    test_snapsave_szx_refused_for_next();
    std::printf("  Group: SNAPSAVE-SZX-RT-REFUSED (Task 13b .szx refused for Next) — done\n");

    test_snapsave_szx_roundtrip_48k();
    std::printf("  Group: SNAPSAVE-SZX-RT-48K (Task 13b .szx 48K page-set round trip) — done\n");

    test_snapsave_szx_ay();
    std::printf("  Group: SNAPSAVE-SZX-AY (GH #484 .szx AY chunk) - done\n");

    test_snapsave_nex_roundtrip();
    std::printf("  Group: SNAPSAVE-NEX-RT (Task 13b .nex full round trip) — done\n");

    test_loader_reinit();
    std::printf("  Group: LOADER-REINIT (GH #239 loaders re-initialise first) — done\n");

    test_snapsave_sna_machine_boundary();
    std::printf("  Group: SNAPSAVE-SNA (GH #274 .sna machine boundary) — done\n");

    test_g33_tapesave_trap();
    std::printf("  Group: G33-TAPESAVE-TRAP (Task 57 SA-BYTES SAVE trap + gate) — done\n");

    test_g12_attribute_write_tags();
    std::printf("  Group: G12-TAG (GH #278 WP4d: attribute writes carry their own position) — done\n");

    // Last: several groups above never call set_group(), so their rows land
    // in whatever bucket was current. Running this one at the end keeps the
    // per-group breakdown's existing attribution untouched.
    test_gh232_soft_reset_uses_nextreg_state();
    std::printf("  Group: GH232-SOFT-RESET-AXES — done\n");

    test_fsrc09_store_identity();
    test_fsrc17_write_route();
    test_fsrc19_route_offsets();
    test_fsrc10_recorded_fetch();
    test_fsrc16_none_recorded();
    std::printf("  Group: FSRC fetch identity (GH #339) - done\n");

    test_srl_cpu_dma();
    test_srl_host_reads();
    test_srl_more();
    std::printf("  Group: SRL SRAM port-A latch (GH #587) - done\n");

    std::printf("\n====================================\n");
    std::printf("Total: %d Passed: %d Failed: %d Skipped: %zu\n",
                g_total + static_cast<int>(g_skipped.size()),
                g_pass, g_fail, g_skipped.size());

    // Per-group breakdown.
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
