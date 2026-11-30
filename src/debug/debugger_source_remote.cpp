// Source line stepping on a facade over a target (epic #486, R3.3). See the developer guide, 3.9.5.5.
//
// A remote machine cannot be single-stepped cheaply, so a step runs it in LEGS: one CMD_CONTINUE to
// the addresses where the step could end (the first two as the command's temporaries, any more as
// CMD 40 breakpoints), each judged at its stop with `source_step_reached()`, the very predicate the
// local step decides with. Depth (Over, Out) is the local `CallStack` itself, kept on this side as a
// SHADOW and fed every frame instruction the engine single-steps; a call made where no boundary can
// end the step runs OPAQUE (a breakpoint at its return point, a read watch on its return slot), and
// the pure `frame_fate()` says what a stop there meant.

#include "debug/debugger.h"
#include "debug/debugger_impl.h"
#include "debug/source_step_walk.h"
#include "debug/stack_order.h"
#include "debug/stack_proof.h"
#include "debug/step_successors.h"

#include <algorithm>
#include <map>
#include <optional>
#include <set>

namespace jnext {
namespace dbg {

namespace {

enum class Land : uint8_t { Landed, Applied, Lost, Refused };

bool is_prefix(uint8_t b) { return b == 0xCB || b == 0xED || b == 0xDD || b == 0xFD; }

}  // namespace

Result Debugger::Impl::remote_source_step(ClientId by, Debugger::SourceStep kind) {
    using SS = Debugger::SourceStep;
    if (kind != SS::Into && kind != SS::Over && kind != SS::Out) {
        self->log(by, LogLevel::Warn, "STEP REFUSED: Source Step Back and Reverse Continue replay the local machine's rewind");
        return Result::Unsupported;
    }
    recheck();
    if (!live_sources() || source_map.empty()) return Result::RefusedUnavailable;
    if (const Result g = remote_gate(Capability::InstructionStep); g != Result::Ok) return g;

    std::optional<SourceLocation> start;
    if (const SourceLocation* p = self->source_location()) start = *p;
    if (!start) return remote_step_into(by);   // no statement under the PC: one instruction, as locally

    const DisasmReadFn rd  = self->memory_reader();
    const DisasmReadFn opr = self->operand_reader();
    const auto peek16 = [this](uint16_t a) {
        uint8_t b[2] = {0, 0};
        self->peek(MemSpace::cpu(), a, 2, b);
        return static_cast<uint16_t>(b[0] | (b[1] << 8));
    };

    // A target with no watchpoints runs a CALL whose callee is proved to come back to the fall-through inside one leg (stack_proof.h).
    // The proofs are kept for the length of the step: the code under the PC does not change between its legs.
    std::map<uint16_t, std::optional<ProvedCall>> proof_cache;
    const auto prove = [&](uint16_t call_pc, ProvedCall& out) {
        auto it = proof_cache.find(call_pc);
        if (it == proof_cache.end()) {
            std::optional<ProvedCall> got;
            const uint8_t op = rd(call_pc);
            const bool rst = (op & 0xC7) == 0xC7;
            const uint16_t callee = rst ? static_cast<uint16_t>(op & 0x38)
                                        : static_cast<uint16_t>(rd(static_cast<uint16_t>(call_pc + 1)) | (rd(static_cast<uint16_t>(call_pc + 2)) << 8));
            if (op != 0xCF && target.can_break_at(callee)) {   // RST $08 is esxDOS: the existing rule steps over it
                const CallProof p = prove_call(call_pc, rd, [this](uint16_t a) { return target.can_break_at(a); });
                if (p.proved) {
                    ProvedCall pc;
                    pc.call_pc      = call_pc;
                    pc.fall_through = p.fall_through;
                    pc.sp_delta     = p.sp_delta;
                    pc.closure      = p.closure;
                    got             = std::move(pc);
                }
            }
            it = proof_cache.emplace(call_pc, std::move(got)).first;
        }
        if (!it->second) return false;
        out = *it->second;
        return true;
    };

    // The shadow of the local tracker: seeded from the target's rebuilt stack (Over, Out), fed every
    // frame instruction the engine single-steps. `consumed[i]`: frame i's return slot has been taken
    // (a POP or an EX), so the routine may store the address again anywhere.
    CallStack shadow;
    shadow.set_enabled(true);
    shadow.set_stack_reader([this](uint16_t a) {
        uint8_t b = 0;
        self->peek(MemSpace::cpu(), a, 1, &b);
        return b;
    });
    std::vector<bool> consumed;
    // The word each frame's CALL pushed (what a RET reads at the frame's slot), taken when the frame is
    // first seen: a routine may later put another value there (`EX (SP),HL`), so the slot cannot be re-read.
    std::vector<uint16_t> ret_word;
    size_t d0 = 0;   // the depth the step started at
    if (kind != SS::Into) {
        shadow.restore_frames(self->call_stack());
        d0 = shadow.frames().size();
        consumed.assign(d0, false);
        for (const CallFrame& f : shadow.frames()) ret_word.push_back(peek16(f.sp_at_call));
    }
    if (kind == SS::Out && d0 == 0) return remote_step_into(by);   // nowhere to step out to: one instruction

    const ClientId origin = pause_origin != CLIENT_NONE ? pause_origin : self->state().pause_reason.by;
    bool armed = false, applied = false, watch_ok = serves(Capability::Watchpoints);
    bool ran = false;          // a leg has been resumed: the verb has moved the machine
    std::string refusal;       // why the target refused a resume (an address it cannot break at)
    std::vector<uint16_t> obs_kept;   // the breakable successors of an instruction observe() had to refuse
    int  legs = 0;

    // What the step holds on the target: CMD 40 breakpoints beyond the two temporaries, and one read
    // watch (borrowed when a user watch has the very same tuple).
    std::map<uint16_t, uint32_t> held;
    struct Watch { bool on = false, borrowed = false; uint16_t lo = 0, hi = 0; uint32_t h = 0; Access acc = Access::Read; } wt;
    Access wacc = Access::Read;   // what the next leg's watch watches: a slot is read, a stored copy read and written

    const auto ensure_armed = [&]() {
        if (armed) return;
        armed = true;
        arm(PauseReason::Kind::Step, by);
        pause_origin = origin;
        remote_verb  = RemoteVerb::Source;
    };
    const auto cleanup = [&]() {
        for (const auto& h : held) target.remove_breakpoint(h.second);
        held.clear();
        if (wt.on && !wt.borrowed) target.remove_watchpoint(wt.h);
        wt = Watch{};
        src_watch_on = false;
        src_leg_stops.clear();
        src_landed = false;
    };
    // Bring the target's held objects to what the next leg wants: only the difference is sent.
    // False: the target refused one, and the caller falls back to a single step.
    const auto sync = [&](const std::vector<uint16_t>& stops, bool want_w, uint16_t wlo, uint16_t whi) {
        std::set<uint16_t> extra(stops.size() > 2 ? stops.begin() + 2 : stops.end(), stops.end());
        for (auto it = held.begin(); it != held.end();) {
            if (extra.count(it->first)) { ++it; continue; }
            target.remove_breakpoint(it->second);
            it = held.erase(it);
        }
        for (uint16_t a : extra) {
            if (held.count(a)) continue;
            const auto r = target.add_breakpoint(a, PAGE_ANY);
            if (!r) return false;
            held[a] = r.value;
        }
        if (wt.on && (!want_w || wt.lo != wlo || wt.hi != whi || wt.acc != wacc)) {
            if (!wt.borrowed) target.remove_watchpoint(wt.h);
            wt = Watch{};
        }
        if (want_w && !wt.on) {
            if (remote_wps.count(WpKey{wlo, whi, PAGE_ANY, static_cast<uint8_t>(wacc)})) {
                wt = Watch{true, true, wlo, whi, 0, wacc};
            } else {
                const auto r = target.add_watchpoint(wlo, whi, PAGE_ANY, wacc);
                if (!r) {
                    watch_ok = false;
                    return false;
                }
                wt = Watch{true, false, wlo, whi, r.value, wacc};
            }
        }
        src_watch_on = wt.on;
        src_watch_lo = wt.lo;
        src_watch_hi = wt.hi;
        src_watch_write = wt.on && wacc == Access::ReadWrite;
        return true;
    };

    bool timed_out_stop = false;
    // Wait for the leg's stop. A stop that does not come within the target's response timeout (a
    // statement that never ends, `DI : HALT`) is ended with a pause, which is then the step's landing.
    const auto wait = [&]() {
        bool timed_out = false;
        for (;;) {
            if (!serves(Capability::Run)) return Land::Lost;
            src_landed = false;
            if (target.wait_stop()) {
                service_target_stops();
                if (src_landed) return Land::Landed;
                if (remote_verb != RemoteVerb::Source) return Land::Applied;   // a stop of the user's, or the pause
                continue;                                                      // a stop nobody claimed was resumed
            }
            if (!serves(Capability::Run) || timed_out) return Land::Lost;
            timed_out = timed_out_stop = true;
            self->log(by, LogLevel::Warn, "Source step stopped: no stop within the target's response timeout");
            if (target.pause() != Result::Ok) return Land::Lost;
        }
    };
    // One leg: `stops` ascending (the first two are the CONTINUE's temporaries), an optional watch.
    const auto run_leg = [&](const std::vector<uint16_t>& stops, bool want_w, uint16_t wlo, uint16_t whi,
                             bool* sync_failed) {
        ensure_armed();
        *sync_failed = !sync(stops, want_w, wlo, whi) || (want_w && !wt.on);
        if (*sync_failed) return Land::Landed;
        src_leg_stops = stops;
        remote_temps  = Temporaries{};
        remote_temps.count = static_cast<uint8_t>(std::min<size_t>(2, stops.size()));
        for (uint8_t i = 0; i < remote_temps.count; ++i) remote_temps.addr[i] = stops[i];
        const Result rr = target.resume(remote_temps);
        if (rr == Result::RefusedUnavailable) {
            // Not a lost link: the target cannot stop where the leg asked (ROM, pages a stub reserves).
            refusal = "the target refused to resume: it cannot stop at an address the step needs (ROM or reserved memory)";
            return Land::Refused;
        }
        if (rr != Result::Ok) return Land::Lost;
        ran = true;
        ++remote_resume_gen;
        return wait();
    };

    const auto finish = [&](Result res) {
        cleanup();
        shadow.clear();
        if (!applied && armed) apply_stop(false);
        remote_verb  = RemoteVerb::None;
        remote_temps = Temporaries{};
        if (armed && event_stop_latched && event_stop_gen == remote_resume_gen) armed_reason = PauseReason::Kind::None;
        return res;
    };
    const auto lost = [&]() {
        cleanup();
        shadow.clear();
        remote_verb  = RemoteVerb::None;
        remote_temps = Temporaries{};
        return Result::Unsupported;
    };
    const auto note_halt = [&]() {
        if (timed_out_stop && rd(target.registers().PC) == 0x76)
            self->log(by, LogLevel::Warn,
                      "Source step stopped at a HALT (this target does not report whether interrupts are enabled)");
    };

    // May the step end at this depth? (`source_step_reached()` judges the rest.)
    const auto can_end = [&](size_t d) { return kind == SS::Out ? d < d0 : kind == SS::Into ? d == 0 : d <= d0; };
    const auto reached_now = [&](uint16_t pc) {
        const size_t d = shadow.frames().size();
        return can_end(d) && source_step_reached(kind, *start, self->source_location(pc), d, d0);
    };

    // The user's subscriptions at a landing, before the next instruction runs, as a local run gives
    // them. True: one stopped the step (its reason stands).
    const auto deliver = [&](const TargetStop& ts, const Z80Registers& r) {
        const uint16_t page = ts.page == PAGE_ANY ? 0xFF : ts.page;
        Event ev;
        bool  stop = false;
        events.clear_hits();
        if (ts.why == TargetStop::Why::Temporary || ts.why == TargetStop::Why::Breakpoint) {
            ev.kind      = EventKind::Execute;
            ev.pc        = r.PC;
            ev.phys_page = page;
            if (page <= 223) ev.space = MemSpace::page(static_cast<uint8_t>(page));
        } else if (ts.why == TargetStop::Why::WatchRead || ts.why == TargetStop::Why::WatchWrite) {
            ev.kind      = EventKind::Mem;
            ev.addr      = ts.addr;
            ev.access    = ts.why == TargetStop::Why::WatchWrite ? Access::Write : Access::Read;
            ev.phys_page = page;
            ev.pc        = r.PC;
        } else {
            return false;
        }
        deliver_to_subscribers(ev, stop, CLIENT_NONE);
        if (stop) {
            apply_stop(true);
            applied = true;
        }
        return stop;
    };

    // The shadow after ONE instruction the engine ran (`r0` before, `r1` after).
    const auto feed = [&](const Z80Registers& r0, uint8_t b0, uint8_t b1, const Z80Registers& r1) {
        const bool prefixed = is_prefix(b0);
        shadow.on_instruction_pre(r0.PC, r0.SP, b0, prefixed ? b1 : static_cast<uint8_t>(r1.PC & 0xFF),
                                  prefixed ? uint8_t(0) : static_cast<uint8_t>(r1.PC >> 8));
        // esxDOS `RST $08` is stepped to pc+2 only (see observe()), so SP is unchanged and no frame opens.
        shadow.on_instruction_post(r1.SP, r1.PC);
        const size_t before = consumed.size();
        consumed.resize(shadow.frames().size(), false);
        ret_word.resize(shadow.frames().size(), 0);
        for (size_t i = before; i < shadow.frames().size(); ++i) ret_word[i] = peek16(shadow.frames()[i].sp_at_call);
    };

    // The stop of a refusal: before the first leg nothing ran (the verb is refused); later the step
    // ends where it is, with the reason logged.
    const auto refuse = [&](const std::string& why_in) {
        const std::string why = why_in.empty() ? refusal : why_in;
        if (!ran) {
            // Nothing moved: the verb is refused, whatever it armed on the way.
            cleanup();
            shadow.clear();
            remote_verb  = RemoteVerb::None;
            remote_temps = Temporaries{};
            self->log(by, LogLevel::Warn, "STEP REFUSED: Source step refused: " + why);
            return Result::RefusedUnavailable;
        }
        self->log(by, LogLevel::Warn, "Source step stopped: " + why);
        return finish(Result::Ok);
    };

    // The stops between the legs need no stack window primed (the target's `set_lean_stops`); the step's end is read on demand.
    struct LeanStops {
        Target& t;
        explicit LeanStops(Target& x) : t(x) { t.set_lean_stops(true); }
        ~LeanStops() { t.set_lean_stops(false); }
    } lean_stops(target);

    for (;;) {
        if (++legs > REMOTE_SOURCE_STEP_LEG_LIMIT) {
            self->log(by, LogLevel::Warn,
                      "Source step stopped after " + std::to_string(REMOTE_SOURCE_STEP_LEG_LIMIT) +
                          " target round trips without reaching a source boundary");
            return finish(Result::Ok);
        }
        if (!serves(Capability::Run)) return lost();

        const Z80Registers r = target.registers();
        const size_t d = shadow.frames().size();
        const bool tracked_level = can_end(d);
        const bool have_frame = d > 0;
        const bool newest_consumed = have_frame && consumed.back();
        const bool use_watch = watch_ok && serves(Capability::Watchpoints);
        // A target that patches the program cannot stop in ROM or in reserved pages: there a CALL or RST is never
        // followed (the walk would explore and place stops where nothing can stop) but single-stepped, and the call
        // runs as one Over.
        bool limited = false;
        for (unsigned sl = 0; sl < 8 && !limited; ++sl) limited = !target.can_break_at(static_cast<uint16_t>(sl << 13));
        uint16_t slot = 0, w0 = 0;
        if (have_frame) {
            slot = shadow.frames().back().sp_at_call;
            w0   = ret_word.back();
        }
        // A frame whose return slot was consumed may have stored its address again (a `__z88dk_callee` prologue:
        // POP HL; POP DE; PUSH HL). While that copy is live, the frame is watched there instead.
        bool copy_mode = false;
        uint16_t wslot = slot;
        if (have_frame && newest_consumed) {
            const CallFrame& cf = shadow.frames().back();
            if (cf.type == CallType::CALL && cf.ret_stored && cf.ret_stored_at >= stack_pos(r.SP) &&
                peek16(cf.ret_stored_at) == static_cast<uint16_t>(cf.caller_pc + 3)) {
                copy_mode = true;
                wslot     = cf.ret_stored_at;
            }
        }
        wacc = copy_mode ? Access::ReadWrite : Access::Read;
        const bool slot_watchable = have_frame && wslot <= 0xFFFE && use_watch;

        std::array<MemSpace, 8> spaces;
        spaces.fill(MemSpace::cpu());
        if (serves(Capability::MmuSlots)) {
            const auto sl = target.mmu_slots();
            for (size_t i = 0; i < 8; ++i) spaces[i] = sl[i].space;
        }

        // Into keeps a frame only for a CALL the walk gave up on (`opaque_calls`); any other CALL it single-steps
        // (an overflowing walk, a refused breakpoint) lands in a callee that local Into stops in, depth-free.
        bool into_opaque = false;
        // The instruction the engine single-steps when it must see it (a frame instruction, an
        // overflowing walk, a refused breakpoint): its successors, plus the esxDOS return.
        const auto observe = [&](bool* refused, std::string* why) {
            Temporaries t;
            std::string w;
            if (!remote_successors(StepKind::Into, t, w)) {
                *refused = true;
                *why = w;
                return Land::Refused;
            }
            // esxDOS: the call returns past its function byte, and the target's handler is not ours to step.
            if (rd(r.PC) == 0xCF) {
                t.addr[0] = static_cast<uint16_t>(r.PC + 2);
                t.count   = 1;
            }
            const auto breakable = [&](const Temporaries& x) {
                for (uint8_t i = 0; i < x.count; ++i)
                    if (!target.can_break_at(x.addr[i])) return false;
                return true;
            };
            if (!breakable(t)) {
                // The callee cannot be stopped in: step over it (the return point), as one opaque call, no frame.
                Temporaries t2;
                std::string w2;
                if (remote_successors(StepKind::Over, t2, w2)) t = t2;
                if (rd(r.PC) == 0xCF) {
                    t.addr[0] = static_cast<uint16_t>(r.PC + 2);
                    t.count   = 1;
                }
                if (!breakable(t)) {
                    obs_kept.clear();
                    for (uint8_t i = 0; i < t.count; ++i)
                        if (target.can_break_at(t.addr[i])) obs_kept.push_back(t.addr[i]);
                    *refused = true;
                    *why = "the target cannot stop at where the instruction goes (ROM or memory a stub reserves)";
                    return Land::Refused;
                }
            }
            std::vector<uint16_t> stops(t.addr.begin(), t.addr.begin() + t.count);
            std::sort(stops.begin(), stops.end());
            const uint8_t b0 = rd(r.PC), b1 = rd(static_cast<uint16_t>(r.PC + 1));
            // The watch of the leg that would have run stays (no round trip), only if wanted.
            bool failed = false;
            const bool ww = slot_watchable && watch_ok && !newest_consumed;
            const Land l = run_leg(stops, ww, wslot, static_cast<uint16_t>(wslot + 1), &failed);
            if (failed) {
                // The target refused even this: single step the plain way.
                if (!sync(stops, false, 0, 0)) return Land::Lost;
                bool dummy = false;
                const Land l2 = run_leg(stops, false, 0, 0, &dummy);
                if (l2 != Land::Landed) return l2;
            } else if (l != Land::Landed) {
                return l;
            }
            feed(r, b0, b1, target.registers());
            if (kind == SS::Into && d == 0 && !into_opaque && !shadow.frames().empty()) {
                shadow.clear();
                consumed.clear();
                ret_word.clear();
            }
            return Land::Landed;
        };

        // Where the machine can be sent when its next stops cannot be armed (a tail jump into ROM): the return point of
        // the open call, which the callee's RET reaches, as the local step does.
        const auto dead_end = [&](uint16_t* to) {
            if (have_frame && target.can_break_at(w0)) { *to = w0; return true; }
            if (kind != SS::Into || have_frame) return false;
            // Into keeps no frame for a call it single-stepped: the rebuilt stack says where a RET at this level returns.
            const std::vector<CallFrame>& cs = self->call_stack();
            if (cs.empty()) return false;
            const uint16_t ret = peek16(cs.back().sp_at_call);
            if (ret == r.PC || !target.can_break_at(ret)) return false;
            *to = ret;
            return true;
        };
        Land landed = Land::Landed;
        bool opaque = false;
        bool was_observe = false;

        // No watch: a frame whose rest is PROVED to leave by its return address (stack_proof.h) is run to that address in one leg.
        // The address a RET at the frame's slot goes to is the word there NOW (a trampoline may have swapped it since the CALL: sdcc's banked_call).
        bool frame_proved = false;
        uint16_t exit_to = 0;
        if (!use_watch && !tracked_level && have_frame && !newest_consumed && stack_pos(r.SP) <= stack_pos(slot) && slot <= 0xFFFE) {
            exit_to = peek16(slot);
            frame_proved = target.can_break_at(exit_to);
            if (frame_proved) {
                const int ra_off = static_cast<int>(stack_pos(slot) - stack_pos(r.SP));
                frame_proved = prove_frame_exit(r.PC, ra_off, rd, [this](uint16_t a) { return target.can_break_at(a); }).proved;
            }
        }
        if (frame_proved) {
            opaque = true;
            bool failed = false;
            landed = run_leg({exit_to}, false, 0, 0, &failed);
            if (landed == Land::Refused) return refuse(std::string());
            if (failed) {
                opaque = false;
                was_observe = true;
                bool refused = false;
                std::string why;
                landed = observe(&refused, &why);
                if (landed == Land::Refused) return refuse(why);
            }
        } else if (!tracked_level && have_frame && (!newest_consumed || copy_mode) && slot_watchable) {
            // A call made where no boundary can end the step: it runs free between its return point
            // and a read of its return slot.
            opaque = true;
            bool failed = false;
            landed = run_leg({w0}, true, wslot, static_cast<uint16_t>(wslot + 1), &failed);
            if (landed == Land::Refused) return refuse(std::string());
            if (failed) {
                opaque = false;
                was_observe = true;
                bool refused = false;
                std::string why;
                landed = observe(&refused, &why);
                if (landed == Land::Refused) return refuse(why);
            }
        } else {
            // A walk from the PC to every address the statement can end at, and every instruction the
            // engine must see on the way.
            const bool boundary_ok = tracked_level;
            // A frame whose consumption cannot be watched (no watch, or a slot at $FFFF) is exact only
            // if every PUSH and EX (SP) is seen too.
            const WalkObserve mode = (kind == SS::Into && d == 0 && !limited) ? WalkObserve::Indirect
                                     : (have_frame && (newest_consumed || !slot_watchable))
                                         ? WalkObserve::FramesAndStores
                                         : WalkObserve::Frames;
            const SourceMap* map = live_sources();
            const auto site = [&](uint16_t a) {
                if (!boundary_ok || !map) return WalkSite::Explore;
                const SourceLocation* l = map->lookup(spaces[a >> 13], a);
                if (!l) return WalkSite::Explore;
                if (kind == SS::Out) return WalkSite::Boundary;
                return SourceMap::same_position(*start, *l) ? WalkSite::Explore : WalkSite::Boundary;
            };
            // No watchpoints: the walk may run through callees that are proved to return and through PUSHes below the frame's slot.
            StackModel sm;
            const StackModel* model = nullptr;
            if (!use_watch && mode != WalkObserve::Indirect) {
                sm.sp        = r.SP;
                sm.have_slot = have_frame && !newest_consumed;
                sm.slot      = slot;
                sm.into      = kind == SS::Into;
                sm.proved    = prove;
                model        = &sm;
            }
            const StepWalk w = walk_statement(
                r, rd, opr, [this](uint8_t reg) { return target.nextreg_read(reg); }, site, mode, WalkLimits{}, model);
            if (w.status == StepWalk::Status::Unknowable) return refuse(w.why);
            bool unbreakable_stop = false;
            for (uint16_t a : w.stops) unbreakable_stop = unbreakable_stop || !target.can_break_at(a);
            uint16_t dead_to = 0;
            if (unbreakable_stop && dead_end(&dead_to)) {
                // A walk that reaches memory nothing can stop in: run to the open call's return point instead.
                opaque = have_frame;
                bool failed = false;
                // The walk's own (breakable) stops stay armed; the unbreakable ones are replaced by the return point.
                std::vector<uint16_t> st;
                for (uint16_t a : w.stops)
                    if (target.can_break_at(a)) st.push_back(a);
                st.push_back(dead_to);
                std::sort(st.begin(), st.end());
                st.erase(std::unique(st.begin(), st.end()), st.end());
                landed = run_leg(st, false, 0, 0, &failed);
                if (landed == Land::Refused) return refuse(std::string());
            } else if (w.status == StepWalk::Status::ObserveAtPc || w.status == StepWalk::Status::Overflow || unbreakable_stop) {
                into_opaque = w.status == StepWalk::Status::ObserveAtPc && !w.opaque_calls.empty() &&
                              w.opaque_calls.front() == r.PC;
                was_observe = true;
                bool refused = false;
                std::string why;
                landed = observe(&refused, &why);
                if (landed == Land::Refused) {
                    if (dead_end(&dead_to)) {
                        was_observe = false;
                        opaque = have_frame;
                        bool failed = false;
                        // The successors that can be stopped at stay armed beside the return point.
                        std::vector<uint16_t> st = obs_kept;
                        st.push_back(dead_to);
                        std::sort(st.begin(), st.end());
                        st.erase(std::unique(st.begin(), st.end()), st.end());
                        landed = run_leg(st, false, 0, 0, &failed);
                        if (landed == Land::Refused) return refuse(std::string());
                    } else {
                        return refuse(why);
                    }
                }
            } else {
                bool failed = false;
                const bool ww = slot_watchable && !newest_consumed;
                landed = run_leg(w.stops, ww, wslot, static_cast<uint16_t>(wslot + 1), &failed);
                if (landed == Land::Refused) return refuse(std::string());
                // A stop inside a callee the leg runs through (a user breakpoint there) is the user's to judge, as locally; when it
                // does not end the step, the leg goes on to the stops it had.
                while (!failed && landed == Land::Landed && !w.proved_calls.empty()) {
                    const Z80Registers rc = target.registers();
                    if (std::binary_search(w.stops.begin(), w.stops.end(), rc.PC)) break;
                    bool inside = false;
                    for (const ProvedCall& pc : w.proved_calls)
                        inside = inside || std::binary_search(pc.closure.begin(), pc.closure.end(), rc.PC);
                    if (!inside) break;
                    if (deliver(src_stop, rc)) return finish(Result::Ok);
                    landed = run_leg(w.stops, ww, wslot, static_cast<uint16_t>(wslot + 1), &failed);
                    if (landed == Land::Refused) return refuse(std::string());
                }
                if (failed) {
                    // A refused breakpoint or watch: the exact one-instruction fallback.
                    was_observe = true;
                    bool refused = false;
                    std::string why;
                    landed = observe(&refused, &why);
                    if (landed == Land::Refused) return refuse(why);
                }
            }
        }

        if (landed == Land::Lost) return lost();
        if (landed == Land::Applied) {
            note_halt();
            return finish(Result::Ok);
        }

        // ── A leg landed: what did it do to the frames, and is the step over? ──
        const TargetStop ts = src_stop;
        const Z80Registers r1 = target.registers();
        if (!was_observe && have_frame && (opaque || (slot_watchable && wt.on))) {
            const uint16_t word = peek16(wslot);
            const FrameFate fate = frame_fate(r1.PC, r1.SP, wslot, w0, word);
            if (opaque && fate == FrameFate::Ended) {
                std::vector<CallFrame> f = shadow.frames();
                f.pop_back();
                shadow.restore_frames(f);
                consumed.resize(f.size(), false);
                ret_word.resize(f.size(), 0);
            } else if (fate == FrameFate::Consumed && !consumed.empty()) {
                consumed.back() = true;
            }
        }
        if (timed_out_stop) {
            note_halt();
            return finish(Result::Ok);
        }
        // A watch stop belongs to the instruction that just ran, so a user watch it matches ends the step before the
        // boundary is judged (the local step checks its event latch first); an Execute delivery is the NEXT
        // instruction's gate, which comes after the boundary.
        const bool watch_landing = ts.why == TargetStop::Why::WatchRead || ts.why == TargetStop::Why::WatchWrite;
        if (watch_landing && deliver(ts, r1)) return finish(Result::Ok);
        if (reached_now(r1.PC)) return finish(Result::Ok);
        if (!watch_landing && deliver(ts, r1)) return finish(Result::Ok);
        // A handler may have moved the PC: the new address may already be the boundary.
        if (target.registers().PC != r1.PC && reached_now(target.registers().PC)) return finish(Result::Ok);
    }
}

Result Debugger::Impl::remote_run_to_source_line(ClientId by, const std::string& file_line) {
    if (const Result g = remote_gate(Capability::RunToCursor); g != Result::Ok) return g;
    if (client_gone(by)) return Result::RefusedUnavailable;
    const SourceResolution r = self->source_map().resolve(file_line);
    if (r.starts.empty()) return Result::RefusedUnavailable;

    Subscription like;
    like.kind      = EventKind::Execute;
    like.transient = true;
    like.action    = Action::Stop;
    const Expected<GroupId> g = self->subscribe_source_line(by, file_line, like);
    if (!g) return g.status;   // refused whole: nothing is left on the target
    const Result res = target.resume(Temporaries{});
    if (res != Result::Ok) {
        self->unsubscribe_group(by, g.value);
        return res;
    }
    ++remote_resume_gen;
    arm_target(PauseReason::Kind::RunTo, by, r.starts.front().address, EVENT_NONE);
    for (const SourceAddress& s : r.starts) armed_targets.push_back(s.address);
    return Result::Ok;
}

}  // namespace dbg
}  // namespace jnext
