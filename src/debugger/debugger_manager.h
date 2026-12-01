#pragma once

#include <optional>
#include <QList>
#include <QStringList>
#include <QObject>
#include <QAction>
#include <QPointer>
#include <QToolBar>
#include <deque>
#include <memory>

#include "debug/debug_keymap.h"
#include "debug/debugger.h"
#include "remote/dzrp/remote_session.h"
#include "platform/source_scheme.h"

class BreakpointModel;
namespace jnext { namespace script { class ScriptHost; } }
class QMainWindow;
class DebuggerWindow;

/// Manages the debugger enable/disable state, debug menu actions, toolbar,
/// and the separate debugger window with all panels.
/// Created by MainWindow when ENABLE_DEBUGGER is defined.
///
/// GH #278 WP2 — the Qt ADAPTER over the debugger backend (`jnext::dbg::Debugger`,
/// `debug/debugger.h`). The control verbs — run, pause, step into/over/out,
/// run to here, run to end of frame / scanline — are the backend's, and since
/// WP3 so are step back and rewind to frame (CTL-09/10); so are the pause state
/// the adapter reads, and the corruption observables the resume modal and the
/// rewind warning ask about (CTL-11). What stays here is Qt: the modal, the window, the
/// panels' paused/running presentation, the Qt signals.
///
/// THE ATTACH POLICY (qt-frontend.md §4 as built; manager decisions
/// 2026-09-29): the adapter is TWO backend clients.
///   * The WINDOW's client, attached exactly while the debugger window is open
///     — by `set_enabled(true)`, detached by `set_enabled(false)` — which
///     requests the live raster for as long and to which every verb — and
///     every NextREG / Audio panel write (WP4b) — is attributed. Not for the
///     process lifetime: an attached client ARMS the
///     machine, and a window that armed breakpoints while closed would change
///     GH #219's default (`debugger_persistent_bp_test` PBPUI-03).
///   * The GUI's BREAKPOINTS' owner, a non-arming OBSERVER client (REQ-qt-32)
///     held by the BreakpointModel for the manager's lifetime (GH #278 WP4c),
///     so the user's breakpoints outlive the window without arming anything.
/// A pause the window did not cause still opens it: the pause state is PULLED
/// from the backend on every tick, whoever is attached. The one exception
/// (GH #306): a pause made by the emulator window's own Pause control, a third
/// Qt client owned by MainWindow, whose id is set_emulator_window_pause_client().
///
/// The window hands the backend to its panels; since WP4a-d eleven of the 13
/// read through it (the Breakpoints panel through the manager's
/// BreakpointModel), and the Disassembly and Memory panels still take the
/// `Emulator*` until WP5 moves them. The window reaches the backend through
/// backend() for its rewind, trace and action controls (WP3).
class DebuggerManager : public QObject, private jnext::dbg::Listener {
    Q_OBJECT
public:
    /// `dbg` is the loop owner's backend (`QtApp::debugger()`) — the ONE
    /// `Debugger` of that machine; the adapter never constructs its own, and
    /// reaches the machine through nothing else (GH #278 WP7). It must outlive
    /// the manager.
    /// `Role::Session` is a second manager over a facade of another target (show_remote()): it makes no
    /// toolbar and does not wire the View > Debugger action, which stay the primary manager's.
    enum class Role { Primary, Session };
    DebuggerManager(QMainWindow* main_window, jnext::dbg::Debugger& dbg,
                    QObject* parent = nullptr, Role role = Role::Primary);
    ~DebuggerManager() override;

    /// Is the debugger currently enabled (window visible, breakpoint checks active)?
    bool is_enabled() const { return enabled_; }

    /// Enable or disable the debugger at runtime. Returns true if the
    /// debugger is in the requested state afterwards; returns FALSE only when
    /// a disable was DECLINED — the machine is corrupt (Task 60b) and the user
    /// refused to resume it (Task 60e), so the debugger stays enabled + paused.
    /// Callers that hide/close UI on disable must honour a false return.
    ///
    /// Task 60f: `prompt_on_corrupt` (default true) applies the Task 60e
    /// resume-gate on the disable/auto-resume path. Pass FALSE only from the
    /// app-quit path (MainWindow::closeEvent): quitting destroys the whole
    /// machine, so there is nothing to protect — the gate must not fire (it
    /// cannot be declined) and the disable always succeeds and returns true.
    bool set_enabled(bool enabled, bool prompt_on_corrupt = true);

    /// The per-TICK refresh, called from QtApp's post-frames step. Does nothing
    /// when the debugger is disabled. Running: every REFRESH_INTERVAL-th tick.
    /// Paused (GH #428): the panels are redrawn only when something they show
    /// may have changed since the last refresh (paused_stamp()); the actions
    /// are re-derived every tick.
    void refresh_panels();

    /// GH #428 — calls of DebuggerWindow::refresh_panels() made by this manager
    /// (whatever the reason) since the last take. The `ticks:` debug line
    /// reports it; the paused-idle rows pin it at 0 for an idle machine.
    uint64_t take_panel_refresh_count() {
        const uint64_t n = panel_refresh_count_ + (remote_mgr_ ? remote_mgr_->take_panel_refresh_count() : 0);   // a shown session's ticks are the shown ones
        panel_refresh_count_ = 0;
        return n;
    }

    /// Calls of AudioPanel::refresh_live() made by refresh_panels() since the
    /// last take: the Audio panel's per-frame refresh, counted apart from
    /// take_panel_refresh_count() (it is not a refresh_window() call).
    uint64_t take_audio_live_refresh_count() {
        const uint64_t n = audio_live_refresh_count_ + (remote_mgr_ ? remote_mgr_->take_audio_live_refresh_count() : 0);   // a shown session's ticks are the shown ones
        audio_live_refresh_count_ = 0;
        return n;
    }

    /// GH #536 - calls of AudioPanel::refresh_scopes() made by refresh_panels() since the last take:
    /// the Scopes sub-tab's per-frame refresh, counted apart from the Chips one above.
    uint64_t take_audio_scope_refresh_count() {
        const uint64_t n = audio_scope_refresh_count_ + (remote_mgr_ ? remote_mgr_->take_audio_scope_refresh_count() : 0);   // a shown session's ticks are the shown ones
        audio_scope_refresh_count_ = 0;
        return n;
    }

    /// Once per frame tick, after the loop owner's pump: read the backend's
    /// pause state and bring the window to it. A pause the window has not shown
    /// yet — a breakpoint, a watchpoint, a magic breakpoint, a finished step,
    /// another client's pause — is shown, opening the window first if it is
    /// closed (GH #219; owner Q5 for a remote client); a resume the window did
    /// not cause is shown too.
    void check_breakpoint_hit();

    /// Access the debugger window (may be null if not yet created).
    DebuggerWindow* debugger_window_ptr() const { return debugger_window_; }

    /// GH #1 — the user's debugger key bindings. Held HERE rather than only
    /// pushed at the window, because the window is created lazily: a rebind
    /// made before the debugger has ever been opened would otherwise be lost,
    /// and ensure_window() would build a window on the compiled-in defaults.
    /// Applies immediately when a window already exists.
    void set_keymap(const jnext::dbgkeys::Keymap& km);

    /// GH #374 - the emulator window's File > Reload Last File, which the debugger window's File menu
    /// forwards to. Held here because the window is created lazily (as set_keymap()).
    void set_reload_action(QAction* host);

    /// GH #387 - the annotations project file (.jdp): the one `--annotations` loaded at start-up (so
    /// Save writes back to it and nothing is unsaved), or the last one opened or saved. Empty = none yet.
    void set_annotations_file(const QString& path);
    QString annotations_file() const { return annotations_file_; }
    /// The user's labels and comments differ from the file last opened or saved (D11).
    bool annotations_unsaved() const {
        return dbg_.annotations_revision() != saved_revision_ || (remote_mgr_ && remote_mgr_->annotations_unsaved());
    }
    /// With unsaved annotations, ask Save / Discard / Cancel. True: go on (nothing unsaved, saved, or
    /// discarded); false: cancelled, or the save failed.
    bool confirm_discard_annotations();

    /// GH #420 - the directories the Source tab also searches for the source files
    /// a map names: the configured list (command line, else the saved one; MainWindow
    /// sets it) and, after it, the ones a Locate File... found this session, which a
    /// change of the configured list keeps. Held HERE for the same reason as the
    /// keymap: the window is created lazily. Announces the effective list when it changes.
    void set_source_dirs(const QStringList& configured);
    /// The effective list: configured, then located, exact duplicates dropped.
    QStringList source_dirs() const;

    /// GH #422 stage 2 - the Source tab's colour scheme. Held here for the same reason: the
    /// window is created lazily and a scheme set before it exists must still reach it.
    void set_source_scheme(SourceScheme scheme);
    SourceScheme source_scheme() const { return source_scheme_; }

    /// GH #417 - `--set debugger.attached=` for this run, handed to the window when it
    /// is built (it is created lazily). The file keeps its own value.
    /// GH #360 - `--set debugger.physical_addresses=` for this run, handed to the window
    /// when it is created; jnext.conf keeps its value until the Debug menu item is toggled.
    void set_physical_override(bool physical) { physical_override_ = physical; }
    void set_attach_override(bool attached) { attach_override_ = attached; }

    /// The saved "Sticky debugger window" setting (`[debugger] attached`), what the
    /// Preferences box shows. Never builds the window.
    bool saved_attach() const;
    /// Change it from Preferences: through the window's own toggle when it exists
    /// (file, menu tick, snap or detach), else straight into the file.
    void set_saved_attach(bool on);

    /// GH #278 WP3 — the backend this adapter drives, for the DebuggerWindow's
    /// own controls (rewind toolbar and menu, trace menu, action greying),
    /// which read it rather than the Emulator.
    jnext::dbg::Debugger& backend() const { return dbg_; }

    /// Epic #486 R1.4 - show the debugger on another target: a session of its own (a facade over `target`, its
    /// breakpoint model, its manager and window; nothing of the local window is rebound), the local
    /// window hidden. The local machine is released first: a paused one is resumed through the corruption
    /// gate (a declined resume refuses the switch) and the local client detaches, so it runs unarmed. False,
    /// nothing changed, when a remote is already shown or a switch is under way. `target` must outlive the
    /// session (until remote_released()). Opens the debugger when it was closed.
    bool show_remote(jnext::dbg::Target& target);
    /// End the remote session (its window is destroyed with deleteLater(), safe from its own slot) and show
    /// the local window again, as set_enabled(true) does. A no-op without a remote.
    void show_local();
    bool showing_remote() const { return remote_mgr_ != nullptr; }

    // ---- GH #517 (epic #486 R2.5): connect the debugger to ANOTHER jnext --------------------------
    /// What the Remote Target dialog and the status bar show.
    struct RemoteStatus {
        enum class Kind { Idle, Connecting, Connected, Failed, Lost };
        Kind    kind = Kind::Idle;
        QString text = QStringLiteral("Not connected");
    };
    /// The session copy of the remote.* settings (MainWindow hands the merged file + command line values).
    void set_remote_settings(const jnext::remote::dzrp::RemoteSettings& settings) { remote_settings_ = settings; }
    const jnext::remote::dzrp::RemoteSettings& remote_settings() const { return remote_settings_; }
    /// remote.program: the program on the remote whose sidecars (source map, symbols) load after a connect.
    void set_remote_program(const QString& program) { remote_program_ = program; }
    /// Start a connection (asynchronous: ticks of check_breakpoint_hit() complete it); `remember`: a success
    /// announces remote_settings_used() (the dialog's connect).
    /// False, nothing started, while one is pending. A session already on show is replaced when this one is ready.
    bool connect_remote(const jnext::remote::dzrp::RemoteSettings& settings, bool remember = false);
    /// --remote-target: connect with the session settings; a failure opens the dialog with the reason.
    void connect_at_start();
    /// End the session on show, or cancel the pending one; the local window comes back.
    void disconnect_remote();
    RemoteStatus remote_status() const { return status_; }
    /// The facade of the remote on show (null without one): the one `add_service` and the per-tick pump go to.
    jnext::dbg::Debugger* remote_backend() const;
    /// Debug > Remote Target... (one QAction, in the main window's and both debugger windows' Debug menus).
    QAction* remote_target_action() const { return remote_target_action_; }
    /// Debug > Upload Program... (the remote window's menu only; null for a secondary manager).
    QAction* upload_action() const { return upload_action_; }
    /// Raise the dialog (created on first use).
    void show_remote_target_dialog();
    /// Upload the NEX at `path` to the remote on show and leave it stopped at the entry point (GH #523);
    /// the action's file dialog calls this. False, with the reason in the status bar, when it did not.
    bool upload_remote_program(const QString& path);
    /// Test seams for the connect (memory link, token, resolver, clock); empty = the product path.
    void set_remote_seams_for_test(const jnext::remote::dzrp::RemoteSeams& seams) { remote_seams_ = seams; }
    bool remote_busy() const { return pending_ != nullptr || shown_ != nullptr; }
    /// The remote session's manager (null without one), for the window and its rows.
    DebuggerManager* remote_manager() const { return remote_mgr_; }

    /// GH #278 WP4c — the GUI's breakpoints, as backend subscriptions owned by
    /// the observer client. The Breakpoints panel, the disassembly and the
    /// window's Breakpoints menu all edit this one model.
    BreakpointModel& breakpoints() const { return *bp_model_; }

    /// GH #26 WP5 — the loop owner's script host (`QtApp`'s, the one
    /// `--script` loads into), for the Script tab. Null = no scripting.
    void set_script_host(jnext::script::ScriptHost* host);
    jnext::script::ScriptHost* script_host() const { return script_host_; }

    /// GH #306 — the id of MainWindow's Pause client. A pause whose `by` is
    /// this client does not open a closed debugger window. CLIENT_NONE = none.
    void set_emulator_window_pause_client(jnext::dbg::ClientId id) {
        emulator_window_pause_client_ = id;
    }

public slots:
    void on_run();
    void on_pause();
    void on_step_into();
    void on_step_over();
    void on_step_out();
    void on_run_to_eof();
    /// GH #372 - Debug > Run to Next Interrupt: run, and stop at the entry of the
    /// next maskable interrupt (PC 0x0038 in IM 1). Not a backend verb: a
    /// transient IntAck armed just before the run, which the backend drops at the
    /// next stop or Pause.
    void on_run_to_interrupt();
    void on_run_to_eosl();
    void on_step_back();
    void on_rewind_to_frame(uint32_t frame_num);
    void on_load_map_z88dk();
    void on_load_map_simple();
    /// GH #387: Map > Open Annotations..., Save Annotations, Save Annotations As...
    void on_open_annotations();
    void on_save_annotations();
    void on_save_annotations_as();
    /// Breakpoints > Save as Script... / Load from Script...: this GUI's own breakpoints as a `.jds`
    /// file of plain `stop` rules, and back (script/bp_script.h). Load adds to the current set.
    void on_save_breakpoints_script();
    void on_load_breakpoints_script();
    /// GH #389 stage C: Map > Import > skoolkit Control Files... / Ghidra Symbols... (several files, one
    /// store change) and Map > Export > the same two (a directory).
    void on_import_skoolkit();
    void on_import_ghidra();
    void on_export_skoolkit();
    void on_export_ghidra();
    /// GH #390: Map > Load MAP File > sjasmplus Format (`--sym` / `--exp`).
    void on_load_map_sjasmplus();
    /// CAP-SRC: the Source tab's Load Memory.txt... and Load Source Map... buttons.
    void on_load_nextbuild_memory();
    void on_load_sld();
    /// GH #420: the Source tab's Locate File... found `dir`; searched from now on.
    void on_source_dir_located(const QString& dir);
    /// CAP-SRC: the Source tab's step buttons: step by source statement over
    /// the loaded source map (doc/design/SOURCE-LEVEL-DEBUGGING.md).
    void on_source_step_into();
    void on_source_step_over();
    void on_source_step_out();
    void on_source_step_back();
    void on_source_reverse_continue();

    /// CAP-SRC: what a program load's sidecar search refused (the backend's
    /// `SidecarLoad::problem`): logged at warn, named in the main window's
    /// status bar and, while no source map is loaded, in the Source tab. An
    /// empty one clears it. Called after every program landing (a local load, an
    /// upload, the connect-time program): into a paused machine it also re-centres
    /// the Disassembly on the PC, the entry point (the Source tab follows the PC through the refresh).
    void report_sidecars(const jnext::dbg::Debugger::SidecarLoad& result);

    /// Issue #39: re-snap the debugger window to the emulator window's edge.
    /// Called on every main-window Move/Resize, and by the debugger's own
    /// Window > "Attach to Emulator Window" toggle when it is switched back on.
    /// A no-op when the debugger window is hidden, detached, or the platform
    /// forbids self-positioning.
    void reposition_debugger_window();

signals:
    /// The shown target changed: true = a remote, false = the local machine.
    void target_changed(bool remote);
    /// The remote session is gone (its window, manager and facade destroyed): its target may be freed.
    void remote_released();
    /// The remote session's status changed (the dialog follows it).
    void remote_status_changed();
    /// A dialog connect reached Ready with these settings: MainWindow remembers them (jnext.conf).
    void remote_settings_used(const jnext::remote::dzrp::RemoteSettings& settings);
    /// The user answered Yes to saving a directory Locate File... added (GH #420);
    /// MainWindow appends it to the saved list.
    void source_dir_save_requested(const QString& dir);
    /// The effective source search path changed (GH #420); MainWindow logs it (the
    /// debugger layer names no logger).
    void source_dirs_changed(const QStringList& effective);
    void paused();
    void resumed();
    void enabled_changed(bool enabled);

protected:
    bool eventFilter(QObject* obj, QEvent* event) override;

private:
    // Epic #486 R1.4: the one remote session, if any. `remote_session_` owns the facade, the session manager
    // and its window; `remote_mgr_` is that manager.
    QPointer<QObject> remote_session_;
    /// Sessions end_remote_() handed to deleteLater(): ~DebuggerManager destroys the ones whose turn never came.
    QList<QPointer<QObject>> ending_sessions_;
    QPointer<DebuggerManager> remote_mgr_;
    bool switching_ = false;   ///< show_remote() / the end of a session is running: no re-entry

    // GH #517: the connect machinery. `pending_` is a session connecting, `shown_` the one whose target is on
    // show, `retiring_` those whose facade is being destroyed (FIFO, one pop per remote_released()): a target
    // always outlives its facade.
    void tick_remote_();
    void finish_connect_();
    void set_status_(RemoteStatus::Kind kind, const QString& text);
    void report_connect_failure_(const QString& why);
    void note_lost_();
    jnext::remote::dzrp::RemoteSettings remote_settings_;
    jnext::remote::dzrp::RemoteSeams    remote_seams_;
    QString                             remote_program_;
    std::unique_ptr<jnext::remote::dzrp::RemoteSession> pending_;
    std::unique_ptr<jnext::remote::dzrp::RemoteSession> shown_;
    std::deque<std::unique_ptr<jnext::remote::dzrp::RemoteSession>> retiring_;
    RemoteStatus status_;
    QAction*     remote_target_action_ = nullptr;
    QAction*     upload_action_ = nullptr;
    void refresh_upload_action_();
    QPointer<QWidget> remote_dialog_;
    bool in_remote_tick_ = false;
    bool switch_queued_ = false;
    bool lost_noted_ = false;
    bool remember_connect_ = false;
    bool start_connect_ = false;   ///< the pending connect is --remote-target's: a failure opens the dialog
    Role role_ = Role::Primary;
    /// Leave the remote session. `show_local_window`: re-open the local window (show_local()); else the local
    /// debugger is disabled as well (the remote window was closed) unless `disable_local` is false (the caller
    /// is set_enabled(false) itself, which goes on to disable it).
    void end_remote_(bool show_local_window, bool disable_local = true);
    /// What set_enabled(true) does to open the window: attach, create, show, seed, refresh.
    void open_window_();

    /// GH #389: the bodies of Map > Import / Export (`skoolkit` selects the format).
    void import_re_files(bool skoolkit);
    void export_re_files(bool skoolkit);
    bool save_annotations_to(const QString& path);
    bool save_breakpoints_script_to(const QString& path);
    bool load_breakpoints_script_from(const QString& path);
    QString  bp_script_file_;   // the last path either Breakpoints script dialog used (not persisted)
    QString  annotations_file_;
    uint64_t saved_revision_ = 0;   // annotations_revision() at the last open / save / --annotations
    /// GH #428 — everything a paused panel can show that a tick can see
    /// change: the CPU register file (a direct core write, as the tests and host
    /// actions make), the master clock (steps, run-to, rewinds), the backend's state
    /// revision (writes from any client, metadata verbs, cold boots), the
    /// host-input epoch (a key / mouse button / wheel event anywhere in the
    /// app: the generic catch-all for host-side changes made on user input,
    /// e.g. the CPU-speed menu writing NR 0x07), and the loaded source file
    /// changing on disk.
    struct PausedStamp {
        uint64_t cycle = 0, revision = 0, input_epoch = 0;
        bool source_file_changed = false;
        Z80Registers regs{};   // the whole register file: a direct core write behind the backend
        static bool same(const Z80Registers& a, const Z80Registers& b) {
            return a.AF == b.AF && a.BC == b.BC && a.DE == b.DE && a.HL == b.HL &&
                   a.AF2 == b.AF2 && a.BC2 == b.BC2 && a.DE2 == b.DE2 && a.HL2 == b.HL2 &&
                   a.IX == b.IX && a.IY == b.IY && a.SP == b.SP && a.PC == b.PC &&
                   a.MEMPTR == b.MEMPTR && a.I == b.I && a.R == b.R && a.IFF1 == b.IFF1 &&
                   a.IFF2 == b.IFF2 && a.IM == b.IM && a.Q == b.Q && a.halted == b.halted &&
                   a.IncDecZ == b.IncDecZ;
        }
        bool operator==(const PausedStamp& o) const {
            return same(regs, o.regs) && cycle == o.cycle && revision == o.revision &&
                   input_epoch == o.input_epoch &&
                   source_file_changed == o.source_file_changed;
        }
    };
    PausedStamp paused_stamp() const;
    /// Redraw the window and remember what it was drawn from.
    void refresh_window();

    PausedStamp last_stamp_;
    bool last_stamp_valid_ = false;
    uint64_t input_epoch_ = 0;
    uint64_t panel_refresh_count_ = 0;
    uint64_t audio_live_refresh_count_ = 0;
    uint64_t audio_scope_refresh_count_ = 0;

    /// The five source steps share one body: the corruption gate, the verb,
    /// and the refusal / pause bookkeeping `on_step_back()` does.
    void run_source_step(jnext::dbg::Debugger::SourceStep kind, const QString& name);

    void create_debug_toolbar();
    void ensure_window();
    void update_actions();

    /// GH #369: the CPU panel's T-state count restarts at the current time.
    void restart_tstate_count();

    /// THE ATTACH POLICY, in one place (see the class comment): become a
    /// backend client and request the live raster / stop being one.
    /// Idempotent.
    void attach_backend();
    void detach_backend();

    /// GH #498 - what the window asks of the backend depends on what is on show: call
    /// tracking while the Call Stack or Variables panel is on show or a source Step Over / Out
    /// runs, the live raster while the Video panel is. Each request is sent only when it changes.
    /// Called after the window opens, on DebuggerWindow::panels_on_show_changed and around a
    /// source step.
    void apply_data_needs();
    bool call_stack_requested_ = false;
    bool audio_scope_requested_ = false;
    bool raster_requested_ = false;
    bool audio_log_requested_ = false;   ///< GH #531, #534: the Audio panel's Log or Tracker tab is on show
    bool source_step_in_flight_ = false;

    /// The four paused-only panels (CPU, Disassembly, Stack, Call Stack).
    void set_panels_paused(bool paused);

    /// GH #278 WP4b/WP5 — the three panels that WRITE through the backend
    /// (NextREG, Audio, Memory) attribute their writes to the window's client: `client_`, which
    /// is CLIENT_NONE while the window is closed. Pushed on every attach and
    /// detach, and when the window is built.
    void set_panels_client();

    /// THE ONE pause-state transition of the window — the eleven copies of the
    /// panel sequence every verb used to carry. Paused: the four panels
    /// frozen, `paused()`, the disassembly re-centred on PC, a full refresh,
    /// the paused actions. Running: the four panels released, `resumed()`, the
    /// running actions. Records what the window now shows, which is what
    /// check_breakpoint_hit() compares the backend's state against.
    void apply_pause_state(bool paused);

    /// Task 60e: a step back or rewind whose restore tore the machine (the
    /// backend's `RefusedCorrupt`) is surfaced to the user — status bar and a
    /// modal naming the subsystem from the backend's incident (CTL-11). Called
    /// ONLY for `RefusedCorrupt`: a benign refusal (`RefusedUnavailable` —
    /// empty buffer, trace off, frame out of range — or `RefusedRzx`) never
    /// reaches it. `op` names the operation for the message.
    void warn_state_corrupt(const QString& op);

    /// Task 60e — THE single choke point every resume/step/execute path must
    /// pass through. Returns true if it is safe to proceed. If the machine is
    /// corrupt (failed rewind, Task 60b) and this incident has not yet been
    /// acknowledged, it shows a modal Yes/No warning (default No): on Yes it
    /// records the acknowledgment and returns true; on No it returns false and
    /// the caller MUST abort (stay paused). Every new corruption incident
    /// re-prompts. When the machine is clean it is a cheap no-op returning
    /// true. The policy, and the acknowledgment, are the BACKEND'S (CTL-11:
    /// `resume_blocked_by_corruption()` / `acknowledge_corruption()`), so the
    /// modal gates exactly what the backend's verbs would refuse.
    bool confirm_resume_if_corrupt();

    QMainWindow* main_window_;
    jnext::dbg::Debugger& dbg_;

    /// GH #278 WP4c — owned (a QObject child); holds the observer client.
    BreakpointModel* bp_model_ = nullptr;

    bool enabled_ = false;

    /// The backend client this window is while it is open (CLIENT_NONE while
    /// closed). Every verb is attributed to it.
    jnext::dbg::ClientId client_ = jnext::dbg::CLIENT_NONE;

    // jnext::dbg::Listener, installed for `client_` — only `on_log` and `on_reset`
    // are used. `on_log` RECORDS the backend's `REWIND REFUSED:` line (pushed
    // synchronously inside the refused verb), and the slot that called the verb
    // shows it. `on_reset` records a T-state count restart (GH #369) and draws
    // one label. No window-wide UI work in a push; the pause state stays PULLED
    // (check_breakpoint_hit()).
    void on_paused(const jnext::dbg::PausedInfo&) override {}
    void on_resumed(jnext::dbg::ClientId) override {}
    void on_reset(jnext::dbg::ResetKind) override { restart_tstate_count(); }
    void on_frame_ended(uint32_t) override {}
    void on_subscriptions_changed(jnext::dbg::EventKindMask) override {}
    void on_exit_requested(int) override {}
    void on_log(jnext::dbg::LogLevel level, const std::string& text) override;

    /// The reason the last rewind verb was refused, as recorded by on_log().
    std::string rewind_refusal_;
    /// Show `rewind_refusal_` in the debugger window's status bar, if any.
    void show_rewind_refusal();

    // The separate debugger window (created lazily on first enable)
    DebuggerWindow* debugger_window_ = nullptr;
    jnext::dbgkeys::Keymap keymap_;      // GH #1
    QPointer<QAction> reload_action_;    // GH #374
    std::optional<bool> attach_override_;   // GH #417
    std::optional<bool> physical_override_; // GH #360
    QStringList configured_source_dirs_;    // GH #420
    SourceScheme source_scheme_ = SourceScheme::Auto;   // GH #422 stage 2
    QStringList located_source_dirs_;
    /// Hand the effective list to the Source tab (if the window exists) and log it.
    void push_source_dirs(bool log);

    // Enable/disable action (points to View menu's Debugger action)
    QAction* enable_action_ = nullptr;

    QToolBar* debug_toolbar_ = nullptr;

    // Refresh throttle
    int refresh_counter_ = 0;
    static constexpr int REFRESH_INTERVAL = 12;

    /// Which pause state the window last SHOWN (apply_pause_state()). Not a
    /// copy of the machine's state — that is the backend's, read on every tick
    /// — but the window's own: check_breakpoint_hit() applies the machine's
    /// state when the two differ. The enable seeds set the panels without it,
    /// so a pause found already in force when the window opens still gets the
    /// full pause-edge sequence on the next tick, as it always has.
    bool shown_paused_ = false;
    jnext::dbg::ClientId emulator_window_pause_client_ = jnext::dbg::CLIENT_NONE;   // GH #306
    jnext::script::ScriptHost* script_host_ = nullptr;   // GH #26 WP5
    /// Counts the remote sessions shown (GH #522): a stale answer is told from the live session by it, never by an address.
    unsigned remote_gen_ = 0;
};
