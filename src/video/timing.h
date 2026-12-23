#pragma once
#include <cstdint>
#include "memory/contention.h"

struct RasterPos { uint16_t hc; uint16_t vc; };

/// GH #594 — the HDMI picture window (VHDL c_hdmi_xmin/xmax/ymin/ymax,
/// zxula_timing.vhd) relative to jnext's 320x256 framebuffer window, in 7 MHz
/// pixels (the framebuffer is 640 wide: double the x values). A negative
/// top/bottom (the 60 Hz modes) means HDMI crops that many framebuffer rows.
/// `ymin`/`ymax` are the raw vc bounds of the window.
struct HdmiWindow { int left, right, top, bottom; int ymin, ymax; };

/// Raster counter supporting multiple machine timing variants.
///
/// Counters are in the 7 MHz pixel-clock domain.
/// The CPU runs at 3.5 MHz so each T-state advances hc by 2 pixel ticks.
///
/// Counters (hc_max_ / vc_max_) hold VHDL c_max_hc / c_max_vc
/// (max-reached-before-wrap), so the period is c_max_+1.
///
/// 48K timing (PAL 50 Hz):
///   - VHDL c_max_hc=447 → 448 pixel ticks per line  (224 T-states per line)
///   - VHDL c_max_vc=311 → 312 lines per frame
///   - Active display: hc [128, 383], vc [64, 255]  → 256×192 pixels
///
/// 128K timing (ZX Spectrum 128K PAL):
///   - VHDL c_max_hc=455 → 456 pixel ticks per line
///   - VHDL c_max_vc=310 → 311 lines per frame
///   - Same active display window as 48K
///
/// Pentagon timing:
///   - VHDL c_max_hc=447 → 448 pixel ticks per line
///   - VHDL c_max_vc=319 → 320 lines per frame
///   - Same active display window
///
/// The output framebuffer is 320×256 (48 left/right border + 256 display +
/// 48 right border; 48 top + 192 display + 56 bottom border ≈ 256 rows).
class VideoTiming {
public:
    // Default machine constants (48K, 7 MHz domain) — VHDL-faithful c_max_*
    // (max-reached-before-wrap, NOT count). Period is c_max_+1.
    static constexpr int HC_MAX_DEFAULT  = 447;  // VHDL c_max_hc (48K); period = 448 ticks/line
    static constexpr int VC_MAX_DEFAULT  = 311;  // VHDL c_max_vc (48K); period = 312 lines/frame

    // Active display window (pixel addresses within 7 MHz domain).
    // DISPLAY_LEFT / DISPLAY_TOP are the 48K values and are NOT the answer for
    // another machine — 128K/+3 start at hc 136 and Pentagon at vc 80. Ask
    // display_origin() for the live machine's origin; these two exist for the
    // framebuffer geometry below and for the tests that pin the 48K constants.
    static constexpr int DISPLAY_LEFT   = 128;  // hc where active pixels start (48K)
    static constexpr int DISPLAY_TOP    = 64;   // vc where active pixels start (48K)
    static constexpr int DISPLAY_W      = 256;  // active pixel columns
    static constexpr int DISPLAY_H      = 192;  // active pixel rows

    // Border sizes in output pixels
    static constexpr int BORDER_LEFT    = 48;
    static constexpr int BORDER_RIGHT   = 48;
    static constexpr int BORDER_TOP     = 48;
    static constexpr int BORDER_BOTTOM  = 56;

    // Output framebuffer dimensions derived from borders + display
    static constexpr int FB_WIDTH  = BORDER_LEFT  + DISPLAY_W + BORDER_RIGHT;   // 352 — clipped to 320
    static constexpr int FB_HEIGHT = BORDER_TOP   + DISPLAY_H + BORDER_BOTTOM;  // 296 — clipped to 256

    void reset();

    /// Configure timing for the given machine type.
    /// Sets hc_max_ / vc_max_ / int_h_ / int_v_ / min_hactive_ / min_vactive_
    /// from the machine-specific constants and resets counters. The optional
    /// `refresh_60hz` argument selects the VHDL `i_50_60='1'` branch
    /// (zxula_timing.vhd:214-308) and overrides vc_max_, min_vactive_ and
    /// int_v_ accordingly. Pentagon has no 60 Hz VHDL branch, so the flag
    /// is silently ignored for that machine (50 Hz values retained).
    ///
    /// Delegates to init_timing() via default_machine_timing_for() — the
    /// VHDL constants are keyed on the TIMING axis (i_timing, tim_sel),
    /// not the machine personality (typ_sel).
    void init(MachineType type, bool refresh_60hz = false);

    /// Task 51 — configure timing directly from the tim_sel axis
    /// (VHDL `i_timing`, zxula_timing.vhd:43: 1XX = Pentagon, 010 = 128K,
    /// 011 = +3, else 48K; decoded to MachineTimingMode per
    /// zxnext.vhd:5761-5777). This is the entry point for RUNTIME NR 0x03
    /// machine-timing changes: the VHDL switches every c_* constant
    /// combinationally on `eff_nr_03_machine_timing` (latched at
    /// video_frame_sync, zxnext.vhd:6694-6703), so jnext re-inits at the
    /// same frame-edge seam (Emulator::begin_new_frame()).
    void init_timing(MachineTimingMode mode, bool refresh_60hz = false);

    /// Advance raster counters by the given number of CPU T-states.
    /// Each T-state at 3.5 MHz = 2 pixel ticks at 7 MHz.
    void advance(int tstates);

    RasterPos pos() const { return {hc_, vc_}; }

    /// True when hc/vc is within the 256×192 active display area.
    bool in_display() const;

    /// True once the counters have wrapped past the last line of the frame.
    bool frame_complete() const { return frame_done_; }
    void clear_frame_flag()     { frame_done_ = false; }

    /// Active HC_MAX for current machine type.
    int hc_max() const { return hc_max_; }
    /// Active VC_MAX for current machine type.
    int vc_max() const { return vc_max_; }

    /// Per-machine active-display origin (VHDL c_min_hactive / c_min_vactive,
    /// zxula_timing.vhd:147-312). Returns the (hc, vc) pixel-tick coordinates
    /// where the 256x192 active area starts for the current machine.
    RasterPos display_origin() const { return {min_hactive_, min_vactive_}; }

    /// Per-machine blanking limits — VHDL c_max_hblank / c_max_vblank
    /// (zxula_timing.vhd:158,166 Pentagon; :194,202 128K/+3 50 Hz;
    /// :228,236 128K/+3 60 Hz; :260,268 48K 50 Hz; :288,296 48K 60 Hz).
    ///
    /// The display is blanked while
    ///     (hc <= c_max_hblank) or (vc <= c_max_vblank)
    /// (zxula_timing.vhd:348-357), and c_min_hblank / c_min_vblank are 0 on
    /// every machine, so blanking is the CLOSED interval [0, c_max_*blank] of
    /// the RAW frame counters. Added for the debugger's raster indicator
    /// (GH #22), which must distinguish blanking from border; nothing else in
    /// jnext models blanking, because rendering is per-scanline.
    int max_hblank() const { return max_hblank_; }
    int max_vblank() const { return max_vblank_; }

    /// Number of raw-VC scanlines that fall ABOVE jnext's framebuffer
    /// top border (i.e. true vblank lines that are NOT visible in the
    /// rendered framebuffer). Per-machine because `min_vactive` varies:
    ///   * NEXT 50 Hz / 48K / 128K / +3 50Hz : min_vactive=64 → 32
    ///   * Pentagon                          : min_vactive=80 → 48
    ///   * 60 Hz overrides                   : min_vactive=40 → 8
    /// jnext's framebuffer geometry is fixed: top-border = `Renderer::DISP_Y`
    /// (32 rows). The conversion `framebuffer_row = vc - vblank_top()` maps
    /// raw VC scanlines onto the framebuffer correctly for every machine.
    /// Pre-G164v2 callers used `Renderer::DISP_Y` as the offset, which is
    /// numerically correct only for `min_vactive == 64` (a NEXT-family
    /// coincidence). See doc/issues/parallax-demo/PARALLAX-NEX-INVESTIGATION.md.
    /// GH #594 — the HDMI window around the 320x256 framebuffer window,
    /// derived from the VHDL c_hdmi_* constants (zxula_timing.vhd:172-175
    /// Pentagon, :208-211 / :242-245 128K+3 50/60 Hz, :274-277 / :302-305 48K
    /// 50/60 Hz) and the framebuffer origin (hc = c_min_hactive-32,
    /// vc = c_min_vactive-32, 320x256 7 MHz pixels).
    HdmiWindow hdmi_window() const {
        const int x0 = static_cast<int>(min_hactive_) - 32;
        const int y0 = static_cast<int>(min_vactive_) - 32;
        return { x0 - hdmi_xmin_, hdmi_xmax_ - (x0 + 319),
                 y0 - hdmi_ymin_, hdmi_ymax_ - (y0 + 255),
                 hdmi_ymin_, hdmi_ymax_ };
    }

    /// True under Pentagon timing (VHDL i_timing_pentagon).
    bool is_pentagon() const { return pentagon_; }

    int vblank_top() const {
        constexpr int kFbDispY = 32;  // matches Renderer::DISP_Y
        return static_cast<int>(min_vactive_) - kFbDispY;
    }

    /// ULA prefetch origin (VHDL zxula_timing.vhd:423: c_min_hactive - 12).
    /// The ULA begins fetching screen data 12 pixel-ticks before the active
    /// display window opens, so by the time hc reaches min_hactive_ the
    /// first byte is ready.
    ///
    /// This is the COMBINATIONAL compare value `ula_min_hactive` (:423),
    /// NOT the raw hc at which `hc_ula` reaches 0. The reset is registered
    /// (`process (i_CLK_7)`, :427-436), so `hc_ula == 0` lands one tick
    /// later, at `c_min_hactive - 11` (:344 "EVERYTHING BELOW DELAYED ONE
    /// PIXEL FROM FRAME COUNTER"; GH #181). Callers must apply that +1
    /// themselves where it matters — `AttributeMux::hc_fetch()` does
    /// (attribute_mux.h:271-293), and the Copper takes it via
    /// `hc_ula_zero_raw_hc()` below (GH #181); the contention path
    /// (z80_cpu.cpp `to_ula_counters()`) is provably invariant to it and
    /// deliberately does not (GH #183, rows CT-GH183-01..05). Do not
    /// change the value returned here without auditing all three.
    int ula_prefetch_origin_hc() const {
        return static_cast<int>(min_hactive_) - 12;
    }

    /// Raw `hc` at which the ULA pixel counter `hc_ula` reads ZERO
    /// (GH #181).
    ///
    /// `hc_ula` is a REGISTERED counter reset one 7 MHz tick after the
    /// raw frame counter `hc` matches `ula_min_hactive`
    /// (zxula_timing.vhd:423-436):
    ///
    ///     ula_min_hactive <= c_min_hactive - 12;               -- :423
    ///     ula_max_hc      <= '1' when hc = ula_min_hactive;    -- :424
    ///     process (i_CLK_7): if ula_max_hc = '1' then hc_ula <= 0
    ///                        else hc_ula <= hc_ula + 1;        -- :427-436
    ///
    /// The reset takes effect on the edge AFTER `hc = ula_min_hactive`,
    /// by which time `hc` has itself advanced to `ula_min_hactive + 1`
    /// — the "EVERYTHING BELOW DELAYED ONE PIXEL FROM FRAME COUNTER"
    /// note at zxula_timing.vhd:344. So
    ///
    ///     hc_ula == 0  <=>  hc == c_min_hactive - 11
    ///
    /// which is exactly the origin `AttributeMux` already derives (see
    /// attribute_mux.h:281, empirically FUSE-verified in Task 54).
    /// For the 128K/Next 50 Hz slot (`c_min_hactive = 136`) that is 125.
    int hc_ula_zero_raw_hc() const {
        return ula_prefetch_origin_hc() + 1;
    }

    // ---------------------------------------------------------------
    // Section 4 / Section 5 — per-machine interrupt position
    // (zxula_timing.vhd:155,163 / :187,199 / :189,199 / :257,265
    //  + 60 Hz branches at :221/:233 / :223/:233 / :285/:293).
    //
    // The VHDL `c_int_h` / `c_int_v` are emitted to the timing block
    // and combined with the inten_ula_n gate at :548-557 to fire the
    // ULA-frame interrupt pulse. Both are per-machine (varies with
    // `i_timing(2..0)`) and per-refresh (varies with `i_50_60`).
    // ---------------------------------------------------------------

    /// Per-machine ULA-interrupt position
    /// (VHDL c_int_h / c_int_v, zxula_timing.vhd:155-293).
    RasterPos int_position() const { return {int_h_, int_v_}; }

    /// True when this instance was configured for the 60 Hz VHDL branch
    /// (i_50_60='1'). Pentagon has no 60 Hz branch — the flag is reset
    /// to false for that machine even if init() was called with true.
    bool refresh_60hz() const { return refresh_60hz_; }

    // ---------------------------------------------------------------
    // Wave E — Line interrupt + ULA interrupt mechanism
    // (zxula_timing.vhd:547-583). The VHDL feeds three inputs to the
    // timing block:
    //   * i_inten_ula_n  — active-LOW ULA-interrupt gate. Drives the
    //     per-frame pulse at (hc==c_int_h, vc==c_int_v) per :551.
    //   * i_inten_line   — active-HIGH line-interrupt enable; fed from
    //     nr_22_line_interrupt_en (zxnext.vhd:6752).
    //   * i_int_line     — 9-bit target-line register fed from
    //     nr_23_line_interrupt (zxnext.vhd:6753). The VHDL stores the
    //     target as `int_line_num = (line==0) ? c_max_vc : line - 1`
    //     (:566-570), so target=0 fires at the frame-boundary wrap
    //     (cvc == c_max_vc) while target=N fires one line earlier
    //     than the CPU-visible line.
    //
    // The pulses are 7 MHz one-shots on real hardware. For Wave E we
    // expose them as per-advance() counters so tests can assert the
    // mechanism fires (or not) across a whole frame. The per-machine
    // INT position (S14.01/02/03) is out of scope — those rows stay
    // as VideoTiming F-skips until the per-machine accessor expansion.
    // ---------------------------------------------------------------

    /// Mirror of the VHDL `i_inten_ula_n` gate. Stored in ACTIVE-HIGH
    /// form here (`true` = interrupts enabled = VHDL `inten_ula_n='0'`).
    /// Default at reset is `true` (enabled) — matches the practical
    /// VHDL power-on where port_ff_interrupt_disable defaults '0'.
    void set_interrupt_enable(bool enabled) { inten_ula_ = enabled; }
    bool interrupt_enable() const            { return inten_ula_; }

    /// NR 0x22 bit 1 — line-interrupt enable (VHDL `i_inten_line`,
    /// zxnext.vhd:6752). Active-HIGH.
    void set_line_interrupt_enable(bool enabled) { inten_line_ = enabled; }
    bool line_interrupt_enable() const            { return inten_line_; }

    /// 9-bit line-interrupt target (VHDL `i_int_line`,
    /// zxnext.vhd:6753 — nr_22 bit 0 = MSB, nr_23 = low 8 bits).
    /// Stored raw; render-time conversion to `int_line_num` per VHDL
    /// zxula_timing.vhd:566-570.
    void     set_line_interrupt_target(uint16_t target) { int_line_target_ = static_cast<uint16_t>(target & 0x1FF); }
    uint16_t line_interrupt_target() const              { return int_line_target_; }

    /// Pulse counters: number of times the corresponding pulse has
    /// fired since the last `clear_int_counts()`. Each advance() that
    /// crosses the trigger condition increments the counter once.
    ///
    /// *** Test-observable surface only (2026-04-23). *** The jnext
    /// Emulator currently schedules frame/line interrupts through local
    /// fields in `Emulator` (see emulator.cpp NR 0x22/0x23 handlers +
    /// the scheduler in run_frame). No production VideoTiming instance
    /// is wired through the NR path, so these counters reflect only
    /// what test harnesses drive via `set_*_enable` + `advance`. Making
    /// them production-wired requires funnelling the Emulator scheduler
    /// through a `VideoTiming` member — tracked as a post-ULA-plan
    /// follow-up.
    int ula_int_pulse_count() const  { return ula_int_pulses_; }
    int line_int_pulse_count() const { return line_int_pulses_; }
    void clear_int_counts() {
        ula_int_pulses_  = 0;
        line_int_pulses_ = 0;
    }

    /// Compute the VHDL `int_line_num` from the raw target register.
    /// target==0 → c_max_vc (frame-boundary). target!=0 → target-1
    /// (VHDL zxula_timing.vhd:566-570). Public so the videotiming
    /// compliance suite (Section 6) can observe it directly.
    uint16_t int_line_num() const { return int_line_num_for(int_line_target_); }

    /// The same mapping for an arbitrary 9-bit @p target — the one a
    /// target written a moment ago still has in `int_line_num` (GH #290).
    uint16_t int_line_num_for(uint16_t target) const {
        if (target == 0)
            return static_cast<uint16_t>(vc_max_);
        return static_cast<uint16_t>(target - 1);
    }

    // ---------------------------------------------------------------
    // Section 7 — Production scheduler wiring (G106 / G107 / G109).
    // VHDL: zxula_timing.vhd:455-466 (cvc copper-offset reload),
    //       :548-557 (frame-INT pulse position), :563-583 (line-INT
    //       compare against cvc).
    // ---------------------------------------------------------------

    /// The offset `cvc` is counting from: the NR 0x64 value (`i_cu_offset`)
    /// it was last reloaded from, at `ula_min_vactive`
    /// (zxula_timing.vhd:457-462). The line-int comparator at :577 and the
    /// Copper (zxnext.vhd:3950) use `cvc`, not raw `vc`, so both factor this
    /// in.
    ///
    /// GH #290 — this is NOT the NR 0x64 register. That is
    /// `Copper::offset()`, written straight away and read back last-write-wins
    /// (zxnext.vhd:5442, :6090). `cvc` samples it only once per frame; at
    /// every other line boundary it just increments (:463-466), so a mid-frame
    /// write reaches this value at the next reload, which the Emulator performs
    /// at `cvc_reload_master_cycle_offset()` into each frame.
    void    set_cu_offset(uint8_t v) { cu_offset_ = v; }
    uint8_t cu_offset() const        { return cu_offset_; }

    /// GH #290 — where in the frame `cvc` reloads from `i_cu_offset`, in
    /// 28 MHz master cycles from the frame's raw (0, 0).
    ///
    /// zxula_timing.vhd:423-425 and :457-462: the reload happens on the
    /// `ula_max_hc` pulse (hc == c_min_hactive - 12) of the line where
    /// `ula_min_vactive` holds (vc == c_min_vactive). `cvc` is registered, so
    /// the reloaded value shows from the NEXT pixel, raw hc c_min_hactive - 11
    /// — `hc_ula_zero_raw_hc()`, the same seam every other `cvc` line starts
    /// at. An NR 0x64 write that commits before this cycle is loaded; one that
    /// commits on it or later waits a frame.
    uint64_t cvc_reload_master_cycle_offset() const {
        const uint64_t pixels_per_line = static_cast<uint64_t>(hc_max_) + 1;
        return (static_cast<uint64_t>(min_vactive_) * pixels_per_line
                + static_cast<uint64_t>(hc_ula_zero_raw_hc())) * 4;
    }

    /// Frame-INT firing offset within a frame, in 28 MHz master cycles.
    /// VHDL `int_ula <= '1' when (hc==c_int_h) and (vc==c_int_v)`
    /// (zxula_timing.vhd:551). Each 7 MHz pixel tick = 4 master cycles
    /// (28 MHz / 7 MHz). Returned offset is `(c_int_v * pixels_per_line
    /// + c_int_h) * 4`, where `pixels_per_line = c_max_hc + 1`.
    uint64_t frame_int_master_cycle_offset() const {
        const uint64_t pixels_per_line = static_cast<uint64_t>(hc_max_) + 1;
        return (static_cast<uint64_t>(int_v_) * pixels_per_line
                + static_cast<uint64_t>(int_h_)) * 4;
    }

    /// Line-INT firing offset within a frame, in 28 MHz master cycles.
    /// Returns the master-cycle count at which the line-int pulse fires
    /// when enabled, accounting for:
    ///   - target=0 → fires at frame-boundary line c_max_vc (VHDL :567);
    ///   - target=N → fires at cvc=N-1 (VHDL :569);
    ///   - cu_offset shift: line-int compares cvc, where cvc is reloaded
    ///     from cu_offset at ula_min_vactive (VHDL :462).
    /// Pulse fires when `hc_ula = 255` (VHDL :577 — "occurs before the
    /// line is drawn", :560). `hc_ula` reads 0 at raw hc
    /// `hc_ula_zero_raw_hc()` = c_min_hactive - 11 (the reset is registered,
    /// :423-436, GH #181), so the pulse is at raw hc c_min_hactive - 11 + 255:
    /// 380 on the 128K/Next timing, 372 on 48K and Pentagon — in the right
    /// border of the raw line whose cvc is `int_line_num`, one line BEFORE
    /// the target line's display. Like frame_int_master_cycle_offset(), this
    /// is the compare position; the one-tick delay of the registered
    /// `int_line` output (:574-583) is not modelled.
    /// GH #257 — this used to anchor the pulse at raw hc 0 of that line,
    /// ~380 pixels early, which put a line-interrupt handler's writes on the
    /// line before the one they land on in hardware.
    /// Solves cvc(vc) == int_line_num for vc, with cvc stepping at
    /// hc_ula == 0 (:457-470):
    ///   cvc = ((vc - min_vactive + cu_offset) mod (c_max_vc+1)) for the
    ///   part of raw line vc at or after hc_ula == 0 — which contains the
    ///   hc_ula == 255 point, so the solved vc is the raw line that fires.
    ///
    /// This overload assumes the whole frame counts from `cu_offset()`.
    uint64_t line_int_master_cycle_offset() const {
        return line_int_master_cycle_offset(cu_offset_);
    }

    /// GH #290 — the same, for a frame whose lines count from @p cu_offset.
    /// A frame whose `cvc` reloads a DIFFERENT value counts from two offsets,
    /// one either side of `cvc_reload_master_cycle_offset()`, and the solved
    /// position is only real on the side of the reload its offset belongs to
    /// — so the Emulator solves once per offset and keeps each answer only on
    /// its own side.
    uint64_t line_int_master_cycle_offset(uint8_t cu_offset) const {
        return line_int_master_cycle_offset(cu_offset, int_line_target_);
    }

    /// GH #290 — the same, for an explicit line-interrupt @p target instead
    /// of the current one: a compare in the pixel a target write lands in (or
    /// the three before it) still reads the OLD target's `int_line_num`.
    uint64_t line_int_master_cycle_offset(uint8_t cu_offset, uint16_t target) const {
        const uint64_t lines_per_frame  = static_cast<uint64_t>(vc_max_) + 1;
        const uint64_t pixels_per_line  = static_cast<uint64_t>(hc_max_) + 1;
        const uint64_t target_cvc       = int_line_num_for(target);
        // cvc(vc) = (vc - min_vactive + cu_offset) mod lines_per_frame
        //   ⇒ vc = (target_cvc + min_vactive - cu_offset) mod lines_per_frame
        const uint64_t vc_fire =
            (target_cvc
             + static_cast<uint64_t>(min_vactive_)
             + lines_per_frame
             - static_cast<uint64_t>(cu_offset))
            % lines_per_frame;
        // Raw hc of hc_ula == 255. It stays inside the raw line on every
        // timing (380 < 456, 372 < 448); the modulo keeps a wrap into the
        // next frame's raw line 0 a periodic position rather than an
        // out-of-frame offset.
        const uint64_t hc_fire =
            static_cast<uint64_t>(hc_ula_zero_raw_hc()) + 255;
        return ((vc_fire * pixels_per_line + hc_fire)
                % (lines_per_frame * pixels_per_line)) * 4;
    }

private:
    uint16_t hc_        = 0;
    uint16_t vc_        = 0;
    bool     frame_done_ = false;

    // Machine-type-dependent timing parameters (defaulting to 48K values).
    int hc_max_ = HC_MAX_DEFAULT;  // pixel ticks per line
    int vc_max_ = VC_MAX_DEFAULT;  // total lines per frame

    // Per-machine active-display origin (VHDL c_min_hactive / c_min_vactive,
    // zxula_timing.vhd:147-312). 50 Hz defaults shown; the 60 Hz override
    // path in init() shifts min_vactive_ to 40 (VHDL :237/:297).
    bool     pentagon_    = false;  // Pentagon timing (i_timing = 1XX): the border is sampled per pixel (GH #642)
    uint16_t min_hactive_ = 128;  // VHDL c_min_hactive (48K default, :261)
    uint16_t min_vactive_ = 64;   // VHDL c_min_vactive (48K default, :269)

    // Per-machine blanking limits (VHDL c_max_hblank / c_max_vblank).
    // 48K 50 Hz defaults (zxula_timing.vhd:260,268).
    int max_hblank_ = 95;
    int max_vblank_ = 7;

    // HDMI picture window (VHDL c_hdmi_xmin/xmax/ymin/ymax), 48K 50 Hz
    // defaults (zxula_timing.vhd:274-277). GH #594.
    int hdmi_xmin_ = 80;
    int hdmi_xmax_ = 439;
    int hdmi_ymin_ = 16;
    int hdmi_ymax_ = 303;

    // Section 4/5 per-machine interrupt position (VHDL c_int_h / c_int_v).
    // Defaults are the 48K 50 Hz values (zxula_timing.vhd:257,265).
    uint16_t int_h_         = 116;
    uint16_t int_v_         = 0;
    bool     refresh_60hz_  = false;  // VHDL i_50_60='1' selects 60 Hz branch

    // Wave E — line interrupt mechanism.
    bool     inten_ula_        = true;   // active-HIGH; true = VHDL inten_ula_n='0'
    bool     inten_line_       = false;
    uint16_t int_line_target_  = 0;
    int      ula_int_pulses_   = 0;
    int      line_int_pulses_  = 0;

    // The NR 0x64 value cvc was last reloaded from, at ula_min_vactive
    // (zxula_timing.vhd:457-462). Not the register itself — GH #290, see
    // cu_offset().
    uint8_t  cu_offset_        = 0;
};
