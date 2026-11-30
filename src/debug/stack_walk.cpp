#include "debug/stack_walk.h"

#include <algorithm>
#include <set>

namespace jnext { namespace dbg {

namespace {

bool is_call_op(uint8_t op) {
    return op == 0xCD || op == 0xC4 || op == 0xCC || op == 0xD4 || op == 0xDC ||
           op == 0xE4 || op == 0xEC || op == 0xF4 || op == 0xFC;
}
// RST $38 (0xFF) is never a call here: erased and unmapped memory read 0xFF.
bool is_rst_op(uint8_t op) { return (op & 0xC7) == 0xC7 && op != 0xFF; }

struct Walk {
    const StackWalkInput& in;
    std::vector<CallFrame> found;   // newest first
    bool ended = false;             // the main frame was emitted, or the scan hit an unreadable byte
    uint16_t newest_ret = 0;        // the return address of found.back()

    bool full() const {
        const size_t limit = in.max_frames != 0 ? std::min<size_t>(in.max_frames, CallStack::MAX_DEPTH) : CallStack::MAX_DEPTH;
        return found.size() >= limit;
    }

    bool byte(uint16_t a, uint8_t* v) {
        if (in.read && in.read(a, v)) return true;
        ended = true;
        return false;
    }
    bool word(uint16_t a, uint16_t* w) {
        uint8_t lo = 0, hi = 0;
        if (!byte(a, &lo) || !byte(static_cast<uint16_t>(a + 1), &hi)) return false;
        *w = static_cast<uint16_t>(lo | (hi << 8));
        return true;
    }
    // A stack word never lives in ROM: a return address cannot be pushed there (SP = $0000 on a
    // machine with ROM at $0000 is an empty stack, not the ROM's first bytes).
    bool slot_ok(uint16_t a) const {
        return !in.in_rom || (!in.in_rom(a) && !in.in_rom(static_cast<uint16_t>(a + 1)));
    }
    // May the instruction at `caller` be read? ROM callers are rejected unless the PC is in ROM.
    bool readable_caller(uint16_t caller) const {
        if (!in.in_rom) return true;
        return !in.in_rom(caller) || in.in_rom(in.pc);
    }

    // The frame whose return address `w` lies at `slot`, if a CALL or RST precedes it.
    bool frame_at(uint16_t w, uint16_t slot, CallFrame* f) {
        const uint16_t call_at = static_cast<uint16_t>(w - 3);
        if (readable_caller(call_at)) {
            uint8_t op = 0;
            if (!byte(call_at, &op)) return false;
            if (is_call_op(op)) {
                uint16_t target = 0;
                if (!word(static_cast<uint16_t>(w - 2), &target)) return false;
                *f = CallFrame{};
                f->type = CallType::CALL;
                f->caller_pc = call_at;
                f->target_pc = target;
                f->sp_at_call = slot;
                return true;
            }
        }
        const uint16_t rst_at = static_cast<uint16_t>(w - 1);
        if (readable_caller(rst_at)) {
            uint8_t op = 0;
            if (!byte(rst_at, &op)) return false;
            if (is_rst_op(op)) {
                *f = CallFrame{};
                f->type = CallType::RST;
                f->caller_pc = rst_at;
                f->target_pc = op & 0x38;
                f->sp_at_call = slot;
                return true;
            }
        }
        return false;
    }

    // One live call out of an activation: a return address in the same C function as the newer
    // frame's is a finished call's leftover, unless the candidate's own CALL enters that function.
    bool stale(const CallFrame& cand, uint16_t w) const {
        if (found.empty() || !in.c_function_entry) return false;
        const auto fe = in.c_function_entry(w);
        if (!fe) return false;
        const auto fn = in.c_function_entry(newest_ret);
        if (!fn || *fn != *fe) return false;
        return cand.target_pc != *fe;
    }

    void emit(CallFrame f, uint16_t ret) {
        newest_ret = ret;
        if (in.caller_space) f.caller_space = in.caller_space(f.caller_pc);
        f.reconstructed = true;
        found.push_back(f);
        if (in.c_main_entry && f.type == CallType::CALL && f.target_pc == *in.c_main_entry) ended = true;
    }
};

} // namespace

std::vector<CallFrame> walk_stack(const StackWalkInput& in) {
    Walk w{in, {}, false};
    uint32_t floor = in.sp;

    // 1. The exact C part.
    for (uint16_t slot : in.c_slots) {
        if (w.ended || w.full() || !w.slot_ok(slot)) break;
        uint16_t ret = 0;
        if (!w.word(slot, &ret)) break;
        CallFrame f;
        if (w.frame_at(ret, slot, &f)) w.emit(f, ret);
    }
    if (!in.c_slots.empty()) floor = static_cast<uint32_t>(in.c_slots.back()) + 2;

    // 2. The heuristic part, byte by byte, never reading past 0xFFFF.
    if (!w.ended && in.read) {
        const uint32_t last = std::min<uint32_t>(floor + STACK_WALK_SCAN_BYTES - 2, 0xFFFE);
        if (in.prefetch) {
            // What the scan will read: the CALL (3 bytes) or RST (1 byte) before every word's value, but
            // never the callers a ROM check rejects. Read errors only drop a range (the scan reports them).
            std::set<std::pair<uint16_t, uint16_t>> want;
            for (uint32_t a = floor; a <= last; ++a) {
                uint8_t lo = 0, hi = 0;
                if (!w.slot_ok(static_cast<uint16_t>(a)) || !in.read(static_cast<uint16_t>(a), &lo) ||
                    !in.read(static_cast<uint16_t>(a + 1), &hi))
                    continue;
                const uint16_t v = static_cast<uint16_t>(lo | (hi << 8));
                if (w.readable_caller(static_cast<uint16_t>(v - 3))) want.insert({static_cast<uint16_t>(v - 3), 3});
                if (w.readable_caller(static_cast<uint16_t>(v - 1))) want.insert({static_cast<uint16_t>(v - 1), 1});
            }
            if (!want.empty()) in.prefetch(std::vector<std::pair<uint16_t, uint16_t>>(want.begin(), want.end()));
        }
        for (uint32_t a = floor; a <= last && !w.ended && !w.full();) {
            uint16_t ret = 0;
            if (!w.slot_ok(static_cast<uint16_t>(a))) break;
            if (!w.word(static_cast<uint16_t>(a), &ret)) break;
            CallFrame f;
            if (w.frame_at(ret, static_cast<uint16_t>(a), &f) && !w.stale(f, ret)) {
                w.emit(f, ret);
                a += 2;
            } else if (w.ended) {
                break;
            } else {
                a += 1;
            }
        }
    }

    return std::vector<CallFrame>(w.found.rbegin(), w.found.rend());
}

}} // namespace jnext::dbg
