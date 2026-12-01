// jnext::dbg target seam (epic #486, R1.1 / R1.2).
//
// TGT-LOC-*  the LOCAL facade, `Debugger(Emulator&)`: characterisation rows. They
//            were committed BEFORE the seam refactor and pass on the unrefactored
//            tree, which is their oracle ("behaviour must not change", design
//            R1.1 acceptance): the MUTATE texts, refusal orders and write counts
//            the existing suites leave unpinned.
// TGT-01-*   `Debugger(Target&)` over a `FakeTarget`: dispatch, local-only
//            refusals, and the facade's normalisation of hostile target answers.
// TGT-02..04 the capability model.
//
// There is no VHDL counterpart (debugger architecture, jnext-internal).
//
// Run: ./build/test/debug_target_test

#include "core/emulator.h"
#include "core/emulator_config.h"
#include "core/nex_loader.h"
#include "core/sha256.h"
#include "core/rzx_player.h"
#include "debug/local_target.h"
#include "debug/page_view.h"
#include "debug/debug_state.h"
#include "debug/debugger.h"
#include "debug/source_step_walk.h"
#include "debug/rewind_buffer.h"
#include "memory/mmu.h"
#include "platform/emulator_boot.h"
#include "port/nextreg.h"
#include "version.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <string>
#include <vector>

#include "../row_id.h"
#include "../test_portable.h"
#include "fake_target.h"

using jnext::dbg::ClientId;
using jnext::dbg::Debugger;
using jnext::dbg::CapabilitySet;
using jnext::dbg::FakeTarget;
using jnext::dbg::RegisterValidity;
using jnext::dbg::MemSpace;
using jnext::dbg::RegId;
using jnext::dbg::ResetKind;
using jnext::dbg::Result;

static int g_total = 0;
static int g_pass  = 0;
static int g_fail  = 0;
static int g_skip  = 0;

static void check(const char* id, const char* desc, bool cond,
                  const std::string& detail = {}) {
    report_row_id(id);
    ++g_total;
    if (cond) {
        ++g_pass;
    } else {
        ++g_fail;
        std::printf("  FAIL %s: %s%s%s\n", id, desc, detail.empty() ? "" : " - ", detail.c_str());
    }
}

static std::string hex(unsigned v) {
    char b[16];
    std::snprintf(b, sizeof(b), "0x%X", v);
    return b;
}

static jnext::dbg::ClientInfo client(const char* name) {
    jnext::dbg::ClientInfo ci;
    ci.name = name;
    ci.kind = jnext::dbg::ClientKind::Test;
    return ci;
}

/// Records every push; only the log lines matter here.
struct RecListener : jnext::dbg::Listener {
    std::vector<std::string> logs;
    void on_paused(const jnext::dbg::PausedInfo&) override {}
    void on_resumed(ClientId) override {}
    void on_reset(ResetKind) override {}
    void on_frame_ended(uint32_t) override {}
    void on_subscriptions_changed(jnext::dbg::EventKindMask) override {}
    void on_exit_requested(int) override {}
    void on_log(jnext::dbg::LogLevel, const std::string& t) override { logs.push_back(t); }
    std::vector<std::string> mutates() const {
        std::vector<std::string> out;
        for (const auto& l : logs)
            if (l.rfind("MUTATE ", 0) == 0) out.push_back(l);
        return out;
    }
    void clear() { logs.clear(); }
};

static constexpr uint16_t PROG = 0x8000;

/// A 48K machine with a rewind ring (so a MUTATE writes a mark) and the program
/// NOP NOP NOP JR $ at 0x8000, PC and SP set by hand, frame interrupts off.
static void build(Emulator& emu) {
    EmulatorConfig cfg;
    cfg.type = MachineType::ZX48K;
    cfg.rewind_buffer_frames = 10;
    emu.init(cfg);
    const uint8_t prog[] = {0x00, 0x00, 0x00, 0x18, 0xFE};
    for (size_t i = 0; i < sizeof(prog); ++i)
        emu.mmu().write(static_cast<uint16_t>(PROG + i), prog[i]);
    Z80Registers r = emu.cpu().get_registers();
    r.PC = PROG; r.SP = 0xFF00; r.IFF1 = 0; r.IFF2 = 0;
    emu.cpu().set_registers(r);
}

/// Is a rewind mark recorded at the current clock? (see RewindBuffer::mark_mutated)
static bool marked(Emulator& emu) {
    RewindBuffer* rb = emu.rewind_buffer();
    return rb && rb->replay_crosses_mutation(emu.clock().get() + 1);
}

struct Local {
    Emulator    emu;
    Debugger*   dbg = nullptr;
    RecListener rec;
    ClientId    a = 0;
    Local() {
        build(emu);
        dbg = new Debugger(emu);
        a = dbg->attach(client("A")).value;
        dbg->set_listener(a, &rec);
        emu.run_frame();
        emu.run_frame();
        dbg->pause(a);
        // The frames the ring needs are in; the mutation attributes from here.
        Z80Registers r = emu.cpu().get_registers();
        r.PC = PROG; r.SP = 0xFF00; r.IFF1 = 0; r.IFF2 = 0;
        emu.cpu().set_registers(r);
        rec.clear();
    }
    ~Local() { delete dbg; }
};

static void loc_poke_rows() {
    {
        Local m;
        const uint8_t v = 0x5A;
        const auto r = m.dbg->poke(m.a, MemSpace::page(10), 0x2000, 1, &v);
        const auto lines = m.rec.mutates();
        check("TGT-LOC-01", "poke(Page) at 0x2000 (one past the page): RefusedUnavailable, 0 landed, "
                            "one MUTATE line with the old byte 0x0, rewind marked",
              r.status == Result::RefusedUnavailable && r.value == 0 && lines.size() == 1 &&
                  lines[0].find("mem page10:0x2000 0x0 -> 0x5A") != std::string::npos && marked(m.emu),
              lines.empty() ? std::string("no line") : lines[0]);
    }
    {
        Local m;
        const uint8_t v = 0;
        const auto r = m.dbg->poke(m.a, MemSpace::page(10), 0x0100, 0, &v);
        const auto lines = m.rec.mutates();
        check("TGT-LOC-02", "poke(Page) n=0: Ok, 0, one '0 bytes' range line, rewind marked",
              r.status == Result::Ok && r.value == 0 && lines.size() == 1 &&
                  lines[0].find("mem page10:0x0100 0 bytes") != std::string::npos && marked(m.emu),
              lines.empty() ? std::string("no line") : lines[0]);
    }
    {
        Local m;
        const uint8_t v[4] = {1, 2, 3, 4};
        const auto r = m.dbg->poke(m.a, MemSpace::page(10), 0x1FFE, 4, v);
        const auto lines = m.rec.mutates();
        check("TGT-LOC-03", "poke(Page) crossing the page end: RefusedUnavailable, the in-page count, "
                            "a '2 bytes' range line",
              r.status == Result::RefusedUnavailable && r.value == 2 && lines.size() == 1 &&
                  lines[0].find("mem page10:0x1FFE 2 bytes") != std::string::npos,
              lines.empty() ? std::string("no line") : lines[0]);
    }
    {
        Local m;
        const uint8_t v[4] = {1, 2, 3, 4};
        const auto r = m.dbg->poke(m.a, MemSpace::cpu(), 0x3FFE, 4, v);
        const auto lines = m.rec.mutates();
        check("TGT-LOC-04", "poke(Cpu) straddling ROM and RAM: RefusedReadOnly, the RAM byte count, "
                            "'2 of 4 bytes (the rest read-only)'",
              r.status == Result::RefusedReadOnly && r.value == 2 && lines.size() == 1 &&
                  lines[0].find("2 of 4 bytes (the rest read-only)") != std::string::npos,
              lines.empty() ? std::string("no line") : lines[0]);
    }
    {
        Local m;
        const uint8_t v[2] = {1, 2};
        const auto r = m.dbg->poke(m.a, MemSpace::cpu(), 0x0100, 2, v);
        check("TGT-LOC-05", "poke(Cpu) wholly on ROM: RefusedReadOnly, 0, no MUTATE line, no rewind mark",
              r.status == Result::RefusedReadOnly && r.value == 0 && m.rec.mutates().empty() &&
                  !marked(m.emu),
              std::to_string(m.rec.mutates().size()) + " lines");
    }
    {
        Local m;
        const uint8_t v = 1;
        const auto r = m.dbg->poke(m.a, MemSpace::cpu(), 0x9000, 0, &v);
        check("TGT-LOC-06", "poke(Cpu) n=0: Ok, 0, no line, no mark",
              r.status == Result::Ok && r.value == 0 && m.rec.mutates().empty() && !marked(m.emu));
    }
}

static void loc_refusal_rows() {
    Local m;
    m.emu.rzx_player().start(RzxRecording{});
    const uint8_t b[5] = {0, 0, 0, 0, 0};
    const uint8_t v = 1;
    // Argument faults come BEFORE the RZX refusal ...
    const bool bad_args =
        m.dbg->poke(m.a, MemSpace::cpu(), 0x9000, 1, nullptr).status == Result::RefusedUnavailable &&
        m.dbg->set_mmu_slot(m.a, 8, 0) == Result::RefusedUnavailable &&
        m.dbg->set_sprite_attr_raw(m.a, 0, b, 4) == Result::RefusedUnavailable &&
        m.dbg->write_pattern_ram(m.a, 0, nullptr, 1) == Result::RefusedUnavailable;
    // ... and the same calls with valid arguments are RefusedRzx, writing nothing.
    const uint8_t before = m.emu.mmu().peek(0x9000);
    const bool valid_args =
        m.dbg->poke(m.a, MemSpace::cpu(), 0x9000, 1, &v).status == Result::RefusedRzx &&
        m.dbg->set_mmu_slot(m.a, 6, 0) == Result::RefusedRzx &&
        m.dbg->set_sprite_attr_raw(m.a, 0, b, 5) == Result::RefusedRzx &&
        m.dbg->write_pattern_ram(m.a, 0, &v, 1) == Result::RefusedRzx &&
        m.dbg->set_register(m.a, RegId::A, 1) == Result::RefusedRzx &&
        m.dbg->nextreg_write(m.a, 0x15, 1) == Result::RefusedRzx &&
        m.dbg->port_out(m.a, 0x00FE, 1) == Result::RefusedRzx &&
        m.dbg->port_in(m.a, 0x00FE).status == Result::RefusedRzx;
    check("TGT-LOC-07", "under an RZX playback invalid arguments are RefusedUnavailable, valid ones "
                        "RefusedRzx, and nothing is written or logged",
          bad_args && valid_args && m.emu.mmu().peek(0x9000) == before && m.rec.mutates().empty(),
          std::string(bad_args ? "" : "args ") + (valid_args ? "" : "valid"));
}

static void loc_mutate_text_rows() {
    {
        Local m;
        Z80Registers r = m.emu.cpu().get_registers();
        r.AF = 0x1200;
        m.emu.cpu().set_registers(r);
        const Result bad = m.dbg->set_register(m.a, RegId::Count, 1);
        const bool quiet = m.rec.mutates().empty();
        const Result ok = m.dbg->set_register(m.a, RegId::A, 0x1234);
        const auto lines = m.rec.mutates();
        check("TGT-LOC-08", "set_register(Count) is Unsupported with no line; set_register(A, 0x1234) "
                            "writes 0x34 and logs the old A and the raw value",
              bad == Result::Unsupported && quiet && ok == Result::Ok &&
                  (m.emu.cpu().get_registers().AF >> 8) == 0x34 && lines.size() == 1 &&
                  lines[0].find("MUTATE reg A 0x12 -> 0x1234") != std::string::npos,
              lines.empty() ? std::string("no line") : lines[0]);
    }
    {
        Local m;
        m.emu.nextreg().write(0x15, 0x03);
        const uint8_t old_page = m.emu.mmu().get_nr_page(6);
        m.rec.clear();
        const Result n = m.dbg->nextreg_write(m.a, 0x15, 0x01);
        const Result s = m.dbg->set_mmu_slot(m.a, 6, 0x20);
        const auto lines = m.rec.mutates();
        check("TGT-LOC-09", "nextreg_write and set_mmu_slot log 'nextreg 0x15 old -> new' and "
                            "'mmu slot 6 old -> new'",
              n == Result::Ok && s == Result::Ok && lines.size() == 2 &&
                  lines[0].find("nextreg 0x15 0x3 -> 0x1") != std::string::npos &&
                  lines[1].find("mmu slot 6 " + hex(old_page) + " -> 0x20") != std::string::npos,
              lines.size() == 2 ? lines[0] + " | " + lines[1] : std::string("lines"));
    }
    {
        Local m;
        m.dbg->port_in(m.a, 0x00FE);
        const bool in_marked = marked(m.emu);
        const auto in_lines = m.rec.mutates();
        m.rec.clear();
        m.dbg->port_out(m.a, 0x00FE, 0x05);
        const auto out_lines = m.rec.mutates();
        check("TGT-LOC-10", "port_in logs 'port in 0x00FE v -> v' and marks the rewind ring; port_out "
                            "logs 'port out 0x00FE' '= 0x05'",
              in_lines.size() == 1 && in_lines[0].find("port in 0x00FE") != std::string::npos &&
                  in_marked && out_lines.size() == 1 &&
                  out_lines[0].find("port out 0x00FE = 0x05") != std::string::npos,
              (in_lines.empty() ? std::string("none") : in_lines[0]) + " | " +
                  (out_lines.empty() ? std::string("none") : out_lines[0]));
    }
    {
        Local m;
        const uint8_t attr[5] = {1, 2, 3, 4, 5};
        const uint8_t pat[3]  = {7, 8, 9};
        m.dbg->set_sprite_attr_raw(m.a, 3, attr, 5);
        m.dbg->write_pattern_ram(m.a, 0x0100, pat, 3);
        const auto lines = m.rec.mutates();
        check("TGT-LOC-11", "sprite writes log 'sprite 3 5 attribute bytes' and "
                            "'sprite pattern 0x0100 3 bytes'",
              lines.size() == 2 && lines[0].find("MUTATE sprite 3 5 attribute bytes") == 0 &&
                  lines[1].find("MUTATE sprite pattern 0x0100 3 bytes") == 0,
              lines.size() == 2 ? lines[0] + " | " + lines[1] : std::string("lines"));
    }
}

static void loc_state_rows() {
    {
        Local m;
        m.dbg->step_into(m.a);
        const auto st = m.dbg->state();
        check("TGT-LOC-12", "state() after a step_into: paused, pc is registers().PC, cycle and frame "
                            "are time().master_cycle and time().frame",
              st.paused && st.pc == m.dbg->registers().PC &&
                  st.cycle == m.dbg->time().master_cycle && st.frame == m.dbg->time().frame,
              "pc=" + hex(st.pc));
    }
    {
        Local m;
        m.dbg->step_into(m.a);
        const auto after_into = m.dbg->state().step_mode;
        Local n;
        n.dbg->run_to_cycle(n.a, n.emu.clock().get() + 100000);
        const auto armed = n.dbg->state().step_mode;
        // A step_over armed on a CALL: CALL 0x9000 at 0x8000 (the program of build() is NOPs).
        Local o;
        const uint8_t call[3] = {0xCD, 0x00, 0x90};
        for (int i = 0; i < 3; ++i) o.emu.mmu().write(static_cast<uint16_t>(PROG + i), call[i]);
        o.dbg->step_over(o.a);
        const auto over = o.dbg->state().step_mode;
        check("TGT-LOC-13", "state().step_mode: None after a completed step_into, RunToCycle while a "
                            "run_to_cycle is armed, Over while a step_over over a CALL is armed",
              after_into == jnext::dbg::StepMode::None && armed == jnext::dbg::StepMode::RunToCycle &&
                  over == jnext::dbg::StepMode::Over,
              std::to_string(static_cast<int>(after_into)) + "/" +
                  std::to_string(static_cast<int>(armed)) + "/" + std::to_string(static_cast<int>(over)));
    }
    {
        Local m;
        const uint8_t v = 1;
        const uint8_t attr[5] = {1, 2, 3, 4, 5};
        uint64_t rev = m.dbg->state_revision();
        bool each_once = true;
        auto once = [&](bool did) {
            const uint64_t now = m.dbg->state_revision();
            if (did && now != rev + 1) each_once = false;
            if (!did && now != rev) each_once = false;
            rev = now;
        };
        m.dbg->set_register(m.a, RegId::B, 1);                     once(true);
        m.dbg->poke(m.a, MemSpace::cpu(), 0x9000, 1, &v);          once(true);
        m.dbg->set_mmu_slot(m.a, 6, 0x20);                         once(true);
        m.dbg->nextreg_write(m.a, 0x15, 1);                        once(true);
        m.dbg->port_out(m.a, 0x00FE, 1);                           once(true);
        m.dbg->set_sprite_attr_raw(m.a, 0, attr, 5);               once(true);
        m.dbg->write_pattern_ram(m.a, 0, &v, 1);                   once(true);
        m.dbg->set_register(m.a, RegId::Count, 1);                 once(false);
        m.dbg->set_mmu_slot(m.a, 9, 1);                            once(false);
        m.dbg->poke(m.a, MemSpace::cpu(), 0x0100, 1, &v);          // ROM: refused, no line
        once(false);
        check("TGT-LOC-14", "every mutating verb bumps state_revision() exactly once, a refused one not at all",
              each_once);
    }
    {
        Local m;
        jnext::dbg::LoopDriver d;
        auto boot = [&]() {
            emulator_frontend_cold_boot(m.emu, m.emu.config(), std::string(), ColdBootHooks{});
        };
        d.cold_boot = [&]() { boot(); return true; };
        d.load      = [&](const std::string&) { boot(); return true; };
        m.dbg->set_loop_driver(d);
        m.dbg->reset(m.a, ResetKind::Hard);
        m.emu.mmu().write(0xA000, 0x77);
        Z80Registers r = m.emu.cpu().get_registers();
        r.PC = 0xBEEF; r.SP = 0xFF00; r.IFF1 = 0; r.IFF2 = 0;
        m.emu.cpu().set_registers(r);
        uint8_t got = 0;
        m.dbg->peek(MemSpace::cpu(), 0xA000, 1, &got);
        check("TGT-LOC-15", "after reset(Hard) peek, registers and mmu_slots read the rebuilt machine",
              got == 0x77 && m.dbg->registers().PC == 0xBEEF &&
                  m.dbg->mmu_slots()[5].nr_page == m.emu.mmu().get_nr_page(5),
              hex(got) + " " + hex(m.dbg->registers().PC));
    }
}

// ── TGT-01: `Debugger(Target&)` over a FakeTarget ───────────────────────────

struct Remote {
    FakeTarget  t;
    Debugger    d;
    RecListener rec;
    ClientId    a = 0;
    Remote() : d(t) {
        a = d.attach(client("A")).value;
        d.set_listener(a, &rec);
        rec.clear();
        t.clear();
    }
};

static MemSpace alt_rom() {
    MemSpace s;
    s.kind = MemSpace::Kind::AltRom;
    return s;
}

static std::string reg_arg(RegId r, unsigned v) {
    return "(" + std::to_string(static_cast<int>(r)) + "," + std::to_string(v) + ")";
}

static void tgt01_dispatch_rows() {
    {
        FakeTarget t;
        { Debugger d(t); }
        check("TGT-01-01", "constructing and destroying a Debugger over a target makes no machine call",
              t.calls.empty(), std::to_string(t.calls.size()) + " calls");
    }
    {
        Remote m;
        const Z80Registers r = m.d.registers();
        check("TGT-01-02", "registers() is the target's registers, through one registers() call",
              r.PC == 0x4321 && r.AF == 0x1122 && m.t.count("registers") == 1);
    }
    {
        Remote m;
        m.t.regs.AF = 0x00FF;   // so the old A the line logs is the fake's 0x00
        const Result r = m.d.set_register(m.a, RegId::A, 0x12);
        const auto lines = m.rec.mutates();
        check("TGT-01-03", "set_register(A, 0x12) reaches the target as (A, 0x12) and logs one MUTATE "
                           "line naming the client",
              r == Result::Ok && m.t.count(("set_register" + reg_arg(RegId::A, 0x12)).c_str()) == 1 &&
                  lines.size() == 1 && lines[0].find("MUTATE reg A 0x0 -> 0x12 by " + std::to_string(m.a)) == 0,
              lines.empty() ? std::string("no line") : lines[0]);
    }
    {
        Remote m;
        m.t.validity.set(jnext::dbg::RegisterValidity::Field::Core, false);   // no program loaded: registers() is zeros, not a reading
        const Result r = m.d.set_register(m.a, RegId::HL, 0x1234);
        const auto lines = m.rec.mutates();
        check("TGT-01-35", "set_register with the Core registers not known (RegisterWrite served): the write reaches the target and the MUTATE line "
                           "gives the old value as ?, not as 0",
              r == Result::Ok && m.t.count(("set_register" + reg_arg(RegId::HL, 0x1234)).c_str()) == 1 && lines.size() == 1 &&
                  lines[0] == "MUTATE reg HL ? -> 0x1234 by " + std::to_string(m.a),
              lines.empty() ? std::string("no line") : lines[0]);
    }
    {
        Remote m;
        m.t.ram[0x9000] = 0xAA; m.t.ram[0x9001] = 0xBB; m.t.ram[0x9002] = 0xCC;
        uint8_t b[3] = {};
        const auto r = m.d.peek(MemSpace::cpu(), 0x9000, 3, b);
        check("TGT-01-04", "peek(Cpu) is forwarded with (Cpu, addr, n); the bytes and the count are the target's",
              r.status == Result::Ok && r.value == 3 && b[0] == 0xAA && b[2] == 0xCC &&
                  m.t.count("read") == 1 && m.t.calls[0].find(",36864,3)") != std::string::npos,
              m.t.calls.empty() ? std::string("no call") : m.t.calls[0]);
    }
    {
        Remote m;
        const uint8_t v = 0x5A;
        const auto r = m.d.poke(m.a, MemSpace::cpu(), 0x9000, 1, &v);
        const auto lines = m.rec.mutates();
        check("TGT-01-05", "poke(Cpu) is forwarded, logs 'mem cpu:0x9000 old -> new' and needs no rewind ring",
              r.status == Result::Ok && r.value == 1 && m.t.count("write") == 1 && m.t.ram[0x9000] == 0x5A &&
                  lines.size() == 1 && lines[0].find("MUTATE mem cpu:0x9000 0x0 -> 0x5A") == 0,
              lines.empty() ? std::string("no line") : lines[0]);
    }
    {
        Remote m;
        const uint8_t v = 1;
        const auto a = m.d.poke(m.a, MemSpace::rom(0), 0, 1, &v);
        const auto b = m.d.poke(m.a, MemSpace::page(jnext::dbg::PAGE_SENTINEL_ROM_LO), 0, 1, &v);
        const auto c = m.d.poke(m.a, MemSpace::page(jnext::dbg::PAGE_SENTINEL_ROM_HI), 0, 1, &v);
        check("TGT-01-06", "poke(Rom) and poke(Page 0xFE / 0xFF) are RefusedReadOnly and the target is not called",
              a.status == Result::RefusedReadOnly && b.status == Result::RefusedReadOnly &&
                  c.status == Result::RefusedReadOnly && m.t.calls.empty(), std::to_string(m.t.calls.size()));
    }
    {
        Remote m;
        const uint8_t v = 1;
        uint8_t b = 0;
        const auto w = m.d.poke(m.a, alt_rom(), 0, 1, &v);
        const auto r = m.d.peek(alt_rom(), 0, 1, &b);
        check("TGT-01-07", "an identity-only kind (AltRom) is Unsupported for poke and peek and the target is not called",
              w.status == Result::Unsupported && r.status == Result::Unsupported && m.t.calls.empty());
    }
    {
        Remote m;
        const auto slots = m.d.mmu_slots();
        const Result s = m.d.set_mmu_slot(m.a, 6, 0x30);
        const auto lines = m.rec.mutates();
        const int before = m.t.count("set_mmu_slot");
        const Result bad = m.d.set_mmu_slot(m.a, 8, 0x30);
        check("TGT-01-08", "mmu_slots() and set_mmu_slot() are forwarded, the line is 'mmu slot 6 old -> new'; "
                           "slot 8 is refused before the target",
              slots[3].nr_page == 0x23 && s == Result::Ok && before == 1 && lines.size() == 1 &&
                  lines[0].find("MUTATE mmu slot 6 0x26 -> 0x30") == 0 &&
                  bad == Result::RefusedUnavailable && m.t.count("set_mmu_slot") == 1,
              lines.empty() ? std::string("no line") : lines[0]);
    }
    {
        Remote m;
        m.t.nr[0x15] = 0x07;
        const uint8_t v = m.d.nextreg_peek(0x15);
        const Result w = m.d.nextreg_write(m.a, 0x15, 0x01);
        check("TGT-01-09", "nextreg_peek() and nextreg_write() are forwarded",
              v == 0x07 && w == Result::Ok && m.t.nr[0x15] == 0x01 && m.t.count("nextreg_write") == 1);
    }
    {
        Remote m;
        const auto in = m.d.port_in(m.a, 0x00FE);
        const Result o = m.d.port_out(m.a, 0x00FE, 0x05);
        const Result soft = m.d.port_out(m.a, 0x253B, 0x01);   // the local soft-reset delivery guard is not reached
        check("TGT-01-10", "port_in(), port_out() and port_out(0x253B, 1) are forwarded (the delivery guard is local-only)",
              in.status == Result::Ok && in.value == 0xA5 && o == Result::Ok && soft == Result::Ok &&
                  m.t.count("port_in") == 1 && m.t.count("port_out") == 2);
    }
    {
        Remote m;
        const uint8_t attr[5] = {1, 2, 3, 4, 5};
        const uint8_t pat[2] = {9, 8};
        const auto sp = m.d.sprites();
        const auto ar = m.d.sprite_attr_raw(3);
        const Result sa = m.d.set_sprite_attr_raw(m.a, 3, attr, 5);
        const auto pr = m.d.pattern_ram();
        const Result wp = m.d.write_pattern_ram(m.a, 0x10, pat, 2);
        const auto pal = m.d.sprite_palette_rgb333(1, 5);
        const auto clip = m.d.sprite_clip();
        (void)clip;
        check("TGT-01-11", "the seven sprite verbs are forwarded",
              sp.size() == jnext::dbg::SPRITE_COUNT && ar.status == Result::Ok && sa == Result::Ok &&
                  pr.size == jnext::dbg::PATTERN_RAM_BYTES && wp == Result::Ok && pal.value == 0x1FF &&
                  m.t.count("sprites") == 1 && m.t.count("sprite_attr_raw") == 1 &&
                  m.t.count("set_sprite_attr_raw") == 1 && m.t.count("pattern_ram") == 1 &&
                  m.t.count("write_pattern_ram") == 1 && m.t.count("sprite_palette_rgb333") == 1 &&
                  m.t.count("sprite_clip") == 1);
    }
    {
        Remote m;
        m.t.rom = MemSpace::rom(2);
        check("TGT-01-12", "rom_select() is the target's", m.d.rom_select() == MemSpace::rom(2) &&
                                                                 m.t.count("rom_select") == 1);
    }
    {
        Remote m;
        const auto st = m.d.state();
        check("TGT-01-13", "state() is the target's run_state(); a paused target nothing explains reports User with no "
                           "owner (the local fallback); cycle and frame are 0 because a facade over a target has no "
                           "MachineTime",
              st.paused && st.cycle == 0 && st.frame == 0 && st.pc == 0x4321 &&
                  st.pause_reason.kind == jnext::dbg::PauseReason::Kind::User &&
                  st.pause_reason.by == jnext::dbg::CLIENT_NONE);
    }
}

static void tgt01_refusal_rows() {
    using jnext::dbg::Subscription;
    {
        Remote m;
        const Result pr = m.d.pause(m.a);
        const Result rr = m.d.run(m.a);
        const Result r[] = {
            m.d.run_to_source_line(m.a, "x.c:1"),
            m.d.source_step(m.a, Debugger::SourceStep::Into), m.d.source_step(m.a, Debugger::SourceStep::Over),
            m.d.source_step(m.a, Debugger::SourceStep::Out)};
        // run() left the target running, so the run-to verb is refused for that (TGT-06's gate order); the source
        // steps check the map first: no map is the local answer, RefusedUnavailable.
        bool all = r[0] == Result::RefusedRunning;
        for (int i = 1; i < 4; ++i) all = all && r[i] == Result::RefusedUnavailable;
        check("TGT-01-14", "pause and run reach the target (one call each); with no source map source_step "
                           "Into/Over/Out are RefusedUnavailable (the local answer) and run_to_source_line, the target "
                           "running, RefusedRunning; step_instruction is never called and nothing else is sent (the "
                           "steps and run_to are TGT-06, the source steps TGT-08)",
              pr == Result::Ok && rr == Result::Ok && all && !m.t.called("step_instruction") &&
                  m.t.calls.size() == 2 && m.t.calls[0] == "pause" && m.t.calls[1] == "resume");
    }
    {
        Remote m;
        const Result r[] = {
            m.d.run_to_cycle(m.a, 1), m.d.run_to_frame(m.a, 9), m.d.run_to_end_of_frame(m.a),
            m.d.run_to_end_of_scanline(m.a), m.d.step_back(m.a, 1), m.d.rewind_to_frame(m.a, 0),
            m.d.reset(m.a, ResetKind::Soft), m.d.reset(m.a, ResetKind::Hard), m.d.load(m.a, "x.nex"),
            m.d.set_magic_breakpoint(true), m.d.acknowledge_corruption(0), m.d.set_persistent_breakpoints(true),
            m.d.source_step(m.a, Debugger::SourceStep::Back),
            m.d.source_step(m.a, Debugger::SourceStep::ReverseContinue)};
        bool all = true;
        for (Result x : r) all = all && x == Result::Unsupported;
        check("TGT-01-15", "the local-only control verbs are Unsupported and the target is not called",
              all && m.t.calls.empty());
    }
    {
        Remote m;
        const jnext::dbg::Time tm = m.d.time();
        bool ok = true;
        ok = ok && m.d.time_epoch() == 0 && tm.master_cycle == 0 && m.d.raster().phc == 0;
        ok = ok && m.d.machine().tstates_per_frame == 0 && m.d.copper().pc == 0;
        ok = ok && !m.d.turbosound_enabled() && m.d.audio_mute_mask() == 0 && m.d.audio_channel_mute_mask() == 0;
        ok = ok && m.d.framebuffer().size == 0 && m.d.palette(jnext::dbg::PaletteId::UlaActive).empty() &&
             m.d.palette_priority(jnext::dbg::PaletteId::UlaActive).empty() && m.d.active_ula_palette_bank() == 0;
        ok = ok && m.d.ula_screen_dump().empty() && m.d.input_state().port_1f == 0 && m.d.bookmarks(m.a).empty();
        ok = ok && !m.d.call_stack_enabled() && !m.d.trace_enabled() &&
             !m.d.coverage_enabled() && !m.d.mem_coverage_enabled() && m.d.paging_ports().port_7ffd == 0 &&
             m.d.nextreg_selected() == 0;
        ok = ok && !m.d.at_frame_boundary() && !m.d.rewind_enabled() && m.d.rewind_range().capacity == 0 &&
             !m.d.armed() && !m.d.persistent_breakpoints() && !m.d.magic_breakpoint() &&
             !m.d.resume_blocked_by_corruption().has_value();
        const auto rb = m.d.rewind_blocked();
        ok = ok && rb.has_value() && *rb == Result::Unsupported;
        ok = ok && m.d.clip_window(jnext::dbg::ClipLayer::Ula).x2 == jnext::dbg::ClipWindow{}.x2 &&
             m.d.ctc_state()[0].time_constant == jnext::dbg::CtcChannelState{}.time_constant &&
             !m.d.dma_state().active && m.d.audio_state().psg_clock_hz == 0 &&
             m.d.mem_coverage_spaces().empty() && m.d.mem_coverage_fetch(0) == 0;
        const bool untouched = m.t.calls.empty();
        // call_stack() is the target's rebuilt stack (TGT-09): it reads the target, so it is asked last. Over
        // zeroed memory it is empty.
        check("TGT-01-16", "the local-only queries return their empty values and the target is not called; "
                           "call_stack() over an empty stack is empty",
              ok && untouched && m.d.call_stack().empty(), std::to_string(m.t.calls.size()));
    }
    {
        Remote m;
        bool all = true;
        auto no = [&](Result r) { all = all && r == Result::Unsupported; };
        uint8_t buf[4] = {};
        no(m.d.set_trace_enabled(true)); no(m.d.trace_clear()); no(m.d.trace_resize(8));
        no(m.d.trace_export("/nonexistent/x")); no(m.d.trace_entries().status);
        no(m.d.coverage_enable(true)); no(m.d.coverage_clear()); no(m.d.mem_coverage_enable(true));
        no(m.d.mem_coverage_clear()); no(m.d.mem_coverage(MemSpace::cpu(), 0, 1, buf).status);
        no(m.d.set_audio_mute_mask(m.a, 1)); no(m.d.set_audio_channel_mute_mask(m.a, 1));
        no(m.d.clear_audio_drops(m.a)); no(m.d.ay_registers(0).status);
        no(m.d.set_audio_scope_enabled(m.a, true)); no(m.d.stems_record_start(m.a, "/nonexistent"));
        no(m.d.stems_record_stop(m.a)); no(m.d.audio_scope_samples(4).status);
        no(m.d.set_audio_log_enabled(m.a, true)); no(m.d.audio_log_clear(m.a)); no(m.d.audio_log_resize(8));
        no(m.d.audio_log_entries(0).status); no(m.d.audio_log_export("/nonexistent/x"));
        no(m.d.psg_record_start(m.a, "/nonexistent/x")); no(m.d.psg_record_stop(m.a));
        no(m.d.screenshot(m.a, "/nonexistent/x.png", 0xFF, jnext::dbg::ScreenshotFormat::Png));
        no(m.d.flush_captures(m.a)); no(m.d.save_snapshot(m.a, "/nonexistent/x.sna"));
        no(m.d.press_key(m.a, std::string("a"), 1).status); no(m.d.press_key(m.a, jnext::dbg::MatrixKey{}, 1).status);
        no(m.d.set_key(m.a, 0, 0, true)); no(m.d.set_extended_key(m.a, 0, true));
        no(m.d.set_joystick(m.a, jnext::dbg::JoystickSide::Left, 1)); no(m.d.press_nmi(m.a, jnext::dbg::NmiButton::Mf));
        no(m.d.bookmark_save(m.a, "b", jnext::dbg::SaveStateMode::AdvanceToBoundary));
        no(m.d.bookmark_restore(m.a, "b")); no(m.d.save_state_bytes(m.a, jnext::dbg::SaveStateMode::AdvanceToBoundary).status);
        no(m.d.load_state_bytes(m.a, buf, 4)); no(m.d.set_rewind_enabled(true)); no(m.d.resize_rewind_buffer(4));
        no(m.d.set_call_stack_enabled(m.a, true));
        no(m.d.set_palette(m.a, jnext::dbg::PaletteId::UlaActive, 0, 1)); no(m.d.set_border(m.a, 1));
        uint32_t px[8] = {};
        no(m.d.render_layer(jnext::dbg::Layer::UlaPrimary, 0, px, 8));
        no(m.d.set_loop_driver(jnext::dbg::LoopDriver{})); no(m.d.on_cold_boot_begin()); no(m.d.on_cold_boot_done());
        check("TGT-01-17", "every local-only refusing verb is Unsupported and the target is not called",
              all && m.t.calls.empty(), std::to_string(m.t.calls.size()));
    }
    {
        Remote m;
        bool all = true;
        for (size_t k = 0; k < jnext::dbg::EVENT_KIND_COUNT; ++k) {
            Subscription s;
            s.kind = static_cast<jnext::dbg::EventKind>(k);
            if (s.kind == jnext::dbg::EventKind::Port) s.filter.port_mask = 0x00FF;
            if (s.kind == jnext::dbg::EventKind::Execute) {
                s.filter.lo = s.filter.hi = 0x8000;
                all = all && m.d.subscribe(m.a, s).status == Result::Ok;
            } else if (s.kind == jnext::dbg::EventKind::Mem) {
                s.filter.lo = 0x4000;
                s.filter.hi = 0x40FF;
                all = all && m.d.subscribe(m.a, s).status == Result::Ok;
            } else {
                all = all && m.d.subscribe(m.a, s).status == Result::Unsupported;
            }
        }
        Subscription like;
        const auto g = m.d.subscribe_source_line(m.a, "x.c:1", like);
        check("TGT-01-18", "Execute and Mem subscriptions are accepted (one add_breakpoint, one add_watchpoint at the "
                           "target); every other kind is Unsupported and subscribe_source_line with no source map is "
                           "RefusedUnavailable; raise_host_event is Ok with nothing delivered",
              all && g.status == Result::RefusedUnavailable && m.d.raise_host_event(m.a, "x") == Result::Ok &&
                  m.d.subscriptions(true).size() == 2 && m.t.count("add_breakpoint") == 1 &&
                  m.t.count("add_watchpoint") == 1 && m.t.calls.size() == 2);
    }
}

struct CountService final : jnext::dbg::Service {
    int serviced = 0, flushed = 0;
    jnext::dbg::ServiceStep service_once(int) override {
        ++serviced;
        return jnext::dbg::ServiceStep::Idle;
    }
    void flush_notifications() override { ++flushed; }
    bool peer_connected() const override { return true; }
};

static void tgt01_host_rows() {
    {
        Remote m;
        CountService svc;
        const Result as = m.d.add_service(svc);
        const jnext::dbg::PumpBudget pb;
        const auto hint = m.d.pump(pb);
        m.d.log(m.a, jnext::dbg::LogLevel::Info, "hello");
        bool heard = false;
        for (const auto& l : m.rec.logs) heard = heard || l == "hello [client " + std::to_string(m.a) + "]";
        const bool live = m.d.set_live_raster(m.a, true) == Result::Ok && m.d.live_raster() && m.d.attached();
        const Result det = m.d.detach(m.a);
        check("TGT-01-19", "session verbs work without a machine: attach, set_listener, add_service, pump "
                           "(the service runs, the target is not touched), log, live_raster, attached, detach",
              as == Result::Ok && svc.serviced == 1 && svc.flushed == 1 && hint.remote_attached && hint.paused &&
                  heard && live && det == Result::Ok && !m.d.attached() && m.t.calls.empty(),
              std::to_string(svc.serviced) + "/" + std::to_string(m.t.calls.size()));
    }
    {
        Remote m;
        const std::string dir = jtp::make_temp_dir("tgtmap");
        const std::string map = dir + "/t.map";
        {
            FILE* f = std::fopen(map.c_str(), "w");
            std::fputs("START = $8000\nNEXT = $8003\n", f);
            std::fclose(f);
        }
        const auto n = m.d.load_map(map, jnext::dbg::MapFormat::Simple, nullptr);
        std::filesystem::remove_all(dir);
        const auto name = m.d.lookup(0x8000);
        const auto addr = m.d.lookup_name("NEXT");
        m.d.set_user_label(MemSpace::page(0x24), 0x1000, "USER");
        // LD A,$12 at 0x8000 (3E 12), NOP at 0x8002 (00), read through the target's Cpu reads.
        m.t.ram[0x8000] = 0x3E; m.t.ram[0x8001] = 0x12; m.t.ram[0x8002] = 0x00;
        const auto dis = m.d.disassemble(0x8000, 2, nullptr);
        const int len = m.d.instruction_length(0x8000);
        const bool no_regs = !m.t.called("registers");   // disassembly alone needs no PC
        // More host-side verbs that read the machine only through the facade.
        const bool no_frames = m.d.c_frames().empty() && m.d.source_location() == nullptr &&
                               !m.d.is_call_like(0x8000);
        (void)m.d.load_program_sidecars("/nonexistent/prog.nex");
        check("TGT-01-20", "host-side verbs work: load_map, lookup, lookup_name, set_user_label, and "
                           "disassemble / instruction_length read the target's memory through Cpu reads",
              n.status == Result::Ok && n.value == 2 && name.has_value() && *name == "START" &&
                  addr.has_value() && *addr == 0x8003 && no_frames && !dis.empty() && dis[0].byte_count == 2 && len == 2 &&
                  m.t.count("read") > 0 && no_regs,
              std::to_string(dis.size()) + " lines, " + std::to_string(m.t.count("read")) + " reads");
    }
    {
        Remote m;
        m.t.slots[2].is_rom = true;
        m.t.slots[2].effective_page = 3;
        m.t.slots[2].space = MemSpace::rom(1);
        m.t.slots[3].effective_page = 0x41;
        m.t.slots[3].space = MemSpace::page(0x41);
        check("TGT-01-21", "source_page() and effective_page() come from the target's slots: a RAM slot gives "
                           "Page{nr}, a ROM slot gives Rom{i}",
              m.d.source_page(0x4010) == MemSpace::rom(1) && m.d.effective_page(0x4010) == 3 &&
                  m.d.source_page(0x6010) == MemSpace::page(0x41) && m.d.effective_page(0x6010) == 0x41);
    }
    {
        Remote m;
        m.t.count_extra = 7;
        uint8_t b[4] = {};
        const uint8_t v[4] = {1, 2, 3, 4};
        const auto r = m.d.peek(MemSpace::cpu(), 0x9000, 4, b);
        m.rec.clear();
        const auto w = m.d.poke(m.a, MemSpace::cpu(), 0x9000, 4, v);
        const auto lines = m.rec.mutates();
        check("TGT-01-22", "a target reporting n + 7 bytes is clamped: peek and poke report n, and the MUTATE "
                           "line says '4 bytes'",
              r.value == 4 && w.value == 4 && w.status == Result::Ok && lines.size() == 1 &&
                  lines[0].find(" 4 bytes by ") != std::string::npos && lines[0].find("11") == std::string::npos,
              lines.empty() ? std::string("no line") : lines[0]);
    }
    {
        Remote m;
        m.t.sprite_list.resize(3);
        const size_t few = m.d.sprites().size();
        m.t.sprite_list.resize(200);
        const size_t many = m.d.sprites().size();
        check("TGT-01-23", "sprites() is exactly SPRITE_COUNT whether the target returns 3 or 200",
              few == jnext::dbg::SPRITE_COUNT && many == jnext::dbg::SPRITE_COUNT,
              std::to_string(few) + "/" + std::to_string(many));
    }
    {
        Remote m;
        m.t.pattern.resize(10);
        const bool short_empty = m.d.pattern_ram().empty() && m.d.pattern_ram().data == nullptr;
        m.t.pattern.assign(jnext::dbg::PATTERN_RAM_BYTES, 0);
        m.t.pattern_null = true;
        const bool null_empty = m.d.pattern_ram().empty();
        m.t.pattern_null = false;
        check("TGT-01-24", "pattern_ram() is an empty view for a 10-byte target view and for a null one, "
                           "the whole view otherwise",
              short_empty && null_empty && m.d.pattern_ram().size == jnext::dbg::PATTERN_RAM_BYTES);
    }
}

// ── TGT-01-25..30: a target that fails or answers short ─────────────────────

static void tgt01_failure_rows() {
    {
        Remote m;
        m.t.short_by = 2;
        uint8_t b[6] = {};
        const auto r = m.d.peek(MemSpace::cpu(), 0x9000, 6, b);
        check("TGT-01-25", "a target reading 2 bytes short under Ok: peek reports RefusedUnavailable with the short count",
              r.status == Result::RefusedUnavailable && r.value == 4,
              std::to_string(static_cast<int>(r.status)) + "/" + std::to_string(r.value));
    }
    {
        Remote m;
        m.t.write_status = Result::Unsupported;
        const uint8_t v = 7;
        const uint64_t rev = m.d.state_revision();
        const auto r = m.d.poke(m.a, MemSpace::cpu(), 0x9000, 1, &v);
        check("TGT-01-26", "a target whose write fails outright: poke(Cpu) returns that status, 0 bytes, logs no MUTATE "
                           "line and does not bump state_revision()",
              r.status == Result::Unsupported && r.value == 0 && m.rec.mutates().empty() &&
                  m.d.state_revision() == rev);
    }
    {
        Remote m;
        m.t.write_status = Result::Unsupported;
        const uint8_t v = 7;
        const uint64_t rev = m.d.state_revision();
        const auto r = m.d.poke(m.a, MemSpace::page(10), 0x10, 1, &v);
        check("TGT-01-27", "a target whose write fails outright: poke(Page) passes that status through unchanged, logs "
                           "no MUTATE line and does not bump state_revision()",
              r.status == Result::Unsupported && m.rec.mutates().empty() && m.d.state_revision() == rev);
    }
    {
        Remote m;
        m.t.set_register_status = Result::Unsupported;
        const uint64_t rev = m.d.state_revision();
        const Result r = m.d.set_register(m.a, RegId::A, 1);
        check("TGT-01-28", "a target that refuses set_register: the verb returns that status with no MUTATE line "
                           "and no revision bump",
              r == Result::Unsupported && m.rec.mutates().empty() && m.d.state_revision() == rev);
    }
    {
        Remote m;
        m.t.port_in_status = Result::Unsupported;
        m.t.port_out_status = Result::Unsupported;
        const uint64_t rev = m.d.state_revision();
        const auto in = m.d.port_in(m.a, 0x00FE);
        const Result out = m.d.port_out(m.a, 0x00FE, 1);
        check("TGT-01-29", "a target that fails port_in and port_out: each returns that status, no MUTATE line, "
                           "no revision bump",
              in.status == Result::Unsupported && out == Result::Unsupported && m.rec.mutates().empty() &&
                  m.d.state_revision() == rev);
    }
    {
        Remote m;
        m.t.clip.x1 = 3; m.t.clip.x2 = 4; m.t.clip.y1 = 5; m.t.clip.y2 = 6;
        const auto sp = m.d.clip_window(jnext::dbg::ClipLayer::Sprites);
        const jnext::dbg::ClipWindow none{};
        auto empty = [&](const jnext::dbg::ClipWindow& w) {
            return w.x1 == none.x1 && w.x2 == none.x2 && w.y1 == none.y1 && w.y2 == none.y2;
        };
        check("TGT-01-30", "non-local clip_window(Sprites) is the target's sprite clip; Layer2, Ula and Tilemap are empty",
              sp.x1 == 3 && sp.x2 == 4 && sp.y1 == 5 && sp.y2 == 6 &&
                  empty(m.d.clip_window(jnext::dbg::ClipLayer::Layer2)) &&
                  empty(m.d.clip_window(jnext::dbg::ClipLayer::Ula)) &&
                  empty(m.d.clip_window(jnext::dbg::ClipLayer::Tilemap)));
    }
}

// ── TGT-01-31..34: source maps on a facade with no machine ──────────────────

static const char* const kNextDevice =
    "|-1|-1|Z|pages.size:8192,pages.count:224,slots.count:8,"
    "slots.adr:0,8192,16384,24576,32768,40960,49152,57344\n";

// An SLD of x.asm: records at 0x8000 (line 1) and 0x8003 (line 2) on NR page 36, the
// page the fake maps at slot 4.
static std::string sld_text() {
    return std::string("|SLD.data.version|1\n") + "x.asm|1||0" + kNextDevice +
           "x.asm|1||0|36|32768|T|\n" + "x.asm|2||0|36|32771|T|\n";
}

static void write_file(const std::string& path, const std::string& text) {
    FILE* f = std::fopen(path.c_str(), "wb");
    if (f) {
        std::fwrite(text.data(), 1, text.size(), f);
        std::fclose(f);
    }
}

static void tgt01_source_rows() {
    {
        Remote m;
        const std::string dir = jtp::make_temp_dir("tgtsld");
        write_file(dir + "/x.sld", sld_text());
        const auto out = m.d.load_source_map(dir + "/x.sld", true, false, false);
        const auto* loc = m.d.source_location(0x8000);
        const auto* loc2 = m.d.source_location(0x8003);
        const bool resolved = loc && loc->line == 1 && loc->file == "x.asm" && loc2 && loc2->line == 2;
        // The same, with the identity check left for the first execution.
        Remote p;
        const auto pend = p.d.load_source_map(dir + "/x.sld", true, true, false);
        std::filesystem::remove_all(dir);
        check("TGT-01-31", "load_source_map of an SLD on a facade with no machine loads its records, and "
                           "source_location() resolves them through the target's slots (also with "
                           "verify_at_first_execution)",
              out.count == 2 && out.error.empty() && resolved && pend.count == 2,
              "count=" + std::to_string(out.count) + " " + out.error);
    }
    {
        Remote m;
        const std::string map = std::string(JNEXT_Z88DK_FIXTURE_DIR) + "/master/sccz80-debug/prog.map";
        const auto out = m.d.load_source_map(map, true, false, false);
        check("TGT-01-32", "load_source_map of a z88dk map on a facade with no machine loads (its space closure "
                           "reads through the target)",
              out.count > 0 && out.error.empty(), "count=" + std::to_string(out.count) + " " + out.error);
    }
    {
        Remote m;
        const std::string dir = jtp::make_temp_dir("tgtsld");
        write_file(dir + "/x.sld", sld_text());
        (void)m.d.load_source_map(dir + "/x.sld", true, false, false);
        const Result r = m.d.clear_source_map();
        std::filesystem::remove_all(dir);
        check("TGT-01-33", "clear_source_map empties the source map of a facade with no machine",
              r == Result::Ok && m.d.source_map().empty() && m.d.source_location(0x8000) == nullptr);
    }
    {
        Remote m;
        const std::string dir = jtp::make_temp_dir("tgtsld");
        write_file(dir + "/prog.nex", "x");
        write_file(dir + "/prog.sld", sld_text());
        const auto out = m.d.load_program_sidecars(dir + "/prog.nex");
        const auto* loc = m.d.source_location(0x8000);
        std::filesystem::remove_all(dir);
        check("TGT-01-34", "load_program_sidecars of a program with an SLD beside it attaches the SLD on a facade "
                           "with no machine",
              out.sources == 2 && loc && loc->line == 1, "sources=" + std::to_string(out.sources));
    }
}

// ── TGT-02 / TGT-03 / TGT-04: the capability model ──────────────────────────

static CapabilitySet all_but(std::initializer_list<jnext::dbg::Capability> lack) {
    CapabilitySet s = CapabilitySet::all();
    for (auto c : lack) s.set(c, false);
    return s;
}

static CapabilitySet served_set() {
    using jnext::dbg::Capability;
    CapabilitySet s;
    for (auto c : {Capability::Run, Capability::Pause, Capability::InstructionStep, Capability::RunToCursor,
                   Capability::ExecuteBreakpoints, Capability::Watchpoints, Capability::CommandsWhileRunning,
                   Capability::RegisterWrite, Capability::Memory, Capability::MemoryWhileRunning,
                   Capability::PhysicalMemory, Capability::MmuSlots, Capability::NextRegs,
                   Capability::Ports, Capability::SpriteData, Capability::SpritePaletteClip})
        s.set(c);
    return s;
}

// The served verbs, each with the reason it is refused when the one capability
// it needs is missing; every row below drives the same list.
struct ServedCalls {
    Result set_register, poke_cpu, poke_page, set_mmu_slot, nextreg_write, port_in, port_out, set_attr,
        write_pattern;
    Result peek_cpu, peek_page, peek_rom, peek_divmmc, attr_raw, palette;
};

static ServedCalls run_served(Remote& m) {
    ServedCalls r{};
    uint8_t b[4] = {};
    const uint8_t v[5] = {1, 2, 3, 4, 5};
    r.set_register   = m.d.set_register(m.a, RegId::A, 1);
    r.poke_cpu       = m.d.poke(m.a, MemSpace::cpu(), 0x9000, 1, v).status;
    r.poke_page      = m.d.poke(m.a, MemSpace::page(10), 0x10, 1, v).status;
    r.set_mmu_slot   = m.d.set_mmu_slot(m.a, 6, 0x30);
    r.nextreg_write  = m.d.nextreg_write(m.a, 0x15, 1);
    r.port_in        = m.d.port_in(m.a, 0x00FE).status;
    r.port_out       = m.d.port_out(m.a, 0x00FE, 1);
    r.set_attr       = m.d.set_sprite_attr_raw(m.a, 3, v, 5);
    r.write_pattern  = m.d.write_pattern_ram(m.a, 0, v, 2);
    r.peek_cpu       = m.d.peek(MemSpace::cpu(), 0x9000, 2, b).status;
    r.peek_page      = m.d.peek(MemSpace::page(10), 0x10, 2, b).status;
    r.peek_rom       = m.d.peek(MemSpace::rom(1), 0x10, 2, b).status;
    MemSpace dm;
    dm.kind = MemSpace::Kind::DivMmcRam;
    r.peek_divmmc    = m.d.peek(dm, 0x10, 2, b).status;
    r.attr_raw       = m.d.sprite_attr_raw(3).status;
    r.palette        = m.d.sprite_palette_rgb333(0, 1).status;
    return r;
}

static bool is_ok(Result r) { return r == Result::Ok; }
static bool is_un(Result r) { return r == Result::Unsupported; }

static void tgt02_rows() {
    using jnext::dbg::Capability;
    using jnext::dbg::CAPABILITY_COUNT;
    {
        Local m;
        bool all = m.dbg->capabilities() == CapabilitySet::all() && CAPABILITY_COUNT == 36;
        for (size_t c = 0; c < CAPABILITY_COUNT; ++c)
            all = all && m.dbg->why_unavailable(static_cast<Capability>(c)).empty();
        check("TGT-02-01", "a local facade has all 36 capabilities and why_unavailable() is empty for each", all);
    }
    {
        Remote m;   // the fake claims every capability
        check("TGT-02-02", "a target claiming every capability gets exactly the sixteen the facade serves over a target (the whole first group)",
              m.d.capabilities() == served_set() && m.d.capabilities().bits() == served_set().bits());
    }
    {
        Remote m;
        bool ok = true;
        for (size_t c = 0; c < CAPABILITY_COUNT; ++c) {
            const auto cap = static_cast<Capability>(c);
            const bool has = m.d.capabilities().has(cap);
            ok = ok && (has == m.d.why_unavailable(cap).empty());
        }
        check("TGT-02-03", "non-local: why_unavailable(c) is empty exactly for the capabilities the facade has",
              ok);
    }
    {
        Remote m;
        check("TGT-02-04", "non-local why_unavailable(Trace) is the section 11 reason, verbatim",
              m.d.why_unavailable(Capability::Trace) == "trace: local only");
    }
    {
        Remote m;
        m.t.caps = CapabilitySet{};
        const ServedCalls r = run_served(m);
        check("TGT-02-05", "a target with no capability: every served machine verb is Unsupported and the target is not called",
              is_un(r.set_register) && is_un(r.poke_cpu) && is_un(r.poke_page) && is_un(r.set_mmu_slot) &&
                  is_un(r.nextreg_write) && is_un(r.port_in) && is_un(r.port_out) && is_un(r.set_attr) &&
                  is_un(r.write_pattern) && is_un(r.peek_cpu) && is_un(r.peek_page) && is_un(r.peek_rom) &&
                  is_un(r.peek_divmmc) && is_un(r.attr_raw) && is_un(r.palette) && m.t.calls.empty(),
              std::to_string(m.t.calls.size()) + " calls");
    }
    {
        Remote m;
        m.t.caps = CapabilitySet{};
        m.t.validity = RegisterValidity{};
        const auto slots = m.d.mmu_slots();
        const jnext::dbg::SlotInfo none{};
        bool slots_empty = true;
        for (const auto& s : slots) slots_empty = slots_empty && s.nr_page == none.nr_page && s.space == none.space;
        const Z80Registers z = m.d.registers();
        check("TGT-02-06", "a target with no capability and no valid register: the direct queries return their empty values "
                           "and the target is not called",
              z.PC == 0 && z.AF == 0 && slots_empty && m.d.rom_select() == MemSpace::cpu() &&
                  m.d.nextreg_peek(0x15) == 0 && m.d.sprites().size() == jnext::dbg::SPRITE_COUNT &&
                  m.d.pattern_ram().empty() && m.d.sprite_clip().x2 == jnext::dbg::ClipWindow{}.x2 &&
                  m.d.source_page(0x8000) == MemSpace::cpu() && m.t.calls.empty(),
              std::to_string(m.t.calls.size()) + " calls");
    }
    {
        Remote m;
        m.t.caps = all_but({Capability::RegisterWrite});
        const ServedCalls r = run_served(m);
        check("TGT-02-07", "lacking only RegisterWrite: set_register is refused, every other served verb is forwarded",
              is_un(r.set_register) && is_ok(r.poke_cpu) && is_ok(r.poke_page) && is_ok(r.set_mmu_slot) &&
                  is_ok(r.nextreg_write) && is_ok(r.port_in) && is_ok(r.peek_cpu) && is_ok(r.peek_page) &&
                  !m.t.called("set_register"));
    }
    {
        Remote m;
        m.t.caps = all_but({Capability::Memory});
        const ServedCalls r = run_served(m);
        check("TGT-02-08", "lacking only Memory: peek and poke of the Cpu space are refused; Page and Rom are forwarded",
              is_un(r.poke_cpu) && is_un(r.peek_cpu) && is_ok(r.poke_page) && is_ok(r.peek_page) &&
                  is_ok(r.peek_rom) && is_ok(r.set_register));
    }
    {
        Remote m;
        m.t.caps = all_but({Capability::PhysicalMemory});
        const ServedCalls r = run_served(m);
        m.t.rom = MemSpace::rom(2);
        check("TGT-02-09", "lacking only PhysicalMemory: Page, Rom and DivMmcRam reads and Page writes are refused, "
                           "rom_select() is cpu(); the Cpu space is forwarded",
              is_un(r.poke_page) && is_un(r.peek_page) && is_un(r.peek_rom) && is_un(r.peek_divmmc) &&
                  m.d.rom_select() == MemSpace::cpu() && is_ok(r.peek_cpu) && is_ok(r.poke_cpu));
    }
    {
        Remote m;
        m.t.caps = all_but({Capability::MmuSlots});
        const ServedCalls r = run_served(m);
        check("TGT-02-10", "lacking only MmuSlots: mmu_slots() is the default, set_mmu_slot is refused and source_page falls back to cpu()",
              is_un(r.set_mmu_slot) && m.d.mmu_slots()[3].nr_page == jnext::dbg::SlotInfo{}.nr_page &&
                  m.d.source_page(0x6000) == MemSpace::cpu() && m.d.effective_page(0x6000) == 0 &&
                  !m.t.called("mmu_slots") &&
                  !m.t.called("set_mmu_slot") && is_ok(r.nextreg_write));
    }
    {
        Remote m;
        m.t.nr[0x15] = 9;
        m.t.caps = all_but({Capability::NextRegs});
        const ServedCalls r = run_served(m);
        check("TGT-02-11", "lacking only NextRegs: nextreg_peek() is 0 without a call and nextreg_write is refused",
              is_un(r.nextreg_write) && m.d.nextreg_peek(0x15) == 0 && !m.t.called("nextreg_read") &&
                  !m.t.called("nextreg_write") && is_ok(r.port_in));
    }
    {
        Remote m;
        m.t.caps = all_but({Capability::Ports});
        const ServedCalls r = run_served(m);
        check("TGT-02-12", "lacking only Ports: port_in and port_out are refused",
              is_un(r.port_in) && is_un(r.port_out) && !m.t.called("port_in") && !m.t.called("port_out") &&
                  is_ok(r.nextreg_write));
    }
    {
        Remote m;
        m.t.caps = all_but({Capability::SpriteData});
        const ServedCalls r = run_served(m);
        check("TGT-02-13", "lacking only SpriteData: the five sprite-data verbs are refused or empty",
              is_un(r.set_attr) && is_un(r.write_pattern) && is_un(r.attr_raw) && m.d.pattern_ram().empty() &&
                  m.d.sprites().size() == jnext::dbg::SPRITE_COUNT && !m.t.called("sprites") &&
                  !m.t.called("pattern_ram") && is_ok(r.palette));
    }
    {
        Remote m;
        m.t.caps = all_but({Capability::SpritePaletteClip});
        const ServedCalls r = run_served(m);
        check("TGT-02-14", "lacking only SpritePaletteClip: sprite_palette_rgb333 is refused and sprite_clip is the default",
              is_un(r.palette) && m.d.sprite_clip().x2 == jnext::dbg::ClipWindow{}.x2 &&
                  !m.t.called("sprite_clip") && is_ok(r.attr_raw));
    }

    {
        // The refusal order survives a missing capability: read-only refusals before the gate.
        MemSpace alt;
        alt.kind = MemSpace::Kind::AltRom;
        const uint8_t v = 1;
        bool ok = true;
        std::string seen;
        for (int variant = 0; variant < 2; ++variant) {
            Remote m;
            m.t.caps = variant == 0 ? CapabilitySet{} : all_but({Capability::PhysicalMemory});
            const auto rom = m.d.poke(m.a, MemSpace::rom(0), 0, 1, &v).status;
            const auto lo = m.d.poke(m.a, MemSpace::page(jnext::dbg::PAGE_SENTINEL_ROM_LO), 0, 1, &v).status;
            const auto hi = m.d.poke(m.a, MemSpace::page(jnext::dbg::PAGE_SENTINEL_ROM_HI), 0, 1, &v).status;
            const auto id = m.d.poke(m.a, alt, 0, 1, &v).status;
            ok = ok && rom == Result::RefusedReadOnly && lo == Result::RefusedReadOnly &&
                 hi == Result::RefusedReadOnly && id == Result::Unsupported && m.t.calls.empty();
            seen += std::to_string(m.t.calls.size()) + " ";
        }
        check("TGT-02-17", "without a capability (none, or only PhysicalMemory) poke(Rom) and poke(Page 0xFE / 0xFF) are "
                           "RefusedReadOnly and poke(AltRom) is Unsupported, before the gate, with zero target calls",
              ok, seen);
    }
    {
        // The non-local twin of TGT-LOC-07: argument faults are RefusedUnavailable, not Unsupported.
        Remote m;
        m.t.caps = CapabilitySet{};
        uint8_t b[5] = {};
        const uint8_t v[5] = {1, 2, 3, 4, 5};
        const bool ok =
            m.d.poke(m.a, MemSpace::cpu(), 0x9000, 1, nullptr).status == Result::RefusedUnavailable &&
            m.d.peek(MemSpace::cpu(), 0x9000, 1, nullptr).status == Result::RefusedUnavailable &&
            m.d.set_mmu_slot(m.a, 8, 0x30) == Result::RefusedUnavailable &&
            m.d.set_sprite_attr_raw(m.a, 3, v, 4) == Result::RefusedUnavailable &&
            m.d.set_sprite_attr_raw(m.a, static_cast<uint8_t>(jnext::dbg::SPRITE_COUNT), v, 5) ==
                Result::RefusedUnavailable &&
            m.d.sprite_attr_raw(static_cast<uint8_t>(jnext::dbg::SPRITE_COUNT)).status == Result::RefusedUnavailable &&
            m.d.write_pattern_ram(m.a, 0, nullptr, 1) == Result::RefusedUnavailable &&
            m.d.sprite_palette_rgb333(2, 0).status == Result::RefusedUnavailable;
        (void)b;
        check("TGT-02-18", "on a target with no capability, argument faults (null buffers, slot 8, a bad sprite index or "
                           "size, palette bank 2) are RefusedUnavailable, not Unsupported, with zero target calls",
              ok && m.t.calls.empty(), std::to_string(m.t.calls.size()) + " calls");
    }
    {
        Remote m;
        m.t.caps = all_but({Capability::Memory});
        m.t.ram[0x8000] = 0x3E;
        m.t.ram[0x8001] = 0x12;
        const auto dis = m.d.disassemble(0x8000, 2, nullptr);
        const int len = m.d.instruction_length(0x8000);
        const bool call = m.d.is_call_like(0x8000);
        check("TGT-02-19", "lacking only Memory: disassemble, instruction_length and is_call_like make no read call "
                           "(the bytes are 0)",
              !dis.empty() && dis[0].byte_count == 1 && len == 1 && !call && !m.t.called("read"),
              std::to_string(m.t.count("read")) + " reads");
    }
    {
        // D24: a dezogif session with no debuggee. No new capability bit.
        Remote m;
        m.t.caps = all_but({Capability::Run, Capability::InstructionStep, Capability::RunToCursor});
        m.t.why_text = "no program loaded: upload one";
        m.t.validity.set(RegisterValidity::Field::Core, false);
        const ServedCalls r = run_served(m);
        const Z80Registers z = m.d.registers();
        check("TGT-02-15", "a target with no debuggee: Run, InstructionStep and RunToCursor are unavailable with "
                           "'no program loaded: upload one', Core is invalid and registers() is zeros without a call, "
                           "while memory, NextREG, ports and the slots are still served",
              m.d.why_unavailable(Capability::Run) == "no program loaded: upload one" &&
                  m.d.why_unavailable(Capability::InstructionStep) == "no program loaded: upload one" &&
                  m.d.why_unavailable(Capability::RunToCursor) == "no program loaded: upload one" &&
                  !m.d.register_validity().valid(RegisterValidity::Field::Core) &&
                  m.d.register_validity().valid(RegisterValidity::Field::IM) && z.PC == 0 && z.AF == 0 &&
                  CAPABILITY_COUNT == 36 && is_ok(r.peek_cpu) && is_ok(r.set_mmu_slot) && is_ok(r.nextreg_write) &&
                  is_ok(r.poke_cpu) && is_ok(r.port_in) && m.d.capabilities().has(Capability::MmuSlots));
    }
    {
        // Every first-group bit a target claims is served (no "not served" answer exists), and a
        // missing one with no reason from the target says so.
        Remote m;
        m.t.caps = all_but({Capability::Pause});
        bool all_served = true;
        for (size_t c = 0; c <= static_cast<size_t>(Capability::SpritePaletteClip); ++c) {
            const auto cap = static_cast<Capability>(c);
            if (cap == Capability::Pause) continue;
            all_served = all_served && m.d.capabilities().has(cap) && m.d.why_unavailable(cap).empty();
        }
        check("TGT-02-16", "every first-group capability the target claims is served (InstructionStep and RunToCursor "
                           "included); Pause missing with no reason from the target: 'not available on this target'",
              all_served && !m.d.capabilities().has(Capability::Pause) &&
                  m.d.why_unavailable(Capability::Pause) == "not available on this target");
    }
    {
        Local m;
        const auto ti = m.dbg->target_info();
        check("TGT-03-01", "a local facade's target_info() is {Local, 'jnext', the version, 'local'}",
              ti.kind == jnext::dbg::TargetKind::Local && ti.name == "jnext" && ti.version == JNEXT_VERSION_STRING &&
                  ti.link == "local");
    }
    {
        Remote m;
        m.t.info_v.name = std::string(1 << 20, 'n') + "\nsecond line";
        m.t.info_v.version = "v\x01\x02";
        m.t.info_v.link = "tcp:127.0.0.1:14000";
        const auto ti = m.d.target_info();
        check("TGT-03-02", "a remote target reports Remote, and its identity strings come back verbatim "
                           "(a 1 MB name, an embedded newline, control characters)",
              ti.kind == jnext::dbg::TargetKind::Remote && ti.name == m.t.info_v.name &&
                  ti.version == m.t.info_v.version && ti.link == m.t.info_v.link);
    }
    {
        Local m;
        const auto v = m.dbg->register_validity();
        bool all = true;
        for (unsigned f = 0; f < static_cast<unsigned>(RegisterValidity::Field::Count); ++f)
            all = all && v.valid(static_cast<RegisterValidity::Field>(f));
        check("TGT-04-01", "a local facade's register_validity() has all 8 fields valid",
              all && v.bits == RegisterValidity::all().bits);
    }
    {
        Remote m;
        m.t.validity.bits = 0xFFFFFFFFu;   // a hostile mask with bits above Count
        check("TGT-04-02", "non-local register_validity() is the target's mask with the bits above Count dropped",
              m.d.register_validity().bits == RegisterValidity::all().bits);
        m.t.validity.bits = 0;
        m.t.validity.set(RegisterValidity::Field::Core).set(RegisterValidity::Field::IM);
        const auto v = m.d.register_validity();
        check("TGT-04-04", "non-local register_validity() carries the target's fields one by one (Core and IM only)",
              v.valid(RegisterValidity::Field::Core) && v.valid(RegisterValidity::Field::IM) &&
                  !v.valid(RegisterValidity::Field::IFF1) && !v.valid(RegisterValidity::Field::Memptr));
    }
    {
        Remote m;
        m.t.validity.set(RegisterValidity::Field::Core, false);
        const Z80Registers z = m.d.registers();
        check("TGT-04-03", "a target whose validity lacks Core: registers() is Z80Registers{} and the target's registers() is not called",
              z.PC == 0 && z.AF == 0 && !m.t.called("registers"));
    }
}

// ── TGT-05: run control, breakpoints and watchpoints over a target ──────────
//
// Oracle: the LOCAL facade's documented semantics (debugger_control.cpp, CTL-01/02 and
// SES-01; debugger_events.cpp, the subscription table; Debugger::state(), CTL-13). There
// is no VHDL counterpart.

/// Every push, with the paused ones kept whole.
struct StopListener : jnext::dbg::Listener {
    std::vector<jnext::dbg::PausedInfo> paused;
    int resumed = 0;
    void on_paused(const jnext::dbg::PausedInfo& p) override { paused.push_back(p); }
    void on_resumed(ClientId) override { ++resumed; }
    void on_reset(ResetKind) override {}
    void on_frame_ended(uint32_t) override {}
    void on_subscriptions_changed(jnext::dbg::EventKindMask) override {}
    void on_exit_requested(int) override {}
    void on_log(jnext::dbg::LogLevel, const std::string&) override {}
};

/// A Remote whose listener keeps the stops, primed and running: the next stop is an edge.
struct Running {
    FakeTarget    t;
    Debugger      d;
    StopListener  sl;
    ClientId      a = 0;
    Running() : d(t) {
        a = d.attach(client("A")).value;
        d.set_listener(a, &sl);
        d.pump(jnext::dbg::PumpBudget{});   // primes the edge detector on the paused fake
        d.run(a);
        d.pump(jnext::dbg::PumpBudget{});   // the Resumed edge
        sl.paused.clear();
        sl.resumed = 0;
        t.clear();
    }
    void stop(jnext::dbg::TargetStop::Why why, uint16_t addr, uint16_t page = jnext::dbg::PAGE_ANY,
              const char* text = "") {
        jnext::dbg::TargetStop ts;
        ts.why = why; ts.addr = addr; ts.page = page; ts.text = text;
        t.stops.push_back(ts);
    }
    void pump() { d.pump(jnext::dbg::PumpBudget{}); }
};

static jnext::dbg::Subscription exec_sub(uint16_t addr) {
    jnext::dbg::Subscription s;
    s.kind = jnext::dbg::EventKind::Execute;
    s.filter.lo = s.filter.hi = addr;
    return s;
}

static jnext::dbg::Subscription mem_sub(uint16_t lo, uint16_t hi, jnext::dbg::Access a) {
    jnext::dbg::Subscription s;
    s.kind = jnext::dbg::EventKind::Mem;
    s.filter.lo = lo;
    s.filter.hi = hi;
    s.access = a;
    return s;
}

static void tgt05_rows() {
    using jnext::dbg::Access;
    using jnext::dbg::Capability;
    using jnext::dbg::PauseReason;
    using jnext::dbg::TargetStop;
    {
        Remote m;                       // paused fake
        const Result r1 = m.d.run(m.a);
        const int resumed_once = m.t.count("resume");
        const Result r2 = m.d.run(m.a);  // now running: a no-op
        Remote nr;
        nr.t.caps = all_but({Capability::Run});
        const Result r3 = nr.d.run(nr.a);
        check("TGT-05-01", "run(): resume once on a paused target; Ok with no call on a running one; Unsupported "
                           "with no call when the target lacks Run",
              r1 == Result::Ok && resumed_once == 1 && r2 == Result::Ok && m.t.count("resume") == 1 &&
                  r3 == Result::Unsupported && nr.t.calls.empty());
    }
    {
        Remote m;                       // already paused
        const Result r1 = m.d.pause(m.a);
        const auto st = m.d.state();
        Remote np;
        np.t.caps = all_but({Capability::Pause});
        const Result r2 = np.d.pause(np.a);
        check("TGT-05-02", "pause(): reaches the target even when it is already paused; state() is User by the caller; "
                           "Unsupported with no call when the target lacks Pause",
              r1 == Result::Ok && m.t.count("pause") == 1 && st.pause_reason.kind == PauseReason::Kind::User &&
                  st.pause_reason.by == m.a && r2 == Result::Unsupported && np.t.calls.empty());
    }
    {
        Remote m;
        const auto a = m.d.subscribe(m.a, exec_sub(0x8000));
        const auto b = m.d.subscribe(m.a, exec_sub(0x8000));
        const int adds = m.t.count("add_breakpoint");
        m.d.unsubscribe(m.a, a.value);
        const int removes_after_one = m.t.count("remove_breakpoint");
        m.d.unsubscribe(m.a, b.value);
        check("TGT-05-03", "two Execute subscriptions on one address make one target breakpoint; removing one keeps it; "
                           "removing the other removes it by its handle",
              a.status == Result::Ok && b.status == Result::Ok && adds == 1 && removes_after_one == 0 &&
                  m.t.count("remove_breakpoint") == 1 && m.t.calls.back() == "remove_breakpoint(1)");
    }
    {
        Remote m;
        const ClientId b = m.d.attach(client("B")).value;
        const auto sa = m.d.subscribe(m.a, exec_sub(0x8000));
        jnext::dbg::Subscription tr = exec_sub(0x9000);
        tr.transient = true;
        m.d.subscribe(m.a, tr);
        m.d.subscribe(b, exec_sub(0xA000));
        m.t.clear();
        m.d.set_enabled(m.a, sa.value, false);
        const bool off = m.t.count("remove_breakpoint") == 1;
        m.t.clear();
        m.d.set_enabled(m.a, sa.value, true);
        const bool on = m.t.count("add_breakpoint") == 1 && m.t.calls[0] == "add_breakpoint(32768,65535)";
        m.t.clear();
        m.d.set_master_enabled(false);   // everything but the transient goes
        const bool master_off = m.t.count("remove_breakpoint") == 2 && m.t.count("add_breakpoint") == 0;
        m.t.clear();
        m.d.set_master_enabled(true);
        const bool master_on = m.t.count("add_breakpoint") == 2;
        m.t.clear();
        m.d.set_client_enabled(b, false);
        const bool client_off = m.t.count("remove_breakpoint") == 1;
        check("TGT-05-04", "the target mirrors the table: a disabled subscription is removed and re-added on enable; "
                           "master off removes all but the transient; a client switched off loses only its own",
              off && on && master_off && master_on && client_off);
    }
    {
        Remote m;
        jnext::dbg::Subscription range = exec_sub(0x8000);
        range.filter.hi = 0x8010;
        jnext::dbg::Subscription space = exec_sub(0x8000);
        space.filter.space = MemSpace::rom(0);
        jnext::dbg::Subscription pages = mem_sub(0x4000, 0x40FF, Access::ReadWrite);
        pages.filter.pages = {1, 2};
        jnext::dbg::Subscription bad_exec = exec_sub(0x8000);
        bad_exec.filter.page = 0xE0;
        jnext::dbg::Subscription bad_mem = mem_sub(0x4000, 0x40FF, Access::ReadWrite);
        bad_mem.filter.page = 0xFFFE;
        jnext::dbg::Subscription inverted = mem_sub(0x4100, 0x40FF, Access::ReadWrite);
        jnext::dbg::Subscription port;
        port.kind = jnext::dbg::EventKind::Port;
        port.filter.port_mask = 0x00FF;
        jnext::dbg::Subscription frame;
        frame.kind = jnext::dbg::EventKind::Frame;
        const Result got[] = {m.d.subscribe(m.a, range).status, m.d.subscribe(m.a, space).status,
                              m.d.subscribe(m.a, pages).status, m.d.subscribe(m.a, bad_exec).status,
                              m.d.subscribe(m.a, bad_mem).status, m.d.subscribe(m.a, inverted).status,
                              m.d.subscribe(m.a, port).status, m.d.subscribe(m.a, frame).status};
        const Result want[] = {Result::RefusedUnavailable, Result::RefusedUnavailable, Result::RefusedUnavailable,
                               Result::RefusedUnavailable, Result::RefusedUnavailable, Result::RefusedUnavailable,
                               Result::Unsupported, Result::Unsupported};
        bool all = true;
        for (size_t i = 0; i < 8; ++i) all = all && got[i] == want[i];
        check("TGT-05-05", "what a target cannot hold is refused before any target call and leaves the table alone: an "
                           "Execute range or space, Mem pages, page 0xE0, page 0xFFFE, an inverted range; Port and Frame "
                           "are Unsupported",
              all && m.t.calls.empty() && m.d.subscriptions(true).empty());
    }
    {
        Remote m;
        m.t.add_bp_status = Result::RefusedUnavailable;
        const Result r1 = m.d.subscribe(m.a, exec_sub(0x8000)).status;
        m.t.add_bp_status = Result::Unsupported;   // a link that is gone
        const Result r2 = m.d.subscribe(m.a, exec_sub(0x8001)).status;
        m.t.add_bp_status = Result::Ok;
        m.t.add_wp_status = Result::RefusedUnavailable;
        const Result r3 = m.d.subscribe(m.a, mem_sub(0x4000, 0x40FF, Access::Write)).status;
        check("TGT-05-06", "a target that refuses a breakpoint or watchpoint refuses the subscribe with its own status "
                           "(Unsupported for a lost link) and the table never holds the entry",
              r1 == Result::RefusedUnavailable && r2 == Result::Unsupported && r3 == Result::RefusedUnavailable &&
                  m.d.subscriptions(true).empty());
    }
    {
        Running m;
        const auto id = m.d.subscribe(m.a, exec_sub(0x8000));
        m.stop(TargetStop::Why::Breakpoint, 0x8000);
        m.pump();
        const auto st = m.d.state();
        check("TGT-05-07", "a Breakpoint stop on a subscription: one Paused with matched == [id]; state() is "
                           "Breakpoint{id, owner, addr}",
              m.sl.paused.size() == 1 && m.sl.paused[0].matched.size() == 1 &&
                  m.sl.paused[0].matched[0].event_id == id.value && m.sl.paused[0].matched[0].addr == 0x8000 &&
                  st.paused && st.pause_reason.kind == PauseReason::Kind::Breakpoint && st.pause_reason.id == id.value &&
                  st.pause_reason.by == m.a && st.pause_reason.addr == 0x8000 && m.t.count("resume") == 0);
    }
    {
        Running m;
        int evaluated = 0;
        bool answer = false;
        jnext::dbg::Subscription s = exec_sub(0x8000);
        s.condition = [&](const jnext::dbg::Event&, const Debugger&) { ++evaluated; return answer; };
        m.d.subscribe(m.a, s);
        m.t.clear();
        m.stop(TargetStop::Why::Breakpoint, 0x8000);
        m.pump();
        const bool first = evaluated == 1 && m.t.count("resume") == 1 && m.sl.paused.empty();
        answer = true;
        m.stop(TargetStop::Why::Breakpoint, 0x8000);
        m.pump();
        check("TGT-05-08", "a stop whose condition is false is resumed at once with no Paused; a later true one stops",
              first && evaluated == 2 && m.t.count("resume") == 1 && m.sl.paused.size() == 1);
    }
    {
        Running m;
        jnext::dbg::Subscription s = exec_sub(0x8000);
        s.condition = [](const jnext::dbg::Event&, const Debugger&) { return false; };
        m.d.subscribe(m.a, s);
        m.d.pause(m.a);
        m.t.clear();
        m.stop(TargetStop::Why::Breakpoint, 0x8000);
        m.pump();
        const auto st = m.d.state();
        check("TGT-05-09", "a pause() since the last resume wins: an unclaimed stop is not resumed and state() is User "
                           "by the caller",
              m.t.count("resume") == 0 && st.paused && st.pause_reason.kind == PauseReason::Kind::User &&
                  st.pause_reason.by == m.a);
    }
    {
        Running m;
        m.stop(TargetStop::Why::Other, 0x1234, jnext::dbg::PAGE_ANY, "T");
        m.pump();
        const auto st = m.d.state();
        m.t.clear();
        m.d.detach(m.a);
        check("TGT-05-10", "an Other stop is nobody's verb: state() is User with no owner and the remote's text; "
                           "detaching every client does not resume it",
              st.paused && st.pause_reason.kind == PauseReason::Kind::User &&
                  st.pause_reason.by == jnext::dbg::CLIENT_NONE && st.pause_reason.text == "T" &&
                  m.t.count("resume") == 0);
    }
    {
        Running m;
        jnext::dbg::Subscription once = exec_sub(0x8000);
        once.once = true;
        const auto o = m.d.subscribe(m.a, once);
        jnext::dbg::Subscription tr = exec_sub(0x9000);
        tr.transient = true;
        const auto t = m.d.subscribe(m.a, tr);
        m.t.clear();
        m.stop(TargetStop::Why::Breakpoint, 0x8000);
        m.pump();
        // handles: the once breakpoint was added first (1), the transient second (2)
        check("TGT-05-11", "a once subscription is removed from the target after its accepted hit, and a transient at the "
                           "stop",
              o.status == Result::Ok && t.status == Result::Ok && m.t.count("remove_breakpoint") == 2 &&
                  m.t.calls[0] == "remove_breakpoint(1)" && m.t.calls[1] == "remove_breakpoint(2)" &&
                  m.sl.paused.size() == 1);
    }
    {
        Running m;
        const auto w = m.d.subscribe(m.a, mem_sub(0x4000, 0x40FF, Access::Write));
        m.stop(TargetStop::Why::WatchWrite, 0x4010, 5);
        m.pump();
        const auto st = m.d.state();
        const bool hit = m.sl.paused.size() == 1 && m.sl.paused[0].matched.size() == 1 &&
                         st.pause_reason.kind == PauseReason::Kind::Watch && st.pause_reason.id == w.value &&
                         st.pause_reason.addr == 0x4010 && st.pause_reason.access == Access::Write;
        m.d.run(m.a);
        m.t.clear();
        m.stop(TargetStop::Why::WatchRead, 0x4010, 5);
        m.pump();
        check("TGT-05-12", "a watch stop inside a write watch's range is Watch{id, addr, Write}; a read of a write-only "
                           "watch matches nothing and is resumed",
              hit && m.t.count("resume") == 1 && m.sl.paused.size() == 1);
    }
    {
        Remote m;
        m.d.pause(m.a);
        m.t.clear();
        m.d.detach(m.a);
        const bool released = m.t.count("resume") == 1;
        Remote n;
        const ClientId b = n.d.attach(client("B")).value;
        n.d.pause(n.a);
        n.t.clear();
        n.d.detach(n.a);
        const auto st = n.d.state();
        // A target that lacks Run is never resumed by a detach either.
        Remote nr;
        nr.t.caps = all_but({Capability::Run});
        nr.d.pause(nr.a);
        nr.t.clear();
        nr.d.detach(nr.a);
        check("TGT-05-13", "SES-01 over a target: the pausing client's detach resumes when it was the last arming "
                           "client, and hands the pause to the one that remains otherwise; a target without Run is "
                           "not resumed",
              released && n.t.count("resume") == 0 && st.paused && st.pause_reason.by == b &&
                  nr.t.count("resume") == 0);
    }
    {
        Running m;
        jnext::dbg::Subscription never = exec_sub(0x8000);
        never.condition = [](const jnext::dbg::Event&, const Debugger&) { return false; };
        m.d.subscribe(m.a, never);
        const auto real = m.d.subscribe(m.a, exec_sub(0x9000));
        m.t.clear();
        m.stop(TargetStop::Why::Breakpoint, 0x8000);
        m.stop(TargetStop::Why::Breakpoint, 0x9000);
        m.pump();
        const bool one = m.sl.paused.size() == 1 && m.sl.paused[0].matched.size() == 1 &&
                         m.sl.paused[0].matched[0].event_id == real.value && m.t.count("resume") == 1 &&
                         m.sl.resumed == 0;
        // Still stopped at the end of the pump before, a resumed-at-once stop and a real one in the next:
        // the machine moved in between, so that is a second Paused, and only the resume count shows it.
        m.stop(TargetStop::Why::Breakpoint, 0x8000);
        m.stop(TargetStop::Why::Breakpoint, 0x9000);
        m.pump();
        check("TGT-05-14", "a stop resumed at once and a real stop in one pump give exactly one Paused (and no Resumed "
                           "for the one nobody saw); the same pair again while still stopped gives a second",
              one && m.sl.paused.size() == 2 && m.t.count("resume") == 2 && m.sl.resumed == 0);
    }
    {
        Local m;
        jnext::dbg::LocalTarget lt(m.emu);
        jnext::dbg::TargetStop ts;
        const auto bp = lt.add_breakpoint(0x8000, jnext::dbg::PAGE_ANY);
        const auto wp = lt.add_watchpoint(0x4000, 0x40FF, jnext::dbg::PAGE_ANY, Access::Write);
        check("TGT-05-15", "a LocalTarget answers the seven TGT-05 primitives Unsupported or false: the local facade has "
                           "its own stop machinery",
              lt.resume(jnext::dbg::Temporaries{}) == Result::Unsupported && lt.pause() == Result::Unsupported && !lt.take_stop(ts) &&
                  bp.status == Result::Unsupported && wp.status == Result::Unsupported &&
                  lt.remove_breakpoint(1) == Result::Unsupported && lt.remove_watchpoint(1) == Result::Unsupported);
    }
    {
        Remote m;
        const auto w = m.d.subscribe(m.a, mem_sub(0x0000, 0xFFFF, Access::ReadWrite));
        const bool two = m.t.count("add_watchpoint") == 2 && m.t.calls[0] == "add_watchpoint(0,32767,65535,3)" &&
                         m.t.calls[1] == "add_watchpoint(32768,65535,65535,3)";
        m.t.clear();
        m.d.unsubscribe(m.a, w.value);
        check("TGT-05-16", "a full-range Mem watch is two target watches (0-0x7FFF, 0x8000-0xFFFF), both removed when "
                           "it goes",
              w.status == Result::Ok && two && m.t.count("remove_watchpoint") == 2);
    }
}

// ── TGT-07: the build match of a program's sources on a facade over a target (GH #519) ──
//
// Oracle: the facade contract of the epic's design (plan section 11, "Overlays in the fetch
// identity", "Source tab, line breakpoints", "Build match") and the NEX format spec, whose bank
// layout the fixtures below write by hand: banks in the order 5, 2, 0, 1, 3, 4, 6 ... 111, bank N
// holding the 8 KB pages 2N and 2N+1. The target is a FakeTarget holding the program's pages.

static std::vector<uint8_t> t7_bank(int bank) {
    std::vector<uint8_t> v(16384);
    for (size_t i = 0; i < v.size(); ++i)
        // The two 8 KB halves differ (i >> 13), so a half taken from the wrong place cannot match.
        v[i] = static_cast<uint8_t>((i * 7u + (i >> 8) * 3u + (i >> 13) * 29u + static_cast<unsigned>(bank) * 13u + 1u) & 0xFF);
    return v;
}

static std::vector<int> t7_order() {
    std::vector<int> o = {5, 2, 0, 1, 3, 4};
    for (int b = 6; b < 112; ++b) o.push_back(b);
    return o;
}

/// A NEX holding `banks` (V1.2, no screen), written in the spec's order.
static void t7_write_nex(const std::string& path, const std::vector<int>& banks) {
    std::vector<uint8_t> f(512, 0);
    std::memcpy(f.data(), "NextV1.2", 8);
    f[9] = static_cast<uint8_t>(banks.size());
    f[12] = 0x00; f[13] = 0xFF;
    f[14] = 0x00; f[15] = 0x80;
    for (int b : banks) f[18 + static_cast<size_t>(b)] = 1;
    for (int b : t7_order()) {
        if (std::find(banks.begin(), banks.end(), b) == banks.end()) continue;
        const auto p = t7_bank(b);
        f.insert(f.end(), p.begin(), p.end());
    }
    FILE* fp = std::fopen(path.c_str(), "wb");
    if (fp) {
        std::fwrite(f.data(), 1, f.size(), fp);
        std::fclose(fp);
    }
}

/// The target holds `banks` as t7_write_nex() wrote them, and the flat CPU view shows bank 18 at 0x8000.
static void t7_fill(FakeTarget& t, const std::vector<int>& banks) {
    for (int b : banks) {
        const auto p = t7_bank(b);
        t.page_ram[static_cast<uint8_t>(b * 2)]     = std::vector<uint8_t>(p.begin(), p.begin() + 8192);
        t.page_ram[static_cast<uint8_t>(b * 2 + 1)] = std::vector<uint8_t>(p.begin() + 8192, p.end());
    }
    if (std::find(banks.begin(), banks.end(), 18) != banks.end()) {
        const auto p = t7_bank(18);
        std::memcpy(t.ram + 0x8000, p.data(), 16384);
    }
}

/// An SLD with one trace per (page, address), numbered from line 1, and `extra` header lines.
static std::string t7_sld(const std::vector<std::pair<int, int>>& at, const std::string& extra = {},
                          const char* device = nullptr) {
    std::string s = "|SLD.data.version|1\n" + extra +
                    std::string("x.asm|1||0") + (device ? device : kNextDevice);
    int line = 1;
    for (const auto& pa : at)
        s += "x.asm|" + std::to_string(line++) + "||0|" + std::to_string(pa.first) + "|" +
             std::to_string(pa.second) + "|T|\n";
    return s;
}

static bool t7_has(const std::string& hay, const char* needle) { return hay.find(needle) != std::string::npos; }

static std::string t7_read_status(const FakeTarget& t, int& cpu, int& page) {
    cpu = page = 0;
    for (const auto& r : t.reads) (r.space.kind == MemSpace::Kind::Cpu ? cpu : page)++;
    return std::to_string(cpu) + " cpu, " + std::to_string(page) + " page reads";
}

static void t7_copy_dir(const std::string& from, const std::string& to, bool bins) {
    namespace fs = std::filesystem;
    for (const auto& e : fs::directory_iterator(from)) {
        if (!bins && e.path().extension() == ".bin") continue;
        fs::copy_file(e.path(), fs::path(to) / e.path().filename(), fs::copy_options::overwrite_existing);
    }
}

static void tgt07_rows() {
    namespace fs = std::filesystem;
    const std::vector<std::pair<int, int>> two = {{36, 0x8000}, {37, 0xA000}};
    const std::string fix = std::string(JNEXT_Z88DK_FIXTURE_DIR) + "/master/";

    {   // TGT-07-01
        Remote m;
        const std::string dir = jtp::make_temp_dir("t7a");
        t7_write_nex(dir + "/prog.nex", {18});
        write_file(dir + "/prog.sld", t7_sld(two));
        t7_fill(m.t, {18});
        const auto first = m.d.load_program_sidecars(dir + "/prog.nex");
        m.t.caps = all_but({jnext::dbg::Capability::Run});
        m.t.why_text = "no program loaded: upload one";
        m.t.validity = RegisterValidity{};
        m.t.clear();
        const auto r = m.d.load_program_sidecars(dir + "/prog.nex");
        const bool quiet = m.t.count("read") == 0 && m.t.count("mmu_slots") == 0;
        const bool gone = m.d.source_map().empty();
        m.t.caps = CapabilitySet::all();
        m.t.validity = RegisterValidity::all();
        const auto again = m.d.load_program_sidecars(dir + "/prog.nex");
        // The refused call also forgot the program: a hand load after it is judged against no file,
        // never against the one loaded before.
        m.t.caps = all_but({jnext::dbg::Capability::Run});
        m.t.validity = RegisterValidity{};
        const auto other = m.d.load_program_sidecars(dir + "/other.nex");
        m.t.caps = CapabilitySet::all();
        m.t.validity = RegisterValidity::all();
        const auto hand = m.d.load_source_map(dir + "/prog.sld", false, false, false);
        fs::remove_all(dir);
        check("TGT-07-01", "no debuggee (no Core): load_program_sidecars loads nothing, reads nothing, says why and drops the "
                           "previous program's sources and its program file; once there is state the same call attaches",
              first.sources == 2 && r.sources == -1 && r.symbols == -1 &&
                  t7_has(r.problem, "no program loaded: upload one") && quiet && gone && again.sources == 2 &&
                  other.sources == -1 && hand.count == 2 && !hand.identity.has_value() &&
                  !t7_has(hand.identity_note, "prog.nex"),
              r.problem + " | " + hand.identity_note);
    }
    {   // TGT-07-02
        Remote m;
        const std::string dir = jtp::make_temp_dir("t7b");
        write_file(dir + "/x.sld", t7_sld(two));
        m.t.caps = all_but({jnext::dbg::Capability::Run});
        m.t.why_text = "no program loaded: upload one";
        m.t.validity = RegisterValidity{};
        m.t.clear();
        const auto r = m.d.load_source_map(dir + "/x.sld", true, false, false);
        fs::remove_all(dir);
        check("TGT-07-02", "no debuggee: load_source_map is refused with the reason, count -1, nothing read",
              r.count < 0 && t7_has(r.error, "no program loaded: upload one") && m.t.reads.empty() &&
                  m.t.count("mmu_slots") == 0,
              r.error);
    }
    {   // TGT-07-03
        Remote m;
        const std::string dir = jtp::make_temp_dir("t7c");
        t7_write_nex(dir + "/prog.nex", {18, 20});
        write_file(dir + "/x.sld", t7_sld({{36, 0x8000}, {40, 0xA000}}));
        t7_fill(m.t, {18, 20});
        m.t.caps = all_but({jnext::dbg::Capability::PhysicalMemory});
        const auto side = m.d.load_program_sidecars(dir + "/prog.nex");   // no sld named prog: sets the file
        m.t.clear();
        const auto r = m.d.load_source_map(dir + "/x.sld", false, false, false);
        int cpu = 0, page = 0;
        const std::string what = t7_read_status(m.t, cpu, page);
        const bool one = cpu == 1 && page == 0 && m.t.reads[0].addr == 0x8000 && m.t.reads[0].n == 0x2000;
        fs::remove_all(dir);
        (void)side;
        check("TGT-07-03", "no PhysicalMemory: the page a slot shows is read through ONE CPU read at its slot, a page mapped "
                           "nowhere is never read or paged in and is named in the note; the verdict is a match",
              r.count == 2 && r.error.empty() && one && m.t.count("set_mmu_slot") == 0 &&
                  t7_has(r.identity_note, "matches 'prog.nex'") && t7_has(r.identity_note, "P28"),
              what + " | " + r.error + " | " + r.identity_note);
    }
    {   // TGT-07-04
        Remote m;
        const std::string dir = jtp::make_temp_dir("t7d");
        t7_write_nex(dir + "/prog.nex", {18});
        const auto bank = t7_bank(18);
        const std::string sha = sdcard::sha256_hex(bank);
        write_file(dir + "/prog.sld",
                   t7_sld(two, "||program.name:prog\n||program.sha256:" + sha + "\n||program.org:32768\n||program.size:16384\n"));
        t7_fill(m.t, {18});
        m.t.clear();
        const auto r = m.d.load_program_sidecars(dir + "/prog.nex");
        int cpu = 0, page = 0;
        const std::string what = t7_read_status(m.t, cpu, page);
        fs::remove_all(dir);
        check("TGT-07-04", "with PhysicalMemory a match costs exactly one read per page holding code and one CPU read for an "
                           "SLD SHA-256 span: no byte-at-a-time reads",
              r.sources == 2 && cpu == 1 && page == 2 && m.t.reads.size() == 3, what + " | " + r.problem);
    }
    {   // TGT-07-05
        Remote m;
        const std::string dir = jtp::make_temp_dir("t7e");
        t7_write_nex(dir + "/prog.nex", {18});
        write_file(dir + "/prog.sld", t7_sld(two));
        t7_fill(m.t, {18});
        const auto ok = m.d.load_program_sidecars(dir + "/prog.nex");
        m.t.page_ram[37][0x123] ^= 0xFF;
        const auto bad = m.d.load_program_sidecars(dir + "/prog.nex");
        fs::remove_all(dir);
        check("TGT-07-05", "a NEX with bank 18 and an SLD over pages 36 and 37: the matching target attaches; one flipped byte in "
                           "the ODD page refuses the map whole (sources and symbols -1) and names P25+$0123",
              ok.sources == 2 && bad.sources == -1 && bad.symbols == -1 &&
                  t7_has(bad.problem, "is not the build these sources describe") && t7_has(bad.problem, "P25+$0123") &&
                  m.d.source_map().empty(),
              bad.problem);
    }
    {   // TGT-07-06
        Remote m;
        const std::string dir = jtp::make_temp_dir("t7f");
        t7_write_nex(dir + "/prog.nex", {2});
        // Page 4 at $9FF0 ends at the slot ($A000); a second trace at $A000 in the same page is adjacent, so
        // the two ranges merge into one span that reaches past the slot into another slot's page.
        write_file(dir + "/prog.sld", t7_sld({{4, 0x9FF0}, {4, 0xA000}}));
        t7_fill(m.t, {2});
        m.t.page_ram[4][0] ^= 0xFF;   // what a wrap at the slot end would compare
        const auto wrap = m.d.load_program_sidecars(dir + "/prog.nex");
        m.t.page_ram[4][0] ^= 0xFF;
        m.t.page_ram[4][0x1FFF] ^= 0xFF;
        const auto inside = m.d.load_program_sidecars(dir + "/prog.nex");
        fs::remove_all(dir);
        // A page read past 8 KB is refused by a real target (the fake wraps it): none may be asked for.
        bool in_page = !m.t.reads.empty();
        for (const auto& rd : m.t.reads)
            if (rd.space.kind == MemSpace::Kind::Page && rd.addr + rd.n > 0x2000u) in_page = false;
        check("TGT-07-06", "a span that reaches past its 8 KB slot is clipped there: no page read goes past $2000, a difference "
                           "at page offset 0 (a wrap's byte) is not reported, one at $1FFF is",
              in_page && wrap.sources == 2 && inside.sources == -1 && t7_has(inside.problem, "P04+$1FFF"), inside.problem);
    }
    {   // TGT-07-07
        Remote m;
        const std::string dir = jtp::make_temp_dir("t7g");
        t7_write_nex(dir + "/prog.nex", {18});
        write_file(dir + "/x.sld", t7_sld({{36, 0x8000}, {40, 0xA000}}));
        t7_fill(m.t, {18});
        (void)m.d.load_program_sidecars(dir + "/prog.nex");
        const auto r = m.d.load_source_map(dir + "/x.sld", false, false, false);
        fs::remove_all(dir);
        check("TGT-07-07", "code in a page the NEX does not hold is not compared (never a mismatch): the map attaches and the "
                           "note names the page",
              r.count == 2 && r.error.empty() && t7_has(r.identity_note, "P28") &&
                  t7_has(r.identity_note, "matches 'prog.nex'"),
              r.error + " | " + r.identity_note);
    }
    {   // TGT-07-08
        Remote m;
        const auto r = m.d.load_source_map(fix + "sccz80-dot/prog.map", true, false, false);
        check("TGT-07-08", "a dot command's map is refused on a target (it runs from DivMMC RAM, which a target does not show), "
                           "before any read",
              r.count < 0 && t7_has(r.error, "DivMMC RAM") && m.t.reads.empty(), r.error);
    }
    {   // TGT-07-09
        Remote m;
        const std::string dir = jtp::make_temp_dir("t7h");
        fs::create_directory(dir + "/prog.nex");
        write_file(dir + "/prog.sld", t7_sld(two));
        const auto as_dir = m.d.load_program_sidecars(dir + "/prog.nex");
        fs::remove_all(dir + "/prog.nex");
        write_file(dir + "/prog.nex", std::string(600, '\0'));
        const auto junk = m.d.load_program_sidecars(dir + "/prog.nex");
        fs::remove_all(dir);
        check("TGT-07-09", "a program path that is a directory, or a 600-byte file that is no NEX, is not compared and does not "
                           "refuse or hang: the sidecars attach",
              as_dir.sources == 2 && junk.sources == 2, as_dir.problem + " | " + junk.problem);
    }
    {   // TGT-07-10
        Remote m;
        const std::string dir = jtp::make_temp_dir("t7i");
        t7_write_nex(dir + "/PROG.NEX", {18});
        write_file(dir + "/PROG.sld", t7_sld(two));
        t7_fill(m.t, {18});
        m.t.page_ram[36][5] ^= 0xFF;
        const auto r = m.d.load_program_sidecars(dir + "/PROG.NEX");
        fs::remove_all(dir);
        check("TGT-07-10", "PROG.NEX (upper case) is judged as a NEX: a flipped byte is caught",
              r.sources == -1 && t7_has(r.problem, "P24+$0005"), r.problem);
    }
    {   // TGT-07-11
        Running m;
        using jnext::dbg::MemSpace;
        auto in_page = [](uint8_t page, uint16_t filter_page = jnext::dbg::PAGE_ANY) {
            jnext::dbg::Subscription s = exec_sub(0x8000);
            s.filter.space = MemSpace::page(page);
            s.filter.page = filter_page;
            return s;
        };
        const auto ok = m.d.subscribe(m.a, in_page(20));
        const bool armed = m.t.count("add_breakpoint") == 1 && m.t.calls[0] == "add_breakpoint(32768,20)";
        m.t.clear();
        jnext::dbg::Subscription rom = exec_sub(0x8000);
        rom.filter.space = MemSpace::rom(0);
        jnext::dbg::Subscription dmm = exec_sub(0x8000);
        dmm.filter.space = MemSpace::divmmc_ram(0);
        const Result got[] = {m.d.subscribe(m.a, rom).status, m.d.subscribe(m.a, dmm).status,
                              m.d.subscribe(m.a, in_page(0xE0)).status, m.d.subscribe(m.a, in_page(20, 21)).status};
        bool refused = true;
        for (const Result r : got) refused = refused && r == Result::RefusedUnavailable;
        refused = refused && m.t.calls.empty();
        m.stop(jnext::dbg::TargetStop::Why::Breakpoint, 0x8000, 20);
        m.pump();
        const bool hit = m.sl.paused.size() == 1 && m.sl.paused[0].matched.size() == 1 &&
                         m.sl.paused[0].matched[0].event_id == ok.value;
        Running w;
        (void)w.d.subscribe(w.a, in_page(20));
        w.stop(jnext::dbg::TargetStop::Why::Breakpoint, 0x8000, 21);
        w.pump();
        check("TGT-07-11", "Execute in a Page space is DZRP's bank+1 of that page; ROM, DivMMC RAM, page 0xE0 and a page that "
                           "disagrees with the filter's own are refused with no call; a stop in that page matches, a stop in "
                           "another is resumed",
              ok.status == Result::Ok && armed && refused && hit && w.sl.paused.empty() && w.t.count("resume") == 1);
    }
    {   // TGT-07-12
        Remote m;
        const std::string dir = jtp::make_temp_dir("t7j");
        write_file(dir + "/a.sld", "|SLD.data.version|1\nx.asm|1||0" + std::string(kNextDevice) +
                                       "x.asm|5||0|36|32768|T|\nx.asm|5||0|37|40976|T|\n");
        const auto la = m.d.load_source_map(dir + "/a.sld", true, false, false);
        m.t.clear();
        jnext::dbg::Subscription like;
        like.kind = jnext::dbg::EventKind::Execute;
        const auto g = m.d.subscribe_source_line(m.a, "x.asm:5", like);
        const bool both = g.status == Result::Ok && m.t.count("add_breakpoint") == 2 &&
                          m.t.calls[0] == "add_breakpoint(32768,36)" && m.t.calls[1] == "add_breakpoint(40976,37)" &&
                          m.d.subscriptions(true).size() == 2;
        // The target refuses every breakpoint: the group is refused whole and nothing is left in the table.
        Remote r;
        (void)r.d.load_source_map(dir + "/a.sld", true, false, false);
        r.t.add_bp_status = Result::RefusedUnavailable;
        const auto g2 = r.d.subscribe_source_line(r.a, "x.asm:5", like);
        // A target with no execute breakpoints: Unsupported, no call.
        Remote u;
        (void)u.d.load_source_map(dir + "/a.sld", true, false, false);
        u.t.caps = all_but({jnext::dbg::Capability::ExecuteBreakpoints});
        u.t.clear();
        const auto g3 = u.d.subscribe_source_line(u.a, "x.asm:5", like);
        fs::remove_all(dir);
        check("TGT-07-12", "a source line on a target arms each start, page-qualified; a target that refuses them refuses the group "
                           "whole and leaves no entry; one with no execute breakpoints is Unsupported with no call",
              la.count == 2 && both && g2.status == Result::RefusedUnavailable && r.d.subscriptions(true).empty() &&
                  g3.status == Result::Unsupported && u.t.calls.empty(),
              "la=" + std::to_string(la.count) + " calls=" + std::to_string(m.t.calls.size()) + " g2=" +
                  std::to_string(static_cast<int>(g2.status)) + " g3=" + std::to_string(static_cast<int>(g3.status)));
    }
    {   // TGT-07-13
        namespace dbgns = jnext::dbg;
        const std::string src = fix + "sccz80-debug";
        const std::string dir = jtp::make_temp_dir("t7k");
        t7_copy_dir(src, dir, /*bins=*/false);
        Emulator emu;
        EmulatorConfig cfg;
        cfg.type = MachineType::ZXN_ISSUE2;
        cfg.rewind_buffer_frames = 0;
        emu.init(cfg);
        const bool loaded = emulator_apply_load(emu, dir + "/prog.nex", false);
        // A code byte changed first: with no section binaries nothing on the local machine looks at the NEX.
        emu.mmu().write(0x8C92, static_cast<uint8_t>(emu.mmu().read(0x8C92) ^ 0xFF));
        bool attached = false;
        std::string no_bins_problem;
        {
            Debugger d(emu);
            const auto no_bins = d.load_program_sidecars(dir + "/prog.nex");
            attached = no_bins.sources > 0 && no_bins.problem.empty();
            no_bins_problem = no_bins.problem;
        }
        Debugger d2(emu);
        const auto bins = d2.load_program_sidecars(src + "/prog.nex");
        fs::remove_all(dir);
        check("TGT-07-13", "the LOCAL facade is unchanged: a z88dk map without section binaries attaches with no check against "
                           "the NEX, one with binaries over a changed code byte is refused with the local text",
              loaded && attached && bins.sources == -1 &&
                  t7_has(bins.problem, "the loaded program's bytes differ from its binary identity") &&
                  !t7_has(bins.problem, "target"),
              no_bins_problem + " | " + bins.problem);
    }
    {   // TGT-07-14
        Remote m;
        const std::string dir = jtp::make_temp_dir("t7l");
        t7_write_nex(dir + "/prog.nex", {18});
        write_file(dir + "/mine.sld", t7_sld(two));
        write_file(dir + "/prog.sld", t7_sld(two));
        t7_fill(m.t, {18});
        m.t.page_ram[36][9] ^= 0xFF;
        const auto user = m.d.load_source_map(dir + "/mine.sld", true, false, false);
        const auto side = m.d.load_program_sidecars(dir + "/prog.nex");
        const auto st = m.d.source_map_status();
        const bool null_loc = m.d.source_location(0x8000) == nullptr;
        fs::remove_all(dir);
        check("TGT-07-14", "the user's map is judged when a program is loaded on a target: against a different build it goes "
                           "Stale with the target's reason and resolves no line",
              user.count == 2 && side.sources == -1 && st.by_user &&
                  st.state == Debugger::SourceMapStatus::State::Stale &&
                  t7_has(st.reason, "is not the build these sources describe") && null_loc,
              st.reason);
    }
    {   // TGT-07-15
        Remote m;
        const std::string dir = jtp::make_temp_dir("t7m");
        t7_write_nex(dir + "/prog.nex", {18});
        write_file(dir + "/prog.sld", t7_sld(two));
        t7_fill(m.t, {18});
        m.t.page_ram[36][3] ^= 0xFF;
        const auto side = m.d.load_program_sidecars(dir + "/prog.nex");
        const auto no = m.d.load_source_map(dir + "/prog.sld", false, false, false);
        const auto yes = m.d.load_source_map(dir + "/prog.sld", true, false, false);
        const auto* loc = m.d.source_location(0x8000);
        fs::remove_all(dir);
        check("TGT-07-15", "the confirm path: after a refused sidecar load the hand load is refused with identity false and the "
                           "target's reason; accepting it attaches and its lines resolve",
              side.sources == -1 && no.count < 0 && no.identity.has_value() && !*no.identity &&
                  t7_has(no.error, "is not the build these sources describe") && yes.count == 2 && loc && loc->line == 1,
              no.error);
    }
    {   // TGT-07-16
        Remote m;
        const std::string dir = jtp::make_temp_dir("t7n");
        t7_copy_dir(fix + "sccz80-debug", dir, /*bins=*/true);
        fs::rename(dir + "/prog.nex", dir + "/prog.nex.keep");
        write_file(dir + "/prog.tap", "x");
        NexLoader nex;
        const bool loaded = nex.load(dir + "/prog.nex.keep");
        for (int b = 0; b < 112; ++b)
            if (const uint8_t* d = loaded ? nex.bank_data(b) : nullptr) {
                m.t.page_ram[static_cast<uint8_t>(b * 2)]     = std::vector<uint8_t>(d, d + 8192);
                m.t.page_ram[static_cast<uint8_t>(b * 2 + 1)] = std::vector<uint8_t>(d + 8192, d + 16384);
            }
        for (int s = 4; s < 6; ++s) {   // the NEX's own map: bank 2 at $8000
            m.t.slots[static_cast<size_t>(s)].nr_page = m.t.slots[static_cast<size_t>(s)].effective_page =
                static_cast<uint8_t>(s);
            m.t.slots[static_cast<size_t>(s)].space = MemSpace::page(static_cast<uint8_t>(s));
        }
        const auto tape = m.d.load_program_sidecars(dir + "/prog.tap");
        const auto st = m.d.source_map_status();
        const auto hand = m.d.load_source_map(dir + "/prog.map", true, /*verify_at_first_execution=*/true, false);
        fs::remove_all(dir);
        check("TGT-07-16", "a tape program (or verify_at_first_execution) on a target is judged at once, never pending: the "
                           "map's section binaries match the target",
              loaded && tape.sources > 0 && !tape.sources_pending && !st.pending && hand.count > 0 && !hand.pending &&
                  hand.identity.has_value() && *hand.identity,
              tape.problem + " | " + hand.error);
    }
    {   // TGT-07-17
        Remote m;
        const std::string dir = jtp::make_temp_dir("t7o");
        write_file(dir + "/x.sld", t7_sld(two));
        t7_write_nex(dir + "/prog", {18});            // no extension: the content says it is a NEX
        t7_fill(m.t, {18});
        m.t.page_ram[36][9] ^= 0xFF;
        (void)m.d.load_program_sidecars(dir + "/prog");
        const auto bare = m.d.load_source_map(dir + "/x.sld", false, false, false);
        t7_write_nex(dir + "/prog.sna", {18});        // a NEX's bytes under a snapshot's name: that loader owns it
        (void)m.d.load_program_sidecars(dir + "/prog.sna");
        const auto snap = m.d.load_source_map(dir + "/x.sld", false, false, false);
        fs::remove_all(dir);
        check("TGT-07-17", "a program with no extension is judged as a NEX by its content (a flipped byte is caught); a NEX's bytes "
                           "under an extension another loader owns are not",
              bare.count < 0 && bare.identity.has_value() && !*bare.identity && snap.count == 2 &&
                  !t7_has(snap.identity_note, "matches"),
              bare.error + " | " + snap.identity_note);
    }
    {   // TGT-07-18
        Remote m;
        const std::string dir = jtp::make_temp_dir("t7p");
        t7_write_nex(dir + "/prog.nex", {18});
        write_file(dir + "/x.sld", t7_sld(two));
        t7_fill(m.t, {18});
        (void)m.d.load_program_sidecars(dir + "/prog.nex");
        m.t.short_by = 1;                             // the peer answers one byte fewer than asked, under Ok
        const auto r = m.d.load_source_map(dir + "/x.sld", false, false, false);
        fs::remove_all(dir);
        check("TGT-07-18", "a page read the peer answers short is not compared (never a mismatch, never a match): the map attaches "
                           "and the note says the page could not be read",
              r.count == 2 && r.error.empty() && t7_has(r.identity_note, "could not be read") &&
                  !t7_has(r.identity_note, "matches"),
              r.error + " | " + r.identity_note);
    }
    {   // TGT-07-19
        Remote m;
        const std::string dir = jtp::make_temp_dir("t7q");
        t7_write_nex(dir + "/prog.nex", {18});
        const std::string sha = sdcard::sha256_hex(t7_bank(18));
        const std::string sld =
            t7_sld(two, "||program.name:prog\n||program.sha256:" + sha + "\n||program.org:32768\n||program.size:16384\n");
        write_file(dir + "/x.sld", sld);
        t7_fill(m.t, {18});
        (void)m.d.load_program_sidecars(dir + "/prog.nex");
        m.t.short_by = 1;
        const auto r = m.d.load_source_map(dir + "/x.sld", false, false, false);
        fs::remove_all(dir);
        check("TGT-07-19", "an SLD's SHA-256 span the peer answers short is not compared: the map attaches, the note says the "
                           "program's memory could not be read for its SHA-256",
              r.count == 2 && r.error.empty() && t7_has(r.identity_note, "could not be read for its SHA-256"),
              r.error + " | " + r.identity_note);
    }
    {   // TGT-07-20
        Remote m;
        m.t.caps = all_but({jnext::dbg::Capability::PhysicalMemory});
        // Only the paged section's binary: its page (20) is shown by no slot of the fake.
        const std::string dir = jtp::make_temp_dir("t7r");
        t7_copy_dir(fix + "sdcc-banked-run", dir, /*bins=*/true);
        fs::remove(dir + "/prog_CODE.bin");
        const auto r = m.d.load_source_map(dir + "/prog.map", false, false, false);
        fs::remove_all(dir);
        check("TGT-07-20", "no PhysicalMemory, a map with section binaries for a page no slot shows: it attaches, the byte check "
                           "is not made (not readable), never a mismatch",
              r.count > 0 && r.error.empty() && !(r.identity.has_value() && !*r.identity) &&
                  t7_has(r.identity_note, "not checked"),
              r.error + " | " + r.identity_note);
    }
}

// ── TGT-06: instruction stepping over a target (temporary breakpoints) ──────
//
// Oracle: the LOCAL facade's documented semantics (debugger_control.cpp CTL-03/04/05/06,
// debugger_events.cpp's gate, Debugger::state() CTL-13), and DeZog's calcStepBp for the SHAPE of
// the temporaries (src/remotes/remotebase.ts:1545-1672). There is no VHDL counterpart.

struct LogStopListener : StopListener {
    std::vector<std::string> logs;
    void on_log(jnext::dbg::LogLevel, const std::string& t) override { logs.push_back(t); }
    bool has(const char* needle) const {
        for (const auto& l : logs)
            if (l.find(needle) != std::string::npos) return true;
        return false;
    }
};

/// A paused fake with code in its RAM and an `on_resume` script: each scripted landing sets PC and
/// SP and queues the stop the remote would report.
struct Stepper {
    FakeTarget      t;
    Debugger        d;
    LogStopListener sl;
    ClientId        a = 0;
    Stepper() : d(t) {
        a = d.attach(client("A")).value;
        d.set_listener(a, &sl);
        d.pump(jnext::dbg::PumpBudget{});   // primes the edge detector on the paused fake
        t.regs.SP = 0xA000;
        t.clear();
    }
    void code(uint16_t pc, std::initializer_list<uint8_t> b) {
        size_t i = 0;
        for (uint8_t v : b) t.ram[(pc + i++) & 0xFFFF] = v;
        t.regs.PC = pc;
        t.run.pc  = pc;
    }
    void word(uint16_t addr, uint16_t v) {
        t.ram[addr]                            = static_cast<uint8_t>(v & 0xFF);
        t.ram[static_cast<uint16_t>(addr + 1)] = static_cast<uint8_t>(v >> 8);
    }
    static std::function<void(FakeTarget&)> land(uint16_t pc, uint16_t sp,
                                                 jnext::dbg::TargetStop::Why why = jnext::dbg::TargetStop::Why::Temporary) {
        return [pc, sp, why](FakeTarget& f) {
            f.regs.PC = pc;
            f.regs.SP = sp;
            f.run.pc  = pc;
            jnext::dbg::TargetStop ts;
            ts.why  = why;
            ts.addr = pc;
            f.stops.push_back(ts);
        };
    }
    void pump() { d.pump(jnext::dbg::PumpBudget{}); }
};

static void tgt06_rows() {
    using jnext::dbg::Capability;
    using jnext::dbg::PauseReason;
    using jnext::dbg::TargetStop;
    using Why = TargetStop::Why;
    {   // D24: no debuggee, the verbs say so and send nothing
        Stepper m;
        m.t.caps     = all_but({Capability::InstructionStep});
        m.t.why_text = "no program loaded: upload one";
        m.code(0x8000, {0x00});
        const Result r[] = {m.d.step_into(m.a), m.d.step_over(m.a), m.d.step_out(m.a)};
        check("TGT-06-01", "no debuggee (the target lacks InstructionStep, 'no program loaded: upload one'): "
                           "step_into, step_over and step_out are Unsupported, why_unavailable() says why, "
                           "no resume",
              r[0] == Result::Unsupported && r[1] == Result::Unsupported && r[2] == Result::Unsupported &&
                  m.d.why_unavailable(Capability::InstructionStep) == "no program loaded: upload one" &&
                  m.t.count("resume") == 0);
    }
    {
        Stepper m;
        m.t.caps     = all_but({Capability::RunToCursor});
        m.t.why_text = "no program loaded: upload one";
        const Result r = m.d.run_to(m.a, 0x9000);
        check("TGT-06-02", "no debuggee: run_to is Unsupported with the target's reason, no resume",
              r == Result::Unsupported &&
                  m.d.why_unavailable(Capability::RunToCursor) == "no program loaded: upload one" &&
                  m.t.count("resume") == 0);
    }
    {   // Single Step at a conditional: both successors, then one wait
        Stepper m;
        m.code(0x8000, {0x20, 0x05});   // JR NZ,+5
        m.t.on_resume.push_back(Stepper::land(0x8007, 0xA000));
        const Result r = m.d.step_into(m.a);
        m.pump();
        const auto st = m.d.state();
        check("TGT-06-03", "step_into at JR NZ,+5: Ok, one resume with BOTH successors (0x8002, 0x8007), one wait, "
                           "paused as Step by the caller, exactly one Paused",
              r == Result::Ok && m.t.count("resume") == 1 && m.t.resumed_with.size() == 1 &&
                  m.t.resumed_with[0].count == 2 && m.t.resumed_with[0].addr[0] == 0x8002 &&
                  m.t.resumed_with[0].addr[1] == 0x8007 && m.t.count("wait_stop") == 1 && st.paused &&
                  st.pause_reason.kind == PauseReason::Kind::Step && st.pause_reason.by == m.a &&
                  m.sl.paused.size() == 1);
    }
    {   // Step Over: async at a CALL, a single step elsewhere
        Stepper m;
        m.code(0x8000, {0xCD, 0x00, 0x90});   // CALL $9000
        m.t.on_resume.push_back(Stepper::land(0x8003, 0xA000));
        const Result r = m.d.step_over(m.a);
        const bool returned_running = !m.d.state().paused && m.t.count("wait_stop") == 0;
        m.pump();
        const auto st = m.d.state();
        Stepper n;
        n.code(0x8000, {0x00});
        n.t.on_resume.push_back(Stepper::land(0x8001, 0xA000));
        const Result r2 = n.d.step_over(n.a);
        check("TGT-06-04", "step_over at CALL $9000: ONE resume to 0x8003 and no wait (asynchronous), the stop arrives "
                           "through pump() as Step; at a NOP it is the same calls as step_into (resume 0x8001, one wait)",
              r == Result::Ok && returned_running && m.t.resumed_with.size() == 1 &&
                  m.t.resumed_with[0].count == 1 && m.t.resumed_with[0].addr[0] == 0x8003 && st.paused &&
                  st.pause_reason.kind == PauseReason::Kind::Step && r2 == Result::Ok &&
                  n.t.resumed_with.size() == 1 && n.t.resumed_with[0].count == 1 &&
                  n.t.resumed_with[0].addr[0] == 0x8001 && n.t.count("wait_stop") == 1);
    }
    {
        Stepper m;
        m.code(0x8000, {0x00});
        m.t.on_resume.push_back(Stepper::land(0x9000, 0xA000));
        const Result r = m.d.run_to(m.a, 0x9000);
        m.pump();
        const auto st   = m.d.state();
        const Result r2 = m.d.run_to(m.a, 0x9000, jnext::dbg::MemSpace::page(10));
        check("TGT-06-05", "run_to(0x9000): one resume to 0x9000, no wait, RunTo at that address after the stop; a Page "
                           "space is Unsupported with no call",
              r == Result::Ok && m.t.resumed_with.size() == 1 && m.t.resumed_with[0].count == 1 &&
                  m.t.resumed_with[0].addr[0] == 0x9000 && m.t.count("wait_stop") == 0 && st.paused &&
                  st.pause_reason.kind == PauseReason::Kind::RunTo && st.pause_reason.addr == 0x9000 &&
                  r2 == Result::Unsupported && m.t.resumed_with.size() == 1);
    }
    {   // the attribution
        Stepper m;
        m.code(0x8000, {0xCD, 0x00, 0x90});
        m.t.on_resume.push_back(Stepper::land(0x8003, 0xA000, Why::Breakpoint));
        m.d.step_over(m.a);
        m.pump();
        const auto st = m.d.state();
        Stepper n;
        n.code(0x8000, {0xCD, 0x00, 0x90});
        const auto id = n.d.subscribe(n.a, exec_sub(0x9001));
        n.t.on_resume.push_back(Stepper::land(0x9001, 0x9FFE, Why::Breakpoint));
        n.d.step_over(n.a);
        n.pump();
        const auto st2 = n.d.state();
        check("TGT-06-06", "a stop at a temporary reported as Breakpoint is the step's: state() Step; a Breakpoint stop "
                           "outside the temporaries is the user's: one Paused naming its subscription, the verb ended",
              st.paused && st.pause_reason.kind == PauseReason::Kind::Step && m.sl.paused.size() == 1 &&
                  m.sl.paused[0].matched.empty() && id.status == Result::Ok && st2.paused &&
                  n.sl.paused.size() == 1 && n.sl.paused[0].matched.size() == 1 &&
                  n.sl.paused[0].matched[0].event_id == id.value && n.t.count("resume") == 1);
    }
    {   // delivery at the landing: Into none, Over one
        int into_evals = 0, over_evals = 0;
        Stepper m;
        m.code(0x8000, {0x00});
        jnext::dbg::Subscription s = exec_sub(0x8001);
        s.condition = [&](const jnext::dbg::Event&, const Debugger&) { ++into_evals; return false; };
        m.d.subscribe(m.a, s);
        m.t.on_resume.push_back(Stepper::land(0x8001, 0xA000));
        m.d.step_into(m.a);
        Stepper n;
        n.code(0x8000, {0xCD, 0x00, 0x90});
        jnext::dbg::Subscription s2 = exec_sub(0x8003);
        s2.condition = [&](const jnext::dbg::Event&, const Debugger&) { ++over_evals; return false; };
        n.d.subscribe(n.a, s2);
        n.t.on_resume.push_back(Stepper::land(0x8003, 0xA000));
        n.d.step_over(n.a);
        n.pump();
        check("TGT-06-07", "the landing of a Single Step delivers nothing to a user breakpoint there (its condition is not "
                           "evaluated); the landing of a Step Over delivers once, as the local gate does",
              into_evals == 0 && over_evals == 1 && m.d.state().paused && n.d.state().paused &&
                  m.d.state().pause_reason.kind == PauseReason::Kind::Step &&
                  n.d.state().pause_reason.kind == PauseReason::Kind::Step);
    }
    {   // the timeout pause
        Stepper m;
        m.code(0x8000, {0x00});
        m.t.pause_queues_manual = true;   // no on_resume landing: the first wait finds nothing
        const Result r = m.d.step_into(m.a);
        const auto st = m.d.state();
        Stepper n;
        n.code(0x8000, {0x00});
        n.t.pause_keeps_running = true;
        const Result r2 = n.d.step_into(n.a);   // no landing and no Manual stop either: the link is lost
        check("TGT-06-08", "no stop within the response timeout: the target is paused once and the step ends Ok as Step "
                           "(a warning is logged); with no stop even then the verb answers Unsupported after exactly "
                           "two waits",
              r == Result::Ok && m.t.count("pause") == 1 && m.t.count("wait_stop") == 2 && st.paused &&
                  st.pause_reason.kind == PauseReason::Kind::Step && m.sl.has("did not complete") &&
                  r2 == Result::Unsupported && n.t.count("wait_stop") == 2 && n.t.count("pause") == 1);
    }
    {   // running
        Stepper m;
        m.t.run.paused = false;
        const Result r[] = {m.d.step_into(m.a), m.d.step_over(m.a), m.d.step_out(m.a), m.d.run_to(m.a, 0x9000)};
        check("TGT-06-09", "the four verbs on a running target: RefusedRunning and the target is not called",
              r[0] == Result::RefusedRunning && r[1] == Result::RefusedRunning && r[2] == Result::RefusedRunning &&
                  r[3] == Result::RefusedRunning && m.t.calls.empty());
    }
    {   // JP (C)
        Stepper m;
        m.code(0x8000, {0xED, 0x98});
        const Result r = m.d.step_into(m.a);
        check("TGT-06-10", "step_into at JP (C): RefusedUnavailable, a 'STEP REFUSED' line says why, nothing is resumed",
              r == Result::RefusedUnavailable && m.t.count("resume") == 0 && m.sl.has("STEP REFUSED") &&
                  m.sl.has("JP (C)"));
    }
    {   // auto-continue keeps the temporaries
        Stepper m;
        m.code(0x8000, {0xCD, 0x00, 0x90});
        jnext::dbg::Subscription s = exec_sub(0x9001);
        s.condition = [](const jnext::dbg::Event&, const Debugger&) { return false; };
        m.d.subscribe(m.a, s);
        m.t.on_resume.push_back(Stepper::land(0x9001, 0x9FFE, Why::Breakpoint));
        m.t.on_resume.push_back(Stepper::land(0x8003, 0xA000));
        m.d.step_over(m.a);
        m.pump();
        check("TGT-06-11", "a Breakpoint stop inside a stepped-over CALL whose condition is false is resumed at once WITH the "
                           "step's temporary (resume 0x8003 twice), no Paused until the step completes",
              m.t.count("resume") == 2 && m.t.resumed_with.size() == 2 && m.t.resumed_with[1].count == 1 &&
                  m.t.resumed_with[1].addr[0] == 0x8003 && m.sl.paused.size() == 1 &&
                  m.d.state().pause_reason.kind == PauseReason::Kind::Step);
    }
    {   // Step Out's loop
        Stepper m;
        m.code(0x9000, {0xC5, 0xC9, 0xC9});   // PUSH BC : RET : RET
        m.word(0x9FFE, 0x9002);               // what PUSH BC pushes
        m.word(0xA000, 0x8003);               // the return address
        m.t.regs.SP = 0xA000;
        m.t.on_resume.push_back(Stepper::land(0x9001, 0x9FFE));
        m.t.on_resume.push_back(Stepper::land(0x9002, 0xA000));   // the RET back to SP == armed: NOT past it
        m.t.on_resume.push_back(Stepper::land(0x8003, 0xA002));   // the RET past it
        const Result r = m.d.step_out(m.a);
        m.pump();
        const auto st = m.d.state();
        Stepper n;
        n.code(0x9000, {0xC5, 0xC9});
        n.word(0x9FFE, 0x9002);
        n.t.regs.SP = 0xA000;
        n.t.on_resume.push_back(Stepper::land(0x9001, 0x9FFE));
        n.d.step_out(n.a);
        n.pump();
        const size_t resumes_before = n.t.resumed_with.size();
        n.d.pause(n.a);
        TargetStop late;
        late.why  = Why::Temporary;
        late.addr = 0x9002;
        n.t.stops.push_back(late);
        n.pump();
        const auto st2 = n.d.state();
        check("TGT-06-12", "step_out is a loop of step-over iterations: it ends only at a return that pops PAST the armed SP "
                           "(the RET back to the armed SP does not end it); a pause() mid-loop ends it as User and no "
                           "further resume is sent",
              r == Result::Ok && m.t.resumed_with.size() == 3 && m.t.resumed_with[0].addr[0] == 0x9001 &&
                  m.t.resumed_with[1].addr[0] == 0x9002 && m.t.resumed_with[2].addr[0] == 0x8003 && st.paused &&
                  st.pause_reason.kind == PauseReason::Kind::Step && m.sl.paused.size() == 1 &&
                  resumes_before == 2 && n.t.resumed_with.size() == 2 && st2.paused &&
                  st2.pause_reason.kind == PauseReason::Kind::User);
    }
    {
        Stepper m;
        const Result r[] = {m.d.run_to_source_line(m.a, "x.c:1"),
                            m.d.source_step(m.a, Debugger::SourceStep::Into),
                            m.d.source_step(m.a, Debugger::SourceStep::Over),
                            m.d.source_step(m.a, Debugger::SourceStep::Out)};
        bool all = true;
        for (Result x : r) all = all && x == Result::RefusedUnavailable;
        check("TGT-06-13", "with no source map run_to_source_line and source_step Into/Over/Out are RefusedUnavailable "
                           "over a target (the local answer; they were Unsupported until GH #520); the target is not called",
              all && m.t.calls.empty());
    }
    {
        Local m;
        jnext::dbg::LocalTarget lt(m.emu);
        jnext::dbg::Temporaries t;
        t.count   = 1;
        t.addr[0] = 0x8000;
        check("TGT-06-14", "a LocalTarget answers resume(temporaries) Unsupported and wait_stop() false",
              lt.resume(t) == Result::Unsupported && !lt.wait_stop());
    }
    {   // a finished step leaves no temporaries behind
        Stepper m;
        m.code(0x8000, {0xCD, 0x00, 0x90});
        m.t.on_resume.push_back(Stepper::land(0x8003, 0xA000));
        m.d.step_over(m.a);
        m.pump();
        jnext::dbg::Subscription s = exec_sub(0x9001);
        s.condition = [](const jnext::dbg::Event&, const Debugger&) { return false; };
        m.d.subscribe(m.a, s);
        m.d.run(m.a);
        m.t.stops.push_back([] { TargetStop ts; ts.why = Why::Breakpoint; ts.addr = 0x9001; return ts; }());
        m.pump();
        // run() resumed plain; the unclaimed stop was resumed plain again: no temporary survived the step
        bool plain = m.t.resumed_with.size() == 3;
        for (size_t i = 1; i < m.t.resumed_with.size(); ++i) plain = plain && m.t.resumed_with[i].count == 0;
        check("TGT-06-16", "once a step has ended, a later Run and the auto-continue of an unclaimed stop resume with NO "
                           "temporaries",
              plain && m.t.resumed_with[0].count == 1, std::to_string(m.t.resumed_with.size()));
    }
    {   // the step's own stop is a watchpoint the instruction hit
        Stepper m;
        m.code(0x8000, {0x32, 0x00, 0x90});   // LD (9000),A
        m.d.subscribe(m.a, mem_sub(0x9000, 0x9000, jnext::dbg::Access::Write));
        m.t.on_resume.push_back([](FakeTarget& f) {
            f.regs.PC = 0x8003;
            f.run.pc  = 0x8003;
            TargetStop ts;
            ts.why  = Why::WatchWrite;
            ts.addr = 0x9000;
            f.stops.push_back(ts);
        });
        const Result r = m.d.step_into(m.a);
        const auto st = m.d.state();
        check("TGT-06-17", "a Single Step whose instruction hits a write watch ends with state() Watch at the watched address, "
                           "not Step (the step's own stop is the reason, as locally)",
              r == Result::Ok && st.paused && st.pause_reason.kind == PauseReason::Kind::Watch &&
                  st.pause_reason.addr == 0x9000);
    }
    {   // a remote paused in the middle of a DD/FD chain reports a PC with the prefix still pending
        Stepper m;
        m.code(0x8000, {0xE9});   // JP (HL), or JP (IX) when a DD sits pending before it
        m.t.regs.HL = 0x9000;
        m.t.regs.IX = 0x9100;
        m.t.on_resume.push_back(Stepper::land(0x9000, 0xA000));
        m.d.step_into(m.a);
        check("TGT-06-15", "pinned limit: DZRP carries no pending prefix, so a step from a PC whose byte is E9 is computed "
                           "as JP (HL) (temporary 0x9000), never JP (IX), even when the pause was inside a DD chain",
              m.t.resumed_with.size() == 1 && m.t.resumed_with[0].count == 1 && m.t.resumed_with[0].addr[0] == 0x9000);
    }
}


// ── TGT-09: a page through the slot that shows it (R3.5, GH #521) ───────────
//
// Oracle: the epic's design (R3.5: a target without PhysicalMemory reads a page only through the slot that shows it),
// the fixture map master/sccz80-cvars-banked (bdata = Page{20}:$C004 = 77, bk_sum at Page{20}:$C005, main $8CC8; the
// bytes of the build in prog_CODE.bin / prog_PAGE_20.bin), and the NextREG slot map (slot s = CPU $2000*s).

static std::vector<uint8_t> t9_bytes(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    return std::vector<uint8_t>((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

/// The banked fixture's map and bytes on a fake: CODE at $8000, page 20 shown by slot 6 (or held by `page_ram`, with PhysicalMemory).
static std::string t9_load(Remote& m, bool phys, bool lis = true) {
    namespace fs = std::filesystem;
    const std::string src = std::string(JNEXT_Z88DK_FIXTURE_DIR) + "/master/sccz80-cvars-banked";
    const std::string dir = jtp::make_temp_dir("t9");
    t7_copy_dir(src, dir, /*bins=*/false);
    if (!lis)   // no listing beside the map: nothing names bk_sum's calling convention, its entry bytes decide
        for (const char* l : {"bk.c.lis", "bkmain.c.lis"}) fs::remove(dir + "/" + l);
    const auto out = m.d.load_source_map(dir + "/prog.map", false, false, false);
    fs::remove_all(dir);
    const auto code = t9_bytes(src + "/prog_CODE.bin");
    const auto pg = t9_bytes(src + "/prog_PAGE_20.bin");
    std::memcpy(m.t.ram + 0x8000, code.data(), code.size());
    if (phys) {
        std::vector<uint8_t> p(8192, 0);
        std::memcpy(p.data(), pg.data(), pg.size());
        m.t.page_ram[20] = p;
    } else {
        m.t.caps = all_but({jnext::dbg::Capability::PhysicalMemory});
        std::memcpy(m.t.ram + 0xC000, pg.data(), pg.size());
    }
    m.t.slots[6].nr_page = m.t.slots[6].effective_page = 20;
    m.t.slots[6].space = MemSpace::page(20);
    m.t.regs.SP = 0xFF00;
    m.t.regs.PC = 0x8CC8;
    m.t.run.pc = 0x8CC8;
    m.t.reads.clear();
    m.t.clear();
    m.rec.clear();
    return out.error;
}

static void tgt09p_rows() {
    {   // TGT-09-13
        Remote m;
        m.t.caps = all_but({jnext::dbg::Capability::PhysicalMemory});
        m.t.slots[5].nr_page = m.t.slots[5].effective_page = 30;
        m.t.slots[5].space = MemSpace::page(30);
        for (int i = 0; i < 16; ++i) m.t.ram[0xA010 + i] = static_cast<uint8_t>(0x40 + i);
        uint8_t b[4] = {};
        m.t.reads.clear();
        const auto ok = jnext::dbg::read_page_view(m.d, MemSpace::page(30), 0x10, 4, b);
        const bool one = m.t.reads.size() == 1 && m.t.reads[0].space.kind == MemSpace::Kind::Cpu &&
                         m.t.reads[0].addr == 0xA010 && m.t.reads[0].n == 4;
        const bool bytes = b[0] == 0x40 && b[3] == 0x43;
        m.t.reads.clear();
        const auto unmapped = jnext::dbg::read_page_view(m.d, MemSpace::page(31), 0, 1, b);
        const bool none_unmapped = m.t.reads.empty() && unmapped.status == Result::RefusedUnavailable;
        const auto edge = jnext::dbg::read_page_view(m.d, MemSpace::page(30), 0x1FFE, 2, b);
        m.t.reads.clear();
        const auto cross = jnext::dbg::read_page_view(m.d, MemSpace::page(30), 0x1FFE, 3, b);
        const auto past = jnext::dbg::read_page_view(m.d, MemSpace::page(30), 0x2001, 1, b);
        const bool none_cross = m.t.reads.empty() && cross.status == Result::RefusedUnavailable &&
                                past.status == Result::RefusedUnavailable;
        m.t.slots[2].space = MemSpace::page(224);
        const auto high = jnext::dbg::read_page_view(m.d, MemSpace::page(224), 0, 1, b);
        const bool none_high = m.t.reads.empty() && high.status == Result::RefusedUnavailable;
        Remote p;
        p.t.reads.clear();
        const auto phys = jnext::dbg::read_page_view(p.d, MemSpace::page(30), 0x10, 4, b);
        const bool page_read = p.t.reads.size() == 1 && p.t.reads[0].space == MemSpace::page(30) &&
                               p.t.reads[0].addr == 0x10 && phys.status == Result::Ok;
        check("TGT-09-13", "read_page_view without PhysicalMemory: Page{30} shown by slot 5 is ONE CPU read at $A000+off (no Page read); "
                           "a page no slot shows, a read past the slot's end, and page 224 are refused with no read; the slot's last "
                           "byte is readable; with PhysicalMemory it is the one Page read, as before",
              ok.status == Result::Ok && one && bytes && none_unmapped && edge.status == Result::Ok && none_cross && none_high && page_read,
              std::to_string(m.t.reads.size()) + " reads");
    }
    {   // TGT-09-17
        const auto cpu_k = static_cast<int>(MemSpace::Kind::Cpu);
        const auto page_k = static_cast<int>(MemSpace::Kind::Page);
        Remote m;
        m.t.caps = all_but({jnext::dbg::Capability::PhysicalMemory});
        m.t.slots[5].nr_page = m.t.slots[5].effective_page = 30;
        m.t.slots[5].space = MemSpace::page(30);
        const uint8_t v[4] = {1, 2, 3, 4};
        const auto ok = jnext::dbg::poke_page_view(m.d, m.a, MemSpace::page(30), 0x10, 4, v);
        const bool landed = ok.status == Result::Ok && m.t.count(("write(" + std::to_string(cpu_k) + "," + std::to_string(0xA010) + ",4)").c_str()) == 1 &&
                            m.t.ram[0xA010] == 1 && m.t.ram[0xA013] == 4;
        int writes = m.t.count("write");
        const auto unmapped = jnext::dbg::poke_page_view(m.d, m.a, MemSpace::page(31), 0, 1, v);
        const auto cross = jnext::dbg::poke_page_view(m.d, m.a, MemSpace::page(30), 0x1FFE, 3, v);
        const auto past = jnext::dbg::poke_page_view(m.d, m.a, MemSpace::page(30), 0x2001, 1, v);
        const auto edge = jnext::dbg::poke_page_view(m.d, m.a, MemSpace::page(30), 0x1FFE, 2, v);
        const bool refused = unmapped.status == Result::RefusedUnavailable && cross.status == Result::RefusedUnavailable &&
                             past.status == Result::RefusedUnavailable && edge.status == Result::Ok && m.t.count("write") == writes + 1;
        m.t.slots[2].space = MemSpace::page(224);
        const auto high = jnext::dbg::poke_page_view(m.d, m.a, MemSpace::page(224), 0, 1, v);
        const bool none_high = high.status == Result::RefusedUnavailable && m.t.count("write") == writes + 1;
        Remote p;
        p.t.page_ram[30] = std::vector<uint8_t>(8192, 0);
        const auto phys = jnext::dbg::poke_page_view(p.d, p.a, MemSpace::page(30), 0x10, 4, v);
        const bool page_write = phys.status == Result::Ok &&
                                p.t.count(("write(" + std::to_string(page_k) + "," + std::to_string(0x10) + ",4)").c_str()) == 1;
        check("TGT-09-17", "poke_page_view without PhysicalMemory: Page{30} shown by slot 5 is ONE CPU write at $A000+off (no Page write); "
                           "a page no slot shows, a write past the slot's end and page 224 are refused with no write, the slot's last "
                           "bytes are writable; with PhysicalMemory it is the one Page write",
              landed && refused && none_high && page_write, std::to_string(m.t.count("write")) + " writes");
    }
    {   // TGT-09-18
        Remote m;
        m.t.caps = all_but({jnext::dbg::Capability::PhysicalMemory});
        for (int s : {3, 5}) {
            m.t.slots[static_cast<size_t>(s)].nr_page = m.t.slots[static_cast<size_t>(s)].effective_page = 30;
            m.t.slots[static_cast<size_t>(s)].space = MemSpace::page(30);
        }
        uint8_t b[2] = {};
        m.t.reads.clear();
        const auto r = jnext::dbg::read_page_view(m.d, MemSpace::page(30), 0x10, 2, b);
        check("TGT-09-18", "a page shown by two slots (3 and 5) is read in the lowest one: one CPU read at $6000+off",
              r.status == Result::Ok && m.t.reads.size() == 1 && m.t.reads[0].space.kind == MemSpace::Kind::Cpu &&
                  m.t.reads[0].addr == 0x6010,
              std::to_string(m.t.reads.size()) + " reads");
    }
    {   // TGT-09-19
        Remote m;
        m.t.caps = all_but({jnext::dbg::Capability::PhysicalMemory, jnext::dbg::Capability::MmuSlots});
        uint8_t b[2] = {};
        const uint8_t v[1] = {1};
        m.t.reads.clear();
        m.t.clear();
        const auto r = jnext::dbg::read_page_view(m.d, MemSpace::page(30), 0, 1, b);
        const auto w = jnext::dbg::poke_page_view(m.d, m.a, MemSpace::page(30), 0, 1, v);
        check("TGT-09-19", "no PhysicalMemory and no MmuSlots: read_page_view and poke_page_view give peek()/poke()'s own Unsupported "
                           "(there are no slots to go through), with no read and no write",
              r.status == Result::Unsupported && w.status == Result::Unsupported && m.t.reads.empty() && m.t.count("write") == 0,
              std::to_string(m.t.reads.size()) + " reads");
    }
    {   // TGT-09-20
        namespace fs = std::filesystem;
        Remote m;
        const std::string dir = jtp::make_temp_dir("t9n");
        t7_write_nex(dir + "/prog.nex", {18, 20});
        write_file(dir + "/x.sld", t7_sld({{36, 0x8000}, {40, 0xA000}}));
        t7_fill(m.t, {18, 20});
        m.t.caps = all_but({jnext::dbg::Capability::PhysicalMemory});
        (void)m.d.load_program_sidecars(dir + "/prog.nex");
        const auto r = m.d.load_source_map(dir + "/x.sld", false, false, false);
        fs::remove_all(dir);
        check("TGT-09-20", "no PhysicalMemory: a page of the program that no slot shows is named 'P28 is not mapped now' in the build-match "
                           "note, never 'could not be read' (the page is not read at all)",
              r.count == 2 && t7_has(r.identity_note, "P28 is not mapped now") && !t7_has(r.identity_note, "P28 could not be read"),
              r.error + " | " + r.identity_note);
    }
    {   // TGT-09-14
        Remote m;
        const std::string err = t9_load(m, false);
        jnext::dbg::CNewValue nv;
        nv.text = "78";
        const auto w = m.d.write_c_value(m.a, 0, "bdata", nv);
        const std::string cpu_write = "write(" + std::to_string(static_cast<int>(MemSpace::Kind::Cpu)) + "," +
                                      std::to_string(0xC004) + ",1)";
        int page_writes = 0, cpu_writes = 0;
        for (const auto& c : m.t.calls) {
            if (c == cpu_write) ++cpu_writes;
            else if (c.rfind("write(", 0) == 0) ++page_writes;
        }
        const bool landed = w.ok() && m.t.ram[0xC004] == 78 && cpu_writes == 1 && page_writes == 0 && m.rec.mutates().size() == 1 &&
                            w.value.find("78") != std::string::npos;
        // unmapped: the slot shows another page now
        Remote u;
        (void)t9_load(u, false);
        u.t.slots[6].nr_page = u.t.slots[6].effective_page = 21;
        u.t.slots[6].space = MemSpace::page(21);
        u.t.clear();
        const auto r = u.d.write_c_value(u.a, 0, "bdata", nv);
        const bool refused = !r.ok() && u.t.count("write") == 0 && u.rec.mutates().empty() && u.t.ram[0xC004] == 77 &&
                             r.why.find("page 20 is not mapped now") != std::string::npos;
        check("TGT-09-14", "write_c_value of a Page{20} global without PhysicalMemory: mapped, one CPU write at the slot address and one "
                           "MUTATE line; unmapped, refused before any write with the 'not mapped now' text",
              err.empty() && landed && refused, err + " | " + w.why + " | " + r.why);
    }
    {   // TGT-09-15
        Remote m;
        const std::string err = t9_load(m, false);
        m.t.regs.PC = 0xC005;   // bk_sum's entry, in Page{20}
        m.t.run.pc = 0xC005;
        const auto fname = [](Remote& r, const Debugger::CFrame& f) {
            const auto st = r.d.variables();
            return st && f.function >= 0 ? st->functions()[static_cast<size_t>(f.function)].name : std::string();
        };
        const auto frames = m.d.c_frames();
        int page_reads = 0;
        for (const auto& r : m.t.reads) page_reads += r.space.kind == MemSpace::Kind::Page;
        Remote p;
        (void)t9_load(p, true);
        p.t.regs.PC = 0xC005;
        p.t.run.pc = 0xC005;
        const auto pframes = p.d.c_frames();
        check("TGT-09-15", "c_frames over a fake with bk_sum's entry in Page{20} shown by slot 6, without PhysicalMemory: frame 0 resolves "
                           "(Prologue, fp = SP-2) as it does with PhysicalMemory, with no Page read",
              err.empty() && !frames.empty() && !pframes.empty() && frames[0].function >= 0 && fname(m, frames[0]) == "bk_sum" &&
                  frames[0].how == Debugger::CFrame::Base::Prologue && frames[0].fp == 0xFEFE && page_reads == 0 &&
                  pframes[0].function == frames[0].function && pframes[0].how == frames[0].how && pframes[0].fp == frames[0].fp,
              err + " | " + std::to_string(frames.size()) + " frames");
    }
    {   // TGT-09-16
        // bk_sum's entry is in Page{20}, shown only by slot 6; `CD <l_debug_push_frame> E5` there is sccz80's __z88dk_fastcall prologue
        // (the build's own bytes are `... C5`, push bc: not fastcall), so a parameter is refused (z88dk U1) only if the entry is READ.
        const auto read_a = [](bool plant, std::string& err) {
            Remote m;
            err = t9_load(m, false, /*lis=*/false);
            if (plant) m.t.ram[0xC008] = 0xE5;
            m.t.regs.PC = 0xC005;
            m.t.run.pc = 0xC005;
            return m.d.read_c_value(0, "a");
        };
        std::string e1, e2;
        const auto fast = read_a(true, e1);
        const auto plain = read_a(false, e2);
        check("TGT-09-16", "no PhysicalMemory, no listing: a function whose entry (CD <l_debug_push_frame> E5) is in Page{20} shown by slot 6 "
                           "is a fastcall one, so its parameter is refused with the U1 text; with the build's own entry bytes (push bc) the "
                           "parameter reads",
              e1.empty() && e2.empty() && !fast.ok && fast.why.find("z88dk U1") != std::string::npos && plain.ok,
              e1 + e2 + " | " + fast.why + " | " + plain.why);
    }
}

// ---------------------------------------------------------------------------
// TGT-08 - source line stepping on a facade over a target (epic #486 R3.3, the engine's bookkeeping)
// ---------------------------------------------------------------------------

/// A Stepper with an SLD source map over page 36 (CPU 0x8000..0x9FFF): one record per (page, address), the
/// line numbers counting from 1. A record covers up to the next one, and the last to the end of its page, so
/// code that must be UNMAPPED lives at 0xA000 and above (slot 5). SP starts at 0xC000.
struct SrcStepper : Stepper {
    explicit SrcStepper(const std::vector<int>& starts, const std::string& sld = {}) {
        std::vector<std::pair<int, int>> at;
        for (int a : starts) at.push_back({36, a});
        const std::string dir = jtp::make_temp_dir("t8");
        write_file(dir + "/x.sld", sld.empty() ? t7_sld(at) : sld);
        (void)d.load_source_map(dir + "/x.sld", true, false, false);
        std::filesystem::remove_all(dir);
        t.regs.SP = 0xC000;
        t.clear();
    }
    void bytes(uint16_t at, std::initializer_list<uint8_t> b) {
        size_t i = 0;
        for (uint8_t v : b) t.ram[(at + i++) & 0xFFFF] = v;
    }
    void at_pc(uint16_t pc) {
        t.regs.PC = pc;
        t.run.pc  = pc;
    }
    int count_addr(const char* what, uint16_t a) const {
        int n = 0;
        const std::string key = std::string(what) + "(" + std::to_string(a) + ",";
        for (const auto& c : t.calls)
            if (c.compare(0, key.size(), key) == 0) ++n;
        return n;
    }
};

static void tgt08_rows() {
    using jnext::dbg::Capability;
    using jnext::dbg::PauseReason;
    using jnext::dbg::TargetStop;
    using Why = TargetStop::Why;
    using SS  = Debugger::SourceStep;
    const std::string any = std::to_string(static_cast<unsigned>(jnext::dbg::PAGE_ANY));
    // A four-exit statement: CP 1; JR Z,a; CP 2; JR Z,b; CP 3; JP Z,c, then the fall-through. Lines: 1 @8000,
    // 2 @800D (the fall), 3 @8012, 4 @8016, 5 @8020.
    const auto four_exits = [](SrcStepper& m) {
        m.bytes(0x8000, {0xFE, 0x01, 0x28, 0x0E, 0xFE, 0x02, 0x28, 0x0E, 0xFE, 0x03, 0xCA, 0x20, 0x80});
        m.at_pc(0x8000);
    };
    const std::vector<int> four_lines = {0x8000, 0x800D, 0x8012, 0x8016, 0x8020};

    {   // TGT-08-01: the gate order, and nothing sent before a pass
        SrcStepper none({});
        const Result no_map[] = {none.d.source_step(none.a, SS::Over), none.d.source_step(none.a, SS::Into),
                                 none.d.source_step(none.a, SS::Out)};
        bool maps_out = true;
        for (Result x : no_map) maps_out = maps_out && x == Result::RefusedUnavailable;
        SrcStepper m({0x8000, 0x8002});
        m.at_pc(0x8000);
        const Result back = m.d.source_step(m.a, SS::Back), rev = m.d.source_step(m.a, SS::ReverseContinue);
        m.t.caps     = all_but({Capability::InstructionStep});
        m.t.why_text = "no program loaded: upload one";
        const Result unsup = m.d.source_step(m.a, SS::Over);
        m.t.caps = CapabilitySet::all();
        m.t.run.paused = false;
        const Result running = m.d.source_step(m.a, SS::Over);
        check("TGT-08-01", "gate order: Back/ReverseContinue Unsupported; no source map RefusedUnavailable; no "
                           "InstructionStep Unsupported; a running target RefusedRunning; in every case no resume and "
                           "no CMD 40 / 42",
              maps_out && back == Result::Unsupported && rev == Result::Unsupported &&
                  unsup == Result::Unsupported && running == Result::RefusedRunning &&
                  m.t.count("resume") == 0 && m.t.count("add_breakpoint") == 0 &&
                  m.t.count("add_watchpoint") == 0 && none.t.count("resume") == 0);
    }
    {   // TGT-08-02: a statement with four exits
        SrcStepper m(four_lines);
        four_exits(m);
        m.t.on_resume.push_back(Stepper::land(0x8016, 0xC000, Why::Breakpoint));
        const Result r = m.d.source_step(m.a, SS::Over);
        const auto st  = m.d.state();
        int  seen_resume = 0, adds_before = 0, removes_after = 0;
        for (const auto& c : m.t.calls) {
            if (c.rfind("resume", 0) == 0) ++seen_resume;
            else if (c.rfind("add_breakpoint", 0) == 0 && !seen_resume) ++adds_before;
            else if (c.rfind("remove_breakpoint", 0) == 0 && seen_resume) ++removes_after;
        }
        const bool order = adds_before == 2 && removes_after == 2;
        check("TGT-08-02", "a four-exit statement: ONE resume carrying the two lowest exits as temporaries, the two "
                           "others added as page-any breakpoints before it and removed after the landing; nothing held, "
                           "paused as Step at 0x8016",
              r == Result::Ok && m.t.resumed_with.size() == 1 && m.t.resumed_with[0].count == 2 &&
                  m.t.resumed_with[0].addr[0] == 0x800D && m.t.resumed_with[0].addr[1] == 0x8012 && order &&
                  m.t.count("add_breakpoint") == 2 && m.t.count("remove_breakpoint") == 2 &&
                  m.count_addr("add_breakpoint", 0x8016) == 1 && m.count_addr("add_breakpoint", 0x8020) == 1 &&
                  st.paused && st.pc == 0x8016 && st.pause_reason.kind == PauseReason::Kind::Step,
              any);
    }
    {   // TGT-08-03: a deeper return point (Open) re-uses the held set
        SrcStepper m({0x8000, 0x8003});
        m.bytes(0x8000, {0xCD, 0x00, 0xA0});   // CALL $A000 (unmapped)
        m.bytes(0xA000, {0xC9});
        m.at_pc(0x8000);
        m.word(0xBFFE, 0x8003);
        m.t.on_resume.push_back(Stepper::land(0xA000, 0xBFFE));                 // the CALL, single-stepped
        m.t.on_resume.push_back(Stepper::land(0x8003, 0xBFF0));                 // the return point, a deeper activation
        m.t.on_resume.push_back(Stepper::land(0x8003, 0xC000));                 // the return of the outer call
        const Result r = m.d.source_step(m.a, SS::Over);
        check("TGT-08-03", "an Open frame fate (the return point hit by a deeper activation) resumes the same leg: ONE "
                           "watch added and ONE removed over three resumes, no second add or remove",
              r == Result::Ok && m.t.resumed_with.size() == 3 && m.t.count("add_watchpoint") == 1 &&
                  m.t.count("remove_watchpoint") == 1 && m.t.count("add_breakpoint") == 0 &&
                  m.d.state().paused && m.d.state().pc == 0x8003);
    }
    {   // TGT-08-04: the link is lost mid-leg
        SrcStepper m({0x8000, 0x8002});
        m.bytes(0x8000, {0x00, 0x00});
        m.at_pc(0x8000);
        m.t.on_resume.push_back([](FakeTarget& f) { f.caps = CapabilitySet(); });
        const Result r = m.d.source_step(m.a, SS::Over);
        m.t.caps = CapabilitySet::all();
        check("TGT-08-04", "the link lost during a leg: Unsupported, one resume, no pause attempt",
              r == Result::Unsupported && m.t.count("resume") == 1 && m.t.count("pause") == 0);
    }
    {   // TGT-08-05: a refused breakpoint
        SrcStepper m(four_lines);
        four_exits(m);
        m.t.add_bp_status = Result::RefusedUnavailable;
        m.t.on_resume.push_back(Stepper::land(0x8002, 0xC000));
        m.t.on_resume.push_back(Stepper::land(0x8012, 0xC000));
        const Result r = m.d.source_step(m.a, SS::Over);
        check("TGT-08-05", "add_breakpoint refused: the leg falls back to ONE single step (the instruction's "
                           "successor 0x8002), the next leg needs two stops only, and the step still lands (0x8012)",
              r == Result::Ok && m.t.resumed_with.size() == 2 && m.t.resumed_with[0].count == 1 &&
                  m.t.resumed_with[0].addr[0] == 0x8002 && m.d.state().pc == 0x8012 && m.d.state().paused);
    }
    {   // TGT-08-06: no Watchpoints
        SrcStepper m({0x8000, 0x8003});
        m.bytes(0x8000, {0xCD, 0x00, 0xA0});
        m.bytes(0xA000, {0xC9});
        m.at_pc(0x8000);
        m.word(0xBFFE, 0x8003);
        m.t.caps = all_but({Capability::Watchpoints});
        m.t.on_resume.push_back(Stepper::land(0x8003, 0xC000));
        const Result r = m.d.source_step(m.a, SS::Over);
        check("TGT-08-06", "no Watchpoints: Over of a call whose callee is a bare RET (proved to return, stack_proof.h) makes no add_watchpoint "
                           "and is ONE leg to the fall-through 0x8003 (it was two observed single steps before the proof)",
              r == Result::Ok && m.t.count("add_watchpoint") == 0 && m.t.resumed_with.size() == 1 &&
                  m.t.resumed_with[0].count == 1 && m.t.resumed_with[0].addr[0] == 0x8003 &&
                  m.d.state().pc == 0x8003);
    }
    {   // TGT-08-07: the timeout
        SrcStepper m({0x8000, 0x8004});
        m.bytes(0x8000, {0x18, 0xFE});   // JR $
        m.at_pc(0x8000);
        m.t.pause_queues_manual = true;
        const Result r = m.d.source_step(m.a, SS::Over);
        const auto st  = m.d.state();
        SrcStepper n({0x8000, 0x8004});
        n.bytes(0x8000, {0x18, 0xFE});
        n.at_pc(0x8000);
        n.t.pause_keeps_running = true;
        const Result r2 = n.d.source_step(n.a, SS::Over);
        check("TGT-08-07", "wait_stop false once: ONE pause(), the Manual stop ends the step Ok as Step with the "
                           "timeout warning; false twice (the pause never lands): Unsupported",
              r == Result::Ok && m.t.count("pause") == 1 && st.paused &&
                  st.pause_reason.kind == PauseReason::Kind::Step &&
                  m.sl.has("no stop within the target's response timeout") && r2 == Result::Unsupported &&
                  n.t.count("pause") == 1);
    }
    {   // TGT-08-08: an endless statement that calls
        SrcStepper m({0x8000, 0x8010});
        m.bytes(0x8000, {0xCD, 0x00, 0xA0, 0x18, 0xFB});   // L: CALL $A000; JR L
        m.bytes(0xA000, {0xC9});
        m.at_pc(0x8000);
        m.word(0xBFFE, 0x8003);
        for (int i = 0; i < 3500; ++i) {
            m.t.on_resume.push_back(Stepper::land(0xA000, 0xBFFE));
            m.t.on_resume.push_back(Stepper::land(0x8003, 0xC000));
            m.t.on_resume.push_back(Stepper::land(0x8000, 0xC000));
        }
        const Result r = m.d.source_step(m.a, SS::Over);
        check("TGT-08-08", "a statement that loops through calls forever stops at the leg limit with the warning: Ok, "
                           "paused, nothing held",
              r == Result::Ok && m.d.state().paused && m.sl.has("round trips without reaching a source boundary") &&
                  m.t.count("add_watchpoint") == m.t.count("remove_watchpoint") &&
                  m.t.count("resume") <= jnext::dbg::REMOTE_SOURCE_STEP_LEG_LIMIT);
    }
    {   // TGT-08-09: attribution
        SrcStepper m({0x8000, 0x8010, 0x8020});
        m.bytes(0x8000, {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00});
        m.at_pc(0x8000);
        jnext::dbg::Subscription s;
        s.kind        = jnext::dbg::EventKind::Execute;
        s.filter.lo   = s.filter.hi = 0x8005;
        s.action      = jnext::dbg::Action::Stop;
        (void)m.d.subscribe(m.a, s);
        m.t.on_resume.push_back(Stepper::land(0x8005, 0xC000, Why::Breakpoint));
        m.t.clear();
        const Result r = m.d.source_step(m.a, SS::Over);
        const auto st  = m.d.state();
        // a stale Temporary at an address the leg did not arm ends the step too (as Other)
        SrcStepper n({0x8000, 0x8010});
        n.at_pc(0x8000);
        n.t.on_resume.push_back(Stepper::land(0x8005, 0xC000, Why::Temporary));
        const Result r2 = n.d.source_step(n.a, SS::Over);
        // a read of the step's watch is the step's own: it does not end the step as a user stop
        SrcStepper w({0x8000, 0x8003});
        w.bytes(0x8000, {0xCD, 0x00, 0xA0});
        w.bytes(0xA000, {0xC9});
        w.at_pc(0x8000);
        w.word(0xBFFE, 0x8003);
        w.t.on_resume.push_back(Stepper::land(0xA000, 0xBFFE));
        w.t.on_resume.push_back([](FakeTarget& f) {   // the RET read the slot: SP above it, PC at the word
            f.regs.PC = 0x8003;
            f.regs.SP = 0xC000;
            f.run.pc  = 0x8003;
            TargetStop ts;
            ts.why  = Why::WatchRead;
            ts.addr = 0xBFFE;
            f.stops.push_back(ts);
        });
        const Result r3 = w.d.source_step(w.a, SS::Over);
        check("TGT-08-09", "attribution: a user Breakpoint outside the leg ends the step with Breakpoint; a stale "
                           "Temporary outside the leg ends it paused; a read of the step's own watch is the step's "
                           "landing (Ended, Step), not a user stop",
              r == Result::Ok && st.paused && st.pc == 0x8005 && st.pause_reason.kind == PauseReason::Kind::Breakpoint &&
                  r2 == Result::Ok && n.d.state().paused && n.d.state().pc == 0x8005 && r3 == Result::Ok &&
                  w.d.state().pc == 0x8003 && w.d.state().pause_reason.kind == PauseReason::Kind::Step &&
                  w.t.resumed_with.size() == 2);
    }
    {   // TGT-08-10: the stop address attributes, the registers judge
        SrcStepper m({0x8000, 0x8002});
        m.bytes(0x8000, {0x00, 0x00});
        m.at_pc(0x8000);
        m.t.on_resume.push_back([](FakeTarget& f) {   // reported at the temporary, registers still inside line 1
            f.regs.PC = 0x8001;
            f.regs.SP = 0xC000;
            f.run.pc  = 0x8001;
            TargetStop ts;
            ts.why  = Why::Temporary;
            ts.addr = 0x8002;
            f.stops.push_back(ts);
        });
        m.t.on_resume.push_back(Stepper::land(0x8002, 0xC000));
        const Result r = m.d.source_step(m.a, SS::Over);
        check("TGT-08-10", "a stop reported at 0x8002 with the registers at 0x8001 is attributed to the leg by its "
                           "address and judged at the registers' PC (still line 1): the step goes on and ends at 0x8002",
              r == Result::Ok && m.t.resumed_with.size() == 2 && m.d.state().pc == 0x8002);
    }
    {   // TGT-08-11: run_to_source_line
        const std::string sld = "|SLD.data.version|1\nx.asm|1||0" + std::string(kNextDevice) +
                                "x.asm|3||0|36|32768|T|\nx.asm|5||0|36|32776|T|\nx.asm|3||0|36|32784|T|\nx.asm|4||0|36|32800|T|\n";
        SrcStepper m({}, sld);
        m.at_pc(0x8800);
        m.t.caps = all_but({Capability::RunToCursor});
        const Result missing = m.d.run_to_source_line(m.a, "x.asm:3");
        m.t.caps = CapabilitySet::all();
        const Result none = m.d.run_to_source_line(m.a, "x.asm:99");
        m.t.run.paused = false;
        const Result running = m.d.run_to_source_line(m.a, "x.asm:3");
        m.t.run.paused = true;
        const size_t resumes_before = m.t.resumed_with.size();
        m.t.on_resume.push_back([](FakeTarget& f) {   // the stop names the page behind the address, as DZRP's bank does
            f.regs.PC = 0x8010;
            f.regs.SP = 0xC000;
            f.run.pc  = 0x8010;
            TargetStop ts;
            ts.why  = Why::Breakpoint;
            ts.addr = 0x8010;
            ts.page = 36;
            f.stops.push_back(ts);
        });
        m.t.clear();
        const Result r = m.d.run_to_source_line(m.a, "x.asm:3");
        const bool asked = m.t.count("add_breakpoint") == 2 && m.t.resumed_with.size() == resumes_before + 1 &&
                           m.t.resumed_with.back().count == 0;
        m.pump();
        const auto st = m.d.state();
        bool page_q = false;
        for (const auto& c : m.t.calls) page_q = page_q || c.find("add_breakpoint(32768,36)") != std::string::npos;
        check("TGT-08-11", "run_to_source_line: RunToCursor missing Unsupported, no starts RefusedUnavailable, a running "
                           "target RefusedRunning; a line with two starts adds two page-qualified breakpoints and ONE "
                           "resume with no temporaries; a stop at the SECOND start reports RunTo at it",
              missing == Result::Unsupported && none == Result::RefusedUnavailable &&
                  running == Result::RefusedRunning && r == Result::Ok && asked && st.paused &&
                  st.pc == 0x8010 && st.pause_reason.kind == PauseReason::Kind::RunTo &&
                  st.pause_reason.addr == 0x8010 && page_q,
              std::to_string(r == Result::Ok) + std::to_string(asked) + std::to_string(st.paused) + " pc " +
                  std::to_string(st.pc) + " kind " + std::to_string(static_cast<int>(st.pause_reason.kind)) + " addr " +
                  std::to_string(st.pause_reason.addr) + " page_q " + std::to_string(page_q) + " calls:" + [&] { std::string c; for (const auto& x : m.t.calls) c += " " + x; return c; }() + " resumes " + std::to_string(m.t.resumed_with.size()) + "/" + std::to_string(resumes_before) + " / " +
                  std::to_string(missing == Result::Unsupported) + std::to_string(none == Result::RefusedUnavailable) +
                  std::to_string(running == Result::RefusedRunning));
    }
    {   // TGT-08-12: a return slot at $FFFF cannot be watched
        SrcStepper m({0x8000, 0x8003});
        m.bytes(0x8000, {0xCD, 0x00, 0xA0});
        m.bytes(0xA000, {0xC9});
        m.at_pc(0x8000);
        m.t.regs.SP = 0x0001;
        m.t.ram[0xFFFF] = 0x03;   // the pushed return address 0x8003, across the wrap
        m.t.ram[0x0000] = 0x80;
        m.t.on_resume.push_back(Stepper::land(0xA000, 0xFFFF));
        m.t.on_resume.push_back(Stepper::land(0x8003, 0x0001));
        const Result r = m.d.source_step(m.a, SS::Over);
        check("TGT-08-12", "a CALL made at SP = 1 (return slot $FFFF): no watch is added (two bytes would wrap) and the "
                           "frame runs as observed single steps; the step lands at 0x8003",
              r == Result::Ok && m.t.count("add_watchpoint") == 0 && m.t.resumed_with.size() == 2 &&
                  m.d.state().pc == 0x8003);
    }
    {   // RSSTEP-38: no Watchpoints, a callee that consumes its return slot (l_case shape: POP HL ... JP (HL))
        SrcStepper m({0x8000, 0x8003, 0x8010});
        m.bytes(0x8000, {0xCD, 0x00, 0xA0});   // CALL $A000 (unmapped)
        m.bytes(0xA000, {0xE1, 0x23, 0xE9});   // POP HL ; INC HL ; JP (HL): returns past an inline byte, so the proof refuses it
        m.at_pc(0x8000);
        m.word(0xBFFE, 0x8003);
        m.t.regs.HL = 0x8010;                  // where the JP (HL) goes: a mapped case label
        m.t.caps = all_but({Capability::Watchpoints});
        m.t.on_resume.push_back(Stepper::land(0xA000, 0xBFFE));   // the CALL
        m.t.on_resume.push_back(Stepper::land(0xA002, 0xC000));   // up to the JP (HL), the POP having run
        m.t.on_resume.push_back(Stepper::land(0x8010, 0xC000));   // the JP (HL) itself
        const Result r = m.d.source_step(m.a, SS::Over);
        check("RSSTEP-38", "without Watchpoints Over a call into a callee that pops its return address and jumps to a case "
                           "label (l_case) stays exact: three observed legs, no watch, the frame ends at the JP (HL) and "
                           "the step lands on the case label",
              r == Result::Ok && m.t.count("add_watchpoint") == 0 && m.t.resumed_with.size() == 3 &&
                  m.d.state().pc == 0x8010 && m.d.state().paused);
    }
    {   // TGT-08-13: the boundary is judged before the user's breakpoints are delivered
        SrcStepper m({0x8000, 0x8002, 0x8010});
        m.bytes(0x8000, {0x00, 0x00, 0x00});
        m.at_pc(0x8000);
        jnext::dbg::Subscription s;
        s.kind        = jnext::dbg::EventKind::Execute;
        s.filter.lo   = s.filter.hi = 0x8002;
        s.action      = jnext::dbg::Action::Stop;
        (void)m.d.subscribe(m.a, s);
        m.t.on_resume.push_back(Stepper::land(0x8002, 0xC000, Why::Breakpoint));
        m.t.clear();
        const Result r = m.d.source_step(m.a, SS::Over);
        const auto st  = m.d.state();
        // the same breakpoint at a landing that is NOT the boundary (a callee's first instruction) is delivered
        SrcStepper n({0x8000, 0x8003});
        n.bytes(0x8000, {0xCD, 0x00, 0xA0});
        n.bytes(0xA000, {0xC9});
        n.at_pc(0x8000);
        n.word(0xBFFE, 0x8003);
        jnext::dbg::Subscription s2 = s;
        s2.filter.lo = s2.filter.hi = 0xA000;
        (void)n.d.subscribe(n.a, s2);
        n.t.on_resume.push_back(Stepper::land(0xA000, 0xBFFE, Why::Breakpoint));
        n.t.clear();
        const Result r2 = n.d.source_step(n.a, SS::Over);
        const auto st2  = n.d.state();
        check("TGT-08-13", "a user breakpoint on the step's own boundary does not stop it (the boundary is judged before "
                           "the delivery: Step, not Breakpoint); the same breakpoint at a landing that is not the "
                           "boundary (a callee's first instruction) stops the step with Breakpoint",
              r == Result::Ok && st.paused && st.pc == 0x8002 && st.pause_reason.kind == PauseReason::Kind::Step &&
                  r2 == Result::Ok && st2.paused && st2.pc == 0xA000 &&
                  st2.pause_reason.kind == PauseReason::Kind::Breakpoint);
    }
    {   // TGT-08-14: Out with nothing to step out of is one instruction
        SrcStepper m({0x8000, 0x8001});
        m.bytes(0x8000, {0x00, 0x00});
        m.at_pc(0x8000);
        m.t.on_resume.push_back(Stepper::land(0x8001, 0xC000));
        const Result r = m.d.source_step(m.a, SS::Out);
        check("TGT-08-14", "Out with an empty call stack is ONE single step (one resume to the successor 0x8001, no "
                           "watch, no breakpoint), as the local step",
              r == Result::Ok && m.t.resumed_with.size() == 1 && m.t.resumed_with[0].count == 1 &&
                  m.t.resumed_with[0].addr[0] == 0x8001 && m.t.count("add_watchpoint") == 0 &&
                  m.t.count("add_breakpoint") == 0 && m.d.state().pc == 0x8001);
    }
    {   // TGT-08-15: RST $08 returns past its function byte
        SrcStepper m({0x8000, 0x8002});
        m.bytes(0x8000, {0xCF, 0x9A, 0x00});   // RST $08 : DEFB $9A
        m.at_pc(0x8000);
        m.t.on_resume.push_back(Stepper::land(0x8002, 0xC000));
        const Result r = m.d.source_step(m.a, SS::Over);
        check("TGT-08-15", "RST $08 (the esxDOS call): the single step asks for the byte after its function byte "
                           "(0x8002) only, not for $0008 (the handler is the target's), and the step lands there with "
                           "the frame never opened",
              r == Result::Ok && m.t.resumed_with.size() >= 1 && m.t.resumed_with[0].count == 1 &&
                  m.t.resumed_with[0].addr[0] == 0x8002 && m.d.state().pc == 0x8002,
              "r=" + std::to_string(static_cast<int>(r)) + " n=" + std::to_string(m.t.resumed_with.size()) +
                  (m.t.resumed_with.empty() ? std::string()
                                            : " c=" + std::to_string(m.t.resumed_with[0].count) + " a0=" +
                                                  std::to_string(m.t.resumed_with[0].addr[0]) + " a1=" +
                                                  std::to_string(m.t.resumed_with[0].addr[1])) +
                  " pc=" + std::to_string(m.d.state().pc));
    }
    {   // TGT-08-16: a user read watch with the step's own tuple is borrowed and delivered
        SrcStepper m({0x8000, 0x8003});
        m.bytes(0x8000, {0xCD, 0x00, 0xA0});
        m.bytes(0xA000, {0xC9});
        m.at_pc(0x8000);
        m.word(0xBFFE, 0x8003);
        jnext::dbg::Subscription w;
        w.kind      = jnext::dbg::EventKind::Mem;
        w.filter.lo = 0xBFFE;
        w.filter.hi = 0xBFFF;
        w.access    = jnext::dbg::Access::Read;
        w.action    = jnext::dbg::Action::Stop;
        (void)m.d.subscribe(m.a, w);
        m.t.clear();
        m.t.on_resume.push_back(Stepper::land(0xA000, 0xBFFE));
        m.t.on_resume.push_back([](FakeTarget& f) {
            f.regs.PC = 0x8003;
            f.regs.SP = 0xC000;
            f.run.pc  = 0x8003;
            TargetStop ts;
            ts.why  = Why::WatchRead;
            ts.addr = 0xBFFE;
            f.stops.push_back(ts);
        });
        const Result r = m.d.source_step(m.a, SS::Over);
        const auto st  = m.d.state();
        check("TGT-08-16", "a user Read watch with exactly the step's tuple on the stepped-over call's return slot is "
                           "BORROWED (the step adds and removes no watch) and the read that ends the call is delivered "
                           "to it: the step ends with Watch, as the local step does",
              r == Result::Ok && m.t.count("add_watchpoint") == 0 && m.t.count("remove_watchpoint") == 0 &&
                  st.paused && st.pause_reason.kind == PauseReason::Kind::Watch);
    }
    {   // TGT-08-17: a stop nobody claims inside a stepped-over call is resumed
        SrcStepper m({0x8000, 0x8003});
        m.bytes(0x8000, {0xCD, 0x00, 0xA0});
        m.bytes(0xA000, {0x00, 0xC9});
        m.at_pc(0x8000);
        m.word(0xBFFE, 0x8003);
        jnext::dbg::Subscription b;
        b.kind        = jnext::dbg::EventKind::Execute;
        b.filter.lo   = b.filter.hi = 0xA001;
        b.action      = jnext::dbg::Action::Stop;
        b.condition   = [](const jnext::dbg::Event&, const Debugger&) { return false; };
        (void)m.d.subscribe(m.a, b);
        m.t.clear();
        m.t.on_resume.push_back(Stepper::land(0xA000, 0xBFFE));
        m.t.on_resume.push_back(Stepper::land(0xA001, 0xBFFE, Why::Breakpoint));   // the user's, condition false
        m.t.on_resume.push_back(Stepper::land(0x8003, 0xC000));
        const Result r = m.d.source_step(m.a, SS::Over);
        check("TGT-08-17", "a user breakpoint with a false condition inside a stepped-over call is resumed at once (the "
                           "leg's temporaries re-sent) and the step goes on to land after the call",
              r == Result::Ok && m.t.resumed_with.size() == 3 && m.t.resumed_with[2].count == 1 &&
                  m.t.resumed_with[2].addr[0] == 0x8003 && m.d.state().paused && m.t.stops.empty() &&
                  m.d.state().pc == 0x8003 && m.d.state().pause_reason.kind == PauseReason::Kind::Step);
    }
    {   // TGT-08-18: no Watchpoints, a __z88dk_callee-shaped routine: the PUSH is seen
        SrcStepper m({0x8000, 0x8003});
        m.bytes(0x8000, {0xCD, 0x00, 0xA0});
        // A000: POP HL ; POP DE ; PUSH HL ; LD HL,A010 ; JP (HL) | A010: RET
        m.bytes(0xA000, {0xE1, 0xD1, 0xE5, 0x21, 0x10, 0xA0, 0xE9});
        m.bytes(0xA010, {0xC9});
        m.at_pc(0x8000);
        m.word(0xBFFE, 0x8003);
        m.word(0xC000, 0x8003);   // where the PUSH HL leaves the return address
        m.t.regs.HL = 0xA010;
        m.t.caps = all_but({Capability::Watchpoints});
        m.t.on_resume.push_back(Stepper::land(0xA000, 0xBFFE));   // the CALL
        m.t.on_resume.push_back(Stepper::land(0xA002, 0xC002));   // up to the PUSH, the POPs having run
        m.t.on_resume.push_back(Stepper::land(0xA003, 0xC000));   // the PUSH itself
        m.t.on_resume.push_back(Stepper::land(0xA006, 0xC000));   // up to the JP (HL)
        m.t.on_resume.push_back(Stepper::land(0xA010, 0xC000));   // the JP (HL): the stored copy keeps the frame
        m.t.on_resume.push_back(Stepper::land(0x8003, 0xC002));   // the RET
        const Result r = m.d.source_step(m.a, SS::Over);
        check("TGT-08-18", "without Watchpoints a __z88dk_callee-shaped routine (POP ret; POP arg; PUSH ret; ...; JP (HL); "
                           "RET) is stepped exactly: the PUSH is single-stepped (a one-instruction leg to 0xA003), the "
                           "stored copy keeps the frame across the JP (HL), and the step lands after the call",
              r == Result::Ok && m.t.count("add_watchpoint") == 0 && m.t.resumed_with.size() == 6 &&
                  m.t.resumed_with[2].count == 1 && m.t.resumed_with[2].addr[0] == 0xA003 && m.d.state().pc == 0x8003);
    }
    {   // TGT-08-19: a refused CMD 42 is remembered
        SrcStepper m({0x8000, 0x8003});
        m.bytes(0x8000, {0xCD, 0x00, 0xA0});
        m.bytes(0xA000, {0xC9});
        m.at_pc(0x8000);
        m.word(0xBFFE, 0x8003);
        m.t.add_wp_status = Result::RefusedUnavailable;
        m.t.on_resume.push_back(Stepper::land(0xA000, 0xBFFE));
        m.t.on_resume.push_back(Stepper::land(0x8003, 0xC000));
        const Result r = m.d.source_step(m.a, SS::Over);
        check("TGT-08-19", "add_watchpoint refused while Watchpoints is served: the watch is asked for ONCE, never again in "
                           "the step, and the step still lands exactly (the RET single-stepped)",
              r == Result::Ok && m.t.count("add_watchpoint") == 1 && m.t.resumed_with.size() == 2 &&
                  m.d.state().pc == 0x8003);
    }
    {   // TGT-08-20: diff-sync drops what the next leg does not need
        SrcStepper m({0x8000, 0x8007, 0x8010, 0x8014});
        // JR Z,8010 ; JR Z,8014 ; CALL A000 ; (8007 the fall-through line)
        m.bytes(0x8000, {0x28, 0x0E, 0x28, 0x10, 0xCD, 0x00, 0xA0});
        m.bytes(0xA000, {0xC9});
        m.at_pc(0x8000);
        m.word(0xBFFE, 0x8007);
        m.t.on_resume.push_back(Stepper::land(0x8004, 0xC000));   // the CALL, reached
        m.t.on_resume.push_back(Stepper::land(0xA000, 0xBFFE));   // the CALL, single-stepped
        m.t.on_resume.push_back(Stepper::land(0x8007, 0xC000));   // back, the boundary
        const Result r = m.d.source_step(m.a, SS::Over);
        size_t second_resume = 0, removed_at = 0, seen = 0;
        for (size_t i = 0; i < m.t.calls.size(); ++i) {
            if (m.t.calls[i].rfind("resume", 0) == 0 && ++seen == 2) second_resume = i;
            if (m.t.calls[i].rfind("remove_breakpoint", 0) == 0 && removed_at == 0) removed_at = i;
        }
        check("TGT-08-20", "a CMD 40 held for the first leg (a third exit) is removed BEFORE the second resume, which "
                           "does not need it (diff-sync), not only at the end of the step",
              r == Result::Ok && m.t.count("add_breakpoint") == 1 && m.t.count("remove_breakpoint") == 1 &&
                  removed_at != 0 && second_resume != 0 && removed_at < second_resume && m.d.state().pc == 0x8007,
              std::to_string(removed_at) + "/" + std::to_string(second_resume));
    }
    {   // TGT-08-21: Into at a CALL whose breakpoint was refused: the mapped callee is where it stops
        SrcStepper m({0x8000, 0x8005, 0x8010, 0x8100});
        // CALL Z,8100 ; JR Z,8010 ; NOP (8005)
        m.bytes(0x8000, {0xCC, 0x00, 0x81, 0x28, 0x0B, 0x00});
        m.bytes(0x8100, {0x00, 0xC9});
        m.at_pc(0x8000);
        m.word(0xBFFE, 0x8003);
        m.t.add_bp_status = Result::RefusedUnavailable;
        m.t.on_resume.push_back(Stepper::land(0x8100, 0xBFFE));
        const Result r = m.d.source_step(m.a, SS::Into);
        check("TGT-08-21", "Into at CALL Z,8100 (mapped callee) with CMD 40 refused: the CALL is single-stepped and the "
                           "step ends at the callee's first line, as the local Into does (no frame is kept for it)",
              r == Result::Ok && m.t.resumed_with.size() == 1 && m.d.state().pc == 0x8100 && m.d.state().paused);
    }
    {   // TGT-08-22: a CALL into memory the target cannot break at runs as one opaque Over
        SrcStepper m({0x8000, 0x8003});
        m.bytes(0x8000, {0xCD, 0x00, 0xA0});
        m.bytes(0xA000, {0xC9});
        m.at_pc(0x8000);
        m.word(0xBFFE, 0x8003);
        m.t.unbreakable = {{0xA000, 0xBFFF}};
        m.t.on_resume.push_back(Stepper::land(0x8003, 0xC000));
        const Result r = m.d.source_step(m.a, SS::Into);
        const Result r2 = [&] {
            SrcStepper n({0x8000, 0x8003});
            n.bytes(0x8000, {0xCD, 0x00, 0xA0});
            n.at_pc(0x8000);
            n.t.unbreakable = {{0xA000, 0xBFFF}};
            n.t.on_resume.push_back(Stepper::land(0x8003, 0xC000));
            return n.d.source_step(n.a, SS::Over);
        }();
        check("TGT-08-22", "Into and Over of a CALL whose callee the target cannot break at (ROM, reserved pages): ONE resume to the "
                           "return point 0x8003 (the Over successor), no watch, no frame, and the step lands there",
              r == Result::Ok && r2 == Result::Ok && m.t.resumed_with.size() == 1 && m.t.resumed_with[0].count == 1 &&
                  m.t.resumed_with[0].addr[0] == 0x8003 && m.t.count("add_watchpoint") == 0 && m.d.state().pc == 0x8003);
    }
    {   // TGT-08-23: a refused resume is a refusal with a log line, never a silent Unsupported
        SrcStepper m({0x8000, 0x8002});
        m.bytes(0x8000, {0x00, 0x00});
        m.at_pc(0x8001);
        m.t.unbreakable = {{0x8002, 0x8002}};   // the only successor (and the boundary)
        const Result r = m.d.source_step(m.a, SS::Over);
        check("TGT-08-23", "a step whose only successor the target cannot break at is refused (RefusedUnavailable), with a "
                           "'Source step refused' line, and nothing is resumed",
              r == Result::RefusedUnavailable && m.sl.has("Source step refused") && m.t.count("resume") == 0);
    }
    {   // TGT-08-24: a target that refuses the resume (RefusedUnavailable) is a refusal, not a lost link
        SrcStepper m({0x8000, 0x8002});
        m.bytes(0x8000, {0x00, 0x00});
        m.at_pc(0x8000);
        m.t.resume_status = Result::RefusedUnavailable;
        const Result r = m.d.source_step(m.a, SS::Over);
        check("TGT-08-24", "a resume the target refuses (RefusedUnavailable) ends the source step with that refusal and a log "
                           "line, not as Unsupported (a lost link)",
              r == Result::RefusedUnavailable && m.sl.has("Source step"));
    }
}

// ---------------------------------------------------------------------------
// TGT-09 - the call stack of a facade over a target (epic #486 R3.4)
// ---------------------------------------------------------------------------

static void tgt09_rows() {
    using jnext::dbg::Capability;
    const auto two_frames = [](Stepper& m) {
        m.t.regs.SP = 0xC000;
        // CALL $A000 at 0x8000 (returns to 0x8003) and CALL $A100 at 0x8100 (returns to 0x8103)
        m.t.ram[0x8000] = 0xCD; m.t.ram[0x8001] = 0x00; m.t.ram[0x8002] = 0xA0;
        m.t.ram[0x8100] = 0xCD; m.t.ram[0x8101] = 0x00; m.t.ram[0x8102] = 0xA1;
        m.word(0xC000, 0x8003);
        m.word(0xC002, 0x8103);
        m.t.run.paused = true;
    };
    {
        Stepper m;
        two_frames(m);
        const auto f = m.d.call_stack();
        const bool shape = f.size() == 2 && f[1].type == ::CallType::CALL && f[1].caller_pc == 0x8000 &&
                           f[1].target_pc == 0xA000 && f[1].sp_at_call == 0xC000 && f[0].caller_pc == 0x8100 &&
                           f[0].target_pc == 0xA100 && f[0].sp_at_call == 0xC002;
        bool all_rec = !f.empty(), space = !f.empty();
        for (const auto& x : f) {
            all_rec = all_rec && x.reconstructed;
            space   = space && x.caller_space == MemSpace::page(36);
        }
        check("TGT-09-01", "paused, a stack holding two return addresses behind CALLs: call_stack() is the two frames "
                           "oldest first, every one reconstructed, caller_space the slot's page; tracking stays off "
                           "and cannot be switched on",
              shape && all_rec && space && !m.d.call_stack_enabled() &&
                  m.d.set_call_stack_enabled(m.a, true) == Result::Unsupported);
    }
    {
        Stepper m;
        two_frames(m);
        (void)m.d.call_stack();
        const size_t reads1 = m.t.reads.size();
        (void)m.d.call_stack();
        const bool cached = m.t.reads.size() == reads1 && reads1 > 0;
        const uint8_t v = 0x55;
        (void)m.d.poke(m.a, MemSpace::cpu(), 0x9000, 1, &v);
        const size_t reads2 = m.t.reads.size();
        (void)m.d.call_stack();
        const bool after_poke = m.t.reads.size() > reads2;
        (void)m.d.set_register(m.a, RegId::SP, 0xC002);
        m.t.regs.SP = 0xC002;
        const size_t reads3 = m.t.reads.size();
        const size_t n_sp = m.d.call_stack().size();
        const bool after_reg = m.t.reads.size() > reads3 && n_sp == 1;
        m.t.on_resume.push_back(Stepper::land(0x8003, 0xC000));
        (void)m.d.run(m.a);
        m.pump();
        const size_t reads4 = m.t.reads.size();
        (void)m.d.call_stack();
        const bool after_stop = m.t.reads.size() > reads4;
        check("TGT-09-02", "a second call_stack() reads nothing; a poke, a register write and a resume plus stop each "
                           "make the next one rebuild",
              cached && after_poke && after_reg && after_stop);
    }
    {
        Stepper m;
        two_frames(m);
        const auto at_stop = m.d.call_stack();
        m.t.run.paused = false;
        const size_t reads1 = m.t.reads.size();
        const auto running = m.d.call_stack();
        const size_t reads_run1 = m.t.reads.size();
        // a poke while it runs moves the revision: the answer is still the last stop's, read from nothing
        const uint8_t pv = 0x77;
        (void)m.d.poke(m.a, MemSpace::cpu(), 0x9000, 1, &pv);
        const size_t reads_poke = m.t.reads.size();
        const auto running2 = m.d.call_stack();
        const bool kept = running.size() == at_stop.size() && reads_run1 == reads1 &&
                          running2.size() == at_stop.size() && m.t.reads.size() == reads_poke;
        Stepper n;
        two_frames(n);
        n.t.caps = all_but({Capability::Memory});
        n.t.clear();
        const auto none = n.d.call_stack();
        check("TGT-09-03", "while the target runs call_stack() is the last stop's frames with no read; without Memory it "
                           "is empty and nothing is read",
              kept && at_stop.size() == 2 && none.empty() && n.t.reads.empty() && n.t.calls.empty(),
              "kept " + std::to_string(kept) + " at_stop " + std::to_string(at_stop.size()) + " none " +
                  std::to_string(none.size()) + " reads " + std::to_string(n.t.reads.size()) + " calls " +
                  std::to_string(n.t.calls.size()) + " running " + std::to_string(running.size()) + "/" +
                  std::to_string(running2.size()) + " reads1 " + std::to_string(reads1) + "/" +
                  std::to_string(reads_poke) + "/" + std::to_string(m.t.reads.size()));
    }
    {
        Stepper m;
        two_frames(m);
        m.t.clear();
        (void)m.d.call_stack();
        bool cand_range = false;   // the bytes of the CALL at 0x8000, found through the stack word 0x8003
        if (m.t.prefetched.size() == 2)
            for (const auto& r : m.t.prefetched[1]) cand_range = cand_range || (r.first == 0x8000 && r.second == 3);
        // RAM only in slot 4 (the PC) and slot 6 (the stack, all zero): every possible caller (the words are 0, so
        // 0xFFFD and 0xFFFF in slot 7) is in ROM while the PC is not: the ROM rule rejects them all.
        Stepper n;
        n.t.regs.SP = 0xC000;
        n.t.regs.PC = 0x8000;
        for (int i = 0; i < 8; ++i) n.t.slots[i].is_rom = i != 4 && i != 6;
        n.t.clear();
        (void)n.d.call_stack();
        check("TGT-09-04", "a rebuild prefetches twice (the stack window, then the bytes before every possible return "
                           "address, among them the CALL at 0x8000); with every caller rejected by the ROM rule only "
                           "the window is prefetched",
              m.t.count("prefetch_cpu") == 2 && cand_range && n.t.count("prefetch_cpu") == 1);
    }
}


// ── TGT-09-05..12: Step Out by return address on a facade over a target (R3.4) ──────────────────────
//
// Oracle: the local Step Out lands at the first RET that pops past the SP it was armed at (`step_out_returned()`); the
// return slot S of the innermost walked frame is read by that RET, which pops W = word(S) with SP = S + 2.
static void tgt09o_rows() {
    using jnext::dbg::Capability;
    using jnext::dbg::PauseReason;
    using jnext::dbg::TargetStop;
    using Why = TargetStop::Why;
    // CALL $A000 at $8000 (returns to $8003), the word at S = $C000, the PC inside the routine at its entry.
    const auto frame = [](Stepper& m) {
        m.t.ram[0x8000] = 0xCD; m.t.ram[0x8001] = 0x00; m.t.ram[0x8002] = 0xA0;
        m.t.ram[0x8003] = 0x00;   // NOP at the return address
        m.word(0xC000, 0x8003);
        m.code(0xA000, {0x00});
        m.t.regs.SP = 0xC000;
        m.t.run.paused = true;
        m.t.clear();
    };
    const auto watch_stop = [](uint16_t pc, uint16_t sp) {
        return [pc, sp](FakeTarget& f) {
            f.regs.PC = pc;
            f.regs.SP = sp;
            f.run.pc  = pc;
            TargetStop ts;
            ts.why  = Why::WatchRead;
            ts.addr = 0xC000;
            f.stops.push_back(ts);
        };
    };
    const auto resumed_w = [](const Stepper& m, size_t i) {
        return i < m.t.resumed_with.size() && m.t.resumed_with[i].count == 1 && m.t.resumed_with[i].addr[0] == 0x8003;
    };
    {   // TGT-09-05
        Stepper m;
        frame(m);
        m.t.on_resume.push_back(Stepper::land(0x8003, 0xC002));
        const Result r = m.d.step_out(m.a);
        m.pump();
        check("TGT-09-05", "Step Out with a walked frame (S = $C000, W = $8003): ONE resume carrying {W}, one read watch on S..S+1, a stop "
                           "at W with SP = S+2 ends it (paused, Step), and the watch is removed",
              r == Result::Ok && m.t.resumed_with.size() == 1 && resumed_w(m, 0) && m.t.count("add_watchpoint") == 1 &&
                  m.t.count("remove_watchpoint") == 1 && m.d.state().paused &&
                  m.d.state().pause_reason.kind == PauseReason::Kind::Step,
              std::to_string(m.t.resumed_with.size()) + " resumes");
    }
    {   // TGT-09-06
        Stepper m;
        frame(m);
        m.t.on_resume.push_back(Stepper::land(0x8003, 0xBFF0));   // a deeper activation returned to the same address
        m.t.on_resume.push_back(Stepper::land(0x8003, 0xC002));
        (void)m.d.step_out(m.a);
        m.pump();
        const bool resumed_again = m.t.resumed_with.size() >= 2 && resumed_w(m, 1);
        m.pump();
        check("TGT-09-06", "a stop at W with SP < S is a deeper activation: resumed with {W} again and nothing is delivered; SP = S+2 then ends it",
              resumed_again && m.t.resumed_with.size() == 2 && m.d.state().paused && m.t.count("remove_watchpoint") == 1);
    }
    {   // TGT-09-07
        bool good = true;
        for (const uint16_t sp : {static_cast<uint16_t>(0xC000), static_cast<uint16_t>(0xC004)}) {
            Stepper m;
            frame(m);
            m.t.on_resume.push_back(Stepper::land(0x8003, sp));   // back at W without the RET of S
            (void)m.d.step_out(m.a);
            m.pump();
            // hand over: the watch is gone and the next resume carries the loop's successors from here (NOP at $8003 -> $8004)
            good = good && m.t.count("remove_watchpoint") == 1 && m.t.resumed_with.size() == 2 &&
                   m.t.resumed_with[1].count >= 1 && m.t.resumed_with[1].addr[0] == 0x8004 && !m.d.state().paused;
        }
        check("TGT-09-07", "a stop at W with SP == S, and one with SP == S+4, is not the RET of S: the watch is removed and the loop takes "
                           "over from there (the next resume is the instruction's successor)",
              good);
    }
    {   // TGT-09-08
        bool done = false, other_pc = false, sp_s = false;
        {
            Stepper m; frame(m);
            m.t.on_resume.push_back(watch_stop(0x8003, 0xC002));
            (void)m.d.step_out(m.a); m.pump();
            done = m.d.state().paused && m.t.resumed_with.size() == 1 && m.t.count("remove_watchpoint") == 1;
        }
        {
            Stepper m; frame(m);
            m.t.on_resume.push_back(watch_stop(0x9000, 0xC002));   // SP = S+2 but a POP, not a RET (PC != word(S))
            m.t.ram[0x9000] = 0x00;
            (void)m.d.step_out(m.a); m.pump();
            other_pc = !m.d.state().paused && m.t.resumed_with.size() == 2 && m.t.count("remove_watchpoint") == 1;
        }
        {
            Stepper m; frame(m);
            m.t.on_resume.push_back(watch_stop(0x8003, 0xC000));   // the slot read with SP still at S
            (void)m.d.step_out(m.a); m.pump();
            sp_s = !m.d.state().paused && m.t.resumed_with.size() == 2 && m.t.count("remove_watchpoint") == 1;
        }
        check("TGT-09-08", "a read of S with SP = S+2 and PC == word(S) is the RET: done; with PC != word(S), or with SP == S, it is a hand-over",
              done && other_pc && sp_s);
    }
    {   // TGT-09-09
        Stepper m;
        frame(m);
        m.t.caps = all_but({Capability::Watchpoints});
        m.t.on_resume.push_back(Stepper::land(0x8003, 0xC002));
        (void)m.d.step_out(m.a); m.pump();
        check("TGT-09-09", "without Watchpoints: no add_watchpoint and no remove_watchpoint, only the temporary {W}",
              m.t.count("add_watchpoint") == 0 && m.t.count("remove_watchpoint") == 0 && m.t.resumed_with.size() == 1 && resumed_w(m, 0) &&
                  m.d.state().paused);
    }
    {   // TGT-09-10
        Stepper m;
        frame(m);
        jnext::dbg::Subscription sub;
        sub.kind      = jnext::dbg::EventKind::Mem;
        sub.filter.lo = 0xC000;
        sub.filter.hi = 0xC001;
        sub.access    = jnext::dbg::Access::Read;
        sub.action    = jnext::dbg::Action::Stop;
        const bool sub_ok = m.d.subscribe(m.a, sub).status == Result::Ok;
        const int adds0 = m.t.count("add_watchpoint");
        m.t.on_resume.push_back(watch_stop(0x9000, 0xC000));   // the user's watch fires on the slot
        (void)m.d.step_out(m.a); m.pump();
        const bool borrowed = m.t.count("add_watchpoint") == adds0 && m.t.count("remove_watchpoint") == 0;
        check("TGT-09-10", "a user Mem subscription with the exact tuple (S, S+1, Read) is BORROWED (no add, no remove by the step) and its "
                           "Stop ends the step",
              sub_ok && adds0 == 1 && borrowed && m.d.state().paused && m.t.resumed_with.size() == 1);
    }
    {   // TGT-09-11
        Stepper m;   // no word on the stack follows a CALL: the walk is empty
        m.code(0x8000, {0x00});
        m.t.regs.SP = 0xA000;
        m.t.clear();
        const Result r = m.d.step_out(m.a);
        check("TGT-09-11", "no frame (an empty walk): DeZog's loop from the start, the instruction's successor and no watch",
              r == Result::Ok && m.t.count("add_watchpoint") == 0 && m.t.resumed_with.size() == 1 && m.t.resumed_with[0].addr[0] == 0x8001);
    }
    {   // TGT-09-12
        // A trampoline pops its return address to read inline operands and keeps an adjusted one: the nearest word follows no CALL.
        Stepper m;
        m.t.ram[0x8000] = 0xCD; m.t.ram[0x8001] = 0x00; m.t.ram[0x8002] = 0xA0;
        m.word(0xC000, 0x9000);    // follows no CALL
        m.word(0xC002, 0x8003);    // the older frame
        m.code(0xA000, {0x00});
        m.t.regs.SP = 0xC000;
        m.t.clear();
        (void)m.d.step_out(m.a);
        check("TGT-09-12", "divergence pin: a stack whose nearest word follows no CALL (an adjusted return) plus an older CALL frame: W is the "
                           "older frame's return address",
              m.t.resumed_with.size() == 1 && resumed_w(m, 0));
    }
    {   // TGT-09-23
        // Core invalid (the stub has no program): there is no SP or PC to walk from, so no frame, no return-address resume
        // and no read watch; Step Out takes the instruction-by-instruction path.
        Stepper m;
        frame(m);
        m.t.validity.set(jnext::dbg::RegisterValidity::Field::Core, false);
        const Result r = m.d.step_out(m.a);
        check("TGT-09-23", "Step Out with the Core registers not known walks no frame: no read watch is added and no resume carries the walked return "
                           "address {W}; the instruction path runs",
              r == Result::Ok && m.t.count("add_watchpoint") == 0 && !(m.t.resumed_with.size() >= 1 && resumed_w(m, 0)),
              std::to_string(m.t.resumed_with.size()) + " resumes, " + std::to_string(m.t.count("add_watchpoint")) + " watches");
    }
    {   // TGT-09-22
        // A PUSH addr; RET routine leaves by a RET that does not read the walked slot: the step must not end at the pushed address.
        Stepper m;
        frame(m);
        m.t.on_resume.push_back(Stepper::land(0x9000, 0xC000, Why::Breakpoint));   // a stop nobody claims, at the pushed address
        m.t.on_resume.push_back(Stepper::land(0x8003, 0xC002));
        (void)m.d.step_out(m.a);
        m.pump();
        m.pump();
        check("TGT-09-22", "divergence pin (6): a stop at an address the routine jumped to by PUSH addr; RET is not the step's: it is resumed "
                           "with {W} again, and the step ends only at the return address",
              m.t.resumed_with.size() == 2 && resumed_w(m, 0) && resumed_w(m, 1) && m.d.state().paused && m.t.count("remove_watchpoint") == 1);
    }
    {   // TGT-09-21
        // A return address the target cannot break at (ROM, pages a stub reserves) is never a silent refusal: the loop takes the step.
        Stepper m;
        frame(m);
        m.t.unbreakable.push_back({0x8000, 0x8FFF});
        m.t.clear();
        const Result r = m.d.step_out(m.a);
        check("TGT-09-21", "a return address the target cannot break at: Step Out is not refused, nothing is armed there and no watch is set; "
                           "the loop runs from the PC",
              r == Result::Ok && m.t.count("add_watchpoint") == 0 && m.t.resumed_with.size() == 1 && m.t.resumed_with[0].addr[0] == 0xA001);
    }
}

int main() {
    loc_poke_rows();
    loc_refusal_rows();
    loc_mutate_text_rows();
    loc_state_rows();
    tgt01_dispatch_rows();
    tgt01_refusal_rows();
    tgt01_host_rows();
    tgt01_failure_rows();
    tgt01_source_rows();
    tgt02_rows();
    tgt05_rows();
    tgt07_rows();
    tgt06_rows();
    tgt08_rows();
    tgt09_rows();
    tgt09p_rows();
    tgt09o_rows();

    std::printf("\n======================================================\n");
    std::printf("Total: %4d  Passed: %4d  Failed: %4d  Skipped: %4d\n", g_total, g_pass, g_fail, g_skip);
    return g_fail == 0 ? 0 : 1;
}
