#pragma once

namespace jnext { namespace save { class StateDesc; } }
namespace jnext { namespace zip { class Reader; } namespace jns { struct Manifest; struct Verdict; class SnapshotWriter; } }

#include <cstdint>
#include <array>
#include <cstdio>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "audio/audio_mute.h"
#include "core/clock.h"
#include "core/emulator_config.h"
#include "core/esxdos_hostfs.h"
#include "core/jns_snapshot.h"
#include "core/magic_script.h"
#include "core/extended_nex_host.h"
#include "core/scheduler.h"
#include "cpu/z80_cpu.h"
#include "cpu/im2.h"
#include "memory/ram.h"
#include "memory/rom.h"
#include "memory/mmu.h"
#include "memory/contention.h"
#include "port/port_dispatch.h"
#include "port/nextreg.h"
#include "video/renderer.h"
#include "video/palette.h"
#include "video/timing.h"
#include "video/full_border.h"
#include "video/layer2.h"
#include "video/sprites.h"
#include "video/tilemap.h"
#include "peripheral/copper.h"
#include "peripheral/ctc.h"
#include "peripheral/dma.h"
#include "peripheral/spi.h"
#include "peripheral/i2c.h"
#include "peripheral/uart.h"
#include "peripheral/divmmc.h"
#include "peripheral/multiface.h"
#include "peripheral/nmi_source.h"
#include "peripheral/sd_card.h"
#include "input/keyboard.h"
#include "input/joystick.h"
#include "input/joy_source.h"
#include "input/mouse.h"
#include "input/md6_connector_x2.h"
#include "input/membrane_stick.h"
#include "input/iomode.h"
#include "input/emu_fnkeys.h"
#include "input/phantom_typist.h"
#include "debug/trace.h"
#include "debug/call_stack.h"
#include "audio/beeper.h"
#include "audio/turbosound.h"
#include "audio/dac.h"
#include "audio/i2s.h"
#include "audio/mixer.h"
#include "debug/debug_state.h"
#include "debug/events.h"
#include "debug/audio_tap.h"
#include "core/tap_loader.h"
#include "core/tap_saver.h"
#include "core/tape_recorder.h"
#include "core/tape_poll_detector.h"
#include "core/tape_trap.h"
#include "core/tzx_loader.h"
#include "core/sna_loader.h"
#include "core/szx_loader.h"
#include "core/z80_loader.h"
#include "core/wav_loader.h"
#include "core/video_recorder.h"
#include "core/rzx_player.h"
#include "core/rzx_recorder.h"
#include "debug/rewind_buffer.h"
#include "profiler/profiler.h"

// GH #25 — the emulated ESP-01 is held by pointer and forward-declared on
// purpose. `emulator.h` is included by most of the tree; the ESP module's
// headers pull in <thread>, <condition_variable> and the socket seam, and none
// of that belongs in every translation unit for a peripheral that is off by
// default. `~Emulator()` is defined out of line, which is what lets these stay
// incomplete here.
namespace esp {
class EspTransport;
class EspListener;
class EspResolver;
class EspPinger;
class EspSntpClient;
class ThreadedEsp;
}  // namespace esp
class EspUartAdapter;
class EspConnectionLog;
class JoyUartSource;   // GH #251 — peripheral/joy_uart_source.h
class JoyUartLink;     // GH #252 — peripheral/joy_uart_link.h
class PiUartDevice;    // peripheral/pi_uart_device.h
class Plus3Floppy;     // GH #657 - peripheral/plus3_floppy.h

/// Top-level machine class.
///
/// Owns the Clock, Scheduler, and all core subsystems.
/// The host loop calls run_frame() once per display frame.
///
/// Subsystem stubs will be filled in by later phases:
///   Phase 1 — CPU (Z80N), MMU, ROM loading, keyboard
///   Phase 2 — ULA video, contention model, frame interrupt
///   Phase 3 — Layer 2, sprites, tilemap, copper
///   Phase 4 — Audio (AY × 3, DAC, beeper)
///   Phase 5 — DivMMC, CTC, UART, DMA, full NextREG file
class Emulator {
public:
    struct EsxdosStubState {
        std::string filename;
        std::vector<uint8_t> file;
    };

    Emulator();
    ~Emulator();

    /// Finish every output file the run still holds open or unwritten: a TZX / WAV tape save
    /// (its last block, the WAV header), the compositor trace, the CPU profile. Idempotent. The
    /// destructor runs it; a browser page, whose loop never destroys the emulator (the app is
    /// released at the end of main), calls it from its finish. GH #553.
    void finish_outputs();

    // Non-copyable, non-movable (owns large state).
    Emulator(const Emulator&)            = delete;
    Emulator& operator=(const Emulator&) = delete;

    /// Initialize all subsystems from config.
    /// Returns true on success, false if a required resource is missing
    /// (e.g. ROM file not found).
    ///
    /// `preserve_memory` — when true, SKIP ram_.reset() / rom_.reset() /
    /// ROM-from-disk loading / boot-ROM reload / SRAM-from-rom seeding.
    /// Used by soft_reset() to keep tbblue-loaded NextZXOS content in SRAM
    /// across a RESET_SOFT (VHDL: SRAM is not in the reset domain).
    ///
    /// GH #239 — this is an IN-PLACE (re)initialisation, NOT the machine's
    /// hard reset. A hard reset (F1, Machine > Power Reset, a guest's NR 0x02
    /// bit 1) reloads the FPGA (zxnext_top_issue2.vhd `zxn_reset_hard` ->
    /// flashboot), which jnext models as a power-on COLD BOOT:
    /// platform/emulator_boot.h::emulator_cold_boot() reconstructs the
    /// Emulator in place and only then calls init(). Members init() does not
    /// touch keep their values across an in-place init() but not across a
    /// cold boot, so a test that wants "a hard reset" must use
    /// emulator_cold_boot(), and one that wants the `reset` flip-flop domain
    /// must use soft_reset().
    ///
    /// The in-place callers are: startup (once, on a freshly constructed
    /// Emulator), emulator_cold_boot() (same), soft_reset() (with
    /// preserve_memory=true), and the snapshot/NEX loaders (load_nex,
    /// load_sna, load_szx, load_z80), which must re-initialise a possibly
    /// RUNNING machine before applying the file and cannot cold-boot
    /// themselves: reconstructing `*this` from inside a member function
    /// would also drop the host wiring the frontend re-installs only after
    /// its own cold boot (see ColdBootHooks::rewire_host). So a loaded file
    /// starts from init()'s state, not a cold boot's: RAM and the reset
    /// flip-flops are fresh, but what survives a reset in NextReg::reset()
    /// (NR 0x80's low nibble, NR 0x82-0x89 per their reset_type bits, the
    /// initial-only NR fields) is carried over from the running machine.
    bool init(const EmulatorConfig& cfg, bool preserve_memory = false);

    /// Advance emulation by exactly one video frame.
    ///
    /// Internally:
    ///   - Runs the CPU for MASTER_CYCLES_PER_FRAME master cycles.
    ///   - Between scheduler events the CPU executes instructions.
    ///   - At each scanline boundary: renders the scanline, accumulates
    ///     audio samples, checks interrupts.
    void run_frame();

    /// GH #27 S6 (design §10.2 P7, §15.2) — bring the machine to the next
    /// frame boundary so a snapshot can be written from it.
    ///
    /// `save_state` documents that snapshots "are only ever taken at a frame
    /// boundary (`begin_new_frame()`), so a restored machine has no frame in
    /// flight". The queue is empty exactly there and nowhere else — but the
    /// DEBUGGER breaks MID-frame, and that is precisely when a developer
    /// reaches for File ▸ Save Snapshot. The owner's rule (2026-09-23) is one
    /// sentence: ALWAYS ADVANCE, NEVER REFUSE. A save that always works beats
    /// one that is sometimes unavailable, and the cost — the machine ends up
    /// to one frame past where the user paused — is documented rather than
    /// hidden.
    ///
    /// WHAT MAKES IT SAFE: it completes the in-flight frame through the
    /// ORDINARY `run_frame()` path, which re-enters the loop without
    /// re-running `begin_new_frame()` (the `if (!frame_in_progress_)` guard).
    /// Re-running frame start mid-frame is the Task 40 defect: it clears the
    /// per-scanline change logs, and beast.nex's Copper palette gradient
    /// vanished into a flat sky. A save that quietly wiped a frame's raster
    /// history would be worse than one that refused, so a row pins it.
    ///
    /// Breakpoints and step modes are suspended for the duration: a save is
    /// not a debugging action, and a breakpoint in the remainder of the frame
    /// would leave the machine mid-frame again, which is the state this
    /// exists to leave.
    ///
    /// @return true if a frame was in flight and has been completed.
    bool advance_to_frame_boundary();

    /// True while a frame is half-executed — i.e. the machine is NOT at a
    /// point a snapshot may be taken from (design §10.2 P7).
    bool frame_in_progress() const { return frame_in_progress_; }

    /// GH #278 — true while the machine sits on a frame start restored from the
    /// rewind ring, until that frame begins again.
    ///
    /// A ring snapshot is taken inside begin_new_frame(), after the frame counter
    /// has counted the frame beginning, so a restored machine already holds
    /// frame_num() = K+1 for the frame K it is about to (re)begin. The re-run of
    /// begin_new_frame() therefore must not count K a second time — it used to,
    /// so a step_back inside frame K left the counter at K+2 and the re-run frame
    /// after rewind_to_frame(K) was tagged K+1. It also tells a debugger which of
    /// the two frames a boundary belongs to: an ordinary boundary follows the
    /// frame just run, this one precedes the frame it restored (the rewind UI's
    /// Frame Back and "Rewound" line, and the backend's run_to_frame()).
    ///
    /// Host-side provenance, like replay_mode_: never serialised. Set by
    /// rewind_to_cycle() / rewind_to_frame() on a successful restore; cleared by
    /// begin_new_frame(), by any other load_state(), and by a hard reset.
    bool at_restored_frame_start() const { return restored_frame_start_; }

    /// GH #276 B4 — true inside `end_of_frame()`'s closing window: from the
    /// `Frame` event's drain to the end of the auto-type tick that follows it.
    /// `frame_in_progress()` is already false there, but the frame's last work
    /// has not run, so the debugger backend does not treat it as a frame
    /// boundary a snapshot may be taken at. Only a `Frame` handler (or anything
    /// it calls) can observe it true.
    bool frame_edge_open() const { return frame_edge_open_; }

    /// GH #276 B4 — how many frames `end_of_frame()` has RENDERED into the
    /// framebuffer since this `Emulator` was constructed (a frame whose render
    /// was skipped, or replayed under rewind, does not count). Host-side: not
    /// in a snapshot, so a restore does not move it; a reconstruct restarts it.
    /// The debugger backend's CAP-01 capture waits for it to move.
    uint64_t rendered_frames() const { return rendered_frames_; }

    /// Perform a soft reset (tbblue RESET_SOFT / NR 0x02 bit 0).
    /// Resets flip-flops (CPU, MMU, peripherals, NextReg) but preserves
    /// RAM contents (including the Next ROM-in-SRAM window), ROM buffer,
    /// boot-ROM overlay state, and other non-FF state. Matches VHDL
    /// zxnext_top_issue5.vhd:836-880 (soft reset domain subset).
    void soft_reset();

    /// Task 70 — a HARD reset (physical reset button / F1 / NR 0x02 bit 1) is
    /// modelled by the host frontend as a power-on cold boot: it reconstructs
    /// the emulator and re-runs init() (the proven startup path). That cannot
    /// happen from inside run_frame() (a program's own NR 0x02 write), so the
    /// emulator only RECORDS the request here; the frontend polls
    /// take_hard_reset_request() after each run_frame() and performs the cold
    /// boot. Soft reset (bit 0) is unaffected — the NextZXOS boot uses it.
    void request_hard_reset() { hard_reset_requested_ = true; }
    bool take_hard_reset_request() {
        bool r = hard_reset_requested_;
        hard_reset_requested_ = false;
        return r;
    }

    /// GH #644: the magic script port's `exit [N]`. Latched (first wins) and
    /// consumed once by the frontend after run_frame(), like the hard reset.
    std::optional<int> take_guest_exit_request() {
        auto r = guest_exit_request_;
        guest_exit_request_.reset();
        return r;
    }
    /// An invalid line was written to the magic script port (consume-once).
    bool take_magic_script_failure() {
        bool r = magic_script_failed_;
        magic_script_failed_ = false;
        return r;
    }

    /// Consume a sibling-NEX request raised by the esxDOS callback.
    std::string take_nex_load_request();

    // ── Live SD-card change (GH #93) ──────────────────────────────────────
    //
    // File > Insert SD Card Image… / Eject SD Card and the headless
    // --delayed-sdcard-insert-frames. Raised by the host, recorded here and
    // performed by the frontend at the end of its tick, as a hard reset is.
    //
    // There is no card-detect line on the Next (the SD port is five pins,
    // zxnext_top_issue2.vhd:60-64), so the guest is never told: NextZXOS's
    // REMOUNT asks the user to swap the card and press Y, and re-reads it.
    //
    // ROMs are NOT re-extracted: hardware loads them once at power-on, and a
    // card swap does not reload them there either. The next hard reset (or
    // program load, which re-inits the machine) reads them from the card in
    // config().sd_card_image, which an insert updates and an eject does not.

    /// The change to make. `image` empty means eject.
    /// `slot` 0 is the first card (spi_ss_sd0_n), 1 the second (GH #505).
    struct SdCardChange {
        std::string image;
        bool        read_only = false;
        int         slot = 0;
    };

    /// Why a card change would be refused right now, or empty when it would
    /// not: an RZX recording or playback (it replays one continuous run on one
    /// card), a directly loaded NEX holding its own file open (unmounting
    /// drops the read overlay that serves that file), and a --no-sdcard
    /// session (GH #540), which has no card to change (either slot).
    /// The read-overlay rule is card 0's: card 2 has no overlay.
    std::string sd_card_change_refusal(int slot = 0) const;

    /// A card image changed under a mounted card from OUTSIDE jnext (GH #558, SdCardDevice::outside_change): the
    /// kinds not yet reported for the mounts now in place, with the slot and image. Logged at error level; never
    /// acts on the card. Called about once a second by the frontends.
    struct CardFileEvent {
        int slot = 0;
        SdCardDevice::OutsideChange kind = SdCardDevice::OutsideChange::None;
        std::string image;
        bool writes_file = false;   // the slot has an SD-writes file bound (the message differs)
    };
    std::vector<CardFileEvent> check_card_files();

    /// Why `change` would put one image in both slots ("" = it would not): an
    /// insert of the file the OTHER slot has mounted. Two devices writing one
    /// FAT is the phantom-card hazard again, whichever route (File > Insert,
    /// --delayed-sdcard*-insert-frames, a Preferences path) asks for it.
    std::string sd_card_cross_slot_refusal(const SdCardChange& change) const;

    /// GH #540 - --no-sdcard: the error logged the first time the program
    /// executed ROM code ("executed ROM code at $0038 (IM 1); --no-sdcard has
    /// no ROM"), handed over once so a frontend can show it too. Empty when
    /// there is none, or it was already taken.
    std::string take_rom_fetch_report();

    /// Record a change for the frontend to perform at the end of its tick (after
    /// its frames, or at the paused instruction boundary when the debugger
    /// holds the machine — where a hard reset is performed too). Returns the
    /// refusal (and records nothing) or empty. A second request while one is
    /// still pending is refused.
    std::string request_sd_card_change(SdCardChange change);
    std::optional<SdCardChange> take_sd_card_change_request();

    /// Re-queue a change that was still pending when the machine was rebuilt
    /// (emulator_cold_boot()), saying so: it is made after the reset instead
    /// of being destroyed with the old machine.
    void carry_sd_card_change(SdCardChange change);

    // ── The +3 floppy interface (GH #657) ───────────────────────────────
    /// The interface and its disks; nullptr unless it is attached to an issue 5 board.
    Plus3Floppy*       floppy()       { return floppy_.get(); }
    /// Preferences changes it on a running machine; nothing but the exit reads it.
    void set_floppy_save_on_exit(bool on) { config_.floppy_save_on_exit = on; }
    const Plus3Floppy* floppy() const { return floppy_.get(); }
    /// Put the DSK/EDSK `path` into drive `d` (0 = A). False with `why`; the drive keeps what it
    /// had. The rewind buffer is cleared: the disks are not part of a rewind.
    bool floppy_insert(int d, const std::string& path, bool read_only, std::string& why);
    void floppy_eject(int d);
    void floppy_set_write_protect(int d, bool on);
    bool floppy_save(int d, std::string& why);
    bool floppy_save_as(int d, const std::string& path, std::string& why);
    /// The file of the disk in drive `d` is there and no longer holds what was read from it (or
    /// last written to it): floppy_save() refuses it.
    bool floppy_file_changed(int d) const;
    /// Preferences detaches the interface: the next cold boot drops it. Without this call a cold
    /// boot keeps the interface of the running machine, however it was attached (a .jns included).
    void floppy_release();
    /// `--load x.dsk`: insert into drive A and, on the +3 personality, arm the typist that presses
    /// ENTER on the "Loader" menu entry. False (and logged) with no interface or a bad image.
    bool load_dsk(const std::string& path);
    /// The host cold boot carries the drives (with their disks) over to the rebuilt machine.
    std::unique_ptr<Plus3Floppy> take_floppy();
    void carry_floppy(std::unique_ptr<Plus3Floppy> floppy);

    /// Why `image` cannot be mounted as an SD card ("" = it can): not a regular
    /// file, unreadable, or a ZIP archive. The one check a live change and the
    /// startup `--sdcard2` share.
    static std::string sd_image_refusal(const std::string& image);

    /// Perform a change now. Re-checks the refusals; an image that is not a
    /// readable regular file is refused before the current card is touched. On success the config
    /// follows the card (an insert only), the warm-start recording is dropped
    /// and the rewind ring is emptied. Returns empty on success, else why
    /// (logged).
    std::string change_sd_card(const SdCardChange& change);

    /// Preserve the stub's in-memory file across a frontend cold boot.
    EsxdosStubState esxdos_stub_state() const;
    void restore_esxdos_stub_state(EsxdosStubState state);

    /// Discard everything kept for the card in its write journal (sectors and the
    /// stand-in's file) and the stand-in's in-memory file. False when no journal
    /// is bound to the card.
    bool forget_card_writes();

    /// Load a raw binary file into RAM at `org` and set PC to `pc`.
    /// Called after init() when --inject is used.  Returns true on success.
    bool inject_binary(const std::string& path, uint16_t org, uint16_t pc);

    /// Load a NEX file into the emulator.  Returns true on success.
    bool load_nex(const std::string& path);

    // ── Warm start (GH #234, the structural fix for GH #72) ───────────────
    //
    // `--load` arms neither the boot ROM nor anything downstream of it, so a
    // loaded program meets a machine init() assembled instead of one the
    // firmware produced, and every reset() default in every subsystem becomes
    // directly observable to it. The warm start replaces that machine with a
    // RECORDING of a real boot: boot natively once, serialise the whole state
    // through the same `Saveable` stream the rewind buffer uses, cache it
    // beside the SD image, restore it on later loads.
    //
    // This is the BEHAVIOUR of a `--load` of a .nex on a Next, not an option.
    // An emulator whose default is "run the program on a machine hardware
    // cannot produce" has the wrong default; the recorded state is what
    // `--load` should always meet. `--warm-start-regenerate` survives as the
    // lever for when the firmware or NextZXOS on the card changes.
    //
    // Next-only. `--machine 48k/128k/plus3` never run tbblue.fw either, but
    // they have no firmware to record, so there is nothing for this mechanism
    // to do there and it declines on `debug` — quietly, because nothing is
    // being refused. Every OTHER decline is an error the user can read.
    //
    // .nex-only, structurally: the single caller is load_nex(). A snapshot
    // replaces the whole machine, so a warm start has nothing to contribute
    // to one; a tape is loaded by a fast-load trap at a 48K-ROM address that
    // a NextZXOS-resident machine does not have paged in, so warm-starting a
    // tape would break loading rather than improve it.

    /// Obtain the warm-start state for this machine — from the cache when the
    /// identity matches, otherwise by BOOTING the firmware here and now (a
    /// few seconds of emulated time) and caching the result.
    ///
    /// Returns true when `warm_start_state()` holds a state that can be
    /// restored. A false return is never fatal: the caller falls back to the
    /// synthetic init(), which is what `--load` has always done.
    ///
    /// Non-destructive to THIS emulator: a recording runs on its own freshly
    /// constructed Emulator (see begin_warm_start_recording), because a cold boot
    /// has to start from power-on state and a re-init() of a machine that has
    /// already been init()ed once does not (GH #234 §10.2). All this does to
    /// `this` is measure its state-stream length.
    bool ensure_warm_start_state();

    /// Progress of a resumable warm-start preparation (see prepare_warm_start).
    struct WarmStartProgress {
        enum class Status { Ready, Recording, Unavailable };
        Status   status       = Status::Unavailable;
        bool     from_cache   = false;   ///< Ready because a cached recording was restored
        uint32_t frames_done  = 0;
        uint32_t frames_total = kWarmStartT4Units / kWarmStartUnitsPer50HzFrame;  ///< the recipe's length in 50 Hz frames
    };

    /// ensure_warm_start_state(), resumable: runs at most `max_frames` frames
    /// of a recording per call, so a frontend that must keep painting (the
    /// browser) can spread the boot over several ticks. `Recording` = call
    /// again; `Ready` / `Unavailable` = ensure's true / false. ensure_warm_start_state()
    /// is a loop over this, and completes a recording begun with smaller steps.
    WarmStartProgress prepare_warm_start(uint32_t max_frames);

    /// Forget the process-wide record of the last warm-start validation, as a
    /// new process would have it (tests only).
    static void reset_warm_start_memo_for_test();

    /// Install `rec` as the recording in progress, so prepare_warm_start() steps it
    /// (tests only: a recorder that never commits a machine type needs no firmware).
    void set_warm_start_recorder_for_test(std::unique_ptr<Emulator> rec) {
        warm_start_recorder_ = std::move(rec);
        warm_start_recorded_frames_ = 0;
        warm_start_recorded_units_ = 0;
    }

    /// The recorded state, empty until ensure_warm_start_state() succeeds.
    const std::vector<uint8_t>& warm_start_state() const { return warm_start_state_; }

    // ── Instant boot (GH #643) ───────────────────────────────────────────

    /// What the last instant_boot() did, for the log lines and the tests.
    struct InstantBootReport {
        bool restored = false;          ///< the machine was replaced by the recording
        bool from_cache = false;        ///< the recording came from the cache file, not a fresh boot
        uint32_t frame = 0;             ///< frame_num() right after the restore
        uint32_t recorded_frames = 0;   ///< frames the recording boot ran (0 on a cache hit)
        uint32_t sectors = 0;           ///< sectors in the firmware's read set (fresh recording only)
        std::string path;               ///< the boot recording's file
        std::vector<std::pair<uint32_t, uint32_t>> runs;   ///< the firmware's read set: (first sector, count)
    };

    /// Replace this freshly init()ed machine (nothing has run) by a recording of the firmware's
    /// boot, taken at its handover to NextZXOS: the first frame boundary after the soft reset
    /// (NR 0x02 bit 0) made once the machine type is committed. The recording is the cache
    /// file `boot-m<N>.jwss` when its key still holds, else it is recorded here on a machine
    /// of its own and cached. False, with the machine init()ed as before (a normal boot),
    /// when it cannot; the reason is logged. Launch only: the caller decides whether to ask.
    bool instant_boot();
    const InstantBootReport& instant_boot_report() const { return instant_boot_report_; }

    /// The firmware has made its soft reset into NextZXOS (not state; cleared by a hard init()).
    bool boot_handover_seen() const { return boot_handover_seen_; }

    /// Tests only: called after every frame of an instant-boot recording, with the recorder.
    static void set_instant_boot_recorder_hook_for_test(std::function<void(Emulator&, uint32_t)> hook);
    /// Tests only: called with the state instant_boot() is about to restore (a hand-damaged one).
    static void set_instant_boot_state_hook_for_test(std::function<void(std::vector<uint8_t>&)> hook);

    /// Is NextZXOS resident RIGHT NOW? The capture criterion, checked after
    /// the recording boot and again after the restore.
    ///
    /// Deliberately NOT a pinned PC. The design doc's §7.3 warns that a
    /// criterion tied too tightly to one NextZXOS build breaks capture
    /// silently when the build moves; this asks three questions whose answers
    /// a NextZXOS release cannot change without ceasing to be NextZXOS, and
    /// fills `why` with the first one that fails so a refusal is diagnosable.
    bool nextzxos_resident(std::string& why) const;

    /// The recording's schedule is in EMULATED TIME, not frames. A frame is 6
    /// units at 50 Hz and 5 at 60 Hz (1/300 s), because NextZXOS reads
    /// `50_60hz` from the card's own config.ini and the welcome screen then
    /// appears at frame 480 instead of 400 (measured). Every point below is the
    /// 50 Hz frame count times 6.
    static constexpr uint32_t kWarmStartUnitsPer50HzFrame = 6;
    static constexpr uint32_t kWarmStartUnitsPer60HzFrame = 5;
    /// The instant-boot recording gives up after this many emulated-time units (1200 frames at 50 Hz).
    static constexpr uint32_t kInstantBootBudgetUnits = 1200 * kWarmStartUnitsPer50HzFrame;
    /// T0: frame 400, the EARLIEST look at the machine. From T0 the recipe waits
    /// (WsPhase::kCommit) while the firmware is still loading, i.e. the boot-ROM
    /// overlay is off but NR 0x03 config mode is still set (VHDL zxnext.vhd: any
    /// NR 0x03 write clears the overlay, bits 2:0 = 111 sets config mode, any other
    /// non-zero value clears it: the firmware's machine-type commit). The first
    /// frame from T0 on at which it is not loading is the CHECKPOINT: NextZXOS
    /// residency is checked there once (so a card without it is refused early) and
    /// the recipe's state machine starts looking at the machine. The wait is
    /// bounded by T0 plus one kWarmStartPhaseUnits (frame 800 at 50 Hz); a
    /// firmware that has not committed by then is given up (the checkpoint is the
    /// deadline and the residency check refuses). The 24.11 firmware commits at
    /// frame 295, the 26.11 one at 472, the 26.11a one at 476. Nothing is pressed at a fixed frame: every
    /// key waits for the machine to be idle in the state that wants it (see
    /// warm_start_recipe_tick()).
    static constexpr uint32_t kWarmStartT0Units = 400 * 6;
    /// The nominal length of a recording on the measured cards (about 760
    /// frames at 50 Hz): a progress figure, not a deadline.
    static constexpr uint32_t kWarmStartT4Units = 760 * 6;
    /// A recipe state that has waited this long (400 frames at 50 Hz) for its
    /// condition gives up; the capture check then refuses loudly, naming it.
    static constexpr uint32_t kWarmStartPhaseUnits = 400 * 6;
    /// Frames the machine must sit at the same PC and SP, with no auto-typed key
    /// queued, to count as idle (NextZXOS waits for a key in a HALT loop; measured).
    static constexpr uint32_t kWarmStartCalmFrames = 8;

    /// The frame number a warm-started program starts at. The recording is
    /// about 760 frames long, but scripts recorded with --record-script (and the
    /// committed DAPR replays) key on "on frame N" and were recorded when the
    /// recording was 500 frames long, so the recorder rebases the counter it
    /// saves to this value. Nothing else reads it as a true boot-frame count.
    static constexpr uint32_t kWarmStartProgramFrame = 500;

    /// The recorder's RTC year; the full constant (2026-07-10 08:55:00) is set
    /// in warm_start_boot_config(). Not part of the saved state.
    static constexpr int kWarmStartRtcYear = 2026;

    /// The fix-ups a recording needs after the capture check and before
    /// save_state(): today the frame rebase. One helper, so the stepped recorder
    /// of the web build calls it as well.
    static void warm_start_finish_recording(Emulator& rec);

    /// The per-frame step of the recording recipe, driven by the MACHINE'S
    /// STATE and not by frame counts. Call it once per `run_frame()` of the
    /// recorder, with the emulated-time units BEFORE and AFTER that frame
    /// (`warm_start_frame_units()` per frame). From T0 on it sends one input at
    /// a time, each only when the machine has been idle (same PC and SP, no key
    /// queued) for kWarmStartCalmFrames frames in the state that takes it:
    ///   welcome program resident (PROG != VARS)  -> SPACE ("Start NextZXOS")
    ///   menu idle (ERR_NR $2F, PPC 0, TV_FLAG $20) -> cursor DOWN, then ENTER
    ///   Command Line idle (TV_FLAG $21)           -> `print;:pause 0` ENTER
    ///   statement executing (ERR_NR $FF, PPC $FFFE) -> done
    /// A state that does not come within kWarmStartPhaseUnits ends the recipe.
    /// Returns true exactly once, at the CHECKPOINT (see kWarmStartT0Units: T0
    /// itself unless the firmware is still loading there): the caller then checks
    /// `nextzxos_resident()` (not done here, so rows can drive the recipe on a
    /// machine that never booted). Keep calling until warm_start_recipe_done()
    /// (it always comes: the commit wait ends at T0 plus one budget and each of
    /// the four states gives up after kWarmStartPhaseUnits, so at most 5 budgets
    /// after T0, about 2400 frames at 50 Hz and 2880 at 60 Hz), then run
    /// warm_start_recording_acceptable(), which is what decides (and names what
    /// the recipe was waiting for when it gave up).
    static bool warm_start_recipe_tick(Emulator& rec, uint32_t units_before,
                                       uint32_t units_after);

    /// True once the recipe has reached the executing statement or given up
    /// waiting: stop stepping and run warm_start_recording_acceptable().
    bool warm_start_recipe_done() const { return ws_recipe_.phase == WsPhase::kDone || ws_recipe_.phase == WsPhase::kGaveUp; }

    /// The error line the recorder logs when the checkpoint's residency check
    /// refuses. When the checkpoint was the commit deadline (the recipe gave up in
    /// kCommit) the line says the recorder had waited from T0 for the firmware.
    std::string warm_start_refusal_message(uint32_t frames, const std::string& why) const;

    /// What the recipe was last waiting for, for a refusal message.
    std::string warm_start_recipe_waiting_for() const;

    /// Units one frame adds to the recipe's clock, from the machine's current
    /// refresh rate (the firmware switches it from config.ini during boot).
    static uint32_t warm_start_frame_units(bool refresh_60hz)
    {
        return refresh_60hz ? kWarmStartUnitsPer60HzFrame : kWarmStartUnitsPer50HzFrame;
    }

    /// The capture criterion for the recording's final state: NextZXOS is
    /// executing a typed statement whose output channel is open, which is the
    /// state a program started by `.nexload` meets. Six questions about 48K-ROM
    /// system variables (no NextZXOS build can move them without breaking 48K
    /// software), read from bank 5 and not through the CPU's mapping; `why`
    /// names the first one that fails.
    bool warm_start_capture_ready(std::string& why) const;

    /// True when the recipe stopped waiting for a state that never came
    /// (a state's budget, or the commit's, ran out) instead of reaching the
    /// executing statement.
    bool warm_start_recipe_gave_up() const { return ws_recipe_.phase == WsPhase::kGaveUp; }

    /// Whether the recording's final state may be saved: the recipe FINISHED,
    /// and the capture criterion holds. The criterion alone is not enough,
    /// because "a statement is executing" is also true of whatever a menu entry
    /// the recipe did not expect launched (a customised menu whose second item
    /// is a program, not the Command Line): that machine passes all six
    /// questions and would be saved with the program's state in it. `why` names
    /// what the recipe was waiting for when it gave up, or the first criterion
    /// that failed.
    bool warm_start_recording_acceptable(std::string& why) const;

    /// G156 — NEX `loading_delay`/`start_delay` (tbblue nexload.asm:541,
    /// 575-577). NexLoader::apply() computes the total frame count via
    /// NexLoader::boot_hold_frames() and calls this. run_frame() then
    /// holds the CPU idle (no instruction fetch/execute — matches
    /// nexload's own DI raster-wait) for that many frames before the
    /// already-injected PC starts executing, while scanline rendering /
    /// audio / scheduler continue ticking normally so VRAM's post-load
    /// state (including any loading-bar marks) is composited every held
    /// frame exactly as it would be for any other frame. NOTE: on a bare
    /// `--load file.nex` the loading bar is written to VRAM correctly but
    /// is NOT observable on screen, because Layer 2 starts disabled and
    /// neither nexload.asm nor NexLoader::apply() enables it — see the
    /// long comment at the call site in run_frame() for the full caveat
    /// (including the interrupt-servicing gap for preserve_regs=1 chain
    /// loads).
    void set_boot_hold_frames(uint32_t frames) { boot_hold_frames_remaining_ = frames; }
    uint32_t boot_hold_frames_remaining() const { return boot_hold_frames_remaining_; }

    /// GH #164 — park the CPU: run_frame() keeps rendering, audio and the
    /// scheduler ticking but fetches and executes no instruction, so the
    /// machine holds whatever state it was left in, indefinitely.
    ///
    /// Set by NexLoader::apply() for a NEX whose header PC is 0 — the
    /// format's "load only, do not execute" encoding (nexload.asm:581
    /// `ld a,h:or l:jr z,.returnToBasic`, nexload2.asm:410-412). On real
    /// hardware that path RETURNS to the OS that invoked the loader, with
    /// the load's banks/paging/NextREGs/palette/border intact. jnext's
    /// `--load` has no OS to return to — it resets and applies the NEX
    /// before a single instruction runs — so the faithful equivalent of
    /// "run nothing the NEX did not ask for, keep the state the load
    /// produced" is to run nothing at all. Parking is jnext's stand-in for
    /// the oracle's `ret`, NOT a claim that real hardware halts: there the
    /// OS keeps running its idle loop (interrupts, FLASH, keyboard scan),
    /// which a parked jnext does not.
    ///
    /// Cleared by init(), hence by soft_reset(), by a cold boot and by the
    /// loaders that re-initialise first, and by resume_from_park() below.
    void set_cpu_parked(bool parked) { cpu_parked_ = parked; }
    bool cpu_parked() const { return cpu_parked_; }

    /// GH #164 — clear a park because the caller is an action that
    /// unambiguously asks the machine to RUN. Logs when it actually
    /// un-parks; a no-op (and silent) otherwise, so callers may call it
    /// unconditionally.
    ///
    /// A park stops instruction fetch indefinitely, so any entry point that
    /// hands the machine content it is expected to execute would otherwise
    /// succeed, report success, and then never do anything — a silent,
    /// permanent hang with no error and no indication. That is strictly
    /// worse than the wrong-but-visible cold boot this whole change
    /// replaces, so those entry points resume instead of refusing:
    /// a user who just opened a tape or injected a binary has already said
    /// what they want, and being told "no" would be a puzzle.
    ///
    /// There are SIX call sites, listed one per line and numbered on
    /// purpose: the first version of this comment grouped the three tape
    /// loaders onto one bullet, and both the author and the reviewer then
    /// read the list as five. The suite shipped with five rows for six
    /// sites, and nothing failed — `load_rzx` had no coverage anywhere.
    /// Each site is pinned by exactly one row: NEXPC0-12, -13, -14, -15,
    /// -16 and -18 (NEXPC0-17 is the unrelated G156 boot-hold row). If you
    /// add a seventh site, add its row and fix this list.
    ///
    ///   1. load_tap  — a tape can only load if the guest runs. BOTH start
    ///      mechanisms (the ROM LD-BYTES trap and the phantom typist's
    ///      keyboard-scan trigger) are only tested while the CPU is
    ///      fetching, so neither can ever fire on a parked machine.
    ///   2. load_tzx  — same two mechanisms.
    ///   3. load_wav  — always real-time, so it depends on the guest
    ///      running even more directly than the fast-load formats.
    ///   4. inject_binary — names an entry point and sets PC to it.
    ///   5. load_rzx with no embedded snapshot — playback drives the
    ///      CURRENT machine (the snapshot path resets, which un-parks by
    ///      itself, and needs no call).
    ///   6. execute_single_instruction — the debugger's Step is the most
    ///      explicit possible request to advance the CPU, and leaving it
    ///      dead makes the debugger look broken rather than the machine
    ///      look parked (there is no "Parked" affordance in the UI yet).
    ///      Debugger RUN deliberately does NOT resume: unlike Step it
    ///      promises nothing about advancing, so staying parked is correct.
    ///
    /// Loads that re-initialise first (load_nex/sna/szx/z80,
    /// RZX-with-snapshot) need no call: they re-run init(), which clears the
    /// flag.
    void resume_from_park(const char* reason);

    /// Load a TAP file and attach it as the virtual tape.
    /// When fast_load is true (default), uses ROM trap interception.
    /// When false, uses real-time EAR bit simulation.
    /// Returns true on success.
    bool load_tap(const std::string& path, bool fast_load = true);

    /// Load a TZX file and attach it as the virtual tape.
    /// When fast_load is true (default), uses ROM trap interception.
    /// When false, uses real-time EAR bit simulation via ZOT player.
    /// Returns true on success.
    bool load_tzx(const std::string& path, bool fast_load = true);

    /// Load an SNA snapshot file into the emulator.  Returns true on success.
    bool load_sna(const std::string& path);

    /// Load an SZX (zx-state) snapshot file. Returns true on success.
    bool load_szx(const std::string& path);

    /// Load a `.z80` snapshot file (v1/v2/v3). Returns true on success.
    bool load_z80(const std::string& path);

    /// Restore the sound chip of a snapshot through its ports, as the program
    /// that took it wrote it: OUT 0xFFFD,r / OUT 0xBFFD,value for the 16
    /// registers, then OUT 0xFFFD,`selected` (low 4 bits). For the snapshot
    /// loaders, on 128K-class machines (GH #323).
    void restore_ay_registers(const uint8_t regs[16], uint8_t selected);

    /// Load a WAV file and start real-time EAR bit playback.
    /// WAV loading is always real-time (no fast-load possible).
    /// Returns true on success.
    bool load_wav(const std::string& path);

    /// Load an RZX file and start playback.  Returns true on success.
    bool load_rzx(const std::string& path);

    /// Load a snapshot held in memory — `ext` is "sna", "szx" or "z80" (an RZX
    /// file's embedded snapshot). Nothing touches the filesystem. `name`
    /// identifies the data in log messages. Returns false, leaving the machine
    /// untouched, when the data does not parse or the type is unsupported.
    bool load_snapshot_from_memory(const std::vector<uint8_t>& data,
                                   const std::string& ext, const std::string& name);

    /// Start recording RZX input to the given file path. Returns false, with
    /// the reason logged, when `path` cannot be written, when a recording is
    /// already running (it is never silently replaced), or during playback.
    bool start_rzx_recording(const std::string& path);

    /// Stop RZX recording and write the file. Returns false when the file
    /// could not be written; that path is then latched, see
    /// rzx_output_failed(). Returns true when no recording was running.
    bool stop_rzx_recording();

    /// Whether writing a recording to `path` has failed at any point in this
    /// session — the per-path latch a frontend reads at exit, so a failure
    /// reported and cleared mid-session (the GUI's Stop, a cold boot) still
    /// makes the run exit non-zero. Mirrors VideoRecorder::output_failed().
    bool rzx_output_failed(const std::string& path) const;

    /// A reset the host performs — the power-on cold boot (emulator_cold_boot)
    /// or the F4 soft reset — ends RZX recording and playback: the recording
    /// is WRITTEN (never discarded) with a warning naming `what`, and ends
    /// there, because recorded input cannot replay a reset. load_rzx() does
    /// the same before it replaces the machine. Returns false when that write
    /// failed (latched, see rzx_output_failed()).
    bool end_rzx_at_reset(const char* what);

    /// Called as a recording starts: the tape ROM traps stand down while RZX
    /// records or plays (a trapped load cannot be replayed), so a fast-load
    /// tape already attached is switched to real-time loading, whose EAR edges
    /// ARE recorded.
    void rzx_suspend_tape_traps();

    /// True — with the refusal logged — while --tape-save is armed: an RZX
    /// cannot be recorded or played then (`verb` is "record" or "play"),
    /// because the SAVE trap skips the ROM routine a recording would need.
    /// start_rzx_recording() and load_rzx() refuse on it.
    bool rzx_refused_by_tape_save(const char* verb) const;

    /// True — with the refusal logged — when the current machine is a ZX
    /// Spectrum Next: RZX RECORDING is not available there (GH #274, owner
    /// decision 2026-09-26). An RZX carries a classic-Spectrum snapshot AND an
    /// input log of VALUES WITHOUT PORTS, so a Next recording is either lossy
    /// (no NextREGs, Layer 2, tilemap, sprites, Copper) or desynchronised — the
    /// full derivation, with the measurements, is at the definition. Recording
    /// refuses; PLAYBACK of a Next recording an older jnext wrote still works,
    /// with a warning (see load_rzx()).
    bool rzx_refused_by_machine() const;

    /// The rzx_output_failed() latch, carried across the power-on cold boot by
    /// emulator_cold_boot() like the host debugger's breakpoints.
    const std::vector<std::string>& rzx_failed_outputs() const { return rzx_failed_outputs_; }
    void restore_rzx_failed_outputs(std::vector<std::string> failed) {
        rzx_failed_outputs_ = std::move(failed);
    }

    /// Access the RZX player/recorder.
    RzxPlayer& rzx_player() { return rzx_player_; }
    RzxRecorder& rzx_recorder() { return rzx_recorder_; }

    /// Automatic tape play/stop (GH #395; default on). While on, a real-time
    /// deck stops in a silent gap between blocks when the CPU is not polling
    /// the tape port and resumes when it does. It does nothing in fast mode: a
    /// polling program never starts a tape that is not playing. Off: the deck
    /// runs straight through, as before.
    void set_tape_auto_play(bool on);
    bool tape_auto_play() const { return tape_auto_play_; }
    const TapePollDetector& tape_poll() const { return tape_poll_; }

    /// Access the tape loader (e.g. for UI tape controls).
    /// GH #548: has the command-line tape delivered its last block (the data of the last
    /// block played or served, not the deck's trailing pause)? One predicate over the three
    /// decks and both modes; false with no tape. See TapLoader::at_end(),
    /// TzxLoader::data_delivered(), WavLoader::past_end().
    bool tape_delivered();
    /// GH #548: can the attached tape carry machine code (holds_code_block of the deck)? A WAV
    /// always can (it has no block structure to tell).
    bool tape_holds_code() const;
    TapLoader& tape() { return tape_; }
    const TapLoader& tape() const { return tape_; }

    /// GH #617: the blocks of the attached TAP or TZX tape (a WAV has none:
    /// 0 blocks, empty info). `tape_current_block()` is the block the deck plays or
    /// serves next (the count at the end).
    size_t tape_block_count() const;
    TapeBlockInfo tape_block_info(size_t i) const;
    size_t tape_current_block() const;
    /// Position the tape at block `i` (false when `i` is not a block of an
    /// attached TAP or TZX). A fast deck serves that block to the next load. A
    /// real-time deck waits there for auto play to resume it, or, with auto play
    /// off, plays it at once. The tape poll run is not reset: a load already
    /// listening resumes the deck at once.
    bool tape_select_block(size_t i);
    /// Tape > Rewind: block 0 of a TAP or TZX (tape_select_block(0)); a WAV plays
    /// again from its start.
    void tape_rewind();

    /// GH #619: Tape > Play/Stop. Stop freezes the loaded deck where it is (TAP, TZX
    /// or WAV; real time or fast: a stopped fast deck makes the ROM loader wait) and
    /// Play continues from there; a deck at rest or held by auto play starts its
    /// next block. Positioning (select block, Rewind, a Fast Load toggle, an RZX
    /// recording starting, a `.jns` restore) leaves a stopped deck stopped at its
    /// new place. No-ops with no tape.
    void tape_stop();
    void tape_play();
    bool tape_stopped() const;
    void tape_toggle_play();
    /// What the status bar and the Play/Stop action show, first match wins:
    /// None (no tape); Stopped (the Stop key is down); Playing; Waiting (held by
    /// auto play); Fast (a fast deck with blocks left) or End (at the end);
    /// End (a real-time TAP or TZX played out, a WAV past its last edge); else
    /// Stopped (a deck at rest, e.g. after a stop block with auto play off).
    enum class TapeDeckState { None, Playing, Waiting, Fast, Stopped, End };
    TapeDeckState tape_deck_state() const;

    /// GH #619: Tape > Fast Load toggled with a tape in. A deck mid-tape continues
    /// from the right block in the new mode (to fast: at the next gap boundary;
    /// to real time: held or playing the next block, per auto play); an RZX
    /// recording forces real time. With no tape loaded: the setting only.
    void set_tape_fast_load(bool fast);

    /// Access the tape saver (G33 Phase 1 — trap-based SAVE→TAP).
    TapSaver& tap_saver() { return tap_saver_; }
    const TapSaver& tap_saver() const { return tap_saver_; }

    /// Tape SAVE to TZX / WAV (GH #89): tape-out capture plus trapped ROM blocks.
    TapeRecorder& tape_recorder() { return tape_recorder_; }
    const TapeRecorder& tape_recorder() const { return tape_recorder_; }

    /// Arm tape saving to `path`, which is what `--tape-save` does: `.tzx` and
    /// `.wav` go to the TapeRecorder, anything else to the TAP saver. Stops a
    /// save to another file first. Refused (false, logged) while an RZX records
    /// or plays, or when the file cannot be used. Sets config().tape_save_file,
    /// so a re-init() keeps saving to it.
    bool start_tape_save(const std::string& path);
    /// Finish the file being saved to and disarm; clears config().tape_save_file.
    void stop_tape_save();
    /// True while either saver is armed.
    bool tape_save_active() const { return tap_saver_.active() || tape_recorder_.active(); }
    /// The tape-out (MIC jack) level, zxnext.vhd:6503 `beep_mic_final` — see
    /// the definition. `*relax_due`, when given, receives the master cycle at
    /// which a held level relaxes (UINT64_MAX when none is pending).
    bool tape_out_level(uint64_t* relax_due = nullptr) const;
    /// When a port 0xFE write lands: a CPU OUT's bus request edge, or a DMA
    /// transfer's place in its burst (see the definition).
    uint64_t port_fe_write_time() const;

    /// Access the TZX loader.
    TzxLoader& tzx_tape() { return tzx_tape_; }
    const TzxLoader& tzx_tape() const { return tzx_tape_; }

    /// Access the WAV loader.
    WavLoader& wav_tape() { return wav_tape_; }
    const WavLoader& wav_tape() const { return wav_tape_; }

    /// Monotonic CPU T-state clock for real-time tape playback (G36/G37).
    ///
    /// The FUSE `tstates` counter is FRAME-RELATIVE: begin_new_frame()
    /// resets it to 0 every frame so derive_hc_vc()/contention can gate on
    /// raster position. ZOT's TZX player and the WAV loader, however, model
    /// the tape as an ABSOLUTE timeline (`edge_clock += pulse`,
    /// `elapsed = now - start`). Feeding them the frame-relative counter
    /// froze all real-time TZX/WAV playback the moment an edge crossed a
    /// frame boundary: `cpu_clocks >= edge_clock` could never become true
    /// again (regression introduced by the f3665f25 frame-relative reset,
    /// 2026-04-13). This accessor restores a monotonic clock that still
    /// advances MID-instruction (the property the original ZOT clock fix
    /// needed for tight IN A,(0xFE) loops): frame base + live FUSE counter.
    uint64_t monotonic_tstates() const;

    /// GH #369 - a token for the CLOCK's continuity: it takes a new value
    /// (unique across every Emulator in the process, never repeated) whenever
    /// `monotonic_tstates()` may have moved other than by executing: a state
    /// restore (`load_state()`: rewind, step back, a debugger state load), a
    /// .jns restore, and a hard `init()` (construction, a cold boot's new
    /// machine, an in-place .sna/.z80/.szx/.nex/.rzx load, a hard reset). A soft
    /// reset does not change it: the clock runs on through one.
    uint64_t time_epoch() const { return time_epoch_; }

    /// Access the video recorder.
    VideoRecorder& video_recorder() { return video_recorder_; }
    const VideoRecorder& video_recorder() const { return video_recorder_; }

    /// Start recording video/audio to `output_path`.
    bool start_recording(const std::string& output_path);

    /// Stop recording and finalize the output file.
    bool stop_recording();

    // -----------------------------------------------------------------------
    // Framebuffer access
    // -----------------------------------------------------------------------

    /// Returns a pointer to the ARGB8888 framebuffer (640×256).
    /// The pointer is valid for the lifetime of the Emulator object.
    /// Contents are updated by run_frame().
    uint32_t* get_framebuffer() { return framebuffer_.data(); }

    /// GH #428 — counts every write of the framebuffer (end-of-frame render,
    /// rewind re-renders, render_framebuffer_now()). Monotonic for the life of
    /// the object and never reset, not even by init(): a cold boot must not
    /// reproduce a generation a frontend has already uploaded. A frontend
    /// uploads the framebuffer only when this (or its own target) changed.
    /// Anything that renders into the buffer must go through
    /// render_framebuffer_now() or bump it (the non-const get_framebuffer()
    /// is kept for test scaffolding that renders with its own twin state).
    uint64_t framebuffer_generation() const { return framebuffer_generation_; }

    /// Composite the current machine state into the framebuffer and bump the
    /// generation (GH #428).
    void render_framebuffer_now();

    /// GH #428 — a cold boot placement-news the Emulator, which restarts the
    /// counter at 0; emulator_cold_boot() calls this after init() with the
    /// old machine's value, so the new generation exceeds every earlier one.
    void carry_framebuffer_generation(uint64_t prior) { framebuffer_generation_ += prior; }

    /// GH #594 -- the picture to SHOW: the 640x256 framebuffer, or with
    /// full_border() on, the HDMI picture around it (full_border::out_width x
    /// out_height, 720x288 at 50 Hz, 720x240 at 60 Hz). Sets @p w / @p h.
    /// Valid until the next call or the next render. Everything that is
    /// SHOWN or screenshotted goes through it; the recorder, .SCR and
    /// get_framebuffer() stay on the 640x256 framebuffer.
    const uint32_t* display_frame(int& w, int& h);

    /// GH #594 -- the full-border display setting (EmulatorConfig::full_border).
    /// Changing it advances framebuffer_generation(), so frontends re-upload.
    bool full_border() const { return config_.full_border; }
    void set_full_border(bool on);

    /// Framebuffer width in pixels (canonical 640 post-G104).
    int get_framebuffer_width()  const { return FRAMEBUFFER_WIDTH; }

    /// Framebuffer height in pixels.
    int get_framebuffer_height() const { return FRAMEBUFFER_HEIGHT; }

    // -----------------------------------------------------------------------
    // Accessors (used by the debugger interface)
    // -----------------------------------------------------------------------

    Clock&        clock()     { return clock_; }
    const Clock&  clock() const { return clock_; }
    Scheduler&    scheduler() { return scheduler_; }
    Ram&          ram()       { return ram_; }
    Mmu&          mmu()       { return mmu_; }
    PortDispatch& port()      { return port_; }
    NextReg&      nextreg()   { return nextreg_; }
    Z80Cpu&       cpu()       { return cpu_; }
    ContentionModel& contention() { return contention_; }
    /// VHDL-faithful raster counter (zxula_timing). Phase-2 contention
    /// wiring (2026-04-26) makes this a production-wired observable —
    /// `pos()` returns the live (hc, vc) used by the contention tick
    /// path. Tests use it via emulator.video_timing().pos().
    VideoTiming&  video_timing() { return video_timing_; }
    const VideoTiming& video_timing() const { return video_timing_; }
    Keyboard&       keyboard()       { return keyboard_; }
    /// Task 19 (instant TAP load): the FUSE-style phantom typist that
    /// waits for the ROM's first full keyboard scan, then queues a
    /// per-machine LOAD"" sequence. See src/input/phantom_typist.h.
    PhantomTypist&  phantom_typist() { return phantom_typist_; }

    /// Task 19 fastload follow-up — true when the emulator should
    /// run uncapped (no frame-pacing sleep, audio paused) to make
    /// TAP loading visually "instant" like FUSE. FUSE's
    /// `timer_fastloading_active()` (timer/timer.c:198) is
    /// `tape_is_playing() || phantom_typist_is_active()`: it sprints only
    /// while something is LOADING, never because a tape is merely in the
    /// deck. The platform layer (SdlApp::tick, QtApp::on_frame_tick) reads
    /// this and skips its frame-rate delay while true; once it clears the
    /// platform re-engages normal 50 Hz pacing (and re-resumes audio output).
    ///
    /// GH #408 - it used to be true for as long as a fast-load tape was
    /// attached and not at its end. A tape nothing reads (opened from the
    /// Tape menu at a NextZXOS screen, the blocks a program never asks for,
    /// a loader the ROM trap cannot serve) then kept the Qt frontend in its
    /// 200-frame burst for the rest of the session: the window answered
    /// once a burst, and one key tap was held for a whole burst, so the
    /// ROM's auto-repeat typed it dozens of times. Now the tape keeps the
    /// sprint only while it is being typed for or read:
    ///   * the phantom typist is armed (bounded: PhantomTypist::wants_fastload());
    ///   * a fast tape still has blocks AND either the keyboard auto-type is
    ///     typing (the `LOAD ""` the typist or load_tzx() queued), or the
    ///     ROM trap served it a block within the last
    ///     FASTLOAD_TAPE_IDLE_FRAMES frames: the gap between a header and
    ///     its data, or a BASIC loader's next `LOAD ""CODE`.
    ///
    /// It also covers the fast-boot window (arm_fast_boot(), GH #499): the
    /// one predicate for "run uncapped, sound card unfed" stays this one, so
    /// the four platform consumers need no second one.
    bool fastload_active() const {
        if (fast_boot_frames_left_ > 0) return true;
        if (phantom_typist_.wants_fastload()) return true;
        const bool fast_tape_pending =
            (tape_.is_loaded()     && tape_.fast_load()     && !tape_.at_end()) ||
            (tzx_tape_.is_loaded() && tzx_tape_.fast_load() && !tzx_tape_.at_end());
        if (!fast_tape_pending) return false;
        return keyboard_.auto_typing() || tape_fastload_frames_left_ > 0;
    }
    /// GH #499 - fast boot: open a window of `frames` emulated frames in which
    /// fastload_active() is true (the frontends run uncapped with the sound
    /// card unfed). Armed once at launch by main.cpp (fast_boot::decide()).
    /// Closed by: running out, a guest key, a debugger stop, init() without
    /// preserve_memory (every load and machine change) and load_state(). A
    /// soft reset keeps it: the Next firmware performs one itself to start
    /// NextZXOS. Host pacing only: not serialised, changes no emulated state.
    /// GH #544: `hide_screen` also asks the frontends to show a black frame
    /// while the window is open (see fast_boot_hides_screen()).
    void arm_fast_boot(uint32_t frames, bool hide_screen = false) {
        fast_boot_frames_left_ = frames; fast_boot_run_ = 0;
        fast_boot_hide_ = hide_screen;
        fast_boot_stops_ = debug_state_.stops_resumed();
    }
    /// GH #499 - frames left of that window (0: none).
    uint32_t fast_boot_frames_left() const { return fast_boot_frames_left_; }
    /// GH #544 - the window shows a black frame instead of the framebuffer: the
    /// fast-boot window is open, it was armed with hide_screen, and the machine
    /// is not stopped (a pause or a breakpoint shows the real screen at once).
    bool fast_boot_hides_screen() const {
        return fast_boot_hide_ && fast_boot_frames_left_ > 0 && !debug_state_.paused();
    }
    /// GH #408 - frames a fast tape keeps the emulator uncapped after a
    /// ROM-trap load (one emulated second at 50 Hz). Measured on a synthetic
    /// `10 LOAD ""CODE : PAUSE n : LOAD ""CODE` loader (tap_loader_test
    /// TAPF-09..11): the ROM's own work between trapped blocks is 0-1 frames
    /// (header and data share a frame; the program to the first CODE is 1),
    /// so 50 covers that 50 times over and any loader pause up to 1 s. A
    /// longer pause runs its tail past the window at 1x (PAUSE 100: 51 of the
    /// load's 221 frames) and the next block is still trapped at once. Too
    /// high is the GH #408 symptom: an idle tape keeps the sprint that long.
    static constexpr uint32_t FASTLOAD_TAPE_IDLE_FRAMES = 50;
    /// GH #408 - what is left of that window (0: none). Diagnostic only.
    uint32_t tape_fastload_frames_left() const { return tape_fastload_frames_left_; }
    /// GH #408 - Tape > Eject: empty all three decks. Closing the window
    /// here is invisible to fastload_active() (with no deck loaded nothing
    /// sprints, and the next attach closes it anyway); it keeps the one rule
    /// of tape_deck_changed_() true at every deck change, so the diagnostic
    /// accessor above never reports a window for a tape that is gone.
    void eject_tape() {
        tape_.eject();
        tzx_tape_.eject();
        wav_tape_.eject();
        tape_deck_changed_();
    }
    Joystick&       joystick()       { return joystick_; }

    // --- Task 79: per-connector host input source ---------------------------
    // Which host source drives each Next joystick connector (0 = Joy 1,
    // 1 = Joy 2). See input/joy_source.h. The Emulator is the single
    // coordinator: it enforces the "at most one CursorKeys connector" rule,
    // keeps the Keyboard's cursor-key target in sync, and notifies the host
    // frontend (which owns the JoystickDispatcher) via
    // on_joystick_source_changed. No SDL/Qt type crosses this boundary.
    JoySource joystick_source(int connector) const {
        if (connector < 0 || connector > 1) return JoySource::Sdl;
        return joy_source_[connector];
    }
    /// Set connector `connector` (0/1) to `src`. If `src` is CursorKeys and
    /// the other connector was also CursorKeys, the other reverts to Sdl
    /// (mutually exclusive). Updates the Keyboard target and fires
    /// on_joystick_source_changed for every connector whose source changed.
    void set_joystick_source(int connector, JoySource src);
    /// Re-push the current sources to the Keyboard target and the frontend
    /// callback unconditionally. The frontend calls this once, after it has
    /// wired the dispatcher + on_joystick_source_changed, so CLI/config
    /// sources set before that wiring take effect.
    void refresh_joystick_sources();

    /// Set by the host frontend that owns the JoystickDispatcher; the
    /// Emulator calls it with (connector, new-source) whenever a source
    /// changes so the dispatcher's per-slot gate stays in sync. Empty by
    /// default (headless / SDL builds without a dispatcher). No SDL/Qt type
    /// crosses this boundary.
    std::function<void(int connector, JoySource src)> on_joystick_source_changed;

    // --- GH #311: physical controller assigned to each connector -----------
    // Strings only (see input/joy_source.h JoyDeviceRef): an empty id is
    // Automatic. The Emulator keeps the assignment so it survives a cold boot
    // (emulator_boot.h) and owns the "one controller per connector" rule.
    const JoyDeviceRef& joystick_device(int connector) const {
        static const JoyDeviceRef none;
        if (connector < 0 || connector > 1) return none;
        return joy_device_[connector];
    }
    /// Assign a controller to `connector`. A non-empty id already held by the
    /// other connector is taken from it (the last pick wins). Fires
    /// on_joystick_device_changed for each connector whose value changed, in
    /// ascending connector order.
    void set_joystick_device(int connector, const JoyDeviceRef& ref);
    /// Frontend callback, wired like on_joystick_source_changed.
    std::function<void(int connector, const JoyDeviceRef& ref)> on_joystick_device_changed;

    KempstonMouse&  mouse()          { return mouse_; }
    Md6ConnectorX2& md6()            { return md6_; }
    MembraneStick&  membrane_stick() { return membrane_stick_; }
    IoMode&         iomode()         { return iomode_; }
    /// F-key FSM (G132) — VHDL input/membrane/emu_fnkeys.vhd. Tests drive
    /// it directly via press_membrane_fkey()/tick(); production code wires
    /// it from the GUI hotkey path (deferred — G152 already handles the
    /// reset/NMI keys).
    EmuFnKeys&      emu_fnkeys()     { return emu_fnkeys_; }
    PaletteManager& palette() { return palette_; }
    Layer2&       layer2()    { return layer2_; }
    SpriteEngine& sprites()   { return sprites_; }
    Ula&          ula()       { return renderer_.ula(); }
    Tilemap&      tilemap()   { return tilemap_; }
    Copper&       copper()    { return copper_; }
    Ctc&          ctc()       { return ctc_; }
    Dma&          dma()       { return dma_; }
    SpiMaster&    spi()       { return spi_; }
    SdCardDevice& sd_card()   { return sd_card_; }
    SdCardDevice& sd_card2()  { return sd_card2_; }   // second socket (GH #505)
    I2cController& i2c()     { return i2c_; }
    Uart&         uart()      { return uart_; }

    /// The esxDOS host-filesystem sandbox (`--esxdos-stub-root`).
    ///
    /// PUBLIC since GH #27 S8's review: its open-handle table is hand-written
    /// into a `.jns` (§9.5(4) — a variable-length list no declaration can
    /// express) and is NOT in `save_state`'s stream either, so the
    /// binary-stream oracle is structurally blind to it. The only way to prove
    /// a restored handle is genuinely usable is to read through it, and that
    /// needs the object.
    EsxdosHostFs& esxdos_hostfs() { return esxdos_hostfs_; }

    // ── Emulated ESP-01 (GH #25) ──────────────────────────────────────────
    /// True when `EmulatorConfig::esp_enabled` built one. Everything below is
    /// null / empty when it did not, which is the default.
    bool esp_enabled() const { return esp_device_ != nullptr; }
    /// User-visible connection events (made / refused / closed / faulted).
    /// Null when the ESP is disabled — so "no cell in the status bar" and "no
    /// ESP" are the same condition, and a user cannot have the feature on
    /// without seeing that they do. Thread-safe; produced on the ESP worker.
    const EspConnectionLog* esp_events() const { return esp_events_.get(); }
    /// The hostname allowlist actually in force, as the user wrote it.
    const std::vector<std::string>& esp_allowed_hosts() const {
        return config_.esp_allowed_hosts;
    }
    /// GH #246 — whether the module is currently on its network. True whenever
    /// the ESP is enabled and no scheduled outage is in force; false only
    /// between `esp_disassociate_frame` and `esp_associate_frame`. Reports
    /// false when the ESP is disabled, since there is no module to be
    /// associated. Reads the ENGINE's own state, not the schedule's intent.
    bool esp_associated() const;
    /// GH #246 — the station address the module reports to the guest
    /// (`--esp-ip-address`, else the module's synthetic default). Empty when
    /// the ESP is disabled. Reads the ENGINE, not the config.
    std::string esp_station_ip() const;
    /// The frame count the scheduled ESP outage (`esp_disassociate_frame`,
    /// `esp_associate_frame`) is measured against, so a frontend can tell
    /// whether an edge of it is still to come.
    int esp_frames() const { return esp_frames_; }
    DivMmc&       divmmc()    { return divmmc_; }
    Multiface&    multiface() { return multiface_; }
    NmiSource&    nmi_source(){ return nmi_source_; }
    Im2Controller& im2()       { return im2_; }
    Beeper&       beeper()    { return beeper_; }
    TurboSound&   turbosound(){ return turbosound_; }
    Dac&          dac()       { return dac_; }
    I2s&          i2s()       { return i2s_; }
    Mixer&        mixer()     { return mixer_; }

    /// Debugger-only per-source audio mute (AudioMute bits, audio/audio_mute.h).
    /// Single owner of the 5-bit mask; fans the AY bits out to TurboSound (which
    /// sums the 3 PSGs) and the DAC/Beeper bits to the Mixer. No hardware
    /// analogue and no CPU-visible effect: it gates output stages only, never
    /// register files or timing. Not machine state — a rewind or a reset does
    /// not change it.
    void set_audio_mute_mask(uint8_t mask) {
        audio_mute_mask_ = mask & AudioMute::ALL;
        turbosound_.set_chip_mute_mask(audio_mute_mask_);
        mixer_.set_mute_mask(audio_mute_mask_);
    }
    uint8_t audio_mute_mask() const { return audio_mute_mask_; }

    /// Debugger-only per-channel mute (AudioChannelMute bits: 9 AY, 4 DAC). Same
    /// rules as the source mute above; composes with it. The AY bits go to
    /// TurboSound, the DAC bits to the Dac (its audible copy).
    void set_audio_channel_mute_mask(uint16_t mask) {
        audio_channel_mute_mask_ = mask & AudioChannelMute::ALL;
        turbosound_.set_channel_mute_mask(audio_channel_mute_mask_ & AudioChannelMute::AY_ALL);
        dac_.set_channel_mute(static_cast<uint8_t>(audio_channel_mute_mask_ >> 9));
    }
    uint16_t audio_channel_mute_mask() const { return audio_channel_mute_mask_; }

    /// Discarded audio writes, one counter per reason (GH #530). Always on, host
    /// state only: not in describe_state(), not touched by init() or load_state(),
    /// cleared only by clear_audio_drops(), and carried over a cold boot with
    /// restore_audio_drops() like the mute mask. Index = AudioDropReason; [0] unused.
    const std::array<jnext::dbg::AudioDropCounter, jnext::dbg::AUDIO_DROP_REASON_COUNT>&
        audio_drops() const { return audio_drops_; }
    void clear_audio_drops() { audio_drops_ = {}; }
    void restore_audio_drops(
        const std::array<jnext::dbg::AudioDropCounter, jnext::dbg::AUDIO_DROP_REASON_COUNT>& d)
        { audio_drops_ = d; }

    /// GH #531 -- the audio write tap. The Debugger installs one sink and turns it
    /// on while any client asks for the write log; with it off the cost is one
    /// test of `audio_tap_active_` at each audio write site. Host state, like
    /// the drop counters: outside describe_state(), init() and load_state(). A
    /// hard reset rebuilds the Emulator, so the Debugger re-installs it.
    void set_audio_tap(jnext::dbg::AudioTapSink* sink, bool active) {
        audio_tap_ = sink;
        audio_tap_active_ = active && sink;
    }
    bool audio_tap_active() const { return audio_tap_active_; }

    TraceLog&     trace_log() { return trace_log_; }
    CallStack&    call_stack(){ return call_stack_; }
    const CallStack& call_stack() const { return call_stack_; }

    /// What WILL supply the opcode fetch at `pc` - the next M1 there - named as
    /// a `MemSpace` (GH #339): `Page{n}` for the MMU's RAM page, `Rom{i}` for a
    /// ROM slot, and the overlay or special source otherwise (`BootRom`,
    /// `MultifaceRom/Ram`, `DivMmcRom/Ram`, `Layer2`, `AltRom`, `Config`,
    /// `Floating`). Predicted without side effects, INCLUDING what the M1 itself
    /// switches: DivMMC's instant-on entry points and the hold carried from the
    /// previous M1 (so the fetch after a 0x1FF8-0x1FFF unmap is RAM again), and
    /// the Multiface's 0x0066 fetch.
    ///
    /// It is `Mmu::route_with()` - the arbiter `read()` itself uses - asked
    /// with the two M1 answers, so the prediction and what the fetch records
    /// (`Mmu::last_m1()`) are one function evaluated before and after the
    /// instruction. The debugger's source lookups and breakpoints ask this, as
    /// do the trace's bytes and the call stack's opcode capture; what the
    /// trace and the call frames RECORD is `Mmu::last_m1()` itself (GH #340).
    jnext::dbg::MemSpace predict_fetch(uint16_t pc) const;

    /// The first four bytes of the instruction at `pc` as the CPU will fetch
    /// them (`predict_instruction_()`, the M1 overlays included): pure. The
    /// debugger's Disassembly, Step Over and ZRCP step logic read the code at
    /// the PC through this (GH #360 F1).
    void predict_instruction_bytes(uint16_t pc, uint8_t out[4]) const;

    /// A reader of the memory the DATA cycles of the instruction at `pc` will see: the map
    /// after its M1 has run. At a DivMMC entry point (instant, delayed, or the 0x1FF8-0x1FFF
    /// unmap) and at the Multiface's 0x0066 fetch the M1 itself switches the overlay, so an
    /// operand at 0x0000-0x3FFF is read from the map `predict_instruction_()` names as
    /// `data_divmmc` / `mf` (divmmc.vhd:126-145, automap_hold loaded in the M1 and held as soon
    /// as MREQ goes high; multiface.vhd:169-186). Anywhere else it is `Mmu::peek()`. Pure, and
    /// valid until the machine next runs. GH #367.
    std::function<uint8_t(uint16_t)> predict_data_reader(uint16_t pc) const;
    Renderer&     renderer()  { return renderer_; }
    Profiler&     profiler()  { return profiler_; }
    const Profiler& profiler() const { return profiler_; }

    DebugState& debug_state() { return debug_state_; }
    const DebugState& debug_state() const { return debug_state_; }

    /// Arm or disarm the magic breakpoint (ED FF / FD 00 pause the debugger)
    /// on the RUNNING machine, and record it in config() so a cold boot built
    /// from that config keeps it. A debugger facility, not machine state: it
    /// touches nothing else. (The Debug menu used to re-run init() for this,
    /// which re-initialised a booted machine into 48K BASIC and never
    /// disarmed the hook — GH #239.)
    void set_magic_breakpoint(bool enabled);

    /// Current scanline (0..LINES_PER_FRAME-1) within the frame.
    int current_scanline() const;

    /// Current horizontal counter (pixel column, 0..PIXELS_PER_LINE-1) within the current scanline.
    int current_hc() const;

    /// Horizontal position of the NextREG write currently being serviced,
    /// in display columns relative to the origin of the 256x192 active
    /// area (`raw_hc - c_min_hactive`) — GH #270.
    ///
    /// Negative = left border / hblank (the write precedes the line's first
    /// pixel); >= 256 = right border (it lands past the visible line and
    /// only affects the next one).
    ///
    /// A Copper MOVE reports its own raster column via
    /// `Copper::active_move_hc()` — essential, because the Copper window
    /// for one CPU instruction is replayed AFTER the clock has already
    /// advanced past it, so `current_hc()` would be up to a whole
    /// instruction (tens of columns) late. A CPU write has no such
    /// per-write timestamp under jnext's per-instruction granularity and
    /// takes `current_hc()`, i.e. the end of the instruction that issued
    /// it.
    int nr_write_hpos() const;

    /// Snapshot raster position at the current clock value (call when pausing).
    void snapshot_raster();

    /// Raster position from the last snapshot (valid when paused).
    int paused_vc() const { return paused_vc_; }
    int paused_hc() const { return paused_hc_; }

    /// Current master cycle within the current frame.
    uint64_t current_frame_cycle() const { return frame_cycle_; }

    /// GH #276 §4.3 — was the instruction slot that just ran the DMA's rather
    /// than the CPU's? A slot is one or the other, never both. The debugger
    /// backend tags a memory or port event's `source` from this at the
    /// instruction-boundary drain; it says nothing about whether the DMA is
    /// currently holding the bus (that is `Dma::dma_holds_bus()`).
    bool slot_ran_dma() const { return slot_ran_dma_; }

    // ── GH #276 B2 §4.3 — the event seams the backend cannot reach ───────

    /// Latch a CAP-EVT `Reset` event. `soft_reset()` calls it with false;
    /// CTL-12's cold-boot reconstruct (B3) calls it with true, which is why it
    /// is public rather than private — the reconstruct lives above `Emulator`
    /// in `src/platform/`, and the `Debugger` cannot see the moment the machine
    /// is rebuilt from inside it.
    void debug_latch_reset(bool hard);

    /// The PC of the instruction the current slot is executing — §4.3's
    /// `pc_pre_exec`, which is what `Event::pc` means for every latched kind.
    ///
    /// A member rather than the local `step_one_instruction()` already has,
    /// because a latch fires from INSIDE `cpu_.execute()` (an `Mmu::write` is a
    /// memory cycle of the instruction) and by then `cpu_.pc()` has moved on.
    /// One 16-bit store per instruction, unconditional — gating it on `armed()`
    /// would make the store conditional and the branch is not cheaper than the
    /// store. IT IS THEREFORE THE ONE THING EVERY USER PAYS for B2, so "the
    /// no-subscriber cost is none" is properly "one store per instruction,
    /// measured as noise" (§6.3's method cannot resolve a single store; the
    /// interleaved A/B in `test/bench/` bounds it at under the spread).
    uint16_t debug_slot_pc() const { return debug_slot_pc_; }

    /// Execute a single CPU instruction slot with all subsystem ticking, and
    /// nothing around it. Returns T-states consumed.
    ///
    /// This is the RAW primitive. It is what a test uses to advance a machine
    /// whose frames the test drives itself; it deliberately does not touch
    /// frame state. **The debugger's Step is debugger_step()** — see there.
    int execute_single_instruction();

    /// GH #207 — the debugger's Step: one instruction slot PLUS the per-frame
    /// bookkeeping run_frame() performs, because while the debugger holds the
    /// machine the frontends stop calling run_frame() and this becomes its only
    /// driver. A Step issued at a HALT additionally runs the halt out (bounded
    /// to two frames): the CPU leaves a halt only on an accepted interrupt or
    /// NMI (t80n.vhd:1727), so stepping its internal NOP slots one at a time
    /// shows the user nothing and never terminates in practice.
    ///
    /// Returns T-states consumed — the whole halt, when it ran one out.
    int debugger_step();

    const EmulatorConfig& config() const { return config_; }
    const MachineTiming& timing() const { return timing_; }

    // ── Bug report support (GH #492) ─────────────────────────────────────

    /// Why the bug report must not carry this machine's RAM, or None when it may.
    ///
    /// RAM is the program's alone only when no firmware can have run: a
    /// `--no-sdcard` session (the machine then holds no ROM, DivMMC or Multiface
    /// bytes at all) whose RAM has not seen the boot ROM run or a foreign state
    /// come in since it was last cleared. Every other session is a card session:
    /// the firmware and ROMs came from the card. A latch, set at init() and at
    /// load_state(), never per instruction: it fails safe at any restore path
    /// added later. A soft reset keeps it (RAM survives it).
    enum class RamWithheld : uint8_t {
        None,
        CardSession,     ///< the machine holds ROM / NextZXOS bytes from a card
        BootRomRan,      ///< the embedded boot ROM was installed and ran
        StateRestored,   ///< a state not from this session's own rewind ring was loaded
    };
    RamWithheld ram_withheld() const;

    /// A program file the user loaded since RAM was last cleared: where it was,
    /// and its size and mtime at load (what the report checks it against, so a
    /// file edited since is not shipped as the one that ran). No hashing at load.
    struct ProgramFile {
        std::string name;      ///< base name (a file extracted from a zip: the member's)
        std::string path;      ///< absolute
        uint64_t    size  = 0;
        int64_t     mtime = 0; ///< file_time_type ticks
    };
    const std::vector<ProgramFile>& program_files() const { return program_files_; }

    /// One subsystem's `.jns` state document, for a bug report.
    struct StateDocument {
        std::string              subsystem;
        std::string              json;
        std::vector<std::string> content_keys;   ///< keys written through bytes/fifo/log
    };
    /// Describe the machine WHERE IT STANDS, subsystem by subsystem, as the `.jns`
    /// writer does: no advance to a frame boundary (a report taken at a breakpoint
    /// must show that instruction), so the machine is not moved. False and `why`
    /// when a declaration fails.
    bool state_documents(std::vector<StateDocument>& out, std::string& why);

    /// Real-time duration of one emulated frame, in milliseconds. Follows the
    /// current video refresh (50 Hz → ~20.26 ms, 60 Hz → ~17.20 ms). Frontends
    /// pace their frame timer from this so a 60 Hz demo (NR 0x05 bit 2) runs at
    /// 60 fps instead of a hardcoded 50 Hz (GitHub issue #9).
    double frame_period_ms() const {
        return static_cast<double>(timing_.master_cycles_per_frame) * 1000.0 /
               static_cast<double>(MASTER_CLOCK_HZ);
    }

    // -----------------------------------------------------------------------
    // State serialisation (used by RewindBuffer)
    // -----------------------------------------------------------------------

    /// Per-subsystem desync sentinel (Task 60b): save_state writes
    /// `kStateSentinelMagic ^ ordinal` (u32) after every subsystem block;
    /// load_state verifies each one and fails loudly (error log naming the
    /// subsystem + returns false) on mismatch, instead of silently feeding
    /// desynced bytes into every subsystem downstream of an asymmetric
    /// save/load edit. The snapshot byte stream is in-process only (the
    /// rewind ring is its sole consumer); it is never written to disk.
    static constexpr uint32_t kStateSentinelMagic = 0x4A4E5354; // "JNST"

    void save_state(class StateWriter& w) const;

    /// Returns false (and logs an error naming the subsystem) on sentinel
    /// mismatch or out-of-bounds read; the restore is aborted at that point
    /// and the machine state is NOT trustworthy.
    bool load_state(class StateReader& r);

    // ── The ONE field list for the Emulator's OWN scalars (GH #27 S6) ────
    //
    // Design §9.2, §10.1's last row. S3-S5 migrated the thirty-four
    // subsystems; these ~40 fields — `frame_cycle_`, the monotonic T-state
    // clock, the IM2 shadows, the four clip-window write indices, the NextREG
    // appends, the tail latches — are the last un-migrated part of the
    // stream, and they are exactly the ones §10.1 says become NAMED KEYS in a
    // `.jns`, so the append-order chronology they carry today disappears.
    //
    // FIVE methods, not one, and the reason is the stream's own shape: each
    // corresponds to a sentinel-delimited BLOCK, and one `describe_state`
    // cannot put its fields in two blocks (§9.5(2), the precedent
    // `Im2Controller::save_timing` set). The JSON side is free to merge them
    // all into `state/emulator.json`, where they belong logically.
    //
    // What is NOT here, and why, each a named §9.5 exception:
    //   * the monotonic T-state fold, written relative to the FUSE counter
    //     the stream does not carry and re-seated with side effects on the
    //     read side — §9.5(3);
    //   * the CPU `/INT` window pair, same class, in the `int_timing` block;
    //   * the esxDOS handle table (variable-length list) — §9.5(4);
    //   * the `joy_uart` and `multiface` presence flags — §9.5(5).
    void describe_frame_origin(jnext::save::StateDesc& d);
    void describe_state(jnext::save::StateDesc& d);
    void describe_nmi_tail(jnext::save::StateDesc& d);
    void describe_nextreg_appends(jnext::save::StateDesc& d);
    void describe_tail(jnext::save::StateDesc& d);

    /// A SIXTH declaration, and one the binary stream never walks: the four
    /// §9.5 exceptions above, staged into members so they can be DECLARED like
    /// everything else (GH #27 S8, `src/core/emulator_jns.cpp`).
    ///
    /// They are exceptions in the BINARY stream because each is written
    /// relative to something the stream does not carry, or re-seated with side
    /// effects on read. A `.jns` has named keys and no positional chronology,
    /// so in JSON they are ordinary fields — provided the fold and the
    /// re-seating happen OUTSIDE the walk, which is what the `jns_*_` staging
    /// members below are for. `save_jns` fills them, `load_jns` consumes them,
    /// and nothing else touches them.
    void describe_jns_exceptions(jnext::save::StateDesc& d);

    // ── `.jns` whole-machine save and load (GH #27 S8, design §15) ───────

    /// Serialise the whole machine into `out`.
    ///
    /// ALWAYS ADVANCES TO A FRAME BOUNDARY FIRST when one is in flight
    /// (§10.2 P7, owner decision 2026-09-23): there is no refusal path, no
    /// unavailable menu item and no failure mode, and `report.advanced_to_frame_boundary`
    /// says whether it happened so the caller can tell the user once.
    bool save_jns(const jnext::JnsSaveOptions& opt, std::vector<uint8_t>& out,
                  jnext::JnsLoadReport& report, std::string& why);

    /// Restore the whole machine from a `.jns`.
    ///
    /// On refusal returns false with `why` NAMING the offending thing and the
    /// machine LEFT ALONE — every check the container and the manifest can do
    /// runs before a single subsystem is touched. A refusal mid-restore is
    /// still possible (a malformed `state/*.json`), and it is reported the
    /// same way `load_state`'s sentinel mismatch is: the machine is not
    /// trustworthy and the caller must say so.
    bool load_jns(const uint8_t* data, std::size_t len,
                  const jnext::JnsLoadOptions& opt, jnext::JnsLoadReport& report,
                  std::string& why);

    /// Path wrappers over the two above: read/write the file, log the reason,
    /// and apply the `EmulatorConfig` flags (`--snapshot-compression`,
    /// `--snapshot-mode`).
    ///
    /// These are what the DISPATCH SITES call. There are seven of them for
    /// loading (`src/platform/emulator_boot.h:25` and six others), and giving
    /// them a path-taking entry point is what keeps `.jns` a one-line addition
    /// at each rather than a buffer dance repeated seven times.
    bool load_jns_file(const std::string& path, bool tape_realtime = false);
    bool save_jns_file(const std::string& path);

    /// GH #321 — run ONLY the checks `load_jns` does before it touches the
    /// machine (container, manifest, media identity) on the file at `path`.
    /// Touches no machine state. Lets a frontend refuse a bad `.jns` BEFORE
    /// the cold boot a menu load performs.
    bool probe_jns_file(const std::string& path, std::string& why);

    /// What the last `load_jns_file` / `save_jns_file` had to say. The GUI
    /// shows the warnings; §15.2: "it must be visible, not log-only — a user
    /// who ignores a mismatch should have had to ignore it."
    const jnext::JnsLoadReport& last_jns_report() const { return jns_report_; }
    const std::string& last_jns_error() const { return jns_error_; }

    /// The ONE list of subsystems a `.jns` carries, walked by BOTH directions.
    ///
    /// A member template rather than two hand-kept lists, and that is the
    /// whole point: a subsystem added to the save side and forgotten on the
    /// load side is not expressible here. `v(name, obj)` walks `describe_state`;
    /// `v(name, obj, &T::a, &T::b, ...)` walks several declarations into one
    /// member (§9.5(2) — the JSON side is free to merge blocks the binary
    /// stream must keep apart).
    template <typename V> void visit_jns_subsystems(V&& v);

    /// Name of the subsystem whose sentinel failed in the last load_state
    /// (empty if the last load succeeded). Non-empty means the machine is
    /// currently in a torn, partially-restored state after a failed
    /// rewind/step-back (Task 60b) and is NOT safe to resume — the GUI
    /// (Task 60e) uses this to warn before letting the user run again.
    /// The flag is cleared by a hard/soft reset (the recovery path) and is
    /// NOT cleared by merely acknowledging it: acknowledging does not heal
    /// the desync, so the breadcrumb survives until the machine is actually
    /// re-established clean.
    const std::string& last_state_error() const { return last_state_error_; }

    /// Monotonic counter bumped every time a *fresh* corruption is latched
    /// in load_state (Task 60e). Lets the GUI distinguish an incident the
    /// user already acknowledged from a brand-new one that must be
    /// re-confirmed, without clearing last_state_error(). Never decreases.
    uint64_t state_error_generation() const { return state_error_generation_; }

    /// Task 60c — fired at the end of every SUCCESSFUL load_state() (which is
    /// the single funnel for all state restores: step_back, rewind_to_frame,
    /// rewind_to_cycle via RewindBuffer::restore_nearest, and any direct
    /// snapshot load). The host input layer registers a callback here to
    /// re-seed its host-side dispatchers (JoystickDispatcher / MouseDispatcher)
    /// from the just-restored canonical Joystick / KempstonMouse state — those
    /// dispatchers hold their OWN shadow of the connector/wheel/button vector,
    /// so without the resync the next live host event would stomp the restore.
    /// Empty by default (headless / unit tests / SDL builds without a GUI);
    /// invoked only when set. No SDL/Qt type crosses this boundary.
    std::function<void()> on_input_state_restored;

    /// GH #652 - the magic script port's `printf`: a platform hook that
    /// evaluates the line's argument expressions against the debugger facade,
    /// renders the format and writes the bytes to the host's sink (stdout or
    /// a file). jnext_core cannot reach the expression library, so the
    /// frontend installs it (platform/magic_printf.h), and emulator_cold_boot
    /// carries it across the reconstruct. Called inside the port write that
    /// completes the line, so the machine is as it is at that OUT. Returns
    /// false with `error` set when the line failed (nothing printed). Host
    /// side, never serialised; init() does not touch it.
    std::function<bool(const MagicScript::Result& printf_line, std::string& error)> on_magic_printf;

    /// Access the rewind buffer (may be null if disabled).
    RewindBuffer* rewind_buffer() { return rewind_buffer_.get(); }
    const RewindBuffer* rewind_buffer() const { return rewind_buffer_.get(); }

    /// True if snapshot-taking is active (can be toggled without freeing the buffer).
    bool rewind_enabled() const { return rewind_enabled_; }
    /// The choice is recorded in config() and survives a program load and a
    /// reset (GH #400).
    void set_rewind_enabled(bool v) { rewind_enabled_ = v; config_.rewind_paused = !v; }

    /// Resize (or create/destroy) the rewind buffer at runtime.
    /// Clears all existing snapshots. frames=0 disables rewind.
    /// The size is recorded in config() and survives a load and a reset.
    void resize_rewind_buffer(int frames);

    /// True if replay_mode is active (suppresses audio/video during fast-forward).
    bool replay_mode() const { return replay_mode_; }
    void set_replay_mode(bool v) { replay_mode_ = v; refresh_audio_divert_(); refresh_tape_capture_live(); refresh_mic_final_(); }

    /// GH #536 - the debugger's mixer source tap: not owned (the Debugger's), NOT machine state, never
    /// saved or reset (like the mute masks). Installing one routes the audio path through a cold
    /// out-of-line span (`audio_divert_`, below); nullptr restores the untapped path.
    void set_audio_scope_tap(AudioSourceTap* t) {
        const bool changed = t != audio_scope_tap_;
        audio_scope_tap_ = t;
        refresh_audio_divert_();
        // GH #539: the stems read the per-chip hardware values the cold mix recompute latches. A NEW tap
        // starts its sample afresh, aligned with the mixer's (see Emulator::init()); re-installing the SAME
        // one (the backend does, after an in-place load) must keep its partial sample or one frame is lost.
        turbosound_.set_hw_chip_latch(t && t->stems);
        if (t && changed) t->clear_partial();
    }
    const AudioSourceTap* audio_scope_tap() const { return audio_scope_tap_; }

    /// Task 27 C6 — frontend render hint. When the frontend knows nobody will
    /// consume the framebuffer produced by the NEXT run_frame() (the Qt GUI
    /// at --speed 400 emulates 200 frames/s while the display presents
    /// ~50-60; both GUI frontends' non-final frames of a multi-frame tick are
    /// superseded before any paint — see platform/render_policy.h), it may
    /// clear this to skip the end-of-frame compositing pass.
    /// It is a HINT, not a command: run_frame() still renders regardless when
    /// a consumer the frontend cannot see needs the frame — video recording
    /// (capture_frame() reads the framebuffer immediately after render) or an
    /// active debugger (panels/pause display read it). Default TRUE: headless
    /// (including --benchmark, which must measure the real render workload)
    /// never touches this and keeps rendering every frame.
    bool render_enabled() const { return render_enabled_; }
    void set_render_enabled(bool v) { render_enabled_ = v; }

    /// Logical frame counter (incremented each run_frame()).
    uint32_t frame_num() const { return frame_num_; }

    // -----------------------------------------------------------------------
    // Rewind / backwards execution
    // -----------------------------------------------------------------------

    /// Rewind to the nearest snapshot at or before target_cycle, then silently
    /// fast-forward to that exact cycle. Pauses the debugger at the target.
    /// Returns the cycle actually reached (may differ if the trace doesn't
    /// contain target_cycle exactly — lands on the nearest instruction boundary).
    /// Returns UINT64_MAX if the rewind buffer is empty or disabled, or if the
    /// replay would cross a debugger change (RewindBuffer::replay_crosses_mutation(),
    /// §4.2a) — refused, logged, nothing restored, and the debugger paused.
    uint64_t rewind_to_cycle(uint64_t target_cycle);

    /// Step back N instructions using the TraceLog for target-cycle lookup.
    /// Requires TraceLog to be enabled.  Returns true on success; false, with
    /// nothing changed, when the replay would cross a debugger change (§4.2a).
    bool step_back(int n = 1);

    /// Rewind to the start of frame frame_num (must be in the rewind buffer).
    /// Returns true on success.
    bool rewind_to_frame(uint32_t frame_num);

    /// True — with the refusal logged, naming `what` — while an RZX recording
    /// is being made or played: rewind_to_cycle(), step_back() and
    /// rewind_to_frame() refuse then, because a recording cannot replay a
    /// rewound history and a playback does not rewind with the machine.
    bool rzx_blocks_rewind(const char* what) const;

    /// The frame whose recorded history the LAST step_back() / rewind_to_cycle()
    /// call refused to replay across a debugger change (§4.2a), or empty if that
    /// call was not refused for it. Read by the debugger backend to tell its
    /// clients why.
    std::optional<uint32_t> last_rewind_crossing_frame() const { return rewind_crossing_frame_; }

    /// Port 0xFF read mux (VHDL zxnext.vhd:2813) — Timex register when
    /// NR 0x08 b2 + NR 0x82 b0 are set, else the ULA floating bus in
    /// 48K/128K timing (byte being fetched from VRAM at this T-state),
    /// else 0xFF (border / +3 / Pentagon / Next timing). Registered as
    /// the READ handler of the LSB-only 0x00FF port decode (zxnext.vhd:
    /// 2583) — GH #109: NOT a default for unmatched ports; those return
    /// 0xFF per zxnext.vhd:1877.
    uint8_t floating_bus_read() const;

    /// G46(b) #102 session 3 probe (env-gated, zero cost when unset): log
    /// every port read served by PortDispatch's DEFAULT (no handler
    /// matched) path — PC, port, returned value, frame. Frame number is
    /// supplied by the caller once per frame via set_g46b_port_trace_frame()
    /// since Emulator has no frame counter of its own.
    void set_g46b_port_trace(std::FILE* f) { g46b_port_trace_file_ = f; }
    void set_g46b_port_trace_frame(long frame) { g46b_port_trace_frame_ = frame; }

    /// VHDL-faithful `ula_floating_bus` active-arm helper (zxula.vhd:573).
    /// Computes the VRAM byte the ULA is fetching at the current raster
    /// position when `border_active_ula='0' AND floating_bus_en='1'`.
    /// Returns true and writes the byte into @p out_byte when the active
    /// arm fires; returns false otherwise (caller picks the fallback —
    /// `i_p3_floating_bus` for +3, X"FF" for 48K/128K). Verify9-memory
    /// class-(c) → class-(a) fix (+3 floating-bus active-display path):
    /// previously the +3 0x0FFD handler unconditionally returned the
    /// contended-CPU latch (border arm), missing the active-display
    /// VRAM byte path. This helper exposes the active arm so both port
    /// 0xFF (48K/128K) and port 0x0FFD (+3) can share the decode.
    bool ula_floating_bus_active_arm(uint8_t& out_byte) const;

    // ══════════════════════════════════════════════════════════════════════
    // === TEST-ONLY ACCESSORS (UI code must NOT call these) ==============
    //
    // Phase 2 Agent I (NR 0x06 bits 3/4 AND-gate → NMI) uses these to
    // inject signals that originate OUTSIDE the Input subsystem:
    //   - hotkey_m1 / hotkey_drive : F9 / F10 host keys (driven by the
    //     SDL event loop in production; host-key handling lives outside
    //     the current Input subsystem scope).
    //   - sw_nmi_mf / sw_nmi_divmmc : software-NMI generators strobed
    //     by NR 0x02 writes, routed to the Multiface and DivMMC NMI
    //     consumers. The NMI source/edge generator itself is not yet
    //     implemented (see memory/project_nmi_fragmented_status.md);
    //     these injects let Agent I write the NR 0x06 AND-gate tests
    //     without first building the full NMI fabric.
    //
    // Phase 2 Agent I (2026-04-21): the inject setters now feed the NMI
    // AND-gate evaluators below; the gates also depend on NR 0x06 bits
    // 3/4 (`nr_06_button_m1_nmi_en` / `nr_06_button_drive_nmi_en`),
    // which are stored from the existing NR 0x06 write handler in
    // emulator.cpp.
    // ══════════════════════════════════════════════════════════════════════
    void inject_hotkey_m1(bool on)        { test_hotkey_m1_    = on; }
    void inject_hotkey_drive(bool on)     { test_hotkey_drive_ = on; }
    void inject_sw_nmi_mf(bool on)        { test_sw_nmi_mf_    = on; }
    void inject_sw_nmi_divmmc(bool on)    { test_sw_nmi_dmmc_  = on; }

    /// G163 — Test observable: count of production line-interrupt
    /// callback fires since `reset_line_int_fire_count()` was last
    /// called. Each non-superseded `EventType::CPU_INT` lambda from
    /// `reschedule_line_interrupt()` increments this exactly once.
    /// Used by `videotiming_test` VT-G163-* rows to verify the
    /// dynamic-rescheduling fix; see also `KNOWN-FUNCTIONALITY-GAPS`
    /// G163 entry.
    uint64_t line_int_fire_count() const { return line_int_fire_count_; }
    void reset_line_int_fire_count() { line_int_fire_count_ = 0; }

    /// V20R-CPU-NIT-01 — Test accessors for the Pass-20 falling-edge
    /// shadow used by the pulse-mode CPU /INT poll (emulator.cpp line
    /// ~5791). Saved/loaded by `Emulator::{save,load}_state` so a
    /// snapshot taken mid-pulse round-trips faithfully. Used by the
    /// V20R-CPU-NIT-01-PREV-PULSE-PERSIST regression to assert the
    /// shadow survives save/load. The setter is test-only: it is the
    /// minimum interface required to drive `prev_pulse_int_n_` to a
    /// non-default value without depending on the precise tick window
    /// where the V20 poll's falling-edge happens to fire mid-frame.
    bool prev_pulse_int_n_for_test() const { return prev_pulse_int_n_; }
    void set_prev_pulse_int_n_for_test(bool v) { prev_pulse_int_n_ = v; }

    /// GH #452 - A/B switches for the cycle-batching optimisations (the HALT
    /// repeat batch and the Copper unmet-WAIT skip). Both default ON; a test
    /// turns one off to run the unbatched path, the oracle the equivalence
    /// suites (`halt_batch_equiv_test`, `halt_batch_corpus_1..8_test`) compare
    /// against, frame by frame. Not a user setting (no CLI flag, no config
    /// key), not machine state (never saved). The counters say how much each
    /// optimisation engaged: HALT repeats absorbed into a batched slot, and
    /// Copper master cycles skipped, since the Emulator was built.
    void set_cycle_batching_for_test(bool halt, bool copper, bool poll = true) {
        batch_halt_enabled_ = halt;
        batch_copper_enabled_ = copper;
        batch_poll_enabled_ = poll;
        if (!poll) poll_stop_();
    }
    uint64_t halt_repeats_batched_for_test() const { return halt_repeats_batched_; }
    /// GH #496 - raster-poll passes absorbed into batched windows since the Emulator was built.
    uint64_t poll_passes_batched_for_test() const { return poll_passes_batched_; }
    bool batch_poll_enabled() const { return batch_poll_enabled_; }
    /// GH #489 - how many slots predicted the fetch space for the call-stack tracker: only a slot
    /// that may accept an interrupt (an NMI pending, or an INT pending with IFF1 set).
    uint64_t call_stack_predictions_for_test() const { return call_stack_predictions_; }
    /// GH #452 stage 4 - of those, the repeats absorbed while the DMA sat in its burst prescaler wait,
    /// and while the IM2 fabric was in hardware mode: what a row reads to know a batch engaged THERE.
    uint64_t halt_repeats_batched_dma_wait_for_test() const { return halt_repeats_batched_dma_wait_; }
    uint64_t halt_repeats_batched_hw_mode_for_test() const { return halt_repeats_batched_hw_mode_; }
    uint64_t copper_cycles_skipped_for_test() const { return copper_cycles_skipped_; }

    // ══════════════════════════════════════════════════════════════════════
    // Host hotkey dispatchers — VHDL `hotkey_m1` / `hotkey_drive` /
    // `hotkey_soft_reset` / `hotkey_hard_reset` (zxnext.vhd:6340-6371,
    // 2089-2091). These translate the GUI-side F1/F4/F9/F10 key edges
    // into the corresponding NmiSource / Emulator-reset paths and are
    // the single seam between gui/main_window.cpp F-key handlers and
    // the emulation core. (G152 closure.)
    // ══════════════════════════════════════════════════════════════════════

    /// F9 — VHDL `hotkey_m1` edge pulse. Asserts the Multiface NMI
    /// producer for one tick; subject to NR 0x06 bit 3
    /// (`button_m1_nmi_en`) gate per VHDL:2090.
    void on_hotkey_f9_mf_nmi();

    /// F10 — VHDL `hotkey_drive` edge pulse. Asserts the DivMMC NMI
    /// producer for one tick; subject to NR 0x06 bit 4
    /// (`button_drive_nmi_en`) gate per VHDL:2091. VHDL further gates
    /// this on `port_divmmc_io_en` (NR 0x83 bit 0); we honour that
    /// gate at the dispatcher (early-return when the DivMMC port is
    /// disabled).
    void on_hotkey_f10_divmmc_nmi();

    /// F4 — VHDL `hotkey_soft_reset` edge pulse. Strobes the
    /// `nr_02_soft_reset` path per VHDL:6370 (advances reset_type FSM
    /// and triggers `Emulator::soft_reset()`). VHDL gates this on NOT
    /// `nr_03_config_mode`; we honour that gate here.
    void on_hotkey_f4_soft_reset();

    /// F1 — VHDL `hotkey_hard_reset` edge pulse (VHDL:6371). Records a
    /// hard-reset request (request_hard_reset()); the frontend performs it
    /// as a power-on cold boot between frames. (No config_mode gate — hard
    /// reset is unconditional.)
    void on_hotkey_f1_hard_reset();

    // ── NMI AND-gate combinational outputs (test-only readout) ────────────
    //
    // VHDL zxnext.vhd:2090-2091 (combinational, no clock):
    //   nmi_assert_mf     <= '1' when (hotkey_m1   = '1' or nmi_sw_gen_mf     = '1')
    //                                  and nr_06_button_m1_nmi_en    = '1' else '0';
    //   nmi_assert_divmmc <= '1' when (hotkey_drive = '1' or nmi_sw_gen_divmmc = '1')
    //                                  and nr_06_button_drive_nmi_en = '1' else '0';
    //
    // These accessors expose ONLY the gate combinational result. They do
    // NOT fire the Z80 /NMI line — the NMI source/edge generator and the
    // downstream nmi_state machine (zxnext.vhd:2095-2150) are still
    // unwired (see memory/project_nmi_fragmented_status.md). When that
    // fabric is built it will subscribe to these same gate signals.
    bool nmi_assert_mf() const {
        return (test_hotkey_m1_    || test_sw_nmi_mf_)   && nr_06_button_m1_nmi_en_;
    }
    bool nmi_assert_divmmc() const {
        return (test_hotkey_drive_ || test_sw_nmi_dmmc_) && nr_06_button_drive_nmi_en_;
    }

    /// V16-NMP-02 (Pass-16 verify-audit fix): effective `internal_port_enable`
    /// byte for one of the NR 0x82..0x85 enable registers, AND-masked with
    /// the corresponding NR 0x86..0x89 bus-port enable when
    /// `expbus_eff_en = 1` (NR 0x80 bit 7). Mirrors the VHDL formula at
    /// `zxnext.vhd:2392-2393`:
    ///   internal_port_enable <= (nr_85 & nr_84 & nr_83 & nr_82) when
    ///                           expbus_eff_en='0' else
    ///                           ((nr_89 AND nr_85) & (nr_88 AND nr_84) &
    ///                            (nr_87 AND nr_83) & (nr_86 AND nr_82));
    /// `reg` must be one of 0x82, 0x83, 0x84, 0x85; any other value
    /// returns the raw cached byte unchanged. Pre-fix (and historically),
    /// every port-decode gate consulted `nextreg_.cached(0x82..0x85)`
    /// directly, ignoring the bus-port enable AND-mask.
    uint8_t effective_internal_port_enable(uint8_t reg) const;

    /// V16-NMP-02: re-push the persistent shadow of every effective
    /// port-decode gate that downstream subsystems hold a copy of
    /// (Contention's port_7ffd_io_en + port_ulap_io_en, DivMmc's
    /// port_io_enable, Multiface's enable). Called from NR 0x80,
    /// NR 0x82-0x85, and NR 0x86-0x89 write handlers so any change to
    /// the AND-formula's inputs immediately re-propagates.
    ///
    /// `override_reg` / `override_val`: when an NR 0x82-0x85 / 0x86-0x89
    /// write handler runs, the byte being written is NOT yet in
    /// `nextreg_.cached(reg)` — NextReg::write writes the cache from
    /// the handler's return value AFTER the handler returns. To let
    /// the helper see the in-flight write, pass `(reg, val)`; the
    /// helper substitutes `val` for the cached byte at `reg`. Pass
    /// `override_reg = 0xFF` (any non-NR-byte) to use the cache verbatim.
    void propagate_effective_port_enables(uint8_t override_reg = 0xFF,
                                          uint8_t override_val = 0);

    /// V16-NMP-02: same as `effective_internal_port_enable(reg)` but with
    /// an in-flight override for the cache at `override_reg`. The
    /// override applies only when `reg == override_reg` (the
    /// internal-port byte being written) or `reg+4 == override_reg`
    /// (the bus-port byte being written).
    uint8_t effective_internal_port_enable(uint8_t reg,
                                           uint8_t override_reg,
                                           uint8_t override_val) const;

    // Read-back of NR 0x06 bits 3/4 for tests that want to assert the
    // store-side of the NextReg write path independently of the gate.
    bool nr_06_button_m1_nmi_en()    const { return nr_06_button_m1_nmi_en_; }
    bool nr_06_button_drive_nmi_en() const { return nr_06_button_drive_nmi_en_; }

    // ── Audio-side NextREG readbacks (test integration harness) ─────────
    //
    // Observables behind the NR 0x06 / NR 0x08 audio bits that VHDL
    // zxnext.vhd:5163, :5178-5182, :6436 store as standalone signals.
    // Exposed here so audio_nextreg_test can observe the post-write state
    // without reaching into private fields.

    /// The master cycle of the playing tape's last edge (test readout, GH #550).
    uint64_t tape_edge_master() const { return tape_edge_master_; }

    /// NR 0x06 bit 6 — `nr_06_internal_speaker_beep` (VHDL zxnext.vhd:5163).
    bool nr_06_internal_speaker_beep() const { return nr_06_internal_speaker_beep_; }

    /// NR 0x08 bit 3 — `nr_08_dac_en` (VHDL zxnext.vhd:5179, :6436).
    /// Gates the Soundrive DAC port-write path; controls dac_.reset on low.
    bool dac_enabled() const { return dac_enabled_; }

    /// NR 0x08 bits 5..0 stored mirror, per VHDL zxnext.vhd:5906 read-back.
    ///   bit 5 = nr_08_psg_stereo_mode
    ///   bit 4 = nr_08_internal_speaker_en
    ///   bit 3 = nr_08_dac_en
    ///   bit 2 = nr_08_port_ff_rd_en
    ///   bit 1 = nr_08_psg_turbosound_en
    ///   bit 0 = nr_08_keyboard_issue2
    uint8_t nr_08_stored_low() const { return nr_08_stored_low_; }

    /// VHDL zxnext.vhd:3610-3635 `port_ff_reg`. Single store fed by four
    /// writers (port 0xFF, NR 0x69 b5:0, NR 0x22 b2, NR 0xC4 b0 inverted).
    /// Bits 2:0 = Timex screen mode (zxula.vhd:191); bits 5:3 = HI_RES
    /// paper colour (zxula.vhd:419); bit 6 = port_ff_interrupt_disable.
    uint8_t port_ff_reg() const { return port_ff_reg_; }

    /// Composite VHDL signal `beep_spkr_excl` (zxnext.vhd:6504) —
    ///   beep_spkr_excl <= nr_06_internal_speaker_beep AND
    ///                     nr_08_internal_speaker_en.
    /// Feeds `audio_mixer.exc_i` which silences EAR/MIC in the mixer.
    bool beep_spkr_excl() const {
        return nr_06_internal_speaker_beep_ && ((nr_08_stored_low_ & 0x10) != 0);
    }

    // ══════════════════════════════════════════════════════════════════════
    // Test-only: Raspberry Pi I2C bus 1 input injection.
    //
    // Per zxnext.vhd:3259, 3266, the Pi I2C bus 1 drives pi_i2c1_scl /
    // pi_i2c1_sda which are AND-ed into the SCL/SDA read values. Defaults are
    // released (1), matching the VHDL open-drain pull-up semantics: the
    // AND-gate is a no-op until a test pulls a line low.
    //
    // Task 3 UART+I2C Phase 1 scaffold — Wave E I2C-11 test uses this hook to
    // verify the VHDL AND-gate wiring end-to-end through the Emulator-level
    // public surface.
    // ══════════════════════════════════════════════════════════════════════
    void inject_pi_i2c1(bool scl, bool sda) {
        i2c_.set_pi_i2c1_scl(scl);
        i2c_.set_pi_i2c1_sda(sda);
    }

    // ══════════════════════════════════════════════════════════════════════
    // Joystick UART-RX injection (NR 0x0B iomode UART multiplex)
    //
    // Models the VHDL top-level RX mux at zxnext.vhd:3340-3341:
    //   uart0_rx <= joy_uart_rx when joy_iomode_uart_en='1'
    //               and nr_0b_joy_iomode_0='0' else i_UART0_RX;
    //   uart1_rx <= joy_uart_rx when joy_iomode_uart_en='1'
    //               and nr_0b_joy_iomode_0='1' else pi_uart_rx;
    //
    // The enable is `joy_iomode_uart_en`, which is NR 0x0B bit 7 AND bit 5
    // (zxnext.vhd:3537) — NOT bit 7 alone. Bit 0 (iomode_0) then selects
    // WHICH channel receives the joystick feed: 0 => UART 0 (ESP path
    // shadowed), 1 => UART 1 (Pi path shadowed). With the mux off, the
    // physical ESP/Pi pins remain the sole RX drivers (surfaced in jnext via
    // `uart().inject_rx`) and this injection path is a no-op.
    //
    // GH #251 fixed the enable: it read `iomode_en()` (bit 7 alone), two lines
    // below the method that already got it right, so mode "00" and "01" — pin 7
    // static and pin 7 CTC-toggled, neither of which routes a UART anywhere —
    // both accepted joystick serial bytes.
    //
    // `byte` is a byte that has ALREADY arrived on the post-mux `joy_uart_rx`
    // line, so the CONNECTOR selection (NR 0x0B bit 4, zxnext.vhd:3538) is the
    // caller's to apply: it is a property of which socket the cable is in, not
    // of this mux. `JoyUartSource`'s sink in setup_joy_uart_source() does it.
    // ══════════════════════════════════════════════════════════════════════
    void inject_joy_uart_rx(uint8_t byte) {
        if (!iomode_.joy_uart_en()) return;          // VHDL:3537 — bit 7 AND bit 5
        const int ch = iomode_.iomode_0() ? 1 : 0;   // VHDL:3340-3341
        uart_.inject_rx(ch, byte);
    }

    /// The joystick-connector serial source attached by `--joy-uart-rx`, or
    /// nullptr. Exposed so a bench can read back how much of the stream
    /// actually reached the guest.
    const JoyUartSource* joy_uart_source() const { return joy_uart_source_.get(); }

    /// The LIVE joystick-connector cable attached by `--joy-uart-fifo` /
    /// `--joy-uart-pty` (GH #252), or nullptr. Exposed so a bench can read back
    /// how much of each direction actually crossed the mux.
    const JoyUartLink* joy_uart_link() const { return joy_uart_link_.get(); }
    JoyUartLink*       joy_uart_link()       { return joy_uart_link_.get(); }

    /// The LIVE Raspberry Pi serial link on UART 1 — NextPi (`--nextpi`) —
    /// or nullptr. Exposed so a bench can read back how much
    /// of each direction crossed the NR 0xA0 GPIO gate.
    const PiUartDevice* pi_uart() const { return pi_uart_.get(); }

    /// True while NR 0xA0 connects UART 1 to the Pi: bit 4 and bit 5 both set,
    /// i.e. UART 1 on GPIO 14/15 with RX and TX crossed for a Pi rather than a
    /// HAT (NR 0xA0 fan-out, zxnext.vhd:2278-2281). The value NextPi's tools write is 0x30.
    bool pi_uart_connected() const { return (nr_a0_pi_peripheral_en_ & 0x30) == 0x30; }

private:
    /// GH #323 — the machine a program/snapshot load must run on: when `want`
    /// is not the running machine, end a running RZX recording first (its file
    /// would otherwise name the wrong machine), log the switch and set
    /// `config_.type`; the caller's init(config_) then builds it. Shared by
    /// load_sna/szx/z80 and load_jns. Does nothing when `want` already runs.
    void switch_machine_for_load_(MachineType want, const std::string& what);

    /// GH #323 — the machine of the `ext` ("sna"/"szx"/"z80") snapshot `path` (snapshot_machine.h)
    /// and the switch to it. False, with the reason logged, when jnext cannot
    /// run that machine: the caller returns false BEFORE touching anything.
    bool switch_to_snapshot_machine_(const std::string& path, const char* ext);

    // Task 79 — recompute the Keyboard cursor-key target from joy_source_:
    // the connector (0/1) whose source is CursorKeys, or -1 for none.
    void update_cursor_key_target();

    // Canonical 640×256 ARGB framebuffer (G104). Vertical 2× scaling for
    // square-pixel display (640×512) is applied at the GUI/screenshot layer
    // (Phase 7).
    static constexpr int FRAMEBUFFER_WIDTH  = 640;
    static constexpr int FRAMEBUFFER_HEIGHT = 256;
    static constexpr int FRAMEBUFFER_PIXELS = FRAMEBUFFER_WIDTH * FRAMEBUFFER_HEIGHT;

    EmulatorConfig config_;
    // GH #540 - --no-sdcard's ROM watch: armed by init() in that mode, cleared
    // by the first fetch from a ROM (rom_fetch_watch_step_(), from the one
    // execute() site). The previous slot's kind tells IM 1 and NMI apart from
    // a jump to the same address.
    bool             rom_fetch_watch_ = false;
    Z80Cpu::SlotKind rom_watch_previous_slot_ = Z80Cpu::SlotKind::Other;
    std::string      rom_fetch_report_;
    void rom_fetch_watch_step_(uint16_t pc, bool fetched);
    bool refuse_nmi_without_card_(const char* button) const;
    // Host-side state used by --esxdos-stub and direct extended-NEX loading.
    std::string nex_load_request_;
    std::optional<SdCardChange> sd_card_change_request_;   // GH #93
    std::string active_nex_path_;
    std::string esxdos_stub_filename_;
    std::vector<uint8_t> esxdos_stub_file_;
    std::size_t esxdos_stub_file_pos_ = 0;
    uint8_t esxdos_stub_handle_ = 1;
    bool esxdos_stub_file_open_ = false;
    bool esxdos_stub_file_write_ = false;
    std::function<bool(uint8_t, Z80Registers&)> esxdos_bridge_handler_;
    // GH #250 — a directly loaded NEX is running: answer its RST $08 esxDOS
    // calls even without --esxdos-stub. Set by load_nex(), cleared by
    // init() (so by soft_reset() and every re-initialising load too).
    // load_tap()/load_tzx()/load_wav() deliberately
    // leave it alone: they attach tape media to the running machine without
    // resetting it, so a NEX still running keeps its stand-in.
    bool direct_nex_esxdos_ = false;
    ExtendedNexHost extended_nex_host_;
    // GH #556 — block streaming of the host directory's files (DISK_FILEMAP,
    // DISK_STRMSTART, DISK_STRMEND); same lifetime as the bridge above.
    HostFileStreams host_streams_;
    // GH #31 — --esxdos-stub-root. Inactive unless a root was configured.
    EsxdosHostFs    esxdos_hostfs_;
    MachineTiming  timing_;          // per-machine timing from VHDL
    Clock          clock_;
    Scheduler      scheduler_;
    // GH #265 — the ULA frame and line interrupt requests, kept apart from
    // scheduler_ so a read or write inside an instruction can fire the ones
    // due by its bus cycle (sync_io_devices_to()) without also running the
    // SCANLINE/VSYNC rendering events. Drained together with scheduler_
    // (run_scheduled_until()).
    Scheduler      irq_scheduler_;

    // Subsystem members — declaration order matters for initializer list:
    // ram_ and rom_ must come before mmu_, and mmu_+port_ before cpu_.
    Ram            ram_;
    Rom            rom_;
    Mmu            mmu_;
    PortDispatch   port_;
    NextReg        nextreg_;
    Z80Cpu          cpu_;
    Im2Controller   im2_;
    ContentionModel contention_;
    VideoTiming     video_timing_;
    PaletteManager  palette_;
    Layer2          layer2_;
    SpriteEngine    sprites_;
    Tilemap         tilemap_;
    Copper          copper_;
    Ctc             ctc_;
    Dma             dma_;
    SpiMaster       spi_;
    I2cController   i2c_;
    I2cRtc          rtc_;
    Uart            uart_;

    // ── Emulated ESP-01 on UART 0 (GH #25 branch 4) ──────────────────────
    //
    // DECLARATION ORDER IS THE LIFETIME CONTRACT, and it is load-bearing three
    // times over. Members are destroyed in REVERSE declaration order, so:
    //
    //   esp_adapter_    dies FIRST  -> clears the ESP's ByteSink, which
    //                                  captured `this`, before the ESP can
    //                                  call it again.
    //   esp_device_     dies SECOND -> ~ThreadedEsp JOINS the worker, so no
    //                                  thread survives into anything below.
    //   esp_resolver_   dies THIRD  -> the wrapper drove it too (GH #154); a
    //                                  DNS lookup is socket work, so it has the
    //                                  same obligation as the other two.
    //   esp_listener_   dies FOURTH -> the wrapper drove it too (GH #210), so
    //                                  it carries the transport's obligation:
    //                                  outlive the thing that polls it.
    //   esp_transport_  dies FIFTH  -> the transport outlived the wrapper that
    //                                  was driving it, as esp_threaded.h
    //                                  requires.
    //   esp_events_     dies LAST   -> the transport AND the resolver wrote
    //                                  into it from the worker; it must outlive
    //                                  all of them.
    //
    // ...and ALL of them die before `uart_`, which is declared above, so the
    // RxSink capturing `&uart_` can never be called against a dead UART.
    //
    // WHY THE ESP LIVES IN `Emulator` AT ALL rather than in a frontend. A cold
    // boot is `emu.~Emulator(); new (&emu) Emulator();` — placement-new at the
    // SAME address (platform/emulator_boot.h). A worker thread that survived
    // that would service a core whose sink points into the NEWLY BOOTED
    // machine: silent corruption, not a crash, invisible to every sanitiser
    // (uart_device.h documents the same hazard for the RxSink). Owning the ESP
    // here makes the join part of `~Emulator()` itself, so the hazard cannot
    // exist — and none of the three frontends can get it wrong, which is the
    // failure mode `ColdBootHooks` was created to stop repeating.
    //
    // The other side of that coin, stated rather than hidden: a hard reset
    // therefore POWER-CYCLES the emulated ESP, dropping any live connection.
    // Real hardware resets the ESP only from NR 0x02 bit 7 (design doc §4.2),
    // so this is a modelling consequence of Task 70's whole-machine cold boot,
    // not an ESP decision. A soft reset does NOT rebuild it (see setup_esp()).
    std::unique_ptr<EspConnectionLog>   esp_events_;
    std::unique_ptr<esp::EspTransport>  esp_transport_;
    /// GH #210. Null when the configured listen address would not parse, which
    /// makes `AT+CIPSERVER` answer ERROR — see setup_esp().
    std::unique_ptr<esp::EspListener>   esp_listener_;
    /// GH #154. Always built when the ESP is enabled; `AT+CIPDOMAIN` answers
    /// ERROR without it. Gated by the SAME `--esp-allow` list as the transport.
    std::unique_ptr<esp::EspResolver>   esp_resolver_;
    /// GH #154 (owner Q6). Always built when the ESP is enabled; `AT+PING`
    /// answers `+timeout`/`ERROR` without a usable platform `ping`.
    std::unique_ptr<esp::EspPinger>     esp_pinger_;
    /// GH #154 (owner Q7). Always built when the ESP is enabled.
    std::unique_ptr<esp::EspSntpClient> esp_sntp_;
    std::unique_ptr<esp::ThreadedEsp>   esp_device_;
    std::unique_ptr<EspUartAdapter>     esp_adapter_;
    /// One-shot latch for esp_note_transport_fault(); see its header comment.
    bool esp_fault_reported_ = false;

    // GH #251 — the joystick-connector serial source (`--joy-uart-rx`). Owned
    // here for the same reason the ESP is: it holds a sink that captures
    // `this`, and a cold boot placement-news a new Emulator at the SAME address
    // (uart_device.h), so anything the frontend owned would silently start
    // feeding the newly booted machine. Built in setup_joy_uart_source() from
    // the config, which `init()` runs, so a cold boot rebuilds it — and, like a
    // real cable being unplugged and plugged back in, restarts the stream.
    std::unique_ptr<JoyUartSource> joy_uart_source_;
    /// One-shot latch for the "the whole stream arrived and the guest heard
    /// none of it" warning. The silent no-op is the failure this feature has to
    /// make impossible, so exhaustion with `delivered() == 0` is reported.
    bool joy_uart_silence_reported_ = false;

    // GH #252 — the LIVE bidirectional cable. Owned here for exactly the
    // reasons joy_uart_source_ is (its sink captures `this`, and a cold boot
    // placement-news a new Emulator at the same address), with one addition: it
    // holds host file descriptors, so rebuilding it on a cold boot is also what
    // re-establishes the endpoint rather than leaving a descriptor pointing at
    // a machine that no longer exists.
    std::unique_ptr<JoyUartLink> joy_uart_link_;
    /// One-shot latch for the endpoint-fault warning; see JoyUartLink::faults.
    bool joy_uart_link_fault_reported_ = false;

    // The LIVE Raspberry Pi serial link on UART 1 (NextPi, `--nextpi`). Owned here
    // for the joystick cable's reasons — host descriptors, and a cold boot
    // placement-news a new Emulator at the same address, so rebuilding it is
    // what re-binds its sink — and declared after `uart_`, so it dies first and
    // the sink capturing `&uart_` can never outlive the UART.
    std::unique_ptr<PiUartDevice> pi_uart_;
    /// One-shot latches: endpoint fault, and traffic lost to a closed NR 0xA0.
    bool pi_uart_fault_reported_ = false;
    bool pi_uart_gate_reported_  = false;
    bool pi_uart_line_reported_  = false;
    /// feed_pi_audio: the PiAudio::underruns() count already seen, so each
    /// tape-mode underrun is logged once.
    uint64_t pi_audio_underruns_seen_ = 0;

    DivMmc          divmmc_;
    Multiface       multiface_;   // Wave 1 B1 (TASK-8-MULTIFACE-PLAN.md).
    NmiSource       nmi_source_;  // Phase 1 scaffold (TASK-NMI-SOURCE-PIPELINE-PLAN).

    // NR 0xD8 bit 0 — `nr_d8_io_trap_fdc_en` (VHDL zxnext.vhd:1263).
    // Gates the port 0x2FFD / 0x3FFD trap decode that strobes the
    // Multiface NMI path via `nmi_gen_iotrap` (VHDL:2598-2602, 3835).
    // Power-on default '0' per VHDL:5107.
    bool nr_d8_io_trap_fdc_en_ = false;

    // VHDL zxnext.vhd:2164 — `nmi_accept_cause = '1' when nmi_state =
    // S_NMI_IDLE OR nmi_state = S_NMI_FETCH else '0'`.
    // Pass-3 verify-audit (Task 2) helper: gates iotrap event capture
    // into `nr_da_iotrap_cause_` (VHDL:3871) and `nr_d9_iotrap_write_`
    // (VHDL:3892). While the FSM is in HOLD or END, an iotrap event
    // must NOT update either field.
    bool nmi_accept_cause_() const {
        const auto s = nmi_source_.state();
        return s == NmiSource::State::Idle || s == NmiSource::State::Fetch;
    }

    // NR 0xD9 — `nr_d9_iotrap_write` (VHDL zxnext.vhd:1264, 3887-3898).
    // Captures the CPU write byte that triggered an IO trap on
    // port_3ffd_wr (the VHDL clause `nr_d9_iotrap_write <= cpu_do`
    // when `port_3ffd_wr = '1' AND nmi_accept_cause = '1'`). Also
    // accepts direct firmware writes via NR 0xD9 (`nr_d9_we`,
    // VHDL:4901, :3894-3895). Reset value '0' (VHDL:3891).
    uint8_t nr_d9_iotrap_write_ = 0;

    // NR 0xDA — `nr_da_iotrap_cause` (VHDL zxnext.vhd:1265, 3866-3883).
    // 2-bit encoding of which FDC port event triggered the most
    // recent IO trap:
    //   "01" = port_2ffd READ
    //   "10" = port_3ffd READ
    //   "11" = port_3ffd WRITE
    // Read-only from NR 0xDA itself (VHDL:5645-5646 commented out).
    // Cleared by NR 0x02 write with bit 4 = 0 (VHDL:3879-3880).
    // Reset value '0' (VHDL:3870).
    uint8_t nr_da_iotrap_cause_ = 0;

    // NR 0x02 bit 7 — `nr_02_bus_reset` (VHDL zxnext.vhd:1095, :5119, :1579).
    // Captured from NR 0x02 writes verbatim (`nr_02_bus_reset <= nr_wr_dat(7)`)
    // and surfaced verbatim on NR 0x02 readback bit 7. Drives the FPGA's
    // `o_RESET_PERIPHERAL` output (line 1579) — peripheral / ESP / expansion-
    // bus reset signal not modelled in jnext. The signal has NO reset clause
    // anywhere in zxnext.vhd, so the latch survives the `reset` flip-flop
    // domain (a soft reset) — only the signal initializer at line 1095 sets
    // it to '0', at FPGA power-on and so on a hard reset, which reloads the
    // FPGA. The C++ member initializer here handles both (the hard reset is a
    // cold boot that reconstructs the Emulator); init() intentionally does
    // NOT clear it (mirrors VHDL).
    // Pass-3 verify-audit (Task 2): added so NR 0x02 readback bit 7 reflects
    // the last firmware write, not a hard-coded zero.
    bool    nr_02_bus_reset_ = false;
    SdCardDevice    sd_card_;
    SdCardDevice    sd_card2_;   // the second socket, SPI index 1 (GH #505)

    // GH #657. Host state like the SD cards: kept across an in-place init(), carried over a cold
    // boot by emulator_cold_boot().
    std::unique_ptr<Plus3Floppy> floppy_;
    // port_1ffd_mtr_n, active-high here (zxnext.vhd:3744-3761): every board has the latch.
    bool     port_1ffd_motor_ = false;
    void     update_floppy_motor_();
    bool     floppy_bus_live_() const;
    uint8_t  floppy_port_read_(uint16_t port);
    void     floppy_port_write_(uint8_t v);
    /// The drive's time: the master cycle of the data edge of the I/O cycle in progress.
    uint64_t floppy_now_() const { return io_read_sample_cycle(2); }
    /// NR 0x80 bit 7 holds the CPU at 3.5 MHz (zxnext.vhd:5816-5820, expbus_speed "00").
    static CpuSpeed expbus_cpu_speed_(uint8_t nr07, bool bus_on);
    void     init_floppy_(const EmulatorConfig& cfg, uint64_t old_clock);
    bool     floppy_insert_at_(int d, const std::string& path, bool read_only, uint64_t master,
                               std::string& why);
    bool     save_jns_floppy_(jnext::jns::SnapshotWriter& w, std::string& why);
    void     load_jns_floppy_(const jnext::zip::Reader& zip, const jnext::jns::Manifest& m,
                              uint64_t old_clock, jnext::JnsLoadReport& report);
    bool     floppy_save_impl_(int d, const std::string* path, std::string& why);
    Renderer        renderer_;
    Keyboard        keyboard_;
    // Task 19 (instant TAP load) — FUSE-style phantom typist. Idle by
    // default; armed by Emulator::load_tap() for 48K/128K/+3 machines.
    PhantomTypist   phantom_typist_;
    // Input subsystem — Phase 1 scaffold (Task 3). See src/input/*.
    Joystick        joystick_;
    // Task 79 — per-connector host input source. Default Sdl/Sdl reproduces
    // the historical behaviour (SDL pads → slots, arrows → ZX cursor keys).
    JoySource       joy_source_[2] = { JoySource::Sdl, JoySource::Sdl };
    JoyDeviceRef    joy_device_[2];   // GH #311
    KempstonMouse   mouse_;
    Md6ConnectorX2  md6_;
    MembraneStick   membrane_stick_;
    IoMode          iomode_;
    // F-key FSM (G132) — VHDL input/membrane/emu_fnkeys.vhd:53-202.
    // Drives F2/F3/F7/F8 side-effect strobes (NR 0x07 cpu_speed inc,
    // NR 0x05 5060/scandouble toggle, NR 0x09 scanlines inc) per
    // zxnext.vhd:5789-5791, :5839-5841, :5849-5852, :5861-5863. F1/F4/F9/F10
    // reset/NMI dispatch is handled by Emulator::on_hotkey_f*() (G152).
    EmuFnKeys       emu_fnkeys_;
    Beeper          beeper_;
    TurboSound      turbosound_;
    Dac             dac_;
    I2s             i2s_;

    // ── `.jns` staging for the four §9.5 exceptions (GH #27 S8) ──────────
    //
    // NOT MACHINE STATE, and never in the binary stream: `save_state` does not
    // write them and `load_state` does not read them. They exist so
    // `describe_jns_exceptions` can DECLARE values whose computation has to
    // happen outside a declaration walk — a fold against a counter the stream
    // does not carry, and a re-seating with side effects on the read side.
    //
    // Staged into members rather than passed as locals because a declaration
    // binds by REFERENCE and a `StateDesc` method takes no arguments. The same
    // shape `describe_state` already uses for `esp_frames`, one scope wider.
    //
    // Their lifetime is one `save_jns` or one `load_jns` call. Nothing else
    // reads them, and a reviewer should treat any other reader as a defect.
    /// Fill the `jns_*_` members below from the live machine. save_jns() and
    /// state_documents() both call it.
    void stage_jns_exceptions_();

    // GH #492: see ram_withheld() and program_files().
    RamWithheld              ram_withheld_ = RamWithheld::CardSession;
    std::vector<ProgramFile> program_files_;
    /// Record `path` as a program file loaded now (replacing the same path).
    void note_program_file_(const std::string& path);

    uint64_t jns_monotonic_tstates_ = 0;   ///< base + live, folded at capture
    int64_t  jns_int_first_ts_      = 0;   ///< /INT window, relative to FUSE
    int64_t  jns_int_last_ts_       = 0;   ///< INT64_MAX stays INT64_MAX
    bool     jns_stackless_retn_    = false;
    uint8_t  jns_prefix_pending_    = 0;   ///< 0 none, 1 DD, 2 FD
    bool     jns_joy_uart_present_  = false;
    bool     jns_multiface_present_ = true;
    bool     jns_port_1ffd_motor_   = false;   // GH #657

    /// What the last `.jns` file operation reported. Held here so every
    /// frontend reads it the same way instead of each threading its own
    /// out-params through a dispatch table.
    /// GH #321 — the pre-touch half of `load_jns`, shared with
    /// `probe_jns_file`: builds the ReaderEnv and opens the snapshot.
    bool check_jns(const uint8_t* data, std::size_t len,
                   const jnext::JnsLoadOptions& opt, jnext::zip::Reader& zip,
                   jnext::jns::Manifest& m, jnext::jns::Verdict& v);

    /// GH #402 — the last step of `load_jns`: put the recorded tape back in
    /// the deck at its recorded position and mode, from `media.tape` (identity)
    /// and `state/tape.json` (the deck). Every failure adds ONE warning to
    /// `report` and leaves the deck exactly as it was; none refuses the load.
    void reattach_jns_tape_(const jnext::zip::Reader& zip,
                            const jnext::jns::Manifest& m,
                            const jnext::JnsLoadOptions& opt,
                            jnext::JnsLoadReport& report);

    jnext::JnsLoadReport jns_report_;
    std::string          jns_error_;
    Mixer           mixer_;

    // Debugger-only source mute; NOT machine state (not reset, not serialised).
    uint8_t         audio_mute_mask_ = AudioMute::NONE;
    uint16_t        audio_channel_mute_mask_ = AudioChannelMute::NONE;


    // GH #530: discarded-audio-write counters. Host state, like the mask above:
    // outside describe_state(), init() and load_state(); see audio_drops().
    std::array<jnext::dbg::AudioDropCounter, jnext::dbg::AUDIO_DROP_REASON_COUNT>
        audio_drops_{};
    /// Count one discarded audio write. Cold: every caller is already on a
    /// discarding branch. Not counted while a rewind replays frames (replay_mode_).
    [[gnu::cold]] void note_audio_drop_(jnext::dbg::AudioDropReason r,
                                        uint16_t port, uint8_t value);
    /// Map a TurboSound status to its reason; one compare when Applied.
    void note_ay_status_(AyPortStatus s, uint16_t port, uint8_t value) {
        if (s != AyPortStatus::Applied) note_ay_status_cold_(s, port, value);
    }
    [[gnu::cold]] void note_ay_status_cold_(AyPortStatus s, uint16_t port, uint8_t value);
    /// The gate of every DAC port write: the family decode first, then the DAC
    /// enable (zxnext.vhd:2974-2980, 3091-3094). True when the write may proceed;
    /// otherwise it has been counted under the first reason that applies.
    bool dac_gate_(bool family_on, uint16_t port, uint8_t value) {
        if (!family_on) {
            note_audio_drop_(jnext::dbg::AudioDropReason::DacFamilyDisabled, port, value);
            return false;
        }
        if (!dac_enabled_) {
            note_audio_drop_(jnext::dbg::AudioDropReason::DacDisabled, port, value);
            return false;
        }
        return true;
    }

    // GH #531 -- the audio write tap (see set_audio_tap()). The tap OBSERVES: the
    // handlers read what they need before a write and record after it, and never
    // write through the cold path, so the hot path's writes stay where they are.
    // The cold bodies live in emulator_audio_tap.cpp.
    jnext::dbg::AudioTapSink* audio_tap_ = nullptr;
    bool audio_tap_active_ = false;
    /// The source rule shared with note_audio_drop_(): a debugger write runs
    /// outside guest execution, a guest one carries the DMA's or the Copper's bracket.
    jnext::dbg::EventSource audio_write_source_() const {
        return debug_state_.guest_access() ? nextreg_.write_source()
                                           : jnext::dbg::EventSource::Debugger;
    }
    /// The event stamper's arithmetic, in one place (the latch stamper and the tap).
    void stamp_at_(uint64_t cycle, uint32_t& frame, int16_t& vc, int16_t& hc) const {
        // frame_num_ is post-incremented at begin_new_frame(): during frame K it reads K+1.
        frame = frame_num_ > 0 ? frame_num_ - 1u : 0u;
        const uint64_t elapsed = cycle - frame_cycle_;
        vc = static_cast<int16_t>(elapsed / timing_.master_cycles_per_line);
        hc = static_cast<int16_t>((elapsed % timing_.master_cycles_per_line) / 4);
    }
    [[gnu::cold]] [[gnu::noinline]] void tap_ay_data_(uint16_t port, uint8_t val, uint8_t prev,
                                                      uint8_t chip, uint8_t addr);
    [[gnu::cold]] [[gnu::noinline]] void tap_ay_select_(uint16_t port, uint8_t val, uint8_t prev_chip);
    [[gnu::cold]] [[gnu::noinline]] void tap_dac_(int ch, uint8_t val, uint16_t port,
                                                  jnext::dbg::AudioTarget t, uint8_t reg);
    [[gnu::cold]] [[gnu::noinline]] void tap_beeper_(uint16_t port, uint8_t val);
    [[gnu::cold]] [[gnu::noinline]] void tap_drop_(jnext::dbg::AudioDropReason r,
                                                   uint16_t port, uint8_t val);
    [[gnu::cold]] [[gnu::noinline]] void tap_marker_(jnext::dbg::AudioMarker m);
    [[gnu::cold]] [[gnu::noinline]] void tap_rewind_landing_();
    /// A fresh entry with the common header stamped from the live clock.
    jnext::dbg::AudioLogEntry tap_entry_() const;
    jnext::dbg::AudioLogEntry marker_entry_(jnext::dbg::AudioMarker m) const;
    /// One DAC channel write, recorded first when the tap is on. A write past
    /// dac_gate_() always applies, so recording before it is exact.
    void dac_write_(int ch, uint8_t v, uint16_t port) {
        if (__builtin_expect(audio_tap_active_, 0))
            tap_dac_(ch, v, port, jnext::dbg::AudioTarget::Dac, 0);
        dac_.write_channel(ch, v);
    }
    /// The AY data write of ports 0xBFFD and 0xBFF5. With the tap on it reads the
    /// chip, address and register first, and records after the write when it applied.
    void ay_data_write_(uint16_t port, uint8_t val) {
        const bool tap = audio_tap_active_;
        uint8_t chip = 0, addr = 0, prev = 0;
        if (__builtin_expect(tap, 0)) {
            chip = uint8_t(turbosound_.selected_index());
            addr = turbosound_.ay(chip).address();
            prev = addr < 16 ? turbosound_.ay(chip).read_register(addr) : 0;
        }
        const AyPortStatus st = turbosound_.reg_write(val);
        note_ay_status_(st, port, val);
        if (__builtin_expect(tap, 0) && st == AyPortStatus::Applied)
            tap_ay_data_(port, val, prev, chip, addr);
    }
    DebugState      debug_state_;
    TraceLog        trace_log_;
    CallStack       call_stack_;
    TapLoader       tape_;
    // G33 Phase 1 — trap-based SAVE→TAP. Inactive unless --tape-save
    // supplied (EmulatorConfig::tape_save_file); armed via Emulator::init().
    TapSaver        tap_saver_;
    // GH #89 — TZX / WAV tape saving; armed like tap_saver_, by extension.
    TapeRecorder    tape_recorder_;
    // GH #89 review B1 — tape_recorder_.active() && !replay_mode_, kept up to
    // date by start/stop_tape_save() and every replay_mode_ change, so the
    // per-instruction capture costs one flag test when nothing is saving.
    bool            tape_capture_live_ = false;
    // GH #89 — set around dma_.execute_burst(), only while capturing, so a
    // port 0xFE write made by the DMA is timed by its place in the burst.
    bool            in_dma_burst_ = false;
    // Becoming live takes the current level as the baseline: the capture
    // samples only where the level can change (port 0xFE writes, a playing
    // tape), so a change made while it was off must not read as an edge.
    void refresh_tape_capture_live() {
        const bool live = tape_recorder_.active() && !replay_mode_;
        if (live && !tape_capture_live_) tape_recorder_.set_level(tape_out_level());
        tape_capture_live_ = live;
    }
    TzxLoader       tzx_tape_;
    WavLoader       wav_tape_;
    VideoRecorder   video_recorder_;
    RzxPlayer       rzx_player_;
    RzxRecorder     rzx_recorder_;
    std::vector<std::string> rzx_failed_outputs_;   // see rzx_output_failed()
    uint32_t        rzx_frame_instruction_count_ = 0;

    /// Rewind snapshot buffer (null when disabled).
    std::unique_ptr<RewindBuffer> rewind_buffer_;

    /// Task 21 (2026-05-29) — per-physical-address T-state profiler.
    /// Inactive (no allocation) unless EmulatorConfig::profile is true.
    /// Hot path: the CPU per-instruction loop in run_frame() checks
    /// `profiler_.active()` (an `if (!nullptr)` branch). When inactive,
    /// it's a single always-false predicted branch — zero cost.
    Profiler profiler_;
    bool     profile_written_ = false;   // finish_outputs() wrote the profile already

    /// Logical frame counter — incremented each run_frame(); saved in snapshots.
    uint32_t frame_num_   = 0;

    /// One complete membrane scan, in 28 MHz master cycles: nine
    /// CLK_28_MEMBRANE_EN pulses of 2^9 cycles each (zxnext_top_issue2.vhd:1179
    /// with :1168-1170, and the 9-state rotator at membrane.vhd:99-108). The
    /// VHDL annotates the same number as "complete scan every 2.5 scanlines
    /// (0.018ms per row)". Drives Keyboard::tick_scan() from on_scanline();
    /// see GH #268 there.
    static constexpr uint32_t MEMBRANE_SCAN_CYCLES = 9u * 512u;   // 4608

    /// Master cycles accumulated towards the next membrane scan. Sub-scan
    /// PHASE only, and deliberately not snapshotted.
    ///
    /// The state it drives IS snapshotted: `Keyboard::save_state` /
    /// `load_state` round-trip `shift_hist_` (`w.write_bytes(shift_hist_, 2)`
    /// / `r.read_bytes(shift_hist_, 2)`, keyboard.cpp:639 and :670,
    /// pre-existing), so the hysteresis buffer itself survives a rewind or a
    /// save/load intact. This counter is the only part that does not, and all
    /// it can do is put the next scan boundary somewhere else inside one
    /// 4608-cycle window — at most ~165 us of hysteresis phase, and the
    /// buffer it would advance is already correct.
    uint32_t membrane_scan_accum_ = 0;

    /// When true, snapshot-taking is active (independent of buffer allocation).
    bool rewind_enabled_ = false;

    /// When true, suppresses audio/video output during fast-forward replay.
    bool replay_mode_ = false;

    /// GH #536 - what the audio path tests where it used to test `replay_mode_`: bit 0 is
    /// `replay_mode_`, bit 1 a source tap being installed. Zero (the normal run) takes the same
    /// load-and-branch as before; non-zero goes to the cold audio_divert_span_(), which mixes into the
    /// tap or, in a replay, not at all. Kept by refresh_audio_divert_() at EVERY writer of either input.
    AudioSourceTap* audio_scope_tap_ = nullptr;
    uint8_t audio_divert_ = 0;
    void refresh_audio_divert_() { audio_divert_ = static_cast<uint8_t>((replay_mode_ ? 1 : 0) | (audio_scope_tap_ ? 2 : 0)); }
    [[gnu::noinline, gnu::cold]] void audio_divert_span_(uint64_t master_cycles);

    /// Task 70 — set by request_hard_reset() (NR 0x02 bit 1 / F1); consumed by
    /// the host frontend after run_frame() to perform a cold boot.
    bool hard_reset_requested_ = false;
    std::string        magic_port_line_;         // the magic port's `line` mode buffer (GH #644)
    MagicScript        magic_script_;            // GH #644, host-side, never serialised
    std::optional<int> guest_exit_request_;
    bool               magic_script_failed_ = false;

    /// Task 27 C6 — frontend render hint (see set_render_enabled()). NOT
    /// serialised: it is host-presentation state, not machine state.
    bool render_enabled_ = true;

    /// G156 — remaining frames the CPU is held idle after a NEX load with
    /// non-zero loading_delay/start_delay. See set_boot_hold_frames().
    uint32_t boot_hold_frames_remaining_ = 0;

    /// GH #164 — CPU parked indefinitely (no instruction fetch/execute).
    /// See set_cpu_parked(). Serialised with the rest of the machine state
    /// so a rewind cannot silently un-park a load-only NEX.
    bool cpu_parked_ = false;

    /// Everything that must happen exactly once per frame, at its start (Copper vsync,
    /// per-scanline change-log baselines, interrupt scheduling, rewind snapshot). Called
    /// from run_frame() ONLY when a new frame actually begins — never when resuming a
    /// frame the debugger paused mid-way, which would corrupt the frame still in flight
    /// (Task 40: it rewinds the Copper and clears the change logs the compositor replays).
    void begin_new_frame();

    /// GH #25 — build the emulated ESP-01 and attach it to UART 0. Called from
    /// init(); a no-op when `EmulatorConfig::esp_enabled` is false, and a no-op
    /// on a SOFT reset that finds one already built (real hardware's soft reset
    /// does not touch the module on the far end of the cable — design doc §4.3).
    void setup_esp();

    /// GH #251 — build the joystick-connector serial source from
    /// `EmulatorConfig::joy_uart_rx_*` and bind its sink. Called from init(),
    /// so a cold boot restarts the stream (see the member declaration). A
    /// no-op when no source was configured, and a no-op on a soft reset that
    /// finds one already built: a soft reset does not unplug the cable.
    void setup_joy_uart_source();

    /// GH #251 — clock the joystick serial source forward. Called from the
    /// per-instruction device cluster and ONLY when a source exists; the null
    /// test stays at the call site so an ordinary run pays one branch.
    void service_joy_uart_source(uint64_t master_cycles);

    /// GH #252 — build the live joystick cable from `EmulatorConfig::joy_uart_*`
    /// and bind both directions. Called from init(), so a cold boot re-opens the
    /// endpoint; a no-op on a soft reset that finds one already built, because a
    /// soft reset does not unplug the cable.
    void setup_joy_uart_link();

    /// GH #252 — clock the live cable's RX pacing forward. Per instruction, and
    /// ONLY when a cable exists; the null test stays at the call site.
    void service_joy_uart_link(uint64_t master_cycles);

    /// GH #252 — the ONCE-PER-FRAME half: the replay gate, the descriptor I/O,
    /// and the one-shot endpoint-fault report. Separate from the per-instruction
    /// service for the reason `UartDevice::poll`'s header gives — a read()/write()
    /// per Z80 instruction would be a syscall per instruction.
    void service_joy_uart_link_frame();

    /// Build the live Pi link from `EmulatorConfig::pi_uart_*` and attach it to
    /// UART 1. Called from init(), so a cold boot re-opens the endpoint; a no-op
    /// on a soft reset that finds one already built — the Pi does not see a
    /// Next-side reset.
    void setup_pi_uart();

    /// Once per frame: the replay gate, the descriptor I/O, and the one-shot
    /// reports. The per-instruction half is `UartDevice::tick`, which the UART
    /// already drives.
    void service_pi_uart_frame();

    /// Latch the Pi's next audio frame (config_.pi_audio) into I2s; called at
    /// each mixer output-sample boundary while a PiAudio is attached.
    void feed_pi_audio();

    /// The Pi's gated 10-bit sample as the GUEST reads it (NR 0x2C/0x2E):
    /// `I2s::pi_audio_L/R`, except during a rewind replay or an RZX playback,
    /// when it is the rest value 0x200. The live sample is host-timed (it
    /// follows QEMU's clock), so letting a replay see it would make the run
    /// diverge from the one it reproduces; the same gate as the UART link's.
    /// An RZX RECORDING is not gated: the recorder stores every IN value
    /// (port_dispatch.cpp), IN 0x253B included, so the playback reproduces
    /// the live sample the guest read.
    uint16_t guest_pi_audio(bool left) const;

    /// Run an I2s mutation (a latch, an NR 0xA2 write) and note the master
    /// cycle if it changed `pi_fe_ear`. The comparator is an EAR edge, which
    /// the MIC jack carries (`beep_mic_final`, zxnext.vhd:6503), so a tape
    /// save samples it here: nothing else samples where it changes.
    template <typename F> void with_pi_ear_tracking(F&& mutate) {
        const bool before = i2s_.fe_ear();
        const bool routed_before = i2s_.ear_routed();
        mutate();
        const bool edge = i2s_.fe_ear() != before;
        if (edge) {
            pi_ear_edge_master_ = clock_.get();
            if (tape_capture_live_) tape_recorder_.sample(tape_out_level(), clock_.get());
        }
        if (edge || i2s_.ear_routed() != routed_before) refresh_mic_final_();
    }

    /// Put `beep_mic_final` (the mixer's `mic_i`, zxnext.vhd:6503, 6516) into
    /// the beeper. `tape_out_level()` is the ONE model of that signal (the MIC
    /// jack carries it too), so the mixer reads the value the recorder reads.
    /// Called where an input of that model changes: a port 0xFE write while a
    /// tape plays or the Pi is routed, a tape level change, NR 0x08 and NR
    /// 0xA2 writes, a state load, a replay-mode change, and, while a tape
    /// plays or the Pi is routed, at the first output-sample boundary at or
    /// after `mic_relax_due_`, because the `ear_relax` hold is a matter of time
    /// (it lands at most one output sample, about 635 master cycles, after the
    /// 32768-cycle hold; inside a HALT batch the clock is at the window end, as
    /// for the Pi edge stamps).
    [[gnu::noinline]] void refresh_mic_final_();

    /// A PLAYING tape's level, from the tape block, once per instruction: store
    /// it, and when it CHANGED refresh the MIC term at once (the board's MIC
    /// term follows the tape continuously; the mixer integrates it across the
    /// sample like EAR, so the edge must land in its own instruction). One
    /// load, compare and branch per instruction while a tape plays, and the
    /// no-tape path of the block is untouched.
    void tape_level_(bool lvl) {
        if (lvl != beeper_.tape_ear()) [[unlikely]] {
            beeper_.set_tape_ear(lvl);
            tape_edge_master_ = clock_.get();      // the ear_relax hold counts from here
            refresh_mic_final_();
        }
    }

    /// After a restore: the master cycle of the playing tape's last edge,
    /// derived from the deck's position (TapLoader / TzxLoader / WavLoader
    /// `ticks_since_edge`), since the stamp itself is not saved. A deck that
    /// does not play leaves it alone.
    void derive_tape_edge_();

    /// The output-sample boundary's test, for what has no event of its own: a
    /// tape that started or stopped playing (the stop clears the raw level in
    /// the tape block, and a start at level 0 has no edge), and the `ear_relax`
    /// hold of the Pi's level running out. A level CHANGE of a playing tape is
    /// refreshed by tape_level_() in its own instruction, not here.
    bool mic_stale_() const {
        return beeper_.tape_ear() != mic_tape_level_ || clock_.get() >= mic_relax_due_ ||
               mic_tape_live_ !=
                   (tape_.is_playing() || tzx_tape_.is_playing() || wav_tape_.is_playing());
    }

    /// `i_AUDIO_EAR` at master cycle `now`, for the port 0xFE read, the MIC
    /// output and the mixer's MIC term: the tape jack (`tape_playing`,
    /// `tape_level`) and, while NR 0xA2 bit 0 sends the Pi's audio there,
    /// `pi_fe_ear` XORed in through `ear_relax` (zxnext_top_issue2.vhd:
    /// 663-677). A level held for the relaxation time with no edge (a tape
    /// edge, or the Pi's comparator) reads as the issue-2 MIC level.
    /// During a rewind replay or an RZX playback the Pi term is held off: it
    /// is host-timed, like the sample NR 0x2C/0x2E show.
    /// `*due`, when given, receives the master cycle at which a held level
    /// relaxes (UINT64_MAX when nothing is pending).
    bool audio_ear_in(bool tape_playing, bool tape_level, uint64_t now,
                      uint64_t* due = nullptr) const;

    /// Master cycle from which `beep_mic_final` changes with no other event
    /// (the `ear_relax` hold of a held tape or Pi level running out), else
    /// UINT64_MAX: the output-sample boundary refreshes only when the clock
    /// reaches it. Derived, not serialised; set by refresh_mic_final_().
    uint64_t mic_relax_due_ = UINT64_MAX;

    /// Master cycle of the playing tape's last level change (0 = none): the
    /// `ear_relax` hold of a playing tape counts from it (GH #550, zxnext_top_
    /// issue2.vhd:662-677). Derived: tape_level_() stamps it, derive_tape_edge_()
    /// rebuilds it from the deck after a restore; not serialised.
    uint64_t tape_edge_master_ = 0;

    /// The raw tape level and whether a tape was playing, as of the last
    /// refresh_mic_final_(); mic_stale_() compares them with the live ones.
    /// Derived, not serialised.
    bool mic_tape_level_ = false;
    bool mic_tape_live_  = false;

    /// GH #25 — once-per-`run_frame()` ESP service, and the ONLY place jnext
    /// drives the device outside the per-instruction `tick()`.
    ///
    /// DELIBERATELY NOT IN begin_new_frame(), per the owner decision recorded
    /// in design doc §7.1: socket work lives on the `ThreadedEsp` worker so a
    /// slow name lookup or socket read can never stall the frame loop. Nothing
    /// this function calls does socket work — `ThreadedEsp::poll()` is a
    /// documented no-op while the worker is running. What it actually does is:
    ///
    ///   1. apply the replay gate (`EspUartAdapter::set_inert`);
    ///   2. mirror the ESP's `wants_tick()` into the hot-path gate, WITHOUT
    ///      which a byte that arrives from the network on the worker thread is
    ///      never noticed and never reaches the guest;
    ///   3. re-read the `esp01` log level, so `--log-level` takes effect within
    ///      one frame;
    ///   4. surface a throwing transport exactly once.
    ///
    /// It sits at the top of run_frame() rather than inside the
    /// `!frame_in_progress_` branch so that the replay gate is applied before
    /// the FIRST instruction of a replayed frame, including the nested
    /// run_frame() calls rewind_to_cycle() makes with `replay_mode_` set.
    void service_esp_frame();

    /// GH #246 — what the scheduled WiFi outage says the association should be
    /// at frame `frame`. PURE: same answer however often the emulator passes
    /// through that frame, which is what makes a rewind reproduce it instead of
    /// carrying a stale flag back through time. See its definition.
    bool esp_association_at(int frame) const;

    /// GH #247 — the station address the schedule says the module reports at
    /// `frame`: the pre-outage one, or `esp_ip_address_after` from the
    /// re-association edge onward. PURE, for the reason its definition gives —
    /// a second address held as a mutable flag would be stale after a rewind,
    /// which is the GH #246 defect all over again.
    const std::string& esp_station_ip_at(int frame) const;

    /// Apply `esp_association_at(esp_frames_)` to the module, logging a real
    /// change. `force` skips the edge test — used after a state restore, where
    /// the clock JUMPED and no edge was crossed.
    void sync_esp_association(bool force);

    /// One logical frame of the outage clock: sync, then advance. Called from
    /// begin_new_frame(), which runs exactly once per frame and runs for
    /// replayed frames too.
    void advance_esp_schedule_frame();

    /// Logical frames since the ESP was built — the unit `--esp-delayed-*-frames`
    /// counts in. TRAVELS IN THE SNAPSHOT (save_state/load_state), so a rewind
    /// puts the outage back where it was. Not reset by a soft reset, for the
    /// same reason the module is not rebuilt by one (design doc §4.3): the AP
    /// outage is happening out there, and the guest resetting the Next has no
    /// bearing on when it ends.
    int esp_frames_ = 0;

    /// The pre-outage station address: `--esp-ip-address` when given, else the
    /// module's own default. Resolved once in setup_esp() so that
    /// esp_station_ip_at() can return a reference and never has to ask the
    /// engine (which would mean taking its lock once per frame).
    std::string esp_station_ip_configured_;

    /// Task 51 — re-derive every timing surface that depends on the EFFECTIVE
    /// machine-timing mode (tim_sel axis, `contention_.machine_timing()`):
    /// VideoTiming constants, the master-cycle frame geometry (`timing_`),
    /// the CPU-side line geometry (`z80_set_frame_geometry`) and the ULA
    /// counter origins. Called from the frame-edge NR 0x03 commit in
    /// begin_new_frame() when the effective mode changes, and from
    /// load_state() (a rewind/load may cross a timing change). VHDL: all
    /// zxula_timing c_* constants switch combinationally on
    /// `eff_nr_03_machine_timing` (zxula_timing.vhd:147-280 via
    /// zxnext.vhd:6694-6703).
    void repush_video_timing_from_machine_timing();

    /// GH #237 — program VideoTiming and everything derived from it (the
    /// master-cycle frame geometry `timing_`, the CPU-side frame geometry
    /// and ULA counter origins, and the Copper's vertical wrap) from ONE
    /// (tim_sel, 50/60 Hz) pair. Shared by Emulator::init() and by
    /// repush_video_timing_from_machine_timing(), so the boot seed and the
    /// runtime frame-edge commit cannot program different constants.
    void apply_video_timing(MachineTimingMode mode, bool refresh_60hz);

    /// The warm-start recording recipe's state machine (see
    /// warm_start_recipe_tick()). Only a recorder's Emulator uses it.
    enum class WsPhase { kCommit, kMenu, kDown, kEnter, kStatement, kDone, kGaveUp };
    struct WsRecipe {
        WsPhase  phase        = WsPhase::kCommit;
        uint16_t last_pc      = 0xFFFF;
        uint16_t last_sp      = 0xFFFF;
        uint32_t calm         = 0;      // consecutive idle frames
        uint32_t phase_start  = 0;      // units when the phase began
        uint32_t space_units  = 0;      // units of the last SPACE (0 = none)
        WsPhase  stuck        = WsPhase::kMenu;   // the phase that gave up
    };
    WsRecipe ws_recipe_;

    /// True between the start of a frame and its completion. The debugger pauses by
    /// returning from inside run_frame()'s loop, so the next call must RESUME that frame,
    /// not restart it.
    bool frame_in_progress_ = false;

    /// GH #278 — see at_restored_frame_start().
    bool restored_frame_start_ = false;

    /// GH #276 B4 — see frame_edge_open().
    bool frame_edge_open_ = false;

    /// GH #276 B4 — see rendered_frames().
    uint64_t rendered_frames_ = 0;

    /// GH #428 — see framebuffer_generation().
    uint64_t framebuffer_generation_ = 0;

    /// Boot ROM (8K FPGA bootloader, embedded into the jnext binary at
    /// link time — see core/embedded_nextboot_rom.h).
    std::vector<uint8_t> boot_rom_;

    // ── Warm start (GH #234) ─────────────────────────────────────────────

    /// The recorded post-boot state, empty until a recording or a cache hit.
    /// Kept for the whole session so a second `--load` (GUI File > Open, an
    /// esxDOS chain-load) costs neither a boot nor a re-read.
    std::vector<uint8_t> warm_start_state_;

    /// `SdCardDevice::host_write_generation()` when `warm_start_state_` was
    /// recorded or validated (GH #396); a later write by jnext invalidates it.
    uint64_t warm_start_gen_ = 0;

    /// The SD image a recording attempt FAILED on, or empty.
    ///
    /// Sticky per image, not per session: without it a card that cannot
    /// produce a NextZXOS — no firmware on it, a non-NextZXOS distro — would
    /// pay a boot on every single load and report the same failure
    /// each time. Keyed on the path rather than a plain bool so that mounting
    /// a DIFFERENT image (File > Insert SD Card Image) gets its own chance; the
    /// verdict belongs to the card, not to the run.
    std::string warm_start_failed_image_;

    bool boot_handover_seen_ = false;
    InstantBootReport instant_boot_report_;
    /// The state to restore for instant_boot(): the cache hit or a fresh recording.
    bool instant_boot_state(std::vector<uint8_t>& state);

    /// Start a recording: a freshly constructed Emulator at power-on state,
    /// initialised for the boot. False, having logged why, when it cannot.
    bool begin_warm_start_recording();

    /// Serialise the finished boot into `out`. Returns false, having logged
    /// why, when the boot does not land on the Command Line (the capture check).
    bool finish_warm_start_recording(std::vector<uint8_t>& out, uint64_t writes);

    /// The recording in progress (see prepare_warm_start), and its frames.
    std::unique_ptr<Emulator> warm_start_recorder_;
    uint32_t warm_start_recorded_frames_ = 0;
    /// Emulated time the recording has run, in kWarmStartUnitsPer50HzFrame units.
    uint32_t warm_start_recorded_units_ = 0;
    /// `SdCardDevice::host_write_generation()` when it began, and the
    /// generation its SHA-256 key describes (digest mode only).
    uint64_t warm_start_begin_gen_ = 0;
    uint64_t warm_start_ref_gen_   = 0;
    bool     warm_start_digest_mode_ = false;
public:
    /// The configuration the warm-start recording boots with: `live` minus
    /// everything about THIS load and every host OUTPUT (files, sockets,
    /// pipes, stdout), which belong to the live machine only. GH #89 review
    /// B4: a second, recording machine with --tape-save armed opened the same
    /// tape file as a second writer.
    static EmulatorConfig warm_start_boot_config(const EmulatorConfig& live);
private:

    /// The re-initialisation at the top of a NEX load: the warm-start
    /// restore when one is available for this machine and card, and plain
    /// init(config_) otherwise. Returns false only when init() itself fails.
    bool init_for_load_from_file();

    /// ARGB8888 framebuffer (canonical 640 × 256 pixels post-G104).
    std::vector<uint32_t> framebuffer_;

    /// GH #594 -- the border colour of each raw line of the HDMI window, as it
    /// stands at the END of the line (the instant the per-line render
    /// snapshots are taken). Indexed by raw vc; not serialised: refilled from
    /// the live registers at every frame start, init and load_state().
    std::array<uint32_t, 320> outer_work_{};
    /// The colours published with the last render (one per HDMI row, ymin..ymax)
    /// and the window they belong to; display_frame() composes from these.
    std::vector<uint32_t> outer_frame_;
    /// GH #642 -- the border splits that fall in the strip, as the frame builds
    /// them and as published (output row, framebuffer column, ARGB).
    std::vector<full_border::Segment> outer_segs_work_, outer_segs_;
    HdmiWindow            outer_geom_{16, 24, 16, 16, 16, 303};
    std::vector<uint32_t> display_buf_;
    uint64_t              display_buf_gen_ = ~uint64_t{0};
    void refill_outer_border_();
    void publish_outer_border_();

    /// Master cycle counter at which the current frame started.
    uint64_t frame_cycle_ = 0;

    /// GH #290 — whether THIS frame's `cvc` reload (reload_cvc_offset_(), at
    /// VideoTiming::cvc_reload_master_cycle_offset()) has run. Until it has,
    /// the lines from the reload on will count from the NR 0x64 register as it
    /// then stands, not from `video_timing_.cu_offset()`.
    ///
    /// Derived, NOT saved: it is false at every point a snapshot can be taken
    /// (the frame boundary), so the restore sets it false. Tied to
    /// `frame_cycle_` — cleared where that advances (end_of_frame(), a hard
    /// init, load_state()) — so between frames it already names the frame
    /// `frame_cycle_` does. A soft reset keeps it with the frame it lands in.
    bool cvc_reload_done_ = false;

    /// G163 — generation counter bumped on every line-interrupt
    /// (re)schedule. The scheduled `EventType::CPU_INT` lambda captures
    /// this counter by-value; at fire time it no-ops if the captured
    /// generation differs from the current one (i.e. a later schedule
    /// has superseded this event). This avoids needing a Scheduler
    /// `cancel()` API and correctly handles same-target rewrites.
    uint64_t line_int_schedule_gen_ = 0;

    /// G163 — test-observable counter incremented inside the
    /// non-superseded line-int callback. Public accessor
    /// `line_int_fire_count()` is used by VT-G163-* rows.
    uint64_t line_int_fire_count_ = 0;

    // GH #452: the cycle-batching switches and their engagement counters (test
    // hooks; see set_cycle_batching_for_test). Not saved, not machine state.
    bool     batch_halt_enabled_   = true;
    bool     batch_copper_enabled_ = true;
    bool     batch_poll_enabled_   = true;
    bool     poll_watch_ = false;     // GH #496: a raster register was read; run_frame() calls poll_slot_()
    uint64_t halt_repeats_batched_ = 0;
    uint64_t call_stack_predictions_ = 0;
    uint64_t halt_repeats_batched_dma_wait_ = 0;
    uint64_t halt_repeats_batched_hw_mode_ = 0;
    uint64_t copper_cycles_skipped_ = 0;
    uint64_t poll_passes_batched_ = 0;

    /// GH #290 — the compare positions (master cycles) of the live line-int
    /// events of the current generation, so a reschedule can keep the ones a
    /// change landed too late to reach (see reschedule_line_interrupt()).
    /// Host bookkeeping of irq_scheduler_'s contents, which are not saved
    /// either: cleared with them (hard init) and at every restore.
    std::vector<uint64_t> line_int_pending_;

    /// GH #290 — the master cycle of the Copper step being executed, for
    /// nr_write_lands_at_(). Valid only while Copper::active_move_hc() >= 0.
    uint64_t copper_step_cycle_ = 0;

    /// Task 60b — subsystem name of the sentinel that failed in the last
    /// load_state (empty when the last load succeeded). Not serialised.
    std::string last_state_error_;

    /// Task 60e — monotonic corruption-incident counter, bumped whenever a
    /// fresh corruption is latched into last_state_error_. Not serialised.
    uint64_t state_error_generation_ = 0;

    /// Raster position snapshotted at pause time.
    int paused_vc_ = 0;
    int paused_hc_ = 0;

    /// Raster position at the end of the last completed frame (saved before frame_cycle_ advances).
    int last_frame_vc_ = 0;
    int last_frame_hc_ = 0;

    /// FUSE tstates value at frame start (for contention position calc).
    uint32_t frame_ts_start_ = 0;

    /// Accumulated FUSE tstates of all completed frames (G36/G37).
    /// begin_new_frame() folds the outgoing frame's final counter value
    /// (including any end-of-frame overshoot) into this base before
    /// re-seeding the FUSE counter, so `monotonic_tstates()` never goes
    /// backwards across the per-frame rebase.
    uint64_t tstates_frame_base_ = 0;

    /// `time_epoch()`: taken from one process-wide counter, so a new Emulator
    /// (a cold boot) never reuses a value an earlier one handed out.
    uint64_t time_epoch_ = 0;
    void bump_time_epoch_();

    /// GH #265 follow-up (verifier finding 4) — the FUSE T-state counter is
    /// the contention path's raster position: derive_hc_vc() (z80_cpu.cpp)
    /// turns it into (hc, vc). It must therefore equal
    /// (clock_ - frame_cycle_) / cpu_divisor at every instruction boundary,
    /// the same position the floating bus, NR 0x1E/0x1F and the renderer
    /// read from clock_. rebase_fuse_tstates_() re-establishes that at the
    /// two points where the counter's origin or unit changes — the frame
    /// start and an effective CPU-speed change — keeping monotonic_tstates()
    /// continuous. advance_fuse_tstates_() moves it with the clock when the
    /// clock advances with no CPU instruction (DMA holding the bus, a parked
    /// CPU, a NEX boot hold, a tape trap's synthetic cycles).
    void rebase_fuse_tstates_();
    void advance_fuse_tstates_(uint64_t master_cycles);
    /// The CPU clock runs on its own edge grid (GH #636). At 3.5 / 7 / 14 MHz CLK_CPU
    /// is CLK_3M5_CONT / CLK_7 / CLK_14 (zxnext_top_issue4.vhd:994-1029;
    /// issue 2 :1104-1131), whose edges sit at multiples of the divisor from
    /// the frame start (a frame is a whole number of 8 master cycles). After a
    /// speed change, or a soft reset back to 3.5 MHz, an instruction boundary
    /// can sit off that grid (a 28 MHz prelude of 27 master cycles): the clock
    /// then idles to the next edge. Ticks `clock_` by that pad and returns it
    /// (master cycles, < divisor, 0 when already aligned); the caller feeds it
    /// to the devices that run on `clock_` and re-bases the counter.
    uint64_t align_cpu_clock_to_edge_();
    /// A tape ROM trap's synthetic cycles: clock, FUSE counter, scheduler.
    void skip_trap_cycles_(uint64_t master_cycles);

    /// Audio timing: fractional accumulators for PSG ticking and sample generation.
    /// PSG clock = 28 MHz / 16 = 1.75 MHz.
    uint64_t psg_accum_ = 0;      ///< Accumulates master cycles for PSG tick timing
    uint64_t sample_accum_ = 0;   ///< Accumulates master cycles for sample generation

    /// Feed `master_cycles` of emulated time to the audio mixer, emitting output
    /// samples as their intervals complete. The mixer INTEGRATES the source
    /// levels over each interval rather than point-sampling them at its end —
    /// see Mixer::emit_sample() for why (aliasing / the beeper whistle).
    void advance_audio(uint64_t master_cycles);

    /// Last CPU speed we emitted a log line for. Guest state changes are logged
    /// only when the value actually changes (core/log.h level policy); programs
    /// rewrite NR 0x07 every frame. 0 = 3.5 MHz, the power-on value.
    uint8_t last_logged_cpu_speed_ = 0;

    /// DAC enable flag (NextREG 0x08 bit 3).
    bool dac_enabled_ = false;

    /// Phase-1 NmiSource seam: previous cycle's `nmi_generate_n` level,
    /// used to detect the active-low falling edge that drives
    /// `Z80Cpu::request_nmi()`. Starts `true` (line inactive) so the
    /// first cycle does not spuriously latch an NMI. See
    /// TASK-NMI-SOURCE-PIPELINE-PLAN.md §Phase 1.
    bool prev_nmi_generate_n_ = true;

    /// G46(b) #102 session 3 probe state (env-gated via
    /// set_g46b_port_trace()/set_g46b_port_trace_frame(); zero cost when
    /// the FILE* is null — single pointer check at the call site).
    std::FILE* g46b_port_trace_file_ = nullptr;
    long       g46b_port_trace_frame_ = 0;

    /// NR 0x08 bits 5..0 mirror for read-back composition per VHDL
    /// zxnext.vhd:5906. Bit 7 is write-strobe-only (derived from paging
    /// lock on read); bit 6 lives on Mmu as contention_disabled_. Bits
    /// 5..0 are stored in VHDL as individual signals (stereo, internal
    /// speaker, DAC en, port_ff_rd en, turbosound en, issue2 keyboard);
    /// we cache them collectively here so NR 0x08 reads return the last
    /// written value for signals not yet hooked to live subsystem state.
    uint8_t nr_08_stored_low_ = 0;

    // --- Line interrupt state (NextREG 0x22/0x23) ---
    // G71 (2026-04-28): line-int enable + 9-bit target are owned by
    // video_timing_ (see set_line_interrupt_enable / _target). Only the
    // ULA-int disable flag (NR 0x22 bit 2) lives here — it is a separate
    // gate from the line-int path and predates VideoTiming.
    bool     ula_int_disabled_   = false;  ///< NextREG 0x22 bit 2

    // --- port_ff_reg storage (VHDL zxnext.vhd:3610-3635) ---
    //
    // The Next collapses Timex screen-mode (bits 5:0) and ULA-int-disable
    // (bit 6) into a single 8-bit `port_ff_reg`. Four writers share it:
    //   * port 0xFF write       -> entire byte (port_ff_wr branch :3616)
    //   * NR 0x69 b5:0          -> bits 5:0 (:3618)
    //   * NR 0x22 b2            -> bit 6 (:3620)
    //   * NR 0xC4 b0 (inverted) -> bit 6 = NOT nr_wr_dat(0) (:3622)
    //
    // Public storage so the compositor / interrupt-disable path can read
    // a single source of truth, and so unit/integration tests can pin
    // the fan-out (gap doc G108).
    uint8_t  port_ff_reg_        = 0;      ///< VHDL zxnext.vhd:3610-3635

    // --- Clip window rotating write indices (NextREG 0x18/0x19/0x1A/0x1B) ---
    // Each clip register cycles through X1,X2,Y1,Y2 on successive writes.
    uint8_t clip_l2_idx_   = 0;   ///< Layer 2 clip write index (0-3)
    uint8_t clip_spr_idx_  = 0;   ///< Sprite clip write index (0-3)
    uint8_t clip_ula_idx_  = 0;   ///< ULA/LoRes clip write index (0-3)
    uint8_t clip_tm_idx_   = 0;   ///< Tilemap clip write index (0-3)

    /// G56: NR 0x10 coreid (5-bit), VHDL zxnext.vhd:1133 default "00001".
    /// Updated only when nr_03_config_mode = 1 (zxnext.vhd:5682). Composed
    /// into NR 0x10 read at bits 6:2 (zxnext.vhd:5924).
    uint8_t nr_10_coreid_ = 0x01;

    /// G112: NR 0x2D I2S sample latch (VHDL zxnext.vhd:6594-6603).
    /// Stores pi_audio_L(1:0) or pi_audio_R(1:0) — captured on the read of
    /// NR 0x2C / 0x2E — pre-shifted into bits [7:6] of the byte; bits [5:0]
    /// are always zero. NR 0x2D read returns this byte verbatim.
    uint8_t nr_2d_i2s_sample_ = 0;
    /// Master cycle at which `I2s::fe_ear()` last changed (NR 0xA2 bit 0's
    /// EAR path): the relaxation of `ear_relax` counts from it.
    uint64_t pi_ear_edge_master_ = 0;

    // --- IM2 hardware mode state (NextREG 0xC0–0xCF) ---
    //
    // Phase 2 Wave 2 (Agent E): authoritative state now lives inside
    // Im2Controller. These shadow fields are retained (a) for save/load
    // wire-format compatibility and (b) because Agent G's ULA/line scheduler
    // still writes im2_int_status_ pending migration.
    bool     im2_hw_mode_        = false;  ///< Legacy shadow of NR 0xC0 bit 0 (deprecated; see Im2Controller::is_im2_mode)
    uint8_t  im2_vector_base_    = 0;      ///< Legacy shadow of NR 0xC0 bits 7:5 (deprecated; see Im2Controller::vector_base)
    uint8_t  im2_int_enable_[3]  = {0x81, 0, 0};  ///< Legacy shadow of 0xC4-0xC6 (deprecated; see Im2Controller::set_int_en_c4/c5/c6)
    uint8_t  im2_int_status_[3]  = {};     ///< Legacy shadow of 0xC8-0xCA (deprecated; see Im2Controller::int_status_mask_c8/c9/ca)

    // NR 0xC4 bit 7 (expansion-bus INT enable) — non-IM2 state, not held by
    // Im2Controller. VHDL: nr_c4_int_en_0_expbus defaults '1' at reset
    // (zxnext.vhd:5096). Stored here for NR 0xC4 readback.
    bool     im2_c4_expbus_      = true;

    // V20-IM2-01 — pulse-mode INT-line edge tracking. Per VHDL
    // zxnext.vhd:2017-2031 the `pulse_int_n` line drops to '0' for
    // 32/36 cycles when any peripheral's `o_pulse_en` fires, then
    // returns to '1' via `pulse_count_end`. The Z80 /INT pin is the
    // AND of `pulse_int_n AND im2_int_n` (line :1840, default expbus
    // disabled scenario). To assert CPU INT exactly ONCE per pulse,
    // we track the previous-tick `pulse_int_n` and call
    // `cpu_.request_interrupt(0xFF)` only on the falling edge — NOT
    // on every tick while pulse_int_n stays low (which would re-stamp
    // `int_requested_at_` each tick, EXTENDING the effective 32/36-
    // cycle window indefinitely and causing extra INT acceptances
    // when the CPU exits an ISR via EI within the window). Initial
    // value true matches `Im2Controller::reset()` default.
    bool     prev_pulse_int_n_   = true;

    // NR 0xC6 raw readback shadow — VHDL read (zxnext.vhd:6245):
    //   port_253b_dat <= '0' & nr_c6_int_en_2_654 & '0' & nr_c6_int_en_2_210
    // Bits 7 and 3 always read as 0. We store the 6 meaningful bits verbatim
    // so the read handler returns exactly what was written.
    uint8_t  nr_c6_uart_int_en_  = 0;

    // NR 0xA0 — Pi peripheral enable byte (G135). VHDL zxnext.vhd:1241,
    // 2278-2281, 5080, 5561, 6189. Reset 0x00 (zxnext.vhd:5080). Bit
    // fan-out:
    //   bit 5 = pi_uart_rxtx (UART1 RX/TX cross on Pi GPIO 14/15 mux)
    //   bit 4 = pi_uart_en   (UART1 GPIO 14/15 mux enable)
    //   bit 3 = pi_i2c1_en   (I2C1 GPIO 2/3 mux enable)
    //   bit 0 = pi_spi0_en   (SPI0 GPIO 7..11 mux enable)
    // Read mask per VHDL :6189:
    //   port_253b_dat <= "00" & nr_a0(5 downto 3) & "00" & nr_a0(0)
    // → mask 0x39, bits 7,6,2,1 read as 0.
    uint8_t  nr_a0_pi_peripheral_en_ = 0;

    // --- IM2 DMA delay enables (NextREG 0xCC / 0xCD / 0xCE) ---
    // VHDL zxnext.vhd:1259-1262, :5629-5637, :6257-6263.
    // NR 0xCC bit 7   = dma delay on NMI    (nr_cc_dma_int_en_0_7)
    // NR 0xCC bits 1:0 = dma delay enable for ULA/line ints (nr_cc_dma_int_en_0_10)
    // NR 0xCD bits 7:0 = dma delay enable for CTC channels 7:0 (nr_cd_dma_int_en_1)
    // NR 0xCE bits 6:4 = dma delay enable, UART1 Tx/Rx/Rx-error (nr_ce_dma_int_en_2_654)
    // NR 0xCE bits 2:0 = dma delay enable, UART0 Tx/Rx/Rx-error (nr_ce_dma_int_en_2_210)
    bool     nr_cc_dma_delay_on_nmi_   = false;  ///< NR 0xCC bit 7
    uint8_t  nr_cc_dma_delay_en_ula_   = 0;      ///< NR 0xCC bits 1:0
    uint8_t  nr_cd_dma_delay_en_ctc_   = 0;      ///< NR 0xCD bits 7:0
    uint8_t  nr_ce_dma_delay_en_uart1_ = 0;      ///< NR 0xCE bits 6:4
    uint8_t  nr_ce_dma_delay_en_uart0_ = 0;      ///< NR 0xCE bits 2:0
    bool     im2_dma_delay_latched_    = false;  ///< VHDL zxnext.vhd:2005-2007

    // --- Joystick IO-mode pin7 (NR 0x0B joy_iomode) ---
    // Now owned by `iomode_` (member above). Phase 2 Wave 2 Agent E
    // migrated the standalone `joy_iomode_pin7_` shadow into the IoMode
    // class — read it via iomode_.pin7() and update it via the NR 0x0B
    // write handler + the CTC ch3 ZC/TO callback (see emulator.cpp init).

    // --- Phase 1 scaffold: test-only NMI/hotkey injection fields ---
    // Set by inject_hotkey_m1/drive/sw_nmi_mf/sw_nmi_divmmc. Phase 2
    // Agent I (2026-04-21) ANDs them with NR 0x06 bits 3/4 in the
    // nmi_assert_mf() / nmi_assert_divmmc() accessors above. Production
    // code never touches these — the real hotkey source is the host SDL
    // event loop and the real software-NMI source is NR 0x02 strobe
    // (both still unwired, see memory/project_nmi_fragmented_status.md).
    bool     test_hotkey_m1_           = false;
    bool     test_hotkey_drive_        = false;
    bool     test_sw_nmi_mf_           = false;
    bool     test_sw_nmi_dmmc_         = false;

    // --- Phase 2 Agent I: NR 0x06 bits 3/4 storage ---
    // VHDL zxnext.vhd:5165-5166 — written by the NR 0x06 write handler
    //   nr_06_button_drive_nmi_en <= nr_wr_dat(4);
    //   nr_06_button_m1_nmi_en    <= nr_wr_dat(3);
    // Reset value is '0' (VHDL signal default; the soft/hard reset block
    // does not re-clear them but they start at '0' at power-on, matching
    // the fact that NextZXOS firmware explicitly enables the buttons).
    bool     nr_06_button_m1_nmi_en_    = false;  ///< VHDL nr_06_button_m1_nmi_en
    bool     nr_06_button_drive_nmi_en_ = false;  ///< VHDL nr_06_button_drive_nmi_en

    // NR 0x06 bit 6 — `nr_06_internal_speaker_beep` (VHDL zxnext.vhd:5163).
    // Combined with NR 0x08 bit 4 (`nr_08_internal_speaker_en`) it forms
    // the `beep_spkr_excl` wire feeding `audio_mixer.exc_i`
    // (VHDL zxnext.vhd:6504). Power-on default '0' (VHDL signal default;
    // reset block does not re-clear it explicitly but it starts at '0').
    bool     nr_06_internal_speaker_beep_ = false;

    // NR 0x06 bit 2 — `nr_06_ps2_mode` (VHDL zxnext.vhd:1111, :5167-5169).
    // Power-on default '0'.  Authoritative storage so that the NR 0x06
    // read handler (G56 cluster A — VHDL zxnext.vhd:5900 read formula)
    // can compose bit 2 without going through the raw NextReg shadow
    // store (which would echo every write blindly, including writes
    // outside config_mode that VHDL gates out at line 5167).
    bool     nr_06_ps2_mode_ = false;

    // NR 0x05 bit 0 — effective (frame-edge-latched) copy of
    // `nr_05_scandouble_en`. VHDL zxnext.vhd:6702 latches
    // `eff_nr_05_scandouble_en <= nr_05_scandouble_en` at every
    // `video_frame_sync`; the NR 0x05 read mux (:5897) surfaces the
    // effective copy, not the pending FF (Task 58). Latched in
    // begin_new_frame(), seeded in init(), re-derived in load_state()
    // (snapshots are frame-edge, pending == effective). Not
    // serialised. The bit-2 analogue (`eff_nr_05_5060`) lives in
    // VideoTiming::refresh_60hz().
    bool     eff_nr_05_scandouble_en_ = false;

    // Effective (frame-edge-latched) copy of NR 0x09 bits 1:0
    // (`nr_09_scanlines`). VHDL zxnext.vhd:6701 latches
    // `eff_nr_09_scanlines <= nr_09_scanlines` in the SAME
    // `video_frame_sync` block as the two NR 0x05 effective copies, and
    // the NR 0x09 read mux (:5909) surfaces the effective copy, not the
    // pending FF that the NR 0x09 write (:5859-5860) and the F7 hotkey
    // increment (:5861-5863) drive. Same lifecycle as
    // `eff_nr_05_scandouble_en_`: latched in begin_new_frame(), seeded in
    // init(), re-derived in load_state(), not serialised. No behavioural
    // consumer in jnext (o_VIDEO_SCANLINES drives the VGA scan doubler,
    // zxnext.vhd:1620) — this exists for VHDL-faithful read-back.
    uint8_t  eff_nr_09_scanlines_ = 0;

    // NR 0x81 — Expansion bus control (VHDL zxnext.vhd:1222-1227).
    // Wave C (TASK-NMI-SOURCE-PIPELINE-PLAN) stores the raw byte for
    // VHDL-faithful read-back; bit 5 (`expbus_nmi_debounce_disable`) is
    // forwarded live to NmiSource. Other bits are inert until expansion
    // bus emulation arrives. Power-on default '0' (VHDL signal defaults).
    uint8_t  nr_81_ = 0;  ///< VHDL expbus_ula_override / nmi_debounce_disable / clken / fdc / speed

public:
    /// Compose the 14-bit im2_dma_int_en mask from NR 0xCC/0xCD/0xCE bits.
    /// VHDL zxnext.vhd:1957-1958.  Returned bit layout (MSB to LSB):
    ///   bit 13 = NR CE[6]  (UART1 Tx)
    ///   bit 12 = NR CE[2]  (UART0 Tx)
    ///   bit 11 = NR CC[0]  (ULA)
    ///   bits 10:3 = NR CD[7:0]  (CTC 7..0)
    ///   bit 2  = NR CE[5] | NR CE[4]  (UART1 Rx / Rx-error)
    ///   bit 1  = NR CE[1] | NR CE[0]  (UART0 Rx / Rx-error)
    ///   bit 0  = NR CC[1]  (line)
    uint16_t compose_im2_dma_int_en() const;

    /// Compute the next im2_dma_delay output given the three inputs, per
    /// VHDL zxnext.vhd:2007:
    ///   im2_dma_delay_next = im2_dma_int OR (nmi_activated AND nr_cc_bit7)
    ///                        OR (im2_dma_delay_prev AND dma_delay)
    /// Updates the latched previous value and returns the new output.
    bool update_im2_dma_delay(bool im2_dma_int, bool nmi_activated, bool dma_delay);

    /// Read-only view of the latched im2_dma_delay (for tests).
    bool im2_dma_delay() const { return im2_dma_delay_latched_; }

    /// G135 — NR 0xA0 Pi peripheral enable raw byte (zxnext.vhd:1241).
    /// Test-only readback of the stored byte (read handler returns the
    /// VHDL-masked composition, not this raw value).
    uint8_t  nr_a0_pi_peripheral_en() const { return nr_a0_pi_peripheral_en_; }

    /// G135 / VHDL zxnext.vhd:2278-2281 — bit fan-out accessors.
    bool pi_uart_rxtx() const { return (nr_a0_pi_peripheral_en_ & 0x20) != 0; }  ///< b5
    bool pi_uart_en()   const { return (nr_a0_pi_peripheral_en_ & 0x10) != 0; }  ///< b4
    bool pi_i2c1_en()   const { return (nr_a0_pi_peripheral_en_ & 0x08) != 0; }  ///< b3
    bool pi_spi0_en()   const { return (nr_a0_pi_peripheral_en_ & 0x01) != 0; }  ///< b0

    /// G135 — direct NR 0xA0 setter (test-only path; the production path
    /// goes through the NR 0xA0 write handler installed in init()).
    void set_nr_a0_pi_peripheral_en(uint8_t v) { nr_a0_pi_peripheral_en_ = v; }

private:

    // -----------------------------------------------------------------------
    // G65 — deferred CPU NR-write queue (see public method docs).
    // -----------------------------------------------------------------------
    bool                                     defer_cpu_nr_writes_ = false;
    // GH #265 — each deferred write carries the CLK_28 edge it commits on
    // (cpu_req + 1, zxnext.vhd:4758-4777), which the interrupt-status
    // handlers use; see nr_write_edge_.
    struct PendingNrWrite { uint8_t reg; uint8_t val; uint64_t edge; };
    std::vector<PendingNrWrite>              pending_cpu_nr_writes_;
    // The commit edge of the NextREG write being applied right now, for the
    // handlers whose effect is timed against interrupt requests (NR 0x20,
    // 0xC8-0xCA). Im2Controller::kNoTime outside a CPU write: the write is
    // then untimed (the debugger, a test harness, the Copper).
    uint64_t                                 nr_write_edge_ = ~uint64_t{0};

    // GH #265 — devices ticked between instructions (CTC, UART, MD6, the
    // frame/line interrupt requests and the IM2 latches) brought forward to
    // an edge INSIDE the instruction running, by a read or write that has to
    // see or order against them there. io_sync_edge_ is the last edge they
    // were ticked through, valid only for the execute() call whose serial is
    // io_sync_serial_; tick_devices_after_instruction() then ticks only the
    // rest of the instruction.
    bool     io_sync_valid_  = false;
    uint64_t io_sync_serial_ = 0;
    uint64_t io_sync_edge_   = 0;
    // The same for the TAP real-time player, in T-states into the
    // instruction (tap_ear_for_port_read()).
    bool     tap_sync_valid_  = false;
    uint64_t tap_sync_serial_ = 0;
    uint32_t tap_sync_ts_     = 0;
    /// Advance the real-time TAP deck over a slot of `slot_tstates` CPU T-states, minus what a port 0xFE read
    /// inside the slot already advanced it by, and refresh the EAR level. One body for the CPU and the DMA slots.
    void tap_tick_realtime_(uint32_t slot_tstates);

    // GH #395 - automatic tape play/stop. Host deck state: not serialised,
    // reset on every state load (tape position is excluded from rewind and
    // snapshots by design).
    bool             tape_auto_play_ = true;
    TapePollDetector tape_poll_;
    // GH #408 - fast-load pacing window (fastload_active()): set on every
    // trap-served block, counted down once per frame, and zeroed by init()
    // (every in-place reset or load), by load_state() (every state restore:
    // rewind, a debugger state load, the .jns round trip) and by
    // tape_deck_changed_(), so no window outlives the tape, the machine or the
    // timeline it was opened in.
    // Host pacing only: not serialised (a restored machine sprints again at
    // its next trapped block).
    uint32_t         tape_fastload_frames_left_ = 0;
    // GH #499 - fast-boot window (see arm_fast_boot()): frames left, and frames
    // run since it was armed (for the log line). Host pacing only, not serialised.
    uint32_t         fast_boot_frames_left_ = 0;
    uint32_t         fast_boot_run_ = 0;
    bool             fast_boot_hide_ = false;   // GH #544: armed with hide_screen; host presentation, not serialised
    uint64_t         fast_boot_stops_ = 0;   // DebugState::stops_resumed() when armed: a stop and resume closes the window
    /// Close the window, logging why (only when it was open).
    void close_fast_boot_(const char* reason);
    /// GH #408 - the one rule for a deck change: whatever replaces or empties
    /// the decks outside a state restore (load_tap, load_tzx, load_wav,
    /// eject_tape) calls this, and the old tape's window goes with it. A .jns
    /// tape reattach needs no call: load_jns runs load_state() first.
    void tape_deck_changed_() { tape_fastload_frames_left_ = 0; }
    /// One CPU read of the ULA port: count it, and resume a deck that auto play
    /// itself held (never start one that is not playing).
    void tape_auto_on_read_();
    /// Tick the TZX deck at `now`; a deck that goes on hold restarts the poll run.
    uint8_t tzx_deck_update_(uint64_t now);
    /// The hold policy a deck is given before it is ticked at `now`.
    bool tape_gap_hold_(uint64_t now) const;

    // GH #265 — the instruction slot just run, for finish_slot_interrupts():
    // the IM2 fabric is ticked once the slot's devices have raised their
    // requests, so a request raised during an instruction is resolved at
    // its end, not one instruction later.
    bool     slot_ran_instruction_ = false;
    // GH #276 §4.3 — was this slot the DMA's rather than the CPU's? A slot is
    // one or the other, never both, and `Event::source` is tagged from it at
    // the boundary drain. Read through slot_ran_dma().
    bool     slot_ran_dma_         = false;

    // GH #276 B2 — see debug_slot_pc().
    uint16_t debug_slot_pc_ = 0;

    /// GH #276 B2 — a `Stop` verdict from a drain on a path that does not pause
    /// immediately. run_frame() acts on its drain's return value directly;
    /// step_frame_slot() cannot, because debugger_step() may run several slots
    /// out of a HALT and has one place where it re-pauses. Latched, exactly like
    /// `data_bp_hit_`, and consumed in the same breath.
    bool event_stop_pending_ = false;

    /// GH #276 B2 — install the latch stamper on `debug_state_`: the
    /// {cycle, frame, pc, vc, hc} common header of §4.3, which only this class
    /// knows. Called once from init().
    void install_debug_latch_stamper_();

    /// The §4.2a rewind-wall refusal, shared by step_back() and rewind_to_cycle():
    /// records the frame for last_rewind_crossing_frame() and logs a user-facing
    /// line that points at the user guide.
    void refuse_rewind_into_mutation_(const char* what, uint64_t target_cycle, uint32_t frame);
    std::optional<uint32_t> rewind_crossing_frame_;

    /// GH #276 B2 — reconcile the debugger's event state with a machine that has
    /// just been REPLACED or RESET.
    ///
    /// THE ONE PLACE, called from `load_state()` (which every restore routes
    /// through — `load_state_bytes`, `step_back`, `rewind_to_frame`,
    /// `run_back_to_cycle`, a warm start, B4's bookmarks) and from `init()`
    /// (which is `soft_reset()` and B3's reconstruct). Putting it in each VERB
    /// was how `load_state_bytes()` came to be the one that forgot.
    ///
    /// THE DECISION, AND ITS REASONING (recorded here because nothing in B2
    /// recorded it): the subscription model is HOST-SIDE SESSION state and is
    /// deliberately NOT serialised — §4.2a's precedent is explicit, "a mutation
    /// is machine state, so the next frame-boundary snapshot carries it;
    /// interpreter state (script variables, `once` flags) is not", and `once`
    /// flags are `EventTable` state. A `Condition` and a `Handler` are closures
    /// over a subscriber's own interpreter and cannot be serialised at all. So a
    /// load must neither resurrect a subscription the user deleted nor delete one
    /// they added, exactly as it leaves the symbol table, the stop policy and the
    /// trace enable alone.
    ///
    /// What DOES have to be reconciled is the state that DESCRIBES the machine
    /// that has just gone:
    ///   * the latch ring — its entries carry a `pc`, `cycle` and `frame` from a
    ///     machine that no longer exists, so the next drain would attribute them
    ///     to the restored one. DISCARDED.
    ///   * `event_stop_pending_` — a pending Stop for an instruction that no
    ///     longer happened. CLEARED.
    ///   * `watch_stop_` / `magic_stop_` — CTL-13 evidence for a stop the load has
    ///     replaced. `unpause_()` clears them on a resume, but a load while paused
    ///     never unpauses. CLEARED.
    ///   * `EventTable::slot_page_` — the only piece that is a CACHE OF MACHINE
    ///     STATE (the MMU page map). RE-DERIVED from the restored `Mmu`, which is
    ///     the same defect as the missing initial seed wearing a second costume.
    ///   * the derived slot masks — re-published by the re-derive above.
    /// `debug_slot_pc_` is deliberately left: the next instruction overwrites it,
    /// and nothing between here and there can latch (a non-guest write cannot).
    /// `discard_ring` is false for a RESET: its own `Reset` event is already in
    /// the ring (latched before `init()` runs, so it carries the pre-reset cycle)
    /// and must survive the transition it reports.
    void debug_after_machine_transition_(bool discard_ring);

    /// The four arbiter bits DivMMC's automap decode needs for an M1 at `pc`
    /// (zxnext.vhd:3137-3138): `sram_pre_override(2)`, `sram_pre_override(0)`
    /// (which folds in config mode), `sram_altrom_en` for a read, and
    /// `sram_alt_128_n`. `mf_active` is the Multiface's `mf_mem_en` as it is
    /// BEFORE that M1's own 0x0066 latch. The `on_m1_prefetch` hook feeds them
    /// to `DivMmc::check_automap()`, and `predict_fetch()` to
    /// `DivMmc::active_on_m1()`: ONE function, so the prediction cannot use
    /// inputs the hook did not.
    struct M1AutomapGates {
        bool override_2;
        bool override_0;
        bool altrom_en_read;
        bool alt_128_n;
    };
    M1AutomapGates m1_automap_gates_(uint16_t pc, bool mf_active) const;

    /// The two overlays an M1 at `pc` itself switches, as that fetch will see
    /// them: DivMMC's automap (instant entry points, the hold) and the
    /// Multiface's 0x0066 latch. `predict_fetch()` and `predict_instruction_()`
    /// both start from this one answer.
    struct M1Overlays {
        bool divmmc;  ///< for the opcode fetch itself
        bool mf;
        bool hold;    ///< the DivMMC `hold` this M1 loads: what the cycles after it see
    };
    M1Overlays predict_m1_overlays_(uint16_t pc) const;

    /// The first four bytes of the instruction about to execute, as the CPU
    /// will read them: pure (no +3 floating-bus latch, no watchpoint). Every M1
    /// byte - the opcode and the inner bytes of a prefix chain - is read under
    /// the overlay ITS M1 selects, the DivMMC hold chained from one M1 to the
    /// next (Z80Cpu::fetch_prefix_chain_); the bytes that are no M1 (operands,
    /// the d and op of DD CB d op) under what the last M1 left. The debugger's
    /// trace, length reader and call-stack tracker use this, not the pre-M1 map.
    struct PredictedInstr {
        uint8_t b[4];
        Mmu::Route first;      ///< the route of the opcode fetch
        bool data_divmmc;      ///< the DivMMC overlay for a cycle after the last M1
        bool mf;
    };
    PredictedInstr predict_instruction_(uint16_t pc) const;

    /// GH #276 B2 §4.3 — latch `Scanline` / `Frame` / `IntAck` / `Nmi` /
    /// `Magic`. Out of line, each behind its own `has_kind()` gate.
    void debug_latch_scanline_(int raw_line);
    void debug_latch_frame_();
    void debug_latch_int_ack_(uint8_t vector);
    void debug_latch_nmi_();
    void debug_latch_magic_(uint16_t pc);
    uint32_t slot_tstates_         = 0;
    uint64_t slot_start_           = 0;
    uint32_t slot_d_               = 8;
    bool     slot_nmi_activated_   = false;
    uint32_t slot_m1_count_        = 0;   // opcode fetches (cpu_.on_m1_cycle)

    // Canonical ED 45 was decoded during the current instruction.
    // Multiface remains mapped while RETN executes, then unmaps at the
    // instruction boundary before the returned-to opcode is inspected.
    bool multiface_retn_pending_ = false;

    // -----------------------------------------------------------------------
    // Private helpers
    // -----------------------------------------------------------------------

    /// Schedule a full frame's worth of SCANLINE events into the scheduler,
    /// plus the frame's `cvc` reload (GH #290) and its VSYNC.
    void schedule_frame_events();

    /// GH #290 — the `cvc` reload, zxula_timing.vhd:457-462: on the
    /// `ula_max_hc` pulse of line `ula_min_vactive`, `cvc <= '0' &
    /// i_cu_offset`, and `i_cu_offset` is the NR 0x64 register itself
    /// (zxnext.vhd:6723). Scheduled once per frame by schedule_frame_events()
    /// at VideoTiming::cvc_reload_master_cycle_offset(). Nowhere else does
    /// an NR 0x64 write reach `cvc`.
    void reload_cvc_offset_();

    /// GH #290 — the offset the lines from THIS frame's `cvc` reload on
    /// count from: what the reload loaded once it has run, and until then the
    /// NR 0x64 register — the value it will load, as far as anything can know
    /// before it happens. Lines before the reload count from
    /// `video_timing_.cu_offset()`.
    uint8_t cvc_offset_after_reload_() const {
        return cvc_reload_done_ ? video_timing_.cu_offset() : copper_.offset();
    }

    /// The VHDL `cvc` counter (o_vc_cu) during master cycle @p master_cycle
    /// (clock_'s timeline, same frame as frame_cycle_): the copper-offset
    /// raster line, origin = first paper line, wrapping at c_max_vc, shifted
    /// by the NR 0x64 value it was last reloaded from (zxula_timing.vhd:455-472;
    /// GH #290 — not the live register). Read back by NR 0x1E/0x1F at
    /// io_read_sample_cycle() (GH #265).
    int cvc_at(uint64_t master_cycle) const;

    /// GH #265 — the master cycle whose value a port read sees, when the
    /// VHDL latches that value on the CLK_CPU falling edge inside clock
    /// @p io_clock (0..3: T1, the automatic wait, T2, T3) of the I/O machine
    /// cycle of the IN now executing: the last master cycle before that
    /// edge, since a latch takes the value its input held just before it.
    /// The edge follows every contention stretch charged up to and including
    /// that clock (Z80Cpu::io_clock_into_instruction()). clock_ only advances
    /// when an instruction completes, so without this every read would see
    /// the position at the instruction's START. Outside an instruction (test
    /// harness, debugger) it is clock_.get(); a DMA port read samples at its read cycle's latch edge
    /// (dma.vhd:163-181).
    uint64_t io_read_sample_cycle(unsigned io_clock) const;

    /// GH #635 - the CLK_CPU edge of the current slot at which the SPI master sees a CPU strobe on port
    /// 0xEB: the start of the I/O cycle's third clock (t80na.vhd:151-154, :334-352), clock stops excluded;
    /// 0 outside an instruction.
    int32_t spi_cpu_edge_() const;
    /// GH #635 - true when a strobe on port 0xEB reaches the SPI master: the port is enabled (NR 0x83 bit 3)
    /// and no host stream (a jnext facility) answers instead.
    bool spi_strobe_reaches_master_() const;

    /// A port read that is a bus cycle of the machine: the CPU's `IN` (inside execute()) or a DMA I/O source read
    /// (inside Dma::read_io). The readers that synchronise devices and tape to the read's own edge test this.
    bool io_read_in_bus_cycle_() const { return cpu_.executing() || dma_.in_io_read(); }

    /// GH #265 — the CPU rising edge at which the bus request of the
    /// instruction now executing asserts: IORQ and WR of a port write
    /// (t80na.vhd:148-150, the second clock of the I/O cycle — the port
    /// write callback runs once T1 is charged) or Z80N_dout of a NEXTREG
    /// opcode (t80n_mcode.vhd:1683-1684,1703-1704, the start of the machine
    /// cycle the opcode write is called at). clock_ outside an instruction.
    uint64_t io_request_edge() const;

    /// GH #265 — tick the devices normally ticked between instructions
    /// through CLK_28 edge @p device_edge and resolve the IM2 requests
    /// raised through @p im2_edge (<= device_edge). No-op outside an
    /// instruction, or for an edge already reached in this one.
    void sync_io_devices_to(uint64_t device_edge, uint64_t im2_edge);

    /// GH #265 — drain scheduler_ and irq_scheduler_ through @p cycle.
    void run_scheduled_until(uint64_t cycle);

    /// GH #265 — sync_io_devices_to() for a port read / port write in
    /// progress: the read's CLK_CPU-falling-edge data register load, or
    /// the CLK_28 edge a write strobe is taken on. No-op outside execute().
    void sync_for_port_read();
    void sync_for_port_write();

    /// GH #265 — the tape level a port 0xFE read inside an instruction
    /// latches: T-states from the instruction's start to the port_fe_dat_0
    /// load (tape_sample_offset()), the monotonic T-state that is
    /// (tape_sample_tstates(), for TZX/WAV) and the TAP player brought up to
    /// it (tap_ear_for_port_read(); step_one_instruction() then plays only
    /// the rest of the instruction).
    uint32_t tape_sample_offset() const;
    uint64_t tape_sample_tstates() const;
    uint8_t  tap_ear_for_port_read();

    /// GH #265 — for an interrupt-status NextREG read (NR 0x20, 0xC8-0xCA):
    /// inside an instruction, bring the interrupt sources up to the IN's
    /// port_253b_dat load edge and return it (Im2Controller::int_status()
    /// then counts the latches set before it); outside, kNoTime — the
    /// latches as they stand.
    uint64_t im2_status_read_edge();

    /// GH #265 — clear an interrupt status bit from an NR 0xC8-0xCA write,
    /// on the edge the write commits on when it came from the CPU.
    void clear_im2_status(Im2Controller::DevIdx d);

    /// GH #265 — tick the IM2 fabric for the instruction slot just run and
    /// set the CPU's /INT window for the next boundary. Called at the end of
    /// tick_devices_after_instruction() (and by run_frame()'s data-breakpoint
    /// exit, which skips the device ticks).
    void finish_slot_interrupts();
    void finish_slot_interrupts_full();   ///< its path with work to do

    /// GH #262 — an IN from a port with LSB 0xDF that the mouse decode does
    /// not claim. VHDL zxnext.vhd:2674 decodes it as `port_1f` (Kempston 1)
    /// only when port_dac_mono_AD_df_io_en (NR 0x84 b7) AND NOT
    /// port_mouse_io_en (NR 0x83 b5) AND port_1f_io_en (NR 0x82 b6) AND
    /// port_1f_hw_en all hold; otherwise no decode answers the read, which
    /// returns cpu_di's X"FF" (:1877). Shared by the LSB-0xDF handler and
    /// the three mouse handlers, whose own decode (:2668-2670) drops out
    /// when the mouse is disabled.
    uint8_t port_df_read();

    /// Called by the SCANLINE event handler for scanline `line`.
    void on_scanline(int line);

    /// Capture every end-of-row per-line render lane (fallback, ULA enable,
    /// stencil, blend, NR 0x6B b7, NR 0x14, ULA clip, LoRes, border, sprite
    /// and ULA controls, tilemap scroll/fetch/output) for framebuffer row
    /// `fb_row` from the live registers. The one list both callers use —
    /// on_scanline() at the end of each displayed raw line and
    /// end_of_frame() for row 255 at 60 Hz — so the two cannot disagree
    /// about which lanes a row carries (GH #264).
    void snapshot_row_render_state(int fb_row);

    /// Called by the VSYNC event handler.
    void on_vsync();

    /// Step the Copper for `count` 28-MHz cycles starting at master cycle
    /// `begin`. VHDL `device/copper.vhd:54-119` runs at the i_CLK_28
    /// rising edge — at most one MOVE / WAIT-compare per 28 MHz cycle.
    /// Pre-G117 jnext stepped the Copper exactly once per Z80
    /// instruction, collapsing dense Copper bursts (e.g. tilemap
    /// effects with 32 MOVEs/scanline) into 1-2 effective writes per
    /// scanline. This helper restores per-cycle granularity.
    ///
    /// GH #272 — `begin` is explicit rather than derived from
    /// `clock_.get() - count` because an instruction's window is stepped
    /// in SEGMENTS, split at the row boundaries inside it. See
    /// advance_copper_across_row_boundaries().
    void tick_copper_for_master_cycles(uint64_t begin, uint64_t count);

    /// GH #452 - the Copper's position at master cycle `cycle`: master cycles since
    /// hc_ula == 0 (`hc = line_mc >> 2`), cvc (0 .. lines per frame - 1), and the offset
    /// cvc counts from. The one rebase both the Copper step loop and the HALT batch use.
    struct CopperPos { int line_mc; int cvc; uint8_t cvc_offset; };
    [[gnu::always_inline]] inline CopperPos copper_position_at_(uint64_t cycle) const;

    /// GH #272 — advance the Copper across the master-cycle window this
    /// instruction consumed, stopping at every video-row boundary inside
    /// it so that the boundary's row work happens at the master cycle it
    /// is due, not at the instruction's end.
    ///
    /// Which framebuffer row a register write belongs to is decided by
    /// `on_scanline()` — it snapshots the finished row's render state
    /// (`snapshot_row_render_state`) and retags the per-scanline change
    /// logs. Those events live on `scheduler_` and are due at raw hc 0.
    /// Stepping the whole window first and firing them afterwards made a
    /// Copper MOVE that is physically AFTER a boundary land in the row
    /// BEFORE it whenever one Z80 instruction happened to straddle the
    /// boundary — so a group of MOVEs issued in horizontal blanking
    /// (`WAIT(n, 40)` releases at hc_ula 332 = raw hc 1 of the next raw
    /// line, copper.vhd:94 + zxula_timing.vhd:423-436) was split across
    /// two rows at a position that drifts with the CPU's phase. That is
    /// a flickering line: GH #272, reported against next-point's controls
    /// menu, where rows 167/248 turned pink on 3 frames in every 7.
    ///
    /// The walk is UNCONDITIONAL — not gated on `copper_.is_running()` —
    /// so a boundary falls at the same point in the cluster whether or
    /// not the Copper happens to be running. Gating it would make the
    /// row a deferred CPU NR write lands in depend on the Copper's mode,
    /// which is exactly the class of surprise this fixes.
    void advance_copper_across_row_boundaries(uint64_t master_cycles);

    /// Task 60a — the SINGLE shared per-instruction body: executes one
    /// CPU instruction (or one DMA burst when the DMA holds the bus, or
    /// one NOP-sized boot-hold step), including the trace record, the
    /// IM2-controller tick + set_nmi_activated push, the IM2-mode and
    /// pulse-mode /INT line polls, the RZX instruction count and the
    /// real-time tape tick, then advances the master clock and the DMA
    /// burst prescaler. Returns the 28 MHz master cycles consumed.
    ///
    /// Called by BOTH run_frame()'s inner loop and
    /// execute_single_instruction() so the two paths cannot drift again:
    /// the debugger single-step path used to hand-maintain a copy of
    /// this cluster and had silently lost im2_.tick(), both /INT polls
    /// and md6_.tick() — stepping through interrupt-driven code never
    /// delivered CTC/UART/ULA-frame interrupts.
    ///
    uint64_t step_one_instruction();

    /// GH #452 - the HALT batch. run_frame() calls halted_slot_() after a slot that left the CPU
    /// halted (and only then: the whole of it is out of line, because inline code in that loop cost
    /// every program, halting or not, instructions). It returns the master cycles of the whole window
    /// when the slot was a HALT repeat that stands for several, else 0: halt_batch_after_slot_() has
    /// proved that each further repeat would do exactly what the real one did (every gate and bound
    /// listed there) and absorbed them (CPU counters, master clock, DMA prescaler), and
    /// halt_batch_replay_() has replayed the PSG and the mixer repeat by repeat
    /// (TurboSound::tick_n() and Mixer::integrate_span(), entry points shaped like the replay so that
    /// nothing folds them into the per-slot functions) and switched the cluster's PSG / audio block
    /// off through `audio_off_`; config_ is never written.
    /// run_frame() then runs the ONE device cluster over the window (a second caller of it cost every
    /// slot of every program 1.2-1.6 % under the WebAssembly build), whose silent branch calls
    /// halt_batch_end_() to switch the PSG / audio block back on.
    uint64_t halted_slot_(uint64_t master_cycles);
    uint64_t halt_batch_after_slot_(uint64_t master_cycles, bool& batched);
    void halt_batch_replay_(uint64_t master_cycles);
    void poll_replay_(uint64_t master_cycles);
    void halt_batch_end_();
    uint64_t batch_window_limit_(uint64_t slot_start, uint64_t slot_mc, uint64_t need, bool& dma_waiting);

    /// GH #496 - the raster-poll batch. A read of NR 0x1E/0x1F (the handlers) notes the read in
    /// `poll_reads_` and raises `poll_watch_`; run_frame() then calls poll_slot_() after every slot,
    /// which watches ONE real pass of the loop the read belongs to (every instruction on a whitelist of
    /// side-effect-free ones, the CPU back in the state it started the pass in) and, with the shared
    /// batch gates, absorbs the further passes whose raster reads would return the same values. Returns
    /// the master cycles of the whole window, 0 when the slot is not batched. Transient: never saved.
    uint64_t poll_slot_(uint64_t master_cycles);
    void poll_note_read_(uint8_t reg, uint64_t sample, uint8_t value);
    uint8_t raster_reg_value_at_(uint8_t reg, uint64_t master_cycle) const;
    void poll_stop_() { poll_watch_ = false; poll_obs_.observing = false; poll_nreads_ = 0; }
    bool poll_start_(uint64_t master_cycles);

    static constexpr unsigned kPollMaxReads = 8;     ///< raster reads of one pass
    static constexpr unsigned kPollMaxSlots = 16;    ///< instructions of one pass (batch_pat_ holds them)
    struct PollRead { uint64_t sample; uint64_t serial; uint8_t reg; uint8_t value; };
    PollRead poll_reads_[kPollMaxReads] = {};        ///< the reads of the slot just executed (serial-stamped)
    unsigned poll_nreads_ = 0;
    bool     poll_read_overflow_ = false;
    struct PollObs {
        bool        observing = false;
        Z80Cpu::LoopState start{};      ///< the CPU after the anchor slot
        uint8_t     nr_selected = 0;
        uint8_t     r_start = 0;
        uint16_t    anchor_pc = 0;      ///< PC after the anchor slot (an IN of a raster register)
        uint16_t    prev_pc = 0;        ///< PC after the previous slot: where the next one starts
        uint64_t    prev_end = 0;       ///< master clock after the previous slot
        uint64_t    prev_serial = 0;    ///< execute serial of the previous slot
        unsigned    nslots = 0;
        unsigned    nreads = 0;
        PollRead    reads[kPollMaxReads] = {};
        uint64_t    pat[kPollMaxSlots] = {};
    } poll_obs_;
    static void pi_sample_thunk_(void* self);

    /// GH #452 - what a batched window replays: the real slot that decided the batch (`batch_first_mc_`, 0 when
    /// no batch is in flight) and then the slots `batch_pat_[0 .. batch_pat_n_)`, repeated. A HALT repeat
    /// is a pattern of one.
    uint64_t batch_first_mc_ = 0;
    uint64_t batch_pat_[16] = {};
    unsigned batch_pat_n_ = 0;
    bool     batch_silenced_ = false;   // a HALT batch's window is running with the cluster's PSG / audio block off
    bool     audio_off_ = false;        // what the device cluster tests: config_.silent, or batch_silenced_

    /// Task 60a — the shared post-instruction device-tick cluster:
    /// Copper (G117), deferred CPU NR-write drain (G65), contention /
    /// CPU-speed shadow commits, CTC + UART + MD6 ticks, IoMode UART
    /// injectors (G72), the NMI source pipeline + /NMI edge, PSG +
    /// audio, and the scheduler drain. run_frame() calls this AFTER its
    /// data-breakpoint check (which early-returns without running this
    /// tail — pre-existing behaviour, preserved).
    void tick_devices_after_instruction(uint64_t master_cycles);

    /// GH #207 — the SINGLE shared end-of-frame body: end-of-frame raster
    /// snapshot, `frame_cycle_` advance to `frame_end`, the boot-hold
    /// countdown, the last-row display-state snapshots, the frame render
    /// (or the sprite-side-effects-only pass), video/RZX capture, and the
    /// phantom-typist / auto-type / membrane-scan per-frame ticks.
    ///
    /// Called by BOTH run_frame() (once its loop reaches `frame_end`) and
    /// step_frame_slot(), for the same reason step_one_instruction() is
    /// shared: the debugger's stepping path had NO frame boundary at all, so
    /// begin_new_frame() was never reached again once the debugger paused and
    /// nothing scheduled per frame — the ULA frame interrupt above all — ever
    /// fired again.
    void end_of_frame(uint64_t frame_end);

    /// GH #207 — one instruction slot plus the per-FRAME bookkeeping that
    /// run_frame() performs around its own loop: begin a frame if none is in
    /// flight, run the shared per-instruction body, and end the frame once
    /// the clock reaches its last cycle. Returns the master cycles consumed.
    /// Only debugger_step() calls it.
    uint64_t step_frame_slot();

    /// G65 — deferred CPU NR-write commit. VHDL `zxnext.vhd:4769-4777`
    /// edge-detects CPU write requests (cpu_requester → cpu_requester_d
    /// → cpu_req latch), so CPU NR writes reach the bus 1+ cycles after
    /// the OUT instruction asserts the request. When a Copper MOVE rises
    /// on the same 28 MHz cycle as the CPU's request edge, the priority
    /// mux selects Copper, then CPU's held request commits the next
    /// cycle — final NR value is CPU's, not Copper's.
    ///
    /// jnext models this as: while inside the per-instruction tick
    /// (set_defer_cpu_nr_writes(true) below), CPU NR writes via port
    /// 0x253B enqueue here instead of committing through NextReg.
    /// Once the Copper has been stepped across the window, the queue is
    /// drained so CPU writes apply LAST in it. If both Copper and CPU
    /// touched the same NR, the CPU value wins — matching VHDL's "Copper
    /// writes first, CPU held over by one cycle, both writes happen, CPU
    /// value persists" semantic. GH #272 — a video-row boundary inside
    /// the window splits that drain at the boundary's own master cycle,
    /// by each write's commit edge; within each segment the ordering
    /// above is unchanged.
    void enqueue_cpu_nr_write(uint8_t reg, uint8_t val);
    /// Commit every enqueued CPU NR write whose commit edge is strictly
    /// before `edge_limit`, leaving the rest queued. `kNoEdgeLimit`
    /// commits the lot.
    ///
    /// GH #272 — each PendingNrWrite already carries the 28 MHz edge it
    /// commits on (`io_request_edge() + 2`), so when the instruction's
    /// window is split at a row boundary the writes can be placed on the
    /// side of that boundary they physically belong to. Without the
    /// limit, splitting the window would push EVERY deferred CPU write
    /// past the boundary — including ones whose edge precedes it — and
    /// so make a CPU write land one row LATE, reversing the one-
    /// directional bound documented for GH #170 (a write can land early,
    /// never late).
    static constexpr uint64_t kNoEdgeLimit = ~uint64_t{0};
    void flush_pending_cpu_nr_writes(uint64_t edge_limit = kNoEdgeLimit);
    void set_defer_cpu_nr_writes(bool v) { defer_cpu_nr_writes_ = v; }
    bool defer_cpu_nr_writes() const { return defer_cpu_nr_writes_; }

    /// G163 — re-evaluate line-interrupt schedule on every
    /// NR 0x22 / NR 0x23 / NR 0xC4 (bit 1 mirror) write and at frame
    /// start. VHDL `zxula_timing.vhd:577` fires every cycle when
    /// `(hc_ula==255 AND cvc==int_line_num)` — fully dynamic.
    /// Mid-frame retargeting (e.g. parallax.nex's chained line-IRQ
    /// chain rewriting NR 0x23 to schedule the next firing line) was
    /// silently swallowed pre-fix because the line-int event was
    /// scheduled ONCE per frame in `run_frame()` and the
    /// NR 0x22 / NR 0x23 / NR 0xC4 write handlers only updated
    /// `VideoTiming` state.
    ///
    /// NR 0xC4 bit 1 is a hardware mirror of NR 0x22 bit 1: both
    /// write the same `nr_22_line_interrupt_en` flip-flop
    /// (zxnext.vhd:5607-5610) which feeds `i_inten_line` of the
    /// line-int comparator (:6752), so the same reschedule
    /// requirement applies to every NR 0xC4 write.
    ///
    /// Shape: bumps `line_int_schedule_gen_` and schedules a fresh
    /// `EventType::CPU_INT` for the new target's master-cycle offset
    /// within the current frame; if that offset has already passed,
    /// rolls forward one frame (handles parallax's 8-bit `ADD 0x10`
    /// wrap from line 244 → 4). The lambda captures the gen by-value
    /// and no-ops at fire time if a later (re)schedule has bumped the
    /// counter — strict superset of "compare target at fire time"
    /// because it correctly handles same-target rewrites too.
    ///
    /// GH #290 — WHEN a change lands decides which compares it reaches. The
    /// compare at pixel c (hc_ula 255) is registered on the edge that ENDS the
    /// pixel (zxula_timing.vhd:574-583): it takes `i_inten_line` as it stands
    /// in cycle c+3, directly (zxnext.vhd:6752), but `int_line_num`, a CLK_7
    /// register loaded on the edge that STARTS the pixel (:563-572), i.e. the
    /// target as it stood in cycle c-1. So for a change visible from cycle
    /// @p lands_at (= e):
    ///   * c <= e-4 — enable and target both sampled before it: a compare
    ///     already scheduled there fires as scheduled;
    ///   * e-3 <= c <= e — the NEW enable with the OLD target (@p old_target);
    ///   * c >= e+1 — both new.
    /// Every live event is tracked in `line_int_pending_`, so the first class
    /// survives the generation bump.
    void reschedule_line_interrupt(uint64_t lands_at, uint16_t old_target);

    /// A change that lands now and leaves the target as it is: frame start,
    /// the cvc reload.
    void reschedule_line_interrupt() {
        reschedule_line_interrupt(clock_.get(),
                                  video_timing_.line_interrupt_target());
    }

    /// Schedule the line-interrupt request of the compare at master cycle
    /// @p compare in the current generation, and track it as live.
    void arm_line_interrupt_(uint64_t compare);

    /// GH #290 — the cycle an NR write being applied right now lands on: a
    /// deferred CPU write's commit edge (nr_write_edge_, GH #265), a Copper
    /// MOVE's own cycle (copper_step_cycle_), else the clock (the debugger, a
    /// test harness).
    uint64_t nr_write_lands_at_() const;
};
