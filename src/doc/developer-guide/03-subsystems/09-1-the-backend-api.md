# 3.9.1 The backend API

Five headers in `src/debug/` are the whole interface a frontend sees:

| Header | Declares |
|---|---|
| `debugger.h` | `jnext::dbg::Debugger`, and the session types: `ClientKind`, `ClientInfo`, `Listener`, `Service`, `PumpBudget`, `ServiceHint`, `PausedInfo`, `StopPolicy`, `LoopDriver`, `LogLevel` |
| `events.h` | the event vocabulary: `EventKind` and its sub-kinds, `Event`, `EventFilter`, `Subscription`, `SubscriptionInfo`, `Condition`, `Handler`, `Action`, `Hit`, `ClientId`, `EventId` |
| `inspect.h` | the inspection value types: `MemSpace`, `SlotInfo`, `RegId`, `RunState`, `PauseReason`, `Time`, `MachineInfo`, `RewindRange`, `InputState`, `Layer`, `ClipLayer`, `PaletteId` and the rest |
| `result.h` | `Result`, the closed set of refusals, and `Expected<T>` |
| `target.h` | the target seam: `Target`, `TargetInfo`, `TargetKind`, `Capability`, `CapabilitySet`, `RegisterValidity` |

The first four are a frozen interface; `target.h` is published and lint-checked like
them but not frozen, because the remote targets extend it. A verb is added only by owner decision, and each
declaration says which capability id of `doc/design/DEBUG-SUBSYSTEM-ARCHITECTURE.md`
§4 it serves. `doc/design/debug-subsystem/b0-cap-traceability.md` maps each
capability id to its declarations, though not completely: `rgb333_to_argb()`,
for one, is missing from it.

## Conventions

**Every verb that can refuse returns a `Result`.** The set is closed, and every
value is pinned by `debug_types_check.cpp`:

| Value | `Result` | Meaning |
|---|---|---|
| 0 | `Ok` | done |
| 1 | `RefusedRunning` | needs a paused machine |
| 2 | `RefusedPaused` | needs a running machine |
| 3 | `RefusedCorrupt` | an unacknowledged corruption incident blocks it (CTL-11) |
| 4 | `RefusedRzx` | an RZX is recording or playing |
| 5 | `RefusedUnavailable` | benign: the thing is not there right now (empty rewind buffer, trace off, no loop driver, an unknown bookmark) |
| 6 | `RefusedReadOnly` | a ROM target |
| 7 | `InvalidPage` | a page number that names no page |
| 8 | `NotAtFrameBoundary` | a frame-boundary-only verb, mid-frame, asked not to advance |
| 9 | `NoFrame` | a deferred capture that never got its frame |
| 10 | `Unsupported` | there is no such thing, for example a verb called from inside an event delivery that may not be |

`result_name()` gives each one stable lowercase spelling for logs and protocol
error strings, and `ok(r)` is the named test for success.

**A verb that refuses and also yields data returns `Expected<T>`**: a `status`
and a `value` in one object, testable with `if (auto r = ...)`. On a refusal the
value is value-initialised, with one exception: `peek` and `poke` report how
many bytes did transfer even when they refuse.

**A query that cannot refuse returns its value directly.** The class is listed
in full in `debugger.h`'s "DIRECT-VALUE QUERIES" banner, with per-group counts
so the list can be audited. Moving a query onto that list is a claim that it
cannot fail. `pump()` is in neither class: it is the loop owner's service call.

**Every transition and every mutation is attributed.** A verb that pauses,
resumes, steps, resets, loads or writes takes `ClientId by` as its first
argument, and the backend broadcasts transitions with it. Reads take none. The
backend itself acts as `CLIENT_NONE`.

**No ownership token, no arbitration.** One machine, any number of clients, and
the last verb wins. The only thing owned is a subscription, which only the
client that created it may change or remove.

**Memory is addressed by `MemSpace`, and the index is part of the space.**

| `MemSpace` | Addresses |
|---|---|
| `MemSpace::cpu()` | the live 64 KB CPU map, every overlay included (DivMMC, Multiface, Layer 2, the NR 0x8C alternate ROM) |
| `MemSpace::page(p)` | the physical 8 KB page `p`, numbered as NR 0x50-0x57 numbers it (0..223), regardless of any overlay. 0xFE and 0xFF, the ROM sentinels, answer `InvalidPage` |
| `MemSpace::rom(i)` | the 16 KB ROM image `i` (0..3), read-only |

`MemSpace` is also the answer to *what supplied this byte*: the read arbiter
(`Mmu::route()`) names its source with the same type, so it carries nine more
kinds that only the arbiter produces: `boot_rom()`, `multiface_rom()`,
`multiface_ram()`, `divmmc_rom()`, `divmmc_ram(bank)`, `alt_rom(i)`,
`layer2(page)`, `config(bank)` and `floating()` (nothing answers). `peek` and
`poke` of one of them answer `Unsupported` and write nothing, until a consumer
adds the access with its own rows. The type lives in `debug/mem_space.h`
(standard headers only, so the core's `memory/mmu.h` can return it), and
`FetchSource` is its name in the role of an opcode fetch's source.

A client never composes a space from a slot's page number. On the Next a ROM
slot's `effective_page` is an un-shifted SRAM page index, outside `page()`'s
numbering. So `mmu_slots()` returns each slot's complete backing store as
`SlotInfo::space` plus `SlotInfo::space_offset`. `rom_select()` names the image
legacy paging selects, even while RAM is paged at 0x0000.

`space` is the slot's OWN source. `SlotInfo::now` is what a read of the slot
reaches right now, overlays included (DivMMC, Multiface, Layer 2, alt ROM,
config mode, boot ROM): `Mmu::route(slot << 13).space`, the live data route of
the slot's first byte. One value per slot is complete, because every arm of the
VHDL arbiter switches on `cpu_a(15:13)` boundaries or coarser. It is the DATA
view: the instruction at the PC may come from elsewhere, which is what
`source_page(pc)` answers.

The spelling of a space for a human or a file (the tags `P0E`, `ROM1`, `DIVRAM3`..., the physical
text and the `AddressStyle`) is `debug/long_address.h`. The tags are a stable format; they are described
in [3.9.5.1](09-5-source-level-debugging/01-which-memory.md), with the slot that holds a page >= `0xE0`
and reads nothing.

## The capability families

Each family keeps its design id prefix, which is how the headers, the tests and
the design documents refer to it.

### Control — CAP-CTL

| Verb | What it does |
|---|---|
| `pause(by)` | stop at the next instruction boundary. Idempotent; a second pause re-attributes the stop to its caller |
| `run(by)` | resume. Still `Ok` on a running machine. Subject to the corruption gate |
| `step_into(by)` | one instruction, **synchronously**, frame-loop aware: a step at a `HALT` runs the halt out |
| `step_over(by)`, `step_out(by)` | **asynchronous**: the stop arrives later as a `Paused` push |
| `run_to(by, addr)`, `run_to_source_line(by, "file:line")`, `run_to_cycle(by, c)`, `run_to_frame(by, f)`, `run_to_end_of_frame(by)`, `run_to_end_of_scanline(by)` | resume until a target. `run_to_source_line` arms a transient `Execute` group at every start of the line (each tied to its memory, `subscribe_source_line`); the first one reached stops the machine and the stop reads `RunTo` with that address. It is refused, the machine untouched, for a line with no code. A run-to issued while the machine RUNS first drops the caller's own transient targets (a second Run to Here replaces the first), never another client's |
| `step_back(by, n)`, `rewind_to_frame(by, f)` | rewind, synchronously. A benign refusal is `RefusedRzx` or `RefusedUnavailable` (no ring or an empty one, a frame outside it or not recorded, the trace off or empty, or a step back that would replay across a debugger change), and logs its reason |
| `resume_blocked_by_corruption()`, `acknowledge_corruption(gen)` | the CTL-11 gate after a failed restore |
| `reset(by, Soft \| Hard)` | `Soft` is `Emulator::soft_reset()`. `Hard` is the reconstruct contract of [3.9.3](09-3-sessions-the-pump-and-reconstruct.md) |
| `load(by, path)` | through the loop owner's `LoopDriver::load`; same contract when the load rebuilds the machine |
| `state()` | `RunState`: paused, step mode, `pause_reason`, cycle, frame, PC |
| `magic_breakpoint()`, `set_magic_breakpoint(on)` | the magic opcode switch |
| `armed()`, `persistent_breakpoints()`, `set_persistent_breakpoints(on)` | whether the hot loop consults the backend at all |

`step_over()` asks `is_call_like()` about the instruction at PC (`CALL`,
`CALL cc`, `RST`, `DJNZ`). If it is, it arms a transient `Execute`
subscription at the next instruction and resumes. Otherwise it is a
`step_into()`.

### Inspection and mutation — CAP-INS

Reads never perturb the machine. Writes are first-class, logged by the backend,
and follow the contract of [3.9.2](09-2-event-delivery-and-mutation.md).

| Area | Reads | Writes |
|---|---|---|
| registers | `registers()` | `set_register(by, RegId, v)`, one register at a time. Setting `PC` clears `halted` |
| memory | `peek(space, addr, n, buf)`, `memory_reader()`, `operand_reader()` | `poke(by, space, addr, n, buf)` |
| paging | `mmu_slots()`, `paging_ports()`, `rom_select()` | `set_mmu_slot(by, slot, page)`, through the NR 0x50+slot write handler |
| NextREG | `nextreg_peek(reg)`, `nextreg_selected()` | `nextreg_write(by, reg, v)`, which runs the register's own handler |
| ports | — | `port_in(by, port)`, `port_out(by, port, v)`; both dispatch like the guest's `IN`/`OUT` and are perturbing by nature |
| time and raster | `time()`, `time_epoch()` (changes when time moves without executing), `raster()`, `machine()` | — |
| sprites | `sprites()`, `sprite_attr_raw(i)`, `pattern_ram()`, `sprite_palette_rgb333(bank, i)`, `sprite_clip()` | `set_sprite_attr_raw(...)`, `write_pattern_ram(...)` |
| Copper | `copper()` | — |
| audio | `ay_registers(chip)`, `turbosound_enabled()`, `ay_mode()`, `stereo_mode()`, `audio_mute_mask()`, `audio_channel_mute_mask()`, `audio_state()`, `ctc_state()` (the four CTC channels with their computed ZC/TO rates), `dma_state()` (the DMA's prescaler, nominal rate, addresses and counter), `audio_log_enabled()`, `audio_log_entries(since_seq)`, `audio_log_export(path)`; INS-24: `audio_scope_enabled()`, `audio_scope_samples(count)`, `stems_recording()`, `psg_recording()` | `set_audio_mute_mask(by, m)`, `set_audio_channel_mute_mask(by, m)` (host-side, never in a snapshot or an RZX), `clear_audio_drops(by)` (zeroes the dropped-write counters in `audio_state().drops`; host-side too), `set_audio_log_enabled(by, on)` (a client's request; the log is on while any live client asks), `audio_log_clear(by)`, `audio_log_resize(n)`; INS-24: `set_audio_scope_enabled(by, on)`, a per-client request like call tracking: the mixer source tap is on while any live client (an observer too) asks and the machine is not `--silent` (refused then), a tap taken off and on again starts afresh, and `audio_scope_samples()` returns the newest `min(count, 8192, collected)` samples of each of the sixteen sources (`AudioScopeBlock`), refused while off. The samples are the hardware levels before any mute or gain (the source tap, in the audio chapter); `psg_record_start(by, path)` and `psg_record_stop(by)` write and finish the `.psg` files (one per chip, see 3.4; a recording like the stems, refused while one runs or when `path` cannot be created); `stems_record_start(by, dir)` writes seven per-source WAV stems (`ay0 ay1 ay2 dac beeper pi mix`) into `dir`, created if missing, and `stems_record_stop(by)` finalises them: a recording, not a client request, so it survives the client that started it (`by` is attribution only) and installs the same tap a scope request does. Start is refused under `--silent`, while one runs, and when `dir` or a file cannot be created (nothing is left behind); stop is refused when nothing records or on a write error (the files are closed either way) |

| video | `framebuffer()`, `render_layer(layer, vc, dst, stride)`, `palette(id)`, `palette_priority(id)`, `active_ula_palette_bank()`, `ula_screen_regs()`, `clip_window(layer)` | `set_palette(...)`, `set_border(by, colour)` |
| disassembly | `disassemble(addr, n, symbols)`, `instruction_length(addr)`, `is_call_like(addr)` | — |
| call stack and trace | `call_stack()`, `trace_entries()`, `trace_recorded()`, `trace_export(path)` | `set_call_stack_enabled(by, on)` (a per-client request, [3.9.5.10](09-5-source-level-debugging/10-c-frames-and-values.md)); C variables: `c_frames()`, `c_locals(frame)`, `c_globals()`, `read_c_value(frame, path)`, `c_variables_status()` (all `const`, none bumps the revision), `set_trace_enabled`, `trace_clear`, `trace_resize` |
| coverage | `coverage()`, `coverage_enabled()`; INS-21: `mem_coverage_enabled()`, `mem_coverage(space, addr, n, out)`, `mem_coverage_fetch(addr)`, `mem_coverage_spaces()`, `executed_source_lines(file)` | `coverage_enable`, `coverage_clear`; INS-21: `mem_coverage_enable`, `mem_coverage_clear` |
| input | `input_state()` | see input injection below |
| the event model | `subscriptions(include_transient)`, `events_fired_since(seq)` | see [3.9.2](09-2-event-delivery-and-mutation.md) |

Four of these are worth understanding before using them.

**`peek(MemSpace::cpu())` is `Mmu::peek()`.** `Mmu::read()` is the guest's
read: it captures the byte into the +3 floating-bus latch on a contended access
and raises the data-breakpoint latch on a READ watchpoint. `Mmu::peek()` wraps
`read()` under `DebugState::InspectionScope` and puts the floating-bus byte
back. It wraps rather than copies, so the overlay arbitration (boot ROM,
Multiface, DivMMC, Layer 2, alternate ROM, config mode) cannot drift between
the two. The trace's word at SP reads the same way.

**The frame number is a tag, not the raw counter.** `Emulator::frame_num()` is
post-incremented at the start of each frame, so during frame K it reads K+1.
`time().frame` and `state().frame` report `frame_num() - 1`. That is the tag
the rewind slot for the frame carries, and the frame `--delayed-keypress-frames N`
lands on. A rewind lands on a frame start the ring has already counted;
`RewindRange::at_restored_frame_start` says when the machine sits on one, and
`run_to_frame()` takes its base from it.

**`raster()` and `time()` of a paused machine are snapshots taken at the
query.** While the machine runs they report the live beam from the clock.

**`audio_state()` decodes; `audio_log_entries()` records.** `audio_state()` is a direct value: one
consistent read of the whole audio chain (`AudioState`, `src/debug/inspect.h`), decoded from the chips'
own latches with no NextREG read handler run. Per AY chip it carries the 16 raw registers, the address
latch, pan, mono and whether the chip reaches the mix; per channel the 12-bit tone period, the R7 gates,
the volume or envelope flag and an `amplitude`, the level the channel plays while its gate is open
(through the AY or YM curve, so a level bar does not follow the square wave); per chip the noise period
and the envelope (period, shape, the 5-bit step, its motion). Beside them are the DAC values, the
NR 0x84 port families, the beeper, Pi I2S and host lines, and the dropped-write counters (`drops`, one
per `AudioDropReason`, host state cleared only by `clear_audio_drops()`). The pitch arithmetic is not in
the query: `src/debug/audio_math.h` (standard headers only, so published) turns a period and a clock
into hertz, the nearest note with its cents (A4 = 440 Hz, sharps only) and the envelope's four-character
glyph, and takes the clock from `AudioState::psg_clock_hz` (1.75 MHz on a Next), never a literal. A
frontend decodes with it, so a GUI, a script and a test name the same note.

The write log is the other half: the ring (`AUDIO_LOG_DEFAULT_ENTRIES` = 65536, `audio_log_resize()` up
to 2^22) exists only while some live client asks (`set_audio_log_enabled()`; observers count; the
effective state is `audio_log_enabled()`), and its `seq` is never reused in a run, so a client that
fetches `audio_log_entries(since_seq)` can tell what it missed. Entries come from the core's write tap
(3.4); reset, state-load and rewind enter as marker rows, and a rewind landing removes the rows from
its own cycle on. `audio_log_export()`, the Qt Log tab's Export and the `--audio-log` stream
(`AudioLogStream`, an observer and a `Service` whose `pump()` hook drains the ring into the file) all
write through `src/debug/audio_log_csv.h`, so the three formats cannot differ. `psg_record_start()` / `psg_record_stop()` / `psg_recording()` (INS-24) are a second, independent consumer of the same tap: the `.psg` recorder is fed straight from the sink, not from the ring, so it works with the log off (see 3.4). A frontend must call
`set_audio_log_enabled(false)` when it stops looking: the tap costs the machine nothing while no one asks,
and nothing else turns it off. Log, counters and both mute masks are host state: never in a snapshot or
an RZX, and invisible to the Z80 (`audio_debug_test`, AIZ rows).

`render_layer()` (`src/debug/debugger_render.cpp`) draws one of the eight
`Layer` views of the paused frame: composite, ULA primary and shadow, Layer 2
active and shadow, sprites, tilemap, and the NR 0x4A background. It fills rows
0..vc of a `RENDER_WIDTH`-wide buffer with `0x00000000`, so alpha 0 means
transparent. It then replays every per-scanline change log the way
`Renderer::render_frame` does, so a raster split shows as on screen. The render
is state-preserving: the replay walks each log to its end, and the port 0x303B
sprite status bits are saved and restored. `debugger_backend_test` INS-14-08
compares the whole serialised machine state around each view.

### Events — CAP-EVT

| Verb | What it does |
|---|---|
| `subscribe(by, Subscription)` | register a subscription owned by `by`; returns its `EventId` |
| `unsubscribe(by, id)`, `set_enabled(by, id, on)` | owner only |
| `subscribe_source_line(by, "file:line", like)` | a source breakpoint: resolves the line in the live source map and subscribes one `Execute` per start, each a copy of `like` with `lo = hi = start.address` and `space = start.space`, all under one new `GroupId`. All or nothing; refused with no map, no code at the line, or a `like` that is not `Execute` |
| `unsubscribe_group(by, group)`, `set_group_enabled(by, group, on)` | every member of a source breakpoint; owner only. `SubscriptionInfo::group` says which group a listed subscription belongs to (`GROUP_NONE` for a plain one) |
| `master_enabled()`, `set_master_enabled(on)` | suspend every non-transient subscription without touching its own flag |
| `client_enabled(cid)`, `set_client_enabled(cid, on)` | the per-client switch |
| `probe_execute(pc)` | the ids of every live `Execute` subscription that would fire at `pc`, with its condition evaluated. A pure query, for step loops |
| `raise_host_event(by, name)` | raise a `Host` event, `script1`..`script8` or any name up to `MAX_HOST_EVENT_NAME` |

[3.9.2](09-2-event-delivery-and-mutation.md) describes the subscription model
and the delivery contract.

### Input injection and capture — CAP-IN, CAP-CAP

**Pulses append.** `press_key(by, name | MatrixKey, hold_frames)` queues a
pulse on `Keyboard`'s auto-type queue. `Keyboard::queue_auto_type()` appends
for every producer: the phantom typist, the tape `LOAD ""` sites,
`--delayed-keypress` and the backend. An append behind an entry in flight
leaves that entry's counters alone, so a held key does not restart its hold.
`Keyboard::MAX_AUTO_TYPE_KEYS` (16) caps the union of what every producer
queued. A pulse that does not fit is refused with `RefusedUnavailable` and the
count that was queued.

**Every injection lands at the frame edge.** A pulse or a level set
(`set_key`, `set_extended_key`) issued during frame N — from a handler, from a
remote command in a pump, from a CLI countdown — is applied at the end of frame
N and is visible to the guest from frame N+1. The level sets are queued on
`Keyboard` and applied first thing in the edge's `tick_auto_type()`, so a
handler cannot change what the rest of its own frame reads. `end_of_frame()`
delivers the `Frame` event before that tick, so an `on frame N` handler's pulse
is pressed by frame N's own tick. `set_joystick` and `press_nmi` are immediate.

**Screenshots wait for the next rendered frame.** `screenshot(by, path,
layer_mask, format)` only queues. `pump()` writes every capture whose frame has
been rendered since it was queued (`Emulator::rendered_frames()` moved), before
any command of that pump can change the machine. While a capture waits, its
layer mask is armed on the renderer and a force-render bit makes sure the next
frame is rendered whatever the frontend's render-skip hint says. A paused
machine renders nothing, so the capture is held, with one warning.
`flush_captures(by)` is the exit bound. It answers `NoFrame` if any of `by`'s
captures is still pending (they are dropped), `RefusedUnavailable` if one failed
to write since the last call, and `Ok` otherwise. A capture survives its
requester's detach and every machine rebuild. The PNG and `.SCR` writers live in
`src/core/screenshot.*`, below the platform layer.

`ula_screen_dump()` returns the ULA screen as a `.SCR` image. Layer 2, tilemap
and pattern RAM come out of `peek(MemSpace::page(...))`.

### State and rewind — CAP-ST

**Saves share one rule.** `save_state_bytes`, `bookmark_save` and
`save_snapshot` reach a frame boundary through one helper. At a boundary they
save. Mid-frame, `SaveStateMode::RefuseMidFrame` answers `NotAtFrameBoundary`,
and `AdvanceToBoundary` runs the frame out under `SuspendScope` and logs a
`MUTATE clock … by <client>` line, because emulated time moved under every other
client. `save_snapshot` always advances, as `--delayed-snapshot` does, and
writes the file by extension through `save_snapshot_file()` in `src/core/`.

A window inside the frame edge is not a boundary. Between the `Frame` delivery
and the end of `tick_auto_type()` the machine is not the state `run_frame()`
hands back, so a save from a `Frame` handler is refused, or answers
`NotAtFrameBoundary`.

**Bookmarks** are named, in memory and per client: `bookmark_save`,
`bookmark_restore`, `bookmarks(cid)`. A client holds at most 8; a ninth new name
is refused and re-saving a name replaces it. They are freed at detach and
survive a hard reconstruct. A restore into a machine of another type or
snapshot width is refused before `load_state` runs, so nothing is latched.
DZRP's `READ_STATE`/`WRITE_STATE` and ZRCP's `snapshot-save`/`snapshot-load`
are bookmarks.

`load_state_bytes` restores in-process bytes. A failure latches corruption,
which the CTL-11 gate then holds every resume on. The rewind controls are
`rewind_enabled`, `set_rewind_enabled`, `rewind_range()`, `resize_rewind_buffer`
and `rewind_blocked()`, which returns the `Result` a rewind would refuse with,
for greying a control before it is clicked. It knows only the refusals that do
not depend on the target: an RZX, no ring, an empty ring. The rest — no trace
entry, a frame outside the ring or not recorded, a replay that would cross a
debugger change ([3.9.2](09-2-event-delivery-and-mutation.md)) — are known only
when the verb runs.

**A refused rewind says why.** On every `RefusedRzx` or `RefusedUnavailable`,
`step_back` and `rewind_to_frame` log one `Warn` line to every listener:

```
REWIND REFUSED: Step Back refused: the instruction trace is off - turn on Debug > Trace > Enable Trace and run forward. See the user guide: Debugger > Functions > Backward execution (rewind)
```

The verb is `Step Back` or `Rewind to frame N`, and the reason is read from the
machine after the refusal (`rewind_refusal_reason()` in
`debugger_control.cpp`). The prefix is what the Qt debugger matches to put the
reason in its status bar. `RefusedCorrupt` logs no reason line: the corruption
incident is reported on its own.

### Symbols — CAP-SYM

There is one symbol table, and the backend owns it; the Qt panels, the DSL's `@name`, the GDB
server's `monitor sym` and `--map` all read it, so a symbol loaded by one client shows in every other.

| Verb | Does |
|---|---|
| `load_map(path, format, why)` | loads a symbol file into the table: `MapFormat::Z88dk`, `Simple` (`SYMBOL = $ADDR`), `NextBuild` (`Memory.txt`), `SjasmplusEqu` (`--sym` / `--exp`), or `Z88dkOrSjasmplus` (`--map`: the first line decides, one read, a pipe works). Returns the symbol count, or `RefusedUnavailable` (value 0) with the table and its owner untouched when refused; `why` says why a file was refused; for a file that cannot be opened it stays empty, except `NextBuild`, which says "could not open Memory.txt file" ([3.9.5.3](09-5-source-level-debugging/03-loaders.md)) |
| `clear_symbols()` | forgets them all |
| `lookup(addr)` | the name of `addr` in the memory mapped there now (`source_page(addr)`); a label is paged or unpaged |
| `lookup_name(name)` | the address of a name; a name-only value (a size, a section bound) resolves here and never names an address |
| `symbols()` | the table itself, for `disasm_text::apply_symbols()` and for `SymbolTable::resolve()`, which turns an address field's text into an address (hex first, else a symbol; `@name` is always the symbol) |

How the table is keyed, bound and merged, and what each format puts in it, is
[3.9.5.4](09-5-source-level-debugging/04-formats.md) ("The symbol table the formats fill"); the z88dk
placement rules and C names are [3.9.5.4.3](09-5-source-level-debugging/04-3-z88dk-map.md); the three
other loaders are 3.9.5.4.1, 3.9.5.4.2 and 3.9.5.4.5.

### User labels and comments — CAP-ANN

A second layer beside the toolchain's symbols: the user's labels and comments, keyed by memory and
address. `symbols()`, `lookup()` and `lookup_name()` return the composition of the two layers, the user's first,
so no consumer merges them. The store has no lifetime: loads, resets, state loads and rewinds leave it alone, and
it is not in `.jns`.

| Verb | Does |
|---|---|
| `set_user_label(space, addr, name, why)` | names `addr` in `space` (a rename when the key has a label); `Unsupported` with `why` for the Cpu space, a memory the file cannot name, a bad name, a name in use, or a name the loaded symbols give another address or memory |
| `remove_user_label(space, addr)` | removes the user's label; `RefusedUnavailable` when there is none (the toolchain's is untouched) |
| `set_user_comment(space, addr, text, why)` | sets the comment; empty text removes it; CRLF and CR become LF; `Unsupported` for the Cpu space, a memory the file cannot name, or text that is not UTF-8 |
| `annotations()`, `annotations_revision()` | the store, and a counter that rises with each successful change |
| `load_annotations(path, why)`, `save_annotations(path, why)` | the `.jdp` file: a load replaces the whole store or leaves it as it was (`Unsupported`, `line N: ...`; `RefusedUnavailable` for a file that cannot be read); a save writes `PATH.part` and renames it, and is `RefusedUnavailable` when it cannot write |
| `replace_annotations(a)` | replaces the whole store (what an import builds offline) |
| `toolchain_symbols()` | the loaded layer alone (the Load MAP messages count this) |

The verbs touch no machine state (allowed while running) and each success bumps `state_revision()`. The file,
the composed reader, where it is recomposed and why the attachment cache holds the toolchain layer only are
[3.9.5.4.6](09-5-source-level-debugging/04-6-user-annotations.md).

### Source maps — CAP-SRC

The backend also owns one `SourceMap` (`src/debug/source_map.*`), keyed by the `FetchSource` that
supplies the code, filled by a format adapter and replaced only by a complete, successful load.

| Verb | Does |
|---|---|
| `load_source_map(path, accept_identity_mismatch, verify_at_first_execution, dot_only)` | the hand load: an sjasmplus SLD or a z88dk `-debug` map, told by content. Refused with the store untouched on a parse error, a mismatch (unless accepted), or (with `dot_only`) a map that is not a dot command's. Returns a `SourceMapLoad` (`count`, `labels`, `listings`, `identity`, `identity_note`, `listing_note`, `pending`, `not_dot`, `error`) |
| `clear_source_map()` | forgets the user's map |
| `source_map()` | the store: `lookup()`, `lookup_all()`, `resolve("file:line")`, `file_ranges()`, `embedded_text()`; empty while the user's map is stale |
| `source_map_status()` | None, Attached or Stale, with the file, the reason, and the `pending` and `dot` flags |
| `source_location(addr)`, `source_location()` | the primary position of `addr` (or of the PC) as it is mapped NOW: a pointer into the store, valid until the next load or clear, so copy what you keep |
| `source_page(addr)` | what an instruction fetch at `addr` would be supplied from now (`Emulator::predict_fetch()`); the identity every lookup uses |
| `effective_page(addr)` | the physical 8K page the MMU maps behind a logical address |
| `load_program_sidecars(path)` | attaches `<stem>.Memory.txt`, `<stem>.sld` and `<stem>.map` of a program just loaded; returns a `SidecarLoad` (`symbols`, `sources`, `symbols_unreadable`, `sources_pending`, `problem`) |
| `subscribe_source_line(by, "file:line", like)` | a source breakpoint: a group of `Execute` subscriptions, one per start of the line, each with the `space` it was compiled for (CAP-EVT, above) |
| `run_to_source_line(by, "file:line")` | resume until any start of the line is reached (every start is armed; the first one reached stops the machine) (CAP-CTL, above); over a target the starts are page-qualified breakpoints |
| `source_step(by, kind)` | steps by statement: `Into`, `Over`, `Out`, `Back`, `ReverseContinue`; limits `SOURCE_STEP_LIMIT` and `SOURCE_STEP_FRAME_LIMIT`. Over a target: legs of `CMD_CONTINUE` to the addresses where the statement can end, synchronous (Back and Reverse Continue are `Unsupported`) |
| `executed_source_lines(file)` | the lines of a file any of whose ranges the guest executed (the coverage section, below) |

Where the mechanism lives, in [3.9.5](09-5-source-level-debugging/index.md):

| Subject | Page |
|---|---|
| What `source_page()` predicts, what the machine records (`Mmu::last_m1()`, `TraceEntry::fetch_space()`, `CallFrame`), `EventFilter::space` and the legacy `page` | [3.9.5.1](09-5-source-level-debugging/01-which-memory.md) |
| Ranges, the primary, `lookup_all()`, `resolve()`, aliases, embedded texts, the program identity and `verify_program()` | [3.9.5.2](09-5-source-level-debugging/02-the-source-map.md) |
| The adapter contract, content dispatch, `--source-map`, the sidecar search and precedence, ownership, `SidecarLoad::problem` | [3.9.5.3](09-5-source-level-debugging/03-loaders.md) |
| Each file format and its producer | [3.9.5.4](09-5-source-level-debugging/04-formats.md) |
| `subscribe_source_line()`, `run_to_source_line()`, `source_step()`, Back and Reverse Continue, the call stack's frame rule | [3.9.5.5](09-5-source-level-debugging/05-breakpoints-steps-history.md) |
| The load generation, resets, snapshots, rewind, tapes, dot commands | [3.9.5.6](09-5-source-level-debugging/06-lifetime.md) |
| Which frontend reads what, the Source tab | [3.9.5.7](09-5-source-level-debugging/07-frontends.md) |

### Coverage and the trace

INS-20 coverage is recorded in `step_one_instruction()`, the one body that
`run_frame()`, the debugger's Step and `execute_single_instruction()` share,
and only for a slot that fetched the opcode at PC. An NMI or INT acknowledge
does not run it. Switched off it costs one pointer test per instruction.

**INS-21, memory coverage by execute, read and write** (CAP-INS-21) is
the physical-memory counterpart, with a separate switch: INS-20 holds 16-bit
logical PCs (ZRCP `cpu-code-coverage` returns them, and the logical address a page
ran at cannot be rebuilt from a physical byte), INS-21 holds one byte of flags
(`dbg::COVERAGE_EXEC | COVERAGE_READ | COVERAGE_WRITE`) per byte of every
`MemSpace`, in lazily allocated 8 KB chunks (`dbg::MemCoverage`,
`debug/mem_coverage.h`; a 16 KB store, `Rom`, `AltRom` or `Config`, is two chunks).
`Mmu` writes it from the one arbiter (see [3.2](02-memory.md)): X is the first
opcode byte of an executed instruction (`read_m1()`; a prefix's inner M1 is no
mark), R every other read including the DMA's, W a write that landed, each at the
space and offset the route names and only for guest accesses (inside
`GuestExecutionScope`, not `InspectionScope`: exactly what a watchpoint can see, so
`peek`/`poke`, the trace's captures and loaders mark nothing). The set and its
switch are backend state, published to `DebugState::mem_coverage_sink()` by
`Impl::publish_mem_coverage()` and retired by `~Debugger()` like INS-20's, and
re-published at the one re-application, so a rewind, reset, state load or cold boot
keeps the bits; a rewind's replay sets the same bits again, so nothing is counted
twice. Off clears; `mem_coverage_clear()` empties and recording goes on.
`mem_coverage(space, addr, n, out)` addresses like `peek()` (`Cpu` through the live
data route, any other space by offset in its store);
`mem_coverage_fetch(addr)` is the byte an M1 at `addr` would fetch now
(`source_page(addr)` plus `space_offset()`), which is what the Disassembly paints;
`mem_coverage_spaces()` lists the marked spaces sorted by (kind, index), for an
exporter to walk. `executed_source_lines(file)` is the Source tab's: the lines of a
file any of whose ranges (`SourceMap::file_ranges()`) holds an X byte. The
front-ends add `--coverage` (`EmulatorConfig::coverage`, applied by the three loop
owners through `apply_startup_coverage()`) and the Qt window's **Debug ▸ Coverage**.
There is no DZRP, ZRCP, GDB or DSL verb.

Each trace entry carries the registers (including I, R, IM, IFF1 and IFF2), the
word at SP read with `peek()`, the eight MMU pages and `rom_slots`, a bit per
slot that held ROM, and the identity of the memory its instruction was fetched
from (`fetch_kind`, `fetch_index`). `trace_export()` writes all of them; the ROM
mask is the `ROM=` column after the pages and the identity the `FETCH=<tag>`
column after it (`space_tag()` of `fetch_space()`, never the GUI's address style).
The opcode bytes sit right after the PC, followed by `trace_mnemonic(entry)`: the
instruction decoded with `disasm_one()` from the bytes the entry recorded (`?` when
`opcode_len` is above the four bytes kept). The bug report's trace `disasm` is the
same helper.

### Reverse-engineering exports — CAP-REX

`export_skoolkit(dir, report, why)` and `export_ghidra(dir, report, why)` write the
labels the disassembly shows, and for skoolkit the `mem_coverage()` code/data map, into a
directory, as skoolkit control files and Ghidra symbol files. They are reads (`peek()`, coverage
and the symbol table are side-effect free): no machine state changes, and they are allowed while
the machine runs. `ReReport` carries the counts and notes. The formats, the writers, the directory
rules and the foreign-reader tests are in [3.9.5.4.7](09-5-source-level-debugging/04-7-skoolkit-and-ghidra-exports.md).

### Session — CAP-SES

`attach`, `detach`, `set_listener`, `add_service`, `remove_service`, `pump`,
`stop_policy`, `set_stop_policy`, `set_live_raster`, `live_raster`, `attached`,
`log`, `set_loop_driver`, `on_cold_boot_begin` and `on_cold_boot_done`.
[3.9.3](09-3-sessions-the-pump-and-reconstruct.md) describes them.

## The target seam

A `Debugger` is built over a machine in one of two ways. `Debugger(Emulator&)` is the
local facade every loop owner uses. `Debugger(Target&)` is a facade over a machine
that is not an in-process `Emulator`, for example a remote jnext or a Next speaking
DZRP; it is always *non-local*, and the target must outlive it.

`Target` (`target.h`) carries only the machine primitives such a machine can answer,
and only those the facade calls: the registers and one register write, memory reads
and writes by `MemSpace`, the eight MMU slots and the ROM select, NextREG reads and
writes, port reads and writes, the sprite attribute and pattern stores, the sprite
palette and the sprite clip window, plus `run_state()` and one stepping primitive.
`LocalTarget` (`local_target.h`, internal) implements them over the `Emulator`; it
holds the `Emulator&` and nothing derived from it, because a hard reset rebuilds the
machine in place.

Every public verb of `Debugger` is one of three kinds:

- **Machine verbs** keep their argument checks, the RZX and inside-delivery
  refusals and the `MUTATE` attribution in the facade, in the same order as before,
  and call the target for the action. The old byte of a write is read through the
  target before it. `apply_register()` is the one register table: the facade uses it
  on a copy for the old value and the name, `LocalTarget` for the write.
- **Host-side verbs** (symbols, annotations, exports, source maps, sessions, the
  disassembler) are unchanged and read the machine only through the facade.
- **Local-only verbs** need the local stop machinery (`DebugState`, the event hooks,
  rewind, trace, coverage, captures, the loop driver). On a non-local facade a
  verb that can refuse returns `Unsupported`; a query returns its empty value.

A non-local facade installs no hook anywhere: its `pump()` runs the registered
services, hands the target's reported stops to the event delivery and compacts the
event table. `pause()` and `run()` reach the target, `subscribe()` accepts `Execute` and
`Mem` (any other kind is `Unsupported`), and the source-level steps and run to source line stay
`Unsupported`; the instruction steps and Run to Cursor are served (3.9.4). `state()` is the target's `run_state()` with a pause reason composed from
the armed verb and the reported stop (below), and `source_page()` and `effective_page()`
come from the target's slots, there being no fetch prediction.

### Run control, breakpoints and watchpoints over a target

`Target` carries eight primitives for this: `resume(Temporaries)`, `pause()`, `take_stop()`,
`wait_stop()`, `add_breakpoint()` / `remove_breakpoint()` and `add_watchpoint()` / `remove_watchpoint()`.
`resume()` takes up to two temporary breakpoints (DZRP's two per `CMD_CONTINUE`; `{}` for a plain run), and a
stop at one is reported as `TargetStop::Why::Temporary`. `wait_stop()` blocks, for at most the target's own
response timeout, until a stop is pending: unlike `take_stop()` it is NOT a cheap read, and only a
synchronous verb (a single step) calls it. A stop the target absorbs (a step-off's one-shot) is not a
stop: the wait goes on, its timeout counted from the continue.
`LocalTarget` answers `Unsupported` (or false): the local facade has its own stop machinery
and never calls them. `info()`, `capabilities()`, `why_unavailable()`, `register_validity()`,
`run_state()` and `take_stop()` are cheap reads of state the target already holds, with no I/O:
`pump()` calls `run_state()` once per serviced command.

The subscription table is mirrored into the target by one function, `reconcile_remote()`,
called from `gates_changed()`, which every table change already ends with (subscribe,
unsubscribe, enable and disable, the master and client switches, `once`, a stop's transient
clear, a detach). The target holds one breakpoint or watchpoint per distinct key (address and
page, or range, page and access), however many subscriptions share it, and holds none for a
disabled entry. A full 64 KB `Mem` watch is two target watches under one key, a remote
watch size being 16 bits. `subscribe()` refuses what a target cannot hold before any
target call: an `Execute` range or a space that is not `cpu()` or a RAM `Page{p}` (ROM and DivMMC
RAM have no DZRP name), `Mem` page sets, a page outside 0 to 223, an inverted range
(`RefusedUnavailable`), and an entry the target then refuses is never left in the table. An
`Execute` entry in `Page{p}` is held under page `p` (DZRP's `bank+1`), and a reported breakpoint
stop in a known page carries `Page{page}` as the event's space, so a page-qualified filter
matches it.

`subscribe_source_line()` works on a target the same way: each start becomes a page-qualified
`Execute`, and a group the target refuses whole (every member) is `RefusedUnavailable` with no
entry left behind.

`load_program_sidecars()` and `load_source_map()` run on a non-local facade too, with one more
rule: the program on the target is judged against the sources (see
[3.9.5.6](09-5-source-level-debugging/06-lifetime.md)), never pending, and a target with no
registers (no program loaded, a lost link) gets nothing loaded and nothing read.

A stop the target reports (`TargetStop`: manual, breakpoint, watch read or write, other with
the remote's text) goes through `deliver_to_subscribers()`, the code a local stop uses, so
conditions, handlers, `once`, `Log` and the hit list are the same. The remote has already
stopped, so a hit nothing claims (a false condition, a `Continue` or `Log` verdict) is
resumed at once, one round trip per hit, unless a `pause()` was made since the last resume:
the last verb wins (a step's temporaries are sent again with that resume). `state()` reports the armed `User`, `Step` or (at its target) `RunTo` verb first, then the stop a
subscription made, then a stop that is nobody's verb as `User` with no owner (and the remote's
words), so no client's detach resumes it.

## The remote jnext target

`DzrpTarget` (`src/remote/dzrp/dzrp_target.cpp`) is the `Target` for another jnext, or for the
dezogif_ng stub on a real Next, reached over DZRP. Its owner builds a ready `DzrpClient`, installs the client's wait hook (the local
facade's `pump()`) and registers the target as a service of the remote facade; the target
connects nothing itself.

- **Capabilities** come from the commands the remote advertises: each needs every command
  of its row present (`CMD_ADD_BREAKPOINT` and `CMD_REMOVE_BREAKPOINT` for execute
  breakpoints, and so on), else the capability is absent with "the remote does not serve
  CMD_x". `CommandsWhileRunning` and `MemoryWhileRunning` are a property of the jnext profile.
  The registers' validity is `Core` and `IM`: the wire carries no flags, `HALT`, `MEMPTR`, `Q` or
  `IncDecZ`. The dezogif_ng profile is described under "The dezogif_ng profile" below.
- **The cache** keeps CPU memory and pages in 256-byte lines, NextREGs in lines of 16, and
  the sprites, patterns, palettes and clip window whole. It is dropped at every resume,
  at every `service_once()` while the target runs, and after a NextREG or port access or
  a slot write, which can move memory. The first read after a stop sends the registers and
  the memory around PC and SP in one round trip; a miss fetches every missing line of the
  request in one burst. A memory write is pipelined with the re-read of the lines it touched in
  the same view, so the next read shows what the remote holds (a byte dropped on ROM) and needs no
  fetch; it also drops every cached line of the other view (a Cpu write drops the Page lines and
  every other Cpu line, which another slot mapping the same page would otherwise serve stale; a
  Page write drops the Cpu lines). A NextREG or port access drops the whole cache.
- **Slots**: a RAM slot is `Page{n}` with the NextREG value; a ROM slot is named through the
  CPU view (`MemSpace::cpu()` plus the slot's offset), because the wire says "ROM" without the
  ROM's index. `rom_select()` is `cpu()`, and `Rom{i}` and `DivMmcRam{b}` reads are
  `Unsupported`.
- **Not writable remotely**: `IFF1` and `IFF2` (the one command sets both) and sprite
  attributes and patterns (no command writes them); all `Unsupported` with nothing sent.
- **Stops**: `NTF_PAUSE` is read in `service_once()`; one stop is owed per `CMD_CONTINUE` and
  one per `CMD_PAUSE` sent to a target believed paused (the remote's own client may have resumed it
  behind this one's back, and the pause then stops it), and a notification beyond that, or with
  nothing owed, is dropped with a warning. Each accepted stop drops the cache.
  `CMD_CONTINUE` carries eleven bytes, all zero.
- **Failure**: a timeout, a lost link or a reply of the wrong length (a protocol error) ends the
  session. The target is then lost: its capabilities are empty with "link lost: ...", every
  verb is `Unsupported` (not `RefusedUnavailable`, under which the facade would log a `MUTATE`
  for a short page write), and `connected()` and `lost_reason()` say so.
- **Program upload** (`src/remote/dzrp/nex_upload.{h,cpp}`): `upload_program()` puts a NEX on the
  target and leaves it stopped at the entry point, in the state `--load` leaves a local machine in.
  `plan_nex_upload()` is the pure half: it reads only the `NexLoader` and refuses a V1.3 file
  (experimental, an opt-in the Qt action does not give), PC 0, an entry bank of 112 or more and, for
  the dezogif_ng profile, banks 45-47 (pages 90-95 hold its own pages); it warns of a file handle, a
  V1.3 command-line buffer and, on dezogif_ng, banks of 48 or more (an expanded Next). The sequence
  sends nothing until every check has passed, then writes the pages (`DzrpTarget::write_bank()`,
  `CMD_WRITE_BANK_MEM`), one request each so that a refusal stops the rest; sets the eight slots; writes
  the two bytes of the PC below SP (only at $4000 and above, as a local write below it lands in ROM);
  sets the registers of `NexLoader::entry_state()` (PC last), turns the interrupts off
  (`CMD_INTERRUPT_ON_OFF`) and attaches the program's sidecars. The pages past the unexpanded 768 KB (page 96 on) are read back after the write, because DZRP
  cannot tell the target's RAM size and a write to a page it lacks is refused on the target's side only: a NEX that asks for
  more RAM than the target has fails there, as `--load` refuses it, instead of reporting success with banks missing. A failure after the first page names
  the page and says the target's memory now holds part of the file.
  On a dezogif_ng remote the pages go by `CMD_WRITE_BANK` (a page byte and the 8 KB): its reply is an error byte and a text
  (kept to 80 printable characters), and an empty reply ends the session. Pages 91-94 (`dezogif_reserved_page()`, the stub's
  own, shared with the slot checks) are refused before any frame, and a NEX holding banks 45-47 or entering in one is
  refused by the plan. The stub serves no page read, so there is no read-back: a bank of 48 or more is a warning, as it
  cannot be confirmed. `CMD_INTERRUPT_ON_OFF` sets the bit of the stub's interrupt state its resume uses, and setting
  SP, PC and the slots is what gives the session a program to run. Not replicated, because DZRP has
  no verb or the target keeps its own: NextREG resets and CPU speed, loading screens, palette, bar and
  delays, the border, the file handle, the V1.3 command-line buffer, R and MEMPTR. `upload_unavailable()`
  answers without I/O why an upload cannot start (a lost link, an unserved profile, a running program).

### The dezogif_ng profile

A dezogif_ng stub answers nothing but `CMD_PAUSE` while the program runs, has no watchpoints, and keeps
no breakpoint list: a "breakpoint" is an `RST 0` byte the client patches into the program's memory
(`CMD_SET_BREAKPOINTS`, 13) and takes out again (`CMD_RESTORE_MEM`, 14). Everything the target does for
this profile follows from that.

- **Capabilities**: `Pause`, `ExecuteBreakpoints` (which needs 13 and 14, not 40 and 41),
  `RegisterWrite`, `Memory`, `MmuSlots`, `NextRegs`, `Ports` and `SpritePaletteClip`, plus `Run` once
  the program exists, and `InstructionStep` and `RunToCursor` (a step is a run to temporary breakpoints, below).
  Each missing one has its own reason: no watchpoints; nothing but `CMD_PAUSE`
  while the program runs; the stub is not executing while it runs, so reads show the last stop;
  no page or ROM views; the Next cannot read sprites back. Validity is `Core` once the program exists, never `IM` (the stub
  reports only what `CMD_SET_REGISTER` last wrote), never the flags.
- **No program yet**: `CMD_INIT` leaves none. The target clears that state only when SP and PC and
  every one of slots 1 to 7 have been written since `CMD_INIT` (the slots it rewrote), never by
  looking at register values. Until then `Run` and both step capabilities are absent ("no program loaded:
  upload one") and `resume()` sends nothing.
- **Slots**: `mmu_slots()` and NextREG 0x50 to 0x57 answer from `CMD_GET_REGISTERS` (the wire's NextREG 0x57
  is the stub's own bank, not the program's slot 7). `set_mmu_slot` refuses, sending nothing, any RAM in
  slot 0 (the stub's return path runs there), pages 91 to 94 (the stub's own banks), ROM in slots 2 to 7 and
  pages above 223.
- **While the program runs** nothing reaches the wire but `CMD_PAUSE`. The cache is the last stop's snapshot:
  reads are served from it, an uncached read or any write answers `RefusedRunning`, and the client's
  gate never logs a refusal for a panel refresh.
- **Pause**: sent once per run; an NTF_PAUSE ends the wait. If the stub's PC break is off or broken it never
  answers, so after the response timeout the target logs that the NMI button is needed and sends
  no second pause for that run. See the client half in the DZRP chapter for how the unanswered
  `CMD_PAUSE` is retired.
- **Breakpoints are patches the target owns.** Before `CMD_CONTINUE` every enabled breakpoint goes out in one
  CMD 13 as a long address (the address and `bank + 1`, never a 64K address: the restore must reach the bank
  that was patched even if the program remaps the slot meanwhile); the stub answers each original byte.
  `CMD_CONTINUE` itself always carries zero for the stub's own two temporaries. A `PAGE_ANY` breakpoint takes
  the page mapped at that moment; one on ROM, below 0x2000 or on pages 91 to 94 is refused or left out, and
  at most 16381 are accepted.
- **At every stop** the target reads the registers and slots, then the lines that hold its patches, then sends
  one CMD 14 with the originals in reverse order, so memory read at a stop never shows a breakpoint. The
  stub's CMD 14 writes whatever it is given (the specification says only where the byte is still `RST 0`), so
  the target checks first: a byte the program rewrote over a patch is left as written. The stop is classified
  from the target's own records, never from the stub's reason byte (a stub cannot tell its temporaries from
  a user breakpoint, and a program's own `RST 0` looks like a hit): a patch hit is a `Breakpoint` with
  the patch's bank as its page, a manual break is `Manual`, anything else is `Other` ("RST 0 at ...: not a
  breakpoint of this session"). The stub's reported bank byte is never used (it says 0x5F for slot 7).
- **Stepping is a run to temporaries, and the temporaries are patches too.** `resume(Temporaries)` puts the
  step's one or two addresses into the same CMD 13 as the user breakpoints, never into the stub's own two
  temporary slots (the stub's manual-break path does not clear those, so a Pause during a step would leave
  `RST 0` bytes behind). Every stop takes them out like any other patch, whatever ended it: the target
  hit, a Pause, a disconnect during the step. An address the stub cannot patch (ROM, slot 0, the reserved
  pages) refuses the whole run, sending nothing. Two rules follow DeZog: an `RST $08` at the PC steps to
  PC+2 only (PC+1 is its function byte, and a patch there would corrupt it), and a step whose set holds the
  PC (`DJNZ $`, a block repeat) arms the other address only, so the instruction runs to its end. A step
  of `JR $` has nowhere to go and is refused.
- **Leaving a breakpoint** (a run or a step that starts on an address the target is about to patch): a patch
  at the PC would trap at once, so the first run carries a one-shot patch on where the instruction goes
  (its successors, never the PC) and leaves the PC's own patch out. That stop is absorbed: the breakpoints and
  the run's temporaries go in, and the program continues; `wait_stop()` waits on through it. A listener never sees it, unless the stop
  is one of the run's own temporaries or a user breakpoint (reported as such), or a Pause asked meanwhile (the
  user's stop). When the instruction cannot be stepped off (it only branches to itself, or somewhere the stub
  cannot patch), a plain run goes without the PC's breakpoint and a warning says so, and a step is refused.
- **Editing breakpoints while the program runs**: the stub reads nothing else, so the target pauses the
  program (one `CMD_PAUSE`), changes the one patch (13 for an add; 3, the verify and 14 for a remove),
  and continues. No stop reaches any listener. If a real breakpoint hit raced the pause it is reported as a
  normal stop. If the PC break is dead the edit is only queued, with a warning, and applies at the next
  stop.
- **A lost link leaves the patches in the stub.** `lose()` (and a disconnect that cannot pause the program)
  records every patch that may be in the program, the recorded ones and those of a CMD 13 whose reply never
  came (their original byte is unknown), in a process-wide list keyed by the endpoint, and logs each by address and
  page. The list lives only while jnext runs. The next target to that endpoint answers `leftover_count()` and
  `leftover_text()`; the UI layer asks the user once (`offer_leftover()` in `remote_target_dialog.cpp`, a Yes/No question, No
  by default) and calls exactly one of `restore_leftover()` or `discard_leftover()`. A restore reads each byte through
  the CPU view and writes it back with one CMD 14 only where it still reads `RST 0`; a changed byte, an unknown
  original and a page no slot maps are skipped and logged, and the list is spent either way. Nothing is written
  without the answer, and with no window it only logs the list. The offer is made only when the new target is a stub (`is_stub()`): a jnext at that address gets no question and the list stays; the callback of `offer_leftover()` lets the manager drop the answer if the session was replaced while the box was open.
- **Disconnecting from a stopped program** sends `CMD_CLOSE` only: the last client's detach does not resume it
  (`resumes_on_detach()` is false on this profile), so the program is left where it stopped.
- **Disconnecting while the program runs** pauses it first, takes the patches out and lets the client
  write `CMD_CLOSE`; with the PC break dead nothing is sent and a warning says how many patches stay in the
  program (press the NMI button and reconnect).

**Port I/O is a hazard on this profile.** `port_in` and `port_out` reach the real Next: a write to
0x7FFD, 0xDFFD, 0x1FFD, 0xEFF7, 0x253B, 0xE3, 0x123B or the Multiface ports can remap or disable the stub, and
0x133B to 0x163B belong to its own UART. Nothing on the remote facade calls them today; whoever adds a caller
must filter these.

A target's answers are untrusted, since a remote target feeds them from a network.
The facade clamps every byte count to the request, returns exactly `SPRITE_COUNT`
sprites whatever the target sent, treats a pattern-RAM view that is not exactly
`PATTERN_RAM_BYTES` long or has no data as empty, and carries the identity strings of
`target_info()` as they came. A read that comes back short under `Ok` is reported as
`RefusedUnavailable`; a write or register edit the target refused outright returns the target's
status, with no `MUTATE` line and no revision bump.

## The capability model

`Debugger::capabilities()` says which verbs a facade serves. A local facade has every
`Capability` (36 bits, in two groups: what a remote may serve, then what is local-only). A
non-local facade has the target's set intersected with the sixteen capabilities the facade serves (the whole first group)
over a target (`Run`, `Pause`, `InstructionStep`, `RunToCursor`, `ExecuteBreakpoints`, `Watchpoints`, `CommandsWhileRunning`,
`RegisterWrite`, `Memory`, `MemoryWhileRunning`, `PhysicalMemory`, `MmuSlots`, `NextRegs`, `Ports`,
`SpriteData`, `SpritePaletteClip`); a target that claims more gets no more, and a bit of that group
the target lacks is explained by the target's own reason (for a debuggee-less remote, "no program loaded: upload one").

Every served machine verb checks its capability through one function, after its argument
checks, the RZX refusal and the read-only refusals (so a null buffer or `poke(Rom)` keeps its own
answer), and refuses with `Unsupported` without calling the target when it is missing. A direct-value query without its
capability returns its empty value instead: zeroed registers, default slots, `MemSpace::cpu()`
from `rom_select()`, 0 from `nextreg_peek()`, a default sprite list, an empty pattern-RAM view.
`peek()` and `poke()` need `Memory` for the CPU space and `PhysicalMemory` for pages, ROM images
and DivMMC RAM.

`why_unavailable(c)` is empty when the facade has `c`. For a local-only capability it is the fixed
text of the compatibility table in the design; for one a remote may serve, it is the target's own
reason when the target lacks it, and a fixed "not served" text when the target has it and the
facade does not.

Which register fields the target really reports is a separate mask, `register_validity()`: all
locally; the target's, with unknown bits dropped, otherwise. `registers()` returns zeros without
asking the target when the `Core` field is not valid. A target with no debuggee (a dezogif session
before its client has set SP, PC and the program's slots) shows this as a capability set without
`Run`, `InstructionStep` and `RunToCursor` (reason "no program loaded: upload one") and a validity
mask without `Core`; it adds no capability bit, and its memory, NextREG, port and slot verbs stay
served. `RunState::cycle` and `frame` are meaningful exactly when `MachineTime` is: `state()` returns 0
for both without it, as `registers()` returns zeros under an invalid `Core`.

The Qt debugger turns these answers into greyed controls, placeholders and `?` fields: [3.10.2](10-2-the-qt-debugger.md).

## Behind the facade

`Debugger` holds one `unique_ptr<Impl>` and nothing else, so adding state never
edits a header five frontends compile against. `Impl` is defined in the internal
`src/debug/debugger_impl.h`, which is also where `core/emulator.h` is included. It
holds the `Target&` and an `Emulator*` that is null on a non-local facade; the local
stop machinery is reached through that pointer.
No path through `run_frame()` calls a `Debugger` method: the hook sites read the
internals directly, through the pointers the constructor publishes into
`DebugState`.

| File | Holds |
|---|---|
| `debugger.cpp` | construction and destruction, the `MUTATE` log, symbols, `state()`, the save and rewind-buffer verbs |
| `debugger_control.cpp` | CAP-CTL: pause, run, the steps, the run-to family, rewind, soft reset |
| `debugger_inspect.cpp` | CAP-INS reads and writes, the trace and coverage verbs |
| `debugger_input.cpp` | input injection |
| `debugger_events.cpp` | CAP-EVT, the pre-instruction `Execute` gate and the boundary drain |
| `debugger_session.cpp` | clients, listeners, services, `pump()`, the stop policy |
| `debugger_reconstruct.cpp` | the loop driver, `reset(Hard)`, `load()`, the cold-boot notifications and the reconstruct contract |
| `debugger_capture.cpp` | screenshots, bookmarks, `save_snapshot` |
| `debugger_source.cpp` | CAP-SRC: the source map, program sidecars, `source_step()` |
| `debugger_reinterop.cpp` | CAP-REX: `export_skoolkit()` and `export_ghidra()`; the writers are `skoolkit_ctl.*` and `ghidra_symbols.*` ([3.9.5.4.7](09-5-source-level-debugging/04-7-skoolkit-and-ghidra-exports.md)) |
| `debugger_render.cpp` | `render_layer()` |
| `event_table.*` | `EventTable`: subscriptions, cheap filters, the latch ring, the delivery history |
| `inspect.cpp`, `result.cpp` | the free functions of `inspect.h` (`key_name_to_matrix()`, `rrrgggbb_to_argb()`, `rgb333_to_argb()`) and `result_name()` |

`debugger_backend_test` is the backend's suite. It is headless and Qt-free, so
it runs in both test configurations. Its row families follow the capability
ids: `CTL-*`, `INS-*`, `EVT-*`, `SES-*`, `CAP-*`, `ST-*`, `HOST-*`, `LIFE-*`.
Each control verb has a wiring row (arm it through the facade, run, assert the
machine stopped where the verb promises) and a control row, where the same
program runs straight past.
