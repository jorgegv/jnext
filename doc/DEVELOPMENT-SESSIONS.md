# ACCUMULATED DEVELOPMENT TIME

| Date    | ETA  | Task                                                                                                   |
|---------|------|--------------------------------------------------------------------------------------------------------|
| 18/3    | 1h   | Project plan                                                                                           |
| 19/3    | 4h   | Phases 1,2,3                                                                                           |
| 20/3    | 4h   | Phases 3,3.5,4,5                                                                                       |
| 21/3    | 3h   | Phases 3,4,5                                                                                           |
|         | 2h   | Phase 3: Graphics Debugging                                                                            |
|         | 1h   | Phase 6: QT GUI                                                                                        |
| 22/3    | 2h   | Phase 6:QT GUI                                                                                         |
|         | 1h   | Phase 5: DAC Sound debugging                                                                           |
|         | 4.5h | Phase 7: Debugger Implementation                                                                       |
| 28/3    | 4h   | Phase 7: Debugger implementation                                                                       |
| 29/3    | 2h   | Phase 10: DivMMC/SPI debugging                                                                         |
|         | 6h   | Phase 10: NextZXOS boot debugging                                                                      |
| 31/3    | 4h   | Phase 10: NextZXOS boot debugging                                                                      |
| 5/4     | 3h   | Phase 7.8: test suite                                                                                  |
| 6/4     | 8h   | Phase 7.8: new video modes, new file formats                                                           |
|         | 2h   | Phase 7.8: SNA/SZX/WAV loaders, README                                                                 |
| 7/4     | 8h   | Phase 8: magic BP/port, RZX, video recording, General UI, Debugger enhancements, bug fixes             |
| 8/4     | 4h   | Phase 8: Video panel redesign and Subpanels, fixes                                                     |
| 9/4     | 1.5h | Phase 8: Backward execution design, implementation plan                                                |
|         |      | Phase 11: Scriptable debugger design, implementation plan                                              |
| 10/4    | 4h   | Phase 8: Backward execution GUI (Step Back, Frame Back, rewind slider, status bar, sync)               |
|         | 1h   | Public release preparation                                                                             |
| 11/4    | 4h   | Phase 9: Bug fixes: palette index, 4-bit sprites, floating bus, ULA clip, tilemap 80-col               |
| 12/4    | 8h   | Phase 9: FUSE 100%, Z80N test suite (78/78), 15 VHDL test plans, Copper+MMU test runners               |
| 13/4    | 4h   | Phase 9: Z80 timing fix (3 root causes), contention, internal Z80N core feasibility plan               |
| 14/4    | 3h   | Phase 9: Task 5 Steps 1-2 (lint, 4 plan/test fixes +54, 8 real emulator bugs documented)               |
|         | 2h   | Phase 9: Task 5 Step 5 Phase 1 (6 theatre subsystem plans rebuilt from VHDL + reviews)                 |
|         | 3h   | Phase 9: Task 5 Step 5 Phase 2 (6 theatre test suites rewritten, 2 waves, 89.7% honest)                |
|         | 1h   | Phase 9: Task 5 Step 6 traceability matrix + UNIT-TEST-PLAN-EXECUTION doc + reorg                      |
| 15/4    | 10h  | Phase 9: 9 older suites refactored, matrix refresh, 4 emu fixes, traceability docs                     |
|         | 6h   | Phase 9: Full 1788-row audit (3 waves), remediation, matrix 1010/89/689/0                              |
| 16/4    | 9h   | Phase 9: Tasks 2+3 DONE, Task 1 19/21 items resolved, compositor+port dispatch fixes                   |
| 17/4    | 7h   | Phase 9: v0.92.0+v0.93.0, Task 3 SKIP reduction (7 subsystems), DivMMC+SPI 4-phase plan                |
| 18/4    | 6h   | Phase 2: MMU+NextREG un-skips (B/D1/D2/E), Option C 0xFF sentinel, NR 0x8E bit-3 gate                  |
| 19/4    | 4h   | Task (c): Ram 1792→2048 KB fix, DivMMC 0x0066 automap gate on button_nmi (VHDL:120)                    |
| 20/4    | 2h   | Task 3: NextREG bare+int (21/0/0 + 73/0/0), MMU (148/0/0), Port (83/0/0) closed. WONT taxo             |
|         |      | NR 0x12/0x13 readback bug fix, NR 0x82 b2→0xDFFD gate, Makefile dashboard hand-off fix                 |
| 21/4    | 3h   | Task 3: CTC+Interrupts plan CLOSED Phase 0→5 (13 agents, 11 critics, 37 commits)                       |
|         |      | Im2Controller fabric: 45-line stub → ~800 lines (decoder, device SM, daisy, pulse, NR, DMA)            |
|         |      | ctc_test 106→5 skips (+84 pass), new ctc_interrupts_test 10/10. Aggregate 3222/2886/0/336              |
|         |      | NextZXOS boot retest: all ROMs load banner, boots to 48K mode (was blue-stripes DivMMC-IM1)            |
| 22/4    | 3h   | Task 3 Input plan CLOSED Phase 0→4 (9 parallel agents Wave 1+2, 24 commits)                            |
|         |      | input_test 149/23/0/126 → 139/133/0/6 + new input_integration_test. CTC zc_to bug fix                  |
| 23/4    | 3h   | Task 3 ULA Video plan CLOSED (Phases 0-3, 5 waves A-E) + Post-Input backlog closed (29 cmt)            |
|         |      | ula_test 123/48/0/75 → 81/81/0/0 + new ula_integration_test. 29 F-skips re-homed                       |
| 24/4    | 7h   | Task 3 UART+I2C + Audio + Input-re-audit + NMI + 4-subsys + UDIS-01/02/03 ALL CLOSED (131)             |
|         |      | Compositor 125/125/0/0 ZERO skips. 5 emu bugs. Aggregate 3326/3210/0/116 across 32 suites              |
| 25/4    | 7h   | Task 3 floating_bus closed (26→0, 4 branches). Beast.nex 100% (shadow-screen + per-line palette)       |
|         |      | NextZXOS splash bisect + band-aid. Parallax investigation (PARKED on LoRes). 3339/3249/0/90            |
| 26/4    | 8h   | videotiming (22→0) + contention (68→0) closed. **ZERO SKIPS REPO-WIDE** 3336/3336/0/0                  |
|         |      | Task 4 86-gap plan + Task 5 beast bottom-band fix + parallax debugging deep dive                       |
| 27/4    | 7h   | Tasks 4-7 e2e: gaps reprioritised + Task 6 +76 NEW Gxx + Task 7 +300 SKIP rows (r1+r2)                 |
|         |      | Traceability matrix overhaul (32 suites + 7 int sub-sections). README pruned. 3684/3384/0/300          |
| 28/4    | 7h   | SKIP-reduction wave 1: 4 high-priority subsystems closed (~55 SKIPs across NextREG/MMU/Port/CTC)       |
|         |      | Wave 2+3 partial: +60 SKIPs across audio/video/serial subsystems. Aggregate ~3700/3500/0/190           |
| 29/4    | 5h   | Per-scanline VBlank flush across 6 demos; Im2Controller integration into Emulator tick loop            |
|         |      | Render-path consistency fixes + turbo retest. Aggregate ~3700/3550/0/150                               |
| 30/4    | 6h   | 5 NMI/copper/timing fixes landed; parallax line-int root cause traced via firmware disassembly         |
|         |      | Top+bottom parallax strips scrolling (with residual artifacts). Aggregate 3763/3590/0/173              |
| 1/5     | 7h   | Parallax 100% fixed: 3 coord-space bugs cancelling in render pipeline (line-tag offset deep dive)      |
|         |      | Vblank-top fix + medium-priority subsystems closed; rendering refactor preparation                     |
| 2/5     | 8h   | Canonical 640px framebuffer + HI_RES byte-interleave (8-phase refactor); 4-issue rendering wave        |
|         |      | 27 screenshot references regenerated (pixel-equivalence proven first); GUI scale 1x/2x/3x options      |
| 3/5     | 10h  | NextREG schema audit (write-handler contract, 9 read_handlers dropped) + SD card protocol cleanup      |
|         |      | CTC interrupts 2 waves + Audio NR + low-prio tier (5-agent parallel) + DivMMC fix; 22 G-tasks closed   |
| 4/5     | 8h   | Task 8 Multiface plan Wave 0+1 (SD-ROM foundation, MF core class) + Tier A/B SKIP reduction            |
|         |      | All ROMs now sourced from SD image; nextboot.rom embedded at link time. Dashboard 3850 rows            |
| 6/5     | 6h   | G46(b) NextZXOS boot investigation: SD protocol traced, bank topology decoded, band-aid proven         |
|         |      | EOD-5/6/7 chain; TBBLUE logo reached under experiments                                                 |
| 7/5     | 5h   | G46(b): DZRP connector to CSpect + differential debugging methodology established                      |
| 8/5     | 8h   | G46(b): NR $03 machine_type commit fix + MMU/clock/CMD12 soft-reset fixes (EOD-9..13)                  |
|         |      | Loader-log bisect; soft-reset state preservation audited                                               |
| 9/5     | 6h   | Task 2 verify-audit passes 1-8: NextREG schema, DivMMC RETN, SPI CS decode waves                       |
| 10/5    | 7h   | Task 2 verify-audit passes 9-19 (5-agent parallel): enumeration-table mandate established              |
|         |      | Hundreds of VHDL-conformance fixes with discriminative tests                                           |
| 11/5    | 5h   | Task 2 audit continuation + convergence rules (zero-findings subsystems skipped)                       |
| 14/5    | 5h   | Task 14 NextZXOS boot test-strategy analysis; G46(b) EOD-26 sram_rom candidates narrowed               |
| 15/5    | 9h   | G46(b)-v2 EOD-30i chain (6 handovers): 5-flag boot reaches supervisor RST $20; IPL self-corruption     |
|         |      | root-caused to config-mode LDIR; CSpect plugin captures established                                    |
| 16/5    | 8h   | L2 320x256 bank-stride fix + esxDOS stub + Kempston Y fix + GUI cursor; regression 30 → 40             |
|         |      | Tasks 14/15/16/17 closed; 9 NEX games extracted for testing                                            |
| 17/5    | 9h   | Task 18 --bypass-tbblue-fw lands: NextZXOS boots to idle loop (banner missing). Symmetric-trace        |
|         |      | infra (TraceLog + CSpectFullTrace). Task 19 instant TAP + Task 20 inverted-attributes fix              |
| 29/5    | 5h   | Task 21 CPU T-state profiler: --profile + per-physical-address counters + z88dk heatmap script         |
| 8/7     | 2h   | Issue build fixes (Debian 12 cstddef, nextboot.rom tracked, noexecstack); github-cli skill             |
| 9/7     | 4h   | zx_go comparison: refutes G46(b) L6/L7 conclusions; boot verified in zx_go with our image + ROM        |
| 10/7    | 7h   | **NextZXOS NATIVE BOOT ACHIEVED**: bank-7 BRAM/alt-ROM aliasing root-caused via symmetric trace        |
|         |      | 3-round independent review (BLOCKER found+fixed); merged to main; v0.94.0                              |
| 11/7    | 9h   | v0.95.0 batch (multi-agent): bank-5 VRAM, --rtc, boot regressions, SPI/Multiface conformance           |
|         |      | SD default location + built-in download (FatFs+curl+SHA256), --sd-card→--sdcard.                       |
| 12/7    | 5h   | Audio: beeper clicking = audio underruns (== issue ); paced emulation on the audio clock.              |
|         |      | Mixer now integrates per sample (de-aliased). The v0.95.x DC-blocker "fix" reverted.                   |
| 12/7    | 6h   | Tasks 32/35/37: declared-suite manifests + row-count pins + harness self-test (26 cases) —             |
|         |      | the harness could silently run fewer tests than it claimed. Two suites ran for the first time.         |
| 12/7    | 4h   | Task 40 (beast.nex): the debugger was altering the machine it observed (stale NextREG cache            |
|         |      | → peek; paused frame restarted not resumed). 2 of the 4 reported symptoms were not bugs.               |
| 13/7    | 10h  | Task 50: contention window displaced 64 scanlines (FUSE headless as T-state oracle).                   |
|         |      | Task 54 SOLVED Nirvana/BIFROST: wrong stretch period + early mux; pixel-exact vs FUSE. v0.97.0.        |
| 14/7    | 7h   | Agent-team day, 8 reviewed branches (3 REJECT). 55/59b BIFROST/NIRVANA pinned 48k/128k/plus3           |
|         |      | 56/58 NR 0x05 frame-latched; 57 CLOSED (SD2, tape-save→TAP, DeciLoad 3 root causes). Skips 21→10.      |
| 15/7    | 12h  | Task 27: emulation DOUBLED — boot-nextzxos 57.4→114.8M T/s, 202fps@400% (closes the 75fps gap).        |
|         |      | 14 reviewed branches, profile-guided. Issue crash; 60a/60b; 13a→0 skips; v0.98.3 ChangeLog.            |
| 15/7    | 8h   | Task 27 Wave 2 (Fable→Opus): LTO the single biggest win (+34.5%); 161M T/s, 284fps@400%; +180% e2e.    |
|         |      | 13 reviewed merges, 6 REJECT→rework (all real bugs). 60c/d/e/f, 61 deterministic dashboard, 62 report. |
| 16/7    | 7h   | Phase 9 packaging: CPack RPM/DEB/Flatpak + MinGW Windows cross-build (zip verified under wine)         |
|         |      | Task 66 Preferences + config to ~/.jnext; Task 69 CI + badges; gated releases. v0.98.4->.19            |
| 16/7    | 5h   | Packaging correctness, 6 reviewed merges (5 REJECT->fix): RPM Fedora, DEB Ubuntu 24.04+26.04           |
|         |      | Windows GUI-subsystem (no console), Flatpak CI build-from-local, src.zip. v0.98.20->.24                |
| 17/7    | 12h  | macOS build fixed (SDL2 include, C-array ROM embed); publish-release + ChangeLog gate. v0.98.29->.37   |
|         |      | videoint: NR 0x1E/0x1F = cvc + tilemap scroll latch; PR esxDOS chaining; Task 65 WONTs                 |
| 18/7    | 10h  | Task 77 input remaps (Tab=EXTEND, Esc=BREAK, Alt+E/G/C); Task 83 raw SDL_Joystick USB pads             |
|         |      | esxDOS syscall trace; NEXTEST DISK_FILEMAP streaming; cadence; SIGPIPE. v0.98.38->.45                  |
| 19/7    | 10h  | NR 0xB2 from Joystick, extended keys (membrane.vhd:253), mouse capture was ABSOLUTE                    |
|         |      | Task 93 build-matrix guard + CI; TODO.md -> GitHub issues. 8 merges, 5 REJECT. v0.98.52->.56           |
| 20/7    | 12h  | CLOSED: 9-chapter user guide + pandoc man page; docs-check gates every test run; Phase 9 done          |
|         |      | CI -> fedora:44 after a piped `make` target reported GREEN on a failing suite.. v0.98.71               |
| 21/7    | 4h   | self-contained macOS jnext.app: @rpath load-chain closure, codesign, otool-verified gate               |
|         |      | Task 21-01 unified build/<variant>-<config> dirs; every CI step via a make target. v0.98.72->.74       |
| 22-23/7 | 13h  | LoRes 128x96 shipped (91 VHDL-cited rows written BEFORE code); unified ULA+/ULA palette store          |
|         |      | per-run private SD clone - SIX review rounds, 3-5 worse than the original. v0.99.0 PUBLIC              |
| 23/7    | 3h   | Windows UTF-8 manifest; NR $15 per-line replay wired (had shipped with zero callers)                   |
|         |      | sprite_tie completion; // harness self-test gaps (stubs, no timeout). v0.99.1->.8                      |
| 24/7    | 7h   | ATIC ATAC CLOSED: = missing SD Nac gap byte before the 0xFE data token; stall; NEX                     |
|         |      | PRs ///. Tree-wide ZERO unit skips (5527/5527). filed. v0.99.9->.14                                    |
| 25/7    | 10h  | Ten issues + PR ( TX-1696 tilemap fetch splits); power/soft reset split; CMD9/10 gap                   |
|         |      | 28 MHz SRAM wait (~7% fast); /// ULAnext border; +6 more. v0.99.15->.28                                |
| 26/7    | 9h   | TX-1696 CLOSED: freeze = DMA stall gated on is_active, not dma_holds_bus; the fix then                 |
|         |      | exposed a per-frame im2_dma_delay reboot.; held on its branch. v0.99.29->.37                           |
| 27/7    | 11h  | CLOSED, Windows 7/8: Qt5 compat behind JNEXT_FORCE_QT5 + CI guard, WinHTTP/BCrypt, i686 leg            |
|         |      | matrix precision; night run // +. v0.99.38->.54                                                        |
| 28/7    | 13h  | ESP-01 branches 1-3.5: UartDevice attach seam, non-blocking TCP + address policy, AT engine            |
|         |      | Modularised into src/esp01 (off-thread DNS + design doc); matrix from unit-tests.conf. v0.99.55->.71   |
| 29/7    | 6h   | CLOSED with : --esp/--no-esp/--esp-allow, config keys, status-bar cell, man NETWORKING                 |
|         |      | RX pacing settled by measurement; VERIFIED LIVE against the real nx.nxtel.org BBS. v0.99.72->.74       |
| 30/7    | 14h  | NEX V1.3 loading screens + nexload2 palette handback; NextSync 1.2 verified end to end                 |
|         |      | Traceability citation extractor; mid-frame tilemap palette lane. v0.99.75->.89                         |
| 31/7    | 15h  | v1.0 issue chain cleared: Copper hc domain, matrix rows, nr_04 preserved across reset                  |
|         |      | phase 1: matrix classifier and section-scoped triage. v0.99.90->.107                                   |
| 1/8     | 16h  | landed: the traceability matrix becomes a generated, staleness-gated artifact                          |
|         |      | ESP-01 UDP for newt's SNTP; matrix no longer depends on who has the FPGA core. v0.99.108->.110         |
| 2/8     | 13h  | Developer guide published; Step Out (F8) was dead code; owner paths purged + linted                    |
|         |      | CREDITS.md and the man page name the contributors. v0.99.111->.114                                     |
| 3/8     | 4h   | --delayed-nmi headless NMI/DRIVE button press; traceability finds the FPGA tree from any worktree      |
|         |      | Worktrees relocated to ~/tmp/worktrees. v0.99.115->.117                                                |
| 4/8     | 3h   | ESP-01 server mode: AT+CIPMUX=1, AT+CIPSERVER, multiplexed +IPD, for dezogif_ng. v0.99.118             |
| 6/8     | 10h  | Debugger wave: HALT single-step, Run steps off its breakpoint, panel refresh                           |
|         |      | I/O watchpoints, --persistent-breakpoints, observer refactor. v0.99.119->.131                          |
| 7/8     | 16h  | v0.99.132 PUBLIC RELEASE; 13 issues closed (#207, #211-213, #215-223)                                  |
| 8/8     | 15h  | 7 issues closed (#35 #208 #212 #226-228 #235); knowledge consolidation; v1.0 clearing run              |
|         |      | begins: NR 0x02 handler destroyed mid-call, four soft-reset defects. v0.99.133->.140                   |
| 9/8     | 4h   | v1.0 EMPTIED; v0.99.144 PUBLIC RELEASE; window scale + fullscreen (lordheavy); AT+CIPSTO               |
|         |      | Lambda/closure perf study: 2 void optimisation candidates struck. v0.99.141->.147                      |
| 10/8    | 6h   | ESP-01 WiFi outage + configurable station address; --help generated from the option table              |
|         |      | #246 #247 closed. v0.99.148->.151                                                                      |
| 11/8    | 8h   | --inject clears the HALT latch; AT+CIPSTO refused with no server (#248 #249). v0.99.152->.153          |
| 13/8    | 5h   | --joy-uart-rx serial source on the joystick-port UART; UART select bit 6 (#251 #253)                   |
|         |      | v0.99.154->.155                                                                                        |
| 21/9    | 17h  | Every render register replayed per scanline (#256); line-interrupt rows (#257); esxDOS stand-in        |
|         |      | for directly loaded NEX (#250); #258-#261; RZX in every frontend. v0.99.156->.163                      |
| 22/9    | 13h  | No-deferral day: 8 branches, 14 issues closed; loaders, RZX, soft reset, timing vs FUSE                |
|         |      | (floating bus, I/O contention, in-instruction reads). v0.99.164->.172; v1.0.0 + v1.0.1 PUBLIC          |
| 23/9    |      | 11 v1.1 issues closed overnight + 4 follow-ons; a Flatpak CI regression found and fixed                |
|         |      | v1.0.2->.17                                                                                            |
| 24/9    |      | #201 traceability 158 missing rows -> 18; #57 #271 #9 closed; #27 snapshot format S1-S6                |
|         |      | v1.0.18->.30                                                                                           |
| 25/9    |      | #268 keyboard (3 defects incl. scan rate 122x slow); #1 debugger keys; #27 .jns snapshots              |
|         |      | #154 ESP-01 class-A surface (WiFi, CIPDOMAIN, in-process ping, SNTP). v1.0.31->.38                     |
|         |      | #272 Copper row-boundary ordering; #273 suites run in two build configurations                         |
|         |      | v1.0.39->.41; v1.0.41 PUBLIC RELEASE                                                                   |
| 26/9    |      | #274 SNA for every machine, RZX restricted; #282 automap ROM3 alt-ROM MUX; #275 guide shots            |
|         |      | v1.0.42->.44; v1.0.44 PUBLIC RELEASE                                                                   |
| 27/9    |      | Epic #276 debug subsystem: architecture design (#277), public backend headers (#285)                   |
|         |      | v1.0.45->.46                                                                                           |
| 28/9    |      | #276 debugger backend (#286); duplicate/non-literal row IDs refused; #289 .jns range checks            |
|         |      | v1.0.47->.49                                                                                           |
| 29/9    |      | DZRP server for DeZog (#12); socket transport (#287); DSL expression library (#26)                     |
|         |      | #284 ZX81 boots from the firmware menu; #290 NR 0x64; #278 Qt debugger identity rows                   |
|         |      | v1.0.50->.55                                                                                           |
| 1/10    |      | GDB RSP for z88dk-gdb (#281); ZRCP for DeZog/ZEsarUX (#280); Qt debugger on the backend                |
|         |      | #93 live SD swap; #292 directory copy; #293 Copper mode 11; #283 DMA reads in RZX                      |
|         |      | v1.0.56->.65                                                                                           |
| 2/10    |      | Debugger scripting language (#26, #20, #279); tape SAVE to TZX/WAV (#89); rewind refusal               |
|         |      | #288 dev guide debug chapters; #296 doc/ reorganised; #294 clang evaluated, gcc kept                   |
|         |      | v1.0.66->.72                                                                                           |
| 3/10    |      | #297 PGO release builds + balanced training; #298 Windows Release + LTO + PGO                          |
|         |      | #300 DMA follows dma.vhd; PR #302 DeZog 3.8 (vmorilla). v1.0.73->.79                                   |
| 4/10    |      | #299 wine Qt hang: training-script env fix; #301 NXModPlayer under --esxdos-stub-root                  |
|         |      | v1.0.80->.81; v1.1.0 PUBLIC RELEASE                                                                    |
| 4/10    |      | #303 macOS mouse (vmorilla tested); #295 parallel regression, stamps, CI legs; version label           |
|         |      | version single source; #155 frame-loop fixes (janko confirmed). v1.1.1->1.1.7                          |
| 5/10    |      | #155 diagnostic builds: no per-frame regression left; #155 closed; #295 stamp XDG fix                  |
|         |      | v1.1.8 PUBLIC RELEASE                                                                                  |
| 6/10    |      | CI skip-free: every gate fails on a SKIP, z88dk-gdb provisioned; package job mkdocs. v1.1.9->1.1.10    |
| 7/10    |      | PR protocol: one topic per PR; PR #313 macOS --joy-uart-pty (vmorilla). v1.1.11                        |
| 8/10    |      | PR protocol: small commits; PR #310 NextPi under QEMU, --nextpi (vmorilla, 6 review rounds). v1.1.12   |
| 9-10/10 |      | Autonomous run: #307 #304 #305 #308 #306 #312 #309 #311 (#314 fixed by #304). v1.1.13->1.1.22          |
|         |      | v1.1.23 PUBLIC RELEASE                                                                                 |
| 10-11/10|      | Autonomous run: #318 #317 #320 #322 #319 #326 #324 #328 #321 #316 #325. v1.1.26->1.1.38                |
| 12/10   |      | #327 #323 #329 #330 #332 #352 #354 #355; PR #315 by takeover; #331 Pi audio on Windows                 |
|         |      | epic #23 planned (#333-#353). v1.1.39->1.1.50; v1.1.51 PUBLIC RELEASE                                  |
| 13-14/10|      | #359 CI package artifacts, #356 esp_socket_test, hook guards; #363 mono toolbar icons, dark mode       |
|         |      | v1.1.52->1.1.55                                                                                        |
| 17/10   |      | #365 mouse-release gesture; #357/#358 resumable downloads; #364 SIGTERM; #362 beam-time fetch (pavero) |
|         |      | v1.1.56->1.1.60                                                                                        |
| 18/10   |      | #380 Alt+F4; #382 ASCII text; PR #206 source debugging (jattree); #358 stalls; #390 --map sym/exp      |
|         |      | #385 download errors; #381 POK trainers; team-run skill; batch gate. v1.1.61->1.1.70                   |
| 19/10   |      | #386 keys around Quick Save/Load. v1.1.71                                                              |
| 22/10   |      | PR #398 Layer 2 row 0 (jattree); PR #397 GPU CRT (shadowphiar) + Soft Scanlines; #391 28 MHz waits     |
|         |      | CI Mesa fix. v1.1.72->1.1.76                                                                           |
| 23/10   |      | #395 tape auto play/stop, Starglider; #392 .zip; #396 SD hash; #400 rewind; #401 .jns path; #383       |
|         |      | v1.1.77->1.1.82                                                                                        |
| 24/10   |      | #399 pok_dialog_test; #383 wine D-Bus; #402 .jns tape reattach, one fast/real-time setting             |
|         |      | v1.1.83->1.1.86; v1.1.87 PUBLIC RELEASE                                                                |
| 25/10   |      | #406 Recent Files, Reload Last File; #404 macOS full screen; #403 macOS Command keys                   |
|         |      | v1.1.88->1.1.92                                                                                        |
| 29/10   |      | #408 fast-load window; #409 Timex ULA scroll; PR #411 #413 (shadowphiar); #414; CLI rule               |
|         |      | v1.1.93->1.1.98                                                                                        |
| 30/10   |      | #417 --set for every setting; #407 NextPi QEMU args (janko-jj); #415 WinHTTP on wine 11.7+             |
|         |      | #416 #419 #425. v1.1.99->1.1.106                                                                       |
| 1/11    |      | #428 a paused machine stays idle. v1.1.107                                                             |
| 2/11    |      | #440 stage 1, faster CLI suite; PR #429 Pi tape audio (vmorilla). v1.1.108->1.1.109                    |
| 3/11    |      | epic #23 source-level debugging with z88dk merged; #440 stage 2; #444 CI fixes; #443 #442 #448         |
|         |      | v1.1.110->1.1.115                                                                                      |
| 4/11    |      | #446 ffmpeg PATH lookup (janko-jj); #449 DZRP startup race. v1.1.116->1.1.117                          |
| 5-6/11  |      | epic #353 C variables merged; #450 keys at the frame INT (jsmolina, Ms. Nam-Pac); #451                 |
|         |      | v1.1.118->1.1.120; v1.2.0 PUBLIC RELEASE                                                               |
| 7/11    |      | #454 NEX sysvars and border; #453 ULA clip; #455 read-only SD writes; #477 C variables under wine      |
|         |      | v1.2.1->1.2.10                                                                                         |
| 8/11    |      | #452 HALT/Copper batch (shrek128); #481 warm start at the Command Line; #484 .szx AY; #454 NEX V1.3    |
|         |      | PR #479 (vmorilla). v1.2.11->1.2.20                                                                    |
| 11/11   |      | PR #493 macOS Finder open (shadowphiar). v1.2.21                                                       |
| 12/11   |      | #491 LD A,I grey-screen freeze; #490 #457 esxDOS root and writes; #485 48K ROM map; #489 idle CPU      |
|         |      | #480 Source tab any file; #456 FD 00 magic breakpoint. v1.2.22->1.2.28                                 |
| 13/11   |      | #489 NextPi sound card on the Pi's USB port; licence texts in every package. v1.2.29->1.2.34           |
| 14/11   |      | #476 NextZXOS 26.11 default card; #489 debugger window CPU (janko-jj); #487 shipped binaries tested    |
|         |      | v1.2.35->1.2.39                                                                                        |
| 15/11   |      | #494 macOS Intel (neosquid); #418 -Wall -Wextra; #497 download retries; #496 raster-poll (janko-jj)    |
|         |      | epic #14 WebAssembly merged (#458 browser card). v1.2.40->1.2.45; v1.3.0 PUBLIC RELEASE                |
| 16/11   |      | #501 user guide restructure, web chapter 8; wasm suite OOM fix; #503 faster provisioner test           |
|         |      | v1.3.1->1.3.3                                                                                          |
| 17/11   |      | Dev host on Fedora 45; #506 CI on fedora:45, rpms for Fedora 44 and 45. v1.3.4; v1.3.5 PUBLIC RELEASE  |
| 18/11   |      | #499 fast boot (janko-jj); #507 --sdcard-file-add with --sdcard-writes (derekfountain); #500 #502 #508  |
|         |      | debugger #367 #369. v1.3.6->1.3.17                                                                     |
| 19/11   |      | #505 second SD card (janko-jj); #540 --no-sdcard (vmorilla); #542 jump hints (janko-jj); #509 card dirs |
|         |      | debugger #366 #368 #370 #373 #374 #376. v1.3.18->1.3.27                                                |
| 20/11   |      | #510 Pages demo; #541 zipped NEX; #544 fast boot hidden screen; #498 #371 #372; #546 remote-run        |
|         |      | v1.3.28->1.3.37                                                                                        |
| 21/11   |      | #377 dockable panels; #492 bug report; #545 browser remote debugging; #510 26.11a; CI fixes; release   |
|         |      | docs review. v1.3.38->1.3.46; v1.3.47 PUBLIC RELEASE                                                   |
| 22/11   |      | #547 faster test cycle: CI is the batch gate, test-affected, shared ccache, remote hosts; #548 #549    |
|         |      | #552. v1.3.48->1.3.61                                                                                  |
| 23/11   |      | #550 tape level; #551 CPU timing; #553 player file API; epic #224 phase 1 (Audio panel); remote-first  |
|         |      | slots. v1.3.62->1.3.67                                                                                 |
| 24/11   |      | #556 Exploding Fist (koseid72); #555 SD card upgrades and card lock; #557 file extract; epic #224      |
|         |      | music and sound panels; #562 #564. v1.3.68->1.3.75                                                     |
| 25/11   |      | #563 JNext link on web players (janko-jj); #558 SD card file manager; #504 #559 guide audits           |
|         |      | v1.3.76->1.3.82; v1.4.0 PUBLIC RELEASE                                                                 |
| 26/11   |      | #572 stripped release binaries; #574 File menu opens instantly; knowledge consolidation.               |
|         |      | v1.4.1->1.4.3                                                                                          |
| 27/11   |      | #569 web JNext link in the controls bar; #570 DD 01 no longer a magic BP; #568 ZRCP sd-file-add, SD    |
|         |      | commands on card 2; #567 TZX pauses and stop blocks; #565 remote mutants; #578 #582 #583.              |
|         |      | v1.4.4->1.4.15                                                                                         |
| 28/11   |      | #577 #580 CI fixes; #573 NEX Layer 2 loading screen banks; #585 mutant-test; #571 no card hash on      |
|         |      | menu open; #584 DD/FD prefix runs; #579 jnext-sdcard.img, .mmc; CI SD zip cache + mirror.              |
|         |      | v1.4.16->1.4.25; v1.4.26 PUBLIC RELEASE                                                                |
| 29/11   |      | epic #486 remote target: capability greying, Remote Target dialog, instruction steps,                  |
|         |      | sidecars, dezogif_ng profile (#514-#519 #522); #587 NextDAW games (MickeyG); #588 New Folder.          |
|         |      | v1.4.27->1.4.30                                                                                        |
| 30/11   |      | epic #486: source steps, call stack and C variables, NEX upload, emulated dezogif_ng rig, KS2          |
|         |      | validation (#520 #521 #523-#525); #527 shim verdict; #591 0.2-0.5 s real-Next steps.                   |
| 1/12    |      | #589 sticky debugger window (TomHarte); #586 single-pane SD manager (janko-jj); #590 drop on           |
|         |      | window; epic #486 merged; #575 #576 guide audits; #592 real-Next set-up guide, KS2 run, pictures;      |
|         |      | #593 Help > User Guide, new-version alert (PeterJ). v1.4.31->1.4.42; v1.5.0 PUBLIC RELEASE             |
| 2/12    |      | #595; epic #255 Android planned (17 sub-issues). v1.5.1                                                |
| 18/12   |      | epic #629 experimental core 3.03.03: zxnDDMA blitter, 28 MHz zero wait (#630 #631); #628 #633          |
|         |      | #620 rpm metadata; #621-#623 #634 #625 #626 gamepad mappings (LeonisX); #637 Qt 6.12. v1.5.2->1.5.14   |
| 19/12   |      | #624 #635 DMA timing + SPI pacing; #638 NEXTREG A,n; #626 mappings file; #641 build-matrix             |
|         |      | disk; #636 +3 wait phase (A approved). v1.5.15->1.5.18; v1.5.19 PUBLIC RELEASE                         |
| 20/12   |      | #616 reload on change; #640 new SD image; #617 tape browser; #615 Copy Here; #619 tape Play/Stop;      |
|         |      | #594 full border; #639 core 3.03.03 turbo timings; #636 +3 wait phase; #642 border raster.             |
|         |      | v1.5.20->1.5.33                                                                                        |
| 22/12   |      | #648 trace export disassembly; #647 SD copy timestamps. v1.5.34->1.5.36                                |
| 23/12   |      | #643 instant boot; #646 Windows jnext.com; #644 magic script port; #649 NextPi link speed;             |
|         |      | #650 ESP-01 passthrough; #652 magic port printf; PR #627 warm start menu; #653 script log              |
|         |      | targets. v1.5.37->1.5.45; v1.5.46 PUBLIC RELEASE                                                       |
| 28/12   |      | #655 ULA-off blend colour; #656 --board; #654 4 MB on issue 5, Layer 2 limits (absent42);              |
|         |      | #651 snow answered. v1.5.47->1.5.49                                                                    |
| 29/12   |      | #657 +3 floppy interface on the KS3 board, DSK and EDSK. v1.5.50                                       |
| 30/12   |      | #658 script rules that do not fire cost nothing. v1.5.51; v1.5.52 PUBLIC RELEASE                       |
| TOTAL:  | 666h |                                                                                                        |
