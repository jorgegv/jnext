# upd765: a uPD765A floppy disk controller, its drives and DSK/EDSK disks.
# SPDX-License-Identifier: GPL-3.0-or-later
#
# A self-contained library: it uses the C++17 standard library and nothing
# else. It builds on its own (cmake -S this-directory) or as a subdirectory of
# a project (add_subdirectory), and links nothing of that project.
cmake_minimum_required(VERSION 3.16)

if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    project(upd765 LANGUAGES CXX)
    enable_testing()
    option(UPD765_BUILD_TESTS "Build the upd765 tests" ON)
    set(UPD765_TEST_DIR ${CMAKE_BINARY_DIR}/test)
    if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        add_compile_options(-Wall -Wextra -Werror)
    endif()
else()
    option(UPD765_BUILD_TESTS "Build the upd765 tests" OFF)
    set(UPD765_TEST_DIR ${CMAKE_BINARY_DIR}/test)
endif()

# Three layers, one library each, so that the linker proves their independence:
# the controller links nothing; the medium (disks and image files) links
# nothing; the drive links the medium.
add_library(upd765_controller STATIC src/controller.cpp)
add_library(upd765_medium STATIC src/medium.cpp src/image_read.cpp src/image_write.cpp)
add_library(upd765_drive STATIC src/drive.cpp)
target_link_libraries(upd765_drive PUBLIC upd765_medium)
foreach(layer upd765_controller upd765_medium upd765_drive)
    target_include_directories(${layer} PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
    target_compile_features(${layer} PUBLIC cxx_std_17)
endforeach()

# Everything.
add_library(upd765 INTERFACE)
target_link_libraries(upd765 INTERFACE upd765_controller upd765_drive upd765_medium)

if(UPD765_BUILD_TESTS)
    enable_testing()
    if(UPD765_WERROR AND CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        add_compile_options(-Werror)
    endif()
    if(EMSCRIPTEN)  # run under node, reading the host's environment and files
        add_link_options(-sNODERAWFS=1 -sENVIRONMENT=node -sEXIT_RUNTIME=1 -sALLOW_MEMORY_GROWTH=1)
        # A release wasm has no stack guard; function names let a frame-size
        # check name a function; -O1 at link only skips a slow final pass.
        add_link_options(-sSTACK_SIZE=2MB -sSTACK_OVERFLOW_CHECK=2 -O1 --profiling-funcs)
    endif()
    add_executable(upd765_controller_test test/upd765_controller_test.cpp)
    target_link_libraries(upd765_controller_test PRIVATE upd765_controller)
    add_executable(upd765_medium_test test/upd765_medium_test.cpp)
    target_link_libraries(upd765_medium_test PRIVATE upd765_medium)
    # The CRC rows test the internal header itself.
    target_include_directories(upd765_medium_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
    # The program of the README, taken from it at configure time: run as a
    # program by itself, and as readme_main() by the drive suite.
    set(readme ${CMAKE_CURRENT_SOURCE_DIR}/README.md)
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${readme})
    file(READ ${readme} text)
    string(FIND "${text}" "```cpp\n" from)
    if(from EQUAL -1)
        message(FATAL_ERROR "upd765: the README has no C++ block")
    endif()
    math(EXPR from "${from} + 7")
    string(SUBSTRING "${text}" ${from} -1 text)
    string(FIND "${text}" "\n```" to)
    string(SUBSTRING "${text}" 0 ${to} text)
    set(example ${CMAKE_CURRENT_BINARY_DIR}/readme_example.cpp)
    file(CONFIGURE OUTPUT ${example}.in CONTENT "@text@\n" @ONLY)
    configure_file(${example}.in ${example} COPYONLY)
    if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
        add_executable(upd765_readme ${example})
        target_link_libraries(upd765_readme PRIVATE upd765)
    endif()
    add_library(upd765_readme_fn STATIC ${example})
    target_compile_definitions(upd765_readme_fn PRIVATE main=readme_main)
    target_link_libraries(upd765_readme_fn PUBLIC upd765)
    add_executable(upd765_drive_test test/upd765_drive_test.cpp)
    target_link_libraries(upd765_drive_test PRIVATE upd765_readme_fn upd765)
    foreach(suite upd765_controller_test upd765_medium_test upd765_drive_test)
        set_target_properties(${suite} PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${UPD765_TEST_DIR})
        add_test(NAME ${suite}s COMMAND ${suite})
        # A project that counts rows names its own variable for the row IDs.
        if(UPD765_ROW_IDS_ENV)
            target_compile_definitions(${suite} PRIVATE T765_ROW_IDS_ENV="${UPD765_ROW_IDS_ENV}")
        endif()
    endforeach()
endif()
