#include "gui/qt_app.h"
#include "gui/main_window.h"
#include "gui/desktop_color_scheme.h"   // GH #363
#include "gui/mac_fullscreen.h"         // GH #404
#include "platform/host_key_wiring.h"
#include "gui/qt_ctrl_is_command.h"   // GH #403
#include "platform/quit_signal.h"   // GH #364
#include "gui/emulator_widget.h"
#include "gui/frame_timer.h"
#include "platform/floppy_exit.h"
#include "platform/emulator_boot.h"
#include "platform/sdcard_manager.h"
#include "platform/cli_capture.h"
#include "platform/cli_delay.h"
#include "platform/auto_exit.h"
#include "platform/guest_exit.h"   // GH #644
#include "platform/coverage_startup.h"   // GH #388
#include "platform/bug_report_at_exit.h"
#include "platform/re_export_at_exit.h"   // GH #389
#include "platform/recording_info.h"   // GH #26 WP6
#include "platform/rzx_startup.h"
#include "platform/fast_boot.h"
#include "platform/render_policy.h"
#include "platform/speed_report.h"
#include "platform/sdl_audio.h"
#include "core/log.h"
#include "gui/desktop_open.h"
#include "debug/source_file.h"   // GH #344: program_loads_later
#ifdef ENABLE_DEBUGGER
#include "debugger/debugger_manager.h"
#endif

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <new>
#include <QApplication>
#include <QGuiApplication>
#include <QTimer>
#include <SDL3/SDL.h>

QtApp::QtApp() = default;
QtApp::~QtApp() = default;

namespace {
/// Host monotonic clock, integer microseconds (the frame-deadline domain).
int64_t steady_now_us()
{
    return std::chrono::duration_cast<std::chrono::microseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
}
}  // namespace

int64_t QtApp::effective_frame_period_us() const
{
    // Exact emulated frame period scaled by the user speed multiplier, in
    // integer microseconds (quantisation <= 0.5 us/frame, < 0.003% — noise
    // next to the 1.1-1.3% whole-ms rounding error this replaces).
    return static_cast<int64_t>(
        std::llround(emulator_.frame_period_ms() * 1000.0 / speed_multiplier_));
}

void QtApp::log_frame_pacing(int64_t period_us)
{
    // Rate-change info line — issue-#9 reporters are instructed to look for
    // this. Emitted ONLY when the effective period changes (refresh-rate
    // switch via NR 0x05 bit 2, or a speed change), never per tick.
    if (period_us == last_paced_period_us_) return;
    last_paced_period_us_ = period_us;
    Log::platform()->info(
        "frame pacing: {:.2f} Hz video refresh -> {:.3f} ms deadline scheduler",
        1000.0 / emulator_.frame_period_ms(),
        static_cast<double>(period_us) / 1000.0);
}

void QtApp::rebase_frame_timer()
{
    if (!frame_timer_) return;
    // Explicit re-anchor (timer start, cold boot, speed change): any old
    // deadline is meaningless, so restart the schedule at now + period and
    // arm the timer for its first deadline, from now (frame_timer.h).
    const int64_t period_us = effective_frame_period_us();
    frame_timer::arm(*frame_timer_, seq_.rebase(steady_now_us(), period_us));
    log_frame_pacing(period_us);
}

void QtApp::reschedule_frame_timer(int interval)
{
    if (!frame_timer_) return;
    // The sequencer has advanced the absolute deadline by exactly one
    // (fractional) period; `interval` is whole ms from NOW — the END of the
    // tick's work — to it. It therefore alternates (17/18 ms for the
    // 17.198 ms Next-60 period) and the long-run rate is exact (issue #9: the
    // old fixed round() interval ran 1.1-1.3% fast). Passing the period each
    // call makes a runtime 50/60 Hz switch (NR 0x05 bit 2) or speed change
    // glide in with no extra path.
    //
    // Armed EVERY tick, including when the value equals the last one: the
    // timer is single-shot and must count from now. Skipping the restart on an
    // unchanged value lost a frame on Windows whenever a tick outlasted its
    // interval (GH #155; frame_timer.h has the mechanism).
    frame_timer::arm(*frame_timer_, interval);
    ++tick_rearms_;
    log_frame_pacing(effective_frame_period_us());
}

void QtApp::set_pending_inject(const std::string& file, uint16_t org,
                               uint16_t pc, int delay_frames) {
    inject_file_ = file;
    inject_org_  = org;
    inject_pc_   = pc;
    inject_countdown_ = delay_frames;
    Log::platform()->info("--inject: will load '{}' at {:#06x} (PC={:#06x}) after {} frame(s)",
                           file, org, pc, delay_frames);
}

void QtApp::set_pending_load(const std::string& file, int delay_frames) {
    load_file_ = file;
    load_countdown_ = delay_frames;
    Log::platform()->info("--load: will load '{}' after {} frame(s)", file, delay_frames);
}

void QtApp::set_delayed_screenshot(const std::string& file, int delay_frames,
                                   uint8_t layer_mask) {
    screenshot_file_ = file;
    screenshot_countdown_ = cli::Delay::frames(delay_frames);
    screenshot_layers_ = layer_mask;
    Log::platform()->info("--delayed-screenshot: will save '{}' after {} frame(s) (layers: {})",
                           file, delay_frames,
                           Renderer::layer_mask_to_string(layer_mask));
}

void QtApp::set_delayed_screenshot_seconds(const std::string& file, int delay_seconds,
                                    uint8_t layer_mask) {
    screenshot_file_ = file;
    screenshot_countdown_ = cli::Delay::seconds(delay_seconds);
    screenshot_layers_ = layer_mask;
    Log::platform()->info("--delayed-screenshot: will save '{}' after {} emulated second(s) "
                           "(layers: {})",
                           file, delay_seconds,
                           Renderer::layer_mask_to_string(layer_mask));
}

void QtApp::set_speed_multiplier(double multiplier) {
    if (multiplier < 0.1) multiplier = 0.1;
    if (multiplier > 10.0) multiplier = 10.0;
    speed_multiplier_ = multiplier;

    // Re-anchor the fractional deadline schedule at the new effective period
    // (video-refresh period / speed — issue #9). A speed change is a
    // deliberate restart, so rebase rather than glide; the per-tick
    // reschedule in on_frame_tick() then keeps the exact rate, and also
    // picks up runtime 50/60 Hz switches without another speed change.
    rebase_frame_timer();
    Log::platform()->info("Emulator speed: {}x", multiplier);
}

void QtApp::set_when_slow_prefer(audio_pacing::WhenSlowPrefer prefer) {
    // Logged only on a change, and only away from the default, so an ordinary
    // session says nothing: the line exists so a user who selected the video
    // preference can confirm it took effect, and so a bug report that shows
    // uneven motion also shows which policy produced it.
    if (prefer != seq_.when_slow_prefer()) {
        Log::platform()->info(
            "when the host cannot keep up, preferring {}",
            prefer == audio_pacing::WhenSlowPrefer::Video
                ? "smooth video (every frame shown, machine runs slow, audio stutters)"
                : "smooth audio (frames dropped to keep the sound card fed)");
    }
    seq_.set_when_slow_prefer(prefer);
}

void QtApp::set_delayed_exit(int delay_frames) {
    exit_countdown_ = cli::Delay::frames(delay_frames);
    // A run that ends by itself is unattended: the window must not stop it on
    // a question nobody is there to answer (see MainWindow::set_unattended()).
    // init() applies it too, for a call made before the window exists.
    if (main_window_) main_window_->set_unattended(true);
    Log::platform()->info("--delayed-automatic-exit: will exit after {} frame(s)",
                           delay_frames);
}

void QtApp::set_delayed_exit_seconds(int delay_seconds) {
    exit_countdown_ = cli::Delay::seconds(delay_seconds);
    if (main_window_) main_window_->set_unattended(true);   // as set_delayed_exit()
    Log::platform()->info("--delayed-automatic-exit: will exit after {} emulated second(s)",
                           delay_seconds);
}

void QtApp::wire_gamepad_and_sources(const EmulatorConfig& cfg) {
    // (Re)create the SDL gamepad host bound to the (possibly reconstructed)
    // emulator's Joystick, then wire the Task 79 input plumbing:
    //   - Keyboard routes arrows/Space into the dispatcher for a cursor-key
    //     connector;
    //   - the Emulator pushes any source change to the dispatcher's per-slot
    //     gate via on_joystick_source_changed;
    //   - on_input_state_restored re-seeds the dispatcher shadow after rewind.
    // refresh_joystick_sources() then applies the CLI/config-resolved sources.
    gamepad_host_ = std::make_unique<GamepadHost>(emulator_.joystick());
    // Issue #120 — (re)bind the key router to this machine's Keyboard. Runs at
    // startup AND on every cold boot, which is exactly what attach() wants: it
    // also clears any release the latch is holding, since that refers to a key
    // of a machine that no longer exists (rows RT-08a/b/c).
    key_router_.attach(emulator_.keyboard());
    emulator_.keyboard().set_joystick_dispatcher(&gamepad_host_->dispatcher());
    emulator_.on_joystick_source_changed = [this](int slot, JoySource src) {
        if (gamepad_host_) gamepad_host_->set_source(slot, src);
    };
    // Single restore hook fans out to BOTH host input owners: the gamepad host
    // (this class) and the window's Kempston mouse dispatcher (MainWindow).
    emulator_.on_input_state_restored = [this]() {
        if (gamepad_host_) gamepad_host_->resync();
        if (main_window_)  main_window_->resync_input_dispatchers();
    };
    // GH #311 — the assigned controllers follow the sources: the Emulator
    // pushes them to the host (re-resolving the bindings live), the host
    // reports hot-plug back so the Input menu lists what is present.
    emulator_.on_joystick_device_changed = [this](int slot, const JoyDeviceRef& ref) {
        if (gamepad_host_) gamepad_host_->set_device(slot, ref);
    };
    gamepad_host_->on_devices_changed = [this]() {
        if (main_window_) main_window_->sync_joy_source_menu();
    };
    emulator_.set_joystick_source(0, cfg.joy_source[0]);
    emulator_.set_joystick_source(1, cfg.joy_source[1]);
    emulator_.set_joystick_device(0, cfg.joy_device[0]);
    emulator_.set_joystick_device(1, cfg.joy_device[1]);
    emulator_.refresh_joystick_sources();
    if (main_window_) main_window_->sync_joy_source_menu();

    // Task 83 — adopt pads that are ALREADY plugged in. SDL only emits
    // DEVICEADDED for arrivals after the subsystem is up, so without this a
    // host built while a pad is connected never sees it. That is why the pad
    // died on every cold boot (which rebuilds this host): issue #13 point 3.
    // Runs last, so the per-connector sources above are already applied and a
    // CursorKeys connector is correctly skipped.
    gamepad_host_->enumerate_existing_devices();
}

bool QtApp::init(int argc, char* argv[]) {
    // Initialize SDL for audio + gamepads (no video, no window). Task 79 adds
    // SDL_INIT_GAMEPAD so autodetected pads can drive the two Next
    // joystick connectors in the GUI; controller events are polled each frame
    // in on_frame_tick() (Qt owns the event loop, so SDL never runs its own).
    //
    // SDL3 SDL_Init returns bool (true = success); SDL2 returned 0 on success
    // and a negative on failure, so the SENSE of this test is inverted.
    // SIGINT/SIGTERM belong to quit_signal (installed in main() before this),
    // so SDL installs no handler of its own (GH #364).
    if (!SDL_Init(SDL_INIT_AUDIO | SDL_INIT_GAMEPAD)) {
        Log::platform()->error("SDL_Init(AUDIO|GAMEPAD): {}", SDL_GetError());
        return false;
    }
    // GH #311 test hook: JNEXT_TEST_VIRTUAL_JOYSTICKS attaches SDL virtual
    // joysticks (and hides physical ones) so the regression suite can drive
    // the real binary without hardware. Inert when the variable is unset.
    GamepadHost::attach_test_devices_from_env();
    // GH #626 - the user's controller mappings, before the first enumerate.
    if (config_set_ && !config_.gamepad_mappings.empty())
        GamepadHost::load_mappings(config_.gamepad_mappings);

    // Create QApplication (must exist before any QWidget).
    // Note: Hi-DPI scaling is left enabled (Qt6 default on Wayland).
    // EmulatorWidget accounts for devicePixelRatio itself.
    //
    // QApplication takes `int &argc` and keeps that reference for its whole
    // life, so it must NOT be bound to init()'s parameter (dead once init()
    // returns). QCoreApplication::arguments() then reads the stale slot and
    // walks argv past its end. The only caller on that path is
    // QXcbSessionManager, so this crashed on X11 sessions with a session
    // manager (issue #8) and never on Wayland or headless.
    qt_argc_ = argc;
    qt_argv_ = argv;
#if QT_VERSION < QT_VERSION_CHECK(6, 0, 0)
    // Qt5 only (GH #108 Phase A): HiDPI scaling is opt-in on Qt5 (always on in
    // Qt6) and must be set BEFORE the QApplication is constructed.
    QApplication::setAttribute(Qt::AA_EnableHighDpiScaling);
    QApplication::setAttribute(Qt::AA_UseHighDpiPixmaps);
#endif
    // GH #404 — macOS only (no-op elsewhere); before QApplication builds the menus.
    mac_fullscreen::init();
    qapp_ = new QApplication(qt_argc_, qt_argv_);

    // Task 63 (issue #9) — identify the display path once. Which Qt platform
    // plugin is live (xcb vs wayland vs offscreen) changes how timer callbacks
    // and paints are delivered, and reporters cannot reliably answer it
    // themselves (jon263 asked for exactly this).
    Log::platform()->info("Qt platform plugin: {}",
                          QGuiApplication::platformName().toStdString());

    // GH #363 — follow the desktop's light/dark preference (and JNEXT_COLOR_SCHEME),
    // before any window exists, and live afterwards.
    DesktopColorScheme::install();

    // Initialize the emulator core.
    EmulatorConfig cfg = config_set_ ? config_ : EmulatorConfig{};

    // Task 47 (--silent): never open an SDL audio device. audio_ stays
    // null, which every downstream `audio_ &&` guard in on_frame_tick()
    // already treats identically to "audio init failed" — the frame timer
    // falls back to wall-clock pacing (audio_pacing::frames_for_tick(-1)
    // returns 1 via the `audio_paced` gate below), same as any host with no
    // audio backend at all.
    if (!cfg.silent) {
        audio_ = std::make_unique<SdlAudio>();
        if (!audio_->init()) {
            Log::platform()->warn("Audio init failed - continuing without sound");
        }
        // GH #155 — the band's estimate envelope is the opened device's buffer.
        seq_.set_audio_envelope_ms(audio_->pacing_envelope_ms());
    } else {
        Log::platform()->info("--silent: not opening an audio device");
    }
    if (!emulator_.init(cfg)) {
        Log::platform()->error("Emulator init failed");
        return false;
    }

    // GH #276 B4 — THE HOSTED DEBUGGER BACKEND, the MINIMUM Qt wiring (the B4
    // plan's §6.3): built on the initialised machine and kept across every cold
    // boot, with the loop driver registered, every boot this loop owner decides
    // on bracketed by begin/done (cold_boot() below) and a pump per tick
    // (post_frames()). The debugger window's DebuggerManager is a client of
    // THIS instance while the window is open (GH #278 WP2; set_debugger()
    // below) — and only then, so with it closed nothing is armed and the GUI
    // runs as it did. SES-04: Qt PAUSES on a `Stop` — the default, set here so
    // the choice is visible.
    debugger_ = std::make_unique<jnext::dbg::Debugger>(emulator_);
    debugger_->set_stop_policy(jnext::dbg::StopPolicy::Pause);
    apply_startup_coverage(*debugger_, cfg);   // GH #388 --coverage
    if (cfg.magic_script_port_enabled) {   // GH #652: printf output, opened once per process
        std::string why;
        if (!magic_printf_.open(cfg.magic_script_port_file, cfg.magic_script_port_file_append, why)) {
            Log::platform()->error("--magic-script-port-file: {}", why);
            return false;
        }
        install_magic_printf(emulator_, *debugger_, magic_printf_);
    }
    {
        jnext::dbg::LoopDriver driver;
        driver.cold_boot = [this]() {
            boot_machine(std::string(), false);
            return true;   // emulator_frontend_cold_boot() returns void (SES-07)
        };
        driver.load = [this](const std::string& path) {
            // GH #323: a snapshot saved on another machine switches it in
            // place; the frontend must follow, or its next reset boots the old one.
            // GH #386: the load wipes the matrix; the helper re-asserts held keys.
            return emulator_apply_load_keeping_keys(emulator_, path, tape_realtime(),
                [this](MachineType t) {
                    config_.type = t;
                    if (main_window_) main_window_->sync_machine_type_display();
                }, key_router_);
        };
        debugger_->set_loop_driver(driver);
    }
    host_probe_ = HostProbe::from_env(emulator_, *debugger_);   // GH #276 B5

    // ── GH #12 (package D, WP-5) — the socket debugger servers ──────────────
    // Service registration only; the pump's place and order are unchanged
    // (post_frames() below). platform/debug_servers.h.
    // GH #568 — the ZRCP sd-file-add hook: the window answers while it exists (it knows when an
    // upgrade or a go back owns the card), else the same logic runs with no card operation in flight.
    if (!debug_servers_.start(*debugger_, config_,
            [this](const jnext::remote::zrcp::SdFileAddRequest& r) {
                return route_sd_file_add(main_window_, emulator_, r);
            }))
        return false;
    // ── end GH #12 ──────────────────────────────────────────────────────────
    // GH #351 - --source-map without --load (or with an RZX replay): the map of a z88dk dot command, attached
    // now (before the scripts, so a `file:line` rule resolves) and pending until the
    // guest runs the command. Any other map needs a program: refused.
    if (!config_.source_map_file.empty() && config_.source_map_no_program != 0) {
        const auto sm = emulator_attach_cli_source_map(
            *debugger_, config_.source_map_file, /*deferred=*/false, /*dot_only=*/true,
            /*rzx=*/config_.source_map_no_program == 2);
        if (!sm.ok) {
            Log::platform()->error("{}", sm.line);
            return false;
        }
        Log::platform()->info("{}", sm.line);
        source_map_watch_ = sm.pending;
        config_.source_map_file.clear();
    }
    // GH #26 WP4 — the scripts, after the servers and before the machine runs:
    // a script that does not load is a startup failure (exit 1, §6.5).
    {
        jnext::script::ScriptHostOptions so;
        so.map_file = config_.map_file;
        so.annotations_file = config_.annotations_file;
        so.import_skoolkit_files = config_.import_skoolkit_files;
        so.import_ghidra_files = config_.import_ghidra_files;
        so.scripts  = config_.script_files;
        so.keys     = config_.script_keys;
        so.record_file = config_.record_script_file;   // GH #26 WP6
        so.program_pending = jnext::script::load_pending_for_scripts(config_.load_file);   // GH #346
        so.exits    = false;  // the GUI pauses; it never exits from a script (§6.3)
        script_host_.set_recording_info([this]() { return recording_info_of(emulator_); });
        if (!script_host_.start(*debugger_, so)) return false;
    }

    // Create the main window.
    main_window_ = new MainWindow();

    // Wire emulator pointer so menus can call into it — after the backend, so
    // the DebuggerManager set_emulator() builds adapts THIS loop owner's one
    // Debugger (GH #278 WP2).
    main_window_->set_debugger(debugger_.get());
    main_window_->set_script_host(&script_host_);   // GH #26 WP5 — the Script tab
    main_window_->set_emulator(&emulator_);
    // GH #387 - the file --annotations loaded is the one Save writes back to.
#ifdef ENABLE_DEBUGGER
    if (!config_.annotations_file.empty())
        if (auto* mgr = main_window_->debugger_manager())
            mgr->set_annotations_file(QString::fromStdString(config_.annotations_file));
#endif
    main_window_->set_unattended(exit_countdown_.armed());   // see set_delayed_exit()
    main_window_->set_joy_device_provider([this]() {      // GH #311
        return gamepad_host_ ? gamepad_host_->devices() : std::vector<JoyDeviceInfo>{};
    });

    // Route keyboard events from the Qt window to the emulator keyboard matrix,
    // through the issue-#120 minimum-hold latch: a press is applied at once,
    // but a release arriving before any frame has run is HELD BACK until one
    // has (post_frames() discharges it). Without that, a press and its release
    // delivered in the same inter-frame gap — which is every keystroke short
    // enough, and all of them once the frame rate drops — are both applied with
    // no run_frame() in between and the guest never sees the key at all.
    // The dispatch itself lives in host_key_latch::Router (and is unit-tested
    // there, rows RT-*): this callback must stay a plain forward, so that the
    // logic the guest depends on is not once again reachable only through a
    // live QApplication.
    // Host keys in, and "the keyboard has gone elsewhere" out. Both callbacks
    // live in wire_host_keys() so the suite can drive the real wiring; see the
    // header for why that matters (GH #268).
    wire_host_keys(*main_window_, key_router_);
    // GH #386 - Quick Save / Quick Load take their turn in the key queue.
    wire_host_actions(*main_window_, key_router_, pending_quick_);
    // GH #26 WP5 — Alt+1..Alt+8 are the script host keys (host_key_wiring.h).
    wire_script_keys(key_router_, *debugger_);
    // GH #403 - on macOS the script chord is Command+1..8 (MainWindow forwards
    // Command as LGUI there), everywhere else Alt+1..8.
    key_router_.set_script_chord_gui(kQtCtrlIsCommand);

    // Task 79 — SDL gamepad host + per-connector input-source wiring.
    wire_gamepad_and_sources(cfg);

    // Route emulator speed changes from the menu to the frame timer.
    main_window_->set_speed_callback([this](double multiplier) {
        set_speed_multiplier(multiplier);
    });

    // Issue #35 — route the degradation policy from Preferences to the frame
    // sequencer that acts on it.
    main_window_->set_when_slow_prefer_callback(
        [this](audio_pacing::WhenSlowPrefer prefer) {
            set_when_slow_prefer(prefer);
        });

    // GH #626 - Preferences > Input > Gamepad mappings file. Apply always forwards
    // the path; only a changed path or an edited file re-loads (a reload re-opens
    // the pads and releases held buttons).
    main_window_->set_gamepad_mappings_callback([this](const std::string& path) {
        if (gamepad_host_) gamepad_host_->reload_mappings_if_changed(path);
    });

    // Task 70 — route menu file-loads through a full cold boot (reconstruct +
    // init as if launched with --load <file>). The bool is GH #228: the
    // user's Proceed on the experimental NEX V1.3 warning, granted per load.
    main_window_->set_load_file_callback(
        [this](const std::string& file, bool allow_experimental_nex_v13) {
            cold_boot(file, allow_experimental_nex_v13);
        });

    // Issue #40 — a machine-type change (Machine menu or Preferences) is a
    // power cycle routed through the SAME cold boot. The new type is written
    // into config_ so it also survives every LATER boot (F1 / Reset / a menu
    // load), exactly as if it had been passed on the command line.
    main_window_->set_reboot_callback([this](MachineType type) {
        config_.type = type;
        config_set_  = true;
        cold_boot();
    });

    // GH #656 - an accepted board change, written into config_ for the cold boot
    // that follows and every later one.
    main_window_->set_board_callback([this](Board board) {
        config_.board = board;
        config_set_   = true;
    });

    // GH #657 - the floppy interface of the next cold boot.
    main_window_->set_floppy_config_callback([this](const MainWindow::FloppyConfig& f) {
        config_.floppy_attached = f.attached;
        for (int d = 0; d < 2; ++d) {
            config_.floppy_disk[d] = f.disk[d];
            config_.floppy_readonly[d] = f.readonly[d];
        }
        config_.floppy_save_on_exit = f.save_on_exit;
        config_set_ = true;
    });

    // GH #25 — the ESP-01 cannot be built or torn down on a running machine
    // (Emulator::setup_esp()), so a Preferences change is written into config_
    // and picked up by the next cold boot — a hard reset, a menu load, or the
    // next launch — exactly as if it had been passed on the command line.
    // Deliberately does NOT cold-boot by itself: the user changed a network
    // setting, not asked to lose what they were running.
    main_window_->set_esp_config_callback(
        [this](bool enabled, const std::vector<std::string>& allowed_hosts) {
            config_.esp_enabled       = enabled;
            config_.esp_allowed_hosts = allowed_hosts;
            config_set_               = true;
        });

    // Files the Finder opens with JNext (doc/design/MACOS-FINDER-OPEN.md):
    // installed before the event loop, which is where the launch open arrives.
    qapp_->installEventFilter(new desktop_open::FileOpenFilter(
        [this](const QString& path) {
            const qint64 ms = desktop_open::ms_since_loop_start(loop_started_, std::chrono::steady_clock::now());
            if (main_window_) main_window_->open_from_desktop(path, desktop_open::at_launch(ms));
        },
        qapp_));

    main_window_->show();

    // Re-apply scale after the window is mapped so devicePixelRatio is correct.
    // The 100ms delay ensures the window manager has finished placing the window
    // and the real DPR is available (critical on Wayland/Hi-DPI).
    QTimer::singleShot(100, main_window_, [this]() {
        main_window_->set_scale(main_window_->current_scale());
    });

    // Drive emulator frames from a single-shot timer paced by the fractional
    // deadline scheduler (issue #9): the interval alternates (e.g. 20/21 ms
    // for the 20.259 ms 50 Hz period) so the long-run rate is the EXACT
    // emulated refresh, not its whole-ms rounding. on_frame_tick() advances
    // the schedule and re-arms the timer at the end of every tick
    // (frame_timer.h: precise, single-shot, armed from now — GH #155).
    frame_timer_ = new QTimer(main_window_);
    frame_timer::configure(*frame_timer_);
    QObject::connect(frame_timer_, &QTimer::timeout, [this]() { on_frame_tick(); });
    rebase_frame_timer();     // anchor the schedule and arm the first tick

    // Set up a 1-second timer for status bar updates (FPS counter).
    status_timer_ = new QTimer(main_window_);
    QObject::connect(status_timer_, &QTimer::timeout, [this]() { on_status_tick(); });
    // Task 63 — seed the cadence window's start NOW, not on the first tick.
    // Without this the first report covers "since epoch 0" and printed the
    // nonsense `over 0ms`; with it the first window is a genuine measurement
    // from timer start to first tick.
    last_status_ms_ = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
    status_timer_->start(1000);

    return true;
}

int QtApp::run() {
    if (!qapp_) return 1;
    // Command-line RZX play/record. Deliberately here and not in init():
    // main.cpp sets them after init(), which is why reading them there made
    // --rzx-play and --rzx-record silent no-ops — see emulator_start_rzx().
    // No frame has run yet: the frame timer only fires inside exec().
    // The recording starts later, once the command-line load is in: see
    // emulator_start_rzx_record_when_loaded() in TickEffects::pre_frames().
    // GH #548: the command-line stop, now that every pending load / inject / replay is bound.
    // The debugger window is the debugger when the build has one; otherwise the run waits
    // for a remote debugger as the SDL one does.
#ifdef ENABLE_DEBUGGER
    constexpr bool kHasDebuggerWindow = true;
#else
    constexpr bool kHasDebuggerWindow = false;
#endif
    const auto stop_failed = [this](const std::string& why) {
        Log::platform()->error("{}", why);
        exit_code_ = 1;
        run_end_.set(run_end::startup_error());
        if (main_window_) main_window_->set_unattended(true);
        // Queued: quit() before exec() starts is lost, and run() has not started it.
        QMetaObject::invokeMethod(qapp_, "quit", Qt::QueuedConnection);
    };
    {
        const int coming = (load_countdown_ >= 0 ? 1 : 0) + (inject_countdown_ >= 0 ? 1 : 0) +
                           (rzx_play_file_.empty() ? 0 : 1);
        std::string why;
        if (!startup_stop_.start(*debugger_, emulator_, config_, coming,
                                  kHasDebuggerWindow ? std::vector<std::string>{}
                                                     : debug_servers_.socket_endpoints(),
                                  why))
            stop_failed(why);
    }
    const bool rzx_ok = emulator_start_rzx(emulator_, rzx_play_file_, "");
    if (!rzx_ok)
        exit_code_ = 1;   // a failed RZX load exits non-zero (as headless)
    else if (main_window_ && !rzx_play_file_.empty())
        main_window_->startup_rzx_started(rzx_play_file_);   // GH #406: --load x.rzx joins Recent Files
    if (std::string why; !rzx_play_file_.empty() &&
                         !startup_stop_.program_landed(rzx_play_file_, rzx_ok, false, why))
        stop_failed(why);
    loop_started_ = std::chrono::steady_clock::now();   // desktop_open::at_launch()
    return qapp_->exec();
}

void QtApp::shutdown() {
    if (debugger_) log_coverage_summary(*debugger_);   // GH #388
    // GH #389: --export-skoolkit / --export-ghidra, after the coverage they map is final.
    if (!floppy_at_exit(emulator_) && exit_code_ == 0) exit_code_ = 1;   // GH #657
    if (debugger_ && !write_re_exports_at_exit(*debugger_, config_) && exit_code_ == 0) exit_code_ = 1;
    // GH #492: --bug-report, after the exports, so its log tail ends at the exit.
    if (debugger_ && !config_.bug_report_path.empty()) {
        const AppConfig settings;   // the same jnext.conf the window read (JNEXT_CONFIG_DIR honoured)
        const auto file = settings.file_for_report();
        if (!write_bug_report_at_exit(emulator_, *debugger_, config_, "qt", std::string("Qt ") + qVersion(), &file) && exit_code_ == 0)
            exit_code_ = 1;
    }
    // A screenshot that was asked for and never taken is a FAILURE, not a
    // footnote. The capture is deferred while no frame is rendering (debugger
    // paused), but --delayed-automatic-exit is a hard bound and must stay one,
    // so exit can arrive with the capture still outstanding. Saying nothing and
    // returning 0 would let a script mistake "no PNG" for success — the exact
    // trap the old unconditional write avoided by emitting a stale frame.
    // Per src/core/log.h, error = "the user asked for something and did not get
    // it". That is precisely this, so: error + non-zero exit.
    if (screenshot_countdown_.armed() && !screenshot_file_.empty()) {
        // GH #276 B4 — a capture already handed to the backend is dropped at
        // this exit bound (flush_captures() → NoFrame), so it cannot land after
        // the verdict.
        if (screenshot_queued_ && debugger_) debugger_->flush_captures(jnext::dbg::CLIENT_NONE);
        // The Qt run only ends on a quit() some site recorded; the one route
        // that records nothing is the user closing the window (File > Quit).
        Log::platform()->error("{}", missed_capture_message(
            "--delayed-screenshot: NO screenshot was written to '" + screenshot_file_ +
                "' (layers: " + Renderer::layer_mask_to_string(screenshot_layers_) + ")",
            run_end_.cause_or(run_end::window_closed()),
            screenshot_countdown_.frames_left(emulator_.video_timing().refresh_60hz()),
            "capture"));
        exit_code_ = 1;
    }

    // Stop RZX recording if active (writes the file). A command-line recording
    // that did not reach the disk exits non-zero.
    if (!emulator_finish_rzx(emulator_, rzx_record_file_)) exit_code_ = 1;

    if (frame_timer_) {
        frame_timer_->stop();
    }
    if (status_timer_) {
        status_timer_->stop();
    }

    // Task 79 — close SDL_Gamepads before SDL_Quit().
    gamepad_host_.reset();
    audio_.reset();
    SDL_Quit();

    delete main_window_;
    main_window_ = nullptr;

    delete qapp_;
    qapp_ = nullptr;
}

// GH #276 B4 — CTL-12 rule 5: every boot THIS loop owner decides on — the
// Reset button / F1 / a guest NR 0x02 hard reset, a NEX load request, a menu
// load, a machine-type change — is bracketed by the hosted backend's
// begin/done, so its reconstruct contract runs as for a client's `reset(Hard)`.
void QtApp::cold_boot(const std::string& load_file, bool allow_experimental_nex_v13) {
    debugger_->on_cold_boot_begin();
    boot_machine(load_file, allow_experimental_nex_v13);
    debugger_->on_cold_boot_done();
}

void QtApp::boot_machine(const std::string& load_file, bool allow_experimental_nex_v13) {
    Log::platform()->info("Cold boot (reconstruct + init), load_file='{}'",
                          load_file.empty() ? "(none)" : load_file.c_str());
    ++cold_boots_;
    startup_stop_.on_cold_boot();   // GH #548: a cold boot cancels a stop not yet taken

    // Issue #40 — the sequence itself lives in platform/emulator_boot.h and is
    // shared with SdlApp; this supplies only the Qt-specific steps. Placement-
    // new keeps &emulator_ stable, so main_window_'s pointer, the debugger and
    // the mouse dispatcher (all bound to the stable address / its sub-objects)
    // stay valid; only the emulator-side wiring needs re-binding.
    ColdBootHooks hooks;
    hooks.rewire_host = [this](const EmulatorConfig& cfg) {
        // The reconstructed emulator/keyboard start at defaults: rebind the
        // window pointer, then re-create + re-wire + re-enumerate the gamepad
        // host and the per-connector input sources.
        if (main_window_) main_window_->set_emulator(&emulator_);
        wire_gamepad_and_sources(cfg);
    };
    hooks.cancel_pending_work = [this]() {
        inject_countdown_ = -1;
        load_countdown_   = -1;
    };
    hooks.schedule_load = [this](const std::string& file, int delay_frames) {
        set_pending_load(file, delay_frames);
    };
    hooks.on_booted = [this]() {
        // Re-anchor the deadline schedule to the (possibly changed) refresh
        // rate — a cold boot is a restart, so rebase rather than glide.
        rebase_frame_timer();
    };
    // GH #228 — the warning dialog's Proceed grants the V1.3 opt-in for this
    // boot's load only; the stored config_ is left untouched, so the next
    // boot (hard reset, another menu load) starts from the startup policy.
    EmulatorConfig boot_cfg = config_set_ ? config_ : EmulatorConfig{};
    if (allow_experimental_nex_v13) boot_cfg.allow_experimental_nex_v13 = true;
    // The boot ends an RZX recording (emulator_cold_boot writes it first):
    // tell the user, who otherwise believes it is still running.
    const bool        rzx_was_recording = emulator_.rzx_recorder().is_recording();
    const std::string rzx_path          = emulator_.rzx_recorder().output_path();
    // A recording boots the machine it was made on, which stays selected for
    // later boots, as Machine > Machine Type would (emulator_cold_boot()); the
    // window shows it (MainWindow::set_emulator()).
    hooks.keep_machine = [this](MachineType type) { config_.type = type; };
    emulator_frontend_cold_boot(emulator_, std::move(boot_cfg), load_file, hooks);
    if (rzx_was_recording && main_window_) {
        main_window_->rzx_recording_ended_by_reset(
            QString::fromStdString(rzx_path), !emulator_.rzx_output_failed(rzx_path));
    }
}

int64_t QtApp::TickEffects::now_us() const { return steady_now_us(); }

int QtApp::TickEffects::queued_ms() const { return app.audio_->queued_ms(); }

void QtApp::on_frame_tick() {
    // Task 91 — the tick's order and its cross-tick state live in
    // frame_sequencer::Sequencer, under unit test (frame_sequencer_test).
    // This is the whole of the Qt-side frame tick.
    //
    // GH #155 — a frame the previous tick handed to the widget and no paint
    // has served yet is painted FIRST, before this tick overwrites the
    // framebuffer it lives in. On Windows the timer event that starts this
    // tick can be dispatched ahead of the widget's low-priority repaint
    // request (frame_timer.h), so without this that frame is lost; elsewhere
    // the event loop has already painted it and this does nothing.
    if (main_window_) {
        if (EmulatorWidget* w = main_window_->emulator_widget())
            w->flush_pending_present();
    }

    TickEffects fx{*this};
    seq_.tick(fx);

    // The timer is single-shot, so a tick that ended without arming it would
    // stop the machine. Every path through the sequencer arms it at step 15 and
    // every re-anchor (cold boot, speed change) arms it in rebase_frame_timer();
    // this re-anchors if some path ever ends a tick without either — today
    // only an abandoned tick could (pre_frames() returning false), and the Qt
    // frontend never abandons one.
    if (frame_timer_ && !frame_timer_->isActive()) {
        ++rescue_rearms_;
        rebase_frame_timer();
    }
}

// --- TickEffects: the frontend work the sequencer drives -------------------
// Each method below is a direct call into an existing subsystem. There are no
// ordering decisions here and no state: both moved into the sequencer.

bool QtApp::TickEffects::pre_frames() {
    // GH #548: the debugger window's Pause and Run are slots that run between ticks, so a stop and a resume
    // can both fall before this tick's frames: the startup stop is checked (and put back) before them.
    // SDL and headless issue every verb in the pump, which a poll already follows before any frame.
    app.startup_stop_.poll();
    QtApp& a = app;

    // Task 79 — Qt owns the event loop, so SDL never runs its own; drain the
    // SDL event queue each frame and feed controller add/remove/button/axis
    // events to the gamepad host (all other SDL events are ignored — SDL is
    // audio + gamepads only in the GUI build).
    if (a.gamepad_host_) {
        SDL_Event e;
        while (SDL_PollEvent(&e)) {
            a.gamepad_host_->handle_event(e);
        }
    }

    // The deferred cold boots — an M_EXECCMD `.run` of a NEX, a hard reset
    // (Reset button / F1 / a program's NR 0x02 bit 1) — are NOT polled here any
    // more: post_frames() polls them after the frames and BEFORE the backend's
    // pump, as SdlApp and HeadlessApp do (GH #278 WP2, B3 obligation 2). So this
    // step never reconstructs the machine, and the tick is never abandoned
    // here; the sequencer's abandon path stays for a frontend that needs it.

    // Apply pending inject when countdown reaches zero.
    if (a.inject_countdown_ == 0) {
        const bool injected =
            a.emulator_.inject_binary(a.inject_file_, a.inject_org_, a.inject_pc_);
        a.inject_countdown_ = -1;
        if (std::string why; !a.startup_stop_.program_landed(a.inject_file_, injected, true, why)) {
            Log::platform()->error("{}", why);
            a.exit_code_ = 1;
            a.run_end_.set(run_end::startup_error());
            if (a.main_window_) a.main_window_->set_unattended(true);
            a.qapp_->quit();
            return false;   // abandon the tick: not one frame of the program runs
        }
    } else if (a.inject_countdown_ > 0) {
        --a.inject_countdown_;
    }

    // Apply pending load when countdown reaches zero (auto-detect format).
    if (a.load_countdown_ == 0) {
        // Shared format dispatch (incl. .rzx) — see platform/emulator_boot.h.
        // GH #386 - the load wipes the matrix, keys the host holds included; the
        // helper re-asserts them.
        const bool loaded = emulator_apply_load_keeping_keys(
            a.emulator_, a.load_file_, a.tape_realtime(), [&a](MachineType t) {
                a.config_.type = t;
                if (a.main_window_) a.main_window_->sync_machine_type_display();
            }, a.key_router_);
        if (!loaded) {
            Log::platform()->error("load: failed to load '{}'", a.load_file_);
            a.exit_code_ = 1;   // a failed load exits non-zero (as headless)
        } else {
            // CAP-SRC: the program's own symbols and source map, if it has
            // them. A refused one is named in the log, the status bar and the
            // Source tab.
            const auto sidecars = a.debugger_->load_program_sidecars(a.load_file_);
#ifdef ENABLE_DEBUGGER
            // The debugger manager logs it as well as showing it.
            if (a.main_window_)
                if (auto* mgr = a.main_window_->debugger_manager()) mgr->report_sidecars(sidecars);
#else
            if (!sidecars.problem.empty())
                Log::platform()->warn("load: {}", sidecars.problem);
#endif
            // --source-map: attached once, as the user's map, on top of them.
            if (!a.config_.source_map_file.empty()) {
                const auto sm = emulator_attach_cli_source_map(
                    *a.debugger_, a.config_.source_map_file,
                    program_loads_later(a.load_file_));
                if (sm.ok) {
                    Log::platform()->info("{}", sm.line);
                    a.source_map_watch_ = sm.pending;
                } else {
                    Log::platform()->error("{}", sm.line);
                    a.exit_code_ = 1;
                }
            }
        }
        // GH #548: the program is in, with its symbols: arm the startup stop.
        if (std::string why; !a.startup_stop_.program_landed(a.load_file_, loaded, false, why)) {
            Log::platform()->error("{}", why);
            a.exit_code_ = 1;
            a.run_end_.set(run_end::startup_error());
            if (a.main_window_) a.main_window_->set_unattended(true);
            a.qapp_->quit();
            a.load_countdown_ = -1;   // the load is done: the abandoned tick must not repeat it
            return false;   // abandon the tick: not one frame of the program runs
        }
        a.config_.source_map_file.clear();
        // GH #346 - the scripts held back for the program's maps (the GUI keeps
        // running on a failure, as for a failed --source-map).
        if (!a.script_host_.program_loaded()) a.exit_code_ = 1;
        // A File > Open load that failed gets its dialog (deferred to the
        // event loop by the window; this is inside the frame tick).
        if (a.main_window_) a.main_window_->load_finished(a.load_file_, loaded);
        a.load_countdown_ = -1;
    } else if (a.load_countdown_ > 0) {
        --a.load_countdown_;
    }

    // A --source-map still waiting for its tape program: dropped by a mismatch exits 1.
    if (a.source_map_watch_) {
        std::string why;
        switch (emulator_poll_cli_source_map(*a.debugger_, &why)) {
            case CliSourceMapWatch::Waiting: break;
            case CliSourceMapWatch::Done: a.source_map_watch_ = false; break;
            case CliSourceMapWatch::Failed:
                Log::platform()->error("--source-map: dropped: {}", why);
                a.exit_code_ = 1;
                a.source_map_watch_ = false;
                break;
        }
    }

    // --rzx-record, once the load/inject above is in the machine.
    if (!emulator_start_rzx_record_when_loaded(
            a.emulator_, a.rzx_record_file_, a.rzx_record_started_,
            a.load_countdown_ >= 0 || a.inject_countdown_ >= 0))
        a.exit_code_ = 1;

    // --delayed-screenshot-layers: arm the compositor layer mask for the frames
    // rendered in this tick — the last of them is the one the screenshot below
    // captures — and take it down again right after. Default LAYER_ALL makes
    // both calls no-ops, so the unmasked path is bit-identical to before.
    // Trade-off: the mask lives on the one Renderer the GUI also displays, so
    // for that single tick (~20 ms) the on-screen window shows the same masked
    // composite that lands in the PNG. Rendering a second, separate pass for
    // the screenshot would avoid that, but re-running render_frame also
    // re-advances per-frame renderer state (the ULA flash counter), which would
    // make `--delayed-screenshot-layers all` differ from the plain
    // --delayed-screenshot default. One frame of flicker is the cheaper bug.
    //
    // GH #276 B4 (O2) — handed to the backend when the countdown comes due
    // (platform/cli_capture.h): it arms the mask now, forces the tick's frames
    // to render, and post_frames()' pump writes the last of them and takes the
    // mask down — the frame, mask and file this tick used to handle itself.
    // Queued once, however many (paused) ticks it then waits.
    if (a.screenshot_countdown_.due() && !a.screenshot_queued_) {
        if (queue_cli_screenshot(*a.debugger_, a.screenshot_file_, a.screenshot_layers_) ==
            jnext::dbg::Result::Ok)
            a.screenshot_queued_ = true;
        else
            a.screenshot_refused_ = true;   // reported in post_frames, as a failed write
    }

    return true;
}

void QtApp::TickEffects::run_frame(bool composite) {
    app.emulator_.set_render_enabled(composite);
    app.emulator_.run_frame();
    ++app.frame_count_;
}

void QtApp::TickEffects::push_audio(bool hold_on_underrun) {
    app.audio_->push_from_mixer(app.emulator_.mixer(), hold_on_underrun);
}

void QtApp::TickEffects::present(bool carries_new_content) {
    // Update the display widget with the in-memory framebuffer (640×256).
    // The widget vertically doubles to 640×512 internally during prescale.
    // GH #544: while the screen is hidden (fast boot), the widget gets one held black frame.
    // GH #594: display_frame() is the 640x256 framebuffer, or the HDMI picture around it.
    int w = 0, h = 0;
    const uint32_t* pic = app.emulator_.display_frame(w, h);
    const fast_boot::Shown s = fast_boot::shown_frame(
        app.emulator_.fast_boot_hides_screen(), pic, w, h,
        app.emulator_.framebuffer_generation());
    app.main_window_->emulator_widget()->set_frame_size(w, h);
    app.main_window_->emulator_widget()->update_frame(s.pixels, w, h, carries_new_content, s.generation);
}

void QtApp::TickEffects::post_frames(int frames_rendered) {
    QtApp& a = app;

    // Issue #120 — end of tick: any key whose release was held back has now
    // been seen by the guest and may come up. The gate on frames_rendered (a
    // paused tick emulates nothing, so the hold is not yet honoured) lives in
    // Router::on_tick_end and is pinned by rows RT-04a/b/c.
    a.key_router_.on_tick_end(frames_rendered);

    // GH #644 — the program's magic script `exit [N]`: an unattended quit (as a
    // signal), before the cold-boot polls so a same-frame reset cannot drop it.
    if (take_guest_exit(a.emulator_, a.exit_code_, a.run_end_)) {
        a.main_window_->set_unattended(true);
        if (!emulator_finish_rzx(a.emulator_, a.rzx_record_file_)) a.exit_code_ = 1;
        a.qapp_->quit();
        return;
    }

    // GH #386 - a Quick Save / Quick Load that has waited its turn behind the
    // keys typed before it. The Router holds every later key until
    // action_done(), however the action ends (saved, refused, nothing to load,
    // cold-booted: a boot's attach() has already lifted it, so this is then a
    // harmless no-op). A Quick Load that cold-booted leaves the rest of the tick
    // to the next one, as the cold boots below do.
    if (a.pending_quick_) {
        const jnext::QuickAction act = *a.pending_quick_;
        a.pending_quick_.reset();
        const unsigned boots = a.cold_boots_;
        if (a.main_window_) {
            if (act == jnext::QuickAction::Save) a.main_window_->quick_save_now();
            else                                 a.main_window_->quick_load_now();
        }
        a.key_router_.action_done();
        if (a.cold_boots_ != boots) return;
    }

    // THE DEFERRED COLD BOOTS, polled BEFORE the pump (GH #278 WP2 — the B3
    // obligation, CAP-CTL-12's ordering paragraph). A guest raises them inside
    // THIS tick's frames: an M_EXECCMD `.run` of a NEX (same cold-boot path as
    // a menu load) and a hard reset (Reset button / F1 / a program's NR 0x02
    // bit 1 — a power-on cold boot, which cannot run inside run_frame()).
    // Performing them here, before a client's commands, is what makes a guest
    // reset and a client `reset(Hard)` in one tick run in THAT order; they used
    // to be polled in pre_frames(), i.e. next tick, so a client `reset(Hard)` in
    // this pump destroyed the machine with the guest's request still pending on
    // it and the guest reset silently never happened (row qt-host-order-func).
    // SdlApp and HeadlessApp poll in the same place, in the same order.
    //
    // cold_boot() reconstructs the emulator, so the rest of this tick — the
    // pump, the delayed-screenshot / delayed-exit countdowns, the debugger
    // refresh — is left to the next one, which runs on the fresh machine: what
    // SdlApp's `continue` does, and what the abandoned pre_frames() tick used to.
    //
    // GH #93 — a File > Insert / Eject SD card first, so a reset in the same
    // tick boots the new card (emulator_service_sd_card_change()).
    if (auto sd = emulator_service_sd_card_change(a.emulator_, a.config_, a.config_set_);
        sd && a.main_window_) {
        a.main_window_->sd_card_change_finished(QString::fromStdString(sd->change.image),
                                                QString::fromStdString(sd->error),
                                                sd->change.slot);
    }
    if (std::string load_file = a.emulator_.take_nex_load_request(); !load_file.empty()) {
        a.cold_boot(load_file);
        return;
    }
    if (a.emulator_.take_hard_reset_request()) {
        a.cold_boot();
        return;
    }

    // GH #276 B4 — SES-03: the hosted backend's service call, once per tick
    // after the frame batch and after the cold-boot polls above — BEFORE the
    // --delayed-screenshot outcome below, which reads what this pump wrote.
    // §4.8 places it "where check_breakpoint_hit() sits today", i.e. in this
    // post-frames slot.
    // GH #12 (package D, WP-5) — T's budget: drain a paused remote's commands,
    // never block the tick (platform/debug_servers.h). Same call, same place.
    a.pump_hint_ = a.debugger_->pump(
        DebugServers::frame_loop_budget(a.debugger_->state().paused, a.pump_hint_));
    a.startup_stop_.poll();   // GH #548

    // Delayed screenshot: take after countdown expires. The screenshot
    // helper vertically doubles the in-memory 640×256 framebuffer so the
    // emitted PNG is 640×512 (square pixels, G104 Phase 7).
    //
    // Note: screenshot/exit countdowns decrement once per QTimer tick
    // (not once per emulator frame), so during a fastload burst the
    // countdowns still tick at 50 Hz wall-clock. Regression screenshots
    // are taken in headless mode (SDL path), which is unaffected; in
    // GUI use the imprecision is on the order of the burst length
    // (sub-second) and not user-visible.
    if (a.screenshot_countdown_.due()) {
        if (a.screenshot_refused_ || frames_rendered > 0) {
            // The pump above wrote the frame composited with the mask armed in
            // pre_frames(); flush_captures() — the backend's exit bound for its
            // CLIENT_NONE captures — says how it ended (GH #276 B4, O2). If the
            // write failed (missing directory, no permission, disk full) the
            // file the user asked for does not exist, which is the same failure
            // as never taking it at all: error + non-zero exit, per
            // QtApp::shutdown()'s contract. save_screenshot_*() has already
            // logged WHY; the format is the extension (GH #18).
            const bool ok = !a.screenshot_refused_ &&
                            a.debugger_->flush_captures(jnext::dbg::CLIENT_NONE) ==
                                jnext::dbg::Result::Ok;
            if (!ok) {
                Log::platform()->error(
                    "--delayed-screenshot: FAILED to write '{}' (layers: {}); "
                    "see the error above. Exiting non-zero.",
                    a.screenshot_file_, Renderer::layer_mask_to_string(a.screenshot_layers_));
                a.exit_code_ = 1;
            }
            a.screenshot_countdown_.disarm();  // done
            a.screenshot_queued_    = false;
            a.screenshot_refused_   = false;
            a.screenshot_deferred_warned_ = false;
        } else {
            // The debugger is paused: run_frame() never ran, so the framebuffer
            // is a stale frame composited with LAYER_ALL. Writing it would
            // silently ignore the layer selection the user explicitly asked
            // for. Hold the countdown at 0 and capture on the first tick that
            // actually renders — but say so, once, rather than sitting mute.
            if (!a.screenshot_deferred_warned_) {
                Log::platform()->warn(
                    "--delayed-screenshot: due now, but the debugger is paused so no "
                    "frame is being rendered; deferring the capture (layers: {}). "
                    "Resume to take it.",
                    Renderer::layer_mask_to_string(a.screenshot_layers_));
                a.screenshot_deferred_warned_ = true;
            }
            // GH #276 B4 — the capture stays queued in the backend, which keeps
            // its mask armed until a frame renders (it used to be taken down
            // here and re-armed by the next pre_frames()).
        }
    } else if (a.screenshot_countdown_.pending()) {
        a.screenshot_countdown_.tick(a.emulator_.video_timing().refresh_60hz());
    }

    // GH #364 — SIGINT/SIGTERM: the unattended quit, as the auto-exit below
    // (finish RZX first: closeEvent would otherwise show a modal dialog on a
    // failed write). main() re-raises the signal for the status.
    if (const int sig = quit_signal::pending(); sig != 0 && !a.quit_signal_handled_) {
        a.quit_signal_handled_ = true;
        Log::platform()->info("{} received: quitting", quit_signal::name(sig));
        a.run_end_.set(run_end::signal(quit_signal::name(sig)));
        a.main_window_->set_unattended(true);
        emulator_finish_rzx(a.emulator_, a.rzx_record_file_);
        a.qapp_->quit();
    }

    // Delayed automatic exit.
    if (a.exit_countdown_.due()) {
        Log::platform()->info("automatic exit triggered");
        a.run_end_.set(run_end::auto_exit());
        // Deferred command-line work it cuts off fails the run
        // (platform/auto_exit.h).
        if (!auto_exit_finds_no_deferred_work(a.emulator_, {
                {"--load", a.load_file_, a.load_countdown_ >= 0},
                {"--inject", a.inject_file_, a.inject_countdown_ >= 0},
                {"--rzx-record", a.rzx_record_file_,
                 !a.rzx_record_file_.empty() && !a.rzx_record_started_},
            }))
            a.exit_code_ = 1;
        // Finish an RZX recording HERE, before quit(): quit() closes the main
        // window, and MainWindow::closeEvent() reports a recording it has to
        // stop in a modal dialog — right for a user closing the window, but an
        // unattended exit would then wait forever on a dialog nobody answers.
        if (!emulator_finish_rzx(a.emulator_, a.rzx_record_file_)) a.exit_code_ = 1;
        a.qapp_->quit();
        a.exit_countdown_.disarm();  // done
    } else if (a.exit_countdown_.pending()) {
        a.exit_countdown_.tick(a.emulator_.video_timing().refresh_60hz());
    }

#ifdef ENABLE_DEBUGGER
    if (auto* mgr = a.main_window_->debugger_manager()) {
        mgr->check_breakpoint_hit();
        mgr->refresh_panels();
    }
#endif
    // GH #306 — the Machine > Pause checkmark and the "Paused" cell follow the
    // backend's pause state, whoever caused it. After the block above, and
    // outside it, so the Qt-without-debugger build gets it too.
    a.main_window_->sync_pause_state();
}

void QtApp::TickEffects::set_timer_interval(int ms) {
    app.reschedule_frame_timer(ms);
}

void QtApp::on_status_tick() {
    if (!main_window_) return;

    // GH #558: an SD card image changed from outside JNEXT (replaced, resized, rewritten under a writes file): warn once per kind.
    main_window_->poll_card_files();

    double fps = static_cast<double>(frame_count_);
    frame_count_ = 0;

    // Task 63 (issue #9) — drain the present-cadence window.
    //
    // The two figures answer different questions and MUST NOT be conflated:
    // `emulated` says how fast the machine is being simulated, `presented`
    // says how much of that the user actually saw. Issue #9 is entirely about
    // the second, and the old instruments only ever reported the first.
    if (main_window_->emulator_widget()) {
        const uint64_t pc = main_window_->emulator_widget()->present_count();
        seq_.cadence().presented = pc - last_present_count_;
        last_present_count_ = pc;
    }
    const int64_t now_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
    const present_cadence::Report cad =
        present_cadence::summarize(seq_.cadence(), now_ms - last_status_ms_);
    last_status_ms_ = now_ms;
    seq_.reset_cadence();

    // A window with no duration is not a measurement — do not print one.
    // (last_status_ms_ is seeded when the timer starts, so this only guards
    // a clock anomaly, not the ordinary first tick.)
    // GH #208 — drain the device-boundary fill window on the same cadence as
    // the audio-catchup counters below, unconditionally (a non-reportable
    // window must not leak its counts into the next one).
    const audio_fill::StatsWindow fill =
        audio_ ? audio_->take_fill_stats() : audio_fill::StatsWindow{};
    if (cad.reportable) {
        // Appended only when the device callback actually manufactured
        // samples: a healthy host's line reads exactly as before, and any
        // nonzero figure IS the #208 symptom, quantified — ms of held audio
        // and the number of distinct starvation episodes in the window.
        std::string fill_note;
        if (fill.fill_pairs > 0) {
            char buf[64];
            std::snprintf(buf, sizeof(buf), " | audio-fill: %lld ms (%lld events)",
                          static_cast<long long>(fill.fill_pairs * 1000 /
                                                 Mixer::SAMPLE_RATE),
                          static_cast<long long>(fill.fill_events));
            fill_note = buf;
        }
        Log::platform()->debug(
            "cadence: emulated={} presented={} dropped={} "
            "(superseded={} unrendered={} lost={}) over {}ms | "
            "audio-catchup: {} doubles, {} skips, {} pull-ins{}",
            cad.emulated, cad.presented, cad.dropped,
            cad.superseded, cad.unrendered, cad.lost, cad.elapsed_ms,
            seq_.audio_doubles(), seq_.audio_skips(), seq_.audio_pull_ins(),
            fill_note);
    }
    seq_.reset_audio_counters();

    // Task 63 (issue #9) — tick-delivery diagnostics: WHERE the time goes.
    // Same window as the cadence line above (drained by the same 1 s timer),
    // same reportable gate. Drain the widget's paint samples into the window
    // first so one report carries all four mechanisms; then reset. All
    // semantics live in src/platform/tick_stats.h — this is formatting only.
    EmulatorWidget::FlushStats flush{};
    // GH #428 — idle-redraw counters: display uploads and debugger-panel
    // refreshes made in this window (0 and 0 for a paused, unchanged machine).
    uint64_t uploads = 0, panel_refreshes = 0;
    if (main_window_->emulator_widget()) uploads = main_window_->emulator_widget()->take_upload_count();
#ifdef ENABLE_DEBUGGER
    if (auto* mgr = main_window_->debugger_manager()) panel_refreshes = mgr->take_panel_refresh_count();
#endif
    if (main_window_->emulator_widget()) {
        seq_.stats().paint_us = main_window_->emulator_widget()->take_paint_stats();
        flush = main_window_->emulator_widget()->take_flush_stats();
    }
    const uint64_t rearms = tick_rearms_, rescues = rescue_rearms_;
    tick_rearms_ = rescue_rearms_ = 0;
    const tick_stats::Report ts = tick_stats::summarize(seq_.stats());
    seq_.reset_stats();
    if (cad.reportable) {
        // µs stats -> "avg/min/max ms"; a stat with no samples prints n/a
        // (the unit lives inside the helper so "n/a" never grows a suffix).
        const auto ms3 = [](const tick_stats::StatReport& s) -> std::string {
            if (!s.valid) return "n/a";
            char buf[64];
            std::snprintf(buf, sizeof(buf), "%.1f/%.1f/%.1fms",
                          s.mean / 1000.0, s.min / 1000.0, s.max / 1000.0);
            return buf;
        };
        // queue samples are already ms integers.
        const auto qms = [](const tick_stats::StatReport& s) -> std::string {
            if (!s.valid) return "n/a";
            char buf[64];
            std::snprintf(buf, sizeof(buf), "%.1f/%lld/%lldms", s.mean,
                          static_cast<long long>(s.min),
                          static_cast<long long>(s.max));
            return buf;
        };
        Log::platform()->debug(
            "ticks: n={} interval avg/min/max={} late(>{:.1f}ms)={} "
            "handler avg/min/max={} emu avg/min/max={} "
            "queue avg/min/max={} paint avg/min/max={} | "
            "timer re-armed={} rescued={} | pending-paint checked={} painted={} | "
            "uploads={} panel-refreshes={}",
            ts.ticks, ms3(ts.interval_us), ts.late_threshold_us / 1000.0,
            ts.late, ms3(ts.handler_us), ms3(ts.emu_us), qms(ts.queue_ms),
            ms3(ts.paint_us), rearms, rescues, flush.checked, flush.painted,
            uploads, panel_refreshes);
    }

    // Read current CPU speed from NextREG 0x07 (bits 1:0).
    int speed_idx = emulator_.nextreg().cached(0x07) & 0x03;

    // Issue #120 — pass the machine's own frame period so the status bar can
    // report the speed ACHIEVED, not just the one requested.
    //
    // The rate handed over is normalised by the window ACTUALLY MEASURED, not
    // by the nominal 1000 ms. status_timer_ is a plain QTimer with no
    // setTimerType (above), i.e. Qt::CoarseTimer, whose documented tolerance is
    // 5% of the interval — so `fps`, a raw frame count over a nominally-1 s
    // window, carries up to ±5 percentage points of pure instrument error.
    // Dividing by the real elapsed time removes that term outright, which is
    // what lets the shortfall margin in speed_report.h be as tight as it is
    // (the alternative would have been a margin wide enough to swallow the
    // instrument's own jitter, i.e. one that never fires).
    //
    // Note this deliberately does NOT touch the `fps` figure shown in the FPS
    // cell: that number has read as a frame COUNT for as long as it has
    // existed, and changing it is not this issue's business.
    const double measured_rate = speed_report::rate_from_window(fps, cad.elapsed_ms);
    main_window_->update_status(fps, static_cast<double>(cad.presented),
                                speed_idx, speed_multiplier_,
                                emulator_.frame_period_ms(), measured_rate);
}

bool QtApp::tape_realtime() const
{
    return main_window_ ? !main_window_->tape_fast_load() : false;
}

jnext::remote::zrcp::SdFileAddReply QtApp::route_sd_file_add(MainWindow* window, Emulator& emu,
                                                             const jnext::remote::zrcp::SdFileAddRequest& r)
{
    return window ? window->remote_sd_file_add(r) : sdmanager::remote_add(emu, r, {});
}
