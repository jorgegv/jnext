# 3.8 Media and loaders

This is the subsystem that gets code into the machine and gets state, pictures
and sound back out of it. Almost none of it is emulated hardware. A real
Spectrum has a tape port and an SD card; it has no notion of a `.sna` file, and
nothing inside it can write a PNG. These loaders exist because a *developer*
needs a way in and a way out, so they are host-side conveniences that reach
directly into the emulator's RAM, registers and MMU rather than going through
any bus the guest can see.

Everything under this heading except the POK trainers (below) lives in
`src/core/`, is driven from the frontend (a CLI flag at startup, a menu item
later) and drives `Emulator` — never the reverse. Only two things here are hardware the guest could tell apart from the
real article: the real-time tape signal, which arrives on the EAR line exactly
as an analogue tape would, and the SD card's SPI transport, which is a device
the guest's own driver talks to. Both are called out below.

## What jnext can read and write

| Format | In | Out | Where | Notes |
|---|---|---|---|---|
| `.nex` | yes | yes | `nex_loader.*`, `nex_saver.*` | Next-native. V1.0–V1.3 (V1.3 gated, see below) |
| `.sna` | yes | yes | `sna_loader.*`, `sna_saver.*` | Reads and writes both forms; the form follows the machine; refuses a Next, a +3 the format cannot describe, and any machine whose 0x4000-0xFFFF window it cannot name (extended paging) |
| `.szx` | yes | yes | `szx_loader.*`, `szx_saver.*` | Writes only 48K/128K/Pentagon/+3, with the `AY` chunk (selected register + 16 registers) on all but the 48K; refuses Next |
| `.z80` | yes | — | `z80_loader.*` | v1/v2/v3, 48K and 128K |
| `.tap` | yes | yes | `tap_loader.*`, `tap_saver.*`, `tape_block_info.*` | Save is a ROM `SA-BYTES` trap |
| `.tzx` | yes | yes | `tzx_loader.*`, `tape_recorder.*`, `tape_block_info.*` | Read: wraps ZOT (`third_party/zot`). Write: tape-out capture decoded into 0x10/0x11/0x13/0x20 |
| `.wav` | yes | yes | `wav_loader.*`, `tape_recorder.*` | Read: real-time only, no fast path. Write: the tape-out signal, 8-bit mono 44100 Hz |
| `.rzx` | yes | yes | `rzx_player.*`, `rzx_recorder.*` | Input recording, not state |
| `.zip` | yes | — | `core/program_archive.*`, `save/zip_interchange.*` | Not a format: a container resolved to one program file (a NEX with data files: its directory) at the two entry points (see ZIP archives) |
| raw binary | yes | — | `Emulator::inject_binary` | `--inject` + `--inject-org`/`--inject-pc` |
| `.pok` | yes | — | `platform/pok_trainers.*`, `gui/pok_dialog.*` | Not a loader: a list of trainers applied to the machine that is already running, through the debugger backend; Qt window only (see POK trainers) |

Format selection is by **file extension**: for `--load` in `src/main.cpp`
(the `ext` chain, `src/main.cpp:3811-3905`), and again in the GUI's file dialogs and in the headless
snapshot writer. There is no content sniffing of programs, and an extension jnext does not
recognise is a hard error naming the supported set rather than a guess at what
the file might be. The one exception is an archive (below), which is recognised
by `.zip` or by its `PK` magic and resolved to a program file first.

The snapshot and program loaders all follow the same two-phase shape.
`load(path)` parses and validates into member state; `apply(emu)` writes that
state into the machine. Splitting the two means a malformed file fails before
the machine has been touched, leaving the running session intact. Several
loaders additionally define their parse and decompression logic **inline in the
header** — `z80_loader.h`, `tap_loader.h`, `nex_loader.h`, `tap_saver.h` — for
one specific reason: it lets test tiers that cannot link `jnext_core` exercise
the real parser rather than a copy of it. See
[chapter 4](../04-testing/index.md).

A loader that puts the CPU straight into an interrupt mode (`.sna`, `.z80`,
`.szx`, and a NEX entering at IM 1) executes no `IM` instruction, and the latch
behind NR `0xC0` bits 2:1 is fed only by the ones the CPU decodes
(`im2_control.vhd:218-229`). So `Emulator::load_sna()`/`load_z80()`/`load_szx()`
and `NexLoader::apply()` seed it with `Im2Controller::set_im_mode()` from the
restored CPU.

## Which machine a snapshot loads as

A `.sna`, `.szx` or `.z80` loads on the machine it was **saved** on,
as a `.jns` always has. There is ONE table that maps a snapshot to a machine,
`snapshot_machine()` (declared in `src/core/snapshot_machine.h`, defined in `src/core/snapshot_machine.cpp`): a `.sna` by
size (49179 = 48K, longer = the 128K form, which libspectrum calls a Pentagon
but jnext's own saver writes from the 128K and +3), an `.szx` by machine ID, a
`.z80` by version and hardware mode. Each entry cites libspectrum 1.5.0 in the
source. It also returns the **refusals**: a machine jnext does not emulate
(Timex, Scorpion, SE, Didaktik, Pentagon 512/1024), an unknown `.z80` header
length (not 23, 54 or 55) or hardware mode, and a snapshot taken with the TR-DOS,
Interface 1, MGT or Multiface ROM paged in, each with a distinct reason naming
the machine. `rzx::recorded_machine()` (for an RZX's embedded snapshot),
`emulator_boot_machine()` and the three loaders all read this table;
`rzx::snapshot_machine()` is only a thin view of it.

The switch has two layers, and both are needed:

1. **Frontend cold boot** (File > Load, `--load`, Quick Load).
   `emulator_boot_machine()` returns the snapshot's machine, the cold boot builds
   it, and `ColdBootHooks::keep_machine` records it, so a later reset boots that
   machine. `emulator_startup_machine()` lets a snapshot beat an explicit
   `--machine` (`main.cpp` warns). Qt's `handle_load_path()` asks
   `snapshot_file_loadable()` before the cold boot, so a refused file costs no
   session.
2. **Core, in place** (every route, including debugger loads, which never
   reconstruct). `Emulator::load_sna/szx/z80` parse the file, ask the table
   (`switch_to_snapshot_machine_()`; a refusal returns false BEFORE the machine is
   touched), then `switch_machine_for_load_()` ends a running RZX recording (its
   file would name the wrong machine) and sets `config_.type`, and the usual
   in-place `init(config_)` builds it. `load_jns` uses the same helper. The
   frontends follow through `emulator_apply_load_keeping()`, whose `keep` callback
   stores the running machine as the frontend's own. `load_snapshot_from_memory()`
   (an RZX's embedded snapshot) does NOT switch: RZX has its own policy (the
   frontend boots the recorded machine and an explicit `--machine` wins).

What the loaders restore on the switched-to machine: the `.z80` +3 port `0x1FFD`
(byte 86; written BEFORE `0x7FFD`, because the `0x7FFD` lock bit closes `0x1FFD`,
`zxnext.vhd:3718`, and the `.szx` does the same), the AY registers of the 128K,
+3 and Pentagon (`.z80` bytes 38-54, the `.szx` `AY` chunk, through the AY
ports, `Emulator::restore_ay_registers()`), and NTSC 48K (`.szx` ID 15) as the 48K with NR `0x05` bit 2 (60 Hz).
The `.szx` `SCLD` chunk (Timex port `0xFF`) is deliberately ignored: libspectrum writes it only for Timex/SE machines (`szx.c:2782-2785`) and the machine table refuses all of those, so it never arrives on a machine jnext loads. The tests are
`snapshot_machine_test` (SNM-01..33, SNM-29 withdrawn), the QS-25..27/SNM-40..41 rows of
`emulator_boot_test`, PA-24 and the `snapshot-machine-func` regression row.

## Tapes: two completely different mechanisms

Loading from tape is the one place where the emulator offers you a choice
between fidelity and speed, so it is worth being clear about what the choice
actually is. On real hardware a game takes minutes to load, the border stripes
as it goes, and the loader chatters through the speaker. jnext can reproduce
all of that, or it can skip it entirely and have the program in memory almost
instantly. Those are two independent code paths that share nothing.

**Fast load is a ROM trap.** The trap sits at `LD-BREAK`, `0x056B`, the `RET NZ`
of the 48K ROM's `LD-BYTES` routine, not at the routine's entry `0x0556`: every
entry converges there, including the `0x0562` one a custom block loader uses after
doing the routine's prologue itself (FUSE traps the same spot). It fires only
with ROM paged into slot 0, the Z flag set (the ROM's `RET NZ` is then not about
to return) and a **ROM identity check** on the bytes at `0x056B` and `0x05DF`
(`tape_trap::ld_bytes_rom_present`, like the save trap's). It then hands the next
block to memory without generating any tape signal. `.tap` and `.tzx` both
support this; `.wav` cannot, because a WAV is just audio samples with no block
structure to extract.

Both loaders call one helper, `tape_trap::rom_ld_bytes` (`src/core/tape_trap.*`),
which does what the ROM does from `LD-START` to its return: the flag comes from
A' and LOAD/VERIFY from the carry of F' (the entry's `EX AF,AF'` has run); a flag
mismatch consumes the block and returns carry clear; LOAD stores bytes, VERIFY
compares them; the carry reports the parity of flag, bytes and the byte after the
last one (the checksum), and a DE longer than the block times out as the ROM does.
The CPU is left at the routine's own `RET` (`0x05E2`), so the ROM pops whatever the
caller pushed: `SA/LD-RET` for a `0x0556` entry (border restored, `EI`), the
caller's return address for a `0x0562` one. The registers it leaves are those of
the ROM run against jnext's own real-time player, except the ROM's edge-tracking
byte C, whose value after the sync depends on the pilot phase the ROM caught and
which the trap pins to `0x21`. A custom or turbo loader that never enters the ROM
routine is never intercepted, and real time is then the only way it will load.
The real-time players cover the pure-EAR turbo loaders too: a TZX Direct
Recording block (0x15) plays as a TZX block, and WAV playback interpolates the
edge position inside a sample, which is what DeciLoad's 12k8 loader needs.

TZX playback keeps the last edge of every block visible to the loader (a ROM
loader times its last bit against it). A pause of 1 ms is all at the level the
last edge left (TZX 1.20: at least 1 ms of the opposite level, and only then the
pulse goes low); a longer one holds that level for 1 ms and spends the rest low.
Before a stop block, a 0x2A that stops, or the end of the tape, a high level is
held for 1 ms as one pure-tone pulse (`tzx_stop_tail` in `third_party/zot/tzx.c`),
and the stop is parsed again when it ends, so the stop never hides the edge. After a pause
there is no such tail: a pause ends low, and the high level the player's own toggle leaves
there is not an edge on the tape.

(`fastload_active()` also covers the fast-boot window of a plain Next start;
see [A frame, end to end](../02-architecture/03-a-frame-end-to-end.md).)

**A fast load also runs the machine uncapped**, so the BASIC between the blocks
does not cost real time: `Emulator::fastload_active()` drops the frame pacing (the
Qt frontend runs up to 200 frames per tick, the SDL one skips its delay) and the
audio. Like FUSE's `timer_fastloading_active()`, it holds only while something is
loading, never because a tape is merely attached: while the phantom
typist waits, for at most `PhantomTypist::FASTLOAD_WAIT_FRAMES` (1000) frames, or,
for a fast tape with blocks left, while the keyboard auto-type is typing its
`LOAD ""` or within `FASTLOAD_TAPE_IDLE_FRAMES` (50) frames of the last block the
trap served. Before that bound, a tape nobody read (opened at a NextZXOS screen,
or a second program on it) kept the sprint for the whole session: the window
answered once a burst, and one key tap lasted a burst, long enough for the ROM to
auto-repeat it dozens of times. Both bounds are measured (`tap_loader_test`
TAPF-09..12): the ROM's own work between trapped blocks is 0-1 frames, and a
loader `PAUSE` past the window runs only its tail at 1x, the next block still
trapped at once; the typist's first fire at power-on is frame 63-92 on the
48K/128K/+3, 92 on a Next started with `--load`, and 311 on a cold Next, which
runs the FPGA bootloader and tbblue firmware first (`init()` overlays
`nextboot.rom` only when no `load_file` is set). A reset, Tape > Eject, a newly attached tape (`.tap`, `.tzx`
or `.wav`) and any state restore (a rewind, a debugger state load, a `.jns`)
each close the window.

**Automatic play/stop** is a host deck feature with no hardware
counterpart (no Spectrum has tape motor control). The signal is
`TapePollDetector` (`src/core/tape_poll_detector.h`): every CPU `IN` of the ULA
port while `cpu_.executing()` (the debugger's port reads are not counted),
stamped with `tape_sample_tstates()`. 32 reads in a row, each at most 1000
T-states after the previous, with the last no more than 1000 T-states old, is
"polling". 1000 T-states is over the shortest standard pulse (855), and 32 is
over the ROM's keyboard scan (bursts of 8 reads 59 T apart, then about 69000
T-states of nothing). There is no PC range (it would serve only ROM loaders
and differ by ROM) and no register rule: FUSE's "B changes by one" start rule
cannot see DeciLoad, which polls one address with B constant, and FUSE's own
detect-loader fails the `xevious-deciload` tape.

- **Real time.** The deck starts at attach as ever. It holds only at a gap
  boundary, the instant a block and its non-zero pause have finished, and only
  when nobody polls. It never stops mid-block and never at a zero-pause join. It
  resumes at the first counted read once polling: the next block from its first
  pulse. A hold at a stop block restarts the poll run (`Emulator::tzx_deck_update_`),
  so only reads made after the stop resume it, never those of the load that reached
  it (FUSE zeroes its loader detection on every stop the same way); a key-release
  wait that follows does poll, and resumes the deck. TAP: `TapLoader::set_gap_hold` / `resume`. TZX: ZOT's `hold_request`,
  `held`, `tzx_resume()`; a stop block (0x20 pause 0, 0x2A) holds instead of
  ending the tape, and 0x2A stops only on a 48K machine. WAV has no gaps.
- **Fast mode.** Nothing happens: a polling program never starts a tape that
  is not playing, because in fast mode the `0x056B` trap serves the loads and a
  "press any key" wait (a tight `IN` loop, indistinguishable at the port from a
  pure-EAR loader such as DeciLoad) would play blocks away that a later ROM load
  needs. A custom loader in fast mode behaves as it always did.
- **State.** The detector and the hold are host-deck state, not serialised, and
  reset on every state load (tape position is excluded from rewind by design;
  a `.jns` does carry it, see below). Off (`tape_auto_play`, `--no-tape-auto-play`) is the
  deck as it was: no hold, stop blocks stop for good. The one exception is
  independent of the setting: a 0x2A block now stops only on a 48K machine (the
  TZX specification).

**Play/Stop (manual).** Tape > Play/Stop (`Emulator::tape_stop()` / `tape_play()` /
`tape_toggle_play()`, Alt+Y in both frontends) is a MASK over the deck, FUSE's
model (`tape_stop()` keeps the block position and the time left to the next
edge, `tape_play()` puts it back): each loader holds `stopped_`, and while it is
set `is_playing()` and `is_held()` both read false, so the port read, the tick,
the tape-out echo, auto play and the fast trap (`!stopped()` in the trap gate)
all see a deck at rest, with no change at their call sites. Underneath, the
deck is exactly as Stop found it. **A stopped loader never begins playing**:
`start_realtime_playback()`, `TzxLoader::start_playback()` /
`resume()` / `select_block(.., play)` /
`start_playback_from_fast_position()` and `WavLoader::start_playback()` do
their positioning and leave the deck at rest, so Browse / Go to Block, Rewind, a
Fast Load toggle, an RZX recording starting and a `.jns` restore all keep a
stopped deck stopped at its new place, and Play starts it from there. The
accessors `is_playing()` / `is_held()` are therefore the MASKED view; code that
asks what the deck is doing underneath reads the raw members, and the one
internal use of the masked accessor that had to become raw is `TzxLoader::handover_to_fast_at_gap()`
(a stopped mid-block deck is still playing underneath: masked, it would turn fast
at once with the cursor past the block in progress). The TZX deck freezes the
distance to its next edge (`stop(now)` records it, never calling `tzx_stop()`,
which zeroes the level; `play(now)` re-adds it) and the WAV deck the position in
the recording; `deck_state()` reports those frozen distances. Play on a deck at
rest or held starts the next block from its first pulse (manual Play overrides an
auto-play hold). `Emulator::tape_deck_state()` names what the status bar shows.
`Emulator::set_tape_fast_load()` is what Tape > Fast Load and the preferences
call with a tape in: to fast it hands over at the next gap, to real time it
starts from the fast cursor (held under auto play), and under an RZX recording
it stays real time. Tests: `TAPS-*`, `WAVS-*`, `TPS-*` in `tap_loader_test`,
`TZXS-*`, `TPS-*` in `tzx_loader_test`, `TPLAY-*` in `load_error_test`.

**Deck position.** Each loader can say where it is and be put back
there, for a `.jns`: `deck_state()` returns a plain struct (TAP: block, phase,
pulse and byte counters; TZX: the fast-load cursor and the whole ZOT player,
file pointers as byte offsets and the next edge as a distance from "now"; WAV:
playing and the start as a distance from "now"), and `restore_deck()` checks
every value against the loaded bytes before it writes any (the checks are the
read sites of `tzx.c`), returning false with a reason otherwise. `sha256()` is
the digest of the bytes `load()` read. `handover_to_fast_at_gap()` and
`start_realtime_from_fast()` convert a restored deck to the session's mode
without cutting a block. See [save state and rewind](../02-architecture/05-save-state-and-rewind.md).

**Block positions.** The same two loaders can list their blocks and be put at
one, which is what Tape > Browse Tape... and Rewind use. `block_info(i)`
describes block `i` as a `TapeBlockInfo` (kind and detail, built by
`tape_block_info.*`: `tape_text()` is the one sanitiser of tape bytes into
display text, ASCII plus the three Spectrum glyphs, and `data_block_detail()`
reads a ROM header's type and name); `current_block()` is the block the deck
plays or serves next, and `select_block()` puts it there. A TAP's blocks are its
parsed blocks; a TZX's are the offsets `validate()` records, numbered as
libspectrum numbers them (a `$5A` glue block is not one) and capped at
`TzxLoader::kMaxBlocks` (1 Mi, the TAP ceiling; a longer tape loads and plays, only the index
stops). `TzxLoader::current_block()` reads the fast cursor, or, in real time,
the player's offset, which ZOT has already moved past the block it plays.
`select_block()` stops the deck at the block, drops a pending loop, and then
either plays the block's first pulse (`play`) or, in real time, holds the deck
there for auto play to resume. `Emulator::tape_select_block()` chooses between
the two from auto play (on: hold; off, and in real time: play) and does not reset
the tape poll run, so a load already listening resumes the deck at once;
`Emulator::tape_rewind()` is `tape_select_block(0)` (a WAV starts again). The Qt
side is `gui/tape_browser_dialog.*`, a view over that API with a lazy table model
(`tape_block_count()` rows, each described when drawn) that follows the tape
through an identity key (kind, `sha256()`, `path()`), so a row of one tape never
seeks another. Tests: `TZXB-*` in `tzx_loader_test`, `TAPB-*` in
`tap_loader_test`, `TBRW-*` in `tape_browser_dialog_test`.

Saving works the same way in reverse. `--tape-save` (or Tape ▸ Start Saving,
both through `Emulator::start_tape_save()`) arms one of two savers by the
file's extension, and in both the ROM's `SA-BYTES` at `0x04C2` is trapped. That
trap is gated on a **ROM identity check** as well as on the PC, because other
ROMs legitimately execute code at `0x04C2` — a plain PC gate fired ten times
during an ordinary NextZXOS boot.

- **`.tap`** (any name not `.tzx`/`.wav`): `TapSaver` appends the trapped block.
  Nothing else is captured; a TAP cannot hold an arbitrary signal.
- **`.tzx` / `.wav`**: `TapeRecorder` (`src/core/tape_recorder.*`) records the
  **tape-out signal** as timed edges, and the trap hands it trapped blocks as
  events in the same time-ordered stream. Tape-out is the MIC jack, `o_AUDIO_MIC
  <= beep_mic_final` (`zxnext.vhd:1638`), with `beep_mic_final = i_AUDIO_EAR xor
  (port_fe_mic and nr_08_keyboard_issue2) xor port_fe_mic` (`zxnext.vhd:6503`);
  `Emulator::tape_out_level()` computes it from the same `i_AUDIO_EAR` model the
  port 0xFE read uses, so with no tape playing it is port 0xFE bit 3, and a tape
  playing in real time is echoed. It is sampled at each port 0xFE write (a CPU
  OUT at its bus request edge, a DMA transfer at its place in the burst), while
  a tape plays at the end of every instruction, and once at the end of every
  frame, against `Clock::get()`: emulated 28 MHz master cycles, so CPU speed
  (NR 0x07) changes the pulse lengths exactly as on the board, and a trapped
  block cannot be double-written, because the trap skips the routine whose
  pulses would otherwise reach the line. The TZX writer cuts the stream into
  segments at gaps over 65535 T-states and decodes each: pilot (≥256 equal
  pulses) + sync + two-class bit pairs becomes 0x10 at the ROM's timings and
  0x11 otherwise; everything else becomes exact 0x13 pulses and a 0x20 pause.
  The WAV writer needs no decoding; it synthesises the ROM's pulse train for a
  trapped block. Nothing is recorded while a rewind replays frames. Unarmed, all
  of this costs one flag test per port 0xFE write and nothing per instruction:
  a TZX / WAV save arms the TAP saver's flag too, so the trap test is unchanged.
  The file survives a kill: trapped blocks are written at once and segments once
  they go quiet, the last pause WORD patched in place later, the WAV header
  refreshed, and the file flushed every frame.
  `doc/design/TAPE-SAVE-PLAN.md` has the rules and their reasons.

**Real-time playback** (`--tape-realtime`) is the honest one. The loader drives
the EAR bit per T-state and the ROM's own loading routine decodes it, so the
border stripes and the timing are produced by the same code that produces them
on hardware. All three tape formats support it. An `IN` from port 0xFE sees the
tape level of the T-state its `port_fe_dat_0` reload falls in — in the I/O
cycle's third clock, 2.5 T-states in after its contention stretches
(`zxnext.vhd:3455-3464`), so T-state 9 of an uncontended `IN A,(n)` — not the
level at the instruction's start. The EAR signal is also routed
into the audio mixer, which is why you hear the loader as well as see it.

Getting BASIC to *start* loading is a third mechanism again. The phantom typist
in `src/input/phantom_typist.h` types `LOAD ""` for you once it can prove the
ROM's input loop is running — see [3.7 Input](07-input.md) for how it decides
that. It is armed by `load_tap()` only; `.tzx` and `.wav` still fall back to a
fixed 100-frame delay.

`TapLoader::parse_blocks()` refuses a `.tap` whose blocks do not tile the
file exactly — a block whose declared length runs past the end, or one stray
byte where a length field should start — the two cases FUSE's libspectrum TAP
reader rejects. A bad checksum or flag byte inside a complete block is not a
container error: the tape loads, and the ROM reports "R Tape loading error"
when it reads that block. Those anomalies are warnings, and `parse_blocks()` reports
only the first `kMaxWarnings` (20) plus one count of the rest: a 256 MiB tape of
zeros is 134 million zero-length blocks (TAPC-13). A tape is also refused above
`kMaxBlocks` (1 Mi) blocks: a `TapBlock` costs 40 bytes before its payload, so a
file of 4-byte blocks took ~12x its size in memory (TAPC-15).
`TzxLoader::validate()` does the same for a `.tzx`
against libspectrum's TZX reader: the `ZXTape!` signature, then every block
walked with that reader's length rules, so a block that runs past the end or a
header with no block after it refuses the whole tape. ZOT's own `tzx_load()`
checks none of this — it took any file of two bytes or more, and one without
the signature as TAP data — so the check runs first and ZOT only ever sees a
validated TZX.

Where jnext deliberately accepts more than libspectrum is the block IDs that
library does not implement and refuses outright. The TZX specification gives
each of `$16`, `$17`, `$18`, `$26`, `$27`, `$34` and `$40` a length formula, and
every later ID one through its General Extension Rule (a DWORD length after
the ID), so such a block is valid when its length fields fit the file.
`spec_skip_body()` holds those formulas; the validator, the fast-load scanner
and ZOT (a local patch in `third_party/zot/tzx.c`) all skip these blocks by
them, and `$19`, which ZOT cannot play either, the same way — the blocks after
still load. `load()` warns about each skipped block that carried content.

### "The last block has loaded", for the debugger's startup stop

`--debugger FILE` on a tape stops at the program the tape starts, so the deck has to say when
its last block has been delivered. `Emulator::tape_delivered()` is that one predicate over the
three decks, and it means the DATA of the last block, never the deck coming to rest: a real-time
block ends with a pause of up to a second, and a loader jumps within milliseconds of the last
byte. For a TAP it is `TapLoader::at_end()` in both modes (the trap serves a block and advances,
and the player calls `next_block()` when the last bit completes, before its pause). For a TZX
it is `TzxLoader::data_delivered()`: fast, no standard or turbo data block ahead of the fast
cursor (`at_end()` is false while a trailing text block remains); real time, the ZOT player has
parsed the last such block and is past its pilot, sync and data. For a WAV it is
`WavLoader::past_end()`, the clock past the last signal edge (a WAV ends in silence).
`holds_code_block()` (TAP and TZX, decided at load; a WAV always) says whether the tape can carry
code at all: any data block that is not a Program or array header's data and not a SCREEN$ (type 3,
start 16384, length 6912), or any non-standard TZX data block.

`StartupStop::arm_tape()` uses both. A tape that cannot carry code stops at the first instruction
after delivery. Otherwise the stop is the first instruction fetched from memory the tape loaded:
a transient `Execute` subscription at LD-BREAK (0x056B), where every LD-BYTES entry converges in
both modes (condition: LOAD, Z set, the 48K ROM present), whose handler adds one transient `Execute`
subscription per 8 K slot that `[IX, IX+DE)` covers, tied to the memory that supplies the slot then and
conditioned on delivery. Each loaded range is watched once: the capture fires on every pass of the
ROM's edge-wait loop (about every 4 ms, with IX and DE unchanged), and a watch per pass made a
real-time load several times slower. The ranges are kept so they are watched again after another
client's stop removes them. A WAV always takes this rule (it has no blocks to classify), and its end is the
last signal edge, so noise in a recording's trailing silence delays the stop. A trailing 0x14 or 0x15
TZX block counts as data in real time (`last_data_end_` includes it) but never in fast mode, which
does not serve it. The ROM's own RAM routines on a 128K or +3 (paging stubs at 0x5B00) are never
tape-loaded, so they never match. The limits are documented in the user guide: a BASIC program that
runs code from a REM stops at its last block, and a tape that loads code that never runs is not stopped.

### Reload on change

`startup.reload_on_change` (Qt window only, off by default) makes `MainWindow` poll the newest File >
Recent Files entry and run File > Reload Last File when its file changes: the same cold boot and load
as the menu item, so the Recent Files bookkeeping, the debugger's maps and its breakpoints behave as
for Alt+L. A 500 ms `QTimer` calls `MainWindow::reload_on_change_tick()`, started by
`apply_startup_config()` only while the setting is on (a session that does not use it polls nothing).
It is polling and not `QFileSystemWatcher` on purpose: a watcher loses the path when a build tool
replaces the file by rename and must be re-armed, misses changes on some network file systems, and
fires once per write chunk, which needs the same debounce anyway.

The decision is the Qt-free `recent_files::poll()` (state: a `Watch`, with the `Stamp` of the
last load and of the previous poll; a `Stamp` is existence, size and modification time, and any
difference is a change). A newly watched path is never reloaded on sight; a file that is missing (or
not a regular file: a directory, a FIFO, a dangling link, which `QFileInfo::isFile()` reports as
absent; an empty file, a build between truncate and write, counts as absent too) never is, and is never dropped from the list; a changed file reloads only once its stamp is the
same as at the previous poll, so a build still writing it is waited for. The baseline moves when the
reload is triggered, so one change reloads once. The stamp is taken with `QFileInfo`, not
`std::filesystem` on a narrow string, so a non-ASCII path works on Windows. Same size and same
modification time after a rebuild (coarse FAT or network time stamps) is not seen.

Three guards keep the watch from firing on jnext's own doing. No poll runs while a modal dialog is
open (Alt+L cannot fire behind one either); the change is seen once it closes. A write jnext makes to
the watched file is rebaselined: a tape being saved into it or an RZX recording into it
(`reload_own_write_active()`, and the first tick after it ends, for the final write), and File > Save
Snapshot, Tape > Stop Saving and the end of an RZX recording through `reload_note_own_write()`.

## NEX

`.nex` is the Next's native program container, and the most involved loader
here: four header versions, optional Layer 2 / LoRes / tilemode loading
screens, palettes, a Copper block, bank ordering and a CRC-32C.

Its **oracle is Ped7g's `nexload2.asm`**, not the distribution's own
`nexload.asm`. The distro loader refuses V1.3 outright, which makes nexload2
the only executable specification for that version. `nex_loader.cpp` cites it
line by line, and where the two loaders genuinely disagree — the palette-block
rule, the V1.3 delay model, the loading bar — the difference is documented as a
deliberate divergence rather than silently reconciled.

V1.3 is an **experimental format and not officially supported**: the
user-facing entry points enforce V1.2 conformance. `Emulator::load_nex()`
refuses a header version above V1.2 unless
`EmulatorConfig::allow_experimental_nex_v13` is set — the CLI sets it with
`--experimental-nex-v1.3` (and refuses up front, exit 1, without it), the GUI
sets it per load after its warning dialog's Proceed. `NexLoader` itself stays
fully V1.3-capable — the gate lives at the entry seam, not in the loader — so
the V1.3 test corpus drives `NexLoader::load()`/`apply()` directly. The pure
policy predicate is `nex_version_needs_v13_optin()`; the pre-load version
query the entry points share is `NexLoader::probe_version()`.

`NexSaver` writes V1.2, and its class comment enumerates what the format simply
cannot carry: no register file beyond PC and SP, no NextREG state, no MMU slots
0–5. Read that list before treating a NEX round trip as a snapshot, because it
is not one.

A directly loaded NEX can also keep its own file handle open and stream from
itself. `extended_nex_host.*` presents the host file to the guest as a
synthetic block-addressed SD extent, so NextZXOS's file APIs work against it.

A V1.3 header also carries the expansion-bus and CLI-buffer fields, and the file
offset of the first bank, which lets the loader skip block types it does not
know; a loading-screen kind it cannot size is refused rather than loading every
bank from the wrong offset.

Whatever follows the header-described banks is never read into host memory:
`NexLoader::load()` reads only up to `payload_offset()`. What happens to those
trailing bytes depends on the header's `file_handle`. Any non-zero value
(`keeps_file_open()`) keeps the file open; the value only picks where the
handle goes: 1 to `$3FFF` in `BC` (`B`=0, `C`=handle), `$4000` and above
written to that address (`delivers_handle_in_bc()`; `nexload2.asm:397-407`,
`nexload.asm:560-570` and `nexload.asm:606-609`). `Emulator::load_nex()` then opens the
host file behind the handle — the extended-NEX host bridge in the stand-in
below — at `payload_offset()`, just after the last bank, where both loaders
hand their own handle over, and the program streams them. With 0, both loaders read the declared
banks and close the file, with no size check at all (`nexload2.asm:390-395`,
`nexload.asm:547-551`), so the bytes are dead. jnext matches that: the program
loads and runs, and more than 16 KB of dead bytes logs a warning (found on
Spectron2084). That warning replaces an earlier refusal,
which turned such a file away. No host bridge is opened for such a file,
so the stand-in cannot reach the bytes either: its `F_OPEN` then knows only
the in-memory file.

When no handle goes in `BC` (`file_handle` 0, or `$4000` and above), the two
loaders disagree on what `BC` holds at entry, and `load_nex()` follows the one
that really runs the file: `$00FF` ("no handle") for V1.3 (`nexload2.asm:407`),
`$0000` for V1.0–V1.2 (`nexload.asm:582-585`).

The entry state is `NexLoader::entry_state()`'s, the one source: the registers, the
no-handle `BC` above, and the eight MMU slot pages (`FF FF 0A 0B 04 05` and the entry bank's
two pages). `apply()` and `load_nex()` read it, and so does the program upload to a remote
target (see the remote jnext target in the backend API chapter), so the three cannot disagree.
The comment in `NexLoader::apply()` tabulates it. Both loaders jump through the NextZXOS DivMMC ROM's `RST $20`,
which leaves `AF=$0044`, `HL` = PC, and the entry PC in the word just below
`SP` (its `push hl : ret`; `load_nex()` writes it). `DE` and `IX` are what each loader's
own last instructions leave: for V1.0–V1.2, `DE=$6Fxx` from the bank loop and
`IX` = the address of the last block read; for V1.3, `DE` = the CLI buffer
address plus its size (not the address, whatever the format's notes say) and
`IX` = 0, 1 or `$C000`. `IY`, `I`, `IM` and the alternate set belong to
NextZXOS, which neither loader touches; jnext uses the values measured under
the distro image's NextZXOS (`IY=$5C3A`, `I=$09`, IM 1), found identical for
every launch path tried. Interrupts are off. NR `0xC0`'s interrupt-mode field
is seeded to match, since no `IM` instruction runs.

The NextREGs follow each loader the same way: NR `0x06` and `0x08` are
read-modify-writes with each loader's own masks (so the internal-speaker and
stereo bits a user set survive where that loader keeps them); the V1.0–V1.2
loader sets 14 MHz before anything else, so a file with DONTRESETNEXTREGS set
starts at 14 MHz, not at the speed it found; and both loaders act on the
expansion-bus byte at header offset 142 whatever the file's version. What
NextZXOS itself leaves in registers no loader writes (its config, its NMI
setup) jnext does not reproduce; the list is in `apply()`.

Neither loader clears all of bank 5, and `apply()` writes no more than they do.
The V1.0–V1.2 loader sets the border to 0 and the attributes (`$5800`–`$5AFF`)
to 0 on every load, DONTRESETNEXTREGS or not (`nexload.asm:319-320`, above that
gate); pixels and `$5B00`–`$7FFF` are left alone. The V1.3 loader, unless the
file says PRESERVENEXTREG, sets the border to the header colour, clears the
pixels and fills the attributes with the colour times 8
(`nexload2.asm:1114-1126`); a preserving file gets no clear at all. After that
the header border is written only when a loading-screen block is loaded
(`nexload.asm:424-425`, `nexload2.asm:634-635`), so a file with no screen runs
with a black border (V1.0–V1.2) or the border it found (V1.3, preserving).
`NEXB5-*` pin each case against a bank 5 seeded with a sentinel, which is the
warm-start situation.

## The warm start: applying a NEX to a machine the firmware made

The warm start replaces the synthetic
machine at the top of `Emulator::load_nex()` with a recording of a real boot.
It is Next-only and `.nex`-only, and it is **not an option**: there is no
enable flag, because a default of "start the program on a machine hardware
cannot produce" is the wrong default. It shipped in v1.0.6 as opt-in
`--warm-start` while the reference movement it causes was still unmeasured;
that flag was removed once the movement had been measured and accepted (two
rows, both animation phase). `--warm-start-regenerate` survives as the debug /
refresh lever.

Everything that can go wrong falls back to exactly the machine `--load` has
always assembled, and says so on `error` first — the only decline that is
quiet is the non-Next one, which is not a decline at all (a 48K has no
firmware to record, so nothing was refused and nothing was asked for).

**Why it exists.** `Emulator::init()` skips the boot-ROM overlay whenever a
load file is present — the overlay at `$0000-$1FFF` would clobber the
program's own reset vector — so `nextboot.rom`, `TBBLUE.FW` and NextZXOS never
run, and every `reset()` default in every subsystem becomes directly
observable to the loaded program. Some of those defaults are states hardware
cannot reach: dead F4/F9/F10 keys once came from `nr_03_config_mode` sitting
at its power-on `'1'` for a whole session because nothing wrote NR `$03`.
Fixing such defaults one at a time is a treadmill, because the reference —
what the firmware leaves behind — exists only as a running machine.

**The mechanism.** `Emulator::ensure_warm_start_state()` looks for a cached
recording and, on a miss, records one (`begin_warm_start_recording()` and
`finish_warm_start_recording()`), which

1. constructs a **separate `Emulator`**,
2. `init()`s it with `load_file` cleared (which arms the boot-ROM overlay),
3. drives it like a user, on the machine's state: a key is sent only when the
   machine has been idle (the same PC and SP at the frame boundary, no
   auto-typed key queued) for 8 frames in the state that takes it. SPACE
   ("Start NextZXOS") goes only while the welcome program is resident; cursor-DOWN
   and then ENTER when the menu is idle (`ERR_NR` $2F, `PPC` 0, `TV_FLAG` $20);
   `print;:pause 0` and ENTER when the Command Line is idle (`TV_FLAG` $21); the
   recipe is done when the statement executes (`ERR_NR` $FF, `PPC` $FFFE). The
   keys go through `Keyboard::queue_auto_type()`, and the per-frame step is
   `Emulator::warm_start_recipe_tick()`. A state that does not come within 400
   frames ends the recipe. Before the first state the recipe waits for the
   firmware to commit a machine type (see below), so there are five waits and at
   most about 2400 frames in all at 50 Hz and 2880 at 60 Hz; the capture check then
   refuses,
4. checks `nextzxos_resident()` (once, at the checkpoint: frame 400, or the
   frame the firmware commits a machine type if that is later; before any key)
   and `warm_start_recording_acceptable()` (when the recipe is done or gave up:
   a recipe that gave up is refused outright, naming what it was waiting for;
   one that finished must also pass `warm_start_capture_ready()`), and
5. serialises it with `save_state()` — the same `Saveable` stream the rewind
   buffer uses.

**The commit wait.** Frame 400 is the earliest the recipe looks at the machine,
but a firmware that is still loading must not be looked at: a calm screen with
stale system variables could get a SPACE, and the residency check refuses a
machine whose firmware has not finished. From frame 400 the recipe stays in its
first phase while the firmware is *loading*: the boot-ROM overlay is off but NR
0x03 config mode is still set. In the VHDL (`zxnext.vhd`) any NR 0x03 write clears
the overlay, a value of 7 in bits 2:0 sets config mode and any other non-zero value
clears it, so the window between the IPL's handover write and the firmware's
machine-type commit is exactly that state. The first frame from 400 on at which it
is not loading is the checkpoint, where the residency check runs and the first
look at the machine happens; `calm` keeps counting through the wait. The wait is
bounded by frame 800 (frame 400 plus one budget; in emulated time, so 960 at 60
Hz): a firmware that has not committed by then is given up, the checkpoint is the
deadline and the refusal message says that the recorder waited. On the 24.11 card
the commit is at frame 295, so the checkpoint is frame 400 and the recording is the
same bytes as before the wait existed; on the 26.11 card it is at frame 472 (476 on 26.11a) and the
recording takes about 777 frames (779 on 26.11a). A boot-ROM overlay still active at frame 400 (the
IPL never handed over) is not loading: the checkpoint is frame 400 and the
residency check refuses there.

Nothing is pressed at a fixed frame count. The first version pressed SPACE at
frame 400, DOWN at 470, ENTER at 500, and was measured to work on the
distribution card only: on the minimal card (a 40 MB card with the boot set) the
welcome program is up about ten frames later and the menu was never reached. The
idle signal is not a pinned address. It is what was measured: every key wait on
both cards is a HALT at one instruction (with a different SP on each screen), and
every busy phase moves the PC at each frame boundary. A wait loop that polls the
keyboard without HALT would not be sampled at one instruction and would never read
as idle, so the recipe would give up and the capture check refuse. The
recording takes about 600 frames on the two 24.11 cards measured (about 779 on the 26.11a card), and is the same file
on every run of one card (the clock is pinned, below).

Two things keep the recording a pure function of the card, the machine and the
recipe. The recorder runs on a **constant clock** (`warm_start_boot_config()` pins
the RTC to 2026-07-10 08:55:00): the NextZXOS menu's work depends on the RTC
minute, and without the pin the same card recorded different machines at
different times of day (R, the master clock's phase, a NextZXOS RAM byte), so a
program that seeds its RNG from R (`celeste`) looked different on every run.
With it, recordings made under three different clock settings, host time
included, are byte-identical files. The pin is not saved state: the live machine
keeps its own `--rtc` or the host clock after the restore, and the DS1307
register cache that travels in the recording is refreshed at the program's first
I2C transaction. And before saving, `warm_start_finish_recording()` rebases the
frame counter to 500 (`kWarmStartProgramFrame`), because scripts recorded with
`--record-script`, and the committed DAPR replays, key on `on frame N` and were
recorded when the recording was 500 frames long.

The waits are bounded in emulated time, not frames: a frame adds 6 units at 50 Hz
and 5 at 60 Hz, read each frame from the recorder's own refresh rate, because the
firmware switches it from the card's `config.ini` during the boot (a 60 Hz card
shows its welcome screen at frame 480, not 400).

`init_for_load_from_file()` then `init()`s the live machine normally and
`load_state()`s the recording on top, because the stream carries the emulated
machine but not the host wiring `init()` installs (the port-dispatch lambdas,
the contention LUT, the ROM buffer, the SD card, the mixer's gains) — exactly
as a rewind lands on a running machine.

**A recording must be a cold boot, and re-`init()`ing is not one.** The first
implementation re-`init()`ed the live emulator and produced a machine that ran
500 frames and drew nothing. `nr_03_config_mode` has no reset clause in the
VHDL (`zxnext.vhd:1102`) and `NextReg::reset()` faithfully preserves it, so
the firmware-less commit the *first* `init()` had already made left config mode
clear — and with it clear, `TBBLUE.FW`'s ROM streaming through the NR `$04`
window (`zxnext.vhd:3044-3050`) never reaches the ROM area. Measured: four RAM
pages changed in 500 frames, none of them the screen. Hence the separate
`Emulator`, which is at power-on state by construction, the same way
`emulator_cold_boot()` is for F1.

**The capture criterion** is two checks, neither a pinned PC (a NextZXOS update
would then break capture silently). `Emulator::nextzxos_resident()` asks three
questions: the boot-ROM overlay is off, `nr_03_config_mode` is clear, and a
NextZXOS marker string is present in SRAM ROM pages 0-7. The third is
load-bearing — a firmware-less machine answers the first two exactly as a
booted one does. `Emulator::warm_start_capture_ready()` then asks six questions
about 48K-ROM system variables, which no NextZXOS build can move without
breaking 48K software, read from bank 5 and not through the CPU's mapping:
channels K and S are the ROM's own records (ROM 3's CHANNEL-DATA at `$15AF`),
the current channel is stream 2, `TV_FLAG` bit 0 is clear (upper screen),
`ERR_NR` is `$FF` (a statement is executing), `PPC` is `$FFFE` (the line is the
edit line, a typed command), and no auto-typed key is still queued (the queue is
saved state and would replay into the program). Any failure is logged at error,
names the check, and falls back to the synthetic machine.

The six questions cannot tell the recipe's own statement from any other: a
customised menu whose second item runs a program leaves a statement executing
too (`ERR_NR` `$FF`, `PPC` `$FFFE`) and satisfies all six. So the criterion does
not decide alone: `warm_start_recording_acceptable()` refuses a recipe that gave
up (it never typed its own statement), whatever the machine looks like.

**Why that statement.** The state a warm-started program meets must be the one
a dot command's program entry has: NextZXOS's *Command Line* executing a typed
statement whose output channel is open, so that `RST $10` prints in the upper
screen with no `CHAN_OPEN` (NextZXOS and esxDOS API, "Simple dot commands can
just use the standard RST $10 call"). `PRINT ;:` opens stream 2 through ROM 3's
own CHAN-OPEN and `PAUSE 0` holds the interpreter inside the statement at a frame
boundary. Recording at the welcome program instead leaves channels K and S at
the RAM stub `$5B4D` (`nextreg $8E,0 : ret`), which pages ROM 0 and hangs the
program's first `RST $10`, and leaves the welcome's screen pixels and 10 KB
BASIC program resident. Measured against the real chain (boot, *Command Line*,
`.nexload` of a probe that dumps bank 5), the recorded state differs in 35
bytes, all edit-line and interpreter scratch, and the screenshots of a program
that prints are identical.

**The cache** is `src/core/warm_start_cache.{h,cpp}`: the recording is made once
per SD image by cold-booting it (about 3.5 s), and kept as one file per machine
type under `<config-dir>/warm-start`, with a 144-byte header carrying the
identity that invalidates it — the SD image's size and mtime (or, in digest
mode, its SHA-256 and size, below), the machine type, a state-format version, a recording-procedure version (header offset 72,
`warm_start::kRecordingVersion`: what the recorder does to reach the state it
captures, so a cache written by an older procedure is re-recorded instead of
served), and the exact *uncompressed* stream length. Any mismatch
discards the file and re-boots. The length is not a convenience:
`Ram::load_state` reads a count-prefixed blob straight into the live RAM
buffer, so refusing a stream whose length is not exactly what this build
writes is what keeps a foreign recording from writing past it. It is
**generated locally and never vendored** — a post-NextZXOS snapshot holds
NextZXOS and DivMMC ROM content in RAM.

**Digest mode (`--sdcard-sha256`).** A caller that has already checked the
card's SHA-256 (the browser page: it rewrites the card into memory on every
visit, so the mtime is the time of the visit) passes it to jnext, which never
hashes the file. `EmulatorConfig::sd_card_sha256` holds it, bound to the path
it describes in `sd_card_sha256_for`; it applies only while that equals the
mounted image, so a live card change cannot inherit it. The key is then the
digest plus the file size, with the mtime written as 0 and never read. The
digest is the 32 header bytes at offset 40 (reserved-zero before; the magic did
not change, and zero means "no digest", so every desktop cache keeps its
meaning), compared inside the same refusal branch as size and mtime. A digest
describes the file only until jnext writes to it: a process-wide baseline of
the write generation is taken the first time a (path, digest) pair is mounted,
and once the generation has moved a recording is used for the session but is
neither restored from nor stored under that digest. The "recorded" line also
reports how many sectors the boot itself wrote.

**Stepped recording.** `prepare_warm_start(max_frames)` is
`ensure_warm_start_state()` made resumable: at most `max_frames` frames of the
recording per call, returning `Recording` until `warm_start_recipe_done()`
(the recipe waits for the machine's state, so its length is not fixed: about 605
frames on the measured cards, at most about 2000 at 50 Hz; `kWarmStartT4Units`,
`WarmStartProgress::frames_total`, is only the nominal 760 behind the progress
figure, which stays at the total past it), then `Ready` or `Unavailable`. Each stepped frame calls
`warm_start_recipe_tick()` with the units `warm_start_frame_units()` gives it,
exactly as a native recording does, and the last step runs the capture check
and `warm_start_finish_recording()` before the state is saved. A frontend that
must keep painting calls it
once per tick; `ensure_warm_start_state()` is a loop over it, so the native
sequence of frames, log lines and stores is unchanged, and it finishes a
recording begun with smaller steps. A live card change drops the recording in
progress.

**A zipped card is refused.** `--sdcard`, the Preferences path and a live
insert all end in a mount, and a ZIP archive mounted as a card makes the
firmware read garbage; `program_archive::is_archive_path()` recognises one, and
main and `Emulator::change_sd_card()` refuse it. `extract_single_sd_image()`
unpacks the single `.img` member (the browser build's route).

**The header is plain; the payload is deflated.** The stream is ~2.29 MB (on an
issue 5 board, ~4.4 MB), of which RAM is 91.5 % and 89.5 % of the whole file is zero bytes; zlib takes it
to ~126 KB. zlib rather than zstd because zlib is already a required
dependency (`find_package(ZLIB REQUIRED)`; `rzx.h`, `szx_loader.cpp` and
`sdcard_provisioner.cpp` all use it). The header is **not** compressed,
because it carries the identity the loader validates *before* it is willing
to touch the payload: compressing it would mean inflating megabytes of a file
not yet shown to be this build's, this machine's or this card's, and sizing
the output buffer from a number read out of that same unvalidated stream.
zlib's `uncompress()` also wants the exact output size up front — which is
`plain_bytes`, in the plain header. There are therefore TWO lengths on disk:
`plain_bytes` at offset 16 (identity, compared against this build) and
`stored_bytes` at offset 88 (bytes on disk, compared against the file size and
nothing else). The `Identity` field is named `plain_bytes` for that reason —
the rename is what forced every former use site through the compiler when the
second length appeared. The magic's trailing digit is the FILE-layout
generation and went `JNEXTWS1` -> `JNEXTWS2` here; `kFormatVersion` did not
move, because the state stream inside did not change.

Three refusal branches came with the payload and are pinned by `WSC-Z-02`,
`WSC-Z-03` and `WSC-Z-05`: a stream that will not inflate, one that inflates
*short* of the declared plain length (zlib alone is happy with that — it
reached `Z_STREAM_END` with room to spare — so the equality is checked
explicitly), and a header declaring an empty payload.

**The handover leaves 48 BASIC paged.** `nexload.asm` never writes 0x7FFD or
0x1FFD; its last instruction is `rst $20` (`nexload.asm:587`), NextZXOS's
"leave this dot command and jump to HL", and that OS handover is what selects
ROM 3. Measured through the real chain in jnext — boot NextZXOS, *Command
Line*, `.nexload` — the machine sits at `sram_rom = 0` (NextZXOS's own ROM)
for the whole menu and command line and is at `7FFD=0x10, 1FFD=0x06,
sram_rom = 3` from the program's first instruction. The synthetic machine gets
this right by having only the 48K image in its SRAM ROM pages; the recording,
taken at the Command Line executing a statement (`PAUSE` runs with ROM 0 paged),
does not, so `init_for_load_from_file()` sets the
two ROM-bank bits after the restore. Those are direct MMU calls, so they skip
what the 0x7FFD / 0x1FFD port handlers push after paging, and of that the
DivMMC's ROM 3 feeder (`DivMmc::rom3_active_`, VHDL `sram_rom3` into
`sram_divmmc_automap_rom3_en`, `zxnext.vhd:2981-3008, 3138`) is the one input
the two bits change; the handover re-syncs it. Without that,
`load_state()` left it at the recording's ROM 0, and since NextZXOS leaves NR
0xB9 = 0x00 (RST $08 valid only with ROM 3) every ROM3-gated automap entry
point stayed off until the program's first 0x7FFD / 0x1FFD write. It is deliberately NOT in
`NexLoader::apply()`, which also runs on the synthetic path. Without it every
program that reads the character set out of ROM renders noise —
`magic-bp-demo` and `magic-port-demo` did, and row `G` of `warm-start-func` is
the regression.

**What it surfaced.** `NexLoader::apply()` did not model MMU0-5 at all; it
relied on `init()`'s reset defaults happening to hold bank 5 at `$4000` and
bank 2 at `$8000`. Both reference loaders set them explicitly
(`nexload.asm:280-284` unconditionally, `nexload.asm:406-407` gated;
`nexload2.asm:913-918` in its gated reset table), and on a NextZXOS-resident
machine the defaults do not hold — a measured MMU3 = page 17 sent every write
to `$6000-$7FFF` into Layer 2's bank 8. `apply()` now writes them, which is a
no-op on the synthetic path and pinned by `NEXMMU-01..07`.

The same holds for the rest of bank 5. `apply()` used to zero all 16 KB first,
which on a warm start erased the NextZXOS system variables (`$5B00`–`$5CBF`:
the paging stubs, `CHANS`, `STRMS`, `CHARS`); they now survive the load, as
they do under the real `nexload`.

**The cost.** A miss costs a boot of about 760 frames. A hit costs one
`stat` of the SD image plus inflating the ~100 KB cache. The key is the image's
(size, mtime) read after the recording, plus a process-wide write generation
(`SdCardDevice::host_write_generation()`, bumped by every CMD24 jnext commits and by every successful `disk_write` of the card engines: the SD card file manager, the file-add and the upgrade):
an own write drops the in-memory state, and a memo of the last validation
catches an own write that left the mtime unchanged. The (size, mtime, generation) key replaces the whole-image SHA-256, which cost 0.6-1.2 s per GB on the UI
thread at every cold boot that loads a program. **Accepted residual:** an
image replaced or edited from outside with the same size and the same mtime
(`cp -p`, `touch -r`) serves a stale recording; `--warm-start-regenerate` is the
escape hatch. The key also covers the second SD card: its (size, mtime), (0, 0)
for none, and the digest of its `--sdcard2-writes` journal, folded as card 0's is
(its image never changes while the card does). The recording boots with that card
mounted and the resident NextZXOS knows `D:`, so a change of the card takes a new
recording; a refusal caused by the journal alone says so. The file magic is
`JNEXTWS4` (layout generation). The header is 144 bytes: the stored length stays at
offset 88, and the second card's size, mtime and write-journal digest sit at 96,
104 and 112.

**Tests.** `test/warm_start/warm_start_test.cpp` (`WSC-*` for the cache file,
its four invalidation keys and the compressed payload; `WSR-*` for the
residency criterion, the announced fallbacks and `WSR-DEF-01`, which proves the
path is reached with no flag set; `WSR-ROM3-01/02` for the ROM 3 feeder and
the RST $08 automap it gates; `WSR-CTX-*`, `WSR-RCP-*` and `WSR-RDY-*` for the
capture criterion and the recipe, the last against a model of NextZXOS with a slow
welcome, 60 Hz, a disabled welcome and a custom menu) plus the `warm-start-func` regression row for the
end-to-end record → cache → restore round trip, which needs a real SD image
and so cannot be a unit test, and `warm-start-chans-func`, which runs a
program that prints through the ROM warm and through the real chain and
compares the two (also on a welcome-disabled card and a 60 Hz card).

### The boot recording: instant boot

`--instant-boot` (`startup.instant_boot`) uses the same machinery for a plain Next start, with
a recording of its own: `Emulator::instant_boot()` replaces the freshly `init()`ed machine by a
recording of the firmware's boot and lets NextZXOS's start-up, `autoexec.bas` and the menu run
live. `instant_boot::decide()` (`src/platform/instant_boot.h`, a table like `fast_boot::decide()`)
says when it is asked for and not given; `main.cpp` calls it once, after the frontend is up and
the starting CPU speed is written, and before any recorder or fast boot is armed.

- **The capture point is a hardware event.** The recorder, a second `Emulator` booted from power-on
  with `warm_start_boot_config()` (the RTC pinned, host outputs off) and with no input, runs until the
  first frame boundary after a soft reset (NR 0x02 bit 0) made with NR 0x03 config mode clear:
  the firmware's handover to NextZXOS, `boot_handover_seen_`, set in `Emulator::soft_reset()`
  (about frame 486 on the distribution card). It then checks `nextzxos_resident()`, gives up after
  `kInstantBootBudgetUnits` (1200 frames at 50 Hz), and refuses to cache a boot that wrote to the
  card, touched the second card or read through a host overlay. Everything before that point depends
  only on the firmware's own files; everything after it reads `/NEXTZXOS/`, so editing `autoexec.bas`
  never invalidates the recording. `frame_num_` is NOT rebased (unlike the NEX recording's 500).
- **The key is the read set, not the card's modification time.** `SdCardDevice::begin_read_log()`
  logs every sector the guest reads (`load_read_block()`, the path CMD17 and every CMD18 block take,
  the write journal included). The cache stores the log as ascending `(first sector, count)` runs and
  its digest in the header's SHA-256 field: SHA-256 of the power-on digest (the recorder's state
  stream right after `init()`, which covers every config field and the ROMs the host extractor reads
  from the card), the run list, and the sectors as the guest reads them
  (`SdCardDevice::read_guest_sector()`, through the journal, never an overlay). `Emulator::instant_boot()`
  derives the same digest from a throwaway machine at start; any change to a sector the firmware read,
  to a host-extracted ROM or to the card's size is a miss, and any write elsewhere on the card is not.
- **The file is `boot-m<N>.jwss`** (`-issue4` or `-issue5` for that board, then
  `-x30303` under the experimental core; the NEX recording's name takes the same suffixes): the NEX recording's
  `JNEXTWS4` layout with the run count `N` in the 4 bytes at header offset 76 (reserved and zero
  before, so NEX files read as they did) and `N` 8-byte runs between the header and the payload.
  `warm_start::load_boot()` bounds `N` (4096) and the total (65536 sectors), requires strictly
  ascending runs inside the card, compares the digest and only then inflates.
- **Tests.** `test/warm_start/instant_boot_test.cpp` (`IB-EQ-*`: a restored machine is byte-identical
  to a normal boot at the same frame; `IB-CAP-*`, `IB-KEY-*`, `IB-REC-*`, `IB-FILE-*`, `IBT-*`) and the
  `instant-boot-func` regression row.

## The esxDOS stand-in for directly loaded programs

On hardware a NEX is always started by NextZXOS's `nexload`, so the program
can call the esxDOS / NextZXOS API: `RST $08` followed by a one-byte call
number, reached through the DivMMC automap (see
[3.6 Peripherals](06-peripherals.md#divmmc)). A direct load skips `nexload`.
Before the warm start it skipped NextZXOS altogether, and `$0008` held the 48K
ROM's ERROR-1 restart, so an unanswered call crashed the program: Warhawk's
first call, `M_GETSETDRV`, ended in a DI + HALT at `$1303` that way.
jnext therefore answers these calls on the host,
the way CSpect (`esxDOS.dll`) and ZEsarUX (`esxdos_handler`) always do. Neither
emulator is an oracle for this: both fake every `RST $08`, DivMMC or not.
Since the warm start a NextZXOS is usually resident behind the program, and
jnext's answers still come first: that is the documented design (jnext(1),
"esxDOS calls from a directly loaded NEX"), because the NEX is a host file
NextZXOS cannot see. A program that needs NextZXOS's own file calls is started
from NextZXOS, or run with `--esxdos-stub-root`.

**Where it lives.** `Z80Cpu::execute()` (`src/cpu/z80_cpu.cpp`) checks every
arrival at `$0008`. When the byte before the pushed return address is `$CF`
(`RST $08`) and the call number after it is `$80` or above, it calls
`Z80Cpu::on_esxdos_call`. If that returns true the CPU resumes after the call
number, charged a flat 50 T-states; otherwise `$0008` runs as usual. The
handler is the `handle_esxdos` lambda in `Emulator::init()`
(`src/core/emulator.cpp`), wrapped in `esxdos_bridge_handler_` for tracing.
`init()` attaches it for `--esxdos-stub`, for esxdos tracing, and when the
command line loads a `.nex`. `Emulator::load_nex()` attaches it too, for a NEX
loaded from the GUI after start-up.

**When it answers.** Three things arm it:

- `direct_nex_esxdos_` — set by `Emulator::load_nex()` for every NEX it loads,
  cleared by `init()`, so by a soft reset, and gone after a hard reset, which
  reconstructs the emulator. `load_sna()`, `load_szx()` and `load_z80()`
  re-run `init()` before applying the file, and RZX playback does the same for
  its embedded snapshot (`load_snapshot_from_memory()`), so a snapshot clears
  it. `load_tap()`, `load_tzx()` and `load_wav()` deliberately do not: they
  attach tape media to the running machine, so a NEX still running keeps its
  stand-in.
- `EmulatorConfig::esxdos_stub` (`--esxdos-stub`), for the whole session. With a
  NEX loaded and no `--esxdos-stub-root`, `load_nex()` also points
  `EsxdosHostFs` at the NEX's directory (below), so the host directory, not the
  in-memory file, then answers.
- The extended-NEX host bridge (`extended_nex_host_`), open when the NEX
  header's `file_handle` is non-zero. Only `load_nex()` opens it, so it never
  exists without `direct_nex_esxdos_`; `init()` closes it, so both resets and
  every re-initialising load do.

**The ROM gate.** Whatever armed it, the handler answers nothing unless NR
`$50` reads `$FF`, i.e. ROM is paged in at `$0000`. That is the hardware's own
precondition: the DivMMC automap that takes `$0008` to NextZXOS needs
`sram_divmmc_automap_rom3_en` (`zxnext.vhd:3138`), which needs
`sram_pre_override(0)`, which only the ROM branch of the slot-0 decode sets
(`zxnext.vhd:3060-3066`). A program with its own RAM at `$0000` keeps its own
`RST $08` handler.

**What it answers.**

| Call | Directly loaded NEX | `--esxdos-stub` only |
|---|---|---|
| `$85`-`$87` `DISK_FILEMAP` / `STRMSTART` / `STRMEND` | with the host bridge, block streaming from the NEX file (`kHandle` only); a handle of the host directory, with `--esxdos-stub` or a root, streams that file (below); otherwise the catch-all error below | with a host directory: the same host-file streaming; otherwise falls through |
| `$88` `M_DOSVERSION` | `BC`=`'NX'`; `DE`=`$0194`, or `$0202` with the host bridge | same, `$0194` |
| `$89` `M_GETSETDRV` | get or set `C:` returns `A`=`$10`; any other drive, carry set, `A`=`$0B` | falls through |
| `$93` `M_GETERR` | `B`=1: the message for the error code in `A` (`A`=0: the bit-7-terminated one at `IX`) copied to the 32-byte buffer at `DE`, bit 7 on its last character; carry clear, `A`=`$02`. `B`=0 gets the catch-all error | the same, only while `--esxdos-stub-root` or an implicit root is active; otherwise falls through |
| `$8F` `M_EXECCMD` | `run NAME.nex` for a plain name in the same directory: chain-loads it through `nex_load_request_` | same |
| `$9A` `F_OPEN` | host bridge: the NEX's own file or a read-only sibling regular file (no symlinks, no paths) on host handles 2/3, other names refused unless `--esxdos-stub` is also given, in which case the host directory of the NEX answers them; otherwise the in-memory file | in-memory file |
| `$9B` / `$9D` `F_CLOSE` / `F_READ` | host handles 2/3, else the in-memory file | in-memory file |
| `$9E` `F_WRITE` | the in-memory file only; there is no host-handle branch, so a write to host handle 2 or 3 fails (carry set, `A`=5) | in-memory file |
| `$9F` / `$A0` / `$A1` `F_SEEK` / `F_FGETPOS` / `F_FSTAT` | host handles; otherwise `F_SEEK` fails (`A`=5) and the other two get the catch-all error | `F_SEEK` fails (`A`=5); the other two fall through |
| any other `$80`-`$B1` | carry set, `A`=`$02` (`esx_enonsense`) | falls through |
| `$B2` and above | falls through | falls through |

With `--esxdos-stub-root` the file and directory calls are served from a real
host directory instead; see the section below.

The in-memory file (`esxdos_stub_file_`) is one anonymous buffer: opening for
write creates it empty under the given name, and opening for read succeeds only
under that same name. `emulator_cold_boot()` carries it across a power reset,
and a `.RUN` chain-load is a cold boot, so a chain of NEX files shares it.

When a write journal is bound to the card (`--sdcard-writes`, "The SD card's write journal"
below) the file also outlives the session. `F_CLOSE` of a file that was open for write
calls `Journal::commit_file()`, which appends the name and bytes as a kept-file record; a
host write that fails answers the guest `A`=6 (EIO) and the in-memory file stays for the
session. A read-open close keeps nothing, and neither `F_OPEN` nor `F_WRITE` does (a
half-written file is never stored). At the end of `Emulator::init()` the journal's kept file
becomes the stand-in's file when the stand-in holds none: a reload, or a second run on the
card, starts with it, whatever the program (the record is keyed by the card and the name, so a
changed NEX reads the old save, as on hardware). An `init()` of a live session never replaces
a file the guest has not closed. `Emulator::forget_card_writes()` clears the journal and the
in-memory file together, because the cold boot carries the latter.

**The oracle.** The `M_GETSETDRV` replies, the `esx_enonsense` reply to
unassigned numbers (`$80`, `$8A`, `$96`, `$97`) and the fact that `$B2` and
`$E0` never return (NextZXOS raises a BASIC error report) were measured on
real NextZXOS firmware: the distro SD image booted natively in jnext
(tbblue.fw, then NextZXOS), a probe NEX started with `.nexload`, and the
results read back through the magic port. That is the real firmware on
jnext's emulated hardware, not a physical Next. The error numbers are named
from `esxapi.def`. The catch-all also refuses calls NextZXOS does implement,
such as `F_GETCWD` (`$A8`), `F_CHDIR` (`$A9`), `F_OPENDIR` (`$A3`) and
`M_GETDATE` (`$8E`). For those it is jnext's choice, not NextZXOS's reply.

**Why `--esxdos-stub` answers less.** It can be given with NextZXOS booted,
and there `M_GETSETDRV` and the catch-all would answer in front of NextZXOS's
own esxDOS: with them, `.ls` refused `M_P3DOS` and `M_GETHANDLE` and left a
blank screen. So both apply only to a directly loaded NEX. The calls the stub
does answer still shadow NextZXOS's (a long-standing limitation): with
NextZXOS booted and the flag given, `.ls` reports "No such file or dir".

**Tracing.** `--log-level esxdos=trace` logs every call with its arguments on
the way in and its result on the way out, including calls that were not
answered. The names come from `src/core/esxdos_trace.h`, transcribed from
`esxapi.def` and z88dk's `esxdos.def`.

**Tests.** `test/esxdos_stub/esxdos_stub_test.cpp`: `ESX-01..10` cover the
in-memory file and `.RUN` chaining, `ESXT-01..36` the call-name table, hook
installation and the `$0008` trigger, and `ESXN-01..18` the esxDOS answers a directly loaded NEX gets. Most `ESXN`
rows load a NEX built at test time through `load_nex()` and run it with
`run_frame()`; the bare `--esxdos-stub` rows put the program in RAM directly
instead, because `load_nex()` would arm the direct-load answers, and the
`$B1`/`$B2` rows call the handler directly. They cover the answers above, the
disarm on reset and soft
reset, the ROM gate for all three sources, the `$B1`/`$B2` boundary, and a bare
`--esxdos-stub` leaving `$89`, `$8D` and `$94` to the code at `$0008`. The host
bridge has its own suite, `test/core/extended_nex_test.cpp` (`XNEX-*`), and
the regression rows `extended-nex-stream-func` and `esxdos-chain-*-func` run
real programs.

## A host directory: `--esxdos-stub-root`

`--esxdos-stub-root DIR` replaces the single in-memory buffer with a real host
directory. It implies `--esxdos-stub`, and `--esxdos-stub-writable` is the
separate opt-in for writes. `EsxdosHostFs` (`src/core/esxdos_hostfs.*`) owns
the sandbox, the handle table and the 8.3/timestamp synthesis; the dispatcher
block sits in `handle_esxdos` between the extended-NEX bridge and the legacy
in-memory switch.

**Two ways a root is configured.** An explicit root (`--esxdos-stub-root`) is
configured by `init()` from `EmulatorConfig::esxdos_stub_root`, lasts the
session and is re-applied by every re-init. The implicit root has no config
field: `load_nex()`, after the load, calls `configure()` with the parent of
`active_nex_path_` (absolute, lexically normal, not `canonical()`: the
directory the path names, as `run NAME.nex` and the kept-open sibling lookup
use; a symbolic link's own directory) when `esxdos_stub` is set, no explicit
root exists and the NEX was not extracted from an archive
(`program_archive::extracted_from()`: the scratch copy has no directory of its
own). The exception is a NEX inside the slot of a data archive
(`program_archive::in_archive_directory()`, see ZIP archives): it gets its own
directory (the parent of `active_nex_path_`, so a NEX in a subfolder of the slot
is served that subfolder) without `esxdos_stub`, read-only unless
`esxdos_stub_writable`, and an explicit root still wins, with an info line
saying the archive's files are not served. It is therefore set again by every NEX load, in place or through a cold
boot, whichever frontend asked, and `init()` ends it with
`EsxdosHostFs::clear()` (a soft reset, or any re-initialising load), as it ends
`direct_nex_esxdos_`. It is not written to the config, which would pin the
first NEX's directory for every later menu load, and not recorded by a `.jns`
(a `.jns` restore does not re-arm the direct-NEX context either). The root's
writability follows `esxdos_stub_writable`. A directory that cannot be served is
logged and the in-memory file stays.

**Handle spaces.** 1 is the in-memory file, 2 and 3 are `ExtendedNexHost`, and
`EsxdosHostFs` owns `$04..$0B` for files and `$84..$87` for directories. The
dispatcher claims a handle-keyed call only for handles in its own range, so the
three back ends never contend; path-keyed calls (`F_OPEN`, `F_STAT`,
`F_OPENDIR`, `F_CHDIR`, `F_GETCWD`, `F_GETFREE`, `M_GETDATE`, and the write
calls `F_UNLINK`, `F_RENAME`, `F_MKDIR`, `F_RMDIR`, `F_TRUNCATE`, `F_CHMOD`) it
claims outright, since with a root there is exactly one volume; `F_FTRUNCATE` is
handle-keyed and follows the handle rule. The one interaction
worth knowing: with a root configured, the extended-NEX bridge's *sibling*
lookup is skipped, so only the NEX's own filename still resolves beside the
NEX — otherwise one name could mean two files.

**Block streaming of host files.** `DISK_FILEMAP`, `DISK_STRMSTART` and
`DISK_STRMEND` on a host-directory file reuse the extended-NEX engine
(`ExtendedNexHost`). `HostFileStreams` keeps one `ExtendedNexHost` per mapped
host file, keyed by its path, each opened at a region of synthetic card
addresses (`kFirstBlock + i * kRegionBlocks`, 4 GB per file, 224 regions; a full
table answers `esx_enfile`). A region outlives `F_CLOSE`, as a card address
outlives a handle, and is dropped with the table by `init()` and `load_nex()`.
The `DISK_FILEMAP` cursor is per open handle (`EsxdosHostFs::filemap_cursor`),
so a fresh `F_OPEN` maps from the start. One stream runs at a time: starting
one ends the other (host or extended NEX), and port `$EB` serves whichever is
active before the SPI path. The dispatcher claims `$86` only for an address
inside a region and `$87` only while a host stream runs; the extended-NEX case
likewise falls through, for host handles and for foreign addresses, whenever
the host directory is active, so NextZXOS (bare `--esxdos-stub-root`) and the
card keep their own. There is no SD read overlay for these addresses: a
program's own CMD17/CMD18 to them is not served. `DISK_FILEMAP` maps from the
start of the file whatever was read; the error answers for a directory or closed
handle (`esx_ebadf`) are unmeasured on NextZXOS. Rows: `XNEX-45..58` in
`test/core/extended_nex_test.cpp`.

**Reading the filespec.** Two readers, and the distinction is load-bearing. A
dot command's COMMAND TAIL is "terminated by `$00`, `$0d` or `':'`"
(`readdir.asm:78-79`), so `M_EXECCMD` uses `read_cmdline`. A FILESPEC is
NUL-terminated and nothing else — every esxDOS header block says so in those
words — so the four path-keyed calls plus the two pre-existing `F_OPEN` sites
use `read_filespec`. Applying the command-tail terminator set to a filespec
truncates exactly the drive-qualified form the API is built around: F_OPEN is
documented as "A=drive specifier (overridden if filespec includes a drive)",
`esxapi.def:129-130` assigns `'*'` and `'$'` as drive letters, and NextZXOS's
ROM carries literals like `"c:/nextzxos/autoexec.1st"`. That bug shipped into
review: one shared helper split on `':'`, so `"c:/hello.txt"` reached
`resolve()` as the single byte `"c"` and every drive-qualified open returned
`ENOENT`. `HFS-84..88` pin all four calls through the dispatcher and `HFS-89`
pins that `M_EXECCMD` still splits.

**A bad root is fatal.** `EsxdosHostFs::validate_root()` is called from
`main.cpp` beside the `--rzx-record` start-up check, and a root that does not
exist or is not a directory exits non-zero. It has to: parsing the flag also
sets `esxdos_stub`, so continuing would quietly serve the in-memory file and a
typo in a CI script would go green with the feature off. `configure()` calls
the same function, so the two cannot disagree.

**Containment.** Primary confinement is LEXICAL and consults nothing: the guest
path is split, `.` dropped, `..` popped, and a pop that would leave the root
refused. An escaping path is therefore never constructed. The code is the one
real NextZXOS gives, which treats `..` above the root as a name missing from the
root directory: `esx_enotdir` when more path follows, for every call. A bare
`..` is, per call, what a missing last name is: `esx_enoent` for lookups
(`F_STAT` included),
`esx_einval` for a create, `esx_enotdir` for `F_OPENDIR` and `F_CHDIR`;
`resolve()` returns the internal marker `kBareDotDot` (not an esxDOS code) for
it and each call maps it. A
guest absolute path is absolute *within* the root. Both `/` and `\` separate
components, on every host: FAT forbids a backslash inside a name, and treating
it as an ordinary character would leave `std::filesystem::path` re-splitting it
on a Windows build but not a POSIX one, so the lexical walk would enforce
different things per platform. The drive qualifiers `*:`,
`$:` and `c:` (`esxapi.def:129-130`) all map to the root. On top of that, every
existing component is checked with `symlink_status()` and refused if it is a
link, the result is canonicalised and re-checked against the canonical root,
and an open re-checks once more afterwards. Those layers are genuinely
independent, and that has a consequence worth stating plainly: **no row can
prove any single symlink check is load-bearing**, because neutralising one does
not change the answer. A reviewer measured it — all seven neutralised at once
still gave a green suite. What the rows pin instead is that no call surface has
lost *all* its protection, once per surface, using a link whose target is
INSIDE the root (the only case containment cannot catch): `HFS-12` stat,
`HFS-90` open, `HFS-91` opendir, `HFS-92` chdir. For `open` and `stat` the
discriminating mutation is `symlink_status` → `status`, because their
`is_regular_file` gate implicitly refuses a link too; for `opendir` and `chdir`
deleting the explicit check is enough. The full note is in
`esxdos_hostfs.cpp`. The residual TOCTOU window is documented in the
`.cpp`: closing it needs an `openat(O_NOFOLLOW)` walk with no portable form
across the Linux, macOS and MinGW builds.

**The write calls.** `unlink`, `rename`, `mkdir`, `rmdir`, `truncate`,
`ftruncate` and `chmod` on `EsxdosHostFs`, and `M_GETERR` in the dispatcher
(its texts are `esxdos_error_message()` in `esxdos_trace.h`). There is no VHDL for
them: NextZXOS is software, so the oracle is a PROBE, kept in the tree
(`test/00regression/esxdos-write-probe.py`, the `nex` command writes the two
NEX files), run under real NextZXOS booted in jnext on a scratch copy of the SD
image, and the answers recorded in `test/fixtures/esxdos-write-probe/nextzxos.txt`
with the image's sha256, `M_DOSVERSION` (2.10) and the sha256 of the probe NEX
files in its header. Every rule in the code names the recorded group it came
from. The generator's `DIVERGE` table lists each place jnext deliberately
answers otherwise, with its reason. To re-measure: `esxdos-write-probe-measure.sh`
(the fixture's `README.md`). The order of checks is the measured one: lookups
and the checks that do not write first, then, on a write-protected root,
`esx_edevicebusy`, then the host change.

What the measurements showed, in the places a reader would guess otherwise: on
success `A` is whatever the register held (junk), so the probe masks it, and
the dispatcher returns 0; `F_UNLINK` of a directory is success and deletes
nothing; `F_TRUNCATE` with a wildcard truncates the first match; `F_CHMOD`'s
`A_WRITE` is the inverse of FAT's read-only bit, `A_READ` is inert, and hidden
and system are set together, so only `A_WRITE`, `A_READ` and `A_ARCH` are served
(everything else is `esx_enosys`: refused, not faked). The archive bit is the one
attribute a host file cannot hold and 2.10 changes on `F_CHMOD`, so `EsxdosHostFs`
keeps it per file in `archive_clear_` for the mount (session state: lost when jnext
exits, which no recorded step can see): after any `F_CHMOD` of a file it reads clear,
unless that call cleared `A_ARCH`, which leaves it set; closing a write handle,
`F_TRUNCATE` and a re-create set it, a rename (a directory's too) carries it, and an
entry whose file's size, modification time or inode no longer matches is stale and
reads set. The `[arch]` group of the probe measured the write, truncate, rename and
re-create cases; a name with
`"`, `<`, `>`, `|`, `:` is `esx_einval` in every call; a trailing dot is dropped;
a renamed current directory keeps its old name in `F_GETCWD` on a card (jnext
shows the new one); `F_RENAME` of an empty destination means the current
directory. A file is read-only when its host write permission is absent
(`host_read_only()`, from the permission bits, never from whether the OS would
refuse: the gate runs as root); F_STAT, F_FSTAT, F_READDIR and F_OPEN agree.
An open file of ours (`is_open_file()`, `fs::equivalent`) refuses
`F_UNLINK`, `F_RENAME` and `F_TRUNCATE` before any host call, so Windows' own
refusal never decides. The NEX file a kept-open NEX reads through the
extended-NEX bridge is not one of ours and is not protected from deleting itself.
`F_RENAME` refuses an existing destination before the host call (POSIX
`rename(2)` and MinGW's replace it). A directory rename closes our streams under
it, renames, reopens them under the new path on every host (so the reopen path
is exercised on Linux too), rebases the file and directory handle paths, and
moves the CWD with it.

Two structural fixes came with these calls, because deleting makes them
dangerous. The 8.3 aliases are no longer renumbered on every listing: a FAT
alias is fixed when the file is created, and a program that deleted
`LONGNA~1.TXT` must not find `LONGNA~2.TXT` naming another file. `list_host_dir()`
keeps the aliases it handed out per directory (`aliases_`, not in a snapshot:
it follows host changes no rewind undoes), the first listing numbers in sorted
order, a later one keeps them, forgets the vanished, reserves every kept alias of
a name still there (and every native 8.3 name) BEFORE giving a new name the lowest
free tail, so a newcomer that sorts first never takes an existing file's short
name, and a name that is itself 8.3 always keeps it. `unlink`,
`rmdir` and `rename` free the alias of the name that goes at once
(`forget_alias()`), as a FAT volume does, so a name created next takes it. And `resolve()`
no longer takes a name merely because the host answers to it: a component
counts as present only when the directory LISTING holds it byte for byte (or by
case, or by its 8.3 name); a name the host answers to that the listing does not
(Windows' own short name, numbered by creation order; macOS's normalisation)
is refused with `esx_eacces`, so it cannot reach a different file than the
listing shows under it, and the guest's spelling is never stored as the
current directory.

**Rewind.** An open `std::fstream` is not snapshottable, so `save_state` writes
only `(handle, is_dir, mode, position, path)` per open handle plus the guest
CWD, and `load_state` reopens from that. Reads therefore rewind exactly.
Writes cannot — the host side effect already happened — which is the whole
reason writes are behind a second flag. That covers every call above: a
snapshot taken before an `F_UNLINK` or `F_RENAME` does not bring the file back,
and `restore()` drops a handle whose file is gone (the open fails and the slot
stays closed), so `F_READ` on it is `esx_ebadf`.

**Exact answers, or refusals.** A listing mode is served only where the answer
is exactly NextZXOS's, and refused with `esx_enosys` everywhere else: a caller
that asked for a filtered or sorted listing and silently got neither is worse
off than one told no. What NextZXOS answers was measured with a probe
NEX launched from its Browser, listing one directory in every mode:

- `esx_mode_sf_enable` with no exclude bit and no `esx_sf_sort_enable` in C
  (C = `$00`, and `$07`: the sort-key and reverse bits are inert without
  sort_enable) is the plain listing, entry for entry. NXModPlayer opens every
  listing after its first with `$B0` (sf_enable, wildcards, LFN; C = 0).
  Exclusion and sorting are refused.
- The wildcard that filters is the one passed to **F_READDIR**, not
  F_OPENDIR's: opened `*.TXT` and read `*.*` the listing is complete, and the
  reverse is filtered. NextZXOS matches it against the 8.3 name (`*` lists only
  names with no extension), so `*.*` matches every entry. So F_OPENDIR accepts
  the wildcard bit, and `readdir()` serves `*.*` and refuses any other pattern.
  The bit travels in the rewind snapshot's mode byte.
- F_OPENDIR returns C = 0 ("sort operation not completed") whatever C it was
  given.
- `esx_mode_use_header` stays refused: a host file has no header.

"Exactly" governs WHICH listing modes are served, i.e. which entries a listing
returns. Entry order (host-name sort, not FAT directory order), name spelling
(the host's case: NextZXOS lists a lower-case 8.3 FAT name as `A.TXT`, the stub
`a.txt`) and the attribute bits (read-only on a read-only mount, hidden for a
leading-dot name) follow the host and cannot be reproduced from it; lookup is
case-insensitive, so no path call is affected.

`F_GETCWD` answers in NextZXOS's form, `C:/` then each component's 8.3 name and
a `/` (`C:/AAA/T/SUBDIR~1/` was measured for an LFN of "sub dir long"), and
with A = `$FF` for the filespec in DE. Since the guest then builds paths out of
8.3 names, `resolve()` accepts an entry's 8.3 name (in any case) as well as its
host name; the 8.3 synthesis follows FAT's basis-name rule, including stripping
leading dots first (`.git` is `GIT~1`, `.hidden` is `HIDDEN~1`, as measured);
`list_host_dir()` is the one place a listing and its short names are made, so
F_READDIR, F_GETCWD and `resolve()` cannot disagree on one. The error codes for
bad paths are NextZXOS's measured ones too: a missing or non-directory
component before the last is `esx_enotdir`, as is a missing directory for
F_OPENDIR and F_CHDIR; a missing last component of F_OPEN / F_STAT is
`esx_enoent`; F_OPEN and F_STAT of a directory are `esx_einval`.
`M_P3DOS` is not answered: it bridges into NextZXOS ROM entry points including
`IDE_SECTOR_READ`, and a directory has no sectors.

**SCOPE, and the measurement behind it.** This serves programs that reach the
filesystem through `RST $08` — a directly loaded NEX, and dot commands. It does
NOT serve NextZXOS's Browser, file selector, BASIC or loader. That was the
load-bearing assumption of the whole design, and it was settled experimentally
before any of this was built (2026-09-23), not inferred:

| Run (same build, same image, `--log-level esxdos=trace`) | calls in `$85..$B1` |
|---|---|
| Browser opened at `C:/`, descended into `C:/DEMOS/`, scrolled | **0** |
| `.ls` from the NextZXOS command line | **76** |

The `.ls` run is the positive control — it is `F_OPENDIR` ×2, `F_READDIR` ×35,
`F_GETCWD` ×2, `F_READ` ×6, `M_P3DOS` ×22 and more — so the instrument plainly
can see directory traffic. The Browser, listing a directory on screen, produced
none of it. NextZXOS carries its own SD/SPI driver and FAT code in
`enNextZX.rom` and never asks `$0008`. Reaching it would need a synthetic FAT32
volume at the block layer, which the project declined
(`doc/design/TASK89-ESXDOS-HOST-FILESYSTEM.md` §0.1 decision 5). The boundary is permanent, and the user-facing docs say so in
`--help`, the man page and the user guide because the flag's name invites the
opposite assumption.

**Tests, write calls.** `HFW-01..121` and `GETERR-01..06` in
`test/esxdos_stub/esxdos_write_rows.cpp` (class level, then the dispatcher's
registers, then rewind), every expected value a line of the recording or a
declared divergence, each row's comment naming its group; `HFW-130..134` in
`esxdos_symlink_test` (no write call acts on a symlink); the regression row
`esxdos-write-func` runs the probe NEX on a writable root and on a
write-protected one and judges every line against the recording (and refuses a
probe edited without re-measuring), `esxdos-write-oracle-func` runs it under
real NextZXOS on a scratch copy of the SD image and requires the recording back
exactly, so the fixture cannot silently stop being reproducible.

**Tests.** `HFS-01..122` in `test/esxdos_stub/esxdos_hostfs_rows.cpp` (linked
into `esxdos_stub_test`): the sandbox and the 8.3/timestamp synthesis against
the class, every register convention through the real dispatcher. The
regression row `esxdos-hostfs-func` runs a real guest program that opens, seeks
to offset 6, reads and prints a real host file through `RST $08`, then probes
the sandbox from inside the guest — with a control run, `--esxdos-stub` alone, whose implicit root holds no such
file, that must not produce the content. `NXROOT-01..12` in
`esxdos_stub_test` and `NXROOT-13` in `esxdos_symlink_test` pin the implicit
root (the NEX's directory, an explicit root winning, no root without a NEX or
without the stub, read-only and writable, following an in-place and a
cold-boot load, ending at a soft reset, the kept-open NEX, a symlinked NEX);
the regression row `esxdos-nexdir-func` runs the same guest program from the
CLI with the root implicit (absolute and bare relative path), overridden, taken
from a `.zip` and absent.

**Known gaps.** Without `--esxdos-stub` or `--esxdos-stub-root` a directly
loaded program still cannot reach host files other than the kept-open NEX and
its siblings, a NEX from an archive gets no directory, and the
in-memory file still has no `F_SEEK`. `M_DOSVERSION` reports 1.94 without the
host bridge. `M_GETERR` is answered for a directly loaded NEX and with a host
root; `B`=0, which raises a BASIC error report on a Next, is not.

## RZX

RZX records a *session*, and it does so by recording inputs rather than
pictures. The file holds an embedded snapshot of the machine at the start plus,
for every frame that follows, the instruction count and every value the program
read back from an `IN`. Playing it back re-runs the original code: jnext feeds
the recorded values through the port-dispatch hook at the points the program
asks for them, so the program takes exactly the path it took when the recording
was made. The result is a very small file that reproduces a run exactly instead
of showing you a video of it — which is also why an RZX is a good bug report,
and why it only works at all if the emulator executes the same instructions in
the same order both times.

`rzx.h` holds the format, `rzx_player.*` and `rzx_recorder.*` the two
directions. The snapshot a recording embeds is an SZX on the 128K and +3
(`SzxSaver` — all eight banks and the paging ports) and an SNA on the 48K
(`SnaSaver::save()`, where the CPU view IS the machine).

**RECORDING IS REFUSED ON A NEXT** — `Emulator::rzx_refused_by_machine()`, owner
decision 2026-09-26, and the derivation with its measurements lives at
that definition. In short, an RZX holds a classic-Spectrum snapshot AND a
per-frame log of IN VALUES WITHOUT THE PORTS THEY CAME FROM, and a Next fails
both halves. The snapshot: none of SNA, SZX or Z80 describes a Next, so a 48K SNA
of one — which jnext embedded until this change — holds no NextREGs, Layer 2,
tilemap, sprites or Copper, and a recording replayed correctly only when the
program happened to redraw its display every frame. The log: because it stores
values and not ports, the snapshot and the log must agree on the guest's exact
sequence of port reads, and nothing can detect it when they do not. Embedding a
`.jns` — the one format that CAN represent a Next — was built and measured
against that: the replayed guest made two reads the recording never captured
(0x00E3, 0x243B), every value was consumed two positions early, and the guest
wedged in a HALT with IFF1 clear.

**Two facts from that experiment are worth keeping, because nothing in the tree
demonstrates them any more.** First, a `.jns` restore is faithful enough to RUN
and not bit-exact enough to REPLAY: at the first `run_frame` the CPU state
matched the recording exactly and the same snapshot animates correctly under
`--load`, yet from that identical PC the first port read differed. Do not assume
`.jns` is replay-grade. Second, the DMA was outside the log: `dma_.read_io` was
wired to `port_.read()`, which has no RZX hook, so a DMA port read was neither
recorded nor replayed. It now goes through `PortDispatch::guest_read()`, the
RZX-aware read the CPU's `IN` also takes (`in()` forwards to it). `read()` stays
hook-free on purpose: it is also every tool's read — the debugger's `port_in()`
— and a tool's read is not input. `port_in()` is refused (`RefusedRzx`) while an
RZX records or plays, as `port_out()` is: it dispatches the live handler, and a
port read's side effects (a UART RX pop, the SPI shift, a Multiface strobe) are
a change to the machine no recording can carry. On the playback branch
`guest_read()` still raises the I/O watchpoint and latches the CAP-EVT `Port`
event, with the replayed value, for the CPU's read and the DMA's alike. The DMA keeps its own timing; the CPU's bus
cycle (`fuse_z80_readport()`) is around `in()`, not in `guest_read()`.

Replay then agrees with the recording only while the DMA makes the same reads in
the same order, and it does, given the same machine: whether a slot is a DMA
burst or a CPU instruction (`step_one_instruction()`), how many bytes a burst
moves (`Dma::execute_burst()`: block length, prescaler, `dma_delay`, the bus
handshake) and which port each read hits are all functions of emulated state,
which the replay rebuilds from the snapshot and the logged values. jnext's
player delimits frames by emulator frame, not by the fetch counter, and the
counter counts only CPU instructions, so DMA reads land in the frame they
happened in on both sides. The gap is the snapshot: SNA and SZX hold no DMA
registers and no NextREGs, and playback's `init()` resets the DMA. A transfer
programmed before the recording started therefore replays from a reset DMA and
goes out of step — documented for users in the RZX section of the user guide.
`rzx-dma-func` (fixture `demo/rzx_dma_demo`) and `dma_test` GH283-01..12 pin it.

Playing a Next recording an older jnext wrote is NOT refused: `load_rzx()` warns,
names what the embedded snapshot cannot restore, and plays. The file is a fait
accompli and there is something to see — a program living in the 48K view replays
correctly, which is why this went unnoticed.

A command-line recording starts once the `--load`/`--inject` is in the
machine (`emulator_start_rzx_record_when_loaded()`), so that snapshot is the
loaded program. The tape ROM traps stand down while RZX records or plays —
see the trap block in `run_frame()` — and a fast-load tape already attached is
switched to real-time loading (`Emulator::rzx_suspend_tape_traps()`). On playback the embedded snapshot — SNA, SZX or Z80 — is parsed straight
from the file's bytes by `Emulator::load_snapshot_from_memory()`, using the
`load_from_buffer()` entry each of those loaders has beside its file-path
`load()`; nothing is written to a temporary file. Every way of starting a
playback reaches `load_rzx()` on a freshly initialised machine whose
`EmulatorConfig::load_file` is the recording — `--rzx-play` sets it as
`--load` does, and the GUI's Play RZX item goes through
`MainWindow::handle_load_path()` and the frontend cold boot like File > Load NEX File… —
because that field changes the machine `init()` builds (on the Next it decides
the boot-ROM overlay), and so how the recording replays. Any other snapshot type fails
the load: input replayed against a machine it was not recorded on reproduces
nothing.

For the same reason a playback builds the machine the recording was made on.
The recorder names it in the RZX creator block's custom data
(`rzx::set_recorded_machine()`, `machine=48k` — a `--machine` value), because
the snapshot cannot always: an older Next recording embeds a 48K SNA, which
names no machine. `rzx::recorded_machine()`
reads that marker first and otherwise judges a recording by its snapshot
(`snapshot_machine()`, the same single table the snapshot loaders use: SNA size,
SZX machine ID, `.z80` version and hardware mode); a pre-marker jnext recording with an SNA names no machine.
`emulator_boot_machine()` turns that into the machine a boot builds, and every
boot that plays a recording asks it: `main.cpp` for the command line (unless
`--machine` was given explicitly — `load_rzx()` then warns on a mismatch) and
`emulator_cold_boot()` for every cold boot, which is the GUI's route. The
shared cold-boot driver hands the booted type back to the frontend
(`ColdBootHooks::keep_machine`), so the recording's machine stays selected for
later boots, a hard reset included, and `MainWindow::set_emulator()` shows it.

A recording cannot replay a reset the host performs, so none is ever carried
across one. The power-on cold boot, the host's F4 soft reset and starting a
playback all go through `Emulator::end_rzx_at_reset()`, which **writes** the
running recording and ends it there, with a warning — the choice FUSE makes
on a menu reset or on opening a file. (A reset the program asks for itself,
through NR 0x02, replays like any other instruction and ends nothing.) jnext's
reader and writer handle one snapshot and one input sequence per file, so
continuing across the reset with a second snapshot block — which the RZX format
allows — is not an option they offer. A file from elsewhere that does continue
from a second snapshot (FUSE writes one for an inserted snapshot) is played up
to it: `rzx::parse()` stops there and counts the rest in
`RzxRecording::later_snapshots`, and `load_rzx()` warns.

## POK trainers

A `.pok` file (the World of Spectrum format: `N` name, `M`/`Z` pokes of
`bank address value original`, `Y` end) is a list of cheats for one game. It is
the one input here that is not loaded into a fresh machine: it edits the machine
that is running, so it is written as a **client of the debugger backend**
(`jnext::pok`, `src/platform/pok_trainers.*`, namespace `jnext::pok`) and holds no
`Emulator*`. Every read is `Debugger::peek` and every write is
`Debugger::poke(CLIENT_NONE, MemSpace::page(p), ...)`, which is what gives the
trainers, with no code of their own, the RZX refusal (a recording would diverge),
the rewind wall (`note_mutation()`: Step Back across a trainer is refused, as for
any debugger edit), the beam-replay logging of a page store (`log_page_store()`)
and a `MUTATE` line per byte. A second write path (a direct `Mmu` or `Ram` store)
would lose each of those; do not add one.

The module has no Qt, so `pok_trainers_test` runs in `make unit-test`,
`unit-test-sdl` and `unit-test-win`. The Qt side is `gui/pok_dialog.*` (a view
of a `Session`) and `MainWindow::open_pok_file()`, the seam both Machine ▸ POK
Trainers… and File ▸ Load of a `.pok` end in; `pok_dialog_test` drives the real
menu action, file picker, dialog and value prompt. `--load x.pok` keeps its
"unsupported file extension" refusal: a `.pok` is not a program. The runs that
have no window (headless, and the SDL-only window) take one through two options,
`--delayed-pok-frames N FILE` and `--pok-trainers LIST` (below); a script
(`set mem[a]`, `set phys[p, o]`, `save_snapshot`) still does what the options do
not, and the recipe is in the user guide (5.11).

**From the command line.** Two rows in `cli_options.h`, not one, because the
table's arity is at most 2 (CLI-TBL-03) and because "when, and which file" and
"which trainers" are different things; `main.cpp` refuses either without the
other, or either twice. The parse arms only store. Below the loop `main()`
reads and checks everything that can be checked before the machine exists, so a
typo in a CI script fails at once with status 1: `parse_picks()` turns the list
(`1,3=9,7`: a trainer number from 1, optionally `=VALUE`) into `Pick`s,
`make_cli_request()` loads the file and checks the picks against it (the trainer
exists and is valid, a value is given exactly for a trainer that leaves one
open) into a `CliRequest`. The Qt window has the dialog, so `main()` refuses the
options there (`#ifdef ENABLE_QT_UI`, not headless). `configure_and_run` hands
the request to `HeadlessApp::set_delayed_pok()` or `SdlApp::set_delayed_pok()`;
`QtApp` has none, and `if constexpr` leaves the call out of its instantiation.

Each of the two loops holds a `jnext::pok::CliJob`: the request and a
`cli::Delay::frames(N)`. `poll()` runs once per tick, after that tick's `--load`,
`--inject` and `--rzx-record` handling and before its frame, so `--load x.sna`
with N = 0 applies the trainers right after the snapshot is in; otherwise they go
in on the poll after N frames have run. When due it calls `run_cli_request()`: a fresh `Session` over
the loop owner's debugger backend (the same write path, so the same RZX refusal,
rewind wall and `MUTATE` lines), `apply()` for each pick in the order written,
stopping at the first refusal with the trainer's number and name in the reason;
a trainer that `state()` already reports as found in memory is logged and left.
A refusal makes `poll()` return false, which the loop turns into
`exit_code_ = 1`, and a job still pending when the automatic exit fires is
listed in `auto_exit_finds_no_deferred_work()`, so neither can end in a quiet
exit 0. Nothing is removed from here: a run is one-shot. The rows are POK-60..64
(the list, the request, the run, the refusal, the job's counting) and the
regression row `delayed-pok-func`, which reads the trainers back from a `.scr`
(the ULA screen memory, byte for byte) in both loops, with the controls that a
frame earlier or later flips, the `--load` order, the banked line, the usage
errors and the Qt refusal.

**Where a poke lands.** Only 0xC000-0xFFFF is banked. Port 0x7FFD writes MMU6
and MMU7 and nothing else (`zxnext.vhd:4679-4680`; MMU2-5 keep pages 0A 0B 04 05,
`zxnext.vhd:4613-4616`), so a Multiface-level POKE with a bank number can only reach that
bank at 0xC000 and above. A banked poke (bank 0-7) at address ≥ 0xC000 is NR page
`2*bank + ((address >> 13) & 1)`, offset `address & 0x1FFF`, whatever is paged in
(a 48K only has bank 0 there: port 0x7FFD is not decoded, NR 0x82 = 0xC0). Every
other poke (bank 8-15, "ignore the bank", or an address below 0xC000) is the RAM
page `Debugger::mmu_slots()` reports for the address when the trainer is applied,
not `poke(Cpu)`, which would follow a Layer 2 write-over mapping that reads do not.
Fuse and ZEsarUX index `RAM[bank][address & 0x3FFF]` for every address; that
differs from this only for a banked line below 0xC000, a few lines in thousands
of real files, all in trainers that also poke the banked window, and it is not
the author's reading. On the real 128K Starglider (loaded from its tape, snapshot
at the title), "Infinite Missiles (Bank#0)" is `M 0 44796 2 0` / `Z 0 60367 0 0`.
The second line lands in bank 0, on the `DEC A` that counts the missile counter
down (it becomes a NOP). The first is the CPU address 0xAEFC (bank 2), the operand
of the `LD A,1` that resets the same counter; read as byte 0x2EFC of bank 0, as
Fuse and ZEsarUX read it, it changes an unrelated byte of bank 0 instead and the
reset stays 1 (a bank diff of two snapshots, with and without the trainer, shows
exactly those two bytes).
The decision, the evidence and what would reopen it are in
`doc/analysis/POK-BANKED-POKES-BELOW-C000.md`.

**Undo and state.** `Session::apply` resolves every poke to a location, reads
every original **before** writing anything (so a refusal leaves memory untouched
and a trainer that pokes one address twice restores the byte from before the
trainer), writes the last value of each location, and keeps `{location, original,
final}` per trainer. `remove` writes those originals back to those locations,
whatever is paged in by then. `state()` is **derived from memory, never stored**:
Applied needs a record whose bytes all still hold; AppliedFound is a trainer with
no value left open whose bytes are all in memory with no record (removable only
if every poke gives a non-zero `original`). A record that stops verifying is kept,
because removing an overlapping trainer can make it true again. When the program
has overwritten part of a trainer it reads Not applied and Remove is refused, so
Apply is the way on; it replaces the record, but a location that still holds what
the older record wrote keeps the older record's `original` (matched by page and
offset), because that byte is still our poke, and a location the program changed
takes the program's byte. Without that, Remove would leave the poke in place for
good. A program put in through the backend, which never reaches `set_emulator()`,
drops them too: the `Session` compares `Debugger::program_loads()` and forgets the
records when it moved (POK-65..67, once per move, for every trainer). The counter moves
for a ZRCP `smartload` (`Debugger::load()`, whether the loader succeeded or not), a ZRCP
`load-binary` that landed a byte, and a NEW DZRP or GDB session (`note_program_replaced()`
from `cmd_init` and the GDB `on_connect`: neither protocol has a load verb, the program
arrives as memory writes after the connection; DZRP-LOAD-01, GDB-SES-08, ZRCP-LOAD-06).
Plain memory writes into a session already open (CMD_WRITE_MEM/BANK, `M`/`X`,
`write-memory`) do not move it, so the records survive those.
`forget_applied()` drops them for the other routes: `MainWindow::set_emulator()` calls
it, and `QtApp` calls `set_emulator()` after every machine rebuild
(`boot_machine()`'s `rewire_host` hook), which covers menu load, Quick Load,
Power Reset, a guest NR 0x02 reset and a machine-type change.

**File > Load.** `handle_load_path()` sends a `.pok` to `open_pok_file()` before
any cold boot. The same function now also refuses, before the cold boot, a file
that would route to the NEX loader (a `.nex`, or an extension nothing owns) and
that `NexLoader::load()` would refuse anyway (`NexLoader::preboot_check()`): before,
the session was reset and then the load failed. That is a file without a complete
512-byte header, or one whose version is above what the loader takes (V1.3). The
first four bytes are not checked for a `.nex`, because the NEXLOAD that NextZXOS
ships never reads them; a file with an extension nothing owns must still start
with `Next`, since nothing on the Next would run NEXLOAD on it. The reason follows
the case: a `.nex` is "not a NEX file" (or names its too-new version), and only an
extension nothing owns is told the list of formats and where a `.pok` goes.

The suites: `pok_trainers_test` (POK-01..25 and POK-60 the parser, the list and
`load_pok_file`, POK-30..57 and POK-61..64 the session and the command-line
request, each bank-to-page row citing `zxnext.vhd` or the other emulators'
indexing and asserting bytes the test placed itself; the rows that sweep a
trainer's locations one at a time, POK-50..52, are there so that a rule meant for
every location cannot pass by checking the first) and `pok_dialog_test`
(PKD-01..17); File > Load's refusal is `preferences_apply_test` PA-24e/f/g.

## ZIP archives

`game.tap.zip` loads by being turned into **an extracted file with the
member's own extension at the two places a user names a program**: the
command-line fold in `main.cpp` (right after the bare filename becomes
`load_file`, before the RZX checks) and `MainWindow::handle_load_path()`. Every
decision below that, from the extension tables to the warm start, the RZX and
snapshot rules, the V1.3 gate, `Debugger::load_program_sidecars` and the NEX
loader that keeps its file open (`ExtendedNexHost::reopen()`, `run X.nex`
siblings resolved beside it), then sees an ordinary path and is unchanged.
Loading from memory per format was rejected: nine loader APIs, and a NEX needs a
path anyway.

**Two readers, on purpose.** `save/zip_archive.*` is the `.jns` container: it
accepts only the subset its own writer emits (flag 0, no extra field, no data
descriptor, lower-case grammar paths) and must stay that strict, because two
readers disagreeing about the bytes is the failure it exists to avoid.
Real archives break every one of those rules (Info-ZIP: flag 0x0002, a 24-byte
extra field on every entry, directory entries; streaming writers: flag 0x0008
and zero sizes in the local header), so `save/zip_interchange.*` is a separate
read-only reader: sizes and CRC from the CENTRAL directory, the data offset from
the LOCAL header's own name and extra lengths, stored and deflate only, and a
refusal naming each of: not an archive, ZIP64, multi-disk, a damaged directory
(archive level), encryption, another method, a declared size over 256 MiB
(checked before anything is allocated), a CRC mismatch (member level). The only
code the two share is `zip::inflate_exact()`; the EOCD and central-directory
walks are not shared, because a shared walk has to be the weaker of the two.
`ZIPI-25` pins that the strict reader still refuses an Info-ZIP archive.

`core/program_archive.*` is the layer on top. `is_program_ext()` is the ONE table
of loadable extensions and `emulator_load_routes_to_nex()` is defined over it, so
they cannot drift. `is_archive_path()` is false for a program extension or
`.pok` (a `.jns` IS a zip), true for any `.zip`, and for anything else true when
the file starts `PK\3\4` or `PK\5\6`. `ProgramArchive` lists the members that
are programs (not directories, `__MACOSX/` or `._` AppleDouble junk), refuses two
with one name, and extracts to `<config-dir>/archive-load/<process>/<n>/<basename>`
after refusing an absolute, drive-lettered or `..` name (splitting on both `/` and
`\`, APPNOTE 4.4.17) and sanitising the basename. Several programs are refused
on the command line (listed) and asked for in the window (`QInputDialog`;
refused with the list when unattended, and the choice mapped back by INDEX, never
by re-encoding the text). Duplicate names are found with a hash set (a `find()` per
member was quadratic: 12 s for 65534 entries). A member name is untrusted bytes:
every message that carries one goes through `display_name()`, which escapes C0, DEL,
C1 and anything outside well-formed UTF-8 as `\xNN`, so no consumer can print an
escape sequence. An archive file over 256 MiB is refused too, before it is read. `extraction_name()` also prefixes `_` to a Windows device name (`CON.TAP`, `NUL.Z80`, `COM1.NEX`), on every OS, because Windows 10 refuses to create those files.

**NextBASIC and tapes with companions.** A `.bas` is not in `is_program_ext()`: only NextZXOS
starts a NextBASIC program, so the loaders refuse it with ONE text, `nextbasic_refusal()`,
used by the command line (`main.cpp`, before the machine starts, exit 1) and by
`MainWindow::handle_program_path()`. An archive with no program but with `.bas` members
gets the same route from `ProgramArchive::no_program_why()` (at most 3 names, then
"and N more"; `choose()` and the window's refusal both read it). A tape (`.tap`,
`.tzx`, `.wav`) that `choose()` picked from an archive whose folder (its level and
below, junk ignored) holds other files loads as before, and
`ProgramArchive::companion_notice()` says so once: on the log (`main.cpp`) and in the
status bar (`handle_load_path()`); it counts the files in one pass and names 3. A
NEX with data keeps its served directory and gets no notice. The texts point at the
SD card file manager and `--sdcard-file-add` and at the NextZXOS Browser, and offer to
copy nothing: **a load never writes to the user's card**, so no load path calls the
card-writing code (`sdcard_file_add`). The browser build refuses a `.bas` and a
non-NEX archive with its own page text before these are reached.

**A NEX with its data files.** `ProgramArchive::choose()` is the one rule for
which program an archive loads (the command line, the browser and, before its
picker, the window): exactly one program; or exactly one `.nex` whose every
other program lies in a subdirectory strictly below the NEX's own directory in
the archive; else `several_why()`. `has_data_files()` is true for a `.nex` whose
directory (its level and below, junk ignored) holds another file, and
`extract_program()` then extracts that directory, tree preserved, into one slot
with the NEX directly in it, instead of the one file `extract()` writes (a
NEX alone gets `extract()`, so it is served no directory, as before). It checks
everything before it writes anything: `unsafe_name()` over EVERY member of the
archive (one hostile name anywhere refuses it), each component sanitised as
`extraction_name()` sanitises a basename, a component ending in a dot or space,
a relative path over `EsxdosHostFs::kMaxPath`, two paths equal ignoring ASCII
case, a file that is another's directory, and the declared sizes summing over `kMaxDirectoryBytes`
(checked against the central directory, before a member is read). A directory
spelled in two cases is one directory: every file is written under the first-seen
spelling of each directory prefix (`canon_dir()`), so the tree, and so the
result, is the same on a case-sensitive host and a case-insensitive one. A member that
then fails to read (CRC, encryption) removes the whole slot. A success registers the
slot, which `in_archive_directory()` matches component-wise (a sibling
`<slot>X` is not inside); `Emulator::load_nex()` asks it, and nothing else knows
the registry. The browser takes the same route: `main.cpp` and `jnext_web_load()`
accept a `.zip` only when `choose()` gives a `.nex`
(`browser_page::archive_program_allowed()`) and otherwise refuse it with the
unchanged program-format text; the slot is in MEMFS.

**Lifetime.** One `ScratchDir` per process (`process_scratch()`, a function-local
static, so it is destroyed on any return from `main()`, after the app objects and
their open NEX handle, which matters on Windows): a random directory per process,
one numbered slot per extraction (two archives both holding `GAME.TAP` never
collide, and a refused second load never removes the file the running program has
open). Process directories older than 7 days are swept on first use: leftovers
of a crash, never another instance's live session. In the window, a bundled
`.pok` (`matching_pok()`: same stem, else the only one) becomes the POK session
without showing the dialog (`start_pok_session(.., show=false)`).

The suites: `program_archive_test` (ZIPI-01..25 the reader, ZIPL-01..22 the layer, ZDIR-01..22 data archives;
fixtures from foreign writers in `test/fixtures/zip` plus archives built in code
with `test/zip_fixture.h`), `load_error_test` ZIPG-01..09 and ZIPG-18..19 (the window),
`esxdos_stub_test` NXZIP-01..09 (the served directory) and the
`zip-load-func` and `zip-data-func` regression rows.

## Media out

| What | Flag / UI | Code |
|---|---|---|
| PNG or `.SCR` screenshot | `--delayed-screenshot`, File ▸ Save Screenshot, File ▸ Quick Screenshot | `src/core/screenshot.*` |
| WAV of the mixer | `--wav-record` | `src/audio/audio_recorder.*` |
| WAV stems, one per source | `--wav-record-stems`, the Audio panel's Scopes tab | `src/debug/stem_recorder.*`, `src/audio/audio_recorder.*` |
| DAC activity CSV | `--dac-trace` | `src/audio/dac_trace_recorder.*` |
| MP4 with audio | `--record`, File ▸ Record MPEG4 Video | `src/core/video_recorder.*` |

**Two formats, and the extension is the only selector.** There is no format
flag and no format argument anywhere: `screenshot_format_for_path()` reads the
filename's last extension, and `save_screenshot()` is the single dispatch every
caller goes through — the three frontends' `--delayed-screenshot` handlers and
both GUI menu entries. Adding a third format means adding it there, once.

PNG screenshots are always written at double height — each framebuffer row is
emitted twice — so that a 640×256 frame becomes a 640×512 PNG with square
pixels and the aspect ratio a viewer expects.
`--delayed-screenshot-layers` narrows a capture by clearing layer enables in
the renderer rather than by masking the result, so the layers that remain still
follow NR 0x15 priority; see [3.3 Video](03-video.md).

`.SCR` is not a rendering at all. `Ula::screen_dump()` copies the ULA's own
storage through `fetch_vram_bank()` — the same function the pixel and attribute
fetches use — so the file is the bytes the display is reading, not a conversion
of the composited picture. Bank and layout come from the live register state
exactly as the renderer derives them: the port 0x7FFD shadow bit alone chooses
bank 5 or bank 7 (`zxnext.vhd:6649-6656`), and port 0xFF bits 2:0 choose the
window, masked back to the standard mode while shadow is on
(`zxula.vhd:191`). Standard and Timex-alt give 6912 bytes; hi-colour and
hi-res give 12288, the two 6144-byte planes the ULA fetches. Nothing else in
the machine is representable, so a Layer 2 or tilemap program captured this way
yields whatever is left in the ULA screen memory — a documented limitation of
the format, not of the dump.

`--delayed-screenshot-layers` is *refused* with a `.scr` target rather than
ignored (`src/main.cpp`), for the same reason it is refused without a
screenshot at all: an option that silently does nothing is worse than an error.

Both writers treat a failed `fclose()` as a failure. That is not defensive
noise: a screenshot is small enough to sit entirely in stdio's buffer, so on a
full disk the only write(2) happens at the close, and ignoring its result is
precisely how a truncated file gets reported as saved.

**Quick Screenshot** (File ▸ Quick Screenshot, Alt+K) is the same write with no
dialog: `auto_screenshot_path()` builds `jnext-YYYYMMDD-HHMMSS<ext>` in the
configured directory, creating it if needed and appending `-02`, `-03`… while
the name is taken. Its directory and format are separate config fields from the
Save-Screenshot dialog's remembered directory, deliberately — that one follows
the dialog around, and a no-dialog capture whose destination moves is
unfindable.

**Quick Save / Quick Load** (File ▸ Quick Save Snapshot Alt+Shift+F5, Quick Load
Snapshot Alt+Shift+F9; the same two chords in the SDL-only build) follow the same
shape for `.jns`. `src/core/quick_snapshot.*` holds the folder
(`default_quick_snapshot_dir()` = `sdcard::default_state_dir()` + `/snapshots`,
so `$JNEXT_CONFIG_DIR` and the SD image's own state-dir resolution apply — on
Windows, with no HOME, it is under `%USERPROFILE%\.jnext`: `home_dir()` tries HOME, then USERPROFILE, else `.`), the name
(`auto_timestamped_path()`, the one function `auto_screenshot_path()` also
uses) and the choice of file (`latest_quick_snapshot()`: greatest modification
time among `*.jns` regular files directly in the folder, ties to the greater
name stem so `…-02` beats the bare name; local-time names are not ordered across
a DST change, which is why the name is not the key). Quick Load goes through
`MainWindow::handle_load_path()` / `SdlApp::cold_boot()`, i.e. a full cold boot
and then `load_jns_file()`, never an in-place load. Two things make that route
safe for a `.jns`: `Emulator::probe_jns_file()` runs the pre-touch half of
`load_jns` (`check_jns()`) BEFORE the cold boot, so a file that will be refused
costs no session; and `emulator_boot_machine()` reads the `.jns` manifest's
machine the way it reads an RZX's, so the cold boot builds the snapshot's
machine and the frontend's `keep_machine` hook records it (otherwise a later
reset would boot the old machine); the command-line startup does the same through `emulator_startup_machine()`, where a `.jns` wins even over an explicit `--machine`. After ANY snapshot load the frontends' `emulator_apply_load()` calls `Keyboard::release_all_keys()`: the membrane matrix in a `.jns` records the keys the host held at save time (the Shift of the Alt+Shift+F5 chord), whose release would never arrive, so the guest starts with no key down (the matrix, the extended-key register that the arrows use, and the shift scan history; the core load keeps them, the round-trip contract: QS-28..30). Debugger-initiated loads (DZRP, ZRCP, GDB) go through `emulator_apply_load()` too, so they release held keys as well. `prune_quick_snapshots()` never deletes a symbolic link. Quick Load failures (no snapshot, unreadable newest file) are a status-bar line in Qt and a log line in SDL, never a dialog; both actions act once per key press (`QuickChordTracker`, `setAutoRepeat(false)`). `.sna`, `.szx` and `.z80` switch
machine the same way (see "Which machine a snapshot loads as" below), and
QS-25..27 pin that route. Retention: `prune_quick_snapshots()` runs after
each Quick Save and deletes only names matching `is_quick_snapshot_name()`;
the count is `EmulatorConfig::quick_snapshot_keep` (CLI) or
`AppConfigData::quick_snapshot_keep` (`[snapshot] quick_keep`, Preferences),
the CLI winning (`quick_snapshot_keep_cli`). The debugger keymap refuses
Alt+Shift+F5/F9 by name (`validate_combo`).
The SDL chord predicate is `platform/quick_snapshot_chord.h`; the Qt chords are
the two QAction shortcuts in `main_window.cpp`.
Both frontends hand the request to the key `Router` (`on_host_action()`)
instead of acting in the key callback, so a chord takes its turn behind the keys
typed before it, keys typed during or after it reach the loaded machine, and
`SdlApp::service_quick_requests()` / `QtApp::TickEffects::post_frames()` call
`action_done()` however the action ended (see the input subsystem chapter).
There is no whole-card read on this path (owner decision, 2026-10-22): a save,
probe or load reads the MBR and the BPB sector (the Tier-1 identity) and nothing
else; `.jns` has no Tier-2 `content_stamp` any more (old files carry one, it is
ignored) and no mid-transfer refusal. jnext assumes the card is as the snapshot
left it. `sd_no_digest_linux_test` (`NODIG-01..04`) pins it by bytes read.

Video recording needs **FFmpeg on the host**. jnext writes raw ARGB frames and
raw stereo PCM to temporary files during the run, so the hot loop pays no
encoding cost, and shells out once at stop, trying `libx264`, `mpeg4` and
`libopenh264` in that order. The command line is built for two dialects — POSIX
`sh` and Windows `CreateProcess` — and both are compiled everywhere, so both
stay unit-testable on any host.

## The SD card is two independent things

jnext talks to the same `.img` file in two entirely different ways, at two
different times, for two different consumers. The split looks redundant until
you notice that the two consumers want opposite things.

**`src/core/sd_rom_extractor.*` is a host-side FAT reader.** Before the
machine can start, jnext needs the ROM images that on real hardware live as
files on the card, and there is no guest yet to ask for them — so the emulator
opens the `.img` *as a filesystem* and pulls them out by path:
`/MACHINES/NEXT/48.rom`, `128.rom`, `plus3.rom`, `enNxtmmc.rom`,
`enNextMf.rom` and `enAltZX.rom`. It is read-only
and does short-name lookup only, which is all that job needs.

It finds the volume by the firmware's FatFs rules (`find_volume`/`check_fs`,
`ff.c`): a FAT boot record in sector 0 is the volume itself (a card with no
partition table, LBA 0); otherwise the four MBR entries are tried in order,
skipping a type byte or LBA of 0, and the first whose sector is a FAT boot
record wins, whatever its type byte. One leniency is kept from before: an entry
of type `0x0B`/`0x0C` is taken without the boot-record test. FAT12, FAT16 and
FAT32 are read: FAT32 layout when `BPB_FATSz16` is 0 (no cluster-count
reclassification, so under-clustered images still read), else FAT12/16 with the
sub-type by cluster count (at most 0xFF5 is FAT12, at most 0xFFF5 FAT16; more is
refused). The FAT12/16 root directory is a fixed run of sectors bounded by
`RootEntCnt`, not a cluster chain. The card identity of a snapshot or bug report
reads `BS_VolID`/`BS_VolLab` at 0x27/0x2B (FAT12/16) or 0x43/0x47 (FAT32); a
partition-less card has `partition_lba` 0. On the Next machine the firmware
loads the DivMMC and Multiface ROMs itself and NextZXOS the Alt ROM pages, so a
failed host read there is logged at info level only. The writers
(`--sdcard-file-add`, the provisioner) stay FAT32-only.

**`src/peripheral/sd_card.cpp` is emulated hardware.** Once the machine is
running, the guest wants a card, not a filesystem: NextZXOS carries its own
FAT driver and expects to do the filesystem work itself, over SPI, one 512-byte
block at a time. That class implements an SD card in SPI mode behind the
`SpiDevice` interface and serves those blocks over ports `0xE7`/`0xEB` — see
[3.6 Peripherals](06-peripherals.md). It knows nothing about FAT32.

The two never talk to each other: one serves the host at init time, the other
the guest at run time. The card is opened read-write and guest writes persist,
so booting the machine mutates the image; `--sdcard-readonly` makes the guest
see a write-protected card instead.

Provisioning is a third, separate concern. `sdcard_provisioner.*` locates or
downloads the canonical image and re-clusters a copy via `fat32_image.*`,
because the shipped 1 GB image has too few clusters to be a spec-valid FAT32
and the Next firmware's own FatFs — correctly — rejects it. The same pass
writes a default `/MACHINES/NEXT/config.ini` and doubles the distribution's
16 KB `zx81.rom` to the 32 KB the firmware boot menu loads (as
upstream tbblue did after the 24.11 release), only when it is that exact file.
That recipe is versioned (`kFixedImageRecipe`, recorded in a `.recipe` sidecar
next to the image). jnext never rebuilds an existing image because its recipe
is old: the image holds the user's own files.

The copy that becomes the fixed image is **sparse**: `default_copy_file` gives the destination the
source's length through `set_sparse_length` (`src/core/sparse_file.*`: `truncate(2)` on POSIX; on
Windows `FSCTL_SET_SPARSE` then `SetEndOfFile` on an `OPEN_EXISTING` handle, because MinGW's
`resize_file` may write the zeros, and a later create-always open would clear the sparse flag) and
writes only the 4 KiB blocks that are not all zero. The bytes are those of a full copy, so the recipe
number did not move. `sdcard::create_card` (`src/core/sdcard_create.*`, `--sdcard-create`) makes a new
empty card the same way: an exclusive create, the distribution's MBR from `fat32_make_mbr` (also what
the minimal card writes), the length, then `fat32_format_and_populate` with an empty tree and
`au_size = 0`, which lets FatFs pick the cluster size from the volume size (512 B at 64 MiB, 8 KiB at
1 GiB, 16 KiB at 2 GiB, 32 KiB from 4 GiB); every result has more than 65525 clusters or `f_mkfs`
refuses. Formatting goes through the FatFs glue, so it counts as a host write for the write generation. The SD card file manager's **New Card Image...** button goes through `sdmanager::create_card_image`, which refuses a path the machine holds before calling it.

A distribution is identified by the file name of its zip (`sn-emulator-24.11.zip`),
the basename of the effective download address. `provision_sd_card` records it in
`<fixed>.distro` and `<raw>.distro`; an image with no such sidecar predates them,
from when the address only ever named 24.11, so it is 24.11. A raw image is
reused only when its sha sidecar verifies AND its `.distro` is the current one.
When the default card exists and is of another distribution, the provisioner makes
one offer through the `UpgradeFn` seam (Qt: a box with "Upgrade (keep my files)", "Keep my card (don't ask
again)" and "Not now"; SDL: the same three buttons in a message box; no seam, as in `--headless` and
`--sdcard-file-add`: no offer, one log line). The text names both versions, says the user's files are carried
over and the old card kept as a backup. "Not now" (and closing) goes on with the card, and "don't ask again"
writes `<fixed>.distro-declined` with the current distribution, so only a later one asks again. `--sdcard-upgrade
ask|yes|fresh|no|never` makes each choice without the dialog. An explicit card, from `--sdcard` or the
Preferences path, returns before any of this and is never offered an upgrade.

An accepted upgrade runs in `<sdcard dir>/upgrade-work/` (`src/core/sdcard_upgrade.cpp`): the free space is
checked before the download, the new raw and card are made there, and when the card has a pristine base
(`carry::pristine_base_ok`: the raw exists and matches its `.sha256`, same `.distro`, a known recipe, and for
recipe 3 the volume serial) the old card is rebuilt as it was made, the user's changes (card against that
rebuild, and each overlay against the card) are carried onto the new card, and the result is verified, all
before anything of the old set is touched. The overlays carried are the command line's `--sdcard-writes` FILEs
plus the files listed in `overlays.list` that still bind to the card; each is rebuilt as `FILE.new`, bound to
the new card's final size and mtime. Without a pristine base `--sdcard-upgrade yes` is refused and `fresh`
starts a new card with nothing carried. The switch is six idempotent steps journalled by marker files
(`SWITCHING`, `sN.done`): the old set moves into `previous.new/`, the new raw takes its place with its sidecars
(a card is never in place without the raw it was made from), then the new card, each `FILE.new` replaces its FILE, `previous.new/` replaces `previous/`, the report goes into
`previous/upgrade-report.txt` and `upgrade-work/` is removed. A failure before the first step removes the work
directory and leaves the old set in use (an accepted upgrade then reports a warning); from the first step on the
only way is forward, and the next start finishes it (`upgrade::recover`). `--sdcard-download-force`, which was
asked to recover a card, still replaces atomically with `<name>.new` files and has no backup.

The backup is managed by `src/core/sdcard_backup.cpp`. `card_set_status` reads the state of the set (the card's
distribution against the one jnext downloads now, the pristine base and its reason, the backup's size and
distribution; the pristine check, which may hash the original, runs only when `check_pristine` is true, which the
File menu and Delete leave false) and `menu_state` turns it into the three File-menu entries: Upgrade (slot 0 holds the default card
and it is older), Go Back and Delete (a backup exists; Delete's label carries `size_label`). `go_back` is a swap in
four journalled steps (`go-back-work/SWAPPING`, `gN.done`): the current set and its overlays go to a scratch
directory, the backup's set comes into place and its overlays are copied back to their recorded paths, the
distribution that was left is written to `.distro-declined`, the old backup directory goes, and the scratch
directory becomes `previous/`. `recover` finishes an interrupted swap at the start of every provisioning.
`--sdcard-go-back` and `--sdcard-delete-backup` run it under the card's image lock and exit 0, 2 (no backup),
3 (failed, nothing changed) or 4 (the card is in use). In the Qt window the actions eject slot 0 through the
live card change, do their work outside the frame tick, re-bind the session's writes file over the new card,
insert the card again and hard-reset the machine. The machine is deliberately not paused: the card change is
serviced on the frame tick, and a paused session does not tick, so a paused machine would never see the eject
(it keeps running without the card between the eject and the insert, as it does after File > Eject).
`sdcard_menu_test` drives this flow with the real actions, the real confirm boxes and the tick's service stepped
by hand (SDMENU-09 to SDMENU-11).

The default location's card is locked from the first moment of a start, before crash recovery, the offer or the
upgrade run (`main.cpp` takes the card's lock and the command line's writes file); the listed overlays an upgrade
would move are locked as well, and a set another jnext has open gets no offer and no upgrade. The overlay list is
read from the writes files' headers only (`sd_write_journal::peek_file`): binding a file registers it as the
card's write target and compacts it, which a start that merely makes an offer must not do.

Two properties of FAT shaped the carry. A name that ends in a space or a dot cannot be addressed through FatFs
(it drops those from a path): such an entry is listed as not carried and what is inside it is not entered
(`Entry::unaddressable`). A name that needs a long-name entry gets a generated short name (`LONGNA~1`), and a
file really named `LONGNA~1.TXT` written after it would be opened instead of created, so the carry writes the
names that are their own short names first (`write_order`).
Recipe 3 gives each distribution's card its own FAT32 volume
serial, the first 4 bytes of the raw image's SHA-256, written into the boot sector
and its backup copy after the format.

Downloads are resumable, by one contract for every caller of
`DownloadFn` (the SD distro zip, the NextPi archive, its `.md5`, the mirror
listing). The default backends (libcurl, WinHTTP) write `<dest>.part`, beside a
resume record `<dest>.part.resume` (requested URL, validator, full size), and
rename it over `dest` only when the byte count matches the advertised total, so
`dest` exists only when complete and a transfer cut short is a failure on both
OSes. A failure or cancel keeps the partial only if it holds bytes and the
server sent a strong ETag (else Last-Modified); otherwise nothing is left. The
next call asks for the rest (`Range`, `If-Range` with the validator verbatim)
and decides before the first body byte: 206 with exactly the expected
`Content-Range` appends; 200 (range ignored or representation changed) starts
again from 0; 416 or a wrong 206 discards the partial and retries once as a
plain GET. libcurl uses `CURLOPT_RANGE` with an explicit `If-Range` header, not
`CURLOPT_RESUME_FROM_LARGE`, which turns a server's 200 into error 33 and loses
the transfer. The file names, the record format and the decision table live once
in `PartialDownload` (`sdcard_provisioner.cpp`); both backends only feed it
headers and body. Residual corruption (a server that lies about its validator) is
caught after the download: the NextPi MD5, the zip entry CRC. One classifier
(`partial_state`) names the five states of a `.part`: a Complete one (whole file,
only the final rename failed) is finished with no request and never refetched; an
Oversize or Stale one is discarded; a Resumable one is continued, appended at an
explicit 64-bit offset.

The new-version check is one more caller of `DownloadFn`, and the only one that
runs on a worker thread. `update_check::run` (`src/core/update_check.cpp`, Qt-free)
fetches GitHub's latest-release reply into a scratch file through
`default_http_download`, refuses one over 1 MiB, and reads only its `tag_name`,
which it accepts only as `[v]N.N.N`; the dialog shows the re-formatted version, never
the reply's text. `UpdateChecker` (`src/gui/update_checker.cpp`) owns the
`std::thread`, delivers the result to the GUI thread as a queued call, and on
destruction cancels through the `ProgressFn` (within a tick), joins, and lets a result
not yet delivered die with its context. `main.cpp` starts it once, after
`apply_startup_config`, in the Qt arm only (`startup.check_for_updates`). No networking
library is added for it. `$JNEXT_UPDATE_CHECK_URL` replaces the URL; the regression
library and the PGO training point it at a dead `file://` URL, so no run calls GitHub.

`provision_sd_card` wraps the SD distro zip in a retry loop: one attempt is the
`DownloadFn` call plus the extraction of the image from the zip, because the
distribution server sometimes answers with a short page that "downloads" fine and
only fails to unzip. A failed attempt (not a user cancel, nor an HTTP 4xx answer other than 408 or 429: the server refused, asking again only delays it) is repeated up to
`ProvisionOptions::retries` (3) more times, after 2, 4 and 8 s, each retry noted
on stderr and in the log (the GUI also in the dialog, which stays alive through the wait:
`SdcardGuiProvisioner::retry_wait` pumps the event loop, Cancel works, and the next
attempt gets a stall watch of its own); the last failure is the one reported. A partial kept by
a failed attempt is continued by the next one, by the contract above. The wait is
the `SleepFn` seam (`ProvisionOptions::sleep`); `$JNEXT_SDCARD_RETRY_BACKOFF_MS`
replaces the 2 s base for test processes.

A dropped network must neither freeze the window nor take minutes to be noticed. The same contract on `DownloadFn` says how both backends behave while a
transfer is under way. They call the `ProgressFn` at least every `tick_ms` (200),
whatever the network does: connecting, waiting for headers, a silent body. A
`false` from it ends the attempt within a tick (`cancelled by user`, the partial
kept by the rule above). An attempt that gets no body byte for `stall_timeout_ms`
(30 000, counted from the start of the attempt and then from the last byte) ends
with `stalled: no data received for 30 s (after X of Y bytes)`, the partial kept
the same way, and a slow transfer that is alive is never cut. The download runs on
the GUI thread, before `QtApp` exists, so the window lives exactly as often as a
backend calls `SdcardGuiProvisioner::progress`, which pumps the event loop: the
cadence is the backends' business, not a worker thread's. The rule exists once.
`StallWatch` answers "how long since the byte count last changed", `download_step`
is the per-tick decision both backends take (report, honour a cancel, test the
watch; it only records a stop with `PartialDownload::stop`, and the backend, once its
transfer is closed, settles the partial with `settle_stop`: the network is let go of
before any file work), `DownloadTimings` carries the two numbers and the WinHTTP read size (tests
pass short ones to `http_download`; `default_http_download` forwards the production
values), and the dialog uses the same watch for its notice: once 5 s
(`kStallNoticeMs`) pass with no byte its label gains `Stalled: no data received for N s`, the seconds counting up
and the note gone when bytes arrive. The dialog's watch starts when it opens, so a
slow answer to the confirm box is not a stall.

The libcurl twin runs the transfer on the multi interface: `curl_multi_perform`,
`download_step`, then `curl_multi_poll` for one tick. With the easy interface the
progress callback is frequent while data flows but slows to about one call a second
when nothing arrives (libcurl documents it; 1.00 s gaps measured through a 15 s
stall), so the window repainted at about 1 Hz through a stall and nothing named the
stall; `CURLOPT_LOW_SPEED_*` is gone because its moving average overshot (120 s set,
126 s measured) and a second mechanism would be a second message. `curl_multi_poll` needs
libcurl 7.66, which every packaged target exceeds. A `file://` URL (a test seam,
and the Flatpak build) is read inside one `curl_multi_perform` call and has no
ticks. The WinHTTP twin is asynchronous (`WINHTTP_FLAG_ASYNC`) because the contract
cannot be met synchronously: a synchronous `WinHttpReadData` blocks its thread until
data arrives or its receive timeout fires, and Microsoft documents closing a
synchronous request's handle from another thread as a race. With the cable pulled
the GUI thread sat inside that read for its 120 s, and Windows ghosted the window as
"Not Responding". In async mode the thread waits on a condition variable (with an SRW lock) for the next
completion or the next tick by the clock, and a cancel or a stall is "close the request handle and return".
The wait is not a kernel event on purpose: under wine without ntsync every kernel-object
wait goes through the single-threaded wineserver, which also delivers its timeout, so a
wineserver that does not run for T seconds delays the tick by T (a 1 s stop gave a
1.2 s tick gap, the CI failure of `PROV-STALL-08`). A condition-variable wait is a futex inside
the process under wine and a kernel wait on Windows (Vista and later, so Windows 7 is covered).
That holds only while no WinHTTP call made on that thread waits on the network.
`WinHttpReceiveResponse` may: wine 11.7 and later read the headers inside the call, in its
caller (no tick, no stall note and no cancel for the whole header wait, up to
21 s, until the server closed). Microsoft's sentence that even in async mode a function
"can operate either synchronously or asynchronously" is on `WinHttpSendRequest` and
`WinHttpQueryDataAvailable` too, and the waiting thread still calls those and
`WinHttpReadData`. What makes them safe is wine's source and measurement, not the
documentation: `SendRequest` is always queued (wine 11.0 and 11.20), and
`QueryDataAvailable` and `ReadData` complete in the caller only with data already
buffered (the reads ask for no more than was reported available). So the sequence is
"send; the receive is started from the `SENDREQUEST_COMPLETE` callback, Microsoft's
reentrant pattern; the waiting thread no longer waits for the server's answer inside a
WinHTTP call". Established: wine 11.0 and 11.20, by source and by the rows; Windows only
by inference from the documentation. The remaining gap: a `SendRequest` that completed
synchronously and delivered `SENDREQUEST_COMPLETE` on the calling thread would run the
receive on the waiting thread again; impossible under wine, unknown on Windows. The callback
returns without signalling after a successful call (`HEADERS_AVAILABLE` or
`REQUEST_ERROR` may be delivered nested inside it and set the state themselves), and the
waiting thread treats `HEADERS_AVAILABLE` as done only once that call has returned
(Microsoft: wait for the function to return and the completion callback before another
operation on the handle). Closing the handle while the callback thread is inside the call
is what the concurrency rules forbid, so a handoff under the state's SRW lock decides who closes: a
waiting thread that gives up while the receive is in flight marks the request abandoned
and the callback closes it when the call returns, otherwise the waiting thread closes it
itself; either way once, and the callback touches nothing after its own close. The
per-request state (lock and condition variable, latest completion, read buffer, the extra headers
`WinHttpSendRequest` still points at) is heap-allocated and belongs to the request
handle from the moment the status callback is installed: the callback frees it on
`WINHTTP_CALLBACK_STATUS_HANDLE_CLOSING`, the last callback a handle gets, so an
abort returns at once while WinHTTP may still be completing a read into that buffer,
and nothing touches the state after `WinHttpCloseHandle`. The callback stores atomics,
signals and starts the receive (no logging, no globals) and is declared `CALLBACK`, which
the i686 builds need. Reads are sized by `WinHttpQueryDataAvailable`, so every byte that
arrived reaches the `.part`, and a read never asks for more than the buffer holds
(`DownloadTimings::read_bytes`, 64 KiB); the receive timeout is only a backstop 30 s
behind the stall timeout.

Under wine the rows (`PROV-STALL-*`, `PIT-43`) show the tick cadence, the stall, the
cancel and the resume on the WinHTTP backend; they cannot show five things. Windows'
own hung-window detection (five seconds without a message pump) and the Qt dialog on
top of WinHTTP: the Qt suites run on Linux only, so the pump is proven there
(`SDD-01..03`) and meets the WinHTTP cadence in `progress()`, which every platform
shares. A physical cable pull (media sense, TCP retransmission, RST or ICMP): the
loopback server models "connection open, nothing arrives", which is what a receiver
sees until TCP gives up. WinHTTP's teardown of a pending asynchronous read: wine keeps
it until data, EOF, the server's close or the backstop (measured 58 s), so a row that
abandons a connection builds its own server and lets its destructor close it; the
caller's result and timing are the same, only the abandoned socket lives longer (under wine
11.7 and later this includes the header wait of an abandoned attempt: it holds wine's queue
thread until the server closes or 21 s pass). The close handoff itself is not observable:
wine keeps a request object alive while a call holds it, so closing mid-call is tolerated and
removing the handoff passes every row; it rests on Microsoft's rule and on review, and
`PROV-STALL-11` pins the user-visible half (cancel before the server has answered). The
tick's independence from the wineserver: it is measured by stopping the wineserver for a
second during `PROV-STALL-08`, not by a row, because a stalled wineserver stalls
every suite sharing the prefix. And TLS under asynchronous WinHTTP, and the read-fill semantics and error codes of real
Windows (wine fills the buffer, reports a read timeout as 10060 and never reports
more than 8 KiB available: measured over the whole provisioner suite, 8192 at most):
the rows use plain `http` on loopback, and https to the real mirrors is exercised
only by use. How much real Windows reports available is therefore not observable
here; the clamp of a read to the buffer binds under wine only because `PROV-STALL-10`
lowers `read_bytes` to 1000, and the buffer is the one limit that does not depend on
that number. The error side is pinned the same way: `PROV-STALL-09` makes a server
close without answering and a port refuse the connection, one per stage of the
asynchronous sequence, and requires the transport's own reason at once, never a
stall.

The stall-family rows time the backend's decision, not its return. The decision is the
last `ProgressFn` call it makes: a stall is decided in the step that reports and then
tests the clock, a cancel in the step whose call returned false. What follows (settling the
partial on disk, closing handles, tearing the transport down) is host work that no contract
bounds, and on a host whose file close can block for seconds under I/O load it took a minute or
more. That nothing waited on the network afterwards is checked at the loopback server, in
two ways. The backends close the transfer before settling the partial, so the server
sees the client's close within a second of the decision (`rs::Server::wait_client_close()`,
net of the process's own stalls; under wine an abandoned request keeps its socket until the
server closes it, so there that half is not observable). And its hold of the silent connection is far longer than any row (60 s, 120 s for the
production-numbers row), and `rs::Server::holds_run_out()` must still be zero when the call
returns, because a hold that ran out means the backend waited for the server. A cancel row
also requires that the false-returning call is the last one the backend made, which a
backend that merely noticed a later tick would fail. The tick-gap bound (800 ms between
consecutive calls, 1200 ms for the 30 s production-numbers row, which runs longest
and sees the most host jitter) is net of the process's own stalls: a sentinel thread (`host_stalls.h`)
wakes every 10 ms and records each wake more than 20 ms late, and the rows subtract those
spans from each gap. A process frozen by the host delays every thread alike and is excused;
a long wait the backend makes by itself does not delay the sentinel and is still caught.
`PROV-STALL-12` pins the sentinel's arithmetic and `PROV-STALL-13` the server's hold
counter and `release()`, `PROV-STALL-14` the server's observation of the client's close (the server sees only the close of a connection it is holding, so the row gives up only once the hold has begun, `holds_begun()`, which the row also checks against a raw client that withholds the end of its request) and `PROV-STALL-15` that `download_step` decides without settling.

What a failed fetch says is the callers' business, once. Every failure of
a fetch is built by `sdcard::fetch_failure(what, url, reason, next)`: `<what>:
<reason>`, then `  URL: <url>` (exactly the string handed to the `DownloadFn`, one
variable per fetch, so it can be pasted into a browser), then `  <what happens
next>` (the part is kept, nothing was kept, the download was removed); nine call
sites, two in `sdcard_provisioner.cpp` and seven in `nextpi_provisioner.cpp`, and
nothing else builds one. The backends hand up a reason in plain words and no
framing: `net_reason(kind, raw)` gives each `NetFailure` kind its one wording and
appends the backend's own code and text in parentheses, `http_status_reason(status)`
does the same for an HTTP error status (RFC 9110 section 15), and each twin defines
`transport_reason(code)` (like `http_download`), which sorts its codes into the
kinds: a `CURLcode` for libcurl, an `ERROR_WINHTTP_*` for WinHTTP, wine's
`WSAETIMEDOUT` as a timeout. So the two say the same words for the same failure.
libcurl's `CURLOPT_FAILONERROR` turns any HTTP status of 400 or more into one
generic code, so that twin reads the status off the transfer, and a 404 reads the
same as on WinHTTP (where `PartialDownload::begin` says it, through the same
function). A proxy that will not open the tunnel (its answer to `CONNECT` is not a
2xx) leaves the transfer with no response status at all, so that twin also reads
`CURLINFO_HTTP_CONNECTCODE` and says `could not connect to the server (the proxy
answered HTTP 403 to the connection request)`, whatever code libcurl gave the
failure (8.18: 22 for a 4xx or 5xx, 56 for a 3xx). WinHTTP takes its proxy from the
machine's settings, never from the environment, so the case exists only on libcurl.
libcurl also gives its codes 1 and 3 (unsupported protocol, malformed URL) to a reply
it cannot use after connecting (not HTTP, or a redirect to a scheme or URL it cannot
follow); only with no connection made (`CURLINFO_NUM_CONNECTS` 0) is that the
address's fault, so only then is it worded as one. The stall reason, `cancelled by
user` and the other reasons that were already plain are unchanged, as are the
declared residuals (`curl_easy_init failed`, which the user cannot act on).
`PROV-REASON-01..05` pin the wordings, `04` on both transports (it fails on both
with the old text) and `05` the transport's own code for an address it cannot use;
`PROV-REASON-06` and `07` put a refusing proxy, and a server whose reply libcurl
cannot use, in front of the real libcurl backend, which is why they live in the
POSIX-only sibling suite `sdcard_provisioner_posix_test`; `PROV-MSG-*` and
`PIT-44..50` the messages, `PROV-SANDBOX-02` and `PROV-STALL-09` moved to the new
text with their invariants intact.

Where the message goes. `main.cpp` logs a failed SD-card provisioning in every
frontend (headless and the SDL-only build printed it to stderr and nowhere else) and
shows it in a dialog in the Qt GUI; a failed NextPi start is reported in a dialog
in the Qt GUI whether it came from Preferences (jnext starts without it) or from
`--nextpi` (it also prints to stderr and exits 1); and the warning that `latest`
could not read the mirror's list is a dialog too, not only a log line. A declined
release change is the user's own answer and is logged, not a warning.
`SdcardGuiProvisioner::warn` shows a `QMessageBox` built by `warning_box`, whose
text is selectable by mouse whatever the widget style (the "Windows" style's
default is links only, so the address could not be copied). On the offscreen
platform nothing is shown (nobody could dismiss it); the title and the text go to
the `platform` logger at debug level, and that line is what `sdcard-download-fail-func`
and `nextpi-func` facts 10-12 read of a dialog.

The short fetches. The NextPi release list of `latest` and the two `.md5` fetches
are tiny, so they passed no `ProgressFn`, and on a dead network the window showed
nothing for the 30 s the backend waits. `ShortFetchFn` (`nextpi::ProvisionOptions::
short_fetch`) wraps exactly those three, with a label and the address each, and hands
the fetch the `ProgressFn` it should give the `DownloadFn`; the archive download is
not wrapped and keeps `opts.progress` (`PIT-51`). The Qt build's `SdcardGuiProvisioner::short_fetch`
pumps the event loop on every call, shows nothing for the first
`kShortFetchShowMs` (1000 ms, so a quick fetch does not flash a dialog), and then
shows the same dialog as the archive, built and refreshed by the same code (title,
empty bar, `Stalled` notice from 5 s, Cancel); it is gone when the fetch returns.
Its Cancel ends that fetch only: the `cancelled_` latch of `progress()` is not
touched, so the archive download that follows is not aborted. All of it counts on
the helper's `now_()`, so `SDD-06..08` run on a clock the test owns, and `SDD-09`
runs the whole thing through the real backend and a silent server on the production
clock. `nextpi-func` fact 12 shows it in the real binary against a mirror that
answers after 3 s.

The console. The frontends with no dialog (`--headless`, the SDL-only build) say the
same things as text, on stderr and in the log, in the dialog's words. One
class decides: `sdcard::ConsoleWait` is made for one transfer and ticked by its
`ProgressFn`, which the backends call at least every 200 ms whatever the network does.
When no byte has arrived for `kStallNoticeMs` (5 s) it says `stall_note()`, the
dialog's own text, once, on a line of its own on stderr and as a warning in the log,
and again if bytes come and a new stall begins. With a `slow_line` it also says that
line once, as information, when the transfer has gone on for `kShortFetchShowMs`; a
quicker transfer says nothing at all. The limit is the dialog's, defined once in the
core. A `ConsoleWait` counts from its first tick, not from its construction: the
prompt before a download can sit open for minutes. `nextpi::CliShortFetch` is the
console's `ShortFetchFn`: one `ConsoleWait` per fetch, its line `<label> <address>`,
logged on the `uart` logger like the rest of the module. `sdcard::CliProgress` is the
terminal's progress display of a download, the `\rDownloading ...  45%` line that
`cli_progress` and the NextPi twin drew, now one class with the heading and the
no-length rule as arguments (the SD-card image counts MiB, NextPi says nothing) and
the stall note, which starts a new line when a progress line was left unfinished.
`make_cli_progress()` makes the SD-card image's and `nextpi::make_cli_progress()`
NextPi's; `main.cpp` wires them, and `CliShortFetch`, where there is no dialog. The
clock, the stream and the log's copy are parameters, so `PROV-CON-01..11` and
`PIT-52..56` run all of it on a fake clock and read the stream back as a file; the
real binary is shown by `sdcard-download-fail-func` fact 5 (both frontends without
a dialog, each with its own wiring in `main.cpp`) and `nextpi-func` fact 13, against
a server that answers after 8 s. What no row can show is the NextPi archive's own
display being wired in `main.cpp`: its download needs 22 GB free, which the
regression suite cannot assume, so that one assignment is covered only by the
classes it uses.

### The SD card's write journal

`--sdcard-writes FILE` keeps the guest's writes out of the image. `src/peripheral/sd_write_journal.*`
holds a copy-on-write journal: `SdCardDevice` opens the image `ios::in` only, answers CMD24 by
appending the block to the journal, and answers CMD17/CMD18 from the journal when it holds the
sector, from the image when it does not. The card still presents as writable (the
write-protect path is `--sdcard-readonly`, which excludes the flag). `main()` binds the journal
after the card is resolved and any browser zip is extracted, so the identity is the card that
will be mounted, and `--sdcard-writes-reset` discards the journal there, before any mount.

**One journal per image, process-wide.** The warm-start recorder is a second `Emulator`, a cold
boot a third, and `change_sd_card` can mount the image again, so the writes cannot belong to a
device. `sd_write_journal::bind()` registers the journal under the image's canonical path;
`SdCardDevice::mount()` asks `for_image()` and, for a bound image, runs in journal mode. Any
other image mounts as before, so a live SD change to an unbound card writes that card.

**The file.** All integers are little-endian.

| offset | size | field |
|---|---|---|
| 0 | 8 | magic `JNEXTSDW` |
| 8 | 4 | format version, 1 |
| 12 | 4 | record payload size, 512 |
| 16 | 8 | image size in bytes |
| 24 | 8 | image mtime, raw `file_clock` ticks (0 when bound by digest) |
| 32 | 32 | image SHA-256 (all zero: bound by size and mtime) |
| 64 | records | in commit order, each a sector record or a kept-file record (below); a later record supersedes an earlier one of the same sector, or an earlier kept-file record |

A **sector record** is 516 bytes: the sector number (u32, always below `0xFFFFFFFF`) and its 512
bytes. A **kept-file record** holds the file the esxDOS stand-in keeps:

| offset in the record | size | field |
|---|---|---|
| 0 | 4 | `0xFFFFFFFF`, where a sector record has its sector number |
| 4 | 4 | L, the count of bytes after this field |
| 8 | 2 | n, the length of the file name |
| 10 | n | the file name, as the guest spelled it |
| 10 + n | L - 2 - n | the file's bytes |

There is one kept file per journal (the stand-in keeps one file), so a later record replaces an
earlier one whatever its name. A bind refuses a complete kept-file record whose L is below 2 or
whose n exceeds L - 2 as "not a jnext SD-writes file" (the reset flag discards such a file, as it does any file with a journal's header), and drops a trailing record that runs past
the end of the file like a partial sector record. Compaction writes the sector records in
ascending order, then the kept-file record. A card of 2^32 sectors (2 TiB) or more is refused at
bind, so that no sector number can be the marker. The kept file is not card state:
`empty()` and `for_each_sorted()` mean sectors only, and the warm-start key below never sees it.

The header is the binding. The image identity follows the warm-start key's own rule: the
`--sdcard-sha256` digest when one is given for that path, else size and mtime. A journal made for
another image, or a file with another magic or version, is refused with a message (the
refusal for a foreign image names `--sdcard-writes-reset`; a file that is not a journal is never
removed, with or without reset). At bind a trailing partial record (an interrupted append) is
dropped, and a file with superseded records is rewritten compacted and sorted. The file and its
header are created at the first commit; a commit that fails on the host answers the guest with
the write-error token and truncates the file back to its last whole record.
`test/00regression/sdcard-writes-apply.py` reads the same table independently and is what the
regression row uses to lay a journal over a copy of the image (it skips the kept-file record);
`test/00regression/sdcard-writes-files.py` reads the kept-file records.

**The warm-start key follows the journal.** NextZXOS keeps FAT and directory state in RAM, so a
recording made on the pristine card, restored over one that holds writes, can make a later save
corrupt the card. With a non-empty journal the key's digest field (header offset 40) is
`SHA-256(base || J)`: `base` is the image's own digest (all zero on the desktop size and mtime
key) and `J` is the SHA-256 over every journaled sector, ascending, as sector (u32) and bytes. An
empty journal leaves the key as it was. In journal mode the key is exact, because the image
is never written and the journal is read live after the recording: `Emulator::
prepare_warm_start` therefore treats the card as neither stale nor uncacheable, where
`--sdcard-sha256` alone must (the digest describes the file only until jnext writes to it).
Readers that go to the image directly (the ROM extractor, the card identity a `.jns` snapshot
records) do not see the journal.

**`--sdcard-file-add` writes through the journal.** The file-add engine (`MountedCard::mount()` in
`src/core/sdcard_file_add.cpp`) mounts the image through FatFs, so it cannot reach `SdCardDevice`.
Instead `fatfs_glue::attach()` takes an optional journal and the glue runs in journal mode: the
image is opened `ios::in` only, `disk_read` overlays the journal's sectors on what it read, and
`disk_write` commits each sector to the journal, whose sector numbers are absolute card sectors
(the glue adds the partition's start LBA). `MountedCard::mount()` takes the journal from
`for_image()` like `SdCardDevice::mount()`, so a bound image is always written through its
journal; the SD-card provisioner passes none and still writes its image. FatFs is the only writer
in both modes, and it is deterministic (`get_fattime()` in `src/core/fat_time.cpp` answers FatFs's
fixed 2025-06-01 unless a `FatTimeScope` is open; the copy opens one around the calls that create or
close an entry, with the HOST item's time, never the clock, so the same host files give the same
bytes and every other FatFs user, the provisioner included, writes what it always wrote), so the journal laid over a pristine card equals the card an image-mode add makes.
A copied file or folder takes its host modification time in both the modified and created
fields, and a folder's own "." entry too; a folder made on the way to the destination takes the copied item's
time; a folder already on the card is not touched; New Folder and the folders an import makes
take the current time. `fat_timestamp()` (`src/core/fat_time.cpp`, shared with the esxDOS host
file system) packs local time and clamps a whole stamp outside 1980..2107 as the Linux vfat
driver does. The partition geometry is read from the raw image, so
`mount()` refuses with `ImageUnusable` when the journal holds sector 0 or the partition's boot
sector: the card the machine sees would differ from the one the copy is laid out for. The write
failure messages name the journal file (`MountedCard::target`), not the image. A forced
replace of a file reuses its clusters (FatFs's `f_open` reuses the cluster hole), so the next
`bind()` compacts the superseded records and the file does not grow.

**Taking files off the card: `--sdcard-file-extract`.** `extract_from_image()` in
`src/core/sdcard_file_extract.cpp` is the opposite of file-add and the one rescue command that is not
limited to the first FAT32-LBA partition. Which volume to mount is the ROM extractor's own decision,
exported as `find_sd_fat_volume()` in `src/core/sd_rom_extractor.cpp` (the firmware's `find_volume` rules:
FAT12/16/32, any non-zero partition type over a FAT boot record, or no partition table, plus the
512-byte-sector and fits-in-the-file checks), so the two readers cannot disagree about a card. The
volume is then mounted through FatFs with `fatfs_glue::attach(..., journal, /*read_only=*/true)`: the
image is opened read-only and the card's writes file, when bound, is laid over it, so the extraction
sees what a run with the same options would boot and writes nothing: the engine never writes the image or the writes file (at the command line `bind_card_writes()` runs first and, as for any run given a writes file, may compact it). A journal that holds
sector 0 or the volume's boot sector is refused, as in file-add. An under-clustered FAT32 volume,
which parses but which FatFs (like the firmware) will not mount, is refused with the re-cluster hint.
It runs in two passes: the first resolves the path (`f_stat` of each prefix, then a listing of the
parent for the stored spelling, because `f_stat` returns the short name when the short name matched),
walks the subtree's directories and builds the whole plan; the second creates and streams. Every
structural refusal happens in the first, and a failure in the second removes the one top-level entry the
run created (an existing local name is refused up front with `symlink_status`, so it is always new).
The host names are `carry::escape_name(name, true)`, the same function the export uses. An entry FatFs
cannot open by its long name (a trailing dot or space, a control byte, a character FAT forbids in a path)
is opened by its 8.3 alias. The guards against a damaged card are the set of start clusters of the
directories read (a directory that points at itself, its parent or the root is reached a second time,
which is refused, so the walk terminates) and a
per-directory set of host names folded to upper case (two entries a case-insensitive host could not tell
apart). `main()` counts the verb with the others (one per run, `headless`, a terminal command for
`startup_report::classify()`), and the card lock returns 5 for it like the other verbs.

**Working on the files of a card: the card operations.** The SD card file manager needs what the two
engines above do not do: look at one directory, rename, make a directory, remove a tree.
`src/core/sdcard_card_ops.cpp` (namespace `sdcard::cardops`) holds `probe()`, `list_dir()`, `stat()`,
`rename()`, `make_dir()` and `remove()`. They follow the engines' pattern: every call attaches the image
to FatFs drive 0, works, flushes when it modified something (`f_syncvol()` before the unmount, only then),
then unmounts and detaches. FatFs keeps global state per drive and is not reentrant, so no call may hold
the drive while another engine runs; a listing is one mount per directory, which is why the manager does
not use `carry::Volume` (it walks the whole tree each time it opens). Reads mount read-only with the
card's writes file laid over the image, as extract does. A write needs a card jnext can write: the
volume `find_sd_fat_volume()` finds must be the same (start sector and size) as the first FAT32-LBA
partition `read_partition_geometry()` finds, which is the volume `add_to_image()` writes. Any other card
(FAT12/16, no partition table, a second partition) is listed and shown read-only, and every write on it
is refused with `DestInvalid` before the card is opened for writing. With a writes file bound a change
goes into it and the image stays byte-identical, as for file-add. A path is '/'-separated `open_name`s: the
spelling FatFs resolves to THAT entry: the long name, or the 8.3 alias. A name does not identify an entry.
FatFs takes the first entry in directory order whose long name or 8.3 name matches, comparing in Unicode; it
returns the typed spelling for a match by long name; a long name with a character outside the code page lists
under its alias while still matching as the long name; a trailing dot or space is stripped and a backslash is a
separator. So `read_dir()` identifies entries by their directory slot: the vendored `ff.c` carries a local
addition, the `dir_sect` and `dir_ofs` fields of `FILINFO`, set by `f_readdir()` and `f_stat()` alike, and a
candidate is accepted only when `f_stat` of it returns the slot the listing gave the entry. `open_name` is
empty, so the entry is refused, when neither spelling resolves there (a guest or a damaged card can write such a
directory; FatFs never does). Every caller builds paths from `open_name`, never from the displayed or typed
long name.
`remove()` walks the tree first and refuses, naming the entry and removing nothing, when it
holds a read-only entry (the attribute is never cleared), when a subdirectory is reached twice or is not
owned by its parent (its `..` entry must name the directory it was found in, which catches a cross-link
to a directory outside the tree); `rename()` and `make_dir()` take one component
under `normalize_dest_path()`'s name rules and never overwrite (an existing name is `DestExists`).
`FileAddStatus` is the status of all of them. No `ImageLock` is taken: the manager works on images a slot of
this process has mounted, so the process already holds the lock, and a second `flock` on the same file from
the same process would be refused. Rows: `SDOPS-01..22` and `SDOPS-24..58` (`sdcard_card_ops_test`),
`SDWP-01` for `SdCardDevice::write_protected()` (`sdcard_test`).

**The SD card file manager's logic.** `src/platform/sdcard_manager.{h,cpp}` (namespace `sdmanager`,
toolkit-free, like `StartupStop`) holds everything the manager's window decides; the window only draws and
asks. `card_slots()` says what each of the two card slots holds and whether the manager may change it. A card is
shown read-only, with one sentence of reason, when the slot is empty, when `Emulator::sd_card_change_refusal()`
names a state that forbids a card change (`--no-sdcard`, an RZX recording or playback, the loaded NEX's read
overlay), when `SdCardDevice::write_protected()` (`--sdcard-readonly`), or when `cardops::probe()` finds a card
jnext cannot write. The card operations themselves would write a write-protected slot, so `card_slots()` is the only
place that enforces the first three.

**Changing a card under a running machine.** The manager does not touch the machine: no pause, no reset, no question.
That is safe because of how the card is built, each point checked in the code:

- The emulated card keeps no cache. `SdCardDevice::load_read_block()` reads each block from the file (an absolute
  `seekg` drops the `filebuf`'s get area), or from the writes table first when a writes file is bound; each guest
  write is flushed, or committed to the writes file, at its CMD24. Anything that changes the file or the table is seen
  by the next block the guest reads. SDCOH-01..03 read the root directory sector through the real SPI port pair before
  and after a manager copy (plain, writes file, second card); SDCOH-04 is the reverse direction.
- The engines mount per call and their sector cache lives for one attach (`fatfs_glue::attach()` to `detach()`). With
  a writes file the engines write through the SAME shared journal registry as the device
  (`sd_write_journal::for_image()`), and the image is opened read-only (SDOPS-20, SDCOH-02).
- Emulation and the manager share the GUI thread (the machine runs from a Qt timer), so an engine call is atomic to
  the guest: no emulated instruction runs during it.
- Every write through the glue counts as a jnext write: `disk_write()` calls `SdCardDevice::note_host_write()` once per
  successful call, on both arms, never for a refused or failed write (SDCOH-05, with the glue's own counter). The warm
  start and the digest baseline compare that generation. The hard reset the manager used to make hid its absence.
- What is left to the user, and why: NextZXOS is closed source, and it keeps the part of the folder it last read (the
  FatFs window), so a change shows when the guest reads the folder again after reading something else. SDCOH-06 runs a
  real NextZXOS (a probe NEX under `.nexload`): its F_OPEN of a file the engine added mid-run succeeds once another
  folder was read in between; an immediate second F_OPEN of the same folder answers from the window and does not see
  it. The guide gives the user the rule: do not change files a running program has open or is writing.
- Outside programs. Without a writes file another program that writes the image is what the manager is, at jnext's
  level. With a writes file the image must not change: the journal holds sectors that fit it as it was. At mount
  `SdCardDevice` records the image's size, time and (POSIX) device and inode, and `outside_change()` reports
  `Replaced` (the path names another file; the device keeps the old one), `Deleted` (the path names no file; the device
  keeps the open one), `Resized` (any mode) and `Rewritten` (the time moved, only when a writes file is bound, a
  digest-bound one included: otherwise the guest and the manager move the time), each once per mount, and after `Replaced` or `Deleted` nothing more for that mount. The text says
  whether the machine's writes are lost on exit (no writes file) or go into a writes file that no longer fits the image
  (`CardFileEvent::writes_file`). `Emulator::check_card_files()` runs it for both slots; the Qt status tick calls
  `MainWindow::poll_card_files()`, which shows one warning box per kind (`MainWindow::card_file_changed()`), and the SDL
  loop only logs. It never refuses, ejects or resets. A change that keeps the
  time (`touch -r`, `cp -p`) is not seen: hashing a gigabyte is the cost the warm start already rejected. The
  start-up refusal of a writes file says "was made for another image, or the image was changed by another program since".

`run_transfer()`, `delete_items()` and `make_folder()` are the operations, with hooks for the questions, the trash
and the gate. Each item is all-or-nothing (the engines roll back), a run stops at the first failure or Cancel and
reports what was done, skipped, failed and not attempted, and an item repeated or contained in another selected one
is skipped. A card path is never trusted: it is walked from the root through real listings and every component must be
the `open_name` of a listed entry, so a typed long name FatFs would resolve to another entry, a `..` or a backslash finds
nothing, and the engines are called with the path spelt from the listing. The host name a copy off the card creates is
the one `extract_from_image()` creates (`carry::escape_name` of the stored name, looked up on the card, not taken from the
caller), so Replace trashes exactly the host entry the copy would collide with; if the copy then fails the report says the
old entry is in the trash. A copy onto the card names its card entry from the host path's own file name under the
file-add name rules, refuses a destination folder that is gone (the engine would create it), and a type clash is refused
without asking. Whether the destination exists is read from the LISTING of the destination folder by stored name: FatFs
resolves a typed name that equals another entry's 8.3 alias to that entry and would overwrite it, so such a name is refused,
naming the entry; the engine (`add_to_image`, a single file and every file of a folder merge) makes the same refusal, so `--sdcard-file-add` never overwrites through an alias either. `held_host_files()` lists every host file or folder the running process holds, and the class is enumerated at its source:
`core/held_files.h` is a registry, and every holder records the path it holds WHILE it holds it (a `held_files::Hold`
member, or `output_files::begin/end` for a writer of an output option). Today that is the mounted SD image and the bound
SD-writes file (reopened by path on every commit, so a trashed one comes back without its header and the guest's writes are
lost), the image lock files (a trashed one lets a second jnext lock the same card), `--wav-record`, `--dac-trace`,
`--log-file`, a tape save, the compositor trace, an RZX recording, a video recording with its two raw temp files, the
joystick-UART FIFOs and NextPi's overlay. A new holder that records nothing in the registry is the only way to be missed:
anything that opens a host file and keeps it open, or appends to it again by path, must register it. The one exception is the esxDOS host-filesystem handles: a file the guest has open INSIDE the esxDOS root does not register (the root itself, and any folder above it, is protected, so the whole tree is, but a single guest-open file inside it can still be trashed), and neither do the extended-NEX sibling readers. On top of the registry
the manager adds what only the configuration knows: each slot's configured image (an ejected card 0 keeps its path), the NEX
a read overlay serves, the loaded TAP, TZX and WAV and the esxDOS root. Each of them, and any folder holding one, is refused as
a copy or move source, as a Replace target and as a delete target, by file identity, whichever slot the pane shows. The host side of a delete or a Replace goes to the trash through a
hook; there is no permanent fallback. Rows: `SDMT-01..41`, `SDMR-01..05`, `SDCOH-01..04` (`sdcard_manager_test`).

**A copy asked for by another process.** `sdmanager::remote_add()` is the ZRCP `sd-file-add` of a running jnext: what
`--sdcard-file-add` means, done on a card this process has mounted. It makes the manager's own checks, in order, and the
first failure answers (status 5 unless stated): a card operation in flight (the Qt hook passes it: an upgrade or a go back
runs FatFs on a worker thread under `processEvents` and FatFs is not reentrant, so a copy to EITHER slot waits), the image is
not mounted in any slot (`same_image_file()`, never a string compare), the request's card number disagrees with the slot,
the slot is read-only (`card_slots()`: `--sdcard-readonly`, an RZX recording or playback, a NEX read overlay, a card that is not the
first FAT32 partition), the writes file the request names is not the slot's journal file (or the slot has none), and the host
source is a file the emulator holds (status 2). Then `add_to_image()` in string mode, not `run_transfer()`: a forwarded copy
must mean what the offline one means (the destination is the path the source becomes, the root by default, directories
created), where `run_transfer()` copies into an existing folder under the host leaf name and asks questions. Its failures keep
their statuses (2, 3, 4, 6), and success is `file_add_success_text()`, the one sentence the command line prints too. A running
guest sees the file at once: `SdCardDevice` keeps no cache and the server runs on the emulation thread (`SDCOH-R01`). Rows `SDRA-01..15`
(`sdcard_manager_test`).

The client is `platform/sdcard_forward.*`. `--sdcard-file-add` calls it only at a lock refusal that is "held by another
process" (the `LockHolder` says so), at the three places that take a card's lock, every one before `bind_card_writes()`, so the
client never binds, compacts or resets the holder's writes file; options that act on the card itself
(`--sdcard-writes-reset`, `--sdcard2-writes-reset`, `--sdcard-download-force`, `--sdcard-upgrade`, `--sdcard-sha256`) are refused
for such a copy. It reads nothing it trusts: the address from the lock is mapped to the loopback of its family
(`connect_address()`: `0.0.0.0` and `127/8` to `127.0.0.1`, `::` and `::1` to `::1`, anything else refused), the connection is
the esp01 transport with its loopback deny off, the welcome must be ZRCP's byte for byte (10 s), the reply is capped at 64 KiB and
bounded at 300 s, only `OK. ` and `Error. [1..6] ` are believed and everything else is exit status 5 with a sentence. Paths are
sent through `fs::absolute`, never `canonical`, so a symbolic link keeps its own name. Rows `SDFWD-01..13`, `SDLOCK-16..27`.

The SD card commands (file-add, file-extract, writes-flatten, export-changes, import-changes) act on one card: card 1 is named by
`--sdcard` (or `--sdcard1`, or `--set paths.sd_card_path`), card 2 by `--sdcard2` (or `--set paths.sd_card2_path`), on the command
line only (saved Preferences never redirect a command), naming both is refused, and naming neither is card 1. `main()` runs a
card-2 command as the one-card command it is: the second card's image, writes file, reset and read-only flag stand in for the
first card's, so card 1 is never resolved, provisioned or locked, and a card-1 command never mounts or locks card 2. The
first card's options have two spellings (`--sdcard`/`--sdcard1`, `-readonly`, `-writes`, `-writes-reset`, `--delayed-sdcard-insert-frames`
and its `1` form: one `OptId` each, so one parser case), and two spellings of one option on a line are refused.

`resolve_remembered()` is what the window opens on, and the emulator wins over the remembered state: the remembered
card's slot if it is mounted, otherwise the first mounted slot; the remembered card directory only on the remembered card,
and only if every component is a directory that exists on the card now (matched by `open_name`), otherwise the root, never a
nearest parent; the host directory, which is not machine state, falls back to its nearest existing parent, then the Load
directory, then home, and ignores a value that is relative, holds a NUL or (Windows) names a UNC or device path.

**The manager's window.** `SdManagerDialog` (`src/gui/sdcard_manager_dialog.*`) and `SdCardModel`
(`src/gui/sdcard_card_model.*`) are a view over the logic above and decide nothing. The card pane is a `QListView` on
`SdCardModel`: one directory as `cardops::list_dir` gives it, shown through `display_name`, every path it hands out built from
an entry's `open_name` (an entry without one is shown and never acted on), and a drag payload whose lines are `%XX`-escaped
so a name with a newline, a percent or a high byte survives. Both panes are plain lists. The host pane is a `QListView` on `SdHostModel`, a flat list over a `QFileSystemModel` (which keeps the listing, the sort, the icons and the watching; `SdHostModel` forwards its row changes, so a selection survives a re-sort). Every folder but the root (the card's `/`, the filesystem root) has an "up" row first in both models: the `up-dir.svg` icon (a list-row icon, listed in the toolbar icon set but shown by no toolbar button), the text `..`, `ItemIsEnabled` only, so it can never be selected, dragged or be the target of an action; a double-click and Enter (`DropView::activate`) on it go to the parent, on a folder they enter it. Each pane's actions are `QAction`s on its view, shown in its context menu, with `Qt::WidgetShortcut` keys (F2 Rename, Delete, F7 New Folder, F5 Refresh on the card), so a key acts on the focused pane only; the buttons between the panes (Copy >, < Copy, New Folder >, < New Folder) call the same functions, and `update_actions()` enables each button with the same condition as its pane's action. The note is a row of its own under the panes; the slot selector and the Read-only box are in the bottom row beside Close (which Copy Here and Cancel replace while a copy waits, see below), so the two panes are the same size with aligned edges; the selector entries read `SD Card N: <file name>` (the full path as tooltip) or `SD Card N: <empty>` and are rebuilt whenever a slot's image changes. The default size is `SdManagerDialog::default_size()` (1080x624, the earlier 900x520 plus 20%). A card path is BYTES (code page 437) and a `QString` is Unicode, so every card path that crosses into Qt is carried as Latin-1 (`SdCardModel::card_text` / `card_bytes`, one code point per byte, lossless both ways) and the stored `card_dir` is the `%XX` escape of those bytes; host paths are UTF-8 and display strings are escaped ASCII. The copy engines take that verified path as bytes (`card_path_is_bytes` of `extract_from_image`, `dest_is_bytes` of `add_to_image`; FatFs matches CP437 bytes natively), so no 8.3 alias is ever substituted: an alias can resolve to ANOTHER entry on a card with a duplicate short name. The command line keeps refusing a byte above 0x7E. That mode has a precondition, stated in both engine headers: every component of the path is the `open_name` its listing gives for that entry. The engines enforce what they can see: a control byte or DEL is refused, and a component that FatFs resolves to a different directory slot than the entry carrying that name (`resolves_elsewhere()` in `add_to_image`, the slot comparison in `extract_from_image`) is refused with `DestInvalid` / `SourceUnreadable` instead of writing through to, or reading, the other entry. Every operation first re-reads
`card_slots()` and `held_host_files()`: the card in the slot may have changed under the window, a recording may have started.
A change of the CARD while the window is open (polled by a timer every 500 ms, and checked before each operation)
resets the card pane to the new card's ROOT, because the emulator wins over any remembered or shown state. A change of
the card's CONTENT (the write generation moved: the guest or any engine wrote; or the image's size or time moved: another
program wrote it) re-lists the folder (`relist_card()`), keeping the selection by path and the scroll position; F5 and
window activation re-list too, and a poll that finds nothing changed lists nothing (`card_reloads_for_test()`). Every
card item an action acts on is checked against the identity the pane listed (`sdmanager::entry_stamp`: stored name, 8.3
alias, kind, size, attributes, date, time), taken BEFORE `card_now()` or a question can re-list: `run_transfer`,
`delete_items` and `rename_card_item` list the item's folder again and fail an item that is not the entry listed
("changed on the card since it was listed"), writing nothing for it; the drag payload carries the stamps too. The
overwrite question inside `run_transfer` is a modal box and the guest runs while it is open, so after it the item is
verified once more (the card entry in a copy to the host, the existing destination entry in a copy to the card) before
anything is trashed, extracted or replaced. The
window is inert while `set_card_busy()`'s predicate holds (MainWindow: `card_op_ != None`, because an upgrade or a go
back runs FatFs on a worker thread under `processEvents`, and FatFs is not reentrant): the poll makes no card call and
every card action is disabled. The slot selector, the Read-only box and the one-line note (the permanent rule, the
read-only reason, or the writes file) are under the panes, so the two panes are equal and aligned. The three remembered values are
`sdcard_manager.card`, `sdcard_manager.card_dir` (stored `%XX`-escaped) and `sdcard_manager.host_dir`, plain `AppConfig`
fields, settable with `--set` like `paths.last_load_dir`; they are read back only through `resolve_remembered()`, which checks
them. The message boxes, the text prompts and the trash go through hooks the tests replace (`set_box_hook_for_test`,
`set_text_hook_for_test`, `set_trash_hook_for_test`); a headless session has no trash. Rows: `SDMW-01..86`
(`sdcard_manager_window_test`, offscreen), `AC-104..106`, `AC-110..111` (`app_config_test`), `PA-43..45` (`preferences_apply_test`).

**The host drive selector (Windows only).** On Windows the host path row is `[drive combo][path label]`, and the combo
(`host_drive_combo`, a `DriveCombo` whose `showPopup()` re-reads the list, so a stick plugged in later appears) exists
only inside `#ifdef _WIN32`: the member, the layout, the hiding in Single and the card path label's minimum height (the
combo is taller than a label, and the two lists must still start at the same y) are all compiled out elsewhere, because
Linux and macOS have no drive letters, so a hidden widget would be dead weight and a run-time test would leave a POSIX
layout one wrong condition away from changing. The logic is toolkit-free in `src/platform/sdcard_manager.*`, so a suite can
run it under wine: `sdmanager::host_drives()` (`GetLogicalDrives()`, a bitmask: no drive is touched, and no volume label is
read, since that is I/O on every drive; empty off Windows), `drive_index()` (which listed drive a path is on: an ASCII
letter, `:` and a separator, else -1) and `drive_ready()` (`fs::is_directory` under `SetThreadErrorMode`, so an empty card
reader raises no system box). Picking a drive that is not ready shows a `box()` message and puts the combo back; a persistent
network drive that does not answer can still block `drive_ready()` until Windows gives up, which is accepted. A folder on a
vanished drive falls back through `resolve_remembered()` like any vanished folder. Rows: `SDMT-39..41` (run under wine by
`make unit-test-win`), `SDMW-86` (no selector off Windows). The dialog's Windows code is built by `make win-release-non-pgo`
and has no run-time suite.

**The style, and dragging in and out.** `sdcard_manager.style` (`dual|single`, `sdmanager::Style`, an `AppConfig` field
with a pair of radio buttons on the User Interface tab; `--set` lasts one run, as `source.colour_scheme` does) is passed to the dialog's
constructor and to `set_style()`, which `MainWindow::apply_startup_config()` calls on an open window, so Apply is live.
`apply_style()` hides the host pane (title, path, list), both Copy buttons, the host's New Folder and the card menu's
Copy, shows the `drop_hint` label, renames the card's button `New Folder`, MOVES that one button from the middle column to the card path row (right of the path label, so the middle column holds only stretch and the list takes the full width; back below the host's button in Dual) and wires the drag-out; a switch keeps the host
folder and changes only the width, to `default_size(style)` (Single is half the dual width). The card pane accepts a drop
only when `SdManagerDialog::accepts_host_drop()` says so: the payload has URLs, every one a local file, and not the card's own `kMime` (a drag-out payload carries both):
a drag of an http or smb URL is refused at drag-enter instead of being accepted and ignored. That predicate is the ONE accept rule; the main window uses it too (below). `drop_on_card()` (`card_now()`, `local_paths()`, then `copy_paths_to_card()`) is the same
path in both styles, so every prompt and refusal is the same. In Single, `DropView::startDrag()` calls
`prepare_drag_out()`, which copies the selection with `run_transfer` (Card to host, `move = false`, the stamps of the
listing, the overwrite answer fixed to Cancel because no box can open mid-drag) into a fresh `drag-<n>` directory of the
drag-out store and returns a `QMimeData` with `kMime` plus the `QUrl`s of what was made. The files exist BEFORE the drag does,
so nothing depends on when a platform asks for the data: Qt's X11 plugin reads a selection under a 5 s timeout, and
Windows blocks the event loop inside the drag. A failure shows its report, removes the directory and starts no drag;
a busy card is a silent no-op through `card_now()`. The store is `<state dir>/drag-out/session-XXXXXX` (a process-lifetime
`QTemporaryDir`, never the system temp, which is RAM on many Linux hosts); the first drag of a process sweeps sibling
sessions older than 24 h, and the session is removed at exit (`reset_drag_out_session_for_test()` stands for it).

**Files dropped on the main window.** `MainWindow` takes drops (`setAcceptDrops(true)`: a child that takes none hands the
event up): `dragEnterEvent` and `dragMoveEvent` accept with `Qt::CopyAction` exactly when `accepts_host_drop()` does, and
`dropEvent` takes `local_paths()` and DEFERS the question with `QTimer::singleShot(0)` to `offer_drop()`, because a modal
box inside the handler would stall the drag source (XDND, OLE). A drop there is never a move, whatever the modifiers.
`offer_drop()` ignores the drop when unattended or while an earlier one is being asked about (`drop_asking_`), works out
`can_run` (`drop_can_run()`: one path, `QFileInfo::isFile()` so a FIFO or device is never opened, and
`program_archive::is_program_ext()`, `is_archive_path()` or `jnext::pok::is_pok_path()`: no list of its own) and `can_copy`
(a slot of `card_slots()` is mounted), asks through `drop_choice_dialog()` (or `set_drop_choice_callback()`, the
test seam), and re-checks the answer against what was offered. Run is `handle_load_path()`, the route of File > Load.
Copy is `on_sd_manager()` followed by `SdManagerDialog::set_pending_copy()`: the dialog keeps the paths and `show_pending(true)` shows its
`pending_bar` (the line naming the files, over the card list, and nothing else) and puts Copy Here and Cancel in the bottom row in place of Close, which it hides (`show_pending(false)` undoes it when the copy ends or is cancelled; a refusal keeps all of it). Copy Here is set as the dialog's default button explicitly: Qt's implicit choice is the first push button of the focus chain, which the buttons' place in the bottom row would make `Copy >`. The write happens only in `copy_pending()` (Copy Here), which passes `card_now(true)` (busy, a card that
changed, read-only: a refusal KEEPS the pending copy) and then `copy_paths_to_card(paths, false, c)`, the same writer as a drop
on the card pane, with its overwrite questions and held-file refusals. MainWindow never calls a card operation itself.
The "replaces whatever is running" line of the box is left out for a `.pok` (it resets nothing). Rows: `SDMW-72..83`, `87..89` (`sdcard_manager_window_test`).

**The manager in the main window.** `MainWindow::on_sd_manager()` (File ▸ SD Card File Manager..., and the Main toolbar
button after Load, both without a hotkey) raises the open window if there is one (`sd_dialog_`, a `QPointer`: one
instance); refuses with a box while `card_op_` is set (the eject-work-insert actions own the card then) or with no machine;
otherwise builds the dialog with the remembered values (`SessionPaths` first, `AppConfig` second, the same order as the
Load directory) and shows it MODELESS, with `set_card_busy()` bound to `card_op_`. There is no session, no pause and no
zero-delay close: the window's `finished` only saves what it closed on (`remember_sd_manager()`). Rows: `SDMW-33`,
`SDMW-36`, `SDMW-47`, `SDMW-49` (`sdcard_manager_window_test`, through the real action), `SDMENU-16..19`
(`sdcard_menu_test`: the entry, the button, the refusal during a card operation, the outside-change warning), `MWP-19`
(`main_window_pause_test`: opening neither pauses the machine nor opens the debugger window), `TBI-10`.

**The glue caches sectors.** FatFs keeps one sector window per volume, so every path lookup
re-reads its directory, and an uncached `disk_read` costs an `lseek` plus an 8 KiB stream-buffer
refill. `fatfs_glue::attach()` therefore gives the drive a direct-mapped, write-through cache
(8192 lines of 512 bytes, 4 MiB, indexed by the FatFs sector number) that lives until `detach()`.
It holds the image FILE's raw bytes, never the journal's: `disk_read` serves a request from the
cache only when every sector of it is there, otherwise it reads the whole request from the file
and fills the lines, and the journal overlay is applied after either path. In image mode
`disk_write` writes the file first and updates the lines only on success (a failed write drops
them). The write itself goes into the stream's 8 KiB buffer, so `detach()` and `CTRL_SYNC` still
flush that buffer exactly as before, and a write the stream cannot flush is reported by
`CTRL_SYNC` (FatFs's `f_close` and `f_sync`, which the callers check), not by the write; only the
cache needs no flush. Journal mode never writes the file and never touches the cache. The scope is one attach: every user of the
glue (`fatfs_format.cpp`, `MountedCard`, `card_extract.cpp`) attaches, works and detaches inside
one call, and nothing may write the image by another route while it is attached. The rows are
`FGC-01..09` (`fat32_image_test`) and, for the write-failure paths that need `/dev/full` and
`RLIMIT_FSIZE`, `FGC-L01..02` (`fatfs_glue_linux_test`).

The rows are `SDW-01..28` (`sdcard_writes_test`), `SDFA-J01..J14` and `SDFA-JP01..JP02`
(`sdcard_file_add_test` and `sdcard_file_add_posix_test`: the journal-mode add, read back from
the journal by a reader written from the table above), `SDP-SDW-01..02` (a sector append and a
kept-file append that really fail), `WSR-SDW-01..06` (the key; `06`: a kept file does not move
it), `ESXK-01..08` (`esxdos_stub_test`: the stand-in keeps and adopts its file) and the regression
rows `sdcard-writes-func`, whose guest is `test/fixtures/nex/save_counter.nex` (source
`demo/save_counter`), and `sdcard-writes-esx-func`, whose guests are
`test/fixtures/nex/esx_save_counter.nex` and `esx_save_counter_b.nex` (source
`demo/esx_save_counter`, one source built with two constants).
