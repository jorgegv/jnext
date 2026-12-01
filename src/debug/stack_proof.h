#pragma once
// Does a routine return to the instruction after its CALL? A static proof over the routine's own bytes (GH #591).
//
// A target with no watchpoints (dezogif_ng) cannot watch a call's return slot, so a source step single-steps every CALL, RET, PUSH and
// EX (SP) it meets: two round trips each, about 70-300 ms apiece on a real Next. The proof lets the step run a CALL whose callee is
// PROVED to come back to the fall-through inside one leg: the callee is then a plain instruction of the statement.
//
// The proof is an abstract interpretation of the callee from its entry, with the stack pointer relative to the SP at entry (where [SP] is
// the return address, `RA`). A register pair holds a tag: unknown, RA (a copy of the return address), a constant, or SP + k; a stack word
// holds the same. Every instruction is decoded, its SP effect and the register pairs it writes come from one table
// (checked against jnext's own Z80Cpu over every opcode, stack_proof_test). A routine is PROVED when every path that ends leaves by a
// RET (RET cc, RETI, RETN) whose stack word is RA, or by JP (rr) with rr holding RA, all at the same stack depth. Anything the table
// does not model, a join of two paths at different depths, an indirect jump on anything but RA, a recursion or a bound exceeded is NOT
// proved, and the step falls back to the exact path that single-steps the call.
//
// What the proof does not see, said plainly: a store through a pointer it does not track (a register that is not SP + k) that lands on
// the routine's own return address or code. The local step follows the real RET there; the remote leg runs to its response timeout and
// ends the step with a warning (the divergence class the owner accepted for a target without watchpoints).
//
// Pure: every byte comes through the reader.
#include "debug/disasm.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <vector>

namespace jnext { namespace dbg {

struct ProofLimits {
    size_t max_insns      = 16384;   // instructions analysed, summing every routine of one proof
    size_t max_code_bytes = 4096;    // distinct code bytes of one proof's closure
    int    max_depth      = 8;       // nested CALLs
};

struct CallProof {
    bool                  proved = false;
    const char*           why = "";           // not proved: the reason
    uint16_t              fall_through = 0;   // the address after the CALL
    int                   sp_delta = 0;       // SP at the fall-through minus SP before the CALL (0 for a plain routine)
    std::vector<uint16_t> closure;            // every instruction address the routine and its callees can execute, ascending, unique
};

/// May an instruction at `a` run (and be left by a CALL into it) without the proof treating it as opaque? Memory the target cannot place
/// a stop in (ROM, a stub's pages) is not analysed: a CALL into it is assumed to return, as the step's existing rule for such calls.
using CanStopFn = std::function<bool(uint16_t)>;

/// The CALL / CALL cc / RST at `call_pc` (RST $08 is the esxDOS call: it returns two bytes on).
CallProof prove_call(uint16_t call_pc, const DisasmReadFn& code, const CanStopFn& can_stop = {}, ProofLimits limits = {});

struct FrameProof {
    bool                  proved = false;
    const char*           why = "";
    std::vector<uint16_t> closure;   // every instruction address the rest of the frame can execute
};

/// The rest of the routine that the code at `pc` belongs to: every path that ends leaves by a RET (or JP (rr) on a pair holding the return
/// address) whose stack word is the return address stored `ra_off` bytes above the SP now (a frame's slot minus SP). The registers at
/// `pc` are unknown (only a value derived from SP inside the proof is followed), so a routine that keeps SP + k in a register
/// across `pc` (sdcc's frame pointer) is not proved. Bounds as prove_call.
FrameProof prove_frame_exit(uint16_t pc, int ra_off, const DisasmReadFn& code, const CanStopFn& can_stop = {}, ProofLimits limits = {});

/// Can the instruction at `a` change what the CPU's address space maps (so that the bytes the proof read are not the bytes that run)? Any
/// OUT / OUTI / OTIR / OUTINB (the port is not known statically: 0x7FFD, 0xDFFD, 0x1FFD, 0x243B can page) and NEXTREG with an immediate
/// register in $50-$57 (the MMU slots), $8E or $8F (paging modes). The proof refuses a routine that has one, and the walk does not run a
/// proved call in a statement that has one.
bool may_change_mapping(uint16_t a, const DisasmReadFn& code);

/// What one instruction does to the stack pointer and the register pairs, for the oracle rows: the register pairs written (a bit mask of
/// kAF kBC kDE kHL kIX kIY, kShadow for the shadow set / everything) and the SP change (a multiple of 2) when it is a plain instruction.
enum : unsigned { kAF = 1, kBC = 2, kDE = 4, kHL = 8, kIX = 16, kIY = 32, kShadow = 64 };
struct InsnEffect {
    unsigned writes = 0;       // register pairs the instruction may change
    int      sp = 0;           // SP after minus SP before, when `plain`
    bool     plain = true;     // false: a branch, a call/return, or an instruction the proof does not model (LD SP,nn ...)
    unsigned length = 1;
};
InsnEffect insn_effect(uint16_t a, const DisasmReadFn& code);

}} // namespace jnext::dbg
