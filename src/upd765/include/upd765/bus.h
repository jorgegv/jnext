// SPDX-License-Identifier: GPL-3.0-or-later
// DriveBus: everything the controller needs from the outside world, the drive
// side of the chip's pins. Implement it to give the controller your own disk
// layer, or use upd765::DriveSet (drive.h), which implements it over Drive.
#pragma once

#include <cstdint>

#include "upd765/types.h"

namespace upd765 {

// Levels of the status lines of one drive at one instant; true = asserted.
struct DriveLines {
    bool ready = false;
    bool write_protected = false;
    bool track0 = false;
    bool two_side = false;
    bool fault = false;
};

// An address mark as a data separator finds it: three sync bytes with a
// missing clock (MFM: A1), then the byte that names the mark. In FM the mark
// byte itself carries the missing clock and there are no sync bytes.
struct Mark {
    Clock sync = 0;          // start of the first A1 (FM: of the mark byte)
    Clock end = 0;           // end of the mark byte
    std::uint8_t value = 0;  // FE (ID), FB (data), F8 (deleted data), or other
};

// One byte on the track.
struct Cell {
    Clock start = 0;
    Clock end = 0;
    std::uint8_t value = 0;
};

// Clock pattern of a byte being written.
enum class Write : std::uint8_t {
    Data,    // an ordinary byte
    MarkA1,  // MFM sync byte of an address mark (A1, missing clock)
    MarkC2,  // MFM sync byte of the index mark (C2, missing clock)
    MarkFM,  // FM mark byte (missing clock)
};

// Contract, for implementers:
//  - `unit` is 0..3 (the chip's US1, US0), `head` is 0..1.
//  - For one unit, the calls come with non-decreasing `at`. A caller that
//    changes something behind the bus (motor, disk) must first let the
//    controller run up to that instant (Controller::run_until).
//  - next_mark returns the first mark with sync >= from and sync < until.
//    Marks with fewer than three sync bytes (MFM) do not count.
//  - read never fails: an empty or unformatted surface returns some byte.
//  - write on a protected or absent disk changes nothing; it still returns
//    the cell, so that time passes.
//  - Every returned cell has end > start >= at. The controller protects
//    itself against a bus that breaks this (it cannot be hung by one).
//  - The bus must outlive the controller.
class DriveBus {
public:
    virtual ~DriveBus() = default;

    // The status lines of a drive.
    virtual DriveLines lines(unsigned unit, Clock at) = 0;
    // One step pulse; inward means towards higher cylinder numbers.
    virtual void step(unsigned unit, bool inward, Clock at) = 0;
    // The head load line of a drive changed.
    virtual void head_load(unsigned unit, bool loaded, Clock at) = 0;
    // The next index pulse after `after`; kNever if none will come.
    virtual Clock next_index(unsigned unit, Clock after) = 0;
    // The next address mark on a track. Returns false if there is none.
    virtual bool next_mark(unsigned unit, unsigned head, Encoding encoding, Clock from, Clock until,
                           Mark& out) = 0;
    // The byte whose cell starts at or after `at`.
    virtual Cell read(unsigned unit, unsigned head, Encoding encoding, Clock at) = 0;
    // Write the byte into the cell that starts at or after `at`.
    virtual Cell write(unsigned unit, unsigned head, Encoding encoding, Clock at,
                       std::uint8_t value, Write kind) = 0;
};

}  // namespace upd765
