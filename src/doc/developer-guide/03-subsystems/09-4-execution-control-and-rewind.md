# 3.9.4 Execution control and rewind

Below the facade, execution control is `DebugState` (`src/debug/debug_state.*`),
an ordinary member of the `Emulator` in every build. The run loop consults it
once per instruction, before the fetch, and that single consultation point is
what makes stepping exact and breakpoints cheap. This page describes the gates,
the step modes, the legacy breakpoint store the hot loop still obeys, rewind,
and the two hooks a Z80 programmer puts in their own source: the magic
breakpoint and the magic port.

## The gates

`DebugState` caches every hot-path question as a bool, recomputed by
`refresh_gates_()` from the setters and never from the hot path:

| Bit | Is | Gates |
|---|---|---|
| `armed()` | `clients_attached_ \|\| persistent_ \|\| replay_armed_ \|\| magic_hold_ \|\| verify_hold_` | the per-instruction breakpoint and event tests, the boundary drain |
| `pre_block_live()` | `armed()` and (a pause, a verify window, a pending step-off, a step mode, an `Execute` subscription, or a live PC or one-shot breakpoint) | the per-instruction armed block of `run_frame()` itself: an attached client with nothing live skips it |
| `attached()` | an arming client is attached | the step machinery: `OUT`, `STEP_BACK`, `RUN_BACK_TO_CYCLE` |
| `raster_live()` | some client asked for the live raster | the render-every-frame hint and `video_timing_.advance()` |
| `watchpoints_live()` | `armed()` and `guest_access_` | every memory and port watch site |

`verify_hold_` is held while a source map attached to a tape program is waiting for its
program (`set_verify_window()`, [3.9.1](09-1-the-backend-api.md)): it arms the machine
only for that, so a headless run with a tape map pays the armed block's tests until the
program first runs its code, then nothing. `SuspendScope` saves and clears it like
`magic_hold_`.

`pre_block_live()` is the one gate that is not a pure function of `refresh_gates_()`: it is
`armed()` and (`pre_extra_` or `BreakpointSet::exec_live()`). `pre_extra_` is recomputed by
`recompute_pre_extra_()` at every writer of its five inputs (the pause, the resume, each step mode,
`consume_step_off()`, the event gates, `refresh_gates_()` and `SuspendScope`); `exec_live()` is two plain bools kept by
`rebuild_live_()` and the one-shot setters, so the PC breakpoint's hash lookup is not paid per instruction. A
writer added tomorrow must call `recompute_pre_extra_()`; `debug_pre_block_test` holds the cached bit to a
recomputation from the raw inputs after each mutator, and the machine hashes the same with the block skipped
and run.

[3.9.3](09-3-sessions-the-pump-and-reconstruct.md) describes where the arm bits
come from. Unarmed, the default configuration executes one load and one branch
per instruction, so "the debugger costs nothing when closed" is a claim about a
predictable branch, not about conditional compilation.

### A debugger read is not a guest access

`Mmu::read()` is not only the CPU's read. Before the guest-access gate, a READ
watchpoint on any address a panel happened to display was latched by the
panel's own refresh, at roughly 4 Hz while the machine ran, and the next Run or
Step stopped one instruction later at an unrelated address. The snapshot savers
did the same: all three sweep RAM through a temporary slot-7 window at `$E000`,
and the 48K SNA saver also pushes PC at `SP-2`.

So `guest_access_` is false unless the emulator has declared it is executing,
with the RAII `DebugState::GuestExecutionScope`. Exactly three functions take it:
`Emulator::run_frame()`, `step_frame_slot()` and `execute_single_instruction()`.
The watch sites test the pointer, `watchpoints_live()`, and the per-slot mask
byte (`rd_watch_armed()` / `wr_watch_armed()`). A caller added tomorrow cannot
fire a watchpoint whatever it calls, because it cannot make `guest_access_` true.
The gate is in `Mmu`, not around panel refreshes, so it does not depend on the
caller.

Its counterpart `DebugState::InspectionScope` covers the debugger readers that
run *inside* execution. The trace log captures four opcode bytes at PC,
whatever the instruction's real length, so it reads bytes the CPU never fetches.
The call-stack tracker reads no memory per instruction: it is fed after
`execute()` from the M1 bytes the CPU fetched (`Z80Cpu::last_m1_byte()`) and the
PC it ended on, which is a taken `CALL`'s operand. Only a slot that may accept an
interrupt (an NMI pending, or an INT pending with IFF1 set) predicts the fetch
space, under this scope, for the frame's `caller_space`. An event delivery,
`Mmu::peek()` and `poke(MemSpace::cpu())` take the same scope.

`DebugState::SuspendScope` clears every arm bit for its lifetime. A save that
has to advance to a frame boundary runs under it, so the advance does not stop
on a breakpoint.

The hot path pays nothing for any of this: `Mmu::read` and `Mmu::write` compile
to the same instructions they did without it, every difference being a
structure offset.

**The HALT batch and the raster-poll batch stand aside for what observes instructions, not for an attached client.**
`Emulator::batch_window_limit_()`, the gates and bounds both batches share, asks `DebugState::halt_batch_blocked()`, one predicate that
lists every contributor together. It refuses on `--persistent-breakpoints`, a rewind replay, a
magic-stop or verify hold, a pause, a step mode, a pending data-breakpoint hit, and on either
coverage set; and, while a client arms the machine, on any breakpoint or watchpoint in the model
(enabled or not, the one-shot included), on any live event subscription of any kind, and on a
pending boundary drain. It also refuses on the trace log (rewind turns the trace on, so a machine
with rewind never batches) and the profiler. This is deliberately conservative:
one breakpoint anywhere keeps the batch off, even when nothing covers the `HALT`'s address. A
client that is merely attached (the debugger window open on an idle program, a remote client with
nothing set) does NOT refuse: with no breakpoint, subscription or step, the armed block, the
watch gates and the boundary drain of an absorbed repeat are no-ops, the raster walk is advanced
over the window in one call, and the call-stack tracker learns nothing from a `HALT` repeat (nor from a pass of a raster-poll loop: its whitelist has no push, pop, call or return, so the tracker's pre-capture of such a slot is overwritten with the same values). A
closed window whose breakpoints stay in the backend arms nothing and never refuses. Stepping is
untouched by construction: `step_frame_slot()` and `execute_single_instruction()` call the shared
slot body without asking for a batch, so a Step over a `HALT` is one repeat.

## The step modes

| Mode | Set by | Ends |
|---|---|---|
| `NONE` and paused | `pause()` | `run_frame()` returns at once |
| `INTO` | `step_into()` | the loop pauses on the next iteration |
| `OVER` | `step_over_subscribed()`, with a transient `Execute` subscription at the next instruction | that subscription's stop |
| `OUT` | `step_out(sp)` | `check_step_out()` matches, after the instruction |
| `RUN_TO_CYCLE` | `run_to_cycle()` | the master clock reaches the target |
| `STEP_BACK`, `RUN_BACK_TO_CYCLE` | `step_back()`, `run_back_to_cycle()` | handled before the loop starts, by rewinding |

The `OVER` targets come from `step_successors()` (`src/debug/step_successors.h`), a pure function over
the registers and two byte readers that gives the addresses the PC can hold after one instruction: one for
a `CALL`, `RST` or `DJNZ` (the next instruction), two for `RST $08` (the byte after it and the byte after
its esxDOS function byte, where the call returns). It follows the CPU's own instruction boundaries (a
DD/FD prefix chain and its opcode are one instruction, however long) and is checked against `Z80Cpu` over
every opcode by `step_successors_test`.

Run to Here is the same transient `Execute` subscription at a chosen address,
through `run_to_subscribed()`. Run to End of Frame and Run to End of Scanline
are `run_to_cycle()` with a computed target.

Transients are unlimited in number, exempt from the master switch and removed at
the next stop the backend causes, or by an explicit `pause()`. `run()`
deliberately does not drop them: a continue that cleared what the same
operation had just armed could not work.

**The step-off.** Every way out of paused goes through `DebugState::unpause_()`,
which arms a one-instruction step-off. The loop consumes it
(`consume_step_off()`) immediately before the breakpoint test, and it
suppresses only the first test of a resumed run. The breakpoint test sits
before the fetch, so without it a resume with PC still on a breakpoint would
re-match the same address and pause again having executed nothing.
The `Execute` gate consumes the same arm. `unpause_()` raises it only on a real
paused-to-running edge, so the PC the gate sees is the PC the resume was issued
at. `refresh_gates_()` drops the arm when the machine is disarmed, because the
consumer stops running while PC does not.

**Step Out** is the one mode decided after the instruction rather than before.
`step_out()` records SP. `check_step_out()`, called from the shared
per-instruction body, ends the step when three things hold:

- the instruction popped exactly one return address (`sp_after == sp_before + 2`,
  which tells a taken `RET cc` from an untaken one);
- its opcode was a return form (`RET`, `RET cc`, `RETI`/`RETN` including the
  undocumented `ED` aliases);
- the pop unwound the stack strictly past the armed SP.

The three conditions are one free function, `step_out_returned()` in `debug_state.h`, which `check_step_out()` calls.

The last condition is what makes a nested call's own `RET`, or an interrupt
handler's `RETI`, return into the routine being stepped out of rather than end
the step. It is called from `step_one_instruction()`, not from `run_frame()`'s
loop, so free-running and single-stepping cannot disagree.

Its position is load-bearing: a debugger hook **may only read memory the CPU
itself read**. `Z80Cpu::execute()` has three early returns that complete a step
without fetching at PC: an accepted NMI, an accepted INT and the esxDOS shim.
So the CPU is asked: `fetched_opcode_last_execute()` is false through all three
and true once the fetch happened, and the read is gated on it. Deducing it from
SP does not work: the esxDOS shim fakes a return's own `+2`. The decision also
sits before the deferred RETN overlay clear, because a `RETN` leaving a
DivMMC-mapped routine unmaps it there.

**A step drives the frame loop too.** `Emulator::execute_single_instruction()`
is the raw one-slot primitive, sharing `step_one_instruction()` with the
free-running loop. The backend's `step_into()` runs `Emulator::debugger_step()`
instead. While the debugger holds the machine the frontends stop calling
`run_frame()`, so a step is the machine's only driver. `step_frame_slot()`
begins a frame when none is in flight and calls the shared `end_of_frame()` when
the clock reaches the frame's last cycle. Without it the ULA frame interrupt
would stop being scheduled and a halted CPU could never be woken. A
step at a `HALT` therefore runs the halt out, bounded to two frames.

Two consequences follow. A step that ends on a watchpoint consumes the
data-breakpoint latch, as `run_frame()` does. And Step and Step Back are not
inverses across a halt: one Step can execute thousands of internal NOP slots,
enough to wrap the trace buffer, while Step Back still undoes raw instructions.
The primitive keeps its frame-agnostic behaviour deliberately, because many
suites advance a machine whose frames they drive themselves.

## Stepping a target with no Emulator

A facade over a `Target` has no `DebugState` and no way to execute one instruction, so Single Step, Step
Over, Step Out and Run to Cursor are a `CMD_CONTINUE` with up to two temporary breakpoints
(`Target::resume(Temporaries)`) placed by `step_successors()` at every address the PC can hold after the
instruction. The facade keeps the verb in flight (`Impl::remote_verb`, `remote_temps`); a stop, an explicit
`pause()` and every auto-continue (a hit nobody claimed is resumed WITH the step's temporaries) go through
that one place. Every verb refuses a missing capability (`Unsupported`, the target's own reason through
`why_unavailable()`) and then a running target (`RefusedRunning`, nothing sent).

- **Single Step** is synchronous, as locally: one `CMD_CONTINUE` to the instruction's `Into` set (both members for a
  conditional), waited for through `wait_stop()`. A stop that does not come within the target's response
  timeout (`DI : HALT`) is ended with a pause and lands on the HALT, as the local step does. `JP (C)`, whose target
  is read from a port, is refused (`RefusedUnavailable`, a `STEP REFUSED` log line). When the stepped instruction
  itself stops the machine (a watchpoint it hit), that stop is the reason, as locally, not `Step`.
- **Step Over** at a CALL, RST or DJNZ is one asynchronous `CMD_CONTINUE` to the `Over` set; anywhere else it is a
  Single Step. **Run to Cursor** is one `CMD_CONTINUE` to the address (the CPU space only).
- **Step Out** goes by the return address when the walked call stack (`call_stack()` of a target) has a frame: S is the
  innermost frame's return slot and W the word a RET would pop from it. It is ONE `CMD_CONTINUE` whose temporary is W,
  plus, when the target serves watchpoints, one read watch on S..S+1 (borrowed when a user watch has exactly that
  tuple). A stop at W with SP = S+2 above the armed SP, or a read of S with SP = S+2 and PC = word(S), is the RET: done.
  A stop at W with SP below S is a deeper activation and is resumed; anything else (a POP, `EX (SP),HL`, a `JP (HL)` back)
  hands over to the loop below from that state. A return address the target cannot break at (ROM, pages a stub
  reserves, `Target::can_break_at()`), or no frame, is **DeZog's loop**: one Step Over per iteration, until an
  instruction popped past the SP it was armed at (`step_out_returned()`, the predicate the local Step Out uses). Each
  iteration steps Over the instruction while SP is at or below the armed SP (a stepped-over call's own RET cannot pass
  it), and Into once SP is above it (the routine has let go of its frame, so a nested RET can end the step), which is the
  local walk instruction for instruction. Iterations push no `Paused`; `pause()` ends either form. One divergence: sccz80
  ends a push-frame function with a call to `l_debug_pop_frame`, whose RET pops past the armed SP, so the local Step Out
  stops there still inside the function; the by-return step runs to the caller, one instruction later, where the local
  one's second Step Out lands.
- A stop at a temporary is the verb's stop whatever reason byte the remote gave. User breakpoints at that address are
  delivered for Step Over, Step Out and Run to Cursor, as the local gate runs them beside the transient, and not for a
  Single Step, whose landing runs no gate.

Divergences from the local step, each pinned by a row on both sides:

- **Step Out on a target without watchpoints** (every real Next): a routine that consumes its return address and never
  jumps back to it (z88dk's `l_case`: `POP HL ... JP (HL)` into the caller) is not seen; the step does not stop until a
  Pause. With watchpoints (another jnext) the read of the slot ends it exactly (`RCS-23`, `RCS-24`).
- **A source step on a target without watchpoints runs through callees it has proved to return** (`stack_proof.h`, 3.9.5.5): a
  callee that overwrites its own return address or its code through a pointer the proof does not follow (a `CALL` through
  a smashed stack) is followed by the local step to where its `RET` goes; the remote leg does not reach its stops, and the step
  ends where the program is at the target's response timeout, with a warning. Remote jnext (watches) is exact.
- **Step Out from code not entered by a CALL** (an interrupt handler, a `PUSH addr : RET` dispatch, a false innermost
  frame found by the walk) runs on to the return address of the nearest CALL frame on the stack, not to the routine's own
  RET (`TGT-09-12`, `TGT-09-22`); with no frame at all it is the loop and ends at the RET as locally does.

- An interrupt taken during a remote step runs its handler to completion before the temporary is reached; the local
  step can land on the handler's first instruction. A HALT with interrupts enabled therefore lands after the HALT
  remotely, while the local step first enters the halt and the next one lands on the handler.
- A Single Step on a paused local machine pushes no `Paused` (the machine never leaves the paused state and its
  resume generation does not move); the remote one pushes one. Over, Out and Run to Cursor push one on both. The Qt
  window redraws its panels on a change of the paused stamp (master cycle and registers), so it is current after
  either.
- A run of DD/FD prefixes longer than the core's 65-prefix slot: the local Single Step stops at the end of each slot,
  the remote lands after the whole instruction.
- DZRP cannot say that a remote was paused in the middle of such a chain, with a prefix pending. A step started
  from that PC is computed from the bytes at it alone: with `E9` at the PC it is `JP (HL)`, not `JP (IX)`.

## The legacy breakpoint store

`BreakpointSet` (`src/debug/breakpoints.*`) is the core's own PC-breakpoint and
watchpoint store. The hot loop still obeys it (`should_break()` before the
`Execute` gate) and the core suites still drive it, but no frontend writes it:
every frontend's breakpoints are backend subscriptions.

It keeps two things. The **model** (`pc_all_`, `wp_all_`) holds every breakpoint
with its own enabled flag. The **live cache** (`pc_live_`, `wp_live_`) holds
only what can fire, and is what `has_pc()`, `has_watchpoint()` and
`has_io_watchpoint()` read. `rebuild_live_()` recomputes the cache from the
mutators only. The master switch (`set_master_enabled()`) is the whole of its
first line: off, the cache is left empty and the model is not read, so it cannot
consume a per-breakpoint flag and an off/on round trip is exact by construction.
The backend mirrors its own master switch into this one.

## Rewind

Rewind runs the machine backwards: step back an instruction, jump back a frame,
or go back to any earlier point the ring still covers and carry on from there.
It is off by default, because it costs a full machine save every frame plus the
ring's memory; `--rewind-buffer-size N` or the debugger's toggle turns it on.

The setting lives in `Emulator::config()` (`rewind_buffer_frames`,
`rewind_paused`), kept current by `resize_rewind_buffer()` and
`set_rewind_enabled()`. A hard `init()` (a program load) and a cold boot (which
carries it) build a new, empty ring from it; a soft reset keeps the ring.
A ring implies the instruction trace, so `Debugger::resize_rewind_buffer()` also
records "trace on" as the client's wish, which the debugger backend re-applies
after a machine rebuild (otherwise a trace switched off earlier would come back
and Step Back would be refused).

It is not an undo log. It is a ring of whole-machine snapshots taken at frame
boundaries. `RewindBuffer` (`src/debug/rewind_buffer.*`) allocates one `mmap`
region of `max_frames × snapshot_bytes` up front, so pages fault in lazily, and
`Emulator::run_frame()` writes a slot at the top of each frame. Stepping back to
a point inside a frame restores that frame's snapshot and replays forward to the
target instruction. That is why turning rewind on also turns on the trace log:
`step_back()` needs it to know which cycle the target instruction started at.
A HALT wait is not recorded slot by slot: `TraceLog::record(entry, halt_repeat)`
takes `halt_repeat` from `Z80Cpu::is_halted()` read before `execute()`, and a
halted slot at the PC of the run's newest entry overwrites it in place (the
repeats are NOP M1 cycles of a halted CPU, not instructions; otherwise one frame
of them fills the 10 000-entry ring). A run therefore holds the HALT and one
tail entry, `recorded()` is not advanced by an overwrite, and a halted slot
whose cycle is not later than the tail's (a landing that keeps the trace left a
stale tail) appends instead. A `step_back(1)` inside a wait undoes one halted
slot and stays halted, so the GUI's Step Back, which calls `step_back(1)` per
press, goes back one slot per press; only a single `step_back(n)` with n of 2 or
more (Source Back, an API client) reaches the HALT itself.
Each slot also keeps the call-stack tracker's frames and the debugger's load
generation (`DebugState::load_generation()`), which are debugger side state and
not in the serialised stream; a restore puts them back (the generation before
`load_state()`, so the machine-replaced hook sees it), and the replay re-runs the
tracker's hooks up to the target. A slot also records whether the tracker was on when it
was taken: with the debugger window open it is on only while a panel needs it, so a slot
taken with it off holds no frames for a machine that may be inside calls. A restore with
the tracker on now and the slot untracked rebuilds the frames from the restored stack
(`CallStack::reconstruct()`, marked rebuilt) instead of restoring the empty list. Any other replacement of the
machine — a state loaded from outside the ring (a bookmark, a DZRP or ZRCP
restore, a snapshot) or a reset — empties the tracker
(`Emulator::debug_after_machine_transition_()`): that state carries no call
history.
The replay runs with audio and video suppressed, under
`DebugState::ReplayArmScope`, and delivers no events.

The snapshot is the `save_state` / `load_state` interface every subsystem
implements, described in [2.5 Save state and rewind](../02-architecture/05-save-state-and-rewind.md).
Two of its properties are load-bearing here:

- **The stream must be fixed-width.** The slot size is measured once, by a dry
  run. A field that serialises a runtime length widens the stream, and from then
  on every snapshot is dropped. `rewind_buffer.h` lists every variable-length
  candidate and what was done about each.
- **A failed restore is loud.** A snapshot that does not round-trip is never
  published, a restore that fails verification returns a sentinel instead of
  success, and the emulator latches `last_state_error()`. Every resume is then
  refused with `RefusedCorrupt` until the incident is acknowledged
  (`acknowledge_corruption()`): the `ResumeGuard` policy in
  `src/debug/resume_guard.h`. The Qt debugger asks the question in a modal.

Rewind is refused with `RefusedRzx` while an RZX records or plays. It is
refused with `RefusedUnavailable` when:

- there is no ring, or it is empty;
- the target frame is outside the ring, or has no snapshot (a gap left while
  snapshotting was paused);
- for `step_back`, the trace is off or empty;
- for `step_back` and `rewind_to_cycle`, the replay would cross a change made
  from the debugger: the rewind wall of
  [3.9.2](09-2-event-delivery-and-mutation.md). A change also ends the
  recorded future: the ring's slots past it are dropped.

Every such refusal is checked before anything is restored, so the machine, the
trace and the change are left as they were. The backend says why: the facade's
`step_back` and `rewind_to_frame` log one `Warn` line, `REWIND REFUSED: <verb>
refused: <reason>. See the user guide: …`, to every listener (SES-06), and the
Qt debugger shows it in its status bar
([3.10.2](10-2-the-qt-debugger.md)). Most refusals also leave a line on the
`emulator` log channel. The `STEP_BACK` step mode ends paused on any refusal,
and `RUN_BACK_TO_CYCLE` on a crossing refusal or a failed restore.

## The magic breakpoint and the magic port

Both are hooks a Z80 programmer puts in their own source; neither exists on
real hardware.

The **magic breakpoint** is an opcode that stops the machine where it executes.
JNEXT recognises it in `src/cpu/z80_cpu.cpp`, in two community conventions:
`ED FF` (ZEsarUX, Spectaculator) and `FD 00` (CSpect 2.19.9.1 and later, the
sjasmplus `break`). With `--magic-breakpoint` set (or `set_magic_breakpoint(true)`),
`Emulator::init` installs an `on_magic_breakpoint` callback that pauses and
holds the stop (`hold_for_magic_stop()`); `ED FF` and `FD 00` run through the FUSE core as the
8 T-state two-byte NOPs they are and the hook fires after them (`DD 01` is not a
magic form: it runs as `LD BC,nn`, with the switch on or off). The hold exists because the hook fires on a machine nothing
may arm — headless, SDL, a closed debugger window — and the hot loop honours a
pause only inside its armed block. It arms nothing else, and the resume that
ends the stop releases it. The stop's reason is `Magic`, which no client owns
and no detach releases. With the switch off the callback is null and both
sequences decode as ordinary Z80, so the hook can stay in shipped source.

The **magic port** is not a CPU feature. It is an ordinary port handler
registered on a full 16-bit decode (`register_handler(0xFFFF, addr, …)`) whose
write side prints to `stderr` in one of four modes: `hex`, `dec`, `ascii` or
`line`, the last buffering until CR or LF. Reads are not intercepted. It obeys
the same dispatch rules as every other port ([3.6 Peripherals](06-peripherals.md)).
The `line` buffer is `Emulator::magic_port_line_`, not a local of the handler
(dispatch runs a copy of the handler on every write, so state kept in the lambda
would be lost) and not a `static` (it would carry a partial line into another
`Emulator`). `Emulator::init` clears it, so a soft reset drops a partial line,
and a cold boot builds a new `Emulator`.

The **magic script port** is a second handler of the same kind, registered in
`Emulator::init` when `magic_script_port_enabled` is set, and is how a program
ends the run. Its writer feeds each byte to `MagicScript` (`src/core/magic_script.h`),
a pure line parser (`Emulator::init` resets it, so a soft reset also drops a partial line; CR, LF or NUL end a line; `exit [N]` and `printf` are the commands;
255-byte, printable-ASCII limits), and acts on its result: `exit` is latched
(first wins) in `guest_exit_request_`, an invalid line logs an error and sets
`magic_script_failed_`. Neither is serialised. A write made while
`replay_mode_` is set (a rewind replay re-runs frames) is dropped, so the host
sees one command, not one per replay. The frontends consume the latch with
`take_guest_exit_request()` / `take_magic_script_failure()`, as they consume
`take_hard_reset_request()`, through `take_guest_exit` in
`src/platform/guest_exit.h`: it makes an invalid line status 1, applies the
script `exit`'s rule (a non-zero status is kept, 0 never hides a failure) and
records the `RunEnd` cause. It is polled right after `run_frame()`, BEFORE the
cold-boot polls, because a hard reset reconstructs the `Emulator` and would
drop a latched request; the exit therefore takes effect at the end of the frame
(a frame batch, in the windows), and the Qt frontend quits as for SIGTERM
(unattended, RZX finished). `warm_start_boot_config` switches the port off for
the warm-start recorder, as it does the magic port.

`printf "FORMAT", EXPR, ...` is the second command. `MagicScript::feed` parses the
format from the raw line into `Result::pieces` (literals with the escapes decoded,
and conversions) and keeps the argument expressions as trimmed text in `Result::args`,
split at top-level commas; every grammar error is an `Invalid` result, so a bad line
never reaches the host. `MagicScript::render` is the pure formatter: it takes the
evaluated `int32_t` values and a `peek` for `%s`, and uses `snprintf` for the integer
conversions (the parser refuses every flag combination C leaves undefined, so all
libcs agree). The expressions are evaluated where the expression library is
reachable: `jnext_core` cannot link `jnext_script`, so the writer calls the
`Emulator::on_magic_printf` hook, which `install_magic_printf`
(`src/platform/magic_printf.h`) sets from each frontend's `init`, over the frontend's
own `jnext::dbg::Debugger`. The hook runs INSIDE the port write that completes the
line, so `jnext::script::eval_expr` (read-only, no script, no actions) sees the
machine at that `OUT`, not at the end of the frame; a failure anywhere (evaluation,
`%s` address, write) prints nothing for the line and takes the `magic_script_failed_`
path. A missing hook is a failure too, never a silent drop. The hook is host state,
not machine state: `emulator_cold_boot` moves it across the `~Emulator()` and
placement-new, since that is the one site that rebuilds the `Emulator`. The sink,
`MagicPrintfOutput`, is a frontend member opened once at `init`, so `--magic-script-port-file`
truncates once and survives hard resets; it writes raw bytes and flushes after every
`printf`. The replay gate in the writer comes first, so a rewind replay prints nothing.

## Tests

`step_out_test`, `resume_step_off_test`, `bp_enable_test`, `io_watchpoint_test`,
`persistent_bp_test`, `resume_guard_test` and `rewind_test` pin the primitives
on this page without a Qt build. `magic_script_test` pins the script port (parser, machine, exit rule, `printf`: grammar, formatting, evaluation at the `OUT`, errors, cold boot, the sink). `debugger_backend_test`'s `CTL-*` rows drive
the same paths through the facade.
