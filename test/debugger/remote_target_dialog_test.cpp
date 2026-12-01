// ===========================================================================
// GH #517 stage B (epic #486 R2.5/R2.6): Debug > Remote Target..., the connect machinery in the
// DebuggerManager, the lost-link notice and the settings that follow a dialog connect.
//
// ORACLE. Plan sections 3.7 / 3.8 of gh517-plan, #514's API contract (show_remote / show_local /
// remote_released) and the shipped DzrpServer's wire contract; the Preferences rows (RTD-10) read the
// config_keys table both ways. No VHDL counterpart (host debugger behaviour).
//
// HOW IT IS DRIVEN. The real DebuggerManager + dialog + windows over a real local Emulator, a real
// DzrpServer over a second Emulator reached through a MemoryLink seam (no socket), and a scripted peer
// for the refusals. A tick = the local frame, both pumps, check_breakpoint_hit() and processEvents().
// The server is also a service of the LOCAL facade, as the process's own servers are while a remote
// request waits (D17).
//
// Run: ./build/test/remote_target_dialog_test   (offscreen QPA is forced)
// ===========================================================================

#include "core/emulator.h"
#include "core/log.h"
#include <spdlog/sinks/ringbuffer_sink.h>
#include "core/emulator_config.h"
#include "core/saveable.h"
#include "debug/debugger.h"
#include "debugger/breakpoint_model.h"
#include "debugger/debugger_manager.h"
#include "debugger/debugger_window.h"
#include "debugger/disasm_panel.h"
#include "debugger/put_on_show.h"
#include "debugger/nextreg_panel.h"
#include <QDockWidget>
#include "debugger/remote_target_dialog.h"
#include "gui/main_window.h"
#include "gui/preferences_dialog.h"
#include "platform/config_keys.h"
#include "remote/client_link.h"
#include "remote/dzrp/dzrp_frame.h"
#include "remote/dzrp/dzrp_server.h"
#include "remote/dzrp/remote_session.h"
#include "remote/fake_transport.h"
#include "remote/memory_link.h"
#include "remote/fake_dezogif.h"

#include "../row_id.h"
#include "../remote/refused_text.h"
#include "../nex_writer.h"
#include "../menu_accel.h"

#include <QAction>
#include <QApplication>
#include <QDialogButtonBox>
#include <QDir>
#include <QFile>
#include <QLabel>
#include <QMenu>
#include <QMenuBar>
#include <QLineEdit>
#include <QMainWindow>
#include <QMessageBox>
#include <QPointer>
#include <QPushButton>
#include <QSettings>
#include <QSpinBox>
#include <QThread>
#include <QStatusBar>
#include <QTemporaryDir>
#include <QTimer>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <functional>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

namespace {

using jnext::dbg::Debugger;
using jnext::dbg::PumpBudget;
using jnext::remote::ClientLink;
using jnext::remote::FakeListener;
using jnext::remote::LinkKind;
using jnext::remote::MemoryLink;
using namespace jnext::remote::dzrp;
using Bytes = std::vector<std::uint8_t>;
using SteadyClock = std::chrono::steady_clock;

int g_pass = 0, g_fail = 0, g_total = 0;
QTemporaryDir* g_tmp = nullptr;

void check(const char* id, const char* desc, bool cond, const std::string& detail = {}) {
    report_row_id(id);
    ++g_total;
    if (cond) {
        ++g_pass;
        std::printf("  PASS %s: %s\n", id, desc);
    } else {
        ++g_fail;
        std::printf("  FAIL %s: %s", id, desc);
        if (!detail.empty()) std::printf(" [%s]", detail.c_str());
        std::printf("\n");
    }
}

const char* const TOKEN = "0123456789abcdef";   // never this process's token
SteadyClock::time_point server_clock() { return SteadyClock::time_point{} + std::chrono::hours(1); }

/// The commands the client's link wrote.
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
int count_id(const std::vector<int>& v, int id) { return static_cast<int>(std::count(v.begin(), v.end(), id)); }

/// A served 48K machine behind the shipped server.
struct Served {
    Emulator                    emu;
    std::unique_ptr<Debugger>   dbg;
    std::unique_ptr<DzrpServer> dzrp;
    FakeListener*               lsn = nullptr;
    Served() {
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
};

/// A scripted peer that refuses CMD_INIT with a chosen name.
struct Script {
    FakeListener                       lsn;
    std::unique_ptr<esp::EspTransport> t;
    FrameParser                        fp;
    std::string                        name = "CSpect v2.19";
    bool                               silent = false;   // never answers CMD_INIT (a connect that stays pending)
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
                const std::size_t k = fp.feed(buf + off, n - off, SteadyClock::now());
                off += k;
                if (fp.ready()) {
                    const Command c = fp.take();
                    if (c.id == CMD_INIT && !silent) {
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
};

/// A local machine, its manager, and the remote the manager is pointed at.
struct Fix {
    std::unique_ptr<Served>   srv;      // first: destroyed last, after the sessions that talk to it
    Emulator                  emu;
    std::unique_ptr<Debugger> dbg;
    std::vector<int>          sent;     // every command a session's link wrote
    std::unique_ptr<Script>   script;   // set: the link goes to the script, not to `srv`
    jnext::remote::test::FakeDezogif* stub = nullptr;   // set (before the connect): the link goes to this dezogif_ng stub
    const char*               token = TOKEN;
    std::unique_ptr<QMainWindow> win;
    DebuggerManager*          mgr = nullptr;
    bool                      ok = false;

    explicit Fix(bool with_script = false, const char* name = "CSpect v2.19", bool open_local = false)
        : srv(with_script ? nullptr : std::make_unique<Served>()) {
        if (with_script) {
            script = std::make_unique<Script>();
            script->name = name;
        }
        EmulatorConfig cfg;
        cfg.type = MachineType::ZX48K;
        if (!emu.init(cfg)) return;
        emu.mmu().write(0x8000, 0x18);
        emu.mmu().write(0x8001, 0xFE);
        Z80Registers r = emu.cpu().get_registers();
        r.PC = 0x8000;
        r.SP = 0xFF00;
        r.IFF1 = r.IFF2 = 0;
        emu.cpu().set_registers(r);
        dbg = std::make_unique<Debugger>(emu);
        win = std::make_unique<QMainWindow>();
        mgr = new DebuggerManager(win.get(), *dbg, win.get());
        if (srv) dbg->add_service(srv->dzrp->server());
        install_seams();
        RemoteSettings st;
        st.spec.host = "127.0.0.1";
        st.spec.port = 11000;
        mgr->set_remote_settings(st);
        if (open_local) {
            mgr->set_enabled(true);
            QApplication::processEvents();
            emu.debug_state().pause();
        }
        ok = true;
    }
    void install_seams() {
        RemoteSeams s;
        s.session_token = token;
        s.link = [this](const jnext::remote::LinkSpec&, const jnext::remote::TcpLinkOptions&) -> std::unique_ptr<ClientLink> {
            FakeListener& l = stub ? stub->lsn : (script ? script->lsn : *srv->lsn);
            return std::make_unique<CountingLink>(std::make_unique<MemoryLink>(l, LinkKind::Tcp), &sent);
        };
        mgr->set_remote_seams_for_test(s);
    }
    ~Fix() {
        // the manager (and its sessions) before the machines they talk to
        if (win) {
            DebuggerWindow* w = mgr ? mgr->debugger_window_ptr() : nullptr;
            if (mgr && mgr->is_enabled()) mgr->set_enabled(false, false);
            delete w;
            win.reset();
        }
    }
    void tick() {
        if (!dbg->state().paused) emu.run_frame();
        if (srv && srv->dbg && !srv->dbg->state().paused) srv->emu.run_frame();
        dbg->pump(PumpBudget{});
        if (srv && srv->dbg) srv->dbg->pump(PumpBudget{});
        if (script) script->service();
        mgr->check_breakpoint_hit();
        QApplication::processEvents();
    }
    bool until(const std::function<bool()>& pred, int cap = 80) {
        for (int i = 0; i < cap && !pred(); ++i) tick();
        return pred();
    }
    RemoteTargetDialog* dialog() {
        mgr->show_remote_target_dialog();
        return win->findChild<RemoteTargetDialog*>();
    }
    /// Let a deferred delete run (a retired session's window and release).
    void settle() {
        for (int i = 0; i < 30; ++i) {
            QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
            QApplication::processEvents();
        }
    }
    void kill_server() {
        if (!srv) return;
        dbg->remove_service(srv->dzrp->server());
        srv->dbg->remove_service(srv->dzrp->server());
        srv->dzrp.reset();
    }
    bool connected() { return mgr->remote_status().kind == DebuggerManager::RemoteStatus::Kind::Connected; }
    DebuggerWindow* rw() {
        return mgr->remote_manager() ? mgr->remote_manager()->debugger_window_ptr() : nullptr;
    }
};

/// The stub served from the LOCAL facade's pump, which is what a request waits on while a manager's session is up.
struct StubService final : jnext::dbg::Service {
    jnext::remote::test::FakeDezogif* f;
    explicit StubService(jnext::remote::test::FakeDezogif* x) : f(x) {}
    jnext::dbg::ServiceStep service_once(int) override {
        f->service();
        return jnext::dbg::ServiceStep::Idle;
    }
    void flush_notifications() override {}
    bool peer_connected() const override { return true; }
};

/// A dezogif_ng stub (the Stage A fake over a real machine) behind a RemoteSession on a memory link.
struct StubFix {
    jnext::remote::test::FakeDezogif f;
    std::vector<int>                 sent;
    std::unique_ptr<RemoteSession>   s;
    StubFix() {
        RemoteSeams sm;
        sm.session_token = TOKEN;
        sm.link = [this](const jnext::remote::LinkSpec&, const jnext::remote::TcpLinkOptions&) -> std::unique_ptr<ClientLink> {
            return std::make_unique<CountingLink>(std::make_unique<MemoryLink>(f.lsn, LinkKind::Tcp), &sent);
        };
        RemoteSettings st;
        st.spec.host = "127.0.0.1";
        st.spec.port = 11001;
        s            = std::make_unique<RemoteSession>(st, [this] { f.service(); }, sm);
        s->start();
        for (int i = 0; i < 400 && s->state() == RemoteSession::State::Connecting; ++i) {
            s->tick();
            f.service();
        }
    }
    DzrpTarget* t() { return s->state() == RemoteSession::State::Ready ? s->target() : nullptr; }
};

QPushButton* button(QWidget* d, const char* name) { return d->findChild<QPushButton*>(QString::fromLatin1(name)); }
QString status_text(QWidget* d) {
    auto* l = d->findChild<QLabel*>(QStringLiteral("remoteStatusLabel"));
    return l ? l->text() : QString();
}
QAction* run_action(DebuggerWindow* w) {
    for (const auto& e : w->gated_for_test())
        if (auto* a = qobject_cast<QAction*>(e.second))
            if (QString(a->text()).remove(QLatin1Char('&')) == QLatin1String("Run / Continue")) return a;
    return nullptr;
}

/// Run `act` while a QMessageBox is answered with `b`; true when one was shown.
bool with_message_box(QMessageBox::StandardButton b, const std::function<void()>& act) {
    bool seen = false;
    QTimer timer;
    QObject::connect(&timer, &QTimer::timeout, [&]() {
        auto* mb = qobject_cast<QMessageBox*>(QApplication::activeModalWidget());
        if (!mb) return;
        seen = true;
        if (QAbstractButton* bt = mb->button(b)) bt->click(); else mb->done(b);
    });
    timer.start(1);
    act();
    timer.stop();
    return seen;
}

/// A MainWindow over a local machine with a served remote behind the manager's seam.
struct MwFix {
    Served           srv;     // first: destroyed last
    Emulator         emu;
    std::unique_ptr<Debugger> dbg;
    std::vector<int> sent;
    std::unique_ptr<MainWindow> mw;
    DebuggerManager* mgr = nullptr;
    MwFix() {
        EmulatorConfig cfg;
        cfg.type = MachineType::ZX48K;
        emu.init(cfg);
        dbg = std::make_unique<Debugger>(emu);
        dbg->add_service(srv.dzrp->server());
        mw = std::make_unique<MainWindow>();
        mw->set_debugger(dbg.get());
        mw->set_emulator(&emu);
        mgr = mw->debugger_manager();
        RemoteSeams s;
        s.session_token = TOKEN;
        s.link = [this](const jnext::remote::LinkSpec&, const jnext::remote::TcpLinkOptions&) -> std::unique_ptr<ClientLink> {
            return std::make_unique<CountingLink>(std::make_unique<MemoryLink>(*srv.lsn, LinkKind::Tcp), &sent);
        };
        mgr->set_remote_seams_for_test(s);
    }
    ~MwFix() {
        if (mgr) mgr->set_enabled(false, false);
        for (int i = 0; i < 20; ++i) { QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete); QApplication::processEvents(); }
        mw.reset();
    }
    void tick() {
        if (!dbg->state().paused) emu.run_frame();
        dbg->pump(PumpBudget{});
        srv.dbg->pump(PumpBudget{});
        mgr->check_breakpoint_hit();
        QApplication::processEvents();
    }
    bool until(const std::function<bool()>& pred, int cap = 80) {
        for (int i = 0; i < cap && !pred(); ++i) tick();
        return pred();
    }
    bool connected() { return mgr->remote_status().kind == DebuggerManager::RemoteStatus::Kind::Connected; }
};

bool menu_has(QMenuBar* bar, const QString& title_part, QAction* action) {
    if (!bar || !action) return false;
    for (QAction* top : bar->actions())
        if (top->menu() && QString(top->text()).remove(QLatin1Char('&')).contains(title_part))
            return top->menu()->actions().contains(action);
    return false;
}

void rows() {
    // RTD-01
    {
        Fix fx;
        RemoteTargetDialog* d = fx.dialog();
        auto* host = d ? d->findChild<QLineEdit*>(QStringLiteral("remote.host")) : nullptr;
        auto* port = d ? d->findChild<QSpinBox*>(QStringLiteral("remote.port")) : nullptr;
        const bool seeded = host && port && host->text() == QLatin1String("127.0.0.1") && port->value() == 11000;
        if (d) button(d, "remoteConnectButton")->click();
        const bool got = fx.until([&] { return fx.connected(); });
        check("RTD-01", "the dialog shows the manager's settings; Connect reaches \"Connected to ...\" within the tick "
                        "budget, the remote window is shown, Connect is disabled and Disconnect enabled",
              d && seeded && got && fx.mgr->showing_remote() && fx.rw() && fx.rw()->isVisible() &&
                  status_text(d).startsWith(QLatin1String("Connected to ")) &&
                  !button(d, "remoteConnectButton")->isEnabled() && button(d, "remoteDisconnectButton")->isEnabled(),
              status_text(d ? d : nullptr).toStdString());
    }
    // RTD-02
    {
        Fix fx;
        RemoteTargetDialog* d = fx.dialog();
        d->findChild<QLineEdit*>(QStringLiteral("remote.host"))->setText(QStringLiteral("a b"));
        button(d, "remoteConnectButton")->click();
        fx.until([] { return false; }, 10);
        check("RTD-02", "Connect with the host \"a b\" shows the reason in the status and starts nothing: no session, "
                        "no connection reached the server, no command sent",
              status_text(d).startsWith(QLatin1String("Invalid host")) && !fx.mgr->remote_busy() &&
                  fx.srv->lsn->queued() == 0 && fx.sent.empty());
    }
    // RTD-03
    {
        Fix fx(true);
        RemoteTargetDialog* d = fx.dialog();
        button(d, "remoteConnectButton")->click();
        fx.until([&] { return fx.mgr->remote_status().kind == DebuggerManager::RemoteStatus::Kind::Failed; });
        check("RTD-03", "a remote that answers as CSpect: \"Failed: ...\" with the reason in the dialog and in the main "
                        "window's status bar, still local",
              status_text(d).startsWith(QLatin1String("Failed: ")) && status_text(d).contains(QLatin1String("CSpect")) &&
                  !fx.mgr->showing_remote() && fx.win->statusBar()->currentMessage().contains(QLatin1String("connect failed")) &&
                  button(d, "remoteConnectButton")->isEnabled(),
              status_text(d).toStdString());
    }
    // RTD-04
    {
        Fix fx;
        fx.token = "";   // the product token: this process's own
        fx.install_seams();
        RemoteTargetDialog* d = fx.dialog();
        button(d, "remoteConnectButton")->click();
        fx.until([&] { return fx.mgr->remote_status().kind == DebuggerManager::RemoteStatus::Kind::Failed; });
        check("RTD-04", "this process's own DZRP server is refused and the status says so",
              status_text(d).contains(QLatin1String("this jnext's own DZRP server")) && !fx.mgr->showing_remote(),
              status_text(d).toStdString());
    }
    // RTD-05
    {
        Fix fx;
        RemoteTargetDialog* d = fx.dialog();
        button(d, "remoteConnectButton")->click();
        fx.until([&] { return fx.connected(); });
        fx.settle();
        DebuggerWindow* w = fx.rw();
        fx.kill_server();
        fx.until([&] { return fx.mgr->remote_status().kind == DebuggerManager::RemoteStatus::Kind::Lost; }, 6);
        auto* label = w ? w->findChild<QLabel*>(QStringLiteral("lost_label")) : nullptr;
        auto* re = w ? w->findChild<QPushButton*>(QStringLiteral("lost_reconnect")) : nullptr;
        auto* dis = w ? w->findChild<QPushButton*>(QStringLiteral("lost_disconnect")) : nullptr;
        QAction* run = w ? run_action(w) : nullptr;
        const unsigned long long c0 = fx.dbg->time().master_cycle;
        for (int i = 0; i < 5; ++i) fx.tick();
        check("RTD-05", "the server end closes while connected: within 6 ticks the notice names the loss with Reconnect and "
                        "Disconnect, Debug > Run is greyed, the emulator window's status bar says so, the local machine keeps running and "
                        "the window stays on the lost target",
              w && label && re && dis && label->isVisible() && re->isVisible() && dis->isVisible() &&
                  label->textFormat() == Qt::PlainText && label->text().contains(QLatin1String("lost")) &&
                  run && !run->isEnabled() && fx.mgr->showing_remote() && fx.dbg->time().master_cycle > c0 &&
                  status_text(d).startsWith(QLatin1String("Connection lost")) &&
                  fx.win->statusBar()->currentMessage().contains(QLatin1String("lost")),
              std::string("label=") + (label ? label->text().toStdString() : "none") + " vis=" +
                  std::to_string(label && label->isVisible()) + " re=" + std::to_string(re && re->isVisible()) +
                  " run=" + (run ? (run->isEnabled() ? "enabled" : "greyed") : "none") + " showing=" +
                  std::to_string(fx.mgr->showing_remote()) + " cyc=" + std::to_string(fx.dbg->time().master_cycle) +
                  "/" + std::to_string(c0) + " status=" + status_text(d).toStdString());
    }
    // RTD-06
    {
        Fix fx;
        RemoteTargetDialog* d = fx.dialog();
        button(d, "remoteConnectButton")->click();
        fx.until([&] { return fx.connected(); });
        fx.settle();
        QPointer<DebuggerWindow> old = fx.rw();
        int closes_at_window_gone = -1;
        QObject::connect(old.data(), &QObject::destroyed, [&]() { closes_at_window_gone = count_id(fx.sent, CMD_CLOSE); });
        fx.kill_server();
        fx.until([&] { return fx.mgr->remote_status().kind == DebuggerManager::RemoteStatus::Kind::Lost; }, 6);
        fx.srv = std::make_unique<Served>();   // the remote is back (a new server on a new listener)
        fx.dbg->add_service(fx.srv->dzrp->server());
        QPushButton* re = old->findChild<QPushButton*>(QStringLiteral("lost_reconnect"));
        if (re) re->click();
        const bool again = fx.until([&] { return fx.connected(); });
        fx.settle();
        DebuggerWindow* fresh = fx.rw();
        auto* label = fresh ? fresh->findChild<QLabel*>(QStringLiteral("lost_label")) : nullptr;
        check("RTD-06", "Reconnect: a new session reaches Ready with the dead one's window replaced by a NEW remote "
                        "window without a notice; the old window is gone before anything is sent to the new remote's "
                        "predecessor, and the lost session sent nothing",
              again && fresh && fresh != old.data() && old.isNull() && closes_at_window_gone == 0 &&
                  count_id(fx.sent, CMD_CLOSE) == 0 && (!label || !label->isVisible()),
              "closes_at_window_gone=" + std::to_string(closes_at_window_gone));
    }
    // RTD-07
    {
        Fix fx(false, "", true);
        fx.mgr->breakpoints().add(BreakpointModel::Execute, 0x8001);
        const int bps = static_cast<int>(fx.mgr->breakpoints().rows().size());
        RemoteTargetDialog* d = fx.dialog();
        button(d, "remoteConnectButton")->click();
        fx.until([&] { return fx.connected(); });
        fx.settle();
        QPointer<DebuggerWindow> rwin = fx.rw();
        int closes_at_window_gone = -1;
        QObject::connect(rwin.data(), &QObject::destroyed, [&]() { closes_at_window_gone = count_id(fx.sent, CMD_CLOSE); });
        button(d, "remoteDisconnectButton")->click();
        fx.settle();
        check("RTD-07", "Disconnect: the local window is shown again, one CMD_CLOSE is sent only after the remote window is "
                        "destroyed, the dialog says Not connected and a local breakpoint set before is still in the model",
              !fx.mgr->showing_remote() && fx.mgr->debugger_window_ptr() && fx.mgr->debugger_window_ptr()->isVisible() &&
                  count_id(fx.sent, CMD_CLOSE) == 1 && closes_at_window_gone == 0 &&
                  status_text(d) == QLatin1String("Not connected") &&
                  static_cast<int>(fx.mgr->breakpoints().rows().size()) == bps,
              "closes=" + std::to_string(count_id(fx.sent, CMD_CLOSE)) + " at_gone=" + std::to_string(closes_at_window_gone));
    }
    // RTD-08
    {
        Fix fx;
        RemoteTargetDialog* d = fx.dialog();
        button(d, "remoteConnectButton")->click();
        fx.until([&] { return fx.connected(); });
        fx.settle();
        if (fx.rw()) fx.rw()->close();
        fx.settle();
        const bool closed = !fx.mgr->showing_remote() && count_id(fx.sent, CMD_CLOSE) == 1 && !fx.mgr->is_enabled();
        fx.mgr->set_enabled(true);
        QApplication::processEvents();
        check("RTD-08", "closing the remote window while connected sends one CMD_CLOSE and the next View > Debugger opens "
                        "the local window",
              closed && !fx.mgr->showing_remote() && fx.mgr->debugger_window_ptr() && fx.mgr->debugger_window_ptr()->isVisible(),
              "closes=" + std::to_string(count_id(fx.sent, CMD_CLOSE)));
    }
    // RTD-09 (a MainWindow: the settings a dialog connect remembers)
    {
        QSettings* none = nullptr;
        (void)none;
        auto read_port = [] {
            QSettings s(g_tmp->filePath(QStringLiteral("jnext.conf")), QSettings::IniFormat);
            return s.value(QStringLiteral("remote/port"), -1).toInt();
        };
        QFile::remove(g_tmp->filePath(QStringLiteral("jnext.conf")));
        bool good = false, bad = false, reopen = false;
        {
            Served srv;
            Emulator emu;
            EmulatorConfig cfg;
            cfg.type = MachineType::ZX48K;
            emu.init(cfg);
            Debugger dbg(emu);
            std::vector<int> sent;
            dbg.add_service(srv.dzrp->server());
            MainWindow mw;
            mw.set_debugger(&dbg);
            mw.set_emulator(&emu);
            DebuggerManager* mgr = mw.debugger_manager();
            RemoteSeams s;
            s.session_token = TOKEN;
            s.link = [&](const jnext::remote::LinkSpec&, const jnext::remote::TcpLinkOptions&) -> std::unique_ptr<ClientLink> {
                return std::make_unique<CountingLink>(std::make_unique<MemoryLink>(*srv.lsn, LinkKind::Tcp), &sent);
            };
            mgr->set_remote_seams_for_test(s);
            mgr->show_remote_target_dialog();
            auto* d = mw.findChild<RemoteTargetDialog*>();
            if (d) {
                d->findChild<QSpinBox*>(QStringLiteral("remote.port"))->setValue(2222);
                button(d, "remoteConnectButton")->click();
                for (int i = 0; i < 80 && mgr->remote_status().kind != DebuggerManager::RemoteStatus::Kind::Connected; ++i) {
                    if (!dbg.state().paused) emu.run_frame();
                    dbg.pump(PumpBudget{});
                    srv.dbg->pump(PumpBudget{});
                    mgr->check_breakpoint_hit();
                    QApplication::processEvents();
                }
                good = mgr->remote_status().kind == DebuggerManager::RemoteStatus::Kind::Connected && read_port() == 2222;
                button(d, "remoteDisconnectButton")->click();
                for (int i = 0; i < 20; ++i) { QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete); QApplication::processEvents(); }
                // reopened with no session, the dialog shows what the last good connect used
                d->close();
                mgr->show_remote_target_dialog();
                reopen = d->findChild<QSpinBox*>(QStringLiteral("remote.port"))->value() == 2222;
            }
            // a failed connect writes nothing: another port, against a remote that refuses
            Script sc;
            RemoteSeams s2 = s;
            s2.link = [&](const jnext::remote::LinkSpec&, const jnext::remote::TcpLinkOptions&) -> std::unique_ptr<ClientLink> {
                return std::make_unique<MemoryLink>(sc.lsn, LinkKind::Tcp);
            };
            mgr->set_remote_seams_for_test(s2);
            if (d) {
                d->findChild<QSpinBox*>(QStringLiteral("remote.port"))->setValue(3333);
                button(d, "remoteConnectButton")->click();
                for (int i = 0; i < 80 && mgr->remote_status().kind != DebuggerManager::RemoteStatus::Kind::Failed; ++i) {
                    sc.service();
                    mgr->check_breakpoint_hit();
                    QApplication::processEvents();
                }
                bad = mgr->remote_status().kind == DebuggerManager::RemoteStatus::Kind::Failed && read_port() == 2222;
            }
            mgr->set_enabled(false, false);
        }
        check("RTD-09", "a successful dialog connect writes the four remote.* values to jnext.conf (port 2222); a failed "
                        "one writes nothing (port 3333 never appears); the reopened dialog shows the remembered port",
              good && bad && reopen, "good=" + std::to_string(good) + " bad=" + std::to_string(bad) + " reopen=" + std::to_string(reopen));
    }
    // RTD-10
    {
        std::set<std::string> section;
        for (const auto& k : config_keys::KEYS)
            if (std::string(k.section) == "remote") section.insert(k.name);
        Fix fx;
        RemoteTargetDialog* d = fx.dialog();
        std::set<std::string> dialog_keys;
        bool ranges = true;
        for (QWidget* w : d->findChildren<QWidget*>()) {
            const std::string n = w->objectName().toStdString();
            if (n.rfind("remote.", 0) == 0) {
                dialog_keys.insert(n.substr(7));
                if (auto* sp = qobject_cast<QSpinBox*>(w)) {
                    for (const auto& k : config_keys::KEYS)
                        if (std::string("remote.") + k.name == n && (sp->minimum() != static_cast<int>(k.lo) || sp->maximum() != static_cast<int>(k.hi)))
                            ranges = false;
                }
            }
        }
        AppConfigData cfg;
        PreferencesDialog prefs(cfg);
        std::set<std::string> pref_keys;
        for (auto pr : {std::make_pair("remoteHostEdit", "host"), std::make_pair("remotePortSpin", "port"),
                        std::make_pair("remoteConnectTimeoutSpin", "connect_timeout_ms"),
                        std::make_pair("remoteResponseTimeoutSpin", "response_timeout_ms"),
                        std::make_pair("remoteProgramEdit", "program")})
            if (prefs.findChild<QWidget*>(QString::fromLatin1(pr.first))) pref_keys.insert(pr.second);
        check("RTD-10", "every Remote Target field is a remote.* key of the table (four, ranges equal) and the Preferences "
                        "group's five fields are exactly the table's remote section, so every field is reachable from "
                        "the command line",
              dialog_keys == std::set<std::string>{"host", "port", "connect_timeout_ms", "response_timeout_ms"} &&
                  ranges && pref_keys == section && section.size() == 5);
    }
    // RTD-11
    {
        std::string name = "<b>x</b><img src=y>";
        name += "\x01\x02";
        name += std::string(300, 'A');
        Fix fx(true, name.c_str());
        RemoteTargetDialog* d = fx.dialog();
        button(d, "remoteConnectButton")->click();
        fx.until([&] { return fx.mgr->remote_status().kind == DebuggerManager::RemoteStatus::Kind::Failed; });
        auto* label = d->findChild<QLabel*>(QStringLiteral("remoteStatusLabel"));
        const QString t = label ? label->text() : QString();
        bool ctrl = false;
        for (QChar c : t)
            if (c.unicode() < 0x20 || c.unicode() == 0x7F) ctrl = true;
        const QString bar = fx.win->statusBar()->currentMessage();
        check("RTD-11", "a hostile remote name: the status label is plain text holding the literal markup, no control "
                        "character, bounded",
              label && label->textFormat() == Qt::PlainText && t.contains(QLatin1String("<b>")) && !ctrl &&
                  t.size() <= 260 && bar.contains(QLatin1String("<b>")),
              t.toStdString());
    }
    // RTD-12
    {
        Fix fx;
        RemoteTargetDialog* d = fx.dialog();
        button(d, "remoteConnectButton")->click();
        fx.until([&] { return fx.connected(); });
        fx.settle();
        fx.win.reset();   // the host window, and with it the manager, go with no event loop run
        fx.mgr = nullptr;
        check("RTD-12", "deleting the host window while connected, no event loop run: no crash, one CMD_CLOSE reached the server",
              count_id(fx.sent, CMD_CLOSE) == 1, "closes=" + std::to_string(count_id(fx.sent, CMD_CLOSE)));
    }
    // RTD-13
    {
        Fix fx(false, "", true);
        const uint8_t garbage[4] = {0, 0, 0, 0};
        StateReader rd(garbage, sizeof(garbage));
        fx.emu.load_state(rd);
        const bool corrupt = !fx.emu.last_state_error().empty();
        RemoteTargetDialog* d = fx.dialog();
        button(d, "remoteConnectButton")->click();
        bool asked = false;
        asked = with_message_box(QMessageBox::No, [&]() {
            fx.until([&] { return fx.mgr->remote_status().kind == DebuggerManager::RemoteStatus::Kind::Failed; }, 40);
        });
        fx.settle();
        check("RTD-13", "show_remote() refused (a corrupt local machine, the resume declined): the new session is closed "
                        "(one CMD_CLOSE), the reason is shown and the local window stays",
              corrupt && asked && !fx.mgr->showing_remote() && count_id(fx.sent, CMD_CLOSE) == 1 &&
                  status_text(d).startsWith(QLatin1String("Failed: ")) && fx.mgr->debugger_window_ptr() &&
                  fx.mgr->debugger_window_ptr()->isVisible(),
              "corrupt=" + std::to_string(corrupt) + " asked=" + std::to_string(asked) + " " + status_text(d).toStdString());
    }
    // RTD-14
    {
        Fix fx(true);
        RemoteSettings st = fx.mgr->remote_settings();
        st.spec.host = "10.1.2.3";
        st.spec.port = 4321;
        fx.mgr->set_remote_settings(st);
        fx.mgr->connect_at_start();
        fx.until([&] { return fx.mgr->remote_status().kind == DebuggerManager::RemoteStatus::Kind::Failed; });
        fx.tick();
        auto* d = fx.win->findChild<RemoteTargetDialog*>();
        auto* host = d ? d->findChild<QLineEdit*>(QStringLiteral("remote.host")) : nullptr;
        const unsigned long long c0 = fx.dbg->time().master_cycle;
        for (int i = 0; i < 3; ++i) fx.tick();
        check("RTD-14", "connect_at_start() against a remote that refuses: the dialog opens with the reason and the address "
                        "filled in, and the local machine keeps running",
              d && d->isVisible() && host && host->text() == QLatin1String("10.1.2.3") &&
                  status_text(d).startsWith(QLatin1String("Failed: ")) && !fx.dbg->state().paused &&
                  fx.dbg->time().master_cycle > c0);
    }
    // RTD-16
    {
        struct Pauses : jnext::dbg::Listener {
            int n = 0;
            void on_paused(const jnext::dbg::PausedInfo&) override { ++n; }
            void on_resumed(jnext::dbg::ClientId) override {}
            void on_reset(jnext::dbg::ResetKind) override {}
            void on_frame_ended(uint32_t) override {}
            void on_subscriptions_changed(jnext::dbg::EventKindMask) override {}
            void on_exit_requested(int) override {}
            void on_log(jnext::dbg::LogLevel, const std::string&) override {}
        } pauses;
        Fix fx;
        RemoteTargetDialog* d = fx.dialog();
        button(d, "remoteConnectButton")->click();
        fx.until([&] { return fx.connected(); });
        fx.settle();
        DebuggerManager* rm = fx.mgr->remote_manager();
        bool ok = rm != nullptr;
        if (ok) {
            jnext::dbg::ClientInfo ci;
            ci.name = "rtd16";
            ci.kind = jnext::dbg::ClientKind::Test;
            const jnext::dbg::ClientId id = rm->backend().attach(ci).value;
            rm->backend().set_listener(id, &pauses);
            rm->on_run();                      // the remote runs (CMD_CONTINUE)
            for (int i = 0; i < 4; ++i) fx.tick();
            jnext::dbg::ClientInfo si;
            si.name = "server-side";
            si.kind = jnext::dbg::ClientKind::Test;
            const jnext::dbg::ClientId sid = fx.srv->dbg->attach(si).value;
            fx.srv->dbg->pause(sid);           // the served machine stops by itself
            fx.until([&] { return pauses.n > 0; }, 30);
            ok = pauses.n > 0;
        }
        check("RTD-16", "the manager pumps the remote facade every tick: a pause the served machine makes by itself "
                        "reaches a listener of the remote facade within 30 ticks",
              ok, "pauses=" + std::to_string(pauses.n));
    }
    // RTD-17
    {
        Fix fx;
        RemoteTargetDialog* d = fx.dialog();
        button(d, "remoteConnectButton")->click();
        fx.until([&] { return fx.connected(); });
        fx.settle();
        DebuggerWindow* w = fx.rw();
        check("RTD-17", "the remote window's Debug menu holds the one Remote Target... action (reachable from the remote window)",
              w && menu_has(w->menuBar(), QStringLiteral("Debug"), fx.mgr->remote_target_action()));
    }
    // RTD-18
    {
        MwFix mf;
        check("RTD-18", "the emulator window's Debug menu holds the Remote Target... action once the debugger exists",
              mf.mgr && menu_has(mf.mw->menuBar(), QStringLiteral("Debug"), mf.mgr->remote_target_action()));
    }
    // RTD-19
    {
        QFile::remove(g_tmp->filePath(QStringLiteral("jnext.conf")));
        bool connected = false;
        {
            MwFix mf;
            RemoteSettings st = mf.mgr->remote_settings();
            st.spec.port = 4444;
            mf.mgr->set_remote_settings(st);
            mf.mgr->connect_at_start();
            connected = mf.until([&] { return mf.connected(); });
        }
        QSettings conf(g_tmp->filePath(QStringLiteral("jnext.conf")), QSettings::IniFormat);
        check("RTD-19", "a --remote-target (start-up) connect does not write the remote.* values to jnext.conf",
              connected && !conf.contains(QStringLiteral("remote/port")) && !conf.contains(QStringLiteral("remote/host")));
    }
    // RTD-20
    {
        Fix fx(true);
        fx.script->silent = true;
        RemoteTargetDialog* d = fx.dialog();
        button(d, "remoteConnectButton")->click();
        for (int i = 0; i < 4; ++i) fx.tick();
        const bool pending = fx.mgr->remote_busy() && fx.mgr->remote_status().kind == DebuggerManager::RemoteStatus::Kind::Connecting &&
                             button(d, "remoteDisconnectButton")->isEnabled();
        button(d, "remoteDisconnectButton")->click();
        for (int i = 0; i < 10; ++i) fx.tick();
        check("RTD-20", "Disconnect while connecting cancels the pending connect: no session, \"Not connected\", Connect enabled again",
              pending && !fx.mgr->remote_busy() && status_text(d) == QLatin1String("Not connected") &&
                  button(d, "remoteConnectButton")->isEnabled(),
              status_text(d).toStdString());
    }
    // RTD-21
    {
        const QString dir = g_tmp->filePath(QStringLiteral("rtd21"));
        QDir().mkpath(dir);
        QFile mem(dir + QStringLiteral("/prog.Memory.txt"));
        bool wrote = mem.open(QIODevice::WriteOnly);
        if (wrote) mem.write("ACB5: ._FillScreen\n");
        mem.close();
        MwFix mf;
        AppConfigData cfg;   // what --set remote.program (merged) and Preferences Apply hand to apply_startup_config()
        cfg.remote_program = dir + QStringLiteral("/prog.nex");
        mf.mw->apply_startup_config(cfg);
        mf.mgr->show_remote_target_dialog();
        auto* d = mf.mw->findChild<RemoteTargetDialog*>();
        if (d) button(d, "remoteConnectButton")->click();
        mf.until([&] { return mf.connected(); });
        for (int i = 0; i < 20; ++i) { QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete); QApplication::processEvents(); }
        jnext::dbg::Debugger* b = mf.mgr->remote_backend();
        const auto name = b ? b->symbols().lookup(jnext::dbg::MemSpace::cpu(), 0xACB5) : std::nullopt;
        check("RTD-21", "remote.program reaches the manager through MainWindow::apply_startup_config() (the --set and Preferences "
                        "route): the symbols beside it load after a dialog connect",
              wrote && d && mf.connected() && name && *name == "FillScreen");
    }
    // RTD-15
    {
        const QString dir = g_tmp->filePath(QStringLiteral("rtd15"));
        QDir().mkpath(dir);
        QFile mem(dir + QStringLiteral("/prog.Memory.txt"));
        bool wrote = mem.open(QIODevice::WriteOnly);
        if (wrote) mem.write("ACB5: ._FillScreen\n7320: .core.__START_PROGRAM\n");
        mem.close();
        auto connect_with = [&](const QString& program) {
            Fix fx;
            fx.mgr->set_remote_program(program);
            RemoteTargetDialog* d = fx.dialog();
            button(d, "remoteConnectButton")->click();
            fx.until([&] { return fx.connected(); });
            fx.settle();
            jnext::dbg::Debugger* b = fx.mgr->remote_backend();
            const auto name = b ? b->symbols().lookup(jnext::dbg::MemSpace::cpu(), 0xACB5) : std::nullopt;
            const bool got = name && *name == "FillScreen";
            return std::make_pair(fx.connected(), got);
        };
        const auto with = connect_with(dir + QStringLiteral("/prog.nex"));
        const auto without = connect_with(QString());
        check("RTD-15", "remote.program: the symbols beside that program load into the remote window's backend after a "
                        "connect; with no program none are loaded",
              wrote && with.first && with.second && without.first && !without.second,
              "with=" + std::to_string(with.second) + " without=" + std::to_string(without.second));
    }
    // RTD-30
    {
        Fix fx;
        RemoteTargetDialog* d = fx.dialog();
        button(d, "remoteConnectButton")->click();
        fx.until([&] { return fx.connected(); });
        fx.settle();
        DebuggerWindow* w = fx.rw();
        QAction* act = fx.mgr->upload_action();
        fx.tick();
        const bool menu = w && act && menu_has(w->menuBar(), QStringLiteral("Debug"), act) && act->objectName() == QLatin1String("remoteUploadAction");
        const bool enabled = act && act->isEnabled();
        DebuggerWindow* local = fx.mgr->debugger_window_ptr();
        const bool not_local = !menu_has(fx.win->menuBar(), QStringLiteral("Debug"), act) &&
                               (!local || local == w || !menu_has(local->menuBar(), QStringLiteral("Debug"), act));
        fx.mgr->remote_manager()->on_run();
        fx.until([&] { return act && !act->isEnabled(); }, 20);
        const bool running = act && !act->isEnabled() && act->toolTip() == QLatin1String("the program is running: pause it first");
        fx.kill_server();
        fx.until([&] { return act && act->toolTip().startsWith(QLatin1String("link lost:")); }, 200);
        const bool lost = act && !act->isEnabled() && act->toolTip().startsWith(QLatin1String("link lost:"));
        check("RTD-30", "connected: the remote window's Debug menu holds remoteUploadAction, enabled; while the remote runs it is disabled with "
                        "the tooltip \"the program is running: pause it first\"; after the server end closes it is disabled with a "
                        "\"link lost:\" tooltip; the local windows' menus do not hold it",
              menu && enabled && not_local && running && lost,
              std::string("menu=") + std::to_string(menu) + " en=" + std::to_string(enabled) + " notlocal=" + std::to_string(not_local) +
                  " run=" + std::to_string(running) + " lost=" + std::to_string(lost) + " tip=" + (act ? act->toolTip().toStdString() : ""));
    }
    // RTD-31
    {
        const QString dir = g_tmp->filePath(QStringLiteral("rtd23"));
        QDir().mkpath(dir);
        QFile mem(dir + QStringLiteral("/prog.Memory.txt"));
        bool wrote = mem.open(QIODevice::WriteOnly);
        if (wrote) mem.write("8005: ._UploadedSymbol\n");
        mem.close();
        nexw::Spec spec;
        spec.pc = 0x8000;
        wrote = wrote && nexw::write((dir + QStringLiteral("/prog.nex")).toStdString(), spec);
        Fix fx;
        RemoteTargetDialog* d = fx.dialog();
        button(d, "remoteConnectButton")->click();
        fx.until([&] { return fx.connected(); });
        fx.settle();
        const bool up = fx.mgr->upload_remote_program(dir + QStringLiteral("/prog.nex"));
        jnext::dbg::Debugger* b = fx.mgr->remote_backend();
        const auto name = b ? b->symbols().lookup(jnext::dbg::MemSpace::cpu(), 0x8005) : std::nullopt;
        const QString msg = fx.win->statusBar() ? fx.win->statusBar()->currentMessage() : QString();
        check("RTD-31", "upload_remote_program() of a synthesised NEX (bank 2, PC $8000) with prog.Memory.txt beside it: true, the remote "
                        "facade's PC is $8000, a symbol of the Memory.txt resolves in the remote backend, the status bar starts \"Uploaded\"",
              wrote && up && b && b->registers().PC == 0x8000 && name && *name == "UploadedSymbol" && msg.startsWith(QLatin1String("Uploaded")),
              "up=" + std::to_string(up) + " pc=" + std::to_string(b ? b->registers().PC : 0) + " msg=" + msg.toStdString());
    }
    // RTD-32
    {
        const QString path = g_tmp->filePath(QStringLiteral("rtd24.nex"));
        nexw::Spec spec;
        spec.pc = 0;
        const bool wrote = nexw::write(path.toStdString(), spec);
        Fix fx;
        RemoteTargetDialog* d = fx.dialog();
        button(d, "remoteConnectButton")->click();
        fx.until([&] { return fx.connected(); });
        fx.settle();
        const std::size_t before = fx.sent.size();
        const bool up = fx.mgr->upload_remote_program(path);
        const QString msg = fx.win->statusBar() ? fx.win->statusBar()->currentMessage() : QString();
        check("RTD-32", "upload_remote_program() of a NEX whose PC is 0: false, no frame is sent, the status bar starts \"Upload failed:\" "
                        "and names \"no entry point\"",
              wrote && !up && fx.sent.size() == before && msg.startsWith(QLatin1String("Upload failed:")) &&
                  msg.contains(QLatin1String("no entry point")),
              msg.toStdString());
    }
    // RTD-33
    {
        Fix fx;
        RemoteTargetDialog* d = fx.dialog();
        button(d, "remoteConnectButton")->click();
        fx.until([&] { return fx.connected(); });
        fx.settle();
        DebuggerWindow* w = fx.rw();
        std::vector<accel::Accel> all;
        std::set<QString> scopes;
        if (w) accel::harvest_menu_bar(w->menuBar(), all, scopes);
        bool has_upload = false;
        for (const accel::Accel& a : all) has_upload = has_upload || (a.scope == QLatin1String("Debug") && accel::visible(a.label) == QLatin1String("Upload Program..."));
        const std::string bad = accel::collisions(all);
        check("RTD-33", "the remote window's menus after a connect (Upload Program... and Remote Target... added): no mnemonic is claimed twice "
                        "in any menu scope, and Upload Program... carries one",
              w && has_upload && bad.empty() && !scopes.empty(), bad);
    }
    // RTD-34
    {
        const QString dir = g_tmp->filePath(QStringLiteral("rtd34"));
        QDir().mkpath(dir);
        QFile sld(dir + QStringLiteral("/prog.sld"));   // a source map that is not one: rejected
        if (sld.open(QIODevice::WriteOnly)) sld.write("this is not an SLD file\n");
        sld.close();
        nexw::Spec spec;
        const bool wrote = nexw::write((dir + QStringLiteral("/prog.nex")).toStdString(), spec);
        Fix fx;
        RemoteTargetDialog* d = fx.dialog();
        button(d, "remoteConnectButton")->click();
        fx.until([&] { return fx.connected(); });
        fx.settle();
        const bool up = fx.mgr->upload_remote_program(dir + QStringLiteral("/prog.nex"));
        const QString msg = fx.win->statusBar() ? fx.win->statusBar()->currentMessage() : QString();
        check("RTD-34", "an upload whose source-map sidecar is rejected: the upload succeeds and the status bar then shows the sidecar's problem "
                        "(the report reaches the user)",
              wrote && up && msg.contains(QLatin1String("rejected")), msg.toStdString());
    }
    // RTD-35
    {
        const QString dir = g_tmp->filePath(QStringLiteral("rtd35"));
        QDir().mkpath(dir);
        nexw::Spec spec;
        const bool wrote = nexw::write((dir + QStringLiteral("/prog.nex")).toStdString(), spec);
        Fix fx;
        RemoteTargetDialog* d = fx.dialog();
        button(d, "remoteConnectButton")->click();
        fx.until([&] { return fx.connected(); });
        fx.settle();
        const bool up = fx.mgr->upload_remote_program(dir + QStringLiteral("/prog.nex"));
        const QString msg = fx.win->statusBar() ? fx.win->statusBar()->currentMessage() : QString();
        check("RTD-35", "the success message names the file and the pages written: \"Uploaded prog.nex (2 pages)\" for one 16K bank",
              wrote && up && msg == QLatin1String("Uploaded prog.nex (2 pages)"), msg.toStdString());
    }
    // RTD-37 / RTD-38: the failure wording, the dialog's and the main window's status bar
    {
        const std::uint16_t port = refused::dead_port();
        Fix fx;   // the real TcpLink, no link seam
        jnext::remote::dzrp::RemoteSeams real;
        real.session_token = TOKEN;
        fx.mgr->set_remote_seams_for_test(real);
        RemoteTargetDialog* d = fx.dialog();
        d->findChild<QSpinBox*>(QStringLiteral("remote.port"))->setValue(port);
        button(d, "remoteConnectButton")->click();
        for (int i = 0; i < 2000 && fx.mgr->remote_status().kind != DebuggerManager::RemoteStatus::Kind::Failed; ++i) {
            fx.tick();
            QThread::msleep(2);
        }
        const std::string want = "connect to tcp:127.0.0.1:" + std::to_string(port) + " failed: " + refused::text();
        check("RTD-37", "Connect to a port nothing listens on: the dialog reads \"Failed: connect to tcp:127.0.0.1:PORT failed: <system text>\" "
                        "and the main status bar \"Remote target: connect to ...\" with the same sentence, neither saying \"connect failed\"",
              port != 0 && status_text(d).toStdString() == "Failed: " + want &&
                  fx.win->statusBar()->currentMessage().toStdString() == "Remote target: " + want,
              status_text(d).toStdString() + " | " + fx.win->statusBar()->currentMessage().toStdString());
    }
    {
        // a reason that does not name the connect keeps the "connect failed:" context: a CSpect answer, and a server that refuses this process's own token
        Fix cs(true);
        RemoteTargetDialog* d1 = cs.dialog();
        button(d1, "remoteConnectButton")->click();
        cs.until([&] { return cs.mgr->remote_status().kind == DebuggerManager::RemoteStatus::Kind::Failed; });
        const QString m1 = cs.win->statusBar()->currentMessage();
        Fix tk;
        tk.token = "";
        tk.install_seams();
        RemoteTargetDialog* d2 = tk.dialog();
        button(d2, "remoteConnectButton")->click();
        tk.until([&] { return tk.mgr->remote_status().kind == DebuggerManager::RemoteStatus::Kind::Failed; });
        const QString m2 = tk.win->statusBar()->currentMessage();
        check("RTD-38", "a CSpect answer and the server's own-token refusal reach the main status bar as \"Remote target: connect failed: <reason>\"",
              m1.startsWith(QLatin1String("Remote target: connect failed: ")) && m1.contains(QLatin1String("CSpect")) &&
                  m2.startsWith(QLatin1String("Remote target: connect failed: ")) && m2.contains(QLatin1String("own DZRP server")),
              m1.toStdString() + " | " + m2.toStdString());
    }
    // RTD-36
    {
        const QString dir = g_tmp->filePath(QStringLiteral("rtd36"));
        QDir().mkpath(dir);
        nexw::Spec spec;
        spec.pc = 0x8000;
        const bool wrote = nexw::write((dir + QStringLiteral("/prog.nex")).toStdString(), spec);
        Fix fx;
        RemoteTargetDialog* d = fx.dialog();
        button(d, "remoteConnectButton")->click();
        fx.until([&] { return fx.connected(); });
        fx.settle();
        DebuggerWindow* w = fx.rw();
        DisasmPanel* dp = w ? w->disasm_panel() : nullptr;
        const uint16_t before = dp ? dp->view_address() : 0xFFFF;
        const bool up = fx.mgr->upload_remote_program(dir + QStringLiteral("/prog.nex"));
        const uint16_t after = dp ? dp->view_address() : 0xFFFF;
        if (dp) dp->activate_follow_pc();
        const uint16_t go_to_pc = dp ? dp->view_address() : 0xFFFE;
        check("RTD-36", "an upload to the stopped remote (PC $0000 -> $8000, no pause edge): the remote Disassembly's view equals Go to PC's and is not the old one",
              wrote && up && dp && after == go_to_pc && after != before,
              "before=" + std::to_string(before) + " after=" + std::to_string(after) + " goto=" + std::to_string(go_to_pc));
    }
    // RTD-22..26: bytes a lost session left in a dezogif_ng stub are offered back on the next connect, never written unasked
    {
        using jnext::remote::dzrp::DzrpTarget;
        const DzrpTarget::LeftPatch lp{0x8003, 4, 0x32, true};
        // the stub: a scripted dezogif_ng over a real machine (the Stage A fake), reached through a RemoteSession
        auto seed = [&](StubFix& st) {
            DzrpTarget::seed_leftover_for_test(st.t()->info().link, {lp});
            st.f.poke(0x8003, 0xC7);
            st.sent.clear();
        };
        {   // RTD-22: No writes nothing and forgets the list
            StubFix st;
            QMainWindow win;
            seed(st);
            const std::string key = st.t()->info().link;
            const bool asked = with_message_box(QMessageBox::No, [&]() { offer_leftover(&win, *st.t()); });
            check("RTD-22", "the question about bytes a lost session left in a dezogif_ng stub appears; answering No writes "
                            "nothing (no CMD_RESTORE_MEM, the byte still reads 0xC7), says nothing was restored and forgets the list",
                  asked && st.f.peek(0x8003) == 0xC7 && count_id(st.sent, CMD_RESTORE_MEM) == 0 &&
                      DzrpTarget::leftover_for_test(key) == 0 &&
                      !win.statusBar()->currentMessage().contains(QLatin1String("restored")),
                  "asked=" + std::to_string(asked));
        }
        {   // RTD-24: Yes writes the original back with one CMD 14, says so, and spends the list
            StubFix st;
            QMainWindow win;
            seed(st);
            const std::string key = st.t()->info().link;
            const bool asked = with_message_box(QMessageBox::Yes, [&]() { offer_leftover(&win, *st.t()); });
            check("RTD-24", "answering Yes puts the original byte back with one CMD_RESTORE_MEM, the status bar says restored 1 of 1 "
                            "and the list is spent",
                  asked && st.f.peek(0x8003) == 0x32 && count_id(st.sent, CMD_RESTORE_MEM) == 1 &&
                      DzrpTarget::leftover_for_test(key) == 0 &&
                      win.statusBar()->currentMessage().contains(QLatin1String("restored 1 of 1")),
                  win.statusBar()->currentMessage().toStdString());
        }
        {   // RTD-25: with no window nothing is restored: the bytes are named in the log and the list is kept
            StubFix st;
            seed(st);
            const std::string key = st.t()->info().link;
            static QStringList warned;
            warned.clear();
            const QtMessageHandler old = qInstallMessageHandler(
                [](QtMsgType, const QMessageLogContext&, const QString& m) { warned << m; });
            offer_leftover(nullptr, *st.t());
            qInstallMessageHandler(old);
            check("RTD-25", "with no window the leftover bytes are never restored: no CMD_RESTORE_MEM, the byte still reads 0xC7, "
                            "the list is kept and the warning names the byte",
                  count_id(st.sent, CMD_RESTORE_MEM) == 0 && st.f.peek(0x8003) == 0xC7 &&
                      DzrpTarget::leftover_for_test(key) == 1 && warned.join(QLatin1Char('\n')).contains(QLatin1String("0x8003 (page 4)")),
                  warned.join(QLatin1Char('|')).toStdString());
            DzrpTarget::seed_leftover_for_test(key, {});
        }
        {   // RTD-27: the session was replaced while the box was open: the answer is dropped, nothing is written
            StubFix st;
            QMainWindow win;
            seed(st);
            const std::string key = st.t()->info().link;
            const bool asked = with_message_box(QMessageBox::Yes, [&]() { offer_leftover(&win, *st.t(), [] { return false; }); });
            check("RTD-27", "a Yes given after the session was replaced (the callback says it is no longer current) writes nothing "
                            "and keeps the list",
                  asked && st.f.peek(0x8003) == 0xC7 && count_id(st.sent, CMD_RESTORE_MEM) == 0 &&
                      DzrpTarget::leftover_for_test(key) == 1);
            DzrpTarget::seed_leftover_for_test(key, {});
        }
        {   // RTD-39: a dezogif_ng stub with no program loaded (Core not known): the log's "window on" line claims no PC
            auto ring = std::make_shared<spdlog::sinks::ringbuffer_sink_mt>(1024);
            Log::debugger()->sinks().push_back(ring);
            jnext::remote::test::FakeDezogif f;
            Fix                              fx(true);
            StubService                      svc(&f);
            fx.stub = &f;
            fx.dbg->add_service(svc);
            RemoteTargetDialog* d = fx.dialog();
            button(d, "remoteConnectButton")->click();
            fx.until([&] { return fx.connected(); });
            fx.settle();
            int unknown = 0, claimed = 0;
            std::string line;
            for (const auto& l : ring->last_formatted())
                if (l.find("remote target: window on") != std::string::npos) {
                    line = l;
                    if (l.find(", paused, registers not known: no program loaded: upload one") != std::string::npos) ++unknown;
                    if (l.find("paused at $") != std::string::npos) ++claimed;
                }
            fx.mgr->disconnect_remote();
            fx.settle();
            auto& sk = Log::debugger()->sinks();
            sk.erase(std::remove(sk.begin(), sk.end(), ring), sk.end());
            check("RTD-39", "connecting to a dezogif_ng stub with no program loaded: the \"window on\" log line says \"paused, registers not known: "
                            "no program loaded: upload one\" and never \"paused at $0000\"",
                  unknown == 1 && claimed == 0, line);
        }
        {   // RTD-28 / RTD-29: the same question through the MANAGER's connect path, over a stub behind a memory link
            jnext::remote::test::FakeDezogif f;
            Fix                              fx(true);
            StubService                      svc(&f);
            fx.stub = &f;
            fx.dbg->add_service(svc);
            RemoteTargetDialog* d = fx.dialog();
            button(d, "remoteConnectButton")->click();
            fx.until([&] { return fx.connected(); });
            fx.settle();
            const std::string key = fx.mgr->remote_backend()->target_info().link;
            fx.mgr->disconnect_remote();
            fx.settle();
            auto connect_answering = [&](QMessageBox::StandardButton b, const std::function<void()>& in_box, int& boxes) {
                QTimer timer;
                bool   done = false;
                QObject::connect(&timer, &QTimer::timeout, [&]() {
                    auto* mb = qobject_cast<QMessageBox*>(QApplication::activeModalWidget());
                    if (!mb) return;
                    ++boxes;
                    if (in_box && !done) in_box();
                    done = true;
                    if (QAbstractButton* bt = mb->button(b)) bt->click(); else mb->done(b);
                });
                timer.start(1);
                button(d, "remoteConnectButton")->click();
                fx.until([&] { return fx.connected() || boxes > 0; });
                fx.settle();
                timer.stop();
            };
            // RTD-28: Yes through the manager puts the byte back with exactly one CMD_RESTORE_MEM
            DzrpTarget::seed_leftover_for_test(key, {lp});
            f.poke(0x8003, 0xC7);
            fx.sent.clear();
            int boxes = 0;
            connect_answering(QMessageBox::Yes, nullptr, boxes);
            check("RTD-28", "a connect through the manager to a dezogif_ng stub that holds bytes a lost session left asks once; Yes "
                            "puts the original back with exactly one CMD_RESTORE_MEM and the status bar says restored 1 of 1",
                  boxes == 1 && fx.connected() && f.peek(0x8003) == 0x32 && count_id(fx.sent, CMD_RESTORE_MEM) == 1 &&
                      DzrpTarget::leftover_for_test(key) == 0 &&
                      fx.win->statusBar()->currentMessage().contains(QLatin1String("restored 1 of 1")),
                  "boxes=" + std::to_string(boxes) + " " + fx.win->statusBar()->currentMessage().toStdString());
            // RTD-29: the session is ended while the box is open: the Yes writes nothing and the list is kept
            fx.mgr->disconnect_remote();
            fx.settle();
            DzrpTarget::seed_leftover_for_test(key, {lp});
            f.poke(0x8003, 0xC7);
            fx.sent.clear();
            int boxes2 = 0;
            connect_answering(QMessageBox::Yes, [&]() { fx.mgr->disconnect_remote(); }, boxes2);
            check("RTD-29", "the session ended while the question was open: the Yes writes nothing (no CMD_RESTORE_MEM, the byte "
                            "still reads 0xC7) and the list is kept",
                  boxes2 == 1 && f.peek(0x8003) == 0xC7 && count_id(fx.sent, CMD_RESTORE_MEM) == 0 &&
                      DzrpTarget::leftover_for_test(key) == 1,
                  "boxes=" + std::to_string(boxes2));
            DzrpTarget::seed_leftover_for_test(key, {});
            fx.mgr->disconnect_remote();
            fx.settle();
            fx.dbg->remove_service(svc);
        }
        {   // RTD-COST-01 / RTD-COST-03: what the window asks of a dezogif_ng stub at a stop, and what showing a tab asks
            // ORACLE. DZRP 2.1.0: CMD_GET_TBBLUE_REG is one command per NextREG, 7 ms each on a KS2 (1.86 s for the 256 of the NextREG panel).
            // The stub's own NextREGs (the machine behind the fake) are the values the panel must show once it is on show.
            jnext::remote::test::FakeDezogif f;
            Fix                              fx(true);
            StubService                      svc(&f);
            fx.stub = &f;
            fx.dbg->add_service(svc);
            RemoteTargetDialog* d = fx.dialog();
            fx.sent.clear();
            button(d, "remoteConnectButton")->click();
            fx.until([&] { return fx.connected(); });
            fx.settle();
            DebuggerWindow* w = fx.rw();
            const int nr = count_id(fx.sent, CMD_GET_TBBLUE_REG);
            std::map<int, int> hist;
            for (int i : fx.sent) ++hist[i];
            std::string ids;
            for (const auto& h : hist) ids += std::to_string(h.first) + "x" + std::to_string(h.second) + " ";
            const bool nr_hidden = w && w->nextreg_panel() && !w->panel_on_show(w->nextreg_panel());
            check("RTD-COST-01", "default layout, a dezogif_ng stub: the refresh of the window at the connect asks for no NextREG while the NextREG tab is not "
                                 "on show, and no sprite or call-stack read for a hidden tab (the census is pinned)",
                  w && w->isVisible() && nr_hidden && nr == 0 && ids == "1x1 3x1 8x1 ", "hidden " + std::to_string(nr_hidden) + " nr " + std::to_string(nr) + " " + ids);
            // RTD-COST-03 / RTD-COST-04: showing the NextREG tab reads the rows on screen, with the stub's values; scrolling reads the rows that
            // come into view; the tab hidden again reads none
            // ORACLE. The machine behind the fake (its NextREG values) and DZRP 2.1.0 (one CMD_GET_TBBLUE_REG per register).
            bool vals = false, stop_after = false, scrolled = false;
            int shown_reads = -1, scroll_reads = -1;
            QTableWidget* tbl = w && w->nextreg_panel() ? w->nextreg_panel()->findChild<QTableWidget*>() : nullptr;
            const auto cell_is_stub = [&](int row) {
                return tbl && tbl->item(row, 2) &&
                       tbl->item(row, 2)->text() == QString::asprintf("%02X", f.emu().nextreg().peek(static_cast<std::uint8_t>(row)));
            };
            if (tbl) {
                fx.sent.clear();
                put_on_show(w, w->nextreg_panel());
                fx.until([&] { return count_id(fx.sent, CMD_GET_TBBLUE_REG) >= 1; }, 40);
                fx.settle();
                shown_reads = count_id(fx.sent, CMD_GET_TBBLUE_REG);
                const int first = tbl->rowAt(0), last = tbl->rowAt(tbl->viewport()->height() - 1);
                vals = w->panel_on_show(w->nextreg_panel()) && first == 0 && last > 0;
                for (int r = first; r >= 0 && r <= last; ++r) vals = vals && cell_is_stub(r);
                fx.sent.clear();
                tbl->scrollToItem(tbl->item(0x7F, 2), QAbstractItemView::PositionAtTop);
                fx.settle();
                scroll_reads = count_id(fx.sent, CMD_GET_TBBLUE_REG);
                scrolled = cell_is_stub(0x7F);
                for (QDockWidget* dk : w->findChildren<QDockWidget*>())
                    if (dk->widget() == w->nextreg_panel()) dk->hide();   // the tab closed: not on show
                fx.settle();
                fx.sent.clear();
                w->refresh_panels();
                stop_after = !w->panel_on_show(w->nextreg_panel()) && count_id(fx.sent, CMD_GET_TBBLUE_REG) == 0;
            }
            check("RTD-COST-03", "showing the NextREG tab after the connect reads only the rows on screen (1 to 64 CMD_GET_TBBLUE_REG, not 256) and they show the stub's values; "
                                 "a refresh with the tab hidden again reads none",
                  vals && shown_reads >= 1 && shown_reads <= 64 && stop_after,
                  "reads " + std::to_string(shown_reads) + " on " + std::to_string(vals) + " off " + std::to_string(stop_after));
            check("RTD-COST-04", "scrolling the NextREG table to NR 0x7F reads the rows that came into view (1 to 64 commands) and NR 0x7F shows the stub's value",
                  scrolled && scroll_reads >= 1 && scroll_reads <= 64, "reads " + std::to_string(scroll_reads) + " shown " + std::to_string(scrolled));
            fx.mgr->disconnect_remote();
            fx.settle();
            fx.dbg->remove_service(svc);
        }
        {   // RTD-23 and RTD-26: a connect to a jnext asks nothing, with an empty list and with a stale one (which is kept)
            Fix fx;
            RemoteTargetDialog* d = fx.dialog();
            button(d, "remoteConnectButton")->click();
            fx.until([&] { return fx.connected(); });
            fx.settle();
            const std::string key = fx.mgr->remote_backend()->target_info().link;
            fx.mgr->disconnect_remote();
            fx.settle();
            DzrpTarget::seed_leftover_for_test(key, {});
            const bool asked_empty = with_message_box(QMessageBox::No, [&]() {
                button(d, "remoteConnectButton")->click();
                fx.until([&] { return fx.connected(); });
            });
            const bool up2 = fx.connected();
            fx.mgr->disconnect_remote();
            fx.settle();
            DzrpTarget::seed_leftover_for_test(key, {lp});
            const bool asked_stale = with_message_box(QMessageBox::No, [&]() {
                button(d, "remoteConnectButton")->click();
                fx.until([&] { return fx.connected(); });
            });
            fx.settle();
            check("RTD-23", "a connect with nothing left behind asks nothing", up2 && !asked_empty);
            check("RTD-26", "a jnext served at an address where a stub left bytes gets no question and the list is kept",
                  fx.connected() && !asked_stale && DzrpTarget::leftover_for_test(key) == 1);
            DzrpTarget::seed_leftover_for_test(key, {});
        }
    }
}

}  // namespace

int main(int argc, char** argv) {
    std::setvbuf(stdout, nullptr, _IONBF, 0);   // a crash must not eat the rows already reported
    qputenv("QT_QPA_PLATFORM", "offscreen");
    QTemporaryDir cfg;
    if (!cfg.isValid()) {
        std::printf("  FAIL: could not create a temporary directory\n");
        std::printf("Total:    0  Passed:    0  Failed:    1  Skipped:    0\n");
        return 1;
    }
    g_tmp = &cfg;
    qputenv("JNEXT_CONFIG_DIR", cfg.path().toUtf8());
    qputenv("XDG_CONFIG_HOME", cfg.filePath(QStringLiteral("xdg-config")).toUtf8());
    QApplication app(argc, argv);
    rows();
    std::printf("\n=====================================\n");
    std::printf("Total: %4d  Passed: %4d  Failed: %4d  Skipped:    0\n", g_total, g_pass, g_fail);
    return g_fail > 0 ? 1 : 0;
}
