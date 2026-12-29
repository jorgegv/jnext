# 5.14 Floppy disks

JNEXT can attach a **+3 floppy interface** to the emulated Next: a uPD765A
controller with two drives, **A** and **B**, holding DSK and extended DSK
images.

## What you need

- **A KS3 board** (`--board issue5`). Only the KS3 (issue 5) board has the
  floppy signals on its expansion bus; issues 2 and 4 do not.
- **The interface**, which is off until you ask for it: `--floppy`, a disk given
  with `--disk-a` or `--disk-b`, or **Settings > Preferences > Startup**. A
  `.jns` snapshot taken with the interface attaches it too.

```
jnext --board issue5 --floppy --machine plus3 --load game.dsk
```

This inserts `game.dsk` in drive A and starts it through the +3 menu's
**Loader**, which JNEXT chooses for you. `--load` does not attach the interface
by itself (`--disk-a` does): without it JNEXT says what is missing and stops.

## A Next in +3 mode, not a real +3

A ZX Spectrum Next in +3 mode has no floppy controller of its own, so its +3
ROM starts as a +2A with drive M only. The KS3 board adds the signals an
external interface needs, not the controller. `--machine plus3` with the
interface attached is that Next with a drive on its expansion bus, not an
emulation of a real +3.

The signals reach the interface only when two NextREGs say so: NextREG `0x81`
bit 3 lets the floppy lines out, and NextREG `0x80` bit 7 turns the expansion
bus on. While the bus is on **the CPU runs at 3.5 MHz**, whatever speed was
asked for.

## On `--machine plus3`: JNEXT turns it on for you

With the interface attached, JNEXT writes NextREG `0x81` = `0x08` and NextREG
`0x80` = `0x88` at power-on, so the machine starts with a working drive. On a
real KS3 board **you** set the registers, then press Reset. This is what it
takes there, typed in +3 BASIC:

```
OUT 9275,129: OUT 9531,8: OUT 9275,128: OUT 9531,8
```

and then the Reset button (in JNEXT, **Machine > Soft Reset**, F4). The last value, `8`, is the low half of NextREG
`0x80`, which the reset copies into the half in force. Until the reset the
controller does not answer (`PRINT IN 12285` shows 255); after it, it does
(128).

## On `--machine next`: a program turns it on

On the Next the interface is attached but off, as on a real KS3: NextZXOS turns
the expansion bus and the floppy signals off while it starts. A program turns
them on itself. NextZXOS also traps the floppy ports (NextREG `0xD8` bit 0): a
program that touches them with the trap on gets *This program has attempted to
access the +3 FDC hardware*, so turn the trap off first.

In NextBASIC:

```
10 OUT 9275,216: OUT 9531,0
20 OUT 9275,129: OUT 9531,8
30 OUT 9275,128: OUT 9531,128
40 PRINT IN 12285
50 OUT 9531,0
```

Line 40 prints 128, the controller's "ready for a command". Line 50 turns the
bus off again, which gives the CPU its speed back.

In assembly:

```
    nextreg $D8,0       ; the floppy port trap off
    nextreg $81,$08     ; let the floppy signals out
    nextreg $80,$80     ; expansion bus on
    ld bc,$2FFD
    in a,(c)            ; $80: the controller is ready
    nextreg $80,0       ; bus off again
```

**NextZXOS itself does not use the drive.** It opens `.dsk` files from the SD
card its own way, which needs none of this.

## The disks and your files

A disk is read into memory when you insert it. **The file on your computer
changes only when you ask**:

- **File > Floppy Drives > Save Disk A** (or **Save Disk A As...**);
- `--disk-save`, or **Write changed disks when JNEXT closes** in Preferences.

Otherwise, when you eject or replace a changed disk, load a snapshot or close
JNEXT, the window asks you whether to save it. The SDL-only window and a run
without a window do not ask: they report the changed disk in the log and lose
the changes unless `--disk-save` was given. If a disk cannot be written when the
window closes (a read-only file, a disk from a `.zip`), it asks you what to do
with it.

**JNEXT does not overwrite another program's work.** Before it writes a disk back
to its file it checks that the file still holds what was read from it. If it does
not, the window asks whether to overwrite it or to save somewhere else;
`--disk-save` leaves the file as it is, logs an error and exits with a failure
status. A file that has been deleted or moved away is written again at its old
place.

Rewinding does not undo what was written to a disk: the machine goes back, the
disk keeps its later contents.

A saved file keeps its format (a DSK stays a DSK, an extended DSK stays one),
unless a program formatted the disk in a way a DSK cannot hold, and then it is
written as an extended DSK. A disk taken from a `.zip` cannot be written back
into the archive: use **Save Disk A As...**. `--disk-a` and `--disk-b` take a
disk image, not a `.zip`; `--load` takes either.

| To | Menu (File > Floppy Drives) | Command line |
|---|---|---|
| Insert a disk | Insert Disk in Drive A... | `--disk-a FILE`, `--disk-b FILE` |
| Write protect it | Write Protect Disk A | `--disk-a-readonly`, `--disk-b-readonly` |
| Take it out | Eject Disk A | |
| Save it | Save Disk A, Save Disk A As... | `--disk-save` |

Drive B has the same entries. A `.dsk` file opened with **File > Load NEX
File...**, dropped on the window or given to `--load` goes into drive A, and
`--disk-a-readonly` protects it too.

The browser version of JNEXT has no floppy drives.

## Copy-protected disks

Many games were sold on disks written so that a plain copy does not work. An
**extended DSK** image can describe such a disk, and JNEXT reproduces what it
describes:

- **weak sectors** stored as several copies: each read of the sector gives the
  next copy (a disk with more than eight such sectors, read in turn, gives the
  copies in a less regular order);
- sectors **shorter or longer** than their size says, and sectors too big for a
  track;
- sectors with **data errors**, deleted data marks and unusual numbering;
- **long tracks**, and the sector positions of an "Offset-Info" block.

Many images of **Speedlock** disks hold only one copy of the weak sector, so
they do not say which bytes should change. For the known Speedlock layout (the
second sector of the first track) JNEXT makes bytes 336 to 511 of it vary, and
says so in the log. Every other sector stored once reads the same every time;
when such a sector has a data error, the log notes that the image holds one copy
of it. A game that needs it to vary will not start from that image: you need an
image with several copies.

What does not work:

- protections that depend on the timing of single bits, which an image file does
  not record;
- high density tracks;
- other image formats than DSK and extended DSK. A plain DSK cannot describe
  most protections.

These layouts are tested with disks made for the purpose. No particular game has
been tested, so none is promised to work.

Saving keeps them: a track no program wrote on goes back to the file as it was.
A sector a program writes gets the new data, as one copy, and no longer varies.

## +3 BASIC

With the disk in drive A, `SAVE "a:name"`, `LOAD "a:name"`, `CAT "a:"` and
`FORMAT "a:"` work as on a +3. JNEXT does not create blank image files: to get
an empty disk, format a copy of an image you already have; as a +3 does, it asks
before formatting a disk that is already formatted.

## Snapshots and bug reports

A `.jns` snapshot records which disk is in each drive, by its file and a digest
of it, and the controller's state. A disk you changed and did not save travels
inside the snapshot. If the file has moved or changed when you load the
snapshot, that drive is left empty and JNEXT says so. A bug report says which
disks were in (a name and a digest), never their contents.
