#pragma once
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <vector>
#include "ram.h"
#include "rom.h"
#include "cpu/z80_cpu.h"
#include "debug/debug_state.h"
#include "memory/contention.h"   // for MachineType
#include "memory/attribute_mux.h" // G12 — Nirvana-class attribute replay
#include "memory/sram_beam_log.h"  // GH #362 — Layer 2 SRAM beam replay
#include "debug/mem_space.h"     // GH #339 - the type the read arbiter returns (std only)


namespace jnext { namespace save { class StateDesc; } }

class DivMmc;     // forward declaration for overlay
class Multiface;  // forward declaration for MF memory overlay (Wave 1 E)

class Mmu : public MemoryInterface {
public:
    Mmu(Ram& ram, Rom& rom);

    // Reset MMU to power-on state (from VHDL zxnext.vhd).
    //
    // The `hard` flag selects the VHDL reset domain:
    //   * hard=true  — the top-level `reset` signal (`reset <= i_RESET`,
    //                  zxnext.vhd:1730). Clears ALL reset-domain state.
    //   * hard=false — soft reset (tbblue RESET_SOFT / NR 0x02 bit 0).
    //                  Preserves state that is only gated on the hard
    //                  `reset='1'` signal in VHDL — specifically:
    //                    - nr_8c_altrom bits 7:4 (zxnext.vhd:2253-2256)
    //                    - nr_08_contention_disable (zxnext.vhd:4935)
    //                    - port_7ffd_reg / paging lock (zxnext.vhd:3646-3648)
    //                  All FF-based state that VHDL clears on both hard
    //                  and soft reset still clears here (slots, nr_04, L2
    //                  write-enable, bootrom_en overlay, etc.).
    //
    // Callers:
    //   * Emulator::init(cfg, preserve_memory=false)  → reset(true)  [hard]
    //   * Emulator::init(cfg, preserve_memory=true)   → reset(false) [soft]
    void reset(bool hard);
    // Backwards-compatible overload: defaults to hard reset (power-on
    // semantics). Callers that have not yet been threaded through the
    // hard/soft distinction still behave as before.
    void reset() { reset(true); }

    // Set slot to page number; rebuilds fast-dispatch pointer
    void set_page(int slot, uint8_t page);
    // Returns the NR 0x50–0x57 register-visible value. At reset this matches
    // the VHDL zxnext.vhd:4611-4618 defaults (MMU0/MMU1 = 0xFF ROM sentinel).
    uint8_t get_page(int slot) const { return nr_mmu_[slot]; }

    // GH #92 / #391 - 28 MHz SRAM read wait qualifier (see sram_read_wait28_[]
    // member comment for the VHDL derivation, zxnext.vhd:3171-3181).
    // Returns 1 when a CPU memory READ machine cycle at `addr` would incur
    // the one-cycle sram_wait_n stretch at cpu_speed="11", else 0. Resolved
    // in the arbiter's own order (overlays first, slot last, :3029-3131):
    // Multiface and DivMMC always request SRAM; Layer 2 read mapping requests
    // it only on an active page (:3100-3107, :2969-2971); otherwise the slot
    // flag decides. The boot ROM is NOT an arbiter input (bootrom_en only
    // switches cpu_di, :1856), so a boot-ROM read waits as the access
    // beneath it would. Callers gate on cpu_speed==3 BEFORE calling.
    //
    // GH #339: the overlay conditions are route_bits_()'s own, so the wait and
    // the byte name the same source. `fetch` picks the DivMMC view as route_bits_
    // does: true for an M1 opcode fetch (the overlay as the fetch selects it),
    // false for every other read (the overlay after the hold). The boot ROM is
    // deliberately not consulted here (see above), so route() may name the boot
    // ROM where the wait follows the access beneath it.
    inline uint8_t sram_read_wait28(uint16_t addr, bool fetch = false) const {
        if (addr < 0x4000) {
            if (multiface_ && mf_overlay_active_()) return 1;   // :3030-3036
            if (divmmc_ && divmmc_is_active_(fetch)) return 1;  // :3084-3099
        }
        if (l2_read_enable_ && l2_overlay_active_for(addr))     // :3077, :3065
            return l2_mapped_page_active_(addr) ? 1 : 0;        // :3100-3107
        return sram_read_wait28_[addr >> 13];                   // :3124-3131
    }
    // Returns the effective physical page backing `slot` — combines the NR
    // 0x50–0x57 explicit override (nr_mmu_[slot] when != 0xFF) with the
    // legacy-paging dynamic resolution (slots_[slot], kept up to date by
    // map_rom_physical / set_page). Use this for tests/debugger observability
    // of ROM-page-after-port-write scenarios where nr_mmu_ holds the VHDL
    // 0xFF ROM sentinel (zxnext.vhd:4611-4612, 4619-4644) but the resolved
    // physical page still matters. Returns 0xFF for out-of-range slot.
    uint8_t get_effective_page(int slot) const {
        if (slot < 0 || slot > 7) return 0xFF;
        return nr_mmu_[slot] != 0xFF ? nr_mmu_[slot] : slots_[slot];
    }
    bool is_slot_rom(int slot) const { return read_only_[slot]; }

    // ───────── GH #339 - the ONE read arbiter ──────────────────────────────
    //
    // WHAT SUPPLIES a CPU read at `addr` - an opcode fetch included - as a
    // value: the memory (`space`), where in its store (`offset`), and the byte
    // itself (`ptr`, nullptr when nothing answers and the bus floats to 0xFF).
    // Offsets are within the store `MemSpace` documents: 0..0x1FFF for an 8 KB
    // thing, 0..0x3FFF for a 16 KB one (`Rom`, `AltRom`, `Config`).
    //
    // `read()`, `read_m1()`, a debugger's prediction of the next fetch and the
    // instruction-fetch record all come from the SAME function below, in the
    // VHDL's order, so they cannot disagree: before this there was a second copy
    // of the cascade (a bool-valued "is it RAM" mirror of it) and a hand-kept
    // mirror of the M1 hook beside that, and nothing tied them together.
    struct Route {
        jnext::dbg::MemSpace space;        ///< never Kind::Cpu
        uint16_t             offset = 0;   ///< within `space`'s store
        const uint8_t*       ptr    = nullptr;  ///< the byte; nullptr = floating bus
    };

    /// The route of a read at `addr` with the overlays as they are NOW.
    /// Pure: it changes nothing and raises no watchpoint (`read()` does that, on
    /// the result).
    Route route(uint16_t addr) const { return to_route_(route_bits_<true>(addr, false, false)); }

    /// GH #388 (E23-25) - the route of a WRITE at `addr`: the SAME arbiter body
    /// as `route()`, given the access direction (zxnext.vhd:3077 Layer 2 write
    /// enable, :3078 alt ROM, :3154 `sram_rdonly`). `ptr` is where the byte
    /// lands, or nullptr when the write is DROPPED (read-only half, ROM slot,
    /// inactive page, nothing mapped); `space` / `offset` name the target either
    /// way. `write_landed()` is this plus the store. Pure.
    Route write_route(uint16_t addr) const {
        return to_route_(route_bits_<true, true>(addr, false, false));
    }

    /// The route of a read at `addr` with the two overlays an M1 itself can
    /// switch - DivMMC's automap and the Multiface's 0x0066 fetch - given as
    /// they will be for that fetch (`Emulator::predict_fetch()` asks for them).
    /// Same body as `route()`; only the origin of those two answers differs.
    Route route_with(uint16_t addr, bool divmmc_active, bool mf_active) const {
        return to_route_(route_bits_<false>(addr, divmmc_active, mf_active));
    }

    /// What supplied the first opcode byte of the last instruction fetched
    /// (`read_m1()`): `MemSpace::cpu()` - "none recorded" - after construction,
    /// `reset()` and `load_state()` until the next fetch. Pair it with
    /// `Z80Cpu::fetched_opcode_last_execute()`: an accepted INT or NMI and an
    /// intercepted esxdos call fetch nothing, and leave the previous value.
    jnext::dbg::MemSpace last_m1() const { return unpack_space_(last_m1_); }

    // ── G46(b) — VHDL `sram_pre_override` priority arbiter ─────────────
    //
    // Models the per-MREQ priority arbiter at zxnext.vhd:3029-3066. The
    // 3-bit `sram_pre_override` value is bit-encoded `divmmc & layer2 &
    // romcs`; it gates which overlay wins for the current CPU access.
    //
    // jnext only needs the two bits consumed by the DivMMC AUTOMAP path:
    //   bit 2 → fed into `sram_divmmc_automap_en` (zxnext.vhd:3137); the
    //           sole gate on the main automap path (`i_automap_active`).
    //   bit 0 → factor in `sram_divmmc_automap_rom3_en` (zxnext.vhd:3138);
    //           required for the ROM3-conditional automap path (the path
    //           taken by RST traps when NR_B9=$00, which is the standard
    //           NextZXOS supervisor configuration).
    //
    // Returns `mmu_A21_A13(8)`-like "page is in the ROM range" gate —
    // VHDL formula `("0001" + page(7:5))(3)` is true iff the logical
    // MMU page (0..255) is >= 0xE0.
    //
    // Uses `get_page()` (= `nr_mmu_[slot]`) directly rather than
    // `get_effective_page()` because VHDL's `mem_active_page` is the
    // logical MMU register value, NOT the physical SRAM page that
    // `slots_[]` tracks. After legacy port_7FFD/1FFD writes that don't
    // hit the special-paging cases, VHDL leaves MMU0/1 at the 0xFF
    // sentinel (see zxnext.vhd:4641-4646) — exactly what
    // `nr_mmu_[slot]` holds in jnext. Only the NR 0x50-0x57 path and
    // the port_1ffd_special / port_eff7 / profi-mode cases write a
    // non-sentinel value into the MMU register.
    //
    // The arbiter at zxnext.vhd:3037 / :3061 uses `mmu_A21_A13(8)` to
    // decide whether the slot is RAM-routed (bit=0) or ROM/floating-bus
    // (bit=1); this helper returns the bit=1 condition.
    bool slot_in_rom_area(int slot) const {
        if (slot < 0 || slot > 7) return false;
        return get_page(slot) >= 0xE0;
    }

    // VHDL `sram_pre_override(2)` — DivMMC overlay priority bit. Per
    // zxnext.vhd:3029-3066, this is high whenever the CPU access is in
    // slot 0 or 1 (cpu_a(15:14)="00") AND no Multiface override owns the
    // window (mf_mem_en=0). All four sub-branches of the slot-0/1 case
    // (MF=1 → "000"; mmu_A21_A13(8)=0 → "110"; config_mode → "110";
    // else → "111") set bit 2 according to that single rule.
    bool sram_pre_override_divmmc_eligible(uint16_t pc, bool mf_active) const {
        if (pc >= 0x4000) return false;   // VHDL :3029 — must be slot 0/1
        if (mf_active)   return false;    // VHDL :3030 — MF wins, override="000"
        return true;                      // VHDL :3037,3044,3051 — bit 2 high
    }

    // VHDL `sram_pre_override(0)` — ROMCS priority bit. Per
    // zxnext.vhd:3057, only the "normal ROM mode" final-else branch sets
    // bit 0 high. That branch is taken iff:
    //   * cpu_a(15:14)="00"        (slot 0/1)
    //   * mf_mem_en=0              (no MF)
    //   * mmu_A21_A13(8)=1         (effective page >= 0xE0 → ROM area)
    //   * nr_03_config_mode=0      (config_mode is OFF)
    // Used in the ROM3-conditional AUTOMAP gate (zxnext.vhd:3138) to
    // suppress the AUTOMAP fire when the supervisor is in config_mode
    // (i.e. routing slot 0/1 to RAM via NR 0x04) — which was the missing
    // gate in jnext that caused the G46(b) NextZXOS boot loop.
    bool sram_pre_override_romcs_priority(uint16_t pc, bool mf_active,
                                          bool nr_03_config_mode_v) const {
        if (!sram_pre_override_divmmc_eligible(pc, mf_active)) return false;
        const int slot = pc >> 13;
        if (!slot_in_rom_area(slot)) return false;   // VHDL :3037 → "110"
        if (nr_03_config_mode_v)     return false;   // VHDL :3044 → "110"
        return true;                                 // VHDL :3057 → "111"
    }

    // Boot ROM overlay — highest priority at 0x0000-0x3FFF when enabled.
    // Matches VHDL bootrom_en signal: enabled at power-on, disabled by NextREG 0x03.
    //
    // VHDL zxnext.vhd:1856 gates the overlay on cpu_a(15:14)='00' (full
    // 16 KB at 0x0000-0x3FFF). VHDL:3199-3204 wires the bootrom entity
    // to cpu_a(12:0) — 13 bits, exactly 8 KB span — so the upper 8 KB
    // mirrors the lower 8 KB through the gate window. The read path
    // implements both: gate `addr < 0x4000`, then index `addr & 0x1FFF`.
    //
    // VHDL hardwires the ROM size to 8 KB. Wrong-sized blobs are not
    // real-hardware-faithful: set_boot_rom() always materialises an 8 KB
    // internal buffer (zero-padded for short blobs, truncated for long
    // blobs) and emits a diagnostic. (G140, G157)
    void set_boot_rom(const uint8_t* data, size_t size);
    void set_boot_rom_enabled(bool en) { boot_rom_en_ = en; }
    bool boot_rom_enabled() const { return boot_rom_en_; }

    // VHDL nr_03_config_mode + nr_04_romram_bank mirror.
    // When config_mode=1, CPU accesses to 0x0000-0x3FFF on ROM-mapped slots
    // route to SRAM at `(nr_04_romram_bank << 1) | slot` (8 KB pages) instead
    // of the normal ROM serving path. See zxnext.vhd:3044-3050. Writes are
    // permitted through this path (sram_pre_rdonly<='0' at line 3049) — this
    // is how tbblue.fw's load_roms() populates the Spectrum/DivMMC/MF ROMs
    // in SRAM before triggering RESET_SOFT.
    //
    // Priority per VHDL SRAM arbiter (zxnext.vhd:3084-3132). The config_mode
    // branch at line 3050 sets sram_pre_override="110" — DivMMC (bit 2) and
    // Layer 2 (bit 1) overrides stay enabled. The arbiter then picks, in
    // order:
    //   Boot ROM overlay (upstream of the SRAM arbiter, wins over all)
    //   > MF overlay / MMU-RAM slot (pre-arbiter at lines 3029-3043)
    //   > DivMMC ROM/RAM    (arbiter line 3084, 3092)
    //   > Layer 2 write-map (arbiter line 3100)
    //   > ROMCS / Altrom    (arbiter line 3108, 3116)
    //   > sram_pre_A21_A13  (arbiter line 3124 — this is the config_mode or
    //                        normal sram_rom fallthrough)
    // So the C++ hot path checks DivMMC and Layer 2 BEFORE falling into the
    // config_mode routing for ROM slots.
    void set_config_mode(bool enabled) { config_mode_ = enabled; }
    // GH #195 review: this mirror had no reader either, so the SURVIVING
    // resync in Emulator::init() was as unassertable as the deleted one —
    // worse, since this one is load-bearing (the two config_mode mirrors have
    // DIFFERENT power-on defaults: NextReg true per zxnext.vhd:1102, Mmu false
    // below). RSTD-04-05 uses this to pin it.
    bool config_mode() const { return config_mode_; }
    void set_nr_04_romram_bank(uint8_t v) { nr_04_romram_bank_ = v; }
    // GH #195: the mirror had no reader, so the only way to assert it was a
    // bare-Mmu fixture (mmu_test MMU-CFG-05..MMU-CFG-07 / CFG-08..12) — the Emulator tier was blind to
    // whether the NR 0x04 write handler actually reaches it. Rows
    // RSTD-04-03/04 use this to pin the two mirrors in agreement.
    uint8_t nr_04_romram_bank() const { return nr_04_romram_bank_; }

    // Enable VHDL-faithful ROM-in-SRAM serving: ROM-mapped slots read from
    // ram_.page_ptr(rom_page) instead of rom_.page_ptr(). Matches zxnext.vhd:
    // 3052 sram_pre_A21_A13 <= "000000" & sram_rom & cpu_a(13). sram_rom is
    // 2 bits, so the address spans SRAM pages 0..7 (4 × 16 KB ROM banks, the
    // same 64 KB that tbblue's Rom object holds). Called by Emulator::init()
    // for the Next machine AFTER copying rom_ content into ram_ pages 0..7.
    // With this enabled, tbblue.fw's load_roms() writes via config_mode
    // routing and subsequent normal-mode ROM reads both hit the same SRAM
    // pages, which is what makes NextZXOS boot after RESET_SOFT.
    // Default false: 48K/128K/+3/Pentagon keep serving ROM from rom_.
    void set_rom_in_sram(bool en);
    bool rom_in_sram() const { return rom_in_sram_; }

    // DivMMC memory overlay — set by Emulator when DivMMC is initialized.
    // Kept as raw pointer for zero-overhead hot path.
    void set_divmmc(DivMmc* d) { divmmc_ = d; }

    // Multiface memory overlay (Wave 1 E) — non-owning pointer wired by
    // Emulator after constructing the Multiface peripheral. The overlay
    // sits between the boot-ROM check and the DivMMC check in the read/
    // write cascade, matching VHDL zxnext.vhd:2937-2945 priority cascade
    // (0. bootrom 1. multiface 2. divmmc ...). Activation is gated on
    // multiface_->is_mem_active() (= mf_enable_eff = mf_enable OR fetch_66
    // per multiface.vhd:186) and the cpu_a(15:14)="00" window.
    void set_multiface(Multiface* m) { multiface_ = m; }

    // Debugger state — set by Emulator for data breakpoint checking.
    //
    // The eight watchpoint sites below all open with the SAME gate, in the
    // same order: null pointer, then DebugState::watchpoints_live(), then
    // — GH #276 §6.1 — rd/wr_watch_armed(addr), the per-8 KB-slot mask byte
    // that replaced has_any_watchpoints(); the per-address scan and the
    // CAP-EVT latch are behind it, out of line in watch_read_/watch_write_.
    //
    // The mask is STRICTLY NARROWER than the bool it replaced: it covers the
    // legacy watchpoints AND the `Mem` subscriptions, and an armed watch in
    // slot 3 no longer makes every access in the other seven slots call the
    // scan. Same answer, fewer calls; measured as noise with nothing armed
    // (§6.3 row P1U).
    //
    // watchpoints_live() rather than armed() because read() is not only the
    // CPU's read: the Watches, Memory, Stack and Disassembly panels
    // all inspect guest memory through it, and so do the snapshot savers and
    // the doc-screenshot tool. It is false unless the Emulator has declared
    // that it is EXECUTING (DebugState::GuestExecutionScope), so an
    // inspection read cannot raise the latch however it reaches this function.
    void set_debug_state(DebugState* ds) { debug_state_ = ds; }

    // Hot-path memory access (inline for performance)
    //
    // GH #339: a read is `route()` - the ONE arbiter, in the VHDL's order
    // (zxnext.vhd:2937-2945: boot ROM, Multiface, DivMMC, Layer 2, MMU, config,
    // ROM) - followed by ONE side-effect tail for every source. Before, each of
    // the six overlay arms returned on its own with its own copy of the
    // data-breakpoint gate, and only the final RAM/ROM arm captured the +3
    // floating-bus latch: an overlay read over a contended page missed it, and
    // the boot-ROM and floating-bus reads missed the READ watchpoint.
    inline uint8_t read(uint16_t addr) override {
        return finish_read_<kCovRead>(addr, route_bits_<true>(addr, false, false));
    }

    // The instruction fetch (M1) of Z80Cpu::execute(): `read()`, and it records
    // what supplied the byte. The record is the ground truth for the fetch
    // identity - a prediction made before the instruction can only be compared
    // with it, never stand in for it (GH #339 D1). One load and one store more
    // than `read()`; the CPU's other bus cycles stay on `read()`.
    // A fetch-side read that is not the first byte: a prefix's inner opcode
    // and the core's own re-read of the opcode. Same view as read_m1() - the
    // overlay as the M1 selected it, not as it stands for the bus cycles
    // after it (the DivMMC's `hold`, see DivMmc::is_active_after_fetch()) -
    // and no record.
    uint8_t read_fetch(uint16_t addr) override {
        return finish_read_<kCovNone>(addr, route_bits_<true>(addr, false, false, /*fetch=*/true));
    }

    uint8_t read_m1(uint16_t addr) override {
        const RouteBits r = route_bits_<true>(addr, false, false, /*fetch=*/true);
        last_m1_ = r.space;
        return finish_read_<kCovExec>(addr, r);
    }

    /// F1 (GH #276 §4.2 INS-02) — a NON-PERTURBING read of the live CPU map.
    ///
    /// `read()` above is the GUEST's read and has two side effects: it captures
    /// the byte into the +3 floating-bus latch on every contended access (VHDL
    /// zxnext.vhd:4498-4509) and it raises the data-breakpoint latch on a READ
    /// watchpoint. A debugger `peek` must do neither — §4.2 makes observation
    /// side-effect free BY CONTRACT, not by the caller's discipline: a script
    /// handler runs INSIDE `GuestExecutionScope`, where `watchpoints_live()` is
    /// true, so "the panel is outside execution anyway" is not the whole story.
    ///
    /// It wraps `read()` rather than duplicating it — one body, so the overlay
    /// arbitration (boot ROM, Multiface, DivMMC, Layer 2, alt-ROM, config mode)
    /// can never drift between the two. `InspectionScope` is the project's own
    /// idiom for "this block is the DEBUGGER looking" and drops
    /// `watchpoints_live()` for the duration, RAII so no path out can leave it
    /// set; the floating-bus byte is saved and put back, which is what makes an
    /// F1 sweep in +3 mode invisible (`debugger_backend_test` INS-F1-01).
    ///
    /// NOT `const`: it restores state that `read()` may have written, and
    /// `read()` is not const. A const overload would have to be a second copy
    /// of the arbitration, which is precisely what this avoids.
    inline uint8_t peek(uint16_t addr) {
        const uint8_t saved_fb = p3_floating_bus_dat_;
        const uint8_t saved_sram = sram_a_dat_;
        uint8_t val;
        if (debug_state_) {
            DebugState::InspectionScope scope(*debug_state_);
            val = read(addr);
        } else {
            val = read(addr);
        }
        p3_floating_bus_dat_ = saved_fb;
        sram_a_dat_ = saved_sram;
        return val;
    }

    inline void write(uint16_t addr, uint8_t val) override { (void)write_landed(addr, val); }

    // GH #281 (F1) — `write()` itself, reporting its own routing decision:
    // true when the byte LANDED somewhere the CPU's write reaches — plain RAM,
    // an overlay's RAM (Multiface, DivMMC, Layer 2 write-over), the alt-ROM or
    // config-mode SRAM — and false when it was DROPPED as read-only (ROM, the
    // Multiface / DivMMC ROM halves, an inactive Layer 2 SRAM page, an unmapped
    // slot). The ONE copy of the routing: `write()` is this with the answer
    // discarded, and the debugger's `poke(Cpu)` counts what landed from it
    // rather than re-deriving the overlay rules. Forced inline so the guest's
    // hot write path is exactly the code it was.
    [[gnu::always_inline]] inline bool write_landed(uint16_t addr, uint8_t val) {
        // GH #388 (E23-25): the write is routed by the SAME arbiter body as the
        // read (route_bits_, given the direction), then this function is only
        // the gate, the floating-bus latch and the store by the kind it names.
        // `r.ptr == nullptr` is a DROPPED write (the VHDL's `sram_rdonly` or not
        // `sram_active`, zxnext.vhd:3154). The route is pure, so computing it
        // before the watch changes nothing the watch can see.
        const RouteBits r = route_bits_<true, true>(addr, false, false);
        if (debug_state_ && debug_state_->mem_gate_live()) [[unlikely]] {
            // Memory coverage: a write that LANDED, at the space the route names.
            if (jnext::dbg::MemCoverage* c = debug_state_->mem_coverage_live()) [[unlikely]] {
                cov_note_(c, addr, kCovWrite);
            }
            // Check data breakpoints (only when breakpoints are armed and watchpoints exist).
            // BEFORE the store: the watch peeks the previous byte.
            if (debug_state_->watchpoints_live() && debug_state_->wr_watch_armed(addr)) {
                watch_write_(addr, val);
            }
        }
        // VHDL zxnext.vhd:4498-4509 - p3_floating_bus_dat captures cpu_do on
        // every contended memory WRITE cycle (mem_contend='1' AND
        // cpu_mreq_n='0' AND cpu_wr_n='0'), whatever the write goes to: the
        // process sits on the MREQ cycle, not on the SRAM arbiter. GH #339 (R1):
        // an overlay write (Layer 2 write-over, DivMMC or Multiface RAM, alt-ROM
        // or config SRAM) and a write the arbiter DROPPED (a ROM half) over a
        // contended page move it too. mem_contend keys on the MMU page of the slot
        // alone (:4489-4493, see mem_contend_for_), so it is asked once, here.
        if (mem_contend_for_(addr)) {
            p3_floating_bus_dat_ = val;
        }
        if (!r.ptr) return false;
        uint8_t* const p = const_cast<uint8_t*>(r.ptr);   // a write route's ptr is the store's byte
        switch (static_cast<jnext::dbg::MemSpace::Kind>(r.space & 0xFFFF)) {
            case jnext::dbg::MemSpace::Kind::Page: {
                sram_log_write_(p, val);
                *p = val;
                // (The p3_floating_bus_dat capture for this write is above.)
                // G12-MUX-03 / GH #305 - ULA-VRAM beam replay recorder. Always on,
                // no arm/gate. Keys off `slots_[slot]`, the logical MMU page, which
                // is identical for both backing stores (plain ram_ pages 0x0A/0x0B/
                // 0x0E on standalone 48K/128K/+3, the dedicated bank5_vram_/
                // bank7_bram_ buffers on Next machines -- see rebuild_ptr()); `p`
                // already points at whichever buffer backs it.
                //
                // It records every byte any display layer fetches from VRAM
                // (attribute_mux.h): all of bank 5 (pages 0x0A and 0x0B) and of the
                // bank 7 BRAM (page 0x0E). That is the ULA screen planes, and since
                // GH #362 also the tilemap (map and tile definitions anywhere in
                // bank 5 or the bank 7 BRAM) and LoRes. Cost: a page compare and
                // one log append per write that lands there.
                attr_mux_record_(slots_[addr >> 13], addr & 0x1FFF, val);
                return true;
            }
            case jnext::dbg::MemSpace::Kind::Layer2:
            case jnext::dbg::MemSpace::Kind::AltRom:
            case jnext::dbg::MemSpace::Kind::Config:
                sram_log_write_(p, val);
                *p = val;
                return true;
            case jnext::dbg::MemSpace::Kind::MultifaceRam:
            case jnext::dbg::MemSpace::Kind::DivMmcRam:
                *p = val;   // the peripheral's own RAM, not the SRAM: no log, no mux
                return true;
            default:
                return false;   // a kind a write never lands in (ROM halves, floating)
        }
    }

    // ── G12 — Nirvana-class attribute-mux public API ───────────────────
    //
    // Mirrors the established per-scanline change-log pattern already
    // used by PaletteManager / Layer2 / Sprites / Ula (scroll, palsel) —
    // see attribute_mux.h for the full VHDL-cited rationale. Called from
    // Emulator::run_frame (start_frame), Emulator::on_scanline
    // (set_current_line), and Renderer::render_frame (rewind_to_baseline
    // / apply_line per row / flush_remaining), exactly like those
    // siblings.

    /// Call once per frame, before any CPU execution. Snapshots the
    /// bank-5 / bank-7 VRAM bytes as this frame's baseline and resets
    /// the per-frame change log. Always-on — no arm/gate (removed Task 8
    /// Nirvana round 3; see Mmu::write()'s G12-MUX-03 comment for why).
    ///
    /// `hc_origin` (round 4, column-accurate resolution) is
    /// `VideoTiming::ula_prefetch_origin_hc()` for the active machine —
    /// see attribute_mux.h's fetch-instant table.
    /// Emulator::begin_new_frame() passes it explicitly; the default (0)
    /// exists only so bare-Mmu test fixtures that call this directly
    /// keep compiling and keep resolving on line alone (see
    /// AttributeMux::start_frame()'s doc comment).
    void attr_mux_start_frame(int hc_origin = 0, int vblank_top = 0) {
        attr_mux_vblank_top_ = vblank_top;
        attr_mux5_.start_frame(bank5_vram_baseline_ptr(), hc_origin,
                               AttributeMux::kBank5Bytes);
        attr_mux7_.start_frame(bank7_vram_baseline_ptr(), hc_origin,
                               AttributeMux::kBank7Bytes);
        // The Layer 2 SRAM log restarts with the VRAM mux, disarmed
        // (sram_log_arm(), GH #362).
        sram_base_ = ram_.page_ptr(0);
        // Layer 2 cannot fetch above 2 MB (layer2.vhd:172-184), so neither is it logged.
        sram_size_ = std::min<size_t>(ram_.size(), 0x200000);
        sram_log_.start_frame(hc_origin, static_cast<uint32_t>(sram_size_));
    }

    /// Start logging SRAM writes for Layer 2's beam-time fetch (sram_beam_log.h).
    /// The emulator calls it when Layer 2 is enabled at frame start and when
    /// it becomes enabled mid-frame; the log then records until the frame ends.
    void sram_log_arm() { sram_log_.arm(); }
    const SramBeamLog& sram_log() const { return sram_log_; }
    /// Machine re-initialisation: the log is off and its memory freed until the
    /// next attr_mux_start_frame() (a loader's writes before frame 1 are not logged).
    void sram_log_stop() { sram_log_.stop(); }

    /// Log a store made straight into the backing byte of logical page `page`
    /// (offset `off`, at `dest`) that does not go through write(): the
    /// debugger's poke(Page), i.e. a script's `set phys[]`. It is not a
    /// CPU-mapped write, but the beam replays must see it like any other
    /// (coarse tag). Call BEFORE the store, as the SRAM log keeps the byte it
    /// overwrites. GH #362.
    void log_page_store(uint8_t page, uint16_t off, const uint8_t* dest, uint8_t val) {
        sram_log_write_(dest, val);
        attr_mux_record_(page, off, val);
    }

    /// zxnDDMA physical access (GH #630, ZXNDDMA-INTERIM-REQUIREMENTS DDMA-P-01..-P-04):
    /// `phys` is the DMA's 22-bit SRAM address, no MMU. A Next machine's `ram_` IS the
    /// SRAM, addressed as the VHDL sram_addr (ROMs and DivMMC/Multiface/alt ROM below
    /// 0x40000, RAM page n at 0x40000 + n * 0x2000), wrapped at the board's SRAM size
    /// (2 MB on issues 2 and 4, which leave SRAM address bit 21 unconnected,
    /// zxnext_top_issue2.vhd:1283, :2432, zxnext_top_issue4.vhd:2322; 4 MB on issue 5,
    /// zxnext.vhd:1644-1658). The bank 5 /
    /// bank 7 BRAMs are separate buffers there, so these never touch them (DDMA-P-03).
    /// No write protection (OP-11). A write is logged BEFORE the store so Layer 2's beam
    /// replay sees it (sram_beam_log.h writers list).
    uint8_t phys_read(uint32_t phys) const {
        const uint32_t a = phys & static_cast<uint32_t>(ram_.size() - 1);   // a power of two
        if (rom_in_sram_) {
            const uint8_t* p = ram_.page_ptr(static_cast<uint16_t>(a >> 13));
            return p ? p[a & 0x1FFF] : 0xFF;
        }
        // KNOWN DIVERGENCE: the other machine models keep ROM, DivMMC and Multiface
        // outside `ram_`, so SRAM below 0x40000 does not exist there.
        if (a < 0x40000) return 0xFF;
        const uint8_t* p = ram_.page_ptr(static_cast<uint16_t>((a >> 13) - 0x20));
        return p ? p[a & 0x1FFF] : 0xFF;
    }
    void phys_write(uint32_t phys, uint8_t val) {
        const uint32_t a = phys & static_cast<uint32_t>(ram_.size() - 1);   // a power of two
        if (rom_in_sram_) {
            uint8_t* p = ram_.page_ptr(static_cast<uint16_t>(a >> 13));
            if (!p) return;
            p += a & 0x1FFF;
            sram_log_write_(p, val);        // no attr_mux_record_: BRAM is not reached
            *p = val;
            return;
        }
        if (a < 0x40000) return;            // KNOWN DIVERGENCE (see phys_read)
        // 16 bits: above 2 MB a page is past 0xFF and is neither screen nor Layer 2 memory.
        const uint16_t page = static_cast<uint16_t>((a >> 13) - 0x20);
        uint8_t* p = ram_.page_ptr(page);
        if (!p) return;
        p += a & 0x1FFF;
        if (page <= 0xFF)                   // bank 5/7 ARE plain RAM here
            log_page_store(static_cast<uint8_t>(page), static_cast<uint16_t>(a & 0x1FFF), p, val);
        *p = val;
    }

    /// True beam position at the exact T-state the write lands on the bus,
    /// as derived from the FUSE T-state counter in fuse_z80_writebyte().
    /// `vc` is raw scanline (frame-relative); it is converted to the same
    /// framebuffer-row space every per-scanline change log is tagged in.
    ///
    /// It describes the ONE write that follows and nothing after it: the CPU
    /// calls attr_mux_end_write() once that write is done. The coarse
    /// (`attr_mux_current_line_`, `attr_mux_current_hc_`) pair is untouched,
    /// so it stays what every non-CPU writer is tagged with (GH #278 WP4d).
    void attr_mux_set_write_pos(int vc, int hc) {
        const int fb_row = vc - attr_mux_vblank_top_;
        // A write before framebuffer row 0 (raw lines 0..vblank_top-1) is
        // tagged (line 0, hc 0): it physically precedes every row-0 fetch,
        // and keeping its real hc would hide it from a fetch at a smaller hc
        // (the tilemap and the wide Layer 2 modes fetch on row 0 before
        // hc 100; the ULA never fetches on rows 0..31). GH #362.
        attr_mux_write_hc_ = (hc < 0 || fb_row < 0) ? 0 : static_cast<uint16_t>(hc);
        attr_mux_write_line_ = (fb_row < 0) ? 0 : static_cast<uint16_t>(fb_row);
        attr_mux_write_pos_valid_ = true;
    }

    /// End the position attr_mux_set_write_pos() gave: the write it described
    /// has happened. Without this a CPU write to any address other than the
    /// screen left its position standing, and the next DMA, loader or
    /// debugger write to the screen was tagged with it — a transfer at line
    /// 150 recoloured the cell from the line of a CALL's push at line 20
    /// (mmu_integration_test G12-TAG-01..03).
    void attr_mux_end_write() { attr_mux_write_pos_valid_ = false; }

    /// Update the scanline tag attached to subsequent screen (VRAM) writes.
    /// `line` is framebuffer-row space (0..FB_HEIGHT-1), matching the
    /// tag Emulator::on_scanline already computes for every sibling
    /// per-scanline log (palette_, layer2_, sprites_, ula scroll/palsel).
    void attr_mux_set_current_line(int line) {
        attr_mux_current_line_ = (line < 0) ? 0 : static_cast<uint16_t>(line);
    }

    /// Update the horizontal (7 MHz pixel-tick) position tag attached to
    /// subsequent NON-CPU screen writes (round 4, column-accurate
    /// resolution). Production never sets it, so those writes resolve on
    /// the line alone (hc 0); a CPU write carries its own hc through
    /// attr_mux_set_write_pos(). Bare-Mmu test fixtures call this directly
    /// to exercise column gating without a real CPU.
    void attr_mux_set_current_hc(int hc) {
        attr_mux_current_hc_ = (hc < 0) ? 0 : static_cast<uint16_t>(hc);
    }

    /// Rewind both VRAM banks' replay to this frame's baseline. Call once
    /// before the per-row render loop.
    void attr_mux_rewind_to_baseline() {
        attr_mux5_.rewind_to_baseline();
        attr_mux7_.rewind_to_baseline();
        sram_log_.rewind_to_baseline();
    }

    /// Set the scanline the VRAM replay of both banks resolves against.
    /// Call once per rendered row, before that row is rendered.
    void attr_mux_apply_line(int line) {
        attr_mux5_.apply_changes_for_line(line);
        attr_mux7_.apply_changes_for_line(line);
        sram_log_.apply_changes_for_line(line);
    }

    /// Drain any remaining log entries (e.g. tagged past FB_HEIGHT) so
    /// they aren't lost before the next attr_mux_start_frame().
    void attr_mux_flush_remaining() {
        attr_mux5_.flush_remaining_changes();
        attr_mux7_.flush_remaining_changes();
    }

    const AttributeMux& attr_mux5() const { return attr_mux5_; }
    const AttributeMux& attr_mux7() const { return attr_mux7_; }

    // Apply 128K banking: port 0x7FFD value maps slots 0/1/6/7
    void map_128k_bank(uint8_t port_7ffd);

    // ---------------------------------------------------------------
    // Port 0xDFFD — Profi / Next extended paging (extra bank bits)
    // ---------------------------------------------------------------
    // VHDL zxnext.vhd:3683-3708 stores cpu_do(4:0) into port_dffd_reg and
    // cpu_do(6) into a separate port_dffd_reg_6 signal. The write is
    // gated by `port_7ffd_locked='0' OR nr_8f_mapping_mode_profi='1'`
    // (VHDL:3691). The register feeds port_7ffd_bank composition at
    // zxnext.vhd:3763-3766:
    //   bank(2:0) = port_7ffd_reg(2:0)      [primary 3 bits of bank]
    //   bank(4:3) = port_dffd_reg(1:0)      [non-Pentagon]
    //   bank(5)   = port_dffd_reg(2)        [non-Pentagon]
    //   bank(6)   = port_dffd_reg(3)        [non-Pentagon, non-Profi]
    // Bit 4 is the Profi mapping-mode DFFD override — VHDL:3797 forces
    // nr_8f_mapping_mode_profi='0' unconditionally in the synthesizable
    // build, so bit 4 is stored but has no downstream effect in JNEXT.
    //
    // On each write the composed bank feeds MMU6/MMU7 via the shared
    // port_memory_change_dly path (VHDL:4619-4682). We mirror that by
    // re-running the bank composition at the end of write_port_dffd so
    // the MMU register view reflects the new extra bits immediately.
    //
    // Decode: VHDL:2596 port_dffd <= A15:12="1101" AND port_fd (A1:0="01").
    // Registered in Emulator::init under mask 0xF003 / match 0xD001.
    void write_port_dffd(uint8_t v);
    // Observable on port_dffd_reg (bits 4:0). Used by tests to verify the
    // 5-bit storage + lock-gating contract. Bit 4 stores the Profi override,
    // bits 0..3 feed the bank composition.
    uint8_t port_dffd_reg() const { return port_dffd_reg_; }
    // VHDL zxnext.vhd:877 declares a separate `port_dffd_reg_6` flip-flop
    // outside the 5-bit port_dffd_reg vector. The write process at
    // zxnext.vhd:3694 latches `cpu_do(6)` into it on every (gated) port
    // 0xDFFD write; the only consumer is the Multiface +3 read-mux at
    // zxnext.vhd:4314 which composes `'0' & port_dffd_reg_6 & '0' &
    // port_dffd_reg` for the MF DFFD readback. Stored here so the future
    // Multiface plumbing can read it back without owning the port.
    bool port_dffd_reg_6() const { return port_dffd_reg_6_; }

    // ---------------------------------------------------------------
    // Port 0xEFF7 — Pentagon-1024 disable / RAM-at-0x0000
    // ---------------------------------------------------------------
    // VHDL zxnext.vhd:3774-3785 stores cpu_do(2) into port_eff7_reg_2 and
    // cpu_do(3) into port_eff7_reg_3 on each port_eff7_wr pulse. Both
    // flags are cleared on `reset='1'` (VHDL:3778-3779).
    //
    // Effects:
    //   * port_eff7_reg_3 (bit 3): on the next paging-register change,
    //     force RAM-at-0x0000 — MMU0=0x00, MMU1=0x01 — instead of the
    //     default MMU0=MMU1=0xFF ROM sentinel (VHDL:4636-4644).
    //   * port_eff7_reg_2 (bit 2): when NR 0x8F mapping mode = Pentagon-1024
    //     (nr_8f_mapping_mode="11"), EFF7(2)=1 disables the 1024K extension
    //     (nr_8f_mapping_mode_pentagon_1024_en = '0', VHDL:3801). The
    //     pentagon_1024_en signal in turn feeds the lock-override at
    //     VHDL:3769 — EFF7(2)=1 prevents the override from firing.
    //     NR 0x8F handling is not on the Mmu surface (Branch B owns it);
    //     storing the bit here is enough for Branch B to compose the gate.
    //
    // Decode: VHDL:2604 port_eff7 <= A15:12="1110" AND port_f7_lsb=(A7:0="F7").
    // A14:13 are don't-care, so the decode spans 0xE0F7..0xEFF7 — the
    // canonical documented address is 0xEFF7.
    // Registered in Emulator::init under mask 0xF0FF / match 0xE0F7.
    void write_port_eff7(uint8_t v);
    // Observable on the stored 2-bit state — used by tests and by Branch B's
    // NR 0x8F handler to gate Pentagon-1024 mode.
    bool port_eff7_ram_at_0000() const { return port_eff7_reg_3_; }  // bit 3
    bool port_eff7_disable_p1024() const { return port_eff7_reg_2_; } // bit 2

    // ---------------------------------------------------------------
    // NR 0x8F — Mapping Mode (Pentagon-128/512/1024)
    // ---------------------------------------------------------------
    // VHDL zxnext.vhd:3787-3794, 3798-3801. Stores the 2-bit
    // nr_8f_mapping_mode.
    //   00 = standard (default)
    //   01 = reserved (profi in source, forced off at line 3797)
    //   10 = Pentagon 512K
    //   11 = Pentagon 1024K
    //
    // In Pentagon modes the port_7ffd_bank composition at VHDL:3764-3766
    // uses 7FFD(7:6) for bank(4:3) (instead of DFFD(1:0)), forces bank(6)
    // to 0, and — in Pentagon-1024 mode when EFF7(2)=0 — promotes 7FFD(5)
    // from the paging-lock bit into bank(5). The Pentagon-1024 gate also
    // overrides port_7ffd_locked via VHDL:3769.
    //
    // Reset semantics (VHDL fidelity): VHDL declares
    //   signal nr_8f_mapping_mode : std_logic_vector(1 downto 0) := (others => '0');
    // with NO reset process — the write at line 3790-3792 only fires on
    // nr_8f_we=1. That means neither hard nor soft reset clears the value;
    // the default-init '00' is the FPGA-configuration-time initial state
    // (equivalent to power-on, modelled here by the default member
    // initializer). reset(bool) leaves nr_8f_mode_ alone.
    void write_nr_8f(uint8_t v);
    // Observable on the 2-bit stored value. Tests and internal composition
    // both consume it.
    uint8_t nr_8f_mode() const { return nr_8f_mode_; }

    // Derived gates matching VHDL:3798-3801 exactly.
    //   pentagon (3798): mode=="10" OR pentagon_1024_en
    //   pentagon_1024   (3799): mode=="11"
    //   pentagon_1024_en(3801): pentagon_1024 AND NOT port_eff7_reg_2
    bool pentagon_1024_en() const {
        return (nr_8f_mode_ == 0x03) && !port_eff7_reg_2_;
    }
    bool pentagon_en() const {
        return (nr_8f_mode_ == 0x02) || pentagon_1024_en();
    }

    // Effective lock state from VHDL:3769. Pentagon-1024-en overrides the
    // 7FFD(5) lock (drops port_7ffd_locked to 0). Profi branch is always
    // false in JNEXT (VHDL:3797). Returned value controls the write gates
    // in map_128k_bank / map_plus3_bank / write_port_dffd.
    bool effective_paging_locked() const {
        return paging_locked_ && !pentagon_1024_en();
    }

    // ---------------------------------------------------------------
    // NR 0x8E — Unified paging (write-only, read-back re-composed)
    // ---------------------------------------------------------------
    // VHDL zxnext.vhd:3662-3671 (port_7ffd_reg updates),
    //      zxnext.vhd:3696-3704 (port_dffd_reg updates),
    //      zxnext.vhd:3726-3735 (port_1ffd_reg updates),
    //      zxnext.vhd:6158-6159 (read-back composition).
    //
    // Write layout (nr_wr_dat):
    //   bit 7 → port_dffd_reg(0)   [when bit 3 = 1; also port_dffd_reg(2:1)="00"]
    //   bit 6 → port_7ffd_reg(2)   [when bit 3 = 1]
    //   bit 5 → port_7ffd_reg(1)   [when bit 3 = 1]
    //   bit 4 → port_7ffd_reg(0)   [when bit 3 = 1]
    //   bit 3 = "bank select" mode enable. When 1, writes the RAM-bank
    //           fields above, clears port_dffd_reg(3) (non-Profi), and
    //           zeroes port_dffd_reg(2:1) via the "00" prefix.
    //   bit 2 → port_1ffd_reg(0) (special mode enable). Also gates
    //           port_7ffd_reg(4) update: when bit 2 = 0, 7FFD(4) ← bit 0.
    //           When bit 2 = 1, 7FFD(4) is preserved.
    //   bit 1 → port_1ffd_reg(2)  (ROM-high bit)
    //   bit 0 → port_1ffd_reg(1)  (+3 config bit). Also → 7FFD(4) when bit 2 = 0.
    //
    // Lock bypass: VHDL:3662, 3696, 3726 — all three register updates on
    // nr_8e_we are in the `elsif` chain AFTER the locked-gated write path,
    // so they always fire regardless of port_7ffd_locked. LCK-07 (plan).
    //
    // Read-back formula from VHDL:6159:
    //   {dffd(0), 7ffd(2), 7ffd(1), 7ffd(0), '1', 1ffd(0), 1ffd(2),
    //    (7ffd(4) AND NOT 1ffd(0)) OR (1ffd(1) AND 1ffd(0))}
    //
    // Bit 3 on read is always '1' — a spec sentinel, NOT the bit written.
    void write_nr_8e(uint8_t v);
    uint8_t read_nr_8e() const;

    // Clear the 128K paging lock. VHDL zxnext.vhd:3654-3656 — a write to
    // NR 0x08 with bit 7 set clears port_7ffd_reg(5), which in turn drops
    // port_7ffd_locked (derived at zxnext.vhd:3769) to '0'. Our emulator
    // mirrors this by clearing paging_locked_ directly AND clearing bit 5
    // of port_7ffd_ so the readback (e.g. MF+3 0x7xxx mux at zxnext.vhd:
    // 4318) and Pentagon-1024 bank composition (zxnext.vhd:3765) both
    // reflect the cleared bit. Driven by the NR 0x08 write handler in
    // Emulator::install_port_handlers (src/core/emulator.cpp).
    //
    // Verify3-memory class-(a) fix: previously only paging_locked_ was
    // cleared; port_7ffd_ retained bit 5, so subsequent MF+3 readbacks at
    // 0x7xxx and Pentagon-1024 bank-5 composition saw the stale bit.
    void unlock_paging() {
        paging_locked_ = false;
        port_7ffd_ = static_cast<uint8_t>(port_7ffd_ & ~0x20);
    }
    // Observable on the 7FFD lock state (used by NR 0x08 read to compose
    // bit 7 = NOT port_7ffd_locked per zxnext.vhd:5906).
    bool paging_locked() const { return paging_locked_; }

    // NR 0x08 bit 6 "contention disable" storage. VHDL zxnext.vhd:5176
    // sets nr_08_contention_disable <= nr_wr_dat(6); the value feeds the
    // ula_contention enable at line 4481 and is read back at line 5906.
    // Branch D will rehome this into ContentionModel; for now Mmu owns
    // the flag so the NR 0x08 write/read handlers have somewhere to store
    // and compose the bit.
    void set_contention_disabled(bool v) { contention_disabled_ = v; }
    bool contention_disabled() const { return contention_disabled_; }

    // ---------------------------------------------------------------
    // NR 0x8C — Alternate ROM (altrom) control
    // ---------------------------------------------------------------
    // VHDL zxnext.vhd:2247-2265 stores the full 8-bit register and exposes
    //   nr_8c_altrom_en        = bit 7
    //   nr_8c_altrom_rw        = bit 6
    //   nr_8c_altrom_lock_rom1 = bit 5
    //   nr_8c_altrom_lock_rom0 = bit 4
    // Read-back (zxnext.vhd:6156) returns the full byte. Hard reset
    // (zxnext.vhd:2255) copies the lower nibble into the upper nibble —
    // bits 3:0 are power-on defaults ('0000' here) that are preserved
    // across reset and become the effective control bits on each reset.
    //
    // The SRAM arbiter consumes these flags via the read()/write() hot
    // path. The altrom address override (zxnext.vhd:2981-3001, 3021,
    // 3056, 3078, 3116-3123) is wired through altrom_sram_page_(): when
    // altrom_en=1+altrom_rw=0 the read path redirects 0x0000-0x3FFF
    // ROM-mapped accesses into the alt-ROM SRAM region (pages 12..15),
    // and when altrom_en+altrom_rw=1 the write path redirects ROM-slot
    // writes there (the en+rw=1 read still falls through to the live
    // ROM/sram_pre path per VHDL:3078 fourth clause — the canonical
    // "write-over" semantics).
    // VHDL zxnext.vhd:2256-2265 stores nr_8c_altrom verbatim from
    // nr_wr_dat. The altrom_lock_rom1/rom0 bits feed into sram_rom and
    // sram_rom3 via the COMBINATIONAL process at zxnext.vhd:2981-3008
    // — any change is immediately visible to the next CPU memory cycle
    // through `sram_pre_A21_A13 <= "000000" & sram_rom & cpu_a(13)` at
    // :3052. jnext caches the slot 0/1 read pointer based on the
    // current sram_rom value, so a NR 0x8C write that flips lock_rom1
    // or lock_rom0 must rebuild slots 0/1 even though no
    // port_memory_change_dly trigger fired in VHDL. Without this
    // refresh, firmware that toggles altrom locks (e.g. to switch ROM
    // banks on +3 mode without writing 0x1FFD) would read stale ROM
    // bytes from `read_ptr_[0..1]` until the next paging port write
    // reseeds them. See finding 1 in
    // doc/issues/nextzxos-boot/NEXTZXOS-BOOT-SUBSYSTEM-VERIFY-MEMORY.md.
    void    set_nr_8c(uint8_t v);
    uint8_t get_nr_8c() const { return nr_8c_reg_; }
    bool    nr_8c_altrom_en()        const { return (nr_8c_reg_ & 0x80) != 0; }
    bool    nr_8c_altrom_rw()        const { return (nr_8c_reg_ & 0x40) != 0; }
    bool    nr_8c_altrom_lock_rom1() const { return (nr_8c_reg_ & 0x20) != 0; }
    bool    nr_8c_altrom_lock_rom0() const { return (nr_8c_reg_ & 0x10) != 0; }

    // VHDL `sram_alt_128_n` (zxnext.vhd:2986, 2991, 2995, 3001, 3005) —
    // which of the two 16K alt-ROM images the altrom override selects:
    // '0' picks the alt-128 ROM (SRAM pages 12/13), '1' the alt-48 ROM
    // (pages 14/15), per the arbiter at :3116-3117
    // (`sram_A21_A13 <= "0000011" & sram_pre_alt_128_n & …`).
    //
    // It ALSO appears in the DivMMC ROM3-conditional automap gate at
    // :3138, which is why this is public: `sram_rom3` alone is not that
    // gate's selector (see `sram_altrom_en_on_read()` below).
    bool sram_alt_128_n() const {
        const bool lk1 = nr_8c_altrom_lock_rom1();
        const bool lk0 = nr_8c_altrom_lock_rom0();
        switch (machine_type_) {
            case MachineType::ZX48K:
                // zxnext.vhd:2986
                return !((!lk1) && lk0);
            case MachineType::ZX_PLUS3:
                // zxnext.vhd:2988-2995 — lock override, else
                // port_1ffd_rom(0) = port_7ffd(4) ("behave like a 128k
                // machine").
                if (lk1 || lk0) return lk1;
                return ((port_7ffd_ >> 4) & 1) != 0;
            case MachineType::ZX128K:
            case MachineType::PENTAGON:   // typ_sel 100 decodes to machine_type_128 (zxnext.vhd:5751)
            case MachineType::ZXN_ISSUE2:
            default:
                // zxnext.vhd:2998-3005 (the non-48K, non-+3 branch —
                // 128K/Pentagon/Next share the 1-bit port_1ffd_rom(0)
                // selector).
                if (lk1 || lk0) return lk1;
                return ((port_7ffd_ >> 4) & 1) != 0;
        }
    }

    // VHDL `sram_altrom_en` (zxnext.vhd:3078) evaluated for a READ cycle
    // (cpu_rd_n='0'), which is what an M1 opcode fetch is:
    //
    //   sram_altrom_en <= '0' when (sram_pre_override(0)='0')
    //                           or (sram_pre_alt_en='0')
    //                           or (sram_pre_rdonly='1' and cpu_rd_n='1')
    //                           or (sram_pre_rdonly='0' and cpu_rd_n='0')
    //                     else '1';
    //
    // On the legacy-ROM decode branch (:3052-3057) `sram_pre_rdonly` is
    // `not (nr_8c_altrom_en and nr_8c_altrom_rw)`, so with cpu_rd_n='0'
    // the expression collapses to
    //   override(0) AND altrom_en AND NOT altrom_rw
    // — i.e. the altrom is read-visible exactly in the "alt ROM replaces
    // ROM during reads" mode. This accessor returns the NR-0x8C part;
    // the `sram_pre_override(0)` factor is the caller's (the DivMMC
    // automap gate already ANDs it, so the result is the same either
    // way). `config_mode_` is folded in because the config-mode branch
    // at :3044-3050 sets override "110" — override(0)='0' — so the
    // altrom override cannot be in play there. That term is therefore
    // REDUNDANT at the production call site and can never change the
    // outcome: DivMmc::check_automap already ANDs `sram_pre_override_0`,
    // which config mode has driven to 0, into the same expression. It is
    // kept so the accessor states the whole VHDL condition on its own
    // rather than relying on a caller to complete it (ALT-15 pins it,
    // and says the same thing).
    bool sram_altrom_en_on_read() const {
        return nr_8c_altrom_en() && !nr_8c_altrom_rw() && !config_mode_;
    }

    // ---------------------------------------------------------------
    // p3_floating_bus_dat — last contended-CPU-r/w byte latch.
    // ---------------------------------------------------------------
    // VHDL zxnext.vhd:4498-4509: on every contended memory access
    // (mem_contend='1' AND cpu_mreq_n='0'), the latch captures cpu_di
    // on a read or cpu_do on a write. The latched byte feeds
    // i_p3_floating_bus into the ULA (zxnext.vhd:4478) as the
    // border-fallback arm of o_ula_floating_bus (zxula.vhd:573); on +3
    // it is exposed as the +3 floating-bus surface via port 0x0FFD
    // (zxnext.vhd:4517 + 2589). Only Mmu sees every CPU r/w byte, so
    // the latch lives here and is updated from read()/write() when the
    // current 16K slot is flagged contended.
    //
    // Verify9-memory class-(c) → class-(a) fix: the per-cycle floating-
    // bus latch in read()/write() now consults `mem_contend_for_(addr)`
    // (a per-page VHDL :4489-4493 decode driven by `nr_mmu_[]` and
    // `machine_type_`) instead of the legacy `slot_contended_[]` mirror.
    // The mirror is retained here for backwards-compatibility with the
    // save-state schema and for any external observer that still expects
    // the per-16K view, but the read/write hot paths no longer consume
    // it. Emulator may continue to push updates through
    // `set_slot_contended()` without changing the latch behaviour.
    void    set_p3_floating_bus_dat(uint8_t v) { p3_floating_bus_dat_ = v; }
    uint8_t p3_floating_bus_dat() const { return p3_floating_bus_dat_; }

    // The SRAM port-A data latch (`sram_port_a_dat`): what a read the SRAM
    // does not answer returns. See finish_read_(). Test seam, like the +3 one.
    /// True when the packed space is one of the two BRAMs a CPU read is served from
    /// without an SRAM cycle: MMU pages 0x0A/0x0B (bank 5) and 0x0E (bank 7), and only
    /// a `Page{}` space (zxnext.vhd:2961-2962; a DivMMC bank or a Layer 2 page of the
    /// same index IS SRAM, :3092-3107). The ONE test of it: finish_read_(), the boot
    /// arm and the predictions all use it.
    static constexpr bool space_is_bram(uint32_t packed_space) {
        const uint32_t idx = packed_space >> 16;
        return (packed_space & 0xFFFF) == static_cast<uint32_t>(jnext::dbg::MemSpace::Kind::Page) &&
               idx < 16 && ((0x4C00u >> idx) & 1u);   // bits 10, 11, 14
    }
    /// True when a read answered by `r` loads the latch: it has a byte, and it is not
    /// a BRAM page or the boot ROM (whose SRAM cycle underneath this does not follow:
    /// the debugger's predictions are the one caller, and never run on a boot ROM).
    static bool route_loads_sram_latch(const Route& r) {
        if (!r.ptr) return false;
        if (r.space.kind == jnext::dbg::MemSpace::Kind::BootRom) return false;
        return !space_is_bram(pack_space_(r.space));
    }
    void    set_sram_a_dat(uint8_t v) { sram_a_dat_ = v; }
    uint8_t sram_a_dat() const { return sram_a_dat_; }

    // Per-16K-slot contention mirror — legacy plumbing retained for
    // save-state compatibility (see comment above). The hot-path latch
    // gate has been re-homed onto `mem_contend_for_(addr)` for VHDL
    // fidelity. Slot index is addr>>14 (0=0x0000, 1=0x4000, 2=0x8000,
    // 3=0xC000).
    void set_slot_contended(int slot, bool v) {
        if (slot >= 0 && slot < 4) slot_contended_[slot] = v;
    }
    bool slot_contended(int slot) const {
        return (slot >= 0 && slot < 4) ? slot_contended_[slot] : false;
    }

    // Last 128K paging register value (for debugger display)
    uint8_t port_7ffd() const { return port_7ffd_; }

    // port_7ffd_reg(3) — ULA shadow-screen select. VHDL zxnext.vhd:3640
    // latches the full byte into port_7ffd_reg on a port-0x7FFD write;
    // line :4453 routes bit 3 to `i_ula_shadow_en` on the ULA. Emulator's
    // 0x7FFD handler reads this accessor after map_128k_bank() and
    // forwards into Ula::set_shadow_screen_en, giving the MMU a single
    // source of truth for the shadow bit (mirrors the VHDL where the
    // port_7ffd_reg is the sole producer of i_ula_shadow_en).
    bool shadow_screen_en() const { return (port_7ffd_ & 0x08) != 0; }

    // Bit-3 alias setter for port_7ffd_reg, used by the NR 0x69 write
    // handler. VHDL zxnext.vhd:3658-3660 — `nr_69_we = '1'` fans
    // nr_wr_dat(6) into `port_7ffd_reg(3)` regardless of the
    // port_7ffd_locked gate (which only guards the full-byte cpu_do
    // branch at :3650). Bit 3 is consumed solely by `port_7ffd_shadow`
    // at :3768 and `i_ula_shadow_en` at :4453 — bank composition
    // (port_7ffd_bank, :3763-3766) uses bits (2:0)/(7:6) and DFFD-fed
    // bits (4:3)/(5)/(6), but NOT bit 3 — so no apply_legacy_paging_()
    // rebuild is required when only this bit changes.
    void set_port_7ffd_bit3(bool on) {
        if (on) port_7ffd_ |= 0x08;
        else    port_7ffd_ &= ~0x08;
    }

    // Last +3 paging register value (needed by NR 0x8E/0x8F tests + debugger)
    uint8_t port_1ffd() const { return port_1ffd_; }

    // Apply +3 special paging: port 0x1FFD
    void map_plus3_bank(uint8_t port_1ffd);

    // VHDL `port_1ffd_rom` signal (zxnext.vhd:3772):
    //   port_1ffd_rom = port_1ffd_reg(2) & port_7ffd_reg(4)
    // This is the raw 2-bit port-derived selector consumed by the
    // `sram_rom` decode at zxnext.vhd:2981-3008. The post-machine-type
    // `sram_rom` value (which differs from `port_1ffd_rom` on 48K, where
    // sram_rom is hardwired to "00", and under altrom locks) is exposed
    // by `current_sram_rom()` below; the +3 sram_rom3 gate is exposed by
    // `sram_rom3()`. Verify9-memory: this accessor is intentionally the
    // raw port-derived value — its callers (`current_sram_rom`,
    // `sram_rom3`, debug logging in Emulator) already handle the
    // machine-type / altrom-lock decode at the call site, so there is
    // no VHDL divergence here. The pre-Verify9 "Known gaps" comment
    // misclassified the accessor's intent and has been removed.
    uint8_t current_rom_bank() const {
        return static_cast<uint8_t>(((port_1ffd_ >> 2) & 1) << 1 |
                                    ((port_7ffd_ >> 4) & 1));
    }
    bool rom3_selected() const { return current_rom_bank() == 3; }

    // Machine-type injection for sram_rom selection. VHDL zxnext.vhd:2981-3008
    // branches on machine_type_48 / machine_type_p3 to select sram_rom:
    //   48K : sram_rom = "00" (always ROM 0, unless altrom locks override)
    //   +3  : sram_rom = nr_8c_altrom_lock_rom1 & _lock_rom0 when any altrom
    //          lock bit is set, else port_1ffd_rom (2-bit, bit1=1ffd(2),
    //          bit0=7ffd(4))
    //   Next: sram_rom = '0' & (altrom_lock_rom1 if any lock) else
    //          '0' & port_1ffd_rom(0)  (1-bit effective; high bit always 0)
    // Pentagon follows the 128K legacy ROM selection (same as Next but
    // without Next-specific altrom semantics).
    //
    // Default ZXN_ISSUE2 — call set_machine_type from Emulator::init.
    // G46(b) review-finding-2: VHDL `sram_rom` is combinational, so a
    // type change updates slot 0/1 routing instantly. Our cached
    // `slots_[0/1]` lags until the next paging-port write — rebuild
    // immediately on actual transition so the cache stays in sync.
    void set_machine_type(MachineType t) {
        if (t == machine_type_) {
            return;
        }
        machine_type_ = t;
        // VHDL zxnext.vhd:2981-3008 derives sram_rom combinationally from
        // machine_type_48/p3 + port_1ffd_rom + altrom locks. The SRAM
        // arbiter consumes sram_rom only on the legacy-ROM branch
        // (zxnext.vhd:3052 sram_pre_A21_A13 = ... sram_rom ...) — i.e.
        // when port_1ffd_special='0'. While in +3 special paging mode
        // the special-paging table at VHDL:4625-4632 fully replaces
        // MMU0..7 from port_1ffd_reg(2:1) alone, INDEPENDENT of
        // sram_rom; rebuilding slots 0/1 from sram_rom in that case
        // would clobber the special-mode mapping.
        //
        // Verify5-memory class-(a) fix: pre-pass-5 this unconditionally
        // called apply_legacy_rom_slots_(), which during +3 special
        // paging would force slots 0/1 to the legacy-ROM mapping
        // derived from the (now stale) sram_rom — diverging from
        // VHDL where the special-paging table holds.
        if ((port_1ffd_ & 0x01) != 0) {
            // In +3 special paging: machine_type change does not affect
            // the special-mode MMU image. Cache stays in sync because
            // the special-paging table is independent of sram_rom.
            return;
        }
        // Verify7-memory class-(a) fix: only refresh slots that are
        // currently in legacy ROM mode (read_only_=true). Slots
        // explicitly mapped to RAM via NR 0x50/0x51 with v < 0xE0 must
        // stay routed to that RAM page — VHDL leaves MMU<i> alone on a
        // machine_type change (no port_memory_change_dly pulse, per
        // :3813). The previous unconditional apply_legacy_rom_slots_()
        // clobbered nr_mmu_[0]/[1] to 0xFF and forced both slots back
        // to ROM, contradicting VHDL where sram_rom only feeds the
        // SRAM arbiter combinationally — it does NOT trigger an MMU<i>
        // register rewrite. Slots in legacy ROM mode (read_only_=true)
        // do consume sram_rom for the read-pointer cache, so they need
        // a refresh to track machine-type-driven sram_rom changes.
        // Verify12-memory class-(b) fix: VHDL leaves MMU<i> untouched on
        // a machine_type change (no nr_mmu_we, no port_memory_change_dly
        // — see VHDL :3813 / :4607). Pass `set_nr_sentinel=false` so any
        // verbatim 0xE0..0xFE NR 0x50/0x51 value (or the 0x00/0x01
        // EFF7(3)=1-derived value) is preserved for the NR read-back.
        if (read_only_[0]) engage_legacy_rom_paging_slot(0, /*set_nr_sentinel=*/false);
        if (read_only_[1]) engage_legacy_rom_paging_slot(1, /*set_nr_sentinel=*/false);
    }
    MachineType machine_type() const { return machine_type_; }

    // ── V24-MEM-01 / V25-MEM-01 fix — machine_timing axis split ─────
    // VHDL anchor: zxnext.vhd:5761-5777 (decode of
    // `eff_nr_03_machine_timing` into one-hot `machine_timing_*`);
    // :6694-6703 (per-frame latch); :4490-4492 (mem_contend per-machine
    // page decode). The `mem_contend_for_(addr)` accessor below feeds
    // the floating-bus latch process (`p3_floating_bus_dat_`, VHDL
    // :4498-4509) and must key on `machine_timing_` (tim_sel axis), not
    // on `machine_type_` (typ_sel axis).
    //
    // Same shadow + effective pattern as ContentionModel:
    //   pending_machine_timing_  ← shadow (NR 0x03 bits 6:4 immediate)
    //   machine_timing_          ← effective (video-frame-latched)
    // Emulator's per-frame seam calls commit_pending_machine_timing()
    // at the video-frame edge.
    void set_machine_timing(MachineTimingMode m) {
        machine_timing_         = m;
        pending_machine_timing_ = m;
    }
    void set_pending_machine_timing(MachineTimingMode m) {
        pending_machine_timing_ = m;
    }
    void commit_pending_machine_timing() {
        machine_timing_ = pending_machine_timing_;
    }
    MachineTimingMode machine_timing()         const { return machine_timing_; }
    MachineTimingMode pending_machine_timing() const { return pending_machine_timing_; }

    // V24-MEM-NIT-01 (Pass-25 reviewer follow-up): transient load-time
    // signal. Set true by load_state iff BOTH schema slots
    // (machine_timing_, pending_machine_timing_) were present and read
    // from the snapshot stream. Set false on old-format saves where the
    // !r.eof() guard fell through. NOT serialised — it is a one-shot
    // indicator for Emulator::load_state's post-Mmu re-sync step so it
    // can choose between (a) trusting the schema-restored deferred-commit
    // pair, or (b) re-deriving both fields from the NextReg cached byte
    // (old-format fallback). Cleared back to false at the start of each
    // load_state() call so a fresh decision is taken every load.
    bool machine_timing_loaded_from_schema() const {
        return machine_timing_loaded_from_schema_;
    }

    // Compute the VHDL sram_rom value (0..3) that the SRAM arbiter would
    // feed into the ROM address (zxnext.vhd:3052 sram_pre_A21_A13 =
    // "000000" & sram_rom & cpu_a(13)) for the currently configured
    // machine type + port_7FFD / port_1FFD / NR 0x8C altrom state.
    //
    // Branch C.3 models the cases:
    //   48K  → always 0 (altrom locks do not select a different ROM bank on
    //          the physical 48K machine; they only override sram_alt_128_n
    //          which the C++ model does not track yet).
    //   128K → port_7ffd(4) select between ROM 0 / 1.
    //   +3   → 2-bit bank = (port_1ffd(2), port_7ffd(4)); altrom locks
    //          override to (lock_rom1, lock_rom0) when either lock bit is
    //          set per zxnext.vhd:2988-2991.
    //   ZXN  → 1-bit bank = port_1ffd_rom(0) (= bit 0 of current_rom_bank);
    //          altrom lock overrides to (0, lock_rom1) per zxnext.vhd:2998-3001.
    uint8_t current_sram_rom() const {
        switch (machine_type_) {
            case MachineType::ZX48K:
                return 0;
            case MachineType::ZX_PLUS3:
                if (nr_8c_altrom_lock_rom1() || nr_8c_altrom_lock_rom0()) {
                    return static_cast<uint8_t>((nr_8c_altrom_lock_rom1() ? 2 : 0) |
                                                (nr_8c_altrom_lock_rom0() ? 1 : 0));
                }
                return current_rom_bank();
            case MachineType::ZX128K:
            case MachineType::PENTAGON:   // typ_sel 100 decodes to machine_type_128 (zxnext.vhd:5751)
            case MachineType::ZXN_ISSUE2:
            default:
                // VHDL zxnext.vhd:2997-3007 — the else branch covers BOTH
                // 128K AND Next/Pentagon (everything that isn't 48K and
                // isn't +3). Both share altrom-lock semantics from
                // VHDL :2998-3001:
                //     sram_rom <= '0' & nr_8c_altrom_lock_rom1
                //                 (when any lock bit set)
                //                 else '0' & port_1ffd_rom(0)
                // Verify8-memory class-(a) fix: pre-fix the ZX128K case
                // had its own branch that returned `(port_7ffd_ >> 4) & 1`
                // unconditionally — bypassing the altrom-lock override.
                // VHDL routes 128K through the same else branch as Next,
                // so altrom-lock applies symmetrically. Mirrors the
                // sram_rom3() composition above which already handles
                // ZX128K + ZXN_ISSUE2 together.
                if (nr_8c_altrom_lock_rom1() || nr_8c_altrom_lock_rom0()) {
                    return static_cast<uint8_t>(nr_8c_altrom_lock_rom1() ? 1 : 0);
                }
                return static_cast<uint8_t>(current_rom_bank() & 1);
        }
    }

    // VHDL `sram_rom3` signal — the "ROM bank 3 currently active" gate
    // consumed by the SRAM arbiter at zxnext.vhd:3138 (DivMMC automap
    // ROM3-conditional path) and by the early-decode logic. The VHDL
    // process at zxnext.vhd:2981-3008 drives sram_rom3 per machine type:
    //   48K (zxnext.vhd:2985)        → '1'  (hardwired ROM3 on 48K)
    //   +3  with altrom lock (:2990) → lock_rom1 AND lock_rom0
    //   +3  no lock         (:2994)  → port_1ffd_rom(1) AND port_1ffd_rom(0)
    //                                  = port_1ffd(2) AND port_7ffd(4)
    //   ZXN/128K (the non-48K, non-+3 branch
    //              at :2997-3007)
    //     with altrom lock (:3000)   → nr_8c_altrom_lock_rom1
    //     no lock          (:3004)   → port_1ffd_rom(0) = port_7ffd(4)
    // The 128K legacy machines share the ZXN sram_rom3 branch because the
    // VHDL else clause covers everything that isn't machine_type_48 or
    // machine_type_p3.
    //
    // Note: this accessor reports the VHDL-faithful sram_rom3 value
    // assuming the live port_1ffd / port_7ffd / NR 0x8C state. It does
    // NOT factor the NR 0x82 bit-3 gate that would normally suppress a
    // direct port_1ffd write on Next mode (one of the documented G57
    // gaps); a runtime guard is the caller's responsibility. (G57)
    bool sram_rom3() const {
        const bool lk1 = nr_8c_altrom_lock_rom1();
        const bool lk0 = nr_8c_altrom_lock_rom0();
        const bool a14 = ((port_7ffd_ >> 4) & 1) != 0;   // port_1ffd_rom(0)
        const bool a13 = ((port_1ffd_ >> 2) & 1) != 0;   // port_1ffd_rom(1)
        switch (machine_type_) {
            case MachineType::ZX48K:
                // VHDL :2985 — 48K machines hardwire sram_rom3 high.
                return true;
            case MachineType::ZX_PLUS3:
                if (lk1 || lk0) return lk1 && lk0;       // VHDL :2990
                return a13 && a14;                       // VHDL :2994
            case MachineType::ZX128K:
            case MachineType::PENTAGON:   // typ_sel 100 decodes to machine_type_128 (zxnext.vhd:5751)
            case MachineType::ZXN_ISSUE2:
            default:
                if (lk1 || lk0) return lk1;              // VHDL :3000
                return a14;                              // VHDL :3004
        }
    }

    // Map ROM page into slot (read-only)
    void map_rom(int slot, uint8_t rom_page);

    // G46(b) Wave 8 fix: NR 0x50/0x51 with value 0xFF must re-engage
    // legacy ROM paging (sram_rom * 2 / sram_rom * 2 + 1) — NOT
    // hardcoded physical pages 0/1. VHDL zxnext.vhd:4611-4612: when
    // MMU<i>='FF', slot uses legacy auto-paging (sram_rom-derived).
    // Without this, NEXTREG $51,$FF after a transient slot-1 remap
    // (e.g. supervisor's $15A0 NEXTREG $51,$10 + $15B0 NEXTREG $51,$FF
    // pattern) leaves slot 1 = bank 0 hi (page 1) regardless of
    // sram_rom — causing a wrong-bank wrapper read at $3E93 → $3E93
    // wrapper executes bank 0's NEXTREG $8E,$01 instead of bank 1's
    // $8E,$00 → wrong bank flip → NOP slide → PC=$0000 panic.
    void engage_legacy_rom_paging() { apply_legacy_rom_slots_(); }
    void engage_legacy_ram_paging() { apply_legacy_ram_slots_(); }

    // Per-slot legacy ROM re-engagement for slot 0 OR slot 1 only —
    // matches VHDL zxnext.vhd:4686-4696 explicit `nr_mmu_we` semantics:
    // an NR 0x50/0x51 write touches ONLY MMU<i>, NOT both slots. The
    // slot's cached read_ptr_ is repointed to the current sram_rom-derived
    // ROM page so subsequent CPU accesses match VHDL :3052 routing
    // (`"000000" & sram_rom & cpu_a(13)`); the SRAM arbiter's dynamic
    // config_mode override at :3044-3050 is honored on the read fast path
    // (mmu.h ::read), so this initialisation is safe regardless of
    // config_mode state. Use this for `NR $50,$FF` / `NR $51,$FF`
    // dispatch instead of `engage_legacy_rom_paging()`, which clobbers
    // both halves and breaks the case where the *other* slot was
    // explicitly mapped to RAM via a prior NR 0x50/0x51 write.
    //
    // Verify12-memory class-(b) fix: the helper now takes a
    // `set_nr_sentinel` flag to decide whether to overwrite `nr_mmu_[slot]`
    // with the 0xFF sentinel. The NR $50/$51=$FF dispatcher passes
    // `true` (matching VHDL nr_mmu_we storing 0xFF verbatim). The
    // NR 0x8C and machine-type-change refresh paths pass `false`:
    // VHDL leaves MMU<i> untouched on those triggers (no nr_mmu_we
    // pulse, no port_memory_change_dly pulse — see VHDL :3813 / :4607),
    // so any previously-stored verbatim NR 0x50/0x51 value in
    // 0xE0..0xFE — and the EFF7(3)=1 verbatim 0x00/0x01 value applied
    // by an earlier paging trigger — must be preserved for the NR-port
    // read-back at VHDL :6075-6082.
    void engage_legacy_rom_paging_slot(int slot, bool set_nr_sentinel = true);

    // ---------------------------------------------------------------
    // Layer 2 read/write-over control (driven by port 0x123B)
    // ---------------------------------------------------------------

    /// Configure Layer 2 read + write mapping from port 0x123B value.
    ///   bit 0: write-map enable (l2_write_enable_)
    ///   bit 2: read-map  enable (l2_read_enable_)
    ///   bit 3: map_shadow (CPU map uses NR 0x13 shadow bank)
    ///   bits 7:6: segment select (raw 2-bit field, drives both the
    ///             enable gate AND the bank-offset arithmetic per VHDL
    ///             zxnext.vhd:2966 / :3037-3066). See l2_overlay_active_for()
    ///             and l2_offset_pre_for() in this header for the gate
    ///             and offset semantics — the seg field does NOT mean
    ///             "which 16K window to map L2 into" (the legacy C++
    ///             interpretation pre-Verify8-memory); for the low half
    ///             (0x0000-0x3FFF) L2 is enabled regardless of seg, and
    ///             for the high half (0x4000-0xBFFF) L2 is enabled only
    ///             when seg="11". 0xC000+ is never L2-mapped. The seg
    ///             field also drives the bank-offset (offset_pre = seg
    ///             when seg!="11", else cpu_a(15:14) per VHDL :2966).
    /// VHDL zxnext.vhd:905-912 (signals), 3904-3928 (handler), 3077 (arbiter gate).
    /// Read and write share a single segment register (port_123b_layer2_map_segment
    /// is one 2-bit signal, not two).
    void set_l2_port(uint8_t val, uint8_t active_bank);

    // Observable on the latched enable bits. Both are exposed so tests can
    // verify the latch independently of driving the read or write paths.
    bool l2_read_enable()  const { return l2_read_enable_; }
    bool l2_write_enable() const { return l2_write_enable_; }

    // VHDL zxnext.vhd:3914-3923 — port 0x123B bit 4 = 1 latches a 3-bit
    // offset (cpu_do(2:0)) into port_123b_layer2_offset. Added to segment
    // at zxnext.vhd:2967 to form layer2_active_bank_offset (4 bits).
    uint8_t l2_offset() const { return l2_offset_; }

    // VHDL zxnext.vhd:3919/2968 — port 0x123B bit 3 = 1 selects
    // nr_13_layer2_shadow_bank as the layer2_active_bank source for the
    // L2 read-/write-over CPU paths. Display path is unaffected (uses
    // nr_12 directly via Layer2::active_bank()).
    bool l2_map_shadow() const { return l2_map_shadow_; }

    // Emulator pushes NR 0x13 writes here so the L2 CPU map (when bit 3 of
    // port 0x123B is set) reads/writes through the shadow bank without
    // the Mmu having to depend on the Layer2 object.
    void set_l2_shadow_bank(uint8_t bank) { l2_shadow_bank_ = bank & 0x7F; }
    uint8_t l2_shadow_bank() const { return l2_shadow_bank_; }

    // Verify4-memory class-(a) fix — NR 0x12 writes must refresh the
    // active-bank cache used by the CPU L2 read/write-over path. VHDL
    // zxnext.vhd:2968 makes `layer2_active_bank` combinational from
    // nr_12_layer2_active_bank when port_123b_layer2_map_shadow='0'.
    // The set_l2_port() helper also refreshes l2_bank_ on each 0x123B
    // write, so the two seams (NR $12 + 0x123B) keep the cache in sync.
    void set_l2_active_bank(uint8_t bank) { l2_bank_ = bank & 0x7F; }
    // Read-only observable for the active-bank cache. Used by integration
    // tests to verify that the NR 0x12 / port 0x123B dispatchers
    // propagated the new bank through `set_l2_active_bank` (regression
    // guard for testcov-memory finding FIX-NR12-PROP-INT-01).
    uint8_t l2_bank() const { return l2_bank_; }

    // V13-MEM-01 fix — NR 0x69 bit 7 fans out into VHDL
    // `port_123b_layer2_en` per zxnext.vhd:3924-3925, which is the SAME
    // FF that port 0x123B bit 1 latches at :3916. The port-0x123B
    // read-back at :3933 surfaces this FF as bit 1 of port_123b_dat.
    // Pre-fix the NR 0x69 write handler updated only Layer2's `enabled_`
    // shadow but NOT Mmu's `l2_enable_` mirror, so a subsequent IN A,(123B)
    // returned bit 1 = 0 even after `NEXTREG $69,$80` set
    // port_123b_layer2_en to 1. Add an explicit setter so the NR 0x69
    // handler can keep the two mirrors in sync without depending on
    // Layer2's accessor (matches the existing `set_l2_active_bank` /
    // `set_l2_shadow_bank` cross-subsystem-mirror pattern).
    void set_l2_enable(bool en) { l2_enable_ = en; }
    // Observable on the latched display-enable bit (used by tests +
    // V13-MEM-01 regression guard to assert the NR 0x69 fan-out lands).
    bool l2_enable() const { return l2_enable_; }

    // VHDL zxnext.vhd:3933 — port_123b_dat composition (read-back). Bit
    // 4 (offset-mode select) and bit 5 always read 0; offset register is
    // not exposed on the read side.
    uint8_t l2_port_readback() const {
        const uint8_t seg = static_cast<uint8_t>(l2_segment_raw_ & 0x03);
        return static_cast<uint8_t>(
            (seg << 6) |
            (l2_map_shadow_   ? 0x08 : 0x00) |
            (l2_read_enable_  ? 0x04 : 0x00) |
            (l2_enable_       ? 0x02 : 0x00) |
            (l2_write_enable_ ? 0x01 : 0x00));
    }

    void save_state(class StateWriter& w) const;
    void load_state(class StateReader& r);

    /// GH #27 S3 — the ONE field list (design §9.2).
    void describe_state(jnext::save::StateDesc& d);

    // VHDL zxnext.vhd:2964 mmu_A21_A13 formula: logical MMU page →
    // physical SRAM page. In Next mode (rom_in_sram_=true) the formula
    //   sram = ((1 + (page >> 5)) & 0x0F) << 5 | (page & 0x1F)
    // simplifies to `sram = page + 0x20` for pages 0x00..0xDF (wraps for
    // 0xE0..0xFF — those map to SRAM 0x00..0x1F). firmware NR 0x50-0x57
    // writes use logical pages; port_7FFD bank 0 yields logical 0 which
    // maps to SRAM 0x20 (RAMPAGE_RAMSPECCY), not page 0 (ROM-in-SRAM).
    //
    // VHDL computes mmu_A21_A13 UNCONDITIONALLY (zxnext.vhd:2964) — the
    // bank-5 / bank-7 BRAMs are parallel gates, not exceptions in the
    // formula: mem_active_bank5/bank7 (:2961-2962) suppress the external
    // SRAM cycle (:3037-3041/:3059-3063 drive sram_pre_active low) and
    // route the access to the dedicated dual-port BRAMs instead. Both
    // gates live in rebuild_ptr(), NOT here: MMU page 0x0A/0x0B → the
    // 16K bank5_vram_ buffer (bank5_ram dpram2, zxnext.vhd:6558-6578);
    // MMU page 0x0E → the 8K bank7_bram_ buffer (bank7_ram dpram2,
    // zxnext.vhd:6670).
    //
    // to_sram_page(0x0A/0x0B/0x0E) therefore returns the plain formula
    // value (0x2A/0x2B/0x2E) — which is what the OTHER addressing paths
    // correctly use: the CPU Layer 2 window computes layer2_A21_A13 with
    // the same unconditional formula (zxnext.vhd:2966-2971) and the
    // arbiter forces sram_bank5/7 low for it (:3100-3107); those paths
    // address external SRAM, never the BRAMs. (Task 25, 2026-07-10: the
    // old 0x0A/0x0B bypass here made the CPU L2 window for bank 5 write
    // the visible screen — VHDL-divergent.)
    //
    // Public so Layer 2 / tilemap / sprite renderers can match their SRAM
    // fetches to the MMU-shifted layout (otherwise firmware MMU writes go
    // to SRAM page +0x20 but the renderer reads from the un-shifted page).
    // Non-Next mode passes the value through unchanged.
    uint8_t to_sram_page(uint8_t logical) const {
        if (!rom_in_sram_) return logical;
        return static_cast<uint8_t>(logical + 0x20);
    }

    /// Bank-7 lower-half dual-port BRAM (VHDL `bank7_ram: entity work.dpram2`,
    /// zxnext.vhd:6670 — a dedicated 8K memory, NOT a slice of external SRAM).
    /// Review finding 2026-07-10: the interim "stand-in at SRAM page 0x2E"
    /// model was refuted — config-mode NR $04 = $17 legally reaches SRAM
    /// 0x2E/0x2F (zxnext.vhd:3044-3050 forces sram_pre_bank7 <= '0'), so no
    /// ram_ page is truly dead. rebuild_ptr() serves MMU page 0x0E from this
    /// buffer; the ULA shadow-screen and tilemap bank-7 fetch paths are wired
    /// to it by Emulator::init.
    uint8_t*       bank7_bram()       { return bank7_bram_.data(); }
    const uint8_t* bank7_bram() const { return bank7_bram_.data(); }

    /// Bank-5 dual-port VRAM (VHDL `bank5_ram: entity work.dpram2`,
    /// zxnext.vhd:6558-6578 — a dedicated 16K memory, NOT a slice of
    /// external SRAM). Port A: CPU/LoRes; port B: ULA/tilemap fetch.
    /// Task 25 (2026-07-10): rebuild_ptr() serves MMU pages 0x0A/0x0B
    /// from this buffer (Next mode); the ULA screen, tilemap bank-5 and
    /// floating-bus fetch paths are wired to it by Emulator::init. The
    /// config-mode NR $04 window, the CPU Layer 2 window and the L2
    /// pixel fetch keep addressing external SRAM (ram_) — on real HW
    /// those never reach this BRAM (zxnext.vhd:3044-3050, 3100-3107).
    uint8_t*       bank5_vram()       { return bank5_vram_.data(); }
    const uint8_t* bank5_vram() const { return bank5_vram_.data(); }

    // ───────── GH #276 §4.2 INS-02 — the debugger's physical-page seam ──────
    //
    // The 8 KB backing store of NR 0x50-0x57 page `page`, REGARDLESS of what is
    // mapped where: a `MemSpace::Page` peek addresses the page itself, past any
    // DivMMC / Multiface / Layer 2 overlay sitting over a slot. That is the
    // point of the Memory panel's slot view, and it is why this cannot be done
    // by walking the CPU map.
    //
    // It applies the same three-way routing `rebuild_ptr()` applies — the two
    // dedicated BRAMs first (Next mode: page 0x0E is `bank7_ram`,
    // zxnext.vhd:6670; pages 0x0A/0x0B are the two halves of `bank5_ram`,
    // :6558-6578), then `to_sram_page()` into external SRAM. It does NOT share
    // code with `rebuild_ptr()`, and that is a deliberate limit rather than an
    // oversight: that function also computes `sram_read_wait28_` per slot and
    // carries two slot-specific legacy-ROM branches for pages >= 0xE0, none of
    // which a page peek has or wants. The agreement between the two is pinned
    // BEHAVIOURALLY instead, by `debugger_backend_test` rows that map a slot to
    // an ordinary page, to a bank-5 page and to a bank-7 page and assert
    // `peek(Page{p})` and `peek(Cpu)` return the same byte — a comment could not
    // have caught a drift, and those rows do.
    //
    // Pages >= 0xE0 have no backing store to hand out (`mmu_A21_A13(8)='1'` ->
    // `sram_pre_active='0'`, zxnext.vhd:3061: the SRAM does not respond), so they
    // return nullptr and the caller refuses with `InvalidPage`.
    uint8_t* nr_page_ptr(uint8_t page) {
        if (page >= 0xE0) return nullptr;
        if (rom_in_sram_ && page == 0x0E) return bank7_bram_.data();
        if (rom_in_sram_ && (page == 0x0A || page == 0x0B))
            return bank5_vram_.data() + ((page & 1) ? 0x2000 : 0);
        return ram_.page_ptr(to_sram_page(page));
    }
    const uint8_t* nr_page_ptr(uint8_t page) const {
        return const_cast<Mmu*>(this)->nr_page_ptr(page);
    }

    /// GH #276 INS-02 — the 16 KB ROM IMAGE `index` (0..3), read-only.
    ///
    /// On a `rom_in_sram_` machine (Next mode) a ROM image is SRAM pages
    /// `2*index` / `2*index+1`, addressed WITHOUT the `to_sram_page` shift —
    /// exactly as `map_rom_physical()` does it (`ram_.page_ptr(rom_page)`), and
    /// exactly why `MemSpace::Page` cannot reach it: those are un-shifted `ram_`
    /// page indices outside the NR page number space. Otherwise it is the `Rom`
    /// object's image. The two 8 KB halves are adjacent in both backing stores,
    /// so the returned pointer spans the whole 16 KB.
    const uint8_t* rom_image_ptr(uint8_t index) const {
        if (index > 3) return nullptr;
        const uint16_t page = static_cast<uint16_t>(index * 2);
        return rom_in_sram_ ? ram_.page_ptr(page) : rom_.page_ptr(page);
    }

    /// GH #276 INS-03 — the NR 0x50-0x57 value of `slot` AS WRITTEN, including
    /// the 0xFF ROM sentinel. `get_effective_page()` above resolves that
    /// sentinel through legacy paging; `SlotInfo` reports both, because the
    /// sentinel is what the register reads back and the resolved page is what
    /// the slot is actually serving.
    uint8_t get_nr_page(int slot) const {
        if (slot < 0 || slot > 7) return 0xFF;
        return nr_mmu_[slot];
    }

private:
    // Dedicated bank-7 lower-half BRAM (see bank7_bram() accessor).
    std::array<uint8_t, 0x2000> bank7_bram_{};

    // Dedicated bank-5 16K dual-port VRAM (see bank5_vram() accessor).
    std::array<uint8_t, 0x4000> bank5_vram_{};

    // ───────── GH #388 - memory coverage: the hook's access kinds ───────────
    // The same values as jnext::dbg::COVERAGE_EXEC / _READ / _WRITE (mem_coverage.h,
    // which this header does not include; mmu.cpp static_asserts they agree).
    static constexpr uint8_t kCovNone  = 0;   // prefix-inner M1: records nothing
    static constexpr uint8_t kCovExec  = 1;
    static constexpr uint8_t kCovRead  = 2;
    static constexpr uint8_t kCovWrite = 4;
    /// Out of line: runs only while a client switched coverage on. Skips the
    /// Floating space (nothing answered) and Cpu (never an arbiter result).
    /// It RE-DERIVES the route of `addr` (pure: nothing changed since the caller's), so the
    /// hot paths pass the address and the access kind only and never compute a space or an
    /// offset they do not use (GH #388: the off path costs what it did before).
    void cov_note_(jnext::dbg::MemCoverage* c, uint16_t addr, uint8_t flag);

    // ───────── GH #339 - the hot-path form of a Route ─────────────────────────
    //
    // `Route` (public) carries a `MemSpace`; this is the same three facts with
    // the identity as one packed word (kind in the low 16 bits, index in the high
    // 16), which is what read(), read_m1() and the per-slot cache move around.
    struct RouteBits {
        uint32_t       space;    ///< pack_space_(MemSpace)
        uint16_t       offset;
        const uint8_t* ptr;
    };
    static constexpr uint32_t pack_space_(jnext::dbg::MemSpace s) {
        return static_cast<uint32_t>(s.kind) | (static_cast<uint32_t>(s.index) << 16);
    }
    static constexpr jnext::dbg::MemSpace unpack_space_(uint32_t b) {
        return jnext::dbg::MemSpace{static_cast<jnext::dbg::MemSpace::Kind>(b & 0xFFFF),
                                    static_cast<uint16_t>(b >> 16)};
    }
    static Route to_route_(const RouteBits& b) {
        return Route{unpack_space_(b.space), b.offset, b.ptr};
    }

    // ───────── Layer 2 overlay gate / offset helpers (Verify8 fix) ─────────
    //
    // VHDL zxnext.vhd:3037-3066 sram_pre_override(1) — Layer 2 priority
    // bit. Asserted (and thus eligible for `sram_layer2_map_en` at :3077)
    // in two cases per address half:
    //
    //   * Low half (cpu_a(15:14) = "00"):
    //       — MF active        → "000" → L2 disabled (line 3036)
    //       — RAM-mapped slot  → "110" → L2 enabled  (line 3043)
    //       — config_mode      → "110" → L2 enabled  (line 3050)
    //       — normal ROM       → "111" → L2 enabled  (line 3057)
    //     Net: L2 enabled iff NOT mf_overlay_active. Independent of the
    //     port_123b segment field.
    //
    //   * High half (cpu_a(15:14) ≠ "00"), line 3065:
    //       sram_pre_override(1) = ((not cpu_a(15)) or (not cpu_a(14)))
    //                              AND seg(1) AND seg(0)
    //     i.e. enabled iff addr ∈ [0x4000, 0xBFFF] AND seg = "11".
    //     0xC000+ is always disabled.
    //
    // The returned boolean does NOT factor in `l2_read_enable_` /
    // `l2_write_enable_` (caller checks those at the call site to match
    // the VHDL `(rd_en AND NOT cpu_rd_n) OR (wr_en AND cpu_rd_n)` mux at
    // line 3077).
    inline bool l2_overlay_active_for(uint16_t addr) const {
        if (addr < 0x4000) {
            // Low half: L2 enabled in non-MF cases. The Multiface is excluded by
            // the CALLER: route_bits_() and write_landed() both settle it above
            // the L2 block, so by the time we reach here any MF overlay has
            // already won. There used to be a redundant live check here "for
            // robustness"; it is gone because route_with() asks about an M1
            // that has not happened yet, and a check of the LIVE Multiface in
            // the middle of a prediction would answer for a different cycle.
            return true;
        }
        if (addr >= 0xC000) return false;       // VHDL :3065 cpu_a(15:14)="11" gate
        return l2_segment_raw_ == 0x03;         // seg = "11"
    }

    // VHDL zxnext.vhd:2966 — `layer2_active_bank_offset_pre`:
    //   = cpu_a(15:14) when seg = "11" else seg
    // Returns 0..3 (the 2-bit pre-offset value before adding
    // `port_123b_layer2_offset`).
    inline uint8_t l2_offset_pre_for(uint16_t addr) const {
        if (l2_segment_raw_ == 0x03) {
            return static_cast<uint8_t>((addr >> 14) & 0x03);
        }
        return l2_segment_raw_;
    }

    // VHDL zxnext.vhd:2969-2971 - the Layer 2 mapped page is active unless
    // layer2_active_page(7:5)="111", i.e. (bank + offset)(6:4) = 111.
    // Shared by read() and sram_read_wait28() so data and timing agree.
    inline bool l2_mapped_page_active_(uint16_t addr) const {
        const uint8_t bank = l2_map_shadow_ ? l2_shadow_bank_ : l2_bank_;
        const uint8_t bofs = static_cast<uint8_t>(l2_offset_pre_for(addr) + l2_offset_);
        return (static_cast<uint8_t>(bank + bofs) & 0x70) != 0x70;
    }

    // Compute the 8K SRAM page index for an alt-ROM access at `addr`
    // (addr in [0x0000, 0x3FFF]). VHDL zxnext.vhd:3117:
    //   sram_A21_A13 = "0000011" & sram_pre_alt_128_n & sram_pre_A21_A13(0)
    // with sram_pre_A21_A13(0) = cpu_a(13). The 9-bit sram_A21_A13 selects
    // an 8K SRAM page (Ram::page_ptr is 8K-indexed), so the page index is:
    //   page = 0x0C | (alt_128_n << 1) | (addr >> 13)
    // covering pages 12..15 — the Alt-ROM region documented at
    // zxnext.vhd:2924-2925 (Alt ROM0 128K at SRAM 0x018000..0x01BFFF =
    // pages 12-13, Alt ROM1 48K at 0x01C000..0x01FFFF = pages 14-15).
    //
    // sram_pre_alt_128_n is computed per machine type (zxnext.vhd:2981-3008):
    //   48K   : alt_128_n = NOT((NOT lock_rom1) AND lock_rom0)
    //   +3    : with any lock → alt_128_n = lock_rom1; else port_1ffd_rom(0)
    //   ZXN/  : with any lock → alt_128_n = lock_rom1; else port_1ffd_rom(0)
    // port_1ffd_rom(0) is bit 0 of the 2-bit ROM bank, derived from
    // port_1ffd(2)<<1 | port_7ffd(4) → equivalently (port_7ffd_ >> 4) & 1.
    // VHDL zxnext.vhd:4489-4493 — per-page mem_contend decode for the
    // p3_floating_bus_dat latch and any other future per-cycle memory-
    // contention consumer. Inputs:
    //   * mem_active_page = nr_mmu_[addr >> 13] — the live MMU register
    //     value for the addressed 8K slot (matches VHDL :2949-2956).
    //   * machine_type_  — drives the per-machine bank decode.
    // Returns true iff `mem_contend='1'` per VHDL rules:
    //   * mem_active_page(7:4) = "0000" (low pages 0..15 only); AND
    //   * 48K  → page(3:1) = "101" (bank 5 only)
    //   * 128K → page(1) = '1' (odd banks)
    //   * +3   → page(3) = '1' (banks ≥ 4)
    //   * Pentagon / ZXN_ISSUE2 → false (no timing line for them in this
    //     decode; the runtime contention gate at zxnext.vhd:4481 also
    //     factors machine_timing_pentagon='0' for our currently supported
    //     machines).
    //
    // VHDL also gates on the high-level `i_contention_en` signal
    // (cpu_speed=0 AND NOT contention_disabled) at :4481, but that gate
    // applies to the contention-stretch path (`o_cpu_contend` /
    // `o_cpu_wait_n`), NOT to the floating-bus latch process at
    // :4498-4509. The latch process keys ONLY on `mem_contend = '1' AND
    // cpu_mreq_n = '0'`; cpu_speed and contention_disable are NOT in the
    // sensitivity list. So this helper deliberately does NOT consult the
    // ContentionModel's gate inputs — VHDL captures the latch even when
    // contention is disabled or the CPU is overclocked.
    // V24-MEM-01 / V25-MEM-01 fix — per-page mem_contend decode is
    // keyed on `machine_timing_*` (zxnext.vhd:4490-4492), the tim_sel
    // axis. Pre-fix this switched on `machine_type_` (typ_sel axis),
    // diverging when a user wrote NR 0x03 with bits 6:4 != bits 2:0.
    inline bool mem_contend_for_(uint16_t addr) const {
        const uint8_t page = nr_mmu_[(addr >> 13) & 7];
        if ((page & 0xF0) != 0) return false;       // high pages don't contend
        const uint8_t low = page & 0x0F;
        switch (machine_timing_) {
            case MachineTimingMode::Timing48:
                return ((low >> 1) & 0x07) == 0x05; // bank 5 only
            case MachineTimingMode::Timing128:
                return (low & 0x02) != 0;           // odd banks
            case MachineTimingMode::TimingPlus3:
                return (low & 0x08) != 0;           // banks ≥ 4
            case MachineTimingMode::TimingPentagon:
            default:
                return false;
        }
    }

    // ───────── GH #339 - route_bits_(): the read arbiter's one body ──────────
    //
    // Order, verbatim from the VHDL (zxnext.vhd:2937-2945, the SRAM arbiter at
    // :3084-3132 and the cpu_di mux at :1856-1870):
    //
    //   0. boot ROM          cpu_di <= bootrom_do, ABOVE the whole SRAM arbiter
    //                        (:1856-1857), cpu_a(15:14)="00" and bootrom_en
    //   1. Multiface         mf_mem_en (:3030-3035), cpu_a(15:14)="00"
    //   2. DivMMC ROM / RAM  override(2) and rom_en / ram_en (:3084, :3092)
    //   3. Layer 2           override(1) and rd_en (:3100): the low half in every
    //                        non-MF case, 0x4000-0xBFFF only with segment "11"
    //                        (:3065)
    //   4. alt ROM / config  slots 0/1 on a ROM mapping only: the alt ROM
    //                        (:3116, :3078) or config mode (:3044)
    //   5. the slot's own source: MMU RAM, legacy ROM, or nothing (:3037, :3052,
    //                        :3060)
    //
    // `Live` selects where the two overlays an M1 itself can switch come from:
    // the live objects (true; `route()`, `read()`, `read_m1()`) or the caller's
    // two answers (false; `route_with()`). It is a compile-time switch so the
    // live path keeps the call count the cascade always had - one Multiface
    // check and one DivMMC check on a 0x0000-0x3FFF read, none above 0x3FFF,
    // none when the boot ROM answers - instead of asking both eagerly.
    //
    // THIS IS THE HOT PATH, and two things about its shape are deliberate:
    //   * the conditions are tested here, inline, and the routes of the arms that
    //     are rare (an active Multiface or DivMMC, the Layer 2 mapping, the alt
    //     ROM, config mode) are built by out-of-line functions, so the common
    //     read keeps a small frame and few live registers;
    //   * the result is a `RouteBits`, whose identity is ONE 32-bit word. A
    //     `MemSpace` is two 16-bit fields and a compiler copies it field by
    //     field (it must not copy the padding), which on the opcode-fetch path
    //     was twenty instructions of shifts and masks per instruction.
    //
    // Pure. Nothing here writes, latches or raises a watchpoint.
    //
    // `Boot` = false asks the arbiter what the SRAM route UNDERNEATH the boot
    // ROM would have answered (`bootrom_en` only switches cpu_di, :1856-1857,
    // never `sram_req`): the SRAM port-A data latch is loaded from it on a
    // boot-ROM read (finish_read_).
    //
    // GH #388 (E23-25): `Write` gives the arbiter the access DIRECTION, the
    // third input the VHDL's single SRAM process has (zxnext.vhd:3081-3132 is
    // one process for reads and writes). It changes exactly what the VHDL
    // changes: the boot ROM is in the READ data mux only (:1856-1857), so a
    // write skips it; the Layer 2 mapping tests its WRITE enable (:3077); the
    // alt ROM takes a write only with en+rw (:3078); and a write LANDS only
    // where `sram_rdonly` is clear (:3154) - the Multiface ROM half (:3035),
    // the DivMMC ROM and read-only RAM (:3089, :3097, divmmc.vhd:100), and a
    // ROM or unmapped slot (:3056, :3060) come back with `ptr == nullptr`
    // (dropped), still NAMING their space. The priority order exists here only.
    template <bool Live, bool Write = false, bool Boot = true>
    [[gnu::always_inline]] inline RouteBits route_bits_(uint16_t addr, bool divmmc_active,
                                                       bool mf_active,
                                                       bool fetch = false) const {
        using jnext::dbg::MemSpace;
        if (addr < 0x4000) {
            // VHDL zxnext.vhd:1856 - gate on cpu_a(15:14)="00" (16 KB window).
            // VHDL zxnext.vhd:3199-3204 - bootrom indexed by cpu_a(12:0) (8 KB
            // span); upper 8 KB mirrors lower 8 KB. Mask with 0x1FFF accordingly.
            // READ only: the boot ROM is in the cpu_di mux, not the SRAM arbiter.
            if constexpr (!Write && Boot) {
                if (boot_rom_en_ && boot_rom_) {
                    const uint16_t off = addr & 0x1FFF;
                    return RouteBits{pack_space_(MemSpace::boot_rom()), off, boot_rom_ + off};
                }
            }
            // MF memory overlay (priority above DivMMC per VHDL zxnext.vhd:2937).
            // VHDL :3028-3035: when mf_mem_en=1 AND cpu_a(15:14)='00', SRAM
            // region 0x14000-0x17FFF maps to slot 0; cpu_a(13)=0 -> 8K MF ROM
            // (read-only), cpu_a(13)=1 -> 8K MF RAM (read-write). mf_enabled_o
            // (multiface.vhd:186) = mf_enable_eff = mf_enable OR fetch_66 -
            // handles the one-cycle bypass during the actual M1 fetch at 0x0066.
            if (multiface_ && (Live ? mf_overlay_active_() : mf_active)) {
                RouteBits r = mf_route_(addr);
                if constexpr (Write) {
                    if (addr < 0x2000) r.ptr = nullptr;   // :3035 sram_pre_rdonly = NOT cpu_a(13)
                }
                return r;
            }
            // DivMMC overlay when active. VHDL arbiter (zxnext.vhd:3084) puts
            // DivMMC above the config_mode SRAM routing, so it is settled before
            // the config-mode arm below. The activity test is a tiny function the
            // linker inlines, so a ROM-area read with the DivMMC idle (nearly all
            // of them) pays a few compares; the route is built only when active.
            if (divmmc_ && (Live ? divmmc_is_active_(fetch) : divmmc_active))
                return divmmc_route_(addr, Write);
        }
        // Layer 2 read-over / write-over: redirect to L2 RAM banks. VHDL arbiter
        // at zxnext.vhd:3100 puts Layer 2 above config_mode, altrom, MMU, and
        // ROMCS (and below DivMMC ROM/RAM): the low half whenever the Multiface
        // has not taken it, 0x4000-0xBFFF only at segment "11", never 0xC000+
        // (:3043, :3050, :3057, :3065). The enable is the READ or the WRITE one
        // (:3077). The page arithmetic is layer2_route_()'s; an inactive page
        // comes back Floating with no ptr (read: floating bus, write: dropped).
        if ((Write ? l2_write_enable_ : l2_read_enable_) && l2_overlay_active_for(addr))
            return layer2_route_(addr);
        const int slot = addr >> 13;
        if (addr < 0x4000 && read_only_[slot]) {
            // Alt-ROM override (VHDL zxnext.vhd:3021, 3078, 3116-3123).
            // Fires only on ROM-mapped slots in 0x0000-0x3FFF when config_mode
            // is OFF (VHDL:3050 sets override(0)=0 in config_mode - altrom
            // disabled by VHDL:3078 first clause). Per VHDL:3078 fourth clause,
            // the read path takes altrom ONLY when sram_pre_rdonly=1 - i.e.
            // when altrom_rw=0 (read-only altrom). When altrom_rw=1 the read
            // falls through to the normal ROM/sram_pre path (firmware uses that
            // mode to write-over altrom while keeping reads on the live ROM), and
            // the WRITE takes altrom (sram_pre_rdonly=0, :3056).
            if (nr_8c_altrom_en() && (Write ? nr_8c_altrom_rw() : !nr_8c_altrom_rw()) &&
                !config_mode_)
                return altrom_route_(addr);
            // Config-mode routing (VHDL zxnext.vhd:3044-3050, arbiter line 3124):
            // with nr_03_config_mode=1 on a ROM-mapped 0x0000-0x3FFF slot, the
            // SRAM address comes from nr_04_romram_bank instead of sram_rom
            // (sram_pre_rdonly = '0': both directions land).
            // RAM-mapped slots win at zxnext.vhd:3037.
            if (config_mode_)
                return config_route_(addr);
        }
        // The slot's own source. Its identity is cached beside read_ptr_[] and
        // kept in lockstep with it (slot_space_[]); a ROM slot's half is the
        // ROM page's low bit, which is cpu_a(13) for every mapping the VHDL
        // makes (zxnext.vhd:3052, sram_rom & cpu_a(13)).
        const uint32_t sp = slot_space_[slot];
        const uint8_t* p;
        if constexpr (Write) {
            // A ROM slot's write_ptr_ is already null (:3056); the rdonly test is
            // spelled out so the decision does not depend on that bookkeeping.
            p = (read_only_[slot] || !write_ptr_[slot]) ? nullptr
                                                        : write_ptr_[slot] + (addr & 0x1FFF);
        } else {
            p = read_ptr_[slot] ? read_ptr_[slot] + (addr & 0x1FFF) : nullptr;
        }
        return RouteBits{sp,
                         static_cast<uint16_t>(
                             ((sp & 0xFFFF) == static_cast<uint32_t>(MemSpace::Kind::Rom)
                                  ? ((slots_[slot] & 1) << 13) : 0) |
                             (addr & 0x1FFF)),
                         p};
    }

    // The tail every read shares (GH #339 R1/R2): the byte, the SRAM port-A
    // data latch, the +3 floating-bus latch, the READ watchpoint. `val` is what
    // the CPU receives.
    //
    // The SRAM port-A data latch (VHDL zxnext_top_issue{2,4,5}.vhd
    // `sram_port_a_dat`, issue2:1355-1370, :1370 `zxn_ram_a_di <= sram_port_a_dat`)
    // is a REGISTER loaded only when a port-A SRAM READ completes
    // (`sram_oe_n_active='0'` and `sram_port_a_active='1'`), has no reset term,
    // and is what `cpu_di` takes when nothing else claims the cycle
    // (zxnext.vhd:1864-1865). So:
    //   * every read the arbiter serves from external SRAM loads it: RAM pages,
    //     ROM-in-SRAM, Multiface, DivMMC, alt ROM, config mode and the Layer 2
    //     mapping (`sram_req`, :3155; CPU M1, operand and data reads, and the
    //     DMA's, which use the same bus);
    //   * a read the SRAM does not answer returns it instead of 0xFF: an MMU
    //     page >= 0xE0 in slots 2-7 (`mmu_A21_A13(8)`, :2964 -> `sram_pre_active`
    //     '0', :3061) and an inactive Layer 2 page (:3102). It is NOT loaded by
    //     that read (no port-A request completes);
    //   * the dedicated bank-5 and bank-7 BRAMs (MMU pages 0x0A/0x0B/0x0E,
    //     :2961-2962, `cpu_di` from `cpu_bank5_do`/`cpu_bank7_do`, :1860-1863)
    //     suppress the SRAM cycle and leave it alone, and a write never loads
    //     it (issue2:1312,1357);
    //   * the boot ROM gates `cpu_di` only (:1856-1857), so a boot-ROM read
    //     loads it from the SRAM route underneath.
    template <uint8_t Cov>
    [[gnu::always_inline]] inline uint8_t finish_read_(uint16_t addr, const RouteBits& r) {
        uint8_t val;
        if (r.ptr) {
            val = *r.ptr;
            const uint32_t kind = r.space & 0xFFFF;
            // The boot ROM gates cpu_di only: its SRAM cycle underneath still loads the latch
            // (a real distinction, not a BRAM one; see the note above this function).
            if (kind == static_cast<uint32_t>(jnext::dbg::MemSpace::Kind::BootRom)) [[unlikely]]
                load_sram_latch_under_boot_(addr, Cov != kCovRead);
            else if (!space_is_bram(r.space))
                sram_a_dat_ = val;
        } else {
            val = sram_a_dat_;
        }
        // VHDL zxnext.vhd:4498-4509 - p3_floating_bus_dat captures cpu_di on
        // every contended memory read where mem_contend='1' AND
        // cpu_mreq_n='0', WHATEVER supplied cpu_di (the process sits on the
        // MREQ cycle, not on the SRAM arbiter). Verify9-memory class-(c) ->
        // class-(a) fix: gate via a per-page mem_contend decode
        // (zxnext.vhd:4489-4493) instead of the legacy per-16K-slot mirror. The
        // MMU register (`nr_mmu_[addr>>13]` = mem_active_page) directly drives
        // the gate so contention follows the VHDL combinational decode exactly
        // (high pages 0x10..0xFF never contend; low pages contend per machine
        // type via odd-bank / bank-5 / +3 banks->=-4 rules). Pre-fix
        // `slot_contended_[]` was set externally only on 7FFD / +3-special-paging
        // writes - NR $50/$51 RAM-mapping in slot 0/1 (e.g. NR $51,$05 mapping
        // bank 5 hi) silently missed the bank-5 contended-memory latch update.
        if (mem_contend_for_(addr)) {
            p3_floating_bus_dat_ = val;
        }
        // One gate for both watchers (GH #388): a watchpoint or a coverage client.
        if (debug_state_ && debug_state_->mem_gate_live()) [[unlikely]] {
            // Memory coverage: X for the M1's first byte, R for every other
            // read, nothing for a prefix's inner M1 (`Cov` = kCovNone).
            if constexpr (Cov != kCovNone) {
                if (jnext::dbg::MemCoverage* c = debug_state_->mem_coverage_live()) [[unlikely]]
                    cov_note_(c, addr, Cov);
            }
            // Check data breakpoints (only when breakpoints are armed and watchpoints exist)
            if (debug_state_->watchpoints_live() && debug_state_->rd_watch_armed(addr)) {
                watch_read_(addr, val);
            }
        }
        return val;
    }

    inline uint8_t altrom_sram_page_(uint16_t addr) const {
        const uint8_t a13 = static_cast<uint8_t>((addr >> 13) & 1);
        return static_cast<uint8_t>(0x0C | (sram_alt_128_n() ? 0x02 : 0x00) | a13);
    }

    /// Recompute `read_ptr_[slot]` / `write_ptr_[slot]`, then tell the
    /// debugger the slot's page may have moved (§6.1 `on_slot_remapped`).
    ///
    /// The notification is in this wrapper rather than in the body because the
    /// body has six `return`s and a seventh would be added by the next person
    /// to touch it — "every exit must remember" is exactly the shape that ships
    /// a missed one.
    void rebuild_ptr(int slot);
    void rebuild_ptr_body_(int slot);

    /// GH #276 §6.1 — tell the debugger that `slot`'s page may have moved.
    ///
    /// **EVERY function that writes `slots_[slot]` or re-points `read_ptr_[slot]`
    /// must end with this call.** A page-qualified `Mem` filter's slot-mask bit
    /// is computed from the page this reports, so a path that forgets makes that
    /// filter WRONG IN BOTH DIRECTIONS — silently: the stale page matches slots
    /// it is not in, and the live page matches none.
    ///
    /// The list is exactly two — `rebuild_ptr()` and `map_rom_physical()` — and
    /// it is CHECKED rather than trusted: `EVT-SLOT-10..16` has one row per
    /// public mapping entry point (`set_page`, `map_rom`, `map_128k_bank`,
    /// `map_plus3_bank`, and a guest `OUT (0x7FFD)` ROM select), because
    /// `map_rom_physical()` shipped without it and no row could see that. A new
    /// mapping function needs a new row.
    void notify_slot_remapped_(int slot);

    /// The ONE writer of `nr_mmu_[slot]`, and it notifies.
    ///
    /// `get_effective_page()` reads TWO arrays — `nr_mmu_` and `slots_` — and
    /// returns the first unless it holds the 0xFF ROM sentinel. So a page is only
    /// SETTLED once both are written, and `map_rom()`,
    /// `apply_legacy_rom_slots_()` and `engage_legacy_rom_paging_slot()` all write
    /// `nr_mmu_` AFTER their `map_rom_physical()` call — which means a notify from
    /// `map_rom_physical()` alone fires with the page that is about to change.
    /// Routing both arrays' writes through a notifying setter makes the rule
    /// greppable instead of remembered: `git grep 'nr_mmu_\[' src/memory/mmu.cpp`
    /// should show reads and this setter, nothing else. Caught by the EVT-SLOT-12..17
    /// invariant sweep, which compares the mask against `get_effective_page()` for
    /// all eight slots after every mapping call.
    void set_nr_mmu_(int slot, uint8_t page) {
        if (slot < 0 || slot > 7) return;
        nr_mmu_[slot] = page;
        notify_slot_remapped_(slot);
    }

    // ── GH #276 B2 — the out-of-line half of the eight watch sites ───────
    //
    // The INLINE half is the gate: `debug_state_ && watchpoints_live() &&
    // rd/wr_watch_armed(addr)` — a null test, a cached bool and one byte
    // load / shift / test (§6.1). Everything behind it is here, out of line,
    // because it runs only when an armed range could match this 8 KB slot:
    // the legacy `has_watchpoint()` scan that raises `data_bp_hit_`, and the
    // CAP-EVT precise match + ring latch.
    //
    // `val` is the byte the access carries — for a read, what the site is about
    // to return; for a write, what is about to be stored. The write form peeks
    // the PREVIOUS byte for `Event::prev` (§4.3, "one peek at the latch site,
    // so a script can undo a caught write"), which is why both are non-const
    // and why they are member functions rather than free helpers.
    void watch_read_(uint16_t addr, uint8_t val);
    void watch_write_(uint16_t addr, uint8_t val);
    // Map a ROM page into a slot without updating nr_mmu_ (callers
    // set nr_mmu_ themselves: reset() seeds 0xFF, legacy paging writes
    // the physical page for test/debugger observability).
    void map_rom_physical(int slot, uint8_t rom_page);
    // Rebuild slots 6/7 (RAM bank) from the current port_7ffd_ /
    // port_dffd_reg_ state. Mirrors VHDL zxnext.vhd:4677-4680, whose
    // update is gated on port_memory_ram_change_dly (:3814). Every
    // trigger fires this path EXCEPT an NR 0x8E write with bit 3 = 0,
    // whose suppression is honoured by the caller in write_nr_8e.
    void apply_legacy_ram_slots_();
    // Rebuild slots 0/1 (ROM area) from the current port_7ffd_ /
    // port_1ffd_ / port_eff7_reg_3_ state. Mirrors VHDL
    // zxnext.vhd:4619-4646, which fires whenever port_memory_change_dly
    // is '1' (every port 7FFD/1FFD/DFFD/EFF7 and every NR 0x8E / NR 0x8F
    // write, per :3813). Honours the port_eff7_reg_3 / RAM-at-0x0000
    // override.
    void apply_legacy_rom_slots_();
    // Convenience: rebuild both halves. Used by port 7FFD/1FFD/DFFD/EFF7
    // writes, the NR 0x8F handler, and the soft-reset path — all
    // triggers where port_memory_ram_change_dly='1' (default case).
    // NR 0x8E has its own path in write_nr_8e that calls the halves
    // independently so the bit-3=0 suppression can be honoured.
    void apply_legacy_paging_();
    // VHDL zxnext.vhd:4623-4632 — when `port_1ffd_special='1'` AND a
    // paging trigger fires, MMU0..MMU7 are ALL rewritten to the +3
    // special-paging table (one of four bank configurations selected by
    // port_1ffd_reg(2:1)). Used by every paging-trigger entry point
    // (map_128k_bank, map_plus3_bank special branch, write_port_dffd,
    // write_port_eff7, write_nr_8e, write_nr_8f) so the special-paging
    // MMU image stays current as long as the special bit is high. The
    // table layout matches VHDL :4625-4632 (banks {0,1,2,3} / {4,5,6,7}
    // / {4,5,6,3} / {4,7,6,3} for the four configurations).
    void apply_plus3_special_paging_();
    // VHDL zxnext.vhd:4653-4670 — when `port_1ffd_special_old='1'` AND
    // the new `port_1ffd_special='0'` (i.e. we just exited special
    // paging mode), MMU2/3 revert to {0x0A, 0x0B} (bank 5) and MMU4/5
    // revert to {0x04, 0x05} (bank 2). Without this, the special-mode
    // bank pages stick around and the supervisor sees stale RAM in
    // those slots. Called by every paging-trigger entry point that
    // detects the 1→0 transition before falling through to
    // apply_legacy_paging_().
    void revert_slots_2_to_5_post_special_();
    // Apply the appropriate paging update for the current
    // port_1ffd_special / port_1ffd_special_old_ pair, matching VHDL
    // zxnext.vhd:4623-4684. Three cases:
    //   * port_1ffd_special=1 → +3 special table (apply_plus3_special_paging_)
    //   * port_1ffd_special_old=1 (transition out of special mode) →
    //     revert slots 2-5 then legacy paging
    //   * else → legacy paging
    // After application, port_1ffd_special_old_ is updated to match the
    // current port_1ffd_special (mirroring VHDL :3729's capture-on-
    // memory-change-dly-low semantics with our coarser per-write model).
    // Used by every paging-trigger except write_nr_8e (which has its
    // own path so it can suppress the MMU6/7 update on bit3=0).
    void apply_paging_update_();
    // Compose the 7-bit port_7ffd_bank per VHDL zxnext.vhd:3763-3766,
    // branching on pentagon_en() / pentagon_1024_en().
    uint8_t compose_bank_() const;

    Ram& ram_;
    Rom& rom_;
    uint8_t slots_[8];      // physical page used by rebuild_ptr
    uint8_t nr_mmu_[8];     // NR 0x50–0x57 register-visible value (may be 0xFF sentinel)
    const uint8_t* read_ptr_[8];
    uint8_t*       write_ptr_[8];
    bool           read_only_[8];
    // GH #92 — per-slot "28 MHz SRAM read wait" flag, derived state kept in
    // lockstep with read_ptr_[] by rebuild_ptr()/map_rom_physical(). VHDL
    // zxnext.vhd:3171-3181 inserts one 28 MHz wait cycle (= +1 T-state at
    // cpu_speed="11") on every memory READ machine cycle whose target is
    // either the external SRAM (`sram_req_t`, :3154+:3167 - normal RAM,
    // ROM-in-SRAM, AltROM, config-mode, ROMCS) or the shared-port bank-5 BRAM
    // (`cpu_bank5_sched`, :6592). This per-slot flag covers only what the MMU
    // slot alone decides; the overlays that sit above the slot in the arbiter
    // (Multiface, DivMMC, Layer 2 mapping) are resolved in sram_read_wait28().
    // The slot reads that do NOT wait: the dedicated bank-7 BRAM (page 0x0E,
    // cpu_di <= cpu_bank7_do at :1863 - bank7_ram has its own CPU port,
    // :6670-6685, and appears nowhere in the :3175 wait expression) and
    // inactive/unpopulated pages (mmu_A21_A13(8)='1' at :3061 suppresses
    // sram_pre_active, so no sram_req). The boot ROM is not a source of its
    // own: bootrom_en only switches cpu_di (:1856), so a boot-ROM read waits
    // as the slot beneath it. 1 = wait, 0 = no wait.
    uint8_t        sram_read_wait28_[8] = {1, 1, 1, 1, 1, 1, 1, 1};
    // GH #339 - the identity of what read_ptr_[slot] points at, derived state
    // kept in lockstep with read_ptr_[] exactly like sram_read_wait28_[]:
    // written at the places that write read_ptr_[slot] (rebuild_ptr_body_(),
    // map_rom_physical()), rebuilt by load_state()'s rebuild_ptr() loop, never
    // serialised. A RAM slot is Page{slots_[slot]} (== nr_mmu_[slot]: every RAM
    // mapping goes through set_page()); a ROM slot is Rom{slots_[slot] >> 1}; a
    // slot nothing answers (an MMU page >= 0xE0 on slots 2-7, the 0xFF sentinel
    // set_page() leaves unmapped) is Floating. Computing it per fetch would cost
    // ~0.45% on boot-nextzxos; the cache costs one load.
    //
    // PACKED (pack_space_()): the hot path copies the identity as one 32-bit word.
    uint32_t slot_space_[8] = {};
    // What supplied the first opcode byte of the last instruction fetched
    // (read_m1()), packed; 0 = MemSpace::cpu() = "none recorded". Derived, not
    // serialised.
    uint32_t last_m1_ = 0;
    bool           paging_locked_ = false;
    // VHDL p3_floating_bus_dat latch (zxnext.vhd:4498-4509). Captures the
    // last contended CPU r/w data byte; surfaced through port 0x0FFD on
    // +3. Power-on default 0x00 (VHDL signal default — no explicit
    // reset clause).
    uint8_t        p3_floating_bus_dat_ = 0x00;
    // VHDL `sram_port_a_dat` (zxnext_top_issue{2,4,5}.vhd): the last byte the
    // SRAM gave port A. No reset term in the VHDL, so reset() leaves it alone;
    // its power-on value is unobservable on hardware (the first boot fetch
    // loads it), 0xFF here.
    uint8_t        sram_a_dat_ = 0xFF;
    /// A boot-ROM read loads the latch from the SRAM route underneath.
    void load_sram_latch_under_boot_(uint16_t addr, bool fetch);

    // G12-MUX-03 — Nirvana-class attribute-mux consumer (Phase B). See
    // the public attr_mux_* API above for the frame lifecycle and
    // attribute_mux.h for the VHDL citations. Physical MMU pages whose
    // bytes the ULA fetches (bank 5 pages 0x0A/0x0B, bank 7 page 0x0E --
    // see rebuild_ptr()'s bank5_vram_/bank7_bram_ + plain-ram_ branches,
    // both of which use these same logical page numbers). Every byte of
    // those pages is recorded (GH #362): the tilemap and LoRes fetch from
    // anywhere in them, not only from the ULA screen planes.
    static constexpr uint8_t  kAttrMuxBank5Page   = 0x0A;
    static constexpr uint8_t  kAttrMuxBank5HiPage = 0x0B;
    static constexpr uint8_t  kAttrMuxBank7Page   = 0x0E;

    AttributeMux   attr_mux5_;
    AttributeMux   attr_mux7_;
    SramBeamLog    sram_log_;
    // The SRAM's bytes, cached when the frame starts (the Ram never moves
    // within a frame) so a recorded store does not pay a page_ptr() call.
    const uint8_t* sram_base_ = nullptr;
    size_t         sram_size_ = 0;
    uint16_t       attr_mux_current_line_ = 0;
    // Round 4 column-accurate resolution: the coarse 7 MHz-domain hc tag
    // of a NON-CPU write — 0 in production, set by test fixtures. NOT
    // persisted across a rewind snapshot — see AttributeMux's
    // save_state/load_state doc comment for why.
    uint16_t       attr_mux_current_hc_ = 0;
    // Beam position captured at the exact write T-state (attr_mux_set_write_pos),
    // valid for that one CPU write (attr_mux_end_write).
    uint16_t       attr_mux_write_line_      = 0;
    uint16_t       attr_mux_write_hc_        = 0;
    bool           attr_mux_write_pos_valid_ = false;
    int            attr_mux_vblank_top_      = 0;

    /// Record a store into logical page `page` at `off` with the VRAM beam
    /// replay, if the page is bank 5 (0x0A/0x0B) or the bank 7 BRAM (0x0E).
    /// Keys off the logical page, which is identical for both backing stores
    /// (plain ram_ pages on standalone 48K/128K/+3, the dedicated
    /// bank5_vram_/bank7_bram_ buffers on Next machines). Cost: a page compare
    /// and one log append per write that lands there.
    ///
    /// The beam position is the CPU write's own (line, hc) when
    /// fuse_z80_writebyte() set one for THIS write (attr_mux_set_write_pos), over
    /// the on_scanline() tag, which is only refreshed between instructions and
    /// is therefore stale for any write inside an instruction that straddles a
    /// scanline boundary; otherwise the coarse tag every other writer takes
    /// (write_tag_()). The CPU's position is valid for its ONE write only --
    /// fuse_z80_writebyte() ends it with attr_mux_end_write() -- so a DMA,
    /// loader or debugger write can never inherit it (GH #278 WP4d).
    void attr_mux_record_(uint8_t page, uint16_t off, uint8_t val) {
        if (page != kAttrMuxBank5Page && page != kAttrMuxBank5HiPage
            && page != kAttrMuxBank7Page) return;
        uint16_t line, hc;
        write_tag_(line, hc);
        attr_mux_write_pos_valid_ = false;
        if (page == kAttrMuxBank7Page)
            attr_mux7_.record_write(line, hc, off, val);
        else
            attr_mux5_.record_write(
                line, hc, off + (page == kAttrMuxBank5HiPage ? 0x2000u : 0u), val);
    }

    /// The beam position tag of the write being made now: the CPU's own
    /// (line, hc) when fuse_z80_writebyte() set one for this write, else the
    /// coarse (line, hc) every other writer (DMA, loader, debugger) takes. ONE
    /// source for every beam-replay recorder (the VRAM mux and the Layer 2 SRAM
    /// log), so a write is tagged the same by both (GH #362).
    void write_tag_(uint16_t& line, uint16_t& hc) const {
        const bool own = attr_mux_write_pos_valid_;
        line = own ? attr_mux_write_line_ : attr_mux_current_line_;
        hc   = own ? attr_mux_write_hc_   : attr_mux_current_hc_;
    }

    /// Log the store of `val` to `dest` for Layer 2's beam-time fetch, if the
    /// log is recording and `dest` is a byte of the SRAM (`ram_`): not the
    /// dedicated bank 5 / bank 7 VRAM buffers of a Next machine, which Layer 2
    /// cannot fetch. Call BEFORE the store: the log keeps the byte it overwrites.
    void sram_log_write_(const uint8_t* dest, uint8_t val) {
        if (sram_log_.recording()) sram_log_record_(dest, val);
    }

    /// The rest of sram_log_write_(), out of line on purpose: Mmu::write() then
    /// only tests recording() inline, so a store the log does not record pays
    /// nothing more, and the record path is one leaf with no callee-saved
    /// register on its straight line (inlined, it took five).
    [[gnu::noinline]] void sram_log_record_(const uint8_t* dest, uint8_t val) {
        // Unsigned: a `dest` below the SRAM wraps to a huge offset and is refused too.
        const size_t off = static_cast<size_t>(dest - sram_base_);
        if (off >= sram_size_) return;
        uint16_t line, hc;
        write_tag_(line, hc);
        // recording() (tested by the caller) and the bound above are the two
        // conditions record_unchecked_() relies on: attr_mux_start_frame() sets
        // the log's bound to sram_size_.
        sram_log_.record_unchecked_(line, hc, static_cast<uint32_t>(off), *dest, val);
    }

    /// Pointer to the live bank-5 VRAM (16 KB: pages 0x0A then 0x0B,
    /// contiguous in both backing stores), wherever it lives (dedicated
    /// bank5_vram_ on Next machines, plain ram_ otherwise). Null only if
    /// ram_.page_ptr() itself would be null (defensive).
    const uint8_t* bank5_vram_baseline_ptr() const {
        if (rom_in_sram_) return bank5_vram_.data();
        return ram_.page_ptr(kAttrMuxBank5Page);
    }
    /// Same for the bank-7 lower half (8 KB, page 0x0E).
    const uint8_t* bank7_vram_baseline_ptr() const {
        if (rom_in_sram_) return bank7_bram_.data();
        return ram_.page_ptr(kAttrMuxBank7Page);
    }

    // Per-16K-slot contention mirror (see set_slot_contended() comment).
    bool           slot_contended_[4] = {false, false, false, false};
    // VHDL nr_08_contention_disable (zxnext.vhd:1114 default '0', written
    // at zxnext.vhd:5176, read back at zxnext.vhd:5906). Stored here so the
    // NR 0x08 read handler can compose bit 6 without reaching into the
    // ContentionModel (Branch D will rehome).
    bool           contention_disabled_ = false;
    // VHDL nr_8c_altrom (zxnext.vhd:387 default X"00", written at
    // zxnext.vhd:2257, read back at zxnext.vhd:6156). Hard reset copies
    // bits 3:0 into bits 7:4 (zxnext.vhd:2255); bits 3:0 themselves are
    // never cleared by reset.
    uint8_t        nr_8c_reg_ = 0;
    // VHDL machine_type_48/p3 in zxnext.vhd:2981-3008 drive sram_rom
    // selection. Stored here so current_sram_rom() can match VHDL per
    // machine type. Default ZXN_ISSUE2 matches Emulator's default Next
    // config; non-Next machines push via set_machine_type().
    MachineType    machine_type_ = MachineType::ZXN_ISSUE2;
    // V24-MEM-01 / V25-MEM-01 — machine_timing axis split (mirror of
    // VHDL eff_nr_03_machine_timing / nr_03_machine_timing). VHDL :1099
    // / :1377 default = "011" (+3 timing). Emulator::init pushes
    // tim_sel-matching-CLI-MachineType, so this default only matters
    // for unit-test fixtures that bypass Emulator.
    MachineTimingMode machine_timing_         = MachineTimingMode::TimingPlus3;
    MachineTimingMode pending_machine_timing_ = MachineTimingMode::TimingPlus3;
    // V24-MEM-NIT-01: transient load-time flag — true iff load_state
    // successfully read both schema slots for the timing pair above.
    // Not serialised; reset on entry to every load_state() call.
    bool           machine_timing_loaded_from_schema_ = false;
    uint8_t        port_7ffd_ = 0;         // last 128K paging register value
    uint8_t        port_1ffd_ = 0;         // last +3 paging register value
    // VHDL zxnext.vhd:882, 3716, 3721, 3729, 3738 — port_1ffd_special_old
    // captures the PREVIOUS value of port_1ffd_special (= port_1ffd_reg(0))
    // so the MMU update process at :4623-4684 can detect the
    // 1→0 transition (exit from +3 special paging) and revert slots 2-5
    // to defaults (:4655-4658 / :4667-4670). Reset to 0 with the rest of
    // the paging registers (VHDL :3716). jnext updates this immediately
    // before each paging-trigger entry point updates port_1ffd_, then
    // calls apply_paging_update_() which consults BOTH the new
    // port_1ffd_special and this old-value.
    bool           port_1ffd_special_old_ = false;

    // VHDL port_dffd_reg (zxnext.vhd:3688, 5 bits cpu_do(4:0)). Feeds the
    // port_7ffd_bank composition at VHDL:3764-3766. Bit 4 is the Profi
    // DFFD override (VHDL:3769); Profi mode is forced off in the VHDL
    // synthesizable build (VHDL:3797), so bit 4 is stored but has no
    // downstream effect in JNEXT. Hard-reset only per VHDL:3686-3690
    // (gated on `reset='1'`).
    uint8_t        port_dffd_reg_ = 0;
    // VHDL port_dffd_reg_6 (zxnext.vhd:877 declaration; :3694 store from
    // cpu_do(6); :4314 Multiface +3 read-mux consumer). Stored as a
    // separate single-bit flip-flop alongside port_dffd_reg, NOT folded
    // into the 5-bit vector — matches the VHDL signal split. Hard-reset
    // only per :3686-3689 (cleared inside the same `if reset='1'` clause).
    // (G148)
    bool           port_dffd_reg_6_ = false;

    // VHDL port_eff7_reg_2 / port_eff7_reg_3 (zxnext.vhd:3778-3782). Stored
    // as two separate bits in VHDL; mirrored here as a single uint8_t with
    // only bits 2 and 3 meaningful. Hard-reset only per VHDL:3777-3779.
    // bit 3 → RAM-at-0x0000 mode (MMU0/1 = 0x00/0x01 on next paging change,
    //         VHDL:4636-4644).
    // bit 2 → disables Pentagon-1024 extension (VHDL:3801).
    bool           port_eff7_reg_2_ = false;
    bool           port_eff7_reg_3_ = false;

    // VHDL nr_8f_mapping_mode (zxnext.vhd:888 default "00", written at
    // zxnext.vhd:3790-3792, read back at zxnext.vhd:6162). VHDL has NO
    // reset process — the value persists across both hard and soft reset.
    // The default member init below models the FPGA-configuration-time
    // power-on value.
    uint8_t        nr_8f_mode_ = 0;

    // Layer 2 read/write-over state. VHDL zxnext.vhd:905-912 carries separate
    // wr_en and rd_en signals but a SHARED segment register
    // (port_123b_layer2_map_segment, one 2-bit signal used by both directions).
    // The arbiter at zxnext.vhd:3077 selects between them on cpu_rd_n — the
    // two directions are mutually exclusive per cycle.
    bool    l2_write_enable_  = false;
    bool    l2_read_enable_   = false;  // port 0x123B bit 2 (VHDL zxnext.vhd:3918)
    uint8_t l2_segment_mask_  = 0;     // bitmask: bit 0=seg0, bit 1=seg1, bit 2=seg2 (shared)
    uint8_t l2_segment_raw_   = 0;     // raw 2-bit segment (VHDL :3920) — kept alongside the mask for the read-back composition (zxnext.vhd:3933)
    uint8_t l2_bank_          = 8;     // 16K bank base (from NextREG 0x12)
    // VHDL zxnext.vhd:3914-3923 — port 0x123B latches:
    //   bit 1 = enable (display); also fed by NR 0x69 bit 7 alias at :3924-3925
    //   bit 3 = map_shadow — when 1, CPU L2 map reads/writes use NR 0x13 bank
    //   bits 2:0 (when bit 4 = 1) = offset register
    bool    l2_enable_        = false;
    bool    l2_map_shadow_    = false;
    uint8_t l2_offset_        = 0;     // 3-bit, added to segment at :2967
    uint8_t l2_shadow_bank_   = 11;    // mirror of NR 0x13 (VHDL :2968)

    // NR 0x03 config_mode + NR 0x04 romram_bank mirror (pushed by Emulator
    // from NextReg handlers). Default false because these signals only exist
    // on the Next; Emulator::init() activates config_mode for ZXN machines
    // after nextreg_.reset() (which sets nr_03_config_mode_=true per VHDL
    // zxnext.vhd:1102). For non-Next machines we must not route through
    // SRAM bank 0 at boot — they have no NextREG.
    bool    config_mode_        = false;
    uint8_t nr_04_romram_bank_  = 0;
    bool    rom_in_sram_        = false;  // serve ROM slots from ram_ pages 0..7 (Next only)

    // Boot ROM overlay — internal 8 KB buffer (VHDL zxnext.vhd:3199-3204
    // hardwires bootrom to cpu_a(12:0)). set_boot_rom() copies any source
    // size into this buffer with zero-pad / truncate so the read path can
    // unconditionally mask `addr & 0x1FFF` for the VHDL mirror semantics.
    std::vector<uint8_t> boot_rom_buf_;
    const uint8_t* boot_rom_ = nullptr;
    size_t boot_rom_size_ = 0;
    bool boot_rom_en_ = false;

    // DivMMC overlay (non-owning pointer, set by Emulator)
    DivMmc* divmmc_ = nullptr;

    // Multiface overlay (Wave 1 E, non-owning pointer, set by Emulator).
    // Sits above DivMMC in the SRAM arbiter per VHDL zxnext.vhd:2937.
    Multiface* multiface_ = nullptr;

    // Debugger state (non-owning pointer, set by Emulator)
    DebugState* debug_state_ = nullptr;

    // Out-of-line DivMMC helpers (defined in mmu.cpp to avoid circular include)
    /// Is the DivMMC overlay on right now? A one-line function, here and not in
    /// the header only because DivMmc is incomplete in this one (the linker
    /// inlines it into read()).
    bool divmmc_is_active_(bool fetch) const;
    /// The DivMMC arm of route_bits_() for an ACTIVE overlay: the route from
    /// `DivMmc::overlay_at()`.
    RouteBits divmmc_route_(uint16_t addr, bool write) const;
    /// The Layer 2 read mapping's route at `addr` (a mapped address): the page
    /// arithmetic of zxnext.vhd:2966-2971 and the inactive-page gate :3101-3102.
    RouteBits layer2_route_(uint16_t addr) const;
    /// The alternate ROM's route at a ROM-mapped `addr` below 0x4000 (:3116-3122).
    RouteBits altrom_route_(uint16_t addr) const;
    /// The config-mode window's route at a ROM-mapped `addr` below 0x4000 (:3044-3050).
    RouteBits config_route_(uint16_t addr) const;

    // Out-of-line Multiface overlay helpers — defined in mmu.cpp so
    // multiface.h does not need to be pulled into mmu.h's transitive
    // include set (the hot-path read/write inlines stay branch-light).
    bool    mf_overlay_active_() const;
    /// The Multiface arm of route_bits_(): ROM half below 0x2000, RAM above.
    RouteBits mf_route_(uint16_t addr) const;
    void    mf_ram_write_(uint16_t addr, uint8_t val);
};
