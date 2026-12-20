# 3.1 CPU

The Next runs a Z80, and every program it will ever run is a stream of Z80
instructions. That makes the CPU the emulator's metronome as much as its
processor: `Emulator` executes one instruction, then hands every other subsystem
the T-states that instruction consumed, and everything else — video, audio,
timers, DMA — advances by that amount. Nothing in JNEXT moves without the CPU
moving first.

It is not quite an ordinary Z80, though. The FPGA implements a soft core called
T80N: a Z80 with an extra instruction set of its own (Z80N), a clock that
software can switch between 3.5, 7, 14 and 28 MHz through NextREG 0x07, and an
interrupt fabric with fourteen prioritised sources instead of the single /INT
line a 48K Spectrum has. JNEXT reaches memory through `Mmu` and I/O through
`PortDispatch`, both behind abstract interfaces, and calls back out at
instruction-fetch time so that DivMMC paging, the NMI state machine and the
Multiface window can settle before the byte they affect is read.

`src/cpu/` holds the `Z80Cpu` wrapper (`z80_cpu.h/.cpp`), the Z80N extension
opcodes (`z80n_ext.h/.cpp`), the IM2 interrupt fabric (`im2.h/.cpp`) and the
small `Im2Client` facade peripherals use to reach it. The CTC is *not* here
despite driving interrupts — it lives in `src/peripheral/ctc.h/.cpp`.

## The wrapper and the backend

The rest of the emulator only ever sees `Z80Cpu`. No FUSE type appears in
`z80_cpu.h`, and that is the point: swapping the backend would mean rewriting
`z80_cpu.cpp` and nothing else. `Z80Cpu` reaches the machine through two
abstract interfaces declared in that header — `MemoryInterface` and
`IoInterface` — implemented by `Mmu` and `PortDispatch`.

The backend itself is the FUSE Z80 core, vendored under `third_party/fuse-z80/`
from FUSE 1.6.0 (GPLv2-or-later, compatible with JNEXT's GPLv3).
`fuse_z80_core.c` is a single translation unit that `#include`s the opcode
files, while `fuse_z80_shim.h` stubs out every FUSE emulator dependency those
files would otherwise pull in. The core keeps its state in process globals: one
`z80` struct, one `tstates` counter, and, in `z80_cpu.cpp`, the memory and I/O
pointers, the contention runtime (`ContentionModel` and `Mmu`), the raster
geometry and the ULA counter origins. The opcode macros name them directly, so
they stay globals, and they are a **cache of the bound `Z80Cpu`**: each `Z80Cpu`
owns a saved copy (`Z80CoreRuntime`), and every entry point that touches the
globals (`reset()`, `execute()`, the setters, `tstates_ref()`, the batch and
state accessors) first calls `bind_()`. That is one pointer compare while a single machine
runs; when another machine's CPU runs, it saves the bound one's state and loads its
own. The deliberate exceptions are `tstates_into_instruction()` and `io_clock_into_instruction()`
(gated on `executing_`, which implies bound) and the two fetch readers `last_opcode()` and
`last_m1_byte()`: the M1 fetch buffer is shared, valid until the next `execute()` of any `Z80Cpu`.
A `Z80Cpu` that is destroyed while bound unbinds and clears the pointers, so a
short-lived second machine (the warm-start recorder) leaves nothing dangling. The
free `z80_set_*` functions and `fuse_z80_tstates_ptr()` act on whichever CPU is
bound: only code that drives a single machine uses them. `Z80Cpu` copies the register file in and
out around each instruction. State that is valid only inside one `execute()`
(the M1 fetch buffer, the I/O stretch record) is not swapped.

**HALT.** FUSE executes `HALT` as `halted = 1; PC--`, so the CPU stays on the opcode and
every later `execute()` re-fetches it (the VHDL does the same, `t80n.vhd:496-503`): `PC++; R++;
Q = 0; halted = 1; PC--` and the T-states of one M1. `Z80Cpu::repeat_halt(count, each)`
accounts `count` further repeats of a repeat the caller just ran for real, by adding exactly
what they would have added (the T-state counter, `R`, the `execute()` serial). It changes
nothing else, and its caller (`Emulator::halt_batch_after_slot_()`) is the one that proves that no
other component could have told the repeats apart; `last_opcode()` lets it check that the
opcode really was `0x76`.

**Loops.** `Z80Cpu::capture_loop_state()` returns everything one pass of a register-only loop
could change in the CPU except the 7-bit `R` counter: the registers and their shadows, MEMPTR, `Q`,
`IncDecZ`, IFF1/IFF2/IM, `halted`, FUSE's `iff2_read` quirk flag and whether the EI grace is
pending. Two captures that compare equal mean the CPU is in the same state.
`Z80Cpu::repeat_loop(count, each, slots, dr)` accounts `count` further passes of a pass the caller has
just run for real and proved periodic: the T-state counter, `R` (by `dr` a pass) and the `execute()`
serial, like `repeat_halt()` and for the same reason without a register sync. Its caller
(`Emulator::poll_slot_()`) is the one that proves the passes identical.

`Z80Registers` carries the architectural registers plus MEMPTR, FUSE's `Q` latch
and `IncDecZ`. That last one is a one-bit shadow that exists only in the VHDL
(`t80n.vhd:1358-1367`), where it becomes observable through the Z80N `LDWS`
instruction. It cannot be read out of FUSE at all, so `execute()` reconstructs
it after the fact for DJNZ, `INC BC` / `DEC BC` and the ED block transfers. The
DD/FD prefixes in front of them do not change which mcode path runs, and
`execute()` has already stripped every redundant one (see "Prefix runs").

## The Z80N instruction set

Z80N is the Next's own extension to the Z80. Every one of its instructions is
encoded behind the `ED` prefix, in slots a real Z80 leaves undefined and quietly
executes as a two-byte NOP, so Z80N code is harmless on a plain Spectrum and
does real work on a Next. The additions exist to make cheap the things a Z80 is
bad at: `MUL D,E` is an 8×8→16-bit multiply, the `BSLA` / `BSRA` / `BSRL` /
`BSRF` / `BRLC` family barrel-shifts `DE` by `B`, `PIXELAD` converts a (Y, X)
coordinate pair in `DE` into the corresponding ULA screen address in `HL` while
`PIXELDN` steps that address down one pixel row, `NEXTREG nn,n` writes a NextREG
directly from an opcode, and the `LDIX` family copies blocks while treating one
byte value as transparent. This is not an optional corner of the machine —
NextZXOS itself uses `NEXTREG`, `MUL` and the `ADD rr,A` forms constantly.

### Interception

`execute()` reads the byte at PC itself. On `0xED` it reads the extension byte
and consults `kZ80NOpcodeTable`, a 256-entry table built at static-init from the
`Z80NOpcode` enum. A hit dispatches to `execute_z80n()` and never reaches FUSE,
which would otherwise decode it as a NOP; a miss falls through untouched. Z80N is
also reached behind DD/FD: the prefixes are stripped first (below), so `DD ED 27 n`
is `TEST n` plus one M1, as on the T80N (`t80n.vhd:521-526`: an ED after DD/FD
clears the IX/IY choice, and the ED section never reads it).

Two encodings are magic breakpoints: `ED FF` and `FD 00`. A magic
breakpoint is an instruction a program plants in its own code to stop the
emulator at that exact spot and hand control to the debugger — the encodings are
the ones ZEsarUX, CSpect and sjasmplus's `break` established, and JNEXT honours
both. They only bite when `--magic-breakpoint` is given; otherwise they
execute as on real silicon, as two-byte NOPs.

`ED FF` and `FD 00` are real hardware instructions (two M1 fetches, R += 2,
8 T-states, no register change), so `execute()` runs them through FUSE like any
other and fires the hook after the instruction, from the fetched prefix chain
(never a second memory read). `DD 01`, the older CSpect and sjasmplus form, is
deliberately not one: on the hardware the `DD` prefix is inert and `01 nn nn` is
`LD BC,nn`, so `execute()` runs it as that, through FUSE, with the switch on or
off. Honouring it as a breakpoint would make the program compute differently
depending on the switch.

Z80N instructions account for their own time rather than quoting a table
constant. The wrapper charges the two M1 fetches via `contend_read()`,
`execute_z80n()` charges every operand access through the same FUSE bus
callbacks the standard opcodes use, and the wrapper returns the elapsed
`tstates` delta. `NEXTREG nn,n` and `NEXTREG nn,A` route through
`IoInterface::nextreg_opcode_write()` instead of writing ports 0x243B/0x253B,
because the opcode must not disturb the port-0x243B select latch: a following
`IN A,(0x253B)` still has to read whatever that port last selected.

`ED C7 n`, `NEXTREG A,n` of core 3.03.03 (A = NextReg `n`), is decoded only under
`--experimental-core-30303`: `Z80Cpu::set_core30303_ops()` (set by `Emulator::init()`)
adds it to the dispatch test, and `kZ80NOpcodeTable` keeps the 3.02.03 set, where the bytes
are a two-byte NOP. It reads through `IoInterface::nextreg_opcode_read()`, the read twin of
the write above (`PortDispatch::nextreg_opcode_read_cb` = `NextReg::read`, the 0x253B read
mux, select latch untouched, no port watchpoint). Timing is 13 T: 8 for the M1s, 3 for the
operand, 2 internal; only the total is published, so the split is an assumption. A pseudo
I/O cycle (`fuse_z80_mark_pseudo_io_cycle()`) starts after the operand read, so the
time-sampled registers (NR 0x1E/0x1F, 0x22) sample at a defined point and not at the
previous instruction's I/O origin. The same option sets `disasm_set_core30303()`, the one
decode flag the disassembler, `instruction_length()`, the step successors, the stack proof and the trace
length read. RZX cannot record the instruction (it is not an `IN`), so during playback it
reads emulated state and an input register (NR 0xB0-0xB2) can differ from the recording.

## Bus callbacks and contention

On a 48K or 128K Spectrum the CPU and the ULA share the same RAM, and the ULA
wins. While it is fetching display bytes it holds the CPU off the bus, so an
instruction that touches contended memory takes longer than the data book says —
and by an amount that depends on where the raster beam happens to be. Software
can and does measure this, which is why contention has to be modelled rather
than approximated. On the Next it is a compatibility feature: present under 48K,
128K and +3 timing, absent under Pentagon timing, switchable off outright
(NR 0x08 bit 6), and simply outrun at any CPU speed above 3.5 MHz. The gate
itself lives in `ContentionModel` — see [3.2 Memory](02-memory.md) — and this
section is about how the CPU calls into it.

`fuse_z80_readbyte`, `fuse_z80_writebyte`, `fuse_z80_readport` and
`fuse_z80_writeport` are the `extern "C"` functions the FUSE macros expand to;
they dispatch to `s_mem` / `s_io` and add the base FUSE timing.

Contention is the subtle part, and it is not applied where you might expect.
There is no per-instruction contention hook on `Z80Cpu` — there used to be an
`on_contention` callback, but `Emulator::init()` only ever assigned it
`nullptr` and it has been removed — and no pre-computed table is ever
consulted either. Every bus cycle instead calls
`ContentionModel::contention_tick()`, a per-cycle transcription of the VHDL
gate. There are seven such call sites: the four callbacks above, plus the three
FUSE *in-opcode* macros `contend_read`, `contend_read_no_mreq` and
`contend_write_no_mreq`. Those three become extern calls only because
`src/cpu/CMakeLists.txt` compiles the FUSE translation unit — and only that one
— with `-DCORETEST`, which flips the macros in `z80_macros.h` from table lookups
into overridable functions.

Each site first tests `contention_possible()` (NR 0x08 bit 6, NR 0x07 CPU speed,
Pentagon timing), so the raster arithmetic is skipped entirely when contention
cannot fire. When it can, `derive_hc_vc()` turns the FUSE `tstates` counter into
a raw frame position and `to_ula_counters()` rebases that onto the ULA's own
display-relative counters. The rebase is not a nicety: the VHDL gate is written
against `i_hc`/`i_vc`, which reset at the start of the active display rather
than at the start of the frame, so feeding it raw coordinates would contend the
top border while missing the bottom 64 display lines. The runtime is installed
by `z80_set_contention_runtime()`; with it null, all seven sites are inert.

The two port callbacks charge the I/O cycle clock by clock — T1, the automatic
wait, T2, T3 — each clock's stretch from `ContentionModel::io_clock_tick()`
(`zxula.vhd:587-595`): the port's *page* can stretch any clock, the *port*
decode only the second, and a port-contended cycle stops stretching after it.
`fuse_z80_readport` calls the port handler in the last clock, after every
stretch, because the T80 latches the data bus only on the falling edge of T3;
`fuse_z80_writeport` calls it at the start of the second clock, because a write
strobe acts as soon as IORQ and WR go low. The order matters to any read whose
value depends on time — the floating bus, NR 0x1E/0x1F, the tape EAR bit — and
`Z80Cpu::io_clock_into_instruction()` tells those reads where each clock of the
cycle began, stretches included.

`Z80Cpu::memory_contention_at()` exposes the same memory-cycle gate to the DMA
(for a bus clock starting at a given FUSE time), and `Z80Cpu::contention_total()`
is a running total of the stretch added at the six stretching sites, read as a
difference across `execute()` so that every return path counts; it feeds the
DMA's prescaler timer, which does not count stopped clocks.

`derive_hc_vc()` only gives the right answer if the FUSE counter and the master
clock agree: counter × CPU divisor = clock − frame start, at every instruction
boundary. `Emulator::rebase_fuse_tstates_()` re-establishes that where the
counter's origin or unit changes — the frame start, which seeds it with the
last instruction's overshoot past the frame end, and an effective CPU-speed
change — and `advance_fuse_tstates_()` moves it with the clock when the clock
advances with no CPU instruction (DMA holding the bus, a parked CPU, a tape
trap's synthetic cycles).

The equation has a remainder when the boundary is off the CPU clock's own edge
grid. At 3.5, 7 and 14 MHz CLK_CPU is `CLK_3M5_CONT`, `CLK_7` or `CLK_14`
(`zxnext_top_issue4.vhd:994-1029`), so its edges are multiples of the divisor from
the frame start; a program that drops from 28 MHz after a stretch of code whose
length is not a multiple of 8 master cycles would otherwise run its whole
3.5 MHz life a few master cycles off that grid, the counter floored and the
clock not (an NR 0x1F read then samples the wrong half of a T-state).
`Emulator::align_cpu_clock_to_edge_()` therefore idles the clock to the new
clock's next edge when a speed change commits, and on a soft reset (NR 0x07 goes
back to 3.5 MHz). The pad joins the slot that committed the change, so the
Copper, CTC, UART and audio see those master cycles once. Which edge the clock
multiplexer switches on is not in the VHDL; the next one is taken.

A separate stretch is the 28 MHz SRAM read wait (`zxnext.vhd:3171-3181`): at CPU
speed 3, a memory *read* cycle costs one extra T-state when it raises the SRAM
request or schedules a bank-5 read. `Mmu::sram_read_wait28()` decides this in the
read's own overlay order (Multiface, DivMMC, an engaged Layer 2 mapping, then the
slot). An engaged Layer 2 mapping decides alone: it waits on an active page and
does not on an inactive one, whatever the slot holds. A boot-ROM read waits as
the access beneath it would.

The speed test is one predicate, `ContentionModel::sram_wait28_armed()`, used at all
five sites (`sram_wait28_read_tick`, `record_m1_wait28`, the in-buffer arm of
`contend_read`, and the DMA's `read_mem_wait_tstates` and `phys_read_wait_tstates` hooks). Under
`--experimental-core-30303` (core 3.03.03, "zero wait state 28MHz") it is false:
the generator is off for CPU reads, bank 5, the boot ROM and DMA reads, while
`Mmu::sram_read_wait28()` stays pure routing. No 3.03 VHDL is published; the CPU
part rests on the timings measured on real hardware in the SD card's
`zxnddma_compare.asm`, the rest on the assumption that the one generator goes as a
whole. The mode is `EmulatorConfig` configuration, re-seeded by `Emulator::init()`
(`ContentionModel::build()` clears it), and is not part of a saved state.

Under the same option NR 0x07 bit 2 is the **turbo** bit (reserved in 3.02.03). It is stored and read back at every
speed, and it commits with the speed at the bus-idle latch (`ContentionModel::set_pending_turbo()`,
`commit_pending_cpu_speed_on_bus_idle()`); the state load re-derives it from the NextReg cache. The one predicate is
`ContentionModel::turbo_armed()` (bit set and a committed 28 MHz). `Z80Cpu::execute()` samples it once per slot into
the C flag `jnext_z80_turbo`, which the FUSE opcode bodies read through `contend_read_no_mreq_nt` /
`contend_write_no_mreq_nt`: in turbo those no-MREQ cycles are skipped, which gives the interim table (a NextDAAD
measurement table plus siblings of the same microcode arm; the I/O block instructions, `cpir`/`cpdr` and the DD/FD forms
keep Zilog timing). Which internal cycles go is not published; the trailing ones do, by assumption. The assumptions
T1-T6 and the row table are in the contention test plan; no 3.03 VHDL is published, so the table is to be reconciled
when it is.

A DMA read waits only when it is a 2-cycle read: the DMA checks the wait
through a falling-edge copy in its last read state, and the pulse is gone by
the time a 3- or 4-cycle read gets there.

The DivMMC term follows the view of the cycle that asks: the M1 view for an
opcode fetch, the after-fetch (`hold`) view for every other read, DMA included.
`Z80Cpu` decides each M1's wait when it reads that byte, under the overlay that
M1's own automap decode left, and `contend_read(PC, 4)` charges that recorded
value, so the first M1 of a prefix chain is not charged for the state the chain's
last M1 leaves behind.

## Prefix runs

On the T80N a DD or FD is an instruction of one M-cycle, 4 T-states, that only
sets the prefix state (`t80n_mcode.vhd:231-235`, `t80n_mcode.vhd:1384-1387`); R and PC advance
once per M1 (`t80n.vhd:490-498`). The next M1 overwrites the IX/IY choice (DD/FD)
or clears it (ED), so only the LAST byte of a run matters and every earlier one is
a bare 4 T M1. FUSE chains through such a run inside one call with no bound, which
let 64 KB of `DD` hang the frame loop (only reset stops that run on the real
machine, but the machine around the CPU keeps running).

`execute()` therefore strips each DD/FD that is followed by DD, FD or ED
(`strip_prefixes_()`): one `on_m1_cycle`, one contended 4 T fetch, R + 1, PC + 1
per byte. What is left is the byte that decides the instruction: an ED goes
through the ordinary ED branch (Z80N or FUSE), and a DD/FD followed by anything
else is a one-hop instruction for FUSE. A slot strips at most 64 prefixes
(`kMaxPrefixHops`, the size of the M1 fetch buffer), so a run of up to 64 DD/FD bytes
followed by the opcode is one slot, T-state for T-state what FUSE would charge.

A run of 65 or more is cut right after a prefix M1 (the 65th). The slot ends there with
`prefix_pending()` set to that DD or FD: the T80N's own state at that boundary
(PC past the prefix, `XY_State` pending). The next slot resumes in the middle of
the instruction: the pending prefix is index 0 of the M1 buffer at PC - 1 (not
fetched again, no hook), the byte at PC is its next M1, and `fuse_z80_resume_prefix()`
makes FUSE enter its DD/FD case directly. While a prefix is pending the slot
accepts neither INT nor NMI (`t80n.vhd:1765`, `t80n.vhd:1768`: only at `Prefix = "00"`; an
NMI edge stays latched until the run ends, an INT pulse that ends meanwhile is
missed) and runs no esxdos stand-in. The debugger treats a slot that starts inside
an instruction as no instruction start: PC breakpoints, `Execute` subscriptions,
tape traps and the coverage set skip it, while Pause, Step Into and
`RUN_TO_CYCLE` stay per slot, so every step is bounded. The pending prefix travels
in the binary stream, in bits 1 (DD) and 2 (FD) of the byte that holds the
stackless-RETN latch in bit 0 (older streams carry 0 or 1, so no prefix; the
stream keeps its length, and a value with both prefix bits or any bit above 2 is
refused), and in
`state/emulator.json` (`cpu_prefix_pending`: `none`, `dd` or `fd`); a
`set_registers()` that moves PC clears it.

## M1 hooks and interrupts

Two callbacks bracket the opcode fetch, and the order matters. `on_m1_prefetch`
fires *before* the read, because DivMMC automap, the NMI FSM and the Multiface
window all decide what memory the CPU is about to see, and must be settled
before the byte is fetched through them. `on_m1_cycle` fires *after*, once per
fetched byte of a prefix chain — including the inner byte of `DD ED xx` —
because the IM2 opcode decoder models one event per M1. Both fire for every M1
byte of an instruction, the inner bytes of a prefix chain included
(`fetch_prefix_chain_()`): the DivMMC and Multiface decisions are per M1, and an
inner byte can sit on an entry point or in the unmap window. Across a cut prefix
run every M1 still fires once, in the slot that fetches it.

`request_interrupt(vector, first, last)` gives the CPU the window of
instruction boundaries, on the FUSE T-state counter, at which /INT is seen low.
The T80 samples INT_n into INT_s on every CPU rising edge (`t80n.vhd:1664`) and
decides at the end of an instruction with the INT_s taken at the *start* of its
last T-state (`t80n.vhd:1742-1772`), so a pulse first sampled on CPU edge E_1 and last on
E_N is taken at a boundary in [E_1 + 1 T, E_N + 1 T] — 32 CPU cycles on 48K/+3,
36 otherwise (`zxnext.vhd:2033`). `execute()` takes it at the first boundary
inside the window, keeps it pending at one before (a request resolved at the end
of an instruction can be too late for that instruction's boundary), and drops it
once the window has passed — unconditionally rather than gating on IFF1, because
the hardware line goes high again regardless of whether anyone was listening.
The one-argument `request_interrupt(vector)` is the window "from now, for the
pulse width", for callers without a timeline. `rebase_fuse_tstates_()` moves
the window, and FUSE's EI stamp, with the counter whenever it re-bases it — at
each frame, and at a CPU-speed change, where the window keeps its distance in
CPU T-states because the pulse counts CPU clock edges (the IM2 fabric re-places
its own pulse edges, `Im2Controller::set_cpu_divisor()`). A snapshot
stores the window relative to the counter, which a load re-seeds, and the EI
stamp as whether its grace is pending at the saved boundary. `execute()` also replicates FUSE's EI-grace rejection *before*
calling `on_int_ack`, so the daisy chain is not advanced by an acknowledge cycle
that never happens. The vector comes from
`on_int_ack()` when one is installed, and from `int_vector_` otherwise. NMI has
a path of its own, including the Next's stackless mode (NR 0xC0 bit 3), which
suppresses the stack writes and substitutes the live NR 0xC3:0xC2 pair on the
matching RETN (RETI pops the real stack and leaves the latch set).

The core has no NMOS `LD A,I` / `LD A,R` race (an interrupt accepted straight after
either instruction clearing P/V). The T80N writes P/V from IFF2 at T3 of the instruction
(`t80n.vhd:1175`, `t80n.vhd:1193`, `t80n.vhd:1206`) and an accepted interrupt clears IFF2 only at the end
of the instruction (`t80n.vhd:1768-1771`), so P/V always holds the IFF2 from before the
acceptance, and the `LD A,I; DI; ... EI` save/restore idiom of the +3DOS ROM works. The
FUSE core's NMOS P/V clear in `fuse_z80_interrupt()` is therefore not modelled (removed
on 2026-11-12), while the rest of the core stays NMOS (`OUT (C),0` writes 0,
`t80n_mcode.vhd:2468-2479`).

## The IM2 fabric

`Im2Controller` owns 14 device slots in VHDL priority order (`DevIdx`). Each
slot carries the `im2_peripheral.vhd` wrapper state — request edge detect,
enable bit, unqualified one-shot, status latch — and the `im2_device.vhd`
four-state machine `S_0 → S_REQ → S_ACK → S_ISR` with its IEI/IEO daisy chain.
The controller additionally holds the `im2_control.vhd` decoder that recognises
RETI/RETN and IM-mode changes out of the M1 byte stream, the legacy pulse-mode
/INT generator, and the NR 0xCC/CD/CE DMA-delay latch.

The RETI/RETN decoder follows `im2_control.vhd` exactly in one respect that is easy
to get wrong: `S_ED4D_T4`/`S_ED45_T4` → `S_SRL_T1` → `S_SRL_T2` → `S_0` are clock-driven,
not fetch-driven (`im2_control.vhd:181-192`; only `S_0`, `S_ED_T4`, `S_CB_T4` and
`S_DDFD_T4` wait for an opcode fetch). Those three clocks pass inside the RETI/RETN's own
stack-pop cycles, so the decoder is back in `S_0` before the next opcode fetch and no fetch
is ever dropped; `o_dma_delay` (`im2_control.vhd:238`) therefore ends with the RETI itself, and
`tick()` drops the DMA-delay hold at the end of the RETI/RETN instruction. A model that
steps the SRL states once per fetch ignores an `ED 4D` among the next three fetches, so a
short interrupt routine entered right after a RETI (`EI : RETI`) never clears its device:
the line device stays in `S_ISR`, the CTCs behind it stay in `S_REQ` for ever, and the
sprite DMA held by them (`im2_device.vhd:151`) never runs.

It is ticked once per instruction, at the *end* of the instruction's slot
(`Emulator::finish_slot_interrupts()`), after the devices and the interrupt
events have raised that instruction's requests, and it runs on the CLK_28
timeline: each request carries the edge it was raised on
(`raise_req(dev, edge)`), and the tick resolves them in edge order — the status
and `im2_int_req` latches set on the edge after the request
(`im2_peripheral.vhd:154-178`), the pulse falling on the CLK_28 falling edge
after it and lasting 32/36 CPU edges (`zxnext.vhd:2017-2044`), a device
entering S_REQ on the first CPU edge after its latch that has M1_n high
(`im2_device.vhd:106`; M1_n is low for T1-T2 of every opcode fetch, which is why
the tick is told how many fetches the instruction opened with).
`latch_edges_until()` does the same part-way through an instruction, for an
interrupt-status read or a write that must be ordered against the requests.
A request raised while no instruction runs — a DMA burst, a NEX boot hold —
keeps its edge for the status latch, but its pulse starts with the next
instruction: jnext's DMA holds the bus for whole bursts, and letting a pulse
expire unseen behind one would be a bus-arbitration model jnext does not have,
not the VHDL.
A DMA port read synchronises the devices to its sample edge but never latches
the fabric: the status registers answer from the request's own edge, NR 0x22
from the pulse already running, and the pulse of a request raised during the
burst still starts with the next instruction; on hardware it runs in real time
and a long burst can hide it.

Peripherals do not call the controller directly in new code. They hold an
`Im2Client` instead — a two-field facade binding one `DevIdx` — so a device
needs to know its own priority slot and nothing else about the fabric.

## What the FUSE suite proves

`test/fuse/fuse_z80_test.cpp` runs FUSE's own `tests.in` / `tests.expected`
corpus of 1356 cases, comparing the entire register file, MEMPTR, IFF1/IFF2, IM,
the halt flag, every touched memory byte, and the **total** T-state count.
`test/z80n/z80n_test.cpp` is the equivalent harness for the Z80N set, with 85
cases.

What those suites do *not* prove matters just as much. They do not check the
per-bus-cycle event trace FUSE's coretest emits, only the total. And they run
`Z80Cpu` against a flat 64 KB `TestMemory` and a `TestIO` that echoes the port
high byte: no MMU, no contention runtime, no IM2 acknowledge callback, no M1
hooks. A green 1356/1356 is a statement about instruction semantics and
per-instruction totals in isolation. Everything the wrapper layers on top —
contention stretch, IM2 arbitration, automap timing, the interrupt pulse window
— is proved by other suites and by the screenshot regression.
