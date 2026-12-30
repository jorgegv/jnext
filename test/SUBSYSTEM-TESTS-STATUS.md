# Subsystem Compliance Test Dashboard

VHDL-derived compliance test suite for the JNEXT ZX Spectrum Next emulator. All expected values are derived exclusively from the FPGA VHDL hardware specification. Tests verify C++ implementation against authoritative hardware behavior.

## Status

| Subsystem             |     Live |     Pass |   Fail |    Skip |    Rate | Notes |
|-----------------------|---------:|---------:|-------:|--------:|--------:|--------------------------------------------------------|
| FUSE Z80              |     1356 |     1356 |      0 |       0 |    100% | 🟢 All tests pass. |
| Z80N CPU              |       85 |       85 |      0 |       0 |    100% | 🟢 All tests pass. |
| Disassembly PC-line hint (GH #367) |       68 |       68 |      0 |       0 |    100% | 🟢 All tests pass. |
| step_successors_test  |       22 |       22 |      0 |       0 |    100% | 🟢 All tests pass. ⚠ TODO: add "step_successors_test" to the label map in refresh-subsystem-status.sh. |
| source_step_walk_test |       22 |       22 |      0 |       0 |    100% | 🟢 All tests pass. ⚠ TODO: add "source_step_walk_test" to the label map in refresh-subsystem-status.sh. |
| stack_proof_test      |       34 |       34 |      0 |       0 |    100% | 🟢 All tests pass. ⚠ TODO: add "stack_proof_test" to the label map in refresh-subsystem-status.sh. |
| Floppy library: controller (GH #657) |      156 |      156 |      0 |       0 |    100% | 🟢 All tests pass. |
| Floppy library: disks and images |       71 |       71 |      0 |       0 |    100% | 🟢 All tests pass. |
| Floppy library: drives, all layers |       33 |       33 |      0 |       0 |    100% | 🟢 All tests pass. |
| plus3_floppy_test     |       64 |       64 |      0 |       0 |    100% | 🟢 All tests pass. ⚠ TODO: add "plus3_floppy_test" to the label map in refresh-subsystem-status.sh. |
| stack_walk_test       |       14 |       14 |      0 |       0 |    100% | 🟢 All tests pass. ⚠ TODO: add "stack_walk_test" to the label map in refresh-subsystem-status.sh. |
| Debugger memory find/block helper (GH #370) |       15 |       15 |      0 |       0 |    100% | 🟢 All tests pass. |
| Debugger sprite-pattern and tile decoders (GH #371) |       19 |       19 |      0 |       0 |    100% | 🟢 All tests pass. |
| CPU INT pulse         |       11 |       11 |      0 |       0 |    100% | 🟢 All tests pass. |
| CPU runtime binding (GH #551) |       18 |       18 |      0 |       0 |    100% | 🟢 All tests pass. |
| CPU/Z80N IM2 regr.    |       83 |       83 |      0 |       0 |    100% | 🟢 All tests pass. |
| Rewind                |      383 |      383 |      0 |       0 |    100% | 🟢 All tests pass. |
| Rewind call stack     |       22 |       22 |      0 |       0 |    100% | 🟢 All tests pass. |
| Copper                |       88 |       88 |      0 |       0 |    100% | 🟢 All tests pass. |
| Copper (integration)  |       32 |       32 |      0 |       0 |    100% | 🟢 All tests pass. |
| Memory/MMU            |      302 |      302 |      0 |       0 |    100% | 🟢 All tests pass. |
| Memory/MMU (int)      |      148 |      148 |      0 |       0 |    100% | 🟢 All tests pass. |
| NextREG (bare)        |       26 |       26 |      0 |       0 |    100% | 🟢 All tests pass. |
| NextREG (integration) |      425 |      425 |      0 |       0 |    100% | 🟢 All tests pass. |
| esxDOS stub           |      352 |      352 |      0 |       0 |    100% | 🟢 All tests pass. |
| esxDOS stub (symlinks, POSIX) |       13 |       13 |      0 |       0 |    100% | 🟢 All tests pass. |
| Quick snapshots: prune never follows a symlink (GH #321) |        2 |        2 |      0 |       0 |    100% | 🟢 All tests pass. |
| Video recorder (ffmpeg PATH lookup, POSIX) |        7 |        7 |      0 |       0 |    100% | 🟢 All tests pass. |
| PGO link-map parser (GH #416) |        4 |        4 |      0 |       0 |    100% | 🟢 All tests pass. |
| Input                 |      396 |      396 |      0 |       0 |    100% | 🟢 All tests pass. |
| Input (integration)   |       72 |       72 |      0 |       0 |    100% | 🟢 All tests pass. |
| Input (integration, native) |       19 |       19 |      0 |       0 |    100% | 🟢 All tests pass. |
| Phantom Typist        |       26 |       26 |      0 |       0 |    100% | 🟢 All tests pass. |
| CTC + Interrupts      |      141 |      141 |      0 |       0 |    100% | 🟢 All tests pass. |
| CTC (integration)     |       93 |       93 |      0 |       0 |    100% | 🟢 All tests pass. |
| Layer 2               |      188 |      188 |      0 |       0 |    100% | 🟢 All tests pass. |
| UART + I2C/RTC        |      112 |      112 |      0 |       0 |    100% | 🟢 All tests pass. |
| UART (integration)    |       38 |       38 |      0 |       0 |    100% | 🟢 All tests pass. |
| UART (integration, ESP) |        4 |        4 |      0 |       0 |    100% | 🟢 All tests pass. |
| UART (POSIX-only rows) |       71 |       71 |      0 |       0 |    100% | 🟢 All tests pass. |
| NextPi launcher + TCP link (all OSes) |      112 |      112 |      0 |       0 |    100% | 🟢 All tests pass. |
| ESP-01 socket transport |      250 |      250 |      0 |       0 |    100% | 🟢 All tests pass. |
| ESP-01 socket SIGPIPE (POSIX) |        2 |        2 |      0 |       0 |    100% | 🟢 All tests pass. |
| ESP-01 AT command engine |      532 |      532 |      0 |       0 |    100% | 🟢 All tests pass. |
| ESP-01 jnext UART adapter |       30 |       30 |      0 |       0 |    100% | 🟢 All tests pass. |
| ESP-01 jnext policy + wiring |      127 |      127 |      0 |       0 |    100% | 🟢 All tests pass. |
| DivMMC + SPI          |      159 |      159 |      0 |       0 |    100% | 🟢 All tests pass. |
| DivMMC (int, SRAM map) |       18 |       18 |      0 |       0 |    100% | 🟢 All tests pass. |
| Multiface (core)      |       58 |       58 |      0 |       0 |    100% | 🟢 All tests pass. |
| SD Card               |      104 |      104 |      0 |       0 |    100% | 🟢 All tests pass. |
| SD Card write journal (GH #470) |       30 |       30 |      0 |       0 |    100% | 🟢 All tests pass. |
| SD Card (POSIX-only rows) |       10 |       10 |      0 |       0 |    100% | 🟢 All tests pass. |
| SD ROM Extractor      |       48 |       48 |      0 |       0 |    100% | 🟢 All tests pass. |
| SD File Add (GH #269) |      183 |      183 |      0 |       0 |    100% | 🟢 All tests pass. |
| SD File Add (POSIX-only rows) |       19 |       19 |      0 |       0 |    100% | 🟢 All tests pass. |
| SD File Add (case-sensitive host) |        2 |        2 |      0 |       0 |    100% | 🟢 All tests pass. |
| FatFs glue cache (Linux) |        2 |        2 |      0 |       0 |    100% | 🟢 All tests pass. |
| FAT32 Image           |       29 |       29 |      0 |       0 |    100% | 🟢 All tests pass. |
| SD image lock (every target) |        5 |        5 |      0 |       0 |    100% | 🟢 All tests pass. |
| SD card carry-over + rescue verbs (GH #555) |       66 |       66 |      0 |       0 |    100% | 🟢 All tests pass. |
| SD card upgrade flow (GH #555) |       35 |       35 |      0 |       0 |    100% | 🟢 All tests pass. |
| SD card backup, go back, menu state (GH #555) |       24 |       24 |      0 |       0 |    100% | 🟢 All tests pass. |
| SD image lock (GH #555) |       23 |       23 |      0 |       0 |    100% | 🟢 All tests pass. |
| SD live change lock wiring (GH #555) |        6 |        6 |      0 |       0 |    100% | 🟢 All tests pass. |
| sdcard_file_extract_test |       41 |       41 |      0 |       0 |    100% | 🟢 All tests pass. ⚠ TODO: add "sdcard_file_extract_test" to the label map in refresh-subsystem-status.sh. |
| sdcard_card_ops_test  |       60 |       60 |      0 |       0 |    100% | 🟢 All tests pass. ⚠ TODO: add "sdcard_card_ops_test" to the label map in refresh-subsystem-status.sh. |
| sdcard_create_test    |       23 |       23 |      0 |       0 |    100% | 🟢 All tests pass. ⚠ TODO: add "sdcard_create_test" to the label map in refresh-subsystem-status.sh. |
| sdcard_create_posix_test |        6 |        6 |      0 |       0 |    100% | 🟢 All tests pass. ⚠ TODO: add "sdcard_create_posix_test" to the label map in refresh-subsystem-status.sh. |
| sdcard_manager_test   |       70 |       70 |      0 |       0 |    100% | 🟢 All tests pass. ⚠ TODO: add "sdcard_manager_test" to the label map in refresh-subsystem-status.sh. |
| sdcard_forward_test   |       14 |       14 |      0 |       0 |    100% | 🟢 All tests pass. ⚠ TODO: add "sdcard_forward_test" to the label map in refresh-subsystem-status.sh. |
| SD image lock (POSIX-only rows) |        2 |        2 |      0 |       0 |    100% | 🟢 All tests pass. |
| sdcard_file_extract_posix_test |        1 |        1 |      0 |       0 |    100% | 🟢 All tests pass. ⚠ TODO: add "sdcard_file_extract_posix_test" to the label map in refresh-subsystem-status.sh. |
| SD Card Provisioner   |      213 |      213 |      0 |       0 |    100% | 🟢 All tests pass. |
| SHA-256 backends (GH #459) |       15 |       15 |      0 |       0 |    100% | 🟢 All tests pass. |
| Minimal NextZXOS card builder (GH #458) |       43 |       43 |      0 |       0 |    100% | 🟢 All tests pass. |
| SD Card Provisioner (POSIX-only rows) |        4 |        4 |      0 |       0 |    100% | 🟢 All tests pass. |
| Warm start (GH #234)  |      130 |      130 |      0 |       0 |    100% | 🟢 All tests pass. |
| Warm start on a real card (GH #464) |        7 |        7 |      0 |       0 |    100% | 🟢 All tests pass. |
| instant_boot_test     |       40 |       40 |      0 |       0 |    100% | 🟢 All tests pass. ⚠ TODO: add "instant_boot_test" to the label map in refresh-subsystem-status.sh. |
| Snapshot container + descriptor (.jns, GH #27) |      299 |      299 |      0 |       0 |    100% | 🟢 All tests pass. |
| Snapshot SD identity (.jns, GH #27 S7) |       35 |       35 |      0 |       0 |    100% | 🟢 All tests pass. |
| Second SD card in a .jns (GH #505) |       20 |       20 |      0 |       0 |    100% | 🟢 All tests pass. |
| Snapshot/warm start: no whole-card read (GH #396) |        5 |        5 |      0 |       0 |    100% | 🟢 All tests pass. |
| Snapshot: non-UTF-8 host path does not abort a save (GH #401) |        4 |        4 |      0 |       0 |    100% | 🟢 All tests pass. |
| Sprites               |      212 |      212 |      0 |       0 |    100% | 🟢 All tests pass. |
| Compositor            |      257 |      257 |      0 |       0 |    100% | 🟢 All tests pass. |
| Compositor (int)      |       92 |       92 |      0 |       0 |    100% | 🟢 All tests pass. |
| full_border_test      |        7 |        7 |      0 |       0 |    100% | 🟢 All tests pass. ⚠ TODO: add "full_border_test" to the label map in refresh-subsystem-status.sh. |
| ULA Video             |      174 |      174 |      0 |       0 |    100% | 🟢 All tests pass. |
| ULA Video (int)       |       20 |       20 |      0 |       0 |    100% | 🟢 All tests pass. |
| Floating Bus          |       59 |       59 |      0 |       0 |    100% | 🟢 All tests pass. |
| VideoTiming           |      133 |      133 |      0 |       0 |    100% | 🟢 All tests pass. |
| Contention            |      323 |      323 |      0 |       0 |    100% | 🟢 All tests pass. |
| I/O Port Dispatch     |      132 |      132 |      0 |       0 |    100% | 🟢 All tests pass. |
| Audio (AY+DAC+Beeper) |      179 |      179 |      0 |       0 |    100% | 🟢 All tests pass. |
| AY/TurboSound caches  |       19 |       19 |      0 |       0 |    100% | 🟢 All tests pass. |
| Audio (Pi I2S source, POSIX) |       28 |       28 |      0 |       0 |    100% | 🟢 All tests pass. |
| Audio (NextREG)       |       82 |       82 |      0 |       0 |    100% | 🟢 All tests pass. |
| Audio (port dispatch) |       23 |       23 |      0 |       0 |    100% | 🟢 All tests pass. |
| Audio (pacing)        |       58 |       58 |      0 |       0 |    100% | 🟢 All tests pass. |
| Audio (device fill)   |       39 |       39 |      0 |       0 |    100% | 🟢 All tests pass. |
| Audio (capture)       |       22 |       22 |      0 |       0 |    100% | 🟢 All tests pass. |
| Audio (host gain)     |       11 |       11 |      0 |       0 |    100% | 🟢 All tests pass. |
| Audio (subsystem gains) |       26 |       26 |      0 |       0 |    100% | 🟢 All tests pass. |
| Present cadence       |       34 |       34 |      0 |       0 |    100% | 🟢 All tests pass. |
| Render-skip policy    |       14 |       14 |      0 |       0 |    100% | 🟢 All tests pass. |
| run_end_test          |       11 |       11 |      0 |       0 |    100% | 🟢 All tests pass. ⚠ TODO: add "run_end_test" to the label map in refresh-subsystem-status.sh. |
| Screenshot output (PNG/.SCR) |       24 |       24 |      0 |       0 |    100% | 🟢 All tests pass. |
| Bug report writer: zip, RAM rule, privacy, decoded state (GH #492) |       40 |       40 |      0 |       0 |    100% | 🟢 All tests pass. |
| Bug report viewer tools/jnext-bug-view.py (GH #492) |       19 |       19 |      0 |       0 |    100% | 🟢 All tests pass. |
| Emulator Boot         |      134 |      134 |      0 |       0 |    100% | 🟢 All tests pass. |
| Emulator Boot (ESP thread) |        4 |        4 |      0 |       0 |    100% | 🟢 All tests pass. |
| GUI Preferences (Apply Policy) |       21 |       21 |      0 |       0 |    100% | 🟢 All tests pass. |
| Fullscreen Sync (GH #404) |       11 |       11 |      0 |       0 |    100% | 🟢 All tests pass. |
| Recent Files logic (GH #406) |       26 |       26 |      0 |       0 |    100% | 🟢 All tests pass. |
| Recent Files symlinks (GH #406) |        8 |        8 |      0 |       0 |    100% | 🟢 All tests pass. |
| Debugger Window Attach |       32 |       32 |      0 |       0 |    100% | 🟢 All tests pass. |
| Debugger T-State Counter |       11 |       11 |      0 |       0 |    100% | 🟢 All tests pass. |
| Debugger Dock Layout (GH #377) |       12 |       12 |      0 |       0 |    100% | 🟢 All tests pass. |
| Debugger CPU Register Edit (GH #368) |        8 |        8 |      0 |       0 |    100% | 🟢 All tests pass. |
| Debugger Navigation History (GH #366) |        8 |        8 |      0 |       0 |    100% | 🟢 All tests pass. |
| Pointer Capture       |       94 |       94 |      0 |       0 |    100% | 🟢 All tests pass. |
| Frame-deadline scheduler |       47 |       47 |      0 |       0 |    100% | 🟢 All tests pass. |
| Fast Boot (GH #499, #544) |       33 |       33 |      0 |       0 |    100% | 🟢 All tests pass. |
| Frame-tick sequencer (wiring) |      118 |      118 |      0 |       0 |    100% | 🟢 All tests pass. |
| Tick-delivery stats   |       32 |       32 |      0 |       0 |    100% | 🟢 All tests pass. |
| Output files hook (GH #553) |        4 |        4 |      0 |       0 |    100% | 🟢 All tests pass. |
| Achieved-speed report |       36 |       36 |      0 |       0 |    100% | 🟢 All tests pass. |
| Host key minimum-hold latch |      185 |      185 |      0 |       0 |    100% | 🟢 All tests pass. |
| SdlApp tick (frame loop) |       18 |       18 |      0 |       0 |    100% | 🟢 All tests pass. |
| Browser frame gate and refusals |       30 |       30 |      0 |       0 |    100% | 🟢 All tests pass. |
| Browser JavaScript API |       41 |       41 |      0 |       0 |    100% | 🟢 All tests pass. |
| SDL Pointer Release (GH #365) |       11 |       11 |      0 |       0 |    100% | 🟢 All tests pass. |
| SDL upgrade offer box (GH #476) |        6 |        6 |      0 |       0 |    100% | 🟢 All tests pass. |
| SDL window title (version) |        3 |        3 |      0 |       0 |    100% | 🟢 All tests pass. |
| SDL window follows the picture size |        2 |        2 |      0 |       0 |    100% | 🟢 All tests pass. |
| SIGINT/SIGTERM quit request |       14 |       14 |      0 |       0 |    100% | 🟢 All tests pass. |
| Logging               |       22 |       22 |      0 |       0 |    100% | 🟢 All tests pass. |
| Logging (gate)        |       27 |       27 |      0 |       0 |    100% | 🟢 All tests pass. |
| CLI options / docs    |       56 |       56 |      0 |       0 |    100% | 🟢 All tests pass. |
| update_check_test     |       15 |       15 |      0 |       0 |    100% | 🟢 All tests pass. ⚠ TODO: add "update_check_test" to the label map in refresh-subsystem-status.sh. |
| CLI options (real binary) |       40 |       40 |      0 |       0 |    100% | 🟢 All tests pass. |
| jnext.conf key table (GH #417) |       36 |       36 |      0 |       0 |    100% | 🟢 All tests pass. |
| Video recorder (ffmpeg cmd) |       46 |       46 |      0 |       0 |    100% | 🟢 All tests pass. |
| Video recorder (child process) |        9 |        9 |      0 |       0 |    100% | 🟢 All tests pass. |
| NEX loader (screen ingest) |      179 |      179 |      0 |       0 |    100% | 🟢 All tests pass. |
| NEX loader (V1.3)     |      118 |      118 |      0 |       0 |    100% | 🟢 All tests pass. |
| Extended NEX streaming |       64 |       64 |      0 |       0 |    100% | 🟢 All tests pass. |
| TAP loader (container) |      106 |      106 |      0 |       0 |    100% | 🟢 All tests pass. |
| TAP loader (auto play/stop) |       16 |       16 |      0 |       0 |    100% | 🟢 All tests pass. |
| ZIP program archives  |      114 |      114 |      0 |       0 |    100% | 🟢 All tests pass. |
| Cycle batching equivalence (fixtures) |       23 |       23 |      0 |       0 |    100% | 🟢 All tests pass. |
| Cycle batching equivalence (peripherals) |       38 |       38 |      0 |       0 |    100% | 🟢 All tests pass. |
| Raster-poll batch equivalence (engaged cases) |       13 |       13 |      0 |       0 |    100% | 🟢 All tests pass. |
| Raster-poll batch equivalence (gates and refusals) |       15 |       15 |      0 |       0 |    100% | 🟢 All tests pass. |
| Raster-poll batch equivalence (ESP and debugger client) |        1 |        1 |      0 |       0 |    100% | 🟢 All tests pass. |
| Raster-poll batch equivalence (ESP, native builds) |        1 |        1 |      0 |       0 |    100% | 🟢 All tests pass. |
| Raster-poll batch equivalence (NextZXOS Guide viewer) |        1 |        1 |      0 |       0 |    100% | 🟢 All tests pass. |
| Raster-poll batch switch |        3 |        3 |      0 |       0 |    100% | 🟢 All tests pass. |
| Costly-optimisation registry |        6 |        6 |      0 |       0 |    100% | 🟢 All tests pass. |
| Cycle batching equivalence (ESP and debugger client) |       13 |       13 |      0 |       0 |    100% | 🟢 All tests pass. |
| Cycle batching equivalence (ESP, native builds) |        3 |        3 |      0 |       0 |    100% | 🟢 All tests pass. |
| sdcard_live_change_test |        2 |        2 |      0 |       0 |    100% | 🟢 All tests pass. ⚠ TODO: add "sdcard_live_change_test" to the label map in refresh-subsystem-status.sh. |
| Call-stack tracker fetch feed |       21 |       21 |      0 |       0 |    100% | 🟢 All tests pass. |
| Call-stack tracker rebuild |       11 |       11 |      0 |       0 |    100% | 🟢 All tests pass. |
| Debugger idle-block gate |       16 |       16 |      0 |       0 |    100% | 🟢 All tests pass. |
| Cycle batching equivalence (cold boot) |        2 |        2 |      0 |       0 |    100% | 🟢 All tests pass. |
| Cycle batching equivalence (NEX corpus 1/8) |        6 |        6 |      0 |       0 |    100% | 🟢 All tests pass. |
| Cycle batching equivalence (NEX corpus 2/8) |        6 |        6 |      0 |       0 |    100% | 🟢 All tests pass. |
| Cycle batching equivalence (NEX corpus 3/8) |        6 |        6 |      0 |       0 |    100% | 🟢 All tests pass. |
| Cycle batching equivalence (NEX corpus 4/8) |        6 |        6 |      0 |       0 |    100% | 🟢 All tests pass. |
| Cycle batching equivalence (NEX corpus 5/8) |        6 |        6 |      0 |       0 |    100% | 🟢 All tests pass. |
| Cycle batching equivalence (NEX corpus 6/8) |        6 |        6 |      0 |       0 |    100% | 🟢 All tests pass. |
| Cycle batching equivalence (NEX corpus 7/8) |        5 |        5 |      0 |       0 |    100% | 🟢 All tests pass. |
| Cycle batching equivalence (NEX corpus 8/8) |        5 |        5 |      0 |       0 |    100% | 🟢 All tests pass. |
| TZX loader (container) |      198 |      198 |      0 |       0 |    100% | 🟢 All tests pass. |
| Tape SAVE TZX/WAV (GH #89) |       61 |       61 |      0 |       0 |    100% | 🟢 All tests pass. |
| Snapshot IM latch (NR 0xC0) |        4 |        4 |      0 |       0 |    100% | 🟢 All tests pass. |
| Loading .sna/.szx/.z80 selects the saved machine (GH #323) |       26 |       26 |      0 |       0 |    100% | 🟢 All tests pass. |
| POK trainers (.pok, GH #381) |       61 |       61 |      0 |       0 |    100% | 🟢 All tests pass. |
| DMA                   |      405 |      405 |      0 |       0 |    100% | 🟢 All tests pass. |
| Tilemap               |      113 |      113 |      0 |       0 |    100% | 🟢 All tests pass. |
| Tilemap raster splits |       12 |       12 |      0 |       0 |    100% | 🟢 All tests pass. |
| LoRes                 |       57 |       57 |      0 |       0 |    100% | 🟢 All tests pass. |
| LoRes (integration)   |        2 |        2 |      0 |       0 |    100% | 🟢 All tests pass. |
| NMI Source Pipeline   |       77 |       77 |      0 |       0 |    100% | 🟢 All tests pass. |
| NMI (integration)     |       10 |       10 |      0 |       0 |    100% | 🟢 All tests pass. |
| --no-sdcard: a NEX with no SD card and no ROMs (GH #540) |       13 |       13 |      0 |       0 |    100% | 🟢 All tests pass. |
| Atic Atac NMI         |        4 |        4 |      0 |       0 |    100% | 🟢 All tests pass. |
| Raw binary --inject   |       17 |       17 |      0 |       0 |    100% | 🟢 All tests pass. |
| Profiler              |       32 |       32 |      0 |       0 |    100% | 🟢 All tests pass. |
| Resume Guard          |       11 |       11 |      0 |       0 |    100% | 🟢 All tests pass. |
| src/debug Qt-free lint (GH #278) |       13 |       13 |      0 |       0 |    100% | 🟢 All tests pass. |
| Debugger Step Out     |       56 |       56 |      0 |       0 |    100% | 🟢 All tests pass. |
| Source maps + symbols |      131 |      131 |      0 |       0 |    100% | 🟢 All tests pass. |
| Source debugging (skoolkit/Ghidra export) |       49 |       49 |      0 |       0 |    100% | 🟢 All tests pass. |
| z88dk -debug map adapter |      157 |      157 |      0 |       0 |    100% | 🟢 All tests pass. |
| z88dk --list listing adapter |       47 |       47 |      0 |       0 |    100% | 🟢 All tests pass. |
| z88dk CDB record decoder |       55 |       55 |      0 |       0 |    100% | 🟢 All tests pass. |
| C value formatting (frames and values) |      125 |      125 |      0 |       0 |    100% | 🟢 All tests pass. |
| Source debugging (backend) |      539 |      539 |      0 |       0 |    100% | 🟢 All tests pass. |
| Source debugging (POSIX file types) |       11 |       11 |      0 |       0 |    100% | 🟢 All tests pass. |
| Debugger Backend (GH #276) |     1650 |     1650 |      0 |       0 |    100% | 🟢 All tests pass. |
| Audio (debugger introspection, GH #529) |      333 |      333 |      0 |       0 |    100% | 🟢 All tests pass. |
| Debugger target seam (epic #486) |      176 |      176 |      0 |       0 |    100% | 🟢 All tests pass. |
| Startup stop (--debugger, --break-at, GH #548) |       49 |       49 |      0 |       0 |    100% | 🟢 All tests pass. |
| Start-up error box (GH #555) |       13 |       13 |      0 |       0 |    100% | 🟢 All tests pass. |
| Debugger persistent BPs |       22 |       22 |      0 |       0 |    100% | 🟢 All tests pass. |
| magic_script_test     |       41 |       41 |      0 |       0 |    100% | 🟢 All tests pass. ⚠ TODO: add "magic_script_test" to the label map in refresh-subsystem-status.sh. |
| Debugger I/O Watchpoints |       25 |       25 |      0 |       0 |    100% | 🟢 All tests pass. |
| Debugger BP Enable/Disable |       23 |       23 |      0 |       0 |    100% | 🟢 All tests pass. |
| Debugger resume step-off |       19 |       19 |      0 |       0 |    100% | 🟢 All tests pass. |
| Raster State (beam + ULA fetch) |       86 |       86 |      0 |       0 |    100% | 🟢 All tests pass. |
| Debugger socket transport (GH #287) |       90 |       90 |      0 |       0 |    100% | 🟢 All tests pass. |
| Browser page debug channel (GH #545) |       16 |       16 |      0 |       0 |    100% | 🟢 All tests pass. |
| DZRP remote debugger adapter (GH #12) |      170 |      170 |      0 |       0 |    100% | 🟢 All tests pass. |
| DZRP remote debugger client (GH #511) |       90 |       90 |      0 |       0 |    100% | 🟢 All tests pass. |
| remote_target_test    |      373 |      373 |      0 |       0 |    100% | 🟢 All tests pass. ⚠ TODO: add "remote_target_test" to the label map in refresh-subsystem-status.sh. |
| remote_session_test   |       13 |       13 |      0 |       0 |    100% | 🟢 All tests pass. ⚠ TODO: add "remote_session_test" to the label map in refresh-subsystem-status.sh. |
| GDB RSP remote debugger adapter (GH #281) |      126 |      126 |      0 |       0 |    100% | 🟢 All tests pass. |
| Debugger DSL front end (GH #26) |      311 |      311 |      0 |       0 |    100% | 🟢 All tests pass. |
| Debugger DSL evaluator (GH #26) |       81 |       81 |      0 |       0 |    100% | 🟢 All tests pass. |
| Debugger DSL engine (GH #26) |      184 |      184 |      0 |       0 |    100% | 🟢 All tests pass. |
| Debugger session recorder (GH #20) |       35 |       35 |      0 |       0 |    100% | 🟢 All tests pass. |
| Breakpoint file codec (GH #376) |       49 |       49 |      0 |       0 |    100% | 🟢 All tests pass. |
| ZRCP remote debugger adapter (GH #280) |      253 |      253 |      0 |       0 |    100% | 🟢 All tests pass. |
| CRT display effect rules (pure) |       22 |       22 |      0 |       0 |    100% | 🟢 All tests pass. |
| GUI Preferences (AppConfig) |      199 |      199 |      0 |       0 |    100% | 🟢 All tests pass. |
| Audio gain configuration |       22 |       22 |      0 |       0 |    100% | 🟢 All tests pass. |
| Audio gain Preferences |       10 |       10 |      0 |       0 |    100% | 🟢 All tests pass. |
| Mouse Release Gesture (GH #365) |       23 |       23 |      0 |       0 |    100% | 🟢 All tests pass. |
| Present count (widget) |       27 |       27 |      0 |       0 |    100% | 🟢 All tests pass. |
| GUI frame timer (single-shot, GH #155) |        6 |        6 |      0 |       0 |    100% | 🟢 All tests pass. |
| ESP-01 status cell (GUI) |       15 |       15 |      0 |       0 |    100% | 🟢 All tests pass. |
| --no-sdcard in the window (GH #540) |        4 |        4 |      0 |       0 |    100% | 🟢 All tests pass. |
| File menu: SD card set actions (GH #555) |       27 |       27 |      0 |       0 |    100% | 🟢 All tests pass. |
| sdcard_manager_window_test |       96 |       96 |      0 |       0 |    100% | 🟢 All tests pass. ⚠ TODO: add "sdcard_manager_window_test" to the label map in refresh-subsystem-status.sh. |
| File > Save Bug Report... in the window (GH #492) |        6 |        6 |      0 |       0 |    100% | 🟢 All tests pass. |
| NEX V1.3 GUI warning dialog |        4 |        4 |      0 |       0 |    100% | 🟢 All tests pass. |
| Finder/desktop file open (GUI) |       14 |       14 |      0 |       0 |    100% | 🟢 All tests pass. |
| POK Trainers GUI dialog (GH #381) |       17 |       17 |      0 |       0 |    100% | 🟢 All tests pass. |
| tape_browser_dialog_test |       10 |       10 |      0 |       0 |    100% | 🟢 All tests pass. ⚠ TODO: add "tape_browser_dialog_test" to the label map in refresh-subsystem-status.sh. |
| RZX Menus             |       16 |       16 |      0 |       0 |    100% | 🟢 All tests pass. |
| GUI load-failure dialogs |       60 |       60 |      0 |       0 |    100% | 🟢 All tests pass. |
| Recent Files menu (GH #406) |       58 |       58 |      0 |       0 |    100% | 🟢 All tests pass. |
| Esc/BREAK + fullscreen routing |        6 |        6 |      0 |       0 |    100% | 🟢 All tests pass. |
| Host hotkeys on Alt (Ctrl to guest) |       74 |       74 |      0 |       0 |    100% | 🟢 All tests pass. |
| Main-window menu mnemonics |        5 |        5 |      0 |       0 |    100% | 🟢 All tests pass. |
| floppy_menu_test      |       13 |       13 |      0 |       0 |    100% | 🟢 All tests pass. ⚠ TODO: add "floppy_menu_test" to the label map in refresh-subsystem-status.sh. |
| update_check_ui_test  |        6 |        6 |      0 |       0 |    100% | 🟢 All tests pass. ⚠ TODO: add "update_check_ui_test" to the label map in refresh-subsystem-status.sh. |
| macOS host shortcuts on Command (GH #403) |       40 |       40 |      0 |       0 |    100% | 🟢 All tests pass. |
| macOS host shortcuts, default args (GH #403) |        6 |        6 |      0 |       0 |    100% | 🟢 All tests pass. |
| Main-window Pause (Alt+U, Pause key) |       19 |       19 |      0 |       0 |    100% | 🟢 All tests pass. |
| Joystick controller picker (Input menu, Preferences) |       14 |       14 |      0 |       0 |    100% | 🟢 All tests pass. |
| Shifted symbols reach the guest |       22 |       22 |      0 |       0 |    100% | 🟢 All tests pass. |
| Window scale + fullscreen geometry |       12 |       12 |      0 |       0 |    100% | 🟢 All tests pass. |
| CRT display effect (widget, settings, menu) |       50 |       50 |      0 |       0 |    100% | 🟢 All tests pass. |
| Main-window title (version) |        6 |        6 |      0 |       0 |    100% | 🟢 All tests pass. |
| GUI light/dark scheme (GH #363) |       28 |       28 |      0 |       0 |    100% | 🟢 All tests pass. |
| GUI scheme: private bus dies with the suite (GH #414) |        2 |        2 |      0 |       0 |    100% | 🟢 All tests pass. |
| SD-card/NextPi download dialog (GH #358) |       20 |       20 |      0 |       0 |    100% | 🟢 All tests pass. |
| Quit runs closeEvent cleanup |       12 |       12 |      0 |       0 |    100% | 🟢 All tests pass. |
| Toolbar SVG icon set + icon lint |       28 |       28 |      0 |       0 |    100% | 🟢 All tests pass. |
| GUI Preferences (Apply) |      117 |      117 |      0 |       0 |    100% | 🟢 All tests pass. |
| Debugger Video Panel  |      122 |      122 |      0 |       0 |    100% | 🟢 All tests pass. |
| Debugger Audio Panel  |       98 |       98 |      0 |       0 |    100% | 🟢 All tests pass. |
| Debugger Quit Gate    |       11 |       11 |      0 |       0 |    100% | 🟢 All tests pass. |
| Debugger persist. BP (GUI) |       18 |       18 |      0 |       0 |    100% | 🟢 All tests pass. |
| Debugger HALT batch (GUI) |        4 |        4 |      0 |       0 |    100% | 🟢 All tests pass. |
| Debugger data per panel (GUI) |       28 |       28 |      0 |       0 |    100% | 🟢 All tests pass. |
| Debugger Inspection Reads |       18 |       18 |      0 |       0 |    100% | 🟢 All tests pass. |
| Debugger Window Sizing |       42 |       42 |      0 |       0 |    100% | 🟢 All tests pass. |
| Debugger Window Growing |       14 |       14 |      0 |       0 |    100% | 🟢 All tests pass. |
| Debugger Dockable Panels (GH #377, GUI) |       26 |       26 |      0 |       0 |    100% | 🟢 All tests pass. |
| Debugger Accelerators |        8 |        8 |      0 |       0 |    100% | 🟢 All tests pass. |
| Debugger Key Bindings |       48 |       48 |      0 |       0 |    100% | 🟢 All tests pass. |
| Debugger Menus        |       83 |       83 |      0 |       0 |    100% | 🟢 All tests pass. |
| debugger_capabilities_test |      130 |      130 |      0 |       0 |    100% | 🟢 All tests pass. ⚠ TODO: add "debugger_capabilities_test" to the label map in refresh-subsystem-status.sh. |
| remote_target_dialog_test |       42 |       42 |      0 |       0 |    100% | 🟢 All tests pass. ⚠ TODO: add "remote_target_dialog_test" to the label map in refresh-subsystem-status.sh. |
| Debugger Disasm Copy  |       44 |       44 |      0 |       0 |    100% | 🟢 All tests pass. |
| Debugger Panels (GH #278) |      238 |      238 |      0 |       0 |    100% | 🟢 All tests pass. |
| Debugger Verbs (GH #278) |      203 |      203 |      0 |       0 |    100% | 🟢 All tests pass. |
| Debugger Source panel |      301 |      301 |      0 |       0 |    100% | 🟢 All tests pass. |
| Debugger Variables panel |       55 |       55 |      0 |       0 |    100% | 🟢 All tests pass. |
| **Total**             | **21154**| **21154**|  **0** |   **0** | **100%**| 🟢 All tests pass. |

**SKIP:** A row its suite could not exercise on the host that ran it. A SKIP fails the run (owner, 2026-10-06). A planned row whose feature does not exist yet is PLANNED in its `*-TEST-PLAN-DESIGN.md`, not a SKIP.
