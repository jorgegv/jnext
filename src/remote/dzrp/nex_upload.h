#pragma once

// ---------------------------------------------------------------------------
// Program upload (GH #523, epic #486 R4.3): put a NEX file on a REMOTE target and leave it stopped at the
// entry point, in the state a local `--load` of the same file leaves a local machine in. The entry
// registers, the slot table and the no-handle BC come from `NexLoader::entry_state()`, the one source
// `--load` uses too.
//
// Two layers. `plan_nex_upload()` is pure: it reads only the NEX and decides what would be written and
// whether the file may be uploaded at all. `upload_program()` is the sequence: it sends NOTHING until
// every check has passed, then the pages, the slots, the two bytes below SP, the registers (PC last) and
// the interrupt state, and finally attaches the sidecars (symbols, source map) of the program.
//
// NOT replicated, because DZRP has no verb for it or the target must keep its own: the NextREG resets and
// CPU speed, loading screens, palette, loading bar and delays, the border, the file handle and the V1.3
// command-line buffer, R, MEMPTR, the NR 0xC0 IM latch and the esxDOS host directory.
// ---------------------------------------------------------------------------

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include "core/nex_loader.h"
#include "debug/debugger.h"
#include "remote/dzrp/dzrp_client.h"
#include "remote/dzrp/dzrp_target.h"

namespace jnext {
namespace remote {
namespace dzrp {

struct NexUploadPlan {
    /// 8K page and its 8192 bytes (a pointer into the NexLoader), in file order: bank b is 2b then 2b+1.
    std::vector<std::pair<std::uint8_t, const std::uint8_t*>> pages;
    std::array<std::uint8_t, 8>                               slot_pages;   ///< NexEntryState::slot_pages
    NexEntryRegs                                              regs;
    /// (address, byte) of the entry PC pushed below SP, only the addresses >= 0x4000 (below that the
    /// local write lands in ROM and is dropped).
    std::vector<std::pair<std::uint16_t, std::uint8_t>>       below_sp;
    std::vector<std::string>                                  warnings;
};

/// "" = the file may be uploaded and `out` is its plan; otherwise the refusal. Reads only `nex`.
/// V1.3 files need `allow_v13` (they are experimental, as for `--load`).
std::string plan_nex_upload(const NexLoader& nex, Profile profile, bool allow_v13, NexUploadPlan& out);

struct UploadOutcome {
    bool                                 ok = false;
    std::string                          error;      ///< the reason when !ok
    std::vector<std::string>             warnings;
    std::size_t                          pages = 0;  ///< 8K pages written
    jnext::dbg::Debugger::SidecarLoad    sidecars;
};

/// Upload the NEX at `path` to `t`, the target `remote` is a facade over. The target stays stopped at the
/// entry point. A failure after the first page leaves the target's memory partly written and says so.
UploadOutcome upload_program(jnext::dbg::Debugger& remote, DzrpTarget& t, const std::string& path,
                             bool allow_v13 = false);

}  // namespace dzrp
}  // namespace remote
}  // namespace jnext
