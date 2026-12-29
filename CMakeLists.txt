cmake_minimum_required(VERSION 3.16)

# Static-library de-duplication is left to the linker's own platform setting
# (GH #416). jnext_core <-> jnext_debug is a deliberate cycle (see
# src/debug/CMakeLists.txt), so under the OLD behaviour of CMP0156 CMake repeats
# that group of archives on every link line: GNU ld needs the repeat, but Apple's
# linker resolves backward references itself and warns "ignoring duplicate
# libraries" about each copy. With NEW, CMake reads
# CMAKE_<LANG>_LINK_LIBRARIES_PROCESSING, which only the Apple linker module
# sets (ORDER=REVERSE DEDUPLICATION=ALL); GNU ld keeps the traditional repeats,
# so Linux and MinGW link lines are unchanged. CMP0179 keeps the FIRST
# occurrence when de-duplicating. Guarded: CMake < 3.29 has neither policy.
if(POLICY CMP0156)
    cmake_policy(SET CMP0156 NEW)
endif()
if(POLICY CMP0179)
    cmake_policy(SET CMP0179 NEW)
endif()

# Read version from version.yaml (single source of truth).
# Re-run CMake automatically when version.yaml changes so the generated
# build/generated/version.h (and JNEXT_VERSION_STRING baked into the binary)
# stay in sync with `make bump-*`.
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
    "${CMAKE_SOURCE_DIR}/version.yaml")
include(cmake/GenerateVersion.cmake)
project(jnext VERSION "${VER_MAJOR}.${VER_MINOR}.${VER_PATCH}" LANGUAGES C CXX)

# Fedora's %mingw64_cmake (mingw64-cmake) and %cmake (the rpm spec) pass these
# -D variables to every project; jnext uses none of them, and CMake then prints
# "Manually-specified variables were not used" on every configure (GH #416).
# Reading a variable marks it used. The list is exactly the macros' names, so a
# typo in one of jnext's own -D options is still reported.
foreach(_jnext_fedora_var INCLUDE_INSTALL_DIR SHARE_INSTALL_PREFIX SYSCONF_INSTALL_DIR
        LIB_INSTALL_DIR LIB_SUFFIX CMAKE_INSTALL_DO_STRIP CMAKE_Fortran_FLAGS_RELEASE
        CMAKE_VERBOSE_MAKEFILE)
    set(_jnext_fedora_unused "${${_jnext_fedora_var}}")
endforeach()
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# Build-type safety net (Task 27 T0). `cmake -B build` with no
# -DCMAKE_BUILD_TYPE used to yield an -O0 binary ~5x slower than Release —
# a trap for anyone measuring performance on build/jnext. Default to
# RelWithDebInfo: optimized (-O2) but still debuggable.
if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE RelWithDebInfo CACHE STRING "Build type" FORCE)
    message(STATUS "CMAKE_BUILD_TYPE not set — defaulting to RelWithDebInfo")
endif()

# Frame pointers on RelWithDebInfo ONLY (the dev/profiling build): needed
# for usable `perf record -g` call graphs (Task 27 P1). NOT on Release —
# measured at 5.8% cost there (independent review, 2026-07-15), an
# unacceptable permanent tax on the user-facing binary. Profiling the
# Release binary uses `perf record --call-graph dwarf` instead.
if(NOT MSVC)
    string(APPEND CMAKE_C_FLAGS_RELWITHDEBINFO   " -fno-omit-frame-pointer")
    string(APPEND CMAKE_CXX_FLAGS_RELWITHDEBINFO " -fno-omit-frame-pointer")
endif()

# LTO/IPO for the Release (gui-release) build ONLY (Task 27 B1). The
# per-subsystem static libs (18 with Qt + debugger, 15 SDL-only) mean every hot cross-TU
# call — CPU→Mmu::read, CPU→PortDispatch — is un-inlinable and
# un-devirtualisable at compile time.
# LTO lets the linker inline/devirtualise across those library boundaries.
# Release-only (CMAKE_INTERPROCEDURAL_OPTIMIZATION_RELEASE): RelWithDebInfo
# (the dev/profiling binary) and Debug stay LTO-free so dev iteration and
# `perf` call-graphs are unaffected. Guarded by check_ipo_supported() so a
# toolchain without working LTO configures and builds exactly as before.
#
# JNEXT_ENABLE_LTO lets a specific build opt out of LTO. It exists for the
# Flatpak build ONLY: the org.kde.Sdk GCC miscompiles the QApplication init
# path under whole-program LTO (SIGSEGV at GUI launch, inside the QApplication
# constructor — a null-sender screenAdded emission). This was bisected to the
# LTO *process* in that toolchain, not any single unit or transform (per-target
# LTO, -fno-devirtualize/-fno-ipa-icf, and -O2 all still crashed); only fully
# disabling LTO fixes it. The native host GCC does not miscompile, so every
# other build (native, DEB, RPM, gui-release, and the MinGW Windows builds,
# which are Release since GH #298) keeps LTO and its full perf. The
# option defaults ON and is flipped OFF solely in packaging/flatpak/*.yml.
# Full analysis + bisection record: doc/issues/FLATPAK-LTO-PROBLEMS.md.
option(JNEXT_ENABLE_LTO "Enable LTO/IPO for Release builds (Flatpak sets OFF; see comment)" ON)
include(CheckIPOSupported)
check_ipo_supported(RESULT JNEXT_IPO_SUPPORTED OUTPUT JNEXT_IPO_ERROR LANGUAGES C CXX)
if(JNEXT_IPO_SUPPORTED AND JNEXT_ENABLE_LTO)
    set(CMAKE_INTERPROCEDURAL_OPTIMIZATION_RELEASE ON)
    message(STATUS "IPO/LTO supported — enabled for Release builds only")
elseif(NOT JNEXT_ENABLE_LTO)
    message(STATUS "IPO/LTO disabled via JNEXT_ENABLE_LTO=OFF (Flatpak toolchain workaround)")
else()
    message(STATUS "IPO/LTO not supported by toolchain — skipping (${JNEXT_IPO_ERROR})")
endif()

# ccache — makes the mandatory `make clean` + full-rebuild discipline cheap.
# Reviewers rebuild the whole tree several times per review (revert a fix,
# rebuild, run the suite, restore, rebuild, run); with ccache the revert and
# restore builds are near-total cache hits. Guarded: a machine without ccache
# configures and builds exactly as before. Set USE_CCACHE=OFF to opt out.
option(USE_CCACHE "Use ccache as compiler launcher when available" ON)
# GH #547: make ccache entries independent of the worktree path (below). OFF for the rpm and deb
# packages, whose debuginfo and debugsource extraction expects the absolute build paths in the
# objects; a developer tree keeps it ON.
option(JNEXT_CCACHE_SHARE "Share ccache entries between worktrees (path-independent objects)" ON)
if(USE_CCACHE)
    find_program(CCACHE_PROGRAM ccache)
    if(CCACHE_PROGRAM)
        message(STATUS "ccache found (${CCACHE_PROGRAM}) — using it as compiler launcher")
        # GH #547: share objects between worktrees. CMake hands the compiler
        # absolute source and include paths, and ccache hashes them (and, with
        # -g, the working directory), so the same file compiled in two worktrees
        # was two cache entries and every new worktree built from nothing.
        # BASEDIR makes ccache hash paths under the source dir as relative,
        # NOHASHDIR drops the working directory from the hash, and the prefix
        # map makes the object itself name no worktree (debug info and
        # __FILE__), so a hit from another worktree is byte-equivalent. Set per
        # launch (cmake -E env), never in the user's ccache.conf: CI and the
        # remote host get it too.
        # Never in a PGO tree (JNEXT_PGO=GENERATE or USE): the instrumented compile goes through
        # ccache's preprocessed mode, which rewrites the paths under CCACHE_BASEDIR in the
        # line markers, while the profile-use compile is never cached and keeps them absolute;
        # gcc's per-function profile checksum includes the file name, so the profile then
        # "has changed" (-Werror=coverage-mismatch). Measured with a two-file reproduction.
        if(JNEXT_CCACHE_SHARE AND NOT JNEXT_PGO MATCHES "^(GENERATE|USE)$")
            set(JNEXT_CCACHE_LAUNCHER ${CMAKE_COMMAND} -E env
                "CCACHE_BASEDIR=${CMAKE_SOURCE_DIR}" CCACHE_NOHASHDIR=1 "${CCACHE_PROGRAM}")
            if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
                add_compile_options("$<$<COMPILE_LANGUAGE:C,CXX,OBJC,OBJCXX>:-ffile-prefix-map=${CMAKE_SOURCE_DIR}=.>")
            endif()
        else()
            set(JNEXT_CCACHE_LAUNCHER "${CCACHE_PROGRAM}")
        endif()
        set(CMAKE_C_COMPILER_LAUNCHER   ${JNEXT_CCACHE_LAUNCHER})
        set(CMAKE_CXX_COMPILER_LAUNCHER ${JNEXT_CCACHE_LAUNCHER})
    else()
        message(STATUS "ccache not found — compiling without a launcher")
    endif()
endif()

# Initialize git submodules (e.g. third_party/spdlog) if not already present
find_package(Git QUIET)
if(GIT_FOUND AND EXISTS "${CMAKE_SOURCE_DIR}/.git")
    option(GIT_SUBMODULE "Update submodules during build" ON)
    if(GIT_SUBMODULE)
        message(STATUS "Submodule update")
        execute_process(
            COMMAND ${GIT_EXECUTABLE} submodule update --init --recursive
            WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
            RESULT_VARIABLE GIT_SUBMOD_RESULT)
        if(NOT GIT_SUBMOD_RESULT EQUAL "0")
            # Fatal only when the failure left the submodule unusable (GH #152):
            # warning-then-continue always ended in "third_party/spdlog does not
            # contain a CMakeLists.txt file" 50 lines later, naming neither the
            # submodule nor the network. A failed init with the content already
            # in place is harmless, though — e.g. git's "dubious ownership"
            # refusal (exit 128) on a workspace owned by another uid, which is
            # why CI sets safe.directory (.github/workflows/ci.yml).
            if(EXISTS "${CMAKE_SOURCE_DIR}/third_party/spdlog/CMakeLists.txt")
                message(WARNING
                    "git submodule update failed (exit ${GIT_SUBMOD_RESULT}), but "
                    "third_party/spdlog is present — continuing with that checkout, "
                    "which may not be at the pinned revision.")
            else()
                message(FATAL_ERROR
                    "git submodule update --init --recursive failed (exit "
                    "${GIT_SUBMOD_RESULT}) and the third_party/spdlog submodule is "
                    "empty; jnext cannot build without it.\n"
                    "Usual cause: no network access, or a transient github.com failure.\n"
                    "Fix: run  git submodule update --init --recursive  in "
                    "${CMAKE_SOURCE_DIR}  and re-run the build.")
            endif()
        endif()
    endif()
endif()

option(ENABLE_TESTS    "Build unit tests"       ON)
option(ENABLE_DEBUGGER "Include Qt debugger UI" ON)
option(ENABLE_QT_UI    "Build Qt6 native UI"    OFF)
# GH #108 Phase A: build the GUI/debugger against Qt 5.15 instead of Qt 6 —
# the legacy-Windows (Win7/8) legs only; Qt6 remains the default everywhere.
option(JNEXT_FORCE_QT5 "Force the GUI/debugger onto Qt5 (legacy Windows legs)" OFF)
option(CYCLE_ACCURATE  "28 MHz cycle-accurate"  OFF)

# GH #214: the OS the build targets, recorded in the cache for
# test/run-unit-tests.sh (which reads it, like the two options above, out of
# CMakeCache.txt rather than being told). It follows CMAKE_SYSTEM_NAME, so a
# MinGW cross build on Linux says windows. INTERNAL: a user cannot override it.
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    set(_jnext_target_os linux)
elseif(CMAKE_SYSTEM_NAME STREQUAL "Darwin")
    set(_jnext_target_os macos)
elseif(CMAKE_SYSTEM_NAME STREQUAL "Windows")
    set(_jnext_target_os windows)
elseif(EMSCRIPTEN)
    set(_jnext_target_os emscripten)
else()
    string(TOLOWER "${CMAKE_SYSTEM_NAME}" _jnext_target_os)
endif()
set(JNEXT_TARGET_OS "${_jnext_target_os}" CACHE INTERNAL "Target OS (linux|macos|windows|emscripten) for the unit-test harness")
option(STATIC_BUILD    "Link statically (requires static SDL3/Qt6 builds)" OFF)
# macOS packaging only (`make package-macos`); see the APPLE block further down.
option(MACOS_APP_BUNDLE "Build a relocatable jnext.app bundle (macOS packaging)" OFF)

# Static build: prefer static libraries and link C++ runtime statically.
if(STATIC_BUILD)
    set(CMAKE_FIND_LIBRARY_SUFFIXES ".a" ${CMAKE_FIND_LIBRARY_SUFFIXES})
    set(BUILD_SHARED_LIBS OFF)
    if(NOT MSVC)
        set(CMAKE_EXE_LINKER_FLAGS "${CMAKE_EXE_LINKER_FLAGS} -static-libgcc -static-libstdc++")
    endif()
endif()

# Deliberate Windows API floor for the SDL-only (ENABLE_QT_UI=OFF) build:
# Windows 7 (0x0601). mingw-w64 headers default _WIN32_WINNT to 0x0A00
# (Windows 10), which would let jnext's own code silently grow Win10-only
# imports; pinning it makes any such use a compile error instead (GH #108).
# The Qt6 build inherits the header default — fedora's Qt6 DLLs have a hard
# Windows 10 floor anyway (d3d12.dll import in Qt6Gui), so pinning there
# would document a floor the bundled Qt cannot honour. The Qt5 leg
# (JNEXT_FORCE_QT5, GH #108 Phase A) targets Win7 like the SDL-only leg, so
# it gets the same pin — Qt 5.15's own minimum is Win7 SP1.
if(WIN32 AND (NOT ENABLE_QT_UI OR JNEXT_FORCE_QT5))
    add_compile_definitions(_WIN32_WINNT=0x0601 WINVER=0x0601)
endif()

# WebAssembly (Emscripten) build: the SDL-only core, run in a browser or under
# node (`make wasm-core`, toolchain from test/provision-emsdk.sh).
if(EMSCRIPTEN)
    if(ENABLE_QT_UI OR ENABLE_DEBUGGER)
        message(FATAL_ERROR "The Emscripten build is the SDL-only configuration: "
                            "configure with -DENABLE_QT_UI=OFF -DENABLE_DEBUGGER=OFF")
    endif()
    # Wasm exceptions in every TU and the link (before spdlog is added): without
    # them a caught throw aborts the module.
    add_compile_options(-fwasm-exceptions)
    add_link_options(-fwasm-exceptions)
    # The default 64 KB stack is below the 256 KB frame the frame gate allows,
    # and the default 16 MB memory is fixed.
    add_link_options(-sALLOW_MEMORY_GROWTH=1 -sSTACK_SIZE=2MB)
endif()
find_package(SDL3 REQUIRED)
# One resolved SDL3 target name for the whole tree (GH #57). SDL3's own
# SDL3Config.cmake always defines the SDL3::SDL3 alias, pointing at whichever
# of SDL3::SDL3-shared / SDL3::SDL3-static the installation actually ships, so
# the ordinary case needs no guard. STATIC_BUILD is the one case that must ask
# for a specific one: SDL3::SDL3 would resolve to the shared library whenever
# both are installed. Every subdirectory links ${JNEXT_SDL3_TARGET}, so the
# choice is made once, here, before the first add_subdirectory().
if(STATIC_BUILD AND TARGET SDL3::SDL3-static)
    set(JNEXT_SDL3_TARGET SDL3::SDL3-static)
else()
    set(JNEXT_SDL3_TARGET SDL3::SDL3)
endif()
if(EMSCRIPTEN)
    # The sysroot's default libpng.a is the Emscripten-SJLJ variant, which does
    # not link with Wasm exceptions; the port flags make emcc pick the variant
    # that matches the exception model.
    add_library(ZLIB::ZLIB INTERFACE IMPORTED)
    set_target_properties(ZLIB::ZLIB PROPERTIES
        INTERFACE_COMPILE_OPTIONS "-sUSE_ZLIB=1" INTERFACE_LINK_OPTIONS "-sUSE_ZLIB=1")
    add_library(PNG::PNG INTERFACE IMPORTED)
    set_target_properties(PNG::PNG PROPERTIES
        INTERFACE_COMPILE_OPTIONS "-sUSE_LIBPNG=1" INTERFACE_LINK_OPTIONS "-sUSE_LIBPNG=1")
else()
    find_package(ZLIB REQUIRED)
endif()
# curl/OpenSSL back the SD-card provisioner's download + SHA-256 on POSIX
# only. Windows uses OS-native WinHTTP + BCrypt instead (GH #108 Phase B:
# src/core/sdcard_provisioner_net_win.cpp), so the Windows packages ship no
# curl/OpenSSL DLLs — fedora's libcrypto-3 imports PathCchRemoveFileSpec
# (Windows 8+), which was the single import keeping the SDL-only bundle off
# Windows 7.
if(NOT WIN32 AND NOT EMSCRIPTEN)
    find_package(CURL REQUIRED)
    find_package(OpenSSL REQUIRED)
endif()

# spdlog — vendored as git submodule, header-only mode.
# An empty third_party/spdlog still reaches this line whenever the init block
# above did not run at all: no .git (GitHub's auto-generated source archives
# ship the empty gitlink — packaging/README.md "Submodule gotcha"), no git
# installed, or -DGIT_SUBMODULE=OFF. add_subdirectory's own error mentions
# neither submodules nor a remedy, so diagnose it here (GH #152).
if(NOT EXISTS "${CMAKE_SOURCE_DIR}/third_party/spdlog/CMakeLists.txt")
    message(FATAL_ERROR
        "third_party/spdlog is empty — jnext needs this git submodule to build.\n"
        "From a git checkout:   git submodule update --init --recursive\n"
        "From a source archive: use jnext-<version>-src.zip from the release page; "
        "GitHub's auto-generated source archives do not include submodule content.")
endif()
# spdlog's own knob (third_party/spdlog/CMakeLists.txt, option SPDLOG_SYSTEM_INCLUDES):
# its include dir becomes -isystem, so our -Wall -Wextra below never reports a
# line of spdlog/fmt, which reaches nearly every TU. It is an option() read when
# spdlog's CMakeLists runs, so it must be set BEFORE add_subdirectory (GH #418).
set(SPDLOG_SYSTEM_INCLUDES ON CACHE BOOL "" FORCE)
add_subdirectory(third_party/spdlog EXCLUDE_FROM_ALL)

# ZOT TZX/TAP player by antirez — MIT License.
add_subdirectory(third_party/zot EXCLUDE_FROM_ALL)

# GH #418: -Wall -Wextra on every first-party C++ target (and Objective-C++),
# -Werror too unless JNEXT_WERROR=OFF. The recipes that build with a distribution's
# own compiler (rpm, deb, Flatpak, macOS) pass OFF: a release must not fail on a
# warning a distro's newer compiler adds, which no gate of ours runs. The Windows
# zips and `make package-web` (the pinned emsdk) keep it ON: their toolchains are
# the ones the gate tests. add_compile_options() initialises the COMPILE_OPTIONS of every target
# created AFTER it, here and in every subdirectory added after it (src/*, tools/,
# test/, and jnext_web on the WebAssembly epic), so nobody lists targets. spdlog
# and zot_tzx are created above and never get it; the third-party C inside our
# own targets (fuse-z80, FatFs, the generated boot ROM) is C, which the generator
# expression leaves out. The warnings are COMPILE-time only, not on the link line:
# under LTO + PGO the flow-sensitive ones would depend on the trained profile.
# The self-check at the end of this file fails the configure if this block is
# moved or deleted.
option(JNEXT_WERROR "Treat compiler warnings as errors (packaging builds set OFF)" ON)
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    set(JNEXT_WARNINGS -Wall -Wextra)
    if(JNEXT_WERROR)
        list(APPEND JNEXT_WARNINGS -Werror)
    endif()
    add_compile_options("$<$<COMPILE_LANGUAGE:CXX,OBJCXX>:${JNEXT_WARNINGS}>")
endif()

# Every src/<subsystem>/CMakeLists.txt below collects its sources with
# file(GLOB_RECURSE ... CONFIGURE_DEPENDS "*.cpp"). CONFIGURE_DEPENDS is not
# decoration: without it a glob is evaluated ONCE, at configure time, so a
# newly added .cpp is invisible to an already-configured build dir until
# cmake happens to re-run. That shipped as a link failure when GH #252's
# src/peripheral/joy_uart_link.cpp arrived in a merge — `undefined reference
# to JoyUartLink::last_error()`, a symptom a long way from its cause. It used
# to be masked by accident: gui-release/sdl-release re-ran `cmake -B` on every
# invocation, which re-evaluated the globs as a side effect. GH #141 made them
# skip a redundant configure, removing that accidental protection (build/, via
# unit-test-build, never had it). CONFIGURE_DEPENDS makes the generator
# re-check the glob at BUILD time and reconfigure when the file set changes,
# which is the property the build actually depends on.
#
# Note this is a DIFFERENT mechanism from the CMAKE_CONFIGURE_DEPENDS
# directory property set on version.yaml at the top of this file: that one
# re-runs cmake when a KNOWN, NAMED file changes, and cannot express "the set
# of files matching a pattern changed".
#
# Cost: one directory re-check per glob per build. Measured by interleaved
# A/B (6 rounds, patch applied/reverted between each) on a warm no-op build:
# +0.002s gui-release, +0.011s sdl-release, +0.005s unit-test-build — single-
# digit milliseconds against no-op builds of 0.23s / 0.18s / 0.45s, and three
# orders of magnitude below the 7.5s / 5.9s reconfigure GH #141 removed. It
# does not meaningfully give back what #141 won.
#
# Globs deliberately left WITHOUT it: the five in third_party/spdlog (a git
# submodule — upstream's file, and a vendored tree whose file set never
# changes under us). src/esp01 and third_party/{zot,fatfs} do not glob at all;
# they list sources explicitly, because they are self-contained drop-in
# modules. Adding files is common in src/ and test/ and rare-to-never there,
# which is the whole of the difference.

# ...and CONFIGURE_DEPENDS has a second edge that the first one creates. Because
# the glob is re-evaluated at BUILD time, it runs at a moment when the build has
# already written its own generated sources to disk. In an IN-SOURCE build
# (cmake -S . -B .) the binary dir IS the source dir, so those generated files
# land inside the very directory being globbed and the glob matches them.
#
# That shipped red (GH: flatpak job, v1.0.12). AUTOMOC writes each moc_*.cpp
# into <target>_autogen/<hash>/ and then aggregates them by #include into
# <target>_autogen/mocs_compilation.cpp, which is the only one it adds as a
# target source. The glob added the aggregated members as translation units of
# their own, so every Q_OBJECT symbol was compiled twice:
#   multiple definition of `DebuggerWindow::staticMetaObject'
# Two passes are needed to see it: pass 1 creates the files after the glob has
# been checked, pass 2 finds them. flatpak-builder runs `ninja` then
# `ninja install`, so it always takes both.
#
# jnext's own build dirs (build/, build/gui-release, build/sdl-release) are all
# outside src/, which is why every other CI job stayed green. The flatpak jnext
# module has no `builddir: true` — the manifest's only module since GH #57
# deleted the from-source sdl2 one, which DID need it because SDL2's upstream
# CMakeLists refuses an in-tree build — so flatpak-builder's cmake-ninja
# default builds it in-source at /run/build/jnext. That is DELIBERATELY left
# alone, and the reason is the DIVISION between the two guards, not scarcity:
#
#   * cmake-configure-guard-selftest.sh phases 10-12 are the PRIMARY guard. They
#     are fast (~1s), deterministic, and run on every `make unit-test`, so the
#     regression is caught before review, let alone before CI.
#   * The flatpak job is the SECONDARY, end-to-end one, and it runs on every
#     push, not only on releases. It is the only place an in-source build of the
#     REAL project happens, against real Qt and real AUTOMOC — where the phase-10
#     fixture only reproduces moc's aggregate-include SHAPE with cmake -E.
#
# `builddir: true` would delete the second without replacing it, and it would
# have turned the job green while leaving the glob wrong for everyone else —
# in-source being a configuration a downstream packager may well use.
#
# The fix is to state what a SOURCE glob means: it matches sources, never the
# build's own output. Every first-party file(GLOB_RECURSE ...) below is followed
# by `list(FILTER <var> EXCLUDE REGEX "${JNEXT_GENERATED_DIR_REGEX}")`, and
# test/cmake-configure-guard-selftest.sh phases 10-12 pin both the mechanism and
# the fact that no glob is missing the filter.
#
# SCOPE, stated honestly: this excludes the two directory names CMake itself
# generates inside a target's binary dir — <target>_autogen/ (AUTOMOC/AUTOUIC/
# AUTORCC) and CMakeFiles/. It does NOT cover a hand-written add_custom_command
# that writes a matching source straight into CMAKE_CURRENT_BINARY_DIR; src/core
# does exactly that for nextboot_rom.c, which escapes only because the glob asks
# for *.cpp. Such a file is a deliberate act with an obvious home, unlike the
# autogen tree, which appears merely because a target has AUTOMOC on. It also
# cuts the other way: a HAND-WRITTEN source directory named <something>_autogen
# or CMakeFiles would be dropped from the build silently, with no warning. No
# tracked file matches today, and these are CMake's own reserved names, so the
# collision is a naming mistake rather than a trap — but it is name matching,
# not property matching. It has to be: the build-time re-glob is a raw
# filesystem diff that cannot consult the GENERATED property (AUTOMOC's outputs
# are not marked at glob time), and filtering on CMAKE_CURRENT_BINARY_DIR
# degenerates to a no-op in exactly the in-source case that needs it, because
# there the binary dir IS the source dir.
set(JNEXT_GENERATED_DIR_REGEX "(^|/)([^/]+_autogen|CMakeFiles)/"
    CACHE INTERNAL "Build-tree directories a source glob must never match")

# input and debug must come before core: emulator.h includes input/keyboard.h
# and debug/debug_state.h; jnext_core explicitly links jnext_input and jnext_debug.
# Task 21: jnext_profiler is linked by jnext_core (Emulator owns a Profiler),
# so the profiler target must exist before core's add_subdirectory. The
# profiler in turn includes memory/mmu.h, so jnext_memory must come first.
add_subdirectory(src/input)
add_subdirectory(src/debug)
add_subdirectory(src/memory)
add_subdirectory(src/profiler)
add_subdirectory(src/core)
add_subdirectory(src/cpu)
add_subdirectory(src/video)
add_subdirectory(src/audio)
add_subdirectory(src/port)
# The emulated ESP-01 is a SELF-CONTAINED module (GH #25 branch 3.5): it links
# nothing from jnext, so it can be added before anything else and dropped into
# another project unchanged. jnext_peripheral links it and owns the adapter.
add_subdirectory(src/esp01)

# The floppy controller, drive and disk image library. Self-contained: it links
# nothing of jnext and builds on its own too (test/upd765-standalone.sh).
# Its suites follow jnext's tests and -Werror switches and report their row IDs to the harness.
set(UPD765_WERROR ${JNEXT_WERROR})
set(UPD765_BUILD_TESTS ${ENABLE_TESTS})
set(UPD765_ROW_IDS_ENV JNEXT_TEST_ROW_IDS)
add_subdirectory(src/upd765)
# GH #287 — the debugger protocol servers' shared socket transport (arch §3.1,
# `jnext_remote`). Over esp01's public socket seam and the jnext_debug backend;
# no toolkit, so it is built in every configuration (arch §3.2).
# The browser build compiles it too: its page channel is a second EspListener
# (remote/pipe_transport.h); the socket listener is never referenced there.
add_subdirectory(src/remote)
# GH #26 — the debugger scripting language (arch §3.1, `jnext_script`): lexer,
# parser, load-time checks and the expression compiler library. Over the
# jnext_debug facade only; no toolkit, so built in every configuration (§3.2).
# The browser build compiles the LIBRARY (ZRCP compiles its conditions through it); the script
# HOST stays out and --script is refused there.
add_subdirectory(src/script)
add_subdirectory(src/peripheral)
add_subdirectory(src/platform)
add_subdirectory(src/save)
# The `.jns` JSON Schema generator (GH #27 S2). Built by an ordinary build, not
# EXCLUDE_FROM_ALL: `make schema-check` is a prerequisite of `make unit-test`,
# so it has to exist wherever the test tree does. It links jnext_save alone and
# costs about a second.
add_subdirectory(tools/gen-snapshot-schema)
# The minimal-card builder tool (GH #458); the browser build skips it.
add_subdirectory(tools/make-minimal-card)

# GH #108 Phase A — Qt major selection, decided ONCE here and consumed by
# src/gui and src/debugger (find_package(Qt${JNEXT_QT_MAJOR})) and the WIN32
# entry-point block below. Default is Qt6 whenever it is present:
#   - JNEXT_FORCE_QT5=ON  -> Qt5, unconditionally (legacy Windows legs);
#   - otherwise           -> find_package(QT NAMES Qt6 Qt5): Qt6 is listed
#     first so it always wins when installed; Qt5 is only ever picked as a
#     fallback on a host with no Qt6 at all.
if(ENABLE_QT_UI OR ENABLE_DEBUGGER)
    # Qt6's CMake macros warn, when cross-compiling for Windows, that no
    # host-runnable qtpaths exists "for deployment purposes" (Fedora's
    # mingw64-qt6-qtbase ships none). That only concerns Qt's deployment API
    # (qt_generate_deploy_app_script, windeployqt), which jnext does not use:
    # packaging/windows/bundle-dlls.sh bundles the DLLs. Qt's own switch.
    set(QT_NO_QTPATHS_DEPLOYMENT_WARNING ON)
    if(JNEXT_FORCE_QT5)
        set(JNEXT_QT_MAJOR 5)
    else()
        find_package(QT NAMES Qt6 Qt5 REQUIRED COMPONENTS Widgets)
        set(JNEXT_QT_MAJOR ${QT_VERSION_MAJOR})
    endif()
    message(STATUS "jnext GUI/debugger Qt major: ${JNEXT_QT_MAJOR}")
endif()

# The toolbar icon set, shared by both Qt libraries (src/toolbar_icons/).
if(ENABLE_QT_UI OR ENABLE_DEBUGGER)
    add_subdirectory(src/toolbar_icons)
endif()

if(ENABLE_QT_UI)
    add_subdirectory(src/gui)
endif()

if(ENABLE_DEBUGGER)
    add_subdirectory(src/debugger)
endif()

# The user guide's Qt screenshots, regenerated from the running product
# (`make docs-screenshots`). EXCLUDE_FROM_ALL inside — an ordinary build never
# compiles it. It needs BOTH frontends: the debugger panels and, since GH #275,
# the main window and the Preferences dialog, so it links jnext_debugger AND
# jnext_gui. `make docs-screenshots` builds through `unit-test-build`, which
# refuses to run unless build/ has both flags ON.
if(ENABLE_DEBUGGER AND ENABLE_QT_UI)
    add_subdirectory(tools/docshot)
endif()

# crtshot: a picture per CRT display effect; needs the Qt frontend and, to run, a GPU
# (tools/crtshot/crtshot.cpp). EXCLUDE_FROM_ALL inside.
if(ENABLE_QT_UI)
    add_subdirectory(tools/crtshot)
endif()

add_executable(jnext src/main.cpp)

# The Emscripten `jnext` is the node build (`make regression-wasm`, the WCORE
# rows): NODERAWFS gives it the host filesystem (the SD image, the PNG written
# to a host path) instead of a private MEMFS, and EXIT_RUNTIME flushes stdio and
# runs the static destructors at exit, as natively. The browser build is the
# separate jnext_web target below, whose options these per-target ones do not
# reach.
if(EMSCRIPTEN)
    target_link_options(jnext PRIVATE -sNODERAWFS=1 -sENVIRONMENT=node -sEXIT_RUNTIME=1)
endif()

# GH #308 -- stack-frame gate. No production function may need a frame over
# 256 KiB. jnext relies on MinGW's default 2 MB main-thread reserve on Windows
# (no linker stack override); the frame of main() once outgrew it, and the size
# depended on GCC's stack-slot sharing: the same July source gave a 2.36 MB
# frame on mingw and 1.18 MB on Linux, so only a check on the cross build sees
# that class. Spelling differs: GCC has -Werror=frame-larger-than=N, Clang
# rejects it and wants -Wframe-larger-than=N plus -Werror=frame-larger-than.
# Two halves: the compile options on jnext and every STATIC_LIBRARY under src/
# (derived, not listed), and the same flag on jnext's LINK line -- under LTO
# (-fno-fat-lto-objects) the compile-time check is blind and only the link
# sees the real frames. Test executables are excluded on purpose (fixtures
# hold Emulators on the stack, so on Windows they link with an 8 MB stack
# reserve instead -- see test/CMakeLists.txt; jnext itself keeps the default). Under Clang
# LTO (ThinLTO) BOTH halves are blind: a 300 KB frame compiled -flto links
# clean with the flag on the link line (measured with clang 22 on Linux; ld64
# untested). Only the GCC LTO link enforces.
if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
    set(JNEXT_FRAME_GATE -Werror=frame-larger-than=262144)
elseif(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
    set(JNEXT_FRAME_GATE -Wframe-larger-than=262144 -Werror=frame-larger-than)
endif()
if(JNEXT_FRAME_GATE)
    function(jnext_collect_src_libs dir out)
        set(libs)
        get_property(subdirs DIRECTORY ${dir} PROPERTY SUBDIRECTORIES)
        foreach(sub IN LISTS subdirs)
            # Literal prefix test: a regex built from the checkout path breaks
            # on + ( [ etc. and would silently drop every library.
            string(FIND "${sub}/" "${CMAKE_SOURCE_DIR}/src/" _p)
            if(_p EQUAL 0)
                get_property(tgts DIRECTORY ${sub} PROPERTY BUILDSYSTEM_TARGETS)
                foreach(t IN LISTS tgts)
                    get_target_property(ty ${t} TYPE)
                    if(ty STREQUAL "STATIC_LIBRARY")
                        list(APPEND libs ${t})
                    endif()
                endforeach()
            endif()
        endforeach()
        set(${out} ${libs} PARENT_SCOPE)
    endfunction()
    jnext_collect_src_libs(${CMAKE_SOURCE_DIR} JNEXT_SRC_LIBS)
    if(NOT "jnext_core" IN_LIST JNEXT_SRC_LIBS)
        message(FATAL_ERROR "frame gate: src/ library list not derived")
    endif()
    foreach(t IN LISTS JNEXT_SRC_LIBS)
        target_compile_options(${t} PRIVATE ${JNEXT_FRAME_GATE})
    endforeach()
    target_compile_options(jnext PRIVATE ${JNEXT_FRAME_GATE})
    target_link_options(jnext PRIVATE ${JNEXT_FRAME_GATE})
endif()

# Issue #43 — the CLI parse loop switches over cli::OptId with no `default:`
# arm, so an option added to cli::OPTIONS but never given a parser arm is a
# COMPILE ERROR here rather than a flag that silently parses to nothing. This
# is what couples the option table to the code that consumes it; the man page
# alignment (cli_options_test) is the other half.
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(jnext PRIVATE -Werror=switch)
endif()

# GCC emits a spurious -Wstringop-overflow inside the vendored fmt bundled in
# spdlog (fmt/bundled/format.h write2digits(): "writing 2 bytes into a region
# of size 0"). It is a known GCC/fmt false positive in third-party code we
# don't own. Because Release builds enable LTO/IPO (Task 27 B1), it surfaces at
# the LTO *link* step — not a per-TU compile — so it must be silenced on both
# the compile and link of the jnext target (GCC only). Our own code keeps the
# warning; only this third-party false positive is suppressed.
# The MinGW build (Fedora's %mingw64_cmake passes BUILD_SHARED_LIBS=ON) builds
# spdlog as libspdlog.dll, whose own LTO link instantiates the same fmt code
# (write_fixed -> write_significand -> write2digits) and warns the same way, so
# the spdlog target's link gets the same suppression (GH #416). For a static
# spdlog (Linux) link options on a static library are ignored: no effect.
if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
    target_compile_options(jnext PRIVATE -Wno-stringop-overflow)
    target_link_options(jnext PRIVATE -Wno-stringop-overflow)
    target_link_options(spdlog PRIVATE -Wno-stringop-overflow)
endif()

# Windows: embed the application icon and the activeCodePage=UTF-8 manifest
# (GH #62 — makes the narrow CRT decode jnext's UTF-8 paths) into jnext.exe via
# a resource script compiled by windres. jnext.rc references "jnext.ico" and
# "jnext.manifest" relative to the assets dir (added to the RC include path).
# No-op on other platforms.
if(WIN32)
    enable_language(RC)
    set_source_files_properties(${CMAKE_SOURCE_DIR}/packaging/assets/jnext.rc
        PROPERTIES INCLUDE_DIRECTORIES ${CMAKE_SOURCE_DIR}/packaging/assets)
    target_sources(jnext PRIVATE ${CMAKE_SOURCE_DIR}/packaging/assets/jnext.rc)
endif()

# macOS: build a real jnext.app bundle rather than a bare Mach-O executable
# (GH #46). A bare executable has nowhere to carry its dependencies, so the
# shipped binary kept absolute /opt/homebrew/... install names and aborted on
# any Mac without the exact same Homebrew formulae. The bundle gives a
# Contents/Frameworks to deploy into and an @executable_path to point at; the
# deployment itself happens at install time, further down.
#
# OFF by default, and set by `make package-macos` alone, because a bundle target
# moves the binary to build/<dir>/jnext.app/Contents/MacOS/jnext — which would
# hide it from regression.sh and every other harness that looks for
# build/gui-release/jnext. Only the shipped package needs to be relocatable; a
# developer's own Mac build keeps the plain executable and its Homebrew libs.
if(APPLE AND MACOS_APP_BUNDLE)
    # When the build names a deployment target (make package-macos passes
    # MACOS_DEPLOYMENT_TARGET), say so in the bundle: on an older macOS the Finder
    # then refuses with "requires macOS N or later" instead of the app dying in
    # dyld. Unset, no key is written (an empty <string/> would read as "any").
    # A plain DIRECTORY variable, not a target property: CMake's Info.plist
    # generation turns only its 8 named MACOSX_BUNDLE_* properties into variables,
    # then substitutes the template from the directory's variables. verify-bundle.sh
    # checks the key is really there when it is given a floor.
    if(CMAKE_OSX_DEPLOYMENT_TARGET)
        set(MACOSX_BUNDLE_MIN_SYSTEM_VERSION_ENTRY
            "<key>LSMinimumSystemVersion</key>\n\t<string>${CMAKE_OSX_DEPLOYMENT_TARGET}</string>")
    else()
        set(MACOSX_BUNDLE_MIN_SYSTEM_VERSION_ENTRY "")
    endif()
    set_target_properties(jnext PROPERTIES
        MACOSX_BUNDLE TRUE
        MACOSX_BUNDLE_BUNDLE_NAME "jnext"
        MACOSX_BUNDLE_GUI_IDENTIFIER "io.github.zxjogv.jnext"
        MACOSX_BUNDLE_BUNDLE_VERSION "${PROJECT_VERSION}"
        MACOSX_BUNDLE_SHORT_VERSION_STRING "${PROJECT_VERSION}"
        MACOSX_BUNDLE_ICON_FILE "jnext.icns"
        MACOSX_BUNDLE_COPYRIGHT "GPLv3"
        # CMake's default template plus the document types the Finder may
        # open with JNext (doc/design/MACOS-FINDER-OPEN.md).
        MACOSX_BUNDLE_INFO_PLIST "${CMAKE_SOURCE_DIR}/packaging/macos/Info.plist.in")
    # The icon must be INSIDE the bundle for MACOSX_BUNDLE_ICON_FILE to resolve.
    target_sources(jnext PRIVATE ${CMAKE_SOURCE_DIR}/packaging/assets/jnext.icns)
    set_source_files_properties(${CMAKE_SOURCE_DIR}/packaging/assets/jnext.icns
        PROPERTIES MACOSX_PACKAGE_LOCATION "Resources")
    # The 48K ROM symbol map (Map > Load MAP File > Simple Format), copied in at
    # build time so the install-time codesign seal covers it.
    target_sources(jnext PRIVATE ${CMAKE_SOURCE_DIR}/data/48rom.map)
    set_source_files_properties(${CMAKE_SOURCE_DIR}/data/48rom.map
        PROPERTIES MACOSX_PACKAGE_LOCATION "Resources")
    # Let the bundled dylibs in Contents/Frameworks be found at run time.
    set_target_properties(jnext PROPERTIES
        INSTALL_RPATH "@executable_path/../Frameworks"
        BUILD_WITH_INSTALL_RPATH FALSE)
endif()

target_link_libraries(jnext PRIVATE
    jnext_core jnext_cpu jnext_memory
    jnext_video jnext_audio jnext_port
    jnext_peripheral jnext_input
    jnext_platform jnext_save jnext_debug
    jnext_profiler
    ${JNEXT_SDL3_TARGET})
target_include_directories(jnext PRIVATE src "${CMAKE_BINARY_DIR}/generated")

# Browser frontend (E14): the same program with the requestAnimationFrame loop
# of src/platform/browser_frontend.cpp, linked beside the node `jnext` in the
# same tree (one compile of every library). The output names carry the version
# (jnext-<version>.js/.wasm) so a page never loads a stale build.
if(EMSCRIPTEN)
    add_executable(jnext_web src/main.cpp src/platform/browser_frontend.cpp
                   src/platform/web/web_controller.cpp src/platform/web/card_builder_web.cpp)
    set_target_properties(jnext_web PROPERTIES OUTPUT_NAME "jnext-${PROJECT_VERSION}")
    target_compile_definitions(jnext_web PRIVATE JNEXT_BROWSER=1)
    target_link_libraries(jnext_web PRIVATE
        jnext_core jnext_cpu jnext_memory
        jnext_video jnext_audio jnext_port
        jnext_peripheral jnext_input
        jnext_platform jnext_save jnext_debug
        jnext_profiler
        ${JNEXT_SDL3_TARGET})
    target_include_directories(jnext_web PRIVATE src "${CMAKE_BINARY_DIR}/generated")
    target_link_options(jnext_web PRIVATE
        -sENVIRONMENT=web -sMODULARIZE=1 -sEXPORT_NAME=createJnextModule
        -sINVOKE_RUN=0 -sEXIT_RUNTIME=0
        -sEXPORTED_RUNTIME_METHODS=FS,ENV,callMain,IDBFS,UTF8ToString,stringToNewUTF8,HEAPU8
        -sEXPORTED_FUNCTIONS=_main,_malloc,_free
        -lidbfs.js
        # The JavaScript API (GH #465), appended after the emulator's own code, in this
        # order: the image helpers, the touch keyboard, then jnext.mount() (which calls them).
        # SHELL: keeps each flag with its file (CMake de-duplicates a repeated bare option).
        "SHELL:--extern-post-js ${CMAKE_SOURCE_DIR}/web/jnext-image.js"
        "SHELL:--extern-post-js ${CMAKE_SOURCE_DIR}/web/jnext-touch-keyboard.js"
        "SHELL:--extern-post-js ${CMAKE_BINARY_DIR}/web/jnext_api.js")
    # The attribution link mount() adds to every player (GH #563) shows the application icon,
    # inlined from the packaging SVG as a string the API turns into SVG DOM, so there is one source and no extra file.
    file(READ "${CMAKE_SOURCE_DIR}/packaging/assets/io.github.zxjogv.jnext.svg" JNEXT_ICON_SVG)
    string(REPLACE "\n" "" JNEXT_ICON_SVG "${JNEXT_ICON_SVG}")
    string(REPLACE " style=\"paint-order:stroke\"" " paint-order=\"stroke\"" JNEXT_ICON_SVG "${JNEXT_ICON_SVG}")
    string(REPLACE "\"" "'" JNEXT_ICON_SVG "${JNEXT_ICON_SVG}")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
        "${CMAKE_SOURCE_DIR}/packaging/assets/io.github.zxjogv.jnext.svg")
    configure_file(web/jnext_api.js.in "${CMAKE_BINARY_DIR}/web/jnext_api.js" @ONLY)
    set_property(TARGET jnext_web APPEND PROPERTY LINK_DEPENDS
        "${CMAKE_SOURCE_DIR}/web/jnext-image.js" "${CMAKE_SOURCE_DIR}/web/jnext-touch-keyboard.js"
        "${CMAKE_BINARY_DIR}/web/jnext_api.js")
    # The example pages, beside the .js/.wasm they load.
    foreach(page plain itch-host itch-game widget)
        configure_file(web/examples/${page}.html.in "${CMAKE_BINARY_DIR}/${page}.html" @ONLY)
    endforeach()
    # The ready-made widget, which loads jnext-<ver>.js from beside itself.
    configure_file(web/jnext-widget.js.in "${CMAKE_BINARY_DIR}/jnext-widget.js" @ONLY)
    if(JNEXT_FRAME_GATE)
        target_compile_options(jnext_web PRIVATE ${JNEXT_FRAME_GATE})
        target_link_options(jnext_web PRIVATE ${JNEXT_FRAME_GATE})
    endif()
    if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(jnext_web PRIVATE -Werror=switch)
    endif()
endif()

# Force a non-executable stack — general hardening; jnext never needs an
# executable stack. (Historically this also silenced a GNU ld warning about
# the objcopy'd nextboot.rom blob lacking a .note.GNU-stack marker; the ROM is
# now a normal compiled C object that carries the marker, so the flag is pure
# hardening today.)
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    target_link_options(jnext PRIVATE -Wl,-z,noexecstack)
endif()

# Windows main-thread stack reserve: MinGW's default 2 MB, on purpose (GH #308).
# The frame gate above keeps it sufficient.
if(WIN32)
    # Link as a GUI-subsystem binary so a double-click launch from Explorer
    # opens no console window. CLI/headless stdout/stderr still work when the
    # exe is run from an existing console: main() calls
    # AttachConsole(ATTACH_PARENT_PROCESS) and reopens the stdio streams onto it
    # (win_attach_parent_console(), src/platform/win_console.cpp). Qt6::EntryPointPrivate
    # (linked below) supplies the WinMain -> main() bridge the GUI subsystem needs.
    target_link_options(jnext PRIVATE -Wl,--subsystem,windows)
    # GUI-subsystem startup calls WinMain(). The Qt build bridges via
    # Qt6::EntryPointPrivate / Qt5::WinMain (linked below). The SDL-only build
    # gets its bridge from SDL3's <SDL3/SDL_main.h>, which src/main.cpp
    # includes for exactly this configuration — SDL3 ships no libSDL3main
    # (SDL_main.h is a single-header library), so there is nothing to link
    # here any more. A hand-rolled WinMain -> main() bridge would still be
    # WRONG: SDL_main.h renames main.cpp's main() to SDL_main(), so a bare
    # `main` reference resolves to the MinGW CRT's own GUI-startup main(),
    # which calls WinMain again — an infinite startup loop (GH #108).

    # jnext.com: a console-subsystem launcher that runs jnext.exe and waits, so
    # `jnext` typed at a cmd prompt holds the prompt until it exits
    # (src/platform/win_console_launcher.c). Standalone: no project libraries,
    # no PGO/LTO involvement; static so it imports only KERNEL32 and msvcrt.
    add_executable(jnext_console_launcher src/platform/win_console_launcher.c)
    set_target_properties(jnext_console_launcher PROPERTIES
        OUTPUT_NAME jnext SUFFIX ".com")
    target_link_options(jnext_console_launcher PRIVATE -static)
endif()

if(ENABLE_QT_UI)
    target_link_libraries(jnext PRIVATE jnext_gui)
    target_compile_definitions(jnext PRIVATE ENABLE_QT_UI)
    # On Windows (MinGW cross-build) the Qt6 CRT startup calls WinMain() rather
    # than main(); Qt6::EntryPointPrivate supplies the WinMain -> main() bridge.
    # Without it the link fails with "undefined reference to WinMain". jnext.exe
    # is linked as a GUI-subsystem binary (see the --subsystem,windows option
    # above); --headless/--version stdout/stderr still reach a parent console via
    # win_attach_parent_console(). Windows-only (a no-op on the Linux build).
    if(WIN32)
        if(JNEXT_QT_MAJOR EQUAL 5)
            # Qt5 (GH #108 Phase A): qt5main's WinMain -> qMain() bridge
            # (fedora ships it as libqt5main.a in mingw64-qt5-qtbase).
            # Unlike Qt6::EntryPointPrivate, fedora's Qt5::WinMain target
            # carries NO interface compile definitions and no link-order
            # helper, so both are replicated here:
            #  - QT_NEEDS_QMAIN makes qwindowdefs.h rename main.cpp's main()
            #    to qMain() (which libqt5main.a's WinMain calls). It lands
            #    AFTER SDL.h's main=SDL_main in the TU, so it wins — the
            #    same include-order mechanics the Qt6 build relies on.
            #  - linking mingw32 BEFORE Qt5::WinMain pulls crtexewin.o (whose
            #    fallback main() references WinMain) while libqt5main.a is
            #    still ahead on the line — Qt6 does the identical trick via
            #    its EntryPointMinGW32 helper target; without it the archive
            #    member is never pulled and the link dies with
            #    "undefined reference to WinMain".
            find_package(Qt5 REQUIRED COMPONENTS Core)
            target_compile_definitions(jnext PRIVATE QT_NEEDS_QMAIN)
            target_link_libraries(jnext PRIVATE mingw32 Qt5::WinMain)
        else()
            find_package(Qt6 REQUIRED COMPONENTS Core)   # provides the entry point
            target_link_libraries(jnext PRIVATE Qt6::EntryPointPrivate)
        endif()
    endif()
endif()

if(ENABLE_DEBUGGER)
    target_link_libraries(jnext PRIVATE jnext_debugger)
    target_compile_definitions(jnext PRIVATE ENABLE_DEBUGGER)
endif()

if(ENABLE_TESTS)
    enable_testing()
    add_subdirectory(test)
else()
    # GH #297 — the FUSE Z80 opcode suite built against THIS tree's CPU core,
    # so a release tree (the PGO one above all) can be checked with the
    # compiler and profile it ships with: `make fuse-pgo`, and the Flatpak
    # build. EXCLUDE_FROM_ALL: an ordinary build never compiles it.
    add_executable(fuse_z80_test EXCLUDE_FROM_ALL test/fuse/fuse_z80_test.cpp)
    target_link_libraries(fuse_z80_test PRIVATE jnext_cpu)
    target_include_directories(fuse_z80_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
endif()

# GH #297 — profile-guided optimisation (`make gui-release`). Last of the
# target definitions on purpose: it walks jnext's link graph and every
# executable target in the tree.
include(cmake/JnextPgo.cmake)
jnext_apply_pgo(jnext)

# --- Packaging (Task 67) ------------------------------------------------
# install() rules + CPack config. Additive only: does not affect
# `make gui-release` / `make unit-test` / plain `cmake --build`.
include(GNUInstallDirs)

# Licence texts of the third-party code in every binary (packaging/licenses.list),
# installed under <dest>/licenses by every package layout; the vendored SDL3 of
# the Ubuntu .deb adds its own (build-sdl3.sh puts it in the prefix).
function(jnext_install_licenses dest)
    # "." + "/licenses" would make DESTINATION "./licenses", which CMP0177 (CMake 3.31+) warns about.
    if("${dest}" STREQUAL ".")
        set(_dir "licenses")
    else()
        set(_dir "${dest}/licenses")
    endif()
    file(STRINGS "${CMAKE_SOURCE_DIR}/packaging/licenses.list" _lic REGEX "^[^#].*\\|")
    foreach(_e IN LISTS _lic)
        string(REPLACE "|" ";" _p "${_e}")
        list(GET _p 0 _name)
        list(GET _p 1 _src)
        install(FILES "${CMAKE_SOURCE_DIR}/${_src}" DESTINATION "${_dir}" RENAME "${_name}")
    endforeach()
    if(JNEXT_SDL3_VENDORED)
        install(FILES "${CMAKE_PREFIX_PATH}/share/licenses/SDL3-LICENSE.txt"
            DESTINATION "${_dir}" RENAME sdl3.txt)
    endif()
endfunction()

# macdeployqt lives next to qmake in the Qt installation, which is not on PATH
# for a Homebrew qt@6. Resolve it from the imported Qt6::qmake target so the
# lookup follows CMAKE_PREFIX_PATH rather than a hard-coded brew path.
# Left empty (not fatal) when Qt is off — the install-time check below is what
# turns that into a loud failure, and only for a build that is actually packaged.
# NOTE the JNEXT_ prefix: Qt6Core's own macros run
# `find_program(MACDEPLOYQT_EXECUTABLE ...)` for their deploy-script support, and
# that runs first (via find_package(Qt6 ... Widgets) in src/gui, src/debugger).
# A cache variable already populated is never re-searched, so an unprefixed name
# would silently be Qt's result and this lookup would be dead code.
if(APPLE AND MACOS_APP_BUNDLE AND ENABLE_QT_UI)
    find_package(Qt6 REQUIRED COMPONENTS Core)
    get_target_property(_qt_qmake_location Qt6::qmake IMPORTED_LOCATION)
    get_filename_component(_qt_bin_dir "${_qt_qmake_location}" DIRECTORY)
    find_program(JNEXT_MACDEPLOYQT macdeployqt HINTS "${_qt_bin_dir}")
endif()
# find_program leaves JNEXT_MACDEPLOYQT-NOTFOUND behind when it fails, and
# that string is truthy once interpolated into the install script below — it
# would be run as a command name. Normalise a failed lookup to empty here, where
# CMake's if() still understands -NOTFOUND.
if(NOT JNEXT_MACDEPLOYQT)
    set(JNEXT_MACDEPLOYQT "")
endif()

if(APPLE AND MACOS_APP_BUNDLE)

# macOS ships a single relocatable jnext.app at the root of the .dmg (GH #46),
# not an FHS tree — hence the separate branch. The freedesktop .desktop /
# metainfo / hicolor icon files below are meaningless on macOS (the bundle's
# Info.plist and Contents/Resources/jnext.icns do that job) and are not shipped.
install(TARGETS jnext BUNDLE DESTINATION .)
install(FILES LICENSE README.md ChangeLog USAGE.md DESTINATION .)
jnext_install_licenses(.)
install(DIRECTORY doc/user-guide DESTINATION .)

# Deploy the dependency closure INTO the bundle and prove it worked.
#
# Without this the installed binary keeps the absolute /opt/homebrew/... install
# names it linked against, and aborts on any Mac lacking those exact formulae —
# the GH #46 report ("Library not loaded: .../libpng16.16.dylib"). macdeployqt
# copies the Qt frameworks, the Cocoa platform plugin and the non-Qt dylibs into
# Contents/Frameworks and rewrites the install names to @executable_path.
#
# verify-bundle.sh is not belt-and-braces: it is the actual gate. macdeployqt's
# coverage of non-Qt dependencies cannot be checked on the Linux dev host, so
# the install FAILS LOUDLY if any dependency still points outside the bundle,
# rather than producing another .dmg that only runs on the machine that built it.
#
# macdeployqt's EXIT STATUS IS USELESS: its main() ends in an unconditional
# `return 0`, and its LogError() is a qDebug() wrapper that sets no error state.
# Observed live (run 29852867578): it printed ERROR: Cannot resolve rpath
# "@rpath/QtPdf..." and exited 0 — and an unresolvable framework is silently
# dropped from its copy worklist, leaving the plugin that needed it in the
# bundle, unusable.
#
# Deliberately NOT handled by grepping its output for "ERROR:". That would gate
# the build on the wording of a tool's log lines, and would fail on exactly the
# cases prune-broken-plugins.sh is designed to resolve. The state of the BUNDLE
# is checked instead: every reference must resolve to a file that is present
# (verify-bundle.sh), and anything unusable is removed first. That holds no
# matter what macdeployqt prints or returns.
install(CODE "
    set(_app \"\${CMAKE_INSTALL_PREFIX}/jnext.app\")
    # Strip the executable (GH #572; cpack sets CMAKE_INSTALL_DO_STRIP through
    # CPACK_STRIP_FILES). Done here, before macdeployqt and codesign, so the
    # signature below covers the stripped file whatever CMake's own install
    # rules do with a MACOSX_BUNDLE target.
    if(CMAKE_INSTALL_DO_STRIP)
        execute_process(
            COMMAND \"${CMAKE_STRIP}\" \"\${_app}/Contents/MacOS/jnext\"
            TIMEOUT 300
            RESULT_VARIABLE _rc)
        if(NOT _rc EQUAL 0)
            message(FATAL_ERROR \"strip failed or timed out (result: \${_rc})\")
        endif()
    endif()
    if(NOT \"${JNEXT_MACDEPLOYQT}\" STREQUAL \"\")
        message(STATUS \"Deploying dependencies into \${_app}\")
        execute_process(
            COMMAND \"${JNEXT_MACDEPLOYQT}\" \"\${_app}\" -always-overwrite
            TIMEOUT 900
            RESULT_VARIABLE _rc
            OUTPUT_VARIABLE _out
            ERROR_VARIABLE _err)
        message(STATUS \"\${_out}\${_err}\")
        if(NOT _rc EQUAL 0)
            message(FATAL_ERROR \"macdeployqt failed or timed out (result: \${_rc})\")
        endif()
        # Re-sign. Every install_name_tool rewrite macdeployqt just performed
        # INVALIDATES the code signature of the file it touched, and on Apple
        # Silicon the kernel refuses to map an invalidly-signed page — the app is
        # killed at launch. This is Qt's own QTBUG-138019; their CMake deploy API
        # was fixed by always passing -codesign=, which raw macdeployqt does not.
        # Ad-hoc identity (-) is enough to make the signature VALID, which is what
        # loading requires; it is not notarisation and does not pretend to be.
        # Remove plugins macdeployqt copied but could not complete. On a
        # split Homebrew Qt it cannot resolve some plugins' own frameworks
        # (QtSvg, QtPdf, QtVirtualKeyboard) and ships them unusable; jnext
        # needs none of those plugins. (QtSvg itself it does need, for the
        # toolbar icons, but as a direct dependency of the executable, which
        # macdeployqt deploys and verify-bundle.sh checks like any other.) Runs BEFORE signing so the signature covers the
        # final contents.
        execute_process(
            COMMAND bash \"${CMAKE_SOURCE_DIR}/packaging/macos/prune-broken-plugins.sh\" \"\${_app}\"
            TIMEOUT 300
            RESULT_VARIABLE _rc)
        if(NOT _rc EQUAL 0)
            message(FATAL_ERROR \"prune-broken-plugins failed or timed out (result: \${_rc}) — see above\")
        endif()

        # Copy in anything the bundle references but does not contain.
        # macdeployqt missed libsharpyuv on run 29856062806 while copying the
        # three libwebp libraries that load it. Runs after pruning (fewer files
        # to complete) and before signing (the signature must cover the result).
        execute_process(
            COMMAND bash \"${CMAKE_SOURCE_DIR}/packaging/macos/complete-closure.sh\" \"\${_app}\"
            TIMEOUT 300
            RESULT_VARIABLE _rc)
        if(NOT _rc EQUAL 0)
            message(FATAL_ERROR \"complete-closure failed or timed out (result: \${_rc})\")
        endif()

        # Licence texts of the Homebrew libraries now in the bundle, next to the
        # project ones (jnext_install_licenses(.) installs those at the image root).
        execute_process(
            COMMAND bash \"${CMAKE_SOURCE_DIR}/packaging/macos/bundle-licenses.sh\" \"\${_app}\" \"\${CMAKE_INSTALL_PREFIX}/licenses\"
            TIMEOUT 300
            RESULT_VARIABLE _rc)
        if(NOT _rc EQUAL 0)
            message(FATAL_ERROR \"bundle-licenses failed or timed out (result: \${_rc}) — see above\")
        endif()

        # NOTE (GH #57): there used to be a bundle-dlopen-deps.sh step here,
        # copying in libSDL3 because Homebrew's `sdl2` was sdl2-compat and
        # dlopen()ed it by leaf name — invisible to every dependency walk, so
        # the shipped .app aborted at launch (GH #46). jnext links SDL3
        # DIRECTLY now, so libSDL3 is an ordinary LC_LOAD_DYLIB entry that
        # macdeployqt and complete-closure.sh find like any other library.
        # The script, its contract test and verify-bundle.sh's matching rule
        # were all deleted with the bug class, not disabled.

        message(STATUS \"Ad-hoc signing \${_app}\")
        execute_process(
            COMMAND codesign --force --deep --sign - \"\${_app}\"
            TIMEOUT 600
            RESULT_VARIABLE _rc)
        if(NOT _rc EQUAL 0)
            message(FATAL_ERROR \"codesign failed or timed out (result: \${_rc})\")
        endif()
    else()
        message(WARNING \"macdeployqt not found — the bundle will not be self-contained\")
    endif()
    execute_process(
        COMMAND bash \"${CMAKE_SOURCE_DIR}/packaging/macos/verify-bundle.sh\" \"\${_app}\"
        TIMEOUT 300
        RESULT_VARIABLE _rc)
    if(NOT _rc EQUAL 0)
        message(FATAL_ERROR
            \"jnext.app is not self-contained, or the check timed out (result: \${_rc}) — see above. \"
            \"A macOS package build needs -DENABLE_QT_UI=ON and macdeployqt on PATH.\")
    endif()
")

else()

install(TARGETS jnext RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})

install(FILES packaging/assets/io.github.zxjogv.jnext.desktop
    DESTINATION ${CMAKE_INSTALL_DATADIR}/applications)
install(FILES packaging/assets/io.github.zxjogv.jnext.metainfo.xml
    DESTINATION ${CMAKE_INSTALL_DATADIR}/metainfo)
install(FILES packaging/assets/io.github.zxjogv.jnext.svg
    DESTINATION ${CMAKE_INSTALL_DATADIR}/icons/hicolor/scalable/apps)
if(EXISTS "${CMAKE_SOURCE_DIR}/packaging/assets/io.github.zxjogv.jnext.png")
    # 512x512 raster icon (the scalable SVG above covers every other size).
    install(FILES packaging/assets/io.github.zxjogv.jnext.png
        DESTINATION ${CMAKE_INSTALL_DATADIR}/icons/hicolor/512x512/apps)
endif()

install(FILES LICENSE README.md ChangeLog USAGE.md
    DESTINATION ${CMAKE_INSTALL_DOCDIR})
jnext_install_licenses(${CMAKE_INSTALL_DOCDIR})

# The 48K ROM symbol map: load it with Map > Load MAP File > Simple Format.
install(FILES data/48rom.map
    DESTINATION ${CMAKE_INSTALL_DATADIR}/jnext)

# User guide. Committed pre-rendered (from src/doc/user-guide via
# `make docs-userguide`), so installing needs no doc toolchain — same rationale
# as the man page below. Ships the whole rendered tree so the guide can be
# opened straight off disk: <docdir>/user-guide/index.html. mkdocs is
# configured with use_directory_urls: false precisely so those links resolve
# under file:// without a web server.
install(DIRECTORY doc/user-guide
    DESTINATION ${CMAKE_INSTALL_DOCDIR})

# Man page. Committed pre-generated (from doc/man/jnext.1.md via `make docs`),
# so installing needs no doc toolchain. The packaging formats compress it
# themselves (rpm brp-compress, dh_compress), hence the jnext.1* globs in
# their file lists.
install(FILES doc/man/jnext.1
    DESTINATION ${CMAKE_INSTALL_MANDIR}/man1)

endif()  # APPLE AND MACOS_APP_BUNDLE

# CPack: source-agnostic TGZ/DEB/RPM package generation (`cpack -G <gen>`
# from the build dir). Runtime deps below are the direct link-time
# libraries (see packaging/README.md for how they were derived); the
# rest of each binary's shared-lib closure is picked up by the
# native dpkg-shlibdeps / rpm auto-requires generators.
set(CPACK_PACKAGE_NAME "jnext")
set(CPACK_PACKAGE_VERSION "${PROJECT_VERSION}")
set(CPACK_PACKAGE_VENDOR "ZXjogv")
set(CPACK_PACKAGE_CONTACT "zx@jogv.es")
set(CPACK_PACKAGE_DESCRIPTION_SUMMARY "Real-time ZX Spectrum Next emulator with an integrated debugger")
# Long description of the rpm (%description) and the deb (GH #620): without it
# CPack ships its generic placeholder text. Same paragraph as the native spec.
set(CPACK_PACKAGE_DESCRIPTION_FILE "${CMAKE_SOURCE_DIR}/packaging/assets/description.txt")
set(CPACK_PACKAGE_HOMEPAGE_URL "https://github.com/jorgegv/jnext")
set(CPACK_RESOURCE_FILE_LICENSE "${CMAKE_SOURCE_DIR}/LICENSE")
# Ship stripped binaries (GH #572): cpack installs with CMAKE_INSTALL_DO_STRIP
# set, so the rpm and deb carry no symbol table. The macOS bundle's executable
# is stripped by its install(CODE) step above, before it is signed.
# packaging/verify-stripped.sh checks every package the package-* recipes build.
set(CPACK_STRIP_FILES ON)
if(APPLE AND MACOS_APP_BUNDLE)
    # A .dmg is a drag-and-drop volume, not a filesystem root: the bundle and
    # the docs sit at the top level. The /usr prefix used by the Linux packages
    # would bury jnext.app under usr/ inside the disk image (GH #46 — what the
    # reporter dragged to /Applications was that buried bare binary).
    set(CPACK_PACKAGING_INSTALL_PREFIX "/")
    # jnext-<version>-macos-arm64.dmg / -macos-x64.dmg. CPack's default name
    # ("-Darwin") is the same for both architectures, which would collide in the
    # release assets and tell an Intel user nothing (GH #494).
    if(CMAKE_SYSTEM_PROCESSOR STREQUAL "arm64")
        set(CPACK_SYSTEM_NAME "macos-arm64")
    elseif(CMAKE_SYSTEM_PROCESSOR STREQUAL "x86_64")
        set(CPACK_SYSTEM_NAME "macos-x64")
    else()
        message(FATAL_ERROR "macOS package: unsupported CMAKE_SYSTEM_PROCESSOR '${CMAKE_SYSTEM_PROCESSOR}' (expected arm64 or x86_64)")
    endif()
else()
    set(CPACK_PACKAGING_INSTALL_PREFIX "/usr")
endif()
set(CPACK_GENERATOR "TGZ")

set(CPACK_DEBIAN_PACKAGE_MAINTAINER "ZXjogv <zx@jogv.es>")
set(CPACK_DEBIAN_PACKAGE_SECTION "games")
set(CPACK_DEBIAN_PACKAGE_SHLIBDEPS ON)
# GH #57 — the vendored-SDL3 .deb (Ubuntu 24.04 LTS, which has no libsdl3 at
# any version; see packaging/build-sdl3.sh) links SDL3 STATICALLY, so
# dpkg-shlibdeps sees no SDL package to depend on. That is the point — it is
# what makes the package installable at all — but it loses something the old
# SDL2 .deb got for free: `libsdl2-2.0-0` Depends on libasound2t64 and
# libpulse0, so an audio backend was always present. SDL dlopen()s those by
# soname, so nothing in the binary declares them and the package would have
# installed onto a machine with no audio library at all and simply been silent.
# Measured, not assumed: libqt6gui6t64's own Depends closure covers the X11
# and EGL side but NOT libasound/libpulse/libpipewire.
#
# DEPENDS, not Recommends (owner decision, GH #57 review). Recommends was the
# first answer and it is wrong here, for a reason that was reproduced in a
# container rather than argued: `dpkg -i jnext.deb` followed by
# `apt-get install -f` honours Depends but NOT Recommends, leaves zero audio
# backends installed, and jnext then runs silently mute with nothing but a log
# line to say why. `dpkg -i` is what most "download the .deb" instructions
# tell people to use.
#
# The usual argument for keeping a dependency soft — do not burden a minimal
# or headless install — does not apply: this package already hard-Depends on
# the whole Qt6 GUI stack, so no such install exists to protect.
#
# Alternatives (|), not a conjunction: any ONE of the three backends is enough
# for SDL to produce sound, and requiring all three would drag PulseAudio onto
# a PipeWire desktop and vice versa. apt satisfies the first already-installed
# alternative, and installs the leftmost only when none is present.
#
# Only set for the vendored build — the distro-SDL3 legs get all of this
# transitively through libsdl3-0.
# (Deliberately NOT adding an ffmpeg entry here as well: the CPack .deb has
# never carried one — only the hand-written packaging/debian/control does —
# and changing that is a separate decision from this one.)
if(JNEXT_SDL3_VENDORED)
    set(CPACK_DEBIAN_PACKAGE_DEPENDS "libpipewire-0.3-0 | libpulse0 | libasound2t64")
endif()
# Name the .deb the Debian way: <name>_<version>-<release>_<arch>.deb
# (DEB-DEFAULT), instead of CPack's default "jnext-<version>-Linux.deb".
set(CPACK_DEBIAN_FILE_NAME "DEB-DEFAULT")

# SPDX id, the metainfo's <project_license> (GH #620): GNOME Software shows a
# licence libappstream does not know ("GPLv3") as "Special License".
set(CPACK_RPM_PACKAGE_LICENSE "GPL-3.0-or-later")
# Shared directories the rpm must not own (GH #620): CPack's default omit list
# stops at /usr/share, so it listed these, owned by filesystem and
# hicolor-icon-theme. Checked by packaging/verify-linux-metadata.sh.
set(CPACK_RPM_EXCLUDE_FROM_AUTO_FILELIST_ADDITION
    /usr/share/applications
    /usr/share/icons
    /usr/share/icons/hicolor
    /usr/share/icons/hicolor/512x512
    /usr/share/icons/hicolor/512x512/apps
    /usr/share/icons/hicolor/scalable
    /usr/share/icons/hicolor/scalable/apps
    /usr/share/man
    /usr/share/man/man1
    /usr/share/metainfo)
# The owner of the hicolor directories the icons install into (the native spec
# requires it too); additive to the auto-generated Requires.
set(CPACK_RPM_PACKAGE_REQUIRES "hicolor-icon-theme")
set(CPACK_RPM_PACKAGE_GROUP "Amusements/Emulators")
set(CPACK_RPM_PACKAGE_AUTOREQ ON)
# Name the .rpm the RPM way: <name>-<version>-<release>.<arch>.rpm
# (RPM-DEFAULT), instead of CPack's default "jnext-<version>-Linux.rpm".
set(CPACK_RPM_FILE_NAME "RPM-DEFAULT")
# Release "1%{?dist}": rpmbuild expands the builder's dist tag, so a Fedora 45
# build is jnext-<version>-1.fc45.x86_64.rpm and a Fedora 44 one ...-1.fc44...;
# release.yml builds one per supported Fedora and both ship side by side.
set(CPACK_RPM_PACKAGE_RELEASE_DIST ON)

# macOS: icon for the .app/.dmg produced by the Bundle/DragNDrop generators.
# Unverified on this Linux dev host (macOS packaging is CI/Mac-only).
set(CPACK_BUNDLE_NAME "jnext")
set(CPACK_BUNDLE_ICON "${CMAKE_SOURCE_DIR}/packaging/assets/jnext.icns")
set(CPACK_DMG_VOLUME_NAME "jnext")
# Do NOT embed the licence as a click-through Software License Agreement.
# CPack turns CPACK_RESOURCE_FILE_LICENSE into one for the DragNDrop generator,
# and an SLA makes the image un-mountable without a human: `hdiutil attach`
# answers "attach canceled" and mounts nothing (run 29854836676), which broke
# our own verification. It is also a poor first impression for a GPL app — the
# full LICENSE ships inside the .dmg where anyone can read it.
set(CPACK_DMG_SLA_USE_RESOURCE_FILE_LICENSE OFF)

include(CPack)

# GH #418 self-check, in the spirit of the frame gate's FATAL_ERROR: the warning
# block must have reached the first-party targets and must NOT have reached the
# third-party ones created above it. A future add_subdirectory(third_party/x)
# below the block, or the block moved or deleted, fails here rather than
# silently changing what a build reports.
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    foreach(_t jnext_core jnext fuse_z80_test)
        if(TARGET ${_t})
            get_target_property(_o ${_t} COMPILE_OPTIONS)
            string(FIND "${_o}" "-Wextra" _pos)
            if(_pos EQUAL -1)
                message(FATAL_ERROR "GH #418: target ${_t} lacks -Wextra: the warning block in CMakeLists.txt no longer precedes it.")
            endif()
        endif()
    endforeach()
    foreach(_t spdlog zot_tzx)
        if(TARGET ${_t})
            get_target_property(_o ${_t} COMPILE_OPTIONS)
            string(FIND "${_o}" "-Wextra" _pos)
            if(NOT _pos EQUAL -1)
                message(FATAL_ERROR "GH #418: third-party target ${_t} got -Wextra: the warning block moved above its add_subdirectory().")
            endif()
        endif()
    endforeach()
endif()
