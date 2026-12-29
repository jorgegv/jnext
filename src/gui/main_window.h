#pragma once

#include <optional>
#include <QMainWindow>
#include <QMessageBox>
#include <QLabel>
#include <QActionGroup>
#include <QPoint>
#include <QPointer>
#include <QStringList>
#include <functional>
#include <memory>
#include <string>
#include <vector>
#include <SDL3/SDL.h>
#include "core/emulator_config.h"
#include "core/sdcard_provisioner.h"   // GH #593: DownloadFn
#include "core/update_check.h"          // GH #593
#include "gui/app_config.h"
#include "gui/recent_files.h"          // GH #616
#include "input/joy_assign.h"
#include "gui/host_shortcuts.h"       // GH #403
#include "platform/pointer_capture.h"
#include "platform/quick_snapshot_chord.h"   // jnext::QuickAction (GH #386)
#include "platform/sdcard_manager.h"        // GH #558: sdmanager::Remembered
#include "debug/events.h"        // ClientId — GH #306 pause client

class Emulator;
class EmulatorWidget;
class MouseDispatcher;
class UpdateChecker;
class QTimer;
class QMouseEvent;
class QWheelEvent;
class QFocusEvent;
class QDragEnterEvent;
class QDragMoveEvent;
class QDropEvent;
class PokDialog;
class TapeBrowserDialog;
#ifdef ENABLE_DEBUGGER
class DebuggerManager;
#endif
namespace jnext { namespace dbg { class Debugger; } }
namespace jnext { namespace pok { class Session; struct PokFile; } }
namespace program_archive { class ProgramArchive; }

/// Main emulator window — QMainWindow shell with emulator viewport, menu bar,
/// toolbar, and status bar.  Keyboard events are dispatched to a configurable callback.
///
/// The window is non-resizable; scale is changed via the View menu (2x/3x/4x)
/// or F2 key. The EmulatorWidget is always an exact integer multiple of
/// 640×512 (in-memory 640×256 framebuffer with vertical 2× scaling — square
/// pixels for 4:3 CRT-faithful geometry, G104 Phase 7).
namespace jnext { namespace script { class ScriptHost; } }

class MainWindow : public QMainWindow {
    Q_OBJECT
public:
    explicit MainWindow(QWidget* parent = nullptr);
    // Out-of-line so unique_ptr<MouseDispatcher> can use a forward
    // declaration in this header.
    ~MainWindow() override;

    /// Access the central emulator display widget.
    EmulatorWidget* emulator_widget() { return emulator_widget_; }

    /// GH #278 WP2 — the debugger backend of the machine set_emulator() binds:
    /// the loop owner's ONE `jnext::dbg::Debugger` (`QtApp::debugger()`), which
    /// the DebuggerManager adapts. Call it BEFORE set_emulator(); the pointer
    /// must outlive this window. In a debugger build, set_emulator() without
    /// it throws `std::logic_error` — a window with no debugger is a wiring
    /// error, never a quiet state.
    void set_debugger(jnext::dbg::Debugger* dbg) { debugger_ = dbg; }
    /// GH #26 WP5 — the loop owner's script host, for the debugger window's
    /// Script tab. Before or after set_emulator(); null = no scripting.
    void set_script_host(jnext::script::ScriptHost* host);

    /// Set the emulator pointer for direct callbacks.
    /// When ENABLE_DEBUGGER is defined, also creates the DebuggerManager (over
    /// the backend set_debugger() supplied; throws `std::logic_error` if none).
    /// Also shows the emulator's machine type (sync_machine_type_display()).
    void set_emulator(Emulator* emu);

    /// Show the running machine in the status bar and the Machine > Machine
    /// Type checkmark. set_emulator() calls it, at startup and after every cold
    /// boot, which is what makes a --machine given on the command line and the
    /// machine an RZX playback switches to (emulator_boot_machine()) visible.
    void sync_machine_type_display();

    /// Task 60c/79 — re-seed this window's host input dispatchers (Kempston
    /// mouse) from the restored emulator state after a rewind / save-load.
    /// Invoked from QtApp's combined on_input_state_restored fan-out.
    void resync_input_dispatchers();

    /// Task 79 / GH #311 — rebuild the two Joy Source submenus from the
    /// emulator's effective per-connector source and controller assignment and
    /// the controllers currently present (joy_device_provider). Called by QtApp
    /// after it has wired the sources (startup + cold boot) and from the host's
    /// on_devices_changed (hot-plug), so the menu reflects the live state.
    void sync_joy_source_menu();

    /// GH #311 — where the Input menu and Preferences get the list of present
    /// controllers (GamepadHost::devices() in the Qt frontend). Without one
    /// the lists simply show no controllers.
    void set_joy_device_provider(std::function<std::vector<JoyDeviceInfo>()> p) {
        joy_device_provider_ = std::move(p);
    }

#ifdef ENABLE_DEBUGGER
    DebuggerManager* debugger_manager() { return debugger_mgr_; }
#endif

    /// GH #306 — bring the Machine > Pause checkmark and the status bar's
    /// "Paused" cell to the BACKEND'S pause state (`state().paused`), whoever
    /// caused it. Pulled: QtApp calls it once per tick (post_frames()), and
    /// toggle_pause() calls it after its own verb. The backend stays the only
    /// place that records whether the machine is paused.
    void sync_pause_state();

    /// Set the callback for key events.
    /// Signature: (SDL_Scancode scancode, bool pressed).
    using KeyCallback = std::function<void(SDL_Scancode, bool)>;
    void set_key_callback(KeyCallback cb) { key_callback_ = std::move(cb); }

    /// GH #268 — "this window can no longer see key-ups". Fired on every
    /// focus-out: a Qt popup or another window has taken the keyboard, so the
    /// key-up half of anything currently held will be delivered THERE and never
    /// here. The receiver releases every guest key it is holding; see
    /// `host_key_latch::Router::release_all()` for what goes wrong otherwise.
    using KeyboardLostCallback = std::function<void()>;
    void set_keyboard_lost_callback(KeyboardLostCallback cb) {
        keyboard_lost_callback_ = std::move(cb);
    }

    /// GH #386 - a Quick Save / Quick Load is a host action that must take its
    /// turn behind the keys typed before it (host_key_latch::Router::
    /// on_host_action). With a callback set, the File menu and the chord hand
    /// the request to it instead of acting; the frontend later calls
    /// quick_save_now() / quick_load_now(). Unset, they act at once.
    using QuickAction = jnext::QuickAction;
    using HostActionCallback = std::function<void(QuickAction)>;
    void set_host_action_callback(HostActionCallback cb) { host_action_callback_ = std::move(cb); }
    void quick_save_now();
    void quick_load_now();

    /// GH #492 - File > Save Bug Report...: the writer's file name for the loaded program
    /// (`PROGRAM.YYYYMMDDhhmm.jnext-bug.zip`, local time), the name the dialog proposes.
    QString proposed_bug_report_name() const;

    /// GH #492 - write the bug report to `path` and say so in the status bar (or, on failure, in a
    /// dialog unless unattended). The settings file is included (the Qt frontend reads it). False when
    /// there is no machine or debugger backend, or the write failed. What the menu entry does once
    /// the file dialog has named a path; the unit suite calls it directly.
    bool save_bug_report_to(const QString& path);

    /// Toggle between windowed and fullscreen mode.
    void toggle_fullscreen();

    /// Set integer scale factor (2-4) and resize window accordingly.
    /// Only effective in windowed mode.
    void set_scale(int factor);

    /// Cycle through scale factors 2x -> 3x -> 4x -> 2x.
    /// Only effective in windowed mode.
    void cycle_scale();

    void set_crt_filter(bool enabled);
    bool crt_filter() const;
    /// GH #594 - View > Full Border (the Emulator's display setting).
    void set_full_border(bool on);
    bool full_border() const;

    /// The OpenGL CRT shader, in the style last given to the widget (View menu /
    /// Preferences). Choosing it switches the scanline mode off and the other way
    /// round. False when this build has no OpenGL support; see
    /// EmulatorWidget::set_crt_shader().
    bool set_crt_shader(bool enabled);
    bool crt_shader() const;

    bool is_fullscreen() const { return is_fullscreen_; }
    int current_scale() const { return current_scale_; }

    /// Set callback for emulator speed changes.
    using SpeedCallback = std::function<void(double)>;
    void set_speed_callback(SpeedCallback cb) { speed_callback_ = std::move(cb); }

    // Issue #35 — the degradation policy lives in the frame sequencer, which
    // the frontend owns, so Preferences routes it the same way as the speed
    // multiplier rather than reaching into the emulator.
    using WhenSlowPreferCallback = std::function<void(audio_pacing::WhenSlowPrefer)>;
    void set_when_slow_prefer_callback(WhenSlowPreferCallback cb) {
        when_slow_prefer_callback_ = std::move(cb);
    }

    // GH #626 - the controller mappings file lives in the GamepadHost the frontend
    // owns; Preferences hands it the (possibly unchanged) path on every Apply.
    using GamepadMappingsCallback = std::function<void(const std::string&)>;
    void set_gamepad_mappings_callback(GamepadMappingsCallback cb) {
        gamepad_mappings_callback_ = std::move(cb);
    }

    // Task 70 — file load from the menu triggers a full cold boot (as if the
    // file had been passed with --load at startup). The frontend (QtApp)
    // supplies this; MainWindow does not touch the emulator directly for loads.
    // The bool is GH #228: true only when the user confirmed the experimental
    // NEX V1.3 warning dialog for THIS file, so the boot may set
    // EmulatorConfig::allow_experimental_nex_v13 for this load alone.
    using LoadFileCallback = std::function<void(const std::string&,
                                                bool allow_experimental_nex_v13)>;
    void set_load_file_callback(LoadFileCallback cb) { load_file_callback_ = std::move(cb); }

    // GH #228 — everything on_load_nex() does AFTER the file picker returns:
    // the routes-to-NEX check, the version probe, the experimental-V1.3
    // warning dialog (Proceed/Cancel, Cancel default), and the
    // load_file_callback_ invocation with the allow bool. Public and separate
    // from the picker precisely so nex_v13_dialog_test can drive the REAL
    // dialog-to-decision wiring — the picker itself is modal and untestable,
    // and this glue once had zero coverage (a Cancel-grants inversion kept
    // every suite green).

    // ── The file-dialog FILTERS, as data (GH #27 S8) ────────────────────
    //
    // Built here rather than inline in the slots so they can be ASSERTED. A
    // filter string that lives only inside a `QFileDialog::getOpenFileName`
    // call is unreachable from a test, and going stale is the one thing a new
    // format's filter reliably does. `load_error_test` pins both.
    //
    // `save_filter` takes the machine because the right default differs: a
    // `.jns` is the only format that can represent a Next at all, and on a
    // 48K/128K/+3 a `.sna` is what other emulators read (design §15.2).
    static QString load_filter();
    static QString save_filter(bool next_machine);

    /// `jns_probed`: the caller has already probed a .jns (digest included), so
    /// the .jns probe is not repeated (GH #386: it re-read the whole SD card).
    void handle_load_path(const QString& path, bool jns_probed = false);

    /// GH #406 - File > Recent Files. The submenu, the slot its entries and the
    /// two load dialogs use, and the seed those dialogs start from (the most
    /// recent file when it is still in the last load directory, else that
    /// directory). Public for the reason given at handle_load_path().
    QMenu* recent_menu() const { return recent_menu_; }
    QAction* reload_last_action() const { return reload_last_action_; }

    /// GH #616 - Reload on change (startup.reload_on_change). One poll of the
    /// newest Recent Files entry: when its file has changed and held still for
    /// a poll, File > Reload Last File runs. The 500 ms timer calls it; public
    /// for the reason given at handle_load_path(), so a test drives it without
    /// sleeping. reload_on_change_active() is whether the timer is running.
    void reload_on_change_tick();
    bool reload_on_change_active() const;

    /// GH #406 - the startup --load: `file` is what the frontend will load
    /// (an archive member's extracted copy), `shown` what the user named; when
    /// load_finished() reports `file` worked, `shown` joins the recent list.
    void set_startup_load(const std::string& file, const std::string& shown) {
        startup_load_file_ = file;
        startup_load_shown_ = shown;
    }

    /// GH #406 - a startup `--load x.rzx` is played by the frontend, not loaded
    /// through load_finished(): it calls this once playback has started.
    void startup_rzx_started(const std::string& file) { load_finished(file, true); }

    void on_recent_file(const QString& path);

    /// A file the desktop asked JNext to open: on macOS a Finder double-click,
    /// Open With, or a drop on the Dock icon (a QFileOpenEvent, see
    /// gui/desktop_open.h). The window comes forward. `at_launch`: JNext was
    /// started to open it, so it loads straight away, as File > Load would.
    /// Otherwise whatever is running would be lost, so it asks first (Cancel
    /// is the default); an unattended run asks nobody and loads nothing.
    void open_from_desktop(const QString& path, bool at_launch);

    /// The question open_from_desktop() asks a running window. Injectable for
    /// the same reason as set_confirm_restart_callback(); when unset it is
    /// confirm_desktop_open_dialog(). Returns true to load.
    using ConfirmDesktopOpenCallback = std::function<bool(const QString& path)>;
    void set_confirm_desktop_open_callback(ConfirmDesktopOpenCallback cb) {
        confirm_desktop_open_callback_ = std::move(cb);
    }
    /// The real dialog: Open / Cancel, Cancel the default and the Esc button.
    bool confirm_desktop_open_dialog(const QString& path);

    /// Files dropped on the window: what the user may do with them. Run It = File > Load (one file of a type JNEXT
    /// loads); Copy = the SD card file manager, which holds them until the user opens a folder and clicks Copy Here.
    enum class DropChoice { Run, Copy, Cancel };
    using DropChoiceCallback = std::function<DropChoice(const QStringList& paths, bool can_run, bool can_copy)>;
    void set_drop_choice_callback(DropChoiceCallback cb) { drop_choice_callback_ = std::move(cb); }
    /// The real question: Run It (only when can_run), Copy to the SD Card... (only when can_copy), Cancel (default, Esc).
    DropChoice drop_choice_dialog(const QStringList& paths, bool can_run, bool can_copy);
    /// What a drop does, after the drag has finished (dropEvent defers to it). Public so a test can drive it.
    void offer_drop(const QStringList& paths);
    /// Run It is offered for exactly one regular file of a loadable type (the program, archive and POK tables).
    static bool drop_can_run(const QStringList& paths);

    QString load_dialog_seed() const;
    /// GH #417 - the directory every file dialog that opens "where the last load was"
    /// starts in (Load, Open Tape, Open POK, Save to Tape): this session's value, else the
    /// saved one. The ONE reader of the saved `last_load_dir` (PA-34 greps for it).
    QString session_load_dir() const {
        return session_.last_load_dir.value_or(app_config_.data().last_load_dir);
    }
    /// GH #417 - where File > Save Screenshot... opens: this session's directory.
    QString screenshot_dialog_seed() const {
        return session_.screenshot_dir.value_or(app_config_.data().screenshot_dir);
    }

    /// GH #392 - the window's POK session and whether its dialog is showing
    /// (an archive's bundled trainers make a session without opening it).
    const jnext::pok::Session* pok_session() const { return pok_.get(); }
    bool pok_dialog_visible() const;

    /// GH #381 - everything Machine > POK Trainers... does AFTER its file picker
    /// returns, and what File > Load of a .pok does instead of a cold boot: read
    /// the file, make it the window's POK session (replacing the previous one,
    /// whose trainers stay in memory but whose undo is forgotten) and show the
    /// trainers dialog. A file that cannot be read, or holds no trainer, is said
    /// in the status bar and the log and, unless unattended, in a dialog; returns
    /// false. Public and separate from the picker for the reason given at
    /// handle_load_path().
    bool open_pok_file(const QString& path);

    // The File menu's RZX actions — everything each does AFTER its file picker
    // returns. Public and separate from the pickers for the reason given at
    // handle_load_path(): rzx_menu_test drives the REAL dialogs, and the
    // dialogs are the point. A recording that cannot be written, one that
    // would replace a running recording, and a file that cannot be played are
    // each SAID to the user; before, the first two were a log line nobody
    // sees and the last was nothing at all.
    void handle_rzx_record_path(const QString& path);
    /// File > Save Snapshot behind its picker: `path` (a suffix is added when it has none of .sna, .szx, .nex, .jns).
    void handle_save_snapshot_path(QString path);
    void handle_rzx_stop();
    void handle_rzx_play_path(const QString& path);

    /// A reset ended the RZX recording to `path` (Emulator::end_rzx_at_reset()):
    /// say so on the status bar and, when the file could not be written,
    /// in a dialog — posted to the event loop, because the frontend calls
    /// this from inside a frame tick, where a modal loop would re-enter it.
    /// No dialog in an unattended run (set_unattended()): nobody would answer
    /// it, and its exit status carries the failure instead.
    void rzx_recording_ended_by_reset(const QString& path, bool written);

    /// The run ends by itself (--delayed-automatic-exit*), so nobody is at the
    /// window: failures are logged and fail the exit status rather than asked
    /// about in a dialog. Set by QtApp. Whether a recording was named on the
    /// command line says nothing about this — an interactive session can be
    /// started with --rzx-record.
    void set_unattended(bool unattended) { unattended_ = unattended; }
    bool unattended() const { return unattended_; }

    // The post-picker half of Tape > Open Tape File, split out for the same
    // reason (load_error_test drives it): attaches the tape in the mode the
    // Fast Load toggle shows, and reports a file the loader refuses.
    void handle_tape_path(const QString& path);
    // GH #402 - the one fast/real-time setting: Tape > Fast Load checked = fast.
    bool tape_fast_load() const { return !tape_fast_action_ || tape_fast_action_->isChecked(); }

    // GH #89 — the post-picker half of Tape > Start Saving..., split out like
    // handle_tape_path(): arms saving to `path` as --tape-save would, and
    // reports a refusal (an RZX running, a file that cannot be used) in a dialog.
    void handle_tape_save_path(const QString& path);

    // GH #93 — the post-picker half of File > Insert SD Card Image…, and File >
    // Eject SD Card (`path` empty), split out like handle_tape_path() so a
    // suite can drive them without a file dialog. They REQUEST the change
    // (Emulator::request_sd_card_change()); the frontend performs it at the end
    // of its tick. A refusal is reported at once, in a dialog.
    void handle_sd_card_path(const QString& path, int slot = 0);
    /// GH #555 S6: File > Upgrade SD Card..., Go Back to the Previous SD Card, Delete the Previous
    /// SD Card Backup. The enablement and the delete label (with the backup's size) follow
    /// sdcard::backup::menu_state(); refreshed whenever the File menu opens.
    void refresh_card_set_actions();
    QAction* upgrade_sd_action()      const { return upgrade_sd_action_; }
    QAction* go_back_sd_action()      const { return go_back_sd_action_; }
    QAction* delete_backup_action()   const { return delete_backup_action_; }
    QAction* sd_manager_action()      const { return sd_manager_action_; }   // GH #558
    /// GH #568: the ZRCP `sd-file-add` of a running jnext, asked for by another process. The copy is
    /// sdmanager::remote_add(); what the window adds is the busy refusal: an upgrade or a go back runs FatFs on a
    /// worker thread under processEvents, FatFs is not reentrant, so a copy to EITHER card in that window is refused.
    jnext::remote::zrcp::SdFileAddReply remote_sd_file_add(const jnext::remote::zrcp::SdFileAddRequest& r);
    /// Test seams of the live card-set flow (sdcard_menu_test): called just before the work (the card is out
    /// of the machine), and standing in for provision_sd_card in an upgrade. Empty in production.
    std::function<void()>                    card_op_before_work_for_test;
    std::function<bool(std::string& err)>    card_op_upgrade_work_for_test;

    /// The frontend performed the change (`image` empty = eject; `error` empty
    /// = success): say so on the status bar, and in a dialog — posted to the
    /// event loop, as this is called from inside a frame tick — when it failed.
    void sd_card_change_finished(const QString& image, const QString& error, int slot = 0);

    // A load that failed: one warning dialog naming the file (the loader's
    // log line says why). Shown now — callers inside the frame tick use
    // load_finished(), which defers it.
    void report_load_failure(const QString& path);

    // The frontend calls this once the load a cold boot scheduled has run.
    // A load handle_load_path() asked for that failed is reported, from the
    // event loop rather than from inside the frame tick this is called from;
    // any other load (--load, a guest's M_EXECCMD) is not the window's to
    // report — the log and the exit status already carry it.
    void load_finished(const std::string& file, bool ok);

    // Issue #40 — a machine-type change is a power cycle, and it must take the
    // ONE canonical cold-boot path (platform/emulator_boot.h) like every other
    // reboot. MainWindow therefore requests it from the frontend instead of
    // calling Emulator::init() behind the frontend's back: a bare init() left
    // stale subsystem state and an unwired gamepad host. Same shape as
    // LoadFileCallback above.
    using RebootCallback = std::function<void(MachineType)>;
    void set_reboot_callback(RebootCallback cb) { reboot_callback_ = std::move(cb); }

    // GH #656 - the board of every later cold boot. The frontend owns the
    // EmulatorConfig, so an accepted board change is handed to it before the
    // reboot callback runs.
    using BoardCallback = std::function<void(Board)>;
    void set_board_callback(BoardCallback cb) { board_callback_ = std::move(cb); }

    // Issue #40 — the "switching machine restarts the emulator" confirmation.
    // Injectable so apply_preferences() is reachable by tests without a modal
    // Qt dialog blocking forever; when unset it puts up the real QMessageBox.
    // Returns true if the user accepted the restart.
    using ConfirmRestartCallback = std::function<bool(MachineType)>;
    void set_confirm_restart_callback(ConfirmRestartCallback cb) {
        confirm_restart_callback_ = std::move(cb);
    }

    // GH #657 - the +3 floppy interface. The attach state and the disks of every later cold boot
    // live in the frontend's EmulatorConfig, so a Preferences Apply hands them to it.
    struct FloppyConfig {
        bool        attached = false;
        std::string disk[2];
        bool        readonly[2] = {false, false};
        bool        save_on_exit = false;
    };
    using FloppyConfigCallback = std::function<void(const FloppyConfig&)>;
    void set_floppy_config_callback(FloppyConfigCallback cb) { floppy_config_callback_ = std::move(cb); }

    // GH #657 - "the disk in drive N has changes: Save, Discard or Cancel?". Injectable so the
    // paths that would lose a disk are testable; unset, it is the real message box.
    using FloppyLossCallback = std::function<QMessageBox::StandardButton(int drive)>;
    void set_floppy_loss_callback(FloppyLossCallback cb) { floppy_loss_callback_ = std::move(cb); }
    // The answer when the file Save would write was changed by another program.
    enum class FloppyFileAnswer { Overwrite, SaveAs, Cancel };
    using FloppyFileCallback = std::function<FloppyFileAnswer(int drive)>;
    void set_floppy_file_callback(FloppyFileCallback cb) { floppy_file_callback_ = std::move(cb); }

    // GH #657 - what File > Floppy Drives does (`d` is 0 for A, 1 for B). False: nothing done.
    bool insert_floppy(int d, const QString& path);
    bool eject_floppy(int d);
    bool save_floppy(int d);
    bool save_floppy_as(int d, const QString& path);

    // GH #25 — the ESP-01 is built once by Emulator::setup_esp() at init time
    // and deliberately preserved across a soft reset, so it is the one
    // Preferences setting that can be neither created nor torn down on a
    // running machine. MainWindow therefore hands the new values to the
    // frontend, which owns the EmulatorConfig every LATER cold boot is built
    // from — so a hard reset (F1 / Machine > Power Reset) picks the change up, not
    // only the next launch. Same shape as RebootCallback above.
    using EspConfigCallback =
        std::function<void(bool /*enabled*/, const std::vector<std::string>& /*allowed_hosts*/)>;
    void set_esp_config_callback(EspConfigCallback cb) { esp_config_callback_ = std::move(cb); }

    // Live-applies AND persists an edited AppConfigData from the Preferences
    // dialog. Public because it is the unit under test in
    // test/gui/preferences_apply_test.cpp — the behaviour issue #40 is about
    // (an Apply must not restart the machine) lives here, not in the dialog.
    void apply_preferences(const AppConfigData& cfg);

    /// GH #1 — hand the LIVE debugger key bindings (debug_keys_) to the
    /// debugger window. No-op without ENABLE_DEBUGGER or before the window
    /// exists. Called when the debugger is created and again from
    /// apply_preferences(), so a rebind applies live rather than at next launch.
    void push_debug_keymap();

    /// GH #420 - hand the Source tab's search directories (source_dirs_) to the
    /// debugger manager. No-op without ENABLE_DEBUGGER or before the manager exists;
    /// called when the manager is created and from apply_startup_config().
    void push_source_dirs();

    /// GH #422 stage 2 - the same for the Source tab's colour scheme (source_scheme_).
    void push_source_scheme();
    /// GH #517 - the remote.* settings in effect (the command line's over the saved ones) for the debugger's
    /// Remote Target dialog and --remote-target.
    void push_remote_settings();

    /// Update status bar information.  Called once per second from the frame timer.
    /// Refresh the status bar. `fps` is the EMULATED frame rate (run_frame()
    /// calls/s); `presented_fps` is the rate at which frames actually reached
    /// the screen. Both are shown — see Task 63 / issue #9.
    ///
    /// `emu_speed` is what the user ASKED for (1.0 = normal) and
    /// `frame_period_ms` is the machine's own frame period; together with
    /// `measured_fps` they yield the speed actually ACHIEVED (issue #120 — the
    /// cell used to show the request alone and read "100%" on a host managing
    /// 30 fps). `measured_fps` is `fps` normalised by the window the caller
    /// really timed; it exists separately because `fps` is displayed as a raw
    /// frame count and the achieved figure must not inherit the status timer's
    /// ±5% coarse-window error. Defaults to `fps` when not supplied.
    void update_status(double fps, double presented_fps, int cpu_speed_idx,
                       double emu_speed = 1.0, double frame_period_ms = 0.0,
                       double measured_fps = -1.0);

    /// Task 66 — apply the subset of saved GUI preferences that have no CLI
    /// competitor and are not already baked into the EmulatorConfig used for
    /// Emulator::init() (machine type and silent are — see main.cpp's CLI/
    /// AppConfig merge). Called once at startup, after set_emulator().
    ///
    /// `program_cpu_speed` false leaves the running machine's CPU speed alone (GH #489):
    /// Preferences passes it only when the CPU-speed field changed, because the machine's
    /// speed is whatever the program or the menu set it to, not the dialog's value.
    void apply_startup_config(const AppConfigData& cfg, bool program_cpu_speed = true);

    /// GH #593 - looks for a newer release on a worker thread (never in the
    /// constructor: main() starts it, when the setting is on). `fetch` and `url` are the
    /// seams the tests replace.
    void start_update_check(sdcard::DownloadFn fetch = sdcard::default_http_download,
                            std::string url = update_check::check_url());
    /// The worker's result: a strictly newer release shows a non-modal box, every
    /// other outcome only a log line. Public so the UI suite can drive it.
    void on_update_check_result(const update_check::Result& result);

    /// Access to the live, on-disk-backed preferences (Preferences dialog
    /// reads/writes through this).
    AppConfig& app_config() { return app_config_; }

    /// GH #417 - the debugger key bindings of THIS run: the saved ones with the
    /// command line's `--set debugger_keys.X=...` over them. They go live in both
    /// windows (debug_keys_); app_config_, and so jnext.conf, keeps the saved ones.
    void set_session_debug_keys(const jnext::dbgkeys::Keymap& km);

#ifdef ENABLE_DEBUGGER
    /// GH #417 - `--set debugger.attached=` for this run: the debugger window opens
    /// attached or detached as told, whatever jnext.conf says, and the file keeps
    /// what it had until the Attach menu item is toggled.
    void set_debugger_attach_override(bool attached);
    /// GH #360 - `--set debugger.physical_addresses=` for this run, likewise.
    void set_debugger_physical_override(bool physical);
#endif

signals:
    /// Emitted when a scale factor is selected from the View menu.
    void scale_requested(int factor);

    /// Emitted when a NEX file should be loaded.
    void load_nex_requested(const QString& path);

protected:
    void keyPressEvent(QKeyEvent* event) override;
    void keyReleaseEvent(QKeyEvent* event) override;
    /// Task 77 — intercepts Tab/Backtab before Qt's focus-navigation
    /// handling can swallow them, so Tab can act as ZX EXTEND MODE.
    bool event(QEvent* event) override;
    /// GH #268 — the keyboard has gone elsewhere; drop every key the guest is
    /// holding before its key-up is delivered to whatever took it.
    void focusOutEvent(QFocusEvent* event) override;
    // Kempston-mouse host-event handlers (G43 closure). Each forwards into
    // the MouseDispatcher's transport-agnostic API after translating Qt
    // conventions to SDL ones (button codes, wheel-detent units). The
    // MouseDispatcher is created lazily in set_emulator() once the bound
    // KempstonMouse exists.
    void mouseMoveEvent(QMouseEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;
    void wheelEvent(QWheelEvent* event) override;
    void changeEvent(QEvent* event) override;
    void closeEvent(QCloseEvent* event) override;
    void dragEnterEvent(QDragEnterEvent* event) override;
    void dragMoveEvent(QDragMoveEvent* event) override;
    void dropEvent(QDropEvent* event) override;
#ifdef Q_OS_MACOS
    void showEvent(QShowEvent* event) override;   // GH #404: register with mac_fullscreen
#endif

private:
    void handle_key(QKeyEvent* event, bool pressed);
    void create_menus();
    void create_toolbar();
    void create_statusbar();

    // Menu action slots
    void on_load_nex();
    void on_pok_trainers();
    void on_pok_open();
    void on_insert_sd();
    void on_insert_sd2();
    void on_upgrade_sd();            // GH #555 S6
    void on_sd_manager();            // GH #558
public:
    /// GH #558: a card image changed under a mounted card from outside JNEXT (Emulator::check_card_files, called by the
    /// status tick): one warning box per kind, posted to the event loop, never acting on the card. `kind` is an
    /// SdCardDevice::OutsideChange. An unattended window only logs (the emulator already did).
    void card_file_changed(int slot, int kind, const QString& image, bool writes_file = false);
    /// Asks the emulator whether a card image changed from outside and shows the warning for each report (the status tick).
    void poll_card_files();
private:
    void remember_sd_manager(const sdmanager::Remembered& r);
    void on_go_back_sd();
    void on_delete_backup();
    void run_card_op();              // after the eject: the upgrade or the go-back itself
    void on_reset();
    void on_soft_reset();
    void on_machine_type(MachineType type);
    void on_cpu_speed(int speed_idx);
    void on_scale(int factor);
    void on_fullscreen(bool checked);
    void on_about();
    void on_user_guide();

    // Tape menu slots
    void on_tape_open();
    void on_tape_eject();
    void on_tape_rewind();
    void on_tape_play_stop();   // GH #619
    void on_tape_browse();   // GH #617
    void on_tape_fast_load(bool checked);
    void on_tape_auto_play(bool checked);
    void on_tape_save_start();
    void on_tape_save_stop();
    void update_tape_status();

    /// GH #25 — refresh the ESP status cell from the emulator's connection log.
    ///
    /// THIS IS THE "NEVER SILENT" REQUIREMENT (design doc §8.1 item 7). The AT
    /// engine already logs every connection made and refused, but those lines
    /// go to STDERR, which a GUI user never sees — so the requirement was
    /// satisfied for CLI and headless runs and unmet for the GUI, which is the
    /// case that matters most: a user running a downloaded NEX from a window
    /// manager has no terminal at all.
    ///
    /// A STATUS-BAR CELL rather than a transient message or a dialog. It is
    /// persistent (a transient `showMessage` can be missed entirely, and this
    /// is the one class of event that must not be), it is always in the same
    /// place, it costs no interaction, and — because the cell EXISTS only when
    /// the ESP is enabled — its mere presence answers "is the guest on the
    /// network right now?" without the user knowing anything about the feature.
    /// A modal dialog was rejected for the opposite reason: NXtel opens a
    /// connection per session and a game could open several, and a prompt the
    /// user learns to dismiss is worse than no prompt.
    void update_esp_status();

    // Recording slots
    void on_record_start();
    void on_record_stop();

    // RZX slots: the file pickers in front of the handle_rzx_* seams above.
    void on_rzx_record();
    void on_rzx_play();
    /// Why a new RZX recording cannot start right now, or empty if it can.
    QString rzx_record_refusal() const;
    /// Why RZX cannot be used at all while --tape-save is armed.
    QString rzx_tape_save_refusal() const;
    bool unattended_ = false;   // see set_unattended()

    // Snapshot save slot (G35: wires SnaSaver to File menu).
    void on_save_snapshot();
    void on_save_bug_report();   // GH #492

    /// GH #321 — File > Quick Save Snapshot (Alt+Shift+F5) / Quick Load
    /// Snapshot (Alt+Shift+F9): no dialog, `<state dir>/snapshots/`, newest `.jns` on load.
    void on_quick_save();
    void on_quick_load();
    /// The `.jns` write path shared by Save Snapshot and Quick Save.
    bool save_jns_with_feedback(const QString& path, const QString& ok_msg, int ok_ms);
    /// A `.jns` (or, GH #323, a `.sna`/`.szx`/`.z80`) the pre-boot probe
    /// refused: status line, log, and (unless unattended) the "Load Failed"
    /// dialog.
    void refuse_jns(const QString& path, const QString& why);

    // GH #657 - main_window_floppy.cpp.
    void build_floppy_menu(QMenu* file_menu);
    void refresh_floppy_actions();
    /// True: go on. False: the user cancelled, or the Save they asked for failed.
    bool confirm_floppy_loss(int d, bool need_new_file = false);
    bool confirm_floppy_close();
    bool save_floppy_dialog(int d);
    FloppyFileAnswer ask_floppy_file_changed(int d);
    bool confirm_floppy_loss_all() { return confirm_floppy_loss(0) && confirm_floppy_loss(1); }
    /// A .dsk handed to File > Open. True: handled here (inserted or refused). False: the machine
    /// is a +3, so the caller goes on and cold boots it with the disk.
    bool open_floppy_image(const QString& path, const QString& name);

    /// handle_load_path() for one real program file; `shown` (when not empty)
    /// is what every message calls it (GH #392: "<archive> (<member>)"). True
    /// when the load was handed to load_file_callback_.
    bool handle_program_path(const QString& path, const QString& shown, bool jns_probed);
    void start_pok_session(jnext::pok::PokFile file, const std::string& display, bool show);
    void offer_archive_pok(const program_archive::ProgramArchive& archive,
                           const std::string& program, const std::string& archive_path);

    /// GH #18/#19 — the single write path behind both screenshot menu
    /// entries. Picks PNG or .SCR from `path`'s extension, reports the file
    /// it wrote in the status bar, and raises a dialog when it could not.
    /// Returns true on success.
    bool write_screenshot(const QString& path);

    /// GH #19 — File > Quick Screenshot (Alt+K): no dialog, auto-generated
    /// name, into the configured quick-screenshot directory.
    void on_quick_screenshot();

    // Preferences dialog (Task 66).
    void on_open_preferences();
    /// The real modal confirmation, used when no ConfirmRestartCallback is
    /// installed (i.e. always, in production).
    bool confirm_machine_restart_dialog(MachineType requested, Board board, bool board_only);

    /// Recompute the window's fixed size from the widget + chrome.
    void apply_fixed_window_size();
    // GH #404 — shared body of toggle_fullscreen() and the macOS state sync.
    void apply_fullscreen_state(bool enter, bool call_show);

    EmulatorWidget* emulator_widget_ = nullptr;
    Emulator*       emulator_        = nullptr;
    KeyCallback      key_callback_;
    KeyboardLostCallback keyboard_lost_callback_;
    SpeedCallback    speed_callback_;
    WhenSlowPreferCallback when_slow_prefer_callback_;
    GamepadMappingsCallback gamepad_mappings_callback_;   // GH #626
    LoadFileCallback load_file_callback_;
    // The file handle_load_path() last handed to load_file_callback_, until
    // load_finished() reports on it.
    std::string menu_load_pending_;
    // GH #406 - the path (as the user gave it) to add to File > Recent Files
    // when that load succeeds; empty for a load that is not recorded.
    std::string menu_load_recent_;
    std::string recent_candidate_;   // what handle_load_path() was asked for, until handed on
    std::string startup_load_file_, startup_load_shown_;   // GH #406, --load
    // GH #392 - what to call menu_load_pending_ in the failure box (an archive
    // member's extracted path is not something the user knows).
    std::string menu_load_shown_;
    // GH #381 - the POK file open in Machine > POK Trainers... and the dialog
    // showing it. The session outlives resets (set_emulator() makes it forget
    // its undo records) and is replaced when another file is opened.
    // Declared in this order on purpose: the dialog holds a pointer to the
    // session, so it must be destroyed first (members die in reverse order).
    std::unique_ptr<jnext::pok::Session> pok_;
    std::unique_ptr<PokDialog> pok_dialog_;
    std::unique_ptr<TapeBrowserDialog> tape_browser_;   // GH #617: made on first use
    RebootCallback   reboot_callback_;
    BoardCallback    board_callback_;     // GH #656
    ConfirmRestartCallback confirm_restart_callback_;
    FloppyConfigCallback floppy_config_callback_;   // GH #657
    FloppyLossCallback   floppy_loss_callback_;
    FloppyFileCallback   floppy_file_callback_;
    struct FloppyActions {
        QAction* insert = nullptr;
        QAction* save = nullptr;
        QAction* save_as = nullptr;
        QAction* protect = nullptr;
        QAction* eject = nullptr;
    } floppy_actions_[2];
    ConfirmDesktopOpenCallback confirm_desktop_open_callback_;
    /// open_from_desktop() is asking: the question's own event loop can
    /// deliver another desktop open, which must not stack a second question.
    bool desktop_open_asking_ = false;
    DropChoiceCallback drop_choice_callback_;
    bool drop_asking_ = false;   // offer_drop() is asking: a second drop must not stack a second question
    EspConfigCallback esp_config_callback_;

    // Kempston-mouse host adapter (G43). Mirrors SdlApp's wiring pattern;
    // owned here because MainWindow is the GUI's host event source. Created
    // in set_emulator() once Emulator::mouse() is bound.
    std::unique_ptr<MouseDispatcher> mouse_dispatcher_;

    /// Pointer capture (issue #37). A Kempston mouse is a RELATIVE device:
    /// it reports motion, never position, so the host pointer has to be
    /// confined or it runs into the window edge and the guest pointer stops
    /// dead. While captured we hide the host cursor, warp it back to the
    /// viewport centre after every motion event, and feed the raw delta.
    /// While not captured the mouse belongs to the desktop and nothing is
    /// forwarded, so menus and window controls behave normally.
    bool     mouse_captured_ = false;
    /// GH #365 — which gesture releases the capture, and the swallow state of
    /// an Esc that did. See pointer_capture.h.
    pointer_capture::ReleaseFilter release_filter_;
    host_shortcuts::CommandChordGate command_gate_;   // GH #403 (macOS only; inert elsewhere)
    void set_mouse_release_method(pointer_capture::ReleaseMethod m);
    void update_capture_status_tip();
    QString release_hint_text() const;
    QAction* capture_mouse_action_ = nullptr;
    /// Motion policies for the captured pointer. Pure, and unit-tested — see
    /// pointer_capture.h. `centre_policy_` (warp-echo suppression and the stale
    /// first delta) needs a warp that lands at once: X11, Windows. Where the
    /// warp may land late or not at all — macOS, and Wayland (issue #303) —
    /// `deferred_policy_` is used instead; `capture_deferred_` records which,
    /// chosen when the capture starts.
    pointer_capture::Policy             centre_policy_;
    pointer_capture::DeferredWarpPolicy deferred_policy_;
    bool                                capture_deferred_ = false;
    /// Title without any capture suffix, captured at construction.
    QString  base_window_title_;

    void set_mouse_captured(bool on);
    /// Global position of the emulator viewport centre — the point the
    /// pointer is warped back to. Falls back to the window centre when the
    /// viewport is not realised yet.
    QPoint viewport_centre_global() const;
    /// How far the pointer may drift from the centre before DeferredWarpPolicy
    /// warps it back: a quarter of the smaller viewport side.
    int capture_margin() const;

    bool is_fullscreen_ = false;
    bool applying_fullscreen_ = false;  // GH #404 — inside toggle_fullscreen()
    int current_scale_ = 1;  ///< Default 1× scale (640×512 viewport — post-G104, was 2× / 1280×1024 pre-G104).

    // Status bar labels
    QLabel* fps_label_     = nullptr;
    QLabel* speed_label_   = nullptr;
    QLabel* machine_label_ = nullptr;

    // Machine type action group
    QActionGroup* machine_type_group_ = nullptr;

    // CPU speed action group
    QActionGroup* speed_group_ = nullptr;

    // Scale action group
    QActionGroup* scale_group_ = nullptr;

    // Fullscreen action
    QAction* fullscreen_action_ = nullptr;

    // File > Quit. Kept so keyPressEvent() can trigger it for an Alt+F4 that
    // no shortcut matched (GH #380).
    QAction* quit_action_ = nullptr;

    // CRT filter action
    QAction* crt_filter_action_ = nullptr;
    QAction* full_border_action_ = nullptr;   // GH #594
    // The CRT effect is one choice: off, scanlines (above), or one of the OpenGL
    // shader's three looks. The actions are kept in step by sync_crt_actions().
    QAction* crt_soft_action_ = nullptr;     ///< null when the build has no OpenGL shader
    QAction* crt_tv_action_ = nullptr;       ///< null when the build has no OpenGL shader
    QAction* crt_pc_action_ = nullptr;       ///< null when the build has no OpenGL shader
    void sync_crt_actions();

#ifdef ENABLE_DEBUGGER
    DebuggerManager* debugger_mgr_ = nullptr;
#endif
    jnext::dbg::Debugger* debugger_ = nullptr;   // set_debugger()

    // GH #306 — Machine > Pause. One QAction, placed in the Machine menu, on
    // the Main toolbar (the same object, so one checkmark) and on the window.
    // pause_client_ is an OBSERVER client attached lazily on the first press;
    // see toggle_pause() / ensure_pause_client().
    QAction*                pause_action_ = nullptr;
    QLabel*                 paused_label_ = nullptr;
    jnext::dbg::ClientId    pause_client_ = jnext::dbg::CLIENT_NONE;
    void toggle_pause();
    void ensure_pause_client();
    jnext::script::ScriptHost* script_host_ = nullptr;   // set_script_host(), GH #26 WP5

    // Debugger toggle action (in View menu)
    QAction* debugger_action_ = nullptr;

    // Tape menu actions
    QAction* tape_eject_action_  = nullptr;
    QAction* tape_rewind_action_ = nullptr;
    QAction* tape_play_action_   = nullptr;   // GH #619: "&Play" / "S&top"
    QAction* tape_browse_action_ = nullptr;   // GH #617
    QAction* tape_fast_action_   = nullptr;
    QAction* tape_auto_action_   = nullptr;
    QAction* tape_save_start_action_ = nullptr;   // GH #89
    QAction* tape_save_stop_action_  = nullptr;
    QLabel*  tape_label_         = nullptr;

    // GH #25 — ESP status cell. Created always, SHOWN only when the emulator
    // actually has an ESP.
    //
    // The "nothing changed" test is the (instance id, sequence) PAIR of the
    // connection log last rendered, not the sequence alone: a cold boot builds
    // a fresh log whose sequence restarts at 0, so the sequence on its own can
    // repeat a value already rendered and leave the cell showing pre-reboot
    // text. The id never repeats. Common case is still two integer compares.
    // GH #540 - "SD: none", shown only in a --no-sdcard session (set_emulator()),
    // which also disables File > Insert / Eject SD Card: there is no card slot.
    QLabel*  sd_label_          = nullptr;
    QAction* insert_sd_action_  = nullptr;
    QAction* eject_sd_action_   = nullptr;
    QAction* insert_sd2_action_ = nullptr;   // GH #505, disabled with --no-sdcard (GH #540)
    QAction* eject_sd2_action_  = nullptr;
    QAction* upgrade_sd_action_    = nullptr;   // GH #555 S6
    QAction* go_back_sd_action_    = nullptr;
    QAction* delete_backup_action_ = nullptr;
    QAction* sd_manager_action_    = nullptr;   // GH #558: File > SD Card File Manager...
    UpdateChecker*          update_checker_ = nullptr;   // GH #593: parented to the window
    QPointer<class SdManagerDialog> sd_dialog_;   // the file manager window (modeless, one instance), null while closed
    enum class CardOp { None, Upgrade, GoBack };
    CardOp   card_op_ = CardOp::None;           // set while the card is out for one of them
    bool     card_op_inserting_ = false;        // the card is being put back
    QLabel*       esp_label_    = nullptr;
    std::uint64_t esp_seen_id_  = 0;   // 0 = nothing rendered yet (ids start at 1)
    std::uint64_t esp_seen_seq_ = 0;
    bool          esp_cell_visible_ = false;

    // Debug menu actions
    QAction* magic_bp_action_    = nullptr;

    // Recording menu actions
    QAction* record_start_action_ = nullptr;
    QAction* record_stop_action_  = nullptr;

    // Emulator speed action group
    QActionGroup* emu_speed_group_ = nullptr;
    QLabel* emu_speed_label_ = nullptr;

    // Task 79 / GH #311 — Input menu: one submenu per connector, rebuilt by
    // sync_joy_source_menu() from joy_choices() (Automatic, each present
    // controller, Cursor Keys + Space, None).
    QMenu*        joy_menu_[2]  = { nullptr, nullptr };
    QMenu*        recent_menu_  = nullptr;   // GH #406
    QAction*      reload_last_action_ = nullptr;   // GH #406, Alt+L
    // GH #616 - the watch on the newest Recent Files entry. reload_on_change_ is
    // the setting IN EFFECT (like sd_manager_style_); the timer runs only while it is on.
    QTimer*              reload_watch_timer_ = nullptr;
    bool                 reload_on_change_ = false;
    recent_files::Watch  reload_watch_;
    bool                 reload_watch_own_write_ = false;   // the last tick saw jnext writing the watched file
    recent_files::Stamp  reload_stamp(const QString& path) const;
    bool                 reload_own_write_active(const QString& path) const;
    void                 reload_note_own_write(const QString& path);
    void record_recent_file(const QString& path);
    void rebuild_recent_menu();
    QActionGroup* joy_group_[2] = { nullptr, nullptr };
    std::function<std::vector<JoyDeviceInfo>()> joy_device_provider_;
    // Live-apply + persist a pick from a connector's submenu.
    void on_joy_choice_selected(int connector, const JoyChoice& choice);
    // Copy the emulator's effective source and assignment of the connector just picked, and of the
    // other one if the pick changed it, into the config and save (GH #417).
    void persist_joy_config(int connector, const JoySource before_source[2],
                            const JoyDeviceRef before_device[2]);

    // Screenshot actions
    QAction* screenshot_action_ = nullptr;
    QAction* quick_screenshot_action_ = nullptr;   // GH #19
    HostActionCallback host_action_callback_;   // GH #386
    QAction* quick_save_action_ = nullptr;   // GH #321
    QAction* quick_load_action_ = nullptr;   // GH #321
    QAction* save_bug_report_action_ = nullptr;   // GH #492

    // Task 66 — persisted GUI preferences (~/.jnext/jnext.conf).
    // Loaded in the constructor; saved whenever the Preferences dialog is
    // applied, and write-through updated by file dialogs that remember a
    // directory (Load Program, Open Tape, Save Screenshot).
    AppConfig app_config_;
    // GH #489 - the CPU speed the Preferences dialog last showed (the saved value at launch, then
    // the last applied one): apply_preferences() programs NR 0x07 only when the field differs.
    CpuSpeed prefs_cpu_speed_ = CpuSpeed::MHZ_3_5;

    // GH #1 — the debugger key bindings that are IN EFFECT, which is not
    // necessarily what app_config_ holds: apply_preferences() is the one place
    // that makes a setting live, and the caller decides separately whether to
    // persist it. Both the emulator window's own forwarding and the push into
    // the debugger window read THIS, so the two windows can never disagree.
    jnext::dbgkeys::Keymap debug_keys_;

    // GH #420 - the Source tab's search directories IN EFFECT (the command line's, else
    // the saved list; Preferences takes over). Not app_config_'s, for the same reason
    // as session_ below: a command-line list must never reach jnext.conf.
    QStringList source_dirs_;
    struct RemoteSession_ {   // GH #517: remote.* IN EFFECT (what the dialog opens with)
        std::string host = "127.0.0.1";
        int port = 11000, connect_timeout_ms = 5000, response_timeout_ms = 2000;
        QString program;
    } remote_;
    QMenu* debug_menu_ = nullptr;   // GH #517: the Debug menu, which Debug > Remote Target... joins
    SourceScheme source_scheme_ = SourceScheme::Auto;   // GH #422 stage 2: IN EFFECT (the command line's, else saved)
    sdmanager::Style sd_manager_style_ = sdmanager::Style::Dual;   // GH #586: the SD card file manager's layout, IN EFFECT

    // GH #417 - the four paths/format settings this session reads LIVE, kept apart
    // from app_config_ so a command-line value (`--set paths.last_load_dir=...`)
    // governs the run without ever reaching jnext.conf: any unrelated app_config_
    // save (the recent-file list, a joystick toggle) would persist it otherwise.
    // Empty until apply_startup_config() sets them (the command line's values at
    // start-up, the dialog's from Preferences OK/Apply); empty means "what
    // app_config_ holds". A dialog that remembers a directory writes app_config_ and
    // empties the override: the GUI change takes over.
    struct SessionPaths {
        std::optional<QString>          last_load_dir;
        std::optional<QString>          screenshot_dir;
        std::optional<QString>          quick_dir;
        std::optional<ScreenshotFormat> quick_format;
        std::optional<QString>          sd_card;        // GH #558: the file manager's remembered card,
        std::optional<QString>          sd_card_dir;    // its folder (stored form) and the host folder
        std::optional<QString>          sd_host_dir;
    } session_;

    void remember_load_dir(const QString& dir);
    void remember_screenshot_dir(const QString& dir);
};
