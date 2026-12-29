# JNEXT User Guide — table of contents

**Status: agreed 2026-07-20; WRITTEN AND PUBLISHED since. This file is now a
record of the agreed shape, not a plan of unwritten work** — the guide is built
by `make docs-userguide` from `mkdocs.yml` and the rendered output is committed
under `doc/user-guide/`. Keep it in step when a chapter is added: 5.6 was, and
the header still said "contents not written yet" until 2026-07-29.

This file is the agreed skeleton for the user manual ([issue
#28](https://github.com/jorgegv/jnext/issues/28)).

The guide is **task-oriented** — how to do a thing — not a flag reference.
The complete option reference is `jnext(1)` / `USAGE.md`, which are generated
from a single source; Appendix A (Reference) links there rather than restating
options, so the manual can never drift from the binary.

**Audience.** Chapters 1-5 are for someone who just wants to **run programs**,
and assume no development background. Chapters 6, 7 and 8 are **developer oriented** —
JNEXT is a developer's emulator and its users want to know how the debugger
and the automation work. Keep the two registers distinct.

**This is a product guide.** No JNEXT internals: no Qt6, no build targets, no
architecture, unless a reader genuinely needs it to accomplish a task. Not
verbose; screenshots where they carry more than the prose would.

Toolchain: [mkdocs-material](https://squidfunk.github.io/mkdocs-material/),
YAML + Markdown. Documentation-only dev requirement, never invoked by a code
build.

---

## 1. Introduction

What JNEXT is, what it emulates, and how faithful it aims to be (the VHDL core
as the authoritative spec). Machine coverage at a glance. Where to get help and
report bugs (the former chapter 8, Known issues, is merged in there, 2026-11-16).

## 2. Installing

Packages first (rpm, deb, Flatpak, Windows zip, macOS dmg) — the recommended
route for users. Building from source is covered by `BUILD.md`, linked, not
duplicated.

## 3. First run

Launching, the SD-card image and where it comes from (self-provisioning, the
`~/.jnext/sdcard` fallback), the first NextZXOS boot, and what a working
first screen looks like.

## 4. Configuration

Preferences, `~/.jnext/jnext.conf`, and the precedence rule that CLI flags
always win over saved settings. Placed before "Running programs" so a reader
sets the machine up once, then uses it.

## 5. Running programs

The core chapter. Loading and running software, with everything that shapes a
session as subsections.

- **5.1 Choosing a machine** — 48K / 128K / +3 / Next, and what
  changes with each (timing, contention, available hardware).
- **5.2 Input** — keyboard mapping and the extended keys, joysticks and
  gamepads, the Kempston mouse and pointer capture.
- **5.3 Display** — scaling, fullscreen, the CRT effect, layers, and
  screenshots.
- **5.4 Sound** — AY / TurboSound, the beeper, DAC, volume and stereo, and
  what to do about audio glitches.
- **5.5 Recording and playback** — video recording, RZX record/replay, and
  tape (TAP/TZX/WAV) real-time versus fast loading.
- **5.6 Networking** — the emulated ESP-01 WiFi module: turning it on, the
  host allowlist, the status-bar cell, and a worked NXtel session. Added
  2026-07-29, after the TOC was agreed; the ESP did not exist then.
- **5.7 The joystick-port serial cable** and **5.8 Host files for a directly
  loaded program** — also added after the TOC was agreed.
- **5.9 Snapshots** — the four formats and which to use, what travels and
  what deliberately does not, the SD-card identity check and why a snapshot
  may complain, and why a `.jns` is not to be shared. Added 2026-09-25
  (GH #27); `.jns` did not exist when the TOC was agreed.
- **5.10 NextPi on the Raspberry Pi** — a real NextPi run under QEMU and
  connected to the Next's second UART: turning it on, the settings, and what
  to do when nothing arrives. Added after the TOC was agreed.
- **5.11 POK trainers** — opening a `.pok` file, applying and removing its
  trainers on the running machine, what each status means, where a poke lands
  per machine, the value prompt, what is forgotten on a reset, and the script
  recipe for builds without the window. Added 2026-10-18 (GH #381).
- **5.12 Bug reports** — saving one file with the state of the machine and of
  JNEXT (File > Save Bug Report, `--bug-report`), what it holds and how to read
  it. Added after the TOC was agreed.
- **5.13 The SD card file manager** — the window that moves files between the
  card and a folder of the host: the panes with their up rows, copy, move, rename,
  delete, read-only cards, how the running machine sees a change (no pause, no
  restart), cards with a writes file and outside tools, and what it remembers.
  Added after the TOC was agreed.
- **5.14 Floppy disks** — the +3 floppy interface on the KS3 board: what it
  needs, the two NextREGs, DSK files and when they are written. Added 2026-12-29.

## 6. The debugger

Part of this guide, deliberately — JNEXT is a developer's emulator and its
users want to know how the debugger works. A subsection per panel and per
function, so it can be used as a reference while debugging.

**Panels** (one subsection each, matching `src/debugger/`):

- CPU registers
- MMU
- Disassembly
- Memory
- Stack
- Call stack
- Watches
- Breakpoints
- Video (with its ULA / Layer 2 / Sprites / Tilemap views)
- Sprites
- Copper
- NextREG
- Audio
- Script

**Functions** (one subsection each):

- Run, pause, and the step family (into / over / out)
- Run to cursor, run to end of frame, run to end of scanline
- Breakpoints: execute, read, write, I/O
- Watches, and watch sizes (byte / word / long)
- Symbols from MAP files
- The trace log
- Backward execution (rewind)
- The magic breakpoint and the magic port
- Changing the keys (rebinding every debugger command)
- Debugger scripts, and the Alt+1..Alt+8 host keys

**Scripting** (GH #26, its own section): a first script; the language; every
event with its payload; reading the machine; every action; snapshots and span
checks; keys, joysticks and host keys; changing the machine; running scripts
(CLI, GUI, exit codes, watchdog, CI); recording and replaying a session;
catching memory-corruption bugs (#279); the demo scripts; a quick reference.

**The Source Debugger** (GH #426, its own section): the task-oriented guide to
stepping a program by its source lines: what a source map is and which file each
toolchain produces; a worked first session in C with z88dk; building with z88dk
(options, which compiler and library work on which version, tape and snapshot
builds, banked code); dot commands; sjasmplus and Boriel ZX Basic; loading a
source map (sidecars, by hand, tapes, identity, where the sources are found);
breakpoints on a line, the steps and Run to Here; banked code and the memory
tags; what the Source tab offers beyond stepping (C names, watches, coverage,
colour schemes); scripts and remote debuggers; and the messages and limits. The
per-panel reference stays in the Source panel page; the function page
Source-level debugging is a list of links to the section.

## 7. Automation and CI

The same machinery that automates JNEXT's own test suite automates testing of
*your* programs. Headless mode, deterministic screenshots (by seconds, by
frames), fixing the RTC, key injection, exit codes and the
never-silently-missed-capture contract, and wiring all of it into a build or
CI pipeline.

Carries a **full worked example**, with the examples drawn from JNEXT's own
regression suite (`test/00regression/`) — real, working automation rather than
invented snippets.

## 8. JNEXT in a web page

JNEXT built for WebAssembly, run in a browser tab from a page you write or from an
itch.io upload. 8.1 a page with a game, 8.2 the options and the player's controls,
8.3 itch.io and what the browser build does not do, 8.4 NextZXOS and the SD card, what the
browser keeps (per origin) and what to do when a page does not start, 8.5 the two ways to
embed JNEXT (your own page, or the ready-made widget), each as a complete page to copy,
8.6 debugging from the page: the `debug` option, the channel, the WebSocket bridge, DeZog and
`z88dk-gdb` against a page.
Added 2026-11-08; 8.6 added 2026-11-21.

## Appendix A. Reference

The full option reference, generated from the `jnext(1)` man page source so it
cannot drift; then pointers, not restatements: file and directory locations,
and links to the ZX Spectrum Next hardware documentation.
