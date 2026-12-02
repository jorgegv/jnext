# JNEXT on Android: detailed plan (epic #255)

Status: **plan for the sub-issues of #255** (2026-12-02). It turns the decided
port plan (`ANDROID-PORT-PLAN.md`, every question of its section 9 decided by the
owner on 2026-12-02) into sub-issues for Phases 0-2, which are milestone v1.6.
Phase 3 is listed at the end and filed when Phase 2 lands.

Sources: `ANDROID-PORT-PLAN.md` (the research report and the owner's
decisions), the browser epic's plan (`doc/webassembly/DETAILED-PLAN.md`, the
format precedent), and the tree of `epic255-android-port` at `44abf16c7`
(= `main` v1.5.0, `222c23cd9`, plus the two plan documents). Every claim about
the tree below was checked there; section 8 lists where the report was wrong or
incomplete.

---

## 1. Goal

A user installs one APK from GitHub Releases (through Obtainium), and:

- ES-DE launches a ZX Spectrum Next program in JNEXT with an Intent, as it
  launches any other Android emulator, and gets control back when the user
  quits (Phase 1);
- on a handheld or with a Bluetooth keyboard or gamepad, the program is
  playable (Phase 1);
- on a touch-only phone, the user can boot NextZXOS, type, and play a keyboard
  game and a joystick game (Phase 2).

The Android build is the same emulator as the desktop one: the same core, the
SDL-only frontend, the same CLI and `--set` keys, the same tests. Not a fork.

### 1.1 Use cases

| id | who | what |
|---|---|---|
| U1 | ES-DE user | picks a `.nex`, `.tap`, `.tzx`, `.sna`, `.szx`, `.z80` or `.zip` in ES-DE's `zxnext` system; JNEXT starts straight into it; Back, then Quit, returns to ES-DE |
| U2 | ES-DE user | the same in ES-DE's `zxspectrum` system, with `--machine 48k` passed as an Intent extra |
| U3 | handheld user | plays with the built-in controls (Kempston, Sinclair or MD joystick), pauses, resets, quits from a button combination |
| U4 | first-run user | is asked once to download NextZXOS from specnext.com; the card is built on the phone; later launches are fast (warm start) |
| U5 | phone user | types on the on-screen Next keyboard, plays with the on-screen joystick, in landscape or portrait |
| U6 | phone user | opens JNEXT from the launcher, picks a file or a recent program, boots NextZXOS, changes settings |
| U7 | maintainer | every public release carries a signed APK, built by CI with the same make targets a local run uses |

### 1.2 Decisions this plan builds on (owner, 2026-12-02)

| report Q | decision |
|---|---|
| Q1 | option A: native APK from the SDL-only frontend; no Qt; a libretro core only on demand |
| Q2, Q3, Q13 | GitHub Releases APK + Obtainium first; developer verification registered before the 2027 rollout; Google Play decided after Phase 2; F-Droid waits for its AI policy |
| Q4 | package `io.github.jorgegv.jnext` |
| Q5 | speed floor: 50 fps over the regression NEX set at 3.5 and 28 MHz on a Snapdragon 865-class device; slower chips best effort; revisited with Phase 0's numbers |
| Q6 | arm64-v8a + x86_64; minSdk 26; targetSdk 36; no 32-bit |
| Q7 | the minimal card plus /GAMES and /APPS (40 MiB), built on the device from the official zip by `minimal_card` |
| Q8 | new build dependencies approved, all pinned by version and sha256 |
| Q9 | touch keyboard and joystick drawn in C++ in the SDL frontend |
| Q10 | Intent options: an allowlist (machine, CPU speed, joystick, display and audio keys); nothing that names a path or writes the card |
| Q11 | Java for the glue |
| Q12 | `.7z`: ask ES-DE not to list it for JNEXT |
| Q14 | the owner's device for Phase 0; a request on #255 for handheld testers |
| Q15 | milestone v1.6 = Phases 0-2 |

### 1.3 Project constraints (CLAUDE.md), as they apply here

| id | constraint | how this plan meets it |
|---|---|---|
| C1 | CI runs the exact make targets a local run uses; no CI-only steps | every Android job is a `run: make <target>`: `android-core`, `bench-android` (local only, like `bench-web`), `unit-test-android`, `regression-android`, `android-apk`, `package-android`, `android-package-test` |
| C2 | every GUI setting has a CLI option | every Android setting is a `config_keys` row (`--set`), with a dedicated flag where one is wanted; the settings screen is generated from that table (A15) |
| C3 | every spawned process runs under `LANG=C` | the Android build spawns nothing (NextPi and video recording are compiled out, A01); the host-side scripts run `adb`, `curl`, `unzip`, `sdkmanager` and Gradle with `LC_ALL=C LANG=C`, and the device side of `adb shell` gets the same |
| C4 | a SKIP is a failure; manifests pin counts | Android-only rows go into suites declared in `test/unit-tests.conf` under an `# os:` the harness checks; on-device behaviour no gate can see is named as such in each sub-issue, never a skipped row |
| C5 | the NextZXOS image is NEVER in a commit, an APK, a CI artifact or a release asset | the card is built on the device at run time; the APK guard (A05, A09) refuses any image name and any FAT/MBR boot sector in any entry; the emulator's AVD is never cached or uploaded after a card was pushed to it (A03) |
| C6 | no hard-coded version | `versionName` / `versionCode` and the APK name come from `version.yaml` at build time; `sync-version-test.sh` gains the Android files (A05) |
| C7 | program text is ASCII | `lint-ascii-text` covers the Java sources too (A05 extends its scan) |
| C8 | `make test-affected` classifies every tracked file | each sub-issue adds `test/test-affected.conf` rules for the paths it creates (`android/**`, `packaging/android/**`, `test/adb-run.sh`, `test/provision-android.sh`), and the planner learns to name `unit-test-android` for `__ANDROID__` code (A03) |

---

## 2. Architecture

### 2.1 The build

- **Native code is built by JNEXT's own CMake**, with the NDK's toolchain file
  (`$NDK/build/cmake/android.toolchain.cmake`, `ANDROID_ABI`,
  `ANDROID_PLATFORM=26`), configured through `test/cmake-configure-guard.sh`
  exactly as `wasm-core` is. One build tree per ABI:
  `build/android-core-<abi>` (Release, headless and bench, Phase 0),
  `build/android-unit-test-x86_64` (the test tree), `build/android-app-<abi>`
  (the `libjnext.so` the APK carries).
  - Rejected: the Android Gradle Plugin's `externalNativeBuild`. It would be a
    second configure of the same tree outside the guard, ccache and the make
    targets, and the test tree would not be the configuration the APK ships.
- **Gradle only packages**: `android/` is a Gradle project with one app module
  whose `jniLibs` are the CMake outputs and whose Java sources are JNEXT's glue
  plus SDL's own `org.libsdl.app` classes, copied at build time from the pinned
  SDL source release (so the Java glue can never drift from the SDL it pairs
  with; never a hand-kept copy in the tree). No AndroidX, no Kotlin.
  - Gradle is a pinned `gradle-<ver>-bin.zip` provisioned with its sha256
    into `~/.cache/jnext/tools`, like the emsdk. **No `gradle-wrapper.jar` is
    committed** (a binary in the tree, which also trips F-Droid's scanner).
  - Every Maven artifact the Android Gradle Plugin pulls is pinned by version
    in the build file and by sha256 in `android/gradle/verification-metadata.xml`
    (Gradle dependency verification, strict mode), so the approved "pinned by
    version and sha256" holds for the transitive set, not just the top.
- **Dependencies for Android** (owner-approved, Q8):

  | piece | desktop | Android |
  |---|---|---|
  | SDL3 | distro (3.4.20 on Fedora 45) | the same version, built from its pinned source release (sha256) per ABI by `test/provision-android.sh`; its Java glue from the same tarball |
  | libpng | distro | pinned source release, built per ABI the same way |
  | zlib | distro | the NDK's `libz` |
  | libcurl, OpenSSL | `find_package` | not used: `sdcard_provisioner_net_android.cpp` (JNI to a Java HTTPS downloader, A07); SHA-256 from `core/sha256_stream.h` |
  | spdlog, nlohmann-json, FatFs, zot, FUSE core | vendored | unchanged; spdlog's `android_sink` sends the log to logcat in the app |
  | NextPi (posix_spawn of QEMU), video recording (`system()` of ffmpeg) | built | compiled out, and their flags refused with a reason (`cli::android_refusal`, A01). Not optional: bionic declares `posix_spawn` only from API 28, and minSdk is 26 |
  | ESP-01 sockets, debug servers, the script host | built | kept: Android allows sockets with the INTERNET permission. The ICMP ping socket (`esp_ping.cpp`) is unverified on Android; its failure is the existing "ping failed" reply |
  | JDK | n/a | distro `java-21-openjdk-devel` (added to `test/ci-deps.sh`) |
  | Android SDK cmdline-tools, platform-tools, build-tools, platform 36, NDK (r28 or later: 16 KB pages by default), emulator, one x86_64 system image | n/a | each a pinned zip from `dl.google.com` with its sha256, unpacked by `test/provision-android.sh` (no `sdkmanager` network resolution), the licence acceptance scripted |

  The exact versions are chosen when A01 and A03 are implemented (the newest
  stable at that time) and written once, in `test/provision-android.sh`.
- **Two native targets from `src/main.cpp`**, as the browser build has
  `jnext` and `jnext_web`:
  - `jnext`, a plain NDK executable: headless runs, `--benchmark`, the
    regression rows over `adb` (A01, A02, A04);
  - `jnext_android`, the shared library `libjnext.so` with
    `JNEXT_ANDROID_APP=1`, whose `main()` SDL renames to `SDL_main`
    (`<SDL3/SDL_main.h>`, today included only for the Windows SDL-only build,
    `src/main.cpp:82-84`) (A05).
- **`JNEXT_TARGET_OS` = `android`** already follows from `CMAKE_SYSTEM_NAME`
  (`CMakeLists.txt:186-198`, the `string(TOLOWER ...)` arm), but
  `test/run-unit-tests.sh:272` and `test/00regression/regression.sh:383-386`
  refuse any OS they do not know, so A03 and A04 add it.

### 2.2 The activity

`io.github.jorgegv.jnext.JnextActivity extends org.libsdl.app.SDLActivity`.
The class name is permanent once ES-DE's find rule names it
(`io.github.jorgegv.jnext/.JnextActivity`).

- `getLibraries()`: `SDL3`, `jnext`.
- Before `SDL_main`: `JNEXT_CONFIG_DIR` = the app's files directory, which
  `sdcard::default_state_dir()` (`src/core/sdcard_provisioner.cpp:101-105, 599`)
  and `screenshot.cpp:242` already honour, so the card, the warm-start
  recordings, snapshots, `archive-load` scratch and locks land in private
  storage with no code change. `TMPDIR` = the cache directory.
- `getArguments()` returns JNEXT's argv, built only from words the app itself
  controls: `--load <cache copy>` for the Intent's data URI (A06), the saved
  settings (A15). The Intent's option extra does not enter argv in Java: the
  native side asks for it over JNI and filters it (A06).
- `android:allowBackup="false"` (nothing JNEXT writes should reach Google's
  backup; the card must not), `configChanges` as SDL's sample manifest, so
  rotation and resizing never restart the activity.
- Permissions: `INTERNET` only. No storage permission: games arrive as
  `content://` grants and are copied; `MANAGE_EXTERNAL_STORAGE` is never asked.

### 2.3 What is compiled out or refused, in one place

As `cli::browser_refusal()` (`src/core/cli_options.h:1289`) does for the browser
build, a data table `cli::android_refusal(OptId)` names every option the
Android build refuses and why (NextPi, `--record`, the joystick UART's pty and
FIFO endpoints if the device cannot open them, `--sdcard2*` until a second card
has a UI), and `config_keys::android_refusal()` does the same for keys. A new
Frontend bit `ANDROID` in `config_keys` (`src/platform/config_keys.h:119-133`,
today `QT | SDL | HEADLESS | WEB`) marks where a key takes effect. Both tables
are compiled on every platform and their rows run everywhere
(`cli_options_test`, `config_keys` rows), like the browser ones.

### 2.4 The card

The browser's design, not the desktop's: the card is the 40 MiB minimal card
(boot set + /GAMES + /APPS), built by `minimal_card::Builder`
(`src/core/minimal_card.h`) from the pinned official zip
(`minimal_card::kDistribution`). The desktop flow, which keeps the pristine
1 GB image beside a patched 1 GB card, is not used on a phone.

- The download: the provisioner's own download step (`sdcard::http_download`,
  with its retries, resume and stall detection) over a new backend
  `sdcard_provisioner_net_android.cpp` that calls a Java
  `HttpsURLConnection` downloader through JNI, writing to a file in app
  storage with `Range` resume. The zip's pinned sha256 and size are checked
  before the card is built; the zip is deleted after a successful build.
- Consent: the provisioner's existing `ConfirmFn` seam
  (`sdcard_provisioner.cpp:1353`, `main.cpp:2519-2562`) gets an SDL message
  box confirm, as `sdcard_upgrade_box.cpp:51` already shows one. Never a
  silent download; never on a launch that names a program before the user has
  answered once.
- `--no-sdcard` stays: a NEX that needs nothing from NextZXOS runs with no card
  (and before the user has accepted the download, a program launched by
  ES-DE gets the consent box first).
- The card is the USER's card: guest writes persist into it, it is never
  modified by JNEXT without the user's say-so, and it is flushed when the app
  goes to the background (A08).

### 2.5 Testing model

The browser build is tested like Windows is: the same suites on the target.
Android the same way, on an **x86_64 Android emulator** under KVM:

- `make unit-test-android`: the SDL-only unit suites built as plain NDK
  executables, pushed and run with `adb shell` through `test/adb-run.sh`
  (the model is `test/node-run.sh` and `test/wine-run.sh`);
- `make regression-android`: the screenshot rows of `regression.sh --platform`
  against the same committed references, tolerance 0;
- `make android-apk`: build, guard, install and launch the debug APK in the
  emulator, with the smoke rows of A05-A08 (an Intent launch, a first-run card
  build from a locally served zip, the Back menu, background and foreground);
- `make android-package-test`: the APK guard's own contract test on fake APKs,
  hermetic, in `make unit-test`'s family like `web-package-test`.

What no gate can see, and is checked by hand on real devices (the owner's,
and the testers' asked for on #255): arm64 code generation on a phone (CI's
arm64 coverage is the macOS legs, not Android), real GPUs and display
refresh rates, audio latency and Bluetooth, handheld controls and their
button maps, thermal throttling, ES-DE itself, and real `content://`
providers other than the test launcher's FileProvider. Each sub-issue's
"not gated" line says which of these it relies on.

---

## 3. Sub-issue order and sizes

Sizes: **S** about one agent-day, **M** two, **L** three to five (the browser
epic: 12 sub-issues, about ten days of autonomous runs).

| # | sub-issue | phase | size | depends on |
|---|---|---|---|---|
| A01 | NDK toolchain and the headless cross-build | 0 | M | - |
| A02 | Speed on real devices: `make bench-android` and the tester kit | 0 | M | A01 |
| | **owner go/no-go on Phase 0's numbers (Q5 revisited)** | | | A02 |
| A03 | `make unit-test-android` on an x86_64 emulator | 1 | L | A01, go |
| A04 | `make regression-android`: screenshot rows on the emulator | 1 | M | A03 |
| A05 | The APK: Gradle project, `JnextActivity`, `make android-apk`, APK guard | 1 | L | A01, go |
| A06 | Launch by Intent: the data URI and the allowlisted options | 1 | M | A05 |
| A07 | First run: the NextZXOS card built on the device | 1 | L | A05 |
| A08 | Controls and lifecycle: Back menu, gamepad shortcuts, background | 1 | M | A05 |
| A09 | `make package-android` and the release APK | 1 | M | A05, A07 |
| A10 | Documentation: the Android chapter and the ES-DE entries | 1 | M | A06-A09 |
| A11 | Touch keyboard drawn by the SDL frontend | 2 | L | A08 |
| A12 | Touch joystick | 2 | M | A11 |
| A13 | Screen layout: portrait, safe areas, scaling | 2 | M | A11 |
| A14 | In-game menu | 2 | M | A08 |
| A15 | Settings screen and saved settings | 2 | M | A14 |
| A16 | Start screen: file picker, recent programs, boot NextZXOS | 2 | M | A06, A14 |
| A17 | Resume snapshot when the app is backgrounded | 2 | S | A08 |

A03/A04 and A05-A09 can run in parallel after the go. A10 runs last in
Phase 1; each earlier sub-issue still updates the man page and guides for
what it adds (docs-check). Phase 2's user guide pages are written with each of
A11-A17. The milestone's two guide audit issues (doc/RELEASE-PROTOCOL.md section 2.3)
run after A17.

One branch per sub-issue (`gh<N>-<slug>`) off `epic255-android-port`, merged
back into it after review; the epic reaches `main` after a green CI run on the
pushed epic branch (merge protocol step 1). See question O1 in section 9 for
when.

---

## 4. Phase 0: measure

### A01. NDK toolchain and the headless cross-build

**Goal.** `make android-core` builds the headless `jnext` and the
`make-minimal-card` tool for arm64-v8a and x86_64 from clean, with pinned
inputs, in the CI container and locally.

**Scope.**

- `test/provision-android.sh` (new, modelled on `test/provision-emsdk.sh`):
  components `ndk`, `platform-tools`, `sdl3`, `libpng` in this sub-issue (the
  rest are added by A03 and A05); each a pinned URL + sha256, verified before
  unpacking, installed into `~/.cache/jnext/tools/android-<component>-<ver>`,
  stamped, `--print-path <component>`; SDL3 and libpng built per ABI with the
  NDK toolchain into the same cache. Runs under `LC_ALL=C LANG=C`; every
  `timeout` escalates to SIGKILL (lint-timeouts).
- `CMakeLists.txt`: an `ANDROID` arm next to the `EMSCRIPTEN` ones
  (`CMakeLists.txt:227-290`): the SDL-only configuration enforced (FATAL_ERROR
  otherwise, as for Emscripten), NDK `libz`, libpng and SDL3 from the
  provisioned prefixes, no curl/OpenSSL; Release + LTO as the desktop non-PGO
  Release (`JNEXT_ENABLE_LTO`), no PGO.
- `src/core/CMakeLists.txt:86-95` and the net backends: until A07 lands, the
  Android build uses the portable backend. `sdcard_provisioner_net_web.cpp`'s
  whole-file `#ifdef __EMSCRIPTEN__` becomes `__EMSCRIPTEN__ || __ANDROID__`
  and its messages name the build ("not available in this build"); its existing
  rows (SHA256-02..15, `sha256_test`) stay green.
- NextPi and video recording compiled out under `__ANDROID__` as under
  `__EMSCRIPTEN__` (`video_recorder.cpp:40`, `pi_qemu.cpp:340`), and
  `cli::android_refusal()` (section 2.3), with rows in `cli_options_test`
  (every option it refuses has a reason; no option outside the table is
  refused; the table and the man page agree on which options say "not on
  Android").
- Portability fixes the NDK build turns up (bionic, libc++), each the smallest
  change, with a row where behaviour changes.
- `test/android-core-check.sh` (modelled on `test/wasm-core-check.sh`) on the
  outputs: ELF machine per ABI; every `PT_LOAD` aligned to 16 KiB; `NEEDED`
  only NDK public libraries plus `libSDL3.so` (never libcurl, libssl,
  libcrypto); no host absolute path in the binary's strings. The check is
  static (`readelf`, `strings`); the first run on Android is A02 (by hand) and
  A03 (the emulator).
- Makefile: `android-ndk` (provision), `android-core` (both ABIs, then the
  check). CI: a `test (android-core)` matrix leg running `make android-core`.
- `test/test-affected.conf`: rules for the new files.

**Design notes.**

- The headless `jnext` links `libSDL3.so` (the headless path never opens a
  window, but the binary is the SDL-only build); A02 pushes both.
- SDL3 at the version Fedora 45 ships (3.4.20 today), so the desktop SDL
  frontend and the Android one run the same SDL.
- The Android build never spawns a process: grep proves it in review
  (`posix_spawn`, `system(`, `popen(`, `fork(` outside tests), and the
  developer guide says so.

**Tests.** `make android-core` (CI leg, blocking); `cli_options_test` rows for
`android_refusal` (Linux, SDL, Windows and wasm trees, since the table is
compiled everywhere); the native gates (`unit-test`, `unit-test-sdl`,
`unit-test-win`, `unit-test-wasm`) stay green, since the CMake and backend
guards are shared. **Not gated:** that the arm64 binary runs (A02, by hand).

**Acceptance.**

- `make android-core` from a clean tree in `fedora:45` builds both ABIs; the
  check passes; a mutated input sha256 makes provisioning refuse.
- `cli_options_test` rows green on every tree; `make cli-check` green.
- No change to any desktop or browser binary's behaviour (their suites green,
  untouched).

**Depends on:** nothing. **Size:** M.

### A02. Speed on real devices: make bench-android and the tester kit

**Goal.** Replace section 5.3 of the port plan with measured numbers on the
owner's device and on testers' handhelds, so the owner can confirm or revise
the speed floor (Q5) and give the go for Phase 1.

**Scope.**

- `make bench-android` (local only, like `make bench` and `make bench-web`: a
  speed bound measures the device, so no gate depends on it): pushes the arm64
  `jnext`, `libSDL3.so` and the workloads to `/data/local/tmp/jnext-bench-<run>`
  on the one device `adb devices` lists (or `ANDROID_SERIAL`), runs the eight
  canonical workloads of `test/bench/bench.sh` and the regression NEX set at
  3.5 and 28 MHz (`--headless --benchmark N --cpu-speed`), the set
  `browser-bench.sh` uses, pinned to the big cores (`taskset` from the cpu
  capacities in sysfs), and writes `test/bench/android-baseline-<sha>-<device>.txt`
  with the device model, SoC, governor and battery temperature before and after.
  It then deletes the device directory.
- The card for the NextZXOS workloads: built on the HOST from the cached
  distribution by `tools/make-minimal-card` (as `browser-bench.sh` does), pushed
  as a per-run scratch copy, removed with the directory. Never kept on the device.
- `make android-bench-kit`: `build/android-bench-kit/jnext-<ver>-android-bench.zip`
  for testers: the arm64 binaries, `libSDL3.so`, the cross-built
  `make-minimal-card`, the bench NEX files (only files the public repository
  already carries), a `bench.sh` for the tester's PC, and a README. **No card
  and no distribution zip.** The tester's script downloads the official zip
  from specnext.com itself (pinned sha256 checked), pushes it, builds the card
  ON the device with `make-minimal-card`, runs, prints one result block to
  paste on #255, and deletes everything it pushed. It runs `adb` and `curl`
  under `LANG=C`.
- The kit's own guard (the A05 guard logic in zip mode): no image name, no
  FAT/MBR sector in any entry, the entry list exactly the manifest.
- A thermal note: each pass also runs a 10-minute sustained loop of the
  heaviest workload, to show throttling.

**Design notes.** The workload list is read from `bench.sh` and the NEX set
from the directory, never copied (single source). The kit's script runs from
any directory and never writes outside its scratch directory and the device's
`/data/local/tmp/jnext-bench-<run>`.

**Tests.** A hermetic contract test of the kit (`make android-bench-kit-test`,
part of `make unit-test`'s packaging family): the manifest, the guard refusing a
planted `.img` and a planted FAT sector, the version in the name from
`version.yaml`. **Not gated:** the measurements themselves (they are the
deliverable, committed as text and summarised on #255).

**Acceptance.**

- A measured table (owner's device plus every tester result received) in
  `test/bench/` and in a comment on #255; section 5.3 of the port plan gets an
  UPDATE note pointing to it.
- The testers comment (drafted, posted when the kit exists) is on #255.
- The owner's go/no-go is recorded on #255 before A03 and A05 start.

**Depends on:** A01. **Size:** M.

---

## 5. Phase 1: the ES-DE build

### A03. make unit-test-android on an x86_64 emulator

**Goal.** The SDL-only unit suites run on Android (bionic, NDK libc++,
NDK clang) in an x86_64 emulator, locally and as a blocking CI leg.

**Scope.**

- `test/provision-android.sh`: components `emulator`, `sysimg` (one x86_64
  system image of API 36 that allows `adb root`), `cmdline-tools` (for
  `avdmanager`); an AVD created per run in the run's scratch directory with a
  data partition large enough for the test card (4 GiB or more), booted
  `-no-window -no-audio -no-snapshot-save -no-boot-anim` under KVM, killed and
  deleted at the end (a trap in a standalone script, not in a row).
- `test/adb-run.sh` (new; model `test/node-run.sh`): runs one suite on the
  emulator: the suite binary and `libSDL3.so` pushed, `LC_ALL=C LANG=C`, a
  private `TMPDIR`, `HOME` and `JNEXT_CONFIG_DIR` under the run's device
  directory, stdin passed on, the exit status returned, every `adb` call under
  a SIGKILL-escalating `timeout`.
- **Paths.** Node and wine read host paths directly; the emulator cannot. The
  test tree bakes absolute host paths into the suites (`test/CMakeLists.txt`:
  339 uses of `CMAKE_SOURCE_DIR` / `CMAKE_BINARY_DIR`, fixture directories as
  compile definitions). So the Android test tree prefixes every RUN-TIME path
  definition with `JNEXT_DEVICE_ROOT` (empty in every other tree;
  `/data/local/tmp/jnext-root` here), through two variables
  (`JNEXT_RT_SOURCE_DIR`, `JNEXT_RT_BINARY_DIR`) the definitions use instead
  of the raw ones. The runner pushes the source subset the suites read
  (`test/`, `demo/`, `roms/`, the test SD master clone) and the build tree's
  `test/` to the same path under that root, once per run. A configure-time
  check fails an Android test tree whose definitions still name a host path.
- `test/run-unit-tests.sh`: `android` added to the known target OSes, owning
  **only `# os: all`** (as emscripten does). Reason: Android is POSIX, but the
  `native` class is the three desktops in practice (NextPi, video recording,
  a native download backend usable from an executable: `nextpi_test`,
  `video_recorder_cmd_native_test`, `sdcard_provisioner_test` against its
  loopback server), and the class chain `linux < posix < native < all` cannot
  express "posix but not native". The suites Android does not own are printed
  absent by name, never skipped. Moving a `native` or `posix` suite that
  Android could run into its own class is later work, not this sub-issue.
- `test/unit-tests.conf` comments: what `native` means now (the three
  desktops); `harness-selftest` rows for the new OS (an `all` suite present, a
  `native` one absent and named, an unknown OS refused).
- The SD master: the suites that read it get the per-run clone pushed into
  the device directory, removed with it.
- `test/test-affected.pl` / `.conf`: `__ANDROID__` code and the Android files
  make the planner print `unit-test-android` (as it prints `unit-test-wasm`).
- Makefile `unit-test-android-build` and `unit-test-android`; CI: a
  `test (unit-android)` leg.

**Design notes.**

- KVM in CI: GitHub's Linux runners expose `/dev/kvm`; the job runs in
  `fedora:45`, which needs the device passed in (`container: options:
  --device /dev/kvm`, for this leg only) and may need a udev rule on the
  runner. **Unverified: the first task of this sub-issue is a CI spike.** If
  KVM cannot reach the container, that is a question for the owner (O4), not
  a silent move to a bare runner.
- The AVD and anything written into it are per-run scratch: the CI job never
  caches `~/.android` or the AVD directory and never uploads them, because the
  test card was pushed into it. The emulator binary and the system image are
  cached like the emsdk (they are Google's, not the card).
- Remote-run hosts run rootless podman; `/dev/kvm` there is unverified, so
  this target runs locally or in CI until a host is checked.
- Parallelism: `JNEXT_UNIT_TEST_JOBS` suites at a time over one emulator
  (`-cores` = the slot's share); a suite timeout like `unit-test-wasm`'s.

**Tests.** The target is the test. `harness-selftest` rows for the runner and
the OS class; a planted host path in a definition fails the configure check.
**Not gated:** arm64 (the emulator is x86_64; arm64 is A02's by-hand run).

**Acceptance.**

- `make unit-test-android` green locally and in CI: every declared `all`
  suite passes with its pinned count, 0 SKIP, the absent suites named.
- No change to any other tree's suite set or counts.
- After the run, no AVD, card clone or device directory is left on the host
  or uploaded by CI.

**Depends on:** A01, the Phase 0 go. **Size:** L.

### A04. make regression-android: screenshot rows on the emulator

**Goal.** Prove the Android core is pixel-identical to the desktop one:
the screenshot rows of `regression.sh --platform` run on the emulator against
the committed references, tolerance 0, as `regression-wasm` does for the
browser build.

**Scope.** `test/adb-run.sh --jnext` mode (the headless `jnext` from
`build/android-core-x86_64`, its SD clone pushed per run); `regression.sh`
knows `android` (`test/00regression/regression.sh:383-386`) and treats it like
emscripten: functional rows only where `os=` names `android` (opt-in; none at
first), absent rows printed by name; `# expect-android:` in
`functional_tests.conf`; `make regression-android` (`ROWS=` for named rows);
a `test (regression-android)` CI leg.

**Tests.** The target is the test; `harness-selftest` rows for the new OS
value. **Not gated:** nothing beyond A03's.

**Acceptance.** Every screenshot row matches its reference byte for byte on
the emulator; 0 FAIL, 0 SKIP; the CI leg green; the SD clone deleted after.

**Depends on:** A03. **Size:** M.

### A05. The APK: Gradle project, JnextActivity, make android-apk, APK guard

**Goal.** A debug APK that installs on the emulator and a device, starts
JNEXT full screen through `JnextActivity`, and is proven by a content check to
hold no NextZXOS image.

**Scope.**

- `android/` (new): `settings.gradle`, `build.gradle` (AGP pinned, no
  AndroidX), `gradle/verification-metadata.xml`, `app/src/main/AndroidManifest.xml`
  (package `io.github.jorgegv.jnext`, minSdk 26, targetSdk 36,
  `allowBackup="false"`, INTERNET only, `configChanges`, landscape default, the
  launcher entry), `app/src/main/java/io/github/jorgegv/jnext/JnextActivity.java`
  (section 2.2), the app icon from `packaging/` sources.
- `test/provision-android.sh`: components `build-tools`, `platform-36`,
  `gradle`; JDK from the distro.
- CMake: the `jnext_android` shared-library target (section 2.1) with
  `JNEXT_ANDROID_APP=1`, `<SDL3/SDL_main.h>` included for it; built per ABI into
  `build/android-app-<abi>`.
- `versionName` = `version.yaml`'s version, `versionCode` =
  `MAJOR*1000000 + MINOR*1000 + PATCH`, both computed by the build from
  `version.yaml`; `sync-version-test.sh` extended to the Android files.
- `packaging/android/apk-guard.py` (the guard) and
  `test/packaging/android-package-test.sh` (its contract test,
  `make android-package-test`, run by `make unit-test` like
  `web-package-test`). The guard, on every APK the build makes:
  - entry names match an allowlist of patterns (`AndroidManifest.xml`,
    `classes*.dex`, `resources.arsc`, `res/**`, `lib/{arm64-v8a,x86_64}/lib{jnext,SDL3}.so`,
    `assets/licenses/**`, `META-INF/**`); anything else is refused;
  - a name ending in `.img`, `.mmc`, `.zip`, `.jns`, `.rom`, `.fw` or named
    `TBBLUE.FW`, at any depth and in any case, is refused;
  - every entry is decompressed and scanned at every 512-byte boundary for
    a FAT12/16/32 boot sector or an MBR (0x55AA at 510 plus a BPB or a
    partition table that parses); one is a refusal naming the entry and offset;
  - size caps per entry class from the central directory;
  - SCOPE stated as `package-web.sh` states it: it does not try to catch an
    image deliberately encrypted into a library.
- `make android-apk`: build, guard, install on the emulator (A03's AVD
  recipe), launch, wait for the "first frame presented" log line in logcat,
  stop. A `test (android-apk)` CI leg.
- `lint-ascii-text` scans `android/**/*.java`; `test/test-affected.conf` rules.

**Design notes.**

- The signing of debug builds uses a debug keystore generated per machine in
  `~/.cache/jnext/android-debug.keystore` (never committed); A09 adds the
  release key.
- What the launcher icon starts in this sub-issue: JNEXT as the desktop SDL
  build starts with no arguments (NextZXOS if a card exists, else the
  provisioner's message). A06-A08 and A16 replace that.

**Tests.** `android-package-test` rows: a clean fake APK passes; one planted
case per refusal class fails, naming the entry (image name, FAT sector inside
a `.so`, MBR inside an asset, an unlisted entry, an oversize entry); the real
debug APK passes. The smoke launch in `make android-apk`. **Not gated:** a
real device's launcher, display and GPU.

**Acceptance.** `make android-apk` green locally and in CI; the guard's rows
green; the APK installs and starts on the owner's device (by hand, recorded on
the issue); `sync-version-test` green.

**Depends on:** A01, the Phase 0 go. **Size:** L.

### A06. Launch by Intent: the data URI and the allowlisted options

**Goal.** ES-DE (or any launcher) starts a program in JNEXT with
`ACTION_VIEW` and the program as the data URI, in its three forms, with
optional extra options from a string-array extra; a new Intent replaces the
running program.

**Scope.**

- `JnextActivity`: `ACTION_VIEW` with `content://` (FileProvider grant,
  `%ROMPROVIDER%`; SAF document, `%ROMSAF%`) or a plain path / `file://`
  (`%ROM%`); the display name from `OpenableColumns.DISPLAY_NAME`; the file
  copied into `cache/launch/<display name>` (the previous copy removed), the
  name sanitised (no `/`, no `..`, no control characters, bounded length,
  extension kept); `--load <copy>` in `getArguments()`. Formats: what `--load`
  takes, plus `.zip` (program archive); anything else gets a message box with
  the reason and the activity finishes, returning to the caller.
- The option extra: a string array named `args` (ES-DE `%EXTRAARRAY_args%=`).
  Java does not parse it: native code fetches it over JNI and
  `launcher_args::accept()` (new, `src/platform/launcher_args.{h,cpp}`,
  compiled everywhere) filters it against `cli::launcher_allowed(OptId)`, a
  data table in `cli_options.h`: `--machine`, `--cpu-speed`, `--joy1-source`,
  `--joy2-source`, `--touch-keyboard`, `--silent`, `--audio-gain*-db`,
  `--when-slow-prefer`, `--fast-boot`, and `--set` only for keys whose
  `config_keys` row is marked launcher-safe (display and audio). Every word
  is parsed by the same table and value parsers as the command line. A word
  outside the allowlist, a bad value or a wrong arity refuses the launch with a
  message naming the word (never silently dropped).
- `onNewIntent()`: a different program relaunches the native side cleanly
  (SDL's pattern: finish and restart the activity, as Vita3K does).
- `android/testlauncher/` (debug only, never in a release APK; the guard
  refuses its package in release mode): a tiny app with a FileProvider that
  serves a licence-clean test NEX and TAP and starts `JnextActivity` with a
  read grant, the way ES-DE's `%ROMPROVIDER%` does.
- A debug-only test hook so the smoke rows can take a `--delayed-screenshot`:
  `JNEXT_DEBUG_ARGS`, honoured only by a `libjnext.so` built with
  `JNEXT_ANDROID_DEBUG_HOOKS=1` (the debug APK); the guard checks the release
  `.so` does not contain the hook's marker string.

**Tests.**

- `launcher_args_test` (new suite, `# os: all`, so it runs in every tree
  including Android): every allowlisted option accepted with good values; every
  option outside the table refused, naming it (rows generated from the table
  as data, each with a literal ID); `--set` of a non-launcher-safe key
  refused; a path-valued option refused even when spelled `--opt=value`;
  arity; empty array; duplicate words (later wins, as on the command line).
- `cli_options_test`: the allowlist names no option that takes a path or
  writes the card (a property checked over the table's metadata).
- Smoke rows in `make android-apk`: the test launcher starts a NEX, a TAP and a
  zipped NEX-with-data by FileProvider grant; each takes a screenshot compared
  with its desktop reference; a file path launch; an unknown extension and a
  refused option each show the message and finish; a second Intent replaces
  the first program.
- Hostile inputs (each a row): a display name with `/`, `..`, NUL, 300
  characters, no extension, a Windows reserved name; two programs with the
  same name in a row; a zero-byte file; a 100 MB file (copied with progress,
  no OOM); a provider that throws mid-read (the launch is refused, no
  partial file left).
- **Not gated:** ES-DE itself and real SAF providers (by hand on a device;
  A10 records the result).

**Acceptance.** The rows above green; on the owner's device, ES-DE with the
`custom_systems` snippet from A10 starts a NEX, a TAP and a zip, and returns
to ES-DE on Quit (by hand, recorded on the issue).

**Depends on:** A05. **Size:** M.

### A07. First run: the NextZXOS card built on the device

**Goal.** On the first launch that needs NextZXOS, JNEXT asks for consent,
downloads the official zip from specnext.com, checks it, and builds the 40 MiB
minimal card (with /GAMES and /APPS) in app storage; later launches use it and
its warm start.

**Scope.**

- `android/.../Downloader.java` (HttpsURLConnection to a file, `Range`
  resume, progress callback, cancel) and
  `src/core/sdcard_provisioner_net_android.cpp` (the fourth twin of
  `_net_curl`, `_net_win`, `_net_web`: `http_download` over JNI to the
  downloader, `transport_reason` from its error kinds, SHA-256 from
  `sha256_stream.h`); the portable backend from A01 no longer covers
  `__ANDROID__`.
- The provisioner's Android path: consent through an SDL message box
  `ConfirmFn`; progress through the existing progress callback, shown in an
  SDL-drawn bar; the card built by `minimal_card::Builder` from the
  downloaded file (`Input::Zip`, `Expect::dirs` = /GAMES, /APPS), the zip
  deleted after a successful build; the warm start recorded once, with
  progress.
- Errors: no network, a truncated or wrong-hash zip (the provisioner's
  existing reasons), a full disk (checked before the download: zip + card +
  margin), the user declining (the program still runs if it can with
  `--no-sdcard`, else the message says why it cannot).

**Design notes.** In an `adb shell` executable there is no Java VM, so the JNI
backend cannot run in `unit-test-android`. In such a process the backend
reports "download unavailable" (the web twin's behaviour), and the
provisioner's download logic keeps its coverage where it has it today
(`sdcard_provisioner_test`, desktop). The Android transport is covered by the
APK smoke rows below, which run in the app.

**Tests.**

- Smoke rows in `make android-apk`: the official zip (from the host's cache,
  `make sd-distro-fetch`) served by a loopback HTTP server on the host,
  reached through `adb reverse`, the URL given by the debug hook
  (`JNEXT_SDCARD_DISTRO_URL`, the existing seam, through `JNEXT_DEBUG_ARGS`'s
  environment form): consent accepted, the card built, its sha256 equal to
  `kDistribution.card_sha256`, NextZXOS boots to the menu (screenshot against
  the desktop reference); a second launch reuses the card and the warm start;
  a server that drops the connection half way, then resumes; a wrong-hash body
  refused and nothing left; consent declined.
- The zip and the built card live only in the emulator's per-run app storage
  and are destroyed with the AVD; nothing is cached or uploaded (C5).
- `minimal_card_test` (`# os: all`) runs in `unit-test-android` from A03: the
  builder itself is proven on bionic there.
- **Not gated:** specnext.com from a phone network, and the real download time
  (by hand, recorded).

**Acceptance.** The smoke rows green; on the owner's device, the first launch
builds the card from specnext.com and boots NextZXOS (by hand, recorded).

**Depends on:** A05. **Size:** L.

### A08. Controls and lifecycle: Back menu, gamepad shortcuts, background

**Goal.** Playable with a gamepad (handheld controls included) or a physical
keyboard; Back pauses and offers resume, reset and quit; the app survives
going to the background and coming back; quitting returns to the caller.

**Scope.**

- Back (SDL delivers it as `SDLK_AC_BACK`): pause + an overlay with Resume,
  Reset, Quit, drawn with `SDL_RenderDebugText` (SDL's built-in 8x8 font, no new
  font dependency), navigable by D-pad, keys and touch; Back again resumes.
- Gamepad shortcuts for the buttons no joystick mode uses (Select+Start =
  menu, as the overlay's entry on a handheld), as a data table in
  `src/platform/` with a `config_keys` row (`input.menu_combo`) so it can be
  changed with `--set`.
- Lifecycle: `SDL_EVENT_WILL_ENTER_BACKGROUND` pauses emulation and audio and
  flushes the card file (`sd_card.cpp:436`'s flush, plus `fsync` of the image
  and its write journal); `SDL_EVENT_DID_ENTER_FOREGROUND` resumes; the
  decision logic as a pure state machine in `src/platform/app_lifecycle.h`
  (testable on every OS), wired in `SdlApp`. SDL3 documents that these
  events must be handled from an event watch (`SDL_AddEventWatch`) on Android;
  **to verify against SDL 3.4's docs during implementation**.
- Quit: `SDL_EVENT_QUIT` path as today; the activity finishes and Android
  returns to ES-DE.

**Tests.**

- `app_lifecycle_test` (new, `# os: all`): background pauses and flushes once;
  foreground resumes only what background paused (a user pause stays); a quit
  while backgrounded; repeated events.
- The menu and shortcut logic as pure functions with rows; the SDL wiring
  through `SdlInput::poll()` with `SDL_PushEvent` (the `host_key_latch_test`
  pattern) in `unit-test-sdl` and `unit-test-android`.
- Smoke rows: `adb shell input keyevent KEYCODE_BACK` shows the menu
  (screenshot), Quit finishes the activity; `HOME` then relaunch resumes the
  program (frame counter advanced only after foreground).
- **Not gated:** real gamepads and handheld button maps, Bluetooth keyboards
  (by hand on the owner's and testers' devices).

**Acceptance.** Rows green in every tree; smoke rows green; on a device,
gamepad play, the Back menu and background/foreground work (by hand).

**Depends on:** A05. **Size:** M.

### A09. make package-android and the release APK

**Goal.** Every public release carries one signed APK that Obtainium can
follow, built by CI with the same make target a local run uses.

**Scope.**

- `make package-android`: a release (non-debug) build of both ABIs into one
  universal APK `build/android-app/jnext-<ver>-android.apk` (stable name for
  Obtainium; a universal APK keeps one asset per release), the licences of
  everything linked in `assets/licenses/` (as `package-web.sh`'s
  `licenses/`), the guard in release mode (no test launcher, no debug-hook
  marker), `zipalign`, then `apksigner` with the release key when
  `JNEXT_ANDROID_KEYSTORE` (+ passwords) is in the environment; without it the
  target makes an unsigned APK and says so, and nothing publishes it.
- `release.yml`: a job running `make package-android` with the key from
  GitHub Actions secrets and attaching the APK to public releases only (the
  `releases.yaml` allowlist, as the other assets); `artifact-select` rules
  extended.
- The release key: made by the owner, kept offline and as a secret, never in
  the repository; its SHA-256 certificate fingerprint published in the user
  guide (A10) for verification and for developer verification registration.

**Tests.** `android-package-test` rows for release mode (a debug-hook marker
or the test launcher refused; the APK name from `version.yaml`);
`sync-version-test`; the release APK installs and starts in the emulator
(signed in CI branch runs with a throwaway key generated per run, so the
install path is tested without the real key). **Not gated:** the real key and
a real release (checked at the first public release that carries it).

**Acceptance.** `make package-android` green locally and in CI; the release
job attaches the APK at the next public release after the epic lands;
Obtainium picks it up from the release page (by hand).

**Depends on:** A05, A07. **Size:** M.

### A10. Documentation: the Android chapter and the ES-DE entries

**Goal.** A user can install, update, run and configure JNEXT on Android from
the user guide; a developer can build and test it from the developer guide;
ES-DE's developer gets exact entries to add.

**Scope.**

- User guide: a new chapter `09-android` (installing from GitHub Releases and
  Obtainium, the advanced install flow and developer verification, the first
  run and the card, controls, the Back menu, programs with data in a `.zip`,
  ES-DE's `custom_systems` snippet for `zxnext` and `zxspectrum`, limits:
  no debugger, no NextPi, no recording). A screenshot per step of each
  step-by-step procedure (taken on the emulator with
  `adb exec-out screencap`).
- Developer guide: the Android build (toolchain, targets, trees), its tests
  (what each target proves and what is checked by hand), signing, the APK
  guard.
- Man page: what the Android build refuses (`cli::android_refusal`), the
  Intent allowlist, `--touch-keyboard` on Android.
- `doc/REFERENCES.md`: the links the project keeps relying on (ES-DE's Android
  docs, SDL's Android README, the Intent and developer-verification pages).
- A draft comment for #255 to ES-DE's developer: the `es_find_rules.xml` and
  `es_systems.xml` entries (`%EMULATOR_JNEXT% %ACTIVITY_CLEAR_TASK%
  %ACTIVITY_CLEAR_TOP% %ACTION%=android.intent.action.VIEW %DATA%=%ROMPROVIDER%`,
  extensions `.nex .sna .szx .z80 .tap .tzx .zip`, upper and lower case, no
  `.7z`), and the desktop `jnext --load %ROM%` entries; posted by the
  orchestrator when the first APK is on a release.

**Tests.** `make docs-check`, `make cli-check`. **Not gated:** whether the
instructions work on a device (the owner follows them once, by hand).

**Acceptance.** docs-check and cli-check green; the ES-DE comment drafted.

**Depends on:** A06, A07, A08, A09. **Size:** M.

---

## 6. Phase 2: phones

### A11. Touch keyboard drawn by the SDL frontend

**Goal.** An on-screen Next keyboard, drawn by JNEXT in C++ with SDL's
renderer and driven by SDL finger events, for Android and every other SDL
target with a touch screen.

**Scope.**

- `src/platform/touch_keyboard.{h,cpp}`: the layout (the web keyboard's: 58
  Next keys from 504 px width, and its compact layout below a width
  threshold, from `web/jnext-touch-keyboard.js`, re-expressed as a C++ data
  table; the JS stays the browser's), hit testing, multi-touch (a held CAPS
  SHIFT plus a key), sticky shifts, key repeat off (the guest scans).
- Events enter the same path a physical key takes (`SdlInput::poll()`, the
  host-key filter, the input latch, the matrix), so a touch key behaves exactly
  as a pressed key.
- Drawing into the SDL renderer after the emulator frame; never into the
  emulator's framebuffer (screenshots of the machine stay unchanged).
- `--touch-keyboard auto|on|off` (exists, browser only, `cli_options.h:537`)
  takes effect on the SDL frontend too; `auto` = shown when the device has a
  touch screen and no physical keyboard; a `config_keys` row (`input.touch_keyboard`,
  `SDL | ANDROID | WEB`), plus rows for size and opacity, all settable with
  `--set`; the man page says where each takes effect.

**Tests.**

- `touch_keyboard_test` (`# os: all`): layout geometry against the web
  keyboard's table (every key, both layouts); hit tests on key edges;
  multi-touch shift combinations; finger cancel releases keys; a finger
  dragged off a key releases it.
- End to end through `SdlInput::poll()` with pushed `SDL_EVENT_FINGER_*`
  events into the keyboard matrix (`unit-test-sdl`, `unit-test-win`,
  `unit-test-wasm` if SDL's touch events reach it, `unit-test-android`).
- A rendering row: the keyboard drawn by SDL's software renderer on the
  offscreen video driver, read back (`SDL_RenderReadPixels`) and compared with
  a committed reference PNG, tolerance 0.
- Smoke row on the emulator: `adb shell input tap` on a key types it in
  NextBASIC (screenshot).
- **Not gated:** feel on a real phone (size, latency), by hand.

**Acceptance.** Rows green in every tree; on the owner's phone, NextZXOS can
be typed into (by hand).

**Depends on:** A08. **Size:** L.

### A12. Touch joystick

**Goal.** An on-screen joystick (D-pad and fire buttons) mapped to the
joystick mode in use (Kempston, Sinclair, MD), switchable with the keyboard.

**Scope.** `src/platform/touch_joystick.{h,cpp}` on A11's drawing and finger
plumbing; input into the same joystick dispatcher the gamepad uses
(`src/input/joystick_dispatcher.cpp`); left or right handed; `config_keys`
rows (`input.touch_joystick`, side, size) with `--set`; a toggle between
keyboard and joystick in the overlay.

**Tests.** `touch_joystick_test` (`# os: all`): direction sectors, diagonals,
dead zone, multi-touch fire plus direction, release on cancel; end to end into
the Kempston port value through `SdlInput::poll()`; a rendering row as A11's;
a smoke row on the emulator (`adb shell input swipe`). **Not gated:** feel, by
hand.

**Acceptance.** Rows green; a joystick game is playable on the owner's phone
(by hand).

**Depends on:** A11. **Size:** M.

### A13. Screen layout: portrait, safe areas, scaling

**Goal.** The picture and the touch controls fit any phone: landscape with
the controls over or beside the picture, portrait with the picture at the top
and the keyboard below, inside the display's safe area (notches, cut-outs,
Android 15's edge-to-edge), letterboxed at 5:4, with an integer-scale option.

**Scope.** `src/platform/screen_layout.{h,cpp}`: a pure function from (window
size, safe area, orientation, controls shown, integer scale) to rectangles;
`sdl_display.cpp`'s logical presentation (`sdl_display.cpp:86`) driven by it;
`SDL_GetWindowSafeArea`; the manifest allows both orientations, with a
`config_keys` row for a fixed orientation and one for integer scale
(`--set`; `--scale` stays Qt-only).

**Tests.** `screen_layout_test` (`# os: all`): a table of real phone,
handheld, tablet and foldable geometries (sizes and cut-outs), each with the
expected rectangles; properties (nothing outside the safe area, the picture's
aspect exactly 5:4, controls never over the picture in portrait). Emulator
smoke rows in both orientations (`adb shell settings put system
user_rotation`), screenshots compared with references taken on the emulator.
**Not gated:** real cut-outs, by hand.

**Acceptance.** Rows green; on the owner's phone, both orientations usable
(by hand).

**Depends on:** A11. **Size:** M.

### A14. In-game menu

**Goal.** The Back menu of A08 grows into the in-game menu: resume, reset,
NMI (the Next's two buttons: the drive button and the Multiface), quick save
and quick load (the existing quick snapshots), keyboard on/off, joystick
on/off, settings (A15), quit.

**Scope.** `src/platform/game_menu.{h,cpp}`: a model (items, enabled state,
actions bound to the existing emulator calls: reset, `--delayed-nmi`'s NMI
path, `quick_snapshot`) and an SDL view (`SDL_RenderDebugText`, scaled to the
display density); navigable by touch, D-pad and keys.

**Tests.** `game_menu_test` (`# os: all`): every item's action reaches the
same emulator call as its desktop counterpart (reset, NMI, quick save and
load round trip); navigation; disabled items. A rendering row (offscreen) and
an emulator smoke row (open, quick save, quick load, resume). **Not gated:**
readability on a real phone, by hand.

**Acceptance.** Rows green; the menu works on the owner's phone (by hand).

**Depends on:** A08. **Size:** M.

### A15. Settings screen and saved settings

**Goal.** A settings screen in the in-game menu and the start screen, whose
values persist between launches, every one also a `--set` key.

**Scope.**

- The screen is **generated from the `config_keys` table**: every key whose
  Frontend bits include `ANDROID` and which is settable (`not_setting ==
  nullptr`) gets a row of the editor its `Type` names (Bool, Int, Word,
  Float); no hand-kept list of settings (single source).
- Persistence: the SDL-only build has no `jnext.conf` (`AppConfig` is Qt's;
  `src/main.cpp:2321-2331`), so a new platform-neutral
  `settings_file::{load,save}` (`src/platform/`) reads and writes
  `<state>/jnext-android.conf`, one `SECTION.KEY=VALUE` per line, parsed by
  `config_keys::parse_assignment` (the `--set` parser). On Android, `main.cpp`
  applies the file BEFORE the command line, so argv (and the launcher's
  allowlisted options) wins, as the command line wins over `jnext.conf` on the
  desktop. A bad line is reported and skipped, never fatal; the file is
  written atomically (temp + rename).
- Which keys get the `ANDROID` bit: decided per key in this sub-issue
  (machine, CPU speed, speed, silent, the audio gains, when-slow-prefer, fast
  boot, joystick sources, touch keyboard and joystick rows, orientation,
  integer scale, menu combo).

**Tests.** `settings_file_test` (`# os: all`): round trip of every key type;
argv over the file; a malformed line, an unknown key, a duplicate key (later
wins), CRLF, a missing file, an unwritable directory, an interrupted save
leaving the old file intact. A row that every `ANDROID` key appears in the
generated screen and nothing else does. An emulator smoke row (change a
setting, relaunch, the setting holds). `make cli-check`.

**Acceptance.** Rows green; cli-check green; the man page lists the keys that
take effect on Android.

**Depends on:** A14. **Size:** M.

### A16. Start screen: file picker, recent programs, boot NextZXOS

**Goal.** Opened from the launcher (not by an Intent with a program), JNEXT
shows a start screen: open a file, recent programs, boot NextZXOS, card
status, settings, licences.

**Scope.** `src/platform/start_screen.{h,cpp}` (model + SDL view, like A14);
the file picker through SDL's Android file dialog (`SDL_ShowOpenFileDialog`,
Storage Access Framework), the chosen document copied into the cache by the
same Java path as A06 (one copy routine); the recent list in app storage
(the existing recent-files logic if it is not Qt-bound; checked in the
sub-issue), entries that no longer open removed with a note; licences from
`assets/licenses/`.

**Tests.** `start_screen_test` (`# os: all`): model rows (recent list order,
cap, a vanished entry, duplicates); the copy routine's hostile names (A06's
rows reused, not duplicated); an emulator smoke row (start, open a file
through the dialog driven by `adb shell input`, if the system picker can be
driven reliably; otherwise named as by-hand). **Not gated:** real document
providers (by hand).

**Acceptance.** Rows green; on the owner's phone, a program opened from the
picker runs and appears in the recent list (by hand).

**Depends on:** A06, A14. **Size:** M.

### A17. Resume snapshot when the app is backgrounded

**Goal.** Android may kill a backgrounded app without notice: JNEXT writes a
resume snapshot (`.jns`) when it goes to the background and offers it when
opened from the launcher next time; a launch by Intent always starts the
program it names (frontends expect a clean start).

**Scope.** A08's background hook writes `<state>/resume.jns` (the existing
snapshot saver, atomically); the start screen (A16) offers "Resume" when it
exists and matches the card; a launch by Intent ignores and keeps it; a
`config_keys` row to turn it off.

**Tests.** `app_lifecycle_test` rows: background writes once, an Intent launch
never restores, a launcher start offers it, a snapshot of another card is not
offered. An emulator smoke row: background, `am kill`, relaunch, resume
(screenshot equal to the one before).

**Acceptance.** Rows green; on a device, killing the app in the background
and reopening it resumes (by hand).

**Depends on:** A08 (and A16 for the offer). **Size:** S.

---

## 7. Later (not filed yet)

Filed as sub-issues of a later milestone when Phase 2 lands (port plan,
Phase 3):

- Android developer verification registration (owner action, before the
  2027 global rollout) and its user-guide note.
- Google Play: AAB, Play App Signing, the 12-tester closed test, privacy
  policy, Data safety form (only if the owner decides for it after Phase 2).
- F-Droid metadata and a reproducible-build attempt (only once F-Droid has a
  policy on AI-written code and it admits JNEXT).
- The CRT effect on GLES (the browser's `browser_crt.cpp`, crtemu on a
  GLES-class context).
- A 50 Hz display mode where the panel has one (`Surface.setFrameRate`).
- "Use my own card": a card image the user picks (SAF), copied into app
  storage, never modified without the user's say-so.
- Export of saves and screenshots (share sheet or `ACTION_CREATE_DOCUMENT`).
- A SAF folder for NEX data files (games that read siblings without a zip).
- clang PGO trained on a device, the performance-hint API (big cores), if
  Phase 0 or tester reports show the need.
- Moving the `native` / `posix` suites Android could run into an OS class
  that includes it (sockets, the script host, FIFOs), so `unit-test-android`
  covers them.

---

## 8. Where this plan corrects the report

Checked in the tree at `44abf16c7`:

1. **Settings in `jnext.conf`** (report 6.6, 3.1 "an Android settings screen
   only writes keys"): the SDL-only build has no `jnext.conf` at all;
   `AppConfig` is Qt's (`src/main.cpp:2321-2331`, "the SDL-only build has no
   AppConfig at all"). Saved settings need new code: A15's settings file,
   parsed by the `--set` parser.
2. **`# os:` decides which suites exist on Android** (report 7.1): the
   harness refuses an unknown target OS (`test/run-unit-tests.sh:272-274`,
   `regression.sh:383-386`), and Android does not fit the class chain
   (`linux < posix < native < all`): it is POSIX, but lacks what `native`
   suites test (NextPi, video recording, a download backend usable from an
   executable). A03 gives Android `all` only, like emscripten.
3. **Unit suites run "the way unit-test-wasm runs them under node"** (report
   7.1): node and wine read the host's absolute paths; an emulator does not,
   and the test tree bakes those paths in (339 uses of the source and binary
   dirs in `test/CMakeLists.txt`). A03 adds a device-root prefix for run-time
   path definitions and pushes the fixtures.
4. **The Java download backend is "the same pattern" as WinHTTP** (report 2):
   the WinHTTP twin is exercised by `sdcard_provisioner_test` against a
   loopback server under wine; a JNI backend cannot run in an `adb shell`
   executable (no Java VM), so its transport is tested by APK smoke rows
   (A07), not by that suite.
5. **The update check, compiled out "in a Play build"** (report 2): there is
   nothing to compile out; the update check is Qt-only
   (`config_keys.h`, `StartupCheckForUpdates`: `QT`).
6. **NextPi and video recording "compiled out"** is a necessity, not a
   choice: `pi_qemu.cpp:340` calls `posix_spawn`, which bionic declares only
   from API 28, and minSdk is 26 (from the NDK's API availability; to be
   confirmed by A01's first build).
7. **Gradle "through its wrapper"** and the AGP building the native code
   (report 3.1, 7.1): this plan builds the native code with JNEXT's own CMake
   and make targets and provisions a pinned Gradle distribution instead of
   committing `gradle-wrapper.jar` (section 2.1).
8. **The touch keyboard** (report 2, 6.2): the CLI option already exists
   (`--touch-keyboard`, browser only, `cli_options.h:537`); A11 extends it
   rather than adding one.
9. Correct as stated: `sdl_app.cpp` is 1027 lines; `SdlApp::tick()` exists
   (`sdl_app.cpp:553`); `default_state_dir()` honours `JNEXT_CONFIG_DIR`;
   no x86 intrinsics in `src/` (fmt's `__builtin_ia32_addcarryx_u64` is behind
   `FMT_HAS_BUILTIN`); `JNEXT_TARGET_OS` becomes `android` from CMake's system
   name; `minimal_card` and the `ConfirmFn` seam exist as described.

---

## 9. Open points for the owner

| # | question | default if not answered |
|---|---|---|
| O1 | The owner decided that Phase 1 ships a signed APK on GitHub Releases, but CLAUDE.md lands an epic on `main` in one merge when finished (Phases 0-2). Land the epic on `main` after Phase 1 (its CI run green), so a public release can carry the APK, and continue Phase 2 on the same epic branch to a second landing? | **DECIDED (owner, 2026-12-02):** **Yes, two landings**: after A10, and after A17. Otherwise the first APK waits for Phase 2 |
| O2 | The release key: made by the owner (`keytool`, RSA 4096 or EC P-256, validity 30+ years), kept offline and as GitHub secrets (`ANDROID_KEYSTORE_B64`, `ANDROID_KEYSTORE_PASSWORD`, `ANDROID_KEY_ALIAS`, `ANDROID_KEY_PASSWORD`). Needed before the first public release that carries the APK, not before A09 lands | **DECIDED (owner, 2026-12-02):** A09 lands with the unsigned path; the release job refuses to attach an unsigned APK |
| O3 | CLAUDE.md's text says `native` is "every target but emscripten" and lists the local fallback gate; with Android both change (A03, A04). The orchestrator proposes the CLAUDE.md edit to the owner when A03 lands | **DECIDED (owner, 2026-12-02):** the proposal at A03's landing |
| O4 | If KVM cannot be passed into the `fedora:45` container on GitHub's runners (A03's spike), may the emulator legs run on the bare `ubuntu-latest` runner with the same make targets? | **DECIDED (owner, 2026-12-02):** ask then, with the spike's evidence |
| O5 | The tester kit (A02) is a zip of our own binaries and the public repository's NEX files, attached to the #255 comment (no card, no distribution zip) | **DECIDED (owner, 2026-12-02):** attach it to the comment |
