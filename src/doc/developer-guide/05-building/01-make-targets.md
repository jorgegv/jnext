# 5.1 Make targets

The place to start is `make` with no arguments, which prints every target
together with its description:

```console
$ make

Available targets:

  sdl-debug        Configure and build the SDL-only frontend in Debug mode ...
  ...
```

There are 132 documented targets at the time of writing (2026-11-25). The sections below
group them into families rather than listing them one by one, because `make`
is the authority here and the exact number changes.

## The self-documenting convention

The convention is a single rule: a `# ` comment line **immediately above a
target** *is* that target's description. The default target is a small awk
program over `$(MAKEFILE_LIST)` that pairs each such comment with the target
underneath it. Nothing else is maintained — there is no second list of targets
to keep in sync — so a target that exists is a target `make` shows.

There is one sharp edge. The awk keeps only the **last** `# ` line before a
target, so a second comment line silently replaces the description rather than
extending it. That is not a hypothetical: eight targets, `unit-test` and
`regression` among them, advertised a sentence fragment for as long as nobody
happened to re-read the listing. The rule is therefore enforced rather than
remembered. `make lint-makefile-help` fails if any target's description would
be discarded, and it is a prerequisite of both `make unit-test` and
`make regression`; it costs about 8 ms of awk over one file, so it fails long
before anything expensive has started.

That gives you the rule to follow when you add a target: **one `# ` line above
it, and every word of rationale inside the recipe as `@#` comment lines.** The
Makefile is full of those, and they are where the reasoning actually lives.

## Build

`sdl-*` builds the SDL-only frontend and `gui-*` builds the Qt6 GUI, each in a
`-debug` and a `-release` flavour. Every build variant also has a `-run` target,
which builds and then runs, and a `-clean` target; `make clean` removes all of
them along with `build/`.

`gui-release` is the binary JNEXT ships and tests, and it is a **PGO build**: it depends on `gui-release-pgo-gen`, the instrumented twin, runs the
training and then compiles `build/gui-release` with the profile — see
[5.5](05-performance-and-optimisation.md#profile-guided-optimisation).
`gui-release-non-pgo` is the same Release build without PGO, in its own tree;
it is the one to measure code changes with.

The `win-*` family cross-compiles Windows executables with the MinGW toolchain.
`win-release` is the x64 Qt6 build; `win-qt5-release` and `win32-qt5-release`
are the legacy Qt5 legs, 64- and 32-bit, which keep a lower Windows floor than
the Qt6 build can offer; and `win-sdl-release` / `win32-sdl-release` are
SDL-only legs used to validate the cross-build rather than to publish anything.
The three published legs are PGO builds trained under wine; `WIN_PGO=0` builds
any of them without, and `win-release-non-pgo` does that for the x64 one.
Separately, `qt5-guard-build` compiles the GUI against native Linux Qt5, purely
to keep that combination building.

## Test

`make unit-test` builds `build/` and runs every declared subsystem suite, and
`make regression` runs the screenshot and functional suite headless. Between
them they pull in a set of structural gates —
`lint-assertions`, `lint-makefile-help`, `lint-thread-detach`, `lint-ascii-text`, `lint-user-docs-card`, `cli-check`,
`docs-check` (which includes `docs-devguide-cites-check`),
the traceability check and friends (for `make unit-test`, the lints are prerequisites
and the rest run from its recipe, the matrix check last, from the suites' own logs) — which is deliberate: it puts those checks in
your inner loop instead of leaving them for CI to discover. `make regression`
also runs `make fuse-pgo`, the FUSE Z80 opcode suite built against the PGO
tree's CPU core, because `build/` — where `make unit-test` runs it — is neither
the shipped build nor a Release one. Alongside them,
`make harness-selftest` proves that the test harness itself fails loudly when
faults are injected into it, `make build-matrix` builds every combination of the
frontend options, `make unit-test-sdl` runs the declared suites a second time in
the SDL-only configuration (its own `build/sdl-unit-test` tree, so `build/` stays
the Qt one), and `make unit-test-dashboard` runs the unit tests and refreshes the
committed per-subsystem status table.

Two targets run less than the full set, for the rounds of work on a branch.
`make test-affected` plans from the build's own depfiles, linker maps and
`test/test-affected.conf` which suites a change reaches, runs them with a fixed
smoke set and the documentation and CLI checks, names the platform runs
(`unit-test-sdl`, `-win`, `-wasm`) the change needs without running them, and
falls back to the full `make unit-test` when a changed file is in no map and no
rule (it names the file). `make regression-rows ROWS="a-func b-func"` builds the
binaries and runs just those rows, on the non-PGO Release build unless
`ROWS_PGO=1`. [4.1](../04-testing/01-the-test-triplet.md) says where each fits.

A third runs a mutant. `make mutant-test SUITES=a,b [ROWS="row-x row-y"]` builds only the
named suites (`cmake --build build --target ...`; with ROWS also the whole `build/`
tree, the SDL binary and the tools, because rows execute an open set of helper
programs) and runs only them, then the rows against `build/jnext`. Every name is
checked first, with `run-unit-tests.sh --only <list> --check`, which makes the
manifest's registry, gate, OS, duplicate and source checks without needing a
binary: a typo, a suite the configuration gates out and a row no manifest declares
are refused before anything is built. It runs no documentation, CLI or smoke
checks. The last line says the verdict: `mutant-test: SURVIVED` (exit 0),
`mutant-test: KILLED` (it stops at the first kill) or `mutant-test: NO VERDICT`
after the harness's `TEST HARNESS REFUSES TO RUN` banner (a bad name, or a
configure or build failure: a mutant that does not compile proves nothing). The
script's statuses are 0, 1 and 2, but `make` reports any failed recipe as 2, so
read the last line, not the status. A harness that is refused at run time or
dies of a signal or a timeout is also `NO VERDICT`: it says nothing about the
mutant. The rows run against `build/jnext` (RelWithDebInfo), not the Release
build `make regression-rows` uses, so pair a killer row that is paced in real
time with a no-op mutant as an anchor. `make unit-test-configure`
configures or verifies `build/` without building it; `make unit-test-build` runs it
first.

Two more targets run the SDL-only suites on other operating systems.
`make unit-test-sdl` also works on macOS, where the test harness needs Homebrew's
`bash`, `coreutils` and `grep` (`brew install bash coreutils grep`; the target
puts them first on `PATH` for its own recipe only, and the harness refuses with
that install line when they are missing). `make unit-test-win` cross-builds the
same suites for Windows with the Fedora MinGW toolchain into
`build/win-sdl-unit-test` (`dnf install mingw64-gcc mingw64-gcc-c++
mingw64-SDL3 mingw64-zlib mingw64-libpng mingw64-winpthreads wine-core
wine-common`) and runs them under wine through `test/wine-run.sh`, with no
display variable set so no window can open on your desktop, under a UTF-8
locale (a non-ASCII file name cannot exist under `LC_ALL=C`), and, when run as
root (the CI container), with CAP_DAC_OVERRIDE and CAP_DAC_READ_SEARCH dropped for
wine and wineserver: wine emulates the Windows read-only attribute with a
permission bit that root ignores, where real Windows refuses even an
administrator. The test executables
link with an 8 MB stack (their fixtures hold emulators on the stack; Linux gives
a main thread 8 MB, MinGW 2 MB), while `jnext.exe` keeps the default and its
frame gate. Both need the SD image, which `make sdcard-image` provisions through
jnext's own download if it is missing or was made for another distribution or image
recipe (`make unit-test` runs it too; see the SD image section of the regression suite chapter). `make unit-test-win` is two steps,
`unit-test-win-build` (cross-build the tree) and `unit-test-win-run` (run it under
wine, no compiler needed), so the run step could later be taken over by a real
Windows host; it is part of the merge gate for every code change.

`make regression-win` runs the regression suite's screenshots and the
functional rows Windows can run against MinGW-built exes under wine: the Qt exe
as `package-win` zips it (the PGO tree `win-release`, with `qoffscreen.dll`
bundled into that test tree only, never into a zip), the SDL-only exe, and the
native helpers from the SDL unit-test tree. `make regression-macos` is its macOS
twin (CI `macos-regression`).
`ROWS="..."` names rows. Neither is stamped; see
[the regression suite](../04-testing/03-the-regression-suite.md#platform-runs-macos-windows-under-wine-and-webassembly-under-node).

`make regression-package PACKAGE=rpm|deb|win|win-qt5|win32-qt5` builds that
package, unpacks the artifact (never installs it) and runs the screenshots plus the functional rows that run against the `jnext` inside it; `release.yml` runs it after
each package build. See
[testing the packages](03-packaging-and-release.md#testing-the-packages).

The built tree is **not yet a relocatable directory**, so there is no recipe for
running it by hand on a real Windows machine, and none has been tried. What
stands in the way, in order of effort: `JNEXT_BINARY` (the CLI suite) and the
ffmpeg stub's path are compiled in as absolute paths; the suites run with the
source checkout as their working directory and read fixtures from it; the unit
harness itself needs bash 4, GNU `timeout`/`grep -P` and perl, and checks every
reported row ID against the suite's *source files*; the SD image is reached by
absolute path through `JNEXT_TEST_SD_IMAGE`. A bundle (executables, the MinGW
DLLs `packaging/windows/bundle-dlls.sh` copies, the manifest, the harness and
the sources it reads) is feasible, but it is its own piece of work.

`make unit-test-wasm` runs the same SDL-only suites as WebAssembly under node. It
is two steps like the Windows one: `unit-test-wasm-build` configures and builds
`build/wasm-unit-test` (the `wasm-core` configuration with LTO off, every target)
and the run step feeds each suite to `test/node-run.sh`. The runner uses the node
the tree was configured with, never one from `PATH`; fixes the locale and removes
the display variables; gives each run a private `TMPDIR`, because Emscripten's
`getpid()` is the constant 42 and dozens of suites name their scratch files after
it; as root (the CI container) drops CAP_DAC_OVERRIDE and CAP_DAC_READ_SEARCH
with `setpriv`, as the wine runner does; and forwards TERM and INT and returns
node's exit status. What node cannot stand in for (processes, threads, listening
sockets) is declared absent with `# os: native`, and the run names every absent
suite in its NOTICE. It needs the SD image like the other two.

`make unit-test-wasm` also runs `make wasm-function-size-check` first, before any
suite. Under node a WebAssembly function is compiled whole and its compile memory
grows faster than its size (one suite's `main()` of 1.5 MB once needed 14.5 GB), so
`test/wasm-function-size.pl` reads the largest function body of every module in
`build/wasm-unit-test/test` and fails, naming the module and the function, when one is
over 256 KiB: an oversized suite is refused in seconds instead of OOM-killing the
runner. The bound sits above the largest function the core itself contributes
(about 180 KB) and below the size where the measured compile memory turns steep. The
test link keeps function names (`--profiling-funcs`, test tree only; it adds a name
section and leaves the code unchanged), and a module without that section is an error,
never a pass. `make wasm-function-size-selftest`, a prerequisite of `make unit-test`,
checks the checker against synthetic modules and needs no SDK.

`make regression-wasm` runs the regression suite's screenshot rows against
`build/wasm-core/jnext.js` under node (`wasm-core` is a prerequisite, so the WCORE
rows run first; the native helpers and the host `jnext` that derives the SD master
come from the SDL unit-test tree). Every screenshot must equal the committed
native reference pixel for pixel. `ROWS="..."` names rows; a full run takes the
host lock like `make regression`; it is not stamped.

`make emsdk` provides the pinned Emscripten SDK (6.0.13) in the user cache,
`~/.cache/jnext/tools/emsdk-6.0.13`, through `test/provision-emsdk.sh`: it
downloads three archives (the emsdk installer, the SDK release and the node it
bundles), verifies the sha256 of all three before it unpacks any of them,
installs them and builds the SDL3, zlib and libpng ports. It is a no-op once the
provisioner's stamp is there, and a directory without the stamp is replaced, not
trusted. `make wasm-core` depends on it, configures `build/wasm-core` with the
SDK's CMake toolchain file, builds `jnext.js`/`jnext.wasm` and the `sha256_test`
suite, and runs `test/wasm-core-check.sh` under the SDK's node: the module
reports its version, imports no (shared) memory, catches an exception,
refuses the flags and `--set` keys the browser build cannot honour, and runs the
SHA-256 suite on its portable backend. `make clean` removes the tree.

`make wasm-web` builds the browser frontend, `jnext_web`, in the same
`build/wasm-core` tree (one compile of every library, a second link). Its output
carries the version in its name, `jnext-<version>.js` and `.wasm`, read from
`version.yaml` through CMake's project version, so a page never loads a stale
build. `make playwright` provides the pinned Playwright and its Chromium
headless shell in `~/.cache/jnext/tools/playwright-1.65.0`, through
`test/provision-playwright.sh`: it downloads `playwright-core` (the npm package,
which has no dependencies and no test runner) and the headless shell its
`browsers.json` names, verifies the sha256 of both before it unpacks either,
and is a no-op once stamped. The scripts run on the SDK's own node, so there is
no second node. `make wasm-browser-test` builds the browser frontend, provides
Playwright and the SD image, builds the native SDL release build (the oracle), then runs
`test/browser/browser-smoke.sh`: it builds the 40 MiB minimal NextZXOS card from
the cached distribution image into a scratch directory under `~/tmp`, makes the
native oracle screenshots, and runs every spec through the harness. The card is
copyrighted content: it is handed to the page only by the harness's request
handler, is never committed, uploaded or traced (Playwright tracing, HAR and
video stay off), and is deleted when the run ends. The script takes more specs
as `file:count` arguments, each printing PASS/FAIL rows and a `Total:` line whose
count the script pins, so the JavaScript API rows run in the same target. `make package-web` is
also a prerequisite: the run ends by serving the extracted `jnext-<version>-web.zip` alone and
booting the example page from it ([5.3](03-packaging-and-release.md#the-browser-package)).

`make bench-web` is the browser counterpart of `make bench`: the regression NEX set in
the host's Chrome, Chrome at 2x CPU throttle and Firefox, written to
`test/bench/web-baseline-<sha>.txt` ([5.5](05-performance-and-optimisation.md#the-browser-build)).
No gate or CI step runs it.

The browser build as a whole, with its CMake arms and tests, is [5.6](06-the-browser-build.md).

Chapter [4. Testing](../04-testing/index.md) covers what each of these actually
proves.

## Documentation

Each documentation source generates a committed output, and each output has a
staleness check guarding it:

| Target | Renders | Guard |
|---|---|---|
| `docs-man` | `doc/man/jnext.1` + `USAGE.md` from `doc/man/jnext.1.md` | `docs-man-check` |
| `docs-userguide` | `doc/user-guide` from `src/doc/user-guide` | `docs-userguide-check` |
| `docs-devguide` | `doc/developer-guide` from `src/doc/developer-guide` | `docs-devguide-check` |
| `docs-devguide-diagrams` | the guide's committed SVGs from Graphviz `.dot` sources | (same check) |
| (none) | the guide's file and line cites, checked against the code | `docs-devguide-cites-check` |
| `docs-screenshots` | the user guide's Qt screenshots (`img/debugger-*.png`, the main window, Preferences) from the running debugger | none — see below |
| `docs-screenshots-real-next` | the eight pictures of the real-Next set-up page (`img/real-next-*.png`): an emulated Next running the dezogif_ng fixtures, and docshot connected to it | none — see below |

`make docs-check` runs the first three guards and the cite check and aggregates their results, so
one stale document never hides another behind it. It is a prerequisite of both test
targets. For reading rather than checking, `make read-userguide` and
`make read-devguide` serve the rendered sites on localhost.

`docs-screenshots` is the odd one out: it regenerates pictures rather than
text, it needs a Qt build, an offscreen QPA platform and an SD image to boot,
and it has no staleness guard — a byte comparison would fail on any Qt or font
update rather than on a stale image.
[1.3](../01-orientation/03-the-rules-that-shape-the-code.md) explains what it
covers, what it does not, and why the gate was declined.

`docs-screenshots-real-next` is its separate sibling: it needs an unprivileged network namespace (`unshare`), two
emulators and the dezogif_ng fixtures under `test/fixtures/dezogif_ng`, and a failure there must not hold back the
other pictures. It has no staleness guard either; `tools/docshot/real-next-shots.sh` writes no image unless every
check on it passed.

## Packaging and version

`package-src`, `package-rpm`, `package-deb`, `package-flatpak`, `package-macos`,
`package-web` (and `pages-site`, the GitHub Pages demo site built from the web zip) and the five `package-win*` variants each build one distributable.
`package-test` builds them all except macOS, Flatpak (the `flatpak` CI job builds
that) and the browser zip (the `browser` leg builds and boots it) and then asserts their contents,
while `package-contract-test` runs only the hermetic script contract suites.
`version` prints the current version, and `bump-patch` / `bump-minor` /
`bump-major` bump it, commit, and tag. [5.3](03-packaging-and-release.md) covers
what those actually do.
