#include "im2.h"
#include "core/log.h"
#include "core/saveable.h"
#include "save/state_desc.h"
#include "save/state_desc_bin.h"

#include <cstddef>

namespace {

// GH #27 S3 — the per-device key tables for the §9.4 loop collapse in
// `Im2Controller::describe_state` / `describe_timing`.
//
// The 14 devices are the DevIdx enumeration (im2.h), and they are named
// rather than numbered so a `.jns` says `ctc3_int_en` and not `dev06_int_en`.
//
// LITERALS, concatenated by the preprocessor, and NOT built at run time. The
// reason is `StateDesc::fail()`: it STORES the `const char*` it is handed
// instead of copying it, so a key formatted into a stack buffer would dangle
// in exactly the refusal path whose whole job is to name the field.
#define IM2_DEV_STATE_KEYS(p)                                              \
    { p "_int_req",   p "_int_req_d",  p "_int_en",                        \
      p "_int_unq",   p "_int_status", p "_im2_int_req",                   \
      p "_state",     p "_dma_int_en", p "_exception" }

#define IM2_DEV_TIMING_KEYS(p)                                             \
    { p "_req_at", p "_unq_at", p "_status_at", p "_im2_req_at",           \
      p "_sreq_at" }

#define IM2_DEV_NAMES(M)                                                   \
    M("line"), M("uart0_rx"), M("uart1_rx"),                               \
    M("ctc0"), M("ctc1"), M("ctc2"), M("ctc3"),                            \
    M("ctc4"), M("ctc5"), M("ctc6"), M("ctc7"),                            \
    M("ula"), M("uart0_tx"), M("uart1_tx")

constexpr std::size_t kIm2Devices =
    static_cast<std::size_t>(Im2Controller::DevIdx::COUNT);

const char* const kDevStateKeys[kIm2Devices][9]  = { IM2_DEV_NAMES(IM2_DEV_STATE_KEYS) };
const char* const kDevTimingKeys[kIm2Devices][5] = { IM2_DEV_NAMES(IM2_DEV_TIMING_KEYS) };

// A fifteenth device would leave the tables above zero-filled in their last
// row rather than failing to compile — a null key is a crash in whichever
// realisation reads it first, a long way from the DevIdx edit that caused it.
static_assert(kIm2Devices == 14,
              "DevIdx gained or lost a device: add or remove its name in "
              "IM2_DEV_NAMES above, in the same order");

#undef IM2_DEV_STATE_KEYS
#undef IM2_DEV_TIMING_KEYS
#undef IM2_DEV_NAMES

// Enum name tables (design §6.2, §9.4). The binary encoding stays the u8
// ordinal the stream has always carried; the names are what a `.jns` writes,
// so renumbering either FSM is a visible schema diff rather than a silent
// re-interpretation of old files.
const char* const kDevStateNameArr[] = {
    "s_0",    // DevState::S_0   (VHDL im2_device.vhd:83)
    "s_req",  // DevState::S_REQ
    "s_ack",  // DevState::S_ACK
    "s_isr",  // DevState::S_ISR
};
const jnext::save::EnumNames kDevStateNames{
    kDevStateNameArr, sizeof(kDevStateNameArr) / sizeof(kDevStateNameArr[0])};

const char* const kDecStateNameArr[] = {
    "s_0",         // DecState::S_0 (VHDL im2_control.vhd)
    "s_ed_t4",     // DecState::S_ED_T4
    "s_ed4d_t4",   // DecState::S_ED4D_T4
    "s_ed45_t4",   // DecState::S_ED45_T4
    "s_cb_t4",     // DecState::S_CB_T4
    "s_srl_t1",    // DecState::S_SRL_T1
    "s_srl_t2",    // DecState::S_SRL_T2
    "s_ddfd_t4",   // DecState::S_DDFD_T4
};
const jnext::save::EnumNames kDecStateNames{
    kDecStateNameArr, sizeof(kDecStateNameArr) / sizeof(kDecStateNameArr[0])};

}  // namespace

// =============================================================================
// Phase 1 scaffold — compile-only expansion of Im2Controller.
//
// The legacy 6-method API (raise/clear/has_pending/get_vector/set_mask/on_reti)
// is preserved AS FUNCTIONALLY EQUIVALENT thin wrappers over the new DevIdx-
// based state. That keeps every current caller (emulator.cpp, ula.cpp,
// dma.cpp, uart.cpp, ctc callback) working without change.
//
// All new DevIdx-based entry points are present but stubbed; Phase 2 agents
// fill in the VHDL-faithful behaviour.
// =============================================================================

Im2Controller::Im2Controller() {
    reset();
}

void Im2Controller::reset() {
    for (int i = 0; i < N; ++i) {
        dev_[i] = Device{};
    }
    // ULA is the only "exception" device (it can fire even in IM2 mode),
    // per zxnext.vhd:2024-2031. Mark it so Phase 2 Agent C can rely on it.
    dev_[static_cast<int>(DevIdx::ULA)].exception = true;

    dec_state_       = DecState::S_0;
    reti_seen_pulse_ = false;
    retn_seen_pulse_ = false;
    reti_decode_     = false;
    dma_delay_ctrl_  = false;
    im_mode_         = 0;
    reti_seen_count_ = 0;
    retn_seen_count_ = 0;

    pulse_int_n_      = true;
    pulse_count_      = 0;
    machine_48_or_p3_ = false;

    vector_base_msb3_ = 0;
    im2_mode_         = false;
    stackless_nmi_    = false;

    dma_int_en_mask14_     = 0;
    im2_dma_delay_latched_ = false;
    nmi_activated_         = false;
    nr_cc_dma_int_en_0_7_  = false;

    last_acked_  = -1;
    legacy_mask_ = 0xFFFF;

    reset_timing();

    // C-IM2: conservative — the first tick after reset runs in full and
    // recomputes the cache.
    quiescent_ = false;
}

// -----------------------------------------------------------------------------
// Tick — per-cycle advance.
//
// Phase 2 Agent B: advances the per-device IM2 state machine once per call.
// The wrapper/edge-detect layer (int_req_d, im2_int_req latching, int_status)
// lives in step_devices() below and is owned by Agent D; Agent B's state-
// machine half is folded into step_devices() via step_state_machine().
//
// The scaffold Em invariant says tick() is called from Emulator::run_frame.
// We treat each tick() as one "CLK_CPU rising edge" — VHDL im2_device.vhd:91
// drives state<=state_next on rising edge.
// -----------------------------------------------------------------------------
void Im2Controller::tick(uint32_t tstates_for_pulse) {
    // The parameter is the number of CPU T-states (= i_CLK_CPU rising
    // edges) the just-completed Z80 instruction consumed at the active CPU
    // speed. Per VHDL zxnext.vhd:2035-2044, `pulse_count` increments on
    // each `rising_edge(i_CLK_CPU)` — one increment per T-state at the
    // current CPU speed (3.5/7/14/28 MHz), NOT per 28 MHz master cycle.
    //
    // Task 60d (2026-07-15): EOD-30c (2026-05-14) reworked step_pulse() to
    // advance pulse_count_ by this argument and switched the terminal check
    // to `count >= 32/36`, but its commit message wrongly claimed the
    // Emulator caller had been changed to pass `tstates`. It had NOT: the
    // call site kept passing `master_cycles` (= tstates × cpu_divisor), so
    // the pulse ran cpu_divisor× too fast below 28 MHz (8× at 3.5 MHz).
    // Task 60d fixed the call site to pass `tstates`. Tests calling
    // `tick(1)` mean "advance one CPU clock edge".
    //
    // Stash for step_pulse(), which is the only consumer that needs the
    // T-state granularity (state-machine transitions in step_devices()
    // remain one-per-instruction by design; VHDL state changes are tied to
    // M1 transitions which step_devices() approximates per Z80 instruction).
    pulse_count_advance_ = tstates_for_pulse;

    // ── Task 27 C-IM2: quiescent early-out ─────────────────────────────
    //
    // tick() is called once per Z80 instruction (Emulator::
    // step_one_instruction) and measured at 14.1% of the boot-nextzxos
    // frame (TASK27-PROFILE-REPORT.md §4) even though for ~99% of
    // instructions the fabric is completely idle. When quiescent_ holds
    // (see compute_quiescent() below) AND no RETI decode pulse is live,
    // the remainder of this function is a provable state no-op, so we
    // return. NOTE the skip decision never reads the tick argument —
    // whatever units the caller passes (Task 60d's open master_cycles-
    // vs-tstates question), skipping a no-op is valid; the argument was
    // already stored into pulse_count_advance_ above, exactly as a full
    // tick would (the field is intra-tick scratch, not serialized).
    //
    // EQUIVALENCE PROOF — every field the skipped code can write, and why
    // each is a fixed point under the predicate (Q = compute_quiescent()
    // conditions; R = reti_seen_pulse_ == false, checked live):
    //
    //   Per device d (VHDL im2_peripheral.vhd / im2_device.vhd):
    //   - d.int_status   — written only on `edge = int_req AND NOT
    //     int_req_d` (vhdl:154-162) or int_unq (vhdl:160). Q forces
    //     int_req == int_unq == false ⇒ never written.
    //   - d.im2_int_req  — im2 mode: set only on (edge AND int_en) or
    //     int_unq (vhdl:167-178) ⇒ never (no edge, no unq). Pulse mode:
    //     forced to 0 (im2_reset_n, vhdl:105+170-171) — Q requires it
    //     already false in pulse mode ⇒ value-identical.
    //   - d.int_req_d    — assigned int_req (vhdl:98, delayed copy). Q
    //     requires both false ⇒ false := false.
    //   - d.state        — im2 mode (im2_device.vhd:102-132): S_0→S_REQ
    //     needs im2_int_req (Q: excluded when state==S_0); S_REQ has no
    //     plain-tick transition (S_ACK is entered only inside
    //     ack_vector()); S_ACK→S_ISR is unconditional (Q: no device in
    //     S_ACK); S_ISR→S_0 needs i_reti_seen (vhdl:123) — excluded by
    //     R. Pulse mode: forced S_0 (Q: already S_0) ⇒ value-identical.
    //   - d.int_unq / d.int_req — end-of-tick clears (V19-IM2-03 /
    //     V19R-CPU-01): Q forces both already false ⇒ no-ops.
    //
    //   Pulse fabric (zxnext.vhd:2012-2044):
    //   - pulse_en OR-reduction needs a qualified edge or int_unq
    //     (im2_peripheral.vhd:184-194) ⇒ false under Q regardless of
    //     im2_mode_/im_mode_ (the exception-device gate is AND-ed with
    //     the qualification, which is already false).
    //   - pulse_int_n_/pulse_count_ — Q requires pulse_int_n_ == true
    //     (idle); with pulse_en false the idle branch writes nothing.
    //     (Mid-pulse, pulse_int_n_ == false, is never skipped — the
    //     counter must advance every tick, zxnext.vhd:2035-2044.)
    //
    //   DMA-delay latch (zxnext.vhd:2001-2010):
    //     latched' = A OR B OR (latched AND C) with A = dma_int_pending()
    //     (function of device states + dma_int_en, both unchanged under
    //     Q), B = nmi_activated_ AND nr_cc_dma_int_en_0_7_, C =
    //     dma_delay_ctrl_. Q requires latched == (A OR B), which makes
    //     latched' == latched FOR EITHER VALUE OF C:
    //       latched==1 ⇒ A|B==1 ⇒ latched' = 1;
    //       latched==0 ⇒ A|B==0 ⇒ latched' = 0 OR (0 AND C) = 0.
    //     C-independence matters because C is rewritten by on_m1_cycle()
    //     every instruction and must not invalidate the cache.
    //
    //   on_m1_cycle() exemption — it writes dec_state_, reti_seen_pulse_,
    //   retn_seen_pulse_, reti_decode_, dma_delay_ctrl_, im_mode_:
    //   - reti_seen_pulse_: guarded live by R below.
    //   - dma_delay_ctrl_ (C): fixed point is C-independent, above.
    //   - im_mode_: read by tick only at the S_ISR clear gate (needs R)
    //     and the exception-device pulse path (needs a qualified edge,
    //     excluded by Q).
    //   - reti_decode_: consumed by the IEI snapshot, itself consumed
    //     only by the S_ISR clear gate (needs R).
    //   - dec_state_/retn_seen_pulse_: not read by tick() at all.
    if (quiescent_ && !reti_seen_pulse_) {
        return;
    }

    // Pulse fabric runs BEFORE the wrapper/state-machine step because it
    // needs to observe the rising edge of int_req, which is defined (VHDL
    // im2_peripheral.vhd:101) as `int_req AND NOT int_req_d`. step_devices()
    // updates int_req_d at the end of its own first phase, destroying the
    // edge. Running step_pulse() first lets both halves sample the same
    // pre-update state, matching the VHDL synchronous-update semantic.
    step_pulse();
    step_devices();
    // im2_dma_delay latch (VHDL zxnext.vhd:2001-2010) is updated AFTER
    // step_devices() so it observes this tick's device states + this tick's
    // decoder-sourced dma_delay_ctrl_ pulse.
    step_dma_delay();
    // GH #556 (D-H2): the RETI/RETN's own tick sees the decoder in S_ED4D/S_ED45
    // (the hold, im2_control.vhd:238); by the end of the instruction the three
    // clock-driven states are over (:181-192) and o_dma_delay is low again, so the
    // value the next instruction boundary sees is dma_int | nmi, with no hold.
    if (dec_state_ == DecState::S_ED4D_T4 || dec_state_ == DecState::S_ED45_T4) {
        dec_state_      = DecState::S_0;
        dma_delay_ctrl_ = false;
        step_dma_delay();
    }
    // V19-IM2-03 fix: int_unq is a ONE-CYCLE pulse from nr_20_we per VHDL
    // zxnext.vhd:1946-1947 — `im2_int_unq[i] <= nr_20_we and nr_wr_dat(N)`
    // and `nr_20_we` is a one-cycle write pulse. Pre-fix step_pulse() only
    // cleared dev_[].int_unq when a pulse-mode pulse terminated; in IM2
    // mode the pulse fabric never fires for non-exception devices, so a
    // raise_unq() left int_unq=true permanently. After isr_serviced cleared
    // im2_int_req at S_ISR→S_0 (Phase 2 of step_devices), the NEXT tick
    // would re-set im2_int_req from the still-true int_unq → S_0→S_REQ →
    // phantom re-trigger of the same interrupt forever. VHDL has no such
    // re-trigger because i_int_unq returns to 0 after one cycle. Clear all
    // int_unq one-shots at end of tick — matches VHDL semantic.
    for (int k = 0; k < N; ++k) dev_[k].int_unq = false;

    // V19R-CPU-01 fix (Pass-19 reviewer): synthesize VHDL's 1-cycle-pulse
    // semantic for `i_int_req`.
    //
    // VHDL im2_peripheral.vhd:90-101 — `int_req` (local edge) is
    //   `i_int_req AND NOT int_req_d`
    // where `int_req_d <= i_int_req` registered on rising CLK_28. The
    // upstream sources feeding `i_int_req` (zxnext.vhd:1941: ula_int_pulse,
    // line_int_pulse, ctc_zc_to, uart{0,1}_{rx,tx}_*_int) are all
    // ONE-CYCLE PULSES that return to '0' after one cycle. The edge
    // detector therefore fires once per pulse and the latched im2_int_req
    // is held in S_REQ until isr_serviced clears it.
    //
    // jnext models `i_int_req` as a LEVEL via `raise_req()` (im2.cpp:307).
    // NO production caller (ULA scheduler at emulator.cpp:5390, LINE at
    // :6600, CTC `on_interrupt` at :4620, UART at :4665/:4683) pairs the
    // raise with a deferred `clear_req()`. Pre-fix consequence: after
    // frame 1's edge fires, `int_req_d` settles to `true`; subsequent
    // `raise_req()` calls (frame 2 onwards) produce no new edge because
    // `edge = int_req && !int_req_d = true && !true = false` —
    // ULA/LINE/CTC INT effectively fires **once per emulator session in
    // IM2 mode**. VHDL fires every frame.
    //
    // Fix: at end of tick(), after step_devices() Phase 1 has captured
    // any edge into `int_req_d` (line :849 `d.int_req_d = d.int_req`)
    // AND step_pulse() has already consumed `int_req_edge` for the
    // pulse-mode path (line :1002), clear `int_req` across all devices.
    // This makes the level signal set by `raise_req()` behave as a
    // 1-cycle pulse from `tick()`'s perspective:
    //   - Tick N:    raise_req() before tick → int_req=true, int_req_d=false.
    //                step_pulse + step_devices fire on edge.
    //                End of tick: int_req=false (clear), int_req_d=true.
    //   - Tick N+1:  no raise → no edge. int_req_d settles to false.
    //   - Tick N+2:  raise_req() → int_req=true, int_req_d=false →
    //                edge fires again.
    // Multi-tick gap between consecutive raises is the norm in production
    // (frame-rate raises versus per-instruction ticks), so this matches
    // the VHDL fire-every-cycle-pulse semantic exactly.
    //
    // Pulse-mode (im2_mode_=false) is preserved: step_pulse() consumes
    // the edge before this clear, and dev_[].im2_int_req is held at 0
    // by V17-CPU-01's `im2_reset_n` gate regardless.
    //
    // V18R-CPU-02 raise(Im2Level::DMA/DIVMMC/MULTIFACE) early-return
    // path: those calls don't touch int_req at all, so the clear is a
    // harmless no-op for those slots.
    //
    // Save/load: int_req is per-tick and re-derived from peripheral
    // behaviour on each tick — auto-clear at end of tick does not
    // perturb persisted state any more than the existing int_unq clear.
    for (int k = 0; k < N; ++k) dev_[k].int_req = false;

    // Task 27 C-IM2 — after a full tick, decide whether the fabric has
    // settled into a state where subsequent ticks are no-ops.
    quiescent_ = compute_quiescent();
}

// -----------------------------------------------------------------------------
// GH #265 — exact timing. See the header block above raise_req(DevIdx,
// uint64_t) for the VHDL pipeline these functions resolve.
// -----------------------------------------------------------------------------

namespace {

// The first CPU rising edge strictly after @p t, on the grid of CPU edges
// through @p grid spaced @p d apart. Strictly: pulse_int_n falls on the
// CLK_28 falling edge t + 0.5, so a CPU edge at t itself samples it high.
uint64_t first_cpu_edge_after(uint64_t t, uint64_t grid, uint32_t d) {
    if (t >= grid) return grid + ((t - grid) / d + 1) * d;
    return grid - ((grid - t - 1) / d) * d;
}

}  // namespace

bool Im2Controller::pending_request_(const Device& dv, bool unq, uint64_t& te) {
    if (unq) {
        if (!dv.int_unq) return false;
        te = dv.unq_at;
    } else {
        if (!(dv.int_req && !dv.int_req_d)) return false;
        te = dv.req_at;
    }
    return true;
}

void Im2Controller::latch_edges_until(uint64_t edge, uint64_t grid, uint32_t d) {
    if (d == 0) d = 1;
    struct Ev { uint64_t te; int dev; bool unq; };
    Ev ev[2 * N];
    int n = 0;
    for (int i = 0; i < N; ++i) {
        const Device& dv = dev_[i];
        // An untimed request (raise_req(d) / raise_unq(d)) is taken as raised
        // on the instruction's first edge.
        uint64_t t;
        if (pending_request_(dv, false, t)) {
            const uint64_t te = (t == kNoTime) ? grid : t;
            if (te <= edge) ev[n++] = Ev{te, i, false};
        }
        if (pending_request_(dv, true, t)) {
            const uint64_t te = (t == kNoTime) ? grid : t;
            if (te <= edge) ev[n++] = Ev{te, i, true};
        }
    }
    if (n == 0) return;
    // Edge order; equal edges keep priority order (stable insertion sort).
    for (int a = 1; a < n; ++a) {
        const Ev x = ev[a];
        int b = a - 1;
        while (b >= 0 && ev[b].te > x.te) { ev[b + 1] = ev[b]; --b; }
        ev[b + 1] = x;
    }
    const uint64_t width = machine_48_or_p3_ ? 32u : 36u;   // zxnext.vhd:2033
    for (int k = 0; k < n; ++k) {
        const Ev& e = ev[k];
        Device& dv = dev_[e.dev];

        // Pulse fabric (zxnext.vhd:2017-2031): a pulse whose count has ended
        // by this edge's falling edge has returned pulse_int_n to '1'.
        const uint64_t pulse_te = e.te < grid ? grid : e.te;
        if (!pulse_int_n_ && pulse_timed_ && pulse_te >= pulse_en_ + 1) {
            pulse_int_n_ = true;
            pulse_count_ = 0;
        }

        // Wrapper (im2_peripheral.vhd:154-178): the status bit on any edge
        // or unq; im2_int_req on an enabled edge or unq, held low in pulse
        // mode (im2_reset_n, :105).
        const bool qualified = e.unq || dv.int_en;
        dv.int_status = true;
        dv.status_at  = e.te + 1;
        if (im2_mode_ && qualified) {
            dv.im2_int_req = true;
            dv.im2_req_at  = e.te + 1;
        }

        // o_pulse_en (im2_peripheral.vhd:184-194), taken only while
        // pulse_int_n is '1' (zxnext.vhd:2023-2026).
        bool pulse_en = false;
        if (qualified) {
            pulse_en = dv.exception ? (!im2_mode_ || im_mode_ != 2) : !im2_mode_;
        }
        if (pulse_en && pulse_int_n_) {
            pulse_int_n_   = false;
            pulse_count_   = 0;
            pulse_timed_   = true;
            pulse_te_      = pulse_te;
            pulse_e1_      = first_cpu_edge_after(pulse_te, grid, d);
            pulse_en_      = pulse_e1_ + (width - 1) * d;
            pulse_d_       = d;
            pulse_started_ = true;
        }

        // Consumed: the one-cycle pulse has passed through the edge detect.
        if (e.unq) {
            dv.int_unq = false;
            dv.unq_at  = kNoTime;
        } else {
            dv.int_req   = false;
            dv.int_req_d = false;
            dv.req_at    = kNoTime;
        }
    }
    quiescent_ = false;
}

void Im2Controller::tick(uint32_t tstates_for_pulse, uint64_t slot_start,
                         uint64_t slot_end, uint32_t d, uint32_t m1_cycles) {
    // Task 27 C-IM2 — the same early-out as tick(tstates): quiescent means
    // no request pending, no pulse low and nothing for the state machines,
    // so there is nothing to resolve on any timeline either.
    if (quiescent_ && !reti_seen_pulse_) {
        pulse_count_advance_ = tstates_for_pulse;
        return;
    }
    if (d == 0) d = 1;
    const uint64_t width = machine_48_or_p3_ ? 32u : 36u;
    // A pulse started by the counting tick (a snapshot from before the exact
    // timing) is placed on the timeline: pulse_count_ CPU edges counted, the
    // last of them at this instruction's start.
    if (!pulse_int_n_ && !pulse_timed_) {
        const uint64_t counted = pulse_count_ ? pulse_count_ - 1u : 0u;
        pulse_e1_    = slot_start >= counted * d ? slot_start - counted * d : 0;
        pulse_te_    = pulse_e1_ ? pulse_e1_ - 1 : 0;
        pulse_en_    = pulse_e1_ + (width - 1) * d;
        pulse_d_     = d;
        pulse_timed_ = true;
    }
    latch_edges_until(slot_end, slot_start, d);
    // pulse_int_n rises on the falling edge after edge pulse_en_; seen from
    // the edge ending this instruction it is high once that has passed.
    if (!pulse_int_n_ && pulse_timed_) {
        if (slot_end >= pulse_en_ + 1) {
            pulse_int_n_ = true;
            pulse_count_ = 0;
        } else if (slot_end >= pulse_e1_) {
            pulse_count_ = static_cast<uint8_t>((slot_end - pulse_e1_) / d + 1);
        }
    }
    timed_tick_ = true;
    tick_grid_  = slot_start;
    tick_end_   = slot_end;
    tick_d_     = d;
    tick_m1_    = m1_cycles;
    tick(tstates_for_pulse);
    timed_tick_ = false;
}

uint64_t Im2Controller::sreq_edge_after(uint64_t edge) const {
    const uint64_t d = tick_d_;
    // The first CPU edge of the instruction at the earliest: a latch older
    // than it met a device that was not in S_0 until now.
    uint64_t e = tick_grid_ + d;
    if (edge >= tick_grid_) {
        const uint64_t after = tick_grid_ + ((edge - tick_grid_) / d + 1) * d;
        if (after > e) e = after;
    }
    // M1_n is low for T1 and T2 of an opcode fetch (t80n.vhd:1761,
    // 1788 set it low from the edge starting T1, :1729-1731 high again on
    // the edge ending T2): the state machine sees i_m1_n = '0' before the edges
    // ending those two T-states.
    for (;;) {
        bool blocked = false;
        if (e > tick_grid_ && e <= tick_end_) {
            const uint64_t t = (e - tick_grid_) / d;      // edge ends T-state t-1
            const uint64_t k = (t - 1) / 4;
            blocked = k < tick_m1_ && ((t - 1) % 4) < 2;
        } else if (e > tick_end_ && e <= tick_end_ + 2 * d) {
            blocked = true;                               // the next opcode fetch
        }
        if (!blocked) return e;
        e += d;
    }
}

void Im2Controller::set_cpu_divisor(uint64_t now, uint32_t d) {
    if (pulse_int_n_ || !pulse_timed_ || d == 0 || pulse_d_ == 0 || pulse_d_ == d)
        return;
    // Every edge still to come stays the same number of CPU edges away.
    auto re_place = [&](uint64_t e) {
        if (e <= now) return e;
        return now + ((e - now + pulse_d_ - 1) / pulse_d_) * d;
    };
    pulse_e1_ = re_place(pulse_e1_);
    pulse_en_ = re_place(pulse_en_);
    pulse_d_  = d;
}

bool Im2Controller::pulse_low_before(uint64_t edge) const {
    if (!pulse_timed_) return !pulse_int_n_;
    // Low on (pulse_te_ + 0.5, pulse_en_ + 0.5): a register clocked on
    // `edge` captures it low for pulse_te_ + 1 <= edge <= pulse_en_.
    return pulse_te_ + 1 <= edge && edge <= pulse_en_;
}

uint64_t Im2Controller::int_line_low_since() const {
    if (!im2_mode_ || im_mode_ != 2) return kNoTime;
    uint64_t since = kNoTime;
    for (int i = 0; i < N; ++i) {
        if (dev_[i].state != DevState::S_REQ) continue;
        const bool iei = (i == 0) ? true : device_ieo(i - 1);
        if (iei && dev_[i].sreq_at < since) since = dev_[i].sreq_at;
    }
    return since;
}

void Im2Controller::reset_timing() {
    for (int i = 0; i < N; ++i) {
        Device& dv = dev_[i];
        dv.req_at     = kNoTime;
        dv.unq_at     = kNoTime;
        dv.status_at  = 0;
        dv.im2_req_at = 0;
        dv.sreq_at    = 0;
    }
    pulse_timed_   = false;
    pulse_te_      = 0;
    pulse_e1_      = 0;
    pulse_en_      = 0;
    pulse_d_       = 0;
    pulse_started_ = false;
}

// GH #27 S3 — the SECOND declaration (design §9.5(2)). `save_timing` is
// called from a DIFFERENT block than `save_state`: the GH #265 timing fields
// travel in `int_timing`, block 31 at the very end of the Emulator stream,
// not in block 5. One `describe_state` cannot put its fields in two blocks
// and the byte-identity gate forbids moving them, so there are two describe
// methods, each bound to its own block. A `.jns` is free to merge these keys
// into `state/im2.json`, where they belong logically.
void Im2Controller::describe_timing(jnext::save::StateDesc& d) {
    for (int i = 0; i < N; ++i) {
        Device& dv = dev_[i];
        const char* const* k = kDevTimingKeys[i];
        d.u64(k[0], dv.req_at);
        d.u64(k[1], dv.unq_at);
        d.u64(k[2], dv.status_at);
        d.u64(k[3], dv.im2_req_at);
        d.u64(k[4], dv.sreq_at);
    }
    d.boolean("pulse_timed", pulse_timed_);
    d.u64("pulse_te", pulse_te_);
    d.u64("pulse_e1", pulse_e1_);
    d.u64("pulse_en", pulse_en_);
    d.u32("pulse_d", pulse_d_);
}

void Im2Controller::save_timing(StateWriter& w) const {
    jnext::save::BinWriteDesc d(w);
    const_cast<Im2Controller*>(this)->describe_timing(d);
}

void Im2Controller::load_timing(StateReader& r) {
    jnext::save::BinReadDesc d(r);
    describe_timing(d);
    if (d.failed()) {
        Log::cpu()->error("Im2Controller::load_timing: the stream does not "
                          "match this build's declaration at '{}'",
                          d.failure() ? d.failure() : "?");
    }
    quiescent_   = false;
}

// -----------------------------------------------------------------------------
// Task 27 C-IM2 — quiescence predicate.
//
// Returns true iff the post-early-out tick() body is a state no-op (given
// reti_seen_pulse_ == false, which tick() checks live). Each condition maps
// 1:1 to a clause of the equivalence proof at the tick() early-out:
//
//   1. pulse_int_n_ == true          — no pulse mid-flight; a low pulse
//      must advance pulse_count_ every tick (zxnext.vhd:2035-2044).
//   2. im2_dma_delay_latched_ == (A OR B) — the latch (zxnext.vhd:2001-
//      2010) is at a fixed point independent of the decoder's
//      dma_delay_ctrl_ window (derivation at the tick() early-out).
//   3. Per device: int_req, int_req_d, int_unq all false — no pending
//      edge, no stale delayed copy (a stale int_req_d==true would both
//      be cleared by a full tick AND mask the next raise's edge,
//      im2_peripheral.vhd:101), no unqualified one-shot.
//   4. Per device state: pulse mode — S_0 with im2_int_req false (both
//      are forced every tick, im2_peripheral.vhd:105+170-171); im2 mode
//      — no S_ACK (unconditional S_ACK→S_ISR, im2_device.vhd:117) and
//      no S_0-with-latched-request (S_0→S_REQ, im2_device.vhd:106).
//      S_REQ and S_ISR are stable under a plain tick (transitions only
//      via ack_vector() / a live RETI pulse, both of which run the full
//      path — ack_vector() invalidates, RETI is the live R check).
// -----------------------------------------------------------------------------
bool Im2Controller::compute_quiescent() const {
    if (!pulse_int_n_) return false;
    const bool ab = dma_int_pending()
                 || (nmi_activated_ && nr_cc_dma_int_en_0_7_);
    if (im2_dma_delay_latched_ != ab) return false;
    for (int i = 0; i < N; ++i) {
        const Device& d = dev_[i];
        if (d.int_req || d.int_req_d || d.int_unq) return false;
        if (!im2_mode_) {
            if (d.state != DevState::S_0 || d.im2_int_req) return false;
        } else {
            if (d.state == DevState::S_ACK) return false;
            if (d.state == DevState::S_0 && d.im2_int_req) return false;
        }
    }
    return true;
}

// -----------------------------------------------------------------------------
// Legacy ↔ DevIdx bridge.
//
// Im2Level covers 14 slots; only 10 of them have a true DevIdx counterpart in
// the VHDL IM2 fabric. The remaining three (DMA, DIVMMC, MULTIFACE) live
// outside the fabric in the real hardware:
//   - DMA     — "victim" of INT, not a source (zxnext.vhd:2003-2008).
//   - DIVMMC  — NMI-driven, not IM2.
//   - MULTIFACE — NMI-driven (Task 8 will add a proper peripheral).
//
// For the scaffold we map them all to DevIdx::ULA as a harmless placeholder.
// This is OK because:
//   (a) raise/clear on ULA in Phase 1 is still only an in-memory bool flip;
//   (b) the legacy has_pending/get_vector path uses its OWN pending[] (held
//       in the device int_req fields below), masked by legacy_mask_ at the
//       original Im2Level positions — so the bridge mapping is never observed
//       through the legacy API.
// Flagged in agent report for Phase 2 review.
// -----------------------------------------------------------------------------
Im2Controller::DevIdx Im2Controller::to_devidx(Im2Level lvl) const {
    switch (lvl) {
        case Im2Level::LINE_IRQ:   return DevIdx::LINE;
        case Im2Level::FRAME_IRQ:  return DevIdx::ULA;
        case Im2Level::CTC_0:      return DevIdx::CTC0;
        case Im2Level::CTC_1:      return DevIdx::CTC1;
        case Im2Level::CTC_2:      return DevIdx::CTC2;
        case Im2Level::CTC_3:      return DevIdx::CTC3;
        case Im2Level::UART_RX_0:  return DevIdx::UART0_RX;
        case Im2Level::UART_RX_1:  return DevIdx::UART1_RX;
        case Im2Level::UART_TX_0:  return DevIdx::UART0_TX;
        case Im2Level::UART_TX_1:  return DevIdx::UART1_TX;
        case Im2Level::ULA_EXTRA:  return DevIdx::ULA;
        // Non-IM2 sources — placeholder mapping; see note above. The legacy
        // API path does NOT depend on this, so this is harmless.
        case Im2Level::DMA:        return DevIdx::ULA;
        case Im2Level::DIVMMC:     return DevIdx::ULA;
        case Im2Level::MULTIFACE:  return DevIdx::ULA;
        case Im2Level::COUNT:      break;
    }
    return DevIdx::ULA;
}

// -----------------------------------------------------------------------------
// Legacy API — preserves exact pre-scaffold behaviour.
// We keep a parallel "pending" view inside the Device records by keying on
// the ORIGINAL Im2Level index, then mask via legacy_mask_ / vector = 2*i.
// -----------------------------------------------------------------------------
void Im2Controller::raise(Im2Level level) {
    // V18R-CPU-02 (Pass-18 reviewer): the legacy raise() must NOT pollute
    // daisy-chain devices via raw-int collision. Im2Level::DMA=10 collides
    // with DevIdx::CTC7=10; Im2Level::DIVMMC=11 with DevIdx::ULA=11;
    // Im2Level::MULTIFACE=13 with DevIdx::UART1_TX=13. Pre-fix this
    // function set `dev_[static_cast<int>(level)].int_req=true` which (a)
    // raised CTC7's int_req on every DMA call (CTC7's i_int_req is
    // hardwired to '0' in VHDL zxnext.vhd:4092, so this is observably
    // wrong) and (b) would falsely raise ULA/UART1_TX for the other
    // aliases.
    //
    // None of the priority-chain peripherals routes through this legacy
    // API any more — the modern path is raise_req(DevIdx). The non-IM2
    // "victim" sources (DMA/DIVMMC/MULTIFACE) have no daisy-chain slot at
    // all, so they MUST be no-ops here. The remaining Im2Level entries
    // (FRAME_IRQ, LINE_IRQ, CTC_*, UART_*, ULA_EXTRA) route via to_devidx()
    // to their proper DevIdx slot.
    switch (level) {
        case Im2Level::DMA:
        case Im2Level::DIVMMC:
        case Im2Level::MULTIFACE:
            // Non-IM2 sources — no daisy-chain slot per VHDL.
            return;
        default:
            break;
    }
    const DevIdx dev = to_devidx(level);
    const int i = static_cast<int>(dev);
    if (i >= 0 && i < N) {
        dev_[i].int_req = true;
        quiescent_ = false;   // C-IM2 mutator invalidation
    }
}

void Im2Controller::clear(Im2Level level) {
    // V18R-CPU-02: same routing fix as raise(); see the comment there.
    switch (level) {
        case Im2Level::DMA:
        case Im2Level::DIVMMC:
        case Im2Level::MULTIFACE:
            return;
        default:
            break;
    }
    const DevIdx dev = to_devidx(level);
    const int i = static_cast<int>(dev);
    if (i >= 0 && i < N) {
        dev_[i].int_req = false;
        quiescent_ = false;   // C-IM2 mutator invalidation
    }
}

bool Im2Controller::has_pending() const {
    for (int i = 0; i < N; ++i) {
        if (dev_[i].int_req && (legacy_mask_ & (1u << i))) return true;
    }
    return false;
}

uint8_t Im2Controller::get_vector() const {
    for (int i = 0; i < N; ++i) {
        if (dev_[i].int_req && (legacy_mask_ & (1u << i))) {
            return static_cast<uint8_t>(i * 2);
        }
    }
    return 0xFF;
}

void Im2Controller::set_mask(uint16_t mask) {
    legacy_mask_ = mask;
}

void Im2Controller::on_reti() {
    // Phase 2 Agent B — device-side effect of a RETI opcode.
    //
    // VHDL im2_device.vhd:123-128:
    //     when S_ISR =>
    //        if i_reti_seen = '1' and i_iei = '1' and i_im2_mode = '1' then
    //           state_next <= S_0;
    //
    // Walk dev_[] in priority order; any device currently in S_ISR whose
    // daisy-chain IEI is high returns to S_0. In VHDL only one device can
    // be in S_ISR at a time in a non-nested ISR (IEI=0 downstream from an
    // S_ISR device), but nested IM2 handlers can land multiple devices in
    // S_ISR; the IEI=1 gate correctly resolves "only the innermost
    // (highest-priority-active) clears".
    //
    // Agent A surfaces reti_seen_pulse_ via the decoder; step_devices()
    // reads that pulse and does the same walk. This legacy entry point
    // remains because the emulator's on_m1_cycle forwarder still calls
    // im2_.on_reti() directly — keeping both paths converges on the same
    // end state.
    if (!im2_mode_) return;   // device SM is reset-held in pulse mode
    // V21-IM2-01 fix: VHDL im2_device.vhd:123-128 S_ISR→S_0 transition
    // gates on `i_im2_mode='1'` (= `z80_im_mode(1)`). The legacy
    // on_reti() entry point must apply the same gate; pre-fix it cleared
    // S_ISR on any RETI regardless of Z80 IM mode, dropping a device
    // that VHDL would keep latched when the Z80 had transiently dropped
    // out of IM=2. See step_state_machine_with_iei S_ISR branch for the
    // parallel fix on the modern path.
    if (im_mode_ != 2) return;
    // Pass-10 fix: VHDL im2_control.vhd:233-234 — `o_reti_decode = (state ==
    // S_ED_T4)` AND `o_reti_seen = (state_next == S_ED4D_T4)`. At the T4
    // event of the 0x4D fetch, state IS S_ED_T4 (clock edge hasn't fired
    // yet) AND state_next IS S_ED4D_T4 — both signals are simultaneously
    // high.  The IEI chain in upstream S_REQ devices uses
    //     o_ieo = i_iei AND i_reti_decode
    // (im2_device.vhd:142). If i_reti_decode were 0 at the moment reti_seen
    // pulses (as our model would have, since dec_state_ has just advanced
    // past S_ED_T4 by the time on_reti() is called), every upstream S_REQ
    // would force IEO=0 and prevent any lower-priority S_ISR clear — a
    // correctness bug for nested IM2 handlers where a higher-priority
    // request comes in while running a lower-priority ISR.
    //
    // Fix: when reti_seen_pulse_ is true, treat reti_decode as logically
    // true for the IEI snapshot — that's the VHDL combinational state at
    // T4 of the 4D fetch.  reti_decode_ alone (which reflects post-edge
    // state) is preserved for external observability.
    //
    // Snapshot IEI across all devices BEFORE any transition so that clearing
    // a higher-priority S_ISR device does NOT cascade into the next device
    // in the same RETI (matches VHDL simultaneous-update semantic; only one
    // device clears per RETI).
    const bool iei_reti_decode = reti_decode_ || reti_seen_pulse_;
    bool iei_snap[N];
    {
        bool iei = true;  // device 0's hard-wired IEI
        for (int k = 0; k < N; ++k) {
            iei_snap[k]       = iei;
            const Device& d = dev_[k];
            bool ieo;
            switch (d.state) {
                case DevState::S_0:   ieo = iei;                       break;
                case DevState::S_REQ: ieo = iei && iei_reti_decode;    break;
                default:              ieo = false;                     break;
            }
            iei = ieo;
        }
    }
    // C-IM2 mutator invalidation: the walk below can change device state
    // and the im2_int_req latch (both feed dma_int_pending() and the
    // per-device fixed-point conditions). Rare path (once per RETI).
    quiescent_ = false;
    for (int i = 0; i < N; ++i) {
        if (dev_[i].state == DevState::S_ISR && iei_snap[i]) {
            dev_[i].state = DevState::S_0;
            // V22-IM2-01 fix: must ALSO clear the im2_int_req latch on
            // S_ISR→S_0, matching VHDL im2_peripheral.vhd:175
            // (`im2_int_req <= im2_int_req AND NOT im2_isr_serviced`) and
            // the parallel clear in step_state_machine_with_iei's S_ISR
            // branch (im2.cpp:1058-1063). Pre-fix the legacy on_reti()
            // entry point — which is the production path called by the
            // emulator's on_m1_cycle lambda (emulator.cpp:663-665) — only
            // cleared the state, leaving im2_int_req latched. The next
            // tick's step_devices() Phase 2 saw state=S_0 with
            // `im2_int_req=true` and re-transitioned S_0→S_REQ
            // (im2.cpp:1007-1009), spuriously re-firing the SAME interrupt
            // immediately after RETI returned from the ISR. The
            // step_state_machine_with_iei path correctly clears both
            // state and latch inline (V21-IM2-01 history), but on_reti()
            // had been omitting the latch-clear since the Phase 1
            // scaffold. VHDL never re-triggers because im2_isr_serviced
            // is generated by the S_ISR→S_0 edge itself
            // (im2_peripheral.vhd:148) and immediately clears the latch.
            dev_[i].im2_int_req = false;
        }
    }
}

// -----------------------------------------------------------------------------
// G87 — RETN observer.
//
// VHDL i_retn_seen does NOT reach im2_device.vhd (only RETI clears S_ISR per
// :123-128). The signal is consumed by divmmc.vhd:108,126,139, mmc.vhd, and
// the reset/NMI shadow latches in zxnext.vhd. Im2Controller therefore has
// nothing to clear here — the entry point exists purely as a parity hook so
// that the Emulator's on_m1_cycle lambda can call im2_.on_retn() alongside
// the existing im2_.on_reti() pattern.
//
// (If a future VHDL revision routes retn into the IM2 fabric, the body lands
// here.)
// -----------------------------------------------------------------------------
void Im2Controller::on_retn() {
    // intentionally empty — see header / comment above.
}

// -----------------------------------------------------------------------------
// DevIdx peripheral-facing API — Agent D (wrapper) implementation.
//
// These mirror the VHDL i_int_req / i_int_unq / i_int_status_clear inputs of
// im2_peripheral.vhd and the o_int_status output (line 180). Edge detection
// and the im2_int_req latch are driven per-tick inside step_devices() wrapper
// phase — see that function for the CLK_28 pipeline model.
// -----------------------------------------------------------------------------

// raise_req(): peripheral asserts i_int_req (level active).
// The wrapper step will detect the rising edge and latch im2_int_req next tick.
// int_status is NOT set here directly — per VHDL:154-162 it is set from the
// edge-detected pulse "int_req" (line 101), which means the set happens in the
// wrapper step, not immediately on input assertion. See step_devices().
void Im2Controller::raise_req(DevIdx d) {
    Device& dv = dev_[static_cast<int>(d)];
    if (!dv.int_req) dv.req_at = kNoTime;   // untimed: resolved at the tick
    dv.int_req = true;
    quiescent_ = false;   // C-IM2 mutator invalidation
}

// GH #265 — timed raise. Two raises before the edge is resolved are one
// int_req edge; the earlier time is the one the fabric reacts to.
void Im2Controller::raise_req(DevIdx d, uint64_t at) {
    Device& dv = dev_[static_cast<int>(d)];
    if (!dv.int_req || dv.req_at == kNoTime || at < dv.req_at) dv.req_at = at;
    dv.int_req = true;
    quiescent_ = false;
}

// clear_req(): peripheral deasserts i_int_req. Normally paired with isr_serviced.
void Im2Controller::clear_req(DevIdx d) {
    dev_[static_cast<int>(d)].int_req = false;
    quiescent_ = false;   // C-IM2 mutator invalidation
}

// raise_unq(): unqualified one-shot pulse. Per VHDL im2_peripheral.vhd:160
// and :172, an unqualified request both sets int_status AND latches im2_int_req
// regardless of i_int_en (UNQ-04 / UNQ-05 invariants). We set all three here
// so the effect is visible the same cycle, matching the combinational portion
// of the VHDL equations (the registered settle is one CLK_28 later, but for our
// single-threaded tick model we collapse that).
//
// int_unq is cleared by the pulse fabric (Agent C, Wave 2) after the pulse
// fires — we do NOT clear it here.
void Im2Controller::raise_unq(DevIdx d) {
    Device& dv = dev_[static_cast<int>(d)];
    dv.int_unq     = true;    // one-shot latch
    dv.int_status  = true;    // vhdl:160  int_status <= (int_req or i_int_unq) | ...
    dv.im2_int_req = true;    // vhdl:172  bypasses i_int_en
    dv.unq_at      = kNoTime;
    dv.status_at   = 0;
    dv.im2_req_at  = 0;
    quiescent_ = false;       // C-IM2 mutator invalidation
}

// GH #265 — timed unqualified pulse: nr_20_we is high during the cycle edge
// @p at starts (zxnext.vhd:1946-1947), so the status and im2_int_req latches
// set on edge at+1 and the pulse falls on the falling edge at+0.5.
void Im2Controller::raise_unq(DevIdx d, uint64_t at) {
    raise_unq(d);
    Device& dv = dev_[static_cast<int>(d)];
    dv.unq_at     = at;
    dv.status_at  = at + 1;
    dv.im2_req_at = at + 1;
}

// clear_status(): i_int_status_clear one-shot from NR 0xC8/C9/CA writes.
// Per VHDL im2_peripheral.vhd:160, i_int_status_clear clears ONLY the
// int_status register, NOT the im2_int_req latch (which is cleared only by
// im2_isr_serviced, per line 175). The software-visible composite o_int_status
// remains true while im2_int_req is latched — this matches VHDL exactly.
void Im2Controller::clear_status(DevIdx d) {
    Device& dv = dev_[static_cast<int>(d)];
    dv.int_status = false;
    // im2_int_req: INTENTIONALLY not cleared here. See VHDL :175.
    quiescent_ = false;   // C-IM2 mutator invalidation
}

// GH #265 — timed clear on edge @p at_edge. VHDL :160 gives a request that
// sets the status on that same edge priority over the clear.
void Im2Controller::clear_status(DevIdx d, uint64_t at_edge) {
    Device& dv = dev_[static_cast<int>(d)];
    if (dv.status_at < at_edge) dv.int_status = false;
    quiescent_ = false;
}

// int_status(): o_int_status composite per VHDL im2_peripheral.vhd:180
// (o_int_status <= int_status OR im2_int_req). This is the bit exposed to
// software via NR 0xC8/C9/CA reads.
bool Im2Controller::int_status(DevIdx d) const {
    const Device& dv = dev_[static_cast<int>(d)];
    return dv.int_status || dv.im2_int_req;
}

// GH #265 — o_int_status as a register clocked on edge @p edge captures it:
// the value during the cycle before that edge, so a latch set on edge
// `edge` itself is not seen yet.
bool Im2Controller::int_status(DevIdx d, uint64_t edge) const {
    if (edge == kNoTime) return int_status(d);
    const Device& dv = dev_[static_cast<int>(d)];
    if ((dv.int_status  && dv.status_at  < edge)
        || (dv.im2_int_req && dv.im2_req_at < edge)) return true;
    // A timed request not latched yet (raised while no instruction ran the fabric, e.g. during a DMA burst): its
    // latch sets the status on te + 1 whatever the grid, so a read at an edge past that sees it. For a CPU read
    // every request with te <= edge was latched just before, and one with te > edge cannot satisfy te + 1 < edge.
    uint64_t te;
    return (pending_request_(dv, false, te) && te != kNoTime && te + 1 < edge)
        || (pending_request_(dv, true,  te) && te != kNoTime && te + 1 < edge);
}

// -----------------------------------------------------------------------------
// NR 0xC8 read — pack line/ULA into {0,0,0,0,0,0,LINE,ULA}.
// VHDL zxnext.vhd:6247-6248:
//     port_253b_dat <= "000000" & im2_int_status(0) & im2_int_status(11);
// im2_int_status indices: 0 = LINE, 11 = ULA (per peripherals.vhd concat order
// established at zxnext.vhd:1941-1944).
// -----------------------------------------------------------------------------
uint8_t Im2Controller::int_status_mask_c8() const {
    return int_status_mask_c8(kNoTime);
}
uint8_t Im2Controller::int_status_mask_c8(uint64_t edge) const {
    uint8_t v = 0;
    if (int_status(DevIdx::LINE, edge)) v |= 0x02;   // bit 1 = LINE
    if (int_status(DevIdx::ULA, edge))  v |= 0x01;   // bit 0 = ULA
    return v;
}

// -----------------------------------------------------------------------------
// NR 0xC9 read — pack CTC 7..0 into bits[7:0].
// VHDL zxnext.vhd:6250-6251:
//     port_253b_dat <= im2_int_status(10 downto 3);
// im2_int_status indices: 3..10 = CTC0..CTC7. CTC4..CTC7 are hardwired 0
// (zxnext.vhd:4092) so bits 4..7 of the byte are always 0 in practice.
// -----------------------------------------------------------------------------
uint8_t Im2Controller::int_status_mask_c9() const {
    return int_status_mask_c9(kNoTime);
}
uint8_t Im2Controller::int_status_mask_c9(uint64_t edge) const {
    uint8_t v = 0;
    if (int_status(DevIdx::CTC0, edge)) v |= 0x01;
    if (int_status(DevIdx::CTC1, edge)) v |= 0x02;
    if (int_status(DevIdx::CTC2, edge)) v |= 0x04;
    if (int_status(DevIdx::CTC3, edge)) v |= 0x08;
    if (int_status(DevIdx::CTC4, edge)) v |= 0x10;
    if (int_status(DevIdx::CTC5, edge)) v |= 0x20;
    if (int_status(DevIdx::CTC6, edge)) v |= 0x40;
    if (int_status(DevIdx::CTC7, edge)) v |= 0x80;
    return v;
}

// -----------------------------------------------------------------------------
// NR 0xCA read — pack UART status per VHDL zxnext.vhd:6253-6254:
//     port_253b_dat <=
//        '0' & im2_int_status(13) & im2_int_status(2) & im2_int_status(2) &
//        '0' & im2_int_status(12) & im2_int_status(1) & im2_int_status(1);
// im2_int_status indices: 1=UART0_RX, 2=UART1_RX, 12=UART0_TX, 13=UART1_TX.
// Note VHDL duplicates the RX status bit into both the "near-full" and "avail"
// positions of the NR 0xCA byte (UART1_RX → bits 5 AND 4; UART0_RX → bits 1
// AND 0). We mirror that exact pattern.
// -----------------------------------------------------------------------------
uint8_t Im2Controller::int_status_mask_ca() const {
    return int_status_mask_ca(kNoTime);
}
uint8_t Im2Controller::int_status_mask_ca(uint64_t edge) const {
    const bool u1tx = int_status(DevIdx::UART1_TX, edge);
    const bool u1rx = int_status(DevIdx::UART1_RX, edge);
    const bool u0tx = int_status(DevIdx::UART0_TX, edge);
    const bool u0rx = int_status(DevIdx::UART0_RX, edge);
    uint8_t v = 0;
    if (u1tx) v |= 0x40;   // bit 6 = UART1 TX
    if (u1rx) v |= 0x30;   // bits 5,4 = UART1 RX (duplicated per VHDL)
    if (u0tx) v |= 0x04;   // bit 2 = UART0 TX
    if (u0rx) v |= 0x03;   // bits 1,0 = UART0 RX (duplicated per VHDL)
    return v;
}

// -----------------------------------------------------------------------------
// Enable-bit registers (NR 0xC4/C5/C6).
//
// Per-device fan-out into dev_[i].int_en so the wrapper-edge-detect path
// (step_devices() Phase 1) latches im2_int_req only for enabled devices.
//
// VHDL im2_int_en composition (zxnext.vhd:1949-1950):
//   bit 13 = nr_c6_int_en_2_654(2)            (UART1 TX)
//   bit 12 = nr_c6_int_en_2_210(2)            (UART0 TX)
//   bit 11 = ula_int_en(0)                    (ULA)
//   bits 10..3 = ctc_int_en(7..0)             (CTC7..CTC0)
//   bit  2 = nr_c6(1) OR nr_c6(0)             (UART1 RX — near-full | avail)
//   bit  1 = nr_c6(1) OR nr_c6(0)             (UART0 RX — near-full | avail)
//   bit  0 = ula_int_en(1)                    (LINE)
// -----------------------------------------------------------------------------
void Im2Controller::set_int_en(DevIdx d, bool en) {
    dev_[static_cast<int>(d)].int_en = en;
    quiescent_ = false;   // C-IM2 mutator invalidation (covers c4/c5/c6 too)
}

// NR 0xC4 — writes only bit 7 (expbus, out of fabric) and bit 1 (LINE enable,
// mirrored into nr_22_line_interrupt_en per VHDL:5610). Bit 0 (ULA enable) is
// NOT written by NR 0xC4 — port_ff bit 6 is the authoritative source. We
// therefore update ONLY the LINE int_en bit here; ULA int_en is driven by the
// emulator's port_ff handler (out of scope for this agent).
void Im2Controller::set_int_en_c4(uint8_t val) {
    set_int_en(DevIdx::LINE, (val & 0x02) != 0);
    // Bit 0 (ULA) intentionally NOT set here — VHDL zxnext.vhd:5607-5610
    // only drops bit 7 (expbus) and bit 1 (line) into storage.
    // Bit 7 (expbus) is a non-IM2 enable used by expbus_disable_int; no DevIdx.
}

// NR 0xC5 — CTC 7:0 enable bits. Each bit i = int_en for CTCi.
//
// Callers in emulator.cpp: the NR 0xC5 write handler (which also calls
// ctc_.set_int_enable(val) so the CTC peripheral's own enable mirrors
// this), AND the CTC port write handler, which re-pushes
// ctc_.get_int_enable() because a control word's D7 writes the SAME
// hardware flip-flop (ctc_chan.vhd:265-276 — `control_reg(7)`, one FF,
// two mutually exclusive writers; `o_int_en <= control_reg(7-3)` is what
// zxnext.vhd:1949 feeds into im2_int_en). See GH #47/#48.
//
// Bits 7:4 are architecturally inert, NOT live CTC4-7 support: the ZXN
// instantiates four channels (zxnext.vhd:4067) and wires
// `i_int_en => nr_wr_dat(3 downto 0)` (:4079), so only four bits ever
// reach the CTC entity; `:4092-4093` then tie both `ctc_zc_to(7 downto 4)`
// and `ctc_int_en(7 downto 4)` low. CTC4-7 are permanently dead state —
// nothing can raise them, so setting their int_en here has no observable
// effect. (The CTC port-write path never sets them at all:
// Ctc::get_int_enable() reports bits 3:0 with 7:4 zero.)
void Im2Controller::set_int_en_c5(uint8_t val) {
    set_int_en(DevIdx::CTC0, (val & 0x01) != 0);
    set_int_en(DevIdx::CTC1, (val & 0x02) != 0);
    set_int_en(DevIdx::CTC2, (val & 0x04) != 0);
    set_int_en(DevIdx::CTC3, (val & 0x08) != 0);
    set_int_en(DevIdx::CTC4, (val & 0x10) != 0);
    set_int_en(DevIdx::CTC5, (val & 0x20) != 0);
    set_int_en(DevIdx::CTC6, (val & 0x40) != 0);
    set_int_en(DevIdx::CTC7, (val & 0x80) != 0);
}

// NR 0xC6 — UART enable bits. Write bit layout 0_654_0_210:
//   bit 6 = UART1 TX enable
//   bit 5 = UART1 RX near-full enable  ┐ ORed into UART1_RX int_en
//   bit 4 = UART1 RX avail enable      ┘
//   bit 2 = UART0 TX enable
//   bit 1 = UART0 RX near-full enable  ┐ ORed into UART0_RX int_en
//   bit 0 = UART0 RX avail enable      ┘
// VHDL zxnext.vhd:5615-5617 stores bits {6,5,4} in nr_c6_int_en_2_654 and
// {2,1,0} in nr_c6_int_en_2_210, then the fabric composer (line 1950) ORs
// the low two bits of each 3-bit field for the RX int_en.
void Im2Controller::set_int_en_c6(uint8_t val) {
    const bool u1_tx = (val & 0x40) != 0;
    const bool u1_rx = (val & 0x30) != 0;   // bit5 OR bit4
    const bool u0_tx = (val & 0x04) != 0;
    const bool u0_rx = (val & 0x03) != 0;   // bit1 OR bit0
    set_int_en(DevIdx::UART1_TX, u1_tx);
    set_int_en(DevIdx::UART1_RX, u1_rx);
    set_int_en(DevIdx::UART0_TX, u0_tx);
    set_int_en(DevIdx::UART0_RX, u0_rx);
}

// -----------------------------------------------------------------------------
// NR 0xC0 state — stored/returned.
// -----------------------------------------------------------------------------
void Im2Controller::set_vector_base(uint8_t msb3) {
    vector_base_msb3_ = static_cast<uint8_t>(msb3 & 0x07);
}
uint8_t Im2Controller::vector_base() const { return vector_base_msb3_; }

void Im2Controller::set_mode(bool im2_mode) {
    im2_mode_  = im2_mode;
    quiescent_ = false;   // C-IM2: mode flips change per-device fixed points
}
bool Im2Controller::is_im2_mode() const    { return im2_mode_; }

void Im2Controller::set_stackless_nmi(bool v) { stackless_nmi_ = v; }
bool Im2Controller::stackless_nmi() const    { return stackless_nmi_; }

// -----------------------------------------------------------------------------
// DMA int-enable — Wave 3 Agent F.
//
// set_dma_int_en_mask(): called by Emulator after any NR 0xCC/0xCD/0xCE write.
// The mask layout (VHDL zxnext.vhd:1957-1958) mirrors im2_int_en (1949-1950)
// bit-for-bit, so bit i of the mask maps to DevIdx i — i.e. the SAME priority
// order as the per-device int_en array. We fan out to dev_[i].dma_int_en so
// dma_int_pending() can AND with per-device state cheaply. Bits 7..10
// (CTC4..CTC7) exist in the mask but the VHDL hardwires their peripheral
// input to '0' (zxnext.vhd:4092); storing the mask bit anyway is harmless
// because no peripheral will ever drive those device states away from S_0.
// -----------------------------------------------------------------------------
void Im2Controller::set_dma_int_en_mask(uint16_t mask14) {
    dma_int_en_mask14_ = static_cast<uint16_t>(mask14 & 0x3FFF);
    for (int i = 0; i < N; ++i) {
        dev_[i].dma_int_en = (dma_int_en_mask14_ >> i) & 0x1;
    }
    quiescent_ = false;   // C-IM2: dma_int_en feeds the latch fixed point
}

// dma_int_pending() — VHDL im2_device.vhd:151 + peripherals.vhd OR-reduction.
//   o_dma_int(i) = (state(i) /= S_0) AND i_dma_int_en(i)
//   im2_dma_int  = OR of o_dma_int across all 14 devices
bool Im2Controller::dma_int_pending() const {
    for (int i = 0; i < N; ++i) {
        if (dev_[i].state != DevState::S_0 && dev_[i].dma_int_en) {
            return true;
        }
    }
    return false;
}

// dma_delay() — latched im2_dma_delay per VHDL zxnext.vhd:2001-2010.
//   im2_dma_delay <= im2_dma_int
//                    OR (nmi_activated AND nr_cc_dma_int_en_0_7)
//                    OR (im2_dma_delay AND dma_delay)        -- self-hold
// Wave E wires the second term live: nmi_activated_ is pushed from
// NmiSource::is_activated() per tick() (Emulator), and nr_cc_dma_int_en_0_7_
// is pushed from the NR 0xCC bit-7 write handler.  The latch is updated once
// per tick() via step_dma_delay(); this accessor simply returns the latched
// value.
bool Im2Controller::dma_delay() const {
    return im2_dma_delay_latched_;
}

// -----------------------------------------------------------------------------
// NMI-activated DMA-delay inputs (Wave E, vhdl:2007 second OR term).
//
// These are two independent Emulator-sourced inputs that together form the
// second term of the im2_dma_delay OR chain.  Both are plain setters / store-
// backed accessors; the logical combination happens inside step_dma_delay().
// -----------------------------------------------------------------------------
// C-IM2: set_nmi_activated() is called once per instruction (Emulator's
// step body, just before im2_.tick()) — invalidate only on VALUE CHANGE
// or the early-out would never engage. A value-identical store cannot
// alter any tick fixed point (nmi_activated_ only feeds the B term of the
// dma-delay latch equation, and B is unchanged).
void Im2Controller::set_nmi_activated(bool v) {
    if (v != nmi_activated_) {
        nmi_activated_ = v;
        quiescent_     = false;
    }
}
void Im2Controller::set_nr_cc_dma_int_en_0_7(bool v) {
    nr_cc_dma_int_en_0_7_ = v;
    quiescent_ = false;   // C-IM2: feeds the latch fixed point (B term)
}
bool Im2Controller::nmi_activated() const            { return nmi_activated_; }
bool Im2Controller::nr_cc_dma_int_en_0_7() const     { return nr_cc_dma_int_en_0_7_; }

// -----------------------------------------------------------------------------
// Z80 integration — Phase 1 stubs.
// -----------------------------------------------------------------------------
bool Im2Controller::int_line_asserted() const {
    // VHDL im2_device.vhd:150 per-device output:
    //     o_int_n <= '0' when state = S_REQ and i_iei = '1' and i_im2_mode = '1'
    // VHDL peripherals.vhd:146-156 AND-reduces o_int_n across all 14 devices:
    //     o_int_n <= int_n(1) and int_n(2) ... and int_n(14)
    // Equivalent: the aggregate line is low (asserted) iff ANY device drives
    // its local o_int_n low — i.e., is in S_REQ with IEI high in IM2 mode.
    //
    // V21-IM2-01 fix: VHDL `i_im2_mode` is wired to `z80_im_mode(1)` at
    // zxnext.vhd:1974 — i.e. it is HIGH only when the Z80 is itself in
    // IM=2 (the im2_control decoder sets `im_mode = "10"` only on
    // execution of ED 5E / ED 7E). Pre-fix the gate read only
    // `im2_mode_` (= `nr_c0_int_mode_pulse_0_im2_1`, the NR 0xC0 mode
    // selector). When NR 0xC0 b0 = 1 but the Z80 is still in IM=0 or
    // IM=1 (boot-realistic window before the first ED 5E/7E executes,
    // or any transitional path where the supervisor flips NR 0xC0 b0
    // before IM=2 instructions run), pre-fix jnext could falsely assert
    // the Z80 /INT line and let request_interrupt fire with vector
    // 0xFE on the next iff1=1 boundary — the CPU then services via its
    // CURRENT IM mode (IM=0 / IM=1 → RST $38) which real hardware
    // never reaches because the VHDL `im2_int_n` stays HIGH while
    // `z80_im_mode(1)='0'`.
    //
    // Note that the device state machine is held in S_0 (via
    // `im2_reset_n='0'` per :105) ONLY in pulse mode; the FSM does run
    // in IM2-fabric mode regardless of `z80_im_mode`, but `o_int_n`
    // stays high until `i_im2_mode` rises.
    if (!im2_mode_)      return false;   // device SM held reset in pulse mode
    if (im_mode_ != 2)   return false;   // VHDL :150 i_im2_mode gate
    for (int i = 0; i < N; ++i) {
        if (dev_[i].state != DevState::S_REQ) continue;
        bool iei = (i == 0) ? true : device_ieo(i - 1);
        if (iei) return true;
    }
    return false;
}

uint8_t Im2Controller::ack_vector() {
    // Called by Z80Cpu at the IntAck M1 cycle (i_m1_n='0' and i_iorq_n='0').
    //
    // VHDL im2_device.vhd:111-116 S_REQ transition:
    //     when S_REQ =>
    //        if i_m1_n='0' and i_iorq_n='0' and i_iei='1' and i_im2_mode='1' then
    //           state_next <= S_ACK;
    //
    // We walk dev_[] in priority order (index 0 = LINE = highest per VHDL
    // zxnext.vhd:1941) and latch the first device that would be acked —
    // at most one device can satisfy iei='1' because any higher-priority
    // S_REQ blocks the chain (im2_device.vhd:141-142: IEO=IEI and reti_decode
    // when state=S_REQ; reti_decode is typically 0 during IntAck, so the
    // first S_REQ breaks the chain).
    //
    // Vector: im2_device.vhd:155 drives o_vec = i_vec while state = S_ACK or
    // state_next = S_ACK. We compose at read time; the caller (CPU) latches
    // the byte immediately.
    //
    // V21-IM2-01 fix: VHDL S_REQ→S_ACK at :112 gates on `i_im2_mode='1'`
    // (= `z80_im_mode(1)`). In jnext that maps to `im_mode_ == 2`. The
    // pre-fix gate only checked `im2_mode_` (= NR 0xC0 mode select);
    // in IM2-fabric mode with the Z80 in IM=0/1, ack_vector would
    // advance a device to S_ACK and return a composed vector that real
    // hardware would never deliver (because `o_int_n` stays HIGH per
    // the V21-IM2-01 `int_line_asserted` fix above, and even if /INT
    // were somehow asserted the S_REQ→S_ACK transition itself gates on
    // `i_im2_mode`).
    if (!im2_mode_)    return 0xFF;  // pulse mode: legacy int_vector_ drives
    if (im_mode_ != 2) return 0xFF;  // VHDL :112 i_im2_mode gate
    for (int i = 0; i < N; ++i) {
        if (dev_[i].state != DevState::S_REQ) continue;
        bool iei = (i == 0) ? true : device_ieo(i - 1);
        if (!iei) continue;
        dev_[i].state = DevState::S_ACK;
        last_acked_   = i;
        quiescent_    = false;   // C-IM2: S_ACK must advance next tick
        return compute_vector();
    }
    return 0xFF;
}

// -----------------------------------------------------------------------------
// RETI/RETN/IM-mode decoder — VHDL im2_control.vhd:70-240 faithful.
//
// Each call corresponds to the rising edge of T4 following an M1 cycle (i.e.
// the VHDL `ifetch_fe_t3 = '1'` condition, lines 107 + 158). The emulator's
// Z80 core invokes this once per opcode fetch with the freshly read byte.
//
// We clear the single-cycle pulses (reti_seen / retn_seen) up front so the
// observer methods only return true for the tick in which a RETI/RETN opcode
// was just decoded. The decoder FSM is delegated to advance_decoder().
//
// Derived flat signals are latched after the FSM step:
//   - reti_decode_ is true while the decoder sits in S_ED_T4, matching
//     VHDL line 233 (o_reti_decode <= '1' when state = S_ED_T4).
//   - dma_delay_ctrl_ is true while the decoder is in S_ED_T4 (between the ED
//     and the next fetch) or in S_ED4D_T4/S_ED45_T4 (the RETI/RETN instruction
//     itself): the windows where the VHDL asserts o_dma_delay (line 238). The
//     S_SRL_T1/T2 states of that list are clock-driven and end inside the
//     RETI/RETN (:181-192), so no fetch ever observes them (GH #556); tick()
//     drops the hold at the end of the RETI/RETN instruction.
// -----------------------------------------------------------------------------
void Im2Controller::on_m1_cycle(uint16_t /*pc*/, uint8_t opcode) {
    reti_seen_pulse_ = false;
    retn_seen_pulse_ = false;

    advance_decoder(opcode);

    // Latch the flat signals off the *new* dec_state_ — see VHDL 233/238.
    //
    // Pass-10 note: VHDL has both `o_reti_decode = (state==S_ED_T4)` and
    // `o_reti_seen = (state_next==S_ED4D_T4)` simultaneously high at the T4
    // event where ED is followed by 0x4D — they are combinational signals
    // derived from the same pre-edge view of the FSM. Our model collapses
    // T4-event-state with post-edge-state into the single dec_state_ update,
    // so reti_decode_ flips to false when we transition to S_ED4D_T4 even
    // though VHDL shows reti_decode='1' at the very tick reti_seen pulses.
    // The downstream effect — IEI chain in on_reti() and the device state
    // machine — must compensate by treating "reti_seen pulse present" as
    // implying "reti_decode='1' for IEI propagation". See the IEI
    // computation lambda used by on_reti() and step_state_machine_with_iei().
    reti_decode_    = (dec_state_ == DecState::S_ED_T4);
    dma_delay_ctrl_ = (dec_state_ == DecState::S_ED_T4)
                   || (dec_state_ == DecState::S_ED4D_T4)
                   || (dec_state_ == DecState::S_ED45_T4)
                   || (dec_state_ == DecState::S_SRL_T1)
                   || (dec_state_ == DecState::S_SRL_T2);
}

uint8_t Im2Controller::im_mode() const { return im_mode_; }

void Im2Controller::set_im_mode(uint8_t mode) {
    if (mode <= 2) im_mode_ = mode;
}

// -----------------------------------------------------------------------------
// Pulse mode — Phase 1 stubs.
// -----------------------------------------------------------------------------
bool Im2Controller::pulse_int_n() const { return pulse_int_n_; }

void Im2Controller::set_machine_timing_48_or_p3(bool v) {
    machine_48_or_p3_ = v;
    quiescent_ = false;   // C-IM2 mutator invalidation
}

// -----------------------------------------------------------------------------
// Debug accessors.
// -----------------------------------------------------------------------------
Im2Controller::DevState Im2Controller::state(DevIdx d) const {
    return dev_[static_cast<int>(d)].state;
}

bool Im2Controller::ieo(DevIdx d) const {
    // Public debug accessor — exposes the device's o_ieo signal, which is
    // the IEI input of the NEXT device in the priority chain.
    return device_ieo(static_cast<int>(d));
}

// -----------------------------------------------------------------------------
// Private helpers.
// -----------------------------------------------------------------------------
// -----------------------------------------------------------------------------
// advance_decoder — RETI/RETN/IM-mode finite-state machine.
//
// Mirrors the VHDL process at im2_control.vhd:158-210 exactly, driving
// `dec_state_` and setting:
//   - reti_seen_pulse_ on the edge INTO S_ED4D_T4  (vhdl:234)
//   - retn_seen_pulse_ on the edge INTO S_ED45_T4  (vhdl:236)
//   - im_mode_         on ED 46/4E/66/6E (IM 0), ED 56/76 (IM 1),
//                      ED 5E/7E (IM 2)              (vhdl:218-227)
//
// Each call represents one VHDL "ifetch falling-edge-of-T3" event — the
// emulator's tick granularity collapses the rising/falling edge distinction
// (IM2C-13 commented as B in the plan). Since our emulator only calls us at
// the end of an opcode fetch, every invocation is equivalent to the VHDL
// `ifetch_fe_t3 = '1'` branch in each state; for states with the "else"
// (stay) branch we simply do nothing new.
// -----------------------------------------------------------------------------
void Im2Controller::advance_decoder(uint8_t opcode) {
    // GH #556: S_ED4D_T4 -> S_SRL_T1 -> S_SRL_T2 -> S_0 (and the ED45 twin) are
    // plain clock transitions, not fetch-driven (im2_control.vhd:181-192, state
    // process :160-207, no ifetch_fe_t3 term): they run on three consecutive CPU
    // clocks and are over inside the RETI/RETN's own stack-pop cycles, long before
    // the next opcode fetch. So by the time any opcode is fetched the decoder is
    // already in S_0 and that opcode is decoded from S_0. (This model used to step
    // one state per fetch and drop the fetched byte, so an ED 4D within the next
    // three fetches was never seen as RETI and the line device stayed in S_ISR.)
    if (dec_state_ == DecState::S_ED4D_T4 || dec_state_ == DecState::S_ED45_T4 ||
        dec_state_ == DecState::S_SRL_T1  || dec_state_ == DecState::S_SRL_T2) {
        dec_state_ = DecState::S_0;
    }
    switch (dec_state_) {

        // vhdl:161-170
        case DecState::S_0:
            if      (opcode == 0xED) dec_state_ = DecState::S_ED_T4;
            else if (opcode == 0xCB) dec_state_ = DecState::S_CB_T4;
            else if (opcode == 0xDD || opcode == 0xFD)
                                     dec_state_ = DecState::S_DDFD_T4;
            // else stay in S_0
            break;

        // vhdl:171-180 + IM-mode decode vhdl:218-227
        case DecState::S_ED_T4:
            if (opcode == 0x4D) {
                dec_state_       = DecState::S_ED4D_T4;
                reti_seen_pulse_ = true;     // vhdl:234
                ++reti_seen_count_;          // G87 — test observability
            } else if (opcode == 0x45) {
                dec_state_       = DecState::S_ED45_T4;
                retn_seen_pulse_ = true;     // vhdl:236
                ++retn_seen_count_;          // G87 — test observability
            } else {
                // IM-mode decode (vhdl:223-224):
                //   match opcode (7:6)="01" and (2:0)="110", i.e.
                //   ED 46/4E/66/6E → IM 0
                //   ED 56/76       → IM 1
                //   ED 5E/7E       → IM 2
                if ((opcode & 0xC7) == 0x46) {
                    // bit-decode per vhdl:224:
                    //   im_mode <= (bit4 AND bit3) & (bit4 AND NOT bit3)
                    // → IM 0 when bit4=0; IM 1 when bit4=1 & bit3=0;
                    //   IM 2 when bit4=1 & bit3=1.
                    const bool b4 = (opcode & 0x10) != 0;
                    const bool b3 = (opcode & 0x08) != 0;
                    if (!b4)        im_mode_ = 0;
                    else if (!b3)   im_mode_ = 1;
                    else            im_mode_ = 2;
                }
                dec_state_ = DecState::S_0;
            }
            break;

        // vhdl:181-192 — the ED 4D / ED 45 -> S_SRL_T1 -> S_SRL_T2 -> S_0 chain is
        // clock-driven and collapsed on entry above; these states never reach here.
        case DecState::S_ED4D_T4:
        case DecState::S_ED45_T4:
        case DecState::S_SRL_T1:
        case DecState::S_SRL_T2:
            dec_state_ = DecState::S_0;
            break;

        // vhdl:193-198 — CB is a one-opcode-lookahead prefix; the next
        // fetched byte (the CB suboperation) unconditionally returns us
        // to S_0. im_mode is not affected here.
        case DecState::S_CB_T4:
            dec_state_ = DecState::S_0;
            break;

        // vhdl:199-206 — DD/FD prefix chain: DD/FD keeps us in S_DDFD_T4
        // (so DD FD DD ... stays here), anything else (including ED!)
        // returns to S_0.
        //
        // V11-CPU-01 fix: VHDL line 200-203 falls through to S_0 on any
        // non-DDFD opcode (the elsif at :202 is `ifetch_fe_t3='1'`, no
        // ED special-case). This means a `DD ED 4D` byte sequence on the
        // bus does NOT register as RETI in the IM2 fabric — even though
        // FUSE's z80_ddfd.c default re-dispatches it as ED 4D = RETI
        // semantically. The IM2 control block keys on the *physical bus
        // pattern*, not the CPU's internal re-dispatch behaviour.
        //
        // Pre-fix: jnext routed ED after DDFD into S_ED_T4, which would
        // emit a spurious reti_seen pulse on `DD ED 4D` and clear
        // S_ISR daisy-chain devices that VHDL would leave standing. No
        // sane software writes DD ED 4D as RETI (the assembler uses bare
        // ED 4D), but the VHDL-faithful posture is to mirror the FPGA
        // exactly so the fabric matches real hardware byte-for-byte.
        case DecState::S_DDFD_T4:
            if      (opcode == 0xDD || opcode == 0xFD) {
                // stay
            } else {
                // Per VHDL: ED, CB, or any other opcode after DDFD all
                // return to S_0. RETI/RETN decoding requires a fresh ED
                // from S_0, not via the DDFD chain.
                dec_state_ = DecState::S_0;
            }
            break;
    }
}

// step_devices() — VHDL im2_peripheral.vhd + im2_device.vhd per-tick pipeline.
//
// Three phases executed in order. Phase 1 (Agent D) runs the wrapper edge-
// detect + im2_int_req latch so Phase 2 sees this cycle's latched state.
// Phase 2 (Agent B) walks each device's state machine with IEI snapshotted
// pre-transition so cascading S_ISR → S_0 clears don't fire on the same
// tick. Phase 3 (Agent D) is a documented no-op because Agent B's state
// machine handles the im2_int_req clear inline at S_ISR → S_0.
//
// VHDL references:
//   Phase 1: im2_peripheral.vhd:90-101 (edge) + :154-162 (int_status) +
//            :167-178 (im2_int_req latch).
//   Phase 2: im2_device.vhd:102-132 (S_0/S_REQ/S_ACK/S_ISR) + :136-146
//            (IEO) + im2_peripheral.vhd:105 (reset held in pulse mode).
//   Phase 3: im2_peripheral.vhd:137-148 (isr_serviced edge-detect) — VHDL
//            semantics collapsed into the Phase-2 S_ISR → S_0 branch.
void Im2Controller::step_devices() {
    // ── Phase 1: wrapper edge detect + im2_int_req latch (Agent D) ─────────
    // int_unq bypasses i_int_en in both the status register (UNQ-05) and the
    // im2 latch (UNQ-04). raise_unq() also sets these fields directly so
    // combinational collapse is observationally equivalent.
    //
    // V17-CPU-01: VHDL im2_peripheral.vhd:105 +:170-171 — `im2_reset_n` is
    // gated on `i_mode_pulse_0_im2_1 AND NOT i_reset`, and the `im2_int_req`
    // latch process at :167-178 holds the latch at '0' whenever
    // `im2_reset_n = '0'` (i.e. in pulse mode). Pre-fix jnext set
    // `im2_int_req=true` on any qualifying edge or `int_unq` regardless of
    // `im2_mode_`, so a device that fired in pulse mode left a stale latch.
    // On a subsequent NR 0xC0 mode transition pulse → IM2, that stale latch
    // would push the device straight from S_0 to S_REQ in the next tick
    // even though VHDL's latch was held at 0 the whole time — phantom
    // IM2 interrupt. Fix: enforce `im2_int_req=false` when in pulse mode,
    // matching the VHDL `im2_reset_n='0'` reset path.
    const bool im2_reset_n = im2_mode_;   // not gated on a host-side reset
                                          // pulse — controller reset() runs
                                          // separately and clears all state.
    for (int i = 0; i < N; ++i) {
        Device& d = dev_[i];
        const bool edge = d.int_req && !d.int_req_d;

        // Set int_status on any edge (vhdl:160 — gated by neither int_en
        // nor int_unq; the edge pulse itself is what the VHDL equation
        // uses). int_status is NOT held by im2_reset_n (vhdl:154-162) — it
        // persists across mode switches.
        if (edge) {
            d.int_status = true;
        }

        // Set im2_int_req latch: edge qualified by int_en, OR unqualified
        // (int_unq, which bypasses int_en per vhdl:172). Held at 0 in
        // pulse mode (V17-CPU-01).
        if (!im2_reset_n) {
            d.im2_int_req = false;
        } else {
            if (edge && d.int_en) {
                d.im2_int_req = true;
            }
            if (d.int_unq) {
                d.im2_int_req = true;      // bypass int_en
            }
        }
        if (d.int_unq) {
            d.int_status  = true;      // vhdl:160 — unq also feeds int_status
            // int_unq is one-shot; cleared by the pulse fabric (Agent C,
            // Wave 2) after the pulse fires. Do NOT clear here.
        }

        // Update delayed copy LAST so next tick's edge calculation sees
        // this tick's int_req as the "previous" value.
        d.int_req_d = d.int_req;
    }

    // ── Phase 2: per-device state machine (Agent B) ────────────────────────
    // Snapshot per-device IEI derived from CURRENT (pre-transition) states
    // — preserves VHDL synchronous-update semantic: clearing a higher-
    // priority S_ISR device must NOT cascade into the next device in the
    // same tick.
    //
    // Pass-10 fix: at the same tick where reti_seen_pulse_ is high, VHDL has
    // i_reti_decode='1' too (im2_control.vhd:233-234 simultaneity — see
    // on_reti() comment for full derivation). The IEI snapshot must reflect
    // that combined state so that S_REQ devices propagate IEI through during
    // the RETI decode window — necessary for the S_ISR→S_0 transition gate
    // (im2_device.vhd:124) to fire on a lower-priority device when a
    // higher-priority S_REQ is pending.
    const bool iei_reti_decode = reti_decode_ || reti_seen_pulse_;
    bool iei_snap[N];
    {
        bool iei = true;  // device 0's hard-wired IEI (zxnext.vhd:1984)
        for (int k = 0; k < N; ++k) {
            iei_snap[k]       = iei;
            const Device& d = dev_[k];
            bool ieo;
            switch (d.state) {
                case DevState::S_0:   ieo = iei;                       break;
                case DevState::S_REQ: ieo = iei && iei_reti_decode;    break;
                default:              ieo = false;                     break;  // S_ACK / S_ISR
            }
            iei = ieo;
        }
    }
    for (int i = 0; i < N; ++i) {
        step_state_machine_with_iei(i, iei_snap[i]);
    }
    // Note: reti_seen_pulse_ is a one-cycle pulse owned by Agent A's
    // decoder; it's cleared on the next on_m1_cycle call.

    // ── Phase 3: isr_serviced cleanup (documented no-op, Agent D) ──────────
    propagate_isr_serviced();
}

void Im2Controller::step_state_machine_with_iei(int i, bool iei) {
    // Device-local state-machine half for device i. Mirrors
    // im2_device.vhd:102-132 (S_0/S_REQ/S_ACK/S_ISR).
    //
    // VHDL im2_peripheral.vhd:105 gates the device's reset:
    //     im2_reset_n <= i_mode_pulse_0_im2_1 and not i_reset;
    // In pulse mode (im2_mode_ == false), im2_reset_n == '0' holds the
    // state machine at S_0. We honour that here: no transitions in pulse
    // mode; Agent C's pulse path drives interrupts instead.
    if (!im2_mode_) {
        dev_[i].state = DevState::S_0;
        return;
    }

    Device& d = dev_[i];

    switch (d.state) {
        case DevState::S_0:
            // VHDL:106 — state_next <= S_REQ when i_int_req='1' and i_m1_n='1'.
            // Our tick model doesn't carry M1 directly; we approximate
            // "not in an IntAck cycle" by the absence of any device in S_ACK.
            // The real hardware can't transition S_0→S_REQ during an
            // IntAck cycle anyway because the device wouldn't be idle. In
            // practice `im2_int_req` is the latched output of the wrapper
            // (Agent D), driven true by int_unq OR (int_req AND int_en).
            if (d.im2_int_req) {
                d.state = DevState::S_REQ;
                // GH #265 — the CPU rising edge it happens on: the first one
                // after im2_int_req was set (a CLK_CPU register sees the
                // CLK_28 latch only once it has settled). A latch older than
                // this instruction (the device was not in S_0 then) is taken
                // on the instruction's first edge.
                if (timed_tick_) {
                    d.sreq_at = sreq_edge_after(d.im2_req_at);
                } else {
                    d.sreq_at = 0;
                }
            }
            break;

        case DevState::S_REQ:
            // VHDL:112 — state_next <= S_ACK when
            //   i_m1_n='0' and i_iorq_n='0' and i_iei='1' and i_im2_mode='1'.
            // The S_REQ→S_ACK transition is taken synchronously inside
            // ack_vector() (the CPU-side entry point for the IntAck cycle).
            // Nothing to do here on a plain tick.
            //
            // If im2_int_req is deasserted while we're still in S_REQ
            // (e.g. enable bit cleared, or int_unq one-shot expired before
            // ack), we stay in S_REQ per VHDL (S_REQ has no deassert
            // fallback). The wrapper's isr_serviced pulse will clear the
            // latch only when we later reach S_ISR→S_0. This matches VHDL
            // behaviour: once a req is latched it persists until serviced.
            //
            // Note: iei is consumed by int_line_asserted()/ack_vector(),
            // both of which derive it fresh from device_ieo(); we don't
            // need it here.
            (void)iei;
            break;

        case DevState::S_ACK:
            // VHDL:117 — state_next <= S_ISR when i_m1_n='1' (i.e. the
            // cycle AFTER the IntAck M1). In our model ack_vector() latches
            // S_REQ→S_ACK in-cycle; the NEXT tick advances S_ACK→S_ISR.
            d.state = DevState::S_ISR;
            break;

        case DevState::S_ISR:
            // VHDL:123 — state_next <= S_0 when
            //   i_reti_seen='1' and i_iei='1' and i_im2_mode='1'.
            // Agent A owns reti_seen_pulse_; we consume it here.
            // (The legacy on_reti() entry point also triggers the same
            //  walk, so both RETI propagation paths converge.)
            //
            // V21-IM2-01 fix: gate also on `i_im2_mode` (= im_mode_==2).
            // The S_REQ→S_ACK→S_ISR pipeline only reaches S_ISR when
            // i_im2_mode was high at the ACK boundary, but a subsequent
            // IM 0 / IM 1 instruction could drop im_mode_ before RETI
            // executes — VHDL would then HOLD the device in S_ISR until
            // either (a) reset, or (b) the Z80 returns to IM=2 and a
            // RETI fires. Pre-fix jnext cleared S_ISR unconditionally
            // on `reti_seen && iei`, dropping a device that VHDL would
            // keep latched. Concretely: NEXTREG-controlled ISR that
            // briefly switches IM modes mid-handler and RETIs from
            // IM=1 territory would observe the daisy chain clear in
            // jnext but stay latched on real hardware.
            if (reti_seen_pulse_ && iei && im_mode_ == 2) {
                d.state = DevState::S_0;
                // Clear the im2_int_req latch inline — VHDL
                // im2_peripheral.vhd:175 (clear via im2_isr_serviced).
                d.im2_int_req = false;
            }
            break;
    }
}

// -----------------------------------------------------------------------------
// step_pulse() — VHDL zxnext.vhd:2012-2044 + im2_peripheral.vhd:184-194.
//
// Pulse-mode INT generator. On a rising edge of any qualifying pulse source,
// drives pulse_int_n low and holds it low for a machine-specific duration:
//   - 48K and +3       : 32 CPU cycles (pulse_count bit 5 becomes 1)
//   - 128K and Pentagon: 36 CPU cycles (pulse_count bit 5 AND bit 2)
//   - Next (ZXN)       : tracks whatever machine_timing_* NR 0x03 selects;
//                        our set_machine_timing_48_or_p3(bool) toggles the
//                        shorter variant when the Next is in 48K/+3 timing,
//                        otherwise the 36-cycle variant applies.
//
// Per-device qualification (im2_peripheral.vhd:184-194):
//   non-exception (EXCEPTION='0'):
//     o_pulse_en = ((int_req AND i_int_en) OR i_int_unq) AND NOT im2_mode
//   exception (EXCEPTION='1', only ULA, zxnext.vhd:1964):
//     o_pulse_en = ((int_req AND i_int_en) OR i_int_unq)
//                    AND ((im2_mode AND NOT z80_im2) OR NOT im2_mode)
//
// Note: `int_req` in VHDL is the edge-detected local pulse
// (`i_int_req AND NOT int_req_d`), NOT the latched level. We reconstruct it
// here from dev_[].int_req vs dev_[].int_req_d, which works because this
// function runs before step_devices() updates int_req_d (see tick()).
//
// The peripheral block's `o_pulse_en` outputs are OR-reduced into the global
// `pulse_int_en` (peripherals.vhd). We compute that OR across the 14 device
// indices here.
//
// int_unq is a one-shot owned by Agent C (this function) — we clear it on
// all devices when a pulse terminates. Agent D's comment in step_devices()
// documents this hand-off ("cleared by the pulse fabric (Agent C, Wave 2)").
// -----------------------------------------------------------------------------
void Im2Controller::step_pulse() {
    // GH #265 — in a timed tick every request was already resolved, pulse
    // included, by latch_edges_until(), and the pulse ends on its own
    // timeline (tick(tstates, slot_start, slot_end, d)).
    if (timed_tick_) return;

    // Compute pulse_int_en = OR-reduction of per-device o_pulse_en.
    bool pulse_en = false;
    for (int i = 0; i < N; ++i) {
        const Device& d = dev_[i];
        // `int_req` local edge per VHDL im2_peripheral.vhd:101.
        const bool int_req_edge = d.int_req && !d.int_req_d;
        const bool qualified    = (int_req_edge && d.int_en) || d.int_unq;
        if (!qualified) continue;

        if (d.exception) {
            // ULA path: fires in pulse mode always, or in IM2 mode when the
            // CPU isn't itself in IM=2 (VHDL im2_peripheral.vhd:192).
            if (!im2_mode_ || (im_mode_ != 2)) {
                pulse_en = true;
            }
        } else {
            // Non-exception path: fires only in pulse mode
            // (VHDL im2_peripheral.vhd:186 — AND NOT i_mode_pulse_0_im2_1).
            if (!im2_mode_) {
                pulse_en = true;
            }
        }
    }

    // pulse_int_n sequencer per zxnext.vhd:2017-2031.
    if (pulse_int_n_) {
        // INT idle (high). Any pulse source starts a new pulse.
        if (pulse_en) {
            pulse_int_n_ = false;
            pulse_count_ = 0;   // counter explicitly reset while pulse_int_n='1'
                                // per zxnext.vhd:2037-2042 (process holds it 0
                                // while pulse_int_n='1', increments otherwise).
        }
    } else {
        // INT low — count up by `pulse_count_advance_` CPU clock edges
        // (one per T-state at active CPU speed, set by tick()); terminate
        // at machine-specific width.
        // VHDL:
        //   pulse_count_end = pulse_count(5) AND (machine_timing_48 OR
        //                                         machine_timing_p3 OR
        //                                         pulse_count(2));
        // i.e. when bit 5 is set AND (48K-or-+3 OR bit 2 is set).
        //   - 48K / +3 : terminates at count == 32 (bit5 first set).
        //   - 128K / Pentagon / Next-default : needs bit5 AND bit2 → count == 36.
        // VHDL's process (line 2035-2044) increments pulse_count ONLY while
        // pulse_count_end='0'; after terminate the count freezes until the
        // next "pulse_int_n='1'" cycle resets it.
        //
        // EOD-30c (2026-05-14): switch from the bit5/bit2 check to a direct
        // `count >= terminal` comparison. The original check was exact under
        // monotonic-increment-by-1 (the count hits exactly 32 or 36 once);
        // increment-by-`pulse_count_advance_` (4..23 per Z80 instruction)
        // can skip the exact terminal and overshoot to values where bit5
        // is set but bit2 is not (e.g. count 40 = 101000 in Next mode →
        // bit5=1, bit2=0 → not terminated by the bit formula). The direct
        // comparison terminates at the first count >= terminal regardless
        // of increment granularity. Mathematically equivalent to the VHDL
        // formula for the monotonic-increment-by-1 case it was designed
        // for, and a faithful generalisation to coarser per-instruction
        // ticks. Pre-fix (advance-by-1 per Z80 instruction) made the pulse
        // last up to 36 × ~23 T-states ≈ 828 T-states (vs VHDL spec 32/36),
        // causing the supervisor's $3F48 EI / $3F49 POP AF / $3F4A POP HL
        // / $3F4B RET dispatcher-exit to accept a nested IM 1 INT at the
        // $3F4A boundary and leak ~18 bytes of stack per fire (EOD-30b).
        const uint8_t terminal = machine_48_or_p3_ ? 32u : 36u;
        const uint32_t advanced =
            static_cast<uint32_t>(pulse_count_)
            + (pulse_count_advance_ ? pulse_count_advance_ : 1u);
        // Saturate to avoid uint8_t wrap when adding to a count close to
        // 0xFF (defensive — termination always fires well below).
        pulse_count_ = static_cast<uint8_t>(advanced > 0xFFu ? 0xFFu : advanced);

        if (pulse_count_ >= terminal) {
            pulse_int_n_ = true;
            // Counter reset happens naturally on the next tick (via the
            // pulse_int_n=='1' branch above) — mirrors VHDL line 2038.
            // Clear the int_unq one-shots across all devices: the unqualified
            // pulse has now fired and must not re-trigger. Wrapper-maintained
            // latches (int_status, im2_int_req) stay as they are.
            for (int k = 0; k < N; ++k) dev_[k].int_unq = false;
        }
    }
}

// step_dma_delay() — VHDL zxnext.vhd:2001-2010 (Agent F, Wave 3; Wave E
// enables the NMI term).
//
//   process (i_CLK_CPU)
//      if rising_edge(i_CLK_CPU) then
//         if reset = '1' then
//            im2_dma_delay <= '0';
//         else
//            im2_dma_delay <= (im2_dma_int) or (nmi_activated and nr_cc_dma_int_en_0_7)
//                              or (im2_dma_delay and dma_delay);
//
// Inputs:
//   - im2_dma_int          = dma_int_pending()     (OR-reduction across devices)
//   - nmi_activated        = nmi_activated_        (pushed from NmiSource::is_activated())
//   - nr_cc_dma_int_en_0_7 = nr_cc_dma_int_en_0_7_ (pushed from NR 0xCC bit 7)
//   - dma_delay            = dma_delay_ctrl_       (decoder RETI SRL window)
//
// The "self-hold" term (im2_dma_delay AND dma_delay) extends the latched state
// while the decoder keeps the SRL window asserted; once the window drops and
// no new im2_dma_int is pending, the latch deasserts naturally.
void Im2Controller::step_dma_delay() {
    const bool dma_int = dma_int_pending();
    const bool nmi_dma = nmi_activated_ && nr_cc_dma_int_en_0_7_;
    const bool hold    = im2_dma_delay_latched_ && dma_delay_ctrl_;
    im2_dma_delay_latched_ = dma_int || nmi_dma || hold;
}

uint8_t Im2Controller::compute_vector() const {
    // VHDL zxnext.vhd:1999 — im2_vector = nr_c0_im2_vector[2:0] & im2_vec[3:0] & '0'.
    //   Bits 7:5 = nr_c0_im2_vector[2:0]   (vector_base_msb3_)
    //   Bits 4:1 = im2_vec[3:0]            (index of S_ACK device)
    //   Bit    0 = '0'                     (vectors are even-aligned)
    //
    // VHDL im2_device.vhd:155 drives o_vec<=i_vec only while state = S_ACK.
    // Peripherals OR-reduce across all 14 devices (peripherals.vhd:134-144);
    // since at most one device is in S_ACK at a time, the OR is a plain
    // selection. When no device is in S_ACK, the OR-reduction is 0 — we
    // mirror that. ack_vector() returns 0xFF for the no-qualifying-device
    // fallback path; compute_vector() stays honest.
    uint8_t idx = 0;
    for (int i = 0; i < N; ++i) {
        if (dev_[i].state == DevState::S_ACK) {
            idx = static_cast<uint8_t>(i & 0x0F);
            break;
        }
    }
    return static_cast<uint8_t>(((vector_base_msb3_ & 0x07) << 5) | (idx << 1));
}

bool Im2Controller::device_ieo(int i) const {
    // VHDL im2_device.vhd:136-146 — IEO driven from state:
    //   S_0   : o_ieo <= i_iei                   (pass through when idle)
    //   S_REQ : o_ieo <= i_iei and reti_decode   (block unless RETI decode)
    //   other : o_ieo <= '0'                     (S_ACK / S_ISR block all)
    //
    // Chain from device 0 upward. Device 0's i_iei is hardwired to '1'
    // (peripherals.vhd:82 + zxnext.vhd:1984). Iterative walk; at most 14
    // devices so O(N) per lookup and O(N²)=196 ops per tick worst case is
    // negligible.
    if (i < 0 || i >= N) return false;
    bool iei = true;
    for (int k = 0; k <= i; ++k) {
        const Device& d = dev_[k];
        bool ieo;
        switch (d.state) {
            case DevState::S_0:   ieo = iei;                  break;
            case DevState::S_REQ: ieo = iei && reti_decode_;  break;
            default:              ieo = false;                break;  // S_ACK / S_ISR
        }
        if (k == i) return ieo;
        iei = ieo;
    }
    return iei;  // unreachable
}

// propagate_isr_serviced() — documented no-op.
//
// The VHDL model (im2_peripheral.vhd:137-148) detects a rising edge on the
// isr_serviced signal from im2_device and uses that edge to clear im2_int_req
// (line 175). In our single-threaded-tick emulator model, the state machine
// clears im2_int_req inline during the S_ISR → S_0 transition (see
// step_state_machine_with_iei above) — simpler than carrying a prev_state_[]
// shadow and avoids split-brain over who owns the clear. This function is
// kept as an explicit extension point for symmetry with the VHDL signal name.
void Im2Controller::propagate_isr_serviced() {
    // Intentionally empty — see function comment.
}

// -----------------------------------------------------------------------------
// Save / load.
//
// New schema, NO version byte — rewind buffers are in-process only and
// invalidated by any build that ships this scaffold. Pre-scaffold snapshots
// would deserialise as garbage; the user is expected to Reset after updating,
// which clears the rewind ring. This matches the style used by NextReg (see
// commit history for precedent).
// -----------------------------------------------------------------------------
// GH #27 S3 — the ONE field list (design §9.2). Block 5, 149 bytes: 14
// devices x 9 fields, then the decoder, pulse fabric, NR 0xC0 and DMA-delay
// scalars. Declaration order IS the stream order.
//
// The 14-device loop is §9.4's "array elements inside loops" class: it
// COLLAPSES to one declaration per field rather than expanding to 126, and
// the keys come from the literal table above so each device is named.
//
// The two enums are marshalled through a local `uint8_t`. DevState and
// DecState ARE `: uint8_t`-backed, so a `reinterpret_cast<uint8_t&>` would
// work here — it is not used, because the same declaration idiom then reads
// identically in `Mmu::describe_state`, where the enums are `int`-wide and it
// would NOT work. One idiom that is always right beats two that differ by a
// property of the enum a reader has to go and check.
void Im2Controller::describe_state(jnext::save::StateDesc& d) {
    // Devices.
    for (int i = 0; i < N; ++i) {
        Device& dv = dev_[i];
        const char* const* k = kDevStateKeys[i];
        d.boolean(k[0], dv.int_req);
        d.boolean(k[1], dv.int_req_d);
        d.boolean(k[2], dv.int_en);
        d.boolean(k[3], dv.int_unq);
        d.boolean(k[4], dv.int_status);
        d.boolean(k[5], dv.im2_int_req);
        uint8_t state = static_cast<uint8_t>(dv.state);
        d.enum8(k[6], state, kDevStateNames);
        dv.state = static_cast<DevState>(state);
        d.boolean(k[7], dv.dma_int_en);
        d.boolean(k[8], dv.exception);
    }
    // Decoder.
    {
        uint8_t dec = static_cast<uint8_t>(dec_state_);
        d.enum8("dec_state", dec, kDecStateNames);
        dec_state_ = static_cast<DecState>(dec);
    }
    d.boolean("reti_seen_pulse", reti_seen_pulse_);
    d.boolean("retn_seen_pulse", retn_seen_pulse_);
    d.boolean("reti_decode", reti_decode_);
    d.boolean("dma_delay_ctrl", dma_delay_ctrl_);
    d.u8("im_mode", im_mode_);
    // Pulse.
    d.boolean("pulse_int_n", pulse_int_n_);
    d.u8("pulse_count", pulse_count_);
    d.boolean("machine_48_or_p3", machine_48_or_p3_);
    // NR 0xC0.
    d.u8("vector_base_msb3", vector_base_msb3_);
    d.boolean("im2_mode", im2_mode_);
    d.boolean("stackless_nmi", stackless_nmi_);
    // DMA delay.
    d.u16("dma_int_en_mask14", dma_int_en_mask14_);
    d.boolean("im2_dma_delay_latched", im2_dma_delay_latched_);
    d.boolean("nmi_activated", nmi_activated_);
    d.boolean("nr_cc_dma_int_en_0_7", nr_cc_dma_int_en_0_7_);
    // ACK book-keeping.
    d.i32("last_acked", last_acked_);
    // Legacy API mask.
    d.u16("legacy_mask", legacy_mask_);
}

void Im2Controller::save_state(StateWriter& w) const {
    jnext::save::save_via_desc(*this, w, /*machine_level=*/false);
}

void Im2Controller::load_state(StateReader& r) {
    jnext::save::BinReadDesc d(r);
    describe_state(d);
    if (d.failed()) {
        // The only way this fires is an `enum8` ordinal the declaration does
        // not name — a stream and a build that disagree about an FSM. The
        // field keeps its pre-load value rather than taking a wrong FSM state
        // (§16.1: "a wrong FSM state is not a safe default"), the stream stays
        // in sync (the byte was consumed either way), and the fault is named.
        Log::cpu()->error("Im2Controller::load_state: the stream does not "
                          "match this build's declaration at '{}'",
                          d.failure() ? d.failure() : "?");
    }

    // GH #265 — the timing fields travel in a block appended at the end of
    // the Emulator stream (Emulator::load_state reads it when present);
    // an older snapshot leaves them at their untimed defaults.
    reset_timing();

    // C-IM2: derived cache, not part of the schema — recomputed by the
    // first post-load tick.
    quiescent_ = false;
}
