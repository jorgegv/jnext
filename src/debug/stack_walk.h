#pragma once
// The call stack of a machine the debugger did not watch run: found by walking the stack at a stop.
//
// CallStack::reconstruct() does the same for a tracker switched on mid-run, and is wrong on
// compiled C: it takes 0xFF (RST $38) for a call whenever the byte before a data word reads 0xFF
// (erased and unmapped memory do), it steps by words so an odd SP misses every even-addressed
// return, and it keeps the stale return addresses finished calls leave behind. walk_stack() is
// byte-granular, never takes RST $38, anchors on the exact return slots the C frame chain gives,
// drops the stale ones, and ends at the call that entered `main`. Pure: every byte comes through
// the callbacks.
#include "debug/call_stack.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <utility>
#include <vector>

namespace jnext { namespace dbg {

struct StackWalkInput {
    uint16_t sp = 0;
    uint16_t pc = 0;
    /// One byte of the CPU view; false = unreadable (ends the scan, the frames found are kept).
    std::function<bool(uint16_t addr, uint8_t* out)> read;
    /// The slot that holds `addr` is ROM now. Asked BEFORE the bytes at `addr` are read.
    std::function<bool(uint16_t addr)> in_rom;
    /// The entry address of the C function that holds `addr`, if any (the stale-return rule).
    std::function<std::optional<uint16_t>(uint16_t addr)> c_function_entry;
    /// Exact return slots from the C frame chain (fp + 2), newest first.
    std::vector<uint16_t> c_slots;
    /// The C program's `main`: the walk ends at the frame that enters it.
    std::optional<uint16_t> c_main_entry;
    /// The backend's prediction of what supplies the caller's instruction (CallFrame::caller_space);
    /// unset, it stays unrecorded.
    std::function<jnext::dbg::MemSpace(uint16_t caller_pc)> caller_space;
    /// Optional: called once, before the heuristic scan, with the (start, length) ranges the scan
    /// is about to read for every word of the window that a ROM check lets through (the bytes
    /// before each possible return address). Not called when there are none. A hint only: a
    /// target that pays a round trip per read fetches them in one burst.
    std::function<void(const std::vector<std::pair<uint16_t, uint16_t>>&)> prefetch;
    /// Stop after this many frames (the NEWEST ones: the walk finds them newest first). 0 = CallStack::MAX_DEPTH.
    /// With 1 the result is exactly the full walk's newest frame, read lazily: nothing is read for the
    /// frames that are not wanted.
    size_t max_frames = 0;
};

/// The heuristic scan covers this many bytes from its floor.
constexpr size_t STACK_WALK_SCAN_BYTES = 256;

/// Frames OLDEST first, every one `reconstructed`, at most CallStack::MAX_DEPTH (the newest kept).
/// `sp_at_call` is where the return address lies NOW (a routine that moved it is reported there).
/// SP = $0000 is an empty stack at the end of memory (stack_order.h's model); a scan from $0000 is the
/// RAM-at-$0000 heuristic (SWK-09), both stated there.
/// Rules, in order:
///  1. `c_slots`: for each slot the word is a return address when a CALL precedes it (CALL tested
///     first) or an RST other than $38 does; any other slot yields nothing. With C slots the scan
///     floor is the oldest slot + 2, else `sp`. A slot in ROM (`in_rom`) ends the part, unread.
///  2. Scan byte by byte from the floor over STACK_WALK_SCAN_BYTES, never past 0xFFFF. A candidate
///     whose caller lies in ROM is rejected unless `pc` does. After an accepted word at `a` the next
///     candidate is `a + 2`. A slot in ROM ends the scan, unread.
///  3. A candidate whose return address lies in the same C function as the newer frame's is stale
///     and rejected, unless the candidate's own CALL enters that function (recursion).
///  4. The frame whose CALL target is `c_main_entry` is the last one emitted.
/// With `max_frames` = N the result is the newest N frames of the full walk: frames are emitted newest first
/// and nothing before an emit depends on later bytes (the stale rule needs a newer frame, rule 4 only ends the walk).
std::vector<CallFrame> walk_stack(const StackWalkInput& in);

}} // namespace jnext::dbg
