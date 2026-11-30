# JNEXT — Credits

## Main author

Jorge Gonzalez, aka ZXjogv <zx@jogv.es>

## Code contributors

@dcrespo3d, @jattree, @shadowphiar, @vmorilla

## Testers and bug reporters

@beef-pl, @bleughb, @clebin, @danboid, @Duefectu, @IndigoBeetle, @janko-jj,
@jsmolina, @MickeyG, @Nitrowing, @pavero01, @suborb, @tofro, @Utodev,
@WoolyChewbakker

If you are listed here and would prefer not to be, or are not listed and would
like to be, say so on [issue #200](https://github.com/jorgegv/jnext/issues/200)
and it will be changed.

## Libraries and third-party software

| Library | License | Used for |
|---------|---------|----------|
| [SDL3](https://www.libsdl.org/) | zlib | Cross-platform multimedia (audio + input) |
| [Qt6](https://www.qt.io/) | LGPLv3 | GUI framework (optional: `ENABLE_QT_UI`) |
| [libcurl](https://curl.se/libcurl/) | curl | HTTP(S) download of the NextZXOS distribution SD-card image |
| [OpenSSL](https://www.openssl.org/) (libcrypto) | Apache-2.0 | SHA-256 integrity hash of the cached SD-card image |
| [FatFs](http://elm-chan.org/fsw/ff/) | BSD-1 | Host-side FAT32 read/format of the SD image (vendored in `third_party/fatfs/`) |
| [spdlog](https://github.com/gabime/spdlog) | MIT | Fast C++ logging (git submodule, `third_party/spdlog/`) |
| FUSE Z80 core | GPLv2 | Z80 CPU core, adapted from the [FUSE](http://fuse-emulator.sourceforge.net/) emulator (`third_party/fuse-z80/`) |
| [ZOT](https://github.com/antirez/zot) | MIT | TZX/TAP tape player library by antirez (vendored in `third_party/zot/`) |
| [crtemu](https://github.com/mattiasgustavsson/libs) by Mattias Gustavsson | MIT / Unlicense | CRT emulation shader for the optional OpenGL display filter and the browser build's CRT effect (vendored, patched, in `third_party/crtemu/`) |
| [nexlib + tests](https://github.com/dcrespo3d) by David Crespo | GPLv3 | Next demo/test programs used as rendering and timing fixtures (vendored in `demo/dapr-nexlib+tests/`) |
| [Emscripten](https://emscripten.org/) | MIT / NCSA | Compiler and runtime of the browser build; its runtime is in the shipped `.js`, with musl and LLVM's libc++, libc++abi, libunwind and compiler-rt (licences in the web zip's `licenses/`) |
| [dezogif_ng](https://github.com/jorgegv/dezogif_ng) by maziac and ZXjogv | MIT | The WiFi debug-stub ROM the remote-debugging regression row runs inside JNEXT (a test fixture in `test/fixtures/dezogif_ng/`, with its LICENSE and NOTICE) |
| zlib | zlib | Compressed snapshot (SZX) and RZX blocks |
| libpng | libpng | PNG screenshots |

## References and acknowledgments

- **[ZX Spectrum Next FPGA core](https://gitlab.com/SpectrumNext/ZX_Spectrum_Next_FPGA/-/tree/master)**
  — the official VHDL sources, which serve as the authoritative hardware
  specification for this emulator.
- **[TBBlue firmware sources](https://gitlab.com/thesmog358/tbblue)** — the
  official firmware sources, invaluable for tracing and debugging boot-time
  behaviour.
- **[FUSE](http://fuse-emulator.sourceforge.net/)** — the Z80 CPU core is
  adapted from FUSE, as is its Z80 opcode test suite.
- **[ZEsarUX](https://github.com/chernandezba/zesarux)** — multi-system Sinclair
  emulator with Next support, used as a behavioural reference during
  development.
- **[CSpect](https://mdf200.itch.io/cspect)** — another Next-capable emulator,
  also used as a behavioural reference during development.
- **[ZX Next Wiki](https://wiki.specnext.dev/Main_Page)** — the reference point
  for Next development.
- **[zx_go](https://github.com/conorarmstrong/zx_go)**  — another Next-capable emulator,
  which played a fundamental oracle role in getting NextZXOS to boot on JNext.
- **[@shrek128](https://github.com/shrek128)** — his WebAssembly port of JNEXT showed
  the approach and gave the browser build several of its ideas.
