#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "debug/mem_space.h"

struct TraceEntry {
    uint64_t cycle;           // master cycle count
    uint16_t pc;              // PC at start of instruction
    uint16_t af, bc, de, hl;  // main register values before execution
    uint16_t af2, bc2, de2, hl2; // alternate register set
    uint16_t ix, iy, sp;
    uint8_t  opcode_bytes[4]; // raw bytes
    uint8_t  opcode_len;      // the instruction's true length: 1-4, more for a DD/FD prefix
                              // chain (opcode_bytes holds the first 4; the longest is 66)
    // GH #340 (E23-08): WHAT supplied the instruction's first opcode byte, as
    // the read arbiter named it at the M1 (`Mmu::last_m1()`): a
    // `MemSpace::Kind` and its index. kind 0 (Cpu) = none recorded. Taken from
    // the old `int opcode_len`'s upper bytes, so every offset below is unchanged.
    uint8_t  fetch_kind;
    uint8_t  fetch_index;

    /// The fetch identity as a MemSpace (design 4.3).
    jnext::dbg::MemSpace fetch_space() const {
        return jnext::dbg::MemSpace{static_cast<jnext::dbg::MemSpace::Kind>(fetch_kind), fetch_index};
    }
    void set_fetch_space(jnext::dbg::MemSpace s) {
        fetch_kind = static_cast<uint8_t>(s.kind);
        fetch_index = static_cast<uint8_t>(s.index);
    }

    // GH #276 B4 — §4.2 INS-13 / REQ-zrcp-08: what DeZog's ZRCP reverse-step
    // parser reads from a `cpu-history` entry and asserts on when absent
    // (`(SP)=`, `MMU=`), plus the rest of the register file the entry did not
    // carry. +15 bytes of payload (the struct grows 40 -> 56 with alignment).
    // APPENDED, so every existing field keeps its offset. All pre-execution
    // state, like the rest of the entry.
    uint16_t sp_word;         // the word at SP — read with Mmu::peek(), so the
                              // trace perturbs neither a watchpoint nor the +3
                              // floating-bus latch
    uint8_t  i, r;
    uint8_t  im, iff1, iff2;
    uint8_t  mmu[8];          // Mmu::get_effective_page(slot) for slots 0..7
    // GH #280 (owner decision 2026-10-01): bit n set when slot n held ROM
    // (Mmu::is_slot_rom(n)) — what `mmu[n]` alone cannot say, so a reader
    // never has to guess from today's mapping. Fills the tail padding byte:
    // the struct stays 56 bytes.
    uint8_t  rom_slots;
};

/// The entry's instruction as the disassembler spells it, decoded from the bytes the
/// entry recorded (what ran, not what memory holds now). "?" when the instruction is
/// longer than the four bytes kept (a chain of redundant DD/FD prefixes): its tail
/// was not recorded, and a decode would invent operands.
std::string trace_mnemonic(const TraceEntry& e);

/// Determine the byte length of a Z80/Z80N instruction starting at `addr`.
/// `read` is a plain function pointer that reads a byte from memory at the
/// given address; `ctx` is passed through opaquely (e.g. the Mmu instance).
/// Raw pointer instead of std::function: this runs once per executed
/// instruction whenever the trace log is enabled (Task 27 A2).
int z80_instruction_length(uint16_t addr,
                           uint8_t (*read)(void* ctx, uint16_t addr),
                           void* ctx);

class TraceLog {
public:
    explicit TraceLog(size_t capacity = 10000);

    /// Enable/disable trace recording.
    void set_enabled(bool e);
    bool enabled() const;

    /// Record one instruction execution (before it runs: the entry holds the
    /// pre-execution state). Its fetch identity is provisional (`entry`'s own)
    /// until set_newest_fetch().
    ///
    /// GH #624: `halt_repeat` is true when the CPU was already halted before
    /// this slot (a HALT repeat, or the slot that accepts the INT/NMI ending
    /// the wait). On the hardware those are NOP M1 cycles of a CPU whose
    /// Halt_FF is set (t80n.vhd:496-503, :1743-1744), not instructions, and a
    /// frame of them would push every real instruction out of the ring. A HALT
    /// run therefore keeps two entries: the HALT itself and the newest halted
    /// slot, which each further, later halted slot at the same PC overwrites in place
    /// (head_, size() and recorded() unchanged).
    void record(const TraceEntry& entry, bool halt_repeat = false);

    /// GH #340: write the fetch identity of the entry the LAST record() stored,
    /// once the instruction has fetched. A no-op when that record() dropped its
    /// entry (no-wrap freeze), or after clear() / resize() emptied the ring.
    void set_newest_fetch(jnext::dbg::MemSpace s);

    /// Clear all recorded entries.
    void clear();

    /// Resize the ring buffer to a new capacity and clear all entries.
    /// Useful for large G46(b) trace captures; zero cost when not called.
    void resize(size_t new_capacity);

    /// When set, the buffer stops recording once full (no overwrite).
    /// Default false (ring buffer: newest entry overwrites oldest).
    void set_no_wrap(bool v) { no_wrap_ = v; }

    /// Number of entries currently stored.
    size_t size() const;

    /// Entries ever stored: never reset by `clear()` or `resize()`, and a
    /// record dropped by the no-wrap freeze is not counted, nor is a halted slot
    /// that replaces the HALT run's newest entry (that entry keeps its number). Entry `i`'s
    /// sequence number is `recorded() - size() + i` (GH #342: a stable
    /// identity for the Back search's generation markers).
    uint64_t recorded() const { return recorded_; }

    /// Access entry by index (0 = oldest, size()-1 = newest).
    const TraceEntry& at(size_t index) const;

    /// Export all entries to a text file, one line per instruction:
    /// CYCLE  $PC  BYTES  MNEMONIC  AF= BC= DE= HL=  AF'= BC'= DE'= HL'=
    /// IX= IY= SP=  (SP)= I= R= IMn IFF1= IFF2=  MMU=p0 .. p7 ROM=mask
    /// FETCH=tag  [FLAGS]   (BYTES padded to 11, MNEMONIC to 16; GH #648)
    bool export_to_file(const std::string& path) const;

private:
    std::vector<TraceEntry> buffer_;
    size_t capacity_;
    size_t head_ = 0;   // next write position
    size_t count_ = 0;  // entries stored
    uint64_t recorded_ = 0;  // entries ever stored
    bool enabled_ = false;
    bool no_wrap_ = false;  // stop recording when full instead of overwriting
    bool halt_tail_ = false;      // GH #624: the newest stored entry is a halted slot
    bool newest_stored_ = false;  // the last record() stored its entry (set_newest_fetch target)
};
