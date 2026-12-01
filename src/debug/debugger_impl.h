#pragma once

// ---------------------------------------------------------------------------
// jnext::dbg::Debugger::Impl — ALL of the facade's state, internal to
// `jnext_debug`.
//
// Work package B1 of epic #276 (doc/design/DEBUG-SUBSYSTEM-ARCHITECTURE.md
// §10.1). `debug/debugger.h` is the FROZEN published interface and holds one
// `unique_ptr<Impl>`; everything the backend remembers lives here, so B2's event
// table, B3's client list and B4's bookmarks are added WITHOUT editing a header
// five frontends compile against.
//
// THIS HEADER IS NOT PUBLISHED. It includes `core/emulator.h` deliberately —
// that is the point of the split, and `test/lint-debug-headers.sh` checks only
// the four published headers, never this one.
// ---------------------------------------------------------------------------

#include <cstdint>
#include <deque>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

#include "core/emulator.h"
#include "debug/audio_tap.h"
#include "debug/debug_state.h"
#include "debug/debugger.h"
#include "debug/event_table.h"
#include "debug/local_target.h"
#include "debug/mem_coverage.h"
#include "debug/psg_recorder.h"
#include "debug/resume_guard.h"
#include "debug/step_successors.h"
#include "debug/stack_walk.h"
#include "debug/stem_recorder.h"
#include "debug/symbol_table.h"
#include "debug/user_annotations.h"

namespace jnext {
namespace dbg {

struct Debugger::Impl {
    /// A LOCAL facade (`Debugger(Emulator&)`): builds and owns the `LocalTarget`.
    Impl(Emulator& e, Debugger& owner)
        : local(std::make_unique<LocalTarget>(e)), target(*local), emu(&e), self(&owner) {
        generation_counter = trace_gen_initial = e.debug_state().load_generation();
        attach_gen = user_sources_gen = generation_counter;
    }
    /// A NON-LOCAL facade (`Debugger(Target&)`, TGT-01): no `Emulator`, so `emu`
    /// is null and every path that reaches the local machine is guarded.
    Impl(Target& t, Debugger& owner) : target(t), emu(nullptr), self(&owner) {}

    /// Held only by a local facade; declared before `target`, which binds to it.
    std::unique_ptr<LocalTarget> local;
    /// The machine half of the facade (epic #486, R1.1): every machine primitive a
    /// remote can answer goes through it. The local stop machinery (pause state,
    /// step modes, event delivery hooks, rewind, trace, coverage, captures, the
    /// loop driver) stays here on `emu` and is local-only.
    Target& target;
    /// The in-process machine, or null for a non-local facade. Never cache a
    /// sub-object of it: a CTL-12 hard reset rebuilds it in place (the pointer
    /// itself stays valid, see `debugger_reconstruct.cpp`).
    Emulator* const emu;
    bool is_local() const { return emu != nullptr; }
    /// Does this facade serve capability `c`? The ONE gate of every machine verb: it
    /// reads `Debugger::capabilities()` (target's set intersected with what the facade
    /// serves), so a target that claims a bit the facade cannot serve gets no verb.
    bool serves(Capability c) const { return self->capabilities().has(c); }
    /// An RZX recording or playback is in progress (local machine only: a remote
    /// has no RZX).
    bool rzx_active() const {
        return emu && (emu->rzx_recorder().is_recording() || emu->rzx_player().is_playing());
    }

    /// The facade that owns this `Impl`. A `Condition` takes a
    /// `const Debugger&` and a `Handler` a `Debugger&` (§4.2a makes mutation
    /// from a handler a first-class capability), so the drain has to be able to
    /// hand the subscriber the facade — and the drain lives here.
    Debugger* self = nullptr;

    /// CAP-SYM — the TOOLCHAIN layer (design 10.2): what a sidecar, Load MAP,
    /// `--map` or a hand SLD loaded. Written only by those loads and their
    /// lifetime drops, each followed by `recompose_names()`; read only by those,
    /// the attachment cache and the load-count messages. Everything else reads
    /// `names`.
    SymbolTable toolchain_symbols;
    /// GH #387 (E23-24) - the USER layer (design 10.2): labels and comments, kept
    /// across loads, resets, state loads and rewinds; not part of `.jns`, the ring
    /// or the attachment cache (6.8). Changed only by the CAP-ANN verbs.
    UserAnnotations annotations;
    /// +1 per successful change of `annotations` (the unsaved-changes test).
    uint64_t annotations_revision = 0;
    /// THE reader (design 10.3): the user labels first, then the toolchain layer,
    /// so by address and by name the user layer wins. Rebuilt by
    /// `recompose_names()` after every change of either layer, and assigned in
    /// place, so a `const SymbolTable*` a panel holds stays valid.
    SymbolTable names;
    void recompose_names();
    /// CAP-SRC — the source map, and who filled each store: a program's
    /// sidecar (the program's, replaced or cleared when the next program
    /// loads) or the user (a MAP or SLD loaded by hand, `--map`: never
    /// touched by a sidecar). Tracked explicitly: an empty-looking store can
    /// still be the user's (a MAP of `; const` lines only).
    enum class StoreOwner : uint8_t { None, Sidecar, User };
    SourceMap   source_map;
    StoreOwner  symbols_owner = StoreOwner::None;
    /// The user's symbols came from a hand-loaded SLD's labels (true), not from Load
    /// MAP / --map (false). Consulted only while symbols_owner == User.
    bool        symbols_from_sld = false;
    /// A hand-loaded SLD's labels (`n` of them) become the user's symbols, unless
    /// the user loaded a MAP (then -1: kept). `n == 0` clears only an earlier hand
    /// SLD's labels. Returns the number attached.
    int attach_hand_labels(SymbolTable&& labels, int n);
    StoreOwner  sources_owner = StoreOwner::None;
    // ── CAP-SRC lifetime (GH #342; design §6.5) ──────────────────────────────
    //
    // A LOAD GENERATION starts at every landing that is not a rewind-ring
    // restore (`machine_replaced()`) and at every program-load notification
    // (`load_program_sidecars()`). The counter lives here, not in the
    // `Emulator`: a cold boot placement-news that, and a counter it owned would
    // restart and collide with the cache keys. The current value is published
    // in `DebugState::load_generation()`; each rewind slot keeps its own.
    //
    // Tier 1, a ring landing: the program's stores are whatever the attachment
    // cache holds for the landing's generation. Tier 2, any other landing: a
    // carried map is kept only if its binary identity verifies against the
    // memory now; one without an identity is dropped (a program's sidecars) or
    // goes stale (the user's source map). The hook only marks the landing
    // pending; `recheck()` - run by every reader and writer of the stores and
    // by `pump()` - does the work, because the machine may still be half-built
    // when the hook fires.
    uint64_t    generation_counter = 0;
    /// The generation the sidecar-owned stores belong to.
    uint64_t    attach_gen = 0;
    /// The user's source map: the generation it was last verified in, and
    /// whether it is stale (`source_map()` is then empty). User symbols have
    /// no identity and never change with lifetime.
    uint64_t    user_sources_gen   = 0;
    bool        user_sources_stale = false;
    /// Why there is no source map now, or why the user's is stale.
    std::string source_reason;
    /// Counts the source maps a landing or a verification dropped.
    uint64_t    source_drops = 0;
    bool        landing_pending = false;   ///< a fresh generation, not yet judged
    bool        ring_pending    = false;   ///< a ring landing, not yet applied
    /// A carried map with an identity is verified again at the next pause that
    /// finds the clock moved (a reset whose ROM clears RAM afterwards).
    bool        pause_verify_sidecar = false;
    bool        pause_verify_user    = false;
    uint64_t    pause_verify_clock   = 0;

    /// GH #344 stage 3 - an identity check still to be made, for a map attached before
    /// its program is in memory (a tape's). The map is judged space by space (its
    /// UNITS, `SourceMap::verify_spans()`): each unit the first time the CPU is about to
    /// execute inside one of its spans (`DebugState`'s verify window, `verify_hook()`),
    /// the window staying armed for the units not run yet. The hook only records the
    /// verdict; `recheck()` applies it (design 6.5), so a reader never sees a map
    /// that has been judged wrong.
    ///
    /// A check owns a COPY of the map it judges (the store may be replaced under it) and
    /// says which stores answer for the verdict: the live source store (`guards_sources`,
    /// the user's or a sidecar's) and/or the sidecar symbols that came with the map
    /// (`guards_symbols`, so a sidecar's symbols go with a map that is another build's
    /// even when the user's source map is the one kept). At most one per owner.
    struct DeferredCheck {
        std::shared_ptr<const SourceMap>      map;
        std::vector<SourceMap::VerifySpan>    spans;    ///< of the units not judged yet
        std::vector<FetchSource>              units;    ///< not judged yet
        std::vector<FetchSource>              judged;   ///< matched since the last report
        bool user           = false;   ///< the user's source map (else a program's sidecar)
        bool guards_sources = false;
        bool guards_symbols = false;
        bool mismatch       = false;   ///< a unit did not match: drop on the next recheck()
        /// GH #351 - a z88dk dot command's map (`SourceMap::dot()`). NextZXOS loads the
        /// command into DivMMC RAM when it is typed and every dot shares that bank, so
        /// the DivMMC unit (`dot_entry_unit()`) is judged at the command's ENTRY only
        /// (the CPU about to execute $2000 from it), a mismatch there means another
        /// dot command (the map stays pending, never dropped), and a match arms the
        /// other units (`held`: dotx's main part) for the tape rule. The check is never
        /// finished: a later entry that does not match puts the map back to pending.
        bool dot            = false;
        bool entry_ok       = false;   ///< the entry matched; `units` holds the others only
        bool noted          = false;   ///< the 'not the one' line was told, still pending
        enum class DotEvent : uint8_t { None, Verified, NotTheOne } dot_event = DotEvent::None;
        std::vector<SourceMap::VerifySpan> held;   ///< spans of the units not armed yet
        /// The state after each change, by clock cycle and load generation (see
        /// `dot_record()`): what a ring landing reads back.
        struct DotSnap {
            uint64_t gen = 0, cycle = 0;
            bool entry_ok = false;
            std::vector<FetchSource> units;
            std::vector<SourceMap::VerifySpan> spans, held;
        };
        std::vector<DotSnap> history;
    };
    static constexpr size_t kDotHistoryMax = 256;
    void dot_record(DeferredCheck& c);
    void dot_adopt();
    /// The DivMMC unit of a dot command's map, judged at its entry.
    static FetchSource dot_entry_unit();
    /// Back to "waiting for the entry": every unit to judge, the others not armed.
    static void dot_reset(DeferredCheck& c);
    /// The entry matched: the DivMMC unit is done, the other units are armed.
    static void dot_match(DeferredCheck& c);
    /// A landing: fresh = pending; a ring landing = what the original run showed at that cycle.
    void dot_landing(bool fresh);
    std::vector<DeferredCheck> checks;
    bool verify_due = false;           ///< the hook judged a unit since recheck() last ran
    void add_check(const SourceMap& map, bool user, bool sources, bool symbols);
    /// The live source store was replaced or cleared: no check answers for it any more.
    void drop_source_guards();
    /// A program's sidecars were replaced or dropped: so are their checks.
    void drop_sidecar_checks();
    /// Arm `DebugState`'s verify window over the units still to judge, or disarm it.
    void sync_verify_window();
    /// The window's hook (hot loop, inside guest execution, never pauses).
    void verify_hook(uint16_t pc);
    /// Apply the verdicts the hook recorded (keep, log, or drop).
    void apply_deferred();
    /// A live source map whose identity is still to be judged.
    bool sources_pending() const;

    /// The attachment of one generation. At most `ATTACH_CACHE_MAX` are kept.
    struct Attachment {
        uint64_t                         generation = 0;
        std::shared_ptr<const SourceMap>   sources;   ///< null: none
        std::shared_ptr<const SymbolTable> symbols;   ///< null: none
        std::string                      source_reason;
        /// The sidecar checks still to make (GH #344 stage 3), per unit: the state
        /// a rewind into this generation finds.
        std::vector<DeferredCheck>       checks;
    };
    static constexpr size_t ATTACH_CACHE_MAX = 4;
    std::deque<Attachment> attach_cache;
    void cache_push_current();
    void cache_erase(uint64_t generation);
    const Attachment* cache_find(uint64_t generation) const;

    /// Back's markers: `(first trace sequence number, generation)`.
    std::vector<std::pair<uint64_t, uint64_t>> trace_gens;
    uint64_t trace_gen_initial = 0;
    void     note_generation(uint64_t generation);
    uint64_t generation_of_seq(uint64_t seq) const;

    /// Lifetime transitions found by `recheck()`, announced to listeners once it
    /// has finished.
    std::vector<std::string> pending_log;
    uint64_t begin_generation();
    void recheck();
    void recheck_pending();   ///< recheck()'s work, without the call-stack sync after it
    /// The source map readers see: null while the user's is stale.
    const SourceMap* live_sources() const {
        return user_sources_stale ? nullptr : &source_map;
    }
    /// Drop the stores a program's sidecars filled, never the user's.
    void drop_sidecars(const std::string& why);
    /// A source map's identity against the machine as it is now: the one place
    /// that builds BOTH readers, so a z88dk byte check and an SLD hash are judged
    /// the same way at the hand load, the sidecar attach and every landing. The
    /// logical reader is `Mmu::peek`; the space reader goes through `Debugger::peek`
    /// (a `Page` is read whatever the MMU maps over it; any other space is
    /// unreadable, so a byte check in one fails).
    std::optional<bool> verify_identity(const SourceMap& map) const;
    /// `verify_identity()` on a facade over a target (no machine): the target's code against
    /// the program file named by `remote_program` (when it is a NEX) and the map's own
    /// binary identity. Fills `remote_detail`.
    std::optional<bool> remote_identity(const SourceMap& map) const;
    /// The program file the last non-local `load_program_sidecars()` named; empty = none.
    std::string remote_program;
    /// What the last `remote_identity()` found: the first difference when it said false,
    /// what matched (and what was not compared) when true, the reasons when it compared
    /// nothing.
    mutable std::string remote_detail;
    /// The refusal text of a false verdict: `local` on the local machine, the target's
    /// words (with `remote_detail`) otherwise.
    std::string mismatch_reason(const char* local) const;
    /// The suffix an attach line carries on a non-local facade for `identity`.
    std::string remote_note(std::optional<bool> identity) const;
    /// Why a non-local facade cannot place or judge sources now: the target reports no
    /// registers (no debuggee, or a lost link). Empty when it can, and always on a local one.
    std::string remote_no_debuggee() const;
    /// One unit of `map`'s identity (see `DeferredCheck`), through the same two readers,
    /// except that a unit may also be `DivMmcRam{b}` (a dot command's, GH #351; its map
    /// is never judged whole, so `verify_identity()` does not read that space).
    std::optional<bool> verify_identity_unit(const SourceMap& map, FetchSource unit) const;
    /// The machine this backend describes was reset or replaced: both the
    /// hook `DebugState` calls and the re-application after a cold boot
    /// end here. Reconciles the stop evidence and marks the landing.
    void machine_replaced();

    /// SES-04 — what a `Stop` action does here. Held by the backend, set by the
    /// loop owner. `Pause` is the Qt default; a headless loop owner sets
    /// `ExitNonZero` when B3 wires it.
    StopPolicy stop_policy = StopPolicy::Pause;

    /// CTL-11 — the per-incident acknowledgment of a corrupt machine. The same
    /// pure policy object the Qt gate uses, moved DOWN here so a remote client
    /// and a script are gated by the same state the modal is.
    ResumeGuard guard;

    // ── CTL-13's pause_reason ────────────────────────────────────────────────
    //
    // Nothing in the tree records WHY the machine stopped: `DebugState::pause()`
    // clears the step mode and the hot loop consumes the data-breakpoint latch
    // in the same breath as the pause (`pause(); set_data_bp_hit(false);`), so
    // the evidence is gone before any backend call can look at it. The backend
    // therefore latches the reason for the stops IT causes, and `state()`
    // derives the rest from what is still readable (see `Debugger::state()`).
    //
    // `armed_reason` is the reason the LAST resume-family verb will produce when
    // the machine next stops; `armed_target` is that verb's target address,
    // where it has one. Both are re-armed by every control verb.
    PauseReason::Kind armed_reason = PauseReason::Kind::None;
    ClientId          armed_by     = CLIENT_NONE;
    uint16_t          armed_target = 0;
    bool              has_target   = false;
    /// The transient subscription that IS the target, where there is one —
    /// `inspect.h`'s `RunTo`: "`id` names the transient subscription where there
    /// was one" (GH #276 B5: `state()` never filled it).
    EventId           armed_target_id = EVENT_NONE;
    /// GH #423 - every address of a run-to-source-line (a line compiled to
    /// several places stops at any of them); empty for the single-address verbs.
    std::vector<uint16_t> armed_targets;

    /// SES-01 pause ownership (GH #280 N1, owner decision 2026-10-01: "the
    /// pause should belong to the one remaining"). The client whose pause the
    /// machine has been held in while OTHER clients single-stepped it: a
    /// `step_into()` on a paused machine makes the stepper the reported owner
    /// (`Step`, by: stepper) but must not erase who paused it, because the
    /// stepper's detach hands the pause back to that client. Set only by
    /// `step_into()`; cleared by every other control verb through `arm()` — a
    /// run, a run-to or a new pause ends the stretch it describes.
    ClientId          pause_origin = CLIENT_NONE;

    // ── Convenience ─────────────────────────────────────────────────────────

    /// Local facade only (callers are guarded).
    DebugState&       ds()       { return emu->debug_state(); }
    const DebugState& ds() const { return emu->debug_state(); }

    /// Arm the reason the next stop will report. Called by every control verb,
    /// including `run()` (which arms `None`: a stop after a free run is
    /// explained by the machine, not by the verb).
    void arm(PauseReason::Kind kind, ClientId by) {
        armed_reason = kind;
        armed_by     = by;
        has_target   = false;
        armed_target = 0;
        armed_target_id = EVENT_NONE;
        armed_targets.clear();
        pause_origin    = CLIENT_NONE;
        // GH #276 B2 — the event-stop latch describes the stop the machine is
        // LEAVING, and every control verb calls this. Clearing it here rather
        // than at each verb is the same argument `DebugState::unpause_()` makes
        // for the step-off arm: one place, so a verb added later cannot forget.
        event_stop_latched = false;
        event_stop         = PauseReason{};
        remote_other_stop  = false;
        events.clear_hits();
    }

    void arm_target(PauseReason::Kind kind, ClientId by, uint16_t addr,
                    EventId target_id) {
        arm(kind, by);
        armed_target    = addr;
        has_target      = true;
        armed_target_id = target_id;
    }

    /// §4.2a — the one mutation log line, emitted by the BACKEND for every
    /// client's write. `what` is the target ("mem cpu:0x8000", "reg PC",
    /// "nextreg 0x15"), already formatted by the caller.
    void log_mutate(ClientId by, const std::string& what,
                    long long old_value, long long new_value);

    /// The same, when the old value is not known (the target does not report the register: `?` for "old").
    void log_mutate_old_unknown(ClientId by, const std::string& what, long long new_value);

    /// The same, for a write whose "old -> new" is not one value (a block poke,
    /// a pattern-RAM run). `detail` completes the line after the target.
    void log_mutate_range(ClientId by, const std::string& what,
                          const std::string& detail);

    /// §4.2a's rewind wall, the recording half: a debugger change of guest state
    /// a replay would not reproduce — every §4.2a write, `port_in`, input
    /// injection, a soft reset, an in-place state load — records the current
    /// cycle on the rewind slot a replay to it would start from;
    /// `Emulator::step_back()` / `rewind_to_cycle()` then refuse a replay that
    /// would cross it (`RewindBuffer::replay_crosses_mutation()`).
    void note_mutation();

    /// Tell every client WHY a rewind verb was refused (a benign refusal:
    /// RefusedRzx / RefusedUnavailable), as one SES-06 warning:
    /// `REWIND REFUSED: <verb> refused: <reason>. See the user guide: …`. The
    /// `Result` alone cannot say which of its causes it was; this line can, and
    /// the Qt debugger shows it in its status bar.
    void explain_rewind_refusal(ClientId by, const std::string& verb, const std::string& reason);

    /// ST-03 / CTL-09 / CTL-10 — the target-independent refusals (RZX, an empty
    /// ring), or `Ok`. ONE predicate: `rewind_blocked()` greys the control with it
    /// and both rewind verbs gate on it. The target-dependent ones — no trace
    /// entry, a replay crossing a debugger change (§4.2a) — come from the
    /// `Emulator` when the verb runs.
    Result rewind_refusal() const;

    // ── B2 (§4.3 CAP-EVT) — the event machinery ─────────────────────────────

    /// THE subscription table, the 512-entry latch ring and the INS-17 delivery
    /// history. Held HERE and not on `DebugState` so the closures
    /// (`Condition`, `Handler`) and the `std::vector<Subscription>` stay inside
    /// `jnext_debug`; `DebugState` holds only a POINTER to it, which is what the
    /// eight `Mmu` sites reach through.
    EventTable events;

    // §4.3 `Paused{matched[]}` lives on `events` (`EventTable::hits()`), NOT
    // here: it is delivery state, and a member of this PRIVATE nested struct is
    // observable by nothing, which is how B2's "a nested raise_host_event()
    // clears the outer boundary's list" defect reached review with 744 green
    // rows. B3 reads `events.hits()` for its `Paused` push.

    /// CTL-13 — the `pause_reason` a subscription's `Stop` produced. The FIRST
    /// Stop of the boundary wins; `events.hits()` carries the rest.
    PauseReason event_stop;
    bool        event_stop_latched = false;
    /// `DebugState::resume_generation()` at the moment the latch was written (a
    /// non-local facade: `remote_resume_gen`). `state()` ignores a latch whose
    /// generation has moved, see there.
    uint64_t    event_stop_gen = 0;

    // ── Non-local facade only (TGT-05, epic #486 R2.2/R2.3) ─────────────────
    //
    // A facade over a `Target` has no `DebugState`, so the pieces of it that the stop
    // machinery needs live here. `service_target_stops()` turns the target's `TargetStop`s
    // into the SAME delivery a local stop gets (`deliver_to_subscribers()`), so
    // conditions, handlers, `once`, `Log`, hit records and `Paused{matched[]}` are the
    // local code, not a second copy. `reconcile_remote()` mirrors the subscription table
    // into the target's own breakpoints and watchpoints.

    /// The number of resumes this facade has made, `DebugState::resume_generation()`'s
    /// twin: a latch written under an older value describes a stop the machine has left.
    uint64_t    remote_resume_gen = 0;
    /// The last `Other` stop (`TargetStop::Why::Other`): "a stop that is nobody's verb of
    /// mine", with the remote's own words. Valid while `remote_other_gen` is current.
    bool        remote_other_stop = false;
    uint64_t    remote_other_gen  = 0;
    std::string remote_stop_text;

    /// The step verb a non-local facade has in flight (TGT-06, epic #486 R2.4): a remote has no
    /// instruction step, so Single Step, Step Over, Step Out and Run to Cursor are a CMD_CONTINUE
    /// with TEMPORARY breakpoints (`remote_temps`) at the places the instruction can land
    /// (`step_successors()`). Every remote resume the facade makes sends `remote_temps`; a stop
    /// (`apply_stop()`) and `pause()` clear both.
    enum class RemoteVerb : uint8_t { None, Into, Over, Out, RunTo, Source };
    RemoteVerb  remote_verb = RemoteVerb::None;
    Temporaries remote_temps;
    /// Step Out's loop: the SP it was armed at, and what the last iteration stepped (`step_out_returned()`).
    uint16_t    out_armed_sp = 0;
    uint16_t    out_prev_sp  = 0;
    uint8_t     out_prev_op  = 0;
    uint8_t     out_prev_op2 = 0;
    /// Step Out by return address (R3.4): the slot S of the innermost frame's return address, the word W a RET
    /// would pop from it, and the read watch on S held for the step (borrowed when a user watch has the same tuple).
    bool        out_by_return = false;
    uint16_t    out_slot = 0, out_ret = 0;
    bool        out_watch_on = false, out_watch_borrowed = false;
    uint32_t    out_watch_h = 0;
    /// Remove the step's watch (unless borrowed) and leave by-return mode: a hand-over to the loop, or the end.
    void out_release();
    /// A stop by the step's watch (a read of S or S+1) or at W while by-return: done, resumed again, or handed over.
    void out_by_return_stop(bool at_watch);
    /// The temporaries for one instruction: its successors in the `kind` sense. False when the
    /// successors cannot be known; `why` then says why (user-facing).
    /// The two gates every non-local step verb runs (capability, then not running).
    Result remote_gate(Capability c) const;
    bool remote_successors(StepKind kind, Temporaries& out, std::string& why);
    /// One Step Out iteration: record the instruction at PC and resume to its successors.
    /// False (nothing sent) when its successors cannot be known or the resume failed.
    bool remote_out_iteration(std::string& why);
    /// `step_into()` of a non-local facade (synchronous, bounded by the target's response timeout).
    Result remote_step_into(ClientId by);

    // ── R3.3 (epic #486): source line stepping on a target, by legs ──────────
    /// `source_step()` of a non-local facade: synchronous, a loop of CMD_CONTINUE legs between the
    /// addresses where the step could end (`debugger_source_remote.cpp`). `RemoteVerb::Source`.
    Result remote_source_step(ClientId by, Debugger::SourceStep kind);
    /// `run_to_source_line()` of a non-local facade: asynchronous, the line's starts as transient
    /// page-qualified breakpoints.
    Result remote_run_to_source_line(ClientId by, const std::string& file_line);
    /// What the current leg holds, for `service_target_stops()`: the addresses a stop is the leg's
    /// own at (the step's temporaries and its CMD 40 breakpoints), and the range of its read watch.
    std::vector<uint16_t> src_leg_stops;
    bool                  src_watch_on = false;
    bool                  src_watch_write = false;   // the watch also reports writes (a stored copy of a return address)
    uint16_t              src_watch_lo = 0, src_watch_hi = 0;
    /// A stop the leg owns, recorded by `service_target_stops()` for the engine to judge.
    bool       src_landed = false;
    TargetStop src_stop;

    // ── R3.4: the call stack of a target, rebuilt from its stack at each stop ─
    /// `Debugger::call_stack()` of a non-local facade: the walk of `walk_stack()` over the target's
    /// stack and code, at most once per (resume, revision). While the target runs: the last stop's
    /// frames. Without `Memory`: empty.
    const std::vector<CallFrame>& remote_call_stack();
    StackWalkInput walk_input();
    std::optional<CallFrame> remote_innermost_frame();
    std::vector<CallFrame> rcs_frames;
    bool                   rcs_valid = false;
    uint64_t               rcs_gen = 0, rcs_rev = 0;

    /// What the target holds for this facade: one object per DISTINCT key, whatever
    /// number of subscriptions share it. A full-range watch is two target watches under
    /// one key (a DZRP size is 16 bits).
    using BpKey = std::pair<uint16_t, uint16_t>;                          // addr, page
    using WpKey = std::tuple<uint16_t, uint16_t, uint16_t, uint8_t>;      // lo, hi, page, access
    std::map<BpKey, uint32_t>              remote_bps;
    std::map<WpKey, std::vector<uint32_t>> remote_wps;
    /// The status of the last add the target refused or failed, `Ok` when none did
    /// since `reconcile_remote()` last started: `subscribe()` reads it.
    Result remote_last_fail = Result::Ok;
    /// Diff the live Execute and Mem entries against `remote_bps` / `remote_wps`:
    /// add what is missing, remove what is extra. Called by `gates_changed()`, which
    /// every table change ends with, so it is the WHOLE remote mirror.
    void reconcile_remote();
    /// `pump()`'s stop step: consume the target's pending stops.
    void service_target_stops();

    /// Re-entrancy guard for the drain: a `Handler` may `subscribe()`,
    /// `unsubscribe()` (its own id included) or `raise_host_event()`, and the
    /// drain is walking the table when it does.
    bool draining    = false;
    bool gates_dirty = false;

    /// Publish the `EventTable`'s cached state into every hot-path gate: the
    /// MMU slot masks, the port flag, the `Execute`/`Cycle` arms and the two
    /// per-engine Copper/DMA flags. THE ONE FUNCTION EVERY TABLE CHANGE ENDS
    /// WITH — a change that forgets it leaves a subscription that can never fire.
    void gates_changed();

    /// GH #532 -- the audio tap is on while the log is requested OR a live
    /// `AudioWrite` subscription exists; GH #538 adds a running .psg recording.
    /// Computed here, never per write.
    void publish_audio_tap() {
        if (!emu) return;
        emu->set_audio_tap(&audio_sink, audio_log_derived || events.has_kind(EventKind::AudioWrite) ||
                                           psg != nullptr);
    }
    /// Latch one decoded audio write for the live `AudioWrite` subscriptions.
    void latch_audio_write(const AudioLogEntry& e);

    /// The boundary drain and the pre-instruction `Execute` gate — the two
    /// things the hot loop calls, through the `std::function`s `DebugState`
    /// holds. Both return true iff a `Stop` fired.
    bool drain_boundary();
    bool execute_gate(uint16_t pc);

    /// Turn one latch-ring entry into the `Event` §4.3 specifies.
    Event build_event(const LatchEntry& le) const;

    /// Match one event against every live subscription, run the accepted ones'
    /// conditions and handlers, and collect the verdicts. `stop` is OR-ed, never
    /// assigned, because one boundary may carry several events.
    void deliver_to_subscribers(Event& ev, bool& stop, ClientId raiser);

    /// What a `Stop` does besides pausing: drop the transient subscriptions
    /// (§4.3, "auto-removed at the next stop"), and — for a stop an `Action::Stop`
    /// caused — apply SES-04's stop policy.
    ///
    /// `from_event` IS THE WHOLE DIFFERENCE, and it is a parameter rather than a
    /// second function because both arms must stay visibly next to each other.
    /// SES-04 is about "what a `Stop` ACTION does in this frontend": a
    /// subscription's `Stop` under `StopPolicy::ExitNonZero` is a logged event
    /// plus a non-zero exit request, whereas an explicit `Debugger::pause()` —
    /// which also passes through here, and is also a stop — is a client asking
    /// for the machine to hold still and must NEVER request an exit. A single
    /// unparameterised `apply_stop()` would give one of the two the other's
    /// behaviour, which is exactly the shape of B2's three sibling-divergence
    /// findings.
    void apply_stop(bool from_event);

    /// Latch CTL-13's reason for this stop.
    void note_event_stop(const Event& ev);

    /// The SES-06 line an `Action::Log` emits.
    std::string log_line_for(const Event& ev) const;

    /// CTL-02/03/…/11 — may the machine execute? `RefusedCorrupt` while a
    /// failed rewind's incident is unacknowledged. The choke point every
    /// resume-family verb passes through, which is what
    /// `DebuggerManager::confirm_resume_if_corrupt()` is in the Qt layer — the
    /// difference being that here it refuses instead of asking, and the asking
    /// stays in Qt (§4.1 CTL-11).
    Result execute_gate() const;

    /// GH #423 - the pause a run-to makes to take its target. On a RUNNING
    /// machine the caller's earlier transient targets go first (its previous
    /// Run to Here would otherwise stop the machine at the old target); another
    /// client's stay. A paused machine already dropped its own at the stop.
    void retarget_pause(ClientId by) {
        if (ds().paused()) return;
        if (events.clear_transient(by)) gates_changed();
        ds().pause();
    }

    // ── B3 (§4.8 CAP-SES) — the session ─────────────────────────────────────

    /// One attached client. SES-01's `ClientInfo` plus everything the backend
    /// keeps PER CLIENT so a CTL-12 cold boot cannot lose it: the listener, the
    /// SES-05 live-raster request, and (B4) its bookmarks.
    ///
    /// A `std::vector` with STABLE IDS AND TOMBSTONES, the same shape
    /// `EventTable` uses and for the same reason: `detach()` may be called from
    /// a listener callback that the fan-out loop is walking, and an erase there
    /// invalidates the iterator. `compact_clients()` at the outer boundary does
    /// the removal, exactly as `EventTable::compact()` does.
    /// CAP-03 (B4) — one named, in-memory snapshot. Tagged with what a
    /// restore must match: the machine TYPE and the snapshot WIDTH at save
    /// time (§4.5: a mismatch is refused BEFORE `load_state` runs, never left
    /// to the sentinel check, which would latch corruption).
    struct Bookmark {
        std::string          name;
        std::vector<uint8_t> bytes;    ///< `serialise_machine()` output; its size IS the width
        MachineType          type = MachineType::ZX48K;
    };

    /// §4.5 CAP-03 — "bound: 8 per client (RefusedUnavailable beyond it,
    /// oldest never evicted silently)".
    static constexpr size_t kMaxBookmarks = 8;

    struct Client {
        ClientId   id = CLIENT_NONE;
        ClientInfo info;
        Listener*  listener    = nullptr;
        bool       live_raster = false;
        bool       call_stack  = false;   ///< GH #434 F-B: this client asked for call-stack tracking
        bool       audio_scope = false;   ///< GH #536: this client asked for the mixer source tap
        bool       audio_log   = false;   ///< GH #531: this client asked for the audio write log
        bool       detached    = false;   ///< tombstone
        /// CAP-03 — this client's bookmarks, in save order (a re-save of a name
        /// keeps its place). HERE, on the client row, because §4.5 makes them
        /// per client and they die with its detach; and on `Impl`, not the
        /// `Emulator`, which is what makes them survive a CTL-12 `Hard`
        /// reconstruct with nothing to re-apply. They are freed with the row
        /// when `compact_clients()` erases it.
        std::vector<Bookmark> bookmarks;
    };

    std::vector<Client> clients;
    ClientId            next_client_id = 1;
    /// Source-breakpoint group ids (E23-09); never reused in a run, like
    /// `EventId`.
    GroupId             next_group_id = 1;

    /// Live client lookup. Null for an unknown or detached id — which is what
    /// makes `RefusedUnavailable` (benign, "no such client") the answer rather
    /// than a crash.
    Client*       find_client(ClientId cid);
    const Client* find_client(ClientId cid) const;
    /// An id `attach()` issued and `detach()` has since taken back — a client
    /// whose per-client records must not be (re)created (GH #276 B5).
    bool          client_gone(ClientId cid) const;

    /// Re-derive `DebugState::clients_attached()` and the ORed `live_raster`
    /// from the client list. THE ONE function every attach / detach / listener /
    /// live-raster change ends with, for the same reason `gates_changed()` is
    /// one function: a change that forgets it leaves the machine armed for a
    /// client that has gone, or unarmed for one that has arrived.
    void clients_changed();
    /// A non-local facade keeps the two bits `clients_changed()` derives here, because
    /// there is no `DebugState` to publish them into.
    bool remote_attached    = false;
    bool remote_live_raster = false;
    /// Is the machine paused? The local `DebugState`'s flag, or the target's.
    bool paused_now() const { return emu ? ds().paused() : target.run_state().paused; }

    /// THE ONE WRITER of the call-stack tracker's state (GH #434 F-B, OD-2). A function of the
    /// client list and the live source map, like `clients_changed()`: on while some live client
    /// asked for it, or while the live source map has C variable records and a live NON-OBSERVER
    /// client is attached (the Qt emulator window's permanent observer does not count). It reads
    /// `clients` and `live_sources()` directly, never `recheck()` or `ds().clients_attached()`
    /// (a replay guard clears that one temporarily), so it cannot recurse. Called wherever an
    /// input changes: a request, an attach or detach, `recheck()`, a source map loaded or
    /// cleared, the program sidecars, a reconstruct. `CallStack::set_enabled()` empties the
    /// tracker only on a change.
    /// The tracker is written only when the derived state CHANGES (`call_stack_derived`), or
    /// with `force` and the state on (a reconstruct may have replaced the machine, whose own state is off): a
    /// panel that switched the tracker directly on the `Emulator` (pre-package Q, CTL-12-55) is
    /// not undone by an attach, a detach or an in-place landing that changes nothing derived.
    void sync_call_stack(bool force = false);
    bool call_stack_derived = false;

    /// THE ONE WRITER of the mixer source tap's install (GH #536, the `sync_call_stack` shape): on while
    /// some live client (observers included) asked for it and the machine is not `--silent`. Off to on
    /// makes a fresh tap (`written` restarts at 0), on to off frees it; it always ends by installing the
    /// result on the Emulator, which `force` repeats for a machine a reconstruct has just rebuilt (the
    /// new machine holds no tap, and its first partial sample is dropped by the tap's sync rule).
    /// Called from `clients_changed()`, `set_audio_scope_enabled()`, the reconstruct and the destructor.
    void sync_audio_scope(bool force = false);
    std::unique_ptr<AudioSourceTap> scope_tap;
    bool audio_scope_derived = false;   ///< a scope is asked (NOT "a tap is installed": the stems install it too)
    /// GH #539 -- the per-source WAV stems: a recording, not a view request, so no client row holds it.
    /// While it runs the tap is installed with `scope_tap->stems` pointing at its AudioStemTap.
    std::unique_ptr<StemRecorder> stems;
    // -----------------------------------------------------------------------
    // GH #531 -- INS-23, the audio write log.
    //
    // The ring exists only while some live client (observers included) asks for the
    // log; `sync_audio_log()` is its ONE writer, in the `sync_call_stack()` shape: a
    // function of the client list, run from `clients_changed()`, the request verb and
    // the re-application after a machine rebuild. `audio_next_seq` is never reset in a
    // run. The core delivers through `audio_sink`, installed on the Emulator.
    // -----------------------------------------------------------------------
    struct AudioLogSink final : AudioTapSink {
        Impl& impl;
        explicit AudioLogSink(Impl& i) : impl(i) {}
        void audio_record(const AudioLogEntry& e) override;
        void audio_rewind_landing(const AudioLogEntry& e) override;
    };
    AudioLogSink audio_sink{*this};
    std::vector<AudioLogEntry> audio_ring;       ///< empty while the log is off
    size_t   audio_head = 0;                     ///< index of the oldest entry
    size_t   audio_count = 0;
    size_t   audio_capacity = AUDIO_LOG_DEFAULT_ENTRIES;   ///< for the next allocation
    uint64_t audio_next_seq = 1;
    bool     audio_log_derived = false;
    /// GH #538 -- the running .psg recording (INS-24), the tap's third consumer; null when
    /// none. Fed by `audio_sink` BEFORE the ring test, so it needs no log.
    std::unique_ptr<PsgRecorder> psg;
    AudioLogEntry&       audio_at(size_t i);     ///< the i-th oldest
    const AudioLogEntry& audio_at(size_t i) const;
    void audio_push(const AudioLogEntry& e);
    /// With `force` and the log on (a reconstruct replaced the machine) it also
    /// appends a `Reset` marker and re-installs the sink.
    void sync_audio_log(bool force = false);

    /// Drop the tombstones. Called only where no fan-out loop is walking the
    /// vector.
    void compact_clients();

    /// Re-entrancy guard for the listener fan-out: a `Listener` may `detach()`
    /// (a crashed remote's server does exactly that), and the fan-out is walking
    /// the vector when it does.
    bool notifying = false;

    // ── SES-02, the fan-out ─────────────────────────────────────────────────
    //
    // ONE function per notification, each walking the live clients. They are the
    // only writers of a `Listener*`, so "does every client get it" is a property
    // of one loop rather than of every call site.

    void notify_paused(const PausedInfo& info);
    void notify_resumed(ClientId by);
    void notify_reset(ResetKind kind);
    void notify_frame_ended(uint32_t frame);
    void notify_subscriptions_changed(EventKindMask kinds);
    void notify_exit_requested(int code);
    void notify_log(LogLevel level, const std::string& text);

    /// SES-02/SES-03 — the ONE place a `Paused` / `Resumed` / `FrameEnded` /
    /// `SubscriptionsChanged` push is decided, from the machine's own state.
    ///
    /// EDGE DETECTION IN ONE OWNER, not a push at each transition site. There
    /// are seven ways out of paused and a dozen into it (`DebugState::pause()`
    /// from the hot loop, from a control verb, from the magic hook, from a
    /// subscription's `Stop`), and a push at each is the "two lists" failure
    /// that B2's nine blocking items were three instances of. Instead this
    /// compares `paused()` + `resume_generation()` + the frame tag + the
    /// subscription revision against what was last pushed, and is called from
    /// `pump()` — the slot §4.8 SES-03 specifies ("a stop in this tick's frames
    /// is notified in this tick's pump").
    ///
    /// `Reset` is NOT here: CTL-12 rule 4 requires it to reach every listener
    /// BEFORE the verb returns, so it is pushed synchronously by the verb.
    void sync_notifications();

    bool     last_paused      = false;
    uint64_t last_resume_gen  = 0;
    /// `Emulator::current_frame_cycle()` at the last pump — the start of the frame
    /// the machine is in or about to begin. It moves forward exactly when a frame
    /// ends and backward on a rewind. (GH #278: the frame COUNTER cannot be the
    /// signal — the first frame run again after a rewind is already counted, so
    /// the counter does not move when it ends.)
    uint64_t last_frame_cycle = 0;
    uint64_t last_subs_rev    = 0;
    bool     notif_primed     = false;

    /// Build the `PausedInfo` for the machine's current stop: `state()`'s
    /// reason, plus §4.3's `matched[]` from `EventTable::hits()`.
    PausedInfo paused_info() const;

    // ── SES-03, the services ────────────────────────────────────────────────

    std::vector<Service*> services;

    /// Does any registered service have a connected peer? `ServiceHint`'s
    /// `remote_attached`, and the SES-04 override's condition.
    bool any_peer_connected() const;

    /// SES-04 — what a `Stop` ACTION does right now, override included.
    ///
    /// SEPARATE FROM `stop_policy()`, which returns what the loop owner SET.
    /// `ExitNonZero` becomes `Pause` while a remote is connected (§4.8 SES-04,
    /// owner decision §1.3 item 11: "a client blocked on `run` must get its stop
    /// reply"), and a setting that reads back as something other than what was
    /// written is a trap for the loop owner that wrote it. So the stored value
    /// round-trips and the override lives here, in the one place the policy is
    /// CONSUMED.
    StopPolicy effective_stop_policy() const;

    /// The exit code an `ExitNonZero` stop requests with no script to name one:
    /// **3** (owner decision, architecture §1.3 item 10 — never 2, which both
    /// harnesses use for a harness fault; 1 stays "jnext could not run"). A
    /// script's explicit `exit <code>` is package S's to supply.
    static constexpr int kStopExitCode = 3;

    // ── SES-07, the loop driver, and the CTL-12 reconstruct ─────────────────

    LoopDriver driver;

    /// CTL-12 rule 2 / CTL-15 — the ENABLE FLAGS a client set through a backend
    /// verb, kept OUTSIDE the `Emulator` so a reconstruct cannot lose them:
    /// the trace (INS-13) and `--persistent-breakpoints` (§4.1). Call-stack
    /// tracking (INS-12) is no longer one of them: each CLIENT's request lives on
    /// its row (`Client::call_stack`), which survives a reconstruct, and
    /// `sync_call_stack()` derives the machine's state from the rows (GH #434).
    /// Each is the machine's own state
    /// (`Emulator::call_stack()`, `trace_log()`, `DebugState::persistent_`),
    /// which `~Emulator()` + placement-new resets to its default; the backend
    /// re-applies its copy on every route that can land a new machine.
    ///
    /// EMPTY UNTIL A CLIENT SETS IT, and only a set value is re-applied: a
    /// machine nobody configured through the backend comes back with the
    /// `Emulator`'s own defaults (and `persistent_` with what the CONFIG says,
    /// which `init()` latches). The backend re-applies its record of what a
    /// client ASKED FOR; it never reads the dead machine — which is why the guest
    /// path (`on_cold_boot_done()`, after the machine is already gone) can do it
    /// too.
    ///
    /// NOT CAPTURED: the Qt panels still switch the trace directly on the
    /// `Emulator` until package Q makes them clients, so those writes are not
    /// client intent and a cold boot resets them exactly as it always has
    /// (`emulator_cold_boot()` restores nothing transient). Coverage (INS-20) is
    /// B4's.
    std::optional<bool> want_trace;
    std::optional<bool> want_persistent;

    // ── B4 (§4.2 INS-20) — PC coverage ──────────────────────────────────────
    //
    // THE SET AND ITS SWITCH ARE BOTH BACKEND STATE, not the machine's: the bits
    // live here and the `Emulator` only holds a pointer to them
    // (`DebugState::coverage_sink()`), so a reconstruct loses the pointer and
    // neither the switch nor the bits. `publish_coverage()` is the ONE writer of
    // that pointer from the switch — `coverage_enable()` and the re-application
    // end with it, and `~Debugger()` retires it — so the places it is set can
    // never disagree about what "on" means.
    //
    // Unlike `want_*` above this is a plain `bool`, not an `optional`: coverage
    // exists nowhere but here, so there is no machine default to leave alone —
    // "nobody asked" and "asked for off" are the same state.
    CoverageBits coverage;
    bool         coverage_on = false;
    void publish_coverage() { ds().set_coverage_sink(coverage_on ? &coverage : nullptr); }

    // ── GH #388 (E23-25, INS-21) - memory coverage ──────────────────────────
    //
    // Same arrangement as INS-20 above: the set and its switch are BACKEND
    // state; the machine only holds a pointer (`DebugState::mem_coverage_sink()`).
    // `publish_mem_coverage()` is the ONE writer of that pointer; the enable and
    // the re-application end with it and `~Debugger()` retires it. The set is
    // created on the first enable and kept (an off clears it, not frees it).
    std::unique_ptr<jnext::dbg::MemCoverage> mem_cov;
    bool                                     mem_cov_on = false;
    void publish_mem_coverage() {
        ds().set_mem_coverage_sink(mem_cov_on ? mem_cov.get() : nullptr);
    }

    // ── B4 (§4.5 CAP-01) — deferred screenshots ─────────────────────────────
    //
    // "Deferred to the next RENDERED frame, for every frontend, never the stale
    // framebuffer." A capture is queued here and taken by `pump()` — the loop
    // owner's post-frames slot, where the frame it just ran is complete and no
    // command of this pump has touched the machine yet — once the machine has
    // RENDERED a frame after the capture's layer mask was armed
    // (`Emulator::rendered_frames()` moved past `after`).
    //
    // FIFO. The HEAD's `layer_mask` is the one armed on the renderer, and
    // `DebugState::capture_render()` forces the render while anything is queued
    // (`arm_capture_head()`, the ONE writer of both). A capture behind the head
    // with the SAME mask is taken from the same frame; one with a different mask
    // waits for a frame rendered with its own.
    //
    // BACKEND STATE, so it survives a reconstruct; the re-application re-arms
    // the head on the new renderer and re-bases every `after` on the new
    // machine's counter (which restarted at 0).
    struct Capture {
        ClientId         by = CLIENT_NONE;
        std::string      path;
        uint8_t          layer_mask = LAYER_MASK_ALL;
        ScreenshotFormat format     = ScreenshotFormat::Png;
        uint64_t         after      = 0;       ///< taken once rendered_frames() > after
        bool             warned     = false;   ///< the one "deferred while paused" line
    };
    std::vector<Capture> captures;

    /// Captures that FAILED to write since the owning client's last
    /// `flush_captures()`, per client — what that call's `RefusedUnavailable`
    /// reports. A plain vector: a handful of clients at most — which holds only
    /// because a client's entry dies with its detach and none is created for a
    /// client that is gone (GH #276 B5; ids are never reused, so otherwise it
    /// grew with every session that ever failed a capture).
    std::vector<std::pair<ClientId, size_t>> capture_failures;

    /// Publish the queue's head into the machine: the renderer's layer mask
    /// (LAYER_ALL when the queue is empty) and the force-render bit. Called only
    /// when the queue's HEAD changes — never per pump — so a mask a frontend set
    /// for its own reasons is not clobbered on every tick.
    void arm_capture_head();

    /// `pump()`'s capture step: write every capture whose frame has been
    /// rendered, warn once about a capture held up by a paused machine.
    void service_captures();

    /// CTL-12 rule 3's input: the pause IN FORCE before a machine is replaced,
    /// and whose it is. Not a bare bool, because the owner is half of what rule
    /// 3 has to preserve: SES-01's detach releases a pause only if it is THIS
    /// client's, so a re-applied pause that forgot its owner could never be
    /// released by anyone — a crashed DeZog that hard-reset a paused machine
    /// would leave it hung (rows CTL-12-41..47).
    struct PreBoot {
        bool     paused = false;
        ClientId owner  = CLIENT_NONE;   ///< CLIENT_NONE: unowned (Magic, a legacy breakpoint, …)
    };

    /// THE ONE CAPTURE, shared by all three routes that replace the machine:
    /// `reset(Hard)` and `load()` call it before their driver runs, and the
    /// guest path's `on_cold_boot_begin()` calls it before the loop owner
    /// destroys the machine. Reads `state()`, so the owner is whatever
    /// CTL-13's precedence says it is at that instant.
    PreBoot capture_pre_boot() const;

    /// What every route does immediately before the machine it describes goes
    /// away: report that machine's pending edges (`sync_notifications()` —
    /// Paused / Resumed / FrameEnded / SubscriptionsChanged not yet pushed), then
    /// `capture_pre_boot()`. The flush is what lets the re-application re-base
    /// the edge detector on the rebuilt machine without losing a stop, a resume
    /// or a frame the OLD machine produced since the last pump (fix round 1,
    /// SES-02-20/21).
    PreBoot prepare_rebuild();

    /// §5 — "a handler may not drive the machine": a verb that would EXECUTE,
    /// CHANGE THE RUN STATE OF, REWIND, RESTORE, RESET or REPLACE the machine,
    /// called from inside an event delivery → `Unsupported` (logged), else `Ok`.
    /// ONE helper and ONE code for the whole set (fix round 1b; the set, verb by
    /// verb with the reason, is the table in the B3 report and the NEST-* rows).
    ///
    /// A handler runs with the machine stopped at a boundary but with
    /// `Emulator::run_frame()` — or the pre-instruction gate inside it — still
    /// on the stack below it, and the drain walking the latch ring and
    /// accumulating the boundary's `matched[]`. The step verbs and a
    /// `save_state_bytes()` advance would run instructions inside that frame;
    /// the rewind, restore, reset and load verbs replace the state under it and
    /// clear the ring; and the run-state verbs (`pause`, `run`, the `run_to`
    /// family, `step_out`) re-arm the stop evidence — `arm()` clears the latch
    /// and `hits()` the drain is building — which is how a handler would
    /// silently swallow the stop it is part of. A handler stops the machine by
    /// returning `Action::Stop`. The same refusal `pump()` makes, spelled per
    /// verb.
    Result refuse_inside_delivery(const char* verb) const;

    /// ST-01 — is the machine at a frame boundary a save may be taken at? The
    /// ONE predicate `at_frame_boundary()` and every save verb read.
    bool at_boundary() const;

    /// ST-01's frame-boundary rule for the three verbs that save the machine
    /// (`save_state_bytes`, `bookmark_save`, `save_snapshot`): `Ok` at a
    /// boundary; `NotAtFrameBoundary` mid-frame under `RefuseMidFrame`;
    /// `Unsupported` from inside a delivery when an advance would be needed
    /// (§5); otherwise ADVANCE — attributed to `by` in a SES-06 `MUTATE` line —
    /// and `Ok`. `verb` names the caller in the refusal and the log line.
    Result reach_frame_boundary(ClientId by, SaveStateMode mode, const char* verb);

    /// ST-01's serialisation, shared by `save_state_bytes` and `bookmark_save`.
    /// Empty if the measured and written sizes disagree.
    std::vector<uint8_t> serialise_machine();

    /// CTL-02's body without the delivery refusal — see `Debugger::run()`. Its
    /// one other caller is `detach()`'s release of the departing client's pause.
    Result run_verb(ClientId by);

    /// `on_cold_boot_begin()`'s capture, waiting for `on_cold_boot_done()`.
    /// Consumed by `done`; OVERWRITTEN by a second `begin` (last wins); CLEARED
    /// by `reset(Hard)` and `load()`, which land a machine of their own (a
    /// capture that described the machine before THEM is stale); and a detach
    /// of its owner passes the pause it recorded to the same heir SES-01 gives
    /// the live one, or releases it when no arming client remains (GH #280 N1).
    std::optional<PreBoot> pending_boot;

    /// How many times `load()` has run its driver, successful or not (a failed
    /// loader can leave the machine half-replaced). A client that remembers what
    /// the program had in memory (the POK trainers' undo records, GH #381) compares
    /// it to know the program under it was replaced.
    uint64_t program_loads = 0;

    /// GH #428 — advanced by every MUTATE line (log_mutate*) and by every
    /// metadata verb that changes what a panel shows. A paused frontend reads
    /// it (Debugger::state_revision()) to redraw only when something changed.
    uint64_t state_revision = 0;
    void bump_revision() { ++state_revision; }

    /// CTL-12 — re-bind to the machine at `emu`'s address and re-apply
    /// everything the backend owns. Idempotent, and deliberately called whether
    /// or not the machine was actually replaced (see `Debugger::load`).
    ///
    /// `pre` is the pause in force from BEFORE the boot (`capture_pre_boot()`):
    /// CTL-12 rule 3 is "paused stays paused, running stays running", and a
    /// fresh `Emulator` is always running.
    void reapply_after_machine_rebuild(const PreBoot& pre);

    /// CTL-12 `Hard`. On `Impl` rather than as a `Debugger` method because
    /// `Debugger::reset()` owns the `ResetKind` switch (whose missing `default`
    /// is what makes a fourth enumerator a compile error) and dispatches the one
    /// arm that needs the reconstruct here.
    Result reset_hard(ClientId by);
};

/// F2 (INS-07 / CTL-13) — the CURRENT frame's tag.
///
/// `Emulator::frame_num()` is post-incremented at `begin_new_frame`, so during
/// frame K it reads K+1. Every backend answer about "which frame is this" is
/// `frame_num() - 1`: the number the rewind slot for this frame carries, and the
/// number `--delayed-keypress-frames N` lands on. Reading the raw counter makes
/// `on frame N` fire one frame early.
///
/// Before the first `run_frame()` the counter is 0 and there is no previous
/// frame, so the tag is 0 as well — frame 0 is the first frame, as §4.2 INS-07
/// says, and an unsigned wrap to 0xFFFFFFFF is not an answer.
inline uint32_t frame_tag(const Emulator& emu) {
    const uint32_t raw = emu.frame_num();
    return raw > 0 ? raw - 1 : 0;
}

}  // namespace dbg
}  // namespace jnext
