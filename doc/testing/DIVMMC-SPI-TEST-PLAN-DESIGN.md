# DivMMC + SPI Compliance Test Plan

VHDL-derived compliance test plan for the DivMMC and SPI subsystems of the
JNEXT emulator. All specifications are extracted directly from the FPGA VHDL
sources (divmmc.vhd, spi_master.vhd, zxnext.vhd).

## Purpose

DivMMC provides memory-mapped overlay (ROM and RAM banks) for the SD card
interface, with an automap mechanism that automatically activates/deactivates
based on instruction fetches at specific addresses. SPI provides the byte
exchange protocol for SD card communication. Both subsystems are critical for
NextZXOS boot and SD card access.

## Current status

Rewrite in Phase 2 per-row idiom merged on main 2026-04-15 (`task1-wave2-divmmc`).
Updated 2026-04-17 (commit `d4ea4e1`):

- **123 plan rows** mapped 1:1 to test IDs.
- **67/67 live pass (100%)**, 0 fail, 56 skip.
- **Previously failing, now fixed**:
  - **SX-03**: SPI pipeline delay implemented. `read_data()` returns previous `rx_data_`.
  - **SX-05**: `write_data()` captures MISO via `receive()` (changed from void to uint8_t).
  - **ML-05**: Pipeline delay fix covers the reset path — first read returns
    `miso_dat`'s power-on value 0x00. **Corrected 2026-09-24 (GH #201)**: this
    bullet said 0xFF and named `ishift_r`; the row is about `miso_dat`, and 0xFF
    is the value of the `i_reset` clause (`spi_master.vhd:162-163`) that never
    fires because `i_reset` is hardwired `'0'` at `zxnext.vhd:3285`. The row
    itself was re-pinned to 0x00 by V12-DIVMMC-01-NIT on 2026-05-10; this line
    was not followed through.
  - **SS-10**: Test bug fixed — was using 0x12 which matches VHDL SD card branch; changed to 0x00.
  - E3-04, E3-07, E3-08, EP-02/03/11, NR-01/02/05, SS-09/SS-11: fixed in prior sessions.
- **Skips**: 56 rows as measured then. Genuinely unreachable — NMI lifecycle (NM-01..08), RETN hook (DA-06, IN-03), instant-vs-delayed pipeline (DMC-TM-01..04, TM-05), `automap_reset` vs `set_enabled` distinction (DA-08, NA-03), SRAM address ladder (SM-01..07), MISO priority ladder (SPI-MX-01/02/05), SPI state counter / SCK / MOSI pin (SX-06..10, ST-01..08), NR 0x09 bit 3 clear mapram (E3-05). **Four of those are no longer skips and four more are retired — see the GH #201 note below; this sentence is left as the historical snapshot it was.**

> **GH #201 (2026-09-23): SM-01..05 are live rows now, not skips.** The
> "unreachable" verdict above rested on jnext keeping DivMMC ROM and RAM in
> private buffers with no physical page offset. That stopped being true on
> 2026-07-09, when the NextZXOS-boot fix made the Next's DivMMC ROM a view of
> SRAM page 0x08 and its RAM a view of pages 16-31 (`Emulator::init` calls
> `set_rom_backing(ram_.page_ptr(0x08))` / `set_ram_backing(ram_.page_ptr(16))`)
> — which is exactly the VHDL ladder the rows describe. Nobody re-checked the
> verdict when the premise changed. See §11.
>
> SM-06/07 stay unreachable for a different and still-current reason: they need
> expansion-bus ROMCS, which jnext does not model at all (G45).
>
> **GH #201 (2026-09-24), second pass.** Four more rows moved, and the same
> failure mode explains three of them: a skip rationale written against a
> premise that later changed, and never re-checked.
>
> * **SS-08 is LIVE**, in `divmmc_integration_test.cpp`. Its rationale said
>   the config_mode signal was not modelled; `SpiMaster::set_flash_cs_enable`
>   and `nr_03_config_mode` both landed 2026-05-09. It is a chip-select
>   decode row, and the chip-select register is fully modelled.
> * **SPI-MX-02 is LIVE**, in `divmmc_test.cpp`. Its rationale bundled it
>   with SPI-MX-01 as "Flash + RPI out of scope"; but the RPI chip-selects
>   ARE addressable (`kMaxDevices = 4` covers CS 0..3), so the mux arm's
>   routing is checkable even without a Pi peripheral to put behind it.
> * **SPI-MX-01 is RETIRED** — genuinely blocked, and for a sharper reason
>   than "out of scope": CS bit 7 is outside `kMaxDevices`, so no Flash
>   device can be attached at all.
> * **SPI-MX-05 is RETIRED** — the competing state has no producer. The
>   port-0xE7 decoder emits only single-select patterns, so the cascade's
>   priority can never be exercised by any guest.
>
> **SM-06/07 are struck in the §11 table rather than left as prose**, so the
> generator stops reporting them as an open backlog they are not.
>
> **GH #201 (2026-09-24), owner decision — the SPI-master FSM cluster is WONT.**
> The remaining 17 `missing` rows (`SX-06..10`, `ST-01..08`, `ML-01`/`ML-02`/
> `ML-04`/`ML-06`) are struck in §13-§15. They are not blocked on a premise that
> changed; they describe a bit-level FSM jnext deliberately does not have, and
> the owner decided not to build one. Rationale, risk and the cheaper
> G137-only alternative are recorded in the "GH #201 — the SPI-master FSM
> cluster" section at the end of this document. DivMMC+SPI `missing` is now 0.

## Architecture

### Test harness

A dedicated test harness (`divmmc_spi_test.cpp`) exercises the DivMMC and SPI
subsystems through direct port I/O and memory fetch simulation. The harness
needs:

1. **CPU emulation** -- ability to trigger M1 fetches at specific addresses to
   exercise automap activation/deactivation.
2. **Port I/O** -- read/write ports 0xE3, 0xE7, 0xEB.
3. **Memory inspection** -- verify which memory bank is mapped at 0x0000-0x1FFF
   and 0x2000-0x3FFF after automap events.
4. **SPI mock** -- simulate SD card MISO responses to verify the byte exchange
   pipeline.

### Test data format

Each test case specifies:
- Test name
- Initial state (port registers, NextREG values, automap state)
- Action (M1 fetch at address, port write, port read)
- Expected state (mapped banks, port read values, automap held flag)

## File Layout

```
test/
  divmmc_spi/
    divmmc_spi_test.cpp    # Test runner
  CMakeLists.txt           # Updated: new executable + CTest registration
doc/design/
  DIVMMC-SPI-TEST-PLAN-DESIGN.md   # This document
```

## Test Case Catalog

### 1. Port 0xE3 -- DivMMC Control Register

Port 0xE3 controls conmem, mapram, and bank selection. VHDL reference:
`zxnext.vhd` lines 4173-4190.

| ID   | Test | Notes |
|------|------|-------|
| E3-01 | Reset clears port 0xE3 to 0x00 | All bits zero on reset |
| E3-02 | Write 0x80: conmem=1, mapram=0, bank=0 | Bit 7 directly writable |
| E3-03 | Write 0x40: mapram latches ON permanently | Bit 6 is OR-latched: `cpu_do(6) OR port_e3_reg(6)` |
| E3-04 | Write 0x00 after mapram set: mapram stays 1 | mapram cannot be cleared by port write |
| E3-05 | mapram cleared by NextREG 0x09 bit 3 | `nr_09_we` with `nr_wr_dat(3)=1` clears bit 6 |
| E3-06 | Write bank 0x0F: bits 3:0 select bank 0-15 | 16 banks of 8K = 128K DivMMC RAM |
| E3-07 | Read port 0xE3 returns `{conmem, mapram, 00, bank[3:0]}` | Bits 5:4 always read as 0 |
| E3-08 | Bits 5:4 of write are ignored | Only bits 7, 6, 3:0 are stored |

**Reset-domain rows for conmem (GH #191).** E3-01 covers a *generic* reset of
the bare `DivMmc` object. It does not distinguish hard from soft reset, and
GH #190 showed both of those were claimed only by traceability rows grafted
onto other tests. The two rows below are the real coverage. They are **hosted
in `test/nextreg/nextreg_integration_test.cpp` (group `Reset-Domain`)** — the
bare-`DivMmc` tier has a single `reset()` and cannot express the distinction,
which only exists at the Emulator tier (soft = `Emulator::soft_reset()`; hard =
NR 0x02 b1 raises a deferred request the host services with
`emulator_cold_boot()`, Task 70).

VHDL: `zxnext.vhd:4176-4177` clears the whole `port_e3_reg` on `reset='1'`
(conmem is bit 7, `:4181`/`:4154`). `zxnext.vhd:1730` makes `reset` the core's
only reset, and `zxnext_top_issue2.vhd:840` defines it as
`reset_hard or reset_soft` (`:2310` wires it to `i_RESET`) — so the VHDL clears
conmem on **both**, and each jnext path needs its own row because they are
different code.

| ID         | Test | Notes |
|------------|------|-------|
| RSTD-E3-01 | RESET_SOFT clears conmem and the whole port 0xE3 register | Port 0xE3 ← 0x8F, then NR 0x02 ← 0x01: `conmem()` false, port reads 0x00 |
| RSTD-E3-02 | RESET_HARD clears conmem via the host cold boot | NR 0x02 ← 0x02 only raises the deferred request (conmem still set); `emulator_cold_boot()` then clears it |

### 2. DivMMC Memory Paging -- conmem Mode

When conmem=1 (bit 7 of port 0xE3), DivMMC memory is forcibly mapped
regardless of automap state. VHDL reference: `divmmc.vhd` lines 88-101.

| ID   | Test | Notes |
|------|------|-------|
| CM-01 | conmem=1, mapram=0: 0x0000-0x1FFF = DivMMC ROM | `rom_en` asserted, read-only |
| CM-02 | conmem=1, mapram=0: 0x2000-0x3FFF = DivMMC RAM bank N | Bank from port_e3_reg(3:0) |
| CM-03 | conmem=1, mapram=1: 0x0000-0x1FFF = DivMMC RAM bank 3 | ROM replaced by RAM bank 3 |
| CM-04 | conmem=1, mapram=1: 0x2000-0x3FFF = DivMMC RAM bank N | Bank from port_e3_reg(3:0) |
| CM-05 | conmem=1: 0x0000-0x1FFF is read-only | `rdonly=1` when page0=1 |
| CM-06 | conmem=1, mapram=1, bank=3: 0x2000-0x3FFF is read-only | `rdonly=1` when mapram=1 AND bank=3 |
| CM-07 | conmem=1, mapram=1, bank!=3: 0x2000-0x3FFF is writable | `rdonly=0` for other banks |
| CM-08 | conmem=0, automap=0: no DivMMC mapping | Neither rom_en nor ram_en asserted |
| CM-09 | DivMMC paging requires `port_divmmc_io_en=1` | `o_divmmc_rom_en = rom_en AND i_en` |

### 3. DivMMC Memory Paging -- automap Mode

Automap produces identical paging to conmem but is triggered automatically by
instruction fetches. VHDL reference: `divmmc.vhd` lines 94-96, 148.

| ID   | Test | Notes |
|------|------|-------|
| AM-01 | automap=1, mapram=0: 0x0000-0x1FFF = DivMMC ROM | Same as conmem |
| AM-02 | automap=1, mapram=0: 0x2000-0x3FFF = DivMMC RAM bank N | Same as conmem |
| AM-03 | automap=1, mapram=1: 0x0000-0x1FFF = DivMMC RAM bank 3 | Same as conmem |
| AM-04 | automap active, then deactivated: normal ROM restored | Paging removed |
| AM-08 | NR 0x83 bit 0 clear hides DivMMC ROM/RAM overlay even with conmem=1 | VHDL `zxnext.vhd:4147` `i_en` AND-gates rom_en/ram_en; G124 — closed 2026-04-28 (Task 8 t1) — emulator NR 0x83 write_handler propagates bit 0 to `DivMmc::set_port_io_enable` |

### 4. Automap Entry Points -- RST Addresses (0x00xx region)

The RST addresses 0x0000, 0x0008, 0x0010, 0x0018, 0x0020, 0x0028, 0x0030,
0x0038 are decoded from `cpu_a[15:13]=000`, `cpu_a[7:6]=00`,
`cpu_a[2:0]=000`, with `cpu_a[5:3]` selecting which entry point (0-7).
VHDL reference: `zxnext.vhd` lines 2848-2890.

Each entry point is controlled by three NextREG bits:
- **NR 0xB8** (`nr_b8_divmmc_ep_0`): entry point enable (bit N)
- **NR 0xB9** (`nr_b9_divmmc_ep_valid_0`): valid flag (bit N) -- determines
  automap vs rom3 path
- **NR 0xBA** (`nr_ba_divmmc_ep_timing_0`): timing flag (bit N) -- instant vs
  delayed

The combination determines the automap signal:

| valid | timing | Result |
|-------|--------|--------|
| 1     | 1      | `automap_instant_on` (immediate activation) |
| 1     | 0      | `automap_delayed_on` (activation after M1 cycle) |
| 0     | 1      | `automap_rom3_instant_on` (immediate, ROM3-conditional) |
| 0     | 0      | `automap_rom3_delayed_on` (delayed, ROM3-conditional) |

Default NextREG values on reset:
- NR 0xB8 = 0x83 (entry points 0, 1, 7 enabled = addresses 0x0000, 0x0008, 0x0038)
- NR 0xB9 = 0x01 (only EP 0 valid = 0x0000 is automap, others are rom3)
- NR 0xBA = 0x00 (all delayed timing)
- NR 0xBB = 0xCD (see section 5)

| ID   | Test | Notes |
|------|------|-------|
| EP-01 | M1 fetch at 0x0000: automap_delayed_on activates | EP0: B8[0]=1, B9[0]=1, BA[0]=0 -> valid+delayed |
| EP-02 | M1 fetch at 0x0008: automap_rom3_delayed_on | EP1: B8[1]=1, B9[1]=0, BA[1]=0 -> rom3+delayed |
| EP-03 | M1 fetch at 0x0038: automap_rom3_delayed_on | EP7: B8[7]=1, B9[7]=0, BA[7]=0 -> rom3+delayed |
| EP-04 | M1 fetch at 0x0010: no automap (EP2 disabled) | B8[2]=0, no trigger |
| EP-05 | M1 fetch at 0x0018: no automap (EP3 disabled) | B8[3]=0 |
| EP-06 | M1 fetch at 0x0020: no automap (EP4 disabled) | B8[4]=0 |
| EP-07 | M1 fetch at 0x0028: no automap (EP5 disabled) | B8[5]=0 |
| EP-08 | M1 fetch at 0x0030: no automap (EP6 disabled) | B8[6]=0 |
| EP-09 | Set NR 0xBA[0]=1: 0x0000 becomes instant_on | Change timing to instant |
| EP-10 | Set NR 0xB9[1]=1: 0x0008 becomes automap (not rom3) | Change valid flag |
| EP-11 | Set NR 0xB8=0xFF: all 8 RST addresses trigger | Enable all entry points |
| EP-12 | Automap only triggers on M1+MREQ (instruction fetch) | Data reads at 0x0000 do NOT trigger automap |

### 5. Automap Entry Points -- Non-RST Addresses

Additional entry points are controlled by NR 0xBB bits. VHDL reference:
`zxnext.vhd` lines 2896-2908.

| NR 0xBB bit | Address | Signal | Type |
|-------------|---------|--------|------|
| bit 0 | 0x0066 (NMI) | `automap_nmi_delayed_on` | NMI delayed, requires `button_nmi` |
| bit 1 | 0x0066 (NMI) | `automap_nmi_instant_on` | NMI instant, requires `button_nmi` |
| bit 2 | 0x04C6 | `automap_rom3_delayed_on` | ROM3-conditional delayed |
| bit 3 | 0x0562 | `automap_rom3_delayed_on` | ROM3-conditional delayed |
| bit 4 | 0x04D7 | `automap_rom3_delayed_on` | ROM3-conditional delayed |
| bit 5 | 0x056A | `automap_rom3_delayed_on` | ROM3-conditional delayed |
| bit 6 | 0x1FF8-0x1FFF | `automap_delayed_off` | Deactivation range |
| bit 7 | 0x3Dxx | `automap_rom3_instant_on` | ROM3 instant (any 0x3Dxx) |

Default NR 0xBB = 0xCD = 11001101:
- bit 0 = 1: NMI 0x0066 delayed ON (with button_nmi)
- bit 1 = 0: NMI 0x0066 instant OFF
- bit 2 = 1: 0x04C6 enabled
- bit 3 = 1: 0x0562 enabled
- bit 4 = 0: 0x04D7 disabled
- bit 5 = 0: 0x056A disabled
- bit 6 = 1: 0x1FF8-0x1FFF deactivation enabled
- bit 7 = 1: 0x3Dxx enabled

| ID   | Test | Notes |
|------|------|-------|
| NR-01 | M1 at 0x04C6 with BB[2]=1: automap_rom3_delayed_on | ROM3-conditional |
| NR-02 | M1 at 0x0562 with BB[3]=1: automap_rom3_delayed_on | ROM3-conditional |
| NR-03 | M1 at 0x04D7 with BB[4]=0: no trigger (default) | Disabled by default |
| NR-04 | M1 at 0x056A with BB[5]=0: no trigger (default) | Disabled by default |
| NR-05 | Set BB[4]=1, M1 at 0x04D7: triggers rom3_delayed_on | After enabling |
| NR-06 | M1 at 0x3D00 with BB[7]=1: automap_rom3_instant_on | Any address 0x3Dxx |
| NR-07 | M1 at 0x3DFF with BB[7]=1: automap_rom3_instant_on | Upper bound of range |
| NR-08 | Set BB[7]=0, M1 at 0x3D00: no trigger | After disabling |

### 6. Automap Deactivation

Deactivation occurs at addresses 0x1FF8-0x1FFF when NR 0xBB bit 6 is set.
VHDL: `port_1fxx_msb=1 AND cpu_a[7:3]=11111 AND nr_bb[6]=1`.

| ID   | Test | Notes |
|------|------|-------|
| DA-01 | M1 at 0x1FF8 with automap held: automap deactivates | Lower bound of deactivation range |
| DA-02 | M1 at 0x1FFF with automap held: automap deactivates | Upper bound |
| DA-03 | M1 at 0x1FF7: no deactivation | Just below range |
| DA-04 | M1 at 0x2000: no deactivation | Above range |
| DA-05 | Set BB[6]=0: deactivation range disabled | No deactivation at 0x1FF8 |
| DA-06 | RETN instruction seen: automap deactivates | `i_retn_seen` clears automap_hold and automap_held |
| DA-07 | Reset clears automap state | `i_reset` clears automap_hold and automap_held |
| DA-08 | `automap_reset` clears automap state | When `port_divmmc_io_en=0` or `nr_0a_divmmc_automap_en=0` |

### 7. Automap Timing -- Instant vs Delayed

The distinction between instant and delayed automap affects when the mapping
takes effect relative to the triggering M1 fetch. VHDL reference:
`divmmc.vhd` lines 123-148.

| ID   | Test | Notes |
|------|------|-------|
| DMC-TM-01 | Instant on: DivMMC mapped during the triggering fetch | `automap` includes instant_on directly (no M1 gate) |
| DMC-TM-02 | Delayed on: DivMMC mapped on NEXT fetch after trigger | `automap_hold` set during M1, `automap_held` latched on MREQ rising |
| DMC-TM-03 | automap_held latches on MREQ_n rising edge | `automap_held <= automap_hold` when `cpu_mreq_n=1` |
| DMC-TM-04 | automap_hold updates only during M1+MREQ | `cpu_mreq_n=0 AND cpu_m1_n=0` |
| TM-05 | Held automap persists across non-deactivating fetches | `automap_held AND NOT delayed_off` keeps hold |

### 8. Automap ROM3-Conditional Activation

ROM3-conditional entry points only trigger automap when ROM3 is actually
present in the memory map. VHDL reference: `zxnext.vhd` lines 3137-3138.

`sram_divmmc_automap_rom3_en` requires:
- `sram_pre_override(2)` = 1 (DivMMC enabled)
- `sram_pre_override(0)` = 1 (ROM present)
- Layer 2 mapping NOT active
- ROMCS NOT active
- Either: altrom enabled with 128K ROM, OR actual ROM3 selected

| ID   | Test | Notes |
|------|------|-------|
| R3-01 | M1 at 0x0008 with ROM3 active: automap triggers | rom3_en=1 |
| R3-02 | M1 at 0x0008 with ROM0 active: no automap | rom3_en=0 (wrong ROM) |
| R3-03 | M1 at 0x0008 with Layer 2 mapped: no automap | Layer 2 overrides |
| R3-04 | `automap_active` (non-ROM3 path) always enabled when DivMMC on | `sram_divmmc_automap_en = sram_pre_override(2)` |

> GH #301 — the ROM 3 input itself has to follow every way ROM 3 gets paged.
> The warm-start handover (`Emulator::init_for_load_from_file()`) pages it with
> direct MMU calls that bypass the 0x7FFD / 0x1FFD port handlers, so it
> re-syncs `DivMmc::rom3_active_` itself. That is pinned at the integration
> tier, not here: `warm_start_test` WSR-ROM3-01 (the feeder follows the MMU,
> not the recording's ROM 0) and WSR-ROM3-02 (the program's RST $08 automaps
> through the ROM3-only entry point NextZXOS leaves, NR 0xB9 = 0x00).

### 9. NMI and DivMMC Button

The NMI button triggers automap at 0x0066 only when `button_nmi` is set.
VHDL reference: `divmmc.vhd` lines 105-116, 120-121.

| ID   | Test | Notes |
|------|------|-------|
| NM-01 | DivMMC button press sets `button_nmi` | `i_divmmc_button=1` sets flag |
| NM-02 | M1 at 0x0066 with button_nmi: automap_nmi triggers | `automap_nmi_*_on = i_automap_nmi_*_on AND button_nmi` |
| NM-03 | M1 at 0x0066 without button_nmi: no NMI automap | button_nmi=0 blocks nmi_on signals |
| NM-04 | button_nmi cleared by reset | `i_reset=1` clears button_nmi |
| NM-05 | button_nmi cleared by automap_reset | `i_automap_reset=1` clears |
| NM-06 | button_nmi cleared by RETN | `i_retn_seen=1` clears |
| NM-07 | button_nmi cleared when automap_held becomes 1 | Ensures one-shot behaviour |
| NM-08 | `o_disable_nmi` = automap OR button_nmi | NMI suppressed while DivMMC active |

### 10. NextREG 0x0A -- DivMMC Automap Enable

NR 0x0A bit 4 controls global automap enable. VHDL reference: `zxnext.vhd`
line 4112.

| ID   | Test | Notes |
|------|------|-------|
| NA-01 | NR 0x0A[4]=0 (default): automap_reset asserted | `divmmc_automap_reset=1` |
| NA-02 | NR 0x0A[4]=1: automap_reset deasserted | Automap can function |
| NA-03 | port_divmmc_io_en=0: automap_reset asserted | Even if NR 0x0A[4]=1 |
| NA-04 | NR 0x0A bit 4 toggle calls `DivMmc::set_nr_0a_4_enable` on NextREG write | VHDL `zxnext.vhd:1126,4112,5196`; G123 — closed 2026-04-28 (Task 8 t1) — emulator NR 0x0A handler now wires bit 4 to `DivMmc::set_nr_0a_4_enable` |
| NA-05 | NR 0x83 bit 0 clear asserts `divmmc_automap_reset` (port_io_en path) | VHDL `zxnext.vhd:2412,4112`; G124 — closed 2026-04-28 (Task 8 t1) — emulator NR 0x83 write_handler propagates bit 0 to `DivMmc::set_port_io_enable` |
| NA-06 | NR 0x06 reset default = 0xA0 (bits 7/5 set per VHDL power-on) | VHDL `zxnext.vhd:1107-1108,5162-5169`; G125 — closed 2026-04-28 (Task 8 t1) — `NextReg::reset` now stores 0xA0 in `regs_[0x06]` |
| NA-07 | NR 0x06 bit 7 / bit 5 round-trip read after write | VHDL `zxnext.vhd:5162-5169,5900`; G125 — closed 2026-04-28 (Task 8 t1) — verified via NextReg storage round-trip |
| NA-08 | NR 0x0A bit 5 (sd_swap) write blocked when `nr_03_config_mode=0`; mf_type bits 7:6 share gate | VHDL `zxnext.vhd:5191-5198`; G131 — closed 2026-04-28 (Task 8 t1) — emulator NR 0x0A handler now gates bits 7:6/5 on `nr_03_config_mode` |

> **Note 2026-04-27 / 2026-04-28**: NA-04..08 added 2026-04-27 cover known
> NR 0x0A / NR 0x83 / NR 0x06 plumbing gaps (G123/G124/G125/G131).
> CLOSED 2026-04-28 (Task 8 Tier-1 / divmmc): emulator NR 0x83 +
> NR 0x0A handlers + NextReg NR 0x06 reset default. NA-04/05/08 use a
> NextReg + DivMmc + SpiMaster fixture in `divmmc_test.cpp`; NA-06/07
> verify NextReg storage directly. Consumer FSMs (CPU-speed hotkey,
> 50/60 hotkey) live in §10 expansion / future Hotkey plan; G132 + G147
> are still open.

### 11. DivMMC SRAM Address Mapping

DivMMC ROM and RAM occupy specific SRAM address ranges. VHDL reference:
`zxnext.vhd` lines 3084-3097.

| ID   | Test | Notes |
|------|------|-------|
| SM-01 | DivMMC ROM maps to SRAM address 0x010000-0x011FFF | `sram_A21_A13 = "000001000"` |
| SM-02 | DivMMC RAM bank 0 maps to SRAM 0x020000 | `sram_A21_A13 = "000010000"` |
| SM-03 | DivMMC RAM bank 3 maps to SRAM 0x026000 | `sram_A21_A13 = "000010011"` |
| SM-04 | DivMMC RAM bank 15 maps to SRAM 0x03E000 | `sram_A21_A13 = "000011111"` |
| SM-05 | DivMMC has priority over Layer 2 mapping | Checked before L2 in priority chain |
| ~~SM-06~~ | ~~DivMMC has priority over ROMCS~~ | **RETIRED 2026-09-24 (GH #201)** — scope, not a gap; re-derived from the VHDL rather than inherited. The arbiter at `zxnext.vhd:3081-3110` does test `divmmc_rom_en` / `divmmc_ram_en` before `sram_romcs`, but `sram_romcs <= sram_pre_override(0) and sram_pre_romcs_n` (`:3079`) and `sram_pre_romcs_n <= i_BUS_ROMCS_n and expbus_eff_en and not expbus_eff_disable_mem` (`:3018`). `i_BUS_ROMCS_n` is the expansion-bus ROMCS PIN; jnext wires no expansion bus (G45) and hard-deasserts it — `emulator.cpp`'s NR 0x81 read handler forces bit 7 to '1' for exactly that reason, and `divmmc.cpp:341` carries the matching `-- false in jnext` note. So `sram_romcs` is constantly '0' and the ROMCS arm never competes: the row cannot distinguish "DivMMC wins" from "nothing else entered". SM-05 covers the one priority contest jnext CAN stage (DivMMC over Layer 2). No `check()` row exists. |
| ~~SM-07~~ | ~~ROMCS maps to DivMMC banks 14 and 15~~ | **RETIRED 2026-09-24 (GH #201)** — same absence, read from the other side: the branch that computes `sram_A21_A13 <= "00001111" & sram_pre_A21_A13(0)` is guarded by `elsif sram_romcs = '1'` (`zxnext.vhd:3108-3110`), which as above can never be taken in jnext. Un-retiring either row means implementing the expansion bus (G45), at which point FE-05 in the Input plan un-retires with them. No `check()` row exists. |

**SM-01..05 live in the companion suite** `test/divmmc/divmmc_integration_test.cpp`
(GH #201). They observe `Emulator::init`'s DivMMC ROM/RAM backing into physical
`Ram` pages 0x08 and 16-31, which the bare `divmmc_test` cannot see — it links
no `jnext_core` and owns no `Ram`. Each row seeds a sentinel directly into the
physical page and requires the CPU-visible DivMMC window to return it; SM-05
plants the Layer 2 byte through the Layer 2 write-over path rather than
computing the page itself, so a Layer 2 addressing change cannot make a
priority row fail for the wrong reason.

**SM-06/07 are RETIRED, not deferred** (GH #201, 2026-09-24). The earlier
wording — "remain unimplemented" — implied a backlog item. It is not one:
the ROMCS arm of the arbiter is driven by a physical pin jnext does not
model and hard-deasserts, so both rows describe a state with no producer.
The striking and the full derivation are in the table above. This is the
same scope boundary as Input FE-05 (`port_fe_bus`), and the two un-retire
together or not at all.

### 12. Port 0xE7 -- SPI Chip Select (Slave Select)

Port 0xE7 controls which SPI device is selected. VHDL reference: `zxnext.vhd`
lines 3300-3332.

Bit mapping: `{flash_n, -, -, -, rpi1_n, rpi0_n, sd1_n, sd0_n}`.
Active-low: a 0 bit means the device is selected.

| ID   | Test | Notes |
|------|------|-------|
| SS-01 | Reset: port_e7_reg = 0xFF (all deselected) | All SS lines high |
| SS-02 | Write 0x01 (sd_swap=0): selects SD1 | `cpu_do(1:0)="01"` → `port_e7 = "111111" & swap & NOT swap` = **0xFD** when swap=0; bit 1 low ⇒ `spi_ss_sd1_n=0` (`zxnext.vhd:3313-3314,3331`) |
| SS-03 | Write 0x02 (sd_swap=0): selects SD0 | `cpu_do(1:0)="10"` → `port_e7 = "111111" & NOT swap & swap` = **0xFE** when swap=0; bit 0 low ⇒ `spi_ss_sd0_n=0` (`zxnext.vhd:3311-3312,3332`) |
| SS-04 | Write 0x01 with sd_swap=1: selects SD0 (swapped) | Same `"01"` branch with swap=1 → **0xFE**; SD0/SD1 swap via NR 0x0A[5] (`zxnext.vhd:3313-3314`) |
| SS-05 | Write 0x02 with sd_swap=1: selects SD1 (swapped) | Same `"10"` branch with swap=1 → **0xFD**; reverse of default (`zxnext.vhd:3311-3312`) |
| SS-06 | Write 0xFB: selects RPI0 (bit 2 = 0) | Exact match required |
| SS-07 | Write 0xF7: selects RPI1 (bit 3 = 0) | Exact match required |
| SS-08 | Write 0x7F in config mode: selects Flash | **LIVE since GH #201 (2026-09-24)**, in the companion suite `test/divmmc/divmmc_integration_test.cpp`. The skip rationale ("jnext stub returns 0xFF — Flash device + config_mode signal not modelled") stopped being true on 2026-05-09, when the Pass-8 verify-audit added `SpiMaster::set_flash_cs_enable` and the `nr_03_config_mode` model; nobody re-checked the verdict when the premise changed. The row is a CHIP-SELECT DECODE row — `port_e7_reg <= X"7F"` at `zxnext.vhd:3319-3320` — and the chip-select register is fully modelled; the Flash DEVICE behind the select is SPI-MX-01's problem, not this one. It lives at the Emulator tier because the VHDL gate ORs TWO sources, `nr_03_config_mode` and `nr_02_reset_type(2)`, and `SpiMaster` sees only one composite boolean: SS-13 drives that boolean by hand, so it covers the mux and not the four `Emulator` fan-out sites that feed it. The row exercises both sources (reset_type `100` at cold boot; config_mode via NR 0x03 low bits "111") and both closed legs, and asserts the pattern deasserts the SD and RPI selects. Mutation: deleting either the NR 0x03 fan-out or the `init` seed fails it, and nothing else. |
| SS-09 | Write 0x7F outside config mode: all deselected (0xFF) | Flash select blocked |
| SS-10 | Write any other value: all deselected (0xFF) | Default case |
| SS-11 | Only one device selected at a time | Hardware enforces single selection |

**Stimulus is 0x01 / 0x02, not 0xFD / 0xFE (GH #193).** The VHDL matches on
`cpu_do(1 downto 0)` alone — bits 7:2 are don't-care, as the source comment at
`zxnext.vhd:3301` spells out ("esxdos may write garbage into bits other than
1:0"). Writing the *output* pattern (0xFE / 0xFD) enters the same branch but is
not discriminative: a verbatim-store implementation would pass. The rows above
pin the decode.

Detailed SD swap logic (`zxnext.vhd:3311-3314`; the CS outputs are wired at
`:3331-3332`, `spi_ss_sd1_n <= port_e7_reg(1)`, `spi_ss_sd0_n <= port_e7_reg(0)`,
active-low):

- `cpu_do(1:0) = "10"` → `port_e7 = "111111" & NOT(sd_swap) & sd_swap`
  - swap=0 → `0xFE`: bit1=1 (SD1 **de**selected), bit0=0 ⇒ **SD0 selected**
  - swap=1 → `0xFD`: bit1=0 ⇒ **SD1 selected**
- `cpu_do(1:0) = "01"` → `port_e7 = "111111" & sd_swap & NOT(sd_swap)`
  - swap=0 → `0xFD`: bit0=1 (SD0 **de**selected), bit1=0 ⇒ **SD1 selected**
  - swap=1 → `0xFE`: bit0=0 ⇒ **SD0 selected**

> **GH #193 — the two paragraphs this replaces were self-contradictory and
> backwards.** One ended mid-thought with a literal "(wait, inverted)"; the
> other asserted that `"10"` with swap=0 selects SD1, which inverts the
> active-low wiring — `port_e7_reg(1)='1'` de-selects SD1, and it is
> `port_e7_reg(0)='0'` that selects SD0. The SS-02..SS-05 `Notes` cells above
> carried the same inversion (their formulas were swapped relative to their own
> titles) and were corrected at the same time. The row *titles* were right
> throughout, and the tests agree with them.

### 12a. The second SD card (GH #505)

The board's second SD socket, `spi_ss_sd1_n = port_e7_reg(1)`, holds a device of its own on SPI
index 1: a distinct `SdCardDevice`, never the first card on both selects (the phantom-card bug). One
shared MISO (`zxnext.vhd:3278-3280`); the decode `"10"` -> SD0, `"01"` -> SD1, swapped by NR 0x0A
bit 5 (`:3311-3314`, written in config mode only, `:5191-5194`, read back `:5912`).

| ID | Suite | Row |
|----|-------|-----|
| SDSLOT-01 | divmmc_test | Two distinct devices on the two sockets: 0x01 reaches SD1 only, 0x02 SD0 only; swapped with bit 5 |
| SDSLOT-10 | divmmc_integration_test | Two cards mounted: select 0x01 reads the second, 0x02 the first, through ports 0xE7/0xEB |
| SDSLOT-11 | divmmc_integration_test | No second card: the select answers 0xFF only (empty socket); card 0 unaffected |
| SDSLOT-12 | divmmc_integration_test | Config mode, NR 0x0A <- 0x20: the sockets swap; bit 5 reads back |
| SDSLOT-13 | divmmc_integration_test | Outside config mode the same write is ignored |
| SDSLOT-14 | divmmc_integration_test | Read-only second card: CMD24 answers 0x0D, image unchanged; card 0 writable |
| SDSLOT-15 | divmmc_integration_test | `--sdcard2-writes` journal bound to the second image; card 0 has none |
| SDSLOT-16 | divmmc_integration_test | Soft reset keeps the card initialised; a hard reset power-cycles it |
| SDSLOT-17 | divmmc_integration_test | Rewind (`save_state`/`load_state`) carries the second card's FSM mid-CMD17 |
| SDSLOT-18 | divmmc_integration_test | Back compatibility: a rewind stream without the second card's block loads; card 0 resumes mid-CMD17 and the second socket stays empty |

Further rows of the issue (live change, `.jns`, Preferences) are added with their stages.

### 12b. APP_CMD across chip select (GH #628)

APP_CMD (set by CMD55) is card status, not SPI framing: it survives a chip-select release and is
consumed by the next command (SD Physical Layer spec 4.3.9.1). esxDOS 0.8.9's `ESXMMC.BIN`
(sha256 `89706de5...259339`, `$1D83-$1E6C`) releases CS between CMD55 and ACMD41 on every pass of its
init loop. The card is outside the FPGA reset domain (`zxnext.vhd:3308-3309`).

| ID | Suite | Row |
|----|-------|-----|
| SD-APPCMD-PORT-01 | divmmc_integration_test | esxDOS 0.8.9 init idiom through ports 0xE7/0xEB: ACMD41 answers 0x00 on the first pass, CMD58 reports HCS, CMD17 reads the pattern sector |
| SD-APPCMD-PORT-02 | divmmc_integration_test | CMD55, soft reset (CS pulsed), CMD41 still runs as ACMD41 |
| SD-APPCMD-PORT-03 | divmmc_integration_test | CMD55, hard reset (card power-cycled), CMD41 is illegal (R1 0x05): the pending APP_CMD is gone |

### 13. Port 0xEB -- SPI Data Exchange

Port 0xEB triggers SPI byte exchange. VHDL reference: `spi_master.vhd`.

**Protocol**: SPI mode 0 (CPOL=0, CPHA=0). Full-duplex 8-bit exchange.

| ID   | Test | Notes |
|------|------|-------|
| SX-01 | Write to port 0xEB: sends byte via MOSI | Loads output shift register with written byte |
| SX-02 | Read from port 0xEB triggers exactly one SPI exchange cycle | `state_r` starts on rd (VHDL spi_master.vhd:109-110). MISO return value is NOT checked here — that is SX-03/SX-05/ML-05 territory because `miso_dat` is latched via the pipeline register at `state_last_d`. |
| SX-03 | Read returns PREVIOUS exchange result | `miso_dat` latched at end of previous transfer |
| SX-04 | First read after reset returns `miso_dat`'s power-on value 0x00 | Signal-declaration init `(others => '0')` at `spi_master.vhd:74`. The reset clause that would set all ones never fires: `i_reset` is hardwired `'0'` on the instance at `zxnext.vhd:3285` ("hard reset done through core load"). **Corrected 2026-09-24 (GH #201)** — this cell used to read "returns 0xFF / `miso_dat` initialized to all 1s", which describes a clause the core never executes and contradicted the live row it names. |
| SX-05 | Write 0xAA then read: read returns MISO from write cycle | Pipeline: read gets result of preceding exchange |
| ~~SX-06~~ | ~~SPI transfer is 16 clock cycles (8 bits x 2 edges)~~ | **WONT 2026-09-24 (GH #201, owner decision)** — the 16 steps are `state_r(3 downto 0)` counting `0x0` to `0xF` (`spi_master.vhd:66,86,97`); `i_CLK` is "twice the spi sck frequency" (`:43`), which is where "8 bits x 2 edges" comes from. jnext's `SpiMaster` has no counter to count — `write_data`/`read_data` exchange a whole byte synchronously (`src/peripheral/spi.cpp:176-225`). See "GH #201 — the SPI-master FSM cluster: WONT (2026-09-24)" below. No `check()` row exists. |
| ~~SX-07~~ | ~~SCK output matches state_r[0]~~ | **WONT 2026-09-24 (GH #201, owner decision)** — `o_spi_sck <= state_r(0)` (`spi_master.vhd:172`) is an FPGA pin driven off the counter's LSB. jnext models SPI at byte granularity and emits no clock pin at all, so there is nothing to sample. Same decision. No `check()` row exists. |
| ~~SX-08~~ | ~~MOSI outputs MSB first~~ | **WONT 2026-09-24 (GH #201, owner decision)** — `o_spi_mosi <= oshift_r(7)` (`spi_master.vhd:173`), the register shifting left with a '1' fill on every `state_r(0)='1'` (`:113-114`). jnext hands the whole byte to `SpiDevice::receive()` in one call; bit order is internal to that abstraction and unobservable. Same decision. No `check()` row exists. |
| ~~SX-09~~ | ~~MISO sampled on rising SCK edge (delayed by 1 cycle)~~ | **WONT 2026-09-24 (GH #201, owner decision)** — sampling is gated on `state_r0_d` (`spi_master.vhd:129,153-154`), the one-cycle-delayed copy of `state_r(0)` that exists "due to external synchronization of spi sck and mosi" (`:121`). Needs both the counter and the delay register. Same decision. No `check()` row exists. |
| ~~SX-10~~ | ~~Back-to-back transfers: new transfer starts on last state~~ | **WONT 2026-09-24 (GH #201, owner decision)** — `spi_begin` admits a new transfer when `state_last='1' OR state_idle='1'` (`spi_master.vhd:82,86-87`). jnext's master is unconditionally idle between calls, so "from the last state" and "from idle" are the same observation and the row cannot discriminate. Same decision. No `check()` row exists. |

### 14. SPI State Machine

The SPI master uses a 5-bit state counter. VHDL reference: `spi_master.vhd`
lines 86-100.

| ID   | Test | Notes |
|------|------|-------|
| ~~ST-01~~ | ~~Reset: state = "10000" (idle)~~ | **WONT 2026-09-24 (GH #201, owner decision)** — `state_r` is declared `:= "10000"` (`spi_master.vhd:66`) and the reset clause restores it (`:92-93`); note `i_reset` is hardwired `'0'` at the instantiation (`zxnext.vhd:3285`), so on hardware it is the signal-declaration value that applies, never the clause. jnext has no state register at all. Same decision. No `check()` row exists. |
| ~~ST-02~~ | ~~Transfer start: state goes to "00000"~~ | **WONT 2026-09-24 (GH #201, owner decision)** — `spi_begin='1'` clears all five bits, idle flag included (`spi_master.vhd:94-95`). Needs the register. Same decision. No `check()` row exists. |
| ~~ST-03~~ | ~~State increments each clock until 0x0F~~ | **WONT 2026-09-24 (GH #201, owner decision)** — `state_r <= state_r + 1` on every `i_CLK` while `state_idle='0'` (`spi_master.vhd:96-97`). Needs the register and a clocked SPI tick, neither of which exists in jnext. Same decision. No `check()` row exists. |
| ~~ST-04~~ | ~~After state 0x0F, returns to idle ("10000")~~ | **WONT 2026-09-24 (GH #201, owner decision)** — the wrap is implicit rather than coded: incrementing `0_1111` carries into bit 4 and yields `1_0000`, which IS idle (`spi_master.vhd:66,87,97`). Needs the register. Same decision. No `check()` row exists. |
| ~~ST-05~~ | ~~`spi_wait_n = 0` during active transfer~~ | **WONT 2026-09-24 (GH #201, owner decision)** — `o_spi_wait_n <= state_idle or state_last_d` (`spi_master.vhd:177`); it is low only for the states between start and `state_last_d`. jnext's `spi_wait_n()` is a literal `return true` (`src/peripheral/spi.h:103`), honest for a master that is never mid-transfer when observed. This row, with ST-06 and ML-06, is the DMA-pacing half of the cluster — the only part with a user-visible consequence (gap **G137**), and the part the cheaper alternative below would close. See "GH #201 — the SPI-master FSM cluster: WONT (2026-09-24)" below. No `check()` row exists. |
| ~~ST-06~~ | ~~`spi_wait_n = 1` when idle or on last cycle~~ | **WONT 2026-09-24 (GH #201, owner decision)** — same expression (`spi_master.vhd:177`); the `state_last_d` term is what lets a back-to-back transfer be issued without stalling the DMA. ST-09 already pins the byte-granularity half of this invariant LIVE. Same decision. No `check()` row exists. |
| ~~ST-07~~ | ~~Transfer can begin from idle OR from last state~~ | **WONT 2026-09-24 (GH #201, owner decision)** — `spi_begin` at `spi_master.vhd:82`; this is SX-10 seen from the counter side, blocked by the same absent register. Same decision. No `check()` row exists. |
| ~~ST-08~~ | ~~Read/write during mid-transfer: ignored~~ | **WONT 2026-09-24 (GH #201, owner decision)** — the negative of `spi_begin` (`spi_master.vhd:82`): with neither `state_last` nor `state_idle` set, `i_spi_rd`/`i_spi_wr` have no effect. Unreachable in jnext, where there is no window during which a transfer is in progress. Same decision. No `check()` row exists. |
| ST-09 | DMA-via-SPI: `o_spi_wait_n` stretches DMA byte to 16 SPI clocks | VHDL `serial/spi_master.vhd:56,177` consumed by DMA at `zxnext.vhd:3297`; G137 — closed 2026-04-28 (Task 8 t1) — `SpiMaster::spi_wait_n()` accessor surfaces the byte-level invariant (always idle when observed); cycle-accurate FSM remains future work |

### 15. SPI MISO Data Latch

The input data register uses a pipeline with one-cycle delay for
synchronization. VHDL reference: `spi_master.vhd` lines 121-168.

| ID   | Test | Notes |
|------|------|-------|
| ~~ML-01~~ | ~~MISO bits shifted in on delayed rising SCK~~ | **WONT 2026-09-24 (GH #201, owner decision)** — `ishift_r <= ishift_r(5 downto 0) & i_spi_miso` when `state_r0_d='1'` (`spi_master.vhd:153-154`, process `:148-157`). Per-bit modelling of a 7-bit register jnext does not have. Same decision. No `check()` row exists. |
| ~~ML-02~~ | ~~Full byte latched into `miso_dat` on `state_last_d`~~ | **WONT 2026-09-24 (GH #201, owner decision)** — `miso_dat <= ishift_r & i_spi_miso` on `state_last_d='1'` (`spi_master.vhd:164-165`): the eighth bit is taken live off the pin, not from the shift register. The *consequence* — a read returns the previous exchange — is already LIVE as SX-03/SX-05/ML-03; only the latch instant is unreachable. Same decision. No `check()` row exists. |
| ML-03 | `miso_dat` holds value until next transfer completes | Stable between transfers |
| ~~ML-04~~ | ~~Input and output shift registers are independent~~ | **WONT 2026-09-24 (GH #201, owner decision)** — the VHDL comment at `spi_master.vhd:145-146` says why they are kept apart: "without synchronization, problems are seen in some sd cards at higher system frequencies". That is a physical-timing workaround inside the FPGA with no software-visible consequence, and jnext has neither register. Same decision. No `check()` row exists. |
| ML-05 | First read after reset reflects `miso_dat`'s power-on value 0x00 | Signal-declaration init at `spi_master.vhd:74`; `i_reset` is hardwired `'0'` at `zxnext.vhd:3285`, so the synchronous-reset clause at `spi_master.vhd:151-152` — the one that sets `ishift_r` to all ones — never fires on real hardware either. **Corrected 2026-09-24 (GH #201)** — this cell used to read "Reset sets `ishift_r` to all 1s / Safe default", asserting the dead clause as the row's expectation and contradicting the live row it names. |
| ~~ML-06~~ | ~~16 cycles minimum between read/write operations~~ | **WONT 2026-09-24 (GH #201, owner decision)** — the quoted comment is real but is NOT in `spi_master.vhd`, as this cell used to claim: it is at `zxnext.vhd:3274`, immediately above the instantiation — "read/write to SPI must be separated by 16 cycles (dma has wait to guarantee this)". It is therefore a statement about the DMA pacing of ST-05/06 (gap **G137**), the only user-visible item in this cluster. See "GH #201 — the SPI-master FSM cluster: WONT (2026-09-24)" below. No `check()` row exists. |

### 16. SPI MISO Source Multiplexing

When multiple devices could provide MISO, the source is selected based on which
SS line is active. VHDL reference: `zxnext.vhd` lines 3278-3280.
> **Renamed 2026-08-01 (GH #196 phase 4.2): `MX-01`/`MX-02`/`MX-05` ->
> `SPI-MX-*`.** The bare names collided with `audio_test`'s `MX-*` (the audio
> mixer), which asserts all three; these are the SPI MISO priority mux and are
> plan-doc-only, so this side moved. `MX-03`/`MX-04` keep their bare names
> deliberately: `divmmc_test` asserts them, nothing else claims those two, and
> renaming a row a test asserts is a different and larger change. The group
> reads inconsistently until someone makes it — that is visible on purpose.

| ID   | Test | Notes |
|------|------|-------|
| ~~SPI-MX-01~~ | ~~Flash selected: MISO from flash~~ | **RETIRED 2026-09-24 (GH #201)** — scope, no Flash backend (G136). `zxnext.vhd:3278` sources MISO from `i_SPI_FLASH_MISO`; jnext has no Flash device to source it from, and `SpiMaster::kMaxDevices` is 4 (CS bits 0..3), so the Flash line at CS bit 7 is not addressable by `attach_device` at all — the arm has no data path, not merely no data. Modelling it means the on-FPGA Flash chip (core image + TBBLUE.FW + tbblue config + a command/data state machine + persistence), which is FPGA-bitstream tooling rather than core behaviour — the same call as G45. The reachable half, that the Flash chip-select is produced only inside the `:3319` gate and deasserts every other slave, IS asserted: SS-13 (bare class) and SS-08 (Emulator tier). No `check()` row exists. |
| SPI-MX-02 | RPI selected: MISO from RPI | **LIVE since GH #201.** `zxnext.vhd:3279` selects `pi_spi0_miso` when either RPI chip-select is low, reached by the two EXACT-match decode branches at `:3315-3318` — a different decode path from the `cpu_do(1 downto 0)` SD branches MX-03 uses, and a different pair of CS indices (`:3329-3330`). jnext has no Pi accelerator, so what is modelled and what the row pins is the ROUTING: a slave on an RPI chip-select receives the transfer and the SD card does not (`:3276` "do not AND together miso sources"). Mutation: narrowing `active_device()` to the two SD chip-selects — the only ones production uses — fails this row and nothing else. |
| MX-03 | SD selected: MISO from SD | Third priority |
| MX-04 | No device selected: MISO reads as 1 | Default pull-up |
| ~~SPI-MX-05~~ | ~~Priority: Flash > RPI > SD > default~~ | **RETIRED 2026-09-24 (GH #201)** — unreachable state, not a missing assertion. Priority is only observable with two arms live at once, and `port_e7_reg` has exactly one driver: the decode process at `zxnext.vhd:3308-3322`, every branch of which emits a pattern with AT MOST ONE bit low (`"10"`/`"01"` -> 0xFE/0xFD at `:3311-3314`, `X"FB"` at `:3315-3316`, `X"F7"` at `:3317-3318`, `X"7F"` at `:3319-3320`, OTHERS -> all ones at `:3322`). The five `spi_ss_*_n` lines come straight off that register (`:3328-3332`), so no guest program can make the cascade choose. SS-11 is the live row that pins the invariant (an ambiguous two-bits-clear write collapses to 0xFF). Noted honestly: jnext's `active_device()` scans CS 0..3, i.e. SD before RPI, the reverse of the VHDL cascade — inert for the same reason, and left alone rather than "fixed", since reordering a loop no stimulus can reach is a change no test could witness. No `check()` row exists. |

### 17. Integration -- DivMMC + SPI Typical Sequences

End-to-end scenarios combining DivMMC paging and SPI card access.

| ID   | Test | Notes |
|------|------|-------|
| IN-01 | Boot sequence: automap at 0x0000, DivMMC ROM mapped | Default NR values trigger automap |
| IN-02 | SD card init: select SD0, exchange bytes, deselect | Port 0xE7 -> 0xEB write/read -> 0xE7 |
| IN-03 | RETN after NMI handler: automap deactivated, normal ROM | Full NMI->handler->RETN cycle |
| IN-04 | Automap at 0x0008 (RST 8): ROM3 conditional | Only triggers when ROM3 is the active ROM |
| IN-05 | Rapid SPI exchanges: back-to-back without idle gap | Pipeline capability |
| IN-06 | conmem override during automap: conmem takes priority | Both produce mapping, conmem is explicit |
| IN-07 | DivMMC disabled via NR 0x0A[4]=0: no automap, SPI still works | SPI is independent of automap |

## Special Handling

### Automap requires M1+MREQ

Automap entry point detection only occurs during instruction fetches
(`cpu_mreq_n=0 AND cpu_m1_n=0`). Data reads from the same addresses do NOT
trigger automap. The test harness must distinguish between M1 fetches and
ordinary memory reads.

### Pipeline delay in SPI reads

A read from port 0xEB returns the MISO data from the PREVIOUS SPI exchange,
not the current one: `miso_dat` is latched at `state_last_d`, one cycle after
the transfer ends (`spi_master.vhd:164-165`), so the exchange a read starts
only becomes readable on the NEXT read or write. Tests must account for this
one-exchange pipeline delay.

The first read after reset therefore returns `miso_dat`'s power-on value
**0x00** (signal-declaration init, `spi_master.vhd:74`) — not 0xFF.
**Corrected 2026-09-24 (GH #201)**: this paragraph claimed 0xFF "because the
read itself triggers a new exchange (sending 0xFF)". That conflates two
different bytes. The 0xFF is what the master puts on MOSI — `oshift_r <=
(others => '1')` on a read, `spi_master.vhd:109-110` — not what comes back on
MISO. The only clause that would make `miso_dat` all-ones is the `i_reset`
branch at `spi_master.vhd:162-163`, and `i_reset` is hardwired `'0'` on the
instance at `zxnext.vhd:3285`, so it never fires. SX-04 and ML-05 have
asserted 0x00 since V12-DIVMMC-01-NIT (2026-05-10); this prose was not
followed through.

### mapram latch behaviour

The mapram bit (port 0xE3 bit 6) can only be SET by writing to port 0xE3. It
cannot be cleared by a subsequent write. The only way to clear it is via
NextREG 0x09 bit 3. This is a deliberate hardware design to prevent accidental
unmap of the DivMMC RAM overlay once ESXDOS has set it.

### ROM3-conditional entry points

Entry points configured as ROM3-conditional (valid=0 in NR 0xB9) only trigger
automap when ROM3 is the currently selected ROM page. This is determined by
`sram_divmmc_automap_rom3_en` which checks multiple conditions including:
DivMMC enabled, ROM present, no Layer 2 mapping, no ROMCS, and either altrom
with 128K ROM or actual ROM3 selected.

### SPI clock domain

The SPI master runs at `i_CLK_CPU` which is twice the SPI SCK frequency.
This means each SCK half-period is one `i_CLK_CPU` cycle. A full 8-bit
transfer takes 16 `i_CLK_CPU` cycles. The emulator does not need to model
clock-cycle-exact SPI timing but must respect the pipeline delay semantics.

## CMake Integration

In `test/CMakeLists.txt`:

```cmake
# DivMMC + SPI compliance test
add_executable(divmmc_spi_test divmmc_spi/divmmc_spi_test.cpp)
target_link_libraries(divmmc_spi_test PRIVATE jnext_core)

# Register with CTest
add_test(NAME divmmc_spi_test
         COMMAND divmmc_spi_test)
```

## Regression Integration

The `test/regression.sh` script gains a DivMMC/SPI test phase:

```
=== JNEXT Regression Test Suite ===

[fuse-z80] Running FUSE Z80 opcode tests...
  PASS: 1356/1356 opcodes passed

[z80n]    Running Z80N extended opcode tests...
  PASS: 110/110 opcodes passed

[divmmc-spi] Running DivMMC + SPI compliance tests...
  PASS: XX/XX tests passed

Running screenshot tests...
  ...
```

## How to Run

```bash
# Build
cmake --build build -j$(nproc) 2>&1 | tail -5

# Run DivMMC/SPI tests standalone
./build/test/divmmc_spi_test

# Run full regression suite (includes DivMMC/SPI)
bash test/regression.sh
```

## Summary

| Section | Tests | Coverage |
|---------|------:|----------|
| Port 0xE3 control register | 8 | Register read/write, bit behaviour |
| conmem mode paging | 9 | ROM/RAM mapping, read-only, enable |
| automap mode paging | 5 | Overlay activation/deactivation (+AM-08 G124) |
| RST entry points | 12 | All 8 RST addresses, NR B8/B9/BA |
| Non-RST entry points | 8 | 0x04C6, 0x0562, 0x04D7, 0x056A, 0x3Dxx, NR BB |
| Deactivation | 8 | 0x1FF8-0x1FFF range, RETN, reset |
| Instant vs delayed timing | 5 | Timing semantics |
| ROM3-conditional | 4 | ROM3 presence checks |
| NMI / button | 8 | button_nmi lifecycle, disable_nmi |
| NR 0x0A automap enable | 8 | Global enable/disable (+NA-04..08 G123/G124/G125/G131) |
| SRAM address mapping | 7 | Physical address ranges |
| Port 0xE7 chip select | 11 | SS register, sd_swap, flash protection (SS-08 is LIVE again since GH #201 — see §12; the G136 skip rationale was stale) |
| Port 0xEB SPI exchange | 5 | Full-duplex protocol (SX-06..10 struck WONT — see the GH #201 FSM section) |
| SPI state machine | 1 | ST-09 only (byte-level wait-signal invariant); ST-01..08 struck WONT — see the GH #201 FSM section |
| SPI MISO latch | 2 | Pipeline delay (ML-03/ML-05); ML-01/02/04/06 struck WONT — see the GH #201 FSM section |
| MISO multiplexing | 5 | Device priority |
| Integration scenarios | 7 | End-to-end sequences |
| **Total** | **113** | 130 before the 17 GH #201 FSM strikes of 2026-09-24 |

## NMI integration (NM-01..08 un-skip path)

The eight `NM-01..08` rows in `divmmc_test.cpp` are the DivMMC
subsystem's contract with the central NMI source / arbiter. They were
previously annotated "Deferred to Task 8 (Multiface)"; they are now
owned by the
[NMI source pipeline plan](../design/TASK-NMI-SOURCE-PIPELINE-PLAN.md),
whose Wave B lands the producer that sets `DivMmc::button_nmi_`, the
consumer-side feedback `is_nmi_hold()`, and the four VHDL-specified
clear paths per `divmmc.vhd:103-150`.

### Row → Wave B sub-task mapping

| ID | Sub-task | VHDL cite |
|---|---|---|
| NM-01 | FSM drives `set_button_nmi(true)` on DivMMC path | divmmc.vhd:108-111 |
| NM-02 | button_nmi produced end-to-end, automap gate observed | divmmc.vhd:120-121 |
| NM-03 | no-button baseline vs button-pressed stimulus at 0x0066 | divmmc.vhd:120 |
| NM-04 | reset clear path (already present; verify end-to-end) | divmmc.vhd:108 |
| NM-05 | `automap_reset` clear path (new hook) | divmmc.vhd:108 |
| NM-06 | `on_retn_seen()` clear path (new Z80 RETN hook) | divmmc.vhd:108 |
| NM-07 | `automap_held = 1` one-shot clear path | divmmc.vhd:112-113 |
| NM-08 | `o_disable_nmi` output accessor (`automap_held OR button_nmi`) | divmmc.vhd:150 |

### Clear-path fidelity (Wave B)

Per `divmmc.vhd:105-116`, `button_nmi_` must clear on any of the
following four signals:

1. `i_reset = 1` — hard reset. Already clears via `DivMmc::reset()`
   (pre-plan baseline). **NM-04 verifies this end-to-end now that the
   latch can actually be set via NmiSource.**
2. `i_automap_reset = 1` — the DivMMC automap FSM re-entering the
   reset state. **NM-05 exercises a new internal hook added in Wave B.**
3. `i_retn_seen = 1` — the Z80 RETN instruction completion. **NM-06
   exercises a new `DivMmc::on_retn_seen()` hook wired from the Z80
   RETN execution path.**
4. `automap_held = 1` — one-shot on the rising edge when the DivMMC
   consumer has consumed the NMI. **NM-07 exercises the edge-trigger
   added in Wave B.**

### `o_disable_nmi` accessor (NM-08)

A new `DivMmc::is_nmi_hold() const` accessor is added in Wave B and
returns `automap_held_ OR button_nmi_` per the VHDL `o_disable_nmi`
output signal (`divmmc.vhd:150`). This value is read by `NmiSource` on
each tick for the `divmmc_nmi_hold` signal at `zxnext.vhd:2118`, and
is what drives the FSM transition from HOLD to END on the DivMMC path.

### Task 8 cross-references

Any pre-existing "deferred to Task 8 (Multiface)" annotations on these
eight rows are superseded by the NMI plan. Task 8 Branch A (NMI state
machine) and Branch D (NR 0x02 programmatic NMI) are marked *superseded
by this plan* in `doc/design/TASK-8-MULTIFACE-PLAN.md` §5 (Phase 0 edit
per plan Q2). Task 8 Branch C is scoped down to MF-button wiring only;
the DivMMC-button wiring lives in this plan's Wave B.

## Task 27 C-M1 — per-M1 fast-path gate (CM1-01..06)

Task 27 C-M1 (2026-07-15) added `DivMmc::automap_m1_may_react(pc)` /
`DivMmc::automap_pc_candidate(pc)`: the Emulator's `on_m1_prefetch`
lambda skips `check_automap()` — and the per-M1 `sram_pre_override_*`
computation — when the automap FF state is quiescent AND `pc` is outside
the static entry-point candidate superset. The gate reads live FF state
(no cached flag, no invalidation discipline). Full no-op proof with VHDL
citations sits on the predicate in `src/peripheral/divmmc.h`.
The production RETN path remains cheap: `on_m1_retn_seen()` only latches
a canonical ED 45 pulse, and `on_retn_instruction_complete()` immediately
returns when no clear is pending. DM-RETN-PROPER-01/02 pin canonical
decode on the compatibility seam. The later Atic Atac Next regression
ATIC-NMI-03 additionally proves that the production overlay is gone
before JNext predecodes the returned-to opcode.

Rows in `test/divmmc/divmmc_test.cpp` §20 (suite 140 → 146):

| ID | Test | Notes |
|------|------|-------|
| CM1-01 | Candidate superset contains every VHDL entry-point address | RSTs 0x00-0x38, 0x0066, tape traps 0x04C6/0x04D7/0x0562/0x056A, 0x1FF8-0x1FFF, $3Dxx (divmmc.vhd:120,131 + zxnext.vhd:2892-2908) |
| CM1-02 | Non-entry addresses rejected by the filter | Boundary-adjacent values incl. 0x0067/0x1FF7/0x3CFF/0x3E00 |
| CM1-03 | Quiescent + non-candidate pc: gate=false AND check_automap is a state no-op | The skip-equivalence the production gate relies on |
| CM1-04 | Pending hold: gate=true at non-candidate pc; hold→held promotion fires there | divmmc.vhd:141,148 — promotion acts at ANY pc |
| CM1-05 | Active overlay: gate passes any pc; 0x1FF8 off-trigger deactivates via gated path | divmmc.vhd:131 |
| CM1-06 | button_nmi latched: gate conservatively passes any pc | Deliberate conservatism (no-op even then, proof stays local to FFs) |

Mutation results: dropping the 0x1FF8 range or the 0x0066 boundary →
CM1-01 fails; dropping the FF-state terms → CM1-04/05/06 fail; weakening
the retn-delay wrapper's pending term → DM-RETN-PROPER-01 (here) and
MF-G48-06 (nmi_test) fail.

## GH #339 — the M1 prediction (DM-PRED-01)

`DivMmc::active_on_m1(pc, gates...)` answers, without changing any state, what
`is_active()` will be once `check_automap(pc, true, gates...)` has run for an M1
at `pc`: `held` (the previous M1's hold, divmmc.vhd:141) or an instant-on entry
point of this M1 (:148), conmem (:94), the automap disabled by `nr_0a_4`
(`divmmc_automap_reset`, zxnext.vhd:4112; divmmc.vhd:126) and the port enable
(`rom_en and i_en`, :98). Its first consumer is `Emulator::predict_fetch()`, the
debugger's prediction of the next opcode fetch. Five of its eight arms had no
row of their own.

Row in `test/divmmc/divmmc_test.cpp` §21 (suite 154 → 155):

| ID | Test | Notes |
|----|------|-------|
| DM-PRED-01 | `active_on_m1` equals `is_active()` after `check_automap` on a copy, for every state the product reaches | Nine entry configurations (RST 0x08 instant and delayed on the main and ROM3 paths, every RST, the NMI entry with the button latched, a tape trap, the $3Dxx wildcard, the unmap range over a delayed entry) x seven M1 histories x the eight settings of {port io, nr_0a bit 4, conmem} applied after the history x ten pcs x all sixteen gate tuples = 80 640 probes; the row also asserts it visited delayed-on, conmem, automap-disabled, port-io-off, NMI instant-on, held promotion and unmap (divmmc.vhd:94-99,107-148; zxnext.vhd:2892-2908) |

Mutation results: `held || instant || delayed`, dropping the conmem arm, the
`!enabled_` arm, the port-io arm, or decoding with `button_nmi = false` each
turn DM-PRED-01 red, and the SRCDBG-ID-09..12 and 18 rows in
`source_debug_test` with it.

## GH #196 Phase 1.3 — "Extra coverage" table dropped (2026-08-01)

`doc/testing/TRACEABILITY-MATRIX.md`'s DivMMC+SPI section carried a
4-column "Extra coverage (not in plan)" table (no `Status` column) with
14 rows: `MEM-01..07`, `NRD-01..04`, `SD-01..03`. `grep -rn '"<ID>"'
test/divmmc/divmmc_test.cpp` returns zero hits for all 14 today — none
has a live `check()`/`skip()` call in the current suite. All 14 were
dropped as PHANTOM-REJECTED; the table (and its now-empty header) was
removed from the matrix.

Per-row disposition, from `git log -S'"<ID>"' -- test/divmmc/`:

- **MEM-01..07** (`Write/read slot 1 RAM bank 2`, `Slot 0 writes
  discarded`, `mapram=1 bank=3/!=3 read-only/writable`, `slot 0 reads
  RAM page 3`, `bank switching preserves data`, `read outside range
  returns 0xFF`) — introduced in `86dc8f85` (the original 76-row test
  runner) as direct `DivMmc::read()/write()` byte round-trips, then
  **orphaned** in the Phase 2 per-row rewrite `cdea45b6` (2026-04-15,
  123 rows), which moved DivMMC-mapping coverage onto state-accessor
  assertions (`is_ram_mapped()`, `is_rom_mapped()`, `is_read_only()`,
  `bank()`) instead of byte-level read/write. MEM-03 and MEM-04
  are now asserted in substance by the live rows **CM-06** and **CM-07**
  respectively (§2 "conmem paging" — identical
  `write_control()` setup, same VHDL citation `divmmc.vhd:100`/`:95-96`,
  via accessor rather than round-trip). MEM-02 overlaps **CM-05**
  (`is_read_only()`) and, at the Mmu-overlay tier, **PRI-01**/**PRI-04**
  (§11), which prove the ROM-read-only / discarded-write behaviour via
  an actual byte round-trip through `Mmu`. MEM-01 overlaps **CM-02**/
  **CM-04** (mapping-only, different bank number) and **PRI-02** (an
  actual round-trip, again via the `Mmu` overlay rather than `DivMmc`
  directly). **MEM-05** (`slot 0 reads RAM page 3`, proving
  `divmmc.vhd:96`'s `ram_bank <= X"3" when page0='1' else
  i_divmmc_reg(3 downto 0)` — i.e. that page0 resolves to the
  hard-coded bank 3 *regardless of the bank-select register value*) is
  **not** covered in substance by any live row, contrary to this note's
  earlier revision. **CM-03** (and its automap analog **AM-03**) were
  considered but do not prove it: both assert only
  `is_ram_mapped(0x0000) && !is_rom_mapped()` with the bank register
  left at 0, which merely proves "page0 is RAM, not ROM" in mapram
  mode — `is_rom_mapped()` is `is_active() && !mapram_`
  (`src/peripheral/divmmc.h:189`), and neither `is_ram_mapped()` nor
  `ram_page_for()` reads `bank_` for `addr < 0x2000`
  (`src/peripheral/divmmc.cpp:555-560` hard-codes `return 3`), so both
  assertions would still pass unchanged if the hard-coded-3 rule were
  removed and page0 fell back to following the bank register instead.
  No live row anywhere (checked `CM-03`, `AM-03`, `PRI-01`, `PRI-02`,
  `PRI-04`) seeds a non-zero bank register and then confirms page0
  still resolves to bank 3. **MEM-05**, **MEM-06** (bank-switch data
  isolation) and **MEM-07** (out-of-range read fallback) therefore all
  have **no live equivalent of any kind** today — true gaps, not just a
  changed mechanism.
- **NRD-01..04** (`NR 0xB8/0xB9/0xBA/0xBB` reset defaults 0x83/0x01/
  0x00/0xCD) — introduced in `86dc8f85`, orphaned in `cdea45b6`. The
  default values are stated as a documented precondition in the
  `group_ep()` comment (line 607: "Default NR state per reset:
  B8=0x83, B9=0x01, BA=0x00, BB=0xCD") and exercised behaviourally by
  EP-01..12 / NR-01.. (their *consequences* once latched), but no live
  row reads a register back and asserts the raw default value. No
  direct replacement found.
- **SD-01..03** (`SdCardDevice`-level: initial exchange returns 0xFF,
  deselect after reset, not mounted initially) — introduced in
  `86dc8f85` against `SdCardDevice` directly (not `DivMmc`/`SpiMaster`),
  orphaned in `cdea45b6`. SD-02's original assertion was a placeholder
  smoke test (`check("SD-02", ..., true, "")` — asserted nothing). The
  live row **SS-15** (§12 "Port 0xE7 CS") now asserts the same
  underlying contract for real — `SpiMaster::reset()` pulses
  `deselect()` on every selected device before clearing CS (VHDL
  `zxnext.vhd:3308-3309`) — via `SpiMaster`/`MockSpiDevice` rather than
  `SdCardDevice`, so SD-02 is superseded by a stronger row. SD-01 and
  SD-03 test `SdCardDevice` in isolation, which is properly the domain
  of the separate "SD Card" subsystem's own `test/sdcard/sdcard_test.cpp`
  (out of scope for this change; not touched).

## GH #201 — the SPI-master FSM cluster: WONT (2026-09-24)

**Owner decision, 2026-09-24: document it and do not do it.** Seventeen rows
are struck above — `SX-06..10` (§13), `ST-01..08` (§14) and `ML-01`, `ML-02`,
`ML-04`, `ML-06` (§15). They were the entirety of this subsystem's `missing`
column, which now reads zero. Nothing was asserted to get there and nothing
about the emulator changed: the rows describe hardware jnext deliberately does
not model, and saying so is the honest disposition.

### What the rows ask for

`serial/spi_master.vhd` is 179 lines and a genuine bit-level state machine. It
is instantiated once, at `zxnext.vhd:3282-3298`, clocked by `i_CLK_CPU`
(`:3284`) — "twice the spi sck frequency" (`spi_master.vhd:43`), which is what
makes a byte 16 clocks and a bit 2.

| VHDL | What it is |
|------|------------|
| `spi_master.vhd:66` | `state_r : std_logic_vector(4 downto 0) := "10000"` — bit 4 is the idle flag, bits 3:0 the 16-step counter |
| `:82` | `spi_begin` — a transfer may start from idle **or** from the last state, which is how back-to-back transfers pipeline |
| `:86-87` | `state_last` (counter at `X"F"`) and `state_idle` (`state_r(4)`) |
| `:89-100` | the counter process: `"10000"` on reset, all-zeros on `spi_begin`, `+1` on every clock while not idle |
| `:104-117` | output shift register — all-ones on a read, `i_spi_mosi_dat` on a write, shifted left with a '1' fill on each `state_r(0)='1'` |
| `:121,129,140` | `state_r0_d` / `state_last_d`, control signals delayed one cycle "due to external synchronization of spi sck and mosi" |
| `:145-157` | input shift register, 7 bits, shifted on the *delayed* edge and deliberately independent of the output one — "without synchronization, problems are seen in some sd cards at higher system frequencies" |
| `:164-165` | `miso_dat <= ishift_r & i_spi_miso` at `state_last_d`; the eighth bit is taken live off the pin |
| `:172-173` | `o_spi_sck <= state_r(0)`, `o_spi_mosi <= oshift_r(7)` |
| `:177` | `o_spi_wait_n <= state_idle or state_last_d` |

Every struck row asserts one of those signals at one of those edges. None is
reachable, because jnext's `SpiMaster` has no counter: `write_data()` and
`read_data()` perform the entire byte exchange synchronously
(`src/peripheral/spi.cpp:176-225`), and `spi_wait_n()` is a literal
`return true` (`src/peripheral/spi.h:103`). That is a documented design choice
rather than an oversight — the doc-comment at `spi.h:92-102` states it and says
why. There was therefore no honest way to close these rows short of building
the FSM, and no placeholder tests were written.

### Why it was declined

**The cluster has exactly one user-visible payoff, and it is not the rows.**
`o_spi_wait_n` is the DMA's wait input: produced into `spi_wait_n` at
`zxnext.vhd:3297`, combined at `:1844` (`dma_wait_n <= z80_wait_n and
spi_wait_n`) and consumed by the DMA instance at `:1784`. The rule it enforces
is spelled out in the comment immediately above the instantiation,
`zxnext.vhd:3274` — "read/write to SPI must be separated by 16 cycles (dma has
wait to guarantee this)". So on hardware a DMA-via-SPI burst is paced at ~16
SPI clocks per byte; in jnext it completes in zero. That is gap **G137**, and
it is the whole of the observable difference. Everything else in the cluster —
the SCK and MOSI pins, per-bit MISO shifting, the independence of the two shift
registers — is internal to an FPGA module whose software-visible contract is
one byte in, one byte out. `SX-01..05`, `SX-11/12`, `ST-09`, `ML-03` and
`ML-05` already pin that contract LIVE.

**Against that, the SPI master sits on the hottest part of the boot path.**
`SdCardDevice` is driven entirely through `SpiMaster::write_data` /
`read_data`, and a NextZXOS boot issues roughly 250 000 SPI bytes (the figure is
in the GH #244 logging-guard comment at `src/peripheral/spi.cpp:191-194`).
Turning one synchronous call into a 16-step machine changes when every one of
those bytes lands relative to the CPU. The concretely endangered paths, by name:

- the FPGA boot ROM → `TBBLUE.FW` → NextZXOS chain, i.e. the
  `boot-nextzxos-welcome` / `-menu` / `-splash` / `-dotls` regression rows;
- esxdos / FatFs block reads under `--load` of a `.nex`;
- `soft-reset-to-nextzxos-func`, which re-enters the boot chain with the card
  mid-protocol;
- the DMA suite, because `spi_wait_n` stops being a constant and starts gating
  `dma_wait_n` (`src/peripheral/dma.h:116`);
- save-state and rewind, because the FSM adds a counter, two shift registers and
  two delayed flags to serialised state, and a restore taken mid-transfer has to
  mean something.
- performance: 250 000 bytes × 16 states is ~4 M extra steps per boot on a path
  that is already profiled.

The reset semantics are a further trap. `zxnext.vhd:3285` hardwires
`i_reset => '0'` on the instance, so the VHDL's own reset clauses never fire.
That is why `miso_dat` survives a soft reset (V12-DIVMMC-01), why the live
`SX-04` and `ML-05` assert the signal-declaration value `0x00`
(`spi_master.vhd:74`) rather than the reset clause's `0xFF`, and why
`SpiMaster::reset()` pulses `deselect()` without clearing bindings (SS-15). An
FSM rewrite walks straight back into that ground.

### The cheaper alternative, if G137 is ever taken up

G137 can be closed **without** an FSM. Derive `spi_wait_n()` from a per-byte
cycle stamp — idle unless fewer than 16 SPI clocks have elapsed since the last
exchange — which paces the DMA correctly at byte granularity and leaves the
transfer path untouched. That would honestly close `ST-05`, `ST-06` and
`ML-06`, i.e. the DMA-pacing rows, and leave the other fourteen struck. It
carries a fraction of the risk above, because no SPI byte would move at a
different time than it does today. This is the option to reach for first.

### Sizing, if this is ever revisited

Roughly one day for the counter, `wait_n`, DMA pacing and the save-state fields,
then two to three days shaking out the boot chain, which is where the surprises
will be. Full per-bit modelling (`SX-07..09`, `ML-01`, `ML-02`, `ML-04`) roughly
doubles that and buys nothing observable.

### Provenance

Escalated by the GH #201 group-F author on 2026-09-24 and decided the same day.
Every VHDL line cited here was re-read against `cores/zxnext/src/` while the
decision was recorded. **Five factual corrections came out of that re-reading**,
and they are listed in full because the count itself is the point: an escalation
memo and a plan doc can both be confidently wrong, and only re-derivation finds
it.

1. `state_r` is declared at `spi_master.vhd:66`. The escalation said `:65`,
   which is `signal state_idle`.
2. The "separated by 16 cycles" comment §15 attributed to `spi_master.vhd` is at
   `zxnext.vhd:3274` — it appears nowhere in `spi_master.vhd`. It reads "read/
   write to SPI must be separated by 16 cycles (dma has wait to guarantee this)",
   which is the hardware saying in its own words that the rule exists for the
   DMA. That is what makes G137 the only consumer in this cluster.
3. The §13 `SX-04` and §15 `ML-05` **table cells** asserted the `i_reset` clause
   ("all 1s") as the expected value, contradicting the live rows they name.
4. Two **prose** statements did the same and were missed by a table-scoped
   search: the `ML-05` bullet in "Current status" above, and the "Pipeline delay
   in SPI reads" section, whose stated reason also conflated the MOSI fill byte
   with the MISO result. Found only by sweeping the whole document for `0xFF` /
   "all 1s" / "all ones" / `ishift_r`.
5. In `test/traceability-exceptions.conf` (not this file): the MMC-02 note
   claimed G41 is filed at "likelihood L". G41 has no Likelihood field and the
   gaps doc has no such column. Corrected there.

Items 3 and 4 are the same defect class GH #201 exists to remove, and both are
invisible to the matrix, whose description for an asserted row comes from the
test source — so no gate can ever catch them. Every corrected site records what
it used to say.

One observation worth keeping, from item 5. Items 1-4 were caught because
checking a claim against the VHDL had become reflex. Item 5 was not, and it is
the only one that reached a commit: it was a claim about the schema of one of
**our own documents**, not about hardware. A memo asserting what one of our
files contains deserves the same `grep` that a memo asserting what the VHDL
contains gets.
