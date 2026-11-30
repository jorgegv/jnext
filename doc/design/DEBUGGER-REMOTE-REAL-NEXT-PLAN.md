# Remote debugging of another jnext and of a real Next: execution plan (epic #486)

Status: **DRAFT for owner review** (2026-11-17; round 2, 2026-11-18: the independent review's
findings and the owner's inputs of 2026-11-17 folded in; round 3, 2026-11-18: the owner's answers
to Q1, Q4-Q8 and Q10 folded in, §13, and the tasks grouped into 18 sub-issues). Nothing in this
plan is started. When the owner approves it, the sub-issues of the task list are opened under
#486, on the epic branch `epic486-remote-target`; each sub-issue branches off it and merges back
into it, and the epic reaches `main` in one merge (CLAUDE.md, merge protocol step 1).

Scope is the owner's, from #486's UPDATE blocks, and is not re-opened here:

- **2026-11-10 decision.** In scope: (1) a target interface in jnext's debugger, saying what the
  connected target can do so that panels it cannot serve are greyed out, plus a DZRP client,
  tested against a local jnext over loopback; (2) the same client against a real Next running
  dezogif_ng, as the proof of concept, with a custom shim decided only after it. Abandoned: DZRP
  extensions, an own protocol (JRDB), and the debugger as a client of other emulators and
  debuggers (ZEsarUX over ZRCP, GDB targets).
- **2026-11-11.** Source-level debugging on a remote target over plain DZRP: line stepping by
  temporary breakpoints, the call stack rebuilt by walking the stack, C variables from registers
  and memory, a build-match check at connect time; ROM breakpoints, watchpoints, coverage,
  rewind and anything cycle-exact greyed out on hardware.
- The replayable bug-report bundle is #492, not this epic.

---

## Task list

One heading per sub-issue (owner, 2026-11-18: "group related tasks in the same subissue if
possible, considering parallelization"). The task lines under a heading are that sub-issue's
checklist, one line per task, with stable IDs; the detail is in §4 to §10, and the
"Sub-issues and parallelization" section below says what can run at once. Tightly coupled or
strictly sequential tasks on the same files share a sub-issue; tasks that can run on separate
branches in parallel are kept apart. The owner-run tasks (R0.5, R4.6) and the decision gate (R5)
are sub-issues of their own; R6 is one placeholder sub-issue, opened only if R5.2 says yes.

### Phase R0 and R1: foundations and the target interface

#### Sub-issue 1: DZRP client core (framing, session, TCP link)

- [x] **R0.2** DZRP client framing: command encoder and response/notification parser in `dzrp_frame.*`, cross-checked against the server's parser
- [x] **R0.3** DZRP client session core (`DzrpClient`): CMD_INIT/CLOSE, sequence numbers 1..15, pipelining window, timeouts, NTF_PAUSE/NTF_LOG, profiles, send gate, wait hook, session token
- [x] **R0.4** Client links: outbound TCP over `esp::make_socket_transport`, an in-memory link pair for the suites, and the `test/dzrp_client_probe` driver R0.5 runs

#### Sub-issue 2: early hardware checkpoint on the KS2 (board issue 4, the Kickstarter 2 board) (owner)

- [x] **R0.5** Owner-run on the KS2 (board issue 4) over dezogif_ng's WiFi ROM: connect while stopped, CMD_INIT, registers, memory, NextREGs, then one unsupported command to confirm the silent reset (Q10); confirms §2.4 before R1-R4 build on it (record: `doc/testing/REMOTE-TARGET-VALIDATION.md` §1; §2.4 confirmed; new: `CMD_INIT` rewrites the slots, and a session starts with no debuggee, D24)

#### Sub-issue 3: the target seam and the capability model

- [x] **R0.1** Target-seam inventory: classify every `Debugger` verb (machine / host-side / local-only); write the owner-approved `debug/target.h` and facade additions (Q1)
- [x] **R1.1** `Target` interface and `LocalTarget`: the machine half of `Debugger::Impl` behind it, behaviour-neutral, bench A/B
- [x] **R1.2** Capability model: `Debugger::capabilities()`, a reason per missing capability, register and run-state validity

#### Sub-issue 4: Qt greying and window retargeting

- [x] **R1.3** Qt greying: actions, panel placeholders and unknown registers driven by capabilities; fake-capability Qt suite
- [x] **R1.4** Debugger window retargeting: one window, Local or Remote target (Q8), title and status bar, caches reset on a switch

### Phase R2: remote jnext over DZRP

#### Sub-issue 5: `DzrpTarget` for a remote jnext

- [x] **R2.1** `DzrpTarget` inspection: registers, CPU memory, banks, slots, NextREGs, sprites; stop-time snapshot cache with pipelined refresh
- [x] **R2.2** Run control and execute breakpoints (normal mode, CMD 40/41); conditions, handlers and hit counts evaluated by the client
- [x] **R2.3** Watchpoints over CMD 42/43 as `Mem` subscriptions
- [x] **R2.7** Loopback parity suite for the R2 capabilities (inspection, run control, execute breakpoints, watchpoints): the remote facade over an in-process `DzrpServer` against `LocalTarget`; sub-issues 6, 9, 10, 11 and 13 add their rows to the same suite

**Delivered (#515)** (`DzrpTarget`, `src/remote/dzrp/dzrp_target.{h,cpp}`; rows `RTG-INS/RUN/WP` in `remote_target_test`, `TGT-05` in `debug_target_test`). Deviations from the design text above, and decisions the later sub-issues build on:

- A ROM slot is named `MemSpace::cpu()` plus the slot offset (`slot << 13`), not "ROM as bank 0xFF": the wire says "ROM" without the ROM's index, and a guessed `Rom{k}` would mis-key ROM source maps. `rom_select()` is `cpu()`, `Rom{i}` and `DivMmcRam{b}` reads are `Unsupported` (no command names them). A RAM slot is `Page{v}`.
- `CMD_CONTINUE` goes out with eleven payload bytes (DeZog's and dezogif_ng's length): at #515 all zero, no temporary and no alternate command; #516 puts the step's temporaries in bytes 0-5 (alternate command still 0).
- The served set over a target was fourteen capabilities at #515 (`Run`, `Pause`, `ExecuteBreakpoints`, `Watchpoints`, `CommandsWhileRunning`, `MemoryWhileRunning` added to the #513 set); `InstructionStep` and `RunToCursor` waited for R2.4, which made it sixteen. Five #513 rows pinned the interim set and moved with it: TGT-01-13, -14, -18, TGT-02-02, -16.
- One reconcile in `gates_changed()` mirrors the subscription table into the target (one target object per distinct key; a disabled entry is removed, not filtered; a full-range watch is two target watches). A stop goes through `deliver_to_subscribers()`, and one nothing claims is resumed at once unless a `pause()` was made since the last resume.
- The cache is dropped at every resume, at every `service_once()` while running, and after anything that can move memory (a NextREG or port access, a slot write); the first read after a stop sends the registers and the memory around PC and SP in one round trip. A memory write is pipelined with the re-read of the lines it touched in the same view and drops the cached lines of the other view (and every other Cpu line, which an aliased slot would serve stale); a NextREG or port access drops the whole cache. One `NTF_PAUSE` is owed per `CMD_CONTINUE` and per `CMD_PAUSE` sent to a target believed paused.
- A lost link, a timeout or a reply of the wrong length makes every verb `Unsupported` (never `RefusedUnavailable`) and empties the capabilities with "link lost: ...". IFF1/IFF2 and sprite writes are `Unsupported` (CMD_INTERRUPT_ON_OFF sets both flags; no command writes sprites). A non-jnext profile gets an empty capability set until the dezogif_ng profile sub-issue.
- A NextREG line of 16 is fetched with 16 pipelined frames, so with the jnext window of 15 the first reply arrives after 15 of them.

**Delivered (#522, Stage A)** (`DzrpTarget`'s dezogif_ng profile, `DzrpClient`'s open-ended `CMD_PAUSE`, `test/remote/fake_dezogif.{h,cpp}`; rows `DZC-PAU`, `RTG-DZG`, `RTG-SMB`). Deviations from the design text and corrections to section 2.4, read from dezogif_ng @ eb58524:

- Patches are client-owned, temporaries included (D1): `CMD_CONTINUE` always carries eleven zero bytes, so the stub's own temporary records are never used. The stub's MANUAL break path (`mf.asm`) does not clear them, and `set_tmp_breakpoint` keeps a stale record when the byte is already 0xC7.
- Every patch is sent as a long address (`addr`, `bank + 1`), never a 64K one (D2), and restored by the same long address, so a program that remaps the slot cannot send the restore to the wrong bank.
- CMD 14 writes UNCONDITIONALLY (the spec's "only if 0xC7" is not implemented): the client reads the byte first and leaves a rewritten one (D3).
- The stop is classified from the client's patch records; the reason byte is trusted only for MANUAL (D4). NTF_PAUSE's bank byte is read from the live MMU and says 0x5F for slot 7: the page comes from the patch.
- The gate's set stays 1-23, 40, 41 (D5, DZC-ID-03 unchanged); the target's own use set is 1, 2, 3, 4, 6, 7, 8, 9, 10, 11, 13, 14, 16, 17 (and 20/21 for a port verb).
- A `CMD_PAUSE` sent while the program runs is open-ended on the client (D6): retired at a drain stop, or a response timeout after a manual one; one late empty reply is dropped.
- An edit while running is an absorbed pause that applies only the edit's delta (D7); with the PC break dead the edit is queued and "pending" is a warning line (D8). Reserved pages are 91-94 (D9: 93 is rewritten by `copy_modify_altrom` like 92); slot 0 must stay ROM (D10). ROM breakpoints stay refused although the stub can patch the Alt ROM (D11); no port guard, documented in the developer guide (D12). No debuggee clears on SP, PC and slots 1-7 written this session (D13). Disconnect while running pauses, restores, closes (D14); the snapshot stays while running (D15); a patch at the interrupted PC is kept at an absorbed pause (D16).
**Delivered (#522, Stage B)** (temporaries, the step-off, the step rules; rows `RTG-DZG-08`, `-14`, `RTG-SMB-03`, `-04`, `-11`, `-15`, `-16`, `-19`, `-20`, `-21`, `-28` to `-32`):

- `InstructionStep` and `RunToCursor` are claimed once a debuggee exists. A step's temporaries are client patches in the CMD 13 (D1), so a Pause, a disconnect or a hit leaves no `RST 0` in the program.
- A continue from a breakpoint steps off it with a one-shot patch on the instruction's successors (never the PC); that stop is absorbed, and a Pause asked meanwhile is honoured as the user's stop.
- Departures from the sub-issue plan: an `RST $08` at the PC rewrites a step's set (the successors name PC+1 or the ROM's 8) to PC+2 only, but leaves a run to a cursor elsewhere as asked; a Single Step of `RST $08` lands on PC+2 while the facade's record of the step's temporaries says 0x0008: `service_target_stops` takes that `Temporary` stop through its `Other` arm, but a Step, Over or Out verb reports its own reason first, so `state()` still says Step (read from `Debugger::state()`; a row cannot tell the two apart).

#### Sub-issue 6: instruction stepping by temporary breakpoints

- [x] **R2.4** One successor function, oracle-tested against jnext's Z80 core, and Step Into / Over / Out / Run to Cursor on a remote target

**Delivered (#516)** (`src/debug/step_successors.{h,cpp}`, `step_successors_test`; rows `RTG-STEP` in `remote_target_test`, `TGT-06` in `debug_target_test`). The served set over a target is now sixteen (the whole first group). Single Step is synchronous, bounded by the response timeout and then a pause (`DI : HALT` lands on the HALT, as locally); Step Over, Step Out and Run to Cursor are asynchronous; every verb answers `RefusedRunning` on a running remote and `JP (C)` is refused. `Target::resume(Temporaries)`, `Target::wait_stop()` and `TargetStop::Why::Temporary` were added. Step Over of an esxDOS `RST $08` arms pc+1 and pc+2 locally and remotely. Divergences from the local step, pinned on both sides: an interrupt taken during a remote step runs its handler to completion before the step ends; a prefix chain longer than the core's 65-prefix slot is one remote step but one local step per slot; a stop on a watchpoint during a Single Step reports the watch, as locally; DZRP cannot express a pause inside a prefix chain, so a step from such a PC is computed without the pending prefix. Section 11's Step row: an interrupt taken during the step runs to completion.

#### Sub-issue 7: connect UI, `--remote-target` and Preferences

- [ ] **R2.5** Connect and disconnect in the GUI: Debug > Remote Target dialog, errors, lost link, reconnect
- [ ] **R2.6** CLI and Preferences: `--remote-target`, `remote.*` keys in `src/platform/config_keys.h` (`KeyId` + `KEYS[]`), man page, `make cli-check`

#### Sub-issue 8: remote jnext end to end: functional rows and docs

- [x] **R2.8** Functional rows: `remote-jnext-func` (test probe over TCP) and `remote-qt-func` (GUI started with `--remote-target`)
- [x] **R2.9** Docs: user guide page, developer guide chapter, FEATURES.md

**Delivered (#518)** (`test/remote/remote_target_probe`, `remote_probe.{h,cpp}`, `RTP-01..07` in `remote_target_test`; rows `remote-jnext-func`, `remote-qt-func`; user guide page 19, developer guide 3.10.8). Deviations from the design text above:

- The user guide page is `19-debugging-a-remote-target.md`: page 18 was taken by "Starting from the command line".
- `remote-qt-func` was written by #517 (the `--remote-target` wiring, later-wins order, loss and exit 0) and is EXTENDED here, under `QT_QPA_PLATFORM=offscreen` and not `xvfb-run -d`: the row reads log lines and DZRP traffic and needs no X, so it is `os=linux` as #517 declared it (the probe row is the one that runs on all three OSes). Its target is a jnext on a NEX with no SD card (`--no-sdcard --debugger --load`, held at the NEX entry): a second jnext on the same card is refused by the card lock, even read-only. The row now also asserts that the GUI's log says its window is on the remote at the NEX header's entry PC, and that the GUI's own DZRP server still serves a client after the loss.
- The probe builds on `RemoteSession` (#517), not on its own connect loop, and shares only `dzrp_probe`'s strict number parsers with the R0.5 tool. The scenario `jnext` has 17 steps; the first failed step ends it and the session is still closed. `RTP-01..07` run its logic in-process against a known fault each.
- One log line, `remote target: window on "NAME" at ADDR, paused at $XXXX`, comes from `RemoteSession::note_shown()` (the debugger layer may not include `core/log.h`), called by the manager when the switch has succeeded.
- A `once` breakpoint is disabled after its hit, not removed from the subscription list: the probe checks that it is no longer live, and that the Step Over that lands on its address is not stopped by it.
- Finding fixed on the way: a stop whose `NTF_PAUSE` the client routed during the ack of a `CONTINUE` was reported as a pause before the facade had taken it, so a false condition (and every Step Out iteration) pushed a spurious `Paused`; over a real socket the first push ended the probe's wait early. `DzrpTarget::run_state()` now counts a queued or untaken stop as running (`RTG-RUN-24`).
- The loopback timing (section 12's "measure in R2.8") is in `doc/testing/REMOTE-TARGET-VALIDATION.md`, section 3.

**Delivered (#524)** (`test/fixtures/dezogif_ng/`, `remote_target_probe --scenario dezogif`, rows `RTP-DZG-01..06`, `RTG-DZG-17`, `RTG-DZG-18`; the row `remote-dezogif-wifi-func`; user guide page 20, developer guide 3.10.8). Decisions and deviations:

- The WiFi ROM only (D25), build 00.27 at dezogif_ng `2b19ddb`, rebuilt reproducibly (the recipe is in the fixture's README) and pinned by sha256; the owner approved committing it with dezogif_ng's `LICENSE` and `NOTICE` copied verbatim (2026-11-29).
- One boot, three phases in one row: the recorded R0.5 facts (`dzrp_client_probe`), the 19-step facade scenario (the program is the #518 one, in a NEX the probe builds with `nex_writer.h` and uploads with `upload_program`), and the reset premise of the send gate (`--send-unsupported 24`). The row also reads the stub's frames from the jnext log (`esp01=trace`) for the order of a poll break's `NTF_PAUSE` (#48) and the bank byte of a stop.
- The guest's port is fixed, so the row binds a free random loopback address (127.0.0.1 where only that exists) instead of competing for 127.0.0.1:11000; it keeps the `serial` tag.
- Not exercised by the scenario: dezogif_ng #47 (the `NTF_PAUSE` bank byte of a stop at 0xE000 and up), because its program never stops there; the client never uses the byte (`RTG-SMB-06`).
- `FakeDezogif` models both orders of the poll break (`pause_reply_first`: 00.27), and a command that resets the stub (`reset_next`).
- `doc/testing/REMOTE-TARGET-VALIDATION.md` section 4 compares the emulated stub with the owner's KS2 and records the 00.27 run on it.

### Phase R3: source-level debugging on a remote target

#### Sub-issue 9: remote program, sidecars and build match

- [x] **R3.1** Program and sidecars for a remote target; fetch identity from the MMU slots
- [x] **R3.2** Build-match check at connect and after a load: target code bytes against the program file

**Delivered (#519)** (`debugger_source.cpp`: `Impl::remote_identity()`; `SourceMap::code_spans()`; `NexLoader::bank_data()`; rows `RSRC-` in `remote_target_test`, `TGT-07` in `debug_target_test`, `NEXB-DATA` in `nex_loader_test`). Deviations from the design text above, and decisions the later sub-issues build on:

- The build match is the facade's own identity rule on a non-local facade (the non-local branch of `verify_identity()`), so the sidecar attach, the hand load and the user's map are judged by one rule and no verb was added to the frozen `debugger.h`: a verdict is reported through `SidecarLoad::problem`, `SourceMapLoad::identity`/`error` and `source_map_status()`. Confirming is the existing hand load (`load_source_map(path, true)`), which the GUI's "Load it anyway?" dialog already offers.
- It compares the program file when it is a NEX (its banks, through `NexLoader::bank_data()`, re-read at every judgement) and the map's own binary identity (a "bare binary with a map" has no load address but through its map). Only **code** ranges count: z88dk data, bss and smc lines are source-mapped too and a running program writes them. A page the file lacks, a read that failed, or a space that is not a RAM page is "not compared", never a mismatch.
- `PhysicalMemory` served: each page holding code is read once, whatever the slots map. Otherwise (dezogif) the page is read where a slot shows it now, and a page mapped nowhere is not read.
- A target with no `Core` registers (no program loaded, a lost link) gets nothing loaded and nothing read; the caller loads again once there is state (the upload does). A target judges at the call: a tape program or a `verify_at_first_execution` map is never pending, a dot command's map is refused.
- Line breakpoints work on a target: a start is a page-qualified `Execute` held under its page (DZRP `bank+1`), and a breakpoint stop in a known page carries `Page{page}` as the event's space.
- Moved: the `remote.program` key, its dialog field and the call at connect go to #517 (the facade call is `load_program_sidecars()`); the "MMU only" label in the Disassembly goes to #514's capability surface.

#### Sub-issue 10: source line stepping on a remote target

- [x] **R3.3** Source line stepping (Into, Over, Out) by exit-point breakpoints

**Delivered (#520)** (`debugger_source_remote.cpp`, `source_step_walk.{h,cpp}`, `stack_walk.{h,cpp}`, `debugger_remote_stack.cpp`; rows `SSW-`, `SWK-`, `TGT-08`, `TGT-09`, `RSSTEP-`, `RCS-`). Source Step Into, Over and Out and Source "Run to Here" work on a target. Deviations from the design text above, and decisions the later sub-issues build on:

- A step is a loop of legs (one `CMD_CONTINUE` to the statement's exits; the first two as temporaries, the rest `CMD 40` breakpoints, diffed from leg to leg). Depth is the local `CallStack` kept as a shadow and fed every instruction the engine single-steps; a call made where no boundary can end the step runs between a breakpoint at its return point and a read watch on its return slot (`frame_fate()` decides what a stop there meant). Without `Watchpoints` every frame instruction is single-stepped: exact and slower (what a dezogif target gets).
- The shadow is seeded from the target's rebuilt call stack, `Debugger::call_stack()` on a target (R3.4's walk, `walk_stack()`): `CallStack::reconstruct()` put a false frame one below the real slot on every z88dk fixture. `call_stack()` is rebuilt at most once per resume and revision; `Target::prefetch_cpu()` bounds its reads to two bursts. Step Out by return address is the Call Stack sub-issue's.
- `run_to_source_line()` arms every start as a transient page-qualified breakpoint and resumes with no temporaries; `state()` reads `RunTo` at any of `armed_targets`.
- The step is synchronous like Single Step: it ends at the response timeout with no stop (paused, logged; a `HALT` is named), at `REMOTE_SOURCE_STEP_LEG_LIMIT` legs, or on a lost link (`Unsupported`).
- Divergences from the local step: an interrupt handler runs through inside a leg (no stop in a mapped handler); the seed has no interrupt frames; code that leaves a call without reading its return slot is not seen by an opaque leg (the step ends at the timeout); a callee larger than the walk's budget that calls back into mapped code runs as an Over; a `JP (C)` at the PC refuses the step.

#### Sub-issue 11: stack walking and C variables on a remote target

- [x] **R3.4** Call stack by stack walking (assembler return addresses, C frame pointers); Step Out by return address
- [x] **R3.5** C variables on a remote target; bulk reads where the target advertises them
- [x] **R3.6** Tests and docs for remote source-level debugging (needs sub-issues 8 and 10 too)

**Delivered (#521)** (`debugger_control.cpp` `step_out`, `page_view.h`, `debugger_inspect.cpp`; rows `TGT-09-05..22`, `RCS-20..34`, `RCV-`, `RTPS-`, `RCS-QT-01`). The walk of R3.4 and `call_stack()` on a target are #520's (decision (b)); this issue is Step Out by return address, C values without page access and the probe.
- Step Out is one `CMD_CONTINUE` to the return address of the innermost walked frame plus a read watch on its slot where the target has watchpoints; no frame or an unbreakable address is the loop, which now enters calls once SP is above the armed SP (the local predicate). Divergences: a routine that consumes its return slot never stops on a target without watchpoints (Pause); from an interrupt handler it runs to the nearest CALL frame's return; the local Step Out stops at sccz80's `l_debug_pop_frame` RET inside the function, the remote one in the caller. RTG-STEP-12 was re-pinned to the by-return form.
- R3.5 is `read_page_view()`/`poke_page_view()`: a `Page{p}` is read or written through the lowest slot that shows it; none showing it is refused with "page N is not mapped now". Nothing sends a bulk command a peer does not advertise (`RCV-10`, `RCV-14`).
- R3.6 is the probe scenario `source` (12 steps, `RTPS-01..03`) and the `remote-jnext-func` row extended with it. Overlays (DivMMC automap, alt ROM, Layer 2) on a real Next show other bytes than the slot's page in the CPU view; the page view reads what the CPU sees.

### Phase R4: remote Next with dezogif_ng (proof of concept)

#### Sub-issue 12: dezogif_ng profile and simple-mode breakpoints

- [x] **R4.1** dezogif_ng profile: identity rule, static command set, never-unsupported and running-state send rules, IM and IFF unknown, reserved banks, bank views greyed (Q7)
- [x] **R4.2** Simple-mode breakpoints (CMD 13/14): set before continue, restore at stop, continue off a breakpoint, forbidden addresses, edits while running

#### Sub-issue 13: program upload

- [x] **R4.3** Program upload, part of the PoC (Q5): a NEX onto the target (CMD_WRITE_BANK or WRITE_BANK_MEM, SET_SLOT, SET_REGISTER)

#### Sub-issue 14: emulated dezogif_ng rig rows and real-Next docs

- [x] **R4.5** Emulated-rig rows: the vendored dezogif_ng ROM fixtures (Q4) in jnext, WiFi over the emulated ESP-01
- [x] **R4.7** Docs: "Debugging a real Next" user guide page, man page, developer guide

#### Sub-issue 15: hardware validation on the KS2 (owner)

- [x] **R4.6** Hardware validation on the owner's KS2 (board issue 4) over WiFi, with a latency record (owner)

(Sub-issue 16, the serial link, R4.4, was dropped by the owner on 2026-11-27, D25; the sub-issue and task numbers are not reused.)

### Phase R5: proof-of-concept verdict (owner decision gate)

#### Sub-issue 17: PoC verdict

- [x] **R5.1** PoC report: what works, what is missing, measured costs, the shim options (§9, R5.1)
- [x] **R5.2** Owner decision: a custom shim or not, and its scope. No shim code before it (decided 2026-11-30: (a), no shim, §9)

### Phase R6: custom shim (only if R5.2 says yes; not needed: R5.2 chose (a), #528 closed as not planned)

#### Sub-issue 18: custom shim (placeholder)

- [ ] **R6.1** Import dezogif_ng's sources under jnext's GPL, MIT notices kept, licensing record
- [ ] **R6.2** Build the shim in the tree, reproducibly, versioned in lockstep with jnext
- [ ] **R6.3** The standard DZRP 2.2.0 commands the shim lacks (24, 25/26, 28, 40-43 where feasible)

---

## Sub-issues and parallelization

Each sub-issue branches off the epic branch `epic486-remote-target` and merges back into it.
"Depends on" means the branch cannot be finished (and usually not started) before those are
merged into the epic branch; a note says where part of the work can start earlier.

| Sub-issue | Tasks | Depends on | Can run in parallel with |
|---|---|---|---|
| 1 DZRP client core | R0.2, R0.3, R0.4 | none | none (but see the note on R0.1 below) |
| 2 Hardware checkpoint (owner) | R0.5 | 1 | none (but see the note on R0.1 below) |
| 3 Target seam and capabilities | R0.1, R1.1, R1.2 | 2 (R1.1 waits for R0.5; R0.1 may start at once) | none |
| 4 Qt greying and retargeting | R1.3, R1.4 | 3 | 5, 6, 9, 10, 12, 13 |
| 5 `DzrpTarget` for a remote jnext | R2.1, R2.2, R2.3, R2.7 | 1, 3 | 4 |
| 6 Stepping by temporary breakpoints | R2.4 | 3, 5 (the pure successor function and its oracle suite may start after 3) | 4, 7, 9 |
| 7 Connect UI, CLI, Preferences | R2.5, R2.6 | 4, 5 | 6, 9, 10, 12, 13 |
| 8 Remote jnext end to end | R2.8, R2.9 | 6, 7 | 9, 10, 12, 13 |
| 9 Remote program, sidecars, build match | R3.1, R3.2 | 5 | 4, 6, 7, 8, 12 |
| 10 Source line stepping | R3.3 | 6, 9 | 4, 7, 8, 12, 13, 14 |
| 11 Stack walking, C variables, source docs | R3.4, R3.5, R3.6 | 8, 9, 10 (R3.4 and R3.5 need only 9; R3.6 needs 8 and 10) | 12, 13, 14 |
| 12 dezogif_ng profile, simple-mode breakpoints | R4.1, R4.2 | 5, 6 | 4, 7, 8, 9, 10, 11 |
| 13 Program upload | R4.3 | 9, 12 | 4, 7, 8, 10, 11 |
| 14 Emulated rig rows, real-Next docs | R4.5, R4.7 | 8, 12, 13 | 10, 11 |
| 15 Hardware validation (owner) | R4.6 | 11, 14 | none |
| 17 PoC verdict (owner gate) | R5.1, R5.2 | 15 | none |
| 18 Custom shim (placeholder) | R6.1, R6.2, R6.3 | 17, and R5.2 saying yes | none |

The parallel column is symmetric and lists no sub-issue that is a direct or indirect
dependency or dependant of the row. Work inside a sub-issue that can start before its
dependencies land is noted in the "Depends on" column: R0.1 (sub-issue 3) needs nothing and can
run beside sub-issues 1 and 2; the successor function of sub-issue 6 needs only sub-issue 3;
R3.4 and R3.5 (sub-issue 11) need only sub-issue 9.

**Critical path:** 1 -> 2 -> 3 -> 5 -> 6 -> 12 -> 13 -> 14 -> 15 -> 17. Two side chains join it
and must not fall behind: 3 -> 4 -> 7 -> 8 (sub-issue 14 needs the probe rows of 8), and
5 -> 9 -> 10 -> 11, with 11 also after 8 (sub-issue 15 validates source stepping and C variables on the KS2). The two
owner-run steps (2 and 15) are on the path, so their timing is the owner's to plan; sub-issue
3's R0.1 inventory and sub-issue 6's successor function are the work that can be done ahead of
them. The host runs at most three builds or test runs at a time, so at most three branches are in active build and test together.

---

## 1. Sources and evidence

Every claim about code cites a path and a symbol in the tree named; line numbers are as of the
date above.

| Source | Where | State read |
|---|---|---|
| jnext | this repository | `main` @ `ad916bc6d` (v1.3.5) |
| dezogif_ng | `~/src/spectrum/dezogif_ng` | `eb58524`, build `0026` (the KS2 and the fixtures run `2b19ddb`, build 00.27), MIT since `4f988b9` |
| maziac's dezogif (upstream of dezogif_ng) | the same checkout, remote `upstream` | fork point `dee4255` (`fbb3629` "Version 2.2.1"); `upstream/main` @ `71c7ad0` (2026-09-10, `v2.3.0-rc2`) |
| DeZog (source, not the bundle) | `~/src/spectrum/dezog.jorgegv` | fork branch `zxnext-socket-transport` @ `6b46a0c1`; `upstream/main` @ `0de07af6` (3.8.0-rc7) |
| DZRP specification | DeZog `design/DeZogProtocol.md` | `upstream/main` @ `0de07af6`, DZRP 2.2.0 |
| Existing designs | `doc/design/DEBUG-SUBSYSTEM-ARCHITECTURE.md`, `doc/design/debug-subsystem/dzrp-frontend.md`, `doc/design/SOURCE-LEVEL-DEBUGGING.md` | as on `main` |

dezogif_ng was found and read; nothing below about it is from memory. Statements about it that
rest on its own documentation rather than its source are marked **(doc)**; statements that
nobody has measured are marked **(unmeasured)**.

---

## 2. What exists today

### 2.1 The debugger: one facade over one emulator

- `jnext::dbg::Debugger` (`src/debug/debugger.h`) is the one facade every frontend holds. Its
  header says it is FROZEN: "additions are by owner decision only" (banner, lines 12-14).
- All of its state is `Debugger::Impl` (`src/debug/debugger_impl.h`), which holds
  `Emulator& emu`. Each loop owner builds exactly one: `QtApp` (`src/gui/qt_app.cpp:322`),
  `SdlApp` (`src/platform/sdl_app.cpp:242`), `HeadlessApp` (`src/platform/headless_app.cpp:57`).
- The Qt panels hold `jnext::dbg::Debugger*` and never `Emulator*` (`src/debugger/*_panel.h`;
  `video_panel.*` and `debugger_window.*` name `Emulator` only in comments and in one menu
  label, "&Attach to Emulator Window", `debugger_window.cpp:983`). Across
  `src/debugger/` they call **99 distinct facade methods** (grep of `dbg_->`, `dbg.`,
  `backend().` call sites). The most used are host-side: `source_map` (28 sites),
  `source_page` (16), `symbols` (13); the machine reads are `state` (19), `mmu_slots` (11),
  `registers` (10), `memory_reader` (8), `nextreg_peek` (6).
- **The host-side half already reads the machine mostly through the facade.** In
  `src/debug/debugger_cvalues.cpp` there is no `emu.` use at all (C values are built on
  `peek()` and `registers()`); `debugger_cframes.cpp` has one (`emu.call_stack()`), and its
  banner already describes a no-tracker path: "Without tracker frames the entry bytes of frame
  0 and the saved frame pointers of the older frames supply it."
- **Where the host-side half reaches the emulator directly** (what R1.1 must move behind the
  seam): `Debugger::source_step()` (`src/debug/debugger_source.cpp`, the forward loop) calls
  `impl_->emu.debugger_step()` up to `SOURCE_STEP_LIMIT` times and takes call depth from
  `impl_->emu.call_stack()`; the fetch identity comes from `emu.predict_fetch()`; source
  history reads `emu.trace_log()`; time is `emu.clock()`.
- Panels refresh on `Paused` and on a ~4 Hz throttle while running; `DebuggerManager`
  (`src/debugger/debugger_manager.h`) pulls `state()` every tick
  (`DebuggerManager::check_breakpoint_hit()`) and opens the window on any pause it has not
  shown.
- Single-threaded: everything runs on the emulation thread, inside the loop owner's tick and
  `Debugger::pump()` (architecture §5). A remote server is a `dbg::Service` the pump drains.

### 2.2 The DZRP server, and why it is not a client

- `jnext::remote::dzrp::DzrpServer` (`src/remote/dzrp/dzrp_server.h`) answers **DZRP 2.2.0**,
  machine ZXNEXT, name `"jnext v<version>"` (`dzrp_server.cpp`, `cmd_init`). Its command table
  `DzrpServer::COMMANDS[]` (`dzrp_server.cpp:165-198`) serves 1-12, 15-21, 23-28, 39-43, 50-51;
  **not** 13/14 (`CMD_SET_BREAKPOINTS`, `CMD_RESTORE_MEM`, the hardware dialect) and not 22
  (`CMD_EXEC_ASM`). So a jnext target speaks DZRP's **normal mode** (breakpoints owned by the
  remote, CMD 40/41).
- The framing is half a pair: `dzrp::FrameParser` (`src/remote/dzrp/dzrp_frame.h`) parses
  **commands** and `encode_response()` builds **responses**. A client needs the other half.
  The header records the trap: the two length conventions differ (a command's length counts
  the payload only, a response's counts from the sequence byte).
- The transport is server-only: `remote::Server` (`src/remote/transport.h`) owns a listener and
  admits one client. Outbound connections exist elsewhere: `esp::EspTransport::begin_connect()`
  through `esp::make_socket_transport()` (`src/esp01/include/esp01/esp_socket.h:258`, `:467`),
  non-blocking, name lookup inside `poll()`, Windows-twinned, used by the ESP-01 emulation.
  Its `AddressPolicy` (`:155`) denies loopback by default, which a debugger client must not.
- No host serial-port code exists. The only termios use is the pty end of the joy-port cable
  (`src/peripheral/joy_uart_link.cpp`, POSIX-only).

### 2.3 Benches jnext already has for a Next-side stub

- `JoyUartLink` (`src/peripheral/joy_uart_link.h`, GH #252) is the PC end of a joy-port serial
  cable; `--joy-uart-pty` (`src/core/cli_options.h:446`) allocates a pty "the form a serial
  client such as DeZog opens".
- The ESP-01 emulation serves `AT+CIPSERVER` on a host socket, bound by `--esp-listen-address`
  (`cli_options.h:588`). dezogif_ng's own bench (`test/run-dzrp-stub.sh`) installs the WiFi ROM
  as the Multiface ROM on a card copy with `mcopy` (`:428`), runs headless jnext, raises the
  NMI with `--delayed-nmi-frames` (`:482`; `cli_options.h:789`) and talks DZRP to
  `127.0.0.1:11000`.
- `--sdcard-file-add FILE --sdcard-file-dest PATH` (`cli_options.h:300`) copies a file onto a
  card and exits (`main.cpp`, the `sdcard_file_add_count > 0` arm returns after the copy), so
  R4.5 can install the ROM with jnext's own mechanism instead of mtools.
- `test/dzrp/` holds dezogif_ng's Python DZRP client and conformance suite, copied at
  `709ae7d` (`doc/testing/DZRP-VALIDATION.md`).

### 2.4 dezogif_ng, read from its source

| Fact | Evidence |
|---|---|
| It is the Multiface ROM (`enNextMf.rom`), entered by the NMI button or, for a PC-initiated Pause, by a Copper-raised NMI | README; `doc/ZXNEXT-REMOTE-DEBUG-STUB.md` §2, §4.3 |
| Answers **DZRP 2.1.0**, machine 4, name **`"dezogif v2.2.1"`**: `PRG_VERSION` is upstream's version string, which the fork "has never moved" | `src/commands.asm:26-35`, `cmd_init.response`; `src/data_const.asm:11-19` |
| Serves commands **1 to 23** only through its jump table, plus 40 (answers id 0 = refused) and 41 (acknowledged) | `commands.asm` `cmd_jump_table` (`:41-65`), `get_cmd_pointer.not_supported` (`:117-126`), `cmd_add_breakpoint` |
| **No** 24 (`GET_SUPPORTED_COMMANDS`), 25/26 (bank memory), 27/28, 39, 42/43 (watchpoints), 50/51 (state) | same; `:74-77` "not supported, and silent" |
| **An unsupported command ends the session**: `cmd_not_supported` sends no reply and jumps to `drain_main`, which falls into `main`, which "RE-INITIALISE[S] THE DEBUGGEE'S SAVED STATE": only `prgm_state` (to `PRGM_IDLE`), the clock speed, the interrupt state, the layer 2 port and the slot 0 backup; PC, SP and the general registers are left as they were | `commands.asm` `cmd_not_supported`; `src/main.asm:117-147` |
| Breakpoints are client-owned `RST 0` patches: CMD 13 sets a list and returns the original bytes, CMD 14 restores them (the spec says only where the byte is still 0xC7; **dezogif_ng writes unconditionally**, so the client verifies first, #522; build 00.27 restores only over 0xC7, dezogif_ng #46, but answers the same `CMD_INIT`, so the check stays, R5.1) | `cmd_set_breakpoints`, `cmd_restore_mem`; `doc/DEZOG-BREAKPOINTS-DESIGN.md` §1, §3 |
| CMD_CONTINUE takes up to two temporary breakpoints, patched by the stub | `cmd_continue` |
| `CMD_PAUSE` only acknowledges; the stop itself comes from the Copper-NMI poll while running | `cmd_pause` banner |
| **While the program runs, any received byte is a break or nothing.** With the async break armed, the per-frame poll breaks on ANY byte (reason `MANUAL_BREAK`; it cannot tell a `CMD_PAUSE` from the ESP-01's unsolicited `CONNECT`/`CLOSED` lines), and only then is the command read; with the break off (a Copper-using program without the two instructions, the "C" key) nothing reads the link and the command times out | `doc/ASYNCHRONOUS-BREAK-DESIGN.md` "BREAK ON ANY BYTE"; README (doc) |
| Sprite attributes and patterns (18/19) are "answered but empty"; palette and clip (16/17) are served | `cmd_jump_table` comments `:60-61` |
| Reserves 8K banks 91 (loopback), 92 (temp), 94 (MAIN, refused by CMD_WRITE_BANK); runs MAIN in slot 7 and uses slot 6 as a swap window while stopped | `src/constants.asm` `LOOPBACK_BANK`, `TMP_BANK`, `MAIN_BANK`, `MAIN_SLOT`, `SWAP_SLOT`; `cmd_write_bank` banner |
| Reports slot 7 from its backup and slot 0 as ROM while stopped | `cmd_get_registers`; `SLOT_BACKUP` struct comment |
| Patches the 48K ROM into the Alt ROM (bytes 0x0000-0x0007 and 0x0066-0x0073) so ROM code can be stepped | `src/altrom.asm` `copy_modify_altrom` |
| **`CMD_INIT` writes the machine's slots** (confirmed on the KS2, R0.5): `slot_backup.slot0` = ROM, `slot_backup.slot7` = 1, and NR 0x51-0x56 = ROM, 10, 11, 4, 5, 0 (the ZX128 defaults), also on a re-attach to a live debuggee. The slots a client reads right after `CMD_INIT` are that table, not the interrupted program's mapping. The client-visible slot 7 (the one `CMD_READ_MEM` pages in for 0xE000-0xFFFF) is the backup value 1; NR 0x57 reads 0x5E (`MAIN_BANK`), the stub's own slot 7 | `commands.asm:150-166`, `:712-720`; `constants.asm:15,17`; `REMOTE-TARGET-VALIDATION.md` §1.2, §1.3 A |
| **A session starts with no debuggee** (D24). Registers are saved only by an NMI over a RUNNING debuggee (`.break_into_debuggee` then `save_registers`) and by `dbg_enter` (an RST 0 breakpoint), and written by `CMD_SET_REGISTER`; with `prgm_state` `PRGM_IDLE` the NMI re-initialises the stub or returns at once. So the registers read after a FRESH entry from NextZXOS are the zero initialisers of `backup.*` (observed on the KS2), but after a previous session (`CMD_CLOSE`, an error through `drain_main`) they are that session's stale values: zero is not a property of every session, so "no debuggee" is a client-side per-session state, never inferred from register values. `CMD_INIT` sets `PRGM_LOADING`; a `CMD_CONTINUE` before SP and PC are set would resume whatever `backup.*` holds (source only, not tried on hardware) | `mf_rom.asm:386-423`; `mf.asm:105-112`; `breakpoints.asm:144-146`; `data.asm:68-91`; `main.asm:142-156`; `commands.asm` `cmd_init`, `cmd_continue`, `cmd_close`; `backup.asm:58-145`; `REMOTE-TARGET-VALIDATION.md` §1.3 B |
| UART build: 921600 baud on the joy port, each message preceded by 0xA5 | `constants.asm` `BAUDRATE`; `transport_uart.asm` `TRANSPORT_MESSAGE_START` |
| WiFi build: TCP server on port 11000 via the ESP-01, link up to 460800 baud, about 6.6 ms round trip and 20 KB/s | README (doc) |
| PC Pause works over WiFi, and over the cable on joy port 2 only; the serial break "has not run on hardware" | README (doc); dezogif_ng #43 |
| A program that uses the Copper loses the async break unless it carries the two instructions itself; the "C" key turns the break off | README; `doc/ASYNCHRONOUS-BREAK-DESIGN.md` §0.1 (doc) |
| Needs core 03.01.10 or later (stackless NMI) and a Multiface-enabled config | README (doc) |

### 2.4a maziac's dezogif, the upstream: what `CMD_INIT` cannot tell apart

| Fact | Evidence |
|---|---|
| At the fork point the upstream answers **byte-identically** to dezogif_ng: DZRP 2.1.0, machine 4, `"dezogif v2.2.1"` | `git show dee4255:src/commands.asm` (`DZRP_VERSION` 2.1.0); `dee4255:src/data_const.asm` `PRG_VERSION` |
| But it routes **`CMD_PAUSE` (7)**, 18 and 19 to `cmd_not_supported`, so on that stub a Pause resets the session exactly as an unknown command does on dezogif_ng | `dee4255:src/commands.asm`, `.pause: defw cmd_not_supported ; 7, not supported on a ZX Next` |
| The upstream today (`71c7ad0`) answers **DZRP 2.2.0**, `"dezogif v2.3.0-rc2"`, and serves `CMD_GET_SUPPORTED_COMMANDS`; its bitfield is 1-4, 6-17, 20-24 (no 5, 18/19, 25/26, 28, 39-43) | `upstream/main:src/commands.asm:27-29`, `:65`, `cmd_get_supported_commands` |
| It emits `NTF_LOG` (notification 2) | `upstream/main:src/dbg_send_log.asm`, `SEND_NTF_LOG` in `cmd_close` |
| **Neither upstream version has a TCP transport**: both are UART-only (`src/uart.asm`; no `transport_esp.asm`). The WiFi transport is dezogif_ng's addition | `git ls-tree dee4255 src/`, `git ls-tree upstream/main src/`; dezogif_ng README "What this fork adds" |
| DeZog 3.8 requires a 2.2 remote | DeZog `upstream/main:src/remotes/dzrptransport/dzrptransportremote.ts:60`, `:630-635` |

So `CMD_INIT` alone cannot tell dezogif_ng from the upstream at the fork point, and the
difference matters (Pause). The **link** can: a 2.1.0 `"dezogif ..."` reached over TCP can only
be dezogif_ng's WiFi build. jnext supports no cable (owner, 2026-11-27, D25), so every
`"dezogif ..."` that is not 2.1.0 over TCP is refused. §3 turns this into the identity rule.

DeZog's client for this stub (`ZxNextSerialRemote`, `src/remotes/dzrpbuffer/zxnextserialremote.ts`)
adds the rules a client must keep: no breakpoint in ROM (bank 0xFE/0xFF) nor at 0x0000-0x0007
or 0x0066-0x0073 (`checkBreakpoint`); RST 08 is stepped as one instruction and a DJNZ's second
temporary breakpoint at the PC is dropped (`calcStepBp`); continuing from a breakpoint is two
continues, first stepping off with the hit address left unpatched (`sendDzrpCmdContinue`); IM
cannot be read back (`Z80RegistersZxNextDecoder` returns NaN).

### 2.5 What DZRP cannot carry, for any remote

- `CMD_GET_REGISTERS` has no IFF1, IFF2, HALT state, MEMPTR or Q (spec, `CMD_GET_REGISTERS`).
- There is no reset, no load, no time (cycle, frame, raster), no trace, no history, no
  coverage, no Copper and no audio command.
- `CMD_CONTINUE` carries at most **two** temporary breakpoints; its step-over and step-out
  "alternate commands" are specified but "At the moment there are no plans to implement" them.
- DZRP 2.2.0 makes `CMD_GET_SUPPORTED_COMMANDS` mandatory **for remotes that answer 2.2.0**,
  so probing with it is safe there (jnext); a 2.1.0 remote such as
  dezogif_ng has no way to say what it supports, and probing it destroys its session (§2.4).

---

## 3. Architecture

```
  Qt debugger window (panels, actions)          holds ONE Debugger* at a time (R1.4)
        |                                   |
  Debugger (local)                     Debugger (remote)            host-side half, ONE code:
   symbols, source map, C values,       the same class              symbols, sources, C frames,
   conditions, stepping strategy                                    conditions, step strategy
        |  Target (R1.1)                    |  Target
  LocalTarget -> Emulator              DzrpTarget (jnext_remote)
                                            |  DzrpClient (R0.3)
                                            |  link: TCP (R0.4) | memory pipe (tests)
                                       remote jnext (DzrpServer)  |  real Next (dezogif_ng)
```

- **The seam is below the facade** (decision D1). `Debugger` keeps its published API and gains
  a constructor over a `Target`; the machine half of `Debugger::Impl` moves behind
  `Target`, with `LocalTarget` holding today's `Emulator` code unchanged. A remote session is a
  **second `Debugger` instance** over a `DzrpTarget`; the local one keeps serving the local
  emulator, its servers and its scripts.
- **The host-side half runs in jnext for every target** (D2): symbols, the source map, C
  variables and frames, breakpoint conditions and handlers, and the stepping strategy read the
  target only through `Target`'s primitives. That is the 2026-11-11 design: the target supplies
  registers, memory, banking, address breakpoints and continue/pause.
- **Capabilities are the target's answer, not the GUI's guess** (R1.2). `Debugger::capabilities()`
  returns a bitmask plus a reason string per missing capability; every verb a target cannot
  serve returns `Result::Unsupported` (already in `result.h`), never a silent no-op.
- **Synchronous reads over a slow link** (D3). Panels read synchronously, as today. `DzrpTarget`
  keeps a **stop-time snapshot**: at every stop it fetches, pipelined in one burst, the
  registers and slots, the memory windows the panels show first (around PC, around SP, the
  watch and C-frame ranges) and the NextREGs the MMU panel needs. A read outside the snapshot
  is a bounded blocking fetch at 256-byte granularity, cached until the next resume. A write
  goes through at once and updates the cache. While the target runs, the snapshot is stale and
  marked so; a jnext target also answers reads while running, dezogif_ng cannot (the stub is
  not executing).
- **Pumping.** `DzrpTarget` is the remote `Debugger`'s `dbg::Service`: the Qt adapter calls the
  remote facade's `pump()` from the same tick it already runs, so NTF_PAUSE arrives as a
  `Paused` the window reacts to exactly as to a local stop. No thread (architecture §5's
  reasons hold).
- **Waiting without a thread: the wait hook** (D17). A blocking fetch waits in a loop of
  `ClientLink::poll()` up to the response timeout, and every iteration calls a **wait hook**
  that the owner of the remote facade installs on `DzrpClient`: the LOCAL facade's
  `Debugger::pump(PumpBudget{})`. This is what makes a single-threaded process able to talk to
  a server it hosts itself: an in-process `DzrpServer` is a `Service` of the local facade and
  is drained only by its `pump()` (`src/remote/transport.h`, `Server`), so without the hook the
  loopback suite (R2.7) would wait for a reply that cannot come. In the GUI the same hook keeps
  the local jnext's own servers (a DeZog attached to it, say) served during the wait. The hook
  never runs frames and is never called from inside `run_frame()` or a LOCAL event delivery (a
  panel refresh is neither), so architecture §5's no-reentrancy rule holds; a wait started
  from inside the hook is refused. The connect and `CMD_INIT` phase is asynchronous (one step
  per tick) and never a blocking wait.
- **No session with oneself** (D17). The client's `CMD_INIT` program name carries a
  per-process random session token; a `DzrpServer` that receives a token of its own process
  answers error 1, and the client reports "this is this jnext's own DZRP server". Such a
  session has no use, and it would make every remote stop a stop of the machine running the
  window. The unit suites inject distinct tokens so the in-process loopback stays possible.
- **The local emulator stalls during a blocking wait.** One thread: while a fetch waits, the
  local emulator runs no frames. The stop-time burst exists to make that rare; each wait is
  bounded by the response timeout (§12).
- **Profiles, chosen from `CMD_INIT` and the link** (D4, D14, D19, D25). The client never sends a
  command outside its profile's set, because one unsupported command resets a dezogif_ng
  session (§2.4).

  | `CMD_INIT` answer | Link | Profile | Command set | Breakpoints |
  |---|---|---|---|---|
  | `"jnext v..."`, 2.2.0 or later | any | jnext | from `CMD_GET_SUPPORTED_COMMANDS` | normal (40/41) |
  | `"dezogif ..."`, 2.1.0 | TCP | dezogif_ng (only its WiFi build has TCP, §2.4a) | fixed, §2.4 | simple (13/14) |
  | any other `"dezogif ..."` (2.2.0 or later, or 2.1.0 over a link that is not TCP) | any | refused: the reason names the WiFi dezogif_ng stub as the supported one | none | n/a |
  | anything else | any | refused, naming the remote | none | n/a |

  Only the WiFi dezogif_ng is supported (owner, 2026-11-27, D25). When upstream dezogif gains a
  WiFi transport, a profile is added then. Every profile accepts `NTF_LOG` and logs it.
- **Nothing but Pause while a dezogif program runs** (D18). From §2.4: on the dezogif profile
  the send gate allows only `CMD_PAUSE` while the program runs; everything else waits for the stop, or is done inside an absorbed pause (R4.2).
- **Two breakpoint dialects** (D5), chosen by the profile and never mixed in one session (spec,
  "Modes"): normal mode (40/41, the remote owns the list) for jnext; simple mode (13/14, the
  client owns the list and patches around every continue) for dezogif_ng.

---

## 4. Phase R0: foundations

Goal: the client side of the protocol exists, is tested against the server's own code, and
changes nothing a user sees.

### R0.1 Target-seam inventory and header proposal

- **Design.** Classify each public method of `Debugger` (`src/debug/debugger.h`) as **machine**
  (dispatched to `Target`: registers, peek/poke, slots, NextREG, ports, run/pause/step,
  subscriptions, sprites, palette), **host-side** (unchanged: symbols, annotations, source map,
  C values, `source_step` strategy, exports), or **local-only** (refuses with `Unsupported` on a
  remote: rewind, trace, coverage, `render_layer`, copper, AY, input injection, capture, bookmarks,
  `load` through the loop driver, `reset`). Output: a table appended to this document and the
  proposed `src/debug/target.h` (published, std headers only, and added to `HEADERS` in
  `test/lint-debug-headers.sh:79-84` so the include-graph lint gates it like the other four)
  plus the facade additions: a constructor or factory over a `Target`,
  `capabilities()`, `target_info()` (kind, remote name and version, link text) and the register
  validity mask.
- **Files.** This document; `src/debug/target.h` (declarations only); `test/lint-debug-headers.sh`;
  `doc/design/debug-subsystem/b0-cap-traceability.md` gets the new CAP rows.
- **Tests.** None beyond compiling the header in the lint (`lint-debug-headers` row).
- **Acceptance.** Every method of `debugger.h` appears once in the table with its class and a
  reason, and the additions written match the set the owner approved (Q1, 2026-11-18: a
  constructor or factory over a `Target`, `capabilities()`, `why_unavailable()`,
  `target_info()`, the register validity mask, and `src/debug/target.h`); anything beyond that
  set goes back to the owner first.
- **Depends on.** Nothing (the inventory can start at once). Blocks R1.1.

### R0.2 Client framing

- **Design.** Add to `src/remote/dzrp/dzrp_frame.{h,cpp}` the inverse pair: `encode_command(seq,
  id, payload)` and an incremental `ResponseParser` that yields responses (seq 1..15 in the low
  four bits) and notifications (seq 0, first byte the id), with the same rules
  `FrameParser` enforces (16 MiB cap, chunk timeout from the last byte that advanced the frame).
  A `swallow_until(0xA5)` pre-stage for a serial dezogif profile was built here and then
  removed with that profile (D25); the WiFi build has no preamble.
- **Tests.** New suite `dzrp_client_test`, rows `DZC-01..`: round trips through the
  server's `FrameParser` and `encode_response()` (both directions, every length edge: 0, 1,
  2^16, the cap), truncated and stalled frames, a notification interleaved between responses,
  a leading 0xA5 or 0x00 being a length byte. Declared in `test/unit-tests.conf` with its count.
- **Acceptance.** The server's parser accepts every command the encoder builds and the client
  parser accepts every response the server's encoder builds, byte for byte.
- **Depends on.** Nothing.

### R0.3 Client session core

- **Design.** `jnext::remote::dzrp::DzrpClient` (`src/remote/dzrp/dzrp_client.{h,cpp}`): owns
  a link, sends `CMD_INIT` (version 2.2.0, name `"jnext v<version>"`), parses the reply into a
  `RemoteInfo{name, version, machine}` and selects a profile from §3's table (D4, D19:
  the answer and the link type). The name it sends carries the process's session token (D17).
  Keeps a pipelining window (configurable; default 15 for jnext, 1 for the dezogif_ng profile until
  R4.6 measures otherwise), a per-command timeout, a queue of NTF_PAUSE notifications, and
  logs `NTF_LOG`. **Every send goes through one gate** that refuses (1) a command outside the
  profile's set (the never-unsupported rule) and (2) on a dezogif profile, any command but
  `CMD_PAUSE` while the program runs (D18); a refusal is a client bug logged at error level.
  Blocking waits call the wait hook (D17) on every poll iteration.
- **Files.** `src/remote/dzrp/dzrp_client.{h,cpp}`; `src/remote/dzrp/dzrp_server.cpp`
  (`DzrpServer::cmd_init`: read the client name, and if it carries a token of this process
  answer error 1 before anything is attached or paused, as the malformed-payload path already
  does); a revision-log entry in `doc/design/debug-subsystem/dzrp-frontend.md` for that server
  change; the developer guide's DZRP server chapter
  (`src/doc/developer-guide/03-subsystems/10-the-dzrp-server.md`).
- **Tests.** `dzrp_client_test` rows over a scripted peer: version gate, each profile, unknown
  remote refused, sequence wrap 15 -> 1, a reply with a wrong sequence number (protocol error,
  link closed), timeout, NTF_PAUSE between a command and its reply, CMD_CLOSE on teardown. Gate
  rows: with the dezogif_ng profile, asking for command 24, 25 or 42 sends nothing; with a dezogif profile and the
  program running, any command but 7 sends nothing. Identity rows: each line of §3's table,
  including a 2.1.0 `"dezogif v2.2.1"` answer giving dezogif_ng over TCP and refused over a serial-kind link, and a 2.2.0 one refused over TCP, both with the remote's name and version and the WiFi dezogif_ng reason.
  Wait-hook rows: a blocking read to an in-process `DzrpServer` over the memory pair completes
  with the hook installed and times out without it; a wait started inside the hook is refused.
  Self-connection row: a server receiving its own process's token answers error 1.
- **Acceptance.** All rows green; against a real `DzrpServer` over the memory pipe (R0.4) the
  session opens and closes and the server's log shows one attach and one detach.
- **Depends on.** R0.2, R0.4.

### R0.4 Client links

- **Design.** A `ClientLink` interface (`src/remote/client_link.h`): `open`, `read`, `write`,
  `poll(wait_ms)`, `state`, `describe()`. Two implementations: `TcpLink` over
  `esp::make_socket_transport()` with a client `AddressPolicy` (loopback and private ranges
  allowed: the user names the host), `MemoryLinkPair` for the suites (two ends of an in-memory
  pipe, the second end handed to a `remote::Server` through `FakeListener`,
  `src/remote/fake_transport.h`). No new socket code (D13).
  A link never pumps its peer: in-process peers are served by R0.3's wait hook (D17).
  This task also ships `test/dzrp_client_probe`, the test-only driver R0.5 runs on the KS2 and
  R2.8's `remote_target_probe` grows from; it has one test-only switch,
  `--send-unsupported ID`, that bypasses the send gate for exactly one command (R0.5, Q10), and
  the product client has no such path.
- **Tests.** `remote_transport_test` gains `RLK-` rows: connect refused, connect timeout, peer
  close, partial writes, the memory pair against `remote::Server`. Windows: the TCP rows run in
  `make unit-test-win` (the esp twin is already there).
- **Acceptance.** Rows green in `make unit-test`, `unit-test-sdl`, `unit-test-win`.
- **Depends on.** Nothing.

### R0.5 Early hardware checkpoint (owner)

- **Goal.** Before R1 to R4 build on §2.4's source-derived facts, check the ones a session
  rests on against the real stub on the owner's Next: a **KS2, board issue 4**, running
  dezogif_ng's WiFi ROM (`make mf-rom-wifi`) over its ESP-01, the PoC link the owner chose (Q3).
- **Design.** The test-only driver of R0.4 (`test/dzrp_client_probe`). **Connect only while
  the stub is stopped**: press the NMI button first, so the debugger's screen is up; a TCP
  connect while the program runs makes the ESP-01 print `CONNECT`, which the async break takes
  as a break (§2.4). Then `tcp:<Next IP>:11000`, `CMD_INIT`, `CMD_GET_REGISTERS`, `CMD_READ_MEM`
  of a few ranges (around PC and SP, one in each slot), `CMD_GET_TBBLUE_REG` of NR 0x00 / 0x01 /
  0x50-0x57, all from the dezogif_ng set, and record the results. **Last, and once** (owner,
  Q10, 2026-11-18): send ONE unsupported command, `CMD_GET_SUPPORTED_COMMANDS` (24), the one D4
  forbids, with `--send-unsupported 24`; expect no reply within the response timeout and the
  stub back on its idle screen (`main` re-initialised); then reconnect and send `CMD_INIT` to
  confirm the stub serves a fresh session. Nothing else outside the set is ever sent.
- **Record.** A first section of `doc/testing/REMOTE-TARGET-VALIDATION.md` (R4.6 completes it):
  board (KS2, issue 4), core version (NR 0x01 and the boot screen), dezogif_ng build number (its
  banner), the `CMD_INIT` reply bytes, the register and memory values against what the Next's
  screen shows, and the round-trip time of each command.
- **Acceptance.** The record exists and states, for each of: the `CMD_INIT` answer (DZRP 2.1.0,
  `"dezogif v2.2.1"`), the slot reporting of `CMD_GET_REGISTERS`, `CMD_READ_MEM` returning the
  debuggee's bytes, and the one unsupported command (no reply, session reset, a fresh session
  served afterwards), whether the hardware agrees with §2.4. Any disagreement is folded into §2.4
  and the affected tasks before R1.1 starts.
- **Result (2026-11-27, KS2, core 3.02.01, dezogif_ng build 00.26).** `doc/testing/REMOTE-TARGET-VALIDATION.md`
  §1: the `CMD_INIT` answer, the slot reporting, the Alt ROM and 48K ROM reads and the silent
  reset AGREE with §2.4; round trip median 7.4 to 7.5 ms. NOT checked: `CMD_READ_MEM` returning
  a debuggee's bytes, because there was no debuggee (R4.6 checks it after an upload). New and
  folded in (§2.4, §11, R1.2, R2.1, R2.5, R3.2, R4.1, R4.3, R4.5, R4.6, §12, §13 Q11, D24):
  `CMD_INIT` rewrites the slots, and a session starts with no debuggee.
- **Depends on.** R0.3, R0.4. Blocks R1.1 (by owner decision 2026-11-17).

---

## 5. Phase R1: the target interface in the backend

Goal: the local debugger runs on the seam with no change in behaviour or speed, and the GUI
knows how to grey out what a target cannot do.

### R1.1 `Target` and `LocalTarget`

- **Design.** Implement R0.1's header. `Debugger::Impl` holds `Target& target` and, for a local
  target, `Emulator* emu` (null for a remote). Every machine method dispatches through the
  target; every local-only method returns `Unsupported` when `emu` is null. The `source_step`
  forward loop splits into a strategy (host-side) and a primitive ("step one instruction",
  "run with these transient breakpoints") the target provides; `LocalTarget` keeps the exact
  synchronous `debugger_step()` loop, so local behaviour is byte-identical. The hot loop
  (`Emulator::run_frame()`) is not touched: subscriptions still live in the `EventTable`.
- **Files.** `src/debug/target.h`, `src/debug/local_target.{h,cpp}`, `src/debug/debugger*.cpp`,
  `src/debug/debugger_impl.h`.
- **Tests.** Every existing suite unchanged and green in all four configurations
  (`make build-matrix`, `unit-test`, `unit-test-sdl`, `unit-test-win`, `unit-test-wasm`);
  `make bench` A/B on `build/gui-release-non-pgo` within noise; the debugger rows of the
  regression run as targeted rows (`dzrp-*`, `gdb-*`, `zrcp-*`, the Qt debugger rows).
- **Docs.** Developer guide 3.9 (`src/doc/developer-guide/03-subsystems/09-1-the-backend-api.md`):
  the seam and the three method classes.
- **Acceptance.** No test count changes except new rows; no behaviour change; bench within noise.
- **Depends on.** R0.1 (owner-approved header); R0.5 (the hardware checkpoint, owner decision 2026-11-17).
- **Measured (#513 Stage B).** The delivery path is unchanged by construction: `git diff` of
  `src/core src/cpu src/memory src/video src/audio src/peripheral src/port src/platform src/gui
  src/debugger src/remote` against the epic is empty, and `drain_boundary()`, `execute_gate()` and
  `deliver_to_subscribers()` compile at `-O2` to the same instruction stream as before (base and
  branch objects of `debugger_events.cpp` compared with `objdump`: the one difference is the
  displacement of the `emu` load, which is no longer the first member of `Impl`, plus padding).
  Wall-time, `build/gui-release-non-pgo` of the epic tip `81bb24f6b` against the branch, taken on a
  quiet host (1-minute load 0.7-2.2 from start to end of every run; it was 1.4-1.7 at the first
  pair): three sequential `make bench` pairs (the order of the pair swapped in the third) and one
  interleaved `ab-hotlatch` run. Branch-minus-base medians, per workload, run 1 / 2 / 3 (percent
  of T-states/s): boot-48k +1.5 / +1.3 / -1.2; boot-nextzxos +3.0 / +0.9 / +2.1; copper-demo -2.9 /
  -4.5 / +2.8; beast -2.9 / -0.8 / +3.1; bifrost -1.7 / -1.3 / +13 (a 32% spread); halt-idle-35 -2.3 /
  +0.2 / +5.8; halt-idle-28 -5.5 / -0.8 / +0.9; ctc-dac-28 -3.4 / -1.2 / +1.1. The sign changes from
  run to run and with the order of the pair, and the interleaved run (`test/bench/hotlatch-55809a6f7.txt`)
  gives U vs B +0.2% (boot-nextzxos), -1.7% (copper-demo), -3.4% (beast, spreads 6 to 12%),
  +0.3% (boot-48k): no consistent cost beyond the noise. Not a clean pass of the letter of the rule: no
  run of this host was free of VOID workloads (spread above 5%) in both trees. R1.1 is ticked on the
  codegen evidence above plus this.

### R1.2 Capability model

- **Design.** `enum class Capability` (published, in `target.h`) with one bit per capability of §11
  (two groups in an explicit order, not a row-for-row copy: see the note under section 11), `Debugger::capabilities()`, `Debugger::why_unavailable(Capability) -> std::string`,
  and a `RegisterValidity` mask beside `registers()` (IFF1/IFF2, IM, HALT, MEMPTR/Q), with
  `cycle` and `frame` of `RunState` valid exactly when the `MachineTime` capability is (D5 of
  the #513 plan: `inspect.h` is frozen, so no `RunState` field is added). `LocalTarget` reports
  everything.
- **Tests.** Backend suite rows: local reports all; a fake target reporting none makes every
  machine verb return `Unsupported` (one row per verb class) and never touches memory.
- **Acceptance.** No verb of a remote facade can silently succeed for a capability the target
  lacks.
- **Depends on.** R1.1.
- **No debuggee** (D24, from R0.5; a separate bullet, after Depends, so it does not rewrite the
  Design sentence, which #513 words differently). A dezogif target is "no debuggee" from every
  `CMD_INIT` until its client has set SP, PC and the program's slots in this session ("the
  program's slots": every slot the client means the program to use, set by `CMD_SET_SLOT` after
  this `CMD_INIT`; R4.3's upload sets those of the NEX's bank mapping). In Stage A's terms, with no
  new `Capability` bit (`CAPABILITY_COUNT` unchanged): the target's capability set lacks `Run`,
  `InstructionStep` and `RunToCursor` (all three need `CMD_CONTINUE` and valid registers, R2.4),
  with `why_unavailable` of each = "no program loaded: upload one"; its `RegisterValidity` has
  `Core` cleared, so `registers()` returns zeros marked invalid; the slots stay available (they
  are true) and the MMU panel labels them "CMD_INIT defaults" until the state clears;
  `set_mmu_slot`, memory and NextREG verbs are not gated by it. What #513 does for it (Stage C, R1.2;
  Stage B only built the seam and left `capabilities()` and the validity accessors undefined):
  `register_validity()` passes the target's validity mask through (unknown bits dropped), and
  `capabilities()` is the target's set intersected with what the facade serves (the served set of
  #513's section 3, eight bits), so `why_unavailable(Run)` answers with the target's own reason;
  the panel's reason rule is R1.3's. The reason texts are one per capability, from section 11's
  "When unavailable" column (the #513 inventory's reason column is per verb), so R1.3 shows one text each. The state is the target's own and is never derived from register values.
  `LocalTarget` and remote jnext never report it. Row for it, added to the Tests above: a fake
  reporting "no debuggee" has `Run`, `InstructionStep` and `RunToCursor` unavailable with that
  reason and `Core` invalid, and still serves memory, NextREG reads and `set_mmu_slot`.

### R1.3 Qt greying

- **Design.** Each `QAction` in `DebuggerWindow` (`src/debugger/debugger_window.cpp`, the Debug,
  Source, Trace, Coverage, Rewind, Script, Breakpoints and Watches menus) and each panel names
  the capability it needs. `DebuggerWindow::apply_capabilities()` disables the actions (tooltip
  "Not available on <target>: <reason>") and shows a placeholder page in a panel that cannot be
  served (the reason, not an empty table). The CPU panel shows `?` for an invalid register;
  the Call Stack panel marks a reconstructed stack (R3.4). When `Core` is invalid the CPU panel
  shows the reason of `why_unavailable(Capability::Run)` ("no program loaded: upload one", D24).
- **Tests.** New Qt suite `debugger_capabilities_test` (`?`-gated `qt+dbg`), rows `RTQ-`: for
  each capability, a fake target lacking only it greys exactly the actions and panels the
  table says, and restoring it ungreys them.
- **Docs.** User guide `06-debugger/panels/index.md`: what a greyed panel means.
- **Acceptance.** §11's table and the suite agree row for row.
- **Depends on.** R1.2.

### R1.4 Debugger window retargeting

- **Design.** One debugger window shown, one target at a time (owner, Q8, 2026-11-18: acceptable). Built as one
  session per facade: `DebuggerManager::show_remote(target)` creates a facade, a second manager, its own
  `BreakpointModel` and its own window; the local window is hidden and comes back with its state
  (`show_local()`), so no panel is ever rebound and breakpoints are per target by construction. The title and the status
  bar name the target ("Remote: jnext v1.3.5 at 127.0.0.1:14000"). A lost link leaves the window on the
  lost target (greyed, panels showing the reason); only Disconnect returns to local.
- **Tests.** Qt suite rows: switch to a fake remote and back, panels read the right facade,
  local breakpoints survive a remote session.
- **Acceptance.** No panel keeps a pointer to the old facade after a switch (a row closes the
  remote facade and asserts no access).
- **Depends on.** R1.3.

---

## 6. Phase R2: remote jnext over DZRP

Goal: jnext's debugger drives another jnext over DZRP with every capability DZRP carries, and
CI proves it on loopback. This is also the PoC's client, minus the dezogif profile.

### R2.1 `DzrpTarget` inspection

- **Design.** `jnext::remote::dzrp::DzrpTarget : jnext::dbg::Target` (`src/remote/dzrp/dzrp_target.{h,cpp}`).
  Registers: `CMD_GET_REGISTERS` (also the eight slot banks), `CMD_SET_REGISTER`. CPU memory:
  `CMD_READ_MEM` / `CMD_WRITE_MEM`, or `CMD_READ_MEM_BLOCKS` (28) when advertised, for the
  stop-time burst. Physical pages and ROM: `CMD_READ_BANK_MEM` / `CMD_WRITE_BANK_MEM`
  (25/26, ROM as bank 0xFF). Slots: `CMD_SET_SLOT`. NextREGs: `CMD_GET_TBBLUE_REG` per register
  (pipelined), writes by `CMD_SET_NEXTREGS` (27) when advertised. Sprites: 16-19. Paging ports
  for the MMU panel from NextREGs where the Next exposes them. Snapshot cache per D3. On a
  dezogif target in the "no debuggee" state (R1.2) the burst leaves out the registers (invalid
  anyway) and fetches the slots as usual (they are `CMD_INIT`'s defaults, labelled so).
- **Tests.** New suite `remote_target_test`, created here and extended by R2.2 to R2.4 and
  R2.7 (the in-process setup and wait hook of R2.7's design), rows `RTG-`: each primitive against `LocalTarget`
  on the same machine state; the snapshot burst is one pipelined write (row counts frames
  before the first reply); a write is visible to the next read without a refetch.
- **Acceptance.** Every inspection panel the table marks "remote jnext: yes" shows the same
  values as the local debugger of the target jnext at the same stop.
- **Depends on.** R0.3, R1.2.

### R2.2 Run control and execute breakpoints

- **Design.** `run()` -> `CMD_CONTINUE` with no temporaries; `pause()` -> `CMD_PAUSE`; NTF_PAUSE
  -> `Paused{reason}` (reason 1 manual, 2 breakpoint, 0 step, 255 + text). An `Execute`
  subscription -> `CMD_ADD_BREAKPOINT` with its long address (page -> bank+1), removal ->
  41. Condition, handler, `once`, `Log`/`Continue` actions and hit counts run in the client at
  each stop, against the remote facade (a `Condition` takes `const Debugger&`, `events.h`), and
  a false condition resumes at once: one round trip per hit, stated in the tooltip. Other event
  kinds -> `Unsupported`.
- **Tests.** `RTG-` rows: breakpoint in RAM, page-qualified, and in ROM (a jnext target can;
  it is armed in every ROM bank, because the server maps bank 0xFE/0xFF to `PAGE_ANY`,
  `bank1_to_page()`, `src/remote/dzrp/dzrp_server.cpp:105-124`),
  conditional true/false, `once`, a hit while the GUI of the target jnext also has a breakpoint
  (both clients see their own), detach resumes only a pause the client made (the server's rule,
  `dzrp-close-resume-func`).
- **Acceptance.** The breakpoint panel's state matches `CMD_ADD/REMOVE` traffic at every step.
- **Depends on.** R2.1.

### R2.3 Watchpoints

- **Design.** A `Mem` subscription with an access mask -> `CMD_ADD_WATCHPOINT` (address,
  bank+1, size, access); removal by the exact tuple (the server matches by tuple,
  `DzrpServer::Watch`). NTF_PAUSE reasons 3/4 -> `Watch{access, addr}`.
- **Tests.** `RTG-` rows: read, write, read-write, a range, a banked watch, removal.
- **Acceptance.** As R2.2, for the Watches and Breakpoints panels.
- **Depends on.** R2.2.

### R2.4 Instruction stepping by temporary breakpoints

- **Design.** A pure function `step_successors(regs, reader, mode) -> {addr, addr?}` in
  `src/debug/step_successors.{h,cpp}` (host-side, used by every remote profile): the address
  after the instruction, and the branch target where one exists (JP/JR/DJNZ/CALL cc, RET cc and
  RET from the stack word, `JP (HL)`, `(IX)`, `(IY)` from registers, RST, `RETI/RETN`, the Z80N
  opcodes, `JP (C)` refused as unknowable). Step Into = `CMD_CONTINUE` with both; Step Over =
  only the next address for a call-like instruction (`is_call_like()`, `src/debug/disasm.h:29`);
  Run to Cursor = one temporary; Step Out = a temporary at the return address when R3.4 knows
  it, else DeZog's loop of step-overs until a RET pops above the start SP
  (`dzrpremote.ts` `stepOut`). HALT: stepping it waits for an interrupt (said in the status
  bar). Decision D6: our own function, tested against our own core, not a port of DeZog's
  `calcStepBp`.
- **Tests.** New suite `step_successors_test`, rows `SSC-`: for every opcode of the Z80 and
  Z80N sets (every prefix group the disassembler `src/debug/disasm.cpp` decodes), in states that take and do not take
  each branch, execute one instruction on jnext's CPU core (the FUSE-validated oracle) and
  assert the PC reached is one of the successors. Remote rows in `RTG-` for each step verb.
- **Acceptance.** No opcode reaches a PC outside its successor set; steps on a remote jnext
  land where the local step lands on the same program.
- **Depends on.** R2.2.

### R2.5 Connect and disconnect in the GUI

- **Design.** Debug > Remote Target... opens a dialog: link (TCP), host and port,
  connect timeout, response timeout; Connect, Disconnect. On connect the
  window retargets (R1.4) and pauses the remote (DeZog's convention; the jnext server's
  `CMD_INIT` pauses already, dezogif_ng is stopped by construction, but has no debuggee until its client sets one up, D24). Errors are a status-bar
  message plus the log line. A lost link freezes the panels with a banner and offers
  Reconnect; it never takes the local emulator down.
- **Tests.** Qt suite rows over a `MemoryLinkPair`: connect, refuse (unknown remote), lose the
  link mid-run, reconnect.
- **Docs.** User guide (R2.9).
- **Acceptance.** Closing the remote jnext while connected leaves the local jnext running and
  the window back on a usable state within the response timeout.
- **Depends on.** R1.4, R2.2.

### R2.6 CLI and Preferences

- **Design.** One enabler flag, `--remote-target URI` with `tcp:HOST:PORT`, which opens the debugger window on that target at start. The
  Preferences "Debugger" tab (`src/gui/preferences_dialog.cpp`, `build_debugger_tab()`) gains a
  "Remote target" group holding the dialog's fields. Each field is a
  `KeyId` entry plus a `KEYS[]` row in `src/platform/config_keys.h` (section `remote`): `host`
  (Text), `port` (Int 1..65535), `connect_timeout_ms` (Int), `response_timeout_ms` (Int), all `QT`,
  `needs_debugger = true`, and `flag = nullptr`: `Key::flag` means "a dedicated option with the
  same effect" (`config_keys.h:111`), and `--remote-target` does more than set these keys (it
  also connects at start), so every field is set by `--set remote.KEY=VALUE` and the man page
  says which keys `--remote-target` fills from its URI. The URI grammar is exactly
  `tcp:HOST:PORT`; the program file is a separate key
  (`remote.program`, R3.1). `cli_options.h` gains the
  `--remote-target` entry; headless and the SDL frontend refuse it with a message (there is no
  debugger window to drive).
- **Tests.** `cli_options_test` (via `make cli-check`), `app_config_test` (AC-94/95/96 cover a
  new key automatically), a `--set remote.port=...` row.
- **Docs.** `doc/man/jnext.1.md` Debugging section, regenerated `jnext.1`, `USAGE.md` and the
  user guide's option appendix (`make docs-man`, `make docs-userguide`).
- **Acceptance.** `make cli-check` and `make docs-check` green; every dialog field is reachable
  from the CLI.
- **Depends on.** R2.5.

### R2.7 Loopback parity suite

- **Design.** `remote_target_test` builds, in one process, an `Emulator` with its local
  `Debugger` and a `DzrpServer`, and a remote `Debugger` over a `DzrpTarget` over the
  `MemoryLinkPair`. Each row runs the same scenario through the local facade and through the
  remote one and compares registers, memory, slots, NextREGs, sprites, breakpoints and
  watchpoints hit. Later sub-issues add their own parity rows to this suite: step landings
  (R2.4, sub-issue 6), source resolution and build match (R3.1, R3.2, sub-issue 9), source steps
  (R3.3, sub-issue 10), the rebuilt call stack and C values (R3.4, R3.5, sub-issue 11), and
  upload (R4.3, sub-issue 13). The remote facade's `DzrpClient` gets the local facade's `pump()` as its wait hook
  (§3, D17) and the two ends distinct session tokens, which is what lets one thread wait on a
  server it hosts. The server is the "fake shim" the epic asks for on the jnext side, and it is
  not a fake: it is the shipped server.
- **Tests.** Rows `RTG-`, declared in `test/unit-tests.conf` (Linux, SDL-only and Windows
  configurations: no Qt).
- **Acceptance.** Every R2 capability of §11's "remote jnext" column (inspection: registers,
  memory, page and ROM views, slots, NextREGs, sprites; Run and Pause; execute breakpoints with
  conditions; watchpoints) has at least one parity row. The other "remote jnext: yes" rows get
  theirs from the sub-issues named in the design.
- **Depends on.** R2.1 to R2.3 (sub-issue 5).

### R2.8 Functional rows

- **Design.** A test-only executable `remote_target_probe` (built in `test/`, like
  `fuse_z80_test`; D10) connects a remote facade to a URI and runs a named scenario, printing
  rows. `remote-jnext-func`: start a headless jnext with `--dzrp-port 0` on a demo NEX, read the
  logged port, run the probe (connect, registers, breakpoint, continue, hit, step, disconnect;
  R3.6 adds a source step and a C variable). `remote-qt-func`: `xvfb-run -d` (with `-noreset`, HS-72/HS-89) a GUI jnext with
  `--remote-target tcp:127.0.0.1:PORT` against the same target, assert the "connected to jnext"
  log line and a stop. Both in `test/00regression/functional_tests.conf`, `os=` as the
  harness allows (the probe row runs on linux, macos, windows).
- **Acceptance.** Both rows green as targeted rows (`make regression-rows ROWS=...`).
- **Depends on.** R2.6, R2.7.

### R2.9 Docs for remote jnext

- User guide: new page `src/doc/user-guide/06-debugger/functions/18-debugging-a-remote-target.md`
  (connect, what greys out and why, security: DZRP has no authentication, so the target's
  `--debug-listen-address` decides who can connect).
- Developer guide: new chapter `src/doc/developer-guide/03-subsystems/10-8-remote-targets.md`
  (the seam, the profiles, the cache, the stepping strategy), linked from `10-0`.
- FEATURES.md entry.
- **Acceptance.** `make docs-check` green; the user guide page covers connecting from the
  dialog and from `--remote-target`, every "remote jnext: no" row of §11 with its reason, and
  the security note; the developer guide chapter covers the seam, the profile table of §3, the
  wait hook and the snapshot cache.

---

## 7. Phase R3: source-level debugging on a remote target

Goal: the Source tab, line stepping, the call stack and C variables work on a remote target,
over plain DZRP.

### R3.1 Program and sidecars; fetch identity

- **Design.** The user names the program file of the remote session (dialog field, and the CLI
  through `--set remote.program=FILE`, a new `KeyId` + `KEYS[]` row as in R2.6). The
  existing `Debugger::load_program_sidecars(path)` loads its map, SLD, `.lis`, `.cdb` as for a
  local load. The fetch identity on a remote is the MMU's: `Page{p}` for a RAM slot, `Rom{}` for
  bank 0xFF; DivMMC, Multiface, Alt ROM and Layer 2 overlays are invisible over DZRP and are
  reported as such (`source_page()` returns the slot's page; §11).
- **Tests.** `RSRC-` rows in `remote_target_test`: a z88dk banked program's lines resolve on
  the remote as on the local.
- **Acceptance.** With the program named, the Source tab, symbols and line breakpoints of a
  remote session resolve to the same files, lines and addresses as a local session of the same
  program; with an overlay mapped, the views say "MMU only" instead of showing a wrong line.
- **Depends on.** R2.7.

### R3.2 Build-match check

- **Design.** At connect and after an upload (on a "no debuggee" session, D24, only once that state has cleared, never against `CMD_INIT`'s default mapping), compare the target's bytes with the program
  file: for a NEX, its banks (through `NexLoader`, `src/core/nex_loader.h`) sampled at every
  source-mapped code range; for a bare binary with a map, the bytes the map's code ranges cover.
  A mismatch shows a banner ("the program on the target is not the build these sources
  describe") and disables source features until the user confirms. Reads use the snapshot
  burst, so the check costs a bounded number of round trips.
- **Tests.** `RSRC-` rows: match, one byte changed, wrong bank mapped.
- **Acceptance.** A one-byte difference in any source-mapped code range is reported before
  any line is shown, and a match costs no more round trips than the snapshot burst plus one
  read per mapped bank.
- **Depends on.** R3.1.

### R3.3 Source line stepping

- **Design.** The strategy half of `source_step()` (R1.1) gets a remote primitive. For the
  current statement's code ranges, the **exit set** is: the address after the range, and every
  successor (R2.4) of every instruction in the range that falls outside it; for Over, the
  successors of call-like instructions are their return points; an indirect transfer (`JP
  (HL)`, `RET` whose slot is not provable) puts a breakpoint on the transfer itself, and the
  step continues from there by one instruction step. The exit set becomes the two
  `CMD_CONTINUE` temporaries plus, beyond two, transient breakpoints (normal mode: 40/41 added
  and removed around the continue; simple mode: part of the CMD 13 list). Over checks the SP
  at the stop against the start (recursion re-enters the same line deeper: continue). Out uses
  R3.4's return address. Back and Reverse Continue stay local-only (no trace remotely). D7.
- **Tests.** `RSRC-` rows comparing remote and local landings for Into, Over, Out on the C and
  assembler fixtures `source_debug_test` and `c_value_test` already use; a statement with more than two
  exits; a recursive call; a `JP (HL)` dispatch.
- **Acceptance.** Same landing lines as the local source step on every fixture.
- **Depends on.** R2.4, R3.1.

### R3.4 Call stack by stack walking

- **Design.** At each stop, `call_stack()` on a remote is rebuilt from memory: C frames through
  the existing no-tracker path of `Debugger::c_frames()` (frame pointers and entry bytes); for
  assembler, each stack word `w` above SP whose preceding bytes are a CALL (`w-3`) or RST
  (`w-1`) to code is taken as a return address, bounded by depth and by the stack page. The
  panel labels it "reconstructed". Step Out takes the innermost return address.
- **Tests.** `RSRC-` rows: the reconstructed stack against the local tracker on the same stop,
  for C (both frame styles in `c_frames()`), assembler, and a `banked_call`.
- **Acceptance.** Equal frames on the fixtures; a known heuristic miss (data on the stack that
  looks like a return address) is documented, not hidden.
- **Depends on.** R3.1.

### R3.5 C variables on a remote target

- **Design.** No change to `debugger_cvalues.cpp` (it uses `peek()` and `registers()`); the
  remote cache serves its reads, and the snapshot burst includes the frames' ranges. Bulk reads
  by `CMD_READ_MEM_BLOCKS` when advertised; plain `CMD_READ_MEM` otherwise (dezogif). Writes
  through `poke()` as today.
- **Tests.** `RSRC-` parity rows for locals, globals, structs and arrays on the C fixture.
- **Acceptance.** The Variables panel shows the same rows and values on a remote stop as on the
  local one; on a dezogif profile no bulk command is ever sent (gate row).
- **Depends on.** R3.4.

### R3.6 Tests and docs for remote source debugging

- Functional: extend `remote-jnext-func` (or a sibling `remote-source-func`) with a source
  step and a C variable on a z88dk demo.
- Docs: user guide `06-debugger/functions/14-source-level-debugging.md` and R2.9's new page; the
  developer guide's `03-subsystems/09-5-source-level-debugging/05-breakpoints-steps-history.md` (3.9.5.5) and
  `10-c-frames-and-values.md` (3.9.5.10) gain the remote strategy.
- **Acceptance.** The functional row green as a targeted row; `make docs-check` green; the
  pages say what a remote source step costs (round trips) and what stays local-only (Back,
  Reverse Continue).
- **Depends on.** R2.8 and R2.9 (sub-issue 8: the probe, `remote-jnext-func` and the page it
  extends), R3.3 (sub-issue 10) and R3.5.

---

## 8. Phase R4: remote Next with dezogif_ng (proof of concept)

Goal: the same client debugs a program on a real Next running dezogif_ng, and CI proves the
protocol path against the real stub running in jnext.

### R4.1 dezogif_ng profile

- **Design.** The dezogif_ng profile (`dzrp_client.cpp`), selected by §3's identity rule (2.1.0
  `"dezogif ..."` over TCP). Commands 1-23 except 22, plus nothing above; while the
  program runs, only `CMD_PAUSE` (D18); breakpoints in simple mode (R4.2); IM, IFF1, IFF2, HALT invalid; no watchpoints, no
  bank memory, no state; sprite attributes and patterns unavailable (the stub returns zeros);
  pipelining window 1 (R4.6 measured it on the KS2: a second command in flight was not answered by the stub (it shows "Command not supported"; KS2 and emulated rig, 2026-11-30), so no wider window holds); reserved banks 91, 92 and 94 refused for writes
  and marked in the memory views; slot 7 reads come from the stub's backup and are correct for
  the debuggee (`cmd_get_registers`); **"no debuggee" (D24) from every `CMD_INIT`**: the profile
  offers no Run and shows registers invalid (R1.2) until the client has set SP, PC (`CMD_SET_REGISTER`)
  and the program's slots (`CMD_SET_SLOT`) in this session, and the gate refuses `CMD_CONTINUE`
  before that (design change from the round-3 text); physical page and ROM image views greyed in the PoC (owner,
  Q7, 2026-11-18). Capabilities per §11.
- **Tests.** `dzrp_client_test` rows with a scripted dezogif peer (the fake shim for the
  hardware dialect; its fresh connect state is R0.5's: zero registers, slots `FF FF 0A 0B 04 05
  00 01`; rows: Run unavailable and `CMD_CONTINUE` refused before the client sets SP, PC and
  slots, offered after): handshake, the gate refuses every command outside the set (a test that a
  stray 24 would be caught before it is sent, because the real stub would answer nothing and
  reset); the running-state rule; the peer emits `NTF_LOG` and the client logs it.
- **Acceptance.** Against the scripted peer, a full session (connect, the client sets SP, PC and
  slots by `CMD_SET_REGISTER` and `CMD_SET_SLOT`, which clears "no debuggee"; registers, memory, a
  breakpoint, continue, hit, step, Pause, disconnect) sends only commands of the profile's set,
  and nothing but command 7 while running; the capability set matches §11's dezogif_ng column.
- **Scope of the "no debuggee" rule.** The dezogif_ng profile, the only dezogif profile
  (observed on the KS2). A 2.2.0 stub is refused (D25), so Q11 is closed.
- **Depends on.** R2.7.

### R4.2 Simple-mode breakpoints

- **Design.** The client owns the breakpoint list. Before every continue: `CMD_SET_BREAKPOINTS`
  with all enabled execute breakpoints except the one the PC stands on, keeping the returned
  original bytes; at every stop, before any read is served from the cache, `CMD_RESTORE_MEM`
  with those bytes (the disassembly hazard, `DEZOG-BREAKPOINTS-DESIGN.md` §3: a patched 0xC7
  must never reach the disassembler or the step computation). Continuing from a breakpoint is
  two continues: step off with temporaries, then patch it back and continue
  (`ZxNextSerialRemote.sendDzrpCmdContinue`). Refused: ROM banks, 0x0000-0x0007, 0x0066-0x0073
  (`checkBreakpoint`); RST 08 stepped as one instruction; a DJNZ's temporary at the PC dropped
  (`calcStepBp`). A breakpoint added, removed, enabled or disabled while the program runs is NOT sent at once:
  any byte would break the program (async break armed) or go unanswered (break off, §2.4).
  Where the async break works, the edit is done as an **absorbed pause**: `CMD_PAUSE`, wait for
  `NTF_PAUSE`, restore and re-set the list (14, then 13), `CMD_CONTINUE`, and the window does not
  show that stop (the program is stopped for those round trips; said in the tooltip).
  If the async break is off (the "C" key, or a Copper program without the two instructions) the edit is **queued** and applied
  at the next stop, and the breakpoint shows "pending" until then. A NTF_PAUSE
  at a temporary that is also a user breakpoint is reported as a step (DeZog's correction).
- **Tests.** Scripted-peer rows for each rule, and for edits while running: with Pause the
  wire carries exactly 7, then (after `NTF_PAUSE`) 14, 13, 6, and no `Paused` reaches the
  window; without Pause the wire carries nothing until the next stop, then 14 and 13 with the
  queued edit in. Emulated-rig rows (R4.5) for the real stub.
- **Acceptance.** After every stop the cache and the target hold no 0xC7 the program did not
  write (row reads the patched addresses after the restore).
- **Depends on.** R4.1, R2.4.

### R4.3 Program upload

- **Design.** Load a NEX onto the target the way DeZog does: each bank by `CMD_WRITE_BANK`
  (dezogif) or `CMD_WRITE_BANK_MEM` (jnext), slots by `CMD_SET_SLOT`, SP and PC by
  `CMD_SET_REGISTER`, then the session is stopped at the entry point. **Upload is how a dezogif_ng
  session gets a debuggee** (D24): the NMI saves nothing from NextZXOS, so there is nothing to
  attach to. The upload must set every register it relies on (the stub's values are zero or
  another session's) and every slot of the program, because `CMD_INIT` has already overwritten
  slots 1-6 with the ZX128 defaults. SP, PC and the slots set in this session is the event that
  clears "no debuggee" (R1.2, R4.1), so the first `CMD_CONTINUE` follows it. The NEX is parsed by
  `NexLoader` (`src/core/nex_loader.h`). Refuses a NEX that needs bank 94 (MAIN) or 91/92 on
  dezogif. The same uploader serves a jnext target, so "Load program" works on both. Part of
  the PoC (owner, Q5, 2026-11-18).
- **Tests.** `RTG-` rows on the loopback (jnext target): uploaded memory equals a local
  `--load` of the same NEX at its entry point; scripted-peer row for the dezogif command
  sequence.
- **Acceptance.** After an upload the target stops at the NEX's entry point with its banks,
  slots, SP and PC as a local `--load` of the same file sets them, `Run` is available and the
  registers read valid on dezogif_ng, and the build-match check
  (R3.2) passes; a NEX touching banks 91, 92 or 94 is refused before any byte is sent to
  dezogif_ng.
- **Depends on.** R4.1; R3.2 for the build-match part of the acceptance.
- **Delivered, Stage A (#523, jnext profile).** The full entry register set of `NexLoader::entry_state()` (not SP and PC
  only), the two bytes of the PC below SP, `CMD_INTERRUPT_ON_OFF` [0] and PC last; pages by `CMD_WRITE_BANK_MEM`, one request
  each; refusal at 16K granularity (banks 45-47 on dezogif_ng, in the plan), PC 0, an entry bank of 112 or more and V1.3;
  no border (the local loader writes it only with a loading screen); no "upload at connect" key (D-523-9); Debug > Upload
  Program... in the remote window. The dezogif_ng half (CMD 5, CMD 23 serving, RTG-UPL-20..25) waits for #522.

### R4.5 Emulated-rig rows

- **Design.** The real dezogif_ng running in jnext, driven by the probe. **The ROMs are vendored
  prebuilt fixtures** (owner, Q4, 2026-11-18), not built from source, so there is no sjasmplus
  dependency: `test/fixtures/dezogif_ng/` holds the WiFi ROM (`enNextMf-wifi.rom`) of one dezogif_ng build, with its `LICENSE`
  and `NOTICE` (MIT, maziac 2020 and jorgegv 2026), a `README` naming the build number and the
  dezogif_ng commit, and a sha256 manifest the row checks before use (a mismatch is a FAIL).
  Updating them is a deliberate fixture change with a new build number. No git submodule. A
  scratch card copy (`private-sd`), the ROM installed by `jnext --sdcard COPY --sdcard-file-add ROM
  --sdcard-file-dest /MACHINES/NEXT/enNextMf.rom --sdcard-file-force`, then headless jnext with
  `--esp --esp-listen-address 127.0.0.1 --delayed-nmi-frames ...` (WiFi ROM) and the probe on
  `tcp:127.0.0.1:11000` (row `remote-dezogif-wifi-func`, tagged `serial` because the guest's
  port is fixed at 11000). That WiFi row is the primary one, matching the owner's PoC link.
  The probe connects while the stub is
  stopped: a TCP connect while the program runs makes the ESP-01 print `CONNECT`, which the
  async break takes as a break (§2.4). Scenario: connect (fresh boot and delayed NMI: rows assert
  R0.5's state: zero registers, slots `FF FF 0A 0B 04 05 00 01`, Run unavailable), upload a demo NEX (R4.3), registers,
  memory and slots, breakpoint, continue, hit, step, a breakpoint edit while running (absorbed
  pause, R4.2), pause of a running program, disconnect. The NextZXOS
  image is the one jnext provisions; no image is committed or uploaded, in any form.
- **Tests.** The WiFi row.
- **Acceptance.** The row green as targeted rows; they fail when the client sends an
  unsupported command (mutation: drop the gate, the stub resets and the row goes red).
- **Depends on.** R4.2, R4.3, R2.8 (the probe).

### R4.6 Hardware validation (owner)

- **Design.** A manual protocol in `doc/testing/REMOTE-TARGET-VALIDATION.md` (the shape of
  `DZRP-VALIDATION.md`, started by R0.5): the R4.5 scenario on the owner's **KS2, board issue 4**,
  over WiFi (dezogif_ng's WiFi ROM on the ESP-01), with a C program uploaded by R4.3 and source
  stepping; first repeat R0.5's connect checks on a stub freshly entered from NextZXOS (NMI first:
  after an earlier session the registers are stale, not zero) as the "before" of the upload, and
  check that `CMD_READ_MEM` returns the uploaded program's bytes (R0.5 could not: no debuggee); record
  round-trip time, stop-refresh time, Step Over and line-step wall time, an absorbed-pause
  breakpoint edit, and the largest pipelining window that holds. Every record names the board
  (KS2, issue 4), the core version and the dezogif_ng build. Results set the dezogif_ng
  profile's window and timeouts.
- **Acceptance.** Every row of §11's dezogif_ng column that says "yes" has a recorded result on
  the KS2 (pass, or a defect folded back into the plan), and the latency figures are in the
  record.
- **Delivered (#525)** (record: `REMOTE-TARGET-VALIDATION.md` section 2; probe: scenario `dezogif-source`, `--wire-log`,
  `dzrp_client_probe --window/--burst`; rows `DZC-PRB-09..11`, `RTP-DZS-01..05`, `RTP-WIRE-01`). Every "yes" row passed on the KS2
  (board issue 4, core 3.02.01, build 00.27). Findings: the window stays at 1 (a second command in flight times out); the response and
  connect timeouts stand (slowest command 343 ms, slowest connect 119 ms); a step is about 290 ms, made of the stub's run (55 ms) and three or four 256-byte reads of about 66 ms each (a stub-side wait of about 49 ms for
  the last 16 bytes), a source line step 1.5 s to 4.9 s; Step Out without a tracked frame took 6.5 s (98 reads of the stack walk), fixed afterwards: Step Out reads only the innermost frame and a dezogif_ng stack walk reads exact short runs (re-measured on the KS2: Step Out 0.4 to 0.6 s, stop-refresh window reads 1.6 s to 0.24 s).

### R4.7 Docs for the real Next

- User guide page "Debugging a real Next" (install dezogif_ng's WiFi ROM, what greys out,
  the Copper and joystick caveats from §2.4); man page for `tcp:` URIs; developer guide: the
  dezogif profile and the simple-mode dance. FEATURES.md entry.
- **Acceptance.** `make docs-check` green; the user guide page covers installing the WiFi ROM,
  connecting, every "no" of §11's dezogif_ng column with its reason, the running-program rule
  (edits cause a short absorbed pause) and the Copper and joystick caveats.

---

## 9. Phase R5: proof-of-concept verdict

- **R5.1** A report appended to this document: what the PoC does on hardware, what is missing
  against §11, measured costs, and the shim options (below).
- **R5.2** The owner decides. Options to put to the owner, all within the 2026-11-10 decision
  (no DZRP extensions, no own protocol): (a) stop at dezogif_ng; (b) bring dezogif_ng to
  DZRP 2.2.0: maziac's upstream already answers 2.2.0 and serves `CMD_GET_SUPPORTED_COMMANDS`
  (`71c7ad0`, §2.4a), so (b) is merging that and adding what neither stub has (25/26 bank
  memory, 28 block reads) in dezogif_ng, the owner's own project; the client then uses them
  through the bitfield (the client then needs a profile for it, D25: today a 2.2.0 dezogif is refused); (c) a jnext shim in this
  repository (R6).
  **Decided (owner, 2026-11-30): (a).** dezogif_ng stays independent of this project: its design is hard to extend with more
  features for lack of free memory. The client-side speed-ups go into the epic as #591 (R5.1 item 4).

### R5.1 Proof-of-concept report (2026-11-30)

**Summary.**
- Works on the KS2 (dezogif_ng 00.27, WiFi): every §11 "yes" cell, including the uploaded C session (item 1).
- Gaps: hardware (sprite data, Copper, paging ports, watchpoints in practice); DZRP (rewind, time, trace, coverage, most panels);
  the stub (page views, reads while running, Pause limits, window 1); the client (ROM breakpoints, IM, paging state) (item 2).
- Cost: a step about 0.3 s, a source line step 1.5 to 5 s (a step is 6 ms on a remote jnext). Not bandwidth: replies over 240 bytes wait
  about 49 ms for a second chunk, and without watchpoints a line step is 4 to 17 legs (item 3).
- A stub ((b) or (c)) would add page views, bitfield discovery and DeZog 3.8; no speed by itself, no watchpoints (item 5).
- Recommended and decided: (a), with the client-side levers (item 4, R5.2).

Evidence: `doc/testing/REMOTE-TARGET-VALIDATION.md` ("record §n" below); dezogif_ng's source at build 00.27 (`2b19ddb`) for the
causes. Times are wall times on the development host over WiFi, medians of three runs. **(source)** marks a reading of the stub's
code that was not run; **(estimate)** marks arithmetic on the record's figures, not a measurement.

**1. What the PoC does on hardware.** KS2 (board issue 4), core 3.02.01, dezogif_ng WiFi build 00.27 over the ESP-01, TCP 11000
(record §2.1).

- Every "yes" cell of §11's Remote Next column passed, in all three runs of each scenario (record §2.3): the "no debuggee" state,
  upload, registers and register write, memory read and write while stopped, MMU slots, execute breakpoints (continue from one,
  edit while running as an absorbed pause), Run, Pause, Step Into / Over / Out, Run to Cursor, the send gate while running,
  conditions, the NextREG panel, sprite palette and clip, ports.
- The C session: a z88dk sccz80 program uploaded as a NEX, its build match verified against the bytes on the Next, line breakpoints,
  run to line, source Into / Over / Out landing where the reference machine's local source step lands, C frames, locals and globals
  read and written, the call stack reconstructed (record §2.3).
- Upload: two 8K pages in 0.75 s (the probe's NEX) and 0.92 s (the C program) after #525, about 17 to 21 KB/s (record §2.4a);
  13 to 17 KB/s before (record §2.5).
- After the #525 fixes, both scenarios passed again, 19 and 20 steps (record §2.4a). The same vendored ROM in the emulated rig passes
  the same scenario (record §4.2).

**2. What is missing against §11**, by cause. "Stub" = dezogif_ng's code, "protocol" = DZRP itself (§2.5, the same on a remote
jnext), "hardware" = no stub can change it, "client" = jnext's choice.

| §11 cell (Remote Next) | Cause | Changeable by |
|---|---|---|
| Read / write watchpoints | stub: no CMD 42/43; hardware: no memory-watch facility (none in the core's `src/` or `nextreg.txt`), so a stub could only trap every instruction (R6.3 says "where feasible"). Also the main COST cause of source steps (item 3) | not in practice |
| Physical page and ROM image views | stub: no CMD 25/26; owner, Q7 | (b) or (c) |
| Sprite attributes and patterns (answered with zeros) | hardware: ports 0x57 and 0x5B are write-only (`ports.txt:66-67`) | nothing |
| Memory read while running; any command but Pause while running | stub: it executes only while stopped, and with the async break armed any byte breaks (§2.4) | a different stub design |
| Pause only with the async break | stub and hardware: the break is a Copper-raised NMI, lost by a Copper-using program without the two instructions, or by the "C" key (§2.4) | nothing (the Copper is the program's) |
| Breakpoints and steps in ROM | client: jnext keeps DeZog's rule for the original dezogif (§2.4a). dezogif_ng has landed ROM-space breakpoints in its Alt ROM image since build 00.1A, refusing only its 22 trampoline bytes, run on a real Next in its own suite (issue #27, `3977c15`; its `doc/HARDWARE-TESTING.md`) **(source; never tried by jnext)** | client (lever L4) |
| IM `?` | stub: it never saves IM (`data.asm`, `backup.im`: "IM cannot be saved") **(source)**, and the profile reads it as unknown, as DeZog does (§2.4a). The hardware has it: NR 0xC0 bits 2:1, read-only (`nextreg.txt`), and the stub sets IM only for `CMD_SET_REGISTER` (L5) **(source)** | client (L5) |
| IFF1, IFF2, HALT, MEMPTR `?` | protocol | nothing |
| Pipelining window 1 | stub: a second command in flight is not answered ("Command not supported" on the stub screen, record §2.6); its transport holds at most one captured frame and drops a second (`transport_esp.asm` point 8) **(source; the exact path of the record's failure was not traced)** | stub transport |
| Copper panel | hardware: Copper memory is write-only (NR 0x60 and 0x63 are "(W)", `nextreg.txt`); stub: it owns the list for its async break (§2.4) | nothing |
| Paging ports (0x7FFD, 0xDFFD, 0x1FFD) | hardware: the ports are write-only (`ports.txt:12-15`); no DZRP command reads them. The core reads most of their state back: NR 0x8E (RAM bank, ROM select, paging mode), NR 0x69 bit 6 (shadow screen), NR 0x08 bit 7 (lock), NR 0x8F (mapping mode) (`nextreg.txt`); within a session the stub leaves them as the debuggee wrote them (L7) **(source)** | client, mostly (L7) |
| NextREG select latch | stub: it saves the debuggee's 0x243B at the stop and restores it on resume, in its own bank (`breakpoints.asm:124-128`, the NMI path in `mf_rom.asm`, `backup.asm:120-123`, `backup.io_next_reg`) **(source)**; while stopped, port 0x243B holds the stub's and the client's own selections (record §2.8) | stub (a `CMD_READ_PORT` of 0x243B could answer the saved value) |
| Rewind, cycle-exact, machine time, trace, coverage, reset, video / audio / CTC / DMA panels, input, capture, machine state, IO and interrupt events, scripts, magic breakpoint | protocol: no DZRP command (§2.5) | nothing within the 2026-11-10 decision |
| Overlays in the fetch identity | protocol: the slot's bank only | nothing |

Not checked on the KS2: log actions, `once` and hit counts (the conditions' mechanism, record §2.3); the skoolkit and ghidra
exports (host-side, record §2.3); D-523-11, an expanded-RAM bank aliasing the stub's bank 94 (record §2.3).

A finding against §2.4: its row "dezogif_ng writes unconditionally" holds for build 00.26. Build 00.27 restores only over a byte that
is still 0xC7 (dezogif_ng #46, `cmd_restore_mem`) **(source)**. The client cannot tell the two builds apart (both answer
`"dezogif v2.2.1"`, §2.4), so its verification read stays. The remedy is cheap and needs no protocol change: the name is the
stub's `PRG_VERSION` macro, upstream's string, which the fork has never moved (`data_const.asm`), and the client accepts any
`"dezogif v..."` at DZRP 2.1.0 over TCP (`dzrp_client.cpp`), so a moving version string plus a client that reads it would do
(item 5, stub-side changes).

**3. Measured costs.**

| Figure | KS2 | Record |
|---|---|---|
| Round trip, small reply | median 7.4 ms, floor 6.3 ms | §1.4, §2.4 |
| Connect (TCP, `CMD_INIT`, facade) | 33 to 36 ms | §2.4 |
| Step Into | 294 ms (448 ms in the second session, slower WiFi) | §2.4, §2.4a |
| Step Over a CALL | 494 ms with the probe's checks; the wire chain alone 344 ms | §2.4, §2.5 |
| Step Out, no tracked frame | 6.5 s before #525, 0.41 to 0.64 s after | §2.4a |
| Source Step Over / Out / Into (4 landings) | 1.46 s / 4.9 to 5.0 s / 4.8 s | §2.4, §2.4a |
| Stop refresh, window reads | 1.64 s before #525, 0.24 s after | §2.4a |
| NextREG panel, 256 reads (only while it is the shown tab) | 1.83 to 1.86 s, 7.2 ms each | §2.4, §2.4a |
| Upload, two 8K pages | 0.75 s / 0.92 s after #525 (0.92 s / 1.10 s before) | §2.4a |
| Absorbed pause (edit while running) | 84 ms (37 to 172 ms) | §2.4 |
| `CMD_PAUSE` to its `NTF_PAUSE` | 68 to 132 ms | §2.4 |
| For comparison: a step on a remote jnext over loopback | about 6 ms | §3 |

Where the time goes (record §2.5). The window is 1 and the client is never idle more than 8.1 ms: the wall time is the stub's. A
step is a chain of single round trips: `CMD_CONTINUE` acknowledged in 6.3 ms, then 48 ms more to the `NTF_PAUSE`; registers 7.4 ms;
three or four 256-byte reads of 61 to 80 ms each; `CMD_RESTORE_MEM` 7.4 ms; the next `CMD_SET_BREAKPOINTS` 6.4 ms. The reads are
three quarters of a step. A reply of at most 240 bytes costs about 17 ms (one byte about 7 ms); a 256-byte one costs about 66 ms,
because its last 16 bytes arrive about 49 ms after the first 240; longer replies come in chunks 15 to 22 ms apart (11 KB/s). It is
not bandwidth. The stub sends a reply in `AT+CIPSEND` chunks of `ESP_TX_CHUNK` = 240 bytes and waits for the module's `SEND OK`
before the next, a 20 to 50 ms window by the stub author's own hardware measure (`transport_esp.asm` points 2, 7 and 8)
**(source)**: a 256-byte cache line is two chunks. Of a step's reads, the one before `CMD_RESTORE_MEM` is the client's check that
each patched byte is still 0xC7 (#522), one whole line per patch (`DzrpTarget::dz_restore`); the ones after it are the stop burst,
whole lines around the PC and SP (`DzrpTarget::prime`).

A source step costs its legs times a step. Counted from the `CMD_CONTINUE` frames of `wire-C1.log`, before and after #525 alike
(record §2.4, §2.4a): Over 4 legs of about 300 to 400 ms (3 to 5 reads per stop), Out 17 of 265 to 345 ms (3 or 4 reads), the four Into
landings 16 of 267 to 417 ms (3 to 5 reads). The legs are many because dezogif_ng has no watchpoints: a call where no boundary can end the step runs opaque only with a read watch on its
return slot (`debugger_source_remote.cpp`, `remote_source_step`), so here it is followed instruction by instruction.

Fixed on the way (#525, record §2.7, §2.4a): Step Out walks only to the innermost frame and a dezogif_ng stack walk reads exact runs
of at most 240 bytes (6.5 s to about 0.5 s; the stop refresh's window reads 1.64 s to 0.24 s); a disconnect sends `CMD_CLOSE`
only (before, the stopped program ran about 60 ms unobserved); an upload reads the registers at most three times (`CMD_GET_REGISTERS`
39 to 19 in S, 73 to 52 in C; about 180 ms off). Unchanged, as expected: steps, source steps, the NextREG panel.

**4. Client-side levers, no stub change (candidates, not done).** Each figure is an **(estimate)** from item 3. They are the
work of #591, with the owner's targets (2026-11-30): a source line step of 0.5 s or less, aiming at 0.25 s (5 s is inadmissible,
1 s very slow).

- **L1, exact short reads on dezogif_ng.** Read the stop burst (0x50 bytes around the PC, 0x20 at SP) and the patch check (one byte
  per patch) as runs of at most 240 bytes, the `prefetch_spots` mechanism #525 added for the stack walk, instead of whole lines:
  about 2 x 7 to 17 ms plus 7 ms per patch instead of 3 to 4 x 66 ms. A step about 340 ms to 100 to 130 ms; Source Out 4.9 s to
  about 2 s. Cost: small (dezogif profile only). Risk: later misses (the disassembly view) become more short reads, each still one
  chunk.
- **L1b, the same with less change.** Keep 256-byte lines, fetch each as 240 + 16 bytes: about 24 ms instead of 66 ms. A step about
  180 ms. Cost: smallest; the cache model is untouched.
- **L2, fewer legs per source step without watchpoints.** Run a call opaque on a breakpoint at its return address alone, judged
  at the stop by SP (DeZog's way, and what instruction Step Out already does here in 0.4 to 0.6 s). Source Out about 17 legs to 2 or
  3 (4.9 s to under 1 s at today's leg cost); Over and Into likewise for calls into helpers. Cost: medium (the source-step engine,
  rows for recursion and the `__z88dk_callee` prologues). Risk: wrong landings in code that moves or consumes its return address,
  which is what the watch guards against today.
- **L3, the host's delayed ACK (a hypothesis, untested).** Both stub-side waits, about 49 ms before a reply's second chunk and about
  48 ms between `CMD_CONTINUE`'s reply and the `NTF_PAUSE` (the stub flushes that reply, waiting for `SEND OK`, before it resumes,
  `transport_esp.asm` point 2 **(source)**), fit a `SEND OK` that waits for the host's TCP acknowledgement, which Linux delays (by an
  adaptive timer, nominally about 40 ms) when the host has nothing to send: after a one-chunk reply the client's next command carries the ACK at once, after the
  first of two chunks or after `CMD_CONTINUE`'s reply the client sends nothing. Three things fit it: the module forwards a
  reply before it reports `SEND OK` (`transport_esp.asm` point 8); the chunks of a long reply arrive 15 to 22 ms apart against 49
  ms for the second chunk of a 256-byte one (record §2.5), as an ACK timer that adapts to streaming would, where a fixed cost per
  chunk would not; and the emulated rig, whose ESP-01 answers `SEND OK` with no TCP acknowledgement in the loop, steps in 132.6 ms
  against 345.3 ms on the KS2 with comparable round trips (record §4.2; that difference was not investigated there). If so, acknowledging at once (`TCP_QUICKACK` on
  Linux, re-armed after each read; `SIO_TCP_SET_ACK_FREQUENCY` on Windows; nothing per socket on macOS) cuts both: a step about
  340 ms to about 120 ms alone, 70 to 90 ms with L1. Cost: a probe flag and one KS2 run to confirm or refute, before any design.
  Risk: platform-specific; the ESP-01 AT firmware's `SEND OK` semantics are documented nowhere the stub trusts (`transport_esp.asm`,
  `ESP_TX_PASSES`).
- **L4, ROM breakpoints.** Lift the client's ROM refusal for dezogif_ng, keeping 0x0000-0x0007 and 0x0066-0x0073 refused. Buys §11
  cells (breakpoints and steps in ROM), not speed. Cost: small to medium (gate, R4.2 rules, rig rows, a KS2 check). Risk: the
  breakpoint lands in the stub's Alt ROM image, the 48K ROM (§2.4); what a debuggee paging another ROM runs was not checked, and
  pre-00.1A builds discard the write (the client cannot tell the build until the stub's version string moves, item 5).
- **L5, IM from NR 0xC0** at each stop (one 7 ms read). The stub executes `IM n` only in `CMD_SET_REGISTER`
  (`commands.asm:383-402`, the only `IM` instructions in its source), so at a stop NR 0xC0 bits 2:1 should be the debuggee's mode
  **(source; not run)**.
- **L6, NextREG panel.** Read only the registers the Next defines, or the rows in view, instead of all 256 (7.2 ms each).
- **L7, paging ports from NextREGs.** Show 0x7FFD, 0xDFFD and 0x1FFD as NR 0x8E, 0x69, 0x08 and 0x8F give them back (four 7 ms
  reads at a stop). Holds within one session **(source)**: the stub zeroes NR 0x69 in `show_ui`, called at `CMD_INIT` and at
  `main` (`commands.asm:189`, `main.asm:204`), before any upload, and writes NR 0x8E only at a fresh entry, in `copy_altrom`
  (`main.asm:71`, `altrom.asm`).

**5. The R5.2 options.**

- **(a) Stop at dezogif_ng.** Buys: nothing more from the stub; every lever of item 4 stays open. The §11 gaps of item 2 stay.
  Effort: none, or the levers (client, this repository, jnext's). Risks: none new. dezogif_ng's transport costs stay unless its
  owner changes them in dezogif_ng; those changes ("stub-side changes" below) are not protocol changes, so (a) does not exclude them.
- **(b) Bring dezogif_ng to DZRP 2.2.0.** Merge upstream's 2.2.0 (`71c7ad0`: `CMD_GET_SUPPORTED_COMMANDS` and its bitfield,
  `NTF_LOG`; 71 upstream commits since the fork point, against 494 of the fork) and add 25/26 (bank memory) and 28 (block reads).
  Buys: the physical page and ROM image views (§11, after revisiting Q7); discovery by bitfield instead of a static set;
  one round trip for a stop's reads through 28 (the client already sends 28 when served, `DzrpTarget::mem_requests`), about
  7 ms per run saved, small against the chunk wait; DeZog 3.8 compatibility (it requires 2.2, §2.4a). Does not buy: watchpoints, sprite data, anything §2.5 lists, reads while running,
  speed by itself (that is the stub-side transport work below), or a build-telling version string (below too). Effort: stub side
  medium to large, the owner's (the WiFi ROM has about 167 bytes free, dezogif_ng `CLAUDE.md`, measured on `b23d418`, to
  re-measure: 24, 25/26 and 28 need space found in code); jnext side one medium sub-issue: a 2.2.0 dezogif_ng profile (reverses
  part of D25; the identity stays unambiguous, a 2.2.0 `"dezogif"` over TCP is still only dezogif_ng), page views un-greyed, a new
  vendored fixture, rig rows, a KS2 re-run. Risks: ROM space; diverging further from upstream; two profiles while 2.1.0 builds are
  in the field.
- **(c) A jnext shim in this repository (R6).** Buys: what (b) buys (standard DZRP only, D12; the hardware limits stay), plus
  lockstep versioning and an in-tree build. Costs: a second copy of the owner's own stub to maintain; sjasmplus as a pinned build
  dependency or a port to z88dk's assembler (R6.2); the same 8K ROM and the same budget; the licensing record (R6.1); every
  hardware finding made twice. Effort: large (R6.1 to R6.3, plus the stub-side transport work below if speed is wanted). Owner: jnext, with
  the owner as the only hardware tester. Risks: drift from dezogif_ng; a new toolchain dependency (PULL-REQUEST-PROTOCOL); no
  measured cost that (b) would not cut as well.
- **Stub-side changes, orthogonal to (a), (b) and (c).** In dezogif_ng, its owner's, none of them a protocol change:
  - a version string that moves: `PRG_VERSION` is one line (`data_const.asm`), and the client already accepts any `"dezogif
    v..."` (`dzrp_client.cpp`), so with a small client change that reads it, the build is known (the #46 check, L4's pre-00.1A
    builds). It also changes what DeZog displays, which the stub's comment calls a separate decision;
  - a faster send cycle: an `ESP_TX_CHUNK` above 256 (the stub calls 240 "not a measured optimum"; the firmware allows up to
    2048; it needs a 16-bit send loop, the 240 was chosen to fit a byte and `DJNZ`), so a cache line is one chunk; or no `SEND OK`
    wait between the chunks of one reply (if L3 holds, the client removes most of that wait itself);
  - pipelining: more than one command frame parsed from one `+IPD` and more than one held (point 8), then several replies
    batched into one chunk (the NextREG panel's 256 one-byte replies).

**Recommendation (the planner's; the decision is the owner's, R5.2).** (a), with the client levers taken in this epic before it
reaches `main` if the owner wants them: the L3 experiment first, as it is one KS2 run and may remove both stub-side waits; then L1
(or L1b) and L2, which together bring a step to about a third and a source Step Out from 5 s to about 1 s **(estimate)**; L4 if
ROM breakpoints matter. The stub-side changes (a moving version string, chunk size, the `SEND OK` wait, pipelining) belong in
dezogif_ng at its owner's pace, and
(b) when the page views or DeZog 3.8 are wanted. Not (c): it buys nothing over (b) and adds a fork, a toolchain and a second stub to
validate on hardware.

## 10. Phase R6: custom shim (placeholders, gated by R5.2)

**Not needed** (R5.2, owner, 2026-11-30: (a), no shim; #528 closed as not planned). The placeholders below stay as the record.

- **R6.1** Import: dezogif_ng's sources, distributed under jnext's GPL with the MIT notices of
  maziac (2020) and jorgegv (2026) kept (`LICENSE`, `NOTICE`); a licensing note beside
  `doc/legal/`.
- **R6.2** Build: dezogif_ng's ROM is **sjasmplus** source, and z88dk builds only its `mfselect`
  and `.mfinstall` tools (README "Requirements"), so the issue body's "built with z88dk" holds
  for the tools, not the ROM. Either sjasmplus becomes a pinned build dependency (owner
  approval, PULL-REQUEST-PROTOCOL's no-new-dependency rule) or the sources are ported to
  z88dk's assembler. Reproducible output (dezogif_ng already has `check-reproducible`).
  Version in lockstep with `version.yaml`.
- **R6.3** Features, standard DZRP only: `CMD_GET_SUPPORTED_COMMANDS`, bank memory, block
  reads, normal-mode breakpoints if the 216-byte budget of the WiFi build allows
  (`DEZOG-BREAKPOINTS-DESIGN.md` §2), WiFi, NMI and Copper activation as dezogif_ng has them.

---

## 11. What degrades on a remote target

"Remote jnext" is another jnext over DZRP 2.2.0 (`DzrpServer`). "Remote Next" is a Next running
dezogif_ng build 00.27 (DZRP 2.1.0) through the dezogif_ng profile (WiFi, the PoC link); the
link is WiFi only (D25). "Greyed" means the action is disabled with the reason in its
tooltip, or the panel shows a placeholder with the reason (R1.3).

| Capability | Local jnext | Remote jnext | Remote Next (dezogif_ng) | When unavailable |
|---|---|---|---|---|
| Run, Pause | yes | yes (CMD 6/7, NTF_PAUSE) | Run yes, once the client has set SP, PC and slots ("no debuggee" before, D24); Pause only with the async break (WiFi ROM yes), else the NMI button; not for a Copper-using program without the two instructions | Pause stays enabled; on timeout the status bar says "press the NMI button" |
| Step Into / Over / Out (instruction) | exact (`debugger_step`) | by temporary breakpoints, one round trip per step; Out by return address or DeZog's loop | same; not before the client has set SP, PC and slots (D24); not in ROM, not at 0x0000-0x0007 / 0x0066-0x0073; RST 08 steps over | step actions disabled at a forbidden PC, with the reason |
| Run to Cursor | yes | yes | yes, cursor in RAM only, and not before the client has set SP, PC and slots (D24) | disabled on a ROM or forbidden line |
| Run to end of frame / scanline, run to cycle | yes | no (no time in DZRP) | no | greyed: "cycle-exact: local only" |
| Step Back, Frame Back, rewind slider, source Back, Reverse Continue | yes | no | no | Rewind menu and history actions greyed |
| Execute breakpoints | anywhere | anywhere (CMD 40/41); page-qualified in RAM, a ROM breakpoint armed in every ROM bank | RAM only (RST 0 patches, CMD 13/14), patched only while running; an edit while running is an absorbed pause, or queued ("pending") without the async break (R4.2) | the gutter refuses the click with the reason |
| Any command while the program runs | yes | yes | only `CMD_PAUSE`: any other byte would break the program or go unanswered (§2.4, D18) | edits absorbed or queued; reads show the last stop, marked stale |
| Conditions, log actions, `once`, hit counts | evaluated in the emulator | evaluated by the client at each hit, auto-continue (a round trip per hit) | same | enabled; tooltip states the cost |
| Read / write watchpoints | yes | yes (CMD 42/43) | no | Watch-breakpoint actions greyed |
| Port, NextREG-write, interrupt, frame, Copper, DMA events | yes | no | no | the Breakpoints Add dialog's IO, Interrupt, NMI and Audio Write types and Debug > Run to Next Interrupt greyed (MachineEvents) |
| Registers PC SP AF BC DE HL IX IY and shadows, I, R | yes | yes | yes once the client has set SP, PC and slots; invalid before ("no debuggee", D24) | CPU panel shows the reason of Run: "no program loaded: upload one" |
| IM | yes | yes | unknown | CPU panel shows `?` |
| IFF1, IFF2, HALT, MEMPTR | yes | unknown (not in DZRP) | unknown | CPU panel shows `?` |
| Register write | yes | yes | yes | n/a |
| Memory read / write, CPU view | yes | yes | yes, while stopped | n/a |
| Memory read while running | yes (4 Hz refresh) | yes, at the target's next tick | no (the stub is not executing) | panels show the last stop, marked stale |
| Physical page and ROM image views | yes | yes (CMD 25/26, ROM bank 0xFF) | no in the PoC (owner, Q7) | the Memory panel's page view greyed |
| Overlays in the fetch identity (DivMMC, Multiface, Alt ROM, Layer 2 read map) | yes | no (DZRP sends the slot's bank only) | no; ROM slots show the stub's patched Alt ROM | source lookup uses the slot's page; the Disassembly's Mem column header reads "MMU only" |
| MMU slots | yes | yes | yes (slot 7 from the stub's backup); right after `CMD_INIT` they are its ZX128 defaults, labelled so (§2.4) | n/a |
| NextREG panel | yes | yes, one command per register, pipelined | yes, one round trip per register, refreshed on stop only | n/a |
| Sprite attributes, patterns | yes | yes (CMD 18/19) | no (answered with zeros) | Sprites panel shows the reason (it has no palette or clip view) |
| Sprite palette and clip | yes | yes | yes | n/a |
| Copper panel | yes | no command | no (write-only on hardware; the stub owns the list) | placeholder |
| Video panel (layers, raster), Graphics panel | yes | no | no | placeholder |
| Audio panel (AY, mute) | yes | no | no | placeholder |
| Trace log | yes | no | no | Trace menu greyed |
| Memory and source coverage | yes | no | no | Coverage menu greyed; no tint |
| Call Stack | tracked every instruction | rebuilt by stack walking at each stop | same | panel labelled "reconstructed" |
| Source tab, line breakpoints, source Into / Over / Out | yes | yes (exit-point breakpoints) | yes, RAM code only | line breakpoints refused on ROM lines |
| C variables, read and write | yes | yes | yes | n/a |
| Symbols, user labels and comments, map loading, skoolkit / ghidra export and import | yes | yes (host-side) | yes | exports omit coverage data |
| Debugger scripts (DSL) | yes | no (scripts run inside the emulator's event delivery) | no | Script menu greyed |
| Magic breakpoint toggle | yes | no (the target's own setting) | no | greyed |
| Load program | yes | upload (R4.3) | upload (R4.3), part of the PoC | n/a once R4.3 lands; greyed before |
| Reset | yes | no (no reset in DZRP) | no | greyed |
| Machine time (T-states, frame, raster position) | yes | no | no | status fields show `?` |
| Build match against the program file | n/a | yes (R3.2) | yes (R3.2) | banner on mismatch |
| Ports (`port_in`, `port_out`) | yes | yes (CMD 20/21) | yes (CMD 20/21, inside the served 1-23) | n/a |
| Input injection (keys, joystick, NMI button) | yes | no | no | Input actions greyed |
| Capture (screenshot, flush) | yes | no | no | Capture actions greyed |
| Machine state (bookmarks, snapshots, state bytes) | yes | no (DZRP 50/51 are not used in R1) | no | Bookmark and snapshot actions greyed |
| CTC and DMA state | yes | no | no | placeholder |
| Paging ports and the NextREG select latch | yes | no | no | fields show `?` |

The six rows from Ports down were added by the R0.1 inventory (section 15): verbs of `Debugger`
that no earlier row covered. Notes on how the table maps onto `Capability` (`src/debug/target.h`):
the enum is NOT a row-for-row copy of the table: it has two groups (what a remote may serve, then
local-only), each in an explicit order fixed by `static_assert`s in `src/debug/debug_types_check.cpp`;
"Run, Pause" is two bits (`Run`, `Pause`); other rows map to one bit or several (Step Back ... and
"Run to end of frame ..." are `Rewind` and `CycleExact`). Rows with NO bit: the register rows
("Registers PC SP AF BC DE HL IX IY and shadows, I, R", IM, IFF1/IFF2/HALT/MEMPTR) are
`RegisterValidity` fields (Core, IM, IFF1, IFF2, Halted, Memptr), not capability bits; "Conditions,
log actions, `once`, hit counts" is never greyed; "Source tab, line breakpoints, source Into / Over /
Out", "C variables, read and write" and "Symbols, user labels and comments, map loading, skoolkit /
ghidra export and import" are host-side and need only the capabilities of the primitives they call;
"Build match" is a host-side check (R3.2). `RunState::cycle` and `RunState::frame`, like `time()`, are
valid exactly when the `MachineTime` capability is.

---

## 12. Risks

| Risk | Consequence | Mitigation |
|---|---|---|
| The frozen header needs additions | R1 cannot start without them | approved by the owner (Q1, 2026-11-18); R0.1 writes exactly the approved set, and anything more goes back to the owner |
| Latency: synchronous panels over a 6.6 ms (WiFi, doc) or 20 ms (a Qt jnext tick) round trip | a slow or stalling window | the stop-time pipelined burst; misses at 256-byte granularity; measured in R4.6 (a step about 290 ms, the 256-NextREG panel 1.8 s, record section 2.4) and R2.8; widen the burst before making panels asynchronous |
| One unsupported command resets dezogif_ng's session (verified, `main.asm:117-147`) | a client bug loses the user's session | the send gate (R0.3) and its rows; the emulated-rig mutation row (R4.5) |
| A patched 0xC7 reaches the disassembler | wrong instruction lengths, wrong step breakpoints | restore before the cache is filled (R4.2), asserted by a row |
| Self-modifying code over a breakpoint | the premise (CMD 14 leaves a changed byte alone, spec) is false for dezogif_ng: the CLIENT verifies each byte is still 0xC7 before restoring (#522); a breakpoint the program overwrote disappears | documented in the user guide; the breakpoint panel re-reads the byte at the next stop |
| A wrong successor sends a step running away | lost stop; on dezogif the program runs free | the opcode-table oracle suite (R2.4); Pause where available |
| `JP (C)` and unknowable indirect transfers | no static successor | stop at the instruction and single-step it |
| Stack-walk heuristic finds data that looks like a return address | a wrong frame in the Call Stack | labelled "reconstructed"; C frames use frame pointers |
| CMD_CONTINUE carries two temporaries only | line steps with more exits | transient breakpoints beyond two (R3.3) |
| The emulated ESP binds the guest's fixed port 11000 | parallel rows collide | the row is tagged `serial` |
| The vendored dezogif_ng ROM fixtures drift from the stub the owner runs | the emulated rig tests a different build from the KS2 | the fixtures' README names the build; R4.6 records the KS2's build; a mismatch is updated as a deliberate fixture change (owner, Q4) |
| A dezogif session has no debuggee until its client sets one up, and `CMD_INIT` rewrites slots 1-6 (R0.5) | zero or stale registers shown as a CPU state; a `CMD_CONTINUE` resuming `backup.*` | the "no debuggee" state (R1.2, D24): Run unavailable, registers invalid, no continue before SP, PC and slots are set (R4.1, R4.3); rows in R4.1 and R4.5 |
| R0.5 sends one unsupported command on purpose | that session on the KS2 is lost | done last and once, by the owner's decision (Q10), with a reconnect afterwards; only the test probe can bypass the gate |
| `CMD_INIT` cannot tell dezogif_ng from the upstream at the fork point (both 2.1.0 `"dezogif v2.2.1"`), and a Pause resets the old upstream's session (§2.4a) | a Pause destroys the session on an old upstream stub | the identity rule (§3, D19, D25): only 2.1.0 over TCP is accepted, and the upstream has no TCP transport, so it is never reached |
| The upstream dezogif is already on DZRP 2.2.0 (`71c7ad0`), and dezogif_ng may follow | a user points the client at a 2.2.0 dezogif | refused with the WiFi dezogif_ng reason (D25); a profile is added when upstream supports WiFi |
| A blocking fetch stalls the local emulator (one thread) | the local machine's frames and sound stop while a remote read waits | the stop-time burst makes misses rare; each wait is bounded by the response timeout (setting, R2.6); the wait hook keeps the local servers served; measured in R2.8 and R4.6 |
| Waiting on a server in the same process | without the wait hook the in-process loopback suite cannot get a reply | the wait hook (D17), with rows that fail without it |
| A session with oneself | every remote stop stops the local machine | refused by the session token (D17) |
| A byte sent while a dezogif program runs | an unwanted break, or no answer | the running-state send rule (D18) in the gate, with rows; the probe connects only while the stub is stopped (the ESP-01's `CONNECT` line is a byte) |
| The program on the Next is not the build the map describes | wrong lines, wrong variables | the build-match check (R3.2) |
| Interrupts and the stub perturb the debuggee (R, speed, Copper list, joystick port) | values differ from an emulator session | stated in §11 and the user guide, from §2.4's evidence |

---

## 13. Open questions for the owner

Answered by the owner on 2026-11-17 and folded in: **Q2** (document location) is removed: plan
documents live under `doc/design/`, and this file was moved there. **Q3** is answered below.
The KS2 (board issue 4) is available for real testing (R0.5, R4.6). Answered on 2026-11-18
(#486 "UPDATE 2026/11/18") and folded in: Q1, Q4, Q5, Q6, Q7, Q8 and Q10. Only Q9 stays open,
for R5. The owner later withdrew an idea of a dezogif_ng git submodule; the plan adds none.

- **Q1. Frozen header. ANSWERED (owner, 2026-11-18): approved**: a constructor or factory over
  a `Target`, `capabilities()`, `why_unavailable()`, `target_info()`, a register validity mask,
  and the new published header `src/debug/target.h` (R0.1).
- **Q3. Link on the KS2. ANSWERED (owner, 2026-11-17): WiFi**, dezogif_ng's WiFi ROM over the
  ESP-01. Serial was later dropped (D25); the emulated-rig rows use the WiFi path.
- **Q4. dezogif_ng in CI. ANSWERED (owner, 2026-11-18): vendor** the prebuilt MIT ROMs as pinned
  test fixtures (build number, sha256, their notice), not built from source; no sjasmplus
  dependency (R4.5, D20).
- **Q5. Upload in the PoC. ANSWERED (owner, 2026-11-18): yes**, uploading the program to the
  Next is part of the PoC (R4.3, sub-issue 13).
- **Q6. Other dezogif stubs and DZRP remotes. ANSWERED (owner, 2026-11-18): keep** the dezogif
  DZRP 2.2.0 profile, labelled untested. **REVERSED by the owner, 2026-11-27 (D25): the
  2.2.0 profile is dropped**; only the WiFi dezogif_ng is supported. Every other remote (CSpect, ZEsarUX's DZRP,
  ...) stays refused.
- **Q7. Bank views on dezogif_ng. ANSWERED (owner, 2026-11-18): greyed out** in the PoC (R4.1,
  §11).
- **Q8. One target per window. ANSWERED (owner, 2026-11-18): acceptable** (R1.4).
- **Q9. The custom shim's limits.** With DZRP extensions abandoned, a jnext shim could only add
  standard DZRP 2.2.0 commands and the stub-side features dezogif_ng already has. And the issue
  says the shim is built with z88dk, while dezogif_ng's ROM is sjasmplus source (z88dk builds
  only its `mfselect` and `.mfinstall` tools). Both shape R5.2;
  no answer is needed before then, but they are recorded here so R5 starts from them.
- **Q10. The silent reset on hardware. ANSWERED (owner, 2026-11-18): yes**, the early hardware
  checkpoint sends dezogif_ng ONE unsupported command, once, to confirm the silent session reset
  on the KS2 (R0.5).
- **Q11. "No debuggee" on the dezogif 2.2 profile. CLOSED (owner, 2026-11-27, D25):** the
  profile is dropped, so the question does not arise; D24 applies to dezogif_ng only.

---

## 14. Decisions taken in this plan

| # | Decision | Why | Rejected alternative |
|---|---|---|---|
| D1 | The target seam is inside `jnext_debug`, below the facade; a remote session is a second `Debugger` over a `DzrpTarget` | panels keep `Debugger*` and the 99 methods they call; the host-side half exists once | an abstract facade (about 150 virtuals, every panel and the host-side logic duplicated or rewritten); proxies at panel level |
| D2 | Symbols, sources, C values, frames, conditions and the stepping strategy run in jnext for every target | the 2026-11-11 design; plain DZRP carries only primitives | moving logic to the target (needs extensions, abandoned) |
| D3 | Stop-time snapshot cache with a pipelined burst; misses are bounded blocking reads | keeps the synchronous facade and the panels unchanged | asynchronous per-panel fetch (every panel rewritten) |
| D4 | Remote profiles from `CMD_INIT` (name and version) and the link (D19); `GET_SUPPORTED_COMMANDS` only for remotes answering 2.2.0 or later; never send a command outside the profile | dezogif_ng answers 2.1.0, has no command 24, and resets on an unsupported command (`commands.asm`, `main.asm:117-147`); 2.2.0 makes 24 mandatory, so probing is safe there, and the upstream dezogif already serves it (`71c7ad0`) | probing with command 24 everywhere, as #486's 2026-11-11 item 3 suggests: correct for 2.2.0 remotes (jnext, the upstream dezogif today), session-destroying on dezogif_ng |
| D5 | Two breakpoint dialects, normal (40/41) for jnext and simple (13/14) for dezogif_ng, never mixed | the jnext server has no 13/14; dezogif_ng refuses 40 (id 0); the spec forbids mixing in a session | implementing 13/14 in the jnext server so one dialect serves both (patching RAM on an emulator, losing ROM breakpoints) |
| D6 | One successor function in `jnext_debug`, tested against jnext's own Z80 core over the whole opcode table | a FUSE-validated oracle exists in the tree | porting DeZog's `calcStepBp` (no oracle; and code is reimplemented, not copied) |
| D7 | Line steps by the statement's exit set, extra exits as transient breakpoints | one round trip per line, as #486 asks | one instruction step per round trip until the line changes (rejected in #486 itself) |
| D8 | Call stack on a remote rebuilt by walking the stack at each stop | the tracker needs every instruction; `c_frames()` already has a no-tracker path | running a tracker on the target |
| D9 | Tests at three levels: in-process loopback against the shipped server, a scripted dezogif peer, and the real dezogif_ng ROM in jnext; hardware by the owner | a fake alone would test our reading of the stub against itself | a fake shim only |
| D10 | A test-only probe executable drives the remote facade in functional rows | tests the shipped client code end to end without new user features | making jnext a DZRP relay (not in scope); driving the GUI with xdotool for protocol rows |
| D11 | TCP is the only link (R0.4); serial dropped (D25) | TCP covers remote jnext and dezogif_ng's WiFi build, which is the owner's PoC link (Q3) | serial inside the PoC, or after it (dropped, D25) |
| D12 | The custom shim is a placeholder phase gated by R5.2, standard DZRP only | the 2026-11-10 decision makes it conditional and abandons extensions | planning a shim protocol now |
| D13 | The TCP link reuses `esp::make_socket_transport()` with a client address policy | non-blocking, Windows-twinned, already tested; `jnext_remote` stays Qt-free | new socket code; Qt sockets |
| D14 | Recognised: jnext and dezogif_ng (2.1.0 `"dezogif"` over TCP); every other remote refused, a non-matching `"dezogif"` with the WiFi dezogif_ng reason (revised by D25) | scope read literally ("clients for other emulators" abandoned) | generic DZRP remotes; the 2.2.0 dezogif bitfield profile of the first version (reversed by the owner, D25) |
| D15 | One enabler flag `--remote-target URI`, every other field through `--set remote.*`; Qt only | CLAUDE.md's GUI-setting rule with the smallest flag surface | one dedicated flag per field |
| D16 | Remote verbs a target cannot serve return `Result::Unsupported` and are greyed with a reason | the facade's rule "every verb that can refuse says so" | hiding panels |
| D17 | Blocking waits call a wait hook (the local facade's `pump()`); connect and `CMD_INIT` are asynchronous; a session with oneself is refused by a per-process session token | single-threaded, an in-process server is drained only by the local `pump()` (`transport.h` `Server`); a self-session has no use | a client thread (architecture §5's reasons against threads hold); asynchronous panels; detecting self by address and port (misses a LAN address of the same host) |
| D18 | On a dezogif profile, nothing but `CMD_PAUSE` is sent while the program runs; breakpoint edits are an absorbed pause, or queued without Pause | any byte breaks the running program or goes unanswered (`ASYNCHRONOUS-BREAK-DESIGN.md`, "BREAK ON ANY BYTE") | DeZog's way, sending `CMD_SET_BREAKPOINTS` at once (an unannounced break with the async break, a timeout without it) |
| D19 | The 2.1.0 `"dezogif"` identity is resolved by the link: TCP = dezogif_ng; any other link is refused (revised by D25; the conservative serial profile and `remote.stub` are gone) | both forks answer 2.1.0 `"dezogif v2.2.1"`, and only dezogif_ng has a TCP transport (§2.4a) | a probe command to tell them apart (every candidate costs a session on one of them); always asking the user |
| D25 | Real Next over WiFi only: the serial and dezogif 2.2.0 profiles, R4.4 (sub-issue 16) and `remote.stub` are dropped (owner, 2026-11-27, GH #581; Q6 reversed, Q11 closed). When upstream dezogif supports WiFi, a profile is added then | "the better option is to only allow the Wifi option, so only dezogif_ng ... Drop the serial support, it's clumsy and less practical when Wifi is available" | Q11 option 1: accept no Run on the 2.2 profile (profile kept, untested); option 2: un-grey a `CMD_SET_SLOT` + `CMD_WRITE_MEM` upload, designed blind; option 3: Run on the client's say-so; keeping the serial link for cable rigs |
| D20 | The emulated-rig rows use vendored prebuilt dezogif_ng ROMs, pinned by build number and sha256 with their MIT notice; no submodule | owner, Q4 (2026-11-18): no sjasmplus dependency, and a test of a binary the owner also runs on the KS2 | building the ROMs from source (a new pinned toolchain); a git submodule (the owner withdrew that idea) |
| D21 | Upload is part of the PoC (the dezogif 2.2 grey-out is void: that profile is dropped, D25) | owner, Q5 | the `SET_SLOT` + `WRITE_MEM` fallback |
| D22 | R0.5 sends one unsupported command (24), last and once, through a test-only gate bypass in the probe | owner, Q10: confirm the silent reset on the KS2 at the cost of one session; the product client keeps no bypass | not exercising it (the round-2 plan) |
| D23 | Tasks are grouped into 18 sub-issues (16 withdrawn by D25): coupled or sequential tasks on the same files together, parallel ones apart; owner-run tasks and the gate on their own; R6 one placeholder | owner, 2026-11-18 ("group related tasks in the same subissue if possible, considering parallelization") | one sub-issue per task (36 issues, many tiny and strictly sequential) |
| D24 | A dezogif session is "no debuggee" from every `CMD_INIT` until its client has set SP, PC and the program's slots (those the client means it to use): Run, instruction steps and Run to Cursor unavailable ("no program loaded: upload one"), registers invalid, slots available and labelled `CMD_INIT` defaults; client-side, never inferred from register values. Applies to the dezogif_ng profile, the only dezogif profile (D25) | R0.5 on the KS2 (`REMOTE-TARGET-VALIDATION.md` §1.3): `CMD_INIT` rewrites the slots, and registers are zero only after a fresh entry from NextZXOS (stale after an earlier session), so only the client can say a program is set up | showing zero or stale registers as the target's state; inferring the state from zeros; greying the slots (the slots are the mapping `CMD_READ_MEM` goes through and the upload needs `CMD_SET_SLOT`) |


---

## 15. Target-seam inventory (R0.1)

Every public declaration of `jnext::dbg::Debugger` (`src/debug/debugger.h`), one row each
(overloads included), classified for the target seam of §3 (decision D1):

- **M, machine**: the facade keeps argument validation, the local-only guards (RZX, inside-delivery)
  and the attribution (MUTATE line, `note_mutation()`); the machine action is a `Target` call.
- **H, host-side**: unchanged; it reads the machine only through the facade (so through the target).
  Internals that touch the local machine are guarded for a non-local facade.
- **L, local-only**: stays on the local `Emulator`. On a non-local facade a refusing verb returns
  `Result::Unsupported` and a direct-value query returns its empty value, without touching the target.

"Gate" is the `Capability` the verb needs (or "local machine": no bit, local only). "Non-local
answer in R1" is what a `Debugger(Target&)` returns in this epic's R1; "R2.x serves it" marks the
verbs the later sub-issues widen. The set a non-local facade serves in R1 is `RegisterWrite`,
`Memory`, `PhysicalMemory`, `MmuSlots`, `NextRegs`, `Ports`, `SpriteData`, `SpritePaletteClip`
(`capabilities()` is the target's set intersected with it). The five rows marked ADDED are the
additions the owner approved (Q1, 2026-11-18); the table has 209 rows for 205 names.

Checked by a script that reads the header's public span and this table (exit 0 = every declaration
once, nothing extra). Corrections found while reading the bodies are in the reason column:
`probe_execute`, `raise_host_event`, `load_map`, `pump`, `live_raster` and `attached` are H but
read the local machine or local `DebugState` (`ds()`) in their bodies, `effective_page` reads
`emu.mmu()`, and `source_location()` (no argument) reads `emu.cpu()` for the PC; the
`load_source_map` / `load_program_sidecars` family arms local verification hooks. Stage B guards
each of those (the compiler lists `emu.` sites but only the definition of `ds()`, so this list is
the guide for `ds()` callers).

<!-- gh513-inventory-begin -->
| Method | Class | Gate | Non-local answer in R1 | Reason |
|---|---|---|---|---|
| `Debugger` (Emulator&) | H | none | local facade; builds and owns a `LocalTarget` | `Debugger(Emulator&)`, signature unchanged; no caller changes |
| `Debugger` (Target&) | H | none | non-local facade (`emu` null) | ADDED (Q1): `Debugger(Target&)`, TGT-01; the target outlives the facade |
| `~Debugger` | H | none | local mirrors torn down only when local | unhooks the machine; the non-local teardown touches no machine |
| `pause` | M | Pause | `Unsupported` (R2.2 serves it) | target primitive; the stop machinery is local `DebugState` |
| `run` | M | Run | `Unsupported` (R2.2) | same |
| `step_into` | M | InstructionStep | `Unsupported` (R2.4) | local path routes its one step through `Target::step_instruction` |
| `step_over` | M | InstructionStep | `Unsupported` (R2.4) | remote: temporary breakpoints by the facade's strategy |
| `step_out` | M | InstructionStep | `Unsupported` (R2.4) | same |
| `run_to` | M | RunToCursor | `Unsupported` (R2.2) | temporary breakpoint plus run |
| `run_to_source_line` | M | RunToCursor | `Unsupported` (R2.2) | resolves the line host-side, then `run_to` |
| `run_to_cycle` | L | CycleExact | `Unsupported` | no time in DZRP |
| `run_to_frame` | L | CycleExact | `Unsupported` | no time in DZRP |
| `run_to_end_of_frame` | L | CycleExact | `Unsupported` | no time in DZRP |
| `run_to_end_of_scanline` | L | CycleExact | `Unsupported` | no time in DZRP |
| `step_back` | L | Rewind | `Unsupported` | rewind ring lives in the local `Emulator` |
| `rewind_to_frame` | L | Rewind | `Unsupported` | same |
| `resume_blocked_by_corruption` | L | local machine | `nullopt` | corruption latch is a local-machine state error |
| `acknowledge_corruption` | L | local machine | `Unsupported` | same |
| `reset` | L | Reset | `Unsupported` | no reset in DZRP; local path is the loop driver |
| `state` | M | none (target run state) | `Target::run_state()`, `pause_reason` None | host composes the pause reason from local stop evidence; a remote stop is `NTF_PAUSE` |
| `magic_breakpoint` | L | MagicBreakpoint | `false` | the target's own setting |
| `set_magic_breakpoint` | L | MagicBreakpoint | `Unsupported` | same |
| `load` | L | Load | `Unsupported` | goes through the local loop driver (upload is R4.3) |
| `program_loads` | H | none | unchanged | host-side counter |
| `note_program_replaced` | H | none | unchanged | host-side; drops source guards |
| `armed` | L | local machine | `false` | arm bits drive local event hooks |
| `set_persistent_breakpoints` | L | local machine | `Unsupported` | local hook policy |
| `persistent_breakpoints` | L | local machine | `false` | local hook policy |
| `registers` | M | none (validity: Core) | `Target::registers()` | CMD_GET_REGISTERS carries Core; the other fields are `RegisterValidity` |
| `set_register` | M | RegisterWrite | dispatched | facade keeps the MUTATE line and argument checks |
| `peek` | M | Memory (Cpu); PhysicalMemory (Page, Rom, DivMmcRam) | dispatched | facade refuses identity-only kinds; local keeps the F1 read-arbiter path |
| `poke` | M | Memory (Cpu); PhysicalMemory (Page) | dispatched | facade keeps RZX and ROM-sentinel refusals and the MUTATE text |
| `mmu_slots` | M | MmuSlots | dispatched | CMD_GET_SLOTS |
| `set_mmu_slot` | M | MmuSlots | dispatched | CMD_SET_SLOT; slot range checked by the facade |
| `paging_ports` | L | PagingLatches | empty value | port latches are not in DZRP |
| `rom_select` | M | PhysicalMemory | dispatched; without the capability `MemSpace::cpu()` | DZRP ROM bank 0xFF names the image |
| `nextreg_peek` | M | NextRegs | dispatched | CMD_GET_TBBLUE_REG, the read path |
| `nextreg_write` | M | NextRegs | dispatched | facade keeps the MUTATE line |
| `nextreg_selected` | L | PagingLatches | empty value | the NR select latch (port 0x243B) is not in DZRP |
| `port_in` | M | Ports | dispatched | CMD_READ_PORT (remote jnext, dezogif_ng 1-23) |
| `port_out` | M | Ports | dispatched | CMD_WRITE_PORT; the soft-reset delivery guard is local-only |
| `raster` | L | Video | empty value | no raster position in DZRP |
| `time` | L | MachineTime | empty value | no time in DZRP |
| `time_epoch` | L | MachineTime | empty value | same |
| `sprites` | M | SpriteData | dispatched; the facade pads to `SPRITE_COUNT` | CMD_GET_SPRITES (dezogif_ng answers zeros) |
| `sprite_attr_raw` | M | SpriteData | dispatched | same |
| `set_sprite_attr_raw` | M | SpriteData | dispatched | same |
| `pattern_ram` | M | SpriteData | dispatched; empty view unless the size is `PATTERN_RAM_BYTES` | CMD_GET_SPRITE_PATTERNS |
| `write_pattern_ram` | M | SpriteData | dispatched | CMD 19 family |
| `sprite_palette_rgb333` | M | SpritePaletteClip | dispatched | DZRP serves the sprite palette only |
| `sprite_clip` | M | SpritePaletteClip | dispatched | DZRP serves the sprite clip |
| `copper` | L | Copper | empty value | no Copper command |
| `ay_registers` | L | Audio | `Unsupported` | no audio command |
| `turbosound_enabled` | L | Audio | empty value | no audio command |
| `ay_mode` | L | Audio | empty value | no audio command |
| `stereo_mode` | L | Audio | empty value | no audio command |
| `audio_mute_mask` | L | Audio | empty value | no audio command |
| `audio_state` | L | Audio | empty value | no audio command |
| `audio_channel_mute_mask` | L | Audio | empty value | no audio command |
| `audio_scope_enabled` | L | Audio | empty value | no audio command |
| `audio_log_enabled` | L | Audio | empty value | no audio command |
| `stems_recording` | L | Audio | empty value | no audio command |
| `psg_recording` | L | Audio | empty value | no audio command |
| `set_audio_mute_mask` | L | Audio | `Unsupported` | no audio command |
| `set_audio_channel_mute_mask` | L | Audio | `Unsupported` | no audio command |
| `clear_audio_drops` | L | Audio | `Unsupported` | no audio command |
| `set_audio_scope_enabled` | L | Audio | `Unsupported` | no audio command |
| `stems_record_start` | L | Audio | `Unsupported` | no audio command |
| `stems_record_stop` | L | Audio | `Unsupported` | no audio command |
| `set_audio_log_enabled` | L | Audio | `Unsupported` | no audio command |
| `audio_log_clear` | L | Audio | `Unsupported` | no audio command |
| `audio_log_resize` | L | Audio | `Unsupported` | no audio command |
| `audio_log_export` | L | Audio | `Unsupported` | no audio command |
| `psg_record_start` | L | Audio | `Unsupported` | no audio command |
| `psg_record_stop` | L | Audio | `Unsupported` | no audio command |
| `audio_scope_samples` | L | Audio | `Unsupported` | no audio command |
| `audio_log_entries` | L | Audio | `Unsupported` | no audio command |
| `ctc_state` | L | CtcDma | empty value | no CTC command |
| `dma_state` | L | CtcDma | empty value | no DMA command |
| `disassemble` | H | Memory (reads) | plain Cpu reads through the target | no fetch prediction without a local machine |
| `instruction_length` | H | Memory (reads) | same | same |
| `is_call_like` | H | Memory (reads) | same | same |
| `memory_reader` | H | Memory (reads) | plain Cpu reads through the target | local keeps the PC-instruction prediction (FetchOverlays) |
| `operand_reader` | H | Memory (reads) | same | local keeps `predict_data_reader` |
| `call_stack` | L | CallStackTracked | empty value | a remote stack is rebuilt by walking (`c_frames`) |
| `call_stack_enabled` | L | CallStackTracked | `false` | tracker lives in the local `Emulator` |
| `set_call_stack_enabled` | L | CallStackTracked | `Unsupported` | same |
| `trace_enabled` | L | Trace | `false` | no trace in DZRP |
| `set_trace_enabled` | L | Trace | `Unsupported` | same |
| `trace_clear` | L | Trace | `Unsupported` | same |
| `trace_resize` | L | Trace | `Unsupported` | same |
| `trace_entries` | L | Trace | `Unsupported` | same |
| `trace_export` | L | Trace | `Unsupported` | same |
| `framebuffer` | L | Video | empty value | no video in DZRP |
| `render_layer` | L | Video | `Unsupported` | same |
| `palette` | L | Video | empty value | DZRP has the sprite palette only |
| `palette_priority` | L | Video | empty value | same |
| `set_palette` | L | Video | `Unsupported` | same |
| `active_ula_palette_bank` | L | Video | empty value | same |
| `ula_screen_regs` | L | Video | empty value | no video in DZRP |
| `clip_window` | L | Video | empty value | no video in DZRP |
| `input_state` | L | Input | empty value | no input command |
| `subscriptions` | H | none | unchanged | host-side event table; empty on a non-local facade |
| `events_fired_since` | H | none | unchanged | host-side latch ring; empty on a non-local facade |
| `set_border` | L | Video | `Unsupported` | CMD_SET_BORDER is removed in DZRP 2.2.0 |
| `machine` | L | MachineTime | empty value | no machine info in DZRP |
| `coverage_enable` | L | Coverage | `Unsupported` | no coverage in DZRP |
| `coverage_enabled` | L | Coverage | `false` | no coverage in DZRP |
| `coverage_clear` | L | Coverage | `Unsupported` | no coverage in DZRP |
| `coverage` | L | Coverage | empty value | no coverage in DZRP |
| `mem_coverage_enable` | L | Coverage | `Unsupported` | no coverage in DZRP |
| `mem_coverage_enabled` | L | Coverage | `false` | no coverage in DZRP |
| `mem_coverage_clear` | L | Coverage | `Unsupported` | no coverage in DZRP |
| `mem_coverage` | L | Coverage | `Unsupported` | no coverage in DZRP |
| `mem_coverage_fetch` | L | Coverage | empty value | no coverage in DZRP |
| `mem_coverage_spaces` | L | Coverage | empty value | no coverage in DZRP |
| `executed_source_lines` | L | Coverage | empty value | no coverage in DZRP |
| `subscribe` | M | by kind: Execute -> ExecuteBreakpoints; Mem -> Watchpoints; Host -> none (host-side); every other kind -> MachineEvents | `Unsupported` for every kind (R2.2/R2.3 widen it) | remote breakpoints and watchpoints are R2; other kinds need machine hooks |
| `unsubscribe` | H | none | unchanged | host-side event table |
| `set_enabled` | H | none | unchanged | same |
| `subscribe_source_line` | M | ExecuteBreakpoints | `Unsupported` (R2.2) | expands to execute subscriptions |
| `unsubscribe_group` | H | none | unchanged | host-side event table |
| `set_group_enabled` | H | none | unchanged | same |
| `master_enabled` | H | none | unchanged | host-side switch; the local mirror into `DebugState` is guarded |
| `set_master_enabled` | H | none | unchanged | same |
| `client_enabled` | H | none | unchanged | host-side switch |
| `set_client_enabled` | H | none | unchanged | same |
| `probe_execute` | H | none | empty vector | host-side table query, but its body stamps the event from the local machine: guarded |
| `raise_host_event` | H | none | `Ok`, nothing delivered | no Host subscriber can exist (`subscribe` refuses); the body reads the local clock: guarded |
| `press_key` (name) | L | Input | `Unsupported` | no input command |
| `press_key` (MatrixKey) | L | Input | `Unsupported` | no input command |
| `set_key` | L | Input | `Unsupported` | no input command |
| `set_extended_key` | L | Input | `Unsupported` | no input command |
| `set_joystick` | L | Input | `Unsupported` | no input command |
| `press_nmi` | L | Input | `Unsupported` | no input command |
| `screenshot` | L | Capture | `Unsupported` | captures read the local renderer |
| `flush_captures` | L | Capture | `Unsupported` | same |
| `ula_screen_dump` | L | Video | empty value | reads local video memory |
| `bookmark_save` | L | MachineState | `Unsupported` | state images are local (DZRP 50/51 unused in R1) |
| `bookmark_restore` | L | MachineState | `Unsupported` | same |
| `bookmarks` | L | MachineState | empty value | same |
| `save_snapshot` | L | MachineState | `Unsupported` | same |
| `at_frame_boundary` | L | MachineState | `false` | frame boundary is a local-machine notion |
| `save_state_bytes` | L | MachineState | `Unsupported` | state images are local |
| `load_state_bytes` | L | MachineState | `Unsupported` | same |
| `rewind_enabled` | L | Rewind | `false` | rewind ring is local |
| `set_rewind_enabled` | L | Rewind | `Unsupported` | same |
| `rewind_range` | L | Rewind | empty value | same |
| `rewind_blocked` | L | Rewind | `Result::Unsupported` inside the optional | same |
| `resize_rewind_buffer` | L | Rewind | `Unsupported` | same |
| `load_map` | H | none | unchanged | host-side symbol table; binds `emu.predict_fetch` into the toolchain symbols (`debugger.cpp:275`): guarded |
| `clear_symbols` | H | none | unchanged | same |
| `lookup` | H | none | unchanged | same |
| `lookup_name` | H | none | unchanged | same |
| `symbols` | H | none | unchanged | same |
| `set_user_label` | H | none | unchanged | host-side annotations |
| `remove_user_label` | H | none | unchanged | same |
| `set_user_comment` | H | none | unchanged | same |
| `annotations` | H | none | unchanged | same |
| `annotations_revision` | H | none | unchanged | same |
| `load_annotations` | H | none | unchanged | same |
| `save_annotations` | H | none | unchanged | same |
| `replace_annotations` | H | none | unchanged | same |
| `toolchain_symbols` | H | none | unchanged | host-side symbol table |
| `export_skoolkit` | H | none | unchanged | host-side export; coverage data omitted |
| `export_ghidra` | H | none | unchanged | same |
| `import_skoolkit` | H | none | unchanged | host-side import |
| `import_ghidra` | H | none | unchanged | same |
| `load_source_map` | H | none | unchanged | host-side; the local verify hooks it arms (`verify_at_first_execution`) are guarded |
| `clear_source_map` | H | none | unchanged | host-side; local guard teardown guarded |
| `source_map` | H | none | unchanged | host-side |
| `source_map_status` | H | none | unchanged | host-side |
| `variables` | H | none | unchanged | host-side variable store |
| `c_frames` | H | CallStackTracked (tracked frames only) | existing no-tracker path | reads the local tracker when present (`debugger_cframes.cpp`) |
| `c_locals` | H | Memory (reads and writes through the facade) | unchanged | reads through the facade |
| `c_globals` | H | Memory (reads and writes through the facade) | unchanged | reads through the facade (same `Env` / `eval_var` path as `c_locals`) |
| `read_c_value` | H | Memory (reads and writes through the facade) | unchanged | reads through the facade (same path) |
| `write_c_value` | H | Memory (reads and writes through the facade) | unchanged | writes through `poke` |
| `write_c_value_row` | H | Memory (reads and writes through the facade) | unchanged | writes through `poke` (same path as `write_c_value`) |
| `c_variables_status` | H | none | unchanged | host-side |
| `c_children` | H | Memory (reads and writes through the facade) | unchanged | reads through the facade |
| `c_children_row` | H | Memory (reads and writes through the facade) | unchanged | reads through the facade (same path as `c_children`) |
| `source_location` (addr) | H | none | unchanged | host-side lookup |
| `source_location` (no argument) | H | none | unchanged | host-side; Stage B reads the PC through `registers()`, not `emu.cpu()` (`debugger_source.cpp:651`) |
| `source_location` (space, addr) | H | none | unchanged | host-side lookup |
| `effective_page` | H | MmuSlots | the slot's `effective_page` | local reads `emu.mmu().get_effective_page` (the slot's page, not the fetch prediction; `debugger_source.cpp:607`): guarded |
| `source_page` | H | MmuSlots | the slot's `space`; without MmuSlots `cpu()` | local keeps `predict_fetch`; plan section 11 "Overlays in the fetch identity" |
| `load_program_sidecars` | H | none | unchanged | host-side; arms local verification windows: guarded |
| `source_step` | M | Into/Over/Out: InstructionStep; Back, ReverseContinue: Rewind (L) | `Unsupported` (R2.4 serves Into/Over/Out; Back and ReverseContinue stay local) | strategy is host-side; the single steps are target primitives |
| `attach` | H | none | unchanged | host-side client list; the local arm bits mirror into `DebugState` guarded |
| `detach` | H | none | unchanged | same |
| `set_listener` | H | none | unchanged | host-side |
| `add_service` | H | none | unchanged | host-side |
| `remove_service` | H | none | unchanged | host-side |
| `pump` | H | none | unchanged | drains services, compacts the event table; its hint and drain arm read local `DebugState` (`ds().paused()`, `debugger_session.cpp:528/576/595`): guarded |
| `stop_policy` | H | none | unchanged | host-side |
| `set_stop_policy` | H | none | unchanged | host-side |
| `set_live_raster` | H | none | unchanged | host-side; the local mirror is guarded |
| `live_raster` | H | none | unchanged | host-side flag, read from local `DebugState` (`ds().live_raster()`, `debugger_session.cpp:627`): guarded, a non-local facade keeps its own value in `Impl` |
| `attached` | H | none | unchanged | host-side flag, read from local `DebugState` (`ds().attached()`, `debugger_session.cpp:641`): guarded, same |
| `log` | H | none | unchanged | host-side listener fan-out |
| `set_loop_driver` | L | local machine | `Unsupported` | the loop owner is a local construct |
| `on_cold_boot_begin` | L | local machine | `Unsupported` | local cold-boot machinery |
| `on_cold_boot_done` | L | local machine | `Unsupported` | same |
| `state_revision` | H | none | unchanged | host-side counter |
| `capabilities` | H | none | `kNonLocalServed` intersected with the target's set | ADDED (Q1), TGT-02; direct value |
| `why_unavailable` | H | none | the section 11 reason for the capability; "" when available | ADDED (Q1), TGT-02 |
| `target_info` | H | none | the target's `TargetInfo`, verbatim | ADDED (Q1), TGT-03 |
| `register_validity` | H | none | the target's mask, bits above `Count` dropped | ADDED (Q1), TGT-04 (the register validity mask) |
<!-- gh513-inventory-end -->
