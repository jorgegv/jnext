# JNEXT on Android: port options and plan (epic #255)

Status: **DECIDED** (2026-12-02). The owner has taken every decision this
document asked for (section 9, and "Owner decisions so far" below): option A,
Phases 0-2 in milestone v1.6. The sub-issues of #255 are planned in
[`ANDROID-DETAILED-PLAN.md`](ANDROID-DETAILED-PLAN.md), which also lists where
this report turned out wrong about the tree. This document stays as the
research record; the detailed plan is the one to work from.

Where it comes from:

- #255 itself (filed by the ES-DE developer, who asks for an Android build that
  ES-DE can launch) and the conversation that led to it;
- ES-DE's Android documentation and its shipped `es_systems.xml` /
  `es_find_rules.xml` for Android and Linux (fetched 2026-12-02);
- the Android source of three open-source emulators that ES-DE launches
  (Vita3K, PPSSPP, Dolphin);
- SDL3's Android port (README, source), Google's Play and developer
  verification pages, F-Droid's and IzzyOnDroid's inclusion policies, libretro's
  docs;
- the tree on `main` at v1.5.0 (`222c23cd9`): the SDL-only build, the
  WebAssembly build and its plan (`doc/webassembly/DETAILED-PLAN.md`), the SD
  card provisioner, `cli_options.h`, the benchmark baselines in `test/bench/`.

Every web fact has a source in section 10. A number marked **estimate** was not
measured on Android; nothing in this document was.

**Owner decisions so far:**

- 2026-12-02, Q1: **option A**, a native APK from the SDL-only frontend. A
  libretro core (option C) only on demand, if users ask for it; no Qt.
- 2026-12-02, Q2/Q3/Q13, publishing order: (1) Phase 1 ships a signed APK on
  GitHub Releases, installable and updated through Obtainium; (2) the owner
  registers for Android developer verification before the 2027 global
  rollout; (3) after Phase 2, decide on Google Play; (4) F-Droid waits until
  it has a policy on AI-written code.
- 2026-12-02, Q4: package name `io.github.jorgegv.jnext`.
- 2026-12-02, Q14: the owner has an Android device for Phase 0; asking on #255
  for handheld testers is approved.
- 2026-12-02, Q15: milestone v1.6 covers Phases 0-2.
- 2026-12-02, Q8: the new build dependencies are approved, all pinned by
  version and sha256.
- 2026-12-02, Q5, Q6, Q7, Q9, Q10, Q12: the recommended defaults.
- 2026-12-02, Q11: Java for the Android glue, not Kotlin.

---

## 0. Summary and recommendation

An Android port is feasible, and most of it already exists. JNEXT has an
SDL-only frontend with a per-frame `SdlApp::tick()` (made for the browser
build), it already builds with clang and libc++ (macOS, WebAssembly) and on
arm64 (the macOS CI runners), it has no x86 intrinsics, and SDL3 has a mature
Android port that also opens `content://` URIs. The speed question the owner
raised in the conversation behind #255 has a reassuring answer on paper:
JNEXT emulates the heaviest canonical workload on the dev host at 5.8 times real
time (about 2.8 times for a busy 28 MHz program that gets no idle shortcut), so a
2023 flagship chip (Snapdragon 8 Gen 2, the chip of today's mid-range handhelds)
should run every program with time to spare, a 2020 chip (Snapdragon 865)
should run most programs, and budget chips (Unisoc T618 class) only the 48K
and 128K machines (**estimates** from benchmark ratios, to be measured first).

**Recommendation: a native APK built from the SDL-only frontend** (option A),
with a thin Java layer: an `SDLActivity` that turns ES-DE's launch Intent
into JNEXT's ordinary command line, and a Java download backend for the
NextZXOS card, like the Windows build's WinHTTP backend. The card is built on
the device, at first run and with the user's consent, from the official
specnext.com zip, by the same code the browser build uses; it is never in the
APK. Ship it as a signed APK on GitHub Releases (with Obtainium for updates)
first; F-Droid and Google Play are later and optional decisions. Phase 0
measures speed on real devices before anything else is built. Phase 1 is
the ES-DE build: launched from ES-DE, playable with a gamepad or keyboard. Phase 2
makes it usable on a touch-only phone. A libretro core is a good second
product, not a substitute: it reaches RetroArch everywhere but gives up
JNEXT's own frontend, and it would be its own epic.

---

## 1. The options at a glance

| | A. Native APK, SDL3 frontend | B. Native APK, Qt for Android | C. libretro core (RetroArch) | D. Browser build on Android | E. Linux build in Termux / a container |
|---|---|---|---|---|---|
| What it is | `libjnext.so` (the SDL-only build) inside an APK, with a small Java Intent and download layer | the Qt6 desktop frontend, built for Android with Qt's Android kit | `jnext_libretro.so`, loaded by RetroArch on Android and on every other RetroArch platform | the existing `jnext.mount()` page in Chrome for Android, maybe wrapped in a WebView APK | the existing Linux arm64 binary under Termux:X11 or a Linux chroot |
| Effort to a first usable version (**estimate**) | medium: ~8-12 sub-issues, about the size of the browser epic | large: Qt for Android in CI, then a desktop UI reworked for touch | medium-large: a new frontend on the libretro API, plus libretro's own build system | none (exists); a WebView wrapper is small | none for us; for the user, a lot |
| ES-DE can launch it | yes, through an Intent (section 4) | yes, the same way | yes: ES-DE already launches RetroArch cores with `%EXTRA_LIBRETRO%` | no (a wrapper APK could, poorly) | no |
| What of JNEXT survives | the whole core, the SDL frontend, CLI flags and `--set` keys, warm start, snapshots, SD card provisioning, esxDOS stand-in, gamepads; not the Qt GUI or the debugger | in principle everything, but the menus, dialogs and debugger windows are made for a mouse and a big screen | the core, the warm start, snapshots (as RetroArch save states); not JNEXT's frontend, menus, SD card manager, debugger, remote debugging or CLI | the browser build's features (NEX/TAP/TZX, touch keyboard); slower (wasm) | everything the Linux SDL build has |
| Speed | native (clang, no PGO at first) | native | native | wasm in Chrome: the browser build plan estimated 1.5-2.5 times slower than native; beast measures about 2-3 times on the dev host | native |
| Maintenance | low-medium: one more CMake arm, ~1-2k lines of Java, an Android CI job, Android's yearly target-API rise | high: Qt for Android has its own release cycle, its own floor (Android 9), +20-40 MB per APK (**estimate**) | medium-high: a second build system run by libretro's buildbot, libretro conventions, every RetroArch platform's toolchain | none beyond the web build | none |
| Licence fit | GPLv3 app; SDL3 zlib; fine for GitHub, F-Droid (policy risk, section 7.4), Play | GPLv3 + Qt LGPLv3 shared libraries: fine | GPLv3 core in GPLv3 RetroArch: fine; RetroArch's Play build ships only a curated core list | already published | n/a |
| Verdict | **recommended** | not recommended | a good later epic, not instead of A | measure with it now (Phase 0); not a product for ES-DE | not a product |

---

## 2. What JNEXT already has that a port reuses

Read in the tree at v1.5.0:

- **The SDL-only configuration** (`ENABLE_QT_UI=OFF`, `ENABLE_DEBUGGER=OFF`),
  one of the two configurations whose suites run in every gate
  (`make unit-test-sdl`), with no Qt and no debugger. The SDL frontend is small:
  `src/platform/sdl_app.cpp` (1027 lines), `sdl_display.cpp`, `sdl_audio.cpp`,
  `sdl_input.cpp`.
- **`SdlApp::tick()`**: one frame-loop iteration. The browser drives it from
  `emscripten_set_main_loop_arg` (`src/platform/browser_frontend.cpp`); on
  Android, SDL calls `SDL_main` on its own thread and the native `run()` loop
  works as it is.
- **clang + libc++ and arm64 are already covered**: macOS builds with clang
  and libc++ on Apple Silicon (`macos-15`, `macos-unit`, `macos-regression` in
  `ci.yml`), the WebAssembly build is clang + libc++ too, and there are no
  x86 intrinsics in `src/` or the vendored libraries. The NDK is clang +
  libc++, so the portability risk is low.
- **Platform arms in CMake**: `JNEXT_TARGET_OS` (linux, macos, windows,
  emscripten) and the `EMSCRIPTEN` blocks in `CMakeLists.txt` show where an
  `ANDROID` arm goes: the dependency set and what is compiled out.
- **An OS-native download backend**: the SD card provisioner downloads with
  libcurl + OpenSSL on Linux and macOS, with WinHTTP + BCrypt on Windows
  (`sdcard_provisioner_net_win.cpp`), and not at all in the browser
  (`sdcard_provisioner_net_web.cpp`, a portable SHA-256 and "download
  unavailable"). An Android backend that calls Java's HTTPS stack through JNI
  is the same pattern, and avoids cross-building curl and OpenSSL.
- **The card built from the official zip**: `minimal_card` (`src/core/minimal_card.h`)
  streams `sn-emulator-26.11a.zip` once, in a few MiB of memory, and writes a
  40 MiB FAT32 card with the boot set (TBBLUE.FW, MACHINES, NEXTZXOS, SYS, DOT)
  plus any directories asked for (/GAMES and /APPS fit: 32.8 MB of files).
  The browser builds its card this way, byte for byte the card the tests boot.
- **The warm start**: `--load` runs on a recording of a real NextZXOS boot,
  made once per card and machine; later launches restore it. On a phone the first
  launch records it once (about 500 frames).
- **Programs in zip archives, with their data**: a `.zip` holding a NEX and its
  directory is extracted and served to the NEX through the esxDOS stand-in
  (`program_archive.h`). This matters for ES-DE, which hands over one file
  (section 4.4).
- **`--no-sdcard`**: a NEX that needs nothing from NextZXOS runs with no card
  at all.
- **The slow-host policy**: `--when-slow-prefer audio|video`
  (`doc/design/DEGRADATION-POLICY-WHEN-SLOW.md`) already decides what gives
  when a frame costs more than its 20.26 ms.
- **A touch keyboard design**: the browser's on-screen Next keyboard
  (`web/jnext-touch-keyboard.js`) sends synthetic key events into SDL's own
  key handler, so the host-key filter, the input latch and the matrix behave
  as for a physical key. The same design works on Android, in whichever
  language (section 6.2).
- **A CRT effect on a GLES-class context**: the browser's CRT (`browser_crt.cpp`,
  crtemu on WebGL 1) runs on what is essentially OpenGL ES 2, which Android has.
- **A package guard**: `test/packaging/web-package-test.sh` refuses a web zip
  that holds anything named like a NextZXOS image. An APK guard is the same check.
- **`--benchmark N`**: the headless binary prints a machine-readable BENCH line;
  `make bench` runs the canonical workloads. Run through `adb`, the same binary
  measures a phone (Phase 0).

What does not port, and is compiled out or refused in the Android build, as in
the browser build: the NextPi (spawns QEMU), video recording (spawns ffmpeg),
the update check in a Play build (Play forbids self-updates; a GitHub build may
keep the "new version" notice), and the Qt GUI with the debugger. Android does
not let an app run binaries from writable storage (API 29+), which no remaining
feature needs.

---

## 3. The options in detail

### 3.1 A. Native APK from the SDL3 frontend (recommended)

**Shape.**

- `android/` (new): a Gradle project with one app module. Its native part is
  the existing top-level CMake, called by the Android Gradle Plugin with the
  NDK toolchain, `-DENABLE_QT_UI=OFF -DENABLE_DEBUGGER=OFF`, and an `ANDROID`
  arm in `CMakeLists.txt`:

  | piece | desktop | Android |
  |---|---|---|
  | SDL3 | distro package | built from a pinned SDL3 source release (sha256); its Java glue (`org.libsdl.app`) from the same release. SDL also publishes a prebuilt `SDL3-devel-<ver>-android.zip` (an AAR with prefab), handy for a spike, but F-Droid builds everything from source |
  | zlib | distro | the NDK's system `libz` |
  | libpng | distro | built from a pinned source release |
  | libcurl, OpenSSL | find_package | not used: a JNI download backend (`sdcard_provisioner_net_android.cpp` + a small Java class), SHA-256 from the portable implementation |
  | spdlog, nlohmann-json, FatFs, zot, FUSE core | vendored | unchanged (spdlog even has an Android logcat sink) |
  | NextPi, ffmpeg, update check | built | compiled out / refused with a message |
  | ESP-01 sockets, debug servers | built | can stay: Android allows sockets with the INTERNET permission; the ICMP ping socket is unverified on Android |

- `JnextActivity extends SDLActivity` (Java). SDL's own hook,
  `getArguments()`, returns JNEXT's argv: it is built from the Intent
  (section 4.3). Vita3K, an SDL-based emulator ES-DE launches, does exactly
  this. `getLibraries()` names `SDL3` and `jnext`.
- Before `SDL_main` the Java side sets `JNEXT_CONFIG_DIR` to the app's
  private storage. `default_state_dir()` already honours it, so the card,
  the configuration, the warm start, snapshots and the archive scratch area land
  in app storage with no code change.
- A small Java bridge for what native code cannot do on Android: copy a
  `content://` URI to a cache file (or hand over a file descriptor),
  download over HTTPS, read the display name of a document, and later the file
  pickers.

**Effort** (**estimate**): Phase 1 below, about 8-12 sub-issues, roughly the
size of the browser epic (12 sub-issues). Most of the work is new
infrastructure (Gradle, NDK provisioning, signing, an Android CI job) rather
than emulator code.

**Survives**: everything the SDL-only build has. Settings are CLI flags and
`--set` keys, as on the desktop, so the "every GUI setting has a CLI option"
rule holds by construction: an Android settings screen only writes keys.

**Maintenance**: the `ANDROID` CMake arm, ~1-2k lines of Java (**estimate**,
from Vita3K-sized glue minus its UI), one CI job, and Android's yearly
platform rules (target API, page size, signing). SDL absorbs most Android
churn (audio backends, input devices, display cutouts).

**Licence**: GPLv3 for JNEXT (the FUSE Z80 core is GPLv2-or-later, so
compatible), SDL3 zlib, libpng libpng licence, the vendored MIT/BSD
libraries. Fine for every channel; the app shows the licences like the web
zip's `licenses/` folder does.

### 3.2 B. Qt for Android

Qt 6 supports Android (arm64-v8a, armeabi-v7a, x86, x86_64; lowest supported
Android version 9, API 28). But JNEXT's Qt frontend (`src/gui`, `src/debugger`)
is about 28k lines of Qt Widgets code for a desktop: a menu bar, many dialogs, a multi-window debugger,
and an OpenGL 2.1 CRT overlay that would need a GLES port. On a phone, most
of it is unusable as it is; making it touch-friendly is a UI rewrite. CI would
have to provision Qt's Android kit, which no distro packages (the Qt installer
or a source build of Qt: a large new dependency), and every APK carries the Qt
libraries (**estimate** +20-40 MB). It would only pay off for the debugger on
a tablet or a Chromebook, which nobody has asked for. **Not recommended**; if
the debugger is ever wanted on Android, the remote debug servers (a desktop
debugger connected to the phone) are cheaper.

### 3.3 C. A libretro core

A core implements the libretro C API: `retro_run()` emulates one frame (as
`tick()` does) and hands the frame, the audio samples and the input polling
to RetroArch, which owns the window, the sound, the menus, the on-screen
overlays, save states (through `retro_serialize`, which JNEXT's snapshot
machinery could back), rewind and shaders. Firmware lives in RetroArch's
"system" directory, settings become "core options".

What it gains: one binary format for RetroArch on Android, Linux (including the
Linux handheld distributions that are built around RetroArch), Windows, macOS
and more; ES-DE already launches cores on Android with
`%EXTRA_LIBRETRO%=<core>_libretro_android.so`, so ES-DE's side is a
one-liner. The ZX Spectrum system in ES-DE for Android already uses the Fuse
core this way.

What it gives up: JNEXT's own frontend: its menus, the Preferences,
the SD card manager, the debugger, remote debugging, the CLI and `--set` (core
options instead), its touch keyboard (RetroArch's overlays instead), and the
first-run card download (libretro convention is that firmware is put in place
by the user; a core can download data, but it is unusual).

Costs: libretro's buildbot builds the core from a YAML script and a
`libretro-super` core-info entry, with its own toolchains per platform. That is
a second build system, outside the "CI runs the exact make targets" rule. On
Google Play, RetroArch has no core downloader (Play forbids downloading
executable code) and ships a curated list of cores; a new core reaches the Play
build only if libretro adds it (**unverified**: no public rule found). The
APK from retroarch.com downloads any core from the buildbot.

**Verdict**: worth doing one day, for reach rather than for Android: it is the
cheapest way onto the Linux handhelds. It is its own epic, after A, and A is not
its prerequisite: they share only the core.

### 3.4 D. The browser build, on Android

`https://jorgegv.github.io/jnext/` already runs on a phone, with the on-screen
keyboard shown automatically. The user guide says it "was tested under a
browser's touch-device emulation, not on real phones or tablets, and the
emulation speed on a phone has not been measured". It cannot be launched by
ES-DE with a game. A WebView or Trusted Web Activity wrapper APK could receive
the Intent, but it would then be an APK anyway, with wasm's speed penalty, and
reading the `content://` file into the page needs a Java bridge too. Its real value
now is **measurement**: anyone with an Android phone can open the page today
(Phase 0).

### 3.5 E. Termux or a Linux container

The Linux arm64 SDL build runs under Termux with an X server app, or in a
chroot. Zero work for us, a lot for the user, no Intent, no ES-DE. Not a
product; mention it in the guide at most.

---

## 4. ES-DE integration

### 4.1 How ES-DE launches an Android emulator

Android emulators are not started with a command line but with an **Intent**
(`android.content.Intent`). ES-DE's configuration expresses one with variables:

- `es_find_rules.xml` has an `androidpackage` rule per emulator:
  `<entry>package/activity</entry>`, several entries for forks or editions.
- An `es_systems.xml` command such as
  `%EMULATOR_SPECCY% %ACTIVITY_CLEAR_TASK% %ACTIVITY_CLEAR_TOP% %ACTION%=android.intent.action.VIEW %DATA%=%ROMSAF%`
  builds the Intent: the action, flags, the single **data URI**
  (`setData()`), any number of **extras** (`%EXTRA_name%=`, `%EXTRABOOL_`,
  `%EXTRAINTEGER_`, `%EXTRAARRAY_` for a string array), and the game.
- The game is passed one of three ways:
  - `%ROM%`: a plain file path (the old way: the emulator needs broad storage
    access to open it);
  - `%ROMSAF%`: a Storage Access Framework document URI,
    `content://com.android.externalstorage.documents/...`; the emulator can
    open it only if the user has granted it the folder beforehand;
  - `%ROMPROVIDER%`: a FileProvider `content://` URI with a temporary read
    grant from ES-DE ("the most modern approach"): nothing to set up in the
    emulator, but one file only, and only through `%DATA%`.
- `%EXTRAARRAY_` takes literal strings and a few special variables
  (`%BASENAME%`, `%ROMRAW%`, `%GAMEDIRRAW%`, `%ROMPATHRAW%`), not `%ROMSAF%` or
  `%ROMPROVIDER%`.

Today (checked 2026-12-02): ES-DE's Android `zxnext` system is a
`PLACEHOLDER` with extensions `.7z .zip`; no Android emulator runs it. The
Linux `zxnext` system launches CSpect and ZEsarUX with `.nex` and `.sna`, both
pointing the emulator's esxDOS root at the game's directory. JNEXT is in
neither file yet, on any platform.

### 4.2 How three open-source emulators do it

| emulator | how ES-DE calls it | how the emulator takes it |
|---|---|---|
| **Vita3K** (SDL-based, like JNEXT would be) | `%EXTRAARRAY_AppStartParameters%=-r,%INJECT%=%BASENAME%.psvita` | `Emulator extends SDLActivity`; `getArguments()` returns the `AppStartParameters` string array as argv; `onNewIntent()` relaunches when ES-DE sends a different game |
| **PPSSPP** | `%ACTION%=android.intent.action.VIEW %CATEGORY%=android.intent.category.DEFAULT %DATA%=%ROMSAF%` | `PpssppActivity` reads the Intent's data URI; the native code opens `content://` URIs through a JNI layer (`Common/File/AndroidContentURI`, `AndroidStorage`) that gets file descriptors from Java |
| **Dolphin** | `%ACTION%=android.intent.action.MAIN %CATEGORY%=android.intent.category.LEANBACK_LAUNCHER %EXTRA_AutoStartFile%=%ROMSAF%` | a string extra with a SAF URI; `ContentHandler.openFd()` (Kotlin) calls `openFileDescriptor(...).detachFd()` and hands the descriptor to native code |

Two patterns, then: the game in the **data URI** (PPSSPP, Speccy, most
emulators) or in an **extra** (Dolphin, DuckStation, melonDS); and native code
reaching `content://` through **file descriptors from Java**. SDL3 does the
latter itself: `SDL_IOFromFile()` opens `content://` URIs through
`Android_JNI_OpenFileDescriptor`, and SDL has an Android file dialog
(Storage Access Framework) since 3.2.

### 4.3 What JNEXT would accept

- **Action `VIEW` with the game as the data URI**, in all three forms:
  `content://` from a FileProvider (`%ROMPROVIDER%`, preferred: no setup),
  `content://` from SAF (`%ROMSAF%`), and a plain path or `file://` (`%ROM%`;
  works only where JNEXT can read the path, e.g. a tree the user granted).
- **The file name comes from the content resolver** (`OpenableColumns.DISPLAY_NAME`),
  not from the URI, whose last segment need not be the name. JNEXT detects the
  format from the extension.
- **The file is copied into the app's cache** under its own name, and JNEXT
  gets an ordinary path. JNEXT's loaders take paths, a NEX with a file handle
  keeps its file open and seeks in it, and the zip loader already extracts to a
  scratch directory, so a copy is the change that touches nothing else.
  (`/proc/self/fd/N` paths are the alternative; not needed for v1.)
- **Formats**: everything `--load` takes: `.nex`, `.jns`, `.sna`, `.szx`,
  `.z80`, `.tap`, `.tzx`, `.wav`, `.rzx`, and a `.zip` holding one of them.
  **Not `.7z`**, which JNEXT has no reader for and ES-DE's Android `zxnext` entry
  lists (question Q12).
- **Options as a string-array extra** (name to be agreed with ES-DE, e.g.
  `args`): extra command-line words, parsed by the same `cli_options.h` table,
  e.g. `--machine,128k` for ES-DE's `zxspectrum` system. The activity is
  exported (ES-DE must be able to start it), so any app can send it an Intent:
  only an **allowlist** of options is accepted from an Intent (machine,
  CPU speed, joystick type, display and audio `--set` keys), never one that names a
  path or writes the card (question Q10).
- **Behaviour a frontend expects**: start straight into the game, no dialog
  (except the one-time card consent on the very first run); Back, or Quit in
  the menu, ends the activity and returns to ES-DE; a new Intent while a game
  runs replaces it (as Vita3K does); a file that does not load shows the
  reason and returns.

### 4.4 Games with data files

A FileProvider grant covers one file. A NEX that reads its data files from its
own directory (the esxDOS stand-in serves the NEX's directory) sees an empty
directory when it arrives alone. Three answers, in order of cost:

1. **A zip of the game directory** works today: JNEXT extracts the whole
   directory and serves it to the NEX. ES-DE's `zxnext` entry already lists
   `.zip`. This is the answer for v1, and it goes in the guide.
2. The game run from **NextZXOS on the card**, as on the desktop.
3. Later: a folder the user grants once (SAF tree, `%ROMSAF%`), from which
   JNEXT copies the siblings, or an esxDOS host-filesystem backend over SAF. Only if
   asked for.

### 4.5 What ES-DE would add

ES-DE's own decisions, to be proposed to its developer on #255 once Phase 1 has an APK:

- `es_find_rules.xml`: `<emulator name="JNEXT">` with
  `<entry><package>/<activity></entry>`.
- `es_systems.xml`, `zxnext`: e.g.
  `%EMULATOR_JNEXT% %ACTIVITY_CLEAR_TASK% %ACTIVITY_CLEAR_TOP% %ACTION%=android.intent.action.VIEW %DATA%=%ROMPROVIDER%`,
  and the extension list (`.nex .sna .szx .tap .tzx .zip`, upper and lower case).
- Optionally JNEXT as an alternative emulator in `zxspectrum`, with
  `%EXTRAARRAY_args%=--machine,48k` and so on.
- Until an ES-DE release carries it, a user can add both entries in
  `ES-DE/custom_systems/`; the user guide gives the snippet.

The desktop ES-DE entries for JNEXT (`jnext --load %ROM%`) are not there
either; the same message can propose them.

---

## 5. ABIs, API levels and speed

### 5.1 ABIs

| ABI | ship? | why |
|---|---|---|
| arm64-v8a | **yes** | every current phone, tablet and handheld |
| x86_64 | **yes** | Chromebooks, the Android emulator (CI tests run there), Android-x86 |
| armeabi-v7a | no | only old or budget 32-bit devices (Cortex-A7/A53 class), far below the speed a Next needs (5.3); Play requires a 64-bit build of any native code, and 32-bit is optional |
| x86 | no | practically gone |

### 5.2 API levels

- **minSdk 26** (Android 8.0). SDL3 supports 21, but 26 brings AAudio and
  covers about 99% of active devices (secondary source, section 10). It is
  also the version from which developer verification is enforced.
- **targetSdk 36**: Google Play requires it for new apps and updates since
  2026-08-31; a GitHub-only APK may lag, but must not lag far (newer
  Android versions warn about apps that target old versions).
- **16 KB pages**: Play requires native libraries aligned for 16 KB pages
  for apps targeting 35+. NDK r28 and later align by default; the Android
  Gradle Plugin 8.5.1+ packages them correctly. A pinned recent NDK covers it.

### 5.3 Is JNEXT fast enough on a phone?

**What a host must do per emulated second**: a Next at 28 MHz runs 567,264
T-states per frame, about 28.4 million per second at 50 Hz, plus the video
composition and the audio of 50 frames; a 48K runs 69,888 T-states per frame
(3.5 million per second). The frame budget is 20.26 ms.

**Measured on the dev host** (AMD Ryzen AI 5 340, one core at 4.9 GHz,
non-PGO Release build, `make bench`, `test/bench/baseline-55809a6f7.txt`,
2026-11-27):

| workload | fps | ms per frame | times real time |
|---|---:|---:|---:|
| boot-nextzxos (28 MHz, busy) | 291.9 | 3.43 | 5.8 |
| beast (28 MHz) | 703.0 | 1.42 | 14 |
| ctc-dac-28 | 738.6 | 1.35 | 15 |
| copper-demo | 997.8 | 1.00 | 20 |
| bifrost (48K, TAP) | 1025.4 | 0.98 | 20 |

The beast and copper-demo figures include the idle shortcuts added in
November (the CPU fast-forwards through HALT, the Copper through its WAITs).
A 28 MHz program that never halts does not get them; before them (2026-11-03,
`baseline-2d2e86c7e.txt`) copper-demo cost **7.1 ms** per frame, the figure used
below as the worst case. In the browser bench (Chrome, wasm, same host), the
heaviest regression NEX programs average 7.5-8.3 ms per frame, which at wasm's
estimated 1.5-2.5 times penalty agrees with ~3.5-5 ms native.

**Scaled to Android chips** by Geekbench 6 single-core score (host about
2700; secondary sources in section 10). This is a crude proxy: an emulator's
inner loop is branchy and cache-bound, and phones throttle under sustained load,
so read these as **estimates, +-50%**:

| chip (typical devices) | GB6 single-core | ratio | 48K program | heavy Next program (3.4 ms here) | worst case (7.1 ms here) |
|---|---:|---:|---:|---:|---:|
| Snapdragon 8 Elite (2024-25 flagships, newest handhelds) | ~3100 | 0.9 | 0.9 ms | 3.0 ms | 6.2 ms |
| Snapdragon 8 Gen 2 (2023 flagships; Retroid Pocket 6, AYN Odin 2 and Thor) | ~2000 | 1.35 | 1.3 ms | 4.6 ms | 9.6 ms |
| Snapdragon 865 (2020 flagships; Retroid Pocket 5, AYN Thor Lite) | ~1120 | 2.4 | 2.4 ms | 8.3 ms | 17 ms |
| Unisoc T618 (budget tablets, older Anbernic handhelds) | ~450 | 6 | 5.9 ms | 21 ms | 43 ms |

Rendering, audio and the OS take part of the 20.26 ms too; take ~15 ms as the
practical budget (**estimate**). Then: 8 Gen 2 and newer run everything with
room; 865 class runs most programs and is borderline on the worst ones; T618
class runs the 48K and 128K machines and HALT-idle Next programs, not busy 28 MHz
ones. The slow-host policy (`--when-slow-prefer`) decides what gives there.

Three things can move these numbers: the build is clang without PGO at first
(clang PGO on Android is possible later, by training on a device); the
emulation thread must stay on a big core (Android's performance-hint API,
API 31+, can ask for it); and thermal throttling on a phone without a fan.
**Phase 0 replaces this table with measurements** before any APK work.

---

## 6. Android-specific problems

### 6.1 Storage

- **JNEXT's state directory** is the app's private storage (`JNEXT_CONFIG_DIR`,
  2.2): card, configuration, warm start, snapshots, scratch. No storage
  permission is needed for it. `MANAGE_EXTERNAL_STORAGE` ("all files access")
  is not requested: Play allows it only for a few app categories, and nothing
  needs it.
- **The NextZXOS card. Hard rule: the image is copyrighted and is never
  bundled in the APK, its assets, a CI artifact, a release, or the repo.**
  It is made on the device at first run, exactly as the desktop does:
  - JNEXT asks for consent (an SDL message box works on Android), downloads
    `sn-emulator-26.11a.zip` (67 MB) from specnext.com over HTTPS with the
    Java backend, checks the pinned sha256, and builds the card;
  - which card is question Q7. The desktop's flow keeps the pristine 1 GB image
    beside the patched 1 GB card (2 GB on disk); on a phone the
    `minimal_card` builder fits better: one forward pass over the zip, a 40 MiB
    card, with /GAMES and /APPS if wanted. It is the browser's code, already
    tested;
  - Android's automatic backup must not upload it: `allowBackup="false"`, or
    backup rules excluding the card directory (a 1 GB card is over the backup
    limit anyway, but the rule makes it explicit);
  - `--no-sdcard` stays available for NEX files that need no NextZXOS;
  - later: "use my own card": a card image the user picks (SAF), copied into app
    storage, never modified without the user's say-so, as on the desktop.
- **Game files**: from ES-DE as in 4.3; from JNEXT's own picker through SAF
  (`ACTION_OPEN_DOCUMENT`, or SDL's Android file dialog), copied to the cache
  the same way.
- **What JNEXT writes** (snapshots, screenshots, tape saves) stays in app
  storage; an "export" (share sheet or `ACTION_CREATE_DOCUMENT`) is Phase 3.
- **Guest writes to the card** must survive the process being killed: flush the
  card file when the app goes to the background (6.5).

### 6.2 Input

- **Gamepads**, including the built-in controls of handhelds: SDL3's gamepad
  layer, already mapped by JNEXT to Kempston, Sinclair and MD joysticks. The
  buttons a joystick does not use (Select, Start, L3, R3, or a combination)
  open the menu, toggle the keyboard, reset, NMI.
- **Physical keyboards** (Bluetooth, USB, Chromebooks, DeX): SDL key events
  into JNEXT's existing PC-key mapping; the Alt host hotkeys work.
- **Mouse**: Kempston mouse through SDL's relative mode (pointer capture,
  API 26+).
- **Back button**: SDL delivers it as a key; it opens the menu (Back twice, or
  Quit, returns to ES-DE).
- **Touch**: an on-screen Next keyboard and an on-screen joystick (Phase 2).
  Two ways to build them (question Q9):
  - drawn by JNEXT itself in C++, with SDL's renderer and touch events: one
    implementation for every SDL target (also Linux handhelds and touchscreen
    laptops), and testable by the existing suites, which already drive the real
    `SdlInput::poll()`;
  - an Android View over SDL's surface that injects key events into SDL (the web
    keyboard's design, and Vita3K's overlay): native look, but outside JNEXT's
    test harnesses.
  The layout (58 Next keys from 504 px of width, a compact one below) is the web
  keyboard's either way.

### 6.3 Audio

SDL3 uses AAudio (OpenSL ES as fallback). JNEXT's audio pacing
(`audio_pacing.h`) already derives the emulation rate from the device queue,
whatever its latency, so a 60, 90 or 120 Hz display is no different from a
desktop's 60 Hz monitor. Bluetooth headsets add latency (often 150 ms or more:
general knowledge, not measured), not breakage. Sound pauses with the app and
on a phone call (audio focus).

### 6.4 Video, orientation, scaling

- SDL's renderer on OpenGL ES (or Vulkan); the 640x256 framebuffer shown at
  5:4, letterboxed, as in the browser; an integer-scale option.
- **Landscape** by default (handhelds, phones held sideways); **portrait** on a
  phone puts the screen at the top and the keyboard below (Phase 2).
- Android 15+ draws apps edge to edge, under notches and cut-outs; SDL reports
  the safe area, and the picture and the on-screen controls stay inside it.
- 50 Hz on a 60 Hz panel judders slightly, as on a desktop monitor. Android 11+
  lets an app ask for a frame rate (`Surface.setFrameRate`); a panel with 50,
  100 or 120 Hz modes could then show 50 Hz cleanly (Phase 3; unverified per
  device).
- CRT effect: the browser's GLES-class CRT, later.

### 6.5 Lifecycle

- When the app goes to the background SDL sends
  `SDL_EVENT_WILL_ENTER_BACKGROUND` and, by default, blocks its event loop until
  the app returns. JNEXT then pauses emulation and sound, flushes the card, and
  writes a resume snapshot (`.jns`), because Android may kill a background
  process without notice.
- A launch from ES-DE always starts the game it names; the resume snapshot is
  offered only when JNEXT is opened by itself (as DuckStation's
  `resumeState=false` extra shows, frontends want a clean start).
- Rotation and resizing (foldables, split screen) must not restart the
  activity: SDL's manifest declares the configuration changes it handles.

### 6.6 Menus and settings

The SDL frontend has no menus (it reports to the log). Android needs:

- an **in-game menu** (Back or a gamepad combination): resume, reset, NMI
  (the two Next buttons), quick save and load, keyboard on/off, settings,
  quit;
- a **start screen** when JNEXT is opened by itself: open a file, recent
  programs, boot NextZXOS, card status, settings, licences;
- **settings** written as `--set` keys into `jnext.conf`, so every setting
  also exists on the command line, as on the desktop.

Phase 1 needs only quit, reset and pause (gamepad combination or Back); the
rest is Phase 2.

---

## 7. Build and release

### 7.1 Building

- **Make targets**, so CI and local runs are the same commands: e.g.
  `make android-apk` (debug APK), `make package-android` (release APK, signed
  when the key is present), `make unit-test-android`.
- **Toolchain**, provisioned and pinned like the Emscripten SDK
  (`test/provision-emsdk.sh` into `~/.cache/jnext/tools`): the Android SDK
  command-line tools, platform and build-tools, the NDK, Gradle (through its
  wrapper) and the Android Gradle Plugin; a JDK 17 or 21 from the distro
  (`dnf install java-21-openjdk`). Accepting the SDK licence is a scripted step.
  All of these are new dependencies (question Q8).
- **Tests**:
  - `make unit-test-android`: the SDL-only suites cross-built as plain NDK
    executables and run with `adb shell` on an x86_64 Android emulator, the
    way `unit-test-wasm` runs them under node and `unit-test-win` under wine;
    `JNEXT_TARGET_OS` (already `android` from CMake's system name) and the
    `# os:` directive decide which suites exist there;
  - the screenshot regression rows through the headless binary, the same way;
  - an APK smoke test: install, start the activity with a test NEX by Intent,
    take a `--delayed-screenshot`, pull and compare it;
  - a package guard: the APK holds no file named like a NextZXOS image and no
    FAT image (as `web-package-test.sh` does for the web zip);
  - the SD image these tests need is provisioned at run time on the CI host and
    pushed to the emulator, as every other suite does; never an artifact.
- **The emulator in CI** needs KVM. GitHub's Linux runners expose `/dev/kvm`
  after a udev rule; JNEXT's jobs run in a `fedora:45` container, which would also
  need the device passed in (`--device /dev/kvm`). **Unverified: a spike**
  (Phase 1). arm64 correctness is covered by the macOS arm64 CI already; arm64
  Android itself is tested on real devices by hand.

### 7.2 Signing

- One **release key** for the life of the app, made by the owner, kept offline
  and as a GitHub Actions secret for `release.yml`, never committed. A lost key
  means no more updates (users must uninstall), and developer verification
  registers its fingerprint.
- CI branch builds use a debug key and are not published.
- If Play is ever used: Play App Signing (Google holds the app key, we hold an
  upload key). F-Droid signs with its own key unless the build is reproducible
  and matches ours. Different signers on different channels mean a user cannot
  update from one channel's APK to another's without reinstalling.

### 7.3 Versioning

`versionName` is `version.yaml`'s version, read at build time like every other
consumer (no copy; `sync-version-test` keeps guarding that). `versionCode` must
grow with every release: `MAJOR*1000000 + MINOR*1000 + PATCH` (1.5.0 gives
1005000; patch numbers stay far below 1000), computed by the build. Per-ABI
APKs, if wanted, add a final ABI digit.

### 7.4 Distribution

| channel | what it demands | fit |
|---|---|---|
| **GitHub Releases** (an APK asset on each public release) | a `release.yml` job; nothing else | **v1** |
| **Obtainium** (installs and updates APKs straight from GitHub releases) | stable asset names (not re-checked for this report) | **v1**, free with the above |
| **F-Droid** | FOSS, built by F-Droid from source with FOSS tools (the SDK/NDK are an accepted exception), no prebuilt binaries (SDL from source), a metadata merge request; signed with F-Droid's key unless the build reproduces ours. Its policy on AI-generated code is under discussion (a board member opposes such apps; no decision found) | later; risk: JNEXT's code is AI-generated |
| **IzzyOnDroid** | developer-signed APKs from GitHub releases, 30 MB at most; "Vibe-coded apps will be rejected", and games are "unlikely to be accepted" | **not an option** |
| **Google Play** | $25 account with identity verification; a new personal account must run a closed test with 12 testers for 14 days before production; AAB format; target API 36; 16 KB pages; privacy policy and Data safety form; review. Emulators are allowed if they ship no ROMs (general Play practice, not re-checked); the card is data downloaded at run time from its publisher (review risk, **unverified**) | optional, later, only if the owner wants it |

**Android developer verification** (Google, from 2026-09-30 in four countries
for Play-certified devices, globally in 2027): apps from developers who did
not verify and register the package name and signing key can only be
installed after a one-time "advanced flow" (developer mode, a restart, a
24-hour wait) or with `adb`. Registering takes an Android Developer Console
account with a government ID and $25 (or a free "limited distribution" account,
up to 50 devices). F-Droid-signed builds can be registered by the developer
too. GitHub-APK users are not affected until the 2027 rollout reaches them, but
registration should precede it (question Q3).

---

## 8. Recommendation and phases

**Option A**, in four phases. One branch per sub-issue off
`epic255-android-port`; the epic reaches `main` in one merge after its CI run,
as the browser epic did. Sizes are **estimates**, in sub-issues, with the
browser epic (12 sub-issues, about ten days of autonomous runs) as the yardstick.

| phase | deliverable | acceptance | size |
|---|---|---|---|
| **0. Measure** | the headless core cross-built with the NDK for arm64 (a plain executable, no APK); `--benchmark` on the canonical workloads and the regression NEX set, run with `adb` on two or three real devices (the owner's, and handheld owners asked on #255); the published web page on the same phones | a measured table replaces 5.3's estimates; the owner decides the speed floor (Q5) and go/no-go | 1 |
| **1. The ES-DE build** | `ANDROID` CMake arm (SDL3, libpng from pinned source, NDK zlib, curl/OpenSSL out); Java download backend; `JnextActivity` with Intent-to-argv (content URI copy, display name, allowlisted extras); card at first run with consent; gamepad, keyboard, Back menu (pause, reset, quit); lifecycle pause and card flush; `make android-apk`, `make package-android`, `make unit-test-android` on the emulator, the APK guard, the `release.yml` job; user guide chapter with the ES-DE `custom_systems` snippet | a test NEX, TAP and zipped NEX-with-data start from an Intent in the emulator and on a real device; unit suites green on the emulator; a signed APK on a release; ES-DE's developer can add JNEXT | 8-12 |
| **2. Phones** | touch keyboard and touch joystick; portrait layout; in-game menu (snapshots, NMI, settings); start screen with picker and recent list; resume snapshot on background; safe areas | a touch-only phone can boot NextZXOS, type, and play a keyboard game and a joystick game | 5-8 |
| **3. Reach and polish** | developer verification registration; F-Droid submission (if Q13 says so), reproducible-build attempt; Play (only if Q2 says so); CRT on GLES; 50 Hz display mode; "use my own card"; export of saves; SAF folder for NEX data | per item | 4-8 |

A **libretro core** is a separate epic, if wanted (Q1).

**Risks**

1. **Speed on the devices people own.** The table in 5.3 is a proxy; budget
   handhelds may not run 28 MHz programs. Phase 0 exists to find out before any
   other work is done.
2. **Android's moving rules**: a new target API every year, page-size and
   signing requirements, developer verification in 2027. Each is small, but they
   recur, and a lapse silently ages the app.
3. **The signing key** is a single point of failure for updates.
4. **Store policy**: F-Droid's coming AI policy may exclude JNEXT; IzzyOnDroid
   already does; Play review is unpredictable for emulators that download
   firmware.
5. **Testing on real hardware** is manual: CI covers the x86_64 emulator, not
   arm64 phones, GPUs, audio stacks or controllers. Testers with devices are
   needed, and the ES-DE community is the natural pool.
6. **A new language in the tree** (Java, plus Gradle): small, but outside
   the C++ review habits, and SDL's Java glue must move in step with SDL.
7. **ES-DE's timeline** is its developer's; JNEXT's side can be finished and
   still wait for an ES-DE release (custom_systems bridges the gap).
8. **The card rule**: Android's tooling encourages bundling assets and
   uploading test artifacts; the APK guard and the run-time provisioning in CI
   are what enforce the rule.

---

## 9. Open questions for the owner

Each with the recommended default.

| # | question | recommended default |
|---|---|---|
| Q1 | Which delivery: native SDL3 APK, Qt, libretro, or several? | **DECIDED (owner, 2026-12-02): option A, native SDL3 APK; libretro core only on demand; no Qt** |
| Q2 | Which channels for the first release? | **DECIDED (owner, 2026-12-02): GitHub Releases APK with Obtainium first; Google Play decided after Phase 2** |
| Q3 | Register for Android developer verification (government ID, $25, Android Developer Console) before the 2027 global rollout, or leave users to the advanced flow? | **DECIDED (owner, 2026-12-02): register before the 2027 rollout** |
| Q4 | Package name (permanent: verification, signing and stores bind to it) | **DECIDED (owner, 2026-12-02):** **`io.github.jorgegv.jnext`** (follows the repository, needs no domain); `es.jogv.jnext` if the owner prefers the domain |
| Q5 | Speed floor, as the browser epic had one | **DECIDED (owner, 2026-12-02):** **50 fps over the regression NEX set at 3.5 and 28 MHz on a Snapdragon 865-class device**; slower chips supported as best effort; revisited with Phase 0's numbers |
| Q6 | ABIs and API levels | **DECIDED (owner, 2026-12-02):** **arm64-v8a + x86_64; minSdk 26; targetSdk 36**; no 32-bit |
| Q7 | Which card on the phone? | **DECIDED (owner, 2026-12-02):** **The minimal card plus /GAMES and /APPS (40 MiB)**, built on the device from the official zip by the browser's code; the 1 GB card (2 GB with the pristine copy) only through "use my own card" |
| Q8 | Approve the new build dependencies: Android SDK tools and NDK, Gradle (wrapper) and the Android Gradle Plugin, a distro JDK; SDL3 and libpng from pinned source releases | **DECIDED (owner, 2026-12-02):** **Approve**, all pinned by version and sha256 and provisioned like the Emscripten SDK |
| Q9 | Touch keyboard and joystick: drawn by JNEXT in C++ (one implementation, tested by the existing harnesses) or an Android View overlay? | **DECIDED (owner, 2026-12-02):** **C++ in the SDL frontend** |
| Q10 | Accept extra command-line options from the launching app, and which? | **DECIDED (owner, 2026-12-02):** **Yes, an allowlist** (machine, CPU speed, joystick, display and audio keys); nothing that names a path or writes the card |
| Q11 | Java or Kotlin for the glue? | **DECIDED (owner, 2026-12-02):** **Java**: SDL's own glue is Java, so one language and no Kotlin toolchain; the glue stays small |
| Q12 | `.7z` games (ES-DE's Android `zxnext` entry lists `.7z`): add a 7z reader, or ask ES-DE not to list it for JNEXT? | **DECIDED (owner, 2026-12-02):** **Ask ES-DE**; `.zip` covers games with data |
| Q13 | F-Droid, given its pending AI policy | **DECIDED (owner, 2026-12-02): wait until F-Droid has a policy on AI-written code** |
| Q14 | Test devices: does the owner have an Android phone or handheld? Who else tests? | **DECIDED (owner, 2026-12-02):** Owner's device for Phase 0 if any, plus a request on #255 for handheld owners (Snapdragon 865, 8 Gen 2, a budget chip) |
| Q15 | Scope of milestone v1.6 | **DECIDED (owner, 2026-12-02):** **Phases 0-2**: Phase 1 alone serves ES-DE on handhelds, but a phone without a touch keyboard cannot type |

---

## 10. Sources

Fetched 2026-12-02 unless stated otherwise. Secondary sources (benchmark sites,
blogs) are marked as such; their numbers vary by device and test run.

ES-DE:

- ES-DE Android user documentation:
  <https://gitlab.com/es-de/emulationstation-de/-/blob/master/ANDROID.md>
  (FileProvider vs SAF, per-system scoped storage)
- ES-DE developer documentation, Android section (the Intent variables
  `%ACTION%`, `%DATA%`, `%EXTRA_`, `%EXTRAARRAY_`, `%ROM%`, `%ROMSAF%`,
  `%ROMPROVIDER%`, `androidpackage` find rules, `custom_systems`):
  <https://gitlab.com/es-de/emulationstation-de/-/blob/master/INSTALL-DEV.md>
- ES-DE Android and Linux system and find-rule files (`zxnext` PLACEHOLDER on
  Android; CSpect and ZEsarUX on Linux; no JNEXT):
  <https://gitlab.com/es-de/emulationstation-de/-/tree/master/resources/systems/android>,
  <https://gitlab.com/es-de/emulationstation-de/-/tree/master/resources/systems/linux>
  (ES-DE now also publishes them at git.es-de.org)
- Android Intent API: <https://developer.android.com/reference/android/content/Intent>;
  FileProvider: <https://developer.android.com/reference/androidx/core/content/FileProvider>;
  Storage Access Framework: <https://developer.android.com/guide/topics/providers/document-provider>

Emulators:

- Vita3K, `Emulator extends SDLActivity`, `getArguments()` from the
  `AppStartParameters` extra:
  <https://github.com/Vita3K/Vita3K/blob/master/android/app/src/main/java/org/vita3k/emulator/Emulator.java>
- PPSSPP, `PpssppActivity` and the content-URI layer:
  <https://github.com/hrydgard/ppsspp/tree/master/android/src/org/ppsspp/ppsspp>,
  <https://github.com/hrydgard/ppsspp/tree/master/Common/File>
- Dolphin, `ContentHandler.openFd()`:
  <https://github.com/dolphin-emu/dolphin/blob/master/Source/Android/app/src/main/java/org/dolphinemu/dolphinemu/utils/ContentHandler.kt>

SDL3:

- Android README (API 21 floor, NDK and SDK versions, lifecycle events,
  assets, CMake toolchain, ABIs):
  <https://github.com/libsdl-org/SDL/blob/main/docs/README-android.md>
- `content://` in `SDL_IOFromFile()`:
  <https://github.com/libsdl-org/SDL/blob/main/src/io/SDL_iostream.c>;
  Android file dialog: <https://github.com/libsdl-org/SDL/tree/main/src/dialog/android>
  (both also on `release-3.2.x`)
- Release assets incl. `SDL3-devel-3.4.20-android.zip`:
  <https://github.com/libsdl-org/SDL/releases/tag/release-3.4.20>

Google:

- Target API level: <https://developer.android.com/google/play/requirements/target-sdk>,
  <https://support.google.com/googleplay/android-developer/answer/11926878>
- 16 KB page sizes: <https://developer.android.com/guide/practices/page-sizes>
- Developer verification, timeline, FAQ (fees, limited distribution, advanced
  flow, ADB), open-source registration:
  <https://developer.android.com/developer-verification>,
  <https://developer.android.com/developer-verification/guides/faq>,
  <https://developer.android.com/developer-verification/guides/open-source-app-registration>
- Testing requirement for new personal Play accounts:
  <https://support.google.com/googleplay/android-developer/answer/14151465>
- Hardware-accelerated Android emulators on GitHub Actions:
  <https://github.blog/changelog/2024-04-02-github-actions-hardware-accelerated-android-virtualization-now-available/>

Other channels:

- F-Droid inclusion policy: <https://f-droid.org/en/docs/Inclusion_Policy/>;
  reproducible builds: <https://f-droid.org/en/docs/Reproducible_Builds/>;
  AI policy discussion (forum, blog; secondary):
  <https://forum.f-droid.org/t/f-droid-policy-on-libre-ai/33279>,
  <https://neilzone.co.uk/2026/09/my-views-on-genai-and-f-droid/>
- IzzyOnDroid inclusion policy: <https://izzyondroid.org/docs/general/AppInclusionPolicy/>
- Obtainium: <https://github.com/ImranR98/Obtainium> (not re-read for this report)
- RetroArch on Google Play (no core downloader, curated cores):
  <https://www.libretro.com/index.php/retroarch-android-new-versions-for-play-store-please-read/>;
  libretro core development: <https://docs.libretro.com/development/cores/developing-cores/>
- Qt for Android: <https://doc.qt.io/qt-6/android.html>,
  <https://www.qt.io/blog/android-15-and-16-support> (Android 9 floor)

Benchmarks and market (secondary):

- Geekbench 6 single-core: Ryzen AI 5 340 ~2,540-2,820
  (<https://nanoreview.net/en/cpu/amd-ryzen-ai-5-340>,
  <https://www.cpu-monkey.com/en/cpu-amd_ryzen_ai_5_340>); Snapdragon 865
  ~1,120 and 8 Gen 2 ~2,000
  (<https://cputronic.com/soc/compare/qualcomm-snapdragon-865-vs-qualcomm-snapdragon-8-gen-2>);
  8 Elite ~3,000-3,230
  (<https://www.cpu-monkey.com/en/cpu-qualcomm_snapdragon_8_elite>);
  Unisoc T618 ~400-470 (<https://nanoreview.net/en/soc/unisoc-tiger-t618>)
- Handheld chips (Retroid Pocket 6 and AYN Thor on 8 Gen 2, Thor Lite on 865):
  <https://tech-insider.org/ca/retroid-pocket-6-vs-ayn-odin-3-vs-ayn-thor-2026/>
- Android version coverage (API 26 ~99%, API 28 ~97%):
  <https://capgo.app/android-distribution-chart/>

If this plan is approved, the links the project will keep relying on (ES-DE's
Android docs, SDL's Android README, the Intent and verification pages) move to
`doc/REFERENCES.md`, the project's single list of external references.
