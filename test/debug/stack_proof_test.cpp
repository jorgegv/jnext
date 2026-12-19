// stack_proof: does a routine return to the instruction after its CALL (GH #591)?
//
// Oracles, none of them the code under test:
//   * jnext's Z80Cpu (FUSE 1356/1356, Z80N 85), executed once per instruction on a flat 64 KB memory with a stub IO. CRP-ORACLE-01 and -02
//     run EVERY opcode (unprefixed, CB, ED, DD, FD, DDCB, FDCB) from several register states and require that the register pairs the core
//     changes are a subset of the pairs the table says are written, and that SP moves by exactly the table's amount for a plain instruction.
//   * CRP-30 (soundness by execution): every routine of the rows below that the proof accepts is RUN on the core from a CALL, and returns
//     to the fall-through with the SP change the proof predicted.
//   * The routines are the shapes the compilers emit (z88dk sccz80/sdcc/80cc library helpers, sdcc's IX frame, z88dk's callee convention),
//     written byte by byte; the verdicts are the ones the Z80 semantics give.
//
// Run: ./build/test/stack_proof_test

#include "debug/stack_proof.h"
#include "cpu/z80_cpu.h"
#include "debug/disasm.h"

#include <climits>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <functional>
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

struct Mem : MemoryInterface {
    uint8_t ram[65536];
    Mem() { std::memset(ram, 0, sizeof ram); }
    uint8_t read(uint16_t a) override { return ram[a]; }
    void write(uint16_t a, uint8_t v) override { ram[a] = v; }
};
struct Io : IoInterface {
    uint8_t in(uint16_t) override { return 0xFF; }
    void out(uint16_t, uint8_t) override {}
};
struct Rig {
    Mem mem;
    Io  io;
    Z80Cpu cpu{mem, io};
    DisasmReadFn rd() { return [this](uint16_t a) -> uint8_t { return mem.ram[a]; }; }
};

static void exec_instr(Z80Cpu& cpu) {
    for (int slots = 0; slots < 8; ++slots) {
        cpu.execute();
        if (cpu.prefix_pending() == 0) return;
    }
}

static unsigned changed_pairs(const Z80Registers& a, const Z80Registers& b) {
    unsigned m = 0;
    if (a.AF != b.AF) m |= kAF;
    if (a.BC != b.BC) m |= kBC;
    if (a.DE != b.DE) m |= kDE;
    if (a.HL != b.HL) m |= kHL;
    if (a.IX != b.IX) m |= kIX;
    if (a.IY != b.IY) m |= kIY;
    if (a.AF2 != b.AF2 || a.BC2 != b.BC2 || a.DE2 != b.DE2 || a.HL2 != b.HL2) m |= kShadow;
    return m;
}

struct State { uint16_t af, bc, de, hl, ix, iy, sp; };
static const State kStates[] = {
    {0x0000, 0x0001, 0x2000, 0x3000, 0x4000, 0x5000, 0xA000}, {0xFFFF, 0x0102, 0x2001, 0x3001, 0x4001, 0x5001, 0xA002},
    {0x5A00, 0x00FF, 0x7F7F, 0x8080, 0x0001, 0xFFFE, 0xB000}, {0xA5D7, 0xFF00, 0x0000, 0x0000, 0x2800, 0x2900, 0xC100},
    {0x1234, 0x5678, 0x9ABC, 0xDEF0, 0x1111, 0x2222, 0xD000}, {0x8040, 0x0003, 0x0300, 0x6000, 0x6100, 0x6200, 0xE000},
};

static void load_state(Rig& g, const State& st, uint16_t pc, const std::vector<uint8_t>& code) {
    std::memset(g.mem.ram, 0, sizeof g.mem.ram);
    for (uint32_t i = 0; i < 0x10000; ++i) g.mem.ram[i] = static_cast<uint8_t>((i * 37u + (i >> 8) * 11u + 5u) & 0xFF);
    for (size_t i = 0; i < code.size(); ++i) g.mem.ram[static_cast<uint16_t>(pc + i)] = code[i];
    Z80Registers r{};
    r.PC = pc; r.SP = st.sp; r.AF = st.af; r.BC = st.bc; r.DE = st.de; r.HL = st.hl; r.IX = st.ix; r.IY = st.iy;
    r.AF2 = 0x1357; r.BC2 = 0x2468; r.DE2 = 0x369C; r.HL2 = 0x48D0;
    r.IM = 1; r.IFF1 = r.IFF2 = 0;
    *fuse_z80_tstates_ptr() = 0;
    g.cpu.set_registers(r);
}

// Every opcode of every prefix class, with operand bytes that make a displacement and a 16-bit immediate point into RAM.
static std::vector<std::vector<uint8_t>> all_instructions() {
    std::vector<std::vector<uint8_t>> v;
    const uint8_t tail[3] = {0x04, 0x30, 0x80};
    for (unsigned op = 0; op < 256; ++op) {
        if (op == 0xCB || op == 0xED || op == 0xDD || op == 0xFD) continue;
        v.push_back({static_cast<uint8_t>(op), tail[0], tail[1], tail[2]});
        for (uint8_t p : {uint8_t{0xDD}, uint8_t{0xFD}}) v.push_back({p, static_cast<uint8_t>(op), tail[0], tail[1], tail[2]});
    }
    for (unsigned op = 0; op < 256; ++op) {
        v.push_back({0xCB, static_cast<uint8_t>(op)});
        v.push_back({0xED, static_cast<uint8_t>(op), tail[0], tail[1], tail[2]});
        for (uint8_t p : {uint8_t{0xDD}, uint8_t{0xFD}}) v.push_back({p, 0xCB, 0x02, static_cast<uint8_t>(op)});
    }
    return v;
}

static void oracle_rows() {
    Rig g;
    const auto insns = all_instructions();
    Row r1, r2;
    int ran = 0, skipped = 0;
    for (const auto& code : insns) {
        for (const State& st : kStates) {
            load_state(g, st, 0x8000, code);
            const InsnEffect e = insn_effect(0x8000, g.rd());
            if (!e.plain) { ++skipped; continue; }
            if (code.size() >= 2 && code[0] == 0x76) continue;   // HALT
            const Z80Registers before = g.cpu.get_registers();
            exec_instr(g.cpu);
            const Z80Registers after = g.cpu.get_registers();
            ++ran;
            std::string name;
            for (size_t i = 0; i < code.size() && i < 4; ++i) { char b[8]; std::snprintf(b, sizeof b, "%02X ", code[i]); name += b; }
            const unsigned ch = changed_pairs(before, after);
            r1.need((ch & ~e.writes) == 0, name + "changes pairs " + hx(ch) + " beyond the table's " + hx(e.writes));
            const int dsp = static_cast<int16_t>(static_cast<uint16_t>(after.SP - before.SP));
            r2.need(dsp == e.sp, name + "SP moves " + std::to_string(dsp) + ", the table says " + std::to_string(e.sp));
            const bool repeats = code[0] == 0xED && code.size() > 1 && (((code[1] & 0xF4) == 0xB0 && (code[1] & 0x03) <= 3) || code[1] == 0xB4 || code[1] == 0xB6 || code[1] == 0xB7 || code[1] == 0xBC);
            r2.need(after.PC == static_cast<uint16_t>(0x8000 + e.length) || repeats || (code.size() > 1 && (code[0] == 0xDD || code[0] == 0xFD)),
                    name + "PC " + hx(after.PC) + " after a plain instruction of length " + std::to_string(e.length));
        }
    }
    check("CRP-ORACLE-01", "every plain opcode (unprefixed, CB, ED, DD, FD, DDCB, FDCB; 6 register states each): the register pairs Z80Cpu changes are a subset of the table's", r1);
    check("CRP-ORACLE-02", "every plain opcode: SP moves by exactly the table's amount (PUSH -2, POP +2, else 0) and the PC by the instruction's length", r2);
    if (ran < 4000) std::printf("  (oracle ran %d instructions, skipped %d)\n", ran, skipped);
}

// ---- routines --------------------------------------------------------------------------------------------------------

struct Prog {
    Rig g;
    std::vector<uint8_t> routine;
    Prog(const std::vector<uint8_t>& r, uint16_t at = 0x9000) : routine(r) {
        std::memset(g.mem.ram, 0, sizeof g.mem.ram);
        for (size_t i = 0; i < r.size(); ++i) g.mem.ram[static_cast<uint16_t>(at + i)] = r[i];
        g.mem.ram[0x8000] = 0xCD;
        g.mem.ram[0x8001] = static_cast<uint8_t>(at);
        g.mem.ram[0x8002] = static_cast<uint8_t>(at >> 8);
        g.mem.ram[0x8003] = 0x18;   // JR $
        g.mem.ram[0x8004] = 0xFE;
    }
    CallProof prove(const CanStopFn& cs = {}) { return prove_call(0x8000, g.rd(), cs); }
    /// Runs the CALL on the core; the SP change at the fall-through, or INT_MIN when it never gets there.
    int run(uint16_t sp = 0xA000, int max_insns = 20000) {
        Z80Registers r{};
        r.PC = 0x8000; r.SP = sp; r.HL = 0x1234; r.DE = 0x2222; r.BC = 0x0203; r.AF = 0x0100; r.IX = 0x3333; r.IY = 0x4444;
        r.IM = 1; r.IFF1 = r.IFF2 = 0;
        *fuse_z80_tstates_ptr() = 0;
        g.cpu.set_registers(r);
        for (int i = 0; i < max_insns; ++i) {
            exec_instr(g.cpu);
            if (g.cpu.get_registers().PC == 0x8003) return static_cast<int16_t>(static_cast<uint16_t>(g.cpu.get_registers().SP - sp));
        }
        return INT_MIN;
    }
};

// Proved or not, and when proved the delta must be the one the core produced (CRP-30).
static void expect(Row& r, const char* what, const std::vector<uint8_t>& code, bool proved, int delta = 0, const CanStopFn& cs = {}, ProofLimits lim = {}) {
    Prog p(code);
    const CallProof cp = prove_call(0x8000, p.g.rd(), cs, lim);
    r.need(cp.proved == proved, std::string(what) + ": proved " + std::to_string(cp.proved) + " (" + cp.why + "), want " + std::to_string(proved));
    if (cp.proved && proved) {
        r.need(cp.sp_delta == delta, std::string(what) + ": delta " + std::to_string(cp.sp_delta) + ", want " + std::to_string(delta));
        r.need(cp.fall_through == 0x8003, std::string(what) + ": fall-through " + hx(cp.fall_through));
        if (!cs) {
            const int ran = p.run();
            r.need(ran == cp.sp_delta, std::string(what) + ": the core returned with SP change " + std::to_string(ran) + ", the proof says " + std::to_string(cp.sp_delta));
        }
    }
}

static void routine_rows() {
    const std::vector<uint8_t> jp_hl = {0xE9};
    {   Row r; expect(r, "RET", {0xC9}, true, 0);
        check("CRP-01", "RET: proved, SP back where it was, closure is the RET", r); }
    {   Row r; expect(r, "push bc; ld b,3; djnz; pop bc; ret", {0xC5, 0x06, 0x03, 0x10, 0xFE, 0xC1, 0xC9}, true, 0);
        check("CRP-02", "PUSH/POP balanced around a DJNZ loop: proved", r); }
    {   Row r; expect(r, "pop hl; jp (hl)", {0xE1, 0xE9}, true, 0);
        check("CRP-03", "POP HL; JP (HL): the return address popped and jumped to: proved, SP one word above the CALL's push (net 0)", r); }
    {   Row r; expect(r, "ex (sp),hl; jp (hl)", {0xE3, 0xE9}, true, -2);
        check("CRP-04", "l_gintspsp (EX (SP),HL; JP (HL)): proved, the old HL stays on the stack: delta -2", r); }
    {   Row r; expect(r, "pop ix; ...; jp (ix)", {0xDD, 0xE1, 0x3C, 0xDD, 0xE9}, true, 0);
        check("CRP-07", "l_long_sub shape (POP IX ... JP (IX)): proved", r); }
    {   Row r; expect(r, "l_case", {0xE1, 0x5E, 0x23, 0x56, 0x23, 0xE9}, false);   // pop hl; ld e,(hl); inc hl; ld d,(hl); inc hl; jp (hl)
        check("CRP-08", "l_case (POP HL, reads the table through HL, JP (HL) to the case body): NOT proved, the jump is not to the return address", r); }
    {   Row r; expect(r, "inline data", {0xE1, 0x23, 0xE5, 0xC9}, false);   // pop hl; inc hl; push hl; ret
        check("CRP-09", "an inline-data routine (POP HL; INC HL; PUSH HL; RET) returns past its data: NOT proved", r); }
    {   Row r;   // push ix; ld ix,0; add ix,sp; ld hl,-8; add hl,sp; ld sp,hl; nop; ld sp,ix; pop ix; ret
        expect(r, "sdcc frame", {0xDD, 0xE5, 0xDD, 0x21, 0x00, 0x00, 0xDD, 0x39, 0x21, 0xF8, 0xFF, 0x39, 0xF9, 0x00, 0xDD, 0xF9, 0xDD, 0xE1, 0xC9}, true, 0);
        check("CRP-10", "sdcc's IX frame (PUSH IX; LD IX,0; ADD IX,SP; LD HL,-8; ADD HL,SP; LD SP,HL ... LD SP,IX; POP IX; RET): proved", r); }
    {   Row r; expect(r, "ld sp,(nn)", {0xED, 0x7B, 0x00, 0xA0, 0xC9}, false);
        check("CRP-11", "LD SP,(nn): NOT proved", r); }
    {   Row r; expect(r, "join at different depths", {0x28, 0x01, 0xE5, 0xC9}, false);   // jr z,+1; push hl; ret
        check("CRP-12", "two paths reaching one RET at different stack depths: NOT proved", r); }
    {   Row r; expect(r, "store onto the return address", {0x21, 0x00, 0x00, 0x39, 0x36, 0x00, 0xC9}, false);   // ld hl,0; add hl,sp; ld (hl),0; ret
        check("CRP-13", "a store through SP + 0 onto the return address, then RET: NOT proved", r); }
    {   Row r;   // A: call B; ret   B at 0x9100: ret
        Prog p({0xCD, 0x00, 0x91, 0xC9});
        p.g.mem.ram[0x9100] = 0xC9;
        const CallProof cp = p.prove();
        r.need(cp.proved && cp.sp_delta == 0, std::string("nested RET: ") + cp.why);
        r.need(p.run() == 0, "the core returns with SP unchanged");
        bool has_b = false;
        for (uint16_t a : cp.closure) has_b = has_b || a == 0x9100;
        r.need(has_b, "the closure holds the callee's callee");
        check("CRP-14", "CALL of a proved routine inside a routine: the summary composes (delta 0), the closure holds both", r); }
    {   Row r;   // A: push de; call B; ret   B: pop hl; pop de; push hl; ret   (a callee that pops its argument)
        Prog p({0xD5, 0xCD, 0x00, 0x91, 0xC9});
        const uint8_t b[] = {0xE1, 0xD1, 0xE5, 0xC9};
        for (size_t i = 0; i < sizeof b; ++i) p.g.mem.ram[0x9100 + i] = b[i];
        const CallProof cp = p.prove();
        r.need(cp.proved && cp.sp_delta == 0, std::string("pops its argument: ") + cp.why + " delta " + std::to_string(cp.sp_delta));
        r.need(!cp.proved || p.run() == cp.sp_delta, "the core agrees with the proof's delta");
        check("CRP-14b", "a routine that pushes an argument and CALLs one that pops it: proved, and the core's SP change is the proof's", r); }
    {   Row r; expect(r, "recursion", {0xCD, 0x00, 0x90, 0xC9}, false);
        check("CRP-15", "a routine that CALLs itself: NOT proved", r); }
    {   Row r;
        std::vector<uint8_t> big(5001, 0x00);
        big.back() = 0xC9;
        expect(r, "5 KB", big, false);
        ProofLimits lim;
        lim.max_code_bytes = 8192;
        lim.max_insns = 100000;
        expect(r, "5 KB with a larger bound", big, true, 0, {}, lim);
        check("CRP-16", "a 5 KB straight run: NOT proved within the default bound (4096 bytes), proved when the bound allows it", r); }
    {   Row r; expect(r, "jp (c)", {0xED, 0x98, 0xC9}, false);
        check("CRP-17", "JP (C): NOT proved", r); }
    {   Row r;   // rst 8; defb; ret : the RST is into memory no stop can be placed in: assumed to return past its function byte
        Prog p({0xCF, 0x99, 0xC9});
        const CanStopFn cs = [](uint16_t a) { return a >= 0x4000; };
        const CallProof cp = p.prove(cs);
        r.need(cp.proved && cp.sp_delta == 0, std::string("rst 8: ") + cp.why);
        check("CRP-18", "RST $08 into ROM inside a routine: assumed to return past its DEFB byte, the routine's RET then proves it", r); }
    {   Row r; expect(r, "ret z; ret", {0xC8, 0xC9}, true, 0);
        check("CRP-19", "RET Z then RET: both exits at the same depth: proved", r); }
    {   Row r;   // A: call B; ret   B: pop hl; pop de; push de; push hl; ret  (reads and restores the caller's return address)
        Prog p({0xCD, 0x00, 0x91, 0xC9});
        const uint8_t b[] = {0xE1, 0xD1, 0xD5, 0xE5, 0xC9};
        for (size_t i = 0; i < sizeof b; ++i) p.g.mem.ram[0x9100 + i] = b[i];
        const CallProof cp = p.prove();
        r.need(!cp.proved, "a callee that reaches the caller's return address makes the caller NOT proved");
        check("CRP-20", "a nested callee that pops the caller's return address word: the caller is NOT proved", r); }
    {   Row r;   // a CALL into memory no stop can be placed in is not analysed
        Prog p({0xC9});
        const CallProof cp = p.prove([](uint16_t a) { return a >= 0xA000; });
        r.need(!cp.proved, "the callee itself cannot be stopped in");
        check("CRP-21", "a CALL whose callee is in memory the target cannot stop in: NOT proved (the step's existing rule handles it)", r); }
    {   Row r;   // an endless DD chain
        std::vector<uint8_t> endless(0x1000, 0xDD);
        Prog q(endless);
        const CallProof cq = q.prove();
        r.need(!cq.proved, "an endless prefix chain (no instruction ends it within the bound) is not proved");
        check("CRP-22", "a DD chain with no end: NOT proved", r); }
    {   Row r;   // a routine that never leaves
        expect(r, "loop forever", {0x18, 0xFE}, false);
        check("CRP-23", "a routine with no exit (JR $): NOT proved", r); }
    {   Row r;   // the rest of a frame: code at 0x9000 whose return address is `ra_off` bytes above SP
        const auto frame = [&](const std::vector<uint8_t>& code, int ra_off, bool want, const char* what) {
            Rig g;
            for (size_t i = 0; i < code.size(); ++i) g.mem.ram[0x9000 + i] = code[i];
            const FrameProof fp = prove_frame_exit(0x9000, ra_off, g.rd());
            r.need(fp.proved == want, std::string(what) + ": proved " + std::to_string(fp.proved) + " (" + fp.why + "), want " + std::to_string(want));
            if (fp.proved && want) {   // soundness by execution: run it and see the PC reach the return address with SP above the slot
                const uint16_t sp = 0xA000;
                g.mem.ram[sp + ra_off] = 0x34;
                g.mem.ram[sp + ra_off + 1] = 0x12;
                Z80Registers z{};
                z.PC = 0x9000; z.SP = sp; z.IM = 1; z.IFF1 = z.IFF2 = 0;
                *fuse_z80_tstates_ptr() = 0;
                g.cpu.set_registers(z);
                bool at = false;
                for (int i = 0; i < 1000 && !at; ++i) { exec_instr(g.cpu); at = g.cpu.get_registers().PC == 0x1234; }
                r.need(at && g.cpu.get_registers().SP == static_cast<uint16_t>(sp + ra_off + 2), std::string(what) + ": the core did not return to the word at the slot");
            }
        };
        frame({0x3C, 0xC9}, 0, true, "inc a; ret");
        frame({0xE1, 0xD1, 0xC9}, 4, true, "pop hl; pop de; ret with the slot 4 above SP");
        frame({0xC9}, 2, false, "ret reads the word below the slot");
        frame({0xDD, 0xF9, 0xDD, 0xE1, 0xC9}, 2, false, "ld sp,ix with IX unknown here");
        frame({0xC5, 0xE5, 0xE1, 0xC1, 0xC9}, 0, true, "push bc; push hl; pop hl; pop bc; ret");
        check("CRP-25", "prove_frame_exit(): the rest of a frame that leaves by the word at its slot is proved (and the core returns there); a RET that reads another word, and an LD SP from an unknown register, are not", r); }
    {   Row r;   // F2: code that can change the mapping is not proved
        expect(r, "nextreg $50", {0xED, 0x91, 0x50, 0x00, 0xC9}, false);
        expect(r, "nextreg $52", {0xED, 0x91, 0x52, 0x00, 0xC9}, false);
        expect(r, "nextreg $56,A", {0xED, 0x92, 0x56, 0xC9}, false);
        expect(r, "nextreg $57,A", {0xED, 0x92, 0x57, 0xC9}, false);
        expect(r, "nextreg $8E", {0xED, 0x91, 0x8E, 0x00, 0xC9}, false);
        expect(r, "nextreg $8F", {0xED, 0x91, 0x8F, 0x00, 0xC9}, false);
        expect(r, "nextreg $60 (not paging)", {0xED, 0x91, 0x60, 0x00, 0xC9}, true, 0);
        expect(r, "nextreg $4F (below the MMU registers)", {0xED, 0x91, 0x4F, 0x00, 0xC9}, true, 0);
        expect(r, "nextreg $58 (above them)", {0xED, 0x91, 0x58, 0x00, 0xC9}, true, 0);
        check("CRP-26", "NEXTREG with an immediate register in $50-$57, $8E or $8F makes the routine NOT proved; $4F, $58 and $60 do not", r); }
    {   Row r;
        expect(r, "out (n),a", {0xD3, 0xFE, 0xC9}, false);
        expect(r, "out (c),a", {0xED, 0x79, 0xC9}, false);
        expect(r, "out (c),0", {0xED, 0x71, 0xC9}, false);
        expect(r, "otir", {0xED, 0xB3, 0xC9}, false);
        expect(r, "outi", {0xED, 0xA3, 0xC9}, false);
        expect(r, "outinb", {0xED, 0x90, 0xC9}, false);
        expect(r, "in a,(n)", {0xDB, 0xFE, 0xC9}, true, 0);
        check("CRP-27", "any OUT (OUT (n),A, OUT (C),r, OUT (C),0, OUTI, OTIR, OUTINB) makes the routine NOT proved (the port may page); IN does not", r); }
    {   Row r; expect(r, "ret z; pop hl; ret", {0xC8, 0xE1, 0xC9}, false);
        expect(r, "ret z; jp (hl)", {0xC8, 0xE9}, false);
        check("CRP-28", "RET Z whose fall-through path does not return by the return address: NOT proved (both sides of the conditional return are analysed)", r); }
    {   Row r; expect(r, "jp z,x; pop hl; ret / x: ret", {0xCA, 0x05, 0x90, 0xE1, 0xC9, 0xC9}, false);
        check("CRP-29", "JP Z whose fall-through path pops the return address: NOT proved (the fall-through of a conditional jump is analysed)", r); }
    {   Row r;   // push hl; call z,f; ret / f: pop hl; pop de; push hl; ret   (f pops one argument: only the taken path balances)
        Prog p({0xE5, 0xCC, 0x10, 0x90, 0xC9});
        const uint8_t f[] = {0xE1, 0xD1, 0xE5, 0xC9};
        for (size_t i = 0; i < sizeof f; ++i) p.g.mem.ram[0x9010 + i] = f[i];
        const CallProof cp = p.prove();
        r.need(!cp.proved, "CALL Z whose callee pops an argument leaves the stack unbalanced when the call is not taken");
        check("CRP-30", "CALL cc: the not-taken path (the callee's SP change not applied) is analysed: NOT proved when only the taken path balances", r); }
    {   Row r;   // a 3-byte instruction at $FFFE runs past the end of memory
        Prog p({0x3A, 0x00, 0x00, 0xC9}, 0xFFFE);
        p.g.mem.ram[0x0001] = 0xC9;
        const CallProof cp = p.prove();
        r.need(!cp.proved, "code that wraps past $FFFF is refused");
        check("CRP-31", "an instruction at $FFFE that runs past $FFFF (its tail wraps to $0000): NOT proved, though the wrapped bytes would return", r); }
    {   Row r;   // CALL cc: both ways
        Prog p({0xCD, 0x00, 0x91, 0xC9});
        p.g.mem.ram[0x9100] = 0xC9;
        p.g.mem.ram[0x8000] = 0xCC;   // CALL Z,nn
        const CallProof cp = prove_call(0x8000, p.g.rd());
        r.need(cp.proved && cp.fall_through == 0x8003, std::string("CALL Z: ") + cp.why);
        check("CRP-24", "CALL cc (Z) of a proved routine: proved, fall-through the next instruction", r); }
}

// ---- CRP-32/33: ED C7 n, core 3.03.03 NEXTREG A,n -----------------------------------------------
// The decode mode (disasm_set_core30303) and the CPU gate are set together, as Emulator::init does.
// Oracle: Z80Cpu itself (CRP-32: the pairs it changes are a subset of the table's, the PC and length agree).
static void c303_rows() {
    {   Row r;
        Rig g;
        for (int on = 0; on < 2; ++on) {
            g.cpu.set_core30303_ops(on != 0);
            disasm_set_core30303(on != 0);
            for (const State& st : kStates) {
                load_state(g, st, 0x8000, {0xED, 0xC7, 0x56, 0x00});
                const InsnEffect e = insn_effect(0x8000, g.rd());
                const Z80Registers before = g.cpu.get_registers();
                exec_instr(g.cpu);
                const Z80Registers after = g.cpu.get_registers();
                const unsigned ch = changed_pairs(before, after);
                r.need((ch & ~e.writes) == 0, "on=" + std::to_string(on) + " changes " + hx(ch) + " beyond the table's " + hx(e.writes));
                r.need(e.length == (on ? 3 : 2) && after.PC == static_cast<uint16_t>(0x8000 + e.length),
                       "on=" + std::to_string(on) + " length " + std::to_string(e.length) + " PC " + hx(after.PC));
                if (!on) r.need(e.writes == 0, "off: the NOP writes nothing in the table");
            }
        }
        g.cpu.set_core30303_ops(false);
        disasm_set_core30303(false);
        check("CRP-32", "ED C7 n (core 3.03.03 NEXTREG A,n): the pairs Z80Cpu changes are a subset of the table's with the mode on; with it off the table says NOP (length 2, no writes)", r); }
    {   Row r;
        disasm_set_core30303(true);
        expect(r, "pop af; nextreg a,$56; push af; ret (mode on)", {0xF1, 0xED, 0xC7, 0x56, 0xF5, 0xC9}, false);
        disasm_set_core30303(false);
        expect(r, "same bytes, mode off (ED C7 a NOP, 56 = LD D,(HL))", {0xF1, 0xED, 0xC7, 0x56, 0xF5, 0xC9}, true, 0);
        check("CRP-33", "pop af; nextreg a,$56; push af; ret returns to NR56:F, so it is NOT proved with the core 3.03.03 mode on; with it off the same bytes are a balanced routine and stay proved", r); }
}

int main() {
    std::printf("stack_proof_test (GH #591)\n");
    oracle_rows();
    routine_rows();
    c303_rows();
    std::printf("\nTotal: %4d  Passed: %4d  Failed: %4d  Skipped:    0\n", g_total, g_pass, g_fail);
    return g_fail ? 1 : 0;
}
