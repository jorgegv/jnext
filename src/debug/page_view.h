#pragma once

// A page read or written through the slot that shows it (epic #486, R3.5). One definition, used by every C-value read
// (frames, locals, globals, the write) and by the build match of a program's sources.
//
//  * With `PhysicalMemory` (the local facade, a remote jnext): exactly `Debugger::peek()` / `poke()` of the page.
//  * Without it (a DZRP peer with no bulk page access): `Page{p}`, p <= 223, is read through the CPU view at the slot that shows
//    it now, which is the only way such a target reads a page. A page no slot shows, a request that crosses the slot's end and
//    a page above 223 are refused (`RefusedUnavailable`), and nothing is read or written or paged in.
//  * Every other space goes to `peek()` / `poke()` unchanged.

#include "debug/debugger.h"
#include "debug/result.h"

namespace jnext {
namespace dbg {

/// The slot (0..7) that shows `Page{p}` now, or -1: a target without MmuSlots, a page above 223, or a page no slot shows.
int page_view_slot(const Debugger& d, MemSpace space);

Expected<size_t> read_page_view(const Debugger& d, MemSpace space, uint32_t off, size_t n, uint8_t* buf);
Expected<size_t> poke_page_view(Debugger& d, ClientId by, MemSpace space, uint32_t off, size_t n, const uint8_t* buf);

/// True when `space` is a page the facade can only reach through a slot (no `PhysicalMemory`, but slots and memory).
bool page_view_by_slot(const Debugger& d, MemSpace space);

}  // namespace dbg
}  // namespace jnext
