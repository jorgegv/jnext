#include "remote/dzrp/dzrp_target.h"

#include <algorithm>
#include <cstdio>
#include <set>

#include "core/log.h"
#include "debug/inspect.h"
#include "debug/step_successors.h"
#include "remote/dzrp/dzrp_registers.h"
#include "video/sprites.h"

namespace jnext {
namespace remote {
namespace dzrp {

using jnext::dbg::Access;
using jnext::dbg::Capability;
using jnext::dbg::ConstBytes;
using jnext::dbg::Expected;
using jnext::dbg::make_ok;
using jnext::dbg::make_refused;
using jnext::dbg::MemSpace;
using jnext::dbg::PAGE_ANY;
using jnext::dbg::RegId;
using jnext::dbg::RegisterValidity;
using jnext::dbg::Result;
using jnext::dbg::ServiceStep;
using jnext::dbg::SlotInfo;
using jnext::dbg::TargetStop;

namespace {

constexpr std::size_t kPageBytes = 0x2000;
constexpr std::size_t kLineBytes = 256;
constexpr std::size_t kRegisterReply = 37;   // 12 words, R, I, IM, reserved, Nslots, 8 slots

struct CapReq {
    Capability                capability;
    std::vector<std::uint8_t> commands;
};

/// What each capability needs of the remote: every command must be in its set. The two
/// "while running" capabilities are a property of the jnext profile, not of a command.
const std::vector<CapReq>& capability_table() {
    static const std::vector<CapReq> t = {
        {Capability::Run, {CMD_CONTINUE}},
        {Capability::Pause, {CMD_PAUSE}},
        // A step and a run to cursor are CMD_CONTINUE with temporaries, and a step that has not
        // finished in time is ended with CMD_PAUSE.
        {Capability::InstructionStep, {CMD_CONTINUE, CMD_PAUSE}},
        {Capability::RunToCursor, {CMD_CONTINUE, CMD_PAUSE}},
        {Capability::ExecuteBreakpoints, {CMD_ADD_BREAKPOINT, CMD_REMOVE_BREAKPOINT}},
        {Capability::Watchpoints, {CMD_ADD_WATCHPOINT, CMD_REMOVE_WATCHPOINT}},
        {Capability::CommandsWhileRunning, {}},
        {Capability::MemoryWhileRunning, {}},
        {Capability::RegisterWrite, {CMD_SET_REGISTER}},
        {Capability::Memory, {CMD_READ_MEM, CMD_WRITE_MEM}},
        {Capability::PhysicalMemory, {CMD_READ_BANK_MEM, CMD_WRITE_BANK_MEM}},
        {Capability::MmuSlots, {CMD_GET_REGISTERS, CMD_SET_SLOT}},
        {Capability::NextRegs, {CMD_GET_TBBLUE_REG}},
        {Capability::Ports, {CMD_READ_PORT, CMD_WRITE_PORT}},
        {Capability::SpriteData, {CMD_GET_SPRITES, CMD_GET_SPRITE_PATTERNS}},
        {Capability::SpritePaletteClip,
         {CMD_GET_SPRITES_PALETTE, CMD_GET_SPRITES_CLIP_WINDOW_AND_CONTROL}},
    };
    return t;
}

void put16(std::vector<std::uint8_t>& v, std::uint16_t x) {
    v.push_back(static_cast<std::uint8_t>(x & 0xFF));
    v.push_back(static_cast<std::uint8_t>(x >> 8));
}

/// Runs of consecutive line numbers, each at most 128 lines (a block size is 16 bits).
std::vector<std::pair<int, int>> runs_of(const std::vector<int>& lines) {
    std::vector<std::pair<int, int>> out;   // first line, count
    for (int l : lines) {
        if (!out.empty() && out.back().first + out.back().second == l && out.back().second < 128)
            ++out.back().second;
        else
            out.push_back({l, 1});
    }
    return out;
}

std::string version_string(const std::uint8_t v[3]) {
    return std::to_string(v[0]) + "." + std::to_string(v[1]) + "." + std::to_string(v[2]);
}

}  // namespace

// ── lifetime, identity ──────────────────────────────────────────────────────

DzrpTarget::DzrpTarget(std::unique_ptr<DzrpClient> client) : cl_(std::move(client)) {
    no_debuggee_ = cl_->profile() == Profile::DezogifNg;   // CMD_INIT left no program (R1.2)
    info_.kind    = jnext::dbg::TargetKind::Remote;
    info_.name    = cl_->remote().name;
    info_.version = version_string(cl_->remote().version);
    info_.link    = cl_->link().describe();
    if (cl_->state() != SessionState::Ready) {
        lost_        = true;
        lost_reason_ = cl_->error().empty() ? "the session is not ready" : cl_->error();
    }
    compute_capabilities();
}

DzrpTarget::~DzrpTarget() {
    dz_stop_for_cleanup();   // then ~DzrpClient writes CMD_CLOSE
}

bool DzrpTarget::connected() const { return !lost_ && cl_->state() == SessionState::Ready; }

bool DzrpTarget::usable() const { return !lost_ && cl_->profile() != Profile::None; }

std::string DzrpTarget::why_unavailable(Capability c) const {
    const std::size_t i = static_cast<std::size_t>(c);
    if (i >= why_.size() || caps_.has(c)) return std::string();
    return why_[i];
}

/// Why dezogif_ng cannot serve a capability whatever its command set says ("" = it can).
static std::string dz_never(Capability c) {
    switch (c) {
        case Capability::Watchpoints:          return "dezogif_ng has no watchpoints";
        case Capability::CommandsWhileRunning: return "dezogif_ng takes nothing but CMD_PAUSE while the program runs";
        case Capability::MemoryWhileRunning:
            return "the stub is not executing while the program runs: reads show the last stop";
        case Capability::PhysicalMemory:       return "page and ROM views are not available on dezogif_ng";
        case Capability::SpriteData:           return "the Next cannot read sprite attributes or patterns back";
        default:                               return std::string();
    }
}

void DzrpTarget::compute_capabilities() const {
    caps_     = jnext::dbg::CapabilitySet{};
    validity_ = RegisterValidity{};
    for (auto& w : why_) w.clear();
    const bool dzp = cl_->profile() == Profile::DezogifNg;
    std::string reason;
    if (lost_)
        reason = "link lost: " + lost_reason_;
    else if (cl_->profile() == Profile::None)
        reason = "this remote's profile is not served yet";
    for (const CapReq& r : capability_table()) {
        std::string why = reason;
        if (why.empty() && dzp) {
            why = dz_never(r.capability);
            if (why.empty() && no_debuggee_ &&
                (r.capability == Capability::Run || r.capability == Capability::InstructionStep ||
                 r.capability == Capability::RunToCursor))
                why = "no program loaded: upload one";
        }
        if (why.empty()) {
            // dezogif_ng keeps its breakpoints in the client: CMD 13 and 14, never 40 and 41.
            std::vector<std::uint8_t> need = r.commands;
            if (dzp && r.capability == Capability::ExecuteBreakpoints)
                need = {CMD_SET_BREAKPOINTS, CMD_RESTORE_MEM};
            for (std::uint8_t id : need)
                if (!cl_->in_set(id)) {
                    why = "the remote does not serve " + command_name(id);
                    break;
                }
        }
        if (why.empty()) caps_.set(r.capability);
        else why_[static_cast<std::size_t>(r.capability)] = why;
    }
    if (reason.empty() && (!dzp || !no_debuggee_)) validity_.set(RegisterValidity::Field::Core);
    if (reason.empty() && !dzp) validity_.set(RegisterValidity::Field::IM);   // dezogif_ng cannot read IM back
}

namespace {
std::map<std::string, std::vector<DzrpTarget::LeftPatch>>& leftover_registry() {
    static std::map<std::string, std::vector<DzrpTarget::LeftPatch>> r;
    return r;
}
std::string leftover_text_of(const std::vector<DzrpTarget::LeftPatch>& v) {
    std::string where;
    for (const auto& x : v) {
        char t[40];
        std::snprintf(t, sizeof(t), "%s0x%04X (page %u)", where.empty() ? "" : ", ", x.addr, x.bank);
        where += t;
    }
    return where;
}
}  // namespace

std::vector<DzrpTarget::LeftPatch> DzrpTarget::leftover_now() const {
    std::vector<LeftPatch> all;
    for (const Patch& x : patches_) all.push_back(LeftPatch{x.addr, x.bank, x.orig, true});
    for (const Patch& x : inflight_)
        if (std::none_of(all.begin(), all.end(), [&](const LeftPatch& q) { return q.bank == x.bank && (q.addr & 0x1FFF) == x.off; }))
            all.push_back(LeftPatch{x.addr, x.bank, 0, false});
    return all;
}

void DzrpTarget::remember_leftover() const {
    auto& mine = leftover_registry()[info_.link];
    for (const LeftPatch& x : leftover_now())
        if (std::none_of(mine.begin(), mine.end(), [&](const LeftPatch& q) { return q.bank == x.bank && (q.addr & 0x1FFF) == (x.addr & 0x1FFF); }))
            mine.push_back(x);
}

std::size_t DzrpTarget::leftover_count() const {
    const auto it = leftover_registry().find(info_.link);
    return it == leftover_registry().end() ? 0 : it->second.size();
}

std::string DzrpTarget::leftover_text() const {
    const auto it = leftover_registry().find(info_.link);
    return it == leftover_registry().end() ? std::string() : leftover_text_of(it->second);
}

void DzrpTarget::discard_leftover() { leftover_registry().erase(info_.link); }

void DzrpTarget::seed_leftover_for_test(const std::string& endpoint, const std::vector<LeftPatch>& list) {
    leftover_registry()[endpoint] = list;
}
std::size_t DzrpTarget::leftover_for_test(const std::string& endpoint) {
    const auto it = leftover_registry().find(endpoint);
    return it == leftover_registry().end() ? 0 : it->second.size();
}

int DzrpTarget::restore_leftover() {
    const auto it = leftover_registry().find(info_.link);
    if (it == leftover_registry().end()) return 0;
    const std::vector<LeftPatch> list = it->second;
    leftover_registry().erase(it);   // asked once: whatever happens next, the list is spent
    if (!dz() || lost_ || dz_running() || !ensure_registers()) {
        Log::debugger()->warn("dzrp target: the {} bytes left by a lost session could not be restored on this session",
                              list.size());
        return 0;
    }
    Bytes p;
    int   n = 0;
    for (const LeftPatch& x : list) {
        if (!x.known) {
            Log::debugger()->info("dzrp target: 0x{:04X} (page {}) left as it is: its original byte was never read", x.addr, x.bank);
            continue;
        }
        int slot = -1;
        for (int k = 0; k < 8 && slot < 0; ++k) {
            const int s = (static_cast<int>(x.addr >> 13) + k) & 7;   // its own slot first
            if (slot_bytes_[static_cast<std::size_t>(s)] == x.bank) slot = s;
        }
        if (slot < 0) {
            Log::debugger()->info("dzrp target: 0x{:04X} (page {}) left as it is: no slot maps that page now", x.addr, x.bank);
            continue;
        }
        std::uint8_t cur = 0;
        const std::uint16_t a = static_cast<std::uint16_t>((slot << 13) | (x.addr & 0x1FFF));
        if (read(MemSpace::cpu(), a, 1, &cur).status != Result::Ok) return n;
        if (cur != 0xC7) {
            Log::debugger()->info("dzrp target: 0x{:04X} (page {}) left as it is: it reads 0x{:02X}, not the patch", x.addr, x.bank, cur);
            continue;
        }
        put16(p, x.addr);
        p.push_back(static_cast<std::uint8_t>(x.bank + 1));
        p.push_back(x.orig);
        ++n;
    }
    if (p.empty()) return 0;
    const Reply r = call(CMD_RESTORE_MEM, std::move(p));
    if (!good(r) || !length_is(r, 0)) return 0;
    drop_cache();
    return n;
}

void DzrpTarget::lose(const std::string& why) const {
    if (lost_) return;
    lost_        = true;
    lost_reason_ = why;
    Log::debugger()->error("dzrp target: lost: {}", why);
    if (dz()) {
        const std::vector<LeftPatch> all = leftover_now();
        if (!all.empty()) {
            remember_leftover();
            Log::debugger()->warn("dzrp target: link lost with {} breakpoint patches in the program (step temporaries "
                                  "and a request in flight included): {}: reconnect to be offered the restore, or press "
                                  "the NMI button", all.size(), leftover_text_of(all));
        }
    }
    drop_cache();
    compute_capabilities();
}

bool DzrpTarget::good(const Reply& r) const {
    if (r.status == Status::Ok) return true;
    const SessionState st = cl_->state();
    if (st == SessionState::Failed || st == SessionState::Closed)
        lose(cl_->error().empty() ? std::string("the session ended") : cl_->error());
    return false;
}

bool DzrpTarget::length_is(const Reply& r, std::size_t n) const {
    if (r.payload.size() == n) return true;
    lose("protocol error: " + command_name(r.id) + " reply of " + std::to_string(r.payload.size()) +
         " bytes, expected " + std::to_string(n));
    return false;
}

// Every request goes through these two. Once the target is lost (a protocol error found by an earlier
// reply of the same verb, say) nothing more is sent to the peer: the answer is an aborted reply.
Reply DzrpTarget::call(std::uint8_t id, Bytes payload) const {
    if (lost_) {
        Reply r;
        r.id = id;
        return r;   // status Aborted
    }
    if (dz_running() && id != CMD_PAUSE) {   // the stub answers nothing but CMD_PAUSE: never reaches the gate
        Reply r;
        r.id     = id;
        r.status = Status::Refused;
        return r;
    }
    return cl_->request(id, std::move(payload));
}

std::vector<Reply> DzrpTarget::call_all(std::vector<std::pair<std::uint8_t, Bytes>> burst) const {
    if (lost_) {
        std::vector<Reply> out(burst.size());
        for (std::size_t i = 0; i < burst.size(); ++i) out[i].id = burst[i].first;
        return out;
    }
    if (dz_running()) {
        std::vector<Reply> out(burst.size());
        for (std::size_t i = 0; i < burst.size(); ++i) {
            out[i].id     = burst[i].first;
            out[i].status = Status::Refused;
        }
        return out;
    }
    return cl_->request_all(std::move(burst));
}

Result DzrpTarget::submit_ack(std::uint8_t id, Bytes payload) {
    const Reply r = call(id, std::move(payload));
    return good(r) ? Result::Ok : Result::Unsupported;
}

jnext::dbg::RunState DzrpTarget::run_state() const {
    jnext::dbg::RunState st;
    // dezogif_ng: a stop serviced but not yet taken by the facade still counts as running, so a second Run
    // issued in that gap is the no-op it should be and cannot discard the stop. jnext: a stop the client has routed
    // but the facade has not taken yet (it arrived during the ack of a CONTINUE, or in another request's wait) is not
    // a stop the facade can report: its verdict (a false condition resumes at once) is still to come.
    st.paused = lost_ || !(dz() ? (dz_running() || stop_.has_value()) : (cl_->running() || cl_->pause_pending() || stop_.has_value()));
    st.pc     = regs_valid_ ? regs_.PC : pc_hint_;
    return st;
}

// ── the cache ───────────────────────────────────────────────────────────────

void DzrpTarget::drop_cpu_lines() const {
    spots_.clear();
    for (auto it = lines_.begin(); it != lines_.end();) {
        if (it->first < 0x10000) it = lines_.erase(it);
        else ++it;
    }
}

void DzrpTarget::drop_cache() const {
    regs_valid_ = false;
    lines_.clear();
    spots_.clear();
    nr_valid_.fill(false);
    spr_valid_  = false;
    pat_valid_  = false;
    pal_valid_.fill(false);
    clip_valid_ = false;
}

bool DzrpTarget::store_registers(const Bytes& p) const {
    if (p.size() != kRegisterReply || p[28] != 8) {
        lose("protocol error: CMD_GET_REGISTERS reply of " + std::to_string(p.size()) +
             " bytes (" + std::to_string(kRegisterReply) + " with 8 slots expected)");
        return false;
    }
    auto w = [&](std::size_t at) { return static_cast<uint16_t>(p[at] | (p[at + 1] << 8)); };
    Z80Registers r{};
    r.PC = w(0);  r.SP = w(2);  r.AF = w(4);  r.BC = w(6);  r.DE = w(8);  r.HL = w(10);
    r.IX = w(12); r.IY = w(14); r.AF2 = w(16); r.BC2 = w(18); r.DE2 = w(20); r.HL2 = w(22);
    r.R = p[24];  r.I = p[25];  r.IM = p[26];
    regs_ = r;
    for (std::size_t i = 0; i < 8; ++i) slot_bytes_[i] = p[29 + i];
    regs_valid_ = true;
    pc_hint_    = r.PC;
    sp_hint_    = r.SP;
    sp_known_   = true;
    return true;
}

// A run of lines as the CMD_READ_MEM requests it takes: one, or on a dezogif_ng with `split_reads_` pieces of at most
// kChunk bytes (the stub sends a reply in 240-byte chunks, and the second chunk of a 256-byte reply waits for the
// ESP-01's send-complete event, about 49 ms; a reply of at most 240 bytes is one chunk).
std::vector<std::pair<std::uint16_t, std::uint16_t>> DzrpTarget::pieces_of(const std::pair<int, int>& run) const {
    constexpr std::uint32_t kChunk = 240;
    std::vector<std::pair<std::uint16_t, std::uint16_t>> v;
    const std::uint32_t from = static_cast<std::uint32_t>(run.first) * kLineBytes;
    const std::uint32_t len  = static_cast<std::uint32_t>(run.second) * kLineBytes;
    if (!(dz() && split_reads_)) {
        v.push_back({static_cast<std::uint16_t>(from), static_cast<std::uint16_t>(len)});
        return v;
    }
    for (std::uint32_t o = 0; o < len; o += kChunk)
        v.push_back({static_cast<std::uint16_t>(from + o), static_cast<std::uint16_t>(std::min(kChunk, len - o))});
    return v;
}

std::vector<std::pair<std::uint8_t, DzrpTarget::Bytes>> DzrpTarget::mem_requests(
    const std::vector<int>& lines) const {
    std::vector<std::pair<std::uint8_t, Bytes>> out;
    const auto runs = runs_of(lines);
    if (runs.empty()) return out;
    if (cl_->in_set(CMD_READ_MEM_BLOCKS)) {
        std::uint32_t total = 0;
        for (const auto& r : runs) total += static_cast<std::uint32_t>(r.second) * kLineBytes;
        Bytes p;
        const std::uint32_t resp = total + 1;
        for (int sh : {0, 8, 16, 24}) p.push_back(static_cast<std::uint8_t>(resp >> sh));
        for (const auto& r : runs) {
            put16(p, static_cast<std::uint16_t>(r.first * kLineBytes));
            put16(p, static_cast<std::uint16_t>(r.second * kLineBytes));
        }
        out.push_back({CMD_READ_MEM_BLOCKS, std::move(p)});
    } else {
        for (const auto& r : runs)
            for (const auto& pc : pieces_of(r)) {
                Bytes p = {0};
                put16(p, pc.first);
                put16(p, pc.second);
                out.push_back({CMD_READ_MEM, std::move(p)});
            }
    }
    return out;
}

bool DzrpTarget::store_mem_replies(const std::vector<int>& lines, const std::vector<Reply>& replies,
                                   std::size_t first) const {
    if (lines.empty()) return true;
    Bytes all;
    if (cl_->in_set(CMD_READ_MEM_BLOCKS)) {
        if (!length_is(replies[first], lines.size() * kLineBytes)) return false;
        all = replies[first].payload;
    } else {
        const auto runs = runs_of(lines);
        std::size_t at = first;
        for (const auto& run : runs)
            for (const auto& pc : pieces_of(run)) {
                if (!length_is(replies[at], pc.second)) return false;
                all.insert(all.end(), replies[at].payload.begin(), replies[at].payload.end());
                ++at;
            }
    }
    for (std::size_t i = 0; i < lines.size(); ++i) {
        Line l;
        std::copy(all.begin() + static_cast<long>(i * kLineBytes),
                  all.begin() + static_cast<long>((i + 1) * kLineBytes), l.begin());
        lines_[static_cast<uint32_t>(lines[i])] = l;
    }
    return true;
}

bool DzrpTarget::fetch(bool want_regs, const std::vector<int>& cpu_lines) const {
    std::vector<std::pair<std::uint8_t, Bytes>> reqs;
    if (want_regs) reqs.push_back({CMD_GET_REGISTERS, {}});
    const std::size_t first = reqs.size();
    for (auto& r : mem_requests(cpu_lines)) reqs.push_back(std::move(r));
    if (reqs.empty()) return true;
    const std::vector<Reply> replies = call_all(std::move(reqs));
    for (const Reply& r : replies)
        if (!good(r)) return false;
    if (want_regs && (!length_is(replies[0], kRegisterReply) || !store_registers(replies[0].payload)))
        return false;
    return store_mem_replies(cpu_lines, replies, first);
}

void DzrpTarget::prime() const {
    if (!burst_pending_ || lost_ || cl_->running() || dz_running()) return;
    burst_pending_ = false;
    std::set<int> lines;
    auto around = [&](uint32_t from, uint32_t to) {
        to = std::min<uint32_t>(to, 0xFFFF);
        for (uint32_t a = from >> 8; a <= (to >> 8); ++a) lines.insert(static_cast<int>(a));
    };
    if (have_hint_) around(pc_hint_ >= 0x10 ? pc_hint_ - 0x10u : 0u, pc_hint_ + 0x40u);
    // dezogif_ng, inside a source step (`lean_stops_`): the SP window is not read at a stop. An intermediate leg never
    // asks for the stack unless a frame instruction was observed, and a line costs a round trip there (KS2, GH #591).
    if (sp_known_ && !(dz() && lean_stops_)) around(sp_hint_, sp_hint_ + 0x20u);
    fetch(!regs_valid_, std::vector<int>(lines.begin(), lines.end()));
}

bool DzrpTarget::ensure_registers() const {
    if (regs_valid_) return true;
    return fetch(true, {});
}

std::vector<int> DzrpTarget::missing_cpu_lines(uint32_t addr, size_t n) const {
    std::vector<int> out;
    if (n == 0) return out;
    const uint32_t start = (addr & 0xFFFF) >> 8;
    const size_t   count = std::min<size_t>(256, ((addr & 0xFF) + n + 255) / 256);
    std::set<int>  want;
    for (size_t i = 0; i < count; ++i) want.insert(static_cast<int>((start + i) & 0xFF));
    for (int l : want)
        if (!lines_.count(static_cast<uint32_t>(l))) out.push_back(l);
    return out;
}

bool DzrpTarget::fetch_page_lines(uint8_t page, const std::vector<int>& lines) const {
    const auto runs = runs_of(lines);
    if (runs.empty()) return true;
    std::vector<std::pair<std::uint8_t, Bytes>> reqs;
    for (const auto& r : runs) {
        Bytes p = {page};
        put16(p, static_cast<std::uint16_t>(r.first * kLineBytes));
        put16(p, static_cast<std::uint16_t>(r.second * kLineBytes));
        reqs.push_back({CMD_READ_BANK_MEM, std::move(p)});
    }
    const std::vector<Reply> replies = call_all(std::move(reqs));
    for (const Reply& r : replies)
        if (!good(r)) return false;
    for (std::size_t i = 0; i < runs.size(); ++i) {
        if (!length_is(replies[i], static_cast<std::size_t>(runs[i].second) * kLineBytes)) return false;
        for (int k = 0; k < runs[i].second; ++k) {
            Line l;
            std::copy(replies[i].payload.begin() + k * static_cast<long>(kLineBytes),
                      replies[i].payload.begin() + (k + 1) * static_cast<long>(kLineBytes), l.begin());
            lines_[0x10000u + page * 32u + static_cast<uint32_t>(runs[i].first + k)] = l;
        }
    }
    return true;
}

bool DzrpTarget::fetch_nr_line(unsigned line) const {
    std::vector<std::pair<std::uint8_t, Bytes>> reqs;
    for (unsigned i = 0; i < 16; ++i) reqs.push_back({CMD_GET_TBBLUE_REG, {static_cast<std::uint8_t>(line * 16 + i)}});
    const std::vector<Reply> replies = call_all(std::move(reqs));
    for (const Reply& r : replies)
        if (!good(r)) return false;
    for (unsigned i = 0; i < 16; ++i) {
        if (!length_is(replies[i], 1)) return false;
        nr_[line * 16 + i] = replies[i].payload[0];
    }
    nr_valid_[line] = true;
    return true;
}

bool DzrpTarget::fetch_sprites() const {
    if (spr_valid_) return true;
    const Reply r = call(CMD_GET_SPRITES, {0, static_cast<std::uint8_t>(jnext::dbg::SPRITE_COUNT)});
    if (!good(r) || !length_is(r, jnext::dbg::SPRITE_COUNT * jnext::dbg::SPRITE_ATTR_BYTES)) return false;
    spr_       = r.payload;
    spr_valid_ = true;
    return true;
}

bool DzrpTarget::fetch_patterns() const {
    if (pat_valid_) return true;
    const Reply r = call(CMD_GET_SPRITE_PATTERNS, {0, 64});
    if (!good(r) || !length_is(r, jnext::dbg::PATTERN_RAM_BYTES)) return false;
    pat_       = r.payload;
    pat_valid_ = true;
    return true;
}

bool DzrpTarget::fetch_palette(int bank) const {
    if (pal_valid_[static_cast<std::size_t>(bank)]) return true;
    const Reply r = call(CMD_GET_SPRITES_PALETTE, {static_cast<std::uint8_t>(bank)});
    if (!good(r) || !length_is(r, 512)) return false;
    for (std::size_t i = 0; i < 256; ++i)
        pal_[static_cast<std::size_t>(bank)][i] =
            static_cast<uint16_t>((r.payload[2 * i] << 1) | (r.payload[2 * i + 1] & 1));
    pal_valid_[static_cast<std::size_t>(bank)] = true;
    return true;
}

bool DzrpTarget::fetch_clip() const {
    if (clip_valid_) return true;
    const Reply r = call(CMD_GET_SPRITES_CLIP_WINDOW_AND_CONTROL);
    if (!good(r) || !length_is(r, 5)) return false;
    clip_.x1   = r.payload[0];
    clip_.x2   = r.payload[1];
    clip_.y1   = r.payload[2];
    clip_.y2   = r.payload[3];
    clip_valid_ = true;
    return true;
}

// ── registers ───────────────────────────────────────────────────────────────

Z80Registers DzrpTarget::registers() const {
    if (!usable()) return Z80Registers{};
    prime();
    if (!ensure_registers()) return Z80Registers{};
    return regs_;
}

void DzrpTarget::begin_register_batch() {
    if (!usable() || !dz()) return;
    prime();
    batch_ = true;
}

Result DzrpTarget::set_register(RegId reg, uint16_t value) {
    if (!usable()) return Result::Unsupported;
    const int idx = dzrp_index_of(reg);
    if (idx < 0) return Result::Unsupported;   // IFF1 / IFF2: CMD_INTERRUPT_ON_OFF sets both
    if (dz_running()) return Result::RefusedRunning;
    if (batch_ && dz()) {
        Bytes q = {static_cast<std::uint8_t>(idx)};
        put16(q, value);
        const Reply r0 = call(CMD_SET_REGISTER, std::move(q));
        if (!good(r0)) return Result::Unsupported;
        regs_valid_ = false;   // the next read fetches them, once
        if (reg == RegId::SP) set_sp_ = true;
        if (reg == RegId::PC) set_pc_ = true;
        dz_check_debuggee();
        return Result::Ok;
    }
    prime();
    Bytes p = {static_cast<std::uint8_t>(idx)};
    put16(p, value);
    const std::vector<Reply> r = call_all({{CMD_SET_REGISTER, std::move(p)}, {CMD_GET_REGISTERS, {}}});
    if (!good(r[0]) || !good(r[1])) return Result::Unsupported;
    if (!length_is(r[1], kRegisterReply) || !store_registers(r[1].payload)) return Result::Unsupported;
    if (dz()) {
        if (reg == RegId::SP) set_sp_ = true;
        if (reg == RegId::PC) set_pc_ = true;
        dz_check_debuggee();
    }
    return Result::Ok;
}

// ── memory ──────────────────────────────────────────────────────────────────

Expected<size_t> DzrpTarget::read(MemSpace space, uint32_t addr, size_t n, uint8_t* buf) const {
    using E = Expected<size_t>;
    if (space.kind == MemSpace::Kind::Page) {
        if (space.index >= 0xE0) return E{Result::InvalidPage, 0};
        if (!usable()) return E{Result::Unsupported, 0};
        if (dz_running()) {
            const size_t av = addr < kPageBytes ? std::min<size_t>(n, kPageBytes - addr) : 0;
            for (size_t l = addr >> 8; av > 0 && l <= (addr + av - 1) >> 8; ++l)
                if (!lines_.count(0x10000u + static_cast<uint32_t>(space.index) * 32u + static_cast<uint32_t>(l)))
                    return E{Result::RefusedRunning, 0};
        }
        const size_t avail = addr < kPageBytes ? std::min<size_t>(n, kPageBytes - addr) : 0;
        if (avail > 0) {
            prime();
            const uint8_t page = static_cast<uint8_t>(space.index);
            std::vector<int> miss;
            for (size_t l = addr >> 8; l <= (addr + avail - 1) >> 8; ++l)
                if (!lines_.count(0x10000u + page * 32u + static_cast<uint32_t>(l)))
                    miss.push_back(static_cast<int>(l));
            if (!fetch_page_lines(page, miss)) return E{Result::Unsupported, 0};
            for (size_t i = 0; i < avail; ++i) {
                const size_t a = addr + i;
                buf[i] = lines_[0x10000u + page * 32u + static_cast<uint32_t>(a >> 8)][a & 0xFF];
            }
        }
        return E{avail == n ? Result::Ok : Result::RefusedUnavailable, avail};
    }
    if (space.kind != MemSpace::Kind::Cpu) return E{Result::Unsupported, 0};   // Rom, DivMmcRam, ...
    if (!usable()) return E{Result::Unsupported, 0};
    if (n == 0) return E{Result::Ok, 0};
    prime();
    if (dz() && !spots_.empty() && read_cached(addr, n, buf)) return E{Result::Ok, n};
    const std::vector<int> miss = missing_cpu_lines(addr, n);
    if (!miss.empty() && dz_running()) return E{Result::RefusedRunning, 0};
    if (!miss.empty() && !fetch(false, miss)) return E{Result::Unsupported, 0};
    for (size_t i = 0; i < n; ++i) {
        const uint32_t a = static_cast<uint32_t>((addr + i) & 0xFFFF);
        buf[i]           = lines_[a >> 8][a & 0xFF];
    }
    return E{Result::Ok, n};
}

Expected<size_t> DzrpTarget::write(MemSpace space, uint32_t addr, size_t n, const uint8_t* buf) {
    using E = Expected<size_t>;
    if (dz_running() && usable()) return E{Result::RefusedRunning, 0};
    if (space.kind == MemSpace::Kind::Page) {
        if (space.index >= 0xE0) return E{Result::InvalidPage, 0};
        if (!usable()) return E{Result::Unsupported, 0};
        const size_t m = addr < kPageBytes ? std::min<size_t>(n, kPageBytes - addr) : 0;
        if (m > 0) {
            prime();
            const uint8_t page = static_cast<uint8_t>(space.index);
            Bytes w = {page};
            put16(w, static_cast<uint16_t>(addr));
            w.insert(w.end(), buf, buf + m);
            std::vector<int> lines;
            for (size_t l = addr >> 8; l <= (addr + m - 1) >> 8; ++l) lines.push_back(static_cast<int>(l));
            std::vector<std::pair<std::uint8_t, Bytes>> reqs = {{CMD_WRITE_BANK_MEM, std::move(w)}};
            for (const auto& r : runs_of(lines)) {
                Bytes p = {page};
                put16(p, static_cast<uint16_t>(r.first * kLineBytes));
                put16(p, static_cast<uint16_t>(r.second * kLineBytes));
                reqs.push_back({CMD_READ_BANK_MEM, std::move(p)});
            }
            const std::vector<Reply> replies = call_all(std::move(reqs));
            for (const Reply& r : replies)
                if (!good(r)) return E{Result::Unsupported, 0};
            const auto runs = runs_of(lines);
            for (std::size_t i = 0; i < runs.size(); ++i) {
                if (!length_is(replies[i + 1], static_cast<std::size_t>(runs[i].second) * kLineBytes))
                    return E{Result::Unsupported, 0};
                for (int k = 0; k < runs[i].second; ++k) {
                    Line l;
                    std::copy(replies[i + 1].payload.begin() + k * static_cast<long>(kLineBytes),
                              replies[i + 1].payload.begin() + (k + 1) * static_cast<long>(kLineBytes), l.begin());
                    lines_[0x10000u + page * 32u + static_cast<uint32_t>(runs[i].first + k)] = l;
                }
            }
            drop_cpu_lines();   // a slot may map this page
        }
        return E{m == n ? Result::Ok : Result::RefusedUnavailable, m};
    }
    if (space.kind != MemSpace::Kind::Cpu) return E{Result::Unsupported, 0};
    if (!usable()) return E{Result::Unsupported, 0};
    if (n == 0) return E{Result::Ok, 0};
    prime();
    if (!ensure_registers()) return E{Result::Unsupported, 0};

    Bytes w = {0};
    put16(w, static_cast<uint16_t>(addr & 0xFFFF));
    w.insert(w.end(), buf, buf + n);
    // The lines the write can change, re-read in the same round trip.
    std::set<int> touched;
    {
        const uint32_t start = (addr & 0xFFFF) >> 8;
        const size_t   count = std::min<size_t>(256, ((addr & 0xFF) + n + 255) / 256);
        for (size_t i = 0; i < count; ++i) touched.insert(static_cast<int>((start + i) & 0xFF));
    }
    const std::vector<int> lines(touched.begin(), touched.end());
    std::vector<std::pair<std::uint8_t, Bytes>> reqs = {{CMD_WRITE_MEM, std::move(w)}};
    for (auto& r : mem_requests(lines)) reqs.push_back(std::move(r));
    const std::vector<Reply> replies = call_all(std::move(reqs));
    for (const Reply& r : replies)
        if (!good(r)) return E{Result::Unsupported, 0};
    // Another slot may map the same page (128K bank 5 at two addresses, an MMU alias): its cached lines
    // describe the bytes from before the write. Only the touched lines are re-read, so drop every Cpu line.
    drop_cpu_lines();
    if (!store_mem_replies(lines, replies, 1)) return E{Result::Unsupported, 0};
    // Page lines may alias what was written.
    for (auto it = lines_.begin(); it != lines_.end();) {
        if (it->first >= 0x10000) it = lines_.erase(it);
        else ++it;
    }
    // What LANDED: the bytes that fell in slots the slot view reports as RAM.
    size_t landed = 0;
    for (size_t i = 0; i < n; ++i) {
        const uint32_t a = static_cast<uint32_t>((addr + i) & 0xFFFF);
        if (slot_bytes_[a >> 13] != 0xFF) ++landed;
    }
    return E{landed == n ? Result::Ok : Result::RefusedReadOnly, landed};
}

// ── banking ─────────────────────────────────────────────────────────────────

std::array<SlotInfo, 8> DzrpTarget::mmu_slots() const {
    std::array<SlotInfo, 8> out{};
    if (!usable()) return out;
    prime();
    if (!ensure_registers()) return out;
    for (std::size_t i = 0; i < 8; ++i) {
        const std::uint8_t v = slot_bytes_[i];
        SlotInfo&          s = out[i];
        s.nr_page            = v;
        s.effective_page     = v;
        if (v == 0xFF) {
            // The wire says "ROM" without the ROM's index: the bytes are named through
            // the CPU view, where the slot is. A guessed Rom{k} would mis-key ROM source maps.
            s.is_rom       = true;
            s.space        = MemSpace::cpu();
            s.space_offset = static_cast<uint16_t>(i << 13);
            s.now          = MemSpace::cpu();
        } else {
            s.is_rom       = false;
            s.space        = MemSpace::page(v);
            s.space_offset = 0;
            s.now          = MemSpace::page(v);
        }
    }
    return out;
}

std::string DzrpTarget::upload_unavailable() const {
    if (lost_) return "link lost: " + lost_reason_;
    if (!usable()) return "this remote's profile is not served";
    if (cl_->running() || dz_running()) return "the program is running: pause it first";   // dezogif_ng: also a stop read but not yet handled
    return std::string();
}

Result DzrpTarget::write_bank(std::uint8_t page, const std::uint8_t* data8k, std::string& why) {
    if (!usable()) {
        why = upload_unavailable();
        return Result::Unsupported;
    }
    if (page > 223) {
        why = "page " + std::to_string(page) + " is not RAM";
        return Result::RefusedUnavailable;
    }
    if (dz()) {
        // dezogif_ng: CMD_WRITE_BANK, one page byte and the 8 KB. Its own pages are refused before anything is sent: a
        // write to 94 resets the session, 92 and 93 are wiped at every stub entry, 91 is its loopback buffer.
        if (dz_running()) {
            why = "the program is running: pause it first";
            return Result::RefusedRunning;
        }
        if (dezogif_reserved_page(page)) {
            why = "page " + std::to_string(page) + " is dezogif_ng's own";
            return Result::RefusedUnavailable;
        }
        if (!cl_->in_set(CMD_WRITE_BANK)) {
            why = "the remote does not serve " + command_name(CMD_WRITE_BANK);
            return Result::Unsupported;
        }
        Bytes q = {page};
        q.insert(q.end(), data8k, data8k + kPageBytes);
        const Reply r = call(CMD_WRITE_BANK, std::move(q));
        if (!good(r)) {
            why = lost_ ? "link lost: " + lost_reason_ : std::string("no reply");
            return Result::Unsupported;
        }
        if (r.payload.empty()) {   // the reply is an error byte and a string: never empty
            lose("protocol error: " + command_name(CMD_WRITE_BANK) + " reply of 0 bytes, expected at least 1");
            why = "link lost: " + lost_reason_;
            return Result::Unsupported;
        }
        for (unsigned l = 0; l < 32; ++l) lines_.erase(0x10000u + page * 32u + l);
        drop_cpu_lines();
        if (r.payload[0] == 0) return Result::Ok;
        // The stub's text, up to its terminator, printable ASCII only and at most 80 characters.
        why.clear();
        for (std::size_t i = 1; i < r.payload.size() && r.payload[i] != 0 && why.size() < 80; ++i)
            why += (r.payload[i] >= 0x20 && r.payload[i] < 0x7F) ? static_cast<char>(r.payload[i]) : '?';
        if (why.empty()) why = "the stub refused it";
        return Result::RefusedUnavailable;
    }
    if (!cl_->in_set(CMD_WRITE_BANK_MEM)) {
        why = "the remote does not serve " + command_name(CMD_WRITE_BANK_MEM);
        return Result::Unsupported;
    }
    Bytes p = {page, 0, 0};
    p.insert(p.end(), data8k, data8k + kPageBytes);
    const Reply r = call(CMD_WRITE_BANK_MEM, std::move(p));
    if (!good(r) || !length_is(r, 0)) {
        why = lost_ ? "link lost: " + lost_reason_ : std::string("no reply");
        return Result::Unsupported;
    }
    for (unsigned l = 0; l < 32; ++l) lines_.erase(0x10000u + page * 32u + l);
    drop_cpu_lines();   // a slot may map this page
    return Result::Ok;
}

Result DzrpTarget::set_interrupts(bool on) {
    if (!usable() || !cl_->in_set(CMD_INTERRUPT_ON_OFF)) return Result::Unsupported;
    const Reply r = call(CMD_INTERRUPT_ON_OFF, {static_cast<std::uint8_t>(on ? 1 : 0)});
    if (!good(r) || !length_is(r, 0)) return Result::Unsupported;
    regs_valid_ = false;   // the cached registers hold the old IFF
    return Result::Ok;
}

Result DzrpTarget::set_mmu_slot(int slot, uint8_t page) {
    if (!usable() || slot < 0 || slot > 7) return Result::Unsupported;
    if (dz()) {
        if (dz_running()) return Result::RefusedRunning;
        // Slot 0 must stay ROM (the stub's return path runs in it); 91-94 are the stub's own banks
        // (94 the stub, 92 and 93 rewritten at every `main`, 91 a loopback buffer); above 223 is no RAM.
        if (slot == 0) return page == 0xFF ? Result::Ok : Result::RefusedUnavailable;
        if (page == 0xFF) {
            if (slot != 1) return Result::RefusedUnavailable;
        } else if (page > 223 || dezogif_reserved_page(page)) {
            return Result::RefusedUnavailable;
        }
    }
    if (batch_ && dz()) {
        const Reply r0 = call(CMD_SET_SLOT, {static_cast<std::uint8_t>(slot), page});
        if (!good(r0) || !length_is(r0, 1)) return Result::Unsupported;
        drop_cache();   // the mapping moved (and the registers, with their slot bytes, are read again by the next read)
        if (r0.payload[0] != 0) return Result::RefusedUnavailable;
        slots_set_ = static_cast<std::uint8_t>(slots_set_ | (1u << slot));
        dz_check_debuggee();
        return Result::Ok;
    }
    prime();
    const std::vector<Reply> r = call_all(
        {{CMD_SET_SLOT, {static_cast<std::uint8_t>(slot), page}}, {CMD_GET_REGISTERS, {}}});
    if (!good(r[0]) || !good(r[1])) return Result::Unsupported;
    if (!length_is(r[0], 1) || !length_is(r[1], kRegisterReply)) return Result::Unsupported;
    drop_cache();   // the mapping moved: memory, NextREGs and sprites are all stale
    if (!store_registers(r[1].payload)) return Result::Unsupported;
    if (r[0].payload[0] != 0) return Result::RefusedUnavailable;
    if (dz()) {
        slots_set_ = static_cast<std::uint8_t>(slots_set_ | (1u << slot));
        dz_check_debuggee();
    }
    return Result::Ok;
}

// ── NextREG and ports ───────────────────────────────────────────────────────

uint8_t DzrpTarget::nextreg_read(uint8_t reg) const {
    if (!usable()) return 0;
    prime();
    if (dz() && reg >= 0x50 && reg <= 0x57) {   // the wire says 0x5E for slot 7: the stub's own bank
        if (!ensure_registers()) return 0;
        return slot_bytes_[reg - 0x50u];
    }
    const unsigned line = reg >> 4;
    if (!nr_valid_[line] && !fetch_nr_line(line)) return 0;
    return nr_[reg];
}

Result DzrpTarget::nextreg_write(uint8_t reg, uint8_t value) {
    if (dz_running()) return Result::RefusedRunning;
    if (!usable() || !cl_->in_set(CMD_SET_NEXTREGS)) return Result::Unsupported;
    prime();
    const Result r = submit_ack(CMD_SET_NEXTREGS, {reg, value});
    drop_cache();   // a NextREG write can remap memory, move sprites, page the ROM
    return r;
}

Expected<uint8_t> DzrpTarget::port_in(uint16_t port) {
    if (!usable()) return make_refused<uint8_t>(Result::Unsupported);
    if (dz_running()) return make_refused<uint8_t>(Result::RefusedRunning);
    prime();
    Bytes p;
    put16(p, port);
    const Reply r = call(CMD_READ_PORT, std::move(p));
    if (!good(r)) return make_refused<uint8_t>(Result::Unsupported);
    drop_cache();   // an IN can page memory
    if (r.payload.empty()) return make_refused<uint8_t>(Result::RefusedUnavailable);
    if (!length_is(r, 1)) return make_refused<uint8_t>(Result::Unsupported);
    return make_ok<uint8_t>(r.payload[0]);
}

Result DzrpTarget::port_out(uint16_t port, uint8_t value) {
    if (!usable()) return Result::Unsupported;
    if (dz_running()) return Result::RefusedRunning;
    prime();
    Bytes p;
    put16(p, port);
    p.push_back(value);
    const Result r = submit_ack(CMD_WRITE_PORT, std::move(p));
    drop_cache();
    return r;
}

// ── sprites ─────────────────────────────────────────────────────────────────

std::vector<jnext::dbg::SpriteInfo> DzrpTarget::sprites() const {
    std::vector<jnext::dbg::SpriteInfo> out;
    if (!usable() || dz()) return out;   // the Next cannot read sprites back
    prime();
    if (!fetch_sprites()) return out;
    out.reserve(jnext::dbg::SPRITE_COUNT);
    for (std::size_t i = 0; i < jnext::dbg::SPRITE_COUNT; ++i)
        out.push_back(SpriteEngine::sprite_info_from_attr(spr_.data() + i * jnext::dbg::SPRITE_ATTR_BYTES));
    return out;
}

Expected<std::array<uint8_t, jnext::dbg::SPRITE_ATTR_BYTES>> DzrpTarget::sprite_attr_raw(uint8_t idx) const {
    using Arr = std::array<uint8_t, jnext::dbg::SPRITE_ATTR_BYTES>;
    if (!usable() || dz()) return make_refused<Arr>(Result::Unsupported);
    Arr a{};
    if (idx >= jnext::dbg::SPRITE_COUNT) return make_ok<Arr>(a);   // zeros, as the engine answers
    prime();
    if (!fetch_sprites()) return make_refused<Arr>(Result::Unsupported);
    for (std::size_t i = 0; i < a.size(); ++i) a[i] = spr_[idx * jnext::dbg::SPRITE_ATTR_BYTES + i];
    return make_ok<Arr>(a);
}

ConstBytes DzrpTarget::pattern_ram() const {
    if (!usable() || dz()) return ConstBytes{};
    prime();
    if (!fetch_patterns()) return ConstBytes{};
    return ConstBytes{pat_.data(), pat_.size()};
}

Expected<uint16_t> DzrpTarget::sprite_palette_rgb333(int bank, uint8_t index) const {
    if (!usable()) return make_refused<uint16_t>(Result::Unsupported);
    if (bank < 0 || bank > 1) return make_refused<uint16_t>(Result::RefusedUnavailable);
    prime();
    if (!fetch_palette(bank)) return make_refused<uint16_t>(Result::Unsupported);
    return make_ok<uint16_t>(pal_[static_cast<std::size_t>(bank)][index]);
}

jnext::dbg::ClipWindow DzrpTarget::sprite_clip() const {
    if (!usable()) return jnext::dbg::ClipWindow{};
    prime();
    if (!fetch_clip()) return jnext::dbg::ClipWindow{};
    return clip_;
}

// ── run control ─────────────────────────────────────────────────────────────

Result DzrpTarget::resume(const jnext::dbg::Temporaries& t) {
    if (dz()) return dz_resume(t);
    if (!usable() || !caps_.has(Capability::Run)) return Result::Unsupported;
    // Eleven bytes, as DeZog sends them and as dezogif_ng reads them: breakpoint 1 and 2
    // (enable, address), alternate command 0 and its range. A temporary beyond `count` is off.
    Bytes p;
    for (int i = 0; i < 2; ++i) {
        const bool on = i < t.count && i < 2;
        p.push_back(on ? 1 : 0);
        put16(p, on ? t.addr[static_cast<std::size_t>(i)] : 0);
    }
    p.insert(p.end(), 5, 0);
    const Result r = submit_ack(CMD_CONTINUE, std::move(p));
    if (r != Result::Ok) return r;
    drop_cache();
    stop_.reset();
    owed_ = 1;
    return Result::Ok;
}

Result DzrpTarget::pause() {
    if (dz()) return dz_pause();
    if (!usable() || !caps_.has(Capability::Pause)) return Result::Unsupported;
    const bool was_running = cl_->running();
    const Result r = submit_ack(CMD_PAUSE, {});
    if (r != Result::Ok) return r;
    // A target we believe paused may have been resumed by the remote's own GUI: its stop
    // is then owed to this pause. Harmless when it was not (nothing comes; the next
    // resume sets the count again).
    if (!was_running) owed_ = 1;
    return Result::Ok;
}

bool DzrpTarget::take_stop(TargetStop& out) {
    if (!stop_) return false;
    out = std::move(*stop_);
    stop_.reset();
    return true;
}

void DzrpTarget::on_pause_notification(const PauseNotification& n) {
    if (dz()) {
        dz_on_pause(n);
        return;
    }
    if (owed_ <= 0) {
        Log::debugger()->warn("dzrp target: NTF_PAUSE (reason {}) with none owed - dropped", n.reason);
        return;
    }
    --owed_;
    TargetStop s;
    s.addr = n.addr;
    s.page = (n.bank1 >= 1 && n.bank1 <= 224) ? static_cast<uint16_t>(n.bank1 - 1) : PAGE_ANY;
    switch (n.reason) {
        case BREAK_MANUAL:   s.why = TargetStop::Why::Manual; break;
        case BREAK_BP:       s.why = TargetStop::Why::Breakpoint; break;
        case BREAK_WP_READ:  s.why = TargetStop::Why::WatchRead; break;
        case BREAK_WP_WRITE: s.why = TargetStop::Why::WatchWrite; break;
        case BREAK_OTHER:    s.why = TargetStop::Why::Other; s.text = n.text; break;
        case BREAK_NONE:     s.why = TargetStop::Why::Temporary; break;
        default:
            s.why  = TargetStop::Why::Other;
            s.text = "stop reason " + std::to_string(n.reason) + (n.text.empty() ? "" : ": " + n.text);
            break;
    }
    drop_cache();
    burst_pending_ = true;
    have_hint_     = s.why == TargetStop::Why::Breakpoint || s.why == TargetStop::Why::Temporary;
    if (have_hint_) pc_hint_ = s.addr;
    stop_ = std::move(s);
}

ServiceStep DzrpTarget::service_once(int wait_ms) {
    if (lost_) return ServiceStep::Idle;
    cl_->poll(wait_ms);
    const SessionState st = cl_->state();
    if (st == SessionState::Failed || st == SessionState::Closed) {
        lose(cl_->error().empty() ? std::string("the session ended") : cl_->error());
        return ServiceStep::Idle;
    }
    if (cl_->running() && !dz()) drop_cache();   // read while running: fetched at most once per pump
    const bool took = take_pauses();
    if (pause_ticket_ != 0 && cl_->done(pause_ticket_)) {
        cl_->take(pause_ticket_);
        pause_ticket_ = 0;
    }
    if (cl_->running() && dz() && pause_sent_ && !pause_dead_ && cl_->clock() - pause_at_ >= cl_->response_timeout()) {
        pause_dead_ = true;
        Log::debugger()->warn("dzrp target: the program did not stop: the stub's PC break is off or not "
                              "working; press the Next's NMI button");
    }
    return took ? ServiceStep::Serviced : ServiceStep::Idle;
}

bool DzrpTarget::take_pauses() {
    bool took = false;
    while (auto n = cl_->take_pause()) {
        took = true;
        on_pause_notification(*n);
    }
    return took;
}

bool DzrpTarget::wait_stop() {
    if (stop_) return true;
    if (lost_) return false;
    const Status st = cl_->wait_pause();
    if (st == Status::Ok) take_pauses();
    else if (st == Status::LinkLost)
        lose(cl_->error().empty() ? std::string("the session ended") : cl_->error());
    return stop_.has_value();
}

bool DzrpTarget::read_cached(uint32_t addr, size_t n, uint8_t* buf) const {
    for (size_t i = 0; i < n; ++i) {
        const uint32_t a = static_cast<uint32_t>((addr + i) & 0xFFFF);
        const auto l = lines_.find(a >> 8);
        if (l != lines_.end()) {
            buf[i] = l->second[a & 0xFF];
            continue;
        }
        const auto sp = spots_.find(a);
        if (sp == spots_.end()) return false;
        buf[i] = sp->second;
    }
    return true;
}

// What a read costs on dezogif_ng (KS2, WiFi, 2026-11-30, the wire logs of the validation record): a reply of up to 240 bytes is one
// chunk and arrives in about 17 ms (a 1-byte reply 7 ms); every byte past 240 puts a second chunk behind a wait of about 49 ms on the
// stub's side. So a candidate's bytes are read as exact short runs of at most kSpotRun = 240 bytes, never as 256-byte lines. Two ranges
// are one run when the gap between them is at most kSpotGap: the extra bytes cost about (17 - 7) / 237 = 0.04 ms each against 7 ms for
// a round trip of its own, so a gap up to about 160 bytes is cheaper to read than to split. Dropped wherever a CPU line is
// (drop_cpu_lines, drop_cache, dz_restore, the stale-patch erase).
void DzrpTarget::prefetch_spots(const std::vector<std::pair<uint16_t, uint16_t>>& ranges) const {
    constexpr uint32_t kSpotRun = 240, kSpotGap = 160;
    auto covered = [&](uint32_t a) { return lines_.count(a >> 8) != 0 || spots_.count(a) != 0; };
    std::vector<std::pair<uint32_t, uint32_t>> need;   // [first, last], uncovered, clamped to 0xFFFF
    for (const auto& r : ranges) {
        if (r.second == 0) continue;
        const uint32_t last = std::min<uint32_t>(0xFFFFu, static_cast<uint32_t>(r.first) + r.second - 1);
        bool all = true;
        for (uint32_t a = r.first; a <= last && all; ++a) all = covered(a);
        if (!all) need.push_back({r.first, last});
    }
    if (need.empty()) return;
    std::sort(need.begin(), need.end());
    std::vector<std::pair<uint32_t, uint32_t>> runs;
    for (const auto& n : need) {
        if (!runs.empty() && n.first <= runs.back().second + 1 + kSpotGap &&
            std::max(runs.back().second, n.second) - runs.back().first + 1 <= kSpotRun)
            runs.back().second = std::max(runs.back().second, n.second);
        else
            runs.push_back(n);
    }
    std::vector<std::pair<std::uint8_t, Bytes>> reqs;
    std::vector<std::pair<uint32_t, uint32_t>> asked;
    for (const auto& r : runs)
        for (uint32_t at = r.first; at <= r.second; at += kSpotRun) {   // a range longer than one chunk is read in pieces
            const uint32_t to = std::min(r.second, at + kSpotRun - 1);
            Bytes p = {0};
            put16(p, static_cast<std::uint16_t>(at));
            put16(p, static_cast<std::uint16_t>(to - at + 1));
            reqs.push_back({CMD_READ_MEM, std::move(p)});
            asked.push_back({at, to});
        }
    const std::vector<Reply> replies = call_all(std::move(reqs));
    for (std::size_t i = 0; i < asked.size() && i < replies.size(); ++i) {
        const uint32_t len = asked[i].second - asked[i].first + 1;
        if (!good(replies[i]) || !length_is(replies[i], len)) return;   // nothing more stored: the read that follows reports it
        for (uint32_t k = 0; k < len; ++k) spots_[asked[i].first + k] = replies[i].payload[k];
    }
}

void DzrpTarget::prefetch_cpu(const std::vector<std::pair<uint16_t, uint16_t>>& ranges) const {
    if (!usable() || cl_->running()) return;
    prime();
    if (dz()) {
        prefetch_spots(ranges);
        return;
    }
    std::set<int> miss;
    for (const auto& r : ranges) {
        if (r.second == 0) continue;
        const uint32_t last = std::min<uint32_t>(0xFFFFu, static_cast<uint32_t>(r.first) + r.second - 1);
        for (uint32_t l = r.first >> 8; l <= (last >> 8); ++l)
            if (!lines_.count(l)) miss.insert(static_cast<int>(l));
    }
    if (!miss.empty()) fetch(false, std::vector<int>(miss.begin(), miss.end()));   // errors: the read that follows reports them
}

// ── breakpoints and watchpoints ─────────────────────────────────────────────

Expected<uint32_t> DzrpTarget::add_breakpoint(uint16_t addr, uint16_t page) {
    if (!usable() || !caps_.has(Capability::ExecuteBreakpoints))
        return make_refused<uint32_t>(Result::Unsupported);
    if (page != PAGE_ANY && page > 223) return make_refused<uint32_t>(Result::RefusedUnavailable);
    if (dz()) {
        // Slot 0/1 are ROM (the trampoline lives at 0x0000-0x0073); the stub's banks are not the program's.
        if (page == PAGE_ANY && addr < 0x2000) return make_refused<uint32_t>(Result::RefusedUnavailable);
        if (page != PAGE_ANY && dezogif_reserved_page(static_cast<std::uint8_t>(page))) return make_refused<uint32_t>(Result::RefusedUnavailable);
        if (ubps_.size() >= 16381) return make_refused<uint32_t>(Result::RefusedUnavailable);   // N <= 16383, two kept
        const uint32_t h = next_ubp_++;
        ubps_[h]         = Ubp{addr, page};
        if (cl_->running()) dz_edit_running(true, ubps_[h]);
        return make_ok<uint32_t>(h);
    }
    const std::uint8_t bank1 = page == PAGE_ANY ? 0 : static_cast<std::uint8_t>(page + 1);
    Bytes p;
    put16(p, addr);
    p.push_back(bank1);
    p.push_back(0);   // the condition, empty: conditions run in this client
    const Reply r = call(CMD_ADD_BREAKPOINT, std::move(p));
    if (!good(r) || !length_is(r, 2)) return make_refused<uint32_t>(Result::Unsupported);
    const uint16_t id = static_cast<uint16_t>(r.payload[0] | (r.payload[1] << 8));
    if (id == 0) return make_refused<uint32_t>(Result::RefusedUnavailable);
    if (bps_.count(id)) {
        lose("protocol error: breakpoint id " + std::to_string(id) + " issued twice");
        return make_refused<uint32_t>(Result::Unsupported);
    }
    bps_[id] = {addr, bank1};
    return make_ok<uint32_t>(id);
}

Result DzrpTarget::remove_breakpoint(uint32_t handle) {
    if (!usable() || !caps_.has(Capability::ExecuteBreakpoints)) return Result::Unsupported;
    if (dz()) {
        const auto d = ubps_.find(handle);
        if (d == ubps_.end()) return Result::RefusedUnavailable;
        const Ubp b = d->second;
        ubps_.erase(d);
        if (cl_->running()) dz_edit_running(false, b);
        return Result::Ok;
    }
    const auto it = bps_.find(static_cast<uint16_t>(handle));
    if (handle > 0xFFFF || it == bps_.end()) return Result::RefusedUnavailable;
    Bytes p;
    put16(p, it->first);
    bps_.erase(it);
    return submit_ack(CMD_REMOVE_BREAKPOINT, std::move(p));
}

Expected<uint32_t> DzrpTarget::add_watchpoint(uint16_t lo, uint16_t hi, uint16_t page, Access access) {
    if (!usable() || !caps_.has(Capability::Watchpoints)) return make_refused<uint32_t>(Result::Unsupported);
    const std::uint8_t bits = static_cast<std::uint8_t>(access) & 3;
    if (hi < lo || bits == 0 || (page != PAGE_ANY && page > 223))
        return make_refused<uint32_t>(Result::RefusedUnavailable);
    Watch w;
    w.addr   = lo;
    w.bank1  = page == PAGE_ANY ? 0 : static_cast<std::uint8_t>(page + 1);
    w.size   = static_cast<uint16_t>(hi - lo + 1);
    w.access = bits;
    Bytes p;
    put16(p, w.addr);
    p.push_back(w.bank1);
    put16(p, w.size);
    p.push_back(w.access);
    const Reply r = call(CMD_ADD_WATCHPOINT, std::move(p));
    if (!good(r) || !length_is(r, 1)) return make_refused<uint32_t>(Result::Unsupported);
    if (r.payload[0] != 0) return make_refused<uint32_t>(Result::RefusedUnavailable);
    const uint32_t h = next_wp_++;
    wps_[h]          = w;
    return make_ok<uint32_t>(h);
}

Result DzrpTarget::remove_watchpoint(uint32_t handle) {
    if (!usable() || !caps_.has(Capability::Watchpoints)) return Result::Unsupported;
    const auto it = wps_.find(handle);
    if (it == wps_.end()) return Result::RefusedUnavailable;
    const Watch w = it->second;
    wps_.erase(it);
    Bytes p;
    put16(p, w.addr);
    p.push_back(w.bank1);
    put16(p, w.size);
    p.push_back(w.access);
    return submit_ack(CMD_REMOVE_WATCHPOINT, std::move(p));
}

// ── dezogif_ng: simple-mode breakpoints (CMD 13 / 14), the pause and the debuggee ───────────────

void DzrpTarget::dz_check_debuggee() {
    if (!no_debuggee_ || !set_sp_ || !set_pc_ || (slots_set_ & 0xFE) != 0xFE) return;
    no_debuggee_ = false;
    compute_capabilities();
}

static bool dz_forbidden_bank(int bank) { return bank > 223 || dezogif_reserved_page(static_cast<std::uint8_t>(bank)); }

// The stub patches the program: ROM (slots 0 and 1) and the pages it reserves cannot take a patch. The slot bytes are
// those of the last stop; with no registers yet (or off the stub profile) any address is possible.
bool DzrpTarget::can_break_at(std::uint16_t addr) const {
    if (!dz() || !usable() || !ensure_registers()) return true;
    return !dz_forbidden_bank(slot_bytes_[addr >> 13]);
}

// The patches a run puts in, once per (bank, offset): every user breakpoint on a RAM page the stub may patch,
// then the run's temporaries (the caller has already refused one that is not patchable).
std::vector<DzrpTarget::Patch> DzrpTarget::dz_collect(const jnext::dbg::Temporaries& t, bool warn) {
    std::vector<Patch> out;
    auto add = [&](std::uint16_t addr, int bank, std::uint8_t kind) {
        const int off = addr & 0x1FFF;
        for (Patch& q : out)
            if (q.bank == bank && q.off == off) {
                q.kind = static_cast<std::uint8_t>(q.kind | kind);
                return;
            }
        out.push_back(Patch{static_cast<std::uint8_t>(bank), static_cast<std::uint16_t>(off), addr, 0, kind});
    };
    for (const auto& kv : ubps_) {
        const Ubp& b   = kv.second;
        const int bank = b.page != PAGE_ANY ? b.page : slot_bytes_[b.addr >> 13];
        if (dz_forbidden_bank(bank)) {
            if (warn)
                Log::debugger()->warn("dzrp target: breakpoint at 0x{:04X} is not on a RAM page now: left out of this run",
                                      b.addr);
            continue;
        }
        add(b.addr, bank, kUser);
    }
    for (int i = 0; i < t.count && i < 2; ++i)
        add(t.addr[static_cast<std::size_t>(i)], slot_bytes_[t.addr[static_cast<std::size_t>(i)] >> 13], kTemp);
    return out;
}

// Where the instruction at the PC can land (never the PC): the addresses a one-shot patch is put on to step
// off a breakpoint. Into first; Over when Into lands somewhere the stub cannot patch (a CALL into the ROM).
// An RST $08 steps to PC+2 only (DeZog's calcStepBp): PC+1 is its function byte, and the stub's ROM is not patchable.
bool DzrpTarget::dz_step_off(std::vector<std::uint16_t>& out) {
    const std::uint16_t pc = regs_.PC;
    auto rd = [this](std::uint16_t a) -> std::uint8_t {
        std::uint8_t b = 0;
        (void)read(MemSpace::cpu(), a, 1, &b);
        return b;
    };
    auto nr = [this](std::uint8_t r) { return nextreg_read(r); };
    for (const jnext::dbg::StepKind k : {jnext::dbg::StepKind::Into, jnext::dbg::StepKind::Over}) {
        const jnext::dbg::StepSuccessors s = jnext::dbg::step_successors(regs_, rd, rd, k, nr);
        if (lost_ || s.status != jnext::dbg::StepSuccessors::Status::Ok) continue;
        std::vector<std::uint16_t> v;
        if (rd(pc) == 0xCF) v.push_back(static_cast<std::uint16_t>(pc + 2));
        else
            for (int i = 0; i < s.count; ++i)
                if (s.addr[static_cast<std::size_t>(i)] != pc) v.push_back(s.addr[static_cast<std::size_t>(i)]);
        bool ok = !v.empty();
        for (std::uint16_t a : v)
            if (dz_forbidden_bank(slot_bytes_[a >> 13])) ok = false;
        if (!ok) continue;
        out = v;
        return true;
    }
    return false;
}

bool DzrpTarget::dz_send_patches(std::vector<Patch> list) {
    if (list.empty()) return true;
    Bytes p;
    for (const Patch& x : list) {
        put16(p, x.addr);
        p.push_back(static_cast<std::uint8_t>(x.bank + 1));
    }
    inflight_ = list;   // recorded before the send: a link lost with the reply in flight may have patched them
    const Reply r = call(CMD_SET_BREAKPOINTS, std::move(p));
    if (!good(r) || !length_is(r, list.size())) return false;
    inflight_.clear();
    for (std::size_t i = 0; i < list.size(); ++i) {
        list[i].orig = r.payload[i];
        if (list[i].orig == 0xC7)
            Log::debugger()->warn("dzrp target: the byte at 0x{:04X} is already 0xC7: the breakpoint is kept",
                                  list[i].addr);
        patches_.push_back(list[i]);
    }
    return true;
}

// Verify, then restore: dezogif_ng's CMD 14 writes whatever it is given, so a byte the program rewrote
// over a patch (self-modifying code) is checked first and left as written. The patch a stop was caused by
// (`hit_bank`/`hit_off`) needs no read: its byte was 0xC7 when it executed and nothing has run since. Every
// other patch's byte is read as an exact run, never as a whole 256-byte line (a line is two reply chunks on the
// stub: about 65 ms, against 7-17 ms), so no cached line ever holds a 0xC7 and none is fetched for the verify.
bool DzrpTarget::dz_restore(const std::vector<Patch>& which, int hit_bank, int hit_off) {
    if (which.empty()) return true;
    std::vector<int> slot_of(which.size(), -1);
    std::map<uint32_t, std::uint8_t> cur;   // cpu address -> the byte now in the program (the unhit patches)
    std::vector<uint32_t> addrs;
    for (std::size_t i = 0; i < which.size(); ++i) {
        const Patch& x = which[i];
        for (int k = 0; k < 8; ++k) {
            const int s = (static_cast<int>(x.addr >> 13) + k) & 7;   // the patch's own slot first
            if (slot_bytes_[static_cast<std::size_t>(s)] == x.bank) {
                slot_of[i] = s;
                break;
            }
        }
        const bool hit = hit_bank >= 0 && x.bank == hit_bank && x.off == hit_off;
        if (slot_of[i] >= 0 && !hit) addrs.push_back((static_cast<uint32_t>(slot_of[i]) << 13) | x.off);
    }
    spots_.clear();   // a restore rewrites bytes the spots may hold
    if (!addrs.empty()) {
        constexpr uint32_t kRun = 240, kGap = 160;   // as prefetch_spots: a gap up to 160 bytes is cheaper read than split
        std::sort(addrs.begin(), addrs.end());
        std::vector<std::pair<uint32_t, uint32_t>> runs;
        for (uint32_t a : addrs) {
            if (!runs.empty() && a <= runs.back().second + 1 + kGap && a - runs.back().first + 1 <= kRun) runs.back().second = a;
            else runs.push_back({a, a});
        }
        std::vector<std::pair<std::uint8_t, Bytes>> reqs;
        for (const auto& r : runs) {
            Bytes q = {0};
            put16(q, static_cast<std::uint16_t>(r.first));
            put16(q, static_cast<std::uint16_t>(r.second - r.first + 1));
            reqs.push_back({CMD_READ_MEM, std::move(q)});
        }
        const std::vector<Reply> replies = call_all(std::move(reqs));
        for (std::size_t i = 0; i < runs.size(); ++i) {
            if (i >= replies.size() || !good(replies[i]) || !length_is(replies[i], runs[i].second - runs[i].first + 1)) return false;
            for (uint32_t k = 0; k <= runs[i].second - runs[i].first; ++k) {
                cur[runs[i].first + k] = replies[i].payload[k];
                const auto it = lines_.find((runs[i].first + k) >> 8);
                if (it != lines_.end()) it->second[(runs[i].first + k) & 0xFF] = replies[i].payload[k];
            }
        }
    }
    Bytes p;
    std::vector<std::size_t> done;
    for (std::size_t j = which.size(); j-- > 0;) {
        const Patch& x = which[j];
        if (slot_of[j] >= 0) {
            const bool hit = hit_bank >= 0 && x.bank == hit_bank && x.off == hit_off;
            const uint8_t now = hit ? uint8_t{0xC7} : cur[(static_cast<uint32_t>(slot_of[j]) << 13) | x.off];
            if (now != 0xC7) {
                Log::debugger()->info("dzrp target: breakpoint byte at 0x{:04X} changed by the program: left as written",
                                      x.addr);
                continue;
            }
        }
        put16(p, x.addr);
        p.push_back(static_cast<std::uint8_t>(x.bank + 1));
        p.push_back(x.orig);
        done.push_back(j);
    }
    if (!p.empty()) {
        const Reply r = call(CMD_RESTORE_MEM, std::move(p));
        if (!good(r) || !length_is(r, 0)) return false;
        spots_.clear();
        for (std::size_t j : done) {
            const Patch& x = which[j];
            for (std::size_t s = 0; s < 8; ++s) {
                if (slot_bytes_[s] != x.bank) continue;
                const auto it = lines_.find(static_cast<uint32_t>(((s << 13) | x.off) >> 8));
                if (it != lines_.end()) it->second[x.off & 0xFF] = x.orig;
            }
            const auto pg = lines_.find(0x10000u + x.bank * 32u + (x.off >> 8));
            if (pg != lines_.end()) pg->second[x.off & 0xFF] = x.orig;
        }
    }
    for (const Patch& x : which)
        patches_.erase(std::remove_if(patches_.begin(), patches_.end(),
                                      [&](const Patch& q) { return q.bank == x.bank && q.off == x.off; }),
                       patches_.end());
    return true;
}

Result DzrpTarget::dz_continue() {
    const Reply r = call(CMD_CONTINUE, Bytes(11, 0));   // the stub's own temporaries are never used
    if (!good(r)) return Result::Unsupported;
    stop_.reset();
    owed_       = 1;
    pause_sent_ = pause_dead_ = user_pause_ = false;
    // The poll that read CMD 6's reply may have read the NTF_PAUSE of an immediate hit too: service it now, so
    // no verb ever sees a stopped stub whose patches are still in the program.
    while (auto n = cl_->take_pause()) dz_on_pause(*n);
    return Result::Ok;
}

Result DzrpTarget::dz_resume(const jnext::dbg::Temporaries& t_in) {
    if (!usable() || !caps_.has(Capability::Run)) return Result::Unsupported;
    if (dz_running()) return Result::Ok;
    if (!ensure_registers()) return Result::Unsupported;
    const std::uint16_t pc = regs_.PC;
    jnext::dbg::Temporaries t = t_in;
    if (t.count > 2) t.count = 2;
    // An RST $08 at the PC: a step lands on PC+2, never on its function byte (PC+1) and never in the ROM at 8.
    // (A run to a cursor elsewhere is left as asked.)
    if (t.count > 0) {
        std::uint8_t op = 0;
        if (read(MemSpace::cpu(), pc, 1, &op).status != Result::Ok) return Result::Unsupported;
        if (op == 0xCF) {
            bool step = false;
            for (int i = 0; i < t.count; ++i)
                if (t.addr[static_cast<std::size_t>(i)] == 0x0008 || t.addr[static_cast<std::size_t>(i)] == static_cast<std::uint16_t>(pc + 1))
                    step = true;
            if (step) {
                t.count   = 1;
                t.addr[0] = static_cast<std::uint16_t>(pc + 2);
            }
        }
    }
    for (int i = 0; i < t.count; ++i)
        if (dz_forbidden_bank(slot_bytes_[t.addr[static_cast<std::size_t>(i)] >> 13])) {
            Log::debugger()->warn("dzrp target: 0x{:04X} is not RAM the stub can patch: the run is refused",
                                  t.addr[static_cast<std::size_t>(i)]);
            return Result::RefusedUnavailable;
        }
    std::vector<Patch> list = dz_collect(t, true);
    const int pc_bank = slot_bytes_[pc >> 13];
    const int pc_off  = pc & 0x1FFF;
    auto is_pc = [&](const Patch& q) { return q.bank == pc_bank && q.off == pc_off; };
    Phase phase = Phase::Final;
    if (std::any_of(list.begin(), list.end(), is_pc)) {
        // A patch at the PC would trap at once: step off it first, with a one-shot on where the instruction goes.
        std::vector<std::uint16_t> to;
        const bool ok = dz_step_off(to);
        if (lost_) return Result::Unsupported;
        list.erase(std::remove_if(list.begin(), list.end(), is_pc), list.end());
        if (ok) {
            for (std::uint16_t a : to) {
                const int bank = slot_bytes_[a >> 13];
                const int off  = a & 0x1FFF;
                auto q = std::find_if(list.begin(), list.end(), [&](const Patch& x) { return x.bank == bank && x.off == off; });
                if (q != list.end()) q->kind = static_cast<std::uint8_t>(q->kind | kStepOff);
                else list.push_back(Patch{static_cast<std::uint8_t>(bank), static_cast<std::uint16_t>(off), a, 0, kStepOff});
            }
            phase = Phase::StepOff;
        } else if (t.count > 0) {
            Log::debugger()->warn("dzrp target: the instruction at 0x{:04X} only branches to itself or somewhere the stub "
                                  "cannot patch: the step is refused", pc);
            return Result::RefusedUnavailable;
        } else {
            Log::debugger()->warn("dzrp target: the breakpoint at 0x{:04X} is not armed until the next stop", pc);
        }
    }
    if (!dz_send_patches(std::move(list))) return Result::Unsupported;
    phase_      = phase;
    step_temps_ = t;
    return dz_continue();
}

Result DzrpTarget::dz_pause() {
    if (!usable() || !caps_.has(Capability::Pause)) return Result::Unsupported;
    if (!cl_->running() || pause_sent_ || pause_dead_) return Result::Ok;   // at most one per run
    if (cl_->submit(CMD_PAUSE, {}, pause_ticket_) != Status::Ok) return Result::Unsupported;
    pause_sent_ = user_pause_ = true;
    pause_at_   = cl_->clock();
    return Result::Ok;
}

// A stop: the registers and slots first, every patch out of the program, then the stop is classified
// by the client's own records (the stub's reason byte cannot tell a breakpoint from a program's RST 0).
void DzrpTarget::dz_on_pause(const PauseNotification& n) {
    if (owed_ <= 0) {
        Log::debugger()->warn("dzrp target: NTF_PAUSE (reason {}) with none owed - dropped", n.reason);
        return;
    }
    if (cl_->running()) {   // cannot happen (a resume services queued stops first); never drop a stop for it
        Log::debugger()->error("dzrp target: a stop was serviced while the program runs again - patches may remain");
        return;
    }
    struct Servicing {
        bool& f;
        explicit Servicing(bool& x) : f(x) { f = true; }
        ~Servicing() { f = false; }
    } servicing(servicing_);
    --owed_;
    const bool user_p = user_pause_;   // a Pause the user asked for during this run
    pause_sent_ = user_pause_ = false;
    if (pause_ticket_ != 0 && cl_->done(pause_ticket_)) {
        cl_->take(pause_ticket_);
        pause_ticket_ = 0;
    }
    drop_cache();
    burst_pending_ = true;
    if (!fetch(true, {})) return;
    have_hint_ = true;
    const std::vector<Patch> was = patches_;
    // The patch this stop ran into holds 0xC7 for certain (it is what executed), so the verify does not read it.
    int hit_bank = -1, hit_off = -1;
    if (n.reason != BREAK_MANUAL) {
        const int bank = slot_bytes_[n.addr >> 13];
        for (const Patch& x : was)
            if (x.bank == bank && x.off == (n.addr & 0x1FFF) && (x.kind & (kTemp | kUser | kStepOff))) {
                hit_bank = x.bank;
                hit_off  = x.off;
            }
    }
    if (!dz_restore(was, hit_bank, hit_off)) return;
    TargetStop s;
    const Phase          ph  = phase_;
    const jnext::dbg::Temporaries tmp = step_temps_;
    bool absorb = false;
    if (n.reason == BREAK_MANUAL) {
        s.why  = TargetStop::Why::Manual;
        s.addr = regs_.PC;
    } else {
        const int bank = slot_bytes_[n.addr >> 13];
        const Patch* hit = nullptr;
        for (const Patch& x : was)
            if (x.bank == bank && x.off == (n.addr & 0x1FFF)) hit = &x;
        s.addr = n.addr;
        if (hit && (hit->kind & kTemp)) {
            s.why  = TargetStop::Why::Temporary;
            s.page = hit->bank;
        } else if (hit && (hit->kind & kUser)) {
            s.why  = TargetStop::Why::Breakpoint;
            s.page = hit->bank;
        } else if (hit && (hit->kind & kStepOff) && ph == Phase::StepOff) {
            absorb = true;
        } else {
            char t[64];
            std::snprintf(t, sizeof(t), "RST 0 at 0x%04X: not a breakpoint of this session", n.addr);
            s.why  = TargetStop::Why::Other;
            s.text = t;
        }
    }
    if (absorb && user_p) {   // the user asked for a stop while the step-off ran: it is theirs now
        absorb = false;
        s.why  = TargetStop::Why::Manual;
        s.addr = regs_.PC;
    }
    if (absorb) {
        // Only the one-shot that stepped off the breakpoint: out of memory already, nothing to report. The
        // breakpoints and the run's temporaries go in now, and the program continues.
        phase_ = Phase::Final;
        if (dz_send_patches(dz_collect(tmp, false))) dz_continue();
        return;
    }
    phase_ = Phase::None;
    stop_ = std::move(s);
}

// A breakpoint added or removed while the program runs: the stub answers nothing but CMD_PAUSE, so the
// program is paused, the one patch changed, and the program continued. The caller sees no stop.
void DzrpTarget::dz_edit_running(bool add, const Ubp& b) {
    if (pause_dead_) {
        Log::debugger()->warn("dzrp target: breakpoint edit at 0x{:04X} queued: applied at the next stop", b.addr);
        return;
    }
    if (user_pause_) return;   // a stop is already on its way: the next resume applies the edit
    if (!pause_sent_) {
        if (pause_ticket_ != 0 && cl_->done(pause_ticket_)) cl_->take(pause_ticket_);   // the previous edit's
        if (cl_->submit(CMD_PAUSE, {}, pause_ticket_) != Status::Ok) {
            Log::debugger()->warn("dzrp target: breakpoint edit at 0x{:04X} queued: the pause was refused", b.addr);
            return;
        }
        pause_sent_ = true;
        pause_at_   = cl_->clock();
    }
    const auto n = cl_->await_pause();
    if (!n) {
        pause_dead_ = true;
        Log::debugger()->warn("dzrp target: the program did not stop: the stub's PC break is off or not "
                              "working; press the Next's NMI button");
        Log::debugger()->warn("dzrp target: breakpoint edit at 0x{:04X} queued: applied at the next stop", b.addr);
        return;
    }
    if (n->reason != BREAK_MANUAL) {   // a real hit raced the pause: a stop like any other
        dz_on_pause(*n);
        return;
    }
    owed_       = 0;
    pause_sent_ = false;
    if (pause_ticket_ != 0 && cl_->done(pause_ticket_)) {
        cl_->take(pause_ticket_);
        pause_ticket_ = 0;
    }
    if (add) {
        const int bank = b.page != PAGE_ANY ? b.page : slot_bytes_[b.addr >> 13];
        const int off  = b.addr & 0x1FFF;
        const auto have = std::find_if(patches_.begin(), patches_.end(),
                                       [&](const Patch& q) { return q.bank == bank && q.off == off; });
        if (have != patches_.end())
            have->kind = static_cast<std::uint8_t>(have->kind | kUser);   // already in (a temporary's byte)
        else if (!dz_forbidden_bank(bank))
            dz_send_patches({Patch{static_cast<std::uint8_t>(bank), static_cast<std::uint16_t>(off), b.addr, 0, kUser}});
    } else {
        // Out unless another breakpoint still wants the same byte.
        // Patches are one per (bank, offset): compare that, never the 64K address (two breakpoints, one byte).
        auto bank_of = [&](const Ubp& u) { return u.page != PAGE_ANY ? int(u.page) : int(slot_bytes_[u.addr >> 13]); };
        const int          bank_b = bank_of(b), off_b = b.addr & 0x1FFF;
        std::vector<Patch> gone;
        for (Patch& q : patches_) {
            if (q.bank != bank_b || q.off != off_b) continue;
            const bool wanted = std::any_of(ubps_.begin(), ubps_.end(), [&](const auto& kv) {
                return bank_of(kv.second) == q.bank && (kv.second.addr & 0x1FFF) == q.off;
            });
            if (wanted) continue;
            if (q.kind & (kTemp | kStepOff)) q.kind = static_cast<std::uint8_t>(q.kind & ~kUser);   // the run still needs the byte
            else gone.push_back(q);
        }
        if (!gone.empty() && fetch(true, {})) {
            dz_restore(gone);
            // The verify read also fetched lines that hold OTHER patches: no cached copy may show a 0xC7.
            for (const Patch& q : patches_)
                for (std::size_t sl = 0; sl < 8; ++sl)
                    if (slot_bytes_[sl] == q.bank) lines_.erase(static_cast<uint32_t>(((sl << 13) | q.off) >> 8));
            spots_.clear();
        }
    }
    if (!lost_) dz_continue();
}

// Destroying the target while the program runs: the patches are still in its memory, and the stub forgets
// them at its next reset. Pause, take them out, and let ~DzrpClient close the session.
void DzrpTarget::dz_stop_for_cleanup() {
    if (!dz() || lost_ || cl_->state() != SessionState::Ready) return;
    while (auto n = cl_->take_pause()) dz_on_pause(*n);   // a stop already read: its patches come out first
    if (!cl_->running()) return;
    const std::size_t left = patches_.size();
    auto warn = [&] {
        remember_leftover();
        Log::debugger()->warn("dzrp target: disconnected with {} breakpoint patches in the running program: press "
                              "the NMI button, or reconnect to be offered the restore", left);
    };
    if (pause_dead_) {
        warn();
        return;
    }
    if (!pause_sent_ && cl_->submit(CMD_PAUSE, {}, pause_ticket_) != Status::Ok) return;
    const auto n = cl_->await_pause();
    if (!n) {
        warn();
        return;
    }
    if (fetch(true, {})) dz_restore(std::vector<Patch>(patches_));
}

}  // namespace dzrp
}  // namespace remote
}  // namespace jnext
