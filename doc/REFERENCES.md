# External References

Authoritative external sources jnext development depends on. Keep every
external URL the project relies on here rather than scattered across docs and
code comments, so there is one place to check when a link rots or a spec moves.

> The **VHDL source is the authority** for hardware behaviour, not any web page
> (see [CLAUDE.md](../CLAUDE.md)). Where a wiki page and the VHDL disagree, the
> VHDL wins. These references are for things the VHDL does not specify: file
> formats, firmware behaviour, and host-side conventions.

## ZX Spectrum Next hardware and firmware

| Reference                                                                          | URL                                                                         |
|------------------------------------------------------------------------------------|-----------------------------------------------------------------------------|
| Next hardware wiki — registers, ports, file formats (start here)                   | <https://wiki.specnext.dev/>                                                |
| NextREG Machine ID register                                                        | <https://wiki.specnext.dev/Machine_ID_Register>                             |
| Boot sequence (authoritative)                                                      | <https://wiki.specnext.dev/Boot_Sequence>                                   |
| NextDAAD (MIT, pinned at commit `1f1d48c`) — the published spec of the core 3.03.03 `NEXTREG A,n` instruction (`src/nextdaad.inc`, `tests/vidraw_contract.py`), the core 3.03.03 turbo table (`tests/vidraw_contract.py:5101-5138`) and the KS3 turbo measurements (`tests/core303/results/2026-11-25-ks3-legRAW1C/report.md`) | <https://github.com/absent42/NextDAAD>                                      |
| TBBlue firmware source (GPLv3) — `TBBLUE.FW` / `TBBLUE.TBU`, the IPL + boot module | <https://gitlab.com/thesmog358/tbblue/-/tree/master>                        |
| TBBlue machine-config boot files (`config.ini` / `menu.ini` / `menu.def`)          | <https://gitlab.com/thesmog358/tbblue/-/blob/master/docs/config/config.txt> |
| ZX Next FPGA core, branch `30204` (core 3.02.04: the Pi debug control); see [the analysis](analysis/FPGA-CORE-3.02.04-PI-DEBUG-CONTROL.md) and [the 3.02.04/3.02.05 changes](analysis/FPGA-CORE-3.02.04-3.02.05-CHANGES.md) | <https://gitlab.com/SpectrumNext/ZX_Spectrum_Next_FPGA/-/tree/30204> |
| ZX Next FPGA core, branch `30205` (core 3.02.05, unreleased: HDMI v3, hotkey fix, versioned boot code in `src/rom/tbblue.zip`); see [the 3.02.04/3.02.05 changes](analysis/FPGA-CORE-3.02.04-3.02.05-CHANGES.md) | <https://gitlab.com/SpectrumNext/ZX_Spectrum_Next_FPGA/-/tree/30205> |

## File formats

| Reference                                                                    | URL                                                      |
|------------------------------------------------------------------------------|----------------------------------------------------------|
| NEX file format — header layout, bank bitmap, file-handle field              | <https://wiki.specnext.dev/NEX_file_format>              |
| Alternative NEX file formats — the V1.3 header spec; also appended-payload / self-streaming conventions | <https://wiki.specnext.dev/Alternative_NEX_file_formats> |
| nexload2.asm — Ped7g's reference V1.3 loader, the behavioural oracle for V1.3 (the distro's NEXLOAD v18 also loads up to V1.3; neither it nor its source ancestor nexload.asm checks the first four "Next" bytes, which jnext follows) | <https://github.com/ped7g/ZXSpectrumNextMisc/tree/master/nexload2> |
| sjasmplus `SAVENEX` — the V1.3 writer; `crc32c/crc32c.cpp` is the CRC-32C the spec's checksum field means | <https://github.com/z00m128/sjasmplus>                    |
| Atic Atac Next — freeware extended-NEX compatibility oracle                  | <https://9bitcolor.itch.io/atic-atac-next>                |
| PKWARE APPNOTE.TXT — the ZIP format: local/central headers, ZIP64, flags, methods, file names (the oracle of the .zip loading rows, GH #392) | <https://pkware.cachefly.net/webdocs/casestudies/APPNOTE.TXT> |

**NEX header, offset 140 (`file_handle`)** — worth recording inline because it
is easy to get wrong and jnext did:

| Value             | Loader behaviour                                              |
|-------------------|---------------------------------------------------------------|
| `0`               | close the file after loading                                  |
| `1`               | keep it open, pass the handle in `BC` (the recommended value) |
| `0x4000`–`0xFFFF` | keep it open, write the handle to that memory address         |

## ESP-01 consumer software (used to verify the emulated module)

| Reference                                                                    | URL                                                      |
|------------------------------------------------------------------------------|----------------------------------------------------------|
| NextSync — Jari Komppa's dot command + Python server (the download page)      | <https://solhsa.com/specnext.html#NEXTSYNC>              |
| NextSync 1.2 release — `nextsync12.zip`, the canonical binaries verified in [NEXTSYNC-VERIFICATION.md](testing/NEXTSYNC-VERIFICATION.md) | <https://github.com/Threetwosevensixseven/specnext/releases/tag/nextsync_v1.2> |
| NextSync sources (Unlicense) — `nextsync.c`, `uart.s`, the AT sequence read rather than reverse-engineered | <https://github.com/jclauzel/ZX-Next-Unite/tree/main/nextsync> |
| newt (GPLv3) — Chris Young's network tool; its `sntp` command is the UDP consumer GH #198 was built against (`net.c`, `sntp.c`, `uart.c`) | <https://github.com/chris-y/newt> |
| Espressif ESP-AT command set — the authority for the UDP wire forms (`AT+CIPSTART` type/local port/mode, `AT+CIPSEND`, `+IPD`) | <https://docs.espressif.com/projects/esp-at/en/latest/AT_Command_Set/TCP-IP_AT_Commands.html> |

## NextPi (the Next's Raspberry Pi software, `--nextpi`)

| Reference                                                                    | URL                                                      |
|------------------------------------------------------------------------------|----------------------------------------------------------|
| NextPi wiki page — what it is, the Supervisor, `.pisend` and the other dot commands | <https://wiki.specnext.dev/Pi:NextPi>              |
| NextPi release mirror — `NextPi-<release>.tar.gz` + `.md5`, the index `latest` reads (`nextpi::kMirrorUrl`) | <https://zx.xalior.com/NextPi2/> |
| nextpi-sandbox — the QEMU `raspi0` set-up (kernel command line, USB audio) jnext's launcher follows | <https://github.com/vmorilla/nextpi-sandbox> |
| Wireshark extcap — the named-pipe server (`CreateNamedPipe`, duplex, byte mode) a child opens with `fopen("wb")` on Windows; the precedent for the Pi audio pipe (GH #331) | <https://gitlab.com/wireshark/wireshark/-/blob/master/extcap.c> |
| QEMU for Windows — builds `qemu-system-arm.exe` that the Windows NextPi launcher runs (install hint, GH #316) | <https://qemu.weilnetz.de/w64/> |
| QEMU for Windows, the index with both installers: `w64` (Intel/AMD PCs) and `aarch64` (Windows on ARM PCs) (GH #593) | <https://qemu.weilnetz.de/> |
| QEMU Raspberry Pi boards: the implemented and missing devices of `raspi0` (SPI controller implemented) | <https://www.qemu.org/docs/master/system/arm/raspi.html> |
| QEMU's BCM2835 SPI0 model, `hw/ssi/bcm2835_spi.c`: polled and interrupt transfers; DMA and LoSSI unimplemented | <https://gitlab.com/qemu-project/qemu/-/blob/master/hw/ssi/bcm2835_spi.c> |
| heise on QEMU 9.0: SPI and I2C controllers added for every Raspberry Pi model | <https://heise.de/-9697761> |

## Source-level debugging: toolchains and interop formats

Cited by tool, version and file path in [SOURCE-LEVEL-DEBUGGING.md](design/SOURCE-LEVEL-DEBUGGING.md).

| Reference                                                                    | URL                                                      |
|------------------------------------------------------------------------------|----------------------------------------------------------|
| sjasmplus 1.23.1 (BSD-3-Clause) - assembles the card's zxnDDMA example sources in the `zxnddma-*-func` rows (`test/provision-sjasmplus.sh`, sha256-pinned source release) | <https://github.com/z00m128/sjasmplus> |
| z88dk - the `-debug` map, `.lis` listings, `z88dk-gdb`, `appmake` (`src/appmake/zxn.c`) and the zxn memory maps (newlib `crt_memory_map.inc`: `libsrc/_DEVELOPMENT/target/zxn/` in 2.4, `libsrc/newlib/target/zxn/` on master; classic `lib/target/zxn/classic/memory_map.asm`) | <https://github.com/z88dk/z88dk> |
| DeZog - its z88dk parsers (`src/labels/z88dklabelparserv2.ts`, `z88dkmapfile.ts`) are the oracle for the line-extent rule; read on master, 2026-10-18 (the files as last changed in 558d057877 and f3bb0f5f18; the latest release, v3.7.0 of 2025-12-19, predates both) | <https://github.com/maziac/DeZog> |
| sjasmplus - the SLD format v1 (`docs/documentation.xml`, chapter "Source Level Debugging (SLD) data", read at v1.23.1) and the `--sym` / `--exp` EQU files | <https://github.com/z00m128/sjasmplus> |
| Boriel ZX Basic (`zxbc`) - the `-M/--mmap` label memory map option (`src/zxbc/args_parser.py`), read on main, 2026-11-01; no SLD option | <https://github.com/boriel-basic/zxbasic> |
| NextBuild - `Scripts/nextbuild.py` passes `-M Memory.txt` to `zxbc`, the `Memory.txt` the user guide's source-debugger section cites | <https://github.com/em00k/NextBuild> |
| SkoolKit - control files (`sphinx/source/control-files.rst`), `sna2skool.py` (`commands.rst`) and the `@bank` directive (`asm.rst`), read on master after release 10.1 | <https://github.com/skoolkid/skoolkit> |
| Ghidra - `Ghidra/Extensions/Jython/ghidra_scripts/ImportSymbolsScript.py`, the symbol import that the ghidra export targets | <https://github.com/NationalSecurityAgency/ghidra> |
| SkoolKit 10.1 source distribution, the test-time reader of the control-file export (`skoolkit/ctlparser.py`, `sna2skool.py`, `skool2ctl.py`, `skool2asm.py`; sha256 `e71f0bac...2383`, pinned in `test/provision-skoolkit.sh`; GH #389) | <https://pypi.org/project/skoolkit/10.1/> |
| Ghidra 12.2 release, the test-time reader of the symbol export (`ImportSymbolsScript.py` and `support/analyzeHeadlessREADME.html` of the release, run headless; `ChangeHistory.md` GP-6754: since 12.1 Jython is an extension; sha256 `2c2cd776...e67`, pinned in `test/provision-ghidra.sh`; GH #389) | <https://github.com/NationalSecurityAgency/ghidra/releases/tag/Ghidra_12.2_build> |

## Remote debugging (DZRP)

| Reference | URL |
|-----------|-----|
| DZRP specification, `design/DeZogProtocol.md` (DZRP 2.2.0) | <https://github.com/maziac/DeZog/blob/main/design/DeZogProtocol.md> |
| DeZog's simple mode, `src/remotes/dzrptransport/dzrpsimplemode.ts` | <https://github.com/maziac/DeZog/blob/main/src/remotes/dzrptransport/dzrpsimplemode.ts> |
| dezogif_ng (the Next-side stub, WiFi build) | <https://github.com/jorgegv/dezogif_ng> |
| maziac's dezogif (its upstream) | <https://github.com/maziac/dezogif> |
| DeZog's NEX upload (`loadBinNex` in `src/remotes/dzrp/dzrpremote.ts`): the sequence the program upload follows | <https://github.com/maziac/DeZog/blob/main/src/remotes/dzrp/dzrpremote.ts> |
| dezogif_ng at commit `2b19ddbeeed5e29e658d3dcc45f89745a474805b` (build 00.27, MIT), the debug stub whose WiFi ROM is vendored as the test fixture `test/fixtures/dezogif_ng/` (GH #524) | <https://github.com/jorgegv/dezogif_ng/tree/2b19ddbeeed5e29e658d3dcc45f89745a474805b> |

## Emulators used as oracles / comparison

| Reference                                                         | URL                                      |
|-------------------------------------------------------------------|------------------------------------------|
| FUSE — Z80 core (vendored, GPLv2-or-later) and behavioural oracle | <https://fuse-emulator.sourceforge.net/> |
| FUSE source, `pokefinder/pokemem.c` (POK banked-poke behaviour, read only; GH #381) | <https://sourceforge.net/p/fuse-emulator/fuse/ci/master/tree/> |
| FUSE source, `psg.c` and `peripherals/ay.c` (the `.psg` AY log layout, read only; GH #538) | <https://sourceforge.net/p/fuse-emulator/fuse/ci/master/tree/> |
| ZEsarUX source, `src/utils.c` `util_poke` (POK banked-poke behaviour, read only; GH #381) | <https://github.com/chernandezba/zesarux> |
| ESPeccy source, `src/Cheat.cpp` (POK banked-poke behaviour, read only; GH #381) | <https://github.com/SplinterGU/ESPeccy> |

## POK trainer files (GH #381)

| Reference | URL |
|---|---|
| The issue, with the World of Spectrum `POKformat.txt` link the format notes come from | <https://github.com/jorgegv/jnext/issues/381> |
| POK corpus used for the banked-line survey (ESPeccy MegaPack v1.0 POK Update, 8710 `.pok` files) | <https://archive.org/details/especcy-mega-pack.-dd-v-1.0-pok-update.-7z> |


## Display filter

| Reference                                                                                  | URL                                           |
|--------------------------------------------------------------------------------------------|-----------------------------------------------|
| crtemu — Mattias Gustavsson's CRT-emulation shader (MIT / Unlicense), vendored and patched in `third_party/crtemu/` | <https://github.com/mattiasgustavsson/libs> |


## Snapshot formats

| Reference | URL |
|---|---|
| The `.z80` snapshot format (v1 header the browser tests' converter `test/browser/sna2z80.py` writes) | <https://worldofspectrum.org/faq/reference/z80format.htm> |

## NextZXOS distributions (SD card images)

| Reference | URL |
|---|---|
| NextZXOS 24.11 emulator distribution: the previous default card (a master made from it is re-derived, `sd_master_gate`) | <https://www.specnext.com/distro/24.11/sn-emulator-24.11.zip> |
| NextZXOS 26.11 emulator distribution (`sn-emulator-26.11`): the previous default card (a master made from it is re-derived) | <https://www.specnext.com/distro/26.11/sn-emulator-26.11.zip> |
| NextZXOS 26.11a emulator distribution (`sn-emulator-26.11a`): the default card `kDistroUrl` downloads (`src/core/sdcard_provisioner.cpp`) | <https://www.specnext.com/distro/26.11a/sn-emulator-26.11a.zip> |

## Adding to this file

Add the URL here **and** link to this file rather than pasting the URL again
elsewhere. If a page's content is load-bearing for a decision, quote the
essential part inline (as with the file-handle table above) so the project
still has the fact if the page disappears.

## The project

| Reference | URL |
|---|---|
| The JNext project site, the target of the "JNext" attribution link of the web player (GH #563) | <https://www.jnext.es> |
| The online user guide, the target of Help > User Guide (GH #593) | <https://www.jnext.es/user-guide/> |
| The JNext releases page, the target of the new-version dialog (GH #593) | <https://github.com/jorgegv/jnext/releases> |
| GitHub's latest-release API, what the new-version check reads; it never returns a draft or a pre-release (GH #593) | <https://api.github.com/repos/jorgegv/jnext/releases/latest> |
