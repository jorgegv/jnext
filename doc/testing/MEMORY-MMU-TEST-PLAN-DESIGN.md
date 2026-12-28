# Memory — MMU & RAM Compliance Test Suite

VHDL-derived compliance test plan for the Memory/MMU subsystem of the JNEXT
ZX Spectrum Next emulator. All expected behaviour is derived exclusively from
the VHDL source (`zxnext.vhd`), not from the C++ implementation.

## Purpose

The MMU subsystem translates Z80 addresses (0x0000-0xFFFF) into physical SRAM
addresses (22-bit, up to 4 MB) through an 8-slot paging scheme. It is the
foundation for all memory access in the emulator. This test suite validates:

- 8K MMU slot assignment via NextREGs 0x50-0x57
- Legacy 128K/+3 paging via ports 0x7FFD, 0x1FFD, 0xDFFD, 0xEFF7
- ROM selection and read-only enforcement
- Config mode and ROMRAM bank
- Alternate ROM (NR 0x8C)
- Layer 2 memory mapping overlay
- Bank 5/7 special handling (dual-port VRAM)
- Memory contention rules
- Address-to-SRAM translation formula
- NR 0x8E unified paging register
- Pentagon/Profi mapping modes (NR 0x8F)
- +3 special paging modes

## Current status

Rewrite in Phase 2 per-row idiom merged on main 2026-04-15 (`task1-wave1-mmu`).

Task 8 Wave 1 (`task8-t1-mmu`, 2026-04-28) closed 5 skips and re-homed 1:
- **BOOT-OVL-01 / BOOT-OVL-02 (G140)**: VHDL-faithful boot ROM mirror.
  `Mmu::read()` now gates `addr < 0x4000` (VHDL zxnext.vhd:1856,
  cpu_a(15:14)='00') and indexes `addr & 0x1FFF` (VHDL:3199-3204,
  cpu_a(12:0) — 13-bit, 8 KB span — so upper 8 KB mirrors lower 8 KB).
- **BOOT-OVL-03 (G157)**: Wrong-sized boot ROM blob. `Mmu::set_boot_rom`
  now materialises an 8 KB internal buffer, zero-padding short blobs and
  truncating long ones, with a warn-level diagnostic. Read path is
  always real-hardware-faithful regardless of caller size.
- **BOOT-NEX-01 / BOOT-NEX-02 (G155)**: NEX `ram_required` validation.
  Added inline static helpers `NexLoader::ram_required_kb` /
  `ram_required_fits` (header-resident so unit tests link without
  jnext_core). `NexLoader::apply` aborts with a clear error before any
  bank load when required > installed RAM.
- **EF7-06 (G143) RE-HOME**: port_eff7_io_en gate added on the EFF7
  port handler in `src/core/emulator.cpp` (mirrors the existing NR 0x82
  b2 gate on DFFD). Original 2026-04-28 fix gated against NR 0x84 b2;
  Tier A SKIP-reduction (2026-05-04) corrected this to NR 0x85 b2 per
  VHDL `zxnext.vhd:2392,2441` — `internal_port_enable(26)` sits in the
  nr_85 range. Re-homed live at `test/mmu/mmu_integration_test.cpp`
  (MMU-EF7-IO-EN-00..02).
- mmu_test counts: 41 → 36 skips (5 closures); 137 → 142 pass; 0 fails.

Measured on main 2026-04-21 post-Task-3 MMU Wave 1 merges:

- **145 plan rows total** (N8E-05 split into 05a/05b + CON-12 split into 12a/12b + L2M-02 split into 02a/02b in test — aggregated by matrix script per SUBLETTERS rule).
- **mmu_test binary**: **148 pass, 0 fail, 0 skip** — FULLY GREEN.
- Task-3 Wave 1 (2026-04-21) closed the last 13 skips via three parallel branches:
  - **Feature X** `task3-mmu/floating-bus` (commit 19ca74e): floating-bus gate on RAM slots when page ≥ 0xE0. In `Mmu::rebuild_ptr`, `slot >= 2 && page >= 0xE0` → `read_ptr_[slot]=write_ptr_[slot]=nullptr`, the existing null-pointer handling returns 0xFF on read and drops writes per VHDL zxnext.vhd:3060-3061 (`sram_pre_active='0'` on inactive RAM). Un-skipped MMU-12, ADR-09, ADR-10.
  - **Feature Y** `task3-mmu/altrom-arb` (commits 073930b + 7e54734): NR 0x8C altrom SRAM arbiter — read + write paths. Read takes altrom when `altrom_en=1 AND altrom_rw=0` (VHDL:3078, read-only altrom); write takes altrom when `altrom_en AND altrom_rw` (write-over). Machine-type-aware `alt_128_n` selector per VHDL:2981-3008; page index per VHDL:3117 maps to SRAM pages 12..15. Un-skipped ROM-09, ALT-08, PRI-06.
  - **Feature Z** `task3-mmu/int-rehome` (commits 3cadc60 + 5dc3543): re-home 6 bare-class skips whose observables live on other subsystems. P7F-11 → ULA tests (S15.02/04); L2M-05/06 → 4 new check()s in nextreg_integration_test.cpp; PRI-01/02/04 → tracking skips in divmmc_test.cpp. Also fixed a latent NR 0x12/0x13 readback bug surfaced by the critic: NextReg::write stores raw regs_[] pre-dispatch, so reads returned the unmasked byte instead of the VHDL-spec 7-bit masked value (zxnext.vhd:5930-5931). Installed read_handlers on NR 0x12/0x13 pulling from Layer2 directly.
- **P1F-07 (+3 disk motor)**: converted to WONT comment on 2026-04-21 (commit 3dd892a) — refinement of feedback_unobservable_audit_rule.md category G, explicit decision record (jnext does not model the +3 FDC; NextZXOS / SD / NEX loaders cover relevant software).
- (Historical earlier work preserved below for context; no new skips remaining.)
- Phase 2 D2 (`fix/mmu-branch-d2`) un-skipped L2M-02 (Layer 2 read-over via port 0x123B bit 2 `layer2_map_rd_en`). Renamed `Mmu::set_l2_write_port` → `Mmu::set_l2_port` (atomic latch of both read-enable bit 2 and write-enable bit 0 per VHDL zxnext.vhd:3918). Added L2 read block to `Mmu::read()` — priority after DivMMC, before config-mode/MMU (VHDL:3100-3107); page math byte-identical to write path (VHDL:2966-2971). Added `l2_read_enable_` state (save/load round-trip + reset-clear parity with write side). Split L2M-02 into 02a (positive: read-enable=1 returns L2-bank byte) + 02b (discriminative: read-enable=0 returns MMU byte — catches stuck-enabled bug). Refreshed `divmmc_test.cpp:R3-03` skip-reason comment (stale L2-write-only claim). VHDL citations inline in test rows.
- Phase 2 D1 (`fix/mmu-branch-d1`) un-skipped 12 rows: CON-01..12 (memory-contention gate per VHDL zxnext.vhd:4481 i_contention_en AND :4489-4493 mem_contend). Added four VHDL-spec inputs to `ContentionModel`: `mem_active_page`, `cpu_speed` (2 bits), `pentagon_timing`, `contention_disable`; plus combined `is_contended_access()` gate. NR 0x07/0x08 write handlers and `Emulator::init()` now mirror into the model (runtime tick-loop integration explicitly deferred — known regression risk). Added discriminative CON-12b (48K + `set_pentagon_timing(true)`) to catch hypothetical `build()` bugs where Pentagon machine-type fall-through alone would mask a broken gate. Fixed plan-doc CON-06 arithmetic typo (page 0x04 not 0x02 — bit 1 of 0x02 is 1, would be contended). VHDL citations inline in test rows.
- Phase 2 B (`fix/mmu-branch-b`) un-skipped 13 rows: N8E-01..06 (unified paging write + read-back, NR 0x8E bypasses paging lock, bit 3=1 clears DFFD(3)), N8F-01..05 (mapping modes incl. Pentagon-512/1024 bank composition, EFF7(2) gates P1024 lock override, bank(6) forced 0 in Pentagon modes), LCK-05 (Pentagon-1024 overrides lock via `effective_paging_locked()`), LCK-07 (NR 0x8E bypasses lock). Added `nr_8f_mode_` storage + `compose_bank_` helper replacing the Branch-A `apply_legacy_paging_` bank-math. VHDL citations: zxnext.vhd:3662-3734 (NR 0x8E write decode), 3763-3769 (Pentagon bank composition), 3787-3794 (NR 0x8F storage — no reset process; declaration-level default only per VHDL:888), 3801 (pentagon_1024_en final composition), 6159 (NR 0x8E read-back formula).
- **NR 0x8F reset**: does NOT clear `nr_8f_mode_` on either hard OR soft reset. VHDL has no reset process for `nr_8f_mapping_mode`; FPGA configuration-time default is the only zero event. Deviates from Branch C convention but matches VHDL exactly.
- Phase 2 C0 (commit `354fa14`) landed NR 0x08 bit 7 paging unlock — un-skipped P7F-14 and LCK-04.
- Phase 1a re-triage: un-skipped BNK-01..04 (dual-port bypass outcome tests). MMU-12, ADR-09, ADR-10 were initially un-skipped but REVERTED to skip() after independent critic review flagged SX-02 anti-pattern (tests encoded JNEXT's `to_sram_page` truncation as the oracle instead of VHDL's `sram_pre_active=0` floating-bus semantics per zxnext.vhd:3060-3061).
- Phase 2 C (`fix/mmu-branch-c`) un-skipped 16 rows: ROM-01..07 (machine-type / sram_rom accessor per zxnext.vhd:2981-3008), ALT-01..07 + ALT-09 (NR 0x8C altrom register storage + decoded accessors), plus a bonus un-skip for RW-02 in the integration tier via the NR 0x08 read handler (bit 7 = NOT paging-lock, bit 6 = contention-disable).
- Phase 2 C also added `Mmu::reset(bool hard)` overload: VHDL-faithful soft reset now preserves `paging_locked_`, `contention_disabled_`, and NR 0x8C bits 3:0 across RESET_SOFT (all three previously cleared unconditionally — a pre-existing divergence from C0 that Branch C took care of while adding the NR 0x08 bit 6 + NR 0x8C state). VHDL citations: zxnext.vhd:1730 (hard-reset signal), 2253-2256 (NR 0x8C nibble copy), 3646-3648 (port_7ffd_reg clear), 4930-4935 (contention_disable clear).
- Phase 2 A (`fix/mmu-branch-a`) un-skipped 12 rows (DFF-01..07, LCK-03, EF7-01..04) and added 2 new rows (DFF-08, EF7-05) covering soft-reset preservation — all 14 passing. Implemented `Mmu::write_port_dffd` (lock-gated per VHDL:3691) + `Mmu::write_port_eff7` (ungated per VHDL:3781); EFF7 bit 3 re-maps slots 0/1 to RAM pages 0x00/0x01 per VHDL:4636-4644; DFFD bank composition `port_7ffd(2:0) | (port_dffd(4:0)<<3)` per VHDL:3763-3766. Soft reset preserves both registers (VHDL:3687, :3777) AND their downstream page-map effects (DFFD→MMU6/7, EFF7→MMU0/1) via a post-seed `apply_legacy_paging_()` call in `Mmu::reset(false)` — emulator must re-assert because our MMU state is imperative where VHDL is combinational.
- Phase 2 A.1 (`fix/palette-pal-bugs`) resolved 3 palette FAILs surfaced by Phase 1b's integration rewrite (PAL-01/03/06). Root cause: NR 0x41 read handler returned stale `regs_[0x41]`; write-side was already correct. Fix added `PaletteManager::read_8bit(target, idx)` + wired NR 0x41 reader in `src/core/emulator.cpp:220`. VHDL: zxnext.vhd:6038-6039. Aggregate unit went 2721/3/527 → 2724/0/527.
- **Previously-listed RST-01/RST-02 failures**: already fixed by earlier reset-seed work — all eight RST rows pass (MMU0/MMU1 seed to the 0xFF ROM sentinel per VHDL zxnext.vhd:4611-4618).
- **Remaining 13 skips blocked by** 3 DivMmc-overlay rows (PRI-01/02/04) destined for integration tier, 2 altrom SRAM-arbiter overrides (ALT-08, ROM-09 — need full sram_pre_rdonly wiring), NR 0x12/0x13 shadow L2M-05/06 (integration tier), Tilemap NR 0x1B read cycling (Phase 2 E), plus 5 additional integration-tier rows owned by cross-subsystem fixtures. All pure MMU-surface work on the VHDL paging/overlay axis is now complete.
- **VHDL-deviation backlog from Phase 1a critic:** MMU-12 / ADR-09 / ADR-10 observable: page ≥0xE0 on a RAM slot. VHDL inactivates; JNEXT wraps via `to_sram_page` and reads ROM-in-SRAM page 0 instead. Real deviation, no known software impact today. Fix: either gate RAM slots on mmu_A21_A13(8) or document the simplification.
- **Pre-existing soft-reset divergence (informational):** `nr_04_romram_bank_` is cleared unconditionally on every Mmu reset; VHDL (zxnext.vhd:1104) initialises the signal with no reset process — holds across both domains. Benign for current boot path (firmware rewrites NR 0x04 before each config_mode entry). Flagged as backlog.

## VHDL Architecture Summary

### Physical Memory Map (SRAM)

From `zxnext.vhd` lines 2920-2931:

| Address Range       | Size  | Content               | A20:A16  |
|---------------------|-------|-----------------------|----------|
| 0x000000 - 0x00FFFF | 64K   | ZX Spectrum ROM       | 00000    |
| 0x010000 - 0x011FFF |  8K   | DivMMC ROM            | 00001,000|
| 0x012000 - 0x013FFF |  8K   | unused                | 00001,001|
| 0x014000 - 0x017FFF | 16K   | Multiface ROM,RAM     | 00001,01 |
| 0x018000 - 0x01BFFF | 16K   | Alt ROM0 128K         | 00001,10 |
| 0x01C000 - 0x01FFFF | 16K   | Alt ROM1 48K          | 00001,11 |
| 0x020000 - 0x03FFFF | 128K  | DivMMC RAM            | 00010    |
| 0x040000 - 0x05FFFF | 128K  | ZX Spectrum RAM       | 00100    |
| 0x060000 - 0x07FFFF | 128K  | Extra RAM             |          |
| 0x080000 - 0x0FFFFF | 512K  | 1st Extra IC RAM      |          |
| 0x100000 - 0x17FFFF | 512K  | 2nd Extra IC RAM      |          |
| 0x180000 - 0x1FFFFF | 512K  | 3rd Extra IC RAM      |          |

### MMU Registers (NR 0x50-0x57)

Eight 8-bit registers, one per 8K slot:

| Slot | NR   | Address Range       | Reset Value |
|------|------|---------------------|-------------|
| 0    | 0x50 | 0x0000 - 0x1FFF    | 0xFF        |
| 1    | 0x51 | 0x2000 - 0x3FFF    | 0xFF        |
| 2    | 0x52 | 0x4000 - 0x5FFF    | 0x0A        |
| 3    | 0x53 | 0x6000 - 0x7FFF    | 0x0B        |
| 4    | 0x54 | 0x8000 - 0x9FFF    | 0x04        |
| 5    | 0x55 | 0xA000 - 0xBFFF    | 0x05        |
| 6    | 0x56 | 0xC000 - 0xDFFF    | 0x00        |
| 7    | 0x57 | 0xE000 - 0xFFFF    | 0x01        |

**Page value 0xFF** = ROM. When a slot has value 0xFF, the MMU address formula
produces `mmu_A21_A13(8) = '1'`, which causes the ROM path to be selected
instead of RAM.

### Address Translation Formula

```
mmu_A21_A13 = (0x01 + mem_active_page(7 downto 5)) & mem_active_page(4 downto 0)
```

This maps page N to physical SRAM address `(0x01 + N/32) * 8K + (N mod 32) * 8K`,
effectively: `sram_base = (N + 32) * 8192` for page N. If `mmu_A21_A13(8)` is
set (i.e., page >= 224), the address overflows and the ROM/config path is taken.

The full SRAM address is: `sram_addr = sram_A21_A13 & cpu_a(12 downto 0)`.

### Memory Decode Priority

**0-16K region** (cpu_a(15:14) = "00"):
1. Boot ROM
2. Multiface
3. DivMMC
4. Layer 2 mapping
5. MMU
6. Config mode (NR 0x04 ROMRAM bank)
7. ROMCS expansion bus
8. ROM

**16K-48K region** (cpu_a(15:14) = "01" or "10"):
1. Layer 2 mapping
2. MMU

**48K-64K region** (cpu_a(15:14) = "11"):
1. MMU only

### ROM Selection

ROM page is determined by `sram_rom` (2-bit) based on machine type:

**48K mode**: Always ROM 0 (`sram_rom = "00"`), unless altrom lock overrides.

**+3 mode**: ROM selected by `port_1ffd_rom = port_1ffd_reg(2) & port_7ffd_reg(4)`:
- 00 = ROM 0 (128K editor)
- 01 = ROM 1 (128K syntax)
- 10 = ROM 2 (+3 DOS)
- 11 = ROM 3 (48K BASIC)

**128K mode**: ROM selected by `port_1ffd_rom(0) = port_7ffd_reg(4)`:
- 0 = ROM 0 (128K editor)
- 1 = ROM 1 (48K BASIC)

Altrom lock (NR 0x8C bits 5:4) overrides the ROM selection in all modes.

### Port 0x7FFD — 128K Paging

```
Bit 0-2: RAM bank for slot 6/7 (bank bits 2:0)
Bit 3:   Shadow screen select (bank 5 or 7 for ULA)
Bit 4:   ROM select bit 0
Bit 5:   Lock bit (when set, ports 7FFD/1FFD/DFFD are locked)
```

On write, MMU6/MMU7 are set to `port_7ffd_bank & '0'` / `port_7ffd_bank & '1'`.

`port_7ffd_bank` is a 7-bit value composed from multiple registers:
```
port_7ffd_bank(2:0) = port_7ffd_reg(2:0)
port_7ffd_bank(4:3) = port_7ffd_reg(7:6)  [Pentagon mode]
                     = port_dffd_reg(1:0)  [otherwise]
port_7ffd_bank(5)   = port_dffd_reg(2)    [normal]
                     = pentagon_1024_en AND port_7ffd_reg(5)  [Pentagon 1024]
port_7ffd_bank(6)   = 0                   [Pentagon or Profi]
                     = port_dffd_reg(3)    [otherwise]
```

Lock: `port_7ffd_locked = 0` when Pentagon-1024 enabled or Profi mode with
dffd(4)=1; otherwise `port_7ffd_locked = port_7ffd_reg(5)`.

### Port 0xDFFD — Extra RAM Bits

```
Bit 0-4: Extra paging bits (port_dffd_reg)
Bit 6:   Profi bank 6 enable (port_dffd_reg_6)
```

Write requires `port_7ffd_locked = 0` OR Profi mode enabled.

### Port 0x1FFD — +3 Paging

```
Bit 0: Special mode enable (port_1ffd_special)
Bit 1: port_1ffd_reg(1) — used in special mode RAM config
Bit 2: port_1ffd_reg(2) — ROM bank select high bit
Bit 3: Disk motor (separate handling)
```

Write requires `port_7ffd_locked = 0`.

### +3 Special Paging Mode

When `port_1ffd_special = 1`, all 8 MMU slots are set to all-RAM
configurations. Let R21 = `port_1ffd_reg(2) or port_1ffd_reg(1)`,
R21_and = `port_1ffd_reg(2) and port_1ffd_reg(1)`,
R1not2 = `not(port_1ffd_reg(2)) and port_1ffd_reg(1)`:

| Config bits (2:1) | MMU0 | MMU1 | MMU2 | MMU3 | MMU4 | MMU5 | MMU6 | MMU7 |
|-------------------|------|------|------|------|------|------|------|------|
| 00 (bits=00)      | 0x00 | 0x01 | 0x02 | 0x03 | 0x04 | 0x05 | 0x06 | 0x07 |
| 01 (bits=01)      | 0x08 | 0x09 | 0x0A | 0x0B | 0x0C | 0x0D | 0x0E | 0x0F |
| 10 (bits=10)      | 0x08 | 0x09 | 0x0A | 0x0B | 0x0C | 0x0D | 0x06 | 0x07 |
| 11 (bits=11)      | 0x08 | 0x09 | 0x0E | 0x0F | 0x0C | 0x0D | 0x06 | 0x07 |

Derivation from VHDL (line 4625-4632):
- MMU0 = `0x0` & R21 & `00` & `0` — e.g., for bits=01: 0x08
- MMU1 = `0x0` & R21 & `00` & `1` — e.g., for bits=01: 0x09
- MMU2 = `0x0` & R21 & R21_and & `1` & `0`
- MMU3 = `0x0` & R21 & R21_and & `1` & `1`
- MMU4 = `0x0` & R21 & `10` & `0`
- MMU5 = `0x0` & R21 & `10` & `1`
- MMU6 = `0x0` & R1not2 & `11` & `0`
- MMU7 = `0x0` & R1not2 & `11` & `1`

### Port 0xEFF7

```
Bit 2: port_eff7_reg_2 — disables Pentagon 1024 mode when set
Bit 3: port_eff7_reg_3 — forces ROM pages 0,1 into MMU0/MMU1 (RAM at 0x0000)
```

When `port_eff7_reg_3 = 1` (and not in special mode), MMU0/MMU1 are set to
0x00/0x01 (RAM pages) instead of 0xFF (ROM).

### NR 0x8E — Unified Paging Register

Single-write register that simultaneously updates ports 7FFD, DFFD, and 1FFD:

```
Bit 7:   port_dffd_reg(0)  — extra RAM bit 0
Bit 6:4: port_7ffd_reg(2:0) — bank select (only if bit 3 = 1)
Bit 3:   Enable bank select (when 1, bits 7,6:4 update bank; when 0, bit 0 updates ROM)
Bit 2:   Special mode enable → port_1ffd_reg(0)
         When bit 2 = 0 AND bit 3 = 1: ROM select is NOT changed
         When bit 2 = 0: port_7ffd_reg(4) = bit 0
Bit 1:   port_1ffd_reg(2) — +3 ROM high / special config
Bit 0:   port_1ffd_reg(1) — special config
         When bit 2 = 0 AND bit 3 = 0: port_7ffd_reg(4) = bit 0 (ROM select)
```

Read-back at NR 0x8E returns:
`port_dffd_reg(0) & port_7ffd_reg(2:0) & '1' & port_1ffd_reg(0) & port_1ffd_reg(2) & ((port_7ffd_reg(4) AND NOT port_1ffd_reg(0)) OR (port_1ffd_reg(1) AND port_1ffd_reg(0)))`

### NR 0x8F — Mapping Mode

```
Bits 1:0: Mapping mode
  00 = Standard ZX Next (default)
  01 = Profi mode (DISABLED in VHDL — hardcoded to 0)
  10 = Pentagon 512K
  11 = Pentagon 1024K
```

Note: Profi mode is commented out in VHDL (`nr_8f_mapping_mode_profi <= '0'`).

Pentagon mode changes how `port_7ffd_bank` is composed (bits 7:6 of 7FFD used
instead of DFFD bits 1:0).

Pentagon-1024 mode: `port_7ffd_locked` is forced to 0, allowing unlimited bank
switching. Enabled when mode=11 AND `port_eff7_reg_2 = 0`.

### Config Mode (NR 0x03/0x04)

When `nr_03_config_mode = 1` (set during boot/firmware), the 0-16K region maps
to the ROMRAM bank specified by NR 0x04 instead of ROM:
```
sram_pre_A21_A13 = nr_04_romram_bank & cpu_a(13)
```

NR 0x04 value depends on board issue:
- Issue 2-4: `'0' & nr_wr_dat(6:0)` (7-bit, max 128 banks)
- Issue 5+: `nr_wr_dat` (8-bit, max 256 banks)

### Alternate ROM (NR 0x8C)

```
Bit 7: Enable alternate ROM (nr_8c_altrom_en)
Bit 6: Read/Write enable (nr_8c_altrom_rw) — when 1, alt ROM is writable
Bit 5: Lock ROM1 selection (nr_8c_altrom_lock_rom1)
Bit 4: Lock ROM0 selection (nr_8c_altrom_lock_rom0)
Bit 3:0: Preserved across reset (copied to bits 7:4 on reset)
```

When altrom is enabled AND the access is to ROM space:
- Address: `"0000011" & sram_pre_alt_128_n & cpu_a(13:0)`
- Alt ROM 0 (128K): SRAM 0x018000-0x01BFFF
- Alt ROM 1 (48K): SRAM 0x01C000-0x01FFFF

The `sram_alt_128_n` signal selects which alt ROM based on the current ROM page
and lock bits. When altrom_rw=0, ROM space is read-only even with alt ROM enabled.

### Bank 5 and Bank 7 Special Handling

Pages 0x0A and 0x0B (bank 5) and page 0x0E (bank 7) are flagged as special
because they are implemented as dual-port BRAM on the FPGA, shared with the
ULA/tilemap video hardware:

```
mem_active_bank5 = '1' when mem_active_page = 0x0A or mem_active_page = 0x0B
mem_active_bank7 = '1' when mem_active_page = 0x0E
```

When these pages are active, `sram_active` is set to 0 (no external SRAM
access) and the CPU reads/writes through the BRAM interface instead.

Note: page 0x0F is NOT flagged as bank7 — only 0x0E.

### Memory Contention

Contention is enabled when ALL of:
- `nr_08_contention_disable = 0`
- NOT Pentagon timing
- CPU speed = 3.5 MHz (both speed bits = 0)

Memory contention applies based on timing mode and active page:
- Pages must be in the range 0x00-0x0F (16K banks 0-7) — `mem_active_page(7:4) = "0000"`
- **48K timing**: only bank 5 pages (0x0A, 0x0B) — `mem_active_page(3:1) = "101"`
- **128K timing**: odd banks (pages where bit 1 = 1) — `mem_active_page(1) = '1'`
- **+3 timing**: banks >= 4 (pages where bit 3 = 1) — `mem_active_page(3) = '1'`

Port contention: `(NOT cpu_a(0)) OR port_7ffd_active OR port_bf3b OR port_ff3b`

### Layer 2 Memory Mapping

When Layer 2 mapping is enabled via port 0x123B:
- Read enable: `port_123b_layer2_map_rd_en`
- Write enable: `port_123b_layer2_map_wr_en`
- Overrides MMU for the mapped address range

The L2 base bank is determined by NR 0x12 (active) or NR 0x13 (shadow),
with offset from port 0x123B segment selection. The mapping can be applied
to 0-16K, 16K-32K, 32K-48K, or "auto" (segment follows cpu_a(15:14)).

L2 mapping takes priority over MMU in the 0-16K region and optionally in
16K-48K. It does NOT apply to the 48K-64K region.

## Test Categories

### Category 1: MMU Slot Assignment (NR 0x50-0x57)

Direct NextREG writes to configure each MMU slot and verify the correct
physical page is mapped.

### Category 2: MMU Reset State

Verify all 8 MMU registers contain their documented reset values.

### Category 3: Legacy 128K Paging (Port 0x7FFD)

Standard 128K memory model — bank select for slot 6/7, ROM select, shadow
screen, and lock bit.

### Category 4: Extended Paging (Port 0xDFFD)

Extra bank bits extending the 128K model to 256K/512K/1024K.

### Category 5: +3 Paging (Port 0x1FFD)

+3 ROM selection and special all-RAM modes.

### Category 6: +3 Special Paging Modes

All four special paging configurations with full MMU state verification.

### Category 7: Paging Lock

Port 0x7FFD bit 5 lock, Pentagon-1024 lock override, and interaction with
NR 0x08 bit 7 unlock.

### Category 8: NR 0x8E Unified Paging

Single-register paging that updates 7FFD/1FFD/DFFD simultaneously.

### Category 9: Mapping Modes (NR 0x8F)

Pentagon 512K and Pentagon 1024K bank composition.

### Category 10: Port 0xEFF7

RAM-at-0x0000 mode and Pentagon-1024 disable.

### Category 11: ROM Selection

ROM page selection per machine type, with and without altrom lock.

### Category 12: Alternate ROM (NR 0x8C)

Enable/disable, read/write control, lock bits, and reset persistence.

### Category 13: Config Mode (NR 0x03/0x04)

ROMRAM bank mapping when config mode is active.

### Category 14: Address Translation

Verify the `mmu_A21_A13` formula produces correct physical addresses for
representative page values.

### Category 15: Bank 5/7 Special Pages

Dual-port BRAM routing for pages 0x0A, 0x0B, 0x0E.

### Category 16: Memory Contention

Contention rules per timing mode and speed, verifiable via T-state counts.

### Category 17: Layer 2 Memory Mapping

L2 overlay read/write enable, segment selection, bank offset.

### Category 18: Memory Decode Priority

Verify that DivMMC > Layer 2 > MMU > Config > ROM priority is respected
in the 0-16K region.

## Detailed Test Case Catalog

### Category 1: MMU Slot Assignment

| ID     | Test                           | Setup                    | Expected                                       |
|--------|--------------------------------|--------------------------|------------------------------------------------|
| MMU-01 | Write NR 0x50 = 0x00           | NR 0x50 ← 0x00          | Read at 0x0000 accesses page 0 (RAM bank 0 lo) |
| MMU-02 | Write NR 0x51 = 0x01           | NR 0x51 ← 0x01          | Read at 0x2000 accesses page 1 (RAM bank 0 hi) |
| MMU-03 | Write NR 0x52 = 0x04           | NR 0x52 ← 0x04          | Read at 0x4000 accesses page 4 (RAM bank 2 lo) |
| MMU-04 | Write NR 0x53 = 0x05           | NR 0x53 ← 0x05          | Read at 0x6000 accesses page 5 (RAM bank 2 hi) |
| MMU-05 | Write NR 0x54 = 0x0A           | NR 0x54 ← 0x0A          | Read at 0x8000 accesses page 10 (bank 5 lo)    |
| MMU-06 | Write NR 0x55 = 0x0B           | NR 0x55 ← 0x0B          | Read at 0xA000 accesses page 11 (bank 5 hi)    |
| MMU-07 | Write NR 0x56 = 0x0E           | NR 0x56 ← 0x0E          | Read at 0xC000 accesses page 14 (bank 7 lo)    |
| MMU-08 | Write NR 0x57 = 0x0F           | NR 0x57 ← 0x0F          | Read at 0xE000 accesses page 15 (bank 7 hi)    |
| MMU-09 | Write NR 0x50 = 0xFF           | NR 0x50 ← 0xFF          | Slot 0 maps to ROM (mmu_A21_A13(8) = 1)        |
| MMU-10 | High page (NR 0x54 = 0x40)     | NR 0x54 ← 0x40          | Page 64 maps to SRAM address 0x060000           |
| MMU-11 | Max page (NR 0x54 = 0xDF)      | NR 0x54 ← 0xDF          | Page 223, highest valid RAM page                |
| MMU-12 | Page 0xE0 overflows to ROM     | NR 0x54 ← 0xE0          | mmu_A21_A13(8)=1, treated as ROM                |
| MMU-13 | Read-back NR 0x50-0x57         | Write values, read back  | Each register returns the written value         |
| MMU-14 | Write/read pattern all slots   | Write 0x10-0x17 to slots | Each slot reads back correctly                  |
| MMU-15 | Slot boundary (0x1FFF/0x2000)  | MMU0=0x10, MMU1=0x20     | 0x1FFF in page 0x10, 0x2000 in page 0x20       |

### Category 2: MMU Reset State

| ID     | Test                   | Expected                                              |
|--------|------------------------|-------------------------------------------------------|
| RST-01 | MMU0 after reset       | 0xFF (ROM)                                            |
| RST-02 | MMU1 after reset       | 0xFF (ROM)                                            |
| RST-03 | MMU2 after reset       | 0x0A (bank 5 lo — screen RAM)                         |
| RST-04 | MMU3 after reset       | 0x0B (bank 5 hi)                                      |
| RST-05 | MMU4 after reset       | 0x04 (bank 2 lo)                                      |
| RST-06 | MMU5 after reset       | 0x05 (bank 2 hi)                                      |
| RST-07 | MMU6 after reset       | 0x00 (bank 0 lo)                                      |
| RST-08 | MMU7 after reset       | 0x01 (bank 0 hi)                                      |

### Category 3: Legacy 128K Paging (Port 0x7FFD)

| ID      | Test                          | Setup                        | Expected                              |
|---------|-------------------------------|------------------------------|---------------------------------------|
| P7F-01  | Bank 0 select                 | 0x7FFD ← 0x00               | MMU6=0x00, MMU7=0x01                  |
| P7F-02  | Bank 1 select                 | 0x7FFD ← 0x01               | MMU6=0x02, MMU7=0x03                  |
| P7F-03  | Bank 2 select                 | 0x7FFD ← 0x02               | MMU6=0x04, MMU7=0x05                  |
| P7F-04  | Bank 3 select                 | 0x7FFD ← 0x03               | MMU6=0x06, MMU7=0x07                  |
| P7F-05  | Bank 4 select                 | 0x7FFD ← 0x04               | MMU6=0x08, MMU7=0x09                  |
| P7F-06  | Bank 5 select                 | 0x7FFD ← 0x05               | MMU6=0x0A, MMU7=0x0B                  |
| P7F-07  | Bank 6 select                 | 0x7FFD ← 0x06               | MMU6=0x0C, MMU7=0x0D                  |
| P7F-08  | Bank 7 select                 | 0x7FFD ← 0x07               | MMU6=0x0E, MMU7=0x0F                  |
| P7F-09  | ROM 0 select                  | 0x7FFD ← 0x00               | MMU0=0xFF, MMU1=0xFF, ROM 0 active    |
| P7F-10  | ROM 1 select (bit 4)          | 0x7FFD ← 0x10               | MMU0=0xFF, MMU1=0xFF, ROM 1 active    |
| ~~P7F-11~~ | ~~Shadow screen (bit 3)~~ | ~~0x7FFD ← 0x08~~ | **RETIRED 2026-09-24 (GH #201)** — covered live by **P7F-16** in this suite (`mmu_test.cpp`): `map_128k_bank(0x08)` → `Mmu::shadow_screen_en()` true, with the boot-clear and clear-on-0x00 legs as discriminators (`zxnext.vhd:3652, :3768`). The comment in the suite had pointed at `ula_test.cpp` S15.02 “and S15.04” instead — S15.02 asserts the ULA-side bank-7 fetch, a different claim, and S15.04 has not existed since it was itself re-homed here as P7F-17. Both halves of that pointer were wrong and are corrected in the source. |
| P7F-12  | Lock bit (bit 5)              | 0x7FFD ← 0x20               | port_7ffd_locked = 1                  |
| P7F-13  | Locked write rejected         | Lock, then write 0x7FFD ← 1 | MMU6/7 unchanged                      |
| P7F-14  | NR 0x08 bit 7 unlocks         | Lock, NR 0x08 ← 0x80        | port_7ffd_reg(5) cleared → unlocked   |
| P7F-15  | Full register preserved       | 0x7FFD ← 0xC7               | All bits stored correctly             |
| P7F-16  | Shadow disables Timex `screen_mode` | 0x7FFD ← 0x08 (bit 3 = 1), verify `screen_mode` | `screen_mode` forced to `"000"` when shadow asserted (VHDL `zxula.vhd:191`) — re-home from ULA S15.03 |
| P7F-17  | Bit 3 → `Ula::set_shadow_screen_en` routing | 0x7FFD ← 0x08, then 0x7FFD ← 0x00 | `Ula::shadow_screen_en()` flips 0→1→0 per write; `i_ula_shadow_en` wiring at `zxnext.vhd:4453` — re-home from ULA S15.04 |

P7F-16 and P7F-17 are re-home rows added 2026-04-24 per
`doc/design/TASK-MMU-SHADOW-SCREEN-PLAN.md`. They reopen `mmu_test`
(148/0/0 → 150/0/2) with reason `F-SHADOW-WIRING` until the
`Mmu::write_port_7ffd` handler forwards bit 3 to `Ula::set_shadow_screen_en`
(same one-line fix pattern as the NR 0x68 bit 3 → `set_ulap_en` fix landed
as `a1495ba`).

### Category 4: Extended Paging (Port 0xDFFD)

| ID      | Test                          | Setup                        | Expected                              |
|---------|-------------------------------|------------------------------|---------------------------------------|
| DFF-01  | Extra bit 0                   | DFFD ← 0x01, 7FFD ← 0x00   | port_7ffd_bank(3) = 1 → bank 8       |
| DFF-02  | Extra bit 1                   | DFFD ← 0x02, 7FFD ← 0x00   | port_7ffd_bank(4) = 1 → bank 16      |
| DFF-03  | Extra bit 2                   | DFFD ← 0x04, 7FFD ← 0x00   | port_7ffd_bank(5) = 1 → bank 32      |
| DFF-04  | Extra bit 3                   | DFFD ← 0x08, 7FFD ← 0x00   | port_7ffd_bank(6) = 1 → bank 64      |
| DFF-05  | Max bank (DFFD=0x0F,7FFD=7)   | DFFD ← 0x0F, 7FFD ← 0x07   | port_7ffd_bank = 127                  |
| DFF-06  | Locked by 7FFD bit 5          | Lock, DFFD ← 0x01           | DFFD register unchanged               |
| DFF-07  | Bit 4 (Profi DFFD override)   | DFFD ← 0x10                 | No effect (Profi disabled in VHDL)    |
| DFF-08  | Soft reset preserves DFFD     | DFFD ← 0x0F, reset(false)   | port_dffd_reg preserved, MMU6/7 reflect preserved bank (VHDL:3687) |
| DFF-09  | DFFD bit 6 round-trip via Mmu accessor | OUT 0xDFFD ← 0x40 / 0x4A / 0x0A / 0xCA; observe `Mmu::port_dffd_reg_6()` and `port_dffd_reg()` | Bit 6 latched into separate `port_dffd_reg_6_` flip-flop; vector storage independent; hard reset clears bit 6. VHDL `zxnext.vhd:877,3686-3689,3693-3694,4314`. pass (G148 closed on `task8-t1w2-mmu-v2`) |

### Category 5: +3 Paging (Port 0x1FFD)

| ID      | Test                          | Setup                        | Expected                              |
|---------|-------------------------------|------------------------------|---------------------------------------|
| P1F-01  | ROM bank 0 (+3 mode)          | 1FFD ← 0x00, 7FFD bit4=0    | port_1ffd_rom = "00", ROM 0           |
| P1F-02  | ROM bank 1 (+3 mode)          | 7FFD ← 0x10                  | port_1ffd_rom = "01", ROM 1           |
| P1F-03  | ROM bank 2 (+3 mode)          | 1FFD ← 0x04                  | port_1ffd_rom = "10", ROM 2           |
| P1F-04  | ROM bank 3 (+3 mode)          | 1FFD ← 0x04, 7FFD ← 0x10   | port_1ffd_rom = "11", ROM 3           |
| P1F-05  | Special mode enable            | 1FFD ← 0x01                  | port_1ffd_special = 1, all-RAM        |
| P1F-06  | Locked by 7FFD bit 5          | Lock, 1FFD ← 0x01           | 1FFD register unchanged               |
| ~~P1F-07~~ | ~~Motor bit independent~~ | ~~1FFD ← 0x08~~ | **RETIRED 2026-09-24 (GH #201)**, upgrading the 2026-04-21 WONT to a settled scope decision on the evidence in [GH #24](https://github.com/jorgegv/jnext/issues/24) (closed 2026-09-23). jnext models no disk motor because **no ZX Next board has a floppy controller to drive one**: on the Issue 2 reference target `gen_fdc_234` ties `o_BUS_P3_MTR_n <= '1'` permanently inactive (`zxnext.vhd:1681-1689`) and `zxnext_top_issue2.vhd:2468-2470` leaves the three FDC signals `=> open`, not connected to a pin. `port_1ffd_mtr_n` is latched — gated by NR 0x81 bit 3 at `zxnext.vhd:3751-3753` and written from port 0x1FFD bit 3 at `:3757` — but on this board it drives nothing: `gen_fdc_234` forces the output pin inactive at `:1685` without reading it. Its one other consumer is the Multiface register readback at `:4312`, which is MF-suite territory, not paging. |

### Category 6: +3 Special Paging Modes

| ID      | Config bits (2:1) | MMU0 | MMU1 | MMU2 | MMU3 | MMU4 | MMU5 | MMU6 | MMU7 |
|---------|-------------------|------|------|------|------|------|------|------|------|
| SPE-01  | 00 (1FFD=0x01)    | 0x00 | 0x01 | 0x02 | 0x03 | 0x04 | 0x05 | 0x06 | 0x07 |
| SPE-02  | 01 (1FFD=0x03)    | 0x08 | 0x09 | 0x0A | 0x0B | 0x0C | 0x0D | 0x0E | 0x0F |
| SPE-03  | 10 (1FFD=0x05)    | 0x08 | 0x09 | 0x0A | 0x0B | 0x0C | 0x0D | 0x06 | 0x07 |
| SPE-04  | 11 (1FFD=0x07)    | 0x08 | 0x09 | 0x0E | 0x0F | 0x0C | 0x0D | 0x06 | 0x07 |
| SPE-05  | Exit special mode  | 1FFD ← 0x00 after SPE-01     | MMU2-5 restored to defaults, MMU6/7 from 7FFD |

### Category 7: Paging Lock

| ID      | Test                              | Expected                                        |
|---------|-----------------------------------|-------------------------------------------------|
| LCK-01  | 7FFD bit 5 locks 7FFD writes      | Subsequent 7FFD writes ignored                  |
| LCK-02  | 7FFD bit 5 locks 1FFD writes      | Subsequent 1FFD writes ignored                  |
| LCK-03  | 7FFD bit 5 locks DFFD writes      | Subsequent DFFD writes ignored                  |
| LCK-04  | NR 0x08 bit 7 clears lock         | 7FFD(5) ← 0, writes accepted again             |
| LCK-05  | Pentagon-1024 overrides lock      | NR 0x8F ← 0x03, EFF7(2)=0 → locked=0          |
| LCK-06  | MMU writes bypass lock            | NR 0x50 write succeeds even when locked          |
| LCK-07  | NR 0x8E bypasses lock             | NR 0x8E write always takes effect                |

### Category 8: NR 0x8E Unified Paging

| ID      | Test                              | Write        | Expected                                      |
|---------|-----------------------------------|--------------|-----------------------------------------------|
| N8E-01  | Bank select (bit 3=1)             | 0x8E ← 0xB8 | 7FFD(2:0)=0x03(bits6:4), dffd(0)=1(bit7)     |
| N8E-02  | ROM select (bit 3=0, bit 2=0)    | 0x8E ← 0x01 | 7FFD(4)=1 (bit 0), ROM 1 selected             |
| N8E-03  | Special mode via 8E               | 0x8E ← 0x04 | port_1ffd_reg(0)=1, special mode enabled      |
| N8E-04  | Special + config bits             | 0x8E ← 0x07 | 1ffd_reg = (2:0) = special=1, bits=11         |
| N8E-05  | Read-back format                  | Various      | Matches documented read-back formula           |
| N8E-06  | Bank select clears DFFD(3)        | 0x8E ← 0x88 | dffd_reg(3)=0 when not Profi                  |

### Category 9: Mapping Modes (NR 0x8F)

| ID      | Test                              | Setup                      | Expected                                      |
|---------|-----------------------------------|----------------------------|-----------------------------------------------|
| N8F-01  | Standard mode (default)           | NR 0x8F ← 0x00            | Normal bank composition                        |
| N8F-02  | Pentagon 512K                     | NR 0x8F ← 0x02            | 7FFD bits 7:6 used for bank(4:3)              |
| N8F-03  | Pentagon 1024K                    | NR 0x8F ← 0x03, EFF7(2)=0 | Lock override active, bank(5) from 7FFD(5)    |
| N8F-04  | Pentagon 1024K disabled by EFF7   | NR 0x8F ← 0x03, EFF7(2)=1 | Lock override NOT active                       |
| N8F-05  | Pentagon bank(6) always 0         | NR 0x8F ← 0x02, DFFD=0x08 | port_7ffd_bank(6) = 0                          |

### Category 10: Port 0xEFF7

| ID      | Test                              | Setup                      | Expected                                      |
|---------|-----------------------------------|----------------------------|-----------------------------------------------|
| EF7-01  | Bit 3 = RAM at 0x0000             | EFF7 ← 0x08               | MMU0=0x00, MMU1=0x01 (on next paging change)  |
| EF7-02  | Bit 3 = 0 → ROM at 0x0000        | EFF7 ← 0x00               | MMU0=0xFF, MMU1=0xFF (on next paging change)  |
| EF7-03  | Bit 2 = 1 disables Pent-1024     | NR 0x8F=0x03, EFF7 ← 0x04 | pentagon_1024_en = 0, lock is NOT overridden   |
| EF7-04  | Reset state                       | After reset                | port_eff7_reg_2 = 0, port_eff7_reg_3 = 0     |
| EF7-05  | Soft reset preserves EFF7 + RAM-at-0 | EFF7 ← 0x0C, reset(false) | port_eff7_reg_{2,3} preserved, slots 0/1 stay RAM (VHDL:3777) |
| ~~EF7-06~~ | ~~NR 0x85 b2 (`port_eff7_io_en`) gates EFF7 writes~~ **RETIRED 2026-09-24 (GH #201)** — the re-home named below completed; the parent ID was never struck, so the generated matrix kept emitting it as `missing` beside its own three live children. Covered by **MMU-EF7-IO-EN-00/01/02** in `test/mmu/mmu_integration_test.cpp` (all pass): baseline clear, gate CLOSED drops an `OUT 0xEFF7,0x0C`, gate OPEN lets the same write set both flags — a discriminative pair on the exact AND-gate this row describes. Original row text: | NR 0x85 b2 ← 0; OUT 0xEFF7 ← 0x0C (Pent-1024 disable + RAM-at-0); follow with the usual paging-change trigger | `port_eff7_reg_{2,3}` stays 0; MMU0 stays at ROM. VHDL `zxnext.vhd:2604, 2441, 2392` ANDs port-decode with `internal_port_enable(26)` which sits in the nr_85 byte (= NR 0x85 bit 2). **G143 fix landed** in `emulator.cpp` 2026-04-28; **NR mapping corrected to NR 0x85 b2 on 2026-05-04** during Tier A SKIP-reduction. RE-HOMED to `test/mmu/mmu_integration_test.cpp` (MMU-EF7-IO-EN-00..02). |

### Category 11: ROM Selection

| ID      | Test                              | Machine     | Setup                  | Expected ROM         |
|---------|-----------------------------------|-------------|------------------------|----------------------|
| ROM-01  | 48K always ROM 0                  | 48K         | Default                | sram_rom = "00"      |
| ROM-02  | 128K ROM 0                        | 128K        | 7FFD bit 4 = 0        | sram_rom = "00"      |
| ROM-03  | 128K ROM 1                        | 128K        | 7FFD bit 4 = 1        | sram_rom = "01"      |
| ROM-04  | +3 ROM 0                          | +3          | 1FFD=0, 7FFD bit4=0   | sram_rom = "00"      |
| ROM-05  | +3 ROM 1                          | +3          | 7FFD bit 4 = 1        | sram_rom = "01"      |
| ROM-06  | +3 ROM 2                          | +3          | 1FFD bit 2 = 1        | sram_rom = "10"      |
| ROM-07  | +3 ROM 3                          | +3          | 1FFD=4, 7FFD=0x10     | sram_rom = "11"      |
| ROM-08  | ROM is read-only                  | Any         | Write to ROM space     | Write has no effect   |
| ROM-09  | ROM with altrom_rw = 1            | NR 8C=0xC0  | Write to ROM space     | Write succeeds        |
| ROM-10  | 48K hardwires `sram_rom3=1`       | 48K         | Cycle 7FFD/1FFD/lock states | `Mmu::sram_rom3()` always true regardless of port / altrom state per VHDL `zxnext.vhd:2985`. **Implemented** — accessor returns `true` for `MachineType::ZX48K` (G57 closed) |
| ROM-11  | NR 0x8C altrom-lock factor        | ZXN         | Lock_rom1 only vs lock_rom0 only | `sram_rom3()` follows `nr_8c_altrom_lock_rom1` per VHDL `:3000`; lock_rom0 alone returns false. **Implemented** — accessor branches on locks (G57 closed) |
| ROM-12  | port_1ffd(2) discrimination       | +3 vs ZXN   | (1FFD=4, 7FFD=0/0x10) on +3; (1FFD=0/4, 7FFD=0/0x10) on ZXN | +3: `sram_rom3 = 1FFD(2) AND 7FFD(4)` per VHDL `:2994`. ZXN: `sram_rom3 = 7FFD(4)` alone per VHDL `:3004` (1FFD bit 2 has no effect on the non-+3 branch). **Implemented** — accessor switches on `machine_type_` (G57 closed) |

### Category 11.x: Boot ROM Overlay (`bootrom_en`)

| ID         | Test                                          | Setup                                                                  | Expected                                                                                                |
|------------|-----------------------------------------------|------------------------------------------------------------------------|---------------------------------------------------------------------------------------------------------|
| BOOT-OVL-01 | 8 KB boot ROM overlays full 16 KB at 0x0000-0x3FFF | Load 8 KB blob, `bootrom_en=1`, read 0x0000..0x1FFF and 0x2000..0x3FFF | All four 8 KB quarters return blob bytes; upper 8 KB mirrors lower 8 KB per VHDL `bootrom_mod = cpu_a(12:0)` (`zxnext.vhd:3199-3204`); decode gate is `cpu_a(15:14)="00"` (`zxnext.vhd:1856`). **Implemented** — `Mmu::read` gates `addr < 0x4000` and indexes `addr & 0x1FFF` (G140 closed) |
| BOOT-OVL-02 | Boot ROM does not leak past 0x3FFF | Same fixture, read 0x4000 | Read falls through to MMU slot 2, NOT to boot ROM (gate is `cpu_a(15:14)="00"`, `zxnext.vhd:1856`). **Implemented** — gate now uses `addr < 0x4000` (G140 closed) |
| BOOT-OVL-03 | Wrong-sized boot ROM blob raises a diagnostic | Load a 4 KB (or 12 KB) blob via `set_boot_rom`; expected behaviour = warn + clamp to 8 KB | `Mmu::set_boot_rom` materialises an 8 KB internal buffer (zero-pad / truncate) and emits a warn-level diagnostic. VHDL hardwires `cpu_a(12:0)` (8 KB span) at `zxnext.vhd:3199-3204`. **Implemented** — `boot_rom_buf_` 8 KB always (G157 closed) |

### Category 12: Alternate ROM (NR 0x8C)

| ID      | Test                              | Setup             | Expected                                      |
|---------|-----------------------------------|--------------------|-----------------------------------------------|
| ALT-01  | Enable altrom                     | NR 0x8C ← 0x80   | Reads from alt ROM area in SRAM               |
| ALT-02  | Disable altrom                    | NR 0x8C ← 0x00   | Reads from standard ROM area                   |
| ALT-03  | Altrom read/write enable          | NR 0x8C ← 0xC0   | ROM space is writable                          |
| ALT-04  | Altrom read-only                  | NR 0x8C ← 0x80   | ROM space is read-only                         |
| ALT-05  | Lock ROM1                         | NR 0x8C ← 0xA0   | ROM selection forced to ROM1 regardless of 7FFD|
| ALT-06  | Lock ROM0                         | NR 0x8C ← 0x90   | ROM selection forced to ROM0                   |
| ALT-07  | Reset preserves bits 3:0          | Set 0x8C=0x85     | After reset, bits 7:4 = old bits 3:0 = 0x05   |
| ALT-08  | Altrom address 128K               | NR 0x8C ← 0x80   | sram_A21_A13 = "0000011" & alt_128_n & a(13)  |
| ALT-09  | Read-back                         | NR 0x8C ← 0xA5   | Reading NR 0x8C returns 0xA5                   |

**Reset-domain rows for the two lock bits (GH #191).** ALT-07 asserts the
nibble copy as a whole *byte* at the bare-`Mmu` tier. It does not assert the
decoded `nr_8c_altrom_lock_rom1` / `nr_8c_altrom_lock_rom0` flags, and GH #190
showed both of those were claimed only by traceability rows grafted onto other
tests. The two rows below are the real coverage. They are **hosted in
`test/nextreg/nextreg_integration_test.cpp` (group `Reset-Domain`)** because
they drive the reset through the real NR 0x02 path at the Emulator tier, which
is the only tier where hard and soft reset are distinguishable at all.

The VHDL says the lock bits are **reloaded, not cleared**: `zxnext.vhd:2254-2255`
copies `nr_8c_altrom(3 downto 0)` into `(7 downto 4)` on `reset='1'`, and
`:2264`/`:2265` decode bits 5/4 as `lock_rom1`/`lock_rom0`. `nextreg.txt:861-865`
documents the same ("AFTER SOFT RESET (copied into bits 7-4)"). The pair is
deliberately mirror-imaged so it discriminates bit 5 from bit 4.

| ID         | Test                                | Setup                         | Expected                                            |
|------------|-------------------------------------|-------------------------------|-----------------------------------------------------|
| RSTD-8C-01 | `lock_rom1` reloaded from bit 1      | NR 0x8C ← 0x02, then RESET_SOFT | lock_rom1=1, lock_rom0=0, NR 0x8C reads 0x22       |
| RSTD-8C-02 | `lock_rom0` reloaded from bit 0      | NR 0x8C ← 0x01, then RESET_SOFT | lock_rom0=1, lock_rom1=0, NR 0x8C reads 0x11       |

### Category 13: Config Mode (NR 0x03/0x04)

The VHDL branch chain at `zxnext.vhd:3030-3057` decides what a CPU access to a
ROM-mapped slot (0x0000-0x3FFF) does, in this priority order:

1. `mf_mem_en='1'` (Multiface) — :3030
2. `mmu_A21_A13(8)='0'` (an MMU-RAM page is mapped there) — :3037
3. `nr_03_config_mode='1'` → SRAM at `nr_04_romram_bank & cpu_a(13)`, `sram_pre_rdonly<='0'` (writeable) — :3044-3050
4. otherwise → `"000000" & sram_rom & cpu_a(13)`, `sram_pre_rdonly <= not (altrom_en and altrom_rw)` (normally read-only) — :3051-3057

| ID          | Test                              | Setup                       | Expected                                      |
|-------------|-----------------------------------|-----------------------------|-----------------------------------------------|
| MMU-CFG-01  | Config mode maps ROMRAM, writeably | config_mode=1, NR 0x04=n    | Writes to 0x0000-0x3FFF land in SRAM at `(n<<1) \| slot` and are NOT dropped — branch 3, `zxnext.vhd:3044-3045` (address) + `:3049` (`sram_pre_rdonly<='0'`) |
| MMU-CFG-02  | Config mode read path             | config_mode=1, NR 0x04=n    | Reads from 0x0000-0x3FFF return the SRAM bank contents, not the ROM image — same branch, `zxnext.vhd:3044-3045` |
| MMU-CFG-03  | MMU-RAM mapping wins over config mode | config_mode=1 **and** an MMU-RAM page mapped on slot 0 | Access lands in the mapped RAM page, not the NR 0x04 bank — branch 2 is tested first (`zxnext.vhd:3037`) |
| MMU-CFG-04  | Config mode off → normal ROM      | config_mode=0               | 0x0000-0x3FFF follows normal ROM selection and writes drop (`sram_pre_rdonly` set) — branch 4, `zxnext.vhd:3051-3057` |

> **GH #193 — this table was corrected against the VHDL, not against the tests.**
> Three of the four rows previously named behaviour the suite asserts under a
> different ID (old CFG-02 ↔ test MMU-CFG-04, old CFG-03 ↔ test MMU-CFG-01), and old
> CFG-03's "MMU-RAM wins" case was absent from the plan entirely. Each row above
> was re-derived from the branch chain and matches what `mmu_test.cpp` asserts.
>
> **The old CFG-04 ("after reset, `nr_03_config_mode = 1`") was WRONG and is
> deleted, not renumbered.** `nr_03_config_mode` is declared `:= '1'` at
> `zxnext.vhd:1102` — an FPGA **power-on** signal initialiser — and is assigned
> nowhere else except the NR 0x03 write handler at `:5148` / `:5150`. It does
> **not** appear in the `if reset = '1'` block of the NR state process
> (`zxnext.vhd:4930-5108`), which in fact *reads* it at `:5109`
> (`if nr_03_config_mode = '1' then bootrom_en <= '1'`). The latch therefore
> **survives reset**. That is a NextREG-tier behaviour, not an MMU one: it is
> owned by `NextReg` (see G62) and pinned by `nextreg_test.cpp` **CFG-07**
> ("reset() preserves config_mode"), plus **CFG-08** for the soft-reset case.
> `mmu_test` MMU-CFG-06 documents the mirror side of the same fact.

Rows MMU-CFG-05..MMU-CFG-07 and CFG-08..CFG-12 in `mmu_test.cpp` extend this category (bit-13 half-bank
select, reset behaviour, out-of-range banks, setter round-trip, and the
`rom_in_sram` branch-4 variants) and are tracked as normal rows in the
traceability matrix's main table for this suite (GH #196 Phase 1.3, 2026-08-01:
this previously said they lived in the "Extra coverage (not in plan)" table —
stale; they have been ordinary tracked rows there for some time).

**GH #196 Phase 1.3 (2026-08-01)** — the matrix's "Extra coverage (not in
plan)" table for this suite has been removed. It held 7 rows (RST-09, RST-10,
RW-01..RW-05) with no live `check()`/`skip()` call anywhere in `mmu_test.cpp`
today. `git log -S` on each ID shows they were implemented in commit
`1b4c54cd` and deleted by the `mmu_test.cpp` Phase-2 per-row rewrite
(`63e421fc`) — real assertions from an earlier revision, not rows that were
never implemented. The same short ID strings are independently reused today by
unrelated subsystems for unrelated behaviour (e.g. NextREG's own `RST-09`,
Compositor's own `RST-10`), which is a harmless pre-existing collision, not
folded coverage. Dropped rather than folded: no live test in this suite
asserts "MMUn is ROM after reset" or the four RW- slot-write behaviours today,
so recording them as covered would be fabricating coverage no test provides.

#### NR 0x04 `nr_04_romram_bank` reset domain (GH #194)

**The VHDL PRESERVES `nr_04_romram_bank` across reset.**
`grep -n nr_04_romram_bank zxnext.vhd` returns exactly four sites — `:1104`
(signal declaration with its power-on initialiser `(others => '0')`), `:3045`
(the use in the branch chain above), and `:5717` / `:5732` (the NR 0x04 write
handlers of `gen_romram_234` / `gen_romram_5`, each in a generate process whose
only clause is `if nr_04_we = '1'`). The signal is **absent from the NR state
process's `if reset = '1'` block at `:4930-5111`**, and `reset` there is
`reset_hard or reset_soft` (`zxnext_top_issue2.vhd:840`, `zxnext.vhd:1730`), so
neither reset arm touches it. A declaration initialiser applies at FPGA
configuration, not at every reset.

jnext previously cleared it in **both** `Mmu::reset()` and `NextReg::reset()`,
citing `:1104` — the same declaration-default-mistaken-for-a-reset-clause error
already fixed for `nr_03_config_mode` (G62) and `nr_03_machine_type` (G63).
`mmu_test` **MMU-CFG-06** asserted the clearing as correct and was corrected to
assert preservation.

A hardware HARD reset *does* reconfigure the FPGA
(`zxnext_top_issue2.vhd:1195` starts flashboot on `zxn_reset_hard`), so the
`:1104` default genuinely applies there. jnext reproduces that by
**reconstructing** the emulator in `emulator_cold_boot()`. The two paths must
therefore differ, and are proven apart:

| ID         | Test                                          | Setup                                             | Expected                                          |
|------------|-----------------------------------------------|---------------------------------------------------|---------------------------------------------------|
| MMU-CFG-06 | `Mmu::reset()` (hard arm) preserves the bank  | config_mode=1, NR 0x04=0x30, `reset()`            | slot-0 write still routes to SRAM page 96, not 0  |
| CFG-12     | `Mmu::reset(hard=false)` preserves it too     | config_mode=1, NR 0x04=0x30, `reset(false)`       | same — VHDL `reset` covers both arms              |
| RSTD-04-01 | RESET_SOFT preserves `nr_04_romram_bank`      | NR 0x04 ← 0x30, then NR 0x02 ← 0x01               | `nextreg().nr_04_romram_bank()` still 0x30        |
| RSTD-04-02 | RESET_HARD clears it via the host cold boot   | NR 0x04 ← 0x30, NR 0x02 ← 0x02, `emulator_cold_boot()` | request raised, bank still 0x30 mid-way, 0x00 after |
| RSTD-04-03 | NR 0x04 write reaches the **Mmu mirror**, bit 7 masked | NR 0x04 ← 0x30, then ← 0xB7            | `mmu().nr_04_romram_bank()` 0x30 then 0x37; latch agrees |
| RSTD-04-04 | RESET_SOFT preserves the **Mmu mirror** too   | NR 0x04 ← 0x30, then NR 0x02 ← 0x01               | `mmu().nr_04_romram_bank()` still 0x30, equal to the latch |
| RSTD-04-05 | the **boot-ROM-gated resync block** in `Emulator::init()` | boot ROM loaded, NR 0x04 ← 0x30, NR 0x03 ← 0x03 (clears the latch's config_mode), `Mmu` config_mode forced true, then NR 0x02 ← 0x01 | gate entered; `mmu().config_mode()` followed the latch to false; `mmu().nr_04_romram_bank()` undisturbed at 0x30 |
| CMG-01     | the gate condition's **`boot_rom_enabled()` clause** | Next start with NO boot ROM (what a `--load` run gets; the fixture reaches it via the no-SD-card arm) | gate NOT entered: latch reads its power-on true, `mmu().config_mode()` stays false, and a write into the still-ROM slot 0 is DROPPED |
| CMG-02     | the gate condition's **`cfg.type == ZXN_ISSUE2` clause**, for EVERY non-Next value | latch cleared while still Next, `Mmu` mirror left true, boot ROM loaded + enabled, then re-`init()` as each of `ZX48K` / `ZX128K` / `ZX_PLUS3` | gate NOT entered though the boot-ROM clause is satisfied: mirror keeps true for all three |
| CMG-03     | the gate's **POSITION** — it must run after the subsystem resets that establish its inputs | boot ROM loaded, `config_mode` true but `boot_rom_en_` left FALSE so only `Mmu::reset()` can arm it; latch cleared; `init()` as Next | gate entered (armed by the reset) and the mirror follows the latch down; a mirror left true means the block ran before its own input existed |

MMU-CFG-06 / CFG-12 are `mmu_test.cpp`; RSTD-04-01..04 are hosted in
`test/nextreg/nextreg_integration_test.cpp` (group `Reset-Domain`), the only
tier where hard and soft reset are distinguishable. CFG-12 exists because the
`hard` flag makes a one-armed model possible: the mutation
`if (!hard) nr_04_romram_bank_ = 0;` passed MMU-CFG-06 and RSTD-04-01/02, and
CFG-12 is what catches it.

**GH #195 — why -03/-04 exist.** The four rows above split by *which mirror*
they observe, because jnext holds the one VHDL signal twice: the `NextReg`
latch and an `Mmu` mirror (the SRAM address compose at `zxnext.vhd:3045` is on
the `Mmu` hot path). -01/-02 read the latch; MMU-CFG-05..MMU-CFG-07 and CFG-08..CFG-12
drive a **bare `Mmu` with no `Emulator`**. So no row observed the mirror *through* the emulator, and
a reviewer mutation of the resync in `Emulator::init()` escaped all 6560 unit
rows and both NextZXOS boot/reset functional rows. -03/-04 close that by
asserting `Emulator::mmu().nr_04_romram_bank()` — an accessor added for exactly
this (the earlier absence of which is what forced CFG-12 down to the bare tier).

**RSTD-04-05 exists because -03/-04 were not enough**, and the #195 review is
what proved it. Neither of those rows leaves `boot_rom_enabled()` true, so
`init()`'s `if (cfg.type == ZXN_ISSUE2 && mmu_.boot_rom_enabled())` block is
never entered by any unit fixture — the reviewer planted a *fresh*
`set_nr_04_romram_bank(0)` inside it and it escaped all 6562 unit rows and both
NextZXOS reset functional rows, the identical signature that got #195 filed.
-05 enters the block (a loaded boot ROM plus config_mode re-arms the overlay in
`Mmu::reset()`, `mmu.cpp:179`) and asserts `gate_taken` so it cannot go vacuous.

It also pins the resync that **survived**. `mmu_.set_config_mode(nextreg_...)`
is load-bearing precisely where its nr_04 sibling was not: those two mirrors
have DIFFERENT power-on defaults (`NextReg` true per `zxnext.vhd:1102`, `Mmu`
false per `mmu.h`), so they really can disagree. -05 drives them apart on
purpose before the reset — a row that left them already equal would pass
against a deleted resync. Deleting the line fails -05 (`mmu_cfg=1`); so does
hardcoding it. That mirror also had no getter until #195 added one, which is
why nothing had ever asserted it.

**CMG-01/02/03 (GH #197) pin the CONDITION and the POSITION, which RSTD-04-05
structurally cannot.** It took four review rounds and four escapes on this one
`if` — the boot-ROM clause, the machine-type clause, a machine-type comparison
excluding only the one value that was tested, and finally the block's position
relative to the resets that establish its inputs. Each escape passed the entire
suite; two also passed real NextZXOS boot screenshots at 0 px. The pattern worth
carrying forward: a gate needs a row per clause AND a row for its placement, and
"the suite is green" says nothing about a condition no fixture drives false.

**CMG-03 pins an emulator-internal ordering contract**, not a VHDL behaviour —
the VHDL has one signal and no `init()` to order. It is here because the ordering
is load-bearing for a real path. It hides unusually well: a SECOND, ungated push
in the live NR 0x03 write handler re-syncs the mirror on every NR 0x03 write, and
real firmware writes NR 0x03 **within frame 0** of a genuine SD-card boot
(measured directly with a first-call probe, `value=0xB0`), so every firmware path
masks the init-time value almost immediately.

The window that does depend on this block is a genuine **SD-card Next boot (no
`--load`)** whose overlay must be re-armed across a reset — NOT the `--load`
case. `Emulator::init()` calls `mmu_.set_boot_rom()` only when
`cfg.load_file.empty()` (emulator.cpp:6082), so a `--load` session keeps
`boot_rom_ == nullptr` for its whole run, the re-arm condition is unconditionally
false, and the block's position cannot matter there — `--load` is covered by
CMG-01's clause alone. An earlier revision of this paragraph said "`--load`",
borrowing CMG-01's phrase for a scenario it does not describe.

A row that enters the gate proves nothing about a machine that must not enter
it. The gate has TWO clauses — `cfg.type == ZXN_ISSUE2 && mmu_.boot_rom_enabled()`
— and dropping **either** escaped the whole suite: the boot-ROM clause found by
#195's reviewer, the machine-type clause by #197's, after CMG-01 had already
landed. One negative row per clause; a single row over a two-clause condition
was itself the second escape.

**A widened gate IS observably wrong**, and getting this right took a
correction. CMG-01's first revision claimed the opposite — that a NEX start maps
RAM into the low slots, so `mmu.h`'s `read_only_[slot]` guard defeats the
config_mode branch and the gap is harmless-but-worth-pinning. **That was false.**
A `--load` start leaves slots 0/1 exactly as `Mmu::reset()`'s
`map_rom_physical()` left them — ROM, `read_only_` TRUE — because
`NexLoader::write_to_page()` (`nex_loader.cpp:154-169`) and its sna/szx siblings
write every bank through a temporarily-remapped **slot 7** and never touch slots
0/1. So the guard is SATISFIED and an armed mirror really does reroute ROM-window
accesses into SRAM: measured, a write to `0x0000` is dropped under the shipped
gate and **succeeds** under a widened one. Both rows therefore assert that
consequence, not merely the flag.

**Why `palette-demo` renders pixel-identical anyway** — measured, after a first
*and second* wrong guess at this same question. The demo does NOT avoid the ROM
window: instrumenting `Mmu::read`/`write` over the real regression invocation
counts tens of thousands of reads and **zero writes** into `0x0000-0x3FFF`,
because the IM1 handler runs the ROM ISR every frame. The read COUNT is
window-dependent — 45 k / 45.3 k / 220 k across the reviewer's three independent
measurement windows, ~51 k in mine — so no single number is quoted as the fact;
the fact is that the count is large and the writes are zero. It renders identically
because on **every one of those reads** the config-mode-routed page
`(nr_04_romram_bank_ << 1) | slot` and the normal ROM page
`(current_sram_rom() << 1) | slot` are the **same physical page** — both
`nr_04_romram_bank_` and `current_sram_rom()` are still `0` — so a widened gate
reroutes the *path* but not the *content* — **0 mismatches in every window
measured, by two people independently**. With
zero writes, CMG-01's write-drop divergence never fires organically here.

That coincidence is fragile, and this is measured rather than predicted — the
independent reviewer executed it after this paragraph first shipped the claim as
an untested prediction. Running `palette_demo.nex` to frame 3 (past interrupts
coming live), issuing the literal 128K idiom `out (0x7FFD), 0x10` to page ROM1,
then five more frames: `current_sram_rom()` moves to 1 while `nr_04_romram_bank_`
stays 0, and **1520 of the next 1824 low reads (83%) mismatch**. So under a
widened gate the divergence reaches **reads**, not only writes, and easily.

**A green screenshot is evidence about one program, not about a mechanism.**
Two successive revisions of this rationale inferred a mechanism from that 0-px
number and both were false — first "the low slots are RAM" (they are ROM), then
"the demo never touches the window" (it reads it tens of thousands of times).
Only the third
attempt instrumented the thing it was claiming. Note the contrast with #195's
finding: there the deleted line was a pure identity with no state difference at
all; here the clause changes state AND that state is observable.

That investigation also found the mutated line was **dead**: the two mirrors
share a power-on default, both preserve across reset, and their only mutators
are paired, so the `init()` resync was an identity assignment. Measured, not
argued — a temporary divergence probe at the site reported zero divergences
across the whole unit suite and a full firmware boot + F4 soft reset. The line
is deleted; -03/-04 pin the invariant it pretended to enforce.

### Category 14: Address Translation

| ID      | Page  | Expected mmu_A21_A13    | Physical base address |
|---------|-------|-------------------------|-----------------------|
| ADR-01  | 0x00  | 0_00100000 (0x020)      | 0x040000              |
| ADR-02  | 0x01  | 0_00100001 (0x021)      | 0x042000              |
| ADR-03  | 0x0A  | 0_00101010 (0x02A)      | 0x054000              |
| ADR-04  | 0x0B  | 0_00101011 (0x02B)      | 0x056000              |
| ADR-05  | 0x0E  | 0_00101110 (0x02E)      | 0x05C000              |
| ADR-06  | 0x10  | 0_00110000 (0x030)      | 0x060000              |
| ADR-07  | 0x20  | 0_01000000 (0x040)      | 0x080000              |
| ADR-08  | 0xDF  | 0_11111111 (0x0FF)      | 0x1FE000              |
| ADR-09  | 0xE0  | 1_00000000 (0x100)      | Overflow → ROM path   |
| ADR-10  | 0xFF  | 1_00011111 (0x11F)      | Overflow → ROM path   |

Formula verification: for page P, `mmu_A21_A13 = ((1 + P[7:5]) << 5) | P[4:0]`.
Physical address = `mmu_A21_A13 << 13`.

### Category 15: Bank 5/7 Special Pages

| ID      | Test                              | Setup             | Expected                                      |
|---------|-----------------------------------|--------------------|-----------------------------------------------|
| BNK-01  | Page 0x0A → bank5 path           | MMU4 = 0x0A       | sram_bank5=1, sram_active=0 — write lands in the dedicated bank-5 VRAM buffer, no SRAM page touched (Task 25 rewrite; previously asserted the aliased SRAM-page-0x0A model) |
| BNK-02  | Page 0x0B → bank5 path           | MMU4 = 0x0B       | sram_bank5=1, sram_active=0 — write lands at VRAM offset 0x2000, no SRAM page touched (Task 25 rewrite) |
| BNK-03  | Page 0x0E → bank7 path           | MMU6 = 0x0E       | sram_bank7=1, sram_active=0                   |
| BNK-04  | Page 0x0F → normal SRAM          | MMU6 = 0x0F       | sram_bank7=0, sram_active=1                   |
| BNK-05  | Bank5 read/write functional       | Write to 0x0A page| Data readable back through bank5 BRAM         |
| BNK-06  | Bank7 read/write functional       | Write to 0x0E page| Data readable back through bank7 BRAM         |

### Category 16: Memory Contention

> **RE-HOMED 2026-08-01 (GH #196 phase 4.2).** Memory contention was spun out
> into its own subsystem in 2026-04 ([CONTENTION-TEST-PLAN-DESIGN.md](CONTENTION-TEST-PLAN-DESIGN.md),
> `contention_test`, 68/68 pass), and every row below is asserted there under a
> `CT-*` ID. The IDs are struck through so the generated traceability matrix
> stops publishing them as an MMU coverage gap; the table stays as the record
> of what this plan used to own.
>
> **The row-by-row mapping is the "Accurate overlap table" in the Contention
> plan — do not restate it here.** It is not a 1:1 list (CON-02 is folded into
> CT-M48-01 as an intentional duplicate-facet trim, and CON-11 splits across
> CT-GATE-03/04/05), and a second copy is exactly the two-sources-of-truth
> failure GH #196 exists to remove. CON-12a/12b map onto CT-PENT-01 and
> CT-GATE-06, both themselves RETIRED 2026-05-04 when the standalone Pentagon
> machine type was dropped.

| ID      | Test                              | Timing | Speed   | Page  | Expected         |
|---------|-----------------------------------|--------|---------|-------|------------------|
| ~~CON-01~~  | 48K: bank 5 contended             | 48K    | 3.5 MHz | 0x0A  | Contended        |
| ~~CON-02~~  | 48K: bank 5 hi contended          | 48K    | 3.5 MHz | 0x0B  | Contended        |
| ~~CON-03~~  | 48K: bank 0 not contended         | 48K    | 3.5 MHz | 0x00  | Not contended    |
| ~~CON-04~~  | 48K: bank 7 not contended         | 48K    | 3.5 MHz | 0x0E  | Not contended    |
| ~~CON-05~~  | 128K: odd banks contended         | 128K   | 3.5 MHz | 0x03  | Contended        |
| ~~CON-06~~  | 128K: even banks not contended    | 128K   | 3.5 MHz | 0x04  | Not contended    |
| ~~CON-07~~  | +3: banks >= 4 contended          | +3     | 3.5 MHz | 0x08  | Contended        |
| ~~CON-08~~  | +3: banks < 4 not contended       | +3     | 3.5 MHz | 0x06  | Not contended    |
| ~~CON-09~~  | High page never contended         | 48K    | 3.5 MHz | 0x10  | Not contended    |
| ~~CON-10~~  | NR 0x08 bit 6 disables contention | 48K    | 3.5 MHz | 0x0A  | Not contended    |
| ~~CON-11~~  | Speed > 3.5 MHz no contention     | 48K    | 7 MHz   | 0x0A  | Not contended    |
| ~~CON-12a~~ | ~~Pentagon timing: machine type falls through switch~~ | — | — | — | **RETIRED 2026-05-04** — the standalone Pentagon machine type was dropped (Wave 0.3 follow-up); `ContentionModel` no longer exposes a `pentagon_timing`/`set_pentagon_timing()` setter, so this row has no machine to run against (matches `contention_test.cpp`'s own CT-PENT-01/04/05 RETIRED comment). CT-GATE-01/07/08 (enable-gate sanity) and CT-M48-\*/CT-M128-\*/CT-MP3-\* (per-machine decode) still cover the surviving path for 48K/128K/+3/Next. No `check()` row exists. |
| ~~CON-12b~~ | ~~Pentagon timing: gate zeros 48K bank 5 contention~~  | — | — | — | **RETIRED 2026-05-04** — same removal (Wave 0.3); matches `contention_test.cpp`'s own CT-GATE-06 RETIRED comment (no `pentagon_timing` setter left to zero). CT-GATE-01/02/07/08 still cover the surviving enable-gate terms (contention_disable, cpu_speed) for the modeled machines. No `check()` row exists. |

### Category 17: Layer 2 Memory Mapping

| ID      | Test                              | Setup                           | Expected                              |
|---------|-----------------------------------|---------------------------------|---------------------------------------|
| L2M-01  | L2 write-over routes writes to L2 bank, not to unrelated MMU page | MMU0→page 0x20, L2 bank 8, write 0x0000=0xAB, read via MMU | MMU page 0x20 unchanged (L2 write landed in physical page 0x10) |
| L2M-01b | L2 bank 8 physically aliases MMU page 0x10 (hw collision) | MMU0→page 0x10, L2 bank 8, write 0x0000=0xAB, read via MMU | MMU page 0x10 reads 0xAB — same SRAM per VHDL zxnext.vhd:2964,2969,2971 |
| L2M-02a | L2 read-enable redirects 0x0000-0x3FFF reads to L2 bank | MMU0→page 0x20 (0x55), L2 bank 8 page 0x10=0xA7, set_l2_port(0x04,8), read(0x0000) | 0xA7 — L2 bank wins per VHDL zxnext.vhd:2969,3077,3100 |
| L2M-02b | L2 read-enable OFF → MMU slot wins (discriminative) | Same setup as 02a but set_l2_port(0x00,8) | 0x55 — MMU slot per VHDL zxnext.vhd:3077 (sram_pre_layer2_rd_en required) |
| L2M-03  | L2 auto segment follows A(15:14) | port_123b seg=11                | Segment = cpu_a(15:14)                |
| L2M-04  | L2 does NOT map 48K-64K          | port_123b seg=11, access 0xC000 | MMU used, not L2                       |
| L2M-05  | L2 bank from NR 0x12             | NR 0x12 = bank, shadow=0       | L2 base bank matches NR 0x12          |
| L2M-06  | L2 shadow bank from NR 0x13      | NR 0x13 = bank, shadow=1       | L2 base bank matches NR 0x13          |

### Category 18: Memory Decode Priority

| ID      | Test                              | Setup                           | Expected                              |
|---------|-----------------------------------|---------------------------------|---------------------------------------|
| PRI-01  | DivMMC ROM overrides MMU          | DivMMC active + MMU configured  | DivMMC ROM at sram 0x010000           |
| PRI-02  | DivMMC RAM overrides MMU          | DivMMC RAM active               | DivMMC RAM bank selected              |
| PRI-03  | L2 overrides MMU in 0-16K        | L2 + MMU both configured        | L2 address used                        |
| PRI-04  | L2 does not override DivMMC      | DivMMC + L2 both active         | DivMMC wins (higher priority)          |
| PRI-05  | MMU page in upper 48K            | Only MMU configured             | MMU address used (no overrides)        |
| PRI-06  | Altrom overrides normal ROM       | altrom_en=1, ROM space          | Alt ROM address used                   |
| PRI-07  | Config mode overrides ROM         | config_mode=1, ROM space        | ROMRAM bank address used               |

### Category 19: Soundrive Mode 2 vs Paging-Port Write Conflict (G146)

VHDL `zxnext.vhd:2708` raises `port_fd_conflict_wr` when the OUT's **low
byte** is 0xF1 or 0xF9 (`port_f1_lsb`/`port_f9_lsb` decode the full 8-bit
`cpu_a(7:0)`, `zxnext.vhd:2508-2576`; high byte don't-care) AND the
Soundrive-SD2 decode is enabled (`port_dac_sd2_ABCD_f1f3f9fb_io_en` =
`internal_port_enable(18)` = **NR 0x84 bit 2**, `zxnext.vhd:2429-2430`).
`zxnext.vhd:2718-2720, 2725` then suppress `port_7ffd_wr` / `port_dffd_wr`
/ `port_1ffd_wr` / `port_3ffd_wr` entirely; the byte still reaches the
Soundrive DAC channel (`zxnext.vhd:2775-2778`). 0xF3/0xFB (channels B/D)
have A1:A0="11" and can never alias the FD family — the VHDL omits them.

> **Correction (Task 57, 2026-07-14):** the original wording of these rows
> ("0xF1FD/0xF3FD/0xF9FD/0xFBFD writes", "NR 0x84 b1") was wrong on both
> counts — those addresses have low byte 0xFD and never conflict, and the
> gate is bit 2, not bit 1. Colliding addresses are e.g. 0x7FF1 / 0xDFF9 /
> 0x1FF1 (low byte F1/F9 + paging high bits).

**Re-homed (Task 57, 2026-07-14):** the conflict lives in the
port-dispatch layer (Emulator handler wiring); the bare-Mmu fixture of
`mmu_test` cannot reach it. Both rows are implemented in
`test/audio/audio_port_dispatch_test.cpp` (group SD2); `mmu_test` Cat 19
carries COVERED-AT comments.

| ID     | Test                                  | Setup                                                                  | Expected                                                                                          |
|--------|---------------------------------------|------------------------------------------------------------------------|---------------------------------------------------------------------------------------------------|
| SD2-01 | SD2-on suppresses colliding paging writes | NR 0x84 b2=1; baseline 7FFD=0x02 / DFFD=0x03 / 1FFD=0x04 via low-byte-0xFD OUTs; OUT 0x7FF1←0x05, 0xDFF9←0x06, 0x1FF1←0x07 | 7FFD/DFFD/1FFD retain 0x02/0x03/0x04 (`zxnext.vhd:2708, 2718-2720`); bytes land on Soundrive ch A/C (`zxnext.vhd:2775-2778`). PASS — audio_port_dispatch_test SD2-01 |
| SD2-02 | SD2-off lets the same writes through  | NR 0x84 b2=0 (0xFB); same three OUTs                                    | 7FFD=0x05, DFFD=0x06, 1FFD=0x04 (conflict term 0); DAC untouched. PASS — audio_port_dispatch_test SD2-02 |

### Category 20: NEX Loader (parked here as `BOOT-NEX-*`)

> Note: NEX-loader rows are parked in this plan as `BOOT-NEX-*`. A
> future `BOOT-NEX-TEST-PLAN-DESIGN.md` may split them out into a
> dedicated `nex_loader_test.cpp`. Until then they live here because
> the loader writes through `Mmu`.

| ID         | Test                                                          | Setup                                                                                                  | Expected                                                                                              |
|------------|---------------------------------------------------------------|--------------------------------------------------------------------------------------------------------|-------------------------------------------------------------------------------------------------------|
| BOOT-NEX-01 | Loader rejects NEX whose `ram_required` exceeds installed RAM | Load a synthetic NEX V1.1 with `ram_required=2` (2 MB) on a 1 MB-installed `Ram`                       | Loader returns an error/warning; bank loads do NOT proceed. **Implemented** — `NexLoader::apply` aborts via `ram_required_fits` predicate (G155 closed) |
| BOOT-NEX-02 | Loader accepts NEX when `ram_required` ≤ installed RAM        | Same NEX with `ram_required=0` (768 KB) on default 2048 KB Ram                                         | Loader proceeds, banks land at expected offsets. **Implemented** — discriminative test on `ram_required_fits`/`ram_required_kb` (G155 closed) |
| BOOT-NEX-03 | Per-bank loading bar rendered    | `NexLoader::render_progress_mark(mmu, d, colour)` called at 3 distinct bank-slot indices (d=0,1,5), colour=0x07 (white) | Each call writes a real 4-byte mark into physical bank 11 (MMU page 23) at a `d`-derived, strictly-increasing byte offset — "advances along VRAM" per nexload.asm:616-621 `progress`. **Implemented** — `NexLoader::render_progress_mark` (G156 closed 2026-07-13; residual limitation noted there: not visible on a bare `--load`, only proven via a Layer-2-forced scratch harness) |
| BOOT-NEX-04 | Inter-bank `loading_delay` honoured | `NexLoader::inter_bank_delay_frames(screen_present, loading_delay=10)` | `screen_present=true` -> 109 x 10 = 1090 frames (nexload.asm:541,612-614 gate: the 109-iteration post-early loop, per-slot regardless of bank presence); `screen_present=false` -> 0. **Implemented** — pure function, unit-tested + mutation-tested (G156 closed 2026-07-13) |
| BOOT-NEX-05 | `start_delay` before code-entry  | `NexLoader::boot_hold_frames(start_delay=50, screen_present, loading_delay=10)` | Adds the unconditional `start_delay` (nexload.asm:575-577) on top of any inter-bank total, even with no screen data: `boot_hold_frames(50,true,10)==1140`, `boot_hold_frames(50,false,10)==50`. Actual CPU-hold enforcement (no instruction fetched while `Emulator::boot_hold_frames_remaining_ > 0`) is exercised separately by `mmu_integration_test.cpp` G156-HOLD-01..09 (PC/R frozen across held frames, positive-control resume, save/load round-trip mid-hold). **Implemented** (G156 closed 2026-07-13) |
| BOOT-NEX-06 | Loading-bar colour honoured      | Two `render_progress_mark` calls at distinct bank-slot indices with colour=0x02 (red) and colour=0x07 (white) | Each mark's 4 bytes match its own requested colour, not a hardcoded default. **Implemented** (G156 closed 2026-07-13) |
| ~~BOOT-NEX-07~~ | ~~G16 bank-5 pre-zero helper~~ | — | **RETIRED 2026-11-07** — the helper it tested (`zero_bank5_screen_pages`, a full 16 KB bank-5 zero) was removed: neither `nexload.asm` (:319-320 clears the attributes only) nor `nexload2.asm` (:1114-1126, pixels plus attributes) writes the rest of bank 5, and the zero wiped the NextZXOS system variables on a warm start. Replaced by the NEXB5-* rows in `nex_loader_test` and NEXB5-V13-* rows in `nex_v13_test`, which drive `NexLoader::apply()`. No `check()` row exists. |

### Category 21: SD Card Hot-Plug / Unmount (parked here as `BOOT-SD-*`)

> Note (GH #93, 2026-10-01): the real Next has NO card-detect line — the
> SD port is five pins, `sd_cs0_n_o`, `sd_cs1_n_o`, `sd_sclk_o`,
> `sd_mosi_o`, `sd_miso_i` (`zxnext_top_issue2.vhd:60-64`, same in issue
> 4/5), and NR 0x0A bit 5 swaps chip-select between two *sockets*, not
> media. The firmware cannot notice a swap, which is why NextZXOS has
> REMOUNT ("Remove/insert SD and press Y"). These rows are device-tier
> (`test/sdcard/sdcard_test.cpp`) and both pass; the oracle is the SD SPI
> protocol, not hardware. The live swap itself (File > Insert SD Card
> Image… / Eject SD Card, `--delayed-sdcard-insert-frames`) is covered by
> `emulator_boot_test` EB-53..EB-64, `warm_start_test` WSR-SWAP-01/02 and
> the `sdcard-swap-func` regression row (REMOUNT end to end).

| ID        | Test                                  | Setup                                                                | Expected                                                                                    |
|-----------|---------------------------------------|----------------------------------------------------------------------|---------------------------------------------------------------------------------------------|
| BOOT-SD-01 | mount → re-mount of a DISTINCT image → back | `sd.mount(img1)`; CMD17 sector 0; `sd.mount(img2)`; CMD17; `sd.mount(img1)`; CMD17 | Each read returns the sector 0 of the image mounted at that moment. **Implemented** (SD SPI spec) |
| BOOT-SD-02 | unmount mid-transfer is safe          | `sd.mount(img)`; open a CMD18 stream; `sd.unmount()` mid-stream; re-mount; CMD17 | The state machine is cleaned up: the re-mounted card answers CMD17 with the right data. **Implemented** (SD SPI spec) |

### Category 22: Tape SAVE Pipeline (parked here as `BOOT-TAPESAVE-*`)

> Note (updated Task 57 — G33 **Phase 1 CLOSED**): `TapSaver`
> (`src/core/tap_saver.{h,cpp}`) now exists — trap-based SAVE→TAP at the
> 48K ROM SA-BYTES routine (`0x04C2`, entry bytes verified against the
> extracted 48.rom; register convention A=flag, IX=start, DE=length per
> "The Complete Spectrum ROM Disassembly"), armed via `--tape-save FILE`.
> The rows below exercise the TAP block builder / file-append / loader
> round-trip directly (byte-array fixtures, same technique as `BOOT-Z80-*`;
> mmu_test does not link jnext_core — `TapSaver` block/file APIs and
> `TapLoader::parse_blocks` are header-inline for exactly this reason,
> z80_loader.h precedent). Expected bytes are hand-computed from the TAP
> spec, never from TapSaver's own output. The full-Emulator tier — the
> trap handler and the run_frame() arming gate, including the ROM-identity
> signature check added after the review found the plain PC gate corrupting
> a NextZXOS boot — is covered by `mmu_integration_test`
> MMU-G33-TRAP-01..03 plus the `tape-save-boot-func` regression row.
> The original Phase 2/3 row ideas
> (analogue MIC→TZX capture, WAV writer) remain open under G33 and get
> their own rows when those savers exist.

| ID            | Test                                                       | Setup                                                                                                         | Expected                                                                                                          |
|---------------|------------------------------------------------------------|---------------------------------------------------------------------------------------------------------------|-------------------------------------------------------------------------------------------------------------------|
| BOOT-TAPESAVE-01 | TAP header block byte layout                            | `TapSaver::build_block(0x00, 17-byte Program header payload)`                                                  | Exact 21-byte image: `13 00` LE length (17+2), flag `00`, payload verbatim, XOR checksum `0x72` (hand-computed) |
| BOOT-TAPESAVE-02 | TAP data block + multi-block file append ordering       | `build_block(0xFF, 5-byte payload)`; then `set_output(tmp)` + `append_block` header then data                  | Exact 9-byte data image (checksum `0xDC` hand-computed); file bytes == header-block ‖ data-block, in append order |
| BOOT-TAPESAVE-03 | Saver→loader round-trip                                 | Concatenated `build_block` outputs parsed by `TapLoader::parse_blocks` (the exact loop `TapLoader::load` runs) | 2 blocks; flags 0x00/0xFF; payload identity with inputs; `verify_checksum()` true; zero parse warnings |

### Category 23: `.z80` Snapshot Loader (parked here as `BOOT-Z80-*`)

> Note (updated Task 13b — CLOSED): `.z80` (v1/v2/v3) is the canonical
> FUSE/SPIN snapshot format alongside `.sna`/`.szx`. `Z80Loader`
> (`src/core/z80_loader.{h,cpp}`) now exists and is wired into CLI, Qt
> file dialogs, and `Emulator::load_z80()`. Rows below run against
> `Z80Loader::load_from_buffer()` / `apply_ram_to_mmu()` directly (not
> `--load`, since `mmu_test` does not link `Emulator`/`jnext_core` —
> same technique `NexLoader`'s inline static helpers use). Parked here
> because the loader writes through `Mmu`.

| ID         | Test                                                  | Setup                                                                                                         | Expected                                                                                                                              |
|------------|-------------------------------------------------------|---------------------------------------------------------------------------------------------------------------|---------------------------------------------------------------------------------------------------------------------------------------|
| BOOT-Z80-01 | v1 (uncompressed) .z80 round-trip                     | in-test byte-array v1 header (48K, PC!=0 sentinel) + 49152-byte raw RAM body                                  | `Mmu` reads at 0x4000-0xFFFF match the raw-RAM image; PC/AF/BC etc. match header bytes.        |
| BOOT-Z80-02 | v2 (RLE-compressed) .z80 round-trip                   | in-test byte-array v2 header; 3 pages RLE-encoded with `ED ED nn xx` runs + literal tail                      | Decompressor reproduces matching RAM image across all three 48K page->bank mappings.           |
| BOOT-Z80-03 | v3 (extended-header, 128K) .z80                       | in-test byte-array v3 header, 54-byte extension, 8 × 16 KB uncompressed pages (3..10)                         | `Ram` banks 0-7 populated; `port_7ffd_` from header byte 0x23.                                  |
| BOOT-Z80-04 | Unsupported / corrupt .z80 file rejected              | in-test byte-array truncated v1-compressed body (no end marker)                                               | Loader returns error; `Mmu` stays untouched (canary byte survives).                             |
| BOOT-Z80-05 | Structurally-valid .z80 whose pages are all foreign page numbers is rejected | in-test byte-array v3/128K header, single page with page_num=255 (outside 3..10) | `load_from_buffer()` succeeds (parsing is structurally fine) but `apply_ram_to_mmu()` returns false — zero pages applied is a load failure, not a silent no-op success. Independent-review finding (post-Task-13b): without this guard the loader reported success with zero RAM written. Canary byte in `Mmu` survives untouched. |
| BOOT-Z80-06 | Hardware mode 3 is 128K in v2, 48K in v3              | in-test byte-array v2 and v3 headers with hardware_mode=3; pages 5 and 8 uncompressed                          | v2 reads as 128K and its page 5 (bank 2) lands at 0x8000; v3 reads as 48K (the .z80 version table: v2 3 = 128k, v3 3 = 48k + M.G.T.). |

### Category 24: Snapshot Save Pipeline (parked here as `BOOT-SNAPSAVE-*`)

> Note (Task 13b): `sna_saver.*`, `szx_saver.*`, and `nex_saver.*` all
> exist and are wired to File > Save Snapshot... (GUI) and
> `--delayed-snapshot` (headless CLI). Parked here because the save
> path must read `Mmu`/`Cpu`/peripheral state and serialise — the same
> bus the loaders use.

| ID            | Test                                                | Setup                                                                                                | Expected                                                                                                                           |
|---------------|-----------------------------------------------------|------------------------------------------------------------------------------------------------------|------------------------------------------------------------------------------------------------------------------------------------|
| BOOT-SNAPSAVE-02 | `.szx` save round-trip via GUI/CLI               | Same; save as `.szx`                                                                                 | pass (Task 13b, REDESIGNED 2026-07-13) — `.szx` is scoped to a classic Spectrum's 8-bank memory model: 48K (`chMachineId=1`, banks {5,2,0} only — `chPageNo` per libspectrum `szx.c:3330-3334`, NOT jnext's own bank numbering "first N"), 128K/+2A/+3 (`chMachineId=2/4/5`, all 8 banks). Full CPU register set, classic paging (7FFD/1FFD), and border round-trip byte-for-byte for every supported machine (`mmu_test.cpp` BOOT-SNAPSAVE-02/02B/02C/02D structural + `mmu_integration_test.cpp` SNAPSAVE-SZX-RT (+3)/SNAPSAVE-SZX-RT-48K (48K)/SNAPSAVE-SZX-RT-REFUSED full pipeline). **GH #484: the AY registers round-trip too** — a 128K/+2A/+3/Pentagon save carries the `AY\0\0` chunk (chFlags 0, chCurrentRegister, 16 registers of the chip ports 0xFFFD/0xBFFD reach; libspectrum `szx.c` `write_ay_chunk()`, gated at `szx.c:2776-2779`), a 48K none: `mmu_integration_test.cpp` SNAPSAVE-SZX-AY-CHUNK-128K/-CHUNK-P3/-CHUNK-PENT/-NONE-48K/-RT-REGS/-RT-SEL/-TURBOSOUND. Next (and any other unsupported machine) is **refused outright** — `SzxSaver::save()` returns no data and a clear error, never a truncated or misrepresenting file — since jnext's default `--machine` is Next, this is the common path, not an edge case. **Independently verified against real `fuse`/`libspectrum` 1.5.0** (not just jnext's own `SzxLoader`): saved 48K/128K/+3 snapshots all load via `libspectrum_snap_read()` with correct `chMachineId`→`libspectrum_machine` mapping and full RAM content; 128K/+3 additionally verified pixel-identical through a save→reload→screenshot round trip via jnext's own renderer. First cut of this redesign (2026-07-13 overnight) instead raised the RAM ceiling to 64 banks/1024 KB for ALL machines — rejected by the user as the wrong shape: `.szx` is a classic-interchange format, not a place to widen for Next RAM. NextREG/video-layer/other peripheral state (everything but the AY registers above) does NOT round-trip — no standard zx-state block exists for it (see `SzxSaver` class doc-comment). |
| BOOT-SNAPSAVE-03 | `.nex` save round-trip via GUI/CLI               | Same; save as `.nex` v1.2                                                                            | pass (Task 13b) — PC/SP/border/entry_bank/RAM banks (up to the 112-bank ceiling) round-trip (`mmu_test.cpp` BOOT-SNAPSAVE-03/03B/03C structural + `mmu_integration_test.cpp` SNAPSAVE-NEX-RT full pipeline). Does NOT "re-run from the same state" for an arbitrary mid-execution snapshot: the NEX header has no field for AF/BC/DE/HL/IX/IY/alt-set/I/R/IFF/IM, and `Emulator::load_nex()` resets before applying, so only PC/SP survive (see `NexSaver` class doc-comment; demonstrated live via a headless save→reload screenshot: a mid-BASIC-execution `.nex` snapshot reloads to a black screen because the resumed registers don't match the saved RAM/PC context). |

### Category 25: Tape DeciLoad / Real-time Loading (parked here as `BOOT-DECI-*`)

> Note: G36 covered TZX block 0x15 (Direct-Recording, used by DeciLoad
> and similar custom-loader schemes); G37 covered WAV-as-tape
> real-time loading. **Both CLOSED by Task 57 (2026-07-14)** — see
> `doc/issues/deciload-tzx/DECILOAD-TZX-LOADING.md` §RESOLVED for the
> three root causes (frame-relative tape clock; ZOT pause swallowing
> the block-terminating edge; WAV edge quantisation to the sample
> grid). Rows REDESIGNED at un-skip time to pin the decoder-level
> contracts the fixes established (the original 01/03 end-to-end
> "loader completes" shape lives in the `xevious-deciload` screenshot
> regression row, which loads the full game through 0x11+0x15 blocks
> in `--tape-realtime` mode; original 02 "malformed block tolerated"
> was superseded — ZOT's parser already stops cleanly on a truncated
> body, and the discriminative surface of the ACTUAL bugs is the pause
> edge semantics now pinned by the new 02).

| ID         | Test                                                            | Setup                                                                                          | Expected                                                                                                              |
|------------|-----------------------------------------------------------------|------------------------------------------------------------------------------------------------|-----------------------------------------------------------------------------------------------------------------------|
| BOOT-DECI-01 | TZX 0x15 Direct-Recording level-vs-time contract              | Synthetic in-memory TZX: one 0x15 block, 77 T/sample, 13 samples, used_bits=5                  | pass (Task 57) — EAR(t) = sample[(t-t0)/77] MSB-first for every 7 T probe across the block; honours used_bits; level 0 + stopped after the final sample (TZX spec v1.20 block 0x15) |
| BOOT-DECI-02 | TZX pause preserves the block-terminating edge                | Synthetic 0x14 block ending low + 100 ms pause; 0x15 blocks ending high/low + 20 ms pause      | pass (Task 57) — pause holds the final level 3500 T (1 ms) then drops low (empirically-derived heuristic — the measured 48K-ROM LD-BYTES terminating-edge requirement; NOT libspectrum behaviour, which treats the pause start as an ordinary toggle edge); 0x15 final sample level survives un-inverted; no phantom high after a low final sample |
| BOOT-DECI-03 | WAV real-time EAR threshold playback                          | Synthetic 8-bit mono 44.1 kHz WAV (high/low/high runs), `WavLoader::get_ear_bit()`             | pass (Task 57) — T-states map to sample frames against the 3.5 MHz clock; level = amplitude vs 128 centre; 0 before playback start and past end of data |
| BOOT-DECI-04 | WAV sub-sample interpolation of edge timing                   | Synthetic WAV with a 96→160 crossing (threshold crossed halfway between frames)                | pass (Task 57) — EAR transitions at the linearly-interpolated crossing, not the 79.4 T grid: probe at frame 10.75 reads 1 where stepwise thresholding reads 0 (the DeciLoad short/long margin discriminator) |

### Category 26: `.dsk` / +3 FDC Loading (parked here as `BOOT-FDC-*`)

> **All three rows RETIRED 2026-09-24 (GH #201).** They are not a
> coverage gap and there is no future implementer to hand them to:
> [GH #24](https://github.com/jorgegv/jnext/issues/24) was closed
> NOT PLANNED on 2026-09-23 with the finding that **there is no FDC to
> emulate on any ZX Next board issue**, and that `.DSK` already works
> without one.
>
> Re-verified against the VHDL for this retirement:
> - 76 VHDL files, no disk-controller entity. On the Issue 2 reference
>   target `gen_fdc_234` (`zxnext.vhd:1681-1689`) ties `o_BUS_P3_MTR_n`,
>   `o_BUS_P3_DRD_n` and `o_BUS_P3_DWR_n` permanently inactive, and
>   `zxnext_top_issue2.vhd:2468-2470` leaves all three `=> open` — not
>   wired to a pin.
> - Only `gen_fdc_5` (board issue >= 3) forwards them, and then to a
>   *physically attached external* controller, not an on-board one.
> - Ports 0x2FFD/0x3FFD are an optional I/O **trap**, not a controller:
>   gated on NR 0xD8 bit 0 (`zxnext.vhd:2601-2602`), with no read-data
>   path at all, raising a Multiface-class NMI and recording the cause
>   in NR 0xD9/0xDA (`:3835-3898`). NextZXOS's handler answers it with
>   an error dialog, not with FDC behaviour.
> - `.DSK`/`.P3D` images mount at the +3DOS layer via NextZXOS
>   automount, measured end-to-end in jnext v1.0.18 (see #24), and the
>   regression suite carries a `sdcard-dsk-automount-func` row for it.
>
> Building a uPD765 would make jnext diverge from the machine it
> emulates, so this is a scope decision, not an omission. P1F-07 is
> retired on the same evidence.

| ID         | Test                                            | Setup                                                                  | Expected                                                                                                |
|------------|-------------------------------------------------|------------------------------------------------------------------------|---------------------------------------------------------------------------------------------------------|
| ~~BOOT-FDC-01~~ | ~~`.dsk` (CPCEMU/EDSK) image mounted on +3 drive~~ | ~~`--machine plus3 --load game.dsk`~~ | **RETIRED 2026-09-24 (GH #201).** The premise is wrong twice over: jnext's `--machine plus3` is the Next core's +3 compatibility mode (NR 0x03 typ_sel/tim_sel = 0x03), which has no drive on real hardware either; and `.DSK` mounting is not a missing feature — NextZXOS automounts `.dsk`/`.p3d` at the +3DOS layer with no FDC in the path, covered by the `sdcard-dsk-automount-func` regression row. |
| ~~BOOT-FDC-02~~ | ~~uPD765 motor-on / read-id behaviour~~ | ~~Issue Read-ID command; check status registers~~ | **RETIRED 2026-09-24 (GH #201).** There is no uPD765 in the core to derive an oracle from, and the project's oracle rule is the VHDL. The row's only other possible oracle — the uPD765 datasheet — would specify a chip the emulated machine does not contain. |
| ~~BOOT-FDC-03~~ | ~~NR 0x81 b3 (`fdc` clken) gates motor-on~~ | ~~NR 0x81 ← bit3=1; observe drive-motor LED state via NR introspection~~ | **RETIRED 2026-09-24 (GH #201).** The row's technical claim is **correct** — NR 0x81 bit 3 really does gate the motor, at the latch rather than at the output: `zxnext.vhd:3751-3753` reads `elsif nr_81_expbus_fdc = '0' then port_1ffd_mtr_n <= '1';  -- disk motor off`, so clearing the bit forces the motor signal off, and the port 0x1FFD bit 3 write at `:3757` is only reachable while the bit is set. It is retired because on the Issue 2 reference target **there is no motor for it to gate**: `gen_fdc_234` (`:1681-1689`) drives `o_BUS_P3_MTR_n <= '1'` unconditionally at `:1685`, ignoring `port_1ffd_mtr_n` entirely, and `zxnext_top_issue2.vhd:2468-2470` leaves that pin `=> open`. Only `gen_fdc_5` (`:1691`, board issue >= 3) forwards the latch to the pin at `:1695`. The row's stimulus has no counterpart either: there is no NR introspection of drive-motor state, and the latch is readable on Issue 2 only through the Multiface register readback (`:4312`), which is Multiface-suite territory. <br><br>**Correction of a correction:** the first revision of this note (commit `903d7251`) asserted the row was “factually wrong as written” because the motor was “ungated by NR 0x81”. That was itself wrong — it cited `:1695`, which is the Issue 5 branch the reference target does not take, and never read the latch process at `:3744-3760` where the gating actually happens. An absence was claimed from one signal path without searching the rest. |

### Category 28: Dedicated bank-5 / bank-7 BRAMs

VHDL gives banks 5 and 7-lower dedicated dual-port BRAMs, physically
separate from external SRAM: `bank5_ram` (16K dpram2,
`zxnext.vhd:6558-6578`) and `bank7_ram` (8K dpram2, `zxnext.vhd:6670`).
`mem_active_bank5/bank7` (`:2961-2962`) suppress the external-SRAM cycle
(`sram_pre_active`, `:3037-3041/:3059-3063`); the config-mode NR $04
window (`:3044-3050`), the CPU Layer 2 window (`:3100-3107`) and the L2
pixel fetch (`layer2.vhd:170-190`) always address external SRAM, even
when their computed physical page is 0x0A/0x0B/0x0E. The BANK7 rows
landed with the 2026-07-09 NextZXOS boot fix; the BANK5 rows are Task 25
(2026-07-10), root cause of the Task 23 mid-boot screen garbage.

| ID       | Test                                                    | Setup                                                          | Expected                                                                              |
|----------|---------------------------------------------------------|----------------------------------------------------------------|----------------------------------------------------------------------------------------|
| BANK7-01 | MMU page 0x0E served from dedicated BRAM                | Next mode; MMU slot → 0x0E; write                              | Byte lands in `bank7_bram_`, not SRAM page 0x0E or 0x2E                                 |
| BANK7-02 | Phys-page-0x0E write invisible through MMU page 0x0E    | Write via MMU page 0x0E; poke `ram_` page 0x0E                 | MMU read returns MMU-written bytes (the $DA35 NextZXOS boot killer)                     |
| BANK7-03 | MMU page 0x0A served from dedicated bank-5 VRAM         | Next mode; MMU slot → 0x0A; write                              | Byte lands in `bank5_vram_`, not SRAM page 0x0A or 0x2A (rewritten by Task 25 — the row previously asserted the aliased pre-fix model) |
| BANK7-04 | Config-mode NR $04=$17 window vs bank-7 BRAM isolation  | Seed BRAM via MMU page 0x0E; config window write               | SRAM page 0x2E written; BRAM byte intact                                                |
| BANK7-05 | Standalone machines keep bank 7 flat                    | rom_in_sram=false; 128K bank-7 paging; write both 8K halves    | Bytes land in `ram_` pages 0x0E/0x0F, not the BRAM                                      |
| BANK5-01 | Pages 0x0A/0x0B = lower/upper halves of one 16K VRAM    | Next mode; slots → 0x0A + 0x0B; write both                     | Offsets 0x0000/0x2000 of `bank5_vram_`; read-back through MMU intact                    |
| BANK5-02 | Config-mode NR $04=$05 window vs bank-5 VRAM isolation  | Seed VRAM via MMU page 0x0A; config window write (enNextMf.rom path) | SRAM page 0x0A written; VRAM byte intact (the Task 23 mid-boot-garbage regression) |
| BANK5-03 | Standalone machines keep bank 5 flat                    | rom_in_sram=false; write 0x4000/0x6000                         | Bytes land in `ram_` pages 0x0A/0x0B, not the VRAM                                      |
| BANK5-04 | CPU L2 window bank 5 targets SRAM 0x2A (no bypass)      | Next mode; port $123B write-over, bank 5; write 0x0000         | Byte lands in `ram_` page 0x2A (unconditional `layer2_A21_A13`), not 0x0A, not the VRAM |

### Category 29: CPU attribute-write tag at every CPU speed (GH #305)

The ULA beam counters run on `i_CLK_7` whatever `cpu_speed` is
(`zxula_timing.vhd:318-341`), and bank 5 is a dual-port BRAM whose ULA port
reads independently of the CPU's (`zxnext.vhd:6562-6578`), so a CPU write is
seen from the first ULA fetch after its master-clock instant. The row's
expected value is `(landing cycle - frame start) / master_cycles_per_line -
vblank_top`, computed from the clock. Scene as G12-TAG-04/05: `LD (attr),A`
at raw line `vblank_top + 150`.

| ID          | Test                                             | Setup                                                         | Expected                                              |
|-------------|--------------------------------------------------|---------------------------------------------------------------|-------------------------------------------------------|
| G12-TAG-06  | 7 MHz write straddling a line start              | NR 0x07 = 1; write lands 0..13 T after line 150 starts        | First row 150                                         |
| G12-TAG-07  | 14 MHz, same                                     | NR 0x07 = 2                                                   | 150                                                   |
| G12-TAG-08  | 28 MHz, same                                     | NR 0x07 = 3                                                   | 150                                                   |
| G12-TAG-09  | 28 MHz write late in line 150                    | After column 0's fetch                                        | 151 (TAG-05 analogue)                                 |
| G12-TAG-10  | 3.5 -> 28 MHz switched mid-frame                 | NR 0x07 = 3 around line 100; write at line 150                | 150                                                   |
| G12-TAG-11  | State saved at 28 MHz, loaded into a fresh machine | Write at line 150 after the load                            | 150                                                   |
| G12-TAG-12  | Soft reset (NR 0x02) at 28 MHz mid-frame         | Reset around line 100; write at line 150                      | 150; counter x divisor = clock - frame start          |

### Category 30: VRAM beam-replay log reads (GH #305)

`AttributeMux::read()` answers "what did the ULA fetch at (line, hc)" from a
per-offset chain walked by a forward cursor. Rendering is covered by
`ula_test` S19 (VMUX-01..12); these rows pin the log's own contract (the render, flush, rewind sequence is VMUX-15).
G12-MUX-15..17 (GH #362 perf) cover writes tagged (0,0): a store before
framebuffer row 0 (the frame interrupt fires at vc 0, the display starts at
`c_min_vactive`) lands in the dual-port bank-5 RAM before every fetch of the
frame, and the mux folds an offset's leading run of such writes into its
baseline instead of chaining them.

| ID          | Test                                             | Setup                                                         | Expected                                              |
|-------------|--------------------------------------------------|---------------------------------------------------------------|-------------------------------------------------------|
| G12-MUX-12  | Read earlier than the previous read of the byte  | Baseline 0x11, 0x22 @(40,100), 0x33 @(40,200); read @300, @150, @50 | 0x33, 0x22, 0x11                              |
| G12-MUX-13  | `rewind_to_baseline()` restarts every cursor     | Second pass over the same log; then the previous line         | 0x22 @(40,150); baseline 0x11 on line 39              |
| G12-MUX-14  | Second pass at the same instant after more writes | Cursor exhausted, write appended; read with and without a rewind | 0x55 both (cursor re-arm and rewind reset each pinned) |
| G12-MUX-15  | A pre-row-0 write, then an in-display write to the same byte | Baseline 0x11; 0x22 at raw line 1; 0x33 @(40,200); reads in order, out of order, after a rewind | 0x22 at (0,0), (40,199), (40,150) and rewound; 0x33 at (40,200) and (41,0) |
| G12-MUX-16  | A (0,0) write after a later-tagged one is not folded | Baseline 0x44; CPU 0x55 @(0,50); coarse 0x66 @(0,0) | 0x44 at (0,10); 0x66 on row 1; `log_size()` 2 |
| G12-MUX-17  | Two pre-row-0 writes with a mid-frame pass between them | Baseline 0x77 (FRAMES); 0x78 at raw line 1; pass; 0x79 at raw line 2 | Pass reads 0x78; rows 0 and 191 read 0x79; `log_size()` 2 |

### Category 31: SRAM beam-log write tags (GH #362)

Layer 2 fetches the SRAM bitmap at beam time, so `Mmu::write()` logs every SRAM
store in `SramBeamLog` with the same position source the VRAM mux uses (a CPU
write's own `(line, hc)`, every other writer the coarse one). Read back through
`SramBeamLog::read()` in `mmu_integration_test` (bare `Mmu`, one byte of bank 8;
TAG-08 and TAG-09 write more of it).

| ID           | Test                                         | Setup                                                    | Expected                                          |
|--------------|----------------------------------------------|----------------------------------------------------------|---------------------------------------------------|
| L2LOG-TAG-01 | CPU write through the Layer 2 write-over path | Port 0x123B bit 0; CPU position (50, 200)                | Old at hc 199, new at hc 200 — pass               |
| L2LOG-TAG-02 | CPU write through a normal MMU slot          | Same position                                            | Old at hc 199, new at hc 200 — pass               |
| L2LOG-TAG-03 | Non-CPU writer (DMA, loader, debugger)       | Coarse tag (70, 40)                                      | Old at hc 39, new at hc 40 — pass                 |
| L2LOG-TAG-04 | Non-CPU write right after a CPU write        | CPU (50, 200), then coarse (70, 0)                       | Does not inherit the CPU position — pass          |
| L2LOG-TAG-06 | Warm start of a `--load`: init, `load_state`, loader writes, with the log armed | Same, through `load_state()` | Log empty and off until the frame starts, then records — pass |
| L2LOG-TAG-07 | Soft reset (init with preserve_memory) mid-frame | Log armed, write, soft re-init, write | Still recording (zxnext.vhd:3905-3911) — pass |
| L2LOG-TAG-05 | Machine re-init (a NEX load) with the log armed | `init()`, arm, write; then a frame starts and write   | Log empty and off until the frame starts, then records — pass |
| L2LOG-TAG-08 | Consecutive frames, each logging fewer writes (layer2.vhd:177-188) | Frame 1: A twice, B and C once (4 entries); frame 2: A once; frame 3: none | Frame 2: log size 1, A starts from frame 1's last value, B and C live; frame 3: log size 0, no writes — pass |
| L2LOG-TAG-09 | A frame that outgrows the log's storage, then a re-init (layer2.vhd:177-188) | 16 384 addresses of bank 8 written at rows 20 and 40 (32 768 entries); `sram_log_stop()`; next frame 3 writes | Every address: frame-start, first and second value at rows 10/30/50; after the stop the log is empty and off; the next frame replays its 3 writes, the rest read live — pass |
| L2LOG-TAG-10 | Render passes interleaved with writes in one frame (layer2.vhd:177-188) | A written at (30, 0); one pass reads it at (50, 100); A written at (45, 0); passes read it at (50, 100), (40, 100), (20, 100) | 0x22 first, then 0x33, 0x22 and the frame-start 0x11: no pass changes what a later one reads — pass |

### Category 32: Fetch identity — the one read arbiter (GH #339)

`Mmu::route(addr)` is the single function that decides what supplies a CPU read,
in the VHDL's order (boot ROM, Multiface, DivMMC ROM/RAM, Layer 2, alt ROM,
config, the slot's own source), and returns it as a `MemSpace`, an offset in that
store and the byte. `read()`, `read_m1()` and the debugger's prediction of the
next opcode fetch are all that function. Every expected value is derived from
`zxnext.vhd`, never from the C++. FSRC-01..08 and 11..15 are in `mmu_test`
(a bare `Mmu` with a `DivMmc` and a `Multiface`, Next mode, Ram 2 MB); FSRC-09,
10 and 16 are in `mmu_integration_test` (a real `Emulator`, so the DivMMC and
Multiface backings are the production ones). The memory map the oracle resolves
stores from: SRAM `0x000000` ROM, `0x010000` DivMMC ROM (page 0x08), `0x014000`
Multiface (pages 0x0A/0x0B), `0x018000` Alt ROM0 and `0x01C000` Alt ROM1
(pages 0x0C-0x0F), `0x020000` DivMMC RAM (pages 0x10-0x1F), `0x040000` Spectrum
RAM (zxnext.vhd:2920-2927); MMU page `n` is SRAM page `n + 0x20` (:2964) except
the bank-5 / bank-7 BRAMs (pages 0x0A/0x0B/0x0E, :2961-2962, :6562, :6670).

| ID | Test | Setup | Expected |
|----|------|-------|----------|
| FSRC-01 | The boot ROM answers first, mirrored, and gives way | `set_boot_rom(8 KB)` with the Multiface active, DivMMC conmem and the Layer 2 read mapping on | `route(0x0000)` BootRom 0, `0x2000` the same byte (mirror), `0x3FFF` BootRom 0x1FFF, `0x4000` Page{0x0A}; boot ROM off: MultifaceRom (zxnext.vhd:1856-1857, 3199-3204, 3030-3035) |
| FSRC-02 | The Multiface is above DivMMC and Layer 2; `route_with` takes the overlays as given | Multiface armed and latched, DivMMC conmem bank 5, Layer 2 read segment 00 | `0x0000-0x1FFF` MultifaceRom, `0x2000-0x3FFF` MultifaceRam, `0x4000` Page{0x0A}; `route_with(0x0000, false, false)` Layer2{0x10}, `(0x0000, false, true)` MultifaceRom (zxnext.vhd:3030-3035, 2933-2950) |
| FSRC-03 | DivMMC ROM over an MMU RAM page and over Layer 2; port enable | MMU0 = 0x20, E3 = 0x80, Layer 2 read on | DivMmcRom 0 / 0x1FFF; `set_port_io_enable(false)`: Layer2{0x10} (:3043, 3084-3090, 3100; divmmc.vhd:94,98) |
| FSRC-04 | DivMMC RAM bank, and bank 3 under MAPRAM | E3 = 0x85, then 0xC5 | `0x2000` DivMmcRam{5}; MAPRAM: `0x0000` DivMmcRam{3} (divmmc.vhd:95-96,99; :3092-3093) |
| FSRC-05 | Layer 2 page arithmetic | NR 0x12 = 9; port 0x123B 0x04 (segment 00), 0xC4 (segment 11), offset register 2, map_shadow with NR 0x13 = 11 | segment 00: Layer2{0x12}/{0x13} at 0x0000/0x2000, 0x4000 not mapped; segment 11: {0x14} {0x16} {0x17} at 0x4000/0x8000/0xA000, 0xC000 never; offset 2: {0x16}; shadow bank: {0x16}, {0x18} (zxnext.vhd:2966-2969, 3065, 3077, 3100) |
| FSRC-06 | Alternate ROM read override | NR 0x8C = 0x80 with 7FFD 0x00/0x10, 0xA0 (lock_rom1), 0xC0 (write-over), 48K, config mode, MMU0 RAM | AltRom{0} / AltRom{1}; 0xA0 AltRom{1}; 0xC0 the live ROM; 48K AltRom{1}; config mode Config{9}; RAM Page{0x20} (zxnext.vhd:2981-3008, 3037, 3050, 3078, 3116-3122) |
| FSRC-07 | Legacy ROM by machine type and locks | Next 7FFD 0x00/0x10, NR 0x8C 0x20/0x10, +3 1FFD/7FFD, 48K, NR 0x50 = 0xE5 | Rom{0} / Rom{1} (slot 1 at offset 0x2000+), lock_rom1 Rom{1}, lock_rom0 only Rom{0}, +3 Rom{3} then Rom{2}, 48K Rom{0}, MMU0 = 0xE5 Rom{sram_rom} (zxnext.vhd:2981-3008, 3037, 3052) |
| FSRC-08 | The per-slot cache follows every mapping entry point | `set_page` of 0x00/0x0A/0x0B/0x0E/0x20/0xDF on every slot; then each public mapping entry point (set_page, map_rom, 128K and +3 paging normal and special, ports DFFD/EFF7, NR 0x8E/0x8F/0x8C, machine type, per-slot legacy ROM, ROM-in-SRAM, reset, load_state) from a state holding RAM, 0xE5 and ROM slots | all eight slots equal the VHDL derivation from the MMU registers: Page below 0xE0, Rom{sram_rom} on slots 0/1, Floating on slots 2-7 (zxnext.vhd:2952-2964, 3037, 3052, 3060) |
| FSRC-09 | `route()` names the store the FPGA memory map assigns (the lockstep oracle) | 14 configurations (boot ROM; legacy and 7FFD ROM; BRAM and floating pages; DivMMC ROM/RAM/MAPRAM; Multiface; Layer 2 incl. bank 5; alternate ROM; config; +3 and 48K standalone), every store filled with its own signature | all 64 K addresses: same byte pointer as the store the oracle resolves, `peek` equal to it, kind <= 15, index <= 0xFF, all eleven kinds reached (zxnext.vhd:2920-2927, 2964, 2971, 3031, 3045, 3085, 3093, 3117, 6562, 6670) |
| FSRC-10 | The fetch records its source | DivMMC RST $08 instant, `RST $08` at 0x8000, two instructions | `last_m1` Page{4} after the RST, DivMmcRom after the instruction at 0x0008; equal to the prediction before each (zxnext.vhd:4611-4618, 2892; divmmc.vhd:148) |
| FSRC-11 | Config mode | NR 0x03 config on, NR 0x04 = 9; then + conmem; + Layer 2; MMU0 RAM | Config{9} (offset 0x2000 at slot 1), DivMmcRom, Layer2, Page{0x20} (zxnext.vhd:3044-3050, 3037, 3084, 3100) |
| FSRC-12 | Nothing answers | `set_page(3, 0xE5)` and `0xFF`; NR 0x12 = 0x6E segment 11 | `0x6000` Floating with no byte; Layer 2 sum 0x6F is Layer2{0xDE}, sum 0x70 Floating (zxnext.vhd:3060-3061, 2971, 3101-3102) |
| FSRC-13 | The +3 floating-bus latch captures every contended read (R1) | +3 timing, MMU page 0x08 under Layer 2, DivMMC conmem and the Multiface; controls: page 0x10, plain RAM | latch equals the byte read in the three overlay cases and the plain control, unchanged over a non-contended page (zxnext.vhd:4489-4493, 4498-4509) |
| FSRC-14 | The latch captures every contended write, a dropped one included (R1) | Layer 2 write-over, DivMMC RAM, Multiface RAM, a DivMMC ROM write the arbiter drops | latch equals the byte written in every contended case, unchanged over a non-contended page (zxnext.vhd:4498-4509) |
| FSRC-15 | A READ watch fires on boot-ROM and floating reads (R2) | persistent breakpoints, READ watches at 0x0010 (boot ROM) and 0x6000 (MMU3 = 0xE5); `GuestExecutionScope` | both reads raise `data_bp_hit`, so does a RAM read; a `peek` of either does not |
| FSRC-16 | `last_m1` is "none recorded" after reset and state load | an Emulator: construct, execute, `Mmu::reset`, execute, NMI slot, save, execute, `load_state` | `MemSpace::cpu()` fresh, set by an instruction, cleared by reset and by load, kept over an accepted NMI (no opcode fetched) |
| FSRC-17 | `write()` lands exactly where the write route names (the write lockstep oracle) | the 14 FSRC-09 configurations plus Layer 2 write-enable only, Layer 2 read+write over the BRAM pages, Multiface and DivMMC, inactive Layer 2 pages, alt ROM en+rw and MAPRAM bank 3; every store snapshotted; one write per address of the 64 KB | the byte of the store the VHDL map resolves changes, no other byte of any store, `write_landed` false exactly where `sram_rdonly` or not `sram_active` (MF ROM half, DivMMC ROM and read-only RAM, ROM slot, inactive page, floating slot); the boot ROM takes no write (zxnext.vhd:1856-1857, 2920-2927, 3029-3066, 3077-3078, 3081-3132, 3154; divmmc.vhd:100) |
| FSRC-18 | The write direction has no boot-ROM arm | boot ROM enabled; MMU0 a RAM page, then config mode with NR 0x04 = 5; write 0x0010 | lands in Page{0x20} / Config{5}; the boot ROM byte unchanged and a read still returns it (zxnext.vhd:1856-1857 is the `cpu_di` mux only; 3081-3132) |
| FSRC-19 | Every route's offset is `space_offset(space, addr)` | the 14 FSRC-09 configurations, all 64 KB, `route()` and `write_route()` | `& 0x3FFF` for Rom, AltRom, Config; `& 0x1FFF` for every other space (zxnext.vhd:3045, 3052, 3117) |
| MCOV-01 | A read marks R at the route's (space, offset) | one fixture per read arm: boot ROM mirror, Multiface ROM/RAM, DivMMC ROM/RAM, Layer 2, alt ROM, config window, ROM halves, an MMU page; and a floating slot | exactly one byte of the whole map is marked, R, at the route; a floating read marks nothing (zxnext.vhd:1856-1857, 3030-3035, 3084-3131) |
| MCOV-02 | M1 is X only; a prefix's inner M1 marks nothing | `read_m1`, `read_fetch`, `read` on consecutive bytes of a page | X at the M1 byte, nothing from `read_fetch`, R from `read` (zxnext.vhd:1827) |
| MCOV-03 | W where a write landed, nothing where dropped | landed: Multiface RAM, DivMMC RAM, Layer 2 write-over, alt ROM en+rw, config window, an MMU page; dropped: Multiface ROM half, DivMMC ROM, MAPRAM bank 3, a ROM slot, an inactive Layer 2 page, a floating slot | W at the route for the first group; the map empty for the second (zxnext.vhd:3035, 3056, 3089, 3097, 3101-3102, 3060-3061, 3154; divmmc.vhd:100) |
| MCOV-04 | Only guest accesses mark | read, M1 and write outside `GuestExecutionScope`; `peek`; any access under `InspectionScope`, also inside execution | map empty; the same read inside execution marks R |
| MCOV-05 | The gate equals its inputs across every transition | `DebugState`: sink set/clear, guest and inspection scope in/out, persistent breakpoints, a client attaching, `SuspendScope` | `mem_gate_live == wp_live \|\| mem_cov_live` and `mem_cov_live == (guest ? sink : null)` after each |
| MCOV-06 | The key is the decode path | Layer 2 write-over (read mapping off) over an MMU RAM page; write then read 0x0100 | W in Layer2{p}, R in the slot's Page{n}, no W in Page{n} (zxnext.vhd:3077, 3100) |
| MCOV-07 | The same offset in another page stays clear | MMU6 = 0x20, read 0xC010; remap to 0x21, read again | R at Page{0x20}+0x10 only, Page{0x21} and Layer2{0x20} clear; after the remap both pages hold one R (zxnext.vhd:3059-3065) |

### Category 34: The SRAM port-A data latch (GH #587)

A read the SRAM does not answer (an MMU page 0xE0 or above in slots 2-7, an inactive Layer 2 page) does
not return 0xFF: `cpu_di <= i_RAM_A_DI` (zxnext.vhd:1864-1865), the register `sram_port_a_dat`
(zxnext_top_issue2.vhd:1355-1370, issue4 :1216-1233, issue5 :1239-1256), loaded only by a port-A SRAM read
(`sram_req`, zxnext.vhd:3154), with no reset term. The bank-5 and bank-7 BRAMs (MMU pages 0x0A/0x0B/0x0E only,
:2961-2962) and writes (issue2:1312) do not load it. SRL-01..12, 15, 17..20 are in `mmu_test`; SRL-13, 14, 16
and 21..28 are in `mmu_integration_test`.

| ID | Test | Setup | Expected |
|----|------|-------|----------|
| SRL-01 | A floating read returns the last SRAM byte | slot 4 = page 0x10 holding 0x5A, slot 5 = 0xF3; read 0x8000, then 0xA000 | 0x5A both (issue2:1355-1370; zxnext.vhd:1864-1865, 3060-3061) |
| SRL-02 | It is the LAST byte | two SRAM reads, 0x5A then 0xA5, then a floating read | 0xA5 |
| SRL-03 | A write does not load it | SRAM read 0x5A, SRAM write 0x77, floating read | 0x5A, and the 0x77 landed (issue2:1312,1335,1357) |
| SRL-04 | A bank-5 BRAM read does not load it | SRAM read 0x5A, read of MMU page 0x0A (BRAM 0x33), floating read | BRAM byte 0x33; latch 0x5A (zxnext.vhd:2961, 3061, 1860-1861) |
| SRL-05 | A bank-7 BRAM read does not load it | the same with MMU page 0x0E | 0x44; latch 0x5A (:2962, 1862-1863) |
| SRL-06 | A floating read does not load it | SRAM read 0x5A, three floating reads | 0x5A each (issue2:1357-1359) |
| SRL-07 | Every slot 2..7 and every page >= 0xE0 floats | pages 0xE0, 0xF3, 0xFE, 0xFF in each of slots 2..7, latch loaded from another slot | the latch (zxnext.vhd:2964, 3060-3061) |
| SRL-08 | Every SRAM source loads it | ROM in SRAM, Multiface ROM and RAM, DivMMC ROM and RAM bank 5, Layer 2 bank 9, alt ROM, config window, an MMU RAM page | the next floating read returns that source's byte (:3028-3123, 3155) |
| SRL-09 | An inactive Layer 2 page returns the latch | Layer 2 read mapping with bank 0x70 | the latch, not reloaded (:2969-2971, 3100-3103) |
| SRL-10 | The debugger does not touch it | `peek()` of SRAM memory and of a floating address | the byte and the latch; the latch unchanged |
| SRL-11 | The latch is machine state | save, load into an Mmu holding another value | restored, and the floating read returns it |
| SRL-12 | The boot ROM gates `cpu_di` only | boot ROM over an SRAM page, then over the bank-5 BRAM | the boot byte returned; the latch loaded from the SRAM page, left alone for the BRAM (:1856-1857, 3155) |
| SRL-13 | CPU: `LD B,(IX+6)` through a floating page | `LD A,(0x9000)`, `LD IX,0xA000`, `LD B,(IX+6)`, MMU5 = 0xF3 | A = 0x5A, B = 0x06: the displacement is the last port-A byte |
| SRL-14 | DMA: the same bus | copy 0x9FFF (SRAM 0x77) and 0xA000 (floating) | 0x77 twice |
| SRL-15 | An older `.jns` loads | a state document without `sram_a_dat` | the declared default 0xFF, not a refusal |
| SRL-16 | A host-side read is not a bus cycle | `NexSaver::save` of a running machine | the latch unchanged |
| SRL-17 | The opcode fetch loads it | `read_m1`, `read_fetch`, floating read | 0x5A, then 0xA5 (zxnext.vhd:3140, 3155) |
| SRL-18 | No reset term | `reset(false)`, `reset(true)` | the latch kept (issue2:1326-1329) |
| SRL-19 | The BRAM exemption is the `Page{}` space only | DivMMC RAM banks 10, 11, 14; Layer 2 pages 0x0A, 0x0B, 0x0E, 0x0F | each loads the latch (zxnext.vhd:3092-3107, 2961-2962) |
| SRL-20 | The neighbours of the BRAM pages are SRAM | MMU pages 0x08, 0x09, 0x0C, 0x0D, 0x0F | each loads the latch |
| SRL-21 | The debugger's prediction follows the CPU | `LD A,n` at 0x9FFF, MMU5 = 0xF3 | A = 0x3E; predicted bytes 3E 3E; the data reader answers the latch before the instruction |
| SRL-22 | The SZX saver reads host-side | `SzxSaver::save` of a 48K machine | the latch unchanged |
| SRL-23 | The SNA saver reads host-side | `SnaSaver::save` of a 48K machine | the latch unchanged |
| SRL-24 | The SNA loader reads host-side | `load_sna()` | the latch unchanged |
| SRL-25 | The SAVE trap reads host-side | `handle_sa_bytes_trap` | the latch unchanged |
| SRL-26 | The esxDOS stand-in reads host-side | F_OPEN (filespec) and F_WRITE (buffer) | the latch unchanged |
| SRL-27 | An instruction fetched from a floating slot is the latch | PC = 0xA000, MMU5 = 0xF3, latch 0x40 | the CPU runs LD B,B (PC 0xA001) and the prediction of the first byte is 0x40 |
| SRL-28 | A BRAM opcode fetch leaves the latch alone, in the CPU and in the prediction | `LD A,n` at 0x7FFF (bank-5 BRAM), MMU4 = 0xF3, latch primed 0x11 | A = 0x11; predicted bytes 3E 11 (zxnext.vhd:2961, 3061, 1860-1861) |

**Total: 265 test cases across 33 categories.** Counted from the catalogue
above (2026-10-18, plus FSRC-17 to FSRC-19 and MCOV-01 to MCOV-07 of GH #388 and SRL-01 to SRL-28 of GH #587), one per row ID: 284 rows, less the 19 struck through, which
are retired or, for CON-01 … CON-11, re-homed to the Contention plan (P7F-11,
P1F-07, EF7-06, CON-01 … CON-12b, BOOT-FDC-01 … BOOT-FDC-03). Category 11.x
counts as one of the 33; there is no Category 27.

## Test Approach

### Unit Test Runner (Primary)

A dedicated C++ test runner (`mmu_test.cpp`) following the Z80N test pattern:

1. **Direct MMU/memory subsystem testing** — instantiate the memory subsystem in
   isolation (or with minimal CPU/IO wiring) and exercise NextREG writes, port
   writes, and memory access through the public API.

2. **Test data format** — each test case specifies:
   - Test name
   - Machine type (48K, 128K, +3, Pentagon, Next)
   - Sequence of NextREG/port writes (register, value)
   - Memory access to perform (address, read/write)
   - Expected MMU register state (all 8 slots)
   - Expected physical address or data result
   - Expected flags (contended, read-only, bank5/bank7 path)

3. **Test data files** — `test/mmu/tests.in` and `test/mmu/tests.expected`,
   hand-computed from VHDL analysis.

4. **Minimal test IO** — a `MMUTestIO` class that captures NextREG writes and
   port writes, configurable machine type, and allows direct MMU register
   inspection.

### Demo Programs (Secondary, for Integration)

For tests that are difficult to validate in a unit runner (e.g., contention
timing, Layer 2 overlay visual correctness), Z80 demo programs that:
- Map specific pages and write known patterns
- Read back and verify via checksum
- Display pass/fail on screen
- Run in headless mode with screenshot comparison

### Contention Tests

Contention is best tested by measuring T-state counts for memory accesses to
known-contended vs. non-contended pages. The unit runner can compare actual
T-states consumed vs. expected.

## Integration Notes

### Minimal C++ Changes Required

1. **Test runner executable** — new `test/mmu_test.cpp` with its own `main()`,
   linked against `jnext_core`.

2. **Memory subsystem access** — the test runner needs to:
   - Create a `Memory` (or equivalent) object
   - Write NextREGs via the existing nextreg handler interface
   - Write legacy ports (0x7FFD, 0x1FFD, etc.) via the IO interface
   - Read MMU register values (NR 0x50-0x57 read-back)
   - Perform memory reads/writes and observe the physical address resolved
   - Query contention state for a given address

3. **CMake additions** — in `test/CMakeLists.txt`:
   ```cmake
   add_executable(mmu_test mmu_test.cpp)
   target_link_libraries(mmu_test PRIVATE jnext_core)
   file(COPY mmu/ DESTINATION ${CMAKE_CURRENT_BINARY_DIR}/mmu)
   add_test(NAME mmu_test COMMAND mmu_test ${CMAKE_CURRENT_BINARY_DIR}/mmu)
   ```

4. **Regression script** — add MMU test phase to `test/regression.sh`:
   ```
   [mmu]     Running MMU/memory compliance tests...
     PASS: 120/120 tests passed
   ```

### Dependencies

- No new external libraries required
- Test runner reuses existing `jnext_core` library
- Test data files are self-contained (no ROM files needed for most tests)
- Contention tests may need a minimal ULA timing stub

## Open Questions

1. **Should contention tests use real ULA timing or a stub?** Real timing gives
   higher fidelity but couples the test to ULA correctness. A stub isolates the
   memory subsystem.

2. **Layer 2 mapping tests** require the L2 bank configuration (NR 0x12/0x13)
   and port 0x123B state. The test runner needs access to these registers.

3. **DivMMC priority tests** require the DivMMC automap state machine. These may
   be better suited for a separate DivMMC test suite with only the priority
   interaction tested here.

4. **Pentagon/Profi modes** — Profi is disabled in VHDL. Should we test the
   disabled state (verify it has no effect) or skip entirely?

## References

- VHDL source: `/home/jorgegv/src/spectrum/ZX_Spectrum_Next_FPGA/cores/zxnext/src/zxnext.vhd`
  - MMU registers: lines 1018-1025
  - Reset state: lines 4610-4618
  - Address translation: line 2964
  - Memory decode: lines 2933-3133
  - 128K paging: lines 3640-3814
  - Contention: lines 4481-4496
  - NR 0x8E: lines 3662-3734
  - Altrom: lines 2247-2265
  - Config mode: lines 3044-3050
  - Layer 2 mapping: lines 2966-2971, 3077, 3100-3107

## Coverage notes (moved from the traceability matrix, GH #196)

The matrix is a generated artifact now and carries no prose of its own; it
links here instead. These notes were written alongside the rows they explain.

Memory/MMU rows that need a whole `Emulator` rather than a bare `Mmu`: the
NR-fan-out paths (`V12-MEM-*`, `V13-MEM-*`), the `0xEFF7` port gate, the
machine-type default, the Multiface SRAM window seen from the memory side
(`MF-SRAM-*`), the boot-hold frame counter (`G156-HOLD-*`), the SA-BYTES tape
trap gate (`MMU-G33-TRAP-*`), the live machine switch (`SWITCH-*`) and the
snapshot save round-trips (`SNAPSAVE-*`).
The `SNAPSAVE-*` and `G156-HOLD-*` rows read `—` in the VHDL column and always
will: a .szx/.nex round-trip is a file-format contract and the boot hold is a
jnext-internal host-side delay, neither of which the FPGA core contains.

## GH #324: Pentagon machine type, 0x1FFD/0x3FFD aliasing, SZX refusal

`mmu_integration_test`: `PENT-09`..`PENT-12` (group `PENT-PAGING`): typ_sel 100
is the 128K family on the ROM axis (`zxnext.vhd:5751`, `:2997-3007`), and NR
0x8F selects the standard, 512 and 1024 mappings (`:3764-3801`).
`PENT-F1-01`..`PENT-F1-04`: port 0x1FFD is a 0x7FFD write when
`port_1ffd_io_en` (NR 0x82 bit 3) is off (`:2593`, `:2599`), 0x3FFD decodes in
parallel with 0x7FFD (`:2601`), and +3 timing still needs A14 = 1. `PENT-14`..
`PENT-16` (group `PENT-SAVERS`): an `.szx` of the Pentagon is chMachineId 7
(libspectrum `szx.c:41-57`), an SNA is the 128K form, and
`rzx::snapshot_machine` maps SZX 7 / `.z80` hardware 9 to PENTAGON.
`SZXW-EXT-01`/`02`: a map moved by 0xDFFD or NR 0x8F (`:3763-3766`) is refused
as `.szx`, like the SNA saver.

## GH #656: NR 0x04 bank width by board

`zxnext.vhd:5709-5738`: issue 2, 3 and 4 store `'0' & dat(6:0)`, issue 5 stores all eight bits.
Rows `FPB-09`..`FPB-11` (`nextreg_integration_test`); what those banks reach is the next section.

## GH #654: 4 MB of SRAM on the issue 5 board

Only the issue 5 board wires all 22 SRAM address bits (`zxnext.vhd:1644-1658`, `zxnext_top_issue5.vhd:1224`); issues 2
and 4 leave bit 21 open (`zxnext_top_issue2.vhd:2432`, `zxnext_top_issue4.vhd:2322`). SRAM is in no reset domain
(`zxnext.vhd:1730`). MMU pages 0xE0 and above select no RAM on any board (`:3060-3061`), so the upper 2 MB is reached
through config mode (`:3045`, page = NR 0x04 & a13), the zxnDDMA's physical addresses (`DMA-TEST-PLAN-DESIGN.md`) and
the debugger.

Rows `KS3M-01`..`KS3M-08` (`nextreg_integration_test`: sizes, config-mode banks, MMU pages, resets, re-initialisation),
`KS3M-40`..`KS3M-47` (`second_sd_jns_test`, saved states across boards), `KS3M-50`..`KS3M-52` (`rewind_test`),
`KS3M-85`..`KS3M-87` (`bug_report_test`), `KS3M-60`..`KS3M-69` (`debugger_backend_test`, the `sram` memory space and
annotations, which cannot name it), `KS3M-70`..`KS3M-75` (`script_parse_test`, `script_eval_test`,
`script_events_test`) and `KS3M-80`..`KS3M-82`, `KS3M-88`..`KS3M-91` (`debugger_panels_test`). Layer 2's refusal of
an address with bit 21 set is `G7-04`, `G7-21`..`G7-29` (`LAYER2-TEST-PLAN-DESIGN.md`).
