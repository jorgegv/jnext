#pragma once
#include <cstdint>
#include <functional>
#include <string>

struct DisasmLine {
    uint16_t addr;           // address of instruction
    uint8_t  bytes[4];       // the first (up to) 4 raw bytes, for display
    int      byte_count;     // the instruction's true length: 1-4, more for a DD/FD prefix chain
    char     mnemonic[64];   // null-terminated mnemonic string
};

/// Read callback: reads one byte from the given address.
using DisasmReadFn = std::function<uint8_t(uint16_t)>;

/// Disassemble one instruction at `addr`.
/// Returns the DisasmLine. `addr` is NOT modified (caller advances by byte_count).
DisasmLine disasm_one(uint16_t addr, DisasmReadFn read_fn);

/// Get instruction length at addr without full disassembly (faster).
int instruction_length(uint16_t addr, DisasmReadFn read_fn);

/// Returns true if the instruction at addr is a Z80N extension (`ED` + one of the opcodes
/// the Next adds: NEXTREG, MUL, PUSH nn, ...). A plain Z80 (skoolkit's) does not decode these.
bool is_z80n_extension(uint16_t addr, DisasmReadFn read_fn);

/// Core 3.03.03 decode mode (--experimental-core-30303): `ED C7 n` is NEXTREG A,n (3 bytes).
/// Off: a 2-byte NOP. Set by Emulator::init(); read by the disassembler and the trace length.
void disasm_set_core30303(bool on);
bool disasm_core30303();

/// Returns true if the instruction at addr is CALL-like (CALL nn, CALL cc,nn, RST n, DJNZ).
/// Used by step-over to decide whether to set a one-shot breakpoint.
bool is_call_like(uint16_t addr, DisasmReadFn read_fn);

/// Returns true if the instruction at addr is a RET-like (RET, RET cc, RETI, RETN).
/// Used by step-out.
bool is_ret_like(uint16_t addr, DisasmReadFn read_fn);
