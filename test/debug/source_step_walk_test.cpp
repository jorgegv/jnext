// source_step_walk: the pure half of a remote source step. The static walk that finds where a statement
// can end, the fate of a call frame at a stop, and the boundary test the local and the remote step share.
//
// Oracles, none of them the code under test:
//   * the Z80 instruction encodings and condition codes (Zilog UM0080) for what each instruction can do;
//   * step_successors() (itself checked against Z80Cpu over every opcode, SSC-*) for SSW-10's sweep;
//   * the local Debugger::source_step() definitions of "reached" (debugger.h SourceStep: Into = the
//     position moved; Over = moved at no deeper a call; Out = a mapped position in a shallower call);
//   * the esxDOS calling convention (RST $08, DEFB function byte; execution resumes after the DEFB).
//
// Run: ./build/test/source_step_walk_test

#include "debug/source_step_walk.h"
#include "debug/stack_proof.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <functional>
#include <set>
#include <string>
#include <vector>
#include "../row_id.h"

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
static std::string list(const std::vector<uint16_t>& v) {
    std::string s = "{";
    for (size_t i = 0; i < v.size(); ++i) s += (i ? "," : "") + hx(v[i]);
    return s + "}";
}

// ---- the machine ---------------------------------------------------------------------------
struct Mem {
    uint8_t ram[65536];
    std::set<uint16_t> read_at;
    Mem() { std::memset(ram, 0, sizeof ram); }
    void put(uint16_t a, std::initializer_list<uint8_t> b) { for (uint8_t v : b) ram[a++] = v; }
    DisasmReadFn code() { return [this](uint16_t a) -> uint8_t { read_at.insert(a); return ram[a]; }; }
    DisasmReadFn data() { return [this](uint16_t a) -> uint8_t { return ram[a]; }; }
};

// JR / DJNZ displacement for an instruction at `from` (2 bytes) reaching `to`.
static uint8_t rel(uint16_t from, uint16_t to) { return static_cast<uint8_t>(to - (from + 2)); }

static Z80Registers regs_at(uint16_t pc) {
    Z80Registers r{};
    r.PC = pc;
    r.SP = 0x9000;
    return r;
}

struct Case {
    Mem mem;
    std::set<uint16_t> boundary;
    Z80Registers live = regs_at(0x8000);
    WalkLimits limits;
    StepWalk run(WalkObserve mode) {
        auto site = [this](uint16_t a) { return boundary.count(a) ? WalkSite::Boundary : WalkSite::Explore; };
        return walk_statement(live, mem.code(), mem.data(), {}, site, mode, limits);
    }
};

static bool eq(const std::vector<uint16_t>& a, std::initializer_list<uint16_t> b) {
    return a == std::vector<uint16_t>(b);
}

// ---- SSW-01: straight line -----------------------------------------------------------------
static Row ssw_01() {
    Row row;
    Case c;
    c.boundary = {0x8004};
    const StepWalk w = c.run(WalkObserve::Indirect);   // four NOPs, the next statement at $8004
    row.need(w.status == StepWalk::Status::Ok, "status Ok");
    row.need(eq(w.stops, {0x8004}), "stops " + list(w.stops));
    return row;
}

// ---- SSW-02: four exits --------------------------------------------------------------------
static Row ssw_02() {
    Row row;
    Case c;
    c.mem.put(0x8000, {0xFE, 0x01});                                   // CP 1
    c.mem.put(0x8002, {0x28, rel(0x8002, 0x8020)});                    // JR Z,a
    c.mem.put(0x8004, {0xFE, 0x02});                                   // CP 2
    c.mem.put(0x8006, {0x28, rel(0x8006, 0x8022)});                    // JR Z,b
    c.mem.put(0x8008, {0xFE, 0x03});                                   // CP 3
    c.mem.put(0x800A, {0xCA, 0x24, 0x80});                             // JP Z,c
    c.boundary = {0x8020, 0x8022, 0x8024, 0x800D};                     // a, b, c, and the fall-through
    const StepWalk w = c.run(WalkObserve::Indirect);
    row.need(w.status == StepWalk::Status::Ok, "status Ok");
    row.need(eq(w.stops, {0x800D, 0x8020, 0x8022, 0x8024}), "stops " + list(w.stops));
    return row;
}

// ---- SSW-03: loops -------------------------------------------------------------------------
static Row ssw_03() {
    Row row;
    Case c;
    c.mem.put(0x8000, {0x06, 0x03});                                   // LD B,3
    c.mem.put(0x8002, {0x00});                                         // L: NOP
    c.mem.put(0x8003, {0x10, rel(0x8003, 0x8002)});                    // DJNZ L
    c.mem.put(0x8005, {0x28, rel(0x8005, 0x8010)});                    // JR Z,exit
    c.mem.put(0x8007, {0x18, rel(0x8007, 0x8002)});                    // JR L
    c.boundary = {0x8010};
    const StepWalk w = c.run(WalkObserve::Indirect);
    row.need(w.status == StepWalk::Status::Ok, "status Ok");
    row.need(eq(w.stops, {0x8010}), "stops are only the exit: " + list(w.stops));
    // A block repeat is {next, itself}.
    Case d;
    d.mem.put(0x8000, {0xED, 0xB0});                                   // LDIR
    d.boundary = {0x8002};
    const StepWalk v = d.run(WalkObserve::Indirect);
    row.need(eq(v.stops, {0x8002}), "LDIR: " + list(v.stops));
    return row;
}

// ---- SSW-04: indirect instructions ---------------------------------------------------------
static Row ssw_04() {
    Row row;
    struct K { const char* name; std::vector<uint8_t> bytes; };
    const K kinds[] = {
        {"RET", {0xC9}}, {"RET Z", {0xC8}}, {"RETI", {0xED, 0x4D}}, {"RETN", {0xED, 0x45}},
        {"JP (HL)", {0xE9}}, {"JP (IX)", {0xDD, 0xE9}}, {"JP (IY)", {0xFD, 0xE9}}, {"JP (C)", {0xED, 0x98}},
    };
    for (const K& k : kinds) {
        Case c;
        c.mem.put(0x8000, {0x00});                                     // PC on a NOP, the class past it
        for (size_t i = 0; i < k.bytes.size(); ++i) c.mem.ram[0x8001 + i] = k.bytes[i];
        const StepWalk w = c.run(WalkObserve::Indirect);
        row.need(w.status == StepWalk::Status::Ok && eq(w.stops, {0x8001}),
                 std::string(k.name) + " past PC is a stop: " + list(w.stops));
    }
    // At PC they are resolved from the live registers.
    {
        Case c;                                                        // RET: the stack word
        c.mem.put(0x8000, {0xC9});
        c.mem.put(0x9000, {0x34, 0x12});
        c.boundary = {0x1234};
        const StepWalk w = c.run(WalkObserve::Indirect);
        row.need(eq(w.stops, {0x1234}), "RET at PC to the stack word: " + list(w.stops));
    }
    {
        Case c;                                                        // RET Z: the stack word and the next
        c.mem.put(0x8000, {0xC8});
        c.mem.put(0x9000, {0x34, 0x12});
        c.boundary = {0x1234, 0x8001};
        const StepWalk w = c.run(WalkObserve::Indirect);
        row.need(eq(w.stops, {0x1234, 0x8001}), "RET Z at PC, both: " + list(w.stops));
    }
    {
        Case c;                                                        // JP (IX)
        c.mem.put(0x8000, {0xDD, 0xE9});
        c.live.IX = 0x4567;
        c.boundary = {0x4567};
        const StepWalk w = c.run(WalkObserve::Indirect);
        row.need(eq(w.stops, {0x4567}), "JP (IX) at PC to IX: " + list(w.stops));
    }
    {
        Case c;                                                        // JP (C)
        c.mem.put(0x8000, {0xED, 0x98});
        const StepWalk w = c.run(WalkObserve::Indirect);
        row.need(w.status == StepWalk::Status::Unknowable && w.why && *w.why, "JP (C) at PC is Unknowable with a reason");
    }
    {
        Case c;                                                        // JP (HL) at PC, the statement loops back to it
        c.mem.put(0x8000, {0xE9});
        c.mem.put(0x8010, {0x21, 0x00, 0x70});                         // LD HL,$7000
        c.mem.put(0x8013, {0xC3, 0x00, 0x80});                         // JP $8000
        c.live.HL = 0x8010;
        c.boundary = {0x7000};
        const StepWalk w = c.run(WalkObserve::Indirect);
        row.need(w.status == StepWalk::Status::Ok && eq(w.stops, {0x8000}),
                 "PC re-entered with other registers: the JP (HL) is a stop: " + list(w.stops));
    }
    {
        Case c;                                                        // RET Z at PC, a path back to it
        c.mem.put(0x8000, {0xC8});
        c.mem.put(0x9000, {0x10, 0x80});                               // the stack word: $8010
        c.mem.put(0x8010, {0xC3, 0x00, 0x80});                         // JP $8000
        c.boundary = {0x8001};
        const StepWalk w = c.run(WalkObserve::Indirect);
        row.need(w.status == StepWalk::Status::Ok && eq(w.stops, {0x8000, 0x8001}),
                 "PC re-entered, RET Z: the RET Z is a stop beside the next: " + list(w.stops));
    }
    return row;
}

// ---- SSW-05: frame instructions ------------------------------------------------------------
static Row ssw_05() {
    Row row;
    struct K { const char* name; std::vector<uint8_t> bytes; };
    const K calls[] = {
        {"CALL nn", {0xCD, 0x00, 0x90}}, {"CALL Z,nn", {0xCC, 0x00, 0x90}}, {"RST $10", {0xD7}}, {"RST $08", {0xCF, 0x85}},
    };
    for (const K& k : calls) {
        for (WalkObserve m : {WalkObserve::Frames, WalkObserve::FramesAndStores}) {
            Case c;
            c.mem.put(0x8000, {0x00});
            for (size_t i = 0; i < k.bytes.size(); ++i) c.mem.ram[0x8001 + i] = k.bytes[i];
            const StepWalk w = c.run(m);
            row.need(w.status == StepWalk::Status::Ok && eq(w.stops, {0x8001}), std::string(k.name) + " past PC is a stop: " + list(w.stops));
            Case p;                                                    // at PC: nothing else is said
            for (size_t i = 0; i < k.bytes.size(); ++i) p.mem.ram[0x8000 + i] = k.bytes[i];
            const StepWalk v = p.run(m);
            row.need(v.status == StepWalk::Status::ObserveAtPc && v.stops.empty(), std::string(k.name) + " at PC is ObserveAtPc");
        }
    }
    const K stores[] = {
        {"PUSH BC", {0xC5}}, {"PUSH AF", {0xF5}}, {"PUSH IX", {0xDD, 0xE5}}, {"PUSH IY", {0xFD, 0xE5}},
        {"PUSH nn", {0xED, 0x8A, 0x12, 0x34}}, {"EX (SP),HL", {0xE3}}, {"EX (SP),IX", {0xDD, 0xE3}}, {"EX (SP),IY", {0xFD, 0xE3}},
    };
    for (const K& k : stores) {
        const uint16_t after = static_cast<uint16_t>(0x8001 + k.bytes.size());
        Case c;
        c.mem.put(0x8000, {0x00});
        for (size_t i = 0; i < k.bytes.size(); ++i) c.mem.ram[0x8001 + i] = k.bytes[i];
        c.boundary = {after};
        const StepWalk f = c.run(WalkObserve::Frames);
        row.need(f.status == StepWalk::Status::Ok && eq(f.stops, {after}), std::string(k.name) + " is walked through in Frames: " + list(f.stops));
        const StepWalk s = c.run(WalkObserve::FramesAndStores);
        row.need(s.status == StepWalk::Status::Ok && eq(s.stops, {0x8001}), std::string(k.name) + " is a stop in FramesAndStores: " + list(s.stops));
        Case p;
        for (size_t i = 0; i < k.bytes.size(); ++i) p.mem.ram[0x8000 + i] = k.bytes[i];
        row.need(p.run(WalkObserve::FramesAndStores).status == StepWalk::Status::ObserveAtPc, std::string(k.name) + " at PC is ObserveAtPc in FramesAndStores");
    }
    return row;
}

// ---- SSW-06: Into follows a call --------------------------------------------------------------
static Row ssw_06() {
    Row row;
    {
        Case c;
        c.mem.put(0x8000, {0xCD, 0x00, 0x90});                         // CALL $9000
        c.mem.put(0x9000, {0x00, 0xC9});                               // callee: NOP; RET
        c.boundary = {0x8003};
        const StepWalk w = c.run(WalkObserve::Indirect);
        row.need(w.status == StepWalk::Status::Ok && eq(w.stops, {0x9001}), "the callee's RET is the stop: " + list(w.stops));
        row.need(!c.mem.read_at.count(0x8003), "the CALL's fall-through is never decoded");
    }
    {
        Case c;
        c.mem.put(0x8000, {0xCD, 0x00, 0x90});
        c.boundary = {0x9000};                                         // a mapped callee
        const StepWalk w = c.run(WalkObserve::Indirect);
        row.need(eq(w.stops, {0x9000}), "a Boundary callee is a stop at its entry: " + list(w.stops));
    }
    {
        Case c;                                                        // past PC, followed too
        c.mem.put(0x8000, {0x00});
        c.mem.put(0x8001, {0xCD, 0x00, 0x90});
        c.mem.put(0x9000, {0xC9});
        const StepWalk w = c.run(WalkObserve::Indirect);
        row.need(eq(w.stops, {0x9000}), "a CALL past PC is followed: " + list(w.stops));
    }
    {
        Case c;                                                        // CALL Z: not taken falls through
        c.mem.put(0x8000, {0xCC, 0x00, 0x90});
        c.mem.put(0x9000, {0xC9});
        c.boundary = {0x8003};
        const StepWalk w = c.run(WalkObserve::Indirect);
        row.need(eq(w.stops, {0x8003, 0x9000}), "CALL cc gives the callee's RET and the fall-through: " + list(w.stops));
    }
    return row;
}

// ---- SSW-07: RST $08 --------------------------------------------------------------------------
static Row ssw_07() {
    Row row;
    Case c;
    c.mem.put(0x8000, {0xCF, 0xC3, 0x00, 0x70});                       // RST $08; DEFB $C3 (looks like JP nn)
    c.mem.put(0x0008, {0xC9});                                         // the esxDOS entry: RET
    c.boundary = {0x8002, 0x7000};
    const StepWalk w = c.run(WalkObserve::Indirect);
    row.need(w.status == StepWalk::Status::Ok, "status Ok");
    row.need(eq(w.stops, {0x0008, 0x8002}), "stops are $0008 (the callee's RET) and pc+2: " + list(w.stops));
    row.need(std::find(w.stops.begin(), w.stops.end(), 0x7000) == w.stops.end(), "the DEFB byte is never decoded as JP nn");
    return row;
}

// ---- SSW-08: bounds ---------------------------------------------------------------------------
static Row ssw_08() {
    Row row;
    {
        Case c;
        c.limits.max_instructions = 50;                                // 100 NOPs
        c.boundary = {0x8064};
        const StepWalk w = c.run(WalkObserve::Indirect);
        row.need(w.status == StepWalk::Status::Overflow && w.stops.empty(), "max_instructions: Overflow");
        c.limits.max_instructions = 2048;
        const StepWalk ok = c.run(WalkObserve::Indirect);
        row.need(ok.status == StepWalk::Status::Ok && eq(ok.stops, {0x8064}), "the same walk within the bound is Ok");
    }
    {
        Case c;
        for (uint16_t i = 0; i < 20; ++i) {                            // 20 JR Z to 20 boundaries
            const uint16_t at = static_cast<uint16_t>(0x8000 + 2 * i);
            c.mem.put(at, {0x28, rel(at, static_cast<uint16_t>(0x8040 + i))});
            c.boundary.insert(static_cast<uint16_t>(0x8040 + i));
        }
        c.mem.put(0x8028, {0x00});
        c.boundary.insert(0x8029);
        const StepWalk w = c.run(WalkObserve::Indirect);
        row.need(w.status == StepWalk::Status::Overflow && w.stops.empty(), "max_stops (16): Overflow");
        c.limits.max_stops = 32;
        row.need(c.run(WalkObserve::Indirect).status == StepWalk::Status::Ok, "max_stops 32: Ok");
    }
    {
        Case c;                                                        // a callee of 600 instructions
        c.mem.put(0x8000, {0x00});
        c.mem.put(0x8001, {0xCD, 0x00, 0x90});
        c.mem.put(0x9000 + 600, {0xC9});
        const StepWalk w = c.run(WalkObserve::Indirect);
        row.need(w.status == StepWalk::Status::Ok && eq(w.stops, {0x8001}) && eq(w.opaque_calls, {0x8001}),
                 "a callee past callee_budget: the CALL is the stop and the opaque call: " + list(w.stops));
        c.limits.callee_budget = 700;
        const StepWalk big = c.run(WalkObserve::Indirect);
        row.need(eq(big.stops, {0x9000 + 600}) && big.opaque_calls.empty(), "a larger budget walks it: " + list(big.stops));
    }
    {
        Case c;                                                        // the CALL at PC itself
        c.mem.put(0x8000, {0xCD, 0x00, 0x90});
        c.mem.put(0x9000 + 600, {0xC9});
        const StepWalk w = c.run(WalkObserve::Indirect);
        row.need(w.status == StepWalk::Status::ObserveAtPc && eq(w.opaque_calls, {0x8000}) && w.stops.empty(),
                 "an opaque CALL at PC is ObserveAtPc and the opaque call");
    }
    {
        Case c;                                                        // stops found before an over-budget CALL survive
        c.mem.put(0x8000, {0x28, rel(0x8000, 0x8010)});                // JR Z,boundary
        c.mem.put(0x8002, {0xCD, 0x00, 0x90});                         // CALL big
        c.mem.put(0x9000 + 600, {0xC9});
        c.boundary = {0x8010};
        const StepWalk w = c.run(WalkObserve::Indirect);
        row.need(w.status == StepWalk::Status::Ok && eq(w.stops, {0x8002, 0x8010}) && eq(w.opaque_calls, {0x8002}),
                 "the boundary stop found before the over-budget CALL is kept: " + list(w.stops));
    }
    {
        Case c;                                                        // a second CALL to the same over-budget callee
        c.mem.put(0x8000, {0x28, rel(0x8000, 0x8005)});                // JR Z,l2
        c.mem.put(0x8002, {0xCD, 0x00, 0x90});                         // CALL big
        c.mem.put(0x8005, {0xCD, 0x00, 0x90});                         // l2: CALL big
        c.mem.put(0x9000 + 600, {0xC9});
        const StepWalk w = c.run(WalkObserve::Indirect);
        row.need(w.status == StepWalk::Status::Ok && eq(w.stops, {0x8002, 0x8005}) && eq(w.opaque_calls, {0x8002, 0x8005}),
                 "both CALLs to the over-budget callee are stops and opaque: " + list(w.stops) + " " + list(w.opaque_calls));
    }
    return row;
}

// ---- SSW-09: wrap, prefix chains --------------------------------------------------------------
static Row ssw_09() {
    Row row;
    {
        Case c;
        c.live = regs_at(0xFFFE);
        c.boundary = {0x0000};                                         // NOP at $FFFE, NOP at $FFFF, then $0000
        const StepWalk w = c.run(WalkObserve::Indirect);
        row.need(w.status == StepWalk::Status::Ok && eq(w.stops, {0x0000}), "wraps into $0000: " + list(w.stops));
    }
    {
        Case c;
        for (uint16_t i = 0; i < 200; ++i) c.mem.ram[0x8000 + i] = 0xDD;   // 200 prefixes, then NOP
        c.boundary = {0x8000 + 201};
        const StepWalk w = c.run(WalkObserve::Indirect);
        row.need(w.status == StepWalk::Status::Ok && eq(w.stops, {0x8000 + 201}), "a 200-byte DD run is one instruction: " + list(w.stops));
    }
    {
        Case c;
        std::memset(c.mem.ram, 0xDD, sizeof c.mem.ram);                // an endless chain
        const StepWalk w = c.run(WalkObserve::Indirect);
        row.need(w.status == StepWalk::Status::Unknowable, "an endless chain at PC is Unknowable");
        row.need(c.run(WalkObserve::Frames).status == StepWalk::Status::ObserveAtPc, "and ObserveAtPc where frames are observed");
    }
    return row;
}

// ---- SSW-10: the sweep ------------------------------------------------------------------------
// successors_need_registers() must be true EXACTLY where the successors of an instruction are not the
// same for every register file (or are Unknowable): the RET family, JP (HL)/(IX)/(IY), JP (C).
static Row ssw_10() {
    Row row;
    int swept = 0, needing = 0;
    auto sweep = [&](const std::vector<uint8_t>& prefix, const char* group) {
        for (unsigned op = 0; op < 256; ++op) {
            std::vector<uint8_t> bytes = prefix;
            if (prefix.size() == 2 && prefix[1] == 0xCB) bytes.push_back(0x05);   // DD CB d op
            bytes.push_back(static_cast<uint8_t>(op));
            while (bytes.size() < 6) bytes.push_back(static_cast<uint8_t>(0x20 + bytes.size()));
            Mem m;
            for (size_t i = 0; i < bytes.size(); ++i) m.ram[0x8000 + i] = bytes[i];
            Z80Registers a = regs_at(0x8000), b = regs_at(0x8000);
            a.AF = a.BC = a.DE = a.HL = a.IX = a.IY = 0;
            b.AF = b.BC = b.DE = b.HL = b.IX = b.IY = 0xFFFF;
            a.SP = 0x9000; b.SP = 0xA000;
            const DisasmReadFn code = [&m](uint16_t x) -> uint8_t { return m.ram[x]; };
            const DisasmReadFn da = [](uint16_t) -> uint8_t { return 0x00; };
            const DisasmReadFn db = [](uint16_t) -> uint8_t { return 0xFF; };
            const StepSuccessors sa = step_successors(a, code, da, StepKind::Into);
            const StepSuccessors sb = step_successors(b, code, db, StepKind::Into);
            bool differ = sa.status != sb.status || sa.count != sb.count;
            for (uint8_t i = 0; !differ && i < sa.count; ++i) differ = sa.addr[i] != sb.addr[i];
            const bool want = differ || sa.status == StepSuccessors::Status::Unknowable;
            const bool got = successors_need_registers(0x8000, code);
            ++swept;
            needing += got;
            // walk_observes(Indirect) is the same class.
            row.need(got == want, std::string(group) + " " + hx(op) + ": need_registers " + (got ? "true" : "false") + ", the successors " + (want ? "differ" : "do not"));
            row.need(walk_observes(0x8000, code, WalkObserve::Indirect) == got, std::string(group) + " " + hx(op) + ": Indirect observes the same class");
        }
    };
    sweep({}, "plain");
    sweep({0xCB}, "CB");
    sweep({0xED}, "ED");
    sweep({0xDD}, "DD");
    sweep({0xFD}, "FD");
    sweep({0xDD, 0xCB}, "DDCB");
    sweep({0xFD, 0xCB}, "FDCB");
    row.need(swept == 7 * 256, "swept " + std::to_string(swept));
    row.need(needing > 20, "the class is not empty: " + std::to_string(needing));
    return row;
}

// ---- SSW-11: frame fate -----------------------------------------------------------------------
static Row ssw_11() {
    Row row;
    struct T { uint16_t pc, sp; FrameFate want; const char* what; };
    const uint16_t slot = 0x9000, w0 = 0x8123, word = 0x8456;
    const T table[] = {
        {0x7000,  0x8FFE, FrameFate::Open,     "sp < slot: a deeper level"},
        {w0,      0x8FFE, FrameFate::Open,     "sp < slot, pc == w0: a recursion's own return point"},
        {w0,      slot,   FrameFate::Ended,    "sp == slot, pc == w0: a jump back to the return point"},
        {w0,      0x9002, FrameFate::Ended,    "sp > slot, pc == w0: a RET"},
        {word,    0x9002, FrameFate::Ended,    "sp > slot, pc == the word at the slot: a RET read it"},
        {0x7000,  0x9002, FrameFate::Consumed, "sp > slot, pc neither: a POP took the slot"},
        {0x7000,  0x9004, FrameFate::Consumed, "sp well above the slot, pc neither"},
        {0x7000,  slot,   FrameFate::Open,     "sp == slot, pc != w0: an in-place read or swap"},
        {word,    slot,   FrameFate::Open,     "sp == slot, pc == the word but nothing popped"},
    };
    for (const T& t : table)
        row.need(frame_fate(t.pc, t.sp, slot, w0, word) == t.want, t.what);
    // The stack's order wraps: a CALL at SP = 0 stores its return at $FFFE and the RET leaves SP = $0000.
    const T wrap[] = {
        {w0,      0x0000, FrameFate::Ended,    "slot FFFE, SP wrapped to 0000, pc == w0: a RET"},
        {word,    0x0000, FrameFate::Ended,    "slot FFFE, SP wrapped to 0000, pc == the word: a RET read it"},
        {0x7000,  0x0000, FrameFate::Consumed, "slot FFFE, SP wrapped to 0000, pc neither: a POP"},
        {0x7000,  0xFFFC, FrameFate::Open,     "slot FFFE, SP FFFC: a deeper level"},
        {w0,      0xFFFC, FrameFate::Open,     "slot FFFE, SP FFFC, pc == w0: a recursion's own return point"},
        {0x7000,  0xFFFE, FrameFate::Open,     "slot FFFE, SP == slot: still open"},
        {w0,      0x0002, FrameFate::Open,     "slot FFFE, SP 0002: not a stack position above the slot (no stack straddles the top)"},
    };
    for (const T& t : wrap)
        row.need(frame_fate(t.pc, t.sp, 0xFFFE, w0, word) == t.want, t.what);
    // A far stack switch keeps the plain unsigned order, in both directions.
    row.need(frame_fate(0x7000, 0x6000, 0xFEFE, w0, word) == FrameFate::Open, "main stack slot FEFE, SP on a stack at 6000: Open, not Consumed");
    row.need(frame_fate(w0, 0x6000, 0xFEFE, w0, word) == FrameFate::Open, "the same with pc == w0: Open");
    row.need(frame_fate(0x7000, 0xFF00, 0x5FFE, w0, word) == FrameFate::Consumed, "a slot on the low stack, SP back on the main stack: Consumed");
    return row;
}

// ---- SSW-12: reached --------------------------------------------------------------------------
static Row ssw_12() {
    Row row;
    SourceLocation start{"a.c", 10, 0}, same{"a.c", 10, 0}, other{"a.c", 11, 0};
    const SourceLocation* nows[] = {nullptr, &same, &other};
    const char* nname[] = {"no position", "same position", "other position"};
    const size_t start_depth = 3;
    const size_t depths[] = {2, 3, 4};
    for (int n = 0; n < 3; ++n) {
        for (size_t d : depths) {
            const bool moved = n == 2;
            const bool into_want = moved;
            const bool over_want = moved && d <= start_depth;
            const bool out_want = n != 0 && d < start_depth;
            const std::string where = std::string(nname[n]) + ", depth " + std::to_string(d);
            row.need(source_step_reached(Debugger::SourceStep::Into, start, nows[n], d, start_depth) == into_want, "Into, " + where);
            row.need(source_step_reached(Debugger::SourceStep::Over, start, nows[n], d, start_depth) == over_want, "Over, " + where);
            row.need(source_step_reached(Debugger::SourceStep::Out, start, nows[n], d, start_depth) == out_want, "Out, " + where);
            row.need(!source_step_reached(Debugger::SourceStep::Back, start, nows[n], d, start_depth), "Back is never a forward boundary, " + where);
            row.need(!source_step_reached(Debugger::SourceStep::ReverseContinue, start, nows[n], d, start_depth), "ReverseContinue neither, " + where);
        }
    }
    // A column is a position (the same_position() rule the local step uses).
    SourceLocation col{"a.c", 10, 7};
    row.need(source_step_reached(Debugger::SourceStep::Into, start, &col, 3, 3) ==
             !SourceMap::same_position(start, col), "Into follows same_position() on a column change");
    return row;
}


// ---- SSW-13..21: the walk with a StackModel (GH #591): a target with no watchpoints --------------------------------------
//
// ORACLE. The Z80 stack semantics: a PUSH writes below SP, so while SP is at or below the frame's slot it cannot touch the slot; a POP or
// EX (SP) at the slot does; a callee that stack_proof.h proves returns to the fall-through with the SP change the proof gives.
struct Model {
    Case&       c;
    StackModel  m;
    bool        ask_proofs = true;
    explicit Model(Case& cs, uint16_t slot = 0x9004, bool into = false) : c(cs) {
        m.sp = cs.live.SP;
        m.have_slot = true;
        m.slot = slot;
        m.callee_ends = into;
        m.proved = [this](uint16_t call_pc, ProvedCall& out) {
            if (!ask_proofs) return false;
            const CallProof p = prove_call(call_pc, c.mem.data());
            if (!p.proved) return false;
            out.call_pc = call_pc;
            out.fall_through = p.fall_through;
            out.sp_delta = p.sp_delta;
            out.closure = p.closure;
            return true;
        };
    }
    StepWalk run(WalkObserve mode = WalkObserve::FramesAndStores) {
        auto site = [this](uint16_t a) { return c.boundary.count(a) ? WalkSite::Boundary : WalkSite::Explore; };
        return walk_statement(c.live, c.mem.code(), c.mem.data(), {}, site, mode, c.limits, &m);
    }
};

static Row ssw_13() {
    Row row;
    Case c;
    c.mem.put(0x8000, {0xE5, 0xD5, 0x00});   // PUSH HL; PUSH DE; NOP
    c.boundary = {0x8003};
    Model md(c);
    const StepWalk w = md.run();
    row.need(w.status == StepWalk::Status::Ok && eq(w.stops, {0x8003}), "with the model the PUSHes are walked: " + list(w.stops));
    const StepWalk base = c.run(WalkObserve::FramesAndStores);
    row.need(base.status == StepWalk::Status::ObserveAtPc, "without the model the PUSH at PC is observed");
    return row;
}

static Row ssw_14() {
    Row row;
    Case c;
    c.mem.put(0x8000, {0xE1, 0xE5, 0x00});   // POP HL; PUSH HL; NOP: the POP consumes the slot, the PUSH after it is observed
    c.boundary = {0x8003};
    Model md(c, 0x9000);
    const StepWalk w = md.run();
    row.need(w.status == StepWalk::Status::Ok && eq(w.stops, {0x8001}), "the PUSH after a POP of the slot is a stop: " + list(w.stops));
    return row;
}

static Row ssw_15() {
    Row row;
    Case c;
    c.mem.put(0x8000, {0x00, 0xE3, 0x00});   // NOP; EX (SP),HL; NOP
    c.boundary = {0x8003};
    Model md(c);
    const StepWalk w = md.run();
    row.need(w.status == StepWalk::Status::Ok && eq(w.stops, {0x8001}), "EX (SP),HL is a stop even with the model: " + list(w.stops));
    return row;
}

static Row ssw_16() {
    Row row;
    Case c;
    c.mem.put(0x8000, {0x00, 0xE5, 0x00});   // NOP; PUSH HL; NOP with SP above the slot: a stack operation above the slot
    c.boundary = {0x8003};
    Model md(c, 0x8FFE);
    const StepWalk w = md.run();
    row.need(w.status == StepWalk::Status::Ok && eq(w.stops, {0x8001}), "a PUSH with SP above the slot is a stop: " + list(w.stops));
    return row;
}

static Row ssw_17() {
    Row row;
    Case c;
    c.mem.put(0x8000, {0xCD, 0x00, 0x91, 0x00});   // CALL 9100; NOP
    c.mem.put(0x9100, {0xC9});                     // RET
    c.boundary = {0x8004};
    Model md(c);
    const StepWalk w = md.run();
    row.need(w.status == StepWalk::Status::Ok && eq(w.stops, {0x8004}), "a proved CALL is a plain instruction: " + list(w.stops));
    row.need(w.proved_calls.size() == 1 && w.proved_calls[0].fall_through == 0x8003 && w.proved_calls[0].sp_delta == 0, "its proof is reported");
    // a callee with a stack delta: the PUSH after it is judged at the new offset
    Case d;
    d.mem.put(0x8000, {0xCD, 0x00, 0x91, 0xE5, 0x00});   // CALL l_gintspsp; PUSH HL; NOP
    d.mem.put(0x9100, {0xE3, 0xE9});                     // EX (SP),HL; JP (HL): delta -2
    d.boundary = {0x8005};
    Model md2(d);
    const StepWalk w2 = md2.run();
    row.need(w2.status == StepWalk::Status::Ok && eq(w2.stops, {0x8005}) && w2.proved_calls.size() == 1 && w2.proved_calls[0].sp_delta == -2,
             "a callee with delta -2: the PUSH after it is walked: " + list(w2.stops));
    return row;
}

static Row ssw_18() {
    Row row;
    Case c;
    c.mem.put(0x8000, {0xCD, 0x00, 0x91, 0x00, 0xC9});   // CALL 9100; NOP; RET (the RET at 8004 is the boundary)
    c.mem.put(0x9100, {0xCD, 0x04, 0x80, 0xC9});         // CALL 8004; RET: the callee reaches the leg's own stop
    c.boundary = {0x8004};
    Model md(c);
    const StepWalk w = md.run();
    row.need(w.status == StepWalk::Status::ObserveAtPc, "a callee whose closure meets a stop is not run through: the CALL is observed");
    return row;
}

static Row ssw_19() {
    Row row;
    Case c;
    c.mem.put(0x8000, {0xCD, 0x00, 0x91, 0x00});
    c.mem.put(0x9100, {0x00, 0xC9});
    c.boundary = {0x8004, 0x9100};   // the callee's first line is mapped elsewhere
    Model over(c, 0x9004, false);
    const StepWalk w_over = over.run();
    row.need(w_over.status == StepWalk::Status::Ok && w_over.proved_calls.size() == 1, "Over runs through a callee that has mapped lines");
    Model into(c, 0x9004, true);
    const StepWalk w_into = into.run();
    row.need(w_into.status == StepWalk::Status::ObserveAtPc, "Into does not: the step stops in the callee");
    return row;
}

static Row ssw_20() {
    Row row;
    Case c;
    c.mem.put(0x8000, {0x28, 0x01, 0xE5, 0x00});   // JR Z,+1; PUSH HL; NOP: the NOP at 8003 is reached at two SP offsets
    c.boundary = {0x8004};
    Model md(c);
    const StepWalk w = md.run();
    const StepWalk base = c.run(WalkObserve::FramesAndStores);
    row.need(w.status == base.status && w.stops == base.stops, "paths at different SP offsets: the exact walk's answer " + list(w.stops) + " vs " + list(base.stops));
    return row;
}

static Row ssw_21() {
    Row row;
    Case c;
    c.live.SP = 0x0000;   // the empty stack at the end of memory
    c.mem.put(0x8000, {0x00, 0xE5, 0x00});
    c.boundary = {0x8003};
    Model md(c, 0xFFFE);
    const StepWalk w = md.run();
    row.need(w.status == StepWalk::Status::Ok && eq(w.stops, {0x8001}), "SP = 0 is above a slot at $FFFE: the PUSH is a stop: " + list(w.stops));
    return row;
}

static Row ssw_22() {
    Row row;
    Case c;
    c.mem.put(0x8000, {0xD3, 0xFE, 0xCD, 0x00, 0x91, 0x00});   // OUT ($FE),A; CALL 9100; NOP: the OUT may page the callee's bank
    c.mem.put(0x9100, {0xC9});
    c.boundary = {0x8005};
    Model md(c);
    const StepWalk w = md.run();
    row.need(w.status == StepWalk::Status::Ok && eq(w.stops, {0x8002}) && w.proved_calls.empty(), "a statement that can page does not run a proved call: " + list(w.stops));
    Case d;
    d.mem.put(0x8000, {0x00, 0x00, 0xCD, 0x00, 0x91, 0x00});   // the same without the OUT
    d.mem.put(0x9100, {0xC9});
    d.boundary = {0x8005};
    Model md2(d);
    const StepWalk w2 = md2.run();
    row.need(w2.status == StepWalk::Status::Ok && eq(w2.stops, {0x8005}) && w2.proved_calls.size() == 1, "without it the call is run through");
    return row;
}

int main() {
    check("SSW-01", "a straight-line statement: the only stop is the next statement", ssw_01());
    check("SSW-02", "a statement with four exits: all four, ascending", ssw_02());
    check("SSW-03", "loops inside the statement terminate; the stops are only the exits", ssw_03());
    check("SSW-04", "RET family, JP (HL)/(IX)/(IY) and JP (C) past PC are stops; at PC they are resolved from the live registers", ssw_04());
    check("SSW-05", "Frames mode: CALL, CALL cc, RST are stops (ObserveAtPc at PC); PUSH and EX (SP) only with FramesAndStores", ssw_05());
    check("SSW-06", "Indirect mode follows a CALL into its callee (its RET is the stop, the fall-through never decoded); a Boundary callee is a stop", ssw_06());
    check("SSW-07", "RST $08 DEFB: the successors are $0008 and pc+2; the DEFB byte is never decoded", ssw_07());
    check("SSW-08", "Overflow past max_instructions and max_stops; a callee past callee_budget makes its CALL an opaque stop", ssw_08());
    check("SSW-09", "an address wrap, a 200-byte DD run is one instruction, an endless DD chain at PC is Unknowable", ssw_09());
    check("SSW-10", "sweep of 7 prefix groups x 256 opcodes: successors_need_registers() == the successors differ between two register files", ssw_10());
    check("SSW-11", "frame_fate() truth table: Open, Ended, Consumed", ssw_11());
    check("SSW-12", "source_step_reached() truth table against the local definitions of Into, Over, Out", ssw_12());
    check("SSW-13", "StackModel: PUSHes below the frame's slot are walked, not stops (the exact walk stops at the first)", ssw_13());
    check("SSW-14", "StackModel: a POP of the slot, then a PUSH: the PUSH is a stop (SP is above the slot)", ssw_14());
    check("SSW-15", "StackModel: EX (SP),HL is always a stop", ssw_15());
    check("SSW-16", "StackModel: a stack operation with SP above the slot is a stop", ssw_16());
    check("SSW-17", "StackModel: a proved CALL is a plain instruction; its SP delta moves the offset the next PUSH is judged at", ssw_17());
    check("SSW-18", "StackModel: a callee whose closure meets a stop of the leg is observed, not run through", ssw_18());
    check("SSW-19", "StackModel: Into observes a proved CALL whose callee has a source boundary; Over runs through it", ssw_19());
    check("SSW-20", "StackModel: two paths reaching an address at different SP offsets give the exact walk's answer", ssw_20());
    check("SSW-22", "StackModel: a statement with an OUT in it runs no proved call (the OUT may change the mapping the proof read through)", ssw_22());
    check("SSW-21", "StackModel: SP = 0 is above a slot at $FFFE (stack_pos order)", ssw_21());

    std::printf("\nsource_step_walk results\n========================\n");
    std::printf("Total: %4d  Passed: %4d  Failed: %4d  Skipped: %4d\n", g_total, g_pass, g_fail, 0);
    return g_fail == 0 ? 0 : 1;
}
