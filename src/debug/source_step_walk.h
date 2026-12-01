#pragma once
// The pure half of a remote source step: the static walk that finds where a statement can end,
// the fate of a call frame at a stop, and the boundary test the local and the remote step share.
//
// A remote machine cannot be single-stepped cheaply, so a source step runs it between breakpoints
// placed at the addresses where the step could end. Those addresses come from walking the code
// from the PC, instruction by instruction, with `step_successors()` (where the CPU can go after one
// instruction). Pure: no machine, no port read; every byte comes through the readers passed in.
//
// A walk is never cached: the code under a statement may change, so each leg walks live memory.
#include "debug/debugger.h"
#include "debug/disasm.h"
#include "debug/source_map.h"
#include "debug/step_successors.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <vector>

namespace jnext { namespace dbg {

/// The facade's verdict on an address the walk reaches.
enum class WalkSite : uint8_t {
    Explore,    // part of the statement (or unmapped code): keep walking through it
    Boundary,   // the step may end here: stop the walk and report the address
};

/// Which instructions the walk hands back to the engine instead of walking through.
enum class WalkObserve : uint8_t {
    Indirect,         // RET family, JP (HL)/(IX)/(IY), JP (C): the target depends on registers
    Frames,           // Indirect + CALL, CALL cc, RST
    FramesAndStores,  // Frames + PUSH qq/IX/IY/nn and EX (SP),HL/IX/IY
};

struct WalkLimits {
    size_t max_instructions = 2048;   // explored in all: more is Overflow
    size_t callee_budget    = 512;    // one callee's exploration (Indirect mode): more makes the CALL opaque
    size_t max_stops        = 16;     // more is Overflow
};

/// A target with no watchpoints runs a CALL whose callee is PROVED to return to the fall-through (stack_proof.h) inside one leg, and
/// walks a PUSH instead of stopping at it while the newest frame's return slot is provably untouched. Given to walk_statement for a
/// walk in Frames / FramesAndStores mode; ignored in Indirect mode.
struct ProvedCall {
    uint16_t              call_pc = 0;
    uint16_t              fall_through = 0;
    int                   sp_delta = 0;       // SP at the fall-through minus SP before the CALL
    std::vector<uint16_t> closure;            // every address the callee can execute
};
struct StackModel {
    uint16_t sp = 0;                 // the live SP at the walk's start
    bool     have_slot = false;
    uint16_t slot = 0;               // the newest frame's return slot
    bool     callee_ends = false;    // a callee's own source lines can end the step (Into; Over and Out at a depth where one more call level still ends it):
                                     // a callee address that is a source boundary refuses the proof (the step must stop there)
    /// The proof of the CALL / RST at `call_pc`; false: observe it as before.
    std::function<bool(uint16_t call_pc, ProvedCall& out)> proved;
};

struct StepWalk {
    enum class Status : uint8_t {
        Ok,
        ObserveAtPc,   // the instruction at PC is one the engine must single-step and watch
        Unknowable,    // the instruction at PC cannot be resolved (JP (C)): `why` says so
        Overflow,      // a bound was exceeded: single-step one instruction, then walk again
    };
    Status status = Status::Ok;
    std::vector<uint16_t> stops;          // ascending, unique; empty unless Ok
    std::vector<uint16_t> opaque_calls;   // CALLs whose callee exceeded `callee_budget` (also in `stops`;
                                          // when it is the instruction at PC: ObserveAtPc and only this)
    const char* why = "";                 // Unknowable: user-facing
    std::vector<ProvedCall> proved_calls; // the CALLs the walk runs through (not stops), when a StackModel was given
};

/// Walk the statement at `live.PC`.
///  * `code` reads instruction bytes, `data` the stack word (as step_successors()).
///  * `nextreg` reads a NextREG (may be empty).
///  * `site(a)` is the facade's verdict on every address the walk reaches but the PC itself.
///
/// The instruction at PC: in Frames / FramesAndStores mode, when it is observed the answer is
/// ObserveAtPc and nothing else. Otherwise its successors are resolved from the live registers.
/// Every other reachable instruction that is observed, or whose successors need registers, becomes
/// a stop and is not explored. In Indirect mode a CALL / RST is followed into its callee (the
/// callee's RET is a stop) and its fall-through is never explored; a callee whose exploration
/// exceeds `callee_budget` makes the CALL a stop and an `opaque_calls` entry instead.
StepWalk walk_statement(const Z80Registers& live, const DisasmReadFn& code, const DisasmReadFn& data,
                        const std::function<uint8_t(uint8_t)>& nextreg,
                        const std::function<WalkSite(uint16_t)>& site,
                        WalkObserve observe, WalkLimits limits = {}, const StackModel* model = nullptr);

/// Is the instruction at `addr` one the walk hands back in this mode?
bool walk_observes(uint16_t addr, const DisasmReadFn& code, WalkObserve observe);

/// Do the successors of the instruction at `addr` depend on registers or memory (the RET family,
/// JP (HL)/(IX)/(IY), JP (C))? Every other instruction's successors are the same whatever the state.
bool successors_need_registers(uint16_t addr, const DisasmReadFn& code);

enum class FrameFate : uint8_t { Open, Ended, Consumed };

/// What a stop means for the call frame whose return address was stored at `slot` (and is `w0`),
/// with the machine at `pc`, `sp`, and `word_at_slot` read from the slot now.
///  * The stack's order is stack_pos(): SP = $0000 is $10000, above a slot at $FFFE (a CALL made at
///    SP = 0); any other order is the plain unsigned one, so a far stack switch stays Open or Consumed.
///  * sp < slot: Open (a deeper activation, a recursion's own return point included).
///  * sp >= slot and pc == w0: Ended (a RET or JP (r) back to the return point).
///  * sp > slot and pc == word_at_slot: Ended (a RET read the slot and went where it said).
///  * sp > slot otherwise: Consumed (a POP or EX took the slot and the routine goes on).
///  * sp == slot and pc != w0: Open (an in-place read or swap).
FrameFate frame_fate(uint16_t pc, uint16_t sp, uint16_t slot, uint16_t w0, uint16_t word_at_slot);

/// Has a source step reached its boundary? `now` is the mapped position under the PC, or null.
/// Into: the position moved. Over: moved at no deeper a call. Out: a mapped position in a shallower
/// call. The local `Debugger::source_step()` and a remote one both decide with this.
bool source_step_reached(Debugger::SourceStep kind, const SourceLocation& start, const SourceLocation* now,
                         size_t depth, size_t start_depth);

/// A remote source step stops after this many target round trips with no boundary.
constexpr int REMOTE_SOURCE_STEP_LEG_LIMIT = 10000;

}} // namespace jnext::dbg
