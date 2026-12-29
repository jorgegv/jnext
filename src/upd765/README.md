# upd765: a uPD765 floppy disk controller, its drives and DSK/EDSK disks

A C++17 library that uses the standard library and nothing else. It models the
NEC uPD765A / uPD765B floppy disk controller from its pins inwards, the drives
behind it, the disks in them, and the DSK and EDSK image files. It opens no
file, starts no thread and reads no clock: you pass it bytes and time.

| Layer | CMake target | Header | Needs |
|---|---|---|---|
| Controller: the chip | `upd765_controller` | `upd765/controller.h`, `bus.h` | nothing |
| Medium: disks, tracks, image files | `upd765_medium` | `upd765/medium.h`, `image.h` | nothing |
| Drive: motor, rotation, head | `upd765_drive` | `upd765/drive.h` | medium |
| All three | `upd765` | | |

- With your own disk layer, take `upd765_controller` alone and implement
  `upd765::DriveBus` (`bus.h` states the contract).
- To only read and write DSK files, take `upd765_medium` alone.

To build and test it on its own: `cmake -S . -B build && cmake --build build &&
ctest --test-dir build`. To use it in a project: `add_subdirectory` this
directory and link the target.

## A complete program

It puts a formatted disk in a drive, writes a sector and reads it back, as a
program on a CPU without interrupts would.

```cpp
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <initializer_list>

#include "upd765/controller.h"
#include "upd765/drive.h"
#include "upd765/medium.h"

namespace {

constexpr std::uint8_t kRqm = 0x80, kDio = 0x40, kExecuting = 0x20;

struct Machine {
    upd765::Drive drive;  // defaults: 300 rpm, 4 MHz clock, two heads
    upd765::DriveSet wiring{{&drive, nullptr, nullptr, nullptr}};  // unit 0
    upd765::Controller fdc{wiring};
    upd765::Clock now = 0;

    std::uint8_t wait_for_rqm()
    {
        for (;;) {
            const std::uint8_t status = fdc.read_status(now);
            if (status & kRqm)
                return status;
            now += 4;  // 1 us: what the CPU takes to poll again
        }
    }
    void command(std::initializer_list<std::uint8_t> bytes)
    {
        for (const std::uint8_t b : bytes) {
            wait_for_rqm();
            fdc.write_data(b, now);
        }
    }
    // Moves the bytes of the execution phase (at most `size`, in the direction
    // the chip asks), then reads the seven result bytes.
    void transfer(std::uint8_t* data, unsigned size, std::uint8_t (&result)[7])
    {
        unsigned done = 0;
        std::uint8_t status = wait_for_rqm();
        while (status & kExecuting) {
            if (status & kDio) {
                const std::uint8_t byte = fdc.read_data(now);
                if (done < size)
                    data[done++] = byte;
            } else {
                fdc.write_data(done < size ? data[done++] : 0, now);
            }
            status = wait_for_rqm();
        }
        for (std::uint8_t& r : result) {
            wait_for_rqm();
            r = fdc.read_data(now);
        }
    }
};

}  // namespace

int main()
{
    Machine m;
    m.drive.insert(upd765::Disk::formatted(upd765::Layout{}), m.now);
    m.drive.set_motor(true, m.now);
    m.now += 2'000'000;  // half a second: the drive is up to speed and ready
    m.command({0x03, 0xAF, 0x03});  // SPECIFY: step rate, head times, no DMA

    std::uint8_t text[512] = "a sector written and read back";
    std::uint8_t read[512] = {};
    std::uint8_t result[7];

    // WRITE DATA, MFM: unit 0, C=0 H=0 R=1 N=2, last sector 1, gap 2Ah.
    m.command({0x45, 0x00, 0x00, 0x00, 0x01, 0x02, 0x01, 0x2A, 0xFF});
    m.transfer(text, sizeof text, result);
    // READ DATA of the same sector.
    m.command({0x46, 0x00, 0x00, 0x00, 0x01, 0x02, 0x01, 0x2A, 0xFF});
    m.transfer(read, sizeof read, result);

    // No terminal count is given, so the chip ends at the last sector with
    // ST0 = 40h and ST1 = 80h (end of cylinder): the normal end here.
    std::printf("ST0 %02X ST1 %02X: %s\n", result[0], result[1],
                reinterpret_cast<const char*>(read));
    return result[0] == 0x40 && result[1] == 0x80 && std::memcmp(text, read, 512) == 0 ? 0 : 1;
}
```

## Using it

**Time.** `upd765::Clock` counts periods of the controller's CLK pin (4 MHz in
the usual 3-inch machines: 1 us = 4) from any origin you choose. Calls that can
change or observe the chip take `now`, and do the work up to it first. Nothing
advances between calls. With interrupts or DMA, call `run_until` at the instant
`next_event()` gives. `kNever` is not a time: a call with it lets no time pass,
so `run_until(next_event())` is safe when nothing is pending, as in a result
phase that waits to be read. Times above `kTimeLimit` (73,000 years) count as
`kTimeLimit`.

**Order.** Before you change anything behind the `DriveBus` (motor, a disk in
or out), call `run_until(now)`, so that the chip has seen the past as it was.

**Ownership.** A `Drive` owns its `Disk` (`insert` and `eject` hand it over).
A `DriveSet` and a `Controller` hold pointers or references: the drives must
outlive the set, the bus must outlive the controller. A `Disk` is a value.

**Images.** `upd765::read_dsk` takes the bytes of a DSK or EDSK and returns a
`Disk` or an error, with notes about damaged tracks; `write_dsk` returns the
bytes of a file. Reading and writing the file is yours. `Disk::modified()` says
whether there is something to save.

**What can fail.** Only `read_dsk`, `write_dsk` and the `load` functions, and
they say so in their return value. The controller accepts any byte at any time,
and every call returns. `std::bad_alloc` is the only exception that leaves the
library. One object belongs to one thread; there is no global state.

## State

To save and restore a running machine, save the controller
(`Controller::save`, `kStateSize` bytes), each drive (`Drive::save`) and each
disk (`Disk::save_state`), and load them the same way. A `Drive::load` does not
touch the disk in the drive, so put the disk back first. If your clock restarts
from another origin, call `rebase` on the controller and on the drives.

## Protected disks

Copy protection relies on disks that a plain sector list does not describe.
`read_dsk` takes these from an EDSK (EDSKX):

- **Several copies of a sector** (a stored length that is an exact multiple of
  the sector size): the copies are read in turn, each with its own CRC, good or
  bad as the sector's ST1/ST2 say. A DSK cannot store copies; in a DSK a slot
  larger than its sector is padding.
- **Longer sectors** (CRC and GAP3 stored): the bytes go on the track as they
  are, and the gap after the sector is that much shorter. With Offset-Info they
  end where the next sector starts.
- **Shorter sectors with a data error**: the track goes on after what is there,
  so a read of the sector runs into what follows it.
- **A sector no track can hold** (a data error, 16K or 32K): it takes the room
  that is left, up to a track of 6500 bytes; the others stay whole.
- **Long tracks**: up to 6500 bytes.
- **Offset-Info**: the sectors are placed where the block says, and the block is
  written back.

An image with **one** stored copy of a weak sector does not say which bytes
vary, so the sector reads the same every time, with a note (`SingleWeakCopy`).
`ReadOptions::speedlock_weak` makes one exception, for the documented Speedlock
layout: cylinder 0, side 0, nine MFM sectors of 512, the second with R = 2 and a
data CRC error, the other eight without a data error. Its bytes 336 to 511 are then weak (`WeakBytesAssumed`), in a
DSK or an EDSK.

**What a weak byte reads** depends on its place on the track and the number of
the pass over it, and on nothing else: no host randomness and no clock. The `Drive`
counts the passes over the eight varying regions read last and saves them with
its state, so a restored machine reads what it read before. With more than eight
such regions read in turn, a count is dropped; a region taken up again then starts
at a copy chosen by the number of counts dropped, not always at the first one, so
all its copies still come up.

**Saving.** A track nothing was written on goes back as it was read, so copies,
weak sectors, sizes, ST1/ST2 and positions are kept. A track that was written or
formatted is described again from its bytes: a written sector has one copy of
its new data and no weak bytes; its neighbours keep theirs. A sector a write
left without a data mark the chip finds (an N = 0 MFM write) is saved without
data, not as it was. Stored CRC and GAP3 bytes stay with a sector whose ID was
not written, up to where the next one starts; a formatted sector has none.
Offsets and gaps follow from where the sectors are on the track. A DSK cannot
hold an Offset-Info block or a sector that does not fill its slot the way a DSK
is read (`BadGeometry`, and `Format::Smallest` writes an EDSK). A DSK written
out as an EDSK has each sector at its own size.

The rules for when a sector is cut short, how the gaps shrink, how a sector no
track can hold is cut, where in a sector an Offset-Info position points (the
first byte of the ID mark) and the values of weak bytes are our choice.

The library is tested with disks built by its own tests to these descriptions.
No disk of a particular game is part of them, so none is claimed to work.

## Timing

Times are counted in clocks, so a program that measures the chip sees them.

- **The main status register.** RQM, DIO and CB move at measured or published
  instants around command bytes, result bytes and the end of the execution
  phase (6128, HC). CB stays 176 clocks after the last byte of SEEK and
  RECALIBRATE (HC, KT). In a polled command CB stands alone until the head is
  loaded (270 clocks when it is down already), then EXM, then DIO 40 clocks
  later for a reading command, READ ID included (HC, KT). After a data field
  has been read EXM falls 360 clocks after the last CRC byte and the result
  follows 80 clocks later (KT).
- **Seeking.** Step pulses come at the SPECIFY rate (6128 P47). While a command
  is in its execution phase no drive gets one: the pin that steps in a seek is
  Fault Reset in a read or write (NEC87 5-5, AN8). A READ, WRITE, SCAN, FORMAT
  or READ ID given during a seek, in either transfer mode, therefore finds the
  head where it stands. A pulse that fell due goes out when the execution phase
  ends, one not yet due at its own time (our choice), and the seek then ends at
  the cylinder asked for. The motor of a real drive is not modelled.
- **A missing data mark.** The mark must come 29 to 41 bytes after the ID CRC
  (6128 P44). If the index hole comes after that window and before any other
  mark, the command ends with ND; if another mark comes first, with MA and MD
  (6128 P45).
- **Disk transfers.** Bytes come at the pace of the disk. A byte read or written
  too late is first lost, with a data error, and then an overrun (6128 P49).
  An MFM sector with N = 0 gives 80 bytes (6128 P46).

What no source gives is a choice, marked "our choice" in the code: among others
the split of the fixed seek time before and after the first step pulse, the
instant RQM rises with INT, and N = 0 in READ TRACK. A failed READ ID reports
R = 01 (KT, measured on unit 0, head 0, of two chips; a third differs).

## Limits

- The phase of single bits on the track is not modelled: a track is a ring of
  bytes with exact address marks, all at one speed. A protection that measures
  bit phase or cell width is not reproduced beyond the bytes the image stores.
- High density tracks are kept in the file but cannot be read.
- DSK and EDSK are the only image formats.
- Not present: the write with A0 = 0 (the chip ignores it), the VCO/PLL pins,
  the raw drive pins (`DriveBus` stands for them), head load hardware.
- A terminal count ends the data transfer of a read, write or scan. During
  FORMAT it has no effect.
- A real uPD765A does not repeat its internal registers exactly: C, H, R, N in
  the result of a failed READ ID, and after a FORMAT, differ between chips.
  Missing data marks give MA and MD, where some chips also report ND.
- On an overrun DRQ drops at once on both chips; a real uPD765A keeps it until
  the DMA controller acknowledges.
- FM disks are read and written. The data separator of a real +3 or CPC cannot
  read FM (KT: `40 01 00` on every chip).
- The head load time is HLT x 16384 clocks, 4.1 ms for HLT 1 (NEC83 p.473).
  KT measures about 2.3 ms on a CPC; the timer there may run free, so the
  measurement does not decide it.
- In DMA mode EXM stays low, as the data sheets say. KT's `read_id_dma_exec`
  sees it rise.

## Sources

The comments in the code name the source of each rule:

| Name | Source |
|---|---|
| NEC83 p.N | NEC Electronics catalogue of 1982/83, uPD765A/B data sheet, page N |
| NEC87 5-N | a later edition of the same data sheet |
| 6128 Pnn | measurements of a uPD765A at 4 MHz in an Amstrad CPC 6128, test program nn |
| KT | the results of Kevin Thacker's CPC test programs on real machines |
| SAM | the SAM site's page on +3 disks and their copy protections (sys_plus3) |
| HC | second-hand statements in published descriptions that cite the NEC catalogues, Intel AP-116, the chip's microcode and measurements; used only where nothing else speaks |
| DSKW | the CPCWiki description of the DSK and EDSK formats |
| EDSKX | Simon Owen's extensions to the EDSK format |

"our choice" marks a rule that no source gives.

## Licence

GPL-3.0-or-later.
