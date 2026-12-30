// ---------------------------------------------------------------------------
// jnext::dbg::Debugger — §4.3 CAP-EVT and INS-17.
//
// Work package B2 of epic #276. The eleven verbs the (since deleted) pending
// file `debugger_pending.cpp` used to refuse, plus the two things the hot loop
// calls into: the PRE-INSTRUCTION `Execute` gate and the BOUNDARY DRAIN.
//
// ── THE PIPELINE, END TO END ────────────────────────────────────────────────
//
//   site  →  cheap filter  →  LATCH into the ring        (inside an instruction)
//   ────────────────────────────────────────────────────────────────────────
//   boundary  →  drain  →  build `Event`  →  per-subscription filter
//             →  `Condition`  →  `Handler`  →  verdict  →  `Stop` / `Log`
//                                                        (machine stopped)
//
// Nothing between the two halves runs user code, and nothing in the second half
// runs inside an instruction. The whole of the second half — every condition and
// every handler — executes under ONE `DebugState::InspectionScope`, which drops
// `guest_access()`: that is what makes a handler's own reads and its own
// mutations invisible to the event machinery (§4.2a), and it is not optional —
// a `poke()` from a handler would otherwise latch a watch on itself, because a
// delivery happens INSIDE `run_frame()`'s `GuestExecutionScope`.
//
// ── WHAT IS DELIBERATELY NOT HERE ───────────────────────────────────────────
//
// The `Paused` PUSH. §4.3's `Paused{matched[]}` is a listener notification, and
// listeners are B3's. The drain BUILDS the `matched[]` list and the
// `pause_reason` and leaves both in `Impl` for B3 to send; inventing a delivery
// channel here would be a second one to retire.
// ---------------------------------------------------------------------------

#include <algorithm>
#include <cstring>
#include <set>

#include "core/log.h"
#include "debug/debugger_impl.h"
#include "debug/event_table.h"

namespace jnext {
namespace dbg {

namespace {

// The page a remote Execute entry is held under: a page-qualified space (a source-line
// breakpoint names the page its location was compiled into) is DZRP's `bank+1` of that
// page; any other entry is held under its own legacy `page`.
uint16_t remote_exec_page(const EventFilter& f) {
    return f.space.kind == MemSpace::Kind::Page ? f.space.index : f.page;
}

}  // namespace

// ---------------------------------------------------------------------------
// Gate publication — the one function every table change ends with
// ---------------------------------------------------------------------------

void Debugger::Impl::gates_changed() {
    if (!emu) {         // the hot-path gates are the local machine's: a target gets the mirror
        reconcile_remote();
        return;
    }
    // The MMU slot masks, the port flag, and the `Execute` / `Cycle` arms.
    ds().refresh_event_gates();

    // The two per-ENGINE flags §4.3 specifies, which are NOT derived from the
    // table pointer at the site: `Copper::execute` runs once per master cycle
    // and `Dma::execute_burst` once per byte, so three dependent loads per
    // iteration is exactly what a plain bool member exists to avoid.
    //
    // ONE TERM PER SUB-KIND. B2 armed the whole Copper engine from
    // `has_kind(Copper) || has_kind(NextRegWrite)`, so a `Halt`-only subscriber
    // paid ~16 `Move` ring entries per slot and `has_copper_sub_kind()` — written
    // for exactly this — had zero callers. The `Move` term keeps the
    // `NextRegWrite` half because one MOVE latch fans out to both kinds.
    emu->copper().set_events_armed(
        /*move=*/events.has_copper_sub_kind(CopperEventKind::Move) ||
                 events.has_kind(EventKind::NextRegWrite),
        /*wait=*/events.has_copper_sub_kind(CopperEventKind::Wait),
        /*halt=*/events.has_copper_sub_kind(CopperEventKind::Halt));
    emu->dma().set_events_armed(
        /*start=*/events.has_dma_sub_kind(DmaEventKind::Start),
        /*per_byte=*/events.has_dma_sub_kind(DmaEventKind::Byte),
        /*end=*/events.has_dma_sub_kind(DmaEventKind::End));

    // GH #532 -- the audio tap serves two consumers; this is where the second one's
    // demand (a live AudioWrite subscription) joins the log's.
    publish_audio_tap();
}

// ---------------------------------------------------------------------------
// §4.3 — subscribe / unsubscribe / enable
// ---------------------------------------------------------------------------

Expected<EventId> Debugger::subscribe(ClientId by, const Subscription& sub) {
    // A facade over a target serves `Execute` and `Mem` (TGT-05) and nothing else:
    // MachineEvents is local-only (plan section 11).
    if (!impl_->emu) {
        if (sub.kind == EventKind::Execute) {
            if (!impl_->serves(Capability::ExecuteBreakpoints))
                return make_refused<EventId>(Result::Unsupported);
        } else if (sub.kind == EventKind::Mem) {
            if (!impl_->serves(Capability::Watchpoints))
                return make_refused<EventId>(Result::Unsupported);
        } else {
            return make_refused<EventId>(Result::Unsupported);
        }
    }
    // GH #276 B5 — a client that has DETACHED cannot own a subscription: its
    // `erase_client()` already ran, so one made now would stay armed for ever
    // with an owner no detach will ever sweep again — the "per-client state left
    // behind" class, re-created after the fact. An id never issued (a test, a
    // loop owner's CLIENT_NONE) is not "gone" and is accepted as before.
    if (impl_->client_gone(by)) return make_refused<EventId>(Result::RefusedUnavailable);

    // A kind out of range would index `live_kinds_` past its width and match
    // nothing for ever; refused rather than stored.
    if (static_cast<size_t>(sub.kind) >= EVENT_KIND_COUNT)
        return make_refused<EventId>(Result::RefusedUnavailable);

    // `Mem` / `Port` with `Access::None` can never match: `has_read` and
    // `has_write` are both false, so the subscription would be a silent no-op
    // that nonetheless reports `live` in `subscriptions()`.
    if ((sub.kind == EventKind::Mem || sub.kind == EventKind::Port) &&
        sub.access == Access::None)
        return make_refused<EventId>(Result::RefusedUnavailable);

    // `space` qualifies an opcode fetch; on any other kind it can never match
    // while the subscription reports `live`.
    if (sub.kind != EventKind::Execute && sub.filter.space != MemSpace::cpu())
        return make_refused<EventId>(Result::RefusedUnavailable);

    // `EventSource::Debugger` is documented in `events.h` as a source that NEVER
    // appears in a delivered `Event` — a debugger write fires no event at all
    // (§4.2a) — so a filter naming it can never match while reporting `live`.
    if (sub.filter.source == EventSource::Debugger)
        return make_refused<EventId>(Result::RefusedUnavailable);

    // A `Port` subscription left with the DEFAULT filter matches only port
    // 0x0000. Every other kind's default matches everything (`lo=0`,
    // `hi=0xFFFF`, `FRAME_EVERY`, an empty reg set), so `port_mask = 0xFFFF` with
    // `port_value = 0` is the one default that is a trap rather than a
    // wildcard — and no row in the suite exercised it, because all six Port rows
    // set the mask. Refused rather than silently matching one unused port; the
    // frozen default stays as it is.
    if (sub.kind == EventKind::Port &&
        sub.filter.port_mask == 0xFFFF && sub.filter.port_value == 0x0000)
        return make_refused<EventId>(Result::RefusedUnavailable);

    // GH #532 -- an `AudioWrite` filter that can never match while reporting `live`.
    if (sub.kind == EventKind::AudioWrite) {
        const EventFilter& f = sub.filter;
        if ((f.audio_targets & 0x1F) == 0 ||
            (f.chip >= 4 && f.chip != 0xFF) ||
            (f.value_match & ~f.value_mask) ||
            (f.audio_flags_all & f.audio_flags_none) ||
            // A dropped DAC or mirror write reached no channel and carries chip 0xFF, so a channel
            // number with `Dropped` required and no AY target can never match.
            ((f.audio_flags_all & AudioFlag::Dropped) && f.chip != 0xFF &&
             !(f.audio_targets & (audio_target_bit(AudioTarget::AyRegister) |
                                  audio_target_bit(AudioTarget::AyChipSelect)))) ||
            // only an AY register or a NextREG mirror write carries a register
            (!f.regs.empty() &&
             !(f.audio_targets & (audio_target_bit(AudioTarget::AyRegister) |
                                  audio_target_bit(AudioTarget::DacMirror)))))
            return make_refused<EventId>(Result::RefusedUnavailable);
    }

    // WHY `RefusedUnavailable` FOR ALL OF THESE, and it is a compromise: `result.h` is
    // frozen by B0 and its eleven values have NO argument-validation member.
    // `Unsupported` is the wrong one — §4 defines it as "the backend does not
    // implement this", which a client uses to disable a whole capability, and a
    // malformed subscription must not read as "this build has no events".
    // `RefusedUnavailable` is the benign "what you asked for is not there",
    // which is true of a subscription that cannot exist. Recorded as a finding
    // against `result.h` rather than worked around silently.

    // §4.3 — `Cycle` is "one-shot BY NATURE", and nothing enforced it: the filter
    // is `master_cycle >= N`, so once the target passes it matches at EVERY
    // boundary for the rest of the session, `cycle_armed_` keeps
    // `events_pending()` permanently true (a drain call per instruction), and
    // `action = Stop` makes the machine unadvanceable — it re-pauses on every
    // resume. Forced here rather than "retired at delivery" so the model a client
    // lists is the model that runs: `subscriptions()` reports `once`.
    Subscription fixed = sub;
    if (fixed.kind == EventKind::Cycle) fixed.once = true;

    // What a target can hold (TGT-05). DZRP's `bank+1` names ONE RAM page or none, a
    // breakpoint is one address, and a watchpoint is one range: anything else is
    // refused here, never narrowed or widened (a bank of 224 or more would arrive as
    // "any page" at the remote).
    if (!impl_->emu) {
        const EventFilter& f = fixed.filter;
        const bool page_ok = f.page == PAGE_ANY || f.page <= 223;
        if (!page_ok) return make_refused<EventId>(Result::RefusedUnavailable);
        if (fixed.kind == EventKind::Execute) {
            // `cpu()` = no space qualifier; a Page space names the RAM page the breakpoint
            // lives in (the MMU identity, which is all a target shows); every other space
            // (ROM, DivMMC RAM) is one DZRP cannot name.
            const bool page_space = f.space.kind == MemSpace::Kind::Page && f.space.index <= 223 &&
                                    (f.page == PAGE_ANY || f.page == f.space.index);
            if (f.lo != f.hi || (f.space != MemSpace::cpu() && !page_space))
                return make_refused<EventId>(Result::RefusedUnavailable);
        } else if (!f.pages.empty() || f.lo > f.hi) {
            return make_refused<EventId>(Result::RefusedUnavailable);
        }
    }

    const EventId id = impl_->events.add(by, fixed);
    impl_->remote_last_fail = Result::Ok;
    impl_->gates_changed();
    if (!impl_->emu) {
        // The table never holds an entry the target refused at subscribe time.
        const EventTable::Entry* e = impl_->events.find(id);
        bool armed = true;
        if (e && e->live) {
            const EventFilter& f = e->filter;
            if (e->kind == EventKind::Execute)
                armed = impl_->remote_bps.count({f.lo, remote_exec_page(f)}) != 0;
            else
                armed = impl_->remote_wps.count(
                            {f.lo, f.hi, f.page, static_cast<uint8_t>(e->access)}) != 0;
        }
        if (!armed) {
            const Result why = impl_->remote_last_fail == Result::Ok
                                   ? Result::RefusedUnavailable : impl_->remote_last_fail;
            impl_->events.erase(id);
            impl_->gates_changed();
            return make_refused<EventId>(why);
        }
    }
    impl_->bump_revision();   // GH #428
    return make_ok<EventId>(id);
}

Expected<GroupId> Debugger::subscribe_source_line(ClientId by, const std::string& file_line,
                                                  const Subscription& like) {
    if (!impl_->emu && !impl_->serves(Capability::ExecuteBreakpoints))
        return make_refused<GroupId>(Result::Unsupported);
    if (impl_->client_gone(by)) return make_refused<GroupId>(Result::RefusedUnavailable);
    if (like.kind != EventKind::Execute) return make_refused<GroupId>(Result::RefusedUnavailable);
    const SourceResolution r = source_map().resolve(file_line);
    if (r.starts.empty()) return make_refused<GroupId>(Result::RefusedUnavailable);

    const GroupId group = impl_->next_group_id++;
    for (const SourceAddress& s : r.starts) {
        Subscription m = like;
        m.filter.lo = m.filter.hi = s.address;
        m.filter.page  = PAGE_ANY;
        m.filter.space = s.space;
        impl_->events.add(by, m, group);
    }
    impl_->remote_last_fail = Result::Ok;
    impl_->gates_changed();
    if (!impl_->emu) {
        // No member the target holds (a space DZRP cannot name, a refusal): the group is
        // refused whole and leaves nothing behind, as `subscribe()` does.
        bool armed = false;
        for (const auto& e : impl_->events.entries())
            if (!e.removed && e.group == group && e.live &&
                impl_->remote_bps.count({e.filter.lo, remote_exec_page(e.filter)}) != 0)
                armed = true;
        if (!armed) {
            const Result why = impl_->remote_last_fail == Result::Ok
                                   ? Result::RefusedUnavailable : impl_->remote_last_fail;
            std::vector<EventId> ids;
            for (const auto& e : impl_->events.entries())
                if (!e.removed && e.group == group) ids.push_back(e.id);
            for (EventId id : ids) impl_->events.erase(id);
            impl_->gates_changed();
            return make_refused<GroupId>(why);
        }
    }
    impl_->bump_revision();   // GH #428
    return make_ok<GroupId>(group);
}

Result Debugger::unsubscribe_group(ClientId by, GroupId group) {
    if (group == GROUP_NONE) return Result::RefusedUnavailable;
    std::vector<EventId> ids;
    for (const auto& e : impl_->events.entries())
        if (!e.removed && e.group == group) {
            // Same refusal as `unsubscribe`: another client's group is not shown to exist.
            if (e.owner != by) return Result::RefusedUnavailable;
            ids.push_back(e.id);
        }
    if (ids.empty()) return Result::RefusedUnavailable;
    for (EventId id : ids) impl_->events.erase(id);
    impl_->gates_changed();
    impl_->bump_revision();   // GH #428
    return Result::Ok;
}

Result Debugger::set_group_enabled(ClientId by, GroupId group, bool enabled) {
    if (group == GROUP_NONE) return Result::RefusedUnavailable;
    std::vector<EventId> ids;
    for (const auto& e : impl_->events.entries())
        if (!e.removed && e.group == group) {
            if (e.owner != by) return Result::RefusedUnavailable;
            ids.push_back(e.id);
        }
    if (ids.empty()) return Result::RefusedUnavailable;
    for (EventId id : ids) impl_->events.set_enabled(id, enabled);
    impl_->gates_changed();
    impl_->bump_revision();   // GH #428
    return Result::Ok;
}

Result Debugger::unsubscribe(ClientId by, EventId id) {
    const EventTable::Entry* e = impl_->events.find(id);
    if (!e) return Result::RefusedUnavailable;
    // §4.3 — only its owner may. A different client gets the same refusal an
    // unknown id gets, deliberately: telling a client that an id it does not own
    // EXISTS is a fact about another client's session.
    if (e->owner != by) return Result::RefusedUnavailable;
    impl_->events.erase(id);
    impl_->gates_changed();
    impl_->bump_revision();   // GH #428
    return Result::Ok;
}

Result Debugger::set_enabled(ClientId by, EventId id, bool enabled) {
    const EventTable::Entry* e = impl_->events.find(id);
    if (!e) return Result::RefusedUnavailable;
    if (e->owner != by) return Result::RefusedUnavailable;
    impl_->events.set_enabled(id, enabled);
    impl_->gates_changed();
    impl_->bump_revision();   // GH #428
    return Result::Ok;
}

// ---------------------------------------------------------------------------
// §4.3 — the master and per-client switches
// ---------------------------------------------------------------------------

bool Debugger::master_enabled() const {
    // ONE user-visible switch (GH #225). The two halves are kept in lockstep by
    // set_master_enabled() below AND across a cold boot by the re-application
    // (`reapply_after_machine_rebuild()`, GH #278 WP4c), so either one is the
    // answer; reported from BreakpointSet, as it always has been.
    if (!impl_->emu) return impl_->events.master_enabled();
    return impl_->ds().breakpoints().master_enabled();
}

Result Debugger::set_master_enabled(bool enabled) {
    // BOTH halves, because there is one switch: the legacy `BreakpointSet` has
    // no frontend writer left since GH #278 WP4c, but it is still a stop source
    // the hot loop obeys (the core suites drive it), and a switch that
    // suspended only the subscriptions would leave it live. The re-application
    // after a cold boot mirrors the table's value into the rebuilt set
    // (`reapply_after_machine_rebuild()`), so the two cannot drift apart there.
    if (impl_->emu) impl_->ds().breakpoints().set_master_enabled(enabled);
    impl_->events.set_master_enabled(enabled);
    impl_->gates_changed();
    impl_->bump_revision();   // GH #428
    return Result::Ok;
}

bool Debugger::client_enabled(ClientId cid) const {
    return impl_->events.client_enabled(cid);
}

Result Debugger::set_client_enabled(ClientId cid, bool enabled) {
    // GH #276 B5 — the switch is per-client state and dies with the detach
    // (`Debugger::detach`); setting it for a gone client would re-create it.
    if (impl_->client_gone(cid)) return Result::RefusedUnavailable;
    impl_->events.set_client_enabled(cid, enabled);
    impl_->gates_changed();
    impl_->bump_revision();   // GH #428
    return Result::Ok;
}

// ---------------------------------------------------------------------------
// §4.3 — probe_execute
// ---------------------------------------------------------------------------

std::vector<EventId> Debugger::probe_execute(uint16_t pc) const {
    if (!impl_->emu) return {};
    // A query that arms and fires nothing (a condition's `cvar()` may run `recheck()`, GH #436), and it must cover BOTH models: the GH #221 step-off arm
    // asks "what is there at the address I am standing on", and that may be a
    // legacy PC breakpoint (which has no id: an `EVENT_NONE` entry) or an
    // `Execute` subscription. Transient ones count — a Step Over's target IS a
    // reason to skip the address on the next resume.
    //
    // CONDITIONS ARE EVALUATED (owner decision 2026-09-29, Z WP-4 /
    // REQ-zrcp-05): against the `Execute` event `execute_gate()` would build
    // here, under the same `InspectionScope` a delivery uses, so a condition's
    // reads fire nothing. Nothing is recorded — no `seq`, no hit, no `once`.
    // The action and the handler are the caller's to judge.
    std::vector<EventId> out;
    // The condition contract (`events.h` `Condition`): a predicate runs only
    // when `!replay_mode_`, and in replay nothing is delivered at all
    // (`execute_gate()`), so nothing would fire: empty, and no condition runs.
    if (impl_->emu->replay_mode()) return out;
    if (impl_->ds().breakpoints().has_pc(pc)) out.push_back(EVENT_NONE);

    Event ev;
    ev.kind      = EventKind::Execute;
    ev.cycle     = impl_->emu->clock().get();
    ev.frame     = frame_tag(*impl_->emu);
    ev.pc        = pc;
    ev.phys_page = impl_->emu->mmu().get_effective_page(pc >> 13);
    ev.space     = impl_->emu->predict_fetch(pc);

    DebugState::InspectionScope scope(impl_->ds());
    for (const auto& e : impl_->events.entries()) {
        if (!e.live || e.once_fired || e.kind != EventKind::Execute) continue;
        if (!e.filter.matches(ev)) continue;
        if (e.condition) {
            Event mine = ev;
            mine.id    = e.id;
            mine.owner = e.owner;
            if (!e.condition(mine, *this)) continue;
        }
        out.push_back(e.id);
    }
    return out;
}

// ---------------------------------------------------------------------------
// §4.3 `Host` — raise_host_event
// ---------------------------------------------------------------------------

Result Debugger::raise_host_event(ClientId by, const std::string& name) {
    if (name.size() > MAX_HOST_EVENT_NAME) return Result::Unsupported;

    // Nothing is delivered without a local machine: no non-local subscribe is served.
    if (!impl_->emu || !impl_->events.has_kind(EventKind::Host)) return Result::Ok;

    // NOT latched into the ring, and the reason is the ring's shape rather than
    // a shortcut: every ring entry is a fixed 48-byte POD with no room for a
    // 24-byte name, and this verb is called BY A FRONTEND at an instruction
    // boundary — the machine is already stopped, which is the whole precondition
    // a drain exists to establish. So it is delivered directly.
    Event ev;
    ev.kind  = EventKind::Host;
    ev.cycle = impl_->emu->clock().get();
    ev.frame = frame_tag(*impl_->emu);
    ev.pc    = impl_->emu->cpu().get_registers().PC;
    std::memcpy(ev.host_name, name.c_str(), name.size());

    bool stop = false;
    // NOT unconditional: `drain_boundary` accumulates `Hit`s ACROSS a boundary's
    // events, and a `Handler` may call this verb from inside that loop — which
    // `deliver_to_subscribers` documents as supported. B2 cleared it anyway, so a
    // nested raise threw away the outer boundary's `matched[]`, which §4.3 makes
    // part of the `Paused` contract and B3 is the first consumer of. The
    // `draining` flag already guards the ring and `compact()`; it guards this too
    // now.
    if (!impl_->draining) impl_->events.clear_hits();
    impl_->deliver_to_subscribers(ev, stop, by);
    if (stop) {
        // A `Stop` verdict PAUSES, here as everywhere else. This verb is the one
        // delivery point with no hot-loop caller to act on a return value, so
        // the pause is taken here or not at all — and "the subscription said
        // Stop and the machine kept running" is exactly the silent no-op §4
        // forbids.
        impl_->ds().pause();
        // `from_event=true`: a `Host` subscription's `Stop` is an `Action::Stop`
        // verdict like any other, so SES-04's policy applies to it. The verb that
        // RAISED the event is not the stop — the subscription is.
        impl_->apply_stop(/*from_event=*/true);
    }
    return Result::Ok;
}

// ---------------------------------------------------------------------------
// INS-17 — the subscription model and the delivery history
// ---------------------------------------------------------------------------

std::vector<SubscriptionInfo> Debugger::subscriptions(bool include_transient) const {
    std::vector<SubscriptionInfo> out;
    for (const auto& e : impl_->events.entries()) {
        if (e.removed) continue;
        if (e.transient && !include_transient) continue;
        SubscriptionInfo si;
        si.id            = e.id;
        si.kind          = e.kind;
        si.filter        = e.filter;
        si.access        = e.access;
        si.has_condition = static_cast<bool>(e.condition);
        si.has_handler   = static_cast<bool>(e.handler);
        si.once          = e.once;
        si.transient     = e.transient;
        si.action        = e.action;
        // `enabled` is the flag AS SET, never the live value: a lister draws the
        // user's checkbox, which must survive a master-switch round trip
        // untouched (the GH #225 rule). `live` is the computed one.
        si.enabled = e.enabled;
        si.live    = e.live;
        si.owner   = e.owner;
        si.group   = e.group;
        out.push_back(std::move(si));
    }
    return out;
}

std::vector<Event> Debugger::events_fired_since(uint64_t seq) const {
    return impl_->events.since(seq);
}

// ---------------------------------------------------------------------------
// The drain — §4.3's delivery point
// ---------------------------------------------------------------------------

Event Debugger::Impl::build_event(const LatchEntry& le) const {
    Event ev;
    ev.kind  = le.kind;
    ev.cycle = le.cycle;
    ev.frame = le.frame;
    ev.pc    = le.pc;
    ev.vc    = le.vc;
    ev.hc    = le.hc;

    switch (le.kind) {
        case EventKind::Mem:
            ev.addr      = le.addr;
            ev.phys_page = le.page_or_aux;
            ev.value     = le.value;
            ev.prev      = le.prev;
            ev.access    = le.access;
            // §4.3 — `source` is tagged AT THE DRAIN from the slot's DMA flag.
            // A slot is DMA *or* CPU, never both (emulator.cpp's arbitration),
            // which is what makes one flag per slot sufficient.
            ev.source = emu->slot_ran_dma() ? EventSource::Dma : EventSource::Cpu;
            break;

        case EventKind::Port:
            ev.port   = le.addr;
            ev.value  = le.value;
            ev.access = le.access;
            ev.source = emu->slot_ran_dma() ? EventSource::Dma : EventSource::Cpu;
            break;

        case EventKind::NextRegWrite:
            ev.reg    = le.reg;
            ev.value  = le.value;
            ev.prev   = le.prev;
            ev.source = le.source;
            break;

        case EventKind::Scanline:
            ev.cvc = le.cvc;
            break;

        case EventKind::Reset:
            ev.reset_kind = static_cast<ResetKind>(le.misc);
            break;

        case EventKind::IntAck:
            ev.int_vector = le.misc;
            ev.int_mode   = le.misc2;
            break;

        case EventKind::Nmi:
            ev.nmi_source = static_cast<NmiButton>(le.misc);
            break;

        case EventKind::Copper:
            ev.copper_kind         = static_cast<CopperEventKind>(le.sub_kind);
            ev.copper_pc           = le.addr;
            ev.reg                 = le.reg;
            ev.value               = le.value;
            ev.wait_vpos           = le.page_or_aux;
            ev.wait_hpos_threshold = le.aux2;
            ev.hc_ula              = le.hc_ula;
            ev.cvc                 = le.cvc;
            ev.source              = EventSource::Copper;
            break;

        case EventKind::Dma:
            ev.dma_kind      = static_cast<DmaEventKind>(le.sub_kind);
            ev.dma_src       = le.addr;
            ev.dma_dst       = le.page_or_aux;
            ev.dma_length    = le.aux2;
            ev.dma_bytes     = le.dma_bytes;
            ev.dma_direction = le.misc2;
            ev.dma_mode      = le.misc3;
            ev.dma_is_io_src = le.flag_a;
            ev.dma_is_io_dst = le.flag_b;
            ev.value         = le.value;
            ev.source        = EventSource::Dma;
            break;

        case EventKind::AudioWrite:
            ev.audio_target = static_cast<AudioTarget>(le.sub_kind);
            ev.port         = le.addr;
            ev.reg          = le.reg;
            ev.value        = le.value;
            ev.prev         = le.prev;
            ev.source       = le.source;
            ev.chip         = le.misc;
            ev.audio_flags  = le.misc2;
            ev.drop_reason  = static_cast<AudioDropReason>(le.misc3);
            break;

        // No payload beyond the common header.
        case EventKind::Execute:
        case EventKind::Frame:
        case EventKind::Cycle:
        case EventKind::Magic:
        case EventKind::Host:
        case EventKind::Count:
            break;
    }
    return ev;
}

// GH #532 -- one decoded audio write becomes an `AudioWrite` latch entry, when a live
// subscription accepts it. Called by the tap sink in the core's context, mid-instruction.
void Debugger::Impl::latch_audio_write(const AudioLogEntry& e) {
    // A debugger write fires no event at all (4.2a).
    if (e.source == EventSource::Debugger) return;
    // Cost only: `latch_event` drops an unarmed latch anyway.
    if (!ds().armed()) return;
    if (!events.audio_would_match(e)) return;
    LatchEntry le;
    le.kind     = EventKind::AudioWrite;
    le.sub_kind = static_cast<uint8_t>(e.target);
    le.addr     = e.port;
    le.reg      = e.reg;
    le.value    = e.value;
    le.prev     = e.prev;
    le.source   = e.source;
    le.misc     = e.chip;
    le.misc2    = e.flags;
    le.misc3    = static_cast<uint8_t>(e.drop_reason);
    ds().latch_event(le);
}

// The address a `Hit` and a subscription stop's `pause_reason.addr` report —
// events.h's `Hit`: "The address (`Mem`, `Execute`) or port (`Port`) that
// matched". ONE function for both, because they are the same fact: B2 read
// `ev.addr` for both, which an `Execute` event never fills (its address is the
// PC), so every `Execute` hit — a user breakpoint AND the transients DeZog's
// "temp beats user" rule compares — reported 0x0000 (GH #276 B5, MATCH-02/03).
static uint16_t matched_addr(const Event& ev) {
    switch (ev.kind) {
        case EventKind::Port:    return ev.port;
        case EventKind::Execute: return ev.pc;
        case EventKind::AudioWrite: return ev.port;
        default:                 return ev.addr;
    }
}

// §4.2a — WHY THIS TAKES A `Debugger&` AND RUNS UNDER `InspectionScope`.
//
// `Condition` observes, `Handler` may mutate, and both may read the whole
// inspection surface. Every one of those reads goes through the same `Mmu::read`
// the CPU uses, and a delivery happens inside `run_frame()`'s
// `GuestExecutionScope` where `watchpoints_live()` is TRUE — so without the
// scope a handler that pokes an address it is watching would latch a watch on
// itself, and one that merely READS a watched address would too.
void Debugger::Impl::deliver_to_subscribers(Event& ev, bool& stop,
                                            ClientId /*raiser*/) {
    Debugger& dbg = *self;

    // Re-entrancy: a handler may call `raise_host_event()`, which delivers
    // synchronously. The flag is what `unsubscribe()`-from-a-handler relies on
    // to defer compaction, and what keeps a nested delivery from clearing the
    // ring the outer drain is walking.
    const bool outer = !draining;
    draining = true;

    {
        // The scope keeps a delivery's own reads from latching events on the LOCAL machine;
        // a facade over a target has none.
        std::optional<DebugState::InspectionScope> scope;
        if (emu) scope.emplace(ds());

        // INDEX-BASED, not iterator-based: a handler may `subscribe()` (a script
        // arming a follow-up rule) and invalidate any iterator into `subs_`. A
        // subscription ADDED during this delivery is deliberately not visited
        // for this event — it did not exist when the site latched.
        //
        // ONLY THE LIVE ROWS OF THIS KIND (GH #658): the `Execute` gate delivers before
        // every instruction, so a walk of the whole table made each instruction pay for
        // every rule of every other kind. `next_live()` is asked again at each step, so a
        // later row a handler enables is still visited and one it disables is not.
        const size_t n = events.entries().size();
        size_t pos = 0;
        for (size_t i = events.next_live(ev.kind, 0, pos); i < n;
             i = events.next_live(ev.kind, i + 1, pos)) {
            // Re-read through the container each time: the vector may have
            // reallocated under a handler's `subscribe()`.
            {
                const EventTable::Entry& probe = events.entries()[i];
                if (probe.once_fired) continue;
                if (!events.filter_matches(probe, ev)) continue;
            }

            // Identity, then the predicate, then the body. `seq` is allocated
            // only for an event that actually matched a filter, so a cursor
            // never has holes for events nobody subscribed to.
            ev.id    = events.entries()[i].id;
            ev.owner = events.entries()[i].owner;
            ev.seq   = events.next_seq();

            const Condition cond = events.entries()[i].condition;
            if (cond && !cond(ev, dbg)) continue;

            Action verdict = events.entries()[i].action;
            const Handler handler = events.entries()[i].handler;
            if (handler) {
                // §4.3 — "the returned `Action` is the handler's verdict and
                // OVERRIDES the subscription's static `action`".
                verdict = handler(ev, dbg);
            }

            events.record(ev);

            // §4.3 — `once` disables after the first ACCEPTED firing (filter
            // matched AND condition passed), not after the first match.
            //
            // Through `set_enabled()`, NOT by writing `enabled` directly: that
            // setter is what re-derives `live` and the slot masks, and a
            // hand-written flag left `subscriptions()` reporting a spent `once`
            // subscription as still LIVE and left its mask bit set — caught by
            // EVT-EXEC-31. The vector does not resize, so the loop index stays
            // valid across the call.
            // By index, not `find(ev.id)`: a row keeps its index until `compact()`, and a
            // search of the whole table here is a cost per firing.
            if (events.entries()[i].once && !events.entries()[i].removed) {
                events.mark_once_fired(ev.id);
                gates_dirty = true;
            }

            switch (verdict) {
                case Action::Stop: {
                    stop = true;
                    Hit hit;
                    hit.event_id = ev.id;
                    hit.addr     = matched_addr(ev);
                    hit.access   = ev.access;
                    hit.value    = ev.value;
                    events.record_hit(hit);
                    note_event_stop(ev);
                    break;
                }
                case Action::Log:
                    self->log(CLIENT_NONE, LogLevel::Info, log_line_for(ev));
                    break;
                case Action::Continue:
                    break;
            }
        }
    }

    if (outer) {
        draining = false;
        // A handler's `unsubscribe()` only tombstoned its row; removing it is
        // safe now that no loop is walking the vector.
        if (events.has_tombstones()) events.compact();
        if (gates_dirty) {
            gates_dirty = false;
            gates_changed();
        }
    }
}

bool Debugger::Impl::drain_boundary() {
    // §4.2a — handlers do not run in `replay_mode_`, and the backend consults
    // the `EventTable` only when `!replay_mode_`: `rewind_to_cycle()`
    // fast-forwards with the gate live, and an `Execute` subscription inside the
    // replayed span would otherwise pause the replay short. The ring is still
    // cleared, so the replay does not hand its latches to the next real boundary.
    if (emu->replay_mode()) {
        events.clear_ring();
        return false;
    }

    events.clear_hits();
    bool stop = false;

    const uint16_t dropped    = events.dropped();
    const bool     overflowed = events.overflowed();
    const size_t   n          = events.size();

    for (size_t i = 0; i < n; ++i) {
        Event ev = build_event(events.at(i));
        // §4.3's overflow contract: the first N are delivered in order and
        // EVERY delivery of this boundary is marked, because a subscriber whose
        // own event survived still has to know that the boundary was lossy.
        ev.overflowed = overflowed;
        ev.dropped    = dropped;
        deliver_to_subscribers(ev, stop, CLIENT_NONE);

        // §4.3 — a Copper MOVE is ONE latch entry fanned out at the drain to
        // both `Copper{Move}` and `NextRegWrite{source=Copper}`. Never two
        // entries in the ring, so never two chances to overflow, and the NR-side
        // hook skips a Copper write for exactly this reason.
        if (ev.kind == EventKind::Copper &&
            ev.copper_kind == CopperEventKind::Move &&
            events.has_kind(EventKind::NextRegWrite)) {
            Event nr;
            nr.kind       = EventKind::NextRegWrite;
            nr.cycle      = ev.cycle;
            nr.frame      = ev.frame;
            nr.pc         = ev.pc;
            nr.vc         = ev.vc;
            nr.hc         = ev.hc;
            nr.reg        = ev.reg;
            nr.value      = ev.value;
            nr.source     = EventSource::Copper;
            nr.overflowed = overflowed;
            nr.dropped    = dropped;
            // `prev`: the Copper site peeks the register before the write, as
            // the CPU-side hook does (GH #26 WP3 — the §8 post-commit contract
            // holds for a Copper MOVE as for a CPU write).
            nr.prev       = events.at(i).prev;
            deliver_to_subscribers(nr, stop, CLIENT_NONE);
        }
    }

    // `Cycle` has no latch site: its filter is a comparison against the master
    // clock, so it is evaluated HERE, once per boundary, while one is armed.
    if (events.has_kind(EventKind::Cycle)) {
        Event ev;
        ev.kind  = EventKind::Cycle;
        ev.cycle = emu->clock().get();
        ev.frame = frame_tag(*emu);
        ev.pc    = emu->cpu().get_registers().PC;
        deliver_to_subscribers(ev, stop, CLIENT_NONE);
    }

    events.clear_ring();

    if (stop) apply_stop(/*from_event=*/true);
    return stop;
}

bool Debugger::Impl::execute_gate(uint16_t pc) {
    if (emu->replay_mode()) return false;
    if (!events.has_kind(EventKind::Execute)) return false;
    events.clear_hits();
    // Almost every instruction: no rule names this address, whatever the page.
    if (!events.execute_covers(pc)) return false;

    Event ev;
    ev.kind      = EventKind::Execute;
    ev.cycle     = emu->clock().get();
    ev.frame     = frame_tag(*emu);
    ev.pc        = pc;
    ev.phys_page = emu->mmu().get_effective_page(pc >> 13);
    ev.space     = emu->predict_fetch(pc);

    bool stop = false;
    deliver_to_subscribers(ev, stop, CLIENT_NONE);
    if (stop) apply_stop(/*from_event=*/true);
    return stop;
}

// §4.3 — "`transient` … auto-removed at the next stop". Done HERE, on the stop
// the backend can see, which is the one a subscription caused. A stop the
// backend did not cause (a legacy PC breakpoint, the data-breakpoint latch)
// leaves a transient armed — which is exactly what today's single one-shot does,
// so the Step Over / Run to Here behaviour is unchanged by the replacement.
void Debugger::Impl::apply_stop(bool from_event) {
    // A non-local facade's step verb ends at every stop: its temporaries are dropped by the target.
    if (!emu) {
        remote_verb  = RemoteVerb::None;
        remote_temps = Temporaries{};
        out_release();
    }
    if (events.clear_transient()) gates_changed();
    if (!from_event) return;

    // ── SES-04, the ONE place the stop policy is consumed ────────────────────
    //
    // `effective_stop_policy()`, never `stop_policy`: the stored value is what
    // the loop owner set and the effective one is what a `Stop` does right now
    // (`ExitNonZero` becomes `Pause` while a remote client is connected, so a
    // DeZog session blocked on `run` gets its stop reply instead of the process
    // exiting under it — §4.8 SES-04, owner decision §1.3 item 11).
    //
    // THE MACHINE IS PAUSED EITHER WAY: the hot loop pauses on a `Stop` verdict
    // SHORTLY AFTER THIS RETURNS — `drain_events()` sets `event_stop_pending_`
    // and `emulator.cpp`'s `if (data_bp_hit() || event_stop_pending_)` pauses at
    // the end of the slice; the pre-instruction gate's caller pauses on the next
    // line. So the machine is NOT yet paused at this point, and an earlier draft
    // of this comment said it was. `ExitNonZero` does not suppress that pause
    // either way — it asks the
    // LOOP OWNER to log the event and exit non-zero, which is the whole of
    // owner decision §1.3 item 12 ("one rule for every stop"). A frontend that
    // registers no listener therefore behaves exactly as it does today, which is
    // why the CLI contract change that decision names (the man-page line under
    // `--magic-breakpoint`, and `magic-bp-func`'s re-pin) lands with the
    // loop-owner wiring rather than here: B3 provides the mechanism and changes
    // no frontend's behaviour.
    if (effective_stop_policy() != StopPolicy::ExitNonZero) return;

    // NEUTRAL, at info: the backend does not know which exit the loop owner
    // will take — a script's own `exit n` stops the machine too, and its code
    // wins (GH #26). The listener that does decide logs the warning when the
    // exit it takes is this stop's (`ScriptHost`'s, "requesting exit 3"), so a
    // passing run no longer prints a warning contradicting its verdict.
    self->log(CLIENT_NONE, LogLevel::Info,
              "STOP under StopPolicy::ExitNonZero - asking the loop owner to exit");
    notify_exit_requested(kStopExitCode);
}

void Debugger::Impl::note_event_stop(const Event& ev) {
    // CTL-13's `pause_reason` for a subscription stop. ONE reason per stop: the
    // FIRST `Stop` of the boundary wins, because that is the one the machine
    // stopped on; `matched[]` carries all of them for a client that wants the
    // rest.
    if (event_stop_latched) return;
    event_stop_latched = true;
    event_stop_gen     = emu ? ds().resume_generation() : remote_resume_gen;
    event_stop.id      = ev.id;
    event_stop.by      = ev.owner;
    event_stop.addr    = matched_addr(ev);
    event_stop.access  = ev.access;
    switch (ev.kind) {
        case EventKind::Execute:
            event_stop.kind = PauseReason::Kind::Breakpoint;
            break;
        case EventKind::Mem:
        case EventKind::Port:
            event_stop.kind = PauseReason::Kind::Watch;
            break;
        case EventKind::Magic:
            // UNOWNED (Revision 6): the magic opcode is the guest's, not any
            // client's verb, so no client's detach may resume it.
            event_stop.kind = PauseReason::Kind::Magic;
            event_stop.by   = CLIENT_NONE;
            break;
        default:
            // Everything else — a `Frame`, `Scanline`, `Cycle`, `NextRegWrite`,
            // `Copper`, `Dma`, `Reset`, `IntAck`, `Nmi` or `Host` subscription
            // that asked to stop. `Script` is the closed set's name for "a
            // subscriber's explicit stop", and a subscriber is what every one of
            // these is: no panel stops the machine on a scanline.
            //
            // `PauseReason::text` stays EMPTY, and that is a finding rather than
            // an omission: a `Handler` returns an `Action` and nothing else, so
            // the published interface has no channel for the message §4.2's
            // `Script` row describes. Recorded in the B2 report.
            event_stop.kind = PauseReason::Kind::Script;
            break;
    }
}

std::string Debugger::Impl::log_line_for(const Event& ev) const {
    // SES-06's `Log` action. Terse and machine-greppable: the kind, the
    // subscription, and the payload that identifies the instance.
    char buf[160];
    switch (ev.kind) {
        case EventKind::Mem:
            std::snprintf(buf, sizeof(buf),
                          "EVENT mem %s 0x%04X = 0x%02X (prev 0x%02X) page %u "
                          "pc 0x%04X id %u",
                          has_write(ev.access) ? "write" : "read", ev.addr,
                          ev.value, ev.prev, unsigned(ev.phys_page), ev.pc,
                          unsigned(ev.id));
            break;
        case EventKind::Port:
            std::snprintf(buf, sizeof(buf),
                          "EVENT port %s 0x%04X = 0x%02X pc 0x%04X id %u",
                          has_write(ev.access) ? "out" : "in", ev.port, ev.value,
                          ev.pc, unsigned(ev.id));
            break;
        case EventKind::NextRegWrite:
            std::snprintf(buf, sizeof(buf),
                          "EVENT nextreg 0x%02X = 0x%02X (prev 0x%02X) id %u",
                          ev.reg, ev.value, ev.prev, unsigned(ev.id));
            break;
        case EventKind::Execute:
            std::snprintf(buf, sizeof(buf), "EVENT execute 0x%04X id %u", ev.pc,
                          unsigned(ev.id));
            break;
        case EventKind::AudioWrite:
            std::snprintf(buf, sizeof(buf),
                          "EVENT audio_write target %u chip %u reg %u = 0x%02X "
                          "(prev 0x%02X) port 0x%04X pc 0x%04X id %u",
                          unsigned(ev.audio_target), unsigned(ev.chip), unsigned(ev.reg),
                          ev.value, ev.prev, ev.port, ev.pc, unsigned(ev.id));
            break;
        default:
            std::snprintf(buf, sizeof(buf),
                          "EVENT kind %u pc 0x%04X cycle %llu id %u",
                          unsigned(ev.kind), ev.pc,
                          static_cast<unsigned long long>(ev.cycle),
                          unsigned(ev.id));
            break;
    }
    if (ev.overflowed) {
        const size_t len = std::strlen(buf);
        std::snprintf(buf + len, sizeof(buf) - len, " [overflowed, dropped %u]",
                      unsigned(ev.dropped));
    }
    return buf;
}

// ---------------------------------------------------------------------------
// TGT-05 - a facade over a target: the remote mirror and the stop path
// ---------------------------------------------------------------------------

// ONE function mirrors the subscription table into the target. Every table change
// already ends in `gates_changed()` (subscribe, unsubscribe, the group verbs,
// set_enabled, the master and client switches, `once`, a stop's transient clear, a
// detach), so no verb needs remote code of its own, and a verb added later cannot
// forget one. The target holds one object per DISTINCT key; the entries that share a
// key share it. A disabled entry is removed from the target (never filtered at the
// stop): a disabled breakpoint must not cost a stop and a round trip per hit.
void Debugger::Impl::reconcile_remote() {
    if (emu) return;
    std::set<BpKey> want_bp;
    std::set<WpKey> want_wp;
    for (const auto& e : events.entries()) {
        if (e.removed || !e.live || e.once_fired) continue;
        if (e.kind == EventKind::Execute)
            want_bp.insert({e.filter.lo, remote_exec_page(e.filter)});
        else if (e.kind == EventKind::Mem)
            want_wp.insert({e.filter.lo, e.filter.hi, e.filter.page,
                            static_cast<uint8_t>(e.access)});
    }

    // Removals first: a key that is no longer wanted. The record goes even when the
    // target fails the removal: keeping it would retry on every later change.
    for (auto it = remote_bps.begin(); it != remote_bps.end();) {
        if (want_bp.count(it->first)) { ++it; continue; }
        const Result r = target.remove_breakpoint(it->second);
        if (r != Result::Ok)
            Log::debugger()->warn("target: remove breakpoint 0x{:04X} refused: {}",
                                  it->first.first, result_name(r));
        it = remote_bps.erase(it);
    }
    for (auto it = remote_wps.begin(); it != remote_wps.end();) {
        if (want_wp.count(it->first)) { ++it; continue; }
        for (uint32_t h : it->second) {
            const Result r = target.remove_watchpoint(h);
            if (r != Result::Ok)
                Log::debugger()->warn("target: remove watchpoint 0x{:04X}-0x{:04X} refused: {}",
                                      std::get<0>(it->first), std::get<1>(it->first),
                                      result_name(r));
        }
        it = remote_wps.erase(it);
    }

    for (const BpKey& k : want_bp) {
        if (remote_bps.count(k)) continue;
        const auto r = target.add_breakpoint(k.first, k.second);
        if (!r) {
            remote_last_fail = r.status;
            Log::debugger()->error("target: add breakpoint 0x{:04X} (page {}) failed: {}",
                                   k.first, k.second, result_name(r.status));
            continue;
        }
        remote_bps[k] = r.value;
    }
    for (const WpKey& k : want_wp) {
        if (remote_wps.count(k)) continue;
        const uint16_t lo = std::get<0>(k), hi = std::get<1>(k), page = std::get<2>(k);
        const Access   access = static_cast<Access>(std::get<3>(k));
        // A DZRP size is 16 bits: the whole 64K is two watches under one key.
        std::vector<std::pair<uint16_t, uint16_t>> parts;
        if (lo == 0x0000 && hi == 0xFFFF) parts = {{0x0000, 0x7FFF}, {0x8000, 0xFFFF}};
        else parts = {{lo, hi}};
        std::vector<uint32_t> handles;
        Result failed = Result::Ok;
        for (const auto& p : parts) {
            const auto r = target.add_watchpoint(p.first, p.second, page, access);
            if (!r) { failed = r.status; break; }
            handles.push_back(r.value);
        }
        if (failed != Result::Ok) {
            for (uint32_t h : handles) target.remove_watchpoint(h);
            remote_last_fail = failed;
            Log::debugger()->error("target: add watchpoint 0x{:04X}-0x{:04X} (page {}) failed: {}",
                                   lo, hi, page, result_name(failed));
            continue;
        }
        remote_wps[k] = std::move(handles);
    }
}

// The target's stops, through the SAME delivery a local stop gets: filters,
// conditions, handlers, `once`, `Log`, hit records and CTL-13's reason are
// `deliver_to_subscribers()`, not a copy of it. What differs is the verdict's
// consequence. Locally a stop nothing claims never happens (the hot loop only pauses
// on a `Stop`); a remote has already stopped, so a hit whose condition is false (or
// whose handler said Continue or Log) must be RESUMED here, at once, unless a
// `pause()` was made since the last resume: the last verb wins, as locally.
void Debugger::Impl::service_target_stops() {
    if (emu) return;
    TargetStop ts;
    while (target.take_stop(ts)) {
        events.clear_hits();
        bool stop     = false;
        bool by_event = false;
        const uint16_t page = ts.page == PAGE_ANY ? 0xFF : ts.page;   // no accepted filter holds 0xFF
        // A source step's leg (R3.3): a stop at one of the addresses the leg armed, or a read of its watch,
        // is the leg landing. It is recorded for `remote_source_step()` to judge on live registers (the
        // address only attributes the stop): no delivery and no auto-continue here.
        if (remote_verb == RemoteVerb::Source) {
            bool own = false;
            if (ts.why == TargetStop::Why::Temporary || ts.why == TargetStop::Why::Breakpoint)
                own = std::find(src_leg_stops.begin(), src_leg_stops.end(), ts.addr) != src_leg_stops.end();
            else if (ts.why == TargetStop::Why::WatchRead || (ts.why == TargetStop::Why::WatchWrite && src_watch_write))
                own = src_watch_on && ts.addr >= src_watch_lo && ts.addr <= src_watch_hi;
            if (own) {
                src_landed = true;
                src_stop   = ts;
                continue;
            }
        }
        // The armed step verb's own stop: at one of its temporaries, whatever reason byte the remote
        // gave (the jnext server says 0 = Temporary; DeZog corrects the others the same way).
        if (remote_verb != RemoteVerb::None &&
            (ts.why == TargetStop::Why::Temporary || ts.why == TargetStop::Why::Breakpoint) &&
            std::find(remote_temps.addr.begin(), remote_temps.addr.begin() + remote_temps.count, ts.addr) !=
                remote_temps.addr.begin() + remote_temps.count) {
            // User subscriptions at the landing are delivered for Over, Out and Run to Cursor, as the
            // local gate runs them next to the transient; not for Single Step, whose landing runs no
            // gate (the local step executes one instruction and stops).
            bool user_stop = false;
            if (remote_verb != RemoteVerb::Into) {
                Event ev;
                ev.kind      = EventKind::Execute;
                ev.pc        = ts.addr;
                ev.phys_page = page;
                deliver_to_subscribers(ev, user_stop, CLIENT_NONE);
            }
            if (remote_verb == RemoteVerb::Out && !user_stop && out_by_return) {
                out_by_return_stop(false);   // done, or resumed, or handed over to the loop
                continue;
            }
            if (remote_verb == RemoteVerb::Out && !user_stop &&
                !step_out_returned(out_armed_sp, out_prev_sp, target.registers().SP, out_prev_op, out_prev_op2)) {
                std::string why;
                if (remote_out_iteration(why)) continue;   // the next iteration: no stop, nothing to deliver
                Log::debugger()->warn("target: Step Out stopped: {}", why);
            }
            apply_stop(user_stop);
            continue;
        }
        switch (ts.why) {
            case TargetStop::Why::Breakpoint: {
                Event ev;
                ev.kind      = EventKind::Execute;
                ev.pc        = ts.addr;
                ev.phys_page = page;
                // The MMU identity: the page the slot holds, which a page-qualified filter
                // (a source-line breakpoint) compares. Unknown page: no qualifier matches.
                if (page <= 223) ev.space = MemSpace::page(static_cast<uint8_t>(page));
                deliver_to_subscribers(ev, stop, CLIENT_NONE);
                by_event = stop;
                break;
            }
            case TargetStop::Why::WatchRead:
            case TargetStop::Why::WatchWrite: {
                Event ev;
                ev.kind      = EventKind::Mem;
                ev.addr      = ts.addr;
                ev.access    = ts.why == TargetStop::Why::WatchWrite ? Access::Write : Access::Read;
                ev.phys_page = page;
                // The notification carries the data address only; the PC is read now.
                ev.pc        = target.registers().PC;
                deliver_to_subscribers(ev, stop, CLIENT_NONE);
                by_event = stop;
                if (!stop && remote_verb == RemoteVerb::Out && out_by_return && out_watch_on && ts.why == TargetStop::Why::WatchRead &&
                    (ts.addr == out_slot || ts.addr == static_cast<uint16_t>(out_slot + 1))) {
                    out_by_return_stop(true);
                    continue;
                }
                break;
            }
            case TargetStop::Why::Manual:
                stop = true;
                break;
            case TargetStop::Why::Temporary:   // a temporary nobody has armed any more (a pause came first)
            case TargetStop::Why::Other:
                stop              = true;
                remote_other_stop = true;
                remote_other_gen  = remote_resume_gen;
                remote_stop_text  = ts.text;
                break;
        }
        if (stop) {
            apply_stop(by_event);
            continue;
        }
        if (armed_reason == PauseReason::Kind::User) continue;   // a pause() since the last resume wins
        if (!serves(Capability::Run)) continue;
        const Result r = target.resume(remote_temps);   // a step's temporaries came back with it
        if (r != Result::Ok) {
            Log::debugger()->warn("target: resuming after a stop nobody claimed failed: {}",
                                  result_name(r));
            continue;
        }
        ++remote_resume_gen;   // the machine left that stop: a latch written under the old value is stale
    }
}

}  // namespace dbg
}  // namespace jnext
