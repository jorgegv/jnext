#pragma once

#include <chrono>
#include <string>
#include <cstdint>
#include <memory>
#include <optional>
#include <vector>

#include "core/emulator.h"
#include "core/emulator_config.h"
#include "debug/debugger.h"
#include "platform/cli_delay.h"
#include "platform/host_probe.h"
#include "platform/magic_printf.h"
#include "platform/debug_servers.h"
#include "platform/startup_stop.h"
#include "platform/run_end.h"
#include "script/script_host.h"
#include "input/gamepad_host.h"
#include "platform/frame_sequencer.h"
#include "platform/host_key_latch.h"
#include "platform/quick_snapshot_chord.h"
#include "core/screenshot.h"
#include "video/renderer.h"

class QApplication;
class QTimer;
class MainWindow;
class SdlAudio;

/// Qt6-based application shell for the emulator.
///
/// Replaces SdlApp when ENABLE_QT_UI is defined.  SDL is still used for
/// audio output; the display and input are handled by Qt.
class QtApp {
public:
    QtApp();
    ~QtApp();

    // Non-copyable.
    QtApp(const QtApp&) = delete;
    QtApp& operator=(const QtApp&) = delete;

    /// Set emulator config before calling init().
    void set_config(const EmulatorConfig& cfg) { config_ = cfg; config_set_ = true; }

    /// Schedule a binary injection after `delay_frames` frames.
    void set_pending_inject(const std::string& file, uint16_t org,
                            uint16_t pc, int delay_frames);

    /// Schedule a file load (e.g. .nex) after `delay_frames` frames.
    void set_pending_load(const std::string& file, int delay_frames);

    /// GH #402 - the session's one fast/real-time setting: the Tape > Fast Load
    /// toggle (--tape-realtime has set it for the session, main.cpp). Read by
    /// File > Load, --load and the debugger's load, as Tape > Open reads it.
    bool tape_realtime() const;
    /// --rzx-play / --rzx-record. Acted on at the start of run(), so they may
    /// be called before or after init() (see emulator_start_rzx()).
    void set_rzx_play(const std::string& file) { rzx_play_file_ = file; }
    void set_rzx_record(const std::string& file) { rzx_record_file_ = file; }

    /// Schedule a screenshot after `delay_frames` frames. `layer_mask` is a
    /// Renderer::LayerMask bitmask (--delayed-screenshot-layers), armed on the
    /// renderer for the captured frame only. Renderer::LAYER_ALL = no-op.
    void set_delayed_screenshot(const std::string& file, int delay_frames,
                                uint8_t layer_mask);
    /// The same capture, due after `delay_seconds` EMULATED seconds (cli::Delay:
    /// each frame counts 1/50 or 1/60 s at the refresh it ran at).
    void set_delayed_screenshot_seconds(const std::string& file, int delay_seconds,
                                        uint8_t layer_mask);

    /// Schedule automatic exit after `delay_frames` frames. main() resolves
    /// --delayed-automatic-exit (seconds) and --delayed-automatic-exit-frames
    /// (frames, wins when both given) into one of the two setters.
    void set_delayed_exit(int delay_frames);
    /// The same bound in EMULATED seconds (cli::Delay).
    void set_delayed_exit_seconds(int delay_seconds);

    /// Process exit status, valid after shutdown(). Non-zero when a requested
    /// --delayed-screenshot was never written (the debugger stayed paused, so
    /// no frame was ever rendered for it, and the emulator exited first).
    int exit_code() const { return exit_code_; }

    /// Set emulator speed multiplier (e.g. 0.5, 1.0, 2.0, 4.0).
    /// Adjusts the frame timer interval accordingly.
    void set_speed_multiplier(double multiplier);
    double speed_multiplier() const { return speed_multiplier_; }

    /// Issue #35 — what a host that cannot emulate in real time sacrifices.
    /// A frontend-only knob (like --speed and --tape-realtime), so it is set
    /// here rather than carried in EmulatorConfig: the emulated machine has no
    /// opinion about it. Safe to call at any time, including before init() and
    /// live from Preferences.
    void set_when_slow_prefer(audio_pacing::WhenSlowPrefer prefer);
    audio_pacing::WhenSlowPrefer when_slow_prefer() const {
        return seq_.when_slow_prefer();
    }

    /// Initialize Qt, SDL audio, emulator, and create the main window.
    bool init(int argc, char* argv[]);

    /// Enter the Qt event loop (blocks until the window is closed).
    int run();

    /// Clean up SDL audio and Qt resources.
    void shutdown();

    Emulator& emulator() { return emulator_; }

    /// Task 66 — access to the main window for applying saved GUI
    /// preferences after init(). Valid only after a successful init().
    MainWindow* main_window() { return main_window_; }
    /// GH #568: how the ZRCP `sd-file-add` of this loop owner is answered. The window answers while it exists (it knows
    /// when an upgrade or a go back owns the card, and FatFs is not reentrant); with no window the same logic runs with no
    /// card operation in flight. A function of its own so a test can pin the routing.
    static jnext::remote::zrcp::SdFileAddReply route_sd_file_add(MainWindow* window, Emulator& emu,
                                                                 const jnext::remote::zrcp::SdFileAddRequest& r);

    /// Task 70 — power-on cold boot: reconstruct the emulator in place and
    /// re-run the proven startup init() path. `load_file` empty = clean
    /// NextZXOS boot (Reset button / F1 / a program's NR 0x02 hard reset);
    /// non-empty = boot as if launched with --load <file> (menu file load).
    /// `allow_experimental_nex_v13` (GH #228) is the GUI warning dialog's
    /// Proceed for THIS load only: it overlays the config for this one boot
    /// and is NOT remembered — a later boot uses the startup config again
    /// (where --experimental-nex-v1.3, if given, already set it).
    void cold_boot(const std::string& load_file = std::string(),
                   bool allow_experimental_nex_v13 = false);

    /// GH #276 B4 — the process-lifetime debugger backend this loop owner
    /// hosts: built by a successful init(), kept across every cold boot,
    /// pumped once per tick in post_frames(). THE ONE `Debugger` for this
    /// `Emulator` — the `DebuggerManager` adapts this instance (handed over by
    /// `MainWindow::set_debugger()`) rather than constructing its own (the
    /// backend's reconstruct detector in `load()` misreads with two). Valid
    /// only after init() returned true.
    jnext::dbg::Debugger& debugger() { return *debugger_; }

private:
    /// The cold boot itself — what `LoopDriver::cold_boot` runs for a client's
    /// `reset(Hard)`, which brackets it with its own capture. cold_boot() is
    /// this plus the hosted backend's begin/done pair (GH #276 B4).
    void boot_machine(const std::string& load_file, bool allow_experimental_nex_v13);

    void on_frame_tick();
    void on_status_tick();

    // Task 91 — the frame tick's ORDER and its persistent state now live in
    // frame_sequencer::Sequencer (src/platform/frame_sequencer.h), where a
    // unit suite drives them over thousands of simulated ticks with a fake
    // clock and a fake audio device. What remains on this side is the
    // irreducibly Qt/SDL/Emulator-shaped work, exposed to the sequencer
    // through this adapter. Each method is a direct call into an existing
    // subsystem: no ordering decisions, no state of its own.
    struct TickEffects {
        QtApp& app;

        int64_t now_us() const;
        int64_t period_us() const { return app.effective_frame_period_us(); }
        double  speed_multiplier() const { return app.speed_multiplier_; }
        bool    audio_present() const { return static_cast<bool>(app.audio_); }
        int     queued_ms() const;  // SdlAudio is incomplete here
        bool    paused() const { return app.emulator_.debug_state().paused(); }
        bool    fastload_active() const { return app.emulator_.fastload_active(); }
        bool    screenshot_due() const { return app.screenshot_countdown_.due(); }

        bool pre_frames();
        void run_frame(bool composite);
        void reset_render_hint() { app.emulator_.set_render_enabled(true); }
        void push_audio(bool hold_on_underrun);
        void present(bool carries_new_content);
        void post_frames(int frames_rendered);
        void set_timer_interval(int ms);
    };

    // Task 79 — (re)create the gamepad host and wire the per-connector input
    // sources (cursor-keys routing + SDL pad gating) to the current emulator.
    // Shared by init() and cold_boot() (which reconstructs the emulator).
    void wire_gamepad_and_sources(const EmulatorConfig& cfg);

    // Task 63 (issue #9) — fractional frame-deadline pacing. See
    // src/platform/frame_deadline.h for the policy. These stay thin Qt-side
    // wrappers: the schedule itself is owned and advanced by seq_, and Task 91
    // put that wiring under test (test/platform/frame_sequencer_test.cpp), so
    // there is no longer an untestable gap for logic to hide in here.
    /// Effective frame period (video refresh scaled by the speed
    /// multiplier), integer microseconds.
    int64_t effective_frame_period_us() const;
    /// Re-anchor the deadline schedule at now and restart the timer's
    /// period (timer start, cold boot, speed change).
    void rebase_frame_timer();
    /// End-of-tick: point the repeating timer at the interval the
    /// sequencer computed from the advanced deadline.
    void reschedule_frame_timer(int interval);
    /// Emit the "frame pacing" info line — only when the period changed.
    void log_frame_pacing(int64_t period_us);

    Emulator emulator_;

    // GH #276 B4 — declared AFTER emulator_ so it is destroyed FIRST: its
    // destructor retires what it published into the emulator's DebugState.
    std::unique_ptr<jnext::dbg::Debugger> debugger_;
    MagicPrintfOutput magic_printf_;   // GH #652: the magic script port's printf sink (opened once)
    // GH #276 B5 — the JNEXT_HOST_PROBE regression fixture (platform/host_probe.h):
    // null unless the variable is set. Declared AFTER debugger_ so it is
    // destroyed FIRST — it detaches its client and removes its service.
    std::unique_ptr<HostProbe> host_probe_;
    // GH #12 (WP-5) — the debugger protocol servers (DZRP today) on this loop's
    // pump, and the last pump's hint (it alone reports `remote_attached`).
    // Declared AFTER debugger_ so it is destroyed FIRST: each server
    // unregisters from the Debugger it was started on (platform/debug_servers.h).
    DebugServers              debug_servers_;
    jnext::dbg::ServiceHint   pump_hint_;
    // GH #26 WP4 — `--script` / `--script-key` / `--map` (script/script_host.h).
    // Declared AFTER debugger_ so it is destroyed FIRST: its engine and its
    // listener detach from the Debugger they were started on.
    jnext::script::ScriptHost script_host_;
    StartupStop               startup_stop_;   // GH #548: --debugger / --break-at (after debugger_)

    // QApplication holds a reference to argc (and may write through it), so the
    // storage must outlive it — init()'s own parameters do not.
    int    qt_argc_ = 0;
    char** qt_argv_ = nullptr;

    // Ownership managed manually to control init/shutdown order.
    QApplication* qapp_        = nullptr;
    MainWindow*   main_window_ = nullptr;
    QTimer*       frame_timer_ = nullptr;
    /// When run() entered the event loop: a desktop open (gui/desktop_open.h)
    /// inside desktop_open::kLaunchWindowMs of it is the launch. Unset = not yet.
    std::optional<std::chrono::steady_clock::time_point> loop_started_;
    /// GH #155 — frame-timer wiring counters for the `ticks:` debug line
    /// (drained with it): arms made at the end of a tick, and re-anchors the
    /// post-tick check had to make because a tick ended with the timer
    /// unarmed. frame-loop-wiring-func pins re-armed == ticks, rescued == 0.
    uint64_t      tick_rearms_ = 0;
    uint64_t      rescue_rearms_ = 0;
    QTimer*       status_timer_ = nullptr;
    std::unique_ptr<SdlAudio> audio_;

    // Task 79 — SDL gamepad host (autodetected pads → Joy 1 / Joy 2) plus the
    // per-connector cursor-key routing. Created in init() once the emulator is
    // bound; SDL controller events are polled in on_frame_tick().
    std::unique_ptr<GamepadHost> gamepad_host_;

    // Pending --inject state
    std::string inject_file_;
    uint16_t    inject_org_ = 0;
    uint16_t    inject_pc_  = 0;
    int         inject_countdown_ = -1;

    // Pending --load state
    std::string load_file_;
    int         load_countdown_ = -1;
    bool        source_map_watch_ = false;   // --source-map attached pending (a tape): GH #344

    // Pending --delayed-screenshot state
    std::string screenshot_file_;
    cli::Delay  screenshot_countdown_;  // frames or emulated seconds; unarmed = none pending
    uint8_t     screenshot_layers_ = Renderer::LAYER_ALL;
    // Set once we have warned that the capture is being held back because no
    // frame is rendering (debugger paused). Keeps the warning off every tick.
    bool        screenshot_deferred_warned_ = false;
    bool        quit_signal_handled_ = false;   // GH #364: act on SIGINT/SIGTERM once
    // GH #276 B4 (O2) — the capture has been handed to the backend; and a
    // queue the backend refused (reported as a failed write).
    bool        screenshot_queued_  = false;
    bool        screenshot_refused_ = false;

    // Process exit status. Non-zero when a requested screenshot was never
    // taken (see shutdown()); main.cpp returns it.
    int         exit_code_ = 0;
    RunEnd      run_end_;   // GH #622: what ended the run, for the missed-capture error

    // Pending --delayed-automatic-exit state
    cli::Delay  exit_countdown_;  // frames or emulated seconds; unarmed = none pending

    // Emulator config
    EmulatorConfig config_;
    bool           config_set_ = false;
    std::string    rzx_play_file_;
    std::string    rzx_record_file_;
    bool           rzx_record_started_ = false;

    // FPS tracking — EMULATED frames (run_frame() calls) per status window.
    int frame_count_ = 0;

    // Task 91 — the frame tick itself: its step order, and every piece of
    // state that must survive from one tick to the next (deadline schedule,
    // audio-pacer band, tick-stats and present-cadence accumulators, the
    // last-tick and last-render timestamps). Owning them in one tested object
    // is the point: each was independently a "fresh instance per tick"
    // waiting to happen, and one of them WAS exactly that in v0.98.47.
    // Diagnostics counters (present_cadence.h / tick_stats.h) are drained
    // through it by on_status_tick(); see src/platform/frame_sequencer.h.
    frame_sequencer::Sequencer seq_;
    uint64_t last_present_count_ = 0;  ///< EmulatorWidget::present_count() at last drain
    int64_t  last_status_ms_ = 0;      ///< steady_clock ms at last drain (real window)

    // Issue #120 — host key routing. Qt key callbacks and the frame timer share
    // one event loop, so a key event can only land BETWEEN two run_frame()
    // calls: a press and its release delivered in the same gap set the matrix
    // bit and clear it again with no frame in between, and the guest never sees
    // the key. The router holds such a release until a frame has looked.
    //
    // BOTH the policy and the DISPATCH live in platform/host_key_latch.h, and
    // both are unit-tested (host_key_latch_test, rows HKL-* and RT-*). QtApp
    // keeps only the three call sites — the key callback, the end-of-tick hook
    // in TickEffects::post_frames(), and attach() in wire_gamepad_and_sources()
    // — each a single forwarding statement. That split is deliberate: see the
    // Router preamble for the v0.98.47 wiring regression it exists to prevent.
    host_key_latch::Router<Keyboard, SDL_Scancode> key_router_;
    // GH #386 - a Quick Save / Quick Load the Router has let through (it waited
    // for the keys typed before it), serviced by post_frames(); and a count of
    // machine reconstructions, so that tick can tell a load cold-booted.
    std::optional<jnext::QuickAction> pending_quick_;
    unsigned cold_boots_ = 0;

    // Emulator speed multiplier (1.0 = real-time 50 Hz)
    double speed_multiplier_ = 1.0;

    // Last effective period handed to the scheduler; the "frame pacing" info
    // line is emitted only when this changes (refresh-rate or speed change,
    // never per tick).
    int64_t last_paced_period_us_ = -1;


    static constexpr int NATIVE_W = 640;
    static constexpr int NATIVE_H = 256;
    /// Vertical 2× — square-pixel display height (Phase 7 wires the pipeline).
    static constexpr int DISPLAY_H = NATIVE_H * 2;
};
