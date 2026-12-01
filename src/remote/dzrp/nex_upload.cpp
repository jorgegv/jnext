#include "remote/dzrp/nex_upload.h"

#include <cstdio>
#include <cstring>
#include <filesystem>

#include "debug/mem_space.h"
#include "debug/source_file.h"

namespace jnext {
namespace remote {
namespace dzrp {

using jnext::dbg::MemSpace;
using jnext::dbg::RegId;
using jnext::dbg::Result;

namespace {

std::string hex4(unsigned v) {
    char b[16];
    std::snprintf(b, sizeof b, "$%04X", v & 0xFFFF);
    return b;
}

}  // namespace

std::string plan_nex_upload(const NexLoader& nex, Profile profile, bool allow_v13, NexUploadPlan& out) {
    const NexHeader& h = nex.header();
    if (nex_version_needs_v13_optin(h.version_bcd) && !allow_v13) return "NEX V1.3 is experimental: not uploaded";
    const NexEntryState e = nex.entry_state();
    if (!e.has_entry) return "the NEX has no entry point (PC 0): nothing to start";
    if (h.entry_bank >= 112) return "entry bank " + std::to_string(h.entry_bank) + " is not a RAM bank";

    if (profile == Profile::DezogifNg) {
        for (int b = 0; b < 112; ++b) {
            if (!h.banks[b] && b != h.entry_bank) continue;
            const unsigned lo = 2u * b, hi = lo + 1;
            if (dezogif_reserved_page(static_cast<std::uint8_t>(lo)) || dezogif_reserved_page(static_cast<std::uint8_t>(hi)))
                return "bank " + std::to_string(b) + " (pages " + std::to_string(lo) + "-" + std::to_string(hi) +
                       ") is dezogif_ng's own: the stub would be overwritten or reset";
        }
    }

    out = NexUploadPlan{};
    out.slot_pages = e.slot_pages;
    out.regs       = e.regs;
    bool expanded  = false;
    for (int i = 0; i < NexLoader::kTotalBankSlots; ++i) {
        const int b = NexLoader::bank_order(i);
        const std::uint8_t* d = nex.bank_data(b);
        if (!d) continue;
        out.pages.push_back({static_cast<std::uint8_t>(2 * b), d});
        out.pages.push_back({static_cast<std::uint8_t>(2 * b + 1), d + 0x2000});
        expanded = expanded || b >= 48;
    }
    const std::uint16_t sp = e.regs.sp, pc = e.regs.pc;
    const std::pair<std::uint16_t, std::uint8_t> below[2] = {
        {static_cast<std::uint16_t>(sp - 2), static_cast<std::uint8_t>(pc)},
        {static_cast<std::uint16_t>(sp - 1), static_cast<std::uint8_t>(pc >> 8)}};
    for (const auto& w : below)
        if (w.first >= 0x4000) out.below_sp.push_back(w);

    if (nex.keeps_file_open()) {
        const std::string handle = std::to_string(h.file_handle);
        out.warnings.push_back("the NEX asks for its file handle (offset 140 = " + handle +
                               "): the target has no open file; " +
                               (nex.delivers_handle_in_bc() ? "BC = " + hex4(e.regs.bc) + " instead"
                                                            : "nothing is written at " + hex4(h.file_handle)));
    }
    if (nex.is_v13() && h.cli_buffer_addr != 0)
        out.warnings.push_back("the V1.3 command-line buffer is not written");
    if (profile == Profile::DezogifNg && expanded)
        out.warnings.push_back("a bank of 48 or more needs an expanded Next (2 MB); on an unexpanded Next its pages are not RAM");
    return std::string();
}

UploadOutcome upload_program(jnext::dbg::Debugger& remote, DzrpTarget& t, const std::string& path, bool allow_v13) {
    UploadOutcome o;
    const std::string name = std::filesystem::path(path).filename().string();
    auto fail = [&](const std::string& why) {
        o.ok    = false;
        o.error = why;
        return o;
    };

    // Everything up to the first frame is a check: nothing is sent until all of it has passed.
    if (const std::string why = t.upload_unavailable(); !why.empty()) return fail(why);
    if (const std::string why = source_file_problem(path); !why.empty())
        return fail("'" + name + "' cannot be uploaded: " + why);
    NexLoader nex;
    if (!nex.load(path)) return fail("'" + name + "' is not a NEX jnext can load (the log says why)");
    NexUploadPlan plan;
    if (const std::string why = plan_nex_upload(nex, t.client().profile(), allow_v13, plan); !why.empty()) return fail(why);
    o.warnings = plan.warnings;

    for (const auto& pg : plan.pages) {
        std::string why;
        if (t.write_bank(pg.first, pg.second, why) != Result::Ok)
            return fail("upload of '" + name + "' stopped at page " + std::to_string(pg.first) + ": " + why +
                        "; the target's memory now holds part of it");
        // dezogif_ng serves no page read (no CMD_READ_BANK_MEM), so there it stays the plan's warning (a bank of 48 or more
        // needs an expanded Next) and the upload goes on.
        // DZRP cannot tell how much RAM the target has, and a CMD_WRITE_BANK_MEM to a page it lacks is refused
        // on the target's side only. The pages past the unexpanded 768 KB (page 96 on) are read back, so a
        // NEX that needs more RAM than the target has is refused here as `--load` refuses it, not reported as
        // uploaded with banks missing.
        if (pg.first >= 96 && t.client().profile() == Profile::Jnext) {
            std::vector<std::uint8_t> back(8192);
            const auto r = t.read(MemSpace::page(pg.first), 0, back.size(), back.data());
            if (r.status != Result::Ok || r.value != back.size() || std::memcmp(back.data(), pg.second, back.size()) != 0)
                return fail("upload of '" + name + "' stopped at page " + std::to_string(pg.first) +
                            ": the target did not keep it (no RAM there; the NEX asks for " +
                            std::to_string(NexLoader::ram_required_kb(nex.header().ram_required)) +
                            " KB); the target's memory now holds part of it");
        }
        ++o.pages;
    }
    auto stopped = [&](const std::string& what) {
        return fail("upload of '" + name + "' stopped: the target refused " + what +
                    "; its memory and state now hold part of it");
    };
    // The slot and register writes below are one command each; the registers are read once afterwards (dezogif_ng's link makes a
    // read after every write the main cost of an upload's tail).
    struct Batch {
        DzrpTarget& t;
        explicit Batch(DzrpTarget& x) : t(x) { t.begin_register_batch(); }
        ~Batch() { t.end_register_batch(); }
    } batch(t);
    for (int s = 0; s < 8; ++s)
        if (t.set_mmu_slot(s, plan.slot_pages[static_cast<std::size_t>(s)]) != Result::Ok)
            return stopped("slot " + std::to_string(s));
    if (!plan.below_sp.empty()) {   // one write: the two bytes are contiguous, or only the high one is left
        std::vector<std::uint8_t> b;
        for (const auto& w : plan.below_sp) b.push_back(w.second);
        const std::uint16_t at = plan.below_sp.front().first;
        if (t.write(MemSpace::cpu(), at, b.size(), b.data()).status != Result::Ok)
            return stopped("the bytes at " + hex4(at));
    }

    const NexEntryRegs& r = plan.regs;
    const struct { RegId id; std::uint16_t v; const char* n; } regs[] = {
        {RegId::AF, r.af, "AF"},   {RegId::BC, r.bc, "BC"},   {RegId::DE, r.de, "DE"},     {RegId::HL, r.hl, "HL"},
        {RegId::IX, r.ix, "IX"},   {RegId::IY, r.iy, "IY"},   {RegId::AF2, r.af2, "AF'"},  {RegId::BC2, r.bc2, "BC'"},
        {RegId::DE2, r.de2, "DE'"}, {RegId::HL2, r.hl2, "HL'"}, {RegId::I, r.i, "I"},       {RegId::IM, r.im, "IM"},
        {RegId::SP, r.sp, "SP"}};
    for (const auto& g : regs)
        if (t.set_register(g.id, g.v) != Result::Ok) return stopped(std::string("register ") + g.n);
    if (t.set_interrupts(false) != Result::Ok) return stopped("interrupts off");
    if (t.set_register(RegId::PC, r.pc) != Result::Ok) return stopped("register PC");   // last

    remote.note_program_replaced();
    o.sidecars = remote.load_program_sidecars(path);
    o.ok       = true;
    return o;
}

}  // namespace dzrp
}  // namespace remote
}  // namespace jnext
