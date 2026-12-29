# Build directories — ONE scheme: build/<variant>-<config>, everything under build/.
# variant = frontend or target platform (sdl / gui / win / mac / rpm / deb / flatpak),
# config  = debug or release. build/ itself is the canonical dev tree (./build/jnext
# + the test binaries); `make unit-test-clean` removes it and everything below it.
BUILD_DIR_SDL_DEBUG   := build/sdl-debug
BUILD_DIR_SDL_RELEASE := build/sdl-release
BUILD_DIR_GUI_DEBUG   := build/gui-debug
BUILD_DIR_GUI_RELEASE := build/gui-release
# GH #297: build/gui-release is the PGO build. Its instrumented twin trains the
# profile into PGO_PROFILE_DIR; the plain Release build lives in -non-pgo.
BUILD_DIR_GUI_RELEASE_NON_PGO := build/gui-release-non-pgo
BUILD_DIR_GUI_PGO_GEN := build/gui-release-pgo-gen
PGO_PROFILE_DIR       := build/gui-release-pgo-profile
BUILD_DIR_WIN_RELEASE := build/win-release
BUILD_DIR_WIN_SDL_RELEASE := build/win-sdl-release
BUILD_DIR_WASM_UNIT_TEST := build/wasm-unit-test
BUILD_DIR_WIN_QT5_RELEASE := build/win-qt5-release
BUILD_DIR_QT5_CHECK   := build/qt5-check
BUILD_DIR_WIN32_SDL_RELEASE := build/win32-sdl-release
BUILD_DIR_WIN32_QT5_RELEASE := build/win32-qt5-release
BUILD_DIR_MAC_RELEASE := build/mac-release
BUILD_DIR_RPM_RELEASE := build/rpm-release
BUILD_DIR_DEB_RELEASE := build/deb-release
BUILD_DIR_FPK_RELEASE := build/flatpak-release
# The SDL-only TEST tree (GH #273) — the second configuration whose unit suites are
# actually run. Separate from build/, which must stay the Qt tree unit-test-build
# guards, and from build/sdl-release, which is a product build with no test targets.
BUILD_DIR_SDL_UNIT_TEST := build/sdl-unit-test
# The Windows (MinGW cross, SDL-only) TEST tree (GH #214), run under wine.
BUILD_DIR_WIN_UNIT_TEST := build/win-sdl-unit-test
# GH #214: `make unit-test-sdl` also runs on macOS, whose bash (3.2) and BSD
# grep/cp/timeout cannot run test/run-unit-tests.sh. Homebrew's bash, coreutils
# (timeout, cp --reflink) and grep (-P) are put first on PATH for that recipe
# ONLY -- the rest of the Makefile (package-macos above all) keeps the system
# tools. Empty on Linux: the recipe then sees PATH unchanged.
UNIT_TEST_PATH := $(PATH)
# GH #494: the Intel macOS build gets its dependencies from MacPorts (Homebrew
# builds no Intel bottles). MACPORTS_PREFIX (e.g. /opt/local) selects that: its
# bin has bash and the g-prefixed tools, libexec/gnubin the plain GNU names
# (MacPorts grep installs only ggrep in bin). Unset: Homebrew, as before.
ifeq ($(shell uname -s),Darwin)
ifneq ($(MACPORTS_PREFIX),)
UNIT_TEST_PATH := $(MACPORTS_PREFIX)/bin:$(MACPORTS_PREFIX)/libexec/gnubin:$(PATH)
else
BREW_PREFIX := $(shell brew --prefix 2>/dev/null)
ifneq ($(BREW_PREFIX),)
UNIT_TEST_PATH := $(BREW_PREFIX)/bin:$(BREW_PREFIX)/opt/coreutils/libexec/gnubin:$(BREW_PREFIX)/opt/grep/libexec/gnubin:$(PATH)
endif
endif
endif
CMAKE             := cmake
JOBS              := $(shell nproc 2>/dev/null || sysctl -n hw.logicalcpu 2>/dev/null || echo 4)
# What `make unit-test` runs before the suites, in three steps (GH #547): the LINTS one after another and first
# (seconds, fail fast, no build needed); the CHECKS concurrently WITH the build (none reads or writes build/);
# the POST checks concurrently after it (schema-check, snapshot-zip-check and minimal-image-test read the built tree;
# package-contract-test reads none, and is here only because its RRUN-16/21 timing rows (60 s bounds) must not run
# beside the full-CPU build: do not move it into UNIT_TEST_CHECKS). UNIT_TEST_CHECK_JOBS caps both groups.
# docs-check and sdcard-image stay prerequisites of unit-test itself, sdcard-image last: sdcard-ensure-func greps for
# that, and HS-102 needs the cite check in `make -n unit-test`, which a prerequisite that fails under the self-test's
# scratch HOME (sdcard-image) would cut off before the recipe if docs-check were in it.
UNIT_TEST_LINTS      := lint-assertions lint-makefile-help lint-thread-detach lint-ascii-text lint-test-scripts traceability-accounting-check wasm-function-size-selftest traceability-dup-check
UNIT_TEST_CHECKS     := lint-user-docs-card-selftest docs-tree-same-selftest traceability-selftest cmake-guard-selftest test-affected-selftest
UNIT_TEST_POST       := schema-check snapshot-zip-check minimal-image-test package-contract-test test-affected-check upd765-standalone-check
UNIT_TEST_CHECK_JOBS ?= 6
# GH #547: the suites `make test-affected` always runs: the CPU, MMU/memory, ULA and NextREG
# units and integrations, the boot test and both opcode suites. Each must be declared in
# test/unit-tests.conf (test/test-affected.pl refuses a name that is not). SMOKE_ROW is the one
# boot screenshot, run against build/jnext.
SMOKE_SUITES         := fuse_z80_test z80n_test cpu_int_pulse_test cpu_z80n_im2_regressions_test mmu_test mmu_integration_test nextreg_test nextreg_integration_test ula_test ula_integration_test emulator_boot_test
SMOKE_EMPTY          :=
SMOKE_SPACE          := $(SMOKE_EMPTY) $(SMOKE_EMPTY)
SMOKE_COMMA          := ,
SMOKE_SUITES_CSV     := $(subst $(SMOKE_SPACE),$(SMOKE_COMMA),$(SMOKE_SUITES))
SMOKE_ROW            := boot-48k
# Empty in the sub-makes of the POST group and of traceability-check-run: the tree is already built there, and a
# concurrent `cmake --build` of one tree from three sub-makes is exactly what the group must not start.
UNIT_TEST_BUILD_DEP  ?= unit-test-build
CC                := /usr/bin/gcc
CXX               := /usr/bin/g++
# The configure keys/args the three Release GUI trees share (gui-release,
# gui-release-non-pgo, gui-release-pgo-gen). Each "-Dkey=value" stays ONE quoted
# shell word, so a compiler path with a space survives (#141, guard self-test
# phase 6).
GUI_RELEASE_KEYS  = "CMAKE_BUILD_TYPE=Release" "CMAKE_C_COMPILER=$(CC)" "CMAKE_CXX_COMPILER=$(CXX)" \
                    "CMAKE_CXX_FLAGS=-O2 -DNDEBUG" "ENABLE_QT_UI=ON" "ENABLE_TESTS=OFF"
GUI_RELEASE_DEFS  = "-DCMAKE_BUILD_TYPE=Release" "-DCMAKE_C_COMPILER=$(CC)" "-DCMAKE_CXX_COMPILER=$(CXX)" \
                    "-DCMAKE_CXX_FLAGS=-O2 -DNDEBUG" "-DENABLE_QT_UI=ON" "-DENABLE_TESTS=OFF"
PGO_PROFILE_ABS   = $(CURDIR)/$(PGO_PROFILE_DIR)
# `make bench` measures the non-PGO build: its speed does not move with a
# retrained profile, so it is the one to compare two code changes with.
BENCH_BUILD      ?= gui-release-non-pgo
# `make regression-rows` runs the NON-PGO Release build (no training run on a
# branch); ROWS_PGO=1 selects the shipped PGO build, `make regression`'s binary.
ROWS_BUILD        = $(if $(filter 1,$(ROWS_PGO)),gui-release,gui-release-non-pgo)
# The FUSE suite's case count (test/fuse/tests.in), pinned for fuse-pgo and for
# the Windows PGO builds' FUSE-under-wine gate (tools/pgo-build.sh).
FUSE_CASES        = 1356
# GH #297 — the release trees other than gui-release (packages, Windows) are
# PGO builds through tools/pgo-build.sh: instrument, train, rebuild.
# $(call PGO_BUILD,<build dir>,<configure command, without -B>)
PGO_BUILD         = JOBS=$(JOBS) FUSE_CASES=$(FUSE_CASES) bash tools/pgo-build.sh $(1) -- $(2)
# The Windows executables are PGO builds trained under wine. WIN_PGO=0 builds
# any of them the plain way instead (win-release-non-pgo does that for x64).
WIN_PGO          ?= 1
WIN_BUILD         = $(if $(filter 1,$(WIN_PGO)),$(call PGO_BUILD,$(1),$(2)),$(2) -B $(1) && $(CMAKE) --build $(1) -j$(JOBS))

# Guard for unit-test-build's build/ dir: does $(1)/CMakeCache.txt hold cache
# key $(2) with value $(3), regardless of the cache's TYPE tag? A bare
# `-f CMakeCache.txt` existence test is NOT enough on its own — it would
# silently keep build/ configured with the wrong options forever (#141).
# Matching VALUE only, not "$(2):TYPE=$(3)", is deliberate: CMake can rewrite
# a cache entry's TYPE tag (observed for CMAKE_C_COMPILER/CMAKE_CXX_COMPILER,
# ":STRING=" -> ":UNINITIALIZED=", same value) independently of gui-release/
# sdl-release's own compiler-mismatch handling in test/cmake-configure-guard.sh
# — a TYPE-anchored assertion would silently stop matching forever. `^$(2):`
# anchors on the key name up to its colon so a longer key sharing the same
# prefix (ENABLE_TESTS vs ENABLE_TESTS_EXTRA) can't false-match.
#
# unit-test-build never reconfigures build/ in place on a mismatch (it
# refuses and tells the user to `make clean`), so it does not need
# cmake-configure-guard.sh's wipe-on-compiler-change handling — only
# gui-release/sdl-release do, since only they self-heal via reconfigure.
CMAKE_CACHE_HAS = ( line=$$(grep "^$(2):" "$(1)/CMakeCache.txt" 2>/dev/null | head -1); test "x$${line\#*=}" = "x$(3)" )

# Pin windres to the SAME absolute path fedora's mingw toolchain file uses.
# Without the pin, CMake's own RC detection resolves windres through PATH —
# /usr/sbin/... under a sbin-first PATH (GitHub job containers) — while later
# re-reads of the toolchain file plant /usr/bin/... in the top-level scope
# (its `IF(NOT $ENV{RC})` guard mis-fires once CMake exports RC after RC
# detection). enable_language(RC) then sees cache != scope and CMake WIPES the
# whole cache mid-configure — toolchain file included — and re-configures
# natively, dying at find_package(ZLIB) (GH #108 CI failure, run 30200486697).
MINGW64_RC        := -DCMAKE_RC_COMPILER=/usr/bin/x86_64-w64-mingw32-windres
MINGW32_RC        := -DCMAKE_RC_COMPILER=/usr/bin/i686-w64-mingw32-windres
# GH #298: every Windows tree is a Release build, which is what turns LTO on
# (CMAKE_INTERPROCEDURAL_OPTIMIZATION_RELEASE), as in the Linux packages.
# Without it the CMakeLists default applies, RelWithDebInfo: -O2 -g, no LTO.
WIN_BUILD_TYPE    := -DCMAKE_BUILD_TYPE=Release

# Documentation single source (see `make docs-man`). doc/man/jnext.1.md generates
# ALL THREE outputs below, and all three are committed: building jnext from
# source never needs pandoc, only editing the docs does. The third one (GH #213)
# is the user guide's own CLI-options page: the guide carries the full explained
# option list without it becoming a hand-kept copy that drifts from the man page.
GUIDE_PORT        ?= 8000
# mkdocs stamps sitemap.xml.gz with the BUILD DATE, so an unchanged guide
# rendered tomorrow differs from today's — which would have failed docs-check,
# and therefore every unit-test and regression run, from the day after any
# render. Pinning SOURCE_DATE_EPOCH (reproducible-builds convention) removes
# the clock from the output entirely. The value is arbitrary and fixed; the
# sitemap carries no content (no site_url is set, so it is an empty urlset).
GUIDE_BUILD_ENV   := SOURCE_DATE_EPOCH=1700000000
# Renderer fingerprint: VERSIONS ONLY. `mkdocs --version` also prints the
# install path, which differs per machine and would make every other host
# look like a version mismatch. The checks compare sitemap.xml.gz DECOMPRESSED
# (test/docs-tree-same.sh): its gzip bytes also depend on the zlib Python is
# linked against (zlib-ng on Fedora 45), which this fingerprint does not see.
GUIDE_FINGERPRINT := python3 -c "import importlib.metadata as m; print('mkdocs', m.version('mkdocs')); print('mkdocs-material', m.version('mkdocs-material'))"
GUIDE_RENDERER    := src/doc/user-guide-renderer.txt
GUIDE_SRC         := src/doc/user-guide
GUIDE_OUT         := doc/user-guide
# The DEVELOPER guide (GH #44) is a second mkdocs site with its own config,
# built and staleness-checked exactly like the user guide above. It differs in
# one way: its figures are GENERATED too. The diagram sources are Graphviz
# `.dot` files and `make docs-devguide` renders them to committed SVG before
# mkdocs runs, so the fingerprint has to cover `dot` as well — graphviz emits
# byte-different SVG across versions for identical input, which would read as
# staleness on a host with a different graphviz, exactly as pandoc did in CI.
#
# Graphviz was chosen over Mermaid deliberately: mkdocs-material's Mermaid
# integration loads mermaid.min.js from unpkg.com at page load, and this guide
# is committed precisely so it can be read offline from a clone. Self-hosting
# it means vendoring a 3.5 MB minified blob (twice — source and rendered
# output); rendering Mermaid ahead of time means mermaid-cli, i.e. a Node and
# headless-Chromium dependency. `dot` is already a small, packaged, offline
# tool of the same class as pandoc and mkdocs, and its output is plain SVG.
# The braces are load-bearing. Without them `$(DEVGUIDE_FINGERPRINT) > file`
# expands to `python3 …; dot -V 2>&1 > file`, where the `;` ends the first
# command (so its output never reaches the file) and `2>&1 >file` sends dot's
# stderr — which is where `dot -V` writes — to the OLD stdout, i.e. the
# terminal. The file came out EMPTY, the committed fingerprint never matched,
# and docs-devguide-check reported a permanent version-gap SKIP (now a FAIL): green, and
# proving nothing. Exactly the failure mode CLAUDE.md warns about.
DEVGUIDE_FINGERPRINT := { python3 -c "import importlib.metadata as m; print('mkdocs', m.version('mkdocs')); print('mkdocs-material', m.version('mkdocs-material'))"; dot -V 2>&1; }
DEVGUIDE_RENDERER := src/doc/developer-guide-renderer.txt
DEVGUIDE_CONFIG   := mkdocs-devguide.yml
DEVGUIDE_SRC      := src/doc/developer-guide
DEVGUIDE_OUT      := doc/developer-guide
DEVGUIDE_DOT      := $(wildcard src/doc/developer-guide/diagrams/*.dot)
# Same fingerprint idea as the guide: pandoc emits byte-different roff/gfm
# across versions, so a diff against outputs generated by a different pandoc
# reports a VERSION GAP as staleness. That is precisely what broke CI when it
# ran Ubuntu's pandoc 3.1.3 against outputs made with 3.7.0.2 — with no hint
# in the message that the version, not an edit, was the cause.
MAN_FINGERPRINT   := pandoc --version | head -1
MAN_RENDERER      := doc/man/pandoc-version.txt
MAN_SRC           := doc/man/jnext.1.md
MAN_OUT           := doc/man/jnext.1
USAGE_OUT         := USAGE.md
# Third rendering of MAN_SRC: the user guide's "A.1 Command-line options" page
# (GH #213). Generated into the mkdocs SOURCE tree, so the committed render
# under doc/user-guide follows through docs-userguide-check as usual. The
# generator also runs pandoc, which is why it is checked by docs-man-check
# (and inherits its pandoc-version-gap skip) rather than by the guide's check.
GUIDE_CLI_GEN     := tools/gen-userguide-cli.pl
# The default card's file name in a directory (new name, else old: tools/sd-card-name.sh), by absolute path so a make run with -C elsewhere finds it.
SD_CARD_NAME_TOOL := $(dir $(abspath $(firstword $(MAKEFILE_LIST))))tools/sd-card-name.sh
GUIDE_CLI_OUT     :=src/doc/user-guide/appendix-a-reference/01-command-line-options.md

# Every recipe runs in the C locale. Two reasons, both about not lying:
#  - builds: compiler/linker diagnostics stay in English (greppable, quotable).
#  - tests:  a test's verdict must depend on the code, not on the user's LANG.
#    Qt's QApplication calls setlocale(LC_ALL, "") on construction, which localises
#    strerror() — screenshot-io-qt-func greps for "No such file or directory" and
#    duly FAILed on a Spanish desktop while its headless twin (no QApplication)
#    passed. LC_ALL overrides LANG, so this holds regardless of the caller's env.
export LC_ALL := C

# ANSI color palette (matches user prompt theme: 256-color mode)
RESET     := \033[0m
BOLD      := \033[1m
CYAN      := \033[36m
FG_BLACK  := \033[38;5;0m
FG_WHITE  := \033[38;5;15m
BG_PASS   := \033[48;5;42m
BG_SKIP   := \033[48;5;220m
BG_FAIL   := \033[48;5;161m
BADGE_PASS := $(FG_BLACK)$(BG_PASS)
BADGE_SKIP := $(FG_BLACK)$(BG_SKIP)
BADGE_FAIL := $(FG_WHITE)$(BG_FAIL)

.PHONY: default sdl-debug sdl-release clean sdl-debug-clean sdl-release-clean sdl-debug-run sdl-release-run \
       gui-debug gui-release gui-release-non-pgo gui-release-pgo-gen gui-debug-clean gui-release-clean gui-debug-run gui-release-run gui-clean \
       unit-test-clean unit-test-configure unit-test-build mutant-test unit-test-sdl unit-test-sdl-build unit-test-win unit-test-win-build unit-test-win-run sdcard-image sd-distro-fetch \
       kloc-count kloc-count-detailed regression regression-win regression-package wine-stack-x64 wine-stack-x86 regression-macos regression-rows regression-confirm regression-stamp-check regression-ci-check ci-gate-check ccache-stats fuse-pgo unit-test test-affected test-affected-check test-affected-selftest lint-test-scripts lint-assertions lint-makefile-help lint-thread-detach lint-ascii-text lint-user-docs-card lint-user-docs-card-selftest docs-tree-same-selftest harness-selftest traceability-selftest cmake-guard-selftest traceability-accounting-check regression-doc-check worktree-bootstrap bench bench-hotlatch bench-web \
       docs-man docs-check docs-man-check docs-userguide-check docs-userguide read-userguide cli-check \
       docs-screenshots \
       docs-screenshots-real-next \
       docs-devguide docs-devguide-check docs-devguide-cites-check docs-devguide-diagrams read-devguide \
       docs-schema schema-check snapshot-zip-check upd765-standalone-check traceability-check-run traceability-check-subset \
       bump bump-patch bump-minor bump-major version publish-release \
       package-src package-rpm package-deb sdl3-vendor package-flatpak package-win package-macos win-release win-release-non-pgo package-test \
       win-sdl-release package-win-sdl win32-sdl-release package-win32-sdl \
       win-qt5-release package-win-qt5 win32-qt5-release package-win32-qt5 qt5-guard-build \
       package-contract-test minimal-image-test flatpak-prefetch packaging-selftest verify-macos-dmg verify-flatpak-permissions z88dk-gdb sjasmplus skoolkit ghidra emsdk playwright wasm-core wasm-web package-web pages-site web-package-test pages-site-test wasm-browser-test wasm-core-clean unit-test-wasm unit-test-wasm-build wasm-function-size-check wasm-function-size-selftest regression-wasm
.SILENT:

# Show this help message with descriptions for all targets
default:
	printf "\n$(BOLD)Available targets:$(RESET)\n\n"
	awk 'BEGIN {FS = ":.*?"} /^# / {helpMessage = substr($$0, 3); next} /^[a-zA-Z0-9_-]+:/ {if (helpMessage) {printf "  $(CYAN)$(BOLD)%-34s$(RESET)$(RESET) %s\n", $$1, helpMessage}; helpMessage = ""}' $(MAKEFILE_LIST)
	printf "\n"

# Configure and build the SDL-only frontend in Debug mode (debug symbols, frame pointers)
sdl-debug:
	$(CMAKE) -B $(BUILD_DIR_SDL_DEBUG) \
		-DCMAKE_BUILD_TYPE=Debug \
		-DCMAKE_C_COMPILER=$(CC) \
		-DCMAKE_CXX_COMPILER=$(CXX) \
		-DCMAKE_CXX_FLAGS="-g -fno-omit-frame-pointer" \
		-DENABLE_TESTS=ON
	$(CMAKE) --build $(BUILD_DIR_SDL_DEBUG) -j$(JOBS)

# Run the emulator (SDL-only debug build)
sdl-debug-run: sdl-debug
	$(BUILD_DIR_SDL_DEBUG)/jnext

# Remove the SDL-only debug build directory
sdl-debug-clean:
	rm -rf $(BUILD_DIR_SDL_DEBUG)

# Configure and build the SDL-only frontend in Release mode (optimized)
sdl-release:
	@# Skip the reconfigure (~6s, pure cmake, no compilation) when this dir is
	@# already configured with exactly these flags (#141). ENABLE_QT_UI is
	@# passed explicitly below (it never was before, when the recipe called
	@# `cmake -B` unconditionally) so a mismatch is actually repairable.
	@# Delegates to test/cmake-configure-guard.sh — see gui-release above and
	@# that script's header for why a bare "cmake -B, guarded by a flag
	@# check" is not enough: a CMAKE_C_COMPILER/CMAKE_CXX_COMPILER mismatch
	@# needs the dir wiped first, never an in-place reconfigure.
	@bash test/cmake-configure-guard.sh $(BUILD_DIR_SDL_RELEASE) \
		"CMAKE_BUILD_TYPE=Release" \
		"CMAKE_C_COMPILER=$(CC)" \
		"CMAKE_CXX_COMPILER=$(CXX)" \
		"CMAKE_CXX_FLAGS=-O2 -DNDEBUG" \
		"ENABLE_QT_UI=OFF" \
		"ENABLE_TESTS=OFF" \
		-- \
		"-DCMAKE_BUILD_TYPE=Release" \
		"-DCMAKE_C_COMPILER=$(CC)" \
		"-DCMAKE_CXX_COMPILER=$(CXX)" \
		"-DCMAKE_CXX_FLAGS=-O2 -DNDEBUG" \
		"-DENABLE_QT_UI=OFF" \
		"-DENABLE_TESTS=OFF"
	$(CMAKE) --build $(BUILD_DIR_SDL_RELEASE) -j$(JOBS)

# Run the emulator (SDL-only release build)
sdl-release-run: sdl-release
	$(BUILD_DIR_SDL_RELEASE)/jnext

# Remove the SDL-only release build directory
sdl-release-clean:
	rm -rf $(BUILD_DIR_SDL_RELEASE)

# Configure and build Qt GUI in Debug mode
gui-debug:
	$(CMAKE) -B $(BUILD_DIR_GUI_DEBUG) \
		-DCMAKE_BUILD_TYPE=Debug \
		-DCMAKE_C_COMPILER=$(CC) \
		-DCMAKE_CXX_COMPILER=$(CXX) \
		-DCMAKE_CXX_FLAGS="-Og -g -fno-omit-frame-pointer" \
		-DENABLE_QT_UI=ON \
		-DENABLE_TESTS=ON
	$(CMAKE) --build $(BUILD_DIR_GUI_DEBUG) -j$(JOBS)

# Run the emulator with Qt GUI (debug build)
gui-debug-run: gui-debug
	$(BUILD_DIR_GUI_DEBUG)/jnext

# Remove GUI debug build directory
gui-debug-clean:
	rm -rf $(BUILD_DIR_GUI_DEBUG)

# Configure and build Qt GUI in Release mode WITHOUT PGO (performance A/B work between changes)
gui-release-non-pgo:
	@# Skip the reconfigure (~7.5s, pure cmake, no compilation) when this dir
	@# is already configured with exactly these flags (#141). Delegates to
	@# test/cmake-configure-guard.sh rather than a bare `cmake -B` guarded by
	@# an inline flag check: a CMAKE_C_COMPILER/CMAKE_CXX_COMPILER mismatch
	@# can NOT be trusted to reconfigure correctly in place (see that
	@# script's header) and needs the dir wiped first, which is exactly what
	@# the script's self-test (cmake-configure-guard-selftest.sh, run by
	@# `make unit-test`) proves against real cmake/gcc/g++.
	@#
	@# This was `gui-release` until GH #297 made that the PGO build. It needs
	@# no SD image, and its speed does not depend on a training run, so it is
	@# the binary to compare two code changes with (`make bench`).
	@bash test/cmake-configure-guard.sh $(BUILD_DIR_GUI_RELEASE_NON_PGO) \
		$(GUI_RELEASE_KEYS) \
		"JNEXT_PGO=OFF" \
		-- \
		$(GUI_RELEASE_DEFS) \
		"-DJNEXT_PGO=OFF"
	$(CMAKE) --build $(BUILD_DIR_GUI_RELEASE_NON_PGO) -j$(JOBS)

# Build the instrumented jnext that trains gui-release's PGO profile (GH #297)
gui-release-pgo-gen:
	@bash test/cmake-configure-guard.sh $(BUILD_DIR_GUI_PGO_GEN) \
		$(GUI_RELEASE_KEYS) \
		"JNEXT_PGO=GENERATE" \
		"JNEXT_PGO_DIR=$(PGO_PROFILE_ABS)" \
		-- \
		$(GUI_RELEASE_DEFS) \
		"-DJNEXT_PGO=GENERATE" \
		"-DJNEXT_PGO_DIR=$(PGO_PROFILE_ABS)"
	$(CMAKE) --build $(BUILD_DIR_GUI_PGO_GEN) -j$(JOBS) --target jnext

# Configure and build Qt GUI in Release mode with PGO, like the shipped Linux packages (needs the SD image)
gui-release: gui-release-pgo-gen
	@# GH #297. Three steps, each skipped when it has nothing to do:
	@#  1. gui-release-pgo-gen: the instrumented build (its own tree, so its
	@#     objects stay warm and a no-op stays a no-op).
	@#  2. tools/pgo-train.sh: runs the training set with that binary, writing
	@#     .gcda files into $(PGO_PROFILE_DIR). It is SKIPPED when the
	@#     instrumented binary, the compiler, the script and every training
	@#     input are unchanged since the last training — the instrumented
	@#     binary changes whenever any source compiled into jnext or any flag
	@#     does, so it is the fingerprint of "what would be trained".
	@#     Training needs the NextZXOS SD image (the ROMs come from it); the
	@#     script provisions it the way the regression suite does and fails,
	@#     pointing at gui-release-non-pgo, when it cannot.
	@#  3. the optimised build here, with -fprofile-use. Make knows nothing of
	@#     .gcda files, so a retrain forces a clean rebuild of this tree
	@#     (--clean-first) — never a stale object built from the old profile.
	@#     ccache does not help there: it cannot find gcc's mangled .gcda
	@#     names and treats every -fprofile-use compile as uncacheable (safe,
	@#     never stale, never a hit).
	@# A missing or mismatched profile is a build ERROR (cmake/JnextPgo.cmake).
	@bash tools/pgo-train.sh $(BUILD_DIR_GUI_PGO_GEN)/jnext $(PGO_PROFILE_DIR)
	@bash test/cmake-configure-guard.sh $(BUILD_DIR_GUI_RELEASE) \
		$(GUI_RELEASE_KEYS) \
		"JNEXT_PGO=USE" \
		"JNEXT_PGO_DIR=$(PGO_PROFILE_ABS)" \
		-- \
		$(GUI_RELEASE_DEFS) \
		"-DJNEXT_PGO=USE" \
		"-DJNEXT_PGO_DIR=$(PGO_PROFILE_ABS)"
	@if [ -f $(BUILD_DIR_GUI_RELEASE)/.pgo-applied ] && \
	    ! [ $(PGO_PROFILE_DIR)/.trained -nt $(BUILD_DIR_GUI_RELEASE)/.pgo-applied ]; then \
		$(CMAKE) --build $(BUILD_DIR_GUI_RELEASE) -j$(JOBS); \
	else \
		rm -f $(BUILD_DIR_GUI_RELEASE)/.pgo-applied; \
		echo "pgo: new profile — rebuilding $(BUILD_DIR_GUI_RELEASE) from clean"; \
		$(CMAKE) --build $(BUILD_DIR_GUI_RELEASE) -j$(JOBS) --clean-first; \
	fi
	@touch $(BUILD_DIR_GUI_RELEASE)/.pgo-applied

# Cross-compile ONLY the Windows jnext.exe (Fedora MinGW; no packaging)
win-release:
	@# mingw64-cmake ships in mingw64-filesystem and may be present without the
	@# actual cross toolchain/libraries. Check the cross gcc and mingw Qt6 too,
	@# so a missing package is a clear "install these" message, not a cryptic
	@# "compiler not found" from deep inside CMake's project() call.
	@if ! command -v mingw64-cmake >/dev/null 2>&1 \
	   || ! command -v x86_64-w64-mingw32-gcc >/dev/null 2>&1 \
	   || [ ! -f /usr/x86_64-w64-mingw32/sys-root/mingw/lib/cmake/Qt6/Qt6Config.cmake ] \
	   || [ ! -f /usr/x86_64-w64-mingw32/sys-root/mingw/lib/cmake/Qt6Svg/Qt6SvgConfig.cmake ]; then \
		printf "$(BADGE_FAIL) ERROR $(RESET) Fedora MinGW cross toolchain/libraries incomplete.\n"; \
		printf "  Install them all:\n"; \
		printf "  $(BOLD)sudo dnf install mingw64-gcc mingw64-gcc-c++ mingw64-qt6-qtbase mingw64-qt6-qtsvg \\\\\n"; \
		printf "    mingw64-sdl2-compat mingw64-zlib \\\\\n"; \
		printf "    mingw64-libpng mingw64-winpthreads$(RESET)\n"; \
		printf "  (mingw64-filesystem supplies mingw64-cmake; native qt6-qtbase-devel supplies moc/rcc/uic.)\n"; \
		exit 1; \
	fi
	@# GH #297: a PGO build, trained under wine (tools/pgo-build.sh); WIN_PGO=0
	@# (or `make win-release-non-pgo`) builds it without.
	$(call WIN_BUILD,$(BUILD_DIR_WIN_RELEASE),mingw64-cmake -S . $(MINGW64_RC) $(WIN_BUILD_TYPE) -DENABLE_QT_UI=ON -DENABLE_TESTS=OFF)
	@# Bundle the Qt6/SDL3 runtime DLLs + Qt plugins next to the exe so it runs
	@# in place (jnext.exe alone can't start — missing Qt6Core.dll and, even with
	@# the DLLs, the platforms/qwindows.dll plugin).
	@# WIN_EXTRA_QT_PLUGINS is empty for every shipped package; `make regression-win`
	@# sets platforms/qoffscreen.dll on this tree, which package-win never copies (GH #319, #487).
	BUNDLE_EXTRA_QT_PLUGINS="$(WIN_EXTRA_QT_PLUGINS)" bash packaging/windows/bundle-dlls.sh $(BUILD_DIR_WIN_RELEASE)/jnext.exe $(BUILD_DIR_WIN_RELEASE)
	@printf "$(BOLD)Windows executable (+ bundled DLLs):$(RESET) $(BUILD_DIR_WIN_RELEASE)/jnext.exe\n"

# Cross-compile the Windows jnext.exe WITHOUT PGO into build/win-release-non-pgo (no wine needed)
win-release-non-pgo:
	@$(MAKE) --no-print-directory win-release WIN_PGO=0 BUILD_DIR_WIN_RELEASE=build/win-release-non-pgo

# Cross-compile the SDL-only Windows jnext.exe (no Qt — Windows 8+ compatible; GH #108)
win-sdl-release:
	@# Same toolchain check as win-release, minus the Qt6 requirement — the
	@# SDL-only build (ENABLE_QT_UI=OFF) is exactly the Win7/8-era leg where
	@# fedora's mingw Qt6 (hard Windows 10 floor) is unusable. See
	@# doc/design/WINDOWS-COMPAT-PLAN.md for the audited floors.
	@if ! command -v mingw64-cmake >/dev/null 2>&1 \
	   || ! command -v x86_64-w64-mingw32-gcc >/dev/null 2>&1; then \
		printf "$(BADGE_FAIL) ERROR $(RESET) Fedora MinGW cross toolchain incomplete.\n"; \
		printf "  Install it:\n"; \
		printf "  $(BOLD)sudo dnf install mingw64-gcc mingw64-gcc-c++ mingw64-sdl2-compat \\\\\n"; \
		printf "    mingw64-zlib mingw64-libpng mingw64-winpthreads$(RESET)\n"; \
		printf "  (mingw64-filesystem supplies mingw64-cmake.)\n"; \
		exit 1; \
	fi
	@# ENABLE_DEBUGGER=OFF is load-bearing: it defaults ON and src/debugger
	@# does find_package(Qt6 REQUIRED) at configure time, which would make the
	@# "Qt6 not needed" toolchain guard above a lie on a Qt-less host. The
	@# shipped exe is identical either way (the debugger ifdefs live only in
	@# src/gui, which the SDL build never compiles).
	mingw64-cmake -S . -B $(BUILD_DIR_WIN_SDL_RELEASE) $(MINGW64_RC) $(WIN_BUILD_TYPE) -DENABLE_QT_UI=OFF -DENABLE_DEBUGGER=OFF -DENABLE_TESTS=OFF
	$(CMAKE) --build $(BUILD_DIR_WIN_SDL_RELEASE) -j$(JOBS)
	bash packaging/windows/bundle-dlls.sh $(BUILD_DIR_WIN_SDL_RELEASE)/jnext.exe $(BUILD_DIR_WIN_SDL_RELEASE)
	@printf "$(BOLD)Windows SDL-only executable (+ bundled DLLs):$(RESET) $(BUILD_DIR_WIN_SDL_RELEASE)/jnext.exe\n"

# Cross-compile the Qt5 full-GUI Windows jnext.exe (Win7/8 legacy leg; GH #108 Phase A)
win-qt5-release:
	@# Toolchain guard: mingw Qt5 runtime+devel (Qt5Config.cmake) AND the cross
	@# host tools (moc) from mingw64-qt5-qmake — AUTOMOC needs them.
	@if ! command -v mingw64-cmake >/dev/null 2>&1 \
	   || ! command -v x86_64-w64-mingw32-gcc >/dev/null 2>&1 \
	   || [ ! -f /usr/x86_64-w64-mingw32/sys-root/mingw/lib/cmake/Qt5/Qt5Config.cmake ] \
	   || [ ! -f /usr/x86_64-w64-mingw32/sys-root/mingw/lib/cmake/Qt5Svg/Qt5SvgConfig.cmake ] \
	   || ! command -v x86_64-w64-mingw32-moc-qt5 >/dev/null 2>&1; then \
		printf "$(BADGE_FAIL) ERROR $(RESET) Fedora MinGW Qt5 cross toolchain incomplete.\n"; \
		printf "  Install it:\n"; \
		printf "  $(BOLD)sudo dnf install mingw64-gcc mingw64-gcc-c++ mingw64-qt5-qtbase \\\\\n"; \
		printf "    mingw64-qt5-qtbase-devel mingw64-qt5-qmake mingw64-qt5-qtsvg mingw64-sdl2-compat \\\\\n"; \
		printf "    mingw64-zlib mingw64-libpng mingw64-winpthreads$(RESET)\n"; \
		printf "  (mingw64-filesystem supplies mingw64-cmake.)\n"; \
		exit 1; \
	fi
	$(call WIN_BUILD,$(BUILD_DIR_WIN_QT5_RELEASE),mingw64-cmake -S . $(MINGW64_RC) $(WIN_BUILD_TYPE) -DENABLE_QT_UI=ON -DENABLE_DEBUGGER=ON -DJNEXT_FORCE_QT5=ON -DENABLE_TESTS=OFF)
	bash packaging/windows/bundle-dlls.sh $(BUILD_DIR_WIN_QT5_RELEASE)/jnext.exe $(BUILD_DIR_WIN_QT5_RELEASE)
	@printf "$(BOLD)Windows Qt5 full-GUI executable (+ bundled DLLs):$(RESET) $(BUILD_DIR_WIN_QT5_RELEASE)/jnext.exe\n"

# Build Linux jnext against Qt5 (JNEXT_FORCE_QT5) — dual-maintenance compile guard (GH #108)
qt5-guard-build:
	$(CMAKE) -B $(BUILD_DIR_QT5_CHECK) \
		-DCMAKE_BUILD_TYPE=Release \
		-DCMAKE_C_COMPILER=$(CC) \
		-DCMAKE_CXX_COMPILER=$(CXX) \
		-DCMAKE_CXX_FLAGS="-O2 -DNDEBUG" \
		-DENABLE_QT_UI=ON \
		-DENABLE_DEBUGGER=ON \
		-DJNEXT_FORCE_QT5=ON \
		-DENABLE_TESTS=OFF
	$(CMAKE) --build $(BUILD_DIR_QT5_CHECK) -j$(JOBS)
	$(BUILD_DIR_QT5_CHECK)/jnext --version

# Cross-compile the SDL-only 32-bit (i686) Windows jnext.exe — repo-internal (GH #108 Phase C)
win32-sdl-release:
	@# i686 twin of win-sdl-release: mingw32-cmake + the mingw32-* library set.
	@# SDL-only is the meaningful 32-bit leg today — fedora's mingw32 Qt6 would
	@# carry the same Windows 10 floor as the x64 Qt package, defeating the
	@# point of a 32-bit build (doc/design/WINDOWS-COMPAT-PLAN.md §4/§7).
	@if ! command -v mingw32-cmake >/dev/null 2>&1 \
	   || ! command -v i686-w64-mingw32-gcc >/dev/null 2>&1; then \
		printf "$(BADGE_FAIL) ERROR $(RESET) Fedora MinGW i686 cross toolchain incomplete.\n"; \
		printf "  Install it:\n"; \
		printf "  $(BOLD)sudo dnf install mingw32-gcc mingw32-gcc-c++ mingw32-sdl2-compat \\\\\n"; \
		printf "    mingw32-zlib mingw32-libpng mingw32-winpthreads$(RESET)\n"; \
		printf "  (mingw32-filesystem supplies mingw32-cmake.)\n"; \
		exit 1; \
	fi
	@# ENABLE_DEBUGGER=OFF is load-bearing for the same reason as in
	@# win-sdl-release: it defaults ON and src/debugger does
	@# find_package(Qt6 REQUIRED) at configure time.
	mingw32-cmake -S . -B $(BUILD_DIR_WIN32_SDL_RELEASE) $(MINGW32_RC) $(WIN_BUILD_TYPE) -DENABLE_QT_UI=OFF -DENABLE_DEBUGGER=OFF -DENABLE_TESTS=OFF
	$(CMAKE) --build $(BUILD_DIR_WIN32_SDL_RELEASE) -j$(JOBS)
	@# bundle-dlls.sh reads the exe's PE machine field and resolves DLLs from
	@# the i686 sysroot automatically.
	bash packaging/windows/bundle-dlls.sh $(BUILD_DIR_WIN32_SDL_RELEASE)/jnext.exe $(BUILD_DIR_WIN32_SDL_RELEASE)
	@printf "$(BOLD)Windows 32-bit SDL-only executable (+ bundled DLLs):$(RESET) $(BUILD_DIR_WIN32_SDL_RELEASE)/jnext.exe\n"

# Cross-compile the Qt5 full-GUI 32-bit (i686) Windows jnext.exe (Win7 32-bit leg; GH #108 Phase C)
win32-qt5-release:
	@# i686 twin of win-qt5-release: mingw32-cmake + the mingw32 Qt5 stack.
	@# Guard mirrors win-qt5-release — Qt5 runtime+devel (Qt5Config.cmake in
	@# the i686 sysroot) AND the cross host tools (i686-w64-mingw32-moc-qt5
	@# from mingw32-qt5-qmake — AUTOMOC needs them).
	@if ! command -v mingw32-cmake >/dev/null 2>&1 \
	   || ! command -v i686-w64-mingw32-gcc >/dev/null 2>&1 \
	   || [ ! -f /usr/i686-w64-mingw32/sys-root/mingw/lib/cmake/Qt5/Qt5Config.cmake ] \
	   || [ ! -f /usr/i686-w64-mingw32/sys-root/mingw/lib/cmake/Qt5Svg/Qt5SvgConfig.cmake ] \
	   || ! command -v i686-w64-mingw32-moc-qt5 >/dev/null 2>&1; then \
		printf "$(BADGE_FAIL) ERROR $(RESET) Fedora MinGW i686 Qt5 cross toolchain incomplete.\n"; \
		printf "  Install it:\n"; \
		printf "  $(BOLD)sudo dnf install mingw32-gcc mingw32-gcc-c++ mingw32-qt5-qtbase \\\\\n"; \
		printf "    mingw32-qt5-qtbase-devel mingw32-qt5-qmake mingw32-qt5-qtsvg mingw32-sdl2-compat \\\\\n"; \
		printf "    mingw32-zlib mingw32-libpng mingw32-winpthreads$(RESET)\n"; \
		printf "  (mingw32-filesystem supplies mingw32-cmake.)\n"; \
		exit 1; \
	fi
	$(call WIN_BUILD,$(BUILD_DIR_WIN32_QT5_RELEASE),mingw32-cmake -S . $(MINGW32_RC) $(WIN_BUILD_TYPE) -DENABLE_QT_UI=ON -DENABLE_DEBUGGER=ON -DJNEXT_FORCE_QT5=ON -DENABLE_TESTS=OFF)
	@# bundle-dlls.sh reads the exe's PE machine field (i686 sysroot) and the
	@# qt5core.dll import (Qt5 plugin root) — no flags needed for either.
	bash packaging/windows/bundle-dlls.sh $(BUILD_DIR_WIN32_QT5_RELEASE)/jnext.exe $(BUILD_DIR_WIN32_QT5_RELEASE)
	@printf "$(BOLD)Windows 32-bit Qt5 full-GUI executable (+ bundled DLLs):$(RESET) $(BUILD_DIR_WIN32_QT5_RELEASE)/jnext.exe\n"

# Run the emulator with Qt GUI (release build)
gui-release-run: gui-release
	$(BUILD_DIR_GUI_RELEASE)/jnext

# Remove the GUI release build directories (PGO, its instrumented twin + profile, and non-PGO)
gui-release-clean:
	rm -rf $(BUILD_DIR_GUI_RELEASE) $(BUILD_DIR_GUI_PGO_GEN) $(PGO_PROFILE_DIR) $(BUILD_DIR_GUI_RELEASE_NON_PGO)

# Remove all GUI build directories
gui-clean: gui-debug-clean gui-release-clean

# Remove all build directories (sdl/gui + unit-test; build/ takes the rest with it)
clean: sdl-debug-clean sdl-release-clean gui-clean unit-test-clean wasm-core-clean

# Build the stall capture's x64 stack helper (a test tool, never packaged): build/wine-stack/wine-stack-x64.exe
wine-stack-x64:
	@# GH #487. test/wine-stack.c names the call a stalled Windows process is blocked in without a
	@# debugger; the helper's bitness must match its target's (x64 here, i686 for the 32-bit zip).
	@command -v x86_64-w64-mingw32-gcc >/dev/null 2>&1 || { printf "$(BADGE_FAIL) ERROR $(RESET) MinGW x86_64 cross compiler not found (dnf install mingw64-gcc).\n"; exit 1; }
	@mkdir -p build/wine-stack
	x86_64-w64-mingw32-gcc -O1 -Wall -static test/wine-stack.c -o build/wine-stack/wine-stack-x64.exe -ldbghelp -lpsapi -lntdll

# Build the stall capture's i686 stack helper (a test tool, never packaged): build/wine-stack/wine-stack-x86.exe
wine-stack-x86:
	@# GH #487. The i686 twin of wine-stack-x64: a 32-bit exe's stack is only readable by a 32-bit helper.
	@command -v i686-w64-mingw32-gcc >/dev/null 2>&1 || { printf "$(BADGE_FAIL) ERROR $(RESET) MinGW i686 cross toolchain incomplete (dnf install mingw32-gcc).\n"; exit 1; }
	@mkdir -p build/wine-stack
	i686-w64-mingw32-gcc -O1 -Wall -static test/wine-stack.c -o build/wine-stack/wine-stack-x86.exe -ldbghelp -lpsapi -lntdll

# Run the regression suite's Windows rows and screenshots: MinGW exes under wine (GH #319)
regression-win: unit-test-sdl-build unit-test-win-build win-sdl-release wine-stack-x64 z88dk-gdb sdcard-image
	@# `regression.sh --platform` against the Windows binaries: the Qt exe is the
	@# shipped build, `win-release` (Release + LTO + PGO, the tree `package-win`
	@# zips; GH #487), with Qt's offscreen platform plugin bundled into THIS tree
	@# only: package-win stages a fresh dir with no extras, so the plugin never
	@# reaches a zip (a packaging row pins that). The SDL-only exe is
	@# `win-sdl-release`, and the native helper tools (rewind_test, sdfile_tool, the
	@# probes) come from the SDL unit-test tree. The one
	@# exception is nextpi-link-func's stand-in QEMU, which must be a PE: it comes from
	@# the Windows unit-test tree (unit-test-win-build, GH #316).
	@# Rows that cannot exist on Windows are declared absent with `os=` in
	@# functional_tests.conf and printed by name, never skipped. A full run takes
	@# the host lock like `make regression`; ROWS="a-func b-func" runs named rows.
	@# It is not stamped: the stamp is the Linux run's.
	@$(MAKE) --no-print-directory win-release WIN_EXTRA_QT_PLUGINS=platforms/qoffscreen.dll
	JNEXT_TARGET_BUILD=$(BUILD_DIR_WIN_RELEASE) JNEXT_TARGET_SDL_BUILD=$(BUILD_DIR_WIN_SDL_RELEASE) \
		TEST_BIN_DIR=$(BUILD_DIR_SDL_UNIT_TEST)/test bash test/00regression/regression.sh --platform $(ROWS)

# Regression-test one package's OWN binary, unpacked from the artifact (PACKAGE=rpm|deb|win|win-qt5|win32-qt5)
regression-package:
	@# GH #487. Clears the package's earlier-version artifacts (a build dir keeps them), builds
	@# the package (package-$(PACKAGE), so the artifact is this tree's),
	@# unpacks it into build/regression-package/$(PACKAGE) and runs every screenshot row
	@# plus a declared set of functional rows against that binary
	@# (test/regression-package.sh). release.yml runs it after each package build,
	@# before the upload. Never stamped, never the batch gate's.
	@case "$(PACKAGE)" in rpm|deb) pre="";; win|win-qt5) pre="unit-test-sdl-build win-sdl-release wine-stack-x64 sdcard-image";; \
	 win32-qt5) pre="unit-test-sdl-build win-sdl-release wine-stack-x64 wine-stack-x86 sdcard-image";; \
	 *) printf "$(BADGE_FAIL) FAIL $(RESET) name the package: make regression-package PACKAGE=rpm|deb|win|win-qt5|win32-qt5\n"; exit 2;; esac; \
	 bash test/regression-package.sh --clear $(PACKAGE) || exit $$?; \
	 $(MAKE) --no-print-directory package-$(PACKAGE) $$pre || exit $$?; \
	 bash test/regression-package.sh $(PACKAGE)

# Run the regression suite's rows and screenshots against the macOS binaries (Darwin only; CI macos-regression)
regression-macos: unit-test-sdl-build gui-release-non-pgo sdl-release z88dk-gdb sdcard-image
	@# GH #319. Needs Homebrew's bash, coreutils and grep first on PATH, like
	@# `unit-test-sdl` (UNIT_TEST_PATH). The Qt binary is gui-release-non-pgo (the
	@# shipped macOS build is PGO'd, which would train on every CI run); the SDL-only
	@# one is sdl-release (Release: the speed rows measure real time, which the unit-test
	@# tree's unoptimised jnext cannot meet); the native helpers are the SDL unit-test tree's.
	@[ "$$(uname -s)" = Darwin ] || { printf "$(BADGE_FAIL) FAIL $(RESET) regression-macos runs on macOS only\n"; exit 2; }
	PATH="$(UNIT_TEST_PATH)" JNEXT_TARGET_BUILD=$(BUILD_DIR_GUI_RELEASE_NON_PGO) JNEXT_TARGET_SDL_BUILD=$(BUILD_DIR_SDL_RELEASE) \
		TEST_BIN_DIR=$(BUILD_DIR_SDL_UNIT_TEST)/test bash test/00regression/regression.sh --platform $(ROWS)

# Provide z88dk-gdb for gdb-z88dk-func: the one on PATH, or z88dk v2.4's built into the user cache
z88dk-gdb:
	@# gdb-z88dk-func drives the real z88dk-gdb client, which Fedora does not
	@# package. A SKIP fails the run, so the suite provisions it like the SD
	@# image: no-op when one resolves, else a sha256-pinned source download built
	@# in seconds into ~/.cache/jnext/tools (test/provision-z88dk-gdb.sh).
	bash test/provision-z88dk-gdb.sh

# Provide sjasmplus 1.23.1 for the zxnDDMA rows: the one on PATH, or a sha256-pinned source build in the user cache
sjasmplus:
	@# GH #630: the zxnddma-*-func rows assemble the card's own example sources at run
	@# time (their licence forbids committing them or a binary). A SKIP fails the run, so
	@# the suite provisions the assembler like z88dk-gdb: no-op once cached, else a 1.2 MB
	@# source download built under a memory cap (test/provision-sjasmplus.sh).
	bash test/provision-sjasmplus.sh

# Provide the skoolkit 10.1 tools for skoolkit-foreign-func: a sha256-pinned PyPI sdist in the user cache
skoolkit:
	@# GH #389: the skoolkit control-file export is proved by running skoolkit
	@# itself (sna2skool.py, skool2asm.py), which Fedora does not package. A SKIP
	@# fails the run, so the suite provisions it like z88dk-gdb: no-op once cached,
	@# else a 1.3 MB download into ~/.cache/jnext/tools (test/provision-skoolkit.sh).
	bash test/provision-skoolkit.sh

# Provide Ghidra 12.2 (+ Jython extension) for ghidra-foreign-func: a sha256-pinned zip in the user cache
ghidra:
	@# GH #389: the Ghidra symbol export is proved by running Ghidra's own
	@# ImportSymbolsScript.py headless. Not packaged by Fedora; a 570 MB download
	@# once per machine into ~/.cache/jnext/tools (test/provision-ghidra.sh), and a
	@# JDK 25 (java-25-openjdk-devel) to run it, which the row checks.
	bash test/provision-ghidra.sh

# Provide the pinned Emscripten SDK 6.0.13 in the user cache
emsdk:
	@# The WebAssembly build needs emcc at ONE exact version, which Fedora does not
	@# package. test/provision-emsdk.sh downloads the three archives (emsdk, the
	@# release, node), verifies all three sha256 before unpacking, installs into
	@# ~/.cache/jnext/tools/emsdk-6.0.13 and builds the SDL3/zlib/libpng ports. A
	@# no-op once stamped; needs the network once (about 345 MB).
	bash test/provision-emsdk.sh

# Provide the pinned Playwright and its Chromium headless shell in the user cache
playwright:
	@# The browser smoke test drives a headless Chromium through playwright-core on
	@# emsdk's node. test/provision-playwright.sh downloads both archives, verifies
	@# both sha256 before unpacking and installs into ~/.cache/jnext/tools/playwright-<V>.
	@# A no-op once stamped; needs the network once (about 135 MB).
	bash test/provision-playwright.sh

# Build the SDL-only core for WebAssembly into build/wasm-core and check it under node
wasm-core: emsdk
	@# The same commands locally and in CI (a prerequisite of `regression-wasm`). Only `jnext` and
	@# `sha256_test` are built: the rest of the test tree is not yet ported. The
	@# toolchain file is used directly (no emcmake, no emsdk_env.sh); node is the
	@# SDK's own, as the cross-compiling emulator. A cache configured with Qt, the
	@# debugger or another SDK is reconfigured by the guard.
	@# A configure that failed leaves a cache the guard accepts but no Makefile.
	@E=$$(bash test/provision-emsdk.sh --print-path) && \
	{ [ -f build/wasm-core/Makefile ] || rm -rf build/wasm-core; } && \
	bash test/cmake-configure-guard.sh build/wasm-core \
		"CMAKE_TOOLCHAIN_FILE=$$E/upstream/emscripten/cmake/Modules/Platform/Emscripten.cmake" \
		"CMAKE_BUILD_TYPE=Release" \
		"ENABLE_QT_UI=OFF" \
		"ENABLE_DEBUGGER=OFF" \
		"ENABLE_TESTS=ON" \
		-- \
		"-S" "." \
		"-DCMAKE_TOOLCHAIN_FILE=$$E/upstream/emscripten/cmake/Modules/Platform/Emscripten.cmake" \
		"-DCMAKE_CROSSCOMPILING_EMULATOR=$$(ls -d $$E/node/*/bin/node)" \
		"-DCMAKE_BUILD_TYPE=Release" \
		"-DENABLE_QT_UI=OFF" \
		"-DENABLE_DEBUGGER=OFF" \
		"-DENABLE_TESTS=ON" && \
	$(CMAKE) --build build/wasm-core -j$(JOBS) --target jnext sha256_test && \
	bash test/wasm-core-check.sh build/wasm-core

# Run the SDL-only unit suites built for WebAssembly, under node
unit-test-wasm: unit-test-wasm-build wasm-function-size-check sdcard-image
	@# The same suite set `unit-test-sdl` runs, as Emscripten modules run by the
	@# SDK's own node through test/node-run.sh. What node cannot stand in for (no
	@# processes, threads or listening sockets) is declared absent with `# os:` in
	@# test/unit-tests.conf, never skipped. JNEXT_UNIT_TEST_JOBS: one node process
	@# per CPU, since each holds its own wasm memory. JNEXT_SUITE_TIMEOUT: the
	@# emulation-heavy suites (rewind_test, tap_loader_test) take about 250 s of
	@# wall time under node on a loaded host, against 300 s by default.
	@JNEXT_TEST_RUNNER="bash $(CURDIR)/test/node-run.sh" JNEXT_UNIT_TEST_JOBS=$(JOBS) JNEXT_SUITE_TIMEOUT=1200 \
		bash test/run-unit-tests.sh $(BUILD_DIR_WASM_UNIT_TEST)

# Configure + build the WebAssembly SDL-only test tree (prerequisite for unit-test-wasm)
unit-test-wasm-build: emsdk
	@# Configured as wasm-core is, in a tree of its own with JNEXT_ENABLE_LTO=OFF
	@# (the Windows precedent: the unit suites need no cross-TU inlining, and an LTO
	@# link of the whole core per suite would be about 130 times the cost). All
	@# targets are built, the test executables included.
	@E=$$(bash test/provision-emsdk.sh --print-path) && \
	{ [ -f $(BUILD_DIR_WASM_UNIT_TEST)/Makefile ] || rm -rf $(BUILD_DIR_WASM_UNIT_TEST); } && \
	bash test/cmake-configure-guard.sh $(BUILD_DIR_WASM_UNIT_TEST) \
		"CMAKE_TOOLCHAIN_FILE=$$E/upstream/emscripten/cmake/Modules/Platform/Emscripten.cmake" \
		"CMAKE_BUILD_TYPE=Release" \
		"ENABLE_QT_UI=OFF" \
		"ENABLE_DEBUGGER=OFF" \
		"ENABLE_TESTS=ON" \
		"JNEXT_ENABLE_LTO=OFF" \
		-- \
		"-S" "." \
		"-DCMAKE_TOOLCHAIN_FILE=$$E/upstream/emscripten/cmake/Modules/Platform/Emscripten.cmake" \
		"-DCMAKE_CROSSCOMPILING_EMULATOR=$$(ls -d $$E/node/*/bin/node)" \
		"-DCMAKE_BUILD_TYPE=Release" \
		"-DENABLE_QT_UI=OFF" \
		"-DENABLE_DEBUGGER=OFF" \
		"-DENABLE_TESTS=ON" \
		"-DJNEXT_ENABLE_LTO=OFF" && \
	$(CMAKE) --build $(BUILD_DIR_WASM_UNIT_TEST) -j$(JOBS)

# Fail if a WebAssembly unit-test module holds a function over 256 KiB (V8 compiles one function whole)
wasm-function-size-check: unit-test-wasm-build
	@# Under node a wasm function is compiled whole and its compile memory grows faster
	@# than its size: one long main() of a suite once cost 14.5 GB of RSS. The check
	@# reads the largest function body of every module of the wasm test tree (the
	@# bound and its measurements are in test/wasm-function-size.pl) and runs before
	@# any suite, so an oversized one is refused in seconds instead of OOM-killing the
	@# runner. It needs the names the test link keeps (--profiling-funcs).
	@perl test/wasm-function-size.pl $(BUILD_DIR_WASM_UNIT_TEST)/test

# Self-test wasm-function-size.pl: bound, offender naming, exit codes, and its Makefile wiring
wasm-function-size-selftest:
	@bash test/wasm-function-size-selftest.sh

# Build the browser frontend jnext-<version>.js/.wasm into build/wasm-core
wasm-web: wasm-core
	$(CMAKE) --build build/wasm-core -j$(JOBS) --target jnext_web

# Zip the browser build into build/wasm-core/jnext-<ver>-web.zip (js + wasm, example pages, licences, source link)
package-web: wasm-web
	@# Names come from version.yaml through CMake and the script. NEVER a NextZXOS image
	@# (copyrighted: the page fetches it from SpecNext); package-web.sh verifies its own zip.
	@E=$$(bash test/provision-emsdk.sh --print-path) && \
	bash packaging/web/package-web.sh build/wasm-core "$$E"

# Contract-test packaging/web/package-web.sh (50 rows) on fake trees - hermetic, no emsdk
web-package-test:
	@bash test/packaging/web-package-test.sh

# Build the GitHub Pages demo site into build/pages from the web zip (guarded: no image, no program, no archive)
pages-site: package-web
	@# The site is the zip's files minus the example pages plus index.html. NEVER a NextZXOS image
	@# or a game (copyrighted): packaging/web/pages-site.sh refuses both and verifies its own tree.
	bash packaging/web/pages-site.sh build/wasm-core

# Contract-test packaging/web/pages-site.sh and the Pages workflows (7 rows) on fake trees - hermetic, no emsdk
pages-site-test:
	@bash test/packaging/pages-site-test.sh

# Run the browser smoke rows in headless Chromium (more specs are added in test/browser/browser-smoke.sh)
wasm-browser-test: wasm-web package-web pages-site playwright sdl-release sdcard-image
	@# BRW-01..35, WBI-PW-01..09, WEBAPI-01..34, WEBPKG-BR-01..07, WIDGET-01..38, WEBNMI-01..04 (the NMI button), PAGES-01..02 (the Pages demo site served alone), BDBG-01..30 (the debugger protocols served by a page, over the JS channel and over a WebSocket to the bridge), BCARD-01..47 (the card flow, the poster, the stored form of the card, card.dirs, the wording of the pick path's refusals and card source none), TKB-01..17 (the on-screen keyboard), WBW-01..17, BSN-01..11, BRZ-01..12 (RZX in a page), BCRT-01..13 (the CRT effect on WebGL) and WBENCH-01..12 (the bench arithmetic) on the pinned Playwright + Chromium headless shell. sdl-release is the
	@# native oracle; sdcard-image provides the distribution image the run turns into the
	@# minimal card, in a scratch directory under ~/tmp that is deleted afterwards.
	bash test/browser/browser-smoke.sh build/wasm-core

# Run the regression suite's screenshot rows against the WebAssembly jnext under node
regression-wasm: wasm-core unit-test-sdl-build sdcard-image
	@# `regression.sh --platform` against build/wasm-core: jnext.js, linked for node
	@# (NODERAWFS, so it sees the host SD clone and writes the PNG to a host path), is
	@# run by the SDK's own node through test/node-run.sh --jnext. There is no Qt
	@# build for the web, so the one tree stands for both. The native helper tools
	@# and the jnext that derives the SD master come from the SDL unit-test tree. Every
	@# screenshot row is compared at tolerance 0 against the committed native
	@# reference; functional rows run only where `os=` names emscripten (none yet),
	@# the rest are printed absent by name. A full run takes the host lock like
	@# `make regression`; ROWS="a b" runs named rows. It is not stamped.
	JNEXT_TARGET_BUILD=build/wasm-core JNEXT_TARGET_SDL_BUILD=build/wasm-core \
		TEST_BIN_DIR=$(BUILD_DIR_SDL_UNIT_TEST)/test bash test/00regression/regression.sh --platform $(ROWS)

# Remove the WebAssembly build directory
wasm-core-clean:
	rm -rf build/wasm-core

# Run the full regression test suite (screenshot + functional tests)
regression: lint-makefile-help lint-thread-detach lint-ascii-text regression-doc-check unit-test-build gui-release fuse-pgo sdl-release docs-check cli-check z88dk-gdb sjasmplus skoolkit ghidra
	@# Depends on unit-test-build: regression.sh runs build/test/rewind_test, and a
	@# `make clean` deletes it. It used to vanish from the suite with no row printed.
	@# gui-release is a REAL prerequisite, not a convenience: regression.sh runs
	@# build/gui-release/jnext, so without it the suite silently tests whatever
	@# binary happens to be lying there. A stale one gives false FAILs (the binary
	@# lacks a fix the test expects) and, worse, false PASSes (it lacks the bug the
	@# test would have caught). Building it here makes "the tests ran against this
	@# source" true by construction instead of by discipline — 2026-07-19, after a
	@# 14-hour-old binary produced two bogus FAILs immediately before a version bump.
	@# sdl-release is the SAME contract for a SECOND binary (GH #122): SdlApp runs
	@# only when ENABLE_QT_UI=OFF, so gui-release compiles the SDL frontend but never
	@# executes it, and sdl-keypress-func is the one row that does. `make clean`
	@# deletes it (clean depends on sdl-release-clean), hence building it here.
	@# fuse-pgo (GH #297): gui-release is a PGO build, so the FUSE opcode suite
	@# also runs against ITS CPU core — `make unit-test` runs it only against
	@# build/, which is neither PGO nor Release.
	@# JNEXT_REGRESSION_STAMP=1 (GH #295): a green run on a tree with no
	@# uncommitted non-doc change records a stamp keyed on that content
	@# (test/regression-stamp.sh); `make regression-stamp-check` reads it back.
	@# Only this target stamps — a bare regression.sh run skips the
	@# prerequisites above, so it is not the gate.
	JNEXT_REGRESSION_STAMP=1 bash test/00regression/regression.sh

# Run named regression rows (ROWS="a-func b-func") on the non-PGO Release build; ROWS_PGO=1 for the PGO one
regression-rows: unit-test-build $(ROWS_BUILD) sdl-release z88dk-gdb sjasmplus skoolkit ghidra
	@# GH #295: the targeted run a reviewer, a mutation or a diagnosis uses
	@# instead of a full one. The three prerequisites are the binaries rows
	@# execute (the Qt jnext, build/sdl-release/jnext for sdl-keypress-func,
	@# build/test/* for rewind-func and friends), the same set `regression`
	@# declares, minus the gates that only a full run needs.
	@# The Qt jnext is build/gui-release-non-pgo (owner, 2026-10-18): a branch
	@# runs no PGO build, whose training re-runs after every code change. It is
	@# the same code, so the rows see the same pixels. ROWS_PGO=1 runs
	@# build/gui-release instead, for a row whose answer depends on the PGO
	@# build. JNEXT is pinned explicitly: regression.sh's own search prefers
	@# build/gui-release/jnext whenever that exists, which would silently
	@# test a stale PGO binary lying around in the tree.
	@# The recipe overrides a JNEXT set by the caller; to pin another binary run the bare script.
	@# A targeted run never takes the host lock and never stamps.
	@[ -n "$(ROWS)" ] || { printf "$(BADGE_FAIL) FAIL $(RESET) name the rows: make regression-rows ROWS=\"row-a row-b\" [ROWS_PGO=1]\n"; exit 2; }
	@printf "regression-rows: Qt jnext = build/$(ROWS_BUILD)/jnext\n"
	JNEXT=$(CURDIR)/build/$(ROWS_BUILD)/jnext bash test/00regression/regression.sh $(ROWS)

# Re-run SOLO the rows a full run failed on a loaded host; stamp the run if all pass
regression-confirm: unit-test-build gui-release sdl-release z88dk-gdb sjasmplus skoolkit ghidra
	@# GH #295, the owner's rule: a timing row that fails under load and passes
	@# SOLO counts as a pass. A full `make regression` whose only FAILs were
	@# functional rows failing at a 1-minute load >= nproc records them as
	@# PENDING; this re-runs exactly those rows, one lane, under the host lock
	@# and the quiet-host wait, on the same tree. Only if every one passes is the
	@# full run stamped — and the stamp names them. An idle-host FAIL, a
	@# screenshot or lint FAIL, a SKIP, or a changed tree never gets here.
	@rows=$$(bash test/regression-stamp.sh pending-rows) || exit 1; \
	 printf "re-running SOLO the rows the full run failed on a loaded host: %s\n" "$$rows"; \
	 JNEXT_REGRESSION_STAMP=confirm JNEXT_TEST_JOBS=1 bash test/00regression/regression.sh $$rows

# Show the green regression stamp covering this tree (docs excluded); fail if there is none
regression-stamp-check:
	@bash test/regression-stamp.sh check

# Print the ccache statistics (CI ends every leg with it; a host without ccache says so)
ccache-stats:
	@ccache -s 2>/dev/null || echo "ccache not installed"

# Verdict of a CI gate run: make ci-gate-check RUN=<run-id> SHA=<sha>, the commit to be pushed (CLEAN only if every job succeeded; GH #547)
ci-gate-check:
	@test -n "$(RUN)" -a -n "$(SHA)" || { echo "usage: make ci-gate-check RUN=<run-id> SHA=<sha>  (SHA: the commit to be pushed; the run must be on it)"; exit 2; }
	@bash test/ci-gate.sh verdict --sha $(SHA) $(RUN)

# Find a green CI run on a commit with this tree's content key (read-only gh query; release step)
regression-ci-check:
	@bash test/regression-stamp.sh ci

# Run the FUSE Z80 opcode suite against the PGO build's CPU core (fails unless 1356/1356 pass)
fuse-pgo: gui-release
	@$(CMAKE) --build $(BUILD_DIR_GUI_RELEASE) -j$(JOBS) --target fuse_z80_test
	@out=$$($(BUILD_DIR_GUI_RELEASE)/fuse_z80_test test/fuse) || { printf '%s\n' "$$out"; exit 1; }; \
	 total=$$(printf '%s\n' "$$out" | sed -n 's/^Total: *\([0-9]*\) *Passed: *\([0-9]*\) .*/\1 \2/p'); \
	 if [ "$$total" != "$(FUSE_CASES) $(FUSE_CASES)" ]; then \
		printf '%s\n' "$$out"; \
		printf "$(BADGE_FAIL) FAIL $(RESET) FUSE on the PGO build: got '$$total', expected $(FUSE_CASES) of $(FUSE_CASES)\n"; exit 1; \
	 fi; \
	 printf "$(BADGE_PASS) OK $(RESET) FUSE Z80 on the PGO build: $(FUSE_CASES)/$(FUSE_CASES)\n"

# Fail if doc/testing/CURRENT-REGRESSION-STATE.md and regression_tests.conf disagree
regression-doc-check:
	@# doc/testing/CURRENT-REGRESSION-STATE.md is the visual index of the screenshot suite
	@# — README.md and BUILD.md both point users at it — and test/00regression/
	@# check-doc-consistency.sh has verified it against the conf since Task 29.
	@# Nothing ever invoked that script: no make target, no regression.sh step, no
	@# CI job. So it rotted silently, and by GH #159 it was failing on 18 conf rows
	@# with no entry and a headline count of 46 against a conf of 64.
	@#
	@# That is the same shape as the traceability @SUBSYS drift closed under GH #25
	@# and by traceability-accounting-check above: a guard that exists, is correct,
	@# and that nothing runs. A checker nobody invokes is worse than no checker — it
	@# looks like coverage and is not. So it is wired HERE, as a prerequisite of
	@# `regression`, exactly as docs-check is.
	@#
	@# It sits beside lint-makefile-help at the FRONT of that list on purpose: it
	@# is ~20 ms of grep over two text files with no build dependency at all, so it
	@# fails before the four binary prerequisites start compiling.
	@bash test/00regression/check-doc-consistency.sh

# Fail if a declared unit-test suite is neither traced nor tombstoned in the matrix
traceability-accounting-check:
	@# doc/testing/TRACEABILITY-MATRIX.md records what each test row proves and
	@# against what VHDL authority, and WHICH suites it covers used to be a
	@# hand-written table inside the refresh script. That table drifted: it traced
	@# 28 suites for the whole v0.98 series while test/unit-tests.conf grew 49 ->
	@# 80, so ~31 suites were added and traced nowhere. Each addition arrived as
	@# one more name on a warning line that already listed fifty, inside a report
	@# only a human running the version-bump checklist ever saw.
	@#
	@# So the manifest drives it now, and the check runs HERE, on every unit-test
	@# run, exactly like docs-check and cli-check. It costs 0.01 s: no test binary
	@# is run, no test source is read, the matrix is neither opened nor written —
	@# which is why it needs no build prerequisite and can sit ahead of everything
	@# expensive.
	@#
	@# It is NOT the full refresh. That one still exits 1 on the 821-row
	@# `unrecorded` backlog and needs a built test tree; this is the suite-level
	@# gate only, and its exit code (2) is distinct from both that backlog (1) and
	@# an internal error (3).
	@perl test/refresh-traceability-matrix.pl --check-accounting

# Fail when the committed traceability matrix is stale vs a fresh generation
traceability-check: $(UNIT_TEST_BUILD_DEP) sdcard-image
	@# GH #196 phase 3.1 — the same shape as docs-check, and for the same
	@# reason: doc/testing/TRACEABILITY-MATRIX.md is GENERATED and COMMITTED,
	@# so a stale committed copy is a silent lie no other gate can see. The
	@# generator is idempotent, so regenerating and diffing is an exact test.
	@# It needs a built test tree (a row's status comes from running its
	@# suite), which is why this could not exist while the refresh was a
	@# manual version-bump step.
	@tmp=$$(mktemp -d); \
	 cp doc/testing/TRACEABILITY-MATRIX.md $$tmp/before; \
	 rc=0; \
	 perl test/refresh-traceability-matrix.pl $(TRACE_GEN_ARGS) >$$tmp/report 2>&1 \
	   || { printf "$(BADGE_FAIL) FAIL $(RESET) the traceability generator failed\n"; \
	        cat $$tmp/report; rc=1; }; \
	 if [ $$rc -eq 0 ] && ! cmp -s $$tmp/before doc/testing/TRACEABILITY-MATRIX.md; then \
	   printf "$(BADGE_FAIL) FAIL $(RESET) doc/testing/TRACEABILITY-MATRIX.md is stale\n"; \
	   printf "        it is GENERATED and COMMITTED: commit the regenerated file\n"; \
	   diff -u $$tmp/before doc/testing/TRACEABILITY-MATRIX.md | head -40; \
	   rc=1; \
	 fi; \
	 [ $$rc -eq 0 ] && printf "$(BADGE_PASS) OK $(RESET) traceability matrix is up to date\n"; \
	 rm -rf $$tmp; exit $$rc

# Fail when the committed traceability matrix is stale vs one generated with every suite taken as passing (test-affected)
traceability-check-subset:
	@# GH #564. A branch round runs a subset, which keeps no logs, so the matrix is generated with
	@# --no-fails: every structural cell (rows, descriptions, citations, summary counts) is checked,
	@# a suite's FAIL set is the suite run's verdict. Same recipe as traceability-check.
	@$(MAKE) --no-print-directory traceability-check UNIT_TEST_BUILD_DEP= TRACE_GEN_ARGS=--no-fails

# Fail when the committed traceability matrix is stale vs one generated from the last unit run's own suite logs
traceability-check-run:
	@# GH #547. `make unit-test` calls this after run-unit-tests.sh: the suites ran once, in parallel, and
	@# their logs (build/test-logs/<suite>.log) hold the FAIL sets the generator needs. A missing or
	@# truncated log is a refusal (exit 3), never an empty FAIL set. Same check, same recipe, as
	@# traceability-check, which still runs the suites itself (standalone use, no prior run needed).
	@$(MAKE) --no-print-directory traceability-check UNIT_TEST_BUILD_DEP= TRACE_GEN_ARGS=--fails-from-logs=build/test-logs

# The floppy library (src/upd765) builds, passes its suites and links layer by layer on its own, with nothing of this project
upd765-standalone-check:
	bash test/upd765-standalone.sh

# Fail when an independent ZIP reader rejects a .jns the writer produced
snapshot-zip-check: $(UNIT_TEST_BUILD_DEP)
	@# The second half of the GH #27 stage-S1 exit gate. `snapshot_test` is our
	@# writer checked by our reader, and that pairing cannot find a framing error
	@# both sides agree on — which is exactly how the `.szx` defect survived a
	@# green, discriminative, mutation-tested suite (libspectrum rejects RAM pages
	@# > 63; jnext's own loader did not, so every file it wrote was unreadable in
	@# real FUSE and nothing in the suite could see it).
	@#
	@# So every archive the writer produces is handed to info-zip's `unzip -t` and
	@# to CPython's `zipfile` — two implementations that are not ours. That
	@# removes the container-framing class of error, which is where that bug
	@# actually lived, and it is the reason ZIP was chosen over a first-party
	@# chunked binary. See doc/design/NEXT-SNAPSHOT-FORMAT.md §13.2(2).
	@#
	@# Posture: a missing reader FAILS everywhere (a SKIP fails every harness);
	@# a check that cannot run is not a pass.
	@bash test/snapshot/verify-external-zip.sh

# Regenerate the committed .jns JSON Schema from the field declarations
docs-schema: unit-test-build
	@# The ONE command that produces the committed artefact (§16.3). It walks
	@# SchemaDesc over every registered subsystem and merges the hand-written
	@# constraint overlay, so there is exactly one way the file comes into
	@# existence and `schema-check` below can be an exact byte-diff.
	@mkdir -p doc/formats
	@$(SCHEMA_GEN) --overlay $(SCHEMA_OVERLAY) --out $(SCHEMA_OUT)
	@printf "$(BADGE_PASS) OK $(RESET) regenerated $(SCHEMA_OUT)\n"

# Fail when the committed .jns JSON Schema is stale vs a fresh generation
schema-check: $(UNIT_TEST_BUILD_DEP)
	@# GH #27 S2 — the same shape as docs-check and traceability-check, and
	@# for the same reason: doc/formats/jns-snapshot.schema.json is GENERATED
	@# and COMMITTED, so a stale committed copy is a silent lie no other gate
	@# can see. Every change to a field declaration then appears as a schema
	@# diff in the commit, where a human reviewer sees it — which is §13.2(5),
	@# a PROCESS control and explicitly not a technical one.
	@#
	@# Two parts, and the second is why this is not merely bookkeeping:
	@#   1. regenerate and byte-diff (this is §16.3's specification); and
	@#   2. hand the result to an independent JSON Schema implementation —
	@#      Python `jsonschema`, which we did not write — with a positive and
	@#      a negative matrix, so the committed schema is known to be a valid
	@#      schema that accepts what it must and REJECTS what it must. A
	@#      schema that accepts everything would pass part 1 forever.
	@#
	@# Skip/fail posture is docs-check's, verbatim: skip when the validator is
	@# absent locally, HARD-FAIL in CI.
	@tmp=$$(mktemp -d); \
	 rc=0; \
	 if ! $(SCHEMA_GEN) --overlay $(SCHEMA_OVERLAY) --out $$tmp/schema.json; then \
	   printf "$(BADGE_FAIL) FAIL $(RESET) the .jns schema generator failed\n"; rc=1; \
	 elif ! cmp -s $$tmp/schema.json $(SCHEMA_OUT); then \
	   printf "$(BADGE_FAIL) FAIL $(RESET) $(SCHEMA_OUT) is stale\n"; \
	   printf "        it is GENERATED and COMMITTED: run '$(BOLD)make docs-schema$(RESET)' and commit it\n"; \
	   diff -u $(SCHEMA_OUT) $$tmp/schema.json | head -40; \
	   rc=1; \
	 else \
	   printf "$(BADGE_PASS) OK $(RESET) the .jns schema is up to date\n"; \
	 fi; \
	 rm -rf $$tmp; \
	 [ $$rc -eq 0 ] || exit $$rc; \
	 bash test/snapshot/verify-schema.sh

# Fail when one test ID is asserted by two different suites
traceability-dup-check:
	@# GH #196 phase 3.2. Enumerated from test/unit-tests.conf — EVERY declared
	@# suite, `?`-gated GUI ones included (GH #243) — and NOT from the matrix's
	@# sections: tombstoned suites have no section, so a matrix-derived audit
	@# cannot see them at all. A declared suite it cannot resolve to a source is a
	@# refusal, never a skip. Planned plan-doc rows are checked too, read through
	@# refresh-traceability-matrix.pl --planned-ids (its parser, not a copy). The
	@# baseline, test/traceability-dup-ids.conf, is empty since GH #243.
	@perl test/traceability-dup-ids.pl

# Run all subsystem unit tests in parallel (exactly those in test/unit-tests.conf)
unit-test: $(UNIT_TEST_LINTS) docs-check sdcard-image
	@# lint-makefile-help sits beside lint-assertions for the same reason and at the
	@# same cost (~8 ms of awk over one file, no compiler, no build directory): it is
	@# a structural gate that must fail before anything expensive starts. GH #140 —
	@# eight targets, `regression` and `unit-test` among them, advertised a sentence
	@# fragment in `make` for as long as nobody re-read the listing. Fixing the eight
	@# does not stop the ninth; the rule does.
	@# lint-assertions is a prerequisite for the same reason as docs-check, and it is
	@# FIRST because it is the cheapest gate here (~40 ms of ripgrep over test/ source
	@# text — no compiler, no SD image, no display), so it fails before the build even
	@# starts. Until GH #129 it was reachable ONLY through the regression preflight,
	@# which an author iterating on `make unit-test` never runs: a check(..., true) row
	@# passed its author, passed an independent reviewer, and turned CI red only after
	@# landing on main, from where three more branches inherited it. A gate nobody's
	@# inner loop reaches is not a gate.
	@# It cannot be a row in test/unit-tests.conf: that manifest is cross-checked
	@# against CMake's add_test() registry in BOTH directions, so a non-CMake entry
	@# makes run-unit-tests.sh REFUSE to run ("NOT registered by CMake"). A make
	@# prerequisite leaves the harness's refusal semantics untouched.
	@# The regression suite keeps its OWN copy (scripts/00-preflight-lint.sh, row 1 of
	@# the suite) — same as docs-check sits in both entry points. Do not "de-duplicate"
	@# by deleting either one.
	@# docs-check is a prerequisite, not a courtesy: the man page, USAGE.md and the
	@# rendered user guide are all GENERATED and COMMITTED, so a stale committed
	@# output is a silent lie that no other gate can see. Running it with every test
	@# run makes "the docs match their source" true by construction, not by discipline.
	@# It skips (never fails) where the tool is absent — pandoc for the man half,
	@# mkdocs for the guide half — and hard-fails in CI where both are guaranteed.
	@# NOTE: this proves the generated outputs match their sources. That jnext.1.md
	@# also matches the CLI src/main.cpp parses is proven separately, by cli_options_test
	@# (run below as a declared suite, and as `make cli-check`) — issue #43.
	@# package-contract-test is a prerequisite for the same reason (issue #61): the
	@# packaging scripts are hand-written, ship user-visible artifacts, and had no
	@# automatic gate at all — `make package-test` was called by no workflow and by
	@# no target, which is how its sync-version row stayed red for 46 tags (#60).
	@# Only the HERMETIC half runs here: seven bash contract suites on throwaway fake
	@# roots, ~4 s, no compiler and no packaging toolchain. The half that actually
	@# builds rpm/deb/win packages (~4 min) stays in `make package-test`, run as its
	@# own parallel job in ci.yml.
	@# minimal-image-test is a prerequisite for the same reason: no CMake suite behind it,
	@# and hermetic apart from the cached distribution image. Linux-only (sfdisk), so it is
	@# not a prerequisite of unit-test-sdl or unit-test-win.
	@# GH #547: the order is LINTS (the prerequisites above: serial, seconds, before anything
	@# expensive), then the CHECKS concurrently with the build, then the POST checks concurrently,
	@# then the suites, then the matrix. They used to be ONE serial prerequisite list (~400 s on a
	@# warm tree). The CHECKS read no built file and write nothing outside their own mktemp
	@# directories (strace of every one, recorded in the GH #547 report); the POST checks
	@# schema-check, snapshot-zip-check and minimal-image-test read the built tree and write none of it;
	@# package-contract-test reads none and is POST only for its timing rows (RRUN-16/21, 60 s bounds),
	@# which must not run beside the full-CPU build. The suites run alone: they already fill every CPU
	@# and carry timing rows (XPT-NET-05), so nothing new runs beside them. The checks' output is
	@# synced per target (each check's block stays whole, between the build's lines), and not
	@# redirected, so the dry run `make -n unit-test` still shows their commands (HS-102);
	@# a failure of either side fails the target.
	@$(MAKE) --no-print-directory -j$(UNIT_TEST_CHECK_JOBS) --output-sync=target --keep-going $(UNIT_TEST_CHECKS) & cpid=$$!; \
	 brc=0; $(MAKE) --no-print-directory unit-test-build || brc=1; \
	 crc=0; wait $$cpid || crc=1; \
	 if [ $$crc -ne 0 ]; then printf "$(BADGE_FAIL) FAIL $(RESET) a unit-test check failed (see above)\n"; fi; \
	 [ $$brc -eq 0 ] && [ $$crc -eq 0 ]
	@$(MAKE) --no-print-directory -j$(UNIT_TEST_CHECK_JOBS) --output-sync=target --keep-going UNIT_TEST_BUILD_DEP= $(UNIT_TEST_POST)
	@bash test/run-unit-tests.sh build
	@# The matrix is checked AFTER the suites, from their own logs (build/test-logs, written by the
	@# run above): the generator used to run every traced suite a second time, one at a time.
	@$(MAKE) --no-print-directory traceability-check-run
	@# Loud, non-fatal drift guard: the dashboard only refreshes on the explicit
	@# 'unit-test-dashboard' target, so it silently rots. This warns (never fails —
	@# a stale doc must not break the parallel-worktree test flow) when regenerating
	@# from test/unit-tests.conf + the live summary would change the committed dashboard
	@# (stale-counts) OR a live suite is not declared in test/unit-tests.conf (no-row).
	@# Both the generator and this guard key off test/unit-tests.conf. Fix: make unit-test-dashboard.
	@if [ -s build/test-summary.tsv ] && [ -f test/SUBSYSTEM-TESTS-STATUS.md ]; then \
		tmp=$$(mktemp); cp test/SUBSYSTEM-TESTS-STATUS.md $$tmp; \
		bash test/refresh-subsystem-status.sh build/test-summary.tsv $$tmp >/dev/null 2>&1 || true; \
		drift=""; \
		diff -q $$tmp test/SUBSYSTEM-TESTS-STATUS.md >/dev/null 2>&1 || drift="stale-counts"; \
		miss=$$(cut -f1 build/test-summary.tsv | while read b; do grep -qE "^[?]?$$b[[:space:]]" test/unit-tests.conf || echo $$b; done | tr '\n' ' '); \
		[ -n "$$miss" ] && drift="$$drift no-row:[$$miss]"; \
		if [ -n "$$drift" ]; then \
			printf "\n$(BADGE_SKIP) DASHBOARD STALE $(RESET) $$drift\n"; \
			printf "  test/SUBSYSTEM-TESTS-STATUS.md is out of date — run '$(BOLD)make unit-test-dashboard$(RESET)' and commit.\n\n"; \
		fi; \
		rm -f $$tmp; \
	fi

# Run the unit suites in the SDL-only configuration (no Qt, no debugger)
unit-test-sdl: unit-test-sdl-build sdcard-image
	@# GH #273. The four-combination matrix proves every configuration LINKS; it
	@# never ran a suite in any of them, so `make unit-test` and CI only ever
	@# exercised the default one and a suite could stay red in a supported
	@# configuration indefinitely. Owner decision, 2026-09-25: two configurations
	@# are worth RUNNING — the default Qt+debugger build, and this SDL-only one.
	@# The other two (Qt without the debugger; SDL with it) are not used in
	@# practice and stay build-only. `make build-matrix` keeps compiling all four.
	@#
	@# A SEPARATE build directory on purpose: build/ is the canonical Qt tree that
	@# unit-test-build guards ("./build/jnext would not be the Qt binary this
	@# project mandates"), and reconfiguring it Qt-less would silently downgrade
	@# the binary everyone GUI-verifies against. Living under build/ means
	@# `make clean` takes it, and run-unit-tests.sh already prunes nested build
	@# roots when it enumerates CTestTestfile.cmake, so the two never see each
	@# other's suites.
	@#
	@# This is NOT folded into `make unit-test`: the everyday inner loop would
	@# then pay for a second full build and a second suite run. CI calls both
	@# targets, which is the same pair of commands a human types here.
	@PATH="$(UNIT_TEST_PATH)" bash test/run-unit-tests.sh $(BUILD_DIR_SDL_UNIT_TEST)

# Provision the NextZXOS SD image the unit suites read, with jnext's own download, if it is missing or not this tree's
sdcard-image:
	@# GH #214. sd_rom_extractor_test reads the real image and the harness does not
	@# provision it (a missing image is a loud failure, never a smaller suite). On
	@# Linux the PGO build (`make gui-release`) fetches it as a side effect; a macOS
	@# runner or the Windows leg builds no PGO binary, so this does the same thing
	@# the PGO training does -- jnext's own --sdcard-download-confirm, the code path
	@# an end user hits -- with the SDL test tree's native jnext.
	@# GH #476: a master left by a tree that defaulted to another distribution or
	@# image recipe is re-derived too, by tools/sd-master-ensure.sh (the gate the
	@# regression row sdcard-provision runs). `--probe` first, so the usual case, a
	@# current master, builds nothing and writes nothing.
	@PATH="$(UNIT_TEST_PATH)" tools/sd-master-ensure.sh --probe; rc=$$?; \
	if [ $$rc -eq 0 ]; then exit 0; fi; \
	if [ $$rc -ne 10 ]; then printf "$(BADGE_FAIL) ERROR $(RESET) tools/sd-master-ensure.sh --probe failed (exit %s): see its message above; nothing was built.\n" "$$rc"; exit 1; fi; \
	printf "sdcard-image: the SD master is missing or not this tree's -- provisioning it (jnext's own download)\n"; \
	$(MAKE) --no-print-directory unit-test-sdl-build || exit 1; \
	PATH="$(UNIT_TEST_PATH)" tools/sd-master-ensure.sh $(BUILD_DIR_SDL_UNIT_TEST)/jnext || { \
		printf "$(BADGE_FAIL) ERROR $(RESET) the SD image could not be provisioned at %s (the reason is above).\n" "$$HOME/.jnext/sdcard/test-suite/sdcard/jnext-sdcard.img"; \
		exit 1; }

# Fetch the pinned NextZXOS distribution zip into .flatpak-builder/downloads/<sha256>/ (cache, then the CI mirror, then specnext.com), sha256-verified
sd-distro-fetch:
	@# CI runs this once per job, with the mirror credentials in the step's env, so the zip
	@# lands in .flatpak-builder/downloads/<sha256>/ (the cached directory) before the derive. Locally it needs no
	@# credentials (the mirror is skipped). Best effort by design: when no verified zip can be
	@# had, jnext's own provisioner makes its attempt at the derive and reports why.
	@tools/sd-distro-fetch.sh >/dev/null || printf "sd-distro-fetch: no verified zip (see above); the derive will try jnext's own download\n"

# Configure + build the SDL-only test tree (prerequisite for unit-test-sdl)
unit-test-sdl-build:
	@# Same shape as unit-test-build's else-branch, inverted: this directory must be
	@# the Qt-LESS one, so a directory configured with either option ON is refused
	@# rather than reused — otherwise `make unit-test-sdl` would quietly re-run the
	@# default configuration and report it as the SDL-only one.
	@if [ ! -f $(BUILD_DIR_SDL_UNIT_TEST)/CMakeCache.txt ]; then \
		$(CMAKE) -B $(BUILD_DIR_SDL_UNIT_TEST) -S . \
			-DCMAKE_C_COMPILER=$(CC) \
			-DCMAKE_CXX_COMPILER=$(CXX) \
			-DENABLE_QT_UI=OFF \
			-DENABLE_DEBUGGER=OFF; \
	else \
		for flag in ENABLE_QT_UI ENABLE_DEBUGGER; do \
			if $(call CMAKE_CACHE_HAS,$(BUILD_DIR_SDL_UNIT_TEST),$$flag,ON); then \
				printf "$(BADGE_FAIL) ERROR $(RESET) $(BUILD_DIR_SDL_UNIT_TEST)/ is configured with $(BOLD)$$flag=ON$(RESET).\n"; \
				printf "  It would not be the SDL-only configuration this target reports on.\n"; \
				printf "  Run '$(BOLD)rm -rf $(BUILD_DIR_SDL_UNIT_TEST)$(RESET)' first, then retry.\n"; \
				exit 1; \
			fi; \
		done; \
	fi
	@$(CMAKE) --build $(BUILD_DIR_SDL_UNIT_TEST) -j$(JOBS)

# Run the SDL-only unit suites as Windows executables (MinGW cross build) under wine
unit-test-win: unit-test-win-build unit-test-win-run
	@# GH #214. The same suite set `unit-test-sdl` runs, built for Windows with the
	@# Fedora MinGW toolchain and run under wine, in two steps: -build cross-builds
	@# the tree, -run executes it. This target is just both. What wine cannot stand
	@# in for stays untested: symlink creation, a real console attach for a
	@# GUI-subsystem exe, NTFS short names and streams. Suites the platform cannot
	@# have are declared absent with `# os:` in test/unit-tests.conf, never skipped.
	@true

# Run the already-built Windows unit-test tree (build/win-sdl-unit-test) under wine
unit-test-win-run: sdcard-image
	@# Needs only the tree and wine, no compiler: the run step a real Windows host
	@# could later take over (the tree is not yet a relocatable directory -- the
	@# suites still read the source tree and the SD image by absolute path).
	@bash test/wine-run.sh --init $(BUILD_DIR_WIN_UNIT_TEST)
	@# JNEXT_UNIT_TEST_JOBS: one wine process per CPU, not a burst of a hundred.
	@JNEXT_TEST_RUNNER="bash $(CURDIR)/test/wine-run.sh" JNEXT_UNIT_TEST_JOBS=$(JOBS) \
		bash test/run-unit-tests.sh $(BUILD_DIR_WIN_UNIT_TEST)

# Configure + build the Windows SDL-only test tree (prerequisite for unit-test-win)
unit-test-win-build:
	@# Same toolchain guard as win-sdl-release. ENABLE_DEBUGGER=OFF is load-bearing
	@# for the same reason (src/debugger needs Qt6 at configure time). Test
	@# executables link with an 8 MB stack (test/CMakeLists.txt); jnext.exe is not
	@# built with it. The build tree is refused if it was configured with Qt.
	@# JNEXT_ENABLE_LTO=OFF: under the MinGW GCC's LTO the std::regex in
	@# snapshot_test dies at construction ("Invalid range"), while the same code is
	@# fine without LTO; the unit suites need no cross-TU inlining.
	@if ! command -v mingw64-cmake >/dev/null 2>&1 \
	   || ! command -v x86_64-w64-mingw32-gcc >/dev/null 2>&1 \
	   || ! command -v wine >/dev/null 2>&1; then \
		printf "$(BADGE_FAIL) ERROR $(RESET) Fedora MinGW cross toolchain or wine incomplete.\n"; \
		printf "  Install it:\n"; \
		printf "  $(BOLD)sudo dnf install mingw64-gcc mingw64-gcc-c++ mingw64-SDL3 mingw64-zlib \\\\\n"; \
		printf "    mingw64-libpng mingw64-winpthreads wine-core wine-common$(RESET)\n"; \
		printf "  (mingw64-filesystem supplies mingw64-cmake.)\n"; \
		exit 1; \
	fi
	@if [ ! -f $(BUILD_DIR_WIN_UNIT_TEST)/CMakeCache.txt ]; then \
		mingw64-cmake -S . -B $(BUILD_DIR_WIN_UNIT_TEST) $(MINGW64_RC) $(WIN_BUILD_TYPE) \
			-DENABLE_QT_UI=OFF -DENABLE_DEBUGGER=OFF -DENABLE_TESTS=ON -DJNEXT_ENABLE_LTO=OFF; \
	else \
		for flag in ENABLE_QT_UI ENABLE_DEBUGGER; do \
			if $(call CMAKE_CACHE_HAS,$(BUILD_DIR_WIN_UNIT_TEST),$$flag,ON); then \
				printf "$(BADGE_FAIL) ERROR $(RESET) $(BUILD_DIR_WIN_UNIT_TEST)/ is configured with $(BOLD)$$flag=ON$(RESET).\n"; \
				printf "  Run '$(BOLD)rm -rf $(BUILD_DIR_WIN_UNIT_TEST)$(RESET)' first, then retry.\n"; \
				exit 1; \
			fi; \
		done; \
	fi
	@$(CMAKE) --build $(BUILD_DIR_WIN_UNIT_TEST) -j$(JOBS)

# Build every ENABLE_QT_UI x ENABLE_DEBUGGER combination; fails if any breaks
build-matrix:
	@bash test/build-matrix.sh

# Fail if any target's `make` help description would be discarded (GH #140)
lint-makefile-help:
	@# The help awk keeps only the LAST `# ` line before a target, so a rationale
	@# block below a description silently replaces it. This enforces the project's
	@# documented rule — one `# ` line above a target, rationale inside the recipe
	@# as `@#` lines — structurally, on discarded content rather than on prose.
	@bash test/lint-makefile-help.sh

# Fail if a thread is detached anywhere but the POSIX twin of start_detached (GH #328)
lint-thread-detach:
	@# MinGW winpthreads can lose the thread created after a detached one that
	@# ended early, so detached workers go through esp::net::start_detached (a
	@# Win32 thread on Windows). A stray .detach() reopens that for whichever
	@# thread comes next, and no unit row can force the window; the rule is
	@# structural. Cheap (ripgrep over src/ and test/), so it runs before the build.
	@bash test/lint-thread-detach.sh

# Fail if a string literal under src/ holds an em dash or other non-ASCII text (GH #382)
lint-ascii-text:
	@# A Windows console decodes jnext's UTF-8 messages in its OEM code page, so the
	@# three bytes of an em dash show up as accented letters in a log line (GH #382).
	@# Owner rule: program text is ASCII. No unit row can see a new offender, so the
	@# rule is structural: a perl lexer over the string and character literals under
	@# src/ (comments are not looked at). Rule A: no em dash anywhere. Rule B: no other
	@# non-ASCII text in product sources unless test/lint-ascii-text.conf declares it as
	@# Qt-only widget text. Cheap (about a second), so it runs before the build in both
	@# `unit-test` and `regression`, like lint-thread-detach.
	@bash test/lint-ascii-text.sh

# Fail if a user-facing text describes making, serving or hosting an SD card (GH #458)
lint-user-docs-card:
	@# NextZXOS is SpecNext's copyrighted software and only specnext.com hosts it, so
	@# the user guide, man page, README, FEATURES, the Unreleased ChangeLog entry and
	@# the web package's README must carry no recipe, example URL or page option for a
	@# card or image (owner, 2026-11-15). Banned shapes plus the three statements of
	@# user guide 8.4; the developer guide is out of scope on purpose. A prerequisite
	@# of docs-check, so it runs on every `make unit-test` and `make regression`.
	@bash test/lint-user-docs-card.sh

# Self-test lint-user-docs-card: each banned pattern fails, the developer guide is out of scope
lint-user-docs-card-selftest:
	@bash test/lint-user-docs-card-selftest.sh

# Self-test docs-tree-same.sh: the guide checks' site diff, sitemap.xml.gz compared decompressed
docs-tree-same-selftest:
	@bash test/docs-tree-same-selftest.sh

# Fail if a NEW tautological assertion appeared in test/ (baseline-relative)
lint-assertions:
	@# A missing ripgrep is a hard FAILURE here, like every other missing test tool.
	@# rg is already a hard requirement of `make regression`, whose preflight row FAILs
	@# without it. Skipping would also defeat the point: a lint that does not run reads
	@# as a pass, which is the whole shape of GH #129.
	@bash test/lint-assertions.sh

# Self-test the unit-test harness: inject each fault, assert it refuses to run
harness-selftest: unit-test-build gui-release sdl-release
	@# All three binary prerequisites are load-bearing, and are the same set
	@# `regression` declares: HS-21..24/31/32 drive the regression preflight, which
	@# refuses to run without the jnext binary it resolves (gui-release),
	@# build/test/rewind_test (unit-test-build) and build/sdl-release/jnext
	@# (sdl-release). Declaring none of them left the target that exists to prove
	@# the harness reports faults correctly failing those 6 rows in any fresh
	@# worktree, for reasons unrelated to any injected fault (GH #135).
	@# docs-check and cli-check are deliberately NOT mirrored from `regression`:
	@# they gate the generated docs and the CLI table, neither of which this
	@# self-test reads. No workflow under .github/ invoked this target as of
	@# GH #135, so adding them would buy no CI coverage either — CI reaches these
	@# rows through the regression suite's harness-selftest-func row instead.
	@# The suite's own harness-selftest-func row runs test/harness-selftest.sh
	@# directly, not this target, so nothing here re-enters the regression
	@# prerequisites.
	@bash test/harness-selftest.sh

# Self-test the traceability tooling (citation extractor, dup-ID gate) on fixtures
traceability-selftest:
	@# WIRED IN as a prerequisite of `unit-test` below (GH #146). Until then no
	@# gate ran it at all: not `unit-test`, not `regression`, not CI — verified by
	@# grep of the Makefile and both manifests. It is the self-test of the tool
	@# that decides which VHDL lines justify each traceability row, and its own
	@# refusal rows are the only thing standing between this project and a
	@# plausible-but-wrong citation, so leaving it to be run by hand was the same
	@# shape as check-doc-consistency.sh (GH #159): a guard nothing invokes.
	@#
	@# It also PINS its row count, in the script, next to the rows — the count
	@# cannot live in test/unit-tests.conf because that manifest is cross-checked
	@# against CMake's add_test() registrations and this is a perl script with no
	@# CMake target. The script exits 2 on a mismatch, in the manner of
	@# test/run-unit-tests.sh refusing when its manifest and CMake disagree.
	@#
	@# ~5 s, no build prerequisite: the end-to-end rows run the real refresh
	@# script twice against a throwaway repository built from the real manifest,
	@# CMakeLists and matrix, with stub sources and binaries. SELF-208..215 run
	@# test/traceability-dup-ids.pl the same way (GH #243): it had no self-test
	@# of its own, and shipped skipping every `?`-prefixed suite.
	@perl test/traceability-citations-selftest.pl

# Mutant run (GH #585): build and run only SUITES=a,b [ROWS="r ..."]; last line says SURVIVED, KILLED or NO VERDICT
mutant-test:
	@MT_MAKE="$(MAKE)" MT_JOBS=$(JOBS) MT_SUITES="$(SUITES)" MT_ROWS="$(ROWS)" bash test/mutant-test.sh

# Branch-round tests: only what the change reaches, plus the smoke set (GH #547; NOT a gate)
test-affected: $(UNIT_TEST_LINTS) unit-test-build sdcard-image
	@# The branch round (CLAUDE.md merge protocol, step 2): test/test-affected.pl reads the files
	@# this branch changed against `main` and prints the plan, from the build tree's own depfiles
	@# and linker maps. A change it cannot place (UNMAPPED) is FULL: `make unit-test`. Otherwise:
	@# the selected suites and the smoke set through run-unit-tests.sh --only (every manifest check
	@# still applies to the whole manifest), docs-check, cli-check, the smoke boot row, the rows
	@# the change names. It PRINTS which of unit-test-sdl, -win and -wasm the change needs; it does
	@# not run them. The full `make unit-test` runs once before landing. BASE=<ref> overrides main.
	@plan=build/test-affected.plan; \
	 perl test/test-affected.pl --smoke "$(SMOKE_SUITES_CSV)" --plan $$plan $(if $(BASE),--base $(BASE)) || exit $$?; \
	 TA_MAKE="$(MAKE)" TA_JNEXT=$(CURDIR)/build/jnext SMOKE_ROW=$(SMOKE_ROW) bash test/test-affected-run.sh $$plan

# Every tracked file is in a depfile of the build tree or classified in test/test-affected.conf (GH #547)
test-affected-check: $(UNIT_TEST_BUILD_DEP)
	@perl test/test-affected.pl --check

# Run the regression preflight's test-script lints (traps, timeouts, pipe-grep, bare sed -i) on their own
lint-test-scripts:
	@# The same four scripts scripts/00-preflight-lint.sh runs, without `make regression`: a branch runs
	@# no full regression, so a test script that breaks one (GH #564: bare `sed -i`, which BSD sed on
	@# macOS misreads) was only found by the batch gate. It is in UNIT_TEST_LINTS, so `make unit-test` and
	@# `make test-affected` run it whatever changed (~7 s; the lints scan every tracked test script, so no
	@# per-file planning can miss one). All four run; the target fails if any did.
	@rc=0; for l in test/00regression/lint-traps.sh test/lint-timeouts.sh test/lint-pipe-grepq.sh test/lint-sed-inplace.sh; do \
	   bash $$l || rc=1; done; exit $$rc

# Self-test of test/test-affected.pl on fixture build trees (TAF rows, GH #547)
test-affected-selftest:
	@bash test/test-affected-selftest.sh

# Self-test the build's configure-freshness guards: reconfigure skip + source globs
cmake-guard-selftest:
	@# Covers BOTH halves of "an already-configured build dir still builds
	@# what is on disk now", because the second is a consequence of the
	@# first: the reconfigure-skip guard (#141, phases 1-6) and
	@# file(GLOB ... CONFIGURE_DEPENDS) (phases 7-9), which is what keeps
	@# the source list fresh once that reconfigure is being skipped. Before
	@# #141 the two release targets re-ran `cmake -B` every invocation and
	@# re-evaluated every glob as a side effect, hiding the staleness;
	@# build/ (unit-test-build) always had the guard and so always had the
	@# hazard. It shipped — GH #252's src/peripheral/joy_uart_link.cpp came
	@# in on a merge and the build died on `undefined reference to
	@# JoyUartLink::last_error()`, a symptom a long way from its cause.
	@#
	@# WIRED IN as a prerequisite of `unit-test` below, same reasoning as
	@# traceability-selftest just above: this is the self-test of the
	@# mechanism gui-release/sdl-release trust to decide whether re-running
	@# `cmake -B` is safe to skip, and the #141 review found a real,
	@# SILENT, PERMANENT defect in the first version of that mechanism
	@# (a CMAKE_C_COMPILER/CMAKE_CXX_COMPILER change was reconfigured in
	@# place, which CMake does not support — it silently dropped every
	@# other -D on the same invocation and left the compiler cache entries
	@# in a state no later invocation, even a fully-correct one, could
	@# recover from). Leaving that fix unverified by anything but "tested
	@# by hand once" is exactly the gap that let it happen in the first
	@# version.
	@#
	@# ~2 s, no jnext build needed: runs real cmake/gcc/g++ against
	@# throwaway few-line CMakeLists.txt projects (test/cmake-configure-
	@# guard-selftest.sh), because both behaviours under test are real CMake
	@# behaviour, not ones a stub could faithfully reproduce. The glob half
	@# carries its own negative control: the same fixture WITHOUT
	@# CONFIGURE_DEPENDS must still fail to see the new source, or the
	@# positive case proves nothing.
	@bash test/cmake-configure-guard-selftest.sh

# Benchmark the 5 canonical workloads (non-PGO build; BENCH_BUILD=gui-release benches the shipped PGO one)
bench:
	@JNEXT_BENCH_BUILD=$(BENCH_BUILD) bash test/bench/bench.sh

# Run the browser bench over the regression NEX set in the host's Chrome (also at 2x CPU throttle) and Firefox
bench-web: wasm-web playwright sdl-release sdcard-image
	@# The shipped jnext.mount() page, one wasm instance per program, pinned to the fastest
	@# physical cores. Writes test/bench/web-baseline-<sha>.txt. Needs a quiet host (it waits
	@# for load <= 1.5 at each pass start). Optional: CONFIGS=chrome,chrome-x2,firefox
	@# SET=<program,...> W= M= PROFILE=<program,...> WEB_BUILD=<dir>. No gate or CI step
	@# depends on it: a speed bound would measure the host.
	@WEB_BUILD="$(WEB_BUILD)" bash test/bench/web/browser-bench.sh build/wasm-core

# Run the GH #276 hot-latch interleaved A/B (needs a baseline binary)
bench-hotlatch:
	@bash test/bench/ab-hotlatch.sh $(BASELINE_JNEXT)

# Configure (or verify) the canonical build/ directory without building it (GH #585)
unit-test-configure:
	@# build/jnext is the binary everyone GUI-verifies against, so it must be the Qt build
	@# CLAUDE.md mandates. This target used to configure build/ with NEITHER flag, and
	@# ENABLE_QT_UI defaults OFF — so `make clean` silently downgraded ./build/jnext to an
	@# SDL binary with no main window, and the next person to check the GUI found no window
	@# and concluded their change had broken it. That cost a previous author two capture
	@# runs. Qt6 was never optional here anyway: ENABLE_DEBUGGER already defaults ON and
	@# src/debugger does find_package(Qt6 REQUIRED). The Qt-less configuration keeps its
	@# coverage — `make sdl-release` / `make sdl-debug` still build exactly that.
	@#
	@# The else-branch: the `if` only fires on a fresh build/, so a build/ configured by
	@# hand with other flags would be reused in silence — the same trap, one step removed.
	@# Refuse to build on it rather than hand back a binary that isn't what it claims.
	@if [ ! -f build/CMakeCache.txt ]; then \
		$(CMAKE) -B build -S . \
			-DCMAKE_C_COMPILER=$(CC) \
			-DCMAKE_CXX_COMPILER=$(CXX) \
			-DENABLE_QT_UI=ON \
			-DENABLE_DEBUGGER=ON; \
	else \
		for flag in ENABLE_QT_UI ENABLE_DEBUGGER; do \
			if ! $(call CMAKE_CACHE_HAS,build,$$flag,ON); then \
				printf "$(BADGE_FAIL) ERROR $(RESET) build/ is configured with $(BOLD)$$flag=OFF$(RESET).\n"; \
				printf "  ./build/jnext would not be the Qt binary this project mandates.\n"; \
				printf "  Run '$(BOLD)make clean$(RESET)' first, then retry.\n"; \
				exit 1; \
			fi; \
		done; \
	fi

# Configure + build the canonical build/ directory (prerequisite for unit-test)
unit-test-build: unit-test-configure
	@$(CMAKE) --build build -j$(JOBS)

# Remove the canonical build/ directory (jnext + test binaries + CMake cache)
unit-test-clean:
	rm -rf build

# Run unit-test and refresh test/SUBSYSTEM-TESTS-STATUS.md from the summary TSV
unit-test-dashboard: unit-test
	@SUMMARY=build/test-summary.tsv; \
	if [ -s $$SUMMARY ] && [ -f test/SUBSYSTEM-TESTS-STATUS.md ]; then \
		if bash test/refresh-subsystem-status.sh $$SUMMARY test/SUBSYSTEM-TESTS-STATUS.md; then \
			printf "$(BOLD)Dashboard refreshed:$(RESET) test/SUBSYSTEM-TESTS-STATUS.md\n\n"; \
		else \
			printf "$(BOLD)Warning:$(RESET) dashboard refresh failed\n\n"; \
		fi; \
	else \
		printf "$(BOLD)Warning:$(RESET) dashboard refresh skipped (no $$SUMMARY — did unit-test produce any rows?)\n\n"; \
	fi; \
	rm -f $$SUMMARY

# Check a worktree has the fixtures the test suites need
worktree-bootstrap:
	@# roms/ holds only the tracked nextboot.rom now, so there is nothing to link:
	@# the suites' SD master lives machine-wide at ~/.jnext/sdcard/test-suite/ (GH #555: never
	@# the user's own card) and jnext provisions it
	@# itself (GH #75/#77). This target verifies that master exists and says how to
	@# get it if not.
	@#
	@# Submodules (GH #149): `git worktree add` does NOT populate them, so a fresh
	@# worktree has an EMPTY third_party/spdlog while this target — the one CLAUDE.md
	@# sends every agent through first — reported "ready.". Read from .gitmodules
	@# rather than naming spdlog, so a second submodule is covered the day it is
	@# added; and tested for CONTENT (empty directory) rather than `git submodule
	@# status` state, because content is what the build needs and the content test is
	@# also meaningful in a vendored source tarball, where the status query is silent.
	@#
	@# The failure is REAL and CONDITIONAL ON THE NETWORK, both halves measured in
	@# probe worktrees. With network, an empty submodule self-heals and the build
	@# goes green: CMakeLists.txt:88 runs `git submodule update --init --recursive`
	@# at configure time. Without it — offline, sandboxed, or a transient GitHub
	@# failure — the clone fails, CMakeLists.txt:92 swallows that in a
	@# message(WARNING), and the configure then dies at CMakeLists.txt:144,
	@# `add_subdirectory(third_party/spdlog)`; reproduced under `unshare -rn`.
	@# Either way "ready." was a false claim about a worktree with a ~60 s network
	@# fetch still pending, which is why this reports rather than staying quiet.
	@#
	@# Hence a report, exit 0 — deliberately the same shape as the SD master below,
	@# for the same reason: both are network-provisioned artifacts that something
	@# else in the flow will fetch (CMake here, the suite's sdcard-provision row
	@# there). Failing the target over a self-healing condition would be a false
	@# alarm. And it REPORTS rather than initialising: this target has never mutated
	@# a checkout, and `git submodule update --init` is a write to someone's tree.
	@sd="$$HOME/.jnext/sdcard/test-suite/sdcard/$$(bash $(SD_CARD_NAME_TOOL) "$$HOME/.jnext/sdcard/test-suite/sdcard")"; \
	pending=0; \
	if [ ! -f roms/nextboot.rom ]; then \
		printf "$(BADGE_FAIL) ERROR $(RESET) roms/nextboot.rom missing — this is a tracked file; the checkout is broken\n"; \
		exit 1; \
	fi; \
	printf "  $(CYAN)ok$(RESET) roms/nextboot.rom\n"; \
	n=0; empty=""; \
	for p in $$(git config -f .gitmodules --get-regexp '^submodule\..*\.path$$' 2>/dev/null | awk '{print $$2}'); do \
		n=$$((n + 1)); \
		[ -n "$$(ls -A "$$p" 2>/dev/null)" ] || empty="$$empty $$p"; \
	done; \
	if [ -n "$$empty" ]; then \
		printf "  $(BOLD)missing$(RESET) git submodule(s):%s\n" "$$empty"; \
		printf "$(BOLD)worktree-bootstrap: populate them with:$(RESET)\n"; \
		printf "    git submodule update --init --recursive\n"; \
		printf "  (the first cmake configure runs the same command for you — but silently,\n"; \
		printf "   for ~60 s, and only if the network is up)\n"; \
		pending=1; \
	elif [ "$$n" -gt 0 ]; then \
		printf "  $(CYAN)ok$(RESET) %d git submodule(s) populated\n" "$$n"; \
	fi; \
	if [ -f "$$sd" ]; then \
		printf "  $(CYAN)ok$(RESET) SD master %s\n" "$$sd"; \
	else \
		printf "  $(BOLD)missing$(RESET) SD master %s\n" "$$sd"; \
		printf "$(BOLD)worktree-bootstrap: provision it with:$(RESET)\n"; \
		printf "    JNEXT_CONFIG_DIR=$$HOME/.jnext/sdcard/test-suite ./build/jnext --headless --sdcard-download-confirm --delayed-automatic-exit 1\n"; \
		printf "  (or run the regression suite, whose sdcard-provision row does it for you)\n"; \
		pending=1; \
	fi; \
	if [ "$$pending" -eq 0 ]; then \
		printf "$(BOLD)worktree-bootstrap: ready.$(RESET)\n"; \
	else \
		printf "$(BOLD)worktree-bootstrap: not ready yet — see the item(s) above.$(RESET)\n"; \
	fi

# Count lines of code (no comments or blanks): src, test and tools, one row each plus the total
kloc-count:
	@# The counting logic (and the DISCOVERED row list, never a hard-coded subsystem
	@# list) lives in tools/kloc-count.sh, shared with kloc-count-detailed.
	@BOLD='$(BOLD)' CYAN='$(CYAN)' RESET='$(RESET)' tools/kloc-count.sh

# Count lines of code (no comments or blanks): every src/ and test/ subdirectory and every tools category
kloc-count-detailed:
	@BOLD='$(BOLD)' CYAN='$(CYAN)' RESET='$(RESET)' tools/kloc-count.sh --detailed

# Regenerate the man page, USAGE.md and the guide's option page (needs pandoc)
docs-man:
	@if ! command -v pandoc >/dev/null 2>&1; then \
	   printf "$(BADGE_FAIL) FAIL $(RESET) pandoc not found. It is a documentation-only\n"; \
	   printf "        dependency: install it to edit the docs, or just use the\n"; \
	   printf "        committed doc/man/jnext.1 and USAGE.md (see BUILD.md).\n"; exit 1; \
	 fi
	pandoc -s -t man $(MAN_SRC) -o $(MAN_OUT)
	pandoc -t gfm --standalone --toc --shift-heading-level-by=1 \
	    --template=doc/man/usage.template \
	    --include-before-body=doc/man/usage-preamble.md \
	    $(MAN_SRC) -o $(USAGE_OUT)
	perl $(GUIDE_CLI_GEN) $(GUIDE_CLI_OUT)
	@$(MAN_FINGERPRINT) > $(MAN_RENDERER)
	printf "$(BADGE_PASS) OK $(RESET) regenerated $(MAN_OUT), $(USAGE_OUT) and $(GUIDE_CLI_OUT)\n"
	@# The third output feeds the mkdocs source tree, so the committed render
	@# is now stale too — say so rather than leaving the next docs-check to.
	@printf "        the guide page changed: run 'make docs-userguide' and commit that too\n"

# Fail if the implemented CLI and the documented CLI disagree (issue #43)
cli-check: unit-test-build sdcard-image
	@# docs-check proves the man page and USAGE.md regenerate from jnext.1.md.
	@# It says nothing about whether jnext.1.md describes the CLI main.cpp
	@# actually parses — a gap that shipped five undocumented flags once and a
	@# confidently wrong man page a second time, with every gate green.
	@#
	@# This target closes it. src/core/cli_options.h holds the flag set as DATA,
	@# main.cpp dispatches from that table, and cli_options_test diffs the table
	@# against the man page OPTIONS section in both directions. Deliberate
	@# exceptions (the --sd-card alias) are declared IN the table, never as a
	@# grep exclusion here.
	@#
	@# It is a build-dependent check (the table is C++), which is why it hangs
	@# off unit-test-build rather than off docs-check — docs-check deliberately
	@# needs no compiler. `make unit-test` runs the same suite via
	@# test/unit-tests.conf, so it is covered by both entry points.
	@#
	@# Two suites make up the family: cli_options_test (the table, the man page,
	@# the parser) and cli_options_native_test (the rows that run the built
	@# jnext, among them CLI-BIN-04, the binary's --help against the table). The
	@# second is split out because a WebAssembly module starts no processes; both
	@# run here, so the split leaves this gate as strong as it was.
	@# GH #555: the native suite's rows boot a card. Run bare, with no JNEXT_TEST_SD_IMAGE, they used the
	@# DEFAULT card: the user's own, and absent on a clean host (the suites provision their own master
	@# under ~/.jnext/sdcard/test-suite). The unit harness gives them its per-run clone of that master.
	@bash test/run-unit-tests.sh --only cli_options_test,cli_options_native_test build
	@# The browser build's JavaScript options are the same kind of seam: web_api_test
	@# diffs the WEB_OPTIONS table and the refusal functions against the man page's
	@# THE BROWSER BUILD section in both directions.
	@./build/test/web_api_test

# The `.jns` JSON Schema: generated from the field declarations (GH #27 S2)
SCHEMA_GEN     := ./build/tools/gen-snapshot-schema/gen-snapshot-schema
SCHEMA_OVERLAY := src/save/jns-schema-overlay.json
SCHEMA_OUT     := doc/formats/jns-snapshot.schema.json

# Fail if any committed generated document is stale (man page, USAGE.md, guides)
docs-check:
	@# Runs EVERY part and aggregates, so one stale document never hides the
	@# other. Each part is a self-contained target with its own skip/fail and
	@# its own remediation line: sharing one shell block let a mkdocs-missing
	@# failure print "run 'make docs-man'", which cannot fix it.
	@rc=0; \
	 $(MAKE) --no-print-directory lint-user-docs-card || rc=1; \
	 $(MAKE) --no-print-directory docs-man-check || rc=1; \
	 $(MAKE) --no-print-directory docs-userguide-check || rc=1; \
	 $(MAKE) --no-print-directory docs-devguide-check || rc=1; \
	 $(MAKE) --no-print-directory docs-devguide-cites-check || rc=1; \
	 exit $$rc

# Fail if the man page, USAGE.md or the guide's option page are stale
docs-man-check:
	@# One shell block on purpose: a bare `exit 0` in a recipe line of its own
	@# ends only THAT line, and make would carry on into the diff below and
	@# report both outputs "stale" on a host with no pandoc.
	@if ! command -v pandoc >/dev/null 2>&1; then \
	   printf "$(BADGE_FAIL) FAIL $(RESET) pandoc not installed; cannot verify doc freshness.\n"; \
	   printf "        A check that cannot run is not a pass: install pandoc (CI does).\n"; exit 1; \
	 fi; \
	 tmp=$$(mktemp -d); \
	 pandoc -s -t man $(MAN_SRC) -o $$tmp/man.1; \
	 pandoc -t gfm --standalone --toc --shift-heading-level-by=1 \
	     --template=doc/man/usage.template \
	     --include-before-body=doc/man/usage-preamble.md \
	     $(MAN_SRC) -o $$tmp/USAGE.md; \
	 rc=0; \
	 perl $(GUIDE_CLI_GEN) $$tmp/cli-options.md \
	   || { printf "$(BADGE_FAIL) FAIL $(RESET) $(GUIDE_CLI_GEN) refused to generate\n"; rc=1; }; \
	 here=$$($(MAN_FINGERPRINT)); there=$$(cat $(MAN_RENDERER) 2>/dev/null); \
	 if [ -n "$$there" ] && [ "$$here" != "$$there" ]; then \
	   printf "$(BADGE_FAIL) FAIL $(RESET) different pandoc than generated the committed outputs,\n"; \
	   printf "        so the freshness cannot be verified here (a byte-diff would report a\n"; \
	   printf "        version gap, not staleness). Use the reference platform (fedora:45),\n"; \
	   printf "        or rely on CI.\n"; \
	   printf "        here: $$here / committed: $$there\n"; rc=1; \
	 elif [ $$rc -eq 0 ]; then \
	   diff -q $$tmp/man.1 $(MAN_OUT) >/dev/null 2>&1 || { printf "$(BADGE_FAIL) FAIL $(RESET) $(MAN_OUT) is stale\n"; rc=1; }; \
	   diff -q $$tmp/USAGE.md $(USAGE_OUT) >/dev/null 2>&1 || { printf "$(BADGE_FAIL) FAIL $(RESET) $(USAGE_OUT) is stale\n"; rc=1; }; \
	   diff -q $$tmp/cli-options.md $(GUIDE_CLI_OUT) >/dev/null 2>&1 || { printf "$(BADGE_FAIL) FAIL $(RESET) $(GUIDE_CLI_OUT) is stale\n"; rc=1; }; \
	 fi; \
	 rm -rf $$tmp; \
	 if [ $$rc -ne 0 ]; then printf "        if the outputs are stale: run 'make docs-man' and commit the result\n"; \
	   printf "        (then 'make docs-userguide' — the guide page feeds the rendered guide)\n"; \
	 else printf "$(BADGE_PASS) OK $(RESET) man page, USAGE.md and the guide's option page are up to date\n"; fi; \
	 exit $$rc

# Fail if the committed rendered user guide is stale vs src/doc/user-guide
docs-userguide-check:
	@if ! command -v mkdocs >/dev/null 2>&1; then \
	   printf "$(BADGE_FAIL) FAIL $(RESET) mkdocs not installed; cannot verify the user guide.\n"; \
	   printf "        A check that cannot run is not a pass: install mkdocs-material (CI does).\n"; exit 1; \
	 fi; \
	 tmp=$$(mktemp -d); \
	 rc=0; \
	 $(GUIDE_BUILD_ENV) mkdocs build --strict --site-dir $$tmp/guide >/dev/null 2>&1 \
	   || { printf "$(BADGE_FAIL) FAIL $(RESET) the user guide does not build\n"; rc=1; }; \
	 here=$$($(GUIDE_FINGERPRINT)); \
	 there=$$(cat $(GUIDE_RENDERER) 2>/dev/null); \
	 if [ $$rc -eq 0 ] && [ "$$here" != "$$there" ]; then \
	   printf "$(BADGE_FAIL) FAIL $(RESET) different mkdocs/material than rendered the committed\n"; \
	   printf "        guide, so its freshness cannot be verified here (a byte-diff would report\n"; \
	   printf "        a version gap, not staleness). Use the reference platform (fedora:45),\n"; \
	   printf "        or rely on CI.\n"; \
	   printf "        here: $$(echo $$here | tr '\\n' ' ') / committed: $$(echo $$there | tr '\\n' ' ')\n"; rc=1; \
	 elif [ $$rc -eq 0 ]; then \
	   bash test/docs-tree-same.sh $$tmp/guide $(GUIDE_OUT) >/dev/null 2>&1 \
	     || { printf "$(BADGE_FAIL) FAIL $(RESET) $(GUIDE_OUT) is stale vs $(GUIDE_SRC)\n"; rc=1; }; \
	 fi; \
	 rm -rf $$tmp; \
	 if [ $$rc -ne 0 ]; then printf "        if it is stale: run 'make docs-userguide' and commit the result\n"; \
	 else printf "$(BADGE_PASS) OK $(RESET) the rendered user guide is up to date\n"; fi; \
	 exit $$rc

# Render the user guide from src/doc/user-guide into doc/user-guide (needs mkdocs-material)
docs-userguide:
	@if ! command -v mkdocs >/dev/null 2>&1; then \
	   printf "$(BADGE_FAIL) FAIL $(RESET) mkdocs not found. It is a documentation-only\n"; \
	   printf "        dependency: install mkdocs-material from your distribution\n"; \
	   printf "        (Fedora: sudo dnf install mkdocs-material; see BUILD.md). The\n"; \
	   printf "        rendered guide is COMMITTED under doc/user-guide — open\n"; \
	   printf "        doc/user-guide/index.html or run 'make read-userguide'. You\n"; \
	   printf "        only need mkdocs to re-render after editing src/doc/user-guide.\n"; exit 1; \
	 fi
	$(GUIDE_BUILD_ENV) mkdocs build --strict
	@# Record the renderer. The site embeds content-hashed theme assets, so a
	@# different mkdocs-material produces a byte-different tree from identical
	@# sources — the staleness check must know whose output it is comparing.
	@$(GUIDE_FINGERPRINT) > $(GUIDE_RENDERER)
	@printf "$(BADGE_PASS) OK $(RESET) user guide rendered to doc/user-guide\n"
	@printf "        it is committed: commit the regenerated files alongside your change\n"

# Regenerate the user guide's 24 Qt screenshots from the running product
docs-screenshots: unit-test-build
	@# WHAT THIS IS FOR. src/doc/user-guide/img/debugger-*.png are pictures of
	@# the debugger, and docs-check cannot see inside a PNG — it proves the
	@# rendered HTML matches the markdown, nothing more. So a screenshot could
	@# contradict the prose beneath it with every gate green, and twice did:
	@# GH #225 (Breakpoints panel gained an On column and a master switch, the
	@# picture showed neither) and GH #22 (Video panel gained four labelled
	@# raster counters, a Region and a ULA-fetch readout and a frame diagram,
	@# and its picture kept the old one-line HC/VC header for two more issues).
	@# tools/docshot/docshot.cpp boots a real machine, brings up the real
	@# DebuggerWindow through the production path and crops each panel out of a
	@# render of it. See that file's header for the content fixture.
	@#
	@# DELIBERATELY NOT A PREREQUISITE OF ANYTHING. Capturing needs a Qt build
	@# and an offscreen QPA platform, and boots NextZXOS for 400 frames; an
	@# ordinary build or test run has no business doing that. There is also no
	@# staleness GATE on these images, on purpose: a byte comparison would fail
	@# on any Qt, font or freetype update, which is a version gap and not
	@# staleness — the same reason docs-man-check and docs-userguide-check
	@# FAIL when the renderer differs. Here there is no
	@# renderer fingerprint to compare, so the check could only cry wolf.
	@#
	@# COVERS every picture of a Qt widget in the guide: the 13 debugger images
	@# and, since GH #275, gui-main-window.png and preferences-startup.png. The
	@# two used to be excluded for reasons that did not hold — MainWindow needs
	@# no audio device (QtApp owns that path), and the Preferences capture is
	@# handed a default config under a redirected JNEXT_CONFIG_DIR, so it cannot
	@# publish the developer's own jnext.conf. Both had gone stale exactly the
	@# way the debugger ones did, which is what made a mixed set untenable.
	@#
	@# It does NOT cover an image that is emulator OUTPUT rather than a Qt
	@# widget — jnext renders those itself with --delayed-screenshot. The real-Next
	@# set-up pictures, both kinds, are a separate target: docs-screenshots-real-next.
	$(CMAKE) --build build --target docshot -j$(JOBS)
	@# The tool needs a NextZXOS image, and jnext opens one read-write: hand it
	@# a reflink clone so a capture run never mutates the developer's master.
	@# Same idiom, and the same $$HOME/.jnext/runs location, as the clone
	@# test/run-unit-tests.sh makes for the unit suites — INCLUDING its traps.
	@#
	@# WHY TRAPS AND NOT JUST `rm -rf` ON THE WAY OUT. The straight-line remove
	@# handles a normal run and a failing docshot, and nothing else: a Ctrl-C
	@# during the 400-frame boot, or a `kill`, leaves the ~1 GB clone in
	@# $$HOME/.jnext/runs for good, with nothing in the project that sweeps it.
	@# That leak class is not hypothetical here — two 1 GB directories from a
	@# killed July run are still sitting in that directory.
	@#
	@# INT and TERM are listed EXPLICITLY, not folded into EXIT: an EXIT-only
	@# trap does not fire when the shell is killed by a signal it has not
	@# trapped, and this recipe runs in the terminal's foreground process
	@# group, which is exactly where Ctrl-C lands. And the two signal handlers
	@# EXIT rather than returning, for the reason run-unit-tests.sh records at
	@# length: a handler that only cleans up lets the shell RESUME, running the
	@# rest of the recipe against a clone it has just deleted.
	@#
	@# WHAT IT DOES NOT COVER: SIGKILL, which no trap can catch, and a host
	@# crash. A clone can still be orphaned that way; it is a plain directory
	@# under $$HOME/.jnext/runs and `rm -rf` is the whole recovery.
	@set -e; \
	 sd="$${JNEXT_TEST_SD_IMAGE:-$$HOME/.jnext/sdcard/test-suite/sdcard/$$(bash $(SD_CARD_NAME_TOOL) "$$HOME/.jnext/sdcard/test-suite/sdcard")}"; \
	 if [ ! -f "$$sd" ]; then \
	   printf "$(BADGE_FAIL) FAIL $(RESET) no NextZXOS SD image at $$sd\n"; \
	   printf "        provision it with 'JNEXT_CONFIG_DIR=$$HOME/.jnext/sdcard/test-suite ./build/jnext --headless --sdcard-download-confirm',\n"; \
	   printf "        or point JNEXT_TEST_SD_IMAGE at an existing one.\n"; exit 1; \
	 fi; \
	 run_dir="$$HOME/.jnext/runs/docshot-$$$$"; \
	 docshot_cleanup() { \
	   [ -n "$$run_dir" ] && rm -rf "$$run_dir"; \
	   : the shared parent $$HOME/.jnext/runs is never pruned, a concurrent run would lose its mkdir; \
	   return 0; \
	 }; \
	 trap 'docshot_cleanup' EXIT; \
	 trap 'docshot_cleanup; exit 130' INT; \
	 trap 'docshot_cleanup; exit 143' TERM; \
	 mkdir -p "$$run_dir"; \
	 cp --reflink=auto "$$sd" "$$run_dir/sd.img"; \
	 rc=0; ./build/docshot --sdcard "$$run_dir/sd.img" --out $(GUIDE_SRC)/img || rc=$$?; \
	 if [ $$rc -ne 0 ]; then printf "$(BADGE_FAIL) FAIL $(RESET) docshot did not write every image\n"; exit $$rc; fi; \
	 printf "$(BADGE_PASS) OK $(RESET) guide screenshots regenerated in $(GUIDE_SRC)/img\n"; \
	 printf "        LOOK AT THEM, then run 'make docs-userguide' and commit both copies\n"

# Regenerate the user guide's 8 real-Next set-up pictures: an emulated Next running dezogif_ng, and docshot connected to it
docs-screenshots-real-next: unit-test-build
	@# The pictures of src/doc/user-guide/06-debugger/functions/20-setting-up-a-real-next.md (and the three the
	@# pages "Debugging another JNEXT" and "Debugging a real Next" reuse). A separate target from docs-screenshots on
	@# purpose: it needs an unprivileged network namespace (the emulated Next is at 192.168.1.42, the page's own
	@# example address, and no picture carries the host's), two emulators and the committed dezogif_ng fixtures, and a
	@# failure here must not hold back the other 24 pictures. Like it, it is NOT a prerequisite of anything and has no
	@# byte gate. tools/docshot/real-next-shots.sh header: what it does and what it checks before writing an image.
	$(CMAKE) --build build --target docshot -j$(JOBS)
	bash tools/docshot/real-next-shots.sh

# Serve the rendered user guide over HTTP so it can be read in a browser
read-userguide:
	@if [ ! -f $(GUIDE_OUT)/index.html ]; then \
	   printf "$(BADGE_FAIL) FAIL $(RESET) doc/user-guide is not rendered yet.\n"; \
	   printf "        Run 'make docs-userguide' first.\n"; exit 1; \
	 fi
	@# Serve the rendered tree itself: mkdocs emits relative URLs (no site_url
	@# is set), so the site works from any directory root without rewriting.
	@# The helper picks the first free port at or above GUIDE_PORT and prints
	@# the URL it actually bound, so a busy 8000 cannot send the reader to a
	@# dead link.
	python3 tools/serve-userguide.py --directory $(GUIDE_OUT) --port $(GUIDE_PORT) --bind 127.0.0.1

# Render the developer guide's Graphviz diagrams to committed SVG (needs graphviz)
docs-devguide-diagrams:
	@if ! command -v dot >/dev/null 2>&1; then \
	   printf "$(BADGE_FAIL) FAIL $(RESET) graphviz (dot) not found. It is a\n"; \
	   printf "        documentation-only dependency: install it from your\n"; \
	   printf "        distribution (Fedora: sudo dnf install graphviz). The\n"; \
	   printf "        rendered SVGs are COMMITTED under $(DEVGUIDE_SRC)/img — you only\n"; \
	   printf "        need dot to re-render after editing a .dot source.\n"; exit 1; \
	 fi
	@# Deliberately regenerate ALL of them, not just the ones whose .dot is
	@# newer: the outputs are committed and byte-diffed, and a checkout gives
	@# every file the same mtime, so a timestamp rule would silently skip.
	@for d in $(DEVGUIDE_DOT); do \
	   out=$(DEVGUIDE_SRC)/img/$$(basename $$d .dot).svg; \
	   dot -Tsvg "$$d" -o "$$out" || exit 1; \
	 done
	@printf "$(BADGE_PASS) OK $(RESET) $(words $(DEVGUIDE_DOT)) diagram(s) rendered to $(DEVGUIDE_SRC)/img\n"

# Render the developer guide from src/doc/developer-guide into doc/developer-guide
docs-devguide: docs-devguide-diagrams
	@if ! command -v mkdocs >/dev/null 2>&1; then \
	   printf "$(BADGE_FAIL) FAIL $(RESET) mkdocs not found. It is a documentation-only\n"; \
	   printf "        dependency: install mkdocs-material from your distribution\n"; \
	   printf "        (Fedora: sudo dnf install mkdocs-material; see BUILD.md). The\n"; \
	   printf "        rendered guide is COMMITTED under $(DEVGUIDE_OUT) — open\n"; \
	   printf "        $(DEVGUIDE_OUT)/index.html or run 'make read-devguide'. You\n"; \
	   printf "        only need mkdocs to re-render after editing $(DEVGUIDE_SRC).\n"; exit 1; \
	 fi
	$(GUIDE_BUILD_ENV) mkdocs build --strict --config-file $(DEVGUIDE_CONFIG)
	@$(DEVGUIDE_FINGERPRINT) > $(DEVGUIDE_RENDERER)
	@printf "$(BADGE_PASS) OK $(RESET) developer guide rendered to $(DEVGUIDE_OUT)\n"
	@printf "        it is committed: commit the regenerated files alongside your change\n"

# Fail if a developer-guide file:line cite does not hold the symbol it names (GH #430)
docs-devguide-cites-check:
	@# Not a freshness check: no renderer is involved, so it has no version-gap
	@# case. perl is already a hard prerequisite of unit-test. The rules and the
	@# declared out-of-scope sources are in the script's header.
	@perl test/lint-devguide-cites.pl

# Fail if the committed developer guide (or its SVGs) is stale vs its sources
docs-devguide-check:
	@# Two outputs, one gate: the SVGs under $(DEVGUIDE_SRC)/img are generated
	@# from the .dot sources and committed, and the rendered site under
	@# $(DEVGUIDE_OUT) is generated from the markdown AND those SVGs. Checking
	@# only the site would let a hand-edited SVG pass, since mkdocs copies it
	@# through unchanged.
	@if ! command -v mkdocs >/dev/null 2>&1 || ! command -v dot >/dev/null 2>&1; then \
	   printf "$(BADGE_FAIL) FAIL $(RESET) mkdocs or graphviz not installed; cannot verify the developer guide.\n"; \
	   printf "        A check that cannot run is not a pass: install them (CI does).\n"; exit 1; \
	 fi; \
	 tmp=$$(mktemp -d); \
	 rc=0; \
	 for d in $(DEVGUIDE_DOT); do \
	   dot -Tsvg "$$d" -o "$$tmp/$$(basename $$d .dot).svg" || rc=1; \
	 done; \
	 [ $$rc -ne 0 ] && printf "$(BADGE_FAIL) FAIL $(RESET) a developer-guide diagram does not render\n"; \
	 here=$$($(DEVGUIDE_FINGERPRINT)); \
	 there=$$(cat $(DEVGUIDE_RENDERER) 2>/dev/null); \
	 if [ $$rc -eq 0 ] && [ -z "$$there" ]; then \
	   printf "$(BADGE_FAIL) FAIL $(RESET) $(DEVGUIDE_RENDERER) is missing or empty\n"; \
	   printf "        Without it the fingerprint comparison below cannot hold and this\n"; \
	   printf "        check proves nothing.\n"; rc=1; \
	 fi; \
	 if [ $$rc -eq 0 ] && [ "$$here" != "$$there" ]; then \
	   printf "$(BADGE_FAIL) FAIL $(RESET) different mkdocs/material/graphviz than rendered the\n"; \
	   printf "        committed developer guide, so its freshness cannot be verified here\n"; \
	   printf "        (a byte-diff would report a version gap, not staleness). Use the\n"; \
	   printf "        reference platform (fedora:45), or rely on CI.\n"; \
	   printf "        here: $$(echo $$here | tr '\\n' ' ') / committed: $$(echo $$there | tr '\\n' ' ')\n"; rc=1; \
	 elif [ $$rc -eq 0 ]; then \
	   for d in $(DEVGUIDE_DOT); do \
	     b=$$(basename $$d .dot).svg; \
	     cmp -s "$$tmp/$$b" "$(DEVGUIDE_SRC)/img/$$b" \
	       || { printf "$(BADGE_FAIL) FAIL $(RESET) $(DEVGUIDE_SRC)/img/$$b is stale vs $$d\n"; rc=1; }; \
	   done; \
	   $(GUIDE_BUILD_ENV) mkdocs build --strict --config-file $(DEVGUIDE_CONFIG) --site-dir $$tmp/site >/dev/null 2>&1 \
	     || { printf "$(BADGE_FAIL) FAIL $(RESET) the developer guide does not build\n"; rc=1; }; \
	   if [ $$rc -eq 0 ]; then \
	     bash test/docs-tree-same.sh $$tmp/site $(DEVGUIDE_OUT) >/dev/null 2>&1 \
	       || { printf "$(BADGE_FAIL) FAIL $(RESET) $(DEVGUIDE_OUT) is stale vs $(DEVGUIDE_SRC)\n"; rc=1; }; \
	   fi; \
	 fi; \
	 rm -rf $$tmp; \
	 if [ $$rc -ne 0 ]; then printf "        if it is stale: run 'make docs-devguide' and commit the result\n"; \
	 else printf "$(BADGE_PASS) OK $(RESET) the rendered developer guide is up to date\n"; fi; \
	 exit $$rc

# Serve the rendered developer guide over HTTP so it can be read in a browser
read-devguide:
	@if [ ! -f $(DEVGUIDE_OUT)/index.html ]; then \
	   printf "$(BADGE_FAIL) FAIL $(RESET) $(DEVGUIDE_OUT) is not rendered yet.\n"; \
	   printf "        Run 'make docs-devguide' first.\n"; exit 1; \
	 fi
	python3 tools/serve-userguide.py --directory $(DEVGUIDE_OUT) --port $(GUIDE_PORT) --bind 127.0.0.1

# Show current version
version:
	@ver=$$(grep '^version:' version.yaml | awk '{print $$2}'); \
	 printf "$(BOLD)jnext $$ver$(RESET)\n"

# Bump patch version (x.y.Z → x.y.Z+1) — PUBLIC_RELEASE=y|n answers the public-release prompt
bump-patch:
	@if ! git diff --quiet || ! git diff --cached --quiet; then \
	   printf "$(BOLD)Error: uncommitted changes present. Commit or stash first.$(RESET)\n"; exit 1; \
	 fi
	@ver=$$(grep '^version:' version.yaml | awk '{print $$2}'); \
	 major=$$(echo $$ver | cut -d. -f1); \
	 minor=$$(echo $$ver | cut -d. -f2); \
	 patch=$$(echo $$ver | cut -d. -f3); \
	 patch=$$((patch + 1)); \
	 newver="$$major.$$minor.$$patch"; \
	 rel=""; \
	 if [ -n "$(PUBLIC_RELEASE)" ]; then ans="$(PUBLIC_RELEASE)"; \
	 elif [ -t 0 ]; then \
	   printf "Add v$$newver to releases.yaml (build a public GitHub Release)? [y/N] "; read ans || ans=n; \
	 else ans=n; fi; \
	 case "$$ans" in [yY]*) bash packaging/add-release.sh "v$$newver" && rel="releases.yaml" ;; *) : ;; esac && \
	 printf "version: $$newver\n" > version.yaml && \
	 bash packaging/sync-version.sh "$$newver" && \
	 git add version.yaml $$rel packaging/assets/io.github.zxjogv.jnext.metainfo.xml \
	         doc/user-guide doc/developer-guide && \
	 git commit -m "chore: bump version to $$newver" && git tag "v$$newver" && \
	 printf "$(BOLD)Bumped to $$newver and tagged v$$newver$(RESET)\n"

# Bump minor version (x.Y.z → x.Y+1.0) — PUBLIC_RELEASE=y|n answers the public-release prompt
bump-minor:
	@if ! git diff --quiet || ! git diff --cached --quiet; then \
	   printf "$(BOLD)Error: uncommitted changes present. Commit or stash first.$(RESET)\n"; exit 1; \
	 fi
	@ver=$$(grep '^version:' version.yaml | awk '{print $$2}'); \
	 major=$$(echo $$ver | cut -d. -f1); \
	 minor=$$(echo $$ver | cut -d. -f2); \
	 minor=$$((minor + 1)); \
	 newver="$$major.$$minor.0"; \
	 rel=""; \
	 if [ -n "$(PUBLIC_RELEASE)" ]; then ans="$(PUBLIC_RELEASE)"; \
	 elif [ -t 0 ]; then \
	   printf "Add v$$newver to releases.yaml (build a public GitHub Release)? [y/N] "; read ans || ans=n; \
	 else ans=n; fi; \
	 case "$$ans" in [yY]*) bash packaging/add-release.sh "v$$newver" && rel="releases.yaml" ;; *) : ;; esac && \
	 printf "version: $$newver\n" > version.yaml && \
	 bash packaging/sync-version.sh "$$newver" && \
	 git add version.yaml $$rel packaging/assets/io.github.zxjogv.jnext.metainfo.xml \
	         doc/user-guide doc/developer-guide && \
	 git commit -m "chore: bump version to $$newver" && git tag "v$$newver" && \
	 printf "$(BOLD)Bumped to $$newver and tagged v$$newver$(RESET)\n"

# Bump major version (X.y.z → X+1.0.0) — PUBLIC_RELEASE=y|n answers the public-release prompt
bump-major:
	@if ! git diff --quiet || ! git diff --cached --quiet; then \
	   printf "$(BOLD)Error: uncommitted changes present. Commit or stash first.$(RESET)\n"; exit 1; \
	 fi
	@ver=$$(grep '^version:' version.yaml | awk '{print $$2}'); \
	 major=$$(echo $$ver | cut -d. -f1); \
	 major=$$((major + 1)); \
	 newver="$$major.0.0"; \
	 rel=""; \
	 if [ -n "$(PUBLIC_RELEASE)" ]; then ans="$(PUBLIC_RELEASE)"; \
	 elif [ -t 0 ]; then \
	   printf "Add v$$newver to releases.yaml (build a public GitHub Release)? [y/N] "; read ans || ans=n; \
	 else ans=n; fi; \
	 case "$$ans" in [yY]*) bash packaging/add-release.sh "v$$newver" && rel="releases.yaml" ;; *) : ;; esac && \
	 printf "version: $$newver\n" > version.yaml && \
	 bash packaging/sync-version.sh "$$newver" && \
	 git add version.yaml $$rel packaging/assets/io.github.zxjogv.jnext.metainfo.xml \
	         doc/user-guide doc/developer-guide && \
	 git commit -m "chore: bump version to $$newver" && git tag "v$$newver" && \
	 printf "$(BOLD)Bumped to $$newver and tagged v$$newver$(RESET)\n"

# Alias: bump → bump-minor
bump: bump-minor

# Publish the latest release: push commits, then push ONLY the newest tag alone
publish-release:
	@if ! git diff --quiet || ! git diff --cached --quiet; then \
	   printf "$(BOLD)Error: uncommitted changes present. Commit or stash first.$(RESET)\n"; exit 1; \
	 fi
	@branch=$$(git rev-parse --abbrev-ref HEAD); \
	 tag=$$(git tag -l 'v*' | sort -V | tail -1); \
	 if [ -z "$$tag" ]; then printf "$(BOLD)Error: no v* tag found.$(RESET)\n"; exit 1; fi; \
	 public=no; \
	 tagre=$$(printf '%s' "$$tag" | sed 's/\./\\./g'); \
	 if grep -qE "^[[:space:]]*-[[:space:]]*$$tagre[[:space:]]*$$" releases.yaml; then public=yes; fi; \
	 if [ "$$public" = "yes" ] && ! grep -qE "^##[[:space:]]+$$tagre([[:space:]]|\()" ChangeLog; then \
	   printf "$(BOLD)Error:$(RESET) %s is a public release (listed in releases.yaml) but has no ChangeLog entry.\n" "$$tag"; \
	   printf "  Add a '## %s' section to ChangeLog first (differential since the previous public release — see doc/RELEASE-PROTOCOL.md).\n" "$$tag"; \
	   exit 1; \
	 fi; \
	 onorigin=no; \
	 if git ls-remote --tags origin "refs/tags/$$tag" 2>/dev/null | grep -q .; then onorigin=yes; fi; \
	 printf "$(BOLD)Publish plan:$(RESET)\n"; \
	 printf "  push commits : origin %s\n" "$$branch"; \
	 printf "  push tag     : %s (in releases.yaml: %s)\n" "$$tag" "$$public"; \
	 if [ "$$public" != "yes" ]; then \
	   printf "  $(BOLD)WARNING:$(RESET) %s is NOT in releases.yaml — the CI gate will build NO public GitHub Release.\n" "$$tag"; \
	 fi; \
	 if [ "$$onorigin" = "yes" ]; then \
	   printf "  $(BOLD)WARNING:$(RESET) %s already on origin — re-pushing sends no create event and will NOT re-trigger a Release.\n" "$$tag"; \
	 fi; \
	 if [ -t 0 ]; then printf "Proceed? [y/N] "; read ans || ans=n; else ans=n; fi; \
	 case "$$ans" in [yY]*) : ;; *) printf "Aborted.\n"; exit 1 ;; esac; \
	 git push origin "$$branch" && \
	 git push origin "refs/tags/$$tag" && \
	 printf "$(BOLD)Pushed %s + tag %s. Single-tag push triggers the GH Release gate.$(RESET)\n" "$$branch" "$$tag"

# ---------------------------------------------------------------------------
# Packaging (Task 67 follow-up). Each target wraps the packaging inputs under
# packaging/ and CMake's install()/CPack config (see packaging/README.md).
# Linux native targets (src/rpm/deb) are verified on the Fedora dev host;
# win/macos/flatpak guard-and-exit when their tooling/platform is absent.
# ---------------------------------------------------------------------------

# Build directories for these live at the top of this file with every other one
# (BUILD_DIR_RPM_RELEASE / _DEB_RELEASE / _WIN_RELEASE / _MAC_RELEASE).
#
# Wall-clock bound for every macOS packaging phase, so a hang fails fast and
# names the phase instead of blocking a CI job silently (runs 29857249811 /
# 29860430214 each had to be cancelled by hand after 16-21 minutes of no output).
# Absolute path: the cpack phase runs inside a subshell that cd's into the build
# directory, where a relative path stops resolving.
MACOS_BOUND := bash $(CURDIR)/packaging/macos/run-bounded.sh
# GH #494: the macOS the .dmg promises to run on (e.g. 15.0). Empty = the
# toolchain's default and no gate. Set, it goes to CMAKE_OSX_DEPLOYMENT_TARGET in
# both PGO trees (and into the bundle's LSMinimumSystemVersion), and
# verify-macos-dmg fails the build if any Mach-O in the .dmg needs a newer macOS.
MACOS_DEPLOYMENT_TARGET ?=

# Build source packages: v<ver>.tar.gz (rpm/deb source) + jnext-<ver>-src.zip (release); vendors submodules
package-src:
	@mkdir -p build/dist
	bash packaging/make-dist-tarball.sh build/dist

# Build an RPM package via CPack (Fedora/RHEL); needs rpmbuild
package-rpm:
	@# GH #297: the packaged binary is a PGO build (needs the SD image to train).
	$(call PGO_BUILD,$(BUILD_DIR_RPM_RELEASE),$(CMAKE) -S . -DCMAKE_BUILD_TYPE=Release -DENABLE_QT_UI=ON -DENABLE_TESTS=OFF -DJNEXT_WERROR=OFF)
	cd $(BUILD_DIR_RPM_RELEASE) && cpack -G RPM
	@# GH #572: the rpm's binary must be stripped (CPACK_STRIP_FILES).
	ver=$$(grep '^version:' version.yaml | awk '{print $$2}') && \
	 bash packaging/verify-stripped.sh $(BUILD_DIR_RPM_RELEASE)/jnext-$$ver-*.rpm
	@# GH #620: real description, SPDX licence, no shared directories owned.
	ver=$$(grep '^version:' version.yaml | awk '{print $$2}') && \
	 bash packaging/verify-linux-metadata.sh $(BUILD_DIR_RPM_RELEASE)/jnext-$$ver-*.rpm
	@printf "$(BOLD)RPM(s) produced:$(RESET)\n"; ls -1 $(BUILD_DIR_RPM_RELEASE)/*.rpm

# Provide SDL3 dev files on a distro that ships none (Ubuntu 24.04 LTS); no-op elsewhere
sdl3-vendor:
	bash packaging/build-sdl3.sh

# Build a DEB package via CPack (Debian/Ubuntu); dep autodetection is weak off-Debian
package-deb: sdl3-vendor
	@# GH #57: sdl3-vendor runs first, because Ubuntu 24.04 LTS has no libsdl3 at
	@# any version and is the one platform whose package must build SDL3 itself.
	@# It is a no-op on every distro that does ship SDL3 (and leaves no prefix),
	@# so the $$(...) below adds CMAKE_PREFIX_PATH only when there is something to
	@# add — keeping this target the SAME command locally and in CI, on both.
	@# GH #297: the packaged binary is a PGO build (needs the SD image to train).
	$(call PGO_BUILD,$(BUILD_DIR_DEB_RELEASE),$(CMAKE) -S . \
		-DCMAKE_BUILD_TYPE=Release -DENABLE_QT_UI=ON -DENABLE_TESTS=OFF -DJNEXT_WERROR=OFF \
		$$([ -d build/sdl3-vendor/prefix ] && echo "-DCMAKE_PREFIX_PATH=$(CURDIR)/build/sdl3-vendor/prefix -DJNEXT_SDL3_VENDORED=ON"))
	cd $(BUILD_DIR_DEB_RELEASE) && cpack -G DEB
	@# GH #572: the deb's binary must be stripped (CPACK_STRIP_FILES).
	ver=$$(grep '^version:' version.yaml | awk '{print $$2}') && \
	 bash packaging/verify-stripped.sh $(BUILD_DIR_DEB_RELEASE)/jnext_$${ver}_*.deb
	@# GH #620: the deb carries the real long description.
	ver=$$(grep '^version:' version.yaml | awk '{print $$2}') && \
	 bash packaging/verify-linux-metadata.sh $(BUILD_DIR_DEB_RELEASE)/jnext_$${ver}_*.deb
	@printf "$(BOLD)DEB(s) produced:$(RESET)\n"; ls -1 $(BUILD_DIR_DEB_RELEASE)/*.deb

# Build a Flatpak bundle from packaging/flatpak (needs flatpak-builder + the KDE runtime/SDK)
package-flatpak:
	@if ! command -v flatpak-builder >/dev/null 2>&1; then \
		printf "$(BADGE_FAIL) ERROR $(RESET) flatpak-builder not found.\n"; \
		printf "  Install it first, e.g.: $(BOLD)sudo dnf install flatpak-builder$(RESET)\n"; \
		printf "  (or 'sudo apt install flatpak-builder'), then re-run 'make package-flatpak'.\n"; \
		exit 1; \
	fi
	@# The manifest builds against org.kde.Sdk//6.10 and runs on org.kde.Platform//6.10.
	@# Pre-check both so a missing runtime is a clear "install this" message rather
	@# than a cryptic "org.kde.Sdk/x86_64/6.10 not installed" from deep inside
	@# flatpak-builder (which is what the user hit).
	@miss=""; \
	 flatpak info org.kde.Platform//6.10 >/dev/null 2>&1 || miss="$$miss org.kde.Platform//6.10"; \
	 flatpak info org.kde.Sdk//6.10      >/dev/null 2>&1 || miss="$$miss org.kde.Sdk//6.10"; \
	 if [ -n "$$miss" ]; then \
		printf "$(BADGE_FAIL) ERROR $(RESET) Flatpak runtime/SDK missing:$$miss\n"; \
		printf "  Install from Flathub, then re-run 'make package-flatpak':\n"; \
		printf "  $(BOLD)flatpak install flathub$$miss$(RESET)\n"; \
		printf "  (add the remote first if needed: flatpak remote-add --if-not-exists \\\\\n"; \
		printf "    flathub https://flathub.org/repo/flathub.flatpakrepo)\n"; \
		exit 1; \
	 fi
	@# Build into a local repo, then export a single-file .flatpak bundle so
	@# this target yields a shippable artifact like package-rpm/deb/win do.
	rm -rf $(BUILD_DIR_FPK_RELEASE) $(BUILD_DIR_FPK_RELEASE)-repo
	$(MAKE) flatpak-prefetch
	flatpak-builder --force-clean --user --repo=$(BUILD_DIR_FPK_RELEASE)-repo $(BUILD_DIR_FPK_RELEASE) \
		packaging/flatpak/io.github.zxjogv.jnext.yml
	@ver=$$(grep '^version:' version.yaml | awk '{print $$2}'); \
	 bundle="build/jnext-$$ver-x86_64.flatpak"; \
	 rm -f "$$bundle"; \
	 flatpak build-bundle $(BUILD_DIR_FPK_RELEASE)-repo "$$bundle" io.github.zxjogv.jnext; \
	 printf "$(BOLD)Flatpak bundle produced:$(RESET)\n"; ls -1 "$$bundle"
	@# GH #271 — the bundle is not shippable until it is proven to carry the
	@# permissions jnext cannot run without. Same shape as package-macos calling
	@# verify-macos-dmg: the gate is part of producing the artifact, not a
	@# separate thing someone has to remember to run.
	$(MAKE) verify-flatpak-permissions

# Fetch the Flatpak manifest's source zip into flatpak-builder's cache, retrying (GH #497)
flatpak-prefetch:
	@bash packaging/flatpak/prefetch-sources.sh

# Prove the built Flatpak bundle carries the permissions jnext needs (GH #271)
verify-flatpak-permissions:
	@# Reads the BUILT artifact, never the manifest: the bundle is installed into
	@# a throwaway FLATPAK_USER_DIR and its permissions are read back with
	@# `flatpak info --show-permissions` — the same answer a user's machine gives.
	@# See packaging/flatpak/verify-permissions.sh for why a grep of the YAML is
	@# not a substitute.
	@#
	@# BUNDLE=<path> overrides the default. The CI flatpak build passes it
	@# (.github/workflows/flatpak-build.yml), because that build goes through the
	@# upstream flatpak-builder action (a declared exception, see that file's
	@# header) and so lands the bundle under its own name rather than in build/.
	@#
	@# That is also why the not-found branch SEARCHES rather than globbing two
	@# known spots: the thing it has to diagnose is "the action put the bundle
	@# somewhere other than where BUNDLE says", and an answer of "not here" is
	@# no use for that. It says where the bundle actually is, or states plainly
	@# that none was produced at all — those are different failures. Bounded to
	@# 3 levels so it stays cheap in a tree with build/ and .flatpak-builder/
	@# in it.
	@set -e; \
	 bundle="$(BUNDLE)"; \
	 if [ -z "$$bundle" ]; then \
		ver=$$(grep '^version:' version.yaml | awk '{print $$2}'); \
		bundle="build/jnext-$$ver-x86_64.flatpak"; \
	 fi; \
	 if [ ! -f "$$bundle" ]; then \
		printf "$(BADGE_FAIL) ERROR $(RESET) no Flatpak bundle at $$bundle\n"; \
		printf "  Build one first: $(BOLD)make package-flatpak$(RESET)\n"; \
		printf "  (or point this target at an existing one: make verify-flatpak-permissions BUNDLE=path)\n"; \
		found=$$(find . -maxdepth 3 -type f -name '*.flatpak' 2>/dev/null | sort || true); \
		if [ -n "$$found" ]; then \
			printf "  .flatpak files that DO exist under $$(pwd):\n"; \
			printf "%s\n" "$$found" | sed -e 's|^|    |'; \
		else \
			printf "  No .flatpak file exists anywhere under $$(pwd) (searched 3 levels).\n"; \
		fi; \
		exit 1; \
	 fi; \
	 bash packaging/flatpak/verify-permissions.sh "$$bundle"

# Cross-compile + ZIP the Windows build (Fedora MinGW)
package-win: win-release
	@# win-release already bundled the DLLs into $(BUILD_DIR_WIN_RELEASE); we stage a
	@# cleanly-named top-level layout (exe + DLLs + plugin subdirs + qt.conf + docs,
	@# no CMake build junk) and zip that. Not CPack -G ZIP: CPack would apply the
	@# Unix /usr install prefix, giving a broken usr/bin/jnext.exe layout on Windows.
	@# Every step is `&&`-chained, and the structural check below mirrors the four
	@# sibling package-win* recipes (GH #148). Before that, this recipe alone ran
	@# bundle-dlls.sh `;`-terminated with nothing after it that read the bundle, so a
	@# failed bundle zipped the docs, printed "ZIP(s) produced:" and exited 0 — an
	@# artifact with no executable in it, published by release.yml. Required set:
	@# the exe, the Qt6 core DLL, Qt6Svg.dll (the toolbar icons' QSvgRenderer), the
	@# mandatory qwindows platform plugin (no GUI without it) and SDL3.dll, which
	@# jnext links directly since GH #57. SDL2.dll
	@# is NOT expected any more: it used to appear because fedora's mingw SDL2 was
	@# the sdl2-compat shim that LoadLibrary()s SDL3.dll at runtime.
	@ver=$$(grep '^version:' version.yaml | awk '{print $$2}') && \
	 name="jnext-$$ver-windows-x64" && \
	 stage="$(BUILD_DIR_WIN_RELEASE)/dist/$$name" && \
	 rm -rf "$(BUILD_DIR_WIN_RELEASE)/dist" && mkdir -p "$$stage" && \
	 bash packaging/windows/bundle-dlls.sh $(BUILD_DIR_WIN_RELEASE)/jnext.exe "$$stage" && \
	 cp $(BUILD_DIR_WIN_RELEASE)/jnext.com "$$stage"/ && \
	 for f in jnext.exe jnext.com Qt6Core.dll Qt6Svg.dll platforms/qwindows.dll SDL3.dll; do \
		if [ ! -f "$$stage/$$f" ]; then \
			printf "$(BADGE_FAIL) ERROR $(RESET) $$f missing from the Windows bundle.\n"; exit 1; \
		fi; \
	 done && \
	 find "$$stage" -type f \( -iname '*.exe' -o -iname '*.com' -o -iname '*.dll' \) \
		-exec x86_64-w64-mingw32-strip --strip-all {} + && \
	 bash packaging/verify-stripped.sh "$$stage" && \
	 cp LICENSE README.md ChangeLog USAGE.md data/48rom.map "$$stage"/ && \
	 cp -r doc/user-guide "$$stage"/user-guide && \
	 rm -f "$(BUILD_DIR_WIN_RELEASE)/$$name.zip" && \
	 ( cd "$(BUILD_DIR_WIN_RELEASE)/dist" && zip -rq "../$$name.zip" "$$name" ) && \
	 printf "$(BOLD)ZIP(s) produced:$(RESET)\n" && ls -1 $(BUILD_DIR_WIN_RELEASE)/*.zip

# Cross-compile + ZIP the SDL-only Windows build (Windows 8+ compatible; GH #108)
package-win-sdl: win-sdl-release
	@# Mirrors package-win. Extra structural checks: the SDL-only bundle must carry
	@# no Qt DLL/plugin (that would silently re-raise the OS floor to Windows 10)
	@# and must include SDL3.dll, which jnext links directly since GH #57 (SDL2.dll
	@# used to be here too, as fedora's sdl2-compat shim over SDL3).
	@ver=$$(grep '^version:' version.yaml | awk '{print $$2}') && \
	 name="jnext-$$ver-windows-x64-sdl" && \
	 stage="$(BUILD_DIR_WIN_SDL_RELEASE)/dist/$$name" && \
	 rm -rf "$(BUILD_DIR_WIN_SDL_RELEASE)/dist" && mkdir -p "$$stage" && \
	 bash packaging/windows/bundle-dlls.sh $(BUILD_DIR_WIN_SDL_RELEASE)/jnext.exe "$$stage" && \
	 cp $(BUILD_DIR_WIN_SDL_RELEASE)/jnext.com "$$stage"/ && \
	 if ls "$$stage"/Qt6*.dll >/dev/null 2>&1 || [ -d "$$stage/platforms" ]; then \
		printf "$(BADGE_FAIL) ERROR $(RESET) Qt files leaked into the SDL-only bundle.\n"; exit 1; \
	 fi && \
	 for f in jnext.exe jnext.com SDL3.dll; do \
		if [ ! -f "$$stage/$$f" ]; then \
			printf "$(BADGE_FAIL) ERROR $(RESET) $$f missing from the SDL-only bundle.\n"; exit 1; \
		fi; \
	 done && \
	 find "$$stage" -type f \( -iname '*.exe' -o -iname '*.com' -o -iname '*.dll' \) \
		-exec x86_64-w64-mingw32-strip --strip-all {} + && \
	 bash packaging/verify-stripped.sh "$$stage" && \
	 cp LICENSE README.md ChangeLog USAGE.md data/48rom.map "$$stage"/ && \
	 cp -r doc/user-guide "$$stage"/user-guide && \
	 rm -f "$(BUILD_DIR_WIN_SDL_RELEASE)/$$name.zip" && \
	 ( cd "$(BUILD_DIR_WIN_SDL_RELEASE)/dist" && zip -rq "../$$name.zip" "$$name" ) && \
	 printf "$(BOLD)ZIP(s) produced:$(RESET)\n" && ls -1 $(BUILD_DIR_WIN_SDL_RELEASE)/*.zip

# Cross-compile + ZIP the Qt5 full-GUI Windows build (Win7/8 legacy leg; GH #108 Phase A)
package-win-qt5: win-qt5-release
	@# Mirrors package-win. The ZIP is named -legacy (the audience) not -qt5 (the
	@# toolchain) — that is the published GitHub asset name, keep it in step with
	@# README.md. Structural checks: Qt5 core DLL + qwindows plugin must
	@# be present; NO Qt6 DLL may leak in (a mixed bundle would re-raise the OS
	@# floor to Windows 10 via Qt6Gui's d3d12 import).
	@ver=$$(grep '^version:' version.yaml | awk '{print $$2}') && \
	 name="jnext-$$ver-windows-x64-legacy" && \
	 stage="$(BUILD_DIR_WIN_QT5_RELEASE)/dist/$$name" && \
	 rm -rf "$(BUILD_DIR_WIN_QT5_RELEASE)/dist" && mkdir -p "$$stage" && \
	 bash packaging/windows/bundle-dlls.sh $(BUILD_DIR_WIN_QT5_RELEASE)/jnext.exe "$$stage" && \
	 cp $(BUILD_DIR_WIN_QT5_RELEASE)/jnext.com "$$stage"/ && \
	 if ls "$$stage"/Qt6*.dll >/dev/null 2>&1; then \
		printf "$(BADGE_FAIL) ERROR $(RESET) Qt6 DLLs leaked into the Qt5 bundle.\n"; exit 1; \
	 fi && \
	 for f in jnext.exe jnext.com Qt5Core.dll Qt5Svg.dll platforms/qwindows.dll SDL3.dll; do \
		if [ ! -f "$$stage/$$f" ]; then \
			printf "$(BADGE_FAIL) ERROR $(RESET) $$f missing from the Qt5 bundle.\n"; exit 1; \
		fi; \
	 done && \
	 find "$$stage" -type f \( -iname '*.exe' -o -iname '*.com' -o -iname '*.dll' \) \
		-exec x86_64-w64-mingw32-strip --strip-all {} + && \
	 bash packaging/verify-stripped.sh "$$stage" && \
	 cp LICENSE README.md ChangeLog USAGE.md data/48rom.map "$$stage"/ && \
	 cp -r doc/user-guide "$$stage"/user-guide && \
	 rm -f "$(BUILD_DIR_WIN_QT5_RELEASE)/$$name.zip" && \
	 ( cd "$(BUILD_DIR_WIN_QT5_RELEASE)/dist" && zip -rq "../$$name.zip" "$$name" ) && \
	 printf "$(BOLD)ZIP(s) produced:$(RESET)\n" && ls -1 $(BUILD_DIR_WIN_QT5_RELEASE)/*.zip

# Cross-compile + ZIP the Qt5 full-GUI 32-bit (i686) Windows build (Win7 32-bit leg; GH #108 Phase C)
package-win32-qt5: win32-qt5-release
	@# Mirrors package-win-qt5 exactly, including its structural checks (Qt5 core
	@# DLL + qwindows present, no Qt6 leak). PUBLISHED release artifact — the third
	@# Windows leg of the final lineup (x64-Qt6, x64-Qt5, i686-Qt5): see
	@# doc/design/WINDOWS-COMPAT-PLAN.md §7 Phase C. ZIP named -legacy, not -qt5
	@# (same reason as the x64 leg).
	@ver=$$(grep '^version:' version.yaml | awk '{print $$2}') && \
	 name="jnext-$$ver-windows-x86-legacy" && \
	 stage="$(BUILD_DIR_WIN32_QT5_RELEASE)/dist/$$name" && \
	 rm -rf "$(BUILD_DIR_WIN32_QT5_RELEASE)/dist" && mkdir -p "$$stage" && \
	 bash packaging/windows/bundle-dlls.sh $(BUILD_DIR_WIN32_QT5_RELEASE)/jnext.exe "$$stage" && \
	 cp $(BUILD_DIR_WIN32_QT5_RELEASE)/jnext.com "$$stage"/ && \
	 if ls "$$stage"/Qt6*.dll >/dev/null 2>&1; then \
		printf "$(BADGE_FAIL) ERROR $(RESET) Qt6 DLLs leaked into the Qt5 bundle.\n"; exit 1; \
	 fi && \
	 for f in jnext.exe jnext.com Qt5Core.dll Qt5Svg.dll platforms/qwindows.dll SDL3.dll; do \
		if [ ! -f "$$stage/$$f" ]; then \
			printf "$(BADGE_FAIL) ERROR $(RESET) $$f missing from the Qt5 bundle.\n"; exit 1; \
		fi; \
	 done && \
	 find "$$stage" -type f \( -iname '*.exe' -o -iname '*.com' -o -iname '*.dll' \) \
		-exec i686-w64-mingw32-strip --strip-all {} + && \
	 bash packaging/verify-stripped.sh "$$stage" && \
	 cp LICENSE README.md ChangeLog USAGE.md data/48rom.map "$$stage"/ && \
	 cp -r doc/user-guide "$$stage"/user-guide && \
	 rm -f "$(BUILD_DIR_WIN32_QT5_RELEASE)/$$name.zip" && \
	 ( cd "$(BUILD_DIR_WIN32_QT5_RELEASE)/dist" && zip -rq "../$$name.zip" "$$name" ) && \
	 printf "$(BOLD)ZIP(s) produced:$(RESET)\n" && ls -1 $(BUILD_DIR_WIN32_QT5_RELEASE)/*.zip

# Cross-compile + ZIP the SDL-only 32-bit (i686) Windows build — repo-internal (GH #108 Phase C)
package-win32-sdl: win32-sdl-release
	@# Mirrors package-win-sdl exactly, including its structural checks (no Qt leak,
	@# SDL3 present, SDL2 shim absent). Naming follows the x64 convention: -windows-x86-sdl.
	@# REPO-INTERNAL (owner decision 2026-07-26): not a published release artifact —
	@# the published 32-bit leg will be i686-Qt5 (WINDOWS-COMPAT-PLAN.md §7 Phase C).
	@# Exercised in CI by the package-win32-sdl row of `make package-test`.
	@ver=$$(grep '^version:' version.yaml | awk '{print $$2}') && \
	 name="jnext-$$ver-windows-x86-sdl" && \
	 stage="$(BUILD_DIR_WIN32_SDL_RELEASE)/dist/$$name" && \
	 rm -rf "$(BUILD_DIR_WIN32_SDL_RELEASE)/dist" && mkdir -p "$$stage" && \
	 bash packaging/windows/bundle-dlls.sh $(BUILD_DIR_WIN32_SDL_RELEASE)/jnext.exe "$$stage" && \
	 cp $(BUILD_DIR_WIN32_SDL_RELEASE)/jnext.com "$$stage"/ && \
	 if ls "$$stage"/Qt6*.dll >/dev/null 2>&1 || [ -d "$$stage/platforms" ]; then \
		printf "$(BADGE_FAIL) ERROR $(RESET) Qt files leaked into the SDL-only bundle.\n"; exit 1; \
	 fi && \
	 for f in jnext.exe jnext.com SDL3.dll; do \
		if [ ! -f "$$stage/$$f" ]; then \
			printf "$(BADGE_FAIL) ERROR $(RESET) $$f missing from the SDL-only bundle.\n"; exit 1; \
		fi; \
	 done && \
	 find "$$stage" -type f \( -iname '*.exe' -o -iname '*.com' -o -iname '*.dll' \) \
		-exec i686-w64-mingw32-strip --strip-all {} + && \
	 bash packaging/verify-stripped.sh "$$stage" && \
	 cp LICENSE README.md ChangeLog USAGE.md data/48rom.map "$$stage"/ && \
	 cp -r doc/user-guide "$$stage"/user-guide && \
	 rm -f "$(BUILD_DIR_WIN32_SDL_RELEASE)/$$name.zip" && \
	 ( cd "$(BUILD_DIR_WIN32_SDL_RELEASE)/dist" && zip -rq "../$$name.zip" "$$name" ) && \
	 printf "$(BOLD)ZIP(s) produced:$(RESET)\n" && ls -1 $(BUILD_DIR_WIN32_SDL_RELEASE)/*.zip

# Build a macOS .dmg via CPack DragNDrop (Darwin only)
package-macos:
	@# The whole recipe is one shell invocation so the non-Darwin early-exit
	@# actually stops it — a bare `exit 0` on its own recipe line would only end
	@# that line and make would still run the build+cpack lines that follow.
	@if [ "$$(uname -s)" != "Darwin" ]; then \
		printf "$(BADGE_SKIP) SKIP $(RESET) macOS packaging requires a Mac (or the GitHub Actions\n"; \
		printf "  macos-15 / macos-15-intel runners — see the macos and macos-intel jobs in .github/workflows/release.yml).\n"; \
		printf "  It cannot be produced on this $$(uname -s) host.\n"; \
		exit 0; \
	fi; \
	$(MACOS_BOUND) 3600 "PGO build: instrument, train, rebuild (mac-release; GH #297)" \
		env JOBS=$(JOBS) FUSE_CASES=$(FUSE_CASES) bash tools/pgo-build.sh $(BUILD_DIR_MAC_RELEASE) -- \
		$(CMAKE) -S . -DCMAKE_BUILD_TYPE=Release -DENABLE_QT_UI=ON -DENABLE_TESTS=OFF -DJNEXT_WERROR=OFF \
		-DMACOS_APP_BUNDLE=ON $(if $(MACOS_DEPLOYMENT_TARGET),-DCMAKE_OSX_DEPLOYMENT_TARGET=$(MACOS_DEPLOYMENT_TARGET)) && \
	( cd $(BUILD_DIR_MAC_RELEASE) && $(MACOS_BOUND) 900 "cpack -G DragNDrop" cpack -G DragNDrop ) && \
	$(MAKE) verify-macos-dmg

# Prove the shipped .dmg is self-contained: mount it and walk the .app with otool (Darwin only)
verify-macos-dmg:
	@# The staging install already runs verify-bundle.sh (see the APPLE branch in
	@# CMakeLists.txt), but that checks the tree cpack was ABOUT to package. This
	@# checks what actually shipped, read out of the disk image the user downloads —
	@# the artifact GH #46 was reported against. Cheap, and the only end-to-end
	@# statement we can make without a second Mac.
	@#
	@# `yes |` is load-bearing: CPACK_RESOURCE_FILE_LICENSE makes CPack embed a
	@# Software License Agreement in the .dmg, and hdiutil will not accept one
	@# non-interactively — it answers "hdiutil: attach canceled" and mounts nothing
	@# (run 29854836676). CPACK_DMG_SLA_USE_RESOURCE_FILE_LICENSE is also turned OFF
	@# so users are not prompted either; this keeps the check working regardless.
	@#
	@# There is deliberately NO launch smoke test here, and it is not an oversight.
	@# One was tried and REMOVED on evidence (runs 29859539303 / 29860430214 /
	@# 29863761709):
	@#
	@#   * It cannot prove the thing GH #46 is about. It would run on the machine
	@#     that BUILT the package, where Homebrew is present, so a missed dependency
	@#     would be silently satisfied. verify-bundle.sh proves self-containment
	@#     structurally, and it runs twice — once on the staged bundle and once on
	@#     the bundle inside the mounted .dmg.
	@#   * It hangs, in macOS, not in jnext. DYLD_PRINT_LIBRARIES showed dyld getting
	@#     as far as AppleParavirtGPUMetalIOGPUFamily and IOGPU — the GPU stack on a
	@#     headless paravirtualised CI VM — and then stopping dead. jnext writes its
	@#     version banner to stderr BEFORE parsing any argument (main.cpp), and no
	@#     banner ever appeared, so the process never reached main(): the block is
	@#     pre-main, in dyld/AMFI, and nothing in this repo can fix it. Launching the
	@#     same binary as a bare executable takes ~60ms in the Smoke test step.
	@#
	@# It was deleted rather than made non-fatal. A check that is allowed to fail
	@# silently is worse than no check: it reads as coverage and provides none.
	@if [ "$$(uname -s)" != "Darwin" ]; then \
		printf "$(BADGE_SKIP) SKIP $(RESET) verifying a .dmg requires a Mac (hdiutil/otool).\n"; \
		exit 0; \
	fi; \
	set -e; \
	dmg=$$(ls -1 $(BUILD_DIR_MAC_RELEASE)/*.dmg 2>/dev/null | head -1); \
	if [ -z "$$dmg" ]; then echo "error: no .dmg in $(BUILD_DIR_MAC_RELEASE)" >&2; exit 1; fi; \
	mnt=$$(mktemp -d); \
	trap 'hdiutil detach "$$mnt" -quiet -force >/dev/null 2>&1; rmdir "$$mnt" 2>/dev/null || true' EXIT; \
	yes | $(MACOS_BOUND) 120 "hdiutil attach" \
		hdiutil attach "$$dmg" -nobrowse -readonly -noverify -noautoopen -mountpoint "$$mnt" >/dev/null; \
	$(MACOS_BOUND) 300 "verify-bundle (mounted dmg)" \
		env JNEXT_MACOS_MIN="$(MACOS_DEPLOYMENT_TARGET)" \
		bash packaging/macos/verify-bundle.sh "$$mnt/jnext.app" </dev/null; \
	test -f "$$mnt/jnext.app/Contents/Resources/48rom.map" \
		|| { echo "error: the .dmg's jnext.app has no Contents/Resources/48rom.map" >&2; exit 1; }; \
	bash packaging/verify-stripped.sh "$$mnt/jnext.app"; \
	printf "$(BOLD)dmg verified:$(RESET) $$dmg\n"

# Self-test packaging-test.sh's failure path: a failing sub-test's log must surface inline (GH #80)
packaging-selftest:
	@bash test/packaging/packaging-selftest.sh

# Integration-test every package target (src/rpm/deb/win; Flatpak build is the flatpak CI job's) — a missing tool fails, macOS excluded
package-test: packaging-selftest
	bash test/packaging/packaging-test.sh

# Test tools/make-minimal-card (25 rows) against the cached distribution image and a synthetic zip - Linux only; needs mtools + sfdisk + python3
minimal-image-test: $(UNIT_TEST_BUILD_DEP) sdcard-image
	@bash test/minimal-card-test.sh

# Contract-test the packaging scripts + package-* recipes (no builds) — hermetic, ~4s
package-contract-test: web-package-test pages-site-test
	@bash test/packaging/packaging-test.sh --contracts-only
