#pragma once

#include <cstdint>

/// The position of SP on the stack, for ordering against a stack CELL (a call's slot, a stored copy):
/// SP = $0000 is the top of an EMPTY stack at the end of memory, i.e. $10000, above every cell. Only
/// this one wrap is modelled and every other order stays the plain unsigned one, so a far stack switch
/// (main stack at $FFxx, an ISR stack at $6000) keeps its frames in both directions. A stack that
/// straddles $FFFF/$0000 is out of scope. One helper for the call-stack tracker and the remote
/// leg fate (frame_fate), so that they cannot disagree.
inline uint32_t stack_pos(uint16_t sp) { return sp ? sp : 0x10000u; }
