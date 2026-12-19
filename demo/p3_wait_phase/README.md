# p3_wait_phase

Measures, on a real ZX Spectrum Next or in jnext, where the +3 CPU wait lands relative to the
raster. A ZX Spectrum Next NEX program; it writes nothing to the SD card.

## What it measures

On +3 timing the ULA holds the CPU's WAIT line while the CPU accesses contended memory. The VHDL
(`zxula.vhd:600`) makes the wait combinational on the raster counter, and the Z80 samples WAIT
at the end of T2 (`t80n.vhd:1741`). jnext applies the stretch at the position of T1. The two
differ by one or two T-states, depending on whether the CPU clock edge sees the old or the new
raster counter, a race that depends on the board and the core build.

The program:

1. switches the machine to 128K timing, then to +3 timing, by itself (NR 0x03);
2. in each timing, syncs the CPU to the contention grid with contended accesses to bank 5
   (row R: two reads, row W: two writes, row F: a CALL to three contended opcode fetches, row I:
   two reads then `IN A,(0xFE)`);
3. waits `delay base + e` T-states, then reads NR 0x1F (the current display line) through port
   0x253B. e\* is the smallest e for which the read has stepped from line 99 to line 100;
4. computes D = e\*(+3) - e\*(128K) mod 8 for rows R, W and F, on two HALT phases (pads 0 and 1).

| D | meaning |
|---|---------|
| 7 | the wait is applied at T1 (what jnext does) |
| 0 | at T2 (VHDL, the CPU sees the old raster counter) |
| 1 | at T3 (VHDL, the CPU sees the new one) |
| 6 | no VHDL path gives it; FUSE's interrupt-relative data point to it |

It also checks that +3 I/O cycles are never stretched (`+3 I/O STRETCH: NONE`), as the VHDL has
the I/O wait term commented out. The code is generated into uncontended RAM (0xC000/0xC200)
before each trial, every trial is one frame, and the program runs forever: one RUN takes about
20 s at 50 Hz and the screen is redrawn after each RUN.

## Running it

- On a Next: copy `p3_wait_phase.nex` to the SD card, boot NextZXOS, open it from the Browser.
  Do not press keys. Wait for RUN 3 or more (about a minute), then photograph the screen. STABLE is
  only meaningful from RUN 2 (it starts as YES) and should say YES. NO means some RUN after RUN 1 gave a
  different e\* table, and it stays NO for good: photograph it as it is, then take a second photo a
  few RUNs later, so both tables are on record. Reset to leave. The title line
  shows the core version and the board.
- In jnext: `jnext --headless --machine next --load test/00regression/nex/p3_wait_phase.nex
  --map test/00regression/nex/p3_wait_phase.map --script test/scripts/p3_wait_phase.jds
  --delayed-automatic-exit-frames 12000` (the `p3-wait-phase-func` row).

## Reading the screen

- `E*8` tables: e\* modulo 8 per row, for 128K and +3, with the value jnext gives beside it
  (`JNX128`, `JNX+3`). `NS` is no step found in 0..31, `NY` a noisy sweep (the two repetitions differ or the
  steps are not monotonic).
- `D PAD0/PAD1`: D per row. `VERDICT` is the hypothesis all six D agree on, `MIXED` if they do
  not, `BAD SWEEP` if a sweep was noisy, `INVALID TIMING` if an NR 0x03 timing change did not read
  back and `INVALID SELFTEST` if the self-test failed: neither of those two is a hypothesis.
- `TIMING OK` (title block) says every NR 0x03 timing change read back.
- `ANCHOR` is e\*(128K, R, pad 0) minus jnext's value, mod 8. With a non-zero ANCHOR, D is a +3
  result only if the offset comes from the NR 0x1F read path (it cancels in D); an offset in the
  128K clock-stop phase moves e\*(128K) and therefore D, and the run needs a second look.
- `SELFTEST OK` is the program checking its own classifier and sweep reader before measuring.

The e\* of one build can differ from another's by a whole 8 T cell (the first contended access can
lock into either cell), which is why only D, a difference modulo 8, is classified.

The result holds for the board and core build it ran on: the T2/T3 outcome is a timing race
in the FPGA's clock tree.

## Building and recalibrating

`make -C demo/p3_wait_phase nex install` builds with z88dk and copies the NEX and MAP to
`test/00regression/nex/`.

The delay bases (`DROW_VALUES` in the Makefile) put every jnext e\* in 10..19, so that a cell
shift of 8 T on hardware still lies inside the swept range 0..31. After a change to jnext's CPU
or contention model, rebuild with `make -C demo/p3_wait_phase calib` (it sweeps e = 0..255 once,
with every delay base set to 13 by the target; `JN_VALUES` is unused by the verdict), read the 16
`estar` values from the debugger-script log, and set
`DROW = 13 + e*_cal - 14` per row (for row I, pick the base so that its 128K and +3 e\* are both
in 10..19; its `IN A,(n)` adds 11 T of its own), then store the resulting e\* in `JN_VALUES` and in
`test/scripts/p3_wait_phase.jds`.
