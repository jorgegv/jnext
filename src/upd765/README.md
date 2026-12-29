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

## Timing

Times are counted in clocks, so a program that measures the chip sees them.

- **The main status register.** RQM, DIO and CB move at measured or published
  instants around command bytes, result bytes and the end of the execution
  phase (6128, HC). In a polled command EXM and DIO appear with the first data
  byte; before it, and during the whole of READ ID, the status shows CB alone
  (KT).
- **Seeking.** Step pulses come at the SPECIFY rate (6128 P47). A read or write
  given while a head still steps runs at once, on the cylinder under the head
  (KT).
- **Disk transfers.** Bytes come at the pace of the disk. A byte read or written
  too late is first lost, with a data error, and then an overrun (6128 P49).
  An MFM sector with N = 0 gives 80 bytes (6128 P46).

What no source gives is a choice, marked "our choice" in the code: among others
the split of the fixed seek time before and after the first step pulse, the
instant RQM rises with INT, R in the result of a failed READ ID, and N = 0 in
READ TRACK.

## Limits

- The phase of single bits on the track is not modelled: a track is a ring of
  bytes with exact address marks. Weak (varying) sectors and multiple copies of
  a sector are not reproduced; the first copy of an image is used.
- Not present: the write with A0 = 0 (the chip ignores it), the VCO/PLL pins,
  the raw drive pins (`DriveBus` stands for them), head load hardware.
- A terminal count ends the data transfer of a read, write or scan. During
  FORMAT it has no effect.
- A real uPD765A does not repeat its internal registers exactly: C, H, R, N in
  the result of a failed READ ID, and after a FORMAT, differ between chips.
  Missing data marks give MA and MD, where some chips also report ND.
- On an overrun DRQ drops at once on both chips; a real uPD765A keeps it until
  the DMA controller acknowledges.
- The position tables of an EDSK ("Offset-Info") are not read.

## Sources

The comments in the code name the source of each rule:

| Name | Source |
|---|---|
| NEC83 p.N | NEC Electronics catalogue of 1982/83, uPD765A/B data sheet, page N |
| NEC87 5-N | a later edition of the same data sheet |
| 6128 Pnn | measurements of a uPD765A at 4 MHz in an Amstrad CPC 6128, test program nn |
| KT | the results of Kevin Thacker's CPC test programs on real machines |
| HC | second-hand statements in published descriptions that cite the NEC catalogues, Intel AP-116, the chip's microcode and measurements; used only where nothing else speaks |
| DSKW | the CPCWiki description of the DSK and EDSK formats |
| EDSKX | Simon Owen's extensions to the EDSK format |

"our choice" marks a rule that no source gives.

## Licence

GPL-3.0-or-later.
