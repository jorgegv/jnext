# JNEXT — Feature List

One line per feature. Details are in the user guide (`doc/user-guide`) and the developer guide (`doc/developer-guide`).

## Machine emulation
- ZX Spectrum 48K, 128K, +2A/+3, Pentagon 128 and ZX Spectrum Next machine types
- Choice of the emulated Next board: issue 2, 4 or 5 (KS1, KS2, KS3), with `--board` or in Preferences
- 4 MB of RAM on the issue 5 (KS3) board, reached by config mode and the zxnDDMA physical address
- +3 floppy disks on the issue 5 (KS3) board: a uPD765A with two drives, DSK and extended DSK images, with the layouts copy protections use (sector copies, weak sectors, odd sizes, long tracks) (`--floppy`, `--disk-a`, `--disk-b`); the +3 starts and reads them as is, files are written only on request
- Pentagon personality on the Next (`--machine pentagon`): 128K ROM and paging, uncontended 50 Hz timing, Covox on 0xFB
- **Native NextZXOS cold boot** through the authentic FPGA chain (bootrom → TBBLUE.FW → NextZXOS) from an SD card image
- Fast boot: a plain Next start runs its first 15 seconds at full speed with the sound off, until any key, optionally with the screen hidden until it ends (`--fast-boot SECONDS`, Preferences > Startup)
- Instant boot: a plain Next starts from a recording of the firmware boot, straight into NextZXOS, which runs its autoexec live (`--instant-boot`, Preferences > Startup)
- FUSE-based Z80 core with all standard opcodes (100% pass rate on FUSE test suite)
- All 26 Z80N extended opcodes (NEXTREG, MUL, LDIRX, barrel shifts, etc.)
- Accurate memory contention for 48K, 128K, and +3 timing models
- IM1/IM2 interrupt controller with all 14 Next interrupt levels
- Z80 CTC, UART, DMA, SPI, I2C/RTC peripherals (VHDL-verified)
- Host USB gamepads (hot-plug) mapped to the Next's two joystick connectors (Kempston/Sinclair/Cursor/MD via NR 0x05)
- Per-connector joystick source: a chosen controller, the host cursor keys + Space, or None (`--joy1-source`/`--joy2-source`, Input menu, Preferences)
- Remembered controller identity per connector, so identical pads are told apart (`--joy1-device`/`--joy2-device`)
- Gamepad mappings file in SDL gamecontrollerdb.txt format to correct a controller's layout (`--gamepad-mappings`, Preferences > Input)
- DivMMC with 8KB SRAM, automap, and SD card image mounting
- Live SD-card change without a reset: File > Insert SD Card Image / Eject SD Card, or `--delayed-sdcard-insert-frames N FILE` headless
- Second SD card slot (D: in NextZXOS): `--sdcard2 FILE`, with `--sdcard2-readonly` and `--sdcard2-writes`
- SD card upgrades keep your files: a newer NextZXOS is offered (File > Upgrade SD Card..., `--sdcard-upgrade yes|fresh|ask|no|never`), the files you added or changed and your `--sdcard-writes` files are carried over, the old card is kept as a backup you can go back to (File > Go Back..., `--sdcard-go-back`) or delete (`--sdcard-delete-backup`); an older jnext leaves a newer card alone
- Rescue commands for the card: `--sdcard-writes-flatten OUT` (a plain image with your writes applied), `--sdcard-export-changes DIR` (your files as ordinary files plus `CHANGES.txt`) and `--sdcard-import-changes DIR` (into another card or a writes file)
- SD Card File Manager (File menu or the toolbar): browse the card in either slot beside a host folder, copy, move (Shift), rename, delete and make folders both ways with the mouse or drag and drop, on the running machine with no pause and no restart (it sees the change when it next reads the folder); the window follows the card, warns when an image with a writes file is changed from outside; remembers its folders; a single-pane style (Preferences) shows only the card, with drag and drop to and from the system's file browser; files and folders dropped on the emulator window can be run or copied to a chosen folder of the card; **New Card Image...** makes an empty FAT32 card of 64 MB to 32 GB, stored sparse (also `--sdcard-create`)
- One card, one jnext: a second jnext on the same SD image or writes file is refused (a lock that dies with its holder); the test suites use their own card and never touch yours
- Start-up errors of a windowed jnext appear in a window as well as on stderr
- Web page: `keepWrites` saves made on an older NextZXOS card are reset after a NextZXOS update, with an `onNotice('card-writes-reset', ...)` callback
- Floating bus emulation (48K/128K modes)
- Pentagon-512 / Pentagon-1024 paging modes via NextREG NR 0x8F

## Video
- ULA: standard 48K pixel+attribute, Timex hi-colour (8×1 attributes), Timex hi-res (512×192)
- Layer 2: 256×192, 320×256, and 640×256 resolutions at 8-bit colour
- Hardware sprites: 128 sprites, 16×16 pixels, 8-bit/4-bit colour, scaling ×1/×2/×4/×8
- Composite sprites (anchor + relative for larger objects)
- Tilemap: 40×32 and 80×32 modes, 4bpp/1bpp patterns, hardware scroll
- Tilemap per-scanline switching of map, tile definitions, default attribute, transparency index and clip window
- LoRes 128×96: 8-bit colour and Radastan 4-bit modes, X/Y hardware scroll, palette offset
- Copper co-processor: WAIT/MOVE instructions, per-scanline register writes
- 6-mode layer compositor (SLU/LSU/SUL/LUS/USL/ULS priority)
- Border colour changes at their raster position (8-pixel cells, per pixel on Pentagon timing): tape loading stripes and mid-line border effects
- Nirvana/BIFROST-class multicolour: per-scanline, column-accurate attribute racing (FUSE-verified)
- Runtime NR 0x03 machine-timing changes re-derive the full video timing at the frame edge, incl. Pentagon timing

## Palettes
- 8 palettes (ULA/Layer2/Sprite/Tilemap × first/second), 256 entries each
- 9-bit RGB colour (512 possible colours), full NextREG palette control
- Authentic default ULA colours from the boot chain, on every machine type and for `--load`ed programs
- Bright magenta no longer collides with the default transparency colour

## Audio
- AY-3-8910 / YM2149 × 3 (TurboSound), with tone, noise, envelope, and stereo panning
- 4-channel 8-bit DAC (Soundrive/Specdrum/Covox)
- Beeper (EAR/MIC)
- SDL audio output at 44100 Hz stereo
- Direct 44.1 kHz stereo PCM WAV recording (`--wav-record`), including headless runs and sibling-NEX chaining
- Timestamped physical DAC write tracing (`--dac-trace` CSV)
- Master host gain (`--audio-gain-db`) plus per-subsystem gains for beeper, AY #0/#1/#2 and DAC (`--audio-gain-beeper-db`, `--audio-gain-ay0-db`/`ay1`/`ay2`, `--audio-gain-dac-db`; also in Preferences)

## Networking (emulated ESP-01 Wi-Fi)
- Real outbound TCP and UDP connections from guest programs through an emulated ESP-01 on UART 0, using the standard AT commands (user guide: Networking)
- Verified against the real NXtel BBS (via the NextZXOS Browser) and the `newt` dot command reading `pool.ntp.org`
- Off by default: `--esp` enables it, `--no-esp` forces it off over a saved preference
- Optional host allowlist: repeatable `--esp-allow HOST`
- Settings > Preferences > Network makes the Wi-Fi settings permanent
- Always refused: loopback, link-local, cloud-metadata, unspecified and multicast addresses; LAN (RFC1918) stays reachable
- Every connection opened, refused or failed is logged, with a GUI status cell showing the state
- Server mode: guests can listen for inbound connections (`AT+CIPMUX`, `AT+CIPSERVER`), loopback by default, `--esp-listen-address` widens it
- Server housekeeping: up to four inbound connections, `AT+CIPCLOSE=<id>` drops one, `AT+CIPSTO` sets the idle timeout
- The Next's documented WiFi setup session works (`AT+CWMODE`, `AT+CWLAP`, `AT+CWJAP`, `AT+CWQAP`)
- `AT+CIPSTATUS` lists live connections; the query forms of `AT+CIPMUX`, `AT+CIPSERVER` and `AT+UART_CUR`/`_DEF` answer
- `AT+CIPDOMAIN` resolves a name without connecting, under the same allowlist and address policy
- `AT+PING` pings in process on an unprivileged ICMP socket (works in the Flatpak), under the same rules
- SNTP against a real time server (`AT+CIPSNTPCFG`, `AT+CIPSNTPTIME?`), deliberately ignoring `--rtc`
- Configurable station address: `--esp-ip-address ADDR`
- Station address that changes across an outage: `--esp-ip-address-after ADDR`
- Schedulable WiFi outage: `--esp-delayed-disassociate-frames N`, `--esp-delayed-associate-frames N`
- Transparent (passthrough) mode, `AT+CIPMODE=1` with the `+++` escape, so `.nbnget` works; no TLS
- Downloads paced at the UART's real baud rate

## Experimental core 3.03.03
- `--experimental-core-30303`: 28 MHz zero wait states and the zxnDDMA (extended 22-bit physical addressing, 4 MB on issue 5 and 2 MB on the other boards, 2D transfers, fill, transparent byte, Layer 2 X,Y destination on port 0x6B), the `NEXTREG A,n` read instruction (`ED C7 n`) and the NR 0x07 turbo timings (interim, from measurements); NextReg 0x01/0x0E report 3.03.03; unsupported, off by default

## File format support
- NEX (v1.0/1.1/1.2): direct page loading, Layer 2 screen/palette, host-backed streaming for self-streaming NEX applications
- NEX saving (V1.2: PC/SP/border/RAM banks)
- NEX V1.3 loading (Ped7g's extended format): new loading screens, copper block, optional CRC-32C check, extended header fields
- NEX V1.3 is gated behind an explicit opt-in: `--experimental-nex-v1.3` at the CLI, a warning dialog in the GUI
- `--nex-args "LINE"`: argument line for a NEX V1.3 program, delivered in its CLI buffer
- esxDOS answers for a directly loaded NEX: default drive, `run NAME.nex` chain-loading, in-memory file I/O, errors for other calls
- `--esxdos-stub` gives the same esxDOS answers to programs loaded any other way
- Host directory for a directly loaded program: `--esxdos-stub-root DIR`, or with `--esxdos-stub` the NEX's own directory by default, serves real host files through the esxDOS file and directory calls, including block streaming (`DISK_FILEMAP`/`DISK_STRMSTART`/`DISK_STRMEND`), so streaming games run
- `--esxdos-stub-writable` allows guest writes to that host directory (read-only by default): create, write, truncate, delete (wildcards), rename, make and remove directories, set the read-only bit, answered as NextZXOS 2.10 does (a kept probe NEX and its recording are the oracle)
- `--no-sdcard` runs a directly loaded NEX with no SD card at all (no NextZXOS, no ROMs, nothing downloaded): its files come from the esxDOS stand-in, and the first ROM code it runs is reported with the address and the likely cause (IM 1, `RST $10`)
- `M_GETERR` gives the text of an esxDOS error code to a directly loaded NEX
- The host directory is for NEX programs and dot commands only, not for a booted NextZXOS (user guide: Host files for a directly loaded program)
- Warm start (Next only, the default for `--load` of a `.nex`): the program runs on a cached recording of a real firmware boot
- `--warm-start-regenerate` forces a fresh warm-start recording after the card's firmware changes
- SNA: 48K and 128K snapshots with full register and paging restore
- SNA saving follows the machine (48K or 128K form); formats that cannot describe the state are refused with a pointer to `.szx` or `.jns`
- SZX: load (zlib-compressed RAM, AY registers) and save (full RAM, CPU, paging, border, AY registers) for 48K/128K/Pentagon 128/+2A/+3
- SZX loading runs the file on the machine its header names (incl. NTSC 48K at 60 Hz)
- Z80: v1/v2/v3 snapshots, 48K and 128K, compressed and uncompressed pages, full register and paging restore
- JNS (`.jns`): jnext's own whole-machine snapshot and the only format that can represent a Next (ZIP of named JSON subsystems; `--snapshot-compression off`)
- JNS restores the machine type it was saved as, whatever `--machine` says
- JNS records the SD card's identity and refuses a different card (`--snapshot-mode force` overrides, `strict` turns warnings into refusals)
- Snapshot saving (`.jns`/`.sna`/`.szx`/`.nex`) via File > Save Snapshot... (Alt+Shift+S) or `--delayed-snapshot FILE` headless
- A format that cannot represent the machine is refused with a reason, never written lossily
- TAP: fast-load via a ROM trap plus real-time EAR bit simulation
- Instant `LOAD ""` autostart on 48K/128K/+3 via a phantom typist
- Tape automatic play/stop (default on; Tape > Auto Play/Stop, `--no-tape-auto-play`) so slow BASIC loaders load in real time
- Tape Play/Stop (Tape > Play/Stop, Alt+Y): pause and resume a TAP, TZX or WAV where it is, fast or real time; the status bar shows the deck state
- Tape browser (Tape > Browse Tape...): the blocks of a TAP or TZX, choose the one the next load reads; Rewind goes to the first block
- TAP saving: BASIC `SAVE` appends to a `.tap` file (`--tape-save FILE`)
- TZX and WAV saving: `--tape-save FILE.tzx|FILE.wav` or Tape > Start Saving records the MIC output, so custom savers are captured
- TZX: full block support via ZOT library, fast-load and real-time playback (incl. Direct Recording and DeciLoad turbo loaders)
- WAV: RIFF/PCM EAR bit playback (8/16-bit, mono/stereo) with sub-sample edge interpolation
- RZX playback in every frontend, on the machine the recording was made on
- RZX recording on 48K, 128K or +3 (refused on a Next)
- Programs inside `.zip` archives (`game.tap.zip`, `game.nex.zip`) load directly via `--load`, a bare filename or File > Load; a zipped NEX game also gets the data files beside it, served through the esxDOS stand-in (command line, File > Load, web page `file`)
- POK trainer files (WoS `.pok`): Machine > POK Trainers... applies and removes trainers on the running machine
- POK trainers from the command line: `--delayed-pok-frames N FILE` with `--pok-trainers`

## GUI (Qt 6)
- Native Qt 6 main window with menu bar, toolbar, and status bar
- File > Save Bug Report... writes one zip with the machine and jnext state (registers, NextREGs, paging, video, settings, screenshots, log tail, debugger state, the program); RAM only in a `--no-sdcard` session, never any NextZXOS or ROM content
- Monochrome SVG toolbar icons that follow a light or dark theme live
- Light and dark mode: windows (debugger included) follow the desktop colour scheme live (`JNEXT_COLOR_SCHEME=dark|light` forces one)
- Hi-DPI pixel-perfect rendering at integer scale (2×/3×/4×)
- True fullscreen with aspect-ratio letterbox (macOS green button and ⌃⌘F too)
- Full border: the whole HDMI picture, border included, row by row (View menu, Preferences, `--full-border`); optional fill-the-screen fullscreen (`startup.fullscreen_fit`)
- CRT effect: off, Scanlines, or GPU Soft scanlines / TV / PC-monitor looks (View menu, Preferences, `--crt`)
- FPS counter, CPU speed, and machine mode in status bar
- Two reset controls as on hardware: Power Reset (Alt+R/F1, cold boot) and Soft Reset (F4)
- Emulator speed control (0.5×/1×/2×/4×/custom %, or `--speed`)
- Degradation policy for slow hosts: `--when-slow-prefer audio|video`, or Preferences → Startup
- Screenshots in PNG or `.SCR` (Alt+S, toolbar, `--delayed-screenshot`), format picked by extension
- Pause / resume from the emulator window (toolbar, Machine > Pause, Alt+U or the Pause key) with a status-bar indicator
- macOS host shortcuts use Command (⌘) instead of Alt
- Quick Screenshot (Alt+K): no dialog, timestamped name, configurable directory and format
- Quick Save (Alt+Shift+F5) / Quick Load (Alt+Shift+F9): one-key `.jns` snapshots (`--quick-snapshot-keep N|unlimited`)
- File > Recent Files (last ten) and File > Reload Last File (Alt+L); optional reload of the last file when it changes on disk (Preferences > Startup, `--set startup.reload_on_change`)
- Help > User Guide opens the online guide; a dialog at start-up when a newer release is out (Preferences > User Interface, `--set startup.check_for_updates`)
- Video recording to MP4 via FFmpeg pipe (`--record`)
- Direct audio recording to WAV (`--wav-record`, no FFmpeg required)
- Preferences dialog (Settings → Preferences…, Alt+P) saved to `~/.jnext/jnext.conf`; CLI flags always override
- Every Preferences setting can be set for one run from the command line: `--set section.key=value`, `--cpu-speed`, `--scale`, `--crt`

## Distribution / packaging
- Native Linux packages via CMake CPack: TGZ, DEB, RPM, plus Fedora and Debian/Ubuntu source packaging
- Flatpak manifest (`packaging/flatpak/`)
- Self-contained portable Windows zips, cross-compiled with MinGW, no installer or redistributables
- Three published Windows packages: x64 Qt6 (Windows 10 1703+), x64 Qt5 and 32-bit Qt5 (Windows 7 SP1+)
- SDL-only Windows variants for repo-internal validation (not published)
- macOS `.dmg` packages for Apple Silicon (arm64) and Intel (x64), macOS 15 Sequoia or later
- Freedesktop integration: `.desktop` launcher, AppStream metainfo, application icon
- GitHub Actions: CI (build, FUSE, unit, golden-screenshot regression) and a release workflow publishing packages on `v*` tags

## Debugger
- Separate debugger window with full panel layout; follows the emulator window (Sticky debugger window, on by default, can be turned off)
- CPU panel T-state counter: T-states since the last stop, or accumulated across stops
- Panels: CPU registers, disassembly, memory hex editor, MMU, stack, call stack
- Memory panel physical-page view: `Slot 0-7` show the page mapped in the slot, `Page...` shows any NR page
- Memory panel tools: find hex bytes (wildcards, mask) or text, save/load a block to a raw binary file, fill a block
- Panels: video layers, sprites, graphics (sprite patterns, tile definitions, all eight palettes), copper, NextREG, audio, watches, breakpoints
- Video panel "All layers" view: the real composite, as in the emulator window
- Video panel "Background" view: the NR 0x4A fallback colour per scanline
- Video panel raster indicator: beam position in all four hardware counter domains, frame diagram and ULA fetch read-out
- Audio panel per-source mute: AY #0/#1/#2, DAC and Beeper silenced independently without affecting emulation
- Audio panel, decoded chips: for each of the three AY chips and nine channels, the tone period, note name and cents at the emulated 1.75 MHz PSG clock, tone and noise gates, volume or envelope with a live level bar, the noise period, the envelope shape, period and step, the active chip, pan and mono; refreshed every frame, with a Hex toggle for the raw registers
- Audio panel, routing and "why is it silent": the four DAC values (which the guest cannot read back), the DAC port families, the beeper EAR/MIC/tape lines, Pi I2S, the host gains and mutes, and a counter of audio writes the machine discarded, with the reason (port off, reset hold, bad select, DAC off, ...), the last port, value, PC and writer
- Audio write log: a bounded log of every AY, TurboSound select, DAC, NextREG DAC mirror and beeper write with frame, scanline, T-state, writer PC and source (CPU, DMA, Copper), chip, register, new and previous value, envelope restarts flagged, reset, state-load and rewind markers; filters, Disassembly jump, CSV export in the Audio panel or streamed with `--audio-log FILE` (also headless)
- Audio Write breakpoints: stop on an AY register write (chip, register, value/mask), an AY chip select, a DAC or beeper write, or a dropped write; in the Breakpoints Add dialog and in scripts (`on ay_write`, `on audio_write`, the `ay[chip, reg]` accessor)
- Per-channel mute and solo: M and S buttons for the nine AY channels and four DAC channels, output stage only and invisible to the Z80; scriptable with `AUDIO_CHANNEL_MUTE`
- Audio panel Tracker: the AY tune one frame per row for the three chips side by side (note, volume, noise, envelope period and shape, in the order of a tracker), empty and double-written frames marked, a double-click rewinds to the frame; a player timing strip shows the line and T-state of each frame's first and last AY write, writes per frame and the frames the player missed, with a jitter plot
- Audio panel Scopes: an oscilloscope trace and level meter for each of 16 sources (nine AY channels, four DAC channels, beeper, left and right mix) taken before any mute or gain, edge-triggered with a trig/free lamp
- Audio panel DAC & Beeper: the CTC channels' and DMA's computed pacing rates, and a sample-stream view per DAC writer (measured rate, interval min/avg/max, jitter, gaps) matched to the engine that paces it
- `.psg` export: record each AY chip's register writes in the layout Fuse writes for its AY log, one file per chip, from the Audio panel (Record PSG...) or `--psg-record FILE`; checked byte for byte against a Fuse recording
- Per-source WAV stems: seven 44.1 kHz stereo files (each AY chip, DAC, beeper, Pi and the mix) taken before host gain and mutes, adding up to the mix, from the Scopes tab (Record stems...) or `--wav-record-stems DIR`
- Disassembly navigation: Follow (F12) jumps, calls, returns and memory operands, Back/Forward history (Alt+Left/Right), a Symbols tab, and register-click shortcuts to the Disassembly, Memory and Source
- CPU panel: edit registers, flags, IFF and IM in place while paused (double-click a value, click a flag), with symbols accepted for 16-bit values
- PC/data/read/write breakpoints with watchpoints
- I/O port breakpoints: IO Read on `IN`, IO Write on `OUT`, by low byte or exact 16-bit port
- Breakpoint enable/disable per row, plus a master switch
- Breakpoint address ranges, IO port masks and conditions (debugger-script expressions); Interrupt and NMI breakpoints; per-breakpoint hit counts with Reset Hits; count-only breakpoints; Debug > Run to Next Interrupt (stops at the handler's entry, rebindable)
- Breakpoints saved to and loaded from a `.jds` script (Breakpoints > Save as Script / Load from Script); scripts gain `on read_write`
- Symbol table from Z88DK MAP files and sjasmplus `--sym` / `--exp` files (`--map` or the Map menu), with inline symbol names in disassembly, and the 48K ROM's names from the symbol map every package ships (Map > Load MAP File > Simple Format)
- **Source-level debugging**: z88dk `-debug` maps and listings and sjasmplus SLD maps give C and assembly source lines, NextBuild / Boriel `Memory.txt` gives symbols (`--source-map FILE`) (user guide: The Source Debugger)
- Banked code matched by page, with identity checks against the linker's section binaries
- z88dk dot commands debugged from their map (`jnext --source-map prog.map`, also with RZX replay)
- Source tab: current line, any file the map names (File list, gutter breakpoints), statement stepping (Into, Over, Out, Back, Reverse Continue), search path for sources (`--source-dir`)
- Source breakpoints by `file:line` or symbol, with gutter click, right-click menu and syntax colouring in selectable schemes
- Source tab and Disassembly stay in sync, and the Call Stack shows each call's source line
- **C variables**: Variables tab shows parameters, locals, globals and statics with C types, structs, arrays, pointers and z88dk floats
- Watch expressions: any debugger-script expression as a watch (registers, `mem16[@ptr]`, `phys[]`), errors shown in its row
- C watches, value editing, `cvar()` in scripts and ZRCP, GDB `monitor locals`/`globals`/`print`/`set var`
- Disassembly select & copy as assembly that pastes into a source file, or "Copy with Addresses" for bug reports
- Disassembly PC line shows whether a conditional branch is taken and the value at the instruction's memory operand
- Disassembly PC line shows where a taken jump, call or return goes: an up/down arrow, the destination line marked when in view, the target of RET and JP (HL)
- Trace log (circular buffer, export to file with each instruction disassembled)
- Stepping: Step Into (F6), Step Over (F7), Step Out (F8), Run to EOF, Run to EOSL
- Dockable debugger panels: move, tab, float and close any panel but the Disassembly; the layout is remembered; Window > Panels and Window > Reset Layout
- Debugger window: File > Reload Last File (Alt+L) reloads the rebuilt program with its maps, breakpoints kept
- Redefinable debugger keys: all twenty debugger commands under Settings > Preferences > Debugger Keys
- Backwards execution (rewind): frame snapshot ring buffer, Step Back (Shift+F7), Frame Back (Shift+F6), rewind slider
- Rewind preserves the SD card's SPI protocol state, so streaming programs resume correctly
- Save Snapshot while paused mid-frame completes the frame and saves at the boundary
- Magic breakpoint: `ED FF` (ZEsarUX) and `FD 00` (CSpect 2.19.9.1+, sjasmplus `break`) trigger a debugger pause; `DD 01` is not honoured (it is `LD BC,nn` on the hardware)
- **Which memory an address is in**: every debugger view names the memory behind an address (`P0E`, `ROM0`, `DIVROM`, ...)
- Debug > Physical Addresses (`--set debugger.physical_addresses=true`) shows the byte's place in the Next's memory
- **Your own labels and comments**: right-click to add, rename or remove labels and comments in the Disassembly or Source tab
- Labels and comments saved in a `.jdp` project file (Map > Open / Save / Save As Annotations, `--annotations FILE`)
- **skoolkit and Ghidra export**: Map > Export or `--export-skoolkit DIR` / `--export-ghidra DIR` write labels, comments and the code/data map
- skoolkit and Ghidra import: Map > Import or `--import-skoolkit` / `--import-ghidra` read labels and comments back
- **Memory coverage**: Debug > Coverage or `--coverage` records executed, read and written bytes for every physical memory
- Coverage shown as Disassembly bars, Memory panel X | R | W underlines and Source tab tints
- Magic debug port: configurable 16-bit port logs writes as hex/dec/ascii
- **Start under the debugger**: `--debugger FILE` starts paused where the program starts (NEX entry, a snapshot's PC, power-on with no file), in the debugger window or, with `--headless` and the SDL build, waiting for DeZog on DZRP port 11000 (or only the `--gdb-port` / `--zrcp-port` given); `--break-at ADDR|SYMBOL|file:line` runs to an address once instead
- **Remote debugging over DZRP (DeZog)**: `--dzrp-port N` in every frontend, loopback-only unless `--debug-listen-address` says otherwise
- **Debug another JNEXT**: the debugger window connects to a JNEXT started with `--dzrp-port` (Debug > Remote Target, `--remote-target tcp:HOST:PORT`): the Call Stack (frames walked from the stack), Step Out by return address and C variables (frames, locals, globals, writes) work on the remote, registers, memory, slots, NextREGs, sprites, breakpoints with conditions, watchpoints, Step Into / Over / Out and Run to Cursor; what DZRP cannot carry is greyed with the reason, and a lost link leaves the window frozen with Reconnect and Disconnect
- **Debug a real Next**: the debugger window connects over WiFi to a Next running the dezogif_ng stub (Debug > Remote Target, `--remote-target tcp:ADDRESS:11000`), uploads a NEX and runs, stops, steps and sets breakpoints in RAM; what the stub cannot serve is greyed with the reason, and only Pause reaches a running program
- **Remote debugging with z88dk-gdb**: `--gdb-port N` serves the GDB Remote Serial Protocol in every frontend
- **Debugger scripts (`.jds`)**: rules on execution, memory, ports, NextREG writes, frames, interrupts, Copper and DMA with logging, stop, assert and snapshot actions
- `--script FILE` loads a script (symbols from `--map FILE`); the exit status is the verdict in `--headless` and the SDL build
- Qt debugger Script tab, and Alt+1..Alt+8 script host keys (`--script-key FRAME N` headless)
- Script `log` lines to files of their own (`log_target NAME "file" [append]`, `log to NAME`), raw bytes with `\n` written explicitly, truncated or appended, and `log` with C printf formats
- Debugger-script use cases: write guards, MMU consistency checks, interrupt-handler audit and MemPoint scripts in `test/scripts/dsl/`
- **Record and replay**: Script > Record Script... or `--record-script FILE` writes a session as a replay script with screen-capture checks
- **Remote debugging over ZRCP (DeZog's `zrcp` remote)**: `--zrcp-port N` serves ZEsarUX's remote command protocol in every frontend
- ZRCP breakpoint conditions, reverse-debugging history, code coverage, `smartload`, `load-binary` / `save-binary` and in-memory snapshots

## Browser build

- Embed JNEXT in a web page or an itch.io game with `jnext.mount()`; pause, reset, load and volume from JavaScript; several players per page; every option is a command-line flag or `--set` key, documented in the man page and diffed against the code; published with every public release as `jnext-<version>-web.zip`, ready to host; a copy-and-paste widget (one `div`, one script tag) with light and dark themes, title bar, progress bar and pause/reset/mute/fullscreen toolbar (plus an optional NMI button, `data-nmi`, and `player.nmi()`); a live demo site on GitHub Pages (`make pages-site`: NextZXOS, Warhawk and TX-1696 from the visitor's own download of the official distribution), deployed after every public release; a page can run a NEX straight from the SD card with its data files (`file: {card: ...}`, `data-card-file`); the desktop's CRT effect (scanlines, soft scanlines, TV, PC monitor) on WebGL, off by default, through `--crt` in `args` or the `startup.crt_*` settings in `set`.
- The browser makes its NextZXOS SD card from the official specnext.com distribution (fetched by the page, or downloaded and chosen by the visitor) and keeps it for the site; nothing of NextZXOS is shipped or hosted by JNEXT. A page can ask for more of the distribution on the card (`card.dirs`, `data-card-dirs`, such as `/GAMES` and `/APPS`). An optional `poster` picture (`data-poster`) shows in the player before the click, which is what starts the download.
- `card: { source: 'none' }` (`data-card-source="none"`) runs a NEX that needs no NextZXOS with no SD card: the visitor downloads nothing but the page and the game, and a ROM fetch is reported through `onError`.
- `keepWrites` (or `data-keep-writes` on the widget) keeps what a program writes to the SD card, and the esxDOS save of a directly loaded NEX, across page reloads, in the visitor's own browser, one record per card and page; `player.resetCard()` clears it.
- An on-screen Spectrum Next keyboard for phones and tablets (`touchKeyboard`, `--touch-keyboard`, `data-touch-keyboard`, `player.showKeyboard()`): the 40 keys of a 48K or the Next's 58, latching Caps and Symbol Shift, several fingers at once, typed through the same path as a PC keyboard.
- `.wav` tapes load in a page (in real time, as from a cassette).
- Snapshots load in a page (`.jns`, `.sna`, `.szx`, `.z80`, on the machine they were saved on), and `player.saveSnapshot()` returns a `.jns` of the running machine for the page to download.
- `.rzx` recordings play in a page, and a page records one from JavaScript (`player.startRzxRecording()` / `stopRzxRecording()` return the file for download).
- A page can list and collect the files JNEXT writes (recordings, screenshots, traces, exports) with `player.listFiles()`, `player.readFile()` and `player.stop()`; the SD card image and the player's own files are never readable through them, and what an export the page asked for contains is the page's choice (a SkoolKit export of ROM space holds the ROM the machine ran, as on the desktop).
- A page serves the DZRP, ZRCP and GDB debugger protocols to a debugger (`debug` option, `data-debug-protocol`, `--debug-channel`): over a JavaScript channel (`player.debugChannel()`) or a WebSocket to `jnext-debug-bridge.mjs`, a node script in the web zip that gives DeZog or `z88dk-gdb` an ordinary TCP port.

## CLI
- `--bug-report PATH` writes the same bug report when jnext exits (a directory gets `PROGRAM.YYYYMMDDhhmm.jnext-bug.zip`)
- `--machine`, `--load`, `--headless`, `--tape-realtime`, `--tape-save`, `--esxdos-stub`
- `--esxdos-stub-root DIR`, `--esxdos-stub-writable` (host directory for a loaded NEX / dot commands)
- `--sdcard` mounts an SD image, the source of all ROMs; falls back to `~/.jnext/sdcard/jnext-sdcard.img`, offering a download
- `--sdcard-download-confirm`, `--sdcard-download-force` (auto-provision / force re-download of the fallback image)
- `--sdcard-readonly` (write-protected card; the host file is never modified)
- `--sdcard-writes FILE`, `--sdcard-writes-reset` (the image is never written: the machine's writes, and the esxDOS stand-in's file of a directly loaded NEX, go to FILE and are laid over the image on every run; reset discards them)
- `--sdcard-file-add FILE [--sdcard-file-dest PATH]` copies a host file or directory tree into the SD image (with `--sdcard-writes`, into that file; the image is untouched) and exits
- On a card another JNEXT has open, `--sdcard-file-add` copies the file through that JNEXT (its ZRCP server, found in the card lock): the running guest sees it; `--sdcard2` makes the SD card commands act on the second card, `--sdcard1*` spell the first card's options; ZRCP `sd-file-add` is the command underneath
- `--sdcard-file-extract PATH` copies a file or directory off the SD card (any FAT12/16/32 card the Next mounts, long or 8.3 names in any case, through `--sdcard-writes` when given) into the current directory, never overwriting, and exits
- `--sdcard-file-force` overwrites an existing destination file
- `--warm-start-regenerate` (force a fresh warm-start recording)
- `--nex-args "LINE"` (argument line for a NEX V1.3 program)
- `--inject` raw binary with `--inject-org`, `--inject-pc`, `--inject-delay`
- `--rewind-buffer-size`, `--speed`, `--record`, `--wav-record`, `--dac-trace`, `--audio-log`, `--psg-record`, `--wav-record-stems`, `--rzx-play`, `--rzx-record`
- `--audio-gain-db` master gain and per-subsystem `--audio-gain-beeper-db`/`--audio-gain-ay0-db`/`--audio-gain-ay1-db`/`--audio-gain-ay2-db`/`--audio-gain-dac-db`
- `--when-slow-prefer audio|video` (what to sacrifice when the host cannot keep real time)
- `--magic-breakpoint`, `--magic-port`, `--magic-port-mode`, `--magic-script-port` (a program ends the run with `exit [N]` and prints with `printf`, a C format over debugger-script expressions, to stdout or `--magic-script-port-file FILE`, appended with `--magic-script-port-file-append`)
- `--esp` / `--no-esp` and the repeatable `--esp-allow HOST` (emulated ESP-01 Wi-Fi; off by default)
- `--joy-uart-rx FILE`: feed a serial byte source into the joystick-port UART (`--joy-uart-connector 1|2`, `--joy-uart-rx-delay-frames N`)
- `--joy-uart-fifo PATH` / `--joy-uart-pty`: live bidirectional joystick-port UART cable for a host debugger such as DeZog (POSIX only)
- `--nextpi`: a real NextPi under QEMU on UART 1, with `--no-nextpi` to override a saved enable (user guide: NextPi on the Raspberry Pi); the Pi's serial speed follows what NextPi sets (921600 baud and up, any rate UART 1 can match)
- NextPi tuning: `--nextpi-dir`/`--nextpi-release`/`--nextpi-qemu`/`--nextpi-audio`/`--nextpi-qemu-args`, or Settings > Preferences > NextPi
- `--delayed-screenshot-layers ula,layer2,sprites,tiles,all` composes only the named layers into the screenshot
- `--log-level` per subsystem (cpu, video, audio, etc.)
- `--log-file FILE` writes the log to FILE; exits non-zero if it cannot be opened
- `--rtc "YYYY-MM-DD HH:MM:SS"` pins the DS1307 RTC for deterministic screenshots
- `--version`
