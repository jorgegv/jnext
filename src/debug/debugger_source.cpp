// CAP-SRC — source-level debugging over the backend: the source map store,
// program sidecars, and the source-statement steps.
//
// Design: doc/design/SOURCE-LEVEL-DEBUGGING.md. The format adapters
// (`sld_loader`, `SymbolTable::load_nextbuild_memory`) know the file formats;
// nothing here does. Everything below reads the machine through the same
// `Emulator` the other verbs do, and the forward steps advance it with the
// debugger's own Step (`Emulator::debugger_step()`), so a source step is
// exactly a run of Steps that stops on a source boundary.

#include "debug/debugger.h"
#include "debug/debugger_impl.h"
#include "debug/sld_loader.h"
#include "debug/source_file.h"
#include "debug/z88dk_source_map.h"
#include "debug/z88dk_space.h"

#include "core/log.h"
#include "core/nex_loader.h"
#include "core/program_archive.h"
#include "core/snapshot_machine.h"
#include "debug/long_address.h"
#include "debug/ram_page.h"

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <map>

namespace jnext {
namespace dbg {

namespace {

// Whether `path` is an sjasmplus SLD: its first line starts `|SLD.data.version|`.
// Anything else that opens is read as a z88dk map. A file that does not open is
// handed to the SLD loader, whose error names it. The caller has run
// `source_file_problem()`: a FIFO is never opened here.
bool looks_like_sld(const std::string& path) {
    std::ifstream in(path);
    std::string first;
    if (!in.is_open()) return true;
    skip_utf8_bom(in);
    if (!std::getline(in, first)) return true;
    return first.rfind("|SLD.data.version|", 0) == 0;
}

// The suffix of an attach line: what was done about the program's identity.
// An SLD without one says nothing, as it always has; a z88dk map always says.
std::string identity_note(const SourceMap& map, const SourceMapLoadResult& parsed,
                          std::optional<bool> identity) {
    if (map.format() != "z88dk") return identity ? " (program identity verified)" : "";
    if (!identity) return " (program identity not verified: no section binaries beside it)";
    if (parsed.unchecked > 0)
        return " (program identity verified; " + std::to_string(parsed.unchecked) +
               (parsed.unchecked == 1 ? " code range has no section binary and was not checked)"
                                      : " code ranges have no section binary and were not checked)");
    return " (program identity verified)";
}

std::string lower_extension(const std::filesystem::path& p) {
    std::string ext = p.extension().string();
    std::transform(ext.begin(), ext.end(), ext.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return ext;
}

// `<stem>.Memory.txt` beside a `.nex`, else a plain `Memory.txt` there — the
// name NextBuild writes when it builds one program per directory. Same-stem
// first, so several builds can share a directory.
std::optional<std::filesystem::path> nextbuild_sidecar(const std::filesystem::path& program) {
    namespace fs = std::filesystem;
    if (lower_extension(program) != ".nex") return std::nullopt;
    // Only a regular file is the sidecar (a FIFO would block the load on
    // open); one that cannot be read is reported, not mistaken for none. The
    // error_code overloads: a broken or looping link is "no sidecar", never
    // an exception.
    for (const fs::path& p : {program.parent_path() / (program.stem().string() + ".Memory.txt"),
                              program.parent_path() / "Memory.txt"}) {
        std::error_code ec;
        const auto st = fs::status(p, ec);
        if (!ec && fs::is_regular_file(st)) return p;
    }
    return std::nullopt;
}

// `<stem>.map` beside a `.nex`, `.tap` or `.sna` (design 6.1): the z88dk map a
// build leaves next to its program. Regular files only (a FIFO would block the
// load on open).
std::optional<std::filesystem::path> z88dk_map_sidecar(const std::filesystem::path& program) {
    namespace fs = std::filesystem;
    if (!program_has_z88dk_map(program.string())) return std::nullopt;
    const fs::path p = program.parent_path() / (program.stem().string() + ".map");
    std::error_code ec;
    const auto st = fs::status(p, ec);
    if (!ec && fs::is_regular_file(st)) return p;
    return std::nullopt;
}

// Both sidecars can be refused in one load: the second reason is appended.
void add_problem(Debugger::SidecarLoad& out, const std::string& problem) {
    out.problem += (out.problem.empty() ? "" : "; ") + problem;
}

// What an attach line says of a map whose identity waits for the program (a tape).
constexpr const char* kPendingNote = " (identity check pending: the program loads from tape)";

// ... and one that waits for a dot command (GH #351).
constexpr const char* kDotPendingNote =
    " (identity check pending: the dot command loads when it runs)";

// The reason a tape program's map is dropped when a space does not match.
constexpr const char* kTapeMismatch =
    "the program loaded from tape does not match its binary identity";

// The address a dot command starts at (`__CODE_head`, design 9.4 rule 5).
constexpr uint16_t kDotEntry = 0x2000;

// A memory space, for a progress line.
std::string space_name(FetchSource s) {
    switch (s.kind) {
        case MemSpace::Kind::Page: return space_tag(s);   // the views' spelling: P04, P14
        case MemSpace::Kind::Rom:  return "ROM " + std::to_string(s.index);
        case MemSpace::Kind::DivMmcRam: return "DivMMC RAM bank " + std::to_string(s.index);
        default:                   return "main memory";
    }
}

}  // namespace

// ---------------------------------------------------------------------------
// The store
// ---------------------------------------------------------------------------


// ---------------------------------------------------------------------------
// A facade over a target: the build match
// ---------------------------------------------------------------------------

std::string Debugger::Impl::remote_no_debuggee() const {
    if (emu || self->register_validity().valid(RegisterValidity::Field::Core)) return {};
    const std::string why = target.why_unavailable(Capability::Run);
    return why.empty() ? "the target reports no registers" : why;
}

std::string Debugger::Impl::mismatch_reason(const char* local) const {
    if (emu) return local;
    return "the program on the target is not the build these sources describe (" + remote_detail + ")";
}

std::string Debugger::Impl::remote_note(std::optional<bool> identity) const {
    if (!identity) return " (not checked against the target: " + remote_detail + ")";
    return " (the target's code " + remote_detail + ")";
}

namespace {

std::string hex_text(uint32_t v, int digits) {
    static const char* d = "0123456789ABCDEF";
    std::string s(static_cast<size_t>(digits), '0');
    for (int i = digits - 1; i >= 0; --i, v >>= 4) s[static_cast<size_t>(i)] = d[v & 15];
    return s;
}

std::string join_notes(const std::vector<std::string>& notes) {
    std::string out;
    for (const std::string& n : notes) out += (out.empty() ? "" : "; ") + n;
    return out;
}

}  // namespace

std::optional<bool> Debugger::Impl::remote_identity(const SourceMap& map) const {
    namespace fs = std::filesystem;
    const FetchSource cpu = MemSpace::cpu();
    std::vector<std::string> notes;
    std::vector<std::string> matched;
    std::string diff;           // the first difference
    bool any_false = false;

    const std::vector<SourceMap::CodeSpan> code = map.code_spans();
    const std::vector<SourceMap::VerifySpan> vspans = map.verify_spans();

    // The offsets [lo, hi) of each RAM page the checks below read. A span never reaches past
    // its 8 KB slot: the bytes beyond it are another slot's page.
    struct Window { uint32_t lo; uint32_t hi; };
    std::map<uint8_t, Window> want;
    auto want_page = [&want](FetchSource sp, uint16_t lo, uint32_t hi) {
        if (sp.kind != MemSpace::Kind::Page || sp.index > 223) return;
        const uint32_t end = std::min<uint32_t>(hi, (lo & 0xE000u) + 0x2000u);
        if (end <= lo) return;
        const Window w{lo & 0x1FFFu, (lo & 0x1FFFu) + (end - lo)};
        auto [it, fresh] = want.try_emplace(static_cast<uint8_t>(sp.index), w);
        if (!fresh) {
            it->second.lo = std::min(it->second.lo, w.lo);
            it->second.hi = std::max(it->second.hi, w.hi);
        }
    };
    // The program file, when it is a NEX: its banks are what the target must hold.
    NexLoader nex;
    bool have_nex = false;
    bool code_in_pages = false;
    for (const auto& c : code) code_in_pages = code_in_pages || c.space.kind == MemSpace::Kind::Page;
    if (!remote_program.empty() && code_in_pages) {
        const std::string ext = snapshot_file_ext(remote_program);
        const std::string why = source_file_problem(remote_program);
        uint8_t ver_bcd = 0;
        char    ver[5]  = {0};
        if (!why.empty()) {
            notes.push_back(why);
        } else if (ext == "nex" ||
                   !program_archive::is_program_ext(remote_program)) {
            if (NexLoader::preboot_check(remote_program, ext == "nex", ver_bcd, ver) ==
                    NexLoader::PreBoot::Ok &&
                nex.load(remote_program))
                have_nex = true;
            else
                notes.push_back("'" + remote_program + "' is not a NEX file this build loads");
        }
    }

    // The code is read only when there is a file to compare it with.
    if (have_nex)
        for (const auto& c : code) want_page(c.space, c.lo, c.hi_excl);
    for (const auto& v : vspans) want_page(v.space, v.lo, v.hi_excl);

    // Read every page once. PhysicalMemory: the page itself, whatever is mapped. Else the
    // page where a slot shows it now, through the CPU view: never paged in to be read.
    struct Buf { uint32_t lo = 0; std::vector<uint8_t> data; bool ok = false; };
    std::map<uint8_t, Buf> bufs;
    for (const auto& [page, w] : want) {
        Buf b;
        b.lo = w.lo;
        b.data.resize(w.hi - w.lo);
        const size_t n = b.data.size();
        const FetchSource sp = MemSpace::page(page);
        if (serves(Capability::PhysicalMemory)) {
            const auto r = self->peek(sp, w.lo, n, b.data.data());
            b.ok = r.status == Result::Ok && r.value == n;
        } else if (serves(Capability::MmuSlots) && serves(Capability::Memory)) {
            const auto& slots = target.mmu_slots();
            int slot = -1;
            for (int s = 0; s < 8 && slot < 0; ++s)
                if (slots[static_cast<size_t>(s)].space == sp) slot = s;
            if (slot < 0) {
                notes.push_back(space_tag(sp) + " is not mapped now");
                bufs[page] = std::move(b);
                continue;
            } else {
                const auto r = self->peek(cpu, (static_cast<uint32_t>(slot) << 13) + w.lo, n,
                                          b.data.data());
                b.ok = r.status == Result::Ok && r.value == n;
            }
        }
        if (!b.ok) notes.push_back(space_tag(sp) + " could not be read");
        bufs[page] = std::move(b);
    }

    // The NEX against the target: each code span, clipped to its slot.
    if (have_nex) {
        std::vector<uint8_t> noted;
        auto note_page = [&](uint8_t page, const std::string& what) {
            if (std::find(noted.begin(), noted.end(), page) != noted.end()) return;
            noted.push_back(page);
            notes.push_back(space_tag(MemSpace::page(page)) + " " + what);
        };
        bool compared = false;
        for (const auto& c : code) {
            if (c.space.kind != MemSpace::Kind::Page || c.space.index > 223) continue;
            const uint8_t page = static_cast<uint8_t>(c.space.index);
            const uint8_t* bank = nex.bank_data(page >> 1);
            if (!bank) { note_page(page, "is not in the NEX"); continue; }
            const auto b = bufs.find(page);
            if (b == bufs.end() || !b->second.ok) continue;   // the read above said why
            const uint32_t end = std::min<uint32_t>(c.hi_excl, (c.lo & 0xE000u) + 0x2000u);
            for (uint32_t a = c.lo; a < end; ++a) {
                const uint32_t off = a & 0x1FFFu;
                const uint8_t target_byte = b->second.data[off - b->second.lo];
                const uint8_t file_byte   = bank[(page & 1u) * 0x2000u + off];
                compared = true;
                if (target_byte != file_byte) {
                    if (diff.empty())
                        diff = space_tag(MemSpace::page(page)) + "+$" + hex_text(off, 4) +
                               ": target $" + hex_text(target_byte, 2) + ", " +
                               fs::path(remote_program).filename().string() + " $" +
                               hex_text(file_byte, 2);
                    any_false = true;
                    break;
                }
            }
        }
        if (compared) matched.push_back("matches '" + fs::path(remote_program).filename().string() + "'");
    }
    for (const auto& c : code)
        if (c.space.kind != MemSpace::Kind::Page && have_nex) {
            notes.push_back("code in the " + space_name(c.space) + " is not in the target's pages");
            break;
        }

    // The map's own identity, unit by unit.
    std::vector<FetchSource> units;
    for (const auto& v : vspans)
        if (std::find(units.begin(), units.end(), v.unit) == units.end()) units.push_back(v.unit);
    bool unit_matched = false;
    for (const FetchSource unit : units) {
        bool unreadable = false;
        std::vector<uint8_t> cbuf;
        uint32_t corg = 0;
        const SourceMap::SpaceReader rs = [&](FetchSource sp, uint16_t addr) -> std::optional<uint8_t> {
            if (sp.kind != MemSpace::Kind::Page || sp.index > 223) { unreadable = true; return std::nullopt; }
            const auto b = bufs.find(static_cast<uint8_t>(sp.index));
            const uint32_t off = addr & 0x1FFFu;
            if (b == bufs.end() || !b->second.ok || off < b->second.lo ||
                off - b->second.lo >= b->second.data.size()) {
                unreadable = true;
                return std::nullopt;
            }
            return b->second.data[off - b->second.lo];
        };
        const std::function<uint8_t(uint16_t)> rd = [&](uint16_t addr) -> uint8_t {
            if (addr < corg || addr - corg >= cbuf.size()) { unreadable = true; return 0; }
            return cbuf[addr - corg];
        };
        if (unit.kind == MemSpace::Kind::Cpu) {
            const auto region = map.sha_region();
            if (!region) { notes.push_back("the SHA-256 region is not valid"); continue; }
            corg = region->first;
            cbuf.resize(region->second);
            const auto r = self->peek(cpu, corg, cbuf.size(), cbuf.data());
            if (r.status != Result::Ok || r.value != cbuf.size()) {
                notes.push_back("the program's memory could not be read for its SHA-256");
                continue;
            }
        } else if (unit.kind != MemSpace::Kind::Page) {
            notes.push_back("the binary identity in the " + space_name(unit) + " is not checked");
            continue;
        }
        const std::optional<bool> v = map.verify_unit(unit, rd, rs);
        if (unreadable) {
            notes.push_back("the binary identity in " +
                            (unit.kind == MemSpace::Kind::Cpu ? std::string("memory") : space_tag(unit)) +
                            " is not checked: not readable");
            continue;
        }
        if (!v) continue;
        if (*v) {
            unit_matched = true;
        } else {
            any_false = true;
            if (diff.empty())
                diff = unit.kind == MemSpace::Kind::Cpu
                           ? std::string("the SHA-256 of the program differs from the map's")
                           : space_tag(unit) + " differs from the map's binary identity";
        }
    }
    if (unit_matched) matched.push_back("matches the map's binary identity");

    if (any_false) {
        remote_detail = diff;
        return false;
    }
    std::string text = join_notes(matched);
    if (!notes.empty())
        text += std::string(text.empty() ? "" : "; ") + (matched.empty() ? "" : "not compared: ") +
                join_notes(notes);
    remote_detail = text;
    if (matched.empty()) {
        if (notes.empty()) remote_detail = "no program file and no section binaries to compare";
        return std::nullopt;
    }
    return true;
}

std::optional<bool> Debugger::Impl::verify_identity(const SourceMap& map) const {
    if (!emu) return remote_identity(map);
    return map.verify_program(
        [this](uint16_t addr) -> uint8_t {
            uint8_t b = 0;
            (void)self->peek(MemSpace::cpu(), addr, 1, &b);
            return b;
        },
        [this](FetchSource space, uint16_t addr) -> std::optional<uint8_t> {
            if (space.kind != MemSpace::Kind::Page) return std::nullopt;
            uint8_t b = 0;
            if (!self->peek(space, addr & 0x1FFF, 1, &b)) return std::nullopt;
            return b;
        });
}

std::optional<bool> Debugger::Impl::verify_identity_unit(const SourceMap& map,
                                                         FetchSource unit) const {
    return map.verify_unit(
        unit,
        [this](uint16_t addr) -> uint8_t {
            uint8_t b = 0;
            (void)self->peek(MemSpace::cpu(), addr, 1, &b);
            return b;
        },
        [this](FetchSource space, uint16_t addr) -> std::optional<uint8_t> {
            if (space.kind != MemSpace::Kind::Page && space.kind != MemSpace::Kind::DivMmcRam)
                return std::nullopt;
            uint8_t b = 0;
            if (!self->peek(space, addr & 0x1FFF, 1, &b)) return std::nullopt;
            return b;
        });
}

// ---------------------------------------------------------------------------
// GH #344 stage 3 - deferred identity checks (a tape program's maps)
// ---------------------------------------------------------------------------

void Debugger::Impl::add_check(const SourceMap& map, bool user, bool sources, bool symbols) {
    DeferredCheck c;
    c.spans = map.verify_spans();
    for (const auto& sp : c.spans)
        if (std::find(c.units.begin(), c.units.end(), sp.unit) == c.units.end())
            c.units.push_back(sp.unit);
    if (c.units.empty()) return;   // no identity, or nothing it covers: unverified, not pending
    // A dot command is judged at its entry; a map with no byte check of the DivMMC part
    // has no entry to judge and takes the tape rule.
    c.dot = map.dot() && std::find(c.units.begin(), c.units.end(), dot_entry_unit()) != c.units.end();
    c.map            = std::make_shared<const SourceMap>(map);
    c.user           = user;
    c.guards_sources = sources;
    c.guards_symbols = symbols;
    if (c.dot) dot_reset(c);
    checks.push_back(std::move(c));
}

FetchSource Debugger::Impl::dot_entry_unit() {
    return MemSpace::divmmc_ram(kNextZxosDotBank);
}

void Debugger::Impl::dot_reset(DeferredCheck& c) {
    const FetchSource entry = dot_entry_unit();
    const std::vector<SourceMap::VerifySpan> all = c.map->verify_spans();
    c.units.clear();
    for (const auto& sp : all)
        if (std::find(c.units.begin(), c.units.end(), sp.unit) == c.units.end())
            c.units.push_back(sp.unit);
    c.spans.clear();
    c.held.clear();
    for (const auto& sp : all)
        if (!(sp.unit == entry)) c.held.push_back(sp);
    c.judged.clear();
    c.entry_ok = false;
    c.noted    = false;
    c.dot_event = DeferredCheck::DotEvent::None;
}

void Debugger::Impl::dot_match(DeferredCheck& c) {
    const FetchSource entry = dot_entry_unit();
    c.units.erase(std::remove(c.units.begin(), c.units.end(), entry), c.units.end());
    c.spans = c.held;
    c.held.clear();
    c.entry_ok = true;
    c.noted    = false;
}

// The check's state at the clock now, kept so a ring landing can read back what the
// original run showed (design 6.5(3)). Per generation; a re-run of the same cycles
// replaces what the first run recorded from there on; at most kDotHistoryMax kept
// (the oldest go: a landing older than the oldest reads pending).
void Debugger::Impl::dot_record(DeferredCheck& c) {
    if (!emu) return;
    const uint64_t cycle = emu->clock().get();
    const uint64_t gen   = ds().load_generation();
    c.history.erase(std::remove_if(c.history.begin(), c.history.end(),
                                   [&](const DeferredCheck::DotSnap& h) {
                                       return h.gen == gen && h.cycle >= cycle;
                                   }),
                    c.history.end());
    c.history.push_back({gen, cycle, c.entry_ok, c.units, c.spans, c.held});
    if (c.history.size() > kDotHistoryMax)
        c.history.erase(c.history.begin(),
                        c.history.begin() + static_cast<std::ptrdiff_t>(c.history.size() - kDotHistoryMax));
}

// A landing. A fresh one (reset, state load, program load, cold boot) puts the CPU
// elsewhere: the state goes to pending until the next entry, and the records of the
// earlier generations are kept (a rewind back across the reset reads them). A ring landing
// restores what the original run showed at the landed cycle: the last verdict strictly
// before it in this generation (a verdict at cycle C applies to the instruction about to
// run at C, which a landing at C has not run), else pending.
void Debugger::Impl::dot_landing(bool fresh) {
    if (!emu) return;
    const uint64_t gen   = ds().load_generation();
    const uint64_t cycle = emu->clock().get();
    for (auto& c : checks) {
        if (!c.dot || !c.user) continue;
        std::vector<DeferredCheck::DotSnap> keep;
        keep.swap(c.history);
        dot_reset(c);
        c.history.swap(keep);
        if (fresh) continue;
        const DeferredCheck::DotSnap* last = nullptr;
        for (const auto& h : c.history)
            if (h.gen == gen && h.cycle < cycle && (!last || h.cycle >= last->cycle)) last = &h;
        if (!last) continue;
        c.entry_ok = last->entry_ok;
        c.units    = last->units;
        c.spans    = last->spans;
        c.held     = last->held;
    }
}

// A hand load of a dot map judges like a landing at this point: verified when the CPU is
// fetching from the dot's bank and the bank holds this command.
void Debugger::Impl::dot_adopt() {
    if (!emu) return;
    for (auto& c : checks) {
        if (!c.dot || !c.user) continue;
        const uint16_t pc = emu->cpu().get_registers().PC;
        if (emu->predict_fetch(pc) == dot_entry_unit()) {
            const std::optional<bool> id = verify_identity_unit(*c.map, dot_entry_unit());
            if (id && *id) dot_match(c);
        }
        dot_record(c);
    }
}

void Debugger::Impl::drop_source_guards() {
    for (auto& c : checks) {
        c.guards_sources = false;
        c.user           = false;
    }
    checks.erase(std::remove_if(checks.begin(), checks.end(),
                                [](const DeferredCheck& c) { return !c.guards_symbols; }),
                 checks.end());
    sync_verify_window();
}

void Debugger::Impl::drop_sidecar_checks() {
    checks.erase(std::remove_if(checks.begin(), checks.end(),
                                [](const DeferredCheck& c) { return !c.user; }),
                 checks.end());
}

bool Debugger::Impl::sources_pending() const {
    for (const auto& c : checks) {
        if (!c.guards_sources || c.units.empty()) continue;
        if (c.user ? (sources_owner == StoreOwner::User && !user_sources_stale)
                   : sources_owner == StoreOwner::Sidecar)
            return true;
    }
    return false;
}

void Debugger::Impl::sync_verify_window() {
    if (!emu) return;
    uint32_t lo = 0x10000, hi = 0;
    for (const auto& c : checks) {
        if (!c.guards_sources && !c.guards_symbols) continue;
        if (c.dot) {   // the entry is always watched (kDotEntry)
            lo = std::min<uint32_t>(lo, kDotEntry);
            hi = std::max<uint32_t>(hi, kDotEntry + 1u);
        }
        for (const auto& sp : c.spans) {
            lo = std::min<uint32_t>(lo, sp.lo);
            hi = std::max<uint32_t>(hi, sp.hi_excl);
        }
    }
    if (hi > lo) ds().set_verify_window(static_cast<uint16_t>(lo), static_cast<uint16_t>(hi - 1));
    else if (ds().verify_hold()) ds().clear_verify_window();
}

// Hot loop, the first time the CPU is about to execute an instruction in the window:
// judge the unit it runs in, NOW, while memory is exactly what is about to run. Only
// records: the verdict is applied by recheck() (before any reader or stop sees it).
void Debugger::Impl::verify_hook(uint16_t pc) {
    if (!emu) return;
    if (emu->replay_mode()) return;   // a replay re-runs history, it does not load programs
    const MemSpace here = emu->predict_fetch(pc);
    bool any = false;
    for (auto& c : checks) {
        const bool   was_ok    = c.entry_ok;
        const size_t was_units = c.units.size();
        // GH #351 - a dot command is judged where it starts (design 6.2).
        if (c.dot && pc == kDotEntry && here == dot_entry_unit()) {
            const std::optional<bool> id = verify_identity_unit(*c.map, dot_entry_unit());
            if (id && *id) {
                if (!c.entry_ok) {
                    dot_match(c);
                    c.judged.push_back(dot_entry_unit());
                    c.dot_event = DeferredCheck::DotEvent::Verified;
                    any = true;
                }
            } else {
                // Another dot command: this one is not running, and nothing is dropped.
                if (c.entry_ok) dot_reset(c);
                c.dot_event = DeferredCheck::DotEvent::NotTheOne;
                any = true;
            }
            // Every judgement in the bank is recorded, so a re-run replaces what the first run
            // recorded from this cycle on.
            dot_record(c);
        }
        std::vector<FetchSource> hit;
        for (const auto& sp : c.spans)
            if (sp.space == here && pc >= sp.lo && pc < sp.hi_excl &&
                std::find(hit.begin(), hit.end(), sp.unit) == hit.end())
                hit.push_back(sp.unit);
        for (const FetchSource unit : hit) {
            const std::optional<bool> id = verify_identity_unit(*c.map, unit);
            c.units.erase(std::remove(c.units.begin(), c.units.end(), unit), c.units.end());
            c.spans.erase(std::remove_if(c.spans.begin(), c.spans.end(),
                                         [&](const SourceMap::VerifySpan& sp) {
                                             return sp.unit == unit;
                                         }),
                          c.spans.end());
            if (id && !*id) {
                c.mismatch = true;
                c.units.clear();   // the map is going: nothing more to judge
                c.spans.clear();
                break;
            }
            c.judged.push_back(unit);
        }
        any = any || !hit.empty();
        if (c.dot && !c.mismatch && (c.entry_ok != was_ok || c.units.size() != was_units)) dot_record(c);
    }
    if (any) {
        verify_due = true;
        sync_verify_window();
    }
}

void Debugger::Impl::apply_deferred() {
    verify_due = false;
    bool erased = false;   // the generation's record was erased with a dropped sidecar
    std::vector<DeferredCheck> work;
    work.swap(checks);
    auto log = Log::debugger();
    for (auto& c : work) {
        const std::string file   = c.map->loaded_file();
        const std::string format = c.map->format();
        if (c.mismatch) {
            if (c.guards_sources)
                log->error("Rejected {} source map '{}': {}", format, file, kTapeMismatch);
            else   // only the symbols that came with the map wait on it
                log->error("Rejected the symbols of {} map '{}': {}", format, file, kTapeMismatch);
            const std::string why = "source map '" + file + "' rejected: " + kTapeMismatch;
            if (c.guards_sources && c.user && sources_owner == StoreOwner::User) {
                // The user's map is dropped, not marked stale: it was refused, as a
                // mismatch at load time refuses it.
                source_map.clear();
                sources_owner      = StoreOwner::None;
                user_sources_stale = false;
                pause_verify_user  = false;
                source_reason      = why;
                ++source_drops;
                pending_log.push_back("Dropped the loaded " + format + " source map: " +
                                      kTapeMismatch);
            } else if (c.guards_sources && !c.user && sources_owner == StoreOwner::Sidecar) {
                cache_erase(attach_gen);
                erased = true;
                drop_sidecars(kTapeMismatch);   // the symbols that came with it, too
                source_reason = why;
            }
            if (c.guards_symbols && symbols_owner == StoreOwner::Sidecar) {
                cache_erase(attach_gen);
                erased = true;
                toolchain_symbols.clear();
                symbols_owner = StoreOwner::None;
                recompose_names();
                pending_log.push_back(std::string("Dropped the program's symbols: ") +
                                      kTapeMismatch);
            }
            continue;
        }
        if (c.dot) {
            // GH #351: never finished; the verdicts are told once.
            if (c.dot_event == DeferredCheck::DotEvent::NotTheOne && !c.noted) {
                c.noted = true;
                pending_log.push_back("The dot command started in " +
                                      space_name(dot_entry_unit()) + " is not the one source map '" +
                                      file + "' describes; it stays pending");
            }
            c.dot_event = DeferredCheck::DotEvent::None;
            if (c.units.empty()) {
                if (!c.judged.empty())
                    pending_log.push_back("Verified " + format + " source map '" + file +
                                          "': the dot command in " + space_name(dot_entry_unit()) +
                                          " matches its binary identity");
                c.judged.clear();
                checks.push_back(std::move(c));
                continue;
            }
        } else if (c.units.empty()) {
            pending_log.push_back("Verified " + format + " source map '" + file +
                                  "': the program loaded from tape matches its binary identity");
            continue;
        }
        for (const FetchSource unit : c.judged)
            pending_log.push_back("Verified " + format + " source map '" + file + "' in " +
                                  space_name(unit) + "; " + std::to_string(c.units.size()) +
                                  (c.units.size() == 1 ? " memory space" : " memory spaces") +
                                  " still to check");
        c.judged.clear();
        checks.push_back(std::move(c));
    }
    // What is left (the checks that finished are gone) is what a rewind into this
    // generation finds, unless a sidecar went with a mismatch.
    if (!erased && attach_gen == ds().load_generation()) cache_push_current();
    sync_verify_window();
}

Debugger::SourceMapLoad Debugger::load_source_map(const std::string& path,
                                                  bool accept_identity_mismatch,
                                                  bool verify_at_first_execution,
                                                  bool dot_only) {
    impl_->recheck();   // a writer first: a pending landing must not undo it later
    // GH #434: the call-stack tracker follows the store, whichever way this returns.
    struct SyncOnExit {
        Impl* impl;
        ~SyncOnExit() { impl->sync_call_stack(); }
    } sync_on_exit{impl_.get()};
    SourceMapLoad out;
    // A target with no registers (no debuggee, a lost link) places nothing: the slots it
    // shows are not the program's. Nothing is read from it.
    if (const std::string why = impl_->remote_no_debuggee(); !why.empty()) {
        out.error = "source map not loaded: " + why;
        return out;
    }
    SourceMap candidate;
    SymbolTable labels;
    SourceMapLoadResult parsed;
    // The format is told by the content, after the file is known safe to open (a
    // FIFO must not be read to find out). A z88dk map fills the source half only
    // (design 6.1, D10): its symbols stay with Load MAP and --map.
    if (const std::string why = source_file_problem(path); !why.empty()) {
        out.error = why;
        return out;
    }
    const bool sld = looks_like_sld(path);
    if (sld) {
        parsed = load_sld(candidate, path, &labels);
    } else {
        parsed = load_z88dk_source_map(candidate, path, [this](uint16_t a) {
            return source_page(a);
        }, Z88dkListings::Beside);
        for (const std::string& n : parsed.listing_notes)
            out.listing_note += (out.listing_note.empty() ? "" : "; ") + n;
        if (parsed && parsed.count == 0) {
            parsed.count = -1;
            parsed.error = "no source lines in '" + path +
                           "' (a z88dk map built without -debug, and no usable --list listings beside it)" +
                           (out.listing_note.empty() ? std::string() : "; " + out.listing_note);
        }
    }
    if (!parsed) {
        out.error = parsed.error;
        return out;
    }
    if (dot_only && !candidate.dot()) {
        out.not_dot = true;
        out.error = "it is not the map of a z88dk dot command";
        return out;
    }
    // A dot command runs from DivMMC RAM, which a target does not show.
    if (!impl_->emu && candidate.dot()) {
        out.error = "a dot command runs from DivMMC RAM, which a remote target does not show";
        return out;
    }
    // A tape's program is not in memory yet: a map with an identity attaches pending and
    // is judged where the CPU first runs its code (design 6.2). A dot command's is
    // always so (GH #351): the guest loads it into DivMMC RAM when the command is typed,
    // and it is judged at its entry. A target has no first execution to wait for: judged now.
    const bool defer = impl_->emu && (verify_at_first_execution || candidate.dot()) &&
                       !candidate.verify_spans().empty();
    if (!defer) {
        out.identity = impl_->verify_identity(candidate);
        if (out.identity && !*out.identity && !accept_identity_mismatch) {
            out.error = impl_->mismatch_reason(
                "the program in memory does not match the source map's binary identity");
            return out;
        }
    }
    if (!impl_->emu)
        out.identity_note = out.identity && !*out.identity
                                ? " (loaded although the target's code differs: " + impl_->remote_detail + ")"
                                : impl_->remote_note(out.identity);
    else
        out.identity_note = defer ? (candidate.dot() ? kDotPendingNote : kPendingNote)
                                  : identity_note(candidate, parsed, out.identity);
    impl_->drop_source_guards();
    impl_->source_map         = std::move(candidate);
    impl_->sources_owner      = Impl::StoreOwner::User;
    // The load generation is the local machine's `DebugState` counter; a non-local
    // facade has its own (`begin_generation()` advances it).
    impl_->user_sources_gen   = impl_->emu ? impl_->ds().load_generation()
                                           : impl_->generation_counter;
    impl_->user_sources_stale = false;
    impl_->pause_verify_user  = false;
    impl_->source_reason.clear();
    if (defer) {
        impl_->add_check(impl_->source_map, /*user=*/true, /*sources=*/true, /*symbols=*/false);
        if (impl_->source_map.dot()) impl_->dot_adopt();
        impl_->sync_verify_window();
    }
    out.pending = impl_->sources_pending();
    // A dot map loaded while the CPU is already running the command was judged (dot_adopt()).
    if (defer && impl_->source_map.dot() && !out.pending)
        out.identity_note = identity_note(impl_->source_map, parsed, true);
    out.count  = parsed.count;
    out.listings = parsed.listings;
    // A z88dk map fills the source half only (D10): it leaves the symbols alone, an
    // earlier hand SLD's labels included, and reports none.
    out.labels = sld ? impl_->attach_hand_labels(std::move(labels), parsed.labels) : 0;
    impl_->bump_revision();   // GH #428
    return out;
}

int Debugger::Impl::attach_hand_labels(SymbolTable&& labels, int n) {
    if (symbols_owner == StoreOwner::User && !symbols_from_sld) return -1;   // the user's MAP
    if (n <= 0) {
        // An earlier hand SLD's labels describe another build; a program's
        // sidecar symbols (or nothing) are left alone.
        if (symbols_owner == StoreOwner::User) {
            toolchain_symbols.clear();
            symbols_owner    = StoreOwner::None;
            symbols_from_sld = false;
            recompose_names();
        }
        return 0;
    }
    toolchain_symbols = std::move(labels);
    symbols_owner     = StoreOwner::User;
    symbols_from_sld  = true;
    recompose_names();
    return n;
}

Result Debugger::clear_source_map() {
    impl_->recheck();
    impl_->drop_source_guards();
    impl_->source_map.clear();
    impl_->sources_owner      = Impl::StoreOwner::None;
    impl_->user_sources_stale = false;
    impl_->pause_verify_user  = false;
    impl_->source_reason.clear();
    impl_->sync_call_stack();   // GH #434
    impl_->bump_revision();   // GH #428
    return Result::Ok;
}

const SourceMap& Debugger::source_map() const {
    impl_->recheck();   // a reader never sees a stale map or sidecar
    static const SourceMap none;
    const SourceMap* m = impl_->live_sources();
    return m ? *m : none;
}

std::shared_ptr<const jnext::dbg::VariableStore> Debugger::variables() const {
    impl_->recheck();   // a reader never sees a stale map or its store
    const SourceMap* m = impl_->live_sources();
    return m ? m->variables() : nullptr;
}

Debugger::SourceMapStatus Debugger::source_map_status() const {
    impl_->recheck();
    SourceMapStatus st;
    if (impl_->sources_owner == Impl::StoreOwner::User) {
        st.by_user = true;
        st.file    = impl_->source_map.loaded_file();
        if (impl_->user_sources_stale) {
            st.state  = SourceMapStatus::State::Stale;
            st.reason = impl_->source_reason;
        } else {
            st.state = SourceMapStatus::State::Attached;
        }
    } else if (!impl_->source_map.empty()) {
        st.state = SourceMapStatus::State::Attached;
        st.file  = impl_->source_map.loaded_file();
    } else {
        st.reason = impl_->source_reason;
    }
    st.pending = impl_->sources_pending();
    st.dot     = st.state == SourceMapStatus::State::Attached && impl_->source_map.dot();
    return st;
}

uint8_t Debugger::effective_page(uint16_t addr) const {
    // A non-local facade has no fetch prediction: the slot's page (plan section 11,
    // "Overlays in the fetch identity": source lookup uses the slot's page).
    if (!impl_->emu) {
        if (!impl_->serves(Capability::MmuSlots)) return 0;
        return impl_->target.mmu_slots()[addr >> 13].effective_page;
    }
    return impl_->emu->mmu().get_effective_page(addr >> 13);
}

MemSpace Debugger::source_page(uint16_t addr) const {
    if (!impl_->emu) {
        if (!impl_->serves(Capability::MmuSlots)) return MemSpace::cpu();
        return impl_->target.mmu_slots()[addr >> 13].space;
    }
    return impl_->emu->predict_fetch(addr);
}

const SourceLocation* Debugger::source_location(uint16_t addr) const {
    impl_->recheck();
    const SourceMap* m = impl_->live_sources();
    if (!m || m->empty()) return nullptr;
    return m->lookup(source_page(addr), addr);
}

const SourceLocation* Debugger::source_location(MemSpace space, uint16_t addr) const {
    impl_->recheck();
    const SourceMap* m = impl_->live_sources();
    if (!m || m->empty()) return nullptr;
    return m->lookup(space, addr);
}

std::vector<uint32_t> Debugger::executed_source_lines(const std::string& file) const {
    std::vector<uint32_t> lines;
    if (!impl_->mem_cov) return lines;
    impl_->recheck();
    const SourceMap* m = impl_->live_sources();
    if (!m || m->empty()) return lines;
    // A line is executed when ANY byte of any of its ranges holds an X mark:
    // the range [lo, hi_excl) of space S is the offsets space_offset(S, lo..hi-1).
    for (const SourceMap::FileRange& r : m->file_ranges(file)) {
        if (!lines.empty() && lines.back() == static_cast<uint32_t>(r.line)) continue;
        for (uint32_t a = r.lo; a < r.hi_excl; ++a) {
            if (impl_->mem_cov->get(r.space, space_offset(r.space, static_cast<uint16_t>(a))) &
                COVERAGE_EXEC) {
                lines.push_back(static_cast<uint32_t>(r.line));
                break;
            }
        }
    }
    return lines;
}

const SourceLocation* Debugger::source_location() const {
    return source_location(registers().PC);
}

Debugger::SidecarLoad Debugger::load_program_sidecars(const std::string& program_path) {
    namespace fs = std::filesystem;
    using Owner = Impl::StoreOwner;
    // GH #434: the call-stack tracker follows the store, whichever way this returns.
    struct SyncOnExit {
        Impl* impl;
        ~SyncOnExit() { impl->sync_call_stack(); }
    } sync_on_exit{impl_.get()};
    SidecarLoad out;
    const fs::path program(program_path);
    auto log = Log::debugger();
    // The refusal of a false verdict, in the words of the machine it was judged on.
    auto bad = [this]() {
        return impl_->mismatch_reason("the loaded program's bytes differ from its binary identity");
    };

    // A writer first (a pending landing is judged against the machine as it is
    // now), then the new generation: the sidecars about to be attached belong
    // to the program loaded now. The user's source map is carried into it
    // without a second verification - the machine has not changed since.
    const uint64_t drops = impl_->source_drops;
    impl_->recheck();
    const uint64_t gen = impl_->begin_generation();
    impl_->bump_revision();   // GH #428: symbols / source map may change below
    if (impl_->sources_owner == Owner::User) impl_->user_sources_gen = gen;
    // The reason the previous program's map went (just now) outlives the load
    // of a program with no map of its own; anything older does not.
    else if (impl_->source_drops == drops) impl_->source_reason.clear();
    struct Attached {
        Impl* impl;
        uint64_t gen;
        ~Attached() {
            impl->attach_gen            = gen;
            impl->pause_verify_sidecar  = false;
            impl->sync_verify_window();
            impl->cache_push_current();
        }
    } attached{impl_.get(), gen};
    // The previous program's identity checks went with its sidecars.
    impl_->drop_sidecar_checks();

    // On a target the program is judged where it stands now, never pending, against the
    // file named here. With no registers (no debuggee, a lost link) the slots it shows are
    // not the program's: nothing is placed, judged or read, and the caller loads again once
    // there is state (an upload does, after it has set the CPU and the slots).
    if (!impl_->emu) {
        impl_->remote_program.clear();
        if (const std::string why = impl_->remote_no_debuggee(); !why.empty()) {
            impl_->drop_sidecars(why);
            out.problem = "sources of '" + program_path + "' not loaded: " + why;
            log->warn("{}", out.problem);
            return out;
        }
        impl_->remote_program = program_path;
    }

    // The SLD sidecar is read ONCE (design 9.1: one file, two transactions) and
    // judged here, before the symbols, because its labels join them; it is logged
    // below, in today's order.
    const auto memory = nextbuild_sidecar(program);
    SourceMap candidate;
    SymbolTable sld_labels;
    const SourceMapLoadResult parsed = load_sld_sidecar(candidate, program_path, &sld_labels);
    const bool user_sources = impl_->sources_owner == Owner::User;
    const bool tape         = impl_->emu && program_loads_later(program_path);
    std::optional<bool> identity;   // only a source half that loaded, from memory
    if (parsed && !tape && !user_sources)
        identity = impl_->verify_identity(candidate);
    const bool mismatch = identity && !*identity;

    // `<stem>.map`, a z88dk map (design 6.1, D10), is read ONCE for its two halves
    // (two transactions, design 9.1). Its source half is used only when no SLD
    // sidecar exists at all; its symbols only when no Memory.txt exists, last of
    // the program's symbol sources. A file with no symbol and no line record is not
    // a z88dk map: ignored, nothing reported. When the user's source map is kept only
    // its source half is skipped (logged, as for the SLD); its symbols follow D10's own
    // rules (not when the user owns the symbols or a Memory.txt exists).
    const auto zpath = z88dk_map_sidecar(program);
    SymbolTable zsyms;
    SourceMap zsrc;
    SourceMapLoadResult zparsed;
    int zn = -1;
    // The ONE function that places a rule-4 record or symbol (design 9.4, 10.4):
    // the RAM page the MMU maps at its address now, as `source_page()` answers.
    // A tape binds at the load call too (#344 D17).
    const SymbolSpaceOf fetch_space = [this](uint16_t a) { return source_page(a); };
    if (zpath) {
        zn = zsyms.load_z88dk_map(zpath->string());
        zsyms.bind(fetch_space);
        if (parsed.file.empty())
            zparsed = load_z88dk_source_map(zsrc, zpath->string(), fetch_space, Z88dkListings::Beside);
        else
            zparsed.count = 0;   // the SLD speaks for the source half
    }
    std::optional<bool> zidentity;
    if (zpath && zparsed.count > 0 && !tape) zidentity = impl_->verify_identity(zsrc);
    const bool zmismatch = zidentity && !*zidentity;
    // A tape's maps are judged where the CPU first runs their code (design 6.2).
    const bool sld_pending = parsed && tape && !user_sources && !candidate.verify_spans().empty();
    const bool z_pending   = zpath && zparsed.count > 0 && tape && !zsrc.verify_spans().empty();
    const bool zsyms_attach = zn > 0 && !memory && !zmismatch;
    // Its labels go with it (D7): not when the file is refused whole (labels < 0),
    // not when its identity is another build's, not when the user's source map is
    // kept (the SLD is then not loaded at all); yes when only its source records
    // are refused, and beside a tape. An SLD with no label is not a symbol source.
    const bool sld_labels_attach = parsed.labels > 0 && !mismatch && !user_sources;

    // Symbols. The user's store is never touched; a previous program's
    // sidecar symbols never survive into a program they do not describe —
    // not when it has no symbol sidecar, and not when its Memory.txt is unusable.
    if (impl_->symbols_owner == Owner::User) {
        // The user's map (`--map`, Load MAP) takes its rule-4 pages at every
        // program load, whatever sidecars exist (design 9.4).
        impl_->toolchain_symbols.bind(fetch_space);
        if (memory)
            log->info("Kept the loaded symbols '{}'; not loading '{}'",
                      impl_->toolchain_symbols.loaded_file(), memory->string());
        else if (sld_labels_attach)
            log->info("Kept the loaded symbols '{}'; not loading '{}'",
                      impl_->toolchain_symbols.loaded_file(), parsed.file);
        else if (zsyms_attach)
            log->info("Kept the loaded symbols '{}'; not loading '{}'",
                      impl_->toolchain_symbols.loaded_file(), zpath->string());
    } else {
        // The program's symbols: each sidecar in order, first wins.
        SymbolTable store;
        int n = 0;
        bool attached_symbols = false;
        if (memory) {
            std::string why;
            const int m = store.load_nextbuild_memory(memory->string(), &why);
            if (m >= 0) {
                n += m;
                attached_symbols = true;
                log->info("Loaded {} NextBuild symbols from '{}'", m, memory->string());
            } else {
                out.symbols_unreadable = true;
                add_problem(out, "NextBuild symbols '" + memory->string() + "' rejected: " + why);
                log->warn("Could not read NextBuild symbols '{}': {}", memory->string(), why);
            }
        }
        if (sld_labels_attach) {
            store.merge(sld_labels);
            n += parsed.labels;
            attached_symbols = true;
            log->info("Loaded {} SLD labels from '{}'", parsed.labels, parsed.file);
        }
        if (zsyms_attach) {
            store.merge(zsyms);
            n += zn;
            attached_symbols = true;
            log->info("Loaded {} z88dk symbols from '{}'", zn, zpath->string());
        }
        if (attached_symbols) {
            impl_->toolchain_symbols = std::move(store);
            impl_->symbols_owner     = Owner::Sidecar;
            out.symbols              = n;
        } else if (impl_->symbols_owner == Owner::Sidecar) {
            impl_->toolchain_symbols.clear();
            impl_->symbols_owner = Owner::None;
        }
    }
    impl_->recompose_names();   // GH #387: the toolchain layer changed (or was bound) above

    // The source map, under the same ownership rule.
    if (user_sources) {
        // On a target a landing never judges the user's map: it is judged now, against this
        // program, and a different build makes it stale.
        if (!impl_->emu && !impl_->source_map.dot()) {
            const std::string program_detail = impl_->remote_detail;   // the sidecar's, below
            const std::optional<bool> uid = impl_->verify_identity(impl_->source_map);
            if (uid && !*uid) {
                impl_->user_sources_stale = true;
                impl_->source_reason = impl_->mismatch_reason("");
                log->error("The loaded source map '{}' is stale: {}", impl_->source_map.loaded_file(),
                           impl_->source_reason);
            } else {
                impl_->user_sources_stale = false;
                impl_->source_reason.clear();
            }
            impl_->remote_detail = program_detail;
        }
        if (parsed)
            log->info("Kept the loaded source map '{}'; not loading '{}'",
                      impl_->source_map.loaded_file(), candidate.loaded_file());
        else if (zpath && zmismatch) {
            // Its binaries are another build's: the whole map is rejected, symbols included,
            // whether or not its source lines would have been used.
            log->error("Rejected z88dk source map '{}': {}", zsrc.loaded_file(), bad());
            add_problem(out, "source map '" + zsrc.loaded_file() + "' rejected: " + bad());
        } else if (zpath && zparsed.count > 0) {
            log->info("Kept the loaded source map '{}'; not loading the source lines of '{}'",
                      impl_->source_map.loaded_file(), zpath->string());
            // Its symbols are still its own, and wait for its program like its lines would.
            if (z_pending && zsyms_attach && impl_->symbols_owner == Owner::Sidecar)
                impl_->add_check(zsrc, /*user=*/false, /*sources=*/false, /*symbols=*/true);
        }
        return out;
    }
    if (impl_->sources_owner == Owner::Sidecar) {
        impl_->source_map.clear();
        impl_->sources_owner = Owner::None;
    }
    if (!parsed) {
        if (parsed.error != "no adjacent SLD sidecar") {
            log->error("Rejected SLD source map '{}': {}", parsed.file, parsed.error);
            const std::string why = "source map '" + parsed.file + "' rejected: " + parsed.error;
            add_problem(out, why);
            impl_->source_reason = why;
            return out;
        }
        // No SLD sidecar: the z88dk map's source half, under the same rules.
        if (!zpath) return out;
        const std::string zfile = zpath->string();
        // Why a listing was dropped matters most when none is left to supply the lines.
        for (const std::string& n : zparsed.listing_notes)
            log->warn("z88dk listings for '{}': {}", zfile, n);
        if (zparsed.count == 0) return out;
        if (zparsed.count < 0) {
            log->error("Rejected z88dk source map '{}': {}", zfile, zparsed.error);
            const std::string why = "source map '" + zfile + "' rejected: " + zparsed.error;
            add_problem(out, why);
            impl_->source_reason = why;
            return out;
        }
        if (zmismatch) {
            log->error("Rejected z88dk source map '{}': {}", zsrc.loaded_file(), bad());
            const std::string why = "source map '" + zsrc.loaded_file() + "' rejected: " + bad();
            add_problem(out, why);
            impl_->source_reason = why;
            return out;
        }
        impl_->source_map    = std::move(zsrc);
        impl_->sources_owner = Owner::Sidecar;
        out.sources = zparsed.count;
        out.sources_pending = z_pending;
        log->info("Loaded {} z88dk source lines from '{}'{}{}", zparsed.count,
                  impl_->source_map.loaded_file(),
                  zparsed.listings > 0 ? " and " + std::to_string(zparsed.listings) +
                                                   (zparsed.listings == 1 ? " listing" : " listings")
                                       : std::string(),
                  z_pending ? std::string(kPendingNote)
                  : !impl_->emu ? impl_->remote_note(zidentity)
                                : identity_note(impl_->source_map, zparsed, zidentity));
        if (!impl_->emu && !zidentity)
            log->warn("z88dk source map '{}' is not checked against the target: {}",
                      impl_->source_map.loaded_file(), impl_->remote_detail);
        if (z_pending)
            impl_->add_check(impl_->source_map, /*user=*/false, /*sources=*/true,
                             /*symbols=*/zsyms_attach && impl_->symbols_owner == Owner::Sidecar);
        return out;
    }
    // A tape is loaded by the machine over the frames that follow: its map attaches at
    // once, and is judged where the CPU first runs its code (sld_pending).
    if (mismatch) {
        log->error("Rejected SLD source map '{}': {}", candidate.loaded_file(), bad());
        const std::string why = "source map '" + candidate.loaded_file() + "' rejected: " + bad();
        add_problem(out, why);
        impl_->source_reason = why;
        return out;
    }
    impl_->source_map    = std::move(candidate);
    impl_->sources_owner = Owner::Sidecar;
    out.sources = parsed.count;
    out.sources_pending = sld_pending;
    log->info("Loaded {} SLD source traces from '{}'{}", parsed.count,
              impl_->source_map.loaded_file(),
              sld_pending ? std::string(kPendingNote)
              : !impl_->emu ? impl_->remote_note(identity)
              : identity ? " (program identity verified)" : "");
    if (!impl_->emu && !identity)
        log->warn("SLD source map '{}' is not checked against the target: {}",
                  impl_->source_map.loaded_file(), impl_->remote_detail);
    if (sld_pending)
        impl_->add_check(impl_->source_map, /*user=*/false, /*sources=*/true,
                         /*symbols=*/impl_->symbols_owner == Owner::Sidecar);
    return out;
}

uint64_t Debugger::Impl::begin_generation() {
    ++generation_counter;
    if (emu) {   // the published counter and the trace markers are the local machine's
        ds().set_load_generation(generation_counter);
        note_generation(generation_counter);
    }
    return generation_counter;
}

void Debugger::Impl::cache_push_current() {
    Attachment a;
    a.generation    = attach_gen;
    a.source_reason = source_reason;
    if (sources_owner == StoreOwner::Sidecar)
        a.sources = std::make_shared<const SourceMap>(source_map);
    if (symbols_owner == StoreOwner::Sidecar)
        a.symbols = std::make_shared<const SymbolTable>(toolchain_symbols);   // never `names`: GH #387
    for (const auto& c : checks)
        if (!c.user) a.checks.push_back(c);
    cache_erase(attach_gen);
    attach_cache.push_back(std::move(a));
    while (attach_cache.size() > ATTACH_CACHE_MAX) attach_cache.pop_front();
}

void Debugger::Impl::cache_erase(uint64_t generation) {
    for (auto it = attach_cache.begin(); it != attach_cache.end(); ++it) {
        if (it->generation == generation) {
            attach_cache.erase(it);
            return;
        }
    }
}

const Debugger::Impl::Attachment* Debugger::Impl::cache_find(uint64_t generation) const {
    for (const auto& a : attach_cache)
        if (a.generation == generation) return &a;
    return nullptr;
}

void Debugger::Impl::note_generation(uint64_t generation) {
    const TraceLog& t = emu->trace_log();
    const uint64_t rec = t.recorded();
    // A cold boot made a new TraceLog: the old sequence numbers mean nothing.
    if (!trace_gens.empty() && rec < trace_gens.back().first) trace_gens.clear();
    if (trace_gens.empty() || trace_gens.back().second != generation)
        trace_gens.emplace_back(rec, generation);
    // Markers older than the oldest retained entry are not needed (keep one).
    const uint64_t oldest = rec - t.size();
    while (trace_gens.size() >= 2 && trace_gens[1].first <= oldest)
        trace_gens.erase(trace_gens.begin());
}

uint64_t Debugger::Impl::generation_of_seq(uint64_t seq) const {
    uint64_t g = trace_gen_initial;
    for (const auto& m : trace_gens) {
        if (m.first > seq) break;
        g = m.second;
    }
    return g;
}

void Debugger::Impl::drop_sidecars(const std::string& why) {
    if (symbols_owner == StoreOwner::Sidecar) {
        toolchain_symbols.clear();
        symbols_owner = StoreOwner::None;
        recompose_names();
        pending_log.push_back("Dropped the program's symbols: " + why);
    }
    if (sources_owner == StoreOwner::Sidecar) {
        const std::string format = source_map.format();
        source_map.clear();
        sources_owner = StoreOwner::None;
        source_reason = why;
        ++source_drops;
        pending_log.push_back("Dropped the program's " + format + " source map: " + why);
    }
}

// The one place the lifetime rules run (design §6.5). Pending flags are
// cleared before anything is logged: a listener may call a reader back.
void Debugger::Impl::recheck() {
    if (!emu) return;
    if (!landing_pending && !ring_pending && !pause_verify_sidecar && !pause_verify_user &&
        !verify_due)
        return;
    recheck_pending();
    sync_call_stack();   // GH #434: a landing or a verdict can attach, restore or drop the store
}

void Debugger::Impl::recheck_pending() {
    // GH #344 stage 3 - the verdicts the verify hook recorded in guest execution come
    // first: a landing below is judged against the map as that verdict left it.
    if (verify_due) apply_deferred();
    const uint64_t g = ds().load_generation();
    auto identity = [this]() { return verify_identity(source_map); };
    auto verify_user = [&](bool carried_by_landing) {
        if (source_map.dot()) {
            // GH #351: a dot command's map is never judged whole from memory, nor made
            // stale by a landing - the guest loads the command when it is typed. Its
            // checks are re-derived by dot_landing() below.
            user_sources_gen   = g;
            user_sources_stale = false;
            source_reason.clear();
            return;
        }
        const std::optional<bool> id = identity();
        // Judged whole now: whatever was still to be checked is settled by this.
        checks.erase(std::remove_if(checks.begin(), checks.end(),
                                    [](const DeferredCheck& c) { return c.user; }),
                     checks.end());
        if (id && *id) {
            user_sources_gen   = g;
            user_sources_stale = false;
            source_reason.clear();
            if (carried_by_landing) {
                pause_verify_user  = true;
                pause_verify_clock = emu->clock().get();
            }
            return;
        }
        user_sources_stale = true;
        user_sources_gen   = g;
        source_reason = id ? "its binary identity does not match the program now in memory"
                           : "it carries no binary identity to check against the program now "
                             "in memory";
        pending_log.push_back("The loaded source map '" + source_map.loaded_file() +
                              "' is stale: " + source_reason);
    };

    if (landing_pending || ring_pending) {
        const bool fresh = landing_pending && g == generation_counter;
        landing_pending = ring_pending = false;
        if (sources_owner == StoreOwner::User && source_map.dot()) dot_landing(fresh);
        if (fresh) {
            // Tier 2: a program, snapshot, RZX or reset put this machine here.
            if (symbols_owner == StoreOwner::Sidecar || sources_owner == StoreOwner::Sidecar) {
                const bool has_src = sources_owner == StoreOwner::Sidecar;
                const std::optional<bool> id =
                    has_src ? identity() : std::optional<bool>{};
                if (id && *id) {
                    pause_verify_sidecar = true;
                    pause_verify_clock   = emu->clock().get();
                    drop_sidecar_checks();   // judged whole: nothing left to wait for
                } else {
                    drop_sidecar_checks();
                    // attach_gen is the PREVIOUS generation here: its cached record
                    // is still right for that history, so a rewind into it brings
                    // the map back. (The landing's own generation has no record.)
                    drop_sidecars(id ? "its binary identity does not match the program now "
                                       "in memory"
                                     : "the machine was reset or replaced and it has no binary "
                                       "identity to check");
                }
            }
            const bool kept = symbols_owner == StoreOwner::Sidecar ||
                              sources_owner == StoreOwner::Sidecar;
            attach_gen = g;
            if (kept) cache_push_current();
            if (sources_owner == StoreOwner::User) verify_user(true);
        } else {
            // Tier 1: a ring landing, back into a recorded history.
            if (g != attach_gen) {
                const Attachment* rec = cache_find(g);
                const char* before = "this point of the history is before the program was loaded";
                if (symbols_owner != StoreOwner::User) {
                    const bool had = symbols_owner == StoreOwner::Sidecar;
                    if (rec && rec->symbols) {
                        toolchain_symbols = *rec->symbols;
                        symbols_owner = StoreOwner::Sidecar;
                        recompose_names();
                        pending_log.push_back("Restored the program's symbols of this "
                                              "point in the history");
                    } else {
                        toolchain_symbols.clear();
                        symbols_owner = StoreOwner::None;
                        recompose_names();
                        if (had)
                            pending_log.push_back("Dropped the program's symbols: " +
                                                  std::string(before));
                    }
                }
                if (sources_owner != StoreOwner::User) {
                    const bool had = sources_owner == StoreOwner::Sidecar;
                    if (rec && rec->sources) {
                        source_map    = *rec->sources;
                        sources_owner = StoreOwner::Sidecar;
                        pending_log.push_back("Restored the program's " + source_map.format() +
                                              " source map of this point in the history");
                    } else {
                        const std::string format = source_map.format();
                        source_map.clear();
                        sources_owner = StoreOwner::None;
                        if (had) {
                            ++source_drops;
                            pending_log.push_back("Dropped the program's " + format +
                                                  " source map: " + std::string(before));
                        }
                    }
                    source_reason = rec ? rec->source_reason : (had ? before : "");
                }
                // The sidecar checks still to make are that generation's, too.
                drop_sidecar_checks();
                if (rec)
                    for (const auto& c : rec->checks) checks.push_back(c);
                attach_gen = g;
                pause_verify_sidecar = false;   // it described the generation left
            }
            if (sources_owner == StoreOwner::User && g != user_sources_gen) {
                // A user's map still waiting for its program is not judged by landing
                // somewhere else: it is judged where its code first runs.
                const bool waiting = std::any_of(checks.begin(), checks.end(),
                                                 [](const DeferredCheck& c) { return c.user; });
                if (waiting) user_sources_gen = g;
                else verify_user(false);
            }
        }
    }

    if ((pause_verify_sidecar || pause_verify_user) && ds().paused() &&
        emu->clock().get() != pause_verify_clock) {
        const bool sc = pause_verify_sidecar, us = pause_verify_user;
        pause_verify_sidecar = pause_verify_user = false;
        if (sc && sources_owner == StoreOwner::Sidecar) {
            const std::optional<bool> id = identity();
            if (id && !*id) {
                cache_erase(attach_gen);
                drop_sidecars("its binary identity no longer matches the program in memory");
                drop_sidecar_checks();
            }
        }
        if (us && sources_owner == StoreOwner::User) {
            const std::optional<bool> id = identity();
            if (id && !*id) {
                user_sources_stale = true;
                source_reason = "its binary identity no longer matches the program in memory";
                pending_log.push_back("The loaded source map '" + source_map.loaded_file() +
                                      "' is stale: " + source_reason);
            }
        }
    }

    sync_verify_window();
    std::vector<std::string> lines;
    lines.swap(pending_log);
    if (!lines.empty()) bump_revision();   // GH #428: a store was dropped / restored / marked stale
    for (const auto& l : lines) self->log(CLIENT_NONE, LogLevel::Info, l);
}

void Debugger::Impl::machine_replaced() {
    arm(PauseReason::Kind::None, CLIENT_NONE);
    // Only marks the landing; recheck() judges it when somebody reads. The
    // machine may still be half-built here (inside init() or a warm start).
    if (ds().restoring_from_rewind()) {
        ring_pending = true;
        note_generation(ds().load_generation());
    } else {
        begin_generation();
        landing_pending = true;
    }
}

// ---------------------------------------------------------------------------
// The steps
// ---------------------------------------------------------------------------

namespace {

// Would a live, unconditional, non-transient `Execute` Stop (a breakpoint, not
// a script rule) have stopped an instruction of the retained trace? Only what
// does not depend on the machine of then can be answered: the filter against
// the Event the trace entry recorded (`EventFilter::matches`, the same
// predicate the live gate asks).
bool history_stop_at(const EventTable& events, const TraceEntry& te) {
    Event ev;
    ev.kind      = EventKind::Execute;
    ev.pc        = te.pc;
    ev.phys_page = te.mmu[te.pc >> 13];
    ev.space     = te.fetch_space();
    for (const auto& e : events.entries()) {
        if (!e.live || e.transient || e.once_fired || e.kind != EventKind::Execute) continue;
        if (e.condition || e.handler || e.action != Action::Stop) continue;
        if (!e.filter.matches(ev)) continue;
        return true;
    }
    return false;
}

}  // namespace

Result Debugger::source_step(ClientId by, SourceStep kind) {
    if (!impl_->emu) return Result::Unsupported;
    if (const Result nested = impl_->refuse_inside_delivery("source_step"); nested != Result::Ok)
        return nested;
    impl_->recheck();
    if (!impl_->live_sources() || impl_->source_map.empty()) return Result::RefusedUnavailable;

    // ── Backwards: find the target in the retained trace, then step_back() ──
    if (kind == SourceStep::Back || kind == SourceStep::ReverseContinue) {
        const std::string verb =
            kind == SourceStep::Back ? "Source Step Back" : "Reverse Continue";
        const TraceLog& trace = impl_->emu->trace_log();
        if (!trace.enabled()) {
            impl_->explain_rewind_refusal(by, verb, "the instruction trace is off");
            return Result::RefusedUnavailable;
        }
        // A copy: a handler may replace the map, and the pointer with it.
        std::optional<SourceLocation> here;
        if (const SourceLocation* p = source_location()) here = *p;
        // After a Frame Back or a slider jump the trace still holds the
        // history the machine left: only what ran BEFORE now is "back".
        const uint64_t now = impl_->emu->clock().get();
        const size_t size = trace.size();
        // An entry from before a landing is another machine's history (a
        // different generation): Back never crosses it (design §6.5).
        const uint64_t cur_gen = impl_->ds().load_generation();
        const uint64_t base_seq = trace.recorded() - size;
        auto same_gen = [&](size_t index) {
            return impl_->generation_of_seq(base_seq + index) == cur_gen;
        };
        // GH #340 (E23-08): an entry names the memory it was fetched from
        // (kind and index, recorded at its M1), so the source map is asked
        // with that identity; cpu() = none recorded, no location.
        auto at_entry = [&](size_t index) -> const SourceLocation* {
            const TraceEntry& te = trace.at(index);
            const MemSpace s = te.fetch_space();
            return s == MemSpace::cpu() ? nullptr : impl_->source_map.lookup(s, te.pc);
        };
        for (size_t i = size; i > 0; --i) {
            const TraceEntry& te = trace.at(i - 1);
            if (te.cycle >= now || !same_gen(i - 1)) continue;
            const SourceLocation* at = at_entry(i - 1);
            if (!at) continue;
            size_t target = i - 1;
            if (kind == SourceStep::Back) {
                // A position repeated across consecutive instructions (a loop on
                // one line, or several records for one statement) is one step.
                if (here && SourceMap::same_position(*here, *at)) continue;
                // Land on the statement's first instruction: the inverse of
                // Into, which runs through unmapped code and over the
                // statement's own instructions.
                const SourceLocation pos = *at;
                for (size_t k = target; k > 0; --k) {
                    if (!same_gen(k - 1)) break;
                    const SourceLocation* older = at_entry(k - 1);
                    if (!older) continue;
                    if (!SourceMap::same_position(pos, *older)) break;
                    target = k - 1;
                }
            } else if (!history_stop_at(impl_->events, te) &&
                       !impl_->ds().breakpoints().has_pc(te.pc)) {
                continue;
            }
            // step_back(n) lands on trace[size - n].pc.
            return step_back(by, static_cast<uint32_t>(size - target));
        }
        impl_->explain_rewind_refusal(
            by, verb,
            kind == SourceStep::Back
                ? "no earlier mapped source position in the retained trace"
                : "no earlier source breakpoint in the retained trace");
        return Result::RefusedUnavailable;
    }

    // ── Forwards ────────────────────────────────────────────────────────────
    const Result gate = impl_->execute_gate();
    if (gate != Result::Ok) return gate;

    // Pause ownership and the stop evidence exactly as `step_into()` handles
    // them: this is a run of the same Step.
    const ClientId origin =
        !impl_->ds().paused()                ? CLIENT_NONE
        : impl_->pause_origin != CLIENT_NONE ? impl_->pause_origin
                                             : state().pause_reason.by;
    if (!impl_->ds().paused()) impl_->ds().pause();
    impl_->arm(PauseReason::Kind::Step, by);
    impl_->pause_origin = origin;
    impl_->ds().clear_stop_evidence();

    auto stopped_by_event = [this]() {
        return impl_->event_stop_latched || impl_->ds().magic_stop() || impl_->ds().watch_stop();
    };
    auto finish = [this, &stopped_by_event]() {
        impl_->ds().pause();
        // An event's own stop is the reason, as for step_into().
        if (stopped_by_event()) impl_->armed_reason = PauseReason::Kind::None;
        return Result::Ok;
    };

    // A copy: a handler may load a map mid-step and invalidate the pointer.
    std::optional<SourceLocation> start;
    if (const SourceLocation* p = source_location()) start = *p;
    const size_t start_depth = impl_->emu->call_stack().frames().size();
    // No statement under the PC, or nowhere to step out to: one instruction,
    // which is where an unmapped stretch is left from.
    if (!start || (kind == SourceStep::Out && start_depth == 0)) {
        impl_->target.step_instruction();
        return finish();
    }

    // Has the step reached its boundary, with the machine where it is now?
    auto reached = [&]() {
        const SourceLocation* now = source_location();
        const size_t depth = impl_->emu->call_stack().frames().size();
        const bool moved = now && !SourceMap::same_position(*start, *now);
        switch (kind) {
            case SourceStep::Into: return moved;
            case SourceStep::Over: return moved && depth <= start_depth;
            case SourceStep::Out:  return now != nullptr && depth < start_depth;
            case SourceStep::Back:
            case SourceStep::ReverseContinue: break;   // handled above
        }
        return false;
    };

    const uint64_t start_cycle = impl_->emu->clock().get();
    const uint64_t cycle_budget =
        static_cast<uint64_t>(SOURCE_STEP_FRAME_LIMIT) * impl_->emu->timing().master_cycles_per_frame;
    for (int n = 0; n < SOURCE_STEP_LIMIT; ++n) {
        impl_->target.step_instruction();
        impl_->ds().pause();
        if (stopped_by_event()) return finish();

        // GH #584: a slot can end inside an instruction (a DD/FD run cut after a prefix M1,
        // Z80Cpu::prefix_pending()): that PC is no instruction start, so neither a boundary nor a
        // delivery below applies to it, as in run_frame().
        const bool inside_instr = impl_->emu->cpu().prefix_pending() != 0;
        if (!inside_instr && reached()) return finish();

        // A HALT with interrupts disabled ends only on an NMI or a reset;
        // each Step at it would spend two frames finding that out.
        if (impl_->emu->cpu().is_halted() && !impl_->emu->cpu().get_registers().IFF1) {
            log(by, LogLevel::Warn,
                "Source step stopped at a HALT with interrupts disabled");
            return finish();
        }
        if (impl_->emu->clock().get() - start_cycle >= cycle_budget) {
            log(by, LogLevel::Warn,
                "Source step stopped after " + std::to_string(SOURCE_STEP_FRAME_LIMIT) +
                    " frames without reaching a source boundary");
            return finish();
        }

        // The next instruction gets the delivery a run would give it, before
        // it runs: the legacy PC breakpoint, then the `Execute` subscriptions
        // through the backend's own gate — handlers run, a `Stop` stops with
        // its hit and `once` recorded (`run_frame()`'s order).
        const uint16_t pc = impl_->emu->cpu().get_registers().PC;
        if (!inside_instr && impl_->ds().should_break(pc)) return finish();
        if (!inside_instr && impl_->ds().execute_events_armed()) {
            DebugState::GuestExecutionScope guest(impl_->ds());
            if (impl_->ds().run_execute_gate(pc)) return finish();
        }
        if (stopped_by_event()) return finish();
        // A handler may have moved the PC (§4.2a). The new address got no
        // delivery of its own — as in a run, the redirect target simply runs
        // next — but it may already be the step's boundary.
        if (impl_->emu->cpu().get_registers().PC != pc && reached()) return finish();
    }
    log(by, LogLevel::Warn,
        "Source step stopped after " + std::to_string(SOURCE_STEP_LIMIT) +
            " instructions without reaching a source boundary");
    return finish();
}

}  // namespace dbg
}  // namespace jnext
