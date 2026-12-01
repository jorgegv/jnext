# JNEXT_QT_MAJOR (5 or 6) is decided once in the root CMakeLists (GH #108
# Phase A); Qt6 is the default whenever present.
find_package(Qt${JNEXT_QT_MAJOR} REQUIRED COMPONENTS Widgets)

# CONFIGURE_DEPENDS: re-check this glob at BUILD time, so a newly added
# source is compiled without a manual reconfigure (GH #252 shipped as an
# undefined reference). Full rationale in the root CMakeLists.txt.
file(GLOB_RECURSE SOURCES CONFIGURE_DEPENDS "*.cpp")
list(FILTER SOURCES EXCLUDE REGEX "${JNEXT_GENERATED_DIR_REGEX}")
file(GLOB_RECURSE HEADERS CONFIGURE_DEPENDS "*.h")
list(FILTER HEADERS EXCLUDE REGEX "${JNEXT_GENERATED_DIR_REGEX}")

add_library(jnext_debugger STATIC ${SOURCES} ${HEADERS})
set_target_properties(jnext_debugger PROPERTIES AUTOMOC ON)
target_include_directories(jnext_debugger PUBLIC ${CMAKE_SOURCE_DIR}/src)
target_link_libraries(jnext_debugger PUBLIC
    Qt${JNEXT_QT_MAJOR}::Widgets
    jnext_toolbar_icons
    jnext_debug
    jnext_core
    jnext_cpu
    jnext_memory
    jnext_video
    jnext_audio
    jnext_port
    jnext_peripheral
    jnext_input
    jnext_script
    jnext_remote
    spdlog::spdlog)
