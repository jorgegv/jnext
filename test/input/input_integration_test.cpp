// Input Subsystem Integration Test — full-machine rows re-homed from
// test/input/input_test.cpp (Phase 3 of the Input SKIP-reduction plan,
// 2026-04-21).
//
// These plan rows cannot be exercised against the bare Keyboard /
// Joystick / KempstonMouse classes — they span Keyboard + port_dispatch
// (the '1' & EAR & '1' wrapper at zxnext.vhd:3459 lives one level above
// `Keyboard::read_rows`, in the port-0xFE handler at
// `src/core/emulator.cpp:1107-1129`). They live on the integration tier
// rather than the subsystem tier, and they test observable state via
// the same port path the real Z80 uses (IN A,(0xFE) / OUT (0xFE),A).
//
// Reference plan: doc/design/TASK3-INPUT-SKIP-REDUCTION-PLAN.md, Phase 3.
// Reference structural template: test/ctc_interrupts/ctc_interrupts_test.cpp.
//
// VHDL oracle for port 0xFE byte assembly (zxnext.vhd:3459):
//   port_fe_dat_0 <= '1' & (i_AUDIO_EAR or port_fe_ear) & '1' & i_KBD_COL
//
// jnext implementation (src/core/emulator.cpp:1107-1129):
//   result = 0xE0 | (keyboard_.read_rows(addr_high) & 0x1F)
//   if a tape is playing, bit 6 is overwritten by the tape EAR bit.
//
// Note on the EAR bit (corrected for GH #51): bit 6 is
// `i_AUDIO_EAR or port_fe_ear` (zxnext.vhd:3459). `i_AUDIO_EAR` is the
// output of `ear_relax` (zxnext_top_issue2.vhd:662-676), a
// symmetric_relaxation whose i_relax_0 AND i_relax_1 are both
// `zxn_issue2_fe_mic` (= port_fe_mic AND nr_08_keyboard_issue2,
// zxnext.vhd:1636). Per symmetric_relaxation.vhd:83-92 the output is
// FORCED to that value once the input has been stable for ~1152 us,
// whichever level it was stable at — the block exists to "RELAX STUCK AT
// ONE TO ZERO" (top_issue2.vhd:644-660). So with no tape signal and
// issue-2 keyboard mode off, i_AUDIO_EAR = 0 and idle port 0xFE reads:
//   * 0xBF when no key is pressed  (the plan value)
//   * 0xBE when CAPS SHIFT is pressed (the plan value)
// These rows previously asserted 0xFF/0xFE, matching jnext's
// `audio_ear_eff = 1` default rather than the VHDL. That defect is
// GH #51 and is fixed; the rows now assert the plan/VHDL values.
//
// Run: ./build/test/input_int_test

#include "core/emulator.h"
#include "core/emulator_config.h"
#include "input/keyboard.h"
#include "input/joystick.h"
#include "input/joystick_dispatcher.h"
#include "input/gamepad_host.h"
#include "input/membrane_stick.h"
#include "input/emu_fnkeys.h"
#include "platform/emulator_boot.h"
#include "platform/host_key_latch.h"
#include "port/nextreg.h"
#include "core/saveable.h"
#include "debug/debugger.h"

#include <algorithm>
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <functional>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include <unistd.h>

#include <SDL3/SDL.h>
#include <spdlog/sinks/ostream_sink.h>
#include <memory>
#include <sstream>
#include "core/log.h"
#include "../row_id.h"
#include "gpa_fixture.h"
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
    std::string id;
    std::string reason;
};
std::vector<SkipNote> g_skipped;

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

void skip(const char* id, const char* reason) {
    report_row_id(id);
    g_skipped.push_back({id, reason});
}

std::string hex2(uint8_t v) {
    char buf[8];
    std::snprintf(buf, sizeof(buf), "0x%02X", v);
    return buf;
}

} // namespace

// ── Emulator construction helpers ─────────────────────────────────────

static bool build_next_emulator(Emulator& emu) {
    EmulatorConfig cfg;
    cfg.type = MachineType::ZXN_ISSUE2;
    cfg.rewind_buffer_frames = 0;
    emu.init(cfg);
    return true;
}

static void fresh(Emulator& emu) {
    build_next_emulator(emu);
}

// Read port 0xFE for a given upper address byte (controls row-select).
static uint8_t read_fe(Emulator& emu, uint8_t addr_high) {
    const uint16_t port = static_cast<uint16_t>((addr_high << 8) | 0xFE);
    return emu.port().in(port);
}

// Write a NextREG through the real port path — OUT (0x243B),reg /
// OUT (0x253B),val, exactly as guest code does.
static void nr_write(Emulator& emu, uint8_t reg, uint8_t val) {
    emu.port().out(0x243B, reg);
    emu.port().out(0x253B, val);
}

static std::string detail(const char* f, int a, int b = 0) {
    char buf[160];
    std::snprintf(buf, sizeof(buf), f, a, b);
    return std::string(buf);
}

// ══════════════════════════════════════════════════════════════════════
// Section A — KBD-22 / KBD-23 — full port 0xFE byte assembly
// VHDL: zxnext.vhd:3459 (composition); src/core/emulator.cpp:1107-1129
// ══════════════════════════════════════════════════════════════════════

static void test_kbd_full_fe(Emulator& emu) {
    set_group("KBD-FE");

    // KBD-22: full port 0xFE byte with no key pressed.
    //
    // Plan expected = 0xBF (EAR = 0), and that is what the VHDL gives:
    // bits {7,5} hard-wired '1' (zxnext.vhd:3459), bit 6 = relaxed EAR = 0
    // with no tape and issue-2 mode off (see the header note), bits 4..0 =
    // 0x1F (no keys, membrane.vhd:251). Combined: 0xBF.
    {
        fresh(emu);
        const uint8_t v = read_fe(emu, 0xFE);           // 0xFEFE — row 0 selected
        const bool bit7 = (v & 0x80) != 0;
        const bool bit6 = (v & 0x40) != 0;
        const bool bit5 = (v & 0x20) != 0;
        const uint8_t cols = v & 0x1F;
        char detail[128];
        std::snprintf(detail, sizeof(detail),
                      "got=0x%02X bit7=%d bit6_EAR=%d bit5=%d cols=0x%02X "
                      "(want 0xBF idle: EAR relaxes to 0)",
                      v, bit7, bit6, bit5, cols);
        check("KBD-22",
              "port 0xFE no key, EAR idle → bits 7/5 = 1, bit 6 = 0, cols = 0x1F "
              "(= 0xBF)  (zxnext.vhd:3459 + top_issue2.vhd:662-676)",
              bit7 && !bit6 && bit5 && cols == 0x1F && v == 0xBF,
              detail);
    }

    // KBD-23: full port 0xFE byte with CAPS SHIFT pressed.
    // membrane.vhd:236, 242 — CS is matrix row 0, col 0; pressing it
    // clears bit 0 of the 5-bit column field on a row-0-selected read.
    // Combined with bits 7/5 = 1 and EAR idle = 0 → 0xA0 | 0x1E = 0xBE.
    {
        fresh(emu);
        emu.keyboard().set_key(SDL_SCANCODE_LSHIFT, true);  // = (0,0) = CAPS SHIFT (#115)
        const uint8_t v = read_fe(emu, 0xFE);               // row 0 selected
        const bool bit7 = (v & 0x80) != 0;
        const bool bit6 = (v & 0x40) != 0;
        const bool bit5 = (v & 0x20) != 0;
        const uint8_t cols = v & 0x1F;
        char detail[128];
        std::snprintf(detail, sizeof(detail),
                      "got=0x%02X bit7=%d bit6_EAR=%d bit5=%d cols=0x%02X "
                      "(want bits7/5=1, bit6=0, cols=0x1E, full byte=0xBE idle)",
                      v, bit7, bit6, bit5, cols);
        check("KBD-23",
              "port 0xFE CS pressed → cols = 0x1E (bit 0 clear), full byte = 0xBE idle  "
              "(zxnext.vhd:3459 + membrane.vhd:236, 242)",
              bit7 && !bit6 && bit5 && cols == 0x1E && v == 0xBE,
              detail);
    }
}

// ══════════════════════════════════════════════════════════════════════
// Section B — FE-01..FE-05 — port 0xFE format + issue-2 + expansion-bus
// VHDL: zxnext.vhd:3459 (layout), 3468 (expansion-bus AND), 5182 (NR 0x08
//       issue-2)
// ══════════════════════════════════════════════════════════════════════

static void test_fe_format(Emulator& emu) {
    set_group("FE");

    // FE-01: No keys, EAR=0 → 0xBF (the plan value; see header note).
    //
    // Functional duplicate of KBD-22 — the plan rows describe the same
    // observable. Kept as a separate row so the FE-* group reflects the
    // plan numbering; the structural-invariant assertion is identical.
    {
        fresh(emu);
        const uint8_t v = read_fe(emu, 0xFE);
        check("FE-01",
              "port 0xFE no keys, EAR idle → 0xBF (idle bit 6 = 0)  "
              "(zxnext.vhd:3459 — duplicate of KBD-22)",
              v == 0xBF,
              "got=" + hex2(v) + " expected=0xBF (EAR relaxes low)");
    }

    // FE-02: i_AUDIO_EAR high → bit 6 = 1.
    // VHDL zxnext.vhd:3459 — bit 6 = i_AUDIO_EAR OR port_fe_ear. With no
    // tape loaded the only way to drive i_AUDIO_EAR high is the issue-2
    // MIC feedback that the relaxation block relaxes TO: i_relax_0/1 =
    // zxn_issue2_fe_mic = port_fe_mic AND nr_08_keyboard_issue2
    // (zxnext.vhd:1636, top_issue2.vhd:674-675). Set NR 0x08 bit 0 and
    // MIC (OUT 0xFE bit 3), with EAR-out (bit 4) held low so the OR term
    // cannot mask the result.
    {
        fresh(emu);
        const uint8_t nr08 = emu.nextreg().cached(0x08);
        emu.nextreg().write(0x08, static_cast<uint8_t>(nr08 | 0x01));
        emu.port().out(0x00FE, 0x08);                 // MIC = 1, EAR out = 0
        const uint8_t v = read_fe(emu, 0xFE);
        check("FE-02",
              "i_AUDIO_EAR driven high (issue-2 MIC relaxation) → port 0xFE "
              "bit 6 = 1  (zxnext.vhd:3459 + :1636 + top_issue2.vhd:674-675)",
              (v & 0x40) != 0,
              "got=" + hex2(v) + " expected bit 6 set");
    }

    // FE-03: Write OUT 0xFE bit 4 high (port_fe_ear = 1), then read back
    // → bit 6 = 1.
    //
    // VHDL zxnext.vhd:3459 — bit 6 = i_AUDIO_EAR OR port_fe_ear, where
    // port_fe_ear is the latch driven by OUT 0xFE bit 4 (:3598). jnext
    // models both terms; now that GH #51 has fixed i_AUDIO_EAR to relax
    // to 0 in idle, this row is genuinely discriminative for the
    // port_fe_ear term instead of passing on a stuck-high i_AUDIO_EAR.
    {
        fresh(emu);
        emu.port().out(0x00FE, 0x10);                 // OUT 0xFE,0x10 (bit 4 = 1)
        const uint8_t v = read_fe(emu, 0xFE);
        check("FE-03",
              "OUT 0xFE bit 4=1 then IN 0xFE → bit 6 = 1  "
              "(zxnext.vhd:3459 OR-term + :3598 port_fe_ear latch)",
              (v & 0x40) != 0,
              "got=" + hex2(v) + " expected bit 6 set");
    }

    // FE-04: NR 0x08 bit 0 = 1 (issue-2 keyboard mode), MIC=1, EAR=0
    // → bit 6 reflects MIC; MIC=0, EAR=0 → bit 6 = 0.
    //
    // VHDL zxnext.vhd:5182 (nr_08_keyboard_issue2) + :1636
    // (o_AUDIO_ISSUE2_FE_MIC = port_fe_mic AND nr_08_keyboard_issue2)
    // + :3459 (bit 6 = i_AUDIO_EAR OR port_fe_ear). In the no-tape idle
    // regime the symmetric_relaxation at zxnext_top_issue2.vhd:662
    // collapses i_AUDIO_EAR to port_fe_mic AND nr_08_keyboard_issue2
    // (steady state, i_relax_0 = i_relax_1 = zxn_issue2_fe_mic).
    //
    // jnext (src/core/emulator.cpp port 0xFE read handler) implements
    // the steady-state approximation:
    //   audio_ear_eff = tape ? tape_bit
    //                 : issue2 ? port_fe_mic
    //                          : 1;
    //   bit 6 = audio_ear_eff OR port_fe_ear;
    //
    // Verify the issue-2 delta: with NR 0x08 bit 0 = 1 and EAR (bit 4)
    // held at 0, bit 6 tracks the MIC (bit 3) value written by OUT 0xFE.
    // Cross-check the negative side: with NR 0x08 bit 0 = 0 (issue-3),
    // MIC does NOT leak into bit 6 — bit 6 stays LOW, because
    // zxn_issue2_fe_mic is gated to 0 and the relaxation output with it.
    {
        fresh(emu);
        // Enable issue-2 mode (NR 0x08 bit 0 = 1). Preserve the
        // firmware-default upper bits by OR-ing into the cached byte.
        const uint8_t nr08_cur = emu.nextreg().cached(0x08);
        emu.nextreg().write(0x08, static_cast<uint8_t>(nr08_cur | 0x01));

        // OUT 0xFE with MIC=1 (bit 3 = 1), EAR=0 (bit 4 = 0).
        emu.port().out(0x00FE, 0x08);
        const uint8_t v_mic1 = read_fe(emu, 0xFE);

        // OUT 0xFE with MIC=0, EAR=0.
        emu.port().out(0x00FE, 0x00);
        const uint8_t v_mic0 = read_fe(emu, 0xFE);

        const bool issue2_mic_tracks =
            ((v_mic1 & 0x40) != 0) &&   // MIC=1 → bit 6 = 1
            ((v_mic0 & 0x40) == 0);     // MIC=0 → bit 6 = 0

        // Negative: issue-3 mode (NR 0x08 bit 0 = 0), MIC does NOT leak.
        fresh(emu);
        const uint8_t nr08_fresh = emu.nextreg().cached(0x08);
        emu.nextreg().write(0x08, static_cast<uint8_t>(nr08_fresh & ~0x01));
        emu.port().out(0x00FE, 0x00);
        const uint8_t v_i3_mic0 = read_fe(emu, 0xFE);
        emu.port().out(0x00FE, 0x08);
        const uint8_t v_i3_mic1 = read_fe(emu, 0xFE);
        const bool issue3_mic_no_leak =
            ((v_i3_mic0 & 0x40) == 0) && ((v_i3_mic1 & 0x40) == 0);

        char detail[192];
        std::snprintf(detail, sizeof(detail),
                      "issue2: v_mic1=0x%02X v_mic0=0x%02X | "
                      "issue3: v_mic0=0x%02X v_mic1=0x%02X",
                      v_mic1, v_mic0, v_i3_mic0, v_i3_mic1);
        check("FE-04",
              "NR 0x08 bit 0 = 1 (issue-2) → port 0xFE bit 6 tracks MIC "
              "(OUT bit 3); bit 0 = 0 (issue-3) → no leak  "
              "(zxnext.vhd:5182 + :1636 + :3459; steady-state "
              "symmetric_relaxation per top_issue2.vhd:662)",
              issue2_mic_tracks && issue3_mic_no_leak,
              detail);
    }

    // WONT FE-04A — G44: dynamic symmetric_relaxation transient on tape
    // edges. (Task 8 Tier 3 W2, retired 2026-04-28.)
    //
    // VHDL oracle: zxnext_top_issue2.vhd:662 instantiates symmetric_relaxation
    // (misc/symmetric_relaxation.vhd) with COUNTER_SIZE=6 (≈1152 µs) on the
    // EAR-input path:
    //   i_sig          = ear_port_i_qq XOR NOT zxn_pi_fe_ear   (K7 tape pin)
    //   i_relax_0      = zxn_issue2_fe_mic
    //   i_relax_1      = zxn_issue2_fe_mic     (= port_fe_mic AND
    //                                              nr_08_keyboard_issue2)
    //   o_sig (= i_AUDIO_EAR) → port-0xFE bit 6 (zxnext.vhd:3459)
    //
    // The combinational output (symmetric_relaxation.vhd:89-93) when the
    // counter has saturated (sig stable for 1152 µs) is:
    //   sig_relaxed = (i_relax_0 AND NOT sig) OR (i_relax_1 AND sig)
    // With i_relax_0 = i_relax_1 = MIC, this collapses to MIC regardless of
    // sig — i.e. MIC changes propagate instantly through the AND-OR while
    // counter is saturated. The counter only resets on i_sig edges (driven
    // by the K7 tape pin), not on MIC writes.
    //
    // Why retired as WONT (rather than implemented):
    //
    // 1. NO-TAPE REGIME (jnext's only stimulus path for issue-2 MIC→EAR
    //    feedback): the K7 pin is idle (constant), counter is permanently
    //    saturated, and the model collapses to MIC bit-exactly as the
    //    current implementation already does (emulator.cpp:1615-1619,
    //    `audio_ear_eff = beeper_.mic() ? 1 : 0` when issue-2 enabled and
    //    no tape playing). Implementing the relaxation counter would add
    //    ~150 lines of state for ZERO observable difference in this regime.
    //    The FE-04 row (steady-state) already validates this path and
    //    passes.
    //
    // 2. TAPE-PLAYBACK REGIME (where the transient would be observable):
    //    jnext's port-0xFE handler bypasses i_AUDIO_EAR composition
    //    entirely during tape playback (emulator.cpp:1606-1614 routes the
    //    tape bit directly to audio_ear_eff via tape_.tick_realtime() /
    //    tzx_tape_.update() / wav_tape_.get_ear_bit()). To make the
    //    transient observable we would have to:
    //      (a) stop bypassing the issue-2 path during tape playback;
    //      (b) feed the tape EAR bit through a 6-bit relaxation counter
    //          clocked at CLK_28_MEMBRANE_EN (≈54.6 kHz);
    //      (c) OR the relaxed output with port_fe_ear and re-compose bit 6.
    //    That is a Tape-subsystem refactor (not a Beeper/Keyboard
    //    accessor add as KNOWN-GAPS G44 originally proposed). Risk of
    //    regressing all six tape-loading tests for a niche issue-2 corner
    //    case is high; reward (one issue-2 16K tape-loading edge) is low.
    //
    // 3. CROSS-EMULATOR PARITY: FUSE and ZEsarUX both treat issue-2 as a
    //    pure digital MIC→EAR collapse (no analogue time-constant), and
    //    the canonical issue-2 software (Jet Set Willy 16K, etc.) runs
    //    bit-faithfully under that model.
    //
    // Conscious decision not to implement. This is the analogue path
    // ringing on tape-edge transitions on issue-2 boards — a genuine
    // hardware artefact but unobservable through the emulator's tape
    // stack and unobservable through any non-tape stimulus.
    // Future revisit gate: an actual issue-2 tape-loading regression that
    // the digital model cannot decode (no such case in scope today).

    // WONT FE-05: Expansion-bus AND with port_fe_bus (VHDL zxnext.vhd:3468,
    // :3453). Emulating a physical expansion-bus aggregator (i_BUS_DI,
    // expbus_eff_en, NR 0x8A port_propagate_fe routing) makes no sense on
    // a software emulator — no cart slot, no external device. port_fe_bus
    // idles 0xFF in VHDL and the AND is a no-op, which is what jnext
    // already does implicitly. Conscious decision not to implement.
}

// ══════════════════════════════════════════════════════════════════════
// Section C — FE-READ — BP-04, BP-20..23 re-homed from audio_test
// VHDL oracles:
//   zxnext.vhd:3459   port_fe_dat_0 <= '1' & (i_AUDIO_EAR or port_fe_ear)
//                                       & '1' & i_KBD_COL
//   zxnext.vhd:3604   port_fe_border latched from port_fe_reg(2 downto 0)
//                     — OUT-only, never exposed in the read byte
//   zxnext.vhd:3463..3468  i_KBD_COL mux + port_fe_bus AND
//
// These rows live in the Audio subsystem's plan under the "Beeper / port
// 0xFE" heading but their behaviour is entirely composed at the
// Emulator-wrapper layer (src/core/emulator.cpp:1163-1185) on top of
// Keyboard::read_rows(), not inside the Audio subsystem at all. Re-homed
// here where the full-machine read path is exercised.
// ══════════════════════════════════════════════════════════════════════

static void test_fe_read(Emulator& emu) {
    set_group("FE-READ");

    // BP-04: port 0xFE READ — border bits [2:0] NOT exposed (border is
    // OUT-only).
    // VHDL zxnext.vhd:3604 latches port_fe_border from port_fe_reg(2:0)
    // but the read composition at :3459 only uses '1' & EAR & '1' &
    // i_KBD_COL — no border bits. jnext mirrors this:
    // src/core/emulator.cpp:1166 assembles 0xE0 | (cols & 0x1F) with no
    // border term; the OUT handler at :1182 only calls
    // renderer_.ula().set_border().
    // ID note: BP-04 is REUSED here, not relocated, from the Audio plan's
    // dropped BP-04 row. That row's claim was write-side (OUT 0xFE
    // bits[2:0] sets border colour, zxnext.vhd:3593/3604) and is covered
    // independently by the still-live BP-01 row in
    // test/audio/audio_port_dispatch_test.cpp:369. This row asserts the
    // opposite direction (read does not leak border).
    // Strengthened assertion (Wave D critic follow-up): sweep three
    // border values (0x00, 0x05, 0x07). If border leaked into the read
    // path at all, the low-3 bits of the read byte would track the
    // border value across the sweep (0x00 → 0x00, 0x05 → 0x05, 0x07 →
    // 0x07). Instead all three reads must return an identical
    // 0xBF byte (idle, no keys, bits [4:0] = 0x1F, low3 = 0x07, EAR = 0).
    {
        fresh(emu);
        emu.port().out(0x00FE, 0x00);            // border = 0 (BLACK)
        const uint8_t v0 = read_fe(emu, 0xFE);
        emu.port().out(0x00FE, 0x05);            // border = 5 (CYAN)
        const uint8_t v5 = read_fe(emu, 0xFE);
        emu.port().out(0x00FE, 0x07);            // border = 7 (WHITE)
        const uint8_t v7 = read_fe(emu, 0xFE);
        const bool all_full = (v0 == 0xBF) && (v5 == 0xBF) && (v7 == 0xBF);
        check("BP-04",
              "port 0xFE READ — border bits [2:0] NOT exposed across 0/5/7 sweep  "
              "(zxnext.vhd:3459+3604; emulator.cpp:1163-1185)",
              all_full,
              "v0=" + hex2(v0) + " v5=" + hex2(v5) + " v7=" + hex2(v7) +
              " (expect 0xBF on all three — border must not leak into read)");
    }

    // BP-20: port 0xFE READ — bit 6 = EAR OR port_fe_ear.
    // VHDL zxnext.vhd:3459 defines bit 6 as (i_AUDIO_EAR or port_fe_ear).
    // Both terms are modelled. Assert the OR directly: idle (no tape,
    // issue-3, EAR out low) → bit 6 = 0; after OUT 0xFE bit 4 = 1 the
    // port_fe_ear latch (:3598) drives it to 1.
    {
        fresh(emu);
        emu.port().out(0x00FE, 0x00);
        const uint8_t v_idle = read_fe(emu, 0xFE);
        emu.port().out(0x00FE, 0x10);
        const uint8_t v_ear  = read_fe(emu, 0xFE);
        check("BP-20",
              "port 0xFE READ — bit 6 = i_AUDIO_EAR OR port_fe_ear: 0 idle, "
              "1 after OUT 0xFE bit 4  (zxnext.vhd:3459 + :3598)",
              (v_idle & 0x40) == 0 && (v_ear & 0x40) != 0,
              "idle=" + hex2(v_idle) + " ear_out=" + hex2(v_ear));
    }

    // BP-21: port 0xFE READ — bit 5 fixed-high.
    // VHDL zxnext.vhd:3459 — bit 5 is the literal '1' between the EAR OR
    // term and the keyboard column field. jnext: the 0xE0 base of the
    // read handler (emulator.cpp:1166) unconditionally sets bit 5.
    // Verify across multiple stimuli: idle, with a key pressed, after an
    // OUT with various data — bit 5 must remain 1.
    {
        fresh(emu);
        const uint8_t v_idle = read_fe(emu, 0xFE);

        emu.keyboard().set_key(SDL_SCANCODE_LSHIFT, true);  // CAPS SHIFT (#115)
        const uint8_t v_key = read_fe(emu, 0xFE);

        emu.port().out(0x00FE, 0x00);                       // border=0, EAR=0, MIC=0
        const uint8_t v_out0 = read_fe(emu, 0xFE);
        emu.port().out(0x00FE, 0xFF);                       // border=7, EAR=1, MIC=1
        const uint8_t v_outf = read_fe(emu, 0xFE);

        const bool all_bit5_high =
            ((v_idle & 0x20) != 0) && ((v_key & 0x20) != 0) &&
            ((v_out0 & 0x20) != 0) && ((v_outf & 0x20) != 0);
        char detail[128];
        std::snprintf(detail, sizeof(detail),
                      "idle=0x%02X key=0x%02X out0=0x%02X outf=0x%02X "
                      "(all must have bit 5 set)",
                      v_idle, v_key, v_out0, v_outf);
        check("BP-21",
              "port 0xFE READ — bit 5 fixed-high across idle/key/OUT  "
              "(zxnext.vhd:3459 literal '1'; emulator.cpp:1166 0xE0 base)",
              all_bit5_high,
              detail);
    }

    // BP-22: port 0xFE READ — bits [4:0] = keyboard column mux for
    // A[15:8].
    // VHDL zxnext.vhd:3463-3468 implements the row-select AND: for each
    // row whose address line is LOW (active-low), that row's 5-bit
    // column state is folded into the output. jnext:
    // Keyboard::read_rows(addr_high) does exactly this (see
    // keyboard.cpp; membrane.vhd:251 is the underlying AND tree).
    //
    // Test: press V (row 0, col 4) and verify:
    //   * addr_high = 0xFE (A8=0 → row 0 selected): bit 4 of cols = 0
    //   * addr_high = 0xFD (A9=0 → row 1 selected): cols = 0x1F (key
    //     not in selected row — all released)
    //   * addr_high = 0x00 (all rows selected): bit 4 = 0 (row 0 folds
    //     in)
    {
        fresh(emu);
        emu.keyboard().set_key(SDL_SCANCODE_V, true);       // row 0 col 4
        const uint8_t row0  = read_fe(emu, 0xFE);           // row 0 only
        const uint8_t row1  = read_fe(emu, 0xFD);           // row 1 only
        const uint8_t allrs = read_fe(emu, 0x00);           // all rows

        const uint8_t row0_cols  = row0 & 0x1F;
        const uint8_t row1_cols  = row1 & 0x1F;
        const uint8_t allrs_cols = allrs & 0x1F;

        // Row 0 selected: col 4 pressed → bit 4 = 0, cols = 0x0F.
        // Row 1 selected: nothing pressed in row 1 → cols = 0x1F.
        // All rows selected: row 0 folds in → bit 4 = 0, cols = 0x0F.
        char detail[128];
        std::snprintf(detail, sizeof(detail),
                      "row0=0x%02X cols=0x%02X row1=0x%02X cols=0x%02X "
                      "all=0x%02X cols=0x%02X (V pressed at row 0 col 4)",
                      row0, row0_cols, row1, row1_cols, allrs, allrs_cols);
        check("BP-22",
              "port 0xFE READ — bits [4:0] = keyboard column mux for A[15:8]  "
              "(zxnext.vhd:3463-3468 + membrane.vhd:251; Keyboard::read_rows)",
              row0_cols == 0x0F && row1_cols == 0x1F && allrs_cols == 0x0F,
              detail);
    }

    // BP-23: port 0xFE READ — bit 7 fixed-high.
    // VHDL zxnext.vhd:3459 — bit 7 is the literal '1' at the MSB of the
    // port_fe_dat_0 composition. jnext: the 0xE0 base
    // (emulator.cpp:1166) unconditionally sets bit 7. Same stimulus
    // sweep as BP-21 — bit 7 must remain 1 across idle/key/OUT.
    {
        fresh(emu);
        const uint8_t v_idle = read_fe(emu, 0xFE);

        emu.keyboard().set_key(SDL_SCANCODE_LSHIFT, true);  // CAPS SHIFT (#115)
        const uint8_t v_key = read_fe(emu, 0xFE);

        emu.port().out(0x00FE, 0x00);
        const uint8_t v_out0 = read_fe(emu, 0xFE);
        emu.port().out(0x00FE, 0xFF);
        const uint8_t v_outf = read_fe(emu, 0xFE);

        const bool all_bit7_high =
            ((v_idle & 0x80) != 0) && ((v_key & 0x80) != 0) &&
            ((v_out0 & 0x80) != 0) && ((v_outf & 0x80) != 0);
        char detail[128];
        std::snprintf(detail, sizeof(detail),
                      "idle=0x%02X key=0x%02X out0=0x%02X outf=0x%02X "
                      "(all must have bit 7 set)",
                      v_idle, v_key, v_out0, v_outf);
        check("BP-23",
              "port 0xFE READ — bit 7 fixed-high across idle/key/OUT  "
              "(zxnext.vhd:3459 literal '1'; emulator.cpp:1166 0xE0 base)",
              all_bit7_high,
              detail);
    }
}

// ── Section JOY-WIRE — Production-wire NR 0x05 → MembraneStick (G126) ──
// ── + SDL gamepad → Joystick host adapter (G42) ─────────────────────────
//
// JOY-WIRE-01: full NR-write path OUT 0x253B[5]=v → Joystick::set_nr_05()
//   → MembraneStick::set_mode(). Closure of G126 (Tier 2 W1 Agent B
//   propagation) verified end-to-end through the Emulator port handler at
//   src/core/emulator.cpp:529-531.
//
// JOY-WIRE-02/03/04: SDL_CONTROLLER* event → JoystickDispatcher → Joystick
//   raw 12-bit vector. Closure of G42 (Tier 3 W2). The dispatcher mirrors
//   the MouseDispatcher / G43 pattern: a transport-agnostic API
//   (handle_button / handle_axis) plus an SDL_Event entry point
//   (handle_sdl_event) that resolves the SDL_JoystickID → connector slot
//   via a host-installed map.
//
// VHDL surface (already covered by KEMP-* / MD-* in input_test.cpp):
//   zxnext.vhd:3441-3442  JOY_LEFT[10:0] / JOY_RIGHT[10:0] raw vectors
//   zxnext.vhd:3470-3506  port 0x1F / 0x37 mux keyed by nr_05_joy0/joy1
//   membrane_stick.vhd:117-149  joy_type (NR 0x05 mode) selects keymap region

static void test_joy_wire(Emulator& emu) {
    set_group("JOY-WIRE");

    // JOY-WIRE-01 — G126 closure: full Emulator path. OUT 0x243B,0x05;
    // OUT 0x253B,<v> must reach Joystick::set_nr_05() which propagates
    // the decoded modes to the bound MembraneStick (per Emulator ctor at
    // src/core/emulator.cpp:33). We verify by injecting a single direction
    // into the membrane fold and reading the matching row — same observable
    // as JMODE-09 in test/input/input_test.cpp, but driven through OUT
    // ports instead of direct Joystick::set_nr_05() calls.
    //
    // Stimulus: NR 0x05 = 0x30 → joy0=Sinclair2, joy1=Sinclair1 (per the
    // VHDL bit-extraction at zxnext.vhd:5157-5158, decoded in
    // src/input/joystick.cpp:39-46). joy1=Sinclair1 (mode "011") →
    // COE addrs 0..4 → row 4. For Sinclair1 LEFT (bit 1 set) the COE
    // oracle (membrane_stick.cpp:94) gives (row 4, col 4) = key 6.
    // Expected row 4 mask: 0x1F & ~(1<<4) = 0x0F.
    {
        fresh(emu);
        // Direct NR-write path uses port 0x243B (select) and 0x253B (data).
        emu.port().out(0x243B, 0x05);          // select NR 0x05
        emu.port().out(0x253B, 0x30);          // data: joy0=S2, joy1=S1

        // Inject LEFT on right connector (bit 1 = LEFT per zxnext.vhd:3441).
        emu.membrane_stick().inject_joystick_state(1, 0x02);
        const uint8_t r4 = emu.membrane_stick().compose_into_row(4, 0x1F);

        char detail[128];
        std::snprintf(detail, sizeof(detail),
                      "after OUT 253B,05/30: membrane row 4 = 0x%02X "
                      "(want 0x0F — Sinclair1 LEFT clears bit 4)",
                      r4);
        check("JOY-WIRE-01",
              "OUT 0x253B[NR 0x05] propagates to MembraneStick (G126; "
              "zxnext.vhd:5157-5158 + membrane_stick.vhd:117-149)",
              r4 == 0x0F,
              detail);
    }

    // JOY-WIRE-02 — G42: SDL_EVENT_GAMEPAD_BUTTON_* → JoystickDispatcher →
    // Joystick raw bit vector. Per-button mapping (joystick_dispatcher.cpp:
    // sdl_button_to_jbit):
    //   SDL_GAMEPAD_BUTTON_SOUTH         → bit 4 (B / Fire 1)
    //   SDL_GAMEPAD_BUTTON_EAST         → bit 5 (C / Fire 2)
    //   SDL_GAMEPAD_BUTTON_DPAD_RIGHT→ bit 0 (R)
    //   SDL_GAMEPAD_BUTTON_DPAD_UP   → bit 3 (U)
    //
    // Test: press A on connector 0 → Joystick::read_port_1f() (Kempston1
    // mode default for joy0) bit 4 = 1. Press DPAD_RIGHT → bit 0 = 1.
    // Release A → bit 4 = 0 (bit 0 remains). Release everything → 0x00.
    //
    // VHDL oracle for the Kempston bit layout: zxnext.vhd:3470-3479,
    // zxnext.vhd:3441-3442. Joystick reset default joy0=Kempston1
    // (zxnext.vhd:1105-1106).
    {
        Joystick j;                                // bare class, NOT emu
        JoystickDispatcher d(j);

        // Initial: no buttons → port 0x1F = 0x00 (Kempston1 default,
        // joy0=K1, joy1=S2 — only joy0 contributes via 0x1F lane).
        const uint8_t v0 = j.read_port_1f();

        // Press A on connector 0 → bit 4 set.
        d.handle_button(0, SDL_GAMEPAD_BUTTON_SOUTH, true);
        const uint8_t v_a = j.read_port_1f();

        // Press DPAD_RIGHT on connector 0 → bit 0 also set.
        d.handle_button(0, SDL_GAMEPAD_BUTTON_DPAD_RIGHT, true);
        const uint8_t v_ar = j.read_port_1f();

        // Release A → only bit 0 remains.
        d.handle_button(0, SDL_GAMEPAD_BUTTON_SOUTH, false);
        const uint8_t v_r = j.read_port_1f();

        // Release DPAD_RIGHT → 0x00.
        d.handle_button(0, SDL_GAMEPAD_BUTTON_DPAD_RIGHT, false);
        const uint8_t v_off = j.read_port_1f();

        // Out-of-range connector index ignored (JOY-WIRE-04 routing rule).
        d.handle_button(2, SDL_GAMEPAD_BUTTON_SOUTH, true);
        const uint8_t v_idx2 = j.read_port_1f();

        char detail[160];
        std::snprintf(detail, sizeof(detail),
                      "v0=0x%02X v_a=0x%02X v_ar=0x%02X v_r=0x%02X "
                      "v_off=0x%02X v_idx2=0x%02X",
                      v0, v_a, v_ar, v_r, v_off, v_idx2);
        check("JOY-WIRE-02",
              "SDL_EVENT_GAMEPAD_BUTTON_* → Joystick port 0x1F (K1 mode)  "
              "(zxnext.vhd:3441-3442 + :3470-3479; G42)",
              v0 == 0x00 && v_a == 0x10 && v_ar == 0x11 && v_r == 0x01 &&
              v_off == 0x00 && v_idx2 == 0x00,
              detail);
    }

    // JOY-WIRE-03 — G42: SDL_EVENT_GAMEPAD_AXIS_MOTION → digital U/D/L/R
    // threshold. AXIS_THRESHOLD = 16384 (50% of int16). Negative deflection
    // past -threshold drives L (X axis) or U (Y axis); positive past
    // +threshold drives R (X) or D (Y). Inside the deadzone all D-pad
    // bits stay clear.
    //
    // Test sequence (connector 0, Kempston1 default):
    //   1. axis=0     → no bits set
    //   2. axis=+8000 (deadzone) → no bits set
    //   3. axis=+20000 (X) → R fires (bit 0)
    //   4. axis=+20000 (Y) → D fires (bit 2)
    //   5. axis=0 (X)   → R clears
    //   6. axis=-25000 (Y) → U fires (bit 3); D clears
    //   7. axis=0 (Y)   → U clears
    //
    // Trigger axis (LEFT_TRIGGER) → silently ignored (no Kempston analogue).
    {
        Joystick j;
        JoystickDispatcher d(j);

        d.handle_axis(0, SDL_GAMEPAD_AXIS_LEFTX, 0);
        const uint8_t v0 = j.read_port_1f();

        d.handle_axis(0, SDL_GAMEPAD_AXIS_LEFTX, 8000);    // deadzone
        const uint8_t v_dz = j.read_port_1f();

        d.handle_axis(0, SDL_GAMEPAD_AXIS_LEFTX, 20000);   // R fires
        const uint8_t v_r = j.read_port_1f();

        d.handle_axis(0, SDL_GAMEPAD_AXIS_LEFTY, 20000);   // D fires
        const uint8_t v_rd = j.read_port_1f();

        d.handle_axis(0, SDL_GAMEPAD_AXIS_LEFTX, 0);       // R clears
        const uint8_t v_d = j.read_port_1f();

        d.handle_axis(0, SDL_GAMEPAD_AXIS_LEFTY, -25000);  // U fires, D clears
        const uint8_t v_u = j.read_port_1f();

        d.handle_axis(0, SDL_GAMEPAD_AXIS_LEFTY, 0);       // U clears
        const uint8_t v_off = j.read_port_1f();

        // Trigger axis is unmapped — no bits change.
        d.handle_axis(0, SDL_GAMEPAD_AXIS_LEFT_TRIGGER, 32000);
        const uint8_t v_trig = j.read_port_1f();

        char detail[192];
        std::snprintf(detail, sizeof(detail),
                      "v0=0x%02X v_dz=0x%02X v_r=0x%02X v_rd=0x%02X "
                      "v_d=0x%02X v_u=0x%02X v_off=0x%02X v_trig=0x%02X",
                      v0, v_dz, v_r, v_rd, v_d, v_u, v_off, v_trig);
        check("JOY-WIRE-03",
              "SDL_EVENT_GAMEPAD_AXIS_MOTION → digital U/D/L/R threshold  "
              "(symmetric ±AXIS_THRESHOLD=16384; G42)",
              v0    == 0x00 &&
              v_dz  == 0x00 &&
              v_r   == 0x01 &&     // R bit 0
              v_rd  == 0x05 &&     // R + D
              v_d   == 0x04 &&     // D bit 2 only
              v_u   == 0x08 &&     // U bit 3 only
              v_off == 0x00 &&
              v_trig== 0x00,
              detail);
    }

    // JOY-WIRE-04 — G42 routing policy: SDL controller index 0 →
    // Joystick::set_joy_left() (joy0 / left connector); index 1 →
    // set_joy_right() (joy1 / right connector). Index 2+ silently ignored.
    //
    // Test: in Kempston1 + Kempston2 modes (NR 0x05 = 0x44 — joy0=K1=001,
    // joy1=K2=100), pressing A on idx 0 should land on port 0x1F bit 4
    // (left lane), pressing A on idx 1 should land on port 0x37 bit 4
    // (right lane). Critical: the OPPOSITE lane must remain 0x00 for
    // each press, otherwise routing is broken.
    {
        Joystick j;
        // K1+K2 splits the two connectors onto different ports —
        // perfect for testing routing policy because no other lane folds
        // them together.
        j.set_mode_direct(Joystick::Mode::Kempston1, Joystick::Mode::Kempston2);
        JoystickDispatcher d(j);

        d.handle_button(0, SDL_GAMEPAD_BUTTON_SOUTH, true);  // → joy_left
        const uint8_t p1f_a = j.read_port_1f();
        const uint8_t p37_a = j.read_port_37();

        d.handle_button(1, SDL_GAMEPAD_BUTTON_SOUTH, true);  // → joy_right
        const uint8_t p1f_b = j.read_port_1f();
        const uint8_t p37_b = j.read_port_37();

        d.handle_button(0, SDL_GAMEPAD_BUTTON_SOUTH, false); // release left
        const uint8_t p1f_c = j.read_port_1f();
        const uint8_t p37_c = j.read_port_37();

        // Out-of-range index — neither lane changes.
        d.handle_button(7, SDL_GAMEPAD_BUTTON_SOUTH, true);
        const uint8_t p1f_d = j.read_port_1f();
        const uint8_t p37_d = j.read_port_37();

        char detail[192];
        std::snprintf(detail, sizeof(detail),
                      "after L=A: 1f=0x%02X 37=0x%02X | "
                      "after L+R=A: 1f=0x%02X 37=0x%02X | "
                      "after rel L: 1f=0x%02X 37=0x%02X | "
                      "after idx7: 1f=0x%02X 37=0x%02X",
                      p1f_a, p37_a, p1f_b, p37_b,
                      p1f_c, p37_c, p1f_d, p37_d);
        check("JOY-WIRE-04",
              "SDL idx 0/1 → joy_left / joy_right; idx >= 2 ignored  "
              "(JOY-WIRE-04 routing policy; G42)",
              p1f_a == 0x10 && p37_a == 0x00 &&     // L=A: only port 1F
              p1f_b == 0x10 && p37_b == 0x10 &&     // L+R=A: both ports
              p1f_c == 0x00 && p37_c == 0x10 &&     // rel L: only port 37
              p1f_d == 0x00 && p37_d == 0x10,       // idx7 ignored
              detail);
    }

    // JOY-WIRE-04-SDL — sanity: handle_sdl_event routes via
    // SDL_JoystickID → slot mapping. Confirms the production wiring path
    // (used by SdlApp::on_controller in src/platform/sdl_app.cpp) works
    // when SDL emits controller events tagged with the device-instance id.
    // Not a separate plan row — protects production wiring.
    {
        Joystick j;
        JoystickDispatcher d(j);

        // Map two synthetic instance-ids → slots 0 and 1.
        d.map_instance_to_slot(/*sdl_instance_id=*/100, /*slot=*/0);
        d.map_instance_to_slot(/*sdl_instance_id=*/101, /*slot=*/1);

        // Synthesise SDL events tagged with those instance-ids.
        SDL_Event btn0{};
        btn0.type = SDL_EVENT_GAMEPAD_BUTTON_DOWN;
        btn0.gbutton.which  = 100;
        btn0.gbutton.button = SDL_GAMEPAD_BUTTON_SOUTH;
        const bool consumed_btn0 = d.handle_sdl_event(btn0);
        const uint8_t bits0 = static_cast<uint8_t>(d.bits12(0) & 0xFF);

        SDL_Event ax1{};
        ax1.type = SDL_EVENT_GAMEPAD_AXIS_MOTION;
        ax1.gaxis.which = 101;
        ax1.gaxis.axis  = SDL_GAMEPAD_AXIS_LEFTX;
        ax1.gaxis.value = 25000;                 // R fires
        const bool consumed_ax1 = d.handle_sdl_event(ax1);
        const uint8_t bits1 = static_cast<uint8_t>(d.bits12(1) & 0xFF);

        // Unmapped instance-id → not consumed.
        SDL_Event orphan{};
        orphan.type = SDL_EVENT_GAMEPAD_BUTTON_DOWN;
        orphan.gbutton.which  = 999;
        orphan.gbutton.button = SDL_GAMEPAD_BUTTON_SOUTH;
        const bool consumed_orphan = d.handle_sdl_event(orphan);

        // Non-controller event — not consumed.
        SDL_Event key_evt{};
        key_evt.type = SDL_EVENT_KEY_DOWN;
        const bool consumed_key = d.handle_sdl_event(key_evt);

        char detail[160];
        std::snprintf(detail, sizeof(detail),
                      "consumed btn0=%d ax1=%d orphan=%d key=%d | "
                      "bits0=0x%02X (want 0x10) bits1=0x%02X (want 0x01)",
                      consumed_btn0, consumed_ax1, consumed_orphan,
                      consumed_key, bits0, bits1);
        check("JOY-WIRE-04-SDL",
              "handle_sdl_event resolves SDL_JoystickID → slot via map; "
              "ignores unmapped + non-controller events (G42)",
              consumed_btn0 && consumed_ax1 &&
              !consumed_orphan && !consumed_key &&
              bits0 == 0x10 && bits1 == 0x01,
              detail);
    }
}

// ── Section HOTKEY — Host F-key dispatch to NR 0x07 / 5060 (G147) ──────
//
// VHDL zxnext.vhd:5789-5791 increments nr_07_cpu_speed from F8;
// zxnext.vhd:5839-5841 toggles bit 2 of NR 0x05 (`nr_05_5060`) from F3;
// both gated by nr_06_hotkey_cpu_speed_en / nr_06_hotkey_5060_en (defaults
// '1' per zxnext.vhd:1107-1108). G132 closure (Tier 2 W1 Agent D) wired
// the FSM + side-effect callbacks; G147 (this row) closes the host →
// FSM dispatch.
//
// Path: GUI keyPressEvent (src/gui/main_window.cpp) and SDL on_key
// (src/platform/sdl_app.cpp) call `Emulator::emu_fnkeys().simulate_mf_fkey_press(idx)`,
// which advances the FSM IDLE → MF_ROW_A11 → MF_ROW_A12 → MF_CHECK →
// MF_DONE in one host-event boundary. Entry to MF_ROW_A11/A12 fires the
// `cb_f3_` / `cb_f7_` / `cb_f8_` callbacks which write the NR side-effects.
// F5/F6 (expbus enable / disable) are part of the FSM strobe vector but
// have no current callback in jnext — VHDL :6343-6345 wires those to the
// expansion-bus emulation, which is intentionally not modelled (no cart
// slot in software emulation). HOTKEY-01 verifies the NR-side observable
// for F3 / F7 / F8 and confirms the F5 / F6 strobe lands in the FSM
// fnkey vector even without a side-effect callback.
//
// Cross-link: G132 is the FSM; G147 is the host → FSM dispatch; G152 is
// F1/F4/F9/F10 reset/NMI dispatch (already closed).

static void test_hotkey(Emulator& emu) {
    set_group("HOTKEY");

    // HOTKEY-01 — G147 closure. Drive F3 / F5 / F6 / F7 / F8 through the
    // EmuFnKeys FSM via the host dispatcher entry point (the same path
    // MainWindow::keyPressEvent / SdlApp::on_key now use) and verify the
    // VHDL-cited side-effects:
    //
    //   F3 (zxnext.vhd:5839-5841): toggles NR 0x05 bit 2.
    //   F5 (zxnext.vhd:6343):       fnkey(5) strobe latched in FSM
    //                              (no NR side-effect — expbus only).
    //   F6 (zxnext.vhd:6345):       fnkey(6) strobe latched in FSM
    //                              (no NR side-effect — expbus only).
    //   F7 (zxnext.vhd:5861-5863): increments NR 0x09 bits 1:0.
    //   F8 (zxnext.vhd:5789-5791): increments NR 0x07 bits 1:0.
    //
    // NR 0x06 default 0xA0 (zxnext.vhd:1107-1108) sets cpu_speed_en (bit 7)
    // and 5060_en (bit 5), so F3 and F8 both fire from a fresh emulator.
    {
        fresh(emu);
        const uint8_t nr05_pre = emu.nextreg().cached(0x05);
        const uint8_t nr07_pre = emu.nextreg().cached(0x07);
        const uint8_t nr09_pre = emu.nextreg().cached(0x09);

        // F8 — NR 0x07 cpu_speed bits 1:0 increment.
        emu.emu_fnkeys().simulate_mf_fkey_press(8);
        const uint8_t nr07_after_f8 = emu.nextreg().cached(0x07);

        // F3 — NR 0x05 bit 2 toggle.
        emu.emu_fnkeys().simulate_mf_fkey_press(3);
        const uint8_t nr05_after_f3 = emu.nextreg().cached(0x05);

        // F7 — NR 0x09 bits 1:0 increment.
        emu.emu_fnkeys().simulate_mf_fkey_press(7);
        const uint8_t nr09_after_f7 = emu.nextreg().cached(0x09);

        // F5 / F6 — strobes latched DURING MF_ROW_A11 / MF_ROW_A12 only;
        // MF_DONE resets `local_fnkeys` to the pure F9 strobe (VHDL :189).
        // simulate_mf_fkey_press returns the post-MF_DONE latch which has
        // F5/F6 cleared, so we can't use it. Drive the FSM manually and
        // sample fnkey(5)/fnkey(6) DURING the matching row scan.
        //
        // F5 lives on physical row 3 (col 4) → latched during MF_ROW_A11.
        // F6 lives on physical row 4 (col 4) → latched during MF_ROW_A12.
        //
        // Cycle: IDLE → MF_ROW_A11 → MF_ROW_A12 → MF_CHECK; the F5 strobe
        // is set once we've ticked into MF_ROW_A11, the F6 strobe once
        // we're in MF_ROW_A12. Sample both right after the relevant tick.
        emu.emu_fnkeys().reset();
        emu.emu_fnkeys().press_membrane_fkey(5);
        emu.emu_fnkeys().tick();   // IDLE → MF_ROW_A11 (sets fnkey 5 latch)
        const bool f5_strobed = emu.emu_fnkeys().fnkey(5);
        emu.emu_fnkeys().release_membrane();
        emu.emu_fnkeys().tick();   // back toward IDLE

        emu.emu_fnkeys().reset();
        emu.emu_fnkeys().press_membrane_fkey(6);
        emu.emu_fnkeys().tick();   // IDLE → MF_ROW_A11
        emu.emu_fnkeys().tick();   // MF_ROW_A11 → MF_ROW_A12 (sets fnkey 6 latch)
        const bool f6_strobed = emu.emu_fnkeys().fnkey(6);
        emu.emu_fnkeys().release_membrane();
        emu.emu_fnkeys().tick();   // back toward IDLE

        const uint8_t nr07_inc  = static_cast<uint8_t>((nr07_pre & 0x03) + 1) & 0x03;
        const uint8_t nr09_inc  = static_cast<uint8_t>((nr09_pre & 0x03) + 1) & 0x03;
        const uint8_t want_nr07 = static_cast<uint8_t>((nr07_pre & 0xFC) | nr07_inc);
        const uint8_t want_nr09 = static_cast<uint8_t>((nr09_pre & 0xFC) | nr09_inc);
        const uint8_t want_nr05 = static_cast<uint8_t>(nr05_pre ^ 0x04);

        const bool f8_ok = (nr07_after_f8 == want_nr07);
        const bool f3_ok = (nr05_after_f3 == want_nr05);
        const bool f7_ok = (nr09_after_f7 == want_nr09);
        const bool f5_ok = f5_strobed;
        const bool f6_ok = f6_strobed;

        char detail[256];
        std::snprintf(detail, sizeof(detail),
                      "F8: NR07 0x%02X → 0x%02X (want 0x%02X) | "
                      "F3: NR05 0x%02X → 0x%02X (want 0x%02X) | "
                      "F7: NR09 0x%02X → 0x%02X (want 0x%02X) | "
                      "F5 strobed=%d | F6 strobed=%d",
                      nr07_pre, nr07_after_f8, want_nr07,
                      nr05_pre, nr05_after_f3, want_nr05,
                      nr09_pre, nr09_after_f7, want_nr09,
                      f5_ok ? 1 : 0, f6_ok ? 1 : 0);
        check("HOTKEY-01",
              "F8/F3/F7 dispatch via simulate_mf_fkey_press → NR side-effects; "
              "F5/F6 strobes latched (G147 + G132)",
              f8_ok && f3_ok && f7_ok && f5_ok && f6_ok,
              detail);
    }
}

// ── GH #233: a reset cancels a pending TAP autostart ──────────────────
//
// The phantom typist (src/input/phantom_typist.h) is host-side input
// state: `Emulator::load_tap()` arms it, the port-0xFE read handler feeds
// it row selects, and on a full 8-row scan it queues LOAD"" into
// Keyboard's auto-type queue. It has no VHDL counterpart — the oracle
// here is the machine it drives: a reset clears the keyboard matrix and
// restarts the ROM, so keystrokes aimed at the pre-reset machine must not
// be delivered to the post-reset one.
//
// `phantom_typist_.reset()` used to be called only from the in-place
// `Emulator::reset()` (since removed, GH #239). A soft reset never went
// through that function — it routes through `init(preserve_memory=true)` —
// so an armed typist survived it and typed into the freshly reset machine.
//
// These rows drive the REAL port path (`IN A,(0xFE)` per row) and the
// real guest reset (NR 0x02 bit 0), so they exercise the same wiring a
// tape autostart does.
static void test_gh233_phantom_typist_reset(Emulator& emu) {
    set_group("GH233-PHANTOM-RESET");

    // The eight active-low row-select high bytes the ROM's scan loop walks.
    static const uint8_t kRows[8] = {0xFE, 0xFD, 0xFB, 0xF7,
                                     0xEF, 0xDF, 0xBF, 0x7F};

    // GH233-01 — a soft reset disarms the typist.
    {
        fresh(emu);
        emu.phantom_typist().arm(MachineType::ZX48K);
        const bool armed = emu.phantom_typist().is_active();
        nr_write(emu, 0x02, 0x01);        // RESET_SOFT (VHDL zxnext.vhd:6370)
        const bool still = emu.phantom_typist().is_active();
        check("GH233-01",
              "NR 0x02 bit 0 (RESET_SOFT) disarms a pending TAP autostart",
              armed && !still,
              detail("armed=%d after_soft_reset=%d (want 1 then 0)",
                     armed ? 1 : 0, still ? 1 : 0));
    }

    // GH233-02 — the user-visible symptom: after the soft reset, the ROM's
    // keyboard scan must not make the typist fire LOAD"" into the machine
    // that came up after it.
    {
        fresh(emu);
        emu.phantom_typist().arm(MachineType::ZX48K);
        nr_write(emu, 0x02, 0x01);        // RESET_SOFT

        // A full 8-row scan through the real port-0xFE read handler, then
        // enough frame ticks to clear the post-trigger delay.
        for (uint8_t row : kRows) (void)read_fe(emu, row);
        for (int f = 0; f < 64; ++f) emu.phantom_typist().tick_frame();

        check("GH233-02",
              "after a soft reset a full ROM keyboard scan queues no "
              "keystrokes — the cancelled autostart cannot type into the "
              "machine that came up after the reset",
              !emu.phantom_typist().is_active() &&
                  !emu.keyboard().auto_typing(),
              detail("active=%d auto_typing=%d (want 0 and 0)",
                     emu.phantom_typist().is_active() ? 1 : 0,
                     emu.keyboard().auto_typing() ? 1 : 0));
    }

    // GH233-03 — a partially-observed scan is cancelled too, not merely
    // paused: the accumulator must not carry rows seen before the reset
    // into the scan of the machine after it.
    {
        fresh(emu);
        emu.phantom_typist().arm(MachineType::ZX48K);
        for (int i = 0; i < 7; ++i) (void)read_fe(emu, kRows[i]);   // 7 of 8
        nr_write(emu, 0x02, 0x01);        // RESET_SOFT
        (void)read_fe(emu, kRows[7]);     // the row that would complete it
        for (int f = 0; f < 64; ++f) emu.phantom_typist().tick_frame();
        check("GH233-03",
              "a mid-scan soft reset cancels the autostart outright "
              "(the pre-reset row accumulator cannot complete afterwards)",
              !emu.phantom_typist().is_active() &&
                  !emu.keyboard().auto_typing(),
              detail("active=%d auto_typing=%d (want 0 and 0)",
                     emu.phantom_typist().is_active() ? 1 : 0,
                     emu.keyboard().auto_typing() ? 1 : 0));
    }

    // GH233-04 — the HARD reset a user performs (F1, Machine > Power Reset,
    // a guest's NR 0x02 bit 1) also leaves no autostart pending. That path
    // is the frontend cold boot (platform/emulator_boot.h), which runs
    // `emu.~Emulator(); new (&emu) Emulator(); emu.init(cfg);` — the typist
    // is a freshly constructed, INACTIVE object before init() is entered, so
    // the GH #233 defect was unreachable here by construction; soft reset was
    // the only way to hit it, which is why GH233-01/02/03 are the rows that
    // discriminate the fix. This row pins the production hard reset (GH #239:
    // it used to exercise the in-place Emulator::reset(), which no user reset
    // ever reached) — it fails if the cold boot ever starts carrying the
    // typist across, the way it carries the debugger's breakpoints.
    {
        fresh(emu);
        emu.phantom_typist().arm(MachineType::ZX48K);
        const bool armed = emu.phantom_typist().is_active();
        emulator_frontend_cold_boot(emu, emu.config(), std::string(), ColdBootHooks{});
        for (uint8_t row : kRows) (void)read_fe(emu, row);
        for (int f = 0; f < 64; ++f) emu.phantom_typist().tick_frame();
        check("GH233-04",
              "a hard reset (frontend cold boot) also disarms a pending TAP "
              "autostart — a full ROM keyboard scan afterwards queues no keystrokes",
              armed && !emu.phantom_typist().is_active() &&
                  !emu.keyboard().auto_typing(),
              detail("armed=%d after_reset active|auto_typing=%d (want 1, 0)",
                     armed ? 1 : 0,
                     (emu.phantom_typist().is_active() ||
                      emu.keyboard().auto_typing()) ? 1 : 0));
    }

    // GH233-05 — the ordering guard. `arm()` has exactly one caller
    // (Emulator::load_tap()) and every load path runs it strictly AFTER
    // init(): the frontend cold boot re-inits and only then schedules the
    // load (platform/emulator_boot.h:176-181), and load_tap() itself calls
    // no reset/init. So arming after a reset must stick — otherwise the
    // new init() call would silently cancel legitimate autostarts.
    {
        fresh(emu);
        nr_write(emu, 0x02, 0x01);        // RESET_SOFT
        emu.phantom_typist().arm(MachineType::ZX48K);
        for (uint8_t row : kRows) (void)read_fe(emu, row);
        for (int f = 0; f < 64; ++f) emu.phantom_typist().tick_frame();
        check("GH233-05",
              "arming AFTER a reset still fires — the reset-on-init does "
              "not cancel a legitimate autostart (load always follows init)",
              emu.keyboard().auto_typing(),
              detail("auto_typing=%d (want 1)",
                     emu.keyboard().auto_typing() ? 1 : 0));
    }
}

// ── Main ──────────────────────────────────────────────────────────────

// ══════════════════════════════════════════════════════════════════════
// GH #265 — the tape level port 0xFE latches
// ══════════════════════════════════════════════════════════════════════
//
// port_fe_dat_0 is reloaded on every CLK_CPU falling edge from
// `'1' & (i_AUDIO_EAR or port_fe_ear) & '1' & i_KBD_COL`
// (zxnext.vhd:3455-3464), and the IN latches the reload made 2.5 T-states
// into its I/O cycle (t80na.vhd:214-222, t80n.vhd:1781-1782): IN A,(n) has
// its I/O cycle at 7 T, so it sees the tape level of T-state 9 of the
// instruction. The TAP player used to be read as it stood at the
// instruction's start; TZX/WAV at the live counter, 8 T in.
namespace gh265_tape {

std::string temp_path(const char* tag, const char* ext) {
    return (std::filesystem::temp_directory_path() /
            ("jnext_gh265_" + std::string(tag) + "_" + std::to_string(::getpid())
             + ext)).string();
}

// One 19-byte header block: the real-time player starts its pilot at once.
bool write_tap(const std::string& path) {
    std::vector<uint8_t> hdr(19, 0);
    hdr[1] = 3;
    std::memcpy(&hdr[2], "probe     ", 10);
    uint8_t p = 0;
    for (int i = 0; i < 18; ++i) p ^= hdr[i];
    hdr[18] = p;
    std::ofstream f(path, std::ios::binary | std::ios::trunc);
    const uint8_t len[2] = {19, 0};
    f.write(reinterpret_cast<const char*>(len), 2);
    f.write(reinterpret_cast<const char*>(hdr.data()), 19);
    return static_cast<bool>(f);
}

// 8-bit mono at 3500 Hz — one sample per 1000 T-states — low for two
// samples, then high: the interpolated crossing (WavLoader::get_ear_bit,
// threshold at the centre) is 1504 T in.
bool write_wav(const std::string& path) {
    std::vector<uint8_t> w;
    auto u32 = [&](uint32_t v) { for (int i = 0; i < 4; ++i) w.push_back((v >> (8 * i)) & 0xFF); };
    auto u16 = [&](uint16_t v) { for (int i = 0; i < 2; ++i) w.push_back((v >> (8 * i)) & 0xFF); };
    const uint8_t samples[10] = {0x00, 0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
    for (char c : std::string("RIFF")) w.push_back(static_cast<uint8_t>(c));
    u32(36 + 10);
    for (char c : std::string("WAVEfmt ")) w.push_back(static_cast<uint8_t>(c));
    u32(16); u16(1); u16(1); u32(3500); u32(3500); u16(1); u16(8);
    for (char c : std::string("data")) w.push_back(static_cast<uint8_t>(c));
    u32(10);
    w.insert(w.end(), samples, samples + 10);
    std::ofstream f(path, std::ios::binary | std::ios::trunc);
    f.write(reinterpret_cast<const char*>(w.data()), static_cast<std::streamsize>(w.size()));
    return static_cast<bool>(f);
}

// LD A,0xFF; @p nops x NOP; @p lds x LD D,0; IN A,(0xFE) — the IN starts at
// 7 + 4*nops + 7*lds T-states. Runs it from a fresh machine with the tape
// attached at T-state 0 and returns A.
uint8_t in_fe_after(bool wav, const std::string& path, int nops, int lds) {
    Emulator emu;
    EmulatorConfig cfg;
    cfg.type = MachineType::ZX48K;
    cfg.rewind_buffer_frames = 0;
    if (!emu.init(cfg)) return 0xEE;
    const bool loaded = wav ? emu.load_wav(path) : emu.load_tap(path, false);
    if (!loaded) return 0xEE;
    uint16_t pc = 0x8000;
    emu.mmu().write(pc++, 0x3E);
    emu.mmu().write(pc++, 0xFF);
    for (int i = 0; i < nops; ++i) emu.mmu().write(pc++, 0x00);
    for (int i = 0; i < lds; ++i) { emu.mmu().write(pc++, 0x16); emu.mmu().write(pc++, 0x00); }
    emu.mmu().write(pc++, 0xDB);
    emu.mmu().write(pc++, 0xFE);
    auto r = emu.cpu().get_registers();
    r.PC = 0x8000;
    emu.cpu().set_registers(r);
    for (int i = 0; i < 1 + nops + lds + 1; ++i) emu.execute_single_instruction();
    return static_cast<uint8_t>(emu.cpu().get_registers().AF >> 8);
}

}  // namespace gh265_tape

static void test_gh265_tape_sample() {
    set_group("GH265-TAPE");
    using namespace gh265_tape;

    // FE-GH265-01 — TAP real-time pilot: the first edge (EAR 0 -> 1) is
    // 2168 T-states in (TapLoader::PILOT_PULSE). An IN starting at 2159
    // latches T-state 2168: bit 6 set. One starting at 2158 latches 2167:
    // clear. Pre-fix the IN at 2159 read the level at 2159: clear.
    {
        const std::string tap = temp_path("fe", ".tap");
        const bool ok = write_tap(tap);
        const uint8_t on_edge = in_fe_after(false, tap, 538, 0);   // IN at 2159
        const uint8_t before  = in_fe_after(false, tap, 536, 1);   // IN at 2158
        std::filesystem::remove(tap);
        check("FE-GH265-01",
              "port 0xFE bit 6 is the TAP level of the IN's port_fe_dat_0 "
              "reload, 9 T-states into IN A,(n) (zxnext.vhd:3455-3464; "
              "t80na.vhd:214-222)",
              ok && (on_edge & 0x40) != 0 && (before & 0x40) == 0,
              "IN at 2159: " + hex2(on_edge) + " at 2158: " + hex2(before));
    }

    // FE-GH265-02 — WAV: the crossing is 1504 T in. An IN starting at 1495
    // latches T-state 1504: bit 6 set; at 1494, T-state 1503: clear.
    // Pre-fix the WAV was read at the live counter, 8 T into the IN
    // (1503): clear.
    {
        const std::string wav = temp_path("fe", ".wav");
        const bool ok = write_wav(wav);
        const uint8_t on_edge = in_fe_after(true, wav, 372, 0);   // IN at 1495
        const uint8_t before  = in_fe_after(true, wav, 370, 1);   // IN at 1494
        std::filesystem::remove(wav);
        check("FE-GH265-02",
              "port 0xFE bit 6 is the WAV level of the IN's port_fe_dat_0 "
              "reload (zxnext.vhd:3455-3464; t80na.vhd:214-222)",
              ok && (on_edge & 0x40) != 0 && (before & 0x40) == 0,
              "IN at 1495: " + hex2(on_edge) + " at 1494: " + hex2(before));
    }
}

// ── GPH: GamepadHost against a REAL SDL device (GH #57) ───────────────
//
// GamepadHost owns the SDL device lifecycle — enumerate, open, map to a
// connector slot, route events, close — and the SDL2 -> SDL3 migration
// rewrote all of it, because SDL3 removed the device-index/instance-id
// duality that the old code's dedupe dance existed to cope with.
//
// Nothing tested it. Every other joystick row in the tree drives
// JoystickDispatcher with a hand-built SDL_Event, which is the layer BELOW
// this one; a GamepadHost that opened the wrong device, or none, or mapped it
// to the wrong slot, would leave all of them green. Reviewing a rewrite whose
// only evidence is tests that do not execute it is exactly the trap in
// `feedback_green_tests_are_not_verification`.
//
// So these rows use a real SDL device: SDL_AttachVirtualJoystick creates one
// inside SDL, which then reports it through the same enumeration and the same
// SDL_EVENT_JOYSTICK_ADDED/REMOVED events as a USB pad. GamepadHost cannot
// tell the difference — it never asks where a device came from.
//
// SKIPPED, not failed, if SDL cannot bring up its joystick subsystem at all
// (no udev, a container with no /dev/input): that is a property of the host,
// not of jnext. A device that attaches and then does NOT arrive is a failure.
static void test_gamepad_host_real_device() {
    set_group("GPH");

    if (!SDL_Init(SDL_INIT_JOYSTICK | SDL_INIT_GAMEPAD)) {
        skip("GPH-01", "SDL joystick subsystem unavailable on this host");
        skip("GPH-02", "SDL joystick subsystem unavailable on this host");
        skip("GPH-03", "SDL joystick subsystem unavailable on this host");
        skip("GPH-04", "SDL joystick subsystem unavailable on this host");
        skip("GPH-05", "SDL joystick subsystem unavailable on this host");
        skip("GPH-06", "SDL joystick subsystem unavailable on this host");
        return;
    }

    // A gamepad-shaped virtual device: SDL gives anything with this
    // button/axis mask a gamepad mapping, so it takes the SDL_IsGamepad()
    // branch of open_device() — the one a real controller takes.
    SDL_VirtualJoystickDesc desc{};
    desc.version    = sizeof(desc);
    desc.type       = SDL_JOYSTICK_TYPE_GAMEPAD;
    desc.naxes      = 6;
    desc.nbuttons   = 11;
    desc.nhats      = 1;
    desc.button_mask = (1u << SDL_GAMEPAD_BUTTON_SOUTH) |
                       (1u << SDL_GAMEPAD_BUTTON_EAST)  |
                       (1u << SDL_GAMEPAD_BUTTON_WEST)  |
                       (1u << SDL_GAMEPAD_BUTTON_NORTH) |
                       (1u << SDL_GAMEPAD_BUTTON_DPAD_UP)   |
                       (1u << SDL_GAMEPAD_BUTTON_DPAD_DOWN) |
                       (1u << SDL_GAMEPAD_BUTTON_DPAD_LEFT) |
                       (1u << SDL_GAMEPAD_BUTTON_DPAD_RIGHT);
    desc.axis_mask  = (1u << SDL_GAMEPAD_AXIS_LEFTX) | (1u << SDL_GAMEPAD_AXIS_LEFTY);
    desc.name       = "jnext virtual test pad";

    const SDL_JoystickID vid = SDL_AttachVirtualJoystick(&desc);
    if (vid == 0) {
        skip("GPH-01", "SDL_AttachVirtualJoystick unavailable");
        skip("GPH-02", "SDL_AttachVirtualJoystick unavailable");
        skip("GPH-03", "SDL_AttachVirtualJoystick unavailable");
        skip("GPH-04", "SDL_AttachVirtualJoystick unavailable");
        skip("GPH-05", "SDL_AttachVirtualJoystick unavailable");
        skip("GPH-06", "SDL_AttachVirtualJoystick unavailable");
        SDL_Quit();
        return;
    }

    // GPH-01 — SDL3's instance ids start at 1, never 0. This is the whole
    // reason the device map's sentinel had to change (JRAW-29/30); assert the
    // premise against the library rather than taking the header's word.
    check("GPH-01",
          "a real SDL3 device's instance id is nonzero (0 is the invalid id)",
          vid != 0,
          "instance id = " + std::to_string((unsigned)vid));

    {
        Joystick joy; joy.reset();
        GamepadHost host(joy);

        // GPH-02 — enumerate_existing_devices() is the "pad already plugged in
        // at startup" path (Task 83). Under SDL2 it walked device INDICES;
        // under SDL3 it walks the SDL_GetJoysticks() instance-id array, which
        // is a malloc'd, 0-terminated block that must be SDL_free'd.
        host.enumerate_existing_devices();
        const int slot = host.dispatcher().slot_for_instance(vid);
        check("GPH-02",
              "enumerate_existing_devices() finds an already-attached pad and "
              "maps it to connector 1 (GH #57)",
              slot == 0, "slot = " + std::to_string(slot));

        // GPH-03 — a press on the opened device reaches the Joystick. This is
        // the end-to-end claim: SDL event -> GamepadHost -> dispatcher ->
        // Joystick, with the slot resolved from the instance id.
        SDL_Event btn{};
        btn.type = SDL_EVENT_GAMEPAD_BUTTON_DOWN;
        btn.gbutton.which  = vid;
        btn.gbutton.button = SDL_GAMEPAD_BUTTON_DPAD_RIGHT;
        host.handle_event(btn);
        const uint16_t bits = host.dispatcher().bits12(0);
        check("GPH-03",
              "a button press on the opened device reaches connector 1's bits",
              (bits & 0x001) != 0,
              "bits12(0) = 0x" + std::to_string(bits));

        // GPH-04 — a SECOND arrival of the same device must not open it twice
        // nor occupy the other connector. Under SDL2 this needed a speculative
        // open-then-ask dance; under SDL3 the event carries the id, and the
        // dedupe is a plain identity check. Prove the dedupe still holds.
        SDL_Event added{};
        added.type = SDL_EVENT_JOYSTICK_ADDED;
        added.jdevice.which = vid;
        host.handle_event(added);
        const int slot_again  = host.dispatcher().slot_for_instance(vid);
        const bool other_free = host.dispatcher().instance_for_slot(1) == 0;
        check("GPH-04",
              "a duplicate ADDED for an open device is deduped: same slot, "
              "connector 2 still free (GH #57)",
              slot_again == 0 && other_free,
              "slot = " + std::to_string(slot_again) +
              ", connector 2 owner = " + std::to_string((unsigned)host.dispatcher().instance_for_slot(1)));

        // GPH-05 — REMOVED closes the slot and unmaps the id. If the free
        // marker were written wrong (the -1-into-Uint32 hazard of JRAW-30)
        // the entry would stay occupied and this would still report a slot.
        SDL_Event removed{};
        removed.type = SDL_EVENT_JOYSTICK_REMOVED;
        removed.jdevice.which = vid;
        host.handle_event(removed);
        const int slot_after = host.dispatcher().slot_for_instance(vid);
        check("GPH-05",
              "REMOVED closes the slot and unmaps the instance id",
              slot_after < 0, "slot after removal = " + std::to_string(slot_after));

        // GPH-06 — and events for the departed device are then refused rather
        // than landing on whatever connector the entry used to name.
        SDL_Event stale{};
        stale.type = SDL_EVENT_GAMEPAD_BUTTON_DOWN;
        stale.gbutton.which  = vid;
        stale.gbutton.button = SDL_GAMEPAD_BUTTON_DPAD_LEFT;
        host.handle_event(stale);
        check("GPH-06",
              "an event from a removed device is refused, not applied to a "
              "connector",
              (host.dispatcher().bits12(0) & 0x002) == 0,
              "bits12(0) = 0x" + std::to_string(host.dispatcher().bits12(0)));
    }

    SDL_DetachVirtualJoystick(vid);
    SDL_Quit();
}

// ══════════════════════════════════════════════════════════════════════════
// GH #311 — GamepadHost binds controllers to connectors by policy (GPA-*)
//
// No VHDL oracle (host-side input; the FPGA only sees i_JOY_LEFT/RIGHT,
// zxnext.vhd:3441-3442). Oracles: the issue's acceptance text, the GH #311
// assignment policy (input/joy_assign.h) and SDL 3.4.16's own answers for
// GUIDs and instance ids (read back from SDL, not from GamepadHost).
//
// Hermetic: GamepadHost::set_virtual_only(true) hides physical controllers
// (SDL3 has no hint that disables its Linux backends), so a pad plugged into
// the machine running the suite cannot change what a row sees.
//
// Fixture: A1 and A2 are identical gamepad-shaped virtual pads (same GUID),
// C is a raw (unmapped) stick with another vendor/product. Rows run in
// sequence on one host; each states the state it starts from.
// ══════════════════════════════════════════════════════════════════════════

static void gpa_feed(GamepadHost& host, SDL_EventType t, SDL_JoystickID iid) {
    SDL_Event e{};
    e.type = t;
    e.jdevice.which = iid;
    host.handle_event(e);
}

static void test_gh311_gamepad_host() {
    set_group("GPA");
    static const char* const ids[] = { "GPA-01", "GPA-02", "GPA-04", "GPA-05",
                                       "GPA-06", "GPA-07", "GPA-08", "GPA-09", "GPA-10",
                                       "GPA-11", "GPA-12", "GPA-13" };
    if (!SDL_Init(SDL_INIT_JOYSTICK | SDL_INIT_GAMEPAD)) {
        for (const char* id : ids) skip(id, "SDL joystick subsystem unavailable on this host");
        return;
    }
    const SDL_JoystickID a1 = gpa_attach("jnext pad A", 0x1234, 0x0001, false);
    const SDL_JoystickID a2 = gpa_attach("jnext pad A", 0x1234, 0x0001, false);
    const SDL_JoystickID c  = gpa_attach("jnext stick C", 0x5678, 0x0002, true);
    if (!a1 || !a2 || !c) {
        for (const char* id : ids) skip(id, "SDL_AttachVirtualJoystick unavailable");
        SDL_Quit();
        return;
    }
    GamepadHost::set_virtual_only(true);

    const std::string G  = gpa_guid(a1);
    const std::string G2 = G + "#2";
    const std::string H  = gpa_guid(c);

    Joystick joy; joy.reset();
    GamepadHost host(joy);
    host.enumerate_existing_devices();
    auto slot = [&](SDL_JoystickID i) { return host.dispatcher().slot_for_instance(i); };

    {
        const auto d = host.devices();
        check("GPA-01", "identical pads share a GUID: ids <guid> and <guid>#2; another model differs",
              d.size() == 3 && d[0].id == G && d[1].id == G2 && d[2].id == H && H != G &&
              H.find('#') == std::string::npos && d[0].name == "jnext pad A" &&
              d[2].name == "jnext stick C",
              detail("devices=%d", (int)d.size()));
    }
    check("GPA-02", "enumerate with nothing assigned: first two on Joy 1/2, the third unbound",
          slot(a1) == 0 && slot(a2) == 1 && slot(c) == -1 &&
          host.devices()[2].connector == -1,
          detail("a1/a2/c=%d", slot(a1) * 100 + slot(a2) * 10 + slot(c)));

    host.set_device(0, JoyDeviceRef{ H, "jnext stick C" });
    host.set_device(1, JoyDeviceRef{ G, "jnext pad A" });
    check("GPA-04", "assigning A1's id to Joy 2 pre-empts A2, which was holding Joy 2",
          slot(a1) == 1 && slot(a2) == -1 && slot(c) == 0,
          detail("a1/a2/c=%d", slot(a1) * 100 + slot(a2) * 10 + slot(c)));

    {
        // Unplug A1 (on Joy 2): Joy 2 is vacated, adopts idle A2. Replug an identical
        // pad: it gets id <guid> back (smallest free ordinal) and, being what Joy 2
        // is assigned to, pre-empts A2 again.
        SDL_DetachVirtualJoystick(a1);
        gpa_feed(host, SDL_EVENT_JOYSTICK_REMOVED, a1);
        const bool adopted = slot(a2) == 1;
        const SDL_JoystickID a3 = gpa_attach("jnext pad A", 0x1234, 0x0001, false);
        gpa_feed(host, SDL_EVENT_JOYSTICK_ADDED, a3);
        const auto d = host.devices();
        bool id_ok = false;
        for (const auto& x : d) if (x.name == "jnext pad A" && x.id == G && x.connector == 1) id_ok = true;
        check("GPA-05", "unplug+replug: the vacated connector adopts the idle pad, then the replugged pad (same id) takes it back",
              adopted && id_ok && slot(a3) == 1 && slot(a2) == -1,
              detail("a2/a3=%d", slot(a2) * 10 + slot(a3)));
        SDL_DetachVirtualJoystick(a3);
        gpa_feed(host, SDL_EVENT_JOYSTICK_REMOVED, a3);
    }
    SDL_DetachVirtualJoystick(a2);
    gpa_feed(host, SDL_EVENT_JOYSTICK_REMOVED, a2);
    SDL_DetachVirtualJoystick(c);
    gpa_feed(host, SDL_EVENT_JOYSTICK_REMOVED, c);

    // Fresh fixture for the remaining rows.
    const SDL_JoystickID p1 = gpa_attach("jnext pad A", 0x1234, 0x0001, false);
    const SDL_JoystickID p2 = gpa_attach("jnext pad A", 0x1234, 0x0001, false);
    {
        Joystick j2; j2.reset();
        GamepadHost h2(j2);
        h2.set_device(0, JoyDeviceRef{ "ffffffffffffffffffffffffffffffff", "Gone" });
        h2.enumerate_existing_devices();
        check("GPA-06", "an assigned id that is not present falls back to the first free controller",
              h2.dispatcher().slot_for_instance(p1) == 0 && h2.dispatcher().slot_for_instance(p2) == 1,
              detail("p1=%d", h2.dispatcher().slot_for_instance(p1)));
    }
    {
        // Defect 1: unplugging a pad while a button is held left the button held.
        Joystick j3; j3.reset();
        GamepadHost h3(j3);
        h3.enumerate_existing_devices();
        SDL_Event b{};
        b.type = SDL_EVENT_GAMEPAD_BUTTON_DOWN;
        b.gbutton.which = p1; b.gbutton.button = SDL_GAMEPAD_BUTTON_SOUTH; b.gbutton.down = true;
        h3.handle_event(b);
        const bool held = (j3.joy_left_bits() & 0x010) != 0;
        SDL_DetachVirtualJoystick(p1);
        gpa_feed(h3, SDL_EVENT_JOYSTICK_REMOVED, p1);
        check("GPA-07", "unplugging a pad with a button held releases the connector",
              held && h3.dispatcher().bits12(0) == 0 && j3.joy_left_bits() == 0,
              detail("bits=%d", j3.joy_left_bits()));
    }
    {
        // Defect 2: a live source switch back to Sdl did not adopt a waiting pad.
        Joystick j4; j4.reset();
        GamepadHost h4(j4);
        h4.set_source(0, JoySource::None);
        h4.set_source(1, JoySource::None);
        h4.enumerate_existing_devices();
        const bool none_bound = h4.dispatcher().slot_for_instance(p2) == -1;
        h4.set_source(1, JoySource::Sdl);
        check("GPA-08", "switching a connector back to Sdl adopts a pad that is already plugged in",
              none_bound && h4.dispatcher().slot_for_instance(p2) == 1,
              detail("slot=%d", h4.dispatcher().slot_for_instance(p2)));
    }
    {
        // GPA-09 (rest): the device-list callback fires on arrival and removal, not on input.
        Joystick j5; j5.reset();
        GamepadHost h5(j5);
        int n = 0;
        h5.on_devices_changed = [&] { ++n; };
        h5.enumerate_existing_devices();
        const int after_enum = n;
        SDL_Event b{};
        b.type = SDL_EVENT_GAMEPAD_BUTTON_DOWN;
        b.gbutton.which = p2; b.gbutton.button = SDL_GAMEPAD_BUTTON_SOUTH; b.gbutton.down = true;
        h5.handle_event(b);
        const int after_btn = n;
        const SDL_JoystickID p3 = gpa_attach("jnext stick C", 0x5678, 0x0002, true);
        gpa_feed(h5, SDL_EVENT_JOYSTICK_ADDED, p3);
        const int after_add = n;
        SDL_DetachVirtualJoystick(p3);
        gpa_feed(h5, SDL_EVENT_JOYSTICK_REMOVED, p3);
        check("GPA-09", "on_devices_changed fires once per enumerate/arrival/removal and not on a button",
              after_enum == 1 && after_btn == 1 && after_add == 2 && n == 3,
              detail("counts=%d", n));
    }
    {
        // Leaving Sdl lets go of the pad; the other connector keeps its own (sticky).
        const SDL_JoystickID p4 = gpa_attach("jnext pad A", 0x1234, 0x0001, false);
        Joystick j6; j6.reset();
        GamepadHost h6(j6);
        h6.enumerate_existing_devices();
        const bool before = h6.dispatcher().slot_for_instance(p2) == 0 &&
                            h6.dispatcher().slot_for_instance(p4) == 1;
        h6.set_source(0, JoySource::None);
        check("GPA-10", "switching a connector to None unbinds its pad and leaves the other connector alone",
              before && h6.dispatcher().instance_for_slot(0) == 0 &&
              h6.dispatcher().slot_for_instance(p2) == -1 &&
              h6.dispatcher().slot_for_instance(p4) == 1,
              detail("p2=%d", h6.dispatcher().slot_for_instance(p2)));
        SDL_DetachVirtualJoystick(p4);
    }
    SDL_DetachVirtualJoystick(p2);
    {
        // A cold boot rebuilds the host while SDL and its pads carry on. Two
        // identical pads, Joy 1 assigned to the second ("#2"); the first is
        // replugged (it gets "<guid>" back), then the host is rebuilt: the
        // assignment must stay on the SAME physical pad, i.e. the ids must not
        // be renumbered in arrival order.
        const SDL_JoystickID qa = gpa_attach("jnext pad A", 0x1234, 0x0001, false);
        const SDL_JoystickID qb = gpa_attach("jnext pad A", 0x1234, 0x0001, false);
        const std::string Q = gpa_guid(qa);
        SDL_JoystickID qa2 = 0;
        bool before = false, after = false, ids_ok = false;
        {
            Joystick jq; jq.reset();
            GamepadHost h(jq);
            h.set_device(0, JoyDeviceRef{ Q + "#2", "jnext pad A" });
            h.enumerate_existing_devices();
            before = h.dispatcher().slot_for_instance(qb) == 0;
            SDL_DetachVirtualJoystick(qa);
            gpa_feed(h, SDL_EVENT_JOYSTICK_REMOVED, qa);
            qa2 = gpa_attach("jnext pad A", 0x1234, 0x0001, false);
            gpa_feed(h, SDL_EVENT_JOYSTICK_ADDED, qa2);
        }
        {
            Joystick jq; jq.reset();
            GamepadHost h(jq);   // the rebuilt host
            h.set_device(0, JoyDeviceRef{ Q + "#2", "jnext pad A" });
            h.enumerate_existing_devices();
            after = h.dispatcher().slot_for_instance(qb) == 0;
            const auto d = h.devices();
            ids_ok = d.size() == 2 && d[0].id == Q + "#2" && d[1].id == Q;   // qb, qa2 in iid order
        }
        check("GPA-11", "after a replug and a host rebuild (cold boot) the assignment stays on the same physical pad, ids unchanged",
              before && after && ids_ok, detail("after=%d", after));
        SDL_DetachVirtualJoystick(qb);
        SDL_DetachVirtualJoystick(qa2);
    }
    {
        // Two identical pads, Joy 2 assigned the second ("#2"). The first is
        // unplugged and NOT replugged; a cold boot rebuilds the host. The
        // remaining pad must keep "#2" and its connector, not become "<guid>"
        // and slide to Joy 1 (which would drop Joy 2 into fallback).
        const SDL_JoystickID ra = gpa_attach("jnext pad A", 0x1234, 0x0001, false);
        const SDL_JoystickID rb = gpa_attach("jnext pad A", 0x1234, 0x0001, false);
        const std::string R = gpa_guid(ra);
        {
            Joystick jr; jr.reset();
            GamepadHost h(jr);
            h.set_device(1, JoyDeviceRef{ R + "#2", "jnext pad A" });
            h.enumerate_existing_devices();
            SDL_DetachVirtualJoystick(ra);
            gpa_feed(h, SDL_EVENT_JOYSTICK_REMOVED, ra);
        }
        Joystick jr2; jr2.reset();
        GamepadHost h2(jr2);   // the rebuilt host
        h2.set_device(1, JoyDeviceRef{ R + "#2", "jnext pad A" });
        h2.enumerate_existing_devices();
        const auto d = h2.devices();
        check("GPA-13", "a lone remaining pad keeps its '#2' id and Joy 2 across a host rebuild",
              d.size() == 1 && d[0].id == R + "#2" && d[0].connector == 1 &&
              h2.dispatcher().slot_for_instance(rb) == 1,
              detail("slot=%d", h2.dispatcher().slot_for_instance(rb)));
        SDL_DetachVirtualJoystick(rb);
    }
    {
        // The fallback line is logged when a connector ENTERS fallback, and
        // re-armed by a match or a new assignment; a re-resolve that changes
        // nothing is silent.
        const SDL_JoystickID fa = gpa_attach("jnext pad A", 0x1234, 0x0001, false);
        const std::string F = gpa_guid(fa);
        std::ostringstream cap;
        auto sink = std::make_shared<spdlog::sinks::ostream_sink_mt>(cap);
        sink->set_pattern("%v");
        Log::input()->sinks().push_back(sink);
        auto lines = [&] {
            size_t n = 0;
            const std::string t = cap.str();
            for (size_t p = t.find("is not connected; using the first free controller"); p != std::string::npos;
                 p = t.find("is not connected; using the first free controller", p + 1)) ++n;
            return n;
        };
        Joystick jf; jf.reset();
        GamepadHost h(jf);
        const std::string gone1(32, 'e'), gone2(32, 'd');
        h.set_device(0, JoyDeviceRef{ gone1, "Gone" });
        h.enumerate_existing_devices();
        const size_t first = lines();
        SDL_Event b{};
        b.type = SDL_EVENT_GAMEPAD_BUTTON_DOWN;
        b.gbutton.which = fa; b.gbutton.button = SDL_GAMEPAD_BUTTON_SOUTH; b.gbutton.down = true;
        h.handle_event(b);
        h.set_source(0, JoySource::Sdl);          // unchanged source: re-resolve, no new entry
        const size_t quiet = lines();
        h.set_device(0, JoyDeviceRef{ gone2, "Gone 2" });   // a new absent assignment
        const size_t after_new = lines();
        // Assign the id a second identical pad WILL get, so it is absent now (logs),
        // matches when the pad arrives (silent), and re-enters fallback when it leaves.
        h.set_device(0, JoyDeviceRef{ F + "#2", "jnext pad A" });
        const size_t absent_again = lines();
        const SDL_JoystickID fb = gpa_attach("jnext pad A", 0x1234, 0x0001, false);
        gpa_feed(h, SDL_EVENT_JOYSTICK_ADDED, fb);
        const size_t on_match = lines();
        SDL_DetachVirtualJoystick(fb);
        gpa_feed(h, SDL_EVENT_JOYSTICK_REMOVED, fb);
        const size_t after_match = lines();
        Log::input()->sinks().pop_back();
        check("GPA-12", "fallback line: once on entry, silent on a no-change re-resolve, again after a new assignment and after a match",
              first == 1 && quiet == 1 && after_new == 2 && absent_again == 3 &&
              on_match == 3 && after_match == 4,
              detail("first=%d", (int)first) + detail(" quiet=%d", (int)quiet) +
              detail(" new=%d", (int)after_new) + detail(" abs=%d", (int)absent_again) +
              detail(" onmatch=%d", (int)on_match) + detail(" match=%d", (int)after_match));
        SDL_DetachVirtualJoystick(fa);
    }
    GamepadHost::set_virtual_only(false);
    SDL_Quit();
}

// -- GPD: the connect line's SDL mapping and the input=debug event trace (GH #626) --
//
// No VHDL oracle (host-side input; the FPGA only sees i_JOY_LEFT/RIGHT,
// zxnext.vhd:3441-3442). The oracle is SDL's own API: the mapping SDL reports for
// the device, and SDL's own names for the gamepad button and axis.
static void test_gh626_gamepad_diag() {
    set_group("GPD");
    static const char* const ids[] = { "GPD-01", "GPD-02", "GPD-03", "GPD-04", "GPD-06",
                                       "GPD-07", "GPD-08", "GPD-09" };
    if (!SDL_Init(SDL_INIT_JOYSTICK | SDL_INIT_GAMEPAD)) {
        for (const char* id : ids) skip(id, "SDL joystick subsystem unavailable on this host");
        return;
    }
    const SDL_JoystickID a = gpa_attach("jnext {} pad", 0x1234, 0x0001, false);
    if (!a) {
        for (const char* id : ids) skip(id, "SDL_AttachVirtualJoystick unavailable");
        SDL_Quit();
        return;
    }
    GamepadHost::set_virtual_only(true);

    auto& lg = Log::input();
    const auto saved_level = lg->level();
    lg->set_level(spdlog::level::info);
    std::ostringstream cap;
    auto sink = std::make_shared<spdlog::sinks::ostream_sink_mt>(cap);
    sink->set_pattern("%v");
    lg->sinks().push_back(sink);
    auto count = [&](const std::string& needle) {
        size_t n = 0;
        const std::string t = cap.str();
        for (size_t p = t.find(needle); p != std::string::npos; p = t.find(needle, p + 1)) ++n;
        return n;
    };

    Joystick joy; joy.reset();
    GamepadHost host(joy);
    host.enumerate_existing_devices();
    const std::string G = gpa_guid(a);

    {
        // The mapping of the opened gamepad (it adds platform:), not ForID's.
        SDL_Gamepad* pad = SDL_OpenGamepad(a);
        char* m = pad ? SDL_GetGamepadMapping(pad) : nullptr;
        if (pad) SDL_CloseGamepad(pad);
        const std::string want = "Joystick 1 connected: 'jnext {} pad' [" + G +
                                 "] (gamepad, SDL mapping: " + (m ? m : "(none)") + ")";
        SDL_free(m);
        check("GPD-01", "gamepad connect line ends with the mapping SDL applied, verbatim; a name with {} is literal",
              count(want) == 1, "want=" + want + " || got=" + [&] { std::string t = cap.str(); for (char& ch : t) if (ch == '\n') ch = '|'; return t; }());
    }

    auto gbtn = [&](SDL_GamepadButton b, bool down) {
        SDL_Event e{};
        e.type = down ? SDL_EVENT_GAMEPAD_BUTTON_DOWN : SDL_EVENT_GAMEPAD_BUTTON_UP;
        e.gbutton.which = a; e.gbutton.button = b; e.gbutton.down = down;
        host.handle_event(e);
    };
    auto gaxis = [&](SDL_GamepadAxis x, int v) {
        SDL_Event e{};
        e.type = SDL_EVENT_GAMEPAD_AXIS_MOTION;
        e.gaxis.which = a; e.gaxis.axis = x; e.gaxis.value = static_cast<Sint16>(v);
        host.handle_event(e);
    };

    // Info level (the default): nothing is traced.
    gbtn(SDL_GAMEPAD_BUTTON_DPAD_RIGHT, true);
    gbtn(SDL_GAMEPAD_BUTTON_DPAD_RIGHT, false);
    gaxis(SDL_GAMEPAD_AXIS_LEFTY, 32767);
    gaxis(SDL_GAMEPAD_AXIS_LEFTY, 0);
    check("GPD-04", "at the default info level a routed controller event logs nothing",
          count("Joy 1 <-") == 0, "log=" + cap.str());

    lg->set_level(spdlog::level::debug);
    {
        const std::string dpr = SDL_GetGamepadStringForButton(SDL_GAMEPAD_BUTTON_DPAD_RIGHT);
        gbtn(SDL_GAMEPAD_BUTTON_DPAD_RIGHT, true);
        const size_t one_line = count("Joy 1 <-");
        gbtn(SDL_GAMEPAD_BUTTON_DPAD_RIGHT, false);
        check("GPD-02", "debug: DPAD_RIGHT down logs exactly one line with SDL's button name and the post-dispatch vector; the release logs the up line",
              dpr == "dpright" && one_line == 1 &&
              count("Joy 1 <- gamepad button dpright down -> bits 0x001") == 1 &&
              count("Joy 1 <- gamepad button dpright up -> bits 0x000") == 1 &&
              count("Joy 1 <-") == 2,
              "log=" + cap.str());
    }
    gaxis(SDL_GAMEPAD_AXIS_LEFTY, 32767);
    check("GPD-03", "debug: LEFTY +32767 logs the axis name, value and the Down vector",
          count("gamepad axis lefty 32767 -> bits 0x004") == 1, "log=" + cap.str());
    gaxis(SDL_GAMEPAD_AXIS_LEFTY, 0);

    // The JOY* copies SDL posts for a gamepad-opened pad: never applied, traced
    // at debug with a marker (an element the mapping leaves unbound has only this).
    auto jaxis = [&](int ax, int v) {
        SDL_Event e{};
        e.type = SDL_EVENT_JOYSTICK_AXIS_MOTION;
        e.jaxis.which = a; e.jaxis.axis = static_cast<Uint8>(ax); e.jaxis.value = static_cast<Sint16>(v);
        host.handle_event(e);
    };
    auto jbtn = [&](int b, bool down) {
        SDL_Event e{};
        e.type = down ? SDL_EVENT_JOYSTICK_BUTTON_DOWN : SDL_EVENT_JOYSTICK_BUTTON_UP;
        e.jbutton.which = a; e.jbutton.button = static_cast<Uint8>(b); e.jbutton.down = down;
        host.handle_event(e);
    };
    auto jhat = [&](int v) {
        SDL_Event e{};
        e.type = SDL_EVENT_JOYSTICK_HAT_MOTION;
        e.jhat.which = a; e.jhat.hat = 0; e.jhat.value = static_cast<Uint8>(v);
        host.handle_event(e);
    };
    cap.str("");
    jaxis(1, 32767);
    check("GPD-06", "debug: a JOY* axis copy of a gamepad-opened pad logs one marked line and changes no bits",
          count("Joy 1 <- raw axis 1 32767 (gamepad-mapped, not applied) -> bits 0x000") == 1 &&
          count("Joy 1 <-") == 1 && host.dispatcher().bits12(0) == 0, "log=" + cap.str());
    cap.str("");
    jbtn(0, true);
    jbtn(0, false);
    check("GPD-07", "debug: JOY* button copies (down, up) log marked lines and change no bits",
          count("Joy 1 <- raw button 0 down (gamepad-mapped, not applied) -> bits 0x000") == 1 &&
          count("Joy 1 <- raw button 0 up (gamepad-mapped, not applied) -> bits 0x000") == 1 &&
          count("Joy 1 <-") == 2 && host.dispatcher().bits12(0) == 0, "log=" + cap.str());
    cap.str("");
    jhat(SDL_HAT_LEFT);
    check("GPD-08", "debug: a JOY* hat copy logs one marked line and changes no bits",
          count("Joy 1 <- raw hat 0 0x08 (gamepad-mapped, not applied) -> bits 0x000") == 1 &&
          count("Joy 1 <-") == 1 && host.dispatcher().bits12(0) == 0, "log=" + cap.str());
    jhat(0);
    lg->set_level(spdlog::level::info);
    cap.str("");
    jaxis(1, 32767); jaxis(1, 0); jbtn(0, true); jbtn(0, false); jhat(SDL_HAT_LEFT); jhat(0);
    check("GPD-09", "at the default info level the JOY* copies log nothing",
          count("Joy 1 <-") == 0 && host.dispatcher().bits12(0) == 0, "log=" + cap.str());

    lg->sinks().pop_back();
    lg->set_level(saved_level);
    SDL_DetachVirtualJoystick(a);
    GamepadHost::set_virtual_only(false);
    SDL_Quit();
}

// -- ROMKB: the real 48K ROM against the Router's backlog drain (GH #386) ----
//
// ORACLE: the Spectrum ROM's own KEYBOARD routine (48.rom 0x02BF-0x02F4), not
// the Router. Two key sets (KSTATE $5C00/$5C04); each interrupt decrements a
// busy set's counter and frees it at 0 (loop 0x02C6-0x02D6, DEC (HL) at
// 0x02CB); a new key with no free set is dropped (RET Z at 0x02F0); a new
// key's counter is set to 5 (LD (HL),$05 at 0x02F4); the same key seen again
// while its set is busy is a REPEAT (K-REPEAT, 0x0310). So three distinct
// keys, or a repeated one, delivered one per frame lose a character inside
// the ROM even though the matrix showed every one of them to a frame. The
// Router, the Keyboard and the machine are the real ones; only the host's
// events are scripted, exactly as a frontend tick feeds them: events, frame,
// on_tick_end.
namespace gh386_rom {

using KRouter = host_key_latch::Router<Keyboard, SDL_Scancode>;

std::string sd_image() {
    return test_sd_image_path();
}

bool boot_48k(Emulator& emu) {
    EmulatorConfig cfg;
    cfg.type = MachineType::ZX48K;
    cfg.rewind_buffer_frames = 0;
    cfg.sd_card_image = sd_image();
    cfg.sd_card_readonly = true;
    if (!emu.init(cfg)) return false;
    for (int i = 0; i < 200; ++i) emu.run_frame();   // to the K prompt
    return true;
}

void tick(Emulator& emu, KRouter& r, int frames = 1) {
    for (int i = 0; i < frames; ++i) emu.run_frame();
    r.on_tick_end(frames);
}

void tap(KRouter& r, SDL_Scancode sc) {
    r.on_host_key(sc, true);
    r.on_host_key(sc, false);
}

/// The bytes of the BASIC edit line, up to the ENTER that ends it.
std::vector<uint8_t> edit_line(Emulator& emu) {
    uint16_t p = static_cast<uint16_t>(emu.mmu().peek(0x5C59) |
                                       (emu.mmu().peek(0x5C5A) << 8));   // E_LINE
    std::vector<uint8_t> out;
    for (int i = 0; i < 32; ++i) {
        const uint8_t b = emu.mmu().peek(static_cast<uint16_t>(p + i));
        if (b == 0x0D) break;
        out.push_back(b);
    }
    return out;
}

std::string bytes_str(const std::vector<uint8_t>& v) {
    std::string s;
    for (uint8_t b : v) s += hex2(b) + " ";
    return s;
}

}  // namespace gh386_rom

static void test_gh386_rom_keys() {
    set_group("ROMKB");
    using namespace gh386_rom;

    // ROMKB-01 - B 2 ENTER in ONE gap is BORDER 2.
    {
        Emulator emu;
        const bool ok = boot_48k(emu);
        KRouter r; r.attach(emu.keyboard());
        const int before = ok ? emu.ula().get_border() : -1;
        tap(r, SDL_SCANCODE_B); tap(r, SDL_SCANCODE_2); tap(r, SDL_SCANCODE_RETURN);
        for (int i = 0; i < 60; ++i) tick(emu, r);
        check("ROMKB-01",
              "B 2 ENTER delivered in one host gap reaches the 48K ROM as BORDER 2 "
              "(48.rom KEYBOARD 0x02BF-0x02F4: a third key inside 5 frames is dropped)",
              ok && before != 2 && emu.ula().get_border() == 2,
              "border before=" + std::to_string(before) + " after=" +
                  std::to_string(emu.ula().get_border()));
    }

    // ROMKB-02 - B 1 1 in ONE gap: the repeated key is a second keystroke.
    {
        Emulator emu;
        const bool ok = boot_48k(emu);
        KRouter r; r.attach(emu.keyboard());
        tap(r, SDL_SCANCODE_B); tap(r, SDL_SCANCODE_1); tap(r, SDL_SCANCODE_1);
        for (int i = 0; i < 40; ++i) tick(emu, r);
        const std::vector<uint8_t> line = edit_line(emu);
        // The line holds the BORDER token and both digits; the cursor is a
        // later byte, so compare the prefix.
        const std::vector<uint8_t> want{0xE7, 0x31, 0x31};
        check("ROMKB-02",
              "B 1 1 delivered in one host gap types BORDER 11, not BORDER 1 "
              "(48.rom K-REPEAT 0x0310: the same key inside 5 frames is a repeat)",
              ok && line.size() >= 3 && std::equal(want.begin(), want.end(), line.begin()),
              "edit line: " + bytes_str(line));
    }

    // ROMKB-03 - a snapshot load wipes the matrix; reassert() restores the key.
    {
        auto run = [](bool reassert, std::vector<uint8_t>& line) {
            Emulator emu;
            if (!boot_48k(emu)) return false;
            KRouter r; r.attach(emu.keyboard());
            const std::string jns = (std::filesystem::temp_directory_path() /
                ("jnext_gh386_" + std::to_string(::getpid()) + ".jns")).string();
            bool good = emu.save_jns_file(jns);
            r.on_host_key(SDL_SCANCODE_B, true);
            r.on_host_key(SDL_SCANCODE_B, false);     // release deferred: no frame saw it
            // The frontends' four load sites all call the keys helper; without
            // it the plain load is what they did before GH #386.
            good = good && (reassert
                ? emulator_apply_load_keeping_keys(emu, jns, false,
                                                   std::function<void(MachineType)>{}, r)
                : emulator_apply_load(emu, jns, false));
            for (int i = 0; i < 20; ++i) tick(emu, r);
            std::filesystem::remove(jns);
            line = edit_line(emu);
            return good;
        };
        std::vector<uint8_t> with, without;
        const bool a = run(true, with);
        const bool b = run(false, without);
        check("ROMKB-03",
              "a key the host pressed just before a snapshot load reaches the ROM through the frontends' load helper "
              "(the load wipes the matrix), and does not without it",
              a && b && !with.empty() && with[0] == 0xE7 && (without.empty() || without[0] != 0xE7),
              "with: " + bytes_str(with) + "without: " + bytes_str(without));
    }
}

// -- HIC: when the guest sees a key change (GH #450) -------------------------
//
// ORACLE. The commit POSITION is the VHDL interrupt position
// (c_int_h, c_int_v), zxula_timing.vhd:551 with the per-timing constants at
// :155/:163 (Pentagon), :187/:199 (128K), :189/:199 (+3, Next), :257/:265
// (48K). Hardware has no input phase at all: membrane.vhd:99-155 scans the
// keys continuously, so a real key change is asynchronous to the frame. The
// POLICY of committing at the interrupt, rather than at the frame boundary, is
// a host policy, and its oracle is FUSE 1.5.7 spectrum.c:91-103: the frame
// event runs z80_interrupt() FIRST and ui_event() (host input) after it, so a
// key lands after the interrupt has been entered. A program polling the keys
// therefore cannot act on a key before its ISR has run. Ms. Nam-Pac pages a
// bank holding its music with interrupts enabled as soon as it sees a key; a
// key shown 292 T BEFORE the interrupt made that window straddle the
// interrupt and the guest jumped to $0000.
//
// The guest is our own hand-assembled code (no third-party bytes), in
// uncontended bank 2 at $8000 so every timing below is the interrupt's alone.
namespace gh450_hic {

[[maybe_unused]] constexpr uint16_t TICK = 0x9000, SEEN = 0x9001, ISR_READ = 0x9002,
                   ISR_PREV = 0x9003, LASTMAIN = 0x9004, DONE = 0x9005,
                   MARKER = 0x9006, ISR_A = 0x9007, SEEN_ITER = 0x9008, ISR_E = 0x900A;

// Subroutines that leave A != 0 exactly when the watched key is down.
const std::vector<uint8_t> kReadSpace = {      // port $7FFE bit 0, active low
    0x01, 0xFE, 0x7F,   // LD BC,$7FFE
    0xED, 0x78,         // IN A,(C)
    0x2F,               // CPL
    0xE6, 0x01,         // AND 1
    0xC9 };
const std::vector<uint8_t> kReadCaps = {       // port $FEFE bit 0, active low
    0x01, 0xFE, 0xFE, 0xED, 0x78, 0x2F, 0xE6, 0x01, 0xC9 };
const std::vector<uint8_t> kReadNrB0Up = {     // NR $B0 bit 3 (UP), active high
    0x01, 0x3B, 0x24,   // LD BC,$243B
    0x3E, 0xB0,         // LD A,$B0
    0xED, 0x79,         // OUT (C),A
    0x01, 0x3B, 0x25,   // LD BC,$253B
    0xED, 0x78,         // IN A,(C)
    0xE6, 0x08,         // AND 8
    0xC9 };

const std::vector<uint8_t> kReadZ = {          // port $FEFE bit 1 (Z, row 0), active low
    0x01, 0xFE, 0xFE, 0xED, 0x78, 0x2F, 0xE6, 0x02, 0xC9 };
const std::vector<uint8_t> kReadSym = {        // port $7FFE bit 1 (Symbol Shift), active low
    0x01, 0xFE, 0x7F, 0xED, 0x78, 0x2F, 0xE6, 0x02, 0xC9 };
const std::vector<uint8_t> kReadUpFold = {     // port $EFFE bit 3: UP folds into row 4 col 3
    0x01, 0xFE, 0xEF, 0xED, 0x78, 0x2F, 0xE6, 0x08, 0xC9 };
const std::vector<uint8_t> kReadNrB1Delete = { // NR $B1 bit 7 (DELETE), active high
    0x01, 0x3B, 0x24, 0x3E, 0xB1, 0xED, 0x79, 0x01, 0x3B, 0x25, 0xED, 0x78, 0xE6, 0x80, 0xC9 };
// The RELEASE probes: A != 0 exactly when UP is UP (released).
const std::vector<uint8_t> kReadNrB0UpReleased = {
    0x01, 0x3B, 0x24, 0x3E, 0xB0, 0xED, 0x79, 0x01, 0x3B, 0x25, 0xED, 0x78,
    0xE6, 0x08, 0xEE, 0x08, 0xC9 };            // AND 8 ; XOR 8
const std::vector<uint8_t> kReadUpFoldReleased = {
    0x01, 0xFE, 0xEF, 0xED, 0x78, 0xE6, 0x08, 0xC9 };

struct Rig {
    Emulator emu;
    bool ok = false;
};

std::string sd_image() {
    return test_sd_image_path();
}

void put(Emulator& emu, uint16_t at, const std::vector<uint8_t>& b) {
    for (size_t i = 0; i < b.size(); ++i)
        emu.mmu().write(static_cast<uint16_t>(at + i), b[i]);
}

bool init(Rig& r, MachineType t, int rewind_frames = 0) {
    EmulatorConfig cfg;
    cfg.type = t;
    cfg.rewind_buffer_frames = rewind_frames;
    cfg.sd_card_image = sd_image();
    cfg.sd_card_readonly = true;
    r.ok = r.emu.init(cfg);
    return r.ok;
}

void start_at_8000(Emulator& emu) {
    auto regs = emu.cpu().get_registers();
    regs.PC = 0x8000;
    emu.cpu().set_registers(regs);
}

// The polling program: IM 2 (I=$BE, table $BE00-$BF00 = $BF, JP at $BFBF),
// ISR at $8200, the read subroutine at $8300.
//   main:  loop: CALL read; LD (LASTMAIN),A; INC HL; OR A; JR Z,loop
//          then SEEN_ITER = HL, SEEN = tick, DONE = 1, spin.
//   ISR:   ISR_PREV = LASTMAIN (the main loop's last read before the ISR),
//          ISR_READ = its own read, tick++.
void build_poller(Rig& r, const std::vector<uint8_t>& read, bool ei, int inline_pad = -1) {
    Emulator& emu = r.emu;
    std::vector<uint8_t> main_code = {
        0x31, 0x00, 0x8F,       // LD SP,$8F00
        0x3E, 0xBE, 0xED, 0x47, // LD A,$BE ; LD I,A
        0xED, 0x5E,             // IM 2
        0x21, 0x00, 0x00,       // LD HL,0
        static_cast<uint8_t>(ei ? 0xFB : 0xF3) };   // EI / DI
    if (inline_pad < 0) {
        // loop = $800D
        main_code.insert(main_code.end(), {
            0xCD, 0x00, 0x83,       // CALL $8300
            0x32, 0x04, 0x90,       // LD (LASTMAIN),A
            0x23,                   // INC HL
            0xB7,                   // OR A
            0x28, 0xF6 });          // JR Z,loop
    } else {
        // The bare poll, `inline_pad` NOPs then IN A,(C) ; BIT 0,A ; JR NZ: no
        // instruction after the IN changes A, so A at the ISR's first
        // instruction IS the value the last IN of the main loop read.
        main_code.insert(main_code.end(), { 0x01, 0xFE, 0x7F });   // LD BC,$7FFE
        main_code.insert(main_code.end(), static_cast<size_t>(inline_pad), 0x00);
        main_code.insert(main_code.end(), {
            0xED, 0x78,             // IN A,(C)
            0xCB, 0x47,             // BIT 0,A
            0x20, static_cast<uint8_t>(256 - (inline_pad + 6)) });   // JR NZ,loop
    }
    main_code.insert(main_code.end(), {
        0x22, 0x08, 0x90,       // LD (SEEN_ITER),HL
        0x3A, 0x00, 0x90,       // LD A,(TICK)
        0x32, 0x01, 0x90,       // LD (SEEN),A
        0x3E, 0x01,             // LD A,1
        0x32, 0x05, 0x90,       // LD (DONE),A
        0x18, 0xFE });          // JR $
    put(emu, 0x8000, main_code);
    // ISR. The bare-poll variant starts with its OWN IN (into E, which that main
    // loop never uses) so the interrupt routine's very first instruction reads
    // the key; both variants then save A as the interrupted code left it.
    std::vector<uint8_t> isr;
    if (inline_pad >= 0) isr.insert(isr.end(), { 0xED, 0x58 });   // IN E,(C)
    isr.insert(isr.end(), {
        0x32, 0x07, 0x90,       // LD (ISR_A),A  (A as the interrupted code left it)
        0xF5, 0xC5,             // PUSH AF ; PUSH BC
        0x7B,                   // LD A,E
        0x32, 0x0A, 0x90,       // LD (ISR_E),A  (the ISR's first IN, bare variant)
        0x3A, 0x04, 0x90,       // LD A,(LASTMAIN)
        0x32, 0x03, 0x90,       // LD (ISR_PREV),A
        0xCD, 0x00, 0x83,       // CALL $8300
        0x32, 0x02, 0x90,       // LD (ISR_READ),A
        0x3A, 0x00, 0x90, 0x3C, 0x32, 0x00, 0x90,   // tick++
        0xC1, 0xF1, 0xFB, 0xC9 });                  // POP BC ; POP AF ; EI ; RET
    put(emu, 0x8200, isr);
    put(emu, 0x8300, read);
    for (uint16_t a = 0xBE00; a <= 0xBF00; ++a) emu.mmu().write(a, 0xBF);
    put(emu, 0xBFBF, { 0xC3, 0x00, 0x82 });         // JP $8200
    for (uint16_t a = TICK; a <= 0x900F; ++a) emu.mmu().write(a, 0);
    start_at_8000(emu);
}

struct Obs {
    uint8_t  t = 0, seen = 0, done = 0, isr_read = 0, isr_prev = 0xEE, tick = 0, isr_a = 0xEE, isr_e = 0xEE;
    uint16_t seen_iter = 0;
};

uint8_t pk(Emulator& e, uint16_t a) { return e.mmu().peek(a); }

Obs collect(Emulator& e, uint8_t t) {
    Obs o;
    o.t = t;
    o.seen = pk(e, SEEN);
    o.done = pk(e, DONE);
    o.isr_read = pk(e, ISR_READ);
    o.isr_prev = pk(e, ISR_PREV);
    o.isr_a = pk(e, ISR_A);
    o.isr_e = pk(e, ISR_E);
    o.tick = pk(e, TICK);
    o.seen_iter = static_cast<uint16_t>(pk(e, SEEN_ITER) | (pk(e, SEEN_ITER + 1) << 8));
    return o;
}

void warm(Emulator& e, int frames = 4) { for (int i = 0; i < frames; ++i) e.run_frame(); }

// A host key change between frame N and frame N+1, then frame N+1.
Obs host_press_then_frame(Emulator& e, std::function<void(Emulator&)> press) {
    const uint8_t t = pk(e, TICK);
    press(e);
    e.run_frame();
    return collect(e, t);
}

// The "key seen by the main loop only after the ISR that follows the commit
// (`n` ticks after the key was set), that ISR reads it, and the main loop's last
// read before that ISR did not".
bool fuse_order(const Obs& o, int n = 1) {
    return o.done == 1 && o.seen == static_cast<uint8_t>(o.t + n) &&
           o.isr_read != 0 && o.isr_prev == 0;
}

std::string obs_str(const Obs& o) {
    char b[160];
    std::snprintf(b, sizeof(b), "t=%u seen=%u done=%u isr_read=%u isr_prev=%u tick=%u",
                  o.t, o.seen, o.done, o.isr_read, o.isr_prev, o.tick);
    return b;
}

void press_space(Emulator& e) { e.keyboard().set_key(SDL_SCANCODE_SPACE, true); }

}  // namespace gh450_hic

static void test_gh450_hic() {
    set_group("HIC");
    using namespace gh450_hic;

    // HIC-01 - 128K: the main loop first sees a key set between frames only
    // after frame N+1's interrupt (FUSE spectrum.c:91-103: input after
    // z80_interrupt()). Before the fix it saw it at the edge, tick unchanged.
    // HIC-02 - and the ISR of frame N+1 reads it down, and the main loop's last
    // read before that ISR saw it up (nothing sneaks in between).
    {
        Rig r;
        Obs o;
        if (init(r, MachineType::ZX128K)) {
            build_poller(r, kReadSpace, true);
            warm(r.emu);
            o = host_press_then_frame(r.emu, press_space);
        }
        check("HIC-01", "128K: a key set between frames is first seen by the main loop after frame N+1's ISR",
              r.ok && o.done == 1 && o.seen == static_cast<uint8_t>(o.t + 1),
              obs_str(o));
        // HIC-02 is run over 48 loop phases on one machine: each extra NOP before
        // the main loop's IN moves it 4 T against the interrupt, so
        // some phase puts an IN that BEGINS before the edge with its bus cycle
        // AFTER it (an eight-T window), and some put the last IN a few T before
        // it. Neither may see the key.
        std::string bad_pads;
        if (r.ok) {
            for (int pad = 0; pad < 48; ++pad) {
                r.emu.keyboard().set_key(SDL_SCANCODE_SPACE, false);
                warm(r.emu, 2);   // the release commits at the interrupt too
                build_poller(r, kReadSpace, true, pad);
                warm(r.emu);
                const Obs op = host_press_then_frame(r.emu, press_space);
                // The ISR's FIRST instruction (an IN) reads it down; the last
                // main-loop IN before it read it up (A at the ISR's first
                // instruction); bit 0 clear = down, set = up.
                if (!((op.isr_e & 1) == 0 && (op.isr_a & 1) != 0))
                    bad_pads += std::to_string(pad) + " ";
            }
        }
        check("HIC-02", "128K: the ISR of N+1 reads the key down as its very first instruction and the main loop's last IN before it read it up, in every one of 48 loop phases (FUSE order)",
              r.ok && o.isr_read != 0 && o.isr_prev == 0 && bad_pads.empty(),
              obs_str(o) + " bad pads: " + bad_pads);
    }

    // HIC-03 - 48K: INT at (116,0) = 58.5 T into the frame; the same order.
    {
        Rig r;
        Obs o;
        if (init(r, MachineType::ZX48K)) {
            build_poller(r, kReadSpace, true);
            warm(r.emu);
            o = host_press_then_frame(r.emu, press_space);
        }
        check("HIC-03", "48K: key seen only after the ISR (INT at 116,0, zxula_timing.vhd:257/:265)",
              r.ok && fuse_order(o),
              obs_str(o));
    }

    // HIC-04 - Pentagon: INT at (439,319), 4 T (32 master cycles) before the frame boundary, so the
    // commit is the LAST thing of frame N+1 and the ISR that reads the key runs
    // at the start of frame N+2 (the ISR of N, accepted after the boundary,
    // runs first and still sees the old state). The main loop polls the whole
    // of frame N+1 and does not see the key: seen = t + 2.
    {
        Rig r;
        Obs o;
        if (init(r, MachineType::PENTAGON)) {
            build_poller(r, kReadSpace, true);
            warm(r.emu);
            const uint8_t t = pk(r.emu, TICK);
            press_space(r.emu);
            r.emu.run_frame();
            r.emu.run_frame();
            o = collect(r.emu, t);
        }
        check("HIC-04",
              "Pentagon: the main loop polls the whole pre-INT frame and does not see the key (INT at 439,319, zxula_timing.vhd:155/:163)",
              r.ok && fuse_order(o, 2),
              obs_str(o));
    }

    // HIC-05 - the Ms. Nam-Pac mechanism. IM2 table in bank 0 at $C000, music
    // bank 6 paged with EI for ~420 T as soon as the key is seen. In bank 6
    // the vector word is $8F8F: a routine that writes $DE to MARKER (the
    // crash). Passing needs the key to be seen AFTER the interrupt, so the
    // window ends long before the next one.
    {
        Rig r;
        bool done = false;
        uint8_t marker = 0xEE;
        if (init(r, MachineType::ZX128K)) {
            Emulator& e = r.emu;
            put(e, 0x8000, {
                0x31, 0x00, 0x8F,       // LD SP,$8F00
                0x3E, 0xC0, 0xED, 0x47, // LD A,$C0 ; LD I,A
                0xED, 0x5E,             // IM 2
                0x01, 0xFE, 0x7F,       // LD BC,$7FFE
                0xFB,                   // EI
                // loop = $800D
                0xED, 0x78,             // IN A,(C)
                0xCB, 0x47,             // BIT 0,A
                0x20, 0xFA,             // JR NZ,loop
                0x01, 0xFD, 0x7F,       // LD BC,$7FFD
                0x3E, 0x16,             // LD A,$16
                0xED, 0x79,             // OUT (C),A   bank 6 at $C000
                0x06, 0x20,             // LD B,32
                0x10, 0xFE,             // DJNZ $      ~420 T with EI
                0x01, 0xFD, 0x7F,       // LD BC,$7FFD
                0x3E, 0x10,             // LD A,$10
                0xED, 0x79,             // OUT (C),A   bank 0 back
                0x3E, 0x01,             // LD A,1
                0x32, 0x05, 0x90,       // LD (DONE),A
                0x18, 0xFE });          // JR $
            put(e, 0x8200, { 0xF5, 0x3A, 0x00, 0x90, 0x3C, 0x32, 0x00, 0x90, 0xF1, 0xFB, 0xC9 });
            put(e, 0x8F8F, { 0x3E, 0xDE, 0x32, 0x06, 0x90, 0x18, 0xFE });  // FAIL: marker=$DE
            // Bank 0 table and JP at $8181, then bank 6's $C0FF/$C100.
            e.port().out(0x7FFD, 0x10);
            for (uint16_t a = 0xC000; a <= 0xC100; ++a) e.mmu().write(a, 0x81);
            put(e, 0x8181, { 0xC3, 0x00, 0x82 });
            e.port().out(0x7FFD, 0x16);
            e.mmu().write(0xC0FF, 0x8F);
            e.mmu().write(0xC100, 0x8F);
            e.port().out(0x7FFD, 0x10);
            for (uint16_t a = TICK; a <= 0x900F; ++a) e.mmu().write(a, 0);
            start_at_8000(e);
            warm(e);
            press_space(e);
            for (int i = 0; i < 3; ++i) e.run_frame();
            done   = pk(e, DONE) == 1;
            marker = pk(e, MARKER);
        }
        check("HIC-05", "128K: a program that pages a bank on its first sight of a key with EI survives (the interrupt vector is read from bank 0)",
              r.ok && done && marker == 0,
              detail("done=%d marker=0x%02X", done, marker));
    }

    // HIC-06 - the same through the injection path (--delayed-keypress): a
    // pulse is pressed at the edge ending frame N, so it commits at frame N+1's
    // interrupt, like a host key.
    {
        Rig r;
        Obs o;
        if (init(r, MachineType::ZX128K)) {
            build_poller(r, kReadSpace, true);
            warm(r.emu);
            r.emu.keyboard().queue_auto_type({ { 7, 0, -1, -1, 5 } });
            r.emu.run_frame();                       // frame N: the edge presses it
            const uint8_t t = pk(r.emu, TICK);
            r.emu.run_frame();                       // frame N+1
            o = collect(r.emu, t);
        }
        check("HIC-06", "128K: a queued key pulse commits at the next frame's interrupt, like a host key",
              r.ok && fuse_order(o),
              obs_str(o));
    }

    // HIC-07 - Next: the extended keys (NR $B0) commit at the same point.
    {
        Rig r;
        Obs o;
        if (init(r, MachineType::ZXN_ISSUE2)) {
            build_poller(r, kReadNrB0Up, true);
            warm(r.emu);
            o = host_press_then_frame(r.emu, [](Emulator& e) {
                e.keyboard().set_extended_key(static_cast<int>(Keyboard::ExtKey::UP), true);
            });
        }
        check("HIC-07", "Next: NR 0xB0 shows an extended key to the main loop only after the ISR of N+1 (zxnext.vhd:6208)",
              r.ok && fuse_order(o),
              obs_str(o));
    }

    // HIC-08 - the commit is a raster position, not the interrupt: with the ULA
    // interrupt DISABLED (NR 0x22 bit 2) and DI, the polling loop still sees the
    // key from the interrupt position on and not before. The loop's iteration
    // count (HL, reset at the frame edge) places the first sighting.
    {
        Rig r;
        double iter = -1, expect = -2, per_frame = 0;
        bool ok = false;
        if (init(r, MachineType::ZXN_ISSUE2)) {
            Emulator& e = r.emu;
            build_poller(r, kReadSpace, false);
            nr_write(e, 0x22, 0x04);                     // ULA interrupt off
            warm(e);
            // Calibrate: iterations in one frame with no key.
            auto reset_hl = [&e]() {
                auto g = e.cpu().get_registers();
                g.HL = 0;
                e.cpu().set_registers(g);
            };
            reset_hl();
            e.run_frame();
            per_frame = e.cpu().get_registers().HL;
            reset_hl();
            press_space(e);
            e.run_frame();
            iter = static_cast<double>(pk(e, SEEN_ITER) | (pk(e, SEEN_ITER + 1) << 8));
            const double edge = static_cast<double>(e.video_timing().frame_int_master_cycle_offset() + 4);
            expect = per_frame * edge / static_cast<double>(e.timing().master_cycles_per_frame);
            ok = pk(e, DONE) == 1;
        }
        check("HIC-08", "Next, ULA INT disabled, DI: the first sighting is at the interrupt position, not at the frame edge",
              r.ok && ok && iter >= expect - 0.5 && iter <= expect + 2.5,
              std::string("iter=") + std::to_string(iter) + " expect=" + std::to_string(expect) +
              " per_frame=" + std::to_string(per_frame));
    }

    // HIC-09 - the guest's view is machine state: a boundary snapshot carrying
    // a pending host change replays the same way (ring rewind, and a state
    // save/load into a fresh machine).
    {
        Rig r;
        Obs o_rewind, o_load;
        bool rewound = false;
        if (init(r, MachineType::ZX128K, 6)) {
            Emulator& e = r.emu;
            build_poller(r, kReadSpace, true);
            warm(e);
            const uint8_t t = pk(e, TICK);
            press_space(e);
            const uint32_t k = e.frame_num();
            // Boundary snapshot with the key pending, for the fresh machine.
            StateWriter measure;
            e.save_state(measure);
            std::vector<uint8_t> buf(measure.position(), 0);
            StateWriter w(buf.data(), buf.size());
            e.save_state(w);
            e.run_frame();                                   // frame N+1
            rewound = e.rewind_to_frame(k);
            e.run_frame();                                   // replay of N+1
            o_rewind = collect(e, t);

            Rig r2;
            if (init(r2, MachineType::ZX128K)) {
                StateReader rd(buf.data(), buf.size());
                r2.emu.load_state(rd);
                r2.emu.run_frame();
                o_load = collect(r2.emu, t);
            }
        }
        check("HIC-09", "a rewind replay and a load_state of a boundary snapshot with a pending key both commit at the interrupt",
              r.ok && rewound && fuse_order(o_rewind) && fuse_order(o_load),
              obs_str(o_rewind) + " | " + obs_str(o_load));
    }

    // HIC-10 - Caps Shift: released between frames, the guest still sees CS
    // down until the interrupt, and the membrane's extra-scan hold
    // (membrane.vhd:178) then runs from the committed state, so the first scan
    // after the commit still shows it and a later one does not.
    {
        Rig r;
        uint8_t before = 0xEE, after_first = 0xEE, after_later = 0xEE;
        if (init(r, MachineType::ZX128K)) {
            Emulator& e = r.emu;
            build_poller(r, kReadCaps, true);
            e.keyboard().set_key(SDL_SCANCODE_LSHIFT, true);
            warm(e);
            // Guest-visible CS is down (A != 0 in ISR_READ).
            e.keyboard().set_key(SDL_SCANCODE_LSHIFT, false);
            e.run_frame();
            // The ISR of this frame read the committed state.
            before = pk(e, ISR_PREV);
            after_first = pk(e, ISR_READ);
            e.run_frame();
            after_later = pk(e, ISR_READ);
        }
        check("HIC-10", "Caps Shift: down to the guest until frame N+1's interrupt, still down for the first scan after it (membrane.vhd:178 hold), released after",
              r.ok && before != 0 && after_first != 0 && after_later == 0,
              detail("prev=%d first=%d", before, after_first) + detail(" later=%d", after_later));
    }

    // HIC-11 - the raw side is always raw. Outside run_frame nothing is held: a
    // read made by the TEST (no guest running), the accessors the debugger uses
    // and NR 0xB0 all show a key at once. Inside a frame, BEFORE the interrupt,
    // the debugger's input_state() already shows the extended key while the
    // guest's own NR 0xB0 read still does not (inspection shows what is
    // pressed, not what the guest has seen).
    {
        Rig r;
        bool port_sees = false, dbg_sees = false, mid_ok = false;
        int mid_reads = 0;
        if (init(r, MachineType::ZX128K)) {
            Emulator& e = r.emu;
            build_poller(r, kReadSpace, true);
            warm(e);
            press_space(e);
            port_sees = (e.port().in(0x7FFE) & 0x01) == 0;
            e.keyboard().set_extended_key(static_cast<int>(Keyboard::ExtKey::UP), true);
            dbg_sees = e.keyboard().matrix_row(7) == 0xFE &&
                       (e.keyboard().live_extended_keys() & 0x08) != 0 &&
                       (e.keyboard().nr_b0_byte() & 0x08) != 0;
        }
        Rig rn;
        if (init(rn, MachineType::ZXN_ISSUE2)) {
            Emulator& e = rn.emu;
            build_poller(rn, kReadNrB0Up, true);
            warm(e);
            jnext::dbg::Debugger dbg(e);
            jnext::dbg::ClientInfo ci;
            ci.name = "input_integration_test";
            ci.kind = jnext::dbg::ClientKind::Test;
            const jnext::dbg::ClientId tc = dbg.attach(ci).value;
            dbg.pump(jnext::dbg::PumpBudget{});
            bool all_raw = true;
            jnext::dbg::Subscription sub;
            sub.kind = jnext::dbg::EventKind::Port;
            sub.access = jnext::dbg::Access::Read;
            sub.filter.port_mask = 0xFFFF;
            sub.filter.port_value = 0x253B;
            sub.action = jnext::dbg::Action::Continue;
            sub.handler = [&](const jnext::dbg::Event& ev, jnext::dbg::Debugger& d) {
                const uint64_t off = e.video_timing().frame_int_master_cycle_offset() + 4;
                if ((ev.cycle - e.current_frame_cycle()) < off) {   // before the interrupt
                    ++mid_reads;
                    if (!(d.input_state().ext_keys & 0x08) || (ev.value & 0x08)) all_raw = false;
                }
                return jnext::dbg::Action::Continue;
            };
            dbg.subscribe(tc, sub);
            e.keyboard().set_extended_key(static_cast<int>(Keyboard::ExtKey::UP), true);
            e.run_frame();
            dbg.pump(jnext::dbg::PumpBudget{});
            mid_ok = all_raw && mid_reads >= 2;
        }
        check("HIC-11", "outside run_frame the port, the raw accessors and NR 0xB0 see a key at once; inside a frame before the interrupt input_state() shows it while the guest does not",
              r.ok && rn.ok && port_sees && dbg_sees && mid_ok,
              detail("port=%d dbg=%d", port_sees, dbg_sees) + detail(" mid=%d reads=%d", mid_ok, mid_reads));
    }

    // HIC-12 - a ROW 0 key PRESSED between frames (Z, read on $FEFE). Row 0 is
    // read through its own shift-hysteresis path, so it is pinned separately
    // from the SPACE row of HIC-01/02 (HIC-10 only releases Caps Shift).
    {
        Rig r;
        Obs o;
        if (init(r, MachineType::ZX128K)) {
            build_poller(r, kReadZ, true);
            warm(r.emu);
            o = host_press_then_frame(r.emu, [](Emulator& e) {
                e.keyboard().set_key(SDL_SCANCODE_Z, true); });
        }
        check("HIC-12", "128K: Z (row 0, port $FEFE) pressed between frames is seen by the main loop only after the ISR of N+1",
              r.ok && fuse_order(o), obs_str(o));
    }

    // HIC-13 - an extended key through the port 0xFE FOLD (UP = CS+7 on the
    // 48K matrix; row 4 col 3 is bit 3 of $EFFE). The host's cursor keys,
    // Backspace, Esc and Tab all reach the guest this way.
    {
        Rig r;
        Obs o;
        if (init(r, MachineType::ZXN_ISSUE2)) {
            build_poller(r, kReadUpFold, true);
            warm(r.emu);
            o = host_press_then_frame(r.emu, [](Emulator& e) {
                e.keyboard().set_extended_key(static_cast<int>(Keyboard::ExtKey::UP), true); });
        }
        check("HIC-13", "Next: an extended key (UP) folded into port $EFFE (membrane.vhd:238) is seen only after the ISR of N+1",
              r.ok && fuse_order(o), obs_str(o));
    }

    // HIC-14 - an extended key HELD across frames and RELEASED between two: it
    // still reads down before N+1's interrupt, through NR 0xB0 and through the
    // fold; the ISR reads it up.
    {
        Obs o_nr, o_fold;
        bool ok_nr = false, ok_fold = false;
        for (int variant = 0; variant < 2; ++variant) {
            Rig r;
            if (!init(r, MachineType::ZXN_ISSUE2)) continue;
            // The key is down before the guest starts (the polling loop sights
            // the RELEASE), and has been latched down by a few frames.
            r.emu.keyboard().set_extended_key(static_cast<int>(Keyboard::ExtKey::UP), true);
            warm(r.emu, 3);
            build_poller(r, variant == 0 ? kReadNrB0UpReleased : kReadUpFoldReleased, true);
            warm(r.emu);
            const Obs o = host_press_then_frame(r.emu, [](Emulator& e) {
                e.keyboard().set_extended_key(static_cast<int>(Keyboard::ExtKey::UP), false); });
            (variant == 0 ? o_nr : o_fold) = o;
            (variant == 0 ? ok_nr : ok_fold) = fuse_order(o);
        }
        check("HIC-14", "Next: an extended key released between frames still reads down before N+1's interrupt, through NR 0xB0 and through the port 0xFE fold",
              ok_nr && ok_fold, obs_str(o_nr) + " | " + obs_str(o_fold));
    }

    // HIC-15 - the Symbol Shift mirror of HIC-10: down to the guest through
    // N+1's interrupt, still down for the first scan after it (membrane.vhd:178),
    // up a frame later. Read on $7FFE bit 1.
    {
        Rig r;
        uint8_t before = 0xEE, after_first = 0xEE, after_later = 0xEE;
        if (init(r, MachineType::ZX128K)) {
            Emulator& e = r.emu;
            build_poller(r, kReadSym, true);
            e.keyboard().set_key(SDL_SCANCODE_RCTRL, true);
            warm(e);
            e.keyboard().set_key(SDL_SCANCODE_RCTRL, false);
            e.run_frame();
            before = pk(e, ISR_PREV);
            after_first = pk(e, ISR_READ);
            e.run_frame();
            after_later = pk(e, ISR_READ);
        }
        check("HIC-15", "Symbol Shift: down to the guest until frame N+1's interrupt, still down for the first scan after it (membrane.vhd:178 hold), released after",
              r.ok && before != 0 && after_first != 0 && after_later == 0,
              detail("prev=%d first=%d", before, after_first) + detail(" later=%d", after_later));
    }

    // HIC-16 - the NR 0xB1 mirror of HIC-07 (DELETE = bit 7).
    {
        Rig r;
        Obs o;
        if (init(r, MachineType::ZXN_ISSUE2)) {
            build_poller(r, kReadNrB1Delete, true);
            warm(r.emu);
            o = host_press_then_frame(r.emu, [](Emulator& e) {
                e.keyboard().set_extended_key(static_cast<int>(Keyboard::ExtKey::DELETE), true); });
        }
        check("HIC-16", "Next: NR 0xB1 shows an extended key (DELETE) to the main loop only after the ISR of N+1 (zxnext.vhd:6212)",
              r.ok && fuse_order(o), obs_str(o));
    }

    // HIC-17 - a snapshot load wipes the guest's copy as well as the matrix:
    // a key held across frames, a .jns saved there (its copy shows the key) and
    // loaded through emulator_apply_load, then the guest program restarted:
    // before the next interrupt it must see every key released.
    {
        Rig r;
        bool loaded = false;
        uint8_t done = 0xEE;
        if (init(r, MachineType::ZX128K)) {
            Emulator& e = r.emu;
            build_poller(r, kReadSpace, true);
            warm(e);
            press_space(e);
            e.run_frame();
            e.run_frame();
            const std::string jns = (std::filesystem::temp_directory_path() /
                ("jnext_gh450_" + std::to_string(::getpid()) + ".jns")).string();
            loaded = e.save_jns_file(jns) && emulator_apply_load(e, jns, false);
            std::filesystem::remove(jns);
            build_poller(r, kReadSpace, true);
            e.run_frame();
            done = pk(e, DONE);
        }
        check("HIC-17", "a .jns load (emulator_apply_load) leaves the guest seeing every key released before the next interrupt",
              r.ok && loaded && done == 0, detail("loaded=%d done=%d", loaded, done));
    }

    // HIC-18 - the same through a soft reset (Keyboard::reset()).
    {
        Rig r;
        uint8_t done = 0xEE;
        if (init(r, MachineType::ZX128K)) {
            Emulator& e = r.emu;
            build_poller(r, kReadSpace, true);
            warm(e);
            press_space(e);
            e.run_frame();
            e.run_frame();
            e.soft_reset();
            build_poller(r, kReadSpace, true);
            e.run_frame();
            done = pk(e, DONE);
        }
        check("HIC-18", "a soft reset leaves the guest seeing every key released before the next interrupt",
              r.ok && done == 0, detail("done=%d", done));
    }

    // HIC-19 - the EXACT edge. With DI a straight-line program does ONE read of
    // $7FFE after a delay built from NOPs (4 T), LD A,n (7), LD A,I (9) and INC HL
    // (6), which together put that read's first T-state at every T around the
    // interrupt position. Its start cycle comes back with the debugger's
    // port-read event. Contract: a read whose instruction STARTS at or after
    // offset+4 master cycles sees the key, every earlier one does not. The row
    // also demands a read that starts within 8 master cycles before the edge and
    // one within 8 at or after it, so the sweep cannot pass without being
    // sensitive to a one-T shift of the commit.
    {
        Rig r;
        int bad = 0, variants = 0, just_before = 0, just_after = 0;
        if (init(r, MachineType::ZX128K)) {
            Emulator& e = r.emu;
            jnext::dbg::Debugger dbg(e);
            jnext::dbg::ClientInfo ci;
            ci.name = "input_integration_test";
            ci.kind = jnext::dbg::ClientKind::Test;
            const jnext::dbg::ClientId tc = dbg.attach(ci).value;
            dbg.pump(jnext::dbg::PumpBudget{});
            std::vector<std::pair<int64_t, uint8_t>> reads;
            jnext::dbg::Subscription sub;
            sub.kind = jnext::dbg::EventKind::Port;
            sub.access = jnext::dbg::Access::Read;
            sub.filter.port_mask = 0xFFFF;
            sub.filter.port_value = 0x7FFE;
            sub.action = jnext::dbg::Action::Continue;
            sub.handler = [&](const jnext::dbg::Event& ev, jnext::dbg::Debugger&) {
                reads.emplace_back(static_cast<int64_t>(ev.cycle - e.current_frame_cycle()), ev.value);
                return jnext::dbg::Action::Continue;
            };
            dbg.subscribe(tc, sub);
            const int64_t off = static_cast<int64_t>(e.video_timing().frame_int_master_cycle_offset() + 4);
            const std::vector<std::vector<uint8_t>> extras = {
                {}, {0x3E, 0x00}, {0xED, 0x57}, {0x23} };
            warm(e, 2);
            for (int a = 50; a <= 75; ++a) {
                for (const auto& x : extras) {
                    e.keyboard().set_key(SDL_SCANCODE_SPACE, false);
                    warm(e, 2);                 // the release commits at the interrupt too
                    std::vector<uint8_t> prog = {
                        0x31, 0x00, 0x8F,       // LD SP,$8F00
                        0x01, 0xFE, 0x7F,       // LD BC,$7FFE
                        0xF3 };                 // DI
                    prog.insert(prog.end(), static_cast<size_t>(a), 0x00);
                    prog.insert(prog.end(), x.begin(), x.end());
                    prog.insert(prog.end(), { 0xED, 0x78, 0x18, 0xFE });   // IN A,(C) ; JR $
                    put(e, 0x8000, prog);
                    start_at_8000(e);
                    reads.clear();
                    press_space(e);
                    e.run_frame();
                    dbg.pump(jnext::dbg::PumpBudget{});
                    ++variants;
                    if (reads.size() != 1) { ++bad; continue; }
                    const int64_t at = reads[0].first;
                    const bool pressed = !(reads[0].second & 1);
                    if (pressed != (at >= off)) ++bad;
                    if (at >= off - 8 && at < off) ++just_before;
                    if (at >= off && at < off + 8) ++just_after;
                }
            }
        }
        check("HIC-19", "128K, DI: a read whose instruction starts at or after the interrupt position (offset+4) sees the key and every earlier read does not, over a one-T sweep of the read's start",
              r.ok && bad == 0 && just_before >= 1 && just_after >= 1,
              detail("bad=%d variants=%d", bad, variants) + detail(" before=%d after=%d", just_before, just_after));
    }
}

int main() {
    std::printf("Input Subsystem Integration Tests (port 0xFE assembly)\n");
    std::printf("======================================================\n\n");

    Emulator emu;
    if (!build_next_emulator(emu)) {
        std::printf("FATAL: could not construct Emulator\n");
        return 1;
    }
    std::printf("  Emulator constructed (ZXN_ISSUE2)\n\n");

    test_kbd_full_fe(emu);
    std::printf("  Group: KBD-FE  — done\n");

    test_fe_format(emu);
    std::printf("  Group: FE      — done\n");

    test_fe_read(emu);
    std::printf("  Group: FE-READ — done\n");

    test_joy_wire(emu);
    std::printf("  Group: JOY-WIRE — done\n");

    test_hotkey(emu);
    std::printf("  Group: HOTKEY  — done\n");

    test_gh233_phantom_typist_reset(emu);
    std::printf("  Group: GH233-PHANTOM-RESET — done\n");

    test_gh265_tape_sample();
    std::printf("  Group: GH265-TAPE — done\n");

    test_gh386_rom_keys();
    std::printf("  Group: ROMKB   - done\n");

    test_gh450_hic();
    std::printf("  Group: HIC     - done\n");

    test_gamepad_host_real_device();
    std::printf("  Group: GPH     — done\n");

    test_gh311_gamepad_host();
    std::printf("  Group: GPA     — done\n");

    test_gh626_gamepad_diag();
    std::printf("  Group: GPD     — done\n");

    std::printf("\n======================================================\n");
    std::printf("Total: %4d  Passed: %4d  Failed: %4d  Skipped: %4zu\n",
                g_total + (int)g_skipped.size(), g_pass, g_fail, g_skipped.size());

    // Per-group breakdown.
    std::printf("\nPer-group breakdown (live rows only):\n");
    std::string last;
    int gp = 0, gf = 0;
    for (const auto& r : g_results) {
        if (r.group != last) {
            if (!last.empty())
                std::printf("  %-10s %d/%d\n", last.c_str(), gp, gp + gf);
            last = r.group;
            gp   = gf = 0;
        }
        if (r.passed) ++gp; else ++gf;
    }
    if (!last.empty())
        std::printf("  %-10s %d/%d\n", last.c_str(), gp, gp + gf);

    if (!g_skipped.empty()) {
        std::printf("\nSkipped plan rows:\n");
        for (const auto& s : g_skipped) {
            std::printf("  %-10s %s\n", s.id.c_str(), s.reason.c_str());
        }
        std::printf("  (%zu skipped)\n", g_skipped.size());
    }

    return g_fail > 0 ? 1 : 0;
}
