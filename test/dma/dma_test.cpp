// DMA Subsystem Compliance Test Runner (Phase 2 per-row rewrite)
//
// Expected values are read from the ZXN FPGA VHDL sources at
//   cores/zxnext/src/device/dma.vhd
// and cross-checked with the relevant wiring in zxnext.vhd.  The C++
// implementation is never used as an oracle.
//
// One section per plan row from doc/testing/DMA-TEST-PLAN-DESIGN.md (23
// groups; group 23 = GH #106 28 MHz SRAM read wait during DMA cycles).
// Every live row is either a single check(id, ...) or a skip(id, ...)
// with a one-line reason.
//
// Run: ./build/test/dma_test

#include "peripheral/dma.h"

// Group 23 (GH #106) drives the production wiring through a full Emulator.
#include "core/emulator.h"
#include "core/emulator_config.h"
#include "core/saveable.h"
#include "memory/contention.h"
#include "memory/mmu.h"

// Group 25 (GH #283) drives the RZX hooks and the debugger backend.
#include "debug/debugger.h"
#include "input/keyboard.h"
#include "port/port_dispatch.h"
#include "debug/debug_state.h"
#include "debug/event_table.h"
#include "save/state_desc_defaults.h"
#include "save/state_desc_bin.h"
#include "core/saveable.h"

#include <array>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <unistd.h>
#include <functional>
#include <memory>
#include <string>
#include <vector>
#include "../row_id.h"

namespace {

// ── Test infrastructure ───────────────────────────────────────────────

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

std::string fmt(const char* fmt_str, ...) {
    char buf[512];
    va_list ap;
    va_start(ap, fmt_str);
    std::vsnprintf(buf, sizeof(buf), fmt_str, ap);
    va_end(ap);
    return std::string(buf);
}

// ── Mock memory and I/O ──────────────────────────────────────────────

std::array<uint8_t, 65536> g_mem;
std::array<uint8_t, 65536> g_io;

void clear_mem() { g_mem.fill(0); }
void clear_io()  { g_io.fill(0);  }

void attach_callbacks(Dma& dma) {
    dma.read_memory  = [](uint16_t a) -> uint8_t { return g_mem[a]; };
    dma.write_memory = [](uint16_t a, uint8_t v) { g_mem[a] = v; };
    dma.read_io      = [](uint16_t p) -> uint8_t { return g_io[p]; };
    dma.write_io     = [](uint16_t p, uint8_t v) { g_io[p] = v; };
}

void fresh(Dma& dma) {
    dma.reset();
    clear_mem();
    clear_io();
    attach_callbacks(dma);
}

// ── DMA port write helpers (VHDL zxnext.vhd port decode: 0x6B = ZXN,
//    0x0B = Z80-DMA-compat; dma_mode_i latched per access) ─────────────

void zxn(Dma& dma, uint8_t v) { dma.write(v, false); }
void z80(Dma& dma, uint8_t v) { dma.write(v, true);  }

// Run DMA to completion.
int run_to_idle(Dma& dma, int cap = 65536) {
    int total = 0;
    while (dma.state() == Dma::State::TRANSFERRING && total < cap) {
        int n = dma.execute_burst(cap - total);
        if (n == 0) break;
        total += n;
    }
    return total;
}

// Program a standard A->B mem/inc + mem/inc transfer via the register
// protocol, matching the VHDL decode order (R0, R1, R2, R4, LOAD, ENABLE).
// - R0 base 0x7D = 0b0111_1101:
//     bit0=1 (R0 discriminator), bit2=1 (A->B),
//     bit3..bit6=1 (portA LO/HI + len LO/HI sub-bytes follow).
//     VHDL decode: dma.vhd:518-538 (dir + sub-byte gating).
// - R1 base 0x14 = 0b0001_0100:
//     bits[2:0]=100 (R1 id, dma.vhd:542 select),
//     bit3=0 (mem), bits[5:4]=01 (inc), bit6=0 (no timing follow).
// - R2 base 0x10 = 0b0001_0000:
//     bits[2:0]=000 (R2 id, dma.vhd:559 select),
//     bit3=0 (mem), bits[5:4]=01 (inc), bit6=0 (no timing follow).
// - R4 base 0xAD = 0b1010_1101:
//     bit7=1, bits[1:0]=01 (R4 id, dma.vhd:601 select),
//     bits[6:5]=01 (continuous mode), bit2=1 (portB LO), bit3=1 (portB HI).
void program_mem_to_mem_AB(Dma& dma, uint16_t src, uint16_t dst, uint16_t len,
                           bool z80_mode = false) {
    auto wr = z80_mode ? z80 : zxn;
    wr(dma, 0x7D);
    wr(dma, src & 0xFF);
    wr(dma, (src >> 8) & 0xFF);
    wr(dma, len & 0xFF);
    wr(dma, (len >> 8) & 0xFF);
    wr(dma, 0x14);
    wr(dma, 0x10);
    wr(dma, 0xAD);
    wr(dma, dst & 0xFF);
    wr(dma, (dst >> 8) & 0xFF);
    wr(dma, 0xCF);  // LOAD (dma.vhd:654-668)
    wr(dma, 0x87);  // ENABLE (dma.vhd:725)
}

// Program an A->B mem/inc -> mem/inc BURST transfer with a port-B prescaler,
// then LOAD + ENABLE. GH #300 rows.
// - R2 base 0x50 = mem, inc, bit6=1 (timing byte follows, dma.vhd:554-569);
//   timing byte 0x21 = cycle "01" + bit5 (prescaler follows, :789-796);
//   then the prescaler byte (R2_portB_preescaler_s, :798-799).
// - R4 base 0xCD: bits[6:5]=10 (burst), portB LO/HI follow (dma.vhd:596-614).
// - R5 0xA2 (auto-restart, dma.vhd:616-627) when `restart`.
void program_burst_prescaled(Dma& dma, uint16_t src, uint16_t dst, uint16_t len,
                             uint8_t prescaler, bool restart) {
    if (restart) zxn(dma, 0xA2);
    zxn(dma, 0x7D);
    zxn(dma, src & 0xFF); zxn(dma, (src >> 8) & 0xFF);
    zxn(dma, len & 0xFF); zxn(dma, (len >> 8) & 0xFF);
    zxn(dma, 0x14);
    zxn(dma, 0x50); zxn(dma, 0x21); zxn(dma, prescaler);
    zxn(dma, 0xCD);
    zxn(dma, dst & 0xFF); zxn(dma, (dst >> 8) & 0xFF);
    zxn(dma, 0xCF); zxn(dma, 0x87);
}

// Read the status byte: R6 0xBF selects it (dma.vhd:687-688), the next read
// of port 0x6B returns it (:900-902).
uint8_t read_status(Dma& dma) {
    zxn(dma, 0xBF);
    return dma.read(false);
}

// Rows 1.3/1.4 (GH #300) need the production port handlers: a real 48K
// Emulator (the DMA port decode has no machine-type term, zxnext.vhd:2405,
// 2440, 2643).
bool g1_build_48k(Emulator& emu) {
    EmulatorConfig cfg;
    cfg.type = MachineType::ZX48K;
    cfg.rewind_buffer_frames = 0;
    // GH #325: the 48K personality starts with port 0x6B off (NR 0x82 = 0xC0);
    // the decode has no machine-type term, the personality's enable gates it.
    if (!emu.init(cfg)) return false;
    emu.nextreg().write(0x82, static_cast<uint8_t>(emu.nextreg().cached(0x82) | 0x20));
    return true;
}

// Program, through I/O port `port` (0x6B or 0x0B) as a guest's OUT would, an
// auto-restarting A->B mem/inc -> mem/inc continuous block of `len` bytes,
// then LOAD + ENABLE. R5 0xA2 = auto-restart (dma.vhd:616-627); the rest as
// program_mem_to_mem_AB. Source bytes 0x51.. are written first.
void g1_program_restart(Emulator& emu, uint16_t port, uint16_t src, uint16_t dst,
                        uint16_t len) {
    for (int i = 0; i <= len; ++i)
        emu.mmu().write(static_cast<uint16_t>(src + i), static_cast<uint8_t>(0x51 + i));
    const uint8_t prog[] = {
        0xA2,                                            // R5 auto-restart
        0x7D, static_cast<uint8_t>(src & 0xFF), static_cast<uint8_t>(src >> 8),
              static_cast<uint8_t>(len & 0xFF), static_cast<uint8_t>(len >> 8),
        0x14, 0x10,                                      // R1, R2: memory, inc
        0xAD, static_cast<uint8_t>(dst & 0xFF), static_cast<uint8_t>(dst >> 8),
        0xCF, 0x87,                                      // LOAD, ENABLE
    };
    for (uint8_t b : prog) emu.port().out(port, b);
}

// Defined with group 23: NR 0x07 write + bus-idle commit.
void g23_set_speed(Emulator& emu, uint8_t speed);
// Defined with group 23: program the production Dma and run one step. ta/tb
// = WR1/WR2 timing byte (-1: none, the reset "01").
int g23_run_dma_step(Emulator& emu, uint16_t src, uint16_t dst, uint16_t len,
                     int ta = 0x02, int tb = 0x02);

// Group 21: program a bare Dma, mem inc -> mem inc, continuous, ENABLEd.
// A = 0x8000, B = 0x9000. ta/tb = WR1/WR2 timing byte (-1: none, the reset
// "01"); ab false = B->A (R0 0x79).
void g21_program(Dma& dma, int ta, int tb, bool ab = true, uint16_t len = 8,
                 bool z80_mode = false) {
    auto wr = z80_mode ? z80 : zxn;
    wr(dma, ab ? 0x7D : 0x79);
    wr(dma, 0x00); wr(dma, 0x80);
    wr(dma, len & 0xFF); wr(dma, (len >> 8) & 0xFF);
    if (ta < 0) wr(dma, 0x14); else { wr(dma, 0x54); wr(dma, static_cast<uint8_t>(ta)); }
    if (tb < 0) wr(dma, 0x10); else { wr(dma, 0x50); wr(dma, static_cast<uint8_t>(tb)); }
    wr(dma, 0xAD);
    wr(dma, 0x00); wr(dma, 0x90);
    wr(dma, 0xCF);
    wr(dma, 0x87);
}

// Group 21: the saved state with the same program but port A timing `ta`
// (LOAD only, no ENABLE), for the hostile-restore row.
std::vector<uint8_t> g21_saved(Dma& dma, int ta, int tb) {
    fresh(dma);
    zxn(dma, 0x7D);
    zxn(dma, 0x00); zxn(dma, 0x80); zxn(dma, 0x08); zxn(dma, 0x00);
    zxn(dma, 0x54); zxn(dma, static_cast<uint8_t>(ta));
    zxn(dma, 0x50); zxn(dma, static_cast<uint8_t>(tb));
    zxn(dma, 0xAD); zxn(dma, 0x00); zxn(dma, 0x90);
    zxn(dma, 0xCF);
    std::vector<uint8_t> buf(4096, 0);
    StateWriter w(buf.data(), buf.size());
    dma.save_state(w);
    buf.resize(w.position());
    return buf;
}

// ══════════════════════════════════════════════════════════════════════
// Group 1 — Port decoding and mode selection
// VHDL: zxnext.vhd port decode sets dma_mode <= port_0b_lsb per access.
// Observed by the Z80-vs-ZXN counter reset value at LOAD
// (dma.vhd:664-668, :673-676, :482-486).
// ══════════════════════════════════════════════════════════════════════

void group1_port_decode() {
    set_group("G1 Port Decode");
    Dma dma;

    // 1.1 Write to port 0x6B -> ZXN mode (counter=0 at LOAD).
    {
        fresh(dma);
        zxn(dma, 0x05);  // R0 dir A->B, no sub-bytes (bit0=1, bit2=1)
        zxn(dma, 0xCF);  // LOAD
        check("1.1", "Write 0x6B latches ZXN mode: counter=0 on LOAD",
              dma.counter() == 0,
              fmt("counter=0x%04X  VHDL dma.vhd:664-665", dma.counter()));
    }

    // 1.2 Write to port 0x0B -> Z80 mode (counter=0xFFFF at LOAD).
    {
        fresh(dma);
        z80(dma, 0x05);
        z80(dma, 0xCF);
        check("1.2", "Write 0x0B latches Z80 mode: counter=0xFFFF on LOAD",
              dma.counter() == 0xFFFF,
              fmt("counter=0x%04X  VHDL dma.vhd:666-667", dma.counter()));
    }

    // 1.3 A READ of port 0x6B latches ZXN mode (GH #300). zxnext.vhd:1816-1817
    // updates dma_mode on `port_dma_rd = '1' or port_dma_wr = '1'`; its
    // consumer here is FINISH_DMA's auto-restart counter reload
    // (dma.vhd:482-483). Driven through a real Emulator's port handlers, so
    // the row sees which mode each port's read passes: programmed through
    // 0x0B (Z80: LOAD counter = -1, so a 2-byte block moves 3, :426), then
    // one IN from 0x6B — the reload at the end of the block must be ZXN's 0.
    {
        Emulator emu;
        if (!g1_build_48k(emu)) {
            check("1.3", "Emulator::init failed (48K)", false, "init returned false");
        } else {
            g1_program_restart(emu, 0x000B, 0x8000, 0x9000, 2);
            (void)emu.port().in(0x006B);
            int n = emu.dma().execute_burst(3);
            check("1.3", "IN from 0x6B latches ZXN: auto-restart reloads counter 0",
                  n == 3 && emu.dma().counter() == 0x0000,
                  fmt("n=%d counter=0x%04X  VHDL zxnext.vhd:1816-1817, dma.vhd:482-483",
                      n, emu.dma().counter()));
        }
    }

    // 1.4 The mirror: a READ of port 0x0B latches Z80 mode, so a block
    // programmed through 0x6B reloads the counter to -1 on auto-restart
    // (dma.vhd:484-485).
    {
        Emulator emu;
        if (!g1_build_48k(emu)) {
            check("1.4", "Emulator::init failed (48K)", false, "init returned false");
        } else {
            g1_program_restart(emu, 0x006B, 0x8000, 0x9000, 2);
            (void)emu.port().in(0x000B);
            int n = emu.dma().execute_burst(2);
            check("1.4", "IN from 0x0B latches Z80: auto-restart reloads counter 0xFFFF",
                  n == 2 && emu.dma().counter() == 0xFFFF,
                  fmt("n=%d counter=0x%04X  VHDL zxnext.vhd:1816-1817, dma.vhd:484-485",
                      n, emu.dma().counter()));
        }
    }

    // 1.5 — RETIRED 2026-09-24 (GH #201).  The reset value of dma_mode is
    // UNREACHABLE, which is a stronger reason than the "redundant with
    // 1.1/1.2" note that stood here.  zxnext.vhd:1816-1817 re-latches
    // dma_mode on every port access, and its only consumers are
    // dma_mode_i at dma.vhd:482 (FINISH_DMA auto-restart reload) and
    // :664/:673 (R6 LOAD / CONTINUE counter init).  Every one of those is
    // reached only after the guest has programmed the DMA through port
    // 0x0B or 0x6B -- and that programming write is itself an access that
    // latches the mode.  There is no window in which the reset default is
    // the value a consumer sees.  jnext carries the mode as a per-access
    // parameter (Dma::write(val, z80_compat)), the same semantics with no
    // separate reset state to observe.  1.1/1.2 and 1.6 cover the
    // reachable behaviour.

    // 1.6 Mode switches per access: alternate ZXN and Z80 LOADs.
    {
        fresh(dma);
        zxn(dma, 0x05); zxn(dma, 0xCF);
        bool zxn_ok = (dma.counter() == 0);
        z80(dma, 0xCF);  // Z80 LOAD re-latches mode, counter -> 0xFFFF
        bool z80_ok = (dma.counter() == 0xFFFF);
        check("1.6", "Mode re-latched on each port access",
              zxn_ok && z80_ok,
              fmt("zxn_load=%d z80_load=%d  VHDL dma.vhd:664-668",
                  (int)zxn_ok, (int)z80_ok));
    }
}

// ══════════════════════════════════════════════════════════════════════
// Group 2 — R0 (direction, port A address, block length)
// VHDL dma.vhd:518-538 (R0 decode + sub-byte gating), :739-772 (sub-bytes).
// R0 base byte: bit7=0, (bit0=1 OR bit1=1) discriminator; bit2=dir (1=A->B);
// bits[6:3]=follow-up mask (addrLO, addrHI, lenLO, lenHI).
// ══════════════════════════════════════════════════════════════════════

void group2_r0() {
    set_group("G2 R0 programming");
    Dma dma;

    // 2.1 Direction A->B: after LOAD, src=portA, dst=portB.
    // VHDL dma.vhd:656-658 (cmd_load AtoB).
    {
        fresh(dma);
        zxn(dma, 0x7D);
        zxn(dma, 0x00); zxn(dma, 0x10);  // portA = 0x1000
        zxn(dma, 0x04); zxn(dma, 0x00);
        zxn(dma, 0xAD);
        zxn(dma, 0x00); zxn(dma, 0x20);  // portB = 0x2000
        zxn(dma, 0xCF);
        check("2.1", "R0 bit2=1 dir A->B: src=portA, dst=portB",
              dma.src_addr() == 0x1000 && dma.dst_addr() == 0x2000,
              fmt("src=0x%04X dst=0x%04X  VHDL dma.vhd:656-658",
                  dma.src_addr(), dma.dst_addr()));
    }

    // 2.2 Direction B->A: R0 bit2=0 -> src=portB, dst=portA.
    // VHDL dma.vhd:659-662.
    {
        fresh(dma);
        zxn(dma, 0x79);                  // bit2=0
        zxn(dma, 0x00); zxn(dma, 0x10);
        zxn(dma, 0x04); zxn(dma, 0x00);
        zxn(dma, 0xAD);
        zxn(dma, 0x00); zxn(dma, 0x20);
        zxn(dma, 0xCF);
        check("2.2", "R0 bit2=0 dir B->A: src=portB, dst=portA",
              dma.src_addr() == 0x2000 && dma.dst_addr() == 0x1000,
              fmt("src=0x%04X dst=0x%04X  VHDL dma.vhd:659-662",
                  dma.src_addr(), dma.dst_addr()));
    }

    // 2.3 Port A start address low byte alone (R0 bit3=1 only).
    // VHDL dma.vhd:739 R0_start_addr_port_A_s(7 downto 0).
    {
        fresh(dma);
        zxn(dma, 0x0D);      // bit0=1, bit2=1, bit3=1
        zxn(dma, 0xAB);
        zxn(dma, 0xCF);
        check("2.3", "R0 addr LO sub-byte only",
              (dma.src_addr() & 0x00FF) == 0xAB,
              fmt("src=0x%04X  VHDL dma.vhd:739", dma.src_addr()));
    }

    // 2.4 Port A start address high byte (bit3+bit4).
    // VHDL dma.vhd:752 R0_start_addr_port_A_s(15 downto 8).
    {
        fresh(dma);
        zxn(dma, 0x1D);      // bit3=1, bit4=1
        zxn(dma, 0x34);
        zxn(dma, 0x12);
        zxn(dma, 0xCF);
        check("2.4", "R0 addr HI sub-byte",
              dma.src_addr() == 0x1234,
              fmt("src=0x%04X  VHDL dma.vhd:752", dma.src_addr()));
    }

    // 2.5 Full 16-bit port A address (same base 0x7D as 2.1; the all-bytes
    // path exercises addr LO + HI in one write sequence).
    // VHDL dma.vhd:739 + :752.
    {
        fresh(dma);
        zxn(dma, 0x7D);
        zxn(dma, 0x78); zxn(dma, 0x56);
        zxn(dma, 0x01); zxn(dma, 0x00);
        zxn(dma, 0xCF);
        check("2.5", "R0 full 16-bit port A address",
              dma.src_addr() == 0x5678,
              fmt("src=0x%04X  VHDL dma.vhd:739,752", dma.src_addr()));
    }

    // 2.6 Block length low byte (bit5=1).
    // VHDL dma.vhd:763 R0_block_len_s(7 downto 0).
    {
        fresh(dma);
        zxn(dma, 0x25);
        zxn(dma, 0x10);
        zxn(dma, 0xCF);
        check("2.6", "R0 block length LO sub-byte",
              (dma.block_length() & 0x00FF) == 0x10,
              fmt("block_len=%u  VHDL dma.vhd:763", dma.block_length()));
    }

    // 2.7 Block length high byte (bit5+bit6).
    // VHDL dma.vhd:772 R0_block_len_s(15 downto 8).
    {
        fresh(dma);
        zxn(dma, 0x65);
        zxn(dma, 0x00);
        zxn(dma, 0x01);
        zxn(dma, 0xCF);
        check("2.7", "R0 block length HI sub-byte",
              dma.block_length() == 0x0100,
              fmt("block_len=0x%04X  VHDL dma.vhd:772", dma.block_length()));
    }

    // 2.8 Selective programming: write full R0, then re-write only addr LO;
    // addr HI and block length must be preserved (VHDL parses only the
    // sub-bytes selected by the current base byte — dma.vhd:518-538).
    {
        fresh(dma);
        zxn(dma, 0x7D);
        zxn(dma, 0xEF); zxn(dma, 0xBE);
        zxn(dma, 0x20); zxn(dma, 0x00);
        zxn(dma, 0x0D);
        zxn(dma, 0x42);
        zxn(dma, 0xCF);
        check("2.8", "R0 selective re-program: only addr LO updated",
              dma.src_addr() == 0xBE42 && dma.block_length() == 0x0020,
              fmt("src=0x%04X len=0x%04X  VHDL dma.vhd:518-538",
                  dma.src_addr(), dma.block_length()));
    }
}

// ══════════════════════════════════════════════════════════════════════
// Group 3 — R1 (port A configuration)
// VHDL dma.vhd:542-545 (R1_portAisIO_s, R1_portA_addrMode_s), :776 (timing).
// R1 base: bits[2:0]=100, bit3=isIO, bits[5:4]=addrMode, bit6=timing follow.
// Observability: port_a_is_io not exposed; verified by transfer side-effect.
// addr mode exposed through src_addr_mode() (when dir A->B).
// timing byte not observable (no cycle counter).
// ══════════════════════════════════════════════════════════════════════

void group3_r1() {
    set_group("G3 R1 Port A");
    Dma dma;

    // 3.1 Port A is memory (default after R1 write with bit3=0).
    // Verified by A->B transfer reading from g_mem (not g_io).
    // VHDL dma.vhd:542 R1_portAisIO_s = cpu_d_i(3).
    {
        fresh(dma);
        g_mem[0x8000] = 0x55;
        g_io[0x8000]  = 0xAA;
        program_mem_to_mem_AB(dma, 0x8000, 0x9000, 1);
        run_to_idle(dma);
        check("3.1", "R1 bit3=0: portA reads memory",
              g_mem[0x9000] == 0x55,
              fmt("mem[0x9000]=0x%02X  VHDL dma.vhd:542", g_mem[0x9000]));
    }

    // 3.2 Port A is I/O: 0x1C = 0b0001_1100 (bit3=1 IO, bits[5:4]=01 inc).
    // Source should come from g_io on an A->B transfer.
    {
        fresh(dma);
        g_io[0x0030] = 0x5A;
        zxn(dma, 0x7D);
        zxn(dma, 0x30); zxn(dma, 0x00);
        zxn(dma, 0x01); zxn(dma, 0x00);
        zxn(dma, 0x1C);                  // R1 bit3=1 IO
        zxn(dma, 0x10);
        zxn(dma, 0xAD);
        zxn(dma, 0x00); zxn(dma, 0x90);
        zxn(dma, 0xCF); zxn(dma, 0x87);
        run_to_idle(dma);
        check("3.2", "R1 bit3=1: portA reads I/O",
              g_mem[0x9000] == 0x5A,
              fmt("mem[0x9000]=0x%02X  VHDL dma.vhd:542", g_mem[0x9000]));
    }

    // 3.3 Port A addr increment (bits[5:4]=01).  R1 base 0x14.
    // VHDL dma.vhd:543 R1_portA_addrMode_s = cpu_d_i(5 downto 4).
    {
        fresh(dma);
        zxn(dma, 0x14);
        check("3.3", "R1 addr mode 01 = increment",
              dma.src_addr_mode() == Dma::AddrMode::INCREMENT,
              fmt("mode=%d  VHDL dma.vhd:543", (int)dma.src_addr_mode()));
    }

    // 3.4 Port A addr decrement (bits[5:4]=00).  R1 base 0x04.
    {
        fresh(dma);
        zxn(dma, 0x04);
        check("3.4", "R1 addr mode 00 = decrement",
              dma.src_addr_mode() == Dma::AddrMode::DECREMENT,
              fmt("mode=%d  VHDL dma.vhd:543", (int)dma.src_addr_mode()));
    }

    // 3.5 Port A addr fixed (bits[5:4]=10 or 11).  R1 base 0x24.
    {
        fresh(dma);
        zxn(dma, 0x24);
        check("3.5", "R1 addr mode 10 = fixed",
              dma.src_addr_mode() == Dma::AddrMode::FIXED,
              fmt("mode=%d  VHDL dma.vhd:543", (int)dma.src_addr_mode()));
    }

    // 3.6 R1 timing byte programmable via R1 sub-byte (bit6=1 makes a
    // timing byte follow).  VHDL dma.vhd:776 / :312-317.  Write timing "10"
    // (fastest) via R1 base 0x54 (bit2=1 R1, bit4=0 dec, bit6=1 timing), then
    // the timing sub-byte with bits[1:0]=10.
    {
        fresh(dma);
        zxn(dma, 0x54);                  // R1: addr mode 00, timing follows
        zxn(dma, 0x02);                  // timing sub-byte: 10 (fastest 2-cyc)
        check("3.6", "R1 timing byte stored (00/01/10/11)",
              dma.port_a_timing() == 0x02,
              fmt("port_a_timing=0x%02X  VHDL dma.vhd:776",
                  dma.port_a_timing()));
    }
}

// ══════════════════════════════════════════════════════════════════════
// Group 4 — R2 (port B configuration)
// VHDL dma.vhd:559-561 (R2_portBisIO_s, R2_portB_addrMode_s), :790 (timing),
// :799 (prescaler).  R2 base: bits[2:0]=000, bit3=isIO, bits[5:4]=addrMode,
// bit6=timing follow; within timing byte, bit5=prescaler follow.
// ══════════════════════════════════════════════════════════════════════

void group4_r2() {
    set_group("G4 R2 Port B");
    Dma dma;

    // 4.1 Port B is memory (A->B dest).  Transfer writes memory.
    // VHDL dma.vhd:559.
    {
        fresh(dma);
        g_mem[0x8000] = 0x77;
        program_mem_to_mem_AB(dma, 0x8000, 0x9000, 1);
        run_to_idle(dma);
        check("4.1", "R2 bit3=0: portB writes memory",
              g_mem[0x9000] == 0x77,
              fmt("mem[0x9000]=0x%02X  VHDL dma.vhd:559", g_mem[0x9000]));
    }

    // 4.2 Port B is I/O (bit3=1).  R2 base 0x28 = 0b0010_1000
    // (fixed mode to avoid incrementing the I/O port).
    {
        fresh(dma);
        g_mem[0x8000] = 0xA5;
        zxn(dma, 0x7D);
        zxn(dma, 0x00); zxn(dma, 0x80);
        zxn(dma, 0x01); zxn(dma, 0x00);
        zxn(dma, 0x14);
        zxn(dma, 0x28);                  // R2 bit3=1 IO, fixed
        zxn(dma, 0xAD);
        zxn(dma, 0x55); zxn(dma, 0x00);  // portB = 0x0055
        zxn(dma, 0xCF); zxn(dma, 0x87);
        run_to_idle(dma);
        check("4.2", "R2 bit3=1: portB writes I/O",
              g_io[0x0055] == 0xA5,
              fmt("io[0x55]=0x%02X  VHDL dma.vhd:559", g_io[0x0055]));
    }

    // 4.3 Port B addr increment (bits[5:4]=01).
    // VHDL dma.vhd:560.
    {
        fresh(dma);
        zxn(dma, 0x10);
        check("4.3", "R2 addr mode 01 = increment",
              dma.dst_addr_mode() == Dma::AddrMode::INCREMENT,
              fmt("mode=%d  VHDL dma.vhd:560", (int)dma.dst_addr_mode()));
    }

    // 4.4 Port B addr decrement (bits[5:4]=00).
    {
        fresh(dma);
        zxn(dma, 0x00);
        check("4.4", "R2 addr mode 00 = decrement",
              dma.dst_addr_mode() == Dma::AddrMode::DECREMENT,
              fmt("mode=%d  VHDL dma.vhd:560", (int)dma.dst_addr_mode()));
    }

    // 4.5 Port B addr fixed (bits[5:4]=10).
    {
        fresh(dma);
        zxn(dma, 0x20);
        check("4.5", "R2 addr mode 10 = fixed",
              dma.dst_addr_mode() == Dma::AddrMode::FIXED,
              fmt("mode=%d  VHDL dma.vhd:560", (int)dma.dst_addr_mode()));
    }

    // 4.6 R2 timing byte programmable via R2 sub-byte (bit6=1 makes a
    // timing byte follow).  VHDL dma.vhd:790 / :319-324.  Write timing "10"
    // via R2 base 0x40 (bits[2:0]=000 R2, bit6=1 timing follow), then the
    // timing sub-byte with bits[1:0]=10.
    {
        fresh(dma);
        zxn(dma, 0x40);                  // R2: timing follow
        zxn(dma, 0x02);                  // timing sub-byte: 10
        check("4.6", "R2 timing byte stored (00/01/10/11)",
              dma.port_b_timing() == 0x02,
              fmt("port_b_timing=0x%02X  VHDL dma.vhd:790",
                  dma.port_b_timing()));
    }

    // 4.7 R2 prescaler byte is programmable but only observable through
    // burst-mode wait behaviour (exercised in 12.3).  The setter path itself
    // has no direct accessor — we verify that programming the sequence does
    // not derail later state (sub-byte state machine returns to IDLE and a
    // subsequent transfer still runs).
    // VHDL dma.vhd:799.
    {
        fresh(dma);
        zxn(dma, 0x50);                  // R2 with timing follow (bit6=1)
        zxn(dma, 0x21);                  // timing byte with prescaler follow (bit5=1)
        zxn(dma, 0x0A);                  // prescaler = 0x0A
        // Follow with a successful 1-byte transfer to prove the sequencer
        // is back in IDLE and accepting new base bytes.
        g_mem[0x8000] = 0x3C;
        program_mem_to_mem_AB(dma, 0x8000, 0x9000, 1);
        run_to_idle(dma);
        check("4.7", "R2 prescaler sub-byte consumed; sequencer returns to IDLE",
              g_mem[0x9000] == 0x3C,
              fmt("mem[0x9000]=0x%02X  VHDL dma.vhd:799", g_mem[0x9000]));
    }

    // 4.8 Prescaler = 0 (the reset default): continuous mode must not
    // enter WAITING_CYCLES.  Observable via is_active() staying asserted
    // until the block finishes in one execute_burst() call.
    // VHDL dma.vhd:424 gate `(R2_portB_preescaler_s > 0) AND ...`.
    {
        fresh(dma);
        for (int i = 0; i < 4; ++i) g_mem[0x8000 + i] = static_cast<uint8_t>(i);
        program_mem_to_mem_AB(dma, 0x8000, 0x9000, 4);
        int n = dma.execute_burst(1000);
        check("4.8", "Prescaler=0 default: full block in one burst (no wait)",
              n == 4 && dma.state() == Dma::State::IDLE,
              fmt("n=%d state=%d  VHDL dma.vhd:424",
                  n, (int)dma.state()));
    }
}

// ══════════════════════════════════════════════════════════════════════
// Group 5 — R3 (DMA enable)
// VHDL dma.vhd:576-582.  R3 base: bit7=1, bits[1:0]=00; bit6 triggers
// START_DMA; bit3/bit4 gate mask/match sub-bytes (commented out in VHDL
// but still consumed by the sequencer).
// ══════════════════════════════════════════════════════════════════════

void group5_r3() {
    set_group("G5 R3 Enable");
    Dma dma;

    // 5.1 R3 bit6=1 starts DMA.  Base 0xC0 = 0b1100_0000.
    {
        fresh(dma);
        zxn(dma, 0xC0);
        check("5.1", "R3 bit6=1 -> TRANSFERRING",
              dma.state() == Dma::State::TRANSFERRING,
              fmt("state=%d  VHDL dma.vhd:576-579", (int)dma.state()));
    }

    // 5.2 R3 bit6=0 leaves DMA idle.  Base 0x80.
    {
        fresh(dma);
        zxn(dma, 0x80);
        check("5.2", "R3 bit6=0 -> IDLE",
              dma.state() == Dma::State::IDLE,
              fmt("state=%d  VHDL dma.vhd:576", (int)dma.state()));
    }

    // 5.3 R3 mask byte (bit3=1 follow-up).  Base 0x88.  Observable: after
    // the mask is consumed, another R0 write must still land correctly.
    {
        fresh(dma);
        zxn(dma, 0x88);
        zxn(dma, 0xFF);                  // mask byte
        zxn(dma, 0x0D);                  // R0 addr LO follow-up
        zxn(dma, 0x42);
        zxn(dma, 0xCF);
        check("5.3", "R3 mask sub-byte consumed; subsequent R0 still parsed",
              (dma.src_addr() & 0x00FF) == 0x42,
              fmt("src=0x%04X  VHDL dma.vhd:576-582 (mask commented)",
                  dma.src_addr()));
    }

    // 5.4 R3 match byte (bit3+bit4).  Base 0x98.
    {
        fresh(dma);
        zxn(dma, 0x98);
        zxn(dma, 0xFF);                  // mask
        zxn(dma, 0xAA);                  // match
        zxn(dma, 0x0D);
        zxn(dma, 0x24);
        zxn(dma, 0xCF);
        check("5.4", "R3 match sub-byte consumed; subsequent R0 still parsed",
              (dma.src_addr() & 0x00FF) == 0x24,
              fmt("src=0x%04X  VHDL dma.vhd:576-582 (match commented)",
                  dma.src_addr()));
    }
}

// ══════════════════════════════════════════════════════════════════════
// Group 6 — R4 (transfer mode, port B address)
// VHDL dma.vhd:601-603 (R4_mode_s, R4_start_addr_port_B_s decode),
// :816 (portB LO), :827 (portB HI), :236 (reset default "01" continuous).
// R4 base: bit7=1, bits[1:0]=01, bits[6:5]=mode, bit2=addrLO follow,
// bit3=addrHI follow.
// ══════════════════════════════════════════════════════════════════════

void group6_r4() {
    set_group("G6 R4 Mode/PortB");
    Dma dma;

    // 6.1 Byte mode: R4_mode="00".  Base 0x81.
    {
        fresh(dma);
        zxn(dma, 0x81);
        check("6.1", "R4 mode 00 = byte",
              dma.transfer_mode() == Dma::TransferMode::BYTE,
              fmt("mode=%d  VHDL dma.vhd:601", (int)dma.transfer_mode()));
    }

    // 6.2 Continuous mode: R4_mode="01".  Base 0xA1.
    {
        fresh(dma);
        zxn(dma, 0xA1);
        check("6.2", "R4 mode 01 = continuous",
              dma.transfer_mode() == Dma::TransferMode::CONTINUOUS,
              fmt("mode=%d  VHDL dma.vhd:601", (int)dma.transfer_mode()));
    }

    // 6.3 Burst mode: R4_mode="10".  Base 0xC1.
    {
        fresh(dma);
        zxn(dma, 0xC1);
        check("6.3", "R4 mode 10 = burst",
              dma.transfer_mode() == Dma::TransferMode::BURST,
              fmt("mode=%d  VHDL dma.vhd:601", (int)dma.transfer_mode()));
    }

    // 6.4 Default R4_mode is "01" (continuous) after reset.
    // VHDL dma.vhd:236.
    {
        fresh(dma);
        check("6.4", "Reset default R4 mode = continuous",
              dma.transfer_mode() == Dma::TransferMode::CONTINUOUS,
              fmt("mode=%d  VHDL dma.vhd:236", (int)dma.transfer_mode()));
    }

    // 6.5 Port B start address LO byte (bit2=1 follow-up).  Base 0x85.
    // VHDL dma.vhd:816.
    {
        fresh(dma);
        zxn(dma, 0x7D);                  // establish A->B dir
        zxn(dma, 0x00); zxn(dma, 0x00);
        zxn(dma, 0x01); zxn(dma, 0x00);
        zxn(dma, 0x85);                  // R4 byte w/ portB LO follow
        zxn(dma, 0x34);
        zxn(dma, 0xCF);
        check("6.5", "R4 portB addr LO sub-byte",
              (dma.dst_addr() & 0x00FF) == 0x34,
              fmt("dst=0x%04X  VHDL dma.vhd:816", dma.dst_addr()));
    }

    // 6.6 Port B start address HI byte (bit3=1 follow-up after LO).
    // VHDL dma.vhd:827.
    {
        fresh(dma);
        zxn(dma, 0x7D);
        zxn(dma, 0x00); zxn(dma, 0x00);
        zxn(dma, 0x01); zxn(dma, 0x00);
        zxn(dma, 0x8D);                  // R4 with both portB sub-bytes
        zxn(dma, 0x34);
        zxn(dma, 0x12);
        zxn(dma, 0xCF);
        check("6.6", "R4 portB addr HI sub-byte",
              dma.dst_addr() == 0x1234,
              fmt("dst=0x%04X  VHDL dma.vhd:827", dma.dst_addr()));
    }

    // 6.7 Full 16-bit port B address (same mechanism combined).
    {
        fresh(dma);
        zxn(dma, 0x7D);
        zxn(dma, 0x00); zxn(dma, 0x00);
        zxn(dma, 0x01); zxn(dma, 0x00);
        zxn(dma, 0xAD);
        zxn(dma, 0x78); zxn(dma, 0x56);
        zxn(dma, 0xCF);
        check("6.7", "R4 full 16-bit port B address",
              dma.dst_addr() == 0x5678,
              fmt("dst=0x%04X  VHDL dma.vhd:816,827", dma.dst_addr()));
    }

    // 6.8 Mode "11" has no VHDL branch: dma.vhd:601 assigns cpu_d_i(6:5)
    // straight into R4_mode_s so the TransferMode enum ends up with value 3
    // (outside {BYTE, CONTINUOUS, BURST}).  The plan row describes this as
    // "no special case" — the live observation is simply that the stored
    // 2-bit value is "11".  The public transfer_mode() accessor returns a
    // TransferMode cast, which for value 3 is an out-of-range enum.  Test
    // as (int) raw to document the behaviour.
    {
        fresh(dma);
        zxn(dma, 0xE1);                  // R4 base + mode=11
        int raw = static_cast<int>(dma.transfer_mode());
        check("6.8", "R4 mode 11 stored as raw value 3 (no VHDL special case)",
              raw == 3,
              fmt("mode_raw=%d  VHDL dma.vhd:601", raw));
    }

    // 6.9 R4 base byte with bit 4 set and bits 3:2 clear enters R4_BYTE_2
    // (dma.vhd:603-610), a state only `when others => null` handles
    // (dma.vhd:891): the write decoder swallows every later byte, $C3
    // included, until reset_i (dma.vhd:211-229). The zxnDMA guide documents
    // the same lock (zxnddma.gde:372-375).
    {
        fresh(dma);
        zxn(dma, 0x91);                  // R4 base: bit 7, bit 4, bits 1:0 = 01
        zxn(dma, 0xC3);                  // would be RESET; swallowed
        zxn(dma, 0x7D);                  // would be R0 with address + length
        zxn(dma, 0x00); zxn(dma, 0x80);
        zxn(dma, 0x04); zxn(dma, 0x00);
        zxn(dma, 0xCF);
        const bool locked = dma.src_addr() == 0 && dma.block_length() == 0;
        dma.reset();                     // reset_i frees the decoder
        zxn(dma, 0x7D);
        zxn(dma, 0x00); zxn(dma, 0x80);
        zxn(dma, 0x04); zxn(dma, 0x00);
        zxn(dma, 0xCF);
        check("6.9", "R4 base with bit 4 set and bits 3:2 clear locks the write decoder until reset",
              locked && dma.src_addr() == 0x8000 && dma.block_length() == 4,
              fmt("locked=%d src=0x%04X len=%u  VHDL dma.vhd:603-610,:891,:211-229",
                  locked, dma.src_addr(), dma.block_length()));
    }
}

// ══════════════════════════════════════════════════════════════════════
// Group 7 — R5 (auto-restart, CE/WAIT)
// VHDL dma.vhd:622-623 (R5 decode), :237-238 (reset defaults), :473 (auto
// restart reload in FINISH_DMA).  R5 base: bits[7:6]=10, bits[2:0]=010;
// bit4=ce_wait, bit5=auto_restart.
// No public accessor for R5 fields; observable only via transfer outcome.
// ══════════════════════════════════════════════════════════════════════

void group7_r5() {
    set_group("G7 R5 Restart/CE");
    Dma dma;

    // 7.1 Auto-restart enabled: after the block completes, FINISH_DMA
    // reloads addresses and re-enters START_DMA (dma.vhd:473-491).
    // Observable: after one full block, state is still TRANSFERRING and
    // src/dst have been reloaded to their programmed start values.
    {
        fresh(dma);
        zxn(dma, 0xA2);                  // R5 bit5=1 auto-restart
        for (int i = 0; i < 2; ++i) g_mem[0x8000 + i] = static_cast<uint8_t>(0xA0 + i);
        program_mem_to_mem_AB(dma, 0x8000, 0x9000, 2);
        dma.execute_burst(2);            // transfer exactly one block
        check("7.1", "R5 auto-restart: state=TRANSFERRING and addrs reloaded",
              dma.state() == Dma::State::TRANSFERRING &&
              dma.src_addr() == 0x8000 && dma.dst_addr() == 0x9000,
              fmt("state=%d src=0x%04X dst=0x%04X  VHDL dma.vhd:473-491",
                  (int)dma.state(), dma.src_addr(), dma.dst_addr()));
    }

    // 7.2 Auto-restart disabled (reset default): after the block, state=IDLE.
    // VHDL dma.vhd:238, :494.
    {
        fresh(dma);
        for (int i = 0; i < 2; ++i) g_mem[0x8000 + i] = static_cast<uint8_t>(i);
        program_mem_to_mem_AB(dma, 0x8000, 0x9000, 2);
        run_to_idle(dma);
        check("7.2", "R5 auto-restart off (default): state=IDLE after block",
              dma.state() == Dma::State::IDLE,
              fmt("state=%d  VHDL dma.vhd:238,494", (int)dma.state()));
    }

    // 7.3 — RETIRED 2026-09-24 (GH #201).  R5_ce_wait_s is a write-only
    // dead latch in the authoritative VHDL: assigned at dma.vhd:622,
    // cleared at :237 (reset) and :644 (R6 0xC3), and read at exactly two
    // places -- :341 and :409 -- BOTH of which are commented out in the
    // VHDL source.  The bit therefore has no hardware effect at all, and
    // jnext models none.  The only assertion available would be a
    // setter->getter round-trip on a field nothing consumes, which is the
    // tautology class test/lint-assertions.sh exists to reject.  Revisit
    // only if those two VHDL branches are re-enabled upstream.

    // 7.4 — RETIRED 2026-09-24 (GH #201).  Both bits, separately:
    //   * R5_auto_restart_s = 0 at reset is proven BEHAVIOURALLY by live
    //     row 7.2 above -- a fresh DMA run to the end of a block lands in
    //     IDLE, not TRANSFERRING, which is only true when auto-restart
    //     defaults off (dma.vhd:238, :494).
    //   * R5_ce_wait_s = 0 is the same dead latch as 7.3.
}

// ══════════════════════════════════════════════════════════════════════
// Group 8 — R6 commands
// VHDL dma.vhd:628-733 (R6 command decode) and :859-861 (R6_BYTE_0 for
// read mask follow-up).
// ══════════════════════════════════════════════════════════════════════

void group8_r6_commands() {
    set_group("G8 R6 Commands");
    Dma dma;

    // 8.1 0xC3 RESET -> IDLE and defaults.  VHDL dma.vhd:638-645.
    {
        fresh(dma);
        zxn(dma, 0x87);                  // ENABLE first
        zxn(dma, 0xA2);                  // R5 auto-restart on
        zxn(dma, 0xC3);                  // RESET
        check("8.1", "0xC3 RESET: state=IDLE",
              dma.state() == Dma::State::IDLE,
              fmt("state=%d  VHDL dma.vhd:638", (int)dma.state()));
    }

    // 8.2 0xC7 Reset port A timing to "01".  VHDL dma.vhd:648.
    {
        fresh(dma);
        zxn(dma, 0x54); zxn(dma, 0x02);  // program port A timing = 10
        zxn(dma, 0xC7);                  // reset port A timing
        check("8.2", "0xC7 resets port A timing to 01",
              dma.port_a_timing() == 0x01,
              fmt("port_a_timing=0x%02X  VHDL dma.vhd:648",
                  dma.port_a_timing()));
    }

    // 8.3 0xCB Reset port B timing to "01".  VHDL dma.vhd:651.
    {
        fresh(dma);
        zxn(dma, 0x40); zxn(dma, 0x02);  // program port B timing = 10
        zxn(dma, 0xCB);                  // reset port B timing
        check("8.3", "0xCB resets port B timing to 01",
              dma.port_b_timing() == 0x01,
              fmt("port_b_timing=0x%02X  VHDL dma.vhd:651",
                  dma.port_b_timing()));
    }

    // 8.4 0xCF LOAD clears status_endofblock_n.  VHDL dma.vhd:654.
    // Observable via status byte read (bit5=endofblock_n).
    {
        fresh(dma);
        program_mem_to_mem_AB(dma, 0x8000, 0x9000, 1);
        run_to_idle(dma);                // sets end-of-block
        zxn(dma, 0xCF);                  // LOAD again
        zxn(dma, 0xBF);                  // read status next
        uint8_t s = dma.read(false);
        check("8.4", "LOAD clears status_endofblock_n (bit5=1)",
              (s & 0x20) == 0x20,
              fmt("status=0x%02X  VHDL dma.vhd:654", s));
    }

    // 8.5 LOAD A->B: src=portA, dst=portB.  VHDL dma.vhd:656-658.
    {
        fresh(dma);
        zxn(dma, 0x7D);
        zxn(dma, 0x34); zxn(dma, 0x12);
        zxn(dma, 0x08); zxn(dma, 0x00);
        zxn(dma, 0xAD);
        zxn(dma, 0x78); zxn(dma, 0x56);
        zxn(dma, 0xCF);
        check("8.5", "LOAD A->B: src=0x1234, dst=0x5678",
              dma.src_addr() == 0x1234 && dma.dst_addr() == 0x5678,
              fmt("src=0x%04X dst=0x%04X  VHDL dma.vhd:656-658",
                  dma.src_addr(), dma.dst_addr()));
    }

    // 8.6 LOAD B->A: src=portB, dst=portA.  VHDL dma.vhd:660-662.
    {
        fresh(dma);
        zxn(dma, 0x79);                  // bit2=0 -> B->A
        zxn(dma, 0x34); zxn(dma, 0x12);
        zxn(dma, 0x08); zxn(dma, 0x00);
        zxn(dma, 0xAD);
        zxn(dma, 0x78); zxn(dma, 0x56);
        zxn(dma, 0xCF);
        check("8.6", "LOAD B->A: src=0x5678, dst=0x1234",
              dma.src_addr() == 0x5678 && dma.dst_addr() == 0x1234,
              fmt("src=0x%04X dst=0x%04X  VHDL dma.vhd:660-662",
                  dma.src_addr(), dma.dst_addr()));
    }

    // 8.7 LOAD in ZXN mode: counter=0.  VHDL dma.vhd:664-665.
    {
        fresh(dma);
        zxn(dma, 0x05);
        zxn(dma, 0xCF);
        check("8.7", "LOAD ZXN: counter=0",
              dma.counter() == 0,
              fmt("counter=0x%04X  VHDL dma.vhd:664-665", dma.counter()));
    }

    // 8.8 LOAD in Z80 mode: counter=0xFFFF.  VHDL dma.vhd:666-667.
    {
        fresh(dma);
        z80(dma, 0x05);
        z80(dma, 0xCF);
        check("8.8", "LOAD Z80: counter=0xFFFF",
              dma.counter() == 0xFFFF,
              fmt("counter=0x%04X  VHDL dma.vhd:666-667", dma.counter()));
    }

    // 8.9 0xD3 CONTINUE resets counter, keeps addresses.  VHDL dma.vhd:670-676.
    {
        fresh(dma);
        for (int i = 0; i < 4; ++i) g_mem[0x8000 + i] = static_cast<uint8_t>(i);
        program_mem_to_mem_AB(dma, 0x8000, 0x9000, 4);
        run_to_idle(dma);
        uint16_t src_after = dma.src_addr();
        uint16_t dst_after = dma.dst_addr();
        zxn(dma, 0xD3);
        check("8.9", "CONTINUE: counter reset, addrs preserved",
              dma.counter() == 0 &&
              dma.src_addr() == src_after && dma.dst_addr() == dst_after,
              fmt("counter=%u src=0x%04X dst=0x%04X  VHDL dma.vhd:670-676",
                  dma.counter(), dma.src_addr(), dma.dst_addr()));
    }

    // 8.10 CONTINUE ZXN -> counter=0.  VHDL dma.vhd:673-674.
    {
        fresh(dma);
        zxn(dma, 0x05); zxn(dma, 0xCF);
        zxn(dma, 0xD3);
        check("8.10", "CONTINUE ZXN: counter=0",
              dma.counter() == 0,
              fmt("counter=0x%04X  VHDL dma.vhd:673-674", dma.counter()));
    }

    // 8.11 CONTINUE Z80 -> counter=0xFFFF.  VHDL dma.vhd:675-676.
    {
        fresh(dma);
        z80(dma, 0x05); z80(dma, 0xCF);
        z80(dma, 0xD3);
        check("8.11", "CONTINUE Z80: counter=0xFFFF",
              dma.counter() == 0xFFFF,
              fmt("counter=0x%04X  VHDL dma.vhd:675-676", dma.counter()));
    }

    // 8.12 0x87 ENABLE -> TRANSFERRING.  VHDL dma.vhd:725.
    {
        fresh(dma);
        zxn(dma, 0x87);
        check("8.12", "ENABLE -> TRANSFERRING",
              dma.state() == Dma::State::TRANSFERRING,
              fmt("state=%d  VHDL dma.vhd:725", (int)dma.state()));
    }

    // 8.13 0x83 DISABLE -> IDLE.  VHDL dma.vhd:728.
    {
        fresh(dma);
        zxn(dma, 0x87);
        zxn(dma, 0x83);
        check("8.13", "DISABLE -> IDLE",
              dma.state() == Dma::State::IDLE,
              fmt("state=%d  VHDL dma.vhd:728", (int)dma.state()));
    }

    // 8.14 0x8B Reinitialize status byte.  VHDL dma.vhd:691-692.
    // After a transfer, status bits 5 and 0 should both be cleared:
    //   endofblock_n=1 (bit5=1), atleastone=0 (bit0=0), fixed middle=1101.
    // Status byte = 0b00_1_1101_0 = 0x3A.
    {
        fresh(dma);
        program_mem_to_mem_AB(dma, 0x8000, 0x9000, 1);
        g_mem[0x8000] = 0x11;
        run_to_idle(dma);
        zxn(dma, 0x8B);
        zxn(dma, 0xBF);
        uint8_t s = dma.read(false);
        check("8.14", "0x8B status reinit: byte = 0x3A",
              s == 0x3A,
              fmt("status=0x%02X  VHDL dma.vhd:691-692,902", s));
    }

    // 8.15 0xBB Read mask follows: writes next byte into R6_read_mask_s.
    // VHDL dma.vhd:731 + :859-860.  Observable via the read sequence
    // advancing differently.  Set mask = 0x01 (status only) and confirm
    // repeated reads always return the status byte.
    {
        fresh(dma);
        zxn(dma, 0xBB);
        zxn(dma, 0x01);                  // mask = bit0 only (status)
        zxn(dma, 0xA7);                  // init read sequence
        uint8_t s1 = dma.read(false);
        uint8_t s2 = dma.read(false);
        check("8.15", "0xBB mask=0x01: read sequence locked to status",
              s1 == 0x3A && s2 == 0x3A,
              fmt("s1=0x%02X s2=0x%02X  VHDL dma.vhd:731,859-860",
                  s1, s2));
    }

    // 8.16 0xBF Read status byte: sets reg_rd_seq_s := RD_STATUS, so the
    // very next dma.read(false) returns the status byte regardless of where
    // the read sequence previously was.  VHDL dma.vhd:696-699.
    {
        fresh(dma);
        // Walk the read pointer off of STATUS first.
        zxn(dma, 0xA7);
        dma.read(false);                      // consumes STATUS, advances
        zxn(dma, 0xBF);                  // force next read = status
        uint8_t s = dma.read(false);
        check("8.16", "0xBF forces next read = status byte",
              s == 0x3A,
              fmt("status=0x%02X  VHDL dma.vhd:696-699", s));
    }
}

// ══════════════════════════════════════════════════════════════════════
// Group 9 — Memory-to-memory transfer
// VHDL dma.vhd:359-396 (address update), :424-434 (block-length check).
// ══════════════════════════════════════════════════════════════════════

void group9_mem_to_mem() {
    set_group("G9 Mem-to-Mem");
    Dma dma;

    // 9.1 A->B, both increment, 4 bytes.
    {
        fresh(dma);
        for (int i = 0; i < 4; ++i) g_mem[0x8000 + i] = static_cast<uint8_t>(0x10 + i);
        program_mem_to_mem_AB(dma, 0x8000, 0x9000, 4);
        run_to_idle(dma);
        bool ok = g_mem[0x9000] == 0x10 && g_mem[0x9001] == 0x11 &&
                  g_mem[0x9002] == 0x12 && g_mem[0x9003] == 0x13;
        check("9.1", "A->B inc both, 4 bytes copied in order",
              ok,
              fmt("dst=[%02X %02X %02X %02X]  VHDL dma.vhd:379-391",
                  g_mem[0x9000], g_mem[0x9001], g_mem[0x9002], g_mem[0x9003]));
    }

    // 9.2 B->A, both increment.
    {
        fresh(dma);
        for (int i = 0; i < 4; ++i) g_mem[0x8000 + i] = static_cast<uint8_t>(0xA0 + i);
        zxn(dma, 0x79);                  // B->A
        zxn(dma, 0x00); zxn(dma, 0x90);  // portA = 0x9000
        zxn(dma, 0x04); zxn(dma, 0x00);
        zxn(dma, 0x14); zxn(dma, 0x10);
        zxn(dma, 0xAD);
        zxn(dma, 0x00); zxn(dma, 0x80);  // portB = 0x8000
        zxn(dma, 0xCF); zxn(dma, 0x87);
        run_to_idle(dma);
        bool ok = g_mem[0x9000] == 0xA0 && g_mem[0x9001] == 0xA1 &&
                  g_mem[0x9002] == 0xA2 && g_mem[0x9003] == 0xA3;
        check("9.2", "B->A inc both, 4 bytes copied portB->portA",
              ok,
              fmt("dst=[%02X %02X %02X %02X]  VHDL dma.vhd:660-662,389-391",
                  g_mem[0x9000], g_mem[0x9001], g_mem[0x9002], g_mem[0x9003]));
    }

    // 9.3 A->B, decrement source (R1 bits[5:4]=00).
    {
        fresh(dma);
        for (int i = 0; i < 4; ++i) g_mem[0x8000 + i] = static_cast<uint8_t>(0x10 + i);
        zxn(dma, 0x7D);
        zxn(dma, 0x03); zxn(dma, 0x80);  // portA = 0x8003
        zxn(dma, 0x04); zxn(dma, 0x00);
        zxn(dma, 0x04);                  // R1 portA dec
        zxn(dma, 0x10);
        zxn(dma, 0xAD);
        zxn(dma, 0x00); zxn(dma, 0x90);
        zxn(dma, 0xCF); zxn(dma, 0x87);
        run_to_idle(dma);
        bool ok = g_mem[0x9000] == 0x13 && g_mem[0x9001] == 0x12 &&
                  g_mem[0x9002] == 0x11 && g_mem[0x9003] == 0x10;
        check("9.3", "A->B src decrement: reads walk backwards",
              ok,
              fmt("dst=[%02X %02X %02X %02X]  VHDL dma.vhd:384-387",
                  g_mem[0x9000], g_mem[0x9001], g_mem[0x9002], g_mem[0x9003]));
    }

    // 9.4 A->B, fixed source (fill).
    {
        fresh(dma);
        g_mem[0x8000] = 0x5A;
        zxn(dma, 0x7D);
        zxn(dma, 0x00); zxn(dma, 0x80);
        zxn(dma, 0x04); zxn(dma, 0x00);
        zxn(dma, 0x24);                  // R1 portA fixed
        zxn(dma, 0x10);
        zxn(dma, 0xAD);
        zxn(dma, 0x00); zxn(dma, 0x90);
        zxn(dma, 0xCF); zxn(dma, 0x87);
        run_to_idle(dma);
        bool ok = g_mem[0x9000] == 0x5A && g_mem[0x9001] == 0x5A &&
                  g_mem[0x9002] == 0x5A && g_mem[0x9003] == 0x5A;
        check("9.4", "A->B fixed src: identical bytes written N times",
              ok,
              fmt("dst=[%02X %02X %02X %02X]  VHDL dma.vhd:379-396 (no update path)",
                  g_mem[0x9000], g_mem[0x9001], g_mem[0x9002], g_mem[0x9003]));
    }

    // 9.5 A->B, fixed destination (probe).
    {
        fresh(dma);
        for (int i = 0; i < 4; ++i) g_mem[0x8000 + i] = static_cast<uint8_t>(0xC0 + i);
        zxn(dma, 0x7D);
        zxn(dma, 0x00); zxn(dma, 0x80);
        zxn(dma, 0x04); zxn(dma, 0x00);
        zxn(dma, 0x14);
        zxn(dma, 0x20);                  // R2 portB fixed
        zxn(dma, 0xAD);
        zxn(dma, 0x00); zxn(dma, 0x90);
        zxn(dma, 0xCF); zxn(dma, 0x87);
        run_to_idle(dma);
        check("9.5", "A->B fixed dst: last byte remains in single slot",
              g_mem[0x9000] == 0xC3 && g_mem[0x9001] == 0x00 &&
              g_mem[0x9002] == 0x00 && g_mem[0x9003] == 0x00,
              fmt("dst=[%02X %02X %02X %02X]  VHDL dma.vhd:389-396 (no update path)",
                  g_mem[0x9000], g_mem[0x9001], g_mem[0x9002], g_mem[0x9003]));
    }

    // 9.6 Block length = 1 transfers exactly 1 byte in ZXN mode.
    // VHDL dma.vhd:426 counter<block_len check.
    {
        fresh(dma);
        g_mem[0x8000] = 0x77;
        program_mem_to_mem_AB(dma, 0x8000, 0x9000, 1);
        int n = run_to_idle(dma);
        check("9.6", "Block length = 1 transfers 1 byte (ZXN)",
              n == 1 && g_mem[0x9000] == 0x77 && g_mem[0x9001] == 0x00,
              fmt("n=%d dst[0]=0x%02X dst[1]=0x%02X  VHDL dma.vhd:426",
                  n, g_mem[0x9000], g_mem[0x9001]));
    }

    // 9.7 Block length = 256 transfers 256 bytes.
    {
        fresh(dma);
        for (int i = 0; i < 256; ++i) g_mem[0x8000 + i] = static_cast<uint8_t>(i);
        program_mem_to_mem_AB(dma, 0x8000, 0x9000, 256);
        int n = run_to_idle(dma);
        bool ok = (n == 256);
        for (int i = 0; i < 256 && ok; ++i) ok = g_mem[0x9000 + i] == static_cast<uint8_t>(i);
        check("9.7", "Block length = 256 transfers 256 bytes",
              ok,
              fmt("n=%d  VHDL dma.vhd:426", n));
    }

    // 9.8 Block length = 0 edge case — ZXN.  VHDL state machine at
    // dma.vhd:359-437 transfers the byte at TRANSFERING_WRITE_1 (:361
    // increments counter), then checks `counter_s < block_len_s` at
    // TRANSFERING_WRITE_4 (:426).  With block_len=0, ZXN counter starts
    // at 0 (LOAD, :665), first byte transfers, counter becomes 1,
    // 1 < 0 is false (unsigned) -> FINISH_DMA.  One byte is transferred.
    // The VHDL author's own "TO DO" comment at :426 flags this edge case.
    {
        fresh(dma);
        g_mem[0x8000] = 0xEE;
        program_mem_to_mem_AB(dma, 0x8000, 0x9000, 0);
        int n = run_to_idle(dma);
        check("9.8", "Block length = 0 transfers 1 byte (ZXN)",
              n == 1 && g_mem[0x9000] == 0xEE,
              fmt("n=%d dst=0x%02X  VHDL dma.vhd:361,426 (counter "
                  "incremented at WRITE_1, checked at WRITE_4)",
                  n, g_mem[0x9000]));
    }
}

// ══════════════════════════════════════════════════════════════════════
// Group 10 — Memory-to-IO transfer
// VHDL dma.vhd:290-296 (source bus signals), :351-354 (dest bus signals),
// :530-543 (emulator read/write callback selection).
// ══════════════════════════════════════════════════════════════════════

void group10_mem_to_io() {
    set_group("G10 Mem-to-IO");
    Dma dma;

    // 10.1 Mem(A) -> IO(B), A inc, B fixed.
    {
        fresh(dma);
        for (int i = 0; i < 3; ++i) g_mem[0x8000 + i] = static_cast<uint8_t>(0x40 + i);
        zxn(dma, 0x7D);
        zxn(dma, 0x00); zxn(dma, 0x80);
        zxn(dma, 0x03); zxn(dma, 0x00);
        zxn(dma, 0x14);
        zxn(dma, 0x28);                  // R2 IO, fixed
        zxn(dma, 0xAD);
        zxn(dma, 0xFE); zxn(dma, 0x00);
        zxn(dma, 0xCF); zxn(dma, 0x87);
        run_to_idle(dma);
        check("10.1", "Mem->IO A inc, B fixed: last byte at fixed IO port",
              g_io[0x00FE] == 0x42,
              fmt("io[0xFE]=0x%02X  VHDL dma.vhd:559 (portB IO)",
                  g_io[0x00FE]));
    }

    // 10.2 Mem(A) -> IO(B), both inc: consecutive IO ports receive bytes.
    {
        fresh(dma);
        for (int i = 0; i < 3; ++i) g_mem[0x8000 + i] = static_cast<uint8_t>(0x60 + i);
        zxn(dma, 0x7D);
        zxn(dma, 0x00); zxn(dma, 0x80);
        zxn(dma, 0x03); zxn(dma, 0x00);
        zxn(dma, 0x14);
        zxn(dma, 0x18);                  // R2 IO, inc
        zxn(dma, 0xAD);
        zxn(dma, 0x20); zxn(dma, 0x00);
        zxn(dma, 0xCF); zxn(dma, 0x87);
        run_to_idle(dma);
        check("10.2", "Mem->IO A inc, B inc: 3 consecutive IO ports written",
              g_io[0x0020] == 0x60 && g_io[0x0021] == 0x61 &&
              g_io[0x0022] == 0x62,
              fmt("io[0x20..22]=[%02X %02X %02X]  VHDL dma.vhd:559,389-391",
                  g_io[0x0020], g_io[0x0021], g_io[0x0022]));
    }

    // 10.3 MREQ on read / IORQ on write, per VHDL dma.vhd:186-190:
    //   dma_mreq_n_o asserts on memory phases (src mem on read, dst mem on
    //   write); dma_iorq_n_o asserts on IO phases.  The C++ emulator does
    //   not expose raw bus signals, but the phase-specific access type is
    //   observable via which callback is invoked (read_memory vs read_io,
    //   write_memory vs write_io).  This IS the VHDL-observable fact.
    {
        fresh(dma);
        int mem_reads = 0, io_reads = 0, mem_writes = 0, io_writes = 0;
        dma.read_memory  = [&](uint16_t a) -> uint8_t { ++mem_reads;  return g_mem[a]; };
        dma.read_io      = [&](uint16_t p) -> uint8_t { ++io_reads;   return g_io[p];  };
        dma.write_memory = [&](uint16_t a, uint8_t v) { ++mem_writes; g_mem[a] = v;    };
        dma.write_io     = [&](uint16_t p, uint8_t v) { ++io_writes;  g_io[p]  = v;    };
        g_mem[0x8000] = 0xAA;
        // A->B, A=mem (MREQ on read), B=I/O (IORQ on write).
        zxn(dma, 0x7D);
        zxn(dma, 0x00); zxn(dma, 0x80);
        zxn(dma, 0x01); zxn(dma, 0x00);
        zxn(dma, 0x14);                  // R1 mem, inc
        zxn(dma, 0x28);                  // R2 IO, fixed
        zxn(dma, 0xAD);
        zxn(dma, 0xFE); zxn(dma, 0x00);
        zxn(dma, 0xCF); zxn(dma, 0x87);
        run_to_idle(dma);
        check("10.3",
              "Mem->IO: read phase asserts MREQ (mem callback), "
              "write phase asserts IORQ (io callback)",
              mem_reads == 1 && io_reads == 0 &&
              mem_writes == 0 && io_writes == 1,
              fmt("mem_rd=%d io_rd=%d mem_wr=%d io_wr=%d  "
                  "VHDL dma.vhd:186-190,290-296",
                  mem_reads, io_reads, mem_writes, io_writes));
    }

    // 10.4 IO(A) -> Mem(B): portA is IO, portB is mem.
    {
        fresh(dma);
        g_io[0x00FE] = 0x99;
        zxn(dma, 0x7D);
        zxn(dma, 0xFE); zxn(dma, 0x00);
        zxn(dma, 0x01); zxn(dma, 0x00);
        zxn(dma, 0x2C);                  // R1 portA IO fixed
        zxn(dma, 0x10);
        zxn(dma, 0xAD);
        zxn(dma, 0x00); zxn(dma, 0x90);
        zxn(dma, 0xCF); zxn(dma, 0x87);
        run_to_idle(dma);
        check("10.4", "IO->Mem: byte arrives from IO to memory",
              g_mem[0x9000] == 0x99,
              fmt("mem[0x9000]=0x%02X  VHDL dma.vhd:542 (portA IO)",
                  g_mem[0x9000]));
    }

    // 10.5 IO(A) -> IO(B): both ports IO.
    {
        fresh(dma);
        g_io[0x0010] = 0x66;
        zxn(dma, 0x7D);
        zxn(dma, 0x10); zxn(dma, 0x00);
        zxn(dma, 0x01); zxn(dma, 0x00);
        zxn(dma, 0x1C);                  // R1 portA IO inc
        zxn(dma, 0x18);                  // R2 portB IO inc
        zxn(dma, 0xAD);
        zxn(dma, 0x20); zxn(dma, 0x00);
        zxn(dma, 0xCF); zxn(dma, 0x87);
        run_to_idle(dma);
        check("10.5", "IO->IO: single byte arrives at destination IO port",
              g_io[0x0020] == 0x66,
              fmt("io[0x20]=0x%02X  VHDL dma.vhd:542,559", g_io[0x0020]));
    }

    // 10.6 Port B full 16-bit address on bus: dma_a_o is 16 bits (dma.vhd:
    // 36) so an IO write to an address > 0xFF must deliver the byte to the
    // full 16-bit port number in the callback.
    {
        fresh(dma);
        g_mem[0x8000] = 0x3C;
        zxn(dma, 0x7D);
        zxn(dma, 0x00); zxn(dma, 0x80);
        zxn(dma, 0x01); zxn(dma, 0x00);
        zxn(dma, 0x14);
        zxn(dma, 0x28);                  // R2 IO fixed
        zxn(dma, 0xAD);
        zxn(dma, 0x34); zxn(dma, 0x12);  // portB = 0x1234 (16-bit)
        zxn(dma, 0xCF); zxn(dma, 0x87);
        run_to_idle(dma);
        check("10.6", "IO port B delivered with full 16-bit address",
              g_io[0x1234] == 0x3C,
              fmt("io[0x1234]=0x%02X  VHDL dma.vhd:36 (dma_a_o 15:0)",
                  g_io[0x1234]));
    }
}

// ══════════════════════════════════════════════════════════════════════
// Group 11 — Address mode combinations
// VHDL dma.vhd:379-396 (four parallel if-blocks for src/dst inc/dec).
// ══════════════════════════════════════════════════════════════════════

void group11_addr_modes() {
    set_group("G11 Addr Modes");
    Dma dma;

    // 11.1 Both increment A->B.
    {
        fresh(dma);
        for (int i = 0; i < 4; ++i) g_mem[0x8000 + i] = static_cast<uint8_t>(i);
        program_mem_to_mem_AB(dma, 0x8000, 0x9000, 4);
        run_to_idle(dma);
        check("11.1", "Both inc A->B: src=0x8004 dst=0x9004 after 4 bytes",
              dma.src_addr() == 0x8004 && dma.dst_addr() == 0x9004,
              fmt("src=0x%04X dst=0x%04X  VHDL dma.vhd:379-391",
                  dma.src_addr(), dma.dst_addr()));
    }

    // 11.2 Both decrement A->B.
    {
        fresh(dma);
        for (int i = 0; i < 4; ++i) g_mem[0x8000 + i] = static_cast<uint8_t>(i);
        zxn(dma, 0x7D);
        zxn(dma, 0x03); zxn(dma, 0x80);
        zxn(dma, 0x04); zxn(dma, 0x00);
        zxn(dma, 0x04);                  // R1 portA dec
        zxn(dma, 0x00);                  // R2 portB dec
        zxn(dma, 0xAD);
        zxn(dma, 0x03); zxn(dma, 0x90);
        zxn(dma, 0xCF); zxn(dma, 0x87);
        run_to_idle(dma);
        check("11.2", "Both dec A->B: src=0x7FFF dst=0x8FFF after 4 bytes",
              dma.src_addr() == 0x7FFF && dma.dst_addr() == 0x8FFF,
              fmt("src=0x%04X dst=0x%04X  VHDL dma.vhd:384-396",
                  dma.src_addr(), dma.dst_addr()));
    }

    // 11.3 Source inc, destination dec.
    {
        fresh(dma);
        for (int i = 0; i < 4; ++i) g_mem[0x8000 + i] = static_cast<uint8_t>(0x10 + i);
        zxn(dma, 0x7D);
        zxn(dma, 0x00); zxn(dma, 0x80);
        zxn(dma, 0x04); zxn(dma, 0x00);
        zxn(dma, 0x14);
        zxn(dma, 0x00);                  // R2 portB dec
        zxn(dma, 0xAD);
        zxn(dma, 0x03); zxn(dma, 0x90);
        zxn(dma, 0xCF); zxn(dma, 0x87);
        run_to_idle(dma);
        check("11.3", "Src inc, dst dec: dst walks backwards while src ascends",
              g_mem[0x9003] == 0x10 && g_mem[0x9002] == 0x11 &&
              g_mem[0x9001] == 0x12 && g_mem[0x9000] == 0x13,
              fmt("dst=[%02X %02X %02X %02X]  VHDL dma.vhd:379-396",
                  g_mem[0x9000], g_mem[0x9001], g_mem[0x9002], g_mem[0x9003]));
    }

    // 11.4 Source dec, destination fixed.
    {
        fresh(dma);
        for (int i = 0; i < 4; ++i) g_mem[0x8000 + i] = static_cast<uint8_t>(0x20 + i);
        zxn(dma, 0x7D);
        zxn(dma, 0x03); zxn(dma, 0x80);
        zxn(dma, 0x04); zxn(dma, 0x00);
        zxn(dma, 0x04);                  // R1 portA dec
        zxn(dma, 0x20);                  // R2 portB fixed
        zxn(dma, 0xAD);
        zxn(dma, 0x00); zxn(dma, 0x90);
        zxn(dma, 0xCF); zxn(dma, 0x87);
        run_to_idle(dma);
        check("11.4", "Src dec, dst fixed: dst=0x9000 holds last source byte (0x20)",
              dma.src_addr() == 0x7FFF && dma.dst_addr() == 0x9000 &&
              g_mem[0x9000] == 0x20 && g_mem[0x9001] == 0x00,
              fmt("src=0x%04X dst=0x%04X dst[0]=0x%02X  VHDL dma.vhd:384-396",
                  dma.src_addr(), dma.dst_addr(), g_mem[0x9000]));
    }

    // 11.5 Both fixed (port-to-port style).
    {
        fresh(dma);
        g_mem[0x8000] = 0x7E;
        zxn(dma, 0x7D);
        zxn(dma, 0x00); zxn(dma, 0x80);
        zxn(dma, 0x03); zxn(dma, 0x00);
        zxn(dma, 0x24);
        zxn(dma, 0x20);
        zxn(dma, 0xAD);
        zxn(dma, 0x00); zxn(dma, 0x90);
        zxn(dma, 0xCF); zxn(dma, 0x87);
        run_to_idle(dma);
        check("11.5", "Both fixed: addresses unchanged after transfer",
              dma.src_addr() == 0x8000 && dma.dst_addr() == 0x9000,
              fmt("src=0x%04X dst=0x%04X  VHDL dma.vhd:379-396 (no branch taken)",
                  dma.src_addr(), dma.dst_addr()));
    }

    // 11.6 Address wrap at 0xFFFF: the address bus is 16 bits (dma.vhd:36
    // `dma_a_o : out 16`), so src increment from 0xFFFF produces 0x0000.
    {
        fresh(dma);
        g_mem[0xFFFF] = 0xAA;
        g_mem[0x0000] = 0xBB;
        zxn(dma, 0x7D);
        zxn(dma, 0xFF); zxn(dma, 0xFF);
        zxn(dma, 0x02); zxn(dma, 0x00);
        zxn(dma, 0x14);
        zxn(dma, 0x10);
        zxn(dma, 0xAD);
        zxn(dma, 0x00); zxn(dma, 0x90);
        zxn(dma, 0xCF); zxn(dma, 0x87);
        run_to_idle(dma);
        check("11.6", "Src wraps 0xFFFF -> 0x0000 (16-bit address)",
              g_mem[0x9000] == 0xAA && g_mem[0x9001] == 0xBB &&
              dma.src_addr() == 0x0001,
              fmt("dst=[%02X %02X] src=0x%04X  VHDL dma.vhd:36,381",
                  g_mem[0x9000], g_mem[0x9001], dma.src_addr()));
    }
}

// ══════════════════════════════════════════════════════════════════════
// Group 12 — Transfer modes
// VHDL dma.vhd:420-434 (post-byte branching), :439-464 (WAITING_CYCLES),
// :236 (default mode), :601 (mode decode).
// Continuous mode holds the bus; burst mode releases it between prescaled
// bytes.  Observable in C++ via execute_burst() byte counts and is_active().
// ══════════════════════════════════════════════════════════════════════

void group12_transfer_modes() {
    set_group("G12 Xfer Modes");
    Dma dma;

    // 12.1 Continuous, full block in one run.
    {
        fresh(dma);
        for (int i = 0; i < 8; ++i) g_mem[0x8000 + i] = static_cast<uint8_t>(i + 1);
        program_mem_to_mem_AB(dma, 0x8000, 0x9000, 8);
        int n = dma.execute_burst(1000);
        check("12.1", "Continuous: whole block in one execute_burst",
              n == 8 && dma.state() == Dma::State::IDLE,
              fmt("n=%d state=%d  VHDL dma.vhd:426-430,601 mode=01",
                  n, (int)dma.state()));
    }

    // 12.2 Burst with no prescaler: dma.vhd:581-586 shows burst still
    // breaks after each byte via `break` in C++.  VHDL equivalent: the
    // prescaler path at :424 is bypassed when prescaler=0, so it loops
    // through START_DMA each byte but does not enter WAITING_CYCLES.
    // Observable: execute_burst returns 1 byte at a time in burst+prescaler=0.
    {
        fresh(dma);
        for (int i = 0; i < 4; ++i) g_mem[0x8000 + i] = static_cast<uint8_t>(i);
        zxn(dma, 0x7D);
        zxn(dma, 0x00); zxn(dma, 0x80);
        zxn(dma, 0x04); zxn(dma, 0x00);
        zxn(dma, 0x14);
        zxn(dma, 0x10);
        zxn(dma, 0xCD);                  // R4 burst + portB sub-bytes
        zxn(dma, 0x00); zxn(dma, 0x90);
        zxn(dma, 0xCF); zxn(dma, 0x87);
        int n1 = dma.execute_burst(1000);
        check("12.2", "Burst prescaler=0: 1 byte per execute_burst",
              n1 == 1,
              fmt("n1=%d  VHDL dma.vhd:424 (prescaler>0 gate false)", n1));
    }

    // 12.3 Burst with prescaler > 0: enters WAITING_CYCLES after each byte,
    // burst_wait_ set on the C++ side, is_active() returns false.
    // VHDL dma.vhd:424-425 WAITING_CYCLES entry.
    {
        fresh(dma);
        g_mem[0x8000] = 0x12;
        zxn(dma, 0x7D);
        zxn(dma, 0x00); zxn(dma, 0x80);
        zxn(dma, 0x04); zxn(dma, 0x00);
        zxn(dma, 0x14);
        zxn(dma, 0x50);                  // R2 with timing follow
        zxn(dma, 0x21);                  // timing w/ prescaler follow
        zxn(dma, 0x08);                  // prescaler = 8
        zxn(dma, 0xCD);
        zxn(dma, 0x00); zxn(dma, 0x90);
        zxn(dma, 0xCF); zxn(dma, 0x87);
        dma.execute_burst(1000);
        check("12.3", "Burst prescaler>0: is_active() false during wait",
              dma.is_active() == false && dma.state() == Dma::State::TRANSFERRING,
              fmt("is_active=%d state=%d  VHDL dma.vhd:424-425",
                  (int)dma.is_active(), (int)dma.state()));
    }

    // 12.4 Burst mode bus-release timing: `cpu_busreq_n_s <= '1'` in
    // WAITING_CYCLES (dma.vhd:445).  With a burst-mode prescaler wait, the
    // DMA drops BUSREQ so the CPU can run.
    {
        fresh(dma);
        g_mem[0x8000] = 0x12;
        zxn(dma, 0x7D);
        zxn(dma, 0x00); zxn(dma, 0x80);
        zxn(dma, 0x04); zxn(dma, 0x00);
        zxn(dma, 0x14);
        zxn(dma, 0x50);                  // R2 timing follow
        zxn(dma, 0x21);                  // timing + prescaler follow
        zxn(dma, 0x08);                  // prescaler = 8
        zxn(dma, 0xCD);                  // R4 burst + portB
        zxn(dma, 0x00); zxn(dma, 0x90);
        zxn(dma, 0xCF); zxn(dma, 0x87);
        dma.execute_burst(1000);
        check("12.4", "Burst WAITING_CYCLES: cpu_busreq_n deasserted (bus released)",
              dma.cpu_busreq_n() == true,
              fmt("cpu_busreq_n=%d  VHDL dma.vhd:445",
                  (int)dma.cpu_busreq_n()));
    }

    // 12.5 After the prescaler wait expires, the DMA re-requests the bus
    // (VHDL dma.vhd:451-460 — WAITING_CYCLES returns to START_DMA which
    // re-asserts cpu_busreq_n=0).
    {
        fresh(dma);
        for (int i = 0; i < 2; ++i) g_mem[0x8000 + i] = static_cast<uint8_t>(0x40 + i);
        zxn(dma, 0x7D);
        zxn(dma, 0x00); zxn(dma, 0x80);
        zxn(dma, 0x02); zxn(dma, 0x00);
        zxn(dma, 0x14);
        zxn(dma, 0x50);
        zxn(dma, 0x21);
        zxn(dma, 0x01);                  // prescaler = 1
        zxn(dma, 0xCD);
        zxn(dma, 0x00); zxn(dma, 0x90);
        zxn(dma, 0xCF); zxn(dma, 0x87);
        dma.execute_burst(1000);         // one byte then wait (bus released)
        dma.set_turbo(0);                // +8 per clock
        dma.tick_burst_wait(8);          // timer reaches 64 > prescaler*32
        check("12.5", "After prescaler expires: cpu_busreq_n re-asserted",
              dma.cpu_busreq_n() == false,
              fmt("cpu_busreq_n=%d  VHDL dma.vhd:451-460",
                  (int)dma.cpu_busreq_n()));
    }

    // 12.6 R4 mode "00" (byte mode) — VHDL dma.vhd:426 is not gated by
    // R4_mode_s: the block-length check runs in every mode, so the DMA
    // transfers the full block regardless of mode selection. The Z80-DMA
    // external data sheet defines byte mode as "one byte per enable", but
    // the jnext VHDL does not implement per-enable gating. The test
    // asserts the VHDL-observable fact (full block transferred), not the
    // Z80-DMA data sheet. Task 3 audit reclassified the prior `n==1`
    // oracle as a plan misreading, not an emulator bug; Task 2 backlog
    // item 6a (DMA byte-mode gate) is removed accordingly.
    {
        fresh(dma);
        for (int i = 0; i < 4; ++i) g_mem[0x8000 + i] = static_cast<uint8_t>(0xA0 + i);
        zxn(dma, 0x7D);
        zxn(dma, 0x00); zxn(dma, 0x80);
        zxn(dma, 0x04); zxn(dma, 0x00);
        zxn(dma, 0x14);
        zxn(dma, 0x10);
        zxn(dma, 0x8D);                  // R4 byte mode + portB follow
        zxn(dma, 0x00); zxn(dma, 0x90);
        zxn(dma, 0xCF); zxn(dma, 0x87);
        int n = dma.execute_burst(1000);
        check("12.6",
              "R4 mode=00 transfers full block_len bytes "
              "(VHDL dma.vhd:426 block-length check is mode-agnostic)",
              n == 4,
              fmt("n=%d VHDL dma.vhd:426", n));
    }

    // 12.7 Continuous mode still respects the prescaler between bytes.
    // VHDL dma.vhd:424 is inside the TRANSFERING_WRITE_4 path, not gated
    // by mode, so WAITING_CYCLES fires in continuous mode too.
    {
        fresh(dma);
        // Source data starts at 0xA0 (non-zero) so written-byte counting works
        for (int i = 0; i < 4; ++i) g_mem[0x8000 + i] = static_cast<uint8_t>(0xA0 + i);
        zxn(dma, 0x7D);
        zxn(dma, 0x00); zxn(dma, 0x80);
        zxn(dma, 0x04); zxn(dma, 0x00);
        zxn(dma, 0x14);
        zxn(dma, 0x50);                  // R2 timing follow
        zxn(dma, 0x21);                  // timing + prescaler follow
        zxn(dma, 0x04);                  // prescaler = 4
        zxn(dma, 0xAD);                  // continuous + portB
        zxn(dma, 0x00); zxn(dma, 0x90);
        zxn(dma, 0xCF); zxn(dma, 0x87);
        // VHDL TRANSFERING_WRITE_4 -> WAITING_CYCLES gate at dma.vhd:424 is
        // NOT guarded by R4_mode_s, so continuous mode pauses between bytes
        // when a prescaler is set.  Expected: after one execute_burst,
        // exactly 1 byte has been written and DMA is still TRANSFERRING
        // (waiting for prescaler to expire before next byte).
        dma.execute_burst(1000);
        int written = 0;
        for (int i = 0; i < 4; ++i) if (g_mem[0x9000 + i] != 0) ++written;
        check("12.7", "Continuous+prescaler: one byte then wait (TRANSFERRING)",
              written == 1 && dma.state() == Dma::State::TRANSFERRING,
              fmt("written=%d state=%d  VHDL dma.vhd:424",
                  written, (int)dma.state()));
    }

    // 12.8 Prescaler vs timer comparison with CPU speed scaling.
    // VHDL dma.vhd:424,444 compare `R2_portB_preescaler_s > DMA_timer_s(13:5)`
    // where the timer increments by 8/4/2/1 per clock at 3.5/7/14/28 MHz.
    // Observable: at 28 MHz (turbo=11), 8x more master clocks are needed
    // to advance the comparison value than at 3.5 MHz.
    {
        Dma d1, d2;
        fresh(d1);
        fresh(d2);
        d1.set_turbo(0);                 // 3.5 MHz: +8/clock
        d2.set_turbo(3);                 // 28 MHz:  +1/clock
        d1.tick_burst_wait(4);
        d2.tick_burst_wait(32);
        check("12.8",
              "Prescaler vs timer scales with turbo_i (8x clocks at 28MHz)",
              d1.dma_timer_hi9() == d2.dma_timer_hi9() &&
                  d1.dma_timer_hi9() == 1,
              fmt("t1_hi9=%u t2_hi9=%u  VHDL dma.vhd:424",
                  d1.dma_timer_hi9(), d2.dma_timer_hi9()));
    }
}

// ══════════════════════════════════════════════════════════════════════
// Group 13 — Prescaler and timing
// All VHDL references point at the 14-bit DMA_timer_s (dma.vhd:129, stepped
// at :250-254, cleared at READ_1 :309) and the prescaler comparison
// `(0 & preescaler) > timer(13:5)` at :424 / :451. Rows 13.2-13.6 drive the
// Dma timer per CPU clock; 13.12-13.15 measure the resulting wait in master
// cycles through a real Emulator (GH #300).
// ══════════════════════════════════════════════════════════════════════

// GH #300 rows 13.12-13.15. Master (28 MHz) cycles between the starts of the
// emulator steps that move bytes 1 and 2 of a burst DMA with port-B prescaler
// `presc`, on a real Next Emulator at CPU speed `speed` (NR 0x07), programmed
// through port 0x6B, with the CPU parked in DI; HALT so every CPU step is a
// plain 4 T fetch. -1 when init fails or the two bytes never move.
long g13_burst_spacing(uint8_t speed, uint8_t presc) {
    Emulator emu;
    EmulatorConfig cfg;
    cfg.type = MachineType::ZXN_ISSUE2;
    cfg.rewind_buffer_frames = 0;
    if (!emu.init(cfg)) return -1;
    g23_set_speed(emu, speed);
    emu.mmu().write(0x9800, 0xF3);                 // DI
    emu.mmu().write(0x9801, 0x76);                 // HALT
    Z80Registers r = emu.cpu().get_registers();
    r.PC = 0x9800; r.IFF1 = 0; r.IFF2 = 0; r.halted = false;
    emu.cpu().set_registers(r);
    for (int i = 0; i < 3; ++i)
        emu.mmu().write(static_cast<uint16_t>(0x8000 + i), static_cast<uint8_t>(0xC1 + i));
    const uint8_t prog[] = {
        0x7D, 0x00, 0x80, 0x03, 0x00,              // R0 A->B, src 0x8000, len 3
        0x14,                                      // R1 port A memory, inc
        0x50, 0x21, presc,                         // R2 memory, inc, timing + prescaler
        0xCD, 0x00, 0x90,                          // R4 burst, dst 0x9000
        0xCF, 0x87,                                // LOAD, ENABLE
    };
    for (uint8_t b : prog) emu.port().out(0x006B, b);
    uint64_t t[2] = {0, 0};
    int got = 0;
    uint16_t last = emu.dma().counter();
    for (int i = 0; i < 200000 && got < 2; ++i) {
        const uint64_t before = emu.clock().get();
        emu.execute_single_instruction();
        if (emu.dma().counter() != last) {
            last = emu.dma().counter();
            t[got++] = before;
        }
    }
    return got == 2 ? static_cast<long>(t[1] - t[0]) : -1;
}

void group13_prescaler_timing() {
    set_group("G13 Prescaler/Timing");
    Dma dma;

    // 13.1 Prescaler = 0 bypasses WAITING_CYCLES.  Already exercised at 4.8
    // with block-granularity.  Here we assert is_active() stays true until
    // the block ends in continuous mode.
    {
        fresh(dma);
        for (int i = 0; i < 4; ++i) g_mem[0x8000 + i] = static_cast<uint8_t>(i);
        program_mem_to_mem_AB(dma, 0x8000, 0x9000, 4);
        bool before = dma.is_active();
        dma.execute_burst(1000);
        check("13.1", "Prescaler=0: no WAITING_CYCLES (runs to IDLE)",
              before && dma.state() == Dma::State::IDLE,
              fmt("before=%d state=%d  VHDL dma.vhd:424",
                  (int)before, (int)dma.state()));
    }

    // 13.2 At turbo=00 (3.5 MHz), DMA_timer_s increments by 8 per clock.
    // VHDL dma.vhd:251.  Starting from 0, N clocks yield timer = 8*N.
    {
        fresh(dma);
        dma.set_turbo(0);
        dma.tick_burst_wait(10);
        check("13.2", "turbo=00 (3.5MHz): timer += 8 per clock",
              dma.dma_timer() == 80,
              fmt("timer=%u (expected 80)  VHDL dma.vhd:251",
                  dma.dma_timer()));
    }

    // 13.3 turbo=01 (7 MHz): +4 per clock.  VHDL dma.vhd:252.
    {
        fresh(dma);
        dma.set_turbo(1);
        dma.tick_burst_wait(10);
        check("13.3", "turbo=01 (7MHz): timer += 4 per clock",
              dma.dma_timer() == 40,
              fmt("timer=%u (expected 40)  VHDL dma.vhd:252",
                  dma.dma_timer()));
    }

    // 13.4 turbo=10 (14 MHz): +2 per clock.  VHDL dma.vhd:253.
    {
        fresh(dma);
        dma.set_turbo(2);
        dma.tick_burst_wait(10);
        check("13.4", "turbo=10 (14MHz): timer += 2 per clock",
              dma.dma_timer() == 20,
              fmt("timer=%u (expected 20)  VHDL dma.vhd:253",
                  dma.dma_timer()));
    }

    // 13.5 turbo=11 (28 MHz): +1 per clock.  VHDL dma.vhd:254.
    {
        fresh(dma);
        dma.set_turbo(3);
        dma.tick_burst_wait(10);
        check("13.5", "turbo=11 (28MHz): timer += 1 per clock",
              dma.dma_timer() == 10,
              fmt("timer=%u (expected 10)  VHDL dma.vhd:254",
                  dma.dma_timer()));
    }

    // 13.6 Prescaler is compared against DMA_timer_s bits(13:5), so the
    // comparison granularity is 32 timer units.  VHDL dma.vhd:424.
    {
        fresh(dma);
        // timer = 32 -> hi9 = 1.  At prescaler=1, 1 > 1 is false (gate open).
        dma.set_turbo(3);                // +1 per clock
        dma.tick_burst_wait(32);
        uint16_t hi9 = dma.dma_timer_hi9();
        check("13.6", "Prescaler comparison uses timer bits(13:5)",
              dma.dma_timer() == 32 && hi9 == 1,
              fmt("timer=%u hi9=%u  VHDL dma.vhd:424",
                  dma.dma_timer(), hi9));
    }

    // 13.9 The prescaler wait follows the LAST byte of a block too (GH #300).
    // dma.vhd:423-436 (TRANSFERING_WRITE_4) tests the prescaler wait BEFORE
    // the block-length test, so the last byte enters WAITING_CYCLES like any
    // other; only when that wait ends does :458-464 go to FINISH_DMA, which
    // sets status_endofblock_n <= '0' (:471). Burst, 2 bytes, prescaler 1;
    // tick_burst_wait(8) at turbo 00 = timer 64, hi9 = 2 > 1 (gate open).
    {
        fresh(dma);
        g_mem[0x8000] = 0x71; g_mem[0x8001] = 0x72;
        program_burst_prescaled(dma, 0x8000, 0x9000, 2, 0x01, false);
        dma.set_turbo(0);
        int n1 = dma.execute_burst(1000);
        dma.tick_burst_wait(8);
        int n2 = dma.execute_burst(1000);      // the last byte
        bool waiting = dma.state() == Dma::State::TRANSFERRING
                    && dma.cpu_busreq_n() == true;
        uint8_t mid = read_status(dma);        // endofblock_n still '1'
        dma.tick_burst_wait(8);
        dma.execute_burst(1000);               // wait over -> FINISH_DMA
        uint8_t end = read_status(dma);
        check("13.9", "Burst+prescaler: the last byte is followed by a wait; "
              "end of block only after it",
              n1 == 1 && n2 == 1 && waiting && (mid & 0x20) == 0x20 &&
              dma.state() == Dma::State::IDLE && (end & 0x20) == 0x00,
              fmt("n1=%d n2=%d waiting=%d mid=0x%02X state=%d end=0x%02X  "
                  "VHDL dma.vhd:423-436, :458-464, :471",
                  n1, n2, (int)waiting, mid, (int)dma.state(), end));
    }

    // 13.10 Auto-restart keeps the prescaler spacing across the pass
    // boundary (GH #300): the first byte of the next pass needs a full
    // prescaler wait after the last byte of the previous one, as every
    // other pair does (dma.vhd:423-436 -> :458-464 -> FINISH_DMA :473-488).
    // With no tick after the last byte, no byte may move.
    {
        fresh(dma);
        g_mem[0x8000] = 0x81; g_mem[0x8001] = 0x82;
        program_burst_prescaled(dma, 0x8000, 0x9000, 2, 0x01, true);
        dma.set_turbo(0);
        dma.execute_burst(1000);               // pass 1, byte 1
        dma.tick_burst_wait(8);
        dma.execute_burst(1000);               // pass 1, byte 2 (last)
        g_mem[0x9000] = 0x00;                  // so pass 2's first byte shows
        int early = dma.execute_burst(1000);   // no wait elapsed: nothing
        dma.tick_burst_wait(8);
        int after = dma.execute_burst(1000);   // FINISH_DMA + restart
        after += dma.execute_burst(1000);      // pass 2, byte 1
        check("13.10", "Auto-restart: no byte of the next pass before a prescaler wait",
              early == 0 && after == 1 && g_mem[0x9000] == 0x81,
              fmt("early=%d after=%d dst0=0x%02X  VHDL dma.vhd:423-436, :458-464, :473-488",
                  early, after, g_mem[0x9000]));
    }

    // 13.11 The wait after a block's LAST byte ends in FINISH_DMA with the bus
    // still released (GH #300): WAITING_CYCLES re-requests the bus only when
    // dma_counter_s < R0_block_len_s (dma.vhd:454-461); otherwise it goes to
    // FINISH_DMA (:463-464), and FINISH_DMA without restart goes to IDLE (:493-494),
    // which keeps cpu_busreq_n_s at '1' (:262). So BUSREQ must not reappear
    // between the end of that wait and the end of the block.
    {
        fresh(dma);
        g_mem[0x8000] = 0x91; g_mem[0x8001] = 0x92;
        program_burst_prescaled(dma, 0x8000, 0x9000, 2, 0x01, false);
        dma.set_turbo(0);
        dma.execute_burst(1000);               // byte 1
        dma.tick_burst_wait(8);
        dma.execute_burst(1000);               // byte 2 (last), then the wait
        dma.tick_burst_wait(8);                // the wait ends (timer 64, hi9 2 > 1)
        bool released = dma.cpu_busreq_n() == true;
        dma.execute_burst(1000);               // FINISH_DMA -> IDLE
        check("13.11", "Last byte's wait ends with the bus still released, into FINISH_DMA",
              released && dma.cpu_busreq_n() == true &&
                  dma.state() == Dma::State::IDLE,
              fmt("released=%d busreq_n=%d state=%d  VHDL dma.vhd:454-464, :493-494, :262",
                  (int)released, (int)dma.cpu_busreq_n(), (int)dma.state()));
    }

    // 13.12-13.15 The burst prescaler wait in real time (GH #300). The DMA runs
    // on i_CLK_CPU with turbo_i => cpu_speed (zxnext.vhd:1776-1777), and
    // DMA_timer_s adds 8/4/2/1 per CPU clock at 3.5/7/14/28 MHz
    // (dma.vhd:250-254): +1 per 28 MHz master cycle at every speed. The wait
    // lasts until ('0' & prescaler) > DMA_timer_s(13:5) fails (dma.vhd:451),
    // so prescaler N spaces two bytes by at least N*32 master cycles from the
    // READ_1 that cleared the timer (:309). jnext moves the next byte in the
    // first step after that, so the spacing is N*32 plus less than one
    // instruction step: bounded here by 8 T-states. N = 104 is nexlib
    // test08covox's value (3328 master cycles, ~8.4 kHz).
    {
        const long sp = g13_burst_spacing(0, 104);
        check("13.12", "3.5 MHz: burst prescaler 104 spaces bytes 3328 master cycles",
              sp >= 104 * 32 && sp <= 104 * 32 + 8 * 8,
              fmt("spacing=%ld (min %d)  VHDL zxnext.vhd:1776-1777, dma.vhd:250-254, :451",
                  sp, 104 * 32));
    }
    {
        const long sp = g13_burst_spacing(1, 104);
        check("13.13", "7 MHz: burst prescaler 104 spaces bytes 3328 master cycles",
              sp >= 104 * 32 && sp <= 104 * 32 + 8 * 4,
              fmt("spacing=%ld (min %d)  VHDL zxnext.vhd:1776-1777, dma.vhd:250-254, :451",
                  sp, 104 * 32));
    }
    {
        const long sp = g13_burst_spacing(2, 104);
        check("13.14", "14 MHz: burst prescaler 104 spaces bytes 3328 master cycles",
              sp >= 104 * 32 && sp <= 104 * 32 + 8 * 2,
              fmt("spacing=%ld (min %d)  VHDL zxnext.vhd:1776-1777, dma.vhd:250-254, :451",
                  sp, 104 * 32));
    }
    {
        const long sp = g13_burst_spacing(3, 104);
        check("13.15", "28 MHz: burst prescaler 104 spaces bytes 3328 master cycles",
              sp >= 104 * 32 && sp <= 104 * 32 + 8 * 1,
              fmt("spacing=%ld (min %d)  VHDL zxnext.vhd:1776-1777, dma.vhd:250-254, :451",
                  sp, 104 * 32));
    }

    // ─── WONT rows (no skip()) ────────────────────────────────────────
    //
    // WONT 13.7 (G122) — turbo=10 (14MHz) source byte rising-edge latch
    //   `dma_d_p_s` not modelled. VHDL `device/dma.vhd:172-181`: the read
    //   datum is registered on `rising_edge(clk_i)` into `dma_d_p_s` and
    //   selected via `dma_d_s <= dma_d_p_s when turbo_i = "10"` (else the
    //   falling-edge `dma_d_n_s`). jnext `src/peripheral/dma.cpp:686-696`
    //   reads the source byte once via the read_memory/read_io callback
    //   with no falling-vs-rising edge sampling distinction, and
    //   execute_burst() exposes only byte-level granularity.
    //   Reason: per the G122 entry in
    //   doc/issues/KNOWN-FUNCTIONALITY-GAPS-AND-PLAN.md — "edge-of-burst
    //   sequencing differs; nil for simple memory-to-memory". No bundled
    //   demo exercises 14 MHz DMA precision-burst sequencing where the
    //   rising-vs-falling source latch would diverge. Closing the gap
    //   requires a per-master-cycle bus-strobe model (Dma::tick() exposing
    //   dma_rd_n_o / dma_wr_n_o per master cycle plus the turbo-gated
    //   dma_d_p_s / dma_d_n_s split in the read path) — out of scope for
    //   jnext's target use cases.
    //   Revisit if: a specific demo or scheduling test depends on
    //   14 MHz DMA edge-precision read latching.
    //
    // WONT 13.8 (G122) — turbo=10 (14MHz) `dma_rw_extend` strobe
    //   extension not modelled. VHDL `device/dma.vhd:158, 160-161`:
    //   `dma_rw_extend = '1' when turbo_i = "10" and (dma_seq_s =
    //   TRANSFERING_READ_4 or TRANSFERING_WRITE_4)`, with
    //   `dma_rd_n_s = not (dma_rd_s or (dma_rw_extend and dma_read_cycle))`
    //   — the rd_n / wr_n strobe stays asserted for one extra master cycle
    //   when the FSM is in READ_4 / WRITE_4. jnext's byte-granular
    //   execute_burst() emits no rd_n/wr_n strobe shape at all.
    //   Reason: same per-cycle bus-strobe prerequisite as 13.7. No
    //   bundled demo observes the strobe duration on dma_rd_n_o /
    //   dma_wr_n_o; impact is nil for memory-to-memory transfers (the
    //   datum is identical regardless of strobe width).
    //   Revisit if: a specific demo or scheduling test depends on
    //   14 MHz DMA edge-precision strobe-extension timing.
}

// ══════════════════════════════════════════════════════════════════════
// Group 14 — Counter behaviour (ZXN vs Z80)
// VHDL dma.vhd:361 counter increment, :426 block-length check,
// :664-667 LOAD initial value by mode.
// ══════════════════════════════════════════════════════════════════════

void group14_counter() {
    set_group("G14 Counter");
    Dma dma;

    // 14.1 ZXN: counter starts at 0 after LOAD.
    {
        fresh(dma);
        zxn(dma, 0x05); zxn(dma, 0xCF);
        check("14.1", "ZXN LOAD: counter=0",
              dma.counter() == 0,
              fmt("counter=0x%04X  VHDL dma.vhd:664-665", dma.counter()));
    }

    // 14.2 Z80: counter starts at 0xFFFF after LOAD.
    {
        fresh(dma);
        z80(dma, 0x05); z80(dma, 0xCF);
        check("14.2", "Z80 LOAD: counter=0xFFFF",
              dma.counter() == 0xFFFF,
              fmt("counter=0x%04X  VHDL dma.vhd:666-667", dma.counter()));
    }

    // 14.3 Counter increments per byte (ZXN mode): after 10 bytes, counter=10.
    // VHDL dma.vhd:361 `dma_counter_s + 1`.
    {
        fresh(dma);
        for (int i = 0; i < 10; ++i) g_mem[0x8000 + i] = static_cast<uint8_t>(i);
        program_mem_to_mem_AB(dma, 0x8000, 0x9000, 10);
        run_to_idle(dma);
        check("14.3", "ZXN: counter=N after N-byte block",
              dma.counter() == 10,
              fmt("counter=%u  VHDL dma.vhd:361", dma.counter()));
    }

    // 14.4 ZXN block_len=5 transfers exactly 5 bytes.
    // VHDL dma.vhd:426 counter<block_len while counter stepping 0..4.
    {
        fresh(dma);
        for (int i = 0; i < 8; ++i) g_mem[0x8000 + i] = static_cast<uint8_t>(0xE0 + i);
        program_mem_to_mem_AB(dma, 0x8000, 0x9000, 5);
        int n = run_to_idle(dma);
        check("14.4", "ZXN block_len=5: 5 bytes transferred",
              n == 5 && g_mem[0x9004] == 0xE4 && g_mem[0x9005] == 0x00,
              fmt("n=%d dst[4]=0x%02X dst[5]=0x%02X  VHDL dma.vhd:426",
                  n, g_mem[0x9004], g_mem[0x9005]));
    }

    // 14.5 Z80 block_len=5 transfers 6 bytes.  In Z80 mode the counter
    // starts at 0xFFFF, so after byte 1 counter=0x0000 and the check
    // `counter<5` is still true — 5 more bytes transfer (total 6).
    // VHDL dma.vhd:426 with init 0xFFFF.
    {
        fresh(dma);
        for (int i = 0; i < 8; ++i) g_mem[0x8000 + i] = static_cast<uint8_t>(0xC0 + i);
        program_mem_to_mem_AB(dma, 0x8000, 0x9000, 5, /*z80_mode=*/true);
        int n = run_to_idle(dma);
        check("14.5", "Z80 block_len=5: 6 bytes (block_len+1)",
              n == 6 && g_mem[0x9005] == 0xC5 && g_mem[0x9006] == 0x00,
              fmt("n=%d dst[5]=0x%02X dst[6]=0x%02X  VHDL dma.vhd:426,666-667",
                  n, g_mem[0x9005], g_mem[0x9006]));
    }

    // 14.6 ZXN block_len=0 transfers 1 byte.  VHDL dma.vhd:361 increments
    // counter at TRANSFERING_WRITE_1 (after the byte is transferred), then
    // :426 checks `counter_s < block_len_s` at WRITE_4.  Counter starts at
    // 0 (LOAD, :665), becomes 1 after first byte, 1 < 0 is false → FINISH.
    {
        fresh(dma);
        g_mem[0x8000] = 0xDE;
        program_mem_to_mem_AB(dma, 0x8000, 0x9000, 0);
        int n = run_to_idle(dma);
        check("14.6", "ZXN block_len=0: 1 byte transferred",
              n == 1,
              fmt("n=%d  VHDL dma.vhd:361,426", n));
    }

    // 14.7 Z80 block_len=0 transfers 1 byte.  Z80 counter starts at 0xFFFF
    // (LOAD, :667), wraps to 0x0000 after first byte, 0 < 0 → FINISH.
    {
        fresh(dma);
        g_mem[0x8000] = 0xCA;
        program_mem_to_mem_AB(dma, 0x8000, 0x9000, 0, /*z80_mode=*/true);
        int n = run_to_idle(dma);
        check("14.7", "Z80 block_len=0: 1 byte transferred",
              n == 1,
              fmt("n=%d  VHDL dma.vhd:361,426,667", n));
    }

    // 14.8 Counter readback via read sequence.
    // VHDL dma.vhd:933-935 + mask-driven advancement.
    {
        fresh(dma);
        for (int i = 0; i < 5; ++i) g_mem[0x8000 + i] = static_cast<uint8_t>(i);
        program_mem_to_mem_AB(dma, 0x8000, 0x9000, 5);
        run_to_idle(dma);
        zxn(dma, 0xBB);
        zxn(dma, 0x06);                  // mask bits 1,2 = counter LO + HI
        zxn(dma, 0xA7);                  // init sequence
        uint8_t lo = dma.read(false);
        uint8_t hi = dma.read(false);
        uint16_t cnt = static_cast<uint16_t>((hi << 8) | lo);
        check("14.8", "Counter readback = 5 after 5-byte block",
              cnt == 5,
              fmt("readback=0x%04X  VHDL dma.vhd:933-947", cnt));
    }
}

// ══════════════════════════════════════════════════════════════════════
// Group 15 — Bus arbitration
// VHDL dma.vhd:267-302 (START_DMA / WAITING_ACK), zxnext.vhd dma_holds_bus
// wiring.  None of the BUSREQ/BUSACK/daisy-chain signals are exposed by
// the C++ Dma class.
// ══════════════════════════════════════════════════════════════════════

void group15_bus_arbitration() {
    set_group("G15 Bus Arb");
    Dma dma;

    // 15.1 DMA asserts cpu_busreq_n=0 while transferring (VHDL dma.vhd:278).
    {
        fresh(dma);
        g_mem[0x8000] = 0x11;
        program_mem_to_mem_AB(dma, 0x8000, 0x9000, 4);
        dma.execute_burst(1);
        check("15.1", "TRANSFER: cpu_busreq_n asserted (false)",
              dma.cpu_busreq_n() == false,
              fmt("cpu_busreq_n=%d  VHDL dma.vhd:278",
                  (int)dma.cpu_busreq_n()));
    }

    // 15.2 WAITING_ACK waits for cpu_bai_n=0 (VHDL dma.vhd:296).  Drive
    // cpu_bai_n=true (no ack); no bytes should transfer.
    {
        fresh(dma);
        g_mem[0x8000] = 0x22;
        program_mem_to_mem_AB(dma, 0x8000, 0x9000, 4);
        dma.set_cpu_bai_n(true);         // no ack: stays in WAITING_ACK
        int n_before = dma.execute_burst(4);
        dma.set_cpu_bai_n(false);        // ack arrives
        int n_after = dma.execute_burst(4);
        check("15.2", "WAITING_ACK gates transfer on cpu_bai_n",
              n_before == 0 && n_after > 0,
              fmt("before=%d after=%d  VHDL dma.vhd:296",
                  n_before, n_after));
    }

    // 15.3 In IDLE, cpu_busreq_n=1 (deasserted).  VHDL dma.vhd:225,262.
    {
        fresh(dma);
        check("15.3", "IDLE: cpu_busreq_n deasserted (true)",
              dma.state() == Dma::State::IDLE &&
                  dma.cpu_busreq_n() == true,
              fmt("state=%d busreq_n=%d  VHDL dma.vhd:225,262",
                  (int)dma.state(), (int)dma.cpu_busreq_n()));
    }

    // 15.4 set_bus_busreq_n(false) at START_DMA: DMA defers (VHDL dma.vhd:269).
    {
        fresh(dma);
        g_mem[0x8000] = 0x44;
        dma.set_bus_busreq_n(false);     // external device holds bus
        program_mem_to_mem_AB(dma, 0x8000, 0x9000, 4);
        int n = dma.execute_burst(4);
        check("15.4", "bus_busreq_n=0 at START_DMA: DMA defers",
              n == 0 && dma.cpu_busreq_n() == true,
              fmt("n=%d busreq_n=%d  VHDL dma.vhd:269",
                  n, (int)dma.cpu_busreq_n()));
    }

    // 15.5 set_daisy_busy(true) at START_DMA: DMA defers (VHDL dma.vhd:269
    // — the cpu_bai_n=0 "upstream busy" gate, modelled as daisy_busy_).
    {
        fresh(dma);
        g_mem[0x8000] = 0x55;
        dma.set_daisy_busy(true);
        program_mem_to_mem_AB(dma, 0x8000, 0x9000, 4);
        int n = dma.execute_burst(4);
        check("15.5", "daisy_busy=true at START_DMA: DMA defers",
              n == 0 && dma.cpu_busreq_n() == true,
              fmt("n=%d busreq_n=%d  VHDL dma.vhd:269",
                  n, (int)dma.cpu_busreq_n()));
    }

    // 15.6 set_dma_delay(true) at START_DMA: DMA defers (VHDL dma.vhd:269).
    {
        fresh(dma);
        g_mem[0x8000] = 0x66;
        dma.set_dma_delay(true);
        program_mem_to_mem_AB(dma, 0x8000, 0x9000, 4);
        int n = dma.execute_burst(4);
        check("15.6", "dma_delay=1 at START_DMA: DMA defers",
              n == 0 && dma.cpu_busreq_n() == true,
              fmt("n=%d busreq_n=%d  VHDL dma.vhd:269",
                  n, (int)dma.cpu_busreq_n()));
    }

    // 15.7 dma_holds_bus is true while DMA has the bus (busreq + ack).
    // Mirrors zxnext.vhd `dma_holds_bus <= not cpu_busak_n`.
    {
        fresh(dma);
        g_mem[0x8000] = 0x77;
        program_mem_to_mem_AB(dma, 0x8000, 0x9000, 4);
        dma.execute_burst(1);
        check("15.7", "dma_holds_bus=true while transferring",
              dma.dma_holds_bus() == true,
              fmt("dma_holds_bus=%d  VHDL zxnext.vhd dma_holds_bus",
                  (int)dma.dma_holds_bus()));
    }

    // 15.8 — COVERED AT DISPATCHER LAYER (not a skip).  The VHDL gate
    //   port_dma_rd/wr <= port_dma_rd_raw/wr_raw AND NOT dma_holds_bus
    // sits at the port dispatcher, not inside the Dma module.  See
    // test/port/port_test.cpp row REG-22-BUS for the coverage.  Kept here
    // as a source-level reference to the DMA plan row.
}

// ══════════════════════════════════════════════════════════════════════
// Group 16 — Auto-restart and continue
// VHDL dma.vhd:473-491 (FINISH_DMA auto-restart reload), :670-676 (CONTINUE).
// ══════════════════════════════════════════════════════════════════════

void group16_autorestart_continue() {
    set_group("G16 Auto-restart/Cont");
    Dma dma;

    // 16.1 Auto-restart reloads addresses from start registers.
    {
        fresh(dma);
        zxn(dma, 0xA2);
        for (int i = 0; i < 2; ++i) g_mem[0x8000 + i] = static_cast<uint8_t>(i);
        program_mem_to_mem_AB(dma, 0x8000, 0x9000, 2);
        dma.execute_burst(2);
        check("16.1", "Auto-restart: src/dst reloaded to 0x8000/0x9000",
              dma.src_addr() == 0x8000 && dma.dst_addr() == 0x9000,
              fmt("src=0x%04X dst=0x%04X  VHDL dma.vhd:473-481",
                  dma.src_addr(), dma.dst_addr()));
    }

    // 16.2 Auto-restart reloads counter to mode-specific value.
    {
        fresh(dma);
        zxn(dma, 0xA2);
        for (int i = 0; i < 2; ++i) g_mem[0x8000 + i] = static_cast<uint8_t>(i);
        program_mem_to_mem_AB(dma, 0x8000, 0x9000, 2);
        dma.execute_burst(2);
        check("16.2", "Auto-restart ZXN: counter reloaded to 0",
              dma.counter() == 0,
              fmt("counter=0x%04X  VHDL dma.vhd:482-486", dma.counter()));
    }

    // 16.3 Auto-restart in direction A->B (already covered by 16.1 which
    // programs A->B).  Repeat more explicitly.
    {
        fresh(dma);
        zxn(dma, 0xA2);
        for (int i = 0; i < 2; ++i) g_mem[0x8000 + i] = static_cast<uint8_t>(0xF0 + i);
        program_mem_to_mem_AB(dma, 0x8000, 0x9000, 2);
        dma.execute_burst(2);
        check("16.3", "Auto-restart A->B reload uses R0 as src, R4 as dst",
              dma.src_addr() == 0x8000 && dma.dst_addr() == 0x9000,
              fmt("src=0x%04X dst=0x%04X  VHDL dma.vhd:474-476",
                  dma.src_addr(), dma.dst_addr()));
    }

    // 16.4 Auto-restart in direction B->A: src reloaded from port B start.
    {
        fresh(dma);
        zxn(dma, 0xA2);
        for (int i = 0; i < 2; ++i) g_mem[0x8000 + i] = static_cast<uint8_t>(0x80 + i);
        zxn(dma, 0x79);                  // B->A
        zxn(dma, 0x00); zxn(dma, 0x90);  // portA = 0x9000
        zxn(dma, 0x02); zxn(dma, 0x00);
        zxn(dma, 0x14); zxn(dma, 0x10);
        zxn(dma, 0xAD);
        zxn(dma, 0x00); zxn(dma, 0x80);  // portB = 0x8000
        zxn(dma, 0xCF); zxn(dma, 0x87);
        dma.execute_burst(2);
        check("16.4", "Auto-restart B->A reload: src=portB, dst=portA",
              dma.src_addr() == 0x8000 && dma.dst_addr() == 0x9000,
              fmt("src=0x%04X dst=0x%04X  VHDL dma.vhd:478-479",
                  dma.src_addr(), dma.dst_addr()));
    }

    // 16.5 CONTINUE preserves current src/dst.
    {
        fresh(dma);
        for (int i = 0; i < 4; ++i) g_mem[0x8000 + i] = static_cast<uint8_t>(i);
        program_mem_to_mem_AB(dma, 0x8000, 0x9000, 4);
        run_to_idle(dma);
        uint16_t s = dma.src_addr(), d = dma.dst_addr();
        zxn(dma, 0xD3);
        check("16.5", "CONTINUE preserves src/dst",
              dma.src_addr() == s && dma.dst_addr() == d,
              fmt("src=0x%04X dst=0x%04X  VHDL dma.vhd:670-676",
                  dma.src_addr(), dma.dst_addr()));
    }

    // 16.6 CONTINUE vs LOAD: LOAD overwrites src/dst, CONTINUE does not.
    {
        fresh(dma);
        for (int i = 0; i < 4; ++i) g_mem[0x8000 + i] = static_cast<uint8_t>(i);
        program_mem_to_mem_AB(dma, 0x8000, 0x9000, 4);
        run_to_idle(dma);
        zxn(dma, 0xCF);                  // LOAD -> src/dst = start values
        bool load_restored = (dma.src_addr() == 0x8000 && dma.dst_addr() == 0x9000);
        // Advance src manually by running a partial transfer so addresses differ
        zxn(dma, 0x87);
        dma.execute_burst(2);
        uint16_t s = dma.src_addr(), d = dma.dst_addr();
        zxn(dma, 0xD3);                  // CONTINUE -> keeps current addrs
        bool cont_preserved = (dma.src_addr() == s && dma.dst_addr() == d);
        check("16.6", "LOAD restores start addrs; CONTINUE keeps current addrs",
              load_restored && cont_preserved,
              fmt("load=%d cont=%d  VHDL dma.vhd:656-662 vs :670-676",
                  (int)load_restored, (int)cont_preserved));
    }

    // 16.7 Auto-restart leaves end-of-block set (GH #300). FINISH_DMA sets
    // status_endofblock_n <= '0' (dma.vhd:471) and the restart reloads the
    // addresses and counter itself (:473-488) — it is not a LOAD, and only
    // LOAD (:654), CONTINUE (:671), 0x8B (:691) and RESET (:639) set the flag
    // back to '1'. The DMA never passes IDLE (:265), so atleastone stays '1'
    // (:412). Status after each of two passes: 0b00_0_1101_1 = 0x1B.
    {
        fresh(dma);
        g_mem[0x8000] = 0x91; g_mem[0x8001] = 0x92;
        zxn(dma, 0xA2);
        program_mem_to_mem_AB(dma, 0x8000, 0x9000, 2);
        dma.execute_burst(2);                  // pass 1 + restart
        uint8_t s1 = read_status(dma);
        dma.execute_burst(2);                  // pass 2 + restart
        uint8_t s2 = read_status(dma);
        check("16.7", "Auto-restart: status keeps end-of-block (0x1B) across passes",
              s1 == 0x1B && s2 == 0x1B && dma.state() == Dma::State::TRANSFERRING,
              fmt("s1=0x%02X s2=0x%02X  VHDL dma.vhd:471, :473-488, :412",
                  s1, s2));
    }
}

// ══════════════════════════════════════════════════════════════════════
// Group 17 — Status register and read sequence
// VHDL dma.vhd:902 status byte layout, :691-692 reinit, :638-645 hard reset,
// :239 read mask reset default, :859-861 mask programming.
// Layout: [7:6]=00, [5]=endofblock_n, [4:1]=1101, [0]=atleastone
// Idle: 0b00_1_1101_0 = 0x3A.  Mid-block: 0b00_1_1101_1 = 0x3B.
// After a full block, back in IDLE: 0b00_0_1101_0 = 0x1A — FINISH_DMA set
// endofblock_n to '0' (:471) and IDLE clears atleastone on every clock (:265)
// (GH #300). Only an auto-restarting transfer, which never reaches IDLE,
// shows 0x1B (16.7).
// ══════════════════════════════════════════════════════════════════════

void group17_status() {
    set_group("G17 Status/Readback");
    Dma dma;

    // 17.1 Status byte format: fixed middle nibble is 1101.
    {
        fresh(dma);
        zxn(dma, 0xBF);
        uint8_t s = dma.read(false);
        check("17.1", "Status bits [4:1] = 1101",
              (s & 0x1E) == 0x1A,
              fmt("status=0x%02X middle_nibble=0x%02X  VHDL dma.vhd:902",
                  s, s & 0x1E));
    }

    // 17.2 End-of-block flag is clear initially (bit5=1 = NOT ended).
    {
        fresh(dma);
        zxn(dma, 0xBF);
        uint8_t s = dma.read(false);
        check("17.2", "Initial endofblock_n = 1 (bit5 set)",
              (s & 0x20) == 0x20,
              fmt("status=0x%02X  VHDL dma.vhd:242", s));
    }

    // 17.3 End-of-block set after full transfer (bit5=0).
    {
        fresh(dma);
        g_mem[0x8000] = 0x11;
        program_mem_to_mem_AB(dma, 0x8000, 0x9000, 1);
        run_to_idle(dma);
        zxn(dma, 0xBF);
        uint8_t s = dma.read(false);
        check("17.3", "After block: endofblock_n = 0 (bit5 clear)",
              (s & 0x20) == 0x00,
              fmt("status=0x%02X  VHDL dma.vhd:471", s));
    }

    // 17.4 At-least-one flag: set by TRANSFERING_WRITE_4 (dma.vhd:412) and
    // visible while the block is still running. A burst with a prescaler
    // stops after the first byte to wait (:423-425), with the transfer still
    // live, so the status is 0b00_1_1101_1 = 0x3B. (Once the DMA is back in
    // IDLE the flag is cleared again — 17.11.)
    {
        fresh(dma);
        g_mem[0x8000] = 0x22;
        program_burst_prescaled(dma, 0x8000, 0x9000, 4, 0x08, false);
        int n = dma.execute_burst(1000);
        uint8_t s = read_status(dma);
        check("17.4", "Mid-block, after the first byte: atleastone = 1 (0x3B)",
              n == 1 && dma.state() == Dma::State::TRANSFERRING && s == 0x3B,
              fmt("n=%d status=0x%02X  VHDL dma.vhd:412, :423-425", n, s));
    }

    // 17.5 Status cleared by 0x8B reinit (status = 0x3A).
    {
        fresh(dma);
        g_mem[0x8000] = 0x33;
        program_mem_to_mem_AB(dma, 0x8000, 0x9000, 1);
        run_to_idle(dma);
        zxn(dma, 0x8B);
        zxn(dma, 0xBF);
        uint8_t s = dma.read(false);
        check("17.5", "0x8B reinit: status = 0x3A",
              s == 0x3A,
              fmt("status=0x%02X  VHDL dma.vhd:691-692", s));
    }

    // 17.6 Status cleared by 0xC3 hard reset.
    {
        fresh(dma);
        g_mem[0x8000] = 0x44;
        program_mem_to_mem_AB(dma, 0x8000, 0x9000, 1);
        run_to_idle(dma);
        zxn(dma, 0xC3);
        zxn(dma, 0xBF);
        uint8_t s = dma.read(false);
        check("17.6", "0xC3 reset: status = 0x3A",
              s == 0x3A,
              fmt("status=0x%02X  VHDL dma.vhd:638-641", s));
    }

    // 17.7 Default read mask after reset = "01111111" = 0x7F.
    // Observable: the read sequence after ENABLE/LOAD rotates through
    // all 7 fields once before wrapping.
    {
        fresh(dma);
        zxn(dma, 0x7D);
        zxn(dma, 0x34); zxn(dma, 0x12);
        zxn(dma, 0x08); zxn(dma, 0x00);
        zxn(dma, 0xAD);
        zxn(dma, 0x78); zxn(dma, 0x56);
        zxn(dma, 0xCF);
        zxn(dma, 0xA7);                  // init read sequence
        uint8_t v[8];
        for (int i = 0; i < 8; ++i) v[i] = dma.read(false);
        // Expected sequence: status, cnt_lo, cnt_hi, pA_lo, pA_hi, pB_lo, pB_hi,
        // then wrap back to status.
        bool ok = v[0] == 0x3A && v[1] == 0x00 && v[2] == 0x00 &&
                  v[3] == 0x34 && v[4] == 0x12 && v[5] == 0x78 && v[6] == 0x56 &&
                  v[7] == v[0];
        check("17.7", "Default mask 0x7F: 7-field cycle then wrap",
              ok,
              fmt("v=[%02X %02X %02X %02X %02X %02X %02X %02X]  VHDL dma.vhd:239",
                  v[0],v[1],v[2],v[3],v[4],v[5],v[6],v[7]));
    }

    // 17.8 Read sequence cycles through mask (default 0x7F): 7 reads all
    // distinct fields when addresses are unique.
    {
        fresh(dma);
        zxn(dma, 0x7D);
        zxn(dma, 0x11); zxn(dma, 0x22);
        zxn(dma, 0x08); zxn(dma, 0x00);
        zxn(dma, 0xAD);
        zxn(dma, 0x33); zxn(dma, 0x44);
        zxn(dma, 0xCF);
        zxn(dma, 0xA7);
        uint8_t v[7];
        for (int i = 0; i < 7; ++i) v[i] = dma.read(false);
        check("17.8", "Read sequence advances mask bits 0..6 in order",
              v[1] == 0x00 && v[2] == 0x00 &&
              v[3] == 0x11 && v[4] == 0x22 &&
              v[5] == 0x33 && v[6] == 0x44,
              fmt("v=[%02X %02X %02X %02X %02X %02X %02X]  VHDL dma.vhd:902-922",
                  v[0],v[1],v[2],v[3],v[4],v[5],v[6]));
    }

    // 17.9 Custom read mask (status + counter only): 3 reads then wrap.
    {
        fresh(dma);
        zxn(dma, 0xBB);
        zxn(dma, 0x07);                  // bits 0,1,2
        zxn(dma, 0xA7);
        uint8_t a = dma.read(false);          // status
        uint8_t b = dma.read(false);          // counter LO
        uint8_t c = dma.read(false);          // counter HI
        uint8_t d = dma.read(false);          // wrap to status
        check("17.9", "Mask 0x07: 3 fields (status, cnt LO/HI) then wrap",
              a == 0x3A && b == 0x00 && c == 0x00 && d == a,
              fmt("[a=%02X b=%02X c=%02X d=%02X]  VHDL dma.vhd:696-717",
                  a, b, c, d));
    }

    // 17.10 Read sequence wraps after last enabled field.
    {
        fresh(dma);
        zxn(dma, 0xBB);
        zxn(dma, 0x41);                  // bits 0 and 6 = status + portB HI
        zxn(dma, 0x7D);
        zxn(dma, 0x00); zxn(dma, 0x00);
        zxn(dma, 0x01); zxn(dma, 0x00);
        zxn(dma, 0xAD);
        zxn(dma, 0x00); zxn(dma, 0xEE);
        zxn(dma, 0xCF);
        zxn(dma, 0xA7);
        uint8_t s1 = dma.read(false);         // status
        uint8_t pbh = dma.read(false);        // portB HI = 0xEE
        uint8_t s2 = dma.read(false);         // wrap to status
        check("17.10", "Mask with two bits: wraps after last enabled field",
              s1 == 0x3A && pbh == 0xEE && s2 == 0x3A,
              fmt("[s1=%02X pbh=%02X s2=%02X]  VHDL dma.vhd:919-922",
                  s1, pbh, s2));
    }

    // 17.11 After a completed block the status reads 0x1A (GH #300):
    // FINISH_DMA sets endofblock_n <= '0' (dma.vhd:471) and, with no
    // auto-restart, goes to IDLE (:493-494), which clears status_atleastone
    // on every clock (:265).
    {
        fresh(dma);
        g_mem[0x8000] = 0x33;
        program_mem_to_mem_AB(dma, 0x8000, 0x9000, 1);
        run_to_idle(dma);
        uint8_t s = read_status(dma);
        check("17.11", "After a completed block (IDLE): status = 0x1A",
              dma.state() == Dma::State::IDLE && s == 0x1A,
              fmt("status=0x%02X  VHDL dma.vhd:471, :493-494, :265", s));
    }

    // 17.12 R6 DISABLE (0x83) mid-block puts the DMA in IDLE (dma.vhd:727-
    // 728), which clears atleastone (:265); endofblock_n is untouched, so the
    // status goes from 0x3B back to 0x3A (GH #300).
    {
        fresh(dma);
        g_mem[0x8000] = 0x44;
        program_burst_prescaled(dma, 0x8000, 0x9000, 4, 0x08, false);
        dma.execute_burst(1000);               // one byte, then the wait
        uint8_t before = read_status(dma);
        zxn(dma, 0x83);                        // DISABLE
        uint8_t after = read_status(dma);
        check("17.12", "DISABLE mid-block: IDLE clears atleastone (0x3B -> 0x3A)",
              before == 0x3B && after == 0x3A,
              fmt("before=0x%02X after=0x%02X  VHDL dma.vhd:727-728, :265",
                  before, after));
    }

    // 17.13 R6 ENABLE (0x87) only moves the FSM to START_DMA (dma.vhd:724-725);
    // it does not touch status_atleastone, which only IDLE (:265), 0x8B (:692)
    // and RESET (:640) clear. Re-enabled mid-block, the status stays 0x3B
    // (GH #300).
    {
        fresh(dma);
        g_mem[0x8000] = 0x55;
        program_burst_prescaled(dma, 0x8000, 0x9000, 4, 0x08, false);
        dma.execute_burst(1000);               // one byte, then the wait
        uint8_t before = read_status(dma);
        zxn(dma, 0x87);                        // ENABLE again
        uint8_t after = read_status(dma);
        check("17.13", "ENABLE (0x87) mid-block keeps atleastone (0x3B -> 0x3B)",
              before == 0x3B && after == 0x3B,
              fmt("before=0x%02X after=0x%02X  VHDL dma.vhd:724-725, :265",
                  before, after));
    }

    // 17.14 The same for R3 with bit 6 set (dma.vhd:578-580): START_DMA only.
    {
        fresh(dma);
        g_mem[0x8000] = 0x66;
        program_burst_prescaled(dma, 0x8000, 0x9000, 4, 0x08, false);
        dma.execute_burst(1000);
        uint8_t before = read_status(dma);
        zxn(dma, 0xC0);                        // R3: dma_en = 1, nothing follows
        uint8_t after = read_status(dma);
        check("17.14", "R3 enable mid-block keeps atleastone (0x3B -> 0x3B)",
              before == 0x3B && after == 0x3B,
              fmt("before=0x%02X after=0x%02X  VHDL dma.vhd:578-580, :265",
                  before, after));
    }
}

// ══════════════════════════════════════════════════════════════════════
// Group 18 — Read sequence fields
// VHDL dma.vhd:902 (status), :933 (counter LO), :935-947 (advancement),
// and per-direction src/dest mapping driven by R0_dir_AtoB_s.
// ══════════════════════════════════════════════════════════════════════

void group18_read_fields() {
    set_group("G18 Read Fields");
    Dma dma;

    auto program_and_init = [&](bool z80_mode, uint16_t pa, uint16_t pb,
                                 bool a_to_b) {
        fresh(dma);
        auto wr = z80_mode ? z80 : zxn;
        wr(dma, a_to_b ? 0x7D : 0x79);
        wr(dma, pa & 0xFF);
        wr(dma, (pa >> 8) & 0xFF);
        wr(dma, 0x01); wr(dma, 0x00);
        wr(dma, 0x14); wr(dma, 0x10);
        wr(dma, 0xAD);
        wr(dma, pb & 0xFF);
        wr(dma, (pb >> 8) & 0xFF);
        wr(dma, 0xCF);                   // LOAD
        wr(dma, 0xA7);                   // init read sequence
    };

    // 18.1 Read status byte.
    {
        program_and_init(false, 0x1234, 0x5678, true);
        // The sequence starts at mask bit 0 = STATUS.
        uint8_t s = dma.read(false);
        check("18.1", "Read field: status byte",
              s == 0x3A,
              fmt("status=0x%02X  VHDL dma.vhd:902", s));
    }

    // 18.2 Read counter LO.
    {
        program_and_init(false, 0x1234, 0x5678, true);
        dma.read(false);                      // consume status
        uint8_t lo = dma.read(false);
        check("18.2", "Read field: counter LO = 0x00 (ZXN just LOADed)",
              lo == 0x00,
              fmt("cnt_lo=0x%02X  VHDL dma.vhd:933", lo));
    }

    // 18.3 Read counter HI.
    {
        program_and_init(false, 0x1234, 0x5678, true);
        dma.read(false); dma.read(false);          // consume status, cnt_lo
        uint8_t hi = dma.read(false);
        check("18.3", "Read field: counter HI = 0x00 (ZXN just LOADed)",
              hi == 0x00,
              fmt("cnt_hi=0x%02X  VHDL dma.vhd:935", hi));
    }

    // 18.4 Read port A LO when A->B (= dma_src_s LO).
    // VHDL dma.vhd:910-912 uses R0_dir_AtoB_s to select src vs dest.
    {
        program_and_init(false, 0x1234, 0x5678, true);
        for (int i = 0; i < 3; ++i) dma.read(false);
        uint8_t pa_lo = dma.read(false);
        check("18.4", "Read field: portA LO = src LO (0x34) under A->B",
              pa_lo == 0x34,
              fmt("pA_lo=0x%02X  VHDL dma.vhd:910-912", pa_lo));
    }

    // 18.5 Read port A HI when A->B.
    {
        program_and_init(false, 0x1234, 0x5678, true);
        for (int i = 0; i < 4; ++i) dma.read(false);
        uint8_t pa_hi = dma.read(false);
        check("18.5", "Read field: portA HI = src HI (0x12) under A->B",
              pa_hi == 0x12,
              fmt("pA_hi=0x%02X  VHDL dma.vhd:913-915", pa_hi));
    }

    // 18.6 Read port B LO when A->B.
    {
        program_and_init(false, 0x1234, 0x5678, true);
        for (int i = 0; i < 5; ++i) dma.read(false);
        uint8_t pb_lo = dma.read(false);
        check("18.6", "Read field: portB LO = dst LO (0x78) under A->B",
              pb_lo == 0x78,
              fmt("pB_lo=0x%02X  VHDL dma.vhd:916-918", pb_lo));
    }

    // 18.7 Read port B HI when A->B.
    {
        program_and_init(false, 0x1234, 0x5678, true);
        for (int i = 0; i < 6; ++i) dma.read(false);
        uint8_t pb_hi = dma.read(false);
        check("18.7", "Read field: portB HI = dst HI (0x56) under A->B",
              pb_hi == 0x56,
              fmt("pB_hi=0x%02X  VHDL dma.vhd:919-921", pb_hi));
    }

    // 18.8 Under B->A the port A/B readback swaps: portA reads dma_dest_s,
    // portB reads dma_src_s.  VHDL dma.vhd:910-921 check R0_dir_AtoB_s.
    {
        program_and_init(false, 0x1234, 0x5678, false);  // B->A
        // src = portB = 0x5678; dst = portA = 0x1234
        for (int i = 0; i < 3; ++i) dma.read(false);
        uint8_t pa_lo = dma.read(false);      // should be dst LO = 0x34
        uint8_t pa_hi = dma.read(false);      // dst HI = 0x12
        uint8_t pb_lo = dma.read(false);      // src LO = 0x78
        uint8_t pb_hi = dma.read(false);      // src HI = 0x56
        check("18.8", "B->A: portA reads dst, portB reads src",
              pa_lo == 0x34 && pa_hi == 0x12 && pb_lo == 0x78 && pb_hi == 0x56,
              fmt("[pA=%02X%02X pB=%02X%02X]  VHDL dma.vhd:910-921",
                  pa_hi, pa_lo, pb_hi, pb_lo));
    }
}

// ══════════════════════════════════════════════════════════════════════
// Group 19 — Reset behaviour
// VHDL dma.vhd:213-242 (hard reset block), :638-645 (0xC3 soft reset).
// ══════════════════════════════════════════════════════════════════════

void group19_reset() {
    set_group("G19 Reset");
    Dma dma;

    // 19.1 Hardware reset: state=IDLE, mode=continuous, counter=0,
    //      src/dst/block_len = 0, read_mask=0x7F, inc+inc.
    // VHDL dma.vhd:213-242.
    {
        fresh(dma);
        bool ok = dma.state() == Dma::State::IDLE &&
                  dma.transfer_mode() == Dma::TransferMode::CONTINUOUS &&
                  dma.src_addr_mode() == Dma::AddrMode::INCREMENT &&
                  dma.dst_addr_mode() == Dma::AddrMode::INCREMENT &&
                  dma.counter() == 0 &&
                  dma.block_length() == 0 &&
                  dma.src_addr() == 0 && dma.dst_addr() == 0;
        check("19.1", "Hardware reset defaults",
              ok,
              fmt("state=%d mode=%d src_m=%d dst_m=%d cnt=%u bl=%u "
                  "src=0x%04X dst=0x%04X  VHDL dma.vhd:213-242",
                  (int)dma.state(), (int)dma.transfer_mode(),
                  (int)dma.src_addr_mode(), (int)dma.dst_addr_mode(),
                  dma.counter(), dma.block_length(),
                  dma.src_addr(), dma.dst_addr()));
    }

    // 19.2 Soft reset (0xC3) puts state=IDLE and clears status.
    // VHDL dma.vhd:638-641.
    {
        fresh(dma);
        zxn(dma, 0x87);                  // ENABLE
        zxn(dma, 0xC3);
        zxn(dma, 0xBF);
        uint8_t s = dma.read(false);
        check("19.2", "0xC3 soft reset: state=IDLE and status=0x3A",
              dma.state() == Dma::State::IDLE && s == 0x3A,
              fmt("state=%d status=0x%02X  VHDL dma.vhd:638-641",
                  (int)dma.state(), s));
    }

    // 19.3 0xC3 does NOT reset R0 port A start address nor R4 port B start
    // address.  VHDL dma.vhd:638-645 lists the reset signals — port A/B
    // start address registers are absent from that list.
    {
        fresh(dma);
        zxn(dma, 0x7D);
        zxn(dma, 0x34); zxn(dma, 0x12);
        zxn(dma, 0x08); zxn(dma, 0x00);
        zxn(dma, 0xAD);
        zxn(dma, 0x78); zxn(dma, 0x56);
        zxn(dma, 0xC3);
        zxn(dma, 0xCF);                  // LOAD reveals preserved start regs
        check("19.3", "0xC3 preserves R0 and R4 start addresses",
              dma.src_addr() == 0x1234 && dma.dst_addr() == 0x5678,
              fmt("src=0x%04X dst=0x%04X  VHDL dma.vhd:638-645",
                  dma.src_addr(), dma.dst_addr()));
    }

    // 19.4 0xC3 resets both port timings to "01".  VHDL dma.vhd:641-642.
    {
        fresh(dma);
        zxn(dma, 0x54); zxn(dma, 0x02);  // port A timing = 10
        zxn(dma, 0x40); zxn(dma, 0x02);  // port B timing = 10
        zxn(dma, 0xC3);                  // soft reset
        check("19.4", "0xC3 resets both port timings to 01",
              dma.port_a_timing() == 0x01 && dma.port_b_timing() == 0x01,
              fmt("A=0x%02X B=0x%02X  VHDL dma.vhd:641-642",
                  dma.port_a_timing(), dma.port_b_timing()));
    }

    // 19.5 0xC3 resets prescaler to 0x00.  Only indirectly observable via
    // continuous-mode runs-to-IDLE behaviour (row 4.8).
    {
        fresh(dma);
        // Arm prescaler to a large value, then soft reset and confirm a
        // subsequent transfer completes in one execute_burst (prescaler=0).
        zxn(dma, 0x50); zxn(dma, 0x21); zxn(dma, 0xFF);
        zxn(dma, 0xC3);
        for (int i = 0; i < 4; ++i) g_mem[0x8000 + i] = static_cast<uint8_t>(i);
        program_mem_to_mem_AB(dma, 0x8000, 0x9000, 4);
        int n = dma.execute_burst(1000);
        check("19.5", "0xC3 resets prescaler: transfer runs to IDLE in one burst",
              n == 4 && dma.state() == Dma::State::IDLE,
              fmt("n=%d state=%d  VHDL dma.vhd:643", n, (int)dma.state()));
    }

    // 19.6 0xC3 resets auto-restart to 0.  Observable: after soft reset,
    // a transfer ends at IDLE (no restart loop).
    {
        fresh(dma);
        zxn(dma, 0xA2);                  // enable auto-restart
        zxn(dma, 0xC3);                  // reset
        for (int i = 0; i < 2; ++i) g_mem[0x8000 + i] = static_cast<uint8_t>(i);
        program_mem_to_mem_AB(dma, 0x8000, 0x9000, 2);
        run_to_idle(dma);
        check("19.6", "0xC3 clears auto-restart: transfer ends at IDLE",
              dma.state() == Dma::State::IDLE,
              fmt("state=%d  VHDL dma.vhd:645", (int)dma.state()));
    }
}

// ══════════════════════════════════════════════════════════════════════
// Group 20 — DMA delay and interrupt integration
// VHDL dma.vhd:267-281 (dma_delay_i gate in START_DMA), zxnext.vhd nextreg
// 0xCC/0xCD/0xCE wiring for IM2 DMA.  None of these are exposed on Dma.
// ══════════════════════════════════════════════════════════════════════

void group20_dma_delay() {
    set_group("G20 DMA Delay");
    Dma dma;

    // 20.1 dma_delay_i asserted at START_DMA blocks the transfer
    // (VHDL dma.vhd:269).  Observable: n=0 transfers with delay set.
    {
        fresh(dma);
        g_mem[0x8000] = 0x81;
        dma.set_dma_delay(true);
        program_mem_to_mem_AB(dma, 0x8000, 0x9000, 4);
        int n_deferred = dma.execute_burst(4);
        dma.set_dma_delay(false);
        int n_ok = dma.execute_burst(4);
        check("20.1", "dma_delay=1 blocks START_DMA; deasserting proceeds",
              n_deferred == 0 && n_ok > 0,
              fmt("deferred=%d ok=%d  VHDL dma.vhd:269",
                  n_deferred, n_ok));
    }

    // 20.2 Mid-transfer dma_delay_i=1: DMA drops back to START_DMA and
    // releases the bus (VHDL dma.vhd:427-428).  Observable: after the
    // byte that triggered the delay, cpu_busreq_n returns to true.
    {
        fresh(dma);
        for (int i = 0; i < 4; ++i) g_mem[0x8000 + i] = static_cast<uint8_t>(0x90 + i);
        program_mem_to_mem_AB(dma, 0x8000, 0x9000, 4);
        dma.execute_burst(1);            // one byte, bus asserted
        dma.set_dma_delay(true);
        dma.execute_burst(1);            // trips mid-transfer delay
        check("20.2", "dma_delay mid-transfer: cpu_busreq_n released",
              dma.cpu_busreq_n() == true,
              fmt("busreq_n=%d  VHDL dma.vhd:427-428",
                  (int)dma.cpu_busreq_n()));
    }

    // 20.5 TRANSFERING_WRITE_4 tests the prescaler wait BEFORE dma_delay_i
    // (dma.vhd:424-428; GH #300): with a prescaler, a delay asserted during a
    // byte does not send the DMA back to START_DMA — it enters WAITING_CYCLES,
    // which in continuous mode keeps the bus (only burst releases it, :441-449),
    // and when the wait ends with the bus still held it goes to WAITING_ACK
    // (:459-460), not START_DMA, so dma_delay_i (only read in START_DMA, :269)
    // does not hold the next byte. Continuous, prescaler 1, 3 bytes; the
    // destination write raises dma_delay mid-byte.
    {
        fresh(dma);
        for (int i = 0; i < 3; ++i) g_mem[0x8000 + i] = static_cast<uint8_t>(0xD1 + i);
        dma.write_memory = [&dma](uint16_t a, uint8_t v) {
            g_mem[a] = v;
            dma.set_dma_delay(true);             // asserted before WRITE_4's test
        };
        zxn(dma, 0x7D);
        zxn(dma, 0x00); zxn(dma, 0x80);
        zxn(dma, 0x03); zxn(dma, 0x00);
        zxn(dma, 0x14);
        zxn(dma, 0x50); zxn(dma, 0x21); zxn(dma, 0x01);   // R2 + prescaler 1
        zxn(dma, 0xAD);                          // continuous, portB follows
        zxn(dma, 0x00); zxn(dma, 0x90);
        zxn(dma, 0xCF); zxn(dma, 0x87);
        int n1 = dma.execute_burst(1000);
        bool held = dma.cpu_busreq_n() == false; // WAITING_CYCLES, bus kept
        dma.set_turbo(0);
        dma.tick_burst_wait(8);                  // timer 64: hi9 2 > 1, wait over
        int n2 = dma.execute_burst(1000);        // delay still asserted
        attach_callbacks(dma);
        check("20.5", "Prescaler wait is tested before dma_delay: the bus is kept and "
              "the next byte moves",
              n1 == 1 && held && n2 == 1 && g_mem[0x9001] == 0xD2,
              fmt("n1=%d held=%d n2=%d dst1=0x%02X  VHDL dma.vhd:424-428, :441-449, "
                  ":459-460, :269", n1, (int)held, n2, g_mem[0x9001]));
    }

    // 20.3 — COVERED AT INTEGRATION TIER (not a skip).  NR 0xCC/0xCD/0xCE
    // DMA enable bit layouts + `compose_im2_dma_int_en()` 14-bit mask.
    // See test/nextreg/nextreg_integration_test.cpp group "DMA-IM2-Delay",
    // rows 20.3a..g.  Kept here as a source-level reference to the DMA
    // plan row; not executed at the Dma unit level because the register
    // handlers live in Emulator, not in Dma.

    // 20.4 — COVERED AT INTEGRATION TIER (not a skip).  im2_dma_delay
    // composition formula (im2_dma_int | (nmi & nr_cc_7) | (prev & dma_delay),
    // VHDL zxnext.vhd:2007).  See nextreg_integration_test.cpp rows 20.4a..f.
}

// ══════════════════════════════════════════════════════════════════════
// Group 21 — Timing byte effects
// VHDL dma.vhd:311-327 (read cycle count) and :363-376 (write cycle count).
// Rows 21.1-21.6 pin the mapping; 21.7-21.22 the per-byte CPU clocks that
// Dma::last_burst_tstates() accumulates (read + write cycles, +1 on a
// stretched 2-cycle read).
// ══════════════════════════════════════════════════════════════════════

void group21_timing_bytes() {
    set_group("G21 Timing Bytes");
    Dma dma;

    // 21.1-21.4 Cycle mapping from the 2-bit timing byte.  VHDL dma.vhd:
    // 313,365 (00->4), 314,366 (01->3), 315,367 (10->2), 316,368 (11->4
    // `when others`).  Program A->B so read_cycles() uses R1 (port A).
    {
        fresh(dma);
        zxn(dma, 0x05);                  // R0 dir A->B (no sub-bytes)
        zxn(dma, 0x54); zxn(dma, 0x00);  // R1 timing = 00
        check("21.1", "Timing 00 -> 4 cycles",
              dma.read_cycles() == 4,
              fmt("read_cycles=%u  VHDL dma.vhd:313", dma.read_cycles()));
    }
    {
        fresh(dma);
        zxn(dma, 0x05);
        zxn(dma, 0x54); zxn(dma, 0x01);
        check("21.2", "Timing 01 -> 3 cycles",
              dma.read_cycles() == 3,
              fmt("read_cycles=%u  VHDL dma.vhd:314", dma.read_cycles()));
    }
    {
        fresh(dma);
        zxn(dma, 0x05);
        zxn(dma, 0x54); zxn(dma, 0x02);
        check("21.3", "Timing 10 -> 2 cycles",
              dma.read_cycles() == 2,
              fmt("read_cycles=%u  VHDL dma.vhd:315", dma.read_cycles()));
    }
    {
        fresh(dma);
        zxn(dma, 0x05);
        zxn(dma, 0x54); zxn(dma, 0x03);
        check("21.4", "Timing 11 -> 4 cycles (when others)",
              dma.read_cycles() == 4,
              fmt("read_cycles=%u  VHDL dma.vhd:316", dma.read_cycles()));
    }

    // 21.5 A->B uses R1 for read; B->A uses R2.  VHDL dma.vhd:311 vs :319.
    {
        fresh(dma);
        // A->B: R1 timing 10 (2-cyc), R2 timing 00 (4-cyc).  read should be 2.
        zxn(dma, 0x05);
        zxn(dma, 0x54); zxn(dma, 0x02);  // R1 = 10
        zxn(dma, 0x40); zxn(dma, 0x00);  // R2 = 00
        uint8_t ab_read = dma.read_cycles();
        // B->A: R1 timing 10, R2 timing 00.  read should be 4 (R2 selected).
        zxn(dma, 0x01);                  // R0 dir B->A (bit2=0, bit0=1)
        uint8_t ba_read = dma.read_cycles();
        check("21.5", "Read timing selects R1 (A->B) vs R2 (B->A)",
              ab_read == 2 && ba_read == 4,
              fmt("ab=%u ba=%u  VHDL dma.vhd:311 vs :319", ab_read, ba_read));
    }

    // 21.6 A->B uses R2 for write; B->A uses R1.  VHDL dma.vhd:371 vs :364.
    {
        fresh(dma);
        zxn(dma, 0x05);
        zxn(dma, 0x54); zxn(dma, 0x02);  // R1 = 10
        zxn(dma, 0x40); zxn(dma, 0x00);  // R2 = 00
        uint8_t ab_write = dma.write_cycles();  // A->B uses R2 = 00 -> 4
        zxn(dma, 0x01);                         // B->A
        uint8_t ba_write = dma.write_cycles();  // B->A uses R1 = 10 -> 2
        check("21.6", "Write timing selects R2 (A->B) vs R1 (B->A)",
              ab_write == 4 && ba_write == 2,
              fmt("ab=%u ba=%u  VHDL dma.vhd:371 vs :364",
                  ab_write, ba_write));
    }

    // 21.7-21.22 The CPU clocks of a burst: per byte the read cycles (source
    // port's timing) + the write cycles (destination's), +1 on a 2-cycle
    // memory read the 28 MHz wait stretches. VHDL dma.vhd:307-342 (read
    // 4/3/2/4 clocks by timing "00"/"01"/"10"/"11"), :359-405 (write), :407-436
    // (WRITE_4 -> READ_1, no idle clock), :140-145 (wait_n_s), zxnext.vhd:
    // 3161-3181 (sram_wait_n pulse).
    {
        fresh(dma);
        g21_program(dma, -1, -1);
        const int n = dma.execute_burst(16);
        check("21.7", "Reset timings (3+3): 8 bytes take 48 CPU clocks",
              n == 8 && dma.last_burst_tstates() == 48,
              fmt("n=%d t=%u want 48  VHDL dma.vhd:233-234,307-436", n,
                  dma.last_burst_tstates()));
    }
    {
        fresh(dma);
        g21_program(dma, 0x00, 0x00);
        const int n = dma.execute_burst(16);
        check("21.8", "Timing 00/00 (4+4): 8 bytes take 64 CPU clocks",
              n == 8 && dma.last_burst_tstates() == 64,
              fmt("n=%d t=%u want 64  VHDL dma.vhd:313,365", n,
                  dma.last_burst_tstates()));
    }
    {
        fresh(dma);
        g21_program(dma, 0x02, 0x02);
        const int n = dma.execute_burst(16);
        check("21.9", "Timing 10/10 (2+2): 8 bytes take 32 CPU clocks",
              n == 8 && dma.last_burst_tstates() == 32,
              fmt("n=%d t=%u want 32  VHDL dma.vhd:315,367", n,
                  dma.last_burst_tstates()));
    }
    {
        fresh(dma);
        g21_program(dma, 0x03, 0x03);
        const int n = dma.execute_burst(16);
        check("21.10", "Timing 11/11 (others -> 4+4): 8 bytes take 64 CPU clocks",
              n == 8 && dma.last_burst_tstates() == 64,
              fmt("n=%d t=%u want 64  VHDL dma.vhd:316,368", n,
                  dma.last_burst_tstates()));
    }
    {
        // A->B: read A "10" (2) stretched to 3, write B "00" (4): 8 x 7.
        fresh(dma);
        int calls_ab = 0;
        dma.read_mem_wait_tstates = [&calls_ab](uint16_t) -> uint8_t { ++calls_ab; return 1; };
        g21_program(dma, 0x02, 0x00);
        const int n1 = dma.execute_burst(16);
        const uint32_t t_ab = dma.last_burst_tstates();
        const uint32_t w_ab = dma.last_burst_read_wait_tstates();
        // B->A on a fresh Dma, same registers: read B "00" (4, no stretch),
        // write A "10" (2): 8 x 6.
        fresh(dma);
        int calls_ba = 0;
        dma.read_mem_wait_tstates = [&calls_ba](uint16_t) -> uint8_t { ++calls_ba; return 1; };
        g21_program(dma, 0x02, 0x00, false);
        const int n2 = dma.execute_burst(16);
        check("21.11",
              "Stretch follows the SOURCE port's read length: A->B reads "
              "2-cycle (8 x (2+1+4) = 56, 8 waits), B->A reads 4-cycle "
              "(8 x (4+2) = 48, hook never consulted)",
              n1 == 8 && n2 == 8 && t_ab == 56 && w_ab == 8 && calls_ab == 8
                  && dma.last_burst_tstates() == 48
                  && dma.last_burst_read_wait_tstates() == 0 && calls_ba == 0,
              fmt("ab t=%u w=%u calls=%d; ba t=%u w=%u calls=%d  VHDL dma.vhd:"
                  "307-342,140-145", t_ab, w_ab, calls_ab,
                  dma.last_burst_tstates(), dma.last_burst_read_wait_tstates(),
                  calls_ba));
    }
    {
        fresh(dma);
        int calls = 0;
        dma.read_mem_wait_tstates = [&calls](uint16_t) -> uint8_t { ++calls; return 1; };
        g21_program(dma, -1, -1);
        const int n = dma.execute_burst(16);
        check("21.12",
              "3-cycle read: the wait pulse is gone when READ_4 checks it, "
              "no stretch: 48 clocks, 0 waits, hook not consulted",
              n == 8 && dma.last_burst_tstates() == 48
                  && dma.last_burst_read_wait_tstates() == 0 && calls == 0,
              fmt("n=%d t=%u w=%u calls=%d  VHDL dma.vhd:140-145,337-342,"
                  "zxnext.vhd:3171-3181", n, dma.last_burst_tstates(),
                  dma.last_burst_read_wait_tstates(), calls));
    }
    {
        fresh(dma);
        int calls = 0;
        dma.read_mem_wait_tstates = [&calls](uint16_t) -> uint8_t { ++calls; return 1; };
        g21_program(dma, 0x00, -1);
        const int n = dma.execute_burst(16);
        check("21.13",
              "4-cycle read (timing 00): no stretch: 8 x (4+3) = 56 clocks, "
              "0 waits, hook not consulted",
              n == 8 && dma.last_burst_tstates() == 56
                  && dma.last_burst_read_wait_tstates() == 0 && calls == 0,
              fmt("n=%d t=%u w=%u calls=%d  VHDL dma.vhd:140-145,337-342", n,
                  dma.last_burst_tstates(),
                  dma.last_burst_read_wait_tstates(), calls));
    }
    {
        fresh(dma);
        dma.read_mem_wait_tstates = [](uint16_t) -> uint8_t { return 1; };
        g21_program(dma, 0x02, 0x02);
        const int n = dma.execute_burst(16);
        check("21.14",
              "2+2 timing with the wait: every read stretches, 8 x (2+1+2) = "
              "40 clocks, 8 waits",
              n == 8 && dma.last_burst_tstates() == 40
                  && dma.last_burst_read_wait_tstates() == 8,
              fmt("n=%d t=%u w=%u  VHDL dma.vhd:140-145,337-342", n,
                  dma.last_burst_tstates(),
                  dma.last_burst_read_wait_tstates()));
    }
    {
        fresh(dma);
        int calls = 0;
        dma.read_mem_wait_tstates = [&calls](uint16_t) -> uint8_t { ++calls; return 1; };
        zxn(dma, 0x7D);
        zxn(dma, 0x30); zxn(dma, 0x00);    // port A (I/O) = 0x0030
        zxn(dma, 0x08); zxn(dma, 0x00);    // len 8
        zxn(dma, 0x6C); zxn(dma, 0x02);    // R1: I/O, fixed, timing "10"
        zxn(dma, 0x50); zxn(dma, 0x02);    // R2: memory, inc, timing "10"
        zxn(dma, 0xAD);
        zxn(dma, 0x00); zxn(dma, 0x90);
        zxn(dma, 0xCF); zxn(dma, 0x87);
        const int n = dma.execute_burst(16);
        check("21.15",
              "I/O source with 2-cycle read: IORQ, no sram_req, no stretch: "
              "8 x (2+2) = 32 clocks, hook not consulted",
              n == 8 && dma.last_burst_tstates() == 32
                  && dma.last_burst_read_wait_tstates() == 0 && calls == 0,
              fmt("n=%d t=%u w=%u calls=%d  VHDL zxnext.vhd:3144", n,
                  dma.last_burst_tstates(),
                  dma.last_burst_read_wait_tstates(), calls));
    }
    {
        fresh(dma);
        program_burst_prescaled(dma, 0x8000, 0x9000, 8, 0x01, false);
        const int n1 = dma.execute_burst(16);
        const uint32_t t1 = dma.last_burst_tstates();
        const int n2 = dma.execute_burst(16);
        check("21.16",
              "Burst mode: the first call moves one byte (6 clocks); the "
              "next call, still in the prescaler wait, moves none and its "
              "clocks are 0 (reset per call)",
              n1 == 1 && t1 == 6 && n2 == 0 && dma.last_burst_tstates() == 0,
              fmt("n1=%d t1=%u n2=%d t2=%u  VHDL dma.vhd:407-436,451-461",
                  n1, t1, n2, dma.last_burst_tstates()));
    }
    {
        fresh(dma);
        g21_program(dma, -1, -1, true, 4, true);
        const int n = run_to_idle(dma);
        check("21.17",
              "Z80 mode, length 4: 5 bytes (counter from -1), 5 x 6 = 30 clocks",
              n == 5 && dma.last_burst_tstates() == 30,
              fmt("n=%d t=%u want 30  VHDL dma.vhd:426,666-667", n,
                  dma.last_burst_tstates()));
    }
    {
        // A restored state can hold any byte in a timing field (2 bits
        // meaningful): the cost uses the masked 2 bits, never the byte.
        Dma probe;
        const std::vector<uint8_t> a0 = g21_saved(probe, 0x00, 0x00);
        const std::vector<uint8_t> a2 = g21_saved(probe, 0x02, 0x00);
        const std::vector<uint8_t> b2 = g21_saved(probe, 0x00, 0x02);
        size_t ia = 0, ib = 0;
        int da = 0, db = 0;
        for (size_t i = 0; i < a0.size() && i < a2.size() && i < b2.size(); ++i) {
            if (a0[i] != a2[i]) { ia = i; ++da; }
            if (a0[i] != b2[i]) { ib = i; ++db; }
        }
        bool found = a0.size() == a2.size() && a0.size() == b2.size()
                     && da == 1 && db == 1;
        uint32_t t = 0;
        bool no_oob = false;
        int n = 0;
        if (found) {
            std::vector<uint8_t> hostile = a0;
            hostile[ia] = 0xFE;      // port A timing: low 2 bits "10" -> 2
            hostile[ib] = 0xFF;      // port B timing: low 2 bits "11" -> 4
            Dma d2;
            fresh(d2);
            StateReader r(hostile.data(), hostile.size());
            d2.load_state(r);
            no_oob = !r.out_of_bounds();
            zxn(d2, 0x87);
            n = d2.execute_burst(16);
            t = d2.last_burst_tstates();
        }
        check("21.18",
              "Restored state with out-of-range timing bytes (0xFE, 0xFF): "
              "cost from the 2-bit fields, 8 x (2+4) = 48 clocks",
              found && no_oob && n == 8 && t == 48,
              fmt("found=%d (da=%d db=%d) oob=%d n=%d t=%u want 48  VHDL "
                  "dma.vhd:313-316,365-368", (int)found, da, db, (int)!no_oob,
                  n, t));
    }
    {
        fresh(dma);
        std::vector<uint32_t> at_write;
        dma.read_mem_wait_tstates = [](uint16_t) -> uint8_t { return 1; };
        dma.write_io = [&at_write, &dma](uint16_t, uint8_t) {
            at_write.push_back(dma.last_burst_tstates());
        };
        zxn(dma, 0x7D);
        zxn(dma, 0x00); zxn(dma, 0x80);
        zxn(dma, 0x08); zxn(dma, 0x00);
        zxn(dma, 0x54); zxn(dma, 0x02);    // R1: memory, inc, "10"
        zxn(dma, 0x28);                    // R2: I/O, fixed, reset "01"
        zxn(dma, 0xAD);
        zxn(dma, 0x30); zxn(dma, 0x00);
        zxn(dma, 0xCF); zxn(dma, 0x87);
        const int n = dma.execute_burst(16);
        bool ok = at_write.size() == 8;
        for (size_t i = 0; ok && i < at_write.size(); ++i)
            ok = at_write[i] == 6 * i + 3;
        check("21.19",
              "A write callback sees the clocks up to the start of ITS write "
              "cycle: byte i at 6i+3 (read 2+1, then write 3), final 48",
              n == 8 && ok && dma.last_burst_tstates() == 48,
              fmt("n=%d first=%u last=%u total=%u  VHDL dma.vhd:359,407-436",
                  n, at_write.empty() ? 0 : at_write.front(),
                  at_write.empty() ? 0 : at_write.back(),
                  dma.last_burst_tstates()));
    }
    // 21.20-21.22: the production step charges exactly the burst's clocks.
    {
        Emulator emu;
        EmulatorConfig cfg;
        cfg.type = MachineType::ZXN_ISSUE2;
        cfg.rewind_buffer_frames = 0;
        if (!emu.init(cfg)) {
            check("21.20", "Emulator::init failed (Next machine)", false,
                  "init returned false");
        } else {
            g23_set_speed(emu, 3);
            emu.nextreg().write(0x54, 0x20);   // slot 4 -> plain SRAM page
            for (int i = 0; i < 8; ++i)
                emu.mmu().write(static_cast<uint16_t>(0x8000 + i),
                                static_cast<uint8_t>(0x30 + i));
            const int t = g23_run_dma_step(emu, 0x8000, 0x9000, 8, -1, -1);
            bool copied = true;
            for (int i = 0; i < 8; ++i)
                copied = copied
                    && emu.mmu().read(static_cast<uint16_t>(0x9000 + i))
                           == static_cast<uint8_t>(0x30 + i);
            check("21.20",
                  "28 MHz, SRAM -> SRAM, reset timings: 48 T, 3-cycle reads "
                  "are not stretched (dma.vhd:140-145,337-342; zxnext.vhd:"
                  "3171-3181)",
                  t == 48 && copied,
                  fmt("t=%d want 48 copied=%d", t, (int)copied));
        }
    }
    {
        Emulator emu;
        EmulatorConfig cfg;
        cfg.type = MachineType::ZXN_ISSUE2;
        cfg.rewind_buffer_frames = 0;
        if (!emu.init(cfg)) {
            check("21.21", "Emulator::init failed (Next machine)", false,
                  "init returned false");
        } else {
            g23_set_speed(emu, 0);
            emu.nextreg().write(0x54, 0x20);
            for (int i = 0; i < 8; ++i)
                emu.mmu().write(static_cast<uint16_t>(0x8000 + i),
                                static_cast<uint8_t>(0x40 + i));
            const uint64_t c0 = emu.clock().get();
            const int t = g23_run_dma_step(emu, 0x8000, 0x9000, 8, -1, -1);
            const uint64_t c1 = emu.clock().get();
            bool copied = true;
            for (int i = 0; i < 8; ++i)
                copied = copied
                    && emu.mmu().read(static_cast<uint16_t>(0x9000 + i))
                           == static_cast<uint8_t>(0x40 + i);
            check("21.21",
                  "3.5 MHz, same block, reset timings: 48 T, and the clock "
                  "advances 48 x 8 master cycles (dma.vhd:233-234,307-436)",
                  t == 48 && c1 - c0 == 48 * 8 && copied,
                  fmt("t=%d want 48, clock +%llu want %d copied=%d", t,
                      static_cast<unsigned long long>(c1 - c0), 48 * 8,
                      (int)copied));
        }
    }
    {
        Emulator emu;
        EmulatorConfig cfg;
        cfg.type = MachineType::ZXN_ISSUE2;
        cfg.rewind_buffer_frames = 0;
        if (!emu.init(cfg)) {
            check("21.22", "Emulator::init failed (Next machine)", false,
                  "init returned false");
        } else {
            g23_set_speed(emu, 3);
            emu.nextreg().write(0x52, 0x0A);   // slot 2 (0x4000) -> bank 5
            emu.nextreg().write(0x54, 0x20);   // slot 4 (0x8000) -> SRAM
            for (int i = 0; i < 8; ++i)
                emu.mmu().write(static_cast<uint16_t>(0x4000 + i),
                                static_cast<uint8_t>(0x50 + i));
            const int t = g23_run_dma_step(emu, 0x4000, 0x8000, 8);
            bool copied = true;
            for (int i = 0; i < 8; ++i)
                copied = copied
                    && emu.mmu().read(static_cast<uint16_t>(0x8000 + i))
                           == static_cast<uint8_t>(0x50 + i);
            check("21.22",
                  "28 MHz, source in bank 5 (cpu_bank5_sched), 2+2 timing: "
                  "8 x (2+1+2) = 40 T (zxnext.vhd:6584-6592,3171-3181)",
                  t == 40 && copied,
                  fmt("t=%d want 40 copied=%d", t, (int)copied));
        }
    }
}

// ══════════════════════════════════════════════════════════════════════
// Group 22 — Edge cases
// ══════════════════════════════════════════════════════════════════════

void group22_edge() {
    set_group("G22 Edge Cases");
    Dma dma;

    // 22.1 Disable during active transfer -> IDLE.  VHDL dma.vhd:728.
    {
        fresh(dma);
        for (int i = 0; i < 32; ++i) g_mem[0x8000 + i] = static_cast<uint8_t>(i);
        program_mem_to_mem_AB(dma, 0x8000, 0x9000, 32);
        dma.execute_burst(4);
        zxn(dma, 0x83);
        check("22.1", "DISABLE mid-transfer -> IDLE",
              dma.state() == Dma::State::IDLE,
              fmt("state=%d  VHDL dma.vhd:728", (int)dma.state()));
    }

    // 22.2 Enable without LOAD: VHDL allows it and uses the current
    // dma_src_s / dma_dest_s / block_len values as-is (dma.vhd:725 simply
    // sets dma_seq_s <= START_DMA).
    {
        fresh(dma);
        zxn(dma, 0x87);
        check("22.2", "ENABLE without LOAD: state=TRANSFERRING",
              dma.state() == Dma::State::TRANSFERRING,
              fmt("state=%d src=0x%04X dst=0x%04X  VHDL dma.vhd:725",
                  (int)dma.state(), dma.src_addr(), dma.dst_addr()));
    }

    // 22.3 Multiple LOADs before ENABLE: the last LOAD wins.
    {
        fresh(dma);
        zxn(dma, 0x7D);
        zxn(dma, 0x00); zxn(dma, 0x10);
        zxn(dma, 0x04); zxn(dma, 0x00);
        zxn(dma, 0xAD); zxn(dma, 0x00); zxn(dma, 0x20);
        zxn(dma, 0xCF);
        zxn(dma, 0x7D);
        zxn(dma, 0x00); zxn(dma, 0x30);
        zxn(dma, 0x04); zxn(dma, 0x00);
        zxn(dma, 0xAD); zxn(dma, 0x00); zxn(dma, 0x40);
        zxn(dma, 0xCF);
        check("22.3", "Multiple LOADs: last values used",
              dma.src_addr() == 0x3000 && dma.dst_addr() == 0x4000,
              fmt("src=0x%04X dst=0x%04X  VHDL dma.vhd:656-668",
                  dma.src_addr(), dma.dst_addr()));
    }

    // 22.4 CONTINUE during auto-restart: only counter is reset, current
    // addresses survive.  VHDL dma.vhd:670-676.
    {
        fresh(dma);
        zxn(dma, 0xA2);
        for (int i = 0; i < 4; ++i) g_mem[0x8000 + i] = static_cast<uint8_t>(i);
        program_mem_to_mem_AB(dma, 0x8000, 0x9000, 4);
        dma.execute_burst(4);            // one block -> auto-reload
        // Manually step one more byte so src advances from 0x8000.
        dma.execute_burst(1);
        uint16_t s = dma.src_addr(), d = dma.dst_addr();
        zxn(dma, 0xD3);
        check("22.4", "CONTINUE during auto-restart: counter reset, addrs kept",
              dma.counter() == 0 && dma.src_addr() == s && dma.dst_addr() == d,
              fmt("counter=%u src=0x%04X dst=0x%04X  VHDL dma.vhd:670-676",
                  dma.counter(), dma.src_addr(), dma.dst_addr()));
    }

    // 22.5 Decode ambiguity: a byte with bit7=0 can match multiple
    // non-exclusive R0/R1/R2 patterns in theory, but VHDL dma.vhd:542 and
    // :559 require bits[2:0]=100/000 which are mutually exclusive with R0
    // needing bit0|bit1 set.  Writing 0x14 (R1 inc) must NOT touch R0 dir.
    // Use 0x01 as the baseline R0 (dir B->A, no sub-bytes) so the R1 byte
    // that follows is interpreted as a fresh base byte and hits R1 decode.
    {
        fresh(dma);
        zxn(dma, 0x01);                  // R0: bit0=1, bit2=0 (B->A), no sub-bytes
        zxn(dma, 0x14);                  // R1 base — must not disturb dir
        zxn(dma, 0xAD); zxn(dma, 0xCD); zxn(dma, 0xAB);  // R4 + portB sub-bytes
        zxn(dma, 0xCF);                  // LOAD
        check("22.5", "R1 base byte does not update R0 direction",
              dma.src_addr() == 0xABCD,
              fmt("src=0x%04X (dir B->A -> src=portB=0xABCD)  "
                  "VHDL dma.vhd:542 vs :518-520", dma.src_addr()));
    }

    // 22.6 Byte 0x00: bit7=0 and bits[2:0]=000 matches R2, and R0 is NOT
    // matched because R0 requires (bit0|bit1)=1.  VHDL dma.vhd:559 vs
    // :518-520.  After writing 0x00, R2 addr mode becomes "00" (decrement),
    // observable via dst_addr_mode().
    {
        fresh(dma);
        zxn(dma, 0x00);
        check("22.6", "0x00 matches R2 (dec), not R0",
              dma.dst_addr_mode() == Dma::AddrMode::DECREMENT,
              fmt("dst_mode=%d  VHDL dma.vhd:518-520,559",
                  (int)dma.dst_addr_mode()));
    }
}

// ══════════════════════════════════════════════════════════════════════
// Group 23 — 28 MHz SRAM read wait during DMA cycles (GH #106)
//
// VHDL zxnext.vhd:3171-3181:
//
//   if (sram_req_t = '1' or cpu_bank5_sched = '1') and cpu_rd_n = '0'
//      and cpu_speed = "11" then sram_wait_n <= '0';
//
// The earlier form gating on (cpu_m1_n='0' or dma_holds_bus='1') is
// commented OUT at :3174 — the shipped expression has no M1/DMA gate, so
// it fires for ANY memory read cycle at cpu_speed="11". During
// dma_holds_bus the DMA drives the very bus signals the expression reads
// (cpu_mreq_n/cpu_rd_n/cpu_a <= dma_* muxes, zxnext.vhd:1828-1835), and
// the wait reaches the DMA through dma_wait_n <= z80_wait_n and
// spi_wait_n (zxnext.vhd:1839,1844). Therefore each DMA source MEMORY
// read at 28 MHz stretches +1 T-state; destination writes never wait
// (cpu_rd_n='0' required, :3175) and I/O cycles never reach sram_req
// (sram_memcycle needs cpu_mreq_n='0', :3144).
//
// Rows 23.1-23.3 measure the full-stack burst duration through a real
// Next Emulator (production lambda gate on committed NR 0x07 == 3 +
// Mmu::sram_read_wait28 qualifier, mirroring GH #92's CPU-path rows
// CT-SW28-*). Rows 23.4-23.6 pin the Dma-side seam (per-source-read
// accumulation, read/write and MREQ/IORQ asymmetry) with a stub.
// ══════════════════════════════════════════════════════════════════════

// NR 0x07 write + bus-idle commit on BOTH consumers (clock divisor and
// ContentionModel's committed cpu_speed) — the VHDL commit edge at
// zxnext.vhd:5809,5817; same pattern as contention_test's sw28_set_speed.
void g23_set_speed(Emulator& emu, uint8_t speed) {
    emu.nextreg().write(0x07, speed);
    emu.clock().commit_pending_cpu_speed_on_bus_idle(true);
    emu.contention().commit_pending_cpu_speed_on_bus_idle(true);
}

// Program the production Dma (mem->mem A->B, continuous, both inc) via
// the register protocol and run ONE emulator step while the DMA holds
// the bus. Returns the step's T-state cost (execute_single_instruction
// returns master_cycles / cpu_divisor). An 8-byte block completes inside
// the single execute_burst(16) call of that step.
// Both ports get timing "10" (2-cycle) by default: the 28 MHz wait stretches
// a read only when it is 2 cycles long (dma.vhd:140-145,307-342), so group 23
// needs that timing to show the wait at all. ta/tb = -1: no timing follow
// byte (the reset "01", 3 cycles).
int g23_run_dma_step(Emulator& emu, uint16_t src, uint16_t dst,
                     uint16_t len, int ta, int tb) {
    Dma& d = emu.dma();
    auto w = [&](uint8_t v) { d.write(v, false); };
    w(0x7D);
    w(src & 0xFF); w((src >> 8) & 0xFF);
    w(len & 0xFF); w((len >> 8) & 0xFF);
    if (ta < 0) w(0x14);         // R1: port A memory, increment
    else { w(0x54); w(static_cast<uint8_t>(ta)); }   // + timing byte
    if (tb < 0) w(0x10);         // R2: port B memory, increment
    else { w(0x50); w(static_cast<uint8_t>(tb)); }   // + timing byte
    w(0xAD);                     // R4: continuous, port B addr follows
    w(dst & 0xFF); w((dst >> 8) & 0xFF);
    w(0xCF);                     // LOAD
    w(0x87);                     // ENABLE
    return emu.execute_single_instruction();
}

void group23_sram_read_wait28() {
    set_group("G23 SW28 DMA Wait");

    // 23.1 — 28 MHz burst duration, mem->mem from plain SRAM, 2-cycle
    // timing on both ports. 8 bytes at 2+2 T each = 32 T base; each of the
    // 8 2-cycle source reads waits +1 (sram_req_t + cpu_rd_n='0' +
    // cpu_speed="11", zxnext.vhd:3154,3167,3175; READ_4 sees the pulse,
    // dma.vhd:140-145,337-342); the 8 destination writes are exempt
    // (cpu_rd_n='1') -> 8 x (2+1+2) = 40 T.
    {
        Emulator emu;
        EmulatorConfig cfg;
        cfg.type = MachineType::ZXN_ISSUE2;
        cfg.rewind_buffer_frames = 0;
        if (!emu.init(cfg)) {
            check("23.1", "Emulator::init failed (Next machine)", false,
                  "init returned false");
        } else {
            g23_set_speed(emu, 3);
            emu.nextreg().write(0x54, 0x20);   // slot 4 -> plain SRAM page
            for (int i = 0; i < 8; ++i)
                emu.mmu().write(static_cast<uint16_t>(0x8000 + i),
                                static_cast<uint8_t>(0xA0 + i));
            const int t = g23_run_dma_step(emu, 0x8000, 0x9000, 8);
            bool copied = true;
            for (int i = 0; i < 8; ++i)
                copied = copied
                    && emu.mmu().read(static_cast<uint16_t>(0x9000 + i))
                           == static_cast<uint8_t>(0xA0 + i);
            check("23.1",
                  "8-byte mem->mem DMA burst (2+2 cycle timing) from SRAM at "
                  "cpu_speed=3 (28 MHz) = 40 T: 8 2-cycle source reads wait "
                  "+1 each, 8 dest writes exempt (zxnext.vhd:1828-1835,"
                  "1839,1844,3171-3181; dma.vhd:140-145,337-342)",
                  t == 40 && copied,
                  fmt("t=%d expected=40 copied=%d", t, (int)copied));
        }
    }

    // 23.2 — identical burst at cpu_speed=2 (14 MHz): the wait arm
    // requires cpu_speed="11" (zxnext.vhd:3175) -> unstretched 8 x (2+2) =
    // 32 T.
    {
        Emulator emu;
        EmulatorConfig cfg;
        cfg.type = MachineType::ZXN_ISSUE2;
        cfg.rewind_buffer_frames = 0;
        if (!emu.init(cfg)) {
            check("23.2", "Emulator::init failed (Next machine)", false,
                  "init returned false");
        } else {
            g23_set_speed(emu, 2);
            emu.nextreg().write(0x54, 0x20);
            for (int i = 0; i < 8; ++i)
                emu.mmu().write(static_cast<uint16_t>(0x8000 + i),
                                static_cast<uint8_t>(0xB0 + i));
            const int t = g23_run_dma_step(emu, 0x8000, 0x9000, 8);
            bool copied = true;
            for (int i = 0; i < 8; ++i)
                copied = copied
                    && emu.mmu().read(static_cast<uint16_t>(0x9000 + i))
                           == static_cast<uint8_t>(0xB0 + i);
            check("23.2",
                  "Same 8-byte burst at cpu_speed=2 (14 MHz) = 32 T "
                  "exactly — no sram_wait_n stretch below 28 MHz "
                  "(zxnext.vhd:3175 requires cpu_speed=\"11\")",
                  t == 32 && copied,
                  fmt("t=%d expected=32 copied=%d", t, (int)copied));
        }
    }

    // 23.3 — 28 MHz, source in bank-7 BRAM (page 0x0E): the dedicated
    // CPU read port (cpu_bank7_do, zxnext.vhd:6670-6685 + cpu_di mux
    // :1863) appears nowhere in the :3175 wait expression -> DMA source
    // reads from bank 7 do NOT wait -> 8 x (2+2) = 32 T even at 28 MHz.
    {
        Emulator emu;
        EmulatorConfig cfg;
        cfg.type = MachineType::ZXN_ISSUE2;
        cfg.rewind_buffer_frames = 0;
        if (!emu.init(cfg)) {
            check("23.3", "Emulator::init failed (Next machine)", false,
                  "init returned false");
        } else {
            g23_set_speed(emu, 3);
            emu.nextreg().write(0x52, 0x0E);   // slot 2 (0x4000) -> bank-7 BRAM
            emu.nextreg().write(0x54, 0x20);   // slot 4 (0x8000) -> plain SRAM
            for (int i = 0; i < 8; ++i)
                emu.mmu().write(static_cast<uint16_t>(0x4000 + i),
                                static_cast<uint8_t>(0xC0 + i));
            const int t = g23_run_dma_step(emu, 0x4000, 0x8000, 8);
            bool copied = true;
            for (int i = 0; i < 8; ++i)
                copied = copied
                    && emu.mmu().read(static_cast<uint16_t>(0x8000 + i))
                           == static_cast<uint8_t>(0xC0 + i);
            check("23.3",
                  "8-byte burst sourced from bank-7 BRAM (page 0x0E) at "
                  "28 MHz = 32 T — cpu_bank7_do has a dedicated port and "
                  "is absent from the wait expression (zxnext.vhd:"
                  "6670-6685,1863,3175)",
                  t == 32 && copied,
                  fmt("t=%d expected=32 copied=%d", t, (int)copied));
        }
    }

    // 23.4 — Dma seam: the wait hook fires once per source MEMORY read,
    // at the stepped source address, and the destination write side never
    // consults it (cpu_rd_n='0' required, zxnext.vhd:3175).
    {
        Dma dma;
        fresh(dma);
        std::vector<uint16_t> seen;
        dma.read_mem_wait_tstates = [&seen](uint16_t a) -> uint8_t {
            seen.push_back(a);
            return 1;
        };
        program_mem_to_mem_AB(dma, 0x8000, 0x9000, 8);
        zxn(dma, 0x54); zxn(dma, 0x02);    // port A timing "10": 2-cycle read
        const int n = dma.execute_burst(16);
        bool addrs_ok = seen.size() == 8;
        for (size_t i = 0; addrs_ok && i < seen.size(); ++i)
            addrs_ok = seen[i] == static_cast<uint16_t>(0x8000 + i);
        check("23.4",
              "Wait hook: one call per 2-cycle source memory READ at the "
              "stepped source address; accumulator = 8 for an 8-byte "
              "mem->mem block — writes never wait (zxnext.vhd:3175 "
              "cpu_rd_n='0')",
              n == 8 && addrs_ok && dma.last_burst_read_wait_tstates() == 8,
              fmt("n=%d calls=%zu wait=%u  VHDL zxnext.vhd:3171-3181", n,
                  seen.size(), dma.last_burst_read_wait_tstates()));
    }

    // 23.5 — I/O source: DMA reads from an I/O port are IORQ cycles, not
    // MREQ — sram_memcycle requires cpu_mreq_n='0' (zxnext.vhd:3144), so
    // no read ever waits: hook never called, accumulator 0.
    {
        Dma dma;
        fresh(dma);
        int calls = 0;
        dma.read_mem_wait_tstates = [&calls](uint16_t) -> uint8_t {
            ++calls;
            return 1;
        };
        // A->B, port A = I/O source (R1 bit3=1), port B = memory inc.
        zxn(dma, 0x7D);
        zxn(dma, 0x30); zxn(dma, 0x00);    // port A (I/O) = 0x0030
        zxn(dma, 0x08); zxn(dma, 0x00);    // len 8
        zxn(dma, 0x5C); zxn(dma, 0x02);    // R1: I/O, inc, timing "10"
        zxn(dma, 0x10);                    // R2: memory, inc
        zxn(dma, 0xAD);
        zxn(dma, 0x00); zxn(dma, 0x90);    // port B = 0x9000
        zxn(dma, 0xCF);
        zxn(dma, 0x87);
        const int n = dma.execute_burst(16);
        check("23.5",
              "I/O-source block with a 2-cycle read: the wait hook is never "
              "consulted — I/O "
              "reads assert IORQ, not MREQ; sram_memcycle needs "
              "cpu_mreq_n='0' (zxnext.vhd:3144)",
              n == 8 && calls == 0
                  && dma.last_burst_read_wait_tstates() == 0,
              fmt("n=%d calls=%d wait=%u", n, calls,
                  dma.last_burst_read_wait_tstates()));
    }

    // 23.6 — mem->I/O: the READ side still waits (source memory reads are
    // MREQ+RD cycles) even though the destination is an I/O write —
    // read/write asymmetry per zxnext.vhd:3175 (cpu_rd_n='0').
    {
        Dma dma;
        fresh(dma);
        int calls = 0;
        dma.read_mem_wait_tstates = [&calls](uint16_t) -> uint8_t {
            ++calls;
            return 1;
        };
        // A->B, port A = memory inc source, port B = I/O destination.
        zxn(dma, 0x7D);
        zxn(dma, 0x00); zxn(dma, 0x80);    // port A (mem) = 0x8000
        zxn(dma, 0x08); zxn(dma, 0x00);    // len 8
        zxn(dma, 0x54); zxn(dma, 0x02);    // R1: memory, inc, timing "10"
        zxn(dma, 0x18);                    // R2: I/O
        zxn(dma, 0xAD);
        zxn(dma, 0x30); zxn(dma, 0x00);    // port B (I/O) = 0x0030
        zxn(dma, 0xCF);
        zxn(dma, 0x87);
        const int n = dma.execute_burst(16);
        check("23.6",
              "mem->I/O block: all 8 2-cycle source memory reads wait; the I/O "
              "destination write is irrelevant to the read-side wait "
              "(zxnext.vhd:3144,3175)",
              n == 8 && calls == 8
                  && dma.last_burst_read_wait_tstates() == 8,
              fmt("n=%d calls=%d wait=%u", n, calls,
                  dma.last_burst_read_wait_tstates()));
    }

    // 23.7 — GH #102 (TX-1696 freeze, session 3; reboot regression, session
    // 4): ENABLE DMA issued while a GENUINE IM2 device request is pending
    // must NOT permanently stall the CPU, AND the defer must track the
    // LIVE im2_.dma_delay() latch (not a value hand-forced once and left
    // stale). VHDL `dma_holds_bus <= '1' when z80_busak_n = '0'` — the
    // CPU is bus-stalled ONLY once arbitration has genuinely GRANTED the
    // bus (Dma::dma_holds_bus(), dma.cpp:90-96), never merely because a
    // transfer was enabled: `state_==TRANSFERRING` can sit deferred in
    // Phase::START_DMA indefinitely while dma_delay_ is asserted
    // (dma.vhd:267-269 — the same gate tests 15.6/20.1 exercise directly
    // on Dma). Root-caused via a live TX-1696 repro: the game's own
    // interrupt-driven DMA upload landed mid-RETI, so im2_dma_delay_
    // (im2.cpp step_dma_delay(), driven by IM2 device S_REQ state — CTC0
    // in the live repro) was asserted the instant ENABLE fired.
    //
    // Session 3's fix (2e16105f) let the CPU keep running during a
    // deferred ENABLE, but it only re-sampled im2_.dma_delay() into
    // Dma::set_dma_delay() ONCE PER VIDEO FRAME (begin_new_frame()) — a
    // staleness explicitly flagged as a known limitation when that
    // granularity was chosen (doc/design/
    // TASK3-CTC-INTERRUPTS-SKIP-REDUCTION-PLAN.md, "DMA delay granularity
    // (Q4, 2026-04-21)": "If a concrete regression... demonstrates a
    // divergence, we upgrade to per-tick"). Because TX-1696 issues this
    // same DMA program roughly every ~2500 T-states (hundreds of times
    // per video frame), a defer that should clear within a handful of
    // T-states (VHDL zxnext.vhd:2001-2010's im2_dma_delay is a
    // `rising_edge(i_CLK_CPU)` process) instead persisted for up to a
    // full video frame, letting far more foreground/interrupt-driven code
    // run than real hardware ever would while that transfer was nominally
    // "about to start" — desynchronising a `JP (HL)` jump-table dispatch
    // from a still-pending DMA-driven update, landing PC in uninitialised
    // data decoded as a wild RST 38 that soft-reset the machine (NR 0x02
    // bit 0) and rebooted to the NextZXOS Welcome screen. See
    // doc/issues/g46b-102-tx1696-freeze-session2.md session 3 and
    // doc/issues/g46b-102-tx1696-reboot-session4.md session 4.
    //
    // This row now drives a GENUINE pending IM2 condition (CTC0 raised to
    // S_REQ with its dma_int_en bit set) instead of hand-forcing
    // Dma::set_dma_delay() — the hand-forced value is no longer
    // representative once step_one_instruction() resamples the LIVE
    // im2_.dma_delay() every instruction: a stale forced value would be
    // clobbered on the very next step, which is exactly the fix under
    // test.
    {
        Emulator emu;
        EmulatorConfig cfg;
        cfg.type = MachineType::ZXN_ISSUE2;
        cfg.rewind_buffer_frames = 0;
        if (!emu.init(cfg)) {
            check("23.7", "Emulator::init failed (Next machine)", false,
                  "init returned false");
        } else {
            Dma& d = emu.dma();
            Im2Controller& im2 = emu.im2();

            // Genuine pending cause: CTC0 -> S_REQ with dma_int_en set
            // (peripherals.vhd:174-184 / zxnext.vhd:1994), exactly like
            // the live TX-1696 trigger. NR 0xC0 bit 0 selects IM2 hardware
            // mode first — im2_reset_n gates the im2_int_req latch that
            // drives the S_0->S_REQ transition (im2.cpp:1113,1131-1140);
            // without it the device's raw int_req never reaches state,
            // dma_int_pending() stays false, and im2_.dma_delay() never
            // latches (caught by this row itself when first written: pc
            // never advanced because the "genuinely deferred" ENABLE
            // completed its 1-byte transfer immediately, same-step).
            emu.nextreg().write(0xC0, 0x01);
            im2.set_dma_int_en_mask(
                1u << static_cast<int>(Im2Controller::DevIdx::CTC0));
            im2.set_int_en(Im2Controller::DevIdx::CTC0, true);
            im2.raise_req(Im2Controller::DevIdx::CTC0);
            im2.tick(1);   // CTC0: S_0 -> S_REQ; im2_dma_delay latches true

            emu.mmu().write(0x8000, 0xAB);
            auto w = [&](uint8_t v) { d.write(v, false); };
            w(0x7D);
            w(0x00); w(0x80);            // port A (src) = 0x8000
            w(0x01); w(0x00);            // len = 1
            w(0x14);                     // R1: port A memory, increment
            w(0x10);                     // R2: port B memory, increment
            w(0xAD);                     // R4: continuous, port B follows
            w(0x00); w(0x90);            // port B (dst) = 0x9000
            w(0xCF);                     // LOAD
            w(0x87);                     // ENABLE

            const bool deferred_before =
                d.state() == Dma::State::TRANSFERRING && !d.dma_holds_bus();

            // Point PC at a RAM NOP so a genuine CPU step is observable.
            Z80Registers regs = emu.cpu().get_registers();
            regs.PC = 0x8100;
            emu.cpu().set_registers(regs);
            emu.mmu().write(0x8100, 0x00);   // NOP

            // CTC0 is still at S_REQ (never serviced) -> the defer must
            // still hold on this step; the CPU must still run normally.
            emu.execute_single_instruction();
            const uint16_t pc_after = emu.cpu().get_registers().PC;
            const bool cpu_ran = (pc_after == 0x8101);
            const bool dma_still_deferred =
                d.state() == Dma::State::TRANSFERRING && !d.dma_holds_bus();

            // Service the pending condition: clear CTC0's dma_int_en bit
            // (peripherals.vhd:174-184's dma_int_en term), which is
            // sufficient to bring dma_int_pending() false without also
            // replaying group20's DMA-03 RETI/SRL self-hold-window timing
            // (dma_delay_ctrl_, im2.cpp:928-932) — that self-hold is
            // already independently pinned by DMA-03 itself; this row
            // never opens the RETI decode window, so the self-hold term
            // (im2_dma_delay_latched_ AND dma_delay_ctrl_) stays false
            // throughout and im2_.dma_delay() clears on the very next
            // tick once dma_int_pending() does.
            im2.set_dma_int_en_mask(0);
            im2.tick(1);

            emu.execute_single_instruction();
            const bool dma_completed =
                d.state() == Dma::State::IDLE
                    && emu.mmu().read(0x9000) == 0xAB;

            check("23.7",
                  "ENABLE DMA while a genuine IM2 device request is "
                  "pending: CPU keeps executing normally (not permanently "
                  "stalled) while step_one_instruction() resamples the "
                  "LIVE im2_.dma_delay() every instruction; transfer "
                  "completes once the device is serviced (GH #102 "
                  "TX-1696 freeze+reboot fix)",
                  deferred_before && cpu_ran && dma_still_deferred
                      && dma_completed,
                  fmt("deferred_before=%d cpu_ran=%d(pc=%04x) "
                      "dma_still_deferred=%d dma_completed=%d",
                      deferred_before, cpu_ran, pc_after,
                      dma_still_deferred, dma_completed));
        }
    }

    // 23.8 (GH #391) - DMA source reads through a Layer 2 read mapping
    // (segment 11) over a bank-7 slot DO wait at 28 MHz: the mapping's
    // sram_active = NOT layer2_A21_A13(8) = 1 (zxnext.vhd:3077,
    // 3100-3107) beats the slot's bank-7 exemption, and the DMA drives the
    // bus signals the wait expression reads (:1828-1835,3175). 8 source
    // reads wait +1 each -> 8 x (2+1+2) = 40 T (32 T if the slot flag alone
    // decided).
    {
        Emulator emu;
        EmulatorConfig cfg;
        cfg.type = MachineType::ZXN_ISSUE2;
        cfg.rewind_buffer_frames = 0;
        if (!emu.init(cfg)) {
            check("23.8", "Emulator::init failed (Next machine)", false,
                  "init returned false");
        } else {
            g23_set_speed(emu, 3);
            emu.nextreg().write(0x52, 0x0E);   // slot 2 -> bank-7 BRAM
            emu.nextreg().write(0x56, 0x20);   // slot 6 -> plain SRAM page
            emu.port().out(0x123B, 0xC1);      // seg 11 + write-over
            for (int i = 0; i < 8; ++i)
                emu.mmu().write(static_cast<uint16_t>(0x4000 + i),
                                static_cast<uint8_t>(0xD0 + i));
            emu.port().out(0x123B, 0xC4);      // seg 11 + read-over
            const int t = g23_run_dma_step(emu, 0x4000, 0xC000, 8);
            emu.port().out(0x123B, 0x00);
            bool copied = true;
            for (int i = 0; i < 8; ++i)
                copied = copied
                    && emu.mmu().read(static_cast<uint16_t>(0xC000 + i))
                           == static_cast<uint8_t>(0xD0 + i);
            check("23.8",
                  "8-byte DMA burst sourced through a Layer 2 read mapping "
                  "(seg 11) over a bank-7 slot at 28 MHz = 40 T: the "
                  "mapping's sram_active=1 beats the slot's bank-7 "
                  "exemption (zxnext.vhd:3077,3100-3107,1828-1835,3175)",
                  t == 40 && copied,
                  fmt("t=%d expected=40 copied=%d", t, (int)copied));
        }
    }

    // 23.9-23.11 (GH #631) - --experimental-core-30303 turns the 28 MHz read wait off for DMA source
    // reads too (zxnext.vhd:1839,1844 + :3171-3181 off; ASSUMPTION A3, and A2 for bank 5). Each burst
    // is compared with the same burst at 14 MHz with the option on, so the rows stay valid if the
    // per-byte charge changes; the read-wait accumulator is the absolute assertion.
    struct ZwRow {
        const char* id;
        uint8_t src_page;      // NR 0x52 page for the source slot (0x4000), 0 = leave plain SRAM
        bool    l2_over_bank7;
        const char* desc;
    };
    const ZwRow zw_rows[] = {
        {"23.9", 0x20, false,
         "8-byte mem->mem DMA burst from SRAM at 28 MHz with the experimental core: no source read waits "
         "and the burst takes the T-states of the same burst at 14 MHz (3.02.03: 40 T vs 32 T); data copied"},
        {"23.10", 0x0E, true,
         "8-byte DMA burst through a Layer 2 read mapping (seg 11) over a bank-7 slot at 28 MHz with the "
         "experimental core: no wait, T-states of the 14 MHz burst; data copied (3.02.03: 40 T)"},
        {"23.11", 0x0A, false,
         "8-byte DMA burst sourced from bank 5 BRAM (page 0x0A) at 28 MHz with the experimental core: "
         "no wait, T-states of the 14 MHz burst; data copied (ASSUMPTION A2+A3)"},
    };
    for (const auto& row : zw_rows) {
        struct Out { int t; uint32_t waits; bool copied; bool ok; };
        auto run = [&](uint8_t speed) {
            Out o{0, 0, false, false};
            Emulator emu;
            EmulatorConfig cfg;
            cfg.type = MachineType::ZXN_ISSUE2;
            cfg.rewind_buffer_frames = 0;
            cfg.experimental_core_30303 = true;
            if (!emu.init(cfg)) return o;
            o.ok = true;
            g23_set_speed(emu, speed);
            emu.nextreg().write(0x52, row.src_page);
            emu.nextreg().write(0x54, 0x22);   // destination page differs from the source's
            emu.nextreg().write(0x56, 0x20);
            if (row.l2_over_bank7) emu.port().out(0x123B, 0xC1);   // seg 11 + write-over
            for (int i = 0; i < 8; ++i)
                emu.mmu().write(static_cast<uint16_t>(0x4000 + i), static_cast<uint8_t>(0xE0 + i));
            if (row.l2_over_bank7) emu.port().out(0x123B, 0xC4);   // seg 11 + read-over
            const uint16_t dst = row.l2_over_bank7 ? 0xC000 : 0x8000;
            o.t = g23_run_dma_step(emu, 0x4000, dst, 8);
            o.waits = emu.dma().last_burst_read_wait_tstates();
            if (row.l2_over_bank7) emu.port().out(0x123B, 0x00);
            o.copied = true;
            for (int i = 0; i < 8; ++i)
                o.copied = o.copied && emu.mmu().read(static_cast<uint16_t>(dst + i))
                                           == static_cast<uint8_t>(0xE0 + i);
            return o;
        };
        const Out at28 = run(3);
        const Out at14 = run(2);
        check(row.id, row.desc,
              at28.ok && at14.ok && at28.waits == 0 && at28.t == at14.t && at28.copied && at14.copied,
              fmt("t28=%d t14=%d waits28=%u copied=%d/%d", at28.t, at14.t, at28.waits,
                  (int)at28.copied, (int)at14.copied));
    }
}

// ══ Group 24 — GH #230: write_io lifetime across Emulator::init() ═════
//
// NO VHDL ORACLE, deliberately: a C++ object-lifetime invariant, not a
// hardware behaviour. Dma::execute_burst is the OUTERMOST frame of the one
// route by which a guest can destroy a live callable through NR 0x02 bit 0:
// a burst with an I/O destination of port 0x253B calls write_io, which
// reaches PortDispatch::write and then the NR 0x02 write handler, which
// calls Emulator::soft_reset() -> Emulator::init(); init() reassigns
// dma_.write_io (src/core/emulator.cpp) while this call is still on the
// stack. (The CPU's own OUT cannot: Emulator queues NextREG writes for the
// whole of cpu_.execute().)
//
// Same two observables as the GH230 groups in nextreg_test and port_test:
// the executing callable is still referenced when it is reassigned (counted
// from OUTSIDE the closure), and it can still read its own capture
// afterwards, with the allocator churned in between. Under
// -fsanitize=address the second is a direct heap-use-after-free report.

Dma*                 g230_dma              = nullptr;
std::shared_ptr<int> g230_token;
long                 g230_use_count_seen   = 0;
uint8_t              g230_own_capture_seen = 0;
int                  g230_calls            = 0;

std::vector<std::unique_ptr<uint8_t[]>> g230_churn() {
    std::vector<std::unique_ptr<uint8_t[]>> held;
    for (std::size_t sz = 8; sz <= 256; sz += 8) {
        for (int rep = 0; rep < 4; ++rep) {
            auto p = std::make_unique<uint8_t[]>(sz);
            std::memset(p.get(), 0x5A, sz);
            held.push_back(std::move(p));
        }
    }
    return held;
}

void group24_gh230_write_io_lifetime() {
    set_group("G24 GH230 write_io lifetime");

    Dma dma;
    fresh(dma);
    g230_dma              = &dma;
    g230_token            = std::make_shared<int>(0);
    g230_use_count_seen   = 0;
    g230_own_capture_seen = 0;
    g230_calls            = 0;

    struct Payload { uint8_t b[64]; };
    Payload mine{};
    std::memset(mine.b, 0xA5, sizeof(mine.b));

    dma.write_io = [tok = g230_token, mine](uint16_t p, uint8_t v) {
        ++g230_calls;
        g_io[p] = v;
        // What Emulator::init() does to dma_.write_io from inside this call.
        g230_dma->write_io = [](uint16_t pp, uint8_t vv) { g_io[pp] = vv; };

        g230_use_count_seen = g230_token.use_count();

        const auto held = g230_churn();

        g230_own_capture_seen =
            *static_cast<const volatile uint8_t*>(&mine.b[0]);
        (void)tok;
        (void)held;
    };

    // Mem(A, inc) -> IO(B, fixed), one byte — same programming sequence as
    // row 10.3 above (VHDL dma.vhd:186-190, 290-296).
    g_mem[0x8000] = 0xAB;
    zxn(dma, 0x7D);
    zxn(dma, 0x00); zxn(dma, 0x80);
    zxn(dma, 0x01); zxn(dma, 0x00);
    zxn(dma, 0x14);                  // R1 portA mem, inc
    zxn(dma, 0x28);                  // R2 portB IO, fixed
    zxn(dma, 0xAD);
    zxn(dma, 0x3B); zxn(dma, 0x25);  // portB = 0x253B (NextREG data port)
    zxn(dma, 0xCF); zxn(dma, 0x87);
    run_to_idle(dma);

    check("GH230-08",
          "write_io still alive when Emulator::init() would reassign it "
          "mid-burst",
          g230_calls == 1 && g230_use_count_seen == 2,
          fmt("calls=%d use_count=%ld (want 1 / 2)",
              g230_calls, g230_use_count_seen));

    check("GH230-09",
          "executing write_io reads its own capture after the reassignment",
          g230_own_capture_seen == 0xA5,
          fmt("capture=0x%02X (want 0xA5)", g230_own_capture_seen));

    check("GH230-10",
          "the burst still delivered the byte to the I/O destination",
          g_io[0x253B] == 0xAB,
          fmt("io[0x253B]=0x%02X (want 0xAB)", g_io[0x253B]));

    g230_dma = nullptr;
    g230_token.reset();
}


// ══ Group 25 — GH #283: the DMA's port reads go through the RZX hooks ══
//
// NO VHDL ORACLE for the hooks themselves: RZX is a host file format, not a
// hardware behaviour. What the rows pin is which reads are the MACHINE's and
// therefore belong in an RZX — the CPU's IN and the DMA's I/O-source read
// (PortDispatch::guest_read()) — and which are a tool's and must stay out
// (PortDispatch::read(), which the debugger's port_in uses).
//
// The hardware facts the rows stand on are cited where they are used: the
// zxnDMA port decode has no machine-type term (zxnext.vhd:2405, 2440, 2643),
// so the rows run on a 48K — the machine an RZX can be recorded on (GH #274).
//
// Every row drives the PRODUCTION wiring: a real 48K Emulator, the DMA
// programmed through port 0x6B like a guest would, and Emulator::init()'s
// dma_.read_io lambda doing the read.

// Program the production Dma through port 0x6B: port A = I/O `port`, fixed;
// port B = memory `dst`, incrementing; continuous; `len` bytes; LOAD; ENABLE.
// The same descriptor demo/rzx_dma_demo writes with OTIR.
void g283_program(Emulator& emu, uint16_t port, uint16_t dst, uint16_t len) {
    const uint8_t prog[] = {
        0x83,                                          // WR6 DISABLE
        0x7D, static_cast<uint8_t>(port & 0xFF), static_cast<uint8_t>(port >> 8),
              static_cast<uint8_t>(len & 0xFF),  static_cast<uint8_t>(len >> 8),
        0x2C,                                          // WR1 port A I/O, fixed
        0x10,                                          // WR2 port B memory, inc
        0xAD, static_cast<uint8_t>(dst & 0xFF), static_cast<uint8_t>(dst >> 8),
        0x82,                                          // WR5 stop at end
        0xCF, 0x87,                                    // LOAD, ENABLE
    };
    for (uint8_t b : prog) emu.port().out(0x006B, b);
}

bool g283_build_48k(Emulator& emu) {
    EmulatorConfig cfg;
    cfg.type = MachineType::ZX48K;
    cfg.rewind_buffer_frames = 0;
    // GH #325: the 48K personality starts with port 0x6B off (NR 0x82 = 0xC0);
    // the decode has no machine-type term, the personality's enable gates it.
    if (!emu.init(cfg)) return false;
    emu.nextreg().write(0x82, static_cast<uint8_t>(emu.nextreg().cached(0x82) | 0x20));
    return true;
}

void group25_gh283_rzx() {
    set_group("G25 GH283 DMA RZX");

    // SPACE on the B-SPACE half-row (row 7, column 0): the ULA answers port
    // 0x7FFE with bit 0 clear. The DMA reads that port 4 times.
    constexpr uint16_t kPort = 0x7FFE;
    constexpr uint16_t kDst  = 0x9000;

    // 25.1 — the zxnDMA works on a 48K, and under an RZX recording each of its
    // port reads is captured, in order, with the value that reached memory.
    {
        Emulator emu;
        if (!g283_build_48k(emu)) {
            check("GH283-01", "Emulator::init failed (48K)", false, "init returned false");
        } else {
            emu.keyboard().set_matrix_bit(7, 0, true);
            const uint8_t live = emu.port().read(kPort);
            std::vector<uint8_t> log;
            emu.port().rzx_in_record = [&log](uint8_t v) { log.push_back(v); };
            g283_program(emu, kPort, kDst, 4);
            const uint32_t ts0 = *fuse_z80_tstates_ptr();
            const int t = emu.execute_single_instruction();
            const uint32_t ts1 = *fuse_z80_tstates_ptr();
            bool mem_ok = true;
            for (int i = 0; i < 4; ++i)
                mem_ok = mem_ok && emu.mmu().read(static_cast<uint16_t>(kDst + i)) == live;
            const bool log_ok = log.size() == 4 &&
                log[0] == live && log[1] == live && log[2] == live && log[3] == live;
            check("GH283-01",
                  "48K: a zxnDMA I/O->memory block (port 0x6B, decode has no "
                  "machine-type term, zxnext.vhd:2405,2643) lands the port's "
                  "value in memory",
                  (live & 0x01) == 0 && mem_ok,
                  fmt("live=0x%02X mem[0]=0x%02X", live, emu.mmu().read(kDst)));
            check("GH283-02",
                  "under RZX recording every DMA port read is captured, in order, "
                  "with the value the DMA delivered",
                  log_ok, fmt("captured=%zu (want 4) first=0x%02X live=0x%02X",
                              log.size(), log.empty() ? 0 : log[0], live));
            // 4 bytes x (3+3) T (reset timings, dma.vhd:233-234,307-436), and
            // the T-state counter advances by exactly that. The CPU's own bus cycle
            // (fuse_z80_readport: contention + 4 T per read on that same
            // counter) must not ride along with the hooks.
            check("GH283-03",
                  "a recorded DMA port read keeps the DMA's timing: 4-byte burst "
                  "= 24 T, and the T-state counter moves by those 24 T only",
                  t == 24 && ts1 - ts0 == 24,
                  fmt("t=%d (want 24) tstates %u -> %u (want +24)", t, ts0, ts1));
        }
    }

    // 25.2 — under RZX playback each DMA port read is answered from the
    // recording, in order, and the live port is NOT dispatched (no handler, no
    // observer), exactly like the CPU's IN.
    {
        Emulator emu;
        if (!g283_build_48k(emu)) {
            check("GH283-04", "Emulator::init failed (48K)", false, "init returned false");
        } else {
            const uint8_t script[4] = {0x11, 0x22, 0x33, 0x44};
            size_t served = 0;
            int live_reads = 0;
            emu.port().add_io_observer([&live_reads](uint16_t p, bool is_read) {
                if (is_read && p == kPort) ++live_reads;
            });
            g283_program(emu, kPort, kDst, 4);
            emu.port().rzx_in_override = [&](uint16_t) -> uint8_t {
                return served < 4 ? script[served++] : 0xFF;
            };
            emu.execute_single_instruction();
            emu.port().rzx_in_override = nullptr;
            bool mem_ok = true;
            for (int i = 0; i < 4; ++i)
                mem_ok = mem_ok &&
                    emu.mmu().read(static_cast<uint16_t>(kDst + i)) == script[i];
            check("GH283-04",
                  "under RZX playback the DMA's port reads take the recorded "
                  "values, in order",
                  served == 4 && mem_ok,
                  fmt("served=%zu mem=%02X %02X %02X %02X", served,
                      emu.mmu().read(kDst), emu.mmu().read(kDst + 1),
                      emu.mmu().read(kDst + 2), emu.mmu().read(kDst + 3)));
            check("GH283-05",
                  "and the live port is not read: a replay never consults the "
                  "hardware the recording was made against",
                  live_reads == 0, fmt("live reads of 0x7FFE=%d (want 0)", live_reads));
        }
    }

    // 25.3 — a TOOL's port read is not machine input: read() never reaches
    // the recording, and the debugger's port_in() is refused while one runs,
    // as port_out() is — it would dispatch the live handler, side effects
    // included, and a recording cannot replay that.
    {
        Emulator emu;
        if (!g283_build_48k(emu)) {
            check("GH283-06", "Emulator::init failed (48K)", false, "init returned false");
        } else {
            std::vector<uint8_t> log;
            emu.port().rzx_in_record = [&log](uint8_t v) { log.push_back(v); };
            (void)emu.port().read(kPort);
            const size_t after_read = log.size();
            (void)emu.port().in(kPort);
            check("GH283-06",
                  "PortDispatch::read() is not recorded (it is every tool's read); "
                  "the CPU's in() after it is",
                  after_read == 0 && log.size() == 1,
                  fmt("after read=%zu after in=%zu (want 0 / 1)", after_read, log.size()));
        }
    }
    {
        Emulator emu;
        if (!g283_build_48k(emu)) {
            check("GH283-07", "Emulator::init failed (48K)", false, "init returned false");
        } else {
            // A real recording: port_in() asks the recorder, not the hook.
            // Per-process name: several worktrees run this suite at once.
            const std::string path =
                (std::filesystem::temp_directory_path() /
                 ("jnext-gh283-07-" + std::to_string(::getpid()) + ".rzx")).string();
            const bool rec = emu.start_rzx_recording(path);
            int dispatched = 0;
            emu.port().add_io_observer([&dispatched](uint16_t p, bool is_read) {
                if (is_read && p == kPort) ++dispatched;
            });
            jnext::dbg::Debugger dbg(emu);
            const auto r = dbg.port_in(1, kPort);
            emu.stop_rzx_recording();
            std::remove(path.c_str());
            check("GH283-07",
                  "the debugger's port_in() is refused (RefusedRzx) while an RZX "
                  "records, and the live port is not dispatched",
                  rec && r.status == jnext::dbg::Result::RefusedRzx && dispatched == 0,
                  fmt("recording=%d status=%d dispatched=%d (want 1 / RefusedRzx / 0)",
                      (int)rec, static_cast<int>(r.status), dispatched));
        }
    }

    // 25.4 — the PLAYBACK branch of guest_read() keeps the debugger's view of
    // the read: an I/O watchpoint on the port still stops the machine, and a
    // CAP-EVT Port subscription still sees the read — with the REPLAYED value,
    // which differs from what the live port would give. For the DMA's read and
    // for the CPU's IN.
    constexpr uint8_t kRepDma = 0x5A;   // first replayed value: the DMA's read
    constexpr uint8_t kRepCpu = 0xA5;   // second: the CPU's IN
    // 8000 01 FE 7F  LD BC,$7FFE | 8003 ED 78  IN A,(C) | 8005 00  NOP |
    // 8006 18 FE  JR $  (park). PARK alone (no IN) for the DMA-only rows.
    const uint8_t prog_in[] = {0x01, 0xFE, 0x7F, 0xED, 0x78, 0x00, 0x18, 0xFE};
    const uint8_t prog_park[] = {0x18, 0xFE};
    auto g283_load = [](Emulator& emu, const uint8_t* b, size_t n, bool persistent) {
        EmulatorConfig cfg;
        cfg.type = MachineType::ZX48K;
        cfg.rewind_buffer_frames = 0;
        cfg.persistent_breakpoints = persistent;
        emu.init(cfg);
        for (size_t i = 0; i < n; ++i)
            emu.mmu().write(static_cast<uint16_t>(0x8000 + i), b[i]);
        Z80Registers r = emu.cpu().get_registers();
        r.PC = 0x8000; r.SP = 0xFF00; r.IFF1 = 0; r.IFF2 = 0;
        emu.cpu().set_registers(r);
    };
    // Program a 1-byte DMA read of kPort into kDst directly on the Dma (no
    // port access of its own to watch or latch).
    auto g283_dma1 = [](Emulator& emu) {
        Dma& d = emu.dma();
        auto w = [&](uint8_t v) { d.write(v, false); };
        w(0x7D); w(kPort & 0xFF); w(kPort >> 8); w(0x01); w(0x00);
        w(0x2C); w(0x10); w(0xAD); w(kDst & 0xFF); w(kDst >> 8);
        w(0xCF); w(0x87);
    };
    auto g283_replay = [](Emulator& emu, bool dma_first) {
        auto n = std::make_shared<int>(0);
        emu.port().rzx_in_override = [n, dma_first](uint16_t) -> uint8_t {
            const int i = (*n)++;
            if (!dma_first) return i == 0 ? kRepCpu : 0xFF;
            return i == 0 ? kRepDma : (i == 1 ? kRepCpu : 0xFF);
        };
    };
    auto run_until_paused = [](Emulator& emu) {
        for (int i = 0; i < 4 && !emu.debug_state().paused(); ++i) emu.run_frame();
    };
    {
        Emulator emu;
        g283_load(emu, prog_park, sizeof(prog_park), true);
        const uint8_t live = emu.port().read(kPort);
        emu.debug_state().breakpoints().add_watchpoint(kPort, WatchType::IO_READ);
        g283_dma1(emu);
        g283_replay(emu, true);
        run_until_paused(emu);
        check("GH283-08",
              "RZX playback: an IO_READ watchpoint stops the machine on the DMA's "
              "replayed read of the watched port",
              emu.debug_state().paused() && emu.debug_state().watch_stop() &&
                  emu.debug_state().watch_stop_addr() == kPort &&
                  !emu.debug_state().watch_stop_is_write() &&
                  emu.mmu().read(kDst) == kRepDma && live != kRepDma,
              fmt("paused=%d stop=%d addr=0x%04X mem=0x%02X live=0x%02X",
                  (int)emu.debug_state().paused(), (int)emu.debug_state().watch_stop(),
                  emu.debug_state().watch_stop_addr(), emu.mmu().read(kDst), live));
    }
    {
        Emulator emu;
        g283_load(emu, prog_in, sizeof(prog_in), true);
        emu.debug_state().breakpoints().add_watchpoint(kPort, WatchType::IO_READ);
        g283_replay(emu, false);
        run_until_paused(emu);
        const Z80Registers r = emu.cpu().get_registers();
        check("GH283-09",
              "RZX playback: an IO_READ watchpoint stops the machine after the "
              "CPU's replayed IN of the watched port",
              emu.debug_state().paused() && r.PC == 0x8005 &&
                  emu.debug_state().watch_stop_addr() == kPort &&
                  ((r.AF >> 8) & 0xFF) == kRepCpu,
              fmt("paused=%d pc=0x%04X addr=0x%04X A=0x%02X",
                  (int)emu.debug_state().paused(), r.PC,
                  emu.debug_state().watch_stop_addr(), (r.AF >> 8) & 0xFF));
    }
    {
        Emulator emu;
        g283_load(emu, prog_in, sizeof(prog_in), true);
        emu.debug_state().breakpoints().add_watchpoint(0xFBFE, WatchType::IO_READ);
        g283_dma1(emu);
        g283_replay(emu, true);
        run_until_paused(emu);
        const Z80Registers r = emu.cpu().get_registers();
        check("GH283-10",
              "and a watchpoint on another port does not stop either replayed read",
              !emu.debug_state().paused() && r.PC == 0x8006 &&
                  emu.mmu().read(kDst) == kRepDma && ((r.AF >> 8) & 0xFF) == kRepCpu,
              fmt("paused=%d pc=0x%04X mem=0x%02X A=0x%02X",
                  (int)emu.debug_state().paused(), r.PC, emu.mmu().read(kDst),
                  (r.AF >> 8) & 0xFF));
    }
    // CAP-EVT Port subscriptions: one on the read port, one on another port.
    {
        Emulator emu;
        g283_load(emu, prog_in, sizeof(prog_in), false);
        emu.debug_state().set_clients_attached(true);
        const uint8_t live = emu.port().read(kPort);
        jnext::dbg::Debugger dbg(emu);
        std::vector<jnext::dbg::Event> hit, other;
        auto sub = [&dbg](uint16_t port, std::vector<jnext::dbg::Event>& out) {
            jnext::dbg::Subscription s;
            s.kind = jnext::dbg::EventKind::Port;
            s.access = jnext::dbg::Access::Read;
            s.filter.port_mask = 0xFFFF; s.filter.port_value = port;
            s.action = jnext::dbg::Action::Continue;
            s.handler = [&out](const jnext::dbg::Event& ev, jnext::dbg::Debugger&) {
                out.push_back(ev);
                return jnext::dbg::Action::Continue;
            };
            dbg.subscribe(1, s);
        };
        sub(kPort, hit);
        sub(0xFBFE, other);
        g283_dma1(emu);
        g283_replay(emu, true);
        emu.run_frame();
        const bool two = hit.size() == 2;
        check("GH283-11",
              "RZX playback: a Port subscription sees the DMA's read and then the "
              "CPU's, each carrying the REPLAYED value, not the live one",
              two && live != kRepDma && live != kRepCpu &&
                  hit[0].source == jnext::dbg::EventSource::Dma &&
                  hit[0].port == kPort && hit[0].value == kRepDma &&
                  hit[1].source == jnext::dbg::EventSource::Cpu &&
                  hit[1].port == kPort && hit[1].value == kRepCpu,
              two ? fmt("src %d/%d value 0x%02X/0x%02X live=0x%02X",
                        static_cast<int>(hit[0].source), static_cast<int>(hit[1].source),
                        hit[0].value, hit[1].value, live)
                  : fmt("deliveries=%zu (want 2)", hit.size()));
        check("GH283-12",
              "and a subscription on another port sees neither",
              other.empty(), fmt("deliveries=%zu (want 0)", other.size()));
    }
}

// ══ Group 26 — zxnDDMA (experimental core 3.03.03, GH #630) ═══════════
//
// ORACLE: doc/design/ZXNDDMA-INTERIM-REQUIREMENTS.md, standing in for the
// not-yet-published new_dma.vhd until GH #632. Requirement IDs (DDMA-G/C/F/P/X/
// D/K/L/R/S/M-n) and open points (OP-n) are that document's, cited on every row
// the way other rows cite VHDL lines. The card's examples (E-cmp, E-ex, E-ext)
// are cited by file:line where a row reproduces their bytes.
//
// Harness: every callback logs its calls ('r'/'w' = 16-bit memory, 'R'/'W' =
// physical memory, 'i'/'o' = I/O) with address and value. "Program" = bytes
// written through port 0x6B (z80_compat = false) unless stated.

struct G26Call { char k; uint32_t a; uint8_t v; };
std::vector<G26Call>  g26_calls;
std::vector<uint8_t>  g26_phys(0x400000, 0);
Dma::Layer2XyInfo     g26_l2;
uint8_t               g26_phys_wait = 0;

using G26Addrs = std::vector<uint32_t>;

G26Addrs g26_of(char k) {
    G26Addrs r;
    for (const auto& c : g26_calls) if (c.k == k) r.push_back(c.a);
    return r;
}

std::string g26_str(const G26Addrs& v) {
    std::string s;
    for (size_t i = 0; i < v.size() && i < 10; ++i) s += fmt("%s%X", i ? "," : "", v[i]);
    if (v.size() > 10) s += fmt(",...(%zu)", v.size());
    return s.empty() ? "-" : s;
}

void g26_attach(Dma& d) {
    d.read_memory  = [](uint16_t a) -> uint8_t { g26_calls.push_back({'r', a, g_mem[a]}); return g_mem[a]; };
    d.write_memory = [](uint16_t a, uint8_t v) { g26_calls.push_back({'w', a, v}); g_mem[a] = v; };
    d.read_phys    = [](uint32_t a) -> uint8_t {
        g26_calls.push_back({'R', a, g26_phys[a & 0x3FFFFF]});
        return g26_phys[a & 0x3FFFFF];
    };
    d.write_phys   = [](uint32_t a, uint8_t v) {
        g26_calls.push_back({'W', a, v});
        g26_phys[a & 0x3FFFFF] = v;
    };
    d.read_io      = [](uint16_t p) -> uint8_t { g26_calls.push_back({'i', p, g_io[p]}); return g_io[p]; };
    d.write_io     = [](uint16_t p, uint8_t v) { g26_calls.push_back({'o', p, v}); g_io[p] = v; };
    d.layer2_xy_info = []() { return g26_l2; };
    d.phys_read_wait_tstates = []() -> uint8_t { return g26_phys_wait; };
}

void g26_fresh(Dma& d, bool ddma = true) {
    d.set_ddma_enabled(ddma);
    d.reset();
    clear_mem();
    clear_io();
    std::fill(g26_phys.begin(), g26_phys.end(), 0);
    g26_calls.clear();
    g26_l2 = Dma::Layer2XyInfo{9, 14, 1};
    g26_phys_wait = 0;
    g26_attach(d);
}

void g26_w(Dma& d, std::initializer_list<int> bytes, bool z80c = false) {
    for (int b : bytes) d.write(static_cast<uint8_t>(b), z80c);
}

// WR0 (A to B, address + length), WR1, WR2, WR4 (continuous, Port B address).
void g26_std(Dma& d, uint16_t a, uint16_t len, uint16_t b,
             uint8_t wr1 = 0x14, uint8_t wr2 = 0x10, uint8_t wr0 = 0x7D) {
    g26_w(d, {wr0, a & 0xFF, a >> 8, len & 0xFF, len >> 8, wr1, wr2, 0xAD, b & 0xFF, b >> 8});
}

int g26_run(Dma& d, int cap = 0x40000) {
    int total = 0;
    while (d.state() == Dma::State::TRANSFERRING && total < cap) {
        const int n = d.execute_burst(16);
        if (n == 0) break;
        total += n;
    }
    return total;
}

// Burst / prescaler runs: one byte per gate opening; 64 clocks at 3.5 MHz is
// timer +512, far past any prescaler used here.
int g26_drive(Dma& d) {
    int total = 0;
    for (int i = 0; i < 200 && d.state() == Dma::State::TRANSFERRING; ++i) {
        total += d.execute_burst(16);
        d.tick_burst_wait(64);
    }
    return total;
}

// The Layer 2 X,Y address a `$DF` form leaves in Port B (ext : low 16 bits).
uint32_t g26_xy(Dma& d, uint8_t mode, uint8_t flags, uint8_t xl, uint8_t xh, uint8_t y) {
    g26_fresh(d);
    g26_l2.mode = mode;
    g26_std(d, 0x8000, 1, 0);
    g26_w(d, {0xDF, flags, xl, xh, y, 0xCF});
    return (static_cast<uint32_t>(d.port_b_ext()) << 16) | d.dst_addr();
}

// Every DDMA register in one string, for a failure detail.
std::string g26_regs(const Dma& d) {
    return fmt("flags=%02X ea=%02X eb=%02X rl=%04X rc=%04X sa=%04X sb=%04X t=%02X f=%02X",
               d.ddma_flags(), d.port_a_ext(), d.port_b_ext(), d.row_length(), d.row_count(),
               d.port_a_stride(), d.port_b_stride(), d.transparent_colour(), d.fill_value());
}

std::vector<uint8_t> g26_state_of(const Dma& d) {
    StateWriter m;
    d.save_state(m);
    std::vector<uint8_t> buf(m.position());
    StateWriter w(buf.data(), buf.size());
    d.save_state(w);
    return buf;
}

// Offsets into an option-on state stream: the 43-byte default block, then the
// zxnDDMA block (Dma::describe_state order).
constexpr size_t kG26Base      = 43;
constexpr size_t kG26Flags     = kG26Base + 0;
constexpr size_t kG26Active    = kG26Base + 1;
constexpr size_t kG26RowPos    = kG26Base + 24;
constexpr size_t kG26RowIdx    = kG26Base + 26;
constexpr size_t kG26SrcRow    = kG26Base + 16;
constexpr size_t kG26Seq       = kG26Base + 28;
constexpr size_t kG26Total     = kG26Base + 31;

void g26_put16(std::vector<uint8_t>& s, size_t off, uint16_t v) { std::memcpy(&s[off], &v, 2); }
void g26_put32(std::vector<uint8_t>& s, size_t off, uint32_t v) { std::memcpy(&s[off], &v, 4); }

bool g26_build_next(Emulator& emu, bool on = true) {
    EmulatorConfig cfg;
    cfg.type = MachineType::ZXN_ISSUE2;
    cfg.rewind_buffer_frames = 0;
    cfg.experimental_core_30303 = on;
    return emu.init(cfg);
}

void g26_prog(Dma& d, std::initializer_list<int> bytes) { g26_w(d, bytes); }

// ── KS3M — the issue 5 board's 4 MB (GH #654), through port 0x6B ─────
//
// DDMA-P-01: 22 address bits, {extended byte bits 5:0, 16-bit address}. Issue 5 wires
// all of them to the SRAM (zxnext.vhd:1644-1658, zxnext_top_issue5.vhd:1224); issues 2
// and 4 leave bit 21 open (zxnext_top_issue2.vhd:2432, zxnext_top_issue4.vhd:2322).

bool ks3_build(Emulator& emu, Board board, MachineType type = MachineType::ZXN_ISSUE2) {
    EmulatorConfig cfg;
    cfg.type = type;
    cfg.rewind_buffer_frames = 0;
    cfg.experimental_core_30303 = true;
    cfg.board = board;
    return emu.init(cfg);
}

// A physical memory-to-memory copy of `len` bytes, A to B; wr1 / wr2 0x14 / 0x10 increment,
// 0x04 / 0x00 decrement.
void ks3_copy(Emulator& emu, uint32_t a, uint32_t b, uint16_t len, uint8_t wr1 = 0x14,
              uint8_t wr2 = 0x10) {
    for (int v : {0xC3, 0xD7, static_cast<int>(a >> 16), 0xDB, static_cast<int>(b >> 16),
                  0x7D, static_cast<int>(a & 0xFF), static_cast<int>((a >> 8) & 0xFF),
                  len & 0xFF, len >> 8, static_cast<int>(wr1), static_cast<int>(wr2), 0xAD,
                  static_cast<int>(b & 0xFF), static_cast<int>((b >> 8) & 0xFF), 0xDF, 0x01,
                  0xCF, 0x87})
        emu.port().out(0x006B, static_cast<uint8_t>(v));
    emu.execute_single_instruction();
}

// A pattern to $300000, its inverse to $100000, then $300000 read back to $068000.
// Returns the sixteen bytes read back.
std::vector<uint8_t> ks3_alias_read(Emulator& emu) {
    for (int i = 0; i < 16; ++i) {
        emu.ram().write(0x064000 + i, static_cast<uint8_t>(0x5A ^ i));
        emu.ram().write(0x066000 + i, static_cast<uint8_t>(~(0x5A ^ i)));
    }
    ks3_copy(emu, 0x064000, 0x300000, 16);
    ks3_copy(emu, 0x066000, 0x100000, 16);
    ks3_copy(emu, 0x300000, 0x068000, 16);
    std::vector<uint8_t> out(16);
    for (int i = 0; i < 16; ++i) out[static_cast<size_t>(i)] = emu.ram().read(0x068000 + i);
    return out;
}

void group_ks3_4mb() {
    set_group("KS3M 4 MB on issue 5 GH654");

    std::vector<uint8_t> pattern(16), inverse(16);
    for (int i = 0; i < 16; ++i) {
        pattern[static_cast<size_t>(i)] = static_cast<uint8_t>(0x5A ^ i);
        inverse[static_cast<size_t>(i)] = static_cast<uint8_t>(~(0x5A ^ i));
    }
    {
        Emulator emu;
        const bool ok = ks3_build(emu, Board::Issue5);
        const auto got = ok ? ks3_alias_read(emu) : std::vector<uint8_t>();
        check("KS3M-20", "issue 5: a pattern written to $300000 and its inverse to $100000, $300000 reads the pattern",
              got == pattern, fmt("first=%02X  DDMA-P-01, -02", got.empty() ? 0 : got[0]));
    }
    {
        Emulator emu;
        const bool ok = ks3_build(emu, Board::Issue4);
        const auto got = ok ? ks3_alias_read(emu) : std::vector<uint8_t>();
        check("KS3M-21", "issue 4: the same reads the inverse, address bit 21 is open (zxnext_top_issue4.vhd:2322)",
              got == inverse, fmt("first=%02X", got.empty() ? 0 : got[0]));
    }
    {
        Emulator emu;
        const bool ok = ks3_build(emu, Board::Issue2);
        const auto got = ok ? ks3_alias_read(emu) : std::vector<uint8_t>();
        check("KS3M-22", "issue 2: the same reads the inverse (zxnext_top_issue2.vhd:2432)",
              got == inverse, fmt("first=%02X", got.empty() ? 0 : got[0]));
    }
    {
        Emulator emu;
        bool ok = ks3_build(emu, Board::Issue5);
        uint8_t a = 0, b = 0, z = 0xFF;
        if (ok) {
            emu.ram().write(0x064000, 0xA1);
            emu.ram().write(0x064001, 0xB2);
            emu.ram().write(0x000000, 0x00);
            ks3_copy(emu, 0x064000, 0x1FFFFF, 2);
            a = emu.ram().read(0x1FFFFF);
            b = emu.ram().read(0x200000);
            z = emu.ram().read(0x000000);
        }
        check("KS3M-23", "issue 5: incrementing from $1FFFFF continues at $200000",
              ok && a == 0xA1 && b == 0xB2 && z == 0x00, fmt("1FFFFF=%02X 200000=%02X 000000=%02X  DDMA-P-05", a, b, z));
    }
    {
        Emulator emu;
        bool ok = ks3_build(emu, Board::Issue5);
        uint8_t i0 = 0, i1 = 0, d0 = 0, d1 = 0;
        if (ok) {
            emu.ram().write(0x064000, 0xA1);
            emu.ram().write(0x064001, 0xB2);
            ks3_copy(emu, 0x064000, 0x3FFFFF, 2);
            i0 = emu.ram().read(0x3FFFFF);
            i1 = emu.ram().read(0x000000);
            emu.ram().write(0x064000, 0xC3);
            emu.ram().write(0x064001, 0xD4);
            ks3_copy(emu, 0x064000, 0x000000, 2, 0x14, 0x00);
            d0 = emu.ram().read(0x000000);
            d1 = emu.ram().read(0x3FFFFF);
        }
        check("KS3M-24", "issue 5: incrementing from $3FFFFF continues at $000000, decrementing from $000000 at $3FFFFF",
              ok && i0 == 0xA1 && i1 == 0xB2 && d0 == 0xC3 && d1 == 0xD4,
              fmt("inc %02X %02X dec %02X %02X  DDMA-P-01, -05", i0, i1, d0, d1));
    }
    {
        Emulator emu;
        const bool ok = ks3_build(emu, Board::Issue5);
        uint8_t v = 0;
        if (ok) {
            emu.ram().write(0x064000, 0x7E);
            ks3_copy(emu, 0x064000, 0xF00000, 1);
            v = emu.ram().read(0x300000);
        }
        check("KS3M-25", "issue 5: extended byte $F0 addresses the same byte as $30 (bits 7:6 dropped)",
              ok && v == 0x7E, fmt("300000=%02X  DDMA-P-01", v));
    }
    {
        Emulator emu;
        const bool ok = ks3_build(emu, Board::Issue5, MachineType::ZX48K);
        uint8_t hi = 0, lo = 0, pg = 0, scr = 0, at = 0;
        size_t high_logged = 1, low_logged = 0;   // screen change log entries
        if (ok) {
            emu.dma().write_phys(0x300000, 0x31);
            emu.dma().write_phys(0x100000, 0x13);
            hi = emu.dma().read_phys(0x300000);
            lo = emu.dma().read_phys(0x100000);
            emu.mmu().write(0x4000, 0x44);
            emu.ram().page_ptr(0x0A)[0] = 0x44;
            emu.mmu().attr_mux_start_frame(116, 32);
            const size_t n0 = emu.mmu().attr_mux5().log_size();
            emu.dma().write_phys(0x254000, 0x99);      // 8K page 0x10A, not page 0x0A
            high_logged = emu.mmu().attr_mux5().log_size() - n0;
            pg = emu.ram().page_ptr(0x0A)[0];
            scr = emu.mmu().read(0x4000);
            at = emu.ram().page_ptr(0x10A)[0];
            emu.dma().write_phys(0x054000, 0x44);      // page 0x0A: the screen's log sees it
            low_logged = emu.mmu().attr_mux5().log_size() - n0 - high_logged;
        }
        check("KS3M-26", "48K on issue 5: $300000 is distinct from $100000; a write to $254000 changes neither page 0x0A nor the screen",
              ok && hi == 0x31 && lo == 0x13 && pg == 0x44 && scr == 0x44 && at == 0x99 &&
                  high_logged == 0 && low_logged == 1,
              fmt("hi=%02X lo=%02X page0A=%02X screen=%02X page10A=%02X logged high=%zu low=%zu", hi, lo, pg, scr, at,
                  high_logged, low_logged));
    }
    {
        Emulator emu;
        bool ok = ks3_build(emu, Board::Issue5);
        size_t high = 99, low = 99;
        if (ok) {
            emu.mmu().attr_mux_start_frame(116, 32);
            emu.mmu().sram_log_arm();
            const size_t n0 = emu.mmu().sram_log().log_size();
            emu.dma().write_phys(0x264000, 0x21);
            const size_t n1 = emu.mmu().sram_log().log_size();
            emu.dma().write_phys(0x064000, 0x22);
            const size_t n2 = emu.mmu().sram_log().log_size();
            high = n1 - n0;
            low = n2 - n1;
        }
        check("KS3M-27", "issue 5: a write to $264000 adds no beam-log entry (Layer 2 cannot fetch there), one to $064000 does (layer2.vhd:172-184)",
              ok && high == 0 && low == 1, fmt("high=%zu low=%zu", high, low));
    }
}

void group26_zxnddma() {
    set_group("G26 zxnDDMA GH630");

    // ── decoding ─────────────────────────────────────────────────────

    // ZDD-01 — DDMA-G-03: without the option `$D7` is a dropped command and
    // the bytes after it are ordinary register writes.
    {
        Dma d; g26_fresh(d, false);
        g26_w(d, {0xC3, 0xD7, 0x7D, 0x00, 0x80, 0x04, 0x00, 0xCF});
        check("ZDD-01", "option off: $D7 is dropped, $7D is parsed as WR0 (A=0x8000, len 4)",
              d.src_addr() == 0x8000 && d.block_length() == 4 && d.port_a_ext() == 0,
              fmt("src=%04X len=%u ea=%02X  DDMA-G-03", d.src_addr(), d.block_length(), d.port_a_ext()));
    }

    // ZDD-02 — DDMA-G-02/-G-03: with the option, port 0x0B (z80_compat) does
    // not decode the new commands either.
    {
        Dma d; g26_fresh(d);
        g26_w(d, {0xC3, 0xD7, 0x7D, 0x00, 0x80, 0x04, 0x00, 0xCF}, true);
        check("ZDD-02", "option on, port 0x0B: $D7 is dropped, $7D is parsed as WR0",
              d.src_addr() == 0x8000 && d.block_length() == 4 && d.port_a_ext() == 0,
              fmt("src=%04X len=%u ea=%02X  DDMA-G-02/-G-03", d.src_addr(), d.block_length(), d.port_a_ext()));
    }

    // ZDD-03 — DDMA-C-02, -F-02, -P-01, -P-07.
    {
        Dma d; g26_fresh(d);
        g26_phys[0x051000] = 0x77;
        g26_w(d, {0xD7, 0x05, 0x7D, 0x00, 0x10, 0x01, 0x00, 0x14, 0x10, 0xAD, 0x00, 0x40,
                  0xDF, 0x01, 0xCF, 0x87});
        g26_run(d);
        check("ZDD-03", "$D7 05 + physical: one physical read at 0x051000, one write at 0x004000, no 16-bit call",
              g26_of('R') == G26Addrs{0x051000} && g26_of('W') == G26Addrs{0x004000} &&
                  g26_of('r').empty() && g26_of('w').empty() && g26_phys[0x4000] == 0x77,
              fmt("R=%s W=%s r=%zu w=%zu  DDMA-C-02/F-02/P-01/P-07", g26_str(g26_of('R')).c_str(),
                  g26_str(g26_of('W')).c_str(), g26_of('r').size(), g26_of('w').size()));
    }

    // ZDD-04 — DDMA-C-03.
    {
        Dma d; g26_fresh(d);
        g26_w(d, {0xDB, 0x06, 0x7D, 0x00, 0x10, 0x01, 0x00, 0x14, 0x10, 0xAD, 0x00, 0x40,
                  0xDF, 0x01, 0xCF, 0x87});
        g26_run(d);
        check("ZDD-04", "$DB 06 + physical: the write is at 0x064000",
              g26_of('W') == G26Addrs{0x064000},
              fmt("W=%s  DDMA-C-03", g26_str(g26_of('W')).c_str()));
    }

    // ZDD-05 — DDMA-C-04 / -F-01: `$DF` without bit 4 takes exactly one byte,
    // and each `$DF` sets every flag.
    {
        Dma d; g26_fresh(d);
        g26_w(d, {0xDF, 0x01, 0x7D, 0x00, 0x90, 0x01, 0x00, 0xCF});
        const bool parsed = d.src_addr() == 0x9000 && d.block_length() == 1 && d.ddma_flags() == 1;
        g26_fresh(d);
        g26_w(d, {0xDF, 0x01, 0xDF, 0x00});
        g26_std(d, 0x8000, 1, 0x9000);
        g26_w(d, {0xCF, 0x87});
        g26_run(d);
        check("ZDD-05", "$DF 01 takes one byte ($7D is WR0); a later $DF 00 turns physical off again",
              parsed && g26_of('r') == G26Addrs{0x8000} && g26_of('R').empty() && g26_of('W').empty(),
              fmt("parsed=%d r=%s R=%zu  DDMA-C-04/F-01", parsed, g26_str(g26_of('r')).c_str(),
                  g26_of('R').size()));
    }

    // ZDD-06 — DDMA-C-04, -F-06, -X-04: `$DF` with bit 4 takes X low, X high, Y.
    {
        Dma d; g26_fresh(d);
        g26_std(d, 0x8000, 1, 0x0000);
        g26_w(d, {0xDF, 0x11, 0x05, 0x00, 0x07, 0xCF, 0x87});
        g26_run(d);
        check("ZDD-06", "$DF 11 05 00 07: three follow bytes, then $CF is a command; write at 0x064507",
              g26_of('W') == G26Addrs{0x064507},
              fmt("W=%s  DDMA-C-04/F-06/X-04", g26_str(g26_of('W')).c_str()));
    }

    // ZDD-07 — DDMA-C-05, -C-09: 16-bit follow fields are low byte first.
    {
        Dma d; g26_fresh(d);
        g26_w(d, {0xE3, 0x34, 0x12, 0xE7, 0x78, 0x56, 0xEB, 0xBC, 0x9A, 0xEF, 0xF0, 0xDE,
                  0x7D, 0x00, 0x80, 0x04, 0x00, 0xCF});
        check("ZDD-07", "$E3 $E7 $EB $EF take 16 bits low byte first; the next $7D is WR0",
              d.row_length() == 0x1234 && d.row_count() == 0x5678 && d.port_a_stride() == 0x9ABC &&
                  d.port_b_stride() == 0xDEF0 && d.src_addr() == 0x8000 && d.block_length() == 4,
              g26_regs(d) + fmt(" src=%04X len=%u  DDMA-C-05/C-09", d.src_addr(), d.block_length()));
    }

    // ZDD-08 — DDMA-C-06, -C-07.
    {
        Dma d; g26_fresh(d);
        g26_w(d, {0xF3, 0xE3, 0xF7, 0xAA});
        check("ZDD-08", "$F3 sets the transparent colour, $F7 the fill value",
              d.transparent_colour() == 0xE3 && d.fill_value() == 0xAA,
              g26_regs(d) + "  DDMA-C-06/C-07");
    }

    // ZDD-09 — DDMA-C-08: `$FB` is ignored and takes no follow byte.
    {
        Dma d; g26_fresh(d);
        g26_w(d, {0xFB, 0x7D, 0x00, 0x80, 0x04, 0x00, 0xCF});
        check("ZDD-09", "$FB is ignored with no follow byte: $7D is WR0",
              d.src_addr() == 0x8000 && d.block_length() == 4,
              fmt("src=%04X len=%u  DDMA-C-08", d.src_addr(), d.block_length()));
    }

    // ZDD-10 — DDMA-F-08, OP-06: flag bits 7:6 are not kept; bit 4 alone
    // decides the follow count.
    {
        Dma d; g26_fresh(d);
        g26_std(d, 0x8000, 1, 0x9000);
        g26_w(d, {0xDF, 0xC1});
        const uint8_t f1 = d.ddma_flags();
        g26_w(d, {0xDF, 0xD1, 0x01, 0x00, 0x02});
        const uint16_t src_before = d.src_addr();
        g26_w(d, {0xCF});
        check("ZDD-10", "$DF C1 keeps bits 5:0 (01); $DF D1 consumes 3 bytes and the $CF after them loads",
              f1 == 0x01 && d.ddma_flags() == 0x11 && src_before == 0 && d.src_addr() == 0x8000,
              fmt("f1=%02X f2=%02X src_before=%04X src=%04X  DDMA-F-08/OP-06", f1, d.ddma_flags(),
                  src_before, d.src_addr()));
    }

    // ZDD-11 — DDMA-G-05: E-cmp:201-215 (the detection probe), both states.
    {
        auto probe = [](Dma& d) {
            g26_w(d, {0x83, 0xC3, 0xD7, 0x04, 0xDB, 0x0B, 0xDF, 0x01,
                      0x83, 0x83, 0x83, 0x83, 0x83, 0x83, 0x83, 0x83,
                      0x7D, 0x50, 0x81, 0x01, 0x00, 0x14, 0x10, 0xAD, 0x51, 0x81,
                      0x82, 0xCF, 0x87});
            g26_run(d);
        };
        Dma on; g26_fresh(on);
        g26_phys[0x048150] = 0x5A; g_mem[0x8150] = 0x5A;
        probe(on);
        const bool on_ok = g26_of('R') == G26Addrs{0x048150} && g26_of('W') == G26Addrs{0x0B8151} &&
                           g26_of('r').empty() && g26_of('w').empty() && g26_phys[0x0B8151] == 0x5A;
        const std::string on_d = g26_str(g26_of('R')) + "/" + g26_str(g26_of('W'));
        Dma off; g26_fresh(off, false);
        g26_phys[0x048150] = 0x5A; g_mem[0x8150] = 0x5A;
        probe(off);
        const bool off_ok = g26_of('w') == G26Addrs{0x8151} && g26_of('R').empty() && g26_of('W').empty() &&
                            g_mem[0x8151] == 0x5A;
        check("ZDD-11", "detection probe E-cmp:201-215: option on writes the marker physically at 0x0B8151; off writes 16-bit 0x8151",
              on_ok && off_ok,
              fmt("on=%s off_w=%s  DDMA-G-05", on_d.c_str(), g26_str(g26_of('w')).c_str()));
    }

    // ── physical addressing ──────────────────────────────────────────

    // ZDD-12 — DDMA-P-05: carry from the low 16 bits into the extended byte.
    {
        Dma d; g26_fresh(d);
        g26_w(d, {0xD7, 0x04});
        g26_std(d, 0xFFFE, 4, 0x2000);
        g26_w(d, {0xDF, 0x01, 0xCF, 0x87});
        g26_run(d);
        check("ZDD-12", "physical increment carries into the extended byte",
              g26_of('R') == G26Addrs{0x04FFFE, 0x04FFFF, 0x050000, 0x050001},
              fmt("R=%s  DDMA-P-05", g26_str(g26_of('R')).c_str()));
    }

    // ZDD-13 — DDMA-P-05: borrow on decrement.
    {
        Dma d; g26_fresh(d);
        g26_w(d, {0xD7, 0x05});
        g26_std(d, 0x0001, 3, 0x2000, 0x04);
        g26_w(d, {0xDF, 0x01, 0xCF, 0x87});
        g26_run(d);
        check("ZDD-13", "physical decrement borrows from the extended byte",
              g26_of('R') == G26Addrs{0x050001, 0x050000, 0x04FFFF},
              fmt("R=%s  DDMA-P-05", g26_str(g26_of('R')).c_str()));
    }

    // ZDD-14 — DDMA-P-06: without the physical flag the address is 16-bit.
    {
        Dma d; g26_fresh(d);
        g26_w(d, {0xD7, 0x05});
        g26_std(d, 0xFFFF, 2, 0x2000);
        g26_w(d, {0xCF, 0x87});
        g26_run(d);
        check("ZDD-14", "physical off: 16-bit wrap through the memory callback, no physical read",
              g26_of('r') == G26Addrs{0xFFFF, 0x0000} && g26_of('R').empty(),
              fmt("r=%s R=%zu  DDMA-P-06", g26_str(g26_of('r')).c_str(), g26_of('R').size()));
    }

    // ZDD-15 — DDMA-P-01: extended bits 7:6 are dropped.
    {
        Dma d; g26_fresh(d);
        g26_w(d, {0xD7, 0xC5});
        g26_std(d, 0x0000, 1, 0x2000);
        g26_w(d, {0xDF, 0x01, 0xCF, 0x87});
        g26_run(d);
        check("ZDD-15", "$D7 C5 addresses 0x050000: extended bits 7:6 are dropped",
              g26_of('R') == G26Addrs{0x050000},
              fmt("R=%s  DDMA-P-01", g26_str(g26_of('R')).c_str()));
    }

    // ZDD-16 — DDMA-P-07, -S-01: the extended byte is loaded at $CF, not live.
    {
        Dma d; g26_fresh(d);
        g26_std(d, 0x1000, 1, 0x2000);
        g26_w(d, {0xD7, 0x05, 0xDF, 0x01, 0xCF, 0xD7, 0x06, 0x87});
        g26_run(d);
        check("ZDD-16", "a $D7 written after $CF does not move the loaded transfer",
              g26_of('R') == G26Addrs{0x051000},
              fmt("R=%s  DDMA-P-07/S-01", g26_str(g26_of('R')).c_str()));
    }

    // ZDD-17 — DDMA-P-08, OP-10, -D-07: physical mode never applies to an I/O port.
    {
        Dma d; g26_fresh(d);
        g26_w(d, {0x7D, 0x00, 0x80, 0x01, 0x00, 0x14, 0x28, 0xAD, 0xDF, 0xFF,
                  0xDB, 0x07, 0xE3, 0x02, 0x00, 0xE7, 0x02, 0x00, 0xDF, 0x03, 0xCF, 0x87});
        g26_run(d);
        check("ZDD-17", "physical + 2D with an I/O Port B: four writes to port 0xFFDF, no physical write",
              g26_of('o') == G26Addrs{0xFFDF, 0xFFDF, 0xFFDF, 0xFFDF} && g26_of('W').empty(),
              fmt("o=%s W=%zu  DDMA-P-08/OP-10/D-07", g26_str(g26_of('o')).c_str(), g26_of('W').size()));
    }

    // ── Layer 2 X,Y ──────────────────────────────────────────────────

    // ZDD-68 — DDMA-P-08, OP-10, -D-07: the same on the SOURCE side (the Port B twin is ZDD-17).
    {
        Dma d; g26_fresh(d);
        g26_w(d, {0x7D, 0xDF, 0xFF, 0x01, 0x00, 0x2C, 0x10, 0xAD, 0x00, 0x40,
                  0xE3, 0x02, 0x00, 0xE7, 0x02, 0x00, 0xEF, 0x02, 0x00, 0xDF, 0x03, 0xCF, 0x87});
        g26_run(d);
        check("ZDD-68", "physical + 2D with an I/O Port A: four reads of port 0xFFDF, no physical read",
              g26_of('i') == G26Addrs{0xFFDF, 0xFFDF, 0xFFDF, 0xFFDF} && g26_of('R').empty() &&
                  g26_of('W') == G26Addrs{0x4000, 0x4001, 0x4002, 0x4003},
              fmt("i=%s R=%zu W=%s  DDMA-P-08/OP-10/D-07", g26_str(g26_of('i')).c_str(), g26_of('R').size(),
                  g26_str(g26_of('W')).c_str()));
    }

    // ZDD-69 — DDMA-R-01: $C3 clears the latched copy of the flags too, not only the register.
    {
        Dma d; g26_fresh(d);
        g26_std(d, 0x8000, 1, 0x4000);
        g26_w(d, {0xE3, 0x02, 0x00, 0xE7, 0x02, 0x00, 0xDF, 0x03, 0xCF, 0x87});
        const uint8_t before = g26_state_of(d)[kG26Active];
        g26_w(d, {0xC3});
        const std::vector<uint8_t> s = g26_state_of(d);
        check("ZDD-69", "$C3 after an enable clears both the flags register and the latched copy",
              before == 0x03 && s[kG26Flags] == 0 && s[kG26Active] == 0,
              fmt("active before=%02X after=%02X flags=%02X  DDMA-R-01", before, s[kG26Active], s[kG26Flags]));
    }

    // ZDD-18 — DDMA-X-02, -X-03: mode 0, row by row, X high ignored.
    {
        Dma d;
        const uint32_t a = g26_xy(d, 0, 0x10, 0x10, 0x01, 0x03);
        check("ZDD-18", "mode 0, bank 9, X=0x0110 Y=3: 0x064310 (X high ignored)",
              a == 0x064310, fmt("a=%06X  DDMA-X-02/X-03", a));
    }

    // ZDD-19 — DDMA-X-04: mode 1, column by column, 9-bit X.
    {
        Dma d;
        const uint32_t a1 = g26_xy(d, 1, 0x10, 0x23, 0x01, 0x45);
        const uint32_t a2 = g26_xy(d, 1, 0x10, 0x23, 0x03, 0x45);
        check("ZDD-19", "mode 1, bank 9, X=0x0123 and X=0x0323 (only bit 0 of X high counts), Y=0x45: both 0x076345",
              a1 == 0x076345 && a2 == 0x076345, fmt("a1=%06X a2=%06X  DDMA-X-04", a1, a2));
    }

    // ZDD-20 — DDMA-X-04: mode 2 (640x256) counts byte columns 0-319.
    {
        Dma d;
        const uint32_t a = g26_xy(d, 2, 0x10, 0x3F, 0x01, 0xFF);
        check("ZDD-20", "mode 2, X=319 Y=255: 0x077FFF",
              a == 0x077FFF, fmt("a=%06X  DDMA-X-04", a));
    }

    // ZDD-21 — DDMA-X-04: mode 3 is column by column too.
    {
        Dma d;
        const uint32_t a = g26_xy(d, 3, 0x10, 0x23, 0x01, 0x45);
        check("ZDD-21", "mode 3 behaves as mode 1",
              a == 0x076345, fmt("a=%06X  DDMA-X-04", a));
    }

    // ZDD-22 — DDMA-F-07: the hidden bit selects NR 0x13, and only with bit 4.
    {
        Dma d;
        const uint32_t hidden = g26_xy(d, 1, 0x31, 0, 0, 0);
        g26_w(d, {0xDF, 0x21, 0xD7, 0x09});
        check("ZDD-22", "$DF 31 uses bank 14 (0x078000); $DF 21 takes one byte and does not recompute",
              hidden == 0x078000 && d.ddma_flags() == 0x21 && d.port_a_ext() == 0x09 && d.port_b_ext() == 0x07,
              fmt("hidden=%06X flags=%02X ea=%02X eb=%02X  DDMA-F-07/X-01", hidden, d.ddma_flags(),
                  d.port_a_ext(), d.port_b_ext()));
    }

    // ZDD-23 — DDMA-X-06: the X,Y form sets the Port B stride to 256, which stays.
    {
        Dma d; g26_fresh(d);
        g26_std(d, 0x8000, 1, 0);
        g26_w(d, {0xDF, 0x10, 0, 0, 0});
        const uint16_t s1 = d.port_b_stride();
        g26_w(d, {0xDF, 0x03});
        const uint16_t s2 = d.port_b_stride();
        g26_w(d, {0xEF, 0x10, 0x00});
        const uint16_t s3 = d.port_b_stride();
        g26_w(d, {0xC3});
        const uint16_t s4 = d.port_b_stride();
        check("ZDD-23", "Port B stride: 256 after X,Y, 256 after a later $DF, 16 after $EF, 0 after $C3",
              s1 == 256 && s2 == 256 && s3 == 16 && s4 == 0,
              fmt("%u %u %u %u  DDMA-X-06", s1, s2, s3, s4));
    }

    // ZDD-24 — DDMA-X-09: a later WR4 overwrites the worked-out low 16 bits only.
    {
        Dma d; g26_fresh(d);
        g26_std(d, 0x8000, 1, 0);
        g26_w(d, {0xDF, 0x11, 0x00, 0x00, 0x00, 0xAD, 0x00, 0x20, 0xCF, 0x87});
        g26_run(d);
        check("ZDD-24", "WR4 after the X,Y form replaces the start address: write at 0x062000",
              g26_of('W') == G26Addrs{0x062000},
              fmt("W=%s  DDMA-X-09", g26_str(g26_of('W')).c_str()));
    }

    // ZDD-25 — DDMA-X-05: without the physical flag the low 16 bits go through the MMU.
    {
        Dma d; g26_fresh(d);
        g26_std(d, 0x8000, 1, 0);
        g26_w(d, {0xDF, 0x10, 0x05, 0x00, 0x07, 0xCF, 0x87});
        g26_run(d);
        check("ZDD-25", "X,Y without physical: 16-bit write at 0x4507, no physical write",
              g26_of('w') == G26Addrs{0x4507} && g26_of('W').empty(),
              fmt("w=%s W=%zu  DDMA-X-05", g26_str(g26_of('w')).c_str(), g26_of('W').size()));
    }

    // ZDD-26 — DDMA-X-10, OP-05: worked out at the Y byte, not at $CF.
    {
        Dma d; g26_fresh(d);
        g26_std(d, 0x8000, 1, 0);
        g26_w(d, {0xDF, 0x11, 0x00, 0x00, 0x00});
        g26_l2.active_bank = 10;
        g26_w(d, {0xCF, 0x87});
        g26_run(d);
        check("ZDD-26", "NR 0x12 changed after the Y byte does not move the target (bank 9: 0x064000)",
              g26_of('W') == G26Addrs{0x064000},
              fmt("W=%s  DDMA-X-10/OP-05", g26_str(g26_of('W')).c_str()));
    }

    // ── rectangles ───────────────────────────────────────────────────

    // ZDD-27 — DDMA-D-01: the block length is not used in 2D.
    {
        Dma d; g26_fresh(d);
        g26_std(d, 0x8000, 1, 0x2000);
        g26_w(d, {0xE3, 0x03, 0x00, 0xE7, 0x02, 0x00, 0xDF, 0x03, 0xCF, 0x87});
        g26_run(d);
        check("ZDD-27", "2D 3 x 2 with WR0 length 1 moves 6 bytes",
              g26_of('W').size() == 6, fmt("W=%zu  DDMA-D-01", g26_of('W').size()));
    }

    // ZDD-28 — DDMA-D-02: strides are added to the row start.
    {
        Dma d; g26_fresh(d);
        g26_w(d, {0xD7, 0x05, 0xDB, 0x06});
        g26_std(d, 0x0000, 1, 0x4000);
        g26_w(d, {0xEB, 0x10, 0x00, 0xEF, 0x00, 0x01, 0xE3, 0x03, 0x00, 0xE7, 0x02, 0x00,
                  0xDF, 0x03, 0xCF, 0x87});
        g26_run(d);
        check("ZDD-28", "2D 3 x 2, strides 16 / 256: rows start at A+16k and B+256k",
              g26_of('R') == G26Addrs{0x050000, 0x050001, 0x050002, 0x050010, 0x050011, 0x050012} &&
              g26_of('W') == G26Addrs{0x064000, 0x064001, 0x064002, 0x064100, 0x064101, 0x064102},
              fmt("R=%s W=%s  DDMA-D-02", g26_str(g26_of('R')).c_str(), g26_str(g26_of('W')).c_str()));
    }

    // ZDD-29 — DDMA-D-03, -P-05: E-ex:420-437, 80K in one run across 64K boundaries.
    {
        Dma d; g26_fresh(d);
        g26_w(d, {0xD7, 0x07, 0xDB, 0x06});
        g26_std(d, 0x8000, 1, 0x4000);
        g26_w(d, {0xE3, 0x00, 0x40, 0xE7, 0x05, 0x00, 0xEB, 0x00, 0x40, 0xEF, 0x00, 0x40,
                  0xDF, 0x01 | 0x02, 0xCF, 0x87});
        g26_run(d);
        const G26Addrs r = g26_of('R'), w = g26_of('W');
        check("ZDD-29", "5 rows of 16K, stride 16K: 0x14000 bytes, byte 0x8000 read at 0x080000, last write at 0x077FFF",
              r.size() == 0x14000 && w.size() == 0x14000 && r[0x8000] == 0x080000 && w.back() == 0x077FFF,
              fmt("n=%zu r8000=%X last=%X  DDMA-D-03/P-05", r.size(), r.size() > 0x8000 ? r[0x8000] : 0,
                  w.empty() ? 0 : w.back()));
    }

    // ZDD-30 — DDMA-P-06: a non-physical 2D transfer wraps its row start in 16 bits.
    {
        Dma d; g26_fresh(d);
        g26_std(d, 0xFF00, 1, 0x4000);
        g26_w(d, {0xEB, 0x00, 0x01, 0xE3, 0x02, 0x00, 0xE7, 0x02, 0x00, 0xDF, 0x02, 0xCF, 0x87});
        g26_run(d);
        check("ZDD-30", "non-physical 2D: row 2 starts at 0xFF00 + 0x100 = 0x0000",
              g26_of('r') == G26Addrs{0xFF00, 0xFF01, 0x0000, 0x0001} && g26_of('R').empty(),
              fmt("r=%s  DDMA-P-06", g26_str(g26_of('r')).c_str()));
    }

    // ZDD-31 — DDMA-D-04, OP-02: a 0 count still moves one byte.
    {
        Dma d; g26_fresh(d);
        g26_std(d, 0x8000, 1, 0x4000);
        g26_w(d, {0xE3, 0x00, 0x00, 0xE7, 0x03, 0x00, 0xDF, 0x02, 0xCF, 0x87});
        g26_run(d);
        const size_t a = g26_of('w').size();
        g26_fresh(d);
        g26_std(d, 0x8000, 1, 0x4000);
        g26_w(d, {0xE3, 0x02, 0x00, 0xE7, 0x00, 0x00, 0xDF, 0x02, 0xCF, 0x87});
        g26_run(d);
        const size_t b = g26_of('w').size();
        check("ZDD-31", "row length 0 x 3 rows moves 3 bytes; 2 x 0 rows moves 2",
              a == 3 && b == 2, fmt("a=%zu b=%zu  DDMA-D-04/OP-02", a, b));
    }

    // ZDD-32 — DDMA-D-06, OP-16: fixed ports inside a row; unsigned strides between rows.
    {
        Dma d; g26_fresh(d);
        g26_std(d, 0x8000, 1, 0x4000, 0x24);
        g26_w(d, {0xE3, 0x04, 0x00, 0xE7, 0x02, 0x00, 0xDF, 0x02, 0xCF, 0x87});
        g26_run(d);
        const G26Addrs fixed = g26_of('r');
        Dma e; g26_fresh(e);
        g26_std(e, 0x8000, 1, 0x4000, 0x04);
        g26_w(e, {0xEB, 0x10, 0x00, 0xE3, 0x02, 0x00, 0xE7, 0x02, 0x00, 0xDF, 0x02, 0xCF, 0x87});
        g26_run(e);
        check("ZDD-32", "fixed source reads one address 8 times; a decrementing one reads A, A-1, A+16, A+15",
              fixed == G26Addrs(8, 0x8000) && g26_of('r') == G26Addrs{0x8000, 0x7FFF, 0x8010, 0x800F},
              fmt("fixed=%s dec=%s  DDMA-D-06/OP-16", g26_str(fixed).c_str(), g26_str(g26_of('r')).c_str()));
    }

    // ZDD-33 — DDMA-D-08, OP-01: strides belong to ports, not to source/destination.
    {
        Dma d; g26_fresh(d);
        g26_std(d, 0x4000, 1, 0x9000, 0x14, 0x10, 0x79);   // B to A: source B, destination A
        g26_w(d, {0xEB, 0x10, 0x00, 0xEF, 0x00, 0x01, 0xE3, 0x02, 0x00, 0xE7, 0x02, 0x00,
                  0xDF, 0x02, 0xCF, 0x87});
        g26_run(d);
        check("ZDD-33", "B to A: the source (B) steps 256 per row, the destination (A) 16",
              g26_of('r') == G26Addrs{0x9000, 0x9001, 0x9100, 0x9101} &&
              g26_of('w') == G26Addrs{0x4000, 0x4001, 0x4010, 0x4011},
              fmt("r=%s w=%s  DDMA-D-08/OP-01", g26_str(g26_of('r')).c_str(), g26_str(g26_of('w')).c_str()));
    }

    // ZDD-34 — DDMA-D-01, OP-04: the end of block comes after the last byte of the last row.
    {
        Dma d; g26_fresh(d);
        int ints = 0;
        d.on_interrupt = [&ints]() { ++ints; };
        g26_std(d, 0x8000, 1, 0x4000);
        g26_w(d, {0xE3, 0x03, 0x00, 0xE7, 0x02, 0x00, 0xDF, 0x02, 0xCF, 0x87});
        bool early_ok = true;
        for (int i = 0; i < 5; ++i) {
            d.execute_burst(1);
            if (!(read_status(d) & 0x20) || ints != 0) early_ok = false;   // bit 5 = end-of-block NOT reached
        }
        d.execute_burst(1);
        const bool end = !(read_status(d) & 0x20);
        check("ZDD-34", "2D 3 x 2: end of block only after byte 6, one interrupt callback, counter 6",
              early_ok && end && ints == 1 && d.counter() == 6,
              fmt("early=%d end=%d ints=%d counter=%u  DDMA-D-01/OP-04", early_ok, end, ints, d.counter()));
    }

    // ZDD-35 — DDMA-D-07, OP-21: burst + prescaler across rows, one byte per gate opening.
    {
        Dma d; g26_fresh(d);
        program_burst_prescaled(d, 0x8000, 0x4000, 1, 1, false);
        // program_burst_prescaled ended with LOAD + ENABLE: stop, add the 2D values, load again.
        g26_w(d, {0x83, 0xE3, 0x02, 0x00, 0xE7, 0x02, 0x00, 0xDF, 0x02, 0xCF, 0x87});
        std::vector<int> per_call;
        for (int i = 0; i < 8 && d.state() == Dma::State::TRANSFERRING; ++i) {
            per_call.push_back(d.execute_burst(16));
            d.tick_burst_wait(64);
        }
        const std::vector<int> want{1, 1, 1, 1, 0};
        check("ZDD-35", "burst + prescaler, 2 x 2: one byte per gate opening, none extra at the row boundary",
              per_call == want && d.state() == Dma::State::IDLE && g26_of('w').size() == 4,
              fmt("calls=%zu n0=%d n1=%d n2=%d n3=%d n4=%d state=%d  DDMA-D-07/OP-21", per_call.size(),
                  per_call.size() > 0 ? per_call[0] : -1, per_call.size() > 1 ? per_call[1] : -1,
                  per_call.size() > 2 ? per_call[2] : -1, per_call.size() > 3 ? per_call[3] : -1,
                  per_call.size() > 4 ? per_call[4] : -1, (int)d.state()));
    }

    // ZDD-36 — DDMA-S-04, OP-20: auto restart repeats the whole rectangle.
    {
        Dma d; g26_fresh(d);
        g26_w(d, {0xA2});
        g26_std(d, 0x8000, 1, 0x4000);
        g26_w(d, {0xEB, 0x00, 0x01, 0xE3, 0x02, 0x00, 0xE7, 0x02, 0x00, 0xDF, 0x02, 0xCF, 0x87});
        for (int i = 0; i < 3; ++i) d.execute_burst(16);
        G26Addrs r = g26_of('r');
        if (r.size() > 8) r.resize(8);
        check("ZDD-36", "auto restart: the second pass reads row 0 again from the start",
              r == G26Addrs{0x8000, 0x8001, 0x8100, 0x8101, 0x8000, 0x8001, 0x8100, 0x8101},
              fmt("r=%s  DDMA-S-04/OP-20", g26_str(r).c_str()));
    }

    // ZDD-37 — DDMA-S-02, -S-05, OP-03: working addresses after a rectangle, and $D3.
    {
        Dma d; g26_fresh(d);
        g26_std(d, 0x8000, 1, 0x4000);
        g26_w(d, {0xEB, 0x00, 0x01, 0xE3, 0x02, 0x00, 0xE7, 0x02, 0x00, 0xDF, 0x02, 0xCF, 0x87});
        g26_run(d);
        g26_w(d, {0xBB, 0x18});                       // read mask: Port A low, high
        const uint8_t lo = d.read(false), hi = d.read(false);
        g26_calls.clear();
        g26_w(d, {0xD3, 0x87});
        g26_run(d);
        check("ZDD-37", "after a rectangle Port A reads back the next row start 0x8200; $D3 $87 draws the next rectangle from it",
              lo == 0x00 && hi == 0x82 && g26_of('r') == G26Addrs{0x8200, 0x8201, 0x8300, 0x8301},
              fmt("readback=%02X%02X r=%s  DDMA-S-02/S-05/OP-03", hi, lo, g26_str(g26_of('r')).c_str()));
    }

    // ── transparent colour and fill ──────────────────────────────────

    // ZDD-38 — DDMA-K-01, -K-02.
    {
        Dma d; g26_fresh(d);
        const uint8_t src[4] = {0xE3, 0x01, 0xE3, 0x02};
        for (int i = 0; i < 4; ++i) { g_mem[0x8000 + i] = src[i]; g_mem[0x9000 + i] = 0x55; }
        g26_std(d, 0x8000, 4, 0x9000);
        g26_w(d, {0xDF, 0x04, 0xF3, 0xE3, 0xCF, 0x87});
        g26_run(d);
        check("ZDD-38", "transparent 0xE3: the key bytes are not written, both addresses still move",
              g_mem[0x9000] == 0x55 && g_mem[0x9001] == 0x01 && g_mem[0x9002] == 0x55 && g_mem[0x9003] == 0x02,
              fmt("dst=%02X %02X %02X %02X  DDMA-K-01/K-02", g_mem[0x9000], g_mem[0x9001], g_mem[0x9002],
                  g_mem[0x9003]));
    }

    // ZDD-39 — DDMA-F-04: the colour set but the flag off writes everything.
    {
        Dma d; g26_fresh(d);
        const uint8_t src[4] = {0xE3, 0x01, 0xE3, 0x02};
        for (int i = 0; i < 4; ++i) { g_mem[0x8000 + i] = src[i]; g_mem[0x9000 + i] = 0x55; }
        g26_std(d, 0x8000, 4, 0x9000);
        g26_w(d, {0xF3, 0xE3, 0xCF, 0x87});
        g26_run(d);
        check("ZDD-39", "transparent colour set, flag off: all four bytes are written",
              g_mem[0x9000] == 0xE3 && g_mem[0x9001] == 0x01 && g_mem[0x9002] == 0xE3 && g_mem[0x9003] == 0x02,
              fmt("dst=%02X %02X %02X %02X  DDMA-F-04", g_mem[0x9000], g_mem[0x9001], g_mem[0x9002],
                  g_mem[0x9003]));
    }

    // ZDD-40 — OP-18: a skipped byte raises no Byte event; the counter still counts it.
    {
        Dma d; g26_fresh(d);
        DebugState ds;
        jnext::dbg::EventTable et;
        ds.set_event_table(&et);
        ds.set_clients_attached(true);
        d.set_debug_state(&ds);
        d.set_events_armed(false, true, false);
        const uint8_t src[4] = {0xE3, 0x01, 0xE3, 0x02};
        for (int i = 0; i < 4; ++i) g_mem[0x8000 + i] = src[i];
        g26_std(d, 0x8000, 4, 0x9000);
        g26_w(d, {0xDF, 0x04, 0xF3, 0xE3, 0xCF, 0x87});
        g26_run(d);
        size_t bytes = 0;
        for (size_t i = 0; i < et.size(); ++i)
            if (et.at(i).kind == jnext::dbg::EventKind::Dma &&
                et.at(i).sub_kind == static_cast<uint8_t>(jnext::dbg::DmaEventKind::Byte)) ++bytes;
        d.set_debug_state(nullptr);
        check("ZDD-40", "transparent 4-byte transfer, two bytes skipped: 2 Byte events, counter 4",
              bytes == 2 && d.counter() == 4, fmt("events=%zu counter=%u  OP-18", bytes, d.counter()));
    }

    // ZDD-41 — OP-08: the I/O write is skipped too.
    {
        Dma d; g26_fresh(d);
        const uint8_t src[4] = {0xE3, 0x01, 0xE3, 0x02};
        for (int i = 0; i < 4; ++i) g_mem[0x8000 + i] = src[i];
        g26_std(d, 0x8000, 4, 0x1234, 0x14, 0x28);
        g26_w(d, {0xDF, 0x04, 0xF3, 0xE3, 0xCF, 0x87});
        g26_run(d);
        check("ZDD-41", "transparent with an I/O destination: only the two non-key bytes reach the port",
              g26_of('o') == G26Addrs{0x1234, 0x1234} && g_io[0x1234] == 0x02,
              fmt("o=%s last=%02X  OP-08", g26_str(g26_of('o')).c_str(), g_io[0x1234]));
    }

    // ZDD-42 — DDMA-L-01: fill reads nothing, from memory or from an I/O port.
    {
        Dma d; g26_fresh(d);
        for (int i = 0; i < 4; ++i) g_mem[0x9000 + i] = 0x55;
        g26_std(d, 0x8000, 4, 0x9000);
        g26_w(d, {0xF7, 0xAA, 0xDF, 0x08, 0xCF, 0x87});
        g26_run(d);
        const bool mem_ok = g26_of('r').empty() && g26_of('R').empty() && g26_of('i').empty() &&
                            g_mem[0x9000] == 0xAA && g_mem[0x9003] == 0xAA;
        Dma e; g26_fresh(e);
        g26_std(e, 0x0030, 4, 0x9000, 0x1C);
        g26_w(e, {0xF7, 0xAA, 0xDF, 0x08, 0xCF, 0x87});
        g26_run(e);
        const bool io_ok = g26_of('r').empty() && g26_of('R').empty() && g26_of('i').empty() &&
                           g_mem[0x9000] == 0xAA && g_mem[0x9003] == 0xAA;
        check("ZDD-42", "fill: no read callback of any kind (memory or I/O source), every byte is the fill value",
              mem_ok && io_ok, fmt("mem_ok=%d io_ok=%d  DDMA-L-01", mem_ok, io_ok));
    }

    // ZDD-43 — OP-07: transparency tests the byte on its way to the destination.
    {
        Dma d; g26_fresh(d);
        g26_std(d, 0x8000, 4, 0x9000);
        g26_w(d, {0xF7, 0xE3, 0xF3, 0xE3, 0xDF, 0x0C, 0xCF, 0x87});
        g26_run(d);
        const size_t same = g26_of('w').size();
        Dma e; g26_fresh(e);
        g26_std(e, 0x8000, 4, 0x9000);
        g26_w(e, {0xF7, 0xAA, 0xF3, 0xE3, 0xDF, 0x0C, 0xCF, 0x87});
        g26_run(e);
        check("ZDD-43", "fill + transparent: a fill value equal to the key writes nothing, any other writes all",
              same == 0 && g26_of('w').size() == 4,
              fmt("same=%zu other=%zu  OP-07", same, g26_of('w').size()));
    }

    // ZDD-71 — OP-07: without the transparent flag a byte equal to the key is written like any other.
    {
        Dma d; g26_fresh(d);
        for (int i = 0; i < 4; ++i) g_mem[0x8000 + i] = 0xE3;
        g26_std(d, 0x8000, 4, 0x9000);
        g26_w(d, {0xF3, 0xE3, 0xDF, 0x00, 0xCF, 0x87});
        g26_run(d);
        check("ZDD-71", "transparent flag clear: bytes equal to the key colour are all written",
              g26_of('w').size() == 4 && g_mem[0x9000] == 0xE3 && g_mem[0x9003] == 0xE3,
              fmt("w=%zu b0=%02X  OP-07", g26_of('w').size(), g_mem[0x9000]));
    }

    // ZDD-44 — OP-09: in fill mode the addresses still move.
    {
        Dma d; g26_fresh(d);
        g26_std(d, 0x8000, 4, 0x9000);
        g26_w(d, {0xF7, 0xAA, 0xDF, 0x08, 0xCF, 0x87});
        g26_run(d);
        g26_w(d, {0xBB, 0x18});
        const uint8_t lo = d.read(false), hi = d.read(false);
        check("ZDD-44", "fill 4 bytes: Port A reads back 0x8004",
              lo == 0x04 && hi == 0x80, fmt("readback=%02X%02X  OP-09", hi, lo));
    }

    // ── reset ────────────────────────────────────────────────────────

    const std::initializer_list<int> g26_full_setup = {
        0xD7, 0x05, 0xDB, 0x06, 0xE3, 0x34, 0x12, 0xE7, 0x78, 0x56, 0xEB, 0x01, 0x02,
        0xEF, 0x03, 0x04, 0xF3, 0x11, 0xF7, 0x22, 0xDF, 0x1F, 0x01, 0x00, 0x02};

    // ZDD-45 — DDMA-R-01: $C3 clears every register of the zxnDDMA.
    {
        Dma d; g26_fresh(d);
        g26_w(d, g26_full_setup);
        const bool set = d.ddma_flags() != 0 && d.port_a_ext() != 0 && d.port_b_ext() != 0 &&
                         d.row_length() != 0 && d.row_count() != 0 && d.port_a_stride() != 0 &&
                         d.port_b_stride() != 0 && d.transparent_colour() != 0 && d.fill_value() != 0;
        const std::string before = g26_regs(d);
        g26_w(d, {0xC3});
        const bool clear = d.ddma_flags() == 0 && d.port_a_ext() == 0 && d.port_b_ext() == 0 &&
                           d.row_length() == 0 && d.row_count() == 0 && d.port_a_stride() == 0 &&
                           d.port_b_stride() == 0 && d.transparent_colour() == 0 && d.fill_value() == 0;
        check("ZDD-45", "$C3 clears the flags, both extended bytes, row length and count, both strides, colour and fill",
              set && clear, "before: " + before + " after: " + g26_regs(d) + "  DDMA-R-01");
    }

    // ZDD-46 — DDMA-R-02: $C3 leaves addresses, direction, port types, modes, length, read mask.
    {
        Dma d; g26_fresh(d);
        g26_w(d, g26_full_setup);
        g26_w(d, {0x79, 0x23, 0x81, 0x05, 0x00, 0x1C, 0x20, 0xCD, 0x78, 0x56, 0xBB, 0x18});
        g26_w(d, {0xC3, 0xCF});
        const uint8_t lo = d.read(false), hi = d.read(false);
        const Dma::DebugView v = d.debug_view();
        check("ZDD-46", "after $C3 and $CF: B to A, A=0x8123 (I/O, inc), B=0x5678 (memory, fixed), length 5, burst, read mask Port A",
              !d.dir_a_to_b() && d.dst_addr() == 0x8123 && d.src_addr() == 0x5678 && d.block_length() == 5 &&
                  v.port_a_io && !v.port_b_io && d.src_addr_mode() == Dma::AddrMode::FIXED &&
                  d.dst_addr_mode() == Dma::AddrMode::INCREMENT && d.transfer_mode() == Dma::TransferMode::BURST &&
                  lo == 0x23 && hi == 0x81,
              fmt("dir=%d dst=%04X src=%04X len=%u io=%d/%d read=%02X%02X  DDMA-R-02", d.dir_a_to_b(), d.dst_addr(),
                  d.src_addr(), d.block_length(), v.port_a_io, v.port_b_io, hi, lo));
    }

    // ZDD-47 — DDMA-R-04, OP-12: a machine reset clears the whole block, working state included.
    {
        Dma d; g26_fresh(d);
        g26_std(d, 0x8000, 1, 0x4000);
        g26_w(d, g26_full_setup);
        g26_w(d, {0xDF, 0x03, 0xE3, 0x03, 0x00, 0xE7, 0x02, 0x00, 0xCF, 0x87});
        d.execute_burst(3);                                // stopped half way through the rectangle
        g26_w(d, {0xDF, 0x11, 0x05});                      // and a follow sequence left pending
        d.reset();
        Dma fresh_dma; g26_fresh(fresh_dma);
        const std::vector<uint8_t> a = g26_state_of(d), b = g26_state_of(fresh_dma);
        check("ZDD-47", "reset(): the state stream equals a fresh option-on DMA's, and the option stays on",
              a == b && a.size() == kG26Total && d.ddma_enabled(),
              fmt("same=%d size=%zu (want %zu) enabled=%d  DDMA-R-04/OP-12", a == b, a.size(), kG26Total,
                  d.ddma_enabled()));
    }

    // ZDD-48 — DDMA-R-03, -S-03: the short reload ($1D lo hi, $DF with X,Y, $CF $87).
    {
        Dma d; g26_fresh(d);
        const uint8_t s1[6] = {0xE3, 0x01, 0x02, 0xE3, 0x03, 0x04};
        const uint8_t s2[6] = {0x05, 0xE3, 0x06, 0xE3, 0x07, 0x08};
        for (int i = 0; i < 6; ++i) { g26_phys[0x008000 + i] = s1[i]; g26_phys[0x008100 + i] = s2[i]; }
        g26_std(d, 0x8000, 1, 0x0000);
        g26_w(d, {0xE3, 0x03, 0x00, 0xE7, 0x02, 0x00, 0xEB, 0x03, 0x00,
                  0xF3, 0xE3, 0xDF, 0x17, 0x02, 0x00, 0x05, 0xCF, 0x87});
        g26_run(d);
        const G26Addrs first = g26_of('W');
        g26_calls.clear();
        g26_w(d, {0x1D, 0x00, 0x81, 0xDF, 0x17, 0x07, 0x00, 0x01, 0xCF, 0x87});
        g26_run(d);
        const G26Addrs second = g26_of('W');
        check("ZDD-48",
              "second shape from the short reload: same size and transparency at the new X,Y (X=7 Y=1: base 0x064701)",
              first == G26Addrs{0x064206, 0x064207, 0x064306, 0x064307} &&
                  second == G26Addrs{0x064701, 0x064703, 0x064802, 0x064803},
              fmt("first=%s second=%s  DDMA-R-03/S-03", g26_str(first).c_str(), g26_str(second).c_str()));
    }

    // ZDD-49 — OP-13: the state is one engine's, only the decoding is port-gated.
    {
        Dma d; g26_fresh(d);
        g26_std(d, 0x8000, 2, 0x9000);
        g26_w(d, {0xDF, 0x01});
        g26_w(d, {0xCF, 0x87}, true);                      // from port 0x0B
        g26_run(d);
        const G26Addrs r = g26_of('R');
        check("ZDD-49", "flags set on port 0x6B apply to a transfer started from port 0x0B",
              !r.empty() && r.front() == 0x008000 && g26_of('r').empty(),
              fmt("R=%s r=%zu  OP-13", g26_str(r).c_str(), g26_of('r').size()));
    }

    // ZDD-50 — OP-15: a 2-cycle physical read takes the SRAM read wait (+1 T, as #633), a fill none.
    // Both ports are programmed to 2-cycle timing ($54 $02, $50 $02): 4 bytes = 4 x (2 + 1 + 2) = 20 T.
    {
        auto prog = [](Dma& d, uint8_t flags) {
            g26_w(d, {0x7D, 0x00, 0x80, 0x04, 0x00, 0x54, 0x02, 0x50, 0x02, 0xAD, 0x00, 0x90, 0xDF, flags, 0xCF, 0x87});
        };
        Dma d; g26_fresh(d);
        g26_phys_wait = 1;
        prog(d, 0x01);
        d.execute_burst(16);
        const uint32_t copy = d.last_burst_read_wait_tstates(), copy_t = d.last_burst_tstates();
        Dma e; g26_fresh(e);
        g26_phys_wait = 1;
        prog(e, 0x09);
        e.execute_burst(16);
        check("ZDD-50", "2-cycle physical copy of 4 bytes with a 1 T read wait: 4 waits, 20 T; physical fill: 0 waits",
              copy == 4 && copy_t == 20 && e.last_burst_read_wait_tstates() == 0,
              fmt("copy=%u t=%u fill=%u  OP-15", copy, copy_t, e.last_burst_read_wait_tstates()));
    }

    // ZDD-51 — DDMA-L-02, OP-19: a fill byte has no read cycles: it costs its write cycles only (3 of the
    // default 3 + 3), half a copy byte ("twice as fast", the card's guide and its example 1).
    {
        auto burst_t = [](bool fill) -> int {
            Emulator emu;
            if (!g26_build_next(emu)) return -1;
            g23_set_speed(emu, 2);                          // 14 MHz: no 28 MHz wait
            emu.nextreg().write(0x54, 0x20);
            Dma& d = emu.dma();
            g26_prog(d, {0x7D, 0x00, 0x80, 0x08, 0x00, 0x14, 0x10, 0xAD, 0x00, 0x90});
            if (fill) g26_prog(d, {0xF7, 0xAA, 0xDF, 0x08});
            g26_prog(d, {0xCF, 0x87});
            return emu.execute_single_instruction();
        };
        const int tf = burst_t(true), tc = burst_t(false);
        check("ZDD-51", "8-byte burst at 14 MHz: fill 24 T (8 x 3 write cycles), copy 48 T (8 x (3 + 3))",
              tf == 24 && tc == 48, fmt("fill=%d copy=%d  DDMA-L-02/OP-19", tf, tc));
    }

    // ZDD-52 — DDMA-K-03, OP-19: a transparent byte costs the same as an opaque one.
    {
        Emulator emu;
        int t = -1;
        bool skipped = false;
        if (g26_build_next(emu)) {
            g23_set_speed(emu, 2);
            emu.nextreg().write(0x54, 0x20);
            Dma& d = emu.dma();
            // Even source bytes equal the transparent colour 0xE3 (skipped), odd ones are 0x10 + i (written).
            for (int i = 0; i < 8; ++i) {
                emu.mmu().write(0x8000 + i, (i % 2 == 0) ? 0xE3 : static_cast<uint8_t>(0x10 + i));
                emu.mmu().write(0x9000 + i, 0x55);
            }
            g26_prog(d, {0x7D, 0x00, 0x80, 0x08, 0x00, 0x14, 0x10, 0xAD, 0x00, 0x90,
                         0xF3, 0xE3, 0xDF, 0x04, 0xCF, 0x87});
            t = emu.execute_single_instruction();
            skipped = true;
            for (int i = 0; i < 8; ++i)
                skipped = skipped && emu.mmu().read(0x9000 + i) == ((i % 2 == 0) ? 0x55 : 0x10 + i);
        }
        check("ZDD-52", "8-byte burst at 14 MHz with 4 transparent bytes (left unwritten) = 48 T, the copy's",
              t == 48 && skipped, fmt("t=%d  DDMA-K-03/OP-19", t));
    }

    // ZDD-53 — DDMA-P-03: a physical access reaches the SRAM, never the bank 5 BRAM.
    {
        Emulator emu;
        bool ok = false; std::string det = "init failed";
        if (g26_build_next(emu)) {
            emu.mmu().bank5_vram()[0] = 0x3C;
            emu.dma().write_phys(0x054000, 0xA5);
            const uint8_t sram = emu.ram().read(0x054000), vram = emu.mmu().bank5_vram()[0];
            const uint8_t rd = emu.dma().read_phys(0x054000);
            ok = sram == 0xA5 && vram == 0x3C && rd == 0xA5;
            det = fmt("sram=%02X vram=%02X read=%02X", sram, vram, rd);
        }
        check("ZDD-53", "physical write to 0x054000 lands in the SRAM byte, not in bank5_vram; the read returns the SRAM byte",
              ok, det + "  DDMA-P-03");
    }

    // ZDD-54 — DDMA-P-04: the SRAM layout is the 3.02.03 one: page n at 0x40000 + n * 0x2000.
    {
        Emulator emu;
        bool ok = false; std::string det = "init failed";
        if (g26_build_next(emu)) {
            emu.dma().write_phys(0x0B8151, 0x5B);
            emu.nextreg().write(0x57, 60);                  // slot 7 (0xE000) -> 8K page 60
            const uint8_t v = emu.mmu().read(0xE151);
            ok = v == 0x5B;
            det = fmt("cpu=%02X", v);
        }
        check("ZDD-54", "physical 0x0B8151 is the byte the CPU sees at 0xE151 with 8K page 60 mapped",
              ok, det + "  DDMA-P-04");
    }

    // ZDD-55 — DDMA-P-02: issue 2 leaves SRAM address bit 21 unconnected.
    {
        Emulator emu;
        bool ok = false; std::string det = "init failed";
        if (g26_build_next(emu)) {
            emu.dma().write_phys(0x064000, 0x96);
            const uint8_t v = emu.dma().read_phys(0x264000);
            ok = v == 0x96;
            det = fmt("read=%02X", v);
        }
        check("ZDD-55", "physical 0x264000 reads the byte written at 0x064000 (2 MB wrap)",
              ok, det + "  DDMA-P-02");
    }

    // ZDD-56 — OP-11: below 0x40000 the SRAM holds the ROMs, and physical mode writes them.
    {
        Emulator emu;
        bool ok = false; std::string det = "init failed";
        if (g26_build_next(emu)) {
            emu.mmu().set_boot_rom_enabled(false);
            emu.dma().write_phys(0x000000, 0x5A);
            const uint8_t a = emu.mmu().read(0x0000);
            emu.dma().write_phys(0x000000, 0xA5);
            const uint8_t b = emu.mmu().read(0x0000);
            ok = a == 0x5A && b == 0xA5;
            det = fmt("cpu=%02X,%02X", a, b);
        }
        check("ZDD-56", "a physical write to 0x000000 is what the CPU reads at 0x0000: no write protection",
              ok, det + "  OP-11");
    }

    // ZDD-57 — the SRAM beam log sees physical writes (Layer 2 replay).
    {
        Emulator emu;
        bool ok = false; std::string det = "init failed";
        if (g26_build_next(emu)) {
            for (int i = 0; i < 6; ++i) emu.ram().write(0x70000 + i, static_cast<uint8_t>(0x11 + i));
            emu.mmu().attr_mux_start_frame(116, 32);
            emu.mmu().sram_log_arm();
            const size_t before = emu.mmu().sram_log().log_size();
            Dma& d = emu.dma();
            g26_prog(d, {0xD7, 0x07, 0xDB, 0x06, 0x7D, 0x00, 0x00, 0x01, 0x00, 0x14, 0x10, 0xAD, 0x00, 0x40,
                         0xE3, 0x03, 0x00, 0xE7, 0x02, 0x00, 0xEB, 0x03, 0x00, 0xEF, 0x00, 0x01,
                         0xDF, 0x03, 0xCF, 0x87});
            emu.execute_single_instruction();
            const size_t after = emu.mmu().sram_log().log_size();
            ok = emu.mmu().sram_log().recording() && after - before == 6;
            det = fmt("log %zu -> %zu", before, after);
        }
        check("ZDD-57", "a physical 2D write of 6 bytes into a Layer 2 bank adds 6 entries to the SRAM beam log",
              ok, det + "  sram_beam_log.h writers");
    }

    // ZDD-58 — DDMA-X-01: the X,Y form through the production port path and NR 0x12 / 0x70.
    {
        Emulator emu;
        bool ok = false; std::string det = "init failed";
        if (g26_build_next(emu)) {
            emu.nextreg().write(0x12, 9);
            emu.nextreg().write(0x70, 0x10);               // 320x256
            emu.ram().write(0x70000, 0x77);
            Dma& d = emu.dma();
            g26_prog(d, {0xD7, 0x07, 0x7D, 0x00, 0x00, 0x01, 0x00, 0x14, 0x10, 0xAD, 0x00, 0x00,
                         0xDF, 0x11, 0x01, 0x00, 0x02, 0xCF, 0x87});
            emu.execute_single_instruction();
            const uint8_t v = emu.ram().read(0x064102);
            ok = v == 0x77;
            det = fmt("byte=%02X", v);
        }
        check("ZDD-58", "NR 0x12 = 9, NR 0x70 = 0x10, X=1 Y=2: the byte lands at 0x064102",
              ok, det + "  DDMA-X-01");
    }

    // ZDD-59 — OP-15 under #631: with the option a physical read takes no 28 MHz wait either
    // (ContentionModel::sram_wait28_armed() is false), even on a 2-cycle read, the only kind the wait
    // can stretch: 8 x (2 + 2) = 32 T at 28 MHz and at 14 MHz.
    {
        auto copy_t = [](uint8_t speed) -> int {
            Emulator emu;
            if (!g26_build_next(emu)) return -1;
            g23_set_speed(emu, speed);
            Dma& d = emu.dma();
            g26_prog(d, {0xD7, 0x07, 0xDB, 0x07, 0x7D, 0x00, 0x00, 0x08, 0x00, 0x54, 0x02, 0x50, 0x02, 0xAD, 0x00, 0x20,
                         0xDF, 0x01, 0xCF, 0x87});
            return emu.execute_single_instruction();
        };
        const int t28 = copy_t(3), t14 = copy_t(2);
        check("ZDD-59", "8-byte 2-cycle physical copy: 32 T at 28 MHz and at 14 MHz (the option has no read wait)",
              t28 == 32 && t14 == 32, fmt("t28=%d t14=%d  OP-15, GH #631", t28, t14));
    }

    // ZDD-60 — the option reaches the DMA.
    {
        Emulator a, b;
        EmulatorConfig cfg;
        cfg.type = MachineType::ZXN_ISSUE2;
        cfg.rewind_buffer_frames = 0;
        const bool ia = a.init(cfg);
        cfg.experimental_core_30303 = true;
        const bool ib = b.init(cfg);
        check("ZDD-60", "the DMA is a zxnDDMA only with experimental_core_30303",
              ia && ib && !a.dma().ddma_enabled() && b.dma().ddma_enabled(),
              fmt("off=%d on=%d", a.dma().ddma_enabled(), b.dma().ddma_enabled()));
    }

    // ZDD-61 — KNOWN DIVERGENCE note of Mmu::phys_read: on a 48K, SRAM is its RAM pages only.
    {
        Emulator emu;
        EmulatorConfig cfg;
        cfg.type = MachineType::ZX48K;
        cfg.rewind_buffer_frames = 0;
        cfg.experimental_core_30303 = true;
        bool ok = false; std::string det = "init failed";
        if (emu.init(cfg)) {
            emu.dma().write_phys(0x054000, 0x6C);
            const uint8_t screen = emu.mmu().read(0x4000);
            const uint8_t below = emu.dma().read_phys(0x010000);
            ok = screen == 0x6C && below == 0xFF;
            det = fmt("screen=%02X below=%02X", screen, below);
        }
        check("ZDD-61", "48K: a physical write to 0x054000 is the first ULA screen byte; below 0x40000 reads 0xFF",
              ok, det + "  Mmu::phys_read non-Next mapping");
    }

    // ── state: save, load, hostile streams ───────────────────────────

    // ZDD-62 — mid-sequence and mid-2D state survives a save and a load.
    {
        // (a) a $DF waiting for its Y byte.
        Dma d1; g26_fresh(d1);
        g26_std(d1, 0x8000, 1, 0);
        g26_w(d1, {0xDF, 0x11, 0x05, 0x00});
        const std::vector<uint8_t> s = g26_state_of(d1);
        Dma d2; g26_fresh(d2);
        StateReader r(s.data(), s.size());
        d2.load_state(r);
        g26_w(d1, {0x07, 0xCF});
        g26_w(d2, {0x07, 0xCF});
        const bool seq_ok = d2.port_b_ext() == d1.port_b_ext() && d2.dst_addr() == d1.dst_addr() &&
                            d1.dst_addr() == 0x4507 && d1.port_b_ext() == 0x06;
        // (b) halfway through a rectangle.
        Dma d3; g26_fresh(d3);
        g26_std(d3, 0x8000, 1, 0x4000);
        g26_w(d3, {0xEB, 0x00, 0x01, 0xE3, 0x03, 0x00, 0xE7, 0x02, 0x00, 0xDF, 0x02, 0xCF, 0x87});
        d3.execute_burst(3);
        const std::vector<uint8_t> s2 = g26_state_of(d3);
        Dma d4; g26_fresh(d4);
        StateReader r2(s2.data(), s2.size());
        d4.load_state(r2);
        g26_calls.clear();
        g26_run(d3);
        const G26Addrs t3 = g26_of('w');
        g26_calls.clear();
        g26_run(d4);
        const G26Addrs t4 = g26_of('w');
        const bool mid_ok = t3 == t4 && t3.size() == 3 && d3.state() == Dma::State::IDLE &&
                            d4.state() == Dma::State::IDLE;
        // (c) the default block stays 43 bytes, the zxnDDMA block 31 more.
        Dma off; g26_fresh(off, false);
        const size_t n_off = g26_state_of(off).size();
        check("ZDD-62", "state saved mid-sequence and mid-2D resumes identically; option off writes 43 bytes, on 74",
              seq_ok && mid_ok && n_off == kG26Base && s.size() == kG26Total,
              fmt("seq=%d mid=%d off=%zu on=%zu", seq_ok, mid_ok, n_off, s.size()));
    }

    // ZDD-63 — a hostile state stream cannot loop or overrun: it ends the block after one byte.
    {
        Dma src; g26_fresh(src);
        g26_std(src, 0x8000, 4, 0x4000);
        g26_w(src, {0xE3, 0x04, 0x00, 0xE7, 0x04, 0x00, 0xDF, 0x02, 0xCF, 0x87});
        src.execute_burst(2);
        std::vector<uint8_t> s = g26_state_of(src);
        s[kG26Flags]  = 0xFF;
        s[kG26Active] = 0x82;
        g26_put16(s, kG26RowPos, 0xFFFF);
        g26_put16(s, kG26RowIdx, 0xFFFF);
        g26_put32(s, kG26SrcRow, 0xFFFFFFFF);
        Dma d; g26_fresh(d);
        StateReader r(s.data(), s.size());
        d.load_state(r);
        g26_calls.clear();
        const int n = d.execute_burst(16);
        check("ZDD-63", "hostile flags / row position / row index: flags masked to 0x3F, at most one byte moves, the block ends",
              d.ddma_flags() == 0x3F && n <= 1 && d.state() == Dma::State::IDLE &&
                  !(read_status(d) & 0x20),
              fmt("flags=%02X n=%d state=%d  OP-06/D-04", d.ddma_flags(), n, (int)d.state()));
    }

    // ZDD-64 — an out-of-range follow-sequencer ordinal is refused and the field keeps its value.
    {
        Dma src; g26_fresh(src);
        std::vector<uint8_t> s = g26_state_of(src);
        s[kG26Seq] = 0x7F;
        Dma d; g26_fresh(d);
        g26_w(d, {0xDF});                                   // sequencer: waiting for the flags byte
        StateReader r(s.data(), s.size());
        jnext::save::BinReadDesc bd(r);
        Dma probe; g26_fresh(probe);
        probe.describe_state(bd);
        const bool refused = bd.failed();
        StateReader r2(s.data(), s.size());
        d.load_state(r2);
        g26_w(d, {0x05});                                   // taken as the flags only if the sequencer kept its value
        check("ZDD-64", "ordinal 0x7F in ddma_seq: the walk reports a failure and the pre-load sequencer value is kept",
              refused && d.ddma_flags() == 0x05, fmt("refused=%d flags=%02X", refused, d.ddma_flags()));
    }

    // ZDD-65 — OP-22: a fixed memory port still steps by its stride between rows.
    {
        Dma d; g26_fresh(d);
        g26_std(d, 0x8000, 1, 0x4000, 0x24);
        g26_w(d, {0xEB, 0x10, 0x00, 0xE3, 0x02, 0x00, 0xE7, 0x02, 0x00, 0xDF, 0x02, 0xCF, 0x87});
        g26_run(d);
        check("ZDD-65", "fixed Port A, stride 16: reads 0x8000, 0x8000, 0x8010, 0x8010",
              g26_of('r') == G26Addrs{0x8000, 0x8000, 0x8010, 0x8010},
              fmt("r=%s  OP-22/D-06", g26_str(g26_of('r')).c_str()));
    }

    // ZDD-66 — OP-22, DDMA-X-06: the stride the X,Y form left applies to a fixed I/O port.
    {
        Dma d; g26_fresh(d);
        g26_std(d, 0x8000, 1, 0x0000);
        g26_w(d, {0xDF, 0x10, 0x00, 0x00, 0x00, 0xCF, 0x87});
        g26_run(d);
        g26_calls.clear();
        g26_w(d, {0x7D, 0x00, 0x80, 0x01, 0x00, 0x14, 0x28, 0xAD, 0xFE, 0x00, 0xDF, 0x02,
                  0xE3, 0x02, 0x00, 0xE7, 0x02, 0x00, 0xCF, 0x87});
        g26_run(d);
        check("ZDD-66", "no $C3 after an X,Y transfer: a fixed I/O Port B steps 256 per row (ports 0x00FE, 0x00FE, 0x01FE, 0x01FE)",
              g26_of('o') == G26Addrs{0x00FE, 0x00FE, 0x01FE, 0x01FE},
              fmt("o=%s  OP-22/X-06", g26_str(g26_of('o')).c_str()));
    }

    // ZDD-67 — OP-23: a $DF written while a burst waits on its prescaler changes the registers only.
    {
        Dma d; g26_fresh(d);
        program_burst_prescaled(d, 0x8000, 0x4000, 1, 1, false);
        g26_w(d, {0x83, 0xEB, 0x00, 0x01, 0xE3, 0x02, 0x00, 0xE7, 0x02, 0x00, 0xDF, 0x02, 0xCF, 0x87});
        g26_calls.clear();
        d.execute_burst(16);                                // byte 1, then the prescaler wait
        g26_w(d, {0xDF, 0x00});
        g26_drive(d);
        const G26Addrs r = g26_of('r');
        const uint8_t f_after = d.ddma_flags();
        // The next enable runs 1D: WR0 length 1 means one byte.
        g26_calls.clear();
        g26_w(d, {0xCF, 0x87});
        d.execute_burst(16);
        const uint32_t next_t = d.last_burst_tstates();
        check("ZDD-67", "flags latched at enable: the transfer in flight keeps 2D (4 bytes at the 2D addresses), the next one runs 1D",
              r == G26Addrs{0x8000, 0x8001, 0x8100, 0x8101} && f_after == 0 && g26_of('r').size() == 1 &&
                  next_t == 6,
              fmt("r=%s flags=%02X next=%zu t=%u  OP-23", g26_str(r).c_str(), f_after, g26_of('r').size(), next_t));
    }

    // ZDD-70 — OP-23/OP-19: the fill cost follows the flags latched at enable, not a later $DF.
    {
        Dma d; g26_fresh(d);
        program_burst_prescaled(d, 0x8000, 0x4000, 4, 1, false);
        g26_w(d, {0x83, 0xEB, 0x00, 0x01, 0xE3, 0x02, 0x00, 0xE7, 0x02, 0x00, 0xDF, 0x08, 0xCF, 0x87});
        d.execute_burst(16);                                // byte 1, then the prescaler wait
        g26_w(d, {0xDF, 0x00});
        d.tick_burst_wait(64);
        const int n = d.execute_burst(16);                  // byte 2 of the fill that is still in flight
        const uint32_t t = d.last_burst_tstates();
        check("ZDD-70", "a $DF written mid-fill leaves the cost at the fill rate: byte 2 costs its 3 write cycles",
              n == 1 && t == 3 && d.ddma_flags() == 0,
              fmt("n=%d t=%u flags=%02X  OP-23, OP-19", n, t, d.ddma_flags()));
    }

    // ZDD-81 — the per-byte cycles of the zxnDDMA loop are the default loop's (GH #633): read + write cycles
    // from the WR1/WR2 timing codes, +1 only on a 2-cycle read the wait callback stretches.
    {
        auto burst = [](uint8_t flags, int rd_t, int wr_t, bool wait, bool mem_cb, uint32_t* wait_out) -> uint32_t {
            Dma d; g26_fresh(d);
            if (wait) {
                if (mem_cb) d.read_mem_wait_tstates = [](uint16_t) -> uint8_t { return 1; };
                g26_phys_wait = 1;
            }
            g26_w(d, {0x7D, 0x00, 0x80, 0x04, 0x00, 0x54, rd_t, 0x50, wr_t, 0xAD, 0x00, 0x90, 0xDF, flags, 0xCF, 0x87});
            d.execute_burst(16);
            if (wait_out) *wait_out = d.last_burst_read_wait_tstates();
            return d.last_burst_tstates();
        };
        uint32_t w2 = 0, w3 = 0, wp = 0, wf = 0;
        const uint32_t m2 = burst(0x20, 2, 2, true, true, &w2);    // memory, 2-cycle read, +1 each
        const uint32_t m3 = burst(0x20, 1, 1, true, true, &w3);    // 3-cycle read: callback not consulted
        const uint32_t p2 = burst(0x01, 2, 2, true, false, &wp);   // physical, 2-cycle read, +1 each
        const uint32_t f2 = burst(0x08, 2, 2, true, true, &wf);    // fill: no read cycles, no wait
        const uint32_t t4 = burst(0x20, 3, 3, false, false, nullptr);   // 4 + 4 cycles
        uint32_t wp3 = 9;
        const uint32_t p3 = burst(0x01, 1, 1, true, false, &wp3);  // physical, 3-cycle read: callback not consulted
        check("ZDD-81", "zxnDDMA loop cycles: 2+2 with wait 4 x 5 = 20; 3+3 never waits 24; physical 2+2 20, 3+3 24 with no wait; fill 4 x 2 = 8; 4+4 = 32",
              m2 == 20 && w2 == 4 && m3 == 24 && w3 == 0 && p2 == 20 && wp == 4 && f2 == 8 && wf == 0 && t4 == 32 && p3 == 24 && wp3 == 0,
              fmt("m2=%u/%u m3=%u/%u p2=%u/%u p3=%u/%u f2=%u/%u t4=%u  dma.vhd:307-379, GH #633", m2, w2, m3, w3, p2, wp, p3, wp3, f2, wf, t4));
    }

    // ZDD-82 — the write of a byte lands after its read cycles and the earlier bytes' cycles (the clock
    // the emulator timestamps a port 0xFE write with, Emulator::port_fe_write_time): 3, 9, 15 at 3 + 3.
    {
        Dma d; g26_fresh(d);
        std::vector<uint32_t> at;
        d.write_memory = [&](uint16_t, uint8_t) { at.push_back(d.last_burst_tstates()); };
        g26_w(d, {0x7D, 0x00, 0x80, 0x03, 0x00, 0x14, 0x10, 0xAD, 0x00, 0x90, 0xDF, 0x20, 0xCF, 0x87});
        d.execute_burst(16);
        check("ZDD-82", "zxnDDMA loop: byte n's write sees 6(n-1) + 3 CPU clocks accumulated",
              at == std::vector<uint32_t>{3, 9, 15} && d.last_burst_tstates() == 18,
              fmt("n=%zu a0=%u a1=%u a2=%u total=%u  Emulator::port_fe_write_time", at.size(),
                  at.size() > 0 ? at[0] : 0, at.size() > 1 ? at[1] : 0, at.size() > 2 ? at[2] : 0, d.last_burst_tstates()));
    }

    // ZDD-72..75 — the arbitration lines the zxnDDMA loop repeats from the default loop, run through it
    // with $DF $20 (hidden screen, no X,Y: plain 1D semantics, but the DDMA loop).
    // ZDD-72 — twin of 20.2: an IM2 DMA delay mid-transfer releases the bus (dma.vhd:427-428).
    {
        Dma d; g26_fresh(d);
        g26_std(d, 0x8000, 4, 0x9000);
        g26_w(d, {0xDF, 0x20, 0xCF, 0x87});
        d.execute_burst(1);
        const bool held = d.cpu_busreq_n() == false;
        d.set_dma_delay(true);
        d.execute_burst(1);
        check("ZDD-72", "zxnDDMA loop: dma_delay mid-transfer releases the bus (twin of 20.2)",
              held && d.cpu_busreq_n() == true, fmt("held=%d busreq_n=%d  dma.vhd:427-428", held, (int)d.cpu_busreq_n()));
    }
    // ZDD-73 — twin of burst mode: one byte per enable without a prescaler.
    {
        Dma d; g26_fresh(d);
        g26_w(d, {0x7D, 0x00, 0x80, 0x04, 0x00, 0x14, 0x10, 0xCD, 0x00, 0x90, 0xDF, 0x20, 0xCF, 0x87});
        const int n = d.execute_burst(16);
        check("ZDD-73", "zxnDDMA loop: burst mode moves one byte per enable",
              n == 1 && d.state() == Dma::State::TRANSFERRING, fmt("n=%d state=%d  dma.vhd:441-449", n, (int)d.state()));
    }
    // ZDD-74 — twin of 17.4: status bit 0 (at least one byte transferred) after the first byte.
    {
        Dma d; g26_fresh(d);
        g26_std(d, 0x8000, 4, 0x9000);
        g26_w(d, {0xDF, 0x20, 0xCF, 0x87});
        d.execute_burst(1);
        g26_w(d, {0xBF});
        const uint8_t st = d.read(false);
        check("ZDD-74", "zxnDDMA loop: status bit 0 is set after the first byte", (st & 1) == 1, fmt("status=%02X  dma.vhd:265", st));
    }
    // ZDD-75 — twin of 12.5: a burst prescaler wait releases the bus, the end of the wait takes it back.
    {
        Dma d; g26_fresh(d);
        g26_w(d, {0x7D, 0x00, 0x80, 0x02, 0x00, 0x14, 0x50, 0x21, 0x01, 0xCD, 0x00, 0x90, 0xDF, 0x20, 0xCF, 0x87});
        d.execute_burst(1000);
        const bool released = d.cpu_busreq_n() == true;
        d.set_turbo(0);
        d.tick_burst_wait(8);
        check("ZDD-75", "zxnDDMA loop: burst prescaler wait releases the bus, its end re-requests it (twin of 12.5)",
              released && d.cpu_busreq_n() == false, fmt("released=%d busreq_n=%d  dma.vhd:441-460", released, (int)d.cpu_busreq_n()));
    }

    // ZDD-76 — DDMA-P-07, OP-01: B to A physical takes the source extended byte from Port B, the destination's from Port A.
    {
        Dma d; g26_fresh(d);
        g26_w(d, {0x79, 0x00, 0x40, 0x04, 0x00, 0x14, 0x10, 0xAD, 0x00, 0x80, 0xD7, 0x05, 0xDB, 0x06, 0xDF, 0x01, 0xCF, 0x87});
        g26_run(d);
        check("ZDD-76", "B to A, physical, ext A=05 B=06: reads 0x068000.., writes 0x054000..",
              g26_of('R') == G26Addrs{0x068000, 0x068001, 0x068002, 0x068003} &&
                  g26_of('W') == G26Addrs{0x054000, 0x054001, 0x054002, 0x054003},
              fmt("R=%s W=%s  DDMA-P-07/OP-01", g26_str(g26_of('R')).c_str(), g26_str(g26_of('W')).c_str()));
    }

    // ZDD-77 — OP-23: a WR3 enable latches the flags like $87 does.
    {
        auto prog = [](Dma& d) {
            g26_std(d, 0x8000, 1, 0x4000);
            g26_w(d, {0xE3, 0x02, 0x00, 0xE7, 0x02, 0x00, 0xEF, 0x02, 0x00, 0xDF, 0x03, 0xCF});
        };
        Dma a; g26_fresh(a); prog(a); g26_w(a, {0x87}); g26_run(a);
        const G26Addrs ra = g26_of('R'), wa = g26_of('W');
        Dma b; g26_fresh(b); prog(b); g26_w(b, {0xC0}); g26_run(b);
        check("ZDD-77", "WR3 enable runs the same 2D physical transfer as $87",
              ra.size() == 4 && wa.size() == 4 && g26_of('R') == ra && g26_of('W') == wa,
              fmt("ref R=%zu W=%zu wr3 R=%s W=%s  OP-23", ra.size(), wa.size(), g26_str(g26_of('R')).c_str(),
                  g26_str(g26_of('W')).c_str()));
    }

    // ZDD-78 — OP-23: an auto-restart latches the flags again; a $DF 00 written during the first pass governs the second.
    {
        Dma d; g26_fresh(d);
        g26_w(d, {0xA2});
        g26_std(d, 0x8000, 1, 0x4000);
        g26_w(d, {0xEB, 0x00, 0x01, 0xE3, 0x02, 0x00, 0xE7, 0x02, 0x00, 0xDF, 0x02, 0xCF, 0x87});
        d.execute_burst(2);
        g26_w(d, {0xDF, 0x00});
        for (int i = 0; i < 4; ++i) d.execute_burst(16);
        G26Addrs r = g26_of('r');
        if (r.size() > 6) r.resize(6);
        check("ZDD-78", "auto restart: the second pass runs 1D when $DF 00 was written during the first",
              r == G26Addrs{0x8000, 0x8001, 0x8100, 0x8101, 0x8000, 0x8000},
              fmt("r=%s  OP-23", g26_str(r).c_str()));
    }

    // ZDD-79 — OP-03: $D3 after a stop part-way through a row makes the working addresses the new row starts.
    {
        Dma d; g26_fresh(d);
        g26_std(d, 0x8000, 1, 0x4000);
        g26_w(d, {0xEB, 0x00, 0x01, 0xE3, 0x04, 0x00, 0xE7, 0x02, 0x00, 0xDF, 0x02, 0xCF, 0x87});
        d.execute_burst(2);
        g26_w(d, {0x83});
        g26_calls.clear();
        g26_w(d, {0xD3, 0x87});
        g26_run(d);
        check("ZDD-79", "$D3 after a stop at byte 2 of a 4 x 2 rectangle: rows run from 0x8002 and 0x8102",
              g26_of('r') == G26Addrs{0x8002, 0x8003, 0x8004, 0x8005, 0x8102, 0x8103, 0x8104, 0x8105},
              fmt("r=%s  OP-03", g26_str(g26_of('r')).c_str()));
    }

    // ZDD-80 — boundary of the 48K physical map: 0x03FFFF is below the SRAM floor, 0x040000 is RAM page 0 (CPU 0xC000).
    {
        Emulator emu;
        EmulatorConfig cfg;
        cfg.type = MachineType::ZX48K;
        cfg.rewind_buffer_frames = 0;
        cfg.experimental_core_30303 = true;
        bool ok = false; std::string det = "init failed";
        if (emu.init(cfg)) {
            const uint8_t top0 = emu.ram().read(0x1FFFFF), mid0 = emu.ram().read(0x1E0000);
            emu.dma().write_phys(0x03FFFF, 0x11);
            emu.dma().write_phys(0x020000, 0x22);
            // Below the floor the page index wraps (uint8_t) onto the top of the 2 MB RAM: the
            // write must be dropped, not land at 0x1FFFFF / 0x1E0000.
            const bool dropped = emu.ram().read(0x1FFFFF) == top0 && emu.ram().read(0x1E0000) == mid0;
            emu.dma().write_phys(0x040000, 0x5A);
            const uint8_t below = emu.dma().read_phys(0x03FFFF);
            const uint8_t page0 = emu.mmu().read(0xC000);
            const uint8_t back = emu.dma().read_phys(0x040000);
            ok = below == 0xFF && page0 == 0x5A && back == 0x5A && dropped;
            det = fmt("below=%02X c000=%02X back=%02X dropped=%d", below, page0, back, dropped);
        }
        check("ZDD-80", "48K: 0x03FFFF reads 0xFF (a write there is lost), a write below 0x040000 is dropped (top of RAM intact), a write to 0x040000 is RAM page 0 at CPU 0xC000, read back",
              ok, det + "  Mmu::phys_read/phys_write floor");
    }

    // GH230-11..13 — group 24's twin on the zxnDDMA loop (GH #230 re-entrancy): an I/O write to
    // port 0x253B can soft-reset the machine and reassign dma_.write_io while the loop is on the stack.
    {
        Dma dma;
        g26_fresh(dma);
        g230_dma              = &dma;
        g230_token            = std::make_shared<int>(0);
        g230_use_count_seen   = 0;
        g230_own_capture_seen = 0;
        g230_calls            = 0;
        struct Payload { uint8_t b[64]; };
        Payload mine{};
        std::memset(mine.b, 0xA5, sizeof(mine.b));
        dma.write_io = [tok = g230_token, mine](uint16_t p, uint8_t v) {
            ++g230_calls;
            g_io[p] = v;
            g230_dma->write_io = [](uint16_t pp, uint8_t vv) { g_io[pp] = vv; };
            g230_use_count_seen = g230_token.use_count();
            const auto held = g230_churn();
            g230_own_capture_seen = *static_cast<const volatile uint8_t*>(&mine.b[0]);
            (void)tok;
            (void)held;
        };
        g26_phys[0x008000] = 0xAB;
        g26_w(dma, {0x7D, 0x00, 0x80, 0x01, 0x00, 0x14, 0x28, 0xAD, 0x3B, 0x25, 0xDF, 0x03, 0xCF, 0x87});
        g26_run(dma);
        check("GH230-11", "zxnDDMA loop: write_io still alive when Emulator::init() would reassign it mid-burst",
              g230_calls == 1 && g230_use_count_seen == 2,
              fmt("calls=%d use_count=%ld (want 1 / 2)", g230_calls, g230_use_count_seen));
        check("GH230-12", "zxnDDMA loop: the executing write_io reads its own capture after the reassignment",
              g230_own_capture_seen == 0xA5, fmt("capture=0x%02X (want 0xA5)", g230_own_capture_seen));
        check("GH230-13", "zxnDDMA loop: the burst still delivered the byte to the I/O destination",
              g_io[0x253B] == 0xAB, fmt("io[0x253B]=0x%02X (want 0xAB)", g_io[0x253B]));
        g230_dma = nullptr;
        g230_token.reset();
    }

    // S6-DMA-DEFAULTS-01/02 — the §12.2 gate for the zxnDDMA block: every declared default is the
    // value reset() leaves, and the gate saw the fields (so a pass cannot mean it checked nothing).
    {
        Dma d; g26_fresh(d);
        g26_std(d, 0x8000, 1, 0x4000);
        g26_w(d, g26_full_setup);
        g26_w(d, {0xDF, 0x03, 0xE3, 0x03, 0x00, 0xE7, 0x02, 0x00, 0xCF, 0x87});
        d.execute_burst(2);
        g26_w(d, {0xDF, 0x11});                             // a follow sequence left pending
        d.reset();
        jnext::save::DefaultCheckDesc dc;
        d.describe_state(dc);
        std::string detail;
        for (const auto& m : dc.mismatches())
            detail += fmt("%s declared=%s actual=%s; ", m.field.c_str(), m.declared.c_str(), m.actual.c_str());
        check("S6-DMA-DEFAULTS-01", "every declared default of the zxnDDMA block equals the value reset() leaves",
              dc.mismatches().empty(), detail);
        // 18 zxnDDMA fields declare a default (flags, active flags, two extended bytes, row length and
        // count, two strides, colour, fill, two extended working bytes, two row starts, row position and
        // index, sequencer, pending X); the 36 fields of the 43-byte default block (dma.cpp describe_state:
        // 16 up to read_mask, 6 more up to status_end_of_block, 4 up to z80_compat, 3 up to
        // in_waiting_cycles, 7 bus-arbitration fields) declare none.
        check("S6-DMA-DEFAULTS-02", "the gate saw 18 defaulted fields and the 36 required fields of the default block",
              dc.defaulted() == 18 && dc.undefaulted() == 36,
              fmt("defaulted=%zu undefaulted=%zu", dc.defaulted(), dc.undefaulted()));
    }
}

// ══ Group 27 — GH #634: ULA contention and +3 WAIT on DMA bus cycles ══════
//
// Oracle: zxula.vhd:582-600 (clock stop / +3 wait), dma.vhd:140-155 and :307-379 (strobes on falling edges,
// WAIT sampled in READ_4/WRITE_4), zxnext.vhd:1828-1844, 4441-4496, and zxnext_top_issue2.vhd:1104-1131 (the
// CPU clock is stopped, not stretched). Literals are derived by hand in the plan (doc/testing/
// DMA-TEST-PLAN-DESIGN.md, section 24) from kPat48 / kPatP3 at h = 2k (k = T-state offset from the start).
// Setup of every full-Emulator row: FUSE counter at the ULA origin (hc, vc) = (0, 0) + n T-states.

bool dws_build(Emulator& emu, MachineType type) {
    EmulatorConfig cfg;
    cfg.type = type;
    cfg.rewind_buffer_frames = 0;
    return emu.init(cfg);
}

// The ULA counter origin + n T-states, as the FUSE counter.
uint32_t dws_origin(Emulator& emu, uint32_t plus) {
    const auto& t = emu.video_timing();
    const uint32_t per_line = static_cast<uint32_t>(t.hc_max() + 1) / 2u;
    const uint32_t into = static_cast<uint32_t>(t.ula_prefetch_origin_hc()) / 2u;
    return static_cast<uint32_t>(t.display_origin().vc) * per_line + into + plus;
}

void dws_seek(Emulator& emu, uint32_t plus) { emu.cpu().tstates_ref() = dws_origin(emu, plus); }

// Program a DMA (A->B, continuous unless `r4` says otherwise) through `w`. Port A is the source, port B the
// destination; timing bytes ta/tb = -1: none (reset "01", 3 cycles); `prescaler` >= 0 follows tb.
void dws_program(const std::function<void(uint8_t)>& w, bool aio, uint16_t a, bool bio, uint16_t b,
                 uint16_t len, int ta, int tb, int prescaler = -1, uint8_t r4 = 0xAD) {
    w(0x7D);
    w(static_cast<uint8_t>(a & 0xFF)); w(static_cast<uint8_t>(a >> 8));
    w(static_cast<uint8_t>(len & 0xFF)); w(static_cast<uint8_t>(len >> 8));
    const uint8_t r1 = aio ? 0x2C : 0x14;
    if (ta < 0) w(r1); else { w(static_cast<uint8_t>(r1 | 0x40)); w(static_cast<uint8_t>(ta)); }
    const uint8_t r2 = bio ? 0x28 : 0x10;
    if (tb < 0) w(r2);
    else {
        w(static_cast<uint8_t>(r2 | 0x40)); w(static_cast<uint8_t>(tb));
        if (prescaler >= 0) w(static_cast<uint8_t>(prescaler));
    }
    w(r4);
    w(static_cast<uint8_t>(b & 0xFF)); w(static_cast<uint8_t>(b >> 8));
    w(0xCF); w(0x87);
}

struct DwsRun {
    bool ok = false;
    int t = 0;
};

// One full-Emulator DMA step: build `type`, run `pre`, put the FUSE counter at origin + plus (or at `raw` when
// raw >= 0), program the burst through the DMA's own write port and run ONE step.
DwsRun dws_burst(MachineType type, bool aio, uint16_t a, bool bio, uint16_t b, int ta, int tb,
                 const std::function<void(Emulator&)>& pre = {}, int64_t raw = -1, uint32_t plus = 0,
                 uint16_t len = 8) {
    DwsRun r;
    Emulator emu;
    if (!dws_build(emu, type)) return r;
    if (pre) pre(emu);
    if (raw >= 0) emu.cpu().tstates_ref() = static_cast<uint32_t>(raw); else dws_seek(emu, plus);
    dws_program([&](uint8_t v) { emu.dma().write(v, false); }, aio, a, bio, b, len, ta, tb);
    r.t = emu.execute_single_instruction();
    r.ok = true;
    return r;
}

// Bare Dma with a stubbed contention hook, 4 mem->mem bytes (3+3) etc.
struct DwsCall { uint16_t addr; Dma::BusCycle kind; uint8_t clocks; uint32_t at; };

// A burst-mode DMA behind prescaler 0xFF on `emu`: byte 1 (0x8000 -> 0x9000) runs at FUSE counter 0 (border:
// no contention), leaving the DMA in its prescaler wait with the bus released and DMA_timer_s = 48.
void dws_burst_wait(Emulator& emu) {
    emu.cpu().tstates_ref() = 0;
    dws_program([&](uint8_t v) { emu.dma().write(v, false); }, false, 0x8000, false, 0x9000, 8, -1, 0x21, 0xFF, 0xCD);
    emu.execute_single_instruction();
}

// Then run ONE CPU step at origin + plus with the code `code` at `pc`; returns {T-states, timer delta}.
struct DwsCpu { int t = 0; int timer = 0; uint16_t pc = 0; uint16_t sp = 0; };
DwsCpu dws_cpu_step(Emulator& emu, uint32_t plus, uint16_t pc, const std::vector<uint8_t>& code,
                    uint16_t hl, uint16_t bc, uint16_t sp, bool ei = false, bool nmi = false) {
    for (size_t i = 0; i < code.size(); ++i) emu.mmu().write(static_cast<uint16_t>(pc + i), code[i]);
    dws_seek(emu, plus);
    auto regs = emu.cpu().get_registers();
    regs.PC = pc; regs.HL = hl; regs.BC = bc; regs.SP = sp;
    regs.IFF1 = regs.IFF2 = ei ? 1 : 0;
    regs.IM = 1;
    regs.halted = false;
    emu.cpu().set_registers(regs);
    if (ei) emu.cpu().request_interrupt(0xFF);
    if (nmi) emu.cpu().request_nmi();
    const uint16_t before = emu.dma().dma_timer();
    DwsCpu r;
    r.t = emu.execute_single_instruction();
    r.timer = static_cast<int>(emu.dma().dma_timer()) - before;
    const auto after = emu.cpu().get_registers();
    r.pc = after.PC; r.sp = after.SP;
    return r;
}

Dma* g_dws_dma = nullptr;
std::vector<uint32_t> g_dws_strobe;
std::vector<DwsCall> g_dws_calls;

void group27_dma_bus_contention() {
    set_group("G27 DMA Bus-Cycle Contention");

    // 48K, 3.5 MHz: memory cycles are stretched on their first clock only (zxula.vhd:587-595).
    {
        auto fill = [](Emulator& e) { for (int i = 0; i < 16; ++i) e.mmu().write(static_cast<uint16_t>(0x4000 + i), 0x11); };
        const auto r = dws_burst(MachineType::ZX48K, false, 0x4000, false, 0x8000, -1, -1, fill);
        check("DWS-01", "48K 3.5 MHz mem->mem 8 bytes 3+3 from bank 5 at the ULA origin: read clock 1 is stopped by "
              "contention; phase locks to 8 T per byte (zxula.vhd:587-595)",
              r.ok && r.t == 62, fmt("t=%d (want 62)", r.t));
    }
    {
        const auto r = dws_burst(MachineType::ZX48K, false, 0x8000, false, 0x4000, -1, -1);
        check("DWS-02", "48K mem->mem 8 bytes 3+3 into bank 5: the write cycle's clock 1 is stopped (zxula.vhd:587-595)",
              r.ok && r.t == 67, fmt("t=%d (want 67)", r.t));
    }
    {
        const auto r = dws_burst(MachineType::ZX48K, false, 0x4000, false, 0x5000, 0x02, 0x02);
        check("DWS-03", "48K bank 5 -> bank 5 2+2: every cycle starts at h = 4 and waits 6 (zxula.vhd:587-595)",
              r.ok && r.t == 122, fmt("t=%d (want 122)", r.t));
    }
    {
        const auto r = dws_burst(MachineType::ZX48K, false, 0x8000, false, 0x9000, -1, -1);
        check("DWS-04", "48K bank 2 -> bank 2 is not contended (zxnext.vhd:4490): 8 x 6 T",
              r.ok && r.t == 48, fmt("t=%d (want 48)", r.t));
    }
    {
        const auto r = dws_burst(MachineType::ZX48K, false, 0x4000, false, 0x8000, -1, -1, {}, 0);
        check("DWS-05", "48K DWS-01 burst from the raw frame start (top border): no contention (zxula.vhd:414, :582)",
              r.ok && r.t == 48, fmt("t=%d (want 48)", r.t));
    }
    {
        auto off = [](Emulator& e) { e.contention().set_contention_disable(true); };
        const auto r = dws_burst(MachineType::ZX48K, false, 0x4000, false, 0x8000, -1, -1, off);
        check("DWS-06", "48K DWS-01 burst with contention disabled (NR 0x08 bit 6): none (zxnext.vhd:4481)",
              r.ok && r.t == 48, fmt("t=%d (want 48)", r.t));
    }
    {
        auto fast = [](Emulator& e) { g23_set_speed(e, 1); };
        const auto r = dws_burst(MachineType::ZX48K, false, 0x4000, false, 0x8000, -1, -1, fast);
        check("DWS-07", "48K DWS-01 burst at 7 MHz: contention only fires at 3.5 MHz (zxnext.vhd:4481)",
              r.ok && r.t == 48, fmt("t=%d (want 48)", r.t));
    }
    // I/O cycles: the page term stretches clock 1 and every later clock unless the PORT is contended.
    {
        const auto r = dws_burst(MachineType::ZX48K, true, 0x40FF, false, 0x8000, -1, -1);
        check("DWS-08", "48K I/O source port 0x40FF (page bank 5, port not contended): the page term stretches every "
              "clock of the read (zxula.vhd:587-595; dma.vhd:149-155)",
              r.ok && r.t == 124, fmt("t=%d (want 124)", r.t));
    }
    {
        const auto r = dws_burst(MachineType::ZX48K, true, 0x40FE, false, 0x8000, -1, -1);
        check("DWS-09", "48K I/O source port 0x40FE (port contended): only clock 1 is stretched (ioreqtw3_n = 0 afterwards)",
              r.ok && r.t == 62, fmt("t=%d (want 62)", r.t));
    }
    {
        const auto r = dws_burst(MachineType::ZX48K, true, 0x00FE, false, 0x8000, -1, -1);
        check("DWS-10", "48K I/O source port 0x00FE (ROM page): the port term never fires for a DMA (IORQ falls on a falling edge)",
              r.ok && r.t == 48, fmt("t=%d (want 48)", r.t));
    }
    {
        const auto r = dws_burst(MachineType::ZX48K, false, 0x8000, true, 0x40FE, -1, -1);
        check("DWS-11", "48K mem -> I/O destination 0x40FE: write clock 1 page term only (port contended)",
              r.ok && r.t == 67, fmt("t=%d (want 67)", r.t));
    }
    {
        auto bank7 = [](Emulator& e) { e.port().out(0x7FFD, 0x07); };
        const auto r = dws_burst(MachineType::ZX128K, false, 0xC000, false, 0x8000, -1, -1, bank7);
        check("DWS-12", "128K bank 7 at 0xC000 (odd banks contended on 128K timing, zxnext.vhd:4491): as DWS-01",
              r.ok && r.t == 62, fmt("t=%d (want 62)", r.t));
    }
    {
        auto bank6 = [](Emulator& e) { e.port().out(0x7FFD, 0x06); };
        const auto r = dws_burst(MachineType::ZX128K, false, 0xC000, false, 0x8000, -1, -1, bank6);
        check("DWS-13", "128K bank 6 (even bank) is not contended: 8 x 6 T",
              r.ok && r.t == 48, fmt("t=%d (want 48)", r.t));
    }
    // +3: WAIT on the last base clock of a memory cycle, memory only (zxula.vhd:599-600).
    {
        const auto r = dws_burst(MachineType::ZX_PLUS3, false, 0x4000, false, 0x8000, -1, -1);
        check("DWS-14", "+3 mem->mem 3+3 from bank 5: WAIT sampled in READ_4 (kPatP3 at the cycle's last clock)",
              r.ok && r.t == 69, fmt("t=%d (want 69)", r.t));
    }
    {
        const auto r = dws_burst(MachineType::ZX_PLUS3, false, 0x8000, false, 0x4000, -1, -1);
        check("DWS-15", "+3 mem->mem 3+3 into bank 5: WAIT sampled in WRITE_4",
              r.ok && r.t == 66, fmt("t=%d (want 66)", r.t));
    }
    {
        const auto r = dws_burst(MachineType::ZX_PLUS3, false, 0x4000, false, 0x8000, 0x02, 0x02);
        check("DWS-16", "+3 mem->mem 2+2 from bank 5: the sample clock is the cycle's second",
              r.ok && r.t == 60, fmt("t=%d (want 60)", r.t));
    }
    {
        const auto r = dws_burst(MachineType::ZX_PLUS3, true, 0x40FF, false, 0x8000, -1, -1);
        check("DWS-17", "+3 I/O source: the +3 WAIT is memory-only (zxula.vhd:599-600): 8 x 6 T",
              r.ok && r.t == 48, fmt("t=%d (want 48)", r.t));
    }
    // Idle clocks while the DMA holds the bus, and the prescaler timer counting CLK_CPU edges.
    {
        Emulator emu;
        bool ok = dws_build(emu, MachineType::ZX48K);
        int t[4] = {0, 0, 0, 0};
        uint16_t tm[4] = {0, 0, 0, 0};
        if (ok) {
            for (int i = 0; i < 8; ++i) emu.mmu().write(static_cast<uint16_t>(0x4000 + i), 0x22);
            dws_seek(emu, 0);
            dws_program([&](uint8_t v) { emu.dma().write(v, false); }, false, 0x4000, false, 0x8000, 8, -1, 0x21, 0xFF);
            for (int i = 0; i < 4; ++i) { t[i] = emu.execute_single_instruction(); tm[i] = emu.dma().dma_timer(); }
        }
        check("DWS-18", "48K continuous, prescaler 0xFF: idle held-bus clocks are stopped by the source page's "
              "contention, and the timer counts one edge per clock actually run (dma.vhd:249-255, :439-462)",
              ok && t[0] == 6 && t[1] == 3 && t[2] == 1 && t[3] == 7 && tm[0] == 48 && tm[1] == 56 && tm[2] == 64 && tm[3] == 72,
              fmt("t=%d,%d,%d,%d timer=%u,%u,%u,%u (want 6,3,1,7 / 48,56,64,72)",
                  t[0], t[1], t[2], t[3], tm[0], tm[1], tm[2], tm[3]));
    }
    {
        Emulator emu;
        bool ok = dws_build(emu, MachineType::ZX_PLUS3);
        int t[4] = {0, 0, 0, 0};
        uint16_t tm[4] = {0, 0, 0, 0};
        if (ok) {
            for (int i = 0; i < 8; ++i) emu.mmu().write(static_cast<uint16_t>(0x4000 + i), 0x22);
            dws_seek(emu, 0);
            dws_program([&](uint8_t v) { emu.dma().write(v, false); }, false, 0x4000, false, 0x8000, 8, -1, 0x21, 0xFF);
            for (int i = 0; i < 4; ++i) { t[i] = emu.execute_single_instruction(); tm[i] = emu.dma().dma_timer(); }
        }
        check("DWS-19", "+3 continuous, prescaler 0xFF: the WAIT clocks of byte 1 are timer edges; idle clocks never wait",
              ok && t[0] == 13 && t[1] == 1 && t[2] == 1 && t[3] == 1 && tm[0] == 104 && tm[1] == 112 && tm[2] == 120 && tm[3] == 128,
              fmt("t=%d,%d,%d,%d timer=%u,%u,%u,%u (want 13,1,1,1 / 104,112,120,128)",
                  t[0], t[1], t[2], t[3], tm[0], tm[1], tm[2], tm[3]));
    }
    {
        Emulator emu;
        bool ok = dws_build(emu, MachineType::ZX48K);
        int t = 0, lb = 0;
        uint16_t tm = 0;
        if (ok) {
            for (int i = 0; i < 8; ++i) emu.mmu().write(static_cast<uint16_t>(0x4000 + i), 0x22);
            dws_seek(emu, 2);
            dws_program([&](uint8_t v) { emu.dma().write(v, false); }, false, 0x4000, false, 0x8000, 8, -1, 0x21, 0xFF);
            t = emu.execute_single_instruction();
            lb = static_cast<int>(emu.dma().last_burst_tstates());
            tm = emu.dma().dma_timer();
        }
        check("DWS-20", "48K continuous, prescaler 0xFF, burst at h4: READ_1 stopped 6 clocks; the timer counts 6 edges, not 12",
              ok && t == 12 && lb == 12 && tm == 48, fmt("t=%d last_burst=%d timer=%u (want 12/12/48)", t, lb, tm));
    }
    {
        Emulator emu;
        bool ok = dws_build(emu, MachineType::ZX48K);
        DwsCpu a, b;
        if (ok) {
            dws_burst_wait(emu);
            a = dws_cpu_step(emu, 0, 0x8100, {0x7E, 0x00}, 0x4000, 0, 0xBF00);
            const uint16_t t1 = emu.dma().dma_timer();
            b.t = emu.execute_single_instruction();
            b.timer = static_cast<int>(emu.dma().dma_timer()) - t1;
        }
        check("DWS-21", "48K burst-mode DMA in its prescaler wait, CPU runs LD A,(HL) from bank 2 reading bank 5: "
              "the CPU's clock-stop contention is not counted by the DMA timer (zxnext_top_issue2.vhd:1104-1131)",
              ok && a.t == 11 && a.timer == 56 && b.t == 4 && b.timer == 32,
              fmt("LD t=%d timer=%+d, NOP t=%d timer=%+d (want 11/+56, 4/+32)", a.t, a.timer, b.t, b.timer));
    }
    {
        Emulator emu;
        bool ok = dws_build(emu, MachineType::ZX_PLUS3);
        DwsCpu a;
        if (ok) {
            dws_burst_wait(emu);
            a = dws_cpu_step(emu, 0, 0x8100, {0x7E, 0x00}, 0x4000, 0, 0xBF00);
        }
        check("DWS-22", "+3 burst-mode DMA in its prescaler wait, CPU LD A,(HL): WAIT clocks are timer edges",
              ok && a.t == 11 && a.timer == 88, fmt("t=%d timer=%+d (want 11/+88)", a.t, a.timer));
    }
    // DWS-23: the bare Dma's lead/tail accounting and the order of the write strobe.
    {
        Dma dma;
        fresh(dma);
        g_dws_dma = &dma;
        g_dws_strobe.clear();
        g_dws_calls.clear();
        dma.write_memory = [](uint16_t a, uint8_t v) { g_mem[a] = v; g_dws_strobe.push_back(g_dws_dma->last_burst_tstates()); };
        dma.bus_cycle_contention = [](uint16_t a, Dma::BusCycle k, uint8_t c, uint32_t at) -> Dma::BusStretch {
            g_dws_calls.push_back({a, k, c, at});
            return k == Dma::BusCycle::Memory && (a < 0x9000) ? Dma::BusStretch{1, 3} : Dma::BusStretch{5, 2};
        };
        dws_program([&](uint8_t v) { dma.write(v, false); }, false, 0x8000, false, 0x9000, 4, -1, -1);
        dma.execute_burst(16);
        const bool strobes = g_dws_strobe == std::vector<uint32_t>{12, 29, 46, 63};
        bool calls = g_dws_calls.size() == 8;
        const uint32_t rd_at[4] = {0, 17, 34, 51};
        const uint32_t wr_at[4] = {7, 24, 41, 58};
        for (int i = 0; calls && i < 4; ++i) {
            const auto& r = g_dws_calls[2 * i];
            const auto& w = g_dws_calls[2 * i + 1];
            calls = calls && r.at == rd_at[i] && w.at == wr_at[i] && r.clocks == 3 && w.clocks == 3
                    && r.kind == Dma::BusCycle::Memory && w.kind == Dma::BusCycle::Memory
                    && r.addr == 0x8000 + i && w.addr == 0x9000 + i;
        }
        const uint32_t total = dma.last_burst_tstates();
        const uint32_t cont = dma.last_burst_contention_tstates();
        // A second burst on a fresh 1-byte block: the contention sum is reset per execute_burst().
        dws_program([&](uint8_t v) { dma.write(v, false); }, false, 0x8000, false, 0x9000, 1, -1, -1);
        dma.execute_burst(16);
        const uint32_t cont2 = dma.last_burst_contention_tstates();
        g_dws_dma = nullptr;
        check("DWS-23", "bare Dma, stub hook {1,3} on reads / {5,2} on writes: strobes after the write lead, hook "
              "called at each cycle start, the burst total and the contention sum (reset per call) are exact",
              strobes && calls && total == 68 && cont == 44 && cont2 == 11,
              fmt("strobes=%d calls=%d total=%u cont=%u cont2=%u (want 1 1 68 44 11)",
                  (int)strobes, (int)calls, total, cont, cont2));
    }
    {
        Dma dma;
        fresh(dma);
        g_dws_calls.clear();
        dma.bus_cycle_contention = [](uint16_t a, Dma::BusCycle k, uint8_t c, uint32_t at) -> Dma::BusStretch {
            g_dws_calls.push_back({a, k, c, at});
            return {};
        };
        dws_program([&](uint8_t v) { dma.write(v, false); }, true, 0x1234, true, 0x4321, 2, 0x02, 0x00);
        dma.execute_burst(16);
        const uint16_t pa = 0x1234, pb = 0x4321;
        const bool ok = g_dws_calls.size() == 4
            && g_dws_calls[0].addr == pa && g_dws_calls[0].kind == Dma::BusCycle::Io && g_dws_calls[0].clocks == 2 && g_dws_calls[0].at == 0
            && g_dws_calls[1].addr == pb && g_dws_calls[1].kind == Dma::BusCycle::Io && g_dws_calls[1].clocks == 4 && g_dws_calls[1].at == 2
            && g_dws_calls[2].addr == pa && g_dws_calls[2].clocks == 2 && g_dws_calls[2].at == 6
            && g_dws_calls[3].addr == pb && g_dws_calls[3].clocks == 4 && g_dws_calls[3].at == 8;
        check("DWS-24", "bare Dma I/O -> I/O, port A timing 10 and port B timing 00: the hook sees kind Io and the "
              "per-side clock counts at the right offsets (dma.vhd:307-325, :359-379)",
              ok, fmt("calls=%zu", g_dws_calls.size()));
    }
    {
        Emulator emu;
        bool ok = dws_build(emu, MachineType::ZX48K);
        int t = 0;
        uint8_t last = 0;
        if (ok) {
            for (int i = 0; i < 8; ++i) emu.mmu().write(static_cast<uint16_t>(0x4000 + i), static_cast<uint8_t>(0x30 + i));
            emu.cpu().tstates_ref() = 69884;
            dws_program([&](uint8_t v) { emu.dma().write(v, false); }, false, 0x4000, false, 0x8000, 8, -1, -1);
            t = emu.execute_single_instruction();
            last = emu.mmu().read(0x8007);
        }
        check("DWS-25", "48K DMA burst started 4 T before the frame end: positions wrap into the top border, no "
              "contention, the block completes (derive_hc_vc wraps)",
              ok && t == 48 && last == 0x37, fmt("t=%d last=0x%02X (want 48 / 0x37)", t, last));
    }
    // DWS-26..32: the CPU-side running total at each stretch site and return path.
    {
        Emulator emu;
        bool ok = dws_build(emu, MachineType::ZX48K);
        DwsCpu a;
        if (ok) { dws_burst_wait(emu); a = dws_cpu_step(emu, 2, 0x6000, {0x00}, 0x4000, 0, 0xBF00); }
        check("DWS-26", "contend_read site: NOP fetched from bank 5 at h4 (+6): 10 T, the timer counts 4 edges",
              ok && a.t == 10 && a.timer == 32, fmt("t=%d timer=%+d (want 10/+32)", a.t, a.timer));
    }
    {
        Emulator emu;
        bool ok = dws_build(emu, MachineType::ZX48K);
        DwsCpu a;
        if (ok) { dws_burst_wait(emu); a = dws_cpu_step(emu, 0, 0x8100, {0x77}, 0x4000, 0, 0xBF00); }
        check("DWS-27", "fuse_z80_writebyte site: LD (HL),A into bank 5: 11 T, 7 edges",
              ok && a.t == 11 && a.timer == 56, fmt("t=%d timer=%+d (want 11/+56)", a.t, a.timer));
    }
    {
        Emulator emu;
        bool ok = dws_build(emu, MachineType::ZX48K);
        DwsCpu a;
        if (ok) { dws_burst_wait(emu); a = dws_cpu_step(emu, 0, 0x8100, {0xED, 0x78}, 0x4000, 0x40FF, 0xBF00); }
        check("DWS-28", "io_clock_stretch site: IN A,(C) on port 0x40FF: 18 T, 12 edges",
              ok && a.t == 18 && a.timer == 96, fmt("t=%d timer=%+d (want 18/+96)", a.t, a.timer));
    }
    {
        Emulator emu;
        bool ok = dws_build(emu, MachineType::ZX48K);
        DwsCpu a;
        if (ok) { dws_burst_wait(emu); a = dws_cpu_step(emu, 0, 0x8100, {0x34}, 0x4000, 0, 0xBF00); }
        check("DWS-29", "contend_read_no_mreq site: INC (HL) on bank 5: 20 T, 11 edges",
              ok && a.t == 20 && a.timer == 88, fmt("t=%d timer=%+d (want 20/+88)", a.t, a.timer));
    }
    {
        Emulator emu;
        bool ok = dws_build(emu, MachineType::ZX48K);
        DwsCpu a;
        if (ok) { dws_burst_wait(emu); a = dws_cpu_step(emu, 0, 0x8100, {0xE3}, 0x4000, 0, 0x4000); }
        check("DWS-30", "contend_write_no_mreq site: EX (SP),HL with SP in bank 5: 42 T, 19 edges",
              ok && a.t == 42 && a.timer == 152, fmt("t=%d timer=%+d (want 42/+152)", a.t, a.timer));
    }
    {
        Emulator emu;
        bool ok = dws_build(emu, MachineType::ZX48K);
        DwsCpu a;
        if (ok) { dws_burst_wait(emu); a = dws_cpu_step(emu, 0, 0x8100, {0x00}, 0x4000, 0, 0x5000, true); }
        check("DWS-31", "INT acknowledge return path: IM 1 ack with SP in bank 5, pushes contended: 19 T, 13 edges",
              ok && a.t == 19 && a.pc == 0x0038 && a.timer == 104,
              fmt("t=%d pc=0x%04X timer=%+d (want 19/0x0038/+104)", a.t, a.pc, a.timer));
    }
    {
        Emulator emu;
        bool ok = dws_build(emu, MachineType::ZX48K);
        DwsCpu a;
        if (ok) { dws_burst_wait(emu); a = dws_cpu_step(emu, 0, 0x8100, {0x00}, 0x4000, 0, 0x5000, false, true); }
        check("DWS-32", "NMI acknowledge return path: SP in bank 5, pushes contended: 19 T, 11 edges",
              ok && a.t == 19 && a.pc == 0x0066 && a.timer == 88,
              fmt("t=%d pc=0x%04X timer=%+d (want 19/0x0066/+88)", a.t, a.pc, a.timer));
    }
    {
        Emulator a, b;
        bool ok = dws_build(a, MachineType::ZX48K) && dws_build(b, MachineType::ZXN_ISSUE2);
        uint8_t c5 = 0xEE, c2 = 0xEE;
        if (ok) {
            const uint32_t t = dws_origin(a, 2);
            a.cpu().tstates_ref() = t;
            g23_set_speed(b, 3);
            b.execute_single_instruction();      // B's CPU is now the bound one
            c5 = a.cpu().memory_contention_at(t, 0x4000);
            c2 = a.cpu().memory_contention_at(t, 0x8000);
        }
        check("DWS-33", "Z80Cpu::memory_contention_at() binds its own CPU: 6 on A's bank 5 at h4 while B (28 MHz) was bound",
              ok && c5 == 6 && c2 == 0, fmt("bank5=%u bank2=%u (want 6/0)", c5, c2));
    }
}


// ══ Group 28 — GH #634: DMA port reads and the real-time TAP deck in DMA slots ══
//
// DWS-48: the real-time TAP deck advances over a DMA slot's T-states (it used to pause for every DMA slot).
// DWS-50: a request raised while a DMA burst runs is latched at the next INSTRUCTION's tick with its pulse
// starting there (im2.h:95-103); the DMA slot never ticks the fabric. Both pin rules that hold on `main`
// (DWS-50) or are the fix itself (DWS-48); neither has a VHDL counterpart beyond the cited lines.

// ── N5 helpers: a DMA port read in a full Emulator, sampled at its read cycle's latch edge ──

struct DwsRd {
    bool ok = false;
    std::vector<uint8_t> v;
};

// Build `type`, run `pre`, set the CPU speed, put the master clock at `start`, program an 8-byte I/O -> memory
// block (3+3, port fixed, destination `dst` incrementing), run ONE slot and return the 8 bytes.
DwsRd dws_dma_read(MachineType type, uint16_t port, uint64_t start, const std::function<void(Emulator&)>& pre,
                   int speed = 0, uint16_t dst = 0x9000) {
    DwsRd r;
    Emulator emu;
    if (!dws_build(emu, type)) return r;
    if (pre) pre(emu);
    if (speed) g23_set_speed(emu, static_cast<uint8_t>(speed));
    emu.clock().tick(static_cast<int>(start - emu.clock().get()));
    dws_program([&](uint8_t v) { emu.dma().write(v, false); }, true, port, false, dst, 8, -1, -1);
    emu.execute_single_instruction();
    for (int i = 0; i < 8; ++i) r.v.push_back(emu.mmu().read(static_cast<uint16_t>(dst + i)));
    r.ok = true;
    return r;
}

std::string dws_hex(const std::vector<uint8_t>& v) {
    std::string s;
    for (uint8_t b : v) s += fmt("%02X ", b);
    return s;
}

bool dws_eq(const DwsRd& r, const std::vector<uint8_t>& want) { return r.ok && r.v == want; }

// NR 0x1F steps at B = 500 + 1824 * L master cycles (Next, VT-GH257-06): L - 65 = 35 before, 36 after.
constexpr uint64_t kDwsB = 500 + 1824ULL * 100;

// The master cycle of the 48K floating bus's mc_in = 0 on ULA line vc 0 (emulator.cpp floating-bus arm).
uint64_t dws_fb_origin(Emulator& emu) {
    const auto& t = emu.video_timing();
    const uint64_t mcpl = static_cast<uint64_t>(t.hc_max() + 1) * 4u;
    return static_cast<uint64_t>(t.hc_ula_zero_raw_hc()) * 4u + static_cast<uint64_t>(t.display_origin().vc) * mcpl;
}

void dws_screen(Emulator& e) {
    for (int c = 0; c < 32; ++c) {
        e.mmu().write(static_cast<uint16_t>(0x4000 + c), static_cast<uint8_t>(0x10 + c));
        e.mmu().write(static_cast<uint16_t>(0x5800 + c), static_cast<uint8_t>(0x80 + c));
    }
}

void dws_tape_file(const std::string& path, const std::vector<uint8_t>& bytes) {
    std::FILE* f = std::fopen(path.c_str(), "wb");
    if (f) { std::fwrite(bytes.data(), 1, bytes.size(), f); std::fclose(f); }
}

// NR 0xC8 through the DMA on a 48K: a ULA request at master cycle `te`, the burst at 5000, bit 0 of each byte.
DwsRd dws_c8_run(uint64_t te) {
    DwsRd r;
    Emulator emu;
    if (!dws_build(emu, MachineType::ZX48K)) return r;
    emu.port().out(0x243B, 0xC8);
    emu.clock().tick(5000 - static_cast<int>(emu.clock().get()));
    emu.im2().raise_req(Im2Controller::DevIdx::ULA, te);
    dws_program([&](uint8_t x) { emu.dma().write(x, false); }, true, 0x253B, false, 0x9000, 8, -1, -1);
    emu.execute_single_instruction();
    for (int i = 0; i < 8; ++i) r.v.push_back(emu.mmu().read(static_cast<uint16_t>(0x9000 + i)) & 0x01);
    r.ok = true;
    return r;
}

// GH #634 (N3): a DMA block [0x05, 0xFF, 0, 0, 0, 0] to CTC channel 0 (control word with "time constant follows", the
// constant, four vector writes), then a CPU `IN A,(C)` of channel 0 at master-cycle resolution. Byte j's write strobe is at
// clock 6j + 3, the CTC registers it at S + (6j + 3) * d + d / 2 + 1; the IN samples the count at its I/O cycle's
// third clock, C0 + 10 * d + (d + 1) / 2 - 1 (C0 = the IN's start). `a` NOPs and `b` LD A,0 before the IN move the
// sample edge through every residue mod 16, so one combination lands on the master cycle the count steps on. The
// expected count is a bare Ctc written at the derived edges and read at the sample edge; the row also requires that a
// write `shift` cycles early WOULD read differently for some combination (the row cannot be blind to the mutant).
struct DwsCtcEdge {
    bool ok = false;
    int mismatches = 0;     // real count != reference at the derived edges
    int blind = 0;          // combinations where the shifted reference reads differently
    int bad_len = 0;        // IN took other than 12 CPU clocks (a wait: the sample formula would not hold)
    std::string detail;
};

DwsCtcEdge dws_ctc_edge(int speed, bool bank7, uint32_t shift) {
    DwsCtcEdge r;
    const std::vector<uint8_t> blk = {0x05, 0xFF, 0x00, 0x00, 0x00, 0x00};
    for (int a = 0; a < 4; ++a) {
        for (int b = 0; b < 4; ++b) {
            Emulator emu;
            if (!dws_build(emu, MachineType::ZXN_ISSUE2)) return r;
            if (speed) g23_set_speed(emu, static_cast<uint8_t>(speed));
            if (bank7) { emu.mmu().set_page(4, 14); emu.mmu().set_page(5, 15); }
            for (size_t i = 0; i < blk.size(); ++i) emu.mmu().write(static_cast<uint16_t>(0x8000 + i), blk[i]);
            uint16_t pc = 0x9000;
            for (int i = 0; i < a; ++i) emu.mmu().write(pc++, 0x00);
            for (int i = 0; i < b; ++i) { emu.mmu().write(pc++, 0x3E); emu.mmu().write(pc++, 0x00); }
            emu.mmu().write(pc++, 0xED); emu.mmu().write(pc++, 0x78);
            auto rg = emu.cpu().get_registers();
            rg.PC = 0x9000; rg.BC = 0x183B; rg.IFF1 = rg.IFF2 = 0; rg.halted = false;
            emu.cpu().set_registers(rg);
            dws_program([&](uint8_t x) { emu.dma().write(x, false); }, false, 0x8000, true, 0x183B, 6, -1, -1);
            const uint64_t S = emu.clock().get();
            const uint32_t d = static_cast<uint32_t>(emu.clock().cpu_divisor());
            emu.execute_single_instruction();                       // the whole block
            for (int i = 0; i < a + b; ++i) emu.execute_single_instruction();
            const uint64_t c0 = emu.clock().get();
            emu.execute_single_instruction();                       // IN A,(C)
            if (emu.clock().get() - c0 != 12ull * d) ++r.bad_len;
            const int real = emu.cpu().get_registers().AF >> 8;
            const uint32_t k = static_cast<uint32_t>(c0 - S) + 10 * d + (d + 1) / 2 - 1;
            auto ref = [&](uint32_t sh) -> int {
                Ctc c;
                c.reset();
                uint32_t at = 0;
                for (size_t j = 0; j < blk.size(); ++j) {
                    const uint32_t w = static_cast<uint32_t>((6 * j + 3) * d + d / 2 + 1) - sh;
                    c.tick(w - at);
                    at = w;
                    c.write(0, blk[j]);
                }
                c.tick(k - at);
                return c.read(0);
            };
            const int rr = ref(0), rs = ref(shift);
            if (real != rr) { ++r.mismatches; r.detail += fmt("[a%d b%d real=%d ref=%d k=%u] ", a, b, real, rr, k); }
            if (rr != rs) ++r.blind;
        }
    }
    r.ok = true;
    return r;
}

void group28_n5_rows() {
    const std::vector<uint8_t> n4 = {35, 35, 35, 35, 36, 36, 36, 36};
    auto sel1f = [](Emulator& e) { e.port().out(0x243B, 0x1F); };
    // 3.5 MHz: registered reader, sampled at 48i + 11 into the slot.
    {
        const auto r = dws_dma_read(MachineType::ZXN_ISSUE2, 0x253B, kDwsB - 160, sel1f);
        check("DWS-34", "Next 3.5 MHz, DMA reads NR 0x1F, slot 160 cycles before the cvc step: bytes 0-3 before, 4-7 after "
              "(a registered reader is sampled at 48i + 11, dma.vhd:163-170)",
              dws_eq(r, n4), dws_hex(r.v));
    }
    {
        const auto r = dws_dma_read(MachineType::ZXN_ISSUE2, 0x253B, kDwsB - 150, sel1f);
        check("DWS-35", "same, slot 150 cycles before: bytes 0-2 before, 3-7 after (48i + 11, not the cycle start)",
              dws_eq(r, {35, 35, 35, 36, 36, 36, 36, 36}), dws_hex(r.v));
    }
    {
        const auto r = dws_dma_read(MachineType::ZXN_ISSUE2, 0x253B, kDwsB - 14, sel1f, 3);
        check("DWS-36", "same at 28 MHz, slot 14 cycles before: bytes 0-2 before, 3-7 after (6i + 1)",
              dws_eq(r, {35, 35, 35, 36, 36, 36, 36, 36}), dws_hex(r.v));
    }
    {
        const auto r = dws_dma_read(MachineType::ZXN_ISSUE2, 0x253B, kDwsB - 27, sel1f, 2);
        check("DWS-37", "same at 14 MHz, slot 27 cycles before: bytes 0-1 before, 2-7 after (12i + 4)",
              dws_eq(r, {35, 35, 36, 36, 36, 36, 36, 36}), dws_hex(r.v));
    }
    {
        const auto r = dws_dma_read(MachineType::ZXN_ISSUE2, 0x253B, kDwsB - 29, sel1f, 2);
        check("DWS-38", "same at 14 MHz, slot 29 cycles before: bytes 0-2 before, 3-7 after (the register loaded on the "
              "last falling edge, not the one before)",
              dws_eq(r, {35, 35, 35, 36, 36, 36, 36, 36}), dws_hex(r.v));
    }
    // The 48K floating bus: a combinational reader, sampled at the read cycle's latch edge.
    {
        Emulator probe;
        bool ok = dws_build(probe, MachineType::ZX48K);
        const uint64_t s0 = ok ? dws_fb_origin(probe) : 0;
        const auto r = dws_dma_read(MachineType::ZX48K, 0x00FF, s0, dws_screen);
        check("DWS-39", "48K 3.5 MHz, DMA reads the floating bus from mc_in 0 of ULA line 0: the byte the ULA has "
              "on the bus at each read's latch edge (zxula.vhd:308-340)",
              ok && dws_eq(r, {0xFF, 0x81, 0x82, 0xFF, 0xFF, 0x87, 0x88, 0xFF}), dws_hex(r.v));
    }
    {
        Emulator probe;
        bool ok = dws_build(probe, MachineType::ZX48K);
        const uint64_t s0 = ok ? dws_fb_origin(probe) + 1 : 0;
        const auto r = dws_dma_read(MachineType::ZX48K, 0x00FF, s0, dws_screen, 2);
        check("DWS-40", "same at 14 MHz one master cycle later: the combinational reader latches on the rising edge "
              "that ends the read cycle (dma_d_p_s, dma.vhd:172-181)",
              ok && dws_eq(r, {0xFF, 0xFF, 0xFF, 0x10, 0x11, 0x81, 0xFF, 0xFF}), dws_hex(r.v));
    }
    {
        Emulator emu;
        bool ok = dws_build(emu, MachineType::ZX48K);
        std::vector<uint8_t> v;
        if (ok) {
            dws_screen(emu);
            const uint32_t t0 = dws_origin(emu, 0);
            emu.cpu().tstates_ref() = t0;
            emu.clock().tick(static_cast<int>(8ull * t0 - emu.clock().get()));
            dws_program([&](uint8_t x) { emu.dma().write(x, false); }, true, 0x40FF, false, 0x8000, 8, -1, -1);
            emu.execute_single_instruction();
            for (int i = 0; i < 8; ++i) v.push_back(emu.mmu().read(static_cast<uint16_t>(0x8000 + i)));
        }
        check("DWS-41", "48K contended DMA burst (port 0x40FF) with the FUSE counter and the master clock tied: the "
              "latch edge follows every stretch of the read cycles",
              ok && v == std::vector<uint8_t>({0x81, 0x85, 0x89, 0x8D, 0x91, 0x95, 0x99, 0x9D}), dws_hex(v));
    }
    // DWS-42: bare Dma, the clock accessors around a stub read callback.
    {
        Dma dma;
        fresh(dma);
        struct Rec { bool in; uint32_t latch; uint32_t reload; };
        static std::vector<Rec> reads;
        static std::vector<bool> write_in;
        static Dma* dp;
        reads.clear(); write_in.clear(); dp = &dma;
        dma.bus_cycle_contention = [](uint16_t, Dma::BusCycle k, uint8_t, uint32_t) -> Dma::BusStretch {
            return k == Dma::BusCycle::Io ? Dma::BusStretch{2, 5, 3} : Dma::BusStretch{};
        };
        dma.read_io = [](uint16_t) -> uint8_t { reads.push_back({dp->in_io_read(), dp->read_latch_clock(), dp->read_reload_clock()}); return 0; };
        dma.write_memory = [](uint16_t, uint8_t) { write_in.push_back(dp->in_io_read()); };
        dws_program([&](uint8_t v) { dma.write(v, false); }, true, 0x1234, false, 0x9000, 2, -1, -1);
        dma.execute_burst(16);
        const bool ok = reads.size() == 2 && reads[0].in && reads[0].latch == 9 && reads[0].reload == 5
                     && reads[1].in && reads[1].latch == 22 && reads[1].reload == 18
                     && write_in.size() == 2 && !write_in[0] && !write_in[1] && !dma.in_io_read()
                     && dma.last_burst_tstates() == 26;
        check("DWS-42", "bare Dma, I/O read stretched {lead 2, tail 5, last 3}: in_io_read() is true only inside the "
              "read callback, latch clock 9 and 22, reload clock 5 and 18, burst 26 clocks",
              ok, fmt("reads=%zu l0=%u/%u l1=%u/%u t=%u", reads.size(), reads.empty() ? 0 : reads[0].latch,
                      reads.empty() ? 0 : reads[0].reload, reads.size() < 2 ? 0 : reads[1].latch,
                      reads.size() < 2 ? 0 : reads[1].reload, dma.last_burst_tstates()));
    }
    // DWS-43: CTC channel 0 timer read through the DMA advances in step with the burst.
    {
        Emulator emu;
        bool ok = dws_build(emu, MachineType::ZXN_ISSUE2);
        std::vector<uint8_t> v;
        if (ok) {
            emu.port().out(0x183B, 0x05);   // control, time constant follows, timer, prescaler 16
            emu.port().out(0x183B, 0x00);   // time constant 0 (256)
            dws_program([&](uint8_t x) { emu.dma().write(x, false); }, true, 0x183B, false, 0x9000, 8, -1, -1);
            emu.execute_single_instruction();
            for (int i = 0; i < 8; ++i) v.push_back(emu.mmu().read(static_cast<uint16_t>(0x9000 + i)));
        }
        bool steps = ok && v.size() == 8;
        for (int i = 0; steps && i < 7; ++i) steps = static_cast<uint8_t>(v[i] - v[i + 1]) == 3;
        check("DWS-43", "Next 3.5 MHz, DMA reads CTC channel 0 (timer, prescaler 16): successive bytes are 3 counts "
              "apart, the devices run to each read's own edge (ctc_chan.vhd:132-146)",
              steps, dws_hex(v));
    }
    // DWS-44: NR 0x22 bit 7, the pulse of a request an instruction started before the burst.
    {
        auto run = [](bool a) -> DwsRd {
            DwsRd r;
            Emulator emu;
            if (!dws_build(emu, MachineType::ZX48K)) return r;
            emu.port().out(0x243B, 0x22);
            emu.clock().tick(5000 - static_cast<int>(emu.clock().get()));
            if (a) {
                emu.mmu().write(0x7000, 0x00);
                auto rg = emu.cpu().get_registers();
                rg.PC = 0x7000;
                emu.cpu().set_registers(rg);
                emu.im2().raise_req(Im2Controller::DevIdx::ULA, 5000);
                emu.execute_single_instruction();   // the NOP starts the pulse
            } else {
                emu.im2().raise_req(Im2Controller::DevIdx::ULA, 5160);
            }
            dws_program([&](uint8_t x) { emu.dma().write(x, false); }, true, 0x253B, false, 0x9000, 8, -1, -1);
            emu.execute_single_instruction();
            for (int i = 0; i < 8; ++i) r.v.push_back(emu.mmu().read(static_cast<uint16_t>(0x9000 + i)) & 0x80);
            r.ok = true;
            return r;
        };
        const auto a = run(true);
        const auto b = run(false);
        check("DWS-44", "48K, DMA reads NR 0x22: a pulse running before the burst ends on its own edge inside it (bit 7 "
              "1,1,1,1,1,0,0,0); a request raised before the burst starts no pulse in it (all 0)",
              dws_eq(a, {0x80, 0x80, 0x80, 0x80, 0x80, 0, 0, 0}) && dws_eq(b, {0, 0, 0, 0, 0, 0, 0, 0}),
              dws_hex(a.v) + "/ " + dws_hex(b.v));
    }
    // DWS-45: NR 0xC8 sees a pending timed request once the read edge is at least te + 2 (im2.cpp: te + 1 < edge).
    {
        const auto a = dws_c8_run(5160);
        const auto b = dws_c8_run(6000);
        check("DWS-45", "48K, DMA reads NR 0xC8 with a ULA request raised at 5160: bit 0 flips at the first read whose edge "
              "is at least te + 2 (0,0,0,0,1,1,1,1); at 6000 it never does",
              dws_eq(a, {0, 0, 0, 0, 1, 1, 1, 1}) && dws_eq(b, {0, 0, 0, 0, 0, 0, 0, 0}),
              dws_hex(a.v) + "/ " + dws_hex(b.v));
    }
    // DWS-51: the same boundary to the cycle. Byte 3's registered sample edge is 5000 + 48*3 + 11 = 5155: a request at
    // 5153 (edge >= te + 2) is seen by it, one at 5154 (edge = te + 1) is not and byte 4 is the first.
    {
        const auto a = dws_c8_run(5153);
        const auto b = dws_c8_run(5154);
        check("DWS-51", "same, a request one cycle either side of byte 3's sample edge (5155): at 5153 bit 0 flips at byte 3 "
              "(edge = te + 2), at 5154 at byte 4 (edge = te + 1)",
              dws_eq(a, {0, 0, 0, 1, 1, 1, 1, 1}) && dws_eq(b, {0, 0, 0, 0, 1, 1, 1, 1}),
              dws_hex(a.v) + "/ " + dws_hex(b.v));
    }
    // DWS-46: the TZX EAR bit moves between reads of one burst.
    {
        const std::string path = std::string("/tmp/dws46-") + std::to_string(static_cast<long>(::getpid())) + ".tzx";
        dws_tape_file(path, {'Z','X','T','a','p','e','!', 0x1A, 1, 20, 0x12, 24, 0, 64, 0});
        Emulator emu;
        bool ok = dws_build(emu, MachineType::ZX48K) && emu.load_tzx(path, false);
        std::vector<uint8_t> v;
        if (ok) {
            if (!emu.tzx_tape().is_playing()) emu.tzx_tape().start_playback(emu.monotonic_tstates());
            dws_program([&](uint8_t x) { emu.dma().write(x, false); }, true, 0xFEFE, false, 0x9000, 8, -1, -1);
            emu.execute_single_instruction();
            for (int i = 0; i < 8; ++i) v.push_back(emu.mmu().read(static_cast<uint16_t>(0x9000 + i)) & 0x40);
        }
        std::remove(path.c_str());
        bool flips = ok && v.size() == 8;
        for (int i = 0; flips && i < 4; ++i) flips = v[i + 4] != v[i];
        check("DWS-46", "48K, a TZX pure tone (24 T pulses) played in real time, DMA reads port 0xFEFE: EAR (bit 6) of "
              "byte i+4 differs from byte i (one pulse apart at 6 T per byte)",
              flips, dws_hex(v));
    }
    // DWS-47: the TAP EAR bit inside a burst, and the slot end advancing only the rest.
    {
        const std::string path = std::string("/tmp/dws47-") + std::to_string(static_cast<long>(::getpid())) + ".tap";
        {
            std::vector<uint8_t> tap = {19, 0, 0x00, 3, 'd', 'w', 's', ' ', ' ', ' ', ' ', ' ', ' ', ' ', 4, 0, 0x00, 0x80, 0x00, 0x80, 0};
            uint8_t sum = 0;
            for (size_t i = 2; i + 1 < tap.size(); ++i) sum ^= tap[i];
            tap.back() = sum;
            dws_tape_file(path, tap);
        }
        Emulator emu;
        bool ok = dws_build(emu, MachineType::ZX48K) && emu.load_tap(path, false);
        std::vector<uint8_t> v;
        uint32_t b = 0, e = 0, rr = 0;
        if (ok) {
            emu.tape().start_realtime_playback();
            for (int i = 0; i < 0x40; ++i) emu.mmu().write(static_cast<uint16_t>(0x8000 + i), 0x00);
            auto rg = emu.cpu().get_registers();
            rg.PC = 0x8000; rg.IFF1 = rg.IFF2 = 0;
            emu.cpu().set_registers(rg);
            for (int i = 0; i < 2000; ++i) {
                const uint32_t since = emu.tape().ticks_since_edge();
                if (2168 - since <= 40) break;
                // keep the PC inside the NOP field
                auto r2 = emu.cpu().get_registers();
                r2.PC = 0x8000;
                emu.cpu().set_registers(r2);
                emu.execute_single_instruction();
            }
            b = emu.tape().ticks_since_edge();
            rr = 2168 - b;
            dws_program([&](uint8_t x) { emu.dma().write(x, false); }, true, 0xFEFE, false, 0x9000, 8, -1, -1);
            emu.execute_single_instruction();
            e = emu.tape().ticks_since_edge();
            for (int i = 0; i < 8; ++i) v.push_back(emu.mmu().read(static_cast<uint16_t>(0x9000 + i)) & 0x40);
        }
        std::remove(path.c_str());
        bool same = ok && v.size() == 8;
        for (int i = 1; same && i < 6; ++i) same = v[i] == v[0];
        check("DWS-47", "48K, a TAP pilot 37-40 T from its next edge, DMA reads port 0xFEFE: bytes 0-5 equal, byte 7 past "
              "the edge, and the slot end advances the deck only by the rest (48 T in all)",
              ok && rr > 36 && rr <= 40 && same && v[7] != v[0] && e == b + 48 - 2168,
              fmt("R=%u b=%u e=%u v=%s", rr, b, e, dws_hex(v).c_str()));
    }
    // DWS-49: the flag does not stay set after the burst.
    {
        Emulator emu;
        bool ok = dws_build(emu, MachineType::ZXN_ISSUE2);
        uint8_t got = 0xEE;
        if (ok) {
            emu.port().out(0x243B, 0x1F);
            emu.clock().tick(static_cast<int>((kDwsB - 484) - emu.clock().get()));
            dws_program([&](uint8_t x) { emu.dma().write(x, false); }, true, 0x253B, false, 0x9000, 8, -1, -1);
            emu.execute_single_instruction();
            got = emu.port().read(0x253B);
        }
        check("DWS-49", "after a DMA burst a tool read of NR 0x1F samples at the clock itself (100 cycles before the cvc "
              "step), not at a stale burst clock",
              ok && got == 35, fmt("got=%u (want 35)", got));
    }
    // DWS-52: a registered reader on a CONTENDED page with an uncontended port: the stretch of the read cycle's last
    // clock (BusStretch.last) moves the reload edge. Page 10 (bank 5) is mapped over 0x2000, 0x253B is odd: the
    // page term stretches clocks 1-3, the port term never fires for a DMA. kPat48[(2k) & 15] per T offset k from
    // the ULA origin: k%8 = 0..7 -> 0 0 6 5 4 3 2 1. Byte 0 starts at k = 0: lead 0, clock 2 at k = 2 stretched 6
    // (last = 6), 9 clocks, latch clock 8, reload clock 8 - 1 - 6 = 1; its write (k = 9, uncontended) ends at 12.
    // Byte j >= 1 starts at 12 + 16 (j-1) (k%8 = 4): lead 4, clock 2 at k+6 stretched 6, 13 clocks, reload at start + 5
    // (17, 33, ...). Sample edge = S + 8 * reload + 3 (3.5 MHz). A request at S + 161 is seen from the first edge
    // >= S + 163: byte 1 (S + 139) not, byte 2 (S + 267) is; without `last` byte 1's edge would be S + 187.
    {
        Emulator emu;
        bool ok = dws_build(emu, MachineType::ZX48K);
        std::vector<uint8_t> v;
        if (ok) {
            emu.mmu().set_page(1, 10);
            emu.port().out(0x243B, 0xC8);
            const uint32_t t0 = dws_origin(emu, 0);
            emu.cpu().tstates_ref() = t0;
            emu.clock().tick(static_cast<int>(8ull * t0 - emu.clock().get()));
            emu.im2().raise_req(Im2Controller::DevIdx::ULA, emu.clock().get() + 161);
            dws_program([&](uint8_t x) { emu.dma().write(x, false); }, true, 0x253B, false, 0x9000, 8, -1, -1);
            emu.execute_single_instruction();
            for (int i = 0; i < 8; ++i) v.push_back(emu.mmu().read(static_cast<uint16_t>(0x9000 + i)) & 0x01);
        }
        check("DWS-52", "48K, page 10 over 0x2000, DMA reads NR 0xC8 via 0x253B from the ULA origin: the read cycle's last-clock "
              "stretch (6) moves the reload edge 6 clocks earlier; a request at S + 161 shows from byte 2, not byte 1",
              ok && v == std::vector<uint8_t>({0, 0, 1, 1, 1, 1, 1, 1}), dws_hex(v));
    }
    // DWS-53: the 14 MHz combinational sample is the rising edge ending the read cycle, one master cycle before the
    // cycle's end: 12i + 5 from the start (DWS-40 starts one cycle later, where 12i + 6 sits on a change). The floating
    // bus changes at mc_in = 2 mod 4, hc_e = (mc_in - 2) / 4 = 3i, so i = 3: pixel col 0 (0x10), 4: attribute col 0
    // (0x80, hc_e 12), 5: attribute col 1 (0x81, hc_e 15), the rest hold FF (zxula.vhd:319-340).
    {
        Emulator probe;
        bool ok = dws_build(probe, MachineType::ZX48K);
        const uint64_t s0 = ok ? dws_fb_origin(probe) : 0;
        const auto r = dws_dma_read(MachineType::ZX48K, 0x00FF, s0, dws_screen, 2);
        check("DWS-53", "48K 14 MHz, DMA reads the floating bus from mc_in 0 of ULA line 0: sampled at 12i + 5, one cycle "
              "before a change (DWS-40 samples at 12i + 6)",
              ok && dws_eq(r, {0xFF, 0xFF, 0xFF, 0x10, 0x80, 0x81, 0xFF, 0xFF}), dws_hex(r.v));
    }
    // DWS-54 (N3): a DMA write to a CTC port takes effect at its own write cycle, not at the slot's start. CTC channel
    // 0, timer, prescaler 16: a control word with "time constant follows" then the constant. The write strobe falls in
    // the first clock of the write cycle (dma.vhd:149-155) and the channel registers it on the CLK_28 edge after
    // (ctc_chan.vhd:246-254). The block puts the constant at byte 1 (A) or byte 2 (B): one byte = 6 clocks = 48 master
    // cycles = 3 prescaler periods (the prescaler runs free once the channel runs), so at the slot's end A has counted
    // exactly 3 more than B. A write applied at the slot start would give the same count in both.
    {
        auto run = [](const std::vector<uint8_t>& blk) -> int {
            Emulator emu;
            if (!dws_build(emu, MachineType::ZXN_ISSUE2)) return -1;
            for (size_t i = 0; i < blk.size(); ++i) emu.mmu().write(static_cast<uint16_t>(0x8000 + i), blk[i]);
            dws_program([&](uint8_t x) { emu.dma().write(x, false); }, false, 0x8000, true, 0x183B,
                        static_cast<uint16_t>(blk.size()), -1, -1);
            emu.execute_single_instruction();
            return emu.port().read(0x183B);
        };
        // The reference: a bare Ctc written at the rule's edges. Byte j's write strobe is at clock 6j + 3 (3+3 cycles, no
        // contention), master cycle 8 * (6j + 3) + 4 into the slot (the falling edge, half a clock in), and the channel
        // registers it one cycle later: the CPU path's `request edge + 1`. The slot is 6 bytes = 288 master cycles.
        auto ref = [](const std::vector<uint8_t>& blk) -> int {
            Ctc c;
            c.reset();
            uint32_t at = 0;
            for (size_t j = 0; j < blk.size(); ++j) {
                const uint32_t w = static_cast<uint32_t>(8 * (6 * j + 3) + 4 + 1);
                c.tick(w - at);
                at = w;
                c.write(0, blk[j]);
            }
            c.tick(288 - at);
            return c.read(0);
        };
        const std::vector<uint8_t> blkA = {0x05, 0xFF, 0x00, 0x00, 0x00, 0x00};
        const std::vector<uint8_t> blkB = {0x01, 0x05, 0xFF, 0x00, 0x00, 0x00};
        const int a = run(blkA), b = run(blkB);
        const int ra = ref(blkA), rb = ref(blkB);
        check("DWS-54", "Next 3.5 MHz, DMA writes CTC channel 0's time constant as byte 1 / byte 2 of a block: the count at "
              "the slot's end is 3 lower for the earlier write and equals a bare Ctc written at each strobe edge + 1 "
              "(a write within 5 cycles of that edge reads the same here; DWS-56 and DWS-57 pin the edge)",
              a > 0 && b > 0 && a < 0xFF && b < 0xFF && b - a == 3 && a == ra && b == rb,
              fmt("A=%d B=%d ref %d/%d (want B - A = 3, equal to the reference)", a, b, ra, rb));
    }
    // DWS-56 / DWS-57: the device edge of a DMA port write, S + W*d + d/2 + 1, read at master-cycle resolution.
    {
        const auto r = dws_ctc_edge(3, true, 1);
        check("DWS-56", "28 MHz, DMA block to CTC0 then a CPU IN of its count at every sample phase: each equals a CTC written "
              "at S + (6j+3) + 1, and one phase sees a write one cycle earlier differently (d = 1: no half clock)",
              r.ok && r.mismatches == 0 && r.bad_len == 0 && r.blind >= 1,
              fmt("mismatches=%d bad_len=%d blind=%d %s", r.mismatches, r.bad_len, r.blind, r.detail.c_str()));
    }
    {
        const auto r = dws_ctc_edge(0, false, 4);
        check("DWS-57", "3.5 MHz, same: each equals a CTC written at S + 8(6j+3) + 4 + 1, and a phase sees a write at the clock "
              "start (half a clock earlier) differently",
              r.ok && r.mismatches == 0 && r.bad_len == 0 && r.blind >= 1,
              fmt("mismatches=%d bad_len=%d blind=%d %s", r.mismatches, r.bad_len, r.blind, r.detail.c_str()));
    }
    // DWS-55: bare Dma, the write callback's flag and strobe clock.
    {
        Dma dma;
        fresh(dma);
        struct W { bool in; uint32_t clk; };
        static std::vector<W> writes;
        static std::vector<bool> read_in;
        static Dma* dp;
        writes.clear(); read_in.clear(); dp = &dma;
        dma.bus_cycle_contention = [](uint16_t, Dma::BusCycle k, uint8_t, uint32_t) -> Dma::BusStretch {
            return k == Dma::BusCycle::Io ? Dma::BusStretch{2, 5, 3} : Dma::BusStretch{};
        };
        dma.read_memory = [](uint16_t) -> uint8_t { read_in.push_back(dp->in_io_write()); return 0; };
        dma.write_io = [](uint16_t, uint8_t) { writes.push_back({dp->in_io_write(), dp->write_strobe_clock()}); };
        dws_program([&](uint8_t v) { dma.write(v, false); }, false, 0x8000, true, 0x1234, 2, -1, -1);
        dma.execute_burst(16);
        const bool ok = writes.size() == 2 && writes[0].in && writes[0].clk == 5 && writes[1].in && writes[1].clk == 18
                     && read_in.size() == 2 && !read_in[0] && !read_in[1] && !dma.in_io_write()
                     && dma.last_burst_tstates() == 26;
        check("DWS-55", "bare Dma, I/O write stretched {lead 2, tail 5}: in_io_write() is true only inside the write callback, "
              "strobe clock 5 and 18 (after each cycle's lead), burst 26 clocks",
              ok, fmt("writes=%zu c0=%u c1=%u t=%u", writes.size(), writes.empty() ? 0 : writes[0].clk,
                      writes.size() < 2 ? 0 : writes[1].clk, dma.last_burst_tstates()));
    }
}

void group28_dma_port_read_sample() {
    set_group("G28 DMA Port-Read Sample Time");
    group28_n5_rows();

    {
        const std::string path = std::string("/tmp/dws48-") + std::to_string(static_cast<long>(::getpid())) + ".tap";
        {
            // One header block (19 bytes): the pilot alone is seconds long.
            std::vector<uint8_t> tap = {19, 0, 0x00, 3, 'd', 'w', 's', ' ', ' ', ' ', ' ', ' ', ' ', ' ', 4, 0, 0x00, 0x80, 0x00, 0x80, 0};
            uint8_t sum = 0;
            for (size_t i = 2; i + 1 < tap.size(); ++i) sum ^= tap[i];
            tap.back() = sum;
            std::FILE* f = std::fopen(path.c_str(), "wb");
            if (f) { std::fwrite(tap.data(), 1, tap.size(), f); std::fclose(f); }
        }
        Emulator emu;
        bool ok = dws_build(emu, MachineType::ZX48K);
        uint32_t b = 0, e = 0;
        if (ok) {
            emu.load_tap(path, /*fast_load=*/false);
            emu.tape().start_realtime_playback();
            for (int i = 0; i < 8; ++i) emu.mmu().write(static_cast<uint16_t>(0x8000 + i), 0x55);
            b = emu.tape().ticks_since_edge();
            dws_program([&](uint8_t v) { emu.dma().write(v, false); }, false, 0x8000, false, 0x9000, 8, -1, -1);
            emu.execute_single_instruction();
            e = emu.tape().ticks_since_edge();
        }
        std::remove(path.c_str());
        check("DWS-48", "a real-time TAP keeps playing through a DMA slot: ticks_since_edge() grows by the slot's 48 T",
              ok && e - b == 48 && b + 48 < 2168, fmt("before=%u after=%u (want +48)", b, e));
    }

    {
        Emulator emu;
        bool ok = dws_build(emu, MachineType::ZX48K);
        uint16_t pc2 = 0, pc3 = 0, sp3 = 0, mem = 0;
        int t1 = 0, t2 = 0, t3 = 0;
        if (ok) {
            for (int i = 0; i < 0x20; ++i) emu.mmu().write(static_cast<uint16_t>(0x8000 + i), 0x00);
            auto r = emu.cpu().get_registers();
            r.PC = 0x8000; r.SP = 0xBF00; r.IFF1 = r.IFF2 = 1; r.IM = 1;
            emu.cpu().set_registers(r);
            emu.port().out(0x243B, 0xC8);   // NR 0xC8 through 0x253B: a read that syncs the devices and the fabric
            emu.clock().tick(5000 - emu.clock().get());
            emu.im2().raise_req(Im2Controller::DevIdx::ULA, 5100);
            dws_program([&](uint8_t v) { emu.dma().write(v, false); }, true, 0x253B, false, 0xA000, 16, -1, -1);
            t1 = emu.execute_single_instruction();
            t2 = emu.execute_single_instruction();
            pc2 = emu.cpu().get_registers().PC;
            t3 = emu.execute_single_instruction();
            const auto r3 = emu.cpu().get_registers();
            pc3 = r3.PC; sp3 = r3.SP;
            mem = static_cast<uint16_t>(emu.mmu().read(sp3) | (emu.mmu().read(static_cast<uint16_t>(sp3 + 1)) << 8));
        }
        check("DWS-50", "a request raised during a DMA burst of NR 0xC8 reads is latched at the next instruction's tick, "
              "not in the burst (a read syncs the devices but not the fabric): the NOP runs, then the IM 1 acknowledge (im2.h:95-103, im2.cpp:390)",
              ok && t1 == 96 && t2 == 4 && pc2 == 0x8001 && pc3 == 0x0038 && sp3 == 0xBEFE && mem == 0x8001,
              fmt("t=%d,%d,%d pc=0x%04X,0x%04X sp=0x%04X (sp)=0x%04X (want 96,4,.. 0x8001,0x0038 0xBEFE 0x8001)",
                  t1, t2, t3, pc2, pc3, sp3, mem));
    }
}

// ══ Group 29 — GH #629: the zxnDDMA loop takes the zxnDMA's wait sources (GH #634) ══
//
// ORACLE: doc/design/ZXNDDMA-INTERIM-REQUIREMENTS.md. DDMA-M-01 / OP-19: a zxnDDMA byte costs the zxnDMA's
// cycles; DDMA-K-03: a transparent byte costs the same as an opaque one; DDMA-L-02: a fill byte has no read
// cycle; DDMA-P-03: physical mode bypasses the MMU, and mem_contend derives from the MMU page (zxnext.vhd:2952-2959,
// :4489-4493), so a physical cycle gets no contention (OP-24; alternatives there). The document is
// silent on ULA contention, so a zxnDDMA bus cycle inherits the zxnDMA's (GH #634: zxula.vhd:587-600,
// dma.vhd:140-179), the literals being the DWS-nn ones of the same bursts with a flag set.

namespace {
// A full-Emulator DDMA burst: `cmds` go to port 0x6B first (zxnDDMA commands), then a DWS-style block.
DwsRun zddw_burst(MachineType type, bool aio, uint16_t a, bool bio, uint16_t b, std::initializer_list<int> cmds,
                  const std::function<void(Emulator&)>& pre = {}, const std::function<void(Emulator&)>& post = {},
                  int ta = -1, int tb = -1) {
    DwsRun r;
    Emulator emu;
    EmulatorConfig cfg;
    cfg.type = type;
    cfg.rewind_buffer_frames = 0;
    cfg.experimental_core_30303 = true;
    if (!emu.init(cfg)) return r;
    if (pre) pre(emu);
    dws_seek(emu, 0);
    for (int c : cmds) emu.dma().write(static_cast<uint8_t>(c), false);
    dws_program([&](uint8_t v) { emu.dma().write(v, false); }, aio, a, bio, b, 8, ta, tb);
    r.t = emu.execute_single_instruction();
    if (post) post(emu);
    r.ok = true;
    return r;
}

// The same DDMA flag with a transparent colour no byte of these rows carries: the zxnDDMA loop with zxnDMA data.
const std::initializer_list<int> kZddwTransp = {0xDF, 0x04, 0xF3, 0xAB};
}  // namespace

void group29_ddma_wait_sources() {
    set_group("G29 zxnDDMA wait sources GH629");
    auto fill11 = [](Emulator& e) { for (int i = 0; i < 16; ++i) e.mmu().write(static_cast<uint16_t>(0x4000 + i), 0x11); };

    {
        const auto r = zddw_burst(MachineType::ZX48K, false, 0x4000, false, 0x8000, kZddwTransp, fill11);
        check("ZDD-W01", "zxnDDMA loop, 48K bank 5 -> bank 2 at the ULA origin: the read's clock 1 is stopped by "
              "contention as the zxnDMA's (DWS-01: 62 T)",
              r.ok && r.t == 62, fmt("t=%d (want 62)", r.t));
    }
    {
        const auto r = zddw_burst(MachineType::ZX48K, false, 0x8000, false, 0x4000, kZddwTransp);
        check("ZDD-W02", "zxnDDMA loop, bank 2 -> bank 5: the write's clock 1 is stopped (DWS-02: 67 T)",
              r.ok && r.t == 67, fmt("t=%d (want 67)", r.t));
    }
    {
        auto pre = [](Emulator& e) {
            for (int i = 0; i < 8; ++i) {
                e.mmu().write(static_cast<uint16_t>(0x8000 + i), 0x55);
                e.mmu().write(static_cast<uint16_t>(0x4000 + i), 0x99);
            }
        };
        bool untouched = false;
        auto post = [&](Emulator& e) {
            untouched = true;
            for (int i = 0; i < 8; ++i) untouched = untouched && e.mmu().read(static_cast<uint16_t>(0x4000 + i)) == 0x99;
        };
        const auto r = zddw_burst(MachineType::ZX48K, false, 0x8000, false, 0x4000, {0xDF, 0x04, 0xF3, 0x55}, pre, post);
        check("ZDD-W03", "zxnDDMA loop, every byte equals the transparent colour (nothing written): the same 67 T as "
              "the opaque copy, a skipped write cycle pays its stretch (DDMA-K-03)",
              r.ok && r.t == 67 && untouched, fmt("t=%d untouched=%d (want 67/1)", r.t, (int)untouched));
    }
    {
        const auto r = zddw_burst(MachineType::ZX48K, true, 0x40FF, false, 0x8000, kZddwTransp);
        check("ZDD-W04", "zxnDDMA loop, I/O source 0x40FF (page contended, port not): the page term stretches every "
              "clock of the read (DWS-08: 124 T)",
              r.ok && r.t == 124, fmt("t=%d (want 124)", r.t));
    }
    {
        const auto r = zddw_burst(MachineType::ZX48K, false, 0x8000, true, 0x40FE, kZddwTransp);
        check("ZDD-W05", "zxnDDMA loop, memory -> I/O destination 0x40FE (port contended): the write's clock 1 only "
              "(DWS-11: 67 T)",
              r.ok && r.t == 67, fmt("t=%d (want 67)", r.t));
    }
    {
        bool filled = false;
        auto post = [&](Emulator& e) {
            filled = true;
            for (int i = 0; i < 8; ++i) filled = filled && e.mmu().read(static_cast<uint16_t>(0x5000 + i)) == 0x5A;
        };
        const auto r = zddw_burst(MachineType::ZX48K, false, 0x4000, false, 0x5000, {0xDF, 0x08, 0xF7, 0x5A}, {}, post);
        check("ZDD-W06", "zxnDDMA fill into bank 5 from a bank 5 source address: no read cycle, so no read stretch; "
              "the writes alone: 3 + 7 x 8 = 59 T (DDMA-L-02, zxula.vhd:587-595)",
              r.ok && r.t == 59 && filled, fmt("t=%d filled=%d (want 59/1)", r.t, (int)filled));
    }
    {
        bool copied = false;
        auto pre = [](Emulator& e) { for (int i = 0; i < 8; ++i) e.mmu().write(static_cast<uint16_t>(0x4000 + i), static_cast<uint8_t>(0x30 + i)); };
        auto post = [&](Emulator& e) {
            copied = true;
            for (int i = 0; i < 8; ++i) copied = copied && e.mmu().read(static_cast<uint16_t>(0x8000 + i)) == 0x30 + i;
        };
        const auto r = zddw_burst(MachineType::ZX48K, false, 0x4000, false, 0x8000, {0xDF, 0x01, 0xD7, 0x05, 0xDB, 0x04}, pre, post);
        check("ZDD-W07", "zxnDDMA physical copy 0x054000 -> 0x048000 (low 16 bits 0x4000 and 0x8000): physical mode "
              "bypasses the MMU, no contention: 8 x 6 = 48 T (DDMA-P-03, OP-24; reading (a) would give 62 T)",
              r.ok && r.t == 48 && copied, fmt("t=%d copied=%d (want 48/1)", r.t, (int)copied));
    }
    {
        const auto r = zddw_burst(MachineType::ZX_PLUS3, false, 0x4000, false, 0x8000, kZddwTransp);
        check("ZDD-W08", "zxnDDMA loop on +3 timing: the WAIT is sampled in the read cycle's last clock (DWS-14: 69 T)",
              r.ok && r.t == 69, fmt("t=%d (want 69)", r.t));
    }
    {
        auto fast = [](Emulator& e) { g23_set_speed(e, 1); };
        const auto r = zddw_burst(MachineType::ZX48K, false, 0x4000, false, 0x8000, kZddwTransp, fast);
        check("ZDD-W09", "zxnDDMA loop at 7 MHz: contention only fires at 3.5 MHz (DWS-07: 48 T)",
              r.ok && r.t == 48, fmt("t=%d (want 48)", r.t));
    }
    // The 28 MHz wait stays off under the experimental core for the flagged loop too (GH #631).
    {
        struct Out { int t; uint32_t waits; bool copied; bool ok; };
        auto run = [&](uint8_t speed) {
            Out o{0, 0, false, false};
            Emulator emu;
            EmulatorConfig cfg;
            cfg.type = MachineType::ZXN_ISSUE2;
            cfg.rewind_buffer_frames = 0;
            cfg.experimental_core_30303 = true;
            if (!emu.init(cfg)) return o;
            o.ok = true;
            g23_set_speed(emu, speed);
            emu.nextreg().write(0x52, 0x20);
            emu.nextreg().write(0x54, 0x22);
            emu.nextreg().write(0x56, 0x20);
            for (int i = 0; i < 8; ++i) emu.mmu().write(static_cast<uint16_t>(0x4000 + i), static_cast<uint8_t>(0xE0 + i));
            for (int c : {0xDF, 0x04, 0xF3, 0x00}) emu.dma().write(static_cast<uint8_t>(c), false);
            o.t = g23_run_dma_step(emu, 0x4000, 0x8000, 8);
            o.waits = emu.dma().last_burst_read_wait_tstates();
            o.copied = true;
            for (int i = 0; i < 8; ++i) o.copied = o.copied && emu.mmu().read(static_cast<uint16_t>(0x8000 + i)) == 0xE0 + i;
            return o;
        };
        const Out at28 = run(3), at14 = run(2);
        check("ZDD-W18", "zxnDDMA loop, SRAM source at 28 MHz with the experimental core: no read wait, the T-states of "
              "the same burst at 14 MHz (GH #631; 3.02.03 would take 40 T vs 32 T)",
              at28.ok && at14.ok && at28.waits == 0 && at28.t == at14.t && at28.copied && at14.copied,
              fmt("t28=%d t14=%d waits28=%u copied=%d/%d", at28.t, at14.t, at28.waits, (int)at28.copied, (int)at14.copied));
    }
    // DMA I/O reads sample where the DMA takes the byte (GH #634 N5), on the zxnDDMA loop too: DWS-34 with the flag.
    {
        Emulator emu;
        EmulatorConfig cfg;
        cfg.type = MachineType::ZXN_ISSUE2;
        cfg.rewind_buffer_frames = 0;
        cfg.experimental_core_30303 = true;
        std::vector<uint8_t> v;
        bool ok = emu.init(cfg);
        if (ok) {
            emu.port().out(0x243B, 0x1F);
            emu.clock().tick(static_cast<int>(kDwsB - 160 - emu.clock().get()));
            for (int c : kZddwTransp) emu.dma().write(static_cast<uint8_t>(c), false);
            dws_program([&](uint8_t x) { emu.dma().write(x, false); }, true, 0x253B, false, 0x9000, 8, -1, -1);
            emu.execute_single_instruction();
            for (int i = 0; i < 8; ++i) v.push_back(emu.mmu().read(static_cast<uint16_t>(0x9000 + i)));
        }
        check("ZDD-W10", "zxnDDMA loop, NR 0x1F read through the DMA 160 master cycles before the cvc step: bytes 0-3 "
              "before, 4-7 after (each read sampled at its own latch edge, as DWS-34)",
              ok && v == std::vector<uint8_t>({35, 35, 35, 35, 36, 36, 36, 36}), dws_hex(v));
    }
    // Bare Dma: the zxnDDMA loop's call protocol with the hook, the sample-time flags and the strobe clock.
    {
        Dma dma;
        dma.set_ddma_enabled(true);
        fresh(dma);
        struct Rec { bool in; uint32_t latch; uint32_t reload; };
        static std::vector<Rec> reads;
        static std::vector<bool> write_in;
        static Dma* dp;
        reads.clear(); write_in.clear(); dp = &dma;
        dma.bus_cycle_contention = [](uint16_t, Dma::BusCycle k, uint8_t, uint32_t) -> Dma::BusStretch {
            return k == Dma::BusCycle::Io ? Dma::BusStretch{2, 5, 3} : Dma::BusStretch{};
        };
        dma.read_io = [](uint16_t) -> uint8_t { reads.push_back({dp->in_io_read(), dp->read_latch_clock(), dp->read_reload_clock()}); return 0; };
        dma.write_memory = [](uint16_t, uint8_t) { write_in.push_back(dp->in_io_read()); };
        for (int c : kZddwTransp) dma.write(static_cast<uint8_t>(c), false);
        dws_program([&](uint8_t v) { dma.write(v, false); }, true, 0x1234, false, 0x9000, 2, -1, -1);
        dma.execute_burst(16);
        const bool ok = reads.size() == 2 && reads[0].in && reads[0].latch == 9 && reads[0].reload == 5
                     && reads[1].in && reads[1].latch == 22 && reads[1].reload == 18
                     && write_in.size() == 2 && !write_in[0] && !write_in[1] && !dma.in_io_read()
                     && dma.last_burst_tstates() == 26;
        check("ZDD-W11", "bare zxnDDMA, I/O read stretched {lead 2, tail 5, last 3}: in_io_read() only inside the read "
              "callback, latch clock 9 and 22, reload 5 and 18, 26 clocks (DWS-42)",
              ok, fmt("reads=%zu l0=%u/%u t=%u", reads.size(), reads.empty() ? 0 : reads[0].latch,
                      reads.empty() ? 0 : reads[0].reload, dma.last_burst_tstates()));
    }
    {
        Dma dma;
        dma.set_ddma_enabled(true);
        fresh(dma);
        struct W { bool in; uint32_t clk; };
        static std::vector<W> writes;
        static std::vector<bool> read_in;
        static Dma* dp;
        writes.clear(); read_in.clear(); dp = &dma;
        dma.bus_cycle_contention = [](uint16_t, Dma::BusCycle k, uint8_t, uint32_t) -> Dma::BusStretch {
            return k == Dma::BusCycle::Io ? Dma::BusStretch{2, 5, 3} : Dma::BusStretch{};
        };
        dma.read_memory = [](uint16_t) -> uint8_t { read_in.push_back(dp->in_io_write()); return 0x11; };
        dma.write_io = [](uint16_t, uint8_t) { writes.push_back({dp->in_io_write(), dp->write_strobe_clock()}); };
        for (int c : kZddwTransp) dma.write(static_cast<uint8_t>(c), false);
        dws_program([&](uint8_t v) { dma.write(v, false); }, false, 0x8000, true, 0x1234, 2, -1, -1);
        dma.execute_burst(16);
        const bool ok = writes.size() == 2 && writes[0].in && writes[0].clk == 5 && writes[1].in && writes[1].clk == 18
                     && read_in.size() == 2 && !read_in[0] && !read_in[1] && !dma.in_io_write()
                     && dma.last_burst_tstates() == 26;
        check("ZDD-W12", "bare zxnDDMA, I/O write stretched {lead 2, tail 5}: in_io_write() only inside the write "
              "callback, strobe clock 5 and 18 (after each cycle's lead), 26 clocks (DWS-55)",
              ok, fmt("writes=%zu c0=%u c1=%u t=%u", writes.size(), writes.empty() ? 0 : writes[0].clk,
                      writes.size() < 2 ? 0 : writes[1].clk, dma.last_burst_tstates()));
    }
    // The hook's call list on the zxnDDMA loop: who is asked, and at which clock.
    {
        Dma dma;
        dma.set_ddma_enabled(true);
        fresh(dma);
        g_dws_calls.clear();
        dma.bus_cycle_contention = [](uint16_t a, Dma::BusCycle k, uint8_t c, uint32_t at) -> Dma::BusStretch {
            g_dws_calls.push_back({a, k, c, at});
            return {};
        };
        for (int c : {0xDF, 0x08, 0xF7, 0x5A}) dma.write(static_cast<uint8_t>(c), false);
        dws_program([&](uint8_t v) { dma.write(v, false); }, false, 0x8000, false, 0x9000, 2, -1, -1);
        dma.execute_burst(16);
        const bool ok = g_dws_calls.size() == 2
            && g_dws_calls[0].addr == 0x9000 && g_dws_calls[0].kind == Dma::BusCycle::Memory && g_dws_calls[0].clocks == 3 && g_dws_calls[0].at == 0
            && g_dws_calls[1].addr == 0x9001 && g_dws_calls[1].kind == Dma::BusCycle::Memory && g_dws_calls[1].clocks == 3 && g_dws_calls[1].at == 3;
        check("ZDD-W13", "bare zxnDDMA fill: the hook sees the two write cycles only (no read cycle), at clocks 0 and 3 "
              "(DDMA-L-01/L-02)",
              ok, fmt("calls=%zu", g_dws_calls.size()));
    }
    {
        Dma dma;
        g26_fresh(dma);
        g_dws_calls.clear();
        dma.bus_cycle_contention = [](uint16_t a, Dma::BusCycle k, uint8_t c, uint32_t at) -> Dma::BusStretch {
            g_dws_calls.push_back({a, k, c, at});
            return {};
        };
        g26_phys[0x054000] = 0x21; g26_phys[0x054001] = 0x22;
        g26_w(dma, {0xDF, 0x01, 0xD7, 0x05, 0xDB, 0x04});
        g26_std(dma, 0x4000, 2, 0x8000);
        g26_w(dma, {0xCF, 0x87});
        g26_run(dma);
        check("ZDD-W14", "bare zxnDDMA physical -> physical, 2 bytes: the hook is never asked (no MMU page, OP-24), "
              "both bytes copied (DDMA-P-03)",
              g_dws_calls.empty() && g26_phys[0x048000] == 0x21 && g26_phys[0x048001] == 0x22,
              fmt("calls=%zu dst=%02X,%02X", g_dws_calls.size(), g26_phys[0x048000], g26_phys[0x048001]));
    }
    {
        Dma dma;
        dma.set_ddma_enabled(true);
        fresh(dma);
        g_dws_calls.clear();
        static std::vector<uint8_t> written;
        written.clear();
        dma.bus_cycle_contention = [](uint16_t a, Dma::BusCycle k, uint8_t c, uint32_t at) -> Dma::BusStretch {
            g_dws_calls.push_back({a, k, c, at});
            return {};
        };
        dma.write_memory = [](uint16_t, uint8_t v) { written.push_back(v); };
        for (int c : {0xDF, 0x04, 0xF3, 0x00}) dma.write(static_cast<uint8_t>(c), false);   // memory is all 0x00
        dws_program([&](uint8_t v) { dma.write(v, false); }, false, 0x8000, false, 0x9000, 2, -1, -1);
        dma.execute_burst(16);
        const bool ok = g_dws_calls.size() == 4 && written.empty()
            && g_dws_calls[0].addr == 0x8000 && g_dws_calls[0].at == 0
            && g_dws_calls[1].addr == 0x9000 && g_dws_calls[1].at == 3
            && g_dws_calls[2].addr == 0x8001 && g_dws_calls[2].at == 6
            && g_dws_calls[3].addr == 0x9001 && g_dws_calls[3].at == 9
            && dma.last_burst_tstates() == 12;
        check("ZDD-W15", "bare zxnDDMA, both bytes transparent: nothing written, the hook is still asked for each write "
              "cycle (at clocks 3 and 9) and the burst is 12 clocks (DDMA-K-03)",
              ok, fmt("calls=%zu written=%zu t=%u", g_dws_calls.size(), written.size(), dma.last_burst_tstates()));
    }
    {
        Dma dma;
        dma.set_ddma_enabled(true);
        fresh(dma);
        g_dws_dma = &dma;
        g_dws_strobe.clear();
        dma.write_memory = [](uint16_t a, uint8_t v) { g_mem[a] = v; g_dws_strobe.push_back(g_dws_dma->last_burst_tstates()); };
        dma.bus_cycle_contention = [](uint16_t a, Dma::BusCycle k, uint8_t, uint32_t) -> Dma::BusStretch {
            return k == Dma::BusCycle::Memory && (a < 0x9000) ? Dma::BusStretch{1, 3} : Dma::BusStretch{5, 2};
        };
        for (int c : {0xDF, 0x04, 0xF3, 0xAB}) dma.write(static_cast<uint8_t>(c), false);
        dws_program([&](uint8_t v) { dma.write(v, false); }, false, 0x8000, false, 0x9000, 4, -1, -1);
        dma.execute_burst(16);
        const uint32_t total = dma.last_burst_tstates();
        const uint32_t cont = dma.last_burst_contention_tstates();
        g_dws_dma = nullptr;
        check("ZDD-W16", "bare zxnDDMA, stub hook {1,3} on reads / {5,2} on writes: strobes after the write lead "
              "(clocks 12, 29, 46, 63), burst 68 clocks, contention sum 44 (DWS-23)",
              g_dws_strobe == std::vector<uint32_t>({12, 29, 46, 63}) && total == 68 && cont == 44,
              fmt("strobes=%zu total=%u cont=%u (want 4 68 44)", g_dws_strobe.size(), total, cont));
    }
    {
        Emulator emu;
        EmulatorConfig cfg;
        cfg.type = MachineType::ZX48K;
        cfg.rewind_buffer_frames = 0;
        cfg.experimental_core_30303 = true;
        bool ok = emu.init(cfg);
        int t = 0, lb = 0;
        uint16_t tm = 0;
        if (ok) {
            for (int i = 0; i < 8; ++i) emu.mmu().write(static_cast<uint16_t>(0x4000 + i), 0x22);
            dws_seek(emu, 2);
            for (int c : kZddwTransp) emu.dma().write(static_cast<uint8_t>(c), false);
            dws_program([&](uint8_t v) { emu.dma().write(v, false); }, false, 0x4000, false, 0x8000, 8, -1, 0x21, 0xFF);
            t = emu.execute_single_instruction();
            lb = static_cast<int>(emu.dma().last_burst_tstates());
            tm = emu.dma().dma_timer();
        }
        check("ZDD-W17", "zxnDDMA loop, continuous, prescaler 0xFF, burst at h4: READ_1 stopped 6 clocks; the timer counts "
              "6 edges, not 12 (DWS-20: the contention sum feeds the slot)",
              ok && t == 12 && lb == 12 && tm == 48, fmt("t=%d last_burst=%d timer=%u (want 12/12/48)", t, lb, tm));
    }
    {
        Emulator emu;
        EmulatorConfig cfg;
        cfg.type = MachineType::ZX48K;
        cfg.rewind_buffer_frames = 0;
        cfg.experimental_core_30303 = true;
        bool ok = emu.init(cfg);
        int t[4] = {0, 0, 0, 0};
        uint16_t tm[4] = {0, 0, 0, 0};
        if (ok) {
            dws_seek(emu, 0);
            for (int c : {0xDF, 0x01, 0xD7, 0x05, 0xDB, 0x04}) emu.dma().write(static_cast<uint8_t>(c), false);
            dws_program([&](uint8_t v) { emu.dma().write(v, false); }, false, 0x4000, false, 0x8000, 8, -1, 0x21, 0xFF);
            for (int i = 0; i < 4; ++i) { t[i] = emu.execute_single_instruction(); tm[i] = emu.dma().dma_timer(); }
        }
        check("ZDD-W19", "zxnDDMA physical source, continuous, prescaler 0xFF: the held-bus idle clocks have no MMU page (DDMA-P-03, OP-24), "
              "so none is stopped (DWS-18 with a physical source: 6, 1, 1, 1 T; the timer counts every clock)",
              ok && t[0] == 6 && t[1] == 1 && t[2] == 1 && t[3] == 1 && tm[0] == 48 && tm[1] == 56 && tm[2] == 64 && tm[3] == 72,
              fmt("t=%d,%d,%d,%d timer=%u,%u,%u,%u (want 6,1,1,1 / 48,56,64,72)",
                  t[0], t[1], t[2], t[3], tm[0], tm[1], tm[2], tm[3]));
    }
    // F1: an I/O port is never physical (OP-10, DDMA-P-08): physical flag + I/O source keeps the zxnDMA idle-clock rule.
    {
        Emulator emu;
        EmulatorConfig cfg;
        cfg.type = MachineType::ZX48K;
        cfg.rewind_buffer_frames = 0;
        cfg.experimental_core_30303 = true;
        bool ok = emu.init(cfg);
        int t[4] = {0, 0, 0, 0};
        uint16_t tm[4] = {0, 0, 0, 0};
        if (ok) {
            dws_seek(emu, 0);
            for (int c : {0xDF, 0x01, 0xDB, 0x04}) emu.dma().write(static_cast<uint8_t>(c), false);
            dws_program([&](uint8_t v) { emu.dma().write(v, false); }, true, 0x40FF, false, 0x8000, 8, -1, 0x21, 0xFF);
            for (int i = 0; i < 4; ++i) { t[i] = emu.execute_single_instruction(); tm[i] = emu.dma().dma_timer(); }
        }
        check("ZDD-W20", "zxnDDMA physical flag with an I/O source at a contended page (an I/O port is never physical, OP-10), "
              "continuous, prescaler 0xFF: the idle clocks are stopped as without the flag (DWS-08 byte 1 = 12 T, then 5, 1, 7)",
              ok && t[0] == 12 && t[1] == 5 && t[2] == 1 && t[3] == 7 && tm[0] == 48 && tm[1] == 56 && tm[2] == 64 && tm[3] == 72,
              fmt("t=%d,%d,%d,%d timer=%u,%u,%u,%u (want 12,5,1,7 / 48,56,64,72)",
                  t[0], t[1], t[2], t[3], tm[0], tm[1], tm[2], tm[3]));
    }
    // F2: the cycle length handed to the hook is the cycle's own (read = port A timing, write = port B timing).
    {
        Dma dma;
        dma.set_ddma_enabled(true);
        fresh(dma);
        g_dws_calls.clear();
        dma.bus_cycle_contention = [](uint16_t a, Dma::BusCycle k, uint8_t c, uint32_t at) -> Dma::BusStretch {
            g_dws_calls.push_back({a, k, c, at});
            return {};
        };
        for (int c : kZddwTransp) dma.write(static_cast<uint8_t>(c), false);
        dws_program([&](uint8_t v) { dma.write(v, false); }, true, 0x1234, false, 0x9000, 1, 0x02, 0x00);
        dma.execute_burst(16);
        const bool ok = g_dws_calls.size() == 2
            && g_dws_calls[0].addr == 0x1234 && g_dws_calls[0].kind == Dma::BusCycle::Io && g_dws_calls[0].clocks == 2 && g_dws_calls[0].at == 0
            && g_dws_calls[1].addr == 0x9000 && g_dws_calls[1].kind == Dma::BusCycle::Memory && g_dws_calls[1].clocks == 4 && g_dws_calls[1].at == 2;
        check("ZDD-W21", "bare zxnDDMA, I/O source timing 2 cycles, memory destination 4 cycles: the hook gets 2 clocks for "
              "the read at 0 and 4 for the write at 2 (dma.vhd:307-325, :359-379)",
              ok, fmt("calls=%zu", g_dws_calls.size()));
    }
    {
        Dma dma;
        dma.set_ddma_enabled(true);
        fresh(dma);
        g_dws_calls.clear();
        dma.bus_cycle_contention = [](uint16_t a, Dma::BusCycle k, uint8_t c, uint32_t at) -> Dma::BusStretch {
            g_dws_calls.push_back({a, k, c, at});
            return {};
        };
        for (int c : kZddwTransp) dma.write(static_cast<uint8_t>(c), false);
        dws_program([&](uint8_t v) { dma.write(v, false); }, false, 0x8000, true, 0x1234, 1, 0x00, 0x02);
        dma.execute_burst(16);
        const bool ok = g_dws_calls.size() == 2
            && g_dws_calls[0].addr == 0x8000 && g_dws_calls[0].kind == Dma::BusCycle::Memory && g_dws_calls[0].clocks == 4 && g_dws_calls[0].at == 0
            && g_dws_calls[1].addr == 0x1234 && g_dws_calls[1].kind == Dma::BusCycle::Io && g_dws_calls[1].clocks == 2 && g_dws_calls[1].at == 4;
        check("ZDD-W22", "bare zxnDDMA, memory source timing 4 cycles, I/O destination 2 cycles: the hook gets 4 clocks for "
              "the read at 0 and 2 for the write at 4",
              ok, fmt("calls=%zu", g_dws_calls.size()));
    }
}

// ══════════════════════════════════════════════════════════════════════
// Group 30 - the SPI master's wait on DMA cycles (GH #635)
// Oracle: serial/spi_master.vhd:82,86-100,140,164-165,177 (begin from idle or state_last, state_last after 16
// clocks, o_spi_wait_n <= state_idle or state_last_d); zxnext.vhd:1844 (dma_wait_n), :3274, :3284-3298;
// dma.vhd:140-161,337-356,407-436 (the strobe is held until wait_n); core 3.02.03 (b047011): the strobe still
// held at state_last begins a second exchange (3.02.04 latches spi_active, 515ec76). Times in CLK_CPU edges
// from the slot's start, clock stops excluded; hand-derived in doc/testing/DMA-TEST-PLAN-DESIGN.md.
// ══════════════════════════════════════════════════════════════════════

// A counting SPI slave on the RPI0 chip select: response n is n (1, 2, 3, ...) unless `script` names it; logs
// every byte it receives.
class DspiStub : public SpiDevice {
public:
    int n = 0;
    std::vector<uint8_t> script;
    std::vector<uint8_t> log;
    uint8_t exchange(uint8_t tx) override {
        log.push_back(tx);
        const uint8_t r = static_cast<size_t>(n) < script.size() ? script[static_cast<size_t>(n)]
                                                                 : static_cast<uint8_t>(n + 1);
        ++n;
        return r;
    }
};

bool dspi_build(Emulator& emu, DspiStub& stub, MachineType type = MachineType::ZXN_ISSUE2, int speed = 3) {
    if (!dws_build(emu, type)) return false;
    emu.nextreg().write(0x83, static_cast<uint8_t>(emu.nextreg().cached(0x83) | 0x08));
    emu.spi().attach_device(2, &stub);
    emu.port().out(0x00E7, 0xFB);                      // RPI0 select (SPI-MX-02)
    if (speed >= 0) g23_set_speed(emu, static_cast<uint8_t>(speed));
    return true;
}

// DMA 0xEB (port A I/O, fixed) -> memory 0x8000 (incrementing), `len` bytes, one step; returns the slot's clocks.
int dspi_read_burst(Emulator& emu, uint16_t port = 0x00EB, uint16_t len = 4) {
    dws_program([&](uint8_t v) { emu.dma().write(v, false); }, true, port, false, 0x8000, len, -1, -1);
    return emu.execute_single_instruction();
}

void group30_spi_wait() {
    set_group("G30 SPI wait (GH635)");

    // DSPI-01 / DSPI-02: 4 bytes from an idle master: 34 edges per byte (a read cycle of 18, then the memory
    // write held to the retrigger's state_last_d + 1), for every timing code (all <= 17); the bytes are m0, then
    // the results of exchanges 2, 4, 6 (the held strobe's second exchange is the one the next latch sees).
    {
        Emulator emu; DspiStub stub;
        const bool ok = dspi_build(emu, stub);
        const int t = ok ? dspi_read_burst(emu) : -1;
        std::vector<uint8_t> mem;
        for (int i = 0; ok && i < 4; ++i) mem.push_back(emu.mmu().read(static_cast<uint16_t>(0x8000 + i)));
        // The same burst with both timing codes 2: no timing code changes the 34 (all are 17 clocks or less).
        Emulator emu2; DspiStub stub2;
        int t2 = -1;
        if (dspi_build(emu2, stub2)) {
            dws_program([&](uint8_t v) { emu2.dma().write(v, false); }, true, 0x00EB, false, 0x8000, 4, 0x02, 0x02);
            t2 = emu2.execute_single_instruction();
        }
        check("DSPI-01", "28 MHz, DMA 0xEB -> memory, 4 bytes, master idle: 34 clocks per byte (an 18-clock read cycle, the "
              "write held to state_last_d of the held strobe's second exchange), with the reset timing and with both codes 2",
              ok && t == 136 && t2 == 136, fmt("t=%d t(codes 2)=%d (want 136, 136)", t, t2));
        check("DSPI-02", "same burst: the memory holds m0 = 0, then the results of exchanges 2, 4, 6; the slave saw 8 exchanges",
              ok && mem == std::vector<uint8_t>({0, 2, 4, 6}) && stub.n == 8,
              fmt("mem=%02X %02X %02X %02X exchanges=%d", mem.size() > 0 ? mem[0] : 0, mem.size() > 1 ? mem[1] : 0,
                  mem.size() > 2 ? mem[2] : 0, mem.size() > 3 ? mem[3] : 0, stub.n));
    }
    // DSPI-03: memory -> DMA 0xEB (port B I/O, fixed): each byte is sent twice; the first byte's read is 3 clocks,
    // its write cycle 18, then 34 per byte: 3 + 18 + 34 * 2 = 89.
    {
        Emulator emu; DspiStub stub;
        const bool ok = dspi_build(emu, stub);
        int t = -1;
        if (ok) {
            const uint8_t src[] = {0xA1, 0xB2, 0xC3};
            for (int i = 0; i < 3; ++i) emu.mmu().write(static_cast<uint16_t>(0x8000 + i), src[i]);
            dws_program([&](uint8_t v) { emu.dma().write(v, false); }, false, 0x8000, true, 0x00EB, 3, -1, -1);
            t = emu.execute_single_instruction();
        }
        check("DSPI-03", "28 MHz, memory -> DMA 0xEB, 3 bytes, master idle: the slave receives A1 A1 B2 B2 C3 C3 and the "
              "burst is 3 + 18 + 34 * 2 = 89 clocks",
              ok && t == 89 && stub.log == std::vector<uint8_t>({0xA1, 0xA1, 0xB2, 0xB2, 0xC3, 0xC3}),
              fmt("t=%d (want 89) log size=%zu", t, stub.log.size()));
    }
    // DSPI-04: a cycle that is not on 0xEB waits too. A CPU exchange begun at slot edge 0 holds state_last until
    // edge 16: the first read of a memory-to-memory byte (starts at 0) ends at 17 instead of 3, the write (3
    // clocks) follows: 20 instead of 6.
    {
        Emulator emu; DspiStub stub;
        const bool ok = dspi_build(emu, stub);
        int t = -1;
        if (ok) {
            emu.spi().write_data(0x12, 0);
            for (int i = 0; i < 2; ++i) emu.mmu().write(static_cast<uint16_t>(0x8000 + i), 0x11);
            dws_program([&](uint8_t v) { emu.dma().write(v, false); }, false, 0x8000, false, 0x9000, 1, -1, -1);
            t = emu.execute_single_instruction();
        }
        check("DSPI-04", "28 MHz, a CPU exchange begun at the slot's first edge, then a memory -> memory DMA byte: the read "
              "cycle waits for state_last_d (ends at edge 17) and the byte takes 20 clocks, not 6",
              ok && t == 20 && stub.n == 1, fmt("t=%d (want 20) exchanges=%d", t, stub.n));
    }
    // DSPI-05: a DMA read of 0xEB that starts inside a running exchange (case B) begins one exchange at state_last
    // and gets the value miso_dat held BEFORE the running one's result landed.
    {
        Emulator emu; DspiStub stub;
        stub.script = {0x55, 0x66, 0x77};
        const bool ok = dspi_build(emu, stub);
        int t = -1;
        uint8_t got = 0;
        if (ok) {
            emu.spi().read_data(0);      // miso_dat = 0x55 landed
            emu.spi().read_data(0);      // returns 0x55; exchange 2 running (result 0x66)
            t = dspi_read_burst(emu, 0x00EB, 1);
            got = emu.mmu().read(0x8000);
        }
        check("DSPI-05", "28 MHz, DMA 0xEB read inside a running exchange: the byte is the one before the running exchange's "
              "result (0x55, not 0x66), one exchange more (3 in all), the slot is 33 clocks",
              ok && got == 0x55 && stub.n == 3 && t == 33, fmt("got=%02X exchanges=%d t=%d (want 55, 3, 33)", got, stub.n, t));
    }
    // DSPI-06: the case boundary, on the bare master. A begin at edge 0 reaches state_last X = 16. A strobe whose first
    // edge is 16 (start 15) is busy: if the cycle is already in READ_4 at state_last (2 clocks, natural end 17) it
    // runs one exchange and ends at 17 (X + 1, returning the byte before the running exchange's result); a 3-clock
    // cycle (natural end 18) is still held when state_last_d drops: exchanges at 16 and 32, ends at 33, returning the
    // running exchange's result. First edge 17 (start 16) is idle: two exchanges, ends at first + 17 = 34.
    {
        auto mk = [](SpiMaster& m, DspiStub& s) {
            s.script = {0x55, 0x66, 0x77, 0x88};
            m.attach_device(2, &s); m.write_cs(0xFB); m.write_data(0x12, 0);   // miso_dat 0x55 lands at 17
        };
        SpiMaster e, l, a;
        DspiStub se, sl, sa;
        mk(e, se); mk(l, sl); mk(a, sa);
        const int32_t end_e = e.dma_strobe_end(15, 17), end_l = l.dma_strobe_end(15, 18), end_a = a.dma_strobe_end(16, 18);
        const uint8_t v_e = e.dma_read_data(15, 17), v_l = l.dma_read_data(15, 18);
        (void)a.dma_read_data(16, 18);
        check("DSPI-06", "a strobe whose first edge is state_last of the running exchange (16): a 2-clock cycle runs one exchange, "
              "ends at 17 and reads the byte before the running result (0x00); a 3-clock cycle runs two (16, 32), ends at 33 "
              "and reads the running result 0x55; one edge later (idle) two exchanges, ends at 34",
              end_e == 17 && se.n == 2 && v_e == 0x00 && e.since_begin() == -16
              && end_l == 33 && sl.n == 3 && v_l == 0x55 && l.since_begin() == -32
              && end_a == 34 && sa.n == 3 && a.since_begin() == -33,
              fmt("early end=%d n=%d v=%02X  late end=%d n=%d v=%02X  idle end=%d n=%d (17,2,00  33,3,55  34,3)",
                  end_e, se.n, v_e, end_l, sl.n, v_l, end_a, sa.n));
    }
    // DSPI-17: the same rule for a WRITE strobe (a DMA write never starts inside a busy window, because the read cycle
    // before it waits for state_last_d, so this is the bare master): natural end 17 = one exchange, 18 = two.
    {
        SpiMaster e, l;
        DspiStub se, sl;
        e.attach_device(2, &se); l.attach_device(2, &sl);
        e.write_cs(0xFB); l.write_cs(0xFB);
        e.write_data(0x12, 0); l.write_data(0x12, 0);
        e.dma_write_data(0xA5, 15, 17); l.dma_write_data(0xA5, 15, 18);
        check("DSPI-17", "a DMA write strobe at the running exchange's state_last: a cycle ending at 17 sends the byte once, one "
              "ending at 18 sends it twice (exchanges at 16 and 32)",
              se.n == 2 && se.log.size() == 2 && se.log[1] == 0xA5 && e.since_begin() == -16
              && sl.n == 3 && sl.log.size() == 3 && sl.log[1] == 0xA5 && sl.log[2] == 0xA5 && l.since_begin() == -32,
              fmt("early n=%d since=%d  late n=%d since=%d (2, -16  3, -32)", se.n, e.since_begin(), sl.n, l.since_begin()));
    }
    // DSPI-07: NR 0x83 bit 3 clear: no strobe reaches the master. The byte is 0xFF, no exchange, base length.
    {
        Emulator emu; DspiStub stub;
        const bool ok = dspi_build(emu, stub);
        int t = -1;
        uint8_t got = 0;
        if (ok) {
            emu.nextreg().write(0x83, static_cast<uint8_t>(emu.nextreg().cached(0x83) & ~0x08));
            emu.mmu().write(0x8000, 0x11);
            t = dspi_read_burst(emu, 0x00EB, 1);
            got = emu.mmu().read(0x8000);
        }
        check("DSPI-07", "NR 0x83 bit 3 clear: a DMA read of 0xEB gets 0xFF, starts no exchange and takes the base 6 clocks "
              "(port_eb needs port_spi_io_en, zxnext.vhd:2621)",
              ok && got == 0xFF && stub.n == 0 && t == 6, fmt("got=%02X exchanges=%d t=%d (want FF, 0, 6)", got, stub.n, t));
    }
    // DSPI-09: the CPU's begin edge: the start of the I/O cycle's third clock. At 28 MHz the slot is 12 (11) clocks and
    // the begin edge is 10 (9): the stamp is 2 edges old at the slot's end for OUT (C),A, OUT (n),A and IN A,(C).
    {
        auto run = [](const std::vector<uint8_t>& code) -> int {
            Emulator emu; DspiStub stub;
            if (!dspi_build(emu, stub)) return -1;
            for (size_t i = 0; i < code.size(); ++i) emu.mmu().write(static_cast<uint16_t>(0x8000 + i), code[i]);
            Z80Registers r = emu.cpu().get_registers();
            r.PC = 0x8000; r.SP = 0xBFF0; r.BC = 0x00EB; r.IFF1 = r.IFF2 = 0;
            emu.cpu().set_registers(r);
            emu.execute_single_instruction();
            return emu.spi().since_begin();
        };
        const int a = run({0xED, 0x79}), b = run({0xD3, 0xEB}), c = run({0xED, 0x78});
        check("DSPI-09", "28 MHz: OUT (C),A, OUT (0xEB),A and IN A,(C) on port 0xEB leave the begin stamp 2 edges old at the "
              "slot's end (begin = the third clock of the I/O cycle: t80na.vhd:151-154, :334-352)",
              a == 2 && b == 2 && c == 2, fmt("out(c)=%d out(n)=%d in=%d (want 2 2 2)", a, b, c));
    }
    // DSPI-10: clock stops are not SPI time. 48K, 3.5 MHz, port 0x40EB (contended page): the instruction is stretched but the
    // stamp is still 2 edges old.
    {
        Emulator emu; DspiStub stub;
        const bool ok = dspi_build(emu, stub, MachineType::ZX48K, -1);
        int t = -1, since = -1;
        if (ok) {
            dws_seek(emu, 0);
            emu.mmu().write(0x8000, 0xED); emu.mmu().write(0x8001, 0x79);
            Z80Registers r = emu.cpu().get_registers();
            r.PC = 0x8000; r.SP = 0xBFF0; r.BC = 0x40EB; r.IFF1 = r.IFF2 = 0;
            emu.cpu().set_registers(r);
            t = emu.execute_single_instruction();
            since = emu.spi().since_begin();
        }
        check("DSPI-10", "48K 3.5 MHz, OUT (C),A to port 0x40EB (contended page) at the ULA origin: the slot is stretched past 12 "
              "clocks but the stamp is 2 edges old (the clock is gated by contention, zxnext_top_issue2.vhd:1031,1109)",
              ok && t > 12 && since == 2, fmt("t=%d since=%d (want t>12, 2)", t, since));
    }
    // DSPI-11: HALT repeats absorbed by the batch age the stamp. A begin, one frame of DI HALT: idle at the end; a DMA
    // memory byte then takes its base 6 clocks.
    {
        Emulator emu; DspiStub stub;
        const bool ok = dspi_build(emu, stub);
        int t = -1, since = -1;
        uint64_t batched = 0;
        if (ok) {
            // DI; OUT (0xEB),A; HALT: the begin is the last SPI access before the HALT repeats, so only the
            // edges the batch absorbs can age it past the first repeat.
            const uint8_t code[] = {0xF3, 0xD3, 0xEB, 0x76};
            for (size_t i = 0; i < sizeof code; ++i) emu.mmu().write(static_cast<uint16_t>(0x8000 + i), code[i]);
            Z80Registers r = emu.cpu().get_registers();
            r.PC = 0x8000; r.SP = 0xBFF0; r.IFF1 = r.IFF2 = 0;
            emu.cpu().set_registers(r);
            emu.run_frame();
            since = emu.spi().since_begin();
            batched = emu.halt_repeats_batched_for_test();
            emu.mmu().write(0x9000, 0x11);
            dws_program([&](uint8_t v) { emu.dma().write(v, false); }, false, 0x9000, false, 0x9100, 1, -1, -1);
            t = emu.execute_single_instruction();
        }
        check("DSPI-11", "a begin by OUT (0xEB),A, then a frame of HALT of which the HALT batch absorbs repeats: the master is idle at the "
              "end (stamp saturated) and a DMA memory byte takes its base 6 clocks",
              ok && batched > 0 && since == SpiMaster::kIdle && t == 6,
              fmt("batched=%llu since=%d t=%d (want >0, 17, 6)", static_cast<unsigned long long>(batched), since, t));
    }
    // DSPI-12: the stamp and the previous miso_dat are saved: after a restore a DMA read still sees case B and the old byte.
    {
        SpiMaster m1, m2;
        DspiStub s1, s2;
        s1.script = {0x55, 0x66}; s2.script = {0x55, 0x66, 0x77};
        m1.attach_device(2, &s1); m2.attach_device(2, &s2);
        m1.write_cs(0xFB); m2.write_cs(0xFB);
        m1.write_data(0, 0); m1.write_data(0, 0);      // miso_dat 0x66, previous 0x55
        m1.advance(2);
        std::vector<uint8_t> buf(256, 0);
        StateWriter w(buf.data(), buf.size());
        m1.save_state(w);
        StateReader rd(buf.data(), w.position());
        m2.load_state(rd);
        const int32_t since = m2.since_begin();
        const uint8_t got = m2.dma_read_data(0, 2);
        SpiMaster fresh_m;
        check("DSPI-12", "SpiMaster save/load keeps the begin stamp (2) and the previous miso_dat: a DMA read after the restore is "
              "case B and returns 0x55; a new master is idle",
              since == 2 && got == 0x55 && fresh_m.since_begin() == SpiMaster::kIdle,
              fmt("since=%d got=%02X fresh=%d (want 2, 55, 17)", since, got, fresh_m.since_begin()));
    }
    // DSPI-13: 14 MHz (dma_rw_extend): the same 136 clocks and the same bytes as DSPI-01/02.
    {
        Emulator emu; DspiStub stub;
        const bool ok = dspi_build(emu, stub, MachineType::ZXN_ISSUE2, 2);
        const int t = ok ? dspi_read_burst(emu) : -1;
        std::vector<uint8_t> mem;
        for (int i = 0; ok && i < 4; ++i) mem.push_back(emu.mmu().read(static_cast<uint16_t>(0x8000 + i)));
        check("DSPI-13", "14 MHz: the burst of DSPI-01 is still 136 clocks and the bytes are 0, 2, 4, 6",
              ok && t == 136 && mem == std::vector<uint8_t>({0, 2, 4, 6}), fmt("t=%d (want 136)", t));
    }
    // DSPI-15: the zxnDDMA loop (--experimental-core-30303) takes the same SPI wait and exchanges as the zxnDMA's: the
    // 3.03.03 VHDL is unpublished (GH #632), so it keeps core 3.02.03's two exchanges per strobe until it is read.
    {
        Emulator emu; DspiStub stub;
        EmulatorConfig cfg;
        cfg.type = MachineType::ZXN_ISSUE2;
        cfg.rewind_buffer_frames = 0;
        cfg.experimental_core_30303 = true;
        const bool ok = emu.init(cfg);
        int t = -1;
        std::vector<uint8_t> mem;
        if (ok) {
            emu.nextreg().write(0x83, static_cast<uint8_t>(emu.nextreg().cached(0x83) | 0x08));
            emu.spi().attach_device(2, &stub);
            emu.port().out(0x00E7, 0xFB);
            g23_set_speed(emu, 3);
            for (int c : kZddwTransp) emu.dma().write(static_cast<uint8_t>(c), false);
            dws_program([&](uint8_t v) { emu.dma().write(v, false); }, true, 0x00EB, false, 0x8000, 4, -1, -1);
            t = emu.execute_single_instruction();
            for (int i = 0; i < 4; ++i) mem.push_back(emu.mmu().read(static_cast<uint16_t>(0x8000 + i)));
        }
        check("DSPI-15", "28 MHz, zxnDDMA loop (experimental core), DMA 0xEB -> memory, 4 bytes, master idle: 136 clocks, "
              "bytes 0, 2, 4, 6 and 8 exchanges, as DSPI-01/02",
              ok && t == 136 && mem == std::vector<uint8_t>({0, 2, 4, 6}) && stub.n == 8,
              fmt("t=%d exchanges=%d (want 136, 8)", t, stub.n));
    }
    // DSPI-18 / 19 / 20: a DMA read of 0xEB that starts one or two edges before state_last of a running CPU exchange,
    // from a slot's first edge: the stamp is set with a begin 15 (14) edges before the slot, so X = 1 (2). The cycle's
    // length decides the case (dma.vhd:147, 337): a reset-timing (3) cycle at X - 1 and a timing "00" (4) cycle at X - 2
    // are still in READ_2/3 when state_last_d drops and wait for the held strobe's second exchange (ends at X + 17); a
    // timing "10" (2) cycle at X - 1 is in READ_4 and ends at X + 1 with one exchange. Then the memory write waits
    // for the master (state_last_d of the last exchange).
    {
        struct Case { const char* id; int since; int ta; int want_t; uint8_t want_byte; int want_n; };
        auto run = [](int since, int ta, int& t, uint8_t& byte, int& n) -> bool {
            Emulator emu; DspiStub stub;
            if (!dspi_build(emu, stub)) return false;
            emu.spi().write_data(0x12, -since);                 // response 1: miso_dat = 1, the previous byte 0
            dws_program([&](uint8_t v) { emu.dma().write(v, false); }, true, 0x00EB, false, 0x8000, 1, ta, -1);
            t = emu.execute_single_instruction();
            byte = emu.mmu().read(0x8000);
            n = stub.n;
            return true;
        };
        int t1 = -1, n1 = 0, t2 = -1, n2 = 0, t3 = -1, n3 = 0;
        uint8_t b1 = 0xEE, b2 = 0xEE, b3 = 0xEE;
        const bool ok1 = run(15, -1, t1, b1, n1), ok2 = run(14, 0x00, t2, b2, n2), ok3 = run(15, 0x02, t3, b3, n3);
        check("DSPI-18", "28 MHz, DMA 0xEB -> memory, reset timing (3 clocks) starting 1 edge before state_last of a CPU exchange: "
              "the strobe is held through state_last_d, 2 more exchanges (3 in all), the byte is the CPU exchange's result 1, "
              "the burst 34 clocks",
              ok1 && t1 == 34 && b1 == 0x01 && n1 == 3, fmt("t=%d byte=%02X n=%d (want 34, 01, 3)", t1, b1, n1));
        check("DSPI-19", "28 MHz, timing code 00 (4 clocks) starting 2 edges before state_last: the same late case, "
              "byte 1, 3 exchanges; the read ends at state_last + 17 = 19, the burst at 35",
              ok2 && t2 == 35 && b2 == 0x01 && n2 == 3, fmt("t=%d byte=%02X n=%d (want 35, 01, 3)", t2, b2, n2));
        check("DSPI-20", "28 MHz, timing code 10 (2 clocks) starting 1 edge before state_last: ends at state_last + 1 with one "
              "exchange (2 in all), the byte is the one before the CPU exchange's result (0), the memory write waits for the "
              "new exchange: 18 clocks",
              ok3 && t3 == 18 && b3 == 0x00 && n3 == 2, fmt("t=%d byte=%02X n=%d (want 18, 00, 2)", t3, b3, n3));
    }
    // DSPI-21: contention is not SPI time on the WRITE cycle either. 48K 3.5 MHz at the ULA origin, DMA 0xEB x 4 to
    // 0x4000 (contended page, incrementing) against 0x8000: the clocks net of the contention stops are 136 in both.
    {
        auto run = [](uint16_t dest, int& cont) -> int {
            Emulator emu; DspiStub stub;
            if (!dspi_build(emu, stub, MachineType::ZX48K, -1)) return -1;
            dws_seek(emu, 0);
            dws_program([&](uint8_t v) { emu.dma().write(v, false); }, true, 0x00EB, false, dest, 4, -1, -1);
            const int t = emu.execute_single_instruction();
            cont = static_cast<int>(emu.dma().last_burst_contention_tstates());
            return t;
        };
        int c1 = 0, c0 = 0;
        const int t1 = run(0x4000, c1), t0 = run(0x8000, c0);
        check("DSPI-21", "48K 3.5 MHz, DMA 0xEB x 4 to 0x4000 (contended): the contention is reported (> 0) and the clocks net of it "
              "are 136, as to 0x8000 (no contention)",
              t1 > 0 && c1 > 0 && t1 - c1 == 136 && t0 == 136 && c0 == 0,
              fmt("0x4000 t=%d cont=%d; 0x8000 t=%d cont=%d (want net 136, 136/0)", t1, c1, t0, c0));
    }
    // DSPI-22: the 0xEB read cycle's own end, in both loops: from an idle master it is 18 clocks, so the DMA takes the
    // byte in clock 17 (read_latch_clock) and the write starts at 18 (write_strobe_clock, I/O destination 0x00FE).
    {
        auto probe = [](bool ddma, uint32_t& latch, uint32_t& strobe) -> bool {
            Emulator emu; DspiStub stub;
            if (ddma) {
                EmulatorConfig cfg;
                cfg.type = MachineType::ZXN_ISSUE2;
                cfg.rewind_buffer_frames = 0;
                cfg.experimental_core_30303 = true;
                if (!emu.init(cfg)) return false;
                emu.nextreg().write(0x83, static_cast<uint8_t>(emu.nextreg().cached(0x83) | 0x08));
                emu.spi().attach_device(2, &stub);
                emu.port().out(0x00E7, 0xFB);
                g23_set_speed(emu, 3);
                for (int c : kZddwTransp) emu.dma().write(static_cast<uint8_t>(c), false);
            } else if (!dspi_build(emu, stub)) return false;
            dws_program([&](uint8_t v) { emu.dma().write(v, false); }, true, 0x00EB, true, 0x00FE, 1, -1, -1);
            emu.execute_single_instruction();
            latch = emu.dma().read_latch_clock();
            strobe = emu.dma().write_strobe_clock();
            return true;
        };
        uint32_t l0 = 0, s0 = 0, l1 = 0, s1 = 0;
        const bool ok = probe(false, l0, s0) && probe(true, l1, s1);
        check("DSPI-22", "DMA 0xEB -> port 0x00FE from an idle master, zxnDMA and zxnDDMA loops: the read latches in clock 17 and "
              "the write strobe is at clock 18",
              ok && l0 == 17 && s0 == 18 && l1 == 17 && s1 == 18,
              fmt("dma latch=%u strobe=%u  ddma latch=%u strobe=%u (want 17 18, 17 18)", l0, s0, l1, s1));
    }
    // DSPI-23: the zxnDDMA loop's write direction: memory -> 0xEB sends each byte twice, as DSPI-03.
    {
        Emulator emu; DspiStub stub;
        EmulatorConfig cfg;
        cfg.type = MachineType::ZXN_ISSUE2;
        cfg.rewind_buffer_frames = 0;
        cfg.experimental_core_30303 = true;
        const bool ok = emu.init(cfg);
        int t = -1;
        if (ok) {
            emu.nextreg().write(0x83, static_cast<uint8_t>(emu.nextreg().cached(0x83) | 0x08));
            emu.spi().attach_device(2, &stub);
            emu.port().out(0x00E7, 0xFB);
            g23_set_speed(emu, 3);
            const uint8_t src[] = {0xA1, 0xB2, 0xC3};
            for (int i = 0; i < 3; ++i) emu.mmu().write(static_cast<uint16_t>(0x8000 + i), src[i]);
            for (int c : kZddwTransp) emu.dma().write(static_cast<uint8_t>(c), false);
            dws_program([&](uint8_t v) { emu.dma().write(v, false); }, false, 0x8000, true, 0x00EB, 3, -1, -1);
            t = emu.execute_single_instruction();
        }
        check("DSPI-23", "28 MHz, zxnDDMA loop, memory -> DMA 0xEB, 3 bytes, master idle: the slave receives A1 A1 B2 B2 C3 C3 "
              "and the burst is 89 clocks, as DSPI-03",
              ok && t == 89 && stub.log == std::vector<uint8_t>({0xA1, 0xA1, 0xB2, 0xB2, 0xC3, 0xC3}),
              fmt("t=%d (want 89) log size=%zu", t, stub.log.size()));
    }
    // DSPI-24 / DSPI-25: the begin stamp ages through batched windows like through real slots. 64 bytes memory ->
    // 0xEB in burst mode (prescaler 3) while the CPU sits in a HALT (DSPI-24) or in a register poll loop (DSPI-25):
    // the master clock at every exchange is identical with the batch on and off.
    {
        struct TStub : SpiDevice {
            const Emulator* e = nullptr;
            std::vector<uint64_t> at;
            uint8_t exchange(uint8_t) override { at.push_back(e->clock().get()); return 0; }
        };
        auto run = [](const std::vector<uint8_t>& code, bool batch, std::vector<uint64_t>& at, uint64_t& batched, bool poll) -> bool {
            Emulator emu; TStub stub;
            stub.e = &emu;
            if (!dws_build(emu, MachineType::ZXN_ISSUE2)) return false;
            emu.set_cycle_batching_for_test(batch, batch, batch);
            emu.nextreg().write(0x83, static_cast<uint8_t>(emu.nextreg().cached(0x83) | 0x08));
            emu.spi().attach_device(2, &stub);
            emu.port().out(0x00E7, 0xFB);
            g23_set_speed(emu, 3);
            for (size_t i = 0; i < code.size(); ++i) emu.mmu().write(static_cast<uint16_t>(0x8000 + i), code[i]);
            Z80Registers r = emu.cpu().get_registers();
            r.PC = 0x8000; r.SP = 0xBFF0; r.IFF1 = r.IFF2 = 0;
            emu.cpu().set_registers(r);
            dws_program([&](uint8_t v) { emu.dma().write(v, false); }, false, 0x9000, true, 0x00EB, 64, -1, 0x21, 0x03, 0xCD);
            emu.run_frame();
            at = stub.at;
            batched = poll ? emu.poll_passes_batched_for_test() : emu.halt_repeats_batched_for_test();
            return true;
        };
        // DI; HALT   and   DI; LD BC,243B; LD A,1F; OUT (C),A; INC B; L: IN A,(C); CP 0; JR NZ,L; JP L
        const std::vector<uint8_t> halt = {0xF3, 0x76};
        const std::vector<uint8_t> pollc = {0xF3, 0x01, 0x3B, 0x24, 0x3E, 0x1F, 0xED, 0x79, 0x04, 0xED, 0x78, 0xFE, 0x00, 0x20, 0xFA,
                                            0xC3, 0x09, 0x80};
        std::vector<uint64_t> a_on, a_off, p_on, p_off;
        uint64_t b_on = 0, b_off = 0, q_on = 0, q_off = 0;
        const bool ok = run(halt, true, a_on, b_on, false) && run(halt, false, a_off, b_off, false)
                     && run(pollc, true, p_on, q_on, true) && run(pollc, false, p_off, q_off, true);
        check("DSPI-24", "burst DMA 64 bytes -> 0xEB during a HALT: the master clock at each of the 128 exchanges is the same with "
              "the HALT batch on (which absorbed repeats) and off",
              ok && a_on.size() == 128 && a_on == a_off && b_on > 0 && b_off == 0,
              fmt("n=%zu equal=%d batched on=%llu off=%llu", a_on.size(), static_cast<int>(a_on == a_off),
                  static_cast<unsigned long long>(b_on), static_cast<unsigned long long>(b_off)));
        check("DSPI-25", "the same burst during a raster-register poll loop: the exchange timeline is the same with the poll batch "
              "on (which absorbed passes) and off",
              ok && p_on.size() == 128 && p_on == p_off && q_on > 0 && q_off == 0,
              fmt("n=%zu equal=%d batched on=%llu off=%llu", p_on.size(), static_cast<int>(p_on == p_off),
                  static_cast<unsigned long long>(q_on), static_cast<unsigned long long>(q_off)));
    }
    // DSPI-26: the stops of a DMA WRITE cycle are not SPI time either: after the 48K DMA 0xEB x 4 -> 0x4000 burst of
    // DSPI-21 (contended write cycles) the last write waited for state_last_d, so the master is idle (17) at the
    // slot's end. Counting a write's stops as edges leaves the stamp in the future (-1) and the next burst would wait
    // for an exchange that is not running.
    {
        Emulator emu; DspiStub stub;
        const bool ok = dspi_build(emu, stub, MachineType::ZX48K, -1);
        int since = -99, cont = 0;
        if (ok) {
            dws_seek(emu, 0);
            dws_program([&](uint8_t v) { emu.dma().write(v, false); }, true, 0x00EB, false, 0x4000, 4, -1, -1);
            emu.execute_single_instruction();
            since = emu.spi().since_begin();
            cont = static_cast<int>(emu.dma().last_burst_contention_tstates());
        }
        check("DSPI-26", "48K 3.5 MHz, DMA 0xEB x 4 to 0x4000 (contended write cycles): the master is idle (stamp 17) after the "
              "burst, not a begin in the future",
              ok && cont > 0 && since == SpiMaster::kIdle, fmt("since=%d cont=%d (want 17, >0)", since, cont));
    }
    // DSPI-27: a DMA WRITE can start inside a busy window in the zxnDDMA fill mode, which has no read cycle before it. A
    // CPU exchange 15 edges before the slot puts state_last at edge 1; the 3-clock write starts at 0, is still held
    // when state_last_d drops, so the held strobe runs a second exchange at 17: the byte is sent twice, the cycle ends at 18.
    {
        Emulator emu; DspiStub stub;
        EmulatorConfig cfg;
        cfg.type = MachineType::ZXN_ISSUE2;
        cfg.rewind_buffer_frames = 0;
        cfg.experimental_core_30303 = true;
        const bool ok = emu.init(cfg);
        int t = -1;
        if (ok) {
            emu.nextreg().write(0x83, static_cast<uint8_t>(emu.nextreg().cached(0x83) | 0x08));
            emu.spi().attach_device(2, &stub);
            emu.port().out(0x00E7, 0xFB);
            g23_set_speed(emu, 3);
            emu.spi().write_data(0x12, -15);
            for (int c : kZddwTransp) emu.dma().write(static_cast<uint8_t>(c), false);
            for (int c : {0x7D, 0x00, 0x80, 0x01, 0x00, 0x14, 0x28, 0xAD, 0xEB, 0x00, 0xF7, 0x5C, 0xDF, 0x08, 0xCF, 0x87})
                emu.dma().write(static_cast<uint8_t>(c), false);
            t = emu.execute_single_instruction();
        }
        check("DSPI-27", "28 MHz, zxnDDMA fill 0x5C to 0xEB, one byte, 15 edges after a CPU exchange: the byte is sent twice "
              "(log 12 5C 5C) and the cycle takes 18 clocks",
              ok && t == 18 && stub.log == std::vector<uint8_t>({0x12, 0x5C, 0x5C}),
              fmt("t=%d log size=%zu (want 18, 3)", t, stub.log.size()));
    }
    // DSPI-14: contention is not SPI time. 48K 3.5 MHz at the ULA origin, DMA 0x40EB (contended page) -> 0x8000: the
    // clocks net of the contention stops are the same 136; with port 0x00EB there is no contention.
    {
        auto run = [](uint16_t port, int& cont) -> int {
            Emulator emu; DspiStub stub;
            if (!dspi_build(emu, stub, MachineType::ZX48K, -1)) return -1;
            dws_seek(emu, 0);
            dws_program([&](uint8_t v) { emu.dma().write(v, false); }, true, port, false, 0x8000, 4, -1, -1);
            const int t = emu.execute_single_instruction();
            cont = static_cast<int>(emu.dma().last_burst_contention_tstates());
            return t;
        };
        int c1 = 0, c0 = 0;
        const int t1 = run(0x40EB, c1), t0 = run(0x00EB, c0);
        check("DSPI-14", "48K 3.5 MHz, DMA 0xEB x 4: with port 0x40EB the contention stops are reported as contention (> 0) and "
              "the clocks net of them are 136, as with port 0x00EB (no contention)",
              t1 > 0 && c1 > 0 && t1 - c1 == 136 && t0 == 136 && c0 == 0,
              fmt("0x40EB t=%d cont=%d; 0x00EB t=%d cont=%d (want net 136, 136/0)", t1, c1, t0, c0));
    }
}

}  // namespace

// ══════════════════════════════════════════════════════════════════════

int main() {
    std::printf("DMA Subsystem Compliance Tests (Phase 2 rewrite)\n");
    std::printf("================================================\n\n");

    group1_port_decode();          std::printf("  G1  Port Decode          done\n");
    group2_r0();                   std::printf("  G2  R0                   done\n");
    group3_r1();                   std::printf("  G3  R1                   done\n");
    group4_r2();                   std::printf("  G4  R2                   done\n");
    group5_r3();                   std::printf("  G5  R3                   done\n");
    group6_r4();                   std::printf("  G6  R4                   done\n");
    group7_r5();                   std::printf("  G7  R5                   done\n");
    group8_r6_commands();          std::printf("  G8  R6                   done\n");
    group9_mem_to_mem();           std::printf("  G9  Mem-to-Mem           done\n");
    group10_mem_to_io();           std::printf("  G10 Mem-to-IO            done\n");
    group11_addr_modes();          std::printf("  G11 Addr Modes           done\n");
    group12_transfer_modes();      std::printf("  G12 Xfer Modes           done\n");
    group13_prescaler_timing();    std::printf("  G13 Prescaler/Timing     done\n");
    group14_counter();             std::printf("  G14 Counter              done\n");
    group15_bus_arbitration();     std::printf("  G15 Bus Arb              done\n");
    group16_autorestart_continue();std::printf("  G16 Auto-restart/Cont    done\n");
    group17_status();              std::printf("  G17 Status/Readback      done\n");
    group18_read_fields();         std::printf("  G18 Read Fields          done\n");
    group19_reset();               std::printf("  G19 Reset                done\n");
    group20_dma_delay();           std::printf("  G20 DMA Delay            done\n");
    group21_timing_bytes();        std::printf("  G21 Timing Bytes         done\n");
    group22_edge();                std::printf("  G22 Edge Cases           done\n");
    group23_sram_read_wait28();    std::printf("  G23 SW28 DMA Wait        done\n");
    group24_gh230_write_io_lifetime();
                                   std::printf("  G24 GH230 write_io life  done\n");
    group25_gh283_rzx();           std::printf("  G25 GH283 DMA RZX        done\n");
    group26_zxnddma();             std::printf("  G26 zxnDDMA GH630        done\n");
    group_ks3_4mb();               std::printf("  KS3M 4 MB GH654          done\n");
    group27_dma_bus_contention();  std::printf("  G27 DMA Bus Contention   done\n");
    group28_dma_port_read_sample();std::printf("  G28 DMA Port-Read Sample done\n");
    group29_ddma_wait_sources();   std::printf("  G29 zxnDDMA wait sources done\n");
    group30_spi_wait();            std::printf("  G30 SPI wait (GH635)     done\n");

    std::printf("\n================================================\n");
    std::printf("Total: %4d  Passed: %4d  Failed: %4d  Skipped: %4zu\n",
                g_total + (int)g_skipped.size(), g_pass, g_fail, g_skipped.size());

    std::printf("\nPer-group breakdown:\n");
    std::string last;
    int gp = 0, gf = 0;
    for (const auto& r : g_results) {
        if (r.group != last) {
            if (!last.empty())
                std::printf("  %-24s %d/%d\n", last.c_str(), gp, gp + gf);
            last = r.group;
            gp = gf = 0;
        }
        if (r.passed) ++gp; else ++gf;
    }
    if (!last.empty())
        std::printf("  %-24s %d/%d\n", last.c_str(), gp, gp + gf);

    if (!g_skipped.empty()) {
        std::printf("\nSkipped plan rows (%zu, unrealisable with current C++ API):\n",
                    g_skipped.size());
        for (const auto& s : g_skipped) {
            std::printf("  %-8s %s\n", s.id.c_str(), s.reason.c_str());
        }
    }

    return g_fail > 0 ? 1 : 0;
}
