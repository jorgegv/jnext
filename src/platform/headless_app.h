#pragma once
#include <string>
#include <vector>
#include <cstdint>
#include <memory>
#include <optional>
#include "core/screenshot.h"
#include "core/emulator.h"
#include "core/emulator_config.h"
#include "debug/debugger.h"
#include "platform/cli_delay.h"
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

/// Headless application shell — no display, no audio, no input.
/// Runs the emulator as fast as possible for automated testing.
class HeadlessApp {
public:
    bool init(int argc, char* argv[]);
    void run();
    void shutdown();

    Emulator& emulator() { return emulator_; }

    /// GH #276 B4 — the process-lifetime debugger backend this loop owner hosts
    /// (§6.1 of the B4 plan): constructed by a successful init(), it lives across
    /// every cold boot and is pumped once per tick. Valid only after init()
    /// returned true.
    jnext::dbg::Debugger& debugger() { return *debugger_; }

    void set_config(const EmulatorConfig& cfg) { config_ = cfg; config_set_ = true; }

    void set_pending_inject(const std::string& file, uint16_t org,
                            uint16_t pc, int delay_frames);
    void set_pending_load(const std::string& file, int delay_frames);
    /// Schedule a screenshot after `delay_frames` frames. `layer_mask` is a
    /// Renderer::LayerMask bitmask (--delayed-screenshot-layers); it is armed
    /// on the renderer for exactly the captured frame and disarmed right
    /// after. Renderer::LAYER_ALL (the default) makes that a no-op.
    void set_delayed_screenshot(const std::string& file, int delay_frames,
                                uint8_t layer_mask);
    /// The same capture, due after `delay_seconds` EMULATED seconds (cli::Delay:
    /// each frame counts 1/50 or 1/60 s at the refresh it ran at).
    void set_delayed_screenshot_seconds(const std::string& file, int delay_seconds,
                                        uint8_t layer_mask);
    /// Exit after `delay_frames` frames — the hard bound: it always fires,
    /// even with a --delayed-screenshot / --delayed-snapshot still outstanding
    /// (which then errors and exits non-zero, see shutdown()). main() resolves
    /// --delayed-automatic-exit (seconds) and --delayed-automatic-exit-frames
    /// (frames, wins when both given) into one of the two setters.
    void set_delayed_exit(int delay_frames);
    /// The same bound in EMULATED seconds (cli::Delay, see set_delayed_screenshot_seconds).
    void set_delayed_exit_seconds(int delay_seconds);

    /// Benchmark mode (Task 27 T1): run exactly `frames` frames uncapped,
    /// then print ONE machine-parseable `BENCH ...` line plus a human
    /// summary line to stdout and exit. `workload` is a free-form label
    /// (the loaded file's basename, or "boot-<machine>") echoed in the
    /// BENCH line. Measurement-only: nothing in the emulation path changes.
    void set_benchmark(int frames, const std::string& workload);

    /// Schedule a snapshot save after `delay_frames` frames. Format is
    /// chosen by `file`'s extension (.szx / .nex / anything else -> .sna),
    /// same dispatch as MainWindow::on_save_snapshot(). Headless-only
    /// (Task 13b) — enables scripted save/reload round-trip testing
    /// without a GUI. Same "requested but never taken -> non-zero exit"
    /// contract as set_delayed_screenshot().
    void set_delayed_snapshot(const std::string& file, int delay_frames);

    /// Process exit status, valid after shutdown(). Non-zero when a requested
    /// --delayed-screenshot was never written (auto-exit fired first).
    int exit_code() const { return exit_code_; }
    void set_tape_realtime(bool realtime) { tape_realtime_ = realtime; }
    /// --rzx-play / --rzx-record. Acted on at the start of run(), so they may
    /// be called before or after init() (see emulator_start_rzx()).
    void set_rzx_play(const std::string& file) { rzx_play_file_ = file; }
    void set_rzx_record(const std::string& file) { rzx_record_file_ = file; }

    /// Schedule a keypress after a delay (for menu-driven tests in headless mode).
    /// `key` is a case-insensitive key name (Task 57 extended it beyond
    /// single chars so NextZXOS shell interactions can be scripted):
    ///   - a single character: '0'-'9', 'a'-'z', or the punctuation
    ///     '.' ',' ';' ':' (mapped to their SYMBOL SHIFT compound)
    ///   - a named key: "enter"/"return", "space", "up"/"down"/"left"/
    ///     "right" (cursors = CAPS SHIFT + 7/6/5/8, same table as the
    ///     PC-arrow compound map in src/input/keyboard.cpp)
    ///   - a compound "sym+<char>" or "caps+<char>" (e.g. "sym+m" = '.')
    /// Returns false (and schedules nothing) if the name is not
    /// recognised — the caller must fail loudly, never drop a key.
    /// delay_frames is in emulated frames. Repeatable: each call queues
    /// one independent keypress.
    bool set_delayed_keypress(const std::string& key, int delay_frames);

    /// Same as set_delayed_keypress, but in emulated seconds (cli::Delay):
    /// each frame counts 1/50 s or 1/60 s according to the refresh it ran at,
    /// so a guest that switches to 60 Hz is timed in its own seconds.
    /// Headless runs at max speed, so wallclock is irrelevant.
    bool set_delayed_keypress_seconds(const std::string& key, int delay_seconds);

    /// Schedule a hardware NMI BUTTON press after a delay, so an NMI
    /// handler can be exercised headlessly (GH #209). `button` is
    /// case-insensitive and names which button to press, spelled as the
    /// label on a real Next's case. Two of its three buttons raise an
    /// NMI, and they have separate enable gates, so there is no default:
    ///   - "nmi"   (aliases "mf", "m1")  : the NMI button   (Multiface, host F9)
    ///   - "drive" (alias  "divmmc")     : the DRIVE button (DivMMC,    host F10)
    /// RESET is the third button and is not an NMI source, so it is not
    /// a name here. Returns false (and schedules nothing) if the name is
    /// not recognised — including the empty string — because the caller
    /// must fail loudly rather than drop a press.
    ///
    /// The press goes through `Emulator::on_hotkey_f9_mf_nmi()` /
    /// `on_hotkey_f10_divmmc_nmi()`, the SAME seam the GUI and SDL
    /// front-ends use for F9/F10, so every NR 0x06 / NR 0x83 / CONMEM /
    /// config-mode gate and the whole arbitration chain are exercised
    /// exactly as on hardware. It is deliberately NOT a synthetic
    /// `request_nmi()` on the CPU, which would bypass all of that and
    /// prove nothing about the button path.
    ///
    /// One press = one strobe, which is what the hardware does, not a
    /// convenience: `hotkey_m1` / `hotkey_drive` are one-cycle edge
    /// pulses (zxnext.vhd:6348-6349), and the arbitration latch is
    /// guarded by `elsif nmi_activated = '0'` (zxnext.vhd:2106), so a
    /// button HELD across many frames still yields exactly ONE NMI
    /// until the in-flight one retires via RETN / automap-hold / the
    /// Multiface exit port sequence. A hold-for-N-frames press would
    /// therefore be indistinguishable from this one on the Next, while
    /// on real Multiface hardware a hold longer than ~1 s is not an NMI
    /// at all (emu_fnkeys.vhd:114-157 turns it into the M1+key combo).
    /// Repeatable: each call queues one independent press.
    bool set_delayed_nmi(const std::string& button, int delay_frames);

    /// Same as set_delayed_nmi, but in emulated seconds — identical treatment
    /// to set_delayed_keypress_seconds.
    bool set_delayed_nmi_seconds(const std::string& button, int delay_seconds);

    /// GH #93 — --delayed-sdcard-insert-frames: after N frames, insert the
    /// card `image` as File > Insert SD Card Image… does (requested, then
    /// performed after the tick's frame). A refused or failed change fails the
    /// run, as does a second insert due in the same tick.
    /// Repeatable: each call queues one independent change.
    void set_delayed_sdcard_insert(const std::string& image, int delay_frames, int slot = 0);

    /// GH #381 (owner Q1) - --delayed-pok-frames N FILE with --pok-trainers LIST:
    /// the request main() has read and checked (jnext::pok::make_cli_request),
    /// applied after `delay_frames` frames through the debugger backend, as a
    /// trainer applied in the Qt window is. A refusal fails the run, as does the
    /// automatic exit coming first. One per run: a second call replaces the first.
    void set_delayed_pok(jnext::pok::CliRequest request, int delay_frames);

    /// Which of the two NMI buttons a --delayed-nmi press targets.
    /// Public because the name→enum parser is a free function in the
    /// .cpp, alongside the keypress name parser.
    enum class NmiButtonName { Mf, DivMmc };

private:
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
#ifndef __EMSCRIPTEN__
    jnext::script::ScriptHost script_host_;
#endif
    StartupStop               startup_stop_;   // GH #548: --debugger / --break-at (after debugger_)

    /// The cold boot itself (reconstruct + init, platform/emulator_boot.h) and
    /// the loop's pending-work reset — what `LoopDriver::cold_boot` runs for a
    /// client's `reset(Hard)`, which brackets the boot with its own capture.
    void boot_machine(const std::string& load_file);
    /// A cold boot THIS loop owner decides on (a guest NR 0x02 hard reset, a
    /// NEX load request, the `loadnex:` test hook): `boot_machine()` between
    /// `on_cold_boot_begin()` and `on_cold_boot_done()` (CTL-12 rule 5).
    void guest_cold_boot(const std::string& load_file);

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
    cli::Delay  screenshot_countdown_;
    uint8_t     screenshot_layers_ = Renderer::LAYER_ALL;
    // GH #276 B4 (O2) — the capture has been handed to the backend (at the
    // count's zero); `rendered_frames()` then, to tell a tick that rendered it
    // from one that did not; and a queue the backend refused.
    bool        screenshot_queued_    = false;
    uint64_t    screenshot_queued_at_ = 0;
    bool        screenshot_refused_   = false;

    // Pending --delayed-automatic-exit state
    cli::Delay  exit_countdown_;

    // Pending --delayed-snapshot state
    std::string snapshot_file_;
    int         snapshot_countdown_ = -1;

    // --benchmark state (Task 27 T1). 0 = disabled.
    int         benchmark_frames_ = 0;
    std::string benchmark_workload_;
    /// Print the BENCH + human summary lines for a finished benchmark run.
    void print_benchmark_result(double wall_seconds);

    // Non-zero when a requested screenshot was never taken (see shutdown()).
    int         exit_code_ = 0;
    RunEnd      run_end_;   // GH #622: what ended the run, for the missed-capture error

    EmulatorConfig config_;
    bool           config_set_ = false;
    bool           running_ = false;
    bool           tape_realtime_ = false;
    std::string    rzx_play_file_;
    std::string    rzx_record_file_;
    bool           rzx_record_started_ = false;

    // Pending --delayed-keypress state. Key names are parsed to matrix
    // positions up-front (set_delayed_keypress rejects unknown names);
    // row2/col2 = -1 when there is no shift component.
    struct DelayedKey {
        std::string name;   // original key name (for logging)
        int row1, col1;     // primary matrix position
        int row2, col2;     // compound second position, or -1/-1
        cli::Delay countdown;
    };
    std::vector<DelayedKey> delayed_keys_;

    // Pending --delayed-nmi state (GH #209). Which of the two buttons
    // was named is resolved at schedule time (unknown names are
    // rejected there, never dropped at fire time).
    struct DelayedNmi {
        std::string   name;     // original button name (for logging)
        NmiButtonName button;
        cli::Delay    countdown;
    };
    std::vector<DelayedNmi> delayed_nmis_;

    // Pending --delayed-sdcard-insert-frames changes (GH #93).
    struct DelayedSdInsert {
        std::string image;
        int         countdown;  // in frames
        int         slot = 0;   // 0 = first card, 1 = second (GH #505)
    };
    std::vector<DelayedSdInsert> delayed_sd_inserts_;

    // Pending --delayed-pok-frames request (GH #381); empty when not given.
    std::optional<jnext::pok::CliJob> pok_job_;

    // In-memory framebuffer size (canonical 640×256 post-G104). Headless
    // never opens a window; these constants are declarative for symmetry
    // with sdl_app / qt_app and any future headless-rendering hooks. The
    // delayed-screenshot path emits a 640×512 PNG via vertical 2×
    // doubling inside save_screenshot_png.
    static constexpr int NATIVE_W = 640;
    static constexpr int NATIVE_H = 256;
    static constexpr int DISPLAY_H = NATIVE_H * 2;
};
