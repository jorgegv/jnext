#include "port_dispatch.h"
#include "core/log.h"
#include "debug/debug_state.h"
#include "debug/event_table.h"

PortDispatch::PortDispatch() {
    // All port handlers are registered by Emulator::init() which calls
    // clear_handlers() first. No constructor stubs needed.
}

void PortDispatch::register_handler(uint16_t mask, uint16_t value,
    std::function<uint8_t(uint16_t)> rd,
    std::function<void(uint16_t, uint8_t)> wr) {
    handlers_.push_back({mask, value, std::move(rd), std::move(wr)});
}

// I/O watchpoints (GH #222) — the port-side twin of the Mmu's memory
// watchpoint sites, raising the SAME latch so the user gets the same
// behaviour: the emulator's hot loop consumes data_bp_hit() after the
// instruction that made the access has completed, and pauses there.
//
// Placed in read()/write() rather than in()/out(): those two are the ONE
// choke point every bus access reaches. `in`/`out` are only the CPU's
// IN/OUT; the DMA's own port transfers reach read()/write() without them
// (emulator.cpp's dma_.read_io, through guest_read(), and dma_.write_io), and
// so does a handler that nests a port write. Watching a port and missing the
// DMA's accesses to it would be the wrong answer for a debugger.
void PortDispatch::check_io_watchpoint_(uint16_t port, WatchType type) const {
    // watchpoints_live(), not armed() — armed() AND the access being the
    // emulated machine's rather than the debugger's own, so a panel or a tool
    // probing a port cannot raise the latch. Same gate the eight Mmu sites
    // take, for the same reason.
    // GH #276 §6 — port_watch_armed() replaces has_any_watchpoints() here for
    // the same reason the MMU's slot mask replaced it: it is true only when a
    // PORT watch is armed (a legacy I/O watchpoint or a CAP-EVT `Port`
    // subscription), so a memory-only watchpoint no longer opens this gate and
    // then fails the scan on every port access.
    //
    // PURE COST **IN THIS FUNCTION**, and the scope matters: widening THIS gate
    // back to has_any_watchpoints() gives the same answer on every input, because
    // the `has_io_watchpoint()` scan below rejects exactly what the narrower flag
    // skips — so that one mutation survives the suite, correctly. Widening the
    // CAP-EVT `Port` latch gates in read()/write()/in() the same way does NOT:
    // they have no second scan behind them, and EVT-PORT-02/03/11 fail. The claim
    // is about this function, not about the flag.
    if (!debug_state_ || !debug_state_->watchpoints_live()) return;
    if (!debug_state_->port_watch_armed()) return;
    if (!debug_state_->breakpoints().has_io_watchpoint(port, type)) return;
    debug_state_->set_data_bp_hit(true);
    debug_state_->set_data_bp_addr(port);
    // CTL-13's evidence — see DebugState::note_watch_stop().
    debug_state_->note_watch_stop(port, type == WatchType::IO_WRITE);
}

// GH #276 B2 §4.3 — the CAP-EVT `Port` latch. The payload always carries what
// the guest actually put on the bus (the full 16-bit port); masking is the
// filter's job.
void PortDispatch::latch_port_(uint16_t port, uint8_t val, bool is_write) const {
    jnext::dbg::EventTable* t = debug_state_->event_table();
    if (!t) return;
    const jnext::dbg::Access a =
        is_write ? jnext::dbg::Access::Write : jnext::dbg::Access::Read;
    if (!t->port_would_match(port, a)) return;
    jnext::dbg::LatchEntry e;
    e.kind   = jnext::dbg::EventKind::Port;
    e.access = a;
    e.addr   = port;
    e.value  = val;
    debug_state_->latch_event(e);
}

// Count set bits in a 16-bit mask (handler specificity).
static int mask_specificity(uint16_t mask) {
    int n = 0;
    while (mask) { n += mask & 1; mask >>= 1; }
    return n;
}

// Most-specific-match-wins dispatch.
//
// VHDL zxnext.vhd uses exclusive one-hot decode: each port address
// maps to exactly one handler signal. When the emulator has overlapping
// mask/value ranges (e.g. 128K 0x8002/0x0000 and +3 0xF002/0x1000 both
// match 0x1FFD), the handler with the most bits in its mask is the most
// constrained decode and wins — matching the VHDL behaviour where the
// tighter equation takes priority.
//
// For reads: if the best handler has no read callback, fall through to
// the next most-specific handler that does (this models write-only ports
// like Pentagon 0xDFFD where reads go to the AY handler per VHDL 2771).

uint8_t PortDispatch::read(uint16_t port) const {
    check_io_watchpoint_(port, WatchType::IO_READ);
    const uint8_t val = read_dispatch_(port);
    // §4.3 — AFTER dispatch, so `Event::value` is the byte the guest got.
    if (debug_state_ && debug_state_->watchpoints_live() &&
        debug_state_->port_watch_armed())
        latch_port_(port, val, /*is_write=*/false);
    return val;
}

uint8_t PortDispatch::read_dispatch_(uint16_t port) const {
    // IO observers run unconditionally before dispatch (Wave 1 B2 — MF
    // port-strobe). Observers are side-effect-only; their return values
    // never affect the dispatched read value.
    for (const auto& obs : io_observers_) obs(port, /*is_read=*/true);

    // Collect all matching handlers sorted by specificity (most bits first).
    // In practice there are at most 2-3 matches; a simple scan is fine.
    const PortHandler* best = nullptr;
    int best_bits = -1;
    for (const auto& h : handlers_) {
        if ((port & h.mask) == h.value) {
            int bits = mask_specificity(h.mask);
            if (bits > best_bits && h.read) {
                best = &h;
                best_bits = bits;
            }
        }
    }
    // The should_log() guards below are load-bearing for performance, not
    // style. spdlog gates the level INSIDE the callee for the
    // format-string-with-arguments overload — logger::log(source_loc, level,
    // format_string_t<Args...>, Args&&...) forwards straight to log_(), and
    // only log_() calls should_log() (third_party/spdlog/include/spdlog/
    // logger.h:326-327). The gated overloads exist only for the plain
    // string_view no-args form. So an unguarded trace() here marshals
    // source_loc + string_view + the argument pack and makes an out-of-line
    // call on EVERY port access with tracing off. read() peaks at 929k/s.
    // Same idiom as Multiface::clk (src/peripheral/multiface.cpp:61,191).
    //
    // should_log() alone is equivalent to the callee's `should_log(lvl) ||
    // tracer_.enabled()` because jnext never calls enable_backtrace() — if
    // that ever changes, these guards must gain the tracer_ term too.
    const bool trace_on = Log::port()->should_log(spdlog::level::trace);
    if (best) {
        uint8_t val = best->read(port);
        if (trace_on) Log::port()->trace("IN  port={:#06x} -> {:#04x}", port, val);
        return val;
    }
    if (default_read_) {
        uint8_t val = default_read_(port);
        if (trace_on) Log::port()->trace("IN  port={:#06x} -> {:#04x} (default/floating)", port, val);
        return val;
    }
    if (trace_on) Log::port()->trace("IN  port={:#06x} -> 0xFF (unhandled)", port);
    return 0xFF;
}

void PortDispatch::write(uint16_t port, uint8_t val) {
    check_io_watchpoint_(port, WatchType::IO_WRITE);
    // A write's value is known before dispatch, so unlike a read there is
    // nothing to wait for.
    if (debug_state_ && debug_state_->watchpoints_live() &&
        debug_state_->port_watch_armed())
        latch_port_(port, val, /*is_write=*/true);

    // Guarded for the same reason as read() above; write() peaks at 154k/s.
    if (Log::port()->should_log(spdlog::level::trace))
        Log::port()->trace("OUT port={:#06x} <- {:#04x}", port, val);
    for (const auto& obs : io_observers_) obs(port, /*is_read=*/false);
    // Most-specific-match-wins, with decline fall-through: a handler whose
    // hardware decode gate (io_en) is off may call decline_write() to have
    // dispatch retry with the next-most-specific matching handler. This
    // mirrors the VHDL parallel decodes, where a decode ANDed with a cleared
    // internal_port_enable bit drops out and an overlapping decode fires
    // instead (see decline_write() in port_dispatch.h; G146).
    //
    // Handler order: descending mask specificity; among equal specificity,
    // registration order (same tie-break as the single-winner scan used
    // before decline support: strict `bits > best_bits` keeps the earliest).
    int prev_bits = 17;      // sentinel above any 16-bit mask specificity
    size_t prev_idx = 0;
    for (;;) {
        const PortHandler* best = nullptr;
        int best_bits = -1;
        size_t best_idx = 0;
        for (size_t i = 0; i < handlers_.size(); ++i) {
            const auto& h = handlers_[i];
            if ((port & h.mask) != h.value || !h.write) continue;
            const int bits = mask_specificity(h.mask);
            // Skip handlers already tried (ordered at or before the previous
            // pick in the descending-specificity / registration order).
            if (bits > prev_bits || (bits == prev_bits && i <= prev_idx)) continue;
            if (bits > best_bits) {
                best = &h;
                best_bits = bits;
                best_idx = i;
            }
        }
        if (!best) {
            // No (further) handler — write dropped. Reset the flag so the
            // invariant "write_declined_ is false whenever write() returns"
            // holds even on this path: a handler may legally nest a full
            // port write (e.g. a DMA burst triggered from an OUT, via
            // Emulator's dma_.write_io -> port_.write), and a leaked TRUE
            // from the nested dispatch would make the outer loop believe
            // ITS handler had declined.
            write_declined_ = false;
            return;
        }
        write_declined_ = false;
        // GH #230: copy the callable out of the vector before invoking it, for
        // the same reason NextReg::write does — a port write that reaches
        // NR 0x02 bit 0 re-enters Emulator::init() through soft_reset(), and
        // init() calls clear_handlers() here, destroying `handlers_` and with
        // it the std::function currently executing.
        //
        // The route is narrow but real: the CPU's own OUT ($253B) cannot get
        // here synchronously, because Emulator holds defer_cpu_nr_writes_ for
        // the whole of cpu_.execute() and the port handler only queues the
        // write. What remains is a DMA burst with an I/O destination of port
        // 0x253B (Dma::execute_burst -> dma_.write_io -> here), which runs
        // outside that window.
        //
        // `best` itself is not dereferenced after the call — best_bits /
        // best_idx are already copies — so the callable is the only thing
        // needing to outlive the invocation. The copy allocates nothing for
        // any handler registered today: all but one capture `this` alone,
        // and the exception — the magic-port writer in Emulator::init —
        // captures `this` and a `MagicPortMode`, an `enum class : uint8_t`.
        // Both are trivially copyable and well inside libstdc++'s 16-byte
        // small-object buffer, so neither leaves it. State a handler mutates
        // must therefore live outside the lambda: this copy is what runs.
        const auto handler = best->write;
        handler(port, val);
        if (!write_declined_) return;   // handled
        prev_bits = best_bits;
        prev_idx = best_idx;
    }
}

// IoInterface implementation — the CPU's IN. Everything it shares with the
// DMA's port read is in guest_read(); anything only the CPU does belongs here,
// not there.
uint8_t PortDispatch::in(uint16_t port) {
    return guest_read(port);
}

uint8_t PortDispatch::guest_read(uint16_t port) {
    // RZX playback: override every read the machine makes with the recorded
    // value — the CPU's IN and the DMA's port read alike (GH #283). An RZX
    // stores values, not ports, so the two sides agree only while the guest
    // makes the same reads in the same order; the DMA is part of that order.
    //
    // The only bus access that does NOT reach read(), so it carries its own
    // watchpoint check (GH #222). The machine really did make the read; only
    // the VALUE comes from the recording, and a user single-stepping a replay
    // still expects a watched port to stop the machine.
    if (rzx_in_override) {
        check_io_watchpoint_(port, WatchType::IO_READ);
        const uint8_t val = rzx_in_override(port);
        if (debug_state_ && debug_state_->watchpoints_live() &&
            debug_state_->port_watch_armed())
            latch_port_(port, val, /*is_write=*/false);
        return val;
    }

    uint8_t val = read(port);

    // RZX recording: capture every value the machine reads.
    if (rzx_in_record) rzx_in_record(val);

    return val;
}

void PortDispatch::out(uint16_t port, uint8_t val) {
    write(port, val);
}
