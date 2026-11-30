// walk_stack(): the call stack of a machine the debugger did not watch run, found by walking the stack.
//
// Oracle, not the code under test: the Z80 encodings (Zilog UM0080) of CALL nn (CD), CALL cc,nn
// (C4 CC D4 DC E4 EC F4 FC) and RST p (C7 CF D7 DF E7 EF F7 FF) and the return address each pushes
// (the address after the instruction), over synthetic memory. RST $38 (FF) is excluded on purpose:
// erased and unmapped memory read FF, and the IM 1 vector is entered by the interrupt, which pushes
// no RST. The contrast in SWK-02 is CallStack::reconstruct() on the same bytes.
//
// Run: ./build/test/stack_walk_test

#include "debug/stack_walk.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <functional>
#include <set>
#include <string>
#include <vector>
#include "../row_id.h"
#include "../nex_writer.h"

using namespace jnext::dbg;

static int g_total = 0, g_pass = 0, g_fail = 0;

struct Row {
    bool ok = true;
    int bad = 0;
    std::string why;
    void need(bool c, const std::string& w) {
        if (c) return;
        ok = false;
        if (++bad <= 3) why += (why.empty() ? "" : " | ") + w;
    }
};

static void check(const char* id, const char* desc, const Row& r) {
    report_row_id(id);
    ++g_total;
    if (r.ok) { ++g_pass; return; }
    ++g_fail;
    std::printf("  FAIL %s: %s (%d bad; first: %s)\n", id, desc, r.bad, r.why.c_str());
}

static std::string hx(unsigned v) { char b[16]; std::snprintf(b, sizeof b, "$%X", v); return b; }
static std::string show(const std::vector<CallFrame>& f) {
    std::string s = "[";
    for (size_t i = 0; i < f.size(); ++i)
        s += (i ? " " : "") + std::string(f[i].type == CallType::CALL ? "C" : "R") + hx(f[i].caller_pc) + ">" + hx(f[i].target_pc) + "@" + hx(f[i].sp_at_call);
    return s + "]";
}

struct Mem {
    uint8_t ram[65536];
    std::set<uint16_t> read_at;
    std::function<bool(uint16_t)> fail;
    Mem() { std::memset(ram, 0, sizeof ram); }
    void word(uint16_t a, uint16_t v) { ram[a] = v & 0xFF; ram[static_cast<uint16_t>(a + 1)] = v >> 8; }
    // CALL nn at `at` to `target`, and its return address stored at `slot`.
    void call(uint16_t at, uint16_t target, uint16_t slot) { ram[at] = 0xCD; word(static_cast<uint16_t>(at + 1), target); word(slot, static_cast<uint16_t>(at + 3)); }
    StackWalkInput input(uint16_t sp, uint16_t pc = 0x8000) {
        StackWalkInput in;
        in.sp = sp;
        in.pc = pc;
        in.read = [this](uint16_t a, uint8_t* v) {
            read_at.insert(a);
            if (fail && fail(a)) return false;
            *v = ram[a];
            return true;
        };
        return in;
    }
};

static bool is(const CallFrame& f, CallType t, uint16_t caller, uint16_t target, uint16_t slot) {
    return f.type == t && f.caller_pc == caller && f.target_pc == target && f.sp_at_call == slot;
}

// ---- SWK-01 -----------------------------------------------------------------------------------
static Row swk_01() {
    Row row;
    Mem m;
    m.call(0x8000, 0x9000, 0xFF00);
    m.call(0x7000, 0x8000, 0xFF02);
    StackWalkInput in = m.input(0xFF00);
    in.caller_space = [](uint16_t pc) { return jnext::dbg::MemSpace::page(pc >> 13); };
    const auto f = walk_stack(in);
    row.need(f.size() == 2, "two frames: " + show(f));
    if (f.size() == 2) {
        row.need(is(f[0], CallType::CALL, 0x7000, 0x8000, 0xFF02), "the older frame first: " + show(f));
        row.need(is(f[1], CallType::CALL, 0x8000, 0x9000, 0xFF00), "the newest last: " + show(f));
        row.need(f[0].reconstructed && f[1].reconstructed, "every frame is reconstructed");
        row.need(f[1].caller_space == jnext::dbg::MemSpace::page(4) && f[0].caller_space == jnext::dbg::MemSpace::page(3),
                 "caller_space comes from the callback");
        row.need(f[1].target_space == jnext::dbg::MemSpace::cpu() && !f[1].ret_stored, "target_space unrecorded");
    }
    return row;
}

// ---- SWK-02 -----------------------------------------------------------------------------------
static Row swk_02() {
    Row row;
    Mem m;
    m.call(0x8000, 0x9000, 0xFF4D);   // an odd SP: sccz80 allocates byte locals
    m.call(0x7000, 0x8000, 0xFF56);
    const auto f = walk_stack(m.input(0xFF4D));
    row.need(f.size() == 2 && is(f[0], CallType::CALL, 0x7000, 0x8000, 0xFF56) && is(f[1], CallType::CALL, 0x8000, 0x9000, 0xFF4D),
             "both found at odd and even addresses: " + show(f));
    CallStack cs;
    cs.set_stack_reader([&m](uint16_t a) { return m.ram[a]; });
    cs.reconstruct(0xFF4D);
    bool missed = true;
    for (const CallFrame& c : cs.frames()) missed = missed && c.sp_at_call != 0xFF56;
    row.need(missed && !cs.frames().empty(), "the word-aligned reconstruct() misses the return at $FF56 (the contrast)");
    return row;
}

// ---- SWK-03 -----------------------------------------------------------------------------------
static Row swk_03() {
    Row row;
    for (uint8_t op : {0xCD, 0xC4, 0xCC, 0xD4, 0xDC, 0xE4, 0xEC, 0xF4, 0xFC}) {
        Mem m;
        m.ram[0x8000] = op;
        m.word(0x8001, 0x9000);
        m.word(0xFF00, 0x8003);
        const auto f = walk_stack(m.input(0xFF00));
        row.need(f.size() == 1 && is(f[0], CallType::CALL, 0x8000, 0x9000, 0xFF00), "CALL opcode " + hx(op) + ": " + show(f));
    }
    for (uint8_t op : {0xC3, 0xC2, 0xCA, 0xDA, 0xFA, 0x3E, 0x21, 0xC5, 0xE9, 0xC9, 0x18}) {
        Mem m;
        m.ram[0x8000] = op;
        m.word(0x8001, 0x9000);
        m.word(0xFF00, 0x8003);
        const auto f = walk_stack(m.input(0xFF00));
        row.need(f.empty(), "a look-alike " + hx(op) + " is not a call: " + show(f));
    }
    for (uint16_t target : {0xC700, 0xDF00, 0xF700}) {                 // the operand's high byte is an RST opcode
        Mem m;
        m.call(0x8000, target, 0xFF00);
        const auto f = walk_stack(m.input(0xFF00));
        row.need(f.size() == 1 && is(f[0], CallType::CALL, 0x8000, target, 0xFF00), "CALL to " + hx(target) + " is a CALL, not an RST: " + show(f));
    }
    return row;
}

// ---- SWK-04 -----------------------------------------------------------------------------------
static Row swk_04() {
    Row row;
    for (uint8_t op : {0xC7, 0xCF, 0xD7, 0xDF, 0xE7, 0xEF, 0xF7}) {
        Mem m;
        m.ram[0x8000] = op;
        m.word(0xFF00, 0x8001);
        const auto f = walk_stack(m.input(0xFF00));
        row.need(f.size() == 1 && is(f[0], CallType::RST, 0x8000, op & 0x38, 0xFF00), "RST opcode " + hx(op) + ": " + show(f));
    }
    {
        Mem m;
        m.ram[0x8000] = 0xFF;                                          // RST $38 is never a frame
        m.word(0xFF00, 0x8001);
        row.need(walk_stack(m.input(0xFF00)).empty(), "RST $38 is not a frame");
    }
    {
        Mem m;
        std::memset(m.ram, 0xFF, sizeof m.ram);                        // erased memory
        row.need(walk_stack(m.input(0xFF00)).empty(), "memory full of $FF holds no frame");
        StackWalkInput in = m.input(0xFF00);
        in.c_slots = {0xFF10};                                         // not even from an exact C slot
        row.need(walk_stack(in).empty(), "nor does a C slot over $FF");
    }
    return row;
}

// ---- SWK-05 -----------------------------------------------------------------------------------
static Row swk_05() {
    Row row;
    auto rom = [](uint16_t a) { return a < 0x4000; };
    {
        Mem m;
        m.call(0x1000, 0x9000, 0xFF00);                                // a ROM caller
        StackWalkInput in = m.input(0xFF00, 0x8000);
        in.in_rom = rom;
        row.need(walk_stack(in).empty(), "a ROM caller is rejected with the PC in RAM");
        row.need(!m.read_at.count(0x1000) && !m.read_at.count(0x1001) && !m.read_at.count(0x1002),
                 "its bytes are never read");
    }
    {
        Mem m;
        m.call(0x1000, 0x9000, 0xFF00);
        StackWalkInput in = m.input(0xFF00, 0x0100);                   // the PC in ROM too
        in.in_rom = rom;
        const auto f = walk_stack(in);
        row.need(f.size() == 1 && is(f[0], CallType::CALL, 0x1000, 0x9000, 0xFF00), "accepted with the PC in ROM: " + show(f));
    }
    {
        Mem m;
        m.ram[0x1000] = 0xD7;                                          // an RST in ROM
        m.word(0xFF00, 0x1001);
        StackWalkInput in = m.input(0xFF00, 0x8000);
        in.in_rom = rom;
        row.need(walk_stack(in).empty() && !m.read_at.count(0x1000), "a ROM RST is rejected and unread");
    }
    return row;
}

// ---- SWK-06 -----------------------------------------------------------------------------------
static Row swk_06() {
    Row row;
    Mem m;
    m.call(0x8000, 0x9000, 0xFF10);                                    // s0
    m.call(0x7000, 0x8000, 0xFF20);                                    // s1
    m.call(0x6000, 0x7000, 0xFF08);                                    // planted below s0
    m.call(0x5000, 0x6000, 0xFF16);                                    // planted between s0 and s1
    m.call(0x4000, 0x5000, 0xFF30);                                    // above s1: the scan resumes
    StackWalkInput in = m.input(0xFF00);
    in.c_slots = {0xFF10, 0xFF20};
    const auto f = walk_stack(in);
    row.need(f.size() == 3 && is(f[0], CallType::CALL, 0x4000, 0x5000, 0xFF30) && is(f[1], CallType::CALL, 0x7000, 0x8000, 0xFF20) &&
             is(f[2], CallType::CALL, 0x8000, 0x9000, 0xFF10), "exactly the slots, then the scan above them: " + show(f));
    // A slot whose word follows no call yields nothing, and the next one still counts.
    Mem n;
    n.call(0x7000, 0x8000, 0xFF20);
    n.word(0xFF10, 0x1234);
    StackWalkInput in2 = n.input(0xFF00);
    in2.c_slots = {0xFF10, 0xFF20};
    const auto g = walk_stack(in2);
    row.need(g.size() == 1 && is(g[0], CallType::CALL, 0x7000, 0x8000, 0xFF20), "a slot with no call is skipped: " + show(g));
    return row;
}

// ---- SWK-07 -----------------------------------------------------------------------------------
static std::optional<uint16_t> fn_of(uint16_t a) {
    if (a >= 0x8000 && a < 0x9000) return 0x8000;
    if (a >= 0x9000 && a < 0xA000) return 0x9000;
    if (a >= 0xA000 && a < 0xB000) return 0xA000;
    return std::nullopt;
}
static Row swk_07() {
    Row row;
    {
        Mem m;                                                         // N: f calls g; O: stale, also from f (a helper)
        m.call(0x8100, 0x9000, 0xFF00);
        m.call(0x8200, 0x9100, 0xFF04);
        m.call(0xA100, 0x8000, 0xFF08);                                // a real caller of f
        StackWalkInput in = m.input(0xFF00);
        in.c_function_entry = fn_of;
        const auto f = walk_stack(in);
        row.need(f.size() == 2 && is(f[0], CallType::CALL, 0xA100, 0x8000, 0xFF08) && is(f[1], CallType::CALL, 0x8100, 0x9000, 0xFF00),
                 "the stale frame in the same function is dropped: " + show(f));
        StackWalkInput none = m.input(0xFF00);
        row.need(walk_stack(none).size() == 3, "without a C store nothing is stale");
    }
    {
        Mem m;                                                         // recursion: f calls f, f calls f
        m.call(0x8100, 0x8000, 0xFF00);
        m.call(0x8200, 0x8000, 0xFF04);
        StackWalkInput in = m.input(0xFF00);
        in.c_function_entry = fn_of;
        row.need(walk_stack(in).size() == 2, "recursion keeps both frames");
    }
    {
        Mem m;                                                         // an activation of f between: f calls f, that f calls g
        m.call(0x8100, 0x9000, 0xFF00);
        m.call(0x8200, 0x8000, 0xFF04);
        StackWalkInput in = m.input(0xFF00);
        in.c_function_entry = fn_of;
        row.need(walk_stack(in).size() == 2, "a call into f's own entry is a recursion level");
    }
    {
        Mem m;                                                         // a finished helper's leftover between two live f->f frames
        m.call(0x8100, 0x8000, 0xFF00);
        m.call(0x8200, 0x9100, 0xFF04);
        m.call(0x8300, 0x8000, 0xFF08);
        StackWalkInput in = m.input(0xFF00);
        in.c_function_entry = fn_of;
        const auto f = walk_stack(in);
        row.need(f.size() == 2 && is(f[0], CallType::CALL, 0x8300, 0x8000, 0xFF08) && is(f[1], CallType::CALL, 0x8100, 0x8000, 0xFF00),
                 "the leftover between two recursion frames is dropped: " + show(f));
    }
    return row;
}

// ---- SWK-08 -----------------------------------------------------------------------------------
static Row swk_08() {
    Row row;
    Mem m;
    m.call(0x8100, 0x9000, 0xFF10);                                    // newest
    m.call(0x7000, 0x8000, 0xFF20);                                    // the call into main ($8000)
    m.call(0x6000, 0x7000, 0xFF30);                                    // crt0's finished init call
    StackWalkInput in = m.input(0xFF10);
    in.c_main_entry = 0x8000;
    const auto f = walk_stack(in);
    row.need(f.size() == 2 && is(f[0], CallType::CALL, 0x7000, 0x8000, 0xFF20), "the frame entering main is the oldest: " + show(f));
    StackWalkInput no = m.input(0xFF10);
    row.need(walk_stack(no).size() == 3, "without c_main_entry it is found");
    StackWalkInput cs = m.input(0xFF10);                               // and from an exact C slot
    cs.c_main_entry = 0x8000;
    cs.c_slots = {0xFF10, 0xFF20};
    row.need(walk_stack(cs).size() == 2, "main's own C slot ends the walk before the scan");
    return row;
}

// ---- SWK-09 -----------------------------------------------------------------------------------
static Row swk_09() {
    Row row;
    {
        Mem m;
        m.call(0x8000, 0x9000, 0xA0FE);                                // floor + 254
        row.need(walk_stack(m.input(0xA000)).size() == 1, "a frame at floor+254 is found");
        Mem n;
        n.call(0x8000, 0x9000, 0xA100);                                // floor + 256
        row.need(walk_stack(n.input(0xA000)).empty(), "a frame at floor+256 is not");
    }
    {
        Mem m;
        m.call(0x8000, 0x9000, 0xFFFE);
        const auto f = walk_stack(m.input(0xFFFE));
        row.need(f.size() == 1 && is(f[0], CallType::CALL, 0x8000, 0x9000, 0xFFFE), "SP = $FFFE: the word at $FFFE is examined: " + show(f));
        row.need(!m.read_at.count(0x0000), "and nothing wraps to $0000 for the stack");
        Mem n;
        n.word(0xFFFE, 0x8003);
        const auto g = walk_stack(n.input(0xFFFF));
        row.need(g.empty() && !n.read_at.count(0x0000), "SP = $FFFF: no frame, no read past $FFFF");
    }
    {
        Mem m;
        m.call(0x8000, 0x9000, 0xA000);
        StackWalkInput in = m.input(0xA000);
        for (int i = 0; i < 300; ++i) in.c_slots.push_back(static_cast<uint16_t>(0xA000 + 2 * i));
        for (int i = 1; i < 300; ++i) m.word(static_cast<uint16_t>(0xA000 + 2 * i), 0x8003);
        const auto f = walk_stack(in);
        row.need(f.size() == CallStack::MAX_DEPTH, "MAX_DEPTH frames: " + std::to_string(f.size()));
        row.need(!f.empty() && f.back().sp_at_call == 0xA000 && f.front().sp_at_call == 0xA000 + 2 * 255, "the newest are kept");
    }
    {
        auto rom = [](uint16_t a) { return a < 0x4000; };
        Mem m;                                                         // SP = $0000: an empty stack at the top of memory
        m.call(0x8000, 0x9000, 0x0000);                                // the ROM word at $0000 looks like a return address
        StackWalkInput in = m.input(0x0000, 0x8100);
        in.in_rom = rom;
        const auto f = walk_stack(in);
        row.need(f.empty(), "SP=0 with ROM at 0: a ROM word is no return slot: " + show(f));
        bool low = false;
        for (uint16_t a = 0; a < 0x100; ++a) low = low || m.read_at.count(a);
        row.need(!low, "and the ROM is never read as stack");
        Mem c;
        c.call(0x8000, 0x9000, 0x0000);
        StackWalkInput cs = c.input(0x0000, 0x8100);
        cs.in_rom = rom;
        cs.c_slots = {0x0000};
        row.need(walk_stack(cs).empty() && !c.read_at.count(0x0000), "a C slot in ROM is no frame and is unread");
        Mem r;
        r.call(0x8000, 0x9000, 0x0000);
        const auto g = walk_stack(r.input(0x0000, 0x8100));            // RAM at 0: no in_rom
        row.need(g.size() == 1 && is(g[0], CallType::CALL, 0x8000, 0x9000, 0x0000), "SP=0 with RAM at 0 is scanned as before: " + show(g));
        Mem w;                                                         // a word at $FFFF straddles into the ROM at $0000
        w.ram[0x8000] = 0xCD;
        w.word(0x8001, 0x9000);
        w.ram[0xFFFF] = 0x03;
        w.ram[0x0000] = 0x80;
        StackWalkInput ws = w.input(0xFFFF, 0x8100);
        ws.in_rom = rom;
        ws.c_slots = {0xFFFF};
        row.need(walk_stack(ws).empty() && !w.read_at.count(0x0000), "a word whose high byte is in ROM is no return slot");
    }
    return row;
}

// ---- SWK-10 -----------------------------------------------------------------------------------
static Row swk_10() {
    Row row;
    Mem m;
    m.call(0x8000, 0x9000, 0xFF00);                                    // bytes 03 80 at $FF00, then 00 at $FF02
    m.ram[0xFF02] = 0x70;                                              // the word at $FF01 is $7080
    m.ram[0x707D] = 0xCD;                                              // a CALL before $7080: a frame IF $FF01 were scanned
    m.word(0x707E, 0x6000);
    const auto f = walk_stack(m.input(0xFF00));
    row.need(f.size() == 1 && is(f[0], CallType::CALL, 0x8000, 0x9000, 0xFF00), "the overlapping word is not a candidate: " + show(f));
    return row;
}

// ---- SWK-11 -----------------------------------------------------------------------------------
static Row swk_11() {
    Row row;
    {
        Mem m;
        m.call(0x8000, 0x9000, 0xFF00);
        m.call(0x7000, 0x8000, 0xFF08);
        m.call(0x6000, 0x7000, 0xFF20);
        m.fail = [](uint16_t a) { return a >= 0xFF10 && a < 0xFF18; };
        const auto f = walk_stack(m.input(0xFF00));
        row.need(f.size() == 2, "an unreadable stack byte ends the scan; the frames before it are kept: " + show(f));
    }
    {
        Mem m;
        m.call(0x8000, 0x9000, 0xFF00);
        m.call(0x7000, 0x8000, 0xFF10);
        m.fail = [](uint16_t a) { return a == 0x8000; };               // the first candidate's CALL byte
        const auto f = walk_stack(m.input(0xFF00));
        row.need(f.empty(), "an unreadable candidate byte ends the scan, nothing after it: " + show(f));
    }
    {
        Mem m;
        m.call(0x8000, 0x9000, 0xFF00);
        StackWalkInput in = m.input(0xFF00);
        in.read = nullptr;
        row.need(walk_stack(in).empty(), "no reader: no frames");
    }
    return row;
}

// ---- SWK-12 -----------------------------------------------------------------------------------
static Row swk_12() {
    Row row;
    Mem m;
    m.ram[0xFFFE] = 0xCD;                                              // CALL $9000 at $FFFE: bytes FFFE FFFF 0000
    m.ram[0xFFFF] = 0x00;
    m.ram[0x0000] = 0x90;
    m.word(0xFF00, 0x0001);                                            // its return address wrapped to $0001
    const auto f = walk_stack(m.input(0xFF00));
    row.need(f.size() == 1 && is(f[0], CallType::CALL, 0xFFFE, 0x9000, 0xFF00), "w-3 wraps like the core: " + show(f));
    return row;
}

// ---- SWK-13 / SWK-14 --------------------------------------------------------------------------
// max_frames = 1 is the full walk's newest frame, read lazily (Step Out on a slow link needs nothing else).
struct Case {
    const char* name;
    std::function<void(Mem&)> fill;
    uint16_t sp;
    uint16_t pc;
    std::function<void(StackWalkInput&)> tweak;
};
static Row swk_13() {
    Row row;
    auto rom = [](uint16_t a) { return a < 0x4000; };
    const std::vector<Case> cases = {
        {"two frames (SWK-01)", [](Mem& m) { m.call(0x8000, 0x9000, 0xFF00); m.call(0x7000, 0x8000, 0xFF02); }, 0xFF00, 0x8000, nullptr},
        {"odd SP (SWK-02)", [](Mem& m) { m.call(0x8000, 0x9000, 0xFF4D); m.call(0x7000, 0x8000, 0xFF56); }, 0xFF4D, 0x8000, nullptr},
        {"RST frame (SWK-04)", [](Mem& m) { m.ram[0x8000] = 0xD7; m.word(0xFF00, 0x8001); }, 0xFF00, 0x8000, nullptr},
        {"ROM caller rejected (SWK-05)", [](Mem& m) { m.call(0x1000, 0x9000, 0xFF00); }, 0xFF00, 0x8000, [rom](StackWalkInput& in) { in.in_rom = rom; }},
        {"C slots (SWK-06)", [](Mem& m) {
             m.call(0x8000, 0x9000, 0xFF10); m.call(0x7000, 0x8000, 0xFF20); m.call(0x4000, 0x5000, 0xFF30);
         }, 0xFF00, 0x8000, [](StackWalkInput& in) { in.c_slots = {0xFF10, 0xFF20}; }},
        {"stale rule (SWK-07)", [](Mem& m) { m.call(0x8100, 0x9000, 0xFF00); m.call(0x8200, 0x9100, 0xFF04); m.call(0xA100, 0x8000, 0xFF08); },
         0xFF00, 0x8000, [](StackWalkInput& in) { in.c_function_entry = fn_of; }},
        {"main entry (SWK-08)", [](Mem& m) { m.call(0x8100, 0x9000, 0xFF10); m.call(0x7000, 0x8000, 0xFF20); m.call(0x6000, 0x7000, 0xFF30); },
         0xFF10, 0x8000, [](StackWalkInput& in) { in.c_main_entry = 0x8000; }},
        {"SP at the end of memory (SWK-09)", [](Mem& m) { m.call(0x8000, 0x9000, 0xFFFC); }, 0xFFFC, 0x8000, nullptr},
        {"wrapped return (SWK-12)", [](Mem& m) { m.ram[0xFFFE] = 0xCD; m.ram[0xFFFF] = 0x00; m.ram[0x0000] = 0x90; m.word(0xFF00, 0x0001); }, 0xFF00, 0x8000, nullptr},
        {"an unreadable byte ends the scan (SWK-11)", [](Mem& m) { m.call(0x8000, 0x9000, 0xFF00); m.fail = [](uint16_t a) { return a == 0xFF04; }; }, 0xFF00, 0x8000, nullptr},
        {"no frame at all", [](Mem&) {}, 0xFF00, 0x8000, nullptr},
    };
    for (const Case& c : cases) {
        Mem a, b;
        c.fill(a);
        c.fill(b);
        long full_reads = 0, one_reads = 0;
        StackWalkInput fin = a.input(c.sp, c.pc);
        StackWalkInput oin = b.input(c.sp, c.pc);
        if (c.tweak) { c.tweak(fin); c.tweak(oin); }
        auto fr = fin.read;
        auto orr = oin.read;
        fin.read = [&](uint16_t x, uint8_t* v) { ++full_reads; return fr(x, v); };
        oin.read = [&](uint16_t x, uint8_t* v) { ++one_reads; return orr(x, v); };
        oin.max_frames = 1;
        const auto full = walk_stack(fin);
        const auto one  = walk_stack(oin);
        const std::string n = std::string(c.name) + ": ";
        if (full.empty()) row.need(one.empty(), n + "full is empty, max_frames=1 gave " + show(one));
        else row.need(one.size() == 1 && one[0].type == full.back().type && one[0].caller_pc == full.back().caller_pc &&
                          one[0].target_pc == full.back().target_pc && one[0].sp_at_call == full.back().sp_at_call,
                      n + "full " + show(full) + " one " + show(one));
        row.need(one_reads <= full_reads, n + "reads " + std::to_string(one_reads) + " > " + std::to_string(full_reads));
    }
    return row;
}

static Row swk_14() {
    Row row;
    Mem m;   // the probe's NEX in bank 2: 0x8000-0xBFFF hold nex_writer's counting pattern
    for (uint32_t a = 0x8000; a < 0xC000; ++a) m.ram[a] = nexw::bank_byte(2, a - 0x8000);
    m.ram[0x8005] = 0xCD; m.ram[0x8006] = 0x10; m.ram[0x8007] = 0x80;   // CALL 0x8010 (UM0080: CD = CALL nn)
    m.ram[0x9FFE] = 0x08; m.ram[0x9FFF] = 0x80;                           // its return address 0x8008
    StackWalkInput one = m.input(0x9FFE, 0x8011);
    one.max_frames = 1;
    const auto f = walk_stack(one);
    row.need(f.size() == 1 && is(f[0], CallType::CALL, 0x8005, 0x8010, 0x9FFE), "CALL 8005->8010 @9FFE: " + show(f));
    row.need(m.read_at == std::set<uint16_t>({0x9FFE, 0x9FFF, 0x8005, 0x8006, 0x8007}), "the reads are exactly the slot and the CALL (" + std::to_string(m.read_at.size()) + " addresses)");
    Mem full_m = m;
    full_m.read_at.clear();
    StackWalkInput full = full_m.input(0x9FFE, 0x8011);
    (void)walk_stack(full);
    row.need(full_m.read_at.size() > 200, "the full walk reads more than 200 distinct addresses (" + std::to_string(full_m.read_at.size()) + ")");
    return row;
}

int main() {
    check("SWK-01", "a CALL frame at SP and an older one: oldest first, reconstructed, caller_space from the callback", swk_01());
    check("SWK-02", "an odd SP: both returns found byte by byte; the word-aligned reconstruct() misses the even one", swk_02());
    check("SWK-03", "each of the nine CALL opcodes is a frame; JP and LD look-alikes are not", swk_03());
    check("SWK-04", "RST $00..$30 are frames; RST $38 (FF) never is, not in erased memory either", swk_04());
    check("SWK-05", "a CALL-shaped caller in ROM is rejected with the PC in RAM (its bytes unread) and accepted with the PC in ROM", swk_05());
    check("SWK-06", "C slots give exactly their frames; words planted below and between them are ignored; the scan resumes above", swk_06());
    check("SWK-07", "a return in the same C function as the newer frame's is stale; recursion keeps both", swk_07());
    check("SWK-08", "the frame entering main is the oldest; older CALL-shaped words are ignored", swk_08());
    check("SWK-09", "bounds: scan range, SP at $FFFE and $FFFF, MAX_DEPTH keeps the newest", swk_09());
    check("SWK-10", "after a frame at a the overlapping word a+1 is not a candidate", swk_10());
    check("SWK-11", "an unreadable byte ends the scan, the frames before it kept; no reader, no frames", swk_11());
    check("SWK-12", "a return address of $0001 with the CALL at $FFFE: the 16-bit wrap, no out-of-range read", swk_12());

    check("SWK-13", "max_frames = 1 returns exactly the full walk's newest frame (or nothing) and reads no more, over eleven layouts (ten of SWK-01..12 and an empty stack)", swk_13());
    check("SWK-14", "the probe's stack layout: max_frames = 1 reads only the slot at SP and the CALL's three bytes; the full walk reads over 200 addresses", swk_14());

    std::printf("\nstack_walk results\n==================\n");
    std::printf("Total: %4d  Passed: %4d  Failed: %4d  Skipped: %4d\n", g_total, g_pass, g_fail, 0);
    return g_fail == 0 ? 0 : 1;
}
