# zxnDDMA interim requirements (GH #630, epic #629)

Status: INTERIM and EXPERIMENTAL. Written 2026-12-18 for core 3.03.03, from
the documentation on the System/Next 26.11a SD card, because the core's VHDL
(`cores/zxnext/src/device/new_dma.vhd`) is not in the FPGA repository yet
(checked 2026-11-24 on `origin/master` and `origin/30205`, GH #560). Until
GH #632 reconciles jnext with that VHDL, this document stands in for it: the
unit rows of the zxnDDMA cite the requirement IDs below the way other rows cite
VHDL lines. When #632 lands, every ID is re-cited to a VHDL line or corrected,
and this document is retired.

Everything here is active only with `--experimental-core-30303`. Without it
jnext emulates core 3.02.03, whose zxnDMA is specified by
`device/dma.vhd` and `zxnext.vhd` of the 3.02.03 FPGA tree as before.

## 1. Sources and how they are cited

All sources are files on the System/Next 26.11a distribution card
(`sn-emulator-26.11a.zip`, the image the test suites provision). They are
read from the card, never copied into this repository: the guide is
CC BY-NC-SA (guide line 17) and the card image is copyrighted. This document
paraphrases and cites; it does not reproduce them.

| Tag | File on the card | What it is |
|-----|------------------|------------|
| `G:n` | `/docs/zxnDDMA/zxnddma.gde` | "zxnDDMA guide", SpecNext Ltd, version 1.0, 2026/11/05 (NextGuide format). `n` is the 1-based line number in the file (CRLF line ends; the count is the same with or without the CRs). |
| `E-cmp:n` | `/docs/zxnDDMA/examples/zxnddma_compare.asm` | zxnDDMA detection, then one job drawn five ways (CPU, zxnDMA, zxnDDMA) with timings |
| `E-ex:n` | `/docs/zxnDDMA/examples/zxnddma_examples.asm` | fill, X,Y boxes, transparent balls, hidden screen + 80K copy |
| `E-mod:n` | `/docs/zxnDDMA/examples/zxnddma_modes.asm` | the same picture in Layer 2 256x192, 320x256 and 640x256 |
| `E-ext:n` | `/docs/zxnDDMA/examples/dma_extended_example.asm` | reference listings: physical copy, 2D blit, 2D fill from a fixed source, burst audio over 2D |
| `E-spr:n` | `/docs/zxnDDMA/examples/zxnddma_sprites.asm` | double-buffered software sprites |
| `E-clp:n` | `/docs/zxnDDMA/examples/zxnddma_clip.asm` | sprites clipped at the screen edges |
| `E-lem:n` | `/docs/zxnDDMA/examples/zxnddma_lemmings.asm` | 100 animated software sprites |
| `E-win:n` | `/docs/zxnDDMA/examples/zxnddma_windows.asm` | a window moved over a desktop |
| `E-scl:n` | `/docs/zxnDDMA/examples/zxnddma_scroll.asm` | hardware-scrolled tile map, new tiles drawn by the DMA |
| `E-scr:n` | `/docs/zxnDDMA/examples/zxnddma_scroller.asm` | big-letter scroller, per-column and per-row stretching |
| `E-zxn:n` | `/docs/zxnDDMA/examples/zxndma_example.asm` | a plain zxnDMA example (no zxnDDMA command) |

The guide's Part 3 (`G:672` onwards) reproduces the example files; the
citations here point at the files. VHDL citations are to the 3.02.03 tree
(`/home/jorgegv/src/spectrum/ZX_Spectrum_Next_FPGA/cores/zxnext/src/`).

Each requirement below is either **stated** (the source says it) or
**inferred** (marked "(inferred)": the sources imply it without saying it; the
reasoning is given). Where the sources leave a behaviour open, the
interpretation jnext implements is recorded in section 13 as an open point.

## 2. Scope and gating (DDMA-G)

| ID | Requirement | Source |
|----|-------------|--------|
| DDMA-G-01 | The zxnDDMA is the zxnDMA plus new commands (DMA+). Everything the 3.02.03 zxnDMA does keeps working the same way; the zxnDMA is a subset. | G:172-177, G:233-240 |
| DDMA-G-02 | The new commands are decoded only on port `$6B` (zxnDMA mode). | G:177, G:244-246, G:460 |
| DDMA-G-03 | On port `$0B` (Z80-DMA mode), and on a core without the zxnDDMA, the command byte is dropped and the bytes after it are read as ordinary register writes. In jnext "a core without the zxnDDMA" is the default (no `--experimental-core-30303`). | G:245-246, G:462-466 |
| DDMA-G-04 | The zxnDDMA exists on every board build (issues 2, 4 and 5). | G:12, G:234-236; E-ext:3 |
| DDMA-G-05 | Software can detect the zxnDDMA without a version check: after `$C3`, send `$D7 $04`, `$DB $0B`, `$DF $01` (every data byte below `$80`), then eight `$83`, then a one-byte memory copy whose destination's low 16 bits are harmless. A zxnDDMA writes the physical address `$0B` : low 16 bits (8K page 60 for a destination in `$8000-$9FFF`); a plain zxnDMA writes the 16-bit address. On a plain DMA, `$D7` and `$DB` are ignored commands, `$04` is a WR1 (memory, no follow byte), `$0B` is a WR0 with bit 3 set (Port A address low follows) whose single follow byte is the `$DF` itself, and `$01` is then a WR0 of its own (direction B to A, no follow byte); the `$83`s end any follow sequence still pending, and the WR0 `$7D` that follows sets the direction back to A to B. | E-cmp:34-45, E-cmp:181-221; dma.vhd:520-531, :738-748 |
| DDMA-G-06 | With the zxnDDMA enabled jnext reports core 3.03.03: NR `$01` = `$33`, NR `$0E` = `$03`. These stay read-only constants, as in 3.02.03 (read from generics, no write strobe). | GH #629, #630 (the 26.11a distribution ships core 3.03.03); zxnext.vhd:5888, :5918; zxnext_top_issue2.vhd:37-38 (encoding: `X"32"`, `X"03"` for 3.02.03) |

## 3. Command decoding (DDMA-C)

| ID | Requirement | Source |
|----|-------------|--------|
| DDMA-C-01 | Every new command is a byte of the WR6 pattern (bit 7 = 1, bits 1:0 = 11): `$D7 $DB $DF $E3 $E7 $EB $EF $F3 $F7 $FB`. | G:286, G:409, G:468-562 |
| DDMA-C-02 | `$D7 nn`: Port A address bits 23:16 (the "extended" byte of Port A). | G:469; E-ext:10 |
| DDMA-C-03 | `$DB nn`: Port B address bits 23:16. | G:470; E-ext:11 |
| DDMA-C-04 | `$DF mm`: the mode flags (section 4); when `mm` bit 4 is set, three more bytes follow: X low, X high, Y. | G:486, G:494-495; E-ext:12-19 |
| DDMA-C-05 | `$E3 ll hh` row length, `$E7 ll hh` number of rows, `$EB ll hh` Port A stride, `$EF ll hh` Port B stride: each 16 bits, low byte first. | G:533-538; E-ext:20-23 |
| DDMA-C-06 | `$F3 nn`: the transparent colour. | G:548; E-ext:24 |
| DDMA-C-07 | `$F7 nn`: the fill value. | G:555; E-ext:25 |
| DDMA-C-08 | `$FB` (an earlier "copy hidden Layer 2 to shown") is ignored and takes no follow byte. | G:560-562 |
| DDMA-C-09 | After a command's last follow byte the DMA expects a new base byte (the rule for every register group). | G:270-272 |
| DDMA-C-10 | The new commands may come before or after the WR0-WR5 programming; the examples send them in both orders. Only the Layer 2 X,Y form has an ordering constraint (DDMA-X-09). (inferred from the examples) | G:615-629; E-ex:166-182, E-ex:320-333, E-ext:86-132 |

## 4. Mode flags, `$DF` (DDMA-F)

| ID | Requirement | Source |
|----|-------------|--------|
| DDMA-F-01 | Each `$DF` sets every flag at once: a flag not in `mm` is turned off. | G:500-501; E-ex:34 |
| DDMA-F-02 | Bit 0, physical: 22-bit SRAM addresses, no MMU (section 5). | G:488 |
| DDMA-F-03 | Bit 1, 2D: rows, using the row length, number of rows and strides (section 7). | G:489 |
| DDMA-F-04 | Bit 2, transparent: a source byte equal to the `$F3` colour is not written (section 8). | G:490-491 |
| DDMA-F-05 | Bit 3, fill: no read; the `$F7` value is written (section 9). | G:492-493 |
| DDMA-F-06 | Bit 4, Layer 2 X,Y: three bytes follow and the Port B address is worked out from them (section 6). | G:494-495 |
| DDMA-F-07 | Bit 5, hidden screen: with bit 4, the bank in NR `$13` is used in place of NR `$12`. Ignored without bit 4. | G:496-497 |
| DDMA-F-08 | Bits 7:6: software writes 0. What the hardware does with them is not documented (OP-06). | G:498 |
| DDMA-F-09 | The flags stay set until the next `$DF` or `$C3`; a later transfer that wants MMU addresses must turn physical mode off. | G:638-641, G:663-664 |

## 5. Physical addressing (DDMA-P)

| ID | Requirement | Source |
|----|-------------|--------|
| DDMA-P-01 | The physical address of a port is {extended byte bits 5:0, 16-bit address}, 22 bits. The DMA puts out all 8 bits of the extended byte; the SRAM selection keeps bits 5:0, so bits 7:6 are dropped. | G:472-473, G:651-654; E-ext:27-33 |
| DDMA-P-02 | The reachable range depends on the board's SRAM. Issue 5 has 4 MB: all 22 bits reach the SRAM and nothing wraps below `$400000`. Issue 4 has 2 MB (bit 21 dropped, higher addresses wrap). Issue 2 has 2 MB as jnext emulates it (1792K of RAM; its top level leaves SRAM address bit 21 unconnected), so it wraps at 2 MB too. | G:474-479, G:651-654; E-ext:31-32; zxnext.vhd:1652-1656; zxnext_top_issue5.vhd:1224; zxnext_top_issue4.vhd:2322; zxnext_top_issue2.vhd:1283, :2432 |
| DDMA-P-03 | Physical mode bypasses the MMU and reaches only the SRAM, never the bank 5 / bank 7 block RAMs: a physical transfer to the SRAM addresses of banks 5 and 7 does not reach the ULA screen. | G:481-483, G:488; E-ext:33-34 |
| DDMA-P-04 | The SRAM layout is that of the 3.02.03 core: 16K RAM bank n at `$40000 + n x $4000`, 8K page n at `$40000 + n x $2000`; below `$40000` the SRAM holds the ROMs, DivMMC ROM and RAM, Multiface and alternate ROM. | G:481; E-ex:28-30; E-cmp:52-54; zxnext.vhd:2963 (`mmu_A21_A13`), :3031-3125 |
| DDMA-P-05 | In physical mode an incrementing address carries from its low 16 bits into the extended byte at `$FFFF`; a decrementing one borrows at `$0000`. | G:659-661; E-ex:366-368 |
| DDMA-P-06 | Outside physical mode the address is 16 bits, wraps within 64K and goes through the MMU like any CPU access; the extended bytes are not used. | G:516-517, G:660-661 |
| DDMA-P-07 | `$CF` (load) copies the WR0/WR4 start addresses and the `$D7`/`$DB` bytes to the working addresses. | G:421-422 |
| DDMA-P-08 | An I/O port is addressed by its 16-bit port number in physical mode too: the extended byte does not apply to it. (inferred: E-ext programs a physical + 2D transfer whose Port B is I/O port `$FFDF` and sets `$DB` to "don't care for I/O") (OP-10) | E-ext:298-389, E-ext:333 |

## 6. Layer 2 X,Y (`$DF` bit 4) (DDMA-X)

| ID | Requirement | Source |
|----|-------------|--------|
| DDMA-X-01 | The X,Y form works out an address from X, Y, the Layer 2 bank (NR `$12`, or NR `$13` with bit 5) and the Layer 2 mode (NR `$70` bits 5:4), and writes it into the Port B start address (WR4, low 16 bits) and the Port B extended byte (as `$DB`, bits 23:16). | G:504-506; E-ex:187-189 |
| DDMA-X-02 | base = `$40000 + bank x $4000`. | G:514 |
| DDMA-X-03 | Mode 00 (256x192, row by row): base + Y x 256 + X low. X high is read and ignored. | G:509, G:528-529; E-mod:16-17 |
| DDMA-X-04 | Modes 01 (320x256), 10 (640x256) and 11: base + X x 256 + Y, column by column, X 9 bits wide (only bit 0 of X high is used). In 640x256 X counts byte columns (0-319, two pixels each). | G:510-512, G:529-530; E-mod:18-23 |
| DDMA-X-05 | The worked-out address is a physical one: physical mode (bit 0) must be set too. Without bit 0 its low 16 bits go through the MMU like any other address. | G:494-495, G:516-517; E-ex:189 |
| DDMA-X-06 | The X,Y form sets the Port B stride to 256. It stays 256 after the transfer, until `$EF` or `$C3`. | G:494-495, G:518-519; E-ex:187-189; E-scr:28-30 |
| DDMA-X-07 | The Port A stride is still set with `$EB`, and bit 1 (2D) is still needed for a rectangle. | G:519-520 |
| DDMA-X-08 | Consequence for software: in the column modes a 2D "row" runs down a screen column, so the row length is the rectangle's height, the number of rows its width, and the source is stored column by column. | G:521-524; E-mod:13-25; E-ex:24-27 |
| DDMA-X-09 | A WR4 carrying a Port B address written after the X,Y form overwrites the worked-out start address; software sends `$DF` after WR4, or uses a WR4 with no address bytes (`$A1`, `$C1`). | G:525-527; E-ex:35 |
| DDMA-X-10 | The address is worked out when the X,Y bytes are written (it is written into WR4 and `$DB`, DDMA-X-01), from NR `$12`/`$13`/`$70` as they are at that moment. (inferred, OP-05) | G:504-506, G:525-527 |

## 7. Rectangles, 2D mode (DDMA-D)

| ID | Requirement | Source |
|----|-------------|--------|
| DDMA-D-01 | In 2D mode the DMA moves row length x number of rows bytes; the WR0 block length is not used. | G:543-544, G:658; E-ext:195-197; E-ex:324 |
| DDMA-D-02 | A stride is the distance from the start of one row to the start of the next (not the gap after a row). It is added to the row's start address. | G:538-540; E-ext:39-41 |
| DDMA-D-03 | In physical mode the start + stride is a 24-bit sum, so rows cross 64K boundaries; one 2D transfer of 5 rows of 16K moves 80K in one straight run. | G:540-541; E-ex:362-368, E-ex:420-437 |
| DDMA-D-04 | A row length or number of rows of 0 still moves one byte. (interpretation: OP-02) | G:544-545 |
| DDMA-D-05 | Strides are 16-bit values. | G:538 |
| DDMA-D-06 | Within a row the address of each port moves as WR1/WR2 say (up, down or fixed). (inferred: E-ext example 3 fills a 2D area from one fixed-address source byte that "reads the same byte each time"; what happens to a fixed port BETWEEN rows is OP-22) | G:255-257; E-ext:237-296 (:280-281) |
| DDMA-D-07 | 2D works with an I/O port and with the burst mode and prescaler (one byte per prescaler period across the rows). | E-ext:298-389 |
| DDMA-D-08 | Port A's stride follows Port A's address and Port B's stride Port B's address. (The guide calls them the source's and the destination's, assuming A to B: OP-01.) | G:535-536 |

## 8. Transparent colour (DDMA-K)

| ID | Requirement | Source |
|----|-------------|--------|
| DDMA-K-01 | With `$DF` bit 2, a byte equal to the `$F3` value is not written. | G:490-491, G:550-551 |
| DDMA-K-02 | Both addresses still move on for a byte not written. | G:551 |
| DDMA-K-03 | A transparent transfer takes the same time as the same transfer without transparency (measured: 2.1 ms both, 32 balls of 16x16, issue 5, 28 MHz). | E-cmp:22-28 |
| DDMA-K-04 | The transparent colour is a byte compare: in 640x256 (4 bits a pixel) only bytes whose two pixels both match are skipped. | E-mod:35-39 |

## 9. Fill (DDMA-L)

| ID | Requirement | Source |
|----|-------------|--------|
| DDMA-L-01 | With `$DF` bit 3 the DMA does no reads; every destination byte gets the `$F7` value. | G:492-493, G:557-558; E-ex:150-157 |
| DDMA-L-02 | Fill is twice as fast as a copy from a fixed source address (no read phase). | G:492-493; E-ex:152-153; E-ext:230-231 |

## 10. Reset, `$C3` (DDMA-R)

| ID | Requirement | Source |
|----|-------------|--------|
| DDMA-R-01 | `$C3` clears, besides the zxnDMA items it already clears (transfer stopped, both timings 3 cycles, prescaler 0, CE/WAIT off, auto restart off): the physical, 2D, transparent and fill flags; the hidden-screen flag; the `$D7` and `$DB` bytes (to `$00`); the row length, number of rows and both strides (to 0); the transparent colour and the fill value (to `$00`). | G:571-584 |
| DDMA-R-02 | `$C3` does not change the Port A and B start addresses, the direction, the port types, the address modes, the transfer mode, the block length or the read mask. | G:586-588 |
| DDMA-R-03 | Every setting stays until `$C3`: WR1, WR2, WR5, the 2D values, the transparent and fill values and the mode flags. | G:638-641; E-ex:33; E-win:321-322; E-lem:40-43 |
| DDMA-R-04 | A machine reset leaves the new registers as `$C3` does. (inferred: the guide documents no other power-on value; OP-12) | G:571-584 |

## 11. Sequencing (DDMA-S)

| ID | Requirement | Source |
|----|-------------|--------|
| DDMA-S-01 | `$CF` is needed before a transfer: it loads the start addresses and extended bytes into the working addresses and resets the counters. Without it the last transfer's addresses are used. | G:421-422, G:649-650 |
| DDMA-S-02 | `$D3` resets the byte counter and keeps the working addresses, so the next `$87` carries on from where the last transfer ended. (2D meaning: OP-03) | G:423-425 |
| DDMA-S-03 | The short reload: once set up, a new copy of the same shape needs only `$1D lo hi` (WR0, Port A address), then the X,Y `$DF` (or `$AD lo hi`), then `$CF $87`; add `$D7 hi` when the source moves to another 64K. | G:638-645; E-ex:286-288, E-ex:335-359; E-lem:40-43 |
| DDMA-S-04 | With auto restart (WR5 `$B2`) the DMA reloads its start addresses, sets its counter to 0 and repeats the same transfer. (2D meaning: OP-20) | G:401-402 |
| DDMA-S-05 | Read-back returns the working values ("Port A address low" is the low byte of the next Port A address). (physical mode: OP-14) | G:439-453 |

## 12. Timing (DDMA-M)

| ID | Requirement | Source |
|----|-------------|--------|
| DDMA-M-01 | The cycle length (WR1/WR2) and the prescaler work as in the zxnDMA: after `$C3` a byte takes 3 + 3 cycles, 2 + 2 at the fastest; the prescaler rate is 875 kHz / prescaler at every CPU speed, in continuous and in burst mode. | G:597-606 |
| DDMA-M-02 | Fill: DDMA-L-02. Transparent: DDMA-K-03. | - |
| DDMA-M-03 | With hardware IM2 on and an interrupt source chosen in NR `$CC-$CE`, the DMA waits while that interrupt is pending (unchanged zxnDMA behaviour). | G:665-670 |
| DDMA-M-04 | The examples' measured times (issue 5, 28 MHz) are informative, not requirements: they include the CPU's set-up and depend on the board. | E-cmp:22-28; E-win:29-31; E-scr:34-37 |

## 13. Open points: the interpretation jnext implements

Each is a behaviour the sources do not settle. The choice is what the
experimental implementation does until #632 reads `new_dma.vhd`.

| ID | Question | Interpretation chosen | Why |
|----|----------|-----------------------|-----|
| OP-01 | With direction B to A, which stride goes with which address? | Strides belong to ports: `$EB` always steps Port A, `$EF` Port B. | The commands are named by port (G:535-536, E-ext:22-23) and the X,Y form sets "Port B stride" whatever the direction (G:518). The guide's "source"/"destination" wording assumes A to B, as every example does. |
| OP-02 | Row length 0, number of rows 0? | Each 0 acts as 1 (a row of 0 moves one byte per row; 0 rows is one row). | G:544-545 says only "still moves one byte"; the zxnDMA's own block length 0 also moves one byte because the first byte goes before the length is checked (G:655-658). Treating each count the same way is the one rule consistent with both. |
| OP-03 | After a 2D transfer, where are the working addresses, and what does `$D3` continue? | At the end of every row, the last one included, a port's working address moves to its next row start (row start + stride). `$D3` resets the byte counter and the row and column counts and takes the working addresses as the new row starts, so the next `$87` draws the next rectangle on from the last. | Matches G:423-425 ("carries on from where the last transfer ended"); a reload of the row start at each row end is the natural structure of a stride engine. |
| OP-04 | What does the byte counter read back in 2D? | The number of bytes moved since `$CF`/`$D3`, 16 bits, wrapping. | The counter is the zxnDMA's byte counter (G:443-445); 2D does not compare it with the block length (DDMA-D-01). |
| OP-05 | When is the X,Y address worked out: at the `$DF` bytes or at `$CF`? | At the `$DF` bytes (the Y byte), from NR `$12`/`$13`/`$70` at that moment. | The guide says the form writes WR4 and `$DB` (G:504-506), and that a later WR4 overwrites it (G:525-527), which is only true if it is computed into those registers when `$DF` is written. |
| OP-06 | `$DF` with bits 7:6 set? | Ignored: the flags keep bits 5:0. Bit 4 still decides whether three bytes follow. | G:498 only asks software to write 0. Ignoring unknown bits is the conservative choice; the follow-byte count depends only on bit 4 (G:486). |
| OP-07 | Fill and transparent together? | The byte compared is the byte to be written, so a fill value equal to the transparent colour writes nothing. | One rule for both modes: transparency tests the data on its way to the destination (G:550). |
| OP-08 | Transparent with an I/O destination? | The I/O write is skipped too. | G:550 says the byte "is not written", without a memory-only condition. |
| OP-09 | In fill mode, does the source address move? | Yes: both ports' addresses move as in a copy; only the read is not done. | Keeps the address and read-back rules the same in every mode (DDMA-K-02 says the same for transparent). Not observable except by read-back. |
| OP-10 | Does physical mode apply to an I/O port? | No: an I/O port uses its 16-bit port number; physical mode and the extended byte apply to memory ports only. | DDMA-P-08 (E-ext:298-389 drives `$FFDF` in physical + 2D mode). |
| OP-11 | Can a physical write reach SRAM below `$40000` (ROM copies, DivMMC, Multiface, alternate ROM)? | Yes, with no write protection: physical mode reaches every SRAM byte. | Write protection in 3.02.03 comes from the MMU / arbiter path (`sram_rdonly`, zxnext.vhd:3082-3154), which physical mode bypasses (DDMA-P-03). |
| OP-12 | Values of the new registers after a machine reset? | The `$C3` values (all 0). | DDMA-R-04. |
| OP-13 | Do flags set on `$6B` apply to a transfer started from `$0B`? | Yes. The flags, extended bytes and 2D values are state of the one DMA; only the decoding of the new commands is port-gated (DDMA-G-02). | There is one DMA engine behind both ports (G:242-246); the guide gates the commands, not the state. |
| OP-14 | What does read-back give in physical mode? | The low 16 bits of the working addresses; the extended bytes cannot be read. | The read mask has no extended-byte fields (G:439-453). |
| OP-15 | Does a physical read at 28 MHz take the SRAM read wait state? | As any SRAM read does (zxnext.vhd:3171-3181), under the same gate as a memory read, ContentionModel::sram_wait28_armed() (GH #631): none under --experimental-core-30303, which is the only way a physical read exists. Dma still consults the callback on 2-cycle reads only. | A physical read is always an SRAM read (DDMA-P-03). |
| OP-16 | Are strides signed? | No: a stride is an unsigned 16-bit value added to the row start. | G:538-540 says "added"; no example uses a negative stride. |
| OP-17 | Which core version does jnext report with the zxnDDMA? | 3.03.03. | The guide names the first core with it as 3.03.00 (G:12); the examples were written on pre-release cores (E-ex:5 "> 3.02.16", NEX headers ask 3.02.21, E-cmp:22 measured on 3.02.21); the 26.11a distribution ships 3.03.03 (GH #629). Firmware 1.46 gates its 3.03 features on >= 3.03.00 (`/docs/config/config.txt`, GH #394). |
| OP-18 | How are physical transfers shown to the debugger? | The DMA events keep their 16-bit address fields; in physical mode they carry the low 16 bits. A byte the transparent colour skips raises no byte event (nothing was written). | Out of the guide's scope; recorded so the debugger's behaviour is defined. |
| OP-19 | Per-byte cost in emulated time? | The zxnDMA's cycle model (GH #633): a byte takes the read cycles of the source port's timing (+1 on a 2-cycle read the 28 MHz SRAM wait stretches) then the write cycles of the destination's; a fill byte has no read, so it costs its write cycles only (twice as fast as a copy at equal timings); a transparent byte costs the same as an opaque one. | DDMA-L-02 ("twice as fast", G:492, E-ex:152-153) and DDMA-K-03 give only ratios; "no read phase" is the guide's own reason for the speed-up. |
| OP-20 | Auto restart in 2D? | Restarts the whole rectangle from the start addresses. | DDMA-S-04 applied to the transfer as a whole. |
| OP-21 | Burst mode in 2D? | One byte per burst step as in 1D; a row boundary adds no pause of its own. | E-ext:298-389 plays audio through 2D burst at a steady prescaler rate. |
| OP-22 | Is a port's stride applied between rows when its address mode is fixed (memory fixed, or an I/O port)? | Yes: every port's row start moves by its stride, whatever its address mode; the address mode only governs the steps within a row. A fixed I/O port with a nonzero stride therefore changes port number from row to row. | G:538-541 states the rule with no exception. Every example zeroes the stride of a fixed port (E-ext:265-267, E-ext:307 and :352-354), so the two readings agree on all of them; E-ext:265's "irrelevant, addr is fixed" is a comment on a line that sets 0 anyway (CT-06). Consequence for software, already in G:638-641: after an X,Y transfer (Port B stride 256, DDMA-X-06), send `$C3` or `$EF 0` before a 2D transfer to a fixed port. |
| OP-23 | Flags written while a transfer is in progress (possible in burst mode, while the DMA waits on its prescaler with the bus released)? | The mode flags are latched when the transfer is enabled (`$87`, WR3 enable, auto restart); a `$DF` during a transfer changes the registers only, for the next enable. An X,Y `$DF` writes the start registers, not the working addresses, so it does not move a running transfer either. | Not documented. Latching keeps one transfer in one mode (no half-2D, half-1D block) and mirrors how WR4 start addresses only take effect at `$CF`. |
| OP-24 | ULA contention and the other DMA wait sources of a zxnDDMA bus cycle (GH #634)? | The zxnDMA's, through `Dma::bus_cycle_contention`, for every memory and I/O cycle the 16-bit address space carries: the read cycle of a non-fill byte, the write cycle of EVERY byte (a transparent byte pays the same stretch, DDMA-K-03); an I/O read is sampled at its latch edge and an I/O write lands at its strobe edge. A held-bus idle clock takes the zxnDMA's rule (contended by `src_addr()`), a non-physical fill transfer's included. A PHYSICAL memory cycle (read, write, idle clock of a physical memory source) gets none; an I/O port is never physical (OP-10), so a physical-flag transfer from an I/O port keeps the zxnDMA rule. | DDMA-M-01 and OP-19 give the zxnDMA's cycles; the document is silent on contention; K-03 says transparency changes no time. Physical mode bypasses the MMU (DDMA-P-03) and `mem_contend` derives from `mem_active_page`, the MMU page of cpu_a(15:13) (zxnext.vhd:2952-2959, :4489-4493), so a cycle that bypasses the MMU has no page to be contended by. KNOWN DIVERGENCE: the 3.03.03 VHDL is unpublished (GH #632). Alternatives: (a) contention from the MMU page of the low 16 bits (ZDD-W07 would be 62 T, not 48); (b) from the bank the physical address falls in (0x054000 is bank 5, so ZDD-W07 would also be contended; SRAM banks 1/3/4/6 are contended on 128K/+3 timing). |

## 14. Contradictions between the sources

| ID | Contradiction | Resolution |
|----|---------------|------------|
| CT-01 | The primer lists X,Y positions for the 256x192 and 320x256 modes only (G:197-199); the reference (G:508-512) and E-mod use 640x256 too. | The reference wins: all three modes (DDMA-X-03, -04). |
| CT-02 | Core version of the first zxnDDMA: 3.03.00 (G:12, E-ext:3), "every core > 3.02.16" (E-ex:5), measurements on 3.02.21 (E-cmp:22, E-ext:224), NEX headers asking 3.02.21. | Pre-release cores carried it; 3.03.00 is the first release; jnext reports the distribution's 3.03.03 (OP-17). |
| CT-03 | Fill is "twice as fast as a fixed source address" (G:492-493) or "twice the speed of a copy" (E-ex:152-153). | The same factor: a copy and a fixed-source copy both have a read and a write phase of the same cycle length (DDMA-M-01). |
| CT-04 | "24-bit addresses" (G:233-234) against "22 bits" (G:472). | The DMA emits 24 bits; the SRAM selection keeps 22 (G:651-654): DDMA-P-01. |
| CT-05 | `$EB`/`$EF` are named by port but described as the source's and destination's distance (G:535-536). | OP-01. |
| CT-06 | The guide adds the stride to every row start (G:538-541), while E-ext:265 calls a fixed port's stride "irrelevant" because its address is fixed, and E-ext:307 says an I/O destination "doesn't advance" with stride 0. | OP-22: applied; the examples all set 0, so they cannot tell the readings apart. |

## 15. The examples, and which requirements each exercises

| Example | Assembles with sjasmplus 1.23.1 | Exercises | Use as a jnext functional check |
|---------|-------------------------------|-----------|--------------------------------|
| E-cmp | yes (NEX) | G-02, G-03, G-05, P-01, P-04, X-01/04/06, D-01/02, K-01/02/03, R-01, S-03 | Yes. Self-checking: the same 32 balls are drawn by the CPU (ways 1-2), the zxnDMA (way 3) and the zxnDDMA (ways 4-5) into bands with identical backgrounds, so way 4 must equal way 1 and way 5 way 2 pixel for pixel; with the zxnDDMA off it detects none and skips ways 4-5. |
| E-ex | yes (NEX) | F-01..07, P-01/04/05, X-01..07/09, D-01..03, K-01/02, L-01, R-01, S-03 | Yes: screenshots at the four drawing steps, checked against the geometry the source declares. |
| E-mod | yes (NEX) | X-03, X-04 in all three modes, K-01/04, L-01 | Yes: one screenshot per mode. |
| E-spr, E-clp, E-lem, E-win, E-scl, E-scr | yes (NEX) | X-06/07, F-07, D-03, K-01, S-03, R-03 (double-buffered drawing on the hidden screen, short reloads) | As smoke checks: they run for ever, so the check is that their main loop keeps running and Layer 2 shows a picture. |
| E-ext | yes (no NEX: reference listings) | P-01/05, D-02, D-06, D-07, P-08 | No program to run; its listings are reproduced as unit rows. |
| E-zxn | no (written for another assembler) | plain zxnDMA only | No; nothing of the zxnDDMA in it. |

## 16. What stays the 3.02.03 zxnDMA

Everything not named above: the WR0-WR6 register groups and their follow
bytes, the WR6 commands, the read-back sequence, block-length counting in
both modes, the status byte, auto restart, the bus arbitration and the IM2
DMA delay are the 3.02.03 behaviour that `device/dma.vhd` specifies and the
DMA test plan (`doc/testing/DMA-TEST-PLAN-DESIGN.md`, groups 1-25) covers.
The guide restates them (G:266-453, G:597-606, G:638-670) and agrees with
that VHDL, with one exception jnext had wrong: a WR4 whose bit 4 is set with
bits 3:2 clear leaves the register decoder waiting for an interrupt control
byte it has no handler for, taking no more programming until a reset
(G:372-375; dma.vhd:603-610 enters `R4_BYTE_2`, which only a `when others =>
null` arm handles, dma.vhd:891). That is 3.02.03 behaviour and is fixed for
both modes (DMA test plan row 6.9).
