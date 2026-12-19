#pragma once
#include <cstdint>
#include <functional>
#include <vector>
#include "cpu/z80_cpu.h"
#include "debug/breakpoints.h"   // WatchType (GH #222)

class DebugState;

struct PortHandler {
    uint16_t mask;
    uint16_t value;
    std::function<uint8_t(uint16_t port)>            read;
    std::function<void(uint16_t port, uint8_t val)>  write;
};

// ZX Spectrum I/O port dispatcher using address-line mask/value matching.
// ZX ports are decoded by address line masking, not full 16-bit compare.
class PortDispatch : public IoInterface {
public:
    PortDispatch();

    /// Remove all registered handlers (used before re-registering on reset).
    void clear_handlers() { handlers_.clear(); }

    void register_handler(uint16_t mask, uint16_t value,
                          std::function<uint8_t(uint16_t)>           rd,
                          std::function<void(uint16_t, uint8_t)>     wr);

    uint8_t read(uint16_t port) const;
    void    write(uint16_t port, uint8_t val);

    /// A port read made BY THE EMULATED MACHINE: the CPU's `IN` (in() forwards
    /// here) and the DMA's I/O-source read (Emulator's `dma_.read_io`). This is
    /// read() plus the RZX hooks below — a playback answers the read from the
    /// recording, a recording captures its value — and nothing else, so the DMA
    /// takes none of the CPU's bus cycle: that is in z80_cpu.cpp's
    /// fuse_z80_readport(), around the call to in().
    ///
    /// read() itself stays hook-free, because it is also every tool's read — the
    /// debugger's port_in() and the tests — and an RZX holds only what the
    /// machine read (GH #283: the DMA used to call read() and so was neither
    /// recorded nor replayed). Writes need no twin: an RZX records no OUTs, so
    /// out() is write() and the DMA's `write_io` already takes the same path.
    uint8_t guest_read(uint16_t port);

    /// Set a default read callback for unmatched ports (e.g. floating bus).
    /// If not set, unmatched reads return 0xFF.
    void set_default_read(std::function<uint8_t(uint16_t)> cb) { default_read_ = std::move(cb); }

    /// Debugger state — set by Emulator::init(), exactly as Mmu is, so an
    /// I/O watchpoint can raise the same data-breakpoint latch a memory
    /// watchpoint does (GH #222). Null in a standalone PortDispatch, which is
    /// what every port unit test uses.
    void set_debug_state(DebugState* ds) { debug_state_ = ds; }

    /// IO observers — invoked unconditionally on every IN/OUT BEFORE the
    /// regular handler dispatch, regardless of whether a handler matches.
    /// Used by peripherals whose VHDL decode runs in parallel with the
    /// rest of the port matrix and produces side effects (not a returned
    /// value), e.g. the Multiface's `port_mf_enable / port_mf_disable`
    /// strobes (zxnext.vhd:2615-2616): the same port LSB also feeds
    /// Kempston joystick / DAC handlers that win the most-specific-wins
    /// dispatch, but the MF state machine must still see the strobe.
    /// Multiple observers may be installed; they run in registration
    /// order. Observer return values are ignored.
    void add_io_observer(std::function<void(uint16_t /*port*/, bool /*is_read*/)> cb) {
        io_observers_.push_back(std::move(cb));
    }
    void clear_io_observers() { io_observers_.clear(); }

    /// Decline the current write dispatch. May only be called from inside a
    /// write handler, and must be that handler's LAST action before returning.
    /// It signals that the handler's hardware decode does not exist right now
    /// (its io_en gate is off), so dispatch falls through to the
    /// next-most-specific matching handler — mirroring the VHDL, where the
    /// port decodes run in PARALLEL and a decode ANDed with a cleared
    /// internal_port_enable bit (zxnext.vhd:2392-2450) simply drops out of
    /// the equation set, leaving any overlapping decode to fire instead.
    /// Example (G146): with NR 0x84 bit 2 clear, the Soundrive-SD2 decode of
    /// low byte 0xF1 vanishes and OUT 0x7FF1 becomes a plain port 0x7FFD
    /// paging write (zxnext.vhd:2708, 2718-2725).
    void decline_write() { write_declined_ = true; }

    // IoInterface implementation
    uint8_t in(uint16_t port) override;
    void    out(uint16_t port, uint8_t val) override;

    /// Z80N NEXTREG-opcode write path (GH #54). Installed by
    /// Emulator::init() alongside the 0x243B/0x253B handlers; it writes the
    /// register named by the opcode operand DIRECTLY into the NextReg file,
    /// leaving the port-0x243B select latch alone — see
    /// IoInterface::nextreg_opcode_write for the VHDL citation. When unset
    /// (a PortDispatch used standalone in a test), the base-class port-pair
    /// fallback is used.
    ///
    /// No I/O watchpoint fires on this route, and that is faithful rather than
    /// an omission (GH #222): the opcode never touches the I/O bus — the VHDL
    /// drives the NextReg fabric directly from the Z80N strobes — so there is
    /// no port access for a port watchpoint to see. A user watching NextREG
    /// traffic wants ports 0x243B / 0x253B, which this deliberately is not.
    std::function<void(uint8_t /*reg*/, uint8_t /*val*/)> nextreg_opcode_write_cb;

    void nextreg_opcode_write(uint8_t reg, uint8_t val) override {
        if (nextreg_opcode_write_cb) nextreg_opcode_write_cb(reg, val);
        else IoInterface::nextreg_opcode_write(reg, val);
    }

    /// Core 3.03.03 `NEXTREG A,n` read (see IoInterface::nextreg_opcode_read).
    /// Like the write, no port watchpoint and no RZX override: not an I/O-bus access.
    std::function<uint8_t(uint8_t /*reg*/)> nextreg_opcode_read_cb;

    uint8_t nextreg_opcode_read(uint8_t reg) override {
        if (nextreg_opcode_read_cb) return nextreg_opcode_read_cb(reg);
        return IoInterface::nextreg_opcode_read(reg);
    }

    /// RZX playback: if set, every guest_read() — the CPU's IN and the DMA's
    /// port read — returns the value from this callback instead of dispatching.
    std::function<uint8_t(uint16_t)> rzx_in_override;

    /// RZX recording: if set, called after each guest_read() with its value.
    std::function<void(uint8_t)> rzx_in_record;

private:
    /// Raise the data-breakpoint latch if `port` is watched for `type`
    /// (WatchType::IO_READ / IO_WRITE). Out of line in the .cpp: read() and
    /// write() are already out of line, and the gate order here is the one the
    /// eight Mmu watchpoint sites use — null pointer, then
    /// DebugState::watchpoints_live() (GH #219: breakpoints LIVE, not
    /// "debugger window open" — and the access is the emulated machine's, not
    /// a panel's), then port_watch_armed() (GH #276 §6, which replaced
    /// has_any_watchpoints() — see the .cpp), and only then the scan.
    void check_io_watchpoint_(uint16_t port, WatchType type) const;

    /// GH #276 B2 §4.3 — latch a `Port` event for the boundary drain.
    ///
    /// SEPARATE from check_io_watchpoint_() above, and called at a different
    /// point for a read, because §4.3 requires a read to carry the value
    /// RETURNED: "read value latched after dispatch". The legacy I/O watchpoint
    /// keeps firing BEFORE dispatch, which is where it has always fired and
    /// where its only observable — `data_bp_hit_`, consumed at the instruction
    /// boundary — cannot tell the difference.
    void latch_port_(uint16_t port, uint8_t val, bool is_write) const;

    /// The dispatch half of read(), split out so the latch above has exactly
    /// one place to sit. read() had three returns; a gate copied into each is
    /// three chances to miss one.
    uint8_t read_dispatch_(uint16_t port) const;

    std::vector<PortHandler> handlers_;
    std::function<uint8_t(uint16_t)> default_read_;
    // Set by decline_write(); cleared by write() immediately before each
    // handler invocation and tested immediately after it returns, so the
    // flag is only meaningful across a single handler call.
    bool write_declined_ = false;
    // Observers carry side-effect-only callbacks (peripheral state mutation
    // via captured refs); read() is `const` for the public API but observer
    // calls necessarily mutate. Marking the vector mutable keeps the
    // existing const contract for the IoInterface read().
    mutable std::vector<std::function<void(uint16_t, bool)>> io_observers_;

    // APPENDED, not interleaved (GH #222): the members above keep the offsets
    // they had before I/O watchpoints existed.
    DebugState* debug_state_ = nullptr;
};
