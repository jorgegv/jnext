// The call stack of a facade over a target (epic #486, R3.4): there is no tracker on a machine
// that is not in-process, so the frames are rebuilt from the target's stack at each stop by the
// pure walk of stack_walk.h. See the developer guide, 3.9.5.5.

#include "debug/debugger.h"
#include "debug/debugger_impl.h"
#include "debug/stack_walk.h"
#include "debug/variable_store.h"

namespace jnext {
namespace dbg {

// The walk's input for the stop the target is at: registers, ROM check, C anchors. No prefetch hint.
StackWalkInput Debugger::Impl::walk_input() {
    const Z80Registers r = target.registers();
    std::array<SlotInfo, 8> slots{};
    const bool have_slots = serves(Capability::MmuSlots);
    if (have_slots) slots = target.mmu_slots();

    StackWalkInput in;
    in.sp = r.SP;
    in.pc = r.PC;
    in.read = [this](uint16_t a, uint8_t* b) {
        const auto e = self->peek(MemSpace::cpu(), a, 1, b);
        return e.status == Result::Ok && e.value == 1;
    };
    in.in_rom = [slots, have_slots](uint16_t a) {
        if (!have_slots) return false;
        const SlotInfo& s = slots[a >> 13];
        return s.is_rom || s.space.kind == MemSpace::Kind::Rom;
    };
    in.caller_space = [this](uint16_t pc) { return self->source_page(pc); };

    // The exact part: the return slots of the C frames the map knows (`fp + 2`), newest first.
    const SourceMap* map = live_sources();
    const auto store = map ? map->variables() : nullptr;
    if (store) {
        for (const Debugger::CFrame& f : self->c_frames()) {
            if (f.function < 0 || f.how == Debugger::CFrame::Base::Unknown) break;
            in.c_slots.push_back(static_cast<uint16_t>(f.fp + 2));
        }
        in.c_function_entry = [this, store](uint16_t a) -> std::optional<uint16_t> {
            const auto loc = store->locate(SourceAddress{self->source_page(a), a});
            if (!loc || loc->function < 0) return std::nullopt;
            const CFunction& fn = store->functions()[static_cast<size_t>(loc->function)];
            if (!fn.entry.resolved) return std::nullopt;
            return fn.entry.at.address;
        };
        for (const CFunction& fn : store->functions())
            if (fn.name == "main" && fn.entry.resolved) {
                in.c_main_entry = fn.entry.at.address;
                break;
            }
    }

    return in;
}

const std::vector<CallFrame>& Debugger::Impl::remote_call_stack() {
    // The machine runs: the last stop's frames, a stale snapshot, with no read.
    if (!paused_now()) return rcs_frames;
    // No SP or PC is known (the Core registers are invalid: a stub with no program loaded): there is nothing to walk from.
    if (!serves(Capability::Memory) || !self->register_validity().valid(RegisterValidity::Field::Core)) {
        rcs_frames.clear();
        rcs_valid = false;
        return rcs_frames;
    }
    // At most one rebuild per (resume, revision): a resume, a poke or a register write moves one.
    if (rcs_valid && rcs_gen == remote_resume_gen && rcs_rev == state_revision) return rcs_frames;

    StackWalkInput in = walk_input();

    in.prefetch = [this](const std::vector<std::pair<uint16_t, uint16_t>>& ranges) {
        target.prefetch_cpu(ranges);
    };

    // One burst for the stack window the walk scans, one more for the bytes before each return
    // address it may find there (the walk asks through `in.prefetch`).
    const uint32_t floor = in.c_slots.empty() ? in.sp : static_cast<uint32_t>(in.c_slots.back()) + 2;
    target.prefetch_cpu({{static_cast<uint16_t>(floor), static_cast<uint16_t>(STACK_WALK_SCAN_BYTES + 2)}});

    rcs_frames = walk_stack(in);
    rcs_valid  = true;
    rcs_gen    = remote_resume_gen;
    rcs_rev    = state_revision;
    return rcs_frames;
}

// The innermost frame only (Step Out uses nothing else), read lazily: no prefetch hint, no window burst, and the
// panels' cache is left alone. The full walk's newest frame when this stop already has it (nothing is read then).
std::optional<CallFrame> Debugger::Impl::remote_innermost_frame() {
    if (!paused_now()) return rcs_frames.empty() ? std::nullopt : std::optional<CallFrame>(rcs_frames.back());
    if (!serves(Capability::Memory) || !self->register_validity().valid(RegisterValidity::Field::Core)) return std::nullopt;
    if (rcs_valid && rcs_gen == remote_resume_gen && rcs_rev == state_revision)
        return rcs_frames.empty() ? std::nullopt : std::optional<CallFrame>(rcs_frames.back());
    StackWalkInput in = walk_input();
    in.max_frames = 1;
    const std::vector<CallFrame> f = walk_stack(in);
    if (f.empty()) return std::nullopt;
    return f.back();
}

}  // namespace dbg
}  // namespace jnext
