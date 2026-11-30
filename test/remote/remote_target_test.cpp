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
#include "remote/fake_transport.h"
#include "remote/memory_link.h"
#include "remote_probe.h"

#include "core/emulator.h"
#include "core/emulator_config.h"
#include "core/log.h"
#include "debug/debugger.h"
#include "platform/emulator_boot.h"
#include "memory/mmu.h"
#include "port/nextreg.h"
#include "video/sprites.h"
#include "version.h"

#include <spdlog/sinks/ringbuffer_sink.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include <unistd.h>

#include "../row_id.h"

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
    explicit CountingLink(std::unique_ptr<ClientLink> l) : in(std::move(l)) {}
    bool open() override { return in->open(); }
    void poll(int w) override { in->poll(w); }
    jnext::remote::LinkState state() const override { return in->state(); }
    std::size_t read(std::uint8_t* b, std::size_t cap) override {
        const std::size_t n = in->read(b, cap);
        if (n > 0) wrote_since_read = false;
        if (n > 0 && first_reply_at < 0) first_reply_at = static_cast<long>(frames.size() - mark_at);
        return n;
    }
    bool write(const std::uint8_t* p, std::size_t n) override {
        if (n >= COMMAND_HEADER_BYTES) frames.push_back({p[5], Bytes(p + COMMAND_HEADER_BYTES, p + n)});
        if (!wrote_since_read) ++rounds;   // a burst: the frames written between two reads
        wrote_since_read = true;
        return in->write(p, n);
    }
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
        check("RTG-INS-19", "a dezogif_ng profile: an empty capability set with its reason and no frame sent after the "
                            "handshake, whatever is asked",
              s.up && s.tgt->client().profile() == Profile::DezogifNg && s.d->capabilities().bits() == 0 &&
                  s.d->why_unavailable(Capability::Run) == "this remote's profile is not served yet" &&
                  r == Result::Unsupported && s.s.ids.size() == before);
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
       const std::function<void(Emulator&)>& pre_srv = {})
        : dir(copy(name, bins)), nex(dir + "/prog.nex"), p(prog_loop(0x9000), false) {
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
        const bool iterating = sp.p.link->count_since(CMD_CONTINUE) >= 3;
        sp.p.remote->pause(sp.p.ra);
        for (int i = 0; i < 20 && !sp.p.remote->state().paused; ++i) sp.p.tick();
        for (int i = 0; i < 5; ++i) sp.p.tick();
        sp.p.link->mark();
        for (int i = 0; i < 10; ++i) sp.p.tick();
        check("RTG-STEP-12", "Step Out over a subroutine that never returns keeps iterating; pause() ends it with User and no "
                             "CMD_CONTINUE is written after the stop",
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
    rsstep_rows();
    rcs_rows();
    probe_rows();

    std::printf("\n======================================================\n");
    std::printf("Total: %4d  Passed: %4d  Failed: %4d  Skipped: %4d\n", g_total, g_pass, g_fail, g_skip);
    return g_fail == 0 ? 0 : 1;
}
