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
    set(UPD765_TESTS ON)
    set(UPD765_TEST_DIR ${CMAKE_BINARY_DIR}/test)
    if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        add_compile_options(-Wall -Wextra -Werror)
    endif()
else()
    set(UPD765_TESTS ${ENABLE_TESTS})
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

if(UPD765_TESTS)
    enable_testing()
    if(JNEXT_WERROR AND CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        add_compile_options(-Werror)
    endif()
    add_executable(upd765_controller_test test/upd765_controller_test.cpp)
    target_link_libraries(upd765_controller_test PRIVATE upd765_controller)
    add_executable(upd765_medium_test test/upd765_medium_test.cpp)
    target_link_libraries(upd765_medium_test PRIVATE upd765_medium)
    add_executable(upd765_drive_test test/upd765_drive_test.cpp)
    target_link_libraries(upd765_drive_test PRIVATE upd765)
    foreach(suite upd765_controller_test upd765_medium_test upd765_drive_test)
        set_target_properties(${suite} PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${UPD765_TEST_DIR})
        add_test(NAME ${suite}s COMMAND ${suite})
    endforeach()
endif()
