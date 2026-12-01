// ---------------------------------------------------------------------------
// jnext::dbg::Debugger — §4.1 CAP-CTL, control.
//
// Work package B1 of epic #276. Every verb here is the corresponding body of
// `src/debugger/debugger_manager.cpp` with the Qt removed: the same
// `DebugState` calls in the same order, the same GH #207 / #221 / #223
// behaviour, the same two target computations for end-of-frame and
// end-of-scanline. What the Qt version did AROUND them — the four panel
// `set_paused()` calls, the `emit paused()`, `update_actions()` — is a
// frontend's reaction to a transition, and becomes SES-02's `Paused` push in B3.
//
// TWO THINGS EVERY EXECUTE-FAMILY VERB DOES, and neither is optional:
//
//   * `impl_->execute_gate()`, the CTL-11 corruption gate. In Qt this is
//     `confirm_resume_if_corrupt()`, which ASKS; here it REFUSES with
//     `RefusedCorrupt`, and §4.1 puts the asking in the Qt adapter. A remote
//     client or a script gets the refusal, which is the behaviour §4.1 asks for.
//   * `impl_->arm(...)`, which records what the next stop will mean. See
//     `Debugger::state()` for why the backend has to remember it.
// ---------------------------------------------------------------------------

#include "debug/step_successors.h"
#include "debug/debugger_impl.h"

#include <optional>
#include <string>

#include "debug/disasm.h"
#include "debug/rewind_buffer.h"
#include "video/renderer.h"   // Renderer::FB_HEIGHT — the last visible row

namespace jnext {
namespace dbg {

// ---------------------------------------------------------------------------
// The two gates
// ---------------------------------------------------------------------------

Result Debugger::Impl::execute_gate() const {
    // Task 60b/60e: a failed rewind or state load leaves a partially restored
    // machine. Executing against it is what the guard exists to stop.
    const bool corrupt = !emu->last_state_error().empty();
    if (guard.needs_confirmation(corrupt, emu->state_error_generation()))
        return Result::RefusedCorrupt;
    return Result::Ok;
}

Result Debugger::Impl::rewind_refusal() const {
    if (!emu) return Result::Unsupported;
    // Order matters and is §4.1 CTL-09's: RZX first, because it is a refusal
    // about the RECORDING rather than about the buffer, and it must not be
    // reported as "nothing to rewind to".
    if (emu->rzx_recorder().is_recording() || emu->rzx_player().is_playing())
        return Result::RefusedRzx;
    const RewindBuffer* rb = emu->rewind_buffer();
    if (!rb || rb->empty()) return Result::RefusedUnavailable;
    return Result::Ok;
}

// ---------------------------------------------------------------------------
// CTL-01 / CTL-02 — pause, run
// ---------------------------------------------------------------------------

Result Debugger::pause(ClientId by) {
    if (!impl_->emu && !impl_->serves(Capability::Pause)) return Result::Unsupported;
    if (const Result nested = impl_->refuse_inside_delivery("pause"); nested != Result::Ok)
        return nested;
    if (!impl_->emu) {
        // TGT-05: ALWAYS sent, even when the target believes it is paused. A remote
        // jnext's own GUI may have resumed it, and DZRP has no "resumed" notification;
        // a paused remote ignores a CMD_PAUSE.
        const Result r = impl_->target.pause();
        if (r != Result::Ok) return r;
        impl_->apply_stop(/*from_event=*/false);
        impl_->arm(PauseReason::Kind::User, by);
        return Result::Ok;
    }
    // Idempotent (CTL-01): DebugState::pause() is, and re-pausing an already
    // paused machine re-attributes the stop to the caller, which is what "last
    // verb wins" means.
    //
    // GH #276 B2 — AN EXPLICIT PAUSE IS A STOP, so the transient subscriptions
    // go (§4.3). That is what makes "pause, then Run, and the machine runs past
    // the Run-to-Here target" behave as it does today, where `resume()`'s
    // `clear_oneshot()` did it one transition later.
    impl_->ds().pause();
    // `from_event=false` (GH #276 B3): an explicit `pause()` drops the transients
    // but is NOT an `Action::Stop`, so SES-04's `ExitNonZero` must not fire for
    // it. A client asking the machine to hold still under `--headless` is asking
    // for a pause, not for the process to exit.
    impl_->apply_stop(/*from_event=*/false);
    impl_->arm(PauseReason::Kind::User, by);
    return Result::Ok;
}

Result Debugger::run(ClientId by) {
    if (!impl_->emu && !impl_->serves(Capability::Run)) return Result::Unsupported;
    if (const Result nested = impl_->refuse_inside_delivery("run"); nested != Result::Ok)
        return nested;
    return impl_->run_verb(by);
}

// The body of CTL-02, callable without the delivery refusal by exactly one
// caller: `detach()`, whose release of the departing client's own pause is a
// SESSION operation (a listener may detach from inside a delivery — a handler's
// `log()` reaches every listener), and SES-01's "a crashed DeZog must not leave
// the machine hung" must not depend on where the detach came from.
Result Debugger::Impl::run_verb(ClientId by) {
    if (!emu) {
        // TGT-05: a target that is already running is a no-op (CTL-02, GH #223), and
        // nothing is sent. No corruption gate: that is the local machine's.
        if (!serves(Capability::Run)) return Result::Unsupported;
        if (!paused_now()) return Result::Ok;
        const Result r = target.resume(Temporaries{});
        if (r != Result::Ok) return r;
        ++remote_resume_gen;
        arm(PauseReason::Kind::None, by);
        return Result::Ok;
    }
    // GH #223 — Run on an already-running machine is a no-op that still returns
    // Ok, and it must return BEFORE the corruption gate: DebugState::resume()
    // clears the one-shot breakpoint, so reaching it here would silently throw
    // away a pending Run to Here or step-over target. Ordered exactly as
    // DebuggerManager::on_run() orders it, and for the same reason.
    //
    // GH #276 B2 — and it must return before the TRANSIENT DROP below for the
    // same reason, now that Step Over and Run to Here arm a transient
    // subscription instead of that one-shot. CTL-02-04/05 pin the property:
    // a redundant `run()` must not clear a pending target.
    if (!ds().paused()) return Result::Ok;

    const Result gate = execute_gate();
    if (gate != Result::Ok) return gate;

    // NOTE — `run()` does NOT drop the transient subscriptions, and that is a
    // DEPARTURE from `DebugState::resume()`'s `clear_oneshot()` rather than an
    // oversight. §4.3 gives DeZog TWO temporary breakpoints per `CMD_CONTINUE`,
    // which the adapter arms and then continues: a `run()` that cleared them
    // would clear what the same operation had just asked for, and the protocol
    // could not work at all. The rule §4.3 states is "auto-removed at the next
    // STOP", and that is where they go — `Impl::apply_stop()` for a stop the
    // backend caused, and `Debugger::pause()` for an explicit one, which is the
    // transition `resume()`'s clear was really standing in for.
    ds().resume();
    // A stop after a free run is explained by the machine, not by this verb.
    arm(PauseReason::Kind::None, by);
    return Result::Ok;
}

// ---------------------------------------------------------------------------
// CTL-03 / CTL-04 / CTL-05 — the three steps
// ---------------------------------------------------------------------------

// The non-local stepping helpers (TGT-06). Every verb gates in this order: the capability
// (`Unsupported`: the target's own reason is `why_unavailable()`, and a target with no
// debuggee lacks both bits), then the target running (`RefusedRunning`: a second CMD_CONTINUE
// while one is out would break the one-notification-per-CONTINUE bookkeeping).
Result Debugger::Impl::remote_gate(Capability c) const {
    if (!serves(c)) return Result::Unsupported;
    if (!paused_now()) return Result::RefusedRunning;
    return Result::Ok;
}

bool Debugger::Impl::remote_successors(StepKind kind, Temporaries& out, std::string& why) {
    const StepSuccessors s = step_successors(
        target.registers(), self->memory_reader(), self->operand_reader(), kind,
        [this](uint8_t reg) { return target.nextreg_read(reg); });
    if (s.status != StepSuccessors::Status::Ok) {
        why = s.why;
        return false;
    }
    out.count = s.count;
    out.addr  = s.addr;
    return true;
}

bool Debugger::Impl::remote_out_iteration(std::string& why) {
    const Z80Registers r  = target.registers();
    const DisasmReadFn rd = self->memory_reader();
    Temporaries t;
    // The local Step Out runs instruction by instruction and ends at the first RET that pops past the armed SP, at any depth. While SP is at
    // or below the armed SP a stepped-over call's own RET cannot pass it, so Over is the same walk in fewer round trips; once SP is above it
    // (the routine has let go of its frame) a nested RET can end the step, so the call is entered.
    const StepKind kind = stack_pos(r.SP) > stack_pos(out_armed_sp) ? StepKind::Into : StepKind::Over;
    if (!remote_successors(kind, t, why)) return false;
    const Result res = target.resume(t);
    if (res != Result::Ok) {
        why = std::string("the target refused to resume: ") + result_name(res);
        return false;
    }
    out_prev_sp  = r.SP;
    out_prev_op  = rd(r.PC);
    out_prev_op2 = rd(static_cast<uint16_t>(r.PC + 1));
    remote_temps = t;
    ++remote_resume_gen;
    return true;
}

void Debugger::Impl::out_release() {
    if (out_watch_on && !out_watch_borrowed) target.remove_watchpoint(out_watch_h);
    out_watch_on = out_watch_borrowed = false;
    out_watch_h  = 0;
    out_by_return = false;
}

// A stop of Step Out by return address, at W (the temporary) or by the watch on S. SP and PC are read live.
//  - `SP == S+2` above the armed SP, and for a watch stop `PC == word(S)`: a RET read the slot: done.
//  - `SP < S` at W: a deeper activation returned to the same address: resume with the same temporaries.
//  - anything else (a POP, `EX (SP),HL`, `JP (HL)` back to W): hand over to the loop, from here, with the same armed SP.
void Debugger::Impl::out_by_return_stop(bool at_watch) {
    const Z80Registers r = target.registers();
    const uint16_t sp2 = static_cast<uint16_t>(out_slot + 2);
    uint8_t wb[2] = {0, 0};
    (void)self->peek(MemSpace::cpu(), out_slot, 2, wb);
    const uint16_t word = static_cast<uint16_t>(wb[0] | (wb[1] << 8));
    const bool ret_read = r.SP == sp2 && r.SP > out_armed_sp && (!at_watch || r.PC == word);
    if (ret_read) {
        apply_stop(false);
        return;
    }
    if (!at_watch && r.SP < out_slot) {
        if (target.resume(remote_temps) == Result::Ok) {
            ++remote_resume_gen;
            return;
        }
        apply_stop(false);
        return;
    }
    out_release();
    std::string why;
    if (!remote_out_iteration(why)) {
        self->log(CLIENT_NONE, LogLevel::Warn, "target: Step Out stopped: " + why);
        apply_stop(false);
    }
}

// Single Step over a target: ONE CMD_CONTINUE to the instruction's successors, waited for here
// (CTL-03's contract holds on both facades: the step is done when this returns). A stop that does
// not come within the target's response timeout (`DI : HALT`, which never reaches a successor) is
// ended with a pause, and lands where the local step lands: on the HALT.
Result Debugger::Impl::remote_step_into(ClientId by) {
    Temporaries t;
    std::string why;
    if (!remote_successors(StepKind::Into, t, why)) {
        self->log(by, LogLevel::Warn, "STEP REFUSED: Single Step refused: " + why);
        return Result::RefusedUnavailable;
    }
    // SES-01 pause ownership, as locally: stepping a paused machine continues its paused stretch.
    const ClientId origin = pause_origin != CLIENT_NONE ? pause_origin : self->state().pause_reason.by;
    const Result r = target.resume(t);
    if (r != Result::Ok) return r;
    ++remote_resume_gen;
    arm(PauseReason::Kind::Step, by);
    pause_origin = origin;
    remote_verb  = RemoteVerb::Into;
    remote_temps = t;
    bool timed_out = false;
    while (!paused_now()) {
        if (!serves(Capability::Run)) break;   // the link was lost: a lost target reports itself paused
        if (target.wait_stop()) {
            service_target_stops();
            continue;
        }
        if (!serves(Capability::Run)) break;   // the wait itself found the link lost: no timeout pause into it
        if (timed_out) break;   // the second wait failed too: the link is lost
        timed_out = true;
        self->log(by, LogLevel::Warn,
                  "the single step did not complete within the target's response timeout: paused");
        if (target.pause() != Result::Ok) break;
    }
    if (!paused_now() || !serves(Capability::Run)) {
        remote_verb  = RemoteVerb::None;
        remote_temps = Temporaries{};
        return Result::Unsupported;
    }
    // The step's OWN stop, if it had one, is the reason, as locally (REQ-zrcp-05): a subscription's
    // `Stop` or a watch the stepped instruction hit was latched by the stop; `state()` reads those
    // only when no verb is armed, so the armed `Step` steps aside.
    if (event_stop_latched && event_stop_gen == remote_resume_gen) armed_reason = PauseReason::Kind::None;
    return Result::Ok;
}

Result Debugger::step_into(ClientId by) {
    if (const Result nested = impl_->refuse_inside_delivery("step_into"); nested != Result::Ok)
        return nested;
    if (!impl_->emu) {
        if (const Result g = impl_->remote_gate(Capability::InstructionStep); g != Result::Ok) return g;
        return impl_->remote_step_into(by);
    }
    const Result gate = impl_->execute_gate();
    if (gate != Result::Ok) return gate;

    // SES-01 pause ownership (GH #280 N1). Stepping a machine that is ALREADY
    // paused continues the paused stretch: whoever held it before this step —
    // the client that first paused it, kept across earlier steps — is kept as
    // its origin, so this stepper's detach can hand the pause back. A step
    // that PAUSES a running machine starts a stretch of its own. Read before
    // `arm()`, which clears it.
    const ClientId origin =
        !impl_->ds().paused()                  ? CLIENT_NONE
        : impl_->pause_origin != CLIENT_NONE   ? impl_->pause_origin
                                               : state().pause_reason.by;

    if (!impl_->ds().paused()) impl_->ds().pause();

    // REQ-zrcp-05 (GH #280 finding) — ARM BEFORE THE STEP. `arm()` clears the
    // stop evidence of the stop the machine is leaving (the event-stop latch,
    // `matched[]`), and the magic / legacy-watch latches go with it here for
    // the same reason. Armed AFTER the step, as B1 did, it also cleared what
    // THIS step's own boundary delivered — a watch the stepped instruction
    // hit, the magic opcode it executed — so `state()` said `Step` for a stop
    // an event caused, and a ZRCP `run n` could not see it.
    impl_->arm(PauseReason::Kind::Step, by);
    impl_->pause_origin = origin;
    impl_->ds().clear_stop_evidence();

    // GH #207 — debugger_step(), not the raw execute_single_instruction()
    // primitive: while the debugger holds the machine nothing else calls
    // run_frame(), so the Step has to turn frames over too, and a Step at a HALT
    // has to run the halt out (the CPU leaves it only on an accepted interrupt).
    impl_->target.step_instruction();
    impl_->ds().pause();

    // The step's OWN stop, if it had one, is the reason: a subscription's
    // `Stop`, the magic opcode or a legacy watchpoint, each latched during the
    // step above. `state()` reads those only when no verb is armed, so the
    // armed `Step` steps aside — "pause_reason reflects them" (REQ-zrcp-05).
    if (impl_->event_stop_latched || impl_->ds().magic_stop() || impl_->ds().watch_stop())
        impl_->armed_reason = PauseReason::Kind::None;
    return Result::Ok;
}

Result Debugger::step_over(ClientId by) {
    if (const Result nested = impl_->refuse_inside_delivery("step_over"); nested != Result::Ok)
        return nested;
    if (!impl_->emu) {
        if (const Result g = impl_->remote_gate(Capability::InstructionStep); g != Result::Ok) return g;
        // Not call-like: a Single Step, as locally. Call-like: one CONTINUE to the instruction(s)
        // after it (two for `RST $08`), asynchronous.
        if (!::is_call_like(impl_->target.registers().PC, memory_reader()))
            return impl_->remote_step_into(by);
        Temporaries t;
        std::string why;
        if (!impl_->remote_successors(StepKind::Over, t, why)) {
            log(by, LogLevel::Warn, "STEP REFUSED: Step Over refused: " + why);
            return Result::RefusedUnavailable;
        }
        const Result r = impl_->target.resume(t);
        if (r != Result::Ok) return r;
        ++impl_->remote_resume_gen;
        impl_->arm(PauseReason::Kind::Step, by);
        impl_->remote_verb  = Impl::RemoteVerb::Over;
        impl_->remote_temps = t;
        return Result::Ok;
    }
    const Result gate = impl_->execute_gate();
    if (gate != Result::Ok) return gate;

    if (!impl_->ds().paused()) impl_->ds().pause();

    const uint16_t pc = impl_->emu->cpu().get_registers().PC;
    if (!::is_call_like(pc, memory_reader())) {
        // CTL-04: anything that is not CALL-like behaves as CTL-03, which
        // includes arming `Step` — so this is the whole of the else branch.
        return step_into(by);
    }

    // The targets come from step_successors(): the instruction after the CALL / RST / DJNZ, and for
    // `RST $08` (an esxDOS call, which returns past its DEFB function byte) the byte after that too. A
    // remote Step Over reads the same function, so the two never differ.
    const jnext::dbg::StepSuccessors succ = jnext::dbg::step_successors(
        impl_->emu->cpu().get_registers(), memory_reader(), operand_reader(), jnext::dbg::StepKind::Over);
    // GH #276 B2 — a REAL transient `Execute` subscription, replacing
    // `DebugState::step_over`'s single one-shot. §4.3 makes transient
    // subscriptions unlimited in number, exempt from the master switch and
    // auto-removed at the next stop; the one-shot was one, exempt, and cleared
    // by `resume()`. Unlimited is what DeZog's two temporary breakpoints per
    // `CMD_CONTINUE` need, and what makes a Step Over inside a Run to Here
    // possible at all.
    //
    // `step_over_subscribed()` is `step_over()` minus the one-shot: the step
    // MODE is unchanged, so `state().step_mode` still reports `Over` and every
    // CTL-04 row that asserts it still holds.
    for (uint8_t i = 0; i < succ.count; ++i) {
        Subscription tgt;
        tgt.kind      = EventKind::Execute;
        tgt.filter.lo = succ.addr[i];
        tgt.filter.hi = succ.addr[i];
        tgt.transient = true;
        tgt.action    = Action::Stop;
        (void)subscribe(by, tgt);
    }
    impl_->ds().step_over_subscribed();
    // ASYNCHRONOUS — the stop arrives later, and it is a step completing rather
    // than a run reaching a target, so the reason is Step (CTL-13's "a step verb
    // completed"), not RunTo.
    impl_->arm(PauseReason::Kind::Step, by);
    return Result::Ok;
}

Result Debugger::step_out(ClientId by) {
    if (const Result nested = impl_->refuse_inside_delivery("step_out"); nested != Result::Ok)
        return nested;
    if (!impl_->emu) {
        if (const Result g = impl_->remote_gate(Capability::InstructionStep); g != Result::Ok) return g;
        impl_->out_armed_sp = impl_->target.registers().SP;
        impl_->out_release();
        // By return address (R3.4): the innermost frame of the walked stack gives the slot S and the word W a RET
        // would pop; one CMD_CONTINUE to W, with a read watch on S where the target has watchpoints. With no frame,
        // or a W the target cannot break at (ROM, pages a stub reserves), it is DeZog's loop, instruction by instruction.
        {
            // Only the innermost frame is used: walk to it and no further (a stop's reads cost bytes on a slow link).
            const std::optional<CallFrame> inner = impl_->remote_innermost_frame();
            uint8_t wb[2] = {0, 0};
            if (inner && inner->sp_at_call <= 0xFFFE &&
                peek(MemSpace::cpu(), inner->sp_at_call, 2, wb).status == Result::Ok) {
                const uint16_t S = inner->sp_at_call;
                const uint16_t W = static_cast<uint16_t>(wb[0] | (wb[1] << 8));
                if (impl_->target.can_break_at(W)) {
                    Temporaries t;
                    t.count   = 1;
                    t.addr[0] = W;
                    if (impl_->serves(Capability::Watchpoints)) {
                        const Impl::WpKey key{S, static_cast<uint16_t>(S + 1), PAGE_ANY, static_cast<uint8_t>(Access::Read)};
                        if (impl_->remote_wps.count(key)) {
                            impl_->out_watch_on = impl_->out_watch_borrowed = true;
                        } else {
                            const auto r = impl_->target.add_watchpoint(S, static_cast<uint16_t>(S + 1), PAGE_ANY, Access::Read);
                            if (r) {
                                impl_->out_watch_on = true;
                                impl_->out_watch_h  = r.value;
                            }
                        }
                    }
                    const Result res = impl_->target.resume(t);
                    if (res == Result::Ok) {
                        impl_->out_by_return = true;
                        impl_->out_slot      = S;
                        impl_->out_ret       = W;
                        impl_->remote_temps  = t;
                        ++impl_->remote_resume_gen;
                        impl_->arm(PauseReason::Kind::Step, by);
                        impl_->remote_verb = Impl::RemoteVerb::Out;
                        return Result::Ok;
                    }
                    impl_->out_release();   // refused: DeZog's loop below
                }
            }
        }
        // DeZog's loop: one Step Over per iteration until a return pops past the SP armed here
        // (`step_out_returned()`, the local predicate); `service_target_stops()` runs the loop.
        std::string why;
        if (!impl_->remote_out_iteration(why)) {
            log(by, LogLevel::Warn, "STEP REFUSED: Step Out refused: " + why);
            return Result::RefusedUnavailable;
        }
        impl_->arm(PauseReason::Kind::Step, by);
        impl_->remote_verb = Impl::RemoteVerb::Out;
        return Result::Ok;
    }
    const Result gate = impl_->execute_gate();
    if (gate != Result::Ok) return gate;

    if (!impl_->ds().paused()) impl_->ds().pause();

    impl_->ds().step_out(impl_->emu->cpu().get_registers().SP);
    impl_->arm(PauseReason::Kind::Step, by);
    return Result::Ok;
}

// ---------------------------------------------------------------------------
// CTL-06 / CTL-07 / CTL-08 — the run-to family
// ---------------------------------------------------------------------------

Result Debugger::run_to(ClientId by, uint16_t addr, MemSpace space) {
    if (const Result nested = impl_->refuse_inside_delivery("run_to"); nested != Result::Ok)
        return nested;
    if (!impl_->emu) {
        // CMD_CONTINUE's temporaries carry a 64K address only.
        if (space.kind != MemSpace::Kind::Cpu) return Result::Unsupported;
        if (const Result g = impl_->remote_gate(Capability::RunToCursor); g != Result::Ok) return g;
        Temporaries t;
        t.count   = 1;
        t.addr[0] = addr;
        const Result r = impl_->target.resume(t);
        if (r != Result::Ok) return r;
        ++impl_->remote_resume_gen;
        impl_->arm_target(PauseReason::Kind::RunTo, by, addr, EVENT_NONE);
        impl_->remote_verb  = Impl::RemoteVerb::RunTo;
        impl_->remote_temps = t;
        return Result::Ok;
    }
    const Result gate = impl_->execute_gate();
    if (gate != Result::Ok) return gate;

    impl_->retarget_pause(by);
    // GH #276 B2 — the same transient `Execute`, for the same reasons as
    // step_over() above. CTL-06 is "Run to Here", and RSP's `i<len>` is
    // `run_to(pc + len)`.
    Subscription tgt;
    tgt.kind      = EventKind::Execute;
    tgt.filter.lo = addr;
    tgt.filter.hi = addr;
    tgt.filter.space = space;
    tgt.transient = true;
    tgt.action    = Action::Stop;
    const Expected<EventId> t = subscribe(by, tgt);
    impl_->ds().run_to_subscribed();
    impl_->arm_target(PauseReason::Kind::RunTo, by, addr,
                      t.status == Result::Ok ? t.value : EVENT_NONE);
    return Result::Ok;
}

Result Debugger::run_to_source_line(ClientId by, const std::string& file_line) {
    if (const Result nested = impl_->refuse_inside_delivery("run_to_source_line"); nested != Result::Ok)
        return nested;
    if (!impl_->emu) return impl_->remote_run_to_source_line(by, file_line);
    const Result gate = impl_->execute_gate();
    if (gate != Result::Ok) return gate;
    // Refused with the machine untouched: before the pause, so a running machine
    // keeps running when the line has no code.
    if (impl_->client_gone(by)) return Result::RefusedUnavailable;
    const SourceResolution r = source_map().resolve(file_line);
    if (r.starts.empty()) return Result::RefusedUnavailable;

    impl_->retarget_pause(by);
    Subscription like;
    like.kind      = EventKind::Execute;
    like.transient = true;
    like.action    = Action::Stop;
    (void)subscribe_source_line(by, file_line, like);   // cannot be refused: the checks above ran
    impl_->ds().run_to_subscribed();
    impl_->arm_target(PauseReason::Kind::RunTo, by, r.starts.front().address, EVENT_NONE);
    for (const SourceAddress& s : r.starts) impl_->armed_targets.push_back(s.address);
    return Result::Ok;
}

Result Debugger::run_to_cycle(ClientId by, uint64_t master_cycle) {
    if (!impl_->emu) return Result::Unsupported;
    if (const Result nested = impl_->refuse_inside_delivery("run_to_cycle"); nested != Result::Ok)
        return nested;
    const Result gate = impl_->execute_gate();
    if (gate != Result::Ok) return gate;

    if (!impl_->ds().paused()) impl_->ds().pause();
    impl_->ds().run_to_cycle(master_cycle);
    // No target ADDRESS — the target is a cycle, and `state()` reports RunTo for
    // an armed run-to with no address rather than trying to match a PC.
    impl_->arm(PauseReason::Kind::RunTo, by);
    return Result::Ok;
}

Result Debugger::run_to_frame(ClientId by, uint32_t frame) {
    if (!impl_->emu) return Result::Unsupported;
    if (const Result nested = impl_->refuse_inside_delivery("run_to_frame"); nested != Result::Ok)
        return nested;
    // TIME-03, forward only. The frame's start cycle is derivable without the
    // rewind buffer: frames are a fixed number of master cycles apart, and one
    // frame's start is known (`current_frame_cycle()`).
    //
    // WHICH frame `current_frame_cycle()` names is the whole difficulty, and two
    // cuts of this verb got it wrong. At a FRAME BOUNDARY `run_frame()` has
    // already advanced `frame_cycle_` to the next frame's start
    // (`frame_cycle_ = frame_end`, emulator.cpp) while `frame_num_` still counts
    // the frame that finished, so the two disagree by exactly one frame — and a
    // paused debugger is at a boundary almost always.
    //
    // THE BASE IS DERIVED FROM THE RAW COUNTER, NOT FROM THE TAG, and that is
    // the whole of the second fix. `frame_tag()` clamps (`raw > 0 ? raw - 1 : 0`),
    // so `tag == 0` means BOTH "frame 0 has finished" and "nothing has run yet";
    // a base of `tag + 1` at a boundary is right for the first and wrong for the
    // second, and `run_to_frame(3)` on a never-run machine landed in frame 2
    // (rows TIME-03-04/05). The raw counter has no such ambiguity: it is K+1
    // during frame K and 0 before anything runs, so
    //
    //     mid-frame K:   raw = K+1, frame_cycle_ = start of K   -> base = raw-1
    //     at a boundary: raw = K+1, frame_cycle_ = start of K+1 -> base = raw
    //     never run:     raw = 0,   frame_cycle_ = start of 0   -> base = raw
    //     on a restored start of K (a rewind landed there):
    //                    raw = K+1, frame_cycle_ = start of K   -> base = raw-1
    //
    // is exact in all four (GH #278 added the fourth: a ring snapshot is taken
    // after the counter counted its frame, so a rewind lands at a boundary that
    // is already counted, and `base = raw` sent run_to_frame(K+1) to the start
    // of K). `raw - 1` cannot underflow: a frame in progress, or a restored
    // one, means at least one `begin_new_frame()` has run.
    const uint32_t now = frame_tag(*impl_->emu);
    if (frame <= now) return Result::RefusedUnavailable;   // forward only

    // ONE residual, stated rather than hidden: on a never-run machine the
    // refusal above reads the clamped tag, so `run_to_frame(0)` is refused even
    // though frame 0 has not begun. That is the safe side of the clamp's
    // ambiguity — a refusal is an answer a caller can act on, where a stop that
    // ran nothing would look like the frame had begun. The same holds on a
    // restored start of K: its tag is K, so run_to_frame(K) is refused although
    // K has not begun again.
    const uint32_t raw  = impl_->emu->frame_num();
    const bool counted  = impl_->emu->frame_in_progress() ||
                          impl_->emu->at_restored_frame_start();
    const uint32_t base = (counted && raw > 0) ? raw - 1u : raw;
    const MachineTiming& t = impl_->emu->timing();
    const uint64_t target = impl_->emu->current_frame_cycle()
                          + static_cast<uint64_t>(frame - base) * t.master_cycles_per_frame;
    return run_to_cycle(by, target);
}

Result Debugger::run_to_end_of_frame(ClientId by) {
    if (!impl_->emu) return Result::Unsupported;
    if (const Result nested = impl_->refuse_inside_delivery("run_to_end_of_frame"); nested != Result::Ok)
        return nested;
    // Moved verbatim from DebuggerManager::on_run_to_eof(), comment included:
    //
    // Target the midpoint of the last visible scanline, so that when the CPU
    // stops every framebuffer row has been rendered and the video panel shows a
    // complete picture. If we are already past that point in the current frame
    // (e.g. stepping from blanking), target the same scanline in the next frame.
    //
    // The last visible row is framebuffer row FB_HEIGHT-1, and since G164v2
    // (Task 13) `fb_row = raw_vc - vblank_top()` — so the RAW VC we must run to
    // is FB_HEIGHT-1 + vblank_top() (287 on the NEXT family, 303 on Pentagon,
    // 263 on the 60 Hz overrides), not the bare FB_HEIGHT-1 = 255 this used to
    // target. Stopping at raw VC 255 left the bottom 32 framebuffer rows
    // undrawn, so "Run to EOF" never actually reached the end of the frame.
    if (!impl_->ds().paused()) return Result::RefusedRunning;

    const uint64_t frame_start = impl_->emu->current_frame_cycle();
    const MachineTiming& t = impl_->emu->timing();
    const uint64_t last_vis_vc =
        static_cast<uint64_t>(Renderer::FB_HEIGHT - 1
                              + impl_->emu->video_timing().vblank_top());
    const uint64_t last_vis_mid = last_vis_vc * t.master_cycles_per_line
                                  + t.master_cycles_per_line / 2;
    uint64_t target = frame_start + last_vis_mid;
    if (impl_->emu->clock().get() >= target)
        target += t.master_cycles_per_frame;

    return run_to_cycle(by, target);
}

Result Debugger::run_to_end_of_scanline(ClientId by) {
    if (!impl_->emu) return Result::Unsupported;
    if (const Result nested = impl_->refuse_inside_delivery("run_to_end_of_scanline"); nested != Result::Ok)
        return nested;
    // Moved verbatim from DebuggerManager::on_run_to_eosl(), comment included:
    //
    // Calculate the cycle at the end of the current scanline, then round up to
    // the next scanline boundary. Past the last visible row -> jump straight to
    // the next frame start.
    //
    // `next_line_vc` is a RAW VC; the visible framebuffer occupies raw VC
    // [vblank_top(), vblank_top()+FB_HEIGHT). Comparing the raw VC directly
    // against FB_HEIGHT (as this used to) misclassified raw VC 256..287 — the
    // bottom border, framebuffer rows 224..255 — as blanking, so "Run to EOSL"
    // skipped to the next frame instead of the next scanline for the last 32
    // visible rows. G164v2 / Task 13.
    if (!impl_->ds().paused()) return Result::RefusedRunning;

    const uint64_t frame_start = impl_->emu->current_frame_cycle();
    const uint64_t elapsed     = impl_->emu->clock().get() - frame_start;
    const MachineTiming& t = impl_->emu->timing();
    const uint64_t next_line_start =
        ((elapsed / t.master_cycles_per_line) + 1) * t.master_cycles_per_line;
    const uint64_t next_line_vc = next_line_start / t.master_cycles_per_line;
    const int next_fb_row = static_cast<int>(next_line_vc)
                          - impl_->emu->video_timing().vblank_top();
    const uint64_t target = (next_fb_row >= Renderer::FB_HEIGHT)
                          ? frame_start + t.master_cycles_per_frame
                          : frame_start + next_line_start;

    return run_to_cycle(by, target);
}

// ---------------------------------------------------------------------------
// CTL-09 / CTL-10 — reverse execution
//
// SYNCHRONOUS, and the three refusals are distinguished (§4.1): `RefusedRzx`,
// `RefusedUnavailable` (nothing to rewind to, a frame outside the ring, or no
// trace to find the instruction in) and `RefusedCorrupt` (the restore itself
// failed and left the machine torn — the case DebuggerManager surfaces with
// warn_state_corrupt()).
//
// GH #278 WP3 — WHICH FAILURE IT WAS IS READ OFF THE CORRUPTION COUNTER, not
// guessed from the `false`. `Emulator::step_back()` / `rewind_to_frame()`
// return the same `false` for a benign refusal (the trace is off or empty, the
// frame has no snapshot) as for a torn restore, and these verbs used to call
// every one of them `RefusedCorrupt` — so a client was told the machine was
// corrupt when nothing had been touched, and the Qt window would have shown its
// "Rewind Failed" modal for a trace that was merely switched off (QRW-14). A
// torn restore is exactly the event that bumps `state_error_generation()`
// (`Emulator::load_state()`), so a counter that moved during the call is the
// one answer that means corrupt.
//
// NOT GATED ON AN EARLIER CORRUPTION (GH #278 WP3). CTL-11 stops a torn machine
// from EXECUTING; a rewind does not execute it, it REPLACES it — and a restore
// that succeeds clears `last_state_error()` (`load_state()` starts by clearing
// it), so rewinding is how a user gets OUT of a corrupt state short of a reset.
// The Qt window has always allowed it, without a prompt. Gating it here would
// have refused the one way back with a "could not restore" that never tried.
// ---------------------------------------------------------------------------

namespace {

/// The result of a rewind the Emulator reported as failed: `RefusedCorrupt`
/// iff a restore tore the machine (the corruption counter moved), else the
/// benign `RefusedUnavailable`.
Result rewind_failure(const Emulator& emu, uint64_t gen_before) {
    return emu.state_error_generation() != gen_before ? Result::RefusedCorrupt
                                                      : Result::RefusedUnavailable;
}

// WHY a rewind was refused, in a user's words, for every benign refusal
// (RefusedRzx / RefusedUnavailable). Read from the machine after the refusal:
// the order is the order the refusal checks run in. `frame` is the
// rewind_to_frame() target, or empty for a step back.
std::string rewind_refusal_reason(Emulator& emu, std::optional<uint32_t> frame) {
    if (emu.rzx_recorder().is_recording())
        return "an RZX recording is being made - stop it first";
    if (emu.rzx_player().is_playing())
        return "an RZX recording is playing - stop it first";
    const RewindBuffer* rb = emu.rewind_buffer();
    if (!rb)
        return "rewind is off - turn on Debug > Rewind > Enable Rewind and run forward";
    if (rb->empty())
        return "the rewind buffer holds no frames yet - run forward first";
    if (frame) {
        if (*frame < rb->oldest_frame_num() || *frame > rb->newest_frame_num())
            return "frame " + std::to_string(*frame) + " is not in the rewind buffer (it holds "
                   "frames " + std::to_string(rb->oldest_frame_num()) + " to " +
                   std::to_string(rb->newest_frame_num()) + ")";
        return "frame " + std::to_string(*frame) + " has no snapshot in the rewind buffer";
    }
    if (const auto f = emu.last_rewind_crossing_frame())
        return "it would undo a change you made from the debugger in frame " +
               std::to_string(*f) +
               " - use Frame Back (or the slider) to that frame's start, which undoes the "
               "change, or carry on forward";
    if (!emu.trace_log().enabled())
        return "the instruction trace is off - turn on Debug > Trace > Enable Trace "
               "and run forward";
    if (emu.trace_log().size() == 0)
        return "the instruction trace is empty - run forward first";
    return "the rewind could not be done";
}

}  // namespace

void Debugger::Impl::explain_rewind_refusal(ClientId by, const std::string& verb,
                                            const std::string& reason) {
    self->log(by, LogLevel::Warn,
              "REWIND REFUSED: " + verb + " refused: " + reason +
                  ". See the user guide: Debugger > Functions > Backward execution (rewind)");
}

Result Debugger::step_back(ClientId by, uint32_t n) {
    if (!impl_->emu) return Result::Unsupported;
    if (const Result nested = impl_->refuse_inside_delivery("step_back"); nested != Result::Ok)
        return nested;
    const Result refusal = impl_->rewind_refusal();
    if (refusal != Result::Ok) {
        // REFUSED, AND SAID (fail loud). The refusal is decided before
        // `Emulator::step_back()` runs, so that function's own RZX refusal —
        // which logs it — is never reached: log it through the same function,
        // with the same words, as it always was (WP3 review item 1; row
        // CTL-09-06). NOT inside `rewind_refusal()`, which `rewind_blocked()`
        // also calls on every greying tick.
        if (refusal == Result::RefusedRzx) impl_->emu->rzx_blocks_rewind("step_back");
        impl_->explain_rewind_refusal(by, "Step Back",
                                      rewind_refusal_reason(*impl_->emu, std::nullopt));
        return refusal;
    }

    const uint64_t gen = impl_->emu->state_error_generation();
    if (!impl_->emu->step_back(static_cast<int>(n == 0 ? 1 : n))) {
        const Result r = rewind_failure(*impl_->emu, gen);
        if (r != Result::RefusedCorrupt)
            impl_->explain_rewind_refusal(by, "Step Back",
                                          rewind_refusal_reason(*impl_->emu, std::nullopt));
        return r;
    }

    impl_->arm(PauseReason::Kind::Step, by);
    return Result::Ok;
}

Result Debugger::rewind_to_frame(ClientId by, uint32_t frame) {
    if (!impl_->emu) return Result::Unsupported;
    if (const Result nested = impl_->refuse_inside_delivery("rewind_to_frame"); nested != Result::Ok)
        return nested;
    const Result refusal = impl_->rewind_refusal();
    if (refusal != Result::Ok) {
        // Refused, and said — as step_back() above (row CTL-10-09).
        if (refusal == Result::RefusedRzx) impl_->emu->rzx_blocks_rewind("rewind_to_frame");
        impl_->explain_rewind_refusal(by, "Rewind to frame " + std::to_string(frame),
                                      rewind_refusal_reason(*impl_->emu, frame));
        return refusal;
    }

    // A frame outside the ring is BENIGN (§4 `RefusedUnavailable`), not a
    // corruption: Emulator::rewind_to_frame() range-checks it and returns false
    // without attempting a restore, which is the same false a torn restore
    // returns — so the range is checked HERE, where the two can still be told
    // apart.
    const RewindBuffer* rb = impl_->emu->rewind_buffer();
    if (frame < rb->oldest_frame_num() || frame > rb->newest_frame_num()) {
        impl_->explain_rewind_refusal(by, "Rewind to frame " + std::to_string(frame),
                                      rewind_refusal_reason(*impl_->emu, frame));
        return Result::RefusedUnavailable;
    }

    const uint64_t gen = impl_->emu->state_error_generation();
    if (!impl_->emu->rewind_to_frame(frame)) {
        const Result r = rewind_failure(*impl_->emu, gen);
        if (r != Result::RefusedCorrupt)
            impl_->explain_rewind_refusal(by, "Rewind to frame " + std::to_string(frame),
                                          rewind_refusal_reason(*impl_->emu, frame));
        return r;
    }

    impl_->arm(PauseReason::Kind::Step, by);
    return Result::Ok;
}

// ---------------------------------------------------------------------------
// CTL-11 — the corruption gate
// ---------------------------------------------------------------------------

std::optional<CorruptionIncident> Debugger::resume_blocked_by_corruption() const {
    if (!impl_->emu) return std::nullopt;
    const bool corrupt = !impl_->emu->last_state_error().empty();
    const uint64_t gen = impl_->emu->state_error_generation();
    if (!impl_->guard.needs_confirmation(corrupt, gen)) return std::nullopt;
    CorruptionIncident inc;
    inc.subsystem  = impl_->emu->last_state_error();
    inc.generation = gen;
    return inc;
}

Result Debugger::acknowledge_corruption(uint64_t generation) {
    if (!impl_->emu) return Result::Unsupported;
    // Acking a generation that is not the live one is not an error — it is a
    // stale acknowledgment, and the guard's own rule (a later generation
    // re-blocks) already makes it harmless. Refused all the same, so a frontend
    // that acks the wrong incident finds out.
    if (generation != impl_->emu->state_error_generation())
        return Result::RefusedUnavailable;
    impl_->guard.record_ack(generation);
    return Result::Ok;
}

// ---------------------------------------------------------------------------
// CTL-12 / CTL-15 — reset and load
//
// `Soft` is `Emulator::soft_reset()` and lands here. `Hard` and `load()` need
// the loop owner's registered driver (SES-07) — the cold-boot reconstruct
// contract destroys and placement-news the `Emulator`, which only the layer
// ABOVE the backend can do — so without one they refuse with
// `RefusedUnavailable`, exactly as §4.1 specifies.
//
// GH #276 B3 — `Hard` and `load()` now live in `debugger_reconstruct.cpp`, with
// the re-application every route that lands a new machine shares. Only the
// `ResetKind` switch stays here, because its missing `default` is the gate that
// makes a fourth enumerator a compile error (see below).
// ---------------------------------------------------------------------------

Result Debugger::reset(ClientId by, ResetKind kind) {
    if (!impl_->emu) return Result::Unsupported;
    // A SWITCH WITH NO `default`, and that is the point rather than a style
    // choice. `ResetKind` has no trailing `Count` sentinel and nothing else in
    // the tree switches over it, so before this there was NOTHING that would
    // notice a fourth enumerator being appended — the three `static_assert`s in
    // `debug_types_check.cpp` pin the values 0/1/2 and say nothing about a
    // value 3. `src/debug/CMakeLists.txt` compiles this library with
    // `-Werror=switch` (the same mechanism issue #43 uses to couple
    // `cli::OptId` to its parser), so an appended kind is a COMPILE ERROR here.
    //
    // `ResetKind::Any` is a FILTER value (F8): it exists so one `on reset` rule
    // compiles to one subscription. "Reset the machine, either way" is not a
    // reset, so the verb refuses it rather than picking one.
    //
    // GH #276 B3 fix round 1 — BOTH kinds refuse from inside a delivery, before
    // the switch: a hard reset destroys the `Emulator` whose `run_frame()` is
    // executing the handler, and a soft one re-`init()`s it (§5; row
    // CTL-12-52/53).
    const Result nested = impl_->refuse_inside_delivery("reset");
    if (nested != Result::Ok) return nested;

    switch (kind) {
        case ResetKind::Any:  return Result::Unsupported;
        // GH #276 B3 — the cold-boot reconstruct contract, in
        // `debugger_reconstruct.cpp`. It still answers `RefusedUnavailable` with
        // no `LoopDriver::cold_boot` registered, which is §4.1 CTL-12 rule 6 and
        // the behaviour B1 hard-coded; now it is the absence of the driver that
        // produces it rather than the absence of the implementation.
        case ResetKind::Hard: return impl_->reset_hard(by);
        case ResetKind::Soft: break;
    }

    const Result gate = impl_->execute_gate();
    if (gate != Result::Ok) return gate;

    impl_->emu->soft_reset();
    impl_->log_mutate_range(by, "machine", "soft reset");
    impl_->note_mutation();   // as NR 0x02's soft reset through nextreg_write()
    // A soft reset does not pause a running machine and does not resume a paused
    // one; whatever the caller's state was, it survives. So the armed reason
    // stays as it was — this verb is not a stop.
    return Result::Ok;
}

// ---------------------------------------------------------------------------
// CTL-14 — the magic breakpoint
// ---------------------------------------------------------------------------

bool Debugger::magic_breakpoint() const {
    if (!impl_->emu) return false;
    // `Emulator::set_magic_breakpoint()` records the arm in `config_` alongside
    // installing the CPU hook (GH #239), so the config IS the state — there is no
    // second flag to read and none to add.
    return impl_->emu->config().magic_breakpoint;
}

Result Debugger::set_magic_breakpoint(bool enabled) {
    if (!impl_->emu) return Result::Unsupported;
    impl_->emu->set_magic_breakpoint(enabled);
    impl_->bump_revision();   // GH #428
    return Result::Ok;
}

// ---------------------------------------------------------------------------
// §4.1 — the armed gate
//
// `armed()` is §5's formula `attached || persistent_breakpoints` plus the two
// holds (a rewind's replay, a magic stop), and `DebugState::armed()` IS that
// formula over the flags that feed it (`clients_attached_ || persistent_ ||
// replay_armed_ || magic_hold_`, GH #278 WP4c). It is read rather than recomputed here
// precisely so there is one gate: the hot loop consults `DebugState::armed()` on
// every instruction, and a second copy of the formula in the backend could
// disagree with the one the machine actually obeys.
// ---------------------------------------------------------------------------

bool Debugger::armed() const { if (!impl_->emu) return false; return impl_->ds().armed(); }

Result Debugger::set_persistent_breakpoints(bool enabled) {
    if (!impl_->emu) return Result::Unsupported;
    impl_->ds().set_persistent_breakpoints(enabled);
    // GH #276 B3 — client intent, re-applied across a reconstruct
    // (`Impl::want_persistent`). Without it `init()` re-latches the CONFIG's
    // value and a client's `set_persistent_breakpoints(true)` silently ends at
    // the next hard reset.
    impl_->want_persistent = enabled;
    impl_->bump_revision();   // GH #428
    return Result::Ok;
}

bool Debugger::persistent_breakpoints() const {
    if (!impl_->emu) return false;
    return impl_->ds().persistent_breakpoints();
}

}  // namespace dbg
}  // namespace jnext
