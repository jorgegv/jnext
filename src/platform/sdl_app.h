#pragma once
#include "platform/quick_snapshot_chord.h"
#include "platform/cli_delay.h"
#include "platform/pointer_capture.h"
#include "platform/frame_deadline.h"
#include <SDL3/SDL.h>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include "sdl_display.h"
#include "sdl_input.h"
#include "sdl_audio.h"
#include "core/screenshot.h"
#include "host_key_latch.h"
#include "core/emulator.h"
#include "debug/debugger.h"
#include "platform/host_probe.h"
#include "platform/magic_printf.h"
#include "platform/debug_servers.h"
#include "platform/startup_stop.h"
#include "platform/run_end.h"
#include "platform/pok_trainers.h"
#ifndef __EMSCRIPTEN__
#include "script/script_host.h"
#endif
#include "video/renderer.h"
#include "input/gamepad_host.h"
#include "input/mouse_dispatcher.h"

class SdlApp {
public:
    bool init(int argc, char* argv[]);
    void run();

    /// One iteration of the frame loop: what run() used to hold inline. It
    /// never sleeps; `sleep_ms` is always written and receives the pacing
    /// sleep this iteration asks for before the next one (0 = none: fastload,
    /// a Video catch-up, a cold-boot or exit iteration, or no time left).
    /// Returns false when the loop must end (a quit signal, a window close,
    /// an automatic or script exit). run() is: while (tick(ms)) sleep ms; and
    /// the last sleep too.
    bool tick(uint32_t& sleep_ms);
    void shutdown();

    Emulator& emulator() { return emulator_; }
    SdlDisplay& display() { return display_; }

#ifdef __EMSCRIPTEN__
    /// The browser ended the pointer lock itself (Escape): follow it.
    void release_mouse_capture() { set_mouse_captured(false); }
#endif

    /// Set emulator config before calling init().
    void set_config(const EmulatorConfig& cfg) { config_ = cfg; config_set_ = true; }

    /// Issue #35 — what a host that cannot emulate in real time sacrifices.
    /// Mirrors QtApp::set_when_slow_prefer; this frontend has no Preferences
    /// dialog, so the CLI is the only way in.
    void set_when_slow_prefer(audio_pacing::WhenSlowPrefer prefer) {
        when_slow_prefer_ = prefer;
    }

    /// GH #365 — how a captured mouse is released (--mouse-release). This
    /// frontend has no Preferences dialog, so the CLI is the only way in.
    void set_mouse_release_method(pointer_capture::ReleaseMethod m) {
        release_filter_.set_method(m);
    }

    /// Task 70 — power-on cold boot: reconstruct the emulator in place and
    /// re-run the proven startup init() path (F1 / a program's NR 0x02 hard
    /// reset). `load_file` empty = clean boot. GH #276 B4 — a boot THIS loop
    /// owner decides on, so it is bracketed by the hosted backend's
    /// `on_cold_boot_begin()` / `on_cold_boot_done()` (CTL-12 rule 5).
    void cold_boot(const std::string& load_file = std::string());

    /// GH #276 B4 — the process-lifetime debugger backend this loop owner hosts
    /// (built by a successful init(), kept across every cold boot, pumped once
    /// per tick). Valid only after init() returned true.
    jnext::dbg::Debugger& debugger() { return *debugger_; }

    /// GH #545: the protocol servers this loop owner hosts; the page reaches its debug
    /// channels (`DebugServers::channel`) through it.
    DebugServers& debug_servers() { return debug_servers_; }

    /// Schedule a binary injection after `delay_frames` frames.
    void set_pending_inject(const std::string& file, uint16_t org,
                            uint16_t pc, int delay_frames);

    /// Schedule a file load (e.g. .nex) after `delay_frames` frames.
    void set_pending_load(const std::string& file, int delay_frames);

    /// GH #465 - the file of a load still waiting to be applied, or "" when none is.
    std::string pending_load_file() const { return load_countdown_ >= 0 ? load_file_ : std::string(); }

    /// GH #465 - called from tick() right after a pending load was applied, for both
    /// outcomes: (file, true) when the program is in the machine, (file, false) when
    /// the load failed. The browser page's controller uses it to say "ready".
    void set_on_load_applied(std::function<void(const std::string&, bool)> cb) {
        on_load_applied_ = std::move(cb);
    }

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

    /// GH #381 (owner Q1) - --delayed-pok-frames N FILE with --pok-trainers LIST:
    /// the request main() has read and checked (jnext::pok::make_cli_request),
    /// applied after `delay_frames` frames through the debugger backend. This
    /// frontend has no menus, so this is how it takes a POK file. A refusal fails
    /// the run, as does the automatic exit coming first.
    void set_delayed_pok(jnext::pok::CliRequest request, int delay_frames);

    /// Process exit status, valid after shutdown(). Non-zero when a requested
    /// --delayed-screenshot was never written.
    int exit_code() const { return exit_code_; }

    /// --tape-realtime: load .tap/.tzx in real time (EAR edges) instead of
    /// through the ROM trap. Used by every load the frontend applies — the
    /// command-line one and a cold boot's (GH #138: this was an empty stub).
    void set_tape_realtime(bool realtime) { tape_realtime_ = realtime; }

    /// --speed PERCENT: run the machine at PERCENT% of real time (GH #138:
    /// this frontend used to ignore it). Clamped to the same 10%..1000% range
    /// as QtApp::set_speed_multiplier(). Away from 100% the loop paces on the
    /// wall clock at the scaled frame period, as QtApp does — the emulated
    /// sample rate no longer matches the sound card's, so no audio pacing can
    /// hold — and above 100% it presents at most every RENDER_INTERVAL_MS, so
    /// a vsynced present cannot cap the speed at the display's refresh.
    void set_speed_percent(int percent);
    double speed_multiplier() const { return speed_multiplier_; }
    /// Test seam for the pacing (GH #468): the clock the frame deadline reads, in microseconds, and the sleep run()
    /// performs. Defaults: SDL_GetTicksNS() / 1000 and SDL_Delay(). tick() only READS the clock and never sleeps, so a
    /// suite that drives both sees the pacing grid without depending on how fast the host runs a tick.
    /// GH #499: frames uploaded and presented to the display since start (a throttled tick presents none).
    uint64_t uploads_for_test() const { return uploads_total_; }
    /// GH #544: the generation of the last uploaded frame (fast_boot::HIDDEN_GENERATION while the screen is hidden).
    uint64_t last_upload_generation_for_test() const { return last_uploaded_gen_; }
    /// GH #544: the pixels of the last uploaded frame (a black frame while the screen is hidden).
    const uint32_t* last_upload_pixels_for_test() const { return last_uploaded_pixels_; }
    void set_pacing_time_for_test(std::function<int64_t()> now_us, std::function<void(uint32_t)> sleep_ms) {
        pacing_now_us_ = std::move(now_us);
        pacing_sleep_ms_ = std::move(sleep_ms);
    }
    /// The frame period the loop paces on, in microseconds and NOT rounded to whole
    /// milliseconds: the machine's video period scaled by --speed (the sleep in tick()
    /// rounds the same quantity to whole ms). The browser frame loop advances its grid by it.
    int64_t effective_frame_period_us() const {
        return static_cast<int64_t>(1000.0 * emulator_.frame_period_ms() / speed_multiplier_ + 0.5);
    }
#ifdef __EMSCRIPTEN__
    /// Browser bench diagnostics: the device-boundary fill window since the last call.
    audio_fill::StatsWindow take_audio_fill_stats() { return audio_.take_fill_stats(); }
#endif
    /// --rzx-play / --rzx-record. Acted on at the start of run(), so they may
    /// be called before or after init() (see emulator_start_rzx()).
    void set_rzx_play(const std::string& file) { rzx_play_file_ = file; }
    void set_rzx_record(const std::string& file) { rzx_record_file_ = file; }

private:
    SdlDisplay display_;
    SdlInput   input_;
    SdlAudio   audio_;
    // Smoothed-band state for the audio pacer (Task 63) — one per audio
    // device, owned here per the audio_pacing.h contract (never a global).
    audio_pacing::BandState pacing_band_;
    // Issue #35 — degradation policy. Default = the pre-option behaviour.
    audio_pacing::WhenSlowPrefer when_slow_prefer_ =
        audio_pacing::WhenSlowPrefer::Audio;
    Emulator   emulator_;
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
#ifndef __EMSCRIPTEN__
    jnext::script::ScriptHost script_host_;
#endif
    StartupStop               startup_stop_;   // GH #548: --debugger / --break-at (after debugger_)
    /// The cold boot itself — what `LoopDriver::cold_boot` runs for a client's
    /// `reset(Hard)`, which brackets it with its own capture. cold_boot() is
    /// this plus the begin/done pair.
    void boot_machine(const std::string& load_file);
    bool       running_ = false;

    /// GH #321 — Alt+Shift+F5 / Alt+Shift+F9. Save runs from the key callback (between
    /// frames); Load is serviced in tick() beside the NEX load request.
    void quick_save();
    bool quick_load();   // true when it cold-booted
    bool quick_save_requested_ = false;
    bool quick_load_requested_ = false;
    /// GH #386 - the tick's service of a request the key Router let through:
    /// runs it, then lifts the Router's barrier once. True when it cold-booted.
    bool service_quick_requests();
    jnext::QuickChordTracker quick_chords_;

    // Kempston mouse host adapter — wires SDL_MOUSE* events into the
    // emulator's KempstonMouse. Created in init() once emulator_ is
    // bound. unique_ptr so we can defer construction until then.
    std::unique_ptr<MouseDispatcher> mouse_dispatcher_;

    /// Pointer capture (issue #37). A Kempston mouse is a RELATIVE device, so
    /// the host pointer must be confined or it hits the window edge and the
    /// guest pointer stops dead. SDL's relative mode does the hiding,
    /// confining and unbounded xrel/yrel for us — the Qt frontend has to
    /// hand-roll the equivalent. Same semantics as there: click the window to
    /// capture, the configured release gesture (GH #365; Ctrl+Alt by default)
    /// to release. Uncaptured, no mouse event is forwarded.
    bool mouse_captured_ = false;
    pointer_capture::ReleaseFilter release_filter_;
    void set_mouse_captured(bool on);

    // Joystick / gamepad host adapter — wires SDL_EVENT_GAMEPAD_* events into
    // the emulator's Joystick and owns the SDL_Gamepad lifecycle for
    // the two Next pad headers. Created in init() once emulator_ is bound.
    // Closes G42 (JOY-WIRE-02/03/04); Task 79 moved the controller
    // open/close/route logic into the shared GamepadHost.
    std::unique_ptr<GamepadHost> gamepad_host_;

    /// Issue #122 — host key events go through the issue-#120 minimum-hold
    /// latch instead of straight into the matrix. SDL_PollEvent() and the frame
    /// loop are the SAME loop iteration (tick()), so a key event can only land
    /// BETWEEN two run_frame() calls — the identical sampling window that made
    /// the Qt frontend drop keystrokes, and for the identical reason.
    ///
    /// BOTH the policy and the DISPATCH live in platform/host_key_latch.h, and
    /// both are unit-tested (host_key_latch_test, rows HKL-* and RT-*). SdlApp
    /// supplies only the three call sites: on_host_key() in the input_.on_key
    /// callback, on_tick_end() after the frame loop in tick(), and attach() in
    /// init() plus cold_boot()'s rewire_host hook.
    host_key_latch::Router<Keyboard, SDL_Scancode> key_router_;

    // Pending --inject state
    std::string inject_file_;
    uint16_t    inject_org_ = 0;
    uint16_t    inject_pc_  = 0;
    int         inject_countdown_ = -1;  // -1 = no pending inject

    // Pending --load state
    std::string load_file_;
    int         load_countdown_ = -1;    // -1 = no pending load
    std::function<void(const std::string&, bool)> on_load_applied_;   // see set_on_load_applied()
    bool        source_map_watch_ = false;   // --source-map attached pending (a tape): GH #344

    // Pending --delayed-pok-frames request (GH #381); empty when not given.
    std::optional<jnext::pok::CliJob> pok_job_;

    // Pending --delayed-screenshot state
    std::string screenshot_file_;
    cli::Delay  screenshot_countdown_;  // frames or emulated seconds; unarmed = none pending
    // GH #276 B4 (O2) — the capture has been handed to the backend; and a
    // queue the backend refused (reported as a failed write).
    bool        screenshot_queued_  = false;
    bool        screenshot_refused_ = false;
    uint8_t     screenshot_layers_ = Renderer::LAYER_ALL;

    // Non-zero when a requested screenshot was never taken (see shutdown()).
    int         exit_code_ = 0;
    RunEnd      run_end_;   // GH #622: what ended the run, for the missed-capture error

    // Pending --delayed-automatic-exit state
    cli::Delay  exit_countdown_;  // frames or emulated seconds; unarmed = none pending

    // Last frame-pacing period logged (ms); logs only on a 50/60 Hz change.
    uint32_t    last_frame_ms_ = 0;
    // The exact, fractional frame deadline (GH #9 / #468): the sleep to the next tick is whole ms, the grid is not.
    frame_deadline::Scheduler frame_sched_;
    bool        frame_sched_anchored_ = false;
    std::function<int64_t()>        pacing_now_us_;     // empty: the SDL clock
    std::function<void(uint32_t)>   pacing_sleep_ms_;   // empty: SDL_Delay
    int64_t pacing_now_us() const;
    void    pacing_sleep(uint32_t ms) const;

    // --tape-realtime (see set_tape_realtime()).
    bool        tape_realtime_ = false;

    // --speed (see set_speed_percent()); 1.0 = real time.
    double      speed_multiplier_ = 1.0;
    // pacing_now_us() / 1000 of the last present, for the present throttle
    // (above 100%, and during a fast load or the fast boot).
    uint64_t    last_present_ms_ = 0;
    /// GH #428 — framebuffer generation last uploaded to the display
    /// (render_policy::NOTHING_UPLOADED until the first present), and the
    /// once-per-second present instrument ("sdl present: ticks=N uploads=K").
    uint64_t    last_uploaded_gen_ = ~uint64_t{0};
    const uint32_t* last_uploaded_pixels_ = nullptr;   // GH #544: test seam only
    uint64_t    present_ticks_ = 0, present_uploads_ = 0, present_window_start_ms_ = 0;
    uint64_t    uploads_total_ = 0;   // GH #499: present_uploads_ never reset, for the throttle's rows

    // Pending --rzx-play / --rzx-record, started at the top of run().
    std::string rzx_play_file_;
    std::string rzx_record_file_;
    bool        rzx_record_started_ = false;

    // Emulator config (set via set_config() before init())
    EmulatorConfig config_;
    bool           config_set_ = false;

    static constexpr int NATIVE_W = 640;
    static constexpr int NATIVE_H = 256;
    /// Vertical 2× — square-pixel display height (Phase 7 wires the pipeline).
    static constexpr int DISPLAY_H = NATIVE_H * 2;
    // Frame pacing follows the emulated video refresh via
    // Emulator::frame_period_ms() (~20 ms at 50 Hz, ~17 ms at 60 Hz — issue #9).
};
