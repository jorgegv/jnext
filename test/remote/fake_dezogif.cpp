// FakeDezogif: see fake_dezogif.h. Source of every behaviour: dezogif_ng @ eb58524 (cited in the plan).

#include "fake_dezogif.h"

#include <algorithm>
#include <chrono>

#include "core/emulator_config.h"
#include "debug/inspect.h"
#include "memory/mmu.h"
#include "memory/ram.h"
#include "remote/dzrp/dzrp_protocol.h"
#include "remote/dzrp/dzrp_registers.h"

namespace jnext {
namespace remote {
namespace test {

using namespace jnext::remote::dzrp;
using jnext::dbg::MemSpace;
using jnext::dbg::RegId;

namespace {
const std::chrono::steady_clock::time_point kT0 = std::chrono::steady_clock::time_point{} + std::chrono::hours(1);

// bp_hits_trampoline (breakpoints.asm:434-452): the stub's own return path lives here.
bool hits_trampoline(std::uint16_t a) { return a <= 0x0007 || (a >= 0x0066 && a <= 0x0073); }
}  // namespace

FakeDezogif::FakeDezogif(const Bytes& code) {
    lsn.open(0);
    EmulatorConfig ec;
    ec.type = MachineType::ZXN_ISSUE2;
    emu_.init(ec);
    for (std::uint32_t a = 0x4000; a < 0x10000; ++a)
        if (!(a >= 0x8000 && a < 0x8100))
            emu_.mmu().write(static_cast<std::uint16_t>(a), static_cast<std::uint8_t>((a * 31u + (a >> 8)) & 0x7F));
    for (std::size_t i = 0; i < code.size(); ++i) emu_.mmu().write(static_cast<std::uint16_t>(0x8000 + i), code[i]);
    Z80Registers r = emu_.cpu().get_registers();
    r.PC   = 0x8000;
    r.SP   = 0xFF00;
    r.IFF1 = r.IFF2 = 0;
    emu_.cpu().set_registers(r);
    dbg_ = std::make_unique<jnext::dbg::Debugger>(emu_);
    jnext::dbg::ClientInfo ci;
    ci.name = "fake_dezogif";
    ci.kind = jnext::dbg::ClientKind::Test;
    cid_    = dbg_->attach(ci).value;
    dbg_->pause(cid_);   // the program never runs behind the debugger's back: we step it
}

FakeDezogif::~FakeDezogif() = default;

int FakeDezogif::count(int id) const { return static_cast<int>(std::count(ids.begin(), ids.end(), id)); }

std::uint8_t FakeDezogif::peek(std::uint16_t addr) {
    std::uint8_t b = 0;
    dbg_->peek(MemSpace::cpu(), addr, 1, &b);
    return b;
}
std::uint8_t FakeDezogif::peek_page(std::uint8_t page, std::uint16_t off) {
    std::uint8_t b = 0;
    dbg_->peek(MemSpace::page(page), off, 1, &b);
    return b;
}
void FakeDezogif::poke(std::uint16_t addr, std::uint8_t v) { dbg_->poke(cid_, MemSpace::cpu(), addr, 1, &v); }
void FakeDezogif::poke_page(std::uint8_t page, std::uint16_t off, std::uint8_t v) {
    dbg_->poke(cid_, MemSpace::page(page), off, 1, &v);
}
void FakeDezogif::set_pc(std::uint16_t pc) { dbg_->set_register(cid_, RegId::PC, pc); }
void FakeDezogif::scramble_slots() {
    for (int s = 2; s < 7; ++s) dbg_->set_mmu_slot(cid_, s, static_cast<std::uint8_t>(50 + s));
}

int FakeDezogif::count_c7() const {
    int n = 0;
    std::vector<std::uint8_t> buf(0x2000);
    for (int pg = 0; pg < 224; ++pg) {
        dbg_->peek(MemSpace::page(static_cast<std::uint16_t>(pg)), 0, 0x2000, buf.data());
        n += static_cast<int>(std::count(buf.begin(), buf.end(), std::uint8_t{0xC7}));
    }
    return n;
}

void FakeDezogif::reply(std::uint8_t seq, const Bytes& payload) {
    if (!t_) return;
    sent.push_back(seq == 0 ? 'N' : 'R');
    const Bytes f = encode_response(seq, payload);
    t_->send(f.data(), f.size());
}
void FakeDezogif::notify(const Bytes& payload) { reply(0, payload); }

// send_ntf_pause (message.asm:325-362): bank+1 is read from the LIVE MMU of the address's slot.
std::uint8_t FakeDezogif::live_bank1(std::uint16_t addr) {
    const int slot = addr >> 13;
    if (slot == 7) return 0x5F;   // while stopped slot 7 is the stub's MAIN_BANK (0x5E)
    const auto s = dbg_->mmu_slots()[static_cast<std::size_t>(slot)];
    return static_cast<std::uint8_t>(s.nr_page + 1);   // ROM (0xFF) wraps to 0
}

void FakeDezogif::ntf_pause(std::uint8_t reason, std::uint16_t addr) {
    Bytes p = {NTF_PAUSE, reason, static_cast<std::uint8_t>(addr), static_cast<std::uint8_t>(addr >> 8),
               reason == BREAK_MANUAL ? std::uint8_t{0} : live_bank1(addr), 0};
    if (ntf_delay > 0 && reason != BREAK_MANUAL) {
        held_ntf_  = p;
        held_left_ = ntf_delay;
        return;
    }
    notify(p);
}

// transport_drain: whatever the client already sent is thrown away.
void FakeDezogif::drain() {
    if (!t_) return;
    std::uint8_t buf[4096];
    while (t_->recv(buf, sizeof(buf)) > 0) {}
    fp_.reset();
}

// clear_tmp_breakpoints: the stub puts back the bytes under its two temporaries (it keeps no others).
void FakeDezogif::clear_temps() {
    for (Temp& t : temps) {
        if (t.on) poke(t.addr, t.orig);
        t.on = false;
    }
}

void FakeDezogif::press_nmi() {
    if (!running) return;
    running = false;
    drain();
    ntf_pause(BREAK_MANUAL, 0);   // mf.asm:166-187: the temporaries are NOT cleared on this path
}

void FakeDezogif::fatal_reset() {
    ++resets;
    running = false;
    for (Temp& t : temps) t = Temp{};   // `main` MEMCLEARs the records without restoring memory
}

void FakeDezogif::run_some() {
    for (int i = 0; i < steps && running; ++i) {
        const std::uint16_t pc = emu_.cpu().get_registers().PC;
        if (peek(pc) == 0xC7) {   // RST 0 about to run: the stub's entry, PC corrected to the RST address
            int reason = BREAK_BP;
            for (const Temp& t : temps)
                if (t.on && t.addr == pc) reason = BREAK_NONE;
            if (force_reason >= 0) reason = force_reason;
            force_reason = -1;
            running      = false;
            drain();
            ntf_pause(static_cast<std::uint8_t>(reason), pc);
            clear_temps();
            return;
        }
        emu_.debugger_step();
    }
}

void FakeDezogif::write_long(std::uint16_t addr, std::uint8_t bank1, std::uint8_t v, std::uint8_t* old) {
    if (bank1 != 0) {   // a RAM page, paged into slot 6: offset = addr & 0x1FFF
        const std::uint8_t pg = static_cast<std::uint8_t>(bank1 - 1);
        const std::uint16_t off = addr & 0x1FFF;
        if (old) *old = peek_page(pg, off);
        poke_page(pg, off, v);
        return;
    }
    if (addr >= 0xE000) {   // through the slot-7 backup
        const std::uint8_t pg = dbg_->mmu_slots()[7].nr_page;
        if (old) *old = peek_page(pg, addr & 0x1FFF);
        poke_page(pg, addr & 0x1FFF, v);
        return;
    }
    if (old) *old = peek(addr);
    if (!hits_trampoline(addr)) poke(addr, v);
}

void FakeDezogif::handle(const Command& c) {
    ids.push_back(c.id);
    cmds.push_back(c);
    while_running.push_back(running);
    bool woke = false;
    if (running) {
        if (!async_break) return;   // the byte is not read while the program runs
        running = false;            // mf_nmi_poll: the break comes first, no drain; the command is read next
        woke    = true;
        if (!pause_reply_first) ntf_pause(BREAK_MANUAL, 0);   // 00.26: notify, then run the command
    }
    const int resets_before = resets;
    handle_cmd(c);
    // 00.27 (#48, 227edc2): the poll path runs the one command that woke it, then notifies. A command the stub
    // does not know resets the session instead (no reply, no notification).
    if (woke && pause_reply_first && resets == resets_before && !running) ntf_pause(BREAK_MANUAL, 0);
}

void FakeDezogif::handle_cmd(const Command& c) {
    if (reset_next) {
        reset_next = false;
        fatal_reset();
        return;
    }
    const Bytes& p = c.payload;
    auto w16 = [&](std::size_t at) { return static_cast<std::uint16_t>(p[at] | (p[at + 1] << 8)); };
    const bool known = (c.id >= 1 && c.id <= 23) || c.id == CMD_ADD_BREAKPOINT || c.id == CMD_REMOVE_BREAKPOINT;
    if (!known) {
        fatal_reset();   // cmd_not_supported: no reply, drain_main, session reset
        return;
    }
    switch (c.id) {
        case CMD_INIT: {
            const std::string nm = "dezogif v2.2.1";
            Bytes r = {0, 2, 1, 0, 4};
            r.insert(r.end(), nm.begin(), nm.end());
            r.push_back(0);
            for (Temp& t : temps) t = Temp{};
            {   // cmd_init (commands.asm:153-166): ROM, ROM, 10, 11, 4, 5, 0, and the slot-7 backup = 1
                const std::uint8_t pg[8] = {0xFF, 0xFF, 10, 11, 4, 5, 0, 1};
                for (int s = 1; s < 8; ++s) dbg_->set_mmu_slot(cid_, s, pg[s]);
            }
            reply(c.seq, r);
            break;
        }
        case CMD_CLOSE:
            for (Temp& t : temps) t = Temp{};
            if (late_close_reply) {
                close_reply_due_ = true;
                close_reply_seq_ = c.seq;
            } else {
                reply(c.seq);
            }
            break;
        case CMD_GET_REGISTERS: {
            const Z80Registers r = emu_.cpu().get_registers();
            Bytes out;
            const std::uint16_t words[12] = {r.PC, r.SP, r.AF, r.BC, r.DE, r.HL, r.IX, r.IY, r.AF2, r.BC2, r.DE2, r.HL2};
            for (std::uint16_t x : words) {
                out.push_back(static_cast<std::uint8_t>(x));
                out.push_back(static_cast<std::uint8_t>(x >> 8));
            }
            out.push_back(r.R);
            out.push_back(r.I);
            out.push_back(im_byte);   // backup.im: only what CMD 4 last wrote
            out.push_back(0);
            out.push_back(8);
            const auto sl = dbg_->mmu_slots();
            for (const auto& s : sl) out.push_back(static_cast<std::uint8_t>(s.nr_page));
            reply(c.seq, out);
            break;
        }
        case CMD_SET_REGISTER: {
            if (p.size() >= 3) {
                const int idx = p[0];
                if (idx == 13) im_byte = p[1];
                else {
                    const int reg = dzrp_reg_of(static_cast<std::size_t>(idx));
                    if (reg != kDzrpNoReg) dbg_->set_register(cid_, static_cast<RegId>(reg), w16(1));
                }
            }
            reply(c.seq);
            break;
        }
        case CMD_CONTINUE: {
            reply(c.seq);
            for (int i = 0; i < 2; ++i) {
                const std::size_t at = static_cast<std::size_t>(i) * 3;
                if (p.size() >= at + 3 && p[at] != 0) {
                    const std::uint16_t a = w16(at + 1);
                    if (peek(a) != 0xC7) {   // set_tmp_breakpoint keeps the OLD record when the byte is already 0xC7
                        temps[i] = Temp{true, a, peek(a)};
                        poke(a, 0xC7);
                    }
                }
            }
            running = true;
            break;
        }
        case CMD_PAUSE:
            reply(c.seq);
            break;
        case CMD_WRITE_BANK: {   // commands.asm cmd_write_bank: a length >= SWAP_SIZE+2 or bank 94 = no reply, session reset
            if (p.empty() || p.size() >= 8194 || p[0] == 94) {
                fatal_reset();
                break;
            }
            cmd5_pages.push_back(p[0]);
            if (cmd5_reply_mode == 1) {
                reply(c.seq);
                break;
            }
            if (cmd5_reply_mode == 2) {
                reply(c.seq, {1, 'a', 'b'});
                break;
            }
            if (cmd5_reply_mode == 3) {
                reply(c.seq, {1, 'a', 'b', 0, 'x', 'y'});
                break;
            }
            if (cmd5_fail_at > 0 && static_cast<int>(cmd5_pages.size()) == cmd5_fail_at) {
                Bytes r = {1};
                r.insert(r.end(), cmd5_error_text.begin(), cmd5_error_text.end());
                r.push_back(0);
                reply(c.seq, r);
                break;
            }
            for (std::size_t i = 1; i < p.size(); ++i) poke_page(p[0], static_cast<std::uint16_t>(i - 1), p[i]);
            if (corrupt_page >= 0 && p[0] == corrupt_page) poke_page(p[0], 0x10, static_cast<std::uint8_t>(~peek_page(p[0], 0x10)));
            reply(c.seq, {0, 0});
            break;
        }
        case CMD_INTERRUPT_ON_OFF:   // cmd_interrupt_on_off: bit 2 of backup.interrupt_state, an empty reply
            if (!p.empty()) interrupt_state = p[0] != 0 ? (interrupt_state | 0x04) : (interrupt_state & ~0x04);
            reply(c.seq);
            break;
        case CMD_READ_MEM: {
            Bytes out;
            if (p.size() >= 5) {
                const std::uint16_t a = w16(1), n = w16(3);
                for (std::uint32_t i = 0; i < n; ++i) out.push_back(peek(static_cast<std::uint16_t>(a + i)));
            }
            reply(c.seq, out);
            break;
        }
        case CMD_WRITE_MEM: {
            if (p.size() >= 3) {
                const std::uint16_t a = w16(1);
                for (std::size_t i = 3; i < p.size(); ++i)
                    poke(static_cast<std::uint16_t>(a + (i - 3)), p[i]);
            }
            reply(c.seq);
            break;
        }
        case CMD_SET_SLOT: {
            std::uint8_t page = p.size() > 1 ? p[1] : 0;
            if (page == 0xFE) page = 0xFF;
            if (!p.empty()) dbg_->set_mmu_slot(cid_, p[0], page);
            reply(c.seq, {0});
            break;
        }
        case CMD_GET_TBBLUE_REG: {
            const std::uint8_t r = p.empty() ? 0 : p[0];
            std::uint8_t v = r == 0x57 ? std::uint8_t{0x5E} : dbg_->nextreg_peek(r);   // slot 7 is the stub's bank
            if (nr0_counts && r == 0) v = static_cast<std::uint8_t>(0x40 + nr0_reads++);
            reply(c.seq, {v});
            break;
        }
        case CMD_SET_BREAKPOINTS: {
            Bytes out;
            for (std::size_t at = 0; at + 2 < p.size(); at += 3) {
                std::uint8_t old = 0;
                const std::uint16_t a = w16(at);
                const std::uint8_t b1 = p[at + 2];
                if (b1 == 0 && a < 0xE000) {
                    old = peek(a);
                    if (!hits_trampoline(a)) poke(a, 0xC7);
                } else {
                    write_long(a, b1, 0xC7, &old);
                }
                out.push_back(old);
            }
            if (first_orig_override != 0 && !out.empty()) {
                out[0] = first_orig_override;
                first_orig_override = 0;
            }
            if (short_set_breakpoints && !out.empty()) out.pop_back();
            reply(c.seq, out);
            break;
        }
        case CMD_RESTORE_MEM: {
            for (std::size_t at = 0; at + 3 < p.size(); at += 4) {
                const std::uint16_t a = w16(at);
                const std::uint8_t b1 = p[at + 2], v = p[at + 3];
                if (b1 == 0 && a < 0xE000) {
                    if (!hits_trampoline(a)) poke(a, v);   // unconditionally: no 0xC7 check
                } else {
                    write_long(a, b1, v, nullptr);
                }
            }
            reply(c.seq);
            break;
        }
        case CMD_GET_SPRITES_PALETTE:
            reply(c.seq, Bytes(512, 0));
            break;
        case CMD_GET_SPRITES_CLIP_WINDOW_AND_CONTROL:
            reply(c.seq, Bytes(5, 0));
            break;
        case CMD_GET_SPRITES:   // the Next cannot read sprites back: zeros at the asked length
            reply(c.seq, Bytes(p.size() >= 2 ? static_cast<std::size_t>(p[1]) * 8 : 0, 0));
            break;
        case CMD_GET_SPRITE_PATTERNS:
            reply(c.seq, Bytes(p.size() >= 2 ? static_cast<std::size_t>(p[1]) * 256 : 0, 0));
            break;
        case CMD_READ_PORT: {
            if (serve_ports && p.size() >= 2) {
                const auto v = dbg_->port_in(cid_, w16(0));
                reply(c.seq, {v ? v.value : std::uint8_t{0xFF}});
            } else {
                reply(c.seq, {0xFF});
            }
            break;
        }
        case CMD_WRITE_PORT:
            if (serve_ports && p.size() >= 3) dbg_->port_out(cid_, w16(0), p[2]);
            reply(c.seq);
            break;
        case CMD_ADD_BREAKPOINT:   // cmd_add_breakpoint: id 0 = refused
            reply(c.seq, {0, 0});
            break;
        default:
            reply(c.seq);
            break;
    }
}

void FakeDezogif::service() {
    if (!held_ntf_.empty() && --held_left_ <= 0) {
        notify(held_ntf_);
        held_ntf_.clear();
    }
    if (close_reply_due_) {   // the deferred CMD_CLOSE reply goes out first, on whichever connection is current now
        close_reply_due_ = false;
        std::uint8_t buf[4096];
        std::size_t  n = 0;
        if (t_ && t_->state() == ::esp::TransportState::Connected) n = t_->recv(buf, sizeof(buf));   // learns of a close
        if (!t_ || t_->state() != ::esp::TransportState::Connected) {
            auto a = lsn.accept();
            if (a) {
                t_ = std::move(a);
                fp_.reset();
                n = 0;
            }
        }
        reply(close_reply_seq_);
        for (std::size_t off = 0; off < n;) {   // bytes the live client sent meanwhile
            const std::size_t k = fp_.feed(buf + off, n - off, kT0);
            off += k;
            if (fp_.ready()) handle(fp_.take());
            else if (k == 0 || fp_.failed()) break;
        }
    }
    auto read_commands = [&] {
        for (int round = 0; round < 64; ++round) {
            if (!t_ || t_->state() != ::esp::TransportState::Connected) {
                auto n = lsn.accept();
                if (n) {
                    t_ = std::move(n);
                    fp_.reset();
                } else if (!t_) {
                    return;
                }
            }
            std::uint8_t      buf[4096];
            const std::size_t n = t_->recv(buf, sizeof(buf));
            if (n == 0) return;
            std::size_t off = 0;
            while (off < n) {
                const std::size_t k = fp_.feed(buf + off, n - off, kT0);
                off += k;
                if (fp_.ready()) handle(fp_.take());
                else if (k == 0 || fp_.failed()) break;
            }
        }
    };
    if (run_first && running) run_some();
    if (!t_ || t_->state() != ::esp::TransportState::Connected) {
        auto n = lsn.accept();
        if (n) {
            t_ = std::move(n);
            fp_.reset();
        }
    }
    if (running && !async_break) {
        // the stub is not looking at the link: what the client sends now is simply never read
        std::uint8_t buf[4096];
        std::size_t n;
        while (t_ && (n = t_->recv(buf, sizeof(buf))) > 0) {
            std::size_t off = 0;
            while (off < n) {   // what the stub's UART would hold, never read: kept so a row can see it
                const std::size_t k = dfp_.feed(buf + off, n - off, kT0);
                off += k;
                if (dfp_.ready()) dropped_ids.push_back(dfp_.take().id);
                else if (k == 0 || dfp_.failed()) break;
            }
        }
        run_some();
        return;
    }
    read_commands();
    if (running) run_some();
}

}  // namespace test
}  // namespace remote
}  // namespace jnext
