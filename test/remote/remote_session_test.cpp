// jnext::remote::dzrp::RemoteSession (GH #517, epic #486; R2.5): one connection to a remote jnext's DZRP
// server, from start() to the lost link.
//
// ORACLE. The shipped DzrpServer's wire contract (src/remote/dzrp/dzrp_server.cpp, CMD_INIT / CMD_CLOSE)
// on a real machine, and a scripted peer for the hostile answers. There is no VHDL counterpart
// (debugger architecture, jnext-internal).
//
//   RSN-*  start, Ready, Failed (a refused / own / silent / unresolvable remote), Lost, destruction,
//          reconnect and the wait hook.
//
// No socket anywhere but RSN-04's lookup seam; every wait is bounded by an iteration cap or a deadline.
//
// Run: ./build/test/remote_session_test

#include "remote/client_link.h"
#include "remote/dzrp/dzrp_client.h"
#include "remote/dzrp/dzrp_frame.h"
#include "remote/dzrp/dzrp_server.h"
#include "remote/dzrp/remote_session.h"
#include "remote/fake_transport.h"
#include "remote/memory_link.h"

#include "core/emulator.h"
#include "core/emulator_config.h"
#include "core/log.h"
#include "debug/debugger.h"
#include "version.h"

#include <spdlog/sinks/ringbuffer_sink.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "../row_id.h"
#include "refused_text.h"

using jnext::dbg::Capability;
using jnext::dbg::Debugger;
using jnext::dbg::PumpBudget;
using jnext::remote::ClientLink;
using jnext::remote::FakeListener;
using jnext::remote::LinkKind;
using jnext::remote::LinkSpec;
using jnext::remote::MemoryLink;
using namespace jnext::remote::dzrp;
using SteadyClock = std::chrono::steady_clock;
using std::chrono::milliseconds;
using Bytes = std::vector<std::uint8_t>;

static int g_total = 0, g_pass = 0, g_fail = 0, g_skip = 0;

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

// The clock the client reads: every read moves it, so a wait nothing answers times out.
static SteadyClock::time_point g_now = SteadyClock::time_point{} + std::chrono::hours(1);
static SteadyClock::time_point fake_now() {
    g_now += milliseconds(1);
    return g_now;
}
static SteadyClock::time_point server_clock() { return SteadyClock::time_point{} + std::chrono::hours(1); }

static const char* const TOKEN = "0123456789abcdef";   // never this process's token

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

// A link that counts what the client writes (the ids).
struct CountingLink final : ClientLink {
    std::unique_ptr<ClientLink> in;
    std::vector<int>*           ids;
    CountingLink(std::unique_ptr<ClientLink> l, std::vector<int>* v) : in(std::move(l)), ids(v) {}
    bool open() override { return in->open(); }
    void poll(int w) override { in->poll(w); }
    jnext::remote::LinkState state() const override { return in->state(); }
    std::size_t read(std::uint8_t* b, std::size_t cap) override { return in->read(b, cap); }
    bool write(const std::uint8_t* p, std::size_t n) override {
        if (n >= COMMAND_HEADER_BYTES) ids->push_back(p[5]);
        return in->write(p, n);
    }
    void close() override { in->close(); }
    LinkKind kind() const override { return in->kind(); }
    std::string describe() const override { return in->describe(); }
    const std::string& last_error() const override { return in->last_error(); }
};

static int count_id(const std::vector<int>& v, int id) { return static_cast<int>(std::count(v.begin(), v.end(), id)); }

// A served 48K machine behind the shipped server.
struct Rig {
    Emulator                    emu;
    std::unique_ptr<Debugger>   dbg;
    std::unique_ptr<DzrpServer> dzrp;
    FakeListener*               lsn = nullptr;
    std::vector<int>            sent;   // every command the sessions' links wrote

    Rig() {
        EmulatorConfig ec;
        ec.type = MachineType::ZX48K;
        emu.init(ec);
        emu.mmu().write(0x8000, 0x18);
        emu.mmu().write(0x8001, 0xFE);
        Z80Registers r = emu.cpu().get_registers();
        r.PC = 0x8000;
        r.SP = 0xFF00;
        r.IFF1 = r.IFF2 = 0;
        emu.cpu().set_registers(r);
        dbg  = std::make_unique<Debugger>(emu);
        dzrp = std::make_unique<DzrpServer>(*dbg, server_clock);
        auto l = std::make_unique<FakeListener>();
        lsn    = l.get();
        dzrp->server().open(std::move(l), "127.0.0.1", 0);
        dbg->add_service(dzrp->server());
    }
    ~Rig() {
        dzrp.reset();
        dbg.reset();
    }
    void pump() { dbg->pump(PumpBudget{}); }
    /// Close the server end of every connection (the remote goes away).
    void kill_server() {
        dbg->remove_service(dzrp->server());
        dzrp.reset();
    }
    RemoteSeams seams(const char* token = TOKEN) {
        RemoteSeams s;
        s.session_token = token;
        s.clock         = fake_now;
        s.link = [this](const LinkSpec&, const jnext::remote::TcpLinkOptions&) -> std::unique_ptr<ClientLink> {
            return std::make_unique<CountingLink>(std::make_unique<MemoryLink>(*lsn, LinkKind::Tcp), &sent);
        };
        return s;
    }
};

static RemoteSettings settings(const char* host = "127.0.0.1", std::uint16_t port = 11000, int connect_ms = 5000,
                               int response_ms = 2000) {
    RemoteSettings s;
    s.spec.host         = host;
    s.spec.port         = port;
    s.connect_timeout   = milliseconds(connect_ms);
    s.response_timeout  = milliseconds(response_ms);
    return s;
}

/// Tick (and pump the served machine) until the state is no longer Connecting, within `cap` ticks.
static RemoteSession::State run_connect(RemoteSession& s, Rig& rig, int cap = 50) {
    for (int i = 0; i < cap && s.state() == RemoteSession::State::Connecting; ++i) {
        s.tick();
        rig.pump();
    }
    return s.state();
}

// A scripted peer: accepts, answers CMD_INIT with `name`, and (silent) nothing at all.
struct Script {
    FakeListener                       lsn;
    std::unique_ptr<esp::EspTransport> t;
    FrameParser                        fp;
    std::string                        name = "CSpect v2.19";
    bool                               silent = false;
    int                                inits = 0;

    Script() { lsn.open(0); }
    void service() {
        for (int round = 0; round < 16; ++round) {
            if (!t || t->state() != esp::TransportState::Connected) {
                auto n = lsn.accept();
                if (n) { t = std::move(n); fp.reset(); }
                else if (!t) return;
            }
            std::uint8_t buf[4096];
            const std::size_t n = t->recv(buf, sizeof(buf));
            if (n == 0) return;
            std::size_t off = 0;
            while (off < n) {
                const std::size_t k = fp.feed(buf + off, n - off, g_now);
                off += k;
                if (fp.ready()) {
                    const Command c = fp.take();
                    if (c.id == CMD_INIT) {
                        ++inits;
                        if (silent) continue;
                        Bytes p = {0, 2, 2, 0, 4};
                        p.insert(p.end(), name.begin(), name.end());
                        p.push_back(0);
                        const Bytes f = encode_response(c.seq, p);
                        t->send(f.data(), f.size());
                    }
                } else if (k == 0 || fp.failed()) break;
            }
        }
    }
    RemoteSeams seams() {
        RemoteSeams s;
        s.session_token = TOKEN;
        s.clock         = fake_now;
        s.link = [this](const LinkSpec&, const jnext::remote::TcpLinkOptions&) -> std::unique_ptr<ClientLink> {
            return std::make_unique<MemoryLink>(lsn, LinkKind::Tcp);
        };
        return s;
    }
};

static void rows() {
    // RSN-01
    {
        Rig rig;
        LogTap tap;
        const bool was_paused = rig.dbg->state().paused;
        RemoteSession s(settings(), [&rig] { rig.pump(); }, rig.seams());
        const bool started = s.start();
        const auto st = run_connect(s, rig);
        const auto info = s.target() ? s.target()->info() : jnext::dbg::TargetInfo{};
        const std::string ver = std::string("jnext v") + JNEXT_VERSION_STRING;
        check("RSN-01", "start + ticks reach Ready within 50 ticks: the target is a Remote jnext at DZRP 2.2.0, the "
                        "served machine is paused (it ran before) and the connect lines are logged",
              started && st == RemoteSession::State::Ready && s.target() &&
                  info.kind == jnext::dbg::TargetKind::Remote && info.name.rfind(ver, 0) == 0 &&
                  info.version == "2.2.0" && !was_paused && rig.dbg->state().paused &&
                  tap.count("dzrp: CMD_INIT from") == 1 &&
                  tap.count("remote target: connecting to tcp:127.0.0.1:11000") == 1 &&
                  tap.count("remote target: connected to \"jnext v") == 1 &&
                  s.address() == "tcp:127.0.0.1:11000",
              info.name + " / " + info.version + " / " + s.error());
    }
    // RSN-02
    {
        Script sc;
        LogTap tap;
        RemoteSession s(settings(), [&sc] { sc.service(); }, sc.seams());
        s.start();
        for (int i = 0; i < 50 && s.state() == RemoteSession::State::Connecting; ++i) { s.tick(); sc.service(); }
        check("RSN-02", "a remote that answers CMD_INIT as CSpect: Failed with the profile refusal naming it, no target",
              s.state() == RemoteSession::State::Failed && s.target() == nullptr &&
                  s.error().find("CSpect") != std::string::npos && tap.count("remote target: connect to tcp:127.0.0.1:11000 failed") == 1,
              s.error());
    }
    // RSN-12
    {
        const std::uint16_t port = refused::dead_port();
        LogTap              tap;
        RemoteSession       s(settings("127.0.0.1", port), [] {}, RemoteSeams{});
        s.start();
        for (int i = 0; i < 2000 && s.state() == RemoteSession::State::Connecting; ++i) {
            s.tick();
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        const std::string addr = "tcp:127.0.0.1:" + std::to_string(port);
        const std::string want = "connect to " + addr + " failed: " + refused::text();
        check("RSN-12", "a real TcpLink to a closed port: error() is \"connect to ADDR failed: <system text>\" and the log holds that sentence once, "
                        "with the address named once",
              port != 0 && s.state() == RemoteSession::State::Failed && s.error() == want &&
                  tap.count("remote target: " + want) == 1 && tap.count("connect to " + addr + " failed: connect to") == 0,
              s.error());
    }
    // RSN-03
    {
        Rig rig;
        RemoteSession s(settings(), [&rig] { rig.pump(); }, rig.seams(""));   // the product token: this process's own
        s.start();
        const auto st = run_connect(s, rig);
        check("RSN-03", "no token seam: the shipped server refuses this process's own session and the error says so",
              st == RemoteSession::State::Failed && s.target() == nullptr &&
                  s.error().find("this is this jnext's own DZRP server") != std::string::npos,
              s.error());
    }
    // RSN-04
    {
        auto release = std::make_shared<std::atomic<bool>>(false);
        RemoteSeams seams;
        seams.session_token = TOKEN;
        seams.resolver = [release](const std::string&, std::vector<esp::IpAddress>&, std::string& err) {
            for (int i = 0; i < 2000 && !release->load(); ++i) std::this_thread::sleep_for(milliseconds(1));
            err = "blocked";
            return false;
        };
        RemoteSession s(settings("slow.invalid", 11000, 200, 2000), {}, seams);
        s.start();
        const auto limit = SteadyClock::now() + milliseconds(1500);
        while (s.state() == RemoteSession::State::Connecting && SteadyClock::now() < limit) {
            s.tick();
            std::this_thread::sleep_for(milliseconds(2));
        }
        check("RSN-04", "the connect timeout reached the link: a lookup that never returns fails with the TcpLink's "
                        "timeout text naming 200 ms",
              s.state() == RemoteSession::State::Failed && s.error().find("timed out after 200 ms") != std::string::npos,
              s.error());
        release->store(true);
    }
    // RSN-05
    {
        Script sc;
        sc.silent = true;
        RemoteSession s(settings("127.0.0.1", 11000, 5000, 150), [&sc] { sc.service(); }, sc.seams());
        s.start();
        for (int i = 0; i < 2000 && s.state() == RemoteSession::State::Connecting; ++i) { s.tick(); sc.service(); }
        check("RSN-05", "a silent remote: Failed after the response timeout, \"no reply to CMD_INIT ... within 150 ms\"",
              s.state() == RemoteSession::State::Failed && s.error().find("no reply to CMD_INIT") != std::string::npos &&
                  s.error().find("within 150 ms") != std::string::npos,
              s.error());
    }
    // RSN-06
    {
        Rig rig;
        LogTap tap;
        RemoteSession s(settings(), [&rig] { rig.pump(); }, rig.seams());
        s.start();
        run_connect(s, rig);
        Debugger remote(*s.target());
        remote.add_service(*s.target());
        const bool paused_while_connected = rig.dbg->state().paused;
        rig.kill_server();   // the remote goes away
        for (int i = 0; i < 10 && s.state() == RemoteSession::State::Ready; ++i) { remote.pump(PumpBudget{}); s.tick(); }
        uint8_t b = 0;
        const auto r = remote.peek(jnext::dbg::MemSpace::cpu(), 0x8000, 1, &b);
        check("RSN-06", "the server end closes after Ready: Lost with the link-lost reason, the target stays non-null, "
                        "every verb returns at once and the loss is logged once",
              paused_while_connected && s.state() == RemoteSession::State::Lost && s.target() != nullptr &&
                  !s.target()->connected() && s.error().find("the remote closed the connection") != std::string::npos &&
                  r.status != jnext::dbg::Result::Ok && tap.count("remote target: connection to tcp:127.0.0.1:11000 lost") == 1,
              s.error());
    }
    // RSN-07
    {
        Rig rig;
        LogTap tap;
        {
            RemoteSession s(settings(), [&rig] { rig.pump(); }, rig.seams());
            s.start();
            run_connect(s, rig);
        }
        rig.pump();
        check("RSN-07", "destroying a Ready session sends exactly one CMD_CLOSE (the served machine runs again) and logs "
                        "the disconnect",
              count_id(rig.sent, CMD_CLOSE) == 1 && !rig.dbg->state().paused &&
                  tap.count("remote target: disconnected from tcp:127.0.0.1:11000") == 1);
    }
    // RSN-08
    {
        Rig rig;
        auto s1 = std::make_unique<RemoteSession>(settings(), [&rig] { rig.pump(); }, rig.seams());
        s1->start();
        run_connect(*s1, rig);
        Debugger remote(*s1->target());
        remote.add_service(*s1->target());
        // the remote goes away and comes back as a second server on the same listener? A new rig stands for it
        rig.kill_server();
        for (int i = 0; i < 10 && s1->state() == RemoteSession::State::Ready; ++i) { remote.pump(PumpBudget{}); s1->tick(); }
        const bool lost = s1->state() == RemoteSession::State::Lost;
        Rig rig2;
        RemoteSession s2(settings(), [&rig2] { rig2.pump(); }, rig2.seams());
        s2.start();
        const auto st2 = run_connect(s2, rig2);
        const std::size_t sent_before = rig.sent.size();
        remote.remove_service(*s1->target());
        s1.reset();   // the lost one: nothing sent, no crash
        check("RSN-08", "reconnect: after Lost a new session with the same settings reaches Ready, and destroying the "
                        "lost one sends nothing",
              lost && st2 == RemoteSession::State::Ready && rig.sent.size() == sent_before &&
                  count_id(rig.sent, CMD_CLOSE) == 0);
    }
    // RSN-09
    {
        Rig rig;
        RemoteSession s(settings(), [&rig] { rig.pump(); }, rig.seams());
        s.start();
        run_connect(s, rig);
        Debugger remote(*s.target());
        remote.add_service(*s.target());
        uint8_t b[4] = {};
        const auto r = remote.peek(jnext::dbg::MemSpace::cpu(), 0x8000, 4, b);
        const bool read_ok = r.status == jnext::dbg::Result::Ok && b[0] == 0x18 && b[1] == 0xFE;

        Rig rig2;
        RemoteSession s2(settings(), {}, rig2.seams());   // no wait hook
        s2.start();
        for (int i = 0; i < 50 && s2.state() == RemoteSession::State::Connecting; ++i) { s2.tick(); rig2.pump(); }
        Debugger remote2(*s2.target());
        remote2.add_service(*s2.target());
        uint8_t b2[4] = {};
        const auto r2 = remote2.peek(jnext::dbg::MemSpace::cpu(), 0x8000, 4, b2);
        check("RSN-09", "the wait hook serves the in-process server: a remote read completes with it and times out without",
              read_ok && r2.status != jnext::dbg::Result::Ok);
    }
    // RSN-10
    {
        struct Refusing final : ClientLink {
            std::string err = "no route to the test";
            bool open() override { return false; }
            void poll(int) override {}
            jnext::remote::LinkState state() const override { return jnext::remote::LinkState::Failed; }
            std::size_t read(std::uint8_t*, std::size_t) override { return 0; }
            bool write(const std::uint8_t*, std::size_t) override { return false; }
            void close() override {}
            LinkKind kind() const override { return LinkKind::Tcp; }
            std::string describe() const override { return "refusing"; }
            const std::string& last_error() const override { return err; }
        };
        RemoteSeams seams;
        seams.session_token = TOKEN;
        seams.link = [](const LinkSpec&, const jnext::remote::TcpLinkOptions&) -> std::unique_ptr<ClientLink> {
            return std::make_unique<Refusing>();
        };
        RemoteSession s(settings(), {}, seams);
        const bool started = s.start();
        check("RSN-10", "a link whose open() refuses: start() is false at once, the state is Failed and error() is the link's reason",
              !started && s.state() == RemoteSession::State::Failed && s.target() == nullptr &&
                  s.error() == "no route to the test", s.error());
    }
    // RSN-11
    {
        Rig rig;
        LogTap tap;
        RemoteSession s(settings(), [&rig] { rig.pump(); }, rig.seams());
        s.start();
        s.note_shown(true, 0x8000);   // not Ready: nothing to say
        const int before = tap.count("remote target: window on");
        run_connect(s, rig);
        s.note_shown(true, 0x80AB);
        s.note_shown(false, 0);
        check("RSN-11", "note_shown() says nothing before Ready; after it ONE info line each: the remote's name, its address and "
                        "\"paused at $80AB\" (the PC as four upper-case hex digits), or \"running\"",
              before == 0 && tap.count("remote target: window on \"jnext v") == 2 &&
                  tap.count("at tcp:127.0.0.1:11000, paused at $80AB") == 1 &&
                  tap.count("at tcp:127.0.0.1:11000, running") == 1,
              std::to_string(tap.count("remote target: window on")));
    }
    // RSN-13
    {
        Rig rig;
        LogTap tap;
        RemoteSession s(settings(), [&rig] { rig.pump(); }, rig.seams());
        s.start();
        run_connect(s, rig);
        s.note_shown_registers_unknown(true, "no program loaded: upload one");
        s.note_shown_registers_unknown(false, "ignored");
        check("RSN-13", "note_shown_registers_unknown(): a paused target says \"paused, registers not known: <reason>\" and claims no PC "
                        "(no \"paused at $\"); a running one says \"running\"",
              tap.count("at tcp:127.0.0.1:11000, paused, registers not known: no program loaded: upload one") == 1 &&
                  tap.count("paused at $") == 0 && tap.count("at tcp:127.0.0.1:11000, running") == 1,
              std::to_string(tap.count("remote target: window on")));
    }
}

int main() {
    std::printf("remote_session_test - RemoteSession (GH #517)\n");
    rows();
    std::printf("\n======================================================\n");
    std::printf("Total: %4d  Passed: %4d  Failed: %4d  Skipped: %4d\n", g_total, g_pass, g_fail, g_skip);
    return g_fail == 0 ? 0 : 1;
}
