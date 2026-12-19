#include "debug/stack_proof.h"
#include "debug/disasm.h"

#include <algorithm>
#include <map>
#include <set>

namespace jnext { namespace dbg {

namespace {

// ── the decoder ────────────────────────────────────────────────────────────────────────────────

struct Dec {
    uint8_t  pfx = 0;       // the effective DD / FD of the chain (the last one), 0 for none
    bool     ed = false;
    bool     cb = false;    // CB or DDCB/FDCB
    uint8_t  op = 0;        // the opcode: unprefixed, the byte after ED, the byte after CB, or the last byte of DDCB
    int8_t   d = 0;         // the displacement of (IX+d) / DDCB
    uint16_t nn = 0;        // a 16-bit immediate
    uint8_t  n = 0;         // an 8-bit immediate
    unsigned len = 1;
    bool     bad = false;   // a chain with no end, or a prefix the model does not follow (DD ED)
};

Dec decode(uint16_t a, const DisasmReadFn& code) {
    Dec x;
    x.len = static_cast<unsigned>(instruction_length(a, code));
    uint32_t i = a;
    uint32_t chain = 0;
    for (;;) {
        const uint8_t b = code(static_cast<uint16_t>(i));
        if (b != 0xDD && b != 0xFD) break;
        x.pfx = b;
        if (++chain > 0xFFFF) { x.bad = true; return x; }
        ++i;
    }
    const auto rd = [&](uint32_t k) { return code(static_cast<uint16_t>(k)); };
    const uint8_t op = rd(i);
    if (op == 0xED) {
        if (x.pfx) { x.bad = true; return x; }
        x.ed = true;
        x.op = rd(i + 1);
        x.nn = static_cast<uint16_t>(rd(i + 2) | (rd(i + 3) << 8));
        x.n  = rd(i + 2);
        return x;
    }
    if (op == 0xCB) {
        x.cb = true;
        if (x.pfx) {
            x.d  = static_cast<int8_t>(rd(i + 1));
            x.op = rd(i + 2);
        } else {
            x.op = rd(i + 1);
        }
        return x;
    }
    x.op = op;
    x.n  = rd(i + 1);
    x.nn = static_cast<uint16_t>(rd(i + 1) | (rd(i + 2) << 8));
    x.d  = static_cast<int8_t>(rd(i + 1));
    return x;
}

constexpr unsigned kAllPairs = kAF | kBC | kDE | kHL | kIX | kIY | kShadow;

// Pair index in the abstract state: AF BC DE HL IX IY, then the shadow set.
enum { rAF, rBC, rDE, rHL, rIX, rIY, rAF2, rBC2, rDE2, rHL2, kRegs };

unsigned bit_of(int reg) { return reg <= rIY ? (1u << reg) : kShadow; }

// The pair an 8-bit register belongs to (0 B 1 C 2 D 3 E 4 H 5 L 6 memory 7 A). `real` forces H/L to be HL (an (IX+d) operand beside it).
int pair8(unsigned r, uint8_t pfx, bool real) {
    switch (r) {
        case 0: case 1: return rBC;
        case 2: case 3: return rDE;
        case 4: case 5: return (pfx && !real) ? (pfx == 0xDD ? rIX : rIY) : rHL;
        case 7: return rAF;
        default: return -1;
    }
}

int pair_hl(uint8_t pfx) { return pfx == 0xDD ? rIX : pfx == 0xFD ? rIY : rHL; }

unsigned mask_of(int pair) { return pair < 0 ? 0u : bit_of(pair); }

}  // namespace

// What an instruction does to the registers and SP, from its opcode alone.
InsnEffect insn_effect(uint16_t a, const DisasmReadFn& code) {
    InsnEffect e;
    const Dec d = decode(a, code);
    e.length = d.len;
    if (d.bad) { e.plain = false; e.writes = kAllPairs; return e; }
    const uint8_t op = d.op;
    const unsigned x = op >> 6, y = (op >> 3) & 7, z = op & 7, p = y >> 1, q = y & 1;
    if (d.cb) {
        // BIT: flags. RES/SET: the register (or memory). Shifts and rotates: both. DDCB with z != 6 also copies the result into register z.
        if (d.pfx) {
            if (x == 1) e.writes = kAF;
            else e.writes = (x == 0 ? kAF : 0u) | (z != 6 ? mask_of(pair8(z, 0, true)) : 0u);
        } else if (x == 1) {
            e.writes = kAF;
        } else {
            e.writes = (x == 0 ? kAF : 0u) | (z != 6 ? mask_of(pair8(z, 0, true)) : 0u);
        }
        return e;
    }
    if (d.ed) {
        e.writes = 0;   // an ED opcode that is none of the below is an 8-T NOP
        switch (op) {   // the Z80N extensions
            case 0x23: case 0x24: case 0x27: case 0x95: e.writes = kAF; break;                  // SWAPNIB, MIRROR, TEST n, SETAE
            case 0x28: case 0x29: case 0x2A: case 0x2B: case 0x2C: case 0x30: e.writes = kDE; break;   // barrel shifts, MUL D,E
            case 0x31: case 0x34: e.writes = kHL | kAF; break;                                   // ADD HL,A / ADD HL,nn (the core changes F)
            case 0x32: case 0x35: e.writes = kDE | kAF; break;
            case 0x33: case 0x36: e.writes = kBC | kAF; break;
            case 0x8A: e.sp = -2; break;                                                         // PUSH nn
            case 0x90: e.writes = kBC | kDE | kHL | kAF; break;                                  // OUTINB
            case 0x91: case 0x92: break;                                                         // NEXTREG
            case 0xC7: if (disasm_core30303()) e.writes = kAF; break;                            // NEXTREG A,n (core 3.03.03 only: else a NOP)
            case 0x93: case 0x94: e.writes = kHL; break;                                         // PIXELDN, PIXELAD
            case 0x98: e.plain = false; break;                                                   // JP (C)
            case 0xA4: case 0xA5: case 0xAC: case 0xB4: case 0xB6: case 0xB7: case 0xBC: e.writes = kBC | kDE | kHL | kAF; break;
            default:
                if (x == 1) {
                    switch (z) {
                        case 0: e.writes = kAF | (y == 6 ? 0u : mask_of(pair8(y, 0, true))); break;
                        case 1: break;
                        case 2: e.writes = kHL | kAF; break;
                        case 3:
                            if (q == 0) break;
                            if (p == 3) e.plain = false;   // LD SP,(nn)
                            else e.writes = p == 0 ? kBC : p == 1 ? kDE : kHL;
                            break;
                        case 4: e.writes = kAF; break;
                        case 5: e.plain = false; break;   // RETN / RETI
                        case 6: break;
                        case 7: e.writes = (y >= 2 && y <= 5) ? kAF : 0u; break;
                    }
                } else if (x == 2 && y >= 4 && z <= 3) {
                    static const unsigned w[4] = {kBC | kDE | kHL | kAF, kBC | kHL | kAF, kBC | kHL | kAF, kBC | kHL | kAF};
                    e.writes = w[z];
                }
                break;
        }
        return e;
    }
    const bool memform = d.pfx && (op == 0x34 || op == 0x35 || op == 0x36 || (x == 1 && (y == 6 || z == 6) && !(y == 6 && z == 6)) ||
                                   (x == 2 && z == 6));
    switch (x) {
        case 0:
            switch (z) {
                case 0:
                    if (y == 1) e.writes = kShadow | kAF;   // EX AF,AF'
                    if (y >= 2) { e.plain = false; e.writes = y == 2 ? kBC : 0u; }   // DJNZ, JR
                    break;
                case 1:
                    if (q == 0) {
                        if (p == 3) { e.plain = false; e.writes = 0; }   // LD SP,nn
                        else e.writes = mask_of(p == 0 ? rBC : p == 1 ? rDE : pair_hl(d.pfx));
                    } else {
                        e.writes = mask_of(pair_hl(d.pfx)) | kAF;
                    }
                    break;
                case 2:
                    if (q == 0) e.writes = 0;
                    else e.writes = p == 2 ? mask_of(pair_hl(d.pfx)) : kAF;
                    break;
                case 3:
                    if (p == 3) { e.plain = false; e.writes = 0; }   // INC SP / DEC SP
                    else e.writes = mask_of(p == 0 ? rBC : p == 1 ? rDE : pair_hl(d.pfx));
                    break;
                case 4: case 5:
                    e.writes = kAF | (y == 6 ? 0u : mask_of(pair8(y, d.pfx, false)));
                    break;
                case 6:
                    e.writes = y == 6 ? 0u : mask_of(pair8(y, d.pfx, false));
                    break;
                case 7: e.writes = kAF; break;
            }
            break;
        case 1:
            if (y == 6 && z == 6) { e.plain = false; e.writes = 0; }   // HALT
            else e.writes = y == 6 ? 0u : mask_of(pair8(y, d.pfx, memform));
            break;
        case 2:
            e.writes = kAF;
            break;
        case 3:
            switch (z) {
                case 0: e.plain = false; e.writes = 0; break;   // RET cc
                case 1:
                    if (q == 0) {
                        e.sp = 2;
                        e.writes = mask_of(p == 0 ? rBC : p == 1 ? rDE : p == 2 ? pair_hl(d.pfx) : rAF);
                    } else if (p == 0) { e.plain = false; e.writes = 0; }   // RET
                    else if (p == 1) e.writes = kShadow | kBC | kDE | kHL;  // EXX
                    else if (p == 2) { e.plain = false; e.writes = 0; }     // JP (HL)
                    else { e.plain = false; e.writes = 0; }                 // LD SP,HL
                    break;
                case 2: e.plain = false; e.writes = 0; break;   // JP cc
                case 3:
                    if (y == 0) { e.plain = false; e.writes = 0; }          // JP nn
                    else if (y == 2) e.writes = 0;                          // OUT (n),A
                    else if (y == 3) e.writes = kAF;                        // IN A,(n)
                    else if (y == 4) e.writes = mask_of(pair_hl(d.pfx));    // EX (SP),HL
                    else if (y == 5) e.writes = kDE | kHL;                  // EX DE,HL
                    else e.writes = 0;                                      // DI, EI
                    break;
                case 4: e.plain = false; e.writes = 0; break;   // CALL cc
                case 5:
                    if (q == 0) { e.sp = -2; e.writes = 0; }                // PUSH
                    else { e.plain = false; e.writes = 0; }                 // CALL nn
                    break;
                case 6: e.writes = kAF; break;
                case 7: e.plain = false; e.writes = 0; break;   // RST
            }
            break;
    }
    return e;
}

bool may_change_mapping(uint16_t a, const DisasmReadFn& code) {
    const Dec d = decode(a, code);
    if (d.bad) return true;
    if (d.cb) return false;
    const unsigned op = d.op, x = op >> 6, y = (op >> 3) & 7, z = op & 7;
    if (!d.ed) return op == 0xD3;   // OUT (n),A
    if (op == 0x90) return true;     // OUTINB
    if (op == 0x91 || op == 0x92) return (d.n >= 0x50 && d.n <= 0x57) || d.n == 0x8E || d.n == 0x8F;
    if (x == 1 && z == 1) return true;                  // OUT (C),r / OUT (C),0
    if (x == 2 && y >= 4 && z == 3) return true;        // OUTI OUTD OTIR OTDR
    return false;
}

namespace {

// ── the abstract state ─────────────────────────────────────────────────────────────────────────

enum Kind : uint8_t { Other, Ra, Const, SpRel, Entry };

struct Tag {
    Kind    k = Other;
    int32_t v = 0;
    bool operator==(const Tag& o) const { return k == o.k && v == o.v; }
    bool operator!=(const Tag& o) const { return !(*this == o); }
};

struct State {
    int                sp = 0;       // SP at this point minus SP at the entry, bytes
    Tag                reg[kRegs];
    std::map<int, Tag> cell;         // the stack words that hold something known (byte offset from the entry SP)
};

bool join(State& into, const State& from) {   // true when `into` changed
    bool ch = false;
    for (int i = 0; i < kRegs; ++i)
        if (into.reg[i] != from.reg[i] && into.reg[i].k != Other) { into.reg[i] = Tag{}; ch = true; }
    for (auto it = into.cell.begin(); it != into.cell.end();) {
        const auto f = from.cell.find(it->first);
        if (f == from.cell.end() || f->second != it->second) { it = into.cell.erase(it); ch = true; }
        else ++it;
    }
    return ch;
}

struct Summary {
    bool     ok = false;
    const char* why = "";
    int      exit_sp = 0;          // SP at the exit minus SP at the entry (2 for a plain RET)
    unsigned writes = 0;           // pairs any path may change
    unsigned restores = 0;         // pairs that hold their entry value at every exit (bit_of(reg) for reg 0..9 -> bit i)
    int      touch_top = 1;        // the highest byte offset the routine pops or stores through SP + k (its own return address ends at 1)
    std::vector<uint16_t> closure;
};

struct Ctx {
    const DisasmReadFn& code;
    const CanStopFn&    can_stop;
    ProofLimits         lim;
    size_t              insns = 0;
    std::map<uint16_t, Summary> memo;
    std::set<uint16_t>  active;
    size_t              code_bytes = 0;
};

void erase_cells(State& s, int lo, int hi) {   // the cells that overlap bytes lo..hi
    for (auto it = s.cell.begin(); it != s.cell.end();) {
        if (it->first + 1 >= lo && it->first <= hi) it = s.cell.erase(it);
        else ++it;
    }
}

Summary analyze(Ctx& c, uint16_t entry, int depth, int ra_off = 0);

// The tag of a register now, with a constant as a signed 16-bit offset.
int32_t s16(int32_t v) { return static_cast<int16_t>(static_cast<uint16_t>(v)); }

struct Result {
    bool fail = false;
    const char* why = "";
};

Summary analyze(Ctx& c, uint16_t entry, int depth, int ra_off) {
    Summary out;
    if (depth > c.lim.max_depth) { out.why = "calls nest too deep"; return out; }
    const auto m = ra_off == 0 ? c.memo.find(entry) : c.memo.end();
    if (m != c.memo.end()) return m->second;
    if (c.active.count(entry)) { out.why = "recursion"; return out; }
    c.active.insert(entry);

    std::map<uint16_t, State> at;
    std::vector<uint16_t> work;
    std::set<uint16_t> closure;
    bool have_exit = false;
    int exit_sp = 0;
    unsigned restores = (1u << kRegs) - 1;
    unsigned writes = 0;
    int touch_top = ra_off + 1;
    const char* why = "";
    bool failed = false;
    auto fail = [&](const char* w) { if (!failed) { failed = true; why = w; } };

    State s0;
    for (int i = 0; i < kRegs; ++i) s0.reg[i] = Tag{Entry, i};
    s0.cell[ra_off] = Tag{Ra, 0};
    at[entry] = s0;
    work.push_back(entry);

    const auto push_to = [&](uint16_t to, const State& s) {
        auto it = at.find(to);
        if (it == at.end()) { at[to] = s; work.push_back(to); return; }
        if (it->second.sp != s.sp) { fail("two paths reach one instruction at different stack depths"); return; }
        if (join(it->second, s)) work.push_back(to);
    };
    const auto note_exit = [&](const State& s, int sp_at_exit) {
        if (have_exit && sp_at_exit != exit_sp) { fail("exits at different stack depths"); return; }
        have_exit = true;
        exit_sp   = sp_at_exit;
        for (int i = 0; i < kRegs; ++i)
            if (!(s.reg[i].k == Entry && s.reg[i].v == i)) restores &= ~(1u << i);
        touch_top = std::max(touch_top, sp_at_exit - 1);
    };

    while (!work.empty() && !failed) {
        const uint16_t a = work.back();
        work.pop_back();
        if (++c.insns > c.lim.max_insns) { fail("the analysis is too large"); break; }
        State s = at[a];
        const Dec d = decode(a, c.code);
        if (d.bad) { fail("a prefix chain the proof does not follow"); break; }
        if (closure.insert(a).second) {
            c.code_bytes += d.len;
            if (c.code_bytes > c.lim.max_code_bytes) { fail("the code is too large"); break; }
        }
        const uint16_t next = static_cast<uint16_t>(a + d.len);
        if (static_cast<uint32_t>(a) + d.len > 0x10000u) { fail("code runs past the end of memory"); break; }
        const InsnEffect e = insn_effect(a, c.code);
        const uint8_t op = d.op;
        const unsigned x = op >> 6, y = (op >> 3) & 7, z = op & 7, p = y >> 1, q = y & 1;
        const int hl = pair_hl(d.pfx);
        writes |= e.writes;
        if (may_change_mapping(a, c.code)) { fail("the code can change the memory mapping (OUT, NEXTREG $50-$57/$8E/$8F)"); break; }

        const auto cell_tag = [&](int off) { const auto f = s.cell.find(off); return f == s.cell.end() ? Tag{} : f->second; };
        const auto set_other = [&](unsigned m) {
            for (int i = 0; i < kRegs; ++i)
                if (m & bit_of(i)) {
                    if (i > rIY) { if (m & kShadow) s.reg[i] = Tag{}; }
                    else s.reg[i] = Tag{};
                }
        };
        // a store through a pointer that is SP + k lands on the stack word(s) there
        const auto store_through = [&](int pair, int disp, bool wide) {
            if (pair < 0) return;
            const Tag t = s.reg[pair];
            if (t.k != SpRel) return;
            const int k = t.v + disp;
            erase_cells(s, k, k + (wide ? 1 : 0));
            touch_top = std::max(touch_top, k + (wide ? 1 : 0));
        };

        // ---- control flow and the instructions the proof models by hand ----
        if (!d.ed && !d.cb) {
            // JP / JR / DJNZ
            if (op == 0xC3) { set_other(0); push_to(d.nn, s); continue; }
            if (x == 3 && z == 2) { push_to(d.nn, s); push_to(next, s); continue; }
            if (op == 0x18) { push_to(static_cast<uint16_t>(next + d.d), s); continue; }
            if (x == 0 && z == 0 && y >= 3) {   // JR cc
                push_to(static_cast<uint16_t>(next + d.d), s);
                push_to(next, s);
                continue;
            }
            if (x == 0 && z == 0 && y == 2) {   // DJNZ
                set_other(kBC);
                push_to(static_cast<uint16_t>(next + d.d), s);
                push_to(next, s);
                continue;
            }
            // JP (HL/IX/IY): only to the return address
            if (op == 0xE9) {
                const Tag t = s.reg[hl];
                if (t.k != Ra) { fail("an indirect jump that is not to the return address"); break; }
                note_exit(s, s.sp);
                continue;
            }
            // RET / RET cc
            if (op == 0xC9 || (x == 3 && z == 0)) {
                const Tag t = cell_tag(s.sp);
                if (t.k != Ra) { fail("a RET that does not read the return address"); break; }
                note_exit(s, s.sp + 2);
                if (op != 0xC9) push_to(next, s);
                continue;
            }
            // CALL / CALL cc / RST
            const bool is_call = op == 0xCD || (x == 3 && z == 4) || (x == 3 && z == 7);
            if (is_call) {
                const bool rst = x == 3 && z == 7;
                const uint16_t target = rst ? static_cast<uint16_t>(op & 0x38) : d.nn;
                const bool cond = op != 0xCD && !rst;
                const uint16_t ret_to = (rst && op == 0xCF) ? static_cast<uint16_t>(a + 2) : next;   // esxDOS: past its function byte
                State after = s;
                if (c.can_stop && !c.can_stop(target)) {
                    // memory no stop can be placed in: assumed to return (the step's rule for ROM), everything it touches unknown
                    for (int i = 0; i < kRegs; ++i) after.reg[i] = Tag{};
                    writes |= kAllPairs;
                } else {
                    const Summary sub = analyze(c, target, depth + 1);
                    if (!sub.ok) { fail(sub.why); break; }
                    const int new_sp = s.sp + (sub.exit_sp - 2);
                    // the routine and its callees must stay below this routine's own return address (offsets 0 and 1)
                    if (new_sp > ra_off || (s.sp - 2) + sub.touch_top >= ra_off) { fail("a callee reaches this routine's return address"); break; }
                    for (int i = 0; i < kRegs; ++i)
                        if ((sub.writes & bit_of(i)) && !(sub.restores & (1u << i))) after.reg[i] = Tag{};
                    writes |= sub.writes;
                    erase_cells(after, s.sp, (s.sp - 2) + sub.touch_top);
                    after.sp = new_sp;
                    for (uint16_t cl : sub.closure) closure.insert(cl);
                }
                push_to(ret_to, after);
                if (cond) push_to(next, s);
                continue;
            }
            // the stack
            if (x == 3 && z == 5 && q == 0) {   // PUSH
                const int r = p == 0 ? rBC : p == 1 ? rDE : p == 2 ? hl : rAF;
                s.sp -= 2;
                erase_cells(s, s.sp, s.sp + 1);
                if (s.reg[r].k != Other) s.cell[s.sp] = s.reg[r];
                push_to(next, s);
                continue;
            }
            if (x == 3 && z == 1 && q == 0) {   // POP
                const int r = p == 0 ? rBC : p == 1 ? rDE : p == 2 ? hl : rAF;
                s.reg[r] = cell_tag(s.sp);
                touch_top = std::max(touch_top, s.sp + 1);
                s.sp += 2;
                push_to(next, s);
                continue;
            }
            if (op == 0xE3) {   // EX (SP),HL
                const Tag t = cell_tag(s.sp);
                if (s.reg[hl].k == Other) s.cell.erase(s.sp); else s.cell[s.sp] = s.reg[hl];
                s.reg[hl] = t;
                touch_top = std::max(touch_top, s.sp + 1);
                push_to(next, s);
                continue;
            }
            if (op == 0xF9) {   // LD SP,HL
                const Tag t = s.reg[hl];
                if (t.k != SpRel) { fail("LD SP from a value that is not SP + k"); break; }
                s.sp = t.v;
                push_to(next, s);
                continue;
            }
            if ((x == 0 && z == 1 && q == 0 && p == 3) || (x == 0 && z == 3 && p == 3)) { fail("LD SP,nn / INC SP / DEC SP"); break; }
            if (x == 1 && y == 6 && z == 6) { fail("HALT"); break; }
            // register transfers the tags follow
            if (x == 0 && z == 1 && q == 0) {   // LD rp,nn
                s.reg[p == 0 ? rBC : p == 1 ? rDE : hl] = Tag{Const, d.nn};
                push_to(next, s);
                continue;
            }
            if (x == 0 && z == 1 && q == 1) {   // ADD HL,rp
                const Tag t = s.reg[hl];
                if (p == 3 && t.k == Const) s.reg[hl] = Tag{SpRel, s16(t.v) + s.sp};
                else s.reg[hl] = Tag{};
                s.reg[rAF] = Tag{};
                push_to(next, s);
                continue;
            }
            if (op == 0x08) { std::swap(s.reg[rAF], s.reg[rAF2]); push_to(next, s); continue; }
            if (op == 0xD9) {
                std::swap(s.reg[rBC], s.reg[rBC2]);
                std::swap(s.reg[rDE], s.reg[rDE2]);
                std::swap(s.reg[rHL], s.reg[rHL2]);
                push_to(next, s);
                continue;
            }
            if (op == 0xEB) { std::swap(s.reg[rDE], s.reg[rHL]); push_to(next, s); continue; }
            if (op == 0xF3 || op == 0xFB || op == 0x00) { push_to(next, s); continue; }
            // the stores through a register that is SP + k
            if (x == 1 && y == 6) store_through(d.pfx ? hl : rHL, d.pfx ? d.d : 0, false);          // LD (HL),r
            else if (x == 0 && z == 6 && y == 6) store_through(d.pfx ? hl : rHL, d.pfx ? d.d : 0, false);
            else if (x == 0 && (z == 4 || z == 5) && y == 6) store_through(d.pfx ? hl : rHL, d.pfx ? d.d : 0, false);
            else if (x == 0 && z == 2 && q == 0 && p == 0) store_through(rBC, 0, false);
            else if (x == 0 && z == 2 && q == 0 && p == 1) store_through(rDE, 0, false);
            // everything else: by the table
            set_other(e.writes);
            push_to(next, s);
            continue;
        }
        if (d.cb) {
            if (d.pfx) {
                if (x != 1) store_through(hl, d.d, false);
            } else if (z == 6 && x != 1) {
                store_through(rHL, 0, false);
            }
            set_other(e.writes);
            push_to(next, s);
            continue;
        }
        // ED
        {
            if (x == 1 && z == 5) {   // RETN / RETI
                const Tag t = cell_tag(s.sp);
                if (t.k != Ra) { fail("RETN/RETI that does not read the return address"); break; }
                note_exit(s, s.sp + 2);
                continue;
            }
            if (!e.plain) { fail("an instruction the proof does not model (LD SP,(nn), JP (C))"); break; }
            if (op == 0x8A) {   // PUSH nn
                s.sp -= 2;
                erase_cells(s, s.sp, s.sp + 1);
                push_to(next, s);
                continue;
            }
            const bool ld_block = (x == 2 && y >= 4 && z == 0) || op == 0xA4 || op == 0xA5 || op == 0xAC || op == 0xB4 || op == 0xB6 || op == 0xB7 || op == 0xBC;
            const bool in_block = x == 2 && y >= 4 && z == 2;
            if ((ld_block && s.reg[rDE].k == SpRel) || (in_block && s.reg[rHL].k == SpRel)) { fail("a block write through SP + k"); break; }
            if (x == 1 && z == 7 && (y == 4 || y == 5)) store_through(rHL, 0, false);   // RRD / RLD
            set_other(e.writes);
            push_to(next, s);
        }
    }
    c.active.erase(entry);
    if (failed) { out.why = why; return out; }
    if (!have_exit) { out.why = "no path leaves by a return"; return out; }
    out.ok        = true;
    out.exit_sp   = exit_sp;
    out.writes    = writes;
    out.restores  = restores;
    out.touch_top = touch_top;
    out.closure.assign(closure.begin(), closure.end());
    if (ra_off == 0) c.memo[entry] = out;
    return out;
}

}  // namespace

CallProof prove_call(uint16_t call_pc, const DisasmReadFn& code, const CanStopFn& can_stop, ProofLimits limits) {
    CallProof r;
    const uint8_t op = code(call_pc);
    const unsigned x = op >> 6, z = op & 7;
    const bool is_call = op == 0xCD || (x == 3 && z == 4) || (x == 3 && z == 7);
    if (!is_call) { r.why = "not a CALL"; return r; }
    const bool rst = x == 3 && z == 7;
    const uint16_t target = rst ? static_cast<uint16_t>(op & 0x38) : static_cast<uint16_t>(code(static_cast<uint16_t>(call_pc + 1)) | (code(static_cast<uint16_t>(call_pc + 2)) << 8));
    r.fall_through = (rst && op == 0xCF) ? static_cast<uint16_t>(call_pc + 2) : static_cast<uint16_t>(call_pc + (rst ? 1 : 3));
    if (can_stop && !can_stop(target)) { r.why = "the callee is in memory the target cannot stop in"; return r; }
    Ctx c{code, can_stop, limits, 0, {}, {}, 0};
    const Summary s = analyze(c, target, 1);
    if (!s.ok) { r.why = s.why; return r; }
    r.proved   = true;
    r.sp_delta = s.exit_sp - 2;
    r.closure  = s.closure;
    return r;
}

FrameProof prove_frame_exit(uint16_t pc, int ra_off, const DisasmReadFn& code, const CanStopFn& can_stop, ProofLimits limits) {
    FrameProof r;
    if (ra_off < 0 || ra_off > 0x400) { r.why = "the frame's slot is not near SP"; return r; }
    Ctx c{code, can_stop, limits, 0, {}, {}, 0};
    const Summary s = analyze(c, pc, 1, ra_off);
    if (!s.ok) { r.why = s.why; return r; }
    r.proved  = true;
    r.closure = s.closure;
    return r;
}

}} // namespace jnext::dbg
