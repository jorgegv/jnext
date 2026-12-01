#include "debugger/debugger_manager.h"
#include "gui/host_shortcuts.h"   // GH #403
#include "debugger/script_panel.h"
#include "debugger/debugger_window.h"
#include "debugger/source_panel.h"
#include "debugger/cpu_panel.h"
#include "debugger/disasm_panel.h"
#include "debugger/watch_panel.h"
#include "debugger/breakpoint_panel.h"
#include "debugger/breakpoint_model.h"
#include "debugger/stack_panel.h"
#include "debugger/callstack_panel.h"
#include "debugger/variables_panel.h"
#include "debugger/nextreg_panel.h"
#include "debugger/audio_panel.h"
#include "debugger/memory_panel.h"
#include "debugger/video_panel.h"
#include "debugger/remote_target_dialog.h"
#include "debugger/capability_gate.h"
#include "remote/client_link.h"
#include "remote/dzrp/nex_upload.h"
#include "toolbar_icons/toolbar_icons.h"

#include <QApplication>
#include <QMainWindow>
#include <QMenuBar>
#include <QToolBar>
#include <QAction>
#include <QStyle>
#include <QTimer>
#include <QEvent>
#include <QCoreApplication>
#include <QFileDialog>
#include <QFile>
#include <QFileInfo>
#include <QSaveFile>
#include <QMessageBox>
#include <QStatusBar>

namespace {
// The reason a loader gave for refusing a file (empty when it only could not open
// it), set off from the message above it.
QString load_failure_reason(const std::string& why) {
    return why.empty() ? QString() : QStringLiteral("\n\n") + QString::fromStdString(why);
}
}  // namespace

DebuggerManager::DebuggerManager(QMainWindow* main_window, jnext::dbg::Debugger& dbg,
                                 QObject* parent, Role role)
    : QObject(parent)
    , main_window_(main_window)
    , dbg_(dbg)
{
    role_ = role;
    // Start with debugger DISABLED — no performance impact: no ARMING client
    // is attached until the window opens (attach_backend()). The breakpoints'
    // owner is attached now, for the manager's lifetime, and arms nothing
    // (REQ-qt-32; GH #278 WP4c).
    bp_model_ = new BreakpointModel(dbg_, this);

    // Watch main window move/resize to keep debugger sticky.
    main_window_->installEventFilter(this);

    // Find the "Debugger" action in the View menu (created by MainWindow). A session manager leaves it,
    // and the toolbar, to the primary one.
    QMenuBar* bar = main_window_->menuBar();
    for (QAction* menu_action : bar->actions()) {
        if (role_ == Role::Session) break;
        if (menu_action->menu()) {
            for (QAction* a : menu_action->menu()->actions()) {
                if (a->text().contains("Debugger", Qt::CaseInsensitive) && a->isCheckable()) {
                    enable_action_ = a;
                    break;
                }
            }
        }
        if (enable_action_) break;
    }

    if (enable_action_) {
        connect(enable_action_, &QAction::triggered, this, [this](bool checked) {
            set_enabled(checked);
        });
    }

    if (role_ == Role::Primary) create_debug_toolbar();

    if (role_ == Role::Primary) {
        // GH #517: Debug > Remote Target..., ONE action shared by every Debug menu.
        remote_target_action_ = new QAction(tr("Re&mote Target..."), this);
        remote_target_action_->setToolTip(tr("Open the debugger on another JNEXT over DZRP"));
        connect(remote_target_action_, &QAction::triggered, this, [this]() { show_remote_target_dialog(); });
        // GH #523: Debug > Upload Program..., in the REMOTE window's Debug menu (added at connect).
        upload_action_ = new QAction(tr("Upload Pro&gram..."), this);
        upload_action_->setObjectName(QStringLiteral("remoteUploadAction"));
        upload_action_->setEnabled(false);
        connect(upload_action_, &QAction::triggered, this, [this]() {
            const QString start = remote_program_.isEmpty() ? QString() : QFileInfo(remote_program_).absolutePath();
            const QString path = QFileDialog::getOpenFileName(main_window_, tr("Upload Program"), start,
                                                              tr("NEX files (*.nex)"));
            if (!path.isEmpty()) upload_remote_program(path);
        });
        // Ending a session is ONE rule: every show_local() retires the session on show; its target is destroyed
        // when the facade that used it is gone (remote_released()), never before.
        connect(this, &DebuggerManager::target_changed, this, [this](bool remote) {
            if (remote) return;
            if (shown_) retiring_.push_back(std::move(shown_));
            lost_noted_ = false;
            set_status_(RemoteStatus::Kind::Idle, tr("Not connected"));
        });
        connect(this, &DebuggerManager::remote_released, this, [this]() {
            if (!retiring_.empty()) retiring_.pop_front();
        });
    }
}

DebuggerManager::~DebuggerManager() {
    // GH #517: a remote window still alive (a quit with no event loop left to run its deleteLater) goes first,
    // synchronously, and with it the facade; only then the sessions whose targets it used.
    // oldest ended session first (each release retires the oldest target), the live one last
    for (const QPointer<QObject>& e : ending_sessions_)
        if (e) delete e.data();
    if (remote_session_) delete remote_session_.data();
    shown_.reset();
    retiring_.clear();
    pending_.reset();
    // A manager destroyed with its window open (the app tearing down without a
    // close) must not leave a client attached to a backend that outlives it.
    detach_backend();
}

// ---------------------------------------------------------------------------
// The attach policy and the pause-state presentation
// ---------------------------------------------------------------------------

void DebuggerManager::attach_backend() {
    if (client_ != jnext::dbg::CLIENT_NONE) return;
    // SES-01 — the attach arms the machine (§5: armed = attached || persistent)
    // and switches the step machinery on (§4.1 `attached`); SES-05 — the live
    // raster switches the render hint and the raster walk on. Together they are
    // exactly what `DebugState::set_active(true)` switched on before WP2.
    const auto r = dbg_.attach(jnext::dbg::ClientInfo{"Qt GUI", jnext::dbg::ClientKind::Gui});
    client_ = r.value;
    dbg_.set_listener(client_, this);
    // GH #498 - the live raster and call tracking are asked for by apply_data_needs(), once
    // the window exists, and only while a panel on show needs them. INS-12: through the
    // backend a request is also re-applied across a cold boot (CTL-12 rule 2).
    call_stack_requested_ = false;
    audio_scope_requested_ = false;
    raster_requested_ = false;
    audio_log_requested_ = false;
    set_panels_client();
}

void DebuggerManager::apply_data_needs() {
    if (client_ == jnext::dbg::CLIENT_NONE) return;
    DebuggerWindow* w = debugger_window_;
    const bool open = enabled_ && w;
    const bool want_cs = open && (w->panel_on_show(w->callstack_panel()) ||
                                  w->panel_on_show(w->variables_panel()) || source_step_in_flight_);
    const bool want_raster = open && w->panel_on_show(w->video_panel());
    // GH #536 - the source tap runs only while the Audio panel is on show with its Scopes tab current,
    // and only when the mixer runs at all (the backend refuses a request under --silent).
    const bool want_scope = open && w->panel_on_show(w->audio_panel()) && w->audio_panel()->scopes_on_show() &&
                            dbg_.audio_state().host.synthesis_on;
    if (want_scope != audio_scope_requested_) {
        audio_scope_requested_ = want_scope;
        dbg_.set_audio_scope_enabled(client_, want_scope);
    }
    // GH #531: the audio write log is recorded only while the Audio panel's Log tab is the one on show;
    // GH #537: also while DAC & Beeper is (its Sample stream is computed from the log), and (GH #534) while
    // its Tracker tab is (it groups the same log). One request bit, so switching between them does not free the ring.
    const bool want_log = open && w->audio_panel() && w->panel_on_show(w->audio_panel()) &&
                          (w->audio_panel()->log_on_show() || w->audio_panel()->dac_on_show() ||
                           w->audio_panel()->tracker_on_show());
    if (want_cs != call_stack_requested_) {
        call_stack_requested_ = want_cs;
        dbg_.set_call_stack_enabled(client_, want_cs);
    }
    if (want_raster != raster_requested_) {
        raster_requested_ = want_raster;
        dbg_.set_live_raster(client_, want_raster);
    }
    if (want_log != audio_log_requested_) {
        audio_log_requested_ = want_log;
        dbg_.set_audio_log_enabled(client_, want_log);
    }
}

void DebuggerManager::detach_backend() {
    if (client_ == jnext::dbg::CLIENT_NONE) return;
    dbg_.set_call_stack_enabled(client_, false);
    dbg_.set_audio_scope_enabled(client_, false);
    // SES-01 — removes this client's subscriptions (a Step Over or Run to Here
    // target still in flight goes with the window) and its live-raster request.
    // It resumes nothing here: set_enabled(false) has already resumed a paused
    // machine, whoever paused it, before it gets here.
    dbg_.set_listener(client_, nullptr);
    dbg_.detach(client_);
    client_ = jnext::dbg::CLIENT_NONE;
    set_panels_client();
}

void DebuggerManager::set_panels_paused(bool paused) {
    if (!debugger_window_) return;
    if (debugger_window_->disasm_panel())
        debugger_window_->disasm_panel()->set_paused(paused);
    if (debugger_window_->cpu_panel())
        debugger_window_->cpu_panel()->set_paused(paused);
    if (debugger_window_->stack_panel())
        debugger_window_->stack_panel()->set_paused(paused);
    if (debugger_window_->callstack_panel())
        debugger_window_->callstack_panel()->set_paused(paused);
    if (debugger_window_->variables_panel())
        debugger_window_->variables_panel()->set_paused(paused);
    if (debugger_window_->watch_panel())
        debugger_window_->watch_panel()->set_paused(paused);
}

void DebuggerManager::set_panels_client() {
    if (!debugger_window_) return;
    if (auto* p = debugger_window_->nextreg_panel()) p->set_client(client_);
    if (auto* p = debugger_window_->audio_panel())   p->set_client(client_);
    if (auto* p = debugger_window_->memory_panel())  p->set_client(client_);
    if (auto* p = debugger_window_->variables_panel()) p->set_client(client_);   // GH #437: an edit is logged as the window's client
    if (auto* p = debugger_window_->cpu_panel())       p->set_client(client_);   // GH #368: so is a register edit
}

void DebuggerManager::apply_pause_state(bool paused) {
    shown_paused_ = paused;
    set_panels_paused(paused);
    if (paused) {
        emit this->paused();
        if (debugger_window_) {
            debugger_window_->activate_follow_pc();
            refresh_window();
        }
    } else {
        emit resumed();
    }
    update_actions();
}

bool DebuggerManager::eventFilter(QObject* obj, QEvent* event) {
    // GH #428 — host input anywhere in the app (installed on qApp while the
    // debugger is enabled). MouseMove is deliberately not counted: hover and
    // Kempston mouse capture must not redraw a paused window.
    switch (event->type()) {
    case QEvent::KeyPress:
    case QEvent::KeyRelease:
    case QEvent::ShortcutOverride:   // a shortcut consumes the KeyPress itself
    case QEvent::Shortcut:
    case QEvent::MouseButtonPress:
    case QEvent::MouseButtonRelease:
    case QEvent::MouseButtonDblClick:
    case QEvent::Wheel:
        ++input_epoch_;
        break;
    default:
        break;
    }
    if (obj == main_window_) {
        if (event->type() == QEvent::Move || event->type() == QEvent::Resize) {
            reposition_debugger_window();
        }
    }
    return QObject::eventFilter(obj, event);
}

void DebuggerManager::reposition_debugger_window() {
    if (!debugger_window_ || !debugger_window_->isVisible())
        return;
    debugger_window_->position_next_to(main_window_);
}

// ---------------------------------------------------------------------------
// Enable / Disable
// ---------------------------------------------------------------------------

void DebuggerManager::open_window_() {
    // Activate debug checks in the hot loop.
    attach_backend();

    // Create the debugger window lazily.
    ensure_window();
    // A kept window takes over what another window (the remote session's) saved meanwhile.
    debugger_window_->adopt_saved_settings();
    // The listener is not installed while the window is closed, so a cold
    // boot then was never pushed: counting starts when the window opens.
    restart_tstate_count();
    debugger_window_->show();
    debugger_window_->raise();
    debugger_window_->activateWindow();
    apply_data_needs();   // GH #498: the window is on show now

    // Position after show - some window managers ignore move() before show().
    // Use a short timer to let the WM finish placing the window first.
    debugger_window_->position_next_to(main_window_);
    QTimer::singleShot(50, this, [this]() {
        if (debugger_window_ && debugger_window_->isVisible())
            debugger_window_->position_next_to(main_window_);
    });

    // Seed the panel paused state from the machine's. Deliberately NOT
    // apply_pause_state(): a pause already in force gets the full
    // pause-edge sequence from the next check_breakpoint_hit(), exactly as
    // before (shown_paused_ is false while the window is closed).
    set_panels_paused(dbg_.state().paused);

    // Refresh panels immediately.
    last_stamp_valid_ = false;
    refresh_window();
    qApp->installEventFilter(this);   // GH #428: the input epoch
}

bool DebuggerManager::set_enabled(bool enabled, bool prompt_on_corrupt) {
    if (enabled_ == enabled)
        return true;   // already in the requested state

    // Epic #486 R1.4: closing (or quitting with) a remote shown ends its session first; the local debugger
    // is then disabled as below. Opening while a remote is shown shows it again.
    if (!enabled && remote_mgr_) end_remote_(false, /*disable_local=*/false);
    if (enabled && remote_mgr_) return true;

    enabled_ = enabled;

    if (enabled) {
        open_window_();
    } else {
        // Resume if paused, then deactivate.
        if (dbg_.state().paused) {
            // Task 60e: disabling the debugger auto-resumes — route it through
            // the same corruption gate. If the user declines, abort the disable
            // and keep the debugger enabled + paused so they can reset. enabled_
            // was already flipped to false above (and Qt flips the checkable
            // action to unchecked BEFORE emitting triggered()), so restore both
            // the state and every UI affordance, then report the decline so
            // callers (both closeEvents) don't hide/close a still-live debugger.
            //
            // Task 60f: the app-quit path passes prompt_on_corrupt=false — the
            // machine is being destroyed, so the gate does not apply and the
            // disable proceeds unconditionally (never returns false).
            if (prompt_on_corrupt && !confirm_resume_if_corrupt()) {
                enabled_ = true;
                if (enable_action_)
                    enable_action_->setChecked(true);
                update_actions();
                emit enabled_changed(true);   // re-check the toolbar Debug button
                return false;
            }
            if (!prompt_on_corrupt) {
                // Task 60f — the app-quit path is not gated (see the header):
                // the machine is about to be destroyed. The backend's run()
                // refuses an unacknowledged corruption (CTL-11), so the quit
                // path acknowledges it without asking — the resume it has always
                // done still happens, and nothing survives to be protected.
                if (const auto inc = dbg_.resume_blocked_by_corruption())
                    dbg_.acknowledge_corruption(inc->generation);
            }
            // Whoever paused it — this window, a breakpoint, the magic
            // breakpoint, another client: closing the debugger resumes the
            // machine, as it always has.
            dbg_.run(client_);
            shown_paused_ = false;
            emit resumed();
        }
        shown_paused_ = false;
        qApp->removeEventFilter(this);

        // GH #278 WP4c — nothing else to clear. The legacy `active()` bit this
        // used to clear (set by the magic-breakpoint hook and, before WP3, by
        // the rewind paths) is retired: a magic stop now holds the machine only
        // until the resume above releases it (DebugState's magic hold), so the
        // detach leaves the machine unarmed — PBPUI-09.
        detach_backend();

        if (debugger_window_) {
            debugger_window_->save_position();
            debugger_window_->hide();
        }
    }

    // Sync the menu checkmark.
    if (enable_action_)
        enable_action_->setChecked(enabled);

    update_actions();
    emit enabled_changed(enabled);
    return true;
}

void DebuggerManager::set_keymap(const jnext::dbgkeys::Keymap& km) {
    keymap_ = km;
    if (remote_mgr_) remote_mgr_->set_keymap(km);
    if (debugger_window_)
        debugger_window_->set_keymap(km);
}

void DebuggerManager::set_reload_action(QAction* host) {
    reload_action_ = host;
    if (debugger_window_)
        debugger_window_->set_reload_source(host);
}

QStringList DebuggerManager::source_dirs() const {
    QStringList all;
    for (const QStringList* list : {&configured_source_dirs_, &located_source_dirs_})
        for (const QString& d : *list)
            if (!d.isEmpty() && !all.contains(d)) all << d;
    return all;
}

void DebuggerManager::push_source_dirs(bool log) {
    std::vector<std::string> dirs;
    for (const QString& d : source_dirs()) dirs.push_back(d.toStdString());
    if (debugger_window_ && debugger_window_->source_panel())
        debugger_window_->source_panel()->set_search_dirs(dirs);
    if (log) emit source_dirs_changed(source_dirs());
}

void DebuggerManager::set_source_dirs(const QStringList& configured) {
    const QStringList before = source_dirs();
    configured_source_dirs_ = configured;
    if (remote_mgr_) remote_mgr_->set_source_dirs(configured);
    if (source_dirs() != before) push_source_dirs(true);
}

bool DebuggerManager::saved_attach() const {
    return DebuggerWindow::read_saved_attach();   // the file: every window writes its toggles at once
}

void DebuggerManager::set_saved_attach(bool on) {
    if (remote_mgr_) remote_mgr_->set_saved_attach(on);   // the window on screen
    if (debugger_window_) debugger_window_->set_attach_enabled(on);
    else {
        // A change made in the dialog takes over from a run's `--set debugger.attached=`.
        DebuggerWindow::write_saved_attach(on);
        attach_override_.reset();
    }
}

void DebuggerManager::set_source_scheme(SourceScheme scheme) {
    source_scheme_ = scheme;
    if (remote_mgr_) remote_mgr_->set_source_scheme(scheme);
    if (debugger_window_ && debugger_window_->source_panel())
        debugger_window_->source_panel()->set_colour_scheme(scheme);
}

void DebuggerManager::on_source_dir_located(const QString& dir) {
    if (dir.isEmpty() || located_source_dirs_.contains(dir)) return;
    located_source_dirs_ << dir;
    push_source_dirs(true);
}

// ---------------------------------------------------------------------------
// Epic #486 R1.4: one session per facade, one window per session, one shown
// ---------------------------------------------------------------------------

namespace {

/// Everything a remote session holds, destroyed in the order that keeps each user of the facade ahead of
/// it: the window, then the manager (its breakpoint model), then the facade. It is deleted with
/// deleteLater(), so ending a session from the window's own slot is safe, and it announces
/// remote_released() last, when nothing can reach the target any more.
class RemoteSession : public QObject {
public:
    RemoteSession(DebuggerManager* owner, jnext::dbg::Target& target, QMainWindow* main_window)
        : QObject(owner), owner_(owner), facade_(std::make_unique<jnext::dbg::Debugger>(target)) {
        mgr_ = new DebuggerManager(main_window, *facade_, this, DebuggerManager::Role::Session);
    }
    ~RemoteSession() override {
        if (mgr_) {
            delete mgr_->debugger_window_ptr();   // before the manager that owns its model, and the facade
            delete mgr_;
        }
        facade_.reset();
        if (owner_) emit owner_->remote_released();
    }
    DebuggerManager* manager() const { return mgr_; }

private:
    QPointer<DebuggerManager> owner_;
    std::unique_ptr<jnext::dbg::Debugger> facade_;
    DebuggerManager* mgr_ = nullptr;
};

}  // namespace

bool DebuggerManager::show_remote(jnext::dbg::Target& target) {
    if (remote_mgr_ || switching_ || role_ != Role::Primary) return false;
    switching_ = true;
    struct Done { bool& f; ~Done() { f = false; } } done{switching_};

    // The local machine is released: closing the local session, but for the window state it keeps.
    const bool local_open = enabled_ && client_ != jnext::dbg::CLIENT_NONE;
    if (local_open && dbg_.state().paused) {
        if (!confirm_resume_if_corrupt()) return false;   // declined: nothing changes
        dbg_.run(client_);
        shown_paused_ = false;
        emit resumed();
    }

    auto* session = new RemoteSession(this, target, main_window_);
    DebuggerManager* mgr = session->manager();
    mgr->set_keymap(keymap_);
    mgr->set_source_dirs(configured_source_dirs_);
    mgr->set_source_scheme(source_scheme_);
    if (attach_override_) mgr->set_attach_override(*attach_override_);
    if (physical_override_) mgr->set_physical_override(*physical_override_);
    remote_session_ = session;
    remote_mgr_ = mgr;
    // Closing the remote window ends the session (queued: the window is inside its own closeEvent).
    connect(mgr, &DebuggerManager::enabled_changed, this, [this, mgr](bool on) {
        if (on || remote_mgr_ != mgr || switching_) return;
        QTimer::singleShot(0, this, [this, mgr]() {
            if (remote_mgr_ == mgr) end_remote_(false);
        });
    });

    if (local_open) {
        // the local window goes away, kept as it is (watches, history, Source tab file)
        detach_backend();
        if (debugger_window_) {
            debugger_window_->save_position();
            debugger_window_->hide();
        }
    }
    if (!enabled_) {   // the debugger was closed: it opens, on the remote
        enabled_ = true;
        if (enable_action_) enable_action_->setChecked(true);
        emit enabled_changed(true);
    }
    mgr->set_enabled(true);
    // The directories the user located so far are part of the search path the session is given.
    for (const QString& d : located_source_dirs_) mgr->on_source_dir_located(d);
    // What the session's Source tab finds belongs to the user's global search path: a located directory is handed
    // back to this manager (it outlives the session), and "keep it" reaches MainWindow's save through ours.
    if (DebuggerWindow* rw = mgr->debugger_window_ptr())
        if (SourcePanel* sp = rw->source_panel())
            connect(sp, &SourcePanel::source_dir_located, this, &DebuggerManager::on_source_dir_located);
    connect(mgr, &DebuggerManager::source_dir_save_requested, this, &DebuggerManager::source_dir_save_requested);
    emit target_changed(true);
    return true;
}

void DebuggerManager::show_local() {
    if (remote_mgr_) end_remote_(true);
}

void DebuggerManager::end_remote_(bool show_local_window, bool disable_local) {
    if (!remote_mgr_ || switching_) return;
    switching_ = true;
    struct Done { bool& f; ~Done() { f = false; } } done{switching_};

    DebuggerManager* mgr = remote_mgr_;
    QObject* session = remote_session_;
    remote_mgr_ = nullptr;     // the tick and every guard see the local machine from here on
    remote_session_ = nullptr;
    mgr->set_enabled(false, /*prompt_on_corrupt=*/false);   // detaches, hides its window
    ending_sessions_.removeAll(nullptr);
    ending_sessions_.append(session);
    session->deleteLater();    // window, manager, facade, then remote_released()
    emit target_changed(false);

    if (show_local_window) {
        // as set_enabled(true) opens the window: attach, show, seed, refresh the panels from the machine now
        open_window_();
        update_actions();
    } else if (disable_local) {
        // the remote window was closed: the debugger closes with it
        set_enabled(false);
    }
}

// ---------------------------------------------------------------------------
// GH #517 (epic #486 R2.5): connecting the debugger to another jnext
// ---------------------------------------------------------------------------

jnext::dbg::Debugger* DebuggerManager::remote_backend() const {
    return remote_mgr_ ? &remote_mgr_->backend() : nullptr;
}

void DebuggerManager::set_status_(RemoteStatus::Kind kind, const QString& text) {
    status_.kind = kind;
    status_.text = text;
    emit remote_status_changed();
}

bool DebuggerManager::connect_remote(const jnext::remote::dzrp::RemoteSettings& settings, bool remember) {
    if (role_ != Role::Primary || pending_) return false;
    remember_connect_ = remember;
    pending_ = std::make_unique<jnext::remote::dzrp::RemoteSession>(
        settings, [this]() { dbg_.pump(jnext::dbg::PumpBudget{}); }, remote_seams_);
    const QString address = QString::fromStdString(pending_->address());
    set_status_(RemoteStatus::Kind::Connecting, tr("Connecting to %1...").arg(address));
    if (!pending_->start()) {
        const QString why = QString::fromStdString(pending_->error());
        pending_.reset();
        report_connect_failure_(why);
    }
    return true;
}

void DebuggerManager::connect_at_start() {
    start_connect_ = true;
    if (!connect_remote(remote_settings_)) start_connect_ = false;
}

void DebuggerManager::report_connect_failure_(const QString& why) {
    const QString shown = jnext::dbggate::display_text(why.toStdString(), jnext::dbggate::kReasonChars);
    set_status_(RemoteStatus::Kind::Failed, tr("Failed: %1").arg(shown));
    if (main_window_ && main_window_->statusBar())
        // the link's own failure sentence already says "connect to tcp:HOST:PORT ..."; any other reason is named as a failed connect
        main_window_->statusBar()->showMessage(
            (why.startsWith(QLatin1String("connect to ")) ? tr("Remote target: %1") : tr("Remote target: connect failed: %1")).arg(shown), 8000);
    remember_connect_ = false;
    if (start_connect_) {
        start_connect_ = false;
        show_remote_target_dialog();
    }
}

void DebuggerManager::disconnect_remote() {
    if (pending_) {
        pending_.reset();
        start_connect_ = false;
        remember_connect_ = false;
        if (!shown_) set_status_(RemoteStatus::Kind::Idle, tr("Not connected"));
    }
    if (shown_ && remote_mgr_) {
        if (jnext::dbg::Debugger* b = remote_backend())
            if (shown_->target()) b->remove_service(*shown_->target());
        show_local();
    }
}

void DebuggerManager::tick_remote_() {
    if (in_remote_tick_) return;   // show_remote() can open a modal whose loop runs ticks
    in_remote_tick_ = true;
    struct Done { bool& f; ~Done() { f = false; } } done{in_remote_tick_};
    using State = jnext::remote::dzrp::RemoteSession::State;
    if (pending_) {
        const State st = pending_->tick();
        if (st == State::Failed) {
            const QString why = QString::fromStdString(pending_->error());
            pending_.reset();
            report_connect_failure_(why);
        } else if (st == State::Ready && !switch_queued_) {
            switch_queued_ = true;   // never switched inside the tick
            QMetaObject::invokeMethod(this, [this]() { finish_connect_(); }, Qt::QueuedConnection);
        }
    }
    if (shown_ && remote_mgr_) {
        if (jnext::dbg::Debugger* b = remote_backend()) b->pump(jnext::dbg::PumpBudget{});
        if (shown_ && shown_->tick() == State::Lost && !lost_noted_) note_lost_();
    }
    refresh_upload_action_();
}

void DebuggerManager::refresh_upload_action_() {
    if (!upload_action_) return;
    const std::string why = shown_ && shown_->target() ? shown_->target()->upload_unavailable() : std::string("not connected");
    const QString tip = jnext::dbggate::display_text(why, jnext::dbggate::kReasonChars);
    upload_action_->setEnabled(why.empty());
    if (upload_action_->toolTip() != (why.empty() ? tr("Put a NEX program on the remote target and stop at its entry point") : tip))
        upload_action_->setToolTip(why.empty() ? tr("Put a NEX program on the remote target and stop at its entry point") : tip);
}

bool DebuggerManager::upload_remote_program(const QString& path) {
    const auto say = [this](const QString& text) {
        if (main_window_ && main_window_->statusBar()) main_window_->statusBar()->showMessage(text, 10000);
        if (remote_mgr_)
            if (DebuggerWindow* rw = remote_mgr_->debugger_window_ptr()) rw->statusBar()->showMessage(text, 10000);
    };
    if (!shown_ || !shown_->target() || !remote_backend() || !remote_mgr_) {
        say(tr("Upload failed: not connected"));
        return false;
    }
    QApplication::setOverrideCursor(Qt::WaitCursor);
    const jnext::remote::dzrp::UploadOutcome o = jnext::remote::dzrp::upload_program(
        *remote_backend(), *shown_->target(), path.toStdString(), /*allow_v13=*/false);
    QApplication::restoreOverrideCursor();
    for (const std::string& w : o.warnings) dbg_.log(client_, jnext::dbg::LogLevel::Warn, "upload: " + w);
    if (!o.ok) {
        say(tr("Upload failed: %1").arg(jnext::dbggate::display_text(o.error, jnext::dbggate::kReasonChars)));
        return false;
    }
    say(tr("Uploaded %1 (%2 pages)").arg(QFileInfo(path).fileName()).arg(o.pages));
    remote_mgr_->report_sidecars(o.sidecars);   // also refreshes the remote window
    return true;
}

void DebuggerManager::finish_connect_() {
    switch_queued_ = false;
    using State = jnext::remote::dzrp::RemoteSession::State;
    if (!pending_ || pending_->state() != State::Ready) return;
    std::unique_ptr<jnext::remote::dzrp::RemoteSession> sess = std::move(pending_);
    const jnext::remote::dzrp::RemoteSettings settings = sess->settings();
    if (remote_mgr_) {   // a reconnect: the old session goes first (retired on target_changed(false))
        if (shown_ && shown_->target())
            if (jnext::dbg::Debugger* b = remote_backend()) b->remove_service(*shown_->target());
        show_local();
    }
    if (!show_remote(*sess->target())) {
        sess.reset();   // one CMD_CLOSE
        report_connect_failure_(tr("the local machine could not be released (the resume was declined)"));
        return;
    }
    remote_backend()->add_service(*sess->target());
    {
        // the PC in the log is the target's, never the zeros registers() returns while Core is not known
        const jnext::dbggate::CapabilityView view = jnext::dbggate::CapabilityView::of(*remote_backend());
        if (view.valid(jnext::dbg::RegisterValidity::Field::Core))
            sess->note_shown(remote_backend()->state().paused, remote_backend()->registers().PC);
        else
            sess->note_shown_registers_unknown(remote_backend()->state().paused,
                                               jnext::dbggate::registers_unknown_reason(view).toStdString());
    }
    const jnext::dbg::TargetInfo info = sess->target()->info();
    const QString name = jnext::dbggate::display_text(info.name, jnext::dbggate::kNameChars);
    const QString version = jnext::dbggate::display_text(info.version, jnext::dbggate::kNameChars);
    const QString address = QString::fromStdString(sess->address());
    shown_ = std::move(sess); ++remote_gen_;   // GH #522: a new session is a new generation
    lost_noted_ = false;
    start_connect_ = false;
    set_status_(RemoteStatus::Kind::Connected,
                tr("Connected to %1 (DZRP %2) at %3").arg(name, version, address));
    if (DebuggerWindow* rw = remote_mgr_->debugger_window_ptr()) {
        rw->add_remote_target_action(remote_target_action_);
        rw->add_remote_target_action(upload_action_);
        connect(rw, &DebuggerWindow::reconnect_requested, this, [this]() {
            if (shown_) connect_remote(shown_->settings());
        });
        connect(rw, &DebuggerWindow::disconnect_requested, this, &DebuggerManager::disconnect_remote);
    }
    if (!remote_program_.isEmpty()) {
        const auto r = remote_backend()->load_program_sidecars(remote_program_.toStdString());
        remote_mgr_->report_sidecars(r);
    }
    if (remember_connect_) {
        remote_settings_ = settings;   // the dialog opens on what the last good connect used
        emit remote_settings_used(settings);
    }
    remember_connect_ = false;
    if (shown_ && shown_->target()) {   // GH #522: bytes a lost session left in a dezogif_ng stub
        jnext::remote::dzrp::DzrpTarget* const t = shown_->target();
        offer_leftover(main_window_, *t, [this, gen = remote_gen_] { return shown_ && remote_gen_ == gen; });
    }
}

void DebuggerManager::note_lost_() {
    lost_noted_ = true;
    const QString why = jnext::dbggate::display_text(shown_->error(), jnext::dbggate::kReasonChars);
    const QString address = QString::fromStdString(shown_->address());
    set_status_(RemoteStatus::Kind::Lost, tr("Connection lost: %1").arg(why));
    if (remote_mgr_)
        if (DebuggerWindow* rw = remote_mgr_->debugger_window_ptr())
            rw->set_lost_notice(tr("Connection to %1 lost: %2").arg(address, why));
    if (main_window_ && main_window_->statusBar())
        main_window_->statusBar()->showMessage(tr("Remote target: connection to %1 lost: %2").arg(address, why), 8000);
}

void DebuggerManager::show_remote_target_dialog() {
    if (role_ != Role::Primary) return;
    if (!remote_dialog_) remote_dialog_ = new RemoteTargetDialog(this, main_window_);
    remote_dialog_->show();
    remote_dialog_->raise();
    remote_dialog_->activateWindow();
}

void DebuggerManager::ensure_window() {
    if (debugger_window_)
        return;

    debugger_window_ = new DebuggerWindow(dbg_, nullptr, attach_override_, physical_override_);
    debugger_window_->set_debugger_manager(this);
    if (remote_target_action_) debugger_window_->add_remote_target_action(remote_target_action_);   // GH #517
    // GH #1 — BEFORE anything else touches the window. The window is created
    // lazily (the first time the debugger is enabled, from the menu, a magic
    // breakpoint or anywhere else), so a rebind made while it did not exist
    // has to be applied here or it is silently lost. Measured, not reasoned
    // about: rebinding and then opening the debugger for the first time left
    // the toolbar on the old keys.
    debugger_window_->set_keymap(keymap_);
    debugger_window_->set_reload_source(reload_action_);   // GH #374
    // GH #420 - the same for the Source tab's search path, and its Locate File... .
    if (auto* sp = debugger_window_->source_panel()) {
        connect(sp, &SourcePanel::source_dir_located, this, &DebuggerManager::on_source_dir_located);
        connect(sp, &SourcePanel::source_dir_save_requested, this,
                &DebuggerManager::source_dir_save_requested);
    }
    push_source_dirs(false);
    // GH #422 stage 2 - and its colour scheme.
    if (auto* sp = debugger_window_->source_panel()) sp->set_colour_scheme(source_scheme_);

    // GH #498 - what is on show decides what the backend collects.
    connect(debugger_window_, &DebuggerWindow::panels_on_show_changed, this,
            [this]() {
                apply_data_needs();
                // A paused machine's panels are redrawn only on a change of the paused stamp: a tab
                // that just came on show is brought up to date at once (the Call Stack with the
                // frames the switch just rebuilt).
                if (enabled_ && dbg_.state().paused) refresh_window();
            });

    // Closing the debugger window disables the debugger.
    connect(debugger_window_, &DebuggerWindow::window_closed, this, [this]() {
        set_enabled(false);
    });

    // Wire disasm panel "run to" signal and set symbol/watch pointers.
    if (auto* dp = debugger_window_->disasm_panel()) {
        connect(dp, &DisasmPanel::run_to_requested, this, [this](uint16_t addr) {
            // Task 60e: "Run to Here" resumes execution — gate it too.
            if (!confirm_resume_if_corrupt()) return;
            // CTL-06 — a transient Execute at addr, then run.
            if (dbg_.run_to(client_, addr) != jnext::dbg::Result::Ok) return;
            apply_pause_state(false);
        });

        // GH #278 WP6 — the ONE symbol table is the backend's (CAP-SYM): the
        // panels read it, the Map menu loads into it.
        dp->set_symbol_table(&dbg_.symbols());
        if (debugger_window_->watch_panel())
            dp->set_watch_panel(debugger_window_->watch_panel());
    }

    // Wire call stack panel with symbol table.
    if (auto* cs = debugger_window_->callstack_panel()) {
        cs->set_symbol_table(&dbg_.symbols());
    }

    // Wire breakpoint panel with symbol table. It needs no pointer to the
    // disassembly: both panels follow the GUI's BreakpointModel (GH #220; GH
    // #278 WP4c).
    if (auto* bp = debugger_window_->breakpoint_panel()) {
        bp->set_symbol_table(&dbg_.symbols());
        bp->set_backend(&dbg_);   // CAP-SRC: the source column and file:line
        bp->set_model(bp_model_);
    }
    if (auto* dp = debugger_window_->disasm_panel())
        dp->set_breakpoint_model(bp_model_);
    // GH #387 - the annotation entries of the Disassembly and Source menus write to the backend and
    // ask for a refresh.
    if (auto* dp = debugger_window_->disasm_panel()) {
        dp->set_annotation_backend(&dbg_);
        connect(dp, &DisasmPanel::annotations_changed, this, [this]() { refresh_panels(); });
    }
    if (auto* sp = debugger_window_->source_panel()) {
        sp->set_annotation_backend(&dbg_);
        connect(sp, &SourcePanel::annotations_changed, this, [this]() { refresh_panels(); });
    }
    if (auto* sp = debugger_window_->source_panel()) {   // GH #421: the BP column
        sp->set_breakpoint_model(bp_model_);
        // GH #423 - the menu's Watch entries, and Run to Here on a source line.
        sp->set_watch_panel(debugger_window_->watch_panel());
        connect(sp, &SourcePanel::run_to_line_requested, this, [this](const QString& file_line) {
            if (!confirm_resume_if_corrupt()) return;
            if (dbg_.run_to_source_line(client_, file_line.toStdString()) != jnext::dbg::Result::Ok)
                return;
            apply_pause_state(false);
        });
    }
    // GH #278 WP4c — a watch is a peek through the backend (§3.5).
    if (auto* wp = debugger_window_->watch_panel())
        wp->set_backend(&dbg_);
    // GH #278 WP4b — whose client the panels' writes are (the window is built
    // after the attach that opens it).
    set_panels_client();
}

// ---------------------------------------------------------------------------
// Toolbar (minimal: just a toggle button in the main window)
// ---------------------------------------------------------------------------

void DebuggerManager::create_debug_toolbar() {
    debug_toolbar_ = main_window_->addToolBar(QObject::tr("Debug"));
    debug_toolbar_->setMovable(false);

    // debug.svg from the monochrome toolbar set (doc/design/ICONSET-DESIGN.md),
    // rendered in the toolbar's palette and again on every palette change.
    QAction* dbg_toggle = debug_toolbar_->addAction(QObject::tr("Debug"));
    toolbar_icons::bind(dbg_toggle, debug_toolbar_, QStringLiteral("debug"));
    dbg_toggle->setCheckable(true);
    dbg_toggle->setChecked(false);
    // Alt+D, not Ctrl+D (#115): this button shares the View > Debugger action's
    // binding, which moved off Ctrl because Ctrl is the guest's Symbol Shift.
    // A tooltip naming the old chord would tell the user to press the very
    // sequence the fix hands back to the guest — Ctrl+D types SS+D (STEP).
    // host_hotkey_test H115-28 pins this string against the real shortcut.
    dbg_toggle->setToolTip(host_shortcuts::debugger_tooltip());
    connect(dbg_toggle, &QAction::triggered, this, [this](bool checked) {
        set_enabled(checked);
    });
    connect(this, &DebuggerManager::enabled_changed, dbg_toggle, &QAction::setChecked);
}

// ---------------------------------------------------------------------------
// Debug control slots
// ---------------------------------------------------------------------------

void DebuggerManager::warn_state_corrupt(const QString& op) {
    // CTL-11 — the incident the failed restore just latched. Called only for
    // the backend's RefusedCorrupt, which it returns only when the restore
    // bumped the corruption generation, so the incident is fresh and
    // unacknowledged; the guard is for a caller that got that wrong.
    const auto incident = dbg_.resume_blocked_by_corruption();
    if (!incident)
        return;
    const QString sub = QString::fromStdString(incident->subsystem);
    if (main_window_->statusBar()) {
        main_window_->statusBar()->showMessage(
            QObject::tr("%1 failed: snapshot restore desynced at '%2' - machine "
                        "state is corrupt; reset to recover").arg(op, sub), 10000);
    }
    QMessageBox::warning(
        main_window_,
        QObject::tr("Rewind Failed"),
        QObject::tr("%1 could not restore the machine snapshot (subsystem '%2' "
                    "desynced).\n\nThe machine is now in a corrupt, partially-"
                    "restored state and has been paused. Resuming may crash or "
                    "behave unpredictably - reset the machine (Machine ▸ Power "
                    "Reset) to recover cleanly.").arg(op, sub));
}

bool DebuggerManager::confirm_resume_if_corrupt() {
    // CTL-11 — the backend's guard: empty when the machine is clean or this
    // incident is already acknowledged.
    const auto incident = dbg_.resume_blocked_by_corruption();
    if (!incident)
        return true;

    const QString sub = QString::fromStdString(incident->subsystem);
    QMessageBox::StandardButton btn = QMessageBox::warning(
        main_window_,
        QObject::tr("Machine State Corrupt"),
        QObject::tr("The machine state is corrupt after a failed rewind/step-"
                    "back (subsystem '%1' did not restore cleanly).\n\n"
                    "Resuming or stepping may crash or behave unpredictably. "
                    "Reset the machine (Machine ▸ Power Reset) to recover "
                    "cleanly.\n\n"
                    "Proceed anyway?").arg(sub),
        QMessageBox::Yes | QMessageBox::No,
        QMessageBox::No);
    if (btn != QMessageBox::Yes)
        return false;   // caller must abort

    // Acknowledge THIS incident so we don't re-prompt on every following
    // action — but leave last_state_error() set: acknowledging does not heal
    // the desync, so the breadcrumb survives until an actual reset. A new
    // corruption bumps the generation and re-prompts. Acknowledged IN THE
    // BACKEND, whose verbs would otherwise refuse the resume the user just
    // agreed to (RefusedCorrupt).
    dbg_.acknowledge_corruption(incident->generation);
    return true;
}

void DebuggerManager::on_run() {
    if (!enabled_) return;
    // GH #223: Run on an already-running machine is a no-op, exactly as in
    // on_run_to_eof() / on_run_to_eosl() below. Without this, F5 pressed out of
    // habit at the emulator window reached the resume, which threw away a
    // pending Run to Here / step-over target. Ordered BEFORE
    // confirm_resume_if_corrupt() — same as the siblings — because that call
    // can raise a modal, and prompting the user about a resume we are about to
    // refuse would be a question about nothing. (The backend's run() is a
    // no-op on a running machine too; this guard is the modal's.)
    if (!dbg_.state().paused) return;
    // Task 60e: THE choke point — never silently resume a torn machine.
    if (!confirm_resume_if_corrupt()) return;

    // CTL-02 — the GH #221 step-off is the backend's.
    if (dbg_.run(client_) != jnext::dbg::Result::Ok) return;
    apply_pause_state(false);
}

void DebuggerManager::on_pause() {
    if (!enabled_) return;
    dbg_.pause(client_);   // CTL-01
    apply_pause_state(true);
}

void DebuggerManager::on_step_into() {
    if (!enabled_) return;
    // Task 60e: single-stepping executes a real instruction against the
    // (possibly torn) CPU/MMU — gate it like every other execute path.
    if (!confirm_resume_if_corrupt()) return;

    // CTL-03 — synchronous: pauses a running machine first, runs one
    // instruction through debugger_step() (the frame loop turned over, a HALT
    // run out — GH #207), and leaves the machine paused.
    if (dbg_.step_into(client_) != jnext::dbg::Result::Ok) return;
    apply_pause_state(true);
}

void DebuggerManager::on_step_over() {
    if (!enabled_) return;
    if (!confirm_resume_if_corrupt()) return;   // Task 60e

    // CTL-04 — the call-like decision is the backend's: over a CALL / RST /
    // DJNZ it arms a transient Execute at the next instruction and RUNS;
    // anything else is a Step Into and stays paused. Which of the two happened
    // is the machine's state, not something to re-derive here.
    if (dbg_.step_over(client_) != jnext::dbg::Result::Ok) return;
    apply_pause_state(dbg_.state().paused);
}

void DebuggerManager::on_step_out() {
    if (!enabled_) return;
    if (!confirm_resume_if_corrupt()) return;   // Task 60e

    // CTL-05 — run until a return pops past the current stack depth (GH #203).
    if (dbg_.step_out(client_) != jnext::dbg::Result::Ok) return;
    apply_pause_state(false);
}

void DebuggerManager::on_run_to_eof() {
    if (!enabled_) return;
    if (!dbg_.state().paused) return;
    if (!confirm_resume_if_corrupt()) return;   // Task 60e

    // CTL-08 — the midpoint of the last VISIBLE scanline (raw VC
    // FB_HEIGHT-1 + vblank_top, G164v2), or of the next frame's if already past
    // it; the arithmetic moved to the backend verbatim.
    if (dbg_.run_to_end_of_frame(client_) != jnext::dbg::Result::Ok) return;
    apply_pause_state(false);
}

void DebuggerManager::on_run_to_interrupt() {
    if (!enabled_) return;
    if (!dbg_.state().paused) return;
    if (!confirm_resume_if_corrupt()) return;   // Task 60e

    // The DeZog pattern (run_verb): arm the transients, then run. A transient is
    // hidden from the panel, exempt from the master switch, and dropped by the
    // backend at the next stop or an explicit Pause - nothing stays armed.
    jnext::dbg::Subscription s;
    s.kind      = jnext::dbg::EventKind::IntAck;
    s.action    = jnext::dbg::Action::Stop;
    s.transient = true;
    const auto id = dbg_.subscribe(client_, s);
    if (!id) return;
    if (dbg_.run(client_) != jnext::dbg::Result::Ok) {
        dbg_.unsubscribe(client_, id.value);
        return;
    }
    apply_pause_state(false);
}

void DebuggerManager::on_run_to_eosl() {
    if (!enabled_) return;
    if (!dbg_.state().paused) return;
    if (!confirm_resume_if_corrupt()) return;   // Task 60e

    // CTL-08 — the next scanline start; past the last visible framebuffer row,
    // the next frame's start (G164v2).
    if (dbg_.run_to_end_of_scanline(client_) != jnext::dbg::Result::Ok) return;
    apply_pause_state(false);
}

void DebuggerManager::on_step_back() {
    if (!enabled_) return;
    // CTL-09 — the three outcomes are the backend's: Ok (the machine is one
    // instruction back, paused), a benign refusal — RefusedRzx (an RZX is
    // recording or playing) or RefusedUnavailable (empty buffer, trace off or
    // empty, or a replay that would cross a debugger change, §4.2a) — whose
    // reason, logged by the backend and recorded by on_log(), goes to the
    // window's status bar — and RefusedCorrupt (the restore tore the machine),
    // the only one that warns with a modal. A refusal still on show from an
    // earlier verb is cleared first: it describes that verb, not this one.
    rewind_refusal_.clear();
    if (debugger_window_) debugger_window_->clear_rewind_refusal();
    const jnext::dbg::Result r = dbg_.step_back(client_, 1);
    if (r == jnext::dbg::Result::RefusedCorrupt) {
        warn_state_corrupt(QObject::tr("Step Back"));
        return;
    }
    if (r != jnext::dbg::Result::Ok) {
        show_rewind_refusal();
        return;
    }

    apply_pause_state(true);
}

void DebuggerManager::on_log(jnext::dbg::LogLevel, const std::string& text) {
    static const std::string kTag = "REWIND REFUSED: ";
    if (text.compare(0, kTag.size(), kTag) != 0) return;
    std::string msg = text.substr(kTag.size());
    // The backend tags a client's line " [client N]"; the status bar is this
    // client's own, so the tag says nothing there.
    if (const auto at = msg.rfind(" [client "); at != std::string::npos) msg.erase(at);
    rewind_refusal_ = msg;
}

void DebuggerManager::show_rewind_refusal() {
    if (rewind_refusal_.empty() || !debugger_window_) return;
    debugger_window_->show_rewind_refusal(QString::fromStdString(rewind_refusal_));
}

void DebuggerManager::on_rewind_to_frame(uint32_t frame_num) {
    if (!enabled_) return;
    // CTL-10 — as on_step_back(): a frame outside the ring is RefusedUnavailable
    // (its reason in the status bar), a torn restore RefusedCorrupt (warned).
    rewind_refusal_.clear();
    if (debugger_window_) debugger_window_->clear_rewind_refusal();
    const jnext::dbg::Result r = dbg_.rewind_to_frame(client_, frame_num);
    if (r == jnext::dbg::Result::RefusedCorrupt) {
        warn_state_corrupt(QObject::tr("Rewind To Frame"));
        return;
    }
    if (r != jnext::dbg::Result::Ok) {
        show_rewind_refusal();
        return;
    }

    apply_pause_state(true);
}

void DebuggerManager::restart_tstate_count() {
    if (debugger_window_ && debugger_window_->cpu_panel())
        debugger_window_->cpu_panel()->restart_tstate_count();
}

void DebuggerManager::on_load_map_z88dk() {
    QString path = QFileDialog::getOpenFileName(
        main_window_, QObject::tr("Load Z88DK MAP File"), QString(),
        QObject::tr("MAP Files (*.map);;All Files (*)"));
    if (path.isEmpty())
        return;

    // CAP-SYM — the backend's load_map(): Ok with the count, or refused when
    // the file cannot be read (the loader's -1). NOT a bool test of the count
    // (GH #278 WP0): a readable map with no `; addr` symbols loads 0 and is
    // still "MAP Loaded"; a failed read never reports success over the old
    // table.
    std::string why;
    if (dbg_.load_map(path.toStdString(), jnext::dbg::MapFormat::Z88dk, &why)) {
        QMessageBox::information(main_window_, QObject::tr("MAP Loaded"),
            QObject::tr("Loaded %1 symbols from:\n%2")
                .arg(dbg_.toolchain_symbols().size())
                .arg(path));
        refresh_panels();   // GH #390: the Breakpoints / Call Stack names are computed there
    } else {
        QMessageBox::warning(main_window_, QObject::tr("Load Failed"),
            QObject::tr("Could not load MAP file:\n%1").arg(path) + load_failure_reason(why));
    }
}

void DebuggerManager::on_load_map_simple() {
    QString path = QFileDialog::getOpenFileName(
        main_window_, QObject::tr("Load Simple MAP File"), QString(),
        QObject::tr("MAP Files (*.map);;All Files (*)"));
    if (path.isEmpty())
        return;

    std::string why;
    if (dbg_.load_map(path.toStdString(), jnext::dbg::MapFormat::Simple, &why)) {
        QMessageBox::information(main_window_, QObject::tr("MAP Loaded"),
            QObject::tr("Loaded %1 symbols from:\n%2")
                .arg(dbg_.toolchain_symbols().size())
                .arg(path));
        refresh_panels();
    } else {
        QMessageBox::warning(main_window_, QObject::tr("Load Failed"),
            QObject::tr("Could not load MAP file:\n%1").arg(path) + load_failure_reason(why));
    }
}

void DebuggerManager::on_load_map_sjasmplus() {
    QString path = QFileDialog::getOpenFileName(
        main_window_, QObject::tr("Load sjasmplus Symbol File"), QString(),
        QObject::tr("sjasmplus Symbol Files (*.sym *.exp);;All Files (*)"));
    if (path.isEmpty())
        return;

    std::string why;
    if (dbg_.load_map(path.toStdString(), jnext::dbg::MapFormat::SjasmplusEqu, &why)) {
        QMessageBox::information(main_window_, QObject::tr("MAP Loaded"),
            QObject::tr("Loaded %1 symbols from:\n%2")
                .arg(dbg_.toolchain_symbols().size())
                .arg(path));
        refresh_panels();
    } else {
        QMessageBox::warning(main_window_, QObject::tr("Load Failed"),
            QObject::tr("Could not load MAP file:\n%1").arg(path) + load_failure_reason(why));
    }
}

void DebuggerManager::on_load_nextbuild_memory() {
    QString path = QFileDialog::getOpenFileName(
        main_window_, QObject::tr("Load NextBuild Symbols"), QString(),
        QObject::tr("NextBuild Memory File (Memory.txt *.Memory.txt);;Text Files (*.txt);;All Files (*)"));
    if (path.isEmpty())
        return;

    std::string why;
    if (dbg_.load_map(path.toStdString(), jnext::dbg::MapFormat::NextBuild, &why)) {
        QMessageBox::information(main_window_, QObject::tr("Symbols Loaded"),
            QObject::tr("Loaded %1 symbols from:\n%2")
                .arg(dbg_.toolchain_symbols().size())
                .arg(path));
        refresh_panels();
    } else {
        QMessageBox::warning(main_window_, QObject::tr("Load Failed"),
            QObject::tr("Could not load NextBuild symbols from:\n%1\n\n%2")
                .arg(path, QString::fromStdString(why)));
    }
}

void DebuggerManager::set_annotations_file(const QString& path)
{
    annotations_file_ = path;
    saved_revision_ = dbg_.annotations_revision();
}

bool DebuggerManager::save_annotations_to(const QString& path)
{
    std::string why;
    if (dbg_.save_annotations(path.toStdString(), &why) != jnext::dbg::Result::Ok) {
        QMessageBox::warning(main_window_, QObject::tr("Save Failed"),
            QObject::tr("Could not save the annotations to:\n%1\n\n%2").arg(path, QString::fromStdString(why)));
        return false;
    }
    annotations_file_ = path;
    saved_revision_ = dbg_.annotations_revision();
    return true;
}

void DebuggerManager::on_save_annotations_as()
{
    QString path = QFileDialog::getSaveFileName(
        main_window_, QObject::tr("Save Annotations"), annotations_file_,
        QObject::tr("jnext annotations (*.jdp);;All Files (*)"));
    if (path.isEmpty()) return;
    if (QFileInfo(path).suffix().isEmpty()) path += QStringLiteral(".jdp");
    save_annotations_to(path);
}

void DebuggerManager::on_save_annotations()
{
    if (annotations_file_.isEmpty()) on_save_annotations_as();
    else save_annotations_to(annotations_file_);
}

bool DebuggerManager::save_breakpoints_script_to(const QString& path)
{
    const jnext::script::BpScript out =
        jnext::script::bp_script_text(bp_model_->script_specs(), dbg_);
    QSaveFile f(path);
    if (!f.open(QIODevice::WriteOnly) || f.write(out.text.data(), static_cast<qint64>(out.text.size())) < 0 ||
        !f.commit()) {
        QMessageBox::warning(main_window_, QObject::tr("Save Failed"),
            QObject::tr("Could not save the breakpoints to:\n%1\n\n%2").arg(path, f.errorString()));
        return false;
    }
    bp_script_file_ = path;
    if (!out.refused.empty()) {
        QString list;
        for (const std::string& r : out.refused) list += QStringLiteral("\n- ") + QString::fromStdString(r);
        QMessageBox::warning(main_window_, QObject::tr("Breakpoints Not Saved"),
            QObject::tr("%n breakpoint(s) have no .jds spelling and were left out of %1:", nullptr,
                        static_cast<int>(out.refused.size())).arg(path) + list);
    }
    return true;
}

void DebuggerManager::on_save_breakpoints_script()
{
    QString path = QFileDialog::getSaveFileName(
        main_window_, QObject::tr("Save Breakpoints as Script"), bp_script_file_,
        QObject::tr("Debugger scripts (*.jds);;All files (*)"));
    if (path.isEmpty()) return;
    if (QFileInfo(path).suffix().isEmpty()) path += QStringLiteral(".jds");
    save_breakpoints_script_to(path);
}

bool DebuggerManager::load_breakpoints_script_from(const QString& path)
{
    QFile f(path);
    QString why;
    jnext::script::BpRead rd;
    if (!f.open(QIODevice::ReadOnly)) {
        why = path + QStringLiteral(": ") + f.errorString();
    } else {
        rd = jnext::script::bp_specs_from_script(QString::fromUtf8(f.readAll()).toStdString(), dbg_);
        for (const jnext::script::Diagnostic& d : rd.errors)
            why += QStringLiteral("%1:%2:%3: %4\n").arg(path).arg(d.pos.line).arg(d.pos.column)
                       .arg(QString::fromStdString(d.message));
    }
    if (!why.isEmpty()) {
        QMessageBox::warning(main_window_, QObject::tr("Load Failed"),
            QObject::tr("Could not load breakpoints from:\n%1\n\n%2").arg(path, why.trimmed()));
        return false;
    }
    bp_script_file_ = path;
    bp_model_->add_specs(rd.specs);
    return true;
}

void DebuggerManager::on_load_breakpoints_script()
{
    const QString path = QFileDialog::getOpenFileName(
        main_window_, QObject::tr("Load Breakpoints from Script"), bp_script_file_,
        QObject::tr("Debugger scripts (*.jds);;All files (*)"));
    if (path.isEmpty()) return;
    load_breakpoints_script_from(path);
}

bool DebuggerManager::confirm_discard_annotations()
{
    // R1.4: the remote session's annotations are asked about too (its own file, its own Save)
    if (remote_mgr_ && !remote_mgr_->confirm_discard_annotations()) return false;
    if (dbg_.annotations_revision() == saved_revision_) return true;
    QMessageBox box(QMessageBox::Warning, QObject::tr("Unsaved Annotations"),
                    QObject::tr("The labels and comments have changed since they were last saved."),
                    QMessageBox::Save | QMessageBox::Discard | QMessageBox::Cancel, main_window_);
    box.setDefaultButton(QMessageBox::Save);
    switch (box.exec()) {
    case QMessageBox::Save:
        on_save_annotations();
        return !annotations_unsaved();
    case QMessageBox::Discard:
        return true;
    default:
        return false;
    }
}

void DebuggerManager::on_open_annotations()
{
    if (!confirm_discard_annotations()) return;
    const QString path = QFileDialog::getOpenFileName(
        main_window_, QObject::tr("Open Annotations"), annotations_file_,
        QObject::tr("jnext annotations (*.jdp);;All Files (*)"));
    if (path.isEmpty()) return;
    std::string why;
    if (dbg_.load_annotations(path.toStdString(), &why) != jnext::dbg::Result::Ok) {
        QMessageBox::warning(main_window_, QObject::tr("Open Failed"),
            QObject::tr("Could not open the annotations:\n%1\n\n%2").arg(path, QString::fromStdString(why)));
        return;
    }
    annotations_file_ = path;
    saved_revision_ = dbg_.annotations_revision();
    refresh_panels();
}

namespace {

/// The report box text of an import or an export: the counts, then each note on its own line.
QString re_report_text(const jnext::dbg::ReReport& rep, const QString& where)
{
    const auto count = [](size_t n, const char* one, const char* many) {
        return QStringLiteral("%1 %2").arg(n).arg(QString::fromLatin1(n == 1 ? one : many));
    };
    QString t = count(rep.files, "file", "files") + QStringLiteral(", ") + count(rep.labels, "label", "labels") +
                QStringLiteral(", ") + count(rep.comments, "comment", "comments") + QStringLiteral("\n") + where;
    for (const std::string& n : rep.notes) t += QStringLiteral("\n- ") + QString::fromStdString(n);
    return t;
}

}  // namespace

void DebuggerManager::import_re_files(bool skoolkit)
{
    const QString title = skoolkit ? QObject::tr("Import skoolkit Control Files") : QObject::tr("Import Ghidra Symbols");
    const QStringList paths = QFileDialog::getOpenFileNames(
        main_window_, title, QString(),
        skoolkit ? QObject::tr("skoolkit control files (*.ctl);;All Files (*)")
                 : QObject::tr("Ghidra symbol files (*.txt);;All Files (*)"));
    if (paths.isEmpty()) return;
    std::vector<std::string> files;
    for (const QString& p : paths) files.push_back(p.toStdString());
    jnext::dbg::ReReport rep;
    std::string why;
    const jnext::dbg::Result r = skoolkit ? dbg_.import_skoolkit(files, &rep, &why) : dbg_.import_ghidra(files, &rep, &why);
    if (r != jnext::dbg::Result::Ok) {
        QMessageBox::warning(main_window_, QObject::tr("Import Failed"),
            QObject::tr("Nothing was imported:\n%1").arg(QString::fromStdString(why.empty() ? jnext::dbg::result_name(r) : why)));
        return;
    }
    QMessageBox::information(main_window_, QObject::tr("Import Done"),
        re_report_text(rep, QObject::tr("imported into the labels and comments (Save Annotations keeps them)")));
    refresh_panels();
}

void DebuggerManager::export_re_files(bool skoolkit)
{
    const QString title = skoolkit ? QObject::tr("Export skoolkit Control Files") : QObject::tr("Export Ghidra Symbols");
    const QString dir = QFileDialog::getExistingDirectory(main_window_, title, QString());
    if (dir.isEmpty()) return;
    jnext::dbg::ReReport rep;
    std::string why;
    const jnext::dbg::Result r = skoolkit ? dbg_.export_skoolkit(dir.toStdString(), &rep, &why)
                                          : dbg_.export_ghidra(dir.toStdString(), &rep, &why);
    if (r != jnext::dbg::Result::Ok) {
        QMessageBox::warning(main_window_, QObject::tr("Export Failed"),
            QObject::tr("Could not export to:\n%1\n\n%2").arg(dir, QString::fromStdString(why.empty() ? jnext::dbg::result_name(r) : why)));
        return;
    }
    QMessageBox::information(main_window_, QObject::tr("Export Done"), re_report_text(rep, QObject::tr("written to %1").arg(dir)));
}

void DebuggerManager::on_import_skoolkit() { import_re_files(true); }
void DebuggerManager::on_import_ghidra() { import_re_files(false); }
void DebuggerManager::on_export_skoolkit() { export_re_files(true); }
void DebuggerManager::on_export_ghidra() { export_re_files(false); }

void DebuggerManager::on_load_sld() {
    QString path = QFileDialog::getOpenFileName(
        main_window_, QObject::tr("Load Source Map"), QString(),
        QObject::tr("Source Maps (*.sld *.sld.txt *.map);;SLD Source Map (*.sld *.sld.txt);;"
                    "z88dk Map (*.map);;All Files (*)"));
    if (path.isEmpty())
        return;

    // CAP-SRC — a map whose binary identity no longer matches memory is
    // refused first, then offered: a running Boriel program legitimately
    // changes variables inside its own image, so a mismatch is not proof the
    // map belongs to another build.
    auto r = dbg_.load_source_map(path.toStdString(), /*accept_identity_mismatch=*/false);
    if (r.count < 0 && r.identity && !*r.identity) {
        const auto answer = QMessageBox::warning(
            main_window_, QObject::tr("Source Map Identity Mismatch"),
            QObject::tr("The program in memory no longer matches this source map. "
                        "This can happen when the program stores variables in its "
                        "binary address range, but it can also mean the source map "
                        "belongs to another build.\n\nLoad it anyway?"),
            QMessageBox::Yes | QMessageBox::No, QMessageBox::No);
        if (answer != QMessageBox::Yes) return;
        r = dbg_.load_source_map(path.toStdString(), /*accept_identity_mismatch=*/true);
    }
    if (r.count >= 0) {
        QString text = r.labels > 0
            ? QObject::tr("Loaded %1 source traces and %2 labels from:\n%3")
                  .arg(r.count).arg(r.labels).arg(path)
            : QObject::tr("Loaded %1 source traces from:\n%2").arg(r.count).arg(path);
        if (r.listings == 1) text += QObject::tr("\nwith 1 z88dk listing");
        else if (r.listings > 1) text += QObject::tr("\nwith %1 z88dk listings").arg(r.listings);
        if (!r.listing_note.empty()) text += "\n\n" + QString::fromStdString(r.listing_note);
        QMessageBox::information(main_window_, QObject::tr("Source Map Loaded"), text);
        refresh_panels();
        update_actions();
    } else {
        QMessageBox::warning(main_window_, QObject::tr("Load Failed"),
            QObject::tr("Could not load source map:\n%1\n\n%2")
                .arg(path, QString::fromStdString(r.error)));
    }
}

void DebuggerManager::report_sidecars(const jnext::dbg::Debugger::SidecarLoad& result) {
    if (!result.problem.empty())
        dbg_.log(client_, jnext::dbg::LogLevel::Warn, "load: " + result.problem);
    if (!result.problem.empty() && main_window_->statusBar())
        main_window_->statusBar()->showMessage(QString::fromStdString(result.problem), 10000);
    if (debugger_window_) {
        // A program that lands in a paused machine stops at its entry, and every stop re-centres the views; the
        // landing is no pause edge (paused before and after), so apply_pause_state() never sees it. A running one waits.
        if (dbg_.state().paused) debugger_window_->activate_follow_pc();
        refresh_window();   // GH #428: also takes the paused stamp
    }
}

void DebuggerManager::run_source_step(jnext::dbg::Debugger::SourceStep kind,
                                      const QString& name) {
    using SourceStep = jnext::dbg::Debugger::SourceStep;
    if (!enabled_) return;
    const bool backwards = kind == SourceStep::Back || kind == SourceStep::ReverseContinue;
    // Task 60e — the forward steps execute real instructions.
    if (!backwards && !confirm_resume_if_corrupt()) return;

    rewind_refusal_.clear();
    if (debugger_window_) debugger_window_->clear_rewind_refusal();
    // GH #498 - Over and Out measure call depth with the tracker: on for exactly the step
    // (the step is synchronous inside the verb).
    source_step_in_flight_ = kind == SourceStep::Over || kind == SourceStep::Out;
    apply_data_needs();
    const jnext::dbg::Result r = dbg_.source_step(client_, kind);
    source_step_in_flight_ = false;
    apply_data_needs();
    if (r == jnext::dbg::Result::RefusedCorrupt) {
        warn_state_corrupt(name);
        return;
    }
    if (r != jnext::dbg::Result::Ok) {
        if (backwards) show_rewind_refusal();
        return;
    }
    apply_pause_state(true);
}

void DebuggerManager::on_source_step_into() {
    run_source_step(jnext::dbg::Debugger::SourceStep::Into, QObject::tr("Source Step Into"));
}

void DebuggerManager::on_source_step_over() {
    run_source_step(jnext::dbg::Debugger::SourceStep::Over, QObject::tr("Source Step Over"));
}

void DebuggerManager::on_source_step_out() {
    run_source_step(jnext::dbg::Debugger::SourceStep::Out, QObject::tr("Source Step Out"));
}

void DebuggerManager::on_source_step_back() {
    run_source_step(jnext::dbg::Debugger::SourceStep::Back, QObject::tr("Source Step Back"));
}

void DebuggerManager::on_source_reverse_continue() {
    run_source_step(jnext::dbg::Debugger::SourceStep::ReverseContinue,
                    QObject::tr("Reverse Continue"));
}

// ---------------------------------------------------------------------------
// Panel refresh
// ---------------------------------------------------------------------------

void DebuggerManager::refresh_window() {
    ++panel_refresh_count_;
    debugger_window_->refresh_panels();
    // Taken AFTER the redraw: a panel may itself touch the backend, and that
    // must not read as a change at the next tick.
    last_stamp_ = paused_stamp();
    last_stamp_valid_ = true;
}

DebuggerManager::PausedStamp DebuggerManager::paused_stamp() const {
    PausedStamp s;
    s.cycle = dbg_.time().master_cycle;
    s.revision = dbg_.state_revision();
    s.input_epoch = input_epoch_;
    s.regs = dbg_.registers();
    if (debugger_window_ && debugger_window_->source_panel())
        s.source_file_changed = debugger_window_->source_panel()->file_changed_on_disk();
    return s;
}

void DebuggerManager::refresh_panels() {
    if (remote_mgr_) {   // R1.4: the tick belongs to the shown target
        remote_mgr_->refresh_panels();
        return;
    }
    if (!enabled_ || !debugger_window_)
        return;

    // GH #278 WP0 — while paused the actions are refreshed with the panels.
    // Their enabled state has inputs no verb touches: an RZX recording or
    // playback started from the main window, the rewind buffer freed by Rewind
    // Buffer Size... = 0. Recomputed only by the verbs, Step Back and Jump Here
    // stayed enabled over them until the next verb, and the click was then
    // refused. (While running every such action is off whatever those inputs
    // are, and the verb that resumed has already said so.) So update_actions()
    // runs on every paused tick; it is cheap.
    if (dbg_.state().paused) {
        // GH #428 — the PANELS are redrawn only when something they show may
        // have changed (paused_stamp()). A paused machine with nothing
        // happening used to redraw everything, the Video tab's composited
        // frame included, fifty times a second.
        // The raster the panels show is the backend's (INS-06), which takes a
        // paused machine's snapshot at the query itself (GH #278 WP7).
        if (!last_stamp_valid_ || !(paused_stamp() == last_stamp_))
            refresh_window();
        update_actions();
    } else {
        // The Audio panel's Chips view is live: every tick while the panel is on
        // show (panel_on_show) with the Chips sub-tab current. It is its own
        // refresh, not refresh_window(), so the cadence of every other panel and
        // the paused-idle counts do not move.
        if (AudioPanel* ap = debugger_window_->audio_panel()) {
            if (debugger_window_->panel_on_show(ap) && ap->chips_on_show()) {
                ap->refresh_live();
                ++audio_live_refresh_count_;
            } else if (debugger_window_->panel_on_show(ap) && ap->scopes_on_show()) {
                // GH #536: the Scopes tab, live (the Chips branch above and its count are untouched).
                ap->refresh_scopes();
                ++audio_scope_refresh_count_;
            }
        }
        // Throttle refresh during running to ~4Hz.
        ++refresh_counter_;
        if (refresh_counter_ >= REFRESH_INTERVAL) {
            refresh_counter_ = 0;
            refresh_window();
        }
    }
}

void DebuggerManager::check_breakpoint_hit() {
    if (role_ == Role::Primary) tick_remote_();
    if (remote_mgr_) {   // R1.4: the local machine is released and unarmed while a remote is shown
        remote_mgr_->check_breakpoint_hit();
        return;
    }
    // GH #278 WP4c — another client's breakpoint change, pushed in the pump
    // that just ran, reaches the Breakpoints panel and the gutter now: the
    // model's listener only recorded it (REQ-qt-15b).
    bp_model_->sync();

    // GH #278 WP2 — the pause state is the BACKEND'S (CTL-13 `state()`), pulled
    // here once per tick, after the loop owner's pump (qt-frontend.md §4 as
    // built: no pause epoch exists, and a pull needs none — see there).
    const jnext::dbg::RunState st = dbg_.state();
    const bool paused = st.paused;

    // Auto-enable debugger when a magic breakpoint (or other external trigger)
    // pauses the emulator while the debugger window is not yet open.
    //
    // GH #219 made this the FRONTEND half of --persistent-breakpoints: an
    // ordinary breakpoint can now fire with the window shut, and this is what
    // forces it open on the hit. set_enabled(true) show()s, raise()s and
    // activateWindow()s, so no GUI call is needed anywhere in the core.
    // Pinned by debugger_persistent_bp_test PBPUI-02. Owner Q5: another
    // client's pause opens it too (PBPUI-08). The ONE exception is GH #306: a
    // pause made by the emulator window's own Pause control (matched by client
    // id, so another Gui/observer client still opens it) is exactly what that
    // control exists to do WITHOUT the debugger window.
    const bool own_pause =
        st.pause_reason.kind == jnext::dbg::PauseReason::Kind::User &&
        emulator_window_pause_client_ != jnext::dbg::CLIENT_NONE &&
        st.pause_reason.by == emulator_window_pause_client_;
    if (!enabled_ && paused && !own_pause) {
        set_enabled(true);
    }

    if (!enabled_)
        return;

    // Bring the window to the machine's state when they differ: a pause it has
    // not shown (breakpoint hit during run_frame(), a finished Step Over / Step
    // Out / run-to, another client's pause) gets the pause-edge sequence; a
    // resume it did not cause (another client's run) gets the running one.
    if (paused != shown_paused_)
        apply_pause_state(paused);
}

// ---------------------------------------------------------------------------
// Action state management
// ---------------------------------------------------------------------------

void DebuggerManager::update_actions() {
    if (debugger_window_) {
        bool is_paused = enabled_ && dbg_.state().paused;
        debugger_window_->update_actions(is_paused);
    }
}

void DebuggerManager::set_script_host(jnext::script::ScriptHost* host) {
    script_host_ = host;
    if (debugger_window_ && debugger_window_->script_panel())
        debugger_window_->script_panel()->set_host(host);
}
