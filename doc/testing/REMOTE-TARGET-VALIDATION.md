# Remote target validation on a real Next (epic #486)

Test record for the remote-debugging epic: what the DZRP client was observed to do against a real
ZX Spectrum Next running dezogif_ng. Plan: `doc/design/DEBUGGER-REMOTE-REAL-NEXT-PLAN.md`
(R0.5, R4.6). Section 1 is R0.5, the early checkpoint of the plan's §2.4. Section 2 is R4.6's. Section 3 is a remote jnext over loopback (R2.8). Section 4 is the same stub in the emulator (R4.5).

## 1. R0.5 early hardware checkpoint (GH #512)

### 1.1 Setup

| Item | Value | Source |
|---|---|---|
| Board | KS2 (Kickstarter 2), board issue 4 | owner |
| Core | 3.02.01 on the boot screen; NR 0x01 = 0x32, NR 0x0E = 0x01 agree | owner; probe |
| Stub | dezogif_ng WiFi build 00.26 (banner "build 00.26"), ROM magic `DeZoGiFnG_WIFI_0026`, repo `eb58524`, installed with `.mfinstall --load wifi` | owner |
| Transport | dezogif_ng WiFi ROM over the ESP-01, TCP port 11000, from the development host over the LAN | owner; probe |
| State | NMI pressed first: the stub's screen up, no program loaded or run on the stub | owner |
| Client | `build/test/dzrp_client_probe` built from `epic486-remote-target` b241483ba | |
| Date | 2026-11-27, about 08:11 to 08:12 local time | probe logs |

Commands, run 1 then run 2 (run 2 last and once, Q10); the Next's LAN address is masked as `<next-ip>` throughout this record:

```
dzrp_client_probe --hex tcp:<next-ip>:11000
dzrp_client_probe --nextreg 0E --send-unsupported 24 tcp:<next-ip>:11000
```

Content check: the outputs below hold only 16-byte reads at 0x0000 (stub Alt ROM patch and 48K
ROM bytes), at 0x2000 (48K ROM) and zeros; no SD-card image content.

### 1.2 Observed values against the plan's §2.4

| Fact | Observed | §2.4 says | Verdict |
|---|---|---|---|
| `CMD_INIT` reply | `00 02 01 00 04 "dezogif v2.2.1"`: error 0, DZRP 2.1.0, machine 4 (ZXNEXT) | DZRP 2.1.0, machine 4, `"dezogif v2.2.1"` (`commands.asm:26-35`) | AGREE |
| Slot bytes of `CMD_GET_REGISTERS` | `FF FF 0A 0B 04 05 00 01` (slots 0-7); NR 0x50-0x57 read afterwards: `FF FF 0A 0B 04 05 00 5E` | slot 7 from the stub's backup, slot 0 as ROM | AGREE, and refined: see 1.3 point A (slots 1-6 and the slot 7 backup are written by `CMD_INIT` itself; the reported slot 7 = 1 is the client-visible one memory reads use, NR 0x57 = 0x5E = 94 = `MAIN_BANK` is the stub's own) |
| `CMD_READ_MEM` 0x0000 | `18 64 FB ED 92 57 F1 C9` then `2A 5D 5C 22 5F 5C 18 43` (48K ROM 0x0008..) | the 48K ROM patched into the Alt ROM (bytes 0x0000-0x0007) | AGREE |
| `CMD_READ_MEM` 0x2000 | `0D CD 79 1C CD C3 1F CD 07 23 3E 16 18 10 FE AD` | ROM slots show the patched Alt ROM | AGREE: equals offset 0x2000 of the Sinclair 48K ROM (cross-check below) |
| `CMD_READ_MEM` 0x4000-0xFFFF | 16 bytes of zeros in each slot, under the mapping `CMD_INIT` set (pages 10 and 11 at 0x4000 are the ULA screen bank) | not stated | NOT A CHECK: 16 zero bytes say nothing; not compared with the screen |
| `CMD_READ_MEM` returning the debuggee's bytes | not checkable: there was no debuggee (1.3 B) | the plan's acceptance item | NOT CHECKED at R0.5; R4.6 checks it after an upload |
| Registers | all zero (PC, SP, AF..., R, I, IM) on a stub freshly entered from NextZXOS | not stated | NEW FACT: see 1.3 point B (zero holds for a fresh entry only); not compared with the stub screen, the source explains them |
| Unsupported command 24 | no reply within 2000 ms; owner saw the stub screen reset to its idle screen; reconnect + `CMD_INIT` served in 214.1 ms | no reply, `drain_main` into `main`, session reset | AGREE |
| Round trip | median 7.5 ms (run 1), 7.4 ms (run 2), 6.4 to 6.5 ms floor, max 28.9 ms (a `CMD_INIT`) | "about 6.6 ms" (README) | AGREE (about 1 ms above the README figure at the median, 0.1 ms at the floor) |
| Identity rule | 2.1.0 `"dezogif ..."` reached over TCP | only dezogif_ng has a TCP transport (§2.4a, D19) | AGREE (the profile line says `dezogif_ng`) |

Cross-check of the ROM bytes: the 0x0008 and 0x2000 reads equal bytes 0x0008 and 0x2000 of
`/usr/share/fuse/48.rom` (package `fuse-emulator-roms-0.9.0-25.fc45`, sha256
`d55daa439b673b0e3f5897f99ac37ecb45f974d1862b4dadb85dec34af99cb42`), a copy of the Sinclair 48K
ROM that is not from any SD image. Bytes 0x0000-0x0007 of that ROM are `F3 AF 11 FF FF C3 CB 11`,
which the stub overwrites (`copy_rom_start_0000h_code`, `breakpoints.asm:48-69`: `JR dbg_enter`,
`EI`, `NEXTREG 0x57,A` (restore slot 7), `POP AF`, `RET`), so the first 8 bytes read differ from the ROM, as
`altrom.asm` `modify_bank` says they must.

### 1.3 Findings not in §2.4 (folded into the plan, see 1.5)

A. **`CMD_INIT` has side effects on the machine.** `cmd_init` (`commands.asm:150-166`) sets
`slot_backup.slot0 = ROM_BANK`, `slot_backup.slot7 = 1`, and writes NR 0x51-0x56 to the ZX128
defaults (ROM, 10, 11, 4, 5, 0), also on a re-attach to a live debuggee. So after `CMD_INIT`
the slots `CMD_GET_REGISTERS` reports and NR 0x50-0x56 show are those defaults, not what the
interrupted program had mapped; the observed `FF FF 0A 0B 04 05 00 01` is exactly that table.
The reported slot 7 (1) is the one `CMD_READ_MEM` pages in for 0xE000-0xFFFF
(`commands.asm:712-720`), so it is the mapping the client sees. NR 0x57 reads 0x5E because the
stub itself runs from `MAIN_BANK` in slot 7 while stopped (`constants.asm:15,17`); that is the
stub's own slot, not the client's.

B. **A session starts with no debuggee; zero registers hold only after a fresh entry.**
Registers are written to `backup.*` (`data.asm:68-91`) by `save_registers`, which an NMI reaches
only over a RUNNING debuggee (`mf_rom.asm` `.break_into_debuggee`, after the
`prgm_state == PRGM_RUNNING` test at `:386-388`, then `mf.asm:105-112`) and `dbg_enter` (an RST 0
breakpoint, `breakpoints.asm:144-146`) reaches too, and by `CMD_SET_REGISTER`. With
`prgm_state == PRGM_IDLE` (set by `main`, `main.asm:146`, `constants.asm:518`) the NMI either
re-initialises the stub (`init_main_bank`, when NextZXOS was executing, which copies a fresh
`data.asm` image, so `backup.*` is zero) or returns at once; neither saves registers. That is the
observed state: the program NextZXOS was running cannot be inspected at all. It is not the state of
every session: `main` (entered by `CMD_CLOSE`, or through `drain_main` after an error or an
unsupported command) resets only the clock speed, interrupt state, layer 2 port, slot 0 backup
and `prgm_state` (`main.asm:142-156`), so a session after an earlier one reads that session's
stale registers, and a re-attach to a live debuggee reads real ones while `CMD_INIT` has just
rewritten its slots (A). Hence "no debuggee" is a client-side per-session state, set by every
`CMD_INIT`, cleared when the client has set SP, PC and the slots in this session, and never
inferred from register values (plan D24). `CMD_INIT` also sets `PRGM_LOADING`
(`commands.asm:179`, "After CMD_INIT until the first CMD_CONTINUE"), the DeZog upload model; a
`CMD_CONTINUE` before SP and PC are set would resume whatever `backup.*` holds
(`restore_registers`, `backup.asm:58-145`), read from the source, not tried on hardware.

C. The probe's second connection came 3.4 s after the first (log lines 08:11:57 and 08:12:01):
the 2000 ms wait for the reply that never comes, the probe's default 1000 ms
`--reconnect-delay-ms`, and the connect.

### 1.4 Round trips (ms)

| Command | Run 1 | Run 2 |
|---|---|---|
| TCP connect | 364.4 | 83.5 |
| `CMD_INIT` | 28.9 | 26.6 |
| `CMD_GET_REGISTERS` | 8.5 | 7.5 |
| `CMD_READ_MEM` PC 0x0000 | 7.5 | 7.4 |
| `CMD_READ_MEM` SP 0x0000 | 7.1 | 7.4 |
| `CMD_READ_MEM` slot 0x0000 | 7.0 | 7.7 |
| `CMD_READ_MEM` slot 0x2000 | 10.3 | 6.6 |
| `CMD_READ_MEM` slot 0x4000 | 7.5 | 7.5 |
| `CMD_READ_MEM` slot 0x6000 | 8.0 | 7.5 |
| `CMD_READ_MEM` slot 0x8000 | 13.0 | 7.4 |
| `CMD_READ_MEM` slot 0xA000 | 7.5 | 7.4 |
| `CMD_READ_MEM` slot 0xC000 | 7.5 | 13.9 |
| `CMD_READ_MEM` slot 0xE000 | 7.6 | 7.5 |
| `CMD_GET_TBBLUE_REG` NR 0x00 | 8.7 | 6.4 |
| NR 0x01 | 7.0 | 6.4 |
| NR 0x50 | 6.5 | 6.4 |
| NR 0x51 | 6.5 | 6.4 |
| NR 0x52 | 6.6 | 6.4 |
| NR 0x53 | 7.1 | 6.4 |
| NR 0x54 | 8.9 | 6.4 |
| NR 0x55 | 6.5 | 6.4 |
| NR 0x56 | 6.5 | 6.4 |
| NR 0x57 | 15.4 | 7.4 |
| NR 0x0E | not sent | 6.4 |
| unsupported 24 | not sent | no reply in 2000 ms |
| reconnect + `CMD_INIT` | not sent | 214.1 (connect included) |
| `CMD_CLOSE` | 6.5 | 6.5 |
| Summary | 23 commands, min 6.5 / median 7.5 / max 28.9 | 25 commands, min 6.4 / median 7.4 / max 47.0 |

The run 2 maximum (47.0 ms) is the reconnect `CMD_INIT` round trip: its listed 214.1 ms is the
connect (167.1 ms) plus that round trip (`test/remote/dzrp_probe.cpp`, the reconnect line prints
connect + `init_rtt`, the summary records `init_rtt` alone). Window 1 throughout (no pipelining tried).

### 1.5 Where the plan changed

Findings A and B are folded into `DEBUGGER-REMOTE-REAL-NEXT-PLAN.md`: §2.4 (two rows, and the
`main` row sharpened), §11 (the Run, Registers, MMU slots and Build match rows of the Remote Next
column), R1.2, R2.1, R2.5, R3.2, R4.1, R4.3, R4.5, R4.6, §12 (one risk), §13 (Q11) and D24. Design
change: a dezogif session is "no debuggee" from every `CMD_INIT` until its client has set SP, PC
and the slots: Run unavailable, registers invalid, slots available and labelled `CMD_INIT`
defaults.

### 1.6 Raw output

Run 1:

```
2026-11-27 08:11:13
[08:11:13.666] [debugger] [info] dzrp client: connected to "dezogif v2.2.1" (DZRP 2.1.0) over tcp:<next-ip>:11000: profile dezogif_ng, window 1
dzrp_client_probe: tcp:<next-ip>:11000
connect                      ok               364.4 ms
CMD_INIT            seq  1   ok      28.9 ms  reply 00 02 01 00 04 64 65 7A 6F 67 69 66 ...
  remote "dezogif v2.2.1"  DZRP 2.1.0  machine 4 (ZXNEXT)  profile dezogif_ng  window 1
CMD_GET_REGISTERS   seq  2   ok       8.5 ms  
  PC=0000 SP=0000 AF=0000 BC=0000 DE=0000 HL=0000 IX=0000 IY=0000
  AF'=0000 BC'=0000 DE'=0000 HL'=0000 R=00 I=00 IM=0
  slots 0:FF 1:FF 2:0A 3:0B 4:04 5:05 6:00 7:01
  raw: 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 08 FF FF 0A 0B 04 05 00 01
CMD_READ_MEM        seq  3   ok       7.5 ms  PC 0000+16
  18 64 FB ED 92 57 F1 C9 2A 5D 5C 22 5F 5C 18 43
  raw: 18 64 FB ED 92 57 F1 C9 2A 5D 5C 22 5F 5C 18 43
CMD_READ_MEM        seq  4   ok       7.1 ms  SP 0000+16
  18 64 FB ED 92 57 F1 C9 2A 5D 5C 22 5F 5C 18 43
  raw: 18 64 FB ED 92 57 F1 C9 2A 5D 5C 22 5F 5C 18 43
CMD_READ_MEM        seq  5   ok       7.0 ms  slot 0000+16
  18 64 FB ED 92 57 F1 C9 2A 5D 5C 22 5F 5C 18 43
  raw: 18 64 FB ED 92 57 F1 C9 2A 5D 5C 22 5F 5C 18 43
CMD_READ_MEM        seq  6   ok      10.3 ms  slot 2000+16
  0D CD 79 1C CD C3 1F CD 07 23 3E 16 18 10 FE AD
  raw: 0D CD 79 1C CD C3 1F CD 07 23 3E 16 18 10 FE AD
CMD_READ_MEM        seq  7   ok       7.5 ms  slot 4000+16
  00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00
  raw: 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00
CMD_READ_MEM        seq  8   ok       8.0 ms  slot 6000+16
  00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00
  raw: 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00
CMD_READ_MEM        seq  9   ok      13.0 ms  slot 8000+16
  00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00
  raw: 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00
CMD_READ_MEM        seq 10   ok       7.5 ms  slot A000+16
  00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00
  raw: 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00
CMD_READ_MEM        seq 11   ok       7.5 ms  slot C000+16
  00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00
  raw: 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00
CMD_READ_MEM        seq 12   ok       7.6 ms  slot E000+16
  00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00
  raw: 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00
CMD_GET_TBBLUE_REG  seq 13   ok       8.7 ms  NR 0x00
  NR 0x00 = 0x0A
  raw: 0A
CMD_GET_TBBLUE_REG  seq 14   ok       7.0 ms  NR 0x01
  NR 0x01 = 0x32
  raw: 32
CMD_GET_TBBLUE_REG  seq 15   ok       6.5 ms  NR 0x50
  NR 0x50 = 0xFF
  raw: FF
CMD_GET_TBBLUE_REG  seq  1   ok       6.5 ms  NR 0x51
  NR 0x51 = 0xFF
  raw: FF
CMD_GET_TBBLUE_REG  seq  2   ok       6.6 ms  NR 0x52
  NR 0x52 = 0x0A
  raw: 0A
CMD_GET_TBBLUE_REG  seq  3   ok       7.1 ms  NR 0x53
  NR 0x53 = 0x0B
  raw: 0B
CMD_GET_TBBLUE_REG  seq  4   ok       8.9 ms  NR 0x54
  NR 0x54 = 0x04
  raw: 04
CMD_GET_TBBLUE_REG  seq  5   ok       6.5 ms  NR 0x55
  NR 0x55 = 0x05
  raw: 05
CMD_GET_TBBLUE_REG  seq  6   ok       6.5 ms  NR 0x56
  NR 0x56 = 0x00
  raw: 00
CMD_GET_TBBLUE_REG  seq  7   ok      15.4 ms  NR 0x57
  NR 0x57 = 0x5E
  raw: 5E
CMD_CLOSE           seq  8   ok       6.5 ms
summary: 23 commands, 0 failed; round trip min 6.5 / median 7.5 / max 28.9 ms
exit=0
```

Run 2:

```
2026-11-27 08:11:57
[08:11:57.973] [debugger] [info] dzrp client: connected to "dezogif v2.2.1" (DZRP 2.1.0) over tcp:<next-ip>:11000: profile dezogif_ng, window 1
[08:12:01.346] [debugger] [info] dzrp client: connected to "dezogif v2.2.1" (DZRP 2.1.0) over tcp:<next-ip>:11000: profile dezogif_ng, window 1
dzrp_client_probe: tcp:<next-ip>:11000
connect                      ok                83.5 ms
CMD_INIT            seq  1   ok      26.6 ms  reply 00 02 01 00 04 64 65 7A 6F 67 69 66 ...
  remote "dezogif v2.2.1"  DZRP 2.1.0  machine 4 (ZXNEXT)  profile dezogif_ng  window 1
CMD_GET_REGISTERS   seq  2   ok       7.5 ms  
  PC=0000 SP=0000 AF=0000 BC=0000 DE=0000 HL=0000 IX=0000 IY=0000
  AF'=0000 BC'=0000 DE'=0000 HL'=0000 R=00 I=00 IM=0
  slots 0:FF 1:FF 2:0A 3:0B 4:04 5:05 6:00 7:01
CMD_READ_MEM        seq  3   ok       7.4 ms  PC 0000+16
  18 64 FB ED 92 57 F1 C9 2A 5D 5C 22 5F 5C 18 43
CMD_READ_MEM        seq  4   ok       7.4 ms  SP 0000+16
  18 64 FB ED 92 57 F1 C9 2A 5D 5C 22 5F 5C 18 43
CMD_READ_MEM        seq  5   ok       7.7 ms  slot 0000+16
  18 64 FB ED 92 57 F1 C9 2A 5D 5C 22 5F 5C 18 43
CMD_READ_MEM        seq  6   ok       6.6 ms  slot 2000+16
  0D CD 79 1C CD C3 1F CD 07 23 3E 16 18 10 FE AD
CMD_READ_MEM        seq  7   ok       7.5 ms  slot 4000+16
  00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00
CMD_READ_MEM        seq  8   ok       7.5 ms  slot 6000+16
  00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00
CMD_READ_MEM        seq  9   ok       7.4 ms  slot 8000+16
  00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00
CMD_READ_MEM        seq 10   ok       7.4 ms  slot A000+16
  00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00
CMD_READ_MEM        seq 11   ok      13.9 ms  slot C000+16
  00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00
CMD_READ_MEM        seq 12   ok       7.5 ms  slot E000+16
  00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00
CMD_GET_TBBLUE_REG  seq 13   ok       6.4 ms  NR 0x00
  NR 0x00 = 0x0A
CMD_GET_TBBLUE_REG  seq 14   ok       6.4 ms  NR 0x01
  NR 0x01 = 0x32
CMD_GET_TBBLUE_REG  seq 15   ok       6.4 ms  NR 0x50
  NR 0x50 = 0xFF
CMD_GET_TBBLUE_REG  seq  1   ok       6.4 ms  NR 0x51
  NR 0x51 = 0xFF
CMD_GET_TBBLUE_REG  seq  2   ok       6.4 ms  NR 0x52
  NR 0x52 = 0x0A
CMD_GET_TBBLUE_REG  seq  3   ok       6.4 ms  NR 0x53
  NR 0x53 = 0x0B
CMD_GET_TBBLUE_REG  seq  4   ok       6.4 ms  NR 0x54
  NR 0x54 = 0x04
CMD_GET_TBBLUE_REG  seq  5   ok       6.4 ms  NR 0x55
  NR 0x55 = 0x05
CMD_GET_TBBLUE_REG  seq  6   ok       6.4 ms  NR 0x56
  NR 0x56 = 0x00
CMD_GET_TBBLUE_REG  seq  7   ok       7.4 ms  NR 0x57
  NR 0x57 = 0x5E
CMD_GET_TBBLUE_REG  seq  8   ok       6.4 ms  NR 0x0E
  NR 0x0E = 0x01
unsupported 24      seq  1   no reply within 2000 ms
reconnect + CMD_INIT         ok               214.1 ms  "dezogif v2.2.1" DZRP 2.1.0
CMD_CLOSE           seq  2   ok       6.5 ms
summary: 25 commands, 0 failed; round trip min 6.4 / median 7.4 / max 47.0 ms
exit=0
```

## 2. R4.6 hardware validation (owner)

The R4.5 scenario and the C session of an uploaded z88dk program, on the owner's KS2 over WiFi, with the figures that set the
dezogif_ng profile's window and timeouts. Run on 2026-11-30 from 14:57 to 15:01 local time, by one agent, on the Next alone.
The Next's LAN address is masked as `<next-ip>` and scratch directories as `<scratch>`; no memory content beyond the 16-byte
reads of section 1 appears, and nothing was read from or written to the SD card (RAM and registers only).

### 2.1 Setup

| Item | Value | Source |
|---|---|---|
| Board | KS2 (Kickstarter 2), board issue 4: NR 0x0F = 0x02 | owner; probe |
| Core | NR 0x01 = 0x32 and NR 0x0E = 0x01, that is 3.02.01 (the boot screen was not looked at) | probe |
| Stub | dezogif_ng WiFi build 00.27 (`2b19ddb`, magic `DeZoGiFnG_WIFI_0027`), installed by the owner (section 4); behaviour agrees: `CMD_PAUSE` is answered BEFORE its `NTF_PAUSE` in all four Pauses of the `dezogif` scenario's wire log (the 00.26 order is the reverse). The banner is the owner's to confirm | owner; probe |
| Transport | WiFi ROM over the ESP-01, TCP 11000, over the LAN from the development host | probe |
| State at start | the owner had reset the Next and it was back on the dezogif_ng waiting screen (owner, 2026-11-30 06:28, before this session; no NMI was pressed during it); the first `dzrp_client_probe` at 14:57 showed a fresh entry: every register zero, slots `FF FF 0A 0B 04 05 00 01`, NR 0x57 = 0x5E | owner; probe |
| Client | `dzrp_client_probe` and `remote_target_probe` built from branch `gh525-ks2-validation` at `06ebc194b` | |
| Date | 2026-11-30, 14:57 (first command) to 15:01 (last), local time | `date` |
| Host load | 1-minute load 1.60 at the start (12 CPUs), 0.37 at the end | `/proc/loadavg` |

### 2.2 Commands, in run order

```
dzrp_client_probe --hex --nextreg 0E --nextreg 0F tcp:<next-ip>:11000
remote_target_probe --scenario dezogif --work-dir <scratch> --wire-log <scratch>/wire-S1.log tcp:<next-ip>:11000   (run S1)
remote_target_probe --scenario dezogif --work-dir <scratch> tcp:<next-ip>:11000                                      (S2, S3)
remote_target_probe --scenario dezogif-source --program <scratch>/cvars/prog.nex --wire-log <scratch>/wire-C1.log tcp:<next-ip>:11000   (C1)
remote_target_probe --scenario dezogif-source --program <scratch>/cvars/prog.nex tcp:<next-ip>:11000                 (C2, C3)
dzrp_client_probe --window 1 --burst 32 tcp:<next-ip>:11000                                                          (three runs)
dzrp_client_probe --window 2 --burst 32 tcp:<next-ip>:11000                                                          (one run: it failed)
```

`<scratch>/cvars` is a copy of `test/fixtures/z88dk/master/sccz80-cvars` (NEX, map, listings). Before the Next, the same commands ran
against the emulated rig of section 4.2 (a scratch copy of the test-suite card, deleted afterwards): both scenarios passed there, and
a window of 2 timed out there too.

### 2.3 Section 11 coverage (the plan's dezogif_ng "yes" rows)

S = `--scenario dezogif`, C = `--scenario dezogif-source`. Every row passed in all three runs of its scenario.

| Section 11 row | Check | KS2 result |
|---|---|---|
| Run, Pause (async break) | S `no-debuggee`, `upload`, `breakpoint`, `pause-running`, `gate-running`; C `no-debuggee`, `upload-program`, `run-to-line` | pass: Run absent with "no program loaded: upload one" before the upload and present after; each Pause gives exactly one User stop |
| Step Into / Over / Out | S `step-into-call`, `step-into`, `step-out`, `step-into-jr`, `step-over-onto-breakpoint`, `step-over-call`; C `step-out`, `refresh` | pass (every landing equals the Z80 encoding, or the reference machine's local step). `step-out` is slow, see 2.7 |
| Run to Cursor | S `run-to-cursor` | pass |
| Execute breakpoints, edit while running | S `breakpoint`, `continue-from-breakpoint`, `edit-while-running`; C `line-bp`, `run-to-line` | pass: stops where set, the program's own bytes at the patched address afterwards, one stop for the edit and none for the absorbed pause |
| Any command while running: only `CMD_PAUSE` | S `gate-running` | pass: `CMD_GET_REGISTERS` refused, no stop for 300 ms |
| Conditions | C `condition` | pass: one stop on the third call of `sum` (t = 124), after exactly 2 evaluations. Log actions, `once` and hit counts use the same client-side auto-continue path: same mechanism, not run separately on the KS2 |
| Registers (PC SP AF BC DE HL IX IY, shadows, I, R; invalid before the upload) | S/C `no-debuggee`, `upload*`, every step's register checks | pass |
| Register write | C `register-write` | pass: DE' 6FA3 written as CA06, read back by a raw `CMD_GET_REGISTERS`, restored and read back (the value is restored before anything runs) |
| Memory read / write while stopped | C `upload-program` (all 16384 bytes of bank 2 read back by raw `CMD_READ_MEM`, equal to the NEX), `c-write` | pass |
| MMU slots | S `slots-at-connect`; C `upload-program` | pass: `FF FF 0A 0B 04 05 00 01` at connect, NR 0x57 = 0x01 through the facade (the backup), the NEX's mapping after the upload |
| NextREG panel | C `refresh` | pass: 256 NextREGs read, one round trip each; NR 0x00 equals a raw `CMD_GET_TBBLUE_REG` |
| Sprite palette and clip | C `ports-sprites` | pass: 256 palette entries well formed, all 256 the reset (identity) value; clip 0, 255, 0, 191, the VHDL reset values (`zxnext.vhd:4965-4968`), NextZXOS had not changed them |
| Source tab, line breakpoints, source Into / Over / Out | C `line-bp`, `run-to-line`, `source-step`, `source-out`, `source-into` | pass: Out lands at 8DD9, Into at 8DE1, 8D9D, 8DAC, 8CB9 (sum's entry line, vars.c:29), each equal to the reference machine's local source step |
| C variables, read and write | C `c-frames`, `c-locals`, `c-global`, `c-write` | pass: t 122, acc 345, b -5, k 120 'x', g_int -5, big 100000; t = 7 read back |
| Call Stack | C `call-stack` | pass: CALL 8032->8D54 @FF56 and CALL 8DD6->8CB9 @FF33, both reconstructed (the first debuggee whose stack sits in slot 7, page 1, under the stub's own slot 7: the walk works there) |
| Symbols, labels, map loading | C `sidecars` | pass: 255 source ranges, 40 symbols. Exports send nothing to the Next: host-side, not run |
| Load program: upload | S `upload`; C `upload-program` | pass: pages, registers, slots, bytes as stated |
| Build match | C `sidecars` | pass: the map's identity note says it matches `prog.nex`, verified against the bytes on the Next |
| Ports | C `ports-sprites` | pass: `port_out(0x243B, 0x0F)` then `port_in(0x253B)` = 0x02 = `CMD_GET_TBBLUE_REG` of NR 0x0F (board issue 4) |
| Watchpoints, PhysicalMemory, SpriteData, Rewind, CycleExact | S/C `no-debuggee` | absent with reasons, as planned |

Not checked: D-523-11 (an expanded-RAM bank, 48 or above, on a 1 MB board could alias the stub's own bank 94). DZRP cannot report the
RAM size, the KS2 may well have 2 MB, and nothing was uploaded above bank 5; the upload's warning stays.

### 2.4 Latency

All times are wall times on the development host over WiFi, in milliseconds, runs 1 / 2 / 3, then the median. What each contains is
in the last column. Round trip: `dzrp_client_probe`'s first run (25 commands, 1-byte to 16-byte replies): min 6.3, median 7.4, max 26.4
(the `CMD_INIT`); the three window-1 runs of 2.6 repeat it (min 5.3 to 6.3, median 7.4). `CMD_INIT` took 26.4 ms there (C1 26.4; S1 32.8 and 39.0, the second at the reconnect). The sweep ended before the plan's final plain probe
(2.8), so there is no second round-trip sample.

| Figure | Run 1 | Run 2 | Run 3 | Median | Contains |
|---|---|---|---|---|---|
| Connect (S `connect`) | 81.7 | 33.0 | 36.3 | 36.3 | TCP connect, `CMD_INIT`, facade build |
| Connect (C `connect`) | 33.1 | 34.1 | 29.9 | 33.1 | the same |
| Upload, 2 pages (S `upload`) | 1012.4 | 898.6 | 923.2 | 923.2 | 16 KB of the probe's 19-byte program NEX, 2 x `CMD_WRITE_BANK` (8199 bytes each, 187 to 197 ms to the reply), registers, slots, the checks (about 17 KB/s) |
| Upload, 2 pages (C, the upload alone) | 1234.8 | 1103.7 | 1090.8 | 1103.7 | the same for the C program (13 to 15 KB/s) |
| Upload and read-back (C `upload-program`) | 5456.2 | 8745.1 | 5156.8 | 5456.2 | the upload plus 64 raw 256-byte `CMD_READ_MEM` |
| Step Over a CALL (S `step-over-call`) | 488.7 | 495.0 | 493.6 | 493.6 | one verb: `CMD_SET_BREAKPOINTS`, `CMD_CONTINUE`, the stop, 4 reads, `CMD_RESTORE_MEM`, and the probe's own checks |
| Step Over onto a breakpoint / 2 | 348.6 | 355.7 | 359.6 | 355.7 | two verbs |
| Step Into (S `step-into`) | 295.5 | 293.8 | 283.5 | 293.8 | one instruction |
| Source Step Over (C `source-step`) | 1525.8 | 1460.3 | 1442.9 | 1460.3 | 4 legs of about 300 to 400 ms, 3 to 5 reads per stop (`CMD_CONTINUE` frames of `wire-C1.log`) |
| Source Step Out (C `source-out`) | 4977.6 | 4925.8 | 4916.1 | 4925.8 | the legs back to the caller |
| Source Step Into, 4 landings (C `source-into`) | 4808.9 | 4803.1 | 4787.9 | 4803.1 | 4 source steps, about 1.2 s each |
| Stop-refresh A: one Step Into (C `refresh`) | 272.0 | 265.6 | 278.6 | 272.0 | the step, with its `CMD_RESTORE_MEM` and `CMD_GET_REGISTERS` |
| Stop-refresh B: window reads | 1576.9 | 1644.3 | 1647.0 | 1644.3 | registers, 0x50 bytes at PC-0x10, 0x20 at SP, slots, call stack, C frames |
| Stop-refresh C: NextREG panel, 256 | 1841.5 | 1830.4 | 1832.4 | 1832.4 | 256 x `CMD_GET_TBBLUE_REG` (about 7.2 ms each) |
| Absorbed pause (S `edit-while-running`) | 84.0 | 172.4 | 37.0 | 84.0 | the `subscribe` call made while the program runs: it waits for the pause and answers when the edit is in |
| Pause to its stop (S `pause-running`) | 646.1 | 621.5 | 525.8 | 621.5 | 200 ms of running, the `CMD_PAUSE`, the stop, the checks; on the wire `CMD_PAUSE` to `NTF_PAUSE` took 67.8, 132.1, 121.1 and 71.7 ms in S1 |

### 2.4a After the fixes (2026-11-30, 19:00 to 19:01)

The same two scenarios on the same KS2 after the stack-walk, disconnect and upload changes (branch `gh525-ks2-validation` at `bc832a5af`; the owner had put the
stub back on its waiting screen; a plain `dzrp_client_probe` first showed a fresh entry, all registers zero; 1-minute load 0.72 at the start, 0.84 at the end, 12 CPUs).
Three runs each (S1 to S3, C1 to C3; S1 and C1 with a wire log), no window sweep. Milliseconds; median in the last column, the earlier median (2.4) beside it.

| Figure | Run 1 | Run 2 | Run 3 | Median | Before |
|---|---|---|---|---|---|
| S `step-out` (no tracked frame) | 540.8 | 412.7 | 639.2 | 540.8 | 6507.1 |
| C `refresh` window reads (B) | 234.4 | 245.7 | 244.5 | 244.5 | 1644.3 |
| C `refresh` in all | 2388.2 | 2392.5 | 2394.8 | 2392.5 | 3748.7 |
| C `refresh` step (A) / NextREG panel (C) | 281.0 / 1859.0 | 274.4 / 1861.9 | 274.5 / 1866.3 | 274.5 / 1861.9 | 272.0 / 1832.4 |
| Upload alone (C) | 917.1 | 919.6 | 936.0 | 919.6 | 1103.7 |
| Upload (S `upload`) | 748.6 | 742.4 | 1297.6 | 748.6 | 923.2 |
| Upload and read-back (C `upload-program`) | 5242.9 | 5007.1 | 5082.3 | 5082.3 | 5456.2 |
| C `source-step` / `source-out` / `source-into` | 1470 / 4967 / 4869 | 1451 / 5061 / 4805 | 1462 / 4938 / 4783 | 1462 / 4967 / 4805 | 1460 / 4926 / 4803 |

All 19 and 20 steps passed in every run. What changed and what did not:
- **Step Out** is now one ordinary step: `wire-S1.log` has no `CMD_READ_MEM` burst (no stop segment holds more than five reads; before, 97 in a row) and 50 reads in the
  whole run against 145. Its 410 to 640 ms contain what any step costs (the `CMD_SET_BREAKPOINTS`, the run of the stub, about 55 ms, then the registers and three
  or four reads of 256 bytes after the stop, 2.5) plus the probe's own checks; the steps of this run were themselves 360 to 530 ms (a Step Into 448 ms against 294 ms
  before), so the WiFi was slower than at the first session and the figure carries that spread.
- **The stop refresh**'s window reads fell from 1.64 s to 0.24 s: the call stack's candidate bytes are short exact reads now. The NextREG panel (256 reads of
  one byte, 1.86 s) and the source steps (4 legs for a Step Over, 17 for a Step Out, 16 for the four Step Into landings: the `CMD_CONTINUE` frames of both `wire-C1.log`; 1.5 s to 5 s) are untouched, as expected: they were never the stack walk.
- **Upload**: the writes of its tail no longer each read the registers (`wire-S1.log`: 19 `CMD_GET_REGISTERS` in the run against 39; `wire-C1.log` 52 against 73), about
  180 ms off an upload of the C program.
- **Disconnect**: the wire logs end `... CMD_GET_SPRITES_CLIP_WINDOW_AND_CONTROL, CMD_GET_SPRITES_PALETTE, CMD_CLOSE` (C1: reads only): a disconnect from a stopped program sends `CMD_CLOSE` only. S1 has 16 `CMD_CONTINUE` and
  3 `CMD_PAUSE` against 17 and 4 before: the disconnect's pair is gone (the rest are the scenario's own runs). The program is where it was stopped: the final plain
  `dzrp_client_probe` at 19:01 reads PC=8B64 SP=FF31: `l_debug_push_frame`, the helper that `sum`'s entry at 8CB9 calls, where run C3's `refresh` step stopped it, not main's final loop as in 2.8.
- Slowest single command in these logs: a 3845-byte `CMD_READ_MEM` at 288.0 ms, then `CMD_WRITE_BANK` at 188.7 ms, `CMD_PAUSE` to its reply 125.8 ms, a 256-byte read
  102.2 ms; `CMD_INIT` 38.1 and 26.5 ms: the timeout defaults still stand.

### 2.5 Step breakdown

From `wire-S1.log` (the `--wire-log` of run S1, window 1: a step is a chain of single round trips and the client is never idle). One Step Over a
CALL (a 344 ms chain; the verb itself measured 488 ms with the probe's own checks):

| Command | TX to last RX (ms) | Reply bytes | Note |
|---|---|---|---|
| `CMD_CONTINUE` | 6.3 | 0 | acknowledged |
| the run, up to `NTF_PAUSE` | 48.4 more (54.7 from the `CMD_CONTINUE`; median of 17 stops 56.1) | | time on the stub's side |
| `CMD_GET_REGISTERS` | 7.4 | 37 | |
| `CMD_READ_MEM` (one 256-byte cache line) | 63.4 | 256 | 14.8 to the first chunk, the rest 48.6 later |
| `CMD_RESTORE_MEM` | 7.4 | 0 | |
| `CMD_READ_MEM` | 80.3 | 256 and more | |
| `CMD_READ_MEM` | 62.1 | 256 | |
| `CMD_READ_MEM` | 61.1 | 256 | |
| `CMD_SET_BREAKPOINTS` | 6.4 | 1 | the next step's patch |

A line step of the C session (`wire-C1.log`) has the same shape: 270 to 300 ms with 3 reads, of which the stub's own run is 49 to 56 ms and
the three 256-byte reads about 190 ms. The client has no idle gap beyond 8.1 ms in either log (a TX follows the RX before it within 1.1 ms in
all but three places, C1 lines 3, 100 and 310, which wait 4.3 to 8.1 ms). What a read costs is not a bandwidth: the first 240-byte chunk of a
256-byte reply arrives after about 17 ms (16.6 ms on average over 239 reads in C1, 17.4 ms over 145 in S1), and the 16 bytes that remain come
about 49 ms later (45.4 to 70.8 ms in C1, 49.6 on average in S1), a wait on the stub's side (the source reading of its `AT+CIPSEND` cycle is not
tested). Longer replies are chunks 15 to 22 ms apart: a 3845-byte read took 342.5 ms (about 11 KB/s), and an upload writes 8199 bytes in about 190 ms
(13 to 17 KB/s overall). So a reply of at most 240 bytes costs about 17 ms, a 256-byte one about 66 ms, a one-byte one about 7 ms. A window
cannot shorten that; a read of 240 bytes instead of 256 would (a lever for R5.1/R5.2, not taken here: the cache line size is a design choice).

Two commands the logs show that a step does not need:
- Every disconnect sends `CMD_CONTINUE` (17 bytes) and then `CMD_PAUSE` 0.4 ms later, waits for the `NTF_PAUSE` (about 55 ms), reads the registers and
  sends `CMD_CLOSE` (C1 lines 1796 to 1803, S1 lines 712 to 719 of the wire logs): the facade releases the pause the departing client owned
  and the target pauses the program again for its cleanup, so the user's stopped program ran for about 60 ms unobserved. The sweep sessions'
  own register reads show where it ended: PC=8E27, vars.c:65, main's final loop, not in `sum`. Fixed on this branch afterwards (2.7).
- The upload sent 14 `CMD_SET_REGISTER` and 7 `CMD_SET_SLOT`, each followed by a `CMD_GET_REGISTERS` (22 of them in C1's first 99 lines, about 10 ms
  each in an upload of about 1.1 s). Fixed on this branch afterwards (2.7).

One verb stands out. S `step-out` took 6875.4 / 6507.1 / 6486.3 ms: after one `CMD_CONTINUE` the client sent 98 `CMD_READ_MEM` (about 66 ms
each). The probe's 19-byte program has no tracked frame, so Step Out walks the stack (`remote_call_stack()`, `stack_walk.cpp`): the scan
window starts at SP (0x9FFE, the top of that stack) and reads on into whatever lies above it, one cache line per distinct word value.
The C session's Step Out (C `step-out`, with the exact C frames) took 487.7 / 499.8 / 491.4 ms. Not fixed here (2.7).

`CMD_PAUSE` is answered before its `NTF_PAUSE` in every Pause of S1 (build 00.27, dezogif_ng #48): the observed order.

### 2.6 Pipelining window

`dzrp_client_probe --window W --burst 32`: 32 commands (16 `CMD_READ_MEM` of 256 bytes of ROM, 16 `CMD_GET_TBBLUE_REG`), one by one, then together
at window W; the replies must be equal and a final `CMD_GET_REGISTERS` must equal the first. The sweep ran last, stopped at the first W that did not hold.

| W | Runs held | W-burst (ms) | Window-1 (ms) | ms per command |
|---|---|---|---|---|
| 1 | 3 of 3 | 1134.0, 1185.1, 1141.9 | 1127.1, 1194.3, 1165.0 | 35.4, 37.0, 35.7 |
| 2 | 0 of 1 | timeout at 2001.2 (command 1 got no reply) | 1141.9 | |
| 3, 4, 6, 8, 12, 15 | not run | | | |

Largest window that holds: 1. With a second command in flight the stub answered the first and not the second (a timeout of one response
timeout, 2000 ms); the client ended the session (`CMD_CLOSE`: not ready). The stub's screen afterwards (owner) showed "Command not supported":
dezogif_ng 00.27 did not serve the pipelined command (KS2 and emulated rig, 2026-11-30; the stub does serve a second frame that arrives on its own), and no reset was needed. The emulated rig of section 4.2 behaves the same way. The plan's
reading, that dezogif_ng reads one command at a time, is confirmed as the observed behaviour, not as a statement about its code.

### 2.7 What the figures set

- Window: stays at 1. No wider window held.
- Response timeout (2000 ms; half is 1000): the slowest single command in the wire logs is a `CMD_READ_MEM` of 3840 bytes (C1) at 342.5 ms, then `CMD_WRITE_BANK`
  at 196.5 ms (8199 bytes), the slowest `CMD_PAUSE` to its `NTF_PAUSE` is 132.1 ms, the slowest 256-byte read 99.4 ms. Margin about 3x; the default stands.
- Connect timeout (5000 ms; half is 2500): the slowest connect is 119.3 ms (the first probe), the slowest `CMD_INIT` 39.0 ms. The default stands.
- Defects found, not fixed on this branch:
  1. Step Out without a tracked frame sent about 98 reads and took 6.5 to 6.9 s on the KS2 (2.5). Fixed on this branch (after the run above):
     Step Out walks only to the innermost frame, and on dezogif_ng a full walk reads its candidates as exact short runs. Checked on the
     emulated rig and in the unit rows, and re-measured on the KS2 (2.4a): Step Out 6.5 s to 0.4 to 0.6 s.
  2. A step and each source-step leg read three to four 256-byte cache lines per stop (about 190 ms of a 270 to 340 ms step; each costs about 66 ms
     because of the stub's 49 ms wait before the last 16 bytes, 2.5) and the C line steps are made of 4 to 17 legs (4 for a Step Over, 1.5 s; 17 for
     a Step Out, 4.9 s). Fewer or smaller reads per stop (240-byte lines) or the stub's chunk handshake are the levers; the window cannot help. The stub's own
     part (CONTINUE to NTF, 55 ms, and the 49 ms wait) is for dezogif_ng's R5.1 and the plan's R5.2.
  3. A disconnect from a stopped program sent a `CMD_CONTINUE` and a `CMD_PAUSE` (2.5): fixed on this branch, a disconnect sends `CMD_CLOSE` only (checked on the KS2, 2.4a).
  4. An upload read the registers after each of its 21 writes (2.5): fixed on this branch, at most three reads in all (checked on the KS2, 2.4a: 19 reads in the whole S run against 39).

### 2.8 State left

The program was NOT left stopped inside `sum`. Every disconnect of the run sent `CMD_CONTINUE` and `CMD_PAUSE` before `CMD_CLOSE` (2.5), so the
`sccz80-cvars` program (uploaded by C3) ran for about 60 ms after its last stop and was stopped again in main's final loop (PC=8E27, SP=FF3F,
vars.c:65, read by the sweep sessions' own `CMD_GET_REGISTERS`). The rest: bank 2 (pages 4 and 5) overwritten by the uploads, page 1 holding the C
program's stack, DE' restored, the sprite palette and clip untouched, the NextREG select latch at 0x0F.

The sweep stopped at W = 2: that session failed on a timeout and the client ended it without a `CMD_CLOSE`. The plan's one plain
`dzrp_client_probe` after a failed window was not run (the run's permission check denied it). The owner then looked at the Next: the
stub showed its colour-cycling border (idle, fine) with two messages on screen, "Command not supported" (the pipelined second
command, section 2.6) and "Session lost - client gone" (it noticed the dropped client and went back to idle on its own); no reset
was needed (source: owner, the stub's screen). Returning to NextZXOS is the owner's.

Second session (2.4a, 19:00 to 19:01): the same upload of the `sccz80-cvars` program, the final plain `dzrp_client_probe` read PC=8B64 SP=FF31 (the program stopped
in `l_debug_push_frame`, called from `sum`'s entry at 8CB9, where C3's last stop left it; the disconnect no longer runs it on). Otherwise as above: bank 2 overwritten, page 1 holding the C program's stack, DE'
restored, the NextREG select latch at 0x0F; the stub idle after `CMD_CLOSE`. Returning to NextZXOS is the owner's.

### 2.9 Raw output

Masked with `sed 's/<the address>/<next-ip>/g'`. Left out: the `[time] [debugger]` log lines of the probes, the window sweep's 22-command sequences (they hold memory bytes) and, in those runs, their `CMD_CLOSE` lines; the one `[error]` line of the W=2 run is kept.

First `dzrp_client_probe` (the fresh entry, core and board):

```
--- step 1: dzrp_client_probe --hex --nextreg 0E --nextreg 0F tcp:<next-ip>:11000
dzrp_client_probe: tcp:<next-ip>:11000
connect                      ok               119.3 ms
CMD_INIT            seq  1   ok      26.4 ms  reply 00 02 01 00 04 64 65 7A 6F 67 69 66 ...
  remote "dezogif v2.2.1"  DZRP 2.1.0  machine 4 (ZXNEXT)  profile dezogif_ng  window 1
CMD_GET_REGISTERS   seq  2   ok       7.4 ms  
  PC=0000 SP=0000 AF=0000 BC=0000 DE=0000 HL=0000 IX=0000 IY=0000
  AF'=0000 BC'=0000 DE'=0000 HL'=0000 R=00 I=00 IM=0
  slots 0:FF 1:FF 2:0A 3:0B 4:04 5:05 6:00 7:01
  raw: 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 08 FF FF 0A 0B 04 05 00 01
CMD_READ_MEM        seq  3   ok       7.4 ms  PC 0000+16
  18 64 FB ED 92 57 F1 C9 2A 5D 5C 22 5F 5C 18 43
  raw: 18 64 FB ED 92 57 F1 C9 2A 5D 5C 22 5F 5C 18 43
CMD_READ_MEM        seq  4   ok       7.4 ms  SP 0000+16
  18 64 FB ED 92 57 F1 C9 2A 5D 5C 22 5F 5C 18 43
  raw: 18 64 FB ED 92 57 F1 C9 2A 5D 5C 22 5F 5C 18 43
CMD_READ_MEM        seq  5   ok       7.4 ms  slot 0000+16
  18 64 FB ED 92 57 F1 C9 2A 5D 5C 22 5F 5C 18 43
  raw: 18 64 FB ED 92 57 F1 C9 2A 5D 5C 22 5F 5C 18 43
CMD_READ_MEM        seq  6   ok       7.4 ms  slot 2000+16
  0D CD 79 1C CD C3 1F CD 07 23 3E 16 18 10 FE AD
  raw: 0D CD 79 1C CD C3 1F CD 07 23 3E 16 18 10 FE AD
CMD_READ_MEM        seq  7   ok       7.5 ms  slot 4000+16
  00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00
  raw: 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00
CMD_READ_MEM        seq  8   ok       6.7 ms  slot 6000+16
  00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00
  raw: 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00
CMD_READ_MEM        seq  9   ok       7.4 ms  slot 8000+16
  00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00
  raw: 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00
CMD_READ_MEM        seq 10   ok       7.4 ms  slot A000+16
  00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00
  raw: 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00
CMD_READ_MEM        seq 11   ok      10.5 ms  slot C000+16
  00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00
  raw: 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00
CMD_READ_MEM        seq 12   ok       7.4 ms  slot E000+16
  00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00
  raw: 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00
CMD_GET_TBBLUE_REG  seq 13   ok       8.4 ms  NR 0x00
  NR 0x00 = 0x0A
  raw: 0A
CMD_GET_TBBLUE_REG  seq 14   ok       6.3 ms  NR 0x01
  NR 0x01 = 0x32
  raw: 32
CMD_GET_TBBLUE_REG  seq 15   ok       7.4 ms  NR 0x50
  NR 0x50 = 0xFF
  raw: FF
CMD_GET_TBBLUE_REG  seq  1   ok       6.3 ms  NR 0x51
  NR 0x51 = 0xFF
  raw: FF
CMD_GET_TBBLUE_REG  seq  2   ok       6.3 ms  NR 0x52
  NR 0x52 = 0x0A
  raw: 0A
CMD_GET_TBBLUE_REG  seq  3   ok       6.3 ms  NR 0x53
  NR 0x53 = 0x0B
  raw: 0B
CMD_GET_TBBLUE_REG  seq  4   ok       6.3 ms  NR 0x54
  NR 0x54 = 0x04
  raw: 04
CMD_GET_TBBLUE_REG  seq  5   ok       6.3 ms  NR 0x55
  NR 0x55 = 0x05
  raw: 05
CMD_GET_TBBLUE_REG  seq  6   ok       6.3 ms  NR 0x56
  NR 0x56 = 0x00
  raw: 00
CMD_GET_TBBLUE_REG  seq  7   ok       6.3 ms  NR 0x57
  NR 0x57 = 0x5E
  raw: 5E
CMD_GET_TBBLUE_REG  seq  8   ok       6.3 ms  NR 0x0E
  NR 0x0E = 0x01
  raw: 01
CMD_GET_TBBLUE_REG  seq  9   ok       6.3 ms  NR 0x0F
  NR 0x0F = 0x02
  raw: 02
CMD_CLOSE           seq 10   ok       6.3 ms
summary: 25 commands, 0 failed; round trip min 6.3 / median 7.4 / max 26.4 ms
```

`remote_target_probe --scenario dezogif`, runs S1, S2, S3:

```
--- S1: remote_target_probe --scenario dezogif --work-dir <scratch> tcp:<next-ip>:11000
remote_target_probe: tcp:<next-ip>:11000 scenario dezogif
RTP connect ok  81.7 ms  "dezogif v2.2.1" DZRP 2.1.0 profile dezogif_ng
RTP no-debuggee ok  0.0 ms  Run, InstructionStep, RunToCursor absent ("no program loaded: upload one"), Watchpoints, PhysicalMemory, SpriteData, Rewind, CycleExact absent with reasons, no Core, run() Unsupported
RTP slots-at-connect ok  12.6 ms  0:ROM 1:ROM 2:0A 3:0B 4:04 5:05 6:00 7:01, NR 0x57 = 01
RTP upload ok  1012.4 ms  2 pages, no warning, Run/InstructionStep/RunToCursor present, entry PC 8000 SP A000 IY 5C3A AF 0044 I 09
RTP breakpoint ok  372.0 ms  stopped at 8005, A=1 B=0, the program's own bytes at 8005
RTP continue-from-breakpoint ok  479.7 ms  one stop at 8005 again, A=2 B=1 (the step-off ran one whole loop)
RTP step-into-call ok  287.2 ms  PC 8010, SP 9FFE, return address 8008
RTP step-into ok  295.5 ms  PC 8011, HL 9001
RTP step-out ok  6875.4 ms  PC 8008, SP A000, B=2
RTP step-into-jr ok  298.5 ms  PC 8001
RTP step-over-onto-breakpoint ok  697.1 ms  8001 -> 8004 -> 8005 (a Step stop, not the breakpoint's), A=3
RTP step-over-call ok  488.7 ms  over the CALL at 8005 (bp1 at the PC) to 8008, B=3, SP A000
RTP run-to-cursor ok  348.2 ms  RunTo 8011, A=4 B=3 HL=9001
RTP edit-while-running ok  931.4 ms  one stop, Breakpoint at 8012, A == B, the original RET at 8012, no Paused for the absorbed pause, absorbed pause 84.0 ms
RTP pause-running ok  646.1 ms  one stop, reason User, PC 8010 in the program, A - B in {0,1}
RTP gate-unsupported ok  112.8 ms  CMD 24 Refused by the gate, nothing sent, the session Ready, PC unchanged
RTP gate-running ok  638.4 ms  CMD_GET_REGISTERS Refused while running, no stop for 300 ms, then Pause: one User stop
RTP disconnect ok  85.9 ms  facade detached, CMD_CLOSE sent
RTP reconnect ok  51.9 ms  same identity, Run absent (no program loaded: upload one), slots rewritten by CMD_INIT
remote_target_probe: scenario dezogif: 19 steps, 0 failed
remote_target_probe: timing: median step 348.2 ms, slowest step step-out 6875.4 ms, longest stop wait 342.5 ms (steps without resumed-after-disconnect, which waits 50 ms)
--- S2: remote_target_probe --scenario dezogif --work-dir <scratch> tcp:<next-ip>:11000
remote_target_probe: tcp:<next-ip>:11000 scenario dezogif
RTP connect ok  33.0 ms  "dezogif v2.2.1" DZRP 2.1.0 profile dezogif_ng
RTP no-debuggee ok  0.0 ms  Run, InstructionStep, RunToCursor absent ("no program loaded: upload one"), Watchpoints, PhysicalMemory, SpriteData, Rewind, CycleExact absent with reasons, no Core, run() Unsupported
RTP slots-at-connect ok  8.4 ms  0:ROM 1:ROM 2:0A 3:0B 4:04 5:05 6:00 7:01, NR 0x57 = 01
RTP upload ok  898.6 ms  2 pages, no warning, Run/InstructionStep/RunToCursor present, entry PC 8000 SP A000 IY 5C3A AF 0044 I 09
RTP breakpoint ok  349.4 ms  stopped at 8005, A=1 B=0, the program's own bytes at 8005
RTP continue-from-breakpoint ok  496.0 ms  one stop at 8005 again, A=2 B=1 (the step-off ran one whole loop)
RTP step-into-call ok  284.5 ms  PC 8010, SP 9FFE, return address 8008
RTP step-into ok  293.8 ms  PC 8011, HL 9001
RTP step-out ok  6507.1 ms  PC 8008, SP A000, B=2
RTP step-into-jr ok  300.3 ms  PC 8001
RTP step-over-onto-breakpoint ok  711.4 ms  8001 -> 8004 -> 8005 (a Step stop, not the breakpoint's), A=3
RTP step-over-call ok  495.0 ms  over the CALL at 8005 (bp1 at the PC) to 8008, B=3, SP A000
RTP run-to-cursor ok  360.4 ms  RunTo 8011, A=4 B=3 HL=9001
RTP edit-while-running ok  1016.3 ms  one stop, Breakpoint at 8012, A == B, the original RET at 8012, no Paused for the absorbed pause, absorbed pause 172.4 ms
RTP pause-running ok  621.5 ms  one stop, reason User, PC 8008 in the program, A - B in {0,1}
RTP gate-unsupported ok  119.4 ms  CMD 24 Refused by the gate, nothing sent, the session Ready, PC unchanged
RTP gate-running ok  652.3 ms  CMD_GET_REGISTERS Refused while running, no stop for 300 ms, then Pause: one User stop
RTP disconnect ok  76.2 ms  facade detached, CMD_CLOSE sent
RTP reconnect ok  52.8 ms  same identity, Run absent (no program loaded: upload one), slots rewritten by CMD_INIT
remote_target_probe: scenario dezogif: 19 steps, 0 failed
remote_target_probe: timing: median step 349.4 ms, slowest step step-out 6507.1 ms, longest stop wait 333.3 ms (steps without resumed-after-disconnect, which waits 50 ms)
--- S3: remote_target_probe --scenario dezogif --work-dir <scratch> tcp:<next-ip>:11000
remote_target_probe: tcp:<next-ip>:11000 scenario dezogif
RTP connect ok  36.3 ms  "dezogif v2.2.1" DZRP 2.1.0 profile dezogif_ng
RTP no-debuggee ok  0.0 ms  Run, InstructionStep, RunToCursor absent ("no program loaded: upload one"), Watchpoints, PhysicalMemory, SpriteData, Rewind, CycleExact absent with reasons, no Core, run() Unsupported
RTP slots-at-connect ok  7.5 ms  0:ROM 1:ROM 2:0A 3:0B 4:04 5:05 6:00 7:01, NR 0x57 = 01
RTP upload ok  923.2 ms  2 pages, no warning, Run/InstructionStep/RunToCursor present, entry PC 8000 SP A000 IY 5C3A AF 0044 I 09
RTP breakpoint ok  361.6 ms  stopped at 8005, A=1 B=0, the program's own bytes at 8005
RTP continue-from-breakpoint ok  496.1 ms  one stop at 8005 again, A=2 B=1 (the step-off ran one whole loop)
RTP step-into-call ok  286.7 ms  PC 8010, SP 9FFE, return address 8008
RTP step-into ok  283.5 ms  PC 8011, HL 9001
RTP step-out ok  6486.3 ms  PC 8008, SP A000, B=2
RTP step-into-jr ok  285.6 ms  PC 8001
RTP step-over-onto-breakpoint ok  719.2 ms  8001 -> 8004 -> 8005 (a Step stop, not the breakpoint's), A=3
RTP step-over-call ok  493.6 ms  over the CALL at 8005 (bp1 at the PC) to 8008, B=3, SP A000
RTP run-to-cursor ok  353.6 ms  RunTo 8011, A=4 B=3 HL=9001
RTP edit-while-running ok  889.2 ms  one stop, Breakpoint at 8012, A == B, the original RET at 8012, no Paused for the absorbed pause, absorbed pause 37.0 ms
RTP pause-running ok  525.8 ms  one stop, reason User, PC 8001 in the program, A - B in {0,1}
RTP gate-unsupported ok  107.5 ms  CMD 24 Refused by the gate, nothing sent, the session Ready, PC unchanged
RTP gate-running ok  533.9 ms  CMD_GET_REGISTERS Refused while running, no stop for 300 ms, then Pause: one User stop
RTP disconnect ok  81.2 ms  facade detached, CMD_CLOSE sent
RTP reconnect ok  51.8 ms  same identity, Run absent (no program loaded: upload one), slots rewritten by CMD_INIT
remote_target_probe: scenario dezogif: 19 steps, 0 failed
remote_target_probe: timing: median step 353.6 ms, slowest step step-out 6486.3 ms, longest stop wait 339.7 ms (steps without resumed-after-disconnect, which waits 50 ms)
```

`remote_target_probe --scenario dezogif-source`, runs C1, C2, C3:

```
--- C1: remote_target_probe --scenario dezogif-source --program <scratch>/cvars/prog.nex tcp:<next-ip>:11000
remote_target_probe: tcp:<next-ip>:11000 scenario dezogif-source
RTP connect ok  33.1 ms  "dezogif v2.2.1" DZRP 2.1.0 profile dezogif_ng
RTP no-debuggee ok  0.0 ms  Run, InstructionStep, RunToCursor absent ("no program loaded: upload one"), Watchpoints, PhysicalMemory, SpriteData, Rewind, CycleExact absent with reasons, no Core, run() Unsupported
RTP upload-program ok  5456.2 ms  2 pages, 16384 bytes of 1 bank(s) read back equal (RAW CMD_READ_MEM), upload 1234.8 ms (13.0 KB/s), PC 8000 SP FF58
RTP sidecars ok  4.3 ms  255 source ranges, 40 symbols, attached
RTP line-bp ok  0.0 ms  vars.c:41
RTP run-to-line ok  272.4 ms  PC 8D3E (vars.c:41)
RTP call-stack ok  194.0 ms  CALL 8032->8D54 @FF56, CALL 8DD6->8CB9 @FF33
RTP c-frames ok  0.0 ms  sum fp FF31, main fp FF54 at line 56
RTP c-locals ok  0.1 ms  t 122, acc 345, b -5, k 120 'x'
RTP c-global ok  0.0 ms  g_int -5, main's big 100000
RTP c-write ok  266.1 ms  t = 7, read back
RTP step-out ok  487.7 ms  PC 8DD9 (after CALL 8DD6), SP FF35
RTP source-step ok  1525.8 ms  PC 8DE1
RTP condition ok  916.4 ms  one stop at 8D3E (vars.c:41), t 124 (the third call), 2 evaluations
RTP source-out ok  4977.6 ms  PC 8DD9
RTP source-into ok  4808.9 ms  PC 8DE1 -> 8D9D -> 8DAC -> 8CB9 (vars.c:29, inside sum)
RTP refresh ok  3696.7 ms  PC 8B64, step 272.0 ms, window reads 1576.9 ms, NextREG panel (256) 1841.5 ms
RTP register-write ok  51.9 ms  DE' 6FA3 -> CA06 read back by a raw CMD_GET_REGISTERS, restored
RTP ports-sprites ok  109.7 ms  port 0x253B after NR 0x0F = 02 (= CMD_GET_TBBLUE_REG), clip 0,255,0,191, 256 palette entries, 256 of them the reset (identity) value
RTP disconnect ok  86.1 ms  facade detached, CMD_CLOSE sent
remote_target_probe: scenario dezogif-source: 20 steps, 0 failed
remote_target_probe: timing: median step 194.0 ms, slowest step upload-program 5456.2 ms, longest stop wait 615.1 ms (steps without resumed-after-disconnect, which waits 50 ms)
--- C2: remote_target_probe --scenario dezogif-source --program <scratch>/cvars/prog.nex tcp:<next-ip>:11000
remote_target_probe: tcp:<next-ip>:11000 scenario dezogif-source
RTP connect ok  34.1 ms  "dezogif v2.2.1" DZRP 2.1.0 profile dezogif_ng
RTP no-debuggee ok  0.0 ms  Run, InstructionStep, RunToCursor absent ("no program loaded: upload one"), Watchpoints, PhysicalMemory, SpriteData, Rewind, CycleExact absent with reasons, no Core, run() Unsupported
RTP upload-program ok  8745.1 ms  2 pages, 16384 bytes of 1 bank(s) read back equal (RAW CMD_READ_MEM), upload 1103.7 ms (14.5 KB/s), PC 8000 SP FF58
RTP sidecars ok  4.7 ms  255 source ranges, 40 symbols, attached
RTP line-bp ok  0.0 ms  vars.c:41
RTP run-to-line ok  273.6 ms  PC 8D3E (vars.c:41)
RTP call-stack ok  194.4 ms  CALL 8032->8D54 @FF56, CALL 8DD6->8CB9 @FF33
RTP c-frames ok  0.0 ms  sum fp FF31, main fp FF54 at line 56
RTP c-locals ok  0.1 ms  t 122, acc 345, b -5, k 120 'x'
RTP c-global ok  0.0 ms  g_int -5, main's big 100000
RTP c-write ok  265.5 ms  t = 7, read back
RTP step-out ok  499.8 ms  PC 8DD9 (after CALL 8DD6), SP FF35
RTP source-step ok  1460.3 ms  PC 8DE1
RTP condition ok  818.1 ms  one stop at 8D3E (vars.c:41), t 124 (the third call), 2 evaluations
RTP source-out ok  4925.8 ms  PC 8DD9
RTP source-into ok  4803.1 ms  PC 8DE1 -> 8D9D -> 8DAC -> 8CB9 (vars.c:29, inside sum)
RTP refresh ok  3748.7 ms  PC 8B64, step 265.6 ms, window reads 1644.3 ms, NextREG panel (256) 1830.4 ms
RTP register-write ok  56.9 ms  DE' 6FA3 -> CA06 read back by a raw CMD_GET_REGISTERS, restored
RTP ports-sprites ok  102.2 ms  port 0x253B after NR 0x0F = 02 (= CMD_GET_TBBLUE_REG), clip 0,255,0,191, 256 palette entries, 256 of them the reset (identity) value
RTP disconnect ok  84.8 ms  facade detached, CMD_CLOSE sent
remote_target_probe: scenario dezogif-source: 20 steps, 0 failed
remote_target_probe: timing: median step 194.4 ms, slowest step upload-program 8745.1 ms, longest stop wait 549.2 ms (steps without resumed-after-disconnect, which waits 50 ms)
--- C3: remote_target_probe --scenario dezogif-source --program <scratch>/cvars/prog.nex tcp:<next-ip>:11000
remote_target_probe: tcp:<next-ip>:11000 scenario dezogif-source
RTP connect ok  29.9 ms  "dezogif v2.2.1" DZRP 2.1.0 profile dezogif_ng
RTP no-debuggee ok  0.0 ms  Run, InstructionStep, RunToCursor absent ("no program loaded: upload one"), Watchpoints, PhysicalMemory, SpriteData, Rewind, CycleExact absent with reasons, no Core, run() Unsupported
RTP upload-program ok  5156.8 ms  2 pages, 16384 bytes of 1 bank(s) read back equal (RAW CMD_READ_MEM), upload 1090.8 ms (14.7 KB/s), PC 8000 SP FF58
RTP sidecars ok  4.3 ms  255 source ranges, 40 symbols, attached
RTP line-bp ok  0.0 ms  vars.c:41
RTP run-to-line ok  267.6 ms  PC 8D3E (vars.c:41)
RTP call-stack ok  195.8 ms  CALL 8032->8D54 @FF56, CALL 8DD6->8CB9 @FF33
RTP c-frames ok  0.0 ms  sum fp FF31, main fp FF54 at line 56
RTP c-locals ok  0.1 ms  t 122, acc 345, b -5, k 120 'x'
RTP c-global ok  0.0 ms  g_int -5, main's big 100000
RTP c-write ok  263.8 ms  t = 7, read back
RTP step-out ok  491.4 ms  PC 8DD9 (after CALL 8DD6), SP FF35
RTP source-step ok  1442.9 ms  PC 8DE1
RTP condition ok  808.3 ms  one stop at 8D3E (vars.c:41), t 124 (the third call), 2 evaluations
RTP source-out ok  4916.1 ms  PC 8DD9
RTP source-into ok  4787.9 ms  PC 8DE1 -> 8D9D -> 8DAC -> 8CB9 (vars.c:29, inside sum)
RTP refresh ok  3764.3 ms  PC 8B64, step 278.6 ms, window reads 1647.0 ms, NextREG panel (256) 1832.4 ms
RTP register-write ok  63.3 ms  DE' 6FA3 -> CA06 read back by a raw CMD_GET_REGISTERS, restored
RTP ports-sprites ok  112.8 ms  port 0x253B after NR 0x0F = 02 (= CMD_GET_TBBLUE_REG), clip 0,255,0,191, 256 palette entries, 256 of them the reset (identity) value
RTP disconnect ok  87.8 ms  facade detached, CMD_CLOSE sent
remote_target_probe: scenario dezogif-source: 20 steps, 0 failed
remote_target_probe: timing: median step 195.8 ms, slowest step upload-program 5156.8 ms, longest stop wait 539.7 ms (steps without resumed-after-disconnect, which waits 50 ms)
```

`dzrp_client_probe --window W --burst 32`:

```
--- B1_1: dzrp_client_probe --window 1 --burst 32 tcp:<next-ip>:11000
dzrp_client_probe: tcp:<next-ip>:11000
connect                      ok                42.2 ms
CMD_INIT            seq  1   ok      26.4 ms  reply 00 02 01 00 04 64 65 7A 6F 67 69 66 ...
  remote "dezogif v2.2.1"  DZRP 2.1.0  machine 4 (ZXNEXT)  profile dezogif_ng  window 1
burst 32 window 1: 32 replies, equal to the window-1 reads: yes, 1-burst 1134.0 ms (35.44 ms per command), window-1 1127.1 ms
summary: 24 commands, 0 failed; round trip min 5.3 / median 7.4 / max 26.4 ms
--- B1_2: dzrp_client_probe --window 1 --burst 32 tcp:<next-ip>:11000
dzrp_client_probe: tcp:<next-ip>:11000
connect                      ok                 5.4 ms
CMD_INIT            seq  1   ok      26.4 ms  reply 00 02 01 00 04 64 65 7A 6F 67 69 66 ...
  remote "dezogif v2.2.1"  DZRP 2.1.0  machine 4 (ZXNEXT)  profile dezogif_ng  window 1
burst 32 window 1: 32 replies, equal to the window-1 reads: yes, 1-burst 1185.1 ms (37.03 ms per command), window-1 1194.3 ms
summary: 24 commands, 0 failed; round trip min 6.3 / median 7.4 / max 26.4 ms
--- B1_3: dzrp_client_probe --window 1 --burst 32 tcp:<next-ip>:11000
dzrp_client_probe: tcp:<next-ip>:11000
connect                      ok                 5.4 ms
CMD_INIT            seq  1   ok      25.3 ms  reply 00 02 01 00 04 64 65 7A 6F 67 69 66 ...
  remote "dezogif v2.2.1"  DZRP 2.1.0  machine 4 (ZXNEXT)  profile dezogif_ng  window 1
burst 32 window 1: 32 replies, equal to the window-1 reads: yes, 1-burst 1141.9 ms (35.69 ms per command), window-1 1165.0 ms
summary: 24 commands, 0 failed; round trip min 6.3 / median 7.4 / max 25.3 ms
--- B2_1: dzrp_client_probe --window 2 --burst 32 tcp:<next-ip>:11000
[15:00:55.860] [debugger] [error] dzrp client: refused to send CMD_CLOSE (2) to dezogif_ng: the session is not ready - a client bug
dzrp_client_probe: tcp:<next-ip>:11000
connect                      ok                 5.4 ms
CMD_INIT            seq  1   ok      25.3 ms  reply 00 02 01 00 04 64 65 7A 6F 67 69 66 ...
  remote "dezogif v2.2.1"  DZRP 2.1.0  machine 4 (ZXNEXT)  profile dezogif_ng  window 2
burst 32 window 2: 32 replies, equal to the window-1 reads: no (command 1 timeout), 2-burst 2001.2 ms (62.54 ms per command), window-1 1141.9 ms
CMD_CLOSE           not ready
summary: 24 commands, 2 failed; round trip min 6.3 / median 7.4 / max 25.3 ms
```

After the fixes (2.4a), `remote_target_probe --scenario dezogif` S1 to S3:

```
remote_target_probe: tcp:<next-ip>:11000 scenario dezogif
RTP connect ok  74.1 ms  "dezogif v2.2.1" DZRP 2.1.0 profile dezogif_ng
RTP no-debuggee ok  0.0 ms  Run, InstructionStep, RunToCursor absent ("no program loaded: upload one"), Watchpoints, PhysicalMemory, SpriteData, Rewind, CycleExact absent with reasons, no Core, run() Unsupported
RTP slots-at-connect ok  7.4 ms  0:ROM 1:ROM 2:0A 3:0B 4:04 5:05 6:00 7:01, NR 0x57 = 01
RTP upload ok  748.6 ms  2 pages, no warning, Run/InstructionStep/RunToCursor present, entry PC 8000 SP A000 IY 5C3A AF 0044 I 09
RTP breakpoint ok  356.8 ms  stopped at 8005, A=1 B=0, the program's own bytes at 8005
RTP continue-from-breakpoint ok  498.4 ms  one stop at 8005 again, A=2 B=1 (the step-off ran one whole loop)
RTP step-into-call ok  289.4 ms  PC 8010, SP 9FFE, return address 8008
RTP step-into ok  448.3 ms  PC 8011, HL 9001
RTP step-out ok  540.8 ms  PC 8008, SP A000, B=2
RTP step-into-jr ok  362.4 ms  PC 8001
RTP step-over-onto-breakpoint ok  838.3 ms  8001 -> 8004 -> 8005 (a Step stop, not the breakpoint's), A=3
RTP step-over-call ok  492.7 ms  over the CALL at 8005 (bp1 at the PC) to 8008, B=3, SP A000
RTP run-to-cursor ok  347.9 ms  RunTo 8011, A=4 B=3 HL=9001
RTP edit-while-running ok  937.3 ms  one stop, Breakpoint at 8012, A == B, the original RET at 8012, no Paused for the absorbed pause, absorbed pause 90.7 ms
RTP pause-running ok  633.9 ms  one stop, reason User, PC 8010 in the program, A - B in {0,1}
RTP gate-unsupported ok  119.4 ms  CMD 24 Refused by the gate, nothing sent, the session Ready, PC unchanged
RTP gate-running ok  649.5 ms  CMD_GET_REGISTERS Refused while running, no stop for 300 ms, then Pause: one User stop
RTP disconnect ok  0.2 ms  facade detached, CMD_CLOSE sent
RTP reconnect ok  52.2 ms  same identity, Run absent (no program loaded: upload one), slots rewritten by CMD_INIT
remote_target_probe: scenario dezogif: 19 steps, 0 failed
remote_target_probe: timing: median step 362.4 ms, slowest step edit-while-running 937.3 ms, longest stop wait 423.6 ms (steps without resumed-after-disconnect, which waits 50 ms)
remote_target_probe: tcp:<next-ip>:11000 scenario dezogif
RTP connect ok  29.9 ms  "dezogif v2.2.1" DZRP 2.1.0 profile dezogif_ng
RTP no-debuggee ok  0.0 ms  Run, InstructionStep, RunToCursor absent ("no program loaded: upload one"), Watchpoints, PhysicalMemory, SpriteData, Rewind, CycleExact absent with reasons, no Core, run() Unsupported
RTP slots-at-connect ok  7.4 ms  0:ROM 1:ROM 2:0A 3:0B 4:04 5:05 6:00 7:01, NR 0x57 = 01
RTP upload ok  742.4 ms  2 pages, no warning, Run/InstructionStep/RunToCursor present, entry PC 8000 SP A000 IY 5C3A AF 0044 I 09
RTP breakpoint ok  363.8 ms  stopped at 8005, A=1 B=0, the program's own bytes at 8005
RTP continue-from-breakpoint ok  509.8 ms  one stop at 8005 again, A=2 B=1 (the step-off ran one whole loop)
RTP step-into-call ok  298.0 ms  PC 8010, SP 9FFE, return address 8008
RTP step-into ok  291.4 ms  PC 8011, HL 9001
RTP step-out ok  412.7 ms  PC 8008, SP A000, B=2
RTP step-into-jr ok  283.1 ms  PC 8001
RTP step-over-onto-breakpoint ok  703.4 ms  8001 -> 8004 -> 8005 (a Step stop, not the breakpoint's), A=3
RTP step-over-call ok  489.0 ms  over the CALL at 8005 (bp1 at the PC) to 8008, B=3, SP A000
RTP run-to-cursor ok  345.6 ms  RunTo 8011, A=4 B=3 HL=9001
RTP edit-while-running ok  876.8 ms  one stop, Breakpoint at 8012, A == B, the original RET at 8012, no Paused for the absorbed pause, absorbed pause 33.8 ms
RTP pause-running ok  573.1 ms  one stop, reason User, PC 8001 in the program, A - B in {0,1}
RTP gate-unsupported ok  115.5 ms  CMD 24 Refused by the gate, nothing sent, the session Ready, PC unchanged
RTP gate-running ok  569.8 ms  CMD_GET_REGISTERS Refused while running, no stop for 300 ms, then Pause: one User stop
RTP disconnect ok  0.1 ms  facade detached, CMD_CLOSE sent
RTP reconnect ok  181.9 ms  same identity, Run absent (no program loaded: upload one), slots rewritten by CMD_INIT
remote_target_probe: scenario dezogif: 19 steps, 0 failed
remote_target_probe: timing: median step 345.6 ms, slowest step edit-while-running 876.8 ms, longest stop wait 334.6 ms (steps without resumed-after-disconnect, which waits 50 ms)
remote_target_probe: tcp:<next-ip>:11000 scenario dezogif
RTP connect ok  30.9 ms  "dezogif v2.2.1" DZRP 2.1.0 profile dezogif_ng
RTP no-debuggee ok  0.0 ms  Run, InstructionStep, RunToCursor absent ("no program loaded: upload one"), Watchpoints, PhysicalMemory, SpriteData, Rewind, CycleExact absent with reasons, no Core, run() Unsupported
RTP slots-at-connect ok  7.4 ms  0:ROM 1:ROM 2:0A 3:0B 4:04 5:05 6:00 7:01, NR 0x57 = 01
RTP upload ok  1297.6 ms  2 pages, no warning, Run/InstructionStep/RunToCursor present, entry PC 8000 SP A000 IY 5C3A AF 0044 I 09
RTP breakpoint ok  499.0 ms  stopped at 8005, A=1 B=0, the program's own bytes at 8005
RTP continue-from-breakpoint ok  809.2 ms  one stop at 8005 again, A=2 B=1 (the step-off ran one whole loop)
RTP step-into-call ok  458.2 ms  PC 8010, SP 9FFE, return address 8008
RTP step-into ok  434.2 ms  PC 8011, HL 9001
RTP step-out ok  639.2 ms  PC 8008, SP A000, B=2
RTP step-into-jr ok  447.5 ms  PC 8001
RTP step-over-onto-breakpoint ok  1062.9 ms  8001 -> 8004 -> 8005 (a Step stop, not the breakpoint's), A=3
RTP step-over-call ok  715.9 ms  over the CALL at 8005 (bp1 at the PC) to 8008, B=3, SP A000
RTP run-to-cursor ok  359.9 ms  RunTo 8011, A=4 B=3 HL=9001
RTP edit-while-running ok  879.9 ms  one stop, Breakpoint at 8012, A == B, the original RET at 8012, no Paused for the absorbed pause, absorbed pause 42.2 ms
RTP pause-running ok  546.1 ms  one stop, reason User, PC 8011 in the program, A - B in {0,1}
RTP gate-unsupported ok  118.5 ms  CMD 24 Refused by the gate, nothing sent, the session Ready, PC unchanged
RTP gate-running ok  542.1 ms  CMD_GET_REGISTERS Refused while running, no stop for 300 ms, then Pause: one User stop
RTP disconnect ok  0.2 ms  facade detached, CMD_CLOSE sent
RTP reconnect ok  54.3 ms  same identity, Run absent (no program loaded: upload one), slots rewritten by CMD_INIT
remote_target_probe: scenario dezogif: 19 steps, 0 failed
remote_target_probe: timing: median step 458.2 ms, slowest step upload 1297.6 ms, longest stop wait 471.6 ms (steps without resumed-after-disconnect, which waits 50 ms)
```

`remote_target_probe --scenario dezogif-source` C1 to C3:

```
remote_target_probe: tcp:<next-ip>:11000 scenario dezogif-source
RTP connect ok  63.9 ms  "dezogif v2.2.1" DZRP 2.1.0 profile dezogif_ng
RTP no-debuggee ok  0.0 ms  Run, InstructionStep, RunToCursor absent ("no program loaded: upload one"), Watchpoints, PhysicalMemory, SpriteData, Rewind, CycleExact absent with reasons, no Core, run() Unsupported
RTP upload-program ok  5242.9 ms  2 pages, 16384 bytes of 1 bank(s) read back equal (RAW CMD_READ_MEM), upload 917.1 ms (17.4 KB/s), PC 8000 SP FF58
RTP sidecars ok  4.5 ms  255 source ranges, 40 symbols, attached
RTP line-bp ok  0.0 ms  vars.c:41
RTP run-to-line ok  283.6 ms  PC 8D3E (vars.c:41)
RTP call-stack ok  192.6 ms  CALL 8032->8D54 @FF56, CALL 8DD6->8CB9 @FF33
RTP c-frames ok  0.0 ms  sum fp FF31, main fp FF54 at line 56
RTP c-locals ok  0.1 ms  t 122, acc 345, b -5, k 120 'x'
RTP c-global ok  0.0 ms  g_int -5, main's big 100000
RTP c-write ok  263.2 ms  t = 7, read back
RTP step-out ok  441.5 ms  PC 8DD9 (after CALL 8DD6), SP FF35
RTP source-step ok  1470.3 ms  PC 8DE1
RTP condition ok  818.3 ms  one stop at 8D3E (vars.c:41), t 124 (the third call), 2 evaluations
RTP source-out ok  4967.2 ms  PC 8DD9
RTP source-into ok  4869.4 ms  PC 8DE1 -> 8D9D -> 8DAC -> 8CB9 (vars.c:29, inside sum)
RTP refresh ok  2388.2 ms  PC 8B64, step 281.0 ms, window reads 234.4 ms, NextREG panel (256) 1859.0 ms
RTP register-write ok  62.3 ms  DE' 6FA3 -> CA06 read back by a raw CMD_GET_REGISTERS, restored
RTP ports-sprites ok  127.6 ms  port 0x253B after NR 0x0F = 02 (= CMD_GET_TBBLUE_REG), clip 0,255,0,191, 256 palette entries, 256 of them the reset (identity) value
RTP disconnect ok  0.3 ms  facade detached, CMD_CLOSE sent
remote_target_probe: scenario dezogif-source: 20 steps, 0 failed
remote_target_probe: timing: median step 192.6 ms, slowest step upload-program 5242.9 ms, longest stop wait 545.2 ms (steps without resumed-after-disconnect, which waits 50 ms)
remote_target_probe: tcp:<next-ip>:11000 scenario dezogif-source
RTP connect ok  31.0 ms  "dezogif v2.2.1" DZRP 2.1.0 profile dezogif_ng
RTP no-debuggee ok  0.0 ms  Run, InstructionStep, RunToCursor absent ("no program loaded: upload one"), Watchpoints, PhysicalMemory, SpriteData, Rewind, CycleExact absent with reasons, no Core, run() Unsupported
RTP upload-program ok  5007.1 ms  2 pages, 16384 bytes of 1 bank(s) read back equal (RAW CMD_READ_MEM), upload 919.6 ms (17.4 KB/s), PC 8000 SP FF58
RTP sidecars ok  4.4 ms  255 source ranges, 40 symbols, attached
RTP line-bp ok  0.0 ms  vars.c:41
RTP run-to-line ok  276.5 ms  PC 8D3E (vars.c:41)
RTP call-stack ok  190.8 ms  CALL 8032->8D54 @FF56, CALL 8DD6->8CB9 @FF33
RTP c-frames ok  0.0 ms  sum fp FF31, main fp FF54 at line 56
RTP c-locals ok  0.1 ms  t 122, acc 345, b -5, k 120 'x'
RTP c-global ok  0.0 ms  g_int -5, main's big 100000
RTP c-write ok  272.2 ms  t = 7, read back
RTP step-out ok  429.1 ms  PC 8DD9 (after CALL 8DD6), SP FF35
RTP source-step ok  1451.2 ms  PC 8DE1
RTP condition ok  850.0 ms  one stop at 8D3E (vars.c:41), t 124 (the third call), 2 evaluations
RTP source-out ok  5060.6 ms  PC 8DD9
RTP source-into ok  4805.3 ms  PC 8DE1 -> 8D9D -> 8DAC -> 8CB9 (vars.c:29, inside sum)
RTP refresh ok  2392.5 ms  PC 8B64, step 274.4 ms, window reads 245.7 ms, NextREG panel (256) 1861.9 ms
RTP register-write ok  50.8 ms  DE' 6FA3 -> CA06 read back by a raw CMD_GET_REGISTERS, restored
RTP ports-sprites ok  110.9 ms  port 0x253B after NR 0x0F = 02 (= CMD_GET_TBBLUE_REG), clip 0,255,0,191, 256 palette entries, 256 of them the reset (identity) value
RTP disconnect ok  0.3 ms  facade detached, CMD_CLOSE sent
remote_target_probe: scenario dezogif-source: 20 steps, 0 failed
remote_target_probe: timing: median step 190.8 ms, slowest step source-out 5060.6 ms, longest stop wait 582.8 ms (steps without resumed-after-disconnect, which waits 50 ms)
remote_target_probe: tcp:<next-ip>:11000 scenario dezogif-source
RTP connect ok  36.2 ms  "dezogif v2.2.1" DZRP 2.1.0 profile dezogif_ng
RTP no-debuggee ok  0.0 ms  Run, InstructionStep, RunToCursor absent ("no program loaded: upload one"), Watchpoints, PhysicalMemory, SpriteData, Rewind, CycleExact absent with reasons, no Core, run() Unsupported
RTP upload-program ok  5082.3 ms  2 pages, 16384 bytes of 1 bank(s) read back equal (RAW CMD_READ_MEM), upload 936.0 ms (17.1 KB/s), PC 8000 SP FF58
RTP sidecars ok  6.0 ms  255 source ranges, 40 symbols, attached
RTP line-bp ok  0.0 ms  vars.c:41
RTP run-to-line ok  273.8 ms  PC 8D3E (vars.c:41)
RTP call-stack ok  192.0 ms  CALL 8032->8D54 @FF56, CALL 8DD6->8CB9 @FF33
RTP c-frames ok  0.0 ms  sum fp FF31, main fp FF54 at line 56
RTP c-locals ok  0.1 ms  t 122, acc 345, b -5, k 120 'x'
RTP c-global ok  0.0 ms  g_int -5, main's big 100000
RTP c-write ok  261.2 ms  t = 7, read back
RTP step-out ok  445.0 ms  PC 8DD9 (after CALL 8DD6), SP FF35
RTP source-step ok  1462.0 ms  PC 8DE1
RTP condition ok  814.4 ms  one stop at 8D3E (vars.c:41), t 124 (the third call), 2 evaluations
RTP source-out ok  4937.5 ms  PC 8DD9
RTP source-into ok  4783.0 ms  PC 8DE1 -> 8D9D -> 8DAC -> 8CB9 (vars.c:29, inside sum)
RTP refresh ok  2394.8 ms  PC 8B64, step 274.5 ms, window reads 244.5 ms, NextREG panel (256) 1866.3 ms
RTP register-write ok  74.1 ms  DE' 6FA3 -> CA06 read back by a raw CMD_GET_REGISTERS, restored
RTP ports-sprites ok  127.2 ms  port 0x253B after NR 0x0F = 02 (= CMD_GET_TBBLUE_REG), clip 0,255,0,191, 256 palette entries, 256 of them the reset (identity) value
RTP disconnect ok  0.4 ms  facade detached, CMD_CLOSE sent
remote_target_probe: scenario dezogif-source: 20 steps, 0 failed
remote_target_probe: timing: median step 192.0 ms, slowest step upload-program 5082.3 ms, longest stop wait 544.9 ms (steps without resumed-after-disconnect, which waits 50 ms)
```

### 2.10 Source-line steps on a real Next, per stage (2026-12-01)

The same KS2 (dezogif_ng build 00.27, WiFi, `<next-ip>` port 11000), the probe's `dezogif-source` scenario (z88dk's `sccz80-cvars`) and `dezogif`
(S), medians of 3 runs, host load 0.6-1.4 at the start of each run. A source verb is timed with the window's own reads after it (registers,
the code under PC, the stack, the slots, the call stack, the C frames): "user-visible = verb + window". Raw logs and wire logs stay in the
run directory (`gh591-ks2/`); nothing here was written to the Next but its RAM and registers. The "before" column is the table of the previous
section (2026-11-30, 19:00); the stage columns are this session.

| Verb (cvars) | Before (2.4a) | Stage 2 only (ack off) | Stages 1 + 2 (ack on) | Stages 1-3 (the leg proof) |
|---|---|---|---|---|
| source Over 8DD9 -> 8DE1 (verb + window) | 1470 ms, 4 legs | 1148 ms, 4 legs | 504 ms | **230 ms**, 1 leg (verb 159 + window 70) |
| source Out 8D3E -> 8DD9 | 4967 ms, 17 legs | 3496 ms, 17 legs | 1509 ms | **194 ms**, 1 leg (verb 146 + window 46; 299 ms with 2 legs before the frame proof) |
| source Into x4, landing 1 (8DE1) | about 1000 ms | 995 ms | 442 ms | **173 ms** |
| source Into, landing 2 (8D9D) | | 332 ms | 137 ms | **138 ms** |
| source Into, landing 3 (8DAC) | | 409 ms | 170 ms | **166 ms** |
| source Into, landing 4 (8CB9, into sum) | | 2186 ms | 1123 ms | **489 ms** (verb 239 + window 250: a new function) |
| instruction Step Out, no frame (S) | 541 ms | 361 ms | 163 ms | 156 ms |
| upload of the 2-page program (S) | 920 ms | 758 ms | | 641 ms |

**The stage 1 A/B** (four arms, three runs each, run 1 with a wire log; `A/` in the run directory): the wait from `CMD_CONTINUE` to the stop notice
is 55.9 ms with the host's delayed ACK and **15.8 ms** with `TCP_QUICKACK` (median of 44); a 256-byte `CMD_READ_MEM` 63.2 -> **23.2 ms** (154
reads), 512 bytes 79.1 -> 41.0 ms; a 240-byte read, which the earlier model called one chunk of about 17 ms, is 61 ms without the knob (a raw
`dzrp_client_probe --read` of 10 repeats: 61.3 / 63.5 / 80.2 ms for 240 / 256 / 512 bytes without, 24.2 / 23.2 / 38.5 ms with). So the wait
was the host's delayed ACK holding back the module's send-complete event, not a 16-byte tail of a 256-byte line. The decision rule (the knob is
kept iff the wait is under 35 ms and the 256-byte read under 45 ms with it on) holds. Fetching a line as 240 + 16 bytes is slower than one request with
the knob on (the verbs of the on/on arm 520 / 1640 / 2250 ms against 430 / 1440 / 1860 ms), so that code was removed.

**What changed per leg** (code reading plus the wire logs): a leg after the first fix was `CMD_SET_BREAKPOINTS`, `CMD_CONTINUE` and its stop (56 -> 16 ms),
`CMD_GET_REGISTERS`, the verify (no read for the patch the stop ran into, one exact read for each run of the others), `CMD_RESTORE_MEM`, and the
PC window line (the verify no longer fetches it first). With the proof a source step is 1 to 2 legs instead of 4 to 17 (the emulated rig's
census, `RSDZ-*` rows: cvars Over 4 -> 1 `CMD_CONTINUE`, Out 17 -> 2, then 1 with the frame proof, Into 4 + 1 + 1 + 10 -> 1 + 1 + 1 + 2, and Over of line 56, five `PUSH` and
four `CALL`, 108 -> 1).

**The NextREG panel.** The window's refresh at a stop read all 256 NextREGs whichever tab was on show (the emulated census: `CMD_GET_TBBLUE_REG`
x 256 and 67 `CMD_READ_MEM` at a connect; 1 read after the change): about 1.9 s of every stop that the window showed on the KS2. A panel
that is not on show is no longer refreshed (it refreshes when its tab comes to the front, `RTD-COST-03`); the probe's `refresh` step still reads the
256 on purpose (1.9 s).

**The NextREG panel after L6.** The panel reads only the rows on screen (and the rows that scroll into view). On the KS2 a NextREG read is 7.4 ms
(25 reads in one session: 185 ms, `E/nr25.out`; the 10 fixed reads of the probe excluded), against 1.9 s for 256: with the tab in front a step pays about
0.2 s more, not 1.9 s. `RTD-COST-03` and `-04` pin it on the emulated rig (the rows on screen, with the stub's values; scrolling reads the new rows).

**Paging.** A routine, or a statement, that can change the mapping (any OUT, NEXTREG $50-$57/$8E/$8F) is not run through: the proof refuses it and the step goes
leg by leg as before. The cost shows in sdcc's banked calls (`banked_call` pages with OUT): the RSDZ-15/16 steps went back from 14/22 legs to 22/24 for the Over.

**State left.** Every run ended with its own disconnect (`CMD_CLOSE`); the last was the `dezogif` scenario, so the stub is stopped and idle with that scenario's two-page
program in RAM, the probe's NextREG select latch on 0x0F and DE' restored, as in 2.8. Nothing was written to the SD card.

**What is met.** 0.5 s is met by every verb (the slowest, Step Into a new function, 0.49 s). 0.25 s is met by Step Over (0.23 s), Step Out
(0.19 s, one leg to the word at the frame's slot once the rest of the frame is proved) and the Step Into landings that stay in a function
(0.14-0.17 s). **Missed: Step Into a new function (0.49 s)**: its verb is two legs (a stop at the CALL, then the single step into the callee:
a callee with source lines of its own is a stop the step must make, so the proof is refused for Into) and its window spends 250 ms on the
call stack and the C frames of a function the window has not seen. Below 0.25 s there needs a stub change (a longer chunk, or the send-complete
handshake), which this work does not touch.

## 3. Remote jnext over loopback (R2.8)

What the debugger's own remote stack costs against another jnext, on one host over TCP loopback.
`remote_target_probe --scenario jnext` (17 steps: connect, inspection, a breakpoint, five kinds of
step, run to cursor, a condition, a watchpoint, run and pause, disconnect, reconnect) printed its
timing line in `remote-jnext-func`. The target is `jnext --headless --dzrp-port 0` (48K, running
at full speed until the probe connects). Host: a remote-run worker container, 12 CPUs, the
1-minute load from the harness's own line; the figures are the row's three consecutive runs.

| Run | Load at start / end | Median step | Slowest step | Longest stop wait |
|---|---|---|---|---|
| 1 | 7.07 / 4.10 | 6.6 ms | connect, 50.0 ms | 12.1 ms |
| 2 | 10.90 / 6.36 | 5.8 ms | condition, 15.0 ms | 11.8 ms |
| 3 | 9.00 / 5.24 | 6.0 ms | condition, 15.0 ms | 11.8 ms |

Median of the three runs: a step (a CMD_CONTINUE with its temporaries, the stop, the registers and the
memory around PC and SP read back) takes about 6 ms; the slowest verb is a condition that is false
twice before it is true (two auto-continues and three stops, 15 ms). The connect to a target that is
running takes about one tick of that target's own loop (50 ms; a paused target answers at once). The
longest wait for a stop was 12 ms. `resumed-after-disconnect` waits 50 ms or more on purpose and is
left out of these figures.

This answers the plan's section 12 risk for a headless target: a stop refresh and a step are one
round trip, far inside one 20 ms Qt tick. A figure, not a gate. A Qt jnext as the target (its DZRP server is pumped once per tick, so a step is expected to cost one to two ticks)
is NOT measured, deliberately: a wall-time figure taken on a loaded, shared host would mislead.

### 3.1 The `source` scenario (R3.6)

`remote_target_probe --scenario source --program prog.nex tcp:HOST:PORT` (12 steps: connect, sidecars with the build verified, a line
breakpoint, run to the line, the call stack, the C frames, locals and globals, a write, Step Out, a source Step Over, disconnect) drives
the C side of a z88dk program (test/fixtures/z88dk/master/sccz80-cvars) held at its NEX entry by `jnext --headless --no-sdcard
--machine next --debugger --load prog.nex --dzrp-port 0`. `remote-jnext-func` runs it over TCP after the `jnext` scenario;
`RTPS-01..03` run it in-process against a known answer.

## 4. The same stub, build 00.27: the real Next and the emulated rig (R4.5)

dezogif_ng WiFi build 00.27 (`2b19ddb`, magic `DeZoGiFnG_WIFI_0027`) was installed on the owner's KS2 (board issue
4) after section 1 was recorded. It is also the ROM vendored in `test/fixtures/dezogif_ng/`, which the regression row
`remote-dezogif-wifi-func` runs inside jnext. This section records both on the same probes: first the real Next, then the
emulated one.

### 4.1 The real Next, 00.27 (2026-11-30, about 02:12 local time)

Client: `build/test/dzrp_client_probe` and `build/test/remote_target_probe` of this branch (the epic merged at
`df2f535c3`), from the development host over the LAN, the Next's address masked as `<next-ip>`. The stub was stopped
on its screen (the NMI button pressed by the owner) when the probes started, with no program loaded. Only RAM and registers
were written; the Next's SD card was never touched. Commands, in this order:

```
dzrp_client_probe --hex tcp:<next-ip>:11000
dzrp_client_probe --nextreg 0E --send-unsupported 24 tcp:<next-ip>:11000
remote_target_probe --scenario dezogif --work-dir <scratch> tcp:<next-ip>:11000
```

| Fact (section 1.2) | KS2 build 00.26 | KS2 build 00.27 |
|---|---|---|
| `CMD_INIT` reply | `00 02 01 00 04 "dezogif v2.2.1"`, DZRP 2.1.0, machine 4 | same |
| Slot bytes of `CMD_GET_REGISTERS` | `FF FF 0A 0B 04 05 00 01` | same |
| NR 0x50-0x57 afterwards | `FF FF 0A 0B 04 05 00 5E` | same |
| `CMD_READ_MEM` 0x0000 | `18 64 FB ED 92 57 F1 C9 2A 5D 5C 22 5F 5C 18 43` | same 16 bytes |
| `CMD_READ_MEM` 0x2000 | `0D CD 79 1C CD C3 1F CD 07 23 3E 16 18 10 FE AD` | same |
| `CMD_READ_MEM` 0x4000-0xFFFF | zeros in each slot | zeros in each slot |
| Registers on a fresh entry | all zero | all zero (PC, SP, AF, BC, DE, HL, IX, IY, shadows, R, I, IM) |
| NR 0x00, 0x01, 0x0E | 0x0A, 0x32, 0x01 | 0x0A, 0x32, 0x01 |
| Unsupported command 24 | no reply in 2000 ms, reconnect + `CMD_INIT` served (214.1 ms) | no reply in 2000 ms, reconnect + `CMD_INIT` served (74.1 ms) |
| Round trip, run 1 | 23 commands: min 6.5 / median 7.5 / max 28.9 ms | 23 commands: min 7.4 / median 15.9 / max 30.5 ms |
| Round trip, run 2 | 25 commands: min 6.4 / median 7.4 / max 47.0 ms | 25 commands: min 6.3 / median 7.4 / max 26.5 ms |

The 00.27 build answers every raw fact of build 00.26. The run-1 median is 15.9 ms against 7.5: the first
commands of that connection took 7 to 30 ms (a busier WiFi at that moment), and run 2, a minute later, is back at
7.4 ms.

**The facade scenario**, the 19 steps of the `dezogif` scenario (the debugger's own stack, an uploaded program, breakpoints,
every step verb, Run to Cursor, an edit while running, Pause, the send gate, disconnect and reconnect), all passed on the
real Next: `remote_target_probe: scenario dezogif: 19 steps, 0 failed`. Figures from that run: median step 345.3 ms,
slowest step `edit-while-running` 1042.5 ms (the absorbed pause: Pause, the patch, Continue, and the stop at the
new breakpoint, over WiFi), longest stop wait 565.8 ms, the upload of two 8K pages 893.6 ms (about 18 KB/s). The
raw replies of two calls in the scenario show what the client was guarding against: the gate refused `CMD_GET_SUPPORTED_COMMANDS`
(24) and `CMD_GET_REGISTERS` while the program ran, and nothing reached the Next for either.

The scenario writes the probe's own 19-byte program, in a NEX it builds, into the Next's bank 2 (pages 4 and 5): the Next is
left with the stub idle on its screen and that program stopped inside its loop, with bank 2 overwritten. Pressing the NMI
button and returning to NextZXOS, or a reset, is the owner's.

### 4.2 The emulated rig, 00.27

The same ROM run inside an emulated Next: jnext 1.4.26 (the epic branch), NextZXOS from the test-suite SD master (a private
copy), the ROM written to `/MACHINES/NEXT/enNextMf.rom` with `--sdcard-file-add`, the NMI pressed at frame 900, jnext's
ESP-01 server on a random loopback address `127.x.y.z` (port 11000), `dzrp_client_probe` and `remote_target_probe` as clients,
on Linux, headless. The row asserts the cells marked (A) below and nothing else; the others were observed on a run. A
difference from the KS2 in an asserted cell is a jnext defect, never an edit of the expected values.

| Fact (section 1.2) | Real KS2, 00.27 (4.1) | Emulated stub, 00.27 |
|---|---|---|
| `CMD_INIT` reply | `00 02 01 00 04 "dezogif v2.2.1"`, DZRP 2.1.0, machine 4 | same bytes, `profile dezogif_ng` (A: reply bytes, name, DZRP version, machine, profile) |
| Slot bytes of `CMD_GET_REGISTERS` | `FF FF 0A 0B 04 05 00 01` | same (A) |
| NR 0x50-0x57 afterwards | `FF FF 0A 0B 04 05 00 5E` | same (A) |
| `CMD_READ_MEM` 0x0000 | `18 64 FB ED 92 57 F1 C9 2A 5D 5C 22 5F 5C 18 43` | same 16 bytes (A: the first 8 bytes only) |
| `CMD_READ_MEM` 0x2000 | `0D CD 79 1C CD C3 1F CD 07 23 3E 16 18 10 FE AD` | same (the emulated card's own 48K ROM; observed, not asserted) |
| `CMD_READ_MEM` 0x4000-0xFFFF | 16 bytes of zeros in each slot | zeros except 0x8000 (`20 63 68 6F 6F 73 65 20 ...`) and 0xA000 (`73 6F 66 74 77 61 72 65 ...`): NextZXOS's own text in bank 2; not a check, as in 1.2 |
| Registers on a fresh entry | all zero | all zero (A: PC, SP, AF, BC, DE, HL, IX, IY, shadows, R, I, IM) |
| Unsupported command 24 | no reply in 2000 ms, reconnect + `CMD_INIT` served | same (A): `no reply within`, then `reconnect + CMD_INIT ... "dezogif v2.2.1" DZRP 2.1.0` |
| The 19-step facade scenario | 19 steps, 0 failed | 19 steps, 0 failed (A) |
| Order of a poll break (00.27, #48) | not read from the wire | the `CMD_PAUSE` reply, then `NTF_PAUSE`, in all three manual breaks of the scenario (A, from the jnext trace of the stub's frames) |

Round trips of the emulated rig (the probes' summary lines; figures, not gates), from the Windows build under wine on a
remote worker at a 1-minute load of 6.9 on 12 CPUs (`make regression-win ROWS=remote-dezogif-wifi-func`): `dzrp_client_probe`,
23 commands, min 8.5 / median 9.6 / max 15.3 ms (the real Next, run 2 above: median 7.4 ms); the facade scenario: median step
132.6 ms (345.3 ms on the real Next), slowest step the upload, 1420.6 ms, longest stop wait 244.5 ms (565.8 ms).
The scenario is faster on the emulated link while the raw round trip is comparable; the cause of the difference was not investigated.

The row's three manual breaks (the absorbed pause of the edit, and the two Pauses) each show the `CMD_PAUSE` reply
before the `NTF_PAUSE` in the frames the stub sent, which is build 00.27's order (the 00.26 order is the reverse); the
`NTF_PAUSE` of every breakpoint stop at 0x8000-0x9FFF carries bank 5 (page 4 plus one), the live slot. dezogif_ng #47 (the
bank byte for a stop at 0xE000 and up) is not exercised: the scenario's program never stops there.
