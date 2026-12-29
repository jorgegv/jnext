// SPDX-License-Identifier: GPL-3.0-or-later
// The controller alone, over the fake bus of fake_bus.h. Result bytes are
// written ST0 ST1 ST2 C H R N. Sources as short names, listed in the README.

#include <algorithm>
#include <cstring>
#include <memory>
#include <string>
#include <tuple>

#include "fake_bus.h"
#include "host.h"
#include "t765.h"
#include "upd765/controller.h"

using fake::Bus;
using fake::SectorSpec;
using fake::Track;
using host::Bytes;
using host::Host;
using host::Result;
using t765::check;
using t765::hex;
using upd765::Chip;
using upd765::Clock;
using upd765::Controller;
using upd765::kNever;
using Phase = Controller::View::Phase;

namespace {

constexpr Clock kTurn = fake::kTurn;

// A bus, a chip and a host that has sent SPECIFY for polled transfers.
struct Rig {
    Bus bus;
    Controller fdc{bus};
    Host host{fdc};
    Rig(bool specified = true)
    {
        if (specified)
            host.specify();
    }
    // Sectors R = 1.. count, N = 2, sector r filled with 0x10 + r.
    Track& nine(int count = 9, int unit = 0, int cylinder = 0, int head = 0)
    {
        std::vector<SectorSpec> s;
        for (int r = 1; r <= count; ++r) {
            SectorSpec spec;
            spec.c = static_cast<std::uint8_t>(cylinder);
            spec.h = static_cast<std::uint8_t>(head);
            spec.r = static_cast<std::uint8_t>(r);
            spec.fill = static_cast<std::uint8_t>(0x10 + r);
            s.push_back(spec);
        }
        return bus.track(unit, cylinder, head) = Track::of(s);
    }
};

SectorSpec sector(int r, std::uint8_t fill = 0x5A, int n = 2)
{
    SectorSpec s;
    s.r = static_cast<std::uint8_t>(r);
    s.n = static_cast<std::uint8_t>(n);
    s.fill = fill;
    return s;
}

Bytes read_cmd(int r, int eot, int code = 0x46, int c = 0, int h = 0, int n = 2, int unit = 0,
               int dtl = 0xFF)
{
    return {static_cast<std::uint8_t>(code), static_cast<std::uint8_t>(unit),
            static_cast<std::uint8_t>(c),    static_cast<std::uint8_t>(h),
            static_cast<std::uint8_t>(r),    static_cast<std::uint8_t>(n),
            static_cast<std::uint8_t>(eot),  0x2A,
            static_cast<std::uint8_t>(dtl)};
}

bool is(const Result& r, const Bytes& expected) { return !r.hung && r.result == expected; }
std::string show(const Result& r)
{
    return "result " + hex(r.result) + "data " + std::to_string(r.data.size()) +
           (r.hung ? " (hung)" : "");
}

// Serve `moves` transfers of the execution phase and stop there.
Result partial(Host& h, std::size_t moves, const Bytes& feed = {})
{
    Result r;
    std::size_t moved = 0, fed = 0;
    while (moved < moves && h.fdc->view().phase == Phase::Execution) {
        const std::uint8_t s = h.status();
        if ((s & 0xA0) == 0xA0) {
            ++moved;
            if (s & 0x40)
                r.data.push_back(h.fdc->read_data(h.now));
            else
                h.fdc->write_data(feed.empty() ? 0 : feed[fed < feed.size() ? fed++ : feed.size() - 1],
                                  h.now);
        }
        h.idle();
    }
    return r;
}

Result tc_after(Host& h, const Bytes& command, std::size_t moves, const Bytes& feed = {})
{
    h.send(command);
    Result head = partial(h, moves, feed);
    h.fdc->terminal_count(h.now);
    Result tail = h.finish(feed);
    tail.data.insert(tail.data.begin(), head.data.begin(), head.data.end());
    return tail;
}

// Bytes of value v in data[from, from + count)?
bool all(const Bytes& data, std::size_t from, std::size_t count, std::uint8_t v)
{
    if (data.size() < from + count)
        return false;
    for (std::size_t i = from; i < from + count; ++i)
        if (data[i] != v)
            return false;
    return true;
}

// The data field of the sector with ID r on a fake track: its mark, data and
// whether its CRC is right.
struct Field {
    std::size_t id_end = 0, sync = 0;
    std::uint8_t mark = 0;
    Bytes data;
    bool crc_ok = false;
};
Field field_of(const Track& t, int r, int n = 2)
{
    Field f;
    const std::size_t size = t.bytes.size();
    const auto at = [&](std::size_t i) { return t.bytes[i % size]; };
    const auto a1 = [&](std::size_t i) { return at(i).mark && at(i).value == 0xA1; };
    for (std::size_t i = 0; i < size; ++i) {
        if (!(a1(i) && a1(i + 1) && a1(i + 2) && at(i + 3).value == 0xFE && at(i + 6).value == r))
            continue;
        f.id_end = i + 10;
        for (std::size_t j = f.id_end; j < f.id_end + 60; ++j) {
            if (!(a1(j) && a1(j + 1) && a1(j + 2)))
                continue;
            f.sync = j;
            f.mark = at(j + 3).value;
            std::vector<std::uint8_t> covered{0xA1, 0xA1, 0xA1, f.mark};
            for (std::size_t k = 0; k < (128u << n) + 2; ++k) {
                covered.push_back(at(j + 4 + k).value);
                if (k < (128u << n))
                    f.data.push_back(at(j + 4 + k).value);
            }
            f.crc_ok = fake::crc(covered) == 0;
            return f;
        }
    }
    return f;
}

// --- RESET ----------------------------------------------------------------

// Clocks from the last byte of a SEEK to its interrupt.
Clock seek_time(Host& h, int ncn, int unit = 0)
{
    h.send({0x0F, static_cast<std::uint8_t>(unit), static_cast<std::uint8_t>(ncn)});
    const Clock start = h.now;
    for (int i = 0; i < 100 && !h.fdc->interrupt(); ++i) {
        const Clock next = h.fdc->next_event();
        h.now = next == kNever ? h.now + 1000 : next;
        h.fdc->run_until(h.now);
    }
    return h.now - start;
}

void reset_rows()
{
    {
        Rig rig;
        rig.host.send({0x46, 0});
        rig.fdc.reset(rig.host.now);
        const std::uint8_t msr = rig.fdc.read_status(rig.host.now);
        check("F7C-RST-01", "after RESET: MSR 80, INT and DRQ low (NEC83 p.461)",
              msr == 0x80 && !rig.fdc.interrupt() && !rig.fdc.dma_request());
    }
    {
        Rig rig;
        rig.host.send({0x03, 0xA0, 0x03});  // SRT A: 6 x 8192
        rig.fdc.reset(rig.host.now);
        const Clock t = seek_time(rig.host, 1);
        check("F7C-RST-02", "RESET keeps the SPECIFY step time (NEC83 p.461)", t == 49152 + 6000,
              std::to_string(t));
    }
    {
        Rig rig;  // unit 0 is ready: seen and served before the RESET
        rig.host.wait(8192);
        const Bytes before = rig.host.sense();
        const Clock at = rig.host.now + 100;
        rig.fdc.reset(at);
        rig.host.now = at + 8192;
        rig.fdc.run_until(rig.host.now);
        const bool irq = rig.fdc.interrupt();
        const Bytes r = rig.host.sense();
        check("F7C-RST-03", "a ready drive interrupts again after RESET; SIS gives C0 00 (NEC83)",
              before == Bytes{0xC0, 0x00} && irq && r == Bytes{0xC0, 0x00}, hex(before) + hex(r));
    }
    {
        Rig rig;
        rig.bus.units[0].ready = false;
        rig.fdc.reset(rig.host.now);
        rig.host.wait(3 * 8192);
        Bytes got;
        bool irq = rig.fdc.interrupt();
        for (int i = 0; i < 4; ++i) {
            const Bytes r = rig.host.sense();
            got.insert(got.end(), r.begin(), r.end());
        }
        check("F7C-RST-04", "nothing ready: SIS gives 80 four times (KT poweron)",
              !irq && got == Bytes{0x80, 0x80, 0x80, 0x80}, hex(got));
    }
    {
        Rig rig;
        rig.nine();
        rig.host.send(read_cmd(1, 9));
        partial(rig.host, 100);
        rig.fdc.reset(rig.host.now);
        const std::uint8_t msr = rig.fdc.read_status(rig.host.now);
        check("F7C-RST-05", "RESET mid-read: MSR 80 and no result (NEC83 p.461)",
              msr == 0x80 && rig.fdc.view().phase == Phase::Idle);
    }
    {
        Rig rig;
        rig.bus.units[0].ready = rig.bus.units[2].ready = false;
        rig.host.wait(20000);
        rig.bus.units[0].ready = rig.bus.units[2].ready = true;
        rig.host.wait(20000);
        rig.bus.units[0].ready = rig.bus.units[2].ready = false;
        rig.host.wait(20000);
        Bytes got;
        for (int i = 0; i < 4; ++i) {
            const Bytes r = rig.host.sense();
            got.insert(got.end(), r.begin(), r.end());
        }
        check("F7C-RST-06", "one cause per unit, its latest state: C8 00 CA 00 80 80 (KT poweron)",
              got == Bytes{0xC8, 0x00, 0xCA, 0x00, 0x80, 0x80}, hex(got));
    }
    {
        Rig rig(false);
        const std::uint8_t msr = rig.fdc.read_status(0);
        const std::uint8_t data = rig.fdc.read_data(0);
        rig.bus.units[0].cylinder = 0;
        rig.host.send({0x0F, 0, 20});
        rig.host.wait(21 * 131072 + 10000);
        bool spacing = rig.bus.steps.size() == 20;
        for (std::size_t i = 1; spacing && i < rig.bus.steps.size(); ++i)
            spacing = rig.bus.steps[i].first - rig.bus.steps[i - 1].first == 131072;
        check("F7C-RST-07", "new chip: MSR 80, data 00, step time 16 x 8192 (KT poweron)",
              msr == 0x80 && data == 0x00 && spacing, hex(&msr, 1) + hex(&data, 1));
    }
    {
        Rig rig(false);
        rig.host.send({0x4D, 0, 2, 1, 0x52, 0xE5});
        int polled = 0;
        while (rig.fdc.view().phase == Phase::Execution && ++polled < 1'000'000) {
            const std::uint8_t s = rig.fdc.read_status(rig.host.now);
            if ((s & 0xE0) == 0xA0)
                rig.fdc.write_data(0, rig.host.now);
            rig.host.idle();
        }
        const Result r = rig.host.finish();
        check("F7C-RST-08", "new chip is in DMA mode: polled FORMAT overruns, 40 10 00 (KT)",
              r.result.size() == 7 && r.result[0] == 0x40 && r.result[1] == 0x10 &&
                  r.result[2] == 0,
              show(r));
    }
}

// --- Command decode and data register -------------------------------------

// Bytes written until the chip leaves the command phase.
int command_bytes(int code)
{
    Rig rig;
    rig.bus.units[0].ready = false;  // data commands then stop in the result phase
    for (int n = 1; n <= 12; ++n) {
        rig.host.put(n == 1 ? static_cast<std::uint8_t>(code) : 0);
        if (rig.fdc.view().phase != Phase::Command)
            return n;
    }
    return -1;
}

Bytes invalid_answer(int code, Chip chip = Chip::UPD765A)
{
    Bus bus;
    Controller fdc(bus, chip);
    Host h(fdc);
    h.put(static_cast<std::uint8_t>(code));
    Bytes r;
    while (h.wait_rqm() && fdc.view().phase == Phase::Result)
        r.push_back(fdc.read_data(h.now));
    if (fdc.interrupt() || fdc.view().phase != Phase::Idle)
        r.push_back(0xEE);
    return r;
}

void decode_rows()
{
    {
        const int codes[] = {0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09,
                             0x0A, 0x0C, 0x0D, 0x0F, 0x10, 0x11, 0x19, 0x1D};
        const int want[] = {9, 3, 2, 9, 9, 2, 1, 9, 2, 9, 6, 3, 1, 9, 9, 9};
        std::string got;
        bool ok = true;
        for (int i = 0; i < 16; ++i) {
            const int n = command_bytes(codes[i]);
            got += std::to_string(n) + " ";
            ok = ok && n == want[i];
        }
        check("F7C-DEC-01", "bytes each command takes (NEC83 p.466-467)", ok, got);
    }
    {
        const int valid[] = {0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09,
                             0x0A, 0x0C, 0x0D, 0x0F, 0x10, 0x11, 0x19, 0x1D};
        std::string bad;
        for (int code = 0; code < 32; ++code) {
            bool is_valid = false;
            for (const int v : valid)
                is_valid = is_valid || v == code;
            if (!is_valid && invalid_answer(code) != Bytes{0x80})
                bad += std::to_string(code) + " ";
        }
        check("F7C-DEC-02", "every other code answers one byte 80, no INT (NEC83 p.474)",
              bad.empty(), bad);
    }
    {
        std::string bad;
        for (const int code : {0x03, 0x04, 0x07, 0x08, 0x0F})
            for (const int bit : {0x80, 0x40, 0x20})
                if (invalid_answer(code | bit) != Bytes{0x80})
                    bad += std::to_string(code | bit) + " ";
        check("F7C-DEC-03", "03 04 07 08 0F with an upper bit are invalid (KT gen)", bad.empty(),
              bad);
    }
    {
        const Bytes a = invalid_answer(0x10), a2 = invalid_answer(0xF0),
                    b = invalid_answer(0x10, Chip::UPD765B), b2 = invalid_answer(0x50, Chip::UPD765B);
        check("F7C-DEC-04", "VERSION: 80 on a 765A, 90 on a 765B, upper bits free (NEC87 5-9)",
              a == Bytes{0x80} && a2 == Bytes{0x80} && b == Bytes{0x90} && b2 == Bytes{0x90},
              hex(a) + hex(b));
    }
    {
        Rig rig;
        rig.host.wait(100);
        rig.host.put(0x42);
        const std::uint8_t d = rig.fdc.read_data(rig.host.now);
        check("F7C-REG-02", "data register after 42h reads 02h (6128 P51)",
              d == 0x02 && rig.fdc.view().phase == Phase::Command, hex(&d, 1));
    }
    {
        Rig rig;
        rig.host.send({0x04, 0x00});
        rig.host.wait_rqm();
        rig.fdc.write_data(0x08, rig.host.now);
        const std::uint8_t v = rig.host.get();
        check("F7C-REG-03", "a write while a result byte waits is lost (HC)",
              v == 0x30 && rig.fdc.view().phase == Phase::Idle, hex(&v, 1));
    }
}

// --- Interrupt, drive polling ---------------------------------------------

void interrupt_rows()
{
    {
        Rig rig;
        rig.bus.units[0].ready = false;
        const Bytes r = rig.host.sense();
        check("F7C-SIS-01", "SIS with nothing pending: 80 alone, no INT (NEC83 p.474)",
              r == Bytes{0x80} && !rig.fdc.interrupt(), hex(r));
    }
    {
        Rig rig;
        rig.bus.units[1].ready = rig.bus.units[2].ready = true;
        rig.host.wait(10000);
        for (int i = 0; i < 3; ++i)
            rig.host.sense();
        rig.host.send({0x0F, 2, 3});
        rig.host.send({0x0F, 1, 2});
        rig.host.send({0x0F, 0, 1});
        rig.host.wait(1'000'000);
        Bytes got;
        for (int i = 0; i < 3; ++i) {
            const Bytes r = rig.host.sense();
            got.insert(got.end(), r.begin(), r.end());
        }
        check("F7C-SIS-02", "seek ends by unit: 20 01, 21 02, 22 03 (KT seek)",
              got == Bytes{0x20, 1, 0x21, 2, 0x22, 3}, hex(got));
    }
    {
        Rig rig;
        rig.host.wait(10000);
        rig.host.sense();
        rig.host.send({0x0F, 0, 1});
        rig.host.wait(200000);
        const std::uint8_t before = rig.fdc.read_status(rig.host.now);
        rig.host.send({0x08});
        rig.host.wait_rqm();
        const std::uint8_t waiting = rig.fdc.read_status(rig.host.now);
        rig.fdc.read_data(rig.host.now);
        const std::uint8_t after = rig.fdc.read_status(rig.host.now);
        check("F7C-SIS-03", "D0B stays until the ST0 byte is read (NEC83 p.473)",
              (before & 1) && (waiting & 1) && !(after & 1),
              hex(&before, 1) + hex(&waiting, 1) + hex(&after, 1));
    }
    {
        Rig rig;
        rig.bus.units[0].ready = false;
        rig.host.wait(20000);
        rig.bus.units[0].ready = true;
        rig.host.wait(20000);  // a ready change waits
        rig.host.send({0x0F, 0, 1});
        rig.host.wait(1'000'000);
        const Bytes first = rig.host.sense(), second = rig.host.sense();
        check("F7C-SIS-04", "a seek replaces the pending ready change (KT gen)",
              first == Bytes{0x20, 0x01} && second == Bytes{0x80}, hex(first) + hex(second));
    }
    {
        Rig rig;
        rig.bus.units[0].ready = false;
        rig.host.wait(20000);
        rig.bus.units[0].ready = true;
        rig.host.wait(8192);
        const bool up_irq = rig.fdc.interrupt();
        const Bytes up = rig.host.sense();
        rig.bus.units[0].ready = false;
        rig.host.wait(8192);
        const Bytes down = rig.host.sense();
        check("F7C-POL-01", "READY rising and falling: C0, then C8 (NEC83 p.474 table 5)",
              up_irq && up == Bytes{0xC0, 0} && down == Bytes{0xC8, 0}, hex(up) + hex(down));
    }
    {
        Rig rig;
        rig.host.wait(20000);
        rig.host.sense();
        rig.fdc.run_until(32 * 8192 + 100);
        rig.host.now = 32 * 8192 + 100;
        rig.bus.units[0].ready = false;
        rig.bus.units[0].ready = true;  // back before the next poll
        rig.host.wait(3 * 8192);
        const bool quiet = !rig.fdc.interrupt();
        // Unit 1 goes up and down again while a read runs: no poll then.
        rig.nine();
        rig.host.send(read_cmd(1, 1));
        rig.bus.units[1].ready = true;
        rig.fdc.run_until(rig.host.now + 3 * 8192);
        rig.host.now += 3 * 8192;
        rig.bus.units[1].ready = false;
        rig.host.finish();
        rig.host.wait(3'000'000);
        const Bytes r = rig.host.sense();
        check("F7C-POL-02", "no interrupt for a change between polls or during a command (NEC83)",
              quiet && r == Bytes{0x80}, hex(r));
    }
}

// --- Seek and recalibrate -------------------------------------------------

Bytes seek_result(Rig& rig, const Bytes& command, Clock wait = 20'000'000)
{
    rig.host.wait(10000);
    rig.host.sense();
    rig.host.send(command);
    rig.host.wait(wait);
    return rig.host.sense();
}

void seek_rows()
{
    {
        Rig rig;
        rig.host.send({0x03, 0xF1, 0x03});
        const Clock t1 = seek_time(rig.host, 1);
        const Bytes r = rig.host.sense();
        rig.host.send({0x03, 0x01, 0x03});
        const Clock t2 = seek_time(rig.host, 0);
        check("F7C-SEK-03", "step time SRT F: 8192, SRT 0: 131072 (NEC83 p.474)",
              t1 == 8192 + 6000 && t2 == 131072 + 6000 && r == Bytes{0x20, 1},
              std::to_string(t1) + " " + std::to_string(t2));
    }
    {
        Rig rig;
        const Bytes r = seek_result(rig, {0x0F, 0, 0});
        check("F7C-SEK-04", "seek to the same cylinder: 20, no pulse (KT seek)",
              r == Bytes{0x20, 0} && rig.bus.steps.empty(), hex(r));
    }
    {
        Rig rig;
        rig.bus.units[0].ready = false;
        const Bytes r = seek_result(rig, {0x0F, 0, 5});
        check("F7C-SEK-05", "seek on a drive not ready: 68 (KT seek)",
              r == Bytes{0x68, 0} && rig.bus.steps.empty(), hex(r));
    }
    {
        Rig rig;
        const Bytes r = seek_result(rig, {0x0F, 0, 80});
        bool inward = rig.bus.steps.size() == 80;
        for (const auto& s : rig.bus.steps)
            inward = inward && s.second;
        check("F7C-SEK-06", "seek to 80: 20 50 after 80 pulses inward (KT seek)",
              r == Bytes{0x20, 80} && inward, hex(r) + std::to_string(rig.bus.steps.size()));
    }
    {
        Rig rig;
        rig.bus.units[1].ready = true;
        rig.host.wait(10000);
        rig.host.sense();
        rig.host.sense();
        rig.host.send({0x0F, 0, 30});
        rig.host.wait(176);  // CB has fallen (F7C-SEK-10)
        const std::uint8_t one = rig.fdc.read_status(rig.host.now);
        rig.host.send({0x0F, 1, 30});
        rig.host.wait(176);
        const std::uint8_t two = rig.fdc.read_status(rig.host.now);
        check("F7C-SEK-07", "MSR during seeks: DnB only, 81 then 83 (NEC83 p.473)",
              one == 0x81 && two == 0x83, hex(&one, 1) + hex(&two, 1));
    }
    {
        Rig rig;
        rig.bus.units[0].cylinder = 5;
        const Bytes r = seek_result(rig, {0x07, 0});
        bool out = rig.bus.steps.size() == 5;
        for (const auto& s : rig.bus.steps)
            out = out && !s.second;
        check("F7C-REC-01", "recalibrate from 5: 5 pulses outward, 20 00 (NEC83 p.474)",
              r == Bytes{0x20, 0} && out, hex(r) + std::to_string(rig.bus.steps.size()));
    }
    {
        Rig rig;
        rig.bus.units[0].track0_stuck_off = true;
        const Bytes r = seek_result(rig, {0x07, 0});
        check("F7C-REC-02", "TRACK0 never: 77 pulses, 70 00 (NEC83 p.474, KT)",
              r == Bytes{0x70, 0} && rig.bus.steps.size() == 77,
              hex(r) + std::to_string(rig.bus.steps.size()));
    }
    {
        Rig rig;
        rig.bus.units[0].cylinder = 30;
        rig.host.wait(10000);
        rig.host.sense();
        rig.host.send({0x07, 0});
        rig.host.wait(5 * 131072);
        rig.bus.units[0].ready = false;
        rig.host.wait(2 * 131072);
        const Bytes r = rig.host.sense();
        check("F7C-REC-03", "READY lost during a recalibrate: 78 (KT seek)",
              r.size() == 2 && r[0] == 0x78, hex(r));
    }
}

// --- SENSE DRIVE ----------------------------------------------------------

std::uint8_t drive_status(Rig& rig, int code = 0)
{
    rig.host.send({0x04, static_cast<std::uint8_t>(code)});
    return rig.host.get();
}

void drive_status_rows()
{
    {
        Rig rig;
        auto& u = rig.bus.units[0];
        Bytes got;
        got.push_back(drive_status(rig));
        u.cylinder = 1;
        got.push_back(drive_status(rig));
        u.cylinder = 0;
        u.ready = false;
        got.push_back(drive_status(rig));
        u.ready = true;
        u.cylinder = 1;
        u.protect = true;
        got.push_back(drive_status(rig));
        u.protect = false;
        u.two_side = true;
        got.push_back(drive_status(rig));
        u.two_side = false;
        u.fault = true;
        got.push_back(drive_status(rig));
        check("F7C-SDS-01", "ST3 from the lines: 30 20 10 60 28 A0 (NEC83 p.476, KT)",
              got == Bytes{0x30, 0x20, 0x10, 0x60, 0x28, 0xA0}, hex(got));
    }
    {
        Rig rig;
        Bytes got;
        for (int code = 1; code < 8; ++code) {
            rig.bus.units[code & 3].cylinder = 1;
            rig.bus.units[code & 3].ready = false;
            got.push_back(drive_status(rig, code));
        }
        check("F7C-SDS-02", "ST3 echoes HD, US1, US0 (NEC83 p.476)",
              got == Bytes{1, 2, 3, 4, 5, 6, 7}, hex(got));
    }
}

// --- READ DATA, READ DELETED DATA -----------------------------------------

void read_rows()
{
    {
        Rig rig;
        rig.nine();
        const Result r = rig.host.run(read_cmd(2, 2));
        check("F7C-RD-01", "one sector, no TC, EOT = R: 512 bytes, 40 80 00, R stays (KT read)",
              is(r, {0x40, 0x80, 0, 0, 0, 2, 2}) && r.data.size() == 512 && all(r.data, 0, 512, 0x12),
              show(r));
    }
    {
        Rig rig;
        rig.nine();
        const Result r = rig.host.run(read_cmd(1, 3));
        check("F7C-RD-02", "three sectors to EOT: 1, 2, 3; R = 3 (KT read)",
              is(r, {0x40, 0x80, 0, 0, 0, 3, 2}) && r.data.size() == 1536 &&
                  all(r.data, 0, 512, 0x11) && all(r.data, 512, 512, 0x12) &&
                  all(r.data, 1024, 512, 0x13),
              show(r));
    }
    {
        Rig rig;
        rig.nine();
        const Result r = tc_after(rig.host, read_cmd(1, 9), 512 + 200);
        Rig bad;
        bad.bus.track(0, 0) = Track::of({sector(1), [] {
                                             SectorSpec s = sector(2);
                                             s.bad_data = true;
                                             return s;
                                         }()});
        const Result b = tc_after(bad.host, read_cmd(1, 9), 512 + 200);
        check("F7C-RD-03", "TC in sector 2: 00 00 00 R = 3; its CRC is still checked (NEC83 p.471)",
              is(r, {0, 0, 0, 0, 0, 3, 2}) && r.data.size() == 712 &&
                  is(b, {0x40, 0x20, 0x20, 0, 0, 2, 2}),
              show(r) + " / " + show(b));
    }
    {
        Rig rig;
        rig.nine();
        const Result r = tc_after(rig.host, read_cmd(1, 2), 600);
        check("F7C-RD-04", "TC at EOT without MT: C+1, R = 1 (NEC83 p.471)",
              is(r, {0, 0, 0, 1, 0, 1, 2}), show(r));
    }
    {
        Rig rig;
        rig.nine();
        const Result r = tc_after(rig.host, read_cmd(1, 2, 0xC6), 600);
        check("F7C-RD-05", "MT, TC at EOT on head 0: H flipped, R = 1 (NEC83 p.471)",
              is(r, {0, 0, 0, 0, 1, 1, 2}), show(r));
    }
    {
        Rig rig;
        rig.nine(9, 0, 0, 1);
        Bytes c = read_cmd(1, 2, 0xC6, 0, 1);
        c[1] = 4;
        const Result r = tc_after(rig.host, c, 600);
        check("F7C-RD-06", "MT, TC at EOT on head 1: C+1, H flipped, R = 1 (NEC83 p.471)",
              is(r, {4, 0, 0, 1, 0, 1, 2}), show(r));
    }
    {
        Rig rig;
        rig.nine(2);
        rig.nine(2, 0, 0, 1);
        const Result r = rig.host.run(read_cmd(1, 2, 0xC6));
        check("F7C-RD-07", "MT over both heads without TC: 44 80 00, H = 1, R = EOT (KT read)",
              is(r, {0x44, 0x80, 0, 0, 1, 2, 2}) && r.data.size() == 2048, show(r));
    }
    const auto deleted = [](int r, std::uint8_t fill) {
        SectorSpec s = sector(r, fill);
        s.deleted = true;
        return s;
    };
    {
        Rig rig;
        rig.bus.track(0, 0) = Track::of({deleted(1, 0xD1), sector(2)});
        const Result a = rig.host.run(read_cmd(1, 2));
        const Result b = rig.host.run(read_cmd(1, 1));
        check("F7C-RD-08", "F8 mark without SK: transferred, then ends; 00 00 40 / 40 80 40 (NEC83)",
              is(a, {0, 0, 0x40, 0, 0, 1, 2}) && a.data.size() == 512 && all(a.data, 0, 512, 0xD1) &&
                  is(b, {0x40, 0x80, 0x40, 0, 0, 1, 2}) && b.data.size() == 512,
              show(a) + " / " + show(b));
    }
    {
        Rig rig;
        rig.bus.track(0, 0) = Track::of({deleted(1, 0xD1), sector(2, 0x22)});
        const Result r = rig.host.run(read_cmd(1, 2, 0x66));
        check("F7C-RD-09", "SK: the F8 sector is passed over, CM stays set (NEC83 p.470)",
              is(r, {0x40, 0x80, 0x40, 0, 0, 2, 2}) && r.data.size() == 512 &&
                  all(r.data, 0, 512, 0x22),
              show(r));
    }
    {
        Rig rig;
        rig.bus.track(0, 0) = Track::of({sector(1, 0x11), deleted(2, 0xD2)});
        const Result a = rig.host.run(read_cmd(1, 2, 0x4C));
        const Result b = rig.host.run(read_cmd(1, 2, 0x6C));
        check("F7C-RD-10", "READ DELETED: FB is the other mark, with and without SK (NEC83 p.471)",
              is(a, {0, 0, 0x40, 0, 0, 1, 2}) && all(a.data, 0, 512, 0x11) && a.data.size() == 512 &&
                  is(b, {0x40, 0x80, 0x40, 0, 0, 2, 2}) && b.data.size() == 512 &&
                  all(b.data, 0, 512, 0xD2),
              show(a) + " / " + show(b));
    }
    {
        Rig rig;
        SectorSpec s = sector(1);
        s.bad_data = true;
        rig.bus.track(0, 0) = Track::of({s, sector(2)});
        const Result r = rig.host.run(read_cmd(1, 2));
        check("F7C-RD-11", "data CRC error: all the bytes, 40 20 20, no next sector (KT read)",
              is(r, {0x40, 0x20, 0x20, 0, 0, 1, 2}) && r.data.size() == 512, show(r));
    }
    {
        Rig rig;
        SectorSpec s = sector(1);
        s.bad_id = true;
        rig.bus.track(0, 0) = Track::of({s, sector(2)});
        const Result r = rig.host.run(read_cmd(1, 1));
        check("F7C-RD-12", "ID CRC error on the sector asked: no bytes, 40 20 00 (6128)",
              is(r, {0x40, 0x20, 0, 0, 0, 1, 2}) && r.data.empty(), show(r));
    }
    {
        Rig rig;
        rig.nine();
        rig.host.wait(1000);
        const Clock start = rig.host.now;
        const Result r = rig.host.run(read_cmd(20, 20));
        check("F7C-RD-13", "sector not there: 40 04 00 at the second index hole (6128 P45)",
              is(r, {0x40, 0x04, 0, 0, 0, 20, 2}) && r.end > kTurn && r.end < 2 * kTurn + 1000 &&
                  r.end >= 2 * kTurn && start < kTurn,
              show(r) + " at " + std::to_string(r.end));
    }
    {
        Rig rig;
        rig.bus.track(0, 0) = Track::of({});
        const Result r = rig.host.run(read_cmd(1, 1));
        check("F7C-RD-14", "no address mark: 40 01 00 at the second index hole (KT write)",
              is(r, {0x40, 0x01, 0, 0, 0, 1, 2}) && r.end >= 2 * kTurn, show(r));
    }
    {
        Rig rig;
        rig.nine();
        const Result a = rig.host.run(read_cmd(1, 1, 0x46, 5));
        SectorSpec s = sector(1);
        s.c = 0xFF;
        rig.bus.track(0, 0) = Track::of({s});
        const Result b = rig.host.run(read_cmd(1, 1, 0x46, 5));
        check("F7C-RD-15", "another C: 40 04 10; C = FF on the disk: 40 04 02 (NEC83 p.476)",
              is(a, {0x40, 0x04, 0x10, 5, 0, 1, 2}) && is(b, {0x40, 0x04, 0x02, 5, 0, 1, 2}),
              show(a) + " / " + show(b));
    }
    {
        Rig rig;
        rig.nine();
        rig.bus.units[0].ready = false;
        const Result r = rig.host.run(read_cmd(3, 9, 0x46, 7, 1));
        check("F7C-RD-18", "not ready at the start: 48 00 00 and the command's ID (KT read)",
              is(r, {0x48, 0, 0, 7, 1, 3, 2}) && r.data.empty(), show(r));
    }
    {
        Rig rig;
        rig.nine();
        rig.host.send(read_cmd(1, 9));
        const Result head = partial(rig.host, 512);
        rig.bus.units[0].ready = false;
        const Result r = rig.host.finish();
        check("F7C-RD-19", "READY lost between sectors: 48 00 00 with the next R (KT read)",
              is(r, {0x48, 0, 0, 0, 0, 2, 2}) && head.data.size() == 512 && r.data.empty(),
              show(r));
    }
    {
        Rig rig;
        rig.nine();
        const Result r = rig.host.run(read_cmd(1, 1, 0x06));
        check("F7C-RD-21", "FM read of an MFM track: 40 01 00 (KT write)",
              is(r, {0x40, 0x01, 0, 0, 0, 1, 2}), show(r));
    }
    {
        std::string got;
        bool ok = true;
        for (const int start : {24, 28, 30, 41, 43}) {  // bytes after the ID's CRC
            Rig rig;
            SectorSpec spec = sector(1);
            spec.gap2 = start - 12;  // the run of A1 follows 12 x 00
            // Another ID follows, as on FDCTOUT's track 27 before its last
            // sector: that is the mark a missed one gives way to (6128 P45).
            rig.bus.track(0, 0) = Track::of({spec, sector(2)});
            const Result r = rig.host.run(read_cmd(1, 1));
            const bool read = start >= 29 && start <= 41;
            ok = ok && (read ? is(r, {0x40, 0x80, 0, 0, 0, 1, 2}) && r.data.size() == 512
                             : is(r, {0x40, 0x01, 0x01, 0, 0, 1, 2}) && r.data.empty());
            got += std::to_string(start) + ": " + show(r) + " / ";
        }
        check("F7C-RD-16", "data mark at 24, 28, 30, 41, 43: missed, missed, read, read, missed "
              "(6128 P44)", ok, got);
    }
    {
        // Once the window is closed the first of the next mark and the index
        // hole ends the command: FDCTOUT's track 30 (an ID with no data field)
        // and sector C9 of track 27 (the last one, its mark missed) give ND.
        std::string got;
        bool ok = true;
        const auto run = [&got](const std::vector<SectorSpec>& sectors, Clock* end) {
            Rig rig;
            rig.bus.track(0, 0) = Track::of(sectors);
            const Result r = rig.host.run(read_cmd(1, 1));
            if (end)
                *end = r.end;
            got += show(r) + " at " + std::to_string(r.end) + " / ";
            return r;
        };
        SectorSpec bare = sector(1);
        bare.no_data = true;
        Clock at_hole = 0;
        ok = ok && is(run({bare}, &at_hole), {0x40, 0x04, 0, 0, 0, 1, 2});
        ok = ok && is(run({bare, sector(2)}, nullptr), {0x40, 0x01, 0x01, 0, 0, 1, 2});
        SectorSpec missed = sector(1);
        missed.gap2 = 24 - 12;
        ok = ok && is(run({missed}, nullptr), {0x40, 0x04, 0, 0, 0, 1, 2});
        // The hole ends it: the result 360 clocks after the hole.
        ok = ok && at_hole % kTurn >= 360 && at_hole % kTurn < 370;
        check("F7C-RD-24", "no data mark after the window: the index hole gives ND, another ID MA "
              "and MD (6128 P45)", ok, got);
    }
    {
        // The hole 36 bytes after the ID's CRC, inside the window, and another
        // ID 100 bytes after it.
        SectorSpec bare = sector(1), other = sector(2);
        bare.no_data = other.no_data = true;
        Track t = Track::of({bare});
        std::rotate(t.bytes.begin(), t.bytes.begin() + (168 + 36), t.bytes.end());
        const Track from = Track::of({other});
        std::copy(from.bytes.begin() + 146, from.bytes.begin() + 168, t.bytes.begin() + 100);
        Rig rig;
        rig.bus.track(0, 0) = t;
        const Result r = rig.host.run(read_cmd(1, 1));
        check("F7C-RD-25", "the hole inside the window changes nothing: the next ID gives MA and MD "
              "(6128 P45)", is(r, {0x40, 0x01, 0x01, 0, 0, 1, 2}), show(r));
    }
    {
        // The index hole 20, 30, 36 and 40 bytes after the ID's CRC: before, at
        // and after the data mark.
        std::string got;
        bool ok = true;
        for (const int k : {20, 30, 36, 40}) {
            Rig rig;
            Track t = Track::of({sector(1, 0x6B)});
            // Gap 146, sync 12, three A1, FE, C H R N and CRC: 168 bytes.
            std::rotate(t.bytes.begin(), t.bytes.begin() + (168 + k), t.bytes.end());
            rig.bus.track(0, 0) = t;
            const Result r = rig.host.run(read_cmd(1, 1));
            ok = ok && is(r, {0x40, 0x80, 0, 0, 0, 1, 2}) && r.data == Bytes(512, 0x6B);
            got += std::to_string(k) + ": " + show(r) + " / ";
        }
        check("F7C-RD-17", "the index hole between an ID and its data mark changes nothing "
              "(6128 P45)", ok, got);
    }
    {
        Bytes field(128);
        for (std::size_t i = 0; i < field.size(); ++i)
            field[i] = static_cast<std::uint8_t>(i + 1);
        std::string got;
        bool ok = true;
        for (const int dtl : {0x30, 0x40, 0x80, 0xFF}) {
            Rig rig;
            SectorSpec s = sector(1, 0, 0);
            s.data = field;
            rig.bus.track(0, 0) = Track::of({s});
            const Result r = rig.host.run(read_cmd(1, 1, 0x46, 0, 0, 0, 0, dtl));
            ok = ok && is(r, {0x40, 0x80, 0, 0, 0, 1, 0}) &&
                 r.data == Bytes(field.begin(), field.begin() + 80);
            got += std::to_string(r.data.size()) + " " + show(r) + " / ";
        }
        check("F7C-RD-20", "MFM, N = 0: 80 bytes whatever DTL, the CRC good over 128 (6128 P46)", ok,
              got);
    }
    {
        Rig rig;
        rig.host.send({0x03, 0x1F, 0x03});  // HLT 1
        rig.nine();
        rig.host.send({0x4A, 0});
        const Clock first = rig.host.now;
        rig.host.finish();
        const Clock a = rig.bus.searches.empty() ? 0 : rig.bus.searches.front() - first;
        rig.bus.searches.clear();
        rig.host.send({0x4A, 0});
        const Clock second = rig.host.now;
        rig.host.finish();
        const Clock b = rig.bus.searches.empty() ? 0 : rig.bus.searches.front() - second;
        check("F7C-RD-22", "head load, HLT 1: the search starts after 16384 clocks, with the head "
              "still down after 270 (NEC83 p.474, HC)", a == 16384 && b == 270,
              std::to_string(a) + " " + std::to_string(b));
    }
    {
        Rig rig;
        rig.bus.track(0, 0) = Track::of({sector(1, 0x5A, 0)}, true);
        const Result r = rig.host.run(read_cmd(1, 1, 0x06, 0, 0, 0, 0, 0x30));
        check("F7C-RD-23", "FM, N = 0, DTL 30h: 48 bytes, the CRC good over 128 (NEC83 p.470)",
              is(r, {0x40, 0x80, 0, 0, 0, 1, 0}) && r.data == Bytes(48, 0x5A),
              std::to_string(r.data.size()) + " " + show(r));
    }
}

// --- Overrun --------------------------------------------------------------

void overrun_rows()
{
    {
        Rig rig;
        rig.nine();
        rig.host.send(read_cmd(1, 9));
        rig.host.wait(3 * kTurn);
        const Result r = rig.host.finish({}, 0);
        check("F7C-OVR-01", "no byte read: 40 10 00 after the sector (KT read)",
              is(r, {0x40, 0x10, 0, 0, 0, 1, 2}), show(r));
    }
    {
        Rig rig;
        rig.nine();
        rig.host.send(read_cmd(1, 1));
        const Result head = partial(rig.host, 511);
        rig.host.wait(100'000);
        const Result r = rig.host.finish();
        check("F7C-OVR-03", "only the last byte unread: no overrun, 40 80 00 (NEC87 5-7)",
              is(r, {0x40, 0x80, 0, 0, 0, 1, 2}) && head.data.size() == 511, show(r));
    }
    {
        Rig rig;
        Controller b{rig.bus, upd765::Chip::UPD765B};
        Host h{b};
        h.specify();
        rig.nine();
        h.send(read_cmd(1, 1));
        const Result head = partial(h, 511);
        h.wait(100'000);
        const Result r = h.finish();
        check("F7C-OVR-04", "the same on a 765B: the overrun is reported, 40 10 00 (NEC87 5-7)",
              head.data.size() == 511 && is(r, {0x40, 0x10, 0, 0, 0, 1, 2}), show(r));
    }
    {
        // The 11th byte is read `late` clocks after it was offered.
        std::string got;
        bool ok = true;
        for (const Clock late : {127, 132, 140}) {
            Rig rig;
            rig.nine();
            rig.host.send(read_cmd(1, 1));
            const Result head = partial(rig.host, 10);
            while ((rig.host.status() & 0xE0) != 0xE0)
                rig.host.idle();
            rig.host.wait(late);
            rig.fdc.read_data(rig.host.now);
            const Result r = rig.host.finish();
            if (late == 127)  // in time
                ok = ok && is(r, {0x40, 0x80, 0, 0, 0, 1, 2}) && r.data.size() == 501;
            else if (late == 132)  // one byte lost, and left out of the CRC
                ok = ok && is(r, {0x40, 0x20, 0x20, 0, 0, 1, 2}) && r.data.size() == 500;
            else
                ok = ok && is(r, {0x40, 0x10, 0, 0, 0, 1, 2}) && r.data.empty();
            got += std::to_string(r.data.size()) + ": " + show(r) + " / ";
        }
        check("F7C-OVR-05", "read 127, 132, 140 clocks late: in time; a byte lost (data error); "
              "overrun (6128 P49)", ok, got);
    }
}

// --- WRITE DATA, WRITE DELETED DATA ---------------------------------------

Bytes pattern(std::size_t n)
{
    Bytes v(n);
    for (std::size_t i = 0; i < n; ++i)
        v[i] = static_cast<std::uint8_t>(i * 7 + 1);
    return v;
}

void write_rows()
{
    {
        Rig rig;
        rig.nine();
        const Bytes want = pattern(512);
        const Result r = rig.host.run(read_cmd(3, 3, 0x45), want);
        const Field f = field_of(rig.bus.track(0, 0), 3);
        check("F7C-WR-01", "one sector: FB, good CRC, 40 80 00, sync 22 bytes after the ID CRC",
              is(r, {0x40, 0x80, 0, 0, 0, 3, 2}) && f.mark == 0xFB && f.data == want && f.crc_ok &&
                  f.sync == f.id_end + 22 + 12,
              show(r) + " sync " + std::to_string(f.sync - f.id_end));
    }
    {
        Rig rig;
        rig.nine();
        const Result r = rig.host.run(read_cmd(3, 3, 0x49), pattern(512));
        const Field f = field_of(rig.bus.track(0, 0), 3);
        check("F7C-WR-02", "WRITE DELETED writes F8 (NEC83 p.471)",
              is(r, {0x40, 0x80, 0, 0, 0, 3, 2}) && f.mark == 0xF8 && f.crc_ok, show(r));
    }
    {
        Rig rig;
        rig.nine();
        const Result r = tc_after(rig.host, read_cmd(3, 9, 0x45), 100, pattern(512));
        const Field f = field_of(rig.bus.track(0, 0), 3);
        const Bytes want = pattern(512);
        bool ok = f.data.size() == 512 && f.crc_ok;
        for (std::size_t i = 0; ok && i < 512; ++i)
            ok = f.data[i] == (i < 100 ? want[i] : 0);
        check("F7C-WR-03", "TC after 100 bytes: the rest of the sector is 00 (NEC83 p.471)",
              ok && is(r, {0, 0, 0, 0, 0, 4, 2}), show(r));
    }
    {
        Rig rig;
        rig.nine();
        rig.bus.units[0].protect = true;
        const Result r = rig.host.run(read_cmd(3, 3, 0x45), pattern(512));
        const Field f = field_of(rig.bus.track(0, 0), 3);
        check("F7C-WR-04", "protected: 40 02 00, the command's ID, nothing written (KT wp)",
              is(r, {0x40, 0x02, 0, 0, 0, 3, 2}) && f.data == Bytes(512, 0x13), show(r));
    }
    {
        Rig rig;
        rig.nine();
        rig.bus.units[0].fault = true;
        const Result r = rig.host.run(read_cmd(3, 3, 0x45), pattern(512));
        check("F7C-WR-05", "FAULT on a write: 50 (NEC83 p.472)",
              r.result.size() == 7 && r.result[0] == 0x50, show(r));
    }
    {
        Rig rig;
        rig.nine();
        rig.host.send(read_cmd(3, 9, 0x45));
        rig.host.wait(3 * kTurn);
        const Result r = rig.host.finish({}, 0);
        const Field f = field_of(rig.bus.track(0, 0), 3);
        check("F7C-WR-06", "no byte given: 40 10 00, the sector filled and good (KT write)",
              is(r, {0x40, 0x10, 0, 0, 0, 3, 2}) && f.crc_ok && f.data.size() == 512, show(r));
    }
}

// The bytes after the three A1 of the data field of an N = 0 sector written to
// a fake track: the field is one bit late there.
Bytes late_field(const Track& t, std::size_t count)
{
    const Field f = field_of(t, 1, 0);
    Bytes v;
    for (std::size_t k = 0; k < count; ++k)
        v.push_back(t.bytes[(f.sync + 3 + k) % t.bytes.size()].value);
    return v;
}

void size_zero_write_rows()
{
    std::string got;
    bool ok = true;
    for (const int code : {0x45, 0x49}) {
        Rig rig;
        rig.bus.track(0, 0) = Track::of({sector(1, 0x33, 0)});
        rig.host.send(read_cmd(1, 1, code, 0, 0, 0, 0, 0x40));
        const Bytes data = pattern(64);
        std::size_t taken = 0;
        while (rig.fdc.view().phase == Phase::Execution) {
            if ((rig.host.status() & 0xE0) == 0xA0)
                rig.fdc.write_data(data[std::min<std::size_t>(taken++, 63)], rig.host.now);
            rig.host.idle();
        }
        const Result w = rig.host.finish();
        // Take the extra bit out again: mark, 64 bytes, 64 x 00, CRC.
        const Bytes late = late_field(rig.bus.track(0, 0), 132);
        Bytes field;
        for (std::size_t k = 0; k + 1 < late.size(); ++k)
            field.push_back(static_cast<std::uint8_t>((late[k] << 1) | (late[k + 1] >> 7)));
        std::vector<std::uint8_t> covered{0xA1, 0xA1, 0xA1};
        covered.insert(covered.end(), field.begin(), field.end());
        const std::uint8_t mark = code == 0x45 ? 0xFB : 0xF8;
        const bool written = late[0] == (0x80 | (mark >> 1)) && field[0] == mark &&
                             Bytes(field.begin() + 1, field.begin() + 65) == data &&
                             Bytes(field.begin() + 65, field.begin() + 129) == Bytes(64, 0) &&
                             fake::crc(Bytes(covered.begin(), covered.begin() + 3 + 131)) == 0;
        const Result r = rig.host.run(read_cmd(1, 1, 0x46, 0, 0, 0));
        ok = ok && taken == 64 && is(w, {0x40, 0x80, 0, 0, 0, 1, 0}) && written &&
             is(r, {0x40, 0x01, 0x01, 0, 0, 1, 0}) && r.data.empty();
        got += std::to_string(taken) + " " + show(w) + " / " + show(r) + " " + hex(late.data(), 3) +
               "/ ";
    }
    // FM has no such bit: N = 0 is the datasheet's size there.
    Rig fm;
    fm.bus.track(0, 0) = Track::of({sector(1, 0x33, 0)}, true);
    fm.host.run(read_cmd(1, 1, 0x05, 0, 0, 0, 0, 0x80), pattern(128));
    const Result r = fm.host.run(read_cmd(1, 1, 0x06, 0, 0, 0, 0, 0x80));
    ok = ok && is(r, {0x40, 0x80, 0, 0, 0, 1, 0}) && r.data == pattern(128);
    check("F7C-WR-07", "MFM, N = 0, DTL 40h: 64 bytes taken, 64 x 00, written one bit late so it "
          "reads back 40 01 01 (6128 P46)", ok, got + show(r));
}

// --- READ TRACK, READ ID --------------------------------------------------

void track_and_id_rows()
{
    {
        Rig rig;
        rig.bus.track(0, 0) = Track::of({sector(3, 0x33), sector(1, 0x11), sector(2, 0x22)});
        const Result r = rig.host.run(read_cmd(1, 3, 0x42));
        check("F7C-RT-01", "READ TRACK: sectors as they come, EOT of them, ND (NEC83 p.471)",
              is(r, {0x40, 0x84, 0, 0, 0, 3, 2}) && r.data.size() == 1536 &&
                  all(r.data, 0, 512, 0x33) && all(r.data, 512, 512, 0x11) &&
                  all(r.data, 1024, 512, 0x22),
              show(r));
    }
    {
        Rig rig;
        SectorSpec s = sector(2, 0x22);
        s.bad_data = true;
        rig.bus.track(0, 0) = Track::of({sector(1, 0x11), s, sector(3, 0x33)});
        const Result r = rig.host.run(read_cmd(1, 3, 0x42));
        check("F7C-RT-02", "READ TRACK goes on past a data CRC error: DE DD (NEC83 p.471)",
              is(r, {0x40, 0xA0, 0x20, 0, 0, 3, 2}) && r.data.size() == 1536, show(r));
    }
    {
        Rig rig;
        rig.bus.track(0, 0) = Track::of({});
        const Result r = rig.host.run(read_cmd(1, 3, 0x42));
        check("F7C-RT-03", "READ TRACK with no ID: 40 01 00 (NEC83 p.471)",
              is(r, {0x40, 0x01, 0, 0, 0, 1, 2}), show(r));
    }
    {
        Rig rig;
        rig.nine(9, 0, 0);
        const Result r = rig.host.run({0x4A, 0});
        check("F7C-RID-01", "READ ID: the next ID, 00 00 00 C H R N (KT gen)",
              is(r, {0, 0, 0, 0, 0, 1, 2}), show(r));
    }
    {
        Rig rig;
        SectorSpec bad = sector(1);
        bad.bad_id = true;
        rig.bus.track(0, 0) = Track::of({bad, sector(7)});
        const Result r = rig.host.run({0x4A, 0});
        check("F7C-RID-02", "an ID with a bad CRC is passed over (KT gen)",
              is(r, {0, 0, 0, 0, 0, 7, 2}), show(r));
    }
}

// --- FORMAT ---------------------------------------------------------------

Bytes chrn(int count, int n = 2)
{
    Bytes v;
    for (int r = 1; r <= count; ++r) {
        v.push_back(0);
        v.push_back(0);
        v.push_back(static_cast<std::uint8_t>(r));
        v.push_back(static_cast<std::uint8_t>(n));
    }
    return v;
}

// Format a track; the feed is C H R N for each sector.
Result format(Rig& rig, int n, int sc, int gpl, int code = 0x4D, std::uint8_t filler = 0xE5)
{
    return rig.host.run({static_cast<std::uint8_t>(code), 0, static_cast<std::uint8_t>(n),
                         static_cast<std::uint8_t>(sc), static_cast<std::uint8_t>(gpl), filler},
                        chrn(sc, n));
}

void format_rows()
{
    {
        Rig rig;
        const Result r = format(rig, 2, 9, 0x52);
        std::vector<SectorSpec> specs;
        for (int i = 1; i <= 9; ++i)
            specs.push_back(sector(i, 0xE5));
        // Track::of uses GAP3 54h: build the expected stream with 52h.
        Track want;
        want.run(80, 0x4E);
        want.run(12, 0);
        for (int i = 0; i < 3; ++i)
            want.put(0xC2, true);
        want.put(0xFC);
        want.run(50, 0x4E);
        for (const SectorSpec& s : specs) {
            want.sector(s);
            want.bytes.resize(want.bytes.size() - 54);
            want.run(0x52, 0x4E);
        }
        const std::size_t used = want.bytes.size();
        want.run(static_cast<int>(6250 - used), 0x4E);
        const Track& got = rig.bus.track(0, 0);
        std::size_t differ = got.bytes.size() == 6250 ? 6250 : 0;
        for (std::size_t i = 0; got.bytes.size() == 6250 && i < 6250; ++i) {
            if (got.bytes[i].value != want.bytes[i].value || got.bytes[i].mark != want.bytes[i].mark) {
                differ = i;
                break;
            }
        }
        check("F7C-FMT-01", "FORMAT 9 x 512 GPL 52: the System 34 stream, 6050 bytes (NEC87 fig. 3)",
              used == 6050 && differ == 6250 && !r.hung,
              "first difference " + std::to_string(differ) + " used " + std::to_string(used));
        check("F7C-FMT-02", "FORMAT result: C = PCN, H = 04, R = 09, N = 02 (6128 P48)",
              is(r, {0, 0, 0, 0, 4, 9, 2}), show(r));
    }
    {
        Rig rig;
        rig.bus.units[0].protect = true;
        const Result a = format(rig, 2, 9, 0x52);
        rig.bus.units[0].protect = false;
        rig.bus.units[0].ready = false;
        const Result b = format(rig, 2, 9, 0x52);
        check("F7C-FMT-05", "FORMAT protected: 40 02 00; not ready: 48 00 00 (KT fdctest3)",
              a.result.size() == 7 && a.result[0] == 0x40 && a.result[1] == 0x02 &&
                  b.result.size() == 7 && b.result[0] == 0x48 && b.result[1] == 0 &&
                  rig.bus.track(0, 0).bytes.empty(),
              show(a) + " / " + show(b));
    }
    {
        Rig rig;
        const Result r = format(rig, 0, 2, 0x10, 0x0D, 0xAA);
        Track want;
        want.fm = true;
        want.run(40, 0xFF);
        want.run(6, 0);
        want.put(0xFC, true);
        want.run(26, 0xFF);
        for (int i = 1; i <= 2; ++i) {
            SectorSpec s = sector(i, 0xAA, 0);
            want.sector(s);
            want.bytes.resize(want.bytes.size() - 27);
            want.run(0x10, 0xFF);
        }
        want.run(static_cast<int>(3125 - want.bytes.size()), 0xFF);
        const Track& got = rig.bus.track(0, 0);
        std::size_t differ = got.bytes.size() == 3125 ? 3125 : 0;
        for (std::size_t i = 0; got.bytes.size() == 3125 && i < 3125; ++i)
            if (got.bytes[i].value != want.bytes[i].value || got.bytes[i].mark != want.bytes[i].mark) {
                differ = i;
                break;
            }
        check("F7C-FMT-06", "FORMAT in FM: the System 3740 stream (NEC87 fig. 3)",
              differ == 3125 && is(r, {0, 0, 0, 0, 1, 2, 0}),
              "first difference " + std::to_string(differ) + " " + show(r));
    }
}

// --- SCAN -----------------------------------------------------------------

// Scan sector 1 (all `disk`) against `cpu`; returns ST0 ST1 ST2.
Bytes scan(int code, std::uint8_t disk, std::uint8_t cpu, int eot = 1, int stp = 1,
           int sectors = 1)
{
    Rig rig;
    std::vector<SectorSpec> s;
    for (int r = 1; r <= sectors; ++r)
        s.push_back(sector(r, disk));
    rig.bus.track(0, 0) = Track::of(s);
    Bytes c = read_cmd(1, eot, code);
    c[8] = static_cast<std::uint8_t>(stp);
    const Result r = rig.host.run(c, {cpu});
    if (r.result.size() < 3)
        return {};
    return {r.result[0], r.result[1], r.result[2]};
}

void scan_rows()
{
    const Bytes hit{0, 0, 0x08}, low{0, 0, 0}, none{0, 0, 0x04};
    const auto one = [](const char* id, const char* text, int code, std::uint8_t disk,
                        std::uint8_t cpu, const Bytes& want) {
        const Bytes got = scan(code, disk, cpu);
        check(id, text, got == want, hex(got));
    };
    // Disk bytes are 50h; the host's are equal, higher (disk low) or lower.
    one("F7C-SCN-01", "SCAN EQUAL, equal: hit, SH (NEC83 p.473)", 0x51, 0x50, 0x50, hit);
    one("F7C-SCN-02", "SCAN EQUAL, disk < CPU: SN (NEC83 p.473)", 0x51, 0x50, 0x60, none);
    one("F7C-SCN-03", "SCAN EQUAL, disk > CPU: SN (NEC83 p.473)", 0x51, 0x50, 0x40, none);
    one("F7C-SCN-04", "SCAN LOW, equal: hit, SH (NEC83 p.473)", 0x59, 0x50, 0x50, hit);
    one("F7C-SCN-05", "SCAN LOW, disk < CPU: hit (NEC83 p.473)", 0x59, 0x50, 0x60, low);
    one("F7C-SCN-06", "SCAN LOW, disk > CPU: SN (NEC83 p.473)", 0x59, 0x50, 0x40, none);
    one("F7C-SCN-07", "SCAN HIGH, equal: hit, SH (NEC83 p.473)", 0x5D, 0x50, 0x50, hit);
    one("F7C-SCN-08", "SCAN HIGH, disk < CPU: SN (NEC83 p.473)", 0x5D, 0x50, 0x60, none);
    one("F7C-SCN-09", "SCAN HIGH, disk > CPU: hit (NEC83 p.473)", 0x5D, 0x50, 0x40, low);
    {
        const Bytes a = scan(0x51, 0x50, 0xFF);
        const Bytes e = scan(0x51, 0xFF, 0x50), l = scan(0x59, 0xFF, 0x50),
                    h = scan(0x5D, 0xFF, 0x50);
        check("F7C-SCN-10", "FF from the CPU matches; FF on the disk is data (KT fdctest3)",
              a == hit && e == none && l == none && h == low, hex(a) + hex(e) + hex(l) + hex(h));
    }
    {
        const Bytes got = scan(0x51, 0x50, 0x60, 2, 2, 2);
        check("F7C-SCN-11", "STP 2 over EOT: the next R is not found, ND (HC)",
              got == Bytes{0x40, 0x04, 0}, hex(got));
    }
}

// --- DMA, INT -------------------------------------------------------------

// Serve a DMA transfer: returns the bytes, and the MSR seen at each request.
Bytes dma_read(Host& h, std::size_t tc_at, Bytes& msr)
{
    Bytes data;
    for (long i = 0; i < 100000 && h.fdc->view().phase == Phase::Execution; ++i) {
        if (h.fdc->dma_request()) {
            msr.push_back(h.fdc->read_status(h.now));
            data.push_back(h.fdc->dma_read(h.now));
            if (h.fdc->dma_request())
                data.push_back(0xEE);  // DRQ must drop at DACK
            if (data.size() == tc_at)
                h.fdc->terminal_count(h.now);
        }
        h.idle();
        h.fdc->run_until(h.now);
    }
    return data;
}

void dma_and_interrupt_rows()
{
    {
        Rig rig(false);
        rig.host.send({0x03, 0x1F, 0x02});  // ND = 0
        rig.nine();
        rig.host.send(read_cmd(1, 9));
        Bytes msr;
        const Bytes data = dma_read(rig.host, 512, msr);
        const Result r = rig.host.finish();
        bool busy = msr.size() == 512;
        for (const auto m : msr)
            busy = busy && m == 0x10;
        check("F7C-DMA-01", "DMA read with TC: DRQ per byte, MSR 10, 00 00 00 (NEC83 p.469, KT)",
              data.size() == 512 && all(data, 0, 512, 0x11) && busy && is(r, {0, 0, 0, 0, 0, 2, 2}),
              show(r) + " bytes " + std::to_string(data.size()));
    }
    {
        Rig rig(false);
        rig.host.send({0x03, 0x1F, 0x02});
        rig.nine();
        rig.host.send(read_cmd(1, 9));
        rig.host.wait(3 * kTurn);
        const Result r = rig.host.finish();
        check("F7C-DMA-02", "DRQ unanswered: 40 10 00 (NEC83 p.470)",
              is(r, {0x40, 0x10, 0, 0, 0, 1, 2}), show(r));
    }
    {
        Rig rig;
        rig.nine();
        rig.bus.units[0].ready = true;
        rig.host.wait(10000);
        rig.host.sense();
        rig.host.send(read_cmd(1, 1));
        std::size_t raised = 0, cleared = 0;
        for (long i = 0; i < 100000 && rig.fdc.view().phase == Phase::Execution; ++i) {
            if (rig.fdc.interrupt()) {
                ++raised;
                rig.fdc.read_data(rig.host.now);
                cleared += !rig.fdc.interrupt();
            }
            rig.host.idle();
            rig.fdc.run_until(rig.host.now);
        }
        const bool at_result = rig.fdc.interrupt();
        rig.fdc.read_data(rig.host.now);
        check("F7C-INT-01", "polled read: INT per byte and at the result, any access clears it",
              raised == 512 && cleared == 512 && at_result && !rig.fdc.interrupt(),
              std::to_string(raised) + " " + std::to_string(cleared));
    }
}

// --- Time -----------------------------------------------------------------

// A session of commands with the controller's clock advanced in pieces of at
// most `step`; returns every byte and the instants of the results.
std::string session(Clock step)
{
    Rig rig;
    rig.nine();
    Controller& fdc = rig.fdc;
    std::string log;
    Clock now = rig.host.now;
    const auto advance = [&](Clock to) {
        while (now < to) {
            now = to - now > step ? now + step : to;
            fdc.run_until(now);
        }
    };
    const auto command = [&](const Bytes& bytes, const Bytes& feed) {
        for (const auto b : bytes) {
            advance(now + 1000);
            fdc.write_data(b, now);
        }
        std::size_t fed = 0;
        for (long i = 0; i < 100000 && fdc.view().phase == Phase::Execution; ++i) {
            advance(fdc.next_event());
            const std::uint8_t s = fdc.read_status(now);
            if ((s & 0xE0) == 0xE0)
                log += std::to_string(fdc.read_data(now)) + "@" + std::to_string(now) + " ";
            else if ((s & 0xE0) == 0xA0 && fed < feed.size())
                fdc.write_data(feed[fed++], now);
        }
        log += "end@" + std::to_string(now) + " ";
        for (int i = 0; i < 7 && fdc.view().phase == Phase::Result; ++i) {
            advance(now + 1000);
            log += std::to_string(fdc.read_data(now)) + " ";
        }
    };
    command(read_cmd(1, 2), {});
    command(read_cmd(1, 1, 0x45), pattern(512));
    command({0x4A, 0}, {});
    command({0x0F, 0, 3}, {});
    advance(now + 1'000'000);
    command({0x08}, {});
    return log;
}

void time_rows()
{
    {
        const std::string a = session(kNever), b = session(1), c = session(7), d = session(1000);
        check("F7C-TIM-01", "clock steps of 1, 7, 1000 or one jump: same bytes, same instants",
              a == b && a == c && a == d && a.size() > 1000,
              std::to_string(a.size()) + " " + std::to_string(b.size()));
    }
    {
        Rig rig;
        rig.host.wait(10000);
        rig.host.sense();
        const std::uint64_t before = rig.bus.calls;
        rig.fdc.run_until(Clock{1'000'000'000'000});
        const std::uint64_t used = rig.bus.calls - before;
        check("F7C-TIM-02", "10^12 idle clocks: under 100 bus calls", used < 100,
              std::to_string(used));
    }
    {
        Rig rig;
        rig.nine();
        rig.host.send(read_cmd(1, 1));
        partial(rig.host, 10);
        rig.host.wait(64);
        const std::uint8_t a = rig.fdc.read_status(rig.host.now);
        const std::uint8_t b = rig.fdc.read_status(0);
        rig.fdc.run_until(5);
        const std::uint8_t c = rig.fdc.read_status(rig.host.now);
        const Result r = rig.host.finish();
        check("F7C-TIM-03", "a `now` in the past counts as the last one",
              a == b && a == c && !r.hung,
              hex(&a, 1) + hex(&b, 1) + show(r));
    }
}

// --- TC with the byte that goes with it -----------------------------------

// Serve a DMA write from `feed` (the last byte repeated), with TC given at
// the acknowledge of byte `tc_at`. Returns the bytes taken.
std::size_t serve_dma_write(Host& h, const Bytes& feed, std::size_t tc_at)
{
    std::size_t taken = 0;
    for (long i = 0; i < 100000 && h.fdc->view().phase == Phase::Execution; ++i) {
        if (h.fdc->dma_request()) {
            h.fdc->dma_write(feed[std::min(taken, feed.size() - 1)], h.now);
            if (++taken == tc_at)
                h.fdc->terminal_count(h.now);
        }
        h.idle();
        h.fdc->run_until(h.now);
    }
    return taken;
}

// Make `moves` transfers of a polled command, TC coming with the last one,
// before the chip has had time to use that byte; then read the result.
Result tc_with_last(Host& h, const Bytes& command, std::size_t moves, const Bytes& feed)
{
    h.send(command);
    partial(h, moves - 1, feed);
    while ((h.status() & 0xA0) != 0xA0 && h.fdc->view().phase == Phase::Execution)
        h.idle();
    h.fdc->write_data(feed[std::min(moves, feed.size()) - 1], h.now);
    h.fdc->terminal_count(h.now);
    return h.finish();
}

void terminal_count_rows()
{
    {
        Rig rig(false);
        rig.host.send({0x03, 0x1F, 0x02});  // ND = 0
        rig.nine();
        rig.host.send(read_cmd(3, 9, 0x45));
        const std::size_t taken = serve_dma_write(rig.host, pattern(512), 512);
        const Result r = rig.host.finish();
        check("F7C-TC-01", "DMA write, TC with the last byte's DACK: it is written (NEC83 p.470)",
              taken == 512 && is(r, {0, 0, 0, 0, 0, 4, 2}) &&
                  field_of(rig.bus.track(0, 0), 3).data == pattern(512) &&
                  field_of(rig.bus.track(0, 0), 4).data == Bytes(512, 0x14),
              show(r));
    }
    {
        Rig rig(false);
        rig.host.send({0x03, 0x1F, 0x02});
        rig.nine();
        rig.host.send(read_cmd(3, 9, 0x45));
        serve_dma_write(rig.host, pattern(512), 100);
        const Result r = rig.host.finish();
        Bytes want = pattern(100);
        want.resize(512, 0);
        check("F7C-TC-02", "DMA write, TC at byte 100: it is written, then 00 (NEC83 p.471)",
              is(r, {0, 0, 0, 0, 0, 4, 2}) && field_of(rig.bus.track(0, 0), 3).data == want,
              show(r));
    }
    {
        Rig rig;
        rig.nine();
        const Result r = tc_with_last(rig.host, read_cmd(3, 9, 0x45), 512, pattern(512));
        check("F7C-TC-03", "polled write, TC at once after the last byte: it is written (NEC83 p.470)",
              is(r, {0, 0, 0, 0, 0, 4, 2}) &&
                  field_of(rig.bus.track(0, 0), 3).data == pattern(512),
              show(r));
    }
    {
        Bytes last(512, 0x11), same = last;
        last.back() = 0x12;
        Rig rig, equal;
        rig.nine();
        equal.nine();
        const Result r = tc_with_last(rig.host, read_cmd(1, 9, 0x51, 0, 0, 2, 0, 1), 512, last);
        const Result e = tc_with_last(equal.host, read_cmd(1, 9, 0x51, 0, 0, 2, 0, 1), 512, same);
        check("F7C-TC-04", "scan, TC with the last byte: it is compared (NEC83 p.473)",
              is(r, {0, 0, 0x04, 0, 0, 1, 2}) && is(e, {0, 0, 0x08, 0, 0, 1, 2}),
              show(r) + " / " + show(e));
    }
    {
        const Bytes cmd = read_cmd(1, 9, 0x51, 0, 0, 2, 0, 1);
        Bytes differs(100, 0x11);
        differs.back() = 0x12;
        Rig rig, early, none;
        rig.nine();
        early.nine();
        none.nine();
        const Result r = tc_after(rig.host, cmd, 100, differs);
        const Result e = tc_after(early.host, cmd, 0);
        // TC as the data field starts, with no byte given.
        none.host.send(cmd);
        while (!(none.host.status() & 0x80))
            none.host.idle();
        none.fdc.terminal_count(none.host.now);
        const Result n = none.host.finish();
        check("F7C-TC-05", "scan, TC in a sector: up to that byte; before any byte: SN, never a hit",
              is(r, {0, 0, 0x04, 0, 0, 1, 2}) && is(e, {0, 0, 0x04, 0, 0, 1, 2}) &&
                  is(n, {0, 0, 0x04, 0, 0, 1, 2}),
              show(r) + " / " + show(e) + " / " + show(n));
    }
    {
        Rig rig;
        rig.nine();
        rig.host.send(read_cmd(1, 9, 0x51, 0, 0, 2, 0, 1));
        partial(rig.host, 512, {0x10});
        rig.host.wait(2000);  // past the CRC, before the next ID
        const Clock at = rig.host.now;
        rig.fdc.terminal_count(at);
        const Result r = rig.host.finish();
        check("F7C-TC-06", "scan, TC between sectors: not satisfied, at once (NEC83 p.473)",
              is(r, {0, 0, 0x04, 0, 0, 2, 2}) && r.end - at < 500, show(r));
    }
    {
        Rig rig;
        rig.nine();
        rig.host.send(read_cmd(1, 9));
        partial(rig.host, 512);
        rig.host.wait(2000);
        const Clock at = rig.host.now;
        rig.fdc.terminal_count(at);
        const Result r = rig.host.finish();
        check("F7C-TC-07", "read, TC between sectors: ends at once, R of the next (NEC83 p.471)",
              is(r, {0, 0, 0, 0, 0, 2, 2}) && r.data.empty() && r.end - at < 500, show(r));
    }
    {
        // Sector 2 has no data field and nothing follows: the chip waits for
        // the index hole.
        Rig rig;
        SectorSpec bare = sector(2);
        bare.no_data = true;
        rig.bus.track(0, 0) = Track::of({sector(1), bare});
        rig.host.send(read_cmd(1, 9));
        partial(rig.host, 512);
        rig.host.wait(40'000);
        const Clock at = rig.host.now;
        const bool waiting = rig.fdc.view().phase == Phase::Execution;
        rig.fdc.terminal_count(at);
        const Result r = rig.host.finish();
        check("F7C-TC-12", "TC while waiting for the index hole: ends at once", waiting &&
              is(r, {0, 0, 0, 0, 0, 2, 2}) && r.end - at < 500, show(r));
    }
    {
        Rig rig(false);
        rig.host.send({0x03, 0x1F, 0x02});
        rig.host.send({0x4D, 0, 2, 9, 0x52, 0xE5});
        while (!rig.fdc.dma_request() && rig.fdc.view().phase == Phase::Execution) {
            rig.host.idle();
            rig.fdc.run_until(rig.host.now);
        }
        rig.fdc.terminal_count(rig.host.now);  // with a byte asked for
        const bool kept = rig.fdc.dma_request();
        const std::size_t taken = serve_dma_write(rig.host, chrn(9), 36);
        const Result r = rig.host.finish();
        check("F7C-TC-08", "FORMAT by DMA: TC does not end it, the track is whole (NEC87 5-4)",
              kept && taken == 36 && !r.hung && r.result.size() == 7 && r.result[0] == 0 &&
                  field_of(rig.bus.track(0, 0), 9).data == Bytes(512, 0xE5),
              show(r));
    }
    {
        const Bytes cmd = read_cmd(1, 9, 0x51, 0, 0, 2, 0, 1);
        Rig rig;
        rig.nine();
        rig.host.send(cmd);
        partial(rig.host, 99, {0x11});
        rig.host.wait_rqm();
        // Byte 100 and TC at one instant: the disk has not reached that byte yet.
        rig.fdc.write_data(0x12, rig.host.now);
        rig.fdc.terminal_count(rig.host.now);
        std::size_t asked = 0;
        for (int i = 0; i < 100'000 && rig.fdc.view().phase == Phase::Execution; ++i) {
            if ((rig.host.status() & 0xA0) == 0xA0) {
                ++asked;
                rig.fdc.write_data(0x12, rig.host.now);
            }
            rig.host.idle();
        }
        const Result r = rig.host.finish();
        check("F7C-TC-09", "scan, TC at once after a byte in a sector: it is compared, none asked after",
              asked == 0 && is(r, {0, 0, 0x04, 0, 0, 1, 2}), std::to_string(asked) + " " + show(r));
    }
}

// --- Times at the ends of the Clock ---------------------------------------

void clock_rows()
{
    {
        Rig rig;
        rig.nine();
        rig.host.wait(10000);
        rig.host.sense();
        rig.fdc.run_until(kNever);
        const Result r = rig.host.run(read_cmd(1, 1));
        check("F7C-CLK-01", "run_until(kNever) when idle lets no time pass",
              is(r, {0x40, 0x80, 0, 0, 0, 1, 2}) && r.data.size() == 512, show(r));
    }
    {
        Rig rig;
        rig.nine();
        rig.host.send(read_cmd(1, 1));
        rig.fdc.run_until(kNever);
        const bool running = rig.fdc.view().phase == Phase::Execution;
        const Result r = rig.host.finish();
        rig.host.put(0x1F);  // invalid: a result phase with nothing pending
        rig.fdc.run_until(rig.fdc.next_event());
        rig.fdc.run_until(kNever);
        const bool waiting = rig.fdc.view().phase == Phase::Result;
        const std::uint8_t st0 = rig.host.get();
        check("F7C-CLK-02", "in execution and result phases too, and the command goes on",
              running && is(r, {0x40, 0x80, 0, 0, 0, 1, 2}) && r.data.size() == 512 && waiting &&
                  st0 == 0x80);
    }
    {
        Rig rig;
        rig.nine();
        Controller& fdc = rig.fdc;
        fdc.run_until(kNever - 1);  // returns
        for (const int b : {0x0F, 0x00, 0x09})
            fdc.write_data(static_cast<std::uint8_t>(b), kNever - 1);
        fdc.run_until(kNever - 1);
        const bool stopped = fdc.next_event() == kNever && (fdc.read_status(kNever - 1) & 0x7F) == 0x01;
        std::uint8_t state[Controller::kStateSize];
        fdc.save(state);
        const bool loads = fdc.load(state, sizeof state);
        for (const std::uint8_t b : read_cmd(1, 9))
            fdc.write_data(b, kNever - 1);
        fdc.run_until(kNever - 1);
        check("F7C-CLK-03", "near the end of the Clock every call returns and the state loads",
              stopped && loads && fdc.view().phase == Phase::Execution);
    }
    {
        Rig rig;
        const Clock at = 10 * 8192 - 1696;
        rig.host.wait(at - rig.host.now);
        const bool before = rig.fdc.next_event() == 10 * 8192;
        rig.fdc.rebase(at, 0);
        const Clock first = rig.fdc.next_event();
        // And while a command holds the poll back, long past its instant.
        Rig held;
        held.host.wait(5 * 8192 + 100 - held.host.now);
        held.fdc.write_data(0x04, held.host.now);
        held.host.wait(3 * 8192);
        const Clock old = held.host.now;
        held.fdc.rebase(old, 0);
        held.fdc.write_data(0x00, 1000);
        held.fdc.run_until(2000);
        held.fdc.read_data(2000);
        const Clock next = held.fdc.next_event();
        check("F7C-CLK-04", "rebase() to 0 keeps the phase of the drive poll",
              before && first == 1696 && next != kNever && next >= 2000 && (next + old) % 8192 == 0,
              std::to_string(first) + " " + std::to_string(next));
    }
    {
        Rig rig;
        rig.nine();
        rig.host.send(read_cmd(1, 1));
        partial(rig.host, 10);
        rig.fdc.rebase(rig.host.now, kNever - 5);
        std::uint8_t state[Controller::kStateSize];
        rig.fdc.save(state);
        const bool loads = rig.fdc.load(state, sizeof state);
        rig.fdc.run_until(kNever - 1);
        check("F7C-CLK-05", "rebase() past the time limit: a state that loads, calls return",
              loads && rig.fdc.next_event() == kNever);
    }
    {
        Rig rig;
        rig.host.wait(100'000 - rig.host.now);
        // old_now behind what the chip has already seen counts as the chip's time:
        // the next poll, 6496 clocks ahead, stays 6496 clocks ahead.
        rig.fdc.rebase(50'000, 0);
        const Clock next = rig.fdc.next_event();
        check("F7C-CLK-06", "rebase() from an instant behind the chip's time: from the chip's time",
              next == 13 * 8192 - 100'000, std::to_string(next));
    }
}

// --- Cases the rows above leave open --------------------------------------

// The fake bus, but every cell of a data field lies before the instant asked.
class PastCells final : public upd765::DriveBus {
public:
    Bus bus;
    bool data = false;
    upd765::DriveLines lines(unsigned u, Clock at) override { return bus.lines(u, at); }
    void step(unsigned u, bool inward, Clock at) override { bus.step(u, inward, at); }
    void head_load(unsigned u, bool on, Clock at) override { bus.head_load(u, on, at); }
    Clock next_index(unsigned u, Clock after) override { return bus.next_index(u, after); }
    bool next_mark(unsigned u, unsigned h, upd765::Encoding e, Clock from, Clock until,
                   upd765::Mark& out) override
    {
        const bool found = bus.next_mark(u, h, e, from, until, out);
        if (found && out.value == 0xFB)
            data = true;
        return found;
    }
    upd765::Cell read(unsigned u, unsigned h, upd765::Encoding e, Clock at) override
    {
        upd765::Cell cell = bus.read(u, h, e, at);
        if (data)
            cell = {at - 4000, at - 3000, cell.value};
        return cell;
    }
    upd765::Cell write(unsigned u, unsigned h, upd765::Encoding e, Clock at, std::uint8_t v,
                       upd765::Write k) override
    {
        return bus.write(u, h, e, at, v, k);
    }
};

void pin_rows()
{
    {
        Rig rig;
        rig.bus.units[1].ready = true;
        rig.host.wait(10000);  // units 0 and 1 are seen ready: two causes pend
        bool held = rig.fdc.interrupt();
        for (const int b : {0x03, 0x1F, 0x03}) {
            rig.host.put(static_cast<std::uint8_t>(b));
            held = held && rig.fdc.interrupt();
        }
        rig.host.send({0x04, 0x00});
        held = held && rig.fdc.interrupt();
        rig.host.get();
        held = held && rig.fdc.interrupt();
        rig.nine();
        rig.host.send(read_cmd(1, 1));
        const bool quiet = !rig.fdc.interrupt();  // execution: INT asks for bytes
        rig.host.finish();
        held = held && rig.fdc.interrupt();
        rig.host.put(0x08);
        const bool sensing = !rig.fdc.interrupt();
        rig.host.get();
        rig.host.get();
        held = held && rig.fdc.interrupt();  // the second cause
        rig.host.sense();
        check("F7C-INT-02", "a pending cause holds INT until SENSE INTERRUPT takes it (NEC83 p.474)",
              held && quiet && sensing && !rig.fdc.interrupt());
    }
    {
        Rig rig;
        rig.nine();
        bool kept = true;
        Bytes data;
        rig.host.send(read_cmd(1, 1));
        while (rig.fdc.view().phase == Phase::Execution) {
            if ((rig.host.status() & 0xE0) == 0xE0) {
                rig.fdc.dma_read(rig.host.now);
                kept = kept && (rig.host.status() & 0x80);
                data.push_back(rig.fdc.read_data(rig.host.now));
            }
            rig.host.idle();
        }
        const Result r = rig.host.finish();
        rig.host.send(read_cmd(1, 1, 0x45));
        while (rig.fdc.view().phase == Phase::Execution && !(rig.host.status() & 0x80))
            rig.host.idle();
        const bool asked = rig.host.status() == 0xB0;
        rig.fdc.dma_write(0x77, rig.host.now);
        const bool still = rig.host.status() == 0xB0;
        check("F7C-DMA-03", "in non-DMA mode dma_read() and dma_write() take no byte",
              kept && data == Bytes(512, 0x11) && is(r, {0x40, 0x80, 0, 0, 0, 1, 2}) && asked &&
                  still);
    }
    const auto short_write = [](Chip chip) {
        Rig rig;
        Controller fdc{rig.bus, chip};
        Host h{fdc};
        h.specify();
        rig.nine();
        h.send(read_cmd(3, 3, 0x45));
        partial(h, 511, pattern(512));
        h.wait(100'000);
        const Result r = h.finish({}, 0);
        Bytes want = pattern(511);
        want.push_back(want.back());
        return std::make_pair(r, field_of(rig.bus.track(0, 0), 3).data == want);
    };
    {
        const auto a = short_write(Chip::UPD765A);
        check("F7C-OVR-06", "765A write, only the last byte missing: no overrun (NEC87 5-7)",
              is(a.first, {0x40, 0x80, 0, 0, 0, 3, 2}) && a.second, show(a.first));
        const auto b = short_write(Chip::UPD765B);
        check("F7C-OVR-07", "the same on a 765B: 40 10 00, the register value written (NEC87 5-7)",
              is(b.first, {0x40, 0x10, 0, 0, 0, 3, 2}) && b.second, show(b.first));
    }
    {
        std::string got;
        for (const Chip chip : {Chip::UPD765A, Chip::UPD765B}) {
            Rig rig;
            Controller fdc{rig.bus, chip};
            Host h{fdc};
            h.specify();
            rig.bus.track(0, 0) = Track::of({sector(1, 0x5A, 0)}, true);
            h.send(read_cmd(1, 1, 0x05, 0, 0, 0, 0, 1));  // FM, N = 0, DTL 1
            h.wait(3 * kTurn);
            got += hex(h.finish({}, 0).result);
        }
        Result a, b;
        a.result = {0x40, 0x80, 0, 0, 0, 1, 0};
        b.result = {0x40, 0x10, 0, 0, 0, 1, 0};
        check("F7C-OVR-08", "a write of one byte, never given: no overrun on a 765A only (NEC87 5-7)",
              got == hex(a.result) + hex(b.result), got);
    }
    {
        Rig rig;
        rig.nine();
        rig.host.send(read_cmd(1, 1, 0x51, 0, 0, 2, 0, 1));
        partial(rig.host, 511, {0x11});
        rig.host.wait(100'000);
        const Result r = rig.host.finish({}, 0);
        check("F7C-OVR-09", "765A scan, the last byte missing: overrun all the same (NEC87 5-7)",
              is(r, {0x40, 0x10, 0, 0, 0, 1, 2}), show(r));
    }
    {
        Rig rig;
        rig.nine();
        rig.host.wait(10000);
        rig.host.sense();
        rig.host.send(read_cmd(1, 1));
        while (!rig.fdc.interrupt())
            rig.host.idle(), rig.fdc.run_until(rig.host.now);
        rig.host.wait(200);  // the byte timed out
        check("F7C-OVR-10", "after an overrun INT is low until the result",
              !rig.fdc.interrupt() && rig.fdc.view().phase == Phase::Execution);
    }
    {
        Rig rig;
        rig.bus.track(0, 0) = Track::of({sector(1, 0x66, 0)}, true);
        rig.host.send(read_cmd(1, 1, 0x06, 0, 0, 0, 0, 128));
        while (!(rig.host.status() & 0x80) || rig.fdc.view().phase != Phase::Execution)
            rig.host.idle();
        rig.host.wait(250);  // under 2 x 136
        rig.fdc.read_data(rig.host.now);
        const Result r = rig.host.finish();
        check("F7C-OVR-11", "FM: a byte may wait 250 clocks (6128 P49, doubled for FM)",
              is(r, {0x40, 0x80, 0, 0, 0, 1, 0}) && r.data.size() == 127, show(r));
    }
    {
        Rig rig;
        rig.nine();
        rig.host.send(read_cmd(3, 3, 0x45));
        partial(rig.host, 100, pattern(512));
        rig.bus.units[0].fault = true;
        const Result w = rig.host.finish(pattern(512));
        check("F7C-FLT-01", "FAULT raised during a data field: 50 at its end (NEC83 p.472)",
              is(w, {0x50, 0, 0, 0, 0, 3, 2}), show(w));
        Rig form;
        form.host.send({0x4D, 0, 2, 9, 0x52, 0xE5});
        partial(form.host, 8, chrn(9));
        form.bus.units[0].fault = true;
        const Result f = form.host.finish(chrn(9));
        check("F7C-FLT-02", "FAULT raised during FORMAT: 50 (NEC83 p.472)",
              !f.hung && f.result.size() == 7 && f.result[0] == 0x50, show(f));
    }
    {
        Rig form;
        form.host.send({0x4D, 0, 2, 9, 0x52, 0xE5});
        partial(form.host, 8, chrn(9));
        form.bus.units[0].ready = false;
        const Result f = form.host.finish(chrn(9));
        check("F7C-NRD-01", "READY lost during FORMAT: 48 before the next sector (KT)",
              !f.hung && f.result.size() == 7 && f.result[0] == 0x48, show(f));
    }
    const auto lost = [](int code) {
        Rig rig;
        rig.nine();
        rig.host.send(read_cmd(1, 9, code));
        partial(rig.host, 512);
        const Clock at = rig.host.now;
        rig.bus.units[0].ready = false;
        Result r = rig.host.finish();
        r.end -= at;
        return r;
    };
    {
        const Result a = lost(0x46);
        check("F7C-NRD-02", "READY lost as a sector ends: 48 at once, not at the next ID (KT)",
              is(a, {0x48, 0, 0, 0, 0, 2, 2}) && a.end < 2000, show(a) + std::to_string(a.end));
        const Result t = lost(0x42);
        check("F7C-NRD-03", "the same in READ TRACK (KT)",
              !t.hung && t.result.size() == 7 && t.result[0] == 0x48 && t.end < 2000,
              show(t) + std::to_string(t.end));
    }
    {
        Rig rig;
        const Result r = format(rig, 2, 2, 0);
        const Track& t = rig.bus.track(0, 0);
        std::vector<std::size_t> ids;
        for (std::size_t i = 0; i + 3 < t.bytes.size(); ++i)
            if (t.bytes[i].mark && t.bytes[i + 1].mark && t.bytes[i + 2].mark &&
                t.bytes[i + 3].value == 0xFE)
                ids.push_back(i);
        check("F7C-FMT-03", "FORMAT with GPL 0 lays a gap 3 of 256 bytes (KT format_GPL_all)",
              !r.hung && ids.size() == 2 && ids[1] - ids[0] == 830,
              std::to_string(ids.size() == 2 ? ids[1] - ids[0] : ids.size()));
    }
    {
        Rig rig;
        rig.nine();
        const Result r = tc_after(rig.host, read_cmd(1, 0, 0x42), 600);
        check("F7C-RT-04", "READ TRACK with EOT 0 reads on past one sector: EOT 0 = 256 (HC)",
              !r.hung && r.result.size() == 7 && r.result[0] == 0 && r.data.size() == 600, show(r));
    }
    {
        PastCells past;
        std::vector<SectorSpec> s{sector(1)};
        past.bus.track(0, 0) = Track::of(s);
        Controller fdc(past);
        Host h(fdc);
        h.specify();
        h.send(read_cmd(1, 1));
        Clock first = 0;
        for (int i = 0; i < 100000 && fdc.view().phase == Phase::Execution; ++i) {
            if (!first && fdc.interrupt())
                first = h.now;
            h.idle();
            fdc.run_until(h.now);
        }
        check("F7C-BUS-02", "cells before the instant asked count as one clock each, from then on",
              first && h.now - first >= 500 && fdc.view().phase == Phase::Result,
              std::to_string(h.now - first));
    }
}

// --- State ----------------------------------------------------------------

// One command of a state scenario: the bytes it is fed, how many transfers are
// served, after how many a terminal count comes, and how long the host then
// keeps polling the status.
struct Step {
    Bytes command;
    Bytes feed = {};
    std::size_t limit = SIZE_MAX;
    std::size_t tc_after = SIZE_MAX;
    Clock poll_for = 0;
};

// Run the commands and record everything a host can see; with `swap`, before
// every status poll the chip is saved and loaded into a new one.
std::string transcript(const std::vector<Step>& steps, bool swap, int cylinder = 0)
{
    Bus bus;
    auto fdc = std::make_unique<Controller>(bus);
    Host h(*fdc);
    h.specify();
    // Unit 0: three good sectors. Unit 2: a good one, a deleted one and one
    // with a bad data CRC on head 0, and a track on head 1.
    std::vector<SectorSpec> s;
    for (int r = 1; r <= 3; ++r)
        s.push_back(sector(r, static_cast<std::uint8_t>(r * 9)));
    bus.track(0, cylinder) = Track::of(s);
    bus.units[0].cylinder = cylinder;
    SectorSpec bad = sector(3, 0x33);
    bad.bad_data = true;
    SectorSpec gone = sector(2, 0x22);
    gone.deleted = true;
    bus.track(2, 0) = Track::of({sector(1, 0x11), gone, bad, sector(4, 0x55, 0)});
    SectorSpec other = sector(1, 0x44);
    other.h = 1;
    bus.track(2, 0, 1) = Track::of({other});
    bus.units[2].ready = true;
    bus.units[2].track0_stuck_off = true;
    // Unit 3: an FM track.
    bus.track(3, 0) = Track::of({sector(1, 0x66, 0)}, true);
    bus.units[3].ready = true;
    std::string log, seen;
    h.hook = [&](Host& host) {
        if (swap) {
            std::uint8_t state[Controller::kStateSize];
            fdc->save(state);
            auto next = std::make_unique<Controller>(bus);
            if (!next->load(state, sizeof state))
                log += "LOAD FAILED ";
            fdc = std::move(next);
            host.fdc = fdc.get();
        }
        const Controller::View v = fdc->view();
        char pins[128];
        std::snprintf(pins, sizeof pins, "%d%d %llu %02X %02X %02X %02X %02X %d%d %d.%d.%d.%d;",
                      fdc->interrupt(), fdc->dma_request(),
                      static_cast<unsigned long long>(fdc->next_event()), v.msr, v.command, v.st0,
                      v.st1, v.st2, v.unit, v.head, v.pcn[0], v.pcn[1], v.pcn[2], v.pcn[3]);
        if (seen != pins)
            log += seen = pins;
    };
    for (const Step& step : steps) {
        h.send(step.command);
        if (step.tc_after != SIZE_MAX) {
            log += hex(partial(h, step.tc_after, step.feed).data);
            fdc->terminal_count(h.now);
        }
        const Result r = h.finish(step.feed, step.limit);
        log += "[" + hex(r.data) + "| " + hex(r.result) + "@" + std::to_string(r.end) + "]";
        for (Clock t = 0; t < step.poll_for; t += 4096) {
            h.status();
            h.now += 4096;
        }
    }
    h.wait(1'000'000);
    for (int i = 0; i < 4; ++i)
        log += " | " + hex(h.sense());
    for (const auto& step : bus.steps)
        log += std::to_string(step.first) + " ";
    for (const auto& load : bus.head_loads)
        log += std::to_string(load.first) + (load.second ? "L " : "U ");
    for (const int unit : {0, 2})  // the tracks the cases write
        for (const auto& b : bus.track(unit, unit ? 0 : cylinder).bytes)
            log += std::to_string(b.value) + (b.mark ? "m" : "");
    return log;
}

// The status register at each of the instants of the 6128's samples, in
// microseconds after the result byte was read (4 clocks each).
std::string msr_samples(Controller& fdc, Clock read_at)
{
    std::string got;
    for (const Clock us : {5, 9, 13, 17, 21}) {
        const std::uint8_t s = fdc.read_status(read_at + 4 * us);
        got += hex(&s, 1);
    }
    return got;
}

// Every status value from the last data byte to the result phase, with the
// clocks each one lasted (the first one from its first sight).
std::vector<std::pair<std::uint8_t, Clock>> tail_of(Host& h)
{
    std::vector<std::pair<std::uint8_t, Clock>> seen;
    for (int i = 0; i < 4000; ++i) {
        const std::uint8_t s = h.fdc->read_status(h.now);
        if (seen.empty() || seen.back().first != s)
            seen.push_back({s, 0});
        if ((s & 0xD0) == 0xD0 && h.fdc->view().phase == Phase::Result)
            break;
        ++seen.back().second;
        ++h.now;
    }
    return seen;
}

void handshake_rows()
{
    {
        Rig rig;
        rig.host.wait(1000);
        rig.fdc.write_data(0x42, rig.host.now);
        const Clock at = rig.host.now;
        const std::uint8_t now = rig.fdc.read_status(at);
        const std::uint8_t late = rig.fdc.read_status(at + 241);
        const std::uint8_t ready = rig.fdc.read_status(at + 242);
        check("F7C-REG-01", "after 42h the status is 10h, then 90h after 242 clocks (HC)",
              now == 0x10 && late == 0x10 && ready == 0x90,
              hex(&now, 1) + hex(&late, 1) + hex(&ready, 1));
    }
    {
        Rig rig;
        rig.nine(9, 0, 0);
        rig.host.send({0x4A, 0});
        rig.host.wait(2 * kTurn);
        std::string got;
        bool ok = true;
        for (int i = 0; i < 6; ++i) {
            rig.host.wait_rqm();
            rig.fdc.read_data(rig.host.now);
            // The instants we take inside the 4 us windows of the measurement,
            // on a copy: the chip's time only goes forward.
            std::uint8_t state[Controller::kStateSize];
            rig.fdc.save(state);
            Controller copy(rig.bus);
            ok = ok && copy.load(state, sizeof state);
            for (const auto& [clocks, status] :
                 {std::pair<Clock, int>{27, 0x50}, {28, 0x10}, {55, 0x10}, {56, 0x50},
                  {71, 0x50}, {72, 0xD0}})
                ok = ok && copy.read_status(rig.host.now + clocks) == status;
            const std::string s = msr_samples(rig.fdc, rig.host.now);
            ok = ok && s == "50 10 10 50 D0 ";
            got += s + "/ ";
            rig.host.now += 100;
        }
        check("F7C-REG-04", "after each result byte but the last: 50 10 10 50 D0 at 5..21 us "
              "(6128 FDC 1)", ok, got);
        rig.host.wait_rqm();
        rig.fdc.read_data(rig.host.now);
        const std::string last = msr_samples(rig.fdc, rig.host.now);
        check("F7C-REG-05", "after the last result byte: 50 10 90 80 80 (6128 FDC 1)",
              last == "50 10 90 80 80 ", last);
    }
    {
        using Tail = std::vector<std::pair<std::uint8_t, Clock>>;
        const auto show_tail = [](const Tail& t) {
            std::string s;
            for (const auto& p : t)
                s += hex(&p.first, 1) + std::to_string(p.second) + " / ";
            return s;
        };
        const auto ends = [](const Tail& t, const Tail& want) {
            if (t.size() < want.size())
                return false;
            const std::size_t from = t.size() - want.size();
            for (std::size_t i = 0; i < want.size(); ++i) {
                if (t[from + i].first != want[i].first ||
                    (want[i].second && t[from + i].second != want[i].second))
                    return false;
            }
            return true;
        };
        Rig read;
        read.nine();
        read.host.send(read_cmd(1, 1));
        partial(read.host, 512);
        const Tail r = tail_of(read.host);
        Rig write;
        write.nine();
        write.host.send(read_cmd(1, 1, 0x45));
        partial(write.host, 512, pattern(512));
        const Tail w = tail_of(write.host);
        Rig dma;
        dma.host.send({0x03, 0x1F, 0x02});
        dma.nine();
        dma.host.send(read_cmd(1, 1));
        for (int i = 0; i < 512; ++i) {
            while (!dma.fdc.dma_request()) {
                dma.host.now = dma.fdc.next_event();
                dma.fdc.run_until(dma.host.now);
            }
            dma.fdc.dma_read(dma.host.now);
        }
        const Tail d = tail_of(dma.host);
        check("F7C-REG-06", "end of execution: EXM falls, DIO rises 40 clocks later, RQM 40 after "
              "that; EXM never with RQM in the result phase (HC, KT plus3)",
              ends(r, {{0x70, 0}, {0x50, 80}, {0xD0, 0}}) &&
                  ends(w, {{0x30, 0}, {0x10, 40}, {0x50, 40}, {0xD0, 0}}) &&
                  ends(d, {{0x10, 0}, {0x50, 40}, {0xD0, 0}}),
              show_tail(r) + "| " + show_tail(w) + "| " + show_tail(d));
    }
    {
        // A save and load, and a rebase, inside the handshake keep it.
        Rig rig;
        rig.host.wait(1'000'000);
        rig.host.send({0x04, 0});
        rig.host.wait_rqm();
        rig.fdc.read_data(rig.host.now);
        const Clock read_at = rig.host.now;
        rig.fdc.run_until(read_at + 20);
        std::uint8_t state[Controller::kStateSize];
        rig.fdc.save(state);
        Controller loaded(rig.bus), moved(rig.bus);
        const bool ok_load = loaded.load(state, sizeof state) && moved.load(state, sizeof state);
        const std::string kept = msr_samples(loaded, read_at);
        moved.rebase(read_at + 20, 100);
        const std::string shifted = msr_samples(moved, 80);
        // A clock too young to hold the read forgets it.
        Controller young(rig.bus);
        young.load(state, sizeof state);
        young.rebase(read_at + 20, 0);
        const std::uint8_t forgotten = young.read_status(30);
        check("F7C-REG-07", "the handshake survives save and load and a rebase; a clock that cannot "
              "hold the read drops it",
              ok_load && kept == "50 10 90 80 80 " && shifted == kept && forgotten == 0x80,
              kept + "/ " + shifted + "/ " + hex(&forgotten, 1));
    }
    {
        // A rebase 100 clocks after a SEEK: 76 clocks of CB are left.
        Rig rig;
        rig.host.send({0x0F, 0});
        rig.host.wait_rqm();
        const Clock t = rig.host.now;
        rig.fdc.write_data(30, t);
        rig.fdc.run_until(t + 100);
        rig.fdc.rebase(t + 100, 1000);
        const Bytes got{rig.fdc.read_status(1075), rig.fdc.read_status(1076)};
        check("F7C-REG-13", "a rebase keeps the instant the status changes: CB after a SEEK",
              got == Bytes{0x91, 0x81}, hex(got));
    }
    {
        // The status after a command (KT: 10h after the last byte, seek_test5,
        // and EXM seen in READ ID, read_id_exec; HC: 270 clocks to EXM with the
        // head down, DIO 40 later). `loaded` is the clocks until the head is.
        const auto course = [](Rig& rig, const Bytes& cmd, Clock loaded) {
            rig.host.send(Bytes(cmd.begin(), cmd.end() - 1));
            rig.host.wait_rqm();
            const Clock t = rig.host.now;
            rig.fdc.write_data(cmd.back(), t);
            Bytes got;
            for (const Clock at : {Clock{100}, loaded - 1, loaded, loaded + 39, loaded + 40})
                got.push_back(rig.fdc.read_status(t + at));
            rig.host.now = t + loaded + 40;
            return got;
        };
        const Bytes reading{0x10, 0x10, 0x30, 0x30, 0x70};
        const Bytes writing{0x10, 0x10, 0x30, 0x30, 0x30};
        Rig read;
        read.nine();
        const Bytes first = course(read, read_cmd(1, 1), 16384);
        const Result r1 = read.host.finish();
        const Bytes again = course(read, read_cmd(1, 1), 270);  // the same controller
        const Result r2 = read.host.finish();
        Rig write;
        write.nine();
        const Bytes wrote = course(write, read_cmd(1, 1, 0x45), 16384);
        Rig id;
        id.nine();
        const Bytes ids = course(id, {0x4A, 0x00}, 16384);
        Rig dma;
        dma.host.send({0x03, 0xA1, 0x02});
        dma.nine();
        const Bytes quiet = course(dma, read_cmd(1, 1), 16384);
        check("F7C-REG-08", "CB alone until the head is loaded, then EXM, DIO 40 clocks later for a "
              "reading command, READ ID included; CB alone in DMA mode (HC; KT seek, read id)",
              first == reading && again == reading && wrote == writing && ids == reading &&
                  quiet == Bytes{0x10, 0x10, 0x10, 0x10, 0x10} &&
                  is(r1, {0x40, 0x80, 0, 0, 0, 1, 2}) && is(r2, {0x40, 0x80, 0, 0, 0, 1, 2}),
              hex(first) + hex(again) + hex(wrote) + hex(ids) + hex(quiet));
    }
    {
        // KT did_exec_happen: poll until EXM, or until the result phase.
        Rig rig;
        rig.nine();
        rig.host.send(read_cmd(0x77, 0x77));
        bool exm = false;
        for (int i = 0; i < 4'000'000 && !exm; ++i) {
            const std::uint8_t status = rig.host.status();
            exm = (status & 0x20) != 0;
            if ((status & 0xD0) == 0xD0)
                break;
            rig.host.wait(44);
        }
        const Result r = rig.host.finish();
        check("F7C-REG-09", "a program that waits for EXM sees it when the sector is missing",
              exm && is(r, {0x40, 0x04, 0, 0, 0, 0x77, 2}), show(r));
    }
    {
        // KT fdc_time, READ DATA: from the last byte to EXM low and to the result.
        Rig rig;
        rig.nine();
        rig.host.send(read_cmd(1, 1));
        partial(rig.host, 511);
        rig.host.wait_rqm();  // the last byte comes on offer here
        const Clock offered = rig.host.now;
        rig.fdc.read_data(offered);
        Bytes got;
        for (const Clock at : {Clock{615}, Clock{616}, Clock{695}, Clock{696}})
            got.push_back(rig.fdc.read_status(offered + at));
        check("F7C-REG-11", "READ DATA: EXM falls 360 clocks after the last CRC byte, the result "
              "80 later (KT fdc_time)",
              got == Bytes{0x70, 0x50, 0x50, 0xD0}, hex(got));
    }
    {
        // KT fdc_time "write data": a READ served by writes of the data register.
        Rig rig;
        rig.nine();
        rig.host.send(read_cmd(1, 1));
        int writes = 0;
        for (int i = 0; i < 2'000'000 && rig.fdc.view().phase == Phase::Execution; ++i) {
            if ((rig.host.status() & 0xA0) == 0xA0) {
                rig.fdc.write_data(0xE5, rig.host.now);
                ++writes;
            }
            rig.host.idle();
        }
        const Result r = rig.host.finish();
        check("F7C-REG-12", "a write of the data register serves a byte on offer: the READ goes to "
              "its end with no overrun (KT fdc_time)",
              writes == 512 && is(r, {0x40, 0x80, 0, 0, 0, 1, 2}), show(r) + std::to_string(writes));
    }
    {
        // The samples of 6128 FDC 1 again, while another unit seeks.
        Rig rig;
        rig.bus.units[1].ready = true;
        rig.host.wait(10000);
        rig.host.sense();
        rig.host.sense();
        rig.host.send({0x0F, 1, 30});
        rig.host.wait(1000);
        rig.host.send({0x04, 0x00});  // one result byte
        rig.host.wait_rqm();
        rig.fdc.read_data(rig.host.now);
        const std::string got = msr_samples(rig.fdc, rig.host.now);
        check("F7C-REG-10", "after the last result byte the seek bit of another unit stays through "
              "the handshake", got == "52 12 92 82 82 ", got);
    }
}

void stepping_rows()
{
    {
        Rig rig;
        rig.host.send({0x03, 0xA1, 0x03});
        rig.host.send({0x0F, 0, 1});
        const Clock at = rig.host.now;
        const Clock end = [&] {
            while (!rig.fdc.interrupt()) {
                rig.host.now = rig.fdc.next_event();
                rig.fdc.run_until(rig.host.now);
            }
            return rig.host.now;
        }();
        check("F7C-SEK-01", "SRT A, 1 step: the pulse at 5520 (our split of 6128 P47), the end at "
              "49152 + 6000",
              rig.bus.steps.size() == 1 && rig.bus.steps[0].first == at + 5520 &&
                  end == at + 49152 + 6000,
              std::to_string(end - at));
    }
    {
        Rig rig;
        rig.host.send({0x03, 0xA1, 0x03});
        rig.host.send({0x0F, 0, 10});
        rig.host.wait(11 * 49152);
        bool spacing = rig.bus.steps.size() == 10;
        for (std::size_t i = 1; spacing && i < rig.bus.steps.size(); ++i)
            spacing = rig.bus.steps[i].first - rig.bus.steps[i - 1].first == 49152;
        check("F7C-SEK-02", "SRT A, 10 steps: 49152 clocks apart (6128 P47)", spacing,
              std::to_string(rig.bus.steps.size()));
    }
    {
        Rig rig;
        rig.host.send({0x03, 0xA1, 0x03});
        rig.nine(9, 0, 1);
        rig.host.send({0x0F, 0, 1});
        rig.host.wait(10'000);  // past the only pulse, before the end of the seek
        rig.host.send(read_cmd(1, 1, 0x46, 1));
        const std::uint8_t busy = rig.fdc.read_status(rig.host.now);
        const Result r = rig.host.finish();
        const Bytes sis = rig.host.sense();
        check("F7C-SEK-08", "READ given after the last step pulse, before SE: it runs (NEC83 p.473)",
              (busy & 0x31) == 0x11 && is(r, {0x40, 0x80, 0, 1, 0, 1, 2}) && r.data.size() == 512 &&
                  sis == Bytes{0x20, 1},
              hex(&busy, 1) + show(r) + hex(sis));
    }
    {
        Rig rig;
        rig.host.send({0x03, 0x01, 0x03});  // SRT 0: 131072 clocks a step
        for (int c = 0; c <= 10; ++c)
            rig.nine(9, 0, c);
        rig.host.send({0x0F, 0, 10});
        rig.host.wait(140'000);  // two pulses given, the third at 267664
        const Result r = rig.host.run({0x4A, 0x00});
        const std::size_t pulses = rig.bus.steps.size();
        rig.host.wait(11 * 131072);
        const Bytes sis = rig.host.sense();
        check("F7C-SEK-09", "READ ID given while the seek steps runs at once: the cylinder where "
              "the head stands, and the seek goes on after it (KT seek; NEC87 5-5)",
              !r.hung && r.result.size() == 7 && r.result[0] == 0 && r.result[3] == 2 &&
                  pulses == 2 && sis == Bytes{0x20, 10},
              show(r) + std::to_string(pulses) + " " + hex(sis));
    }
    {
        // The status 175 and 176 clocks after the last byte of SEEK, RECALIBRATE.
        Bytes got;
        for (const Bytes& command : {Bytes{0x0F, 0, 30}, Bytes{0x07, 0}}) {
            Rig rig;
            rig.bus.units[0].cylinder = 5;
            if (command[0] == 0x0F) {
                rig.host.send({command[0], command[1]});
            } else {
                rig.host.send({command[0]});
            }
            rig.host.wait_rqm();
            const Clock t = rig.host.now;
            rig.fdc.write_data(command.back(), t);
            got.push_back(rig.fdc.read_status(t + 175));
            got.push_back(rig.fdc.read_status(t + 176));
        }
        check("F7C-SEK-10", "CB stays 176 clocks after the last byte of SEEK and RECALIBRATE (HC; "
              "KT seek_busy sees it for the seek)",
              got == Bytes{0x91, 0x81, 0x91, 0x81}, hex(got));
    }
    // Pulses given while the chip is in an execution phase.
    const auto pulses_in = [](const Bus& bus, Clock from, Clock to) {
        int n = 0;
        for (const auto& s : bus.steps)
            n += s.first > from && s.first < to;
        return n;
    };
    {
        Rig rig;
        rig.host.send({0x03, 0xA1, 0x03});
        rig.bus.units[1].ready = true;
        rig.nine(9, 0, 2);
        rig.host.wait(10000);
        rig.host.sense();
        rig.host.sense();
        rig.host.send({0x0F, 1, 29});  // another unit
        rig.host.send({0x0F, 0, 29});
        rig.host.wait(88'000);  // two pulses each
        const Clock from = rig.host.now;
        rig.host.send(read_cmd(1, 9, 0x46, 2));
        const Result r = rig.host.finish();
        const std::size_t before = rig.bus.steps.size();
        const int during = pulses_in(rig.bus, from, r.end);
        const Clock first_after = before > 4 ? rig.bus.steps[4].first : 0;
        rig.host.wait(40 * 49152);
        const Bytes one = rig.host.sense();
        const Bytes two = rig.host.sense();
        check("F7C-SEK-11", "READ DATA during two seeks: no unit gets a pulse, the track reads "
              "whole, the pulses due go out as the execution phase ends and both seeks end at NCN "
              "(NEC87 5-5; AN8)",
              is(r, {0x40, 0x80, 0, 2, 0, 9, 2}) && r.data.size() == 4608 && during == 0 &&
                  first_after == r.end && one == Bytes{0x20, 29} && two == Bytes{0x21, 29} &&
                  rig.bus.units[0].cylinder == 29,
              show(r) + std::to_string(during) + " " + hex(one) + hex(two));
    }
    {
        Rig rig;
        rig.host.send({0x03, 0xA1, 0x03});
        for (int c = 0; c < 30; ++c)
            rig.nine(9, 0, c);
        const auto values = [&rig](int cylinder) {
            Bytes v;
            for (const fake::Byte& b : rig.bus.track(0, cylinder).bytes)
                v.push_back(b.value);
            return v;
        };
        std::vector<Bytes> old;
        for (int c = 0; c < 30; ++c)
            old.push_back(values(c));
        rig.host.wait(10000);
        rig.host.sense();
        rig.host.send({0x0F, 0, 29});
        rig.host.wait(88'000);
        const Result w = rig.host.run(read_cmd(1, 9, 0x45, 2), pattern(4608));
        std::string changed;
        for (int c = 0; c < 30; ++c)
            if (values(c) != old[c])
                changed += std::to_string(c) + " ";
        rig.host.wait(40 * 49152);
        const Bytes sis = rig.host.sense();
        check("F7C-SEK-12", "WRITE DATA during a seek changes the track under the head and no "
              "other, and the seek ends at NCN (NEC87 5-5; AN8)",
              is(w, {0x40, 0x80, 0, 2, 0, 9, 2}) && changed == "2 " && sis == Bytes{0x20, 29},
              show(w) + changed + hex(sis));
    }
    {
        // A recalibrate is held too, though its counter says cylinder 0 already.
        Rig rig;
        rig.host.send({0x03, 0xA1, 0x03});
        rig.bus.units[0].cylinder = 5;
        rig.nine(9, 0, 4);
        rig.host.send({0x07, 0});
        rig.host.wait(10'000);  // one pulse
        const Clock from = rig.host.now;
        rig.host.send(read_cmd(1, 9, 0x46, 4));
        const Result r = rig.host.finish();
        const int during = pulses_in(rig.bus, from, r.end);
        rig.host.wait(40 * 49152);
        const Bytes sis = rig.host.sense();
        // A pulse not yet due when the execution phase ends keeps its time.
        Rig slow;
        slow.host.send({0x03, 0x01, 0x03});  // SRT 0: 131072 clocks a step
        slow.nine();
        slow.nine(9, 0, 1);
        slow.host.send({0x0F, 0, 5});
        slow.host.wait(10'000);
        const Result id = slow.host.run({0x4A, 0x00});
        slow.host.wait(131072);
        const Clock gap = slow.bus.steps.size() > 1
                              ? slow.bus.steps[1].first - slow.bus.steps[0].first
                              : 0;
        check("F7C-SEK-13", "a recalibrate gets no pulse in an execution phase either; a pulse not "
              "yet due at its end keeps its time (NEC87 5-5; our choice)",
              is(r, {0x40, 0x80, 0, 4, 0, 9, 2}) && r.data.size() == 4608 && during == 0 &&
                  sis == Bytes{0x20, 0} && id.end < slow.bus.steps[0].first + 131072 &&
                  gap == 131072,
              show(r) + std::to_string(during) + " " + hex(sis) + std::to_string(gap));
    }
}

// A CPU that reads one data byte every `us` microseconds, or as soon as there is
// one when it is slower. It starts 13 clocks after the first byte is offered:
// its clock is not the disk's.
Result paced_read(Rig& rig, int us)
{
    Result r;
    rig.host.send(read_cmd(1, 1));
    Clock previous = kNever;
    while (rig.fdc.view().phase == Phase::Execution) {
        if ((rig.host.status() & 0xA0) != 0xA0) {
            rig.host.idle();
            continue;
        }
        const Clock at = previous == kNever ? rig.host.now + 13
                                            : std::max(rig.host.now, previous + 4 * us);
        rig.host.now = at;
        if ((rig.fdc.read_status(at) & 0xA0) != 0xA0)
            continue;  // the overrun took the byte away
        r.data.push_back(rig.fdc.read_data(at));
        previous = at;
    }
    r.result = rig.host.finish().result;
    return r;
}

void pace_rows()
{
    std::string got;
    bool ok = true;
    for (const int us : {31, 32, 33, 34, 35, 48, 64}) {
        Rig rig;
        rig.nine();
        const Result r = paced_read(rig, us);
        if (us <= 32)  // the measured 6128 loses 3 bytes at 32; ideal cells lose none
            ok = ok && is(r, {0x40, 0x80, 0, 0, 0, 1, 2}) && r.data.size() == 512;
        else if (us <= 34)
            ok = ok && is(r, {0x40, 0x20, 0x20, 0, 0, 1, 2}) && r.data.size() < 512 &&
                 r.data.size() > 256;
        else
            ok = ok && is(r, {0x40, 0x10, 0, 0, 0, 1, 2}) && r.data.size() < 512;
        got += std::to_string(us) + ": " + std::to_string(r.data.size()) + " " + show(r) + " / ";
    }
    check("F7C-OVR-02", "a byte every 31..32 us: all; 33, 34: bytes lost, data error, no overrun; "
          "35, 48, 64: overrun (6128 P49)", ok, got);
}

void long_format_rows()
{
    {
        Rig rig;
        rig.host.send({0x4D, 0, 2, 10, 0x52, 0xE5});
        // The turn the format starts at: the first index after the head load.
        const Clock index = (rig.host.now / kTurn + 1) * kTurn;
        const Result r = rig.host.finish(chrn(10));
        const Clock stream = (146 + 10 * 656) * 128;  // 6706 bytes on a 6250-byte turn
        check("F7C-FMT-04", "a FORMAT longer than a turn ends after the last GAP3, past the hole "
              "(6128 P48)",
              is(r, {0, 0, 0, 0, 4, 10, 2}) && r.end >= index + stream &&
                  r.end < index + stream + 1000,
              show(r) + std::to_string(r.end - index));
    }
    {
        Rig rig;
        SectorSpec s = sector(5, 0x5A, 3);
        s.c = 7;
        s.h = 1;
        rig.bus.track(0, 0) = Track::of({s});
        rig.host.run({0x4A, 0});
        rig.host.send({0x0F, 0, 9});  // no track there
        rig.host.wait(20'000'000);
        rig.host.sense();
        const Result r = rig.host.run({0x4A, 0x04});
        check("F7C-RID-03", "no ID: 44 01 00, C = PCN, H and N as last read (6128 P48), R = 01 "
              "(KT fdc_gen)", is(r, {0x44, 0x01, 0, 9, 1, 1, 3}), show(r));
    }
}

void state_rows()
{
    {
        struct Scenario {
            const char* name;
            std::vector<Step> steps;
            int cylinder = 0;
        };
        const Scenario cases[] = {
            {"read", {{read_cmd(1, 3)}}},
            {"write", {{read_cmd(2, 3, 0x45), pattern(1024)}}},
            {"format, read id", {{{0x4D, 0, 1, 5, 0x20, 0xF6}, chrn(5, 1)}, {{0x4A, 0}}}},
            {"scan equal", {{read_cmd(1, 3, 0x51), {9}}}},
            {"scan low", {{read_cmd(1, 2, 0x59), {0}}}},
            {"read track", {{read_cmd(1, 3, 0x42)}}},
            {"seek two", {{{0x0F, 0, 9}}, {{0x0F, 5, 3}, {}, SIZE_MAX, SIZE_MAX, 2'000'000}}},
            {"recalibrate fails", {{{0x07, 2}, {}, SIZE_MAX, SIZE_MAX, 12'000'000}}},
            {"sense, idle, sense", {{{0x08}, {}, SIZE_MAX, SIZE_MAX, 100'000}, {{0x08}}, {{0x08}}}},
            {"last byte left", {{read_cmd(1, 3), {}, 511}}},
            {"read id, no track", {{read_cmd(1, 1, 0x46, 0, 1, 2, 6)}, {{0x4A, 0x04}}}},
            {"fm", {{read_cmd(1, 1, 0x06, 0, 0, 0, 3)}}},
            {"seek, then read", {{{0x0F, 0, 0}}, {read_cmd(1, 1)}, {{0x04, 0}}}},
            {"recalibrate", {{{0x07, 0}}}, 4},
            {"skip deleted", {{read_cmd(1, 3, 0x66, 0, 0, 2, 2)}}},
            {"deleted stops", {{read_cmd(1, 3, 0x46, 0, 0, 2, 2)}}},
            {"bad crc", {{read_cmd(3, 3, 0x46, 0, 0, 2, 2)}}},
            {"head 1", {{read_cmd(1, 1, 0x46, 0, 1, 2, 6)}, {{0x4A, 0x06}}}},
            {"read overrun", {{read_cmd(1, 1), {}, 10}}},
            {"write overrun", {{read_cmd(2, 3, 0x45), pattern(1024), 10}}},
            {"write n=0", {{read_cmd(4, 4, 0x45, 0, 0, 0, 2, 0x40), pattern(64)},
                           {read_cmd(4, 4, 0x46, 0, 0, 0, 2)}}},
            {"tc", {{read_cmd(1, 3), {}, SIZE_MAX, 100}}},
            {"write, tc", {{read_cmd(2, 3, 0x45), pattern(1024), SIZE_MAX, 512}}},
            {"scan, tc", {{read_cmd(1, 3, 0x51), {9}, SIZE_MAX, 100}}},
            {"not ready", {{read_cmd(1, 1, 0x46, 0, 0, 2, 1)}}},
            {"dma mode", {{{0x03, 0x1F, 0x02}}, {read_cmd(1, 1)}}},
            {"version, invalid", {{{0x10}}, {{0x1F}}}},
            {"read while seeking", {{{0x0F, 0, 9}}, {read_cmd(1, 3)}}},
        };
        std::string bad;
        for (const Scenario& c : cases) {
            const std::string a = transcript(c.steps, false, c.cylinder);
            const std::string b = transcript(c.steps, true, c.cylinder);
            if (a != b || a.size() < 20)
                bad += std::string(c.name) + " ";
        }
        check("F7C-ST-01", "save and load before every poll: the run continues the same", bad.empty(),
              bad);
    }
    // A state taken in the middle of a data field.
    Rig rig;
    rig.nine();
    rig.host.send(read_cmd(1, 9));
    partial(rig.host, 50);
    std::uint8_t good[Controller::kStateSize];
    rig.fdc.save(good);
    {
        // Offsets of the saved layout: header 8, eight times, then the fields.
        struct Bad {
            std::size_t at;
            std::uint8_t value;
        };
        const Bad bad[] = {{0, 'X'},   {4, 2},    {6, 1},     {74, 0xFF}, {79, 1},    {83, 2},
                           {86, 4},    {87, 11},  {97, 10},   {98, 10},   {106, 8},   {107, 8},
                           {109, 2},   {110, 16}, {111, 16},  {112, 128}, {113, 2},   {114, 4},
                           {115, 2},   {130, 4},  {131, 2},   {132, 2},   {133, 2},   {134, 2},
                           {135, 2},   {136, 2},  {137, 2},   {139, 2},   {140, 3},   {141, 16},
                           {142, 16},  {143, 5},  {152, 3},   {153, 2},   {155, 2},   {158, 2},
                           {220, 0x7F}, {221, 2},
                           {229, 0x7F},
                           {250, 1},   {23, 0xFF}};
        std::string accepted;
        Bus bus;
        Controller other(bus);
        std::uint8_t before[Controller::kStateSize], after[Controller::kStateSize];
        other.save(before);
        for (const Bad& b : bad) {
            std::uint8_t copy[Controller::kStateSize];
            std::memcpy(copy, good, sizeof copy);
            copy[b.at] = b.value;
            if (other.load(copy, sizeof copy))
                accepted += std::to_string(b.at) + " ";
        }
        if (other.load(good, sizeof good - 1) || other.load(nullptr, sizeof good))
            accepted += "size ";
        other.save(after);
        const bool untouched = std::memcmp(before, after, sizeof before) == 0;
        check("F7C-ST-02", "a bad header, enum, count or time: load fails, the chip is unchanged",
              accepted.empty() && untouched && other.load(good, sizeof good), accepted);
    }
    {
        const auto put = [](std::uint8_t* state, std::size_t at, Clock value) {
            for (int k = 0; k < 8; ++k)
                state[at + k] = static_cast<std::uint8_t>(value >> (8 * k));
        };
        // Layout: 8 now, 16 rqm, 24 exec, 32 deadline, 40 unload, 48 poll,
        // 56 search end, 64 position, 87 step, 120 R searched for, 133 offered.
        constexpr Clock kTwoWaits = Clock{1} << 25, kLate = Clock{1} << 35;
        std::uint8_t copy[Controller::kStateSize];
        std::memcpy(copy, good, sizeof copy);
        Clock now = 0;
        for (int k = 0; k < 8; ++k)
            now |= Clock{good[8 + k]} << (8 * k);
        put(copy, 56, now + kTwoWaits + 1);
        Controller other(rig.bus);
        const bool refused = !other.load(copy, sizeof copy);
        put(copy, 56, now + kTwoWaits);
        const bool taken = other.load(copy, sizeof copy);
        // A search from a position long past, for a sector that is not there.
        put(copy, 8, kLate);
        put(copy, 24, kLate);
        put(copy, 32, kNever);
        put(copy, 40, kNever);
        put(copy, 56, kLate + 1'600'000);
        put(copy, 64, 0);
        copy[87] = 2;  // an ID field has gone by
        copy[120] = 0x77;
        copy[133] = 0;
        const bool late = other.load(copy, sizeof copy);
        const std::uint64_t before = rig.bus.calls;
        other.run_until(kLate);
        const std::uint64_t cost = rig.bus.calls - before;
        check("F7C-ST-05", "a search end over two waits ahead is refused; a past position is cheap",
              refused && taken && late && cost < 100, std::to_string(cost));
    }
    {
        Bus bus;
        Controller idle(bus);
        std::uint8_t state[Controller::kStateSize];
        idle.save(state);
        const auto put = [&state](std::size_t at, Clock value) {
            for (int k = 0; k < 8; ++k)
                state[at + k] = static_cast<std::uint8_t>(value >> (8 * k));
        };
        Controller other(bus);
        put(8, upd765::kTimeLimit + 1);
        const bool refused = !other.load(state, sizeof state);
        put(8, upd765::kTimeLimit);
        const bool taken = other.load(state, sizeof state);
        check("F7C-ST-06", "a state whose time is past the time limit is refused", refused && taken,
              std::to_string(refused) + " " + std::to_string(taken));
    }
    {
        // The layout ends at byte 213 where the chip offers or takes a byte; an
        // earlier writer of it saved zeros from there on.
        std::string bad;
        for (const bool writing : {false, true}) {
            Rig old;
            old.nine();
            old.host.send(read_cmd(1, 1, writing ? 0x45 : 0x46));
            const Result head = partial(old.host, 100, {7});
            old.host.wait_rqm();  // a byte is on offer, or wanted
            std::uint8_t state[Controller::kStateSize];
            old.fdc.save(state);
            std::memset(state + 213, 0, sizeof state - 213);
            Controller loaded(old.bus);
            if (!loaded.load(state, sizeof state)) {
                bad += "load ";
                continue;
            }
            old.host.fdc = &loaded;
            const Result tail = old.host.finish({7});
            const std::size_t moved = head.data.size() + tail.data.size();
            if (!is(tail, {0x40, 0x80, 0, 0, 0, 1, 2}) || moved != (writing ? 0u : 512u))
                bad += show(tail) + std::to_string(moved) + " ";
        }
        check("F7C-ST-07", "a state whose spare bytes are zero while a byte is on offer or wanted "
              "loads and the command goes on to its end", bad.empty(), bad);
    }
    {
        std::uint32_t seed = 12345;
        const auto next = [&seed] {
            seed = seed * 1103515245u + 12345u;
            return seed >> 16;
        };
        Bus bus;
        bus.units[0].cylinder = 0;
        std::vector<SectorSpec> s;
        for (int r = 1; r <= 9; ++r)
            s.push_back(sector(r));
        bus.track(0, 0) = Track::of(s);
        std::uint64_t accepted = 0, worst = 0;
        for (int i = 0; i < 20000; ++i) {
            std::uint8_t state[Controller::kStateSize];
            std::memcpy(state, good, sizeof state);
            const unsigned changes = 1 + next() % 8;
            for (unsigned k = 0; k < changes; ++k)
                state[8 + next() % 214] = static_cast<std::uint8_t>(next());
            Controller fdc(bus);
            if (!fdc.load(state, sizeof state))
                continue;
            ++accepted;
            Clock now = 0;
            std::uint8_t probe[Controller::kStateSize];
            fdc.save(probe);
            for (int k = 0; k < 8; ++k)
                now |= Clock{probe[8 + k]} << (8 * k);
            const std::uint64_t before = bus.calls;
            for (int call = 0; call < 50; ++call) {
                now += next() % 512;
                switch (next() % 7) {
                case 0: fdc.read_status(now); break;
                case 1: fdc.read_data(now); break;
                case 2: fdc.write_data(static_cast<std::uint8_t>(next()), now); break;
                case 3: fdc.terminal_count(now); break;
                case 4: fdc.dma_read(now); break;
                case 5: fdc.dma_write(static_cast<std::uint8_t>(next()), now); break;
                default: fdc.run_until(now); break;
                }
            }
            worst = std::max(worst, bus.calls - before);
        }
        check("F7C-ST-03", "20,000 changed states, 50 calls each: no crash, bounded work",
              accepted > 1000 && worst < 2'000'000,
              std::to_string(accepted) + " accepted, worst " + std::to_string(worst));
    }
}

// --- A bus that breaks its contract ---------------------------------------

class BadBus final : public upd765::DriveBus {
public:
    int mode = 0;
    upd765::DriveLines lines(unsigned, Clock) override
    {
        upd765::DriveLines l;
        l.ready = true;
        return l;
    }
    void step(unsigned, bool, Clock) override {}
    void head_load(unsigned, bool, Clock) override {}
    Clock next_index(unsigned, Clock after) override { return mode == 0 ? after : kNever; }
    bool next_mark(unsigned, unsigned, upd765::Encoding, Clock from, Clock until,
                   upd765::Mark& out) override
    {
        if (mode == 0)
            out = {from - 1, from, 0xFE};  // before `from`
        else if (mode == 1)
            out = {from, kNever, 0xFE};
        else
            out = {from, from, until == 0 ? std::uint8_t{0} : std::uint8_t{0xFE}};
        return true;
    }
    upd765::Cell read(unsigned, unsigned, upd765::Encoding, Clock at) override
    {
        return {at, mode == 1 ? kNever : at, 0};
    }
    upd765::Cell write(unsigned, unsigned, upd765::Encoding, Clock at, std::uint8_t,
                       upd765::Write) override
    {
        return {at, mode == 1 ? kNever : at, 0};
    }
};

void bus_rows()
{
    std::string bad;
    const Bytes commands[] = {{0x4A, 0}, read_cmd(1, 2), read_cmd(1, 2, 0x45), {0x4D, 0, 2, 2, 9, 0},
                              read_cmd(1, 2, 0x42), {0x0F, 0, 4}};
    for (int mode = 0; mode < 3; ++mode) {
        for (const Bytes& c : commands) {
            BadBus bus;
            bus.mode = mode;
            Controller fdc(bus);
            Host h(fdc);
            h.specify();
            h.send(c);
            fdc.run_until(h.now + Clock{100'000'000});
            if (fdc.view().phase == Phase::Execution)
                bad += std::to_string(mode) + ":" + std::to_string(c[0]) + " ";
        }
    }
    check("F7C-BUS-01", "end = start, kNever, marks before `from`: every command ends", bad.empty(),
          bad);
}

// Ends of a command and the data register in DMA mode.
void carried_rows()
{
    {
        // SEK-11 again with ND = 0: the pin is the same in DMA mode.
        Rig rig;
        rig.host.send({0x03, 0xA1, 0x02});
        rig.bus.units[1].ready = true;
        rig.nine(9, 0, 2);
        rig.host.wait(10000);
        rig.host.sense();
        rig.host.sense();
        rig.host.send({0x0F, 1, 29});
        rig.host.send({0x0F, 0, 29});
        rig.host.wait(88'000);  // two pulses each
        const Clock from = rig.host.now;
        rig.host.send(read_cmd(1, 9, 0x46, 2));
        Bytes msr;
        const Bytes data = dma_read(rig.host, SIZE_MAX, msr);
        const Result r = rig.host.finish();
        int during = 0;
        for (const auto& s : rig.bus.steps)
            during += s.first > from && s.first < r.end;
        rig.host.wait(40 * 49152);
        const Bytes one = rig.host.sense();
        const Bytes two = rig.host.sense();
        check("F7C-SEK-14", "a READ in DMA mode during two seeks holds their pulses too (NEC87 5-5)",
              is(r, {0x40, 0x80, 0, 2, 0, 9, 2}) && data.size() == 4608 && during == 0 &&
                  one == Bytes{0x20, 29} && two == Bytes{0x21, 29},
              show(r) + std::to_string(data.size()) + " " + std::to_string(during) + " " + hex(one) +
                  hex(two));
    }
    {
        // One sector: its ID's CRC ends 168 bytes after the index; a WRITE's
        // last byte (the first of GAP3) ends 530 bytes after the gap 2 that
        // follows it. Cells are 128 clocks. The result comes 360 later.
        Bytes got;
        for (const bool write : {false, true}) {
            Rig rig;
            rig.bus.track(0, 0) = Track::of({sector(1)});
            rig.host.send(write ? read_cmd(1, 1, 0x45) : Bytes{0x4A, 0x00});
            const Clock id_end = 168 * 128;
            const Clock end = write ? (168 + 22 + 531) * 128 : id_end;
            for (long i = 0; i < 2'000'000 && rig.host.now < end; ++i) {
                if ((rig.host.status() & 0xE0) == 0xA0)
                    rig.fdc.write_data(0x33, rig.host.now);
                rig.host.idle();
            }
            got.push_back(rig.fdc.read_status(end + 359));
            got.push_back(rig.fdc.read_status(end + 360));
        }
        check("F7C-END-01", "READ ID and WRITE DATA: the result comes 360 clocks after the end (HC)",
              got == Bytes{0x50, 0xD0, 0x50, 0xD0}, hex(got));
    }
    {
        Rig rig(false);
        rig.host.send({0x03, 0x1F, 0x02});
        rig.nine();
        rig.host.send(read_cmd(1, 1));
        for (long i = 0; i < 100'000 && !rig.fdc.dma_request(); ++i) {
            rig.host.idle();
            rig.fdc.run_until(rig.host.now);
        }
        const bool offered = rig.fdc.dma_request();
        rig.fdc.write_data(0x00, rig.host.now);
        const bool still = rig.fdc.dma_request();
        check("F7C-DMA-04", "in DMA mode a write of the data register does not serve a byte on offer",
              offered && still);
    }
}

}  // namespace

int main()
{
    reset_rows();
    decode_rows();
    interrupt_rows();
    seek_rows();
    drive_status_rows();
    read_rows();
    overrun_rows();
    write_rows();
    size_zero_write_rows();
    track_and_id_rows();
    format_rows();
    scan_rows();
    dma_and_interrupt_rows();
    terminal_count_rows();
    clock_rows();
    pin_rows();
    time_rows();
    handshake_rows();
    stepping_rows();
    pace_rows();
    long_format_rows();
    state_rows();
    bus_rows();
    carried_rows();
    return t765::summary();
}
