// SPDX-License-Identifier: GPL-3.0-or-later
// All the layers together: controller, drives, disks and image files.

#include <algorithm>

#include "host.h"
#include "t765.h"
#include "upd765/drive.h"
#include "upd765/image.h"

int readme_main();  // the README's program

using host::Bytes;
using host::Host;
using t765::check;
using t765::hex;
using upd765::Clock;
using upd765::Controller;
using upd765::Disk;
using upd765::Drive;
using upd765::DriveSet;
using upd765::kNever;
using upd765::Layout;

namespace {

constexpr Clock kTurn = 800'000;        // 300 rpm at 4 MHz
constexpr Clock kUp = 3 * kTurn;        // ready, at the index hole

// One drive on units 0 and 2, another on 1 and 3, as a two-unit machine.
struct Rig {
    Drive a, b;
    DriveSet set{{&a, &b, &a, &b}};
    Controller fdc{set};
    Host h{fdc};

    // Disk in, motor on, spun up, SPECIFY given.
    void start(Disk disk)
    {
        a.insert(std::move(disk), 0);
        a.set_motor(true, 0);
        h.now = kUp;
        h.specify();
        h.now = 4 * kTurn;
    }
};

Disk disk_of(unsigned cylinders = 40, unsigned heads = 1)
{
    Layout l;
    l.cylinders = cylinders;
    l.heads = heads;
    return Disk::formatted(l);
}

Bytes pattern(unsigned r, std::size_t size = 512)
{
    Bytes b(size);
    for (std::size_t i = 0; i < size; ++i)
        b[i] = static_cast<std::uint8_t>(i * 7 + r * 31);
    return b;
}

Bytes command(std::uint8_t code, std::uint8_t r, std::uint8_t eot, std::uint8_t unit = 0)
{
    return {code, unit, 0, static_cast<std::uint8_t>(unit >> 2), r, 2, eot, 0x2A, 0xFF};
}

bool ready_at(Drive& d, Clock at)
{
    DriveSet set{{&d, nullptr, nullptr, nullptr}};
    return set.lines(0, at).ready;
}

void mechanics_rows()
{
    {
        Drive d;
        d.insert(disk_of(), 0);
        DriveSet set{{&d, nullptr, nullptr, nullptr}};
        d.set_motor(true, 1000);
        const Clock first = set.next_index(0, 1000);
        const Clock second = set.next_index(0, first);
        const Clock third = set.next_index(0, second);
        d.set_motor(false, first + 3000);  // the disk stops 3000 past the index
        const Clock stopped = set.next_index(0, first + 4000);
        d.set_motor(true, 90 * kTurn);
        check("F7V-IDX-01", "the index hole comes every 800,000 clocks, and the angle is kept",
              first == 1000 + kTurn && second == first + kTurn && third == second + kTurn &&
                  stopped == kNever && set.next_index(0, 90 * kTurn) == 91 * kTurn - 3000);
    }
    {
        Drive d, turned;
        d.insert(disk_of(), 0);
        d.set_motor(true, 100);
        turned.insert(disk_of(), 0);
        turned.set_motor(true, 0);
        turned.set_motor(false, 300'000);  // stopped mid-turn for long
        turned.set_motor(true, 10 * kTurn);
        const Clock at = 10 * kTurn + 500'000 + kTurn;  // the second index from here
        check("F7V-RDY-01", "READY at the second index pulse after the motor starts",
              !ready_at(d, 100 + 2 * kTurn - 1) && ready_at(d, 100 + 2 * kTurn) &&
                  !ready_at(turned, at - 1) && ready_at(turned, at));
    }
    {
        Drive d;
        d.set_motor(true, 0);
        const bool empty = !ready_at(d, 50 * kTurn);
        d.insert(disk_of(), 10 * kTurn);
        check("F7V-RDY-03", "no disk: not ready; inserted with the motor on: two index pulses",
              empty && !ready_at(d, 12 * kTurn - 1) && ready_at(d, 12 * kTurn) &&
                  d.eject(13 * kTurn).has_value() && !ready_at(d, 13 * kTurn) && !d.disk());
    }
    {
        Drive d;
        DriveSet set{{&d, nullptr, nullptr, nullptr}};
        const bool at0 = set.lines(0, 0).track0;
        for (int i = 0; i < 100; ++i)
            set.step(0, true, 0);
        const unsigned far = d.cylinder();
        const bool away = set.lines(0, 0).track0;
        for (int i = 0; i < 100; ++i)
            set.step(0, false, 0);
        check("F7V-STP-01", "100 steps in stop at cylinder 83; 100 out at 0, where TRACK0 is on",
              at0 && far == 83 && !away && d.cylinder() == 0 && set.lines(0, 0).track0);
    }
}

// Format cylinder 0 of a blank disk, then write its nine sectors.
bool format_and_write(Rig& rig, std::string& why)
{
    Bytes ids;
    for (std::uint8_t r = 1; r <= 9; ++r)
        ids.insert(ids.end(), {0, 0, r, 2});
    host::Result f = rig.h.run({0x4D, 0x00, 2, 9, 0x52, 0xE5}, ids);
    if (f.hung || f.result.size() != 7 || f.result[0] != 0 || f.result[1] != 0)
        why = "format " + hex(f.result);
    Bytes all;
    for (unsigned r = 1; r <= 9; ++r) {
        const Bytes p = pattern(r);
        all.insert(all.end(), p.begin(), p.end());
    }
    host::Result w = rig.h.run(command(0x45, 1, 9), all);
    if (w.hung || w.result.size() != 7 || w.result[0] != 0x40 || w.result[1] != 0x80)
        why += " write " + hex(w.result);
    host::Result r = rig.h.run(command(0x46, 1, 9));
    if (r.data != all || r.result.size() != 7 || r.result[1] != 0x80 || r.result[2] != 0)
        why += " read " + std::to_string(r.data.size()) + " " + hex(r.result);
    return why.empty();
}

void run_rows()
{
    Rig rig;
    rig.start(Disk(40, 1));
    std::string why;
    const bool ran = format_and_write(rig, why);
    check("F7V-RUN-01", "format, write nine sectors and read them back through the registers", ran,
          why);

    const Disk* disk = rig.a.disk();
    const upd765::WriteResult file = upd765::write_dsk(*disk);
    const upd765::ReadResult back = upd765::read_dsk(file.bytes.data(), file.bytes.size());
    bool same = file.error == upd765::ImageError::None && back.disk && back.notes.empty() &&
                back.disk->track(0, 0);
    if (same) {
        const auto s = back.disk->track(0, 0)->sectors();
        same = s.size() == 9;
        for (unsigned i = 0; same && i < 9; ++i)
            same = s[i].id.r == i + 1 && s[i].data == pattern(i + 1) && s[i].data_crc_ok;
    }
    check("F7V-RUN-02", "the disk so written, saved as a DSK and read again: equal", same);
}

void wiring_rows()
{
    {
        std::string got;
        for (const unsigned heads : {1u, 2u}) {
            Rig rig;
            rig.start(disk_of(40, heads));
            const host::Result r = rig.h.run({0x4A, 0x04});  // READ ID, head 1
            got += r.result.size() == 7 ? std::to_string(r.result[4]) + " " : "? ";
        }
        check("F7V-HED-01", "head 1 reads side 0 of a one-sided disk, side 1 of a two-sided one",
              got == "0 1 ", got);
    }
    {
        Rig rig;
        Disk d = disk_of();
        d.write_protected = true;
        rig.start(std::move(d));
        const Bytes st3 = [&] {
            rig.h.send({0x04, 0x00});
            return Bytes{rig.h.get()};
        }();
        const Bytes before = rig.a.disk()->save_state();
        const host::Result w = rig.h.run(command(0x45, 1, 1), {0x11});
        check("F7V-WPR-01", "a protected disk: ST3 40h; a write ends 40 02 and changes nothing",
              (st3[0] & 0x40) && w.result.size() == 7 && w.result[0] == 0x40 &&
                  w.result[1] == 0x02 && rig.a.disk()->save_state() == before,
              hex(st3) + hex(w.result));
    }
    {
        Rig rig;
        rig.start(disk_of());
        while (rig.h.sense() != Bytes{0x80}) {  // the ready changes of the start
        }
        rig.h.send({0x0F, 0x02, 5});  // SEEK unit 2 to cylinder 5
        rig.h.wait(2'000'000);
        const Bytes seek = rig.h.sense();
        rig.h.send({0x04, 0x02});
        const std::uint8_t away = rig.h.get();
        rig.h.send({0x04, 0x00});
        const std::uint8_t unit0 = rig.h.get();
        check("F7V-MIR-01", "units 2 and 3 wired as mirrors are the same drives",
              seek == Bytes{0x22, 5} && rig.a.cylinder() == 5 && rig.b.cylinder() == 0 &&
                  !(away & 0x10) && !(unit0 & 0x10),
              hex(seek) + std::to_string(rig.a.cylinder()));
    }
}

// Serve `count` bytes of a read, leaving the command running.
void take(Host& h, std::size_t count, Bytes& into)
{
    while (count && h.fdc->view().phase == Controller::View::Phase::Execution) {
        if ((h.status() & 0xE0) == 0xE0) {
            into.push_back(h.fdc->read_data(h.now));
            --count;
        }
        h.idle();
    }
}

// Save the machine in the middle of a data field, finish; restore and finish
// again, also on a clock with another origin.
void state_row()
{
    Rig rig;
    rig.start(Disk(40, 1));
    std::string why;
    format_and_write(rig, why);  // nine sectors with different data
    rig.h.send(command(0x46, 1, 3));
    Bytes head;
    take(rig.h, 700, head);
    std::uint8_t drive_state[Drive::kStateSize], fdc_state[Controller::kStateSize];
    rig.a.save(drive_state);
    rig.fdc.save(fdc_state);
    const Disk copy = *rig.a.disk();
    const Clock now = rig.h.now;
    const host::Result first = rig.h.finish();

    bool ok = head.size() == 700 && !first.data.empty() && first.result.size() == 7;
    for (const Clock origin : {now, now + 1'000'000'007, Clock{5000}}) {
        Rig again;
        again.a.insert(copy, 0);
        ok = ok && again.a.load(drive_state, sizeof drive_state) &&
             again.fdc.load(fdc_state, sizeof fdc_state);
        if (origin != now) {
            again.a.rebase(now, origin);
            again.fdc.rebase(now, origin);
        }
        again.h.now = origin;
        const host::Result second = again.h.finish();
        ok = ok && second.data == first.data && second.result == first.result &&
             second.end - origin == first.end - now;
    }
    Drive other;
    std::uint8_t unchanged[Drive::kStateSize], after[Drive::kStateSize];
    other.save(unchanged);
    std::uint8_t bad[Drive::kStateSize];
    std::copy(drive_state, drive_state + Drive::kStateSize, bad);
    bad[0] ^= 1;
    ok = ok && !other.load(bad, sizeof bad) && !other.load(drive_state, sizeof drive_state - 1);
    other.save(after);
    ok = ok && std::equal(after, after + Drive::kStateSize, unchanged);
    check("F7V-ST-01", "drive and controller saved in a data field and loaded: the same continuation",
          ok, std::to_string(first.data.size()));
}

void timing_rows()
{
    Rig rig;
    rig.start(disk_of());
    rig.h.now = 6 * kTurn;  // the index hole
    const host::Result r = rig.h.run(command(0x46, 1, 9));
    const Clock took = r.end - 6 * kTurn;
    check("F7V-TIM-01", "nine sectors in ID order are read within one turn",
          r.data.size() == 9 * 512 && took > 7 * kTurn / 8 && took < kTurn, std::to_string(took));
}

}  // namespace

int main()
{
    mechanics_rows();
    run_rows();
    wiring_rows();
    state_row();
    timing_rows();
    check("F7V-README-01", "the README's program reads back the sector it wrote", readme_main() == 0);
    return t765::summary();
}
