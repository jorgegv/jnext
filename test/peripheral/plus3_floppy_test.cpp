// The +3 floppy interface in the emulator (GH #657): the ports and their NextREG gates, the motor,
// the resets, the bus speed, timing, saved states, the disk files and the bug report. Plan:
// doc/testing/FLOPPY-TEST-PLAN-DESIGN.md, rows K3F-*. A real Emulator, disks made by code; the
// controller and drives themselves are tested by the src/upd765 suites.
//
// Time is the 28 MHz master clock, advanced by hand (Clock::tick) where no CPU runs.

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <memory>
#include <random>
#include <string>
#include <system_error>
#include <vector>
#include <zlib.h>

#include "core/clock.h"
#include "memory/contention.h"
#include "core/emulator.h"
#include "core/log.h"
#include "core/program_archive.h"
#include "core/saveable.h"
#include "debug/debugger.h"
#include "platform/bug_report.h"
#include "platform/emulator_boot.h"
#include "platform/floppy_exit.h"
#include "save/zip_archive.h"
#include "upd765/test/make_disk.h"
#include "../row_id.h"

namespace fs = std::filesystem;
using Bytes = std::vector<uint8_t>;

namespace {

int g_pass = 0, g_fail = 0;

void check(const char* id, const char* desc, bool cond, const std::string& detail = {})
{
    report_row_id(id);
    if (cond) {
        ++g_pass;
    } else {
        ++g_fail;
        std::printf("  FAIL %s: %s", id, desc);
        if (!detail.empty()) std::printf(" [%s]", detail.c_str());
        std::printf("\n");
    }
}

std::string hex(uint64_t v)
{
    char b[32];
    std::snprintf(b, sizeof b, "0x%llX", static_cast<unsigned long long>(v));
    return b;
}

constexpr uint64_t kSecond = 28000000;

// ── Files ───────────────────────────────────────────────────────────────────

fs::path g_dir;

std::string file_at(const std::string& name) { return (g_dir / fs::u8path(name)).u8string(); }

void put_file(const std::string& path, const Bytes& b)
{
    std::ofstream f(fs::u8path(path), std::ios::binary | std::ios::trunc);
    f.write(reinterpret_cast<const char*>(b.data()), static_cast<std::streamsize>(b.size()));
}

Bytes get_file(const std::string& path)
{
    std::ifstream f(fs::u8path(path), std::ios::binary);
    return Bytes((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}

// Forty cylinders, one side, nine sectors of 512 bytes; sector r of cylinder c is filled with
// c * 16 + r.
Bytes disk_image()
{
    std::vector<make_disk::Track> tracks;
    for (unsigned c = 0; c < 40; ++c) tracks.push_back(make_disk::uniform(c, 0));
    return make_disk::dsk(40, 1, tracks);
}

std::string new_disk(const std::string& name)
{
    const std::string p = file_at(name);
    put_file(p, disk_image());
    return p;
}

// ── The machine ─────────────────────────────────────────────────────────────

struct Machine {
    std::unique_ptr<Emulator> emu;
    bool ok = false;

    explicit Machine(EmulatorConfig cfg)
    {
        emu = std::make_unique<Emulator>();
        ok = emu->init(cfg);
    }

    void nr(uint8_t reg, uint8_t v)
    {
        emu->port().out(0x243B, reg);
        emu->port().out(0x253B, v);
    }
    uint8_t nr_read(uint8_t reg)
    {
        emu->port().out(0x243B, reg);
        return emu->port().in(0x253B);
    }
    uint8_t in(uint16_t port) { return emu->port().in(port); }
    void out(uint16_t port, uint8_t v) { emu->port().out(port, v); }
    void tick(uint64_t cycles) { emu->clock().tick(static_cast<int>(cycles)); }
    uint8_t msr() { return in(0x2FFD); }
    Plus3Floppy* floppy() { return emu->floppy(); }

    void bus_on()
    {
        nr(0x81, 0x08);
        nr(0x80, 0x80);
    }
    void motor_on()
    {
        out(0x1FFD, 0x08);
        tick(3 * kSecond);
    }
    bool wait_rqm()
    {
        for (int i = 0; i < 4000000; ++i) {
            if (msr() & 0x80) return true;
            tick(56);
        }
        return false;
    }
    void command(const Bytes& bytes)
    {
        for (const uint8_t b : bytes) {
            if (!wait_rqm()) return;
            out(0x3FFD, b);
            tick(200);
        }
    }
    // The bytes of the execution phase, at most `max`.
    Bytes exec_read(std::size_t max = 100000)
    {
        Bytes got;
        while (got.size() < max && wait_rqm() && (msr() & 0x20)) got.push_back(in(0x3FFD));
        return got;
    }
    void exec_write(const Bytes& data)
    {
        std::size_t i = 0;
        while (wait_rqm() && (msr() & 0x20)) out(0x3FFD, i < data.size() ? data[i++] : 0);
    }
    Bytes result()
    {
        Bytes got;
        while (got.size() < 16 && wait_rqm() && (msr() & 0xF0) == 0xD0) got.push_back(in(0x3FFD));
        // CB stays for a few microseconds after the last byte: the program does something else.
        tick(1000);
        return got;
    }
    // SPECIFY with ND set (programmed I/O), as the +3 does.
    void specify() { command({0x03, 0xDF, 0x03}); }
    void start_read(uint8_t r) { command({0x46, 0, 0, 0, r, 2, r, 0x2A, 0xFF}); }
    Bytes read_sector(uint8_t r)
    {
        start_read(r);
        const Bytes data = exec_read();
        result();
        return data;
    }
    void write_sector(uint8_t r, const Bytes& data)
    {
        command({0x45, 0, 0, 0, r, 2, r, 0x2A, 0xFF});
        exec_write(data);
        result();
    }
    uint8_t st3(uint8_t unit)
    {
        command({0x04, unit});
        const Bytes r = result();
        return r.empty() ? 0 : r[0];
    }

    // A CPU that does nothing, so that run_frame() can pass without the ROM's help.
    void idle_cpu(const Bytes& code = {0xF3, 0x18, 0xFE})
    {
        for (std::size_t i = 0; i < code.size(); ++i)
            emu->mmu().write(static_cast<uint16_t>(0x8000 + i), code[i]);
        Z80Registers r = emu->cpu().get_registers();
        r.PC = 0x8000;
        r.SP = 0xBFF0;
        r.IFF1 = r.IFF2 = 0;
        r.halted = false;
        emu->cpu().set_registers(r);
    }
};

EmulatorConfig config(Board board = Board::Issue5, bool attached = true,
                      MachineType type = MachineType::ZXN_ISSUE2)
{
    EmulatorConfig c;
    c.type = type;
    c.board = board;
    c.floppy_attached = attached;
    c.rewind_buffer_frames = 0;
    return c;
}

// Attached, bus on, motor running, `disk` in drive A, SPECIFY done.
std::unique_ptr<Machine> ready_machine(const std::string& disk, EmulatorConfig cfg = config())
{
    cfg.floppy_disk[0] = disk;
    auto m = std::make_unique<Machine>(cfg);
    m->bus_on();
    m->motor_on();
    m->specify();
    return m;
}

// The invalid command gives one result byte, 80h: a byte waiting in the data register.
void leave_a_result(Machine& m) { m.command({0x00}); }

bool in_command_phase(Machine& m)
{
    return m.floppy()->view().phase == upd765::Controller::View::Phase::Command;
}

// Half a command, so that a reset of the controller shows.
void half_command(Machine& m)
{
    m.bus_on();
    m.command({0x46});
}

int log_lines(const std::string& needle)
{
    int n = 0;
    for (const std::string& l : Log::tail())
        if (l.find(needle) != std::string::npos) ++n;
    return n;
}

// ── BUS: the ports and their gates (zxnext.vhd:1681-1695, 2593-2602) ─────────

void test_bus()
{
    Machine m(config());
    m.bus_on();
    const uint8_t on = m.in(0x2FFD);
    check("K3F-BUS-01", "issue 5, attached, NR 81=08 and 80=80: IN 2FFD is the main status 80",
          m.ok && on == 0x80, hex(on));

    m.nr(0x81, 0x00);
    const uint8_t no81 = m.in(0x2FFD);
    check("K3F-BUS-02", "NR 81 bit 3 clear: IN 2FFD is FF (zxnext.vhd:1694)", no81 == 0xFF, hex(no81));

    m.nr(0x81, 0x08);
    m.nr(0x80, 0x00);
    const uint8_t no80 = m.in(0x2FFD);
    m.out(0x3FFD, 0x46);
    check("K3F-BUS-03", "bus off: IN 2FFD is FF and no byte reaches the controller (top5:2152)",
          no80 == 0xFF && !in_command_phase(m), hex(no80));

    Machine d(config());
    d.bus_on();
    leave_a_result(d);
    d.wait_rqm();
    d.nr(0x80, 0xA0);
    const uint8_t blocked = d.in(0x3FFD);
    d.nr(0x80, 0x80);
    d.tick(2000);
    check("K3F-BUS-04", "NR 80 bit 5: IN 3FFD is FF and the waiting byte is consumed (:1872)",
          blocked == 0xFF && d.floppy()->view().phase == upd765::Controller::View::Phase::Idle,
          hex(blocked));

    Machine i2(config(Board::Issue2));
    Machine i4(config(Board::Issue4));
    i2.bus_on();
    i4.bus_on();
    check("K3F-BUS-05", "issues 2 and 4 have no floppy signals (zxnext.vhd:1681): no interface, FF",
          !i2.floppy() && !i4.floppy() && i2.in(0x2FFD) == 0xFF && i4.in(0x2FFD) == 0xFF);

    Machine e(config());
    e.bus_on();
    const uint8_t s1 = e.in(0x2001);
    const uint8_t s2 = e.in(0x2FF1);
    const uint8_t other = e.in(0x2FFF);
    leave_a_result(e);
    e.wait_rqm();
    const uint8_t data = e.in(0x3F01);
    check("K3F-BUS-06", "decoded by A15:12 and A1:0 only: 2001 and 2FF1 status, 3F01 data, 2FFF not",
          s1 == 0x80 && s2 == 0x80 && data == 0x80 && other != 0x80,
          hex(s1) + " " + hex(s2) + " " + hex(data) + " " + hex(other));

    Machine f(config());
    f.bus_on();
    f.out(0x2FFD, 0x46);
    check("K3F-BUS-07", "OUT 2FFD is no write strobe (zxnext.vhd:1695)", !in_command_phase(f));

    Machine g(config());
    g.bus_on();
    g.nr(0x08, 0x00);   // DACs off, Soundrive mode 2 port decode on
    g.out(0x3FF9, 0x46);
    const bool taken = in_command_phase(g);
    g.nr(0x84, static_cast<uint8_t>(g.nr_read(0x84) & ~0x04));
    g.out(0x3FF9, 0x46);
    check("K3F-BUS-08", "OUT 3FF9 is Soundrive's while its mode 2 decode is on (:2708), else strobes",
          !taken && in_command_phase(g), taken ? "strobed with Soundrive on" : "no strobe with it off");

    Machine t(config());
    t.bus_on();
    t.nr(0xD8, 0x01);
    const uint8_t trapped = t.in(0x2FFD);
    const uint8_t cause = t.nr_read(0xDA);
    check("K3F-BUS-09", "I/O trap on too: the controller's byte, and the trap's cause 01 (:3835)",
          trapped == 0x80 && (cause & 0x03) == 0x01, hex(trapped) + " cause " + hex(cause));

    Machine n(config(Board::Issue5, false));
    n.bus_on();
    const uint8_t s = n.in(0x2FFD);
    const uint8_t v = n.in(0x3FFD);
    check("K3F-BUS-10", "not attached, every bit on: FF", !n.floppy() && s == 0xFF && v == 0xFF,
          hex(s) + " " + hex(v));
}

// ── MOT: the motor latch (zxnext.vhd:3744-3761) ──────────────────────────────

void test_motor()
{
    Machine m(config());
    m.bus_on();
    m.out(0x1FFD, 0x08);
    const bool on = m.floppy()->motor();
    m.out(0x1FFD, 0x00);
    const bool off = m.floppy()->motor();
    m.nr(0x81, 0x00);
    m.out(0x1FFD, 0x08);
    check("K3F-MOT-01", "OUT 1FFD bit 3 sets and clears the motor, only with NR 81 bit 3 (:3751)",
          on && !off && !m.floppy()->motor());

    Machine a(config());
    a.bus_on();
    a.out(0x7FFD, 0x20);   // paging locked
    a.out(0x1FFD, 0x08);
    const bool locked = a.floppy()->motor();
    Machine b(config());
    b.bus_on();
    b.nr(0x82, static_cast<uint8_t>(b.nr_read(0x82) & ~0x08));   // no +3 paging port
    b.out(0x1FFD, 0x08);
    check("K3F-MOT-02", "the latch takes bit 3 with paging locked and with NR 82 bit 3 clear (:3757)",
          locked && b.floppy()->motor());

    Machine c(config());
    c.bus_on();
    c.out(0x1FFD, 0x08);
    c.nr(0x81, 0x00);
    const bool cleared = !c.floppy()->motor();
    c.nr(0x81, 0x08);
    check("K3F-MOT-03", "NR 81 bit 3 off clears the latch, and it stays off when set again (:3751)",
          cleared && !c.floppy()->motor());

    Machine d(config());
    d.bus_on();
    d.out(0x1FFD, 0x08);
    d.nr(0x80, 0x00);
    const bool stopped = !d.floppy()->motor();
    d.nr(0x80, 0x80);
    check("K3F-MOT-04", "bus off stops the drive motor; the latch is kept (top5:2152)",
          stopped && d.floppy()->motor());

    Machine e(config());
    e.bus_on();
    e.out(0x1FFD, 0x08);
    e.emu->soft_reset();
    e.bus_on();
    check("K3F-MOT-05", "a soft reset clears the latch (zxnext.vhd:3748)", !e.floppy()->motor());

    Machine f(config());
    f.emu->multiface().set_enabled(true);
    f.emu->multiface().set_mode(0x00);   // MF+3
    f.emu->multiface().button_press();
    f.bus_on();
    f.out(0x7FFD, 0x20);                 // the paging register will not take bit 3
    f.out(0x1FFD, 0x08);
    const uint8_t back = f.in(0x113F);
    check("K3F-MOT-06", "the MF+3 readback of 1FFD shows the motor latch (zxnext.vhd:4312)",
          (back & 0x08) == 0x08 && (f.emu->mmu().port_1ffd() & 0x08) == 0, hex(back));
}

// ── RST: the bus RESET pin (zxnext_top_issue5.vhd:875-882) ───────────────────

void test_reset()
{
    Machine on(config());        // bus on before and after (bit 3 copied into bit 7)
    on.nr(0x81, 0x08);
    on.nr(0x80, 0x88);
    on.command({0x46});
    on.emu->soft_reset();
    const bool reset_on = !in_command_phase(on);

    Machine late(config());      // on only after the reset
    half_command(late);
    late.nr(0x80, 0x08);
    late.emu->soft_reset();
    const bool reset_late = !in_command_phase(late);

    Machine before(config());    // on only before it
    half_command(before);
    before.emu->soft_reset();
    const bool reset_before = !in_command_phase(before);

    Machine off(config());       // neither
    half_command(off);
    off.nr(0x80, 0x00);
    off.emu->soft_reset();
    check("K3F-RST-01", "a soft reset resets the controller when the bus is on before or after it",
          reset_on && reset_late && reset_before && in_command_phase(off),
          std::to_string(reset_on) + std::to_string(reset_late) + std::to_string(reset_before) +
              std::to_string(in_command_phase(off)));

    Machine h(config());
    half_command(h);
    h.nr(0x02, 0x80);
    const bool reset = !in_command_phase(h);
    const uint8_t held = h.in(0x2FFD);
    h.out(0x3FFD, 0x46);
    h.nr(0x02, 0x00);
    check("K3F-RST-02", "NR 02 bit 7 holds the controller in reset while it is 1 (top5:882)",
          reset && held == 0xFF && !in_command_phase(h) && h.in(0x2FFD) == 0x80, hex(held));

    const std::string disk = new_disk("hard.dsk");
    auto r = ready_machine(disk);
    r->tick(10 * kSecond);
    r->emu->init(r->emu->config());   // a hard init restarts the clock the drives are timed by
    r->bus_on();
    r->motor_on();
    r->specify();
    const Bytes got = r->read_sector(3);
    check("K3F-RST-03", "after a hard init the disk is still in and reads (the clock was rebased)",
          got.size() == 512 && got[0] == 3, std::to_string(got.size()));
}

// ── SPD: 3.5 MHz while the bus is on (zxnext.vhd:5816-5820) ──────────────────

void test_speed()
{
    Machine m(config());
    m.idle_cpu();
    m.nr(0x07, 0x03);
    m.emu->run_frame();
    const int fast = m.emu->clock().cpu_divisor();
    m.nr(0x80, 0x80);
    m.emu->run_frame();
    const int slow = m.emu->clock().cpu_divisor();
    const uint8_t n7 = m.nr_read(0x07);
    check("K3F-SPD-01", "NR 07=3 then bus on: 3.5 MHz, and NR 07 keeps 3",
          fast == 1 && slow == 8 && (n7 & 0x03) == 0x03,
          std::to_string(fast) + " " + std::to_string(slow) + " " + hex(n7));

    m.nr(0x80, 0x00);
    m.emu->run_frame();
    const int again = m.emu->clock().cpu_divisor();
    // Started at 28 MHz, bus on by NR 80 bit 3 after a soft reset.
    EmulatorConfig quick = config();
    quick.cpu_speed = CpuSpeed::MHZ_28;
    Machine q(quick);
    const int at_start = q.emu->clock().cpu_divisor();
    q.nr(0x80, 0x08);
    q.emu->soft_reset();
    check("K3F-SPD-02", "bus off: 28 MHz again; a soft reset that turns the bus on gives 3.5 MHz",
          again == 1 && at_start == 1 && q.emu->clock().cpu_divisor() == 8,
          std::to_string(again) + " " + std::to_string(at_start) + " " +
              std::to_string(q.emu->clock().cpu_divisor()));

    m.nr(0x80, 0x80);
    m.nr(0x07, 0x02);
    m.emu->run_frame();
    const int held = m.emu->clock().cpu_divisor();
    m.nr(0x80, 0x00);
    m.emu->run_frame();
    check("K3F-SPD-03", "NR 07 written while the bus is on is stored, and used when it goes off",
          held == 8 && m.emu->clock().cpu_divisor() == 2,
          std::to_string(held) + " " + std::to_string(m.emu->clock().cpu_divisor()));

    m.nr(0x07, 0x03);
    m.nr(0x80, 0x80);
    m.emu->run_frame();
    StateWriter measure;
    m.emu->save_state(measure);
    Bytes state(measure.position());
    StateWriter w(state.data(), state.size());
    m.emu->save_state(w);
    Machine o(config());
    StateReader r(state.data(), state.size());
    const bool loaded = o.emu->load_state(r);
    check("K3F-SPD-04", "a state saved with the bus on loads at 3.5 MHz, contention included",
          loaded && o.emu->clock().cpu_divisor() == 8 && o.emu->contention().cpu_speed() == 0,
          std::to_string(o.emu->clock().cpu_divisor()) + " " +
              std::to_string(o.emu->contention().cpu_speed()));

    Machine t(config());
    t.idle_cpu();
    t.nr(0x07, 0x03);
    t.emu->run_frame();
    const int quick_c = t.emu->contention().cpu_speed();
    t.nr(0x80, 0x80);
    t.emu->run_frame();
    check("K3F-SPD-05", "NR 80 bit 7 changes the speed the contention model sees too",
          quick_c == 3 && t.emu->contention().cpu_speed() == 0,
          std::to_string(quick_c) + " " + std::to_string(t.emu->contention().cpu_speed()));
}

// ── TIM: the disk turns in real time ─────────────────────────────────────────

void test_timing(const std::string& disk)
{
    bool all = true;
    std::string periods;
    for (const uint8_t nr05 : {uint8_t{0x00}, uint8_t{0x04}}) {   // 50 and 60 Hz
        auto m = ready_machine(disk);
        m->nr(0x05, nr05);
        m->start_read(1);
        std::vector<uint64_t> at;
        for (int i = 0; i < 5; ++i) {
            for (int k = 0; k < 100000000 && !(m->msr() & 0x80); ++k) m->tick(1);
            at.push_back(m->emu->clock().get());
            m->in(0x3FFD);
        }
        for (std::size_t i = 2; i < at.size(); ++i) {   // the first byte's time is not a period
            all = all && at[i] - at[i - 1] == 896;
            periods += std::to_string(at[i] - at[i - 1]) + " ";
        }
    }
    check("K3F-TIM-01", "a read gives a byte every 896 master cycles (250 kbit/s) at 50 and 60 Hz",
          all, periods);

    // The port is sampled at the I/O cycle of the IN, not when the instruction starts: at 3.5 MHz
    // that is over 40 master cycles into IN A,(C) and under 100.
    bool sample = true;
    std::string seen;
    for (const uint64_t lead : {uint64_t{40}, uint64_t{100}}) {
        auto s = ready_machine(disk);
        s->start_read(1);
        uint64_t last = 0;
        for (int i = 0; i < 3; ++i) {   // the third byte's time is on the 896 grid
            for (int k = 0; k < 100000000 && !(s->msr() & 0x80); ++k) s->tick(1);
            last = s->emu->clock().get();
            s->in(0x3FFD);
        }
        s->idle_cpu({0xED, 0x78});   // in a,(c)
        Z80Registers r = s->emu->cpu().get_registers();
        r.BC = 0x2FFD;
        s->emu->cpu().set_registers(r);
        s->tick(last + 896 - lead - s->emu->clock().get());
        s->emu->execute_single_instruction();
        const uint8_t a = static_cast<uint8_t>(s->emu->cpu().get_registers().AF >> 8);
        sample = sample && ((a & 0x80) != 0) == (lead == 40);
        seen += hex(a) + " ";
    }
    check("K3F-TIM-03", "IN reads the status of the I/O cycle: RQM rising 40 cycles into it is seen, 100 is not",
          sample, seen);

    auto m = ready_machine(disk);
    m->start_read(5);
    m->idle_cpu({0xF3,                          // di
                 0x21, 0x00, 0x90,              // ld hl,0x9000
                 0x01, 0xFD, 0x2F,              // ld bc,0x2FFD
                 0xED, 0x78,                    // 8007: in a,(c)
                 0xF2, 0x07, 0x80,              // jp p,0x8007
                 0xE6, 0x20,                    // and 0x20
                 0x28, 0x08,                    // jr z,done
                 0x06, 0x3F,                    // ld b,0x3F
                 0xED, 0xA2,                    // ini
                 0x06, 0x2F,                    // ld b,0x2F
                 0x18, 0xEF,                    // jr 0x8007
                 0x18, 0xFE});                  // done: jr done
    // The clock was advanced by hand past many frames: run until the CPU has caught up and read.
    for (int f = 0; f < 600 && m->emu->cpu().pc() != 0x8018; ++f) m->emu->run_frame();
    int bad = 0;
    for (int i = 0; i < 512; ++i)
        if (m->emu->mmu().read(static_cast<uint16_t>(0x9000 + i)) != 5) ++bad;
    const Bytes res = m->result();
    check("K3F-TIM-02", "a Z80 loop reads a whole sector: 512 bytes, result 40 80 00",
          bad == 0 && res.size() == 7 && res[0] == 0x40 && res[1] == 0x80 && res[2] == 0x00,
          std::to_string(bad) + " bad bytes, " + std::to_string(res.size()) + " result bytes " +
              (res.size() >= 3 ? hex(res[0]) + " " + hex(res[1]) + " " + hex(res[2]) : ""));
}

// ── STA: the rewind stream and .jns ──────────────────────────────────────────

Bytes state_of(Emulator& emu)
{
    StateWriter measure;
    emu.save_state(measure);
    Bytes state(measure.position());
    StateWriter w(state.data(), state.size());
    emu.save_state(w);
    return state;
}

bool restore(Emulator& emu, const Bytes& state)
{
    StateReader r(state.data(), state.size());
    return emu.load_state(r);
}

std::vector<std::string> zip_names(const std::string& path)
{
    const Bytes b = get_file(path);
    jnext::zip::Reader r;
    std::string why;
    std::vector<std::string> names;
    if (r.open(b.data(), b.size(), why))
        for (const auto& e : r.entries()) names.push_back(e.name);
    return names;
}

bool has_name(const std::vector<std::string>& names, const std::string& n)
{
    for (const auto& s : names)
        if (s == n) return true;
    return false;
}

// Rewrite `from` as `to` with member `name` spoiled: a JSON member cut in half; a blob overwritten,
// with the manifest's CRC-32 of it made to agree (the container refuses one that does not).
void spoil_member(const std::string& from, const std::string& to, const std::string& name)
{
    const Bytes b = get_file(from);
    jnext::zip::Reader r;
    std::string why;
    if (!r.open(b.data(), b.size(), why)) return;
    jnext::zip::Writer w(r.comment());
    const bool blob = name.rfind(".json") == std::string::npos;
    char old_crc[16] = "", new_crc[16] = "";
    for (const auto& e : r.entries()) {
        Bytes data;
        if (e.name != name || !blob || !r.read(e.name, data, why)) continue;
        std::snprintf(old_crc, sizeof old_crc, "%08x", e.crc32);
        std::fill(data.begin(), data.end(), 0xFF);
        std::snprintf(new_crc, sizeof new_crc, "%08x",
                      static_cast<unsigned>(::crc32(0L, data.data(), static_cast<uInt>(data.size()))));
    }
    for (const auto& e : r.entries()) {
        Bytes data;
        if (!r.read(e.name, data, why)) return;
        if (e.name == name) {
            if (blob) std::fill(data.begin(), data.end(), 0xFF);
            else data.resize(data.size() / 2);
        } else if (blob && e.name == "manifest.json") {
            std::string text(data.begin(), data.end());
            const std::size_t at = text.find(old_crc);
            if (at != std::string::npos) text.replace(at, 8, new_crc);
            data.assign(text.begin(), text.end());
        }
        w.add(e.name, data.data(), data.size(), jnext::zip::Method::Deflate, why);
    }
    Bytes out;
    if (w.finish(out, why)) put_file(to, out);
}

std::string warnings_of(Emulator& emu)
{
    std::string all;
    for (const auto& w : emu.last_jns_report().warnings) all += w + "\n";
    return all;
}

void test_state(const std::string& disk)
{
    auto m = ready_machine(disk);
    m->start_read(7);
    const Bytes first = m->exec_read(100);
    const Bytes state = state_of(*m->emu);
    const Bytes a = m->exec_read();
    const Bytes ra = m->result();
    m->nr(0x81, 0x00);   // the floppy signals and the latch off: the restore brings them back
    const bool loaded = restore(*m->emu, state);
    const Bytes b = m->exec_read();
    const Bytes rb = m->result();
    check("K3F-STA-01", "a state restored in the middle of a sector reads on as the unbroken run",
          loaded && first.size() == 100 && a.size() == 412 && a == b && ra == rb,
          std::to_string(a.size()) + " " + std::to_string(b.size()));

    Machine detached(config(Board::Issue5, false));
    Machine empty(config());
    auto full = ready_machine(disk);
    Machine i2(config(Board::Issue2, false));
    Machine i4(config(Board::Issue4, false));
    const std::size_t s0 = state_of(*detached.emu).size();
    const std::size_t s1 = state_of(*empty.emu).size();
    const std::size_t s2 = state_of(*full->emu).size();
    const std::size_t n2 = state_of(*i2.emu).size();
    const std::size_t n4 = state_of(*i4.emu).size();
    // the floppy block and its sentinel
    const std::size_t block = Plus3Floppy::kStateSize + 4;
    check("K3F-STA-02", "the stream grows only with the interface attached, a disk in or not",
          s1 == s0 + block && s2 == s1,
          std::to_string(s0) + " " + std::to_string(s1) + " " + std::to_string(s2));

    Machine l(config(Board::Issue2, false));
    l.emu->multiface().set_enabled(true);
    l.emu->multiface().set_mode(0x00);   // MF+3, whose 1FFD readback shows the latch
    l.emu->multiface().button_press();
    l.nr(0x81, 0x08);
    l.out(0x1FFD, 0x08);
    const Bytes with_latch = state_of(*l.emu);
    l.out(0x1FFD, 0x00);
    const uint8_t cleared = l.in(0x113F);
    restore(*l.emu, with_latch);
    const uint8_t restored = l.in(0x113F);
    check("K3F-STA-03", "issues 2 and 4 carry no floppy block; the latch comes back after a restore",
          // detached, issue 5 differs from them by its second 2 MB of RAM only
          n2 == n4 && s0 == n2 + 2 * 1024 * 1024 && !(cleared & 0x08) && (restored & 0x08),
          std::to_string(n2) + " " + std::to_string(s0) + " " + hex(cleared) + " " + hex(restored));

    // .jns
    const std::string plain = file_at("plain.jns");
    auto u = ready_machine(disk);
    const bool saved = u->emu->save_jns_file(plain);
    Machine u2(config());
    const bool ok = u2.emu->load_jns_file(plain);
    check("K3F-STA-04", ".jns with an unmodified disk: its path and hash, no contents, and it is back",
          saved && ok && has_name(zip_names(plain), "state/fdc.json") &&
              !has_name(zip_names(plain), "mem/floppy_a.bin") && u2.floppy() && u2.floppy()->present(0) &&
              u2.floppy()->medium(0).sha256 == u->floppy()->medium(0).sha256,
          warnings_of(*u2.emu));

    const std::string changed_disk = new_disk("changed.dsk");
    const std::string mod = file_at("modified.jns");
    auto v = ready_machine(changed_disk);
    v->write_sector(2, Bytes(512, 0x5A));
    const bool vsaved = v->emu->save_jns_file(mod);
    Machine v2(config());
    const bool vok = v2.emu->load_jns_file(mod);
    Bytes got;
    // The program's NR 0x81 and NR 0x80 came with the snapshot: the interface answers at once.
    const uint8_t answers = v2.msr();
    if (vok && v2.floppy() && v2.floppy()->present(0)) {
        v2.motor_on();
        v2.specify();
        got = v2.read_sector(2);
    }
    check("K3F-STA-05", ".jns with a changed disk: the changed contents come back, the file is untouched",
          vsaved && vok && answers == 0x80 && has_name(zip_names(mod), "mem/floppy_a.bin") &&
              got == Bytes(512, 0x5A) &&
              get_file(changed_disk) == disk_image(),
          std::to_string(got.size()) + " " + hex(answers) + " " + warnings_of(*v2.emu));

    const std::string gone_disk = new_disk("gone.dsk");
    const std::string gone = file_at("gone.jns");
    ready_machine(gone_disk)->emu->save_jns_file(gone);
    Bytes other = disk_image();
    other.back() ^= 0xFF;
    put_file(gone_disk, other);
    Machine w1(config());
    const bool differs = w1.emu->load_jns_file(gone) && !warnings_of(*w1.emu).empty() &&
                         w1.floppy() && !w1.floppy()->present(0);
    fs::remove(fs::u8path(gone_disk));
    Machine w2(config());
    const bool missing = w2.emu->load_jns_file(gone) && !warnings_of(*w2.emu).empty() &&
                         w2.floppy() && !w2.floppy()->present(0);
    Machine w3(config(Board::Issue2, false));
    const bool other_board = w3.emu->load_jns_file(gone);
    check("K3F-STA-06", "a disk file that is missing or different, or a board 2 machine: a warning",
          differs && missing && other_board,
          std::to_string(differs) + std::to_string(missing) + std::to_string(other_board));

    const std::string bad1 = file_at("bad-fdc.jns");
    const std::string bad2 = file_at("bad-disk.jns");
    spoil_member(mod, bad1, "state/fdc.json");
    spoil_member(mod, bad2, "mem/floppy_a.bin");
    Machine x1(config());
    const bool l1 = x1.emu->load_jns_file(bad1);
    const bool warned1 = !warnings_of(*x1.emu).empty();
    Machine x2(config());
    const bool l2 = x2.emu->load_jns_file(bad2);
    const bool warned2 = !warnings_of(*x2.emu).empty();
    check("K3F-STA-07", "a cut fdc state or a spoiled disk member: it loads with a warning",
          l1 && warned1 && l2 && warned2 && x2.floppy() && !x2.floppy()->present(0),
          std::to_string(l1) + std::to_string(warned1) + std::to_string(l2) + std::to_string(warned2));

    EmulatorConfig rc = config();
    rc.rewind_buffer_frames = 8;
    Machine k(rc);
    k.idle_cpu();
    for (int f = 0; f < 3; ++f) k.emu->run_frame();
    const std::size_t before = k.emu->rewind_buffer() ? k.emu->rewind_buffer()->depth() : 0;
    std::string why;
    k.emu->floppy_insert(0, disk, false, why);
    const std::size_t after_insert = k.emu->rewind_buffer()->depth();
    for (int f = 0; f < 3; ++f) k.emu->run_frame();
    k.emu->floppy_eject(0);
    check("K3F-STA-08", "inserting and ejecting a disk empties the rewind ring",
          before > 0 && after_insert == 0 && k.emu->rewind_buffer()->depth() == 0,
          std::to_string(before) + " " + std::to_string(after_insert) + " " + why);
}

// ── FIL: host files are written only when asked ──────────────────────────────

void test_files()
{
    const std::string disk = new_disk("files.dsk");
    auto m = ready_machine(disk);
    m->write_sector(1, Bytes(512, 0xA7));
    const int warned = log_lines("were not saved");
    const bool exit_ok = floppy_at_exit(*m->emu);
    check("K3F-FIL-01", "written sectors, exit without saving: the file is unchanged, one warning",
          exit_ok && m->floppy()->modified(0) && get_file(disk) == disk_image() &&
              log_lines("were not saved") == warned + 1,
          std::to_string(log_lines("were not saved") - warned));

    std::string why;
    const bool saved = m->emu->floppy_save(0, why);
    const Bytes b = get_file(disk);
    // A DSK: a 256-byte header, then tracks of 256 + 9 * 512 bytes; sector 1 is the first.
    bool bytes_ok = b.size() == 256 + 40 * (256 + 9 * 512) && b[256 + 256] == 0xA7 &&
                    b[256 + 256 + 511] == 0xA7 && b[256 + 256 + 512] == 2;
    EmulatorConfig sc = config();
    sc.floppy_save_on_exit = true;
    const std::string disk2 = new_disk("onexit.dsk");
    auto s = ready_machine(disk2, sc);
    s->write_sector(1, Bytes(512, 0x11));
    const bool at_exit = floppy_at_exit(*s->emu);
    check("K3F-FIL-02", "Save writes the sector where the DSK layout puts it; save on exit writes too",
          saved && bytes_ok && !m->floppy()->modified(0) && at_exit && get_file(disk2)[512] == 0x11,
          why);

    const std::string disk3 = new_disk("norename.dsk");
    auto f = ready_machine(disk3);
    f->write_sector(1, Bytes(512, 0x22));
    for (int n = 0; n < 100; ++n)
        fs::create_directory(fs::u8path(disk3 + ".jnext-part" + std::to_string(n)));
    why.clear();
    const bool failed = !f->emu->floppy_save(0, why);
    check("K3F-FIL-03", "no temporary file can be made: an error, and the old file is whole",
          failed && !why.empty() && get_file(disk3) == disk_image() && f->floppy()->modified(0), why);

    // Save replaces the file instead of rewriting it, so a failed write cannot damage it: another
    // name of the old file still holds the old bytes. (The WebAssembly file system has no hard
    // links; there the row checks the save alone.)
    const std::string disk8 = new_disk("replaced.dsk");
    const std::string other = file_at("replaced.old");
    std::error_code linked;
    fs::create_hard_link(fs::u8path(disk8), fs::u8path(other), linked);
    auto rp = ready_machine(disk8);
    rp->write_sector(1, Bytes(512, 0x33));
    why.clear();
    const bool replaced = rp->emu->floppy_save(0, why);
#ifdef __EMSCRIPTEN__
    const bool old_kept = static_cast<bool>(linked) || get_file(other) == disk_image();
#else
    const bool old_kept = !linked && get_file(other) == disk_image();
#endif
    check("K3F-FIL-08", "Save puts a new file in place of the old one, which is never rewritten",
          replaced && get_file(disk8)[512] == 0x33 && old_kept, why + " " + linked.message());

    const std::string disk4 = new_disk("ro.dsk");
    EmulatorConfig rc = config();
    rc.floppy_readonly[0] = true;
    auto p = ready_machine(disk4, rc);
    const uint8_t st3 = p->st3(0);
    p->write_sector(1, Bytes(512, 0x33));
    check("K3F-FIL-04", "a write protected disk: ST3 bit 6, and it does not change",
          (st3 & 0x40) && !p->floppy()->modified(0) && p->read_sector(1) == Bytes(512, 1), hex(st3));

    Machine two(config());
    const std::string disk5 = new_disk("two.dsk");
    std::string w1, w2;
    const bool a = two.emu->floppy_insert(0, disk5, false, w1);
    const bool b2 = two.emu->floppy_insert(1, disk5, false, w2);
    bool link_refused = true;
    std::error_code ec;
    fs::create_symlink(fs::u8path(disk5), fs::u8path(file_at("two-link.dsk")), ec);
    if (!ec) {   // a host without symbolic links has no second name to refuse
        std::string w3;
        link_refused = !two.emu->floppy_insert(1, file_at("two-link.dsk"), false, w3);
    }
    check("K3F-FIL-05", "one file in one drive only, by its name and by a symbolic link to it",
          a && !b2 && !w2.empty() && link_refused, w1 + w2);

    Machine h(config());
    const std::string odd = new_disk("my disk \xC3\xB1.DSK");
    put_file(file_at("empty.dsk"), {});
    put_file(file_at("big.dsk"), Bytes(16 * 1024 * 1024 + 1, 0));
    std::string w_odd, w_dir, w_empty, w_big;
    const bool l_odd = h.emu->floppy_insert(0, odd, false, w_odd);
    const bool l_dir = h.emu->floppy_insert(0, g_dir.u8string(), false, w_dir);
    const bool l_empty = h.emu->floppy_insert(0, file_at("empty.dsk"), false, w_empty);
    const bool l_big = h.emu->floppy_insert(0, file_at("big.dsk"), false, w_big);
    check("K3F-FIL-06", "a UTF-8 name with spaces loads; a directory, an empty and a huge file do not",
          l_odd && !l_dir && !w_dir.empty() && !l_empty && !w_empty.empty() && !l_big &&
              !w_big.empty() && h.floppy()->present(0),
          w_odd + "|" + w_dir + "|" + w_empty + "|" + w_big);

    const std::string zpath = file_at("disk.zip");
    {
        jnext::zip::Writer zw;
        std::string zwhy;
        const Bytes img = disk_image();
        zw.add("inside.dsk", img.data(), img.size(), jnext::zip::Method::Deflate, zwhy);
        Bytes z;
        if (zw.finish(z, zwhy)) put_file(zpath, z);
    }
    program_archive::ProgramArchive archive;
    std::string zwhy, member, extracted;
    Machine z(config());
    const bool opened = archive.open(zpath, zwhy) && archive.choose(member, zwhy) &&
                        archive.extract_program(member, extracted, zwhy);
    const bool loaded = opened && z.emu->load_dsk(extracted);
    std::string s1, s2;
    const bool refused = loaded && !z.emu->floppy_save(0, s1);
    const bool as = loaded && z.emu->floppy_save_as(0, file_at("from-zip.dsk"), s2);
    const Bytes copy = get_file(file_at("from-zip.dsk"));
    check("K3F-FIL-07", "a disk from a .zip goes in; Save is refused; Save As works",
          loaded && refused && !s1.empty() && as && copy.size() == disk_image().size() && copy[512] == 1,
          zwhy + s1 + s2);
}

// ── LIF: what a disk survives, and what guards its file ──────────────────────

// Motor, SPECIFY and one sector: false when the drive does not answer.
bool reads(Machine& m, uint8_t r, const Bytes& want)
{
    m.bus_on();
    m.motor_on();
    m.specify();
    return m.read_sector(r) == want;
}

void test_survival()
{
    const std::string disk = new_disk("survive.dsk");
    const std::string jns = file_at("survive.jns");
    ready_machine(disk)->emu->save_jns_file(jns);

    // Attached by the .jns alone: the frontend's configuration does not ask for the interface.
    const EmulatorConfig off = config(Board::Issue5, false);
    Machine a(off);
    const bool loaded = a.emu->load_jns_file(jns) && a.floppy();
    if (loaded) {
        a.bus_on();
        a.motor_on();
        a.specify();
        a.write_sector(3, Bytes(512, 0x66));
        a.tick(5 * kSecond);
        emulator_cold_boot(*a.emu, off);
    }
    check("K3F-LIF-01", "an interface a .jns attached stays over a cold boot, its changed disk and all",
          loaded && a.floppy() && a.floppy()->modified(0) && reads(a, 3, Bytes(512, 0x66)));

    if (loaded && a.floppy()) {
        a.emu->floppy_release();
        const int dropped = log_lines("were discarded");
        emulator_cold_boot(*a.emu, off);
        check("K3F-LIF-02", "released (Preferences detaches), a cold boot drops it and logs the changed disk",
              !a.floppy() && log_lines("were discarded") == dropped + 1);
    } else {
        check("K3F-LIF-02", "released (Preferences detaches), a cold boot drops it and logs the changed disk",
              false);
    }

    // A state with no floppy block (recorded without the interface) under a drive in use.
    Machine plain(config(Board::Issue5, false));
    const Bytes bare = state_of(*plain.emu);
    const std::string bare_jns = file_at("bare.jns");
    plain.emu->save_jns_file(bare_jns);
    auto b = ready_machine(disk);
    b->tick(20 * kSecond);
    const bool restored = restore(*b->emu, bare);
    check("K3F-LIF-03", "a rewind-stream state without the interface: the drive still answers",
          restored && reads(*b, 4, Bytes(512, 4)));

    auto c = ready_machine(disk);
    c->tick(20 * kSecond);
    const bool jloaded = c->emu->load_jns_file(bare_jns);
    check("K3F-LIF-04", "a .jns without floppy state loaded in place: the drive still answers",
          jloaded && reads(*c, 4, Bytes(512, 4)), warnings_of(*c->emu));

    auto d = ready_machine(disk);
    d->write_sector(1, Bytes(512, 0x12));
    const int before = log_lines("were discarded");
    d->emu->load_jns_file(jns);
    const int after_load = log_lines("were discarded");
    d->bus_on();
    d->motor_on();
    d->specify();
    d->write_sector(1, Bytes(512, 0x13));
    d->emu->floppy_eject(0);
    check("K3F-LIF-05", "a changed disk replaced by a load, or ejected, is logged once each time",
          after_load == before + 1 && log_lines("were discarded") == before + 2,
          std::to_string(after_load - before) + " " + std::to_string(log_lines("were discarded") - before));

    const std::string other = new_disk("survive-b.dsk");
    const std::string two = file_at("two.jns");
    auto e = ready_machine(disk);
    std::string why;
    e->emu->floppy_insert(1, other, false, why);
    e->emu->floppy_set_write_protect(0, true);
    e->emu->save_jns_file(two);
    Machine f(config());
    const bool both = f.emu->load_jns_file(two) && f.floppy() && f.floppy()->present(1);
    check("K3F-LIF-06", ".jns carries the disk in drive B and drive A's write protection",
          both && f.floppy()->medium(1).path == e->floppy()->medium(1).path &&
              f.floppy()->write_protected(0) && !f.floppy()->write_protected(1),
          warnings_of(*f.emu));
}

void test_guards()
{
    // Somebody else's file under the disk's name.
    const std::string disk = new_disk("guard.dsk");
    EmulatorConfig sc = config();
    sc.floppy_save_on_exit = true;
    auto a = ready_machine(disk, sc);
    a->write_sector(1, Bytes(512, 0x71));
    const Bytes text{'n', 'o', 't', ' ', 'a', ' ', 'd', 'i', 's', 'k'};
    put_file(disk, text);
    std::string why;
    const bool refused = !a->emu->floppy_save(0, why);
    const bool at_exit = floppy_at_exit(*a->emu);
    check("K3F-FIL-09", "a file changed since it was read is not written: Save and exit fail, it is whole",
          refused && !why.empty() && !at_exit && get_file(disk) == text && a->floppy()->modified(0), why);

    fs::remove(fs::u8path(disk));
    const bool recreated = a->emu->floppy_save(0, why);
    a->write_sector(1, Bytes(512, 0x72));
    const bool second = a->emu->floppy_save(0, why);
    check("K3F-FIL-10", "a file that has gone is written again, and a second Save after a Save works",
          recreated && second && get_file(disk)[512] == 0x72, why);

    const std::string ro = new_disk("loadro.dsk");
    EmulatorConfig rc = config();
    rc.floppy_readonly[0] = true;
    Machine b(rc);
    const bool in = b.emu->load_dsk(ro);
    check("K3F-FIL-11", "--load x.dsk honours the write protection asked for drive A",
          in && b.floppy()->write_protected(0));

    const std::string locked = new_disk("locked.dsk");
    auto c = ready_machine(locked);
    c->write_sector(1, Bytes(512, 0x73));
    fs::permissions(fs::u8path(locked), fs::perms::owner_write, fs::perm_options::remove);
    why.clear();
    const bool kept = !c->emu->floppy_save(0, why);
    check("K3F-FIL-12", "a read-only file is not replaced",
          kept && !why.empty() && get_file(locked) == disk_image(), why);
    fs::permissions(fs::u8path(locked), fs::perms::owner_write, fs::perm_options::add);

    const std::string real = new_disk("linked-real.dsk");
    const std::string link = file_at("linked.dsk");
    std::error_code ec;
    fs::create_symlink(fs::u8path(real), fs::u8path(link), ec);
    const bool links = !ec;   // a host without symbolic links has none to keep
    auto d = ready_machine(links ? link : real);
    d->write_sector(1, Bytes(512, 0x74));
    const bool saved = d->emu->floppy_save(0, why);
    check("K3F-FIL-13", "Save through a symbolic link writes the file and keeps the link",
          saved && get_file(real)[512] == 0x74 &&
              (!links || fs::is_symlink(fs::symlink_status(fs::u8path(link), ec))),
          why);

    const std::string mode = new_disk("mode.dsk");
    fs::permissions(fs::u8path(mode), fs::perms::owner_read | fs::perms::owner_write,
                    fs::perm_options::replace, ec);
    const fs::perms had = fs::status(fs::u8path(mode), ec).permissions();
    auto e = ready_machine(mode);
    e->write_sector(1, Bytes(512, 0x75));
    const bool msaved = e->emu->floppy_save(0, why);
    check("K3F-FIL-14", "Save keeps the file's permissions",
          msaved && fs::status(fs::u8path(mode), ec).permissions() == had, why);

    const std::string one = new_disk("first.dsk");
    const std::string two = new_disk("second.dsk");
    auto f = ready_machine(one);
    f->emu->floppy_insert(1, two, false, why);
    why.clear();
    const bool other = !f->emu->floppy_save_as(0, two, why);
    check("K3F-FIL-15", "Save As onto the other drive's file is refused",
          other && !why.empty() && get_file(two) == disk_image(), why);

    const std::string odd = new_disk("odd.dsk");
    auto g = ready_machine(odd);
    g->command({0x4D, 0x00, 0x03, 0x05, 0x74, 0xE5});   // track 0: five sectors of 1024 bytes
    Bytes ids;
    for (uint8_t r = 1; r <= 5; ++r) ids.insert(ids.end(), {0, 0, r, 3});
    g->exec_write(ids);
    g->result();
    const int noted = log_lines("written as an extended DSK");
    const bool gsaved = g->emu->floppy_save(0, why);
    check("K3F-FIL-16", "a disk that no longer fits DSK is written as extended DSK, and the log says so",
          gsaved && get_file(odd)[0] == 'E' && log_lines("written as an extended DSK") == noted + 1, why);
}

// ── REP: the bug report ──────────────────────────────────────────────────────

void test_report()
{
    std::vector<make_disk::Track> tracks;
    for (unsigned c = 0; c < 40; ++c) tracks.push_back(make_disk::uniform(c, 0));
    const std::string mark = "THE-DISK-CONTENTS-MARK";
    tracks[0].sectors[0].data.assign(mark.begin(), mark.end());
    tracks[0].sectors[0].data.resize(512, 0);
    const std::string disk = file_at("report.dsk");
    put_file(disk, make_disk::dsk(40, 1, tracks));
    auto m = ready_machine(disk);
    m->write_sector(2, Bytes(512, 0x44));
    jnext::dbg::Debugger d(*m->emu);
    bug_report::Inputs in;
    in.frontend = "headless";
    bug_report::Outcome out;
    const Bytes zip = bug_report::build(*m->emu, d, in, out);
    jnext::zip::Reader r;
    std::string why, manifest;
    bool leak = false;
    if (out.ok && r.open(zip.data(), zip.size(), why)) {
        r.read_text("manifest.json", manifest, why);
        for (const auto& e : r.entries()) {
            Bytes data;
            r.read(e.name, data, why);
            const std::string s(data.begin(), data.end());
            if (s.find(mark) != std::string::npos || e.name.find(".dsk") != std::string::npos) leak = true;
        }
    }
    const auto has = [&manifest](const std::string& s) { return manifest.find(s) != std::string::npos; };
    check("K3F-REP-01", "the report names the disk, its hash, geometry and state, never its contents",
          out.ok && !leak && has("\"floppy\"") && has("report.dsk") && has(m->floppy()->medium(0).sha256) &&
              has("\"cylinders\": 40") && has("\"modified\": true") && !has(g_dir.u8string()),
          manifest.substr(0, 200) + out.why);
}

// ── PRO: a protected disk in the machine ─────────────────────────────────────

void test_protected()
{
    // The Speedlock layout with its weak sector stored once.
    make_disk::Track t = make_disk::uniform(0, 0);
    t.sectors[1].st1 = t.sectors[1].st2 = 0x20;
    t.sectors[1].data.assign(512, 0x5A);
    const Bytes image = make_disk::edsk(1, 1, {t});
    const std::string disk = file_at("weak.dsk");
    put_file(disk, image);
    const int warned = log_lines("made to vary");
    auto m = ready_machine(disk);
    const bool logged = log_lines("made to vary") == warned + 1;
    const Bytes first = m->read_sector(2);
    const Bytes state = state_of(*m->emu);
    const std::string plain = file_at("weak.jns");
    const bool saved = m->emu->save_jns_file(plain);
    const Bytes a = m->read_sector(2), b = m->read_sector(2);
    const bool restored = restore(*m->emu, state);
    const Bytes a2 = m->read_sector(2), b2 = m->read_sector(2);
    Machine later(config());
    const bool loaded = later.emu->load_jns_file(plain);
    Bytes a3, b3;
    if (loaded && later.floppy() && later.floppy()->present(0)) {
        later.motor_on();
        later.specify();
        a3 = later.read_sector(2);
        b3 = later.read_sector(2);
    }
    check("K3F-PRO-01", "a weak sector varies, and reads the same after a restored state and a .jns",
          logged && first.size() == 512 && first != a && a != b && restored && a2 == a && b2 == b &&
              saved && a3 == a && b3 == b,
          std::to_string(logged) + std::to_string(restored) + std::to_string(a2 == a) +
              std::to_string(loaded) + std::to_string(a3.size()) + " " + warnings_of(*later.emu));

    // Written elsewhere on its track and saved: the file keeps the one copy, and
    // it is weak again when the file is read.
    std::string why;
    m->write_sector(5, Bytes(512, 0x77));
    const std::string kept = file_at("weak-saved.dsk");
    const bool as = m->emu->floppy_save_as(0, kept, why);
    Bytes want = image;
    const char creator[14] = "upd765";
    std::copy(creator, creator + 14, want.begin() + 0x22);
    std::fill_n(want.begin() + 0x200 + 4 * 512, 512, 0x77);
    auto n = ready_machine(kept);
    const Bytes c = n->read_sector(2), d = n->read_sector(2);
    check("K3F-PRO-02", "a protected disk written and saved keeps its error sector, and it is weak again",
          as && get_file(kept) == want && c != d && n->read_sector(5) == Bytes(512, 0x77), why);
}

// ── CNV: what jnext turns on by itself ───────────────────────────────────────

void test_convenience()
{
    Machine p(config(Board::Issue5, true, MachineType::ZX_PLUS3));
    const uint8_t n81 = p.nr_read(0x81);
    const uint8_t n80 = p.nr_read(0x80);
    check("K3F-CNV-01", "+3 with the interface attached powers on with NR 81=08 and 80=88 (GH #657)",
          (n81 & 0x78) == 0x08 && n80 == 0x88, hex(n81) + " " + hex(n80));

    Machine n(config());
    Machine d(config(Board::Issue5, false, MachineType::ZX_PLUS3));
    check("K3F-CNV-02", "a Next with it, and a +3 without it, are left as the hardware powers on",
          (n.nr_read(0x81) & 0x78) == 0 && n.nr_read(0x80) == 0 && (d.nr_read(0x81) & 0x78) == 0 &&
              d.nr_read(0x80) == 0);

    EmulatorConfig fast = config(Board::Issue5, true, MachineType::ZX_PLUS3);
    fast.cpu_speed = CpuSpeed::MHZ_28;
    Machine q(fast);
    check("K3F-CNV-04", "a +3 with it, asked for 28 MHz, powers on at 3.5 MHz (the bus is on)",
          q.emu->clock().cpu_divisor() == 8 && q.emu->contention().cpu_speed() == 0,
          std::to_string(q.emu->clock().cpu_divisor()));

    n.bus_on();
    check("K3F-CNV-03", "on a Next a program turns the bus on itself and the controller answers",
          n.in(0x2FFD) == 0x80);
}

}  // namespace

int main()
{
    g_dir = fs::temp_directory_path() / ("jnext-floppy-test-" + std::to_string(std::random_device{}()));
    fs::create_directories(g_dir);
    const std::string disk = new_disk("shared.dsk");

    test_bus();
    test_motor();
    test_reset();
    test_speed();
    test_timing(disk);
    test_state(disk);
    test_files();
    test_survival();
    test_guards();
    test_report();
    test_protected();
    test_convenience();

    std::error_code ec;
    fs::remove_all(g_dir, ec);
    std::printf("Total: %4d  Passed: %4d  Failed: %4d  Skipped: %4d\n", g_pass + g_fail, g_pass,
                g_fail, 0);
    return g_fail ? 1 : 0;
}
