// SPDX-License-Identifier: GPL-3.0-or-later
// Drive: the mechanics of one floppy drive over a Disk (motor, rotation, index
// hole, READY, head position). DriveSet: the wiring of the controller's unit
// select lines to drives; it is the DriveBus you give to a Controller.
//
// Call order: before a Drive is changed (set_motor, insert, eject) at time
// `now`, call Controller::run_until(now). Unlike the chip, a Drive takes a
// `now` above kTimeLimit, kNever included, as kTimeLimit, not as "no time".
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>

#include "upd765/bus.h"
#include "upd765/medium.h"
#include "upd765/types.h"

namespace upd765 {

struct DriveProfile {
    Clock clock_hz = 4'000'000;   // rate of the Clock
    unsigned rpm = 300;
    unsigned last_cylinder = 83;  // the head stops there
    unsigned heads = 2;
    bool one_sided_disk_ignores_head = true;  // head 1 then reads side 0
    unsigned ready_index_pulses = 2;          // READY at this pulse after the motor starts
    Clock motor_cut_grace = 4'000;            // a motor stop this short keeps READY
};

class Drive {
public:
    static constexpr std::size_t kStateSize = 160;

    explicit Drive(DriveProfile profile = {});

    // Puts a disk in; returns the one that was in. The drive owns it. The motor
    // and the head stay as they are; a turning disk put in is not READY until
    // it has spun up.
    std::optional<Disk> insert(Disk disk, Clock now);
    std::optional<Disk> eject(Clock now);
    Disk* disk() { return disk_ ? &*disk_ : nullptr; }  // nullptr: empty
    const Disk* disk() const { return disk_ ? &*disk_ : nullptr; }
    void set_motor(bool on, Clock now);
    bool motor() const { return motor_; }
    unsigned cylinder() const { return cylinder_; }

    // The state of the mechanics, never of the disk: it includes how often
    // each varying region was read, so a restored run reads what the first did.
    void save(std::uint8_t (&out)[kStateSize]) const;
    // False, and nothing changes, if `data` is not a valid saved state.
    bool load(const std::uint8_t* data, std::size_t size);
    // You restarted your clock: what was `old_now` is now `new_now`.
    void rebase(Clock old_now, Clock new_now);

private:
    friend class DriveSet;
    Clock turn() const;
    Clock angle(Clock at) const;
    Clock spin_needed(Clock from_angle) const;
    DriveLines lines(Clock at) const;
    void step(bool inward);
    Clock next_index(Clock after) const;
    const Track* track_under(unsigned head) const;
    bool next_mark(unsigned head, Encoding encoding, Clock from, Clock until, Mark& out) const;
    Cell read(unsigned head, Encoding encoding, Clock at);
    std::uint32_t pass_of(unsigned head, std::uint32_t first, bool starting);
    Cell write(unsigned head, Encoding encoding, Clock at, std::uint8_t value, Write kind);

    DriveProfile profile_;
    std::optional<Disk> disk_;
    bool motor_ = false;
    Clock angle_ref_ = 0;        // when the motor started
    Clock angle_base_ = 0;       // disk angle (clocks past the index) at that time
    Clock off_at_ = kNever;      // when the motor stopped; kNever: long ago
    Clock spin_left_ = kNever;   // running time still needed for READY, from angle_ref_
    unsigned cylinder_ = 0;
    // How often the varying regions read last were read, the latest first; one
    // not among these eight starts again (our choice).
    struct Pass {
        std::uint8_t cylinder = 0, head = 0;
        std::uint16_t position = 0;
        std::uint32_t count = 0;
    };
    std::array<Pass, 8> passes_{};
    std::uint32_t evictions_ = 0;  // entries dropped from passes_
};

// Unit select wiring. Drives are not owned and must outlive the set. A null
// pointer is a unit with no drive; the same drive twice is a mirrored unit
// (a machine that wires only US0 uses {&a, &b, &a, &b}).
class DriveSet final : public DriveBus {
public:
    explicit DriveSet(std::array<Drive*, 4> units) : units_(units) {}

    DriveLines lines(unsigned unit, Clock at) override;
    void step(unsigned unit, bool inward, Clock at) override;
    void head_load(unsigned unit, bool loaded, Clock at) override;
    Clock next_index(unsigned unit, Clock after) override;
    bool next_mark(unsigned unit, unsigned head, Encoding encoding, Clock from, Clock until,
                   Mark& out) override;
    Cell read(unsigned unit, unsigned head, Encoding encoding, Clock at) override;
    Cell write(unsigned unit, unsigned head, Encoding encoding, Clock at, std::uint8_t value,
               Write kind) override;

private:
    std::array<Drive*, 4> units_;
};

}  // namespace upd765
