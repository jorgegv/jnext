#include "debug/source_step_walk.h"

#include <algorithm>
#include <set>

namespace jnext { namespace dbg {

namespace {

enum class Kind : uint8_t {
    Plain,
    Call,       // CALL nn
    CallCc,     // CALL cc,nn
    Rst,        // RST p
    Ret,        // RET, RET cc, RETI, RETN
    JpReg,      // JP (HL)/(IX)/(IY)
    JpC,        // JP (C)
    Store,      // PUSH qq/IX/IY/nn, EX (SP),HL/IX/IY
    Endless,    // a DD/FD chain with no end
};

struct Insn {
    Kind     kind = Kind::Plain;
    uint8_t  op = 0;        // the opcode byte after the DD/FD chain
    bool     prefixed = false;
};

// The class of the instruction at `a`. A DD/FD chain is skipped: the CPU runs the chain and its opcode
// as one instruction, and for every opcode this walk cares about the prefix changes only the register.
Insn decode(uint16_t a, const DisasmReadFn& code) {
    Insn i;
    uint32_t n = 0;
    for (;;) {
        const uint8_t b = code(a);
        if (b != 0xDD && b != 0xFD) break;
        if (++n > 0xFFFF) { i.kind = Kind::Endless; return i; }
        a = static_cast<uint16_t>(a + 1);
    }
    i.prefixed = n != 0;
    const uint8_t op = code(a);
    i.op = op;
    if (op == 0xED) {
        const uint8_t op2 = code(static_cast<uint16_t>(a + 1));
        if (op2 == 0x98) i.kind = Kind::JpC;
        else if ((op2 & 0xC7) == 0x45) i.kind = Kind::Ret;      // RETN and its aliases, RETI ($4D)
        else if (op2 == 0x8A) i.kind = Kind::Store;             // PUSH nn (Z80N)
        return i;
    }
    if (op == 0xCD) i.kind = Kind::Call;
    else if ((op & 0xC7) == 0xC4) i.kind = Kind::CallCc;
    else if ((op & 0xC7) == 0xC7) i.kind = Kind::Rst;
    else if (op == 0xC9 || (op & 0xC7) == 0xC0) i.kind = Kind::Ret;
    else if (op == 0xE9) i.kind = Kind::JpReg;
    else if ((op & 0xCF) == 0xC5 || op == 0xE3) i.kind = Kind::Store;
    return i;
}

bool call_like(Kind k) { return k == Kind::Call || k == Kind::CallCc || k == Kind::Rst; }
bool indirect(Kind k) { return k == Kind::Ret || k == Kind::JpReg || k == Kind::JpC || k == Kind::Endless; }

bool observed(Kind k, WalkObserve mode) {
    if (indirect(k)) return true;
    if (mode == WalkObserve::Indirect) return false;
    if (call_like(k)) return true;
    return mode == WalkObserve::FramesAndStores && k == Kind::Store;
}

// Up to three addresses: the Into set, plus the esxDOS return of RST $08.
struct Succ {
    uint16_t addr[3] = {};
    int n = 0;
    bool unknowable = false;
    const char* why = "";
    void add(uint16_t a) {
        for (int i = 0; i < n; ++i) if (addr[i] == a) return;
        if (n < 3) addr[n++] = a;
    }
};

Succ successors(const Z80Registers& r, const Insn& in, const DisasmReadFn& code, const DisasmReadFn& data,
                const std::function<uint8_t(uint8_t)>& nextreg) {
    Succ s;
    const StepSuccessors ss = step_successors(r, code, data, StepKind::Into, nextreg);
    if (ss.status == StepSuccessors::Status::Unknowable) {
        s.unknowable = true;
        s.why = ss.why;
        return s;
    }
    for (uint8_t i = 0; i < ss.count; ++i) s.add(ss.addr[i]);
    // RST $08 is esxDOS: it returns past its DEFB function byte. The DEFB is data, never decoded.
    if (in.kind == Kind::Rst && !in.prefixed && in.op == 0xCF) s.add(static_cast<uint16_t>(r.PC + 2));
    return s;
}

struct Walker {
    const DisasmReadFn& code;
    const DisasmReadFn& data;
    const std::function<uint8_t(uint8_t)>& nextreg;
    const std::function<WalkSite(uint16_t)>& site;
    WalkObserve observe;
    WalkLimits lim;

    std::set<uint16_t> visited;
    std::set<uint16_t> stops;
    std::vector<uint16_t> opaque;
    size_t total = 0;
    bool overflow = false;

    // Is `a` (a successor) a stop, or to be explored? Explore: pushed on `work` when new.
    void reach(uint16_t a, std::vector<uint16_t>& work, std::vector<uint16_t>& fresh) {
        if (site(a) == WalkSite::Boundary) { stops.insert(a); return; }
        if (visited.insert(a).second) { work.push_back(a); fresh.push_back(a); }
    }

    // Explore the callee at `target` on its own budget. True: it fit, and its stops are merged.
    bool explore_callee(uint16_t target) {
        std::set<uint16_t> saved_stops = stops;
        std::vector<uint16_t> work, fresh;
        const size_t base_total = total;
        stops.clear();
        reach(target, work, fresh);
        bool fit = true;
        size_t used = 0;
        while (!work.empty() && !overflow) {
            const uint16_t a = work.back();
            work.pop_back();
            ++used;
            ++total;
            if (used > lim.callee_budget) { fit = false; break; }
            if (total > lim.max_instructions) { overflow = true; break; }
            const Insn in = decode(a, code);
            if (observed(in.kind, WalkObserve::Indirect)) { stops.insert(a); continue; }
            Z80Registers r{};
            r.PC = a;
            const Succ s = successors(r, in, code, data, nextreg);
            for (int i = 0; i < s.n; ++i) reach(s.addr[i], work, fresh);
        }
        if (!fit || overflow) {
            for (uint16_t f : fresh) visited.erase(f);
            total = base_total;
            stops = std::move(saved_stops);
            return false;
        }
        stops.insert(saved_stops.begin(), saved_stops.end());
        return true;
    }
};

} // namespace

bool successors_need_registers(uint16_t addr, const DisasmReadFn& code) {
    return indirect(decode(addr, code).kind);
}

bool walk_observes(uint16_t addr, const DisasmReadFn& code, WalkObserve observe) {
    return observed(decode(addr, code).kind, observe);
}

StepWalk walk_statement(const Z80Registers& live, const DisasmReadFn& code, const DisasmReadFn& data,
                        const std::function<uint8_t(uint8_t)>& nextreg,
                        const std::function<WalkSite(uint16_t)>& site,
                        WalkObserve observe, WalkLimits limits) {
    StepWalk out;
    const uint16_t pc = live.PC;
    const Insn first = decode(pc, code);
    const bool framed = observe != WalkObserve::Indirect;
    if (framed && observed(first.kind, observe)) {
        out.status = StepWalk::Status::ObserveAtPc;
        return out;
    }

    Walker w{code, data, nextreg, site, observe, limits, {}, {}, {}, 0, false};
    // An indirect instruction at PC is resolved from the live registers; a path back to it, with
    // other registers, must reach it again so that it becomes a stop.
    if (!indirect(first.kind)) w.visited.insert(pc);

    std::vector<uint16_t> work, fresh;
    // Expand one instruction: the successors that continue the statement go to `work`; in Indirect
    // mode a call's callee is explored on its own budget.
    auto expand = [&](uint16_t a, const Z80Registers& regs, const Insn& in) -> bool {
        const Succ s = successors(regs, in, code, data, nextreg);
        if (s.unknowable) { out.status = StepWalk::Status::Unknowable; out.why = s.why; return false; }
        if (!call_like(in.kind)) {
            for (int i = 0; i < s.n; ++i) w.reach(s.addr[i], work, fresh);
            return true;
        }
        // A call: the successors that are not the fall-through are the callee; the rest continue.
        const uint16_t fall = static_cast<uint16_t>(a + instruction_length(a, code));
        for (int i = 0; i < s.n; ++i) {
            const uint16_t t = s.addr[i];
            const bool is_callee = in.kind == Kind::Call ? true
                : in.kind == Kind::Rst ? (t == static_cast<uint16_t>(in.op & 0x38))
                : (t != fall || s.n == 1);
            if (!is_callee) { w.reach(t, work, fresh); continue; }
            if (site(t) == WalkSite::Boundary) { w.stops.insert(t); continue; }
            if (!w.explore_callee(t)) {
                if (w.overflow) return true;
                w.stops.insert(a);
                w.opaque.push_back(a);
                if (a == pc) { out.status = StepWalk::Status::ObserveAtPc; }
            }
        }
        return true;
    };

    {
        if (!expand(pc, live, first)) return out;
        if (out.status == StepWalk::Status::ObserveAtPc) {
            out.stops.clear();
            out.opaque_calls = w.opaque;
            return out;
        }
    }
    while (!work.empty() && !w.overflow) {
        const uint16_t a = work.back();
        work.pop_back();
        if (++w.total > limits.max_instructions) { w.overflow = true; break; }
        const Insn in = decode(a, code);
        if (observed(in.kind, observe)) { w.stops.insert(a); }
        else {
            Z80Registers r{};
            r.PC = a;
            if (!expand(a, r, in)) return out;
        }
        if (w.stops.size() > limits.max_stops) { w.overflow = true; break; }
    }
    if (w.overflow || w.stops.size() > limits.max_stops) {
        out.status = StepWalk::Status::Overflow;
        return out;
    }
    out.stops.assign(w.stops.begin(), w.stops.end());
    out.opaque_calls = w.opaque;
    std::sort(out.opaque_calls.begin(), out.opaque_calls.end());
    return out;
}

FrameFate frame_fate(uint16_t pc, uint16_t sp, uint16_t slot, uint16_t w0, uint16_t word_at_slot) {
    // The stack's order, with the 16-bit wrap: a slot at $FFFE is below SP = $0000.
    const int16_t d = static_cast<int16_t>(static_cast<uint16_t>(sp - slot));
    if (d < 0) return FrameFate::Open;
    if (pc == w0) return FrameFate::Ended;
    if (d > 0) return pc == word_at_slot ? FrameFate::Ended : FrameFate::Consumed;
    return FrameFate::Open;
}

bool source_step_reached(Debugger::SourceStep kind, const SourceLocation& start, const SourceLocation* now,
                         size_t depth, size_t start_depth) {
    const bool moved = now && !SourceMap::same_position(start, *now);
    switch (kind) {
        case Debugger::SourceStep::Into: return moved;
        case Debugger::SourceStep::Over: return moved && depth <= start_depth;
        case Debugger::SourceStep::Out:  return now != nullptr && depth < start_depth;
        case Debugger::SourceStep::Back:
        case Debugger::SourceStep::ReverseContinue: break;   // never a forward step
    }
    return false;
}

}} // namespace jnext::dbg
