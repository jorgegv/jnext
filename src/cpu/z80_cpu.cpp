// z80_cpu.cpp — Z80Cpu wrapper backed by FUSE Z80 core.
// 
// Design notes
// ────────────
// z80_cpu.h is left unchanged (no FUSE types may appear there).  The FUSE Z80
// core uses a global `processor z80` struct and global `tstates` counter.
// We provide the memory/IO callback functions that the FUSE opcode files call
// via macros defined in fuse_z80_shim.h.
// 
// The FUSE core is single-instance (global state), so the globals are a CACHE
// OF THE BOUND Z80Cpu: each Z80Cpu keeps its own copy of them (Z80CoreRuntime)
// and a change of machine swaps it (Z80Cpu::bind_()). The opcode files and
// the hot paths below keep reading the globals directly.
// 
// Z80N opcode interception
// ────────────────────────
// FUSE's Z80 core treats undefined ED-prefixed opcodes as NOPs.  Before calling
// fuse_z80_execute_one() we peek at the opcode at PC.  If it is 0xED followed
// by a Z80N-specific byte we dispatch to execute_z80n() and advance PC ourselves.

#include "z80_cpu.h"
#include "z80n_ext.h"
#include "core/log.h"
#include "core/saveable.h"
#include "save/state_desc.h"
#include "save/state_desc_bin.h"
#include "memory/contention.h"
#include "memory/mmu.h"

#include <cstdint>
#include <cstdio>
#include <cstdlib>

// ── FUSE Z80 core (C linkage) ───────────────────────────────────────────

extern "C" {
#include "fuse_z80_shim.h"
}

// G53 (2026-05-01) — the legacy FUSE contention tables (memory_map_read,
// memory_map_write, ula_contention, ula_contention_no_mreq) and their
// builders/setters are retired. The FUSE opcode TU is now built with
// CORETEST defined (src/cpu/CMakeLists.txt) so contend_read /
// contend_read_no_mreq / contend_write_no_mreq are extern function
// calls implemented below — they go through ContentionModel::contention_tick()
// instead of indexing zero-filled tables. No code in the codebase reads
// the tables; the FUSE shim's extern declarations were removed in lockstep.

// ── Memory/IO callback state ────────────────────────────────────────────

// The FUSE opcode files call readbyte/writebyte/readport/writeport which
// are macros that expand to fuse_z80_readbyte() etc.  These C functions
// dispatch through the active Z80Cpu instance's MemoryInterface/IoInterface.
static MemoryInterface* s_mem = nullptr;
static IoInterface*     s_io  = nullptr;

// The M1 bytes of the instruction being executed, fetched ONCE each (GH #339):
// the opcode byte and the inner bytes of a prefix chain, each under the
// overlay ITS OWN M1 selects. The DivMMC automap is decided per M1
// (divmmc.vhd:127-131 loads the hold on every M1, :139-143 releases it to
// `held` between two), so the bytes of one instruction can come from different
// memories; the FUSE core re-reads them through fuse_z80_readbyte_raw() and
// must get these, not whatever the overlay is by then. The bytes that are not
// an M1 (operands, the d and op of DD CB d op) are plain data reads.
// 1 opcode + up to 64 DD/FD + 1 CB/ED/opcode + 1 ED inner.
static uint16_t s_fetch_base = 0;
static uint8_t  s_fetch_n    = 0;
static uint8_t  s_fetch_buf[68];
// The 28 MHz read wait of each M1 in s_fetch_buf, decided when that byte was
// read (see record_m1_wait28()); valid for [0, s_fetch_n).
static uint8_t  s_fetch_wait[68];

// There is no per-instruction contention callback, and that is deliberate:
// the contention path runs entirely through ContentionModel::contention_tick()
// via the FUSE read/write overrides below (Phase-2 wiring + G141), which apply
// it per BUS CYCLE rather than per instruction.
//
// Two dead remnants of the older design have been removed in turn. Task 27 C10
// dropped the `s_contention_cb` static — a pointer to the `Z80Cpu::on_contention`
// std::function, stored on every execute() and read nowhere. The
// `on_contention` member itself followed: Emulator::init() only ever assigned
// it nullptr and nothing called it.

// ── Phase-2 contention runtime (2026-04-26) + G141 (2026-05-01) ────────
// Per-cycle VHDL-faithful contention via ContentionModel::contention_tick().
// Set by Emulator::init() through z80_set_contention_runtime(); when null,
// no contention is applied (FUSE Z80 test harness path — preserves the
// 1356/1356 compliance score).
//
// G141: the FUSE in-opcode contend_read[_no_mreq]/_write_no_mreq macros
// (z80_macros.h:107-130) are also routed here via the CORETEST function-
// override path (-DCORETEST in src/cpu/CMakeLists.txt). All four sites —
// the four C callbacks below and the three CORETEST overrides — share the
// same `s_contention` gate, so on the FUSE-Z80 standalone path they all
// stay inert.
static ContentionModel* s_contention      = nullptr;
// Core 3.03.03 turbo timings (NR 0x07 bit 2 at 28 MHz; interim spec, GH #639):
// read by the FUSE opcode bodies (`contend_*_no_mreq_nt`) and z80n_ext.cpp.
// Sampled once per slot at the top of execute(); stays 0 on the FUSE-Z80
// standalone path (null s_contention).
extern "C" { int jnext_z80_turbo = 0; }
static Mmu*             s_contention_mmu  = nullptr;
// 48K c_min_hactive(128) - 12 — the COMBINATIONAL compare value, one tick
// before hc_ula actually reaches 0. Deliberate; see to_ula_counters() and
// GH #183 for why the low bit is a don't-care on this path.
static int              s_ula_hc_origin    = 116;
static int              s_ula_vc_origin    = 64;    // 48K c_min_vactive
static int              s_tstates_per_line = 224;
static int              s_tstates_per_frame = 224 * 312;

// ── C-DIV (Task 27) — geometry-derived invariants + line memo ──────────
// s_tstates_per_line / s_tstates_per_frame change ONLY via
// z80_set_contention_runtime() / z80_set_frame_geometry(); the quotients
// below were previously recomputed with runtime divisions on EVERY bus
// cycle (to_ula_counters + derive_hc_vc — measured 8.2% of the
// boot-nextzxos frame as pure overhead, doc/design/TASK27-PROFILE-REPORT.md
// §3). They are now updated once, at geometry-set time, by
// update_frame_geometry_derived(). Defaults match the 224×312 defaults
// above (FUSE Z80 standalone harness path, which never sets geometry).
static int      s_line_ticks   = 224 * 2;   // hc_max + 1 (= per_line * 2)
static int      s_frame_lines  = 312;       // vc_max + 1 (= per_frame / per_line)
// Line memo for derive_hc_vc(): frame-relative T-state at the start of
// the memoised line, and that line's index. Pure accelerator within ONE
// raster geometry: every path falls back to the exact division, so a stale memo
// only costs time (rewind/replay safe). It is NOT valid across two grids: it is
// safe because the geometry setters reset it and each Z80Cpu keeps its own copy
// (swapped in bind_slow_()), so a CPU never sees another machine's base.
static uint32_t s_line_base_ts = 0;      // master cycles (GH #305)
static uint32_t s_line_index   = 0;
// Master cycles per unit of the FUSE tstates counter (8 at 3.5 MHz ... 1 at
// 28 MHz). Published by Emulator::rebase_fuse_tstates_(), which defines the
// counter's unit; the FUSE opcode harness keeps the default.
static int      s_tstate_divisor = 8;
// GH #634: running total of the contention stretch added to `tstates` (monotonic, never reset, u32 wrap is
// harmless: only differences are read). Swapped in bind_slow_(), one per Z80Cpu.
static uint32_t s_contention_total = 0;

static void update_frame_geometry_derived() {
    s_line_ticks   = s_tstates_per_line * 2;
    s_frame_lines  = s_tstates_per_frame / s_tstates_per_line;
    s_line_base_ts = 0;
    s_line_index   = 0;
}

// One Z80Cpu's copy of every cross-instruction global above and of the FUSE
// core's own (`z80`, `tstates`, `event_next_event`). Defaults are the
// file-scope defaults, which is what a fresh machine starts from. s_mem/s_io
// are not here: they derive from the CPU (bind_slow_()). Not swapped, because
// each is valid only inside one execute(), which never runs another machine:
// s_fetch_* and s_io_* below, and the stackless-RETN latch inside the FUSE
// core, which execute() re-configures before every instruction.
struct Z80CoreRuntime {
    processor        z80{};
    libspectrum_dword tstates = 0;
    libspectrum_dword event_next_event = 0;
    ContentionModel* contention     = nullptr;
    Mmu*             contention_mmu = nullptr;
    int      ula_hc_origin    = 116;
    int      ula_vc_origin    = 64;
    int      tstates_per_line = 224;
    int      tstates_per_frame = 224 * 312;
    int      line_ticks  = 224 * 2;
    int      frame_lines = 312;
    uint32_t line_base_ts = 0;
    uint32_t line_index   = 0;
    int      tstate_divisor = 8;
    uint32_t contention_total = 0;
};

namespace {

/// Compute (hc, vc) in the 7 MHz pixel-tick domain from the FUSE
/// frame-relative tstates counter.
///
/// VHDL `i_hc` / `i_vc` are 9-bit counters in the 7 MHz pixel-tick
/// domain. The counter counts CPU T-states at the current speed, so it is
/// first scaled to 28 MHz master cycles (`s_tstate_divisor` each); one pixel
/// tick is 4 master cycles (2 per T-state only at 3.5 MHz, the one speed
/// the contention path runs at). Frame is reset to 0 at frame start in
/// Emulator::run_frame().
struct HcVc { uint16_t hc; uint16_t vc; };

/// Rebase a raw frame-relative (hc, vc) onto the ULA's own display-relative
/// counters — VHDL `i_hc` / `i_vc` (zxula_timing.vhd:426-453), which
/// zxnext.vhd:4444-4445 wires to `hc`/`vc` = `o_hc_ula`/`o_vc_ula` (:6737-6738).
///
///   ula_max_hc <= '1' when hc = ula_min_hactive (= c_min_hactive - 12, :423-424)
///   hc_ula     <= 0    when ula_max_hc = '1'    (:427-436)
///   vc_ula     <= 0    when ula_max_hc = '1' and vc = c_min_vactive (:441-451)
///
/// GH #183 / GH #181 — NOTE THE OFF-BY-ONE, IT IS DELIBERATE HERE.
/// `ula_max_hc` is combinational on `hc`, but both counter resets are
/// REGISTERED (`process (i_CLK_7)`), so `hc_ula == 0` actually coincides
/// with raw `hc == c_min_hactive - 11` — the source announces exactly this
/// at :344 ("EVERYTHING BELOW DELAYED ONE PIXEL FROM FRAME COUNTER"), and
/// `AttributeMux::hc_fetch()` (src/memory/attribute_mux.h:271-293) derives
/// the same `-11` independently. Two further points where this rebase is
/// not a literal transcription: `vc_ula` is reset by the SAME `ula_max_hc`
/// as `hc_ula`, so the VHDL pair behaves as ONE linear counter, whereas
/// the code below rebases hc and vc INDEPENDENTLY (a half-line vc phase
/// difference at raw lines c_min_vactive and c_min_vactive+192).
///
/// None of that is observable on this path, and it is not luck: jnext
/// samples the raster exactly once per T-state (`derive_hc_vc()` emits
/// `hc = ts_in_line * 2` at divisor 8, where contention runs), and every contention consumer of `i_hc` is
/// aligned to the T-state's pixel-tick PAIR {odd p, even p+1} — `wait_s`
/// keys on `hc_adj = i_hc(3:0) + 1` (zxula.vhd:582-583) and the stretch
/// tables hold one value per pair, {3,4}→6, {5,6}→5, … (Task 54,
/// src/memory/contention.cpp kPat48/kPatP3). Shifting the origin by one
/// tick moves the sample from the even member of a pair to the odd member
/// of the SAME pair. Measured over every T-state of a full frame: 48K,
/// 128K and Next timing are byte-identical between this rebase and a
/// VHDL-exact one; +3 relocates 2 T-states per display line (the
/// `hc_adj(3:1)="000"` term puts index pair {15,0} astride the `i_hc(8)`
/// edge) with an identical per-frame total. Pinned by CT-GH183-01..05 in
/// test/contention/contention_test.cpp — so if a future change breaks
/// pair-alignment or samples more than once per T-state, this stops being
/// a don't-care and those rows fail. Do NOT "fix" the origin to -11 in
/// isolation: `VideoTiming::ula_prefetch_origin_hc()` is shared with
/// AttributeMux, which already folds the +1 into its own arithmetic.
///
/// `ContentionModel::contention_tick()`'s window gate is a verbatim
/// transcription of `border_active_v <= i_vc(8) or (i_vc(7) and i_vc(6))`
/// (zxula.vhd:414) — "border when vc >= 192". That test is only meaningful
/// against the ULA counters: a raw frame `vc` runs 0..311 with the display
/// starting at 64, so feeding it raw made the gate contend across the whole
/// TOP BORDER (raw vc 0..63) and stop contending over the BOTTOM 64 display
/// lines (raw vc 192..255). Task 50 — measured against real FUSE on
/// bifrost.tap: 808 T-states of phantom contention per frame.
inline HcVc to_ula_counters(HcVc p) {
    // C-DIV: the two `%` reductions here were divisions by runtime
    // variables on every bus cycle. Both operands are strictly bounded —
    // p.hc ∈ [0, s_line_ticks) (derive_hc_vc emits ts_in_line*2 at divisor 8, the only speed contention runs at) and
    // s_ula_hc_origin ∈ [0, s_line_ticks) (VideoTiming's
    // ula_prefetch_origin_hc, a physical raster position); likewise
    // p.vc / s_ula_vc_origin against s_frame_lines — so the difference
    // lies in (-mod, mod) and a single conditional add is exactly the
    // old `x % mod; if (x < 0) x += mod;` sequence.
    int h = static_cast<int>(p.hc) - s_ula_hc_origin;
    if (h < 0) h += s_line_ticks;
    int v = static_cast<int>(p.vc) - s_ula_vc_origin;
    if (v < 0) v += s_frame_lines;
    return {static_cast<uint16_t>(h), static_cast<uint16_t>(v)};
}

inline HcVc derive_hc_vc(uint32_t tstates) {
    // GH #305 — the beam runs on the 28 MHz master clock whatever the CPU
    // speed (zxula_timing.vhd:318-341, i_CLK_7), but `tstates` counts CPU
    // T-states at the CURRENT speed (Emulator::rebase_fuse_tstates_()).
    // Scale it back to master cycles (8 per T-state at 3.5 MHz, 1 at 28 MHz)
    // and do all geometry in that unit; at divisor 8 the result is identical
    // to the old T-state arithmetic (hc = 2 * ts_in_line, vc = ts / line).
    //
    // C-DIV: the frame reduction is a conditional subtract
    // (Emulator::run_frame() rebases tstates every frame) and the line
    // division is memoised — consecutive bus cycles land on the same or the
    // next scanline. Any other delta (frame wrap, rewind replay, geometry
    // change) falls back to the exact division, so the memo can never alter
    // a result. The memo is in master cycles, so a speed change keeps it valid.
    uint32_t ft = tstates * static_cast<uint32_t>(s_tstate_divisor);
    const uint32_t frame = static_cast<uint32_t>(s_tstates_per_frame) * 8u;
    while (ft >= frame) ft -= frame;
    const uint32_t line_len = static_cast<uint32_t>(s_tstates_per_line) * 8u;
    uint32_t in_line = ft - s_line_base_ts;   // unsigned: ft < base wraps huge
    if (in_line >= line_len) {
        if (in_line < 2 * line_len) {         // next line (common case)
            s_line_base_ts += line_len;
            s_line_index   += 1;
        } else {                              // exact fallback
            s_line_index   = ft / line_len;
            s_line_base_ts = s_line_index * line_len;
        }
        in_line = ft - s_line_base_ts;
    }
    // 1 pixel tick (7 MHz) = 4 master cycles
    return {static_cast<uint16_t>(in_line >> 2),
            static_cast<uint16_t>(s_line_index)};
}

/// The T-state counter value whose raster position decides the +3 CPU wait of
/// an access that starts at T1 = `tstates` (GH #636). zxula.vhd:600 makes
/// o_cpu_wait_n combinational on i_hc, and the T80 samples WAIT_n at the edge
/// that ends T2 (t80n.vhd:1741): hc has not yet stepped past T2's own
/// position there, so the stretch is the one at the raster position of
/// T2 = `tstates + 1` (measured on a Next, demo/p3_wait_phase: D = 0). The
/// 48K/128K clock stop is decided in T1, so those use `tstates`.
inline uint32_t mreq_wait_ts() {
    return s_contention->machine_timing() == MachineTimingMode::TimingPlus3 ? tstates + 1 : tstates;
}

/// VHDL `mem_active_page` — the MMU<i> register value for the 8K slot
/// the CPU bus is currently addressing. Per zxnext.vhd:2949-2956,
///   mem_active_page <= MMU0 when cpu_a(15:13) = "000" else
///                      MMU1 when cpu_a(15:13) = "001" else
///                      ... ;
/// i.e. the SRAM page resolution uses the LIVE MMU<i> register value
/// (= NR 0x50..0x57 visible value, mirrored into Mmu::nr_mmu_[]). For
/// slots in legacy-ROM auto-paging (NR $50/$51 = 0xFF sentinel) the
/// register holds 0xFF, NOT the sram_rom-derived physical ROM page —
/// this is what the contention gate at zxnext.vhd:4489
///   mem_contend = '0' when mem_active_page(7:4) /= "0000"
/// keys on, so a legacy-ROM slot 0/1 access never contends regardless
/// of which physical ROM page is selected.
///
/// Verify6-memory class-(a) fix: previously this used
/// `Mmu::get_effective_page` which falls through to `slots_[slot]` (the
/// physical SRAM page) when nr_mmu_[slot]==0xFF. For 128K with
/// sram_rom=1 (slot 0 → physical ROM page 2) or +3 with sram_rom>=2
/// (slot 0/1 → pages 4..7), the resulting low nibble carried bit-1
/// (128K) or bit-3 (+3) set, causing the contention model to falsely
/// fire on slot-0/1 ROM accesses. VHDL keys mem_active_page on MMU<i>,
/// so the 0xFF sentinel suppresses contention as expected.
inline uint8_t mem_active_page_for(uint16_t address) {
    if (!s_contention_mmu) return 0xFF;
    int slot = address >> 13;
    return s_contention_mmu->get_page(slot);
}

/// GH #92 — 28 MHz SRAM read wait state (zxnext.vhd:3171-3181).
///
///   process (i_CLK_28) ... if (sram_req_t = '1' or cpu_bank5_sched = '1')
///      and cpu_rd_n = '0' and cpu_speed = "11" then sram_wait_n <= '0';
///
/// At cpu_speed="11" (28 MHz) EVERY memory READ machine cycle whose target
/// asserts sram_req (external SRAM: RAM, ROM-in-SRAM, DivMMC, AltROM, MF,
/// Layer2-mapped, config-mode) or cpu_bank5_sched (bank-5 shared-port BRAM)
/// stretches by exactly one 28 MHz cycle = +1 T-state: sram_req_t /
/// cpu_bank5_sched pulse on the leading edge of the cycle (:3167/:6592),
/// sram_wait_n goes low for the following clock, and the T80 samples WAIT
/// in T2 → one wait state. Applies to opcode/prefix M1 fetches, operand
/// reads and data reads alike (the M1-only restriction at :3174 is
/// commented OUT in the shipped core). Writes (cpu_rd_n='1'), refresh
/// (cpu_rfsh_n gate in sram_memcycle, :3144), I/O and the FUSE no-MREQ
/// internal cycles never wait. Per-target qualification (bank-7 BRAM and
/// inactive pages do not wait; Multiface, DivMMC and Layer 2 mapping are
/// resolved in the arbiter's order; a boot-ROM read waits as the access
/// beneath it, GH #391) lives in Mmu::sram_read_wait28().
///
/// cpu_speed() is ContentionModel's committed NR 0x07 value — the same
/// bus-idle-latched `cpu_speed` signal the VHDL expression reads
/// (zxnext.vhd:5816-5820). Null s_contention (FUSE Z80 standalone
/// harness) or null s_contention_mmu keeps this inert. The speed test is
/// ContentionModel::sram_wait28_armed(), which also turns the wait off under
/// --experimental-core-30303 (GH #631).
inline void sram_wait28_read_tick(libspectrum_word address, bool fetch = false) {
    if (s_contention && s_contention->sram_wait28_armed() && s_contention_mmu) {
        tstates += s_contention_mmu->sram_read_wait28(address, fetch);
    }
}

/// The wait of the M1 just read into s_fetch_buf[idx] at `address`, decided NOW:
/// E23-07 reads every M1 byte of a prefix chain up front, each under the
/// DivMMC/Multiface state its own automap decode left, but FUSE charges the
/// cycles later (contend_read(PC,4)), when the live overlay is the chain's LAST
/// M1's. The wait of an M1 is the overlay's of its own read (divmmc.vhd:124-148,
/// zxnext.vhd:3084-3099), so it is recorded here and contend_read consumes it.
inline void record_m1_wait28(uint8_t idx, libspectrum_word address) {
    s_fetch_wait[idx] = (s_contention && s_contention->sram_wait28_armed() && s_contention_mmu)
        ? s_contention_mmu->sram_read_wait28(address, true) : 0;
}

} // anonymous namespace

extern "C" {

// Raw memory read — no timing, no contention.  Used for opcode fetches
// where contend_read() already handled the timing.
libspectrum_byte fuse_z80_readbyte_raw(libspectrum_word address) {
    const uint16_t off = static_cast<uint16_t>(address - s_fetch_base);
    if (off < s_fetch_n) return s_fetch_buf[off];
    return s_mem->read_fetch(address);
}

// A byte that is not an M1: the d and op of DD CB d op. The overlay after the
// fetch, like any operand. No timing, as the raw fetch above.
libspectrum_byte fuse_z80_readbyte_raw_data(libspectrum_word address) {
    return s_mem->read(address);
}

// Data memory read — adds contention + 3 T-states, matching original FUSE
// readbyte() from memory_pages.c.  Used for instruction data operands.
libspectrum_byte fuse_z80_readbyte(libspectrum_word address) {
    // C3 (Task 27): contention_possible() is the i_contention_en gate
    // (zxnext.vhd:4481) hoisted ABOVE the raster math — when contention
    // cannot fire (NR 0x08 bit 6 set, NR 0x07 speed != 3.5 MHz, or
    // Pentagon timing) the derive_hc_vc/to_ula_counters/get_page work
    // below is dead. The gate stays LIVE (evaluated per access): all
    // three inputs are runtime-switchable. Same pattern at all seven
    // bus-cycle sites in this file.
    if (s_contention && s_contention->contention_possible()) {
        // VHDL `cpu_mreq_n='0', cpu_iorq_n='1', cpu_rd_n='0'` — memory read.
        s_contention->set_mem_active_page(mem_active_page_for(address));
        auto pos = to_ula_counters(derive_hc_vc(mreq_wait_ts()));
        const uint8_t st = s_contention->contention_tick(
            /*mreq_n*/false, /*iorq_n*/true,
            /*rd_n*/false,  /*wr_n*/true,
            address, pos.hc, pos.vc);
        tstates += st;
        s_contention_total += st;
    }
    // GH #92 — 28 MHz SRAM read wait (zxnext.vhd:3171-3181); +1 T-state
    // per data-read machine cycle at cpu_speed="11". Mutually exclusive
    // with the contention branch above (contention needs cpu_speed==0).
    sram_wait28_read_tick(address);
    tstates += 3;
    return s_mem->read(address);
}

// Data memory write — adds contention + 3 T-states, matching original FUSE
// writebyte() from memory_pages.c.
void fuse_z80_writebyte(libspectrum_word address, libspectrum_byte b) {
    if (s_contention && s_contention->contention_possible()) {   // C3 gate hoist
        // VHDL `cpu_mreq_n='0', cpu_iorq_n='1', cpu_wr_n='0'` — memory write.
        s_contention->set_mem_active_page(mem_active_page_for(address));
        auto pos = to_ula_counters(derive_hc_vc(mreq_wait_ts()));
        const uint8_t st = s_contention->contention_tick(
            /*mreq_n*/false, /*iorq_n*/true,
            /*rd_n*/true,   /*wr_n*/false,
            address, pos.hc, pos.vc);
        tstates += st;
        s_contention_total += st;
    }
    tstates += 3;
    // G12 (Nirvana-class attribute mux) — tag this write with the beam
    // position at the instant the byte actually lands on the bus: AFTER the
    // contention stretch and AFTER this write's own 3 T-states, both of which
    // elapse first. Re-derive from the now-final `tstates` rather than reusing
    // `pos` above.
    //
    // NOTE: this deliberately uses the RAW frame (hc, vc) from derive_hc_vc()
    // (a master-clock position, independent of the CPU speed — GH #305),
    // NOT the ULA display-relative counters the contention gate takes. The two
    // consumers want different coordinate systems: the contention gate is a
    // transcription of VHDL logic written against i_hc/i_vc (Task 50), while
    // the mux tags writes in the same raw-frame space the renderer's per-line
    // change-logs use (Mmu converts vc → framebuffer row via vblank_top).
    // Passing ULA counters here would silently shift every attribute write by
    // 64 scanlines.
    //
    // Only wired when a production Mmu is attached — s_contention_mmu is null
    // in the FUSE Z80 opcode-test harness, which has no video timing to tag
    // against.
    // (TASK27A §9 / C-DIV: the former attr_mux_set_current_hc(wpos.hc)
    // call here was redundant with attr_mux_set_write_pos().)
    //
    // The position is valid for THIS write only, so it is ended as soon as the
    // write returns. It used to be cleared only by the next write that reached
    // the attribute plane, so a CPU write anywhere else left it standing, and
    // the next DMA / loader / debugger write to an attribute was tagged with
    // this write's line and column instead of its own (GH #278 WP4d,
    // mmu_integration_test G12-TAG-01..03).
    if (s_contention_mmu) {
        const auto wpos = derive_hc_vc(tstates);
        s_contention_mmu->attr_mux_set_write_pos(wpos.vc, wpos.hc);
        s_mem->write(address, b);
        s_contention_mmu->attr_mux_end_write();
    } else {
        s_mem->write(address, b);
    }
}

// Expose tstates for contention callback to add delays
libspectrum_dword* fuse_z80_tstates_ptr(void) { return &tstates; }

// GH #265 follow-up (verifier finding 2) — the I/O machine cycle, clock by
// clock. The ULA can stretch each of its four clocks (T1, the automatic
// wait, T2, T3 in T80 order — t80n.vhd:1781-1782 hold TState for the wait);
// which clocks may stretch depends on whether the port's PAGE is contended
// and whether the PORT is (ContentionModel::io_clock_tick(), from
// zxula.vhd:587-595). Each stretch is charged at the start of its clock and
// recorded, so Z80Cpu::io_clock_into_instruction() can place a latch edge
// inside the cycle after all the stretches that precede it.
static uint32_t s_io_start_ts = 0;        // FUSE tstates when the I/O cycle began
static uint8_t  s_io_stretch[4] = {};     // stretch charged at each clock
static uint32_t s_io_start_contention = 0;  // GH #635: s_contention_total when the I/O cycle began

namespace {
inline void io_cycle_begin(libspectrum_word port) {
    s_io_start_ts = tstates;
    s_io_start_contention = s_contention_total;
    s_io_stretch[0] = s_io_stretch[1] = s_io_stretch[2] = s_io_stretch[3] = 0;
    if (s_contention && s_contention->contention_possible())     // C3 gate hoist
        s_contention->set_mem_active_page(mem_active_page_for(port));
}

inline void io_clock_stretch(unsigned k, libspectrum_word port) {
    if (s_contention && s_contention->contention_possible()) {   // C3 gate hoist
        auto pos = to_ula_counters(derive_hc_vc(tstates));
        const uint8_t st = s_contention->io_clock_tick(k, port, pos.hc, pos.vc);
        s_io_stretch[k] = st;
        tstates += st;
        s_contention_total += st;
    }
}
} // namespace

libspectrum_byte fuse_z80_readport(libspectrum_word port) {
    // The port is read after every stretch of the cycle, in its last clock:
    // the T80 latches the data bus only on the falling edge of T3
    // (t80na.vhd:214-222). Reading earlier sampled a time-dependent value
    // (floating bus, NR 0x1E/0x1F, the tape EAR bit) too early (GH #265).
    // This is also FUSE's order (readport: contend early + late, then read).
    io_cycle_begin(port);
    io_clock_stretch(0, port); tstates++;
    io_clock_stretch(1, port); tstates++;
    io_clock_stretch(2, port); tstates++;
    io_clock_stretch(3, port);
    libspectrum_byte val = s_io->in(port);
    tstates++;
    return val;
}

// Core 3.03.03 NEXTREG A,n: the opcode is not an I/O-bus access, but the
// time-sampled NextReg read handlers (NR 0x1E/0x1F, 0x22, ...) take their
// sample point from the CPU's current I/O-cycle origin. Define it as the
// current tstates with no stretch, so it is never the previous IN/OUT's.
void fuse_z80_mark_pseudo_io_cycle(void) {
    s_io_start_ts = tstates;
    s_io_stretch[0] = s_io_stretch[1] = s_io_stretch[2] = s_io_stretch[3] = 0;
}

void fuse_z80_writeport(libspectrum_word port, libspectrum_byte b) {
    // A write strobe acts as soon as IORQ and WR are both low, at the start
    // of the second clock (t80na.vhd:151-154, :334-359) — before that
    // clock's stretch. FUSE's writeport: contend early, write, contend late.
    io_cycle_begin(port);
    io_clock_stretch(0, port); tstates++;
    s_io->out(port, b);
    io_clock_stretch(1, port); tstates++;
    io_clock_stretch(2, port); tstates++;
    io_clock_stretch(3, port); tstates++;
}

// ── G141 (2026-05-01) — FUSE in-opcode contention overrides ────────────
// The FUSE Z80 opcode files use contend_read / contend_read_no_mreq /
// contend_write_no_mreq macros (third_party/fuse-z80/z80_macros.h:109-122)
// for M1 fetch contention and the no-MREQ tail cycles inside multi-cycle
// instructions (LDIR/LDDR/EX(SP)/DJNZ/etc.). Built with -DCORETEST
// (src/cpu/CMakeLists.txt) the macros become extern function calls; we
// implement them here so every in-opcode contention point flows through
// `ContentionModel::contention_tick()` — the same VHDL-faithful gate the
// data path uses. This is the G141 fix: every cycle on a contended page
// during the active raster window now adds the correct stretch instead
// of zero (the legacy ula_contention[]/memory_map_read[] tables and
// their builders/setters were retired in lockstep — G53).
//
// All three functions pass `mreq_n=false` into `contention_tick()`, and the
// two no-MREQ ones do so on 48K/128K only. Rationale (VHDL oracle —
// zxula.vhd:582-600):
//
//   * `wait_s` (line 582-583) gates ON THE WINDOW — `(hc_adj × vc ×
//     contention_en)` — independent of MREQ.
//   * `o_cpu_contend` for 48K/128K (line 595) fires on:
//       (mem_c AND mreq23_n='1') OR (port_c AND iorq_n='0' ...)
//     where `mreq23_n` is the REGISTERED prior-cycle MREQ_n. The path
//     therefore fires on contended-memory cycles whether the CURRENT
//     MREQ is asserted or not — the registered version captures the
//     in-opcode tail. So the no-MREQ macros contend on 48K/128K.
//   * `o_cpu_wait_n` for +3 (line 600) fires on:
//       (mreq_n='0' AND mem_c) AND timing_p3 AND wait_s
//     i.e. only a cycle with MREQ low, combinationally. The T-states the
//     no-MREQ macros stand for (INC (HL)'s internal T, the 5 T tail of
//     JR/DJNZ, IR cycles, LDIR's) have MREQ high, so on +3 they never
//     wait. FUSE agrees: specplus3.c:121 gives +3 no-MREQ cycles
//     `spectrum_contend_delay_none`. GH #636: they used to be stretched
//     here as if MREQ were low (a JR from contended memory took up to 33 T
//     too long).
//
// `contend_read` (M1 and operand reads, MREQ low) contends on every machine.
// The data callbacks above use the same model: the contention gate keys on
// the page being contended AND the raster window being active.
extern "C" void contend_read(libspectrum_word address, libspectrum_dword time) {
    if (s_contention && s_contention->contention_possible()) {   // C3 gate hoist
        s_contention->set_mem_active_page(mem_active_page_for(address));
        auto pos = to_ula_counters(derive_hc_vc(mreq_wait_ts()));
        const uint8_t st = s_contention->contention_tick(
            /*mreq_n*/false, /*iorq_n*/true,
            /*rd_n*/false,   /*wr_n*/true,
            address, pos.hc, pos.vc);
        tstates += st;
        s_contention_total += st;
    }
    // GH #92 — 28 MHz SRAM read wait (zxnext.vhd:3171-3181). contend_read
    // sites are REAL memory-read machine cycles with MREQ+RD asserted:
    // opcode/prefix M1 fetches (contend_read(PC,4)) and the displacement
    // read of a not-taken JR/DJNZ (contend_read(PC,3)) — each stretches by
    // +1 T-state at cpu_speed="11". The no-MREQ macros below do NOT get
    // this: sram_memcycle requires cpu_mreq_n='0' (zxnext.vhd:3144).
    // contend_read(PC, 4) is the M1 opcode fetch (GH #339: the DivMMC view of
    // an M1); contend_read(PC, 3) is an operand read.
    if (time == 4) {
        const uint16_t off = static_cast<uint16_t>(address - s_fetch_base);
        if (off < s_fetch_n) {
            if (s_contention && s_contention->sram_wait28_armed() && s_contention_mmu)
                tstates += s_fetch_wait[off];
        } else {
            sram_wait28_read_tick(address, true);
        }
    } else {
        sram_wait28_read_tick(address, false);
    }
    tstates += time;
}

extern "C" void contend_read_no_mreq(libspectrum_word address, libspectrum_dword time) {
    // +3: MREQ is high in these cycles, so the wait never applies (zxula.vhd:600).
    if (s_contention && s_contention->contention_possible() &&   // C3 gate hoist
        s_contention->machine_timing() != MachineTimingMode::TimingPlus3) {
        s_contention->set_mem_active_page(mem_active_page_for(address));
        auto pos = to_ula_counters(derive_hc_vc(tstates));
        const uint8_t st = s_contention->contention_tick(
            /*mreq_n*/false, /*iorq_n*/true,
            /*rd_n*/true,    /*wr_n*/true,
            address, pos.hc, pos.vc);
        tstates += st;
        s_contention_total += st;
    }
    tstates += time;
}

extern "C" void contend_write_no_mreq(libspectrum_word address, libspectrum_dword time) {
    // +3: MREQ is high in these cycles, so the wait never applies (zxula.vhd:600).
    if (s_contention && s_contention->contention_possible() &&   // C3 gate hoist
        s_contention->machine_timing() != MachineTimingMode::TimingPlus3) {
        s_contention->set_mem_active_page(mem_active_page_for(address));
        auto pos = to_ula_counters(derive_hc_vc(tstates));
        const uint8_t st = s_contention->contention_tick(
            /*mreq_n*/false, /*iorq_n*/true,
            /*rd_n*/true,    /*wr_n*/true,
            address, pos.hc, pos.vc);
        tstates += st;
        s_contention_total += st;
    }
    tstates += time;
}

} // extern "C"

// ── Z80N opcode lookup table ────────────────────────────────────────────

static bool kZ80NOpcodeTable[256] = {};

static bool init_z80n_table() {
    kZ80NOpcodeTable[static_cast<uint8_t>(Z80NOpcode::SWAPNIB)]    = true;
    kZ80NOpcodeTable[static_cast<uint8_t>(Z80NOpcode::MIRROR_A)]   = true;
    kZ80NOpcodeTable[static_cast<uint8_t>(Z80NOpcode::TEST_N)]     = true;
    kZ80NOpcodeTable[static_cast<uint8_t>(Z80NOpcode::BSLA_DE_B)]  = true;
    kZ80NOpcodeTable[static_cast<uint8_t>(Z80NOpcode::BSRA_DE_B)]  = true;
    kZ80NOpcodeTable[static_cast<uint8_t>(Z80NOpcode::BSRL_DE_B)]  = true;
    kZ80NOpcodeTable[static_cast<uint8_t>(Z80NOpcode::BSRF_DE_B)]  = true;
    kZ80NOpcodeTable[static_cast<uint8_t>(Z80NOpcode::BRLC_DE_B)]  = true;
    kZ80NOpcodeTable[static_cast<uint8_t>(Z80NOpcode::MUL_DE)]     = true;
    kZ80NOpcodeTable[static_cast<uint8_t>(Z80NOpcode::ADD_HL_A)]   = true;
    kZ80NOpcodeTable[static_cast<uint8_t>(Z80NOpcode::ADD_DE_A)]   = true;
    kZ80NOpcodeTable[static_cast<uint8_t>(Z80NOpcode::ADD_BC_A)]   = true;
    kZ80NOpcodeTable[static_cast<uint8_t>(Z80NOpcode::ADD_HL_NN)]  = true;
    kZ80NOpcodeTable[static_cast<uint8_t>(Z80NOpcode::ADD_DE_NN)]  = true;
    kZ80NOpcodeTable[static_cast<uint8_t>(Z80NOpcode::ADD_BC_NN)]  = true;
    kZ80NOpcodeTable[static_cast<uint8_t>(Z80NOpcode::PUSH_NN)]    = true;
    kZ80NOpcodeTable[static_cast<uint8_t>(Z80NOpcode::OUTINB)]     = true;
    kZ80NOpcodeTable[static_cast<uint8_t>(Z80NOpcode::NEXTREG_NN)] = true;
    kZ80NOpcodeTable[static_cast<uint8_t>(Z80NOpcode::NEXTREG_A)]  = true;
    kZ80NOpcodeTable[static_cast<uint8_t>(Z80NOpcode::PIXELDN)]    = true;
    kZ80NOpcodeTable[static_cast<uint8_t>(Z80NOpcode::PIXELAD)]    = true;
    kZ80NOpcodeTable[static_cast<uint8_t>(Z80NOpcode::SETAE)]      = true;
    kZ80NOpcodeTable[static_cast<uint8_t>(Z80NOpcode::JP_C)]       = true;
    kZ80NOpcodeTable[static_cast<uint8_t>(Z80NOpcode::LDIX)]       = true;
    kZ80NOpcodeTable[static_cast<uint8_t>(Z80NOpcode::LDWS)]       = true;
    kZ80NOpcodeTable[static_cast<uint8_t>(Z80NOpcode::LDDX)]       = true;
    kZ80NOpcodeTable[static_cast<uint8_t>(Z80NOpcode::LDIRX)]      = true;
    kZ80NOpcodeTable[static_cast<uint8_t>(Z80NOpcode::LDIRSCALE)]  = true;
    kZ80NOpcodeTable[static_cast<uint8_t>(Z80NOpcode::LDPIRX)]     = true;
    kZ80NOpcodeTable[static_cast<uint8_t>(Z80NOpcode::LDDRX)]      = true;
    kZ80NOpcodeTable[static_cast<uint8_t>(Z80NOpcode::LOOP)]       = true;
    return true;
}
static bool z80n_table_initialized = init_z80n_table();

// ── Register sync helpers ───────────────────────────────────────────────

static void sync_regs_from_fuse(Z80Registers& r) {
    r.AF  = z80.af.w;
    r.BC  = z80.bc.w;
    r.DE  = z80.de.w;
    r.HL  = z80.hl.w;
    r.AF2 = z80.af_.w;
    r.BC2 = z80.bc_.w;
    r.DE2 = z80.de_.w;
    r.HL2 = z80.hl_.w;
    r.IX  = z80.ix.w;
    r.IY  = z80.iy.w;
    r.SP  = z80.sp.w;
    r.PC  = z80.pc.w;
    r.I   = z80.i;
    r.R   = (z80.r7 & 0x80) | (z80.r & 0x7f);
    r.MEMPTR = z80.memptr.w;
    r.IFF1 = z80.iff1;
    r.IFF2 = z80.iff2;
    r.IM   = z80.im;
    r.Q    = z80.q;
    r.halted = (z80.halted != 0);
}

static void sync_fuse_from_regs(const Z80Registers& r) {
    z80.af.w  = r.AF;
    z80.bc.w  = r.BC;
    z80.de.w  = r.DE;
    z80.hl.w  = r.HL;
    z80.af_.w = r.AF2;
    z80.bc_.w = r.BC2;
    z80.de_.w = r.DE2;
    z80.hl_.w = r.HL2;
    z80.ix.w  = r.IX;
    z80.iy.w  = r.IY;
    z80.sp.w  = r.SP;
    z80.pc.w  = r.PC;
    z80.i     = r.I;
    z80.r     = r.R & 0x7f;
    z80.r7    = r.R & 0x80;
    z80.memptr.w = r.MEMPTR;
    z80.iff1  = r.IFF1;
    z80.iff2  = r.IFF2;
    z80.im    = r.IM;
    z80.q     = r.Q;
    z80.halted = r.halted ? 1 : 0;
}

// ══════════════════════════════════════════════════════════════════════════
// Z80Cpu — public implementation
// ══════════════════════════════════════════════════════════════════════════

static bool s_tables_initialized = false;

const Z80Cpu* Z80Cpu::s_bound_ = nullptr;

Z80Cpu::Z80Cpu(MemoryInterface& mem, IoInterface& io)
    : rt_(new Z80CoreRuntime), mem_(mem), io_(io)
{
    // reset() below binds this CPU; the table init in between touches no per-CPU state.
    if (!s_tables_initialized) {
        fuse_z80_init_tables();
        s_tables_initialized = true;
    }

    reset();
}

// A CPU that dies while bound unbinds, so the globals never point into it (or
// into the ContentionModel / Mmu of its machine, which dies with it).
Z80Cpu::~Z80Cpu()
{
    if (s_bound_ == this) {
        s_bound_ = nullptr;
        s_mem = nullptr;
        s_io = nullptr;
        s_contention = nullptr;
        s_contention_mmu = nullptr;
    }
}

__attribute__((noinline)) void Z80Cpu::bind_slow_() const
{
    if (s_bound_) {
        Z80CoreRuntime& o = *s_bound_->rt_;
        o.z80 = z80;  o.tstates = tstates;  o.event_next_event = event_next_event;
        o.contention = s_contention;  o.contention_mmu = s_contention_mmu;
        o.ula_hc_origin = s_ula_hc_origin;  o.ula_vc_origin = s_ula_vc_origin;
        o.tstates_per_line = s_tstates_per_line;  o.tstates_per_frame = s_tstates_per_frame;
        o.line_ticks = s_line_ticks;  o.frame_lines = s_frame_lines;
        o.line_base_ts = s_line_base_ts;  o.line_index = s_line_index;
        o.tstate_divisor = s_tstate_divisor;  o.contention_total = s_contention_total;
    }
    const Z80CoreRuntime& n = *rt_;
    z80 = n.z80;  tstates = n.tstates;  event_next_event = n.event_next_event;
    s_contention = n.contention;  s_contention_mmu = n.contention_mmu;
    s_ula_hc_origin = n.ula_hc_origin;  s_ula_vc_origin = n.ula_vc_origin;
    s_tstates_per_line = n.tstates_per_line;  s_tstates_per_frame = n.tstates_per_frame;
    s_line_ticks = n.line_ticks;  s_frame_lines = n.frame_lines;
    s_line_base_ts = n.line_base_ts;  s_line_index = n.line_index;
    s_tstate_divisor = n.tstate_divisor;  s_contention_total = n.contention_total;
    s_mem = &mem_;
    s_io  = &io_;
    s_bound_ = this;
}

ContentionModel* z80_bound_contention_for_test() { return s_contention; }

void Z80Cpu::set_contention_runtime(ContentionModel* cm, Mmu* mmu, MachineType t)
{ bind_(); z80_set_contention_runtime(cm, mmu, t); }
void Z80Cpu::set_frame_geometry(int per_line, int per_frame)
{ bind_(); z80_set_frame_geometry(per_line, per_frame); }
void Z80Cpu::set_ula_counter_origins(int hc, int vc)
{ bind_(); z80_set_ula_counter_origins(hc, vc); }
void Z80Cpu::set_tstate_divisor(int d)
{ bind_(); z80_set_tstate_divisor(d); }
uint32_t& Z80Cpu::tstates_ref() const
{ bind_(); return tstates; }

uint32_t Z80Cpu::contention_total() const
{ bind_(); return s_contention_total; }

// The page term of the CPU's own memory-cycle gate for a bus clock that starts at FUSE time `ts` (GH #634):
// 48K/128K `o_cpu_contend` with mreq23_n and ioreqtw3_n high; +3 `o_cpu_wait_n` with MREQ low (zxula.vhd:587-600).
uint8_t Z80Cpu::memory_contention_at(uint32_t ts, uint16_t addr) const
{
    bind_();
    if (!(s_contention && s_contention->contention_possible())) return 0;
    s_contention->set_mem_active_page(mem_active_page_for(addr));
    const auto pos = to_ula_counters(derive_hc_vc(ts));
    return s_contention->contention_tick(
        /*mreq_n*/false, /*iorq_n*/true,
        /*rd_n*/true,    /*wr_n*/true,
        addr, pos.hc, pos.vc);
}

void Z80Cpu::reset(bool hard) {
    bind_();

    fuse_z80_reset(hard ? 1 : 0);  // NextZXOS-boot fix 2026-07-09: soft
    // reset must preserve the Z80 register file per t80n.vhd:1493-1498
    // (NextZXOS dereferences (IX+$1F) immediately after its staging reset)

    // `tstates` is the frame-relative T-state count derive_hc_vc() turns
    // into the beam position, for contention and for the G12 attribute-mux
    // write tags. A soft reset lands mid-frame and the beam does not stop
    // (zxula_timing.vhd has no reset; Emulator::init keeps clock_ and the
    // scheduler), so only a hard reset — which restarts the frame — may zero
    // it. Zeroing it on a soft reset placed the rest of the frame's writes
    // at its top, where the render replayed them over rows already drawn
    // (GH #263).
    if (hard)
        tstates = 0;

    nmi_pending_ = false;
    int_pending_ = false;
    int_vector_  = 0xFF;
    stackless_retn_active_ = false;
    prefix_pending_ = 0;

    sync_regs_from_fuse(regs_);
    // Pass-9 fix: VHDL t80n.vhd does not have an explicit IncDecZ reset
    // value (the latch is unwritten until first DJNZ or BC-decrementing
    // block transfer); we deterministically clear it here so that
    // observers reading regs_.IncDecZ before any such instruction see a
    // stable 0 (matches "no I_BT/DJNZ has fired yet — P override = 0").
    regs_.IncDecZ = 0;
}

uint32_t Z80Cpu::tstates_into_instruction() const {
    return executing_ ? static_cast<uint32_t>(tstates - exec_start_tstates_) : 0u;
}

uint32_t Z80Cpu::io_clock_into_instruction(unsigned io_clock) const {
    if (!executing_ || io_clock > 3) return 0u;
    uint32_t t = static_cast<uint32_t>(s_io_start_ts - exec_start_tstates_) + io_clock;
    for (unsigned j = 0; j <= io_clock; ++j) t += s_io_stretch[j];
    return t;
}

uint32_t Z80Cpu::io_edge_into_instruction(unsigned io_clock, bool stops_excluded) const {
    if (!executing_ || io_clock > 3) return 0u;
    uint32_t t = static_cast<uint32_t>(s_io_start_ts - exec_start_tstates_) + io_clock;
    if (stops_excluded) t -= s_io_start_contention - exec_start_contention_;
    return t;
}

// The prefix chain of the instruction at `pc` (CB / ED: one more M1; DD / FD:
// DD and FD bytes, then the instruction's own opcode, and one more after an ED;
// the d and op of DD CB d op are data reads and not fetched here). Every byte
// is an M1: the automap decode of its address runs first (the on_m1_prefetch
// hook, as for the opcode byte), then the byte is read under the overlay that
// leaves - zxnext.vhd:4112-4132 and divmmc.vhd:127-148 do this on every M1.
void Z80Cpu::fetch_prefix_chain_(uint16_t pc, uint8_t opcode) {
    auto m1 = [this](uint16_t a) -> uint8_t {
        if (on_m1_prefetch) on_m1_prefetch(a);
        const uint8_t v = mem_.read_fetch(a);
        record_m1_wait28(s_fetch_n, a);
        s_fetch_buf[s_fetch_n++] = v;
        return v;
    };
    uint16_t a = static_cast<uint16_t>(pc + 1);
    if (opcode == 0xCB || opcode == 0xED) {
        m1(a);
        return;
    }
    for (int hop = 0; hop < kMaxPrefixHops; ++hop, ++a) {
        const uint8_t b = m1(a);
        if (b == 0xDD || b == 0xFD) continue;
        if (b == 0xED) m1(static_cast<uint16_t>(a + 1));
        return;
    }
}

uint8_t Z80Cpu::chain_byte_(uint16_t addr) {
    const uint16_t off = static_cast<uint16_t>(addr - s_fetch_base);
    return off < s_fetch_n ? s_fetch_buf[off] : mem_.read_fetch(addr);
}

// The T80N runs a DD/FD that is followed by another DD, FD or ED as a one M-cycle, 4 T instruction
// that only sets the prefix state (t80n_mcode.vhd:231-235, :1384-1387; R + 1 and PC + 1 per M1,
// t80n.vhd:490-498); the next M1 overwrites (DD/FD) or clears (ED) the IX/IY choice
// (t80n.vhd:513-526). So such a prefix is a bare M1 here: its hook, its contended fetch, R and PC.
// FUSE would chain through them inside ONE call, without bound; the walk stops at kMaxPrefixHops.
// Past it the run is cut right after a prefix M1 (the last byte the fetch buffer holds), leaving the
// T80N's own state at that boundary: PC past the prefix, the prefix pending (see prefix_pending()).
// Chains of up to kMaxPrefixHops hops are never cut: they stay one slot.
[[gnu::noinline]] bool Z80Cpu::strip_prefixes_(uint16_t& pc, uint8_t& opcode) {
    int hops = 0;
    for (;;) {
        const uint8_t b = chain_byte_(pc);
        if (b != 0xDD && b != 0xFD) { opcode = b; return false; }
        if (hops == kMaxPrefixHops) {
            if (on_m1_cycle) on_m1_cycle(pc, b);
            contend_read(pc, 4);
            z80.pc.w = static_cast<uint16_t>(pc + 1);
            z80.r++;
            prefix_pending_ = b;
            return true;
        }
        const uint8_t next = chain_byte_(static_cast<uint16_t>(pc + 1));
        if (next != 0xDD && next != 0xFD && next != 0xED) { opcode = b; return false; }
        if (on_m1_cycle) on_m1_cycle(pc, b);
        contend_read(pc, 4);
        pc = static_cast<uint16_t>(pc + 1);
        z80.pc.w = pc;
        z80.r++;
        ++hops;
    }
}

int Z80Cpu::execute() {
    bind_();

    // GH #265 — mark the call in progress for tstates_into_instruction().
    // Cleared on every return path by the guard's destructor.
    struct ExecutingGuard {
        bool& flag;
        ~ExecutingGuard() { flag = false; }
    } executing_guard{executing_};
    exec_start_tstates_ = static_cast<uint32_t>(tstates);
    exec_start_contention_ = s_contention_total;
    executing_ = true;
    ++execute_serial_;

    // Cleared here and set only at the real opcode fetch below, so a caller
    // can tell a completed instruction from an NMI/INT acknowledge or an
    // intercepted esxdos call. See fetched_opcode_last_execute().
    slot_kind_ = SlotKind::Other;

    s_fetch_n = 0;

    jnext_z80_turbo = (s_contention && s_contention->turbo_armed()) ? 1 : 0;

    // Push any externally set registers into FUSE state
    sync_fuse_from_regs(regs_);

    // ── NMI ────────────────────────────────────────────────────────────
    if (nmi_pending_ && !prefix_pending_) {   // t80n.vhd:1765: never at the end of a prefix M1
        nmi_pending_ = false;
        Log::cpu()->debug("NMI at PC={:#06x}", z80.pc.w);
        const bool stackless =
            stackless_nmi_enabled && stackless_nmi_enabled();
        // VHDL zxnext.vhd:2075-2081 sets the return substitution latch on
        // NMIACK_LSB only while NR 0xC0 bit 3 is enabled. A conventional
        // NMI therefore abandons any stale shadow-return state.
        stackless_retn_active_ = stackless;
        // G88: capture the PC that will be pushed to stack as the NMI return
        // address (NR 0xC2 LSB / NR 0xC3 MSB shadow). Mirrors VHDL
        // zxnext.vhd:2050-2085, 6232-6236 (Z80N_command_s = NMIACK_LSB/MSB
        // latch). fuse_z80_nmi() bumps PC by +1 if HALTed before pushing, so
        // pre-compute the stacked value here.
        if (on_nmi_servicing) {
            uint16_t saved_pc = z80.halted ? static_cast<uint16_t>((z80.pc.w + 1) & 0xFFFF)
                                            : z80.pc.w;
            on_nmi_servicing(saved_pc);
        }
        libspectrum_dword before = tstates;
        if (stackless) {
            fuse_z80_nmi_stackless();
        } else {
            fuse_z80_nmi();
        }
        sync_regs_from_fuse(regs_);
        slot_kind_ = SlotKind::Nmi;   // GH #278: see last_slot_kind()
        int cycles = (int)(tstates - before);
        return (cycles > 0) ? cycles : 11;
    }

    // ── INT ────────────────────────────────────────────────────────────
    // Real hardware holds /INT low for ~32 T-states (pulse).  If the CPU
    // doesn't acknowledge within that window (e.g. interrupts are disabled
    // inside an ISR), the interrupt is missed.  Without this, a pending
    // interrupt persists indefinitely and fires the moment EI/RETI re-enables
    // interrupts — even frames later — breaking programs that call
    // waitForScanline() inside their ISR.
    //
    // VHDL zxnext.vhd:2033 (pulse_count_end formula):
    //   pulse_count_end <= pulse_count(5) and (machine_timing_48 or
    //                       machine_timing_p3 or pulse_count(2));
    // → 48K/+3 release /INT after 32 cycles (bit 5 alone fires the gate);
    //   128K/Pentagon/Next-default need bit 5 AND bit 2 → 36 cycles.
    // machine_48_or_p3_ is set by Emulator from the active MachineType and
    // is also re-fanned-out from runtime NR 0x03 machine_timing writes; the
    // single-argument request_interrupt() sizes its window from it.
    if (int_pending_ && !prefix_pending_) {   // t80n.vhd:1768: never at the end of a prefix M1
        // V18R-CPU-01 fix: the drop arm must be UNCONDITIONAL on IFF1.
        // VHDL zxnext.vhd:2017-2033 — `pulse_int_n` returns to '1' as soon
        // as `pulse_count_end='1'` (the count gate), independent of IFF1
        // and of any CPU-side signal. Once the pulse line has gone high,
        // the Z80 /INT pin sampled at the rising edge of the last clock of
        // M1 sees a HIGH level and the INT is not accepted.
        //
        // Pre-fix the gate read `> int_pulse_tstates && !z80.iff1` — this
        // missed the EI/RETI window edge: ISR runs with DI (IFF1=0), the
        // pulse expires at T=32 (or 36), then EI re-enables IFF1=1 at
        // T=33+; the drop arm short-circuits because IFF1=1 now and the
        // accept arm fires, dispatching a spurious INT that real hardware
        // would have already dropped. Boot-realistic in NextZXOS supervisor
        // paths that bracket bank-flip sections with DI/EI.
        //
        // The window is [int_first_ts_, int_last_ts_], inclusive. A boundary
        // BEFORE it is one whose last T-state started before /INT fell: the
        // request stays pending but is not taken there — the Emulator
        // processes a whole instruction's interrupt sources when it ends, so
        // a source that fired in the instruction's last T-state is known
        // before the boundary it is too late for.
        const int64_t now_ts = static_cast<int64_t>(tstates);
        if (now_ts > int_last_ts_) {
            // Pulse expired — /INT line went high in hardware; drop the
            // pending request regardless of IFF1.
            int_pending_ = false;
        } else if (now_ts >= int_first_ts_ && z80.iff1) {
            // Pass-8 fix: gate EI-grace BEFORE invoking on_int_ack().
            //
            // FUSE's fuse_z80_interrupt() rejects the interrupt if
            //   tstates == interrupts_enabled_at
            // (the EI-grace one-instruction window). Pre-fix, jnext called
            // on_int_ack() unconditionally before this check, which advances
            // the IM2 daisy-chain device from S_REQ to S_ACK in
            // Im2Controller::ack_vector(). When fuse_z80_interrupt then
            // rejected the cycle, the device sat in S_ACK without the
            // CPU ever asserting IORQ_M1 — a state the VHDL never reaches
            // because im2_device.vhd:111-116 only transitions S_REQ→S_ACK
            // on (i_m1_n='0' and i_iorq_n='0' and i_iei='1' and
            // i_im2_mode='1'); EI-grace prevents IORQ_M1 entirely (VHDL
            // t80n.vhd:1768 — "Prefix='00' and SetEI='0'" gate). Next tick
            // step_devices() then advanced S_ACK→S_ISR (vhdl:117 on
            // i_m1_n='1' implicit), leaving the fabric stuck in S_ISR with
            // no actual ISR ever invoked — phantom interrupt acceptance.
            //
            // Fix: replicate FUSE's gate locally and skip the on_int_ack()
            // call when EI-grace would block. int_pending_ stays true so
            // the next execute() retries; the IM2 fabric correctly observes
            // no IntAck cycle this tick.
            const bool ei_grace =
                static_cast<libspectrum_signed_dword>(tstates)
                    == z80.interrupts_enabled_at;
            if (!ei_grace) {
                // Resolve the vector byte for this IntAck cycle.
                //
                // Opt-in IM2 daisy-chain path: when on_int_ack is installed
                // (Im2Controller wiring in the emulator), call it at the
                // IntAck M1 cycle and use its returned byte as the vector.
                // This mirrors VHDL im2_device.vhd:155 driving o_vec during
                // S_ACK, OR-reduced by peripherals.vhd:134-144, captured at
                // the CPU IntAck cycle per zxnext.vhd:1999.
                //
                // When not installed, fall back to the legacy int_vector_
                // member (set via request_interrupt()). FUSE Z80 tests never
                // install this callback, preserving 1356/1356 compliance.
                uint8_t vector = on_int_ack ? on_int_ack() : int_vector_;
                Log::cpu()->debug("INT vector={:#04x} at PC={:#06x}", vector, z80.pc.w);
                libspectrum_dword before = tstates;
                int accepted = fuse_z80_interrupt(vector);
                sync_regs_from_fuse(regs_);
                if (accepted) {
                    int_pending_ = false;
                    slot_kind_ = SlotKind::Int;   // GH #278: see last_slot_kind()
                    return (int)(tstates - before);
                }
                // Defensive: fuse_z80_interrupt may still return 0 for
                // reasons other than EI-grace (we've already filtered that
                // above). Keep int_pending_ true so the interrupt is retried
                // next cycle. Fall through to execute one instruction first.
            }
            // EI-grace branch: do NOT call on_int_ack(). The IM2 fabric
            // stays in S_REQ; next tick the EI-grace expires and the retry
            // path above lands the IntAck cycle correctly.
        }
    }

    // ── Z80N interception ──────────────────────────────────────────────
    uint16_t pc = z80.pc.w;

    // G46(b) #102 investigation probe — per-instruction trace for a narrow
    // window (caller sets/clears the FILE* via set_g46b_itrace()).
    if (g46b_itrace_file_) {
        std::fprintf(g46b_itrace_file_,
            "%llu,%04x,%02x,%02x,%02x,%02x,%04x,%04x,%04x,%04x,%04x,%04x,%04x,%d,%d\n",
            static_cast<unsigned long long>(tstates), pc,
            mem_.read(pc),
            mem_.read(static_cast<uint16_t>(pc + 1)),
            mem_.read(static_cast<uint16_t>(pc + 2)),
            mem_.read(static_cast<uint16_t>(pc + 3)),
            z80.af.w, z80.bc.w, z80.de.w, z80.hl.w, z80.sp.w, z80.ix.w, z80.iy.w,
            z80.halted ? 1 : 0, z80.iff1);
    }

    // Stackless NMI leaves the CPU's SP two bytes below its entry value but
    // suppresses the actual stack RAM writes. On RETN the FPGA suppresses
    // the matching reads and supplies the live NR C3:C2 value instead
    // (zxnext.vhd:1828, :1846-1852, :2050-2085). Refresh the C core at the
    // common instruction boundary so handler writes to C2/C3 are visible to
    // every FUSE dispatch path, including the early non-Z80N ED branch.
    //
    // The whole refresh is gated on stackless_retn_active_ because with the
    // latch CLEAR the block below is algebraically constant: `stackless_enabled`
    // is only ever consulted ANDed with the latch, so `if (!enabled) latch =
    // false` is a no-op on an already-false latch, `stackless_return` is 0 by
    // its own guard, and the configure() argument is `false && ...`. The only
    // surviving effect is `configure(0, 0)`, which the else branch still makes
    // — deliberately, and not merely as caution: the FUSE-side latch is ALSO
    // written by set_stackless_retn_active_for_load() clearing the wrapper's
    // latch on a state load, which does not touch the C core. Dropping this
    // call would leave a stale FUSE stackless_retn_active behind such a load
    // and hijack the next RETN (row PERF-SLNMI-04 pins exactly that).
    //
    // What is skipped is the std::function<bool()> indirect call on every
    // ordinary instruction (7-18 M/s). It is side-effect-free — Emulator
    // installs `[this]{ return im2_.stackless_nmi(); }` (emulator.cpp:1030)
    // and Im2Controller::stackless_nmi() (im2.cpp:736) is a const getter —
    // and VHDL zxnext.vhd:2072-2081 is likewise idempotent when
    // z80_stackless_retn_en is already '0', so the gate does not diverge from
    // the hardware model either.
    if (stackless_retn_active_) {
        const bool stackless_enabled =
            stackless_nmi_enabled && stackless_nmi_enabled();
        if (!stackless_enabled) {
            stackless_retn_active_ = false;
        }
        const uint16_t stackless_return =
            (stackless_retn_active_ && stackless_nmi_return_address)
                ? stackless_nmi_return_address()
                : 0;
        fuse_z80_configure_stackless_retn(
            stackless_retn_active_ && stackless_enabled &&
                static_cast<bool>(stackless_nmi_return_address),
            stackless_return);
    } else {
        fuse_z80_configure_stackless_retn(0, 0);
    }

    // esxdos shim interception. The RST $08 instruction has already
    // pushed the return address (= byte after the RST opcode = address
    // of the DEFB esxdos function code). We pop it, read the DEFB, and
    // let the shim fake a result; PC and SP are then updated to land at
    // the byte after the DEFB. See on_esxdos_call doc in z80_cpu.h.
    //
    // $0008 is NOT an esxdos-only vector: it is the ZX Spectrum ROM's ERROR
    // restart, and esxdos merely SHARES it. The two are disambiguated by the
    // byte that follows the RST opcode:
    //   - ROM error report: `RST $08 : DEFB errcode`, errcode < $80
    //   - esxdos API call:  `RST $08 : DEFB hook_code`, hook_code >= $80
    // Oracles — assigned hook codes span $85..$B1 in BOTH, and neither
    // assigns anything below $80:
    //   tbblue   src/asm/dot_commands/esxapi.def:11-14 (callesx macro),
    //            :30-128 (hook codes, $85 disk_filemap .. $af/$b1)
    //   z88dk-2.3 lib/target/zx/def/esxdos.def:104-162
    //            (__ESX_DISK_FILEMAP=0x85 .. __ESX_F_GETFREE=0xb1)
    // Without this gate every BASIC error report was traced as an esxdos
    // call (a 25 s NextZXOS boot produced 221 traps, 0 of them esxdos).
    if (pc == 0x0008 && on_esxdos_call && !prefix_pending_) {
        uint16_t sp = z80.sp.w;
        uint16_t ret_addr = static_cast<uint16_t>(
            mem_.read(sp) | (mem_.read(static_cast<uint16_t>(sp + 1)) << 8));
        uint8_t defb = mem_.read(ret_addr);
        // Arrival sanity: the pushed word must point just past an RST $08
        // opcode ($CF). Reaching $0008 by any other route (JP/CALL, or a
        // stack whose top is not our return address) is not an API call.
        const bool from_rst08 =
            mem_.read(static_cast<uint16_t>(ret_addr - 1)) == 0xCF;
        if (from_rst08 && defb >= 0x80) {
            sync_regs_from_fuse(regs_);
            Z80Registers r = regs_;
            if (on_esxdos_call(defb, r)) {
                r.PC = static_cast<uint16_t>(ret_addr + 1);
                r.SP = static_cast<uint16_t>(sp + 2);
                regs_ = r;
                sync_fuse_from_regs(regs_);
                // Approximate timing: RST $08 (11 T-states) + the body the
                // shim is replacing. Use 50 as a coarse average so frame
                // pacing isn't wildly disturbed by intercepted calls.
                return 50;
            }
        }
    }

    // The slot's T-state count, for the return value of a slot that stripped prefixes before its instruction.
    const libspectrum_dword slot_ts = tstates;
    // True while the instruction is the slot's own first byte: no prefix stripped, none resumed.
    bool plain_start = true;
    // A DD/FD whose M1 an earlier slot charged (a cut run): this slot resumes after it.
    uint8_t resume_prefix = 0;
    uint8_t opcode;

    if (__builtin_expect(prefix_pending_ != 0, 0)) {
        // Resume inside an instruction (see strip_prefixes_()): the pending prefix is index 0, at
        // PC - 1, its M1 already charged and hooked. The byte at PC is the next M1.
        resume_prefix = prefix_pending_;
        prefix_pending_ = 0;
        plain_start = false;
        resumed_serial_ = execute_serial_;
        s_fetch_base = static_cast<uint16_t>(pc - 1);
        s_fetch_buf[0] = resume_prefix;
        if (on_m1_prefetch) on_m1_prefetch(pc);
        opcode = mem_.read_m1(pc);
        slot_kind_ = SlotKind::Opcode;
        s_fetch_buf[1] = opcode;
        record_m1_wait28(1, pc);
        s_fetch_n = 2;
        // DD/FD/ED after the pending prefix: the pending one was redundant, and this byte starts
        // the chain as a fresh one. Anything else (CB included: its d and op are data) is what
        // the pending prefix applies to.
        if (opcode == 0xDD || opcode == 0xFD || opcode == 0xED) {
            fetch_prefix_chain_(pc, opcode);
            resume_prefix = 0;
        }
    } else {
        // DivMMC automap (and any other memory overlay) must activate BEFORE
        // the opcode read, matching real hardware combinatorial decode.
        if (on_m1_prefetch) on_m1_prefetch(pc);

        opcode = mem_.read_m1(pc);   // GH #339: the fetch records what supplied it
        slot_kind_ = SlotKind::Opcode;   // past every early return; the CPU read PC itself
        s_fetch_base = pc;
        s_fetch_buf[0] = opcode;
        record_m1_wait28(0, pc);
        s_fetch_n = 1;
        // The inner bytes of a prefix chain are M1s too: each runs the automap
        // decode at its own address, then is read under what that leaves.
        if (opcode == 0xCB || opcode == 0xED || opcode == 0xDD || opcode == 0xFD)
            fetch_prefix_chain_(pc, opcode);
    }

    // The redundant prefixes of a DD/FD run are M1-only instructions: strip them (see
    // strip_prefixes_()), so that what is left is the byte that decides the instruction.
    int pre_ts = 0;
    if (__builtin_expect((opcode == 0xDD || opcode == 0xFD) && !resume_prefix, 0)) {
        const uint8_t follower = chain_byte_(static_cast<uint16_t>(pc + 1));
        if (follower == 0xDD || follower == 0xFD || follower == 0xED) {
            plain_start = false;
            const bool cut = strip_prefixes_(pc, opcode);
            pre_ts = static_cast<int>(tstates - slot_ts);
            if (cut) {
                sync_regs_from_fuse(regs_);
                return pre_ts;
            }
        }
    }
    // A resumed run that started with DD/FD/ED got plain_start = false above and is stripped
    // like any other; a pending prefix applied to a plain opcode runs from the normal branch.

    if (opcode == 0xED) {
        uint8_t ext = chain_byte_(static_cast<uint16_t>(pc + 1));

        if (kZ80NOpcodeTable[ext] || (ext == static_cast<uint8_t>(Z80NOpcode::NEXTREG_RD) && core30303_ops_)) {
            // Guarded: see the should_log() rationale in PortDispatch::read
            // (src/port/port_dispatch.cpp). An unguarded trace() with
            // arguments costs an out-of-line call on every Z80N opcode with
            // tracing off (GH #244).
            if (Log::cpu()->should_log(spdlog::level::trace))
                Log::cpu()->trace("Z80N opcode ED {:#04x} at PC={:#06x}", ext, pc);
            // G87: fire M1 callback on BOTH bytes of the ED-prefix opcode so
            // the IM2 RETI/RETN/IM-mode decoder FSM (im2_control.vhd:158-209)
            // advances S_0 → S_ED_T4 → ... — the FSM models per-fetched-byte
            // T4 events and was previously starved when only the ED byte was
            // delivered.
            if (on_m1_cycle) on_m1_cycle(pc, opcode);
            if (on_m1_cycle) on_m1_cycle(static_cast<uint16_t>((pc + 1) & 0xFFFF), ext);

            // Pass-5 fix: VHDL-faithful M1 contention for Z80N opcodes.
            // Mirrors FUSE's `contend_read(PC, 4)` per M1 fetch (see
            // opcodes_base.c:1075 for ED prefix; the inner 0xed switch then
            // does the same for the ext byte). Each contend_read() adds the
            // VHDL contention stretch keyed on (hc, vc) at the current
            // tstates position, then advances tstates by 4 (the M1 length).
            // Without this, every Z80N opcode bypassed the M1 contention
            // window — the supervisor uses NEXTREG/MUL/ADD HL/DE/BC,A
            // constantly, so contended pages running during the active raster
            // window would skip 6/5/4/3/2/1 T-states per Z80N instruction.
            // Class-(a) per pass-5 quantification (boot supervisor cycles
            // ~2.4M Z80N opcodes per second; even 1 missed cycle on 10 % of
            // those is 240 K T-states/s, ≈3.4 % timing drift).
            //
            // The two contend_read() calls also bake the M1 contention into
            // the FUSE `tstates` clock so subsequent fuse_z80_readbyte() /
            // contend_read() calls (post-Z80N) derive (hc, vc) from a
            // contention-correct frame position.
            //
            // Note: the per-call 4 T-states subsume what was previously
            // supplied by `tstates += t` (where t already included the 8 T
            // baseline). We therefore subtract 8 from the post-instruction
            // tstates increment below. Pass-6 routed all Z80N operand
            // accesses (TEST_N, ADD_*_NN, NEXTREG_NN, NEXTREG_A, PUSH_NN)
            // through fuse_z80_readbyte / fuse_z80_writebyte / fuse_z80_*port
            // (each adds +3 T + contention stretch), so operand contention
            // is now fully modelled — class-(b) flag retired (Pass-9).
            //
            // Snapshot tstates BEFORE the contend_read pair so we can return
            // the FULL elapsed delta (including any contention stretch) at
            // the bottom of the branch — matching FUSE's
            // fuse_z80_execute_one() return shape (line 213).
            libspectrum_dword start_ts = tstates;
            contend_read(pc, 4);
            contend_read(static_cast<uint16_t>((pc + 1) & 0xFFFF), 4);

            // Advance PC past ED + ext byte; execute_z80n reads any operands
            z80.pc.w = (pc + 2) & 0xFFFF;
            // Increment R by 2: one for ED prefix M1, one for ext byte M1
            z80.r = (z80.r + 2) & 0x7F;
            // Pass-4 fix: mirror fuse_z80_execute_one() pre-dispatch state
            // hygiene — Q=0 and iff2_read=0 at the start of every opcode.
            //
            // Q semantics (FUSE convention, used by SCF/CCF X/Y composition):
            // every opcode begins with Q=0; F-writing opcodes set Q=F at end.
            // The very next SCF/CCF reads `last_Q = Q` from this trail and
            // computes X/Y as (last_Q ^ F) | A.
            //
            // F-writing Z80N opcodes (set Q=F at end via execute_z80n):
            //   TEST_N, ADD_HL_A, ADD_DE_A, ADD_BC_A,
            //   LDIX, LDWS, LDDX, LDIRX, LDDRX, LDPIRX, LDIRSCALE
            //   (LDPIRX joined this group at Pass-10 — VHDL I_BT block-transfer
            //    flag composition at t80n.vhd:1277-1289 fires for LDPIRX too.)
            //
            // Non-F-writing Z80N opcodes (MUST leave Q=0 so the next SCF/CCF
            // behaves like it's coming after a non-F-writing standard opcode
            // — LD r,r' / JP / etc.):
            //   SWAPNIB, MIRROR_A, MUL_DE, BSLA/BSRA/BSRL/BSRF/BRLC_DE_B,
            //   ADD_HL_NN, ADD_DE_NN, ADD_BC_NN, PUSH_NN, OUTINB,
            //   NEXTREG_NN, NEXTREG_A, NEXTREG_RD, PIXELDN, PIXELAD, SETAE, JP_C, LOOP.
            //
            // Pre-fix: Q persisted from the prior FUSE opcode, poisoning
            // SCF/CCF X/Y bits across any Z80N → SCF sequence.
            //
            // iff2_read: set by LD A,I / LD A,R in the vendored z80_ed.c,
            // cleared at the top of every opcode. It has no consumer any
            // more (the NMOS LD A,I/R P/V race is not modelled, because the
            // T80N has none: t80n.vhd:1175, 1193, 1206, 1768-1771); the
            // clear is kept as hygiene.
            z80.q = 0;
            z80.iff2_read = 0;
            sync_regs_from_fuse(regs_);

            int t = execute_z80n(ext, *this);
            if (t < 0) t = 8;

            // VHDL-faithful timekeeping: Z80N opcodes bypass FUSE's
            // fuse_z80_execute_one() entirely (FUSE doesn't decode them).
            //
            // Pass-5: the two contend_read(pc, 4) / contend_read(pc+1, 4)
            // calls above add 8 T-states for the M1 fetches AND any
            // contention stretch the (hc, vc) window emits.
            //
            // Pass-6: execute_z80n() now self-manages the FULL post-M1
            // tstates advance — operand/data reads via fuse_z80_readbyte
            // and writes via fuse_z80_writebyte (each adds 3 T + contention
            // stretch); real port I/O (OUTINB, JP_C) via
            // fuse_z80_writeport / fuse_z80_readport (each 4 T + contention);
            // and any leftover internal idle cycles via raw `tstates +=`.
            // The wrapper therefore does NOT add (t - 8) — that would
            // double-count the post-M1 portion, since execute_z80n() has
            // already advanced tstates by the data-access + internal time.
            //
            // The returned `t` value is now purely informational — it is
            // the spec-total instruction T-state count (8 M1 + post-M1).
            // We still snapshot start_ts before the contend_read pair so
            // the wrapper returns the FULL elapsed delta (8 M1 + M1
            // contention + data-access T + data-access contention +
            // internal idle), matching FUSE's fuse_z80_execute_one()
            // return shape.
            (void)t;  // value unused after Pass-6 — self-managed inside

            sync_fuse_from_regs(regs_);
            return static_cast<int>(tstates - start_ts) + pre_ts;
        }

        // G87: non-Z80N ED instruction (RETI = ED 4D, RETN = ED 45, IM 0/1/2,
        // LDIR/CPIR/INI/OUTI/etc., MUL/SBC HL,rr, etc. — handled by FUSE).
        // Fire BOTH M1 callbacks BEFORE fuse_z80_execute_one() so the IM2
        // decoder FSM gets the ED + ext byte sequence it needs to detect
        // RETI/RETN and surface reti_seen / retn_seen pulses.
        //
        // Pass-9 (CPU verify-9): DD/FD/CB chained-prefix M1 delivery now
        // handled in the normal-instruction branch below via a walking
        // loop. The ED branch is correct as-is (ED is always 2 M1 bytes).
        if (on_m1_cycle) on_m1_cycle(pc, opcode);
        if (on_m1_cycle) on_m1_cycle(static_cast<uint16_t>((pc + 1) & 0xFFFF), ext);
        // Magic breakpoint ED FF (ZEsarUX/Spectaculator convention): a hardware two-byte NOP
        // (t80n_mcode.vhd:2586, `others => null`; ED FF is not a Z80N opcode), so it runs through
        // FUSE like every other ED NOP (R += 2, 8 T, contention) and the hook fires after it.
        const bool magic_edff = plain_start && ext == 0xFF && on_magic_breakpoint;   // DD ED FF is not magic
        int cycles_ed = fuse_z80_execute_one();
        if (fuse_z80_take_stackless_retn_consumed()) {
            stackless_retn_active_ = false;
        }
        sync_regs_from_fuse(regs_);
        // Pass-9 fix: VHDL t80n.vhd:1361-1367 — BC-decrementing block
        // transfer instructions latch IncDecZ from the BC-dec result.
        //   ED A0/A8/B0/B8 = LDI/LDD/LDIR/LDDR
        //   ED A1/A9/B1/B9 = CPI/CPD/CPIR/CPDR
        // Match by (ext & 0xF7) == 0xA0 / 0xA1 / 0xB0 / 0xB1.
        // After exec regs_.BC has the post-decrement value; IncDecZ = (BC != 0).
        if ((ext == 0xA0) || (ext == 0xA8) || (ext == 0xB0) || (ext == 0xB8) ||
            (ext == 0xA1) || (ext == 0xA9) || (ext == 0xB1) || (ext == 0xB9)) {
            regs_.IncDecZ = (regs_.BC != 0) ? 1u : 0u;
        }
        if (magic_edff) on_magic_breakpoint(pc);   // the instruction's own PC; state is post-ED FF
        return ((cycles_ed > 0) ? cycles_ed : 4) + pre_ts;
    }

    // ── Normal Z80 instruction ─────────────────────────────────────────
    // Pass-9 fix: deliver M1 callbacks for EVERY prefix byte in chained
    // sequences (e.g. DD DD <op>, DD FD <op>, DD ED <op>, DD DD ED 4D,
    // FD DD CB d <op>, etc.).
    //
    // VHDL oracle (t80n.vhd + im2_control.vhd:158-209): every prefix
    // byte (DD / FD / ED / CB) is its own M1 cycle in real hardware. The
    // im2_control FSM advances on each ifetch_fe_t3 — so the IM2 RETI
    // decoder needs to see ALL prefix bytes plus the final inner opcode.
    //
    // Pass-8 delivered only PC and PC+1 (correct for 2-byte prefix
    // sequences like DD <op>, CB <op>, DD CB d <op>, FD CB d <op>) but
    // missed the third+ byte for chains like DD DD <op>, DD FD <op>,
    // DD ED <op>, etc. FUSE Z80 (opcodes_base.c:958-978) handles these
    // chains via PC backup + goto end_opcode + main switch re-dispatch
    // — each pass through case 0xdd/0xfd/0xed adds another contend_read
    // M1 cycle. We mirror that here by walking the prefix chain.
    //
    // Walk rules:
    //   1. If first byte is DD or FD: each subsequent DD/FD adds an M1.
    //      When we hit something else:
    //        - ED:  fire M1 for ED, then fire M1 for the ED inner byte.
    //        - CB:  fire M1 for CB. Displacement and op are NOT M1
    //               (z80_ddfd.c case 0xcb: contend_read(PC, 3) — 3T data
    //               cycles, not 4T M1).
    //        - else fire M1 for that byte (the actual instruction).
    //   2. If first byte is ED: fire M1 for ED, then fire M1 for inner.
    //      (Already handled above for Z80N + non-Z80N ED branches.)
    //   3. If first byte is CB: fire M1 for CB, then fire M1 for inner.
    //   4. Else: fire M1 only for the opcode byte.
    //
    // Edge case: DD CB d op / FD CB d op — the d byte is at PC+2 and
    // is fetched as DATA (not M1). Only DD and CB are M1. We correctly
    // stop after CB.
    //
    // Only a DD/FD followed by a plain opcode or CB reaches here (strip_prefixes_() took every
    // DD/FD followed by DD, FD or ED, and execute() the ED branch), so a DD/FD has one follower
    // M1 at most. A resumed slot (a DD/FD whose M1 an earlier slot hooked) hooks only its own byte.
    if (on_m1_cycle) {
        on_m1_cycle(pc, opcode);
        if (opcode == 0xDD || opcode == 0xFD) {
            // CB after a DD/FD: only the CB itself is M1; the displacement and op are data reads.
            const uint16_t f = static_cast<uint16_t>((pc + 1) & 0xFFFF);
            on_m1_cycle(f, chain_byte_(f));
        } else if (opcode == 0xCB && !resume_prefix) {
            // Plain CB <op>: inner byte is M1.
            uint8_t inner = chain_byte_(static_cast<uint16_t>((pc + 1) & 0xFFFF));
            on_m1_cycle(static_cast<uint16_t>((pc + 1) & 0xFFFF), inner);
        }
    }

    // Pass-9 fix: capture opcode for post-execute IncDecZ shadow update.
    // VHDL t80n.vhd:1358-1360 — DJNZ latches IncDecZ from F_Out(Flag_Z)
    // of B-1. ED-prefix block transfers handled in the ED branch above;
    // Z80N block-transfer variants update IncDecZ inline in z80n_ext.cpp.
    //
    // DD ED <op> / FD ED <op> chains: strip_prefixes_() takes the DD/FD and the ED branch above
    // runs <op>, ED block transfers (and their IncDecZ) included.
    //
    // V14-CPU-01: VHDL t80n.vhd:1361-1367 latches IncDecZ on every BC
    // 16-bit inc/dec — i.e. ALSO on plain INC BC (0x03) and DEC BC (0x0B),
    // not only on the BC-decrementing block transfers (LDI/LDD/CPI/CPD/
    // …) and DJNZ. The mcode (t80n_mcode.vhd:927-936) sets
    //   INC ss : IncDec_16 <= "01" & DPair
    //   DEC ss : IncDec_16 <= "11" & DPair
    // and the latch fires on `IncDec_16(2 downto 0) = "100"` — i.e. only
    // when DPair = "00" (= BC). For DE/HL/SP DPair the low three bits
    // become "101"/"110"/"111" and the latch is silent. Result of the
    // 16-bit ALU on inc/dec is on the `ID16` bus; `IncDecZ <= '0'` when
    // `ID16 = 0`, `'1'` otherwise. So:
    //   INC BC: post-inc BC == 0 → IncDecZ=0; nonzero → IncDecZ=1.
    //   DEC BC: post-dec BC == 0 → IncDecZ=0; nonzero → IncDecZ=1.
    //
    // V14-CPU-NIT-01: DD/FD-prefixed INC BC / DEC BC / DJNZ execute the
    // SAME mcode path. Per VHDL `t80n.vhd:513-531`, after a DD/FD prefix
    // the ISet stays at "00" (only XY_State is updated to "01"/"10");
    // the parametric mcode dispatch keys on `IRB` (= the inner opcode),
    // and `DPair := IR(5 downto 4)` (line 228). For inner opcode 0x03
    // (INC BC) / 0x0B (DEC BC), DPair="00" → IncDec_16="0100"/"1100" →
    // low-3="100" → latch fires. For inner opcode 0x10 (DJNZ), the
    // DJNZ latch at line 1358-1360 also fires (no XY_State gating
    // there). Same family pattern as Pass-13's V13-CPU-01 DD/FD-prefix
    // gap on DJNZ. Solution: walk the DD/FD/DD-DD-… prefix chain to
    // discover the inner opcode and use it for ALL three classifications
    // (DJNZ, INC BC, DEC BC) plus the existing ED-block-transfer
    // detection.
    //
    // FUSE Z80 (`z80_ddfd.c:556-565` default branch) backs up PC and
    // re-enters the main switch on any non-IX/IY opcode — so DD 03
    // mutates BC just like plain 0x03, DD 10 mutates B and (when taken)
    // PC just like plain 0x10. We can therefore observe the post-state
    // identically and apply the same IncDecZ polarity.
    //
    // Pre-fix: jnext only updated IncDecZ on plain DJNZ + plain INC BC /
    // DEC BC + plain ED-block-xfers + DD/FD-prefixed ED-block-xfers. A
    // program with `DD INC BC; ED A5` (LDWS) or `FD DEC BC; ED A5`
    // observed a STALE IncDecZ.
    //
    // Class-(a) discriminative: write tests that do `DD INC BC` (or
    // `FD DEC BC`, etc.) followed by `LDWS` and check F.P composes from
    // the new IncDecZ value. See test_v14_cpu_nit_01_*.
    // A DD/FD that reaches here is followed by a plain opcode or CB (strip_prefixes_()): that byte is
    // the inner opcode. A resumed slot's `opcode` already is the byte the pending prefix applies to.
    uint8_t inner_opcode = opcode;
    if (opcode == 0xDD || opcode == 0xFD)
        inner_opcode = chain_byte_(static_cast<uint16_t>((pc + 1) & 0xFFFF));
    const bool is_djnz   = (inner_opcode == 0x10);
    const bool is_inc_bc = (inner_opcode == 0x03);
    const bool is_dec_bc = (inner_opcode == 0x0B);

    // Magic breakpoint FD 00 (CSpect 2.19.9.1+, sjasmplus `break` since 1.21.0): a real
    // instruction, the IY-prefixed NOP (t80n_mcode.vhd:1384-1387, t80n.vhd:493: two M1s,
    // R += 2, 8 T). It runs as below; the hook fires after it.
    // DD 01 (older CSpect / sjasmplus) is deliberately NOT a magic form: `01 nn nn` is LD BC,nn on
    // the hardware, so honouring it would make the program depend on the switch (GH #570).
    const bool magic_fd00 = plain_start && opcode == 0xFD && on_magic_breakpoint &&
                            chain_byte_(static_cast<uint16_t>(pc + 1)) == 0x00;

    if (__builtin_expect(resume_prefix != 0, 0)) fuse_z80_resume_prefix(resume_prefix);
    int cycles = fuse_z80_execute_one();
    if (fuse_z80_take_stackless_retn_consumed()) {
        stackless_retn_active_ = false;
    }

    sync_regs_from_fuse(regs_);

    if (is_djnz) {
        // V13-CPU-01 fix (+ V14-CPU-NIT-01 prefix-walk): VHDL t80n.vhd:
        // 1358-1360 latches IncDecZ from F_Out(Flag_Z) of the SUB-1 ALU
        // result on B (DJNZ ALU_Op="0010" SUB at MCycle 1, BusA=B(000),
        // BusB="00000001"; t80n_mcode.vhd:1140-1144). F_Out(Flag_Z) is
        // set when result is zero — i.e. when (B-1) == 0 i.e. B was 1
        // entering DJNZ. `is_djnz` is keyed on the inner opcode of any
        // DD/FD-prefix chain (V14-CPU-NIT-01) so DD 10 / FD 10 / DD DD
        // 10 also latch correctly. FUSE backs DD/FD-prefixed DJNZ
        // through the z80_ddfd.c default branch (PC--; goto end_opcode),
        // so B has been decremented and PC may have been jumped exactly
        // as for plain DJNZ.
        //
        // After exec, regs_.BC high byte = post-decrement B. The mapping is:
        //   B == 0 (post-dec)  →  ALU result was zero  →  F.Z=1  →  IncDecZ=1
        //   B != 0 (post-dec)  →  ALU result nonzero   →  F.Z=0  →  IncDecZ=0
        //
        // PRE-FIX (Pass-9..Pass-12) wrote `(B != 0) ? 1 : 0` — the OPPOSITE
        // polarity! The comment ("F_Out(Flag_Z) of B-1") was right but the
        // code matched the BC-block-transfer convention (where IncDecZ=1
        // means "BC nonzero, P/V set" per spec). VHDL has the two latch
        // sites with INVERTED meanings:
        //   t80n.vhd:1359 (DJNZ)         : IncDecZ <= F_Out(Flag_Z)  (zero)
        //   t80n.vhd:1361-1366 (BC dec)  : IncDecZ <= '1' if ID16/=0 (nonzero)
        // Both feed F.P via t80n.vhd:1284 `F(Flag_P) <= IncDecZ` for I_BC
        // or I_BT instructions (LDI/LDIR/LDIX/LDIRX/.../LDWS).
        //
        // Discriminative impact: an LDWS following DJNZ-taken-branch
        // composed F.P from the wrong polarity. With B=2 entering DJNZ:
        //   pre-fix:  IncDecZ=1 (B=1 != 0) → LDWS F.P=1
        //   post-fix: IncDecZ=0 (B=1 ≠ 0 → F.Z=0) → LDWS F.P=0  (matches VHDL)
        regs_.IncDecZ = (((regs_.BC >> 8) & 0xFF) == 0) ? 1u : 0u;
    }
    if (is_inc_bc || is_dec_bc) {
        // V14-CPU-01 fix (+ V14-CPU-NIT-01 prefix-walk) — see large
        // comment block above the pre-execute classification. After
        // fuse_z80_execute_one(), regs_.BC holds the post-inc/dec value
        // (= ID16 in VHDL). VHDL emits IncDecZ='0' when ID16=0 and '1'
        // otherwise (line 1362-1366). DD/FD-prefixed variants (DD 03,
        // FD 03, DD 0B, FD 0B) reach this branch via the inner-opcode
        // walk (NIT-01); FUSE backs them through the z80_ddfd.c default
        // path, so plain BC++/BC-- happens normally. Note this polarity
        // is the SAME as the BC-block-transfer latch (line 1361-1366
        // covers both — the I_BT block transfers
        // assert their own IncDec_16="1100" and reach this same gate),
        // and OPPOSITE to the DJNZ latch (line 1359, F_Out(Flag_Z) which
        // is set when result==0).
        regs_.IncDecZ = (regs_.BC != 0) ? 1u : 0u;
    }
    if (magic_fd00) on_magic_breakpoint(pc);   // the instruction's own PC; state is post-FD 00
    return ((cycles > 0) ? cycles : 4) + pre_ts;
}

uint8_t Z80Cpu::last_opcode() const {
    // The first M1 byte of the last execute() that fetched an opcode (execute() stores it in the
    // fetch buffer; no per-slot bookkeeping of its own, which would be paid by every instruction).
    return s_fetch_buf[0];
}

uint8_t Z80Cpu::last_m1_byte(unsigned i) const {
    return i < s_fetch_n ? s_fetch_buf[i] : 0xFF;
}

void Z80Cpu::repeat_halt(uint32_t count, uint32_t each) {
    bind_();
    // The FUSE T-state counter and the R register (low 7 bits count; bit 7 is r7).
    tstates += count * each;
    z80.r = static_cast<libspectrum_word>(z80.r + count);   // a 16-bit counter in the FUSE state; only bits 6:0 are ever read
    execute_serial_ += count;
    // Only R moved: no call into sync_regs_from_fuse(), whose extra caller changed GCC's inlining
    // of it into execute() and cost every instruction of every program (GH #452 round 3).
    regs_.R = static_cast<uint8_t>((z80.r7 & 0x80) | (z80.r & 0x7f));
}

Z80Cpu::LoopState Z80Cpu::capture_loop_state() const {
    bind_();
    LoopState s{};
    s.af = z80.af.w;   s.bc = z80.bc.w;   s.de = z80.de.w;   s.hl = z80.hl.w;
    s.af2 = z80.af_.w; s.bc2 = z80.bc_.w; s.de2 = z80.de_.w; s.hl2 = z80.hl_.w;
    s.ix = z80.ix.w;   s.iy = z80.iy.w;   s.sp = z80.sp.w;   s.pc = z80.pc.w;
    s.memptr = z80.memptr.w;
    s.i = z80.i; s.r7 = z80.r7; s.iff1 = z80.iff1; s.iff2 = z80.iff2; s.im = z80.im; s.q = z80.q;
    s.incdecz = regs_.IncDecZ;
    s.halted = z80.halted != 0;
    // fuse_z80_core.c:135 - the grace applies at the boundary whose T-state count equals the stamp.
    s.ei_grace = static_cast<libspectrum_signed_dword>(tstates) == z80.interrupts_enabled_at;
    s.iff2_read = z80.iff2_read;
    return s;
}

void Z80Cpu::repeat_loop(uint32_t count, uint32_t each, uint32_t slots, uint32_t dr) {
    bind_();
    tstates += count * each;
    z80.r = static_cast<libspectrum_word>(z80.r + count * dr);   // as repeat_halt(): only bits 6:0 are read
    // The serial is advanced for its contract ("incremented on every entry"), but nothing can tell if it is not
    // (a mutation that drops this line survives every row, by this argument): its only readers compare a
    // value recorded inside an execute() with the serial of the call still running (the tape's sync stamp,
    // while a tape plays, which the batch's gates refuse; the device sync stamp of sync_io_devices_to(),
    // whose validity the device cluster clears after every slot) or with the previous slot's (the raster-poll
    // watch, which starts a fresh pass after every batch); none holds a value this advance would make equal.
    execute_serial_ += static_cast<uint64_t>(count) * slots;
    regs_.R = static_cast<uint8_t>((z80.r7 & 0x80) | (z80.r & 0x7f));
}

void Z80Cpu::request_interrupt(uint8_t vector) {
    const int64_t now_ts = static_cast<int64_t>(tstates_ref());
    request_interrupt(vector, now_ts,
                      now_ts + (machine_48_or_p3_ ? 32 : 36));
}

void Z80Cpu::request_interrupt(uint8_t vector, int64_t first_ts, int64_t last_ts) {
    int_pending_ = true;
    int_vector_  = vector;
    int_first_ts_ = first_ts;
    int_last_ts_  = last_ts;
    // V20R-CPU-NIT-02 test observable — monotonic counter; not
    // persisted in save/load (would shift schema layout).
    ++request_interrupt_count_;
}

void Z80Cpu::rebase_interrupt_window(int64_t delta) {
    bind_();
    int_first_ts_ -= delta;
    if (int_last_ts_ != INT64_MAX) int_last_ts_ -= delta;   // open-ended stays so
    // -1 is FUSE's "no EI pending" value (fuse_z80_core.c:120); an EI stamp
    // that the rebase takes below zero is one no boundary can equal again.
    if (z80.interrupts_enabled_at >= 0) {
        const int64_t v = static_cast<int64_t>(z80.interrupts_enabled_at) - delta;
        z80.interrupts_enabled_at =
            static_cast<libspectrum_signed_dword>(v < 0 ? -1 : v);
    }
}

void Z80Cpu::request_nmi() {
    nmi_pending_ = true;
}

// ---------------------------------------------------------------------------
// GH #27 S3 — the ONE field list (design §9.2)
// ---------------------------------------------------------------------------
//
// Block 4 of the byte-identity stream (§17.1), 45 bytes. Declaration order IS
// the stream order and must not be disturbed.
//
// NOT DECLARED, and each for a stated reason:
//
//   * `regs_.IncDecZ` (Pass-9). Adding bytes mid-stream would shift every
//     subsequent subsystem read. The worst-case effect of dropping it at a
//     save/load boundary is a single LDWS reading P=0 instead of its prior
//     value, immediately resynced by the next BC-dec block transfer or DJNZ.
//   * the FUSE T-state counter itself. `Emulator::load_state` re-seeds it at
//     the next frame start rather than restoring it, which is why the three
//     `ser_*` fields below are DELTAS against it (§7.4, §9.5(3)).
//   * `int_last_ts_`, derived on restore from `int_first_ts_` and the machine
//     timing — §9.5(7), a derived field is never written.
//   * `request_interrupt_count_`, a test observable, not machine state.
void Z80Cpu::describe_state(jnext::save::StateDesc& d)
{
    d.u16("af",  regs_.AF);   d.u16("bc",  regs_.BC);
    d.u16("de",  regs_.DE);   d.u16("hl",  regs_.HL);
    d.u16("af2", regs_.AF2);  d.u16("bc2", regs_.BC2);
    d.u16("de2", regs_.DE2);  d.u16("hl2", regs_.HL2);
    d.u16("ix",  regs_.IX);   d.u16("iy",  regs_.IY);
    d.u16("sp",  regs_.SP);   d.u16("pc",  regs_.PC);
    d.u8("i", regs_.I);       d.u8("r", regs_.R);
    d.u8("iff1", regs_.IFF1); d.u8("iff2", regs_.IFF2);
    d.u8("im", regs_.IM);
    d.boolean("halted", regs_.halted);
    // Pass-3 — the hidden WZ/MEMPTR register and the F-assembly shadow Q.
    // Without these, save/load loses the undocumented X/Y flag composition
    // state used by BIT (HL)/(IX+d)/(IY+d) and by SCF/CCF (FUSE consults
    // `last_Q = z80.q` at the start of every opcode and BIT_MEMPTR uses
    // `z80.memptr.b.h` for X/Y composition).
    d.u16("memptr", regs_.MEMPTR);
    d.u8("q", regs_.Q);
    // Pass-4 — FUSE-internal interrupt state that lives ONLY in the global
    // `z80` struct and is not mirrored into Z80Registers.
    //
    //   ei_grace — `interrupts_enabled_at` is a signed T-state stamp set by
    //     EI, gating fuse_z80_interrupt() on the immediately-following
    //     instruction (VHDL t80n.vhd EI semantics: IFF1 takes effect AFTER
    //     the next opcode boundary). GH #265 — the stamp is only ever
    //     compared with the counter for equality at the boundary straight
    //     after the EI, and the counter is re-seeded rather than restored, so
    //     what travels is whether that grace is pending HERE: 0 yes, -1 no.
    //   iff2_read — the vendored core's LD A,I / LD A,R flag. Nothing reads
    //     it any more (the T80N has no LD A,I/R P/V race); it only travels.
    d.i32("ei_grace", ser_ei_grace_);
    d.u8("iff2_read", ser_iff2_read_);
    // Interrupt state.
    d.boolean("nmi_pending", nmi_pending_);
    d.boolean("int_pending", int_pending_);
    d.u8("int_vector", int_vector_);
    // The /INT window's first boundary, in the u32 slot the single-stamp
    // window used, relative to the T-state counter. The exact pair is
    // appended at the end of the Emulator stream ("int_timing", block 31).
    d.u32("int_first_ts_rel", ser_int_first_rel_);
}

void Z80Cpu::marshal_for_describe() const
{
    bind_();
    // §9.5(3) — marshal the three relative values into the scratch the
    // declaration binds. Done HERE and undone in `apply_after_describe`, so the
    // conversion is visible at exactly two places rather than smeared through
    // a declaration that would then have to know which direction it is in.
    ser_ei_grace_ = (z80.interrupts_enabled_at >= 0 &&
                     static_cast<libspectrum_dword>(z80.interrupts_enabled_at) == tstates)
                        ? 0 : -1;
    ser_iff2_read_ = static_cast<uint8_t>(z80.iff2_read ? 1 : 0);
    ser_int_first_rel_ =
        static_cast<uint32_t>(int_first_ts_ - static_cast<int64_t>(tstates));
}

void Z80Cpu::apply_after_describe()
{
    bind_();
    // §9.5(3), the other direction. Push the FUSE-only fields straight into
    // the global z80 struct; sync_fuse_from_regs() does NOT touch them (they
    // have no Z80Registers mirror).
    //
    // GH #265 — 0 means the grace is pending at this boundary: stamp it with
    // the counter as it stands (see marshal_for_describe).
    z80.interrupts_enabled_at =
        (ser_ei_grace_ == 0) ? static_cast<libspectrum_signed_dword>(tstates) : -1;
    z80.iff2_read = (ser_iff2_read_ != 0) ? 1 : 0;
    // The CPU block starts a fresh instruction at its PC; a pending prefix travels in a later block.
    prefix_pending_ = 0;
    // An older snapshot carries only the stamp: its window was the pulse
    // width from there. Emulator::load_state() replaces both from the
    // appended "int_timing" block when the snapshot has one.
    int_first_ts_ = static_cast<int64_t>(static_cast<int32_t>(ser_int_first_rel_)) +
                    static_cast<int64_t>(tstates);
    int_last_ts_  = int_first_ts_ + (machine_48_or_p3_ ? 32 : 36);
    // The FUSE global z80 struct is synced on the next execute() call via
    // sync_fuse_from_regs(regs_) — no explicit sync needed here.
}

void Z80Cpu::save_state(StateWriter& w) const
{
    marshal_for_describe();
    jnext::save::save_via_desc(*this, w, /*machine_level=*/false);
}

void Z80Cpu::load_state(StateReader& r)
{
    jnext::save::load_via_desc(*this, r, /*machine_level=*/false);
    apply_after_describe();
}

// ══════════════════════════════════════════════════════════════════════════
// Contention runtime — wires ContentionModel::contention_tick() into the
// FUSE Z80 read/write/in/out callbacks for VHDL-faithful per-cycle
// contention. Phase-2 wiring 2026-04-26 (TASK-CONTENTION-MODEL-PLAN).
// ══════════════════════════════════════════════════════════════════════════

#include "core/emulator_config.h"

// G53 (2026-05-01) — z80_build_contention_tables() and
// z80_set_page_contended() are retired. The FUSE in-opcode contention
// path now goes through ContentionModel::contention_tick() via the
// CORETEST function overrides at the top of this file (G141). No
// callers remain in the codebase.

void z80_set_ula_counter_origins(int hc_origin, int vc_origin)
{
    s_ula_hc_origin = hc_origin;
    s_ula_vc_origin = vc_origin;
}

void z80_set_contention_runtime(ContentionModel* cm, Mmu* mmu, MachineType machine_type)
{
    s_contention     = cm;
    s_contention_mmu = mmu;
    const auto t = machine_timing(machine_type);
    s_tstates_per_line  = t.tstates_per_line;
    s_tstates_per_frame = t.tstates_per_frame;
    update_frame_geometry_derived();
}

void z80_set_frame_geometry(int tstates_per_line, int tstates_per_frame)
{
    s_tstates_per_line  = tstates_per_line;
    s_tstates_per_frame = tstates_per_frame;
    update_frame_geometry_derived();
}

void z80_set_tstate_divisor(int divisor)
{
    s_tstate_divisor = divisor;
}

int z80_get_tstates_per_line()
{
    return s_tstates_per_line;
}
