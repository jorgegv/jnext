# UART + I2C/RTC Compliance Test Plan

VHDL-derived compliance test plan for the UART (dual-channel) and I2C
(bit-banged) subsystems of the JNEXT ZX Spectrum Next emulator. All
specifications are extracted directly from the FPGA VHDL source code.

## Purpose

The ZX Spectrum Next provides two UARTs (UART 0 for ESP WiFi, UART 1 for
Raspberry Pi) and a bit-banged I2C master used to communicate with the
on-board DS1307 RTC. These subsystems are exercised by NextZXOS during boot
and by user programs. This test plan ensures the emulator faithfully
reproduces the VHDL behaviour for port I/O, FIFO management, baud rate
configuration, status register semantics, and I2C bit-bang protocol.

## Current status

Live as of 2026-04-24 (Phase 3 close, post skip-reduction plan):

- **`uart_test`: 92 total / 92 pass / 0 fail / 0 skip** — ZERO skips.
- **`uart_integration_test` (new): 12 total / 12 pass / 0 fail / 0 skip.**
- Aggregate: 104 rows, 104 pass, dashboard-confirmed at `test/SUBSYSTEM-TESTS-STATUS.md`.

The skip-reduction plan at
[`doc/design/TASK3-UART-I2C-SKIP-REDUCTION-PLAN.md`](../design/TASK3-UART-I2C-SKIP-REDUCTION-PLAN.md)
closed end-to-end (Phases 0→4) over 2026-04-24. Summary of what landed:

- **Phase 0** re-homed 12 cross-subsystem rows (INT-01..06, GATE-01..03,
  DUAL-05/06, I2C-10) to `// RE-HOME:` comments owned by the new
  `uart_integration_test.cpp`, and empirically re-audited RTC-06..10 + I2C-P06
  as passing (the 0x73 BCD symptom documented in prior revisions was already
  resolved by commit `174fa56` — see "Historical C-class bugs" below).
- **Phase 1** added bit-level `UartTxEngine` + `UartRxEngine` (7+8 VHDL
  states per `uart_tx.vhd` / `uart_rx.vhd`) + RX FIFO widened to `uint16_t`
  + `I2cRtc` expansion (regs_ 8→64 bytes, `osc_halt_`, `mode_12h_`,
  `use_real_time_`, `poke_register`, `peek_register`). Bit-level mode is
  opt-in via `set_bitlevel_mode(bool)`; the default is legacy-compatible.
  Two scaffold bugs surfaced in retrospective critic and fixed post-merge:
  (a) TX parity XOR must read pre-shift LSB (`uart_tx.vhd:156`); (b) RX
  sticky `err_framing_` / `err_parity_` must OR-in on every path that
  transitions to `S_ERROR` (`uart.vhd:541`). Fix commit `487928c`.
- **Phase 2** ran 5 parallel waves covering TX bit-level (A), RX bit-level
  (B), integration suite (C), dual routing (D), and I2C/RTC expansion (E).
  Per-wave test-flip counts were lower than planned because scaffold bugs
  exposed mid-phase forced deferred flipping: TX-09/10/13/14 and RX-08/09
  were flipped in `b86de83` after the `487928c` bug fix. 36 check() rows
  landed in Phase 2 (vs 35 planned). The retrospective critic (post-wave,
  cross-wave) APPROVED with one recommendation to document the deferred-
  flipping pattern — captured here.
- **Phase 3** deleted 7 stale duplicate `skip("RTC-11..17", ...)` calls in
  `uart_test.cpp` left behind by the Wave E merge (the `check()` rows for
  those same IDs were already passing). BAUD-02 and BAUD-03 were converted
  from `skip()` to a `D-UNOBSERVABLE` block comment per
  `feedback_unobservable_audit_rule` — `uart.vhd:323-326` half-selective
  writes to the prescaler low 14 bits are not exposed to any VHDL read
  path, indirectly covered by BAUD-07's post-prescaler TX-empty latency
  assertion.
  **Reversed by GH #201 (2026-09-24): both are real `check()` rows now.**
  The D-UNOBSERVABLE verdict was a true statement about the VHDL — no port
  reads the low 14 prescaler bits back — applied to the wrong tier. These
  tests run against `UartChannel`, whose public `byte_transfer_ticks()` IS
  `prescaler * frame_bits`, so the stored value is observable as a period
  with no accessor added. And the claimed indirect coverage did not hold:
  BAUD-07 only measures that SOME prescaler took effect. Measured by
  mutation — replacing the bit7=0 branch with a whole-field store (which
  clears bits 13:7) fails BAUD-02 and BAUD-03 and **nothing else in the
  103-row suite**, so the low-half half-selective write had zero coverage
  before this change.

### Historical C-class bugs (fixed, retained for reference)

Two bugs documented in earlier revisions of this plan previously caused 12
FAILs in this suite; both were fixed on main long before the skip-reduction
plan executed:

- **`src/peripheral/i2c.cpp:101` false-STOP** — FIXED in commit `174fa56`
  (`fix(i2c): remove false STOP detection from write_scl`). `detect_start_stop()`
  was called from `write_scl` against a stale `prev_sda_`, so every
  `i2c_send_byte` tripped a spurious STOP on the first bit. Removing the
  `detect_start_stop()` call from `write_scl` unblocked 9 rows: I2C-P03,
  I2C-P05a, I2C-P05b, RTC-01, RTC-02, RTC-04, RTC-05, plus flow-through for
  RTC-06/07.
- **`src/peripheral/uart.cpp:299` select-register bit** — **never an emulator
  bug**; reverted by GH #253 together with the three rows that caused it.
  `uart.vhd:371` emits `"01000" & uart1_prescalar_msb_r` into an 8-bit
  `o_cpu_d` whose low 3 bits are the msb, so the literal is bits 7 DOWNTO 3 and
  the marker is **bit 6 (0x40)** — as `ports.txt:370` states in words and as
  `uart.vhd:280` and the C++ write path both use. The order of events is the
  lesson:
  1. The original suite asserted `(sel & 0x40) == 0x40` and the emulator agreed.
     Both correct.
  2. The Wave 2 rewrite of `test/uart/uart_test.cpp` (`c788166e`, 2026-04-15
     12:06) restated UART-SEL-02, SEL-05 and DUAL-02 to `0x08`, having read the
     literal as bits 4..0, and annotated the emulator's correct output as
     `(KNOWN EMULATOR BUG uart.cpp:299 uses bit 6 -> 0x40)`.
  3. `47ee7e2` (17:51 the same day) changed `uart.cpp` to `0x08` to match those
     rows, citing them as "unblocked".

  A row derived from a misreading declared correct code a bug, and the code was
  then changed to satisfy the row — the exact inversion of this plan's ground
  rule. Expected values come from the VHDL: never from the C++, and never from
  an existing test. SEL-08 is added because the three constant rows structurally
  could not have caught it.

## VHDL Source Files

| File | Role |
|------|------|
| `serial/uart.vhd` | Top-level dual-UART with register interface, FIFOs, status |
| `serial/uart_rx.vhd` | UART receiver state machine with noise rejection |
| `serial/uart_tx.vhd` | UART transmitter state machine with flow control |
| `serial/fifop.vhd` | FIFO pointer manager with fullness flags |
| `zxnext.vhd` lines 3227-3268 | I2C master (bit-banged via ports 0x103B/0x113B) |
| `zxnext.vhd` lines 2628-2639 | Port address decoding for I2C and UART |
| `zxnext.vhd` lines 3335-3421 | UART instantiation and multiplexing |

## Architecture

### Port Address Map (from VHDL decoding)

The UART port decode in `zxnext.vhd` line 2639:

```
port_uart <= '1' when cpu_a(15 downto 11) = "00010"
             and (cpu_a(10) xor (cpu_a(9) and cpu_a(8))) = '1'
             and port_3b_lsb = '1'
             and port_uart_io_en = '1'
```

The register select is `cpu_a(9 downto 8)`:

| Port | A[9:8] | uart_reg | Read | Write |
|------|--------|----------|------|-------|
| 0x143B | 00 | RX | RX data byte (or 0x00 if empty) | Prescaler LSB |
| 0x153B | 01 | Select | Prescaler MSB (bits 2:0) | UART select + prescaler MSB |
| 0x163B | 10 | Frame | Frame register | Frame register |
| 0x133B | 11 | TX/Status | Status register | TX data byte |

I2C ports (active when `internal_port_enable(10)` = 1):

| Port | Read | Write |
|------|------|-------|
| 0x103B | bit 0 = SCL pin state (ANDed with Pi I2C1 SCL) | bit 0 -> SCL output |
| 0x113B | bit 0 = SDA pin state (ANDed with Pi I2C1 SDA) | bit 0 -> SDA output |

### Dual UART Architecture (from uart.vhd)

Both UARTs share the four register ports. The active UART is selected by
writing bit 6 of the select register (port 0x153B). UART 0 = ESP (bit 6 = 0),
UART 1 = Pi (bit 6 = 1).

Each UART has:
- **RX FIFO**: 512 bytes deep (DEPTH_BITS = 9), backed by shared dual-port BRAM
- **TX FIFO**: 64 bytes deep (DEPTH_BITS = 6), backed by simple dual-port RAM
- **Prescaler**: 17-bit (3 MSB + 14 LSB), default = 0x000F3 (243 decimal = 115200 baud @ 28 MHz)
- **Frame register**: 8-bit, default = 0x18 (8N1)

### FIFO Flags (from fifop.vhd)

The `fifop` entity tracks `stored` (DEPTH_BITS+1 bits wide) and derives:

| Flag | Condition | DEPTH_BITS=9 (RX) | DEPTH_BITS=6 (TX) |
|------|-----------|--------------------|--------------------|
| empty | stored == 0 | 0 bytes | 0 bytes |
| full_near | stored[N] or (stored[N-1] and stored[N-2]) | >= 384 (3/4) | >= 48 |
| full_almost | stored[N] or stored[N-1:1] all ones | >= 510 (full-2) | >= 62 |
| full | stored[N] | >= 512 | >= 64 |

The FIFO advances read/write pointers on the **falling edge** of the
rd/wr signal (edge-triggered: `rd_advance = rd_dly and not i_rd and not empty`).

### Status Register (port 0x133B read)

From `uart.vhd` lines 358-361 (UART 0) / 375-377 (UART 1):

| Bit | Name | Source |
|-----|------|--------|
| 7 | rx_err_break | Break condition detected (held while condition exists) |
| 6 | rx_err_framing | Framing or parity error (sticky, cleared by reading TX/status port or FIFO reset) |
| 5 | rx_err_9bit | Bit 8 of RX FIFO entry AND rx_avail (9th bit stored with each byte) |
| 4 | tx_empty | TX FIFO empty AND TX not busy |
| 3 | rx_near_full | RX FIFO >= 3/4 full |
| 2 | rx_err_overflow | Overflow (sticky, cleared same as bit 6) |
| 1 | tx_full | TX FIFO full |
| 0 | rx_avail | RX FIFO not empty |

**Sticky error clearing**: Reading the TX/status register (port 0x133B) generates
a falling edge on `uartN_tx_rd` which clears both `rx_err_overflow` and
`rx_err_framing` flags. FIFO reset (via frame register bit 7) also clears them.

### Frame Register (port 0x163B)

| Bit | TX meaning | RX meaning |
|-----|------------|------------|
| 7 | Reset TX to idle (abort in-flight byte) | Reset RX to idle |
| 6 | Hold break (TX line low, cannot send) | Pause (wait in idle) |
| 5 | Enable HW flow control (CTS/RTR) | N/A (forced to 0 for RX) |
| 4:3 | Data bits: 11=8, 10=7, 01=6, 00=5 | Same |
| 2 | Parity enable | Same |
| 1 | 1=odd parity, 0=even parity | Same |
| 0 | 0=one stop bit, 1=two stop bits | Same |

Default: 0x18 = 8 data bits, no parity, 1 stop bit, no flow control.

### Select Register (port 0x153B)

Write format:

| Bit | Meaning |
|-----|---------|
| 6 | UART select (0 = UART 0/ESP, 1 = UART 1/Pi) |
| 4 | Prescaler MSB write enable |
| 2:0 | Prescaler MSB value (written to selected UART when bit 4 = 1) |

Read format:

| Bit | UART 0 | UART 1 |
|-----|--------|--------|
| 6 | 0 | 1 |
| 4 | 0 | 0 |
| 2:0 | prescaler MSB | prescaler MSB |

### Prescaler Configuration

The 17-bit prescaler = {3-bit MSB, 14-bit LSB}.

Writing port 0x143B (RX register port):
- If written byte bit 7 = 0: sets prescaler LSB bits 6:0
- If written byte bit 7 = 1: sets prescaler LSB bits 13:7

Writing port 0x153B with bit 4 = 1: sets prescaler MSB bits 2:0.

Default prescaler: MSB = 0b000, LSB = 0b00000011110011 (0x00F3).
Full 17-bit value = 0x000F3 = 243 decimal. Baud = 28000000 / 243 = ~115226 baud.

### I2C Bit-Bang (from zxnext.vhd)

The I2C master is purely bit-banged by the CPU:
- **Write port 0x103B**: bit 0 sets SCL output (1=tristate/high, 0=assert low)
- **Write port 0x113B**: bit 0 sets SDA output (1=tristate/high, 0=assert low)
- **Read port 0x103B**: returns 0xFE | (i_I2C_SCL_n AND pi_i2c1_scl) in bit 0
- **Read port 0x113B**: returns 0xFE | (i_I2C_SDA_n AND pi_i2c1_sda) in bit 0

Reset state: both SCL and SDA outputs = 1 (released/high).

Read values are latched on the **falling edge** of the CPU clock.
Write values are latched on the **rising edge** of i_CLK_28.

## Test Case Catalog

### Group 1: UART Select Register (port 0x153B)

| ID | Test | Expected |
|----|------|----------|
| UART-SEL-01 | Reset state: read select register | Returns 0x00 (UART 0 selected, prescaler MSB = 0) |
| UART-SEL-02 | Write 0x40 to select, read back | Returns 0x40 + prescaler MSB (`"01000"` at uart.vhd:371 is bits 7 DOWNTO 3, so the UART 1 marker is bit 6 — same bit the write side takes) |
| UART-SEL-03 | Write 0x00 to select, read back | Returns 0x00 (UART 0 re-selected) |
| UART-SEL-04 | Write 0x15 (bit4=1, bits2:0=101), read back with UART 0 | Returns 0x05 (prescaler MSB = 5) |
| SEL-05 | Write 0x55 (bit6=1, bit4=1, bits2:0=101), read back with UART 1 | Returns 0x45 (bit 6 for UART 1, prescaler MSB = 5) |
| SEL-06 | Hard reset clears prescaler MSB to 0 | After hard reset, read returns 0x00 |
| SEL-07 | Soft reset clears uart_select_r to 0 but preserves prescaler MSB | Prescaler MSB retained, select = 0 |
| SEL-08 | Read 0x153B and write the value straight back (the poll-and-restore a debug stub does) | The selected channel is unchanged — read-back marker and write-side select are the SAME bit, so the round trip is a no-op for both channels (GH #253) |

### Group 2: Frame Register (port 0x163B)

| ID | Test | Expected |
|----|------|----------|
| FRM-01 | Hard reset state: read frame | Returns 0x18 (8N1) |
| FRM-02 | Write 0x1B (8 bits, parity odd, 2 stop), read back | Returns 0x1B |
| FRM-03 | Frame applies to selected UART only | Write 0xFF to UART 0 frame, switch to UART 1, read frame returns 0x18 |
| FRM-04 | Bit 7 write resets FIFO | Write 0x98, verify TX/RX FIFOs are empty |
| FRM-05 | Bit 6 sets break on TX | Write 0x58, TX line held low, o_busy = 1 |
| FRM-06 | Frame bits 4:0 sampled at transmission start | Change frame mid-byte, verify original frame used |

### Group 3: Prescaler / Baud Rate (ports 0x143B write, 0x153B)

| ID | Test | Expected |
|----|------|----------|
| BAUD-01 | Default prescaler = 243 (115200 @ 28MHz) | Full 17-bit value = 0x000F3 |
| BAUD-02 | Write 0x33 to port 0x143B (bit7=0): sets LSB bits 6:0 = 0x33 | Prescaler LSB[6:0] = 0x33 and LSB[13:7] KEPT at its reset value 1, so the full LSB is 179. **LIVE since GH #201** — observed as a period through the public `UartChannel::byte_transfer_ticks()` (`prescaler * frame_bits`), with `frame_bits` recovered by dividing the reset period by the known reset prescaler 243 (`uart.vhd:319-320`) rather than assumed. `uart.vhd:322-324` |
| BAUD-03 | Write 0x85 to port 0x143B (bit7=1): sets LSB bits 13:7 = 0x05 | Prescaler LSB[13:7] = 0x05 with LSB[6:0] kept from BAUD-02, so the full LSB is 691; a following bit7=0 write replaces only 6:0 and keeps 13:7 = 5 (708). The 3-bit MSB (`uart.vhd:281-286`) is untouched throughout. **LIVE since GH #201.** `uart.vhd:322,325-326` |
| BAUD-04 | Write prescaler MSB via select register | Full prescaler = {MSB, LSB} concatenated |
| BAUD-05 | Prescaler applies to selected UART independently | UART 0 and UART 1 can have different baud rates |
| BAUD-06 | Hard reset restores default prescaler for both UARTs | Both = 0x000F3 |
| BAUD-07 | Prescaler sampled at start of TX/RX (not mid-byte) | Mid-byte change does not affect current transfer |

### Group 4: TX FIFO and Transmission

| ID | Test | Expected |
|----|------|----------|
| TX-01 | Write byte to port 0x133B when TX FIFO empty | Byte enters TX FIFO, TX begins |
| TX-02 | Write 64 bytes: FIFO full | Status bit 1 (tx_full) = 1 |
| TX-03 | Write 65th byte when full | Byte silently dropped (FIFO write gated by not full) |
| TX-04 | TX empty flag: requires FIFO empty AND transmitter not busy | Status bit 4 = 0 while last byte still shifting out |
| TX-05 | TX FIFO write is edge-triggered | Holding write signal high writes only one byte |
| TX-06 | Frame bit 7 resets TX FIFO and transmitter | Mid-transmission abort, TX returns to idle |
| TX-07 | Frame bit 6 (break): TX line held low, busy = 1, cannot send | Write to TX while break active is ignored |
| TX-08 | 8N1 frame: start(0) + 8 data bits (LSB first) + stop(1) | Correct bit pattern on TX output |
| TX-09 | 7E2 frame: start + 7 bits + even parity + 2 stops | Correct bit pattern |
| TX-10 | 5O1 frame: start + 5 bits + odd parity + 1 stop | Correct bit pattern |
| TX-11 | Flow control: bit 5 enabled, CTS_n=1 blocks TX start | TX waits in S_RTR state until CTS_n=0 |
| TX-12 | Flow control disabled: CTS_n ignored | TX proceeds regardless of CTS_n |
| TX-13 | Parity calculation: even parity (frame bit 1 = 0) | Parity bit = XOR of all data bits |
| TX-14 | Parity calculation: odd parity (frame bit 1 = 1) | Parity bit = NOT(XOR of all data bits) |

### Group 5: RX FIFO and Reception

| ID | Test | Expected |
|----|------|----------|
| RX-01 | Inject byte into RX: read port 0x143B | Returns received byte |
| RX-02 | Read empty RX FIFO | Returns 0x00 |
| RX-03 | Fill RX FIFO with 512 bytes | Status bit 0 (rx_avail) = 1, full flag set |
| RX-04 | RX FIFO overflow: 513th byte | Overflow sticky flag set (status bit 2) |
| RX-05 | Read advances RX FIFO pointer (edge-triggered) | Sequential reads return FIFO bytes in order |
| RX-06 | RX near-full flag at 3/4 capacity (384 bytes) | Status bit 3 = 1 |
| RX-07 | Frame bit 7 resets RX FIFO | After reset, rx_avail = 0, FIFO empty |
| RX-08 | Framing error: missing stop bit | Status bit 6 (sticky) set, byte discarded |
| RX-09 | Parity error | Status bit 6 (sticky) set, byte discarded |
| RX-10 | Break condition: all-zero shift register in error state | Status bit 7 = 1, held while condition exists |
| RX-11 | Error byte stored with 9th bit in FIFO | Status bit 5 = rx_err AND rx_avail |
| RX-12 | Noise rejection: pulse < 2^NOISE_REJECTION_BITS / CLK is filtered | Short glitch on RX line does not trigger start |
| RX-13 | RX state machine: pause mode (frame bit 6) | RX waits until pause cleared AND line high |
| RX-14 | RX variables sampled at start bit detection | Mid-byte config change does not affect current reception |
| RX-15 | Hardware flow control: RTR_n asserted when FIFO almost full | o_Rx_rtr_n = flow_ctrl_en AND fifo_full_almost |

### Group 6: Status Register Clearing

| ID | Test | Expected |
|----|------|----------|
| STAT-01 | Sticky errors (overflow, framing) persist across reads of RX | Errors remain set until cleared |
| STAT-02 | Reading TX/status port (0x133B read) clears sticky errors | Both overflow and framing flags cleared on falling edge of read |
| STAT-03 | FIFO reset (frame bit 7) clears sticky errors | Both overflow and framing flags cleared |
| STAT-04 | Status bits reflect correct UART (per select register) | Switch select, verify independent status |
| STAT-05 | tx_empty = tx_fifo_empty AND NOT tx_busy | While transmitting last byte, tx_empty = 0 |
| STAT-06 | rx_avail = NOT rx_fifo_empty | Reflects FIFO occupancy, not receiver state |

### Group 7: Dual UART Independence

| ID | Test | Expected |
|----|------|----------|
| DUAL-01 | UART 0 and UART 1 have independent FIFOs | Data written to UART 0 not visible in UART 1 |
| DUAL-02 | Independent prescalers | Different baud rates on each UART |
| DUAL-03 | Independent frame registers | Different framing on each UART |
| DUAL-04 | Independent status registers | Errors on UART 0 do not affect UART 1 status |
| DUAL-05 | UART 0 = ESP, UART 1 = Pi channel assignment | Verify RX/TX signal routing per zxnext.vhd |
| DUAL-06 | Joystick UART mode multiplexing | When joy_iomode_uart_en=1, UART RX/TX/CTS routed through joystick port |

### Group 8: I2C Bit-Bang (ports 0x103B, 0x113B)

| ID | Test | Expected |
|----|------|----------|
| I2C-01 | Reset state: SCL = 1, SDA = 1 (both released) | Read ports return bit 0 = 1 |
| I2C-02 | Write 0x00 to port 0x103B | SCL output = 0 (asserted low) |
| I2C-03 | Write 0x01 to port 0x103B | SCL output = 1 (released) |
| I2C-04 | Write 0x00 to port 0x113B | SDA output = 0 (asserted low) |
| I2C-05 | Write 0x01 to port 0x113B | SDA output = 1 (released) |
| I2C-06 | Read port 0x103B | Returns 0xFE | (SCL_pin AND pi_i2c1_scl) in bit 0 |
| I2C-07 | Read port 0x113B | Returns 0xFE | (SDA_pin AND pi_i2c1_sda) in bit 0 |
| I2C-08 | Only bit 0 is significant for write | Writing 0xFE to SCL port sets SCL = 0 (bit 0 = 0) |
| I2C-09 | Bits 7:1 always read as 1 | Read always returns 0xFE or 0xFF |
| I2C-10 | I2C port enable gated by internal_port_enable(10) | When disabled, I2C ports do not respond |
| I2C-11 | Pi I2C1 AND-gating: if pi_i2c1_scl = 0, SCL reads 0 | External Pi I2C can pull SCL low |
| I2C-12 | Reset releases both lines | After reset, both outputs = 1 |
| I2C-13 | NR 0xA0 bit 3 (`pi_i2c1_en`) gates GPIO 2/3 → I2C1 wired-AND mux | Reset default 0x00: pi_i2c1_scl/sda inputs must be ignored (mux opens). VHDL `zxnext.vhd:2280, 2309-2318`. skip — `i2c.cpp:171-185` has the wired-AND but no NR 0xA0 gate (see G138) |
| ~~I2C-14~~ | ~~EEPROM at 0x50 (write addr 0xA0): device ACKs~~ | **RETIRED 2026-09-24 (GH #201)** — the row's premise is not supported by the authoritative sources, and it has no VHDL oracle either way. The core models only the two bit-banged pins; the DEVICES on that bus are physical, so "an EEPROM ACKs" is a board fact, not a `zxnext.vhd` fact. The FPGA project's own port reference says what is on the bus: `cores/zxnext/ports.txt:334` — "a simple bit-banged i2c interface ... connected to the RTC, optionally to the PI GPIO (see nextreg 0xa0) and an internal connector" — no EEPROM; and the Issue-2 top level labels the pins "I2C (RTC and HDMI)" (`zxnext_top_issue2.vhd:136-138`). The claim of a 24LC256 at 0x50 appears to have come from the common DS1307 breakout module rather than from the Next. Modelling a speculative device would be inventing behaviour, and anything hung off the internal connector is by definition user hardware. I2C-01..12 cover every line the core actually drives; `I2cController::attach_device()` already takes any 7-bit address, so a future device needs no plan row to become reachable. No `check()` row exists. |

### Group 9: I2C Protocol Sequences (software-level)

These tests verify the emulator correctly supports the bit-bang sequences
that NextZXOS uses to communicate with the DS1307 RTC over I2C.

| ID | Test | Expected |
|----|------|----------|
| I2C-P01 | START condition: SDA high->low while SCL high | SDA transitions while SCL held high |
| I2C-P02 | STOP condition: SDA low->high while SCL high | SDA transitions while SCL held high |
| I2C-P03 | Send byte (8 clocks): MSB first, clock each bit | 8 SDA transitions with SCL toggling |
| I2C-P04 | Read ACK: release SDA, clock SCL, read SDA bit 0 | Returns 0 for ACK, 1 for NACK |
| I2C-P05 | Read byte (8 clocks): release SDA, read 8 bits | Each SCL high phase reads one SDA bit |
| I2C-P06 | Send ACK/NACK after read | Master drives SDA 0 (ACK) or 1 (NACK) |

### Group 10: DS1307 RTC Register Map

The DS1307 is an external I2C device at address 0x68 (0xD0 write, 0xD1 read).
These tests verify the emulator's RTC emulation responds correctly to I2C
transactions targeting the DS1307.

| ID | Test | Expected |
|----|------|----------|
| RTC-01 | Address 0xD0 write: device ACKs | SDA = 0 during ACK clock |
| RTC-02 | Address 0xD1 read: device ACKs | SDA = 0 during ACK clock |
| RTC-03 | Wrong address: device NACKs | SDA = 1 during ACK clock |
| RTC-04 | Write register pointer (0x00), read seconds | Returns BCD seconds (bits 6:0), CH bit 7 |
| RTC-05 | Read minutes (register 0x01) | Returns BCD minutes (bits 6:0) |
| RTC-06 | Read hours (register 0x02) | 24h mode: BCD hours (bits 5:0), bit 6 = 0 |
| RTC-07 | Read day-of-week (register 0x03) | Returns 1-7 |
| RTC-08 | Read date (register 0x04) | Returns BCD date (bits 5:0) |
| RTC-09 | Read month (register 0x05) | Returns BCD month (bits 4:0) |
| RTC-10 | Read year (register 0x06) | Returns BCD year (00-99) |
| RTC-11 | Read control register (0x07) | Returns control byte (OUT, SQWE, RS1, RS0) |
| RTC-12 | Write seconds register | Written value read back correctly |
| RTC-13 | Write hours in 12h mode (bit 6 = 1) | 12h format with AM/PM bit 5 |
| RTC-14 | Sequential read: auto-increment register pointer | Reading multiple bytes advances through registers 0-7 then wraps |
| RTC-15 | Sequential write: auto-increment register pointer | Writing multiple bytes advances register pointer |
| RTC-16 | Clock halt bit (seconds register bit 7) | CH=1 stops oscillator; CH=0 resumes |
| RTC-17 | NVRAM registers 0x08-0x3F (56 bytes) | Read/write general-purpose SRAM |
| RTC-18 | Snapshot in 12h mode preserves bit 6 + AM/PM bit 5 | DS1307 12h mode (`regs_[2]` bit 6 = 1) requires AM/PM bit 5; jnext `i2c.cpp:111` writes `regs_[2] = to_bcd(t->tm_hour)` unconditionally on every snapshot, silently flipping the register back to 24h encoding. skip — 12h preservation missing (see G161) |
| RTC-19 | Task 28 fixed-time mode (`--rtc`): snapshot encodes pinned datetime | `set_fixed_time()` pins the clock; snapshot_time() writes the pinned std::tm (BCD) to regs 0x00-0x06 instead of the host clock, incl. day-of-week from mktime |
| RTC-20 | Task 28 fixed-time survives `reset()` | Battery-backed DS1307 semantics; NextZXOS soft-resets mid-boot — post-reset snapshot must still encode the pinned datetime, not fall back to the host clock |
| RTC-21 | Task 28 fixed-time honours 12h mode | Pinned 15:00 + reg 0x02 bit 6 set → next snapshot encodes 0x63 (mode bit 6 + PM bit 5 + BCD 03) |
| RTC-22 | Task 28 `parse_rtc_datetime()` contract | Space and ISO-8601 'T' separators equivalent; timezone/DST-independent (DST-gap datetimes accepted — no mktime); leap years correct; rejects garbage, trailing characters, out-of-range fields, and invalid calendar dates (Feb 30, Feb 29 non-leap) |

### Group 11: UART IM2 Interrupt Integration

Per `zxnext.vhd:1930-1944, 1949-1950, 5615-5617, 6245` the IM2 vector map is
four vectors — UART 0 RX (vector 1), UART 1 RX (vector 2), UART 0 TX
(vector 12), UART 1 TX (vector 13). NR 0xC6 bits 2:0 gate UART 0
(rx_avail / rx_near_full / tx_empty); bits 6:4 gate UART 1. Bits 3 and 7
are reserved (read back as 0 per `zxnext.vhd:6245`). The rx_near_full
path is **not** a separate vector — it is OR-ed into vectors 1 and 2 so
near-full asserts even when the `rx_avail` enable bit (bits 1 and 5) is
clear, i.e. host software cannot opt out of near-full while keeping the
channel enabled. Note: `im2_int_unq` (NR 0x20 manual-assert,
`zxnext.vhd:1946-1947`) does NOT inject into UART vectors 1/2/12/13.

| ID | Test | Expected |
|----|------|----------|
| INT-01 | Vector 1 on UART 0 `rx_avail` (NR 0xC6 bit 0 set, bit 1 clear) | IM2 vector 1 fires on `uart0_rx_avail AND NOT nr_c6_210(1)` |
| INT-02 | Vector 1 on UART 0 `rx_near_full` (NR 0xC6 bit 1 set; fires even if bit 0 clear — the "override") | IM2 vector 1 fires via `uart0_rx_near_full OR ...` |
| INT-03 | Vector 2 on UART 1 `rx_avail` (NR 0xC6 bit 4 set, bit 5 clear) | IM2 vector 2 fires on `uart1_rx_avail AND NOT nr_c6_654(1))` |
| INT-04 | Vector 2 on UART 1 `rx_near_full` (NR 0xC6 bit 5 set) | IM2 vector 2 fires via near-full OR |
| INT-05 | Vector 12 on UART 0 `tx_empty` (NR 0xC6 bit 2 set) | IM2 vector 12 fires |
| INT-06 | Vector 13 on UART 1 `tx_empty` (NR 0xC6 bit 6 set) | IM2 vector 13 fires |
| INT-07 | Asymmetric vector-1 enable: NR 0xC6 bit 1=1, bit 0=0 (near-full only) on UART 0 RX | Vector 1 fires on `uart0_rx_near_full`, NOT on `uart0_rx_avail`. VHDL `zxnext.vhd:1941-1944`: `uart0_rx_near_full or (uart0_rx_avail and not nr_c6_int_en_2_0(1))`. skip — jnext fires on every byte; `uart.cpp:626-630` lacks request-shape mask (see G134) |

### Group 12: Port Enable Gating

| ID | Test | Expected |
|----|------|----------|
| GATE-01 | UART port enable (internal_port_enable bit 12) | When disabled, UART ports do not decode |
| GATE-02 | I2C port enable (internal_port_enable bit 10) | When disabled, I2C ports do not decode |
| GATE-03 | Enable controlled by NextREG 0x82-0x85 | Writing 0 to appropriate bit disables port |

### Group 13: NR 0xA0 Pi Peripheral Enable

VHDL `zxnext.vhd:1241, 2278-2281, 5080`: NR 0xA0 gates Raspberry Pi
GPIO routing onto UART1 / I2C1 / SPI0. Reset 0x00 → all off. Bits:
`[5]` `pi_uart_rxtx`, `[4]` `pi_uart_en`, `[3]` `pi_i2c1_en`. jnext
has no handler; UART1/I2C1 routing always on. SPI fan-out dormant
(no Pi SPI device); cross-link I2C bit 3 → Group 8 (I2C-13).

| ID       | Test                                             | Expected                                                   |
|----------|--------------------------------------------------|------------------------------------------------------------|
| NR_A0-01 | Reset default NR 0xA0 reads 0x00                 | All routes off (`zxnext.vhd:1241`). skip — no handler (see G135) |
| NR_A0-02 | Write NR 0xA0 = 0x10 (bit 4): `pi_uart_en` asserted | UART1 RX/TX exposed to Pi GPIO. skip — fan-out missing (see G135) |
| NR_A0-03 | Pi UART OFF: UART1 writes do NOT egress to GPIO 14/15 | `pi_uart_en` gates egress (`zxnext.vhd:2278-2281`). skip — integration tier; Pi-GPIO mux + NR 0xA0 handler missing (see G135) |

### Group 15: Task 27 C1 — byte-level tick() accumulator seam (2026-07-15)

`UartChannel::tick(N)` was rewritten from a per-master-cycle countdown
loop to closed-form arithmetic iterating once per byte boundary. Rows
live in `test/uart/uart_test.cpp` (group TX-C1), on a bare
`UartChannel` at hard-reset defaults (prescaler 243, uart.vhd:318-320;
frame 0x18 = 8N1, uart.vhd:297-299 → byte time 2430 master cycles).
Both designed mutations (idle-start consumes no cycle; completion at
timer==remaining missed via `>=`) were run and are caught.

| ID | Test | Expected |
|----|------|----------|
| TX-C1-ACC-01 | Single tick span crossing a byte boundary; subsequent boundaries probed to the single cycle | byte 2 emitted inside the span; byte 3 exactly at 2T; on_tx_empty exactly at 3T; tx_empty status bit set at end |
| TX-C1-ACC-02 | One tick(4T) span drains 4 queued FIFO bytes | 4 on_tx_byte inside the span (starts 0/T/2T/3T), still busy at 4T-1; completion + on_tx_empty exactly at 4T |

### Group 16: GH #265 — UART port accesses at their bus timing (2026-09-22)

`port_uart_dat` is reloaded from `uart_do` on every CLK_CPU falling edge
(`zxnext.vhd:3418-3423`), and an IN latches the reload made 2.5 T-states into
its I/O cycle (`t80na.vhd:214-222`): for IN A,(C) the UART after edge
start + 83. A write is taken on the CLK_28 edge after IORQ+WR assert
(`t80na.vhd:148-150`), start + 73 for OUT (C),A. The UART used to be ticked
only between instructions, so both saw it at the instruction's start. Rows
live in `test/uart/uart_integration_test.cpp` (group GH265-UART). The byte
time is the model's (243 × 10 = 2430 master cycles); the probes sit 48 / 52
cycles either side of the byte's end, so the rows pin the latch point, not the
byte time to the edge.

| ID | Test | Expected |
|----|------|----------|
| UART-RD-GH265-01 | byte written at edge 0 outside (ends on 2431); IN A,(C) of 0x133B starting at 2400 / 2300 | TX empty (bit 4) set / clear (pre-fix clear / clear) |
| UART-WR-GH265-01 | OUT (C),A to 0x133B starting at 5000 (taken on 5073, byte ends 7504); status IN loading at 7470 / 7600 | bit 4 clear / set (pre-fix set at 7470) |

### Group 17: NextPi on UART 1 (`--nextpi`)

The wire on the Pi GPIO header handed to the host as a `UartDevice` on UART 1
(design: `doc/design/NEXTPI-DESIGN.md`). The Pi's pins reach UART 1 only
through the NR 0xA0 GPIO mux (`zxnext.vhd:2278-2281`): bits 5 and 4 together
put UART 1 on GPIO 14/15 wired for a Pi, the value NextPi's `.pisend` writes
(0x30). Rows live in `test/uart/uart_posix_test.cpp` (group PI), POSIX-only
since GH #214, except PI-10..14, 16, 21..25, 27..29, 31, 33 and 38..44 (the
provisioner, the archive reader and pure policy functions), which run on every OS
in `test/uart/nextpi_test.cpp` since GH #331 (rows, IDs and assertions unchanged;
their fixtures are shared through `test/uart/nextpi_fixtures.h`). PI-71, PI-72 and PI-77..81
(the line-settings window, pure) are in `test/uart/uart_test.cpp` and PI-73 (the
console speed of the kernel line) in `nextpi_test.cpp`; PI-67..70, PI-74..76 and PI-82..89 are
in `uart_posix_test.cpp`; PIT-68..73 (the QMP monitor) in `nextpi_test.cpp`.
PI-01..05 drive the link over real FIFOs, like the JOY rows; each fails (does
not crash) when no link is attached, so removing `setup_pi_uart()` from `init()`
turns all five red, and removing the NR 0xA0 probe turns PI-02 red. PI-06..09
run `PiQemu` against a shell-script stand-in for QEMU; PI-10..14 run the NextPi
provisioner offline against a fake mirror whose archive the test builds; PI-15..27
cover the behaviours the PR #310 review found untested. None needs QEMU, a
network or a NextPi image.

| ID | Test | Expected |
|----|------|----------|
| PI-01 | NR 0xA0 = 0x30; host sends 4 bytes, guest transmits 3 on UART 1 | guest reads the host's bytes at 0x143B on UART 1; host receives the guest's; UART 0 RX empty; nothing dropped |
| PI-02 | NR 0xA0 = 0x00 / 0x10 / 0x20, one byte each way; then 0x30 | closed: nothing either way, 3 RX dropped + 3 TX disconnected counted; 0x30: one byte each way |
| PI-03 | guest transmits on UART 1 with the link attached | byte reaches the host; UART 1's unattached loopback does not echo it into its own RX FIFO |
| PI-04 | NR 0x0B = 0xB1 (joystick UART mode on UART 1), NR 0xA0 = 0x30 | Pi neither heard nor spoken to (`zxnext.vhd:3340-3341,3526-3531`); with NR 0x0B = 0 traffic flows |
| PI-05 | soft reset, then NR 0xA0 = 0x30 | same device still attached to UART 1; NR 0xA0 read 0x00 after reset (`zxnext.vhd:5080`); traffic flows |
| PI-06 | `PiQemu::build_args` / `audiodev_arg` for NextPi | raspi0, the directory's kernel/dtb/overlay, `-chardev pipe` on `-serial`, `-qmp pipe:<base>.qmp` (the Pi's speed is read there), no HMP monitor/display; audio `host` (the platform's default output), `none`, `wav:FILE` (commas doubled) |
| PI-07 | `PiQemu::start` with an unprepared directory, a missing QEMU binary, a QEMU that exits at once | each refused with its reason; nothing left running |
| PI-08 | `PiQemu::start` with a stand-in QEMU, then an Emulator on its FIFOs, NR 0xA0 = 0x30 | overlay created; guest reads `SUP> `; stand-in receives the guest's CR; stop takes < 2 s (SIGTERM) and removes the FIFOs |
| PI-09 | two Emulators in turn on the same running `PiQemu` (a hard reset) | the same process receives `A` then `B` |
| PI-10 | `nextpi::parse_release_listing` on an index with duplicates and `.md5` links; `compare_release` | each `NextPi-<name>.tar.gz` once; 1_100 > 1_93D > 1_93C, 1_9 < 1_10 |
| PI-11 | `nextpi::extract_tar_gz_entry` on a GNU tar.gz with a pax path and a base-256 size | the image written byte for byte; a missing suffix is an error naming it |
| PI-12 | `nextpi::provision` on an empty directory (fake mirror), then again | one confirm, `.md5` + archive fetched, image + kernel + dtb + `release` installed, archive deleted; second call: no confirm, no fetch |
| PI-13 | `nextpi::provision` declined; then with a wrong MD5 | Declined, nothing fetched or installed; Failed "MD5", archive deleted, nothing installed |
| PI-14 | provision 1_93D, add an overlay, provision `latest` (1_93D, 1_100 listed), then `latest` offline | 1_100 installed after asking, overlay gone; offline: Ok with 1_100 and a warning, no question |
| PI-15 | replay mode on: guest transmits, host sends; replay off: three frames, transmit | during: nothing to the host, `received()` 0; after: E1 E2 read by the guest, D3 reaches the host |
| PI-16 | `Emulator::warm_start_boot_config` of a config with both NextPi FIFO paths | both cleared; the SD image kept |
| PI-17 | `PiQemu::stop` on a stand-in that ignores SIGTERM, grace 300 ms | stop takes 300 ms..3 s; the stand-in is gone |
| PI-18 | start with LANG / LC_ALL = es_ES.UTF-8 in jnext | child has exactly one LANG and one LC_ALL, both C (other variables may carry the locale, e.g. GNOME's GDM_LANG); jnext's LANG unchanged |
| PI-19 | start with a file open at fd 57 without CLOEXEC | 57 not among the child's /dev/fd; fd 3 (the watchdog's pipe) closed in the child, probed with the shell's own `<&3` (`ls /dev/fd` would list its own directory descriptor as 3) |
| PI-20 | fork a holder that starts a PiQemu, SIGKILL it | the stand-in QEMU is gone within 3 s |
| PI-21 | provision with `space_needed` = max | Failed, "free" in the error, nothing fetched |
| PI-22 | extract "deep/name.img" via a GNU `L` record; "dir/x.img" via a ustar prefix | both found, bytes equal |
| PI-23 | `L` size ~2^64; `x` header of 2^40; entry of 2^40+1; pax `size=1099511627777` record | each Failed with its own bound's message ("an entry claims", "name/metadata record", "a pax size of"), no exception; the fixture tag contains none of those words |
| PI-24 | install 1_93D, then "latest" = 1_100 whose (MD5-valid) archive has no image | upgrade Failed; 1_93D still prepared, files intact, no `.part` |
| PI-25 | provision release "../escape", "a/b", "a b", ".hidden", "x?y=1" | each Failed "release name", no confirm, nothing fetched |
| PI-26 | start with a QEMU that exits at once (overlay created by qemu-img) | refused; overlay removed; qemu.log kept and named |
| PI-27 | `nextpi::start_outcome` for every (cli, provisioned, started) case | Started / Declined / Exit (cli) / WarnAndContinue (preference) |
| PI-28 | provision where (a) a directory holds `nextpi.img`'s name (stale marker 1_92), (b) a directory holds `release.part` | both Failed; (a) the old marker is gone; (b) the image is installed but no marker, not prepared |
| PI-29 | `parse_release_listing` with `.hidden`, `-rf`, a 65-digit name and 1_93D; provision `latest` with the 65-digit name listed | only 1_93D listed; 1_93D installed; the 65-digit name never fetched |
| PI-30 | `PiQemu::start` with TMPDIR=/nonexistent-jnext-tmpdir | false, "temporary directory" in the error, no exception, no overlay left |
| PI-31 | extract from a tar.gz whose `x` header holds `18446744073709551615 path=EVIL.img` | Failed "pax record overruns", no exception |
| PI-32 | start with a QEMU that exits at once, an overlay already present | refused; the overlay kept, contents unchanged |
| PI-33 | `PiQemu::child_environment` of PATH, LANG, LC_ALL, LANGUAGE, LC_ALL | PATH, LANGUAGE, LANG=C, LC_ALL=C — in that order, each once |
| PI-34 | start a stand-in that sleeps 1 s and exits 7 | `exit_status()` becomes a wait status with exit code 7 |
| PI-35 | descriptors open before and after a start | at least one new (the watchdog write end); every new one FD_CLOEXEC |
| PI-36 | RZX playback (50 empty frames) on: host sends E1, guest transmits D2; playback stopped: three frames, transmit D3 | during: nothing to the host, `received()` 0; after: E1 read by the guest, D3 reaches the host |
| PI-37 | pipe ends at fds 3, 57, 58 and the walk's last number (`fd_walk_limit(sysconf) - 1`; on macOS the highest usable below it, since `kern.maxfilesperproc` caps descriptors), all without CLOEXEC, and fds 0-2 without it; `mark_close_on_exec_except(58)`; the suite's own fd 3 and RLIMIT_NOFILE set aside and restored | 3, 57 and the last number FD_CLOEXEC; 58 and 0-2 not |
| PI-38 | (startup machine: ZX Next) `nextpi::start_request` for GUI/headless × --nextpi/--no-nextpi/none × preference on/off | CLI wins; GUI without CLI follows the preference; headless without CLI starts nothing; asked_on_cli only for --nextpi |
| PI-39 | after a valid `comment` record: `99 path=EVIL.img`; `18446744073709551615 path=EVIL.img`; `30 path=EVIL.img` with a `\n` placed in the header's padding at the 30th byte | each Failed "pax record overruns", no exception |
| PI-40 | after a valid record: `19 path=NextPi.imgX` (right length, no final `\n`) | Failed "pax record overruns" |
| PI-41 | after a valid record: `3\n\n`, then a valid `path` record (the first space is the next record's) | Failed "pax record overruns" |
| PI-42 | after a valid record: `4ab\n` (no space) | Failed "pax record overruns" |
| PI-43 | provision into a directory where a non-empty directory holds the name `release` | Failed "cannot install"; no `nextpi.img` installed |
| PI-44 | `valid_release_name` of 64 and of 65 `a`s | true, false |
| PI-45 | the same with no lists (the number walk); `fd_walk_limit` of -1, 0, 1024, 65536, 10^9 | 3, 57 and the last number marked; 58 and 0-2 not; 65536, 65536, 1024, 65536, 65536 |
| PI-46 | fd 57 open; `mark_close_on_exec_except(-1)`, then with lists {missing, `/dev/fd`}, then with none | returns `/proc/self/fd` (Linux) or `/dev/fd` (no /proc), then `/dev/fd`, then "" (the number walk); 57 marked each time |
| PI-47 | a pipe end at fd 57; the lowest free number learned; `open_descriptors` of /dev/fd and (where it exists) /proc/self/fd | each read; 57 listed; the lowest free number (the directory's own descriptor) not listed; the lowest free number unchanged after the read and after `mark_close_on_exec_except(-1, {list})` |
| PI-48 | `PiQemu` (default audio) with a stand-in that plays a 250 ms square wave into the wav FIFO, left ±16384 and right ±8192; Emulator with `pi_audio`; 3 frames at NR 0xA2 = 0x00, 5 at 0xC0 | args carry `wav,...,out.frequency=44100,out.channels=2,out.format=s16`; mixer swing <= 16 while closed; while open, the output's extremes are exactly -1024/+1024 left and -512/+512 right, so a channel swap or a one-step error in the 10-bit value fails (`i2s.vhd:177-180`, `zxnext.vhd:2674-2675`) |
| PI-49 | same, 8000 frames buffered: 2 frames replay mode, 2 frames RZX playback, 1 frame live | `available()` unchanged through replay and RZX; the replay produces no mixer samples at all (its audio path does not run); during RZX every sample of both channels is 0 (the I2S input at its rest value 0x200, `i2s.vhd:177-180`); once live, `available()` falls by exactly the number of mixer samples the frame produced (one Pi frame per output sample); the I2S latch reads 0x200 in both channels right after `init`, with and without `pi_audio` (`i2s_receive.vhd:129-130`) |
| PI-50 | `Emulator::warm_start_boot_config` of a config with `pi_audio` set | `pi_audio` cleared. jnext-only, no VHDL counterpart |
| PI-51 | `PiQemu` (default audio) with `$TMPDIR` nested so deep that `uart.out` fits in `PATH_MAX` but `uart.audio` does not | `start()` fails with an error naming `uart.audio`; no `audio()`, nothing running, the stand-in never spawned. jnext-only, no VHDL counterpart |
| PI-52 | `PiQemu::mixer_audiodev_arg("/t,mp/uart")` | exactly `wav,id=snd0,path=/t,,mp/uart.audio,out.frequency=44100,out.channels=2,out.format=s16`: the comma escaped for QEMU's option syntax. jnext-only, no VHDL counterpart |
| PI-54 | `PiQemu::build_args` with `Spec::audio = "host"`, and with it empty | `host`: `-audiodev` is the platform's default output (`pa,id=snd0`; on macOS `coreaudio,id=snd0,...`); empty: the mixer's wav FIFO. jnext-only, no VHDL counterpart |
| PI-53 | `PiQemu` with `Spec::audio = "none"` | the stand-in's args carry `none,id=snd0` and no `wav,id=snd0,path=`; `audio()` is null; no `uart.audio` FIFO in the runtime directory. jnext-only, no VHDL counterpart |
| PI-55 | `PiQemu` (default audio), a tone left ±16384 / right ±8192; Emulator with `pi_audio`, one live frame at NR 0xA2 = 0xC0; then reads in replay mode, during RZX playback and during RZX recording; then a snapshot save and load | live and during RZX recording (the recorder stores IN values): NR 0x2C ∈ {0xC0, 0x40}, NR 0x2E ∈ {0xA0, 0x60}, the recording reads equal the live ones; replay / RZX playback: 0x2C = 0x80, 0x2D = 0x00, 0x2E = 0x80 (the rest value 0x200); after the load the latch is 0x200 in both channels (`zxnext.vhd:6594-6603`) |
| PI-56 | Stand-in tone, both channels in phase at ±24576 (10-bit 0x380/0x080), flipping every 20 samples; NR 0xA2 = 0xC3; 200 port 0xFE reads, one per 100 stepped instructions; then a read in replay mode while the comparator is 1; then NR 0xA2 = 0xC2 | bit 6 equals `I2s::fe_ear()` at every read and takes both values; 0 in replay; 0 with bit 0 clear (`zxnext.vhd:2677-2690`, `:3459`) |
| PI-57 | Same tone; a WAV tape of a steady high level playing | bit 6 is the inverse of `fe_ear()` at every read and takes both values: tape XOR comparator (`zxnext_top_issue2.vhd:673`) |
| PI-58 | A steady tone (no flips), NR 0xA2 = 0xC3; instructions stepped from the comparator's edge | bit 6 is 1 at the edge and 30000 master cycles later, 0 (the issue-2 level, off) 34000 cycles later: 64 ticks of the 512-cycle membrane enable (`zxnext_top_issue2.vhd:663-677`, `symmetric_relaxation.vhd`) |
| PI-59 | As PI-56 with `cfg.silent` | the same 200 reads match `fe_ear()` and take both values: the Pi's samples are latched without the mixer. jnext-only: --silent has no VHDL counterpart |
| PI-60 | A Pi square wave (flips every 1500 frames), NR 0xA2 = 0xC3, NR 0x08 bit 0 (issue-2 keyboard) and OUT 0xFE MIC set before each read; instructions stepped from the comparator's FALL | bit 6 is 0 at the fall and 30000 master cycles later, 1 (the MIC level) 34000 later: the relaxed level is `zxn_issue2_fe_mic` (`zxnext_top_issue2.vhd:675-676`, `symmetric_relaxation.vhd`) |
| PI-61 | A steady high Pi level latched (t = 11) with NR 0xA2 = 0xC2 (bit 0 clear), the previous stamp aged past the hold, then NR 0xA2 = 0xC3 | bit 6 is 1 at the write and 30000 master cycles later, 0 at 34000: setting bit 0 is an edge (`zxnext.vhd:2677-2690`, `zxnext_top_issue2.vhd:663-677`) |
| PI-62 | Snapshot saved while `fe_ear()` is 1, then loaded; issue-2 keyboard and MIC set after the load | `fe_ear()` is 0 after the load (it is not in the stream) and bit 6 reads the relaxed MIC level 1 at once. jnext-only: snapshots have no VHDL counterpart |
| PI-63 | `cfg.silent`, a Pi ring of 8000 frames; two frames in rewind replay, then one live | `available()` unchanged after the replay, lower after the live frame. jnext-only: `--silent` and the replay have no VHDL counterpart |
| PI-64 | `start_tape_save` to a `.tzx`, a Pi square wave flipping every 20 frames, NR 0xA2 = 0xC3, five frames | the recorder holds 150..300 edges (about 220: one per comparator change): the MIC jack carries `pi_fe_ear` (`zxnext.vhd:6503`, `zxnext_top_issue2.vhd:673`) |
| PI-65 | an Emulator with a `PiAudio` (no stream), one frame each at NR 0xA2 = 0xC1, 0x01, 0x41, 0xC0 | `tape_mode()` is off at start, on after 0xC1 and 0x41, off after 0x01 (bit 0, I2S disabled) and 0xC0 (enabled, bit 0 clear): `feed_pi_audio` sets it from `I2s::ear_routed` on every pop (`zxnext.vhd:2677-2690`; the buffering is jnext-only) |
| PI-66 | an Emulator with a `PiAudio` on a FIFO; 11025 frames written and played out at NR 0xA2 = 0xC1, twice; then 4410 frames at 0xC0 | the `audio` logger records exactly 1 "Pi audio stopped while sent to EAR" warning after the first tape-mode underrun and 2 after the second (one per underrun, not one per silent pop after it); the music-mode underrun (counted) logs none (`zxnext.vhd:2677-2690` for the EAR route; the warning is jnext-only) |
| PI-67 | NR 0xA0 = 0x30, UART 1 prescaler 14 (2,000,000 baud, `.pisend`'s second probe); guest transmits `0D 03 03 0D 04 04`; then prescaler 243 and `0D` | host receives nothing for the six; `tx_line_mismatch()` = 6, `tx_disconnected()` = 0; after 243 the host receives exactly `0D`. A 2 Mbaud frame (140 ticks) ends before a 115200 receiver's first data sample (1.5 bit times = 365 ticks), so no `^C` reaches the Pi. jnext-only for the Pi side |
| PI-68 | NR 0xA0 = 0x30, prescaler 14; host sends `53 55 50 3E 20`, 3 frames; then prescaler 243, host sends `41`, 3 frames | guest reads nothing at 14; `rx_line_mismatch()` = 5, `link().dropped()` = 0, `delivered()` = 0; then exactly `41`, no stale bytes (derivation below) |
| PI-69 | 1000 host bytes queued, one frame at prescaler 243 and, on a fresh emulator, at 14 | bytes consumed (`delivered() + rx_line_mismatch()`) equal in both runs (+-1) and within +-2 of frame master cycles / 2431: the Pi sends 8N1 at 115200 = 10 x 28e6/115200 ticks a byte whatever UART 1 is set to |
| PI-70 | NR 0xA0 = 0x00 and prescaler 14: host sends `E0`, guest transmits `F0`, 2 frames | `dropped()` = 1, `tx_disconnected()` = 1, both mismatch counters 0 (`zxnext.vhd:2278-2281`: no wire, no line to mismatch) |
| PI-71 | `PiUartDevice::carries` (GuestLine at clk28 28 MHz, the boot line 1667/0x70) with framing 0x18 at prescalers 0, 230, 231, 243, 248, 255, 256, 257, 258, 14, 122, 131071, 2194, 2096 | Pi to guest true exactly for 231, 243, 248, 255, 256, 257; guest to Pi true exactly for 231, 243, 248, 255, 256 (2194 and 2096 are 32-bit overflow probes) |
| PI-72 | `carries` (boot line, 28 MHz) at prescaler 243, framing 0x18, 0x38, 0x1A, 0x1C, 0x19, 0x1D, 0x10, 0x08, 0x00, 0x58, 0x98 | guest to Pi true for all with bits 4:3 = 11, false for 0x10, 0x08, 0x00; Pi to guest true only for 8N1 (`frame & 0x1D` = 0x18: 0x18, 0x38, 0x1A, 0x58, 0x98) |
| PI-73 | `PiQemu::build_args` on the FIFO and the socket transport | the `-append` value contains `console=ttyAMA0,115200 ` (`PiUartDevice::kConsoleBaud`). jnext-only, no VHDL counterpart |
| PI-74 | a `uart` log capture; two bytes each way at prescaler 14, then the same at 243 | exactly one line naming "115176" (the Pi's PL011 divisor for the 115200 console) and "UART 1" at 14, none at 243. jnext-only, no VHDL counterpart |
| PI-75 | NR 0xA0 = 0x30; prescaler 243 with framing 0x1C (parity on): guest sends `41`, host sends `42`; then framing 0x18 and prescaler 257: guest sends `43`, host sends `44` | first: the host receives `41` and the guest reads nothing (`tx_line_mismatch()` 0, `rx_line_mismatch()` 1); second: the host receives nothing and the guest reads `44` (`tx_line_mismatch()` 1, `rx_line_mismatch()` 1): the two directions use their own windows and framing rules |
| PI-76 | prescaler 14, the guest sends nothing, host sends `41 42` over 3 frames | `rx_line_mismatch()` = 2, `tx_line_mismatch()` = 0, exactly one log line naming "115176" and "UART 1". jnext-only |
| PI-77 | `pi_byte_ticks` for {1667,0x70}, {208,0x70}, {64,0x70} at 28 MHz; {1667,0x56}, {1667,0x7A}, {1667,0x00}; {1667,0x70} and {0x3FFFFF,0xFF} at 33 MHz | 2431, 303, 93; 2431, 2917, 1702; 2865, 8650750 (no 32-bit wrap). Oracle: PL011 TRM baud and LCR_H layout; the QEMU table of GH #649 |
| PI-78 | `clk28_hz` for NR 0x11 = 0..7 | 28000000, 28571429, 29464286, 30000000, 31000000, 32000000, 33000000, and 7 -> 28000000 (nextreg.txt 0x11; zxnext.vhd:5208-5217) |
| PI-79 | `carries` both ways, a Pi at divisor 208 (921600 baud), prescalers 1..40 at 28 MHz, 28571429 Hz and 33 MHz; divisor 64 at 28 MHz | true exactly for 29..32, 30..32, 34..37; 9 at 3 Mbaud |
| PI-80 | `carries` at divisor 1667, prescaler 243, 28 MHz, framing 0x00..0x1F against LCR_H 0x56 (7E1), 0x78 (8N2), 0x52 (7O1), 0xF6 (8 bits, stick) | Pi to guest: 7E1 only 0x14, 8N2 0x18..0x1B, 7O1 only 0x16, stick none; guest to Pi at 7E1: 0x10..0x17 (7 data bits) |
| PI-81 | `carries` and `pi_byte_ticks` for divisors 0, 26, 63 at prescalers 243 and 14 | false both ways; ticks >= 1 |
| PI-90 | `carries` at the exact edges of both sampling windows (equal sides, 8N1, 28 MHz, found by search) | to guest: early edge carries, late edge does not; to Pi: early edge carries, late edge does not |
| PI-91 | 3000 queued Pi bytes at 921600, NR 0x11 = 1 (28571429 Hz), one frame | consumed = frame_ticks / 310 (not / 303) |
| PI-92 | 600 bytes drained in the frame the reading switches 115176 -> 921600, Next at 243 | all heard; the frame consumes frame_ticks / 2431, not all 600 |
| PI-93 | 1000 bytes dropped at a closed NR 0xA0 gate over 3 frames, Pi switched to 921600, 600 more, gate opened | first batch's rest crosses at 243; the 600 are all lost (mismatch 600) |
| PI-94 | peer loss discards the queue; Pi at 921600; 10 bytes from the new peer, Next at 243 | all 10 lost (mismatch 10) |
| PI-95 | no firmware boot: power-on NR 0x11 (0), prescaler 243 | NR 0x11 = 0; both directions cross |
| PI-82 | scripted `PiLineSource`: 115176, prescaler 243, host `4F 4B` in the frame whose reading shows 921600; then prescaler 30, host `50 4F 4E 47`; then 243, host `58` | the first two cross; the last is lost (`rx_line_mismatch` 1). Kills "judge by the later reading only" |
| PI-83 | prescaler 30, source 115176, host `51` in the frame whose reading shows 921600 | crosses (only the later reading carries it). Kills "earlier reading only" |
| PI-84 | prescaler 243, the reading that shows 921600 also writes `4E` to the host FIFO | `4E` is lost in the following frame (`rx_line_mismatch` 1). Kills "read before the drain" |
| PI-85 | source 921600, 3000 host bytes, one frame at prescaler 30 and on a fresh emulator at 243 | consumed equal +-1 and within +-2 of the frame ticks / 303. Kills "pace at the console rate" |
| PI-86 | source 921600: guest sends `41` at 30, `42` at 243; source back to 115176, `43` at 243 | host gets `41`, not `42` (`tx_line_mismatch` 1), then `43`. Kills "judged by the boot line" |
| PI-87 | source 921600, NR 0x11 = 1 then 0 (config mode): guest sends at 29 and 31 | 29 lost and 31 heard at 28571429 Hz; 29 heard at 28 MHz. Kills "clk28 fixed" |
| PI-88 | a failing source, then a source reporting divisor 0 | the last line stands (both ways at 30); divisor 0 carries nothing either way, both counters count. Kills "a failed reading resets to the boot line" |
| PI-89 | 5 live frames (2 with the gate closed), 3 host bytes before a frame, 2 replay and 2 RZX frames | 5 readings, one per live frame; the reading sees the 3 bytes already drained; none while inert |

**Derivation of PI-71 / PI-72** (`serial/uart_rx.vhd`). S_IDLE leaves on `Rx = '0'` (233-234); S_START
loads `prescaler/2` (184) and leaves on its expiry (241-242); S_BITS, S_PARITY and S_STOP_1 each reload
`prescaler` (185-186). Without resync the stop bit is sampled 9.5 receiver bit periods after the start
edge. In every state but S_START the first edge of a period reloads the timer with `prescaler/2` (188-190),
so the receiver re-centres on the sender's edges. S_STOP_1 samples `Rx`: low goes to S_ERROR (262-266), and
"a received byte that is accompanied by an error is thrown away" (33). A byte is received when the sample
falls inside the sender's stop bit. With M = 28,000,000, b = 115200, T = M/b and P the guest's prescaler:

- Pi sends, guest receives. Byte 0x00 has no edge before the stop edge at 9T: sample at 9.5P >= 9T, i.e.
  `18 M <= 19 P b`, P >= 231. Byte 0xFF has its only edge at T: sample at T + 8.5P < 10T, i.e.
  `17 P b < 18 M`, P <= 257 (0x00 gives the same bound through D7 at 8.5P < 9T). Every other byte is looser.
  Window [231, 257].
- Guest sends, Pi receives (a PL011 counts from the start edge, no mid-frame resync): `9 <= 9.5 T / P < 10`,
  i.e. `18 P b <= 19 M < 20 P b`, P in [231, 256].

At P = 14 the guest samples at 9.5 x 14 = 133 ticks, inside the Pi's 243-tick start bit (no edges): S_ERROR,
discarded (PI-68). Framing: S_PARITY (254-260) and S_STOP_2 (272-278) sample the Pi's stop bit or the next
start bit, so the guest accepts only 8N1 from the Pi; the Pi (a Linux tty at 8N1) needs 8 data bits from
the guest.

**Generalised derivation (GH #649; PI-77..81).** The Pi's bit is T = M * D / (4 * 48 MHz) ticks of the
guest's clock M (NR 0x11's clk28), D = 64 * IBRD + FBRD. With n = 1 + data bits + parity bit (the bit
slots before the stop bit) and m = n + guest stop bits - 1, P the guest's prescaler:

- Pi sends, guest receives: byte 0x00 (no edge): `(2n + 1) P >= 2n T`; byte 0xFF (one edge at T): the last
  stop sample at `T + (m - 0.5) P` must precede the end of the Pi's stop bits: `(2m - 1) P < 2 (n + Pi stop
  bits - 1) T`. The framing must agree (data bits, parity enable, parity sense with no Pi stick parity,
  guest stop bits <= Pi's). n = 9, one stop bit each gives PI-71's `18 M <= 19 P b` and `17 P b < 18 M`.
- Guest sends, Pi receives: the PL011 samples its first stop bit at `(n_pi + 0.5) T` after the start edge, which
  must fall in the guest's bit of that number: `n_pi P <= (n_pi + 0.5) T < (n_pi + 1) P`; only the data bits must
  agree (Linux delivers a byte flagged with a parity or frame error while INPCK is off).
- `pi_byte_ticks` = (1 + data bits + parity + stop bits) * M * D / (4 * 48 MHz), rounded to nearest.

### Companion suite — `test/uart/nextpi_test.cpp`

Portable launcher rows (GH #316, `# os: all`). The
socket transport and the Windows launch, run natively on Linux and macOS and under
wine. The QEMU stand-in is a program (`nextpi_qemu_stub.cpp`) copied as
`qemu-system-arm[.exe]` / `qemu-img[.exe]`. Oracles: RFC 1321; qemu(1) 10.2
`-chardev socket` and QEMU's `char-socket.c` (host defaults to 0.0.0.0, a listener
waits for a client unless `wait=off`, the listener re-arms after a disconnect);
`zxnext.vhd:2278-2281`; the `JoyUartLink` contract. The provisioner rows
listed in Group 17 moved here in GH #331, and PIT-16..23 cover the Pi audio path on every OS.

| ID | Stimulus | Expected |
|----|----------|----------|
| PIT-01 | `md5_file` of "", "abc", "message digest", 1 048 577 x 'a', a missing file | d41d8cd98f00b204e9800998ecf8427e, 900150983cd24fb0d6963f7d28e17f72, f96b697d7cb7938d525a2f31aaf161d0, 6f0555ac53cecbf068d354c08863805a, "" |
| PIT-02 | `build_args(spec, port)` | `-chardev socket,id=pi,host=127.0.0.1,port=N,server=on,wait=off,nodelay=on`, `-serial chardev:pi`, `-monitor none` and `-qmp stdio` (Windows) / `-qmp pipe:.qmp` (POSIX), the raspi0 arguments of PI-06, no `pipe,` |
| PIT-03 | `audiodev_arg("host")` | the host back-end per OS: `dsound,id=snd0` (Windows), `coreaudio,...` (macOS), `pa,id=snd0` |
| PIT-04 | Emulator on `pi_uart_tcp_port`; host listener sends `SUP> `; guest sends CR; NR 0xA0 = 0x30 | guest reads `SUP> `, host gets CR, UART 0 quiet, `describe()` is `TCP 127.0.0.1:N` |
| PIT-05 | no listener for over 2 s, a guest byte sent, then a listener appears | no fault, nothing discarded; then both directions flow and the early byte arrives |
| PIT-06 | peer closed with unread data (reset) with a byte pending; two guest bytes (`Y`, `V`) sent right after; then `Z`; second, third and fourth peers | the dead peer's byte and the undeliverable `Y` discarded (`unsent()` 1), no fault; the second peer receives exactly `VZ` (the dead socket was dropped, so `V` reconnects); an orderly close seen by a read is reconnected; a reset seen by a read with nothing queued is no fault and reconnects |
| PIT-07 | `link_config` for the socket and FIFO transports on a config pre-filled with the other transport's stale values; an Emulator with both the FIFO pair and a port (POSIX); `warm_start_boot_config` | port or the two paths, never both (stale ones cleared); with both set the FIFO pair wins; the warm-start config has neither, machine kept |
| PIT-08 | end to end, NextPi directory `nextpi dir,1`, QEMU found on PATH | overlay created, recorded argv == `build_args(spec, port, runtime_base())`, `SUP> ` heard, CR received, orderly stop in < 2 s |
| PIT-09 | a rebuilt Emulator from the same `link_config` | same stand-in pid, received `AB` |
| PIT-10 | QEMU absent; a directory named like QEMU on PATH; QEMU exiting at once; `qemu_binary` = the stand-in's path without `.exe` | "qemu-system-arm not found" twice, "exited at once", nothing running; the extension-less path starts (Windows completes `.exe`) |
| PIT-11 | a QEMU ignoring the orderly stop, grace 300 ms | killed, `stop()` returns in 300..1800 ms |
| PIT-12 | a QEMU exiting 7 on its own | `exit_status()` decodes to 7 |
| PIT-13 | the process holding the launcher killed outright | QEMU gone within 3 s (watchdog / job kill-on-close) |
| PIT-14 | an inheritable pipe holding `JNEXTMAG` open in jnext | the child cannot read it |
| PIT-15 | parent `LANG`/`LC_ALL` (any letter case on Windows) | the child has exactly `LANG=C` and `LC_ALL=C`; parent unchanged |
| PIT-16 | `build_args` with `Spec::audio` empty and with `host`, `uses_mixer` for each | empty: the mixer's wav back-end (`mixer_audiodev_arg`) and `uses_mixer` true on every OS; `host`: the host output (pa / coreaudio / dsound), never the mixer. jnext-only, no VHDL counterpart |
| PIT-17 | `PiQemu::start` on the socket transport with `Spec::audio` empty, the stand-in as QEMU | the stand-in's `-audiodev` is the wav FIFO at 44.1 kHz s16 stereo, `audio()` is non-null and `link_config` hands it to the Emulator. Linux/macOS: in a runtime directory that exists while QEMU runs and is removed after, nothing in the cwd; Windows: `\\.\pipe\jnext-pi-<pid>-<n>.audio`, which the stand-in could `fopen` (`audio` record `opened`) and which is gone once `stop()` has returned. jnext-only, no VHDL counterpart |
| PIT-18 | stand-in QEMU writing a tone into the audio path of a real `start()`; the Emulator from `link_config`; NR 0xA2 = 0x00 then 0xC0 | `i2s.vhd:177-180`, `zxnext.vhd:2674-2675`, MX-06/07 x4: gate shut: swing <= 16 both channels; open: exactly left -1024..+1024, right -512..+512; `-audiodev` is the wav one. The end to end of PI-48 on every OS (a named pipe, written by another process, on Windows) |
| PIT-19 | a writer that sends a header, a frame and 2 stray bytes and leaves; a second writer with a header and 2205 frames | MX-34 on every OS: the second header is skipped, the stray bytes are not glued to it: `available()` 2206, then the frames pop exactly. jnext-only |
| PIT-20 | 200 000 frames written with nothing popping | the writer finishes within 5 s; `frames_received` 131072 (`kCapacity`), `frames_dropped` 68928; the next pop flushes (dropped 200000). MX-33 + MX-42 on every OS. jnext-only |
| PIT-21 | `close()` with no writer ever connected, and with a connected silent writer; then `open` on the same name | each `close()` < 1000 ms; the name can be served again (a leaked Windows pipe handle would refuse it). jnext-only |
| PIT-22 | the writer has left | over 1 s: < 100 ms CPU (`nxs::process_cpu_ms`), so no spinning on any OS; <= 60 writer-gone reads (POSIX ~50, which bounds its poll rate; Windows 1) and <= 60 wakeups (`idle_reads`: on Windows each return of the reader's one wait, so a timed poll in it shows; a poll built elsewhere is not seen). jnext-only |
| PIT-23 | the audio pipe cannot be made (Windows: every candidate name held by a one-instance server; POSIX: `$TMPDIR` so deep that `<base>.audio` is one byte past `PATH_MAX`) | `start()` fails naming the pipe (`jnext-pi-<pid>-` / `uart.audio`), `audio()` null, no QEMU spawned. PI-51 for the portable launcher. jnext-only |
| PIT-24 | a QEMU ignoring the orderly stop, grace 300 ms, every launcher poll sleep stretched 5x (`Spec::poll_sleep`) and counted | killed, `stop()` returns in 300..600 ms and the stretched sleep ran at least once during `stop()`: the grace is elapsed time, not a count of sleeps (GH #355). jnext-only, no VHDL counterpart |
| PIT-25 | a healthy QEMU, `start()` with every launcher poll sleep stretched 5x and counted | returns in 300..1000 ms (Windows 1000..2500 ms) after 1..2 stretched sleeps (Windows 1..5), so the window is neither counted in polls nor shortened: the startup window is elapsed time, not a count of polls (GH #355). jnext-only, no VHDL counterpart |
| PIT-26 | `PiQemu::find_programs` with the stand-in staged as `qemu-system-arm` / `qemu-img` on PATH: (a) neither, (b) QEMU only, directory without `overlay.qcow2`, (c) QEMU only, directory with it, (d) both, (e) QEMU given by path with PATH empty | (a) false, error starts `qemu-system-arm not found`; (b) false, `qemu-img not found`; (c) true, `qemu_img` empty; (d) and (e) true, both programs the stand-ins (GH #357: asked before NextPi is offered or downloaded). jnext-only, no VHDL counterpart |
| PIT-27 | an empty NextPi dir holding the mirror's `NextPi-1_93D.tar.gz` and its `.md5`; `provision` | `Ok`, no confirm, nothing fetched, image and both boot files installed, archive and `.md5` deleted (GH #358). jnext-only, no VHDL counterpart |
| PIT-28 | the same with the archive alone | only the mirror's `.md5` fetched, no confirm, installed (GH #358). jnext-only, no VHDL counterpart |
| PIT-29 | a download seam that copies the whole archive then reports `produced no file` (the WinHTTP backend on a >= 4 GiB file); then a healthy second `provision` | first `Failed`, archive byte-identical and `.md5` still there; second `Ok`, nothing fetched, one confirm in total (GH #358). jnext-only, no VHDL counterpart |
| PIT-30 | archive truncated to half beside the correct `.md5`; declined, then accepted | declined: one confirm naming the archive and `MD5`, archive untouched, nothing fetched; accepted: `.md5` and archive fetched, installed (GH #358). jnext-only, no VHDL counterpart |
| PIT-31 | `unprepared_reason` on image-only, no-marker, empty-marker and complete dirs; `provision` on the image-only dir, declined | names `kernel.img` missing / `release` / empty / "" ; the confirm text contains `kernel.img` (GH #358). jnext-only, no VHDL counterpart |
| PIT-32 | 1_93D installed with an overlay, `NextPi-1_100.tar.gz` + `.md5` in the dir, release `1_100`, accepted | one confirm without "about 6 GB", `Ok` 1_100, nothing fetched, overlay gone (GH #358). jnext-only, no VHDL counterpart |
| PIT-33 | `NextPi-1_93D.tar.gz.part` (1000 B) + its resume record (total 2000, the mirror URL) in an otherwise empty dir; declined | one confirm saying jnext continues it and naming the `.part`, no MD5 note, nothing fetched, `.part` and record untouched (GH #358). jnext-only, no VHDL counterpart |
| PIT-34 | a download seam that leaves `.part` + record (1000 of 2000) and fails | error contains `continues next time`; the archive name is not created, the `.part` remains (GH #358). jnext-only, no VHDL counterpart |
| PIT-35 | a NextPi dir holding `NextPi-1_93D.tar` and a `NextPi-1_93D/` folder with an .img (the reporter's manual unpack); declined | one confirm containing `cannot be used`, `nextpi.img` and `missing` (GH #358 review). jnext-only, no VHDL counterpart |
| PIT-36 | a dir with only the provisioner's fetch files (archive `.part` + record, `.md5`, `.listing.html.part`); then `nextpi.img.part` added | no `cannot be used` for the first; `cannot be used` for the second (GH #358 review). jnext-only, no VHDL counterpart |
| PIT-37 | an archive alone, no `.md5` beside it and none on the mirror; declined | one confirm saying `cannot check` the archive; `Declined`, nothing installed, archive byte-identical (GH #358 review). jnext-only, no VHDL counterpart |
| PIT-38 | a complete `NextPi-1_93D.tar.gz.part` + record + the `.md5` | promoted to the archive with no request, installed with no confirm, `.part` and record gone (GH #358 review). jnext-only, no VHDL counterpart |
| PIT-39 | a truncated archive + correct local `.md5`, replacement accepted; the busy seam counts md5 calls | every md5 hash happens inside a "Checking the NextPi download" busy call, none outside (GH #358 review). jnext-only, no VHDL counterpart |
| PIT-40 | a complete `.part` + record + `.md5`; the archive's name is a non-empty directory (promotion fails) | `Failed`, error contains `the complete download is kept in`, no confirm, `.part` and record kept (GH #358 review 2). jnext-only, no VHDL counterpart |
| PIT-41 | a good archive + a wrong local `.md5`, replacement accepted | `Ok`, only the mirror's `.md5` fetched, installed (GH #358 review 2). jnext-only, no VHDL counterpart |
| PIT-42 | an archive alone, first `.md5` fetch fails, second works, accepted | `Ok`, every hash inside the "Checking" busy call (GH #358 review 2). jnext-only, no VHDL counterpart |
| PIT-43 | a NextPi archive transfer through the real backend against a loopback server that goes silent halfway (backend tick 200 ms, stall timeout 2 s); then the same server healthy and a second `provision` | the first is `Failed` with `NextPi download failed: stalled: no data received for 2 s` and `kept and the download continues next time`, leaving a resumable `.part` of exactly that half; the second asks for the rest with `Range: bytes=<half>-` and the `If-Range` ETag and installs (GH #358). jnext-only, no VHDL counterpart |
| PIT-44 | the archive fetch fails with `stub: no route` and leaves nothing | the error is exactly three lines: `NextPi download failed: stub: no route`, `  URL: <the archive address the seam was asked for>`, `  nothing was kept, so it is downloaded from the beginning next time` (GH #385). jnext-only, no VHDL counterpart |
| PIT-45 | PIT-34's fixtures: a failed archive fetch that left a resumable `.part` (1000 of 2000 bytes and its record), and one that left a COMPLETE `.part` (its rename failed) | the third line is `the 0.0 GB fetched so far are kept and the download continues next time`, or `the complete download is kept in <the .part> and is used next time`, each after the reason and the URL line (GH #385). jnext-only, no VHDL counterpart |
| PIT-46 | the `.md5` fetched before the archive fails with a 404, or the mirror answers it with a page that holds no MD5 | `cannot fetch the MD5 checksum of NextPi 1_93D: <the server does not have this file (HTTP 404) / the file holds no MD5>`, `  URL: <the .md5 address>`, `  the NextPi download did not start`; the archive is never requested (GH #385). jnext-only, no VHDL counterpart |
| PIT-47 | an archive already in the folder that cannot be checked, the user declining: (a) no local `.md5` and the mirror's fetch fails; (b) PIT-41's wrong local `.md5`; (c) no local `.md5` and the mirror's is a page without an MD5 | the question contains (a) `jnext cannot check <archive>: there is no MD5 beside it, and the mirror's could not be used: stub: no route`, a `  URL: <the .md5 address>` line and a blank line; (b) `): it is incomplete or damaged.` and a blank line; (c) as (a) with `the file holds no MD5`: no full stop is glued to the address (GH #385). jnext-only, no VHDL counterpart |
| PIT-48 | `latest` with the release list unreadable: (a) mirror offline, nothing installed; (b) offline, 1_100 installed; (c) the list fetched but listing no release, nothing installed | (a) `Failed`: `cannot read the list of NextPi releases: Could not resolve hostname`, `  URL: <mirror>/`, `  nothing was downloaded`; (b) `Ok` with 1_100 and no question, the warning being the same two lines and `  jnext uses the installed NextPi 1_100`; (c) `Failed` with the reason `the page lists no NextPi release` (GH #385). jnext-only, no VHDL counterpart |
| PIT-49 | PI-13's corrupt download (the `.md5` holds zeros) | `NextPi download failed: the download does not match its MD5 (got <digest>, expected 00000000000000000000000000000000)`, the archive's URL line and `the corrupt download was removed, so it is downloaded from the beginning next time`; the archive is removed (GH #385). jnext-only, no VHDL counterpart |
| PIT-50 | 1_93D installed, 1_100 wanted, the user answers No: with 1_100 not in the folder, and with its archive and `.md5` already there | `Ok` with 1_93D, an EMPTY warning (the answer is the user's own, so no dialog follows it) and nothing fetched; the log says `NextPi: kept the installed NextPi 1_93D (1_100 not downloaded)`, or `(1_100 not installed)` in the second case (GH #385). jnext-only, no VHDL counterpart |
| PIT-51 | `provision()` with a recording `ShortFetchFn`, a recording `ProgressFn` option and a download wrapper: (a) `latest`, 1_100 listed, nothing installed, the user agrees; (b) an archive in the folder with no `.md5` anywhere, the user declining; (c) no `ShortFetchFn` (as in these tests) | (a) the labels recorded are exactly `Reading the list of NextPi releases...` then `Fetching the NextPi checksum...`, the addresses are the mirror's index and the `.md5`'s, the listing and `.md5` fetches got the `ProgressFn` the seam handed over, and the archive download is not wrapped (no third label, it keeps the `progress` option); (b) the check's `.md5` fetch is wrapped, with its address, and its label comes before the question; (c) the short fetches get no `ProgressFn` at all and the archive keeps `progress` (GH #385; the GUI side is SDD-06..09, the console's PIT-52..56). jnext-only, no VHDL counterpart |
| PIT-52 | `provision()` with `CliShortFetch` (the console) on a fake clock: "latest", 1_100 listed, nothing installed, the release list and the checksum each taking 300 ms | installs; nothing on the console and nothing in the log (the usual sub-second fetch) (GH #385). jnext-only, no VHDL counterpart |
| PIT-53 | the same with (a) the list and the checksum each taking 1500 ms; (b) a quick list and a checksum of 1500 ms; (c) a list of 800 ms and a checksum of 300 ms | (a) two lines, `Reading the list of NextPi releases... <the index>` then `Fetching the NextPi checksum... <the .md5>`, on the console and in the log as information; (b) only the checksum's; (c) nothing: each fetch counts from its own start (GH #385). jnext-only, no VHDL counterpart |
| PIT-54 | the release list answers nothing for 5 s after 1200 ms, then fails | the console and the log carry the list's line and then the dialog's stalled note (`Stalled: no data received for 5 s ... jnext gives up after 30 s`, a warning in the log); the failure is reported as before, with the address (GH #385). jnext-only, no VHDL counterpart |
| PIT-55 | the archive download gets no data for 5200 ms, `progress` a `sdcard::CliProgress` for NextPi | the stalled note once, through the progress option; the short-fetch console says nothing for the archive (GH #385). jnext-only, no VHDL counterpart |
| PIT-56 | `make_cli_progress()` and a default `CliShortFetch`, only the stream and the clock the test's, the uart log captured | NextPi's display heads its line `Downloading NextPi:`, says nothing without a length, and says the stalled note after a stalled line; the log carries `NextPi: ` + the short fetch's line at information level and `NextPi: ` + the note as a warning (GH #385). jnext-only, no VHDL counterpart |
| PIT-57 | `PiQemu::split_extra_args`: `-serial telnet::2357,server,nowait`; `"  -a \t -b\n-c  "`; `-a\r-b`; empty text; blanks only | `{-serial, telnet::2357,server,nowait}`; `{-a,-b,-c}`; `{-a,-b}`; `{}`; `{}`, each returning true (GH #407). jnext-only, no VHDL counterpart |
| PIT-58 | the splitter with quotes: `-name 'my pi'`; `-name "my pi"`; `'a"b'`; `"a'b"`; `ab'c d'"e"f`; `'' x ""`; `x''` | `{-name, my pi}`; `{-name, my pi}`; `{a"b}`; `{a'b}`; `{abc def}`; `{"", x, ""}`; `{x}` (GH #407). jnext-only, no VHDL counterpart |
| PIT-59 | the splitter with backslashes and shell characters: `C:\Users\Jo Doe\pi.img`; `'C:\Users\Jo Doe\'`; `a\ b`; `$HOME ~ ;|* \`id\`` | `{C:\Users\Jo, Doe\pi.img}`; `{C:\Users\Jo Doe\}`; `{a\, b}`; `{$HOME, ~, ;|*, \`id\`}`: no escapes, no expansion (GH #407). jnext-only, no VHDL counterpart |
| PIT-60 | the splitter with `-name 'my pi`, `a "b`, `'a' 'b` (output pre-filled with `stale`), then `'"'` and `"'"` | false, output empty, `unterminated ' quote (it opens at character 7)`, `unterminated " quote (it opens at character 3)`, `unterminated ' quote (it opens at character 5)`; the last two return true with `{"}` and `{'}` (GH #407). jnext-only, no VHDL counterpart |
| PIT-61 | `build_args` for the FIFO and the socket transport with `Spec::extra_args = {-serial, telnet:127.0.0.1:2357,server,nowait, -name, my pi}`; and with none | the extras are the last four arguments, in order, the rest equals the no-extras list, jnext's `chardev:pi` precedes the extra `-serial`; with none the list is 22 arguments (GH #407). jnext-only, no VHDL counterpart |
| PIT-62 | `start()` through the real spawn with extras holding a space, an embedded `"`, `$HOME;*` and a backtick, a trailing backslash, an empty argument and `-serial` | the stand-in's recorded arguments end with exactly those six, byte for byte, and equal `build_args` (POSIX: the watchdog's `"$@"`; Windows: `quote_arg` read back by the stand-in's CRT) (GH #407). jnext-only, no VHDL counterpart |
| PIT-63 | `nextpi::merge_settings` with a saved set, no flags; each `--nextpi-*` flag alone; every flag given an empty value | no flag: the saved set unchanged; one flag replaces its own setting and no other; an empty value replaces a saved one with the empty default (GH #407). jnext-only, no VHDL counterpart |
| PIT-64 | `nextpi::given_flags` with no flag, with `--nextpi-dir` and an empty `--nextpi-audio`, and with all five | none; `--nextpi-dir`, `--nextpi-audio` in that order; all five in the fixed order, each once, an empty value included (main.cpp warns about each when NextPi is not enabled) (GH #407). jnext-only, no VHDL counterpart |
| PIT-65 | `nextpi::start_request` with the startup machine: GUI preference on for ZX Next, 48K, 128K, +3, Pentagon; preference off on 48K; `--nextpi` on 48K and Pentagon (preference off and on); `--no-nextpi` on 48K; headless `--nextpi`; headless preference on | the preference alone starts it only on the ZX Next and is `held_for_machine` on every other machine; `--nextpi` starts it on any machine (asked_on_cli); `--no-nextpi`, a headless session and a cleared preference are never held (GH #419). jnext-only, no VHDL counterpart: the Pi header's UART is decoded in every personality (NR 0x83 bit 4, zxnext.vhd:2420) |
| PIT-66 | `build_args` for the FIFO and the socket transport with no extras and with `{-serial, telnet:..., -name, my pi}` | exactly one `-device` of jnext's own, value `usb-audio,audiodev=snd0,buffer=16384,port=1` (QEMU 10.2.2 measured: without `port=` it inserts an 8-port hub that costs 6-8x idle CPU; GH #489). jnext-only, no VHDL counterpart |
| PIT-67a | extras `{-device, usb-net,netdev=n0, -netdev, user,id=n0}` | any device option keeps QEMU's hub: `-device` value has no `port=` (QEMU 10.2.2 refuses a USB device with no free port; the rule is deliberately coarse, a wrong "yes" only costs CPU), extras last in order, `extra_args_may_add_device` true (GH #489) |
| PIT-67b | extras `{-device, driver=usb-kbd}` | as PIT-67a |
| PIT-67c | extras `{-usbdevice, keyboard}` | as PIT-67a |
| PIT-67d | extras `{--device, usb-hub}` | as PIT-67a |
| PIT-67e | extras `{-name, x}` | no device option: `port=1`, extras last, helper false |
| PIT-67f | extras `{-device, id=k,driver=usb-kbd}` | QEMU 10.2.2: `port=1` exits 1 ("no free ports"), hub starts; hub kept |
| PIT-67g | extras `{-device, {"driver":"usb-kbd"}}` (JSON) | as PIT-67f |
| PIT-67h | extras `{-device, u2f-passthru}` | USB device without the `usb-` prefix; as PIT-67f |
| PIT-67i | extras `{--usbdevice, keyboard}` | as PIT-67a |
| PIT-67j | extras `{-readconfig, x.cfg}` | a file JNEXT cannot read; hub kept |
| PIT-67k | extras `{-name, x, -device}` | trailing bare option, no value: hub kept, no out-of-range read |
| PIT-67l | extras `{-name, x, --device}` | as PIT-67k |
| PIT-67m | extras `{-device, loader,file=x}` | not USB, hub still kept (coarse rule) |
| PIT-68 | `PiMonitor` over an in-memory QMP: greeting, `qmp_capabilities` answered, then a reading whose reply is preceded by an event and a foreign id and split across 7-byte reads | first request `qmp_capabilities`, then exactly one `human-monitor-command` `xp /3wx 0x20201024`; {1667, 0x70} |
| PIT-69 | hostile replies (1 MiB line, bad JSON, not an object, string id, another id, `return` an object, 2 and 4 words, `0xZZ`, 9 hex digits, `-0x1`, no address, an error), each followed by a good one | no reading, no crash, buffer <= 4 KiB, the good reply parses; IBRD 0x12345 masked to 16 bits |
| PIT-70 | a QMP that never answers, wait 20 ms | first call false after >= 19 ms (< 1 s), the next three < 5 ms and write nothing; a late reply is discarded by id and the next request is answered |
| PIT-71 | the launched stand-in's QMP (FIFOs on POSIX, stdio on Windows/wine), its `pl011` file `1a 03 70`, `03 10 70`, `1a 03 56` | {1667,0x70}, {208,0x70}, {1667,0x56} |
| PIT-72 | an Emulator built by `link_config`, stand-in at `03 10 70` | the Emulator reaches the 921600 line; guest byte at prescaler 30 reaches the Pi, at 243 does not (`tx_line_mismatch` 1) |
| PIT-73 | `link_config` before and after start; `warm_start_boot_config` | `pi_monitor` null, then the launcher's monitor; cleared for the recording boot |
| PIT-74 | a reply after its request timed out, taken by a call whose own request is unanswered | that call returns no reading; a later request answered in time gives 1667, not the late 208 |
| PIT-75 | a transport that never runs dry, reply wait 0 | one call reads at most 64 KiB + one read; line buffer within 4 KiB |

Functional row `nextpi-link-func`: the real binary starts the stand-in QEMU, the
launcher's link is attached to UART 1 over the platform's transport (the FIFO pair,
or `TCP 127.0.0.1:<the port QEMU was given>`), the overlay exists and QEMU is stopped
the orderly way.

## Special Handling

### FIFO Edge-Triggered Semantics

The `fifop` entity uses edge detection for read and write advances:

```
rd_advance = rd_dly AND (NOT i_rd) AND (NOT empty)
wr_advance = wr_dly AND (NOT i_wr) AND (NOT full)
```

This means the pointer advances on the **falling edge** of the rd/wr signal
(signal goes from 1 to 0), not on the rising edge. The test harness must
correctly model this: a port read/write pulse must go high then low, and the
FIFO advances on the low transition.

### RX FIFO Write Priority

From `uart.vhd` line 798:

```
uart0_rx_fifo_we <= uart0_rx_avail_d AND (NOT uart0_rx_fifo_full)
                    AND (NOT uart0_rx_rd) AND (NOT uart0_tx_rd);
```

CPU reads (rx_rd, tx_rd) block FIFO writes for one cycle. This ensures the
BRAM read port is available for the CPU with priority over the UART receiver.

### Overflow Detection

Overflow is detected when a new byte arrives (`rx_avail`) while the previous
byte has not yet been written to the FIFO (`rx_avail_d` still high):

```
uart0_status_rx_err_overflow <= uart0_status_rx_err_overflow
    OR (uart0_rx_avail AND uart0_rx_avail_d);
```

### Error Byte Storage

Each RX FIFO entry is 9 bits wide. Bit 8 = `status_rx_err` (overflow OR
framing error) at the time the byte was received. Status register bit 5
reflects bit 8 of the current FIFO head entry AND rx_avail.

### TX FIFO Draining

The TX module automatically drains the TX FIFO:

```
uart0_tx_en <= '1' when uart0_tx_busy = '0' AND uart0_tx_fifo_empty = '0'
```

When the transmitter finishes one byte and the FIFO is not empty, the next
byte is immediately loaded. The TX FIFO write is also edge-triggered:

```
uart0_tx_fifo_we <= uart0_tx_wr AND (NOT uart0_tx_wr_d) AND NOT uart0_tx_fifo_full
```

### Baud Rate Timer Resynchronization (RX)

The RX baud rate timer has a mid-bit resynchronization feature. When a signal
edge is detected mid-bit (Rx_e = 1) and the timer has not already been updated,
the timer is reset to half the prescaler value. This improves tolerance of
baud rate mismatch:

```
elsif state /= S_START and Rx_e = '1' and rx_timer_updated = '0' then
    rx_timer <= '0' & rx_prescaler(PRESCALER_BITS-1 downto 1);
    rx_timer_updated <= '1';
```

## Test Harness Design

### UART Test Harness

The UART test harness should:

1. **Provide a loopback or injection interface**: Allow test code to inject
   bytes into the RX path and capture bytes from the TX path without requiring
   actual serial hardware.

2. **Model the port I/O cycle**: Each port read/write must correctly model the
   edge-triggered semantics (signal goes high for one cycle, then low).

3. **Track FIFO state**: Maintain internal counters to verify FIFO fullness
   flags match expected values at each step.

4. **Verify status register bits independently**: Each status bit should be
   tested in isolation and in combination.

### I2C/RTC Test Harness

The I2C test harness should:

1. **Model the open-drain bus**: Both master and slave can pull SDA/SCL low.
   The read value is the AND of all drivers (wired-AND).

2. **Implement DS1307 slave emulation**: Respond to I2C transactions at
   address 0x68 with proper ACK/NACK, register pointer auto-increment,
   and BCD time register format.

3. **Verify bit-bang timing**: Ensure SCL/SDA transitions occur in the
   correct order for valid I2C protocol.

## File Layout

```
test/
  uart_i2c/
    uart_fifo_test.cpp        # FIFO pointer and flag tests
    uart_register_test.cpp    # Port read/write, select, frame, prescaler
    uart_txrx_test.cpp        # TX/RX data path, framing, parity
    uart_status_test.cpp      # Status register bits, sticky errors, clearing
    i2c_bitbang_test.cpp      # I2C port read/write, protocol sequences
    rtc_ds1307_test.cpp       # DS1307 register map, BCD time, NVRAM
  CMakeLists.txt              # Updated: new test executables + CTest
doc/design/
  UART-I2C-TEST-PLAN-DESIGN.md   # This document
```

## How to Run

```bash
# Build
cmake --build build -j$(nproc) 2>&1 | tail -5

# Run UART/I2C tests standalone
./build/test/uart_fifo_test
./build/test/uart_register_test
./build/test/uart_txrx_test
./build/test/uart_status_test
./build/test/i2c_bitbang_test
./build/test/rtc_ds1307_test

# Run full regression suite (includes all tests)
bash test/regression.sh
```

## Summary

| Group | Tests | Coverage |
|-------|------:|----------|
| UART Select Register | 7 | Channel selection, prescaler MSB, reset |
| Frame Register | 6 | Framing modes, reset, break |
| Prescaler / Baud Rate | 7 | 17-bit prescaler, split writes, defaults |
| TX FIFO and Transmission | 14 | FIFO capacity, edge-trigger, framing, flow control, parity |
| RX FIFO and Reception | 15 | FIFO capacity, errors, noise rejection, flow control |
| Status Register Clearing | 6 | Sticky flags, clear-on-read, independence |
| Dual UART Independence | 6 | Separate FIFOs, config, status, routing |
| I2C Bit-Bang | 14 | Port I/O, enable gating, reset, pin AND-logic (+G138/G139) |
| I2C Protocol Sequences | 6 | START/STOP, byte send/receive, ACK/NACK |
| DS1307 RTC | 18 | Address, registers, BCD time, NVRAM, auto-increment (+G161) |
| IM2 Interrupt Integration | 7 | RX/TX interrupt sources, enable control (+G134) |
| Port Enable Gating | 3 | NextREG 0x82-0x85 port disable |
| NR 0xA0 Pi Peripheral Enable | 3 | UART1/I2C1 Pi GPIO routing (G135) |
| GH #265 port timing | 2 | Status read and TX write at their bus cycle |
| **Total** | **~114** | |

## Coverage notes (moved from the traceability matrix, GH #196)

The matrix is a generated artifact now and carries no prose of its own; it
links here instead. These notes were written alongside the rows they explain.

Hosts integration-tier rows for the UART/I2C subsystem (full Emulator wiring, dual-port + I2C bit-bang). Runs at `25 / 25 pass / 0 fail / 0 skip`. The suite reports no skips: the G135 NR 0xA0 Pi-UART-routing row this paragraph used to call a skip is `NR_A0-03` below, which reads `missing` — it is asserted nowhere at all, which is a larger gap than a skip, not a smaller one. The first 13 IDs listed below are additionally listed in the parent `## UART+I2C/RTC` table above; the five `DEV-*` rows are not — they are the `UartDevice` attach/detach seam GH #25 branch 1 added here, whose backend on UART 0 is the emulated ESP-01 traced in the three `## ESP-01 …` sections below. The four `ESP-*` rows are the G39 placeholders GH #25 branch 5 closed: they re-home here from `uart_test.cpp`'s WONT comments, and unlike `DEV-*` they drive the real `ThreadedEsp` that `--esp` builds rather than a stub. `ESP-03` is deliberately RESTATED — the NR 0x02 bit-7 reset line is latched and read back but drives no device reset in v1.0 (design doc §4.2, §10).
