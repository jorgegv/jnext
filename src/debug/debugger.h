#pragma once

// ---------------------------------------------------------------------------
// jnext::dbg::Debugger — the one facade every debugger frontend holds.
//
// Realises §4 of doc/design/DEBUG-SUBSYSTEM-ARCHITECTURE.md in full (§4.1
// CAP-CTL, §4.2 + §4.2a CAP-INS, §4.3 CAP-EVT, §4.4 CAP-TIME, §4.5 CAP-IN /
// CAP-CAP, §4.6 CAP-ST, §4.7 CAP-SYM, §4.8 CAP-SES) for work package B0
// (§10.1). Every declaration carries the CAP id it serves; the full map is
// doc/design/debug-subsystem/b0-cap-traceability.md.
//
// THIS IS THE FROZEN INTERFACE. Its bodies are in `src/debug/debugger*.cpp`. A
// frontend that needs a signature this file lacks files a finding against it
// rather than declaring its own; additions are by owner decision only.
//
// ── FIVE RULES THIS FILE IS THE STATEMENT OF ────────────────────────────────
//
//  1. NO `Emulator*` BELOW A FRONTEND. `Emulator` is forward-declared; nothing
//     in the four published headers, nor in `target.h`, reaches
//     `core/emulator.h`, `src/platform/`, Qt, SDL, `memory/mmu.h`,
//     `video/renderer.h`, `video/palette.h`, `video/timing.h`,
//     `debug/debug_state.h` or `debug/breakpoints.h`. That is
//     the epic, and it is GATED: `test/lint-debug-headers.sh` compiles a
//     one-line translation unit per published header and asserts the forbidden
//     set is absent from its `-M` dependency list (`-M`, not `-MM`: `-MM` omits
//     system headers, which would make the SDL arm dead — the lint's own header
//     explains it at length). It is row 5 of the regression preflight
//     (`lint-debug-headers`).
//
//     §9's `grep -l 'core/emulator.h' src/debugger/*.cpp` is a DIFFERENT gate,
//     for a different package: it greps the Qt panels' sources, and says
//     nothing about these headers. Citing it here was the mistake the B0 review
//     caught — adding `#include "core/emulator.h"` to `inspect.h` compiled
//     clean and nothing in the tree noticed.
//
//  2. EVERY VERB THAT CAN REFUSE SAYS SO. `Result`, or `Expected<T>` when it
//     also yields data. `result.h`'s banner states the rule and the one class
//     of exception — a pure query that cannot refuse — and the
//     "DIRECT-VALUE QUERIES" banner below enumerates that class in full.
//
//  3. EVERY TRANSITION AND EVERY MUTATION IS ATTRIBUTED. §4.1 requires each
//     transition to be broadcast with the originating client id, and §4.2a
//     requires every mutation to be logged `MUTATE <what> <old> -> <new> by
//     <client>`. So a verb that pauses, resumes, steps, resets, loads or writes
//     takes `ClientId by` FIRST. Reads do not. The backend itself passes
//     `CLIENT_NONE`.
//
//  4. NO OWNERSHIP TOKEN, NO ARBITRATION QUEUE. One machine, N clients, "last
//     verb wins" (§4.1). Subscriptions are owned by their creating client and
//     editable only by their owner; everything else any client may do.
//
//  5. NO REENTRANCY. `pump()` is never called from inside `run_frame()`, and a
//     `Handler` (which DOES run inside a delivery, at a boundary, with the
//     machine stopped) may not issue a control verb (§5).
// ---------------------------------------------------------------------------

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "debug/c_value.h"
#include "debug/events.h"
#include "debug/inspect.h"
#include "debug/result.h"
#include "debug/source_map.h"
#include "debug/symbol_table.h"
#include "debug/target.h"
#include "debug/user_annotations.h"

class Emulator;

namespace jnext {
namespace dbg {

// ---------------------------------------------------------------------------
// Session value types — §4.8 CAP-SES
// ---------------------------------------------------------------------------

/// Which frontend a client is (SES-01's `ClientInfo::kind`).
///
/// FIVE consumer enumerators (plus `CommandLine`, GH #548), not six: §1.1 names six consumers, but the sixth
/// — the record/replay recorder — is `#20` folded into the DSL as its WP6
/// (§10.1's `R` row), so it attaches as `Script` rather than as a kind of its
/// own. Plus `Test`, for `debugger_backend_test`'s fake clients: six
/// enumerators total; seven with `CommandLine`.
enum class ClientKind : uint8_t {
    /// The Qt GUI adapter. It is TWO clients (qt-frontend.md §4.1, GH #278
    /// WP4c): a lifetime OBSERVER that owns the user's breakpoints
    /// (`ClientInfo::observer`), and the debugger window, attached while it is
    /// open because that attach arms the machine. SES-01 needs no "last
    /// client" condition: its release rule is per client.
    Gui = 0,
    /// The DZRP server (DeZog, ZX Basic Studio, `tools/cspect_dzrp`).
    Dzrp,
    /// The ZRCP server (DeZog's `zesarux` remote, telnet).
    Zrcp,
    /// The GDB remote-serial-protocol server (`z88dk-gdb`).
    GdbRsp,
    /// The scripting DSL engine, and the #20 recorder it carries.
    Script,
    /// The command line's own client (GH #548 `--debugger` / `--break-at`): it owns
    /// the startup stop, and detaches once the machine has run again after it.
    CommandLine,
    /// A test harness.
    Test,
};

/// Who is attaching (SES-01). `name` is what a log line and a client list show
/// — "DeZog 3.7.4", "Qt GUI", a script's file name.
struct ClientInfo {
    std::string name;
    ClientKind  kind = ClientKind::Test;

    /// REQ-qt-32 (owner-approved 2026-09-29; landed by GH #278 WP4c) — a
    /// NON-ARMING client. It is a client in every other respect: it owns
    /// subscriptions, installs a listener, issues verbs, keeps bookmarks, may
    /// request the live raster, and its `detach()` follows SES-01's rules. But
    /// it counts toward NO arm bit: an attach of one leaves `armed()` and
    /// `attached()` exactly as they were. So its subscriptions fire only while
    /// something ELSE arms the machine — another client's attach,
    /// `--persistent-breakpoints`, a rewind's replay.
    ///
    /// WHY IT EXISTS: SES-01's attach conflated LISTEN with ARM. The Qt GUI's
    /// breakpoints must outlive its window (a closed window keeps them, and
    /// `--persistent-breakpoints` fires them with the window shut), yet the
    /// GUI must not arm the machine while its window is closed — GH #219's
    /// default, pinned by PBPUI-03. An arming owner cannot do both; a
    /// non-arming one can. Set at attach, fixed for the client's life.
    bool observer = false;
};

/// Severity of an SES-06 message. Mirrors the spdlog levels the project already
/// uses, so a frontend can route straight to its own logger.
enum class LogLevel : uint8_t { Trace = 0, Debug, Info, Warn, Error };

/// What a `Stop` action does, in this frontend (SES-04). Set by the LOOP OWNER,
/// never by an adapter.
enum class StopPolicy : uint8_t {
    /// Pause and notify. Qt.
    Pause = 0,
    /// Log the event and request exit with a non-zero code. SDL and
    /// `--headless`: the SDL frontend has no pause path at all, and a headless
    /// run is a CI verdict. Overridden to `Pause` + notify while a remote
    /// client is connected, which is the only way a `--dzrp-port` headless
    /// session can be stepped.
    ExitNonZero,
};

/// How long the loop owner lends its thread to socket I/O in one `pump()`
/// (SES-03).
///
/// HOST SERVICE PARAMETERS, NOT EMULATION SEMANTICS. Nothing in the emulated
/// timeline depends on any of these; changing them changes latency and CPU use
/// and nothing else. `PumpBudget{}` — all zero — is the "never block" form the
/// Qt and SDL loops pass every tick while running.
struct PumpBudget {
    /// Block up to this long waiting for the FIRST complete command. 0 =
    /// poll and return. A headless loop paused with a remote attached passes
    /// ≤50 ms here, which is what turns its busy spin into a `poll()`.
    int max_wait_ms = 0;
    /// While paused, after answering a command, wait up to this long for the
    /// next one and answer it too (~2 ms). A DeZog ZRCP step is ~15 sequential
    /// round trips; at one per tick that is 300 ms.
    int drain_ms = 0;
    /// Hard ceiling on the whole drain (~10 ms).
    int budget_ms = 0;
};

/// What `pump()` tells the loop owner (SES-03).
///
/// ADVISORY. The loop owner MAY shorten its cadence while `paused &&
/// remote_attached`; whether that is needed is measured against real DeZog
/// before it is adopted (§11).
struct ServiceHint {
    bool remote_attached = false;
    bool paused          = false;
};

/// What the backend pushed to a listener when the machine stopped (SES-02).
struct PausedInfo {
    /// The client whose verb or subscription caused it.
    ClientId    by = CLIENT_NONE;
    PauseReason reason;
    uint64_t    cycle = 0;
    uint16_t    pc    = 0;
    /// EVERY subscription that matched at this boundary, transient ones
    /// included. "Temp beats user" is adapter policy over this list.
    std::vector<Hit> matched;
};

/// The session push interface (SES-02).
///
/// SYNCHRONOUS, ON THE EMULATION THREAD, from inside `pump()` or `run_frame()`.
/// An implementation must return promptly and do no UI work — the Qt listener
/// records and acts on its own tick.
///
/// Pure virtual throughout, deliberately: B0 has no bodies, and a silently
/// ignored notification is the failure mode a default empty override invites.
/// Adding a notification later is meant to break every implementer, and
/// `debug_types_check.cpp` gates that per METHOD rather than per class: it
/// declares seven stubs, each overriding six of the seven and omitting a
/// different one, and asserts each is still abstract. `is_abstract<Listener>`
/// alone would not have — giving any single method a default empty body keeps
/// the class abstract and that assert passing.
class Listener {
public:
    virtual ~Listener() = default;

    /// §4.8 `Paused{by, reason, cycle, pc, matched[]}`.
    virtual void on_paused(const PausedInfo& info)                = 0;
    /// §4.8 `Resumed{by}`.
    virtual void on_resumed(ClientId by)                          = 0;
    /// §4.8 `Reset{kind}`. A `Reset{Hard}` is how an adapter whose client is
    /// blocked in a `run` completes that reply — adapter policy, not a pause.
    virtual void on_reset(ResetKind kind)                         = 0;
    /// §4.8 `FrameEnded{frame}`.
    virtual void on_frame_ended(uint32_t frame)                   = 0;
    /// §4.8 `SubscriptionsChanged{kinds}` — the successor of
    /// `BreakpointSet`'s observer contract.
    virtual void on_subscriptions_changed(EventKindMask kinds)    = 0;
    /// §4.8 `ExitRequested{code}` — what a `Stop` becomes under
    /// `StopPolicy::ExitNonZero`.
    virtual void on_exit_requested(int code)                      = 0;
    /// §4.8 `Log{level, text}` — SES-06's sink, including the §4.2a `MUTATE`
    /// lines the backend emits for every client's writes.
    virtual void on_log(LogLevel level, const std::string& text)  = 0;
};

/// What one `Service::service_once()` call achieved.
enum class ServiceStep : uint8_t {
    /// Nothing complete was available within the wait — stop draining.
    Idle = 0,
    /// One complete command was executed and its reply written; there may be
    /// more.
    Serviced,
};

/// A socket adapter `pump()` drives (SES-03, package T).
///
/// The backend owns the DRAIN POLICY (how many commands, for how long); a
/// service owns its wire. It executes each command synchronously against the
/// `Debugger` on the emulation thread — there is no queue the backend inspects,
/// which is what keeps protocol content out of `src/debug/`.
///
/// §4.8/§9 name the type but not its members; this is the minimum shape the
/// §9 pump rows describe ("a queued command chain is drained in one `pump`
/// while paused, `pump(0)` while running services exactly one").
class Service {
public:
    virtual ~Service() = default;

    /// Accept connections, read what is available, and execute AT MOST ONE
    /// complete command, writing its reply. Blocks at most `wait_ms`.
    virtual ServiceStep service_once(int wait_ms) = 0;

    /// Write out queued notifications (a `Paused` turned into a packet). Called
    /// once per `pump()`, after the drain, so a stop in this tick's frames is
    /// notified in this tick.
    virtual void flush_notifications() = 0;

    /// Does this service currently have a connected peer? Feeds
    /// `ServiceHint::remote_attached` and the SES-04 stop-policy override.
    virtual bool peer_connected() const = 0;
};

/// CAP-REX - what an export reports (GH #389): the files it wrote (control files and
/// their `.bin` images, or symbol files), the labels and comments in them, and what
/// the user should know about (a name skipped, a space whose bytes cannot be read).
struct ReReport {
    size_t files = 0;
    size_t labels = 0;
    size_t comments = 0;
    std::vector<std::string> notes;
    std::vector<std::string> paths;   // the files an export put in place, as written (GH #553: output_files)
};

/// The frontend sequences the backend cannot reach (SES-07).
///
/// Both live in `src/platform/`, the layer ABOVE the backend, so the loop owner
/// registers them as closures rather than the backend including them. Neither
/// takes an `EmulatorConfig`: `emulator_frontend_cold_boot()` derives its config
/// from the frontend's own startup config plus live host-side settings, none of
/// which the backend has or should have — so the loop owner closes over it.
struct LoopDriver {
    /// Run the frontend's full cold boot — destroy and placement-new the
    /// `Emulator`, re-run `init()`, re-bind and re-enumerate the host adapters
    /// (`emulator_frontend_cold_boot()` + `ColdBootHooks`). Returns false if the
    /// boot failed. Called SYNCHRONOUSLY inside `pump()`, in the same
    /// post-frames slot, so later commands in the same drain see the new
    /// machine.
    std::function<bool()> cold_boot;

    /// Apply a load file by extension — `emulator_apply_load()`'s dispatch,
    /// the single source of truth for the format table. Returns the loader's
    /// success flag.
    std::function<bool(const std::string& path)> load;
};

// ---------------------------------------------------------------------------
// The facade
// ---------------------------------------------------------------------------

/// The one type a debugger frontend holds (§4 preamble).
///
/// Constructed with an `Emulator&` and living as long as the process: a CTL-12
/// `Hard` reset reconstructs the machine IN PLACE, and the `Debugger` survives
/// it — every client's subscriptions, switches, attach / `live_raster` state,
/// trace / call-stack / coverage enables and the symbol table are kept OUTSIDE
/// `Emulator` precisely so the reconstruct cannot lose them (CTL-12, CTL-15).
// ---------------------------------------------------------------------------
// DIRECT-VALUE QUERIES — the complete exception to "every verb returns a
// `Result`" (`result.h`'s banner). These 67 read live machine state that always
// exists, so they have no refusal case by construction and return their value
// directly. THE LIST IS THE AUDIT: a query not on it must return `Result` or
// `Expected<T>`, and moving one onto it is a claim that it cannot fail. The
// per-bucket counts are there so the total can be checked a line at a time —
// the first cut of this banner said "32" and listed 50, which is exactly the
// failure the list exists to prevent.
//
//   control/session (13): state, magic_breakpoint, armed,
//                     persistent_breakpoints, master_enabled, client_enabled,
//                     probe_execute, attached, live_raster, stop_policy,
//                     at_frame_boundary, rewind_enabled, rewind_range
//   registers/memory (6): registers, mmu_slots, paging_ports, rom_select,
//                     nextreg_peek, nextreg_selected
//   video/audio (26): raster, machine, time, time_epoch, sprites, pattern_ram,
//                     sprite_clip, copper, framebuffer, palette,
//                     palette_priority, active_ula_palette_bank,
//                     ula_screen_regs, clip_window, turbosound_enabled,
//                     ay_mode, stereo_mode, audio_mute_mask, audio_state,
//                     audio_channel_mute_mask, audio_log_enabled,
//                     audio_scope_enabled, stems_recording, ctc_state, dma_state,
//                     psg_recording
//   disasm/trace (11): disassemble, instruction_length, is_call_like,
//                     memory_reader, operand_reader, call_stack, call_stack_enabled,
//                     trace_enabled, trace_recorded, coverage_enabled, coverage
//   model/symbols (8): input_state, subscriptions, events_fired_since, symbols,
//                     lookup, lookup_name, ula_screen_dump, bookmarks
//   target (4):       capabilities, why_unavailable, target_info,
//                     register_validity   (ADDED BY epic #486 R0.1)
//
// Four of those need a word, because "cannot refuse" is doing work:
// `coverage()` returns an all-zero bit set while coverage is off (hence
// `coverage_enabled()` beside it), `bookmarks(cid)` returns an empty list for a
// client id that never saved one, `disassemble()` returns an empty vector for a
// range it cannot read, and `lookup`/`lookup_name` return `std::optional` —
// absence is their answer, not a refusal.
//
// `std::optional` also carries CTL-11's `resume_blocked_by_corruption()` and
// ST-03's `rewind_blocked()`: both ask "would this be refused?", so an empty
// optional is the affirmative answer and a `Result` inside it is the reason.
// They are queries, but about refusal rather than about state, so they are not
// on the list above.
//
// ONE VERB IS IN NEITHER BUCKET, and saying so is the point of a partition:
// SES-03's `pump()` returns a `ServiceHint` directly and is NOT a query at all.
// It drains client commands, may run `LoopDriver::cold_boot` synchronously
// (CTL-12 `Hard`) and fires listener callbacks — it is the loop owner's service
// call, its `ServiceHint` is advisory rather than an answer, and the refusals of
// whatever it drives are reported through those verbs' own `Result`s. So the
// taxonomy is three buckets: refusing verbs (`Result` / `Expected<T>`),
// direct-value queries (above), and `pump()`.
// ---------------------------------------------------------------------------

class Debugger {
public:
    explicit Debugger(Emulator& emu);

    /// TGT-01 - ADDED BY epic #486 R0.1 (owner decision Q1, 2026-11-18), with
    /// the four queries after `state_revision()`: a facade over a machine that
    /// is not an in-process `Emulator`. It is always NON-LOCAL: the verbs that
    /// need the local machine (rewind, trace, coverage, the stop machinery) are
    /// refused with `Result::Unsupported`, and `capabilities()` says which verbs
    /// the facade serves. `target` must outlive the `Debugger`.
    explicit Debugger(Target& target);
    ~Debugger();

    Debugger(const Debugger&)            = delete;
    Debugger& operator=(const Debugger&) = delete;
    Debugger(Debugger&&)                 = delete;
    Debugger& operator=(Debugger&&)      = delete;

    // =======================================================================
    // §4.1 — CAP-CTL, control
    // =======================================================================

    /// CTL-01 — pause at the next instruction boundary. Idempotent. Called from
    /// `pump()`, the machine is already at a boundary.
    Result pause(ClientId by);

    /// CTL-02 — resume. A no-op that still returns `Ok` if already running
    /// (GH #223). The GH #221 step-off arm is the BACKEND's: an adapter never
    /// inserts its own step-off breakpoint. Subject to CTL-11.
    Result run(ClientId by);

    /// CTL-03 — execute exactly one instruction, SYNCHRONOUSLY: frame-loop
    /// aware, and it runs a HALT out rather than stalling on it (GH #207).
    Result step_into(ClientId by);

    /// CTL-04 — over a CALL / RST / DJNZ: a transient `Execute` at the next PC
    /// plus `run()`; anything else behaves as CTL-03. ASYNCHRONOUS — the stop
    /// arrives as a `Paused` push.
    Result step_over(ClientId by);

    /// CTL-05 — run until the return to the current stack depth (GH #203).
    /// ASYNCHRONOUS.
    Result step_out(ClientId by);

    /// CTL-06 — transient `Execute[addr,addr]` plus `run()`. "Run to Here", and
    /// RSP's `i<len>` is `run_to(pc + len)`. `space` (GH #548) is the memory that must
    /// supply the fetch, as `EventFilter::space`; the default is any memory.
    Result run_to(ClientId by, uint16_t addr, MemSpace space = MemSpace::cpu());

    /// CTL-06 for a source line (GH #423): a transient `Execute` group at every
    /// start of `file_line` (`subscribe_source_line`, each member tied to its
    /// memory) plus a run. The stop at any start reports `RunTo` with that
    /// address. Refused, the machine untouched, for no live map or a line with no
    /// code; the gates of run_to() otherwise. ASYNCHRONOUS.
    Result run_to_source_line(ClientId by, const std::string& file_line);

    /// CTL-07 / TIME-03 — run until the master cycle counter reaches
    /// `master_cycle`. The primitive under CTL-08.
    Result run_to_cycle(ClientId by, uint64_t master_cycle);

    /// TIME-03 — run until frame `frame` begins. Forward only; the backward
    /// verb is CTL-10.
    Result run_to_frame(ClientId by, uint32_t frame);

    /// CTL-08 — run to the end of the current frame.
    Result run_to_end_of_frame(ClientId by);

    /// CTL-08 — run to the end of the current scanline.
    Result run_to_end_of_scanline(ClientId by);

    /// CTL-09 / ST-04 — step back `n` instructions. SYNCHRONOUS.
    /// `RefusedRzx` (an RZX is recording or playing), `RefusedUnavailable`
    /// (empty buffer, or a replay to the target that would cross a debugger
    /// change made after its snapshot — §4.2a) and `RefusedCorrupt` are
    /// distinguished.
    Result step_back(ClientId by, uint32_t n);

    /// CTL-10 / ST-04 — rewind to the start of frame `frame`. SYNCHRONOUS, same
    /// refusal set as CTL-09.
    Result rewind_to_frame(ClientId by, uint32_t frame);

    /// CTL-11 — is a resume currently blocked by an unacknowledged corruption?
    /// The `ResumeGuard` policy; the modal stays in Qt, and an unacknowledged
    /// remote gets `RefusedCorrupt` from `run()` / the step verbs.
    std::optional<CorruptionIncident> resume_blocked_by_corruption() const;

    /// CTL-11 — acknowledge the incident identified by `generation`. A later,
    /// fresh incident re-blocks.
    Result acknowledge_corruption(uint64_t generation);

    /// CTL-12 — `Soft` is `Emulator::soft_reset()`, synchronous. `Hard` is the
    /// COLD-BOOT RECONSTRUCT CONTRACT: run the registered `LoopDriver::cold_boot`
    /// synchronously inside `pump()`, re-bind and re-apply every client's
    /// subscriptions / switches / attach / `live_raster` / trace / call-stack /
    /// coverage enables and the symbol table, re-apply the pause if the CALLER
    /// was paused (at PC 0x0000 of `nextboot.rom`), NEVER pause a running
    /// machine (there is no `Reset` pause reason), and deliver `Reset{Hard}` to
    /// every listener before returning. No driver → `RefusedUnavailable`.
    Result reset(ClientId by, ResetKind kind);

    /// CTL-13 — what the machine is doing right now: paused, step mode, why it
    /// stopped, and where. THE most-polled query in the API — a panel refreshes
    /// on it after a `Paused` push, a protocol server turns it into a stop
    /// reply, and a script reads `REASON` from it.
    RunState state() const;

    /// CTL-14 — is the magic breakpoint armed?
    bool magic_breakpoint() const;

    /// CTL-14 — arm or disarm it.
    Result set_magic_breakpoint(bool enabled);

    /// CTL-15 — load a program, routed through `LoopDriver::load`. A load that
    /// reconstructs the machine honours the same contract as CTL-12 `Hard`. No
    /// driver → `RefusedUnavailable`. A paused caller stays paused, at the new
    /// PC.
    Result load(ClientId by, const std::string& path);

    /// How many times a program has been replaced under the clients since this
    /// `Debugger` was built: every `load()` that ran the loop driver (the ZRCP
    /// `smartload`), whether the loader succeeded or not, plus every
    /// `note_program_replaced()` (below): a new DZRP or GDB session, a ZRCP
    /// `load-binary` that landed a byte. A client that keeps bytes it saved from
    /// the old program (the POK undo records) drops them when the count moves. It
    /// does NOT move for plain memory writes once a session is up (`poke()`, DZRP
    /// CMD_WRITE_MEM/BANK, GDB `M`/`X`, ZRCP `write-memory`), so a debugger that
    /// pokes a program into a session already open is not seen. File > Load and a
    /// cold boot do not go through here (the window's `set_emulator()` covers them).
    uint64_t program_loads() const;

    /// A remote client has put a program into memory in a way the backend cannot
    /// see as one load, because the protocol has no load verb: it sends memory
    /// writes. The servers call this where the protocol shows a program is being
    /// replaced: a new DZRP session (CMD_INIT, DeZog loads on connect), a new GDB
    /// session (`load` is `X` packets, indistinguishable from `set var`), and a
    /// ZRCP `load-binary`. Bumps `program_loads()`.
    void note_program_replaced();

    /// §4.1 — is the step machinery live? The hot loop's gate: when it is
    /// false the backend is inert and costs what today's `DebugState::armed()`
    /// costs.
    ///
    /// **`attached || persistent_breakpoints`** — §5's formula — plus two
    /// HOLDS, each lasting exactly as long as the thing it holds: a rewind's
    /// replay (its own loop only, GH #278 WP3) and a magic-breakpoint stop
    /// (while that pause stands, GH #278 WP4c). The magic hook lives on
    /// `Z80Cpu::on_magic_breakpoint` rather than behind the armed gate, so it
    /// fires on an unarmed machine; it arms the machine only so the hot loop
    /// honours its pause at the next instruction boundary, and the resume that
    /// ends the pause releases the hold. So `--magic-breakpoint` alone leaves
    /// `armed()` false until the opcode executes, and false again once the
    /// stop is resumed (settled, Revision 6; the hold replaced the retired
    /// `DebugState::active()` bit, which the hook used to set and only the Qt
    /// debugger window's close ever cleared).
    bool armed() const;

    /// §4.1 — the `--persistent-breakpoints` half of `armed()` (GH #219): keep
    /// subscriptions live with no client attached.
    Result set_persistent_breakpoints(bool enabled);
    bool persistent_breakpoints() const;

    // =======================================================================
    // §4.2 / §4.2a — CAP-INS, inspection and mutation
    //
    // OBSERVATION IS SIDE-EFFECT FREE BY CONTRACT. A read never advances a
    // latch, never fires a watch and never perturbs the machine — F1 (a
    // `peek(Cpu)` sweep in +3 mode leaves `p3_floating_bus_dat_` unchanged) is
    // a backend test row, not an aspiration. INS-05 `port_in` is the one
    // exception and says so.
    //
    // MUTATION IS FIRST-CLASS AND LANDS AT A DELIVERY POINT. From a frontend
    // command the machine is paused at a boundary. From an `Execute` handler the
    // write is seen by the instruction at PC. From every other kind the raising
    // instruction has already completed and the write lands before the next
    // one. Nothing a handler writes can reach the raising instruction or the
    // device cluster that already ran for it. Every mutation is logged
    // `MUTATE <what> <old> -> <new> by <client>` BY THE BACKEND, fires no event,
    // and is refused under RZX.
    // =======================================================================

    /// INS-01 — the whole register file, by value.
    Z80Registers registers() const;

    /// INS-01 / §4.2a — write ONE register. No "set all". For an 8-bit `RegId`
    /// the low byte of `value` is used. `RegId::PC` additionally clears
    /// `halted`.
    Result set_register(ClientId by, RegId reg, uint16_t value);

    /// INS-02 — read `n` bytes from `space` at `addr` into `buf`. Returns the
    /// count read; a short or refused read still reports what it managed.
    /// `InvalidPage` for a `Page` sentinel or an out-of-range page.
    Expected<size_t> peek(MemSpace space, uint32_t addr, size_t n, uint8_t* buf) const;

    /// INS-02 / §4.2a — write `n` bytes. `Cpu` goes through `Mmu::write`
    /// outside any `GuestExecutionScope`: through the LIVE map, OVERLAYS
    /// HONOURED, ROM ignored, per-scanline change logs and the attribute mux
    /// updated, no latch, no event. `Page` addresses the physical page
    /// REGARDLESS of any overlay. `Rom` is `RefusedReadOnly`, as is a ROM-class
    /// page under `Page`.
    Expected<size_t> poke(ClientId by, MemSpace space, uint32_t addr, size_t n,
                          const uint8_t* buf);

    /// INS-03 — the eight slots, each carrying the COMPLETE address of its
    /// backing store (`space` + `space_offset`), so no client composes a
    /// `MemSpace` itself.
    std::array<SlotInfo, 8> mmu_slots() const;

    /// INS-03 / §4.2a — point slot `slot` (0..7) at NR page `page`.
    Result set_mmu_slot(ClientId by, int slot, uint8_t page);

    /// INS-03 — the legacy paging ports as last written.
    PagingPorts paging_ports() const;

    /// INS-03 — the 16 KB ROM image legacy paging SELECTS right now: VHDL
    /// `sram_rom` (zxnext.vhd:2981-3008), with the machine type, port 0x7FFD
    /// bit 4 / 0x1FFD bit 2 and the NR 0x8C alt-ROM lock bits folded in by the
    /// backend (48K: always image 0; +3: two bits; 128K and the Next: one bit).
    /// It is the image slots 0 and 1 map whenever they are ROM-mapped — slot
    /// `s` its half at offset `s * 0x2000`, the same space `SlotInfo::space`
    /// then reports — and it is answered WHETHER OR NOT RAM is paged there now,
    /// which is the one question `SlotInfo::space` cannot answer: a RAM slot's
    /// space is its page. Like `SlotInfo::space`, it names the image BENEATH an
    /// NR 0x8C bit-7 alternate ROM: that is a read overlay (SRAM pages 12-15,
    /// outside `Rom{0..3}`), which `peek(Cpu)` sees and no `Rom{}` does.
    ///
    /// A complete `MemSpace` (kind `Rom`), not an index, for the reason
    /// `SlotInfo::space` is one: no client composes a ROM space itself.
    ///
    /// ADDED BY D (GH #12, owner-approved 2026-09-29) — DZRP 2.2.0's
    /// `CMD_READ_BANK_MEM` bank 0xFF names "the ROM" even while RAM is paged at
    /// 0x0000, and the backend published no way to say which image that is.
    MemSpace rom_select() const;

    /// INS-04 — read a NextREG through its READ path, never a destructive one.
    uint8_t nextreg_peek(uint8_t reg) const;

    /// INS-04 / §4.2a — write a NextREG, running the register's own write
    /// handler synchronously, side effects included. Source `Debugger`, so it
    /// fires no `NextRegWrite` event on itself.
    Result nextreg_write(ClientId by, uint8_t reg, uint8_t value);

    /// INS-04 — the register port 0x243B last selected.
    uint8_t nextreg_selected() const;

    /// INS-05 — dispatch a port READ like a guest `IN`. PERTURBING BY NATURE
    /// (it advances device state), which is why it takes a `by` and why the DSL
    /// declines it.
    Expected<uint8_t> port_in(ClientId by, uint16_t port);

    /// INS-05 / §4.2a — dispatch a port write like a guest `OUT`.
    Result port_out(ClientId by, uint16_t port, uint8_t value);

    /// INS-06 — where the beam is and what the ULA is fetching, computed from
    /// the live `VideoTiming` (GH #22).
    RasterState raster() const;

    /// INS-07 / TIME-01 — the deterministic clock.
    Time time() const;

    /// GH #369 (frozen-interface addition approved by the owner, 2026-11-18, for
    /// exactly this) - the clock's continuity token. `time().tstates_total` only
    /// runs forward by executing; this value changes whenever the machine's time
    /// was moved WITHOUT executing, by ANY client or the frontend: a state
    /// restore (rewind, Step Back, `load_state_bytes()`, a .jns restore), a hard
    /// init (a cold boot's new machine, an in-place snapshot or program load, a
    /// hard reset). A soft reset does not change it. Never repeats a value;
    /// compare for equality only. A client that measures time across stops
    /// (the CPU panel's T-state counter) restarts its count when it moves.
    uint64_t time_epoch() const;

    /// INS-08 — the 128 decoded sprites.
    std::vector<SpriteInfo> sprites() const;

    /// INS-08 — one sprite's raw 5-byte attribute set, exactly as the engine
    /// holds it.
    Expected<std::array<uint8_t, SPRITE_ATTR_BYTES>> sprite_attr_raw(uint8_t idx) const;

    /// INS-08 / §4.2a — write one sprite's raw attributes through the engine's
    /// setter, not as port traffic. `n` must be `SPRITE_ATTR_BYTES`.
    Result set_sprite_attr_raw(ClientId by, uint8_t idx, const uint8_t* bytes, size_t n);

    /// INS-08 — the 16 KB pattern RAM, as a view.
    ConstBytes pattern_ram() const;

    /// INS-08 / §4.2a — write pattern RAM through the engine's setter.
    Result write_pattern_ram(ClientId by, uint16_t addr, const uint8_t* src, size_t n);

    /// INS-08 — one sprite-palette entry, RGB333.
    Expected<uint16_t> sprite_palette_rgb333(int bank, uint8_t index) const;

    /// INS-08 — the sprite clip window, from live layer state.
    ClipWindow sprite_clip() const;

    /// INS-09 — the Copper's PC, run state, mode and instruction RAM.
    CopperState copper() const;

    /// INS-10 — one chip's 16 registers.
    Expected<std::array<uint8_t, AY_REGISTER_COUNT>> ay_registers(int chip) const;

    /// INS-10 — live signals, not cached NextREG shadows.
    bool       turbosound_enabled() const;
    AyChipMode ay_mode() const;
    StereoMode stereo_mode() const;

    /// INS-10 — the host-side mute mask (`AudioMute::*`). Never in a snapshot or
    /// an RZX.
    uint8_t audio_mute_mask() const;

    /// INS-10 / §4.2a — set it.
    Result set_audio_mute_mask(ClientId by, uint8_t mask);

    /// INS-22 -- the decoded audio chain, in one call. A DIRECT VALUE: it reads
    /// live state that always exists and runs no read handler.
    AudioState audio_state() const;

    /// INS-22 -- the host-side per-channel mute mask (`AudioChannelMute::*`: 9 AY
    /// bits, then DAC A-D). A DIRECT VALUE. Never in a snapshot or an RZX.
    uint16_t audio_channel_mute_mask() const;

    /// INS-22 -- set it (bits above 0x1FFF are masked off). Never refused.
    Result set_audio_channel_mute_mask(ClientId by, uint16_t mask);

    /// INS-22 -- zero every dropped-write counter (GH #530). MUTATE-logged.
    Result clear_audio_drops(ClientId by);

    /// INS-24 -- the mixer source tap (GH #536): sixteen sources, collected only while a live client
    /// (observers included) asks. `by`'s own request, held on its row like `set_call_stack_enabled`.
    /// RefusedUnavailable for an unknown client, or under `--silent` (there is nothing to tap).
    Result set_audio_scope_enabled(ClientId by, bool enabled);
    /// INS-24 -- the effective state. A DIRECT VALUE.
    bool   audio_scope_enabled() const;
    /// INS-24 -- the newest `min(count, collected, 8192)` samples of every source, oldest first;
    /// RefusedUnavailable while off. `count == 0` is an empty Ok block. A tap taken off and on again
    /// starts afresh (`first_sample` 0).
    Expected<AudioScopeBlock> audio_scope_samples(size_t count) const;
    /// INS-24 -- per-source WAV stems in DIR (created if missing): ay0.wav ay1.wav ay2.wav dac.wav beeper.wav
    /// pi.wav mix.wav, 44.1 kHz 16-bit stereo, recorded from the mixer's hardware terms before every host
    /// gain and debugger mute; the six source stems add up to mix.wav within 3 counts per sample (exactly
    /// while every source is steady within a sample). RefusedUnavailable under --silent, while a recording
    /// runs, or when DIR or a file cannot be created (nothing is left behind). `by` is attribution only.
    Result stems_record_start(ClientId by, const std::string& dir);
    /// Finalise the stems. RefusedUnavailable when nothing records, or on a write error (the files are
    /// closed either way).
    Result stems_record_stop(ClientId by);
    /// INS-24 -- a stem recording runs. A DIRECT VALUE.
    bool   stems_recording() const;
    /// INS-23 -- the audio write log (GH #531). `by`'s own request; the log is on
    /// while any live client asks, observers included. Host state: never in a
    /// snapshot, and invisible to the Z80.
    Result set_audio_log_enabled(ClientId by, bool enabled);  ///< RefusedUnavailable for an unknown client
    bool   audio_log_enabled() const;                         ///< DIRECT VALUE: the effective state
    /// Empty the log. `seq` carries on. Ok while off too (nothing to clear). MUTATE-logged.
    Result audio_log_clear(ClientId by);
    /// Keep the newest `min(count, entries)`; `entries` in 1..AUDIO_LOG_MAX_ENTRIES.
    Result audio_log_resize(size_t entries);
    /// The entries with `seq > since_seq`, oldest first, markers included.
    /// RefusedUnavailable while the log is off.
    Expected<std::vector<AudioLogEntry>> audio_log_entries(uint64_t since_seq) const;
    /// Write the whole log as CSV (`debug/audio_log_csv.h`). RefusedUnavailable while
    /// off, or when FILE cannot be written.
    Result audio_log_export(const std::string& path) const;

    /// INS-25 -- the CTC's four channels, with the computed ZC/TO rates (GH #537). A DIRECT VALUE: a
    /// read, no port handler runs.
    std::array<CtcChannelState, CTC_CHANNEL_COUNT> ctc_state() const;

    /// INS-25 -- the DMA's pacing and transfer state (GH #537). A DIRECT VALUE.
    DmaState dma_state() const;

    /// INS-24 -- record each AY chip's register stream as .psg (the layout of Fuse 1.6.0's AY
    /// log; the LAST value written to a register in a frame). FILE takes AY#0; AY#1 and AY#2
    /// go to FILE with "-ay1" / "-ay2" before the extension, created at that chip's first
    /// write and aligned to the recording's start. Host state: invisible to the Z80, never in
    /// a snapshot, and independent of the audio log. RefusedUnavailable when a recording is
    /// already running or FILE cannot be created. `by` is attribution only (CLIENT_NONE allowed).
    Result psg_record_start(ClientId by, const std::string& path);
    /// Finish the files. RefusedUnavailable when nothing records, or on a write error (the
    /// files are closed either way).
    Result psg_record_stop(ClientId by);
    /// INS-24 -- DIRECT VALUE: a recording is running.
    bool   psg_recording() const;

    /// INS-11 — disassemble `n` instructions from `addr` over `peek(Cpu)`.
    /// `symbols` may be null; pass `&symbols()` for the backend's own table.
    std::vector<DisasmLine> disassemble(uint16_t addr, size_t n,
                                        const SymbolTable* symbols) const;

    /// INS-11 — instruction length at `addr`, without a full disassembly.
    int instruction_length(uint16_t addr) const;

    /// INS-11 — is the instruction at `addr` CALL-like? What CTL-04 asks.
    bool is_call_like(uint16_t addr) const;

    /// INS-11 — a reader over `peek(Cpu)`, except that the instruction at the PC
    /// is read as the CPU will FETCH it (GH #360 F1: at a DivMMC instant entry
    /// the M1 itself maps DivMMC), so `disasm_text::collect_range()` and
    /// `disasm_text::apply_symbols()` (already published, already Qt-free) can be
    /// driven with no `Emulator*`. Without this the INS-11 promise of
    /// "`disasm_text::*`" is unreachable from a frontend.
    DisasmReadFn memory_reader() const;

    /// INS-11 (GH #367, owner-approved addition to this frozen header) — a reader of the memory the
    /// DATA cycles of the instruction at the PC will see, which `peek(Cpu)` does not show at a
    /// DivMMC or Multiface entry point: there the M1 itself switches the overlay (divmmc.vhd:126-145,
    /// `automap_hold` loaded during the M1 and `automap_held` as soon as MREQ goes high;
    /// multiface.vhd:169-186), so an operand at 0x0000-0x3FFF comes from the post-M1 map. Elsewhere it
    /// reads exactly what `peek(Cpu)` does. Const, no floating-bus latch, no watchpoint, no event; a
    /// floating route answers the SRAM port-A data latch (the last byte the SRAM served, 0xFF at power-on). Valid until the machine next runs. The PC-line hint of the
    /// Disassembly panel reads its memory operand through this.
    DisasmReadFn operand_reader() const;

    /// INS-12 — the shadow call stack, OLDEST first (`back()` is the newest frame).
    const std::vector<CallFrame>& call_stack() const;

    /// INS-12 — tracking costs per instruction. The EFFECTIVE state: on while any live
    /// client asked for it (`set_call_stack_enabled`), or, with no request, while the live
    /// source map carries C variable records and a non-observer client is attached (GH #434,
    /// OD-2: the C frames need the tracked bases). Off otherwise.
    bool   call_stack_enabled() const;

    /// INS-12 — `by`'s own request for call-stack tracking; the effective state is derived
    /// from every client's request (GH #434 F-B: one client switching it off cannot take
    /// another's tracking away). A detach drops the request with the client.
    /// `RefusedUnavailable` for a client that is not attached.
    Result set_call_stack_enabled(ClientId by, bool enabled);

    /// INS-13 — the trace log.
    bool   trace_enabled() const;
    Result set_trace_enabled(bool enabled);
    Result trace_clear();
    Result trace_resize(size_t entries);

    /// INS-13 — the recorded entries, oldest first. `RefusedUnavailable` when
    /// the trace is off. A copy, not a view: the underlying buffer is circular,
    /// so there is no contiguous range to hand out.
    Expected<std::vector<TraceEntry>> trace_entries() const;

    /// INS-13 — `TraceLog::recorded()`: entries ever stored by this machine's
    /// trace, never reset by a clear or a landing. Entry `i` of trace_entries()
    /// is number `trace_recorded() - size + i`. 0 for a remote target.
    uint64_t trace_recorded() const;

    /// INS-13 — write the trace to a file.
    Result trace_export(const std::string& path) const;

    /// INS-14 — the composited framebuffer, as a view. `RENDER_WIDTH` pixels
    /// per row.
    ConstU32s framebuffer() const;

    /// INS-14 — draw one layer's rows 0..vc into `dst` over a 0x00000000 fill
    /// (alpha 0 = transparent). `stride_pixels` is the destination's row
    /// stride; `RENDER_WIDTH` pixels are written per row. The Qt-free successor
    /// of `video_panel.cpp`'s `render_to_image` + `replay_*`.
    Result render_layer(Layer layer, int vc, uint32_t* dst, size_t stride_pixels) const;

    /// INS-15 — one palette bank's entries, RGB333. `PaletteId::UlaActive`
    /// resolves to whichever ULA bank NR 0x43 has selected.
    std::vector<uint16_t> palette(PaletteId id) const;

    /// INS-15 (GH #371, frozen-interface addition approved by the owner, 2026-11-19) - one palette bank's
    /// stored priority field, 256 entries: bits 1:0 = bits 15:14 of the palette RAM word, i.e. NR 0x44
    /// second-write bits 7:6 (zxnext.vhd:4920, 6972, 7025; read back as NR 0x44 bits 7:6, :6047-6048).
    /// Bit 1 is the Layer 2 priority bit (layer2_prgb_1 <= l2s_prgb_1(15) ..., :7039, :7050); the other
    /// banks store it and nothing reads it. `UlaActive` resolves as `palette()` does; empty for an id that
    /// does not resolve.
    std::vector<uint8_t> palette_priority(PaletteId id) const;

    /// INS-15 / §4.2a — write one palette entry.
    Result set_palette(ClientId by, PaletteId id, uint8_t index, uint16_t rgb333);

    /// INS-15 — 0 or 1: which ULA palette bank is active.
    uint8_t active_ula_palette_bank() const;

    /// INS-15 — the ULA's screen-selection state.
    UlaScreenRegs ula_screen_regs() const;

    /// INS-15 — a clip window from LIVE layer state, not from the rotating
    /// NR 0x18-0x1C write shadows.
    ClipWindow clip_window(ClipLayer layer) const;

    /// INS-16 — the whole input surface in one read, for the #20 recorder.
    InputState input_state() const;

    /// INS-17 — the subscription model, disabled entries included, with owners.
    /// `include_transient` false hides the transient ones, as a user list must.
    std::vector<SubscriptionInfo> subscriptions(bool include_transient) const;

    /// INS-17 — every event delivered since sequence `seq` (see `Event::seq`),
    /// for a client that polls rather than handles.
    std::vector<Event> events_fired_since(uint64_t seq) const;

    /// INS-18 / §4.2a — set the border colour directly (`Ula::set_border`).
    /// DZRP sends this on every load.
    Result set_border(ClientId by, uint8_t colour);

    /// INS-19 / TIME-01 — the per-machine constants, from the live timing.
    MachineInfo machine() const;

    /// INS-20 — PC coverage. One bit-set per instruction inside the
    /// attached-gated branch; zero cost when off.
    Result coverage_enable(bool enabled);
    bool   coverage_enabled() const;
    Result coverage_clear();

    /// INS-20 — the executed-PC bit set. All-zero while coverage is off. By
    /// const reference: it is 8 KB.
    const CoverageBits& coverage() const;

    // -----------------------------------------------------------------------
    // INS-21 (GH #388, E23-25) -- memory coverage by execute, read and write,
    // per physical memory (the FetchSource the read arbiter names)
    //
    // Recorded in `Mmu` from the one arbiter (`route_bits_`, given the access
    // direction), so what is recorded is what answered: X = the first opcode byte
    // of an executed instruction (the M1), R = every other memory read (operands,
    // data, DMA), W = every write that LANDED (CPU or DMA). Only guest accesses
    // count (what a watchpoint can see): a debugger peek/poke, a trace capture,
    // video and a loader never do. A SET, not counts: it survives a rewind (a
    // replay re-sets the same bits), a reset, a state load and a cold boot.
    // Only `mem_coverage_clear()` and switching off empty it. Zero cost when off.
    // INS-20's logical-PC set above is a separate switch, unchanged.
    // -----------------------------------------------------------------------

    /// Off clears; `on` over `on` does not.
    Result mem_coverage_enable(bool enabled);
    bool   mem_coverage_enabled() const;
    /// Empty every space; recording goes on.
    Result mem_coverage_clear();

    /// The flags (`COVERAGE_EXEC | COVERAGE_READ | COVERAGE_WRITE`, mem_coverage.h)
    /// of [addr, addr+n) in `space`, addressed like `peek()`: `Cpu` resolves each
    /// byte through the live DATA route (what `peek(Cpu)` shows); any other space
    /// takes offsets within its store (identity-only kinds are NOT refused here,
    /// unlike peek). `InvalidPage` for an index outside the space (above 0xFF, a
    /// `Page` >= 0xE0, a `Rom` image > 3); an offset past the store's end is a short
    /// (or empty) read, `RefusedUnavailable` with the count done, as in peek.
    Expected<size_t> mem_coverage(MemSpace space, uint32_t addr, size_t n, uint8_t* out) const;

    /// The flags of the byte an M1 at `addr` would fetch NOW (`source_page(addr)`
    /// + `space_offset`): the Disassembly's view. 0 while off.
    uint8_t mem_coverage_fetch(uint16_t addr) const;

    /// Every space with at least one mark, sorted by (kind, index).
    std::vector<MemSpace> mem_coverage_spaces() const;

    /// 1-based lines of `file` (as the live source map names it) any of whose
    /// ranges holds an X byte. Empty while off or without a map.
    std::vector<uint32_t> executed_source_lines(const std::string& file) const;

    // =======================================================================
    // §4.3 — CAP-EVT, events, breakpoints, conditions
    // =======================================================================

    /// CAP-EVT — register a subscription owned by `by`. Today's PC breakpoints
    /// and watchpoints are single-address `Execute` / `Mem` subscriptions owned
    /// by the Qt client.
    Expected<EventId> subscribe(ClientId by, const Subscription& sub);

    /// CAP-EVT — remove one. Only its owner may; another client gets
    /// `RefusedUnavailable`.
    Result unsubscribe(ClientId by, EventId id);

    /// CAP-EVT — set a subscription's own enable flag. Owner only.
    Result set_enabled(ClientId by, EventId id, bool enabled);

    /// E23-09 (design 8.1) -- a breakpoint on a source line. Resolves
    /// `file_line` in the live source map (`source_map().resolve()`) and
    /// subscribes one `Execute` per start, each a copy of `like` with
    /// `lo = hi = start.address`, `space = start.space` and `page = PAGE_ANY`,
    /// all under one new group. All or nothing. `like.transient` and
    /// `like.once` reach every member, so a transient group dies as a whole at
    /// the next stop. `RefusedUnavailable` for a gone client, a `like.kind` that
    /// is not `Execute`, no live map, or a line with no start
    /// (`source_map().resolve(file_line).error` says why). A detach erases the
    /// members, so the group goes with them.
    Expected<GroupId> subscribe_source_line(ClientId by, const std::string& file_line,
                                            const Subscription& like);

    /// E23-09 -- remove every member of `group`. Owner only: an unknown group,
    /// or another client's, is `RefusedUnavailable`. `unsubscribe(by, id)` still
    /// removes one member.
    Result unsubscribe_group(ClientId by, GroupId group);

    /// E23-09 -- set every member's own enable flag. Owner only, as above.
    /// `set_enabled(by, id, on)` still acts on one member.
    Result set_group_enabled(ClientId by, GroupId group, bool enabled);

    /// CAP-EVT — the master switch (GH #225). Suspends every subscription
    /// without deleting one and without touching any per-subscription flag;
    /// `transient` subscriptions are EXEMPT, so Step Over and Run to Here keep
    /// working while the user has everything suspended.
    bool   master_enabled() const;
    Result set_master_enabled(bool enabled);

    /// CAP-EVT — the per-client switch. Live = master ∧ client ∧ own flag,
    /// rebuilt on change, never evaluated per instruction.
    bool   client_enabled(ClientId cid) const;
    Result set_client_enabled(ClientId cid, bool enabled);

    /// CAP-EVT — "which `Execute` subscriptions would fire here?" A query that
    /// arms and fires nothing (a condition's `cvar()` may run `recheck()`, GH #436) for step loops: the GH #221 step-off arm skips exactly the address it
    /// landed on, and needs to know what is there without arming anything.
    /// Returns the ids of every live `Execute` subscription whose filter (range
    /// and page) covers `pc` AND whose condition, evaluated now against the
    /// `Execute` event the backend would build there, holds — transient ones
    /// included. A legacy `BreakpointSet` PC breakpoint at `pc` adds one
    /// `EVENT_NONE` entry (it has no id). The caller decides what an entry
    /// means: the subscription's action and handler are not consulted. Owner
    /// decision 2026-09-29 (Z WP-4, REQ-zrcp-05): this replaced a `bool` that
    /// ignored conditions. Empty = nothing would fire.
    std::vector<EventId> probe_execute(uint16_t pc) const;

    /// CAP-EVT `Host` — raise a named host event: a bound host key,
    /// `script1`..`script8`. `Unsupported` for a name longer than
    /// `MAX_HOST_EVENT_NAME` — never silently truncated.
    Result raise_host_event(ClientId by, const std::string& name);

    // =======================================================================
    // §4.5 — CAP-IN input injection, CAP-CAP capture
    // =======================================================================

    /// IN-01 — press a named key for `hold_frames` frames, as a PULSE with
    /// APPEND semantics: queued behind whatever is already in flight (the
    /// 4-frame released gap between entries stays), so a pulse issued while one
    /// is held is never stranded down and two pulses due in one frame both
    /// happen. Honours `Keyboard::MAX_AUTO_TYPE_KEYS` with the same loud
    /// truncation: on overflow, `RefusedUnavailable` AND the count that was
    /// queued. Never resets the in-flight entry's frame counters.
    Expected<size_t> press_key(ClientId by, const std::string& name, int hold_frames);

    /// IN-01 — the same, by matrix position (single or compound).
    Expected<size_t> press_key(ClientId by, const MatrixKey& key, int hold_frames);

    /// IN-02 — LEVEL, not a pulse: for replay of recorded state. The DSL's bare
    /// `press` / `release`; only `press … for n` is IN-01.
    Result set_key(ClientId by, int row, int col, bool pressed);

    // INJECTION ORDERING, a CAP-IN contract over both verbs above: every pulse
    // append and every level set issued during frame N — from a `Frame` handler,
    // from a remote command in that tick's `pump`, or from a `--delayed-*`
    // countdown — is applied in `end_of_frame` BEFORE the auto-type state machine
    // ticks. So a pulse issued at the edge of frame N is pressed at that edge and
    // visible to the guest from frame N+1: the same frame
    // `--delayed-keypress-frames N` lands on today. The other order shifts every
    // existing `--delayed-keypress-frames` regression row by one frame.

    /// IN-02 — one of the 16 extended keys. `id` is the `Keyboard::ExtKey`
    /// numbering (0..15, aligned 1:1 with the NR 0xB0 / 0xB1 readback bits).
    ///
    /// A bare `int` DELIBERATELY, not `Keyboard::ExtKey`: taking the enum would
    /// put `input/keyboard.h` in this header's include graph, and that header
    /// reaches `<SDL3/SDL.h>` — which would hand every frontend, and every
    /// remote server, an SDL dependency to satisfy the type of one parameter.
    /// Out-of-range ids are refused, not ignored.
    Result set_extended_key(ClientId by, int id, bool pressed);

    /// IN-03 — a connector's 12-bit button state.
    Result set_joystick(ClientId by, JoystickSide side, uint16_t bits12);

    /// IN-04 — the GH #209 NMI-button seam (F9 Multiface / F10 DivMMC).
    Result press_nmi(ClientId by, NmiButton button);

    /// CAP-01 — capture the screen. DEFERRED TO THE NEXT RENDERED FRAME for
    /// every frontend, never the stale framebuffer. `NoFrame` when an exit bound
    /// cuts the deferral off. `layer_mask` is the `LAYER_MASK_*` bits; a
    /// `Scr` capture accepts only `LAYER_MASK_ALL`.
    Result screenshot(ClientId by, const std::string& path, uint8_t layer_mask,
                      ScreenshotFormat format);

    /// CAP-01 — THE EXIT BOUND for `by`'s deferred captures: what `screenshot()`
    /// cannot answer, because it returns before the capture is taken. `NoFrame`
    /// if any capture `by` queued is still pending — those are DROPPED (logged,
    /// never taken later); otherwise `RefusedUnavailable` if any of `by`'s
    /// captures since the previous call failed to write; otherwise `Ok`. Per
    /// client: another client's captures, pending or failed, are untouched.
    /// Safe from inside an event delivery — it executes, rewinds and replaces
    /// nothing.
    ///
    /// ADDED BY B4 (owner decision 2026-09-28, B4 report O1) — the second change
    /// to this frozen header after B0: `NoFrame` ("the exit bound cut the
    /// deferral off") had no carrier, so a loop owner could not turn a capture
    /// that failed, or never came, into the non-zero exit its `--delayed-*`
    /// flags promise.
    Result flush_captures(ClientId by);

    /// CAP-02 — the ULA layer's screen memory as a `.SCR` image
    /// (`Ula::screen_dump()`). Layer 2, tilemap and pattern RAM come out of
    /// `peek(MemSpace::page(...))` instead.
    std::vector<uint8_t> ula_screen_dump() const;

    /// CAP-03 — save a named in-memory bookmark for `by`. A full snapshot at
    /// the rewind slot size (the machine's RAM plus subsystem state), allocated
    /// on first use, bounded at 8 per client (`RefusedUnavailable` beyond).
    Result bookmark_save(ClientId by, const std::string& name, SaveStateMode mode);

    /// CAP-03 — restore one of `by`'s own bookmarks. A bookmark survives a
    /// CTL-12 `Hard` reconstruct (the bytes are backend-owned and tagged with
    /// machine type and width); a restore into a machine whose type or width
    /// differs is refused `RefusedUnavailable` BEFORE `load_state` runs, never
    /// left to a sentinel check.
    Result bookmark_restore(ClientId by, const std::string& name);

    /// CAP-03 — a client's own bookmark names. They die with its `detach`.
    std::vector<std::string> bookmarks(ClientId cid) const;

    /// CAP-04 — write a snapshot file at the next frame boundary (the
    /// `--delayed-snapshot` path).
    Result save_snapshot(ClientId by, const std::string& path);

    // =======================================================================
    // §4.6 — CAP-ST, state bookmarks and reverse execution
    // =======================================================================

    /// ST-01 — is the machine at a frame boundary right now?
    bool at_frame_boundary() const;

    /// ST-01 — serialise the machine. FRAME-BOUNDARY ONLY:
    /// `AdvanceToBoundary` runs the #27 S6 `SuspendScope` advance,
    /// `RefuseMidFrame` returns `NotAtFrameBoundary`.
    ///
    /// TAKES A `ClientId by` — SETTLED (owner decision; B0 left it open and the
    /// answer is that the advance must be attributed).
    ///
    /// A save is a read, so rule 3 of this file's banner would not ask for
    /// attribution on its own. `AdvanceToBoundary` is what does: it ADVANCES the
    /// machine, so emulated time moves, observably to every other attached
    /// client, and every other state change in this API carries a `by` and emits
    /// the SES-06 `MUTATE … by <client>` line. Without it a CI transcript can
    /// show time jumping with nothing recording who caused it.
    ///
    /// `bookmark_save`'s `by` is NOT the parallel argument — it needs one
    /// anyway, because bookmarks are per client and die with a detach. The point
    /// here is attribution of the ADVANCE, which is why the `by` is meaningful
    /// only in `AdvanceToBoundary` mode: `RefuseMidFrame` advances nothing and
    /// has nothing to attribute. The SES-06 line for the advance is B4's, with
    /// the rest of the CAP-ST work.
    Expected<std::vector<uint8_t>> save_state_bytes(ClientId by, SaveStateMode mode);

    /// ST-02 — restore from bytes, IN-PROCESS ONLY and unversioned (the disk
    /// format is JNS, #27). A failure LATCHES corruption, which CTL-11 then
    /// gates resumption on.
    Result load_state_bytes(ClientId by, const uint8_t* data, size_t n);

    /// ST-03 — the rewind buffer.
    bool   rewind_enabled() const;
    Result set_rewind_enabled(bool enabled);
    RewindRange rewind_range() const;

    /// ST-03 — why a rewind would be refused right now, for PRE-CLICK greying:
    /// RZX or an empty ring, or empty. Not every refusal: one that depends on the
    /// target (a trace with no entry for it, a replay crossing a debugger change,
    /// §4.2a) is only known when the verb runs.
    std::optional<Result> rewind_blocked() const;

    /// ST-03 — resize the ring, in frames. `0` frees it.
    Result resize_rewind_buffer(size_t frames);

    // =======================================================================
    // §4.7 — CAP-SYM, symbols
    // =======================================================================

    /// CAP-SYM — load a MAP file into the ONE table the panels, the DSL's
    /// `@name`, the servers' lookups and `--map` all read. `format` is the
    /// dialect: z88dk, simple, NextBuild `Memory.txt`, or sjasmplus `--sym` /
    /// `--exp` (GH #390); `Z88dkOrSjasmplus`, which `--map` uses, tells those
    /// two by the file's first line. Returns the number of symbols loaded. A
    /// refused file (not a regular file, over the size cap; for `Z88dkOrSjasmplus`,
    /// which reads a pipe too, more than the cap arriving) sets `why` to the
    /// reason; a file that simply cannot be opened leaves it empty, except for
    /// `NextBuild`, which says "could not open Memory.txt file".
    Expected<int> load_map(const std::string& path, MapFormat format,
                           std::string* why = nullptr);

    /// CAP-SYM — forget them all.
    Result clear_symbols();

    /// CAP-SYM — name for an address, address for a name. The name is that of
    /// `addr` in the memory that supplies it NOW (`source_page`): a label
    /// assembled for a page names it only while that page is mapped there; an
    /// unpaged label names it whatever is mapped.
    std::optional<std::string> lookup(uint16_t addr) const;
    std::optional<uint16_t>    lookup_name(const std::string& name) const;

    /// CAP-SYM — the table itself, for `disasm_text::apply_symbols()` and for a
    /// frontend that lists symbols.
    const SymbolTable& symbols() const;

    // =======================================================================
    // CAP-ANN -- the user's labels and comments (GH #387, E23-24; design 10.2,
    // 10.3, 10.5, 6.8; added to this frozen header under the #378 decision, 5.2)
    //
    // A second layer beside the toolchain's symbols. `symbols()`, `lookup()` and
    // `lookup_name()` above read the COMPOSITION of the two (the user's label
    // first, by address and by name), so no consumer merges them. The store is
    // kept across loads, resets, state loads and rewinds and is not in `.jns`;
    // only these verbs and a project file change it. None touches the machine,
    // so all are allowed while it runs; each success bumps `state_revision()`.
    //
    // A refused argument (the Cpu space, a name outside the label grammar, a name
    // already in use, text that is not UTF-8, a project file that does not parse)
    // is `Unsupported`; nothing to remove, or a file that cannot be read or
    // written, is `RefusedUnavailable`; `why`, when given, says which.
    // =======================================================================

    /// Name `addr` in `space` (a rename when it has a user label). The name must not
    /// be one the loaded symbols give another address, or another paged memory.
    Result set_user_label(FetchSource space, uint16_t addr, const std::string& name,
                          std::string* why = nullptr);
    /// Remove the user label at the key (the toolchain's is not touched).
    Result remove_user_label(FetchSource space, uint16_t addr);
    /// Set the user comment at the key; empty text removes it.
    Result set_user_comment(FetchSource space, uint16_t addr, const std::string& text,
                            std::string* why = nullptr);
    /// The user's store, and a counter that rises with every successful change.
    const UserAnnotations& annotations() const;
    uint64_t annotations_revision() const;
    /// Replace the whole store with the project file `path`, or leave it as it is.
    Result load_annotations(const std::string& path, std::string* why = nullptr);
    /// Write the store to `path` (through `path.part`, then renamed over it).
    Result save_annotations(const std::string& path, std::string* why = nullptr) const;
    /// Replace the whole store (an import builds one offline).
    Result replace_annotations(UserAnnotations a);
    /// The loaded layer alone: what a sidecar, Load MAP or `--map` put there.
    const SymbolTable& toolchain_symbols() const;

    // =======================================================================
    // CAP-REX - skoolkit and Ghidra exports (GH #389, E23-26;
    // doc/design/SOURCE-LEVEL-DEBUGGING.md section 11.2)
    //
    // Both write a DIRECTORY (created when missing) with what the disassembly
    // shows: every label of `symbols()` under the name `lookup()` gives, and for
    // skoolkit the code/data map the coverage recorded (`mem_coverage()`, so run
    // with `--coverage` or Debug > Coverage; with it off the control files carry
    // labels and one code run per window). Read-only: peek, coverage and the
    // symbol table are side-effect free, so no machine state changes and no
    // generation moves; allowed while the machine runs.
    //
    // Each file is written to `<name>.part` and renamed. A previous export's files
    // this one does not write are removed: a `*.ctl` whose first line is
    // `# jnext space ` and the `.bin` of its `WWWW-TAG` stem, or `CPU.ghidra.txt`,
    // `view.ghidra.txt` and `<TAG>.ghidra.txt` for a TAG that names a space (any other
    // `*.ghidra.txt` is the user's), so a stale space never
    // reaches `sna2skool.py -c DIR`. A `.ctl` or `.bin` the export would write that
    // exists and is not jnext's refuses the export before anything is written.
    //
    // `Unsupported`: such a file in the way. `RefusedUnavailable`: DIR is not a
    // directory or cannot be created, or a file cannot be written. `why` says which.
    // =======================================================================

    /// CAP-REX - one control file and one `.bin` per (space, window), plus
    /// `0000-0CPU.ctl` for the unpaged labels (skoolkit_ctl.h).
    Result export_skoolkit(const std::string& dir, ReReport* report = nullptr,
                           std::string* why = nullptr) const;

    /// CAP-REX - one `<TAG>.ghidra.txt` per space, `CPU.ghidra.txt` and `view.ghidra.txt`
    /// (ghidra_symbols.h).
    Result export_ghidra(const std::string& dir, ReReport* report = nullptr,
                         std::string* why = nullptr) const;

    /// CAP-REX - read skoolkit control files into the user's store (GH #389 stage B): the labels
    /// (`@ $A label=NAME`) and the instruction comments (`B C S T W` sub-blocks and their `.` / `:`
    /// lines); titles, descriptions and the other directives are counted in the report, not imported.
    /// A file's memory is its `# jnext space <TAG>` line, else its name (`<TAG>.ctl`,
    /// `<WWWW>-<TAG>.ctl`); with neither, each entry takes the memory that supplies its address NOW
    /// (`source_page()`). ALL the files are read and checked into a scratch copy of `annotations()`
    /// first: an imported label replaces the label at its key, a comment the comment; any refusal
    /// (a file that cannot be read: `RefusedUnavailable`; a line skoolkit would warn about, a name
    /// outside the label grammar or used at another key: `Unsupported`) leaves the store and its
    /// revision untouched and `why` is `<file>: line N: reason`. A success is ONE
    /// `replace_annotations()`: one revision bump.
    Result import_skoolkit(const std::vector<std::string>& files, ReReport* report = nullptr,
                           std::string* why = nullptr);

    /// CAP-REX - the same for Ghidra symbol files (`NAME [TAG:]0xHHHH l`); no comments.
    Result import_ghidra(const std::vector<std::string>& files, ReReport* report = nullptr,
                         std::string* why = nullptr);


    // =======================================================================
    // CAP-SRC — source-level debugging (doc/design/SOURCE-LEVEL-DEBUGGING.md)
    //
    // A compiler-neutral `SourceMap` of (physical 8K page, logical address) ->
    // file:line:column, filled by format adapters (sjasmplus SLD today), and
    // the verbs that step by source statement over it. Like the symbol table,
    // it is ONE store that every client reads.
    // =======================================================================

    /// CAP-SRC — the outcome of loading a source map.
    struct SourceMapLoad {
        /// Source records loaded; -1 when the file was refused.
        int count = -1;
        /// Why it was refused (parse error, identity mismatch). Empty on success.
        std::string error;
        /// The map's binary identity checked against memory: nullopt when the
        /// map carries none, else whether it matched.
        std::optional<bool> identity;
        /// What to append to a report of the attach, for a frontend that logs one:
        /// " (program identity verified)", or for a z88dk map the way it was not
        /// (" (program identity not verified: no section binaries beside it)", or
        /// verified with some code ranges unchecked); empty for an SLD with none.
        std::string identity_note;
        /// z88dk only (GH #348): the `--list` listings beside the map that supplied
        /// the lines (0 none), and what to tell the user about the ones that did not
        /// hold up, the notes joined with "; " (empty when there is nothing to say).
        int listings = 0;
        std::string listing_note;
        /// SLD labels put in the symbol table; 0 none in the file; -1 refused, or
        /// the symbols you loaded (Load MAP, Load Memory.txt, --map) kept.
        int labels = -1;
        /// Attached, its identity not yet judged: it was loaded with
        /// `verify_at_first_execution` and carries one (see `load_source_map`).
        bool pending = false;
        /// `dot_only` was given and the map is not a z88dk dot command's (`error` says so).
        bool not_dot = false;
    };

    /// CAP-SRC - load a source map, an sjasmplus SLD file or a z88dk `-debug` map
    /// (told by its first line), replacing the current map only on success. A
    /// z88dk map fills the source half only (its symbols stay with Load MAP and
    /// `--map`) and is refused when it has no line records. An SLD's labels
    /// replace the symbol table unless that holds symbols the user loaded (a MAP, a Memory.txt); a file with no labels clears only an
    /// earlier SLD's. A map that carries a binary identity which no longer
    /// matches memory is refused unless `accept_identity_mismatch` (a program may have
    /// legitimately changed variables inside its own image since it loaded).
    ///
    /// GH #344 stage 3 - `verify_at_first_execution` is for a program that is not in
    /// memory yet (a tape): a map that carries an identity attaches at once, PENDING,
    /// and `accept_identity_mismatch` is not consulted. Each memory space the identity
    /// covers (main memory for an SLD's hash, each page a z88dk section binary lies
    /// in) is judged the first time the CPU is about to execute inside it; the check
    /// stays armed for the spaces not run yet. A space that does not match drops the
    /// map (`source_map_status()` is then `None`, with the reason, and the error is
    /// logged). A map with no identity attaches unverified, not pending.
    ///
    /// GH #351 - a z88dk dot command's map (`SourceMap::dot()`) is deferred whatever
    /// `verify_at_first_execution` says (NextZXOS loads the command into DivMMC RAM when it
    /// is typed), so it attaches pending, unless the CPU is already running the command from
    /// bank 2 with its bytes in place: a load made there judges like a landing there and is
    /// verified (`pending` false, `identity_note` says so). It is judged where the command starts ($2000 fetched from
    /// DivMMC RAM bank 2); an entry that does not match is another dot command and
    /// keeps it pending, and a landing (reset, state load, rewind) never drops or
    /// stales it. `dot_only` refuses a map that is not a dot command's (`--source-map`
    /// without `--load`: there is no program to judge any other map against).
    SourceMapLoad load_source_map(const std::string& path, bool accept_identity_mismatch,
                                  bool verify_at_first_execution = false, bool dot_only = false);

    /// CAP-SRC — forget the source map.
    Result clear_source_map();

    /// CAP-SRC — the store itself. Empty while the user's map is stale.
    const SourceMap& source_map() const;

    /// CAP-SRC (GH #342) — is there a source map, and if not or if it is stale,
    /// why. A map the user loaded by hand is judged at every landing that is
    /// not a rewind-ring restore (state load, reset, RZX, bookmark, remote
    /// restore) against its binary identity, if it has one: it stays `Attached`
    /// when the identity matches the memory now, and goes `Stale` otherwise
    /// (`source_map()` is then empty). Loading it again by hand makes it live.
    /// Only the source half: a Memory.txt refusal is in `SidecarLoad::problem`.
    struct SourceMapStatus {
        enum class State : uint8_t { None, Attached, Stale };
        State state = State::None;
        bool by_user = false;      ///< loaded by hand (only that one can go Stale)
        std::string file;          ///< Attached / Stale: the map's file
        std::string reason;        ///< None: the last refusal or drop; Stale: why
        /// Attached, its identity is judged the first time the CPU runs the code it
        /// describes, space by space (a tape program's map). `state` stays `Attached`.
        bool pending = false;
        /// The attached map is a z88dk dot command's: `pending` then waits for the
        /// command to run, not for a program to load.
        bool dot = false;
    };
    SourceMapStatus source_map_status() const;

    /// CAP-SRC (GH #433, epic #353) - the C variable store of the live source map: the
    /// __CDBINFO__ records of a z88dk -debug map, joined to its symbols by module. Null when
    /// there is no live source map or the live one carries none (an SLD); a z88dk map carries
    /// one, empty when it has no record. Part of the source map (`SourceMap::variables()`), so
    /// it is attached, dropped, made stale and restored with it, by the same rules.
    std::shared_ptr<const jnext::dbg::VariableStore> variables() const;

    /// CAP-SRC (GH #434, epic #353) - one frame of the C call chain at the stop.
    struct CFrame {
        /// Index into `variables()->functions()`; -1: not C code (assembly, the CRT, `banked_call`).
        int function = -1;
        /// Frame 0: the stop PC. A tracked older frame: the CALL (`caller_pc`, `caller_space`); a
        /// frame found through the chain: the return address - 1. Always inside the call.
        SourceAddress pc;
        std::optional<SourceLocation> line;   ///< the source map at `pc`
        /// How `fp` was found: `Tracked` from the call-stack tracker (the CALL that entered the
        /// frame's code), `Prologue` from the entry bytes at frame 0, `Chain` from the saved frame
        /// pointer of the frame above, `Unknown` when none applies.
        enum class Base : uint8_t { Tracked, Prologue, Chain, Unknown };
        Base how = Base::Unknown;
        uint16_t fp = 0;      ///< the frame base: B offsets are relative to it; meaningful unless Unknown
        uint16_t floor = 0;   ///< the lowest stack address holding this frame's data (validity)
        std::string note;     ///< why Unknown, or how found
    };

    /// CAP-SRC (GH #434) - the C frames at the stop, NEWEST first (frame 0 is where the CPU is).
    /// Tracked frames first, then the fallback (the entry bytes of frame 0, the saved frame
    /// pointers of the older ones, which stops at a change of frame style). Empty without a live
    /// source map store. Runs `recheck()` first, like every CAP-SRC reader.
    std::vector<CFrame> c_frames() const;

    /// CAP-SRC (GH #434 stage 3) - where a C value lives, structured so a frontend formats it its own way.
    struct CWhere {
        enum class Kind : uint8_t {
            None,       ///< no place: the value could not be located
            Page,       ///< `source`: a page-aware address (a global, a static)
            Cpu,        ///< `cpu`: the live CPU view (a stack slot, what a pointer points at)
            Register,   ///< `regs`: register names, e.g. "BC"
        };
        Kind kind = Kind::None;
        SourceAddress source;   ///< Page (also DivMmcRam): the space and the 16-bit logical address
        uint16_t cpu = 0;       ///< Cpu
        std::string regs;       ///< Register
    };

    /// One C variable with its value, or why it has none. `value` is empty when `ok` is false: a failed read is never `0`.
    struct CValueRow {
        std::string name;
        std::string path;       ///< round-trips through `read_c_value(frame, path)`
        /// The path a user types to reach THIS variable by name, `path` unless `path` is a handle (`#12`, used when the name would reach another variable: a shadowed local, two block
        /// statics of one name in a function). Empty: no typed name reaches it (a shadowed local). A Watch is a name expression, so it is offered only when this is not empty.
        std::string name_path;
        bool ambiguous_path = false;   ///< `name_path` names more than one variable (two block statics `f::n`): a typed read or write of it is refused
        std::string file;       ///< the source file (`vars.c`) of a file-level or static variable, else the function's
        std::string type;       ///< `c_type_text()` of the variable
        enum class Kind : uint8_t { Param, Local, StaticLocal, FileStatic, Global };
        Kind kind = Kind::Local;
        CWhere where;
        bool ok = false;
        std::string value;      ///< ok: the formatted value
        std::string why;        ///< !ok: "optimised out", "not allocated", "out of scope at vars.c:41", ...
        bool aggregate = false; ///< a struct or an array
        std::vector<std::string> notes;   ///< "in BC; may be stale outside its live range", "page 20 is not mapped at $C000 now", ...
    };

    /// `read_c_value()`: the object a C path names in frame `frame`, typed and read. `loc` is the (peeled) location the path
    /// ended at; `integer` is set for Char, Int, Long, Scalar, Bitfield and Pointer (a pointer's address), `real` for the floats.
    struct CValueResult {
        bool ok = false;
        std::string why;
        std::string type;           ///< the type text of the object the path ended at
        std::string value;
        std::vector<std::string> notes;
        CLoc loc;                   ///< valid when `where` is Page or Cpu; for a Register value only `loc.type` is set (no address)
        CWhere where;
        std::optional<int64_t> integer;
        std::optional<double> real;
        bool aggregate = false;
    };

    struct CLocalsResult {
        bool ok = false;
        std::string why;            ///< !ok: "no frame 3 (there are 2)", "frame 1 is not in a C function", "no source map is attached", ...
        std::vector<CValueRow> rows;
    };

    /// Whether C variables can be shown, and if not why (the texts of plan 2.8).
    struct CVariablesStatus {
        bool available = false;
        std::string why;
    };

    /// CAP-SRC (GH #434 stage 3) - the C variables of frame `frame` (an index into `c_frames()`, newest first): its parameters
    /// (by stack position), the locals visible at its PC, then its static locals. A row that cannot be read says why.
    CLocalsResult c_locals(size_t frame) const;
    /// All the globals, file statics and static locals, ordered by file then name, each with a path qualified so no local can
    /// shadow it (`vars.c::s_dup`, `sum::calls`).
    std::vector<CValueRow> c_globals() const;
    /// A C path (`['*'] name | fn::name | file.c::name`, then `.m`, `->m`, `[i]`) read in frame `frame`.
    CValueResult read_c_value(size_t frame, std::string_view path) const;
    /// The Variables panel's own entry points (`write_c_value_row()`, `c_children_row()`, below): the same as `write_c_value()` and `c_children()` but for a `CValueRow::path` as c_locals(), c_globals() and c_children() give it, which
    /// can be an internal handle (`#12`) where the C name would reach another variable. A typed surface (watch, script, ZRCP, GDB) uses the plain functions, which refuse a leading `#`.

    /// GH #437 - what `write_c_value()` did. `status`: Ok, a poke() refusal (RefusedRzx, RefusedReadOnly, InvalidPage, Unsupported),
    /// or RefusedUnavailable for every refusal decided before a byte is written; `why` is set whenever it is not Ok.
    struct CWriteResult {
        Result status = Result::RefusedUnavailable;
        std::string why;
        std::string type;        ///< the type text of the object (when it could be read)
        std::string old_value;   ///< the value text before the write (when it could be read)
        std::string value;       ///< Ok: the value read back after it
        std::vector<std::string> notes;   ///< GH #438: the notes the object's read carries (80cc's frame-slot note, ...); set once the read succeeded
        CWhere where;
        size_t landed = 0;       ///< bytes that landed (a RefusedReadOnly partial write reports it)
        bool ok() const { return status == Result::Ok; }
    };
    /// GH #437 - write the C object `path` names in frame `frame`: the place is `read_c_value()`'s own, so whatever a read refuses
    /// a write refuses too, plus a register variable, an aggregate, a member of an overlapping struct (z88dk U2) and a local whose
    /// scope is unknown. A mutation by `by`: exactly one poke() on success (one MUTATE line, one state_revision() bump). A refusal decided before the poke writes,
    /// logs and bumps nothing; a write that lands only some bytes (it straddles ROM and RAM) is RefusedReadOnly, and carries the one MUTATE line and the one
    /// bump of the bytes that did land. A value out of the type's range is refused, never truncated (`c_encode_value()`).
    CWriteResult write_c_value(ClientId by, size_t frame, std::string_view path, const CNewValue& value);
    CWriteResult write_c_value_row(ClientId by, size_t frame, std::string_view row_path, const CNewValue& value);   ///< the panel's row path, which may be a handle: see above
    CVariablesStatus c_variables_status() const;
    /// CAP-SRC (GH #435) - what a tree view lists under the object `path` names in frame `frame`: a struct's members, an array's
    /// elements `first`..`first + max` (`total` is the element count), a pointer's pointee (a struct's members as `p->x`, anything else
    /// as `p[0]`, named `*`). Each row's `path` is `path` plus its suffix and round-trips through `read_c_value`, so a row reads,
    /// places and notes itself exactly as `read_c_value` would. `total` 0 and `ok`: a leaf. `!ok`: `why` is what `read_c_value(frame,
    /// path)` would say, or a NULL / unreadable pointer's.
    struct CChildRows {
        bool ok = false;
        std::string why;
        size_t total = 0;
        std::vector<CValueRow> rows;
    };
    CChildRows c_children(size_t frame, std::string_view path, size_t first = 0, size_t max = 100) const;
    CChildRows c_children_row(size_t frame, std::string_view row_path, size_t first = 0, size_t max = 100) const;   ///< the panel's row path, which may be a handle: see above

    /// CAP-SRC — the primary source position of `addr` as it is mapped NOW (what
    /// `source_page(addr)` says supplies it), or of the current PC. Null when
    /// unmapped. A pointer into the store, valid until the store changes: copy
    /// what you keep. Every location there: `source_map().lookup_all()`.
    const SourceLocation* source_location(uint16_t addr) const;
    const SourceLocation* source_location() const;
    /// The same in a memory the caller names, whatever is mapped at `addr` now (a
    /// paged symbol's own page: `monitor src NAME`, GH #349).
    const SourceLocation* source_location(MemSpace space, uint16_t addr) const;

    /// CAP-SRC — the physical 8K page the MMU maps behind logical `addr` now.
    uint8_t effective_page(uint16_t addr) const;

    /// CAP-SRC - what an instruction at `addr` would be fetched from NOW, as a
    /// `MemSpace` (GH #339; `Emulator::predict_fetch()`): `Page{n}` when the
    /// MMU's RAM page `n` supplies it, `Rom{i}` for a ROM slot, and the overlay
    /// or special source otherwise (boot ROM, Multiface, DivMMC ROM or RAM, the
    /// Layer 2 read mapping, the alternate ROM, config mode, or nothing). This,
    /// not `effective_page()`, is what source records are matched against: ROM
    /// and RAM page numbers overlap. `ram_page_of()` (debug/ram_page.h) is the
    /// page-keyed view, `NOT_RAM_PAGE` for anything but `Page`.
    MemSpace source_page(uint16_t addr) const;

    /// CAP-SRC — attach the debug sidecars of a program that was just loaded:
    /// `<stem>.Memory.txt` (or `Memory.txt`) beside a `.nex` for symbols,
    /// `<stem>.sld` / `<stem>.sld.txt` for the source map, and `<stem>.map` (a
    /// z88dk map, beside a `.nex`, `.tap` or `.sna`) for both: its symbols join
    /// the program's last, and only when no Memory.txt exists; its source lines
    /// are used only when no SLD sidecar exists; a `.map` with neither is not a
    /// z88dk map and is ignored. A tape program (`.tap`, `.tzx`, `.wav`) is not in
    /// memory when its load call returns, so a source map that carries an identity
    /// attaches PENDING (`SidecarLoad::sources_pending`): each memory space it
    /// covers is judged the first time the CPU runs inside it, a mismatch drops the
    /// map and the symbols that came with it. The sidecars belong to that load, a LOAD GENERATION this call
    /// opens (design §6.5): a reset, a cold boot, or a state restored from
    /// outside the rewind ring (a snapshot, a bookmark, a remote client's, an
    /// RZX start) keeps them only if the source map's binary identity matches
    /// the memory now (checked again at the next pause after a reset); rewinding
    /// brings back the sidecars of the point it lands on (the last 4
    /// attachments are remembered). A sidecar fills a
    /// store that is empty or was filled by a previous program's sidecar; a
    /// store the user filled (a MAP or SLD loaded by hand, `--map`) is kept.
    /// A previous program's sidecar data is cleared when the new program has
    /// none, so a stale map never describes the wrong binary. An SLD whose
    /// binary identity does not match the loaded program is refused. The SLD's
    /// labels join the program's symbols (after a `Memory.txt`, first wins), also
    /// beside a tape, and also when only its source records are refused; not when
    /// its identity does not match or the user's source map is kept.
    /// Each outcome is logged. Every frontend calls this after a successful
    /// program load.
    struct SidecarLoad {
        int symbols = -1;   ///< labels loaded from every symbol sidecar together, -1 when none attached
        int sources = -1;   ///< source records loaded, -1 when none was attached
        /// A Memory.txt was found and could not be read (the previous
        /// program's sidecar symbols are cleared all the same).
        bool symbols_unreadable = false;
        /// The source map attached (`sources` >= 0) and its identity is still to be
        /// judged: a tape program's map that carries one.
        bool sources_pending = false;
        /// What was found and refused, in one line for a frontend to show:
        /// "NextBuild symbols 'p.Memory.txt' rejected: <reason>" and/or
        /// "source map 'p.sld' rejected: <reason>" (the file is named, not the
        /// program), joined by "; " when both were; empty when nothing was.
        std::string problem;
    };
    SidecarLoad load_program_sidecars(const std::string& program_path);

    /// CAP-SRC — which source step.
    enum class SourceStep : uint8_t {
        /// Run until the mapped source position changes.
        Into = 0,
        /// As `Into`, but not inside a deeper call.
        Over,
        /// Until a mapped position is reached in a shallower call.
        Out,
        /// Rewind to the previous mapped source position in the retained
        /// trace (needs trace and rewind).
        Back,
        /// Rewind to the newest retained instruction that is a mapped source
        /// position with an Execute breakpoint (needs trace and rewind).
        ReverseContinue,
    };

    /// CAP-SRC — step by source statement. Forward steps run synchronously,
    /// one instruction at a time through the same step the debugger's Step
    /// uses, skipping unmapped instructions. Between instructions each next
    /// PC gets the `Execute` delivery a run would give it — handlers run, a
    /// `Stop` stops with its hit recorded — and a watchpoint, the magic
    /// breakpoint or any other stop ends the step too. A step also ends, and
    /// says so in the log, at a HALT with interrupts disabled (nothing but an
    /// NMI or a reset ends it), after `SOURCE_STEP_LIMIT` instructions, or
    /// after `SOURCE_STEP_FRAME_LIMIT` frames of machine time. Over and Out
    /// measure call depth with the call-stack tracker, so they need it on
    /// (`set_call_stack_enabled`); with no tracked frame, Out is one
    /// instruction. Back / ReverseContinue search only the retained trace
    /// BEFORE the machine's current cycle (a Frame Back leaves newer entries
    /// in it) and in the machine's current load generation: Back never crosses
    /// a landing into the history of the machine before it. `RefusedUnavailable` with no source map, and for Back /
    /// ReverseContinue with no earlier position to go to; the rewind refusals
    /// of `step_back()` otherwise.
    Result source_step(ClientId by, SourceStep kind);

    static constexpr int SOURCE_STEP_LIMIT = 1000000;
    /// The machine time a forward source step may run, in frames, whatever
    /// the instruction count: a statement that waits (a HALT, a long loop)
    /// returns control instead of holding the frontend.
    static constexpr int SOURCE_STEP_FRAME_LIMIT = 100;

    // =======================================================================
    // §4.8 — CAP-SES, session
    // =======================================================================

    /// SES-01 — attach a client. Every other verb's `ClientId` comes from here.
    Expected<ClientId> attach(const ClientInfo& info);

    /// SES-01 — detach. Removes this client's subscriptions and its bookmarks.
    /// A pause that is THIS CLIENT'S (its `pause()`, a `Stop` on one of its
    /// subscriptions, or a `step_into()` it made) passes to a remaining ARMING
    /// client — the client the machine was paused by before this one stepped
    /// it, if that client is still attached, else the earliest-attached one —
    /// and the machine stays paused. Only when no arming client remains is it
    /// resumed, so a crashed DeZog cannot leave the machine hung. An observer
    /// (`ClientInfo::observer`) neither inherits a pause nor holds one back. A
    /// pause by another client SURVIVES (GH #280 N1, owner decision 2026-10-01;
    /// `backend.md` CAP-SES-01).
    ///
    /// AN UNOWNED PAUSE IS NEVER RESUMED BY A DETACH: `PauseReason::Magic` and
    /// `PauseReason::Corrupt` carry `by == CLIENT_NONE` because neither is any
    /// client's verb, so no client's departure may clear them (owner decision,
    /// Revision 6 — see `PauseReason`).
    Result detach(ClientId cid);

    /// SES-02 — install (or, with nullptr, clear) a client's push listener.
    /// A pointer rather than the reference §4.8 writes, because a client that
    /// wants to stop receiving pushes without detaching has no other way to say
    /// so.
    Result set_listener(ClientId cid, Listener* listener);

    /// SES-03 — register a socket adapter for `pump()` to drive.
    Result add_service(Service& service);

    /// SES-03 — unregister one. Idempotent.
    Result remove_service(Service& service);

    /// SES-03 — the loop owner's once-per-tick service call, made AFTER the
    /// tick's frame batch (where `check_breakpoint_hit()` sits today), so a stop
    /// in this tick's frames is notified in this tick. While paused it drains
    /// per `PumpBudget`; `PumpBudget{}` while running never blocks.
    ///
    /// NEVER called from inside `run_frame()`, and never from inside an event
    /// delivery (refused, with an error logged — not an assert, which would
    /// compile away in the build where the bug ships).
    ServiceHint pump(const PumpBudget& budget);

    /// SES-04 — what a `Stop` action does here. The LOOP OWNER sets it; an
    /// adapter never does.
    StopPolicy stop_policy() const;
    Result     set_stop_policy(StopPolicy policy);

    /// SES-05 — this client's live-raster request. ORed across clients; gates
    /// only the render hint and the raster walk, never the step machinery.
    Result set_live_raster(ClientId cid, bool enabled);

    /// SES-05 — the ORed value.
    bool live_raster() const;

    /// SES-05 — is any ARMING client attached? The gate on the step machinery,
    /// and the `attached` half of `armed()`. An observer client
    /// (`ClientInfo::observer`, REQ-qt-32) is not counted.
    bool attached() const;

    /// SES-06 — the backend's message sink. Reaches every listener as
    /// `on_log()`. `CLIENT_NONE` is the backend itself — which is who emits the
    /// §4.2a `MUTATE` lines.
    Result log(ClientId by, LogLevel level, const std::string& text);

    /// SES-07 — register the loop owner's cold-boot and load sequences, both of
    /// which live above the backend. Without them CTL-12 `Hard` and CTL-15
    /// return `RefusedUnavailable`.
    Result set_loop_driver(const LoopDriver& driver);

    /// SES-07 — the loop owner reports that a DEFERRED (guest NR 0x02) cold
    /// boot is ABOUT TO destroy the machine. Call it immediately before the
    /// destroy, and `on_cold_boot_done()` after the rebuild: the backend captures
    /// here the pause in force and whose it is — exactly what `reset(Hard)`
    /// captures before its driver — so CTL-12 rule 3 ("paused stays paused")
    /// holds on the guest path too. Needs no driver; never refuses. A second call
    /// before `done` replaces the first; a `reset(Hard)` or `load()` in between
    /// discards it.
    ///
    /// ADDED BY B3 (owner decision 2026-09-28) — the one change to this frozen
    /// header after B0: without it the guest path could not honour rule 3,
    /// because by `on_cold_boot_done()` the paused machine is already gone.
    Result on_cold_boot_begin();

    /// SES-07 — the loop owner reports that a DEFERRED (guest NR 0x02) cold
    /// boot has completed, so the reconstruct contract's re-application runs for
    /// it too. After `on_cold_boot_begin()` it re-applies that capture; without
    /// one it re-applies the REBUILT machine's own pause state, unowned.
    Result on_cold_boot_done();

    /// GH #428 — a counter that advances on every change a panel could show
    /// that does not move the master clock: each MUTATE (every write verb),
    /// a cold boot, and each metadata verb (symbols, source map, subscriptions,
    /// trace / coverage / rewind settings, attach / detach). Read-only queries
    /// and pump() leave it alone, and so does a refused verb. A paused
    /// frontend compares it (with the clock) between ticks to redraw only
    /// when something changed.
    uint64_t state_revision() const;

    // =======================================================================
    // The target seam - epic #486 R0.1 (owner decision Q1, 2026-11-18)
    // =======================================================================

    /// TGT-02 - ADDED BY epic #486 R0.1 (owner decision Q1, 2026-11-18). What
    /// this facade can do over its target: every capability for a local
    /// `Debugger(Emulator&)`; for a `Debugger(Target&)`, the target's set
    /// intersected with what the facade serves over a target.
    CapabilitySet capabilities() const;

    /// TGT-02 - ADDED BY epic #486 R0.1. The reason `c` is missing, for a
    /// tooltip or a status line; "" when `capabilities()` has it. Never "" for a
    /// missing capability.
    std::string why_unavailable(Capability c) const;

    /// TGT-03 - ADDED BY epic #486 R0.1. Kind, name, version and link text of
    /// the target (local: `{Local, "jnext", <version>, "local"}`).
    TargetInfo target_info() const;

    /// TGT-04 - ADDED BY epic #486 R0.1. Which fields of `registers()` the
    /// target reports (all of them locally). A field not valid is zero in the
    /// result and that zero is not a reading.
    RegisterValidity register_validity() const;

private:
    CWriteResult write_c_value_impl(ClientId by, size_t frame, std::string_view path, const CNewValue& value, bool rows);
    CChildRows c_children_impl(size_t frame, std::string_view path, size_t first, size_t max, bool rows) const;
    // ── The ONE thing B1 added to this frozen header ────────────────────────
    //
    // (B3 added one public declaration to this header: `on_cold_boot_begin()`
    // above, by owner decision on 2026-09-28 — recorded at its declaration, in
    // `doc/design/debug-subsystem/b0-cap-traceability.md` (SES-07) and in
    // `backend.md` CAP-SES-07. B4 added one more, `flush_captures()`, by owner
    // decision on the same day — recorded at its declaration, in
    // `b0-cap-traceability.md` (CAP-01) and in `backend.md` CAP-CAP-01. Package
    // D added `rom_select()`, by owner approval on 2026-09-29 — recorded at its
    // declaration, in `b0-cap-traceability.md` (INS-03) and in `backend.md`
    // CAP-INS-03. Epic #486 R0.1 added `Debugger(Target&)`, `capabilities()`,
    // `why_unavailable()`, `target_info()` and `register_validity()`, by the
    // owner's decision Q1 of 2026-11-18 -- recorded at their declarations and in
    // `b0-cap-traceability.md` (TGT-01..TGT-04).)
    //
    // B0 declared the constructor, an out-of-line destructor and deleted
    // copy/move, and no storage at all — the shape a pImpl is prepared for. B1
    // adds it, in two lines, and that is the whole of the state: the
    // `Emulator&`, the symbol table, the stop policy, and everything B2..B5
    // bring (the event table, the latch ring, the client list, the bookmarks,
    // the coverage bit set) live in `Impl`, defined in the INTERNAL header
    // `src/debug/debugger_impl.h`.
    //
    // Why pImpl and not members here: this header is FROZEN and five frontends
    // compile against it (§10.1). Every later sub-package would otherwise have
    // to edit it to add its own state, and each such edit is a chance to change
    // something a frontend depends on. With the state behind `Impl`, B2..B5
    // touch nothing a frontend can see. It also keeps rule 1 of this file's
    // banner structural rather than careful: `Impl` is where `core/emulator.h`
    // is included, and it is not reachable from here.
    //
    // NOT a hot-path cost: no path through `run_frame()` calls a `Debugger`
    // method. B2's hooks read the internals directly, not through this
    // indirection.
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace dbg
}  // namespace jnext
