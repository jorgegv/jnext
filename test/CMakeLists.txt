# GH #214: the suites' fixtures hold Emulator objects on the stack. Linux gives
# a main thread 8 MB; MinGW's default reserve is 2 MB, under which eleven suites
# die with a stack overflow. Test executables only: add_link_options here is
# scoped to this directory, so jnext.exe keeps the default reserve (and the
# GH #308 frame gate that depends on it).
if(WIN32)
    add_link_options(-Wl,--stack,8388608)
endif()

# GH #547: `make test-affected` (test/test-affected.pl) needs to know which object files each
# suite's link really pulled out of the static archives (link.d only names the archive, and
# most suites list libjnext_video.a). GNU ld's map has that list ("Archive member included"),
# so each suite links with a map next to its executable. Native Linux trees with GNU ld
# only; a suite without a map is selected on the archive's whole membership (never fewer).
if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND NOT CMAKE_CROSSCOMPILING AND CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
    add_link_options("-Wl,-Map=${CMAKE_CURRENT_BINARY_DIR}/$<TARGET_PROPERTY:NAME>.map")
endif()

# WebAssembly (`make wasm-core`): the test executables run under node and read
# host files and the host environment (HOME, TMPDIR) through NODERAWFS; jnext.js
# itself keeps the default environment and its in-memory filesystem.
if(EMSCRIPTEN)
    add_link_options(-sNODERAWFS=1 -sENVIRONMENT=node)
    # 8 MB stack as the Windows tree has (fixtures hold Emulators on the stack),
    # and an overflow check: a release wasm has no guard, so an overflow would
    # silently overwrite static data. EXIT_RUNTIME runs static destructors and
    # atexit and flushes stdio at exit, as a native process does. These come
    # after the top-level -sSTACK_SIZE and win; jnext keeps its own.
    add_link_options(-sSTACK_SIZE=8MB -sSTACK_OVERFLOW_CHECK=2 -sEXIT_RUNTIME=1)
    # -O1 at link time: the objects stay -O3, but the final wasm-opt -O3 pass is skipped.
    # Measured on the heavy suites: a link of 25-127 s becomes 1 s, and rewind_test and
    # tap_loader_test run as fast (172 s and 201 s at -O3, 170 s and 188 s at -O1). The
    # shipped -O3 link of jnext is what the browser test covers; the unit suites test
    # the code, not the optimiser.
    add_link_options(-O1)
    # Keep the function names in a name section, so test/wasm-function-size.pl (the
    # `make wasm-function-size-check` guard) can name an oversized function. It adds
    # that section only: the code section is byte-identical with and without it.
    add_link_options(--profiling-funcs)
endif()

# GH #416: a compiler warning in a test is a test defect (it hid which side of
# a row failed, truncated a failure message, narrowed a constant by accident),
# so the test executables are built with -Werror (GNU and Clang, incl. MinGW
# gcc). Directory-scoped like the link option above. -Wall -Wextra come from the
# root CMakeLists.txt (GH #418); this adds -Werror for every language (the root
# block's -Werror covers C++ only), so the two C probes below fail on a warning
# too, and the whole thing is under JNEXT_WERROR. Production .cpp files compiled
# straight into a test (wav_loader, sdl_input, quit_signal) are covered too.
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    add_compile_options("$<$<COMPILE_LANGUAGE:C>:-Wall;-Wextra>")
    if(JNEXT_WERROR)
        add_compile_options(-Werror)
    endif()
endif()

# FUSE Z80 opcode test runner (standalone, no GoogleTest required)
add_executable(fuse_z80_test fuse/fuse_z80_test.cpp)
target_link_libraries(fuse_z80_test PRIVATE jnext_cpu)
target_include_directories(fuse_z80_test PRIVATE ${CMAKE_SOURCE_DIR}/src)

# Stage FUSE test data; configure_file() registers each source as a
# configure-time dep so edits re-copy on next build (file(COPY) doesn't).
# CONFIGURE_DEPENDS closes the other half of that same staleness story: the
# configure_file() deps catch an EDIT to a matched file, but only re-checking
# the glob at build time catches the SET changing (a data file added, removed
# or renamed), which would otherwise leave a stale copy staged in build/.
#
# It buys LESS here than on the src/ globs, and the difference is worth being
# precise about: fuse_z80_test.cpp opens tests.in / tests.expected by
# hardcoded name, never by enumerating the directory, so an added file is not
# data the suite would have read anyway. What this protects is the STAGED SET
# in build/ — a renamed or removed fixture leaving its stale copy behind. Kept
# because that is a real (if rare) silent-staleness path and the cost is a
# stat of a 3-entry directory, not because the src/ argument carries over.
file(GLOB FUSE_TEST_DATA CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/fuse/tests.*")
foreach(_src ${FUSE_TEST_DATA})
    get_filename_component(_fname ${_src} NAME)
    configure_file(${_src} ${CMAKE_CURRENT_BINARY_DIR}/fuse/${_fname} COPYONLY)
endforeach()

# Register as CTest target
add_test(NAME fuse_z80_tests COMMAND fuse_z80_test ${CMAKE_CURRENT_BINARY_DIR}/fuse)

# GH #367 - the Disassembly PC-line hint (taken / not taken, the memory operand's value). Pure
# Z80 semantics: the oracles are UM0080, the FUSE event data (read here by a reader of its own)
# and Z80Cpu executed once per swept instruction. Links jnext_debug + jnext_cpu only, so it runs in
# every configuration (SDL-only, Windows, WebAssembly) like the FUSE suite.
add_executable(disasm_hint_test debug/disasm_hint_test.cpp)
target_link_libraries(disasm_hint_test PRIVATE jnext_debug jnext_cpu)
target_include_directories(disasm_hint_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME disasm_hint_tests COMMAND disasm_hint_test ${CMAKE_CURRENT_BINARY_DIR}/fuse)

# GH #516 - step_successors(): the addresses a step drops temporary breakpoints on. Pure; Z80Cpu is
# the oracle. Links jnext_debug + jnext_cpu only, so it runs in every configuration.
add_executable(step_successors_test debug/step_successors_test.cpp)
target_link_libraries(step_successors_test PRIVATE jnext_debug jnext_cpu)
target_include_directories(step_successors_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME step_successors_tests COMMAND step_successors_test)

# GH #520 - the pure half of a remote source step: the static walk, a call frame's fate, the shared
# boundary test. Links jnext_debug + jnext_cpu only, so it runs in every configuration.
add_executable(source_step_walk_test debug/source_step_walk_test.cpp)
target_link_libraries(source_step_walk_test PRIVATE jnext_debug jnext_cpu)
target_include_directories(source_step_walk_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME source_step_walk_tests COMMAND source_step_walk_test)

# GH #591 - stack_proof(): does a routine return to the instruction after its CALL; Z80Cpu as the oracle.
add_executable(stack_proof_test debug/stack_proof_test.cpp)
target_link_libraries(stack_proof_test PRIVATE jnext_debug jnext_cpu)
target_include_directories(stack_proof_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME stack_proof_tests COMMAND stack_proof_test)

# GH #520 - walk_stack(): the call stack of a machine not watched run, found by walking the stack.
add_executable(stack_walk_test debug/stack_walk_test.cpp)
target_link_libraries(stack_walk_test PRIVATE jnext_debug jnext_cpu)
target_include_directories(stack_walk_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME stack_walk_tests COMMAND stack_walk_test)

# GH #370 - the Memory panel's find / fill / block-split helper (Qt-free, no file I/O).
add_executable(mem_tools_test debug/mem_tools_test.cpp)
target_link_libraries(mem_tools_test PRIVATE jnext_debug)
target_include_directories(mem_tools_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME mem_tools_tests COMMAND mem_tools_test)

# GH #371 - the Graphics tab's sprite-pattern and tile-definition decoders (Qt-free, std only).
add_executable(gfx_decode_test debug/gfx_decode_test.cpp)
target_link_libraries(gfx_decode_test PRIVATE jnext_debug)
target_include_directories(gfx_decode_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME gfx_decode_tests COMMAND gfx_decode_test)

# Z80Cpu /INT pulse-window machine-timing test (Task 2 CPU fix).
# VHDL zxnext.vhd:2033 — pulse width 32 (48K/+3) vs 36 (128K/Pent/Next).
# Standalone, no GoogleTest; jnext_cpu only (matches fuse_z80_test linkage).
add_executable(cpu_int_pulse_test cpu/int_pulse_test.cpp)
target_link_libraries(cpu_int_pulse_test PRIVATE jnext_cpu)
target_include_directories(cpu_int_pulse_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME cpu_int_pulse_tests COMMAND cpu_int_pulse_test)

# CPU/Z80N/IM2 regression test (Task 2 verify Pass-1..Pass-10 retroactive
# coverage). One test per fix landed in commits 65b5918..c526aa4. Pinned
# against VHDL t80n*.vhd, im2_*.vhd, zxnext.vhd.
#
# REQUEST-CHANGES follow-up (2026-05-10): contention-stretch tests for
# Pass-5 / Pass-7 / Pass-9 require ContentionModel + a real Mmu fixture
# so `mem_active_page_for(addr)` resolves to a contended bank; this
# brings in jnext_memory (Mmu / Ram / Rom / ContentionModel). The CPU-
# only sibling tests (FUSE, int_pulse) keep the narrower jnext_cpu link.
add_executable(cpu_z80n_im2_regressions_test cpu/cpu_z80n_im2_regressions_test.cpp)
target_link_libraries(cpu_z80n_im2_regressions_test PRIVATE
    jnext_cpu jnext_memory jnext_peripheral jnext_debug)
target_include_directories(cpu_z80n_im2_regressions_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME cpu_z80n_im2_regressions_tests COMMAND cpu_z80n_im2_regressions_test)

# GH #551 - two machines in one process each run as they do alone: the CPU core's
# globals are bound to the Z80Cpu that runs (CRB-01..11).
add_executable(cpu_runtime_binding_test cpu/cpu_runtime_binding_test.cpp)
target_link_libraries(cpu_runtime_binding_test PRIVATE
    jnext_core jnext_cpu jnext_memory jnext_video
    jnext_audio jnext_port jnext_peripheral jnext_input
    jnext_save jnext_debug spdlog::spdlog zot_tzx ZLIB::ZLIB)
target_include_directories(cpu_runtime_binding_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME cpu_runtime_binding_tests COMMAND cpu_runtime_binding_test)

# Rewind / backwards execution tests (standalone, no GoogleTest required)
add_executable(rewind_test rewind/rewind_test.cpp)
target_link_libraries(rewind_test PRIVATE
    jnext_core jnext_cpu jnext_memory jnext_video
    jnext_audio jnext_port jnext_peripheral jnext_input
    jnext_save jnext_debug spdlog::spdlog zot_tzx ZLIB::ZLIB)
target_include_directories(rewind_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME rewind_tests COMMAND rewind_test)

# The rewind ring restores the debug call-stack tracker with each snapshot
# (side state, not in the serialised stream). Links like rewind_test.
add_executable(rewind_call_stack_test rewind/rewind_call_stack_test.cpp)
target_link_libraries(rewind_call_stack_test PRIVATE
    jnext_core jnext_cpu jnext_memory jnext_video
    jnext_audio jnext_port jnext_peripheral jnext_input
    jnext_save jnext_debug spdlog::spdlog zot_tzx ZLIB::ZLIB)
target_include_directories(rewind_call_stack_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME rewind_call_stack_tests COMMAND rewind_call_stack_test)

# Z80N extended opcode test runner
add_executable(z80n_test z80n/z80n_test.cpp)
target_link_libraries(z80n_test PRIVATE jnext_cpu)
target_include_directories(z80n_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
# Stage Z80N test data; configure_file() registers each source as a
# configure-time dep so edits re-copy on next build (file(COPY) doesn't).
# CONFIGURE_DEPENDS for the same reason as FUSE_TEST_DATA above.
file(GLOB Z80N_TEST_DATA CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/z80n/tests.*")
foreach(_src ${Z80N_TEST_DATA})
    get_filename_component(_fname ${_src} NAME)
    configure_file(${_src} ${CMAKE_CURRENT_BINARY_DIR}/z80n/${_fname} COPYONLY)
endforeach()
add_test(NAME z80n_tests COMMAND z80n_test ${CMAKE_CURRENT_BINARY_DIR}/z80n)

# Copper coprocessor compliance test
add_executable(copper_test copper/copper_test.cpp)
target_link_libraries(copper_test PRIVATE jnext_peripheral jnext_port)
target_include_directories(copper_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME copper_tests COMMAND copper_test)

# Copper integration test (G117 cycle-accurate scheduler verification).
# Drives a real Emulator, programs the Copper through NR 0x60-0x63, and
# observes that 16 MOVEs in one burst all fire within ~3 CPU instructions.
# Mirrors the nextreg_integration_test linkage (full subsystem stack).
add_executable(copper_integration_test copper/copper_integration_test.cpp)
target_link_libraries(copper_integration_test PRIVATE
    jnext_core jnext_cpu jnext_memory jnext_video
    jnext_audio jnext_port jnext_peripheral jnext_input
    jnext_save jnext_debug spdlog::spdlog zot_tzx ZLIB::ZLIB)
target_include_directories(copper_integration_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME copper_integration_tests COMMAND copper_integration_test)

# Memory/MMU compliance test.
# src/core/wav_loader.cpp is compiled in directly (z80_loader.h-style
# core-tier reuse without linking jnext_core) and zot_tzx supplies the
# vendored TZX player — both for the Cat 25 BOOT-DECI rows (G36/G37).
add_executable(mmu_test mmu/mmu_test.cpp ${CMAKE_SOURCE_DIR}/src/core/wav_loader.cpp)
target_link_libraries(mmu_test PRIVATE jnext_memory jnext_peripheral jnext_debug zot_tzx)
target_include_directories(mmu_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME mmu_tests COMMAND mmu_test)

# MMU integration test (G143 re-home: port 0xEFF7 / NR 0x85 b2 gate).
# Hosts plan rows whose observable lives at the port-dispatch tier above
# the bare Mmu class (gates that VHDL applies before forwarding to the
# Mmu module). Mirrors the nextreg_integration_test linkage.
add_executable(mmu_integration_test mmu/mmu_integration_test.cpp)
target_link_libraries(mmu_integration_test PRIVATE
    jnext_core jnext_cpu jnext_memory jnext_video
    jnext_audio jnext_port jnext_peripheral jnext_input
    jnext_save jnext_debug spdlog::spdlog zot_tzx ZLIB::ZLIB)
target_include_directories(mmu_integration_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME mmu_integration_tests COMMAND mmu_integration_test)

# NextREG register file compliance test (bare NextReg class)
add_executable(nextreg_test nextreg/nextreg_test.cpp)
target_link_libraries(nextreg_test PRIVATE jnext_port)
target_include_directories(nextreg_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME nextreg_tests COMMAND nextreg_test)

# NextREG integration test (full-machine reset defaults via port path)
# Links the full emulator because RST-xx defaults are owned by subsystem
# classes, not the bare NextReg register file. See item 7 in
# .prompts/2026-04-17.md and memory/project_nextreg_integration_test.md.
add_executable(nextreg_integration_test nextreg/nextreg_integration_test.cpp)
target_link_libraries(nextreg_integration_test PRIVATE
    jnext_core jnext_cpu jnext_memory jnext_video
    jnext_audio jnext_port jnext_peripheral jnext_input
    jnext_save jnext_debug spdlog::spdlog zot_tzx ZLIB::ZLIB)
target_include_directories(nextreg_integration_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME nextreg_integration_tests COMMAND nextreg_integration_test)

add_executable(esxdos_stub_test esxdos_stub/esxdos_stub_test.cpp
                               esxdos_stub/esxdos_hostfs_rows.cpp
                               esxdos_stub/esxdos_write_rows.cpp)
target_link_libraries(esxdos_stub_test PRIVATE
    jnext_core jnext_cpu jnext_memory jnext_video
    jnext_audio jnext_port jnext_peripheral jnext_input
    jnext_save jnext_debug spdlog::spdlog zot_tzx ZLIB::ZLIB)
target_include_directories(esxdos_stub_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME esxdos_stub_tests COMMAND esxdos_stub_test)

# The symlink-refusal rows of the host-FS sandbox (HFS-10..12, HFS-90..92).
# POSIX-only (GH #214; `# os: posix` in unit-tests.conf): Windows -- and wine --
# cannot create the symbolic-link fixtures they read.
if(NOT WIN32 AND NOT EMSCRIPTEN)
    # GH #321 — prune must not delete symlinks.
    add_executable(quick_snapshot_posix_test core/quick_snapshot_posix_test.cpp)
    target_link_libraries(quick_snapshot_posix_test PRIVATE jnext_core spdlog::spdlog)
    target_include_directories(quick_snapshot_posix_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
    add_test(NAME quick_snapshot_posix_tests COMMAND quick_snapshot_posix_test)
    # GH #416 — the PGO link-map reader of cmake/JnextPgo.cmake, both map formats.
    # Drives `cmake -P` through env(1), so POSIX only.
    add_executable(pgo_map_parse_test pgo/pgo_map_parse_test.cpp)
    target_compile_definitions(pgo_map_parse_test PRIVATE
        JNEXT_TEST_CMAKE="${CMAKE_COMMAND}" JNEXT_TEST_SRC="${CMAKE_SOURCE_DIR}")
    add_test(NAME pgo_map_parse_tests COMMAND pgo_map_parse_test)
    add_executable(esxdos_symlink_test esxdos_stub/esxdos_symlink_test.cpp)
    target_link_libraries(esxdos_symlink_test PRIVATE
        jnext_core jnext_cpu jnext_memory jnext_video
        jnext_audio jnext_port jnext_peripheral jnext_input
        jnext_save jnext_debug spdlog::spdlog zot_tzx ZLIB::ZLIB)
    target_include_directories(esxdos_symlink_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
    add_test(NAME esxdos_symlink_tests COMMAND esxdos_symlink_test)
    # GH #446 -- the POSIX-only rows of the ffmpeg PATH lookup (exec bits, symlinks, decoy script).
    add_executable(video_recorder_posix_test core/video_recorder_posix_test.cpp)
    target_link_libraries(video_recorder_posix_test PRIVATE jnext_core spdlog::spdlog)
    target_include_directories(video_recorder_posix_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
    add_test(NAME video_recorder_posix_tests COMMAND video_recorder_posix_test)
endif()

# Input subsystem compliance test
# 2026-04-21 (Phase 2 Agent I): NMI-01..07 use a full headless Emulator
# to write NR 0x06 bits 3/4 through the real port path and read back the
# combinational nmi_assert_mf / nmi_assert_divmmc gates. This requires
# the same full link line as nextreg_integration_test / port_test.
add_executable(input_test input/input_test.cpp)
target_link_libraries(input_test PRIVATE
    jnext_core jnext_cpu jnext_memory jnext_video
    jnext_audio jnext_port jnext_peripheral jnext_input
    jnext_save jnext_debug spdlog::spdlog zot_tzx ZLIB::ZLIB)
target_include_directories(input_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME input_tests COMMAND input_test)

# Input subsystem integration test (Phase 3, 2026-04-21)
# Hosts the 7 plan rows re-homed from input_test.cpp that test the full
# port 0xFE byte assembly path (KBD-22/23, FE-01..05). These rows need
# the port-dispatch wrapper at zxnext.vhd:3459 — the '1' & EAR & '1' &
# i_KBD_COL composition that lives one level above Keyboard::read_rows
# in the port-0xFE handler. Mirrors the ctc_interrupts_test linkage below.
add_executable(input_integration_test input/input_integration_test.cpp)
target_link_libraries(input_integration_test PRIVATE
    jnext_core jnext_cpu jnext_memory jnext_video
    jnext_audio jnext_port jnext_peripheral jnext_input
    jnext_save jnext_debug spdlog::spdlog zot_tzx ZLIB::ZLIB)
target_include_directories(input_integration_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME input_integration_tests COMMAND input_integration_test)

# GPA-03, split out of input_integration_test: it needs a joystick the SDL port does not
# map (the Emscripten port maps every joystick), so it is `# os: native` and absent there.
if(NOT EMSCRIPTEN)
    add_executable(input_integration_native_test input/input_integration_native_test.cpp)
    target_link_libraries(input_integration_native_test PRIVATE
        jnext_core jnext_cpu jnext_memory jnext_video
        jnext_audio jnext_port jnext_peripheral jnext_input
        jnext_save jnext_debug spdlog::spdlog zot_tzx ZLIB::ZLIB)
    target_include_directories(input_integration_native_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
    add_test(NAME input_integration_native_tests COMMAND input_integration_native_test)
endif()

# Phantom Typist compliance test (Task 19, instant TAP loading).
# Exercises src/input/phantom_typist.{h,cpp} — the FUSE-style
# "wait for ROM to be ready" auto-typer. Pure unit test against the
# PhantomTypist class; no Emulator surface needed. Uses Keyboard
# (jnext_input) as a sink to verify queue side effects.
add_executable(phantom_typist_test phantom_typist/phantom_typist_test.cpp)
target_link_libraries(phantom_typist_test PRIVATE
    jnext_input jnext_memory spdlog::spdlog)
target_include_directories(phantom_typist_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME phantom_typist_tests COMMAND phantom_typist_test)

# CTC compliance test
add_executable(ctc_test ctc/ctc_test.cpp)
target_link_libraries(ctc_test PRIVATE jnext_cpu jnext_peripheral jnext_port)
target_include_directories(ctc_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME ctc_tests COMMAND ctc_test)

# CTC + Interrupt Controller integration test (Phase 3c, 2026-04-21)
# Hosts the 10 plan rows re-homed from ctc_test.cpp that require a full
# Emulator + NextReg + Im2Controller integration surface (ULA-INT-01/02/
# 03/05, NR-C0-04, NR-C4-02/03, NR-C6-02, ISC-09, ISC-10). Mirrors the
# nextreg_integration_test linkage above.
add_executable(ctc_interrupts_test ctc_interrupts/ctc_interrupts_test.cpp)
target_link_libraries(ctc_interrupts_test PRIVATE
    jnext_core jnext_cpu jnext_memory jnext_video
    jnext_audio jnext_port jnext_peripheral jnext_input
    jnext_save jnext_debug spdlog::spdlog zot_tzx ZLIB::ZLIB)
target_include_directories(ctc_interrupts_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME ctc_interrupts_tests COMMAND ctc_interrupts_test)

# Layer 2 compliance test
add_executable(layer2_test layer2/layer2_test.cpp)
target_link_libraries(layer2_test PRIVATE jnext_video jnext_memory jnext_port jnext_peripheral jnext_debug)
target_include_directories(layer2_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME layer2_tests COMMAND layer2_test)

# UART + I2C/RTC compliance test
add_executable(uart_test uart/uart_test.cpp)
target_link_libraries(uart_test PRIVATE jnext_peripheral)
target_include_directories(uart_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME uart_tests COMMAND uart_test)

# UART + I2C integration test (Phase 2 Waves C + D, 2026-04-24)
# Hosts the 12 plan rows re-homed from uart_test.cpp that need a full
# Emulator + NextReg + Im2Controller + port-dispatch surface:
#   INT-01..06 (UART IM2 interrupt vectors via NR 0xC6/0xCA),
#   GATE-01..03 (NR 0x83 port-enable gates for I2C/UART),
#   I2C-10     (I2C port-gate detail row),
#   DUAL-05/06 (dual-channel dispatch + NR 0x0B iomode UART RX multiplex
#               in src/core/emulator.cpp above the per-channel Uart
#               accessors that uart_test.cpp pins).
# Mirrors the ctc_interrupts_test / ula_integration_test / input_integration_test linkage.
add_executable(uart_integration_test uart/uart_integration_test.cpp)
target_link_libraries(uart_integration_test PRIVATE
    jnext_core jnext_cpu jnext_memory jnext_video
    jnext_audio jnext_port jnext_peripheral jnext_input
    jnext_save jnext_debug spdlog::spdlog zot_tzx ZLIB::ZLIB)
target_include_directories(uart_integration_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME uart_integration_tests COMMAND uart_integration_test)

# ESP-01..04, split out of uart_integration_test: a live emulated ESP runs on a worker
# thread, which the WebAssembly build does not have (`# os: native`).
if(NOT EMSCRIPTEN)
    add_executable(uart_integration_native_test uart/uart_integration_native_test.cpp)
    target_link_libraries(uart_integration_native_test PRIVATE
        jnext_core jnext_cpu jnext_memory jnext_video
        jnext_audio jnext_port jnext_peripheral jnext_input
        jnext_save jnext_debug spdlog::spdlog zot_tzx ZLIB::ZLIB)
    target_include_directories(uart_integration_native_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
    add_test(NAME uart_integration_native_tests COMMAND uart_integration_native_test)
endif()

# The rows of the integration suite that need POSIX (GH #214; `# os: posix` in
# unit-tests.conf): the joystick-port cable over FIFOs and a pty (JOY-15..22)
# and the NextPi rows that need the FIFO transport, a /bin/sh stand-in QEMU, fork()
# or signals (PI-*; the provisioner, archive-reader and pure-policy PI rows run on
# every OS in nextpi_test since GH #331). They moved out of uart_integration_test
# unchanged; the scaffolding is shared
# through uart/uart_integration_includes.h + uart_integration_helpers.h.
if(NOT WIN32 AND NOT EMSCRIPTEN)
    add_executable(uart_posix_test uart/uart_posix_test.cpp uart/audio_log_capture.cpp uart/nextpi_log_capture.cpp)
    target_link_libraries(uart_posix_test PRIVATE
        jnext_core jnext_cpu jnext_memory jnext_video
        jnext_audio jnext_port jnext_peripheral jnext_input
        jnext_save jnext_debug spdlog::spdlog zot_tzx ZLIB::ZLIB)
    target_include_directories(uart_posix_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
    add_test(NAME uart_posix_tests COMMAND uart_posix_test)
endif()

# NextPi under QEMU on every OS (GH #316; `# os: all` in unit-tests.conf): the
# socket transport and the Windows launch, run natively on Linux and macOS and
# under wine. The QEMU stand-in is a program (uart/nextpi_qemu_stub.cpp), copied
# by the suite as `qemu-system-arm[.exe]` / `qemu-img[.exe]` (the ffmpeg_stub
# idiom: CreateProcess runs an .exe and nothing else). Not an add_test() -- a
# test-support binary.
if(NOT EMSCRIPTEN)
    add_executable(nextpi_qemu_stub uart/nextpi_qemu_stub.cpp)
    target_link_libraries(nextpi_qemu_stub PRIVATE esp01)
    add_executable(nextpi_test uart/nextpi_test.cpp uart/nextpi_support.cpp uart/nextpi_log_capture.cpp)
    target_link_libraries(nextpi_test PRIVATE
        jnext_core jnext_cpu jnext_memory jnext_video
        jnext_audio jnext_port jnext_peripheral jnext_input
        jnext_save jnext_debug spdlog::spdlog zot_tzx ZLIB::ZLIB)
    target_include_directories(nextpi_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
    add_dependencies(nextpi_test nextpi_qemu_stub)
    target_compile_definitions(nextpi_test PRIVATE
        JNEXT_NEXTPI_STUB="$<TARGET_FILE:nextpi_qemu_stub>")
    add_test(NAME nextpi_tests COMMAND nextpi_test)
endif()

# The emulated ESP-01's own suites (esp_at_test, esp_socket_test) are NOT
# declared here. They ship WITH the module and are registered from
# src/esp01/CMakeLists.txt — see that file for why, and test/run-unit-tests.sh
# (which reads every CTestTestfile.cmake under the build tree) for why the
# declared-suite cross-check still sees them.
#
# What IS declared here is jnext's side of the seam: the `UartDevice` adapter,
# the `Uart::tick` call site that consumes its hot-path gate, and the binding
# of the module's logging seam to jnext's `esp01` spdlog logger. None of that
# can live in the module without dragging jnext back in.
if(NOT EMSCRIPTEN)
    add_executable(esp_uart_adapter_test esp/esp_uart_adapter_test.cpp)
    target_link_libraries(esp_uart_adapter_test PRIVATE jnext_peripheral)
    target_include_directories(esp_uart_adapter_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
    add_test(NAME esp_uart_adapter_tests COMMAND esp_uart_adapter_test)
endif()

# jnext's ESP-01 security / visibility / wiring suite (GH #25 branch 4). The
# hostname allowlist, the connection-event log the GUI reads, the transport
# decorator that enforces one and reports the other, and the Emulator wiring
# (off by default, inert under replay, joined at destruction). It links the
# full emulator stack because the WIRE-* rows drive a real Emulator — the only
# way to prove the default really is "no ESP attached to UART 0".
if(NOT EMSCRIPTEN)
    add_executable(esp_wiring_test esp/esp_wiring_test.cpp)
    target_link_libraries(esp_wiring_test PRIVATE
        jnext_core jnext_cpu jnext_memory jnext_video
        jnext_audio jnext_port jnext_peripheral jnext_input
        jnext_save jnext_debug spdlog::spdlog zot_tzx ZLIB::ZLIB)
    target_include_directories(esp_wiring_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
    add_test(NAME esp_wiring_tests COMMAND esp_wiring_test)
endif()

# Multiface core class compliance test (Wave 1 B1, Task 8 plan, 2026-05-04)
# Pins src/peripheral/multiface.{h,cpp} against multiface.vhd. Bare-class
# tests (FFs, mode dispatch, port_io_dly edge detector, save/load round
# trip) plus Wave 1 B2 (2026-05-04) MF-PORT-* rows that drive the real
# Emulator port dispatcher — the latter pulls in jnext_core transitively,
# so we link the full subsystem set (mirrors nmi_test's recipe).
add_executable(multiface_test multiface/multiface_test.cpp)
target_link_libraries(multiface_test PRIVATE
    jnext_core jnext_cpu jnext_memory jnext_video
    jnext_audio jnext_port jnext_peripheral jnext_input
    jnext_save jnext_debug spdlog::spdlog zot_tzx ZLIB::ZLIB)
target_include_directories(multiface_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME multiface_tests COMMAND multiface_test)

# DivMMC + SPI compliance test
add_executable(divmmc_test divmmc/divmmc_test.cpp)
# jnext_memory + jnext_debug added 2026-04-21: PRI-01/02/04 need a
# Mmu+DivMmc integration fixture (re-homed from test/mmu/mmu_test.cpp
# commit 7be3deb), which pulls Mmu/Ram/Rom and DebugState transitively.
# jnext_port added 2026-04-28 (Task 8 t1): NA-04..NA-08 wire NR 0x0A /
# 0x83 / 0x06 verification through a NextReg fixture (G123/G124/G125/G131).
# jnext_cpu added 2026-05-03 (G46(a)): DM-RETN-PROPER-01/02 drive
# DivMmc::on_m1_retn_delay() through a real Im2Controller FSM so the
# canonical-ED-45 vs alias-byte distinction is verified end-to-end.
target_link_libraries(divmmc_test PRIVATE jnext_peripheral jnext_memory jnext_debug jnext_port jnext_cpu)
target_include_directories(divmmc_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME divmmc_tests COMMAND divmmc_test)

# DivMMC companion integration suite (GH #201) — the SRAM-map plan rows
# (SM-01..05) observe Emulator::init's DivMMC ROM/RAM backing into physical
# Ram pages 0x08 / 16-31, which the bare divmmc_test cannot see (it links
# no jnext_core and owns no Ram). Mirrors the mmu_integration_test linkage.
add_executable(divmmc_integration_test divmmc/divmmc_integration_test.cpp)
target_link_libraries(divmmc_integration_test PRIVATE
    jnext_core jnext_cpu jnext_memory jnext_video
    jnext_audio jnext_port jnext_peripheral jnext_input
    jnext_save jnext_debug spdlog::spdlog zot_tzx ZLIB::ZLIB)
target_include_directories(divmmc_integration_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME divmmc_integration_tests COMMAND divmmc_integration_test)

# SD card SPI state machine compliance test
add_executable(sdcard_test sdcard/sdcard_test.cpp)
target_link_libraries(sdcard_test PRIVATE jnext_peripheral)
target_include_directories(sdcard_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME sdcard_tests COMMAND sdcard_test)
add_executable(sdcard_writes_test sdcard/sdcard_writes_test.cpp)
target_link_libraries(sdcard_writes_test PRIVATE jnext_peripheral)
target_include_directories(sdcard_writes_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME sdcard_writes_tests COMMAND sdcard_writes_test)
# One jnext per SD card image (GH #555): the ImageLock. image_lock_any_test runs on every
# target (the WebAssembly lock is a no-op); image_lock_test needs real file locks (native);
# the symlink and hard-link rows need POSIX file-system objects.
add_executable(image_lock_any_test image_lock/image_lock_any_test.cpp)
target_link_libraries(image_lock_any_test PRIVATE jnext_core)
target_include_directories(image_lock_any_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME image_lock_any_tests COMMAND image_lock_any_test)
if(NOT EMSCRIPTEN)
    add_executable(image_lock_test image_lock/image_lock_test.cpp)
    target_link_libraries(image_lock_test PRIVATE jnext_core)
    target_include_directories(image_lock_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
    add_test(NAME image_lock_tests COMMAND image_lock_test)
endif()
if(NOT WIN32 AND NOT EMSCRIPTEN)
    add_executable(image_lock_posix_test image_lock/image_lock_posix_test.cpp)
    target_link_libraries(image_lock_posix_test PRIVATE jnext_core)
    target_include_directories(image_lock_posix_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
    add_test(NAME image_lock_posix_tests COMMAND image_lock_posix_test)
endif()
# Host write errors (GH #455): RLIMIT_FSIZE has no Windows equivalent, so the rows
# live in a `# os: posix` suite.
if(NOT WIN32 AND NOT EMSCRIPTEN)
    add_executable(sdcard_posix_test sdcard/sdcard_posix_test.cpp)
    target_link_libraries(sdcard_posix_test PRIVATE jnext_peripheral)
    target_include_directories(sdcard_posix_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
    add_test(NAME sdcard_posix_tests COMMAND sdcard_posix_test)
endif()

# SD ROM extractor compliance test (Task 8 Wave 0.2, 2026-05-04)
# Host-side FAT32 reader for ROM-from-SD extraction at Emulator::init time.
# Pure host code (no Z80 / no peripherals) — links jnext_core only.
# Test fixture is the SD image jnext provisions for itself at
# ~/.jnext/sdcard/test-suite/sdcard/jnext-sdcard.img, overridable via
# JNEXT_TEST_SD_IMAGE — which run-unit-tests.sh sets to a private per-run
# clone (GH #75). Nothing under roms/ is involved.
add_executable(sd_rom_extractor_test sd_rom_extractor/sd_rom_extractor_test.cpp core/log_capture.cpp)
target_link_libraries(sd_rom_extractor_test PRIVATE jnext_core)
target_include_directories(sd_rom_extractor_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME sd_rom_extractor_tests
         COMMAND sd_rom_extractor_test
         WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})

# --sdcard-file-add: host file -> FAT32 SD image (GH #269).
# Pure host code; links jnext_core for the writer, the short-name reader
# (extract_sd_rom), the long-name reader (fat32_read_tree) and FatFs itself,
# which the test drives directly to build its own small fixture images.
#
# GH #214: the rows whose fixtures need POSIX (symlinks, FIFOs, /dev/null, chmod 0)
# live in sdcard_file_add_posix_test (`# os: posix`), and the one row that needs a
# case-sensitive host filesystem in sdcard_file_add_linux_test (`# os: linux`);
# everything else runs on every OS here. The fixture helpers are shared through
# sdcard_file_add/sdcard_file_add_helpers.h.
add_executable(sdcard_file_add_test sdcard_file_add/sdcard_file_add_test.cpp)
target_link_libraries(sdcard_file_add_test PRIVATE jnext_core)
target_include_directories(sdcard_file_add_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME sdcard_file_add_tests COMMAND sdcard_file_add_test)
# GH #555: the comparison / carry-over engine and the rescue verbs (flatten, export, import).
if(NOT EMSCRIPTEN)
    add_executable(sdcard_carry_test sdcard_carry/sdcard_carry_test.cpp)
    target_link_libraries(sdcard_carry_test PRIVATE jnext_core)
    target_include_directories(sdcard_carry_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
    add_test(NAME sdcard_carry_tests COMMAND sdcard_carry_test)
endif()
# GH #557: --sdcard-file-extract, a file or directory off the card into a host directory. os native
# (the extraction names and separators are exercised on the Windows build too); the symbolic-link row
# is POSIX only. Fixtures are built at run time with FatFs, never an image from a file.
if(NOT EMSCRIPTEN)
    add_executable(sdcard_file_extract_test sdcard_file_extract/sdcard_file_extract_test.cpp)
    target_link_libraries(sdcard_file_extract_test PRIVATE jnext_core)
    target_include_directories(sdcard_file_extract_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
    add_test(NAME sdcard_file_extract_tests COMMAND sdcard_file_extract_test)
endif()
if(NOT WIN32 AND NOT EMSCRIPTEN)
    add_executable(sdcard_file_extract_posix_test sdcard_file_extract/sdcard_file_extract_posix_test.cpp)
    target_link_libraries(sdcard_file_extract_posix_test PRIVATE jnext_core)
    target_include_directories(sdcard_file_extract_posix_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
    add_test(NAME sdcard_file_extract_posix_tests COMMAND sdcard_file_extract_posix_test)
endif()
# GH #558: the SD card file manager's card operations (probe, list, rename, make directory, remove). os native
# (the Windows share-mode question of SDOPS-24 runs under wine). Fixtures are built at run time with FatFs.
if(NOT EMSCRIPTEN)
    add_executable(sdcard_card_ops_test sdcard_card_ops/sdcard_card_ops_test.cpp)
    target_link_libraries(sdcard_card_ops_test PRIVATE jnext_core)
    target_include_directories(sdcard_card_ops_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
    add_test(NAME sdcard_card_ops_tests COMMAND sdcard_card_ops_test)
endif()
# GH #640: a new empty SD card image (sdcard_create, sparse_file, the sparse default_copy_file). os native: the browser
# build creates no card from a size, and the rows make multi-GiB sparse files. The posix twin measures allocation.
if(NOT EMSCRIPTEN)
    add_executable(sdcard_create_test sdcard_create/sdcard_create_test.cpp)
    target_link_libraries(sdcard_create_test PRIVATE jnext_core ZLIB::ZLIB)
    target_include_directories(sdcard_create_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
    add_test(NAME sdcard_create_tests COMMAND sdcard_create_test)
endif()
if(NOT WIN32 AND NOT EMSCRIPTEN)
    add_executable(sdcard_create_posix_test sdcard_create/sdcard_create_posix_test.cpp)
    target_link_libraries(sdcard_create_posix_test PRIVATE jnext_core ZLIB::ZLIB)
    target_include_directories(sdcard_create_posix_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
    add_test(NAME sdcard_create_posix_tests COMMAND sdcard_create_posix_test)
endif()
# GH #558 S2: the SD card file manager's logic (src/platform/sdcard_manager.*): the session's pause/reset contract
# on a real Emulator and Debugger, the transfers, the remembered view. No Qt. os native, like the card ops it drives.
if(NOT EMSCRIPTEN)
    add_executable(sdcard_manager_test platform/sdcard_manager_test.cpp)
    target_link_libraries(sdcard_manager_test PRIVATE
        jnext_platform
        jnext_core jnext_cpu jnext_memory jnext_video
        jnext_audio jnext_port jnext_peripheral jnext_input
        jnext_save jnext_debug spdlog::spdlog zot_tzx ZLIB::ZLIB)
    target_include_directories(sdcard_manager_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
    if(WIN32)
        target_link_options(sdcard_manager_test PRIVATE -Wl,--stack,16777216)
    endif()
    add_test(NAME sdcard_manager_tests COMMAND sdcard_manager_test)
endif()
# GH #568: the client of `jnext --sdcard-file-add` forwarded to a running jnext, over a real loopback socket
# (src/platform/sdcard_forward.*), and DebugServers' publication of the ZRCP endpoint in the card locks. os native.
if(NOT EMSCRIPTEN)
    add_executable(sdcard_forward_test platform/sdcard_forward_test.cpp)
    target_link_libraries(sdcard_forward_test PRIVATE
        jnext_platform
        jnext_core jnext_cpu jnext_memory jnext_video
        jnext_audio jnext_port jnext_peripheral jnext_input
        jnext_save jnext_debug spdlog::spdlog zot_tzx ZLIB::ZLIB)
    target_include_directories(sdcard_forward_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
    add_test(NAME sdcard_forward_tests COMMAND sdcard_forward_test)
endif()
# GH #555 S5: the upgrade flow (provision_sd_card carrying the user's files over; 600 MB sparse fixtures).
# GH #555 S6: the backup an upgrade leaves, go back, delete, the menu state.
if(NOT EMSCRIPTEN)
    add_executable(sdcard_backup_test sdcard_backup/sdcard_backup_test.cpp)
    target_link_libraries(sdcard_backup_test PRIVATE jnext_core ZLIB::ZLIB)
    target_include_directories(sdcard_backup_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
    add_test(NAME sdcard_backup_tests COMMAND sdcard_backup_test)
endif()
if(NOT EMSCRIPTEN)
    add_executable(sdcard_upgrade_test sdcard_upgrade/sdcard_upgrade_test.cpp)
    target_link_libraries(sdcard_upgrade_test PRIVATE jnext_core ZLIB::ZLIB)
    target_include_directories(sdcard_upgrade_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
    add_test(NAME sdcard_upgrade_tests COMMAND sdcard_upgrade_test)
endif()
if(NOT WIN32 AND NOT EMSCRIPTEN)
    add_executable(sdcard_file_add_posix_test sdcard_file_add/sdcard_file_add_posix_test.cpp)
    target_link_libraries(sdcard_file_add_posix_test PRIVATE jnext_core)
    target_include_directories(sdcard_file_add_posix_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
    add_test(NAME sdcard_file_add_posix_tests COMMAND sdcard_file_add_posix_test)
endif()
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    add_executable(sdcard_file_add_linux_test sdcard_file_add/sdcard_file_add_linux_test.cpp)
    target_link_libraries(sdcard_file_add_linux_test PRIVATE jnext_core)
    target_include_directories(sdcard_file_add_linux_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
    add_test(NAME sdcard_file_add_linux_tests COMMAND sdcard_file_add_linux_test)
endif()
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    # The glue sector cache's failed-write rows need /dev/full and RLIMIT_FSIZE (GH #547 stage 5).
    add_executable(fatfs_glue_linux_test fat32_image/fatfs_glue_linux_test.cpp)
    target_link_libraries(fatfs_glue_linux_test PRIVATE jnext_core)
    target_include_directories(fatfs_glue_linux_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
    add_test(NAME fatfs_glue_linux_tests COMMAND fatfs_glue_linux_test)
endif()

# GH #593 - the new-version check, Qt-free: version grammar, comparison, reply
# scanner, size bound, cancellation. A faked DownloadFn: no network. Runs on every
# platform, WebAssembly included.
add_executable(update_check_test core/update_check_test.cpp)
target_link_libraries(update_check_test PRIVATE jnext_core)
target_include_directories(update_check_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME update_check_tests COMMAND update_check_test)

# FAT32 image read/write + geometry test (Task 27)
# Native reimplementation of the mtools-based SD-image FAT32 cluster fix.
# Pure host code; links jnext_core for extract_sd_rom() (SFN-preservation test).
add_executable(fat32_image_test fat32_image/fat32_image_test.cpp)
target_link_libraries(fat32_image_test PRIVATE jnext_core)
target_include_directories(fat32_image_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME fat32_image_tests COMMAND fat32_image_test)

# SD-card provisioner test (Task 27): path resolution, precedence, download
# seam behaviour (stubbed — never touches the network), and zip extraction.
if(NOT EMSCRIPTEN)
    add_executable(sdcard_provisioner_test sdcard_provisioner/sdcard_provisioner_test.cpp)
    target_link_libraries(sdcard_provisioner_test PRIVATE jnext_core ZLIB::ZLIB)
    target_include_directories(sdcard_provisioner_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
    add_test(NAME sdcard_provisioner_tests COMMAND sdcard_provisioner_test)
endif()

# SHA-256 known-answer test over whichever backend the build links (OpenSSL,
# BCrypt, or the portable one `make wasm-core` runs under node).
add_executable(sha256_test core/sha256_test.cpp)
target_link_libraries(sha256_test PRIVATE jnext_core)
target_include_directories(sha256_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME sha256_tests COMMAND sha256_test)

# The minimal NextZXOS card builder (GH #458): a synthetic FAT32 distribution + zip built
# in the test, so it needs no SD image, process, thread or socket and runs on every platform.
add_executable(minimal_card_test minimal_card/minimal_card_test.cpp)
target_link_libraries(minimal_card_test PRIVATE jnext_core ZLIB::ZLIB)
target_include_directories(minimal_card_test PRIVATE ${CMAKE_SOURCE_DIR}/src ${CMAKE_SOURCE_DIR})
add_test(NAME minimal_card_tests COMMAND minimal_card_test)
# The rows that need libcurl's own behaviour (a proxy put in front of it through the
# environment, which the WinHTTP twin has no counterpart of): POSIX only (GH #385).
if(NOT WIN32 AND NOT EMSCRIPTEN)
    add_executable(sdcard_provisioner_posix_test sdcard_provisioner/sdcard_provisioner_posix_test.cpp)
    target_link_libraries(sdcard_provisioner_posix_test PRIVATE jnext_core)
    target_include_directories(sdcard_provisioner_posix_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
    add_test(NAME sdcard_provisioner_posix_tests COMMAND sdcard_provisioner_posix_test)
endif()

# Warm-start tests (GH #234): the on-disk state cache — paths, round trip and
# the four keys that invalidate it — plus the NextZXOS-residency criterion that
# decides whether a boot may be recorded. Offline: no SD image, no firmware.
add_executable(warm_start_test warm_start/warm_start_test.cpp)
target_link_libraries(warm_start_test PRIVATE jnext_core)
target_include_directories(warm_start_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME warm_start_tests COMMAND warm_start_test)

# GH #464: digest-keyed and stepped warm start against the run's real SD clone.
add_executable(warm_start_card_test warm_start/warm_start_card_test.cpp)
target_link_libraries(warm_start_card_test PRIVATE jnext_core)
target_include_directories(warm_start_card_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME warm_start_card_tests COMMAND warm_start_card_test)

# GH #643: instant boot - the boot recording, its key and the launch decision.
add_executable(instant_boot_test warm_start/instant_boot_test.cpp)
target_link_libraries(instant_boot_test PRIVATE jnext_core)
target_include_directories(instant_boot_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME instant_boot_tests COMMAND instant_boot_test)

# `.jns` snapshot CONTAINER test (GH #27 stage S1). The ZIP framing, the
# manifest.json grammar, the two version fields, the SD identity and the
# reader-rule table of doc/design/NEXT-SNAPSHOT-FORMAT.md §12.4. No subsystem
# state is involved — that is stage S2 onward — so it links jnext_save alone
# and runs offline with no SD image, no ROMs and no emulator.
#
# It also EMITS the corpus that `make snapshot-zip-check` hands to info-zip's
# `unzip -t` and CPython's `zipfile`: two implementations that are not ours,
# which is what removes the container-framing class of error this suite cannot
# remove by itself (§13.2(2)).
add_executable(snapshot_test snapshot/snapshot_test.cpp)
target_link_libraries(snapshot_test PRIVATE jnext_save)
target_include_directories(snapshot_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME snapshot_tests COMMAND snapshot_test)

# ---------------------------------------------------------------------------
# szx_probe — the FOREIGN reader (GH #27 S9, design §13.2(1)).
#
# Links LIBSPECTRUM, the library FUSE itself uses. It is the only adjudicator
# in this project that can say "the file jnext produced is not a valid
# snapshot" without consulting jnext code — which is precisely the defect class
# §13.1 records: jnext's .szx saver wrote RAM pages 0-111, its own loader
# accepted them, every test passed, and libspectrum rejected every file.
#
# NOT a test suite: it is a helper the functional row drives, so it gets no
# add_test() and no row count. OPTIONAL by design — a machine without
# libspectrum-devel builds everything else and the row SKIPS, with the skip
# saying why. CI installs it, so there the row runs.
find_package(PkgConfig QUIET)
if(PkgConfig_FOUND)
    pkg_check_modules(LIBSPECTRUM QUIET libspectrum)
endif()
if(LIBSPECTRUM_FOUND)
    add_executable(szx_probe snapshot/szx_probe.c)
    target_include_directories(szx_probe PRIVATE ${LIBSPECTRUM_INCLUDE_DIRS})
    target_link_libraries(szx_probe PRIVATE ${LIBSPECTRUM_LIBRARIES})
    target_link_directories(szx_probe PRIVATE ${LIBSPECTRUM_LIBRARY_DIRS})
    # sna_probe — the same adjudicator for the `.sna` forms (GH #274). jnext
    # writes the 128K SNA form as the exact inverse of its OWN SnaLoader, which
    # is the §13.1 pairing: an offset or a bank order both sides agree on
    # round-trips perfectly and interoperates with nothing. Also not a test
    # suite, also optional, for the same reasons.
    add_executable(sna_probe snapshot/sna_probe.c)
    target_include_directories(sna_probe PRIVATE ${LIBSPECTRUM_INCLUDE_DIRS})
    target_link_libraries(sna_probe PRIVATE ${LIBSPECTRUM_LIBRARIES})
    target_link_directories(sna_probe PRIVATE ${LIBSPECTRUM_LIBRARY_DIRS})
    message(STATUS "libspectrum ${LIBSPECTRUM_VERSION} found: building szx_probe + sna_probe (foreign readers)")
else()
    message(STATUS "libspectrum NOT found: szx_probe/sna_probe not built, "
                   "snapshot-foreign-szx-func and snapshot-foreign-sna-func will SKIP")
endif()

# The .jns snapshot's SD-card media IDENTITY (GH #27 S7). A separate binary
# from snapshot_test on purpose: that one links jnext_save ALONE so the
# container's rules are provable with no emulator, no card and no filesystem
# (design §16.1), and this one needs jnext_core for the FAT32 parser and real
# images on disk. Keeping them apart is what stops the descriptor layer's own
# suite acquiring a dependency on the emulator core.
#
# WORKING_DIRECTORY and the canonical 1 GB fixture: same contract as
# sd_rom_extractor_tests — JNEXT_TEST_SD_IMAGE overrides, and a missing
# fixture is a fatal refusal rather than a shrinking row count.
add_executable(sd_identity_test snapshot/sd_identity_test.cpp)
target_link_libraries(sd_identity_test PRIVATE jnext_core)
target_include_directories(sd_identity_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME sd_identity_tests
         COMMAND sd_identity_test
         WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})

# GH #396: no whole-card read on save / probe / load / warm-start hit. Linux
# only: it measures /proc/self/io rchar.
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    add_executable(sd_no_digest_linux_test snapshot/sd_no_digest_linux_test.cpp)
    target_link_libraries(sd_no_digest_linux_test PRIVATE jnext_core)
    target_include_directories(sd_no_digest_linux_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
    add_test(NAME sd_no_digest_linux_tests COMMAND sd_no_digest_linux_test)

    # GH #401: a host path that is not UTF-8 must not abort a .jns save. A
    # non-UTF-8 file name can be created only on a Linux filesystem.
    add_executable(jns_host_path_linux_test snapshot/jns_host_path_linux_test.cpp)
    target_link_libraries(jns_host_path_linux_test PRIVATE jnext_core)
    target_include_directories(jns_host_path_linux_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
    add_test(NAME jns_host_path_linux_tests COMMAND jns_host_path_linux_test)
endif()

# Sprites subsystem compliance test
add_executable(sprites_test sprites/sprites_test.cpp)
target_link_libraries(sprites_test PRIVATE jnext_video jnext_memory jnext_port jnext_peripheral jnext_debug)
target_include_directories(sprites_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME sprites_tests COMMAND sprites_test)

# Compositor compliance test
add_executable(compositor_test compositor/compositor_test.cpp)
target_link_libraries(compositor_test PRIVATE jnext_video jnext_memory jnext_port jnext_peripheral jnext_debug)
target_include_directories(compositor_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME compositor_tests COMMAND compositor_test)

# Compositor subsystem integration test (2026-04-24)
# Hosts UDIS-01/02 re-homed from compositor_test §UDIS — NR 0x68 bit 7
# ULA-disable wiring end-to-end (direct write + mid-frame Copper MOVE).
# Needs the full Emulator + CPU + Copper + run_frame loop; link line
# mirrors ula_integration_test.
add_executable(compositor_integration_test compositor/compositor_integration_test.cpp)
target_link_libraries(compositor_integration_test PRIVATE
    jnext_core jnext_cpu jnext_memory jnext_video
    jnext_audio jnext_port jnext_peripheral jnext_input
    jnext_save jnext_debug spdlog::spdlog zot_tzx ZLIB::ZLIB)
target_include_directories(compositor_integration_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME compositor_integration_tests COMMAND compositor_integration_test)

# GH #594 - the full-border picture's pure compose (src/video/full_border.h). No Qt, no SDL.
add_executable(full_border_test compositor/full_border_test.cpp)
target_include_directories(full_border_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME full_border_tests COMMAND full_border_test)

# ULA video compliance test
add_executable(ula_test ula/ula_test.cpp)
target_link_libraries(ula_test PRIVATE jnext_video jnext_memory jnext_port jnext_peripheral jnext_debug)
target_include_directories(ula_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME ula_tests COMMAND ula_test)

# ULA video subsystem integration test (Phase 3, 2026-04-23)
# Hosts the ~6-8 plan rows that exercise NR 0x26/0x27/0x42/0x43/0x68 and
# port 0xBF3B/0xFF3B/0xFF end-to-end through the real NR-dispatch and
# port-dispatch handlers in src/core/emulator.cpp (the level above the
# narrow Ula accessors that ula_test.cpp pins). Mirrors the linkage of
# nextreg_integration_test / input_integration_test / ctc_interrupts_test.
add_executable(ula_integration_test ula/ula_integration_test.cpp)
target_link_libraries(ula_integration_test PRIVATE
    jnext_core jnext_cpu jnext_memory jnext_video
    jnext_audio jnext_port jnext_peripheral jnext_input
    jnext_save jnext_debug spdlog::spdlog zot_tzx ZLIB::ZLIB)
target_include_directories(ula_integration_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME ula_integration_tests COMMAND ula_integration_test)

# Floating Bus compliance test (Branch C helpers + scaffolding, 2026-04-25)
# Hosts the 26 rows in doc/testing/FLOATING-BUS-TEST-PLAN-DESIGN.md — 5
# re-homed from the ULA Phase-4 closure + 21 VHDL-justified neighbours
# for port 0xFF (all machines) and port 0x0FFD (+3 only). The 26 plan
# rows still skip() pending Phase 0 audit; Branch C added Phase 3
# fixture helpers (set_raster_position, cpu_in_a_FF, cpu_in_a_0FFD,
# read_port_default) that need the full Emulator surface, so the link
# line now matches ctc_interrupts_test / ula_integration_test.
add_executable(floating_bus_test floating_bus/floating_bus_test.cpp)
target_link_libraries(floating_bus_test PRIVATE
    jnext_core jnext_cpu jnext_memory jnext_video
    jnext_audio jnext_port jnext_peripheral jnext_input
    jnext_save jnext_debug spdlog::spdlog zot_tzx ZLIB::ZLIB)
target_include_directories(floating_bus_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME floating_bus_tests COMMAND floating_bus_test)

# VideoTiming expansion compliance test
# Hosts the 22 plan rows in doc/testing/VIDEOTIMING-TEST-PLAN-DESIGN.md.
# All 22 rows live post V1 vc_max_/hc_max_ rebase + per-machine
# accessors (display_origin, ula_prefetch_origin_hc, int_position) +
# 60 Hz toggle (2026-04-25, Branches A/B/C).
add_executable(videotiming_test videotiming/videotiming_test.cpp)
# G163 (Section 8) requires driving the full Emulator to exercise the
# mid-frame line-int re-evaluation path — same linkage as
# ctc_interrupts_test / nextreg_integration_test.
target_link_libraries(videotiming_test PRIVATE
    jnext_core jnext_cpu jnext_memory jnext_video
    jnext_audio jnext_port jnext_peripheral jnext_input
    jnext_save jnext_debug spdlog::spdlog zot_tzx ZLIB::ZLIB)
target_include_directories(videotiming_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME videotiming_tests COMMAND videotiming_test)

# I/O Port Dispatch compliance test
# Links the full emulator because the rewritten plan requires constructing a
# real Emulator (headless) and probing real peripheral handlers, not a
# synthetic clean container. See doc/testing/IO-PORT-DISPATCH-TEST-PLAN-DESIGN.md.
add_executable(port_test port/port_test.cpp)
target_link_libraries(port_test PRIVATE
    jnext_core jnext_cpu jnext_memory jnext_video
    jnext_audio jnext_port jnext_peripheral jnext_input
    jnext_save jnext_debug spdlog::spdlog zot_tzx ZLIB::ZLIB)
target_include_directories(port_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME port_tests COMMAND port_test)

# Audio subsystem compliance test
add_executable(audio_test audio/audio_test.cpp)
target_link_libraries(audio_test PRIVATE jnext_audio)
target_include_directories(audio_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME audio_tests COMMAND audio_test)

# GH #440 - the AY output / TurboSound mix caches against the always-recompute reference
add_executable(ay_cache_test audio/ay_cache_test.cpp)
target_link_libraries(ay_cache_test PRIVATE jnext_audio)
target_include_directories(ay_cache_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME ay_cache_tests COMMAND ay_cache_test)

# The Pi I2S source's rows that need a real FIFO (`# os: posix` in
# unit-tests.conf, GH #214): PiAudio reading QEMU's WAV stream. Windows has
# no FIFOs, so they live apart from audio_test, whose count is the same on
# every OS.
if(NOT WIN32 AND NOT EMSCRIPTEN)
    add_executable(audio_posix_test audio/audio_posix_test.cpp)
    target_link_libraries(audio_posix_test PRIVATE jnext_audio)
    target_include_directories(audio_posix_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
    add_test(NAME audio_posix_tests COMMAND audio_posix_test)
endif()

add_executable(audio_capture_test audio/audio_capture_test.cpp)
target_link_libraries(audio_capture_test PRIVATE
    jnext_core jnext_cpu jnext_memory jnext_video
    jnext_audio jnext_port jnext_peripheral jnext_input
    jnext_save jnext_debug spdlog::spdlog zot_tzx ZLIB::ZLIB)
target_include_directories(audio_capture_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME audio_capture_tests COMMAND audio_capture_test)

add_executable(audio_gain_test audio/audio_gain_test.cpp)
target_link_libraries(audio_gain_test PRIVATE
    jnext_core jnext_cpu jnext_memory jnext_video
    jnext_audio jnext_port jnext_peripheral jnext_input
    jnext_save jnext_debug spdlog::spdlog zot_tzx ZLIB::ZLIB)
target_include_directories(audio_gain_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME audio_gain_tests COMMAND audio_gain_test)

add_executable(subsystem_gain_test audio/subsystem_gain_test.cpp)
target_link_libraries(subsystem_gain_test PRIVATE
    jnext_core jnext_cpu jnext_memory jnext_video
    jnext_audio jnext_port jnext_peripheral jnext_input
    jnext_save jnext_debug spdlog::spdlog zot_tzx ZLIB::ZLIB)
target_include_directories(subsystem_gain_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME subsystem_gain_tests COMMAND subsystem_gain_test)

# Log change-gate test (Task 24). Drives a real Emulator through the port path
# and counts the log lines NR 0x07 actually emits. Own binary: the natural home
# (nextreg_integration_test) has a local fmt() that collides with spdlog's fmt.
add_executable(log_gate_test core/log_gate_test.cpp)
target_link_libraries(log_gate_test PRIVATE
    jnext_core jnext_cpu jnext_memory jnext_video
    jnext_audio jnext_port jnext_peripheral jnext_input
    jnext_save jnext_debug spdlog::spdlog zot_tzx ZLIB::ZLIB)
target_include_directories(log_gate_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME log_gate_tests COMMAND log_gate_test)

# FFmpeg command-line construction (GH #56). Pure string building — links
# jnext_core only for VideoRecorder itself. Exercises BOTH the POSIX and the
# Windows dialect from whichever platform it runs on, which is the only part of
# the Windows recording fix that is testable on a Linux dev host.
add_executable(video_recorder_cmd_test core/video_recorder_cmd_test.cpp)
target_link_libraries(video_recorder_cmd_test PRIVATE
    jnext_core jnext_cpu jnext_memory jnext_video
    jnext_audio jnext_port jnext_peripheral jnext_input
    jnext_save jnext_debug spdlog::spdlog zot_tzx ZLIB::ZLIB)
target_include_directories(video_recorder_cmd_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
# The SF rows run the real recorder against a stand-in ffmpeg. It is a program
# (core/ffmpeg_stub.cpp), not a shell script, so the same stub exists on every
# OS (GH #214): the Windows recorder starts ffmpeg with CreateProcess. Not an
# add_test() -- a test-support binary, like row_id_fork_probe.
add_executable(ffmpeg_stub core/ffmpeg_stub.cpp)
add_dependencies(video_recorder_cmd_test ffmpeg_stub)
target_compile_definitions(video_recorder_cmd_test PRIVATE
    JNEXT_FFMPEG_STUB="$<TARGET_FILE:ffmpeg_stub>")
add_test(NAME video_recorder_cmd_tests COMMAND video_recorder_cmd_test)

# SF-08, 09, 11, 12, 13, split out of video_recorder_cmd_test: they record through the
# stand-in ffmpeg as a child process, which the WebAssembly build cannot start
# (`# os: native`).
if(NOT EMSCRIPTEN)
    add_executable(video_recorder_cmd_native_test core/video_recorder_cmd_native_test.cpp)
    target_link_libraries(video_recorder_cmd_native_test PRIVATE
        jnext_core jnext_cpu jnext_memory jnext_video
        jnext_audio jnext_port jnext_peripheral jnext_input
        jnext_save jnext_debug spdlog::spdlog zot_tzx ZLIB::ZLIB)
    target_include_directories(video_recorder_cmd_native_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
    add_dependencies(video_recorder_cmd_native_test ffmpeg_stub)
    target_compile_definitions(video_recorder_cmd_native_test PRIVATE
        JNEXT_FFMPEG_STUB="$<TARGET_FILE:ffmpeg_stub>")
    add_test(NAME video_recorder_cmd_native_tests COMMAND video_recorder_cmd_native_test)
endif()

# NEX loader screen-ingest test (issue #68). Drives the real
# NexLoader::load() + apply() against a real Emulator, so it pins the
# actual LoRes / HiRes / HiColour / ULA call sites in nex_loader.cpp and
# not a helper in isolation — hence the full subsystem link line.
add_executable(nex_loader_test core/nex_loader_test.cpp core/log_capture.cpp)
target_link_libraries(nex_loader_test PRIVATE
    jnext_core jnext_cpu jnext_memory jnext_video
    jnext_audio jnext_port jnext_peripheral jnext_input
    jnext_save jnext_debug spdlog::spdlog zot_tzx ZLIB::ZLIB)
target_include_directories(nex_loader_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
# NEXB-ENTRY-01/02 read the committed z88dk ground-truth fixtures.
target_compile_definitions(nex_loader_test PRIVATE
    JNEXT_Z88DK_FIXTURE_DIR="${CMAKE_SOURCE_DIR}/test/fixtures/z88dk")
add_test(NAME nex_loader_tests COMMAND nex_loader_test)

# NEX V1.3 format support (issue #162). Runtime-generated fixtures drive the
# real NexLoader::load() + apply() against a real Emulator, covering the new
# header fields, the three V1.3 screen kinds, the copper block, the CRC-32C
# and the loud refusal of screens the loader cannot size.
add_executable(nex_v13_test core/nex_v13_test.cpp)
target_link_libraries(nex_v13_test PRIVATE
    jnext_core jnext_cpu jnext_memory jnext_video
    jnext_audio jnext_port jnext_peripheral jnext_input
    jnext_save jnext_debug spdlog::spdlog zot_tzx ZLIB::ZLIB)
target_include_directories(nex_v13_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME nex_v13_tests COMMAND nex_v13_test)

# Extended/self-streaming NEX support (GH #29 / #84). Runtime-generated
# fixtures exercise the real loader, esxDOS hook, port-$EB stream diversion,
# companion-file sandbox and direct-load SD-card state.
add_executable(extended_nex_test core/extended_nex_test.cpp)
target_link_libraries(extended_nex_test PRIVATE
    jnext_core jnext_cpu jnext_memory jnext_video
    jnext_audio jnext_port jnext_peripheral jnext_input
    jnext_save jnext_debug spdlog::spdlog zot_tzx ZLIB::ZLIB)
target_include_directories(extended_nex_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME extended_nex_tests COMMAND extended_nex_test)

# TAP container validation. Runtime-generated fixtures drive the real
# TapLoader::load() and Emulator::load_tap(); what counts as malformed is
# libspectrum's TAP reader (the one FUSE uses).
add_executable(tap_loader_test core/tap_loader_test.cpp)
target_link_libraries(tap_loader_test PRIVATE
    jnext_core jnext_cpu jnext_memory jnext_video
    jnext_audio jnext_port jnext_peripheral jnext_input
    jnext_save jnext_debug spdlog::spdlog zot_tzx ZLIB::ZLIB)
target_include_directories(tap_loader_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME tap_loader_tests COMMAND tap_loader_test)

# TAPA-01..16 (automatic tape play/stop), moved out of tap_loader_test (GH #547
# stage 5) so each process is shorter; helpers in core/tap_loader_common.h.
add_executable(tap_loader_autoplay_test core/tap_loader_autoplay_test.cpp)
target_link_libraries(tap_loader_autoplay_test PRIVATE
    jnext_core jnext_cpu jnext_memory jnext_video
    jnext_audio jnext_port jnext_peripheral jnext_input
    jnext_save jnext_debug spdlog::spdlog zot_tzx ZLIB::ZLIB)
target_include_directories(tap_loader_autoplay_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME tap_loader_autoplay_tests COMMAND tap_loader_autoplay_test)

# GH #392 - programs inside .zip archives: the interchange ZIP reader and the
# program-archive layer. Fixtures are foreign-writer archives (test/fixtures/zip,
# regenerated by make-fixtures.sh) plus archives built in code (zip_fixture.h).
add_executable(program_archive_test core/program_archive_test.cpp)
target_link_libraries(program_archive_test PRIVATE
    jnext_core jnext_cpu jnext_memory jnext_video
    jnext_audio jnext_port jnext_peripheral jnext_input
    jnext_save jnext_debug spdlog::spdlog zot_tzx ZLIB::ZLIB)
target_include_directories(program_archive_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
target_compile_definitions(program_archive_test PRIVATE
    JNEXT_ZIP_FIXTURE_DIR="${CMAKE_SOURCE_DIR}/test/fixtures/zip")
add_test(NAME program_archive_tests COMMAND program_archive_test)

# GH #452 - the cycle-batching optimisations (HALT repeat batch, Copper unmet-WAIT
# skip) are bit-identical to the per-slot, per-cycle paths. Two suites run the same
# machine with the switches off and on and compare video, audio and the whole
# save_state() stream after every frame: synthetic fixtures (halt_batch_equiv_test)
# and every NEX program the project keeps (halt_batch_corpus_1..8_test).
add_executable(halt_batch_equiv_test core/halt_batch_equiv_test.cpp)
target_link_libraries(halt_batch_equiv_test PRIVATE
    jnext_core jnext_cpu jnext_memory jnext_video
    jnext_audio jnext_port jnext_peripheral jnext_input
    jnext_save jnext_debug spdlog::spdlog zot_tzx ZLIB::ZLIB)
target_include_directories(halt_batch_equiv_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME halt_batch_equiv_tests COMMAND halt_batch_equiv_test)

# The corpus is split over eight executables (one process over all 46 programs exceeds
# the suite time bound); each shard source owns its programs and row IDs.
add_executable(halt_batch_periph_test core/halt_batch_periph_test.cpp)
target_link_libraries(halt_batch_periph_test PRIVATE
    jnext_core jnext_cpu jnext_memory jnext_video
    jnext_audio jnext_port jnext_peripheral jnext_input
    jnext_save jnext_debug spdlog::spdlog zot_tzx ZLIB::ZLIB)
target_include_directories(halt_batch_periph_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME halt_batch_periph_tests COMMAND halt_batch_periph_test)

# GH #496 - the raster-poll batch (NR 0x1E/0x1F wait loops), same method: synthetic fixtures,
# the batch off vs on, video + audio + the whole save_state() stream after every frame.
add_executable(raster_poll_batch_test core/raster_poll_batch_test.cpp)
target_link_libraries(raster_poll_batch_test PRIVATE
    jnext_core jnext_cpu jnext_memory jnext_video
    jnext_audio jnext_port jnext_peripheral jnext_input
    jnext_save jnext_debug spdlog::spdlog zot_tzx ZLIB::ZLIB)
target_include_directories(raster_poll_batch_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME raster_poll_batch_tests COMMAND raster_poll_batch_test)

add_executable(raster_poll_batch_refuse_test core/raster_poll_batch_refuse_test.cpp)
target_link_libraries(raster_poll_batch_refuse_test PRIVATE
    jnext_core jnext_cpu jnext_memory jnext_video
    jnext_audio jnext_port jnext_peripheral jnext_input
    jnext_save jnext_debug spdlog::spdlog zot_tzx ZLIB::ZLIB)
target_include_directories(raster_poll_batch_refuse_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME raster_poll_batch_refuse_tests COMMAND raster_poll_batch_refuse_test)

add_executable(raster_poll_batch_observer_test core/raster_poll_batch_observer_test.cpp)
target_link_libraries(raster_poll_batch_observer_test PRIVATE
    jnext_platform
    jnext_core jnext_cpu jnext_memory jnext_video
    jnext_audio jnext_port jnext_peripheral jnext_input
    jnext_save jnext_debug spdlog::spdlog zot_tzx ZLIB::ZLIB)
target_include_directories(raster_poll_batch_observer_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME raster_poll_batch_observer_tests COMMAND raster_poll_batch_observer_test)

# RPB-15 of the above: it builds the real ThreadedEsp, which needs a worker thread (the WebAssembly
# build has none), so it runs on native builds only.
if(NOT EMSCRIPTEN)
    add_executable(raster_poll_batch_observer_native_test core/raster_poll_batch_observer_native_test.cpp)
    target_link_libraries(raster_poll_batch_observer_native_test PRIVATE
        jnext_platform
        jnext_core jnext_cpu jnext_memory jnext_video
        jnext_audio jnext_port jnext_peripheral jnext_input
        jnext_save jnext_debug spdlog::spdlog zot_tzx ZLIB::ZLIB)
    target_include_directories(raster_poll_batch_observer_native_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
    add_test(NAME raster_poll_batch_observer_native_tests COMMAND raster_poll_batch_observer_native_test)
endif()

add_executable(raster_poll_batch_switch_test core/raster_poll_batch_switch_test.cpp)
target_link_libraries(raster_poll_batch_switch_test PRIVATE
    jnext_core jnext_cpu jnext_memory jnext_video
    jnext_audio jnext_port jnext_peripheral jnext_input
    jnext_save jnext_debug spdlog::spdlog zot_tzx ZLIB::ZLIB)
target_include_directories(raster_poll_batch_switch_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME raster_poll_batch_switch_tests COMMAND raster_poll_batch_switch_test)

# The NextZXOS Guide viewer scenario boots NextZXOS from the SD image at run time (a suite of its own:
# its wall time is the boot's).
add_executable(raster_poll_batch_boot_test core/raster_poll_batch_boot_test.cpp)
target_link_libraries(raster_poll_batch_boot_test PRIVATE
    jnext_core jnext_cpu jnext_memory jnext_video
    jnext_audio jnext_port jnext_peripheral jnext_input
    jnext_save jnext_debug spdlog::spdlog zot_tzx ZLIB::ZLIB)
target_include_directories(raster_poll_batch_boot_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME raster_poll_batch_boot_tests COMMAND raster_poll_batch_boot_test)

# GH #496 - the costly-optimisation registry's parser and table invariants: pure logic, no emulator.
add_executable(costly_optimizations_test core/costly_optimizations_test.cpp)
target_include_directories(costly_optimizations_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME costly_optimizations_tests COMMAND costly_optimizations_test)

# GH #489 - the HALT batch with an ESP-01 or a debugger client attached. jnext_platform for
# emulator_cold_boot() (HBQ-63/64).
add_executable(halt_batch_observer_test core/halt_batch_observer_test.cpp)
target_link_libraries(halt_batch_observer_test PRIVATE
    jnext_platform
    jnext_core jnext_cpu jnext_memory jnext_video
    jnext_audio jnext_port jnext_peripheral jnext_input
    jnext_save jnext_debug spdlog::spdlog zot_tzx ZLIB::ZLIB)
target_include_directories(halt_batch_observer_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME halt_batch_observer_tests COMMAND halt_batch_observer_test)

# HBQ-60/63/64 of the above: they build the real ThreadedEsp, which needs a worker thread
# (the WebAssembly build has none), so they run on native builds only.
if(NOT EMSCRIPTEN)
    add_executable(halt_batch_observer_native_test core/halt_batch_observer_native_test.cpp)
    target_link_libraries(halt_batch_observer_native_test PRIVATE
        jnext_platform
        jnext_core jnext_cpu jnext_memory jnext_video
        jnext_audio jnext_port jnext_peripheral jnext_input
        jnext_save jnext_debug spdlog::spdlog zot_tzx ZLIB::ZLIB)
    target_include_directories(halt_batch_observer_native_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
    add_test(NAME halt_batch_observer_native_tests COMMAND halt_batch_observer_native_test)
endif()

# GH #489 - the call-stack tracker fed from the CPU's own M1 fetch buffer.
add_executable(call_stack_fetch_test core/call_stack_fetch_test.cpp)
target_link_libraries(call_stack_fetch_test PRIVATE
    jnext_core jnext_cpu jnext_memory jnext_video
    jnext_audio jnext_port jnext_peripheral jnext_input
    jnext_save jnext_debug spdlog::spdlog zot_tzx ZLIB::ZLIB)
target_include_directories(call_stack_fetch_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME call_stack_fetch_tests COMMAND call_stack_fetch_test)

# GH #498 - CallStack::reconstruct(): the frames already on the stack when tracking starts mid-run.
add_executable(call_stack_reconstruct_test core/call_stack_reconstruct_test.cpp)
target_link_libraries(call_stack_reconstruct_test PRIVATE
    jnext_core jnext_cpu jnext_memory jnext_video
    jnext_audio jnext_port jnext_peripheral jnext_input
    jnext_save jnext_debug spdlog::spdlog zot_tzx ZLIB::ZLIB)
target_include_directories(call_stack_reconstruct_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME call_stack_reconstruct_tests COMMAND call_stack_reconstruct_test)

# GH #498 - DebugState::pre_block_live(): the per-instruction armed() block skipped while idle.
add_executable(debug_pre_block_test core/debug_pre_block_test.cpp)
target_link_libraries(debug_pre_block_test PRIVATE
    jnext_core jnext_cpu jnext_memory jnext_video
    jnext_audio jnext_port jnext_peripheral jnext_input
    jnext_save jnext_debug spdlog::spdlog zot_tzx ZLIB::ZLIB)
target_include_directories(debug_pre_block_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME debug_pre_block_tests COMMAND debug_pre_block_test)

add_executable(halt_batch_boot_test core/halt_batch_boot_test.cpp)
target_link_libraries(halt_batch_boot_test PRIVATE
    jnext_core jnext_cpu jnext_memory jnext_video
    jnext_audio jnext_port jnext_peripheral jnext_input
    jnext_save jnext_debug spdlog::spdlog zot_tzx ZLIB::ZLIB)
target_include_directories(halt_batch_boot_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME halt_batch_boot_tests COMMAND halt_batch_boot_test)

# GH #558 (SDCOH-06) - a running NextZXOS finds a file the SD card manager's engine adds mid-run (a probe NEX's two F_OPENs).
if(NOT EMSCRIPTEN)   # a native suite: it copies a gigabyte card and boots NextZXOS from the host file system
add_executable(sdcard_live_change_test sdcard_live_change/sdcard_live_change_test.cpp)
target_link_libraries(sdcard_live_change_test PRIVATE
    jnext_platform jnext_core jnext_cpu jnext_memory jnext_video
    jnext_audio jnext_port jnext_peripheral jnext_input
    jnext_save jnext_debug spdlog::spdlog zot_tzx ZLIB::ZLIB)
target_include_directories(sdcard_live_change_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME sdcard_live_change_tests COMMAND sdcard_live_change_test)
endif()

# GH #499 - fast boot: the decision table (src/platform/fast_boot.h), the core window, a real boot.
add_executable(fast_boot_test platform/fast_boot_test.cpp)
target_link_libraries(fast_boot_test PRIVATE
    jnext_core jnext_cpu jnext_memory jnext_video
    jnext_audio jnext_port jnext_peripheral jnext_input
    jnext_save jnext_debug spdlog::spdlog zot_tzx ZLIB::ZLIB)
target_include_directories(fast_boot_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME fast_boot_tests COMMAND fast_boot_test)

add_executable(halt_batch_corpus_1_test core/halt_batch_corpus_1_test.cpp)
add_executable(halt_batch_corpus_2_test core/halt_batch_corpus_2_test.cpp)
add_executable(halt_batch_corpus_3_test core/halt_batch_corpus_3_test.cpp)
add_executable(halt_batch_corpus_4_test core/halt_batch_corpus_4_test.cpp)
add_executable(halt_batch_corpus_5_test core/halt_batch_corpus_5_test.cpp)
add_executable(halt_batch_corpus_6_test core/halt_batch_corpus_6_test.cpp)
add_executable(halt_batch_corpus_7_test core/halt_batch_corpus_7_test.cpp)
add_executable(halt_batch_corpus_8_test core/halt_batch_corpus_8_test.cpp)
# (literal add_executable lines: test/SuiteSources.pm resolves a suite's source from the literal)
foreach(n RANGE 1 8)
    target_link_libraries(halt_batch_corpus_${n}_test PRIVATE
        jnext_core jnext_cpu jnext_memory jnext_video
        jnext_audio jnext_port jnext_peripheral jnext_input
        jnext_save jnext_debug spdlog::spdlog zot_tzx ZLIB::ZLIB)
    target_include_directories(halt_batch_corpus_${n}_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
    target_compile_definitions(halt_batch_corpus_${n}_test PRIVATE
        JNEXT_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
    add_test(NAME halt_batch_corpus_${n}_tests COMMAND halt_batch_corpus_${n}_test)
endforeach()

# TZX container validation. Runtime-generated fixtures drive the real
# TzxLoader::load() and Emulator::load_tzx(); what counts as malformed is
# libspectrum's TZX reader (the one FUSE uses).
add_executable(tzx_loader_test core/tzx_loader_test.cpp)
target_link_libraries(tzx_loader_test PRIVATE
    jnext_core jnext_cpu jnext_memory jnext_video
    jnext_audio jnext_port jnext_peripheral jnext_input
    jnext_save jnext_debug spdlog::spdlog zot_tzx ZLIB::ZLIB)
target_include_directories(tzx_loader_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME tzx_loader_tests COMMAND tzx_loader_test)

# Tape SAVE to TZX / WAV (GH #89): the encoders, the edge-stream decoder, the
# recorder's files, and the tape-out capture through the real Emulator.
add_executable(tape_save_test core/tape_save_test.cpp)
target_link_libraries(tape_save_test PRIVATE
    jnext_core jnext_cpu jnext_memory jnext_video
    jnext_audio jnext_port jnext_peripheral jnext_input
    jnext_save jnext_debug spdlog::spdlog zot_tzx ZLIB::ZLIB)
target_include_directories(tape_save_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME tape_save_tests COMMAND tape_save_test)

# A loaded snapshot's interrupt mode reaches the IM latch behind NR 0xC0
# (.sna, .z80, .szx through the real Emulator::load_* paths).
add_executable(snapshot_im_test core/snapshot_im_test.cpp)
target_link_libraries(snapshot_im_test PRIVATE
    jnext_core jnext_cpu jnext_memory jnext_video
    jnext_audio jnext_port jnext_peripheral jnext_input
    jnext_save jnext_debug spdlog::spdlog zot_tzx ZLIB::ZLIB)
target_include_directories(snapshot_im_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME snapshot_im_tests COMMAND snapshot_im_test)

# GH #323 — a .sna/.szx/.z80 loads on the machine it was saved on: the single
# machine table, the loaders' in-place switch, and the +3 / AY / NTSC
# state they restore.
add_executable(snapshot_machine_test core/snapshot_machine_test.cpp)
target_link_libraries(snapshot_machine_test PRIVATE
    jnext_core jnext_cpu jnext_memory jnext_video
    jnext_audio jnext_port jnext_peripheral jnext_input
    jnext_save jnext_debug spdlog::spdlog zot_tzx ZLIB::ZLIB)
target_include_directories(snapshot_machine_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME snapshot_machine_tests COMMAND snapshot_machine_test)

# GH #381 - POK trainer files: the .pok parser and the session that applies and
# removes trainers through the debugger backend (src/platform/pok_trainers.*).
# No Qt (so it runs in the SDL-only and the Windows builds too); a real Emulator
# and Debugger, built like debugger_backend_test (no ROM, no SD image).
add_executable(pok_trainers_test platform/pok_trainers_test.cpp)
target_link_libraries(pok_trainers_test PRIVATE
    jnext_platform
    jnext_core jnext_cpu jnext_memory jnext_video
    jnext_audio jnext_port jnext_peripheral jnext_input
    jnext_save jnext_debug spdlog::spdlog zot_tzx ZLIB::ZLIB)
target_include_directories(pok_trainers_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME pok_trainers_tests COMMAND pok_trainers_test)

# GH #555 - the live SD card change takes and drops the image lock (Emulator::change_sd_card).
if(NOT EMSCRIPTEN)
    add_executable(sdcard_swap_lock_test platform/sdcard_swap_lock_test.cpp)
    target_link_libraries(sdcard_swap_lock_test PRIVATE
        jnext_core jnext_cpu jnext_memory jnext_video
        jnext_audio jnext_port jnext_peripheral jnext_input
        jnext_save jnext_debug spdlog::spdlog zot_tzx ZLIB::ZLIB)
    target_include_directories(sdcard_swap_lock_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
    add_test(NAME sdcard_swap_lock_tests COMMAND sdcard_swap_lock_test)
endif()

# GH #555 - fatal start-up errors in a message box (src/platform/startup_report.*): no machine, no Qt.
add_executable(startup_report_test platform/startup_report_test.cpp)
target_link_libraries(startup_report_test PRIVATE jnext_platform jnext_core spdlog::spdlog)
target_include_directories(startup_report_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
target_compile_definitions(startup_report_test PRIVATE JNEXT_MAIN_CPP="${CMAKE_SOURCE_DIR}/src/main.cpp")
add_test(NAME startup_report_tests COMMAND startup_report_test)

# GH #548 - the --debugger / --break-at startup stop (src/platform/startup_stop.*): a real
# Emulator and Debugger, no Qt and no SD image, built like pok_trainers_test.
add_executable(startup_stop_test platform/startup_stop_test.cpp)
target_link_libraries(startup_stop_test PRIVATE
    jnext_platform
    jnext_core jnext_cpu jnext_memory jnext_video
    jnext_audio jnext_port jnext_peripheral jnext_input
    jnext_save jnext_debug spdlog::spdlog zot_tzx ZLIB::ZLIB)
target_include_directories(startup_stop_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
target_compile_definitions(startup_stop_test PRIVATE
    JNEXT_TAPE_FIXTURE_DIR="${CMAKE_SOURCE_DIR}/test/fixtures/z88dk/v2.4/sccz80-tape")
# main() holds some fifty rows, each with its own Rig (a machine, a debugger and a client); the 8 MB
# reserve above overflowed at startup under wine once the suite passed 40 rows. 16 MB for this one.
if(WIN32)
    target_link_options(startup_stop_test PRIVATE -Wl,--stack,16777216)
endif()
add_test(NAME startup_stop_tests COMMAND startup_stop_test)

# CLI option table / man page alignment (issue #43). Header-only table under
# test (src/core/cli_options.h) — no emulator core needed. The three paths are
# baked in at configure time so the suite works from any working directory
# (ctest runs it from the build tree). It also shells out to the built jnext
# binary, which `cmake --build build` always produces alongside it.
add_executable(cli_options_test core/cli_options_test.cpp)
# GH #417: CLI-SET-01/02 read the key table (src/platform/config_keys.h).
target_link_libraries(cli_options_test PRIVATE
    jnext_platform jnext_core jnext_cpu jnext_memory jnext_video
    jnext_audio jnext_port jnext_peripheral jnext_input
    jnext_save jnext_debug spdlog::spdlog zot_tzx ZLIB::ZLIB)
target_include_directories(cli_options_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
target_compile_definitions(cli_options_test PRIVATE
    JNEXT_MAN_SRC="${CMAKE_SOURCE_DIR}/doc/man/jnext.1.md"
    JNEXT_MAIN_SRC="${CMAKE_SOURCE_DIR}/src/main.cpp"
    # The user guide's generated option page (GH #213) — CLI-DOC-06.
    JNEXT_GUIDE_CLI_SRC="${CMAKE_SOURCE_DIR}/src/doc/user-guide/appendix-a-reference/01-command-line-options.md")
add_test(NAME cli_options_tests COMMAND cli_options_test)

# The rows of the same family that run the built jnext binary as a child process
# (split out of cli_options_test): a WebAssembly module starts no processes, so
# the suite is `# os: native` and absent there.
if(NOT EMSCRIPTEN)
    add_executable(cli_options_native_test core/cli_options_native_test.cpp)
    target_link_libraries(cli_options_native_test PRIVATE
        jnext_platform jnext_core jnext_cpu jnext_memory jnext_video
        jnext_audio jnext_port jnext_peripheral jnext_input
        jnext_save jnext_debug spdlog::spdlog zot_tzx ZLIB::ZLIB)
    target_include_directories(cli_options_native_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
    target_compile_definitions(cli_options_native_test PRIVATE
        JNEXT_BINARY="$<TARGET_FILE:jnext>")
    add_dependencies(cli_options_native_test jnext)
    add_test(NAME cli_options_native_tests COMMAND cli_options_native_test)
endif()

# GH #417 - the table of jnext.conf keys (src/platform/config_keys.h), its setter and
# the debugger-key override. Qt-free: it builds, and runs, in the SDL-only and
# Windows trees too.
add_executable(config_keys_test platform/config_keys_test.cpp)
target_link_libraries(config_keys_test PRIVATE
    jnext_platform jnext_core jnext_cpu jnext_memory jnext_video
    jnext_audio jnext_port jnext_peripheral jnext_input
    jnext_save jnext_debug spdlog::spdlog zot_tzx ZLIB::ZLIB)
target_include_directories(config_keys_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME config_keys_tests COMMAND config_keys_test)

# Logging level-policy test (Task 24). Host-side tooling; no VHDL oracle.
add_executable(log_test core/log_test.cpp)
target_link_libraries(log_test PRIVATE spdlog::spdlog)
target_include_directories(log_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
# LOG-08/09 diff Log::SUBSYSTEMS against the man page's LOGGING list, the same
# both-ways check cli_options_test applies to the flag set (GH #25 branch 4).
target_compile_definitions(log_test PRIVATE
    JNEXT_MAN_SRC="${CMAKE_SOURCE_DIR}/doc/man/jnext.1.md"
    # LOG-20 reads main.cpp to prove the sink policy is applied before the
    # first log line (GH #235). Same trick as cli_options_test.
    JNEXT_MAIN_SRC="${CMAKE_SOURCE_DIR}/src/main.cpp")
add_test(NAME log_tests COMMAND log_test)

# Audio-clock pacing test (issue #7 / Task 23). Header-only policy under test
# (src/platform/audio_pacing.h) — no SDL, no emulator core needed.
add_executable(audio_pacing_test audio/audio_pacing_test.cpp)
target_include_directories(audio_pacing_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME audio_pacing_tests COMMAND audio_pacing_test)

# Device-boundary audio fill/hold policy test (GH #208). Header-only policy
# under test (src/platform/audio_fill.h) — no SDL, no emulator core needed.
add_executable(audio_fill_test platform/audio_fill_test.cpp)
target_include_directories(audio_fill_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME audio_fill_tests COMMAND audio_fill_test)

# Present-cadence accounting test (issue #9 / Task 63). Header-only accounting
# under test (src/platform/present_cadence.h) — no Qt, no SDL, no emulator core.
add_executable(present_cadence_test platform/present_cadence_test.cpp)
target_include_directories(present_cadence_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME present_cadence_tests COMMAND present_cadence_test)

# Screenshot output formats, auto-naming and write failures (GH #18, #19).
# Host-side file behaviour only: which extension means which format, what an
# auto-generated name looks like, and that a write that did not happen is
# reported. Needs jnext_core (the writers — src/core/screenshot.cpp since
# GH #276 B4, reached through jnext_platform) and jnext_video (a real Ula for
# the .SCR dispatch row); no Qt, no SDL frontend.
add_executable(screenshot_test platform/screenshot_test.cpp)
# GH #214: the screenshot code lives in jnext_core, which this suite reaches
# only through jnext_platform and which is what references Ula. On the MinGW
# link (GNU ld scans archives once, in order) core therefore came AFTER video
# and memory, so ula.cpp.obj was extracted too late for its Mmu symbols to
# resolve. Naming core before them puts video and memory behind it.
target_link_libraries(screenshot_test PRIVATE
    jnext_platform jnext_core jnext_video jnext_memory)
target_include_directories(screenshot_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME screenshot_tests COMMAND screenshot_test)

# GH #492 - the bug report writer: a machine (no card, and a synthetic card), the debugger
# facade, the zip it writes. Links the whole emulator like no_sdcard_test, plus jnext_platform
# for the writer; ${CMAKE_SOURCE_DIR} for the vendored JSON header.
# GH #657 - the +3 floppy interface in the emulator: a real Emulator, disks made by code, the bug
# report writer (jnext_platform).
add_executable(plus3_floppy_test peripheral/plus3_floppy_test.cpp)
target_link_libraries(plus3_floppy_test PRIVATE
    jnext_platform jnext_core jnext_cpu jnext_memory jnext_video
    jnext_audio jnext_port jnext_peripheral jnext_input
    jnext_save jnext_debug spdlog::spdlog zot_tzx ZLIB::ZLIB)
target_include_directories(plus3_floppy_test PRIVATE ${CMAKE_SOURCE_DIR}/src ${CMAKE_SOURCE_DIR})
add_test(NAME plus3_floppy_tests COMMAND plus3_floppy_test)

add_executable(bug_report_test platform/bug_report_test.cpp)
target_link_libraries(bug_report_test PRIVATE
    jnext_platform jnext_core jnext_cpu jnext_memory jnext_video
    jnext_audio jnext_port jnext_peripheral jnext_input
    jnext_save jnext_debug spdlog::spdlog zot_tzx ZLIB::ZLIB)
target_include_directories(bug_report_test PRIVATE ${CMAKE_SOURCE_DIR}/src ${CMAKE_SOURCE_DIR})
add_test(NAME bug_report_tests COMMAND bug_report_test)

# GH #492 stage 3 - the viewer (tools/jnext-bug-view.py): reports built in memory, the viewer run as
# `python3 -I` in a child with a minimal environment. Forks python3: POSIX only (os: posix in the manifest).
if(NOT WIN32 AND NOT EMSCRIPTEN)
    add_executable(bug_view_test platform/bug_view_test.cpp)
    target_link_libraries(bug_view_test PRIVATE
        jnext_platform jnext_core jnext_cpu jnext_memory jnext_video
        jnext_audio jnext_port jnext_peripheral jnext_input
        jnext_save jnext_debug spdlog::spdlog zot_tzx ZLIB::ZLIB)
    target_include_directories(bug_view_test PRIVATE ${CMAKE_SOURCE_DIR}/src ${CMAKE_SOURCE_DIR})
    target_compile_definitions(bug_view_test PRIVATE JNEXT_TOOLS_DIR="${CMAKE_SOURCE_DIR}/tools")
    add_test(NAME bug_view_tests COMMAND bug_view_test)
endif()

# Superseded-composite render-skip policy test (issue #9 / Task 63). Header-only
# decision helper under test (src/platform/render_policy.h) — no Qt, no SDL,
# no emulator core.
add_executable(render_policy_test platform/render_policy_test.cpp)
target_include_directories(render_policy_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME render_policy_tests COMMAND render_policy_test)

# Missed-capture cause (GH #622): header-only message composer and first-wins
# recorder (src/platform/run_end.h) — no Qt, no SDL, no emulator core.
add_executable(run_end_test platform/run_end_test.cpp)
target_include_directories(run_end_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME run_end_tests COMMAND run_end_test)

# Shared frontend cold-boot sequence (issue #40). The driver under test
# (src/platform/emulator_boot.h) owns the ORDER of a cold boot for BOTH
# frontends, so the order is what the suite pins; the frontend steps are
# supplied as recording test doubles. Needs the emulator core (it really
# reconstructs a machine), but no Qt and no SDL.
add_executable(emulator_boot_test platform/emulator_boot_test.cpp)
target_link_libraries(emulator_boot_test PRIVATE
    jnext_core jnext_cpu jnext_memory jnext_video
    jnext_audio jnext_port jnext_peripheral jnext_input
    jnext_save jnext_debug spdlog::spdlog zot_tzx ZLIB::ZLIB)
target_include_directories(emulator_boot_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME emulator_boot_tests COMMAND emulator_boot_test)

# EB-18a..d, split out of emulator_boot_test: a live emulated ESP runs on a worker thread,
# which the WebAssembly build does not have (`# os: native`).
if(NOT EMSCRIPTEN)
    add_executable(emulator_boot_native_test platform/emulator_boot_native_test.cpp)
    target_link_libraries(emulator_boot_native_test PRIVATE
        jnext_core jnext_cpu jnext_memory jnext_video
        jnext_audio jnext_port jnext_peripheral jnext_input
        jnext_save jnext_debug spdlog::spdlog zot_tzx ZLIB::ZLIB)
    target_include_directories(emulator_boot_native_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
    add_test(NAME emulator_boot_native_tests COMMAND emulator_boot_native_test)
endif()

# Preferences "Apply" decision policy (issue #40). Pure decision helper under
# test (src/gui/preferences_apply_policy.h) — header-only, no Qt, so the rule
# that decides whether an Apply may restart the machine is reachable by CI even
# though MainWindow itself is not (Task 91). Registered unconditionally for
# that reason: it needs nothing from the Qt UI build.
add_executable(preferences_apply_policy_test gui/preferences_apply_policy_test.cpp)
target_include_directories(preferences_apply_policy_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME preferences_apply_policy_tests COMMAND preferences_apply_policy_test)

# Full-screen state sync and macOS window size lock (GH #404). Pure decision
# helper under test (src/gui/fullscreen_sync.h) -- header-only, no Qt, so the
# rule MainWindow applies on macOS is reachable from Linux CI. Registered
# unconditionally, like preferences_apply_policy_test.
add_executable(fullscreen_sync_test gui/fullscreen_sync_test.cpp)
target_include_directories(fullscreen_sync_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME fullscreen_sync_tests COMMAND fullscreen_sync_test)

# File > Recent Files list logic (GH #406). Pure helper under test
# (src/gui/recent_files.h) -- header-only, no Qt, so push/dedup/cap/remove and
# the load-dialog seed are reachable from every OS's SDL-only run. Registered
# unconditionally, like fullscreen_sync_test.
add_executable(recent_files_test gui/recent_files_test.cpp)
target_include_directories(recent_files_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME recent_files_tests COMMAND recent_files_test)

# RECF-17 (symlink dedup) needs a symbolic link, which Windows (and wine) cannot
# create: POSIX only, `# os: posix` in unit-tests.conf (GH #214).
if(NOT WIN32 AND NOT EMSCRIPTEN)
    add_executable(recent_files_posix_test gui/recent_files_posix_test.cpp)
    target_include_directories(recent_files_posix_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
    add_test(NAME recent_files_posix_tests COMMAND recent_files_posix_test)
endif()

# Debugger window attachment geometry (issue #39). Pure placement helper under
# test (src/debugger/window_attach.h) — header-only, no Qt, so the arithmetic
# that decides where the debugger window lands (and the rule that it must NOT
# be moved on a window system that would drop the move) is reachable by CI even
# though DebuggerWindow itself is not (Task 91). Registered unconditionally: it
# needs nothing from the debugger build, only the header.
add_executable(window_attach_test debugger/window_attach_test.cpp)
target_include_directories(window_attach_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
# WA-32 reads the Qt-side source: the persistence contract it pins lives in
# give_up_on_attachment(), which no pure row can reach (same reason
# cli_options_test bakes in JNEXT_MAIN_SRC).
target_compile_definitions(window_attach_test PRIVATE
    JNEXT_DEBUGGER_WINDOW_SRC="${CMAKE_SOURCE_DIR}/src/debugger/debugger_window.cpp")
add_test(NAME window_attach_tests COMMAND window_attach_test)

# Debugger dockable-panel layout grammar (GH #377 stage 1). Pure model
# (src/debugger/dock_layout.h), header-only, no Qt: registered unconditionally
# like window_attach_test.
add_executable(dock_layout_test debugger/dock_layout_test.cpp)
target_include_directories(dock_layout_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME dock_layout_tests COMMAND dock_layout_test)

# Debugger CPU panel T-state counter (GH #369). Pure start-point / accumulate
# policy (src/debugger/tstate_counter.h), header-only, no Qt: registered
# unconditionally like window_attach_test.
add_executable(tstate_counter_test debugger/tstate_counter_test.cpp)
target_include_directories(tstate_counter_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME tstate_counter_tests COMMAND tstate_counter_test)

# Debugger CPU panel register-edit policy (GH #368): field table, text parsing,
# flag toggle, refusal text (src/debugger/reg_edit.h), no Qt. Registered
# unconditionally; links jnext_debug for SymbolTable.
add_executable(reg_edit_test debugger/reg_edit_test.cpp)
target_link_libraries(reg_edit_test PRIVATE jnext_debug)
target_include_directories(reg_edit_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME reg_edit_tests COMMAND reg_edit_test)

# Debugger view back/forward history (GH #366): src/debugger/nav_history.h, header-only, no Qt.
add_executable(nav_history_test debugger/nav_history_test.cpp)
target_include_directories(nav_history_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME nav_history_tests COMMAND nav_history_test)

# Pointer-capture motion policy (issue #37). Pure decision helper under test
# (src/platform/pointer_capture.h) — no Qt, no SDL, so the logic the frontend
# ships is reachable by CI even though its event handler is not.
add_executable(pointer_capture_test platform/pointer_capture_test.cpp)
target_include_directories(pointer_capture_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME pointer_capture_tests COMMAND pointer_capture_test)

# Frame-deadline scheduler test (issue #9 / Task 63). Header-only pacing policy
# under test (src/platform/frame_deadline.h) — no Qt, no SDL, no emulator core.
add_executable(frame_deadline_test platform/frame_deadline_test.cpp)
target_include_directories(frame_deadline_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME frame_deadline_tests COMMAND frame_deadline_test)

# Tick-delivery statistics test (issue #9 / Task 63). Header-only accumulators
# under test (src/platform/tick_stats.h) — no Qt, no SDL, no emulator core.
# Discriminates the four issue-#9 mechanisms (late callbacks / slow emulation /
# slow paint / audio-queue starvation) behind the per-second `ticks:` line.
add_executable(frame_sequencer_test platform/frame_sequencer_test.cpp)
target_include_directories(frame_sequencer_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME frame_sequencer_tests COMMAND frame_sequencer_test)

# The files jnext writes for an output option, reported to the browser page (GH #553). Header-only hook.
add_executable(output_files_test core/output_files_test.cpp)
target_include_directories(output_files_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME output_files_tests COMMAND output_files_test)

add_executable(tick_stats_test platform/tick_stats_test.cpp)
target_include_directories(tick_stats_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME tick_stats_tests COMMAND tick_stats_test)

# Achieved-vs-requested speed report (issue #120). Header-only policy under
# test (src/platform/speed_report.h) — no Qt, no SDL, no emulator core.
add_executable(speed_report_test platform/speed_report_test.cpp)
target_include_directories(speed_report_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME speed_report_tests COMMAND speed_report_test)

# Host key minimum-hold latch (issue #120). Header-only policy under test
# (src/platform/host_key_latch.h) — no Qt, no SDL, no emulator core.
# GH #268 — the WIRE-* rows drive the REAL SdlInput::poll() with a real
# SDL_EVENT_WINDOW_FOCUS_LOST pushed onto SDL's own queue, so the SDL half of
# the focus-loss fix rests on a test rather than on reading a `case` label.
# sdl_input.cpp is compiled in DIRECTLY rather than linking jnext_platform:
# the translation unit's only dependency is SDL3 itself, and pulling the whole
# platform library in would drag the emulator core behind it for one seam.
# Only SDL_INIT_EVENTS is used, so this needs no display and the suite stays
# ungated — which matters, because host_hotkey_test is Qt-only and an SDL-only
# build would otherwise have no coverage of this at all.
add_executable(host_key_latch_test platform/host_key_latch_test.cpp
                                   ${CMAKE_SOURCE_DIR}/src/platform/sdl_input.cpp)
target_include_directories(host_key_latch_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
target_link_libraries(host_key_latch_test PRIVATE ${JNEXT_SDL3_TARGET})
add_test(NAME host_key_latch_tests COMMAND host_key_latch_test)

# GH #364 — SIGINT/SIGTERM as a quit request. fork()s, and the signals under
# test have no Windows counterpart, so POSIX-only (`# os: posix` in the
# manifest). quit_signal.cpp is compiled in directly, like sdl_input.cpp above:
# its only dependency is the C library, and SDL3 is linked for the QSIG-07..09
# rows that prove the handler wins over SDL's. SDL_INIT_EVENTS only: no display.
if(NOT WIN32 AND NOT EMSCRIPTEN)
    add_executable(quit_signal_test platform/quit_signal_test.cpp
                                    ${CMAKE_SOURCE_DIR}/src/platform/quit_signal.cpp)
    target_include_directories(quit_signal_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
    target_link_libraries(quit_signal_test PRIVATE ${JNEXT_SDL3_TARGET})
    add_test(NAME quit_signal_tests COMMAND quit_signal_test)
endif()

# GH #365 — the SDL pointer-release route (src/platform/sdl_pointer_release.h)
# driven through the REAL SdlInput::poll(), exactly like host_key_latch_test.
# sdl_input.cpp compiled in directly; SDL_INIT_EVENTS only, so ungated.
add_executable(sdl_pointer_release_test platform/sdl_pointer_release_test.cpp
                                        ${CMAKE_SOURCE_DIR}/src/platform/sdl_input.cpp)
target_include_directories(sdl_pointer_release_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
target_link_libraries(sdl_pointer_release_test PRIVATE ${JNEXT_SDL3_TARGET})
add_test(NAME sdl_pointer_release_tests COMMAND sdl_pointer_release_test)

# The SDL upgrade offer's button mapping: which choice each button of the message box means.
# The box needs a display, so only the mapping is tested; sdcard_upgrade_box.cpp is compiled in
# directly (SDL3 plus the core's distribution_title, nothing of the platform library).
add_executable(sdcard_upgrade_box_test platform/sdcard_upgrade_box_test.cpp
                                       ${CMAKE_SOURCE_DIR}/src/platform/sdcard_upgrade_box.cpp)
target_include_directories(sdcard_upgrade_box_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
target_link_libraries(sdcard_upgrade_box_test PRIVATE jnext_core ZLIB::ZLIB ${JNEXT_SDL3_TARGET})
add_test(NAME sdcard_upgrade_box_tests COMMAND sdcard_upgrade_box_test)

# GH #155 — the SDL window title names the version. Drives the real
# SdlDisplay::init() under SDL's dummy video driver: no display, ungated.
add_executable(sdl_window_title_test platform/sdl_window_title_test.cpp)
target_include_directories(sdl_window_title_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
target_link_libraries(sdl_window_title_test PRIVATE jnext_platform)
add_test(NAME sdl_window_title_tests COMMAND sdl_window_title_test)

# GH #594 — the SDL window follows the picture size (full border). The real SdlDisplay
# under the dummy video driver. Not for the browser build: its page owns the canvas.
if(NOT EMSCRIPTEN)
    add_executable(sdl_display_resize_test platform/sdl_display_resize_test.cpp)
    target_include_directories(sdl_display_resize_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
    target_link_libraries(sdl_display_resize_test PRIVATE jnext_platform)
    add_test(NAME sdl_display_resize_tests COMMAND sdl_display_resize_test)
endif()

# NMI source pipeline compliance test (Phase 1 scaffold + Wave A, 2026-04-24).
# See doc/design/TASK-NMI-SOURCE-PIPELINE-PLAN.md + doc/testing/
# NMI-PIPELINE-TEST-PLAN-DESIGN.md. Phase 1 carries RST-01; Wave A adds
# six NR02-* rows plus an Emulator integration row that writes NR 0x02
# via the real port path — so the link line widens to the full Emulator
# surface (mirrors uart_integration_test / ula_integration_test).
add_executable(nmi_test nmi/nmi_test.cpp)
target_link_libraries(nmi_test PRIVATE
    jnext_core jnext_cpu jnext_memory jnext_video
    jnext_audio jnext_port jnext_peripheral jnext_input
    jnext_save jnext_debug spdlog::spdlog zot_tzx ZLIB::ZLIB)
target_include_directories(nmi_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME nmi_tests COMMAND nmi_test)

# NMI source pipeline integration test (Phase 3, 2026-04-24).
# End-to-end rows proving the button / software-NMI chain composes
# correctly inside Emulator::execute_single_instruction: NmiSource
# FSM → /NMI edge → Z80 request_nmi → PC=0x0066 → DivMmc automap
# → RETN clears latches. Mirrors the uart_integration_test /
# ula_integration_test linkage.
add_executable(nmi_integration_test nmi/nmi_integration_test.cpp)
target_link_libraries(nmi_integration_test PRIVATE
    jnext_core jnext_cpu jnext_memory jnext_video
    jnext_audio jnext_port jnext_peripheral jnext_input
    jnext_save jnext_debug spdlog::spdlog zot_tzx ZLIB::ZLIB)
target_include_directories(nmi_integration_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME nmi_integration_tests COMMAND nmi_integration_test)

# GH #540 - --no-sdcard: the ROM-fetch report, DivMMC / Multiface held off, the
# NMI buttons and SD card changes refused, on an Emulator with no card.
add_executable(no_sdcard_test core/no_sdcard_test.cpp)
target_link_libraries(no_sdcard_test PRIVATE
    jnext_core jnext_cpu jnext_memory jnext_video
    jnext_audio jnext_port jnext_peripheral jnext_input
    jnext_save jnext_debug spdlog::spdlog zot_tzx ZLIB::ZLIB)
target_include_directories(no_sdcard_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME no_sdcard_tests COMMAND no_sdcard_test)

# Atic Atac Next regressions (GH #84): physical DivMMC ROM SRAM,
# stackless NMI, and post-RETN DivMMC/Multiface overlay timing.
# All fixtures are generated at runtime; no game data is shipped.
add_executable(atic_atac_nmi_test nmi/atic_atac_nmi_test.cpp)
target_link_libraries(atic_atac_nmi_test PRIVATE
    jnext_core jnext_cpu jnext_memory jnext_video
    jnext_audio jnext_port jnext_peripheral jnext_input
    jnext_save jnext_debug spdlog::spdlog zot_tzx ZLIB::ZLIB)
target_include_directories(atic_atac_nmi_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME atic_atac_nmi_tests COMMAND atic_atac_nmi_test)

# --inject entry-state test (GH #248). The CPU state an injected program
# starts from must describe THAT program: a `halted` latch left over from the
# displaced one (NextZXOS idles in a HALT) makes its first interrupt or NMI
# return one byte late. Needs a real Emulator to take a real interrupt.
add_executable(inject_test core/inject_test.cpp)
target_link_libraries(inject_test PRIVATE
    jnext_core jnext_cpu jnext_memory jnext_video
    jnext_audio jnext_port jnext_peripheral jnext_input
    jnext_save jnext_debug spdlog::spdlog zot_tzx ZLIB::ZLIB)
target_include_directories(inject_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME inject_tests COMMAND inject_test)

# Audio + NextREG integration test (Phase 2 Wave C, 2026-04-24)
# Hosts the 25 plan rows re-homed from audio_test.cpp that need a full
# Emulator + NextReg surface: NR 0x06 bits[1:0]/bit6 (PSG mode + speaker_beep),
# NR 0x08 bits 5/4/3/1/0 (stereo, speaker_en, dac_en, turbosound_en, issue2),
# NR 0x09 bits 7:5 (per-PSG mono), NR 0x2C/0x2D/0x2E (Soundrive mirrors),
# BP-10..13 beep composites, AUD-MX-03/MX-20/MX-22 exc_i gating,
# AUD-SD-17/IO-10 dac gate.
# Mirrors the uart_integration_test / ula_integration_test linkage.
add_executable(audio_nextreg_test audio/audio_nextreg_test.cpp)
target_link_libraries(audio_nextreg_test PRIVATE
    jnext_core jnext_cpu jnext_memory jnext_video
    jnext_audio jnext_port jnext_peripheral jnext_input
    jnext_save jnext_debug spdlog::spdlog zot_tzx ZLIB::ZLIB)
target_include_directories(audio_nextreg_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME audio_nextreg_tests COMMAND audio_nextreg_test)

# Audio + port-dispatch integration test (Phase 2 Wave B, 2026-04-24)
# Hosts the 17 plan rows re-homed from audio_test.cpp that need a full
# Emulator + NextReg + port-dispatch surface:
#   SD-10, SD-11, AUD-SD-12..AUD-SD-16 + AUD-SD-18 (DAC port decoding fan-in/out),
#   BP-01, BP-06    (port 0xFE dispatch into beeper/border),
#   IO-01..05       (AY FFFD/BFFD decoding + unmodelled reg-query/+3 aliases),
#   IO-11, IO-12    (port-to-channel fan-in + AY vs DAC conflict guard).
# Mirrors the uart_integration_test / ula_integration_test linkage.
add_executable(audio_port_dispatch_test audio/audio_port_dispatch_test.cpp)
target_link_libraries(audio_port_dispatch_test PRIVATE
    jnext_core jnext_cpu jnext_memory jnext_video
    jnext_audio jnext_port jnext_peripheral jnext_input
    jnext_save jnext_debug spdlog::spdlog zot_tzx ZLIB::ZLIB)
target_include_directories(audio_port_dispatch_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME audio_port_dispatch_tests COMMAND audio_port_dispatch_test)

# DMA subsystem compliance test
add_executable(dma_test dma/dma_test.cpp)
# GH #106: group 23 builds full Emulator instances (28 MHz DMA read-wait
# burst-duration rows), so dma_test links the same set as contention_test.
target_link_libraries(dma_test PRIVATE
    jnext_core jnext_cpu jnext_memory jnext_video
    jnext_audio jnext_port jnext_peripheral jnext_input
    jnext_save jnext_debug spdlog::spdlog zot_tzx ZLIB::ZLIB)
target_include_directories(dma_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME dma_tests COMMAND dma_test)

# Tilemap subsystem compliance test
add_executable(tilemap_test tilemap/tilemap_test.cpp)
target_link_libraries(tilemap_test PRIVATE jnext_video jnext_memory jnext_port jnext_peripheral jnext_debug)
target_include_directories(tilemap_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME tilemap_tests COMMAND tilemap_test)

# Tilemap mid-frame map/definition/default-attribute split regression.
add_executable(tilemap_fetch_split_test tilemap/tilemap_fetch_split_test.cpp)
target_link_libraries(tilemap_fetch_split_test PRIVATE
    jnext_core jnext_cpu jnext_memory jnext_video
    jnext_audio jnext_port jnext_peripheral jnext_input
    jnext_save jnext_debug spdlog::spdlog zot_tzx ZLIB::ZLIB)
target_include_directories(tilemap_fetch_split_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME tilemap_fetch_split_tests COMMAND tilemap_fetch_split_test)

# Contention Model compliance test (2026-04-24)
# Scaffolding commit: all 68 plan rows start as skip() pending the
# Phase A VHDL audit of ContentionModel. See
# doc/testing/CONTENTION-TEST-PLAN-DESIGN.md. Harness-only today; the
# bare-class tests (§4-§7, §12 Phase A) construct ContentionModel
# directly (jnext_memory), and the full-Emulator rows (§8 B, §9-§11,
# §13-§14) will link the full emulator stack at un-skip time. For the
# scaffolding commit we link the same full set up-front so the binary
# is ready for either tier without a CMake churn.
add_executable(contention_test contention/contention_test.cpp)
target_link_libraries(contention_test PRIVATE
    jnext_core jnext_cpu jnext_memory jnext_video
    jnext_audio jnext_port jnext_peripheral jnext_input
    jnext_save jnext_debug spdlog::spdlog zot_tzx ZLIB::ZLIB)
target_include_directories(contention_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME contention_tests COMMAND contention_test)

# Task 21 — CPU profiler unit test (Profiler class).
add_executable(profiler_test profiler/profiler_test.cpp)
target_link_libraries(profiler_test PRIVATE
    jnext_profiler jnext_memory jnext_peripheral jnext_port jnext_debug)
target_include_directories(profiler_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME profiler_tests COMMAND profiler_test)

# GH #203 — Step Out (F8): the check_step_out() predicate AND its wiring
# into the shared per-instruction body. The wiring half drives a real
# machine, so this links the emulator exactly as rewind_test does.
add_executable(step_out_test debug/step_out_test.cpp)
target_link_libraries(step_out_test PRIVATE
    jnext_core jnext_cpu jnext_memory jnext_video
    jnext_audio jnext_port jnext_peripheral jnext_input
    jnext_save jnext_debug spdlog::spdlog zot_tzx ZLIB::ZLIB)
target_include_directories(step_out_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME step_out_tests COMMAND step_out_test)

# CAP-SRC — source-level debugging: the source-map and compiler-symbol
# adapters (pure), and the backend's store, sidecars and source steps, which
# drive a real machine like step_out_test.
add_executable(source_map_test debug/source_map_test.cpp)
target_link_libraries(source_map_test PRIVATE
    jnext_core jnext_cpu jnext_memory jnext_video
    jnext_audio jnext_port jnext_peripheral jnext_input
    jnext_save jnext_debug spdlog::spdlog zot_tzx ZLIB::ZLIB)
target_include_directories(source_map_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
# SLDL-* (GH #375) load the committed sjasmplus SLD and --sym fixtures.
target_compile_definitions(source_map_test PRIVATE
    JNEXT_SJASMEQU_DIR="${CMAKE_SOURCE_DIR}/test/fixtures/sjasmequ")
# Z88FIX-01/02 (GH #343) check the committed z88dk ground-truth fixtures.
target_compile_definitions(source_map_test PRIVATE
    JNEXT_Z88DK_FIXTURE_DIR="${CMAKE_SOURCE_DIR}/test/fixtures/z88dk")
add_test(NAME source_map_tests COMMAND source_map_test)

# GH #389 (E23-26) - the skoolkit and Ghidra exports: the pure writers (SKCTL-*, GHSYM-*) and
# Debugger::export_skoolkit() / export_ghidra() on a real machine (SRCDBG-REX-*).
add_executable(reexport_test debug/reexport_test.cpp)
target_link_libraries(reexport_test PRIVATE
    jnext_core jnext_cpu jnext_memory jnext_video
    jnext_audio jnext_port jnext_peripheral jnext_input
    jnext_save jnext_debug spdlog::spdlog zot_tzx ZLIB::ZLIB)
target_include_directories(reexport_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME reexport_tests COMMAND reexport_test)

# GH #344 — the z88dk -debug map adapter (pure): the committed z88dk fixtures,
# and nodebug.map (a map with no line records).
add_executable(z88dk_map_test debug/z88dk_map_test.cpp)
target_link_libraries(z88dk_map_test PRIVATE
    jnext_core jnext_cpu jnext_memory jnext_video
    jnext_audio jnext_port jnext_peripheral jnext_input
    jnext_save jnext_debug spdlog::spdlog zot_tzx ZLIB::ZLIB)
target_include_directories(z88dk_map_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
target_compile_definitions(z88dk_map_test PRIVATE
    JNEXT_Z88DK_FIXTURE_DIR="${CMAKE_SOURCE_DIR}/test/fixtures/z88dk"
    JNEXT_ZDEBUGMAP_DIR="${CMAKE_SOURCE_DIR}/test/fixtures/zdebugmap"
    JNEXT_SJASMEQU_DIR="${CMAKE_SOURCE_DIR}/test/fixtures/sjasmequ"
    JNEXT_ROM_MAP="${CMAKE_SOURCE_DIR}/data/48rom.map")
add_test(NAME z88dk_map_tests COMMAND z88dk_map_test)
# GH #348 — the z88dk --list listing adapter (pure): the committed z88dk fixtures'
# listings and maps, and the listing text the rows build in z80asm's format.
add_executable(z88dk_lis_test debug/z88dk_lis_test.cpp)
target_link_libraries(z88dk_lis_test PRIVATE
    jnext_core jnext_cpu jnext_memory jnext_video
    jnext_audio jnext_port jnext_peripheral jnext_input
    jnext_save jnext_debug spdlog::spdlog zot_tzx ZLIB::ZLIB)
target_include_directories(z88dk_lis_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
target_compile_definitions(z88dk_lis_test PRIVATE
    JNEXT_Z88DK_FIXTURE_DIR="${CMAKE_SOURCE_DIR}/test/fixtures/z88dk")
add_test(NAME z88dk_lis_tests COMMAND z88dk_lis_test)
# GH #432 - the z88dk CDB record decoder (pure): verbatim records of the committed
# z88dk fixtures' maps, and every __CDBINFO__ record of every one of them.
# The decoder (std only) is compiled into the test itself, with the libstdc++ checked
# containers on this target only: an out-of-range access in it aborts the suite, and
# the shipped binary is not hardened by it (libc++ and other STLs ignore the macro).
add_executable(c_value_test debug/c_value_test.cpp)
target_link_libraries(c_value_test PRIVATE
    jnext_core jnext_cpu jnext_memory jnext_video
    jnext_audio jnext_port jnext_peripheral jnext_input
    jnext_save jnext_debug spdlog::spdlog zot_tzx ZLIB::ZLIB)
target_include_directories(c_value_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
target_compile_definitions(c_value_test PRIVATE
    JNEXT_Z88DK_FIXTURE_DIR="${CMAKE_SOURCE_DIR}/test/fixtures/z88dk")
add_test(NAME c_value_tests COMMAND c_value_test)
add_executable(cdb_record_test debug/cdb_record_test.cpp ${CMAKE_SOURCE_DIR}/src/debug/cdb_record.cpp)
target_include_directories(cdb_record_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
target_compile_definitions(cdb_record_test PRIVATE
    _GLIBCXX_ASSERTIONS
    JNEXT_Z88DK_FIXTURE_DIR="${CMAKE_SOURCE_DIR}/test/fixtures/z88dk")
add_test(NAME cdb_record_tests COMMAND cdb_record_test)
add_executable(source_debug_test debug/source_debug_test.cpp)
target_link_libraries(source_debug_test PRIVATE
    jnext_core jnext_cpu jnext_memory jnext_video
    jnext_audio jnext_port jnext_peripheral jnext_input
    jnext_save jnext_debug spdlog::spdlog zot_tzx ZLIB::ZLIB)
target_include_directories(source_debug_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
# SRCDBG-SYM-* (GH #375) load the committed sjasmplus SLD fixtures.
# SRCDBG-Z88-* (GH #344) load the committed z88dk fixtures and nodebug.map.
target_compile_definitions(source_debug_test PRIVATE
    JNEXT_SJASMEQU_DIR="${CMAKE_SOURCE_DIR}/test/fixtures/sjasmequ"
    JNEXT_SJASMCALLEE_DIR="${CMAKE_SOURCE_DIR}/test/fixtures/sjasmcallee"
    JNEXT_Z88DK_FIXTURE_DIR="${CMAKE_SOURCE_DIR}/test/fixtures/z88dk"
    JNEXT_ZDEBUGMAP_DIR="${CMAKE_SOURCE_DIR}/test/fixtures/zdebugmap")
add_test(NAME source_debug_tests COMMAND source_debug_test)
# The rows whose sidecar fixtures are POSIX file types (a socket, a symlink,
# a FIFO): Windows has none of them, so they live apart (GH #214).
if(NOT WIN32 AND NOT EMSCRIPTEN)
    add_executable(source_debug_posix_test debug/source_debug_posix_test.cpp)
    target_link_libraries(source_debug_posix_test PRIVATE
        jnext_core jnext_cpu jnext_memory jnext_video
        jnext_audio jnext_port jnext_peripheral jnext_input
        jnext_save jnext_debug spdlog::spdlog zot_tzx ZLIB::ZLIB)
    target_include_directories(source_debug_posix_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
    add_test(NAME source_debug_posix_tests COMMAND source_debug_posix_test)
endif()

# GH #276 B1 — the jnext::dbg::Debugger backend: the control verbs, the
# inspection/mutation surface, F1 (Mmu::peek) and F2 (the frame counter). Drives
# a real machine through run_frame() exactly as the frontends do, so it links the
# emulator like step_out_test. B5 grows this suite; B1 pins what B1 built.
add_executable(debugger_backend_test debug/debugger_backend_test.cpp)
# jnext_platform (GH #276 B4 M2): the HOST-* rows drive the real HeadlessApp, the
# loop owner that hosts the backend. No SDL window is opened (headless).
target_link_libraries(debugger_backend_test PRIVATE
    jnext_platform
    jnext_core jnext_cpu jnext_memory jnext_video
    jnext_audio jnext_port jnext_peripheral jnext_input
    jnext_save jnext_debug spdlog::spdlog zot_tzx ZLIB::ZLIB)
target_include_directories(debugger_backend_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
# SYM-14..18 (GH #352) load the committed z88dk -debug map fixtures; SYM-19..32
# (GH #390) the committed sjasmplus --sym / --exp ones, SYM-29/31/32 beside a z88dk map.
target_compile_definitions(debugger_backend_test PRIVATE
    JNEXT_ZDEBUGMAP_DIR="${CMAKE_SOURCE_DIR}/test/fixtures/zdebugmap"
    JNEXT_SJASMEQU_DIR="${CMAKE_SOURCE_DIR}/test/fixtures/sjasmequ"
    JNEXT_SJASMBREAK_DIR="${CMAKE_SOURCE_DIR}/test/fixtures/sjasmbreak")
add_test(NAME debugger_backend_tests COMMAND debugger_backend_test)

# GH #513 (epic #486 R1.1): the target seam. TGT-LOC rows pin the local facade;
# TGT-01..04 drive `Debugger(Target&)` over a fake target. Linked like
# debugger_backend_test.
add_executable(debug_target_test debug/debug_target_test.cpp)
target_link_libraries(debug_target_test PRIVATE
    jnext_platform
    jnext_core jnext_cpu jnext_memory jnext_video
    jnext_audio jnext_port jnext_peripheral jnext_input
    jnext_save jnext_debug spdlog::spdlog zot_tzx ZLIB::ZLIB)
target_include_directories(debug_target_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
target_compile_definitions(debug_target_test PRIVATE
    JNEXT_Z88DK_FIXTURE_DIR="${CMAKE_SOURCE_DIR}/test/fixtures/z88dk")
add_test(NAME debug_target_tests COMMAND debug_target_test)

# GH #529 - the debugger's audio introspection: the note helper (ANO), the
# invisibility of the debugger's audio features to the Z80 (AIZ) and
# Debugger::audio_state() (ADS). Drives a real machine, no ROM, no SD image.
add_executable(audio_debug_test debug/audio_debug_test.cpp)
target_link_libraries(audio_debug_test PRIVATE
    jnext_core jnext_cpu jnext_memory jnext_video
    jnext_audio jnext_port jnext_peripheral jnext_input
    jnext_save jnext_debug spdlog::spdlog zot_tzx ZLIB::ZLIB)
target_include_directories(audio_debug_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
# GH #538 - psg_fixture.bin and the Fuse recording of it (PSF-01..03): read in place, like program_archive_test.
target_compile_definitions(audio_debug_test PRIVATE
    JNEXT_AUDIO_FIXTURE_DIR="${CMAKE_SOURCE_DIR}/test/audio/fixtures")
add_test(NAME audio_debug_tests COMMAND audio_debug_test)

# GH #219 — --persistent-breakpoints: the armed()/active() split in DebugState
# and its wiring into the hot loop and the MMU watchpoint sites. Drives a real
# machine with the debugger INACTIVE, so it links the emulator like step_out_test.
add_executable(persistent_bp_test debug/persistent_bp_test.cpp)
target_link_libraries(persistent_bp_test PRIVATE
    jnext_core jnext_cpu jnext_memory jnext_video
    jnext_audio jnext_port jnext_peripheral jnext_input
    jnext_save jnext_debug spdlog::spdlog zot_tzx ZLIB::ZLIB)
target_include_directories(persistent_bp_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME persistent_bp_tests COMMAND persistent_bp_test)

# GH #644 — the magic script port: the line parser, and the port on a real machine.
add_executable(magic_script_test core/magic_script_test.cpp)
target_link_libraries(magic_script_test PRIVATE
    jnext_core jnext_cpu jnext_memory jnext_video
    jnext_audio jnext_port jnext_peripheral jnext_input
    jnext_save jnext_debug jnext_platform jnext_script spdlog::spdlog zot_tzx ZLIB::ZLIB)
target_include_directories(magic_script_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME magic_script_tests COMMAND magic_script_test)

# GH #222 — I/O watchpoints (WatchType::IO_READ / IO_WRITE): the port-address
# matching rule in BreakpointSet, and its wiring into PortDispatch::read/write.
# The wiring half runs real IN/OUT on a real machine, so it links the emulator
# exactly as persistent_bp_test does.
add_executable(io_watchpoint_test debug/io_watchpoint_test.cpp)
target_link_libraries(io_watchpoint_test PRIVATE
    jnext_core jnext_cpu jnext_memory jnext_video
    jnext_audio jnext_port jnext_peripheral jnext_input
    jnext_save jnext_debug spdlog::spdlog zot_tzx ZLIB::ZLIB)
target_include_directories(io_watchpoint_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME io_watchpoint_tests COMMAND io_watchpoint_test)
# GH #225 — breakpoint enable/disable: the per-breakpoint Enabled flag and the
# master switch in BreakpointSet, and what the hot loop's gates see through
# them. The behaviour half runs a real program on a real machine, so it links
# the emulator exactly as persistent_bp_test does.
add_executable(bp_enable_test debug/bp_enable_test.cpp)
target_link_libraries(bp_enable_test PRIVATE
    jnext_core jnext_cpu jnext_memory jnext_video
    jnext_audio jnext_port jnext_peripheral jnext_input
    jnext_save jnext_debug spdlog::spdlog zot_tzx ZLIB::ZLIB)
target_include_directories(bp_enable_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME bp_enable_tests COMMAND bp_enable_test)

# GH #221 — resume steps off the breakpoint it is standing on: the one-shot
# step-off arm in DebugState and its single consumer, run_frame()'s breakpoint
# gate. Drives a real machine through run_frame(), so it links like step_out_test.
add_executable(resume_step_off_test debug/resume_step_off_test.cpp)
target_link_libraries(resume_step_off_test PRIVATE
    jnext_core jnext_cpu jnext_memory jnext_video
    jnext_audio jnext_port jnext_peripheral jnext_input
    jnext_save jnext_debug spdlog::spdlog zot_tzx ZLIB::ZLIB)
target_include_directories(resume_step_off_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME resume_step_off_tests COMMAND resume_step_off_test)

# Task 60e — ResumeGuard: pure corruption-gate policy behind the debugger's
# single confirm_resume_if_corrupt() choke point. Header-only, no Qt/libs.
add_executable(resume_guard_test debug/resume_guard_test.cpp)
target_include_directories(resume_guard_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME resume_guard_tests COMMAND resume_guard_test)

# GH #278 WP1 — the lint row for "src/debug/ is Qt-free BY DIRECTORY": no Qt
# include directive and no *_qt.* file under src/debug/, and src/qt/ header-only
# with no Emulator. Reads the source tree, so the two paths are compile
# definitions (the cli_options_test idiom); no Qt, no libraries — it runs in the
# SDL-only tree too.
add_executable(debug_qt_free_test debug/debug_qt_free_test.cpp)
target_compile_definitions(debug_qt_free_test PRIVATE
    JNEXT_DEBUG_SRC_DIR="${CMAKE_SOURCE_DIR}/src/debug"
    JNEXT_QT_SRC_DIR="${CMAKE_SOURCE_DIR}/src/qt"
    JNEXT_DEBUGGER_SRC_DIR="${CMAKE_SOURCE_DIR}/src/debugger")
add_test(NAME debug_qt_free_tests COMMAND debug_qt_free_test)

# GH #22 — RasterState: the pure, Qt-free derivation behind the debugger's
# raster position / ULA fetch indicator. Needs jnext_video for VideoTiming's
# out-of-line init_timing(); everything else it touches is inline.
add_executable(raster_state_test debug/raster_state_test.cpp)
target_link_libraries(raster_state_test PRIVATE jnext_debug jnext_video spdlog::spdlog)
target_include_directories(raster_state_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME raster_state_tests COMMAND raster_state_test)

# GH #287 (epic #276, package T) — the debugger protocol servers' shared socket
# transport: remote::Server over the in-memory fake AND over the real socket
# layer on 127.0.0.1 port 0, and driven by Debugger::pump(). Qt-free, so it is
# declared `gate: none` and runs in both configurations. The pump rows need a
# real Debugger over a 48K Emulator, so it links the emulator like
# debugger_backend_test (minus jnext_platform: no loop owner is driven).
if(NOT EMSCRIPTEN)
    add_executable(remote_transport_test remote/remote_transport_test.cpp remote/dzrp_probe.cpp)
    target_link_libraries(remote_transport_test PRIVATE
        jnext_remote
        jnext_core jnext_cpu jnext_memory jnext_video
        jnext_audio jnext_port jnext_peripheral jnext_input
        jnext_save jnext_debug spdlog::spdlog zot_tzx ZLIB::ZLIB)
    target_include_directories(remote_transport_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
    add_test(NAME remote_transport_tests COMMAND remote_transport_test)
endif()

# GH #12 (epic #276, package D) — the DZRP adapter (DeZog Remote Protocol) over
# T's in-memory fake transport, on a real 48K / +3 / Next machine driven by
# Debugger::pump(). Qt-free, so it is declared `gate: none` and runs in both
# configurations. Links the emulator like remote_transport_test.
add_executable(dzrp_adapter_test remote/dzrp_adapter_test.cpp)
target_link_libraries(dzrp_adapter_test PRIVATE
    jnext_remote
    jnext_core jnext_cpu jnext_memory jnext_video
    jnext_audio jnext_port jnext_peripheral jnext_input
    jnext_save jnext_debug spdlog::spdlog zot_tzx ZLIB::ZLIB)
target_include_directories(dzrp_adapter_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME dzrp_adapter_tests COMMAND dzrp_adapter_test)
# GH #511 (epic #486) - the DZRP CLIENT: framing, session, profiles and the gate over memory links
# against scripted peers and a real DzrpServer. No socket anywhere, so it runs in every
# configuration, WebAssembly under node included; the TCP link rows are in remote_transport_test.
add_executable(dzrp_client_test remote/dzrp_client_test.cpp remote/dzrp_probe.cpp)
target_link_libraries(dzrp_client_test PRIVATE
    jnext_remote
    jnext_core jnext_cpu jnext_memory jnext_video
    jnext_audio jnext_port jnext_peripheral jnext_input
    jnext_save jnext_debug spdlog::spdlog zot_tzx ZLIB::ZLIB)
target_include_directories(dzrp_client_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME dzrp_client_tests COMMAND dzrp_client_test)
# GH #515 (epic #486) - DzrpTarget: a Debugger over a remote jnext, end to end over a memory link against
# the shipped DzrpServer on a real machine (and a scripted peer for the hostile rows), each scenario also
# run on a reference machine through the local facade. No socket anywhere, so it runs in every
# configuration, WebAssembly under node included. GH #522: fake_dezogif.cpp is the dezogif_ng test peer
# (a real jnext machine behind an in-memory listener: no socket, so no os gate).
add_executable(remote_target_test remote/remote_target_test.cpp remote/fake_dezogif.cpp remote/remote_probe.cpp remote/dzrp_probe.cpp)
target_link_libraries(remote_target_test PRIVATE
    jnext_platform
    jnext_remote
    jnext_core jnext_cpu jnext_memory jnext_video
    jnext_audio jnext_port jnext_peripheral jnext_input
    jnext_save jnext_debug spdlog::spdlog zot_tzx ZLIB::ZLIB)
target_include_directories(remote_target_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
target_compile_definitions(remote_target_test PRIVATE
    JNEXT_Z88DK_FIXTURE_DIR="${CMAKE_SOURCE_DIR}/test/fixtures/z88dk")
add_test(NAME remote_target_tests COMMAND remote_target_test)
# GH #517 (epic #486) - RemoteSession: one connection to a remote jnext's DZRP server (start, Ready, Failed, Lost,
# destruction, reconnect), over memory links against the shipped DzrpServer and a scripted peer. No socket (RSN-04's
# lookup is a seam), so it runs on every OS but WebAssembly (suite os: native).
if(NOT EMSCRIPTEN)   # its manifest line is '# os: native' (RSN-04 starts a real lookup thread)
    add_executable(remote_session_test remote/remote_session_test.cpp)
    target_link_libraries(remote_session_test PRIVATE
        jnext_remote
        jnext_core jnext_cpu jnext_memory jnext_video
        jnext_audio jnext_port jnext_peripheral jnext_input
        jnext_save jnext_debug spdlog::spdlog zot_tzx ZLIB::ZLIB)
    target_include_directories(remote_session_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
    add_test(NAME remote_session_tests COMMAND remote_session_test)
endif()
# dzrp_client_probe - test-support BINARY (GH #511), the R0.5 checkpoint tool a human runs against a
# real Next: not an add_test(), invisible to test/unit-tests.conf (the sdfile_tool pattern). It is not
# packaged and not built for WebAssembly.
if(NOT EMSCRIPTEN)
    add_executable(dzrp_client_probe remote/dzrp_client_probe.cpp remote/dzrp_probe.cpp)
    target_link_libraries(dzrp_client_probe PRIVATE jnext_remote spdlog::spdlog)
    target_include_directories(dzrp_client_probe PRIVATE ${CMAKE_SOURCE_DIR}/src)
endif()
# remote_target_probe - test-support BINARY (GH #518), the end-to-end driver of the debugger's remote stack
# (RemoteSession, DzrpTarget, Debugger) against another jnext: run by `remote-jnext-func`, not an add_test(),
# invisible to test/unit-tests.conf, not packaged, not built for WebAssembly. Its logic runs in-process in
# remote_target_test (RTP rows).
if(NOT EMSCRIPTEN)
    add_executable(remote_target_probe remote/remote_target_probe.cpp remote/remote_probe.cpp remote/dzrp_probe.cpp)
    target_link_libraries(remote_target_probe PRIVATE
        jnext_remote
        jnext_core jnext_cpu jnext_memory jnext_video
        jnext_audio jnext_port jnext_peripheral jnext_input
        jnext_save jnext_debug spdlog::spdlog zot_tzx ZLIB::ZLIB)
    target_include_directories(remote_target_probe PRIVATE ${CMAKE_SOURCE_DIR}/src)
endif()
# GH #545 - the browser page's debug channel: remote::PipeChannel (the second esp::EspListener,
# fed by the host) through the real Server, and DebugServers serving DZRP / ZRCP / GDB over it.
# Plain C++ with no socket, so it runs in every configuration, WebAssembly under node included.
add_executable(remote_pipe_test remote/remote_pipe_test.cpp)
target_link_libraries(remote_pipe_test PRIVATE
    jnext_platform jnext_remote
    jnext_core jnext_cpu jnext_memory jnext_video
    jnext_audio jnext_port jnext_peripheral jnext_input
    jnext_save jnext_debug spdlog::spdlog zot_tzx ZLIB::ZLIB)
target_include_directories(remote_pipe_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
# DBGS-CH-02 reads ZEsarUX 12.0's welcome from the committed ZRCP fixture.
target_compile_definitions(remote_pipe_test PRIVATE
    JNEXT_ZRCP_FIXTURE="${CMAKE_SOURCE_DIR}/test/fixtures/zrcp/zesarux-12.0-exchanges.txt")
add_test(NAME remote_pipe_tests COMMAND remote_pipe_test)
# GH #26 WP1 (epic #276 package S) — the debugger DSL's lexer, parser, load-time
# checks and the compile_expr / eval_expr library. Qt-free, so `gate: none`: it
# runs in both configurations. The evaluation rows need a real Debugger over a
# 48K Emulator, so it links the emulator like remote_transport_test.
if(NOT EMSCRIPTEN)
    add_executable(script_parse_test script/script_parse_test.cpp)
    target_link_libraries(script_parse_test PRIVATE
        jnext_script
        jnext_core jnext_cpu jnext_memory jnext_video
        jnext_audio jnext_port jnext_peripheral jnext_input
        jnext_save jnext_debug spdlog::spdlog zot_tzx ZLIB::ZLIB)
    target_include_directories(script_parse_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
    add_test(NAME script_parse_tests COMMAND script_parse_test)
endif()

# GH #26 WP2 — the DSL evaluator: the value model, variables, the snapshot
# stacks, interpolation and run-time errors, over a real Debugger (48K).
# Qt-free: `gate: none`.
if(NOT EMSCRIPTEN)
    add_executable(script_eval_test script/script_eval_test.cpp)
    target_link_libraries(script_eval_test PRIVATE
        jnext_script
        jnext_core jnext_cpu jnext_memory jnext_video
        jnext_audio jnext_port jnext_peripheral jnext_input
        jnext_save jnext_debug spdlog::spdlog zot_tzx ZLIB::ZLIB)
    target_include_directories(script_eval_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
    # EVAL-CVAR-* (GH #436) read C variables of the committed z88dk fixtures; -06 loads an SLD.
    target_compile_definitions(script_eval_test PRIVATE
        JNEXT_SJASMEQU_DIR="${CMAKE_SOURCE_DIR}/test/fixtures/sjasmequ"
        JNEXT_Z88DK_FIXTURE_DIR="${CMAKE_SOURCE_DIR}/test/fixtures/z88dk")
    add_test(NAME script_eval_tests COMMAND script_eval_test)
endif()

# GH #26 WP3 — the DSL engine: rules as backend subscriptions on a real
# machine (48K and Next), payloads, mutations, the frame-edge actions and the
# §3 worked scripts. Qt-free: `gate: none`.
if(NOT EMSCRIPTEN)
    add_executable(script_events_test script/script_events_test.cpp)
    target_link_libraries(script_events_test PRIVATE
        jnext_script
        jnext_core jnext_cpu jnext_memory jnext_video
        jnext_audio jnext_port jnext_peripheral jnext_input
        jnext_save jnext_debug spdlog::spdlog zot_tzx ZLIB::ZLIB)
    target_include_directories(script_events_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
    # The SCRIPT-HOST-MAP-* rows (GH #390) load the committed sjasmplus fixtures; the
    # SCRIPT-HOST-CN-* rows (GH #424) a committed z88dk map.
    target_compile_definitions(script_events_test PRIVATE
        JNEXT_SJASMEQU_DIR="${CMAKE_SOURCE_DIR}/test/fixtures/sjasmequ"
        JNEXT_Z88DK_FIXTURE_DIR="${CMAKE_SOURCE_DIR}/test/fixtures/z88dk")
    add_test(NAME script_events_tests COMMAND script_events_test)
endif()

# GH #376 - the Breakpoints panel's breakpoint file: the Qt-free codec between GUI
# breakpoints and `.jds` rules (src/script/bp_script.cpp), over a real Next
# Debugger. `gate: none`.
if(NOT EMSCRIPTEN)
    add_executable(bp_script_test script/bp_script_test.cpp)
    target_link_libraries(bp_script_test PRIVATE
        jnext_script
        jnext_core jnext_cpu jnext_memory jnext_video
        jnext_audio jnext_port jnext_peripheral jnext_input
        jnext_save jnext_debug spdlog::spdlog zot_tzx ZLIB::ZLIB)
    target_include_directories(bp_script_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
    add_test(NAME bp_script_tests COMMAND bp_script_test)
endif()

# GH #26 WP6 (#20) — the recorder: input edges, captures, header, warnings, a
# cold boot, and the record -> emit -> replay round trip on a fresh machine;
# ScriptHost's `--record-script`. Qt-free: `gate: none`.
if(NOT EMSCRIPTEN)
    add_executable(script_record_test script/script_record_test.cpp)
    target_link_libraries(script_record_test PRIVATE
        jnext_script
        jnext_core jnext_cpu jnext_memory jnext_video
        jnext_audio jnext_port jnext_peripheral jnext_input
        jnext_save jnext_debug spdlog::spdlog zot_tzx ZLIB::ZLIB)
    target_include_directories(script_record_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
    add_test(NAME script_record_tests COMMAND script_record_test)
endif()

# GH #281 (epic #276, package G) — the GDB Remote Serial Protocol adapter
# (z88dk-gdb) over T's in-memory fake transport, on a real 48K / +3 / Next
# machine driven by Debugger::pump(). Qt-free, so it is declared `gate: none`
# and runs in both configurations. Links the emulator like dzrp_adapter_test
# (its GDB-SES rows run the DZRP server beside it on one backend).
add_executable(gdb_rsp_test remote/gdb_rsp_test.cpp)
target_link_libraries(gdb_rsp_test PRIVATE
    jnext_remote
    jnext_core jnext_cpu jnext_memory jnext_video
    jnext_audio jnext_port jnext_peripheral jnext_input
    jnext_save jnext_debug spdlog::spdlog zot_tzx ZLIB::ZLIB)
target_include_directories(gdb_rsp_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
# GDB-MON-13 (GH #375) loads the committed sjasmplus SLD fixture; GDB-MON-14 (GH #424)
# a committed z88dk map.
target_compile_definitions(gdb_rsp_test PRIVATE
    JNEXT_SJASMEQU_DIR="${CMAKE_SOURCE_DIR}/test/fixtures/sjasmequ"
    JNEXT_Z88DK_FIXTURE_DIR="${CMAKE_SOURCE_DIR}/test/fixtures/z88dk")
add_test(NAME gdb_rsp_tests COMMAND gdb_rsp_test)

# GH #280 (epic #276, package Z) — the ZRCP adapter (the ZEsarUX remote command
# protocol) over T's in-memory fake transport, on a real 48K / Next machine
# driven by Debugger::pump(). Qt-free, so it is declared `gate: none` and runs
# in both configurations. Links the emulator like dzrp_adapter_test.
add_executable(zrcp_adapter_test remote/zrcp_adapter_test.cpp)
target_link_libraries(zrcp_adapter_test PRIVATE
    jnext_remote
    jnext_core jnext_cpu jnext_memory jnext_video
    jnext_audio jnext_port jnext_peripheral jnext_input
    jnext_save jnext_debug spdlog::spdlog zot_tzx ZLIB::ZLIB)
target_include_directories(zrcp_adapter_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
target_include_directories(zrcp_adapter_test PRIVATE "${CMAKE_BINARY_DIR}/generated")
# ZRCP-FIX-* replay the committed fixture of ZEsarUX 12.0's recorded bytes (WP-6).
# ZRCP-CVAR-* (GH #436) read C variables of the committed z88dk fixtures.
target_compile_definitions(zrcp_adapter_test PRIVATE
    JNEXT_ZRCP_FIXTURE="${CMAKE_SOURCE_DIR}/test/fixtures/zrcp/zesarux-12.0-exchanges.txt"
    JNEXT_Z88DK_FIXTURE_DIR="${CMAKE_SOURCE_DIR}/test/fixtures/z88dk")
add_test(NAME zrcp_adapter_tests COMMAND zrcp_adapter_test)

# OpenGL CRT display filter (doc/design/CRT-GL-FILTER.md) — the pure decision rules:
# style numbers, the fullscreen placement rule, the ARGB->GL byte order. No Qt, no GL,
# so it belongs to the SDL-only set too. crtemu.h is included for its declarations only.
add_executable(crt_shader_policy_test gui/crt_shader_policy_test.cpp)
target_include_directories(crt_shader_policy_test PRIVATE
    ${CMAKE_SOURCE_DIR}/src ${CMAKE_SOURCE_DIR}/third_party)
target_compile_definitions(crt_shader_policy_test PRIVATE
    JNEXT_CRTEMU_HEADER="${CMAKE_SOURCE_DIR}/third_party/crtemu/crtemu.h")
add_test(NAME crt_shader_policy_tests COMMAND crt_shader_policy_test)

# Task 66 — AppConfig (GUI preferences: QSettings-backed load/save,
# CLI-vs-saved-preference precedence). Needs jnext_gui (QSettings/QString
# usage in src/gui/app_config.*), so it is gated on ENABLE_QT_UI like the
# library itself. No display needed — only QSettings is exercised, always
# against a temp INI file, never the real user config.
if(ENABLE_QT_UI)
    # GH #268 — host_hotkey_test's H268-01/02/03 rows need the PLATFORM key
    # path (QTest::keyPress/keyRelease on a real QWindow): QMenuBar arms its
    # Alt navigation on the ShortcutOverride event, which QApplication::
    # sendEvent() does not produce, so a sendEvent-driven row cannot see the
    # defect at all. Found here, and not only inside the ENABLE_DEBUGGER block
    # below where the same find_package already lived, because ENABLE_QT_UI=ON
    # with ENABLE_DEBUGGER=OFF is one of the three build configurations and
    # failed to CONFIGURE without it. Idempotent: CMake tolerates the repeat.
    # Qt Test ships in the same qtbase devel package as Widgets, so this is not
    # a new dependency for any build that already compiles the Qt UI.
    find_package(Qt${JNEXT_QT_MAJOR} REQUIRED COMPONENTS Test)

    add_executable(app_config_test gui/app_config_test.cpp)
    target_link_libraries(app_config_test PRIVATE jnext_gui)
    target_include_directories(app_config_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
    add_test(NAME app_config_tests COMMAND app_config_test)

    add_executable(audio_gain_config_test gui/audio_gain_config_test.cpp)
    target_link_libraries(audio_gain_config_test PRIVATE jnext_gui)
    target_include_directories(audio_gain_config_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
    add_test(NAME audio_gain_config_tests COMMAND audio_gain_config_test)

    # GH #365 — the captured-mouse release gesture through the real MainWindow.
    add_executable(mouse_release_test gui/mouse_release_test.cpp)
    set_target_properties(mouse_release_test PROPERTIES AUTOMOC ON)
    target_link_libraries(mouse_release_test PRIVATE jnext_gui)
    target_include_directories(mouse_release_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
    add_test(NAME mouse_release_tests COMMAND mouse_release_test)

    add_executable(audio_gain_preferences_test gui/audio_gain_preferences_test.cpp)
    target_link_libraries(audio_gain_preferences_test PRIVATE jnext_gui)
    target_include_directories(audio_gain_preferences_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
    add_test(NAME audio_gain_preferences_tests COMMAND audio_gain_preferences_test)

    # Task 63 (issue #9) — EmulatorWidget's present-count gate: the rule that
    # decides what counts as a frame reaching the screen. Needs jnext_gui (a
    # real QWidget) so it is gated on ENABLE_QT_UI; no display needed, main()
    # forces the offscreen QPA platform like the debugger suites.
    add_executable(present_count_test gui/present_count_test.cpp)
    target_link_libraries(present_count_test PRIVATE jnext_gui)
    target_include_directories(present_count_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
    add_test(NAME present_count_tests COMMAND present_count_test)

    # GH #155 — the GUI frame timer's contract (gui/frame_timer.h): single-shot,
    # armed from now on every tick whatever the value. Qt Core only, no display.
    add_executable(frame_timer_test gui/frame_timer_test.cpp)
    target_link_libraries(frame_timer_test PRIVATE jnext_gui)
    target_include_directories(frame_timer_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
    add_test(NAME frame_timer_tests COMMAND frame_timer_test)

    # Task 77 — Esc is the ZX BREAK key in both window states, and F11 is the
    # only fullscreen toggle (pinned both ways: it is now the only escape).
    # Lives in MainWindow's event path, so it needs a real MainWindow; no
    # display required (offscreen QPA forced in main()).
    # Issue #40 — MainWindow::apply_preferences(): an Apply must not restart
    # the machine, and declining a machine-type restart must still apply every
    # other setting. Needs a real MainWindow + a real Emulator; no display
    # (offscreen QPA forced in main()) and no modal dialog (the confirmation is
    # an injectable seam). This is the suite that actually pins issue #40's
    # acceptance criteria — the pure policy suite only covers the decision.
    add_executable(preferences_apply_test gui/preferences_apply_test.cpp)
    set_target_properties(preferences_apply_test PROPERTIES AUTOMOC ON)
    target_link_libraries(preferences_apply_test PRIVATE jnext_gui)
    # PA-34 reads main_window.cpp (GH #417): the readers of the saved last_load_dir.
    target_compile_definitions(preferences_apply_test PRIVATE
        JNEXT_MAIN_WINDOW_SRC="${CMAKE_SOURCE_DIR}/src/gui/main_window.cpp")
    target_include_directories(preferences_apply_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
    add_test(NAME preferences_apply_tests COMMAND preferences_apply_test)

    # GH #25 branch 4 — the ESP status cell, the GUI half of "never silent
    # about a connection made or refused". Drives a guest AT+CIPSTART through
    # the real UART, so the whole chain is under test and not just the label.
    add_executable(esp_status_test gui/esp_status_test.cpp)
    set_target_properties(esp_status_test PROPERTIES AUTOMOC ON)
    target_link_libraries(esp_status_test PRIVATE jnext_gui)
    target_include_directories(esp_status_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
    add_test(NAME esp_status_tests COMMAND esp_status_test)

    # GH #540 - --no-sdcard in the window: Insert / Eject SD Card disabled, "SD: none" shown.
    add_executable(no_sdcard_ui_test gui/no_sdcard_ui_test.cpp)
    set_target_properties(no_sdcard_ui_test PROPERTIES AUTOMOC ON)
    target_link_libraries(no_sdcard_ui_test PRIVATE jnext_gui)
    target_include_directories(no_sdcard_ui_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
    add_test(NAME no_sdcard_ui_tests COMMAND no_sdcard_ui_test)

    # GH #555 S6 - File > Upgrade SD Card... / Go Back / Delete the Previous SD Card Backup: the actions, their enablement, the size label.
    add_executable(sdcard_menu_test gui/sdcard_menu_test.cpp)
    set_target_properties(sdcard_menu_test PROPERTIES AUTOMOC ON)
    target_link_libraries(sdcard_menu_test PRIVATE jnext_gui)
    target_include_directories(sdcard_menu_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
    add_test(NAME sdcard_menu_tests COMMAND sdcard_menu_test)

    # GH #558 S3 - the SD card file manager window (src/gui/sdcard_manager_dialog.*): offscreen, a real Emulator,
    # Debugger and session, fixture cards built at run time with FatFs.
    add_executable(sdcard_manager_window_test gui/sdcard_manager_window_test.cpp)
    set_target_properties(sdcard_manager_window_test PROPERTIES AUTOMOC ON)
    target_link_libraries(sdcard_manager_window_test PRIVATE jnext_gui Qt${JNEXT_QT_MAJOR}::Test)
    target_include_directories(sdcard_manager_window_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
    add_test(NAME sdcard_manager_window_tests COMMAND sdcard_manager_window_test)

    # GH #492 stage 2 - File > Save Bug Report...: the menu entry, the real file dialog, the report the Qt
    # frontend writes (settings file included).
    add_executable(bug_report_ui_test gui/bug_report_ui_test.cpp)
    set_target_properties(bug_report_ui_test PROPERTIES AUTOMOC ON)
    target_link_libraries(bug_report_ui_test PRIVATE jnext_gui)
    target_include_directories(bug_report_ui_test PRIVATE ${CMAKE_SOURCE_DIR}/src ${CMAKE_SOURCE_DIR})
    add_test(NAME bug_report_ui_tests COMMAND bug_report_ui_test)

    # File > Recent Files wiring (GH #406): what is recorded, the numbered
    # entries, Clear, a vanished file, persistence, the load-dialog seed.
    # Drives the REAL menu actions and load routes of an offscreen MainWindow.
    add_executable(recent_files_menu_test gui/recent_files_menu_test.cpp)
    set_target_properties(recent_files_menu_test PROPERTIES AUTOMOC ON)
    target_link_libraries(recent_files_menu_test PRIVATE jnext_gui)
    target_include_directories(recent_files_menu_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
    target_compile_definitions(recent_files_menu_test PRIVATE
        JNEXT_ZIP_FIXTURE_DIR="${CMAKE_SOURCE_DIR}/test/fixtures/zip")
    add_test(NAME recent_files_menu_tests COMMAND recent_files_menu_test)

    # GUI load paths report a failed load (Tape > Open, File > Open via the
    # frontend's load_finished(), File > Play RZX), Tape > Open follows the
    # Fast Load toggle, and a WAV tape reaches the status bar and Eject.
    # Drives the REAL post-picker halves and QMessageBox, offscreen.
    add_executable(load_error_test gui/load_error_test.cpp)
    set_target_properties(load_error_test PROPERTIES AUTOMOC ON)
    target_link_libraries(load_error_test PRIVATE jnext_gui)
    target_include_directories(load_error_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
    # ZIPG-01..09 (GH #392) load the committed foreign-writer archives.
    target_compile_definitions(load_error_test PRIVATE
        JNEXT_ZIP_FIXTURE_DIR="${CMAKE_SOURCE_DIR}/test/fixtures/zip")
    add_test(NAME load_error_tests COMMAND load_error_test)

    # GH #228 — the experimental-NEX-V1.3 warning dialog's wiring: Proceed
    # loads with the opt-in, Cancel/Escape abort, Cancel is the default, a
    # V1.2 file shows no dialog. Drives the REAL QMessageBox through
    # MainWindow::handle_load_path() with the quit_gate_test modal-watcher
    # idiom. Exists because this glue once had zero coverage: inverting the
    # clicked-button comparison made Cancel silently GRANT the load with
    # every suite green. Needs a real MainWindow, no display (offscreen QPA
    # forced in main()).
    add_executable(nex_v13_dialog_test gui/nex_v13_dialog_test.cpp)
    set_target_properties(nex_v13_dialog_test PROPERTIES AUTOMOC ON)
    target_link_libraries(nex_v13_dialog_test PRIVATE jnext_gui)
    target_include_directories(nex_v13_dialog_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
    add_test(NAME nex_v13_dialog_tests COMMAND nex_v13_dialog_test)

    add_executable(desktop_open_test gui/desktop_open_test.cpp)
    target_link_libraries(desktop_open_test PRIVATE jnext_gui)
    target_include_directories(desktop_open_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
    # DOP-12..14 read QtApp::init() / run() from the source tree.
    target_compile_definitions(desktop_open_test PRIVATE
        JNEXT_QT_APP_CPP="${CMAKE_SOURCE_DIR}/src/gui/qt_app.cpp")
    add_test(NAME desktop_open_tests COMMAND desktop_open_test)

    # GH #381 - Machine > POK Trainers...: the real menu action, file picker,
    # trainers dialog and value prompt over a real MainWindow and 48K machine.
    # The decisions (where a poke lands, undo, states) are pok_trainers_test's,
    # without Qt; this pins the wiring on top. Same offscreen-QPA idiom as
    # nex_v13_dialog_test.
    add_executable(pok_dialog_test gui/pok_dialog_test.cpp)
    set_target_properties(pok_dialog_test PROPERTIES AUTOMOC ON)
    target_link_libraries(pok_dialog_test PRIVATE jnext_gui)
    target_include_directories(pok_dialog_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
    add_test(NAME pok_dialog_tests COMMAND pok_dialog_test)

    # GH #617 - Tape > Browse Tape...: the real menu action, dialog and status bar
    # over a real MainWindow and 48K machine. The tape block API it views is
    # tzx_loader_test's and tap_loader_test's; this pins the wiring on top.
    add_executable(tape_browser_dialog_test gui/tape_browser_dialog_test.cpp)
    set_target_properties(tape_browser_dialog_test PROPERTIES AUTOMOC ON)
    target_link_libraries(tape_browser_dialog_test PRIVATE jnext_gui)
    target_include_directories(tape_browser_dialog_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
    add_test(NAME tape_browser_dialog_tests COMMAND tape_browser_dialog_test)

    # The File menu's RZX actions: each failure (unwritable recording, one that
    # would replace a running recording, recording during playback, an
    # unplayable file) must reach the user as a dialog. Same offscreen-QPA
    # post-picker-seam idiom as nex_v13_dialog_test.
    add_executable(rzx_menu_test gui/rzx_menu_test.cpp)
    set_target_properties(rzx_menu_test PROPERTIES AUTOMOC ON)
    target_link_libraries(rzx_menu_test PRIVATE jnext_gui)
    target_include_directories(rzx_menu_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
    add_test(NAME rzx_menu_tests COMMAND rzx_menu_test)

    add_executable(esc_break_test gui/esc_break_test.cpp)
    set_target_properties(esc_break_test PROPERTIES AUTOMOC ON)
    target_link_libraries(esc_break_test PRIVATE jnext_gui)
    target_include_directories(esc_break_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
    add_test(NAME esc_break_tests COMMAND esc_break_test)

    # Issue #115 part 2 — host hotkeys on Alt, Ctrl left to the guest (Ctrl is
    # Symbol Shift). Drives real QKeyEvents through MainWindow into a real
    # Keyboard and reads the matrix back; also pins the Alt namespace free of
    # ambiguous bindings. Needs a real MainWindow, no display (offscreen QPA
    # forced in main()).
    add_executable(host_hotkey_test gui/host_hotkey_test.cpp)
    set_target_properties(host_hotkey_test PROPERTIES AUTOMOC ON)
    target_link_libraries(host_hotkey_test PRIVATE jnext_gui Qt${JNEXT_QT_MAJOR}::Test)
    target_include_directories(host_hotkey_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
    # H115-29 reads FEATURES.md and asserts every chord it advertises is one the
    # product really binds. Same idiom cli_options_test uses for the man page:
    # the path is a compile definition, not a runtime guess at the source tree.
    target_compile_definitions(host_hotkey_test PRIVATE
        JNEXT_FEATURES_MD="${CMAKE_SOURCE_DIR}/FEATURES.md")
    add_test(NAME host_hotkey_tests COMMAND host_hotkey_test)

    # Issue #123 — qt_key_to_sdl() switches on the LOGICAL key, so every
    # shifted symbol (Shift+';' = Qt::Key_Colon, Shift+'2' = Qt::Key_At, ...)
    # was dropped before Keyboard saw it. Drives real QKeyEvents through
    # MainWindow and asserts each shifted key resolves to its unshifted
    # sibling's PHYSICAL scancode, then reads the resulting matrix back. Needs
    # a real MainWindow, no display (offscreen QPA forced in main()).
    # Issue #217 — the main window carried three duplicate menu mnemonics (File
    # Alt+N, File Alt+M, View Alt+F) and, unlike the debugger since #124, had no
    # guard. Harvests every mnemonic and key sequence from the REAL MainWindow
    # and asserts uniqueness per Qt namespace. Shares the walk with
    # debugger_accel_test via test/menu_accel.h, hence the extra include dir.
    # Needs Qt but no display — offscreen QPA forced in main(). Deliberately NOT
    # gated on ENABLE_DEBUGGER: the guard is worth having in a Qt-only build
    # too, and the suite adjusts its pinned shape for the two debugger entries.
    add_executable(main_window_accel_test gui/main_window_accel_test.cpp)
    set_target_properties(main_window_accel_test PROPERTIES AUTOMOC ON)
    target_link_libraries(main_window_accel_test PRIVATE jnext_gui)
    target_include_directories(main_window_accel_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src ${CMAKE_SOURCE_DIR}/test)
    add_test(NAME main_window_accel_tests COMMAND main_window_accel_test)

    # GH #657 - File > Floppy Drives, the changed-disk question, the Preferences fields, a .dsk.
    add_executable(floppy_menu_test gui/floppy_menu_test.cpp)
    set_target_properties(floppy_menu_test PROPERTIES AUTOMOC ON)
    target_link_libraries(floppy_menu_test PRIVATE jnext_gui)
    target_include_directories(floppy_menu_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
    add_test(NAME floppy_menu_tests COMMAND floppy_menu_test)

    # GH #593 - Help > User Guide, the new-version box and UpdateChecker (worker
    # thread, queued delivery, cancel on destruction) over a real MainWindow.
    add_executable(update_check_ui_test gui/update_check_ui_test.cpp)
    set_target_properties(update_check_ui_test PROPERTIES AUTOMOC ON)
    target_link_libraries(update_check_ui_test PRIVATE jnext_gui Qt${JNEXT_QT_MAJOR}::Test)
    target_include_directories(update_check_ui_test PRIVATE ${CMAKE_SOURCE_DIR}/src ${CMAKE_SOURCE_DIR}/test)
    add_test(NAME update_check_ui_tests COMMAND update_check_ui_test)

    # GH #403 - macOS host shortcuts on Command (Control = Symbol Shift). The
    # macOS branch is a parameter of the real code, so it runs on any OS. Reads
    # a few product sources (the wiring rows), hence the source-tree definition.
    add_executable(host_shortcuts_test gui/host_shortcuts_test.cpp)
    set_target_properties(host_shortcuts_test PROPERTIES AUTOMOC ON)
    target_link_libraries(host_shortcuts_test PRIVATE jnext_gui)
    target_include_directories(host_shortcuts_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
    target_compile_definitions(host_shortcuts_test PRIVATE JNEXT_SRC_DIR="${CMAKE_SOURCE_DIR}")
    add_test(NAME host_shortcuts_tests COMMAND host_shortcuts_test)

    # The same code through its DEFAULT arguments, with the macOS platform
    # constant forced (qt_ctrl_is_command.h), so a default flipped to `false`
    # fails on a Linux host. Not linked against the MainWindow-bearing objects'
    # constant: header-only inline code, evaluated in this TU only.
    add_executable(host_shortcuts_mac_test gui/host_shortcuts_mac_test.cpp)
    set_target_properties(host_shortcuts_mac_test PROPERTIES AUTOMOC ON)
    target_link_libraries(host_shortcuts_mac_test PRIVATE jnext_gui)
    target_include_directories(host_shortcuts_mac_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
    target_compile_definitions(host_shortcuts_mac_test PRIVATE JNEXT_TEST_FORCE_CTRL_IS_COMMAND=1)
    add_test(NAME host_shortcuts_mac_tests COMMAND host_shortcuts_mac_test)

    # GH #306 — Machine > Pause (Alt+U): one QAction on the menu, the Main
    # toolbar and the window; a pause by MainWindow's own observer client does
    # not open the debugger window, every other pause still does; the checkmark
    # and the Paused cell are pulled from the backend. Real MainWindow, real
    # Emulator and backend; needs Qt but no display (offscreen QPA forced in main()).
    add_executable(main_window_pause_test gui/main_window_pause_test.cpp)
    set_target_properties(main_window_pause_test PROPERTIES AUTOMOC ON)
    target_link_libraries(main_window_pause_test PRIVATE jnext_gui Qt${JNEXT_QT_MAJOR}::Test)
    target_include_directories(main_window_pause_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
    # MWP-12 reads QtApp::post_frames() from the source tree.
    target_compile_definitions(main_window_pause_test PRIVATE
        JNEXT_QT_APP_CPP="${CMAKE_SOURCE_DIR}/src/gui/qt_app.cpp")
    add_test(NAME main_window_pause_tests COMMAND main_window_pause_test)

    # GH #311 — the Input menu / Preferences controller picker, wired to a real
    # GamepadHost over SDL virtual joysticks. JMN-12 reads the frontends' sources.
    add_executable(joystick_menu_test gui/joystick_menu_test.cpp)
    set_target_properties(joystick_menu_test PROPERTIES AUTOMOC ON)
    target_link_libraries(joystick_menu_test PRIVATE jnext_gui Qt${JNEXT_QT_MAJOR}::Test)
    target_include_directories(joystick_menu_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
    target_compile_definitions(joystick_menu_test PRIVATE
        JNEXT_QT_APP_CPP="${CMAKE_SOURCE_DIR}/src/gui/qt_app.cpp"
        JNEXT_SDL_APP_CPP="${CMAKE_SOURCE_DIR}/src/platform/sdl_app.cpp")
    add_test(NAME joystick_menu_tests COMMAND joystick_menu_test)

    add_executable(shifted_keys_test gui/shifted_keys_test.cpp)
    set_target_properties(shifted_keys_test PROPERTIES AUTOMOC ON)
    target_link_libraries(shifted_keys_test PRIVATE jnext_gui)
    target_include_directories(shifted_keys_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
    add_test(NAME shifted_keys_tests COMMAND shifted_keys_test)

    add_executable(window_scale_test gui/window_scale_test.cpp)
    set_target_properties(window_scale_test PROPERTIES AUTOMOC ON)
    target_link_libraries(window_scale_test PRIVATE jnext_gui)
    target_include_directories(window_scale_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
    add_test(NAME window_scale_tests COMMAND window_scale_test)

    # OpenGL CRT display filter — the widget, the settings and the menu, offscreen
    # (no GPU: the invariant that holds whether or not a context can be made).
    add_executable(crt_shader_widget_test gui/crt_shader_widget_test.cpp)
    set_target_properties(crt_shader_widget_test PROPERTIES AUTOMOC ON)
    target_link_libraries(crt_shader_widget_test PRIVATE jnext_gui)
    target_include_directories(crt_shader_widget_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
    add_test(NAME crt_shader_widget_tests COMMAND crt_shader_widget_test)

    # GH #155 — the main window title (and its mouse-capture title) names the version.
    add_executable(window_title_test gui/window_title_test.cpp)
    set_target_properties(window_title_test PROPERTIES AUTOMOC ON)
    target_link_libraries(window_title_test PRIVATE jnext_gui)
    target_include_directories(window_title_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
    add_test(NAME window_title_tests COMMAND window_title_test)

    # GH #363 — the GUI follows the desktop's light/dark preference: the pure
    # decision (gui/color_scheme_policy.h) and its glue (desktop_color_scheme),
    # offscreen, the portal fed through setting_changed() (no D-Bus).
    add_executable(color_scheme_test gui/color_scheme_test.cpp)
    set_target_properties(color_scheme_test PROPERTIES AUTOMOC ON)
    target_link_libraries(color_scheme_test PRIVATE jnext_gui)
    target_include_directories(color_scheme_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
    # CS-23/24 read the two install() call sites from the source tree; CS-18..22
    # start a private dbus-daemon (the test job installs it).
    target_compile_definitions(color_scheme_test PRIVATE
        JNEXT_QT_APP_CPP="${CMAKE_SOURCE_DIR}/src/gui/qt_app.cpp"
        JNEXT_SDCARD_DIALOG_CPP="${CMAKE_SOURCE_DIR}/src/gui/sdcard_download_dialog.cpp")
    add_test(NAME color_scheme_tests COMMAND color_scheme_test)

    # GH #414 - CS-28/29: the private dbus-daemon dies with the suite (SIGKILLed or
    # exiting). Linux only (a guard process + /proc), so a suite of its own.
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
        add_executable(color_scheme_linux_test gui/color_scheme_linux_test.cpp)
        target_link_libraries(color_scheme_linux_test PRIVATE Qt6::Core)
        target_include_directories(color_scheme_linux_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
        add_test(NAME color_scheme_linux_tests COMMAND color_scheme_linux_test)
    endif()

    # GH #358 point 2 - the SD-card / NextPi download dialog through a dropped
    # network: the "Stalled" notice on a fake clock (SDD-01/02), the real backend
    # against a loopback server that goes silent while the event loop keeps
    # running (SDD-03), and the failure warning's wiring in main.cpp (SDD-04,
    # which reads the source tree). Offscreen QPA, libcurl backend: Linux only.
    add_executable(sdcard_dialog_test gui/sdcard_dialog_test.cpp)
    set_target_properties(sdcard_dialog_test PROPERTIES AUTOMOC ON)
    target_link_libraries(sdcard_dialog_test PRIVATE jnext_gui)
    target_include_directories(sdcard_dialog_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
    target_compile_definitions(sdcard_dialog_test PRIVATE
        JNEXT_MAIN_CPP="${CMAKE_SOURCE_DIR}/src/main.cpp")
    add_test(NAME sdcard_dialog_tests COMMAND sdcard_dialog_test)

    # Issue #131 — File > Quit was wired straight to QApplication::quit(), so
    # MainWindow::closeEvent() never ran and its cleanup (stop an active
    # recording, tear the debugger down) was skipped. Asserts the OBSERVABLE
    # effects of that cleanup after triggering the real Quit action. Needs a
    # real MainWindow + Emulator + DebuggerManager, hence the ENABLE_DEBUGGER
    # gate (MainWindow::debugger_manager() only exists there); no display
    # (offscreen QPA forced in main()) and no real ffmpeg (a stub is put first
    # on PATH, the video_recorder_cmd_test idiom). Issue #139 added the Q139
    # rows: the same cleanup's no-veto property depends on the two statements
    # in closeEvent running in order, which the Q131 rows do not pin.
    if(ENABLE_DEBUGGER)
        add_executable(quit_cleanup_test gui/quit_cleanup_test.cpp)
        set_target_properties(quit_cleanup_test PROPERTIES AUTOMOC ON)
        target_link_libraries(quit_cleanup_test PRIVATE jnext_gui jnext_debugger)
        target_include_directories(quit_cleanup_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
        add_test(NAME quit_cleanup_tests COMMAND quit_cleanup_test)

        # The toolbar icon set (doc/design/ICONSET-DESIGN.md): the loader in
        # src/toolbar_icons/, the Main and Debug toolbars that use it (a real
        # MainWindow with a backend builds both, hence ENABLE_DEBUGGER), and
        # the section 2 lint on every file in src/gui/icons/. Offscreen QPA.
        add_executable(toolbar_icons_test gui/toolbar_icons_test.cpp)
        set_target_properties(toolbar_icons_test PROPERTIES AUTOMOC ON)
        target_link_libraries(toolbar_icons_test PRIVATE jnext_gui jnext_debugger jnext_toolbar_icons)
        target_include_directories(toolbar_icons_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
        target_compile_definitions(toolbar_icons_test PRIVATE
            JNEXT_ICON_SRC_DIR="${CMAKE_SOURCE_DIR}/src/gui/icons")
        add_test(NAME toolbar_icons_tests COMMAND toolbar_icons_test)
    endif()
endif()

# GoogleTest-based tests (if available)
find_package(GTest QUIET)
if(GTest_FOUND)
    # CONFIGURE_DEPENDS for the same reason as the src/ globs: without it a
    # newly added test_*.cpp is invisible to an already-configured build dir.
    # Matches nothing today, which is exactly when the hazard is invisible.
    file(GLOB_RECURSE GTEST_SOURCES CONFIGURE_DEPENDS "test_*.cpp")
    list(FILTER GTEST_SOURCES EXCLUDE REGEX "${JNEXT_GENERATED_DIR_REGEX}")
    if(GTEST_SOURCES)
        add_executable(jnext_tests ${GTEST_SOURCES})
        target_link_libraries(jnext_tests PRIVATE GTest::gtest_main
            jnext_core jnext_cpu jnext_memory jnext_video
            jnext_audio jnext_port jnext_peripheral jnext_input jnext_save)
        target_include_directories(jnext_tests PRIVATE ${CMAKE_SOURCE_DIR}/src)
        include(GoogleTest)
        gtest_discover_tests(jnext_tests)
    endif()
endif()

# Debugger Video Panel test (Task 22a — "debugger video panels are broken").
# Drives the real VideoLayerView / VideoPanel widgets against a headless
# Emulator, so the panel's bank selection, rom_in_sram shift, per-scanline
# replay and raw-VC→framebuffer-row conversion are all under test. Needs Qt
# (the panel is a QWidget) but no display — main() forces the offscreen QPA
# platform. Gated on ENABLE_DEBUGGER, which builds jnext_debugger.
if(ENABLE_DEBUGGER)
    add_executable(debugger_video_panel_test debugger/video_panel_test.cpp)
    set_target_properties(debugger_video_panel_test PROPERTIES AUTOMOC ON)
    target_link_libraries(debugger_video_panel_test PRIVATE
        jnext_debugger
        jnext_core jnext_cpu jnext_memory jnext_video
        jnext_audio jnext_port jnext_peripheral jnext_input
        jnext_save jnext_debug spdlog::spdlog zot_tzx ZLIB::ZLIB)
    target_include_directories(debugger_video_panel_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
    add_test(NAME debugger_video_panel_tests COMMAND debugger_video_panel_test)

    # Debugger Audio Panel test (Task 41 — "the audio panel decodes a field
    # that does not exist"). Drives the real AudioPanel widget against a
    # headless Emulator so the NR 0x06/0x08 stereo/AY-mode decode is under
    # test. Needs Qt but no display — same offscreen QPA idiom as above.
    add_executable(debugger_audio_panel_test debugger/audio_panel_test.cpp)
    set_target_properties(debugger_audio_panel_test PROPERTIES AUTOMOC ON)
    target_link_libraries(debugger_audio_panel_test PRIVATE
        jnext_debugger
        jnext_core jnext_cpu jnext_memory jnext_video
        jnext_audio jnext_port jnext_peripheral jnext_input
        jnext_save jnext_debug spdlog::spdlog zot_tzx ZLIB::ZLIB)
    target_include_directories(debugger_audio_panel_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
    add_test(NAME debugger_audio_panel_tests COMMAND debugger_audio_panel_test)

    # Debugger Quit-Gate test (Task 60f — "app-quit must not be trapped by the
    # corruption resume-prompt"). Drives the real DebuggerManager::set_enabled
    # against a headless Emulator forced into the corrupt+enabled+paused state,
    # auto-answering the confirm-resume modal. Needs Qt but no display — same
    # offscreen QPA idiom as the panel suites above.
    add_executable(debugger_quit_gate_test debugger/quit_gate_test.cpp)
    set_target_properties(debugger_quit_gate_test PROPERTIES AUTOMOC ON)
    target_link_libraries(debugger_quit_gate_test PRIVATE
        jnext_debugger
        jnext_core jnext_cpu jnext_memory jnext_video
        jnext_audio jnext_port jnext_peripheral jnext_input
        jnext_save jnext_debug spdlog::spdlog zot_tzx ZLIB::ZLIB)
    target_include_directories(debugger_quit_gate_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
    add_test(NAME debugger_quit_gate_tests COMMAND debugger_quit_gate_test)

    # GH #219 — the FRONTEND half of --persistent-breakpoints: closing the
    # debugger window must not disarm, and a hit with it closed must force it
    # open again. Drives the real DebuggerManager (set_enabled +
    # check_breakpoint_hit) against a real 48K Emulator. Needs Qt but no
    # display — same offscreen QPA idiom as the panel suites above.
    add_executable(debugger_persistent_bp_test debugger/persistent_bp_test.cpp)
    set_target_properties(debugger_persistent_bp_test PROPERTIES AUTOMOC ON)
    target_link_libraries(debugger_persistent_bp_test PRIVATE
        jnext_debugger jnext_platform
        jnext_core jnext_cpu jnext_memory jnext_video
        jnext_audio jnext_port jnext_peripheral jnext_input
        jnext_save jnext_debug spdlog::spdlog zot_tzx ZLIB::ZLIB)
    target_include_directories(debugger_persistent_bp_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
    add_test(NAME debugger_persistent_bp_tests COMMAND debugger_persistent_bp_test)

    # GH #489 - the debugger window open must not take the HALT batch away on an idle program:
    # the real DebuggerManager attach path and BreakpointModel against a real Emulator.
    add_executable(debugger_halt_batch_test debugger/halt_batch_test.cpp)
    set_target_properties(debugger_halt_batch_test PROPERTIES AUTOMOC ON)
    target_link_libraries(debugger_halt_batch_test PRIVATE
        jnext_debugger
        jnext_core jnext_cpu jnext_memory jnext_video
        jnext_audio jnext_port jnext_peripheral jnext_input
        jnext_save jnext_debug spdlog::spdlog zot_tzx ZLIB::ZLIB)
    target_include_directories(debugger_halt_batch_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
    add_test(NAME debugger_halt_batch_tests COMMAND debugger_halt_batch_test)

    # GH #498 - the open window collects call frames and the raster walk only while a panel that
    # needs them is on show: the real DebuggerManager and DebuggerWindow against a real Emulator.
    add_executable(debugger_panel_data_test debugger/panel_data_test.cpp)
    set_target_properties(debugger_panel_data_test PROPERTIES AUTOMOC ON)
    target_link_libraries(debugger_panel_data_test PRIVATE
        jnext_debugger
        jnext_core jnext_cpu jnext_memory jnext_video
        jnext_audio jnext_port jnext_peripheral jnext_input
        jnext_save jnext_debug spdlog::spdlog zot_tzx ZLIB::ZLIB)
    target_include_directories(debugger_panel_data_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
    add_test(NAME debugger_panel_data_tests COMMAND debugger_panel_data_test)

    # A debugger INSPECTION read is not a guest access. Drives the
    # real DebuggerWindow panels (Watches / Stack / Disassembly / Memory, the
    # last through a real paintEvent) against a real 48K Emulator with
    # watchpoints armed on the addresses they display, and asserts the machine
    # did not stop. Needs Qt but no display — same offscreen QPA idiom as the
    # panel suites above.
    add_executable(debugger_inspect_watchpoint_test debugger/inspect_watchpoint_test.cpp)
    set_target_properties(debugger_inspect_watchpoint_test PROPERTIES AUTOMOC ON)
    target_link_libraries(debugger_inspect_watchpoint_test PRIVATE
        jnext_debugger
        jnext_core jnext_cpu jnext_memory jnext_video
        jnext_audio jnext_port jnext_peripheral jnext_input
        jnext_save jnext_debug spdlog::spdlog zot_tzx ZLIB::ZLIB)
    target_include_directories(debugger_inspect_watchpoint_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
    add_test(NAME debugger_inspect_watchpoint_tests COMMAND debugger_inspect_watchpoint_test)

    # Debugger Window Sizing test (GH #114 — "the debugger window does not fit
    # on a small monitor"). Drives the real DebuggerWindow through
    # DebuggerManager::set_enabled, shrinking it below the panels' combined
    # minimum and asserting the scroll/pan behaviour and the button bar, plus
    # the pure clamp arithmetic in src/debugger/window_attach.h. Needs Qt but no
    # display — same offscreen QPA idiom as the panel suites above.
    add_executable(debugger_window_size_test debugger/window_size_test.cpp)
    set_target_properties(debugger_window_size_test PROPERTIES AUTOMOC ON)
    target_link_libraries(debugger_window_size_test PRIVATE
        jnext_debugger
        jnext_core jnext_cpu jnext_memory jnext_video
        jnext_audio jnext_port jnext_peripheral jnext_input
        jnext_save jnext_debug spdlog::spdlog zot_tzx ZLIB::ZLIB)
    target_include_directories(debugger_window_size_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
    add_test(NAME debugger_window_size_tests COMMAND debugger_window_size_test)

    # Debugger Window Growing test (GH #114) — the roomy-screen half of the
    # sizing coverage, and a separate binary because the offscreen QPA screen
    # geometry is fixed at QApplication construction: the suite above runs on
    # the default 800x800 screen (which is what makes its clamp rows
    # discriminative), this one describes a 3000x2200 screen via the offscreen
    # plugin's configfile so the window has somewhere to grow into. Same
    # offscreen idiom otherwise, no display needed.
    add_executable(debugger_window_grow_test debugger/window_grow_test.cpp)
    set_target_properties(debugger_window_grow_test PROPERTIES AUTOMOC ON)
    target_link_libraries(debugger_window_grow_test PRIVATE
        jnext_debugger
        jnext_core jnext_cpu jnext_memory jnext_video
        jnext_audio jnext_port jnext_peripheral jnext_input
        jnext_save jnext_debug spdlog::spdlog zot_tzx ZLIB::ZLIB)
    target_include_directories(debugger_window_grow_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
    add_test(NAME debugger_window_grow_tests COMMAND debugger_window_grow_test)

    # Debugger accelerator-collision test (GH #124 — "&Watches" and "&Window"
    # both bound Alt+W, and Qt answered by opening them alternately). Harvests
    # every mnemonic and key sequence from the REAL DebuggerWindow and asserts
    # uniqueness per Qt namespace, then presses the keys to prove the menu that
    # opens is the one asked for. Needs Qt but no display — same offscreen QPA
    # idiom as the panel suites above. Qt Test supplies the platform key-event
    # entry point (qt_handleKeyEvent) that QShortcutMap listens on; a plain
    # sendEvent() bypasses the shortcut map and would prove nothing. It ships
    # in the same qtbase devel package as Widgets, so it is not a new
    # dependency for any build that already compiles the debugger.
    find_package(Qt${JNEXT_QT_MAJOR} REQUIRED COMPONENTS Test)
    add_executable(debugger_accel_test debugger/accel_test.cpp)
    set_target_properties(debugger_accel_test PROPERTIES AUTOMOC ON)
    target_link_libraries(debugger_accel_test PRIVATE
        jnext_debugger
        jnext_core jnext_cpu jnext_memory jnext_video
        jnext_audio jnext_port jnext_peripheral jnext_input
        jnext_save jnext_debug spdlog::spdlog zot_tzx ZLIB::ZLIB
        Qt${JNEXT_QT_MAJOR}::Test)
    # ${CMAKE_SOURCE_DIR}/test is on the path for test/menu_accel.h, the walk
    # this suite shares with main_window_accel_test (GH #217).
    target_include_directories(debugger_accel_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src ${CMAKE_SOURCE_DIR}/test)
    add_test(NAME debugger_accel_tests COMMAND debugger_accel_test)

    # Debugger dockable panels (GH #377 stage 2): the real DebuggerWindow on QDockWidgets, its saved layout,
    # Window > Panels and Reset Layout. Qt offscreen, Qt::Test for the key press (the shortcut path).
    add_executable(debugger_dock_test debugger/dock_test.cpp)
    set_target_properties(debugger_dock_test PROPERTIES AUTOMOC ON)
    target_link_libraries(debugger_dock_test PRIVATE
        jnext_debugger
        jnext_core jnext_cpu jnext_memory jnext_video
        jnext_audio jnext_port jnext_peripheral jnext_input
        jnext_save jnext_platform jnext_debug spdlog::spdlog zot_tzx ZLIB::ZLIB
        Qt${JNEXT_QT_MAJOR}::Test)
    target_include_directories(debugger_dock_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
    add_test(NAME debugger_dock_tests COMMAND debugger_dock_test)


    # Disassembly copy test (GH #21 — the disassembly panel is custom-painted,
    # so nothing in it could be selected or copied). Drives the REAL
    # DisasmPanel with real mouse, key and context-menu events and asserts the
    # exact text that lands on the REAL clipboard. Needs Qt but no display: the
    # offscreen QPA platform's clipboard is an in-process store that round-
    # trips setText/text, which is what lets the rows assert the clipboard
    # itself rather than only the string handed to it. The panel needs nothing
    # from DebuggerWindow, so this suite builds one standalone and is gated on
    # ENABLE_DEBUGGER alone.
    # Qt::Test for QTest::keyClick: Ctrl+C / Ctrl+A are Qt::WidgetShortcut
    # shortcuts on QActions, and QShortcutMap listens on the platform key-event
    # entry point QTest uses — a plain sendEvent() bypasses it and would prove
    # nothing about them. Same reason (and same already-present devel package)
    # as debugger_accel_test above.
    add_executable(debugger_disasm_copy_test debugger/disasm_copy_test.cpp)
    set_target_properties(debugger_disasm_copy_test PROPERTIES AUTOMOC ON)
    target_link_libraries(debugger_disasm_copy_test PRIVATE
        jnext_debugger
        jnext_core jnext_cpu jnext_memory jnext_video
        jnext_audio jnext_port jnext_peripheral jnext_input
        jnext_save jnext_debug spdlog::spdlog zot_tzx ZLIB::ZLIB
        Qt${JNEXT_QT_MAJOR}::Test)
    target_include_directories(debugger_disasm_copy_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
    add_test(NAME debugger_disasm_copy_tests COMMAND debugger_disasm_copy_test)

    # GH #278 WP0 — behaviour identity of the Qt debugger's PANELS, pinned on
    # the current tree before the backend refactor: CPU, MMU, Stack, Call
    # Stack, Sprites, Copper, NextREG, Watches and Memory, each through its
    # displayed text. Needs Qt but no display — same offscreen QPA idiom as the
    # panel suites above.
    add_executable(debugger_panels_test debugger/panels_test.cpp)
    set_target_properties(debugger_panels_test PROPERTIES AUTOMOC ON)
    target_link_libraries(debugger_panels_test PRIVATE
        jnext_debugger
        jnext_core jnext_cpu jnext_memory jnext_video
        jnext_audio jnext_port jnext_peripheral jnext_input
        jnext_save jnext_debug spdlog::spdlog zot_tzx ZLIB::ZLIB)
    target_include_directories(debugger_panels_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
    add_test(NAME debugger_panels_tests COMMAND debugger_panels_test)

    # GH #278 WP0 — behaviour identity of the Qt debugger's VERBS and window
    # controls: Step Over/Into through the GUI verbs, the pause-edge panel
    # sequence, the refresh throttle, the enable seeds, the rewind / trace /
    # MAP controls and their modals, against a real rewind buffer. A second
    # suite rather than more panels_test rows because it is a different
    # subject — the manager and window (WP2/WP3/WP6), not the panels (WP4/5) —
    # and because it runs real frames and allocates rewind buffers. Needs Qt
    # but no display — same offscreen QPA idiom as the panel suites above.
    add_executable(debugger_verbs_test debugger/verbs_test.cpp)
    set_target_properties(debugger_verbs_test PROPERTIES AUTOMOC ON)
    target_link_libraries(debugger_verbs_test PRIVATE
        jnext_debugger
        jnext_core jnext_cpu jnext_memory jnext_video
        jnext_audio jnext_port jnext_peripheral jnext_input
        jnext_save jnext_debug spdlog::spdlog zot_tzx ZLIB::ZLIB)
    target_include_directories(debugger_verbs_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
    # QMAP-05 / QMAP-06 (GH #390) load the committed sjasmplus fixtures.
    target_compile_definitions(debugger_verbs_test PRIVATE
        JNEXT_SJASMEQU_DIR="${CMAKE_SOURCE_DIR}/test/fixtures/sjasmequ")
    add_test(NAME debugger_verbs_tests COMMAND debugger_verbs_test)

    # CAP-SRC — the Qt side of source-level debugging: the Source tab and its
    # step buttons, page-qualified Execute breakpoints in the model and panel,
    # the Call Stack's source column, and symbols in address fields. Drives
    # the real manager and window like debugger_verbs_test.
    add_executable(debugger_source_panel_test debugger/source_panel_test.cpp)
    set_target_properties(debugger_source_panel_test PROPERTIES AUTOMOC ON)
    target_link_libraries(debugger_source_panel_test PRIVATE
        jnext_debugger
        jnext_core jnext_cpu jnext_memory jnext_video
        jnext_audio jnext_port jnext_peripheral jnext_input
        jnext_save jnext_debug spdlog::spdlog zot_tzx ZLIB::ZLIB
        Qt${JNEXT_QT_MAJOR}::Test)
    target_include_directories(debugger_source_panel_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
    # QSYM-13 (GH #375) loads the committed sjasmplus SLD fixture; QSRC-62..64
    # (GH #344) the committed z88dk ones.
    target_compile_definitions(debugger_source_panel_test PRIVATE
        JNEXT_SJASMEQU_DIR="${CMAKE_SOURCE_DIR}/test/fixtures/sjasmequ"
        JNEXT_Z88DK_FIXTURE_DIR="${CMAKE_SOURCE_DIR}/test/fixtures/z88dk")
    add_test(NAME debugger_source_panel_tests COMMAND debugger_source_panel_test)

    # GH #435 (epic #353) - the Variables tab: C locals per call frame, globals, lazy expansion, and
    # the Call Stack selection in step with it. Runs the committed z88dk fixtures on a real Next.
    add_executable(debugger_variables_panel_test debugger/variables_panel_test.cpp)
    set_target_properties(debugger_variables_panel_test PROPERTIES AUTOMOC ON)
    target_link_libraries(debugger_variables_panel_test PRIVATE
        jnext_debugger
        jnext_core jnext_cpu jnext_memory jnext_video
        jnext_audio jnext_port jnext_peripheral jnext_input
        jnext_save jnext_debug spdlog::spdlog zot_tzx ZLIB::ZLIB
        Qt${JNEXT_QT_MAJOR}::Test)
    target_include_directories(debugger_variables_panel_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
    target_compile_definitions(debugger_variables_panel_test PRIVATE
        JNEXT_Z88DK_FIXTURE_DIR="${CMAKE_SOURCE_DIR}/test/fixtures/z88dk")
    add_test(NAME debugger_variables_panel_tests COMMAND debugger_variables_panel_test)

    # Debugger menu-reachability test (GH #215 — the Breakpoints menu offered
    # every breakpoint type EXCEPT Execute, and the main window's Debug menu
    # did not offer the debugger at all). Drives the real menu actions of both
    # windows and reads the effect out of the real BreakpointSet /
    # DebuggerManager. Needs a MainWindow as well as a DebuggerWindow, so it is
    # additionally gated on ENABLE_QT_UI (jnext_gui) — the quit_cleanup_test
    # arrangement, inverted, since that one lives in the ENABLE_QT_UI block.
    # Needs Qt but no display — same offscreen QPA idiom as the suites above.
    if(ENABLE_QT_UI)
        # GH #1 — redefinable debugger keys, against the RUNNING product: the
        # real DebuggerWindow's actions and toolbar captions, and the real
        # MainWindow's forwarding of the five execution keys. The grammar, the
        # validation and the persistence live in app_config_test's DK group,
        # which needs no widgets. Needs BOTH windows, hence ENABLE_QT_UI on top
        # of the ENABLE_DEBUGGER block; no display — offscreen QPA in main().
        add_executable(debugger_keymap_test debugger/keymap_test.cpp)
        set_target_properties(debugger_keymap_test PROPERTIES AUTOMOC ON)
        target_link_libraries(debugger_keymap_test PRIVATE
            jnext_gui jnext_debugger
            jnext_core jnext_cpu jnext_memory jnext_video
            jnext_audio jnext_port jnext_peripheral jnext_input
            jnext_save jnext_debug spdlog::spdlog zot_tzx ZLIB::ZLIB
            Qt${JNEXT_QT_MAJOR}::Test)
        target_include_directories(debugger_keymap_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
        add_test(NAME debugger_keymap_tests COMMAND debugger_keymap_test)

        add_executable(debugger_menu_test debugger/menu_test.cpp)
        set_target_properties(debugger_menu_test PROPERTIES AUTOMOC ON)
        target_link_libraries(debugger_menu_test PRIVATE
            jnext_gui jnext_debugger
            jnext_core jnext_cpu jnext_memory jnext_video
            jnext_audio jnext_port jnext_peripheral jnext_input
            jnext_save jnext_debug spdlog::spdlog zot_tzx ZLIB::ZLIB
            Qt${JNEXT_QT_MAJOR}::Test)
        target_include_directories(debugger_menu_test PRIVATE ${CMAKE_SOURCE_DIR}/src ${CMAKE_SOURCE_DIR}/test)
        add_test(NAME debugger_menu_tests COMMAND debugger_menu_test)

        # Epic #486 R1.3/R1.4: the debugger window greyed by the target's capabilities and retargeted. A real
        # Emulator and a fake target behind the real manager and window; the retargeting rows (stage B) also
        # drive a MainWindow, hence jnext_gui. Offscreen QPA in main().
        add_executable(debugger_capabilities_test debugger/capabilities_test.cpp)
        set_target_properties(debugger_capabilities_test PROPERTIES AUTOMOC ON)
        target_link_libraries(debugger_capabilities_test PRIVATE
            jnext_gui jnext_debugger
            jnext_core jnext_cpu jnext_memory jnext_video
            jnext_audio jnext_port jnext_peripheral jnext_input
            jnext_save jnext_debug spdlog::spdlog zot_tzx ZLIB::ZLIB
            Qt${JNEXT_QT_MAJOR}::Test)
        target_include_directories(debugger_capabilities_test PRIVATE ${CMAKE_SOURCE_DIR}/src ${CMAKE_SOURCE_DIR}/test)
        add_test(NAME debugger_capabilities_tests COMMAND debugger_capabilities_test)

        # GH #517 (epic #486 R2.5): the Remote Target dialog and the manager's connect machinery, over the shipped
        # DzrpServer behind a memory link seam and a scripted peer; a MainWindow for the settings a connect remembers.
        # Offscreen QPA in main().
        add_executable(remote_target_dialog_test debugger/remote_target_dialog_test.cpp remote/fake_dezogif.cpp)
        set_target_properties(remote_target_dialog_test PROPERTIES AUTOMOC ON)
        target_link_libraries(remote_target_dialog_test PRIVATE
            jnext_gui jnext_debugger jnext_remote
            jnext_core jnext_cpu jnext_memory jnext_video
            jnext_audio jnext_port jnext_peripheral jnext_input
            jnext_save jnext_debug spdlog::spdlog zot_tzx ZLIB::ZLIB
            Qt${JNEXT_QT_MAJOR}::Test)
        target_include_directories(remote_target_dialog_test PRIVATE ${CMAKE_SOURCE_DIR}/src ${CMAKE_SOURCE_DIR}/test)
        add_test(NAME remote_target_dialog_tests COMMAND remote_target_dialog_test)
    endif()
endif()

# LoRes pixel-generator compliance tests (GH #63).
# Plan: doc/testing/LORES-TEST-PLAN-DESIGN.md — tier-U rows.
# Oracle: cores/zxnext/src/video/lores.vhd + the wiring in zxnext.vhd.
add_executable(lores_test lores/lores_test.cpp)
target_link_libraries(lores_test PRIVATE jnext_video jnext_memory)
target_include_directories(lores_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME lores_tests COMMAND lores_test)

# LoRes integration tests (GH #63) — the two plan rows that need a running
# CPU and a real contention / floating-bus model. 128K machine deliberately
# (Next has neither), see the file header.
add_executable(lores_integration_test lores/lores_integration_test.cpp)
target_link_libraries(lores_integration_test PRIVATE
    jnext_core jnext_cpu jnext_memory jnext_video
    jnext_audio jnext_port jnext_peripheral jnext_input
    jnext_save jnext_debug spdlog::spdlog zot_tzx ZLIB::ZLIB)
target_include_directories(lores_integration_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME lores_integration_tests COMMAND lores_integration_test)

# sdfile_tool (GH #167) — test-support BINARY, deliberately NOT an add_test():
# it reports no rows and must stay invisible to test/unit-tests.conf. The
# `nextsync-func` regression row uses it to inject NextSync's dot command into
# the run's private SD clone and to read the synced files back out. Thin shell
# over src/core/fat32_image.h, which is why that row needs no mtools.
add_executable(sdfile_tool sdfile/sdfile_tool.cpp)
target_link_libraries(sdfile_tool PRIVATE jnext_core)
target_include_directories(sdfile_tool PRIVATE ${CMAKE_SOURCE_DIR}/src)

# distro_variant - test-support BINARY (GH #555): makes the "next release" of a distribution image at
# run time for the real-content upgrade row (sdcard-upgrade-real-func). Not an add_test().
if(NOT EMSCRIPTEN)
    add_executable(distro_variant tools/distro_variant.cpp)
    target_link_libraries(distro_variant PRIVATE jnext_core)
    target_include_directories(distro_variant PRIVATE ${CMAKE_SOURCE_DIR}/src)
endif()

# row_id_fork_probe — test-support BINARY, deliberately NOT an add_test(): a
# stand-in suite the harness self-test (HS-62) runs through the unit harness to
# prove test/row_id.h keeps every row a fork()ing suite reports.
# It needs fork(), which Windows has no counterpart for, and nothing off Linux
# drives it (harness-selftest.sh is a Linux script).
if(NOT WIN32 AND NOT EMSCRIPTEN)
    add_executable(row_id_fork_probe row_id_fork_probe.cpp)
endif()

# GH #462 - SdlApp::tick(): one frame-loop iteration that reports its pacing
# sleep instead of doing it. Drives a real SdlApp on the dummy SDL drivers
# (48K, --silent, no SD image), like debugger_backend_test drives a HeadlessApp.
add_executable(sdl_app_tick_test platform/sdl_app_tick_test.cpp)
target_link_libraries(sdl_app_tick_test PRIVATE
    jnext_platform
    jnext_core jnext_cpu jnext_memory jnext_video
    jnext_audio jnext_port jnext_peripheral jnext_input
    jnext_save jnext_debug spdlog::spdlog zot_tzx ZLIB::ZLIB)
target_include_directories(sdl_app_tick_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME sdl_app_tick_tests COMMAND sdl_app_tick_test)

# GH #463 - the browser frontend's policy: the rAF callback gate that maps
# SdlApp::tick()'s sleep onto the animation-frame grid, and the page's refusals.
# Header-only code with no Emscripten include, compiled natively here.
add_executable(browser_policy_test platform/browser_policy_test.cpp)
target_include_directories(browser_policy_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME browser_policy_tests COMMAND browser_policy_test)

# GH #465 - the browser build's JavaScript API, native half: the option table and its
# argv builder, the volume map, the man page section diffed against the tables, and the
# SdlApp load hook the page's "ready" rests on (a real SdlApp on the dummy SDL drivers).
add_executable(web_api_test platform/web_api_test.cpp)
target_link_libraries(web_api_test PRIVATE
    jnext_platform
    jnext_core jnext_cpu jnext_memory jnext_video
    jnext_audio jnext_port jnext_peripheral jnext_input
    jnext_save jnext_debug spdlog::spdlog zot_tzx ZLIB::ZLIB)
target_include_directories(web_api_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
target_compile_definitions(web_api_test PRIVATE
    JNEXT_MAN_SRC="${CMAKE_SOURCE_DIR}/doc/man/jnext.1.md"
    JNEXT_TAP_FIXTURE="${CMAKE_SOURCE_DIR}/test/00regression/tap/rom_charset_test.tap")
add_test(NAME web_api_tests COMMAND web_api_test)

# Pin the C locale for every registered test, so `ctest` matches what
# test/run-unit-tests.sh and regression.sh do. A test's verdict must depend on the
# code, not on the user's LANG: Qt's QApplication calls setlocale(LC_ALL, "") on
# construction, which localises strerror() and broke a grep-for-the-reason assertion
# on a Spanish desktop. Must stay LAST — it applies to the add_test()s seen so far.
get_property(JNEXT_REGISTERED_TESTS DIRECTORY PROPERTY TESTS)
set_tests_properties(${JNEXT_REGISTERED_TESTS} PROPERTIES ENVIRONMENT "LC_ALL=C")

# GH #505 stage 3: the second SD card in a .jns (media.sdcard2, state/sdcard2.json). Builds its own tiny
# FAT32 images at run time; needs no SD image fixture.
add_executable(second_sd_jns_test snapshot/second_sd_jns_test.cpp)
target_link_libraries(second_sd_jns_test PRIVATE jnext_core)
target_include_directories(second_sd_jns_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME second_sd_jns_tests COMMAND second_sd_jns_test)
