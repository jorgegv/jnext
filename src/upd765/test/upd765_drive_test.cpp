// SPDX-License-Identifier: GPL-3.0-or-later
// All the layers together: controller, drives, disks and image files.

#include <algorithm>

#include "host.h"
#include "make_disk.h"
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
        // Ready at 2 turns. A cut of 56 us, then one of 5 ms.
        Drive brief, longer;
        for (Drive* d : {&brief, &longer}) {
            d->insert(disk_of(), 0);
            d->set_motor(true, 0);
            d->set_motor(false, 2 * kTurn + 1000);
        }
        const Clock off = 2 * kTurn + 1000;
        brief.set_motor(true, off + 224);
        longer.set_motor(true, off + 20'000);
        // The disk stood still for the cut: it turns on from the same angle.
        const Clock back = off + 20'000 + (kTurn - 1000) + kTurn;
        check("F7V-RDY-02", "a motor cut of 56 us keeps READY; after 5 ms it takes two index pulses "
              "(6128 P50)",
              ready_at(brief, off + 224) && !ready_at(longer, off + 20'000) &&
                  !ready_at(longer, back - 1) && ready_at(longer, back));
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

void limit_rows()
{
    {
        Drive d;
        d.insert(disk_of(), 0);
        DriveSet set{{&d, nullptr, nullptr, nullptr}};
        d.set_motor(true, 0);
        d.disk()->write_protected = true;
        const auto before = d.disk()->save_state();
        set.write(0, 0, upd765::Encoding::MFM, kUp + 5000, 0x55, upd765::Write::Data);
        check("F7V-WPR-02", "a write to a protected disk through the bus changes nothing",
              d.disk()->save_state() == before && !d.disk()->modified());
    }
    {
        upd765::DriveProfile huge;
        huge.clock_hz = kNever;
        huge.ready_index_pulses = ~0u;
        Drive d, odd(huge);
        d.insert(disk_of(), 0);
        odd.insert(disk_of(), 0);
        DriveSet set{{&d, &odd, nullptr, nullptr}};
        d.set_motor(true, 0);
        odd.set_motor(true, 0);
        const Clock late = kNever - 10;
        bool ok = set.next_index(0, late) == kNever && !set.lines(1, kUp).ready;
        for (const unsigned unit : {0u, 2u}) {  // a drive, and none
            const upd765::Cell r = set.read(unit, 0, upd765::Encoding::MFM, late);
            const upd765::Cell w =
                set.write(unit, 0, upd765::Encoding::MFM, late, 0x55, upd765::Write::Data);
            ok = ok && r.start >= late && r.end >= r.start && w.start >= late && w.end >= w.start;
        }
        // The motor switched at kNever, or a clock moved there: still a state
        // that loads.
        d.set_motor(false, kNever - 3);
        std::uint8_t state[Drive::kStateSize];
        d.save(state);
        ok = ok && d.load(state, sizeof state);
        d.set_motor(true, kNever);
        d.save(state);
        ok = ok && d.load(state, sizeof state);
        d.rebase(5, kNever);
        d.save(state);
        ok = ok && d.load(state, sizeof state);
        check("F7V-CLK-01", "at the end of the Clock no sum wraps, and the drive state loads", ok);
    }
}

// --- Random sessions, twice -----------------------------------------------

// Mostly valid commands on two formatted disks. With `swap`, controller,
// drives and disks are saved and loaded into new ones before commands and at
// some status polls. Returns what the host saw and the two disks at the end.
std::string session(std::uint32_t seed, bool swap, unsigned& normal, unsigned& swaps)
{
    Rig rig;
    for (Drive* d : {&rig.a, &rig.b}) {
        d->insert(disk_of(6, 2), 0);
        d->set_motor(true, 0);
    }
    rig.h.now = kUp;
    rig.h.specify();
    std::uint32_t roll = seed * 2654435761u + 1;
    const auto next = [&roll](unsigned below) {
        roll = roll * 1103515245u + 12345u;
        return (roll >> 16) % below;
    };
    std::uint32_t polls = seed;
    const auto save_load = [&] {
        ++swaps;
        for (Drive* d : {&rig.a, &rig.b}) {
            std::uint8_t mechanics[Drive::kStateSize];
            d->save(mechanics);
            const auto saved = d->disk()->save_state();
            auto disk = Disk::load_state(saved.data(), saved.size());
            *d = Drive{};
            if (disk)
                d->insert(std::move(*disk), 0);
            if (!d->load(mechanics, sizeof mechanics))
                ++swaps;  // shows as a difference below
        }
        std::uint8_t state[Controller::kStateSize];
        rig.fdc.save(state);
        rig.fdc = Controller(rig.set);
        rig.fdc.load(state, sizeof state);
    };
    if (swap)
        rig.h.hook = [&](Host&) {
            polls = polls * 1103515245u + 12345u;
            if ((polls >> 16) % 997 == 0)
                save_load();
        };
    std::string log;
    for (int i = 0; i < 60; ++i) {
        if (swap)
            save_load();
        const std::uint8_t unit = static_cast<std::uint8_t>(next(2));
        const std::uint8_t head = static_cast<std::uint8_t>(next(2));
        const std::uint8_t sel = static_cast<std::uint8_t>(unit | (head << 2));
        const std::uint8_t c = rig.fdc.view().pcn[unit];
        const std::uint8_t r = static_cast<std::uint8_t>(1 + next(9));
        const std::uint8_t eot = static_cast<std::uint8_t>(r + next(10u - r));
        const std::uint8_t mt = next(4) ? 0 : 0x80;
        const std::uint8_t sk = next(2) ? 0x20 : 0;
        Bytes cmd, feed;
        for (int k = 0; k < 256; ++k)
            feed.push_back(static_cast<std::uint8_t>(next(3) ? 0xFF : next(256)));
        const unsigned kind = next(9);
        const auto transfer = [&](std::uint8_t code) {
            return Bytes{code, sel, c, head, r, 2, eot, 0x2A, 0xFF};
        };
        switch (kind) {
        case 0: cmd = transfer(static_cast<std::uint8_t>(0x46 | mt | sk)); break;
        case 1: cmd = transfer(static_cast<std::uint8_t>(0x45 | mt)); break;
        case 2: cmd = transfer(static_cast<std::uint8_t>(0x49 | mt)); break;
        case 3: cmd = transfer(static_cast<std::uint8_t>(0x4C | mt | sk)); break;
        case 4: cmd = transfer(0x42); break;
        case 5:
            cmd = transfer(static_cast<std::uint8_t>((next(2) ? 0x51 : next(2) ? 0x59 : 0x5D) | mt));
            cmd[8] = 1;  // STP
            break;
        case 6:
            cmd = Bytes{0x4D, sel, 2, 9, 0x52, static_cast<std::uint8_t>(next(256))};
            feed.clear();
            for (std::uint8_t s = 1; s <= 9; ++s)
                feed.insert(feed.end(), {c, head, s, 2});
            break;
        case 7: cmd = Bytes{0x4A, sel}; break;
        default:
            cmd = Bytes{0x0F, sel, static_cast<std::uint8_t>(next(6))};
            break;
        }
        rig.h.send(cmd);
        if (kind == 8) {
            rig.h.wait(100'000 + 40'000 * next(20));
            for (int s = 0; s < 3; ++s)
                log += hex(rig.h.sense());
            continue;
        }
        Bytes moved;
        if (next(3) == 0) {  // TC after some bytes
            const std::size_t after = 1 + next(1500);
            std::size_t n = 0;
            while (n < after && rig.fdc.view().phase == Controller::View::Phase::Execution) {
                const std::uint8_t s = rig.h.status();
                if ((s & 0xA0) == 0xA0) {
                    if (s & 0x40)
                        moved.push_back(rig.fdc.read_data(rig.h.now));
                    else
                        rig.fdc.write_data(feed[n % feed.size()], rig.h.now);
                    ++n;
                }
                rig.h.idle();
            }
            rig.fdc.terminal_count(rig.h.now);
        }
        // Now and then the host stops short: an overrun.
        const host::Result res = rig.h.finish(feed, next(8) ? SIZE_MAX : next(700));
        const bool good = res.result.size() == 7 &&
                          ((res.result[0] & 0xC0) == 0 || res.result[1] == 0x80);
        normal += good;
        log += hex(moved) + hex(res.data) + hex(res.result) + std::to_string(res.end) +
               (res.hung ? "HUNG " : " ");
    }
    for (Drive* d : {&rig.a, &rig.b}) {
        const auto disk = d->disk()->save_state();
        log.append(disk.begin(), disk.end());
    }
    return log;
}

void session_row()
{
    std::string bad;
    unsigned normal = 0, swapped_normal = 0, swaps = 0, none = 0;
    for (std::uint32_t seed = 1; seed <= 6; ++seed) {
        const std::string a = session(seed, false, normal, none);
        const std::string b = session(seed, true, swapped_normal, swaps);
        if (a != b || a.find("HUNG") != std::string::npos)
            bad += std::to_string(seed) + " ";
    }
    check("F7V-ST-02", "random sessions continue the same through save and load of every part",
          bad.empty() && normal > 180 && normal == swapped_normal && swaps > 360,
          bad + "normal " + std::to_string(normal) + " swaps " + std::to_string(swaps));
}

// --- Protected disks, read through the registers ----------------------------

Disk image(const std::vector<make_disk::Track>& tracks)
{
    const Bytes file = make_disk::edsk(static_cast<unsigned>(tracks.size()), 1, tracks);
    upd765::ReadOptions options;
    options.speedlock_weak = true;
    upd765::ReadResult r = upd765::read_dsk(file.data(), file.size(), options);
    return r.disk ? std::move(*r.disk) : Disk(1, 1);
}

make_disk::Sector plain(std::uint8_t r, std::uint8_t n, const Bytes& data, std::uint8_t st = 0)
{
    make_disk::Sector s;
    s.r = r;
    s.n = n;
    s.st1 = s.st2 = st;
    s.data = data;
    return s;
}

// Sector r stored twice: 256 bytes of `a`, 256 of `b`.
make_disk::Sector twice(std::uint8_t r, std::uint8_t a, std::uint8_t b)
{
    Bytes data(512, b);
    std::fill_n(data.begin(), 256, a);
    return plain(r, 1, data, 0x20);
}

make_disk::Track speedlock()
{
    make_disk::Track t = make_disk::uniform(0, 0);
    t.sectors[1] = plain(2, 2, Bytes(512, 0x5A), 0x20);
    return t;
}

// READ DATA of one sector.
host::Result one(Rig& rig, std::uint8_t r, std::uint8_t n, std::uint8_t c = 0)
{
    return rig.h.run({0x46, 0, c, 0, r, n, r, 0x2A, 0xFF});
}

void seek(Rig& rig, std::uint8_t cylinder)
{
    rig.h.send({0x0F, 0, cylinder});
    rig.h.wait(4 * kTurn);
    rig.h.sense();
}

// READ DATA of one sector, or WRITE DATA with `data`; `mfm` 0 for FM.
host::Result move(Rig& rig, std::uint8_t r, std::uint8_t n, std::uint8_t mfm,
                  const Bytes& data = {})
{
    const std::uint8_t op = static_cast<std::uint8_t>(mfm | (data.empty() ? 0x06 : 0x05));
    return rig.h.run({op, 0, 0, 0, r, n, r, 0x2A, 0xFF}, data);
}

// The disk saved as an EDSK and put in another drive; `notes`: the reader had some.
Disk saved(const Rig& rig, Bytes& file, bool& notes)
{
    file = upd765::write_dsk(*rig.a.disk(), upd765::Format::Edsk).bytes;
    upd765::ReadResult r = upd765::read_dsk(file.data(), file.size());
    notes = !r.disk || !r.notes.empty();
    return r.disk ? std::move(*r.disk) : Disk(1, 1);
}

void written_rows()
{
    Bytes file;
    bool notes = false;
    {
        // Nine FM sectors formatted and then written: the data marks land an odd
        // number of units after their IDs.
        Rig rig;
        rig.start(Disk(1, 1));
        Bytes ids;
        for (std::uint8_t r = 1; r <= 9; ++r)
            ids.insert(ids.end(), {0, 0, r, 1});
        rig.h.run({0x0D, 0, 1, 9, 0x10, 0xE5}, ids);
        for (std::uint8_t r = 1; r <= 9; ++r)
            move(rig, r, 1, 0, pattern(r, 256));
        Rig again;
        again.start(saved(rig, file, notes));
        std::string bad;
        for (std::uint8_t r = 1; r <= 9; ++r)
            if (move(again, r, 1, 0).data != pattern(r, 256))
                bad += std::to_string(r) + " ";
        check("F7V-RUN-13", "FM: formatted, written, saved and read back, all nine sectors",
              !notes && bad.empty(), bad);
    }
    for (const unsigned extra : {0u, 60u}) {
        // An FM image, its second sector with `extra` bytes stored past the size.
        make_disk::Track t;
        t.mode = 1;
        t.n = 1;
        t.sectors = {plain(1, 1, Bytes(256, 0x11)), plain(2, 1, Bytes(256 + extra, 0x4E))};
        Rig rig;
        rig.start(image({t}));
        const host::Result w = move(rig, 2, 1, 0, pattern(2, 256));
        Rig again;
        again.start(saved(rig, file, notes));
        const host::Result r = move(again, 2, 1, 0);
        const bool ok = !notes && w.data.empty() && r.data == pattern(2, 256) &&
                        move(again, 1, 1, 0).data == Bytes(256, 0x11);
        if (!extra)
            check("F7V-RUN-14", "an FM image: a written sector is in the saved file", ok, hex(r.result));
        else
            check("F7V-RUN-15", "the same for a sector with stored gap bytes", ok, hex(r.result));
    }
    {
        // 1500 bytes stored and exactly 1024 to the next sector's sync.
        const make_disk::Track t = {{plain(1, 2, Bytes(1500, 0x5A), 0x20), plain(2, 2, Bytes(512, 0x22))}};
        const Bytes in = make_disk::with_offsets(make_disk::edsk(1, 1, {t}), {{6250, 200, 1284}});
        upd765::ReadResult read = upd765::read_dsk(in.data(), in.size());
        Rig rig;
        rig.start(read.disk ? std::move(*read.disk) : Disk(1, 1));
        move(rig, 1, 2, 0x40, pattern(1));
        Rig again;
        again.start(saved(rig, file, notes));
        const host::Result a = move(again, 1, 2, 0x40), b = move(again, 1, 2, 0x40);
        check("F7V-RUN-16", "stored gap bytes never make a length that reads as copies",
              a.data == pattern(1) && b.data == pattern(1), hex(a.result) + hex(b.result));
    }
    {
        // The last sector's gap bytes cross the index: 590 to the first one's sync.
        make_disk::Track t;
        t.sectors = {plain(1, 2, Bytes(512, 0x11)), plain(2, 2, Bytes(900, 0x4E), 0x20)};
        const Bytes in = make_disk::with_offsets(make_disk::edsk(1, 1, {t}), {{6250, 300, 5900}});
        upd765::ReadResult read = upd765::read_dsk(in.data(), in.size());
        Rig rig;
        rig.start(read.disk ? std::move(*read.disk) : Disk(1, 1));
        move(rig, 2, 2, 0x40, pattern(2));
        Rig again;
        again.start(saved(rig, file, notes));
        const unsigned length = file.size() > 0x127 ? file[0x126] + 256u * file[0x127] : 0;
        check("F7V-RUN-17", "gap bytes across the index end where the first sector starts",
              !notes && length == 590 && move(again, 2, 2, 0x40).data == pattern(2),
              std::to_string(length));
    }
    {
        // An MFM N = 0 write leaves a field the chip cannot find (6128 P46).
        Rig rig;
        rig.start(image({make_disk::uniform(0, 0, 3, 0)}));
        move(rig, 2, 0, 0x40, pattern(2, 128));
        const Bytes now = move(rig, 2, 0, 0x40).result;
        Rig again;
        again.start(saved(rig, file, notes));
        const host::Result two = move(again, 2, 0, 0x40), three = move(again, 3, 0, 0x40);
        check("F7V-RUN-18", "a sector left without a data mark is saved so, not as it was",
              now.size() == 7 && now[1] == 0x01 && two.result == now && two.data.empty() &&
                  !three.data.empty() && three.data[0] == 3,
              hex(now) + hex(two.result));
    }
}

void protected_rows()
{
    {
        make_disk::Track t;
        t.cylinder = 0;
        Bytes stored(6305);
        for (std::size_t i = 0; i < stored.size(); ++i)
            stored[i] = static_cast<std::uint8_t>(i * 11 + i / 256);
        t.sectors = {plain(1, 6, stored, 0x20)};
        Rig rig;
        rig.start(image({t}));
        const host::Result r = one(rig, 1, 6);
        check("F7V-RUN-03", "the 8K sector with 6305 stored bytes: they read back, then 40 20 20 (SAM)",
              r.data.size() == 8192 && std::equal(stored.begin(), stored.end(), r.data.begin()) &&
                  r.result.size() == 7 && r.result[0] == 0x40 && r.result[1] == 0x20 &&
                  r.result[2] == 0x20,
              std::to_string(r.data.size()) + " " + hex(r.result));
    }
    {
        Rig rig;
        rig.start(image({speedlock()}));
        const Bytes file = upd765::write_dsk(*rig.a.disk()).bytes;
        std::vector<Bytes> reads;
        bool ok = true;
        for (int i = 0; i < 4; ++i) {
            const host::Result r = one(rig, 2, 2);
            ok = ok && r.data.size() == 512 && r.result.size() == 7 && r.result[1] == 0x20 &&
                 r.result[2] == 0x20 && Bytes(r.data.begin(), r.data.begin() + 336) == Bytes(336, 0x5A);
            reads.push_back(r.data);
        }
        ok = ok && reads[0] != reads[1] && reads[1] != reads[2] && reads[2] != reads[3];
        // Twice from one state: the same bytes.
        std::uint8_t mechanics[Drive::kStateSize], chip[Controller::kStateSize];
        rig.a.save(mechanics);
        rig.fdc.save(chip);
        const Disk copy = *rig.a.disk();
        const Clock now = rig.h.now;
        const Bytes first = one(rig, 2, 2).data, second = one(rig, 2, 2).data;
        Rig again;
        again.a.insert(copy, 0);
        ok = ok && again.a.load(mechanics, sizeof mechanics) && again.fdc.load(chip, sizeof chip);
        again.h.now = now;
        ok = ok && one(again, 2, 2).data == first && one(again, 2, 2).data == second &&
             first != second;
        // Reading changes nothing in the file; a disk put in starts over.
        ok = ok && !rig.a.disk()->modified() && upd765::write_dsk(*rig.a.disk()).bytes == file;
        rig.a.insert(image({speedlock()}), rig.h.now);
        rig.h.wait(4 * kTurn);
        rig.h.sense();
        ok = ok && one(rig, 2, 2).data == reads[0];
        check("F7V-RUN-04", "a weak sector differs read by read, and reads the same from the same "
              "state", ok);
    }
    {
        // Sectors 2 and 4 of two cylinders, at the same places, two copies each.
        std::vector<make_disk::Track> tracks(2);
        for (std::uint8_t c = 0; c < 2; ++c) {
            tracks[c].cylinder = c;
            tracks[c].sectors = {plain(1, 1, Bytes(256, 1)),
                                 twice(2, static_cast<std::uint8_t>(0x20 + 16 * c),
                                       static_cast<std::uint8_t>(0x21 + 16 * c)),
                                 plain(3, 1, Bytes(256, 3)), twice(4, 0x40, 0x41)};
            tracks[c].sectors[1].c = c;
            tracks[c].sectors[3].c = c;
        }
        Rig rig;
        rig.start(image(tracks));
        Bytes got;
        const auto read = [&](std::uint8_t r, std::uint8_t c) {
            const host::Result res = one(rig, r, 1, c);
            got.push_back(res.data.empty() ? 0 : res.data[0]);
        };
        read(2, 0);
        read(4, 0);
        read(2, 0);
        read(2, 0);
        read(4, 0);
        seek(rig, 1);
        read(2, 1);
        read(2, 1);
        seek(rig, 0);
        read(2, 0);
        check("F7V-RUN-05", "each sector with copies takes them in turn, by itself",
              got == Bytes{0x20, 0x40, 0x21, 0x20, 0x41, 0x30, 0x31, 0x21}, hex(got));
    }
    {
        // Sector 7 and, inside what sector 8 reads, the same bytes at 512h.
        make_disk::Track t = make_disk::uniform(0, 0, 8, 1, 0);
        Bytes seven(256), eight(32768, 0x99);
        for (std::size_t i = 0; i < seven.size(); ++i)
            seven[i] = static_cast<std::uint8_t>(i ^ 0xA5);
        t.sectors[7].data = seven;
        std::copy(seven.begin(), seven.end(), eight.begin() + 0x512);
        t.sectors.push_back(plain(8, 8, eight, 0x20));
        Rig rig;
        rig.start(image({t}));
        const host::Result a = one(rig, 7, 1), b = one(rig, 8, 8);
        check("F7V-RUN-06", "OperaSoft's check: sector 7's bytes are at 512h of sector 8 (SAM)",
              a.data == seven && b.data.size() == 32768 &&
                  std::equal(seven.begin(), seven.end() - 1, b.data.begin() + 0x512) &&
                  b.result.size() == 7 && b.result[1] == 0x20,
              std::to_string(a.data.size()) + " " + std::to_string(b.data.size()));
    }
    {
        // Eight varying sectors read, the first twice more, then a ninth: the
        // second is now the one read longest ago.
        make_disk::Track t;
        for (std::uint8_t r = 1; r <= 9; ++r)
            t.sectors.push_back(twice(r, r, static_cast<std::uint8_t>(0x80 + r)));
        Rig rig;
        rig.start(image({t}));
        for (std::uint8_t r = 1; r <= 8; ++r)
            one(rig, r, 1);
        one(rig, 1, 1);
        one(rig, 1, 1);
        one(rig, 9, 1);
        Bytes got;
        for (const std::uint8_t r : {1, 3, 4, 5, 6, 7, 8}) {
            const Bytes data = one(rig, r, 1).data;
            got.push_back(data.empty() ? std::uint8_t{0} : data[0]);
        }
        // Each of these takes its second copy next; sector 1, read three times, its fourth.
        check("F7V-RUN-07", "the passes of the eight regions read last are kept (our choice)",
              got == Bytes{0x81, 0x83, 0x84, 0x85, 0x86, 0x87, 0x88}, hex(got));
    }
    {
        // A drive state that names a pass outside the disk limits is refused.
        Drive d;
        std::uint8_t state[Drive::kStateSize];
        d.save(state);
        // After the tag, version, size, motor, four times and the cylinder:
        // cylinder, head, position (16 bits), count (32 bits) of each pass.
        const std::size_t first = 45;
        std::string bad;
        const std::pair<std::size_t, int> changes[] = {{first, 128}, {first + 1, 2},
                                                       {first + 3, 0x1A}, {first + 68, 1}};
        for (const auto& c : changes) {
            std::uint8_t copy[Drive::kStateSize];
            std::copy(state, state + Drive::kStateSize, copy);
            copy[c.first] = static_cast<std::uint8_t>(c.second);
            if (d.load(copy, sizeof copy))
                bad += std::to_string(c.first) + " ";
        }
        if (!d.load(state, sizeof state))
            bad += "plain";
        check("F7V-ST-03", "a drive state with an impossible pass record is refused", bad.empty(), bad);
    }
    for (const unsigned count : {9u, 16u}) {
        make_disk::Track t;
        for (std::uint8_t r = 1; r <= count; ++r)
            t.sectors.push_back(twice(r, r, static_cast<std::uint8_t>(0x80 + r)));
        // One turn over every sector: the first byte of each.
        const auto round = [count](Rig& rig) {
            Bytes got;
            for (std::uint8_t r = 1; r <= count; ++r) {
                const Bytes data = one(rig, r, 1).data;
                got.push_back(data.empty() ? std::uint8_t{0} : data[0]);
            }
            return got;
        };
        Rig rig;
        rig.start(image({t}));
        std::vector<Bytes> rounds;
        for (int i = 0; i < 8; ++i)
            rounds.push_back(round(rig));
        std::string bad;
        for (unsigned r = 1; r <= count; ++r) {
            bool first = false, second = false;
            for (const Bytes& b : rounds) {
                first = first || b[r - 1] == r;
                second = second || b[r - 1] == 0x80 + r;
            }
            if (!first || !second)
                bad += std::to_string(r) + " ";
        }
        // The same goes on from a saved state, and a disk put in starts over.
        std::uint8_t mechanics[Drive::kStateSize], chip[Controller::kStateSize];
        rig.a.save(mechanics);
        rig.fdc.save(chip);
        const Disk copy = *rig.a.disk();
        const Clock now = rig.h.now;
        const Bytes next = round(rig), after = round(rig);
        Rig again;
        again.a.insert(copy, 0);
        const bool loaded =
            again.a.load(mechanics, sizeof mechanics) && again.fdc.load(chip, sizeof chip);
        again.h.now = now;
        if (!loaded || round(again) != next || round(again) != after)
            bad += "state ";
        rig.a.insert(image({t}), rig.h.now);
        rig.h.wait(4 * kTurn);
        rig.h.sense();
        if (round(rig) != rounds[0] || round(rig) != rounds[1])
            bad += "reinsert";
        if (count == 9)
            check("F7V-RUN-08", "nine sectors with copies read in turn: each gives both, from a saved "
                  "state the same, from a new disk again", bad.empty(), bad);
        else
            check("F7V-RUN-09", "sixteen sectors with copies read in turn: the same", bad.empty(), bad);
    }
    {
        // A one-sided disk ignores the head: both heads are one track, and one
        // run of copies.
        make_disk::Track t;
        t.sectors = {twice(1, 0x20, 0x21)};
        Rig rig;
        rig.start(image({t}));
        Bytes got;
        for (const std::uint8_t head : {0, 1, 0, 1}) {
            const host::Result r = rig.h.run(
                {0x46, static_cast<std::uint8_t>(head * 4), 0, 0, 1, 1, 1, 0x2A, 0xFF});
            got.push_back(r.data.empty() ? std::uint8_t{0} : r.data[0]);
        }
        check("F7V-RUN-10", "one-sided disk: heads 0 and 1 take the copies in turn together",
              got == Bytes{0x20, 0x21, 0x20, 0x21}, hex(got));
    }
    for (const bool offsets : {false, true}) {
        // A sector of 512 bytes with 2000 stored, then one more: formatted with
        // nine sectors, the first one with the same ID as before.
        make_disk::Track t;
        t.sectors = {plain(1, 2, Bytes(2000, 0x77)), plain(2, 2, Bytes(512, 0x22))};
        Bytes file = make_disk::edsk(1, 1, {t});
        if (offsets)
            file = make_disk::with_offsets(file, {{6250, 158, 2300}});
        upd765::ReadResult read = upd765::read_dsk(file.data(), file.size());
        const bool placed = read.disk && read.notes.empty();
        Rig rig;
        rig.start(read.disk ? std::move(*read.disk) : Disk(1, 1));
        Bytes ids;
        for (std::uint8_t r = 1; r <= 9; ++r)
            ids.insert(ids.end(), {0, 0, r, 2});
        rig.h.send({0x4D, 0, 2, 9, 0x52, 0xE5});
        const host::Result formatted = rig.h.finish(ids);
        const Bytes saved = upd765::write_dsk(*rig.a.disk(), upd765::Format::Edsk).bytes;
        upd765::ReadResult back = upd765::read_dsk(saved.data(), saved.size());
        const bool clean = back.disk && back.notes.empty();
        Rig again;
        again.start(back.disk ? std::move(*back.disk) : Disk(1, 1));
        std::string bad;
        for (std::uint8_t r = 1; r <= 9; ++r) {
            const host::Result res = one(again, r, 2);
            if (res.data != Bytes(512, 0xE5))
                bad += std::to_string(r) + " ";
        }
        // The new sector 1 is stored at its own size, without the old one's gap bytes.
        const bool own = saved.size() > 0x11F && saved[0x11E] == 0 && saved[0x11F] == 2;
        const std::string got = hex(formatted.result) + bad;
        if (!offsets)
            check("F7V-RUN-11", "FORMAT over a sector with stored gap bytes: saved and read back, all "
                  "nine sectors whole", placed && clean && own && bad.empty(), got);
        else
            check("F7V-RUN-12", "the same with Offset-Info: its positions are used again",
                  placed && clean && own && bad.empty(), got);
    }
}

}  // namespace

int main()
{
    mechanics_rows();
    run_rows();
    wiring_rows();
    state_row();
    timing_rows();
    limit_rows();
    session_row();
    protected_rows();
    written_rows();
    check("F7V-README-01", "the README's program reads back the sector it wrote", readme_main() == 0);
    return t765::summary();
}
