# 5.1 Choosing a machine

JNEXT emulates five machines. Pick one with `--machine`, or from **Machine >
Machine Type** while running — switching restarts the machine, so load your
program afterwards. (A `.jns`, `.sna`, `.szx` or `.z80` picks its own machine:
the one it was saved on.)

| `--machine` | Machine | What you get |
|---|---|---|
| `48k` | ZX Spectrum 48K | 48K RAM, beeper only, original timing and contention |
| `128k` | ZX Spectrum 128K | Bank switching, AY sound chip, 128K timing |
| `plus3` | ZX Spectrum +2A/+3 | 128K plus the +3's extended paging model |
| `pentagon` | Pentagon 128 | The Next's Pentagon personality: the 128K ROM and paging, no contention, Pentagon's 448 x 320 frame at 50 Hz, a Covox on port 0xFB, and 512K/1024K paging through NextREG 0x8F |
| `next` | ZX Spectrum Next | Everything: Layer 2, sprites, tilemap, 3 AY chips, DMA, the copper, up to 28 MHz (**default**) |

Three things actually change with the machine type:

- **Available hardware.** A 48K has no AY chip and no memory paging; a Next
  has extra video layers and a much faster CPU. Software written for one
  generally will not run on an earlier one. Like the Next firmware's own 48K,
  128K, +3 and Pentagon personalities, the four non-Next machines start with
  the Next-only ports off (Timex port 0xFF, the DMA's port 0x6B, Layer 2 and
  sprites, the CTC, and 0xDFFD except on the Pentagon); software can turn them
  on through NextREG 0x82-0x85, as on the hardware.
- **Timing.** Each machine has its own frame length and screen timing, which
  is what makes music and raster effects run at the right speed.
- **Contention.** On real 48K/128K/+3 hardware the video circuitry steals
  memory cycles from the CPU, slowing it in a very specific pattern. JNEXT
  reproduces this, which is why timing-sensitive software behaves as it does
  on the real machine. Contention only applies at 3.5 MHz — raise the CPU
  speed and it disappears, exactly as on a real Next.

Choose the machine the software was written for. Running a 48K game on the
Next usually works, because the Next is backwards compatible, but the original
machine is the faithful choice.

**Every machine type needs an SD-card image**, including 48K: that is where
JNEXT reads the BASIC ROMs from, exactly as real Next hardware does. See
[chapter 3](../03-first-run/index.md).

![48K](../img/machine-48k.png) ![Next](../img/machine-next.png)

*A 48K start-up screen, and the Next booting NextZXOS.*

## The board

A ZX Spectrum Next was made with more than one circuit board. Pick the one
JNEXT emulates with `--board`, or with **Board** on the Startup tab of the
Preferences:

| `--board` | Also | Board | NextREG 0x0F |
|---|---|---|---|
| `issue2` | `ks1` | Issue 2, the first Kickstarter (**default**) | 0x00 |
| `issue4` | `ks2` | Issue 4, the second Kickstarter | 0x02 |
| `issue5` | `ks3` | Issue 5, the third Kickstarter | 0x03 |

A program sees the board in NextREG 0x0F. On issue 4 and 5, NextREG 0x11
keeps all three bits of the video timing, NextREG 0x10 refuses some core
numbers, and NextREG 0xF0 and 0xF8-0xFA (the chip's sensors and serial number)
answer. On issue 5, NextREG 0x04 keeps all eight bits.

An issue 5 board has 4 MB of RAM, the others 2 MB. As on the board, only two
things reach the upper 2 MB: config mode (NextREG 0x03, with the bank in
NextREG 0x04) and a zxnDDMA physical address. The MMU, Layer 2, DivMMC, the
ROMs and the sprites and tiles stay in the lower 2 MB. A program that only uses
the MMU sees no difference. The upper 2 MB can be read and written from a
debugger script (`sram[]`) and the Memory panel.

A `.jns` snapshot loads on the board that is running. One saved on issue 2 or 4
loads on issue 5 with the upper 2 MB cleared. One saved on issue 5 loads on
issues 2 and 4 if nothing was stored above 2 MB, and is refused (naming
`--board issue5`) if something was. With rewind on, each frame holds twice as
much on issue 5.

What is not emulated, on any board: the serial number reads as empty and the
sensors give no values, and the ESP's flow control is not used.

The **KS3** board also has the floppy signals on its expansion bus, where
[a +3 floppy interface](14-floppy-disks.md) can be attached.

Changing the board means a new machine, as changing the machine type does. The
board applies to every machine type. The firmware of an older SD card may refuse
to start on issue 5; the card JNEXT downloads starts on it.

> The Pentagon is the Next's own Pentagon 128 personality, the one the Next
> firmware's machine menu starts: it uses the 128K ROM (`128.rom` on the SD
> card). It is not a model of the original Russian clone's hardware.

---

## Experimental core 3.03.03

`--experimental-core-30303` makes the Next machines behave as core 3.03.03, so
that programs written for it can be tried. It is experimental and unsupported:
there is no published hardware description for 3.03.03 to follow, so jnext
follows the release notes, the zxnDDMA guide on the NextZXOS card (in
`docs/zxnDDMA`) and the timings measured on real hardware.

- At 28 MHz, memory reads take no wait state, for the CPU and the DMA.
- The DMA becomes the **zxnDDMA**: through port 0x6B it takes extended
  22-bit physical addresses (4 MB on issue 5; 2 MB on the other boards, where
  higher ones wrap), 2D transfers with a stride on each side, a fill mode,
  a transparent byte, and a destination given as an X,Y position in Layer 2.
  The new commands are ignored on port 0x0B and without the option.
- The Z80N gains `NEXTREG A,n` (`ED C7 n`), which loads A with the value of
  NextReg `n`. Without the option those bytes run as a two-byte NOP, as on
  core 3.02.03.
- NextReg 0x07 bit 2 (**turbo**) reads back, and at 28 MHz it shortens the
  instructions whose faster timings have been published (`INC rr`, `ADD HL,rr`,
  `JR`, `DJNZ`, `CALL`, `RET cc`, the `(HL)` forms and the block moves among
  them). The figures come from measurements, not from a hardware description,
  so they are interim. The I/O block instructions (`INI`, `OTIR` and the like)
  and the `DD`/`FD` forms of their own (`INC IX`, `ADD IX,rr` and the like) keep their normal timings, and below 28 MHz
  the bit changes nothing.
- NextReg 0x01 and 0x0E read 3.03.03, and a NEX that asks for 3.03.03 loads
  without the core warning.
- The warm start keeps its own saved state for the option, so switching the
  option never uses a state recorded without it.

Without the option jnext behaves as core 3.02.03, as before. The option is
not saved in the preferences; give it on the command line each time.

