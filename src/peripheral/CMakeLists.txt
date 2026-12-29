# CONFIGURE_DEPENDS: re-check this glob at BUILD time, so a newly added
# source is compiled without a manual reconfigure (GH #252 shipped as an
# undefined reference). Full rationale in the root CMakeLists.txt.
file(GLOB_RECURSE SOURCES CONFIGURE_DEPENDS "*.cpp")
list(FILTER SOURCES EXCLUDE REGEX "${JNEXT_GENERATED_DIR_REGEX}")
if(SOURCES)
    add_library(jnext_peripheral STATIC ${SOURCES})
    target_include_directories(jnext_peripheral PUBLIC ${CMAKE_SOURCE_DIR}/src)
    # jnext_save carries the GH #27 `StateDesc` descriptor layer; this
    # library's save_state/load_state pairs are a walk of its declarations
    # (copper in stage S4; ctc/dma/spi/i2c/uart/divmmc/multiface/nmi in S5),
    # so the BinWriteDesc/BinReadDesc bodies in jnext_save must resolve here.
    # jnext_save does not depend on this library, so there is no cycle.
    target_link_libraries(jnext_peripheral PUBLIC spdlog::spdlog jnext_save)
    # The emulated ESP-01 (GH #25) lives in src/esp01 as a self-contained
    # module with no jnext dependencies at all; what lives HERE is the thin
    # adapter (esp_uart_adapter.*) that implements `UartDevice` in terms of
    # `esp::EspDevice` and binds the module's logging seam to `Log::esp01()`.
    #
    # PUBLIC because the adapter's header includes `esp01/esp_at.h`, so every
    # consumer of jnext_peripheral needs the module's include root. The ws2_32
    # link that used to be declared here moved into src/esp01/CMakeLists.txt
    # with the sockets — exactly as this file's previous comment anticipated:
    # the OS-library requirement belongs with the code that needs it, and it
    # still arrives here transitively.
    target_link_libraries(jnext_peripheral PUBLIC esp01)
    # The floppy library (src/upd765, GH #657), self-contained like esp01; the adapter is
    # plus3_floppy.*, whose header includes its headers (PUBLIC).
    target_link_libraries(jnext_peripheral PUBLIC upd765)
else()
    add_library(jnext_peripheral INTERFACE)
    target_include_directories(jnext_peripheral INTERFACE ${CMAKE_SOURCE_DIR}/src)
endif()
