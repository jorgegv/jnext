// jnext::remote::dzrp::DzrpTarget (GH #515, epic #486): a `Debugger` over a REMOTE JNEXT.
//
// WHAT IS UNDER TEST. `DzrpTarget` (src/remote/dzrp/dzrp_target.*), the non-local facade's
// run control, breakpoint and watchpoint paths (src/debug/debugger_events.cpp, _control.cpp,
// _session.cpp), end to end over a memory link against the SHIPPED `DzrpServer` on a real
// machine. There is no VHDL counterpart (debugger architecture, jnext-internal).
//
// ORACLES. (1) The same scenario run on a REFERENCE jnext through its LOCAL facade: two
// identical `ZXN_ISSUE2` machines, one behind the local `Debugger`, one served over DZRP and
// read through a `Debugger(Target&)`. (2) The DZRP 2.2.0 wire contract the shipped server
// implements (src/remote/dzrp/dzrp_server.cpp) and DeZog's `DeZogProtocol.md`, for the rows
// that run against a scripted peer.
//
//   RTG-INS-*  inspection (R2.1): registers, memory, slots, NextREGs, ports, sprites, the
//              cache and the cheap reads, failure and the profiles.
//   RTG-RUN-*  run control and execute breakpoints (R2.2).
//   RTG-WP-*   watchpoints (R2.3).
//   RTG-STEP-* instruction stepping by temporary breakpoints (R2.4, GH #516).
//   RTG-UPL-*  program upload, jnext profile (R4.3, GH #523): the plan, the refusals, the wire, parity with --load.
//   RTP-*      the remote-target probe (test/remote/remote_probe.*, GH #518): its scenario against the
//              honest served jnext, and each of its verdicts against a KNOWN fault (the oracle is the
//              Z80 encodings of its 19-byte program, Zilog UM0080, and the DZRP session rule).
//
// No socket anywhere; EVERY WAIT IS BOUNDED: the client's clock is a fake one that advances
// on every read, and every loop has an iteration cap.
//
// Run: ./build/test/remote_target_test

#include "remote/client_link.h"
#include "remote/dzrp/dzrp_client.h"
#include "remote/dzrp/dzrp_frame.h"
#include "remote/dzrp/dzrp_server.h"
#include "remote/dzrp/dzrp_target.h"
#include "remote/dzrp/nex_upload.h"
#include "remote/fake_transport.h"
#include "remote/memory_link.h"
#include "fake_dezogif.h"
#include "remote_probe.h"

#include "core/emulator.h"
#include "core/emulator_config.h"
#include "core/log.h"
#include "debug/debugger.h"
#include "debug/stack_walk.h"
#include "debug/variable_store.h"
#include "platform/emulator_boot.h"
#include "memory/mmu.h"
#include "port/nextreg.h"
#include "video/sprites.h"
#include "version.h"

#include <spdlog/sinks/ringbuffer_sink.h>

#include <algorithm>
#include <fstream>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include <unistd.h>

#include "../row_id.h"
#include "../nex_writer.h"

using jnext::dbg::Access;
using jnext::dbg::Capability;
using jnext::dbg::ClientId;
using jnext::dbg::Debugger;
using jnext::dbg::EventKind;
using jnext::dbg::MemSpace;
using jnext::dbg::PauseReason;
using jnext::dbg::PumpBudget;
using jnext::dbg::RegId;
using jnext::dbg::RegisterValidity;
using jnext::dbg::Result;
using jnext::remote::ClientLink;
using jnext::remote::FakeListener;
using jnext::remote::LinkKind;
using jnext::remote::MemoryLink;
using namespace jnext::remote::dzrp;
using SteadyClock = std::chrono::steady_clock;
using std::chrono::milliseconds;
using Bytes = std::vector<std::uint8_t>;

// -- Tiny test harness (matches dzrp_client_test) -----------------------------------------------

static int g_total = 0;
static int g_pass  = 0;
static int g_fail  = 0;
static int g_skip  = 0;

static void check(const char* id, const char* desc, bool cond, const std::string& detail = {}) {
    report_row_id(id);
    ++g_total;
    if (cond) {
        ++g_pass;
    } else {
        ++g_fail;
        std::printf("  FAIL %s: %s%s%s\n", id, desc, detail.empty() ? "" : " - ", detail.c_str());
    }
}

// -- The fake clock the client reads: every read moves it, so a wait nothing answers times out ----

static SteadyClock::time_point g_now = SteadyClock::time_point{} + std::chrono::hours(1);
static SteadyClock::time_point fake_now() {
    g_now += milliseconds(1);
    return g_now;
}
static SteadyClock::time_point server_clock() { return SteadyClock::time_point{} + std::chrono::hours(1); }

static const char* const TOKEN = "0123456789abcdef";   // never this process's token

static ClientConfig cfg() {
    ClientConfig c;
    c.session_token = TOKEN;
    c.clock         = fake_now;
    return c;
}

struct LogTap {
    std::shared_ptr<spdlog::sinks::ringbuffer_sink_mt> ring =
        std::make_shared<spdlog::sinks::ringbuffer_sink_mt>(1024);
    LogTap() { Log::debugger()->sinks().push_back(ring); }
    ~LogTap() {
        auto& s = Log::debugger()->sinks();
        s.erase(std::remove(s.begin(), s.end(), ring), s.end());
    }
    int count(const std::string& needle) const {
        int n = 0;
        for (const auto& l : ring->last_formatted())
            if (l.find(needle) != std::string::npos) ++n;
        return n;
    }
};

// -- Listener, subscription and byte helpers ------------------------------------------------------

struct StopListener : jnext::dbg::Listener {
    std::vector<jnext::dbg::PausedInfo> paused;
    std::vector<std::string>            logs;
    int                                 resumed = 0;
    void on_paused(const jnext::dbg::PausedInfo& p) override { paused.push_back(p); }
    void on_resumed(ClientId) override { ++resumed; }
    void on_reset(jnext::dbg::ResetKind) override {}
    void on_frame_ended(uint32_t) override {}
    void on_subscriptions_changed(jnext::dbg::EventKindMask) override {}
    void on_exit_requested(int) override {}
    void on_log(jnext::dbg::LogLevel, const std::string& t) override { logs.push_back(t); }
    std::vector<std::string> event_logs() const {
        std::vector<std::string> out;
        for (const auto& l : logs)
            if (l.rfind("EVENT ", 0) == 0) out.push_back(l);
        return out;
    }
    int mutates() const {
        int n = 0;
        for (const auto& l : logs)
            if (l.rfind("MUTATE ", 0) == 0) ++n;
        return n;
    }
};

static jnext::dbg::Subscription exec_sub(uint16_t addr) {
    jnext::dbg::Subscription s;
    s.kind      = EventKind::Execute;
    s.filter.lo = s.filter.hi = addr;
    return s;
}

static jnext::dbg::Subscription mem_sub(uint16_t lo, uint16_t hi, Access a) {
    jnext::dbg::Subscription s;
    s.kind      = EventKind::Mem;
    s.filter.lo = lo;
    s.filter.hi = hi;
    s.access    = a;
    return s;
}

using Cond = std::function<bool(const jnext::dbg::Event&, const Debugger&)>;

static Bytes pattern(std::size_t n, unsigned salt) {
    Bytes s(n);
    for (std::size_t i = 0; i < n; ++i) s[i] = static_cast<std::uint8_t>((i * 7u + salt + (i >> 8)) & 0xFF);
    return s;
}

static unsigned a_reg(const Debugger& d) { return d.registers().AF >> 8; }

static bool regs_equal(const Z80Registers& a, const Z80Registers& b) {
    return a.PC == b.PC && a.SP == b.SP && a.AF == b.AF && a.BC == b.BC && a.DE == b.DE && a.HL == b.HL &&
           a.IX == b.IX && a.IY == b.IY && a.AF2 == b.AF2 && a.BC2 == b.BC2 && a.DE2 == b.DE2 &&
           a.HL2 == b.HL2 && a.R == b.R && a.I == b.I && a.IM == b.IM;
}

// -- The programs ----------------------------------------------------------------------------------
//
// LOOP, at 0x8000, writing and reading `data` on every pass:
//   8000 LD A,0 / 8002 INC A / 8003 LD (data),A / 8006 LD A,(data) / 8009 JR 8002
static Bytes prog_loop(uint16_t data) {
    return {0x3E, 0x00, 0x3C, 0x32, static_cast<std::uint8_t>(data), static_cast<std::uint8_t>(data >> 8),
            0x3A, static_cast<std::uint8_t>(data), static_cast<std::uint8_t>(data >> 8), 0x18, 0xF7};
}
// DJNZ: a body that runs exactly seven times, then parks:
//   8000 LD B,7 / 8002 NOP / 8003 DJNZ 8002 / 8005 JR $
static Bytes prog_djnz() { return {0x06, 0x07, 0x00, 0x10, 0xFD, 0x18, 0xFE}; }

struct Machine {
    Emulator                  emu;
    std::unique_ptr<Debugger> dbg;
    void init(MachineType type, const Bytes& code, bool esxdos = false) {
        EmulatorConfig ec;
        ec.type        = type;
        ec.esxdos_stub = esxdos;
        emu.init(ec);
        // Memory the reads can tell apart, around the program and its data cell.
        for (uint32_t a = 0x4000; a < 0x10000; ++a) {
            if ((a >= 0x8000 && a < 0x8040) || (a >= 0x9000 && a < 0x9020)) continue;
            emu.mmu().write(static_cast<uint16_t>(a), static_cast<uint8_t>((a * 31u + (a >> 8)) & 0xFF));
        }
        for (std::size_t i = 0; i < code.size(); ++i) emu.mmu().write(static_cast<uint16_t>(0x8000 + i), code[i]);
        Z80Registers r = emu.cpu().get_registers();
        r.PC   = 0x8000;
        r.SP   = 0xFF00;
        r.IFF1 = 0;
        r.IFF2 = 0;
        r.BC   = 0x1234;
        r.DE   = 0x5678;
        r.HL   = 0x9ABC;
        emu.cpu().set_registers(r);
        dbg = std::make_unique<Debugger>(emu);
    }
};

// -- A link that counts what the client writes ------------------------------------------------------

struct CountingLink final : ClientLink {
    std::unique_ptr<ClientLink>                   in;
    std::vector<std::pair<std::uint8_t, Bytes>>   frames;   // id, payload
    std::size_t                                   mark_at = 0;
    long                                          first_reply_at = -1;
    std::size_t                                   rounds = 0;       // writes with no read since the last write
    bool                                          wrote_since_read = false;
    /// Commands the peer is made NOT to advertise: their bits are cleared in the CMD_GET_SUPPORTED_COMMANDS reply (a jnext
    /// peer without them). The server still serves them; the client must never send them.
    std::vector<int>                              mask;
    int                                           mask_seq = -1;
    int                                           close_at_cmd26 = 0;   // close the link instead of writing the Nth CMD_WRITE_BANK_MEM
    int                                           n26 = 0;
    explicit CountingLink(std::unique_ptr<ClientLink> l) : in(std::move(l)) {}
    bool open() override { return in->open(); }
    void poll(int w) override { in->poll(w); }
    jnext::remote::LinkState state() const override { return in->state(); }
    std::size_t read(std::uint8_t* b, std::size_t cap) override {
        const std::size_t n = in->read(b, cap);
        if (n > 5 && mask_seq >= 0 && b[4] == mask_seq) {   // length u32, seq, payload: the reply to the probe
            mask_seq = -1;
            for (int id : mask)
                if (5 + static_cast<std::size_t>(id / 8) < n) b[5 + id / 8] = static_cast<std::uint8_t>(b[5 + id / 8] & ~(1u << (id % 8)));
        }
        if (n > 0) wrote_since_read = false;
        if (n > 0 && first_reply_at < 0) first_reply_at = static_cast<long>(frames.size() - mark_at);
        return n;
    }
    bool write(const std::uint8_t* p, std::size_t n) override {
        if (n >= COMMAND_HEADER_BYTES && p[5] == 26 && close_at_cmd26 > 0 && ++n26 == close_at_cmd26) {
            in->close();
            return false;
        }
        if (n >= COMMAND_HEADER_BYTES) frames.push_back({p[5], Bytes(p + COMMAND_HEADER_BYTES, p + n)});
        if (n >= COMMAND_HEADER_BYTES && p[5] == CMD_GET_SUPPORTED_COMMANDS && !mask.empty()) mask_seq = p[4];
        if (!wrote_since_read) ++rounds;   // a burst: the frames written between two reads
        wrote_since_read = true;
        const bool ok    = in->write(p, n);
        if (n >= COMMAND_HEADER_BYTES && p[5] == close_after_id) in->close();   // the link drops with that request in flight
        return ok;
    }
    int  close_after_id = -1;
    void close() override { in->close(); }
    LinkKind kind() const override { return in->kind(); }
    std::string describe() const override { return in->describe(); }
    const std::string& last_error() const override { return in->last_error(); }

    void mark() { mark_at = frames.size(); first_reply_at = -1; rounds = 0; }
    std::size_t since() const { return frames.size() - mark_at; }
    int count(int id) const {
        int n = 0;
        for (const auto& f : frames) n += f.first == id ? 1 : 0;
        return n;
    }
    int count_since(int id) const {
        int n = 0;
        for (std::size_t i = mark_at; i < frames.size(); ++i) n += frames[i].first == id ? 1 : 0;
        return n;
    }
    // A copy, never a pointer: `frames` reallocates on every later write().
    std::optional<Bytes> last_payload(int id) const {
        for (std::size_t i = frames.size(); i-- > 0;)
            if (frames[i].first == id) return frames[i].second;
        return std::nullopt;
    }
};

// -- The rig: a reference machine, a served machine, the shipped server, the target, a facade -------

struct Pair {
    // Declared first, so destroyed last: the Debuggers below keep pointers to them.
    StopListener                rl;       // the remote facade's client
    StopListener                refl;     // the reference facade's client
    Machine                     ref;
    Machine                     srv;
    std::unique_ptr<DzrpServer> server;
    FakeListener*               lsn  = nullptr;
    CountingLink*               link = nullptr;
    std::unique_ptr<DzrpTarget> tgt;
    std::unique_ptr<Debugger>   remote;
    ClientId                    ra = 0;   // client of the remote facade
    ClientId                    rc = 0;   // client of the reference facade

    /// The client's config (a row shortens `response_timeout` before `connect_remote()`), and whether
    /// the served machine runs frames inside the client's waits (a synchronous step needs it).
    ClientConfig ccfg = cfg();
    bool         run_in_hook = false;
    /// Commands the served peer does not advertise (CountingLink::mask), set before `connect_remote()`.
    std::vector<int> mask_ids;
    /// The served machine is running at the client's next wait: drop the link (a link lost mid-step).
    bool         kill_when_running = false;

    explicit Pair(const Bytes& code = prog_loop(0x9000), bool connect = true,
                  MachineType type = MachineType::ZXN_ISSUE2, bool esxdos = false) {
        ref.init(type, code, esxdos);
        srv.init(type, code, esxdos);
        server = std::make_unique<DzrpServer>(*srv.dbg, server_clock);
        auto l = std::make_unique<FakeListener>();
        lsn    = l.get();
        server->server().open(std::move(l), "127.0.0.1", 0);
        srv.dbg->add_service(server->server());
        rc = ref.dbg->attach(client_info("ref")).value;
        ref.dbg->set_listener(rc, &refl);
        if (connect) connect_remote();
    }
    static jnext::dbg::ClientInfo client_info(const char* name) {
        jnext::dbg::ClientInfo ci;
        ci.name = name;
        ci.kind = jnext::dbg::ClientKind::Test;
        return ci;
    }

    void connect_remote() {
        auto cl_link = std::make_unique<CountingLink>(std::make_unique<MemoryLink>(*lsn, LinkKind::Tcp));
        link         = cl_link.get();
        cl_link->mask = mask_ids;
        auto cl = std::make_unique<DzrpClient>(std::move(cl_link), ccfg);
        cl->set_wait_hook([this] {
            if (kill_when_running && !srv.dbg->state().paused) {
                link->close();
                kill_when_running = false;
                return;
            }
            if (run_in_hook && !srv.dbg->state().paused) srv.emu.run_frame();
            srv.dbg->pump(PumpBudget{});
        });
        cl->start();
        for (int i = 0; i < 200; ++i) {
            cl->step();
            srv.dbg->pump(PumpBudget{});
            if (cl->state() == SessionState::Ready || cl->state() == SessionState::Failed) break;
        }
        tgt    = std::make_unique<DzrpTarget>(std::move(cl));
        remote = std::make_unique<Debugger>(*tgt);
        remote->add_service(*tgt);
        ra = remote->attach(client_info("remote")).value;
        remote->set_listener(ra, &rl);
        remote->pump(PumpBudget{});   // primes the edge detector on the paused target
        // The reference mirrors CMD_INIT's pause of a running machine.
        ref.dbg->pause(rc);
        ref.dbg->pump(PumpBudget{});   // primes the reference's edge detector, as the remote's above
        link->mark();
    }
    ~Pair() { disconnect(); }
    void disconnect() {
        remote.reset();
        tgt.reset();
    }
    /// One loop-owner tick: a frame on the served machine when it runs, then both pumps.
    void tick() {
        if (!srv.dbg->state().paused) srv.emu.run_frame();
        srv.dbg->pump(PumpBudget{});
        if (remote) remote->pump(PumpBudget{});
    }
    /// The reference's tick.
    void ref_tick() {
        if (!ref.dbg->state().paused) ref.emu.run_frame();
        ref.dbg->pump(PumpBudget{});
    }
    bool remote_run_to_stop(int max = 400) {
        remote->run(ra);
        for (int i = 0; i < max; ++i) {
            tick();
            if (remote->state().paused) return true;
        }
        return false;
    }
    bool ref_run_to_stop(int max = 400) {
        ref.dbg->run(rc);
        for (int i = 0; i < max; ++i) {
            ref_tick();
            if (ref.dbg->state().paused) return true;
        }
        return false;
    }
    /// Run both for `n` ticks; true when neither stopped.
    bool both_run_quiet(int n) {
        remote->run(ra);
        ref.dbg->run(rc);
        for (int i = 0; i < n; ++i) {
            tick();
            ref_tick();
        }
        return !remote->state().paused && !ref.dbg->state().paused;
    }
    uint32_t slot_page(int slot) const { return ref.dbg->mmu_slots()[static_cast<std::size_t>(slot)].nr_page; }
};

// -- A scripted DZRP peer (the dzrp_client_test idiom) ----------------------------------------------

static Bytes bitfield_of(const std::vector<int>& ids) {
    Bytes b;
    for (int id : ids) {
        if (b.size() <= static_cast<std::size_t>(id / 8)) b.resize(static_cast<std::size_t>(id / 8) + 1, 0);
        b[static_cast<std::size_t>(id / 8)] = static_cast<std::uint8_t>(b[static_cast<std::size_t>(id / 8)] | (1u << (id % 8)));
    }
    return b;
}

static std::vector<int> jnext_ids() {
    return {1, 2, 3, 4, 6, 7, 8, 9, 10, 11, 15, 16, 17, 18, 19, 20, 21, 23, 24, 25, 26, 27, 28,
            39, 40, 41, 42, 43, 50, 51};
}

static std::vector<int> jnext_ids_without(std::initializer_list<int> drop) {
    std::vector<int> v = jnext_ids();
    for (int d : drop) v.erase(std::remove(v.begin(), v.end(), d), v.end());
    return v;
}

struct Script {
    FakeListener                       lsn;
    std::unique_ptr<esp::EspTransport> t;
    FrameParser                        fp;
    std::vector<int>                   ids;      // every command received, in order
    std::vector<Command>               cmds;
    std::string                        name = "jnext v1.4.1";
    std::uint8_t                       ver[3] = {2, 2, 0};
    Bytes                              bitfield = bitfield_of(jnext_ids());
    unsigned                           next_bp_id = 1;
    int                                bp_id_override = -1;   // >= 0: every CMD 40 answers this id
    std::uint8_t                       regs_len_delta = 0;    // a GET_REGISTERS reply this many bytes short
    std::uint8_t                       regs_nslots = 8;       // the Nslots byte of a GET_REGISTERS reply
    std::uint8_t                       read_mem_extra = 0;    // a READ_MEM reply this many bytes long
    std::function<bool(Script&, const Command&)> custom;

    Script() { lsn.open(0); }
    void send(const Bytes& f) {
        if (t) t->send(f.data(), f.size());
    }
    void reply(std::uint8_t seq, const Bytes& payload = {}) { send(encode_response(seq, payload)); }
    void notify(const Bytes& payload) { send(encode_response(0, payload)); }
    void ntf_pause(std::uint8_t reason, std::uint16_t addr, std::uint8_t bank1, const std::string& text = "") {
        Bytes p = {NTF_PAUSE, reason, static_cast<std::uint8_t>(addr), static_cast<std::uint8_t>(addr >> 8), bank1};
        p.insert(p.end(), text.begin(), text.end());
        p.push_back(0);
        notify(p);
    }
    void close() {
        if (t) t->close();
    }
    int count(int id) const { return static_cast<int>(std::count(ids.begin(), ids.end(), id)); }

    Bytes init_reply() const {
        Bytes p = {0, ver[0], ver[1], ver[2], 4};
        p.insert(p.end(), name.begin(), name.end());
        p.push_back(0);
        return p;
    }
    Bytes realistic(const Command& c) {
        if (c.id == CMD_GET_REGISTERS) {
            Bytes p;
            const std::uint16_t words[12] = {0x8000, 0xFF00, 0x0044, 0, 0, 0, 0, 0x5C3A, 0, 0, 0, 0};
            for (std::uint16_t w : words) {
                p.push_back(static_cast<std::uint8_t>(w));
                p.push_back(static_cast<std::uint8_t>(w >> 8));
            }
            for (std::uint8_t b : {std::uint8_t{0x12}, std::uint8_t{0x3F}, std::uint8_t{1}, std::uint8_t{0}, std::uint8_t{8}}) p.push_back(b);
            for (int i = 0; i < 8; ++i) p.push_back(static_cast<std::uint8_t>(i < 2 ? 0xFF : 0x10 + i));
            p[28] = regs_nslots;
            p.resize(p.size() - regs_len_delta);
            return p;
        }
        if (c.id == CMD_READ_MEM && c.payload.size() >= 5) {
            const std::size_t n = static_cast<std::size_t>(c.payload[3] | (c.payload[4] << 8));
            return pattern(n + read_mem_extra, c.payload[1]);
        }
        if (c.id == CMD_READ_BANK_MEM && c.payload.size() >= 5) {
            const std::size_t n = static_cast<std::size_t>(c.payload[3] | (c.payload[4] << 8));
            return pattern(n, c.payload[0]);
        }
        if (c.id == CMD_READ_MEM_BLOCKS && c.payload.size() >= 4) {
            std::size_t total = 0;
            for (std::size_t at = 4; at + 3 < c.payload.size(); at += 4)
                total += static_cast<std::size_t>(c.payload[at + 2] | (c.payload[at + 3] << 8));
            return pattern(total, 1);
        }
        if (c.id == CMD_ADD_BREAKPOINT) {
            const unsigned id = bp_id_override >= 0 ? static_cast<unsigned>(bp_id_override) : next_bp_id++;
            return {static_cast<std::uint8_t>(id), static_cast<std::uint8_t>(id >> 8)};
        }
        if (c.id == CMD_ADD_WATCHPOINT) return {0};
        if (c.id == CMD_GET_TBBLUE_REG) return {0x0A};
        return {};
    }
    void handle(const Command& c) {
        ids.push_back(c.id);
        cmds.push_back(c);
        if (custom && custom(*this, c)) return;
        if (c.id == CMD_INIT) reply(c.seq, init_reply());
        else if (c.id == CMD_GET_SUPPORTED_COMMANDS) reply(c.seq, bitfield);
        else reply(c.seq, realistic(c));
    }
    void service() {
        for (int round = 0; round < 64; ++round) {
            if (!t || t->state() != esp::TransportState::Connected) {
                auto n = lsn.accept();
                if (n) {
                    t = std::move(n);
                    fp.reset();
                } else if (!t) {
                    return;
                }
            }
            std::uint8_t      buf[4096];
            const std::size_t n = t->recv(buf, sizeof(buf));
            if (n == 0) return;
            std::size_t off = 0;
            while (off < n) {
                const std::size_t k = fp.feed(buf + off, n - off, g_now);
                off += k;
                if (fp.ready()) handle(fp.take());
                else if (k == 0 || fp.failed()) break;
            }
        }
    }
};

/// A facade over a target over a scripted peer.
struct Scripted {
    Script                      s;
    CountingLink*               link = nullptr;
    std::unique_ptr<DzrpTarget> tgt;
    std::unique_ptr<Debugger>   d;
    StopListener                sl;
    ClientId                    a = 0;
    bool                        up = false;

    explicit Scripted(const std::function<void(Script&)>& tweak = nullptr, bool make_target = true) {
        if (tweak) tweak(s);
        auto cl_link = std::make_unique<CountingLink>(std::make_unique<MemoryLink>(s.lsn, LinkKind::Tcp));
        link         = cl_link.get();
        auto cl = std::make_unique<DzrpClient>(std::move(cl_link), cfg());
        cl->set_wait_hook([this] { s.service(); });
        cl->start();
        for (int i = 0; i < 200; ++i) {
            cl->step();
            s.service();
            if (cl->state() == SessionState::Ready || cl->state() == SessionState::Failed) break;
        }
        up = cl->state() == SessionState::Ready;
        if (!make_target) return;
        tgt = std::make_unique<DzrpTarget>(std::move(cl));
        d   = std::make_unique<Debugger>(*tgt);
        d->add_service(*tgt);
        jnext::dbg::ClientInfo ci;
        ci.name = "script";
        ci.kind = jnext::dbg::ClientKind::Test;
        a       = d->attach(ci).value;
        d->set_listener(a, &sl);
        d->pump(PumpBudget{});   // primes
        link->mark();
    }
    ~Scripted() {
        d.reset();
        tgt.reset();
    }
    void pump() {
        s.service();
        d->pump(PumpBudget{});
    }
};

// ==============================================================================================
// RTG-INS - inspection (R2.1)
// ==============================================================================================

static void ins_rows_a() {
    {
        Pair p;
        p.remote->registers();   // primes the burst
        const bool at_connect = regs_equal(p.remote->registers(), p.ref.dbg->registers());
        const auto v          = p.remote->register_validity();
        const bool validity   = v.valid(RegisterValidity::Field::Core) && v.valid(RegisterValidity::Field::IM) &&
                              !v.valid(RegisterValidity::Field::IFF1) && !v.valid(RegisterValidity::Field::IFF2) &&
                              !v.valid(RegisterValidity::Field::Halted) && !v.valid(RegisterValidity::Field::Memptr) &&
                              !v.valid(RegisterValidity::Field::Q) && !v.valid(RegisterValidity::Field::IncDecZ);
        p.remote->subscribe(p.ra, exec_sub(0x8003));
        p.ref.dbg->subscribe(p.rc, exec_sub(0x8003));
        const bool stopped = p.remote_run_to_stop() && p.ref_run_to_stop();
        check("RTG-INS-01", "registers: Core fields and IM equal the reference at connect and at a breakpoint stop; "
                            "validity is Core and IM only",
              at_connect && validity && stopped && regs_equal(p.remote->registers(), p.ref.dbg->registers()) &&
                  p.remote->registers().PC == 0x8003);
    }
    {
        Pair p;
        bool all = true;
        const struct { RegId id; uint16_t v; } sets[] = {
            {RegId::BC, 0xBEEF}, {RegId::A, 0x5A}, {RegId::HL2, 0x1357}, {RegId::I, 0x3F}, {RegId::R, 0x42},
            {RegId::IM, 2}, {RegId::SP, 0xFE00}, {RegId::IXL, 0x77}};
        for (const auto& s : sets) {
            all = all && p.remote->set_register(p.ra, s.id, s.v) == Result::Ok &&
                  p.ref.dbg->set_register(p.rc, s.id, s.v) == Result::Ok &&
                  regs_equal(p.remote->registers(), p.ref.dbg->registers());
        }
        p.link->mark();
        const Result i1 = p.remote->set_register(p.ra, RegId::IFF1, 1);
        const Result i2 = p.remote->set_register(p.ra, RegId::IFF2, 1);
        check("RTG-INS-02", "set_register for a pair, an 8-bit half, a shadow, I, R, IM, SP and IXL leaves both machines "
                            "equal; IFF1 and IFF2 are Unsupported with no frame (CMD_INTERRUPT_ON_OFF sets both)",
              all && i1 == Result::Unsupported && i2 == Result::Unsupported && p.link->since() == 0);
    }
    {
        Pair p;
        std::vector<uint8_t> a(65536), b(65536);
        const auto ra = p.remote->peek(MemSpace::cpu(), 0, 65536, a.data());
        const auto rb = p.ref.dbg->peek(MemSpace::cpu(), 0, 65536, b.data());
        const bool full = ra.status == Result::Ok && ra.value == 65536 && a == b;
        uint8_t w1[32], w2[32];
        const auto wa = p.remote->peek(MemSpace::cpu(), 0xFFF0, 32, w1);
        const auto wb = p.ref.dbg->peek(MemSpace::cpu(), 0xFFF0, 32, w2);
        const bool wrap = wa.status == Result::Ok && wa.value == 32 && std::memcmp(w1, w2, 32) == 0 &&
                          std::memcmp(w1 + 16, a.data(), 16) == 0;
        std::vector<uint8_t> big1(0x10010), big2(0x10010);
        const auto ba = p.remote->peek(MemSpace::cpu(), 0, 0x10010, big1.data());
        const auto bb = p.ref.dbg->peek(MemSpace::cpu(), 0, 0x10010, big2.data());
        check("RTG-INS-03", "Cpu reads equal the reference: the whole 64 KB, 32 bytes wrapping at 0xFFFF, and 0x10010 "
                            "bytes (a second wrap)",
              rb.status == Result::Ok && full && wb.status == Result::Ok && wrap && ba.status == bb.status &&
                  ba.value == bb.value && big1 == big2);
    }
    {
        Pair p;
        uint8_t data[32];
        for (int i = 0; i < 32; ++i) data[i] = static_cast<uint8_t>(0xA0 + i);
        const auto wa = p.remote->poke(p.ra, MemSpace::cpu(), 0x3FF0, 32, data);
        const auto wb = p.ref.dbg->poke(p.rc, MemSpace::cpu(), 0x3FF0, 32, data);
        p.link->mark();
        uint8_t r1[48], r2[48];
        const auto pa = p.remote->peek(MemSpace::cpu(), 0x3FE8, 48, r1);
        const auto pb = p.ref.dbg->peek(MemSpace::cpu(), 0x3FE8, 48, r2);
        check("RTG-INS-04", "a Cpu write of 32 bytes across ROM and RAM lands 16 and says RefusedReadOnly, as the "
                            "reference; the read-back equals the reference and costs no frame (the write pipelined its "
                            "re-read)",
              wa.status == Result::RefusedReadOnly && wa.value == 16 && wb.status == wa.status && wb.value == wa.value &&
                  pa.status == Result::Ok && pb.status == Result::Ok && std::memcmp(r1, r2, 48) == 0 &&
                  r1[0x18] == 0xB0 && p.link->since() == 0);
    }
    {
        Pair p;
        bool same = true;
        for (uint16_t pg : {0, 10, 223}) {
            std::vector<uint8_t> a(8192), b(8192);
            const auto xa = p.remote->peek(MemSpace::page(pg), 0, 8192, a.data());
            const auto xb = p.ref.dbg->peek(MemSpace::page(pg), 0, 8192, b.data());
            same = same && xa.status == Result::Ok && xb.status == Result::Ok && a == b;
        }
        uint8_t r1[32], r2[32];
        const auto sa = p.remote->peek(MemSpace::page(10), 0x1FF0, 32, r1);
        const auto sb = p.ref.dbg->peek(MemSpace::page(10), 0x1FF0, 32, r2);
        uint8_t data[32];
        std::memset(data, 0x77, sizeof(data));
        const auto wa = p.remote->poke(p.ra, MemSpace::page(10), 0x1FF0, 32, data);
        const auto wb = p.ref.dbg->poke(p.rc, MemSpace::page(10), 0x1FF0, 32, data);
        p.link->mark();
        uint8_t z[8];
        const Result i1 = p.remote->peek(MemSpace::page(0xE0), 0, 8, z).status;
        const Result i2 = p.remote->peek(MemSpace::page(0xFE), 0, 8, z).status;
        const Result i3 = p.remote->peek(MemSpace::page(0x100), 0, 8, z).status;
        check("RTG-INS-05", "Page reads equal the reference (pages 0, 10, 223); a read and a write across the page end are "
                            "short by the same 16 bytes with RefusedUnavailable; pages 0xE0, 0xFE and 0x100 are "
                            "InvalidPage with no frame",
              same && sa.status == Result::RefusedUnavailable && sa.value == 16 && sb.status == sa.status &&
                  sb.value == sa.value && std::memcmp(r1, r2, 16) == 0 && wa.status == Result::RefusedUnavailable &&
                  wa.value == 16 && wb.status == wa.status && wb.value == wa.value && i1 == Result::InvalidPage &&
                  i2 == Result::InvalidPage && i3 == Result::InvalidPage && p.link->since() == 0);
    }
    {
        Pair p;
        p.remote->registers();
        p.link->mark();
        uint8_t z[8];
        const Result r1 = p.remote->peek(MemSpace::rom(0), 0, 8, z).status;
        const Result r2 = p.remote->peek(MemSpace::divmmc_ram(0), 0, 8, z).status;
        check("RTG-INS-06", "Rom{0} and DivMmcRam{0} are Unsupported with no frame: no DZRP command names a ROM image by "
                            "index or a DivMMC bank",
              r1 == Result::Unsupported && r2 == Result::Unsupported && p.link->since() == 0);
    }
    {
        Pair p;
        const auto rs = p.remote->mmu_slots();
        const auto fs = p.ref.dbg->mmu_slots();
        bool ram = true, rom = true;
        for (std::size_t i = 0; i < 8; ++i) {
            if (fs[i].is_rom) {
                std::vector<uint8_t> a(0x2000), b(0x2000);
                const auto xa = p.remote->peek(rs[i].space, rs[i].space_offset, 0x2000, a.data());
                const auto xb = p.ref.dbg->peek(fs[i].space, fs[i].space_offset, 0x2000, b.data());
                rom = rom && rs[i].is_rom && rs[i].nr_page == 0xFF && rs[i].space == MemSpace::cpu() &&
                      xa.status == Result::Ok && xb.status == Result::Ok && a == b;
            } else {
                ram = ram && !rs[i].is_rom && rs[i].nr_page == fs[i].nr_page &&
                      rs[i].effective_page == fs[i].effective_page && rs[i].space == fs[i].space &&
                      rs[i].space_offset == fs[i].space_offset;
            }
        }
        check("RTG-INS-07", "mmu_slots(): RAM slots are field-equal to the reference; ROM slots say is_rom and 0xFF, and "
                            "the 8 KB read through each one's (space, offset) equals the reference's through its own",
              ram && rom && rs[0].is_rom && rs[1].is_rom && !rs[2].is_rom);
    }
    {
        Pair p;
        uint8_t before[64];
        p.remote->peek(MemSpace::cpu(), 0xC000, 64, before);   // fills the cache with the old mapping
        uint8_t pat[64];
        for (int i = 0; i < 64; ++i) pat[i] = static_cast<uint8_t>(0xC0 + i);
        p.remote->poke(p.ra, MemSpace::page(20), 0, 64, pat);
        p.ref.dbg->poke(p.rc, MemSpace::page(20), 0, 64, pat);
        const Result a = p.remote->set_mmu_slot(p.ra, 6, 20);
        const Result b = p.ref.dbg->set_mmu_slot(p.rc, 6, 20);
        const auto rs = p.remote->mmu_slots();
        const auto fs = p.ref.dbg->mmu_slots();
        uint8_t r1[64], r2[64];
        p.remote->peek(MemSpace::cpu(), 0xC000, 64, r1);
        p.ref.dbg->peek(MemSpace::cpu(), 0xC000, 64, r2);
        check("RTG-INS-08", "set_mmu_slot(6, 20) on both: the slots are equal and the read after it shows the new page, "
                            "not the cache's old bytes",
              a == Result::Ok && b == Result::Ok && rs[6].nr_page == 20 && fs[6].nr_page == 20 &&
                  std::memcmp(r1, r2, 64) == 0 && std::memcmp(r1, pat, 64) == 0 && std::memcmp(before, pat, 64) != 0);
    }
}

static void ins_rows_b() {
    {
        Pair p;
        p.remote->registers();   // the burst is spent
        bool all = true;
        for (int r = 0; r < 256; ++r)
            all = all && p.remote->nextreg_peek(static_cast<uint8_t>(r)) == p.ref.dbg->nextreg_peek(static_cast<uint8_t>(r));
        // A cold line: drop the cache by writing, then read one register of it.
        p.remote->nextreg_write(p.ra, 0x15, 0x03);
        p.ref.dbg->nextreg_write(p.rc, 0x15, 0x03);
        p.link->mark();
        const uint8_t v1 = p.remote->nextreg_peek(0x15);
        const std::size_t first = p.link->since();
        const long before_reply = p.link->first_reply_at;
        const uint8_t v2 = p.remote->nextreg_peek(0x14);   // same line of 16
        check("RTG-INS-09", "all 256 NextREGs equal the reference; the first read of a register fetches its line of 16 "
                            "(16 frames, the window's 15 written before the first reply); the neighbours cost nothing; a "
                            "write is seen on both",
              all && v1 == p.ref.dbg->nextreg_peek(0x15) && v1 == 0x03 && first == 16 && before_reply == 15 &&
                  p.link->since() == 16 && v2 == p.ref.dbg->nextreg_peek(0x14));
    }
    {
        Pair p;
        const auto ia = p.remote->port_in(p.ra, 0x7FFE);
        const auto ib = p.ref.dbg->port_in(p.rc, 0x7FFE);
        const Result oa = p.remote->port_out(p.ra, 0x7FFD, 0x03);
        const Result ob = p.ref.dbg->port_out(p.rc, 0x7FFD, 0x03);
        const auto rs = p.remote->mmu_slots();
        const auto fs = p.ref.dbg->mmu_slots();
        bool slots = true;
        for (std::size_t i = 0; i < 8; ++i)
            if (!fs[i].is_rom) slots = slots && rs[i].nr_page == fs[i].nr_page;
        uint8_t r1[64], r2[64];
        p.remote->peek(MemSpace::cpu(), 0xC000, 64, r1);
        p.ref.dbg->peek(MemSpace::cpu(), 0xC000, 64, r2);
        check("RTG-INS-10", "port_in and port_out(0x7FFD) on both: the value read, the slots and the paged-in bytes are equal",
              ia.status == Result::Ok && ib.status == Result::Ok && ia.value == ib.value && oa == Result::Ok &&
                  ob == Result::Ok && slots && std::memcmp(r1, r2, 64) == 0);
    }
    {
        Pair p;
        for (Machine* m : {&p.ref, &p.srv}) {
            auto& sp = m->emu.sprites();
            const uint8_t attrs[3][5] = {{0x10, 0x20, 0x35, 0xC5, 0x00},        // visible, extended, pattern 5
                                         {0x40, 0x50, 0xA2, 0xC7, 0xC8 | 0x01},   // 4-bit, N6 set, scaled
                                         {0xFF, 0x7F, 0x01, 0x80, 0x00}};
            for (int s = 0; s < 3; ++s)
                for (int b = 0; b < 5; ++b) sp.write_attr_byte_at(static_cast<uint8_t>(s * 40), static_cast<uint8_t>(b), attrs[s][b]);
            for (int i = 0; i < 600; ++i) sp.write_pattern_byte_at(static_cast<uint16_t>(i * 13), static_cast<uint8_t>(i * 7 + 3));
            m->emu.nextreg().write(0x43, 0x20);   // sprite palette 0 for the next palette writes
            m->emu.nextreg().write(0x40, 3);
            m->emu.nextreg().write(0x41, 0xAB);
        }
        bool eq = true;
        const auto sa = p.remote->sprites();
        const auto sb = p.ref.dbg->sprites();
        eq = sa.size() == 128 && sb.size() == 128;
        for (std::size_t i = 0; eq && i < 128; ++i)
            eq = sa[i].x == sb[i].x && sa[i].y == sb[i].y && sa[i].pattern == sb[i].pattern &&
                 sa[i].palette_offset == sb[i].palette_offset && sa[i].visible == sb[i].visible &&
                 sa[i].x_mirror == sb[i].x_mirror && sa[i].y_mirror == sb[i].y_mirror && sa[i].rotate == sb[i].rotate &&
                 sa[i].is_4bit == sb[i].is_4bit && sa[i].x_scale == sb[i].x_scale && sa[i].y_scale == sb[i].y_scale;
        bool raw = true;
        for (uint8_t i : {0, 40, 80, 127}) raw = raw && p.remote->sprite_attr_raw(i).value == p.ref.dbg->sprite_attr_raw(i).value;
        const auto pa = p.remote->pattern_ram();
        const auto pb = p.ref.dbg->pattern_ram();
        const bool pat = pa.size == pb.size && pa.size == 16384 && std::memcmp(pa.data, pb.data, pa.size) == 0;
        bool pal = true;
        for (int bank = 0; bank < 2; ++bank)
            for (int i = 0; i < 256; ++i)
                pal = pal && p.remote->sprite_palette_rgb333(bank, static_cast<uint8_t>(i)).value ==
                                 p.ref.dbg->sprite_palette_rgb333(bank, static_cast<uint8_t>(i)).value;
        const auto ca = p.remote->sprite_clip();
        const auto cb = p.ref.dbg->sprite_clip();
        p.link->mark();
        const uint8_t one[5] = {1, 2, 3, 4, 5};
        const Result w1 = p.remote->set_sprite_attr_raw(p.ra, 0, one, 5);
        const Result w2 = p.remote->write_pattern_ram(p.ra, 0, one, 5);
        check("RTG-INS-11", "sprites after identical writes on both machines (a 4-bit sprite with N6 and a scale): the 128 "
                            "decoded entries, the raw attributes, the 16 KB pattern RAM, both palettes and the clip "
                            "window equal the reference; writing sprites is Unsupported with no frame",
              eq && raw && pat && pal && ca.x1 == cb.x1 && ca.x2 == cb.x2 && ca.y1 == cb.y1 && ca.y2 == cb.y2 &&
                  sa[40].is_4bit && w1 == Result::Unsupported && w2 == Result::Unsupported && p.link->since() == 0);
    }
    {
        Pair p;
        p.remote->registers();   // the connect-time burst: the SP is now known
        p.remote->subscribe(p.ra, exec_sub(0x8003));
        const bool stopped = p.remote_run_to_stop();
        p.link->mark();
        const Z80Registers r = p.remote->registers();
        const std::size_t burst = p.link->since();
        const long before_reply = p.link->first_reply_at;
        p.link->mark();
        uint8_t b[16], sp[16];
        p.remote->peek(MemSpace::cpu(), 0x8000, 16, b);
        p.remote->peek(MemSpace::cpu(), r.SP, 16, sp);
        check("RTG-INS-12", "the first registers() after a breakpoint stop is one round trip of two frames (registers and "
                            "the memory around PC and SP); a read of PC's line and of SP's line then costs nothing",
              stopped && r.PC == 0x8003 && burst == 2 && before_reply == 2 && p.link->since() == 0);
    }
    {
        Pair p;
        uint8_t a[4], b[4];
        p.remote->peek(MemSpace::cpu(), 0x9000, 4, a);
        p.link->mark();
        p.remote->peek(MemSpace::cpu(), 0x9000, 4, b);
        const bool cached = p.link->since() == 0;
        // after run() and a stop the line is fetched again
        p.remote->subscribe(p.ra, exec_sub(0x8002));
        p.remote_run_to_stop();
        p.remote->peek(MemSpace::cpu(), 0x9000, 4, a);   // burst + fetch
        p.link->mark();
        p.remote->peek(MemSpace::cpu(), 0x9000, 4, b);
        const bool cached2 = p.link->since() == 0;
        // while running: one fetch per tick
        const auto subs = p.remote->subscriptions(true);
        if (!subs.empty()) p.remote->unsubscribe(p.ra, subs[0].id);
        p.remote->run(p.ra);
        // A frame runs on the served machine and the remote is not pumped: the line cached at the stop describes a
        // machine that has since moved, so the read must fetch (the cache goes at the resume, not at the next pump).
        p.srv.emu.run_frame();
        p.srv.dbg->pump(PumpBudget{});
        uint8_t fresh[1];
        p.remote->peek(MemSpace::cpu(), 0x9000, 1, fresh);
        const bool dropped_at_resume = fresh[0] != b[0];
        p.tick();
        uint8_t v1[1], v2[1], v3[1];
        p.link->mark();
        p.remote->peek(MemSpace::cpu(), 0x9000, 1, v1);
        p.remote->peek(MemSpace::cpu(), 0x9000, 1, v2);
        const std::size_t one_tick = p.link->since();
        p.tick();
        p.link->mark();
        p.remote->peek(MemSpace::cpu(), 0x9000, 1, v3);
        const std::size_t next_tick = p.link->since();
        check("RTG-INS-13", "cache lifetime: a re-read while paused costs nothing; after run() and a stop it is fetched again; "
                            "while running two reads in one tick cost one fetch and the next tick fetches again and sees "
                            "what the running loop wrote",
              cached && cached2 && dropped_at_resume && one_tick == 1 && v1[0] == v2[0] && next_tick == 1 &&
                  v3[0] != v1[0]);
    }
    {
        Pair p;
        const auto ti = p.remote->target_info();
        check("RTG-INS-14", "target_info(): a remote, named 'jnext v<version>', DZRP 2.2.0, over the memory link",
              ti.kind == jnext::dbg::TargetKind::Remote && ti.name == std::string("jnext v") + JNEXT_VERSION_STRING &&
                  ti.version == "2.2.0" && ti.link.rfind("mem:", 0) == 0);
    }
    {
        Pair p;
        jnext::dbg::CapabilitySet want;
        for (auto c : {Capability::Run, Capability::Pause, Capability::InstructionStep, Capability::RunToCursor,
                       Capability::ExecuteBreakpoints, Capability::Watchpoints,
                       Capability::CommandsWhileRunning, Capability::RegisterWrite, Capability::Memory,
                       Capability::MemoryWhileRunning, Capability::PhysicalMemory, Capability::MmuSlots,
                       Capability::NextRegs, Capability::Ports, Capability::SpriteData, Capability::SpritePaletteClip})
            want.set(c);
        check("RTG-INS-15", "capabilities() are exactly the sixteen (the whole first group); InstructionStep and "
                            "RunToCursor are present; right after connect Core is valid and Run is available (a jnext "
                            "peer is never 'no debuggee')",
              p.remote->capabilities() == want && p.remote->capabilities().has(Capability::InstructionStep) &&
                  p.remote->capabilities().has(Capability::RunToCursor) &&
                  p.remote->why_unavailable(Capability::InstructionStep).empty() &&
                  p.remote->why_unavailable(Capability::RunToCursor).empty() &&
                  p.remote->register_validity().valid(RegisterValidity::Field::Core) &&
                  p.remote->why_unavailable(Capability::Run).empty());
    }
    {
        Scripted s([](Script& sc) { sc.bitfield = bitfield_of(jnext_ids_without({42, 43, 28, 27})); });
        const bool no_wp = !s.d->capabilities().has(Capability::Watchpoints) &&
                           s.d->why_unavailable(Capability::Watchpoints) == "the remote does not serve CMD_ADD_WATCHPOINT" &&
                           s.d->capabilities().has(Capability::NextRegs);
        const Result sub = s.d->subscribe(s.a, mem_sub(0x4000, 0x40FF, Access::Write)).status;
        uint8_t mem[16];
        s.d->peek(MemSpace::cpu(), 0x8000, 16, mem);   // a miss, without CMD_READ_MEM_BLOCKS
        const Result nrw = s.d->nextreg_write(s.a, 0x15, 1);
        check("RTG-INS-16", "a remote without CMD 42/43, 28 and 27: Watchpoints absent with the command named and never sent; "
                            "a memory miss reads with CMD_READ_MEM; NextRegs present but writing is Unsupported",
              s.up && no_wp && sub == Result::Unsupported && s.s.count(42) == 0 && s.s.count(28) == 0 &&
                  s.s.count(CMD_READ_MEM) >= 1 && s.s.count(27) == 0 && nrw == Result::Unsupported);
    }
    {
        Scripted s;
        s.d->registers();
        s.s.close();
        LogTap log;
        // The target has not yet noticed the loss (no pump): the write finds it out itself, in the middle of the verb.
        uint8_t data[4] = {1, 2, 3, 4};
        const auto pk = s.d->poke(s.a, MemSpace::page(3), 0, 4, data);
        uint8_t buf[4];
        const bool verbs = s.d->run(s.a) == Result::Unsupported && s.d->pause(s.a) == Result::Unsupported &&
                           s.d->peek(MemSpace::cpu(), 0, 4, buf).status == Result::Unsupported &&
                           s.d->set_register(s.a, RegId::BC, 1) == Result::Unsupported &&
                           s.d->subscribe(s.a, exec_sub(0x8000)).status == Result::Unsupported &&
                           s.d->registers().PC == 0;
        s.d->pump(PumpBudget{});
        // The write's OWN round trip failing: the page's line is already cached, so the facade's old-byte read costs
        // nothing and the loss is met by the write itself.
        Scripted t;
        uint8_t  seen[4];
        t.d->peek(MemSpace::page(3), 0, 4, seen);
        t.s.close();
        const auto pk2 = t.d->poke(t.a, MemSpace::page(3), 0, 4, data);
        check("RTG-INS-17", "link loss: poke(Page) is Unsupported and logs no MUTATE, whether the loss is met by the "
                            "facade's old-byte read or by the write's own round trip; every verb is Unsupported; "
                            "capabilities are empty with 'link lost: ...'; the validity is empty; peer_connected() is "
                            "false; no Paused",
              pk2.status == Result::Unsupported && t.sl.mutates() == 0 && !t.tgt->connected() &&
                  pk.status == Result::Unsupported && s.sl.mutates() == 0 && verbs && s.d->capabilities().bits() == 0 &&
                  s.d->why_unavailable(Capability::Run).rfind("link lost: ", 0) == 0 &&
                  s.d->register_validity().bits == 0 && !s.tgt->peer_connected() && !s.tgt->connected() &&
                  s.sl.paused.empty());
    }
    {
        Pair p;
        auto idle = [&] {
            const std::size_t before = p.link->frames.size();
            (void)p.tgt->info();
            (void)p.tgt->capabilities();
            (void)p.tgt->why_unavailable(Capability::Run);
            (void)p.tgt->register_validity();
            (void)p.tgt->run_state();
            jnext::dbg::TargetStop ts;
            (void)p.tgt->take_stop(ts);
            (void)p.remote->capabilities();
            (void)p.remote->state();
            return p.link->frames.size() == before;
        };
        const bool paused = idle();
        p.remote->run(p.ra);
        const bool running = idle();
        p.server.reset();   // the server's end goes away
        p.tgt->service_once(0);
        const bool lost = !p.tgt->connected() && idle();
        check("RTG-INS-18", "info, capabilities, why_unavailable, register_validity, run_state and take_stop write no frame: "
                            "paused, running and lost",
              paused && running && lost);
    }
    {
        Scripted s([](Script& sc) {
            sc.name   = "dezogif v2.1.0";
            sc.ver[1] = 1;
            sc.bitfield.clear();
        });
        const std::size_t before = s.s.ids.size();
        s.d->registers();
        s.d->nextreg_peek(5);
        s.d->state();
        const Result r = s.d->run(s.a);
        s.d->pump(PumpBudget{});
        jnext::dbg::CapabilitySet want;   // RTG-DZG-01's set
        for (Capability x : {Capability::Pause, Capability::ExecuteBreakpoints, Capability::RegisterWrite, Capability::Memory,
                             Capability::MmuSlots, Capability::NextRegs, Capability::Ports, Capability::SpritePaletteClip})
            want.set(x);
        bool only_reads = true;
        for (std::size_t i = before; i < s.s.ids.size(); ++i)
            only_reads = only_reads && (s.s.ids[i] == CMD_GET_REGISTERS || s.s.ids[i] == CMD_GET_TBBLUE_REG);
        check("RTG-INS-19", "a dezogif_ng profile with no debuggee: the capability set is RTG-DZG-01's, run() is Unsupported, and "
                            "the only frames after the handshake are the reads asked for (CMD 3, CMD 11), never a CMD 6",
              s.up && s.tgt->client().profile() == Profile::DezogifNg && s.d->capabilities() == want &&
                  s.d->why_unavailable(Capability::Run) == "no program loaded: upload one" && r == Result::Unsupported &&
                  s.s.ids.size() > before && only_reads && s.s.count(CMD_CONTINUE) == 0);
    }
    {
        // a hostile peer: a GET_REGISTERS reply one byte short ends the session
        Scripted s([](Script& sc) { sc.regs_len_delta = 1; }, true);
        const Z80Registers z = s.d->registers();
        // and the verb stops talking to the peer it has just judged hostile
        Scripted u([](Script& sc) { sc.regs_len_delta = 1; }, true);
        uint8_t  mem[8];
        const auto pk = u.d->peek(MemSpace::cpu(), 0x8000, 8, mem);
        // and a single-request getter (the sprite clip window) that meets it in the same verb
        Scripted v([](Script& sc) { sc.regs_len_delta = 1; }, true);
        v.d->sprite_clip();
        check("RTG-INS-20", "a CMD_GET_REGISTERS reply of the wrong length is a protocol error: the target is lost, registers "
                            "are zero, every verb Unsupported and exactly one CMD_GET_REGISTERS was sent; a Cpu read that "
                            "meets the same reply sends no memory read after it, and neither does a sprite getter",
              z.PC == 0 && !s.tgt->connected() && s.d->capabilities().bits() == 0 &&
                  s.tgt->lost_reason().find("CMD_GET_REGISTERS") != std::string::npos &&
                  s.s.count(CMD_GET_REGISTERS) == 1 && pk.status == Result::Unsupported && !u.tgt->connected() &&
                  u.s.count(CMD_GET_REGISTERS) == 1 && u.s.count(CMD_READ_MEM) == 0 &&
                  u.s.count(CMD_READ_MEM_BLOCKS) == 0 && v.s.count(CMD_GET_REGISTERS) == 1 &&
                  v.s.count(CMD_GET_SPRITES_CLIP_WINDOW_AND_CONTROL) == 0);
    }
    {
        Scripted s([](Script& sc) {
            sc.read_mem_extra = 3;
            sc.bitfield       = bitfield_of(jnext_ids_without({28}));
        });
        uint8_t buf[16];
        const auto r = s.d->peek(MemSpace::cpu(), 0x8000, 16, buf);
        check("RTG-INS-21", "a read reply longer than asked is a protocol error: the target is lost and nothing is returned",
              r.status == Result::Unsupported && !s.tgt->connected());
    }
    {
        // 37 bytes, but a slot count that is not 8
        Scripted s([](Script& sc) { sc.regs_nslots = 7; });
        const Z80Registers z = s.d->registers();
        check("RTG-INS-22", "a CMD_GET_REGISTERS reply of 37 bytes whose slot count is not 8 is a protocol error: the "
                            "target is lost and registers are zero",
              z.PC == 0 && !s.tgt->connected() && s.tgt->lost_reason().find("CMD_GET_REGISTERS") != std::string::npos);
    }
    {
        // Two slots map one page: a write through one is seen through the other, as on the reference.
        Pair p;
        p.remote->set_mmu_slot(p.ra, 6, 20);
        p.remote->set_mmu_slot(p.ra, 7, 20);
        p.ref.dbg->set_mmu_slot(p.rc, 6, 20);
        p.ref.dbg->set_mmu_slot(p.rc, 7, 20);
        uint8_t old[4], a[4], b[4];
        p.remote->peek(MemSpace::cpu(), 0xE000, 4, old);   // caches the line through slot 7
        const uint8_t data[4] = {0x11, 0x22, 0x33, 0x44};
        p.remote->poke(p.ra, MemSpace::cpu(), 0xC000, 4, data);
        p.ref.dbg->poke(p.rc, MemSpace::cpu(), 0xC000, 4, data);
        p.remote->peek(MemSpace::cpu(), 0xE000, 4, a);
        p.ref.dbg->peek(MemSpace::cpu(), 0xE000, 4, b);
        check("RTG-INS-23", "two slots mapping one page: a Cpu write through one is seen through the other (the cached "
                            "line of the other slot is not left stale), as on the reference",
              std::memcmp(a, b, 4) == 0 && std::memcmp(a, data, 4) == 0 && std::memcmp(old, data, 4) != 0);
    }
    {
        // The other views: a Page write is seen through the Cpu view of a slot that maps it, and a Cpu write through the Page view.
        Pair p;
        p.remote->set_mmu_slot(p.ra, 6, 20);
        p.ref.dbg->set_mmu_slot(p.rc, 6, 20);
        uint8_t c0[4], c1[4], c2[4], g0[4], g1[4], g2[4];
        p.remote->peek(MemSpace::cpu(), 0xC000, 4, c0);            // cached through the slot
        const uint8_t via_page[4] = {0xA1, 0xA2, 0xA3, 0xA4};
        p.remote->poke(p.ra, MemSpace::page(20), 0, 4, via_page);
        p.ref.dbg->poke(p.rc, MemSpace::page(20), 0, 4, via_page);
        p.remote->peek(MemSpace::cpu(), 0xC000, 4, c1);
        p.ref.dbg->peek(MemSpace::cpu(), 0xC000, 4, c2);
        const bool page_to_cpu = std::memcmp(c1, c2, 4) == 0 && std::memcmp(c1, via_page, 4) == 0 && std::memcmp(c0, via_page, 4) != 0;
        p.remote->peek(MemSpace::page(20), 0, 4, g0);               // cached as a page line
        const uint8_t via_cpu[4] = {0xB1, 0xB2, 0xB3, 0xB4};
        p.remote->poke(p.ra, MemSpace::cpu(), 0xC000, 4, via_cpu);
        p.ref.dbg->poke(p.rc, MemSpace::cpu(), 0xC000, 4, via_cpu);
        p.remote->peek(MemSpace::page(20), 0, 4, g1);
        p.ref.dbg->peek(MemSpace::page(20), 0, 4, g2);
        check("RTG-INS-24", "a Page write is seen through the Cpu view of a slot that maps the page, and a Cpu write "
                            "through the Page view, both as on the reference",
              page_to_cpu && std::memcmp(g1, g2, 4) == 0 && std::memcmp(g1, via_cpu, 4) == 0 && std::memcmp(g0, via_cpu, 4) != 0);
    }
}

// ==============================================================================================
// RTG-RUN - run control and execute breakpoints (R2.2)
// ==============================================================================================

static void run_rows_a() {
    {
        Pair p;
        p.remote->run(p.ra);
        for (int i = 0; i < 3; ++i) p.tick();
        const bool running = !p.remote->state().paused && !p.srv.dbg->state().paused;
        p.remote->pause(p.ra);
        for (int i = 0; i < 6; ++i) p.tick();
        const auto st = p.remote->state();
        p.ref.dbg->run(p.rc);
        p.ref_tick();
        p.ref.dbg->pause(p.rc);
        p.ref_tick();
        const auto rs = p.ref.dbg->state();
        check("RTG-RUN-01", "run() runs the served machine and pause() stops it: one Resumed and one Paused (User, by the "
                            "caller) reach the listener, as on the reference",
              running && st.paused && st.pause_reason.kind == PauseReason::Kind::User && st.pause_reason.by == p.ra &&
                  p.rl.resumed == 1 && p.rl.paused.size() == 1 && p.rl.paused[0].reason.by == p.ra &&
                  rs.pause_reason.kind == PauseReason::Kind::User && rs.pause_reason.by == p.rc);
    }
    {
        Pair p;
        p.remote->run(p.ra);
        p.tick();
        p.link->mark();
        const Result r = p.remote->run(p.ra);
        check("RTG-RUN-02", "run() on a running remote is Ok and writes no frame",
              r == Result::Ok && p.link->since() == 0 && p.remote->state().paused == false);
    }
    {
        Pair p;
        const auto a = p.remote->subscribe(p.ra, exec_sub(0x8003));
        const auto b = p.ref.dbg->subscribe(p.rc, exec_sub(0x8003));
        const bool stopped = p.remote_run_to_stop() && p.ref_run_to_stop();
        const auto st = p.remote->state();
        const auto rs = p.ref.dbg->state();
        check("RTG-RUN-03", "a RAM breakpoint stops both: Breakpoint{own id, 0x8003}, matched == [id], equal registers",
              stopped && st.pause_reason.kind == PauseReason::Kind::Breakpoint && st.pause_reason.id == a.value &&
                  st.pause_reason.addr == 0x8003 && rs.pause_reason.kind == PauseReason::Kind::Breakpoint &&
                  rs.pause_reason.id == b.value && p.rl.paused.size() == 1 && p.rl.paused[0].matched.size() == 1 &&
                  p.rl.paused[0].matched[0].event_id == a.value && regs_equal(p.remote->registers(), p.ref.dbg->registers()));
    }
    {
        Pair p;
        const uint16_t pg = static_cast<uint16_t>(p.slot_page(4));
        jnext::dbg::Subscription wrong = exec_sub(0x8003);
        wrong.filter.page = static_cast<uint16_t>(pg + 1);
        p.remote->subscribe(p.ra, wrong);
        p.ref.dbg->subscribe(p.rc, wrong);
        // quiet AND no hit at the remote at all: a hit the client then ignores would cost a CONTINUE
        const bool silent = p.both_run_quiet(6) && p.link->count(CMD_CONTINUE) == 1;
        jnext::dbg::Subscription right = exec_sub(0x8003);
        right.filter.page = pg;
        const auto rid = p.remote->subscribe(p.ra, right);
        const auto fid = p.ref.dbg->subscribe(p.rc, right);
        bool stopped = false;
        for (int i = 0; i < 400 && !stopped; ++i) {
            p.tick();
            p.ref_tick();
            stopped = p.remote->state().paused && p.ref.dbg->state().paused;
        }
        check("RTG-RUN-04", "a page-qualified breakpoint: the wrong page stops neither facade, the right page stops both "
                            "and it is the right subscription that the stop names",
              silent && stopped && p.remote->state().pause_reason.kind == PauseReason::Kind::Breakpoint &&
                  p.ref.dbg->state().pause_reason.kind == PauseReason::Kind::Breakpoint &&
                  p.remote->state().pause_reason.id == rid.value && p.ref.dbg->state().pause_reason.id == fid.value &&
                  p.remote->registers().PC == 0x8003);
    }
    {
        Pair p;
        // a program in ROM: patch the ROM image both machines read at 0x0000
        for (Machine* m : {&p.ref, &p.srv}) {
            const auto sel = p.ref.dbg->rom_select();
            uint8_t* rom = const_cast<uint8_t*>(m->emu.mmu().rom_image_ptr(static_cast<uint8_t>(sel.index)));
            if (rom) {
                rom[0x100] = 0x00;
                rom[0x101] = 0x00;
                rom[0x102] = 0x18;
                rom[0x103] = 0xFE;
            }
            Z80Registers r = m->emu.cpu().get_registers();
            r.PC           = 0x0100;
            m->emu.cpu().set_registers(r);
        }
        p.remote->subscribe(p.ra, exec_sub(0x0101));
        p.ref.dbg->subscribe(p.rc, exec_sub(0x0101));
        const bool stopped = p.remote_run_to_stop() && p.ref_run_to_stop();
        check("RTG-RUN-05", "a breakpoint in ROM (any page) stops both",
              stopped && p.remote->registers().PC == 0x0101 && p.ref.dbg->registers().PC == 0x0101 &&
                  p.remote->state().pause_reason.kind == PauseReason::Kind::Breakpoint);
    }
    {
        Pair p;
        jnext::dbg::Subscription s = exec_sub(0x8003);
        s.condition = [](const jnext::dbg::Event&, const Debugger& d) { return a_reg(d) == 5; };
        p.remote->subscribe(p.ra, s);
        p.ref.dbg->subscribe(p.rc, s);
        const bool stopped = p.remote_run_to_stop() && p.ref_run_to_stop();
        check("RTG-RUN-06", "a breakpoint with a register condition: every false hit is one CONTINUE frame, and both stop at "
                            "the same true hit with equal registers",
              stopped && a_reg(*p.remote) == 5 && a_reg(*p.ref.dbg) == 5 && p.link->count(CMD_CONTINUE) == 5 &&
                  regs_equal(p.remote->registers(), p.ref.dbg->registers()));
    }
    {
        Pair p(prog_djnz());
        jnext::dbg::Subscription s = exec_sub(0x8002);
        s.once = true;
        p.remote->subscribe(p.ra, s);
        p.ref.dbg->subscribe(p.rc, s);
        const bool stopped = p.remote_run_to_stop() && p.ref_run_to_stop();
        const int removes = p.link->count(CMD_REMOVE_BREAKPOINT);
        const bool quiet = p.both_run_quiet(30);
        check("RTG-RUN-07", "a once breakpoint stops once on both; the remote's CMD_REMOVE_BREAKPOINT follows the hit; the "
                            "next run does not stop there",
              stopped && removes == 1 && quiet && p.remote->registers().PC == p.ref.dbg->registers().PC);
    }
    {
        Pair p(prog_djnz());
        int n_remote = 0, n_ref = 0;
        jnext::dbg::Subscription c1 = exec_sub(0x8002);
        c1.handler = [&](const jnext::dbg::Event&, Debugger&) { ++n_remote; return jnext::dbg::Action::Continue; };
        jnext::dbg::Subscription c2 = c1;
        c2.handler = [&](const jnext::dbg::Event&, Debugger&) { ++n_ref; return jnext::dbg::Action::Continue; };
        p.remote->subscribe(p.ra, c1);
        p.ref.dbg->subscribe(p.rc, c2);
        p.both_run_quiet(60);
        // a Log action logs the same lines on both
        Pair q(prog_djnz());
        jnext::dbg::Subscription lg = exec_sub(0x8002);
        lg.action = jnext::dbg::Action::Log;
        q.remote->subscribe(q.ra, lg);
        q.ref.dbg->subscribe(q.rc, lg);
        q.both_run_quiet(60);
        check("RTG-RUN-08", "a Continue handler counts the same seven hits on both; a Log action logs the same lines",
              n_remote == 7 && n_ref == 7 && q.rl.event_logs().size() == 7 &&
                  q.rl.event_logs() == q.refl.event_logs());
    }
    {
        Pair p;
        const auto a = p.remote->subscribe(p.ra, exec_sub(0x8003));
        p.link->mark();
        p.remote->set_enabled(p.ra, a.value, false);
        const bool removed = p.link->count_since(CMD_REMOVE_BREAKPOINT) == 1;
        p.remote->run(p.ra);
        for (int i = 0; i < 5; ++i) p.tick();
        const bool no_stop = !p.remote->state().paused;
        p.remote->pause(p.ra);
        for (int i = 0; i < 4; ++i) p.tick();
        p.link->mark();
        p.remote->set_enabled(p.ra, a.value, true);
        const bool readded = p.link->count_since(CMD_ADD_BREAKPOINT) == 1;
        p.link->mark();
        p.remote->set_master_enabled(false);
        const bool master = p.link->count_since(CMD_REMOVE_BREAKPOINT) == 1;
        p.link->mark();
        p.remote->set_master_enabled(true);
        const bool master_on = p.link->count_since(CMD_ADD_BREAKPOINT) == 1;
        p.link->mark();
        p.remote->set_client_enabled(p.ra, false);
        const bool client = p.link->count_since(CMD_REMOVE_BREAKPOINT) == 1;
        check("RTG-RUN-09", "enable and disable mirror to the remote: a disabled breakpoint is removed (CMD 41) and does not "
                            "stop; enabling adds it (CMD 40); master off and a client switch remove it too",
              removed && no_stop && readded && master && master_on && client);
    }
    {
        Pair p;
        const auto a = p.remote->subscribe(p.ra, exec_sub(0x8003));
        const auto b = p.remote->subscribe(p.ra, exec_sub(0x8003));
        const int adds = p.link->count(CMD_ADD_BREAKPOINT);
        p.remote->unsubscribe(p.ra, a.value);
        const int mid = p.link->count(CMD_REMOVE_BREAKPOINT);
        p.remote->unsubscribe(p.ra, b.value);
        check("RTG-RUN-10", "two subscriptions on one address make one CMD 40; removing both makes one CMD 41, after the "
                            "second",
              adds == 1 && mid == 0 && p.link->count(CMD_REMOVE_BREAKPOINT) == 1);
    }
}

static void run_rows_b() {
    {
        Pair p;
        StopListener own;
        jnext::dbg::ClientInfo ci;
        ci.name = "own";
        ci.kind = jnext::dbg::ClientKind::Test;
        const ClientId oc = p.srv.dbg->attach(ci).value;
        p.srv.dbg->set_listener(oc, &own);
        const auto y = p.srv.dbg->subscribe(oc, exec_sub(0x8002));
        const auto x = p.remote->subscribe(p.ra, exec_sub(0x8006));
        const bool first = p.remote_run_to_stop();
        const auto st1 = p.remote->state();
        const bool ymatch = own.paused.size() == 1 && own.paused[0].matched.size() == 1 &&
                            own.paused[0].matched[0].event_id == y.value;
        const bool other = st1.pause_reason.kind == PauseReason::Kind::User && st1.pause_reason.by == jnext::dbg::CLIENT_NONE &&
                           st1.pause_reason.text == "breakpoint of another debugger client" &&
                           p.rl.paused.size() == 1 && p.rl.paused[0].matched.empty();
        const bool second = p.remote_run_to_stop();
        const auto st2 = p.remote->state();
        check("RTG-RUN-11", "another client of the served jnext: its breakpoint's stop is its own (it sees Breakpoint) and "
                            "the remote sees User with no owner, the remote's words and no match; after run() the remote's "
                            "own breakpoint is a Breakpoint",
              first && ymatch && other && second && st2.pause_reason.kind == PauseReason::Kind::Breakpoint &&
                  st2.pause_reason.id == x.value && st2.pause_reason.addr == 0x8006);
    }
    {
        // A: the session pause (CMD_INIT stopped a running machine) is released at the end of the session
        Pair a(prog_loop(0x9000), false);
        a.connect_remote();
        const bool paused_in_session = a.srv.dbg->state().paused;
        a.disconnect();
        for (int i = 0; i < 4; ++i) a.srv.dbg->pump(PumpBudget{});
        const bool released = !a.srv.dbg->state().paused;
        // B: a pause the served jnext's own client made before the connect survives it
        Pair b(prog_loop(0x9000), false);
        StopListener own;
        jnext::dbg::ClientInfo ci;
        ci.name = "own";
        ci.kind = jnext::dbg::ClientKind::Test;
        const ClientId oc = b.srv.dbg->attach(ci).value;
        b.srv.dbg->pause(oc);
        b.connect_remote();
        b.disconnect();
        for (int i = 0; i < 4; ++i) b.srv.dbg->pump(PumpBudget{});
        check("RTG-RUN-12", "ending the session releases the pause CMD_INIT made on a running machine, and leaves a pause the "
                            "served jnext's own client made before it",
              paused_in_session && released && b.srv.dbg->state().paused);
    }
    {
        Pair p;
        p.remote->pause(p.ra);
        p.link->mark();
        p.remote->detach(p.ra);
        for (int i = 0; i < 3; ++i) p.tick();
        const bool remote_ran = p.link->count_since(CMD_CONTINUE) == 1 && !p.srv.dbg->state().paused;
        p.ref.dbg->detach(p.rc);
        p.ref_tick();
        check("RTG-RUN-13", "SES-01 over DZRP: the pausing client's detach, the last arming client, sends CMD_CONTINUE and "
                            "the served machine runs, as the reference's detach resumes the reference",
              remote_ran && !p.ref.dbg->state().paused);
    }
    {
        Scripted s;
        const auto sub = [&] {
            jnext::dbg::Subscription j = exec_sub(0x8000);
            j.condition = [](const jnext::dbg::Event&, const Debugger&) { return false; };
            return s.d->subscribe(s.a, j);
        }();
        s.d->run(s.a);
        s.d->pause(s.a);
        s.s.ntf_pause(2, 0x8000, 0xFF);
        s.pump();
        const auto st = s.d->state();
        check("RTG-RUN-14", "a pause() then a breakpoint stop whose condition is false: no second CONTINUE is sent and state() "
                            "is User by the caller",
              sub.status == Result::Ok && s.s.count(CMD_CONTINUE) == 1 && st.paused &&
                  st.pause_reason.kind == PauseReason::Kind::User && st.pause_reason.by == s.a);
    }
    {
        Pair p;
        p.remote->subscribe(p.ra, exec_sub(0x8002));
        p.ref.dbg->subscribe(p.rc, exec_sub(0x8002));
        jnext::dbg::Subscription tr = exec_sub(0x8006);
        tr.transient = true;
        p.remote->subscribe(p.ra, tr);
        p.ref.dbg->subscribe(p.rc, tr);
        const bool stopped = p.remote_run_to_stop() && p.ref_run_to_stop();
        auto transient_left = [](const Debugger& d) {
            for (const auto& si : d.subscriptions(true))
                if (si.transient) return true;
            return false;
        };
        check("RTG-RUN-15", "a transient Execute subscription is dropped at the stop on both; the remote sends its CMD 41 "
                            "then",
              stopped && !transient_left(*p.remote) && !transient_left(*p.ref.dbg) &&
                  p.link->count(CMD_REMOVE_BREAKPOINT) == 1);
    }
    {
        Pair p;
        jnext::dbg::Subscription range = exec_sub(0x8000);
        range.filter.hi = 0x8010;
        jnext::dbg::Subscription space = exec_sub(0x8000);
        space.filter.space = MemSpace::rom(0);
        jnext::dbg::Subscription pages = mem_sub(0x4000, 0x40FF, Access::ReadWrite);
        pages.filter.pages = {1};
        jnext::dbg::Subscription page = exec_sub(0x8000);
        page.filter.page = 0xE0;
        jnext::dbg::Subscription port;
        port.kind = EventKind::Port;
        port.filter.port_mask = 0x00FF;
        p.link->mark();
        const Result got[] = {p.remote->subscribe(p.ra, range).status, p.remote->subscribe(p.ra, space).status,
                              p.remote->subscribe(p.ra, pages).status, p.remote->subscribe(p.ra, page).status,
                              p.remote->subscribe(p.ra, port).status};
        check("RTG-RUN-16", "subscriptions a remote cannot hold are refused with no frame: a range, a ROM space, pages, page "
                            "0xE0 (RefusedUnavailable) and a Port event (Unsupported)",
              got[0] == Result::RefusedUnavailable && got[1] == Result::RefusedUnavailable &&
                  got[2] == Result::RefusedUnavailable && got[3] == Result::RefusedUnavailable &&
                  got[4] == Result::Unsupported && p.link->since() == 0 && p.remote->subscriptions(true).empty());
    }
    {
        // (a) an NTF while paused is ignored
        Scripted a;
        a.s.ntf_pause(2, 0x8000, 0);
        a.pump();
        const bool ignored = a.sl.paused.empty() && a.d->state().pause_reason.kind == PauseReason::Kind::User;
        // (b) a second NTF for one CONTINUE is dropped; (c) reason 9 is an unknown stop
        Scripted b;
        b.d->run(b.a);
        b.pump();
        b.s.ntf_pause(255, 0x1111, 0, "first");
        b.s.ntf_pause(255, 0x2222, 0, "second");
        b.pump();
        const auto sb = b.d->state();
        Scripted c;
        c.d->run(c.a);
        c.s.ntf_pause(9, 0x3333, 0, "odd");
        c.pump();
        const auto sc = c.d->state();
        // (d) bank 0xFF is "page unknown": it matches a page-any breakpoint and not a page-qualified one
        Scripted d;
        const auto any = d.d->subscribe(d.a, exec_sub(0x8000));
        jnext::dbg::Subscription q = exec_sub(0x8000);
        q.filter.page = 3;
        d.d->subscribe(d.a, q);
        d.d->run(d.a);
        d.pump();
        d.s.ntf_pause(2, 0x8000, 0xFF);
        d.pump();
        check("RTG-RUN-17", "hostile notifications: one while paused is ignored; the second of two for one CONTINUE is "
                            "dropped; reason 9 is User with no owner and 'stop reason 9'; bank 0xFF matches a page-any "
                            "breakpoint and not a page-qualified one",
              ignored && sb.pause_reason.text == "first" && b.sl.paused.size() == 1 &&
                  sc.pause_reason.kind == PauseReason::Kind::User &&
                  sc.pause_reason.text.find("stop reason 9") != std::string::npos && d.sl.paused.size() == 1 &&
                  d.sl.paused[0].matched.size() == 1 && d.sl.paused[0].matched[0].event_id == any.value);
    }
    {
        Scripted s([](Script& sc) { sc.bp_id_override = 0; });
        const auto zero = s.d->subscribe(s.a, exec_sub(0x8000));
        Scripted t([](Script& sc) { sc.bp_id_override = 7; });
        const auto one = t.d->subscribe(t.a, exec_sub(0x8000));
        const auto two = t.d->subscribe(t.a, exec_sub(0x8001));
        check("RTG-RUN-18", "a breakpoint id of 0 refuses the subscribe and leaves the table; the same id for two addresses "
                            "is a protocol error that loses the target",
              zero.status == Result::RefusedUnavailable && s.d->subscriptions(true).empty() && s.tgt->connected() &&
                  one.status == Result::Ok && two.status == Result::Unsupported && !t.tgt->connected());
    }
    {
        Scripted s;
        const Result r = s.d->pause(s.a);
        check("RTG-RUN-19", "pause() while the client believes the target paused still sends CMD_PAUSE",
              r == Result::Ok && s.s.count(CMD_PAUSE) == 1);
    }
    {
        Scripted s;
        s.d->run(s.a);
        const Command* c = nullptr;
        for (const auto& k : s.s.cmds)
            if (k.id == CMD_CONTINUE) c = &k;
        check("RTG-RUN-20", "CMD_CONTINUE is sent with eleven payload bytes (DeZog's and dezogif_ng's length), all zero: no "
                            "temporary breakpoint and no alternate command",
              c && c->payload == Bytes(11, 0));
    }
}

static void run_rows_d() {
    {
        // A line read while the target runs, between two pumps, must not survive into the stop that follows.
        Pair p;
        p.remote->registers();
        p.remote->subscribe(p.ra, exec_sub(0x8006));
        p.remote->run(p.ra);
        uint8_t before[1], after[1];
        p.remote->peek(MemSpace::cpu(), 0x9000, 1, before);   // cached while running
        p.srv.emu.run_frame();                                 // the loop writes 0x9000 and stops at 0x8006
        p.srv.dbg->pump(PumpBudget{});
        p.remote->pump(PumpBudget{});
        const bool stopped = p.remote->state().paused;
        p.remote->peek(MemSpace::cpu(), 0x9000, 1, after);
        check("RTG-RUN-22", "a line cached while running is not served after the stop: the read after a breakpoint stop "
                            "shows what the served machine holds",
              stopped && after[0] == p.srv.emu.mmu().peek(0x9000) && after[0] != before[0]);
    }
    {
        // The served jnext's own client resumed the machine behind the remote's back; the remote's pause() stops it and the
        // NTF_PAUSE it owes must refresh the remote's picture.
        Pair p;
        jnext::dbg::ClientInfo ci;
        ci.name = "own";
        ci.kind = jnext::dbg::ClientKind::Test;
        const ClientId oc = p.srv.dbg->attach(ci).value;
        p.remote->registers();
        uint8_t stale[1];
        p.remote->peek(MemSpace::cpu(), 0x9000, 1, stale);   // cached before the machine moves
        p.srv.dbg->run(oc);
        for (int i = 0; i < 3; ++i) p.srv.emu.run_frame();
        p.remote->pause(p.ra);
        for (int i = 0; i < 4; ++i) p.tick();
        uint8_t now[1];
        p.remote->peek(MemSpace::cpu(), 0x9000, 1, now);
        check("RTG-RUN-23", "pause() on a target believed paused that the served side resumed: the NTF_PAUSE it owes is taken "
                            "and the registers and memory then equal the served machine's",
              p.srv.dbg->state().paused && regs_equal(p.remote->registers(), p.srv.dbg->registers()) &&
                  now[0] == p.srv.emu.mmu().peek(0x9000) && now[0] != stale[0]);
    }
    {
        // A fast remote: the next hit's NTF_PAUSE is on the heels of the CONTINUE's ack, so the client routes it while the
        // facade still waits for the ack, before the facade has taken the stop. The facade must not report that stop as
        // a pause (its verdict, a false condition resuming at once, is still to come): no Paused for the auto-continued hit.
        Scripted s([](Script& sc) {
            sc.custom = [](Script& me, const Command& c) {
                if (c.id != CMD_CONTINUE) return false;
                me.reply(c.seq);
                me.ntf_pause(2, 0x8005, 0xFF);
                return true;
            };
        });
        int evals = 0;
        jnext::dbg::Subscription j = exec_sub(0x8005);
        j.condition = [&evals](const jnext::dbg::Event&, const Debugger&) { return ++evals >= 2; };
        s.d->subscribe(s.a, j);
        s.d->run(s.a);
        const bool running_before_pump = !s.d->state().paused;   // the NTF is routed but not taken
        s.pump();                                                // hit 1: false, resumed at once; hit 2's NTF is queued behind it
        const std::size_t after_first = s.sl.paused.size();
        const bool running_after_first = !s.d->state().paused;
        s.pump();                                                // hit 2: true
        check("RTG-RUN-24", "a stop whose NTF_PAUSE the client routed during the CONTINUE's ack is not a pause until the "
                            "facade has taken it: no Paused for a hit whose condition resumes it, one Paused (Breakpoint) for the hit that stops",
              running_before_pump && after_first == 0 && running_after_first && s.sl.paused.size() == 1 &&
                  s.sl.paused.back().reason.kind == PauseReason::Kind::Breakpoint && evals == 2 && s.s.count(CMD_CONTINUE) == 2,
              "before " + std::to_string(running_before_pump) + " first " + std::to_string(after_first) + " running " +
                  std::to_string(running_after_first) + " paused " + std::to_string(s.sl.paused.size()) + " evals " +
                  std::to_string(evals) + " continues " + std::to_string(s.s.count(CMD_CONTINUE)));
    }
    {
        // A `once` breakpoint is spent at its first accepted hit and then removed from the REMOTE too: a spent entry that
        // stayed there would cost a stop and a round trip at every later pass.
        Pair p;
        jnext::dbg::Subscription j = exec_sub(0x8006);
        j.once = true;
        p.link->mark();
        p.remote->subscribe(p.ra, j);
        const bool stopped = p.remote_run_to_stop();
        for (int i = 0; i < 3; ++i) p.tick();
        check("RTG-RUN-25", "a once breakpoint that hit: the remote is told to remove it (one CMD_REMOVE_BREAKPOINT after its one CMD_ADD_BREAKPOINT)",
              stopped && p.link->count_since(CMD_ADD_BREAKPOINT) == 1 && p.link->count_since(CMD_REMOVE_BREAKPOINT) == 1,
              "stopped " + std::to_string(stopped) + " adds " + std::to_string(p.link->count_since(CMD_ADD_BREAKPOINT)) + " removes " +
                  std::to_string(p.link->count_since(CMD_REMOVE_BREAKPOINT)));
    }
    {
        // REVIEW: a spent once breakpoint that its client re-enables stays spent (event_table.h once_fired): the
        // remote must not be told to add it again.
        Pair p;
        jnext::dbg::Subscription j = exec_sub(0x8006);
        j.once = true;
        const auto e = p.remote->subscribe(p.ra, j);
        const bool stopped = p.remote_run_to_stop();
        for (int i = 0; i < 3; ++i) p.tick();
        p.link->mark();
        const auto r = p.remote->set_enabled(p.ra, e.value, true);
        for (int i = 0; i < 3; ++i) p.tick();
        check("RTG-RUN-26", "a spent once breakpoint re-enabled by its client is not added to the remote again",
              stopped && r == Result::Ok && p.link->count_since(CMD_ADD_BREAKPOINT) == 0,
              "stopped " + std::to_string(stopped) + " r " + std::to_string(static_cast<int>(r)) + " adds " +
                  std::to_string(p.link->count_since(CMD_ADD_BREAKPOINT)));
    }
}

static void run_rows_c() {
    // The target's own stop mapping, below the facade: what each NTF_PAUSE becomes, and which page it names.
    Scripted s;
    jnext::dbg::TargetStop t;
    bool all = true;
    std::string why;
    auto stop = [&](std::uint8_t reason, std::uint16_t addr, std::uint8_t bank1, const char* text) {
        s.tgt->client().poll(0);   // nothing owed yet: a CONTINUE makes the stop expected
        s.tgt->resume(jnext::dbg::Temporaries{});
        s.s.ntf_pause(reason, addr, bank1, text);
        s.s.service();
        s.tgt->service_once(0);
        return s.tgt->take_stop(t);
    };
    struct Case {
        std::uint8_t reason;
        std::uint16_t addr;
        std::uint8_t bank1;
        const char* text;
        jnext::dbg::TargetStop::Why want;
        std::uint16_t page;
        const char* want_text;
    };
    using W = jnext::dbg::TargetStop::Why;
    const Case cases[] = {
        {1, 0x8000, 0, "", W::Manual, jnext::dbg::PAGE_ANY, ""},
        {2, 0x8001, 5, "", W::Breakpoint, 4, ""},            // bank+1 5 is page 4
        {2, 0x8002, 0xFF, "", W::Breakpoint, jnext::dbg::PAGE_ANY, ""},   // ROM in slot 0: no page
        {2, 0x8003, 0, "", W::Breakpoint, jnext::dbg::PAGE_ANY, ""},      // ROM in the other slots
        {2, 0x8004, 225, "", W::Breakpoint, jnext::dbg::PAGE_ANY, ""},    // no such page: not page 224
        {3, 0x9000, 225 - 1, "", W::WatchRead, 223, ""},
        {4, 0x9001, 1, "", W::WatchWrite, 0, ""},
        {255, 0x8005, 0, "other", W::Other, jnext::dbg::PAGE_ANY, "other"},
        {9, 0x8006, 0, "odd", W::Other, jnext::dbg::PAGE_ANY, "stop reason 9: odd"},
        {0, 0x8007, 0, "", W::Temporary, jnext::dbg::PAGE_ANY, ""},     // a temporary of the last CONTINUE
        {7, 0x8008, 0, "", W::Other, jnext::dbg::PAGE_ANY, "stop reason 7"},
    };
    int n = 0;
    for (const Case& c : cases) {
        ++n;
        const bool got = stop(c.reason, c.addr, c.bank1, c.text);
        if (!got || t.why != c.want || t.addr != c.addr || t.page != c.page || t.text != c.want_text) {
            all = false;
            why = "case " + std::to_string(n);
            break;
        }
    }
    check("RTG-RUN-21", "an NTF_PAUSE becomes a TargetStop: reasons 1 to 4 and 255 by name, 0 a Temporary, any other reason "
                        "an Other stop saying so, and bank+1 names a RAM page only in 1..224 (0 and 0xFF are ROM, "
                        "225 and up no page)",
          all, why);
}

// ==============================================================================================
// RTG-WP - watchpoints (R2.3)
// ==============================================================================================

static bool watch_stop(Pair& p, const jnext::dbg::Subscription& s, jnext::dbg::EventId* rid, jnext::dbg::EventId* fid) {
    const auto a = p.remote->subscribe(p.ra, s);
    const auto b = p.ref.dbg->subscribe(p.rc, s);
    *rid = a.value;
    *fid = b.value;
    return a.status == Result::Ok && b.status == Result::Ok && p.remote_run_to_stop() && p.ref_run_to_stop();
}

static void wp_rows() {
    {
        Pair p;
        jnext::dbg::EventId a = 0, b = 0;
        const bool stopped = watch_stop(p, mem_sub(0x9000, 0x9000, Access::Write), &a, &b);
        const auto st = p.remote->state();
        const auto rs = p.ref.dbg->state();
        check("RTG-WP-01", "a write watch stops both: Watch{id, 0x9000, Write} and equal registers",
              stopped && st.pause_reason.kind == PauseReason::Kind::Watch && st.pause_reason.id == a &&
                  st.pause_reason.addr == 0x9000 && st.pause_reason.access == Access::Write &&
                  rs.pause_reason.kind == PauseReason::Kind::Watch && rs.pause_reason.access == Access::Write &&
                  regs_equal(p.remote->registers(), p.ref.dbg->registers()));
    }
    {
        Pair p;
        jnext::dbg::EventId a = 0, b = 0;
        const bool stopped = watch_stop(p, mem_sub(0x9000, 0x9000, Access::Read), &a, &b);
        const auto st = p.remote->state();
        const auto rs = p.ref.dbg->state();
        check("RTG-WP-02", "a read watch stops both: Watch{id, 0x9000, Read} and equal registers",
              stopped && st.pause_reason.kind == PauseReason::Kind::Watch && st.pause_reason.access == Access::Read &&
                  st.pause_reason.addr == 0x9000 && rs.pause_reason.access == Access::Read &&
                  regs_equal(p.remote->registers(), p.ref.dbg->registers()));
    }
    {
        Pair p;
        jnext::dbg::EventId a = 0, b = 0;
        const bool first = watch_stop(p, mem_sub(0x9000, 0x9000, Access::ReadWrite), &a, &b);
        const bool w1 = p.remote->state().pause_reason.access == Access::Write &&
                        p.ref.dbg->state().pause_reason.access == Access::Write;
        const bool second = p.remote_run_to_stop() && p.ref_run_to_stop();
        const bool r2 = p.remote->state().pause_reason.access == Access::Read &&
                        p.ref.dbg->state().pause_reason.access == Access::Read;
        check("RTG-WP-03", "a read-write watch catches the write and then the read of one pass on both",
              first && w1 && second && r2 && regs_equal(p.remote->registers(), p.ref.dbg->registers()));
    }
    {
        Pair hi(prog_loop(0x9010));
        jnext::dbg::EventId a = 0, b = 0;
        const bool at_hi = watch_stop(hi, mem_sub(0x9000, 0x9010, Access::Write), &a, &b) &&
                           hi.remote->state().pause_reason.addr == 0x9010 && hi.ref.dbg->state().pause_reason.addr == 0x9010;
        Pair past(prog_loop(0x9010));
        past.remote->subscribe(past.ra, mem_sub(0x9000, 0x900F, Access::Write));
        past.ref.dbg->subscribe(past.rc, mem_sub(0x9000, 0x900F, Access::Write));
        check("RTG-WP-04", "a watch range is inclusive: an access at hi stops both, one at hi + 1 stops neither",
              at_hi && past.both_run_quiet(8));
    }
    {
        Pair p;
        const uint16_t pg = static_cast<uint16_t>(p.slot_page(4));   // 0x9000 is in slot 4
        jnext::dbg::Subscription wrong = mem_sub(0x9000, 0x9000, Access::Write);
        wrong.filter.page = static_cast<uint16_t>(pg + 1);
        p.remote->subscribe(p.ra, wrong);
        p.ref.dbg->subscribe(p.rc, wrong);
        const bool silent = p.both_run_quiet(6) && p.link->count(CMD_CONTINUE) == 1;
        jnext::dbg::Subscription right = mem_sub(0x9000, 0x9000, Access::Write);
        right.filter.page = pg;
        const auto rid = p.remote->subscribe(p.ra, right);
        const auto fid = p.ref.dbg->subscribe(p.rc, right);
        bool stopped = false;
        for (int i = 0; i < 400 && !stopped; ++i) {
            p.tick();
            p.ref_tick();
            stopped = p.remote->state().paused && p.ref.dbg->state().paused;
        }
        check("RTG-WP-05", "a page-qualified watch: the wrong page is silent on both, the right page stops both and it is "
                           "the right subscription that the stop names",
              silent && stopped && p.remote->state().pause_reason.kind == PauseReason::Kind::Watch &&
                  p.ref.dbg->state().pause_reason.kind == PauseReason::Kind::Watch &&
                  p.remote->state().pause_reason.id == rid.value && p.ref.dbg->state().pause_reason.id == fid.value);
    }
    {
        Pair p;
        const auto a = p.remote->subscribe(p.ra, mem_sub(0x9000, 0x900F, Access::ReadWrite));
        const auto b = p.remote->subscribe(p.ra, mem_sub(0x9000, 0x900F, Access::ReadWrite));
        const int adds = p.link->count(CMD_ADD_WATCHPOINT);
        const std::optional<Bytes> add_frame = p.link->last_payload(CMD_ADD_WATCHPOINT);
        const Bytes add_payload = add_frame.value_or(Bytes());
        p.remote->unsubscribe(p.ra, a.value);
        const int mid = p.link->count(CMD_REMOVE_WATCHPOINT);
        p.remote->unsubscribe(p.ra, b.value);
        const std::optional<Bytes> rm = p.link->last_payload(CMD_REMOVE_WATCHPOINT);
        const bool quiet = [&] {
            p.remote->run(p.ra);
            for (int i = 0; i < 8; ++i) p.tick();
            return !p.remote->state().paused;
        }();
        const int rm43 = p.link->count(CMD_REMOVE_WATCHPOINT);
        const auto hex = [](const Bytes& b) {
            std::string r;
            char t[4];
            for (const auto v : b) {
                std::snprintf(t, sizeof t, "%02x ", v);
                r += t;
            }
            return r.empty() ? r : r.substr(0, r.size() - 1);
        };
        const std::string wp06 = "adds=" + std::to_string(adds) + " mid=" + std::to_string(mid) +
                                 " rm43=" + std::to_string(rm43) + " rm=" + (rm ? hex(*rm) : std::string("none")) +
                                 " add=" + hex(add_payload) + " quiet=" + std::to_string(quiet ? 1 : 0);
        check("RTG-WP-06", "removal: two identical subscriptions share one CMD 42; the last removal sends one CMD 43 carrying "
                           "the add's exact tuple; no stop follows",
              adds == 1 && mid == 0 && rm43 == 1 && rm && *rm == add_payload &&
                  add_payload == Bytes({0x00, 0x90, 0x00, 0x10, 0x00, 0x03}) && quiet,
              wp06);
    }
    {
        Pair p;
        const auto w = p.remote->subscribe(p.ra, mem_sub(0x0000, 0xFFFF, Access::Write));
        std::vector<Bytes> adds;
        for (const auto& f : p.link->frames)
            if (f.first == CMD_ADD_WATCHPOINT) adds.push_back(f.second);
        const bool two = adds.size() == 2 && adds[0] == Bytes({0x00, 0x00, 0x00, 0x00, 0x80, 0x02}) &&
                         adds[1] == Bytes({0x00, 0x80, 0x00, 0x00, 0x80, 0x02});
        const bool stopped = p.remote_run_to_stop() && p.remote->state().pause_reason.kind == PauseReason::Kind::Watch;
        p.remote->unsubscribe(p.ra, w.value);
        check("RTG-WP-07", "a full-range watch is two CMD 42 (0-0x7FFF and 0x8000-0xFFFF), a write stops the remote, and "
                           "removing it sends two CMD 43",
              w.status == Result::Ok && two && stopped && p.link->count(CMD_REMOVE_WATCHPOINT) == 2);
    }
    {
        Pair p;
        jnext::dbg::Subscription s = mem_sub(0x9000, 0x9000, Access::Write);
        s.once      = true;
        s.condition = [](const jnext::dbg::Event&, const Debugger& d) { return a_reg(d) == 5; };
        p.remote->subscribe(p.ra, s);
        p.ref.dbg->subscribe(p.rc, s);
        const bool stopped = p.remote_run_to_stop() && p.ref_run_to_stop();
        check("RTG-WP-08", "a watch whose condition is false continues; the true hit stops both with equal registers and, "
                           "being once, the remote's watch is removed (CMD 43)",
              stopped && a_reg(*p.remote) == 5 && a_reg(*p.ref.dbg) == 5 && p.link->count(CMD_CONTINUE) == 5 &&
                  p.link->count(CMD_REMOVE_WATCHPOINT) == 1 &&
                  regs_equal(p.remote->registers(), p.ref.dbg->registers()));
    }
}

// ==============================================================================================
// RTG-DZG / RTG-SMB - the dezogif_ng profile and its simple-mode breakpoints (GH #522, R4.1, R4.2)
// ==============================================================================================
//
// ORACLE. The dezogif_ng stub's source (~/src/spectrum/dezogif_ng @ eb58524) as `FakeDezogif`
// models it fact by fact (test/remote/fake_dezogif.h lists them), and DeZog's `dzrpsimplemode.ts` where
// a row names it. The fake runs a REAL program on a real jnext machine, so "the byte the program sees"
// is the machine's, not a script's.

using jnext::remote::test::FakeDezogif;
using jnext::dbg::TargetStop;
using jnext::dbg::PAGE_ANY;

/// A target over a FakeDezogif; the facade exists too (rows that need its semantics use it).
struct Dz {
    FakeDezogif                 f;
    CountingLink*               link = nullptr;
    CountingLink*               link2 = nullptr;   ///< the link of a later session to the same stub
    std::unique_ptr<DzrpTarget> tgt;
    std::unique_ptr<Debugger>   d;
    StopListener                sl;
    ClientId                    a = 0;
    bool                        up = false;

    explicit Dz(const Bytes& code = prog_loop(0x9000), bool prepare = true,
                const std::function<void(FakeDezogif&)>& tweak = nullptr)
        : f(code) {
        if (tweak) tweak(f);
        auto cl_link = std::make_unique<CountingLink>(std::make_unique<MemoryLink>(f.lsn, LinkKind::Tcp));
        link         = cl_link.get();
        auto cl      = std::make_unique<DzrpClient>(std::move(cl_link), cfg());
        cl->set_wait_hook([this] { f.service(); });
        cl->start();
        for (int i = 0; i < 200; ++i) {
            cl->step();
            f.service();
            if (cl->state() == SessionState::Ready || cl->state() == SessionState::Failed) break;
        }
        up = cl->state() == SessionState::Ready;
        if (!up) return;
        tgt = std::make_unique<DzrpTarget>(std::move(cl));
        d   = std::make_unique<Debugger>(*tgt);
        d->add_service(*tgt);
        jnext::dbg::ClientInfo ci;
        ci.name = "dz";
        ci.kind = jnext::dbg::ClientKind::Test;
        a       = d->attach(ci).value;
        d->set_listener(a, &sl);
        d->pump(PumpBudget{});
        if (prepare) upload();
        link->mark();
    }
    ~Dz() {
        d.reset();
        tgt.reset();
    }
    /// What an uploader writes (R1.2): SP, PC, and slots 1-7 (the ones CMD_INIT rewrote).
    void upload() {
        tgt->set_register(RegId::SP, 0xFF00);
        tgt->set_register(RegId::PC, 0x8000);
        const std::uint8_t pg[8] = {0xFF, 0xFF, 10, 11, 4, 5, 0, 1};
        for (int s = 1; s < 8; ++s) tgt->set_mmu_slot(s, pg[s]);
    }
    void pump() {
        f.service();
        d->pump(PumpBudget{});
    }
    bool run_to_stop(int max = 400) {
        d->run(a);
        for (int i = 0; i < max; ++i) {
            pump();
            if (d->state().paused) return true;
        }
        return false;
    }
    /// Drive the TARGET (no facade pump) until it reports a stop.
    bool next_stop(TargetStop& ts, int max = 600) {
        for (int i = 0; i < max; ++i) {
            f.service();
            tgt->service_once(0);
            if (tgt->take_stop(ts)) return true;
        }
        return false;
    }
    std::vector<int> ids_since() const {
        std::vector<int> v;
        for (std::size_t i = link->mark_at; i < link->frames.size(); ++i) v.push_back(link->frames[i].first);
        return v;
    }
};

using Triples = std::vector<std::pair<std::uint16_t, std::uint8_t>>;
static Triples triples_of(const std::optional<Bytes>& p) {
    Triples t;
    if (p)
        for (std::size_t i = 0; i + 2 < p->size(); i += 3)
            t.push_back({static_cast<std::uint16_t>((*p)[i] | ((*p)[i + 1] << 8)), (*p)[i + 2]});
    return t;
}
static bool has_triple(const Triples& t, std::uint16_t a, std::uint8_t b) {
    return std::find(t.begin(), t.end(), std::make_pair(a, b)) != t.end();
}
/// The (addr, bank+1) pairs of the FIRST CMD 13 sent from frame `from` on (a step-off's own list: the
/// stop it ends is serviced before resume() returns, and the re-arming 13 follows it).
static Triples all_13_early(const CountingLink& l, std::size_t from) {
    for (std::size_t i = from; i < l.frames.size(); ++i)
        if (l.frames[i].first == CMD_SET_BREAKPOINTS) return triples_of(std::optional<Bytes>(l.frames[i].second));
    return {};
}
/// The (addr, bank+1) pairs of a CMD 14 payload (4-byte entries) and, in the same order, its values.
static Triples quads_of(const std::optional<Bytes>& p, std::vector<std::uint8_t>* values = nullptr) {
    Triples t;
    if (p)
        for (std::size_t i = 0; i + 3 < p->size(); i += 4) {
            t.push_back({static_cast<std::uint16_t>((*p)[i] | ((*p)[i + 1] << 8)), (*p)[i + 2]});
            if (values) values->push_back((*p)[i + 3]);
        }
    return t;
}
static jnext::dbg::Subscription exec_sub_page(uint16_t addr, uint16_t page) {
    jnext::dbg::Subscription s = exec_sub(addr);
    s.filter.page              = page;
    return s;
}

static const jnext::dbg::CapabilitySet kDzCaps = [] {
    jnext::dbg::CapabilitySet c;
    for (Capability x : {Capability::Pause, Capability::ExecuteBreakpoints, Capability::RegisterWrite, Capability::Memory,
                         Capability::MmuSlots, Capability::NextRegs, Capability::Ports, Capability::SpritePaletteClip})
        c.set(x);
    return c;
}();

// 8000: JP 0x8010 (to a program's own RST 0 at 0x8010)
static Bytes prog_jp(std::uint16_t to) { return {0xC3, static_cast<std::uint8_t>(to), static_cast<std::uint8_t>(to >> 8)}; }

static std::string ids_str(const std::vector<int>& v);

static void dzg_rows() {
    const std::string kNone = "no program loaded: upload one";
    {
        Dz z(prog_loop(0x9000), false);
        const auto caps = z.d->capabilities();
        const auto v    = z.d->register_validity();
        check("RTG-DZG-01", "fresh connect to dezogif_ng: the capability set is exactly Pause, ExecuteBreakpoints, "
                            "RegisterWrite, Memory, MmuSlots, NextRegs, Ports and SpritePaletteClip; Run and the step "
                            "capabilities say no program is loaded; the five fixed reasons read as written; validity "
                            "lacks Core and IM",
              z.up && caps == kDzCaps && z.d->why_unavailable(Capability::Run) == kNone &&
                  z.d->why_unavailable(Capability::InstructionStep) == kNone &&
                  z.d->why_unavailable(Capability::RunToCursor) == kNone &&
                  z.d->why_unavailable(Capability::Watchpoints) == "dezogif_ng has no watchpoints" &&
                  z.d->why_unavailable(Capability::CommandsWhileRunning) ==
                      "dezogif_ng takes nothing but CMD_PAUSE while the program runs" &&
                  z.d->why_unavailable(Capability::MemoryWhileRunning) ==
                      "the stub is not executing while the program runs: reads show the last stop" &&
                  z.d->why_unavailable(Capability::PhysicalMemory) == "page and ROM views are not available on dezogif_ng" &&
                  z.d->why_unavailable(Capability::SpriteData) == "the Next cannot read sprite attributes or patterns back" &&
                  !v.valid(RegisterValidity::Field::Core) && !v.valid(RegisterValidity::Field::IM));
    }
    {
        Dz z(prog_loop(0x9000), false);
        z.tgt->set_register(RegId::SP, 0xFF00);
        z.tgt->set_register(RegId::PC, 0x8000);
        const bool after_regs = !z.d->capabilities().has(Capability::Run);
        const std::uint8_t pg[8] = {0xFF, 0xFF, 10, 11, 4, 5, 0, 1};
        for (int s = 1; s <= 6; ++s) z.tgt->set_mmu_slot(s, pg[s]);
        const bool after_six = !z.d->capabilities().has(Capability::Run);
        z.tgt->set_mmu_slot(7, 1);
        const auto v = z.d->register_validity();
        check("RTG-DZG-02", "the no-debuggee state clears only when SP, PC and slots 1-7 were all written since CMD_INIT: Run "
                            "is absent after SP+PC and after slots 1-6, present after slot 7 together with the step "
                            "and run-to-cursor capabilities (no reason left for any of them); validity then has Core and still "
                            "not IM",
              after_regs && after_six && z.d->capabilities().has(Capability::Run) &&
                  z.d->capabilities().has(Capability::InstructionStep) &&
                  z.d->capabilities().has(Capability::RunToCursor) &&
                  z.d->why_unavailable(Capability::InstructionStep).empty() &&
                  z.d->why_unavailable(Capability::RunToCursor).empty() &&
                  v.valid(RegisterValidity::Field::Core) && !v.valid(RegisterValidity::Field::IM));
    }
    {
        Dz z(prog_loop(0x9000), false);
        const Result r1 = z.d->run(z.a);
        const Result r2 = z.tgt->resume(jnext::dbg::Temporaries{});
        z.f.service();
        check("RTG-DZG-03", "no debuggee: run() and the target's resume() are Unsupported and the stub never receives CMD 6",
              r1 == Result::Unsupported && r2 == Result::Unsupported && z.f.count(CMD_CONTINUE) == 0 &&
                  z.link->count(CMD_CONTINUE) == 0);
    }
    {
        Dz z(prog_loop(0x9000), false, [](FakeDezogif& f) { f.scramble_slots(); });   // CMD_INIT must put them back
        const auto sl = z.d->mmu_slots();
        const std::uint8_t want[8] = {0xFF, 0xFF, 0x0A, 0x0B, 0x04, 0x05, 0x00, 0x01};
        bool slots = true;
        for (int i = 0; i < 8; ++i) slots = slots && sl[static_cast<std::size_t>(i)].nr_page == want[i];
        bool nr_ok = true;
        for (int r = 0x50; r <= 0x57; ++r) nr_ok = nr_ok && z.d->nextreg_peek(static_cast<uint8_t>(r)) == want[r - 0x50];
        const std::uint8_t id = z.d->nextreg_peek(0x00);
        bool wire_mmu = false;
        for (const auto& c : z.f.cmds)
            if (c.id == CMD_GET_TBBLUE_REG && !c.payload.empty() && c.payload[0] >= 0x50 && c.payload[0] <= 0x57) wire_mmu = true;
        check("RTG-DZG-04", "mmu_slots() after connect is FF FF 0A 0B 04 05 00 01; NR 0x50-0x57 answer from that table (0x57 is "
                            "0x01 though the stub's wire says 0x5E) and none of them reaches the wire; NR 0x00 comes from "
                            "the wire",
              slots && nr_ok && !wire_mmu && z.d->nextreg_peek(0x57) == 0x01 && z.f.dbg().nextreg_peek(0x57) != 0x5E &&
                  id == z.f.dbg().nextreg_peek(0x00) && z.f.count(CMD_GET_TBBLUE_REG) >= 16);
    }
    {
        Dz z(prog_loop(0x9000), false);
        z.link->mark();
        const Result a0 = z.tgt->set_mmu_slot(0, 0x20), a1 = z.tgt->set_mmu_slot(3, 91), a2 = z.tgt->set_mmu_slot(3, 92),
                     a3 = z.tgt->set_mmu_slot(3, 93), a4 = z.tgt->set_mmu_slot(3, 94), a5 = z.tgt->set_mmu_slot(2, 0xFF),
                     a6 = z.tgt->set_mmu_slot(2, 224);
        const bool none_sent = z.link->since() == 0;
        const Result ok0 = z.tgt->set_mmu_slot(0, 0xFF);
        const bool still_none = z.link->since() == 0;
        const Result b1 = z.tgt->set_mmu_slot(3, 90), b2 = z.tgt->set_mmu_slot(3, 95), b3 = z.tgt->set_mmu_slot(1, 0xFF);
        check("RTG-DZG-05", "set_mmu_slot: slot 0 with RAM, pages 91-94, ROM in slot 2 and pages above 223 are "
                            "RefusedUnavailable with nothing sent; slot 0 = ROM is Ok with nothing sent; pages 90 and 95 and "
                            "ROM in slot 1 are Ok and sent",
              a0 == Result::RefusedUnavailable && a1 == a0 && a2 == a0 && a3 == a0 && a4 == a0 && a5 == a0 && a6 == a0 &&
                  none_sent && ok0 == Result::Ok && still_none && b1 == Result::Ok && b2 == Result::Ok && b3 == Result::Ok &&
                  z.link->count_since(CMD_SET_SLOT) == 3);
    }
    {
        Dz z;
        z.link->mark();
        const auto sp = z.tgt->sprites();
        const auto sa = z.tgt->sprite_attr_raw(0);
        const auto pr = z.tgt->pattern_ram();
        const auto pal = z.tgt->sprite_palette_rgb333(0, 3);
        const auto clip = z.tgt->sprite_clip();
        (void)clip;
        z.f.service();
        check("RTG-DZG-06", "SpriteData is absent: sprites(), sprite_attr_raw() and pattern_ram() answer their empty values and "
                            "CMD 18 and 19 are never sent; the sprite palette and clip window are served (CMD 16, 17)",
              !z.d->capabilities().has(Capability::SpriteData) && sp.empty() && !sa && pr.size == 0 && pal &&
                  z.f.count(CMD_GET_SPRITES) == 0 && z.f.count(CMD_GET_SPRITE_PATTERNS) == 0 &&
                  z.f.count(CMD_GET_SPRITES_PALETTE) == 1 && z.f.count(CMD_GET_SPRITES_CLIP_WINDOW_AND_CONTROL) == 1);
    }
    {
        LogTap log;
        Dz z;
        uint8_t before[16];
        z.tgt->read(MemSpace::cpu(), 0x8000, 16, before);   // cached at the stop
        const Z80Registers r0 = z.tgt->registers();
        const auto sl0        = z.tgt->mmu_slots();
        const uint8_t nr0     = z.tgt->nextreg_read(0x00);
        z.f.steps             = 0;
        z.tgt->resume(jnext::dbg::Temporaries{});
        z.link->mark();
        bool same = true, refused = true, wr = true;
        for (int i = 0; i < 50; ++i) {
            z.pump();
            uint8_t b[16];
            const auto rd = z.tgt->read(MemSpace::cpu(), 0x8000, 16, b);
            same = same && rd.status == Result::Ok && std::memcmp(b, before, 16) == 0 &&
                   regs_equal(z.tgt->registers(), r0) && z.tgt->mmu_slots()[4].nr_page == sl0[4].nr_page &&
                   z.tgt->nextreg_read(0x00) == nr0;
            uint8_t u[4];
            refused = refused && z.tgt->read(MemSpace::cpu(), 0x4000, 4, u).status == Result::RefusedRunning;
            uint8_t w = 1;
            wr = wr && z.tgt->write(MemSpace::cpu(), 0x9000, 1, &w).status == Result::RefusedRunning &&
                 z.tgt->set_register(RegId::BC, 1) == Result::RefusedRunning;
            // reads that have to ask the stub (an uncached NextREG line, the clip window): never sent
            refused = refused && z.tgt->nextreg_read(0x20) == 0 && z.tgt->sprite_clip().x2 == jnext::dbg::ClipWindow{}.x2;
        }
        check("RTG-DZG-07", "while the program runs: registers, a line cached at the stop, the slots and a NextREG line give the "
                            "stop's values; an uncached read and every write answer RefusedRunning; nothing is sent and no "
                            "'refused to send' line is logged over 50 pumps",
              same && refused && wr && z.link->since() == 0 && log.count("refused to send") == 0 && z.f.running);
    }
    {
        Dz z;
        z.f.steps = 0;
        z.d->run(z.a);
        for (int i = 0; i < 3; ++i) z.pump();
        z.link->mark();
        z.d->pause(z.a);
        for (int i = 0; i < 6; ++i) z.pump();
        const auto ids = z.ids_since();
        const auto st  = z.d->state();
        check("RTG-DZG-09", "Pause with the stub's async break on: the wire is CMD 7 then the stop's CMD 3; the facade is paused "
                            "with reason User, one Paused reaches the listener and the session stays Ready",
              !z.f.running && ids == std::vector<int>({CMD_PAUSE, CMD_GET_REGISTERS}) && st.paused &&
                  st.pause_reason.kind == PauseReason::Kind::User && z.sl.paused.size() == 1 && z.tgt->connected());
    }
    {
        LogTap log;
        Dz z(prog_loop(0x9000), true, [](FakeDezogif& f) { f.async_break = false; f.steps = 0; });
        z.d->run(z.a);
        for (int i = 0; i < 3; ++i) z.pump();
        z.link->mark();
        z.d->pause(z.a);
        for (int i = 0; i < 2600; ++i) z.pump();
        const int one = z.link->count_since(CMD_PAUSE);
        const bool ready = z.tgt->connected() && z.tgt->client().state() == SessionState::Ready;
        const int warns  = log.count("NMI button");
        z.d->pause(z.a);
        z.tgt->pause();
        const int still_one = z.link->count_since(CMD_PAUSE);
        z.f.press_nmi();
        for (int i = 0; i < 40; ++i) z.pump();
        const Z80Registers r = z.d->registers();
        check("RTG-DZG-10", "Pause with the break off: CMD 7 once; after 3x the response timeout the session is Ready and one "
                            "warning names the NMI button; a second pause() sends nothing; pressing the button stops the "
                            "program (User), the unanswered CMD 7 does not block and the next read answers",
              one == 1 && ready && warns == 1 && still_one == 1 && z.tgt->connected() && !z.f.running &&
                  r.PC == z.f.dbg().registers().PC && z.link->count_since(CMD_GET_REGISTERS) >= 1 &&
                  z.d->state().pause_reason.kind == PauseReason::Kind::User);
    }
    {
        Dz z;
        z.link->mark();
        const Result r = z.tgt->pause();
        check("RTG-DZG-11", "pause() on a stopped target is Ok and sends no frame", r == Result::Ok && z.link->since() == 0);
    }
    {
        Dz z;
        z.link->mark();
        const Result im = z.tgt->set_register(RegId::IM, 2);
        const bool sent = z.link->count_since(CMD_SET_REGISTER) == 1;
        z.link->mark();
        const Result i1 = z.tgt->set_register(RegId::IFF1, 1), i2 = z.tgt->set_register(RegId::IFF2, 1);
        check("RTG-DZG-12", "set_register(IM) is Ok (CMD 4 sent) and validity still lacks IM (the stub cannot read it back); "
                            "IFF1 and IFF2 are Unsupported with nothing sent",
              im == Result::Ok && sent && !z.tgt->register_validity().valid(RegisterValidity::Field::IM) &&
                  i1 == Result::Unsupported && i2 == Result::Unsupported && z.link->since() == 0);
    }
    {
        // break on: pause, restore, close
        LogTap log;
        std::vector<int> wire;
        bool clean = false, patched = false;
        {
            Dz z;
            z.tgt->add_breakpoint(0xA010, 5);
            z.f.steps = 0;
            z.tgt->resume(jnext::dbg::Temporaries{});
            patched = z.f.peek(0xA010) == 0xC7;
            const std::size_t n = z.f.ids.size();
            z.d.reset();
            z.tgt.reset();
            z.f.service();
            wire  = std::vector<int>(z.f.ids.begin() + static_cast<long>(n), z.f.ids.end());
            clean = z.f.peek(0xA010) != 0xC7;
        }
        // break off: the PC break is known dead: nothing at all, a warning
        std::size_t extra = 99;
        int         warns = 0;
        {
            Dz z(prog_loop(0x9000), true, [](FakeDezogif& f) { f.async_break = false; f.steps = 0; });
            z.tgt->add_breakpoint(0xA010, 5);
            z.tgt->resume(jnext::dbg::Temporaries{});
            z.tgt->pause();
            for (int i = 0; i < 2600; ++i) z.pump();
            const std::size_t n = z.f.ids.size();
            z.d.reset();
            z.tgt.reset();
            z.f.service();
            extra = z.f.ids.size() - n + (z.f.dropped_ids == std::vector<int>({CMD_PAUSE}) ? 0u : 1u);
            warns = log.count("disconnected with 1 breakpoint patches");
        }
        check("RTG-DZG-13", "destroying the target while the program runs: with the break working the wire is CMD 7, 3, 8, 14, 2 "
                            "and no patch is left in the stub's memory; with the break known dead nothing is sent, one warning "
                            "counts the patches and no CMD 2 goes out",
              patched && wire == std::vector<int>({CMD_PAUSE, CMD_GET_REGISTERS, CMD_READ_MEM, CMD_RESTORE_MEM, CMD_CLOSE}) &&
                  clean && extra == 0 && warns == 1);
    }
    {
        // build 00.27 (dezogif_ng #48, 227edc2/aa35e79): the poll break answers the waking CMD_PAUSE BEFORE its NTF_PAUSE
        Dz z(prog_loop(0x9000), true, [](FakeDezogif& f) { f.pause_reply_first = true; });
        z.f.steps = 0;
        z.d->run(z.a);
        for (int i = 0; i < 3; ++i) z.pump();
        z.link->mark();
        const std::size_t sent0 = z.f.sent.size();
        z.d->pause(z.a);
        for (int i = 0; i < 6; ++i) z.pump();
        const auto ids = z.ids_since();
        const auto st  = z.d->state();
        const std::string order = z.f.sent.substr(sent0);
        // and it runs again afterwards (no state left half-way by the other order)
        z.f.steps = 0;
        z.d->run(z.a);
        for (int i = 0; i < 3; ++i) z.pump();
        z.d->pause(z.a);
        for (int i = 0; i < 6; ++i) z.pump();
        check("RTG-DZG-17", "Pause against a 00.27 stub (the CMD_PAUSE answered before the NTF_PAUSE: the stub sent a reply, then the "
                            "notification, then the reply of the registers read): the wire is CMD 7 then the "
                            "stop's CMD 3, the facade is paused with reason User, one Paused reaches the listener and the session "
                            "stays Ready; a second run and Pause works the same (two Paused in all)",
              order == "RNR" && !z.f.running && ids == std::vector<int>({CMD_PAUSE, CMD_GET_REGISTERS}) && st.paused &&
                  st.pause_reason.kind == PauseReason::Kind::User && z.sl.paused.size() == 2 && z.tgt->connected() &&
                  z.tgt->client().state() == SessionState::Ready && z.f.resets == 0);
    }
    {
        // build 00.26: the poll break sends its NTF_PAUSE first, then the reply of the CMD_PAUSE that woke it
        Dz z(prog_loop(0x9000), true, [](FakeDezogif& f) { f.pause_reply_first = false; });
        z.f.steps = 0;
        z.d->run(z.a);
        for (int i = 0; i < 3; ++i) z.pump();
        z.link->mark();
        const std::size_t sent0 = z.f.sent.size();
        z.d->pause(z.a);
        for (int i = 0; i < 6; ++i) z.pump();
        const auto ids = z.ids_since();
        const auto st  = z.d->state();
        check("RTG-DZG-19", "Pause against a 00.26 stub (the NTF_PAUSE sent before the reply of the CMD_PAUSE: the stub sent the notification, "
                            "then the reply, then the reply of the registers read): the wire is CMD 7 then the stop's CMD 3, the facade is "
                            "paused with reason User, one Paused reaches the listener and the session stays Ready",
              z.f.sent.substr(sent0) == "NRR" && !z.f.running && ids == std::vector<int>({CMD_PAUSE, CMD_GET_REGISTERS}) && st.paused &&
                  st.pause_reason.kind == PauseReason::Kind::User && z.sl.paused.size() == 1 && z.tgt->connected() &&
                  z.tgt->client().state() == SessionState::Ready && z.f.resets == 0);
    }
    {
        // an edit while the program runs (the absorbed pause) over both stub orders: the same wire, nothing for the listener
        struct Run { std::vector<int> ids; std::size_t paused; bool running; bool ready; };
        auto edit = [](bool first) {
            Dz z(prog_loop(0x9000), true, [first](FakeDezogif& f) { f.pause_reply_first = first; });
            z.f.steps = 0;
            z.d->run(z.a);
            for (int i = 0; i < 3; ++i) z.pump();
            const std::size_t n0 = z.sl.paused.size();
            z.link->mark();
            z.d->subscribe(z.a, exec_sub(0x8003));
            for (int i = 0; i < 12; ++i) z.pump();
            return Run{z.ids_since(), z.sl.paused.size() - n0, z.f.running && !z.d->state().paused,
                       z.tgt->client().state() == SessionState::Ready};
        };
        const Run old26 = edit(false), new27 = edit(true);
        check("RTG-DZG-18", "an edit while the program runs (the absorbed pause) behaves the same against the 00.26 order (NTF_PAUSE "
                            "first) and the 00.27 order (CMD_PAUSE answered first): the same wire (it starts with CMD 7 and "
                            "ends with a CMD 6), no Paused for the listener, the program running again and the session Ready",
              old26.ids == new27.ids && !new27.ids.empty() && new27.ids.front() == CMD_PAUSE && new27.ids.back() == CMD_CONTINUE &&
                  old26.paused == 0 && new27.paused == 0 && old26.running && new27.running && old26.ready && new27.ready,
              ids_str(old26.ids) + " | " + ids_str(new27.ids));
    }
}

static void smb_rows() {
    {
        Dz z;
        const std::uint8_t o1 = z.f.peek(0x8003), o2 = z.f.peek(0xA010);
        z.tgt->add_breakpoint(0x8003, PAGE_ANY);
        z.tgt->add_breakpoint(0xA010, 5);
        z.f.steps = 0;
        z.link->mark();
        z.tgt->resume(jnext::dbg::Temporaries{});
        const auto ids = z.ids_since();
        const auto t13 = triples_of(z.link->last_payload(CMD_SET_BREAKPOINTS));
        const auto p6  = z.link->last_payload(CMD_CONTINUE);
        check("RTG-SMB-01", "Run with a PAGE_ANY breakpoint at 0x8003 (slot 4 = page 4) and a page-5 one: the wire is CMD 13 "
                            "then CMD 6; 13 carries (0x8003, 5) and (0xA010, 6); 6 is eleven zero bytes; the stub holds 0xC7 "
                            "at both while the program runs",
              ids == std::vector<int>({CMD_SET_BREAKPOINTS, CMD_CONTINUE}) && t13.size() == 2 && has_triple(t13, 0x8003, 5) &&
                  has_triple(t13, 0xA010, 6) && p6 && *p6 == Bytes(11, 0) && o1 != 0xC7 && o2 != 0xC7 &&
                  z.f.peek(0x8003) == 0xC7 && z.f.peek(0xA010) == 0xC7 && z.f.running);
    }
    {
        Dz z;
        const std::uint8_t o2 = z.f.peek(0xA010);
        z.tgt->add_breakpoint(0x8003, PAGE_ANY);
        z.tgt->add_breakpoint(0xA010, 5);
        z.link->mark();
        z.tgt->resume(jnext::dbg::Temporaries{});
        TargetStop ts;
        const bool hit = z.next_stop(ts);
        std::vector<int> ids = z.ids_since();   // 13, 6, then the stop's own frames
        const bool run_ok = ids.size() >= 2 && ids[0] == CMD_SET_BREAKPOINTS && ids[1] == CMD_CONTINUE;
        if (run_ok) ids.erase(ids.begin(), ids.begin() + 2);
        const bool orig = z.f.peek(0x8003) != 0xC7 && z.f.peek(0xA010) == o2;
        uint8_t b[2] = {0, 0}, c[1] = {0};
        z.link->mark();
        z.tgt->read(MemSpace::cpu(), 0x8003, 1, b);
        z.tgt->read(MemSpace::cpu(), 0xA010, 1, c);
        const bool no_second_regs = z.link->count_since(CMD_GET_REGISTERS) == 0;
        z.link->mark();
        z.tgt->resume(jnext::dbg::Temporaries{});
        // the step-off's stop is serviced inside resume(): the first 13 is the step-off's, the second re-arms
        const auto t13 = all_13_early(*z.link, z.link->mark_at);
        check("RTG-SMB-02", "the hit: after the NTF the wire is CMD 3, 8 (one exact read for the one patch that was not hit; none for the hit one), 14 and nothing else; the stub's "
                            "memory and a read show the originals; the stop is a Breakpoint at 0x8003 on page 4; the first "
                            "read sends lines only (no second CMD 3); continuing from it sends a 13 without 0x8003 and with the one-shot "
                            "that steps off it, 0x8006",
              hit && run_ok && ids == std::vector<int>({CMD_GET_REGISTERS, CMD_READ_MEM, CMD_RESTORE_MEM}) && orig &&
                  ts.why == TargetStop::Why::Breakpoint && ts.addr == 0x8003 && ts.page == 4 && b[0] != 0xC7 && c[0] == o2 &&
                  no_second_regs && t13.size() == 2 && has_triple(t13, 0xA010, 6) && has_triple(t13, 0x8006, 5) &&
                  !has_triple(t13, 0x8003, 5));
    }
    {
        // (a) the reason byte lies: a user patch reported as reason 0
        Dz z;
        z.tgt->add_breakpoint(0x8003, PAGE_ANY);
        z.f.force_reason = BREAK_NONE;
        z.tgt->resume(jnext::dbg::Temporaries{});
        TargetStop ts;
        const bool hit = z.next_stop(ts);
        const bool a_ok = hit && ts.why == TargetStop::Why::Breakpoint && ts.addr == 0x8003;
        // (b) a program's own RST 0: Other, with its address, and the facade stays paused
        Dz y(prog_jp(0x8010), true, [](FakeDezogif& f) { f.poke(0x8010, 0xC7); });
        y.tgt->add_breakpoint(0x8100, PAGE_ANY);
        TargetStop ys;
        y.tgt->resume(jnext::dbg::Temporaries{});
        const bool other = y.next_stop(ys);
        Dz w(prog_jp(0x8010), true, [](FakeDezogif& f) { f.poke(0x8010, 0xC7); });
        w.run_to_stop();
        for (int i = 0; i < 40; ++i) w.pump();
        check("RTG-SMB-05", "classification by the client's records: a user patch the stub reports as reason 0 is a Breakpoint; "
                            "a program's own 0xC7 is Other with 'RST 0 at 0x8010' and the facade stays paused (no "
                            "auto-resume)",
              a_ok && other && ys.why == TargetStop::Why::Other && ys.addr == 0x8010 &&
                  ys.text.find("RST 0 at 0x8010") != std::string::npos && w.d->state().paused && !w.f.running &&
                  w.f.count(CMD_CONTINUE) == 1);
    }
    {
        // slot 7 (0xE000-0xFFFF) holds page 1: JR $ at 0xE010
        auto setup = [](FakeDezogif& f) {
            f.poke(0xE010, 0x18);
            f.poke(0xE011, 0xFE);
        };
        Dz z(prog_jp(0xE010), true, setup);
        z.tgt->add_breakpoint(0xE010, 1);
        z.tgt->resume(jnext::dbg::Temporaries{});
        TargetStop ts;
        const bool hit = z.next_stop(ts);
        Dz y(prog_jp(0xE010), true, setup);
        y.d->subscribe(y.a, exec_sub_page(0xE010, 1));
        const bool facade = y.run_to_stop() && y.d->state().pause_reason.kind == PauseReason::Kind::Breakpoint;
        check("RTG-SMB-06", "a page-qualified breakpoint in slot 7: the stop's page is the slot-7 page (the NTF's own bank byte, "
                            "the stub's 0x5F, is never used) and the facade stops on it as a Breakpoint",
              hit && ts.why == TargetStop::Why::Breakpoint && ts.addr == 0xE010 && ts.page == 1 && facade);
    }
    {
        // self-modifying code: the program writes 0x00 over a patched byte, then hits another breakpoint
        const Bytes smc = {0x3E, 0x00, 0x32, 0x10, 0x80, 0x00, 0x00, 0x18, 0xFE};   // LD A,0 / LD (0x8010),A / NOP / NOP / JR $
        Dz z(smc, true, [](FakeDezogif& f) { f.poke(0x8010, 0x77); });
        z.tgt->add_breakpoint(0x8010, PAGE_ANY);
        z.tgt->add_breakpoint(0x8006, PAGE_ANY);
        z.tgt->resume(jnext::dbg::Temporaries{});
        z.link->mark();
        TargetStop ts;
        const bool hit = z.next_stop(ts);
        std::vector<std::uint8_t> vals;
        const auto q = quads_of(z.link->last_payload(CMD_RESTORE_MEM), &vals);
        uint8_t b = 0xEE;
        z.tgt->read(MemSpace::cpu(), 0x8010, 1, &b);
        check("RTG-SMB-07", "self-modifying code: a patched byte the program overwrote with 0x00 is not restored (the 14 lacks it); "
                            "the stub's memory and a read show 0x00 while the other patch is restored",
              hit && ts.addr == 0x8006 && q.size() == 1 && q[0].first == 0x8006 && z.f.peek(0x8010) == 0x00 && b == 0x00 &&
                  z.f.peek(0x8006) == 0x00);
    }
    {
        // NEXTREG 0x56,32 remaps slot 6; the patch made in page 0 at 0xC010 is restored by its long address
        const Bytes remap = {0xED, 0x91, 0x56, 0x20, 0x00, 0x18, 0xFE};
        Dz z(remap);
        const std::uint8_t y0 = z.f.peek_page(32, 0x10), x0 = z.f.peek_page(0, 0x10);
        z.tgt->add_breakpoint(0xC010, PAGE_ANY);
        z.tgt->add_breakpoint(0x8004, PAGE_ANY);
        z.tgt->resume(jnext::dbg::Temporaries{});
        z.link->mark();
        TargetStop ts;
        const bool hit = z.next_stop(ts);
        std::vector<std::uint8_t> vals;
        const auto q = quads_of(z.link->last_payload(CMD_RESTORE_MEM), &vals);
        bool saw_c0_read = false;
        for (std::size_t i = z.link->mark_at; i < z.link->frames.size(); ++i)
            if (z.link->frames[i].first == CMD_READ_MEM && z.link->frames[i].second.size() >= 3 &&
                (z.link->frames[i].second[2] >> 4) >= 0xC)
                saw_c0_read = true;
        check("RTG-SMB-08", "a PAGE_ANY patch at 0xC010 made in page 0, the program then maps page 32 into slot 6 and hits "
                            "another breakpoint: the 14 restores it by its long address (0xC010, page 0 + 1) without a verify "
                            "read; page 0 is original and page 32 is untouched",
              hit && ts.addr == 0x8004 && has_triple(q, 0xC010, 1) && !saw_c0_read && z.f.peek_page(0, 0x10) == x0 &&
                  z.f.peek_page(32, 0x10) == y0 && z.f.peek_page(0, 0x10) != 0xC7);
    }
    {
        Dz z;
        z.d->subscribe(z.a, exec_sub(0x8003));
        z.d->subscribe(z.a, exec_sub_page(0x8003, 4));
        z.link->mark();
        const bool stopped = z.run_to_stop();
        const auto t13 = triples_of(z.link->last_payload(CMD_SET_BREAKPOINTS));
        std::vector<std::uint8_t> vals;
        const auto q = quads_of(z.link->last_payload(CMD_RESTORE_MEM), &vals);
        check("RTG-SMB-09", "a PAGE_ANY and a page-4 breakpoint at 0x8003 are one byte: one entry in the 13, one in the 14, and "
                            "the hit reaches both subscriptions",
              stopped && t13.size() == 1 && q.size() == 1 && z.sl.paused.size() == 1 && z.sl.paused[0].matched.size() == 2);
    }
    {
        Dz z;
        z.link->mark();
        bool refused = true;
        for (std::uint16_t a : {0x0000, 0x0007, 0x0066, 0x0073, 0x1FFF})
            refused = refused && z.tgt->add_breakpoint(a, PAGE_ANY).status == Result::RefusedUnavailable;
        for (std::uint16_t pg : {91, 92, 93, 94})
            refused = refused && z.tgt->add_breakpoint(0x8000, pg).status == Result::RefusedUnavailable;
        const bool none = z.link->since() == 0;
        LogTap log;
        const bool acc = static_cast<bool>(z.tgt->add_breakpoint(0x2100, PAGE_ANY));
        z.link->mark();
        z.tgt->resume(jnext::dbg::Temporaries{});
        const bool out13 = z.link->count_since(CMD_SET_BREAKPOINTS) == 0;
        const int  warns = log.count("not on a RAM page");
        z.f.press_nmi();
        TargetStop ts;
        z.next_stop(ts);
        z.tgt->set_mmu_slot(1, 20);
        z.link->mark();
        z.tgt->resume(jnext::dbg::Temporaries{});
        const auto t13 = triples_of(z.link->last_payload(CMD_SET_BREAKPOINTS));
        check("RTG-SMB-10", "refused with nothing sent: PAGE_ANY 0x0000, 0x0007, 0x0066, 0x0073, 0x1FFF and pages 91-94; accepted: "
                            "PAGE_ANY 0x2100 with slot 1 ROM, which is left out of that run (one warning) and, after slot 1 "
                            "is mapped to page 20, goes out as (0x2100, 21)",
              refused && none && acc && out13 && warns == 1 && t13.size() == 1 && has_triple(t13, 0x2100, 21));
    }
    {
        Dz z;
        z.f.steps = 0;
        z.d->run(z.a);
        for (int i = 0; i < 3; ++i) z.pump();
        z.link->mark();
        const auto h = z.d->subscribe(z.a, exec_sub(0x8003));
        const auto add_ids = z.ids_since();
        const bool a_mem = z.f.peek(0x8003) == 0xC7;
        TargetStop left1;
        const bool a_none = !z.tgt->take_stop(left1);   // the absorbed pause leaves no stop at the target
        for (int i = 0; i < 4; ++i) z.pump();
        const bool a_state = !z.d->state().paused && z.sl.paused.empty() && z.f.running;
        z.link->mark();
        z.d->unsubscribe(z.a, h.value);
        const auto rm_ids = z.ids_since();
        const bool r_mem = z.f.peek(0x8003) != 0xC7;
        TargetStop left2;
        const bool r_none = !z.tgt->take_stop(left2);
        for (int i = 0; i < 4; ++i) z.pump();
        check("RTG-SMB-12", "edits while running with the break working: an add is CMD 7, 13 (one patch), 6; a remove is CMD 7, 3, "
                            "8, 14, 6; no Paused reaches any listener, the facade stays running and the stub's memory "
                            "follows each edit",
              add_ids == std::vector<int>({CMD_PAUSE, CMD_SET_BREAKPOINTS, CMD_CONTINUE}) &&
                  rm_ids == std::vector<int>({CMD_PAUSE, CMD_GET_REGISTERS, CMD_READ_MEM, CMD_RESTORE_MEM, CMD_CONTINUE}) &&
                  a_mem && a_none && r_none && a_state && r_mem && !z.d->state().paused && z.sl.paused.empty());
    }
    {
        LogTap log;
        Dz z(prog_loop(0x9000), true, [](FakeDezogif& f) { f.async_break = false; f.steps = 0; });
        z.tgt->add_breakpoint(0xA010, 5);
        z.tgt->resume(jnext::dbg::Temporaries{});
        z.link->mark();
        z.tgt->add_breakpoint(0x8003, PAGE_ANY);
        const auto first = z.ids_since();
        const int  warns = log.count("queued");
        z.tgt->add_breakpoint(0x8004, PAGE_ANY);
        const bool second_quiet = z.ids_since() == first && log.count("NMI button") == 1 && log.count("queued") == 2;
        z.f.press_nmi();
        TargetStop ts;
        const bool hit = z.next_stop(ts);
        const auto ids = z.ids_since();
        z.link->mark();
        z.tgt->resume(jnext::dbg::Temporaries{});
        const auto t13 = triples_of(z.link->last_payload(CMD_SET_BREAKPOINTS));
        check("RTG-SMB-13", "edits while running with the break dead: the first add sends CMD 7 only and is queued with a warning; "
                            "a second sends nothing; the next stop is CMD 3, 8, 14 and the next continue's 13 holds the queued "
                            "breakpoints",
              first == std::vector<int>({CMD_PAUSE}) && warns >= 1 && second_quiet && hit && ts.why == TargetStop::Why::Manual &&
                  ids.size() >= 4 && ids[ids.size() - 3] == CMD_GET_REGISTERS && ids.back() == CMD_RESTORE_MEM &&
                  has_triple(t13, 0x8003, 5) && has_triple(t13, 0x8004, 5) && has_triple(t13, 0xA010, 6));
    }
    {
        // a real hit races the edit's pause: the breakpoint at 0x8003 fires first
        Dz z;
        z.tgt->add_breakpoint(0x8003, PAGE_ANY);
        z.f.steps = 0;
        z.tgt->resume(jnext::dbg::Temporaries{});
        z.f.steps     = 400;
        z.f.run_first = true;
        const auto t0 = g_now;
        z.tgt->add_breakpoint(0xA010, 5);   // the edit
        z.f.run_first = false;
        TargetStop ts;
        const bool hit = z.next_stop(ts);
        // the hit's NTF retired the unanswered CMD 7 at once: nothing waited a response timeout (2 s) for it
        const bool prompt = g_now - t0 < milliseconds(1500);
        const int  sent13 = z.link->count(CMD_SET_BREAKPOINTS);   // the Run's own; the raced edit sent none
        z.link->mark();
        z.tgt->resume(jnext::dbg::Temporaries{});
        const auto t13 = all_13_early(*z.link, z.link->mark_at);
        check("RTG-SMB-14", "the absorbed pause meets a real hit (reason 2): it is reported as a Breakpoint, every patch is "
                            "restored and the edit is in the next 13 (with the one-shot that steps off the hit)",
              hit && prompt && sent13 == 1 && ts.why == TargetStop::Why::Breakpoint && ts.addr == 0x8003 && z.f.peek(0x8003) != 0xC7 &&
                  t13.size() == 2 && has_triple(t13, 0xA010, 6) && has_triple(t13, 0x8006, 5));
    }
    {
        Dz z;
        for (std::uint32_t i = 0; i < 16381; ++i)
            z.tgt->add_breakpoint(static_cast<std::uint16_t>(0xA000 + i), PAGE_ANY);
        const bool over = z.tgt->add_breakpoint(0xDFFD, PAGE_ANY).status == Result::RefusedUnavailable;
        z.f.steps = 0;
        z.link->mark();
        z.tgt->resume(jnext::dbg::Temporaries{});
        const auto p13 = z.link->last_payload(CMD_SET_BREAKPOINTS);
        z.f.press_nmi();
        TargetStop ts;
        z.next_stop(ts);
        const auto p14 = z.link->last_payload(CMD_RESTORE_MEM);
        Dz y;
        y.link->mark();
        y.tgt->resume(jnext::dbg::Temporaries{});
        const auto idsy = y.ids_since();
        y.f.press_nmi();
        TargetStop ys;
        y.next_stop(ys);
        const auto idsz = y.ids_since();
        check("RTG-SMB-17", "16381 distinct user breakpoints are accepted and the 16382nd refused; the Run's 13 is 49143 bytes and "
                            "the stop's 14 is 65524; with no breakpoint the wire is a bare CMD 6 and the stop is CMD 3 alone "
                            "(no empty 13 or 14)",
              over && p13 && p13->size() == 49143 && p14 && p14->size() == 65524 && idsy == std::vector<int>({CMD_CONTINUE}) &&
                  idsz == std::vector<int>({CMD_CONTINUE, CMD_GET_REGISTERS}));
    }
    {
        LogTap log;
        Dz z(prog_loop(0x9000), true, [](FakeDezogif& f) { f.short_set_breakpoints = true; });
        z.tgt->add_breakpoint(0xA010, 5);
        z.link->mark();
        const Result r = z.tgt->resume(jnext::dbg::Temporaries{});
        const bool lost = !z.tgt->connected() && z.tgt->lost_reason().find("CMD_SET_BREAKPOINTS") != std::string::npos;
        z.f.service();
        const bool quiet = z.f.count(CMD_CONTINUE) == 0 && z.link->count_since(CMD_CONTINUE) == 0;
        Dz y(prog_loop(0x9000), true, [](FakeDezogif& f) { f.first_orig_override = 0xC7; });
        y.tgt->add_breakpoint(0xA010, 5);
        y.tgt->resume(jnext::dbg::Temporaries{});
        const int warned = log.count("already 0xC7");
        y.f.press_nmi();
        TargetStop ts;
        y.next_stop(ts);
        const auto q = quads_of(y.link->last_payload(CMD_RESTORE_MEM));
        check("RTG-SMB-18", "a CMD 13 reply one byte short is a protocol error: the target is lost and no CMD 6 goes out; a reply "
                            "byte of 0xC7 warns naming the address and the breakpoint is kept (it is restored at the stop)",
              r == Result::Unsupported && lost && quiet && warned == 1 && has_triple(q, 0xA010, 6));
    }
}

// ==============================================================================================
// Round A2 (GH #522): a stop read but not serviced, and the rows the first review found missing
// ==============================================================================================

static void a2_rows() {
    {
        // the poll that reads CMD 6's reply also reads the NTF of an immediate hit; the target is then destroyed
        std::vector<int> wire;
        bool queued = false, clean = false;
        {
            Dz z;
            z.tgt->add_breakpoint(0x8003, PAGE_ANY);
            const std::size_t n = z.f.ids.size();
            z.tgt->resume(jnext::dbg::Temporaries{});
            queued = !z.tgt->client().running();   // the stub has already stopped when resume() returns
            z.d.reset();
            z.tgt.reset();
            z.f.service();
            wire  = std::vector<int>(z.f.ids.begin() + static_cast<long>(n), z.f.ids.end());
            clean = z.f.peek(0x8003) != 0xC7 && z.f.count_c7() == 0;
        }
        check("RTG-DZG-15", "a hit inside resume()'s own wait, then the target destroyed: the stop is serviced first, so the wire is "
                            "CMD 13, 6 (the resume), 3, 14 (no read: the hit patch is known) and 2 (the close), and no 0xC7 is left in the program",
              queued && wire == std::vector<int>({CMD_SET_BREAKPOINTS, CMD_CONTINUE, CMD_GET_REGISTERS, CMD_RESTORE_MEM, CMD_CLOSE}) && clean);
    }
    {
        Dz z;
        z.d->subscribe(z.a, exec_sub(0x8003));
        const Result r1 = z.d->run(z.a);
        const Result r2 = z.d->run(z.a);   // inside the gap: the stub has stopped, the stop is not delivered yet
        bool stopped = false;
        for (int i = 0; i < 40 && !stopped; ++i) {
            z.pump();
            stopped = z.d->state().paused;
        }
        z.pump();
        check("RTG-DZG-16", "a hit inside resume()'s own wait, then run() again: the second run is a no-op (one CMD 13, one CMD 6), "
                            "the stop is reported once as a Breakpoint, one CMD 14 ran and no 0xC7 is left",
              r1 == Result::Ok && r2 == Result::Ok && stopped && z.f.count(CMD_SET_BREAKPOINTS) == 1 &&
                  z.f.count(CMD_CONTINUE) == 1 && z.f.count(CMD_RESTORE_MEM) == 1 && z.sl.paused.size() == 1 &&
                  z.d->state().pause_reason.kind == PauseReason::Kind::Breakpoint && z.f.count_c7() == 0);
    }
    {
        // B: two patches in one 256-byte line; removing one while running must not leave the other cached as 0xC7
        Dz z;
        const auto h1 = z.tgt->add_breakpoint(0xA010, PAGE_ANY);
        z.tgt->add_breakpoint(0xA020, PAGE_ANY);
        z.f.steps = 0;
        z.tgt->resume(jnext::dbg::Temporaries{});
        z.tgt->remove_breakpoint(h1.value);
        uint8_t b = 0;
        const auto r = z.tgt->read(MemSpace::cpu(), 0xA020, 1, &b);
        check("RTG-SMB-22", "removing a breakpoint while running: the verify read also fetched the line of the OTHER patch, and no "
                            "cached copy of it may show 0xC7 (the read is refused as uncached)",
              z.f.peek(0xA020) == 0xC7 && z.f.peek(0xA010) != 0xC7 && r.status == Result::RefusedRunning);
    }
    {
        // C: a program's own RST 0 at the same offset in another bank is not the patch
        Dz z(prog_jp(0x8010), true, [](FakeDezogif& f) { f.poke(0x8010, 0xC7); });
        z.tgt->add_breakpoint(0xA010, 5);   // page 5, offset 0x10; the program stops at 0x8010 = page 4, offset 0x10
        z.tgt->resume(jnext::dbg::Temporaries{});
        TargetStop ts;
        const bool hit = z.next_stop(ts);
        check("RTG-SMB-23", "stop classification matches bank AND offset: a program's own RST 0 at the same offset in another bank "
                            "is Other, not the patch's Breakpoint",
              hit && ts.addr == 0x8010 && ts.why == TargetStop::Why::Other);
    }
    {
        // AA: Pause, then an edit before the NTF: the stop is the user's, not absorbed
        Dz z;
        z.f.steps = 0;
        z.d->run(z.a);
        for (int i = 0; i < 3; ++i) z.pump();
        z.d->pause(z.a);
        z.d->subscribe(z.a, exec_sub(0x8003));   // an edit while the user's pause is on its way
        for (int i = 0; i < 12; ++i) z.pump();
        check("RTG-SMB-24", "a Pause followed by a breakpoint edit before the NTF: the stop is the user's (the facade stays paused with "
                            "reason User, the stub is stopped) and the edit waits for the next Run",
              z.d->state().paused && !z.f.running && z.d->state().pause_reason.kind == PauseReason::Kind::User &&
                  z.f.peek(0x8003) != 0xC7 && z.f.count(CMD_SET_BREAKPOINTS) == 0);
    }
    {
        // EE: an absorbed add of a page-qualified breakpoint on a page other than the slot's
        Dz z;
        z.f.steps = 0;
        z.tgt->resume(jnext::dbg::Temporaries{});
        const std::uint8_t o = z.f.peek_page(20, 0x10);
        z.tgt->add_breakpoint(0xA010, 20);
        const auto t13 = triples_of(z.link->last_payload(CMD_SET_BREAKPOINTS));
        check("RTG-SMB-25", "an add while running with a page: the 13 carries (addr, page + 1), not the slot's page",
              t13.size() == 1 && has_triple(t13, 0xA010, 21) && o != 0xC7 && z.f.peek_page(20, 0x10) == 0xC7 &&
                  z.f.peek_page(5, 0x10) != 0xC7);
    }
    {
        // Z: two breakpoints on one byte (page 5 offset 3); removing one while running keeps the byte patched
        Dz z;
        const auto h1 = z.tgt->add_breakpoint(0x8003, 5);          // page 5 at slot 4's address
        z.tgt->add_breakpoint(0xA003, PAGE_ANY);                   // slot 5 = page 5: the same byte
        z.f.steps = 0;
        z.tgt->resume(jnext::dbg::Temporaries{});
        const bool armed = z.f.peek_page(5, 3) == 0xC7;
        z.tgt->remove_breakpoint(h1.value);
        check("RTG-SMB-26", "removing one of two breakpoints on the same byte while running leaves the byte patched (patches are "
                            "one per bank and offset, not per 64K address)",
              armed && z.f.peek_page(5, 3) == 0xC7 && z.f.count(CMD_RESTORE_MEM) == 0);
    }
    {
        // OO: memory the program wrote between two stops reads its new value at the second
        Dz z;
        z.tgt->add_breakpoint(0x8003, PAGE_ANY);
        z.tgt->add_breakpoint(0x8006, PAGE_ANY);   // after the program's LD (0x9000),A
        z.tgt->resume(jnext::dbg::Temporaries{});
        TargetStop s1, s2;
        const bool h1 = z.next_stop(s1);
        uint8_t v1 = 0, v2 = 0;
        z.tgt->read(MemSpace::cpu(), 0x9000, 1, &v1);
        z.tgt->resume(jnext::dbg::Temporaries{});
        const bool h2 = z.next_stop(s2);
        z.tgt->read(MemSpace::cpu(), 0x9000, 1, &v2);
        check("RTG-SMB-27", "the cache is dropped at every stop: the program's write between two stops reads its new value at the second",
              h1 && h2 && v1 != v2 && v2 == z.f.peek(0x9000));
    }
}

// ==============================================================================================
// Stage B (GH #522): a step's temporaries as client patches, stepping off a breakpoint, the step rules
// ==============================================================================================
//
// ORACLE. DeZog's `dzrpsimplemode.ts` (`dzrpContinue`: the breakpoint at the PC is stepped off first, every
// stop restores everything; `calcStepBp`: a DJNZ or block repeat keeps only the next instruction, an RST $08
// steps to PC+2) as the plan (section 1.2 rules 3 and 4) writes it down, over the `FakeDezogif` of the Stage A
// rows. The local facade is the oracle for the reason a stop reports (SMB-20).

/// 8000 LD A,0 / 8002 INC A / 8003 LD (9000),A / 8006 CALL 8020 / 8009 JR 8002 ... 8020 INC A / 8021 RET
static Bytes prog_call() {
    Bytes b(0x22, 0x00);
    const Bytes head = {0x3E, 0x00, 0x3C, 0x32, 0x00, 0x90, 0xCD, 0x20, 0x80, 0x18, 0xF7};
    std::copy(head.begin(), head.end(), b.begin());
    b[0x20] = 0x3C;
    b[0x21] = 0xC9;
    return b;
}
/// 8000 CALL 8020 / 8003 JR $ ... 8020 JR $: the callee never returns
static Bytes prog_spin_call() {
    Bytes b(0x22, 0x00);
    const Bytes head = {0xCD, 0x20, 0x80, 0x18, 0xFE};
    std::copy(head.begin(), head.end(), b.begin());
    b[0x20] = 0x18;
    b[0x21] = 0xFE;
    return b;
}

/// Every CMD 13 the client sent from frame `from` on, one (addr, bank+1) list per frame.
static std::vector<Triples> all_13(const CountingLink& l, std::size_t from = 0) {
    std::vector<Triples> out;
    for (std::size_t i = from; i < l.frames.size(); ++i)
        if (l.frames[i].first == CMD_SET_BREAKPOINTS) out.push_back(triples_of(std::optional<Bytes>(l.frames[i].second)));
    return out;
}

/// The wire without the memory reads that open a resume: the step-off reads the instruction's own bytes first,
/// from the cache or, for a line the stop did not fetch, from the stub.
static std::vector<int> without_lead_reads(std::vector<int> v) {
    while (!v.empty() && v.front() == CMD_READ_MEM) v.erase(v.begin());
    return v;
}

static std::string ids_str(const std::vector<int>& v) {
    std::string s = "ids:";
    for (int i : v) s += " " + std::to_string(i);
    return s;
}

/// Pump until the facade is paused.
static bool settle(Dz& z, int max = 800) {
    for (int i = 0; i < max; ++i) {
        z.pump();
        if (z.d->state().paused) return true;
    }
    return false;
}

/// A new session to the same stub as `z` (its program stopped first, as a user who pressed the NMI button leaves it).
static std::unique_ptr<DzrpTarget> dz_reconnect(Dz& z) {
    z.f.running = false;
    auto cl_link = std::make_unique<CountingLink>(std::make_unique<MemoryLink>(z.f.lsn, LinkKind::Tcp));
    z.link2      = cl_link.get();
    auto cl      = std::make_unique<DzrpClient>(std::move(cl_link), cfg());
    cl->set_wait_hook([&z] { z.f.service(); });
    cl->start();
    for (int i = 0; i < 200; ++i) {
        cl->step();
        z.f.service();
        if (cl->state() == SessionState::Ready || cl->state() == SessionState::Failed) break;
    }
    if (cl->state() != SessionState::Ready) return nullptr;
    return std::make_unique<DzrpTarget>(std::move(cl));
}

static void smb_b_rows() {
    {
        Dz z(prog_call(), false);
        const Result a = z.d->step_into(z.a), b = z.d->step_over(z.a), c = z.d->step_out(z.a),
                     d = z.d->run_to(z.a, 0x8003, MemSpace::cpu());
        z.f.service();
        check("RTG-DZG-14", "no debuggee: step_into, step_over, step_out and run_to are Unsupported and the stub never receives "
                            "CMD 6",
              a == Result::Unsupported && b == Result::Unsupported && c == Result::Unsupported && d == Result::Unsupported &&
                  z.f.count(CMD_CONTINUE) == 0 && z.link->count(CMD_CONTINUE) == 0 &&
                  !z.d->capabilities().has(Capability::InstructionStep));
    }
    {
        // a whole session; after every stop every address ever patched reads its original (RTG-SMB-16)
        Dz z(prog_call());
        std::vector<std::uint8_t> snap;
        for (std::uint32_t a = 0x8000; a < 0x8100; ++a) snap.push_back(z.f.peek(static_cast<std::uint16_t>(a)));
        int  checks = 0;
        bool inv    = true;
        auto invariant = [&] {
            ++checks;
            inv = inv && z.f.count_c7() == 0;
            for (const Triples& t : all_13(*z.link))
                for (const auto& e : t) {
                    if (e.first < 0x8000 || e.first >= 0x8100) {
                        inv = false;
                        continue;
                    }
                    std::uint8_t b = 0xEE;
                    z.d->peek(MemSpace::cpu(), e.first, 1, &b);
                    inv = inv && z.f.peek(e.first) == snap[e.first - 0x8000] && b == snap[e.first - 0x8000];
                }
        };
        const Z80Registers r0     = z.d->registers();
        std::uint8_t       m0[16] = {};
        const bool         rd     = z.d->peek(MemSpace::cpu(), 0x8000, 16, m0).status == Result::Ok;
        const std::uint8_t wv     = 0x5A;
        const bool         wr = z.d->poke(z.a, MemSpace::cpu(), 0x9100, 1, &wv).status == Result::Ok && z.f.peek(0x9100) == wv;
        z.d->subscribe(z.a, exec_sub(0x8003));
        const bool s1 = z.run_to_stop() && z.d->registers().PC == 0x8003;
        invariant();
        const bool s2 = z.d->step_into(z.a) == Result::Ok && z.d->state().paused && z.d->registers().PC == 0x8006;
        invariant();
        const bool s3 = z.d->step_over(z.a) == Result::Ok && settle(z) && z.d->registers().PC == 0x8009;
        invariant();
        const bool s4 = z.d->run_to(z.a, 0x8002, MemSpace::cpu()) == Result::Ok && settle(z) && z.d->registers().PC == 0x8002;
        invariant();
        const bool s5 = z.d->step_into(z.a) == Result::Ok && z.d->registers().PC == 0x8003;
        invariant();
        const bool s6 = z.d->step_into(z.a) == Result::Ok && z.d->registers().PC == 0x8006;
        invariant();
        const bool s7 = z.d->step_into(z.a) == Result::Ok && z.d->registers().PC == 0x8020;
        invariant();
        const bool s8 = z.d->step_out(z.a) == Result::Ok && settle(z) && z.d->registers().PC == 0x8009;
        invariant();
        // an edit while the program runs, then Pause
        z.f.steps = 0;
        z.d->run(z.a);
        for (int i = 0; i < 3; ++i) z.pump();
        z.d->subscribe(z.a, exec_sub(0x8021));
        z.d->pause(z.a);
        const bool s9 = settle(z) && z.d->state().pause_reason.kind == PauseReason::Kind::User;
        invariant();
        z.f.steps = 400;
        z.d.reset();
        z.tgt.reset();
        z.f.service();
        const std::set<int> use = {CMD_INIT,           CMD_CLOSE,        CMD_GET_REGISTERS,
                                   CMD_SET_REGISTER,   CMD_CONTINUE,     CMD_PAUSE,
                                   CMD_READ_MEM,       CMD_WRITE_MEM,    CMD_SET_SLOT,
                                   CMD_GET_TBBLUE_REG, CMD_SET_BREAKPOINTS, CMD_RESTORE_MEM,
                                   CMD_GET_SPRITES_PALETTE, CMD_GET_SPRITES_CLIP_WINDOW_AND_CONTROL};
        bool                in_use = true, running_ok = true;
        for (std::size_t i = 0; i < z.f.ids.size(); ++i) {
            in_use     = in_use && use.count(z.f.ids[i]) == 1;
            running_ok = running_ok && (!z.f.while_running[i] || z.f.ids[i] == CMD_PAUSE);
        }
        check("RTG-DZG-08", "a whole session (connect, SP/PC/slots, registers, a read and a write, a breakpoint, run, a hit, "
                            "Single Step, Step Over a CALL, Run to Cursor, a step off a breakpoint, Step Out, an edit while "
                            "running, Pause, disconnect): every command the stub received is in the use set, every one that "
                            "arrived while the program ran is CMD_PAUSE and the stub was never reset",
              rd && wr && s1 && s2 && s3 && s4 && s5 && s6 && s7 && s8 && s9 && in_use && running_ok && z.f.resets == 0 &&
                  r0.PC == 0x8000);
        check("RTG-SMB-16", "after every reported stop of that session every address that was ever patched (breakpoints, temporaries "
                            "and step-off one-shots) reads its original through the facade and in the stub's memory, and no 0xC7 "
                            "is left anywhere in it",
              inv && checks == 9 && z.f.count_c7() == 0);
    }
    {
        Dz z;
        z.d->subscribe(z.a, exec_sub(0x8003));
        const bool     s1 = z.run_to_stop();
        const unsigned a1 = a_reg(*z.d);
        z.link->mark();
        const bool s2  = z.run_to_stop();
        const auto ids = without_lead_reads(z.ids_since());
        const auto t13 = all_13(*z.link, z.link->mark_at);
        check("RTG-SMB-03", "continuing from a breakpoint: the first 13 holds the step-off one-shot 0x8006 and not 0x8003; its stop "
                            "is absorbed (3, 14, then a 13 of 0x8003 and a 6) and no listener sees it; the next reported stop "
                            "is 0x8003 with A one higher and no 0xC7 is left",
              s1 && s2 && a1 == 1 && a_reg(*z.d) == 2 && z.d->registers().PC == 0x8003 && z.sl.paused.size() == 2 &&
                  ids == std::vector<int>({CMD_SET_BREAKPOINTS, CMD_CONTINUE, CMD_GET_REGISTERS, CMD_RESTORE_MEM,
                                           CMD_SET_BREAKPOINTS, CMD_CONTINUE, CMD_GET_REGISTERS, CMD_RESTORE_MEM}) &&
                  t13.size() == 2 && t13[0] == Triples({{0x8006, 5}}) && t13[1] == Triples({{0x8003, 5}}) &&
                  z.f.count_c7() == 0,
              ids_str(ids) + " s1=" + std::to_string(s1) + " s2=" + std::to_string(s2) + " n13=" + std::to_string(t13.size()) +
                  " paused=" + std::to_string(z.sl.paused.size()) + " a=" + std::to_string(a_reg(*z.d)));
    }
    {
        Dz z;
        z.d->subscribe(z.a, exec_sub(0x8003));
        z.d->subscribe(z.a, exec_sub(0x8006));
        const bool s1 = z.run_to_stop();
        z.link->mark();
        const bool s2  = z.run_to_stop();
        const auto ids = without_lead_reads(z.ids_since());
        check("RTG-SMB-04", "the step-off lands on another user breakpoint: it is reported as a Breakpoint at 0x8006, not absorbed "
                            "(one 13, one 6, one stop)",
              s1 && s2 && z.d->registers().PC == 0x8006 && z.d->state().pause_reason.kind == PauseReason::Kind::Breakpoint &&
                  z.sl.paused.size() == 2 &&
                  ids == std::vector<int>({CMD_SET_BREAKPOINTS, CMD_CONTINUE, CMD_GET_REGISTERS, CMD_RESTORE_MEM}) &&
                  z.f.count_c7() == 0,
              ids_str(ids) + " pc=" + std::to_string(z.d->registers().PC) + " paused=" + std::to_string(z.sl.paused.size()));
    }
    {
        // Each case in a scope of its own: a Dz holds a whole machine, and a wasm stack is 8 MB.
        bool a_ok = false, b_ok = false, c_ok = false, d_ok = true, ef_ok = false;
        {   // (a) DJNZ $ with B = 3 keeps the next instruction only
            Dz         a({0x06, 0x03, 0x10, 0xFE, 0x18, 0xFE});
            const bool a0 = a.d->step_into(a.a) == Result::Ok && a.d->registers().PC == 0x8002;
            a.link->mark();
            const bool a1 = a.d->step_into(a.a) == Result::Ok;
            const auto ta = all_13(*a.link, a.link->mark_at);
            a_ok          = a0 && a1 && ta.size() == 1 && ta[0] == Triples({{0x8004, 5}}) && a.d->registers().PC == 0x8004 &&
                   (a.d->registers().BC >> 8) == 0;
        }
        {   // (b) LDIR: the next instruction only
            Dz   b({0x21, 0x00, 0x90, 0x11, 0x00, 0x91, 0x01, 0x04, 0x00, 0xED, 0xB0, 0x18, 0xFE});
            bool b0 = true;
            for (int i = 0; i < 3; ++i) b0 = b0 && b.d->step_into(b.a) == Result::Ok;
            b0 = b0 && b.d->registers().PC == 0x8009;
            b.link->mark();
            const bool b1 = b.d->step_into(b.a) == Result::Ok;
            const auto tb = all_13(*b.link, b.link->mark_at);
            b_ok          = b0 && b1 && tb.size() == 1 && tb[0] == Triples({{0x800B, 5}}) && b.d->registers().PC == 0x800B &&
                   b.d->registers().BC == 0;
        }
        {   // (c) JR $ has nowhere to go
            Dz c({0x18, 0xFE});
            c.link->mark();
            const Result rc = c.d->step_into(c.a);
            c_ok            = rc == Result::RefusedUnavailable && c.link->count_since(CMD_SET_BREAKPOINTS) == 0 &&
                   c.link->count_since(CMD_CONTINUE) == 0;
        }
        {   // (d) RST $08: PC+2 only, for Into and for Over; a run to a cursor elsewhere is left as asked
            const Bytes rst      = {0xCF, 0x01, 0x00, 0x18, 0xFE};
            auto        rst_case = [&](std::initializer_list<std::uint16_t> temps, const Triples& want) {
                Dz                      y(rst);
                jnext::dbg::Temporaries t;
                for (std::uint16_t ad : temps) t.addr[t.count++] = ad;
                y.link->mark();
                const Result r  = y.tgt->resume(t);
                const auto   ty = all_13(*y.link, y.link->mark_at);
                d_ok            = d_ok && r == Result::Ok && ty.size() == 1 && ty[0] == want;
            };
            rst_case({0x0008}, Triples({{0x8002, 5}}));
            rst_case({0x8001, 0x8002}, Triples({{0x8002, 5}}));
            rst_case({0x8100}, Triples({{0x8100, 5}}));
        }
        {   // (e) a CALL into the ROM and (f) a run to a ROM address: refused, nothing sent
            bool e_ok = false, f_ok = false;
            {
                Dz e({0xCD, 0x38, 0x00});
                e.link->mark();
                const Result re = e.d->step_into(e.a);
                e_ok            = re == Result::RefusedUnavailable && e.link->count_since(CMD_SET_BREAKPOINTS) == 0 &&
                       e.link->count_since(CMD_CONTINUE) == 0;
            }
            {
                Dz f;
                f.link->mark();
                const Result rf = f.d->run_to(f.a, 0x0100, MemSpace::cpu());
                f_ok            = rf == Result::RefusedUnavailable && f.link->count_since(CMD_SET_BREAKPOINTS) == 0 &&
                       f.link->count_since(CMD_CONTINUE) == 0;
            }
            ef_ok = e_ok && f_ok;
        }
        check("RTG-SMB-11", "the step rules: Single Step of DJNZ $ (B=3) and of LDIR send the next instruction only (13 of one "
                            "address) and land on it; of JR $ is RefusedUnavailable with nothing sent; an RST $08 sends PC+2 only "
                            "for Into and for Over, never PC+1, and a run to a cursor elsewhere is left as asked; Step Into "
                            "CALL 0x0038 and Run to Cursor 0x0100 (ROM) are refused with nothing sent",
              a_ok && b_ok && c_ok && d_ok && ef_ok);
    }
    {
        Dz z(prog_spin_call());
        z.d->step_over(z.a);
        for (int i = 0; i < 4; ++i) z.pump();
        const bool armed = z.f.peek(0x8003) == 0xC7 && z.f.running;
        z.link->mark();
        z.d->pause(z.a);
        const bool stopped = settle(z, 200);
        const auto ids     = z.ids_since();
        const auto q       = quads_of(z.link->last_payload(CMD_RESTORE_MEM));
        check("RTG-SMB-15", "Pause during a Step Over in flight: the manual stop's 14 holds the step's temporary (0x8003) and no 0xC7 "
                            "is left in the program, in the stub or through a read",
              armed && stopped && ids == std::vector<int>({CMD_PAUSE, CMD_GET_REGISTERS, CMD_READ_MEM, CMD_RESTORE_MEM}) &&
                  has_triple(q, 0x8003, 5) && z.f.peek(0x8003) != 0xC7 && z.f.count_c7() == 0 &&
                  z.d->state().pause_reason.kind == PauseReason::Kind::User && z.d->registers().PC >= 0x8020);
    }
    {
        std::vector<unsigned>      seen;
        Dz                         z;
        jnext::dbg::Subscription   s = exec_sub(0x8003);
        s.condition = [&seen](const jnext::dbg::Event&, const Debugger& d) {
            std::uint8_t b = 0;
            d.peek(MemSpace::cpu(), 0x8003, 1, &b);
            seen.push_back(b);
            return seen.size() >= 3;
        };
        z.d->subscribe(z.a, s);
        const bool stopped = z.run_to_stop();
        bool       orig    = !seen.empty();
        for (unsigned b : seen) orig = orig && b == 0x32;
        check("RTG-SMB-19", "a breakpoint whose condition is false reads its own address and sees the original byte, never 0xC7; "
                            "each false hit is resumed through the step-off with no listener seeing a stop; the third hit stops",
              stopped && seen.size() == 3 && orig && z.sl.paused.size() == 1 && a_reg(*z.d) == 3 &&
                  z.d->registers().PC == 0x8003 && z.f.count(CMD_CONTINUE) == 5 && z.f.count_c7() == 0);
    }
    {
        // Run to Cursor to an address that is also a user breakpoint: one patch, the cursor's stop, the subscription delivered too
        // (each machine in a scope of its own: a wasm stack is 8 MB)
        bool                       stopped = false, same_reason = false, delivered = false, one13 = false;
        {
            Dz z;
            z.d->subscribe(z.a, exec_sub(0x8003));
            z.link->mark();
            z.d->run_to(z.a, 0x8003, MemSpace::cpu());
            stopped         = settle(z);
            const auto t13  = all_13(*z.link, z.link->mark_at);
            one13           = t13.size() == 1 && t13[0] == Triples({{0x8003, 5}});
            delivered       = z.sl.paused.size() == 1 && z.sl.paused[0].matched.size() == 1;
            const auto got  = z.d->state().pause_reason.kind;
            Machine    m;
            m.init(MachineType::ZXN_ISSUE2, prog_loop(0x9000));
            const ClientId mc = m.dbg->attach(Pair::client_info("ref")).value;
            m.dbg->subscribe(mc, exec_sub(0x8003));
            m.dbg->pause(mc);
            m.dbg->run_to(mc, 0x8003, MemSpace::cpu());
            for (int i = 0; i < 400 && !m.dbg->state().paused; ++i) {
                m.emu.run_frame();
                m.dbg->pump(PumpBudget{});
            }
            same_reason = got == m.dbg->state().pause_reason.kind;
        }
        Dz y;
        y.tgt->add_breakpoint(0x8003, PAGE_ANY);
        jnext::dbg::Temporaries t;
        t.count   = 1;
        t.addr[0] = 0x8003;
        y.tgt->resume(t);
        TargetStop ts;
        const bool hit = y.next_stop(ts);
        check("RTG-SMB-20", "Run to Cursor to an address that is also a user breakpoint: one patch in the 13; the target reports a "
                            "Temporary there (page 4); the facade's reason is the local facade's for the same program and the "
                            "user subscription is delivered too",
              stopped && one13 && same_reason && delivered && hit && ts.why == TargetStop::Why::Temporary && ts.page == 4 &&
                  ts.addr == 0x8003);
    }
    {
        LogTap log;
        Dz     z(prog_loop(0x9000), true, [](FakeDezogif& f) { f.async_break = false; f.steps = 0; });
        const auto h = z.d->subscribe(z.a, exec_sub(0x8003));
        z.d->run(z.a);
        for (int i = 0; i < 3; ++i) z.pump();
        z.d->unsubscribe(z.a, h.value);   // the stub does not answer the pause: the removal is queued
        const bool queued = log.count("queued") == 1 && z.f.peek(0x8003) == 0xC7 && z.f.running;
        z.f.steps         = 400;
        for (int i = 0; i < 300; ++i) z.pump();
        check("RTG-SMB-21", "a removal queued while the program runs whose patch fires before the next stop: a Breakpoint stop no "
                            "subscription claims is resumed at once, the facade stays running with no stop reported and the "
                            "second CONTINUE sends no 13",
              queued && z.f.count(CMD_CONTINUE) == 2 && z.f.count(CMD_SET_BREAKPOINTS) == 1 && !z.d->state().paused &&
                  z.sl.paused.empty() && z.f.running && z.f.peek(0x8003) != 0xC7);
    }
    {
        // the link is lost in the middle of a Step Over: the patches cannot be taken out, and the log says how many
        LogTap log;
        Dz     z(prog_spin_call());
        z.d->step_over(z.a);
        for (int i = 0; i < 3; ++i) z.pump();
        z.link->close();
        z.link->mark();
        for (int i = 0; i < 12; ++i) z.pump();
        check("RTG-SMB-28", "the link lost during a Step Over: the target is lost, nothing more is sent, and one warning counts the "
                            "patch (the step's temporary) that stays in the program",
              !z.tgt->connected() && z.link->since() == 0 && log.count("link lost with 1 breakpoint patches") == 1);
    }
    {
        std::vector<int> wire;
        bool             patched = false, clean = false;
        {
            Dz z(prog_spin_call());
            z.d->step_over(z.a);
            for (int i = 0; i < 3; ++i) z.pump();
            patched             = z.f.peek(0x8003) == 0xC7;
            const std::size_t n = z.f.ids.size();
            z.d.reset();
            z.tgt.reset();
            z.f.service();
            wire  = std::vector<int>(z.f.ids.begin() + static_cast<long>(n), z.f.ids.end());
            clean = z.f.count_c7() == 0;
        }
        check("RTG-SMB-29", "disconnecting during a Step Over: the wire is CMD 7, 3, 8, 14 and the close, and the step's temporary is "
                            "out of the program",
              patched && wire == std::vector<int>({CMD_PAUSE, CMD_GET_REGISTERS, CMD_READ_MEM, CMD_RESTORE_MEM, CMD_CLOSE}) && clean);
    }
    {
        // Pause asked while the step-off runs, and the step-off's hit arrives first: the stop is the user's
        Dz z;
        z.d->subscribe(z.a, exec_sub(0x8003));
        z.run_to_stop();
        z.f.steps = 0;
        z.d->run(z.a);
        z.link->mark();
        z.d->pause(z.a);
        z.f.steps          = 400;
        z.f.run_first      = true;
        const bool stopped = settle(z, 200);
        z.f.run_first      = false;
        check("RTG-SMB-30", "a Pause asked while the step off a breakpoint runs, whose one-shot is hit first: the program stops there "
                            "as the user's stop (no second 13, no second CONTINUE) and nothing is left patched",
              stopped && z.d->state().pause_reason.kind == PauseReason::Kind::User && z.d->registers().PC == 0x8006 &&
                  z.link->count_since(CMD_SET_BREAKPOINTS) == 0 && z.link->count_since(CMD_CONTINUE) == 0 &&
                  z.f.count_c7() == 0);
    }
    {
        // a user breakpoint added and removed on the byte a step in flight has patched: the step's patch stays in
        Dz z(prog_spin_call());
        z.d->step_over(z.a);   // temporary 0x8003, the callee spins
        for (int i = 0; i < 3; ++i) z.pump();
        z.link->mark();
        const auto h = z.d->subscribe(z.a, exec_sub(0x8003));
        const auto add_ids = z.ids_since();
        const bool add_ok = z.f.peek(0x8003) == 0xC7 && z.f.running;
        z.link->mark();
        z.d->unsubscribe(z.a, h.value);
        const auto rm_ids = z.ids_since();
        const bool rm_ok = z.f.peek(0x8003) == 0xC7 && z.f.running && z.link->count_since(CMD_RESTORE_MEM) == 0;
        z.link->mark();
        z.d->pause(z.a);
        const bool stopped = settle(z, 200);
        const auto q = quads_of(z.link->last_payload(CMD_RESTORE_MEM));
        check("RTG-SMB-31", "a breakpoint added and then removed while a Step Over runs, on the byte the step patched: each edit is an "
                            "absorbed pause that sends no 13 and no 14 for it (CMD 7, 6), the step's patch stays in the program, and "
                            "the Pause that ends the step restores it once",
              add_ids == std::vector<int>({CMD_PAUSE, CMD_CONTINUE}) && rm_ids == std::vector<int>({CMD_PAUSE, CMD_CONTINUE}) &&
                  add_ok && rm_ok && stopped && q.size() == 1 && has_triple(q, 0x8003, 5) && z.f.count_c7() == 0);
    }
    {
        // a continue from a breakpoint on a CALL into the ROM: the step-off cannot patch the ROM, so it goes after the CALL
        Dz z({0xCD, 0x38, 0x00, 0x18, 0xFE});
        z.tgt->add_breakpoint(0x8000, PAGE_ANY);
        z.link->mark();
        const Result r = z.tgt->resume(jnext::dbg::Temporaries{});
        const auto   t = all_13_early(*z.link, z.link->mark_at);
        check("RTG-SMB-32", "a run from a breakpoint on CALL 0x0038: the step-off's one-shot is the instruction after the CALL (0x8003), "
                            "never the ROM address and never the breakpoint itself",
              r == Result::Ok && t == Triples({{0x8003, 5}}));
    }
    {
        // a breakpoint at the PC on an RST $08: the step-off goes to PC+2 only, for a run and for a Single Step
        const Bytes rst = {0xCF, 0x01, 0x00, 0x18, 0xFE};
        Triples     run_13, step_13;
        {
            Dz y(rst);
            y.tgt->add_breakpoint(0x8000, PAGE_ANY);
            y.link->mark();
            y.tgt->resume(jnext::dbg::Temporaries{});
            run_13 = all_13_early(*y.link, y.link->mark_at);
        }
        {
            Dz y(rst);
            y.tgt->add_breakpoint(0x8000, PAGE_ANY);
            jnext::dbg::Temporaries t;
            t.count   = 1;
            t.addr[0] = 0x0008;   // what the facade asks for a Single Step of an RST $08
            y.link->mark();
            y.tgt->resume(t);
            step_13 = all_13_early(*y.link, y.link->mark_at);
        }
        check("RTG-SMB-33", "a run and a Single Step from a breakpoint on an RST $08: the step-off's 13 holds (PC+2, page+1) only, "
                            "never PC+1 (the esxDOS function byte), the ROM's 0x0008 or the PC",
              run_13 == Triples({{0x8002, 5}}) && step_13 == Triples({{0x8002, 5}}));
    }
    {
        // a Step Over of a CALL into RAM that starts on a breakpoint: the step-off's one-shot is the callee, its stop is
        // absorbed and the re-arm brings back the breakpoint AND the step's own temporary (PC+3)
        Dz z(prog_call());
        z.d->subscribe(z.a, exec_sub(0x8006));
        const bool s1 = z.run_to_stop() && z.d->registers().PC == 0x8006;
        z.link->mark();
        const bool s2  = z.d->step_over(z.a) == Result::Ok && settle(z);
        const auto t13 = all_13(*z.link, z.link->mark_at);
        const auto st  = z.d->state();
        check("RTG-SMB-34", "Step Over of a CALL into RAM from a breakpoint: the first 13 holds the callee (0x8020) and PC+3 (0x8009), "
                            "never the PC; after the absorbed stop the second holds PC+3 and the breakpoint; the step ends as Step "
                            "at 0x8009 with one stop and no 0xC7",
              s1 && s2 && t13.size() == 2 && t13[0].size() == 2 && has_triple(t13[0], 0x8020, 5) && has_triple(t13[0], 0x8009, 5) &&
                  t13[1].size() == 2 && has_triple(t13[1], 0x8009, 5) && has_triple(t13[1], 0x8006, 5) &&
                  st.pause_reason.kind == PauseReason::Kind::Step && z.d->registers().PC == 0x8009 && z.sl.paused.size() == 2 &&
                  z.f.count_c7() == 0);
    }
    {
        // a breakpoint added on the step-off's one-shot byte while the step-off runs is a breakpoint: reported, not absorbed
        Dz z;
        z.d->subscribe(z.a, exec_sub(0x8003));
        z.run_to_stop();
        z.f.steps = 0;
        z.d->run(z.a);   // 13 of the one-shot 0x8006, 6; nothing executes yet
        for (int i = 0; i < 3; ++i) z.pump();
        const int n13 = z.link->count(CMD_SET_BREAKPOINTS);
        z.d->subscribe(z.a, exec_sub(0x8006));
        const bool no13 = z.link->count(CMD_SET_BREAKPOINTS) == n13;
        const int  n6   = z.link->count(CMD_CONTINUE);
        z.f.steps       = 400;
        const bool stopped = settle(z);
        // reported at the first hit: no absorbed stop, no re-arm 13 and no second CONTINUE in between
        const bool direct = z.link->count(CMD_SET_BREAKPOINTS) == n13 && z.link->count(CMD_CONTINUE) == n6;
        check("RTG-SMB-35", "a breakpoint added while a step-off runs, on the one-shot's own byte: the edit sends no 13, the hit is "
                            "reported as a Breakpoint at 0x8006 at the first hit (not absorbed: no re-arm 13, no second 6) and no 0xC7 is left",
              no13 && direct && stopped && z.d->registers().PC == 0x8006 && z.d->state().pause_reason.kind == PauseReason::Kind::Breakpoint &&
                  z.sl.paused.size() == 2 && z.f.count_c7() == 0);
    }
    {
        // the link drops while a CMD 13's reply is in flight: the patches it may have made are all named
        LogTap log;
        Dz     z;
        z.tgt->add_breakpoint(0x8003, PAGE_ANY);
        z.tgt->add_breakpoint(0xA010, 5);
        z.link->close_after_id = CMD_SET_BREAKPOINTS;
        z.tgt->resume(jnext::dbg::Temporaries{});
        for (int i = 0; i < 6; ++i) z.pump();
        check("RTG-SMB-36", "the link lost with a CMD 13 in flight: the target is lost and one warning counts both patches the "
                            "request may have made and names each by address and page",
              !z.tgt->connected() && log.count("link lost with 2 breakpoint patches") == 1 && log.count("0x8003 (page 4)") == 1 &&
                  log.count("0xA010 (page 5)") == 1);
    }
    {
        // a run from a breakpoint at the PC whose step-off stop is absorbed and whose real stop lags (the WiFi link's latency):
        // wait_stop() waits on through the absorbed one (GH #486 real-Next validation); oracle: Target::wait_stop() (target.h)
        Dz z(prog_loop(0x9000));
        z.f.ntf_delay = 3;
        z.tgt->add_breakpoint(0x8000, PAGE_ANY);
        jnext::dbg::Temporaries t;
        t.count   = 1;
        t.addr[0] = 0x8003;
        z.link->mark();
        const auto t0  = g_now;
        const bool res = z.tgt->resume(t) == Result::Ok;
        const bool got = z.tgt->wait_stop();
        const auto dt  = g_now - t0;
        TargetStop ts;
        const bool taken = z.tgt->take_stop(ts);
        check("RTG-SMB-37", "a run from a breakpoint at the PC with the step-off's stop absorbed and the next stop 3 turns late: wait_stop() is true, "
                            "the stop is the Temporary at 0x8003, the link carries two CMD_CONTINUE (step-off, re-arm) and no CMD_PAUSE, "
                            "and less than one response timeout passed",
              res && got && taken && ts.why == TargetStop::Why::Temporary && ts.addr == 0x8003 && z.link->count_since(CMD_CONTINUE) == 2 &&
                  z.link->count_since(CMD_PAUSE) == 0 && dt < cfg().response_timeout);
    }
    {
        // the same, but nothing stops the program after the step-off (NOP at the breakpoint, then JR $): the wait is bounded
        Dz z(Bytes{0x00, 0x18, 0xFE});
        z.f.ntf_delay = 3;
        z.tgt->add_breakpoint(0x8000, PAGE_ANY);
        z.link->mark();
        const bool res = z.tgt->resume(jnext::dbg::Temporaries{}) == Result::Ok;
        const auto t0  = g_now;
        const bool got = z.tgt->wait_stop();
        const auto dt  = g_now - t0;
        check("RTG-SMB-38", "a run from a breakpoint whose step-off stop is absorbed and then runs on with no stop: wait_stop() is false only after "
                            "a whole response timeout (not at the absorb) and within two, the re-arming CMD_CONTINUE sent",
              res && !got && z.link->count_since(CMD_CONTINUE) == 2 && dt >= cfg().response_timeout &&
                  dt < 2 * cfg().response_timeout + std::chrono::milliseconds(500));
    }
    {
        // RTG-LFT: what a lost session left in the stub is offered back on the next connect, and written only when asked
        auto reconnect = [](Dz& z) { return dz_reconnect(z); };
        bool kept = false, asked_none = false, applied = false, declined = false, only_c7 = false;
        {   // the link lost in the middle of a Step Over: the list survives the target, is offered, and restores on a yes
            Dz z(prog_spin_call());
            z.tgt->discard_leftover();
            z.d->step_over(z.a);
            for (int i = 0; i < 3; ++i) z.pump();
            z.link->close();
            for (int i = 0; i < 12; ++i) z.pump();
            const std::uint8_t at = z.f.peek(0x8003);
            z.f.running           = false;
            z.d.reset();
            const bool lost = !z.tgt->connected();
            z.tgt.reset();
            auto t2 = reconnect(z);
            kept    = lost && at == 0xC7 && t2 && t2->leftover_count() == 1 && t2->leftover_text() == "0x8003 (page 4)";
            if (t2) {
                z.link2->mark();
                const int n = t2->restore_leftover();
                applied     = n == 1 && z.f.peek(0x8003) != 0xC7 && t2->leftover_count() == 0 && z.link2->count_since(CMD_RESTORE_MEM) == 1;
                t2->discard_leftover();
            }
        }
        {   // an empty list asks nothing, and a No writes nothing and forgets the list
            Dz z;
            z.tgt->discard_leftover();
            asked_none = z.tgt->leftover_count() == 0;
            DzrpTarget::seed_leftover_for_test(z.tgt->info().link, {DzrpTarget::LeftPatch{0x8003, 4, 0x32, true}});
            z.f.poke(0x8003, 0xC7);
            z.link->mark();
            z.tgt->discard_leftover();
            declined = z.tgt->leftover_count() == 0 && z.link->count_since(CMD_RESTORE_MEM) == 0 && z.f.peek(0x8003) == 0xC7;
            z.f.poke(0x8003, 0x32);
        }
        {   // only a byte that still reads 0xC7 is written; the changed one is left and the rest of the list is spent
            LogTap log;
            Dz     z;
            const std::string key = z.tgt->info().link;
            z.f.poke(0x8003, 0x77);
            z.f.poke(0x8010, 0xC7);
            z.f.poke(0x8020, 0xC7);               // an entry whose original was never read: it must stay a patch
            z.f.poke_page(20, 0x0030, 0xC7);       // page 20 is mapped by no slot of the new session (FF FF 0A 0B 04 05 00 01)
            DzrpTarget::seed_leftover_for_test(key, {DzrpTarget::LeftPatch{0x8003, 4, 0x32, true},
                                                      DzrpTarget::LeftPatch{0x8010, 4, 0x55, true},
                                                      DzrpTarget::LeftPatch{0x8020, 4, 0x00, false},
                                                      DzrpTarget::LeftPatch{0x8030, 20, 0x11, true}});
            z.link->mark();
            const int n = z.tgt->restore_leftover();
            const auto q = quads_of(z.link->last_payload(CMD_RESTORE_MEM));
            only_c7     = n == 1 && z.f.peek(0x8003) == 0x77 && z.f.peek(0x8010) == 0x55 && z.f.peek(0x8020) == 0xC7 &&
                      z.f.peek_page(20, 0x0030) == 0xC7 && q.size() == 1 && has_triple(q, 0x8010, 5) &&
                      z.tgt->leftover_count() == 0 && log.count("reads 0x77") == 1 && log.count("never read") == 1 &&
                      log.count("no slot maps that page") == 1;
        }
        check("RTG-LFT-01", "a link lost in the middle of a Step Over: the patch survives the target, a new session to the same stub "
                            "counts it and names it (0x8003, page 4)",
              kept);
        check("RTG-LFT-02", "restore_leftover() after that connect puts the original back with one CMD 14 and forgets the list",
              applied);
        check("RTG-LFT-03", "an endpoint with no leftover has none to offer, and discard_leftover() writes nothing (no CMD 14, the "
                            "patch stays) and forgets the list",
              asked_none && declined);
        check("RTG-LFT-04", "restore_leftover() writes only a byte that still reads 0xC7 in a page a slot maps: a changed byte, one "
                            "whose original was never read (still 0xC7) and one in an unmapped page (still 0xC7) are left, each "
                            "logged, the CMD 14 names the one byte, and the list is spent",
              only_c7);
    }
    {
        // RTG-LFT-05: a disconnect that cannot pause the program (the stub's PC break is dead) keeps the list too
        LogTap log;
        bool   kept = false;
        {
            Dz z(prog_loop(0x9000), true, [](FakeDezogif& f) { f.async_break = false; f.steps = 0; });
            z.tgt->discard_leftover();
            z.tgt->add_breakpoint(0xA010, 5);
            z.tgt->resume(jnext::dbg::Temporaries{});
            z.tgt->pause();
            for (int i = 0; i < 2600; ++i) z.pump();
            z.d.reset();
            z.tgt.reset();   // pause_dead_: nothing is sent, the patch stays in the program
            z.f.async_break = true;
            auto t2         = dz_reconnect(z);
            kept            = t2 && t2->leftover_count() == 1 && t2->leftover_text() == "0xA010 (page 5)" &&
                   log.count("disconnected with 1 breakpoint patches") == 1;
            if (t2) t2->discard_leftover();
        }
        check("RTG-LFT-05", "a disconnect with the stub's PC break dead leaves the patch in the program and keeps it for the next "
                            "connect: a new session to the same stub counts one and names it (0xA010, page 5)",
              kept);
    }
}

// ==============================================================================================
// RSRC - a program's sources over the wire (GH #519)
//
// Oracle: the reference machine's LOCAL facade on the same z88dk fixture, and the fixture values
// source_debug_test pins (SRCDBG-Z88-01: master/sccz80-debug has 19 symbols, 46 lines, main.c:19
// at $8CB8, main at $8C92; SRCSTEP-02: master/sdcc-banked-run has banked.c:5 at $C000 in page 20).
// ==============================================================================================

namespace {

namespace fs = std::filesystem;

std::string fixture_dir() { return std::string(JNEXT_Z88DK_FIXTURE_DIR) + "/master/"; }

/// A copy of a fixture directory (without its section binaries when `bins` is false), the program
/// loaded in a reference and a served machine, `pre_both` applied to both and `pre_srv` to the
/// served one, then the remote connected.
struct Fx {
    std::string dir;
    std::string nex;
    Pair        p;
    static std::string copy(const char* name, bool bins) {
        std::string d = (fs::temp_directory_path() / ("jnext_rsrc_" + std::string(name) + "_" +
                                                       std::to_string(::getpid()) + "_" + std::to_string(counter()++)))
                            .string();
        fs::remove_all(d);
        fs::create_directories(d);
        // A name with a '/' carries its version directory ("v2.4/sccz80-debug"); a bare one is under master/.
        const std::string src = std::string(name).find('/') != std::string::npos
                                    ? std::string(JNEXT_Z88DK_FIXTURE_DIR) + "/" + name
                                    : fixture_dir() + name;
        for (const auto& e : fs::directory_iterator(src)) {
            if (!bins && e.path().extension() == ".bin") continue;
            fs::copy_file(e.path(), fs::path(d) / e.path().filename());
        }
        return d;
    }
    static int& counter() { static int c = 0; return c; }
    Fx(const char* name, bool bins = true, const std::function<void(Emulator&)>& pre_both = {},
       const std::function<void(Emulator&)>& pre_srv = {}, const std::vector<int>& mask = {})
        : dir(copy(name, bins)), nex(dir + "/prog.nex"), p(prog_loop(0x9000), false) {
        p.mask_ids = mask;
        emulator_apply_load(p.ref.emu, nex, false);
        emulator_apply_load(p.srv.emu, nex, false);
        if (pre_both) { pre_both(p.ref.emu); pre_both(p.srv.emu); }
        if (pre_srv) pre_srv(p.srv.emu);
        p.connect_remote();
    }
    ~Fx() { std::error_code ec; fs::remove_all(dir, ec); }
};

void map_page20(Emulator& e) {
    e.nextreg().write(0x56, 20);
    e.nextreg().write(0x57, 21);
}

std::string where(const Debugger& d, uint16_t addr) {
    const auto* l = d.source_location(addr);
    return l ? l->file + ":" + std::to_string(l->line) : std::string("-");
}

std::string where_in(const Debugger& d, MemSpace s, uint16_t addr) {
    const auto* l = d.source_location(s, addr);
    return l ? l->file + ":" + std::to_string(l->line) : std::string("-");
}

size_t page_count(const std::vector<SourceMap::CodeSpan>& spans) {
    std::vector<uint16_t> pages;
    for (const auto& c : spans)
        if (c.space.kind == MemSpace::Kind::Page &&
            std::find(pages.begin(), pages.end(), c.space.index) == pages.end())
            pages.push_back(c.space.index);
    return pages.size();
}

}  // namespace

static void rsrc_rows_a() {
    {
        Fx f("sccz80-debug");
        const auto rr = f.p.ref.dbg->load_program_sidecars(f.nex);
        const auto r  = f.p.remote->load_program_sidecars(f.nex);
        bool same = r.sources == rr.sources && r.symbols == rr.symbols;
        const SourceMap& rm = f.p.ref.dbg->source_map();
        size_t ranges = 0;
        for (const std::string& file : rm.files())
            for (const auto& fr : rm.file_ranges(file)) {
                ++ranges;
                for (const uint16_t a : {static_cast<uint16_t>(fr.lo), static_cast<uint16_t>(fr.hi_excl - 1)}) {
                    same = same && where_in(*f.p.remote, fr.space, a) == where_in(*f.p.ref.dbg, fr.space, a);
                    same = same && where(*f.p.remote, a) == where(*f.p.ref.dbg, a);
                }
            }
        bool sym = f.p.remote->symbols().size() == f.p.ref.dbg->symbols().size();
        sym = sym && f.p.remote->lookup(0x8C92) == f.p.ref.dbg->lookup(0x8C92);
        check("RSRC-01", "master/sccz80-debug: the sidecars on the remote are the reference's (19 symbols, 46 lines, attached) "
                         "and every line range resolves, by space and by address, as in the local session",
              r.symbols == 19 && r.sources == rr.sources && r.sources > 0 && same && ranges > 0 && sym &&
                  f.p.remote->source_map_status().state == Debugger::SourceMapStatus::State::Attached &&
                  where(*f.p.remote, 0x8CB8) == "main.c:19",
              "sym=" + std::to_string(r.symbols) + " src=" + std::to_string(r.sources) + " ref " +
                  std::to_string(rr.symbols) + "/" + std::to_string(rr.sources) + " same=" + std::to_string(same) +
                  " ranges=" + std::to_string(ranges) + " symeq=" + std::to_string(sym) + " (" + std::to_string(f.p.remote->symbols().size()) + "/" +
                  std::to_string(f.p.ref.dbg->symbols().size()) + ") at=" +
                  where(*f.p.remote, 0x8CB8) + " | " + r.problem);
    }
    {
        Fx f("sdcc-banked-run", true, map_page20);
        const auto rr = f.p.ref.dbg->load_program_sidecars(f.nex);
        const auto r  = f.p.remote->load_program_sidecars(f.nex);
        const bool at = where(*f.p.remote, 0xC000) == "banked.c:5" && where(*f.p.ref.dbg, 0xC000) == "banked.c:5" &&
                        f.p.remote->source_page(0xC000) == MemSpace::page(20) &&
                        f.p.ref.dbg->source_page(0xC000) == MemSpace::page(20);
        Fx g("sdcc-banked-run", true, [](Emulator& e) { e.nextreg().write(0x56, 0); });
        (void)g.p.ref.dbg->load_program_sidecars(g.nex);
        (void)g.p.remote->load_program_sidecars(g.nex);
        const bool off = where(*g.p.remote, 0xC000) == where(*g.p.ref.dbg, 0xC000) &&
                         where(*g.p.remote, 0xC000) != "banked.c:5";
        check("RSRC-02", "master/sdcc-banked-run: with page 20 in slot 6 both resolve $C000 to banked.c:5 in Page{20}; with "
                         "slot 6 on page 0 both give the same (other) answer",
              rr.sources > 0 && r.sources == rr.sources && at && off, where(*f.p.remote, 0xC000));
    }
    {
        Fx f("sccz80-debug");
        bool ram_eq = true, saw_rom = false, saw_ram = false, rom_ok = true;
        const auto rs = f.p.remote->mmu_slots();
        for (int s = 0; s < 8; ++s) {
            const uint16_t a = static_cast<uint16_t>(s << 13);
            if (rs[static_cast<size_t>(s)].is_rom) {
                saw_rom = true;
                rom_ok = rom_ok && f.p.remote->source_page(a) == MemSpace::cpu() &&
                         f.p.ref.dbg->source_page(a).kind == MemSpace::Kind::Rom;
            } else {
                saw_ram = true;
                ram_eq = ram_eq && f.p.remote->source_page(a) == f.p.ref.dbg->source_page(a) &&
                         f.p.remote->effective_page(a) == f.p.ref.dbg->effective_page(a);
            }
        }
        check("RSRC-03", "every slot: a RAM slot's source_page and effective_page equal the reference's; a ROM slot is cpu() on the "
                         "remote and Rom{k} locally; FetchOverlays is unavailable on the remote and served locally",
              saw_ram && saw_rom && ram_eq && rom_ok &&
                  !f.p.remote->why_unavailable(Capability::FetchOverlays).empty() &&
                  f.p.ref.dbg->why_unavailable(Capability::FetchOverlays).empty());
    }
    {
        Fx f("sccz80-debug", true, [](Emulator& e) { e.port().out(0x00E3, 0x80); });
        const MemSpace local = f.p.ref.dbg->source_page(0x0000);
        check("RSRC-04", "DivMMC mapped (port 0xE3 bit 7): the local source_page($0000) is the DivMMC identity, the remote's is "
                         "cpu() (the documented divergence: the target sends the slot's page only)",
              local.kind != MemSpace::Kind::Rom && local.kind != MemSpace::Kind::Cpu &&
                  f.p.remote->source_page(0x0000) == MemSpace::cpu(),
              std::to_string(static_cast<int>(local.kind)));
    }
}

static void rsrc_rows_b() {
    const auto line_stop = [](Fx& f, const char* expr, const uint8_t want_bank1, bool& same_pc, uint16_t& pc,
                              bool& cmd_ok) {
        (void)f.p.ref.dbg->load_program_sidecars(f.nex);
        (void)f.p.remote->load_program_sidecars(f.nex);
        jnext::dbg::Subscription like;
        like.kind = EventKind::Execute;
        f.p.link->mark();
        const auto g  = f.p.remote->subscribe_source_line(f.p.ra, expr, like);
        const auto gr = f.p.ref.dbg->subscribe_source_line(f.p.rc, expr, like);
        const std::optional<Bytes> plo = f.p.link->last_payload(CMD_ADD_BREAKPOINT);
        const Bytes* pl = plo ? &*plo : nullptr;
        cmd_ok = g.status == Result::Ok && gr.status == Result::Ok && pl && pl->size() > 2 &&
                 (*pl)[2] == want_bank1 && f.p.link->count_since(CMD_ADD_BREAKPOINT) == 1;
        const bool a = f.p.remote_run_to_stop();
        const bool b = f.p.ref_run_to_stop();
        pc      = f.p.remote->registers().PC;
        same_pc = a && b && pc == f.p.ref.dbg->registers().PC &&
                  f.p.remote->state().pause_reason.kind == PauseReason::Kind::Breakpoint &&
                  f.p.ref.dbg->state().pause_reason.kind == PauseReason::Kind::Breakpoint;
    };
    {
        Fx f("sccz80-debug");
        bool same = false, cmd = false;
        uint16_t pc = 0;
        line_stop(f, "main.c:19", 5, same, pc, cmd);   // page 4: DZRP's bank+1 is 5
        check("RSRC-05", "a line breakpoint main.c:19 goes out page-qualified (CMD_ADD_BREAKPOINT bank+1 = the start's page + 1) and "
                         "both machines stop at the same address with a Breakpoint",
              cmd && same && where(*f.p.remote, pc) == "main.c:19", "pc=" + std::to_string(pc));
    }
    {
        Fx f("sdcc-banked-run", true, map_page20);
        bool same = false, cmd = false;
        uint16_t pc = 0;
        line_stop(f, "banked.c:5", 21, same, pc, cmd);
        check("RSRC-06", "a line breakpoint banked.c:5 (page 20) goes out as bank+1 21 and both machines stop at $C000 with page "
                         "20 mapped",
              cmd && same && pc == 0xC000 && f.p.remote->effective_page(0xC000) == 20 &&
                  f.p.ref.dbg->effective_page(0xC000) == 20,
              "pc=" + std::to_string(pc));
    }
    {
        Fx f("sdcc-banked-run", true, map_page20);
        const size_t want_pages = [&] {
            (void)f.p.ref.dbg->load_program_sidecars(f.nex);
            return page_count(f.p.ref.dbg->source_map().code_spans());
        }();
        LogTap tap;
        f.p.link->mark();
        const auto r = f.p.remote->load_program_sidecars(f.nex);
        check("RSRC-10", "master/sdcc-banked-run with its section binaries: attached, the log says the target's code matches, and "
                         "it costs at most one round trip per page holding code on top of the connect burst",
              r.sources > 0 && r.problem.empty() && tap.count("the target's code matches") == 1 && want_pages >= 2 &&
                  f.p.link->rounds <= 1 + want_pages,
              std::to_string(f.p.link->rounds) + " rounds, " + std::to_string(want_pages) + " pages | " + r.problem);
    }
    {
        Fx f("sdcc-banked-run", false, map_page20, [](Emulator& e) {
            e.mmu().write(0xC000, static_cast<uint8_t>(e.mmu().read(0xC000) ^ 0xFF));
        });
        const auto r = f.p.remote->load_program_sidecars(f.nex);
        check("RSRC-11", "without section binaries the NEX alone judges: the first byte of banked.c:5 changed on the target refuses "
                         "the sources and symbols, names P14+$0000 with both bytes, and no line shows at $C000",
              r.sources == -1 && r.symbols == -1 && r.problem.find("P14+$0000") != std::string::npos &&
                  r.problem.find("target $") != std::string::npos && where(*f.p.remote, 0xC000) == "-",
              r.problem);
    }
}

static void rsrc_rows_c() {
    {
        // Every code range of sccz80-debug: its last byte flipped on the served machine is a mismatch.
        std::vector<SourceMap::CodeSpan> spans;
        {
            Fx f("sccz80-debug", false);
            (void)f.p.ref.dbg->load_program_sidecars(f.nex);
            spans = f.p.ref.dbg->source_map().code_spans();
        }
        size_t refused = 0;
        for (const auto& c : spans) {
            const uint16_t last = static_cast<uint16_t>(std::min<uint32_t>(c.hi_excl, (c.lo & 0xE000u) + 0x2000u) - 1);
            Fx f("sccz80-debug", false, {}, [last](Emulator& e) {
                e.mmu().write(last, static_cast<uint8_t>(e.mmu().read(last) ^ 0xFF));
            });
            const auto r = f.p.remote->load_program_sidecars(f.nex);
            refused += r.sources == -1 && r.problem.find("is not the build these sources describe") != std::string::npos;
        }
        check("RSRC-12", "every code range of master/sccz80-debug: its last byte flipped on the target is a mismatch each time",
              !spans.empty() && refused == spans.size(), std::to_string(refused) + "/" + std::to_string(spans.size()));
    }
    {
        // A byte in a data or bss line range is not a mismatch. $8F0A is `data_stdio`'s line (sccz80-debug's
        // prog.map: `__ASM_LINE_8832_..._zxn_crt_2easm_2em4 = $8F0A ; addr, local, , zxn_crt_asm_m4, data_stdio`).
        const uint16_t data_at = 0x8F0A;
        bool mapped = false;   // the byte is on a mapped line
        {
            Fx f("sccz80-debug", false);
            (void)f.p.ref.dbg->load_program_sidecars(f.nex);
            mapped = f.p.ref.dbg->source_location(MemSpace::page(4), data_at) != nullptr;
        }
        Fx f("sccz80-debug", false, {}, [](Emulator& e) {
            e.mmu().write(data_at, static_cast<uint8_t>(e.mmu().read(data_at) ^ 0xFF));
        });
        const auto r = f.p.remote->load_program_sidecars(f.nex);
        check("RSRC-13", "a byte of a data or bss line range changed on the target is not a mismatch (a running program writes "
                         "it): the map attaches",
              mapped && r.sources > 0 && r.sources == f.p.ref.dbg->load_program_sidecars(f.nex).sources,
              "mapped=" + std::to_string(mapped) + " src=" + std::to_string(r.sources) + " | " + r.problem);
    }
    {
        Fx f("sdcc-banked-run", false, map_page20, [](Emulator& e) {
            uint8_t* from = e.mmu().nr_page_ptr(20);
            std::memcpy(e.mmu().nr_page_ptr(22), from, 8192);
            std::memset(from, 0, 8192);
        });
        const auto r = f.p.remote->load_program_sidecars(f.nex);
        check("RSRC-14", "page 20's bytes moved to page 22 and page 20 cleared on the target: a mismatch naming P14",
              r.sources == -1 && r.problem.find("P14+") != std::string::npos,
              "src=" + std::to_string(r.sources) + " | " + r.problem);
    }
    {
        Fx f("sdcc-banked-run", true, [](Emulator& e) { e.nextreg().write(0x56, 0); });
        const auto rr = f.p.ref.dbg->load_program_sidecars(f.nex);
        const auto r  = f.p.remote->load_program_sidecars(f.nex);
        check("RSRC-15", "slot 6 remapped to page 0 with page 20's bytes intact is not a mismatch (the match reads the page, not "
                         "the slot) and no line shows at $C000 on either machine",
              rr.sources > 0 && r.sources == rr.sources && where(*f.p.remote, 0xC000) == "-" &&
                  where(*f.p.ref.dbg, 0xC000) == "-",
              r.problem);
    }
    {
        Fx f("sdcc-banked-run", true, map_page20, [](Emulator& e) {
            e.mmu().write(0xC000, static_cast<uint8_t>(e.mmu().read(0xC000) ^ 0xFF));
        });
        const auto side = f.p.remote->load_program_sidecars(f.nex);
        const auto no   = f.p.remote->load_source_map(f.dir + "/prog.map", false, false, false);
        const auto yes  = f.p.remote->load_source_map(f.dir + "/prog.map", true, false, false);
        check("RSRC-16", "the confirm path over the wire: the sidecar load is refused, the hand load is refused with identity false, "
                         "and accepting it attaches and banked.c:5 resolves",
              side.sources == -1 && no.count < 0 && no.identity.has_value() && !*no.identity && yes.count > 0 &&
                  where(*f.p.remote, 0xC000) == "banked.c:5",
              no.error + " | " + yes.error);
    }
}

// ==============================================================================================
// RTG-STEP - instruction stepping over a remote jnext by temporary breakpoints (GH #516, R2.4)
// ==============================================================================================
//
// Oracle: the same verbs on the REFERENCE machine through its LOCAL facade (two identical
// machines, DI, the same fixture). Every row compares, after each step, all Core registers, the
// fixture's RAM, the stack page, the eight slots and the pause reason's kind.

static constexpr std::uint16_t STEP_END = 0x807A;   // the fixture's closing `JR $`

/// Both machines get the bytes (before the target connects).
static void put(Pair& p, std::uint16_t addr, std::initializer_list<std::uint8_t> b) {
    std::uint16_t a = addr;
    for (std::uint8_t v : b) {
        p.ref.emu.mmu().write(a, v);
        p.srv.emu.mmu().write(a, v);
        ++a;
    }
}

/// The step fixture: every instruction class a step must land after, in one straight path.
static void load_step_fixture(Pair& p) {
    put(p, 0x8000, {0x3E, 0x05, 0xC6, 0x03, 0x06, 0x03, 0x10, 0xFE});               // LD A,5 / ADD A,3 / LD B,3 / DJNZ $
    put(p, 0x8008, {0xAF, 0x20, 0x05, 0x28, 0x02, 0x00, 0x00});                      // XOR A / JR NZ (no) / JR Z (yes)
    put(p, 0x800F, {0xC2, 0x00, 0x81, 0xCA, 0x15, 0x80});                            // JP NZ (no) / JP Z (yes)
    put(p, 0x8015, {0xCD, 0x00, 0x81, 0xC4, 0x00, 0x81, 0xCC, 0x00, 0x81});          // CALL / CALL NZ / CALL Z
    put(p, 0x801E, {0x21, 0x30, 0x80, 0xE9});                                        // LD HL,8030 / JP (HL)
    put(p, 0x8030, {0xDD, 0x21, 0x38, 0x80, 0xDD, 0xE9});                            // LD IX,8038 / JP (IX)
    put(p, 0x8038, {0xFD, 0x21, 0x3E, 0x80, 0xFD, 0xE9});                            // LD IY,803E / JP (IY)
    put(p, 0x803E, {0x21, 0x00, 0x90, 0x11, 0x10, 0x90, 0x01, 0x04, 0x00, 0xED, 0xB0});   // LDIR, BC=4
    put(p, 0x8049, {0x01, 0x08, 0x00, 0x21, 0x00, 0x90, 0x3E, 0x77, 0xED, 0xB1});    // CPIR (A=0x77 at 0x9003)
    put(p, 0x8053, {0xC5, 0xE5, 0xE3, 0xE1, 0xD1});                                  // PUSH BC / PUSH HL / EX (SP),HL / POP HL / POP DE
    put(p, 0x8058, {0xCD, 0x20, 0x81});                                              // CALL 8120 (DD C9)
    put(p, 0x805B, {0xAF, 0xCD, 0x30, 0x81});                                        // XOR A / CALL 8130 (RET NZ, RET Z)
    put(p, 0x805F, {0xED, 0x91, 0x14, 0xE3, 0xED, 0x30, 0xED, 0x8A, 0x12, 0x34, 0xC1, 0xED, 0x27, 0x0F});   // NEXTREG, MUL, PUSH nn, POP, TEST
    put(p, 0x806D, {0xED, 0x91, 0x50, 0x0A, 0x21, 0x10, 0x00, 0x36, 0x3C, 0x23, 0x36, 0xC9});   // RAM in slot 0; handler INC A : RET
    put(p, 0x8079, {0xD7, 0x18, 0xFE});                                              // RST 10 / JR $
    // 0x807A is `JR $` (the END): the RST above sits at 0x8079
    put(p, 0x8100, {0xCD, 0x40, 0x81, 0x3C, 0xC9});                                  // sub: CALL 8140 / INC A / RET
    put(p, 0x8120, {0xDD, 0xC9});                                                    // DD RET
    put(p, 0x8130, {0xC0, 0xC8});                                                    // RET NZ / RET Z
    put(p, 0x8140, {0x04, 0xC9});                                                    // nested: INC B / RET
    put(p, 0x9003, {0x77});
}

/// Constructed with a short response timeout and frames inside the waits.
struct StepPair {
    Pair p;
    explicit StepPair(const Bytes& code = {0x00}, bool esxdos = false, int timeout_ms = 100)
        : p(code, false, MachineType::ZXN_ISSUE2, esxdos) {
        p.run_in_hook = true;
        p.ccfg.response_timeout = milliseconds(timeout_ms);
    }
    void go() { p.connect_remote(); }
};

// A frame run inside the client's own wait (the rig's stand-in for the remote process running on its
// own) can end a verb's CONTINUE before the facade's pump has seen the stop, so "paused" counts only
// after two consecutive ticks have both ended paused.
static bool settle_remote(Pair& p, int max = 3000) {
    for (int i = 0; i < max; ++i) {
        p.tick();
        if (!p.remote->state().paused) continue;
        p.tick();
        if (p.remote->state().paused) return true;
    }
    return false;
}
static bool settle_ref(Pair& p, int max = 3000) {
    for (int i = 0; i < max; ++i) {
        if (p.ref.dbg->state().paused) return true;
        p.ref_tick();
    }
    return p.ref.dbg->state().paused;
}

enum StepVerb { V_INTO, V_OVER, V_OUT, V_RUNTO };

/// One verb on both sides, settled; Ok on both and both stopped.
static bool step_both(Pair& p, StepVerb v, std::string& why, std::uint16_t addr = 0) {
    Result a = Result::Ok, b = Result::Ok;
    switch (v) {
        case V_INTO: a = p.remote->step_into(p.ra); b = p.ref.dbg->step_into(p.rc); break;
        case V_OVER: a = p.remote->step_over(p.ra); b = p.ref.dbg->step_over(p.rc); break;
        case V_OUT:  a = p.remote->step_out(p.ra);  b = p.ref.dbg->step_out(p.rc);  break;
        case V_RUNTO: a = p.remote->run_to(p.ra, addr); b = p.ref.dbg->run_to(p.rc, addr); break;
    }
    if (a != Result::Ok || b != Result::Ok) {
        why = "remote " + std::to_string(static_cast<int>(a)) + " ref " + std::to_string(static_cast<int>(b));
        return false;
    }
    const bool sr = settle_remote(p), sf = settle_ref(p);
    if (!sr || !sf) {
        why = std::string("did not stop: ") + (sr ? "" : "remote ") + (sf ? "" : "ref");
        return false;
    }
    return true;
}

/// Registers, RAM of the fixture and the stack page, the slots and the reason's kind: equal.
static bool same_state(Pair& p, std::string& why) {
    if (!regs_equal(p.remote->registers(), p.ref.dbg->registers())) {
        char b[96];
        std::snprintf(b, sizeof b, "registers: remote PC %04X SP %04X, ref PC %04X SP %04X",
                      p.remote->registers().PC, p.remote->registers().SP, p.ref.dbg->registers().PC,
                      p.ref.dbg->registers().SP);
        why = b;
        return false;
    }
    static const std::pair<std::uint16_t, std::size_t> regions[] = {{0x8000, 0x180}, {0x9000, 0x40}, {0xFE00, 0x200}};
    for (const auto& r : regions) {
        std::vector<std::uint8_t> a(r.second), b(r.second);
        p.remote->peek(MemSpace::cpu(), r.first, r.second, a.data());
        p.ref.dbg->peek(MemSpace::cpu(), r.first, r.second, b.data());
        if (a != b) {
            why = "memory at " + std::to_string(r.first);
            return false;
        }
    }
    const auto rs = p.remote->mmu_slots();
    const auto fs = p.ref.dbg->mmu_slots();
    for (std::size_t i = 0; i < 8; ++i)
        if (rs[i].nr_page != fs[i].nr_page) {
            why = "slot " + std::to_string(i);
            return false;
        }
    if (p.remote->state().pause_reason.kind != p.ref.dbg->state().pause_reason.kind) {
        why = "reason " + std::to_string(static_cast<int>(p.remote->state().pause_reason.kind)) + " vs " +
              std::to_string(static_cast<int>(p.ref.dbg->state().pause_reason.kind));
        return false;
    }
    return true;
}

/// Single Step both until the PC reaches `pc` (or the step budget runs out).
static bool goto_pc(Pair& p, std::uint16_t pc, std::string& why) {
    int same = 0;   // DJNZ $ stays on its PC three times; more than that is a step that did not happen
    std::uint16_t last = 0xFFFF;
    for (int i = 0; i < 400; ++i) {
        const std::uint16_t here = p.remote->registers().PC;
        if (here == pc && p.ref.dbg->registers().PC == pc) return true;
        same = here == last ? same + 1 : 0;
        last = here;
        if (same > 4) {
            why = "the remote step did not advance from " + std::to_string(here);
            return false;
        }
        if (!step_both(p, V_INTO, why)) return false;
    }
    why = "never reached " + std::to_string(pc);
    return false;
}

/// The fixture's classes, each a PC a step must have been taken at.
static const std::uint16_t STEP_CLASSES[] = {
    0x8000,   // LD
    0x8002,   // ALU
    0x8006,   // DJNZ
    0x8009,   // JR cc not taken
    0x800B,   // JR cc taken
    0x800F,   // JP cc not taken
    0x8012,   // JP cc taken
    0x8015,   // CALL nn
    0x8104,   // RET
    0x8018,   // CALL cc (one way)
    0x801B,   // CALL cc (the other)
    0x8021,   // JP (HL)
    0x8034,   // JP (IX)
    0x803C,   // JP (IY)
    0x8047,   // LDIR
    0x8051,   // CPIR
    0x8053,   // PUSH
    0x8055,   // EX (SP),HL
    0x8057,   // POP
    0x8120,   // DD-prefixed RET
    0x8130,   // RET cc not taken
    0x8131,   // RET cc taken
    0x805F,   // NEXTREG
    0x8063,   // MUL
    0x8065,   // PUSH nn
    0x806A,   // TEST
    0x8079,   // RST to a RAM handler
};

static void step_rows() {
    {   // Single Step over the whole fixture
        StepPair sp;
        load_step_fixture(sp.p);
        sp.go();
        std::string why;
        bool ok = true;
        std::vector<std::uint16_t> seen;
        for (int i = 0; i < 400 && ok; ++i) {
            const std::uint16_t pc = sp.p.ref.dbg->registers().PC;
            seen.push_back(pc);
            if (pc == STEP_END) break;
            ok = step_both(sp.p, V_INTO, why) && same_state(sp.p, why);
        }
        std::size_t covered = 0, wanted = 0;
        for (std::uint16_t c : STEP_CLASSES) {
            ++wanted;
            if (std::find(seen.begin(), seen.end(), c) != seen.end()) ++covered;
        }
        check("RTG-STEP-01", "Single Step over the whole fixture (every class in the coverage list): registers, RAM, stack, "
                             "slots and reason equal to the local step after every instruction",
              ok && sp.p.remote->registers().PC == STEP_END && covered == wanted,
              why + " covered " + std::to_string(covered) + "/" + std::to_string(wanted) + " steps " +
                  std::to_string(seen.size()));
    }
    {   // Step Over at every instruction
        StepPair sp;
        load_step_fixture(sp.p);
        sp.go();
        std::string why;
        bool ok = true;
        int n = 0;
        for (; n < 400 && ok; ++n) {
            if (sp.p.ref.dbg->registers().PC == STEP_END) break;
            ok = step_both(sp.p, V_OVER, why) && same_state(sp.p, why);
        }
        check("RTG-STEP-02", "Step Over at every instruction (a CALL runs its subroutine, DJNZ its loop, the rest is a Single "
                             "Step): equal to the local step after every one",
              ok && sp.p.remote->registers().PC == STEP_END, why + " n=" + std::to_string(n));
    }
    {   // Step Out
        StepPair sp;
        load_step_fixture(sp.p);
        sp.go();
        std::string why;
        bool ok = goto_pc(sp.p, 0x8140, why);
        ok = ok && step_both(sp.p, V_OUT, why) && same_state(sp.p, why);
        const std::uint16_t first = sp.p.remote->registers().PC;
        ok = ok && step_both(sp.p, V_OUT, why) && same_state(sp.p, why);
        const std::uint16_t second = sp.p.remote->registers().PC;
        check("RTG-STEP-03", "Step Out from inside the nested subroutine and from the outer one: both land on the return "
                             "address (0x8103, then 0x8018) with Step, as the local Step Out does",
              ok && first == 0x8103 && second == 0x8018 &&
                  sp.p.remote->state().pause_reason.kind == PauseReason::Kind::Step,
              why + " first " + std::to_string(first) + " second " + std::to_string(second));
    }
    {   // Run to Cursor
        StepPair sp;
        load_step_fixture(sp.p);
        sp.go();
        std::string why;
        bool ok = true;
        bool kinds = true;
        for (std::uint16_t a : {std::uint16_t(0x8008), std::uint16_t(0x8100), std::uint16_t(0x8063)}) {
            ok = ok && step_both(sp.p, V_RUNTO, why, a) && same_state(sp.p, why);
            const auto st = sp.p.remote->state();
            kinds = kinds && st.pause_reason.kind == PauseReason::Kind::RunTo && st.pause_reason.addr == a &&
                    sp.p.remote->registers().PC == a;
        }
        check("RTG-STEP-04", "Run to Cursor to three addresses (after the DJNZ loop, inside a subroutine, further on): RunTo "
                             "at that address on both, state equal",
              ok && kinds, why);
    }
    {   // a user breakpoint at the successor
        int into_remote = 0, into_ref = 0, over_remote = 0, over_ref = 0;
        std::string why;
        bool ok = true;
        {
            StepPair sp;
            load_step_fixture(sp.p);
            sp.go();
            jnext::dbg::Subscription s = exec_sub(0x8002);
            s.condition = [&](const jnext::dbg::Event&, const Debugger&) { ++into_remote; return false; };
            sp.p.remote->subscribe(sp.p.ra, s);
            s.condition = [&](const jnext::dbg::Event&, const Debugger&) { ++into_ref; return false; };
            sp.p.ref.dbg->subscribe(sp.p.rc, s);
            ok = step_both(sp.p, V_INTO, why) && same_state(sp.p, why) &&
                 sp.p.remote->state().pause_reason.kind == PauseReason::Kind::Step;
        }
        {
            StepPair sp;
            load_step_fixture(sp.p);
            sp.go();
            ok = ok && goto_pc(sp.p, 0x8015, why);
            jnext::dbg::Subscription s = exec_sub(0x8018);
            s.condition = [&](const jnext::dbg::Event&, const Debugger&) { ++over_remote; return false; };
            sp.p.remote->subscribe(sp.p.ra, s);
            s.condition = [&](const jnext::dbg::Event&, const Debugger&) { ++over_ref; return false; };
            sp.p.ref.dbg->subscribe(sp.p.rc, s);
            ok = ok && step_both(sp.p, V_OVER, why) && same_state(sp.p, why) &&
                 sp.p.remote->state().pause_reason.kind == PauseReason::Kind::Step;
        }
        check("RTG-STEP-05", "a user breakpoint at the successor: Step on both; its condition is evaluated 0 times by a Single "
                             "Step and once by a Step Over, on the remote exactly as on the reference",
              ok && into_remote == 0 && into_ref == 0 && over_remote == 1 && over_ref == 1,
              why + " " + std::to_string(into_remote) + std::to_string(into_ref) + std::to_string(over_remote) +
                  std::to_string(over_ref));
    }
    {   // a user breakpoint inside a stepped-over CALL
        StepPair sp;
        load_step_fixture(sp.p);
        sp.go();
        std::string why;
        bool ok = goto_pc(sp.p, 0x8015, why);
        const auto a = sp.p.remote->subscribe(sp.p.ra, exec_sub(0x8103));
        const auto b = sp.p.ref.dbg->subscribe(sp.p.rc, exec_sub(0x8103));
        ok = ok && a.status == Result::Ok && b.status == Result::Ok && step_both(sp.p, V_OVER, why) &&
             same_state(sp.p, why) && sp.p.remote->registers().PC == 0x8103;
        const bool named = !sp.p.rl.paused.empty() && sp.p.rl.paused.back().matched.size() == 1 &&
                           sp.p.rl.paused.back().matched[0].event_id == a.value && !sp.p.refl.paused.empty() &&
                           sp.p.refl.paused.back().matched.size() == 1 &&
                           sp.p.refl.paused.back().matched[0].event_id == b.value;
        sp.p.remote->unsubscribe(sp.p.ra, a.value);
        sp.p.ref.dbg->unsubscribe(sp.p.rc, b.value);
        const bool quiet = sp.p.both_run_quiet(40);   // the old step target (0x8018) stops neither
        check("RTG-STEP-06", "a user breakpoint inside a stepped-over CALL stops both there, equal state, naming the "
                             "subscription; the next Run does not stop at the old step target",
              ok && named && quiet, why + " ok=" + std::to_string(ok) + " named=" + std::to_string(named) +
                                        " quiet=" + std::to_string(quiet));
    }
    {   // stepping from a PC with a breakpoint
        StepPair sp;
        load_step_fixture(sp.p);
        sp.go();
        std::string why;
        sp.p.remote->subscribe(sp.p.ra, exec_sub(0x8000));
        sp.p.ref.dbg->subscribe(sp.p.rc, exec_sub(0x8000));
        bool ok = step_both(sp.p, V_INTO, why) && same_state(sp.p, why) && sp.p.remote->registers().PC == 0x8002;
        StepPair sq;
        load_step_fixture(sq.p);
        sq.go();
        sq.p.remote->subscribe(sq.p.ra, exec_sub(0x8000));
        sq.p.ref.dbg->subscribe(sq.p.rc, exec_sub(0x8000));
        ok = ok && step_both(sq.p, V_OVER, why) && same_state(sq.p, why) && sq.p.remote->registers().PC == 0x8002;
        check("RTG-STEP-07", "stepping from a PC that holds a user breakpoint advances one instruction on both (Single Step and "
                             "Step Over)",
              ok, why);
    }
    {   // the wire
        StepPair sp;
        load_step_fixture(sp.p);
        sp.go();
        std::string why;
        bool ok = goto_pc(sp.p, 0x8009, why);
        sp.p.link->mark();
        const Result r1 = sp.p.remote->step_into(sp.p.ra);
        const int c1 = sp.p.link->count_since(CMD_CONTINUE);
        const int pz1 = sp.p.link->count_since(CMD_PAUSE);   // a step that completes needs no timeout pause
        const auto q1 = sp.p.link->last_payload(CMD_CONTINUE);
        const Bytes pay1 = q1 ? *q1 : Bytes{};
        const int bp1 = sp.p.link->count_since(CMD_ADD_BREAKPOINT);
        settle_remote(sp.p);
        sp.p.ref.dbg->step_into(sp.p.rc);
        ok = ok && goto_pc(sp.p, 0x8015, why);
        sp.p.link->mark();
        const Result r2 = sp.p.remote->step_over(sp.p.ra);
        const int c2 = sp.p.link->count_since(CMD_CONTINUE);
        const auto q2 = sp.p.link->last_payload(CMD_CONTINUE);
        const Bytes pay2 = q2 ? *q2 : Bytes{};
        const int bp2 = sp.p.link->count_since(CMD_ADD_BREAKPOINT);
        const bool w1 = r1 == Result::Ok && c1 == 1 && pay1.size() == 11 && pay1[0] == 1 && pay1[1] == 0x0B &&
                        pay1[2] == 0x80 && pay1[3] == 1 && pay1[4] == 0x10 && pay1[5] == 0x80 && bp1 == 0 && pz1 == 0;
        const bool w2 = r2 == Result::Ok && c2 == 1 && pay2.size() == 11 && pay2[0] == 1 && pay2[1] == 0x18 &&
                        pay2[2] == 0x80 && pay2[3] == 0 && bp2 == 0;
        check("RTG-STEP-08", "the wire: a Single Step at JR NZ,+5 writes exactly one CMD_CONTINUE of 11 bytes carrying both "
                             "temporaries (0x800B, 0x8010); a Step Over at CALL one with bp1 = pc+3 and bp2 off; no "
                             "CMD_ADD_BREAKPOINT for either, and a completed Single Step sends no CMD_PAUSE",
              ok && w1 && w2, why + " c1=" + std::to_string(c1) + " n1=" + std::to_string(pay1.size()) + " c2=" +
                                  std::to_string(c2) + " n2=" + std::to_string(pay2.size()));
    }
    {   // DI : HALT
        StepPair sp({0xF3, 0x76, 0x18, 0xFE}, false, 100);
        sp.go();
        std::string why;
        bool ok = step_both(sp.p, V_INTO, why);            // DI
        ok = ok && sp.p.remote->registers().PC == 0x8001;
        ok = ok && step_both(sp.p, V_INTO, why);            // HALT: the remote waits, times out, pauses
        const auto st = sp.p.remote->state();
        bool warned = false;
        for (const auto& l : sp.p.rl.logs) warned = warned || l.find("did not complete") != std::string::npos;
        check("RTG-STEP-09", "DI : HALT: the remote Single Step times out, sends CMD_PAUSE and lands on the HALT with Step, "
                             "where the local step lands",
              ok && sp.p.remote->registers().PC == 0x8001 && sp.p.ref.dbg->registers().PC == 0x8001 &&
                  st.pause_reason.kind == PauseReason::Kind::Step && warned && sp.p.link->count(CMD_PAUSE) >= 1,
              why);
    }
    {   // EI : HALT, the documented divergence: the handler runs before the remote step ends
        StepPair sp({0xED, 0x91, 0x50, 0x0A, 0x3E, 0x04, 0x32, 0x38, 0x00, 0x3E, 0xC9, 0x32, 0x39, 0x00, 0xED, 0x56,
                     0xFB, 0x76, 0x18, 0xFE});
        sp.go();
        std::string why;
        bool ok = goto_pc(sp.p, 0x8011, why);
        const unsigned b0 = sp.p.remote->registers().BC >> 8;
        ok = ok && step_both(sp.p, V_INTO, why);   // HALT: the local step enters the halt and stays on it
        const std::uint16_t ref_first = sp.p.ref.dbg->registers().PC;
        const unsigned b_remote = sp.p.remote->registers().BC >> 8;
        ok = ok && sp.p.ref.dbg->step_into(sp.p.rc) == Result::Ok;   // the second local step runs the halt out
        const std::uint16_t ref_second = sp.p.ref.dbg->registers().PC;
        const unsigned b_ref = sp.p.ref.dbg->registers().BC >> 8;
        check("RTG-STEP-10", "EI : HALT with an IM 1 handler in RAM (INC B : RET): the documented divergence, both sides "
                             "pinned: the local steps enter the halt (0x8011) and then land on the handler's first "
                             "instruction (0x0038), the remote runs the handler to completion and lands on the byte "
                             "after the HALT in one step",
              ok && ref_first == 0x8011 && ref_second == 0x0038 && sp.p.remote->registers().PC == 0x8012 &&
                  b_remote == b0 + 1 && b_ref == b0,
              why + " ref " + std::to_string(ref_first) + "/" + std::to_string(ref_second) + " remote PC " +
                  std::to_string(sp.p.remote->registers().PC));
    }
    {   // JP (C)
        StepPair sp({0xED, 0x98, 0x18, 0xFE});
        sp.go();
        sp.p.link->mark();
        const Result r = sp.p.remote->step_into(sp.p.ra);
        const int sent = sp.p.link->count_since(CMD_CONTINUE);
        const Result l = sp.p.ref.dbg->step_into(sp.p.rc);
        bool refused_logged = false;
        for (const auto& x : sp.p.rl.logs) refused_logged = refused_logged || x.find("STEP REFUSED") != std::string::npos;
        check("RTG-STEP-11", "JP (C): the remote step is RefusedUnavailable and no CMD_CONTINUE is written; the local step "
                             "executes it",
              r == Result::RefusedUnavailable && sent == 0 && l == Result::Ok && refused_logged &&
                  sp.p.remote->state().paused);
    }
    {   // Step Out over a subroutine that never returns
        StepPair sp({0xCD, 0x10, 0x80, 0x18, 0xFE, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x18, 0xFE});
        sp.go();
        std::string why;
        bool ok = goto_pc(sp.p, 0x8010, why);
        sp.p.link->mark();
        const Result r = sp.p.remote->step_out(sp.p.ra);
        for (int i = 0; i < 30; ++i) sp.p.tick();
        // By return address (R3.4): the subroutine was entered by CALL 8010, so the walk finds the frame and the step is ONE
        // CMD_CONTINUE whose first temporary is the return address 0x8003.
        const auto cont = sp.p.link->last_payload(CMD_CONTINUE);
        const bool iterating = sp.p.link->count_since(CMD_CONTINUE) == 1 && cont && cont->size() >= 3 && (*cont)[0] == 1 &&
                               ((*cont)[1] | ((*cont)[2] << 8)) == 0x8003;
        sp.p.remote->pause(sp.p.ra);
        for (int i = 0; i < 20 && !sp.p.remote->state().paused; ++i) sp.p.tick();
        for (int i = 0; i < 5; ++i) sp.p.tick();
        sp.p.link->mark();
        for (int i = 0; i < 10; ++i) sp.p.tick();
        check("RTG-STEP-12", "Step Out over a subroutine that never returns sends ONE CMD_CONTINUE carrying the return address 0x8003 and "
                             "no other while it runs; pause() ends it with User and no CMD_CONTINUE is written after the stop",
              ok && r == Result::Ok && iterating && sp.p.remote->state().paused &&
                  sp.p.remote->state().pause_reason.kind == PauseReason::Kind::User &&
                  sp.p.link->count_since(CMD_CONTINUE) == 0,
              why + " r=" + std::to_string(static_cast<int>(r)) + " iterating=" + std::to_string(iterating) +
                  " paused=" + std::to_string(sp.p.remote->state().paused) + " kind=" +
                  std::to_string(static_cast<int>(sp.p.remote->state().pause_reason.kind)) + " late=" +
                  std::to_string(sp.p.link->count_since(CMD_CONTINUE)));
    }
    {   // the verbs on a running remote
        StepPair sp;
        sp.go();
        sp.p.remote->run(sp.p.ra);
        sp.p.tick();
        sp.p.link->mark();
        const Result r[] = {sp.p.remote->step_into(sp.p.ra), sp.p.remote->step_over(sp.p.ra),
                            sp.p.remote->step_out(sp.p.ra), sp.p.remote->run_to(sp.p.ra, 0x9000)};
        check("RTG-STEP-13", "the four verbs on a running remote: RefusedRunning and nothing written",
              r[0] == Result::RefusedRunning && r[1] == Result::RefusedRunning && r[2] == Result::RefusedRunning &&
                  r[3] == Result::RefusedRunning && sp.p.link->since() == 0);
    }
    {   // esxDOS RST $08
        StepPair sp({0xCF, 0x9A, 0x00, 0x18, 0xFE}, true);
        sp.go();
        std::string why;
        const bool ok = step_both(sp.p, V_OVER, why) && same_state(sp.p, why);
        check("RTG-STEP-14", "Step Over of RST $08 : DEFB $9A (the esxDOS stand-in armed on both): both land on pc+2, after the "
                             "function byte",
              ok && sp.p.remote->registers().PC == 0x8002 && sp.p.ref.dbg->registers().PC == 0x8002, why);
    }
    {   // notifications
        StepPair sp;
        load_step_fixture(sp.p);
        sp.go();
        std::string why;
        bool ok = true;
        auto verb = [&](StepVerb v, std::uint16_t addr) {
            const std::size_t before = sp.p.rl.paused.size();
            const std::size_t fbefore = sp.p.refl.paused.size();
            ok = ok && step_both(sp.p, v, why, addr);
            sp.p.tick();
            sp.p.ref_tick();
            // The remote pushes exactly one Paused per verb; the reference pushes one for Over, Out and Run to
            // Cursor (a local Single Step pushes none: RTG-STEP-19).
            const std::size_t want_ref = v == V_INTO ? 0 : 1;
            ok = ok && sp.p.rl.paused.size() - before == 1 && sp.p.refl.paused.size() - fbefore == want_ref;
            if (!ok) why += " verb " + std::to_string(static_cast<int>(v)) + " paused delta " +
                            std::to_string(sp.p.rl.paused.size() - before) + " ref " +
                            std::to_string(sp.p.refl.paused.size() - fbefore);
        };
        verb(V_INTO, 0);
        ok = ok && goto_pc(sp.p, 0x8015, why);
        verb(V_OVER, 0);
        ok = ok && goto_pc(sp.p, 0x8140, why);
        verb(V_OUT, 0);
        verb(V_RUNTO, 0x8063);
        check("RTG-STEP-15", "every completed step pushes exactly one Paused to the remote facade's client, and the same count "
                             "as the reference for Step Over, Step Out (over several iterations) and Run to Cursor",
              ok, why);
    }
    {   // a false-condition user breakpoint inside a stepped-over CALL
        int remote_evals = 0, ref_evals = 0;
        StepPair sp;
        load_step_fixture(sp.p);
        sp.go();
        std::string why;
        bool ok = goto_pc(sp.p, 0x8015, why);
        jnext::dbg::Subscription s = exec_sub(0x8103);
        s.condition = [&](const jnext::dbg::Event&, const Debugger&) { ++remote_evals; return false; };
        sp.p.remote->subscribe(sp.p.ra, s);
        s.condition = [&](const jnext::dbg::Event&, const Debugger&) { ++ref_evals; return false; };
        sp.p.ref.dbg->subscribe(sp.p.rc, s);
        ok = ok && step_both(sp.p, V_OVER, why) && same_state(sp.p, why);
        check("RTG-STEP-16", "a false-condition user breakpoint inside a stepped-over CALL: both land after the CALL, and the "
                             "condition was evaluated the same number of times",
              ok && sp.p.remote->registers().PC == 0x8018 && remote_evals == ref_evals && remote_evals == 1,
              why + " " + std::to_string(remote_evals) + "/" + std::to_string(ref_evals));
    }
    {   // the divergence of a long prefix chain: the local step stops at each slot, the remote lands at the end
        Bytes code(75, 0xDD);   // 70 DD, then LD IX,0x1234 : JR $
        const std::uint8_t tail[5] = {0x21, 0x34, 0x12, 0x18, 0xFE};
        std::copy(tail, tail + 5, code.begin() + 70);
        StepPair sp(code);
        sp.go();
        std::string why;
        const bool ok = step_both(sp.p, V_INTO, why);
        check("RTG-STEP-17", "a chain of 70 DD prefixes before LD IX,nn: the remote Single Step lands after the whole "
                             "instruction (0x8049), the local one at the end of the core's first slot (0x8041); both pinned",
              ok && sp.p.remote->registers().PC == 0x8049 && sp.p.ref.dbg->registers().PC == 0x8041,
              why + " remote " + std::to_string(sp.p.remote->registers().PC) + " ref " +
                  std::to_string(sp.p.ref.dbg->registers().PC));
    }
    {   // a watchpoint hit by the stepped instruction
        bool ok = true;
        std::string why;
        bool watch_both = true;
        for (int use_over = 0; use_over < 2; ++use_over) {
            StepPair sp({0x3E, 0x2A, 0x32, 0x00, 0x90, 0x18, 0xFE});   // LD A,42 : LD (9000),A : JR $
            sp.go();
            sp.p.remote->subscribe(sp.p.ra, mem_sub(0x9000, 0x9000, Access::Write));
            sp.p.ref.dbg->subscribe(sp.p.rc, mem_sub(0x9000, 0x9000, Access::Write));
            ok = ok && step_both(sp.p, V_INTO, why) && same_state(sp.p, why);
            ok = ok && step_both(sp.p, use_over ? V_OVER : V_INTO, why) && same_state(sp.p, why);
            watch_both = watch_both && sp.p.remote->state().pause_reason.kind == PauseReason::Kind::Watch &&
                         sp.p.ref.dbg->state().pause_reason.kind == PauseReason::Kind::Watch;
        }
        StepPair sq({0xCD, 0x10, 0x80, 0x18, 0xFE, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x3E, 0x2A, 0x32, 0x00, 0x90, 0xC9});
        sq.go();
        sq.p.remote->subscribe(sq.p.ra, mem_sub(0x9000, 0x9000, Access::Write));
        sq.p.ref.dbg->subscribe(sq.p.rc, mem_sub(0x9000, 0x9000, Access::Write));
        ok = ok && step_both(sq.p, V_OVER, why) && same_state(sq.p, why);
        check("RTG-STEP-18", "a watchpoint hit by the stepped instruction: a Single Step and a non-call Step Over report Watch on "
                             "both sides, and a Step Over of a CALL whose body hits it reports the same kind on both",
              ok && watch_both, why);
    }
    {   // the one notification difference: a local Single Step on a paused machine pushes no Paused
        StepPair sp;
        load_step_fixture(sp.p);
        sp.go();
        std::string why;
        const std::size_t r0 = sp.p.rl.paused.size(), f0 = sp.p.refl.paused.size();
        const bool ok = step_both(sp.p, V_INTO, why);
        sp.p.tick();
        sp.p.ref_tick();
        check("RTG-STEP-19", "pinned divergence: a remote Single Step pushes one Paused, the local Single Step on a paused "
                             "machine pushes none (no paused edge, no resume generation)",
              ok && sp.p.rl.paused.size() - r0 == 1 && sp.p.refl.paused.size() - f0 == 0, why);
    }
    {   // a user breakpoint at a Step Out iteration's landing ends the Step Out
        StepPair sp;
        load_step_fixture(sp.p);
        sp.go();
        std::string why;
        bool ok = goto_pc(sp.p, 0x8100, why);
        const auto a = sp.p.remote->subscribe(sp.p.ra, exec_sub(0x8103));
        const auto b = sp.p.ref.dbg->subscribe(sp.p.rc, exec_sub(0x8103));
        ok = ok && a.status == Result::Ok && b.status == Result::Ok && step_both(sp.p, V_OUT, why) &&
             same_state(sp.p, why);
        check("RTG-STEP-20", "a user breakpoint at the landing of a Step Out iteration (inside the routine) ends the Step Out "
                             "there on both sides",
              ok && sp.p.remote->registers().PC == 0x8103 && sp.p.ref.dbg->registers().PC == 0x8103, why);
    }
    {   // the Paused of a remote stop carries the landing, with no register read before it
        StepPair sp;
        load_step_fixture(sp.p);
        sp.go();
        sp.p.remote->run_to(sp.p.ra, 0x8008);
        const bool stopped = settle_remote(sp.p);
        const auto& rp = sp.p.rl.paused;
        const bool run_to_ok = stopped && !rp.empty() && rp.back().reason.kind == PauseReason::Kind::RunTo &&
                               rp.back().reason.addr == 0x8008 && rp.back().pc == 0x8008;
        StepPair sq;
        load_step_fixture(sq.p);
        sq.go();
        const std::size_t before = sq.p.rl.paused.size();
        sq.p.remote->step_into(sq.p.ra);
        sq.p.tick();
        const auto& rq = sq.p.rl.paused;
        const bool step_ok = rq.size() - before == 1 && rq.back().pc == 0x8002 &&
                             rq.back().reason.kind == PauseReason::Kind::Step;
        check("RTG-STEP-21", "the Paused pushed at the end of a remote Run to Cursor and of a remote Single Step carries the "
                             "landing's PC and the verb's reason (RunTo at its address, Step), with no register read before it",
              run_to_ok && step_ok);
    }
    {   // a stackless-NMI RETN is stepped to NR 0xC3:0xC2
        StepPair sp({0xED, 0x45, 0x18, 0xFE});
        for (Machine* m : {&sp.p.ref, &sp.p.srv}) {
            m->emu.nextreg().write(0xC0, 0x08);
            m->emu.nextreg().write(0xC2, 0x00);
            m->emu.nextreg().write(0xC3, 0x82);
            m->emu.cpu().set_stackless_retn_active_for_load(true);
        }
        sp.go();
        std::string why;
        const bool ok = step_both(sp.p, V_INTO, why) && same_state(sp.p, why);
        check("RTG-STEP-22", "a RETN with the stackless-NMI latch active is stepped remotely to NR 0xC3:0xC2 (0x8200), as the "
                             "reference lands",
              ok && sp.p.remote->registers().PC == 0x8200 && sp.p.ref.dbg->registers().PC == 0x8200, why);
    }
    {   // SES-01 pause ownership across a remote step
        StepPair sp;
        load_step_fixture(sp.p);
        sp.go();
        // The pausing client (A2) is not the earliest attached one, so the heir the detach picks tells
        // "the pause's origin" from "the first client".
        const ClientId ra2 = sp.p.remote->attach(Pair::client_info("A2")).value;
        const ClientId fa2 = sp.p.ref.dbg->attach(Pair::client_info("A2")).value;
        sp.p.remote->pause(ra2);
        sp.p.ref.dbg->pause(fa2);
        const ClientId rb = sp.p.remote->attach(Pair::client_info("B")).value;
        const ClientId fb = sp.p.ref.dbg->attach(Pair::client_info("B")).value;
        const Result r1 = sp.p.remote->step_into(rb);
        const Result r2 = sp.p.ref.dbg->step_into(fb);
        sp.p.remote->detach(rb);
        sp.p.ref.dbg->detach(fb);
        sp.p.tick();
        sp.p.ref_tick();
        const auto rs = sp.p.remote->state();
        const auto fs = sp.p.ref.dbg->state();
        check("RTG-STEP-23", "client A2 pauses, client B single-steps and detaches: the machine stays paused and passes to A2 (the "
                             "pause's origin, not the first client), on the remote as on the reference",
              r1 == Result::Ok && r2 == Result::Ok && rs.paused && fs.paused && rs.pause_reason.by == ra2 &&
                  fs.pause_reason.by == fa2 && ra2 != sp.p.ra);
    }
    {   // the capability table needs CMD_PAUSE for the two step capabilities
        Scripted s([](Script& sc) { sc.bitfield = bitfield_of(jnext_ids_without({7})); });
        check("RTG-STEP-24", "a remote that does not serve CMD_PAUSE gets no InstructionStep and no RunToCursor, each with the "
                             "command named; Run is still served",
              !s.d->capabilities().has(Capability::InstructionStep) && !s.d->capabilities().has(Capability::RunToCursor) &&
                  s.d->why_unavailable(Capability::InstructionStep) == "the remote does not serve CMD_PAUSE" &&
                  s.d->why_unavailable(Capability::RunToCursor) == "the remote does not serve CMD_PAUSE" &&
                  s.d->capabilities().has(Capability::Run));
    }
    {   // the link is lost during a Single Step
        StepPair sp;
        load_step_fixture(sp.p);
        sp.go();
        sp.p.kill_when_running = true;
        const Result r = sp.p.remote->step_into(sp.p.ra);
        bool timeout_warned = false;
        for (const auto& l : sp.p.rl.logs) timeout_warned = timeout_warned || l.find("did not complete") != std::string::npos;
        for (int i = 0; i < 5; ++i) sp.p.srv.dbg->pump(PumpBudget{});
        check("RTG-STEP-25", "the link lost during a remote Single Step: the step is Unsupported, the target is no longer "
                             "connected, its capabilities are empty with a reason, no timeout pause is attempted (nor logged) "
                             "and no temporary stays armed on the served machine",
              r == Result::Unsupported && !timeout_warned && sp.p.link->count_since(CMD_PAUSE) == 0 && !sp.p.tgt->connected() && !sp.p.remote->capabilities().has(Capability::Run) &&
                  !sp.p.remote->why_unavailable(Capability::Run).empty() &&
                  sp.p.srv.dbg->subscriptions(true).empty(),
              "r=" + std::to_string(static_cast<int>(r)) + " connected=" + std::to_string(sp.p.tgt->connected()) +
                  " run=" + std::to_string(sp.p.remote->capabilities().has(Capability::Run)) + " subs=" +
                  std::to_string(sp.p.srv.dbg->subscriptions(true).size()));
    }
}


// ── RCV: C values on a target without PhysicalMemory (R3.5, GH #521) ─────────────────────────────────
//
// Oracle: the LOCAL facade over the same program at the same stop with its call-stack tracker emptied (SRCDBG-CVAL-11's "no
// tracker" answers: the stop's own frame bases from the entry bytes and the saved frame pointers), and the tracked local
// facade where the two agree. Fixtures: master/{sccz80,sdcc,80cc}-cvars (vars.c) and master/sccz80-cvars-banked (bk.c, bdata
// in Page{20}), the values vars.c computes (SRCDBG-CVAL-07: at line 41 t 122, acc 345, b -5, k 120; big 100000, g_int -5).

static void clear_ints(Emulator& e) {
    Z80Registers r = e.cpu().get_registers();
    r.IFF1 = r.IFF2 = 0;   // the served machine has no ROM: a RST 38 would run away
    e.cpu().set_registers(r);
}

/// A fixture run to `pc` on both sides, the sidecars loaded. `tracked` keeps the reference's call-stack tracker; else it is emptied.
struct Rcv {
    std::unique_ptr<Fx> f;
    std::string         err;
    Rcv(const char* name, std::uint16_t pc, bool tracked, const std::vector<int>& mask = {}, bool via_main = false) {
        f = std::make_unique<Fx>(name, true, clear_ints, std::function<void(Emulator&)>{}, mask);
        f->p.run_in_hook = true;
        const auto rr = f->p.ref.dbg->load_program_sidecars(f->nex);
        const auto r  = f->p.remote->load_program_sidecars(f->nex);
        if (rr.sources <= 0 || r.sources <= 0) err = "sidecars: " + r.problem + " | " + rr.problem;
        else if (via_main && !step_both(f->p, V_RUNTO, err, 0x8CC8)) err = "run to main: " + err;
        // a breakpoint in a page is qualified with the page its slot shows when it is set: page 20 goes in slot 6 first
        else if (via_main && (f->p.remote->set_mmu_slot(f->p.ra, 6, 20) != Result::Ok || f->p.ref.dbg->set_mmu_slot(f->p.rc, 6, 20) != Result::Ok))
            err = "slot 6 not set";
        // the banked trampoline turns interrupts on and this machine has no ROM: a RST 38 would run away (SRCDBG-CVAL-37 clears them at the entry)
        else if (via_main && !step_both(f->p, V_RUNTO, err, 0xC005)) err = "run to bk_sum: " + err;
        else if (via_main && (clear_ints(f->p.srv.emu), clear_ints(f->p.ref.emu), false)) {}
        else if (!step_both(f->p, V_RUNTO, err, pc)) {
            const auto rg = f->p.ref.dbg->registers();
            const auto mg = f->p.remote->registers();
            char b[200];
            std::snprintf(b, sizeof b, " ref PC %04X SP %04X slot6 %d paused %d | remote PC %04X SP %04X", rg.PC, rg.SP,
                          static_cast<int>(f->p.ref.dbg->mmu_slots()[6].nr_page), f->p.ref.dbg->state().paused, mg.PC, mg.SP);
            err = "run to " + std::to_string(pc) + ": " + err + b;
        }
        else if (!tracked) f->p.ref.emu.call_stack().clear();
    }
    Debugger& remote() { return *f->p.remote; }
    Debugger& ref() { return *f->p.ref.dbg; }
};

static bool same_rows(const std::vector<Debugger::CValueRow>& a, const std::vector<Debugger::CValueRow>& b, const std::string& what,
                      std::string& why) {
    if (a.size() != b.size()) {
        why = what + ": " + std::to_string(a.size()) + " rows vs " + std::to_string(b.size());
        return false;
    }
    for (size_t i = 0; i < a.size(); ++i)
        if (a[i].name != b[i].name || a[i].path != b[i].path || a[i].ok != b[i].ok || a[i].value != b[i].value ||
            a[i].why != b[i].why || a[i].notes != b[i].notes || a[i].type != b[i].type) {
            why = what + " row " + a[i].name + ": '" + a[i].value + "'/" + a[i].why + " vs '" + b[i].value + "'/" + b[i].why;
            return false;
        }
    return true;
}

/// c_frames, every frame's locals and the globals of `a` and `b` equal; `how` and `note` compared only when `strict`.
static bool same_c(Debugger& a, Debugger& b, bool strict, std::string& why) {
    const auto fa = a.c_frames();
    const auto fb = b.c_frames();
    if (fa.size() != fb.size()) {
        why = "frames: " + std::to_string(fa.size()) + " vs " + std::to_string(fb.size());
        return false;
    }
    for (size_t i = 0; i < fa.size(); ++i) {
        const auto& x = fa[i];
        const auto& y = fb[i];
        const bool line = x.line.has_value() == y.line.has_value() &&
                          (!x.line || (x.line->file == y.line->file && x.line->line == y.line->line));
        // an older frame's pc: the tracker keeps the CALL's address, the stack chain the return address - 1 (inside the call)
        const bool pc_ok = strict || i == 0 ? x.pc.address == y.pc.address
                                            : x.pc.address >= y.pc.address && x.pc.address - y.pc.address <= 2;
        if (x.function != y.function || !(x.pc.space == y.pc.space) || !pc_ok || x.fp != y.fp ||
            x.floor != y.floor || !line || (strict && (x.how != y.how || x.note != y.note))) {
            char b[200];
            std::snprintf(b, sizeof b, "frame %zu: fn %d/%d pc %04X/%04X fp %04X/%04X floor %04X/%04X line %d/%d how %d/%d", i, x.function,
                          y.function, x.pc.address, y.pc.address, x.fp, y.fp, x.floor, y.floor, x.line ? x.line->line : -1,
                          y.line ? y.line->line : -1, static_cast<int>(x.how), static_cast<int>(y.how));
            why = b;
            return false;
        }
    }
    for (size_t k = 0; k < fa.size(); ++k) {
        const auto la = a.c_locals(k);
        const auto lb = b.c_locals(k);
        if (la.ok != lb.ok || (strict && la.why != lb.why)) {
            why = "locals " + std::to_string(k) + ": " + la.why + " | " + lb.why;
            return false;
        }
        if (!same_rows(la.rows, lb.rows, "locals " + std::to_string(k), why)) return false;
    }
    return same_rows(a.c_globals(), b.c_globals(), "globals", why);
}

static std::string row_value(const std::vector<Debugger::CValueRow>& rows, const char* name) {
    for (const auto& r : rows)
        if (r.name == name) return r.ok ? r.value : "!" + r.why;
    return "?";
}

/// `all`: sum's acc and k and main's big as well (zsdcc keeps them in registers it reports as optimised out).
static bool spots(Debugger& d, bool all, std::string& why) {
    const auto l = d.c_locals(0).rows;
    const auto m = d.c_locals(1).rows;
    const auto g = d.c_globals();
    const bool ok = row_value(l, "t") == "122" && row_value(l, "b") == "-5" && row_value(g, "g_int") == "-5" &&
                    (!all || (row_value(m, "big") == "100000" && row_value(l, "acc") == "345" && row_value(l, "k") == "120 'x'"));
    if (!ok)
        why = "t " + row_value(l, "t") + " acc " + row_value(l, "acc") + " b " + row_value(l, "b") + " k " + row_value(l, "k") +
              " big " + row_value(m, "big") + " g_int " + row_value(g, "g_int");
    return ok;
}

static void rcv_rows() {
    {   // RCV-01
        Rcv o("sccz80-cvars", 0x8D3E, false);
        Rcv t("sccz80-cvars", 0x8D3E, true);
        std::string w1, w2, w3, w4;
        const bool vs_ref = o.err.empty() && same_c(o.remote(), o.ref(), true, w1);
        const bool vs_tracked = t.err.empty() && same_c(o.remote(), t.ref(), false, w2);
        const bool sp = spots(o.remote(), true, w3);
        const bool nframes = o.err.empty() && o.remote().c_frames().size() >= 2;   // sum, main and the C runtime's own: 3, as the local facade's
        check("RCV-01", "master/sccz80-cvars at vars.c:41 ($8D3E): the remote's c_frames, c_locals of both frames and c_globals equal "
                        "the local facade's no-tracker answers row by row, and the tracked local ones in every field but `how`; "
                        "t 122, acc 345, b -5, k 120, big 100000, g_int -5",
              vs_ref && vs_tracked && sp && nframes,
              o.err + t.err + " | " + w1 + " | " + w2 + " | " + w3 + " | frames " + std::to_string(o.err.empty() ? o.remote().c_frames().size() : 0));
    }
    {   // RCV-02
        Rcv o("sdcc-cvars", 0x8C97, false);
        std::string w1, w3;
        const bool vs_ref = o.err.empty() && same_c(o.remote(), o.ref(), true, w1);
        const bool sp = o.err.empty() && spots(o.remote(), false, w3);
        check("RCV-02", "master/sdcc-cvars at sum's body ($8C97, IX frames): the remote equals the no-tracker local answers and the "
                        "spot values",
              vs_ref && sp, o.err + " | " + w1 + " | " + w3);
    }
    {   // RCV-03
        Rcv o("80cc-cvars", 0x8DC6, false);
        Rcv t("80cc-cvars", 0x8DC6, true);
        std::string w1, w2;
        const bool vs_ref = o.err.empty() && same_c(o.remote(), o.ref(), true, w1);
        // the tracked local facade knows main's frame; the style change (80cc) leaves it Unknown on the no-tracker path
        const auto tf = t.err.empty() ? t.ref().c_frames() : std::vector<Debugger::CFrame>{};
        const auto rf = o.err.empty() ? o.remote().c_frames() : std::vector<Debugger::CFrame>{};
        const auto tst = t.err.empty() ? t.ref().variables() : nullptr;
        const bool tracked_main = tst && tf.size() >= 2 && tf[1].function >= 0 &&
                                  tst->functions()[static_cast<size_t>(tf[1].function)].name == "main" &&
                                  tf[1].how == Debugger::CFrame::Base::Tracked && t.ref().c_locals(1).ok;
        const bool diverges = tracked_main && !rf.empty() && rf.size() >= 2 && rf[1].how == Debugger::CFrame::Base::Unknown &&
                              rf[1].note.find("keeps its frame differently") != std::string::npos && !o.remote().c_locals(1).ok;
        check("RCV-03", "master/80cc-cvars at $8DC6: frames and values equal the no-tracker local answers; frame 1 (main) is Unknown "
                        "with the 80cc style-change note and its locals are refused (the documented divergence from the tracked facade)",
              vs_ref && diverges, o.err + t.err + " | " + w1 + " | " + w2 + " | frames " + std::to_string(rf.size()) +
                                      (rf.size() > 1 ? " note: " + rf[1].note : ""));
    }
    {   // RCV-04
        Rcv o("sccz80-cvars-banked", 0xC04C, false, {}, true);
        Rcv t("sccz80-cvars-banked", 0xC04C, true, {}, true);
        std::string w1;
        const bool vs_ref = o.err.empty() && same_c(o.remote(), o.ref(), true, w1);
        const auto fr = o.err.empty() ? o.remote().c_frames() : std::vector<Debugger::CFrame>{};
        const auto st = o.err.empty() ? o.remote().variables() : nullptr;
        const bool f0 = !fr.empty() && st && fr[0].function >= 0 &&
                        st->functions()[static_cast<size_t>(fr[0].function)].name == "bk_sum" &&
                        fr[0].pc.space == MemSpace::page(20);
        // divergence 4: the tracked facade knows main (it saw the banked call); the remote's chain stops at the trampoline
        const auto tf = t.err.empty() ? t.ref().c_frames() : std::vector<Debugger::CFrame>{};
        const auto tst = t.err.empty() ? t.ref().variables() : nullptr;
        size_t mi = tf.size();
        for (size_t i = 0; i < tf.size() && tst; ++i)
            if (tf[i].function >= 0 && tst->functions()[static_cast<size_t>(tf[i].function)].name == "main") mi = i;
        const auto nolocal = o.err.empty() && mi < tf.size() ? o.remote().c_locals(mi) : Debugger::CLocalsResult{};
        check("RCV-04", "master/sccz80-cvars-banked at $C04C: frame 0 is bk_sum in Page{20}, its locals and the globals equal the "
                        "no-tracker local answers; the tracked local facade has main in a frame the remote does not reach, and the "
                        "remote's c_locals of that index says there is no such frame",
              vs_ref && f0 && mi < tf.size() && mi >= fr.size() && !nolocal.ok &&
                  nolocal.why.find("no frame " + std::to_string(mi)) != std::string::npos,
              o.err + t.err + " | " + w1 + " | remote " + std::to_string(fr.size()) + " frames, tracked " + std::to_string(tf.size()) +
                  ", main at " + std::to_string(mi) + " | " + nolocal.why);
    }
    {   // RCV-05
        Rcv o("sccz80-cvars", 0x8D3E, false);
        jnext::dbg::CNewValue nv;
        nv.text = "7";
        const auto wr = o.err.empty() ? o.remote().write_c_value(o.f->p.ra, 0, "t", nv) : Debugger::CWriteResult{};
        const auto wf = o.err.empty() ? o.ref().write_c_value(o.f->p.rc, 0, "t", nv) : Debugger::CWriteResult{};
        std::uint8_t b = 0;
        if (o.err.empty() && wr.where.kind == Debugger::CWhere::Kind::Cpu)
            (void)o.f->p.srv.dbg->peek(MemSpace::cpu(), wr.where.cpu, 1, &b);
        check("RCV-05", "write_c_value(0, \"t\", 7) at the RCV-01 stop: Ok on the remote and the local facade, the served machine's "
                        "byte at the slot is 7, read back 7 on both",
              o.err.empty() && wr.ok() && wf.ok() && b == 7 && wr.value == "7" && wf.value == "7" && wr.where.cpu == wf.where.cpu,
              o.err + " | " + wr.why + " | " + wf.why + " | " + wr.value);
    }
    {   // RCV-06
        Rcv o("sccz80-cvars", 0x8D53, false);
        Rcv t("sccz80-cvars", 0x8D53, true);
        std::string w1, w2;
        const bool vs_ref = o.err.empty() && same_c(o.remote(), o.ref(), true, w1);
        const auto fr = o.err.empty() ? o.remote().c_frames() : std::vector<Debugger::CFrame>{};
        const auto ft = t.err.empty() ? t.ref().c_frames() : std::vector<Debugger::CFrame>{};
        const bool fp = !fr.empty() && !ft.empty() && fr[0].fp == ft[0].fp &&
                        fr[0].fp == static_cast<std::uint16_t>(o.remote().registers().SP - 2);
        check("RCV-06", "master/sccz80-cvars at $8D53 (the RET after l_debug_pop_frame): equal to the no-tracker local answers, and "
                        "frame 0's base is SP-2 and the tracked facade's",
              vs_ref && fp, o.err + t.err + " | " + w1 + " | " + w2);
    }
    {   // RCV-10
        Rcv o("sccz80-cvars", 0x8D3E, false, {CMD_READ_BANK_MEM, CMD_WRITE_BANK_MEM, CMD_READ_MEM_BLOCKS});
        std::string w1, w3;
        const bool no_phys = o.err.empty() && !o.remote().capabilities().has(Capability::PhysicalMemory);
        const bool vs_ref = o.err.empty() && same_c(o.remote(), o.ref(), true, w1);
        const bool sp = o.err.empty() && spots(o.remote(), true, w3);
        jnext::dbg::CNewValue nv;
        nv.text = "7";
        const auto wr = o.err.empty() ? o.remote().write_c_value(o.f->p.ra, 0, "t", nv) : Debugger::CWriteResult{};
        const auto& l = *o.f->p.link;
        const bool wire = l.count(CMD_READ_BANK_MEM) == 0 && l.count(CMD_WRITE_BANK_MEM) == 0 && l.count(CMD_READ_MEM_BLOCKS) == 0 &&
                          l.count(CMD_READ_MEM) >= 1;
        check("RCV-10", "RCV-01's stop on a peer that does not advertise commands 25, 26 and 28: no PhysicalMemory, every comparison "
                        "of RCV-01 equal, the write lands, and over the whole session the link carries none of 25, 26, 28 and at "
                        "least one CMD_READ_MEM",
              no_phys && vs_ref && sp && wr.ok() && wire,
              o.err + " | " + w1 + " | " + w3 + " | " + wr.why + " | 25:" + std::to_string(l.count(CMD_READ_BANK_MEM)) + " 26:" +
                  std::to_string(l.count(CMD_WRITE_BANK_MEM)) + " 28:" + std::to_string(l.count(CMD_READ_MEM_BLOCKS)) + " 8:" +
                  std::to_string(l.count(CMD_READ_MEM)));
    }
    {   // RCV-11
        Rcv o("sccz80-cvars-banked", 0x8CC8, false, {CMD_READ_BANK_MEM, CMD_WRITE_BANK_MEM, CMD_READ_MEM_BLOCKS}, false);
        bool set = o.err.empty();
        if (set) set = o.remote().set_mmu_slot(o.f->p.ra, 6, 40) == Result::Ok && o.ref().set_mmu_slot(o.f->p.rc, 6, 40) == Result::Ok;
        const auto r = set ? o.remote().read_c_value(0, "bdata") : Debugger::CValueResult{};
        const auto l = set ? o.ref().read_c_value(0, "bdata") : Debugger::CValueResult{};
        check("RCV-11", "masked peer, main in master/sccz80-cvars-banked with slot 6 on another page: a Page{20} global is not read "
                        "(why says page 20 is not mapped now) while the local facade, which reads pages, still reads it",
              set && !r.ok && r.why.find("page 20 is not mapped now") != std::string::npos && l.ok && l.value == "77 'M'",
              o.err + " | " + r.why + " | " + l.value);
    }
    {   // RCV-12
        Rcv o("sccz80-cvars-banked", 0xC04C, false, {CMD_READ_BANK_MEM, CMD_WRITE_BANK_MEM, CMD_READ_MEM_BLOCKS}, true);
        jnext::dbg::CNewValue nv;
        nv.text = "78";
        const auto wr = o.err.empty() ? o.remote().write_c_value(o.f->p.ra, 0, "bdata", nv) : Debugger::CWriteResult{};
        const auto wf = o.err.empty() ? o.ref().write_c_value(o.f->p.rc, 0, "bdata", nv) : Debugger::CWriteResult{};
        std::uint8_t b = 0;
        (void)o.f->p.srv.dbg->peek(MemSpace::page(20), 4, 1, &b);
        const auto& l = *o.f->p.link;
        check("RCV-12", "masked peer at RCV-04's stop: writing the Page{20} global bdata lands through the CPU view (the served "
                        "machine's page byte is 78) and reads back the same as on the local facade",
              o.err.empty() && wr.ok() && wf.ok() && b == 78 && wr.value == wf.value && l.count(CMD_WRITE_BANK_MEM) == 0,
              o.err + " | " + wr.why + " | " + wf.why + " | " + wr.value + "/" + wf.value);
    }
    {   // RCV-13
        Rcv m("sccz80-cvars-banked", 0xC04C, false, {CMD_READ_BANK_MEM, CMD_WRITE_BANK_MEM, CMD_READ_MEM_BLOCKS}, true);
        Rcv u("sccz80-cvars-banked", 0xC04C, false, {}, true);
        const auto fm = m.err.empty() ? m.remote().c_frames() : std::vector<Debugger::CFrame>{};
        const auto fu = u.err.empty() ? u.remote().c_frames() : std::vector<Debugger::CFrame>{};
        const auto st = m.err.empty() ? m.remote().variables() : nullptr;
        const bool resolved = !fm.empty() && !fu.empty() && st && fm[0].function >= 0 &&
                              st->functions()[static_cast<size_t>(fm[0].function)].name == "bk_sum" &&
                              fm[0].function == fu[0].function && fm[0].fp == fu[0].fp && fm[0].how == fu[0].how;
        check("RCV-13", "masked peer at RCV-04's stop: c_frames()[0] is bk_sum, resolved from its entry bytes read through slot 6, "
                        "equal to the unmasked remote's",
              resolved, m.err + u.err + " | " + std::to_string(fm.size()) + "/" + std::to_string(fu.size()));
    }
    {   // RCV-COST-01
        Rcv o("sccz80-cvars", 0x8D3E, false);
        Rcv m("sccz80-cvars", 0x8D3E, false, {CMD_READ_BANK_MEM, CMD_WRITE_BANK_MEM, CMD_READ_MEM_BLOCKS});
        const auto cost = [](Rcv& r, bool& ok) {
            r.f->p.link->mark();
            const auto l0 = r.remote().c_locals(0);
            const auto l1 = r.remote().c_locals(1);
            const auto g = r.remote().c_globals();
            ok = l0.ok && l1.ok && !g.empty();
        };
        bool ok_o = false, ok_m = false;
        if (o.err.empty()) cost(o, ok_o);
        if (m.err.empty()) cost(m, ok_m);
        const auto& lo = *o.f->p.link;
        const auto& lm = *m.f->p.link;
        check("RCV-COST-01", "RCV-01's stop: c_locals(0) + c_locals(1) + c_globals() cost at most the measured 7 rounds of the link; "
                             "with commands 25, 26 and 28 withheld the same reads cost at most the measured 4 rounds and send none of them",
              o.err.empty() && m.err.empty() && ok_o && ok_m && lo.rounds <= 7 && lm.rounds <= 4 && lm.count_since(CMD_READ_BANK_MEM) == 0 &&
                  lm.count_since(CMD_READ_MEM_BLOCKS) == 0,
              o.err + m.err + " | rounds " + std::to_string(lo.rounds) + "/" + std::to_string(lm.rounds) + " frames " +
                  std::to_string(lo.since()) + "/" + std::to_string(lm.since()));
    }
}

// ==============================================================================================
// RTG-UPL - program upload to a remote jnext (GH #523, R4.3)
//
// Oracles: (O1) a REFERENCE machine after `Emulator::load_nex()` of the same file, a second
// `ZXN_ISSUE2`; (O2) the SERVED machine read through its own emulator, not over DZRP; (O4) the NEX
// format (nexload.asm / nexload2.asm for the entry state, as pinned by nex_loader_test NEXB-ENTRY-*).
// Files: the committed z88dk fixtures (JNEXT_Z88DK_FIXTURE_DIR) and nexw::build() output only.
// "Zero frames" = the CountingLink saw no frame since mark().
// ==============================================================================================

namespace {

namespace upl {

std::string scratch() {
    static const std::string d = [] {
        const std::string x = (std::filesystem::temp_directory_path() /
                               ("jnext_upl_" + std::to_string(::getpid()))).string();
        std::filesystem::remove_all(x);
        std::filesystem::create_directories(x);
        return x;
    }();
    return d;
}

/// Plan of a synthesised NEX; `why` is the refusal.
std::string plan_of(const nexw::Spec& spec, Profile prof, bool v13, NexUploadPlan& out, const char* tag) {
    const std::string path = scratch() + "/" + tag + ".nex";
    if (!nexw::write(path, spec)) return "write failed";
    NexLoader nl;
    if (!nl.load(path)) return "load failed";
    return plan_nex_upload(nl, prof, v13, out);
}

bool has(const std::string& s, const char* frag) { return s.find(frag) != std::string::npos; }

bool warns(const NexUploadPlan& p, const char* frag) {
    for (const auto& w : p.warnings)
        if (has(w, frag)) return true;
    return false;
}

std::string fixture_nex(const char* name) { return fixture_dir() + name + "/prog.nex"; }

}  // namespace upl

}  // namespace

static void upl_plan_rows() {
    using upl::has;
    using upl::plan_of;
    const NexUploadPlan blank{};
    {   // 01
        NexLoader nl;
        const bool ok = nl.load(upl::fixture_nex("sdcc-banked-run"));
        NexUploadPlan pl;
        const std::string why = ok ? plan_nex_upload(nl, Profile::Jnext, false, pl) : "load";
        const std::uint8_t want[] = {4, 5, 20, 21};
        bool pages = pl.pages.size() == 4;
        for (std::size_t i = 0; pages && i < 4; ++i) {
            const int b = want[i] / 2;
            pages = pl.pages[i].first == want[i] &&
                    pl.pages[i].second == nl.bank_data(b) + (want[i] & 1) * 0x2000 &&
                    std::memcmp(pl.pages[i].second, nl.bank_data(b) + (want[i] & 1) * 0x2000, 8192) == 0;
        }
        const NexEntryRegs er = nl.entry_state().regs;
        const bool regs = pl.regs.pc == er.pc && pl.regs.sp == er.sp && pl.regs.af == er.af && pl.regs.bc == er.bc &&
                          pl.regs.de == er.de && pl.regs.hl == er.hl && pl.regs.ix == er.ix && pl.regs.iy == er.iy &&
                          pl.regs.af2 == er.af2 && pl.regs.bc2 == er.bc2 && pl.regs.de2 == er.de2 &&
                          pl.regs.hl2 == er.hl2 && pl.regs.i == er.i && pl.regs.im == er.im;
        const bool slots = pl.slot_pages == std::array<std::uint8_t, 8>{0xFF, 0xFF, 0x0A, 0x0B, 0x04, 0x05, 0x00, 0x01};
        const bool below = pl.below_sp.size() == 2 && pl.below_sp[0] == std::make_pair<std::uint16_t, std::uint8_t>(0xBFFE, 0x00) &&
                           pl.below_sp[1] == std::make_pair<std::uint16_t, std::uint8_t>(0xBFFF, 0x80);
        check("RTG-UPL-01", "plan, jnext, z88dk sdcc-banked-run: pages exactly 4, 5, 20, 21 pointing at the file's bank halves, slots "
                            "FF FF 0A 0B 04 05 00 01, the entry registers, the PC below SP=$C000 at $BFFE/$BFFF, no warning",
              ok && why.empty() && pages && regs && slots && below && pl.warnings.empty(), why);
    }
    {   // 02
        bool dez_refused = true, dez_names = true, others = true;
        const struct { int bank; const char* pages; } bad[] = {{45, "pages 90-91"}, {46, "pages 92-93"}, {47, "pages 94-95"}};
        for (const auto& c : bad) {
            nexw::Spec s;
            s.banks = {2, c.bank};
            NexUploadPlan a, b;
            const std::string w = plan_of(s, Profile::DezogifNg, false, a, "u02a");
            dez_refused = dez_refused && !w.empty();
            dez_names = dez_names && has(w, ("bank " + std::to_string(c.bank) + " (").c_str()) && has(w, c.pages);
            others = others && plan_of(s, Profile::Jnext, false, b, "u02b").empty();
        }
        for (int ok_bank : {44, 48}) {
            nexw::Spec s;
            s.banks = {2, ok_bank};
            NexUploadPlan a;
            others = others && plan_of(s, Profile::DezogifNg, false, a, "u02c").empty();
        }
        check("RTG-UPL-02", "plan, dezogif_ng: a NEX holding bank 45, 46 or 47 is refused naming the bank and its pages (90-91, 92-93, "
                            "94-95); banks 44 and 48 are accepted; the jnext profile accepts all three",
              dez_refused && dez_names && others);
    }
    {   // 03
        bool dez = true, jn = true;
        for (int eb : {45, 46, 47}) {
            nexw::Spec s;
            s.entry_bank = static_cast<std::uint8_t>(eb);
            NexUploadPlan a, b;
            dez = dez && !plan_of(s, Profile::DezogifNg, false, a, "u03a").empty();
            jn = jn && plan_of(s, Profile::Jnext, false, b, "u03b").empty();
        }
        check("RTG-UPL-03", "plan: entry bank 45, 46 or 47 (absent from the bitmap) is refused for dezogif_ng, accepted for jnext",
              dez && jn);
    }
    {   // 04
        bool refused = true, named = true;
        for (Profile pr : {Profile::Jnext, Profile::DezogifNg})
            for (int eb : {112, 127, 128, 255}) {
                nexw::Spec s;
                s.entry_bank = static_cast<std::uint8_t>(eb);
                NexUploadPlan a;
                const std::string w = plan_of(s, pr, false, a, "u04a");
                refused = refused && !w.empty();
                named = named && has(w, "is not a RAM bank");
            }
        bool ok111 = true;
        for (Profile pr : {Profile::Jnext, Profile::DezogifNg}) {
            nexw::Spec s;
            s.entry_bank = 111;
            NexUploadPlan a;
            ok111 = ok111 && plan_of(s, pr, false, a, "u04b").empty() && a.slot_pages[6] == 222 && a.slot_pages[7] == 223;
        }
        check("RTG-UPL-04", "plan, both profiles: entry bank 112, 127, 128 and 255 are refused \"is not a RAM bank\"; 111 is accepted "
                            "with slots 6/7 = 222, 223",
              refused && named && ok111);
    }
    {   // 05
        bool r = true;
        for (Profile pr : {Profile::Jnext, Profile::DezogifNg}) {
            nexw::Spec s;
            s.pc = 0;
            NexUploadPlan a;
            r = r && has(plan_of(s, pr, false, a, "u05"), "no entry point");
        }
        check("RTG-UPL-05", "plan, both profiles: a NEX whose PC is 0 is refused \"no entry point\"", r);
    }
    {   // 06
        const struct { std::uint16_t sp; std::vector<std::pair<std::uint16_t, std::uint8_t>> want; } cases[] = {
            {0x0000, {{0xFFFE, 0x00}, {0xFFFF, 0x80}}},
            {0x0001, {{0xFFFF, 0x00}}},
            {0x0002, {}},
            {0x4001, {{0x4000, 0x80}}},
            {0x4002, {{0x4000, 0x00}, {0x4001, 0x80}}}};
        bool all = true;
        std::string det;
        for (const auto& c : cases) {
            nexw::Spec s;
            s.sp = c.sp;
            s.pc = 0x8000;
            NexUploadPlan a;
            const std::string w = plan_of(s, Profile::Jnext, false, a, "u06");
            const bool same = w.empty() && a.below_sp == c.want;
            all = all && same;
            if (!same) det += " sp=" + std::to_string(c.sp);
        }
        check("RTG-UPL-06", "plan: the PC pushed below SP, per byte, only at addresses >= $4000 (SP $0000, $0001, $0002, $4001, $4002)",
              all, det);
    }
    {   // 07
        nexw::Spec s;
        NexUploadPlan base;
        const bool b0 = plan_of(s, Profile::Jnext, false, base, "u07a").empty() && base.warnings.empty();
        bool low = true;
        for (int h : {1, 0x3FFF}) {
            nexw::Spec t;
            t.file_handle = static_cast<std::uint16_t>(h);
            NexUploadPlan a;
            low = low && plan_of(t, Profile::Jnext, false, a, "u07b").empty() && upl::warns(a, "file handle") && a.regs.bc == 0;
        }
        nexw::Spec t;
        t.file_handle = 0x4000;
        NexUploadPlan hi;
        const bool h4 = plan_of(t, Profile::Jnext, false, hi, "u07c").empty() && upl::warns(hi, "$4000") &&
                        hi.below_sp == base.below_sp && hi.pages.size() == base.pages.size() && hi.regs.bc == 0;
        check("RTG-UPL-07", "plan: file handle 0 warns of nothing; 1 and $3FFF warn of the handle with BC 0; $4000 warns naming $4000 and "
                            "changes no write",
              b0 && low && h4);
    }
    {   // 08
        nexw::Spec s;
        s.version = "V1.3";
        NexUploadPlan a, b, c;
        const std::string no  = plan_of(s, Profile::Jnext, false, a, "u08a");
        const std::string yes = plan_of(s, Profile::Jnext, true, b, "u08b");
        nexw::Spec t = s;
        t.cli_addr = 0xA000;
        t.cli_size = 16;
        const std::string cli = plan_of(t, Profile::Jnext, true, c, "u08c");
        check("RTG-UPL-08", "plan: a V1.3 file is refused \"experimental\" without the opt-in; with it BC = $00FF and a CLI buffer warns",
              has(no, "experimental") && yes.empty() && b.regs.bc == 0x00FF && b.warnings.empty() && cli.empty() &&
                  upl::warns(c, "command-line buffer"),
              no + "|" + yes + "|" + cli);
    }
    {   // 10
        nexw::Spec all;
        all.banks.clear();
        for (int b = 0; b < 112; ++b) all.banks.push_back(b);
        NexUploadPlan j, d;
        const std::string wj = plan_of(all, Profile::Jnext, false, j, "u10a");
        const std::string wd = plan_of(all, Profile::DezogifNg, false, d, "u10b");
        const std::uint8_t first[] = {10, 11, 4, 5, 0, 1, 2, 3, 6, 7, 8, 9, 12, 13};
        bool order = j.pages.size() == 224;
        for (std::size_t i = 0; order && i < sizeof first; ++i) order = j.pages[i].first == first[i];
        order = order && j.pages[222].first == 222 && j.pages[223].first == 223;
        nexw::Spec no_reserved;
        for (int b = 0; b < 112; ++b)
            if (b < 45 || b > 47) no_reserved.banks.push_back(b);
        NexUploadPlan e;
        const std::string we = plan_of(no_reserved, Profile::DezogifNg, false, e, "u10c");
        int expanded = 0;
        for (const auto& w : e.warnings) expanded += has(w.c_str(), "expanded") ? 1 : 0;
        nexw::Spec low;
        for (int b = 0; b <= 44; ++b) low.banks.push_back(b);
        NexUploadPlan f;
        const std::string wf = plan_of(low, Profile::DezogifNg, false, f, "u10d");
        check("RTG-UPL-10", "plan, all 112 banks: jnext gets 224 pages in the NEX bank order (5, 2, 0, 1, 3, 4, 6 ...); dezogif_ng "
                            "refuses (45-47); the 109 banks without them are accepted with exactly one expanded-RAM warning; banks "
                            "0-44 alone warn of none",
              wj.empty() && order && !wd.empty() && we.empty() && expanded == 1 && wf.empty() && f.warnings.empty(),
              wj + "|" + wd + "|" + we + "|" + wf);
    }
    {   // 12
        nexw::Spec s;
        s.banks = {2, 10};
        s.num_banks = 255;
        NexUploadPlan a;
        const std::string w = plan_of(s, Profile::Jnext, false, a, "u12a");
        nexw::Spec t;
        t.banks = {2};
        t.raw = {{18 + 2, 0xFF}};
        NexUploadPlan b;
        const std::string w2 = plan_of(t, Profile::Jnext, false, b, "u12b");
        check("RTG-UPL-12", "plan: num_banks 255 over a two-bank bitmap plans 4 pages (the bitmap is the truth); a bitmap byte $FF marks "
                            "its bank present",
              w.empty() && a.pages.size() == 4 && w2.empty() && b.pages.size() == 2, w + "|" + w2 + "|" +
                  std::to_string(a.pages.size()) + "/" + std::to_string(b.pages.size()));
    }
    (void)blank;
}


namespace {

namespace upl {

bool same_core(const Z80Registers& a, const Z80Registers& b) {
    return a.PC == b.PC && a.SP == b.SP && a.AF == b.AF && a.BC == b.BC && a.DE == b.DE && a.HL == b.HL &&
           a.IX == b.IX && a.IY == b.IY && a.AF2 == b.AF2 && a.BC2 == b.BC2 && a.DE2 == b.DE2 &&
           a.HL2 == b.HL2 && a.I == b.I && a.IM == b.IM && a.IFF1 == b.IFF1 && a.IFF2 == b.IFF2;
}

std::string regs_detail(const Z80Registers& a) {
    char b[256];
    std::snprintf(b, sizeof b, "PC=%04X SP=%04X AF=%04X BC=%04X DE=%04X HL=%04X IX=%04X IY=%04X AF'=%04X BC'=%04X DE'=%04X HL'=%04X I=%02X IM=%u IFF=%u%u",
                  a.PC, a.SP, a.AF, a.BC, a.DE, a.HL, a.IX, a.IY, a.AF2, a.BC2, a.DE2, a.HL2, a.I, a.IM, a.IFF1, a.IFF2);
    return b;
}

/// The reference: a second machine after the local load of `nex`.
struct Ref {
    Emulator emu;
    explicit Ref(const std::string& nex, bool v13 = false) {
        EmulatorConfig ec;
        ec.type = MachineType::ZXN_ISSUE2;
        ec.allow_experimental_nex_v13 = v13;
        emu.init(ec);
        ok = emu.load_nex(nex);
    }
    bool ok = false;
};

/// The served machine in a state the upload must not leave behind.
void dirty(Pair& p) {
    Z80Registers r = p.srv.emu.cpu().get_registers();
    r.IFF1 = r.IFF2 = 1;
    r.IM  = 2;
    r.IY  = 0x1234;
    p.srv.emu.cpu().set_registers(r);
    p.srv.emu.mmu().set_page(6, 30);
}

bool pages_equal(Emulator& a, Emulator& b, std::uint8_t page) {
    const std::uint8_t* x = a.mmu().nr_page_ptr(page);
    const std::uint8_t* y = b.mmu().nr_page_ptr(page);
    return x && y && std::memcmp(x, y, 8192) == 0;
}

bool slots_equal(Emulator& a, Emulator& b, int from = 0) {
    bool e = true;
    for (int s = from; s < 8; ++s) e = e && a.mmu().get_page(static_cast<std::size_t>(s)) == b.mmu().get_page(static_cast<std::size_t>(s));
    return e;
}

/// The write-class commands of the frames since the link's mark, as ids, in order (copies).
std::vector<int> writes_since(const CountingLink& l) {
    std::vector<int> out;
    for (std::size_t i = l.mark_at; i < l.frames.size(); ++i) {
        const int id = l.frames[i].first;
        if (id == 26 || id == 10 || id == 9 || id == 4 || id == 23 || id == 5 || id == 6 || id == 12) out.push_back(id);
    }
    return out;
}

}  // namespace upl

}  // namespace

/// One parity run: upload `name`'s NEX to a dirty served machine and compare with a local load.
struct UplRun {
    std::string  dir;
    Pair         p;
    upl::Ref     ref;
    UploadOutcome o;
    std::uint64_t loads0 = 0;
    std::uint8_t  before = 0, nexbyte = 0, after = 0;
    int           matches = 0;
    static std::string nex_of(const std::string& d) { return d + "/prog.nex"; }
    explicit UplRun(const char* name)
        : dir(Fx::copy(name, true)), p(), ref(nex_of(dir)) {
        upl::dirty(p);
        p.remote->peek(MemSpace::cpu(), 0x8000, 1, &before);   // the line is cached before the upload
        loads0 = p.remote->program_loads();
        LogTap tap;
        o       = upload_program(*p.remote, *p.tgt, nex_of(dir));
        matches = tap.count("the target's code matches");
        p.remote->peek(MemSpace::cpu(), 0x8000, 1, &after);
        nexbyte = ref.emu.mmu().read(0x8000);
    }
    ~UplRun() { std::error_code ec; std::filesystem::remove_all(dir, ec); }
    bool common_ok(std::string& why) {
        const Z80Registers rr = ref.emu.cpu().get_registers();
        const Z80Registers sr = p.srv.emu.cpu().get_registers();
        const Z80Registers fr = p.remote->registers();
        const bool pg = upl::pages_equal(ref.emu, p.srv.emu, 4) && upl::pages_equal(ref.emu, p.srv.emu, 5);
        const bool st = upl::same_core(rr, sr);
        const bool fc = upl::same_core(rr, fr);
        why = std::string("pages=") + (pg ? "ok" : "BAD") + " served: " + upl::regs_detail(sr) + " | ref: " + upl::regs_detail(rr);
        return ref.ok && o.ok && pg && st && fc;
    }
};

static void upl_parity_rows() {
    {   // 13
        UplRun r("sdcc-banked-run");
        std::string why;
        bool c = r.common_ok(why);
        c = c && upl::pages_equal(r.ref.emu, r.p.srv.emu, 20) && upl::pages_equal(r.ref.emu, r.p.srv.emu, 21);   // (a)
        c = c && r.ref.emu.mmu().read(0xBFFE) == r.p.srv.emu.mmu().read(0xBFFE) &&
            r.ref.emu.mmu().read(0xBFFF) == r.p.srv.emu.mmu().read(0xBFFF) && r.p.srv.emu.mmu().read(0xBFFF) == 0x80;   // (b)
        c = c && upl::slots_equal(r.ref.emu, r.p.srv.emu);   // (c)
        const bool f = r.p.remote->state().paused && r.p.remote->program_loads() == r.loads0 + 1;   // (f)
        const bool g = r.o.sidecars.sources > 0 && r.o.sidecars.problem.empty() && r.matches == 1;   // (g)
        const bool h = r.before != r.nexbyte && r.after == r.nexbyte;   // (h): the cached line was dropped
        check("RTG-UPL-13", "parity with --load on z88dk sdcc-banked-run, the served machine dirty before (IFF 1, IM 2, IY $1234, slot 6 = "
                            "30; 0x8000 cached): pages 4, 5, 20, 21, the two bytes below SP, the 8 slots, PC SP AF BC DE HL IX IY AF' "
                            "BC' DE' HL' I IM IFF1 IFF2 equal the reference's, the facade shows them, it stays paused, program_loads moved "
                            "by one, the sources attach with the match note, and the cached read shows the NEX byte",
              c && f && g && h, why + " | " + r.o.error + " | f=" + std::to_string(f) + " g=" + std::to_string(g) + " h=" +
                                   std::to_string(h) + " " + r.o.sidecars.problem);
    }
    {   // 14
        UplRun r("sccz80-debug");
        std::string why;
        bool c = r.common_ok(why);
        c = c && upl::slots_equal(r.ref.emu, r.p.srv.emu) && r.p.srv.emu.mmu().read(0xFF57) == 0x80 && r.p.srv.emu.mmu().read(0xFF56) == 0x00 &&
            r.ref.emu.mmu().read(0xFF56) == r.p.srv.emu.mmu().read(0xFF56) &&
            r.ref.emu.mmu().read(0xFF57) == r.p.srv.emu.mmu().read(0xFF57);
        check("RTG-UPL-14", "parity on z88dk sccz80-debug (entry SP $FF58, one bank): as RTG-UPL-13 for pages, registers and slots, and the "
                            "PC below SP at $FF56/$FF57 (page 1, which no NEX page covers) is the reference's",
              c, why + " | " + r.o.error);
    }
    {   // 15
        const std::string d = (std::filesystem::path(upl::scratch()) / "u15").string();
        std::filesystem::create_directories(d);
        nexw::Spec s;
        s.version = "V1.3";
        s.banks = {2, 10};
        s.entry_bank = 10;
        s.preserve = 1;
        nexw::write(d + "/prog.nex", s);
        Pair p;
        upl::dirty(p);
        upl::Ref ref(d + "/prog.nex", true);
        const UploadOutcome o = upload_program(*p.remote, *p.tgt, d + "/prog.nex", true);
        const Z80Registers rr = ref.emu.cpu().get_registers(), sr = p.srv.emu.cpu().get_registers();
        check("RTG-UPL-15", "parity, synthesised V1.3 with preserve 1 and entry bank 10 present (opt-in): slots 6/7 = 20/21 as the "
                            "reference, and DE, IX, BC equal",
              ref.ok && o.ok && p.srv.emu.mmu().get_page(6) == 20 && p.srv.emu.mmu().get_page(7) == 21 &&
                  upl::slots_equal(ref.emu, p.srv.emu, 6) && rr.DE == sr.DE && rr.IX == sr.IX && rr.BC == sr.BC &&
                  upl::same_core(rr, sr),
              o.error + " | " + upl::regs_detail(sr) + " | " + upl::regs_detail(rr));
    }
    {   // 16
        const std::string d = Fx::copy("sdcc-banked-run", true);
        Pair p;
        p.link->mark();
        const UploadOutcome o = upload_program(*p.remote, *p.tgt, d + "/prog.nex");
        const std::vector<int> w = upl::writes_since(*p.link);
        std::vector<int> want = {26, 26, 26, 26, 10, 10, 10, 10, 10, 10, 10, 10, 9};
        for (int i = 0; i < 13; ++i) want.push_back(4);
        want.push_back(23);
        want.push_back(4);
        // payload copies (frames may reallocate; never hold a pointer into them)
        std::vector<int> banks26;
        Bytes c23;
        std::vector<Bytes> c4, c10, c9;
        for (std::size_t i = p.link->mark_at; i < p.link->frames.size(); ++i) {
            const auto f = p.link->frames[i];
            if (f.first == 26 && !f.second.empty()) banks26.push_back(f.second[0]);
            if (f.first == 23) c23 = f.second;
            if (f.first == 4) c4.push_back(f.second);
            if (f.first == 10) c10.push_back(f.second);
            if (f.first == 9) c9.push_back(f.second);
        }
        bool slots_ok = c10.size() == 8;
        for (std::size_t i = 0; slots_ok && i < 8; ++i) slots_ok = c10[i].size() == 2 && c10[i][0] == i;
        const std::uint8_t regorder[] = {2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 35, 13, 1, 0};   // AF BC DE HL IX IY AF' BC' DE' HL' I IM SP | PC
        bool regs_ok = c4.size() == 14;
        for (std::size_t i = 0; regs_ok && i < 14; ++i) regs_ok = !c4[i].empty() && c4[i][0] == regorder[i];
        const bool sp_ok = c9.size() == 1 && c9[0].size() == 5 && c9[0][1] == 0xFE && c9[0][2] == 0xBF;
        check("RTG-UPL-16", "wire, jnext, z88dk sdcc-banked-run: the write commands in order are CMD_WRITE_BANK_MEM for pages 4, 5, 20, 21, "
                            "CMD_SET_SLOT for slots 0-7, CMD_WRITE_MEM of the two bytes at $BFFE, CMD_SET_REGISTER for AF BC DE HL IX IY AF' "
                            "BC' DE' HL' I IM SP, CMD_INTERRUPT_ON_OFF [0], then CMD_SET_REGISTER PC last; never CMD 5, 6 or 12",
              o.ok && w == want && banks26 == std::vector<int>({4, 5, 20, 21}) && slots_ok && regs_ok && c23 == Bytes({0}) &&
                  sp_ok,
              o.error + " writes=" + std::to_string(w.size()));
        std::error_code ec;
        std::filesystem::remove_all(d, ec);
    }
    {   // 19
        const std::string d = Fx::copy("sccz80-debug", true);
        Pair p;
        upl::dirty(p);
        upl::Ref ref(d + "/prog.nex");
        const auto sub = p.remote->subscribe(p.ra, exec_sub(0x8CB8));
        const UploadOutcome o = upload_program(*p.remote, *p.tgt, d + "/prog.nex");
        const bool stopped = o.ok && p.remote_run_to_stop();
        check("RTG-UPL-19", "it runs: a breakpoint at $8CB8 (main.c:19) set before the upload; after it, Run stops there with a Breakpoint "
                            "on the remote facade and on the served machine",
              sub.status == Result::Ok && stopped && p.remote->state().pause_reason.kind == PauseReason::Kind::Breakpoint &&
                  p.remote->registers().PC == 0x8CB8 && p.srv.emu.cpu().get_registers().PC == 0x8CB8,
              o.error);
        std::error_code ec;
        std::filesystem::remove_all(d, ec);
    }
}

static void upl_wire_rows() {
    namespace fs = std::filesystem;
    {   // 09
        const std::string root = upl::scratch();
        struct Bad { std::string path; bool v13; };
        std::vector<Bad> bad;
        const auto mk = [&](const char* n, const nexw::Spec& sp, bool v13 = false) {
            bad.push_back({root + "/" + n, v13});
            nexw::write(bad.back().path, sp);
        };
        bad.push_back({root + "/empty.nex", false});
        { std::ofstream f(bad.back().path, std::ios::binary | std::ios::trunc); }
        { nexw::Spec s; s.truncate_to = 511; mk("short.nex", s); }
        bad.push_back({root + "/x.nex", false});
        fs::create_directories(bad.back().path);
        { nexw::Spec s; s.banks = {2, 10}; s.truncate_to = 512 + 16384; mk("eof.nex", s); }
        { nexw::Spec s; s.screen_flags = 0x20; mk("screen.nex", s); }
        { nexw::Spec s; s.version = "V1.3"; s.raw = {{144, 100}, {145, 0}, {146, 0}, {147, 0}}; mk("v13off.nex", s, true); }
        { nexw::Spec s; s.version = "V9.9"; mk("v99.nex", s); }
        Pair p;
        bool all = true;
        std::string det;
        for (const Bad& b : bad) {
            p.link->mark();
            const std::uint64_t n0 = p.remote->program_loads();
            const UploadOutcome o = upload_program(*p.remote, *p.tgt, b.path, b.v13);
            const bool ok = !o.ok && !o.error.empty() && p.link->since() == 0 && p.remote->program_loads() == n0;
            all = all && ok;
            if (!ok) det += " " + fs::path(b.path).filename().string() + "(ok=" + std::to_string(o.ok) + " " + o.error + ")";
        }
        check("RTG-UPL-09", "upload_program refuses an empty file, 511 bytes, a directory named x.nex, banks past the end of the file, "
                            "screen bit $20, a V1.3 banks_offset inside the header and version V9.9: not ok, a reason, zero frames, "
                            "program_loads unchanged",
              all, det);
    }
    {   // 11
        const std::string path = upl::scratch() + "/u11.nex";
        nexw::Spec s;
        s.banks.clear();
        nexw::write(path, s);
        NexUploadPlan pl;
        const std::string why = upl::plan_of(s, Profile::Jnext, false, pl, "u11p");
        Pair p;
        p.link->mark();
        const UploadOutcome o = upload_program(*p.remote, *p.tgt, path);
        const std::vector<int> w = upl::writes_since(*p.link);
        check("RTG-UPL-11", "a NEX with no bank and PC $8000: the plan has no page; the upload is ok with no CMD_WRITE_BANK_MEM, the slots "
                            "and registers set and the served PC $8000",
              why.empty() && pl.pages.empty() && o.ok && o.pages == 0 && std::count(w.begin(), w.end(), 26) == 0 &&
                  std::count(w.begin(), w.end(), 10) == 8 && p.srv.emu.cpu().get_registers().PC == 0x8000,
              why + o.error);
    }
    {   // 17
        Pair p;
        p.remote->run(p.ra);
        p.link->mark();
        const std::string un = p.tgt->upload_unavailable();
        for (int i = 0; i < 100; ++i) (void)p.tgt->upload_unavailable();
        const UploadOutcome o = upload_program(*p.remote, *p.tgt, upl::fixture_nex("sccz80-debug"));
        const bool quiet = p.link->since() == 0;
        Pair q;
        std::uint8_t b = 0;
        q.link->close();
        (void)q.remote->peek(MemSpace::page(40), 0, 1, &b);
        const std::string lost = q.tgt->upload_unavailable();
        check("RTG-UPL-17", "upload_unavailable(): after a resume \"the program is running: pause it first\", and upload_program refuses with "
                            "it; 100 calls and the refused upload send no frame; a lost target says \"link lost:\"",
              un == "the program is running: pause it first" && !o.ok && o.error == un && quiet && lost.rfind("link lost:", 0) == 0,
              un + "|" + o.error + "|" + lost);
    }
    {   // 26
        Pair p;
        Bytes before(8192), after(8192);
        p.remote->peek(MemSpace::page(4), 0, 8192, before.data());   // the page's lines are cached
        const Bytes pat = pattern(8192, 77);
        std::string why, why2;
        const Result r = p.tgt->write_bank(4, pat.data(), why);
        p.remote->peek(MemSpace::page(4), 0, 8192, after.data());
        p.link->mark();
        const Result bad = p.tgt->write_bank(224, pat.data(), why2);
        check("RTG-UPL-26", "DzrpTarget::write_bank: a page written is read back as written (the cached lines were dropped); page 224 is "
                            "RefusedUnavailable with a reason and sends no frame",
              r == Result::Ok && before != pat && after == pat && bad == Result::RefusedUnavailable && !why2.empty() &&
                  p.link->since() == 0,
              why + "|" + why2);
    }
    {   // 18
        const std::string d = Fx::copy("sdcc-banked-run", true);
        Pair p;
        p.link->close_at_cmd26 = 3;
        p.link->mark();
        const std::uint64_t n0 = p.remote->program_loads();
        const UploadOutcome o = upload_program(*p.remote, *p.tgt, d + "/prog.nex");
        check("RTG-UPL-18", "the link closing before the third page: not ok, the error names page 20 and \"part of\", no CMD_SET_SLOT was "
                            "sent, program_loads unchanged and no sidecar attached",
              !o.ok && o.error.find("page 20") != std::string::npos && o.error.find("part of") != std::string::npos &&
                  p.link->count_since(CMD_SET_SLOT) == 0 && p.remote->program_loads() == n0 && o.sidecars.sources == -1,
              o.error);
        std::error_code ec;
        std::filesystem::remove_all(d, ec);
    }
}

// ==============================================================================================
// RTP - the remote-target probe over the same rig (GH #518)
// ==============================================================================================

// ---------------------------------------------------------------------------
// RSSTEP - source line stepping over the wire (epic #486 R3.3). The oracle is the reference machine's
// LOCAL source_step() on the same program; each row compares the landing (PC, SP, file:line, reason, Result)
// after every step, and the cost rows pin what the link carries.
// ---------------------------------------------------------------------------

namespace {

using SS = Debugger::SourceStep;

const char* const kNextDeviceRs =
    "|-1|-1|Z|pages.size:8192,pages.count:224,slots.count:8,"
    "slots.adr:0,8192,16384,24576,32768,40960,49152,57344\n";

/// One SLD of x.asm over the page at slot 4 (the program's), one record per address, numbered by `lines`
/// (parallel to `at`).
std::string rs_sld(unsigned page, const std::vector<std::pair<int, uint16_t>>& at) {
    std::string s = std::string("|SLD.data.version|1\n") + "x.asm|1||0" + kNextDeviceRs;
    for (const auto& la : at)
        s += "x.asm|" + std::to_string(la.first) + "||0|" + std::to_string(page) + "|" + std::to_string(la.second) +
             "|T|\n";
    return s;
}

void rs_load_map(Pair& p, const std::string& sld) {
    const std::string dir = (fs::temp_directory_path() / ("jnext_rsstep_" + std::to_string(::getpid()) + "_" +
                                                           std::to_string(Fx::counter()++)))
                                .string();
    fs::create_directories(dir);
    {
        FILE* f = std::fopen((dir + "/x.sld").c_str(), "wb");
        if (f) {
            std::fwrite(sld.data(), 1, sld.size(), f);
            std::fclose(f);
        }
    }
    p.ref.dbg->load_source_map(dir + "/x.sld", true, false, false);
    p.remote->load_source_map(dir + "/x.sld", true, false, false);
    p.ref.dbg->set_call_stack_enabled(p.rc, true);
    std::error_code ec;
    fs::remove_all(dir, ec);
}

struct RsPair {
    Pair p;
    explicit RsPair(const Bytes& code, bool esxdos = false, int timeout_ms = 2000)
        : p(code, false, MachineType::ZXN_ISSUE2, esxdos) {
        p.run_in_hook = true;
        p.ccfg.response_timeout = milliseconds(timeout_ms);
        p.connect_remote();
    }
    void sld(const std::vector<std::pair<int, uint16_t>>& at) { rs_load_map(p, rs_sld(p.slot_page(4), at)); }
    void pc(uint16_t v) {
        p.ref.dbg->set_register(p.rc, RegId::PC, v);
        p.remote->set_register(p.ra, RegId::PC, v);
    }
    void a_reg(uint8_t v) {
        p.ref.dbg->set_register(p.rc, RegId::A, v);
        p.remote->set_register(p.ra, RegId::A, v);
    }
};

/// One source step on both sides; the landing compared. `trace` collects the PCs; false = the first difference.
bool rs_step(Pair& p, SS kind, std::string& trace) {
    const Result a = p.ref.dbg->source_step(p.rc, kind);
    const Result b = p.remote->source_step(p.ra, kind);
    char buf[160];
    const auto rr = p.ref.dbg->registers(), rm = p.remote->registers();
    std::snprintf(buf, sizeof buf, " %04X", rm.PC);
    trace += buf;
    if (a != b) {
        trace += " (result ref " + std::to_string(static_cast<int>(a)) + " remote " + std::to_string(static_cast<int>(b)) + ")";
        return false;
    }
    // Both in the ROM (a run into RST $38 of a machine with no ROM): interrupts make the two stacks differ there, and the step is
    // not about that (divergence: interrupts are invisible to a remote step).
    if (rr.PC == rm.PC && rr.PC < 0x4000) return true;
    // Off the mapped program (a run into the ROM's RST $38) the stack is not the step's business.
    const bool mapped = p.ref.dbg->source_location() != nullptr;
    if (rr.PC != rm.PC || (mapped && rr.SP != rm.SP)) {
        std::snprintf(buf, sizeof buf, " (ref PC %04X SP %04X, remote PC %04X SP %04X)", rr.PC, rr.SP, rm.PC, rm.SP);
        trace += buf;
        return false;
    }
    if (where(*p.ref.dbg, rr.PC) != where(*p.remote, rm.PC)) {
        trace += " (line " + where(*p.ref.dbg, rr.PC) + " vs " + where(*p.remote, rm.PC) + ")";
        return false;
    }
    if (!p.remote->state().paused || !p.ref.dbg->state().paused ||
        p.remote->state().pause_reason.kind != p.ref.dbg->state().pause_reason.kind) {
        trace += " (state)";
        return false;
    }
    return true;
}

/// Run both to `addr` (an Execute Stop that is removed again).
bool rs_reach(Pair& p, uint16_t addr) {
    const auto ri = p.ref.dbg->subscribe(p.rc, exec_sub(addr)).value;
    const auto mi = p.remote->subscribe(p.ra, exec_sub(addr)).value;
    const bool a  = p.ref_run_to_stop();
    const bool b  = p.remote_run_to_stop();
    p.ref.dbg->unsubscribe(p.rc, ri);
    p.remote->unsubscribe(p.ra, mi);
    return a && b && p.ref.dbg->registers().PC == addr && p.remote->registers().PC == addr;
}

/// A step sequence: 'I' Into, 'O' Over, 'U' Out, "R<hex>" run to that address on both.
struct RsSeq {
    const char* fixture;
    uint16_t    start;
    const char* steps;
    int         max_cont = 0;   // > 0: no step of the sequence may send more CMD_CONTINUE than this
};

bool rs_run_seq(const RsSeq& q, std::string& why) {
    Fx f(q.fixture);
    f.p.run_in_hook = true;   // the served machine runs frames inside the client's waits (a step is synchronous)
    const auto rr = f.p.ref.dbg->load_program_sidecars(f.nex);
    const auto r  = f.p.remote->load_program_sidecars(f.nex);
    f.p.ref.dbg->set_call_stack_enabled(f.p.rc, true);
    if (r.sources <= 0 || rr.sources <= 0) {
        why = std::string(q.fixture) + ": no sources (" + std::to_string(r.sources) + "/" + std::to_string(rr.sources) + ")";
        return false;
    }
    if (!rs_reach(f.p, q.start)) {
        why = std::string(q.fixture) + ": never reached " + std::to_string(q.start);
        return false;
    }
    std::string trace;
    const char* c = q.steps;
    while (*c) {
        if (*c == 'R') {
            unsigned long v = std::strtoul(c + 1, const_cast<char**>(&c), 16);
            if (!rs_reach(f.p, static_cast<uint16_t>(v))) {
                why = std::string(q.fixture) + ": never reached " + std::to_string(v) + " after" + trace;
                return false;
            }
            continue;
        }
        const SS k = *c == 'I' ? SS::Into : *c == 'O' ? SS::Over : SS::Out;
        ++c;
        f.p.link->mark();
        const bool stepped = rs_step(f.p, k, trace);
        const int cont = f.p.link->count_since(CMD_CONTINUE);
        if (stepped && q.max_cont > 0 && cont > q.max_cont) {
            why = std::string(q.fixture) + ": " + std::to_string(cont) + " CMD_CONTINUE in one step, bound " +
                  std::to_string(q.max_cont) + " after" + trace;
            return false;
        }
        if (!stepped) {
            why = std::string(q.fixture) + "@" + std::to_string(q.start) + " after" + trace;
            for (const auto& l : f.p.rl.logs)
                if (l.rfind("RSS ", 0) == 0) why += " | " + l;
            return false;
        }
    }
    return true;
}

}  // namespace

namespace { std::string rs_frames(const std::vector<::CallFrame>& f); }

static void rsstep_rows() {
    // The mirrors of source_debug_test's SRCSTEP rows on z88dk fixtures: the same start (reached by running to a
    // breakpoint) and the same step sequence, on a reference machine's local step and over the wire.
    struct Row {
        const char*        id;
        const char*        desc;
        std::vector<RsSeq> seqs;
    };
    const std::vector<Row> rows = {
        {"RSSTEP-15", "sdcc __banked (SRCSTEP-01/02/03): Over, Into and Into, Into, Out through banked_call land as the local step",
         {{"master/sdcc-banked-run", 0x8CAE, "O"}, {"master/sdcc-banked-run", 0x8CAE, "I"},
          {"master/sdcc-banked-run", 0x8CAE, "IIU"}}},
        {"RSSTEP-16", "sccz80 __banked (SRCSTEP-11/12): Into, Into, Out and Over land as the local step",
         {{"v2.4/sccz80-banked-run", 0x8CCB, "IIU"}, {"v2.4/sccz80-banked-run", 0x8CCB, "O"}}},
        {"RSSTEP-17", "sccz80 -debug (SRCSTEP-04/05/06/09/10): Into, Over, Out across the -debug frame helpers land as the local step",
         {{"v2.4/sccz80-debug", 0x8CBE, "II"}, {"v2.4/sccz80-debug", 0x8CB5, "OO"}, {"v2.4/sccz80-debug", 0x8CBE, "IIU"},
          {"v2.4/sccz80-debug", 0x8CBE, "IO"}, {"v2.4/sccz80-debug", 0x8CBE, "IIO"}}},
        {"RSSTEP-18", "Over a line calling l_gintspsp (EX (SP),HL; JP (HL)) on three compilers (SRCSTEP-14/15/16)",
         {{"v2.4/sccz80-intarg", 0x8C6E, "O"}, {"master/sccz80-intarg", 0x8C6E, "O"}, {"master/80cc-intarg", 0x8C66, "O"}}},
        {"RSSTEP-19", "Out of accum one level up, and Over main's line 12 (SRCSTEP-17/18/21)",
         {{"v2.4/sccz80-intarg", 0x8C6E, "U"}, {"master/sccz80-intarg", 0x8C6E, "U"}, {"master/sccz80-intarg", 0x8C9D, "O"}}},
        {"RSSTEP-20", "Over a line calling l_long_sub (POP IX ... JP (IX)) on three compilers (SRCSTEP-22/23/24)",
         {{"v2.4/sccz80-longsw", 0x8CC8, "O"}, {"master/sccz80-longsw", 0x8CC8, "O"}, {"master/80cc-longsw", 0x8C83, "O"}}},
        {"RSSTEP-21", "Out of lsub one level up (SRCSTEP-25/26)",
         {{"v2.4/sccz80-longsw", 0x8CC8, "U"}, {"master/sccz80-longsw", 0x8CC8, "U"}}},
        {"RSSTEP-22", "Over a switch through l_case (POP HL; JP (HL) into the case body) on three compilers (SRCSTEP-29/30/31)",
         {{"v2.4/sccz80-longsw", 0x8CF4, "O"}, {"master/sccz80-longsw", 0x8CF4, "O"}, {"master/80cc-longsw", 0x8CB4, "O"}}},
        {"RSSTEP-23", "Out of sw from a case body (SRCSTEP-34/35)",
         {{"v2.4/sccz80-longsw", 0x8D20, "U"}, {"master/sccz80-longsw", 0x8D20, "U"}}},
        {"RSSTEP-25", "a __z88dk_callee routine with an internal JP (HL): Over it, and Out from its stage2 (SRCSTEP-41/42/45/46)",
         {{"v2.4/sccz80-calleejp", 0x8C7F, "O", 12}, {"master/sccz80-calleejp", 0x8C75, "O", 12},
          {"v2.4/sccz80-calleejp", 0x8C7F, "R8CD6U"}, {"master/sccz80-calleejp", 0x8C75, "R8CC8U"}}},
    };
    for (const Row& r : rows) {
        std::string why;
        bool ok = true;
        for (const RsSeq& q : r.seqs) {
            std::string w;
            if (!rs_run_seq(q, w)) {
                ok = false;
                why += w + "; ";
            }
        }
        check(r.id, r.desc, ok, why);
    }

    // ---- synthetic programs (bytes at 0x8000..0x803F or 0x9000..0x901F, which the rig leaves clean) ----
    {   // RSSTEP-30: more than two exits
        Bytes code = {0xFE, 0x01, 0x28, 0x0E, 0xFE, 0x02, 0x28, 0x0E, 0xFE, 0x03, 0xCA, 0x20, 0x80};
        code.resize(0x30, 0x00);
        bool ok = true;
        std::string why;
        int continues_ok = 0, adds_ok = 0, removes_ok = 0, runs = 0;
        for (SS kind : {SS::Into, SS::Over}) {
            for (uint8_t a : {1, 2, 3, 0}) {
                RsPair r(code);
                r.sld({{1, 0x8000}, {2, 0x800D}, {3, 0x8012}, {4, 0x8016}, {5, 0x8020}});
                r.a_reg(a);
                r.pc(0x8000);
                r.p.link->mark();
                std::string trace;
                const bool same = rs_step(r.p, kind, trace);
                ++runs;
                ok = ok && same;
                if (!same) why += "A=" + std::to_string(a) + " after" + trace + "; ";
                continues_ok += r.p.link->count_since(CMD_CONTINUE) == 1;
                adds_ok += r.p.link->count_since(CMD_ADD_BREAKPOINT) == 2;
                removes_ok += r.p.link->count_since(CMD_REMOVE_BREAKPOINT) == 2;
            }
        }
        check("RSSTEP-30", "a statement with four exits (CP/JR Z/JP Z), A = 1, 2, 3, 0: Into and Over land as the local "
                           "step, and each step is ONE CMD_CONTINUE with exactly two CMD_ADD_BREAKPOINT and two "
                           "CMD_REMOVE_BREAKPOINT",
              ok && runs == 8 && continues_ok == 8 && adds_ok == 8 && removes_ok == 8,
              why + std::to_string(continues_ok) + "/" + std::to_string(adds_ok) + "/" + std::to_string(removes_ok));
    }
    {   // RSSTEP-31: recursion
        // LD A,4 / CALL f / JR $ ; f: DEC A / JR Z,done / CALL f / NOP / done: RET
        Bytes code = {0x3E, 0x04, 0xCD, 0x10, 0x80, 0x18, 0xFE};
        code.resize(0x10, 0x00);
        const Bytes f = {0x3D, 0x28, 0x05, 0xCD, 0x10, 0x80, 0x00, 0x00, 0xC9};
        code.insert(code.end(), f.begin(), f.end());   // f at 0x8010: DEC A; JR Z,+5 -> 0x8018; CALL 8010 at 8013; NOP at 8016
        RsPair r(code);
        r.sld({{1, 0x8000}, {2, 0x8002}, {3, 0x8005}, {4, 0x8010}, {5, 0x8011}, {6, 0x8013}, {7, 0x8016}, {8, 0x8018}});
        std::string trace;
        bool ok = true;
        const char* seq = "IIIIIIOIOOOUIUIO";   // 12+ steps; stops when a step differs
        int n = 0;
        for (const char* c = seq; *c && ok; ++c, ++n) {
            const SS k = *c == 'I' ? SS::Into : *c == 'O' ? SS::Over : SS::Out;
            if (r.p.ref.dbg->registers().PC == 0x8005) break;   // JR $ never ends: the sequence is over
            ok = rs_step(r.p, k, trace);
        }
        check("RSSTEP-31", "recursion (f calls itself to depth 4): a sequence of Into, Over and Out steps lands as the "
                           "local step at every step, Over of the outermost CALL f among them (its return point is hit "
                           "three times deeper first)",
              ok && n >= 12, std::to_string(n) + " steps:" + trace);
    }
    {   // RSSTEP-COST-01 / -02, RSSTEP-08
        RsPair r({0x00, 0x00, 0x00, 0x00});
        r.sld({{1, 0x8000}, {2, 0x8002}});
        r.p.link->mark();
        std::string trace;
        const bool a = rs_step(r.p, SS::Over, trace);
        const int c1 = r.p.link->count_since(CMD_CONTINUE), b1 = r.p.link->count_since(CMD_ADD_BREAKPOINT);
        r.pc(0x8000);
        r.p.link->mark();
        const bool b = rs_step(r.p, SS::Into, trace);
        const int c2 = r.p.link->count_since(CMD_CONTINUE), b2 = r.p.link->count_since(CMD_ADD_BREAKPOINT);
        check("RSSTEP-COST-01", "Into and Over of a call-free statement with a single exit: exactly one CMD_CONTINUE "
                                "and no CMD_ADD_BREAKPOINT each",
              a && b && c1 == 1 && b1 == 0 && c2 == 1 && b2 == 0, trace);
    }
    {
        // CALL f; NOP ... f at 0x9000: NOP / RET
        Bytes code = {0xCD, 0x00, 0x90, 0x00};
        code.resize(0x30, 0x00);
        code.resize(0x1000 + 0x2, 0x00);   // up to 0x9002 relative to 0x8000
        code[0x1000] = 0x00;
        code[0x1001] = 0xC9;
        RsPair r(code);
        r.sld({{1, 0x8000}, {2, 0x8003}});
        r.p.link->mark();
        std::string trace;
        const bool a = rs_step(r.p, SS::Over, trace);
        const int cont = r.p.link->count_since(CMD_CONTINUE);
        const int adds = r.p.link->count_since(CMD_ADD_WATCHPOINT), rems = r.p.link->count_since(CMD_REMOVE_WATCHPOINT);
        check("RSSTEP-COST-02", "Over a line with one call: lands as the local step; CMD_CONTINUE count pinned at 2 (the "
                                "CALL single-stepped, then the callee's leg to its return point, which is the boundary), "
                                "and every CMD 42 has its CMD 43",
              a && cont == 2 && adds >= 1 && adds == rems, trace + " continues=" + std::to_string(cont) + " watches=" +
                                                                std::to_string(adds) + "/" + std::to_string(rems));
    }
    {   // RSSTEP-08: JR $
        RsPair r({0x18, 0xFE, 0x00, 0x00}, false, 300);
        r.sld({{1, 0x8000}, {2, 0x8002}});
        const Result a = r.p.ref.dbg->source_step(r.p.rc, SS::Over);
        const Result b = r.p.remote->source_step(r.p.ra, SS::Over);
        bool warned = false;
        for (const auto& l : r.p.rl.logs) warned = warned || l.find("no stop within the target's response timeout") != std::string::npos;
        check("RSSTEP-08", "JR $: the remote step ends at the response timeout, paused, Ok, with the warning, at the PC "
                           "the local step also ends at",
              a == Result::Ok && b == Result::Ok && r.p.remote->state().paused && warned &&
                  r.p.remote->registers().PC == r.p.ref.dbg->registers().PC &&
                  r.p.remote->state().pause_reason.kind == PauseReason::Kind::Step);
    }
    {   // RSSTEP-40: run_to_source_line on a line with two starts
        Bytes code = {0x18, 0x0E};   // JR 0x8010
        code.resize(0x10, 0x00);
        code.push_back(0x00);
        RsPair r(code);
        r.sld({{1, 0x8000}, {3, 0x8002}, {4, 0x8008}, {3, 0x8010}});
        const Result a = r.p.ref.dbg->run_to_source_line(r.p.rc, "x.asm:3");
        const Result b = r.p.remote->run_to_source_line(r.p.ra, "x.asm:3");
        bool refd = false, remd = false;
        for (int i = 0; i < 400 && !refd; ++i) {
            r.p.ref_tick();
            refd = r.p.ref.dbg->state().paused;
        }
        for (int i = 0; i < 400 && !remd; ++i) {
            r.p.tick();
            remd = r.p.remote->state().paused;
        }
        const auto sa = r.p.ref.dbg->state(), sb = r.p.remote->state();
        check("RSSTEP-40", "run_to_source_line on a line with two starts (the program reaches the second): both stop at "
                           "0x8010 with RunTo, at that address",
              a == Result::Ok && b == Result::Ok && sa.paused && sb.paused && sa.pc == 0x8010 && sb.pc == 0x8010 &&
                  sa.pause_reason.kind == PauseReason::Kind::RunTo && sb.pause_reason.kind == PauseReason::Kind::RunTo &&
                  sa.pause_reason.addr == sb.pause_reason.addr,
              std::to_string(refd) + std::to_string(remd));
    }

    // ---- synthetic parity rows with a clean stack (SP = 0x9100, 0x9000..0x91FF zeroed on both machines) ----
    struct Prog {
        const char*                              id;
        const char*                              desc;
        Bytes                                    code;      // at 0x8000
        std::vector<std::pair<uint16_t, Bytes>>  extra;     // more bytes: (address, bytes)
        std::vector<std::pair<int, uint16_t>>    lines;
        std::vector<const char*>                 seqs;      // each a step string, run from a fresh PC = start
        uint16_t                                 start;
        bool                                     de_sweep;  // run each sequence for DE = 0, 1, 2
        uint16_t                                 bp = 0;    // a user Execute Stop on both machines
        uint16_t                                 wlo = 0, whi = 0;   // a user write watch on both
        bool                                     esx = false;
        int                                      tmo = 2000;
        bool                                     wread = false;   // the watch is a READ watch
        int                                      max_cont = 0;    // > 0: no step may send more CMD_CONTINUE than this
        bool                                     bp_false = false;   // the user breakpoint's condition is false
    };
    const auto pad = [](Bytes b, size_t n) { b.resize(n, 0x00); return b; };
    std::vector<Prog> progs;
    {   // RSSTEP-02/04: a mapped call
        Prog p{"RSSTEP-02", "a mapped call: Into enters the callee, Into Out lands after the CALL, Over runs it through, "
                            "Into Over through the whole routine (SRCDBG-STEP-04/05/07 shapes)",
               pad({0xCD, 0x10, 0x80, 0x00, 0x18, 0xFE}, 0x10), {}, {}, {"I", "IU", "O", "IIIU", "IIII"}, 0x8000, false};
        const Bytes f = {0x00, 0xC9};   // 8010: NOP ; RET
        p.code.insert(p.code.end(), f.begin(), f.end());
        p.lines = {{1, 0x8000}, {2, 0x8003}, {3, 0x8004}, {4, 0x8010}, {5, 0x8011}};
        progs.push_back(p);
    }
    {   // RSSTEP-03: the loop
        progs.push_back({"RSSTEP-03", "Into round a two-line loop (JP $8000)", {0x00, 0xC3, 0x00, 0x80}, {},
                         {{1, 0x8000}, {2, 0x8001}}, {"IIIIII"}, 0x8000, false});
    }
    {   // RSSTEP-07: Out with no frame
        progs.push_back({"RSSTEP-07", "Out with nothing to step out of is one instruction", {0x00, 0x00, 0x00, 0x18, 0xFE}, {},
                         {{1, 0x8000}, {2, 0x8001}, {3, 0x8002}}, {"U", "UU"}, 0x8000, false});
    }
    {   // RSSTEP-32: a JP (HL) dispatch
        Bytes code = {0x21, 0x30, 0x80, 0x19, 0x19, 0x7E, 0x23, 0x66, 0x6F, 0xE9};   // LD HL,tbl; ADD HL,DE x2; LD A,(HL); INC HL; LD H,(HL); LD L,A; JP (HL)
        code = pad(code, 0x10);
        code.resize(0x30, 0x00);
        for (uint8_t v : {0x10, 0x80, 0x14, 0x80, 0x18, 0x80}) code.push_back(v);
        progs.push_back({"RSSTEP-32", "a JP (HL) dispatch on one line (DE = 0, 1, 2): Into and Over land on the handler the "
                                      "local step lands on",
                         code, {}, {{1, 0x8000}, {2, 0x8010}, {3, 0x8014}, {4, 0x8018}}, {"I", "O"}, 0x8000, true});
    }
    {   // RSSTEP-33: a callee returning past an inline byte by EX (SP),HL; INC HL; EX (SP),HL; RET
        Bytes code = {0xCD, 0x10, 0x80, 0x55, 0x00, 0x18, 0xFE};   // CALL 8010 ; DEFB 55 ; NOP ; JR $
        code = pad(code, 0x10);
        for (uint8_t v : {0xE3, 0x23, 0xE3, 0xC9}) code.push_back(v);
        progs.push_back({"RSSTEP-33", "a callee returning past an inline DEFB by EX (SP),HL; INC HL; EX (SP),HL; RET: Over "
                                      "lands after the DEFB, Into and Over as the local step",
                         code, {}, {{1, 0x8000}, {2, 0x8004}, {3, 0x8005}, {4, 0x8010}}, {"O", "I", "IIIII"}, 0x8000, false});
    }
    {   // RSSTEP-41: a routine at the start level that pops its return address and stores it again, then jumps
        Bytes code = pad({0xCD, 0x10, 0x80, 0x00, 0x18, 0xFE}, 0x10);   // CALL 8010 ; NOP ; JR $
        // 8010: POP HL; POP DE; PUSH HL; LD IX,8019; JP (IX) | 8019: CALL 8030; 801C: NOP; 801D: RET | 8030: NOP; RET
        const Bytes f = {0xE1, 0xD1, 0xE5, 0xDD, 0x21, 0x19, 0x80, 0xDD, 0xE9, 0xCD, 0x30, 0x80, 0x00, 0xC9};
        code.insert(code.end(), f.begin(), f.end());
        code.resize(0x30, 0x00);
        code.push_back(0x00);
        code.push_back(0xC9);
        progs.push_back({"RSSTEP-41", "a routine popping its return address, storing it again and jumping inside the line "
                                      "(POP HL; POP DE; PUSH HL; JP (IX)) before a call: Over from its first line lands "
                                      "as the local step (the walk leg's watch on the return slot, then the stored copy)",
                         code, {}, {{1, 0x8000}, {2, 0x8003}, {3, 0x8004}, {4, 0x8010}, {5, 0x801C}, {6, 0x801D}, {7, 0x8030}, {8, 0x8031}},
                         {"IO", "IOO"}, 0x8000, false});
    }
    const auto call_prog = [&]() {   // CALL 8010 ; NOP ; JR $ ; 8010: NOP ; RET
        Bytes c = pad({0xCD, 0x10, 0x80, 0x00, 0x18, 0xFE}, 0x10);
        c.push_back(0x00);
        c.push_back(0xC9);
        return c;
    };
    const std::vector<std::pair<int, uint16_t>> call_lines = {{1, 0x8000}, {2, 0x8003}, {3, 0x8004}, {4, 0x8010}, {5, 0x8011}};
    progs.push_back({"RSSTEP-01", "Into through a two-instruction statement, then the next (SRCDBG-STEP-02/03)",
                     {0x00, 0x00, 0x00, 0x18, 0xFE}, {}, {{1, 0x8000}, {2, 0x8002}}, {"I", "II"}, 0x8000, false});
    progs.push_back({"RSSTEP-04", "Over runs a call through (SRCDBG-STEP-07)", call_prog(), {}, call_lines, {"O"}, 0x8000, false});
    progs.push_back({"RSSTEP-05", "an Execute Stop inside the statement ends the step before it runs; the next step steps off it "
                                  "(SRCDBG-STEP-08/09)",
                     {0x00, 0x00, 0x00, 0x18, 0xFE}, {}, {{1, 0x8000}, {2, 0x8003}}, {"II"}, 0x8000, false, 0x8001});
    progs.push_back({"RSSTEP-06", "a write watch inside a stepped-over call ends the step with Watch (SRCDBG-STEP-10)",
                     [&] { Bytes c = pad({0xCD, 0x10, 0x80, 0x00, 0x18, 0xFE}, 0x10); for (uint8_t v : {0x32, 0x10, 0x90, 0xC9}) c.push_back(v); return c; }(),
                     {}, {{1, 0x8000}, {2, 0x8003}, {3, 0x8010}}, {"O"}, 0x8000, false, 0, 0x9010, 0x9010});
    progs.push_back({"RSSTEP-09", "Out whose caller returns into unmapped code stops at the first mapped position after it "
                                  "(SRCDBG-STEP-14)",
                     call_prog(), {}, {{3, 0x8004}, {1, 0x8010}, {2, 0x8011}}, {"IU"}, 0x8000, false});
    progs.push_back({"RSSTEP-10", "a watch on the step's last instruction, then a step (SRCDBG-STEP-16/17)",
                     {0x00, 0x32, 0x10, 0x90, 0x00, 0x18, 0xFE}, {}, {{1, 0x8000}, {2, 0x8004}}, {"O", "OI"}, 0x8000, false,
                     0, 0x9010, 0x9010});
    progs.push_back({"RSSTEP-11", "a step from inside a statement's range (SRCDBG-STEP-18/19)",
                     {0x00, 0x00, 0x00, 0x18, 0xFE}, {}, {{1, 0x8000}, {2, 0x8003}}, {"I", "O"}, 0x8001, false});
    progs.push_back({"RSSTEP-12", "a 200-byte DD run is one instruction: no stop inside it, a record inside it is no boundary "
                                  "(SRCDBG-STEP-PFX-02)",
                     [&] { Bytes c(203, 0xDD); c[200] = 0x00; c[201] = 0x18; c[202] = 0xFE; return c; }(), {},
                     {{1, 0x8000}, {9, 0x8064}, {2, 0x80C8}, {3, 0x80C9}}, {"I", "O"}, 0x8000, false});
    progs.push_back({"RSSTEP-13", "DI : HALT: the step ends at the HALT, as the local step (SRCDBG-HALT-01)",
                     {0xF3, 0x76, 0x00}, {}, {{1, 0x8000}, {2, 0x8002}}, {"O"}, 0x8000, false, 0, 0, 0, false, 300});
    progs.push_back({"RSSTEP-14", "a user Execute Stop inside a stepped-over call ends the step with Breakpoint on both "
                                  "(SRCDBG-GATE-01/02)",
                     call_prog(), {}, call_lines, {"O"}, 0x8000, false, 0x8010});
    progs.push_back({"RSSTEP-24", "a hand-asm callee that pops its return address and arguments and returns by JP (HL): Over "
                                  "and Into/Over lands as the local step (SRCSTEP-36)",
                     [&] { Bytes c = pad({0xD5, 0xCD, 0x10, 0x80, 0x00, 0x18, 0xFE}, 0x10); for (uint8_t v : {0xE1, 0xD1, 0xE5, 0xE9}) c.push_back(v); return c; }(),
                     {}, {{1, 0x8000}, {2, 0x8001}, {3, 0x8004}, {4, 0x8005}, {5, 0x8010}}, {"O", "IOO"}, 0x8001, false});
    progs.push_back({"RSSTEP-26", "a tail JP pushes no frame: Out from the jumped-to routine returns to f's caller (SRCSTEP-07)",
                     [&] { Bytes c = pad({0xCD, 0x10, 0x80, 0x00, 0x18, 0xFE}, 0x10); for (uint8_t v : {0xC3, 0x20, 0x80}) c.push_back(v); c = pad(c, 0x20); c.push_back(0x00); c.push_back(0xC9); return c; }(),
                     {}, {{1, 0x8000}, {2, 0x8003}, {3, 0x8004}, {4, 0x8010}, {5, 0x8020}, {6, 0x8021}}, {"IIU", "IIIU"}, 0x8000, false});
    progs.push_back({"RSSTEP-27", "Over and Into a line holding an esxDOS RST $08 serviced by the shim (SRCSTEP-13)",
                     {0xCF, 0x9A, 0x00, 0x18, 0xFE}, {}, {{1, 0x8000}, {2, 0x8002}}, {"O", "I"}, 0x8000, false, 0, 0, 0, true});
    progs.push_back({"RSSTEP-36", "a user breakpoint on the statement a step ends at does not stop it: Step on both",
                     call_prog(), {}, call_lines, {"O"}, 0x8000, false, 0x8003});
    {   // RSSTEP-42: a user read watch on the stepped-over call's return slot, as the local step
        progs.push_back({"RSSTEP-42", "a user Read watch on a stepped-over call's return slot: the RET that reads it stops "
                                      "the step with Watch, as the local step",
                         call_prog(), {}, call_lines, {"O"}, 0x8000, false, 0, 0x90FE, 0x90FF, false, 2000, true});
    }
    {   // RSSTEP-45: a user breakpoint with a false condition inside a stepped-over call does not end the step
        progs.push_back({"RSSTEP-45", "a user Execute breakpoint whose condition is false inside a stepped-over call is resumed by the "
                                      "facade and the step lands after the call, as the local step",
                         call_prog(), {}, call_lines, {"O"}, 0x8000, false, 0x8011, 0, 0, false, 2000, false, 0, true});
    }
    {   // RSSTEP-43: a callee that pops its return address, stores it again and loops (a __z88dk_callee routine)
        Bytes c = pad({0xD5, 0xCD, 0x10, 0x80, 0x00, 0x18, 0xFE}, 0x10);
        // POP HL; POP DE; PUSH HL; LD BC,6000; L: PUSH BC; POP BC; DEC BC; LD A,B; OR C; JR NZ,L; RET
        for (uint8_t v : {0xE1, 0xD1, 0xE5, 0x01, 0x70, 0x17, 0xC5, 0xC1, 0x0B, 0x78, 0xB1, 0x20, 0xF9, 0xC9}) c.push_back(v);
        progs.push_back({"RSSTEP-43", "a routine popping its return address, storing it again and looping 6000 times "
                                      "(__z88dk_callee): Over lands after the call as the local step, with a bounded number of "
                                      "CMD_CONTINUE (an opaque leg on the stored copy)",
                         c, {}, {{1, 0x8000}, {2, 0x8001}, {3, 0x8004}, {4, 0x8005}, {5, 0x8010}}, {"OO"}, 0x8000, false,
                         0, 0, 0, false, 2000, false, 12});
    }
    {   // RSSTEP-44: Into with a walk that overflows at a CALL to a mapped callee
        Bytes c = {0xAF, 0xCC, 0x00, 0x90};   // XOR A ; CALL Z,9000
        c.resize(4 + 2100, 0x00);
        c.push_back(0x18);
        c.push_back(0xFE);
        progs.push_back({"RSSTEP-44", "Into at a CALL whose walk overflows (2100 instructions on the line): the callee is MAPPED "
                                      "and the step ends at its first line, as the local Into",
                         c, {{0x9000, {0x00, 0xC9}}}, {{1, 0x8000}, {2, 0x9000}, {3, 0x9001}}, {"I"}, 0x8000, false});
    }
    {   // RSSTEP-46: a callee overwrites its stored return address, drops it with INC SP and leaves by JP (HL)
        Bytes c = pad({0xD5, 0xCD, 0x10, 0x80, 0x00, 0x00, 0x18, 0xFE}, 0x10);
        for (uint8_t v : {0xE1, 0xD1, 0xE5, 0x21, 0x34, 0x12, 0x22, 0xFE, 0x90, 0x33, 0x33, 0x21, 0x05, 0x80, 0xE9}) c.push_back(v);
        progs.push_back({"RSSTEP-46", "a callee stores its return address, overwrites the copy, drops it with INC SP and leaves by "
                                      "JP (HL): Over lands after the call as the local step (the copy watch sees the write, "
                                      "claims it, and the copy is dead)",
                         c, {}, {{1, 0x8000}, {2, 0x8001}, {3, 0x8005}, {4, 0x8006}, {5, 0x8010}}, {"OO"}, 0x8000, false});
    }
    {   // RSSTEP-47: a callee POPs its stored copy again and jumps past an inline byte
        Bytes c = pad({0xD5, 0xCD, 0x10, 0x80, 0x55, 0x00, 0x18, 0xFE}, 0x10);
        for (uint8_t v : {0xE1, 0xD1, 0xE5, 0x06, 0x03, 0x10, 0xFE, 0xE1, 0x23, 0xE9}) c.push_back(v);
        progs.push_back({"RSSTEP-47", "a callee stores its return address, later POPs the copy and JPs past an inline DEFB: Over "
                                      "lands after the DEFB as the local step (a POP of the copy ends the copy leg)",
                         c, {}, {{1, 0x8000}, {2, 0x8001}, {3, 0x8005}, {4, 0x8006}, {5, 0x8010}}, {"OO"}, 0x8000, false});
    }
    for (const Prog& g : progs) {
        bool ok = true;
        std::string why;
        for (const char* seq : g.seqs) {
            for (int de = 0; de < (g.de_sweep ? 3 : 1); ++de) {
                RsPair r(g.code, g.esx, g.tmo);
                for (Machine* m : {&r.p.ref, &r.p.srv}) {
                    for (uint32_t a = 0x9000; a < 0x9200; ++a) m->emu.mmu().write(static_cast<uint16_t>(a), 0);
                    for (const auto& ex : g.extra)
                        for (size_t i = 0; i < ex.second.size(); ++i)
                            m->emu.mmu().write(static_cast<uint16_t>(ex.first + i), ex.second[i]);
                    if (g.id == std::string("RSSTEP-32"))
                        for (uint8_t i = 0; i < 6; ++i) m->emu.mmu().write(static_cast<uint16_t>(0x8030 + i), g.code[0x30 + i]);
                }
                // The stack first: switching the reference's tracker on rebuilds its frames from SP.
                r.p.ref.dbg->set_register(r.p.rc, RegId::SP, 0x9100);
                r.p.remote->set_register(r.p.ra, RegId::SP, 0x9100);
                r.sld(g.lines);
                r.p.ref.dbg->set_register(r.p.rc, RegId::DE, static_cast<uint16_t>(de));
                r.p.remote->set_register(r.p.ra, RegId::DE, static_cast<uint16_t>(de));
                r.pc(g.start);
                if (g.bp) {
                    jnext::dbg::Subscription bs = exec_sub(g.bp);
                    if (g.bp_false) bs.condition = [](const jnext::dbg::Event&, const Debugger&) { return false; };
                    r.p.ref.dbg->subscribe(r.p.rc, bs);
                    r.p.remote->subscribe(r.p.ra, bs);
                }
                if (g.whi) {
                    const Access wa = g.wread ? Access::Read : Access::Write;
                    r.p.ref.dbg->subscribe(r.p.rc, mem_sub(g.wlo, g.whi, wa));
                    r.p.remote->subscribe(r.p.ra, mem_sub(g.wlo, g.whi, wa));
                }
                std::string trace;
                for (const char* c = seq; *c && ok; ++c) {
                    r.p.link->mark();
                    ok = rs_step(r.p, *c == 'I' ? SS::Into : *c == 'O' ? SS::Over : SS::Out, trace);
                    const int cont = r.p.link->count_since(CMD_CONTINUE);
                    if (ok && g.max_cont > 0 && cont > g.max_cont) {
                        ok = false;
                        trace += " (" + std::to_string(cont) + " CMD_CONTINUE > " + std::to_string(g.max_cont) + ")";
                    }
                }
                if (!ok) why += std::string(seq) + " DE=" + std::to_string(de) + " after" + trace + "; ";
            }
        }
        check(g.id, g.desc, ok, why);
    }
    {   // RSSTEP-34: Into a line calling a large unmapped routine
        RsPair r({0x00});
        for (Machine* m : {&r.p.ref, &r.p.srv}) {
            for (uint32_t a = 0x9000; a < 0x9200; ++a) m->emu.mmu().write(static_cast<uint16_t>(a), 0);
            for (uint32_t a = 0x8040; a < 0x8940; ++a) m->emu.mmu().write(static_cast<uint16_t>(a), 0);   // 2304 NOPs
            m->emu.mmu().write(0x8940, 0xC9);   // RET
            const uint8_t prog[] = {0xCD, 0x40, 0x80, 0x00, 0x18, 0xFE};   // at 0xA000: CALL 8040 ; NOP ; JR $
            for (size_t i = 0; i < sizeof prog; ++i) m->emu.mmu().write(static_cast<uint16_t>(0xA000 + i), prog[i]);
        }
        r.p.ref.dbg->set_register(r.p.rc, RegId::SP, 0x9100);
        r.p.remote->set_register(r.p.ra, RegId::SP, 0x9100);
        rs_load_map(r.p, rs_sld(r.p.slot_page(5), {{1, 0xA000}, {2, 0xA003}, {3, 0xA004}}));
        r.pc(0xA000);
        r.p.link->mark();
        std::string trace;
        const bool a = rs_step(r.p, SS::Into, trace);
        const int cont = r.p.link->count_since(CMD_CONTINUE);
        check("RSSTEP-34", "Into a line that calls a 2304-instruction unmapped routine (past the walk's callee budget and its bound) lands on "
                           "the next line as the local step, with at most 6 CMD_CONTINUE",
              a && cont <= 6, trace + " continues=" + std::to_string(cont));
    }
    {   // RSSTEP-48: Into a line calling a large unmapped routine
        RsPair r({0x00});
        for (Machine* m : {&r.p.ref, &r.p.srv}) {
            for (uint32_t a = 0x9000; a < 0x9200; ++a) m->emu.mmu().write(static_cast<uint16_t>(a), 0);
            for (uint32_t a = 0x8040; a < 0x8940; ++a) m->emu.mmu().write(static_cast<uint16_t>(a), 0);   // 2304 NOPs
            m->emu.mmu().write(0x8940, 0xC9);   // RET
            m->emu.mmu().write(0x8040, 0xE1); m->emu.mmu().write(0x8041, 0xD1); m->emu.mmu().write(0x8042, 0xE5);   // POP HL; POP DE; PUSH HL
            const uint8_t prog[] = {0xCD, 0x40, 0x80, 0x00, 0x18, 0xFE};   // at 0xA000: CALL 8040 ; NOP ; JR $
            for (size_t i = 0; i < sizeof prog; ++i) m->emu.mmu().write(static_cast<uint16_t>(0xA000 + i), prog[i]);
        }
        r.p.ref.dbg->set_register(r.p.rc, RegId::SP, 0x9100);
        r.p.remote->set_register(r.p.ra, RegId::SP, 0x9100);
        rs_load_map(r.p, rs_sld(r.p.slot_page(5), {{1, 0xA000}, {2, 0xA003}, {3, 0xA004}}));
        r.pc(0xA000);
        r.p.link->mark();
        std::string trace;
        const bool a = rs_step(r.p, SS::Into, trace);
        const int cont = r.p.link->count_since(CMD_CONTINUE);
        check("RSSTEP-48", "Into a line that calls a 2304-instruction unmapped routine that starts POP HL; POP DE; PUSH HL (the observed PUSH keeps the opaque frame) (past the walk's callee budget and its bound) lands on "
                           "the next line as the local step, with at most 6 CMD_CONTINUE",
              a && cont <= 6, trace + " continues=" + std::to_string(cont));
    }
    {   // RSSTEP-37: the user's breakpoints and watches survive a step; the step's own objects are all gone
        Bytes code = {0xFE, 0x01, 0x28, 0x0E, 0xFE, 0x02, 0x28, 0x0E, 0xFE, 0x03, 0xCA, 0x20, 0x80};
        code.resize(0x30, 0x00);
        RsPair r(code);
        r.sld({{1, 0x8000}, {2, 0x800D}, {3, 0x8012}, {4, 0x8016}, {5, 0x8020}});
        const auto b = r.p.remote->subscribe(r.p.ra, exec_sub(0x8030)).status;
        const auto w = r.p.remote->subscribe(r.p.ra, mem_sub(0x9010, 0x9011, Access::Write)).status;
        r.a_reg(3);
        r.pc(0x8000);
        std::string trace;
        const bool ok = rs_step(r.p, SS::Over, trace);
        check("RSSTEP-37", "a user breakpoint and a user watch added before a four-exit step are still held after it, "
                           "and every breakpoint the step added is removed again (CMD 40/41 and 42/43 balance)",
              b == Result::Ok && w == Result::Ok && ok &&
                  r.p.link->count(CMD_ADD_BREAKPOINT) - r.p.link->count(CMD_REMOVE_BREAKPOINT) == 1 &&
                  r.p.link->count(CMD_ADD_WATCHPOINT) - r.p.link->count(CMD_REMOVE_WATCHPOINT) == 1,
              trace);
    }

    {   // RSSTEP-35: what a read watch on a return slot sees (the facts the step's frame fate rests on)
        std::string detail;
        bool ok = true;
        for (int variant = 0; variant < 2; ++variant) {
            // 8000: CALL 8010 ; 8010: RET (variant 0) or POP HL ; NOP (variant 1)
            Bytes code = pad({0xCD, 0x10, 0x80, 0x00, 0x18, 0xFE}, 0x10);
            if (variant == 0) code.push_back(0xC9);
            else { code.push_back(0xE1); code.push_back(0x00); }
            RsPair r(code);
            for (Machine* m : {&r.p.ref, &r.p.srv})
                for (uint32_t a = 0x9000; a < 0x9200; ++a) m->emu.mmu().write(static_cast<uint16_t>(a), 0);
            r.p.remote->set_register(r.p.ra, RegId::SP, 0x9100);
            r.p.remote->subscribe(r.p.ra, mem_sub(0x90FE, 0x90FF, Access::Read));
            r.p.remote->run(r.p.ra);
            bool stopped = false;
            for (int i = 0; i < 400 && !stopped; ++i) {
                r.p.tick();
                stopped = r.p.remote->state().paused;
            }
            const auto reg = r.p.remote->registers();
            const bool want = variant == 0 ? (reg.PC == 0x8003 && reg.SP == 0x9100) : (reg.PC == 0x8011 && reg.SP == 0x9100);
            ok = ok && stopped && want;
            char b[64];
            std::snprintf(b, sizeof b, " v%d PC %04X SP %04X;", variant, reg.PC, reg.SP);
            detail += b;
        }
        check("RSSTEP-35", "a read watch on a call's return slot stops after the RET with PC = the return address and SP = slot + 2, "
                           "and after a POP HL of it with PC = the next instruction and SP = slot + 2",
              ok, detail);
    }
    {   // RSSTEP-39: trajectory parity on the C fixtures: from main, up to 8 steps in a fixed order, every landing equal
        struct Tr { const char* id; const char* fixture; };
        const Tr trs[] = {{"RSSTEP-39a", "master/sccz80-cvars"}, {"RSSTEP-39b", "master/sdcc-cvars"},
                          {"RSSTEP-39c", "master/80cc-cvars"},   {"RSSTEP-39d", "v2.4/sccz80-fc"},
                          {"RSSTEP-39e", "master/sdcc-floats"},  {"RSSTEP-39f", "master/sccz80-blocks"}};
        for (const Tr& t : trs) {
            Fx f(t.fixture);
            f.p.run_in_hook = true;
            f.p.ref.dbg->load_program_sidecars(f.nex);
            f.p.remote->load_program_sidecars(f.nex);
            f.p.ref.dbg->set_call_stack_enabled(f.p.rc, true);
            auto main_at = f.p.ref.dbg->symbols().lookup_name("_main");
            if (!main_at) main_at = f.p.ref.dbg->symbols().lookup_name("main");
            bool ok = main_at && rs_reach(f.p, *main_at);
            const size_t d_main = f.p.ref.dbg->call_stack().size();
            const auto* ml = f.p.ref.dbg->source_location();
            const std::string main_file = ml ? ml->file : std::string();
            std::string trace;
            int n = 0;
            static const char order[] = "IIOUOI";
            uint16_t last_pc = 0xFFFF;
            for (; ok && n < 8; ++n) {
                if (f.p.ref.dbg->registers().PC == last_pc) break;   // a terminal loop: each step would cost a timeout
                last_pc = f.p.ref.dbg->registers().PC;
                const auto* here = f.p.ref.dbg->source_location();
                if (!here || here->file != main_file) break;   // the local step left the program's own file (the runtime)
                char c = order[n % 6];
                // Out of main runs into the C runtime's exit loop (unmapped): the local step ends by its frame budget, the
                // remote one by the response timeout, at an arbitrary instruction of the loop (SRCDBG-STEP-13's class).
                if (c == 'U' && f.p.ref.dbg->call_stack().size() <= d_main) c = 'O';
                ok = rs_step(f.p, c == 'I' ? SS::Into : c == 'O' ? SS::Over : SS::Out, trace);
            }
            check(t.id, "from main, up to 8 source steps (Into, Into, Over, Out, Over, Into, ...) land where the local step lands "
                        "(PC, SP, line, reason), stopping early when the local step leaves the mapped program",
                  ok && n >= 2, std::string(t.fixture) + " " + std::to_string(n) + " steps:" + trace);
        }
    }
    {   // RCS-14: stale return addresses above the outermost frame (no source map: the walk cannot drop them)
        Pair p(pad({0xCD, 0x10, 0x80, 0x00, 0x18, 0xFE}, 0x10), false);
        p.run_in_hook = true;
        p.connect_remote();
        for (Machine* m : {&p.ref, &p.srv}) {
            for (uint32_t a = 0x9000; a < 0x9200; ++a) m->emu.mmu().write(static_cast<uint16_t>(a), 0);
            m->emu.mmu().write(0x8010, 0x00);
            m->emu.mmu().write(0x8011, 0x18);
            m->emu.mmu().write(0x8012, 0xFE);
            const uint8_t stale[] = {0xCD, 0x00, 0x90};   // a CALL at 0x8100 whose return address is left on the stack
            for (size_t i = 0; i < 3; ++i) m->emu.mmu().write(static_cast<uint16_t>(0x8100 + i), stale[i]);
            m->emu.mmu().write(0x9100, 0x03);
            m->emu.mmu().write(0x9101, 0x81);
        }
        p.ref.dbg->set_register(p.rc, RegId::SP, 0x9100);
        p.remote->set_register(p.ra, RegId::SP, 0x9100);
        p.ref.dbg->set_call_stack_enabled(p.rc, true);
        const bool at = rs_reach(p, 0x8011);
        const auto rem = p.remote->call_stack();
        const auto ref = p.ref.dbg->call_stack();
        const bool suffix = !rem.empty() && !ref.empty() && rem.back().caller_pc == ref.back().caller_pc &&
                            rem.back().target_pc == ref.back().target_pc && rem.back().sp_at_call == ref.back().sp_at_call;
        check("RCS-14", "without a source map the stale return address above the outermost frame (CALL at 0x8100) shows as "
                        "an older frame: both machines show it, and the reference marks it reconstructed (a rebuild, not a call it saw), "
                        "the real CALL tracked",
              at && suffix && rem.size() == 2 && rem.front().caller_pc == 0x8100 && rem.front().reconstructed &&
                  rem.back().reconstructed && ref.size() == 2 && ref.front().reconstructed && !ref.back().reconstructed,
              "remote [" + rs_frames(rem) + "] ref [" + rs_frames(ref) + "]");
    }
}

// RCS - the remote call_stack() (R3.4) against the reference machine's tracked one, at stops measured on z88dk
// fixtures. Each frame is "C<caller>><target>@<slot>" (R for an RST), oldest first.
namespace {

std::string rs_frames(const std::vector<::CallFrame>& f) {
    std::string out;
    for (const auto& x : f) {
        char b[40];
        std::snprintf(b, sizeof b, "%s%c%04X>%04X@%04X", out.empty() ? "" : " ",
                      x.type == ::CallType::RST ? 'R' : 'C', x.caller_pc, x.target_pc, x.sp_at_call);
        out += b;
    }
    return out;
}

struct RcsCase {
    const char*              id;
    const char*              fixture;
    std::vector<uint16_t>    reach;
    const char*              remote;     // the remote's frames, all of them ("" = only the newest is pinned: see `newest`)
    const char*              newest;     // the newest frame only, when `remote` is empty
    bool                     same_as_ref;
    bool                     iff_off;
};

}  // namespace

static void rcs_rows() {
    const std::vector<RcsCase> cases = {
        {"RCS-01", "master/sccz80-cvars", {0x8D3E}, "C8032>8D54@FF56 C8DD6>8CB9@FF33", "", true, false},
        {"RCS-02", "master/sdcc-cvars", {0x8C97}, "C8032>8C9F@FF56 C8CE3>8C48@FF3B", "", true, false},
        {"RCS-03", "master/80cc-cvars", {0x8DC6}, "C8032>8CD9@FF56 C8D98>8DB0@FF39", "", true, false},
        {"RCS-04", "v2.4/sccz80-debug", {0x8CBE, 0x8C78}, "C8032>8C92@FF56 C8CC6>8C78@FF4D", "", true, false},
        {"RCS-05", "v2.4/sccz80-intarg", {0x8C6E, 0x8C75}, "C8032>8C8B@FF56 C8C97>8C6B@FF4C", "", true, false},
        {"RCS-06", "master/sccz80-intarg", {0x8C75}, "C8032>8C8B@FF56 C8C96>8C6B@FF4C", "", true, false},
        {"RCS-07", "v2.4/sccz80-longsw", {0x8CC8, 0x8CE0}, "C8032>8D57@FF56 C8D72>8CC5@FF42", "", true, false},
        {"RCS-08", "v2.4/sccz80-longsw", {0x8CF4, 0x8D20}, "C8032>8D57@FF56 C8D81>8CF1@FF4A", "", true, false},
        {"RCS-09", "v2.4/sccz80-calleejp", {0x8C7F, 0x8CD6}, "", "C8C87>8CCD@FF48", false, false},
        {"RCS-10", "v2.4/sccz80-calleejp", {0x8C9B, 0x8BD3}, "", "C8CA3>8B8C@FF4C", false, false},
        {"RCS-11", "master/sdcc-banked-run", {0x8CAE, 0xC000}, "C8048>8CAE@BF9A C8080>8BC6@BF96", "", false, false},
        {"RCS-12", "master/sdcc-banked-run", {0x8CAE, 0x809F}, "C8048>8CAE@BF9A C807B>809F@BF96", "", false, false},
        {"RCS-13", "master/sccz80-cvars-banked", {0xC005, 0xC04C}, "C8048>8CC8@BF9A C8080>8BDF@BF91", "", false, true},
    };
    for (const RcsCase& c : cases) {
        std::string why;
        bool ok = true;
        {
            Fx f(c.fixture);
            f.p.ref.dbg->load_program_sidecars(f.nex);
            f.p.remote->load_program_sidecars(f.nex);
            f.p.ref.dbg->set_call_stack_enabled(f.p.rc, true);
            for (size_t i = 0; i < c.reach.size() && ok; ++i) {
                ok = rs_reach(f.p, c.reach[i]);
                if (ok && i == 0 && c.iff_off) {   // as SRCDBG-CVAL-10: no ROM here, so an interrupt would run away
                    for (Emulator* e : {&f.p.ref.emu, &f.p.srv.emu}) {
                        Z80Registers r = e->cpu().get_registers();
                        r.IFF1 = r.IFF2 = 0;
                        e->cpu().set_registers(r);
                    }
                }
            }
            if (!ok) {
                why = "never reached a stop";
            } else {
                const std::string rem = rs_frames(f.p.remote->call_stack());
                const std::string ref = rs_frames(f.p.ref.dbg->call_stack());
                bool all_rec = true;
                for (const auto& x : f.p.remote->call_stack()) all_rec = all_rec && x.reconstructed;
                const auto fr = f.p.remote->call_stack();
                const std::string newest = fr.empty() ? std::string() : rs_frames({fr.back()});
                if (*c.remote) ok = ok && rem == c.remote;
                else ok = ok && newest == c.newest;
                if (c.same_as_ref) ok = ok && rem == ref;
                ok = ok && all_rec;
                why = "remote [" + rem + "] ref [" + ref + "]";
            }
        }
        check(c.id, "the remote call_stack() at a measured stop is the frames the walk finds (all reconstructed), "
                    "and the reference machine's tracked ones where the two agree",
              ok, why);
    }
    {   // RCS-COST-02: the candidates' lines are fetched in ONE burst, whatever number of lines they are on
        Pair p;
        for (uint16_t a : {0x8000, 0x8100, 0x8200, 0x8300}) put(p, a, {0xCD, 0x00, 0x90});   // CALL 9000
        for (Machine* m : {&p.ref, &p.srv}) {
            for (uint32_t a = 0x9100; a < 0x9300; ++a) m->emu.mmu().write(static_cast<uint16_t>(a), 0);
            unsigned w = 0x9100;
            for (uint16_t ret : {0x8003, 0x8103, 0x8203, 0x8303}) {
                m->emu.mmu().write(static_cast<uint16_t>(w), ret & 0xFF);
                m->emu.mmu().write(static_cast<uint16_t>(w + 1), ret >> 8);
                w += 2;
            }
        }
        p.remote->set_register(p.ra, RegId::SP, 0x9100);
        p.link->mark();
        const auto fr = p.remote->call_stack();
        const int blocks = p.link->count_since(CMD_READ_MEM_BLOCKS), plain = p.link->count_since(CMD_READ_MEM);
        check("RCS-COST-02", "a stack of four return addresses whose CALLs lie on four different 256-byte lines: "
                             "call_stack() finds the four frames with exactly two CMD_READ_MEM_BLOCKS (the stack "
                             "window, then every candidate's line at once) and no CMD_READ_MEM",
              fr.size() == 4 && blocks == 2 && plain == 0,
              std::to_string(fr.size()) + " frames, blocks " + std::to_string(blocks) + " plain " + std::to_string(plain));
    }
    {   // RCS-COST-01
        Fx f("master/sccz80-cvars");
        f.p.ref.dbg->load_program_sidecars(f.nex);
        f.p.remote->load_program_sidecars(f.nex);
        const bool at = rs_reach(f.p, 0x8D3E);
        f.p.link->mark();
        const auto first = f.p.remote->call_stack();
        const int blocks = f.p.link->count_since(CMD_READ_MEM_BLOCKS), plain = f.p.link->count_since(CMD_READ_MEM);
        const size_t rounds = f.p.link->rounds;
        std::string ids;
        for (size_t i = f.p.link->mark_at; i < f.p.link->frames.size(); ++i) ids += " " + std::to_string(f.p.link->frames[i].first);
        f.p.link->mark();
        const auto second = f.p.remote->call_stack();
        check("RCS-COST-01", "call_stack() at a stop costs exactly two CMD_READ_MEM_BLOCKS (the stack window, then the bytes "
                             "before every possible return address), no CMD_READ_MEM, at most 5 rounds in all (the C frames' "
                             "own page reads included: measured 25 28 25 25 28), and a second call writes no frame",
              at && first.size() == 2 && second.size() == 2 && f.p.link->since() == 0 && blocks == 2 && plain == 0 && rounds <= 5 && ids == " 25 28 25 25 28",
              "blocks " + std::to_string(blocks) + " plain " + std::to_string(plain) + " rounds " + std::to_string(rounds) + " ids" + ids);
    }
}

// RSSTEP-50..54 - the source steps on the dezogif_ng profile (a stub that patches the program: ROM and its own
// pages cannot take a stop). FakeDezogif runs a real program; its "ROM" is page 91 (a page the stub reserves, but RAM
// here, so it can hold a routine that returns).
static bool dz_load_map(Dz& z, const std::vector<std::pair<int, uint16_t>>& lines) {
    const std::string dir = (fs::temp_directory_path() / ("jnext_rsstepdz_" + std::to_string(::getpid()) + "_" +
                                                           std::to_string(Fx::counter()++)))
                                .string();
    fs::create_directories(dir);
    const std::string sld = rs_sld(4, lines);
    {
        FILE* f = std::fopen((dir + "/x.sld").c_str(), "wb");
        if (f) {
            std::fwrite(sld.data(), 1, sld.size(), f);
            std::fclose(f);
        }
    }
    const auto r = z.d->load_source_map(dir + "/x.sld", true, false, false);
    std::error_code ec;
    fs::remove_all(dir, ec);
    return r.count > 0;
}

static void dzsrc_rows() {
    using SSd = Debugger::SourceStep;
    const std::vector<std::pair<int, uint16_t>> lines = {{1, 0x8000}, {2, 0x8001}, {3, 0x8004}, {4, 0x8005}};
    const std::vector<std::pair<int, uint16_t>> rst_lines = {{1, 0x8000}, {2, 0x8001}, {3, 0x8002}, {4, 0x8003}};
    {   // RSSTEP-50: Over and Into of a line that calls into memory the stub cannot patch
        std::string detail;
        bool ok = true;
        for (SSd k : {SSd::Over, SSd::Into}) {
            Dz z({0x00, 0xCD, 0x10, 0x20, 0x00, 0x18, 0xFE});   // NOP ; CALL $2010 ; NOP ; JR $
            ok = ok && z.up && dz_load_map(z, lines);
            z.f.emu().nextreg().write(0x51, 91);
            z.f.poke_page(91, 0x10, 0xC9);   // RET
            z.tgt->set_mmu_slot(3, 11);      // the client reads the slots again: slot 1 is now a page it cannot patch
            z.tgt->set_register(RegId::PC, 0x8001);
            const Result r = z.d->source_step(z.a, k);
            const auto st = z.d->state();
            ok = ok && r == Result::Ok && st.paused && st.pc == 0x8004;
            detail += " slot1=" + std::to_string(z.d->mmu_slots()[1].nr_page) + " r=" + std::to_string(static_cast<int>(r)) + " pc=" + std::to_string(st.pc) + ";";
        }
        check("RSSTEP-50", "dezogif_ng: Over and Into of a line holding CALL $2010 (slot 1 is a page the stub cannot patch) "
                           "land on the next line, 0x8004, as the local step does: the call runs as one opaque Over",
              ok, detail);
    }
    {   // RSSTEP-51: RST $10 (the ROM's)
        std::string detail;
        bool ok = true;
        for (SSd k : {SSd::Over, SSd::Into}) {
            Dz z({0x00, 0xD7, 0x00, 0x18, 0xFE});   // NOP ; RST $10 ; NOP ; JR $
            ok = ok && z.up && dz_load_map(z, rst_lines);
            // The stub owns slot 0: the "ROM" is moved under it behind the client's back, then a slot command makes the
            // client read the slots again (it learns slot 0 is now a page it cannot patch).
            z.f.emu().nextreg().write(0x50, 91);
            z.f.poke_page(91, 0x10, 0xC9);
            const Result m = z.tgt->set_mmu_slot(3, 11);
            z.tgt->set_register(RegId::PC, 0x8001);
            const Result r = z.d->source_step(z.a, k);
            const auto st = z.d->state();
            ok = ok && r == Result::Ok && st.paused && st.pc == 0x8002;
            detail += " slot0=" + std::to_string(static_cast<int>(m)) + " r=" + std::to_string(static_cast<int>(r)) + " pc=" +
                      std::to_string(st.pc) + ";";
        }
        check("RSSTEP-51", "dezogif_ng: Over and Into of a line holding RST $10 (into slot 0, ROM) land on the next line, "
                           "0x8002, as the local step does",
              ok, detail);
    }
    {   // RSSTEP-55: the ROM half of can_break_at(): a real ROM slot 0 (page 0xFF) under a source Over of RST $10
        Dz z({0x00, 0xD7, 0x00, 0x18, 0xFE});   // NOP ; RST $10 ; NOP ; JR $
        bool ok = z.up && dz_load_map(z, rst_lines);
        z.tgt->set_register(RegId::PC, 0x8001);
        const Result r = z.d->source_step(z.a, SSd::Over);
        check("RSSTEP-55", "dezogif_ng, the default ROM in slot 0: a source Over of a line holding RST $10 neither fails as Unsupported "
                           "nor is refused: the stop is armed at the return point (ROM is not breakable, the return point is)",
              ok && r != Result::Unsupported && r != Result::RefusedUnavailable, "r=" + std::to_string(static_cast<int>(r)));
    }
    {   // RSSTEP-56: a stepped-over callee tail-jumps into memory the stub cannot patch
        Dz z({0x00, 0xCD, 0x00, 0x90, 0x00, 0x18, 0xFE});
        bool ok = z.up && dz_load_map(z, lines);
        z.f.poke(0x9000, 0xC3); z.f.poke(0x9001, 0x10); z.f.poke(0x9002, 0x20);   // JP $2010
        z.f.emu().nextreg().write(0x51, 91);
        z.f.poke_page(91, 0x10, 0xC9);   // RET
        z.tgt->set_mmu_slot(3, 11);
        z.tgt->set_register(RegId::PC, 0x8001);
        const Result r = z.d->source_step(z.a, SSd::Over);
        check("RSSTEP-56", "dezogif_ng: Over of a line whose callee tail-jumps (JP $2010) into a page the stub cannot patch lands on the "
                           "next line, 0x8004, as the local step does (the call's return point is armed)",
              ok && r == Result::Ok && z.d->state().pc == 0x8004,
              "r=" + std::to_string(static_cast<int>(r)) + " pc=" + std::to_string(z.d->state().pc));
    }
    {   // RSSTEP-57: the same, Into, with the callee unmapped
        Dz z({0x00, 0xCD, 0x00, 0xA0, 0x00, 0x18, 0xFE});   // NOP ; CALL $A000 ; NOP ; JR $
        bool ok = z.up && dz_load_map(z, lines);
        z.f.poke(0xA000, 0xC3); z.f.poke(0xA001, 0x10); z.f.poke(0xA002, 0x20);   // JP $2010
        z.f.emu().nextreg().write(0x51, 91);
        z.f.poke_page(91, 0x10, 0xC9);
        z.tgt->set_mmu_slot(3, 11);
        z.tgt->set_register(RegId::PC, 0x8001);
        const Result r = z.d->source_step(z.a, SSd::Into);
        check("RSSTEP-57", "dezogif_ng: Into a line whose UNMAPPED callee tail-jumps into a page the stub cannot patch lands on the next "
                           "line, 0x8004 (the step remembers the call's return point)",
              ok && r == Result::Ok && z.d->state().pc == 0x8004,
              "r=" + std::to_string(static_cast<int>(r)) + " pc=" + std::to_string(z.d->state().pc));
    }
    {   // RSSTEP-58: a JP (HL) into the stand-in page
        Dz z({0x00, 0xCD, 0x00, 0x90, 0x00, 0x18, 0xFE});
        bool ok = z.up && dz_load_map(z, lines);
        for (uint8_t i = 0; i < 4; ++i) z.f.poke(static_cast<std::uint16_t>(0x9000 + i), std::array<uint8_t, 4>{0x21, 0x10, 0x20, 0xE9}[i]);   // LD HL,$2010 ; JP (HL)
        z.f.emu().nextreg().write(0x51, 91);
        z.f.poke_page(91, 0x10, 0xC9);
        z.tgt->set_mmu_slot(3, 11);
        z.tgt->set_register(RegId::PC, 0x8001);
        const Result r = z.d->source_step(z.a, SSd::Over);
        check("RSSTEP-58", "dezogif_ng: Over of a line whose callee leaves by JP (HL) into a page the stub cannot patch lands on the next "
                           "line, 0x8004",
              ok && r == Result::Ok && z.d->state().pc == 0x8004,
              "r=" + std::to_string(static_cast<int>(r)) + " pc=" + std::to_string(z.d->state().pc));
    }
    {   // RSSTEP-59: Over of the tail-jump line itself, at the level the step starts at
        Dz z({0x00, 0xCD, 0x00, 0x90, 0x00, 0x18, 0xFE});
        bool ok = z.up && dz_load_map(z, lines);
        z.f.poke(0x9000, 0xC3); z.f.poke(0x9001, 0x10); z.f.poke(0x9002, 0x20);   // JP $2010
        z.f.emu().nextreg().write(0x51, 91);
        z.f.poke_page(91, 0x10, 0xC9);
        z.tgt->set_mmu_slot(3, 11);
        z.tgt->set_register(RegId::PC, 0x8001);
        const Result a = z.d->source_step(z.a, SSd::Into);
        const uint16_t at = z.d->state().pc;
        const Result b = z.d->source_step(z.a, SSd::Over);
        check("RSSTEP-59", "dezogif_ng: Into a call lands on the callee's line 'JP $2010' (0x9000); Over of THAT line (the jump into a "
                           "page the stub cannot patch) lands after the call, 0x8004, as the local step does",
              ok && a == Result::Ok && at == 0x9000 && b == Result::Ok && z.d->state().pc == 0x8004,
              "into=" + std::to_string(static_cast<int>(a)) + " at=" + std::to_string(at) + " over=" +
                  std::to_string(static_cast<int>(b)) + " pc=" + std::to_string(z.d->state().pc));
    }
    {   // RSSTEP-60: Into's remembered return point must not outlive its call
        Dz z({0xCD, 0x00, 0x90, 0x00, 0x18, 0xFE});   // CALL $9000 ; NOP ; JR $
        bool ok = z.up && dz_load_map(z, {{1, 0x8000}, {2, 0x8003}, {3, 0x8004}, {4, 0x9000}});
        // 9000: CALL $A000 ; JP $2010   (A000: NOP ; RET)
        for (uint8_t i = 0; i < 6; ++i) z.f.poke(static_cast<std::uint16_t>(0x9000 + i), std::array<uint8_t, 6>{0xCD, 0x00, 0xA0, 0xC3, 0x10, 0x20}[i]);
        z.f.poke(0xA000, 0x00); z.f.poke(0xA001, 0xC9);
        z.f.emu().nextreg().write(0x51, 91);
        z.f.poke_page(91, 0x10, 0xC9);
        z.tgt->set_mmu_slot(3, 11);
        z.tgt->set_register(RegId::PC, 0x8000);
        const Result a = z.d->source_step(z.a, SSd::Into);
        const uint16_t at = z.d->state().pc;
        const Result b = z.d->source_step(z.a, SSd::Into);
        check("RSSTEP-60", "dezogif_ng: Into a line that calls an unmapped routine (it returns) and then jumps into a page the stub "
                           "cannot patch lands after the first call, 0x8003: the call's return point is not used once it returned",
              ok && a == Result::Ok && at == 0x9000 && b == Result::Ok && z.d->state().pc == 0x8003,
              "into=" + std::to_string(static_cast<int>(a)) + " at=" + std::to_string(at) + " into2=" +
                  std::to_string(static_cast<int>(b)) + " pc=" + std::to_string(z.d->state().pc));
    }
    {   // RSSTEP-61: Out of a routine that ends by a tail jump into unbreakable memory
        Dz z({0x00, 0xCD, 0x00, 0x90, 0x00, 0x18, 0xFE});
        bool ok = z.up && dz_load_map(z, lines);
        for (uint8_t i = 0; i < 4; ++i) z.f.poke(static_cast<std::uint16_t>(0x9000 + i), std::array<uint8_t, 4>{0x00, 0xC3, 0x10, 0x20}[i]);   // NOP ; JP $2010
        z.f.emu().nextreg().write(0x51, 91);
        z.f.poke_page(91, 0x10, 0xC9);
        z.tgt->set_mmu_slot(3, 11);
        z.tgt->set_register(RegId::PC, 0x8001);
        const Result a = z.d->source_step(z.a, SSd::Into);
        const Result b = z.d->source_step(z.a, SSd::Out);
        check("RSSTEP-61", "dezogif_ng: Out of a routine that ends in a tail jump into a page the stub cannot patch lands after the call, "
                           "0x8004",
              ok && a == Result::Ok && b == Result::Ok && z.d->state().pc == 0x8004,
              "into=" + std::to_string(static_cast<int>(a)) + " out=" + std::to_string(static_cast<int>(b)) + " pc=" +
                  std::to_string(z.d->state().pc));
    }
    {   // RSSTEP-62: run_to_source_line on a line that lives in a page the stub cannot patch
        Dz z({0x00, 0x18, 0xFE});
        bool ok = z.up;
        z.f.emu().nextreg().write(0x51, 91);
        z.tgt->set_mmu_slot(3, 11);
        const std::string dir = (fs::temp_directory_path() / ("jnext_rsstepdz3_" + std::to_string(::getpid()))).string();
        fs::create_directories(dir);
        {
            const std::string sld = "|SLD.data.version|1\nx.asm|1||0" + std::string(kNextDeviceRs) + "x.asm|7||0|91|8208|T|\n";   // page 91, 0x2010
            FILE* f = std::fopen((dir + "/x.sld").c_str(), "wb");
            if (f) { std::fwrite(sld.data(), 1, sld.size(), f); std::fclose(f); }
        }
        z.d->load_source_map(dir + "/x.sld", true, false, false);
        std::error_code ec;
        fs::remove_all(dir, ec);
        const Result r = z.d->run_to_source_line(z.a, "x.asm:7");
        check("RSSTEP-62", "dezogif_ng: run_to_source_line on a line that exists only in a page the stub cannot patch is refused "
                           "(RefusedUnavailable, nothing armed), not accepted and never reached",
              ok && (r == Result::RefusedUnavailable || r == Result::Unsupported), "r=" + std::to_string(static_cast<int>(r)));
    }
    {   // RSSTEP-63: a jump into unbreakable memory with no open call to return to is refused, with a line, the PC unmoved
        Dz z({0x00, 0xC3, 0x10, 0x20, 0x18, 0xFE});   // NOP ; JP $2010 ; JR $
        bool ok = z.up && dz_load_map(z, {{1, 0x8000}, {2, 0x8001}, {3, 0x8004}});
        z.f.emu().nextreg().write(0x51, 91);
        z.f.poke_page(91, 0x10, 0xC9);
        z.tgt->set_mmu_slot(3, 11);
        z.tgt->set_register(RegId::PC, 0x8001);
        const Result r = z.d->source_step(z.a, SSd::Over);
        bool logged = false;
        for (const auto& l : z.sl.logs) logged = logged || l.find("Source step refused") != std::string::npos;
        check("RSSTEP-63", "dezogif_ng: Over of a line that jumps into a page the stub cannot patch, with no call open to return to, is "
                           "refused (RefusedUnavailable) with a 'Source step refused' line and the PC unmoved: never a silent Unsupported",
              ok && r == Result::RefusedUnavailable && logged && z.d->state().pc == 0x8001,
              "r=" + std::to_string(static_cast<int>(r)) + " pc=" + std::to_string(z.d->state().pc));
    }
    {   // RSSTEP-64/65: a statement with a breakable exit AND a jump into unbreakable memory
        for (int into = 0; into < 2; ++into) {
            Dz z({0xCD, 0x00, 0x90, 0x00, 0x18, 0xFE});   // CALL $9000 ; NOP ; JR $
            bool ok = z.up && dz_load_map(z, {{1, 0x8000}, {2, 0x8003}, {3, 0x8004}, {4, 0x9000}, {5, 0x9006}});
            // 9000: XOR A ; JR Z,9006 ; JP $2010 | 9006: NOP ; RET
            for (uint8_t i = 0; i < 8; ++i) z.f.poke(static_cast<std::uint16_t>(0x9000 + i), std::array<uint8_t, 8>{0xAF, 0x28, 0x03, 0xC3, 0x10, 0x20, 0x00, 0xC9}[i]);
            z.f.emu().nextreg().write(0x51, 91);
            z.f.poke_page(91, 0x10, 0xC9);
            z.tgt->set_mmu_slot(3, 11);
            z.tgt->set_register(RegId::PC, 0x8000);
            const Result a = z.d->source_step(z.a, SSd::Into);
            const uint16_t at = z.d->state().pc;
            const Result b = z.d->source_step(z.a, into ? SSd::Into : SSd::Over);
            check(into ? "RSSTEP-65" : "RSSTEP-64",
                  into ? "dezogif_ng: Into at a line holding a branch to the next line AND a jump into a page the stub cannot patch lands on "
                         "the next line, 0x9006, as the local step does (the branch's target stays armed beside the call's return point)"
                       : "dezogif_ng: Over of a line holding a branch to the next line AND a jump into a page the stub cannot patch lands on "
                         "the next line, 0x9006, as the local step does",
                  ok && a == Result::Ok && at == 0x9000 && b == Result::Ok && z.d->state().pc == 0x9006,
                  "into=" + std::to_string(static_cast<int>(a)) + " at=" + std::to_string(at) + " step2=" +
                      std::to_string(static_cast<int>(b)) + " pc=" + std::to_string(z.d->state().pc));
        }
    }
    {   // RSSTEP-66: RET Z at the PC (observed), Z clear, its taken target in unbreakable memory: the fall-through is still armed
        Dz z({0x00, 0xCD, 0x00, 0x90, 0x00, 0x18, 0xFE});
        bool ok = z.up && dz_load_map(z, {{1, 0x8000}, {2, 0x8001}, {3, 0x8004}, {4, 0x8005}, {5, 0x9000}, {6, 0x9007}, {7, 0x9008}});
        // 9000: LD HL,$2010 ; PUSH HL ; LD A,1 ; OR A | 9007: RET Z | 9008: NOP ; RET   (the final RET goes to $2010, whose RET
        // pops the call's own return address)
        const std::uint8_t fn[10] = {0x21, 0x10, 0x20, 0xE5, 0x3E, 0x01, 0xB7, 0xC8, 0x00, 0xC9};
        for (uint8_t i = 0; i < 10; ++i) z.f.poke(static_cast<std::uint16_t>(0x9000 + i), fn[i]);
        z.f.emu().nextreg().write(0x51, 91);
        z.f.poke_page(91, 0x10, 0xC9);
        z.tgt->set_mmu_slot(3, 11);
        z.tgt->set_register(RegId::PC, 0x8001);
        const Result a  = z.d->source_step(z.a, SSd::Into);
        const Result a2 = z.d->source_step(z.a, SSd::Over);   // the setup lines, up to RET Z
        const uint16_t at = z.d->state().pc;
        const Result b = z.d->source_step(z.a, SSd::Over);
        check("RSSTEP-66", "dezogif_ng: Over of RET Z with Z clear, whose taken target ($2010) is in a page the stub cannot patch, lands on "
                           "the fall-through, 0x9008, as the local step does (the branch the step does not take stays armed)",
              ok && a == Result::Ok && a2 == Result::Ok && at == 0x9007 && b == Result::Ok && z.d->state().pc == 0x9008,
              "a=" + std::to_string(static_cast<int>(a)) + std::to_string(static_cast<int>(a2)) + " at=" + std::to_string(at) + " b=" +
                  std::to_string(static_cast<int>(b)) + " pc=" + std::to_string(z.d->state().pc));
    }
    {   // RSSTEP-52: a stepped-over call into RAM, exact with no Watchpoints
        Dz z({0x00, 0xCD, 0x00, 0x90, 0x00, 0x18, 0xFE});   // NOP ; CALL $9000 ; NOP ; JR $
        bool ok = z.up && dz_load_map(z, lines);
        z.f.poke(0x9000, 0x00);
        z.f.poke(0x9001, 0xC9);
        z.tgt->set_register(RegId::PC, 0x8001);
        const bool no_wp = !z.d->capabilities().has(Capability::Watchpoints);
        const Result r = z.d->source_step(z.a, SS::Over);
        const auto st  = z.d->state();
        check("RSSTEP-52", "dezogif_ng (no Watchpoints): one source Over through a CALL into RAM lands on the next line, 0x8004, "
                           "exactly (the callee single-stepped)",
              ok && no_wp && r == Result::Ok && st.paused && st.pc == 0x8004,
              "r=" + std::to_string(static_cast<int>(r)) + " pc=" + std::to_string(st.pc));
    }
    {   // RSSTEP-53: run_to_source_line on a line with two starts
        Dz z({0x18, 0x0E});   // JR $8010
        bool ok = z.up;
        const std::string dir = (fs::temp_directory_path() / ("jnext_rsstepdz2_" + std::to_string(::getpid()))).string();
        fs::create_directories(dir);
        {
            const std::string sld = rs_sld(4, {{1, 0x8000}, {3, 0x8002}, {4, 0x8008}, {3, 0x8010}});
            FILE* f = std::fopen((dir + "/x.sld").c_str(), "wb");
            if (f) { std::fwrite(sld.data(), 1, sld.size(), f); std::fclose(f); }
        }
        ok = ok && z.d->load_source_map(dir + "/x.sld", true, false, false).count > 0;
        std::error_code ec;
        fs::remove_all(dir, ec);
        const Result r = z.d->run_to_source_line(z.a, "x.asm:3");
        bool paused = false;
        for (int i = 0; i < 400 && !paused; ++i) {
            z.pump();
            paused = z.d->state().paused;
        }
        const auto st = z.d->state();
        check("RSSTEP-53", "dezogif_ng: run_to_source_line on a line with two starts (the program reaches the second) stops at "
                           "0x8010 with RunTo",
              ok && r == Result::Ok && paused && st.pc == 0x8010 && st.pause_reason.kind == PauseReason::Kind::RunTo,
              "r=" + std::to_string(static_cast<int>(r)) + " pc=" + std::to_string(st.pc));
    }
    {   // RSSTEP-54: call_stack() at a stop inside a callee
        Dz z({0x00, 0xCD, 0x00, 0x90, 0x00, 0x18, 0xFE});
        bool ok = z.up && dz_load_map(z, {{1, 0x8000}, {2, 0x8001}, {3, 0x8004}, {4, 0x8005}, {5, 0x9000}});
        z.f.poke(0x9000, 0x00);
        z.f.poke(0x9001, 0xC9);
        z.tgt->set_register(RegId::PC, 0x8001);
        const Result r = z.d->source_step(z.a, SS::Into);
        const auto fr  = z.d->call_stack();
        check("RSSTEP-54", "dezogif_ng: Into a mapped call stops in the callee (0x9000) and call_stack() shows the CALL at 0x8001",
              ok && r == Result::Ok && z.d->state().pc == 0x9000 && !fr.empty() && fr.back().caller_pc == 0x8001 &&
                  fr.back().target_pc == 0x9000,
              "r=" + std::to_string(static_cast<int>(r)) + " pc=" + std::to_string(z.d->state().pc) + " frames=" +
                  std::to_string(fr.size()));
    }
}

// ── RTG-DZR - what a dezogif_ng stop and a line fetch put on the wire (GH #591) ──
//
// ORACLE. The DZRP 2.1.0 command set (CMD_READ_MEM: bank byte, address, length) and the stub's observable effects: a reply of at most 240
// bytes is one chunk, a 256-byte line is a second chunk that waits for the ESP-01's send-complete event (about 49 ms measured on a KS2). The
// fake runs a real jnext machine, so "the bytes the program sees" are the machine's.
static void dzr_rows() {
    // the CMD_READ_MEM requests (address, length) sent since the link's mark
    {   // RTG-DZR-01: a leg that lands on its only patch reads nothing to verify
        Dz z;
        z.tgt->add_breakpoint(0x8003, PAGE_ANY);
        z.tgt->resume(jnext::dbg::Temporaries{});
        TargetStop ts;
        const bool hit = z.next_stop(ts);
        auto ids = z.ids_since();
        const bool lead = ids.size() >= 2 && ids[0] == CMD_SET_BREAKPOINTS && ids[1] == CMD_CONTINUE;
        if (lead) ids.erase(ids.begin(), ids.begin() + 2);
        check("RTG-DZR-01", "a leg that lands on its only patch: after the NTF exactly CMD_GET_REGISTERS and CMD_RESTORE_MEM (no CMD_READ_MEM: the hit "
                            "byte was 0xC7 when it ran), and the byte in the program is the original afterwards",
              hit && lead && ids == std::vector<int>({CMD_GET_REGISTERS, CMD_RESTORE_MEM}) && z.f.peek(0x8003) != 0xC7 && z.f.count_c7() == 0 &&
                  ts.why == TargetStop::Why::Breakpoint && ts.addr == 0x8003,
              ids_str(ids));
    }
    {   // RTG-DZR-02: the patches that were not hit are verified as exact runs
        std::string why;
        bool ok = true;
        const auto run = [&](const std::vector<std::pair<std::uint16_t, int>>& others, std::vector<std::pair<unsigned, unsigned>>& got) {
            Dz z;
            z.tgt->add_breakpoint(0x8003, PAGE_ANY);
            for (const auto& o : others) z.tgt->add_breakpoint(o.first, o.second);
            z.tgt->resume(jnext::dbg::Temporaries{});
            TargetStop ts;
            const bool hit = z.next_stop(ts);
            for (std::size_t i = z.link->mark_at; i < z.link->frames.size(); ++i)
                if (z.link->frames[i].first == CMD_READ_MEM && z.link->frames[i].second.size() >= 5)
                    got.push_back({static_cast<unsigned>(z.link->frames[i].second[1] | (z.link->frames[i].second[2] << 8)),
                                   static_cast<unsigned>(z.link->frames[i].second[3] | (z.link->frames[i].second[4] << 8))});
            return hit && z.f.count_c7() == 0;
        };
        std::vector<std::pair<unsigned, unsigned>> g1, g2, g3;
        ok = run({{0xA010, 5}}, g1) && g1 == std::vector<std::pair<unsigned, unsigned>>{{0xA010, 1}};
        ok = ok && run({{0xA010, 5}, {0xA020, 5}, {0xA060, 5}}, g2) && g2 == std::vector<std::pair<unsigned, unsigned>>{{0xA010, 0x51}};
        ok = ok && run({{0xA010, 5}, {0xA140, 5}}, g3) && g3 == std::vector<std::pair<unsigned, unsigned>>{{0xA010, 1}, {0xA140, 1}};
        why = std::to_string(g1.size()) + "/" + std::to_string(g2.size()) + "/" + std::to_string(g3.size());
        check("RTG-DZR-02", "two patches, one hit: exactly one CMD_READ_MEM of length 1 at the other's address; three others within 160 bytes: one run covering "
                            "them (A010+81); two 304 bytes apart: two runs",
              ok, why);
    }
    {   // RTG-DZR-03: the program overwrote an UNHIT patch (self-modifying code): left as written; the hit patch is restored
        Dz z;
        z.tgt->add_breakpoint(0x8003, PAGE_ANY);
        z.tgt->add_breakpoint(0xA010, 5);
        z.f.steps = 0;
        z.tgt->resume(jnext::dbg::Temporaries{});
        z.f.poke(0xA010, 0x55);   // the program rewrote the byte over the patch
        z.f.steps = 400;
        TargetStop ts;
        const bool hit = z.next_stop(ts);
        check("RTG-DZR-03", "SMC: the program overwrote the unhit patch's byte (0xC7 -> 0x55): it is left as written, the hit patch at 0x8003 is restored, no 0xC7 remains",
              hit && z.f.peek(0xA010) == 0x55 && z.f.peek(0x8003) != 0xC7 && z.f.count_c7() == 0 && ts.addr == 0x8003);
    }
    {   // RTG-DZR-04 / RTG-DZR-05: what the stop's first read fetches
        std::string why;
        const auto reads_after_stop = [&](bool lean, bool second_patch_in_pc_line, std::vector<std::pair<unsigned, unsigned>>& got) {
            Dz z;
            z.tgt->set_lean_stops(lean);
            z.tgt->add_breakpoint(0x8003, PAGE_ANY);
            if (second_patch_in_pc_line) z.tgt->add_breakpoint(0x8020, PAGE_ANY);
            z.tgt->resume(jnext::dbg::Temporaries{});
            TargetStop ts;
            const bool hit = z.next_stop(ts);
            std::uint8_t b[1];
            z.link->mark();
            z.tgt->read(MemSpace::cpu(), 0x8003, 1, b);
            for (std::size_t i = z.link->mark_at; i < z.link->frames.size(); ++i)
                if (z.link->frames[i].first == CMD_READ_MEM && z.link->frames[i].second.size() >= 5)
                    got.push_back({static_cast<unsigned>(z.link->frames[i].second[1] | (z.link->frames[i].second[2] << 8)),
                                   static_cast<unsigned>(z.link->frames[i].second[3] | (z.link->frames[i].second[4] << 8))});
            return hit;
        };
        const auto covers = [](const std::vector<std::pair<unsigned, unsigned>>& v, unsigned lo, unsigned hi) {
            int n = 0;
            for (const auto& r : v)
                if (r.first <= hi && r.first + r.second > lo) ++n;
            return n;
        };
        std::vector<std::pair<unsigned, unsigned>> a, b, c;
        const bool h1 = reads_after_stop(false, true, a);
        const bool h2 = reads_after_stop(true, false, b);
        const bool h3 = reads_after_stop(false, false, c);
        check("RTG-DZR-04", "the PC's line is fetched once per stop, never for the verify too: with a second patch in the hit's own 256-byte line the verify reads "
                            "its one byte and the first read after the stop covers the PC line exactly once",
              h1 && covers(a, 0x8000, 0x80FF) == 1,
              "reads covering the PC line " + std::to_string(covers(a, 0x8000, 0x80FF)) + " of " + std::to_string(a.size()));
        check("RTG-DZR-05", "lean stops (a source step between its legs): the first read after a stop fetches the PC window and not the stack window (SP FF00); "
                            "without lean it fetches both",
              h2 && h3 && covers(b, 0xFF00, 0xFF1F) == 0 && covers(b, 0x8000, 0x80FF) == 1 && covers(c, 0xFF00, 0xFF1F) == 1,
              "lean " + std::to_string(covers(b, 0xFF00, 0xFF1F)) + " plain " + std::to_string(covers(c, 0xFF00, 0xFF1F)));
    }
    {   // RTG-DZR-08: a patch in ANOTHER bank at the hit's offset is not the hit: it is verified (SMC left as written)
        Dz z;
        z.tgt->add_breakpoint(0x8003, PAGE_ANY);   // bank 4, offset 3
        z.tgt->add_breakpoint(0xA003, 5);          // bank 5, offset 3
        z.f.steps = 0;
        z.tgt->resume(jnext::dbg::Temporaries{});
        z.f.poke(0xA003, 0x55);                    // the program rewrote the byte over the other bank's patch
        z.f.steps = 400;
        TargetStop ts;
        const bool hit = z.next_stop(ts);
        check("RTG-DZR-08", "the stop at 0x8003 (bank 4) with a second patch at offset 3 of bank 5: the second is not the hit, its byte is read and, rewritten by the program (0x55), "
                            "left as written; the hit is restored and no 0xC7 remains",
              hit && ts.addr == 0x8003 && z.f.peek(0xA003) == 0x55 && z.f.peek(0x8003) != 0xC7 && z.f.count_c7() == 0);
    }
    {   // RTG-DZR-09: a patch at the end of a slot ($DFFF) is read as one byte, never as a run that wraps
        Dz z;
        z.tgt->add_breakpoint(0x8003, PAGE_ANY);
        z.tgt->add_breakpoint(0xDFFF, 0);
        z.tgt->resume(jnext::dbg::Temporaries{});
        TargetStop ts;
        const bool hit = z.next_stop(ts);
        std::vector<std::pair<unsigned, unsigned>> got;
        for (std::size_t i = z.link->mark_at; i < z.link->frames.size(); ++i)
            if (z.link->frames[i].first == CMD_READ_MEM && z.link->frames[i].second.size() >= 5)
                got.push_back({static_cast<unsigned>(z.link->frames[i].second[1] | (z.link->frames[i].second[2] << 8)),
                               static_cast<unsigned>(z.link->frames[i].second[3] | (z.link->frames[i].second[4] << 8))});
        check("RTG-DZR-09", "a second patch at 0xDFFF (the last byte of slot 6): the verify is one read of length 1 at 0xDFFF, and no 0xC7 remains",
              hit && got == std::vector<std::pair<unsigned, unsigned>>{{0xDFFF, 1}} && z.f.count_c7() == 0, std::to_string(got.size()));
    }

}

// ── RSDZ - the source steps on the dezogif_ng profile against the reference machine's LOCAL step (GH #591) ──
//
// ORACLE. The reference machine's own local source step from the same stop (as RSSTEP-15..31 do for a remote jnext), over the same
// z88dk fixture. The target is a FakeDezogif running the same program (no watchpoints). The census (CMD_CONTINUE / CMD_READ_MEM per step)
// is what the step costs on the wire: it is pinned exactly, and the pins only ever go DOWN (a leg is about 60-100 ms on a real Next).
namespace {

struct DzFx {
    // Declared first, so destroyed last: the Debuggers keep pointers to them.
    StopListener         refl;
    std::string          dir, nex;
    Machine              ref;
    ClientId             rc = 0;
    std::unique_ptr<Dz>  z;
    std::string          err;

    explicit DzFx(const char* name) {
        dir = Fx::copy(name, true);
        nex = dir + "/prog.nex";
        ref.init(MachineType::ZXN_ISSUE2, prog_loop(0x9000));
        emulator_apply_load(ref.emu, nex, false);
        clear_ints(ref.emu);
        rc = ref.dbg->attach(Pair::client_info("rsdz-ref")).value;
        ref.dbg->set_listener(rc, &refl);
        ref.dbg->pause(rc);
        ref.dbg->pump(PumpBudget{});
        z = std::make_unique<Dz>(prog_loop(0x9000), false, [this](FakeDezogif& f) {
            emulator_apply_load(f.emu(), nex, false);
            clear_ints(f.emu());
        });
        if (!z->up) { err = "no session"; return; }
        // What an uploader writes: the program's SP, PC and slots 1-7 (the stub's own CMD_INIT reset them).
        const Z80Registers r = z->f.emu().cpu().get_registers();
        z->tgt->set_register(RegId::SP, r.SP);
        z->tgt->set_register(RegId::PC, r.PC);
        for (int s = 1; s < 8; ++s) z->tgt->set_mmu_slot(s, static_cast<std::uint8_t>(z->f.emu().mmu().get_page(s)));
        const auto rr = ref.dbg->load_program_sidecars(nex);
        const auto r2 = z->d->load_program_sidecars(nex);
        ref.dbg->set_call_stack_enabled(rc, true);
        if (rr.sources <= 0 || r2.sources <= 0) err = "no sources";
        z->link->mark();
    }
    /// A synthetic program (bytes at 0x8000, the rig leaves 0x8000..0x803F and 0x9000..0x901F clean), `lines` its source map, on both sides.
    DzFx(const Bytes& code, const std::vector<std::pair<int, std::uint16_t>>& lines) {
        ref.init(MachineType::ZXN_ISSUE2, code);
        rc = ref.dbg->attach(Pair::client_info("rsdz-ref")).value;
        ref.dbg->set_listener(rc, &refl);
        ref.dbg->pause(rc);
        ref.dbg->pump(PumpBudget{});
        z = std::make_unique<Dz>(code, true);
        if (!z->up) { err = "no session"; return; }
        dir = (fs::temp_directory_path() / ("jnext_rsdz_" + std::to_string(::getpid()) + "_" + std::to_string(Fx::counter()++))).string();
        fs::create_directories(dir);
        const std::string sld = rs_sld(ref.dbg->mmu_slots()[4].nr_page, lines);
        if (FILE* f = std::fopen((dir + "/x.sld").c_str(), "wb")) { std::fwrite(sld.data(), 1, sld.size(), f); std::fclose(f); }
        const bool a = ref.dbg->load_source_map(dir + "/x.sld", true, false, false).count > 0;
        const bool b = z->d->load_source_map(dir + "/x.sld", true, false, false).count > 0;
        ref.dbg->set_call_stack_enabled(rc, true);
        if (!a || !b) err = "no source map";
        z->link->mark();
    }
    void both_pc(std::uint16_t v) {
        ref.dbg->set_register(rc, RegId::PC, v);
        z->d->set_register(z->a, RegId::PC, v);
    }
    void both_a(std::uint8_t v) {
        ref.dbg->set_register(rc, RegId::A, v);
        z->d->set_register(z->a, RegId::A, v);
    }
    ~DzFx() { std::error_code ec; fs::remove_all(dir, ec); }
    void ref_tick() {
        if (!ref.dbg->state().paused) ref.emu.run_frame();
        ref.dbg->pump(PumpBudget{});
    }
    bool reach(std::uint16_t addr) {
        const auto ri = ref.dbg->subscribe(rc, exec_sub(addr)).value;
        const auto di = z->d->subscribe(z->a, exec_sub(addr)).value;
        ref.dbg->run(rc);
        bool a = false;
        for (int i = 0; i < 400 && !a; ++i) { ref_tick(); a = ref.dbg->state().paused; }
        const bool b = z->run_to_stop(2000);
        ref.dbg->unsubscribe(rc, ri);
        z->d->unsubscribe(z->a, di);
        return a && b && ref.dbg->registers().PC == addr && z->d->registers().PC == addr;
    }
    /// One source step on both sides; the landing compared; the census appended ("cont/reads ").
    bool step(SS kind, std::string& trace, std::string& census) {
        z->link->mark();
        const Result a = ref.dbg->source_step(rc, kind);
        const Result b = z->d->source_step(z->a, kind);
        const int cont  = z->link->count_since(CMD_CONTINUE);
        const int reads = z->link->count_since(CMD_READ_MEM) + z->link->count_since(CMD_READ_MEM_BLOCKS);
        census += std::to_string(cont) + "/" + std::to_string(reads) + " ";
        char buf[160];
        const auto rr = ref.dbg->registers(), rm = z->d->registers();
        std::snprintf(buf, sizeof buf, " %04X", rm.PC);
        trace += buf;
        if (a != b) {
            trace += " (result ref " + std::to_string(static_cast<int>(a)) + " remote " + std::to_string(static_cast<int>(b)) + ")";
            return false;
        }
        const bool mapped = ref.dbg->source_location() != nullptr;
        if (rr.PC != rm.PC || (mapped && rr.SP != rm.SP)) {
            std::snprintf(buf, sizeof buf, " (ref PC %04X SP %04X, remote PC %04X SP %04X)", rr.PC, rr.SP, rm.PC, rm.SP);
            trace += buf;
            return false;
        }
        if (where(*ref.dbg, rr.PC) != where(*z->d, rm.PC)) {
            trace += " (line " + where(*ref.dbg, rr.PC) + " vs " + where(*z->d, rm.PC) + ")";
            return false;
        }
        if (!z->d->state().paused || z->d->state().pause_reason.kind != ref.dbg->state().pause_reason.kind) {
            trace += " (state)";
            return false;
        }
        return true;
    }
};

struct DzSeq {
    const char*   fixture;
    std::uint16_t start;
    const char*   steps;     ///< 'I' Into, 'O' Over, 'U' Out, "R<hex>" run to that address on both
    const char*   census;    ///< "cont/reads " per step, exactly; nullptr = print (discovery)
};

/// Runs one sequence; `why` names the first difference; `got` is the census seen.
bool dz_run_seq(const DzSeq& q, std::string& why, std::string& got) {
    DzFx f(q.fixture);
    if (!f.err.empty()) { why = std::string(q.fixture) + ": " + f.err; return false; }
    if (!f.reach(q.start)) { why = std::string(q.fixture) + ": never reached " + std::to_string(q.start); return false; }
    std::string trace;
    for (const char* c = q.steps; *c;) {
        if (*c == 'R') {
            const unsigned long v = std::strtoul(c + 1, const_cast<char**>(&c), 16);
            if (!f.reach(static_cast<std::uint16_t>(v))) { why = std::string(q.fixture) + ": never reached " + std::to_string(v) + " after" + trace; return false; }
            continue;
        }
        const SS k = *c == 'I' ? SS::Into : *c == 'O' ? SS::Over : SS::Out;
        ++c;
        if (!f.step(k, trace, got)) {
            why = std::string(q.fixture) + "@" + std::to_string(q.start) + " after" + trace;
            return false;
        }
    }
    return true;
}

}  // namespace

static void rsdz_check(const char* id, const char* desc, const std::vector<DzSeq>& seqs) {
    std::string why;
    bool ok = true;
    for (const DzSeq& q : seqs) {
        std::string w, got;
        const bool same = dz_run_seq(q, w, got);
        if (!same) { ok = false; why += w + "; "; }
        if (!q.census) std::fprintf(stderr, "RSDZ-CENSUS %s %s@%04X %s: \"%s\"\n", id, q.fixture, q.start, q.steps, got.c_str());
        else if (same && got != q.census) { ok = false; why += std::string(q.fixture) + "@" + std::to_string(q.start) + " " + q.steps + ": census " + got + "want " + q.census + "; "; }
    }
    check(id, desc, ok, why);
}

static void rsdz_rows() {
    rsdz_check("RSDZ-15", "dezogif_ng, sdcc __banked: Over, Into and Into, Into, Out through banked_call land as the local step; the CMD_CONTINUE and CMD_READ_MEM count of each step is pinned",
               {{"master/sdcc-banked-run", 0x8CAE, "O", "22/50 "}, {"master/sdcc-banked-run", 0x8CAE, "I", "9/17 "},
                {"master/sdcc-banked-run", 0x8CAE, "IIU", "9/17 1/1 8/30 "}});
    rsdz_check("RSDZ-16", "dezogif_ng, sccz80 __banked: Into, Into, Out and Over land as the local step; census pinned",
               {{"v2.4/sccz80-banked-run", 0x8CCB, "IIU", "9/17 1/2 10/42 "}, {"v2.4/sccz80-banked-run", 0x8CCB, "O", "24/54 "}});
    rsdz_check("RSDZ-17", "dezogif_ng, sccz80 -debug: Into, Over, Out across the -debug frame helpers land as the local step; census pinned",
               {{"v2.4/sccz80-debug", 0x8CBE, "II", "2/8 1/2 "}, {"v2.4/sccz80-debug", 0x8CB5, "OO", "1/3 1/6 "},
                {"v2.4/sccz80-debug", 0x8CBE, "IIU", "2/8 1/2 1/6 "}, {"v2.4/sccz80-debug", 0x8CBE, "IO", "2/8 1/5 "},
                {"v2.4/sccz80-debug", 0x8CBE, "IIO", "2/8 1/2 2/8 "}});
    rsdz_check("RSDZ-18", "dezogif_ng: Over a line calling l_gintspsp (EX (SP),HL; JP (HL)) on three compilers lands as the local step; census pinned",
               {{"v2.4/sccz80-intarg", 0x8C6E, "O", "1/5 "}, {"master/sccz80-intarg", 0x8C6E, "O", "1/5 "}, {"master/80cc-intarg", 0x8C66, "O", "1/6 "}});
    rsdz_check("RSDZ-19", "dezogif_ng: Out of accum one level up, and Over main's line 12, land as the local step; census pinned",
               {{"v2.4/sccz80-intarg", 0x8C6E, "U", "1/5 "}, {"master/sccz80-intarg", 0x8C6E, "U", "1/5 "}, {"master/sccz80-intarg", 0x8C9D, "O", "1/4 "}});
    rsdz_check("RSDZ-20", "dezogif_ng: Over a line calling l_long_sub (POP IX ... JP (IX)) on three compilers lands as the local step; census pinned",
               {{"v2.4/sccz80-longsw", 0x8CC8, "O", "1/4 "}, {"master/sccz80-longsw", 0x8CC8, "O", "1/4 "}, {"master/80cc-longsw", 0x8C83, "O", "1/4 "}});
    rsdz_check("RSDZ-21", "dezogif_ng: Out of lsub one level up lands as the local step; census pinned",
               {{"v2.4/sccz80-longsw", 0x8CC8, "U", "1/5 "}, {"master/sccz80-longsw", 0x8CC8, "U", "1/5 "}});
    rsdz_check("RSDZ-22", "dezogif_ng: Over a switch through l_case (POP HL; JP (HL) into the case body) on three compilers lands as the local step; census pinned",
               {{"v2.4/sccz80-longsw", 0x8CF4, "O", "4/9 "}, {"master/sccz80-longsw", 0x8CF4, "O", "4/9 "}, {"master/80cc-longsw", 0x8CB4, "O", "4/14 "}});
    rsdz_check("RSDZ-23", "dezogif_ng: Out of sw from a case body lands as the local step; census pinned",
               {{"v2.4/sccz80-longsw", 0x8D20, "U", "1/6 "}, {"master/sccz80-longsw", 0x8D20, "U", "1/6 "}});
    rsdz_check("RSDZ-25", "dezogif_ng, a __z88dk_callee routine with an internal JP (HL): Over it, and Out from its stage2, land as the local step; census pinned",
               {{"v2.4/sccz80-calleejp", 0x8C7F, "O", "12/21 "}, {"master/sccz80-calleejp", 0x8C75, "O", "12/21 "},
                {"v2.4/sccz80-calleejp", 0x8C7F, "R8CD6U", "3/12 "}, {"master/sccz80-calleejp", 0x8C75, "R8CC8U", "3/12 "}});
    {   // RSDZ-30: more than two exits (the RSSTEP-30 bytes)
        Bytes code = {0xFE, 0x01, 0x28, 0x0E, 0xFE, 0x02, 0x28, 0x0E, 0xFE, 0x03, 0xCA, 0x20, 0x80};
        code.resize(0x30, 0x00);
        bool ok = true;
        std::string why, census;
        for (SS kind : {SS::Into, SS::Over})
            for (std::uint8_t a : {1, 2, 3, 0}) {
                DzFx r(code, {{1, 0x8000}, {2, 0x800D}, {3, 0x8012}, {4, 0x8016}, {5, 0x8020}});
                if (!r.err.empty()) { ok = false; why += r.err + "; "; continue; }
                r.both_a(a);
                r.both_pc(0x8000);
                std::string trace;
                if (!r.step(kind, trace, census)) { ok = false; why += "A=" + std::to_string(a) + " after" + trace + "; "; }
            }
        if (std::getenv("RSDZ_PRINT")) std::fprintf(stderr, "RSDZ-CENSUS RSDZ-30 \"%s\"\n", census.c_str());
        check("RSDZ-30", "dezogif_ng, a statement with four exits (CP/JR Z/JP Z), A = 1, 2, 3, 0: Into and Over land as the local step; one CMD_CONTINUE each "
                         "(the census is pinned)",
              ok && census == "1/3 1/3 1/3 1/3 1/69 1/69 1/69 1/69 ", why + census);
    }
    {   // RSDZ-31: recursion (the RSSTEP-31 bytes)
        Bytes code = {0x3E, 0x04, 0xCD, 0x10, 0x80, 0x18, 0xFE};
        code.resize(0x10, 0x00);
        const Bytes f = {0x3D, 0x28, 0x05, 0xCD, 0x10, 0x80, 0x00, 0x00, 0xC9};
        code.insert(code.end(), f.begin(), f.end());
        DzFx r(code, {{1, 0x8000}, {2, 0x8002}, {3, 0x8005}, {4, 0x8010}, {5, 0x8011}, {6, 0x8013}, {7, 0x8016}, {8, 0x8018}});
        std::string trace, census;
        bool ok = r.err.empty();
        int n = 0;
        for (const char* c = "IIIIIIOIOOOUIUIO"; ok && *c; ++c, ++n) {
            const SS k = *c == 'I' ? SS::Into : *c == 'O' ? SS::Over : SS::Out;
            if (r.ref.dbg->registers().PC == 0x8005) break;
            ok = r.step(k, trace, census);
        }
        if (std::getenv("RSDZ_PRINT")) std::fprintf(stderr, "RSDZ-CENSUS RSDZ-31 \"%s\"\n", census.c_str());
        check("RSDZ-31", "dezogif_ng, recursion (f calls itself to depth 4): a sequence of Into, Over and Out steps lands as the local step at every step; census pinned",
              ok && n >= 12 && census == "1/2 1/2 1/1 1/2 1/2 1/1 1/68 1/2 1/67 1/68 3/73 2/68 1/1 1/68 1/1 1/67 ", std::to_string(n) + " steps:" + trace + " census " + census + r.err);
    }
    rsdz_check("RSDZ-40", "dezogif_ng, cvars: Over from 8DD9, Out from 8D3E and Into x4 from 8DD9 land as the local step; census pinned",
               {{"master/sccz80-cvars", 0x8DD9, "O", "1/4 "}, {"master/sccz80-cvars", 0x8D3E, "U", "1/6 "}, {"master/sccz80-cvars", 0x8DD9, "IIII", "1/2 1/1 1/3 2/7 "}});
    {   // RSDZ-44 / RSDZ-45: a user breakpoint inside a callee the step runs through (sum's entry, 8CB9; Over of line 56 from 8DAC)
        // ORACLE. The reference machine's LOCAL Over from the same stop with the same subscription.
        for (int cond = 0; cond < 2; ++cond) {
            DzFx f("master/sccz80-cvars");
            bool ok = f.err.empty() && f.reach(0x8DAC);
            std::string trace, census, why;
            if (ok) {
                jnext::dbg::Subscription sub = exec_sub(0x8CB9);
                if (cond) sub.condition = [](const jnext::dbg::Event&, const Debugger&) { return false; };
                f.ref.dbg->subscribe(f.rc, sub);
                f.z->d->subscribe(f.z->a, sub);
                ok = f.step(SS::Over, trace, census);
                if (!ok) why = trace;
                // the local reason and the remote one agree: a Breakpoint stop at 8CB9, or (false condition) the next line
                ok = ok && f.z->d->registers().PC == (cond ? f.ref.dbg->registers().PC : 0x8CB9);
            }
            check(cond ? "RSDZ-45" : "RSDZ-44",
                  cond ? "dezogif_ng, cvars: Over of line 56 with a user Execute breakpoint inside sum (8CB9) whose condition is false lands where the local step does, "
                         "and the step runs sum in the leg"
                       : "dezogif_ng, cvars: Over of line 56 with a user Execute breakpoint inside sum (8CB9) stops there with reason Breakpoint, as the local step does",
                  ok, why + " " + census + (cond ? "" : " pc=" + std::to_string(f.z ? f.z->d->registers().PC : 0)));
        }
    }
    {   // RSDZ-46 / RSDZ-47: a user breakpoint inside a PROVED callee (CALL 9000; NOP / callee: NOP, NOP, RET), as RSDZ-44/45 on the real program
        // ORACLE. The reference machine's LOCAL Over from the same stop with the same subscription.
        for (int cond = 0; cond < 2; ++cond) {
            Bytes code(0x10, 0x00);
            code[0] = 0xCD; code[1] = 0x00; code[2] = 0x90;   // CALL 9000
            DzFx f(code, {{1, 0x8000}, {2, 0x8003}});
            bool ok = f.err.empty();
            std::string trace, census, why;
            if (ok) {
                for (const auto& b : {std::make_pair(0x9000, 0x00), std::make_pair(0x9001, 0x00), std::make_pair(0x9002, 0xC9)}) {
                    f.ref.emu.mmu().write(static_cast<std::uint16_t>(b.first), static_cast<std::uint8_t>(b.second));
                    f.z->f.poke(static_cast<std::uint16_t>(b.first), static_cast<std::uint8_t>(b.second));
                }
                jnext::dbg::Subscription sub = exec_sub(0x9001);
                if (cond) sub.condition = [](const jnext::dbg::Event&, const Debugger&) { return false; };
                f.ref.dbg->subscribe(f.rc, sub);
                f.z->d->subscribe(f.z->a, sub);
                ok = f.step(SS::Over, trace, census);
                if (!ok) why = trace;
                ok = ok && f.z->d->registers().PC == (cond ? 0x8003 : 0x9001);
            }
            check(cond ? "RSDZ-47" : "RSDZ-46",
                  cond ? "dezogif_ng: Over of CALL 9000 (callee NOP, NOP, RET: proved) with a user breakpoint at 9001 whose condition is false lands at 0x8003 as the "
                         "local step does; the leg is resumed after the false breakpoint (a step-off and the resume: 3 CMD_CONTINUE)"
                       : "dezogif_ng: Over of CALL 9000 (callee NOP, NOP, RET: proved) with a user breakpoint at 9001 stops there with reason Breakpoint, as the local step does (1 CMD_CONTINUE)",
                  ok && census == (cond ? "3/73 " : "1/69 "), why + " " + census);
        }
    }
    {   // RSDZ-48: Over from inside a routine, back into code with no source, then a CALL of a routine WITH source: the callee's line ends the step
        // ORACLE. The reference machine's LOCAL Over from the same stop: it stops in B (0x8030), where a callee at depth <= the start depth is a boundary.
        // 8000 CALL 8020 / 8003 CALL 8030 / 8006 JR $ (8000-8005 have no source); A at 8020 (line 1) NOP; RET; B at 8030 (line 2) NOP; RET; line 3 at 8006.
        Bytes code(0x40, 0x00);
        const Bytes prog = {0xCD, 0x20, 0x80, 0xCD, 0x30, 0x80, 0x18, 0xFE};
        std::copy(prog.begin(), prog.end(), code.begin());
        code[0x20] = 0x00; code[0x21] = 0xC9;
        code[0x30] = 0x00; code[0x31] = 0xC9;
        DzFx f(code, {{1, 0x8020}, {2, 0x8030}, {3, 0x8006}});
        bool ok = f.err.empty() && f.reach(0x8020);
        std::string trace, census;
        ok = ok && f.step(SS::Over, trace, census);
        check("RSDZ-48", "dezogif_ng: Over of A's line (NOP; RET back into unmapped code) whose caller then CALLs B, a routine with a source line of its own: the step ends in B (0x8030) "
                         "as the local step does, the proof is not used for a callee that can end the step",
              ok && f.z->d->registers().PC == 0x8030, trace + " " + census);
    }
    {   // RTG-DZR-10: after a source step (lean stops) the next plain stop primes the stack window again
        Bytes code(0x40, 0x00);
        DzFx f(code, {{1, 0x8000}, {2, 0x8002}});
        bool ok = f.err.empty();
        std::string trace, census;
        ok = ok && f.step(SS::Over, trace, census);
        bool sp_line = false;
        if (ok) {
            f.z->d->subscribe(f.z->a, exec_sub(0x8004));
            ok = f.z->run_to_stop(2000);
            std::uint8_t b[1];
            f.z->link->mark();
            (void)f.z->d->peek(MemSpace::cpu(), 0x8004, 1, b);
            for (std::size_t i = f.z->link->mark_at; i < f.z->link->frames.size(); ++i) {
                const auto& fr = f.z->link->frames[i];
                if (fr.first == CMD_READ_MEM && fr.second.size() >= 5) {
                    const unsigned a = fr.second[1] | (fr.second[2] << 8), n = fr.second[3] | (fr.second[4] << 8);
                    sp_line = sp_line || (a <= 0xFF1F && a + n > 0xFF00);
                }
            }
        }
        check("RTG-DZR-10", "lean stops end with the source step: the first read after a later plain stop fetches the stack window (the line at SP $FF00) again", ok && sp_line, trace + census);
    }
    {   // RSDZ-49: the proof of a CALL is made per mapping: the same CALL address proved in one page of slot 6 is not reused when a pager has mapped another
        // ORACLE. The reference machine's LOCAL Into from the same stop: it stops at 0x8020, inside the second (paged) X.
        // 8000 LD B,2 / 8002 CALL C000 / 8005 CALL A000 / 8008 DJNZ 8002; A000 (slot 5, no source): NEXTREG $56,$30; RET.
        // X at C000: page 0 = RET; page $30 = CALL 8020; RET. Lines: 1 at 8000, 2 at 800A, 3 at 8020 (NOP; RET).
        Bytes code(0x40, 0x00);
        const Bytes prog = {0x06, 0x02, 0xCD, 0x00, 0xC0, 0xCD, 0x00, 0xA0, 0x10, 0xF8, 0x00};
        std::copy(prog.begin(), prog.end(), code.begin());
        code[0x20] = 0x00; code[0x21] = 0xC9;
        DzFx f(code, {{1, 0x8000}, {2, 0x800A}, {3, 0x8020}});
        bool ok = f.err.empty();
        if (ok) {
            const std::uint8_t pa = f.ref.emu.mmu().get_page(6), pb = 0x30;
            for (auto* m : {&f.ref.emu.mmu(), &f.z->f.emu().mmu()}) {
                m->set_page(6, pb);
                const Bytes xb = {0xCD, 0x20, 0x80, 0xC9};
                for (std::uint8_t i = 0; i < 4; ++i) m->write(static_cast<std::uint16_t>(0xC000 + i), xb[i]);
                m->set_page(6, pa);
                m->write(0xC000, 0xC9);
                const Bytes pager = {0xED, 0x91, 0x56, pb, 0xC9};
                for (std::uint8_t i = 0; i < pager.size(); ++i) m->write(static_cast<std::uint16_t>(0xA000 + i), pager[i]);
            }
        }
        std::string trace, census;
        ok = ok && f.step(SS::Into, trace, census);
        check("RSDZ-49", "dezogif_ng: Into of a loop that CALLs X (slot 6) and then a pager that maps another X (which CALLs a mapped routine) lands at 0x8020 as the local step does: "
                         "the proof made for X in the first mapping is not reused in the second",
              ok && f.z->d->registers().PC == 0x8020, trace + " " + census);
    }
    rsdz_check("RSDZ-41", "dezogif_ng, cvars: Over of line 56 (8DAC: five PUSH, four CALL, calls sum) lands as the local step; census pinned",
               {{"master/sccz80-cvars", 0x8DAC, "O", "1/6 "}});
    {   // RSDZ-50: Source Out from main with a user breakpoint at its first line, on a link that lags (the real stub's ~60-90 ms)
        // ORACLE. The reference machine's LOCAL Out from the same stop (the breakpoint at 8CB5 ends it) and Target::wait_stop() (target.h).
        DzFx f("v2.4/sccz80-debug");
        bool ok = f.err.empty() && f.reach(0x8CB5);
        std::string trace, census;
        int pauses = -1;
        if (ok) {
            f.ref.dbg->subscribe(f.rc, exec_sub(0x8CB5));
            f.z->d->subscribe(f.z->a, exec_sub(0x8CB5));
            f.z->f.ntf_delay = 3;
            ok = f.step(SS::Out, trace, census);
            pauses = f.z->link->count_since(CMD_PAUSE);
        }
        int warns = 0;
        if (f.z)
            for (const auto& l : f.z->sl.logs)
                if (l.find("no stop within the target's response timeout") != std::string::npos) ++warns;
        check("RSDZ-50", "dezogif_ng, sccz80 -debug: Source Out from main (8CB5) with a user breakpoint there and the stop 3 turns late lands as the local step "
                         "(8CB5, Breakpoint), with no response-timeout warning and no CMD_PAUSE",
              ok && f.z->d->registers().PC == 0x8CB5 && f.z->d->state().pause_reason.kind == PauseReason::Kind::Breakpoint && warns == 0 && pauses == 0,
              trace + " warnings " + std::to_string(warns) + " pauses " + std::to_string(pauses));
    }
    {   // RSDZ-51: the documented bound: Out from a main that never returns gives up, paused, with a log line, on both
        DzFx f("v2.4/sccz80-debug");
        bool ok = f.err.empty() && f.reach(0x8CB5);
        Result a = Result::Unsupported, b = Result::Unsupported;
        if (ok) {
            f.z->f.ntf_delay = 3;
            a = f.ref.dbg->source_step(f.rc, SS::Out);
            b = f.z->d->source_step(f.z->a, SS::Out);
        }
        int lw = 0, rw = 0;
        for (const auto& l : f.refl.logs)
            if (l.find("without reaching a source boundary") != std::string::npos) ++lw;
        if (f.z)
            for (const auto& l : f.z->sl.logs)
                if (l.find("no stop within the target's response timeout") != std::string::npos) ++rw;
        const std::uint16_t pc = f.z ? f.z->d->registers().PC : 0;
        check("RSDZ-51", "dezogif_ng, sccz80 -debug: Source Out from main with no breakpoint gives up on both sides, paused, reason Step, Ok: the local log says "
                         "'without reaching a source boundary', the remote log has the response-timeout line once, and the remote PC is in main's while loop",
              ok && a == Result::Ok && b == Result::Ok && f.ref.dbg->state().paused && f.z->d->state().paused &&
                  f.ref.dbg->state().pause_reason.kind == PauseReason::Kind::Step && f.z->d->state().pause_reason.kind == PauseReason::Kind::Step &&
                  lw == 1 && rw == 1 && pc >= 0x8D22 && pc <= 0x8D2C,
              "local " + std::to_string(lw) + " remote " + std::to_string(rw) + " pc " + std::to_string(pc));
    }
}

struct RunawayError {};   // a probe wait with no bound: the hook ends it instead of hanging the suite

struct ProbeRig {
    Pair  p{Bytes{0x00}, false};
    long  turns = 0;
    bool freeze = false;   // the served machine is not given frames (a target nobody resumed)

    ProbeEnv env() {
        ProbeEnv e;
        e.base.session_token = TOKEN;
        e.base.clock         = fake_now;
        e.wait_hook          = [this] {
            if (++turns > 8000) throw RunawayError{};
            if (!freeze && !p.srv.dbg->state().paused) p.srv.emu.run_frame();
            p.srv.dbg->pump(PumpBudget{});
        };
        e.make_link = [this](const jnext::remote::LinkSpec&) {
            return std::unique_ptr<ClientLink>(new MemoryLink(*p.lsn, LinkKind::Tcp));
        };
        return e;
    }
};

struct RtpRun {
    std::string out;
    int         rc = -1;
    bool        runaway = false;
};

static RtpRun run_rtp(std::vector<std::string> args, const ProbeEnv& env) {
    RtpRun r;
    std::vector<std::string> store = {"remote_target_probe"};
    store.insert(store.end(), args.begin(), args.end());
    std::vector<char*> argv;
    for (auto& a : store) argv.push_back(&a[0]);
    try {
        r.out = run_remote_probe_captured(static_cast<int>(argv.size()), argv.data(), env, r.rc);
    } catch (const RunawayError&) {
        r.runaway = true;
    }
    return r;
}

static const std::vector<std::string> RTP_ARGS = {"--scenario", "jnext", "--timeout-ms", "300", "--stop-timeout-ms", "1500",
                                                  "tcp:1.2.3.4:5"};

static std::vector<std::string> rtp_lines(const std::string& out, const std::string& status) {
    std::vector<std::string> names;
    std::size_t at = 0;
    while (at < out.size()) {
        std::size_t e = out.find('\n', at);
        if (e == std::string::npos) e = out.size();
        const std::string line = out.substr(at, e - at);
        at = e + 1;
        if (line.compare(0, 4, "RTP ") != 0) continue;
        const std::size_t sp = line.find(' ', 4);
        if (sp == std::string::npos) continue;
        std::size_t st = sp;
        while (st < line.size() && line[st] == ' ') ++st;
        if (line.compare(st, status.size(), status) == 0) names.push_back(line.substr(4, sp - 4));
    }
    return names;
}

/// The probe's output on one line (a row's detail is printed as one).
static std::string flat(std::string t) {
    for (char& c : t)
        if (c == '\n') c = '|';
    return t;
}

static bool out_has(const std::string& out, const std::string& needle) { return out.find(needle) != std::string::npos; }

static std::string join_names(const std::vector<std::string>& v) {
    std::string r;
    for (const auto& n : v) r += (r.empty() ? "" : ",") + n;
    return r;
}

static void probe_rows() {
    static const char* const NAMES[] = {"connect", "capabilities", "paused-at-connect", "slots", "load", "breakpoint",
                                        "step-into-call", "step-into", "step-out", "step-into-jr", "step-over",
                                        "run-to-cursor", "condition", "watchpoint", "run-pause", "disconnect",
                                        "resumed-after-disconnect"};
    {   // RTP-01: the honest served jnext
        ProbeRig rig;
        const RtpRun r = run_rtp(RTP_ARGS, rig.env());
        const auto ok = rtp_lines(r.out, "ok");
        std::vector<std::string> want(std::begin(NAMES), std::end(NAMES));
        check("RTP-01", "the scenario against the honest served jnext: exit 0, the 17 steps in order, every one ok, \"17 steps, 0 failed\"",
              !r.runaway && r.rc == 0 && ok == want && out_has(r.out, "scenario jnext: 17 steps, 0 failed") &&
                  rtp_lines(r.out, "FAILED").empty(),
              std::string(r.runaway ? "RUNAWAY " : "") + "rc " + std::to_string(r.rc) + " ok=" + join_names(ok) + " " + flat(r.out));
    }
    {   // RTP-02: usage
        const ProbeEnv none;
        struct Case { std::vector<std::string> args; int rc; };
        const std::vector<Case> cases = {
            {{"--scenario", "jnext"}, 2},
            {{"--scenario", "jnext", "tcp:1.2.3.4:5", "tcp:1.2.3.4:6"}, 2},
            {{"tcp:1.2.3.4:5"}, 2},
            {{"--scenario", "nope", "tcp:1.2.3.4:5"}, 2},
            {{"--scenario", "jnext", "--timeout-ms", "12x", "tcp:1.2.3.4:5"}, 2},
            {{"--scenario", "jnext", "--bogus", "tcp:1.2.3.4:5"}, 2},
            {{"--help"}, 0},
        };
        bool ok = true;
        std::string why;
        for (const Case& c : cases) {
            const RtpRun r = run_rtp(c.args, none);
            const bool usage = out_has(r.out, "usage: remote_target_probe");
            if (r.rc != c.rc || !usage || !rtp_lines(r.out, "ok").empty()) {
                ok = false;
                why += " [" + (c.args.empty() ? std::string("-") : c.args.back()) + " rc " + std::to_string(r.rc) + "]";
            }
        }
        check("RTP-02", "usage errors (no address, two addresses, no --scenario, unknown scenario, bad number, unknown option) exit 2 with the usage text; --help exits 0",
              ok, why);
    }
    {   // RTP-03: connect refused at once
        FakeListener closed;
        ProbeEnv env;
        env.base.session_token = TOKEN;
        env.base.clock         = fake_now;
        env.make_link          = [&closed](const jnext::remote::LinkSpec&) {
            return std::unique_ptr<ClientLink>(new MemoryLink(closed, LinkKind::Tcp));
        };
        const RtpRun r = run_rtp(RTP_ARGS, env);
        const auto failed = rtp_lines(r.out, "FAILED");
        check("RTP-03", "a connect that is refused: exit 1, \"RTP connect FAILED\", no other step line, \"1 steps, 1 failed\"",
              !r.runaway && r.rc == 1 && failed == std::vector<std::string>{"connect"} && rtp_lines(r.out, "ok").empty() &&
                  out_has(r.out, "scenario jnext: 1 steps, 1 failed"),
              "rc " + std::to_string(r.rc) + " " + flat(r.out));
    }
    {   // RTP-04: a wrong landing
        ProbeRig rig;
        ProbeEnv env = rig.env();
        env.after_step = [&rig](const std::string& step) {
            if (step == "load") rig.p.srv.emu.mmu().write(0x8006, 0x11);   // CALL 0x8011 instead of CALL 0x8010
        };
        const RtpRun r = run_rtp(RTP_ARGS, env);
        check("RTP-04", "a CALL that lands on 8011 instead of 8010: step-into-call FAILED naming PC 8011 and want 8010, exit 1, no later step but disconnect",
              !r.runaway && r.rc == 1 && rtp_lines(r.out, "FAILED") == std::vector<std::string>{"step-into-call"} &&
                  out_has(r.out, "PC 8011, want 8010") && !out_has(r.out, "RTP step-into ") &&
                  !out_has(r.out, "RTP resumed-after-disconnect") && out_has(r.out, "RTP disconnect ok") &&
                  out_has(r.out, "scenario jnext: 8 steps, 1 failed"),
              std::string(r.runaway ? "RUNAWAY " : "") + "rc " + std::to_string(r.rc) + " " + flat(r.out));
    }
    {   // RTP-05: no stop, bounded
        ProbeRig rig;
        ProbeEnv env = rig.env();
        env.after_step = [&rig](const std::string& step) {
            if (step == "load") {   // JR $ at 8001: the breakpoint at 8005 is never reached
                rig.p.srv.emu.mmu().write(0x8001, 0x18);
                rig.p.srv.emu.mmu().write(0x8002, 0xFE);
            }
        };
        const RtpRun r = run_rtp(RTP_ARGS, env);
        check("RTP-05", "a target that never reaches the breakpoint: breakpoint FAILED \"no stop within\", exit 1, bounded (no runaway), disconnect still runs",
              !r.runaway && r.rc == 1 && rtp_lines(r.out, "FAILED") == std::vector<std::string>{"breakpoint"} &&
                  out_has(r.out, "no stop within") && out_has(r.out, "RTP disconnect ok"),
              std::string(r.runaway ? "RUNAWAY " : "") + "rc " + std::to_string(r.rc) + " " + flat(r.out));
    }
    {   // RTP-06: not resumed after the disconnect
        ProbeRig rig;
        ProbeEnv env = rig.env();
        env.after_step = [&rig](const std::string& step) {
            if (step == "run-pause") rig.freeze = true;   // from here the served machine never runs again: nobody resumed it
        };
        const RtpRun r = run_rtp(RTP_ARGS, env);
        check("RTP-06", "a target that does not run after the disconnect: resumed-after-disconnect FAILED \"not resumed\", exit 1",
              !r.runaway && r.rc == 1 && rtp_lines(r.out, "FAILED") == std::vector<std::string>{"resumed-after-disconnect"} &&
                  out_has(r.out, "not resumed"),
              std::string(r.runaway ? "RUNAWAY " : "") + "rc " + std::to_string(r.rc) + " " + flat(r.out));
    }
    {   // RTP-07: wrong identity, hostile name
        Script sc;
        sc.name = std::string("jnext v0.0.1\n\x1b[31m");
        ProbeEnv env;
        env.base.session_token = TOKEN;
        env.base.clock         = fake_now;
        env.wait_hook          = [&sc] { sc.service(); };
        env.make_link          = [&sc](const jnext::remote::LinkSpec&) {
            return std::unique_ptr<ClientLink>(new MemoryLink(sc.lsn, LinkKind::Tcp));
        };
        const RtpRun r = run_rtp(RTP_ARGS, env);
        int failed_lines = 0;
        for (std::size_t at = 0; (at = r.out.find("RTP connect FAILED", at)) != std::string::npos; ++at) ++failed_lines;
        check("RTP-07", "a remote that says it is another program (name with a newline and an ESC): connect FAILED on ONE line naming the remote and the expected name, no control character in the output, exit 1",
              !r.runaway && r.rc == 1 && failed_lines == 1 && out_has(r.out, "expected \"jnext v") &&
                  out_has(r.out, "jnext v0.0.1") && r.out.find('\x1b') == std::string::npos &&
                  rtp_lines(r.out, "ok") == std::vector<std::string>{"disconnect"},
              std::string(r.runaway ? "RUNAWAY " : "") + "rc " + std::to_string(r.rc) + " " + flat(r.out));
    }
}

// RTG-UPL-27..36: the review round's rows (each kills a mutant the first rows left alive).
static void upl_review_rows() {
    namespace fs = std::filesystem;
    {   // 27: write_bank drops the CPU-view lines too
        Pair p;
        Bytes before(64), after(64);
        p.remote->peek(MemSpace::cpu(), 0x8000, before.size(), before.data());   // slot 4 = page 4, cached
        const Bytes pat = pattern(8192, 91);
        std::string why;
        const Result r = p.tgt->write_bank(4, pat.data(), why);
        p.remote->peek(MemSpace::cpu(), 0x8000, after.size(), after.data());
        check("RTG-UPL-27", "write_bank(4) after $8000 (slot 4, page 4) was read through the CPU view: the next CPU read shows the new bytes",
              r == Result::Ok && before != Bytes(pat.begin(), pat.begin() + 64) && after == Bytes(pat.begin(), pat.begin() + 64), why);
    }
    const std::string nex = upl::fixture_nex("sccz80-debug");
    {   // 28: a CMD_WRITE_BANK_MEM reply with a payload is a protocol error
        Scripted s([](Script& sc) {
            sc.custom = [](Script& me, const Command& c) {
                if (c.id == CMD_WRITE_BANK_MEM) { me.reply(c.seq, {0x55}); return true; }
                if (c.id == CMD_SET_SLOT) { me.reply(c.seq, {0}); return true; }
                return false;
            };
        });
        const UploadOutcome o = upload_program(*s.d, *s.tgt, nex);
        check("RTG-UPL-28", "a peer answering CMD_WRITE_BANK_MEM with a byte: the target is lost, the upload is not ok and no CMD_SET_SLOT was sent",
              !o.ok && !s.tgt->connected() && s.s.count(CMD_SET_SLOT) == 0, o.error);
    }
    {   // 29: the same for CMD_INTERRUPT_ON_OFF
        Scripted s([](Script& sc) {
            sc.custom = [](Script& me, const Command& c) {
                if (c.id == CMD_INTERRUPT_ON_OFF) { me.reply(c.seq, {0x55}); return true; }
                if (c.id == CMD_SET_SLOT) { me.reply(c.seq, {0}); return true; }
                return false;
            };
        });
        const UploadOutcome o = upload_program(*s.d, *s.tgt, nex);
        int pc_sets = 0;
        for (const Command& c : s.s.cmds)
            if (c.id == CMD_SET_REGISTER && !c.payload.empty() && c.payload[0] == 0) ++pc_sets;
        check("RTG-UPL-29", "a peer answering CMD_INTERRUPT_ON_OFF with a byte: the target is lost, the upload names \"interrupts off\" and PC is never set",
              !o.ok && !s.tgt->connected() && o.error.find("interrupts off") != std::string::npos && pc_sets == 0, o.error);
    }
    {   // 30: set_interrupts drops the cached registers
        Pair p;
        p.remote->registers();   // cached
        p.link->mark();
        const Result r = p.tgt->set_interrupts(false);
        p.remote->registers();
        check("RTG-UPL-30", "set_interrupts(false): the next register read is fetched again (the cached registers held the old interrupt state)",
              r == Result::Ok && p.link->count_since(CMD_GET_REGISTERS) >= 1);
    }
    {   // 31: the refusal of a path that is not a regular file names the file and the reason
        const std::string d = upl::scratch() + "/x31.nex";
        fs::create_directories(d);
        Pair p;
        p.link->mark();
        const UploadOutcome o = upload_program(*p.remote, *p.tgt, d);
        check("RTG-UPL-31", "upload_program of a directory: refused with the helper's reason, \"not a regular file\", naming x31.nex, zero frames",
              !o.ok && o.error.find("not a regular file") != std::string::npos && o.error.find("x31.nex") != std::string::npos &&
                  o.error.find("cannot be uploaded:") != std::string::npos &&
                  p.link->since() == 0,
              o.error);
    }
    {   // 32: the expanded-RAM warning starts at bank 48
        nexw::Spec s;
        s.banks = {2, 48};
        NexUploadPlan a;
        const std::string w = upl::plan_of(s, Profile::DezogifNg, false, a, "u32");
        int n = 0;
        for (const auto& x : a.warnings) n += upl::has(x, "expanded") ? 1 : 0;
        check("RTG-UPL-32", "plan, dezogif_ng: banks 2 and 48 give exactly one expanded-RAM warning (48 is the first bank past 768 KB)",
              w.empty() && n == 1, w);
    }
    {   // 33 and 34: the outcome carries the plan's warnings and the page count
        const std::string d = upl::scratch() + "/u33.nex";
        nexw::Spec s;
        s.file_handle = 1;
        nexw::write(d, s);
        Pair p;
        const UploadOutcome o = upload_program(*p.remote, *p.tgt, d);
        bool warned = false;
        for (const auto& w : o.warnings) warned = warned || upl::has(w, "file handle");
        check("RTG-UPL-33", "upload_program of a NEX with a file handle: ok, and the outcome (what the Qt action logs) carries the file-handle warning",
              o.ok && warned, o.error);
        const std::string d2 = Fx::copy("sdcc-banked-run", true);
        Pair q;
        const UploadOutcome o2 = upload_program(*q.remote, *q.tgt, d2 + "/prog.nex");
        check("RTG-UPL-34", "upload_program of z88dk sdcc-banked-run: pages written = 4 (the count the status bar shows)",
              o2.ok && o2.pages == 4, std::to_string(o2.pages) + " " + o2.error);
        std::error_code ec;
        fs::remove_all(d2, ec);
    }
    {   // 35: a V1.3 file without the opt-in is refused by the sequence, before any frame
        const std::string d = upl::scratch() + "/u35.nex";
        nexw::Spec s;
        s.version = "V1.3";
        nexw::write(d, s);
        Pair p;
        p.link->mark();
        const UploadOutcome o = upload_program(*p.remote, *p.tgt, d, false);
        check("RTG-UPL-35", "upload_program of a V1.3 file with allow_v13 false (the GUI's call): refused \"experimental\", zero frames",
              !o.ok && upl::has(o.error, "experimental") && p.link->since() == 0, o.error);
    }
    {   // 36: a target that does not keep the pages the NEX asks for past 768 KB
        const std::string d = upl::scratch() + "/u36.nex";
        nexw::Spec s;
        s.banks = {2, 48};
        s.ram_required = 2;   // 2048 KB
        nexw::write(d, s);
        Scripted drop;   // a peer whose reads of a bank are not what was written: it keeps nothing
        const UploadOutcome o = upload_program(*drop.d, *drop.tgt, d);
        Pair big;
        const UploadOutcome o2 = upload_program(*big.remote, *big.tgt, d);
        check("RTG-UPL-36", "a NEX asking for 2048 KB uploaded to a target that does not keep page 96 (a scripted peer): refused at page 96, \"did not keep it\", "
                            "never reported as uploaded; the same file on a Next with the RAM uploads, 4 pages",
              !o.ok && upl::has(o.error, "page 96:") && upl::has(o.error, "did not keep it") && upl::has(o.error, "2048 KB") && drop.s.count(CMD_SET_SLOT) == 0 &&
                  o2.ok && o2.pages == 4,
              o.error + " | " + o2.error);
    }
}

// RTG-UPL-20..25, 37, 38: the dezogif_ng profile (Stage B) and the read-back's status check.
static void upl_dz_rows() {
    namespace fs = std::filesystem;
    const auto ids_since = [](const Dz& z) { return z.ids_since(); };
    {   // 20
        const std::string d = Fx::copy("sdcc-banked-run", true);
        auto z_h = std::make_unique<Dz>(prog_loop(0x9000), false);   // heap: an Emulator each, wasm's stack is 8 MB
        Dz& z = *z_h;
        upl::Ref ref(d + "/prog.nex");
        z.link->mark();
        const std::size_t before = z.f.ids.size();
        const UploadOutcome o = upload_program(*z.d, *z.tgt, d + "/prog.nex");
        const std::vector<int> ids = ids_since(z);
        std::vector<int> writes;
        bool in_set = true;
        for (int id : ids) {
            in_set = in_set && (id == 3 || id == 4 || id == 5 || id == 8 || id == 9 || id == 10 || id == 23);
            if (id == 5 || id == 10 || id == 9 || id == 4 || id == 23) writes.push_back(id);
        }
        std::vector<int> want = {5, 5, 5, 5, 10, 10, 10, 10, 10, 10, 10, 9};
        for (int i = 0; i < 13; ++i) want.push_back(4);
        want.push_back(23);
        want.push_back(4);
        const bool pages = upl::pages_equal(ref.emu, z.f.emu(), 4) && upl::pages_equal(ref.emu, z.f.emu(), 5) &&
                           upl::pages_equal(ref.emu, z.f.emu(), 20) && upl::pages_equal(ref.emu, z.f.emu(), 21);
        const auto sl = z.f.dbg().mmu_slots();
        const std::uint8_t wslots[8] = {0xFF, 0xFF, 0x0A, 0x0B, 0x04, 0x05, 0x00, 0x01};
        bool slots = true;
        for (int i = 0; i < 8; ++i) slots = slots && sl[static_cast<std::size_t>(i)].nr_page == wslots[i];
        Z80Registers a = ref.emu.cpu().get_registers(), b = z.f.emu().cpu().get_registers();
        a.IM = b.IM = 0;
        a.IFF1 = a.IFF2 = b.IFF1 = b.IFF2 = 0;
        check("RTG-UPL-20", "dezogif_ng (fake), z88dk sdcc-banked-run: the writes are CMD 5 for pages 4, 5, 20, 21, CMD 10 for slots 1-7 (none for slot 0), "
                            "CMD 9, 13 CMD 4, CMD 23 [0], CMD 4 PC last; only ids 3, 4, 5, 8, 9, 10, 23 sent; no reset; the stub holds the pages, the slot "
                            "table, the registers and IM 1 of a local --load and its interrupt bit is clear",
              o.ok && writes == want && in_set && z.f.resets == 0 && z.f.ids.size() > before && pages && slots &&
                  upl::same_core(a, b) && z.f.im_byte == 1 && (z.f.interrupt_state & 0x04) == 0,
              o.error + " writes=" + std::to_string(writes.size()));
        std::error_code ec;
        fs::remove_all(d, ec);
    }
    {   // 21
        const std::string d = Fx::copy("sccz80-debug", true);
        auto z_h = std::make_unique<Dz>(prog_loop(0x9000), false);   // heap: an Emulator each, wasm's stack is 8 MB
        Dz& z = *z_h;
        const bool before = !z.d->capabilities().has(Capability::Run) && !z.d->capabilities().has(Capability::InstructionStep) &&
                            !z.d->capabilities().has(Capability::RunToCursor) &&
                            z.d->why_unavailable(Capability::Run).find("upload one") != std::string::npos;
        const auto refused = z.d->load_program_sidecars(d + "/prog.nex");
        const UploadOutcome o = upload_program(*z.d, *z.tgt, d + "/prog.nex");
        const bool after = z.d->capabilities().has(Capability::Run) && z.d->capabilities().has(Capability::InstructionStep) &&
                           z.d->capabilities().has(Capability::RunToCursor) &&
                           z.d->register_validity().valid(RegisterValidity::Field::Core);
        check("RTG-UPL-21", "dezogif_ng (fake): before the upload Run, InstructionStep and RunToCursor are absent (\"upload one\") and the sidecars are "
                            "refused; after it the three are present, the registers are valid and the sidecars attached without a problem",
              before && refused.sources == -1 && o.ok && after && o.sidecars.problem.empty() && o.sidecars.sources > 0,
              o.error + " " + o.sidecars.problem);
        std::error_code ec;
        fs::remove_all(d, ec);
    }
    {   // 22
        bool refused = true;
        for (int bank : {45, 46, 47}) {
            const std::string path = upl::scratch() + "/u22.nex";
            nexw::Spec s;
            s.banks = {2, bank};
            nexw::write(path, s);
            auto z_h = std::make_unique<Dz>(prog_loop(0x9000), false);   // heap: an Emulator each, wasm's stack is 8 MB
            Dz& z = *z_h;
            z.link->mark();
            const UploadOutcome o = upload_program(*z.d, *z.tgt, path);
            refused = refused && !o.ok && z.link->since() == 0 && z.f.resets == 0;
        }
        for (int eb : {45, 46, 47}) {
            const std::string path = upl::scratch() + "/u22e.nex";
            nexw::Spec s;
            s.entry_bank = static_cast<std::uint8_t>(eb);
            nexw::write(path, s);
            auto z_h = std::make_unique<Dz>(prog_loop(0x9000), false);   // heap: an Emulator each, wasm's stack is 8 MB
            Dz& z = *z_h;
            z.link->mark();
            const UploadOutcome o = upload_program(*z.d, *z.tgt, path);
            refused = refused && !o.ok && z.link->since() == 0 && z.f.resets == 0;
        }
        auto z_h = std::make_unique<Dz>(prog_loop(0x9000), false);   // heap: an Emulator each, wasm's stack is 8 MB
        Dz& z = *z_h;
        z.link->mark();
        std::string why;
        const Bytes page(8192, 0x5A);
        const Result r94 = z.tgt->write_bank(94, page.data(), why);
        const Result r91 = z.tgt->write_bank(91, page.data(), why);
        check("RTG-UPL-22", "dezogif_ng (fake): a NEX holding banks 45, 46 or 47, or with one as its entry bank, is refused before any frame and no session reset; "
                            "write_bank(94) and write_bank(91) called directly are RefusedUnavailable with no frame",
              refused && r94 == Result::RefusedUnavailable && r91 == Result::RefusedUnavailable && z.link->since() == 0 && z.f.resets == 0);
    }
    {   // 23
        const std::string d = Fx::copy("sdcc-banked-run", true);
        auto z_h = std::make_unique<Dz>(prog_loop(0x9000), false, [](FakeDezogif& f) { f.cmd5_fail_at = 2; f.cmd5_error_text = std::string("no\x01room"); });   // heap: an Emulator each, wasm's stack is 8 MB
        Dz& z = *z_h;
        z.link->mark();
        const UploadOutcome o = upload_program(*z.d, *z.tgt, d + "/prog.nex");
        check("RTG-UPL-23", "dezogif_ng (fake) answering the second CMD 5 with error 1 and \"no\\x01room\": the upload stops at page 5 with \"no?room\" and \"part of\", "
                            "no CMD 10 or later command is sent, and Run stays absent",
              !o.ok && o.error.find("page 5") != std::string::npos && o.error.find("no?room") != std::string::npos &&
                  o.error.find("part of") != std::string::npos && z.f.count(CMD_WRITE_BANK) == 2 && z.f.count(CMD_SET_SLOT) == 0 &&
                  !z.d->capabilities().has(Capability::Run),
              o.error);
        std::error_code ec;
        fs::remove_all(d, ec);
    }
    {   // 24
        const Bytes page(8192, 0x33);
        std::string w1, w2, w3, w4;
        auto a = std::make_unique<Dz>(prog_loop(0x9000), false, [](FakeDezogif& f) { f.cmd5_reply_mode = 1; });   // on the heap: an Emulator each, and wasm's stack is 8 MB
        const Result r1 = a->tgt->write_bank(4, page.data(), w1);
        auto b = std::make_unique<Dz>(prog_loop(0x9000), false);
        const Result r2 = b->tgt->write_bank(4, page.data(), w2);
        auto c = std::make_unique<Dz>(prog_loop(0x9000), false, [](FakeDezogif& f) { f.cmd5_reply_mode = 2; });
        const Result r3 = c->tgt->write_bank(4, page.data(), w3);
        auto e = std::make_unique<Dz>(prog_loop(0x9000), false, [](FakeDezogif& f) { f.cmd5_fail_at = 1; f.cmd5_error_text = std::string(300, 'A'); });
        const Result r4 = e->tgt->write_bank(4, page.data(), w4);
        std::string w5;
        auto g = std::make_unique<Dz>(prog_loop(0x9000), false, [](FakeDezogif& f) { f.cmd5_reply_mode = 3; });
        const Result r5 = g->tgt->write_bank(4, page.data(), w5);
        check("RTG-UPL-24", "dezogif_ng CMD 5 replies: an empty one loses the target; [0, 0] is Ok; [1, 'a', 'b'] with no terminator gives \"ab\"; an error text of "
                            "300 characters is cut to 80; [1, 'a', 'b', 0, 'x', 'y'] stops at the terminator (\"ab\")",
              r1 == Result::Unsupported && !a->tgt->connected() && r2 == Result::Ok && r3 == Result::RefusedUnavailable && w3 == "ab" &&
                  r4 == Result::RefusedUnavailable && w4.size() == 80 && w4 == std::string(80, 'A') &&
                  r5 == Result::RefusedUnavailable && w5 == "ab",
              w1 + "|" + w3 + "|" + std::to_string(w4.size()));
    }
    {   // 25
        const std::string d = Fx::copy("sccz80-debug", true);
        auto z_h = std::make_unique<Dz>(prog_loop(0x9000), false);   // heap: an Emulator each, wasm's stack is 8 MB
        Dz& z = *z_h;
        const UploadOutcome first = upload_program(*z.d, *z.tgt, d + "/prog.nex");
        z.d->run(z.a);
        for (int i = 0; i < 3; ++i) z.pump();
        const std::size_t n = z.f.ids.size();
        const UploadOutcome o = upload_program(*z.d, *z.tgt, d + "/prog.nex");
        check("RTG-UPL-25", "dezogif_ng (fake), the program running after an upload: a second upload is refused \"running\" and the stub receives nothing",
              first.ok && !o.ok && o.error.find("running") != std::string::npos && z.f.ids.size() == n, o.error);
        std::error_code ec;
        fs::remove_all(d, ec);
    }
    {   // 39: write_bank drops the cached CPU view on dezogif_ng too
        auto z_h = std::make_unique<Dz>(prog_loop(0x9000), false);   // heap: an Emulator each, wasm's stack is 8 MB
        Dz& z = *z_h;
        Bytes before(64), after(64);
        z.tgt->read(MemSpace::cpu(), 0x8000, before.size(), before.data());   // slot 4 = page 4, cached
        const Bytes pat = pattern(8192, 17);
        std::string why;
        const Result r = z.tgt->write_bank(4, pat.data(), why);
        z.tgt->read(MemSpace::cpu(), 0x8000, after.size(), after.data());
        const Bytes want(pat.begin(), pat.begin() + 64);
        check("RTG-UPL-39", "dezogif_ng (fake): after write_bank(4) a CPU read of $8000 (slot 4, page 4, read before) shows the new bytes",
              r == Result::Ok && before != want && after == want, why);
    }
    {   // 40: a stop read but not yet handled still counts as running
        const std::string d = Fx::copy("sccz80-debug", true);
        auto z_h = std::make_unique<Dz>(prog_loop(0x9000), false);   // heap: an Emulator each, wasm's stack is 8 MB
        Dz& z = *z_h;
        const UploadOutcome first = upload_program(*z.d, *z.tgt, d + "/prog.nex");
        z.d->run(z.a);
        for (int i = 0; i < 3; ++i) z.pump();
        const bool was_running = z.tgt->client().running();
        z.f.press_nmi();   // the stub's NTF_PAUSE
        for (int i = 0; i < 6 && !z.tgt->client().pause_pending(); ++i) {
            z.f.service();
            z.tgt->client().poll(0);
        }
        const bool window = !z.tgt->client().running() && z.tgt->client().pause_pending();   // read, not handled
        const std::string un = z.tgt->upload_unavailable();
        z.link->mark();
        std::string why;
        const Bytes page(8192, 0x44);
        const Result r = z.tgt->write_bank(4, page.data(), why);
        check("RTG-UPL-40", "dezogif_ng (fake), a stop read but not yet handled: upload_unavailable() says \"running\" (the action is greyed) and write_bank "
                            "called directly is RefusedRunning with \"running\" and no frame",
              first.ok && was_running && window && un.find("running") != std::string::npos && r == Result::RefusedRunning &&
                  why.find("running") != std::string::npos && z.link->since() == 0,
              "first=" + std::to_string(first.ok) + " was_running=" + std::to_string(was_running) + " window=" + std::to_string(window) + " r=" + std::to_string(static_cast<int>(r)) + " since=" +
                  std::to_string(z.link->since()) + " " + un + "|" + why);
        std::error_code ec;
        fs::remove_all(d, ec);
    }
    {   // 37: the decision on the RAM read-back
        const std::string path = upl::scratch() + "/u37.nex";
        nexw::Spec s;
        s.banks = {2, 48};
        s.ram_required = 2;
        nexw::write(path, s);
        auto z_h = std::make_unique<Dz>(prog_loop(0x9000), false);   // heap: an Emulator each, wasm's stack is 8 MB
        Dz& z = *z_h;
        z.link->mark();
        const UploadOutcome o = upload_program(*z.d, *z.tgt, path);
        bool warned = false;
        for (const auto& w : o.warnings) warned = warned || upl::has(w, "expanded");
        check("RTG-UPL-37", "dezogif_ng serves no page read, so a bank of 48 or more is a warning, not a refusal and not a read-back: the upload is ok with the "
                            "expanded-RAM warning, pages 96 and 97 written by CMD 5, and CMD_READ_BANK_MEM never sent",
              o.ok && warned && z.link->count_since(CMD_READ_BANK_MEM) == 0 && z.f.count(CMD_READ_BANK_MEM) == 0 && z.f.resets == 0 &&
                  std::count(z.f.cmd5_pages.begin(), z.f.cmd5_pages.end(), 96) == 1 && std::count(z.f.cmd5_pages.begin(), z.f.cmd5_pages.end(), 97) == 1,
              o.error);
    }
    {   // 38: the read-back's status and length check, with a bank of zeros
        const std::string path = upl::scratch() + "/u38.nex";
        nexw::Spec s;
        s.banks = {2, 48};
        s.ram_required = 2;
        Bytes f = nexw::build(s);
        std::fill(f.begin() + 512 + 16384, f.begin() + 512 + 2 * 16384, 0);   // bank 48 follows bank 2: all zeros
        {
            std::ofstream out(path, std::ios::binary | std::ios::trunc);
            out.write(reinterpret_cast<const char*>(f.data()), static_cast<std::streamsize>(f.size()));
        }
        Scripted sc([](Script& x) {
            x.custom = [](Script& me, const Command& c) {
                if (c.id == CMD_READ_BANK_MEM) { me.reply(c.seq, {}); return true; }   // nothing to serve
                return false;
            };
        });
        const UploadOutcome o = upload_program(*sc.d, *sc.tgt, path);
        check("RTG-UPL-38", "a peer answering the page-96 read EMPTY while bank 48 is all zeros: refused at page 96 (the read's status and length are checked, "
                            "a zero-filled buffer is not taken for the page), no CMD_SET_SLOT sent",
              !o.ok && o.error.find("page 96:") != std::string::npos && sc.s.count(CMD_SET_SLOT) == 0, o.error);
    }
}

// ==============================================================================================
// RTP-DZG - the remote-target probe's `dezogif` scenario over a FakeDezogif (GH #524)
// ==============================================================================================
//
// ORACLE. The scenario's own expected values come from the Z80 encodings of its 19-byte program and the NEX header
// it writes (UM0080); the fake is the stub's wire behaviour (fake_dezogif.h). Known-answer perturbations: a CALL
// retargeted, a stub whose poll break is dead, a stub that resets on the next command.

static const Bytes& prog_probe_bytes() {
    static const Bytes b = {0xF3, 0x21, 0x00, 0x90, 0x34, 0xCD, 0x10, 0x80, 0x18, 0xF7, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x23, 0x34, 0xC9};
    return b;
}

struct DzProbeRig {
    FakeDezogif f;
    long        turns = 0;
    std::string dir;

    explicit DzProbeRig(const std::function<void(FakeDezogif&)>& tweak = nullptr) : f(prog_loop(0x9000)) {
        if (tweak) tweak(f);
        static int n = 0;
        dir = (std::filesystem::temp_directory_path() / ("jnext_rtp_dzg_" + std::to_string(::getpid()) + "_" + std::to_string(++n))).string();
        std::filesystem::create_directories(dir);
    }
    ~DzProbeRig() {
        std::error_code ec;
        std::filesystem::remove_all(dir, ec);
    }
    ProbeEnv env() {
        ProbeEnv e;
        e.base.session_token = TOKEN;
        e.base.clock         = fake_now;
        e.wait_hook          = [this] {
            if (++turns > 60000) throw RunawayError{};
            f.service();
        };
        e.make_link = [this](const jnext::remote::LinkSpec&) {
            return std::unique_ptr<ClientLink>(new MemoryLink(f.lsn, LinkKind::Tcp));
        };
        return e;
    }
    std::vector<std::string> args() const {
        return {"--scenario", "dezogif", "--work-dir", dir, "--timeout-ms", "300", "--stop-timeout-ms", "1500", "tcp:1.2.3.4:5"};
    }
};

static void probe_dzg_rows() {
    static const char* const NAMES[] = {"connect", "no-debuggee", "slots-at-connect", "upload", "breakpoint",
                                        "continue-from-breakpoint", "step-into-call", "step-into", "step-out",
                                        "step-into-jr", "step-over-onto-breakpoint", "step-over-call", "run-to-cursor",
                                        "edit-while-running", "pause-running", "gate-unsupported", "gate-running",
                                        "disconnect", "reconnect"};
    const std::vector<std::string> want(std::begin(NAMES), std::end(NAMES));
    {   // RTP-DZG-01: the honest fake, the 00.26 order
        DzProbeRig rig;
        const RtpRun r = run_rtp(rig.args(), rig.env());
        const auto ok  = rtp_lines(r.out, "ok");
        bool running_only_pause = true;
        for (std::size_t i = 0; i < rig.f.ids.size(); ++i)
            if (rig.f.while_running[i] && rig.f.ids[i] != CMD_PAUSE) running_only_pause = false;
        NexLoader nl;
        const bool parsed = nl.load(rig.dir + "/rtp-dezogif.nex");
        bool bytes = false;
        if (parsed) {
            const std::uint8_t* b2 = nl.bank_data(2);
            bytes = b2 != nullptr && std::equal(prog_probe_bytes().begin(), prog_probe_bytes().end(), b2) && b2[0x1000] == 0 && b2[0x1001] == 0;
        }
        check("RTP-DZG-01", "the dezogif scenario against the honest fake stub (the 00.26 order): exit 0, the 19 steps in order, every one ok, "
                            "\"scenario dezogif: 19 steps, 0 failed\"; the stub was never reset and every command it received while the "
                            "program ran is CMD 7; the NEX the probe wrote parses with NexLoader and bank 2 holds the program and two zero counters",
              !r.runaway && r.rc == 0 && ok == want && out_has(r.out, "scenario dezogif: 19 steps, 0 failed") &&
                  rtp_lines(r.out, "FAILED").empty() && rig.f.resets == 0 && running_only_pause && parsed && bytes,
              std::string(r.runaway ? "RUNAWAY " : "") + "rc " + std::to_string(r.rc) + " ok=" + join_names(ok) + " " + flat(r.out));
    }
    {   // RTP-DZG-06: the same against a 00.27 stub (the CMD_PAUSE answered before the NTF_PAUSE)
        DzProbeRig rig([](FakeDezogif& f) { f.pause_reply_first = true; });
        const RtpRun r = run_rtp(rig.args(), rig.env());
        const auto ok  = rtp_lines(r.out, "ok");
        check("RTP-DZG-06", "the dezogif scenario against a 00.27 fake (the poll break answers CMD_PAUSE before its NTF_PAUSE): exit 0, the same "
                            "19 steps, every one ok, the stub never reset",
              !r.runaway && r.rc == 0 && ok == want && out_has(r.out, "scenario dezogif: 19 steps, 0 failed") && rig.f.resets == 0,
              std::string(r.runaway ? "RUNAWAY " : "") + "rc " + std::to_string(r.rc) + " ok=" + join_names(ok) + " " + flat(r.out));
    }
    {   // RTP-DZG-08: the CMD_CLOSE reply leaves at the stub's next turn, on the connection current then
        DzProbeRig rig([](FakeDezogif& f) { f.late_close_reply = true; });
        const RtpRun r = run_rtp(rig.args(), rig.env());
        const auto ok  = rtp_lines(r.out, "ok");
        check("RTP-DZG-08", "the dezogif scenario against a stub whose CMD_CLOSE reply is sent at its next turn, on the connection current then "
                            "(a reconnect gets the old session's reply unless the client awaited it): exit 0, the 19 steps, 0 failed, reconnect ok",
              !r.runaway && r.rc == 0 && ok == want && out_has(r.out, "scenario dezogif: 19 steps, 0 failed") &&
                  rtp_lines(r.out, "FAILED").empty() && rig.f.resets == 0,
              std::string(r.runaway ? "RUNAWAY " : "") + "rc " + std::to_string(r.rc) + " ok=" + join_names(ok) + " " + flat(r.out));
    }
    {   // RTP-DZG-02: a wrong landing
        DzProbeRig rig;
        ProbeEnv env = rig.env();
        env.after_step = [&rig](const std::string& name) {
            if (name == "continue-from-breakpoint") rig.f.poke(0x8006, 0x11);   // CALL 0x8011 instead of 0x8010
        };
        const RtpRun r = run_rtp(rig.args(), env);
        check("RTP-DZG-02", "a CALL that lands on another address than the program's encoding says (the stub's memory changed after the "
                            "breakpoint stops): step-into-call FAILED naming \"want 8010\", exit 1, no step after it but disconnect, "
                            "\"scenario dezogif: 8 steps, 1 failed\"",
              !r.runaway && r.rc == 1 && rtp_lines(r.out, "FAILED") == std::vector<std::string>{"step-into-call"} &&
                  out_has(r.out, "want 8010") && !out_has(r.out, "RTP step-into ") && !out_has(r.out, "RTP reconnect") &&
                  out_has(r.out, "RTP disconnect ok") && out_has(r.out, "scenario dezogif: 8 steps, 1 failed"),
              std::string(r.runaway ? "RUNAWAY " : "") + flat(r.out));
    }
    {   // RTP-DZG-07: a program byte that is not the one uploaded (what a patch left behind looks like)
        DzProbeRig rig;
        ProbeEnv env = rig.env();
        env.after_step = [&rig](const std::string& name) {
            if (name == "upload") rig.f.poke(0x8006, 0x11);   // the CALL's low byte: CALL 0x8011 instead of 0x8010
        };
        const RtpRun r = run_rtp(rig.args(), env);
        check("RTP-DZG-07", "a byte of the program that differs from the uploaded one (0x8006 is 11, not 10): breakpoint FAILED naming the bytes at "
                            "8005 (\"not CD 10 80\"), exit 1, no step after it but disconnect, \"6 steps, 1 failed\"",
              !r.runaway && r.rc == 1 && rtp_lines(r.out, "FAILED") == std::vector<std::string>{"breakpoint"} &&
                  out_has(r.out, "are not CD 10 80") && !out_has(r.out, "RTP continue-from-breakpoint") && !out_has(r.out, "RTP reconnect") &&
                  out_has(r.out, "RTP disconnect ok") && out_has(r.out, "scenario dezogif: 6 steps, 1 failed"),
              std::string(r.runaway ? "RUNAWAY " : "") + flat(r.out));
    }
    {   // RTP-DZG-03: Pause cannot reach the program
        DzProbeRig rig;
        ProbeEnv env = rig.env();
        env.after_step = [&rig](const std::string& name) {
            if (name == "run-to-cursor") rig.f.async_break = false;
        };
        const RtpRun r = run_rtp(rig.args(), env);
        check("RTP-DZG-03", "a stub whose poll break is dead: edit-while-running FAILED \"no stop within\", exit 1, bounded (no runaway), "
                            "disconnect still runs",
              !r.runaway && r.rc == 1 && rtp_lines(r.out, "FAILED") == std::vector<std::string>{"edit-while-running"} &&
                  out_has(r.out, "no stop within") && out_has(r.out, "RTP disconnect ok"),
              std::string(r.runaway ? "RUNAWAY " : "") + flat(r.out));
    }
    {   // RTP-DZG-04: a stub that resets
        DzProbeRig rig;
        ProbeEnv env = rig.env();
        env.after_step = [&rig](const std::string& name) {
            if (name == "pause-running") rig.f.reset_next = true;   // its next command is one it does not know: no reply, reset
        };
        const RtpRun r = run_rtp(rig.args(), env);
        check("RTP-DZG-04", "a stub that resets on the command after pause-running: gate-unsupported FAILED (the session is lost), exit 1, "
                            "bounded, disconnect still runs and does not hang",
              !r.runaway && r.rc == 1 && rtp_lines(r.out, "FAILED") == std::vector<std::string>{"gate-unsupported"} &&
                  rig.f.resets == 1 && out_has(r.out, "RTP disconnect ok"),
              std::string(r.runaway ? "RUNAWAY " : "") + flat(r.out));
    }
    {   // RTP-DZG-05: usage
        DzProbeRig rig;
        const std::string file = rig.dir + "/a-file";
        {
            std::ofstream(file) << "x";
        }
        const std::vector<std::vector<std::string>> bad = {
            {"--scenario", "dezogif", "tcp:1.2.3.4:5"},
            {"--scenario", "dezogif", "--work-dir", rig.dir + "/nope", "tcp:1.2.3.4:5"},
            {"--scenario", "dezogif", "--work-dir", file, "tcp:1.2.3.4:5"},
        };
        ProbeEnv none;
        bool all_bad = true;
        std::string why;
        for (const auto& a : bad) {
            const RtpRun r = run_rtp(a, none);
            if (r.rc != 2 || !out_has(r.out, "usage: remote_target_probe") || !rtp_lines(r.out, "ok").empty()) {
                all_bad = false;
                why += " [rc " + std::to_string(r.rc) + " " + flat(r.out) + "]";
            }
        }
        const RtpRun h = run_rtp({"--help"}, none);
        check("RTP-DZG-05", "usage: --scenario dezogif without --work-dir, with a missing directory and with a regular file as the directory each "
                            "exit 2 with the usage text and no step line; --help exits 0 and lists dezogif and --work-dir",
              all_bad && h.rc == 0 && out_has(h.out, "dezogif") && out_has(h.out, "--work-dir"), why);
    }
}


// ── RCS-20..: Step Out by return address on a remote jnext (R3.4), and RCV-14 on the dezogif_ng profile ──
//
// Oracle: the LOCAL Step Out of the reference machine (the first RET that pops past the armed SP), the fixtures' own maps
// (the CALL at 8CE3 returns to 8CE6 in master/sdcc-cvars, the CALL at 8DD6 to 8DD9 in master/sccz80-cvars), and the wire:
// ONE CMD_CONTINUE whose first temporary is the return address, one CMD 42 on the slot and one CMD 43.
static std::uint16_t payload_u16(const std::optional<Bytes>& p, size_t at) {
    return p && p->size() >= at + 2 ? static_cast<std::uint16_t>((*p)[at] | ((*p)[at + 1] << 8)) : 0xFFFF;
}

static void rcso_rows() {
    {   // RCS-20
        Rcv o("sdcc-cvars", 0x8C97, false);
        std::string why;
        bool landed = false;
        if (o.err.empty()) {
            o.f->p.link->mark();
            landed = step_both(o.f->p, V_OUT, why);
        }
        const auto& l = *o.f->p.link;
        const auto rr = o.err.empty() ? o.remote().registers() : Z80Registers{};
        const auto fr = o.err.empty() ? o.ref().registers() : Z80Registers{};
        check("RCS-20", "master/sdcc-cvars in sum ($8C97): Step Out lands where the local one does ($8CE6, SP $FF3D, Step); the remote "
                        "sent ONE CMD_CONTINUE whose first temporary is $8CE6, one CMD 42 on $FF3B and one CMD 43",
              o.err.empty() && landed && rr.PC == 0x8CE6 && fr.PC == 0x8CE6 && rr.SP == 0xFF3D && fr.SP == 0xFF3D &&
                  l.count_since(CMD_CONTINUE) == 1 && payload_u16(l.last_payload(CMD_CONTINUE), 1) == 0x8CE6 &&
                  l.count_since(CMD_ADD_WATCHPOINT) == 1 && payload_u16(l.last_payload(CMD_ADD_WATCHPOINT), 0) == 0xFF3B &&
                  l.count_since(CMD_REMOVE_WATCHPOINT) == 1,
              o.err + " | " + why + " | remote PC " + std::to_string(rr.PC) + " SP " + std::to_string(rr.SP) + " ref PC " + std::to_string(fr.PC) + " SP " + std::to_string(fr.SP) + " | continues " +
                  std::to_string(l.count_since(CMD_CONTINUE)) + " wp@" + std::to_string(payload_u16(l.last_payload(CMD_ADD_WATCHPOINT), 0)) + " add " + std::to_string(l.count_since(CMD_ADD_WATCHPOINT)) + " rm " +
                  std::to_string(l.count_since(CMD_REMOVE_WATCHPOINT)));
    }
    {   // RCS-33
        Rcv o("sdcc-cvars", 0x8C97, false, {CMD_ADD_WATCHPOINT, CMD_REMOVE_WATCHPOINT});
        std::string why;
        bool landed = false;
        if (o.err.empty()) {
            o.f->p.link->mark();
            landed = step_both(o.f->p, V_OUT, why);
        }
        const auto& l = *o.f->p.link;
        const auto rr = o.err.empty() ? o.remote().registers() : Z80Registers{};
        check("RCS-33", "the same Step Out on a peer that does not advertise commands 42 and 43: no watch is set or removed, one CMD_CONTINUE "
                        "to $8CE6, and the landing is the local one",
              o.err.empty() && landed && !o.remote().capabilities().has(Capability::Watchpoints) && rr.PC == 0x8CE6 && rr.SP == 0xFF3D &&
                  l.count_since(CMD_ADD_WATCHPOINT) == 0 && l.count_since(CMD_REMOVE_WATCHPOINT) == 0 && l.count_since(CMD_CONTINUE) == 1 &&
                  payload_u16(l.last_payload(CMD_CONTINUE), 1) == 0x8CE6,
              o.err + " | " + why + " | " + std::to_string(l.count_since(CMD_CONTINUE)));
    }
    {   // RCS-21
        Rcv o("sccz80-cvars", 0x8D3E, false);
        std::string why;
        bool landed = false;
        if (o.err.empty()) {
            o.f->p.link->mark();
            landed = step_both(o.f->p, V_OUT, why);
        }
        const auto& l = *o.f->p.link;
        const auto rr = o.err.empty() ? o.remote().registers() : Z80Registers{};
        const auto fr = o.err.empty() ? o.ref().registers() : Z80Registers{};
        // Divergence 8: sccz80 ends a push-frame function with `call l_debug_pop_frame`, whose RET pops past the armed SP, so the LOCAL
        // Step Out stops there, still inside sum ($8D53, the RET after the helper). The remote runs to the caller. The local one's NEXT
        // Step Out from $8D53 lands in the caller, where the remote's single Step Out already is.
        bool second = false;
        if (landed && fr.PC == 0x8D53) {
            second = o.ref().step_out(o.f->p.rc) == Result::Ok && settle_ref(o.f->p);
        }
        const auto fr2 = o.err.empty() ? o.ref().registers() : Z80Registers{};
        check("RCS-21", "master/sccz80-cvars in sum ($8D3E, a push-frame function): the remote's Step Out lands in the caller ($8DD9, SP $FF35) "
                        "with at most 3 CMD_CONTINUE; the local one stops at the helper's RET inside sum ($8D53) and lands at the same "
                        "place with its second Step Out",
              o.err.empty() && landed && rr.PC == 0x8DD9 && rr.SP == 0xFF35 && fr.PC == 0x8D53 && second && fr2.PC == 0x8DD9 &&
                  fr2.SP == 0xFF35 && l.count_since(CMD_CONTINUE) >= 1 && l.count_since(CMD_CONTINUE) <= 3,
              o.err + " | " + why + " | remote PC " + std::to_string(rr.PC) + " SP " + std::to_string(rr.SP) + " ref PC " + std::to_string(fr.PC) +
                  " then " + std::to_string(fr2.PC) + " SP " + std::to_string(fr2.SP) + " | continues " +
                  std::to_string(l.count_since(CMD_CONTINUE)));
    }
    {   // RCS-26
        Rcv o("v2.4/sccz80-calleejp", 0x8CD6, false);
        std::string why;
        bool landed = false;
        if (o.err.empty()) {
            o.f->p.link->mark();
            landed = step_both(o.f->p, V_OUT, why);
        }
        const auto rr = o.err.empty() ? o.remote().registers() : Z80Registers{};
        const auto fr = o.err.empty() ? o.ref().registers() : Z80Registers{};
        check("RCS-26", "v2.4/sccz80-calleejp at $8CD6 (a callee that moved the return address): both land at $8C8A with the same SP",
              o.err.empty() && landed && rr.PC == 0x8C8A && fr.PC == 0x8C8A && rr.SP == fr.SP,
              o.err + " | " + why + " | remote PC " + std::to_string(rr.PC) + " ref PC " + std::to_string(fr.PC));
    }
    {   // RCS-32
        Rcv o("sdcc-cvars", 0x8C97, false);
        std::string why;
        bool landed = false;
        jnext::dbg::Subscription sub;
        sub.kind      = EventKind::Mem;
        sub.filter.lo = 0xFF3B;
        sub.filter.hi = 0xFF3C;
        sub.access    = Access::Read;
        sub.action    = jnext::dbg::Action::Stop;
        if (o.err.empty()) {
            (void)o.remote().subscribe(o.f->p.ra, sub);
            (void)o.ref().subscribe(o.f->p.rc, sub);
            o.f->p.tick();
            o.f->p.link->mark();
            landed = step_both(o.f->p, V_OUT, why);
        }
        const auto& l = *o.f->p.link;
        const auto rr = o.err.empty() ? o.remote().registers() : Z80Registers{};
        check("RCS-32", "with a user Read watch on the very slot ($FF3B-$FF3C): both stop after the RET at $8CE6 for the watch, and the step "
                        "borrowed it (no CMD 42 and no CMD 43 for the step)",
              o.err.empty() && landed && rr.PC == 0x8CE6 && o.remote().state().pause_reason.kind == o.ref().state().pause_reason.kind &&
                  l.count_since(CMD_ADD_WATCHPOINT) == 0 && l.count_since(CMD_REMOVE_WATCHPOINT) == 0,
              o.err + " | " + why + " | PC " + std::to_string(rr.PC) + " kind " + std::to_string(static_cast<int>(o.remote().state().pause_reason.kind)) +
                  "/" + std::to_string(static_cast<int>(o.ref().state().pause_reason.kind)));
    }
    {   // RCS-28
        // main: LD A,4 / CALL f / JR $ ; f: DEC A / JR Z,done / CALL f / NOP / done: RET (recursion four deep)
        StepPair sp({0x3E, 0x04, 0xCD, 0x07, 0x80, 0x18, 0xFE, 0x3D, 0x28, 0x04, 0xCD, 0x07, 0x80, 0x00, 0xC9});
        sp.go();
        std::string why;
        bool ok = goto_pc(sp.p, 0x8007, why);
        ok = ok && step_both(sp.p, V_INTO, why) && goto_pc(sp.p, 0x8007, why);   // the second activation's entry
        sp.p.link->mark();
        ok = ok && step_both(sp.p, V_OUT, why);
        const auto rr = sp.p.remote->registers();
        const auto fr = sp.p.ref.dbg->registers();
        check("RCS-28", "recursion: Step Out from the second activation of f lands on the NOP after the first one's CALL ($800D) with the local "
                        "SP; the deeper activations' returns to the same address are resumed, not stops",
              ok && rr.PC == 0x800D && fr.PC == 0x800D && rr.SP == fr.SP && sp.p.link->count_since(CMD_CONTINUE) >= 2,
              why + " | remote PC " + std::to_string(rr.PC) + " SP " + std::to_string(rr.SP) + " ref SP " + std::to_string(fr.SP) +
                  " | continues " + std::to_string(sp.p.link->count_since(CMD_CONTINUE)));
    }
    {   // RCS-30
        // LD HL,back / PUSH HL / JP sub (no CALL-shaped word): sub = NOP x3 / RET; back = JR $
        StepPair sp({0x21, 0x0C, 0x80, 0xE5, 0xC3, 0x08, 0x80, 0x00, 0x00, 0x00, 0x00, 0xC9, 0x18, 0xFE});
        sp.go();
        std::string why;
        bool ok = goto_pc(sp.p, 0x8008, why);
        sp.p.link->mark();
        ok = ok && step_both(sp.p, V_OUT, why);
        const auto rr = sp.p.remote->registers();
        const auto fr = sp.p.ref.dbg->registers();
        check("RCS-30", "a routine entered by LD HL,back / PUSH HL / JP (no CALL on the stack): Step Out is DeZog's loop and lands where the "
                        "local one does ($800C)",
              ok && rr.PC == 0x800C && fr.PC == 0x800C && rr.SP == fr.SP && sp.p.link->count_since(CMD_CONTINUE) >= 3,
              why + " | remote PC " + std::to_string(rr.PC) + " | continues " + std::to_string(sp.p.link->count_since(CMD_CONTINUE)));
    }
    {   // RCS-22
        Rcv o("v2.4/sccz80-intarg", 0x8B75, false);   // l_gintspsp's first instruction (the operand of the CALL at 8C72)
        std::string why;
        bool landed = false;
        if (o.err.empty()) {
            o.f->p.link->mark();
            landed = step_both(o.f->p, V_OUT, why);
        }
        const auto& l = *o.f->p.link;
        const auto rr = o.err.empty() ? o.remote().registers() : Z80Registers{};
        const auto fr = o.err.empty() ? o.ref().registers() : Z80Registers{};
        check("RCS-22", "v2.4/sccz80-intarg at l_gintspsp ($8B75), a helper that pops its return address and JP (HL)s to it: the step meets W "
                        "with SP == S and hands over to the loop; both land where accum returns ($8C8A) with the same SP, the loop having "
                        "entered the calls made after the routine let go of its frame",
              o.err.empty() && landed && rr.PC == 0x8C8A && fr.PC == 0x8C8A && rr.SP == fr.SP && l.count_since(CMD_CONTINUE) == 24,
              o.err + " | " + why + " | remote PC " + std::to_string(rr.PC) + " ref PC " + std::to_string(fr.PC) + " | continues " +
                  std::to_string(l.count_since(CMD_CONTINUE)));
    }
    {   // RCS-23
        Rcv o("v2.4/sccz80-longsw", 0x8BC5, false);   // l_case's first instruction (the CALL at 8CF8)
        std::string why;
        bool landed = false;
        if (o.err.empty()) {
            o.f->p.link->mark();
            landed = step_both(o.f->p, V_OUT, why);
        }
        const auto& l = *o.f->p.link;
        const auto rr = o.err.empty() ? o.remote().registers() : Z80Registers{};
        const auto fr = o.err.empty() ? o.ref().registers() : Z80Registers{};
        check("RCS-23", "v2.4/sccz80-longsw at l_case ($8BC5), which POPs its return address and JP (HL)s into the caller: the slot's read "
                        "watch fires, the step hands over and both land at $8D56 with the same SP, the loop "
                        "having entered the calls made once SP was above the armed SP, as the local predicate does",
              o.err.empty() && landed && rr.PC == 0x8D56 && fr.PC == 0x8D56 && rr.SP == fr.SP && l.count_since(CMD_CONTINUE) == 46 &&
                  l.count_since(CMD_REMOVE_WATCHPOINT) == 1,
              o.err + " | " + why + " | remote PC " + std::to_string(rr.PC) + " ref PC " + std::to_string(fr.PC) + " | continues " +
                  std::to_string(l.count_since(CMD_CONTINUE)) + " rm " + std::to_string(l.count_since(CMD_REMOVE_WATCHPOINT)));
    }
    {   // RCS-24
        Rcv o("v2.4/sccz80-longsw", 0x8BC5, false, {CMD_ADD_WATCHPOINT, CMD_REMOVE_WATCHPOINT});
        bool ok = o.err.empty();
        bool ref_ok = false, never_stops = false, user_pause = false;
        std::size_t after = 99;
        if (ok) {
            ok = o.remote().step_out(o.f->p.ra) == Result::Ok && o.ref().step_out(o.f->p.rc) == Result::Ok;
            ref_ok = settle_ref(o.f->p) && o.ref().registers().PC == 0x8D56;
            never_stops = !settle_remote(o.f->p, 400);   // divergence 5: nothing ends the step without a watch
            o.remote().pause(o.f->p.ra);
            for (int i = 0; i < 20 && !o.remote().state().paused; ++i) o.f->p.tick();
            user_pause = o.remote().state().paused && o.remote().state().pause_reason.kind == PauseReason::Kind::User;
            o.f->p.link->mark();
            for (int i = 0; i < 10; ++i) o.f->p.tick();
            after = o.f->p.link->count_since(CMD_CONTINUE);
        }
        check("RCS-24", "the same on a peer without commands 42 and 43 (divergence 5): the remote does not stop (the routine consumes its return "
                        "slot and never returns to it), pause() ends it with User and no CMD_CONTINUE follows; the local one lands at $8D56",
              o.err.empty() && ok && ref_ok && never_stops && user_pause && after == 0,
              o.err + " | ref " + std::to_string(ref_ok) + " never " + std::to_string(never_stops) + " pause " + std::to_string(user_pause) +
                  " after " + std::to_string(after));
    }
    {   // RCS-25
        Rcv o("v2.4/sccz80-longsw", 0x8B5C, false);   // l_long_sub's first instruction (the CALL at 8CDD)
        std::string why;
        bool landed = false;
        if (o.err.empty()) {
            o.f->p.link->mark();
            landed = step_both(o.f->p, V_OUT, why);
        }
        const auto& l = *o.f->p.link;
        const auto rr = o.err.empty() ? o.remote().registers() : Z80Registers{};
        const auto fr = o.err.empty() ? o.ref().registers() : Z80Registers{};
        check("RCS-25", "v2.4/sccz80-longsw at l_long_sub ($8B5C), a callee-pops helper that returns with SP above S+2: the step is handed "
                        "over because the watch on the slot fires first (the helper reads it) and both land at $8CE4 with the same SP",
              o.err.empty() && landed && rr.PC == 0x8CE4 && fr.PC == 0x8CE4 && rr.SP == fr.SP && l.count_since(CMD_CONTINUE) == 27,
              o.err + " | " + why + " | remote PC " + std::to_string(rr.PC) + " ref PC " + std::to_string(fr.PC) + " | continues " +
                  std::to_string(l.count_since(CMD_CONTINUE)));
    }
    {   // RCS-27
        Fx f("sdcc-banked-run", true, [](Emulator& e) {
            clear_ints(e);
            map_page20(e);
        });
        f.p.run_in_hook = true;
        std::string why;
        bool ok = step_both(f.p, V_RUNTO, why, 0xC000);
        f.p.link->mark();
        ok = ok && step_both(f.p, V_OUT, why);
        const auto rr = f.p.remote->registers();
        const auto fr = f.p.ref.dbg->registers();
        check("RCS-27", "master/sdcc-banked-run at $C000 (the banked routine, page 20 in slot 6): both land at $8083 (inside banked_call) with "
                        "the same SP, the remote with one CMD_CONTINUE",
              ok && rr.PC == 0x8083 && fr.PC == 0x8083 && rr.SP == fr.SP && f.p.link->count_since(CMD_CONTINUE) == 1,
              why + " | remote PC " + std::to_string(rr.PC) + " ref PC " + std::to_string(fr.PC) + " | continues " +
                  std::to_string(f.p.link->count_since(CMD_CONTINUE)));
    }
    {   // RCS-31
        Rcv o("sdcc-cvars", 0x8C97, false);
        std::string why;
        bool landed = false;
        int evr = 0, evf = 0;
        jnext::dbg::Subscription j, jf;
        j.kind = jf.kind = EventKind::Execute;
        j.filter.lo = j.filter.hi = jf.filter.lo = jf.filter.hi = 0x8C99;   // ADD HL,BC, the third instruction after the stop
        j.condition  = [&evr](const jnext::dbg::Event&, const Debugger&) { ++evr; return false; };
        jf.condition = [&evf](const jnext::dbg::Event&, const Debugger&) { ++evf; return false; };
        if (o.err.empty()) {
            (void)o.remote().subscribe(o.f->p.ra, j);
            (void)o.ref().subscribe(o.f->p.rc, jf);
            o.f->p.tick();
            o.f->p.link->mark();
            landed = step_both(o.f->p, V_OUT, why);
        }
        const auto& l = *o.f->p.link;
        const auto rr = o.err.empty() ? o.remote().registers() : Z80Registers{};
        check("RCS-31", "RCS-20 with a user Execute breakpoint inside sum whose condition is false: both land at $8CE6, the step's watch is "
                        "held to the end (one CMD 42 and one CMD 43 for the step) and the condition was evaluated the same number of times on both sides",
              o.err.empty() && landed && rr.PC == 0x8CE6 && l.count_since(CMD_ADD_WATCHPOINT) == 1 && l.count_since(CMD_REMOVE_WATCHPOINT) == 1 &&
                  evr == evf && evr >= 1,
              o.err + " | " + why + " | PC " + std::to_string(rr.PC) + " evals " + std::to_string(evr) + "/" + std::to_string(evf) + " add " +
                  std::to_string(l.count_since(CMD_ADD_WATCHPOINT)) + " rm " + std::to_string(l.count_since(CMD_REMOVE_WATCHPOINT)));
    }
    {   // RCS-35
        // LD HL,back / PUSH HL / JP sub (no CALL on the stack, so the loop runs); sub: CALL helper / RET; helper: NOP / RET; back: JR $
        StepPair sp({0x21, 0x0C, 0x80, 0xE5, 0xC3, 0x08, 0x80, 0x00, 0xCD, 0x10, 0x80, 0xC9, 0x18, 0xFE, 0x00, 0x00, 0x00, 0xC9});
        sp.go();
        std::string why;
        bool ok = goto_pc(sp.p, 0x8008, why);
        sp.p.link->mark();
        ok = ok && step_both(sp.p, V_OUT, why);
        const auto rr = sp.p.remote->registers();
        const auto fr = sp.p.ref.dbg->registers();
        check("RCS-35", "the Step Out loop with SP at the armed SP steps OVER a CALL (one CMD_CONTINUE for the CALL, one for the RET) and "
                        "both sides land at $800C with the same SP; a loop that entered the call would need five",
              ok && rr.PC == 0x800C && fr.PC == 0x800C && rr.SP == fr.SP && sp.p.link->count_since(CMD_CONTINUE) == 2,
              why + " | remote PC " + std::to_string(rr.PC) + " ref PC " + std::to_string(fr.PC) + " | continues " +
                  std::to_string(sp.p.link->count_since(CMD_CONTINUE)));
    }
    {   // RCS-34 (the dezogif_ng profile: a return address the stub cannot patch)
        Dz z;
        // page 91 (a page the stub reserves) in slot 3, holding `CALL $8010` at $6000, so the return address is $6003
        z.f.poke_page(91, 0x0000, 0xCD);
        z.f.poke_page(91, 0x0001, 0x10);
        z.f.poke_page(91, 0x0002, 0x80);
        z.tgt->set_mmu_slot(3, 91);
        z.f.poke(0xFF00, 0x03);
        z.f.poke(0xFF01, 0x60);
        z.tgt->set_register(RegId::SP, 0xFF00);
        z.tgt->set_register(RegId::PC, 0x8010);
        z.d->pump(PumpBudget{});
        z.link->mark();
        const Result r = z.d->step_out(z.a);
        const auto bp = z.link->last_payload(CMD_SET_BREAKPOINTS);
        bool patched_w = false;
        if (bp)
            for (size_t i = 0; i + 2 < bp->size(); i += 3) patched_w = patched_w || (static_cast<std::uint16_t>((*bp)[i] | ((*bp)[i + 1] << 8)) == 0x6003);
        z.d->pause(z.a);
        settle(z);
        check("RCS-34", "dezogif_ng: a return address in a page the stub reserves is not patched and Step Out is not refused: the loop takes "
                        "the step (a run is started, no breakpoint at the return address)",
              r == Result::Ok && !patched_w && z.link->count_since(CMD_CONTINUE) >= 1,
              std::to_string(static_cast<int>(r)) + " | continues " + std::to_string(z.link->count_since(CMD_CONTINUE)));
    }
    {   // RCV-14
        namespace fs = std::filesystem;
        const std::string dir = Fx::copy("sccz80-cvars", false);
        const std::string codebin = fixture_dir() + "sccz80-cvars/prog_CODE.bin";
        Bytes code;
        {
            FILE* fp = std::fopen(codebin.c_str(), "rb");
            if (fp) {
                std::uint8_t b[4096];
                size_t n;
                while ((n = std::fread(b, 1, sizeof b, fp)) > 0) code.insert(code.end(), b, b + n);
                std::fclose(fp);
            }
        }
        Dz z(code);
        const auto out = z.d->load_source_map(dir + "/prog.map", false, false, false);
        z.tgt->set_register(RegId::SP, 0xFF40);
        z.tgt->set_register(RegId::PC, 0x8D3E);
        z.d->pump(PumpBudget{});
        z.link->mark();
        const auto fr = z.d->c_frames();
        const auto l0 = fr.empty() ? Debugger::CLocalsResult{} : z.d->c_locals(0);
        const auto g = z.d->c_globals();
        const auto& l = *z.link;
        fs::remove_all(dir);
        check("RCV-14", "dezogif_ng peer: a C session (frames, locals, globals) sends no CMD 25, 26 or 28 and reads through CMD_READ_MEM",
              out.error.empty() && !fr.empty() && l0.ok && !g.empty() && l.count_since(CMD_READ_BANK_MEM) == 0 &&
                  l.count_since(CMD_WRITE_BANK_MEM) == 0 && l.count_since(CMD_READ_MEM_BLOCKS) == 0 && l.count_since(CMD_READ_MEM) >= 1,
              out.error + " | frames " + std::to_string(fr.size()) + " locals " + l0.why + " globals " + std::to_string(g.size()) +
                  " | 8:" + std::to_string(l.count_since(CMD_READ_MEM)));
    }
}


// ── RTPS: the probe's scenario `source` (R3.6): C values, the call stack and the steps of a z88dk program over the wire ──
//
// Oracle: test/fixtures/z88dk/src/vars.c (the first call of sum has t = 122, acc = 345, k = 'x'; main's big = 100000), the
// fixture map (CALL 8DD6 returns to 8DD9) and the REFERENCE machine's own local source step from the same stop.
static std::string rtps_pc(const std::string& out, const char* step) {
    const std::string key = std::string("RTP ") + step + " ok";
    const size_t at = out.find(key);
    if (at == std::string::npos) return {};
    const size_t pc = out.find("PC ", at);
    const size_t nl = out.find('\n', at);
    if (pc == std::string::npos || pc > nl) return {};
    return out.substr(pc + 3, 4);
}

static void rtps_rows() {
    namespace fs = std::filesystem;
    const auto prepare = [](ProbeRig& rig, const std::string& nex) {
        emulator_apply_load(rig.p.srv.emu, nex, false);
        emulator_apply_load(rig.p.ref.emu, nex, false);
        clear_ints(rig.p.srv.emu);
        clear_ints(rig.p.ref.emu);
        rig.p.ref.dbg->pause(rig.p.rc);
        rig.p.ref.dbg->pump(PumpBudget{});
        // the served machine waits at the NEX entry: a running one would pass the line before the probe's session pauses it
        const ClientId holder = rig.p.srv.dbg->attach(Pair::client_info("holder")).value;
        rig.p.srv.dbg->pause(holder);
        rig.p.srv.dbg->pump(PumpBudget{});
    };
    const auto args = [](const std::string& nex) {
        return std::vector<std::string>{"--scenario", "source", "--program", nex, "--timeout-ms", "300", "--stop-timeout-ms", "60000",
                                        "tcp:1.2.3.4:5"};
    };
    static const char* const NAMES[] = {"connect", "sidecars", "line-bp", "run-to-line", "call-stack", "c-frames",
                                        "c-locals", "c-global", "c-write", "step-out", "source-step", "disconnect"};
    {   // RTPS-01
        const std::string dir = Fx::copy("sccz80-cvars", true);
        const std::string nex = dir + "/prog.nex";
        ProbeRig rig;
        prepare(rig, nex);
        const RtpRun r = run_rtp(args(nex), rig.env());
        const auto ok = rtp_lines(r.out, "ok");
        std::vector<std::string> want(std::begin(NAMES), std::end(NAMES));
        // the reference machine's LOCAL source step over, from the same place (after the CALL at $8DD6)
        (void)rig.p.ref.dbg->load_program_sidecars(nex);
        rig.p.ref.dbg->run_to(rig.p.rc, 0x8DD9);
        const bool at = settle_ref(rig.p);
        const Result sr = rig.p.ref.dbg->source_step(rig.p.rc, Debugger::SourceStep::Over);
        char want_pc[8];
        std::snprintf(want_pc, sizeof want_pc, "%04X", rig.p.ref.dbg->registers().PC);
        std::error_code ec;
        fs::remove_all(dir, ec);
        check("RTPS-01", "scenario source against the honest served jnext: exit 0, the 12 steps in order, \"12 steps, 0 failed\", and the "
                         "source-step landing is the one the reference machine's local source step gives from the same place",
              !r.runaway && r.rc == 0 && ok == want && out_has(r.out, "remote_target_probe: scenario source: 12 steps, 0 failed") &&
                  at && sr == Result::Ok && rtps_pc(r.out, "source-step") == want_pc,
              flat(r.out) + " | ref lands " + want_pc + "");
    }
    {   // RTPS-02
        const std::string dir = Fx::copy("sccz80-cvars", true);
        const std::string nex = dir + "/prog.nex";
        ProbeRig rig;
        prepare(rig, nex);
        ProbeEnv e = rig.env();
        e.after_step = [&](const std::string& name) {
            if (name == "line-bp")   // g_int ($903E, -5) is changed on the served machine before it runs: sum's t is no longer 122
                rig.p.srv.emu.mmu().write(0x903E, 0x00);
        };
        const RtpRun r = run_rtp(args(nex), e);
        const auto failed = rtp_lines(r.out, "FAILED");
        const auto okl = rtp_lines(r.out, "ok");
        std::error_code ec;
        fs::remove_all(dir, ec);
        check("RTPS-02", "the served machine's g_int changed before the run (so t is not 122): c-locals is the first FAILED step, the exit is 1 and disconnect "
                         "still runs",
              !r.runaway && r.rc == 1 && failed.size() >= 1 && failed[0] == "c-locals" && !okl.empty() && okl.back() == "disconnect",
              flat(r.out));
    }
    {   // RTPS-03
        ProbeRig rig;
        const RtpRun a = run_rtp({"--scenario", "source", "tcp:1.2.3.4:5"}, rig.env());
        const RtpRun b = run_rtp({"--scenario", "source", "--program", "/nonexistent/prog.nex", "tcp:1.2.3.4:5"}, rig.env());
        check("RTPS-03", "scenario source without --program, or with a file that does not exist: exit 2 and no step is run (no connect)",
              !a.runaway && a.rc == 2 && !out_has(a.out, "RTP connect") && !b.runaway && b.rc == 2 && !out_has(b.out, "RTP connect"),
              flat(a.out) + " || " + flat(b.out));
    }
}


// ── RTP-DZS / RTP-WIRE: the probe's scenario `dezogif-source` and `--wire-log` over a FakeDezogif (GH #525, R4.6) ──
//
// ORACLE. The program is z88dk's master/sccz80-cvars: vars.c (the third call of sum has i = 2, t = 2 - 5 + 120 + 7 = 124), its map and NEX
// header (bank 2, entry PC 8000, SP FF58), and the REFERENCE machine's own LOCAL source steps from the same stop. The fake is the stub's
// wire behaviour (fake_dezogif.h); the knobs of this section (served ports, a corrupted page) are known-answer perturbations, off by default.
// The absorbed-pause and refresh times in the detail lines are wall times under the fake: figures, never asserted values.

struct DzsRig {
    FakeDezogif f;
    long        turns = 0;
    std::string dir, nex;

    explicit DzsRig(const std::function<void(FakeDezogif&)>& tweak = nullptr) {
        dir = Fx::copy("sccz80-cvars", true);
        nex = dir + "/prog.nex";
        clear_ints(f.emu());
        if (tweak) tweak(f);
    }
    ~DzsRig() {
        std::error_code ec;
        std::filesystem::remove_all(dir, ec);
    }
    ProbeEnv env() {
        ProbeEnv e;
        e.base.session_token = TOKEN;
        e.base.clock         = fake_now;
        e.wait_hook          = [this] {
            if (++turns > 400000) throw RunawayError{};
            f.service();
        };
        e.make_link = [this](const jnext::remote::LinkSpec&) {
            return std::unique_ptr<ClientLink>(new MemoryLink(f.lsn, LinkKind::Tcp));
        };
        return e;
    }
    std::vector<std::string> args() const {
        return {"--scenario", "dezogif-source", "--program", nex, "--timeout-ms", "300", "--stop-timeout-ms", "60000", "tcp:1.2.3.4:5"};
    }
};

/// What the reference machine's LOCAL facade does from the stop in sum on its third call (vars.c:41, PC 8D3E): Step Out by source line,
/// the Into steps until the first line of sum, then one instruction Step Into.
struct DzsRef {
    Machine                    m;
    ClientId                   c = 0;
    StopListener               l;
    bool                       ok = false;
    std::string                why;
    std::uint16_t              out = 0, refresh = 0;
    std::vector<std::uint16_t> into;
    int                        into_line = 0;

    bool settle() {
        for (int i = 0; i < 3000; ++i) {
            if (m.dbg->state().paused) return true;
            m.emu.run_frame();
            m.dbg->pump(PumpBudget{});
        }
        return m.dbg->state().paused;
    }
    bool stop_at_third_call() {
        for (int k = 0; k < 3; ++k) {
            if (m.dbg->run_to(c, 0x8D3E) != Result::Ok || !settle()) return false;
        }
        return m.dbg->registers().PC == 0x8D3E && m.dbg->read_c_value(0, "t").value == "124";
    }
    explicit DzsRef(const std::string& nex) {
        m.init(MachineType::ZXN_ISSUE2, prog_loop(0x9000));
        emulator_apply_load(m.emu, nex, false);
        clear_ints(m.emu);
        c = m.dbg->attach(Pair::client_info("dzs-ref")).value;
        m.dbg->set_listener(c, &l);
        m.dbg->pause(c);
        m.dbg->pump(PumpBudget{});
        (void)m.dbg->load_program_sidecars(nex);
        if (!stop_at_third_call()) {
            why = "the reference did not stop in sum on its third call";
            return;
        }
        if (m.dbg->source_step(c, Debugger::SourceStep::Out) != Result::Ok || !settle()) {
            why = "the reference Step Out failed";
            return;
        }
        out = m.dbg->registers().PC;
        for (int i = 0; i < 12; ++i) {
            if (m.dbg->source_step(c, Debugger::SourceStep::Into) != Result::Ok || !settle()) {
                why = "the reference Step Into failed";
                return;
            }
            const std::uint16_t pc = m.dbg->registers().PC;
            into.push_back(pc);
            const auto* loc = m.dbg->source_location(pc);
            if (pc >= 0x8CB9 && pc < 0x8D54 && loc) {   // inside sum
                into_line = loc->line;
                break;
            }
        }
        if (into_line == 0) {
            why = "the reference never entered sum";
            return;
        }
        if (m.dbg->step_into(c) != Result::Ok || !settle()) {
            why = "the reference Step Into (instruction) failed";
            return;
        }
        refresh = m.dbg->registers().PC;
        ok      = true;
    }
};

static std::string dzs_detail(const std::string& out, const char* step) {
    const std::string key = std::string("RTP ") + step + " ok";
    const std::size_t at  = out.find(key);
    if (at == std::string::npos) return {};
    const std::size_t nl = out.find('\n', at);
    return out.substr(at, nl == std::string::npos ? std::string::npos : nl - at);
}

static std::string hex4(unsigned v) {
    char b[8];
    std::snprintf(b, sizeof b, "%04X", v);
    return b;
}

static void probe_dzs_rows() {
    static const char* const NAMES[] = {"connect", "no-debuggee", "upload-program", "sidecars", "line-bp", "run-to-line", "call-stack",
                                        "c-frames", "c-locals", "c-global", "c-write", "step-out", "source-step", "condition",
                                        "source-out", "source-into", "refresh", "register-write", "ports-sprites", "disconnect"};
    const std::vector<std::string> want(std::begin(NAMES), std::end(NAMES));
    {   // RTP-DZS-01
        // the select latch starts on NR 0x01 (whose value is not NR 0x0F's): a port read that did not follow the select reads another register
        DzsRig rig([](FakeDezogif& f) { f.serve_ports = true; f.emu().nextreg().select(0x01); });
        ProbeEnv env = rig.env();
        std::size_t cmds_into = 0, cmds_refresh = 0;
        std::uint16_t de2_before = 0, de2_end = 0;
        int selected_end = -1;
        env.after_step = [&](const std::string& name) {
            if (name == "source-into") cmds_into = rig.f.cmds.size();
            if (name == "refresh") {
                cmds_refresh = rig.f.cmds.size();
                de2_before   = rig.f.emu().cpu().get_registers().DE2;
            }
            if (name == "ports-sprites") {
                de2_end      = rig.f.emu().cpu().get_registers().DE2;
                selected_end = rig.f.emu().nextreg().selected();
            }
        };
        const RtpRun r = run_rtp(rig.args(), env);
        const auto ok  = rtp_lines(r.out, "ok");
        DzsRef ref(rig.nex);
        bool running_only_pause = true;
        for (std::size_t i = 0; i < rig.f.ids.size(); ++i)
            if (rig.f.while_running[i] && rig.f.ids[i] != CMD_PAUSE) running_only_pause = false;
        std::set<int> nrs;   // the NextREG numbers asked for during refresh
        for (std::size_t i = cmds_into; i < cmds_refresh && i < rig.f.cmds.size(); ++i)
            if (rig.f.cmds[i].id == CMD_GET_TBBLUE_REG && !rig.f.cmds[i].payload.empty()) nrs.insert(rig.f.cmds[i].payload[0]);
        std::string into_want = "PC ";
        for (std::size_t i = 0; i < ref.into.size(); ++i) into_want += (i ? " -> " : "") + hex4(ref.into[i]);
        const std::string d_out = dzs_detail(r.out, "source-out"), d_into = dzs_detail(r.out, "source-into"), d_ref = dzs_detail(r.out, "refresh");
        check("RTP-DZS-01", "scenario dezogif-source against the honest fake stub: exit 0, the 20 steps in order, \"20 steps, 0 failed\"; the landings of "
                            "source-out, source-into and refresh are those of the reference machine's LOCAL source steps from the same stop; the stub was "
                            "never reset and received only CMD_PAUSE while the program ran; refresh asked for all 256 NextREGs; the whole of bank 2 (16384 bytes) was read back; the select latch is on NR 0x0F; DE' is as it was after "
                            "register-write",
              ref.ok && !r.runaway && r.rc == 0 && ok == want && out_has(r.out, "scenario dezogif-source: 20 steps, 0 failed") &&
                  rtp_lines(r.out, "FAILED").empty() && rig.f.resets == 0 && running_only_pause &&
                  out_has(d_out, "PC " + hex4(ref.out)) && out_has(d_into, into_want) && out_has(d_ref, "PC " + hex4(ref.refresh)) && out_has(d_ref, "NextREG panel (256) ") &&
                  nrs.size() == 256 && de2_before == de2_end && selected_end == 0x0F &&
                  out_has(r.out, "16384 bytes of 1 bank(s) read back equal"),
              std::string(r.runaway ? "RUNAWAY " : "") + ref.why + " | ref out " + hex4(ref.out) + " into " + into_want + " refresh " + hex4(ref.refresh) +
                  " | nrs " + std::to_string(nrs.size()) + " sel " + std::to_string(selected_end) + " de2 " + hex4(de2_before) + "/" + hex4(de2_end) + " | " + flat(r.out));
    }
    {   // RTP-DZS-02
        DzsRig rig([](FakeDezogif& f) { f.serve_ports = true; });
        ProbeEnv env = rig.env();
        env.after_step = [&](const std::string& name) {
            if (name == "upload-program") rig.f.poke(0x903E, 0x00);   // g_int (-5) changed on the stub: sum's t is no longer 122
        };
        const RtpRun r = run_rtp(rig.args(), env);
        const auto failed = rtp_lines(r.out, "FAILED");
        const auto okl    = rtp_lines(r.out, "ok");
        check("RTP-DZS-02", "the stub's g_int changed after the upload (so t is not 122): c-locals is the first FAILED step, the exit is 1 and disconnect still runs",
              !r.runaway && r.rc == 1 && !failed.empty() && failed[0] == "c-locals" && !okl.empty() && okl.back() == "disconnect", flat(r.out));
    }
    {   // RTP-DZS-03
        DzsRig rig([](FakeDezogif& f) {
            f.serve_ports  = true;
            f.corrupt_page = 4;   // bank 2's first page: 0x8000-0x9FFF; its byte at offset 0x10 (0x8010) is inverted after it is written
        });
        const RtpRun r = run_rtp(rig.args(), rig.env());
        const auto failed = rtp_lines(r.out, "FAILED");
        check("RTP-DZS-03", "a stub that stores a different byte than it was sent (bank 2 page 4, 0x8010): upload-program FAILED naming that address, exit 1, "
                            "no step after it but disconnect",
              !r.runaway && r.rc == 1 && failed == std::vector<std::string>{"upload-program"} && out_has(r.out, "read back differs at 8010") &&
                  out_has(r.out, "RTP disconnect ok") && !out_has(r.out, "RTP sidecars"),
              flat(r.out));
    }
    {   // RTP-DZS-04
        DzsRig rig;
        const RtpRun a = run_rtp({"--scenario", "dezogif-source", "tcp:1.2.3.4:5"}, rig.env());
        const RtpRun b = run_rtp({"--scenario", "dezogif-source", "--program", "/nonexistent/prog.nex", "tcp:1.2.3.4:5"}, rig.env());
        check("RTP-DZS-04", "scenario dezogif-source without --program, or with a file that does not exist: exit 2 and no step is run (no connect)",
              !a.runaway && a.rc == 2 && !out_has(a.out, "RTP connect") && !b.runaway && b.rc == 2 && !out_has(b.out, "RTP connect"),
              flat(a.out) + " || " + flat(b.out));
    }
    {   // RTP-DZS-05
        DzsRig rig;   // serve_ports off: the fake answers CMD_READ_PORT with 0xFF whatever the port, as it did before this knob existed
        const RtpRun r = run_rtp(rig.args(), rig.env());
        const auto failed = rtp_lines(r.out, "FAILED");
        check("RTP-DZS-05", "a stub whose CMD_READ_PORT answers FF whatever was selected: ports-sprites FAILED naming both values (the port's and "
                            "CMD_GET_TBBLUE_REG's), exit 1, disconnect runs",
              !r.runaway && r.rc == 1 && failed == std::vector<std::string>{"ports-sprites"} && out_has(r.out, "reads FF, CMD_GET_TBBLUE_REG reads") &&
                  out_has(r.out, "RTP disconnect ok"),
              flat(r.out));
    }
    {   // RTP-DZS-06
        DzsRig rig([](FakeDezogif& f) { f.serve_ports = true; f.nr0_counts = true; });   // two reads of NR 0x00 never agree
        const RtpRun r = run_rtp(rig.args(), rig.env());
        const auto failed = rtp_lines(r.out, "FAILED");
        check("RTP-DZS-06", "a stub whose NR 0x00 answers a different byte every time: refresh FAILED naming the facade's and the raw value, exit 1, disconnect runs",
              !r.runaway && r.rc == 1 && failed == std::vector<std::string>{"refresh"} && out_has(r.out, "NR 0x00 through the facade") &&
                  out_has(r.out, "RTP disconnect ok"),
              flat(r.out));
    }
    {   // RTP-WIRE-01
        DzProbeRig rig;
        const std::string log = rig.dir + "/wire.log";
        std::vector<std::string> a = rig.args();
        a.insert(a.begin(), {"--wire-log", log});
        const RtpRun r = run_rtp(a, rig.env());
        std::vector<std::string> lines;
        {
            std::ifstream in(log);
            for (std::string l; std::getline(in, l);) lines.push_back(l);
        }
        std::vector<int> tx_ids;
        int rx = 0, wide = 0, bad = 0;
        for (const std::string& l : lines) {
            std::istringstream is(l);
            std::string t, dir;
            std::size_t n = 0;
            is >> t >> dir >> n;
            std::vector<std::string> bytes;
            for (std::string b; is >> b;) bytes.push_back(b);
            if (bytes.size() > 6) ++wide;
            if (dir == "TX" && bytes.size() == 6) tx_ids.push_back(static_cast<int>(std::strtol(bytes[5].c_str(), nullptr, 16)));
            else if (dir == "RX") ++rx;
            else ++bad;
        }
        bool ids_match = tx_ids.size() >= rig.f.ids.size() && tx_ids.size() <= rig.f.ids.size() + 2;
        for (std::size_t i = 0; ids_match && i < rig.f.ids.size(); ++i) ids_match = tx_ids[i] == rig.f.ids[i];
        // a second run without the option writes no file
        DzProbeRig rig2;
        const RtpRun r2 = run_rtp(rig2.args(), rig2.env());
        const std::string edit = [&] {
            const std::size_t at = r.out.find("RTP edit-while-running ok");
            return at == std::string::npos ? std::string() : r.out.substr(at, r.out.find('\n', at) - at);
        }();
        std::error_code ec;
        check("RTP-WIRE-01", "--scenario dezogif --wire-log FILE against the fake: exit 0; one TX line per command the stub received, their id bytes in the stub's "
                             "order; RX lines; no line shows more than 6 bytes; the edit-while-running line reports the absorbed pause time; "
                             "without the option no file is written",
              !r.runaway && r.rc == 0 && ids_match && rx > 0 && wide == 0 && bad == 0 && out_has(edit, ", absorbed pause ") && out_has(edit, " ms") &&
                  r2.rc == 0 && !std::filesystem::exists(rig2.dir + "/wire.log", ec),
              "rc " + std::to_string(r.rc) + " tx " + std::to_string(tx_ids.size()) + " ids " + std::to_string(rig.f.ids.size()) + " rx " + std::to_string(rx) +
                  " wide " + std::to_string(wide) + " bad " + std::to_string(bad) + " | " + edit);
    }
}

// ── RCS-OUT / RCS-DZ-COST / RTP-WIRE-02 (GH #525): what a dezogif_ng stop reads for the stack walk ──
//
// ORACLE. walk_stack() run directly over the fake's own memory (a pure call: the same bytes, no target in between), the Z80
// encodings (CD = CALL nn) and the wire (the fake's received commands). On the real Next a reply of up to 240
// bytes is one chunk (about 17 ms) and a 256-byte line waits about 49 ms more for its last 16 bytes, so the rows count the bytes
// and the line reads a stop asks for.
struct DzStack {
    Dz z;
    DzStack() : z(prog_probe_bytes(), false) {
        // bank 2's other bytes: nex_writer's counting pattern (the probe's NEX), under the program, its counters and the stack top
        for (std::uint32_t a = 0x8100; a < 0xC000; ++a) z.f.poke(static_cast<std::uint16_t>(a), nexw::bank_byte(2, a - 0x8000));
        z.f.poke(0x9010, 0); z.f.poke(0x9011, 0); z.f.poke(0x9012, 0);   // no CALL where the candidate below points
        z.f.poke(0xA002, 0x13); z.f.poke(0xA003, 0x90);                   // a word 0x9013 at SP+4: its caller would be 0x9010
        z.tgt->set_register(RegId::SP, 0xA000);
        z.tgt->set_register(RegId::PC, 0x8000);
        const std::uint8_t pg[8] = {0xFF, 0xFF, 10, 11, 4, 5, 0, 1};
        for (int s = 1; s < 8; ++s) z.tgt->set_mmu_slot(s, pg[s]);
    }
    bool stop_at_8011() {
        z.d->run_to(z.a, 0x8011);
        for (int i = 0; i < 4000; ++i) {
            z.pump();
            if (z.d->state().paused) return true;
        }
        return false;
    }
    /// The pure walk over the fake's memory at the stop.
    std::vector<CallFrame> pure() {
        jnext::dbg::StackWalkInput in;
        const Z80Registers r = z.d->registers();
        in.sp = r.SP;
        in.pc = r.PC;
        in.read = [this](std::uint16_t a, std::uint8_t* v) { *v = z.f.peek(a); return true; };
        in.in_rom = [](std::uint16_t a) { return a < 0x4000; };
        return jnext::dbg::walk_stack(in);
    }
    /// The CMD_READ_MEM lengths sent since the link's mark.
    std::string big_reads() const {
        std::string r;
        for (std::size_t i = z.link->mark_at; i < z.link->frames.size(); ++i) {
            const auto& f = z.link->frames[i];
            if (f.first == CMD_READ_MEM && f.second.size() >= 5 && (f.second[3] | (f.second[4] << 8)) >= 256)
                r += hex4(static_cast<unsigned>(f.second[1] | (f.second[2] << 8))) + "+" + std::to_string(f.second[3] | (f.second[4] << 8)) + " ";
        }
        return r;
    }
    std::vector<std::size_t> read_lengths() const {
        std::vector<std::size_t> v;
        for (std::size_t i = z.link->mark_at; i < z.link->frames.size(); ++i)
            if (z.link->frames[i].first == CMD_READ_MEM && z.link->frames[i].second.size() >= 5)
                v.push_back(static_cast<std::size_t>(z.link->frames[i].second[3] | (z.link->frames[i].second[4] << 8)));
        return v;
    }
};

static bool same_frames(const std::vector<CallFrame>& a, const std::vector<CallFrame>& b) {
    if (a.size() != b.size()) return false;
    for (std::size_t i = 0; i < a.size(); ++i)
        if (a[i].caller_pc != b[i].caller_pc || a[i].target_pc != b[i].target_pc || a[i].sp_at_call != b[i].sp_at_call) return false;
    return true;
}
static bool has_caller(const std::vector<CallFrame>& f, std::uint16_t pc) {
    for (const auto& x : f)
        if (x.caller_pc == pc) return true;
    return false;
}
static std::string frames_str(const std::vector<CallFrame>& f) {
    std::string s;
    for (const auto& x : f) s += hex4(x.caller_pc) + ">" + hex4(x.target_pc) + "@" + hex4(x.sp_at_call) + " ";
    return s;
}

/// A link that hands the client at most `cap` bytes per read (a reply split across reads).
struct SplitLink final : ClientLink {
    std::unique_ptr<ClientLink> in;
    std::size_t                 cap;
    SplitLink(std::unique_ptr<ClientLink> l, std::size_t c) : in(std::move(l)), cap(c) {}
    bool open() override { return in->open(); }
    void poll(int w) override { in->poll(w); }
    jnext::remote::LinkState state() const override { return in->state(); }
    std::size_t read(std::uint8_t* b, std::size_t c) override { return in->read(b, std::min(c, cap)); }
    bool write(const std::uint8_t* p, std::size_t n) override { return in->write(p, n); }
    void close() override { in->close(); }
    LinkKind kind() const override { return in->kind(); }
    std::string describe() const override { return in->describe(); }
    const std::string& last_error() const override { return in->last_error(); }
};

static void dzstack_rows() {
    {   // RCS-OUT-01
        DzStack s;
        const bool stopped = s.stop_at_8011();
        const Z80Registers r0 = s.z.d->registers();
        s.z.link->mark();
        const Result res = s.z.d->step_out(s.z.a);
        // ids sent from the step_out call to its first CMD_SET_BREAKPOINTS
        int reads_before = 0;
        bool saw_bp = false;
        for (std::size_t i = s.z.link->mark_at; i < s.z.link->frames.size() && !saw_bp; ++i) {
            if (s.z.link->frames[i].first == CMD_SET_BREAKPOINTS) saw_bp = true;
            else if (s.z.link->frames[i].first == CMD_READ_MEM) ++reads_before;
        }
        bool landed = false;
        for (int i = 0; i < 4000 && !landed; ++i) {
            s.z.pump();
            landed = s.z.d->state().paused;
        }
        const Z80Registers r1 = s.z.d->registers();
        check("RCS-OUT-01", "dezogif_ng: Step Out from 8011 (SP 9FFE, return 8008) over counting-pattern memory sends no CMD_READ_MEM between the verb and "
                            "its CMD_SET_BREAKPOINTS, and lands at 8008 with SP A000",
              stopped && r0.PC == 0x8011 && r0.SP == 0x9FFE && res == Result::Ok && saw_bp && reads_before == 0 && landed && r1.PC == 0x8008 && r1.SP == 0xA000,
              "stopped " + std::to_string(stopped) + " pc " + hex4(r0.PC) + " sp " + hex4(r0.SP) + " res " + std::to_string(static_cast<int>(res)) + " bp " +
                  std::to_string(saw_bp) + " reads " + std::to_string(reads_before) + " landed " + hex4(r1.PC) + "/" + hex4(r1.SP));
    }
    {   // RCS-DZ-COST-01
        DzStack s;
        const bool stopped = s.stop_at_8011();
        std::uint8_t pb[2];
        (void)s.z.d->registers();
        (void)s.z.d->peek(MemSpace::cpu(), 0x8011, 1, pb);   // the stop's own prime (PC and SP lines) is not the walk's
        (void)s.z.d->peek(MemSpace::cpu(), 0x9FFE, 2, pb);
        s.z.link->mark();
        const auto cs   = s.z.d->call_stack();
        const auto want = s.pure();
        const auto lens = s.read_lengths();
        std::size_t total = 0, lines = 0, longest_spot = 0;
        std::string bigs;
        for (std::size_t n : lens) {
            if (n >= 256) bigs += std::to_string(n) + " ";
            total += n;
            if (n >= 256) ++lines;
            else longest_spot = std::max(longest_spot, n);
        }
        check("RCS-DZ-COST-01", "dezogif_ng: the Call Stack at the probe's stop equals the pure walk over the fake's memory; no 256-byte line is read; "
                                "every read is a run of at most 240 bytes (one stub chunk), and the bytes read are far below the 97 lines it used to cost",
              stopped && same_frames(cs, want) && !cs.empty() && lines == 0 && longest_spot <= 240 && total < 97 * 256 / 2,
              "frames " + frames_str(cs) + "| pure " + frames_str(want) + "| reads " + std::to_string(lens.size()) + " lines " + std::to_string(lines) +
                  " total " + std::to_string(total) + " longest spot " + std::to_string(longest_spot) + " big reads: " + s.big_reads());
    }
    {   // RCS-DZ-COST-02
        DzStack s;
        // page 4 (0x8000-0x9FFF) is also mapped at slot 6 (0xC000): a second candidate word 0xD013 under SP+6 points at the alias of 0x9010
        s.z.tgt->set_mmu_slot(6, 4);
        s.z.f.poke(0xA004, 0x13); s.z.f.poke(0xA005, 0xD0);
        const bool stopped = s.stop_at_8011();
        const auto first = s.z.d->call_stack();
        const std::uint8_t call[3] = {0xCD, 0x20, 0x80};   // CALL 0x8020 at 0x9010, under the candidate word 0x9013 the walk already read
        const auto w = s.z.d->poke(s.z.a, MemSpace::cpu(), 0x9010, 3, call);
        std::uint8_t pb[2];
        (void)s.z.d->registers();
        (void)s.z.d->peek(MemSpace::cpu(), 0x8011, 1, pb);   // the write dropped the cache: the stop's own prime is not the walk's
        (void)s.z.d->peek(MemSpace::cpu(), 0x9FFE, 2, pb);
        s.z.link->mark();
        const auto second = s.z.d->call_stack();
        const auto want   = s.pure();
        std::size_t line_reads = 0;
        for (std::size_t n : s.read_lengths()) line_reads += n >= 256 ? 1 : 0;
        check("RCS-DZ-COST-02", "dezogif_ng: a byte written through the facade under a candidate the first walk read as a spot is read afresh: the second walk "
                                "shows the new CALL 9010->8020 @A002 AND its alias in slot 6 (D010->8020 @A004: a write through one slot moves the bytes of the other, which a spot there must not hide), equal to the pure walk over the fake's memory, and no 256-byte line is read to get their operand bytes",
              stopped && !first.empty() && w.status == Result::Ok && second.size() == first.size() + 2 && same_frames(second, want) &&
                  has_caller(second, 0xD010) && has_caller(second, 0x9010) && !has_caller(first, 0xD010) && !has_caller(first, 0x9010) && line_reads == 0,
              "first " + frames_str(first) + "| second " + frames_str(second) + "| pure " + frames_str(want));
    }
    {   // RCS-DZ-COST-03
        DzStack s;
        const bool stopped = s.stop_at_8011();
        const auto first = s.z.d->call_stack();
        // memory under the cached candidate changes behind the facade's back (the program would have written it), then the program runs on
        // and is stopped by Pause: a stop with no patch to restore, so nothing but the resume itself can have dropped the spots
        s.z.f.poke(0x9010, 0xCD); s.z.f.poke(0x9011, 0x20); s.z.f.poke(0x9012, 0x80);
        s.z.d->run(s.z.a);
        for (int i = 0; i < 6; ++i) s.z.pump();
        const bool running = !s.z.d->state().paused;
        s.z.d->pause(s.z.a);
        bool again = false;
        for (int i = 0; i < 4000 && !again; ++i) {
            s.z.pump();
            again = s.z.d->state().paused;
        }
        const auto second = s.z.d->call_stack();
        const auto want   = s.pure();
        bool has9010 = false;
        for (const auto& f : second) has9010 = has9010 || f.caller_pc == 0x9010;
        check("RCS-DZ-COST-03", "dezogif_ng: memory under a spot-cached candidate changes between two stops (the second made by Pause); the next stop's Call Stack shows "
                                "the new CALL 9010->8020 (the resume dropped the spots), equal to the pure walk",
              stopped && first.size() == 1 && running && again && has9010 && same_frames(second, want),
              "first " + frames_str(first) + "| second " + frames_str(second) + "| pure " + frames_str(want) + " running " + std::to_string(running));
    }
}

static void dzspot_row() {
    // RCS-DZ-COST-04: how prefetch_cpu coalesces on dezogif_ng. Oracle: the design rule (kSpotGap 160, one run at most 240 bytes) read off the
    // CMD_READ_MEM commands the stub receives; the addresses are in lines nothing has cached.
    DzStack s;
    const bool stopped = s.stop_at_8011();
    std::uint8_t pb[2];
    (void)s.z.d->registers();
    (void)s.z.d->peek(MemSpace::cpu(), 0x8011, 1, pb);
    (void)s.z.d->peek(MemSpace::cpu(), 0x9FFE, 2, pb);
    auto reads = [&](const std::vector<std::pair<std::uint16_t, std::uint16_t>>& ranges) {
        s.z.link->mark();
        s.z.tgt->prefetch_cpu(ranges);
        return s.read_lengths();
    };
    const auto near_ranges = reads({{0xB000, 3}, {0xB064, 3}});                           // 97 bytes apart: one read of 103
    const auto far_ranges  = reads({{0xB100, 3}, {0xB1C8, 3}});                           // 197 bytes apart: two reads of 3
    const auto over        = reads({{0xB200, 3}, {0xB250, 3}, {0xB2A0, 3}, {0xB2F0, 3}});  // the fourth would make the run 243: a new run
    const auto big         = reads({{0xB400, 500}});                                      // one range of 500: pieces of 240, 240 and 20
    const auto again       = reads({{0xB000, 3}, {0xB064, 3}});                           // already held: nothing is read
    auto str = [](const std::vector<std::size_t>& v) { std::string r; for (std::size_t n : v) r += std::to_string(n) + " "; return r; };
    check("RCS-DZ-COST-04", "dezogif_ng prefetch_cpu: two ranges 97 bytes apart are one read of 103 bytes, two 197 bytes apart are two reads of 3, a run that "
                            "would pass 240 bytes starts a new one (163 and 3), one range of 500 is read in pieces of 240, 240 and 20, and what is held is not read again",
          stopped && near_ranges == std::vector<std::size_t>{103} && far_ranges == std::vector<std::size_t>{3, 3} &&
              over == std::vector<std::size_t>{163, 3} && big == std::vector<std::size_t>{240, 240, 20} && again.empty(),
          "near " + str(near_ranges) + "| far " + str(far_ranges) + "| over " + str(over) + "| big " + str(big) + "| again " + str(again));
}

static void dzcmd_rows() {
    {   // RCS-DZ-DET-01
        DzStack s;
        const bool stopped = s.stop_at_8011();
        const std::size_t n0 = s.z.f.ids.size();   // what the STUB receives (the counting link dies with the target)
        const Result d = s.z.d->detach(s.z.a);
        s.z.d.reset();
        s.z.tgt.reset();
        s.z.f.service();
        const std::vector<int> ids(s.z.f.ids.begin() + static_cast<long>(n0), s.z.f.ids.end());
        check("RCS-DZ-DET-01", "dezogif_ng: disconnecting from a program stopped by the user sends CMD_CLOSE and nothing else (no CMD_CONTINUE, no CMD_PAUSE, no register read): "
                               "the program is left where it stopped, not run for a moment",
              stopped && d == Result::Ok && ids == std::vector<int>{CMD_CLOSE} && s.z.f.resets == 0,
              "ids " + ids_str(ids));
    }
    {   // RCS-DZ-UPL-01
        Dz z(Bytes{}, false);
        const std::string dir = (std::filesystem::temp_directory_path() / ("jnext_dzupl_" + std::to_string(::getpid()))).string();
        std::filesystem::create_directories(dir);
        nexw::Spec spec;
        spec.version = "V1.2";
        spec.banks   = {2};
        spec.pc      = 0x8000;
        spec.sp      = 0xA000;
        const std::string path = dir + "/u.nex";
        const bool wrote = nexw::write(path, spec);
        z.link->mark();
        const UploadOutcome o = upload_program(*z.d, *z.tgt, path);
        int sets = 0, slots = 0, gets = 0, clients_last = -1;
        for (std::size_t i = z.link->mark_at; i < z.link->frames.size(); ++i) {
            const int id = z.link->frames[i].first;
            if (id == CMD_SET_REGISTER) { ++sets; clients_last = z.link->frames[i].second.empty() ? -1 : z.link->frames[i].second[0]; }
            if (id == CMD_SET_SLOT) ++slots;
            if (id == CMD_GET_REGISTERS) ++gets;
        }
        const Z80Registers r = z.d->registers();
        const auto sl = z.d->mmu_slots();
        std::error_code ec;
        std::filesystem::remove_all(dir, ec);
        check("RCS-DZ-UPL-01", "dezogif_ng: an upload sends its 14 CMD_SET_REGISTER and 7 CMD_SET_SLOT without a CMD_GET_REGISTERS after each (at most 3 reads in all), "
                               "the entry PC set last, and the target then shows the entry registers and the NEX's slots",
              wrote && o.ok && sets == 14 && slots == 7 && gets <= 3 && clients_last == 0 && r.PC == 0x8000 && r.SP == 0xA000 &&
                  sl[4].nr_page == 4 && sl[5].nr_page == 5,
              o.error + " sets " + std::to_string(sets) + " slots " + std::to_string(slots) + " gets " + std::to_string(gets) + " last " + std::to_string(clients_last) +
                  " pc " + hex4(r.PC) + " sp " + hex4(r.SP));
    }
}

static void wire02_row() {
    // The honest scenario over a link that delivers 7 bytes at a time: every reply is split into a header chunk and continuations.
    DzProbeRig rig;
    const std::string log = rig.dir + "/wire2.log";
    std::vector<std::string> a = rig.args();
    a.insert(a.begin(), {"--wire-log", log});
    ProbeEnv env = rig.env();
    env.make_link = [&rig](const jnext::remote::LinkSpec&) {
        return std::unique_ptr<ClientLink>(new SplitLink(std::unique_ptr<ClientLink>(new MemoryLink(rig.f.lsn, LinkKind::Tcp)), 7));
    };
    const RtpRun r = run_rtp(a, env);
    int shown = 0, bare = 0, wide = 0, leaks = 0;
    {
        std::ifstream in(log);
        for (std::string l; std::getline(in, l);) {
            std::istringstream is(l);
            std::string t, dir;
            std::size_t n = 0;
            is >> t >> dir >> n;
            std::vector<int> bytes;
            for (std::string b; is >> b;) bytes.push_back(static_cast<int>(std::strtol(b.c_str(), nullptr, 16)));
            if (dir == "RX") {
                if (bytes.size() > 5) ++wide;
                if (!bytes.empty() && (bytes.size() != 5 || bytes[2] != 0 || bytes[3] != 0)) ++leaks;
                (bytes.empty() ? bare : shown)++;
            }
        }
    }
    // every frame the stub sent has at most one line with bytes (the chunk that starts it, 5 header bytes: length, seq); the continuations
    // and a frame that starts inside a chunk carry none, so no payload byte is shown (the two high bytes of a header's length are zero,
    // which the counting-pattern payload bytes are not)
    const int frames = static_cast<int>(rig.f.sent.size());
    check("RTP-WIRE-02", "--wire-log over a link that delivers 7 bytes a read: a frame's header is shown only on the chunk that starts it (never more lines with bytes than frames), continuation chunks show no "
                         "bytes (none of their payload), no RX line shows more than its 5 header bytes",
          !r.runaway && r.rc == 0 && wide == 0 && leaks == 0 && bare > shown && shown <= frames && shown >= frames / 2,
          "rc " + std::to_string(r.rc) + " shown " + std::to_string(shown) + " bare " + std::to_string(bare) + " frames " + std::to_string(frames) + " wide " +
              std::to_string(wide) + " leaks " + std::to_string(leaks));
}

int main() {
    std::printf("remote_target_test - a Debugger over a remote jnext (GH #515)\n");
    ins_rows_a();
    ins_rows_b();
    run_rows_a();
    run_rows_b();
    run_rows_c();
    run_rows_d();
    wp_rows();
    rsrc_rows_a();
    rsrc_rows_b();
    rsrc_rows_c();
    step_rows();
    rcv_rows();
    dzg_rows();
    smb_rows();
    a2_rows();
    smb_b_rows();
    upl_plan_rows();
    upl_wire_rows();
    upl_parity_rows();
    upl_review_rows();
    upl_dz_rows();
    rsstep_rows();
    rcs_rows();
    dzsrc_rows();
    dzr_rows();
    rsdz_rows();
    probe_rows();
    probe_dzg_rows();
    rcso_rows();
    rtps_rows();
    probe_dzs_rows();
    dzstack_rows();
    dzspot_row();
    dzcmd_rows();
    wire02_row();

    std::printf("\n======================================================\n");
    std::printf("Total: %4d  Passed: %4d  Failed: %4d  Skipped: %4d\n", g_total, g_pass, g_fail, g_skip);
    return g_fail == 0 ? 0 : 1;
}
