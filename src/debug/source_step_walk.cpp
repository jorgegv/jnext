#include "debug/source_step_walk.h"
#include "debug/stack_order.h"
#include "debug/stack_proof.h"

#include <algorithm>
#include <climits>
#include <map>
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
    int      sp = 0;        // the SP change of a plain instruction: -2 PUSH, +2 POP, else 0
    bool     sp_lost = false;   // LD SP,x / INC SP / DEC SP: the walk no longer knows SP
    bool     ex_sp = false;     // EX (SP),HL/IX/IY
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
        else if (op2 == 0x8A) { i.kind = Kind::Store; i.sp = -2; }   // PUSH nn (Z80N)
        else if (op2 == 0x7B) i.sp_lost = true;                 // LD SP,(nn)
        return i;
    }
    if (op == 0xCD) i.kind = Kind::Call;
    else if ((op & 0xC7) == 0xC4) i.kind = Kind::CallCc;
    else if ((op & 0xC7) == 0xC7) i.kind = Kind::Rst;
    else if (op == 0xC9 || (op & 0xC7) == 0xC0) i.kind = Kind::Ret;
    else if (op == 0xE9) i.kind = Kind::JpReg;
    else if ((op & 0xCF) == 0xC5 || op == 0xE3) i.kind = Kind::Store;
    if ((op & 0xCF) == 0xC5) i.sp = -2;
    else if ((op & 0xCF) == 0xC1 && op != 0xC9) i.sp = 2;
    else if (op == 0xE3) i.ex_sp = true;
    else if (op == 0xF9 || op == 0x31 || op == 0x33 || op == 0x3B) i.sp_lost = true;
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
    const StackModel* model = nullptr;
    const std::set<uint16_t>* refused = nullptr;     // CALLs the closure check turned back into observed ones
    std::map<uint16_t, int> spat;                    // the SP offset (from the live SP) each explored address was reached at
    bool inexact = false;                            // two paths reached an address at different SP offsets
    std::map<uint16_t, ProvedCall> proofs;           // per CALL address: its proof
    std::set<uint16_t> no_proof;

    static constexpr int kUnknown = INT_MIN;

    // The proof of the CALL at `a`, when a model is given and it holds (and was not turned back).
    const ProvedCall* proof_of(uint16_t a) {
        if (!model || !model->proved || observe == WalkObserve::Indirect) return nullptr;
        if (refused && refused->count(a)) return nullptr;
        if (no_proof.count(a)) return nullptr;
        const auto f = proofs.find(a);
        if (f != proofs.end()) return &f->second;
        ProvedCall pc;
        pc.call_pc = a;
        if (!model->proved(a, pc)) { no_proof.insert(a); return nullptr; }
        return &(proofs[a] = std::move(pc));
    }

    // May the walk go through the PUSH at `a` reached at SP offset `sp`: the newest frame's slot is above everything it writes.
    bool push_safe(int sp) const {
        if (!model || !model->have_slot || sp == kUnknown) return false;
        const int64_t pos = static_cast<int64_t>(stack_pos(model->sp)) + sp;
        return pos > 0 && pos <= 0x10000 && pos <= static_cast<int64_t>(stack_pos(model->slot));
    }

    // Is the instruction at `a`, reached at SP offset `sp`, one the engine must see?
    bool obs(const Insn& in, uint16_t a, int sp) {
        if (indirect(in.kind)) return true;
        if (observe == WalkObserve::Indirect) return false;
        if (call_like(in.kind)) return proof_of(a) == nullptr;
        if (observe == WalkObserve::FramesAndStores && in.kind == Kind::Store) return in.ex_sp || !push_safe(sp);
        return false;
    }

    // Is `a` (a successor) a stop, or to be explored? Explore: pushed on `work` when new.
    void reach(uint16_t a, std::vector<uint16_t>& work, std::vector<uint16_t>& fresh, int sp = kUnknown) {
        if (site(a) == WalkSite::Boundary) { stops.insert(a); return; }
        if (visited.insert(a).second) {
            spat[a] = sp;
            work.push_back(a);
            fresh.push_back(a);
        } else if (model) {
            const auto f = spat.find(a);
            if (f != spat.end() && f->second != sp) inexact = true;   // pushes were explored on the strength of one offset
        }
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

namespace {

struct Once {
    StepWalk           walk;
    std::set<uint16_t> visited;
    std::set<uint16_t> stops;
    bool               inexact = false;
};

Once walk_once(const Z80Registers& live, const DisasmReadFn& code, const DisasmReadFn& data,
               const std::function<uint8_t(uint8_t)>& nextreg,
               const std::function<WalkSite(uint16_t)>& site,
               WalkObserve observe, WalkLimits limits, const StackModel* model, const std::set<uint16_t>* refused) {
    Once res;
    StepWalk& out = res.walk;
    const uint16_t pc = live.PC;
    const Insn first = decode(pc, code);
    const bool framed = observe != WalkObserve::Indirect;

    Walker w{code, data, nextreg, site, observe, limits, {}, {}, {}, 0, false, nullptr, nullptr, {}, false, {}, {}};
    w.model   = framed ? model : nullptr;
    w.refused = refused;
    if (framed && w.obs(first, pc, 0)) {
        out.status = StepWalk::Status::ObserveAtPc;
        return res;
    }
    // An indirect instruction at PC is resolved from the live registers; a path back to it, with
    // other registers, must reach it again so that it becomes a stop.
    if (!indirect(first.kind)) { w.visited.insert(pc); w.spat[pc] = 0; }

    std::vector<uint16_t> work, fresh;
    // The SP offset after an instruction (from the offset before it), when it is plain.
    auto sp_after = [&](int sp, const Insn& in) {
        if (!w.model || sp == Walker::kUnknown || in.sp_lost) return Walker::kUnknown;
        return sp + in.sp;
    };
    // Expand one instruction: the successors that continue the statement go to `work`; in Indirect
    // mode a call's callee is explored on its own budget.
    auto expand = [&](uint16_t a, const Z80Registers& regs, const Insn& in, int sp) -> bool {
        const Succ s = successors(regs, in, code, data, nextreg);
        if (s.unknowable) { out.status = StepWalk::Status::Unknowable; out.why = s.why; return false; }
        if (!call_like(in.kind)) {
            const int nsp = sp_after(sp, in);
            for (int i = 0; i < s.n; ++i) w.reach(s.addr[i], work, fresh, nsp);
            return true;
        }
        // A call whose callee is proved to come back: the callee is part of the statement, the walk continues after it.
        if (const ProvedCall* pr = w.proof_of(a)) {
            const int nsp = (w.model && sp != Walker::kUnknown) ? sp + pr->sp_delta : Walker::kUnknown;
            w.reach(pr->fall_through, work, fresh, nsp);
            return true;
        }
        // A call: the successors that are not the fall-through are the callee; the rest continue.
        const uint16_t fall = static_cast<uint16_t>(a + instruction_length(a, code));
        for (int i = 0; i < s.n; ++i) {
            const uint16_t t = s.addr[i];
            const bool is_callee = in.kind == Kind::Call ? true
                : in.kind == Kind::Rst ? (t == static_cast<uint16_t>(in.op & 0x38))
                : (t != fall || s.n == 1);
            if (!is_callee) { w.reach(t, work, fresh, Walker::kUnknown); continue; }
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
        if (!expand(pc, live, first, 0)) return res;
        if (out.status == StepWalk::Status::ObserveAtPc) {
            out.stops.clear();
            out.opaque_calls = w.opaque;
            return res;
        }
    }
    while (!work.empty() && !w.overflow) {
        const uint16_t a = work.back();
        work.pop_back();
        if (++w.total > limits.max_instructions) { w.overflow = true; break; }
        const Insn in = decode(a, code);
        const int sp = w.spat.count(a) ? w.spat[a] : Walker::kUnknown;
        if (w.obs(in, a, sp)) { w.stops.insert(a); }
        else {
            Z80Registers r{};
            r.PC = a;
            if (!expand(a, r, in, sp)) return res;
        }
        if (w.stops.size() > limits.max_stops) { w.overflow = true; break; }
    }
    if (w.overflow || w.stops.size() > limits.max_stops) {
        out.status = StepWalk::Status::Overflow;
        return res;
    }
    out.stops.assign(w.stops.begin(), w.stops.end());
    out.opaque_calls = w.opaque;
    std::sort(out.opaque_calls.begin(), out.opaque_calls.end());
    // The proofs the walk went through: those of the CALLs it reached.
    for (const auto& pr : w.proofs)
        if (w.visited.count(pr.first) || pr.first == pc) out.proved_calls.push_back(pr.second);
    res.visited = w.visited;
    res.stops   = w.stops;
    res.inexact = w.inexact;
    return res;
}

}  // namespace

StepWalk walk_statement(const Z80Registers& live, const DisasmReadFn& code, const DisasmReadFn& data,
                        const std::function<uint8_t(uint8_t)>& nextreg,
                        const std::function<WalkSite(uint16_t)>& site,
                        WalkObserve observe, WalkLimits limits, const StackModel* model) {
    if (!model || observe == WalkObserve::Indirect) return walk_once(live, code, data, nextreg, site, observe, limits, nullptr, nullptr).walk;
    std::set<uint16_t> refused;
    for (int round = 0; round < 16; ++round) {
        Once o = walk_once(live, code, data, nextreg, site, observe, limits, model, &refused);
        if (o.inexact) break;   // two paths disagree on SP: the exact walk
        bool bad = false;
        // The proof read the callee through the mapping the walk starts with: a statement that can change the mapping (OUT, a paging NEXTREG)
        // before the CALL runs other bytes than the ones proved. Every proof of such a statement is refused.
        bool pages = may_change_mapping(live.PC, code);
        for (uint16_t a : o.visited) pages = pages || may_change_mapping(a, code);
        if (pages)
            for (const ProvedCall& pc : o.walk.proved_calls) { refused.insert(pc.call_pc); bad = true; }
        for (const ProvedCall& pc : o.walk.proved_calls) {
            for (uint16_t a : pc.closure) {
                // A deeper activation of the statement's own code, or a stop of the leg, inside the callee, would end the leg wrongly.
                if (o.visited.count(a) || o.stops.count(a) || (model->callee_ends && site(a) == WalkSite::Boundary)) {
                    refused.insert(pc.call_pc);
                    bad = true;
                    break;
                }
            }
        }
        if (!bad) return std::move(o.walk);
    }
    return walk_once(live, code, data, nextreg, site, observe, limits, nullptr, nullptr).walk;
}

FrameFate frame_fate(uint16_t pc, uint16_t sp, uint16_t slot, uint16_t w0, uint16_t word_at_slot) {
    // The stack's order (stack_order.h): SP = $0000 is above a slot at $FFFE.
    const uint32_t at = stack_pos(sp);
    if (at < slot) return FrameFate::Open;
    if (pc == w0) return FrameFate::Ended;
    if (at > slot) return pc == word_at_slot ? FrameFate::Ended : FrameFate::Consumed;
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
