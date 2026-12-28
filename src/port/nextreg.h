#pragma once
#include <cstdint>
#include <array>
#include <functional>

// ZX Spectrum Next NextREG register file.
// Accessed via ports 0x243B (select) and 0x253B (data).
namespace jnext { namespace save { class StateDesc; } }
namespace jnext { namespace dbg { enum class EventSource : uint8_t; } }
class DebugState;

class NextReg {
public:
    NextReg();
    void reset();

    void    select(uint8_t reg);          // write to port 0x243B
    uint8_t read_selected();              // read from port 0x253B
    void    write_selected(uint8_t val);  // write to port 0x253B
    uint8_t selected() const { return selected_; }  // current pointer (VHDL nr_register)

    uint8_t read(uint8_t reg);
    void    write(uint8_t reg, uint8_t val);

    // Install a handler called when a specific register is written.
    // Contract: the handler returns the canonical byte that NextReg::write
    // stores into regs_[reg]. Handlers that don't need to canonicalise
    // (subsystem stores raw byte verbatim, or there's a dedicated
    // read_handler) should `return v;` to preserve last-write-wins
    // semantics. Handlers that mask reserved bits or compose canonical
    // state should `return masked_byte;` so subsequent reads read back
    // the VHDL-faithful value. G56 closure (Option C strategy b1).
    void set_write_handler(uint8_t reg, std::function<uint8_t(uint8_t)> fn);

    // Install a handler called when a specific register is read.
    // The handler returns the dynamic value; if no handler is set, the cached
    // value from regs_[] is returned.
    void set_read_handler(uint8_t reg, std::function<uint8_t()> fn);

    // Install a read handler whose read MUTATES emulated state — a VHDL read-side
    // effect (NR 0x2C / 0x2E latch the Pi-I2S low bits into the NR 0x2D shadow,
    // zxnext.vhd:6594-6603). Such a register CANNOT be handed to the debugger's
    // read handler, because the debugger reads registers en masse and must never
    // perturb the machine it is observing.
    //
    // So a destructive handler may only be installed together with a `peek_fn`
    // that returns the SAME value with no side effect. peek() refuses to call a
    // destructive read handler, so a future destructive register cannot silently
    // acquire a debugger that writes to the machine — the API makes it impossible
    // to declare one without also saying how to observe it safely.
    void set_destructive_read_handler(uint8_t reg,
                                      std::function<uint8_t()> read_fn,
                                      std::function<uint8_t()> peek_fn);

    /// Observe a register WITHOUT side effects and WITHOUT logging: the debugger's
    /// read.
    ///
    /// read() is the Z80's read — it runs the read handler, which for NR 0x2C/0x2E
    /// latches state, and it emits a trace line. A debugger panel that sweeps all
    /// 256 registers several times a second would therefore corrupt the NR 0x2D
    /// sample the guest is about to read, and would fabricate ~1000 phantom reads a
    /// second into the very log used to diagnose NextREG traffic. peek() is the same
    /// value with neither consequence.
    uint8_t peek(uint8_t reg) const;

    /// True if reading this register through read() mutates emulated state.
    bool read_is_destructive(uint8_t reg) const { return destructive_read_[reg]; }

    // Direct access to cached register value (bypasses read handler).
    //
    // This is the LAST BYTE WRITTEN to that NextREG number, and nothing more. It is
    // NOT the register's value: many registers are not owned by their cache (NR 0x69
    // bit 7 is the Layer 2 enable FF, which port 0x123B also latches; NR 0x15
    // recomposes priority and sprite_en from the renderer; NR 0x6B is the live
    // tilemap control). Reading those from here yields a stale byte — which is
    // exactly what made the debugger report Layer 2 as OFF while displaying its
    // graphics (Task 40). To observe a register, use peek(). cached() is for the
    // read handlers themselves, which own the "last written" half of the value.
    uint8_t cached(uint8_t reg) const { return regs_[reg]; }

    // VHDL nr_03_config_mode state (zxnext.vhd:1102 default '1' at power-on,
    // transitioned only by NR 0x03 writes via bits[2:0] — see zxnext.vhd:5147-5151):
    //   bits[2:0] = 111   → config_mode = 1 (re-enter)
    //   bits[2:0] = 001-100 → config_mode = 0 (exit; also commits machine_type)
    //   bits[2:0] = 000   → no change
    // Owned by NextReg so it survives selected register shuffling. The rule
    // engine itself lives in Emulator's NR 0x03 write_handler, which calls
    // apply_nr_03_config_mode_transition() with the written low 3 bits.
    bool nr_03_config_mode() const { return nr_03_config_mode_; }
    void apply_nr_03_config_mode_transition(uint8_t low3);

    // VHDL nr_04_romram_bank (zxnext.vhd:1104 default 0x00, written by NR 0x04).
    // Selects the 8 KB SRAM bank that CPU accesses to 0x0000-0x3FFF are routed
    // through while config_mode=1 (see zxnext.vhd:3044-3050). Owned by NextReg
    // so the value survives selected-register shuffling; the MMU consults the
    // Emulator-pushed mirror rather than reaching back through NextReg.
    // The NR 0x04 write handler applies the board's mask: issue 5 takes all 8
    // bits (:5732), older boards force bit 7 to 0 (:5717). A bank past the
    // modelled SRAM (issue 5, bank >= 0x80) reaches no page: writes are lost.
    uint8_t nr_04_romram_bank() const { return nr_04_romram_bank_; }
    void    set_nr_04_romram_bank(uint8_t v) { nr_04_romram_bank_ = v; }

    // VHDL nr_03_machine_timing (zxnext.vhd:1099 default "011") — 3-bit ULA/
    // machine timing selector updated from NR 0x03 bits[6:4] under the gate
    // at zxnext.vhd:5124 (bit 7 = 1, user_dt_lock = 0, bit 3 = 0). Composed
    // into the NR 0x03 read at zxnext.vhd:5894.
    uint8_t nr_03_machine_timing() const { return nr_03_machine_timing_; }
    void    set_nr_03_machine_timing(uint8_t v) { nr_03_machine_timing_ = v & 0x07; }

    // VHDL nr_03_user_dt_lock (zxnext.vhd:1100 default '0') — 1-bit lock state
    // XOR-toggled by every NR 0x03 write with bit 3 = 1 (zxnext.vhd:5135).
    // Once set, gates further machine-timing writes (zxnext.vhd:5124).
    // Composed as bit 3 of the NR 0x03 read (zxnext.vhd:5894).
    bool nr_03_user_dt_lock() const { return nr_03_user_dt_lock_; }
    void set_nr_03_user_dt_lock(bool v) { nr_03_user_dt_lock_ = v; }

    // VHDL nr_03_machine_type (zxnext.vhd:1103 default "011") — 3-bit machine
    // type selector updated from NR 0x03 bits[2:0] when config_mode=1 at
    // write time (zxnext.vhd:5137-5145). Composed as bits[2:0] of the NR 0x03
    // read (zxnext.vhd:5894).
    uint8_t nr_03_machine_type() const { return nr_03_machine_type_; }
    void    set_nr_03_machine_type(uint8_t v) { nr_03_machine_type_ = v & 0x07; }

    // G88: NMI return-address shadow latch (NR 0xC2 = LSB, NR 0xC3 = MSB).
    // Called from Z80Cpu::on_nmi_servicing at the moment of NMI servicing —
    // mirrors VHDL Z80N_command_s = NMIACK_LSB/MSB & cpu_wr_n='0' write
    // path at zxnext.vhd:2050-2085 + 6232-6236. Bypasses write_handlers_
    // because this is a hardware-internal capture, not a software write to
    // NR 0xC2/0xC3 via the 0x243B/0x253B port path.
    void set_nmi_return_address(uint16_t pc);

    // ── GH #276 B2 §4.3 — the ONE NextRegWrite hook, for every writer ────
    //
    // write() is the single point every NR write passes through — the CPU's
    // deferred queue, a Copper MOVE, a DMA transfer with 0x253B as its I/O
    // destination, and the debugger itself — which is why §4.3 puts the hook
    // there instead of at four call sites.
    //
    // It is gated on `DebugState::guest_access()`, so a debugger write fires no
    // event ON ITSELF (§4.2a: a panel's `nextreg().write()` and a script's
    // `nextreg_write` both run outside the guest's execution, the latter under
    // the delivery's `InspectionScope`). That gate is the whole of the
    // "a debugger write is not an event" rule for this kind.
    void set_debug_state(DebugState* ds) { debug_state_ = ds; }

    /// Who is writing right now — §4.3's `source`. Default `Cpu`.
    ///
    /// SET BY THE NON-CPU WRITERS, which are the two that can be identified at
    /// all: `Copper::execute` brackets its MOVE (it already brackets it for
    /// `active_move_hc`), and `Emulator`'s `dma_.write_io` lambda brackets a DMA
    /// I/O write. Both SAVE AND RESTORE the previous value rather than resetting
    /// to `Cpu`, because a MOVE to NR 0x02 re-enters the register file through
    /// `soft_reset()` and a hard reset to `Cpu` would mis-tag the nested writes.
    ///
    /// A `Copper` write is DELIBERATELY NOT LATCHED HERE: §4.3 requires a MOVE
    /// to raise `Copper{Move}` and `NextRegWrite{source=Copper}` from ONE latch
    /// entry, fanned out at the drain, and that entry is the Copper site's.
    /// Latching here as well would put two entries in the ring for one write.
    void set_write_source(jnext::dbg::EventSource s) { write_source_ = s; }
    jnext::dbg::EventSource write_source() const { return write_source_; }

    /// The core version NR 0x01 / NR 0x0E report (the VHDL g_version /
    /// g_sub_version generics, zxnext.vhd:5888, :5918): 0x32 / 0x03 = 3.02.03 by
    /// default; --experimental-core-30303 sets 0x33 / 0x03 (GH #630). Held as
    /// configuration, applied by reset() and re-applied after load_state(), so a
    /// state saved under the other setting cannot bring back the other number.
    void set_core_version(uint8_t version, uint8_t sub_version) {
        core_version_ = version;
        core_sub_version_ = sub_version;
        regs_[0x01] = version;
        regs_[0x0E] = sub_version;
    }

    /// The board issue NR 0x0F reports (the VHDL g_board_issue generic,
    /// zxnext.vhd:5920-5921): 0 = issue 2 (default), 2 = issue 4, 3 = issue 5
    /// (GH #656). Configuration like the core version: applied by reset() and
    /// re-applied after load_state().
    void set_board_issue(uint8_t issue) {
        board_issue_ = issue;
        regs_[0x0F] = issue;
    }
    uint8_t board_issue() const { return board_issue_; }

    void save_state(class StateWriter& w) const;
    void load_state(class StateReader& r);

    /// GH #27 S3 — the ONE field list (design §9.2).
    void describe_state(jnext::save::StateDesc& d);

private:
    uint8_t core_version_     = 0x32;  // NR 0x01 (g_version)
    uint8_t core_sub_version_ = 0x03;  // NR 0x0E (g_sub_version)
    uint8_t board_issue_      = 0;     // NR 0x0F (g_board_issue)
    std::array<uint8_t, 256> regs_{};
    uint8_t selected_ = 0x24;  // VHDL zxnext.vhd:4594-4596 reset default
    bool nr_03_config_mode_ = true;  // VHDL zxnext.vhd:1102 power-on default '1'
    uint8_t nr_04_romram_bank_ = 0;  // VHDL zxnext.vhd:1104 power-on default 0x00
    uint8_t nr_03_machine_timing_ = 0x03;  // VHDL zxnext.vhd:1099 "011" default
    bool    nr_03_user_dt_lock_   = false; // VHDL zxnext.vhd:1100 '0' default
    uint8_t nr_03_machine_type_   = 0x03;  // VHDL zxnext.vhd:1103 "011" default
    std::array<std::function<uint8_t(uint8_t)>, 256> write_handlers_{};
    std::array<std::function<uint8_t()>, 256> read_handlers_{};
    // Side-effect-free twins of the read handlers that mutate state, plus the flag
    // that lets peek() refuse to call one it has no twin for. See peek().
    std::array<std::function<uint8_t()>, 256> peek_handlers_{};
    std::array<bool, 256> destructive_read_{};

    // APPENDED (GH #276 B2), never interleaved — and NOT part of the saved
    // state: both are host-side debugger wiring, not emulated machine state.
    DebugState* debug_state_ = nullptr;
    jnext::dbg::EventSource write_source_;   // initialised in the constructor

    /// The out-of-line latch. Reached only when the gate above passed.
    void latch_nr_write_(uint8_t reg, uint8_t val);
};
