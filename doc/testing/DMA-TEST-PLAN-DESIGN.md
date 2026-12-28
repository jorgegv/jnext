# DMA Subsystem Compliance Test Plan

VHDL-derived compliance test plan for the ZXN DMA controller implemented in
JNEXT. All behavioural requirements are extracted exclusively from
`dma.vhd` and the DMA-related wiring in `zxnext.vhd`.

## Purpose

The ZX Spectrum Next DMA controller is a Z80-DMA-inspired but non-identical
device. It supports two operating modes (ZXN DMA and Z80-DMA compatible),
three transfer modes, configurable address modes, prescaler-based burst
timing, auto-restart, and a programmable read-back sequence. This test plan
covers all VHDL-observable behaviour to verify the JNEXT emulation matches
hardware.

## Current status

Rewrite in Phase 2 per-row idiom merged on main 2026-04-15 (`task1-wave1-dma`).
Measured on main post-merge (commit `deeb9f6`):

- **156 plan rows total**, mapped 1:1 to test IDs (162 after group 23,
  the GH #106 28 MHz DMA read-wait rows added 2026-07-25; live suite
  count 156)
- **116/121 live pass (95.9%)**, 5 fail, 35 skip
- **Fails (C-class legitimate emulator bugs)**:
  - 9.8, 14.6, 14.7 — block_length=0 transfers 1 byte instead of 0 (`src/peripheral/dma.cpp:560`, counter post-increment before length check). Task 2 backlog item 6.
  - 12.6 — byte mode: one byte then stop (block_len=4) transfers N bytes (expected 1). **NEW Task 2 backlog item** — byte-mode R4 mode=00 handling.
  - 12.7 — continuous+prescaler: prescaler wait-state only armed for burst mode (`src/peripheral/dma.cpp:581` `mode_==2` guard), VHDL `dma.vhd:424` gates on prescaler regardless of mode. **NEW Task 2 backlog item**.
- **Skips**: 35 rows blocked by missing public API on `Dma` — bus arbitration signals (`cpu_busreq_n_o`, `cpu_bai_n`, `bus_busreq_n_i`), cycle-accurate timing (`DMA_timer_s`, turbo_i), R1/R2 timing-byte accessors, NR 0xCC/0xCD/0xCE DMA-delay inputs, dma_mreq_n_o/iorq_n_o bus lines.

## VHDL Source Summary

### Entity: `z80dma` (dma.vhd)

**Ports:**

| Signal          | Dir | Width | Purpose                                         |
|-----------------|-----|-------|-------------------------------------------------|
| `turbo_i`       | in  | 2     | CPU speed: 00=3.5MHz, 01=7MHz, 10=14MHz, 11=28MHz |
| `dma_mode_i`    | in  | 1     | 0 = ZXN DMA, 1 = Z80-DMA compatible             |
| `dma_en_wr_s`   | in  | 1     | Write strobe (from port decode)                  |
| `dma_en_rd_s`   | in  | 1     | Read strobe (from port decode)                   |
| `wait_n_i`      | in  | 1     | Combined WAIT signal                             |
| `dma_delay_i`   | in  | 1     | IM2 DMA delay (interrupt arbitration)            |
| `bus_busreq_n_i`| in  | 1     | External bus request (daisy chain)               |
| `cpu_busreq_n_o`| out | 1     | DMA bus request to CPU                           |
| `cpu_bai_n`     | in  | 1     | Bus acknowledge in (daisy chain)                 |
| `cpu_bao_n`     | out | 1     | Bus acknowledge out (daisy chain)                |
| `dma_a_o`       | out | 16    | DMA address bus                                  |
| `dma_d_o`       | out | 8     | DMA data out                                     |
| `dma_d_i`       | in  | 8     | DMA data in                                      |
| `dma_rd_n_o`    | out | 1     | DMA read strobe                                  |
| `dma_wr_n_o`    | out | 1     | DMA write strobe                                 |
| `dma_mreq_n_o`  | out | 1     | DMA memory request                               |
| `dma_iorq_n_o`  | out | 1     | DMA I/O request                                  |
| `cpu_d_o`       | out | 8     | Read-back data to CPU                            |

### Key Internal Registers

| Register | Signals                           | Purpose                          |
|----------|-----------------------------------|----------------------------------|
| R0       | `R0_dir_AtoB_s`, `R0_start_addr_port_A_s`, `R0_block_len_s` | Direction, port A addr, block length |
| R1       | `R1_portAisIO_s`, `R1_portA_addrMode_s`, `R1_portA_timming_byte_s` | Port A type, addr mode, timing |
| R2       | `R2_portBisIO_s`, `R2_portB_addrMode_s`, `R2_portB_timming_byte_s`, `R2_portB_preescaler_s` | Port B type, addr mode, timing, prescaler |
| R3       | `R3_dma_en_s`                     | DMA enable (also triggers START_DMA) |
| R4       | `R4_mode_s`, `R4_start_addr_port_B_s` | Transfer mode, port B addr     |
| R5       | `R5_ce_wait_s`, `R5_auto_restart_s` | CE/WAIT mux, auto-restart      |
| R6       | `R6_read_mask_s`                  | Read sequence mask               |

### Transfer State Machine

```
IDLE -> START_DMA -> WAITING_ACK -> TRANSFERING_READ_1..4
  -> TRANSFERING_WRITE_1..4 -> WAITING_CYCLES (if prescaler)
  -> FINISH_DMA (if block done) or loop back to READ_1/START_DMA
```

### Port Decoding (zxnext.vhd)

- Port 0x6B: ZXN DMA mode (`port_0b_lsb = 0`)
- Port 0x0B: Z80-DMA compatible mode (`port_0b_lsb = 1`)
- Mode is latched on each read/write: `dma_mode <= port_0b_lsb`
- Both ports map to the same `z80dma` entity
- DMA cannot program itself: `port_dma_rd/wr` gated by `not dma_holds_bus`

### Bus Arbitration (zxnext.vhd)

- `dma_holds_bus = 1` when `z80_busak_n = 0`
- When DMA holds bus: address, data, control signals all come from DMA
- CPU M1, RFSH forced high; HALT passed through unchanged
- `dma_wait_n = z80_wait_n AND spi_wait_n`

## Architecture

### Test Approach

Tests are structured as unit tests that directly exercise the DMA subsystem
through port I/O sequences, verifying memory/IO transfers, address
progression, status readback, and mode-specific behaviour. Each test:

1. Programs DMA registers via writes to port 0x6B (ZXN) or 0x0B (Z80)
2. Issues Load (0xCF) + Enable (0x87) commands
3. Runs the emulator for enough cycles to complete the transfer
4. Verifies destination memory/IO contents, address counters, status bits

### Test Data Format

Each test case specifies:
- Test name
- DMA port (0x6B or 0x0B) determining the mode
- Sequence of bytes written to the DMA port (register programming)
- Source memory/IO contents before transfer
- Expected destination memory/IO contents after transfer
- Expected status register and counter values on readback

## Test Case Catalog

### 1. Port Decoding and Mode Selection (~6 tests)

| # | Test | VHDL Reference | Verification |
|---|------|----------------|--------------|
| 1.1 | Write to port 0x6B sets ZXN mode | `dma_mode <= port_0b_lsb` (port_0b_lsb=0 for 0x6B) | After write to 0x6B, dma_mode_i = 0 |
| 1.2 | Write to port 0x0B sets Z80-DMA mode | `dma_mode <= port_0b_lsb` (port_0b_lsb=1 for 0x0B) | After write to 0x0B, dma_mode_i = 1 |
| 1.3 | Read from port 0x6B sets ZXN mode (GH #300) | Same latch on `port_dma_rd` (`zxnext.vhd:1816-1817`); consumed by FINISH_DMA's restart reload, `dma.vhd:482-483` | Real Emulator: program an auto-restart block with OUTs to 0x0B (Z80: a 2-byte block moves 3), one IN from 0x6B: the restart reloads the counter to 0. Goes through the production port handlers, so swapping their mode flags fails it |
| 1.4 | Read from port 0x0B sets Z80 mode (GH #300) | Same latch on `port_dma_rd`; `dma.vhd:484-485` | Real Emulator: program through 0x6B, one IN from 0x0B: the restart reloads the counter to 0xFFFF |
| ~~1.5~~ | ~~Mode defaults to ZXN (0) on reset~~ | ~~`dma_mode <= '0'` on reset~~ | **RETIRED 2026-09-24 (GH #201)** — the reset value is unreachable, not merely redundant. `dma_mode` is re-latched on **every** port access (`zxnext.vhd:1816-1817`), and its only three consumers are `dma_mode_i` at `dma.vhd:482` (FINISH_DMA auto-restart reload) and `:664`/`:673` (R6 LOAD / CONTINUE counter init) — all of which are reached only after the guest has programmed the DMA through port 0x0B or 0x6B, which is itself an access that latches the mode. jnext carries the mode as a per-access parameter (`Dma::write(val, z80_compat)`), which is the same semantics with no separate reset state to observe. Rows **1.1/1.2** (LOAD counter 0 vs 0xFFFF per port) and **1.6** (re-latch on each access) are live passes covering the reachable behaviour. |
| 1.6 | Mode switches on each access | Alternate 0x6B/0x0B writes | Mode tracks last accessed port |

### 2. Register Programming — R0 (Direction, Port A Address, Block Length) (~8 tests)

| # | Test | VHDL Reference | Verification |
|---|------|----------------|--------------|
| 2.1 | R0 direction A->B | `R0_dir_AtoB_s <= cpu_d_i(2)` (bit 2 = 1) | Verify src=portA, dest=portB after Load |
| 2.2 | R0 direction B->A | Bit 2 = 0 | Verify src=portB, dest=portA after Load |
| 2.3 | R0 port A start address low byte | `R0_start_addr_port_A_s(7:0)` via R0_BYTE_0 | Readback port A address |
| 2.4 | R0 port A start address high byte | `R0_start_addr_port_A_s(15:8)` via R0_BYTE_1 | Readback port A address |
| 2.5 | R0 port A full 16-bit address | Bits 3+4 set -> both bytes follow | Transfer starts at correct address |
| 2.6 | R0 block length low byte | `R0_block_len_s(7:0)` via R0_BYTE_2 | Transfer correct number of bytes |
| 2.7 | R0 block length high byte | `R0_block_len_s(15:8)` via R0_BYTE_3 | Transfer correct number of bytes |
| 2.8 | R0 selective byte programming | Only set bit 3 (addr LO only, skip HI/len) | Only addr LO programmed |

VHDL byte sequence logic: The base R0 byte has bit 7=0, bits 6..3 select
which follow-up bytes are present (bit 3=addr LO, bit 4=addr HI, bit 5=len
LO, bit 6=len HI). Only bytes whose corresponding bit is set are expected
in the sequence.

### 3. Register Programming — R1 (Port A Configuration) (~6 tests)

| # | Test | VHDL Reference | Verification |
|---|------|----------------|--------------|
| 3.1 | Port A is memory (default) | `R1_portAisIO_s <= cpu_d_i(3)` (bit 3=0) | Transfer uses MREQ for port A side |
| 3.2 | Port A is I/O | Bit 3=1 | Transfer uses IORQ for port A side |
| 3.3 | Port A address increment | `R1_portA_addrMode_s <= cpu_d_i(5:4)` = "01" | Src addr increments each byte |
| 3.4 | Port A address decrement | addr mode = "00" | Src addr decrements each byte |
| 3.5 | Port A address fixed | addr mode = "10" or "11" | Src addr unchanged each byte |
| 3.6 | Port A timing byte | `R1_portA_timming_byte_s <= cpu_d_i(1:0)` | Affects read/write cycle count |

R1 identification: bits 7=0, bits 2:0 = "100". Bit 6 controls whether a
timing follow-up byte is present.

### 4. Register Programming — R2 (Port B Configuration) (~8 tests)

| # | Test | VHDL Reference | Verification |
|---|------|----------------|--------------|
| 4.1 | Port B is memory (default) | `R2_portBisIO_s <= cpu_d_i(3)` (bit 3=0) | Transfer uses MREQ for port B side |
| 4.2 | Port B is I/O | Bit 3=1 | Transfer uses IORQ for port B side |
| 4.3 | Port B address increment | `R2_portB_addrMode_s` = "01" | Dest addr increments |
| 4.4 | Port B address decrement | addr mode = "00" | Dest addr decrements |
| 4.5 | Port B address fixed | addr mode = "10" or "11" | Dest addr unchanged |
| 4.6 | Port B timing byte | `R2_portB_timming_byte_s <= cpu_d_i(1:0)` | Affects write cycle count |
| 4.7 | Port B prescaler byte | `R2_portB_preescaler_s <= cpu_d_i` (R2_BYTE_1) | Controls inter-byte delay |
| 4.8 | Port B prescaler = 0 (no delay) | Prescaler defaults to 0x00 | No WAITING_CYCLES state |

R2 identification: bits 7=0, bits 2:0 = "000". Bit 6 controls timing byte;
within timing byte, bit 5 controls prescaler byte.

### 5. Register Programming — R3 (DMA Enable) (~4 tests)

| # | Test | VHDL Reference | Verification |
|---|------|----------------|--------------|
| 5.1 | R3 with bit 6=1 triggers START_DMA | `if cpu_d_i(6) = '1' then dma_seq_s <= START_DMA` | DMA begins transfer |
| 5.2 | R3 with bit 6=0 does not start | Bit 6=0 | DMA remains idle |
| 5.3 | R3 mask byte (bit 3) | Follow-up byte consumed but no functional effect (commented out) | Byte consumed, no crash |
| 5.4 | R3 match byte (bit 4) | Follow-up byte consumed | Byte consumed, no crash |

R3 identification: bit 7=1, bits 1:0 = "00".

### 6. Register Programming — R4 (Transfer Mode, Port B Address) (~8 tests)

| # | Test | VHDL Reference | Verification |
|---|------|----------------|--------------|
| 6.1 | Byte mode (R4_mode = "00") | `R4_mode_s <= cpu_d_i(6:5)` = "00" | Single byte then stop |
| 6.2 | Continuous mode (R4_mode = "01") | Mode = "01" | Transfer runs without bus release |
| 6.3 | Burst mode (R4_mode = "10") | Mode = "10" | Bus released during prescaler wait |
| 6.4 | Default mode is continuous ("01") | Reset: `R4_mode_s <= "01"` | Verify default after reset |
| 6.5 | Port B start address low | `R4_start_addr_port_B_s(7:0)` via R4_BYTE_0 | Readback port B addr |
| 6.6 | Port B start address high | `R4_start_addr_port_B_s(15:8)` via R4_BYTE_1 | Readback port B addr |
| 6.7 | Port B full 16-bit address | Bits 2+3 -> two follow-up bytes | Transfer to correct dest |
| 6.8 | Mode "11" treated as "00" (byte) | No special case in VHDL | Verify byte-mode behaviour |
| 6.9 | Base byte with bit 4 set, bits 3:2 clear locks the decoder | `dma.vhd:603-610` (`R4_BYTE_2`), `:891` (`when others => null`), `:211-229` (reset) | Later bytes (`$C3`, a WR0) change nothing; after reset the same WR0 is taken |

R4 identification: bit 7=1, bits 1:0 = "01". Bits 6:5 = mode. Bit 2 =
port B addr LO follows, bit 3 = port B addr HI follows.

### 7. Register Programming — R5 (Auto-restart, CE/WAIT) (~4 tests)

| # | Test | VHDL Reference | Verification |
|---|------|----------------|--------------|
| 7.1 | Auto-restart enabled | `R5_auto_restart_s <= cpu_d_i(5)` = 1 | After block done, transfer restarts |
| 7.2 | Auto-restart disabled (default) | Reset: `R5_auto_restart_s <= '0'` | Transfer stops after block done |
| ~~7.3~~ | ~~CE/WAIT mux bit~~ | ~~`R5_ce_wait_s <= cpu_d_i(4)`~~ | **RETIRED 2026-09-24 (GH #201)** — the bit has no hardware effect in the authoritative VHDL. `R5_ce_wait_s` is written at `dma.vhd:622`, reset at `:237` and `:644`, and read at exactly two places — `:341` and `:409` — **both of which are commented out in the VHDL source**. It is a write-only dead latch. jnext is VHDL-faithful and models no consequence for it, so the only assertion available would be a setter→getter round-trip on a field nothing reads: the tautology class `test/lint-assertions.sh` exists to reject. Revisit only if those two VHDL branches are ever re-enabled upstream. |
| ~~7.4~~ | ~~R5 defaults on reset~~ | ~~Both bits = 0~~ | **RETIRED 2026-09-24 (GH #201)** — split across its two bits, neither of which leaves anything to assert. `R5_auto_restart_s = 0` at reset is proven *behaviourally* by live row **7.2** (fresh DMA, run a block to completion, state is IDLE rather than TRANSFERRING — which is only true if auto-restart defaults off, `dma.vhd:238, :494`). `R5_ce_wait_s = 0` is the same dead latch as row 7.3. |

R5 identification: bits 7:6 = "10", bits 2:0 = "010".

### 8. Register 6 Commands (~16 tests)

| # | Test | VHDL Reference | Verification |
|---|------|----------------|--------------|
| 8.1 | 0xC3 — Reset | Resets to IDLE, clears status, resets timings, prescaler, auto-restart | All registers at defaults |
| 8.2 | 0xC7 — Reset port A timing | `R1_portA_timming_byte_s <= "01"` | Port A timing = "01" |
| 8.3 | 0xCB — Reset port B timing | `R2_portB_timming_byte_s <= "01"` | Port B timing = "01" |
| 8.4 | 0xCF — Load | Loads src/dest from start addresses, resets counter | src/dest match programmed addresses |
| 8.5 | 0xCF — Load A->B direction | `dma_src_s <= R0_start_addr_port_A_s; dma_dest_s <= R4_start_addr_port_B_s` | Correct src/dest |
| 8.6 | 0xCF — Load B->A direction | Reversed assignment | Correct src/dest |
| 8.7 | 0xCF — Load counter ZXN mode | `dma_counter_s <= 0` when dma_mode=0 | Counter starts at 0 |
| 8.8 | 0xCF — Load counter Z80 mode | `dma_counter_s <= 0xFFFF` when dma_mode=1 | Counter starts at -1 |
| 8.9 | 0xD3 — Continue | Resets counter, keeps current src/dest addresses | Counter reset, addresses unchanged |
| 8.10 | 0xD3 — Continue ZXN mode | Counter = 0 | Verify counter |
| 8.11 | 0xD3 — Continue Z80 mode | Counter = 0xFFFF | Verify counter |
| 8.12 | 0x87 — Enable DMA | `dma_seq_s <= START_DMA` | Transfer begins |
| 8.13 | 0x83 — Disable DMA | `dma_seq_s <= IDLE` | Transfer stops |
| 8.14 | 0x8B — Reinitialize status | `status_endofblock_n <= '1'; status_atleastone <= '0'` | Status bits cleared |
| 8.15 | 0xBB — Read mask follows | Next byte sets `R6_read_mask_s` | Read sequence reprogrammed |
| 8.16 | 0xBF — Read status byte | `reg_rd_seq_s := RD_STATUS` | Next read returns status |

Interrupt commands (0xAF, 0xAB, 0xA3, 0xB7) are present in VHDL but have
no functional implementation (empty branches). Tests should verify they are
accepted without error.

### 9. Memory-to-Memory Transfer (~8 tests)

| # | Test | VHDL Reference | Verification |
|---|------|----------------|--------------|
| 9.1 | Simple A->B, increment both | R1: mem/inc, R2: mem/inc | N bytes copied, addrs incremented |
| 9.2 | Simple B->A, increment both | Direction reversed | N bytes copied in reverse direction |
| 9.3 | A->B, decrement source | R1: mem/dec, R2: mem/inc | Source walks backwards |
| 9.4 | A->B, fixed source (fill) | R1: mem/fixed, R2: mem/inc | Same byte written N times |
| 9.5 | A->B, fixed dest (probe) | R1: mem/inc, R2: mem/fixed | Each byte written to same address |
| 9.6 | Block length = 1 | `R0_block_len_s = 1` | Exactly 1 byte transferred |
| 9.7 | Block length = 256 | 256 bytes | Verify full block transfer |
| 9.8 | Block length = 0 (edge case) | Counter starts at 0, `dma_counter_s < R0_block_len_s` is false | No bytes transferred (immediate FINISH) |

VHDL note on block length: The comparison is `dma_counter_s < R0_block_len_s`.
In ZXN mode the counter starts at 0 and increments per byte, so block_len=N
transfers N bytes (counter reaches N, which is not < N). In Z80 mode the
counter starts at 0xFFFF and wraps, so block_len=N transfers N+1 bytes.

### 10. Memory-to-IO Transfer (~6 tests)

| # | Test | VHDL Reference | Verification |
|---|------|----------------|--------------|
| 10.1 | Mem(A) -> IO(B), A inc, B fixed | R1: mem/inc, R2: IO/fixed | Bytes written to I/O port |
| 10.2 | Mem(A) -> IO(B), A inc, B inc | R2: IO/inc | Port address increments |
| 10.3 | Verify MREQ on read, IORQ on write | `dma_mreq_n_o` / `dma_iorq_n_o` logic | Correct bus signals per phase |
| 10.4 | IO(A) -> Mem(B) | R1: IO, R2: mem | Bytes read from I/O, written to memory |
| 10.5 | IO(A) -> IO(B) | Both ports are I/O | IORQ on both read and write phases |
| 10.6 | Port B address as I/O port | 16-bit address driven on bus | Full 16-bit address on bus for I/O |

VHDL bus signal logic:
- `dma_mreq_n_o = (NOT dma_mreq_cycle) OR (dma_rd_n AND dma_wr_n)`
- `dma_iorq_n_o = dma_mreq_cycle OR (dma_rd_n AND dma_wr_n)`
- Read phase: `dma_mreq_cycle = 1` when source is memory, `0` when source is I/O
- Write phase: `dma_mreq_cycle = 1` when dest is memory, `0` when dest is I/O

### 11. Address Mode Combinations (~6 tests)

| # | Test | VHDL Reference | Verification |
|---|------|----------------|--------------|
| 11.1 | Both increment (A->B) | addrMode "01" for both, dir A->B | src++, dest++ per byte |
| 11.2 | Both decrement (A->B) | addrMode "00" for both | src--, dest-- per byte |
| 11.3 | Source inc, dest dec | Mixed modes | Verify independent addressing |
| 11.4 | Source dec, dest fixed | dec + fixed | Only src changes |
| 11.5 | Both fixed (port-to-port) | Both "10" or "11" | Neither address changes |
| 11.6 | Address wrap at 0xFFFF | Start near 0xFFFF, increment | Wraps to 0x0000 (16-bit) |

VHDL address update (in TRANSFERING_WRITE_1):
- Source increments: `dma_src_s <= dma_src_s + 1` when (A->B and portA_addrMode="01") or (B->A and portB_addrMode="01")
- Source decrements: `dma_src_s <= dma_src_s - 1` when mode="00"
- Fixed: no update (modes "10", "11")
- Same logic for dest with reversed port mapping

### 12. Transfer Modes (~8 tests)

| # | Test | VHDL Reference | Verification |
|---|------|----------------|--------------|
| 12.1 | Continuous mode — full block | `R4_mode_s = "01"` (default) | Bus held for entire block |
| 12.2 | Burst mode — no prescaler | `R4_mode_s = "10"`, prescaler=0 | Transfers without bus release |
| 12.3 | Burst mode — with prescaler | Prescaler > 0 | Bus released during WAITING_CYCLES |
| 12.4 | Burst mode — bus release timing | `cpu_busreq_n_s <= '1'` in WAITING_CYCLES | BUSREQ deasserted during wait |
| 12.5 | Burst mode — bus re-request | After prescaler expires, START_DMA if bus was released | DMA re-requests bus |
| 12.6 | Byte mode — single byte | `R4_mode_s = "00"` | One byte per enable command |
| 12.7 | Continuous mode — no prescaler delay | Even with prescaler set, continuous uses it | Prescaler still applies between bytes |
| 12.8 | Burst mode — prescaler vs timer | `R2_portB_preescaler_s > DMA_timer_s(13:5)` | Timer scaled by CPU speed |

### 13. Prescaler and Timing (~6 tests)

| # | Test | VHDL Reference | Verification |
|---|------|----------------|--------------|
| 13.1 | Prescaler = 0 (no wait) | Default 0x00 | No WAITING_CYCLES state entered |
| 13.2 | Prescaler > 0 at 3.5MHz | Timer increments by 8 per clock | Wait cycles proportional |
| 13.3 | Prescaler > 0 at 7MHz | Timer increments by 4 per clock | Double the clocks vs 3.5MHz |
| 13.4 | Prescaler > 0 at 14MHz | Timer increments by 2 per clock | 4x clocks vs 3.5MHz |
| 13.5 | Prescaler > 0 at 28MHz | Timer increments by 1 per clock | 8x clocks vs 3.5MHz |
| 13.6 | Prescaler comparison | `('0' & R2_portB_preescaler_s) > DMA_timer_s(13:5)` | Timer top 9 bits compared to 9-bit prescaler |
| ~~13.7~~ | ~~turbo=10 (14MHz): source byte latched on rising edge of `dma_d_p_s`~~ **STRUCK 2026-09-24 (GH #201)** — the WONT below was decided 2026-05-03 (G122) but the ID was left unstruck, so the generated matrix reported it as an open `missing` row. Original text: | VHDL `dma.vhd:172-181` — `dma_d_p_s` registers on `rising_edge(clk_i)`, `dma_d_s <= dma_d_p_s when turbo_i = "10"` | Programmed mem-to-mem with a memory model that returns one byte on falling-edge sampling and a different byte on rising-edge sampling: at turbo=10 the destination must contain the rising-edge byte (per `dma_d_p_s`). At turbo=0/1/3 the destination must contain the falling-edge byte (per `dma_d_n_s`, `dma.vhd:166-170`). **WONT 2026-05-03 (G122)** — corner-case 14 MHz edge precision; "edge-of-burst sequencing differs; nil for simple memory-to-memory" per gap entry. No bundled demo exercises 14 MHz DMA precision-burst. Closing requires per-master-cycle bus-strobe model in `Dma::tick()`. Revisit if a specific demo or scheduling test depends on this. |
| ~~13.8~~ | ~~turbo=10 (14MHz): rd_n / wr_n strobes extended across READ_4/WRITE_4~~ **STRUCK 2026-09-24 (GH #201)** — same: WONT since 2026-05-03 (G122), ID never struck. Original text: | VHDL `dma.vhd:158, 160-161` — `dma_rw_extend = '1' when turbo_i = "10" and (dma_seq_s = TRANSFERING_READ_4 or WRITE_4); dma_rd_n_s = not (dma_rd_s or (dma_rw_extend and dma_read_cycle))` | At turbo=10 the rd_n strobe stays asserted for one extra master cycle when the FSM is in READ_4. Observable as the strobe duration on the dma_rd_n_o output. At turbo=0/1/3 the strobe is one master cycle wide. **WONT 2026-05-03 (G122)** — same per-cycle bus-strobe prerequisite as 13.7. Strobe shape unobservable at byte-granular API; nil functional impact for memory-to-memory. Revisit if a specific demo or scheduling test depends on 14 MHz strobe-extension timing. |
| 13.9 | The last byte of a block is followed by a prescaler wait (GH #300) | `TRANSFERING_WRITE_4` tests the prescaler wait before the block length (`dma.vhd:423-436`); the wait's end goes to FINISH_DMA (`:458-464`), which sets endofblock_n (`:471`) | Burst, 2 bytes, prescaler 1: after the 2nd byte the DMA is still TRANSFERRING with the bus released and status bit 5 = 1; after the wait it is IDLE with bit 5 = 0 |
| 13.10 | Auto-restart keeps the prescaler spacing across passes (GH #300) | `dma.vhd:423-436` -> `:458-464` -> FINISH_DMA restart `:473-488` | Burst, 2 bytes, prescaler 1, auto-restart: with no time elapsed after the last byte, no byte moves; after one wait, the next pass's first byte moves |
| 13.11 | The last byte's wait ends with the bus still released (GH #300) | WAITING_CYCLES re-requests the bus only while `dma_counter_s < R0_block_len_s` (`dma.vhd:454-461`), else FINISH_DMA (`:463-464`) -> IDLE (`:493-494`), `cpu_busreq_n_s` '1' (`:262`) | Burst, 2 bytes, prescaler 1: when the wait after the 2nd byte ends, BUSREQ is still deasserted, and stays so into IDLE |
| 13.12 | Burst prescaler wait in real time, 3.5 MHz (GH #300) | DMA `clk_i => i_CLK_CPU`, `turbo_i => cpu_speed` (`zxnext.vhd:1776-1777`); timer +8/+4/+2/+1 per CPU clock (`dma.vhd:250-254`) = +1 per master cycle; wait until `prescaler > timer(13:5)` fails (`:451`) | Real Emulator, NR 0x07 = 0, CPU in DI; HALT, burst prescaler 104 programmed through 0x6B: bytes 1 and 2 are 3328..3328+64 master cycles apart (N×32, plus less than one step) |
| 13.13 | Same at 7 MHz (GH #300) | as 13.12 | NR 0x07 = 1: 3328..3328+32 master cycles |
| 13.14 | Same at 14 MHz (GH #300) | as 13.12 | NR 0x07 = 2: 3328..3328+16 master cycles |
| 13.15 | Same at 28 MHz (GH #300) | as 13.12 | NR 0x07 = 3: 3328..3328+8 master cycles |

VHDL timer logic:
```
DMA_timer_s is 14 bits. Each clock it increments by:
  3.5MHz: +8  (bits 13:3 advance by 1 per clock)
  7MHz:   +4  (bits 13:2 advance by 1 per clock)
  14MHz:  +2  (bits 13:1 advance by 1 per clock)
  28MHz:  +1  (bits 13:0 advance by 1 per clock)
Timer is reset to 0 at TRANSFERING_READ_1.
Comparison uses DMA_timer_s(13:5) vs prescaler (9 bits).
```

The DMA's clock is the CPU clock and its `turbo_i` is `cpu_speed`
(`zxnext.vhd:1776-1777`), so the timer advances by 1 per 28 MHz master cycle
at every CPU speed, and one prescaler unit (timer bits 13:5) is 32 master
cycles: 4 CPU clocks at 3.5 MHz, 32 at 28 MHz. A prescaler of N spaces
burst bytes by N×32 master cycles, about 875 kHz / N, whatever the CPU speed.
jnext feeds `Dma::tick_burst_wait()` the step's CPU clocks and sets `turbo_`
from the effective CPU speed every step (GH #300; it used to pass master
cycles at turbo 00, which ran the wait 8× short). The model does not stop
the timer while 3.5 MHz contention stretches the CPU clock, because jnext
charges contention as extra T-states.

### 14. Counter Behaviour — ZXN vs Z80 Mode (~8 tests)

| # | Test | VHDL Reference | Verification |
|---|------|----------------|--------------|
| 14.1 | ZXN mode: counter starts at 0 | `dma_counter_s <= (others=>'0')` when dma_mode=0 | Counter = 0 after Load |
| 14.2 | Z80 mode: counter starts at 0xFFFF | `dma_counter_s <= (others=>'1')` when dma_mode=1 | Counter = 0xFFFF after Load |
| 14.3 | Counter increments per byte | `dma_counter_s <= dma_counter_s + 1` in WRITE_1 | Counter = N after N bytes |
| 14.4 | ZXN: block_len=5 transfers 5 bytes | `counter < block_len` -> 0,1,2,3,4 < 5 | 5 bytes transferred |
| 14.5 | Z80: block_len=5 transfers 6 bytes | Counter wraps: FFFF,0,1,2,3,4,5 — wait, 0xFFFF+1=0, etc. | 6 bytes (block_len+1) |
| 14.6 | ZXN: block_len=0 transfers 0 bytes | 0 < 0 is false immediately | No transfer |
| 14.7 | Z80: block_len=0 transfers 1 byte | 0xFFFF < 0 is false... wait, unsigned: 0xFFFF < 0 is false | Need to verify edge case |
| 14.8 | Counter readback accuracy | Read counter via read sequence | Matches internal counter |

Note: In Z80 mode, counter starts at 0xFFFF. After first byte: counter =
0x0000. Comparison `0x0000 < block_len` continues if block_len > 0.
For block_len = 0: 0xFFFF < 0 is false (unsigned), so 0 bytes transfer in
Z80 mode too. For block_len = 1: after first byte counter = 0x0000 < 1,
so a second byte transfers (counter becomes 0x0001, 1 < 1 is false, stop).
This means Z80 mode transfers block_len + 1 bytes for block_len >= 1.

### 15. Bus Arbitration (~8 tests)

| # | Test | VHDL Reference | Verification |
|---|------|----------------|--------------|
| 15.1 | DMA requests bus before transfer | `cpu_busreq_n_s <= '0'` in START_DMA | BUSREQ asserted |
| 15.2 | DMA waits for bus acknowledge | WAITING_ACK checks `cpu_bai_n = '0'` | No transfer until ACK |
| 15.3 | DMA releases bus when idle | `cpu_busreq_n_s <= '1'` in IDLE | BUSREQ deasserted |
| 15.4 | DMA defers to external BUSREQ | START_DMA: `if bus_busreq_n_i = '0' ... wait` | DMA waits for other bus master |
| 15.5 | DMA defers to daisy chain | START_DMA: `if cpu_bai_n = '0' ... wait` | DMA waits if downstream busy |
| 15.6 | DMA defers to IM2 delay | START_DMA: `if dma_delay_i = '1' ... wait` | DMA waits for interrupt |
| 15.7 | Bus mux when DMA holds bus | `cpu_a <= dma_a when dma_holds_bus` | Address/data from DMA on bus |
| ~~15.8~~ | ~~DMA cannot self-program~~ | ~~`port_dma_rd/wr` gated by `not dma_holds_bus`~~ | **RETIRED 2026-09-24 (GH #201)** — covered live by **REG-22-BUS** in `test/port/port_test.cpp`, which is where the behaviour belongs: the gate is at the port dispatcher (`zxnext.vhd:2768-2769`), not inside `Dma`. That row programs a 4-byte transfer on a live `Emulator`, steps one burst so `dma_holds_bus()` is true with bytes still pending, then asserts BOTH halves of the gate — an `OUT 0x6B,0xC3` (DMA RESET) is dropped (state stays TRANSFERRING) and an `IN 0x6B` returns 0xFF. The VHDL agrees on the intent, commenting the port at `:1780` with *“allow dma to program itself? ans: no”*. |

### 16. Auto-Restart and Continue (~6 tests)

| # | Test | VHDL Reference | Verification |
|---|------|----------------|--------------|
| 16.1 | Auto-restart reloads addresses | FINISH_DMA: reloads src/dest from start regs | Addresses reset to start |
| 16.2 | Auto-restart reloads counter | Counter reset (0 or 0xFFFF by mode) | Counter at initial value |
| 16.3 | Auto-restart direction A->B | `dma_src_s <= R0_start_addr_port_A_s` | Correct reload |
| 16.4 | Auto-restart direction B->A | `dma_src_s <= R4_start_addr_port_B_s` | Reversed reload |
| 16.5 | Continue preserves addresses | 0xD3 resets counter but not src/dest | Transfer resumes from current position |
| 16.6 | Continue vs Load | Load resets both addresses and counter; Continue only counter | Different behaviour verified |
| 16.7 | Auto-restart keeps end-of-block set (GH #300) | FINISH_DMA sets `status_endofblock_n <= '0'` (`dma.vhd:471`); the restart reload (`:473-488`) is not a LOAD — only LOAD `:654`, CONTINUE `:671`, 0x8B `:691`, RESET `:639` set it to '1'; never IDLE, so atleastone stays '1' (`:412`) | Status after each of two passes = 0x1B |

### 17. Status Register and Read Sequence (~10 tests)

| # | Test | VHDL Reference | Verification |
|---|------|----------------|--------------|
| 17.1 | Status byte format | `"00" & status_endofblock_n & "1101" & status_atleastone` | Bits 5:2 = "1101" fixed |
| 17.2 | End-of-block flag clear initially | `status_endofblock_n = '1'` (bit 5 = 1) | Bit 5 = 1 means not ended |
| 17.3 | End-of-block set after transfer | `status_endofblock_n <= '0'` in FINISH_DMA | Bit 5 = 0 after block done |
| 17.4 | At-least-one flag, mid-block (rewritten GH #300) | `status_atleastone <= '1'` in WRITE_4 (`dma.vhd:412`) | Burst with prescaler, after the first byte (transfer still live, `:423-425`): status = 0x3B. The old row read the flag after the block had finished, but by then the DMA is back in IDLE, which clears it (17.11) |
| 17.5 | Status cleared by 0x8B | Both flags reset: `status_endofblock_n <= '1'`, `status_atleastone <= '0'` (`dma.vhd:691-692`) | Status = `"00" & '1' & "1101" & '0'` = 0x3A (00_1_1101_0) |
| 17.6 | Status cleared by 0xC3 (reset) | Both flags reset (`dma.vhd:639-640`) | Status = 0x3A |
| 17.7 | Default read mask | `R6_read_mask_s <= "01111111"` on reset | All 7 fields enabled |
| 17.8 | Read sequence cycles through mask | Each read advances to next enabled field | 7 reads return all fields |
| 17.9 | Custom read mask (status+counter only) | Mask = 0x07 (bits 0,1,2) | Only 3 fields in sequence |
| 17.10 | Read sequence wraps around | After last enabled field, wraps to first | Cyclic readback |
| 17.11 | Status after a completed block (GH #300) | FINISH_DMA endofblock_n '0' (`dma.vhd:471`), then IDLE (`:493-494`) clears atleastone every clock (`:265`) | Status = 0x1A |
| 17.12 | DISABLE mid-block clears atleastone (GH #300) | R6 0x83 -> IDLE (`dma.vhd:727-728`), IDLE `:265`; endofblock_n untouched | Status 0x3B before, 0x3A after |
| 17.13 | ENABLE (0x87) mid-block keeps atleastone (GH #300) | 0x87 only sets `dma_seq_s <= START_DMA` (`dma.vhd:724-725`); atleastone is cleared only by IDLE `:265`, 0x8B `:692`, RESET `:640` | Status 0x3B before and after |
| 17.14 | R3 enable mid-block keeps atleastone (GH #300) | R3 bit 6 only sets START_DMA (`dma.vhd:578-580`) | Status 0x3B before and after |

Status byte layout: `[7:6]=00, [5]=endofblock_n, [4:1]=1101, [0]=atleastone`
- Initial/reset: `0b00_1_1101_0 = 0x3A` (end-of-block not reached, no bytes)
- After partial: `0b00_1_1101_1 = 0x3B` (not done, at least one byte)
- After complete, back in IDLE: `0b00_0_1101_0 = 0x1A` (end of block; IDLE clears atleastone, `dma.vhd:265`)
- Looping auto-restart, after the first pass: `0b00_0_1101_1 = 0x1B` (never IDLE; the restart does not reset endofblock_n)

### 18. Read Sequence Fields (~8 tests)

| # | Test | VHDL Reference | Verification |
|---|------|----------------|--------------|
| 18.1 | Read status byte | `cpu_d_o <= status bits` | Correct status format |
| 18.2 | Read counter LO | `cpu_d_o <= dma_counter_s(7:0)` | Low byte of counter |
| 18.3 | Read counter HI | `cpu_d_o <= dma_counter_s(15:8)` | High byte of counter |
| 18.4 | Read port A addr LO (A->B) | `cpu_d_o <= dma_src_s(7:0)` | Current src address |
| 18.5 | Read port A addr HI (A->B) | `cpu_d_o <= dma_src_s(15:8)` | Current src address |
| 18.6 | Read port B addr LO (A->B) | `cpu_d_o <= dma_dest_s(7:0)` | Current dest address |
| 18.7 | Read port B addr HI (A->B) | `cpu_d_o <= dma_dest_s(15:8)` | Current dest address |
| 18.8 | Read port A/B in B->A mode | Port A = dest, port B = src | Direction-aware readback |

VHDL read logic for port addresses: When `R0_dir_AtoB_s = 1`, port A =
`dma_src_s` and port B = `dma_dest_s`. When `R0_dir_AtoB_s = 0`, port A =
`dma_dest_s` and port B = `dma_src_s`.

### 19. Reset Behaviour (~6 tests)

| # | Test | VHDL Reference | Verification |
|---|------|----------------|--------------|
| 19.1 | Hardware reset defaults | All signals in reset block | Verify all defaults |
| 19.2 | R6 0xC3 soft reset | Subset of signals reset | Verify partial reset |
| 19.3 | 0xC3 does not reset R0/R4 addresses | Not mentioned in 0xC3 handler | Addresses preserved |
| 19.4 | 0xC3 resets timing to "01" | Both port timings reset | 3-cycle timing default |
| 19.5 | 0xC3 resets prescaler to 0x00 | `R2_portB_preescaler_s <= x"00"` | No prescaler delay |
| 19.6 | 0xC3 resets auto-restart to 0 | `R5_auto_restart_s <= '0'` | Auto-restart off |

Hardware reset additionally resets: `dma_seq_s <= IDLE`, `dma_a_s <= 0`,
`dma_counter_s <= 0`, `cpu_busreq_n_s <= '1'`, `R4_mode_s <= "01"`,
`R6_read_mask_s <= "01111111"`, `read_count_s <= "000"`,
`reg_rd_seq_s := RD_STATUS`.

### 20. DMA Delay and Interrupt Integration (~4 tests)

| # | Test | VHDL Reference | Verification |
|---|------|----------------|--------------|
| 20.1 | DMA delay blocks START_DMA | `if dma_delay_i = '1' then ... wait` | Transfer deferred |
| 20.2 | DMA delay mid-transfer | After WRITE_4: `if dma_delay_i = '1' then dma_seq_s <= START_DMA` | Transfer interrupted, re-requests bus |
| 20.5 | The prescaler wait is tested before dma_delay (GH #300) | WRITE_4 tests the prescaler first (`dma.vhd:424-425`), dma_delay only in the block-continues branch (`:426-428`); a non-burst wait keeps the bus (`:441-449`) and ends in WAITING_ACK (`:459-460`), and dma_delay is read only in START_DMA (`:269`) | Continuous, prescaler 1, 3 bytes, dma_delay raised during byte 1: the DMA keeps the bus through the wait, and after it byte 2 moves with dma_delay still set |
| ~~20.3~~ | ~~IM2 DMA interrupt enable regs~~ | ~~NextREGs 0xCC, 0xCD, 0xCE~~ | **RETIRED 2026-09-24 (GH #201)** — already implemented as its own seven sub-lettered children, all live passes in `test/nextreg/nextreg_integration_test.cpp`; only the parent ID was never struck, so the generated matrix carried it as `missing` beside them. **20.3a-d** pin the write/readback bit layout per register (`zxnext.vhd:5629-5637` write, `:6257-6263` read — NR 0xCC masks to bits 7 and 1:0, NR 0xCD keeps all eight, NR 0xCE masks to 6:4 + 2:0). **20.3e-g** pin the 14-bit `im2_dma_int_en` composition (`:1957-1958`), including the UART Rx/Rx-error OR-term. |
| ~~20.4~~ | ~~DMA delay signal composition~~ | ~~`im2_dma_delay = im2_dma_int OR (nmi AND nr_cc_7) OR (delay AND dma_delay)`~~ | **RETIRED 2026-09-24 (GH #201)** — same shape as 20.3: six live sub-lettered children in `test/nextreg/nextreg_integration_test.cpp`, parent never struck. **20.4a-f** walk the `zxnext.vhd:2007` truth table disjunct by disjunct — all-deasserted → 0; `im2_dma_int` alone → 1; `nmi` with `nr_cc_7` clear → 0 and with it set → 1; and both directions of the self-holding term (`latched & dma_delay` → stays 1, `latched & !dma_delay` → drops to 0). |

### 21. Timing Byte Effects (22 tests)

| # | Test | VHDL Reference | Verification |
|---|------|----------------|--------------|
| 21.1 | Timing "00" = 4-cycle read/write | READ_1 -> READ_2 (4 states) | Slowest timing |
| 21.2 | Timing "01" = 3-cycle (default) | READ_1 -> READ_3 (3 states) | Default timing |
| 21.3 | Timing "10" = 2-cycle | READ_1 -> READ_4 (2 states) | Fastest timing |
| 21.4 | Timing "11" = 4-cycle | Same as "00" (others branch) | Falls through to 4-cycle |
| 21.5 | Read timing from source port | A->B: uses R1 timing; B->A: uses R2 timing | Source determines read timing |
| 21.6 | Write timing from dest port | A->B: uses R2 timing; B->A: uses R1 timing | Dest determines write timing |
| 21.7 | Reset timings per byte | dma.vhd:233-234,307-436 | 8 bytes = `last_burst_tstates()` 48 (8 x (3+3)) |
| 21.8 | Timing 00/00 per byte | dma.vhd:313,365 | 64 (8 x (4+4)) |
| 21.9 | Timing 10/10 per byte | dma.vhd:315,367 | 32 (8 x (2+2)) |
| 21.10 | Timing 11/11 per byte | dma.vhd:316,368 (others -> 4) | 64 |
| 21.11 | The stretch follows the source port's read length | dma.vhd:140-145,307-342 | A "10", B "00", hook returns 1: A->B 56 (8 x (2+1+4)), 8 waits; B->A 48 (8 x (4+2)), 0 waits, hook never called |
| 21.12 | 3-cycle read never stretches | dma.vhd:337-342; zxnext.vhd:3171-3181 | Reset timings, hook returns 1: 48, 0 waits, 0 hook calls |
| 21.13 | 4-cycle read never stretches | same | A "00", hook returns 1: 8 x (4+3) = 56, 0 waits |
| 21.14 | 2+2 with the wait | same | 8 x (2+1+2) = 40, 8 waits |
| 21.15 | I/O source never stretches | zxnext.vhd:3144 | I/O -> mem, "10"/"10": 32, hook not called |
| 21.16 | Per-call reset in burst mode | dma.vhd:407-436,451-461 | Prescaler 1: first call 1 byte, 6 clocks; the call during the wait moves none, 0 clocks |
| 21.17 | Z80 mode | dma.vhd:426,666-667 | Length 4 = 5 bytes, 30 clocks |
| 21.18 | Hostile restored timing fields | dma.vhd:313-316,365-368 | Timing bytes 0xFE / 0xFF restored: cost from the 2-bit fields, 8 x (2+4) = 48 |
| 21.19 | Running value in a write callback | dma.vhd:359,407-436 | mem -> I/O, A "10" with wait: byte i's write sees 6i+3; final 48 |
| 21.20 | Full machine, 28 MHz, reset timings | dma.vhd:140-145,337-342 | SRAM -> SRAM: 48 T, no stretch |
| 21.21 | Full machine, 3.5 MHz, reset timings | dma.vhd:233-234,307-436 | 48 T and the clock advances 48 x 8 master cycles |
| 21.22 | Full machine, 28 MHz, bank 5 source | zxnext.vhd:6584-6592,3171-3181 | "10"/"10": 40 T |

### 22. Edge Cases and Corner Cases (~6 tests)

| # | Test | VHDL Reference | Verification |
|---|------|----------------|--------------|
| 22.1 | Disable during active transfer | Write 0x83 mid-transfer | DMA goes to IDLE immediately |
| 22.2 | Enable without Load | 0x87 without prior 0xCF | Uses whatever addresses are in registers |
| 22.3 | Multiple Loads before Enable | Program, Load, reprogram, Load, Enable | Last Load values used |
| 22.4 | Continue after auto-restart | 0xD3 during auto-restart loop | Counter reset, addresses preserved |
| 22.5 | R0 register decoding ambiguity | Byte with bit7=0, bit2:0 match both R0 and R1 or R2 | VHDL processes all matching if-blocks |
| 22.6 | Simultaneous R0/R2 decode | Byte 0x00 matches R2 (bits 2:0="000") AND R0 if bits 0 or 1 set | R0 requires bit 0 or 1 set; 0x00 only matches R2 |

VHDL note on register decode: The register write decode in IDLE state uses
non-exclusive if statements. R0 matches when `bit7=0 AND (bit1=1 OR bit0=1)`.
R1 matches when `bit7=0 AND bits2:0="100"`. R2 matches when `bit7=0 AND
bits2:0="000"`. These are mutually exclusive since R0 requires bit0 or bit1
set, while R1 has bit2=1 and R2 has bits2:0=000.

### 23. 28 MHz SRAM read wait during DMA cycles (GH #106) (9 tests)

VHDL `zxnext.vhd:3171-3181`: at `cpu_speed="11"` every memory READ machine
cycle whose target asserts `sram_req_t` or `cpu_bank5_sched` stretches by
one 28 MHz cycle. The DMA checks the pulse only in READ_4/WRITE_4 through
the falling-edge copy `wait_n_s` (`dma.vhd:140-145,337-342`), by when the
pulse is gone for a 3- or 4-cycle read: only a 2-cycle read stretches one
clock (rows below program timing "10" on both ports; rows 21.11-21.14 pin
the length dependence). The earlier form gated on
`(cpu_m1_n='0' or dma_holds_bus='1')` is commented OUT at `:3174` — the
shipped expression has no M1/DMA gate. During `dma_holds_bus` the DMA
drives the bus signals the expression reads (`cpu_mreq_n`/`cpu_rd_n`/
`cpu_a` muxes, `zxnext.vhd:1828-1835`) and the wait feeds back into the
DMA via `dma_wait_n <= z80_wait_n and spi_wait_n`
(`zxnext.vhd:1839,1844`) — so DMA source memory reads at 28 MHz wait
exactly like CPU reads. Writes never wait (`cpu_rd_n='0'` required,
`:3175`); I/O cycles never reach `sram_req` (`sram_memcycle` needs
`cpu_mreq_n='0'`, `:3144`). GH #92 modeled the CPU path (CT-SW28-*);
this group covers the DMA burst path.

Rows 23.1-23.3 run a full Next `Emulator` (production wiring: committed
NR 0x07 gate + `Mmu::sram_read_wait28()` qualifier, burst charged in
`step_one_instruction`); rows 23.4-23.6 pin the `Dma` seam
(`read_mem_wait_tstates` hook + `last_burst_read_wait_tstates()`).

| # | Test | VHDL Reference | Verification |
|---|------|----------------|--------------|
| 23.1 | Burst duration at 28 MHz (mem->mem) | zxnext.vhd:1828-1835,1839,1844,3171-3181 | 8-byte SRAM->SRAM burst = 40 T (8 x (2+2) base + 8 read waits, timing "10"/"10"); data copied |
| 23.2 | Burst duration at 14 MHz (mem->mem) | zxnext.vhd:3175 (`cpu_speed="11"` required) | Same 8-byte burst at cpu_speed=2 = 32 T, no stretch |
| 23.3 | Exempt source: bank-7 BRAM (page 0x0E) | zxnext.vhd:6670-6685,1863,3175 | 8-byte burst sourced from bank 7 at 28 MHz = 32 T (dedicated port, no `sram_req`) |
| 23.4 | Wait charged per source memory READ | zxnext.vhd:3171-3181,3175 | Source programmed "10": hook called once per read at the stepped source address; accumulator = 8; writes exempt |
| 23.5 | I/O source reads never wait | zxnext.vhd:3144 (`sram_memcycle` needs MREQ) | I/O->mem block: hook never called, accumulator 0 |
| 23.6 | mem->I/O keeps the read-side wait | zxnext.vhd:3144,3175 | mem->I/O block: all 8 source reads wait; I/O destination irrelevant |
| 23.7 | ENABLE while a genuine IM2 device request is pending must not permanently stall the CPU, and the LIVE per-instruction `im2_.dma_delay()` resample must track it (GH #102 TX-1696 freeze, session 3; reboot regression, session 4) | zxnext.vhd `dma_holds_bus <= '1' when z80_busak_n = '0'`; dma.vhd:267-269 (`dma_delay_i` defer gate); zxnext.vhd:2001-2010 (`im2_dma_delay`, `rising_edge(i_CLK_CPU)`) | Full-Emulator: CTC0 raised to S_REQ with `dma_int_en` set, then ENABLE issued — DMA stays deferred (`state()==TRANSFERRING`, `dma_holds_bus()==false`) AND the CPU executes a normal instruction that step (PC advances); clearing CTC0's `dma_int_en` (servicing the pending cause) lets the transfer complete on the next step |
| 23.8 | Layer 2 read mapping (seg 11) over a bank-7 slot waits | zxnext.vhd:3077,3100-3107,1828-1835,3175 | 8-byte burst sourced through the mapping at 28 MHz = 40 T (not 32 T from the slot flag); data copied (GH #391) |
| 23.9 | Experimental core (`--experimental-core-30303`): SRAM source burst at 28 MHz | zxnext.vhd:1839,1844,3171-3181 (generator switched off; ASSUMPTION A3, GH #631) | 8-byte burst: `last_burst_read_wait_tstates()` = 0, same T-states as the 14 MHz burst with the option, data copied |
| 23.10 | Experimental core: Layer 2 read mapping (seg 11) over a bank-7 slot | zxnext.vhd:3077,3100-3107 (GH #631) | no wait, T-states of the 14 MHz burst, data copied |
| 23.11 | Experimental core: bank 5 BRAM (page 0x0A) source | zxnext.vhd:3175 `cpu_bank5_sched` term (ASSUMPTION A2+A3, GH #631) | no wait, T-states of the 14 MHz burst, data copied |

### 25. RZX record/replay of DMA port reads (GH #283) (12 tests)

An RZX recording stores every value the machine reads from a port and a
playback answers those reads from the recording. The DMA's I/O-source read
used to call `PortDispatch::read()`, which carries neither RZX hook, so a DMA
port read was never recorded and a playback read the live hardware. It now
calls `PortDispatch::guest_read()` — the RZX-aware read the CPU's `IN` also
takes — and nothing of the CPU's bus cycle. Tool reads (`read()`, the
debugger's `port_in()`) stay out of the recording, and `port_in()` is refused
while an RZX records or plays. On playback the replayed read still raises the
I/O watchpoint and latches the CAP-EVT `Port` event (rows GH283-08..12).

No VHDL oracle for the hooks (RZX is a host file format). The hardware fact the
rows stand on is that the zxnDMA port decode has no machine-type term, so the
rows run on a 48K, the machine an RZX can be recorded on (GH #274). All rows
drive a real 48K `Emulator`, the DMA programmed through port 0x6B.

| # | Test | VHDL Reference | Verification |
|---|------|----------------|--------------|
| GH283-01 | zxnDMA on a 48K | zxnext.vhd:2405,2440,2643 | I/O (0x7FFE, SPACE held) -> memory block lands the port value |
| GH283-02 | DMA reads are recorded | — | Under `rzx_in_record`, 4 reads captured in order, equal to what reached memory |
| GH283-03 | DMA keeps its own timing | — | Recorded 4-byte burst = 24 T (4 x (3+3)), T-state counter +24 only (no CPU bus cycle) |
| GH283-04 | DMA reads are replayed | — | Under `rzx_in_override`, memory receives the scripted values in order |
| GH283-05 | Replay does not touch the port | — | No live read of 0x7FFE reaches the dispatcher during playback |
| GH283-06 | `read()` is not recorded | — | A tool's `PortDispatch::read()` adds nothing to the recording; a CPU `in()` after it records one |
| GH283-07 | Debugger `port_in()` refused while recording | — | Real recording: `port_in()` returns `RefusedRzx` and the live port is not dispatched |
| GH283-08 | Playback: watchpoint on the DMA's read | — | IO_READ watchpoint on the port stops the machine on the DMA's replayed read; memory has the replayed value |
| GH283-09 | Playback: watchpoint on the CPU's IN | — | Stops after the IN (PC+2), A holds the replayed value |
| GH283-10 | Playback: watchpoint elsewhere | — | A watchpoint on another port stops neither replayed read |
| GH283-11 | Playback: CAP-EVT Port latch | — | Port{Read} subscription gets the DMA's then the CPU's read, source Dma/Cpu, each with the REPLAYED value (≠ live) |
| GH283-12 | Playback: Port latch elsewhere | — | A subscription on another port receives nothing |

### 26. zxnDDMA (experimental core 3.03.03, GH #630) (87 tests)

The zxnDDMA is the zxnDMA with the new commands `$D7 $DB $DF $E3 $E7 $EB $EF $F3 $F7` (and `$FB`, ignored) behind
`--experimental-core-30303`, port 0x6B only. No VHDL exists for it (GH #632 files the request): the oracle is
`doc/design/ZXNDDMA-INTERIM-REQUIREMENTS.md`, whose IDs (DDMA-*, OP-*) the rows cite, standing in for the VHDL
until the published `new_dma.vhd` replaces it. Rows ZDD-01..50 drive the `Dma` with logging callbacks, ZDD-51..61
the production `Emulator` (T-state charges, the SRAM and BRAM views, the beam log, a 48K), ZDD-62..64 the saved
state, ZDD-65..67 re-entrancy and registers, GH230-11..13 the GH #230 hazard on the new loop and
S6-DMA-DEFAULTS-01/02 the save-state default gate. Row 6.9 (section 6) is the WR4 decoder lock, fixed in both modes.

| # | Test (as asserted) |
|---|---------------------|
| ZDD-01 | option off: $D7 is dropped, $7D is parsed as WR0 (A=0x8000, len 4) |
| ZDD-02 | option on, port 0x0B: $D7 is dropped, $7D is parsed as WR0 |
| ZDD-03 | $D7 05 + physical: one physical read at 0x051000, one write at 0x004000, no 16-bit call |
| ZDD-04 | $DB 06 + physical: the write is at 0x064000 |
| ZDD-05 | $DF 01 takes one byte ($7D is WR0); a later $DF 00 turns physical off again |
| ZDD-06 | $DF 11 05 00 07: three follow bytes, then $CF is a command; write at 0x064507 |
| ZDD-07 | $E3 $E7 $EB $EF take 16 bits low byte first; the next $7D is WR0 |
| ZDD-08 | $F3 sets the transparent colour, $F7 the fill value |
| ZDD-09 | $FB is ignored with no follow byte: $7D is WR0 |
| ZDD-10 | $DF C1 keeps bits 5:0 (01); $DF D1 consumes 3 bytes and the $CF after them loads |
| ZDD-11 | detection probe E-cmp:201-215: option on writes the marker physically at 0x0B8151; off writes 16-bit 0x8151 |
| ZDD-12 | physical increment carries into the extended byte |
| ZDD-13 | physical decrement borrows from the extended byte |
| ZDD-14 | physical off: 16-bit wrap through the memory callback, no physical read |
| ZDD-15 | $D7 C5 addresses 0x050000: extended bits 7:6 are dropped |
| ZDD-16 | a $D7 written after $CF does not move the loaded transfer |
| ZDD-17 | physical + 2D with an I/O Port B: four writes to port 0xFFDF, no physical write |
| ZDD-68 | physical + 2D with an I/O Port A: four reads of port 0xFFDF, no physical read |
| ZDD-69 | $C3 after an enable clears both the flags register and the latched copy |
| ZDD-70 | a $DF written mid-fill leaves the cost at the fill rate: byte 2 costs its 3 write cycles (the latched flags) |
| ZDD-82 | zxnDDMA loop: byte n's write sees 6(n-1) + 3 CPU clocks accumulated |
| ZDD-81 | zxnDDMA loop cycles: 2+2 with wait 20; 3+3 never waits 24; physical 2+2 20, 3+3 24 with no wait; fill 8; 4+4 32 |
| ZDD-71 | transparent flag clear: bytes equal to the key colour are all written |
| ZDD-72 | zxnDDMA loop ($DF $20): dma_delay mid-transfer releases the bus (twin of 20.2) |
| ZDD-73 | zxnDDMA loop: burst mode moves one byte per enable |
| ZDD-74 | zxnDDMA loop: status bit 0 is set after the first byte |
| ZDD-75 | zxnDDMA loop: burst prescaler wait releases the bus, its end re-requests it (twin of 12.5) |
| ZDD-76 | B to A physical, ext A=05 B=06: reads 0x068000.., writes 0x054000.. |
| ZDD-77 | WR3 enable runs the same 2D physical transfer as $87 |
| ZDD-78 | auto restart: the second pass runs 1D when $DF 00 was written during the first |
| ZDD-79 | $D3 after a stop at byte 2 of a 4 x 2 rectangle: rows run from 0x8002 and 0x8102 |
| ZDD-80 | 48K: 0x03FFFF reads 0xFF, a write below 0x040000 is dropped (top of RAM intact), a write to 0x040000 is RAM page 0 at CPU 0xC000, read back |
| ZDD-18 | mode 0, bank 9, X=0x0110 Y=3: 0x064310 (X high ignored) |
| ZDD-19 | mode 1, bank 9, X=0x0123 and X=0x0323 (only bit 0 of X high counts), Y=0x45: both 0x076345 |
| ZDD-20 | mode 2, X=319 Y=255: 0x077FFF |
| ZDD-21 | mode 3 behaves as mode 1 |
| ZDD-22 | $DF 31 uses bank 14 (0x078000); $DF 21 takes one byte and does not recompute |
| ZDD-23 | Port B stride: 256 after X,Y, 256 after a later $DF, 16 after $EF, 0 after $C3 |
| ZDD-24 | WR4 after the X,Y form replaces the start address: write at 0x062000 |
| ZDD-25 | X,Y without physical: 16-bit write at 0x4507, no physical write |
| ZDD-26 | NR 0x12 changed after the Y byte does not move the target (bank 9: 0x064000) |
| ZDD-27 | 2D 3 x 2 with WR0 length 1 moves 6 bytes |
| ZDD-28 | 2D 3 x 2, strides 16 / 256: rows start at A+16k and B+256k |
| ZDD-29 | 5 rows of 16K, stride 16K: 0x14000 bytes, byte 0x8000 read at 0x080000, last write at 0x077FFF |
| ZDD-30 | non-physical 2D: row 2 starts at 0xFF00 + 0x100 = 0x0000 |
| ZDD-31 | row length 0 x 3 rows moves 3 bytes; 2 x 0 rows moves 2 |
| ZDD-32 | fixed source reads one address 8 times; a decrementing one reads A, A-1, A+16, A+15 |
| ZDD-33 | B to A: the source (B) steps 256 per row, the destination (A) 16 |
| ZDD-34 | 2D 3 x 2: end of block only after byte 6, one interrupt callback, counter 6 |
| ZDD-35 | burst + prescaler, 2 x 2: one byte per gate opening, none extra at the row boundary |
| ZDD-36 | auto restart: the second pass reads row 0 again from the start |
| ZDD-37 | after a rectangle Port A reads back the next row start 0x8200; $D3 $87 draws the next rectangle from it |
| ZDD-38 | transparent 0xE3: the key bytes are not written, both addresses still move |
| ZDD-39 | transparent colour set, flag off: all four bytes are written |
| ZDD-40 | transparent 4-byte transfer, two bytes skipped: 2 Byte events, counter 4 |
| ZDD-41 | transparent with an I/O destination: only the two non-key bytes reach the port |
| ZDD-42 | fill: no read callback of any kind (memory or I/O source), every byte is the fill value |
| ZDD-43 | fill + transparent: a fill value equal to the key writes nothing, any other writes all |
| ZDD-44 | fill 4 bytes: Port A reads back 0x8004 |
| ZDD-45 | $C3 clears the flags, both extended bytes, row length and count, both strides, colour and fill |
| ZDD-46 | after $C3 and $CF: B to A, A=0x8123 (I/O, inc), B=0x5678 (memory, fixed), length 5, burst, read mask Port A |
| ZDD-47 | reset(): the state stream equals a fresh option-on DMA's, and the option stays on |
| ZDD-48 | second shape from the short reload: same size and transparency at the new X,Y (X=7 Y=1: base 0x064701) |
| ZDD-49 | flags set on port 0x6B apply to a transfer started from port 0x0B |
| ZDD-50 | 2-cycle physical copy of 4 bytes with a 1 T read wait: 4 waits, 20 T; physical fill: 0 waits |
| ZDD-51 | 8-byte burst at 14 MHz: fill 24 T (8 x 3 write cycles), copy 48 T (8 x (3 + 3)) |
| ZDD-52 | 8-byte burst at 14 MHz with 4 transparent bytes (left unwritten) = 48 T, the copy's |
| ZDD-53 | physical write to 0x054000 lands in the SRAM byte, not in bank5_vram; the read returns the SRAM byte |
| ZDD-54 | physical 0x0B8151 is the byte the CPU sees at 0xE151 with 8K page 60 mapped |
| ZDD-55 | physical 0x264000 reads the byte written at 0x064000 (2 MB wrap) |
| ZDD-56 | a physical write to 0x000000 is what the CPU reads at 0x0000: no write protection |
| ZDD-57 | a physical 2D write of 6 bytes into a Layer 2 bank adds 6 entries to the SRAM beam log |
| ZDD-58 | NR 0x12 = 9, NR 0x70 = 0x10, X=1 Y=2: the byte lands at 0x064102 |
| ZDD-59 | 8-byte 2-cycle physical copy: 32 T at 28 MHz and at 14 MHz (the option has no read wait) |
| ZDD-60 | the DMA is a zxnDDMA only with experimental_core_30303 |
| ZDD-61 | 48K: a physical write to 0x054000 is the first ULA screen byte; below 0x40000 reads 0xFF |
| ZDD-62 | state saved mid-sequence and mid-2D resumes identically; option off writes 43 bytes, on 74 |
| ZDD-63 | hostile flags / row position / row index: flags masked to 0x3F, at most one byte moves, the block ends |
| ZDD-64 | ordinal 0x7F in ddma_seq: the walk reports a failure and the pre-load sequencer value is kept |
| ZDD-65 | fixed Port A, stride 16: reads 0x8000, 0x8000, 0x8010, 0x8010 |
| ZDD-66 | no $C3 after an X,Y transfer: a fixed I/O Port B steps 256 per row (ports 0x00FE, 0x00FE, 0x01FE, 0x01FE) |
| ZDD-67 | flags latched at enable: the transfer in flight keeps 2D (4 bytes at the 2D addresses), the next one runs 1D |
| GH230-11 | zxnDDMA loop: write_io still alive when Emulator::init() would reassign it mid-burst |
| GH230-12 | zxnDDMA loop: the executing write_io reads its own capture after the reassignment |
| GH230-13 | zxnDDMA loop: the burst still delivered the byte to the I/O destination |
| S6-DMA-DEFAULTS-01 | every declared default of the zxnDDMA block equals the value reset() leaves |
| S6-DMA-DEFAULTS-02 | the gate saw 18 defaulted fields and the 36 required fields of the default block |

### 24. DMA bus-cycle contention (GH #634) (33 tests)

The DMA drives MREQ, IORQ and the address while it holds the bus
(`zxnext.vhd:1828-1835`), so the ULA contends its cycles (`zxula.vhd:587-600`).
Strobes are falling-edge registers (`dma.vhd:149-155`) and the wait is sampled in
READ_4/WRITE_4 only (`dma.vhd:140-145`, `:342`, `:410`): 48K/128K timing stops the
CPU clock on the first clock of a memory cycle and on every clock of an I/O cycle
whose page (not port) is contended; +3 waits memory cycles in their last base
clock. `DMA_timer_s` counts `CLK_CPU` edges (`dma.vhd:249-255`): a clock-stop
stretch (`zxnext_top_issue2.vhd:1104-1131`) is not counted, a +3 WAIT clock is.
The SPI master's wait is modelled (group 30, DSPI-01..15: 34 clocks per byte on port 0xEB, core 3.02.03's double exchange); the ULA+ palette wait and the expansion-bus WAIT are not modelled.
Rows run a full `Emulator` with the FUSE counter at the ULA origin (h = 2k, k = T-state
offset); literals derive from kPat48 / kPatP3 (`contention.cpp`).

| # | Test | VHDL Reference | Verification |
|---|------|----------------|--------------|
| DWS-01 | 48K bank 5 -> bank 2, 3+3 | zxula.vhd:587-595 | 62 T (phase locks at 8 T/byte) |
| DWS-02 | 48K bank 2 -> bank 5, 3+3 | zxula.vhd:587-595 | 67 T |
| DWS-03 | 48K bank 5 -> bank 5, 2+2 | zxula.vhd:587-595 | 122 T |
| DWS-04 | 48K bank 2 -> bank 2 | zxnext.vhd:4490 | 48 T |
| DWS-05 | DWS-01 from the raw frame start | zxula.vhd:414, :582 | 48 T |
| DWS-06 | DWS-01, contention disabled | zxnext.vhd:4481 | 48 T |
| DWS-07 | DWS-01 at 7 MHz | zxnext.vhd:4481 | 48 T |
| DWS-08 | I/O source 0x40FF (page contended, port not) | zxula.vhd:587-595 | 124 T |
| DWS-09 | I/O source 0x40FE (port contended) | zxula.vhd:587-595 | 62 T |
| DWS-10 | I/O source 0x00FE (ROM page) | zxula.vhd:587-595 | 48 T: no port term for a DMA |
| DWS-11 | mem -> I/O destination 0x40FE | zxula.vhd:587-595 | 67 T |
| DWS-12 | 128K bank 7 (odd, contended) | zxnext.vhd:4491 | 62 T |
| DWS-13 | 128K bank 6 (even) | zxnext.vhd:4491 | 48 T |
| DWS-14 | +3 bank 5 -> bank 2, 3+3 | zxula.vhd:600 | 69 T |
| DWS-15 | +3 bank 2 -> bank 5, 3+3 | zxula.vhd:600 | 66 T |
| DWS-16 | +3 bank 5 -> bank 2, 2+2 | zxula.vhd:600 | 60 T |
| DWS-17 | +3 I/O source | zxula.vhd:599-600 | 48 T: WAIT is memory-only |
| DWS-18 | 48K idle held-bus clocks, timer | dma.vhd:249-255, :439-462 | steps 6, 3, 1, 7 T; timer 48, 56, 64, 72 |
| DWS-19 | +3 idle clocks, timer | zxula.vhd:600 | steps 13, 1, 1, 1 T; timer 104, 112, 120, 128 |
| DWS-20 | 48K burst at h4, timer | dma.vhd:249-255 | 12 T, timer 48 |
| DWS-21 | CPU contention during a burst wait (48K) | zxnext_top_issue2.vhd:1104-1131 | LD 11 T +56; NOP 4 T +32 |
| DWS-22 | same on +3 | zxula.vhd:600 | 11 T, +88 |
| DWS-23 | bare Dma, stub hook: lead/tail, strobe order | dma.vhd:140-155 | strobes 12, 29, 46, 63; total 68; contention sum 44, then 11 |
| DWS-24 | bare Dma, I/O -> I/O hook calls | dma.vhd:307-325, :359-379 | kind and clocks per side |
| DWS-25 | burst crossing the frame end | derive_hc_vc | 48 T, block complete |
| DWS-26 | CPU contend_read site | zxula.vhd:587-595 | 10 T, timer +32 |
| DWS-27 | CPU writebyte site | zxula.vhd:587-595 | 11 T, +56 |
| DWS-28 | CPU io_clock_stretch site | zxula.vhd:587-595 | 18 T, +96 |
| DWS-29 | CPU contend_read_no_mreq site | zxula.vhd:587-595 | 20 T, +88 |
| DWS-30 | CPU contend_write_no_mreq site | zxula.vhd:587-595 | 42 T, +152 |
| DWS-31 | INT acknowledge return path | zxula.vhd:587-595 | 19 T, PC 0x0038, +104 |
| DWS-32 | NMI acknowledge return path | zxula.vhd:587-595 | 19 T, PC 0x0066, +88 |
| DWS-33 | memory_contention_at binds its own CPU | zxula.vhd:582-595 | 6 on A's bank 5, 0 on bank 2 |

### 27. DMA port-read sample time, port-write time; DMA slots and the real-time TAP deck (GH #634) (24 tests)

The DMA takes a source byte on the last CLK_CPU falling edge of its read cycle (`dma.vhd:163-170`; the rising edge that
ends it at 14 MHz, `:172-181`). A combinational reader (floating bus) shows the value at that edge; a register reloaded
on CLK_CPU falling edges (NR 0x1E/0x1F via 0x253B, CTC, UART, the tape EAR bit) the one loaded on the edge before
(`zxnext.vhd:5871-5876`, `:3450-3462`). Reset timings, offsets from the slot start, registered / combinational: 3.5 MHz
48i+11 / 48i+19; 7 MHz 24i+5 / 24i+9; 14 MHz 12i+4 / 12i+5; 28 MHz 6i+1 / 6i+2. A DMA slot's T-states also reach the
real-time TAP deck, and a request raised while a burst runs is latched at the next instruction's tick, not in the burst
(`im2.h:95-103`, `im2.cpp:390`): DMA slots never tick the fabric (a KNOWN DIVERGENCE from hardware, where the pulse runs
in real time). n = the NR 0x1F value before the cvc step B, n+1 after.

A DMA port WRITE is the same bus cycle on the other side (N3). `dma_wr_s` and `dma_rd_s` are falling-edge registers
(`dma.vhd:149-155`) and `cpu_iorq_n` / `cpu_wr_n` are the DMA's own while it holds the bus (`zxnext.vhd:1828-1835`), so
IORQ and WR fall on the CLK_CPU falling edge in the write cycle's first clock, after that clock's stretch, and `iowr`
(`zxnext.vhd:2706`) is high from there. A device edge-detects it on CLK_28 (`ctc_chan.vhd:246-254`) and registers it
on the edge after, exactly as for a CPU write (`io_request_edge() + 1`). With the strobe at clock W of the slot and
CLK_28 cycles per CPU clock d (8, 4, 2, 1), the request edge is `S + W*d + d/2` (S = the slot start; d = 1 at 28 MHz,
where the falling edge is mid-cycle) and the devices run to that edge + 1 before the write lands. 14 MHz changes
nothing here: `dma_rw_extend` only lengthens the strobe at the cycle's end (`dma.vhd:158-162`). CPU-slot writes are
unchanged (gate: `in_io_write()` is true only inside the DMA's write callback). Rows DWS-54 to DWS-57.

| # | Test | VHDL Reference | Verification |
|---|------|----------------|--------------|
| DWS-34 | Next 3.5 MHz, NR 0x1F via 0x253B, slot at B-160 | dma.vhd:163-170; zxnext.vhd:5871-5882 | bytes 0-3 = n, 4-7 = n+1 |
| DWS-35 | same, slot at B-150 | same | bytes 0-2 = n, 3-7 = n+1 |
| DWS-36 | same at 28 MHz, slot at B-14 | same | 0-2 = n, 3-7 = n+1 |
| DWS-37 | same at 14 MHz, slot at B-27 | dma.vhd:172-181 | 0-1 = n, 2-7 = n+1 |
| DWS-38 | same at 14 MHz, slot at B-29 | dma.vhd:172-181 | 0-2 = n, 3-7 = n+1 |
| DWS-39 | 48K floating bus from mc_in 0 of ULA line 0, 3.5 MHz | zxula.vhd:308-340 | FF 81 82 FF FF 87 88 FF |
| DWS-40 | same at 14 MHz, one master cycle later | dma.vhd:172-181 | FF FF FF 10 11 81 FF FF |
| DWS-41 | contended 0x40FF burst, FUSE counter tied to the clock | zxula.vhd:587-595, :308-340 | 81 85 89 8D 91 95 99 9D |
| DWS-42 | bare Dma, I/O read stretched {2,5,3} | dma.vhd:163-170 | in_io_read only inside the callback; latch 9/22, reload 5/18; 26 clocks |
| DWS-43 | CTC0 timer read through the DMA | ctc_chan.vhd:132-146 | bytes 3 counts apart |
| DWS-44 | NR 0x22 bit 7, pulse started before the burst, and a request raised before it | zxnext.vhd:2017-2044 | 1,1,1,1,1,0,0,0; all 0 |
| DWS-45 | NR 0xC8, ULA request at 5160 (and 6000); flips at the first read edge >= te + 2 | im2_peripheral.vhd:154-178 | 0,0,0,0,1,1,1,1; all 0 |
| DWS-46 | TZX pure tone, port 0xFEFE | zxnext.vhd:3450-3462 | EAR of byte i+4 differs from byte i |
| DWS-47 | TAP pilot 37-40 T from an edge, port 0xFEFE | same | bytes 0-5 equal, byte 7 differs; deck +48 in all |
| DWS-48 | Real-time TAP over an 8-byte 3+3 DMA slot | — (deck model) | `ticks_since_edge()` grows by exactly 48 |
| DWS-49 | tool read of NR 0x1F after a burst | — | samples at the clock itself (n) |
| DWS-50 | ULA request at 5100 during a 16-byte burst reading NR 0xC8 via 0x253B (a read that syncs), IM 1, EI | zxnext.vhd:2017-2044, im2.h:95-103 | step 1 = 96 T, step 2 = the NOP at 0x8000, step 3 = the IM 1 acknowledge (PC 0x0038, SP 0xBEFE, (SP) 0x8001) |
| DWS-51 | NR 0xC8, request at 5153 and at 5154 (byte 3's sample edge is 5155) | im2_peripheral.vhd:154-178 | 0,0,0,1,1,1,1,1; 0,0,0,0,1,1,1,1 |
| DWS-52 | 48K, page 10 over 0x2000, NR 0xC8 via 0x253B from the ULA origin, request at S+161 | zxula.vhd:587-595; dma.vhd:163-170 | 0,0,1,1,1,1,1,1 (reload edge moved by the last-clock stretch 6) |
| DWS-53 | 48K 14 MHz floating bus from mc_in 0 (12i + 5 sample) | dma.vhd:172-181; zxula.vhd:319-340 | FF FF FF 10 80 81 FF FF |
| DWS-54 | CTC0 time constant as byte 1 / byte 2 of a DMA block, count at the slot end | dma.vhd:149-155; ctc_chan.vhd:246-254 | count(B) - count(A) = 3 and both equal a bare Ctc written at each strobe edge + 1 (the slot-end read cannot tell the edge from one up to 5 cycles earlier: DWS-56/57) |
| DWS-55 | bare Dma, I/O write stretched {2,5}: `in_io_write()`, strobe clock | dma.vhd:149-155 | flag only inside the callback; clocks 5 and 18; 26 clocks |
| DWS-56 | 28 MHz DMA block to CTC0, then a CPU `IN` of its count at all 16 sample phases (NOP / LD A,n padding) | dma.vhd:149-155; ctc_chan.vhd:246-254 | each equals a bare Ctc written at S + (6j+3) + 1; one phase reads differently if the write were 1 cycle earlier |
| DWS-57 | same at 3.5 MHz | same | each equals a bare Ctc written at S + 8(6j+3) + 4 + 1; one phase reads differently if the write sat at the clock start (4 cycles earlier) |

### 28. zxnDDMA wait sources (GH #629) (22 tests)

The zxnDDMA loop (`Dma::execute_burst_ddma_()`) takes the zxnDMA's wait sources of GH #634 through the same
`bus_cycle_contention` hook: DDMA-M-01 / OP-19 give it the zxnDMA's cycles and `ZXNDDMA-INTERIM-REQUIREMENTS.md`
OP-24 records the rest. Oracle: that document; the literals are the DWS-nn ones of the same bursts with a flag set
(`zxula.vhd:587-600`, `dma.vhd:140-179`). A physical memory cycle bypasses the MMU (DDMA-P-03) and
`mem_contend` derives from the MMU page of cpu_a(15:13) (`zxnext.vhd:2952-2959`, `:4489-4493`), so it gets no
contention (OP-24 lists the two alternative readings).

| ID | What it pins |
|----|--------------|
| ZDD-W01 | 48K bank 5 -> bank 2 on the DDMA loop: read clock 1 stopped, 62 T (DWS-01) |
| ZDD-W02 | bank 2 -> bank 5: write clock 1 stopped, 67 T (DWS-02) |
| ZDD-W03 | every byte transparent: nothing written, the same 67 T (DDMA-K-03) |
| ZDD-W04 | I/O source 0x40FF: the page term stretches every clock of the read, 124 T (DWS-08) |
| ZDD-W05 | memory -> I/O destination 0x40FE: write clock 1 only, 67 T (DWS-11) |
| ZDD-W06 | fill into bank 5: no read cycle, writes alone 59 T, bytes filled (DDMA-L-02) |
| ZDD-W07 | physical copy 0x054000 -> 0x048000: no contention, 48 T, data copied (DDMA-P-03) |
| ZDD-W08 | +3 timing: WAIT in the read's last clock, 69 T (DWS-14) |
| ZDD-W09 | 7 MHz: no contention, 48 T (DWS-07) |
| ZDD-W10 | NR 0x1F read through the DDMA loop: each byte sampled at its latch edge (DWS-34) |
| ZDD-W11 | bare DDMA, stretched I/O read: `in_io_read()`, latch and reload clocks 9/22 and 5/18, 26 clocks (DWS-42) |
| ZDD-W12 | bare DDMA, stretched I/O write: `in_io_write()`, strobe clocks 5 and 18, 26 clocks (DWS-55) |
| ZDD-W13 | bare DDMA fill: the hook sees the write cycles only, at clocks 0 and 3 |
| ZDD-W14 | bare DDMA physical to physical: the hook is never asked, both bytes copied |
| ZDD-W15 | bare DDMA, all bytes transparent: the hook is asked for each write cycle, 12 clocks (DDMA-K-03) |
| ZDD-W16 | bare DDMA with a stub hook: strobes after the write lead (12, 29, 46, 63), 68 clocks, contention sum 44 (DWS-23) |
| ZDD-W17 | the DDMA slot's contention sum feeds the prescaler timer: step 12 T, timer 48 (DWS-20) |
| ZDD-W18 | 28 MHz SRAM source with `--experimental-core-30303` on the flagged loop: no read wait, the 14 MHz T-states (GH #631) |
| ZDD-W19 | physical source, prescaler wait: the held-bus idle clocks are not stopped, 6, 1, 1, 1 T (DWS-18) |
| ZDD-W20 | physical flag with an I/O source at a contended page: not physical (OP-10), idle clocks stopped, 12, 5, 1, 7 T |
| ZDD-W21 | bare DDMA, I/O source 2 cycles, memory destination 4: the hook gets 2 then 4 clocks |
| ZDD-W22 | bare DDMA, memory source 4 cycles, I/O destination 2: the hook gets 4 then 2 clocks |

### 29. Physical addresses on the issue 5 board's 4 MB (GH #654) (8 tests)

A zxnDDMA physical address is 22 bits on issue 5 and wraps at 2 MB on issues 2 and 4 (DDMA-P-02).

| # | Test (as asserted) |
|---|---------------------|
| KS3M-20 | issue 5: a pattern written to $300000 and its inverse to $100000, $300000 reads the pattern |
| KS3M-21 | issue 4: the same reads the inverse, address bit 21 is open |
| KS3M-22 | issue 2: the same reads the inverse |
| KS3M-23 | issue 5: incrementing from $1FFFFF continues at $200000 |
| KS3M-24 | issue 5: incrementing from $3FFFFF continues at $000000, decrementing from $000000 at $3FFFFF |
| KS3M-25 | issue 5: extended byte $F0 addresses the same byte as $30 |
| KS3M-26 | 48K on issue 5: $300000 is distinct from $100000; a write to $254000 changes neither page 0x0A nor the screen |
| KS3M-27 | issue 5: a write to $264000 adds no beam-log entry, one to $064000 does |

## Test Count Summary

| Section | Tests |
|---------|------:|
| 1. Port decoding and mode | 6 |
| 2. R0 programming | 8 |
| 3. R1 programming | 6 |
| 4. R2 programming | 8 |
| 5. R3 programming | 4 |
| 6. R4 programming | 9 |
| 7. R5 programming | 4 |
| 8. R6 commands | 16 |
| 9. Memory-to-memory | 8 |
| 10. Memory-to-IO | 6 |
| 11. Address modes | 6 |
| 12. Transfer modes | 8 |
| 13. Prescaler and timing | 15 |
| 14. Counter behaviour | 8 |
| 15. Bus arbitration | 8 |
| 16. Auto-restart/continue | 7 |
| 17. Status and read sequence | 14 |
| 18. Read sequence fields | 8 |
| 19. Reset behaviour | 6 |
| 20. DMA delay/interrupt | 5 |
| 21. Timing bytes | 22 |
| 22. Edge cases | 6 |
| 23. 28 MHz SRAM read wait (DMA, GH #106); 23.7 bus-arbitration deadlock (GH #102) | 11 |
| 24. DMA bus-cycle contention (GH #634) | 33 |
| 25. RZX record/replay of DMA port reads (GH #283) | 12 |
| 26. zxnDDMA (GH #630) | 87 |
| 27. DMA port-read sample time, port-write time; DMA slots and the real-time TAP deck (GH #634) | 24 |
| 28. zxnDDMA wait sources (GH #629) | 22 |
| 29. Physical addresses on the issue 5 board (GH #654) | 8 |
| **Total** (plan rows, retired and struck ones included; the suite runs 405) | **385** |

## Implementation Notes

### Test Harness Requirements

The DMA test harness needs:

1. **Port I/O interception** -- Capture all DMA port writes (0x6B/0x0B) and
   provide configurable read responses. Also capture I/O from DMA-initiated
   transfers (when DMA drives IORQ).

2. **Memory inspection** -- Read/write arbitrary memory locations to set up
   source data and verify destination contents after transfer.

3. **Cycle counting** -- Count CPU cycles consumed by DMA transfers to verify
   timing behaviour (prescaler, timing bytes).

4. **Bus signal monitoring** -- Track BUSREQ/BUSAK, MREQ/IORQ assertions to
   verify correct bus arbitration and signal generation.

5. **Multi-step programming** -- Each test writes a sequence of bytes to the
   DMA port to program registers, then issues Load + Enable commands.

### Typical Test Sequence (Memory-to-Memory)

```
; Program DMA for 16-byte copy from 0x8000 to 0x9000, A->B, both increment
OUT (0x6B), 0x7D    ; R0: A->B, transfer, addr LO+HI+len LO+len HI follow
OUT (0x6B), 0x00    ; Port A addr LO = 0x00
OUT (0x6B), 0x80    ; Port A addr HI = 0x80
OUT (0x6B), 0x10    ; Block len LO = 16
OUT (0x6B), 0x00    ; Block len HI = 0
OUT (0x6B), 0x14    ; R1: port A = memory, increment
OUT (0x6B), 0x10    ; R2: port B = memory, increment
OUT (0x6B), 0xAD    ; R4: continuous mode, port B addr follows
OUT (0x6B), 0x00    ; Port B addr LO = 0x00
OUT (0x6B), 0x90    ; Port B addr HI = 0x90
OUT (0x6B), 0xCF    ; Load
OUT (0x6B), 0x87    ; Enable DMA
; Run emulator, verify 0x9000-0x900F == 0x8000-0x800F
```

### VHDL Deviations from Z80-DMA Spec

The VHDL comment at the top states: "Loosely based on Zilog Z80C10. There
are differences!" Key observed deviations:

1. **Search mode not implemented** -- R0 search bit and R3 mask/match
   registers are commented out
2. **Interrupt control not implemented** -- R4 interrupt bytes commented out;
   R6 interrupt commands (0xAF, 0xAB, 0xA3, 0xB7) are no-ops
3. **Port A prescaler not implemented** -- R1_BYTE_1 is consumed but ignored
4. **Counter direction** -- ZXN mode counts up from 0; Z80 mode counts up
   from 0xFFFF (wrapping), affecting block length semantics
5. **Force Ready (0xB3) is a no-op**
6. **Ready active level (R5 bit 3) is ignored**

## File Layout

```
test/
  dma/
    dma_test.cpp              # Test runner
    dma_test_cases.h          # Test case definitions
  CMakeLists.txt              # Updated with DMA test target
doc/design/
  DMA-TEST-PLAN-DESIGN.md    # This document
```

## How to Run

```bash
# Build
cmake --build build -j$(nproc) 2>&1 | tail -5

# Run DMA tests standalone
./build/test/dma_test

# Run full regression suite (includes DMA)
bash test/regression.sh
```

## Group 30 - the SPI master's wait on DMA cycles (GH #635)

Oracle: `serial/spi_master.vhd:82,86-100,140,164-165,177`, `zxnext.vhd:1844,3274,3284-3298`, `dma.vhd:140-161,337-356,407-436`;
core 3.02.03 (b047011) double exchange, fixed by 3.02.04 (515ec76). Times in CLK_CPU edges from the slot start, stops excluded.

| ID | Row |
|----|-----|
| DSPI-01 | 28 MHz, DMA 0xEB -> memory x4, idle master: 136 clocks (reset timing and both codes 2) |
| DSPI-02 | same: bytes 0, 2, 4, 6; 8 exchanges |
| DSPI-03 | memory -> 0xEB x3: each byte sent twice; 89 clocks |
| DSPI-04 | a non-0xEB cycle waits for a running exchange: 20 clocks |
| DSPI-05 | 0xEB read inside a running exchange: pre-result byte, one exchange, 33 clocks |
| DSPI-06 | case boundary on the bare master: first edge == state_last is busy (a 2-clock cycle: one exchange, ends X+1, byte before the running result; a 3-clock cycle: exchanges at X and X+16, ends X+17, the running result), one later is idle |
| DSPI-07 | NR 0x83 bit 3 clear: 0xFF, no exchange, base length |
| DSPI-09 | CPU begin edge: stamp 2 edges old after OUT (C),A / OUT (n),A / IN A,(C) |
| DSPI-10 | clock stops are not SPI time (48K contended port) |
| DSPI-11 | HALT batch ages the stamp |
| DSPI-12 | save/load keeps the stamp and previous miso_dat |
| DSPI-13 | 14 MHz: same 136 and data |
| DSPI-14 | contention reported as contention, net 136 |
| DSPI-15 | zxnDDMA loop (experimental): same as DSPI-01/02 |
| DSPI-17 | the same early/late rule for a DMA write strobe on the bare master |
| DSPI-18 | reset timing (3 clocks) one edge before state_last of a CPU exchange: 3 exchanges, byte of the CPU exchange, 34 clocks |
| DSPI-19 | timing 00 (4 clocks) two edges before state_last: the same late case, 35 clocks |
| DSPI-20 | timing 10 (2 clocks) one edge before state_last: one exchange, byte before the CPU result, 18 clocks |
| DSPI-21 | contended DESTINATION (0x4000 against 0x8000, 48K): net of contention 136 |
| DSPI-22 | the 0xEB read cycle's own end in both loops: latch in clock 17, write strobe at 18 |
| DSPI-23 | zxnDDMA loop memory -> 0xEB x3: as DSPI-03, 89 clocks |
| DSPI-24 | burst DMA during a HALT: exchange timeline identical with the HALT batch on and off |
| DSPI-25 | burst DMA during a raster-register poll loop: identical with the poll batch on and off |
| DSPI-26 | 48K contended write cycles: the master is idle (stamp 17) after the burst |
| DSPI-27 | zxnDDMA fill write to 0xEB 15 edges after a CPU exchange: sent twice, 18 clocks |

The host-stream rows (a DMA read of 0xEB during a host stream starts no exchange and is not lengthened; a DMA write to 0xEB still reaches the master) live in `extended_nex_test`. A write strobe starts inside a busy window only in the zxnDDMA fill mode (no read cycle before it; DSPI-27); elsewhere the read cycle before it waits for `state_last_d`, so the write's early/late rule is pinned on the bare master (DSPI-17).
