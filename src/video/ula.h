#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>
#include "memory/attribute_mux.h"
#include "video/border_timing.h"

class Mmu;
class Ram;
class PaletteManager;

namespace jnext { namespace save { class StateDesc; } }

/// Timex ULA screen mode, selected via port 0xFF.
///
/// Port 0xFF bit layout:
///   bits 2:0  = screen bank (0 = primary 0x4000, 1 = alternate 0x6000)
///   bits 5:3  = video mode
///
/// Only the mode bits (5:3) are decoded here; the screen bank field is used by
/// STANDARD_1 mode and is implicit in HI_COLOUR / HI_RES.
enum class TimexScreenMode : uint8_t {
    STANDARD   = 0,  ///< Normal ULA 256×192; pixel+attr from 0x4000/0x5800
    STANDARD_1 = 1,  ///< Alternate screen: pixel+attr from 0x6000/0x7800
    HI_COLOUR  = 2,  ///< 256×192; pixels from 0x4000, per-row-column attr from 0x6000
    HI_RES     = 6,  ///< 512-wide monochrome rendered natively (s0/s1 byte-interleaved per VHDL)
};

/// ULA pixel renderer.
///
/// Renders the full 640×256 output frame into a uint32_t (ARGB8888) framebuffer
/// by reading pixel data and attributes from VRAM via the MMU.
///
/// Layout of the 640×256 output framebuffer (G104 canonical 640px):
///
///   ┌──────────────────────────────────────┐
///   │         32px top border              │  rows 0–31
///   ├────┬─────────────────────────┬───────┤
///   │ 64 │  512×192 display area   │  64   │  rows 32–223
///   │ px │                         │  px   │
///   ├────┴─────────────────────────┴───────┤
///   │         32px bottom border           │  rows 224–255
///   └──────────────────────────────────────┘
///
/// Left/right borders are each 64 pixels wide (64 + 512 + 64 = 640).
/// Top and bottom borders are each 32 rows (32 + 192 + 32 = 256), symmetric.
/// In STANDARD/STANDARD_1/HI_COLOUR each source bit emits two adjacent
/// framebuffer cells (VHDL zxula.vhd:390-393 — lo-res shift register doubles
/// every shift_pbyte bit).  In HI_RES the renderer emits a true 512-pixel
/// display with bytes from screens 0 and 1 byte-interleaved
/// (VHDL zxula.vhd:389 — shift_reg_32 = pbyte_hi & abyte_hi & pbyte_lo & abyte_lo).
class Ula {
public:
    // Output framebuffer dimensions (G104: canonical 640).
    static constexpr int FB_WIDTH   = 640;
    static constexpr int FB_HEIGHT  = 256;

    // Active display area within the framebuffer
    static constexpr int DISP_X     = 64;   // left border width in output pixels
    static constexpr int DISP_Y     = 32;   // top border height in output pixels
    static constexpr int DISP_W     = 512;
    static constexpr int DISP_H     = 192;

    /// Reset ULA state to power-on defaults (preserves palette/RAM pointers).
    /// `hard` also clears the per-scanline change logs and per-line
    /// snapshots. A soft reset (`hard` = false, NR 0x02 bit 0 / F4) can land
    /// mid-frame, so it keeps them and records the port 0xFF, scroll and
    /// palette-selector resets in the logs at the current line — rows drawn
    /// before it keep what they showed (GH #263).
    void reset(bool hard = true) {
        ula_enabled_ = true;
        clip_x1_ = 0; clip_x2_ = 255; clip_y1_ = 0; clip_y2_ = 191;
        // Border = port_fe_reg(2:0), which every reset clears
        // (zxnext.vhd:3587-3593, 3601-3605): black, on hard and soft reset.
        border_colour_ = 0;
        if (hard)
            border_start_.fill(0);
        // The flash counter has no reset: zxula.vhd:474-480 only ever
        // increments flash_cnt, once a frame, and the zxula entity has no
        // reset input at all, so a soft reset leaves the flash phase running.
        // A hard `reset()` here is Emulator::init() building a machine, i.e.
        // POWER-ON: the counter takes its power-on value (see flash_counter_
        // below). That is also what the FPGA does on a HARD reset: NR 0x02
        // bit 1 or the hotkey assert o_RESET_HARD (zxnext.vhd:6959), and
        // zxnext_top_issue2.vhd:1236-1241 answers it with flashboot_start, a
        // multiboot RELOAD of the core from flash, so every register, flash_cnt
        // and the timing counters included, takes its power-on value again
        // (zxula.vhd:473-480 itself has no reset input). Only a soft reset
        // leaves the flash phase running.
        if (hard) {
            flash_counter_ = 1;
            flash_phase_ = false;
        }
        screen_mode_reg_ = 0;
        mode_ = TimexScreenMode::STANDARD;

        // Phase-1 scaffold state (VHDL zxnext.vhd:4987-5029 reset defaults).
        ula_scroll_x_coarse_ = 0;   // nr_26_ula_scrollx reset X"00"
        ula_scroll_y_        = 0;   // nr_27_ula_scrolly reset X"00"
        ula_fine_scroll_x_   = false; // nr_68_ula_fine_scroll_x reset '0'
        // VHDL zxnext.vhd:5002 — nr_42_ulanext_format reset = X"07".
        ulanext_format_      = 0x07;
        ulanext_en_          = false; // nr_43_ulanext_en reset '0'
        select_bgnd_argb_    = 0xFFFF00FFu; // NR $4A reset X"E3" expanded (zxnext.vhd:5014)
        ulap_en_             = false; // port_ff3b_ulap_en reset '0' (zxnext.vhd:4547)
        ulap_mode_           = 0;     // port_bf3b_ulap_mode reset "00" (zxnext.vhd:4529)
        ulap_index_          = 0;     // port_bf3b_ulap_index reset "000000" (zxnext.vhd:4530)
        alt_file_            = false; // port 0xFF bit 0 (screen bank) default 0
        // i_ula_shadow_en default '0'. Through the SETTER, never by direct
        // assignment: in VHDL this is ONE wire, so a reset cannot clear half
        // of it. Port 0x7FFD bit 3 lives in port_7ffd_reg, cleared
        // unconditionally at zxnext.vhd:3646-3648; it becomes
        // port_7ffd_shadow (:3768) and enters the ULA as the single port
        // i_ula_shadow_en (:4453), which drives BOTH the standard-mode force
        // (zxula.vhd:191) and the bank-5/bank-7 fetch select (zxula.vhd:210,267
        // -> zxnext.vhd:6651-6654). jnext mirrors that one wire in two members
        // and set_shadow_screen_en() is the only place that knows they are one
        // — a bare `shadow_screen_en_ = false` here left vram_use_bank7_ stuck,
        // so a soft reset out of a shadow-screen program kept fetching the dead
        // bank-7 buffer while the rebooted OS painted bank 5 (GH #226).
        // Identical to the old assignment for b == false: the surrounding
        // assignments are order-independent of both members.
        set_shadow_screen_en(false);
        border_clr_tmx_src_  = false; // hi-res/tmx border route selector (Wave D)

        // Active-palette selectors (NR 0x43 b1-3, NR 0x6B b4 — zxnext.vhd:
        // 5004-5009, 5036-5037), mirrored from the PaletteManager.
        active_ula_palette_  = false;
        active_l2_palette_   = false;
        active_spr_palette_  = false;
        active_tm_palette_   = false;

        // GH #263 — a soft reset records port 0xFF (zxnext.vhd:3613-3614),
        // the scroll (:4987-4989, :5029) and the selectors in their logs at
        // the current line, and keeps every log and per-line snapshot.
        if (!hard) {
            log_port_ff_change();
            log_scroll_change();
            log_palsel43_change();
            log_palsel6b_change();
            return;
        }

        // Per-scanline port-0xFF change-log (G07).
        port_ff_count_           = 0;
        current_line_            = 0;
        port_ff_render_cursor_   = 0;
        port_ff_overflow_warned_ = false;
        baseline_port_ff_        = screen_mode_reg_;
        // Per-scanline scroll change-log (G08).
        scroll_change_count_       = 0;
        current_scroll_line_       = 0;
        scroll_render_cursor_      = 0;
        scroll_overflow_warned_    = false;
        baseline_scroll_x_coarse_  = 0;
        baseline_scroll_y_         = 0;
        baseline_fine_scroll_x_    = 0;
        // Per-scanline active-palette selectors (G10).
        palsel43_change_count_     = 0;
        palsel43_render_cursor_    = 0;
        palsel43_overflow_warned_  = false;
        baseline_active_ula_pal_   = false;
        baseline_active_l2_pal_    = false;
        baseline_active_spr_pal_   = false;
        palsel6b_change_count_     = 0;
        palsel6b_render_cursor_    = 0;
        palsel6b_overflow_warned_  = false;
        baseline_active_tm_pal_    = false;
        palsel_current_line_       = 0;
        // Per-scanline control snapshot (GH #256): inactive until the next
        // frame initializes it, so the live reset defaults above apply.
        control_per_line_active_ = false;
    }

    /// Set the palette manager reference (must be called before rendering).
    void set_palette(PaletteManager* pal) { palette_ = pal; }

    /// Set the RAM reference for direct VRAM access (bypasses MMU, like real hardware).
    void set_ram(Ram* ram) { ram_ = ram; }
    /// Dedicated bank-7 lower-half BRAM (VHDL bank7_ram dpram2); wired by
    /// Emulator::init from Mmu::bank7_bram(). Null = legacy page-14 fallback.
    void set_bank7_bram(const uint8_t* p) { bank7_bram_ = p; }
    /// Dedicated bank-5 16K VRAM (VHDL bank5_ram dpram2, zxnext.vhd:6558;
    /// ULA port-B fetch at :6633-6661). Wired by Emulator::init from
    /// Mmu::bank5_vram() on Next machines; null = legacy physical-page-10
    /// fallback (standalone machines, unit tests). Task 25.
    void set_bank5_vram(const uint8_t* p) { bank5_vram_ = p; }

    /// Set the border colour (bits 2:0 from ULA port 0xFE write).
    void set_border(uint8_t colour) { border_colour_ = colour & 0x07; }
    uint8_t get_border() const { return border_colour_; }

    /// The ARGB colour a border pixel has leaving the ULA (encoder output,
    /// before the compositor), from the live members; @p select_bgnd_argb is
    /// the NR $4A fallback a ULAnext `select_bgnd` border resolves to.
    /// render_border_line() fills its row with this (GH #594).
    uint32_t border_argb(uint32_t select_bgnd_argb) const;
    /// The same for border colour @p colour (GH #642: a split's colour).
    uint32_t border_argb_for(uint8_t colour, uint32_t select_bgnd_argb) const;

    // ---- Border timeline (GH #642) ------------------------------------
    //
    // The ULA samples the border once per 8-pixel cell (per column on
    // Pentagon timing), so a port 0xFE write shows from the first cell sampled
    // after it (border_timing.h). A frame's border is the colour each extended
    // row starts with plus a time-ordered list of splits (x, colour) inside
    // the row. Rows are in framebuffer-row space, extended to
    // [border_timing::kRowMin, kRowMax) so the HDMI strip is covered; x is a
    // framebuffer column, extended to [kXMin, kXMax).

    /// One colour change inside a row: from column x on (until the next split).
    struct BorderSplit { int16_t x; uint8_t colour; };

    /// A timed write (port 0xFE) shown from (row, x) on. A write that keeps the
    /// colour is dropped at once. Sets the live colour.
    void border_write_at(uint8_t colour, int row, int x);

    /// Rows up to @p row get their start colour from the live colour, unless a
    /// timed write already fixed them. Untimed setters (set_border, soft
    /// reset, the debugger) reach the picture through this, line granular.
    void border_fix_rows_through(int row);

    /// The colour an extended row starts with (its first extended column).
    uint8_t border_start(int row) const {
        return border_start_[border_row_index(row)];
    }

    /// The splits of an extended row, in time order (empty for most rows).
    const std::vector<BorderSplit>& border_splits(int row) const {
        return border_splits_[border_row_index(row)];
    }

    /// The loaded `border_per_line` carries only the framebuffer rows: the
    /// rest start with the live colour and no split survives (GH #642).
    void border_timeline_after_load();

    /// Initialize all per-line border colours to current value (called at frame start).
    void init_border_per_line() {
        border_start_.fill(border_colour_);
        border_fixed_ = border_timing::kRowMin;
        if (border_split_count_ != 0) {
            for (auto& v : border_splits_) v.clear();
            border_split_count_ = 0;
        }
    }

    /// Get the start-of-row border colour for a given framebuffer line.
    uint8_t border_for_line(int line) const {
        if (line >= 0 && line < FB_HEIGHT) return border_start_[border_row_index(line)];
        return border_colour_;
    }

    /// Enable/disable ULA rendering (NextREG 0x68 bit 7).
    void set_ula_enabled(bool enabled) { ula_enabled_ = enabled; }
    bool ula_enabled() const { return ula_enabled_; }

    // Clip window (NextREG 0x1A, 4-write cycle)
    void set_clip_x1(uint8_t v) { clip_x1_ = v; }
    void set_clip_x2(uint8_t v) { clip_x2_ = v; }
    void set_clip_y1(uint8_t v) { clip_y1_ = v; }
    void set_clip_y2(uint8_t v) { clip_y2_ = v; }
    uint8_t clip_x1() const { return clip_x1_; }
    uint8_t clip_x2() const { return clip_x2_; }
    uint8_t clip_y1() const { return clip_y1_; }
    // Wave F (S8.08) — render-time y2 clamp per VHDL zxnext.vhd:6779-6783:
    // when the raw NR 0x1A y2 field has its top two bits set (y2 >= 0xC0),
    // the consumer-facing signal is clamped to 0xBF.  The VHDL applies the
    // clamp combinationally at the assignment of `ula_clip_y2_0`, not at the
    // NR 0x1A storage register (`nr_1a_ula_clip_y2`), so jnext mirrors that
    // by storing the raw byte and clamping inside the getter.  All callers
    // (renderer, debugger UI, save-state round-trip of consumers) see the
    // clamped value — raw storage preserves NR 0x1A write semantics and
    // keeps save/load of legacy snapshots byte-identical.
    uint8_t clip_y2() const {
        return (clip_y2_ & 0xC0) == 0xC0 ? 0xBF : clip_y2_;
    }
    // Raw stored byte of NR 0x1A y2 (no clamp). Mirrors VHDL
    // `nr_1a_ula_clip_y2` exactly — needed by the NR 0x1A read mux at
    // zxnext.vhd:5963-5969 which reads the raw register, not the
    // consumer-facing clamped `ula_clip_y2_0` (zxnext.vhd:6779-6783).
    uint8_t clip_y2_raw() const { return clip_y2_; }

    /// Set the Timex screen mode from a port 0xFF write.
    ///
    /// The full byte is stored so callers can read it back (e.g. for
    /// floating-bus emulation).  The mode is decoded from bits 2:0 per
    /// VHDL zxula.vhd:191 (`screen_mode_s <= i_port_ff_reg(2 downto 0)`).
    /// Bits 5:3 carry the HI_RES paper colour (zxula.vhd:419) and are
    /// consumed by the renderer / border path, NOT by the mode decoder.
    void set_screen_mode(uint8_t port_val);

    /// Return the raw byte last written to port 0xFF.
    uint8_t get_screen_mode_reg() const { return screen_mode_reg_; }

    // -----------------------------------------------------------------
    // Per-scanline port-0xFF Timex screen-mode replay (G07)
    // -----------------------------------------------------------------
    //
    // Mirrors the layer2 / palette / sprites change-log pattern.  Required
    // because port 0xFF writes performed mid-frame (typically by Copper or
    // the Z80 racing the beam) change the per-scanline screen-mode path
    // (STANDARD vs HI_COLOUR vs HI_RES vs ALT).  Without this log,
    // mid-frame writes collapse to last-write-wins and every scanline
    // renders with the same mode.
    //
    // VHDL oracle:
    //   zxnext.vhd:3615-3616 — port_ff_wr latches port_ff_reg <= cpu_do.
    //   zxnext.vhd:3630      — port_ff_dat_tmx <= port_ff_reg (CPU-clk).
    //   zxula.vhd:191        — screen_mode_s <= i_port_ff_reg(2:0).
    //   zxula.vhd:209        — screen_mode <= screen_mode_s (latched at
    //                          character-cell boundary i_hc(3:0)=X"3"/"B").
    //
    // The change log is tagged with the scanline at the write moment;
    // apply_changes_for_line replays at the start of rendering each
    // line, so writes during line N take effect at the start of line
    // N+1 — matching VHDL's per-character-cell sample.

    /// Snapshot the live screen-mode register as the frame baseline and
    /// reset the per-frame change log. Called from Emulator::run_frame.
    void start_frame();

    /// Update the scanline tag attached to subsequent port-0xFF writes.
    /// Called from Emulator::on_scanline. Default 0 at frame start.
    void set_current_line(int line) {
        current_line_ = static_cast<uint16_t>(line);
    }

    /// Restore the live screen-mode register to the frame baseline and
    /// reset the render cursor. Called once before per-scanline render.
    void rewind_to_baseline();

    /// Apply all logged port-0xFF writes whose line tag equals `line`.
    /// Cursor is monotonically advanced; the log is in scanline order so
    /// total work across a frame is O(port_ff_count_).
    void apply_changes_for_line(int line);

    /// Apply every remaining port-0xFF entry, regardless of line tag.
    /// Called after the per-line render loop so writes that landed in
    /// vblank still update the live state. Mirrors
    /// Tilemap::flush_remaining_nr6b_changes.
    void flush_remaining_changes();

    /// Number of port-0xFF changes recorded this frame (diagnostic).
    size_t port_ff_change_log_size() const { return port_ff_count_; }

    /// Static cap; further writes after this many in a frame are
    /// silently dropped (with a once-per-frame warn).
    static constexpr size_t MAX_CHANGES_PER_FRAME = 1024;

    // -------------------------------------------------------------------
    // Phase-1 scaffold: scroll / ULAnext / ULA+ / shadow / alt-file
    // API surface for Phase-2 Waves A-F. VHDL refs:
    //   zxula.vhd:193-207  scroll_y (nr_27)          → ula_scroll_y_
    //   zxula.vhd:199      scroll_x (nr_26, fine)    → ula_scroll_x_coarse_, ula_fine_scroll_x_
    //   zxula.vhd:191      i_ula_shadow_en gate       → shadow_screen_en_
    //   zxula.vhd:218      alt-file bit (port 0xFF b0)→ alt_file_
    //   zxula.vhd:470,492-515 ULAnext format (nr_42) → ulanext_format_
    //   zxula.vhd:470,531  ULA+ enable (port 0xFF3B) → ulap_en_
    // Semantics are VHDL-faithful: setters store raw bytes (no masking) unless
    // noted; any render-time transform (mod-192 wrap, fine-bit merge, etc.)
    // stays in the renderer so Phase-2 agents see the untransformed byte.
    // -------------------------------------------------------------------

    // NR 0x26 coarse X-scroll (8-bit raw). VHDL zxnext.vhd:5304, zxula.vhd:199.
    void    set_ula_scroll_x_coarse(uint8_t v) {
        ula_scroll_x_coarse_ = v;
        log_scroll_change();
    }
    uint8_t get_ula_scroll_x_coarse() const    { return ula_scroll_x_coarse_; }

    // NR 0x27 Y-scroll (8-bit raw; cross-third wrap applied by renderer).
    // VHDL zxnext.vhd:5307, zxula.vhd:193-207.
    void    set_ula_scroll_y(uint8_t v) {
        ula_scroll_y_ = v;
        log_scroll_change();
    }
    uint8_t get_ula_scroll_y() const    { return ula_scroll_y_; }

    // NR 0x68 bit 2 — fine X-scroll enable. VHDL zxnext.vhd:5449, zxula.vhd:199.
    void set_ula_fine_scroll_x(bool b)  {
        ula_fine_scroll_x_ = b;
        log_scroll_change();
    }
    bool get_ula_fine_scroll_x() const  { return ula_fine_scroll_x_; }

    // -------------------------------------------------------------------
    // Per-scanline NR 0x26 / NR 0x27 / NR 0x68 b2 scroll change-log (G08).
    //
    // Mirrors the Layer2 / PaletteManager / SpriteEngine pattern. Required
    // for Copper-driven mid-frame scroll splits (e.g. parallax effects via
    // NR 0x26 / NR 0x27 mid-frame writes). VHDL zxula.vhd:193-207, :199 —
    // px / py are latched per character cell (i_hc(3:0) = "3" or "B"); a
    // mid-frame write to NR 0x26 / NR 0x27 takes effect on the next cell
    // boundary, so per-scanline replay (8-pixel-cell granularity coarsened
    // to a full scanline) is the natural emulator approximation.
    //
    // Lifecycle (called by Emulator::run_frame + Renderer::render_frame):
    //   ula.start_frame_scroll();              // emulator at frame start
    //   ...                                    // emulation runs; scroll
    //                                          // setters append entries
    //                                          // tagged with current_line_
    //   ula.rewind_scroll_to_baseline();       // before render_frame
    //   for row in 0..H:
    //       ula.apply_scroll_changes_for_line(row);
    //       render_scanline(row);
    // -------------------------------------------------------------------

    /// Snapshot the live scroll state as the frame baseline and reset the
    /// per-frame change log. Called at the start of every frame.
    void start_frame_scroll();

    /// Update the scanline tag attached to subsequent scroll writes.
    /// Called from Emulator::on_scanline. Default 0 at frame start.
    void set_current_scroll_line(int line) {
        current_scroll_line_ = static_cast<uint16_t>(line);
    }

    /// Restore the live scroll state to the frame baseline and reset the
    /// render cursor. Called once before per-scanline render.
    void rewind_scroll_to_baseline();

    /// Apply all logged scroll changes whose line tag equals `line`.
    /// Cursor is monotonically advanced; the log is in scanline order so
    /// total work across a frame is O(scroll_change_count_).
    void apply_scroll_changes_for_line(int line);

    /// Apply every remaining scroll log entry, regardless of line tag.
    /// Called after the per-line render loop so vblank writes still
    /// update the live state. Mirrors flush_remaining_changes.
    void flush_remaining_scroll_changes();

    /// Number of scroll changes recorded this frame (diagnostic / tests).
    size_t scroll_change_log_size() const { return scroll_change_count_; }

    /// Static cap for scroll log; overflow drops further writes for the
    /// remainder of the frame and emits a once-per-frame warning.
    static constexpr size_t MAX_SCROLL_CHANGES_PER_FRAME = 1024;

    // NR 0x42 ULAnext format byte (raw). VHDL default X"07" at reset (zxnext.vhd:5002).
    // Semantics in zxula.vhd:503-515 (case X"01"/X"03"/…/X"7F" ink/paper split).
    void    set_ulanext_format(uint8_t v) { ulanext_format_ = v; }
    uint8_t get_ulanext_format() const    { return ulanext_format_; }

    // NR 0x43 bit 0 — ULAnext enable. Phase-2 Wave B/C writes ONLY through
    // this narrow setter; aggregate NR 0x43 palette-group bits stay owned by
    // the Compositor/PaletteManager. VHDL zxnext.vhd:5394.
    void set_ulanext_en(bool b) { ulanext_en_ = b; }
    bool get_ulanext_en() const { return ulanext_en_; }

    /// ULAnext pixel encoder output (VHDL zxula.vhd:492-529).
    ///
    /// @param pixel_en   VHDL `pixel_en` signal (true => ink cycle, false => paper).
    /// @param border     Border segment (border_active_d=1).
    /// @param attr       Active attribute byte (attr_active).
    /// @return  `pixel`       = 8-bit `ula_pixel` (palette index 0..255).
    ///          `select_bgnd` = `ula_select_bgnd` (true => transparent paper).
    ///
    /// Caller must gate on `get_ulanext_en()`; the function assumes the VHDL
    /// `if i_ulanext_en = '1'` branch is already taken.  Uses the current
    /// `ulanext_format_` as `i_ulanext_format`.
    ///
    /// VHDL semantics (zxula.vhd:492-529):
    ///   border           => pixel = paper_base_index(7:3) & attr(5:3)
    ///                     = 0x80 | (attr & 0x38) >> 3,
    ///                       and format=0xFF additionally asserts select_bgnd.
    ///   pixel_en (ink)  => pixel = attr AND format.
    ///   paper cycle     => case format: 0x01/03/07/0F/1F/3F/7F each pack
    ///                       paper_base_index(7:k) & attr(7:k-1) into 8 bits,
    ///                       with paper_base_index(7)=1 => top bit always 1.
    ///                       All other formats (incl. 0xFF) assert select_bgnd.
    struct UlaNextPixel { uint8_t pixel; bool select_bgnd; };
    UlaNextPixel compute_ulanext_pixel(bool pixel_en, bool border, uint8_t attr) const;

    /// zxnext.vhd:6986-6991 — the `ula_select_bgnd` consumer:
    ///
    ///   if lores_pixel_en_1 = '1' or ula_select_bgnd_1 = '0' then
    ///      ula_rgb_1 <= ulatm_rgb_1(8 downto 0);              -- palette
    ///   else
    ///      ula_rgb_1 <= fallback_rgb_1 &
    ///                   (fallback_rgb_1(1) or fallback_rgb_1(0));  -- NR $4A
    ///
    /// A pixel whose ULAnext encoding asserted `ula_select_bgnd` takes the
    /// NR $4A fallback colour instead of a palette lookup.  The Renderer
    /// owns the NR $4A per-line replay (`fallback_per_line_`, modelling the
    /// fallback_rgb_0/1a/1 latch chain at zxnext.vhd:6823/6915-6916) and
    /// pushes the row's expanded ARGB here before each render_scanline
    /// call.  The `lores_pixel_en_1 = '1'` disjunct is modelled by
    /// Renderer::apply_lores, whose unconditional overwrite runs after this
    /// substitution.  Not serialized: per-row scratch input, re-pushed by
    /// Renderer::render_row from its own (serialized) fallback state.
    void set_select_bgnd_argb(uint32_t argb) { select_bgnd_argb_ = argb; }

    // Port 0xFF3B — ULA+ enable. Narrow setter; ULA+ mode/index live in the
    // Compositor-side palette state. VHDL zxnext.vhd:4547-4551.
    void set_ulap_en(bool b) { ulap_en_ = b; }
    bool get_ulap_en() const { return ulap_en_; }

    /// Per-scanline ULA control snapshot (GH #256): ULA+ enable (NR 0x68 b3
    /// / port 0xFF3B), ULAnext enable (NR 0x43 b0) and format (NR 0x42), and
    /// the shadow-screen display bank (port 0x7FFD b3 / NR 0x69 b6). The
    /// hardware samples the first three once per pixel (stage-0 latch,
    /// zxnext.vhd:6804-6815, consumed at zxula.vhd:485-541) and the bank
    /// once per character fetch (zxula.vhd:194-214 -> zxnext.vhd:6647-6658),
    /// so a Copper MOVE to any of them changes the display from that point
    /// on; read at render time they held the frame's LAST value. Captured at
    /// the END of each row (Emulator::on_scanline, prev_fb_row group, beside
    /// the border snapshot) — the row the ULA's port-0xFF / scroll / palette
    /// change-logs tag a write with. render_scanline swaps the row's values
    /// in for the call; Renderer::apply_lores reads them through the
    /// *_for_line getters. Transient render history like the tilemap's
    /// fetch snapshots: not serialized, and inactive — so every reader falls
    /// back to the live registers — after reset/load until the next frame
    /// initializes it.
    void snapshot_control_for_line(int line) {
        if (line >= 0 && line < kControlLines)
            control_per_line_[line] = live_control();
    }
    void init_control_per_line() {
        control_per_line_.fill(live_control());
        control_per_line_active_ = true;
    }
    bool ulanext_en_for_line(int line) const {
        return control_for_line(line).ulanext_en;
    }

    /// ULA+ enable lane of the control snapshot above — gap G11 closure
    /// (the helpers predate the snapshot, which is what finally wired them
    /// into production). VHDL zxnext.vhd:5445 captures the bit at stage 0
    /// of every line; mid-frame Copper writes take effect on the next line.
    void snapshot_ulap_en_for_line(int line) {
        if (line >= 0 && line < kControlLines)
            control_per_line_[line].ulap_en = ulap_en_;
    }
    void init_ulap_en_per_line() {
        init_control_per_line();
    }
    bool ulap_en_for_line(int line) const {
        return control_for_line(line).ulap_en;
    }

    // Port 0xBF3B — ULA+ mode/index register (write-only latch).
    // VHDL zxnext.vhd:4525-4538: `port_bf3b_ulap_mode <= cpu_do(7 downto 6)`.
    // Only the top 2 bits are the mode-group; the low 6 bits (index) are
    // owned by the Compositor/PaletteManager palette-index state and are not
    // tracked here. We need `ulap_mode_` on Ula because the 0xFF3B write
    // at zxnext.vhd:4548 is gated on `port_bf3b_ulap_mode = "01"`, so the
    // Emulator port-dispatch path has to consult Ula to decide whether the
    // 0xFF3B enable latch fires. Setter stores raw 2-bit value (0..3).
    void    set_ulap_mode(uint8_t m) { ulap_mode_ = static_cast<uint8_t>(m & 0x03); }
    uint8_t get_ulap_mode() const    { return ulap_mode_; }

    // Port 0xBF3B — ULA+ palette-entry index latch (low 6 bits).
    // VHDL zxnext.vhd:4533-4535: when port_bf3b write has cpu_do(7:6) = "00",
    // `port_bf3b_ulap_index <= cpu_do(5 downto 0)`.  This latch is the slot
    // selector for the NR 0xFF palette poke side-channel (zxnext.vhd:6957-6958)
    // and for ULA+ palette readback (zxnext.vhd:6958 ulap_palette_rd path).
    // Stored on Ula because that is where the bf3b mode latch lives; future
    // G103 (ULA+ runtime) work will consume it from here without re-routing.
    void    set_ulap_index(uint8_t i) { ulap_index_ = static_cast<uint8_t>(i & 0x3F); }
    uint8_t get_ulap_index() const    { return ulap_index_; }

    // ULA+ pixel encoder — VHDL zxula.vhd:531-541.
    //
    // Produces the 8-bit ula_pixel palette index when ULA+ is enabled.
    // Inputs:
    //   pixel_en     — combined shift-register/flash/border gate (zxula.vhd:470).
    //                  In ULA+ mode the flash XOR is suppressed and attr(7)
    //                  is reinterpreted as a palette-group bit, so callers
    //                  pass the RAW shift-reg bit (zxula.vhd:470 with the
    //                  `and not i_ulap_en` term zeroing the flash XOR).
    //   attr         — attribute byte from the attr plane.
    //   screen_mode_2 — zxula.vhd:191-209 `screen_mode(2)` latched signal,
    //                  which is port_ff_reg(2) on the Next (hi-res bit in
    //                  the VHDL's 3-bit screen_mode encoding). Forces the
    //                  low bit of the upper nibble high per :535.
    //
    // Output (8 bits):
    //   bits(7:3) = "11" & attr(7:6) & (screen_mode_2 or not pixel_en)
    //   bits(2:0) = attr(2:0)  if pixel_en else attr(5:3)
    //
    // Note: this is a pure function of its inputs; it does not consult any
    // Ula state. It is exposed publicly so the ULA renderer AND subsystem
    // tests can call it with identical semantics (VHDL-oracle symmetry with
    // `vhdl_standard_ula_pixel` in the test file).
    static uint8_t encode_ulap_pixel(bool pixel_en, uint8_t attr, bool screen_mode_2);

    // Port 0xFF bit 0 — alt-file (selects 0x4000 vs 0x6000 for primary screen).
    // Orthogonal to shadow_screen_en_ (bank-5 vs bank-7). VHDL zxula.vhd:218.
    void set_alt_file(bool b) { alt_file_ = b; }
    bool get_alt_file() const { return alt_file_; }

    // Port 0x7FFD bit 3 — shadow-screen enable (bank 7 instead of bank 5).
    // VHDL zxula.vhd:191: while it is '1' the ULA works in the standard
    // mode — `screen_mode_s <= i_port_ff_reg(2 downto 0) when
    // i_ula_shadow_en = '0' else "000"` — because bank 7 is only 8 KB BRAM.
    // That is a MASK on the ULA's input: port_ff_reg itself is written only
    // by reset, port 0xFF, NR 0x69, NR 0x22 and NR 0xC4 (zxnext.vhd:3610-3624),
    // so the Timex mode is back as soon as the shadow screen is turned off.
    // The mask is applied where the mode is consumed — the row render
    // (render_scanline_in_bank) and the floating-bus fetch — never by
    // rewriting screen_mode_reg_ (which used to lose the mode, GH #265
    // follow-up).
    void set_shadow_screen_en(bool b) {
        shadow_screen_en_ = b;
        // VHDL ula_bank_do <= vram_bank7_do when port_7ffd_shadow='1':
        // i_ula_shadow_en is the SAME signal that switches vram_read from
        // bank 5 (page 10) to bank 7 (page 14). Keeping the two flags in
        // sync — without this, vram_read stays on bank 5 even when
        // shadow_screen_en_ is asserted, and ULA reads game data instead of
        // the shadow screen contents. Beast.nex 2026-04-25.
        vram_use_bank7_ = b;
    }
    bool get_shadow_screen_en() const { return shadow_screen_en_; }

    /// Which VRAM bank vram_read() is currently fetching from: true = bank 7
    /// (shadow), false = bank 5.  Kept in sync with shadow_screen_en_ by the
    /// setter above.  Exposed so tests can assert that the debugger's
    /// render_scanline_bank() override is properly restored.
    bool vram_bank7() const { return vram_use_bank7_; }

    /// GH #265 follow-up — the byte the ULA's own fetch reads at VRAM address
    /// @p vram_a (zxula.vhd `vram_a`; only its 14-bit bank offset is used):
    /// bank 5, or bank 7 while the 128K shadow screen is selected
    /// (zxnext.vhd:6649-6656). The floating bus latches exactly these bytes.
    /// 0xFF if no RAM is wired (bare-Ula unit tests).
    uint8_t fetch_vram(uint16_t vram_a) const;

    /// GH #18 — the raw ULA screen memory the display is fetching RIGHT NOW,
    /// as a `.SCR` file body.
    ///
    /// This is a dump of RAM, not a re-render: it returns the same bytes
    /// `fetch_vram()` serves the pixel/attribute fetches, from whichever
    /// physical bank and address window the live register state selects.
    /// Nothing in it is composited, scrolled or palette-mapped, because a
    /// `.SCR` cannot express any of that.
    ///
    /// BANK. Purely the 128K shadow-screen bit (port 0x7FFD b3 / NR 0x69 b6):
    /// `ula_bank_do <= vram_bank5_do1 when ula_vram_shadow = '0' else
    /// vram_bank7_do` (zxnext.vhd:6649-6656) — bank 7 while it is set, bank 5
    /// otherwise, independent of the Timex mode.
    ///
    /// LAYOUT, from the live port-0xFF mode field (bits 2:0, zxula.vhd:191),
    /// with the shadow-screen mask applied (`screen_mode_s <= "000" when
    /// i_ula_shadow_en = '1'`, so a shadow dump is always the classic one):
    ///
    ///   STANDARD    6912 bytes — 6144 pixels @ bank+0x0000, 768 attrs @ +0x1800
    ///   STANDARD_1  6912 bytes — the Timex alt file: pixels @ +0x2000,
    ///                            attrs @ +0x3800 (zxula.vhd:218)
    ///   HI_COLOUR  12288 bytes — plane 0 @ +0x0000 then plane 1 @ +0x2000;
    ///   HI_RES     12288 bytes   in hi-colour plane 1 is the per-cell attribute
    ///                            plane, in hi-res it is the odd pixel plane
    ///
    /// The 12288-byte form is the de-facto Timex `.SCR` other tools write, and
    /// it is exactly the two 6144-byte planes the ULA fetches. It does NOT
    /// record WHICH of the two Timex modes produced it, nor the hi-res
    /// ink/paper colour in port 0xFF bits 5:3 — a `.SCR` has no room for
    /// either. Truncating those modes to 6912 bytes was rejected: the last
    /// 768 bytes would be plane-0 pixel data presented as attributes, which
    /// is a silently wrong file rather than a lossy one.
    std::vector<uint8_t> screen_dump() const;

    // Wave-D hook: select `border_clr_tmx` (VHDL zxula.vhd:419) route for
    // border rendering instead of the standard `border_clr`. Default false
    // preserves existing behaviour; Phase-2 Wave D may flip this based on
    // shift_screen_mode(2) state.
    void set_border_clr_tmx_src(bool hi_res) { border_clr_tmx_src_ = hi_res; }
    bool get_border_clr_tmx_src() const       { return border_clr_tmx_src_; }

    // -------------------------------------------------------------------
    // Per-scanline active-palette select (G10 — Tier 3 W1 closure)
    // -------------------------------------------------------------------
    //
    // Distinct from per-scanline palette CONTENT (PaletteManager change-
    // log).  Tracks the SELECTOR bit-lanes that pick which palette bank
    // is active per scanline:
    //
    //   NR 0x43 b1 — active_ula_palette     (zxnext.vhd:5393, :6825)
    //   NR 0x43 b2 — active_layer2_palette  (zxnext.vhd:5392, :6827)
    //   NR 0x43 b3 — active_sprite_palette  (zxnext.vhd:5391, :6828)
    //   NR 0x6B b4 — tm_palette_select      (zxnext.vhd:5462, :6826)
    //
    // VHDL structure: NR 0x43 latches (b1, b2, b3) and NR 0x6B latch
    // (control(4)) are independent storage cells; the active-palette mux
    // at zxnext.vhd:6825-6828 reads them per pixel cycle.  Mid-frame
    // Copper writes that flip a selector must take effect on the next
    // scanline; without per-scanline replay, last-write-wins collapses
    // every line onto the end-of-frame value.
    //
    // Two separate change-logs by VHDL semantics: NR 0x43 selects (one
    // 3-bit field captured atomically per write) and NR 0x6B b4
    // (1-bit field) flow through different latches and can change
    // independently.  S17.03 verifies that independence.
    //
    // Mirrors layer2.h pattern: setter → log; start_frame() snapshots
    // baseline + clears log; rewind_to_baseline() restores live to
    // baseline; apply_changes_for_line(line) replays in scanline order.
    //
    // Note: these are MIRROR copies of the selectors that PaletteManager
    // also stores.  Ula tracks them so per-scanline replay is on a
    // single subsystem; the renderer/compositor consults the live Ula
    // state for the appropriate scanline.

    /// NR 0x43 b1 — active ULA palette select (false = palette 0).
    void set_active_ula_palette(bool second) {
        active_ula_palette_ = second;
        log_palsel43_change();
    }
    bool get_active_ula_palette() const { return active_ula_palette_; }

    /// NR 0x43 b2 — active Layer 2 palette select.
    void set_active_layer2_palette(bool second) {
        active_l2_palette_ = second;
        log_palsel43_change();
    }
    bool get_active_layer2_palette() const { return active_l2_palette_; }

    /// NR 0x43 b3 — active sprite palette select.
    void set_active_sprite_palette(bool second) {
        active_spr_palette_ = second;
        log_palsel43_change();
    }
    bool get_active_sprite_palette() const { return active_spr_palette_; }

    /// NR 0x6B b4 — tilemap palette select (separate latch from NR 0x43).
    void set_active_tilemap_palette(bool second) {
        active_tm_palette_ = second;
        log_palsel6b_change();
    }
    bool get_active_tilemap_palette() const { return active_tm_palette_; }

    /// Snapshot the live selector state as the frame baseline and reset
    /// per-frame change logs. Called at the start of every frame.
    void palsel_start_frame();

    /// Update the scanline tag attached to subsequent selector writes.
    /// Default 0 at frame start.
    void set_palsel_current_line(int line) {
        palsel_current_line_ = static_cast<uint16_t>(line);
    }

    /// Restore the live selector state to the frame baseline and reset
    /// the render cursor. Called once before per-scanline render.
    void palsel_rewind_to_baseline();

    /// Apply all logged selector changes whose line tag equals `line`.
    /// Cursor is monotonically advanced; the log is in scanline order
    /// so total work across a frame is O(change_count_).
    void palsel_apply_changes_for_line(int line);

    /// Apply every remaining selector entry across both palsel logs
    /// (NR 0x43 + NR 0x6B b4), regardless of line tag. Called after the
    /// per-line render loop so vblank writes still update the live
    /// state. Mirrors flush_remaining_changes.
    void palsel_flush_remaining_changes();

    /// Number of NR 0x43 selector changes recorded this frame.
    size_t palsel43_change_log_size() const { return palsel43_change_count_; }

    /// Number of NR 0x6B b4 selector changes recorded this frame.
    size_t palsel6b_change_log_size() const { return palsel6b_change_count_; }

    /// Static cap; further writes after this many in a frame are
    /// silently dropped (with a once-per-frame warn).
    static constexpr size_t MAX_PALSEL_CHANGES_PER_FRAME = 1024;

    /// Single entry of the NR 0x43 selector log — captures all 3 active-
    /// palette bits atomically (they share a register write).
    struct PalSel43Change {
        uint16_t line;
        bool     active_ula;
        bool     active_l2;
        bool     active_spr;
    };

    /// Single entry of the NR 0x6B b4 selector log — captures the 1-bit
    /// tilemap palette select.
    struct PalSel6bChange {
        uint16_t line;
        bool     active_tm;
    };

    /// Read-only access to NR 0x43 selector log entry (for tests/debug).
    const PalSel43Change& palsel43_change_at(size_t i) const {
        return palsel43_change_log_[i];
    }
    /// Read-only access to NR 0x6B b4 selector log entry (for tests/debug).
    const PalSel6bChange& palsel6b_change_at(size_t i) const {
        return palsel6b_change_log_[i];
    }

    /// Render one complete frame.
    ///
    /// @param framebuffer  Pointer to FB_WIDTH × FB_HEIGHT ARGB8888 pixels,
    ///                     row-major (row 0 = top).
    /// @param mmu          MMU for reading VRAM (screen at 0x4000, attrs at 0x5800).
    void render_frame(uint32_t* framebuffer, Mmu& mmu);

    /// Render a single scanline (row 0..FB_HEIGHT-1) into a FB_WIDTH-pixel
    /// buffer (640 cells under G104).  Used by the compositor for per-scanline
    /// rendering.
    ///
    /// @param dst         Output ARGB buffer of FB_WIDTH (640) pixels.
    /// @param row         Scanline index 0..FB_HEIGHT-1.
    /// @param mmu         MMU for VRAM access.
    /// @param border_dst  Optional per-pixel border flag buffer (FB_WIDTH
    ///                    bools). When non-null, every cell painted with
    ///                    the border colour gets `true`; display-area cells
    ///                    are left untouched (caller must pre-fill `false`).
    ///                    Mirrors VHDL `ula_border_2` (zxnext.vhd:7256/7266
    ///                    /7278) sourced from `border_active` (zxula.vhd:415,
    ///                    exposed as `o_ula_border` at zxula.vhd:567).
    ///                    Default nullptr — non-compositor callers (debugger
    ///                    video panel, subsystem tests) don't need it.
    void render_scanline(uint32_t* dst, int row, Mmu& mmu,
                         bool* border_dst = nullptr);

    /// Render a single scanline forcing a specific VRAM bank, regardless of
    /// the live port-0x7FFD bit-3 shadow-screen selector.
    ///
    /// The live `render_scanline` above follows `vram_use_bank7_`, which is
    /// exactly right for the compositor but wrong for the debugger's two
    /// separate ULA views: "Primary (bank 5)" must always show bank 5 and
    /// "Shadow (bank 7)" must always show bank 7, whichever one the running
    /// program happens to have selected.
    ///
    /// Bank 7 uses the same ZX pixel/attribute layout as bank 5; on real
    /// hardware it is a dedicated 8K BRAM (VHDL bank7_ram dpram2,
    /// zxnext.vhd:6670) and bank 5 a dedicated 16K dual-port VRAM
    /// (bank5_ram dpram2, zxnext.vhd:6558) — `vram_read` serves both from
    /// the wired buffers.
    ///
    /// Delegates to `render_scanline`, so the Timex screen mode (port 0xFF),
    /// ULA scroll, palette selector and per-line border snapshot all apply
    /// exactly as in the live path.  Saves/restores the live bank selector,
    /// so it does NOT disturb emulation state.  Border-flag plumbing is
    /// unused for the debugger view (always nullptr).
    ///
    /// `select_bgnd_argb` is the row's NR $4A fallback colour, expanded to
    /// ARGB (GH #95).  render_scanline reads it wherever a ULAnext pixel
    /// asserts `ula_select_bgnd` (zxula.vhd:490/499-501/525, consumed at
    /// zxnext.vhd:6986-6991), and in the live path Renderer::render_row
    /// pushes the per-row replayed value via set_select_bgnd_argb before
    /// every call.  This direct-call path bypasses render_row, so the
    /// caller must thread the same per-row source of truth
    /// (Renderer::fallback_for_line) explicitly — a parameter, not a
    /// default, so it cannot silently go stale again (the Task 46
    /// transparent_rgb precedent on Layer2::render_scanline_debug).
    /// Saved/restored around the call like the bank selector.
    void render_scanline_bank(uint32_t* dst, int row, Mmu& mmu, bool use_bank7,
                              uint32_t select_bgnd_argb);

private:
    /// Body shared by render_scanline (the row's snapshotted bank) and
    /// render_scanline_bank (the debugger's forced bank): paints one row
    /// from `use_bank7` with the row's ULA+/ULAnext state swapped in.
    void render_scanline_in_bank(uint32_t* dst, int row, Mmu& mmu,
                                 bool* border_dst, bool use_bank7);

public:

    /// Shadow-screen (bank 7) convenience wrapper for render_scanline_bank.
    void render_scanline_screen1(uint32_t* dst, int row, Mmu& mmu,
                                 uint32_t select_bgnd_argb) {
        render_scanline_bank(dst, row, mmu, /*use_bank7=*/true,
                             select_bgnd_argb);
    }

    /// Advance flash state (call once per frame after all scanlines rendered).
    void advance_flash();

    void save_state(class StateWriter& w) const;
    void load_state(class StateReader& r);

    /// GH #27 S4 — everything `load_state` does besides the walk, so
    /// `Renderer::load_state` (which performs this subsystem's walk as part
    /// of its own nested declaration) can still run it.
    void after_load_state();

    /// GH #27 S4 — the ONE field list (design §9.2). Declared ALONGSIDE
    /// `Renderer`'s rather than in a block of its own: `Renderer::save_state`
    /// nests this call FIRST, so the fields land at the head of block 10
    /// exactly where the stream has always carried them.
    void describe_state(jnext::save::StateDesc& d);

private:
    PaletteManager*  palette_         = nullptr; ///< 256-entry × 2-bank ULA palette (G102)
    Ram*             ram_             = nullptr; ///< Physical RAM for direct VRAM reads
    const uint8_t*   bank7_bram_      = nullptr; ///< Dedicated bank-7 BRAM (see set_bank7_bram)
    const uint8_t*   bank5_vram_      = nullptr; ///< Dedicated bank-5 16K VRAM (see set_bank5_vram)
    bool             ula_enabled_     = true;  ///< ULA rendering enabled (NextREG 0x68 bit 7)
    bool             vram_use_bank7_  = false; ///< When true, vram_read() reads from bank 7 (page 14) not bank 5 (page 10)
    uint8_t          clip_x1_        = 0;
    uint8_t          clip_x2_        = 255;
    uint8_t          clip_y1_        = 0;
    uint8_t          clip_y2_        = 191;
    uint8_t          border_colour_   = 7;     ///< ZX colour index 0–7 (white = 7)
    static constexpr int kBorderRows = border_timing::kRowMax - border_timing::kRowMin;
    static constexpr size_t border_row_index(int row) {
        return static_cast<size_t>(row - border_timing::kRowMin);
    }
    /// Colour each extended row starts with (GH #642); the framebuffer rows
    /// [0, FB_HEIGHT) are the serialised `border_per_line`.
    std::array<uint8_t, kBorderRows> border_start_;
    /// Rows below this have their start colour fixed.
    int border_fixed_ = border_timing::kRowMin;
    std::array<std::vector<BorderSplit>, kBorderRows> border_splits_;
    int border_split_count_ = 0;
    /// Paint the row's splits over its border pixels (GH #642).
    void paint_border_splits(uint32_t* dst, int row);
    /// flash_cnt(3:0), flash_cnt(4) = flash_phase_. flash_cnt increments at the START of a
    /// frame's display (hc_ula = vc_ula = 0, zxula.vhd:472-480), and the first of those is
    /// in frame 0 (the timing counters power up at raw (0,0), zxula_timing.vhd:111-125), so
    /// frame F displays count F + 1: the counter starts at 1 and advance_flash() runs after
    /// each frame. flash_cnt(4) is then 1 for frames 15-30, 47-62, ...
    int              flash_counter_   = 1;     ///< flash_cnt(3:0): incremented once per frame
    bool             flash_phase_     = false; ///< flash_cnt(4): toggles every 16 frames
    uint8_t          screen_mode_reg_ = 0;     ///< Raw value last written to port 0xFF
    TimexScreenMode  mode_            = TimexScreenMode::STANDARD;

    // --- Phase-1 scaffold (VHDL refs on setter declarations) --------------
    uint8_t ula_scroll_x_coarse_ = 0;     ///< NR 0x26 (zxula.vhd:199)
    uint8_t ula_scroll_y_        = 0;     ///< NR 0x27 (zxula.vhd:193-207)
    bool    ula_fine_scroll_x_   = false; ///< NR 0x68 bit 2 (zxula.vhd:199)
    uint8_t ulanext_format_      = 0x07;  ///< NR 0x42, VHDL reset X"07" (zxnext.vhd:5002)
    bool    ulanext_en_          = false; ///< NR 0x43 bit 0 (zxnext.vhd:5394)
    /// NR $4A fallback expanded to its 9-bit colour (Renderer::fallback_to_argb),
    /// consumed when `ula_select_bgnd` is asserted
    /// (zxnext.vhd:6986-6991). Default = expansion of the NR $4A reset
    /// value X"E3" (zxnext.vhd:5014); refreshed per row by render_row.
    uint32_t select_bgnd_argb_   = 0xFFFF00FFu;
    bool    ulap_en_             = false; ///< Port 0xFF3B enable (zxnext.vhd:4547)
    /// Per-scanline ULA control snapshot (GH #256, see
    /// snapshot_control_for_line). Rows are framebuffer rows.
    struct LineControl {
        bool    ulap_en;
        bool    ulanext_en;
        uint8_t ulanext_format;
        bool    vram_bank7;
    };
    LineControl live_control() const {
        return {ulap_en_, ulanext_en_, ulanext_format_, vram_use_bank7_};
    }
    static constexpr int kControlLines = 320;
    std::array<LineControl, kControlLines> control_per_line_{};
    bool control_per_line_active_ = false;
    LineControl control_for_line(int line) const {
        return (control_per_line_active_ && line >= 0 && line < kControlLines)
            ? control_per_line_[line] : live_control();
    }
    uint8_t ulap_mode_           = 0;     ///< Port 0xBF3B top-2 bits (zxnext.vhd:4529/4532)
    uint8_t ulap_index_          = 0;     ///< Port 0xBF3B low 6 bits (zxnext.vhd:4530/4534)
    bool    alt_file_            = false; ///< Port 0xFF bit 0 (zxula.vhd:218)
    bool    shadow_screen_en_    = false; ///< i_ula_shadow_en (zxula.vhd:191)
    bool    border_clr_tmx_src_  = false; ///< Wave-D border route select (zxula.vhd:419)

    // ── Per-scanline port-0xFF change log (G07) ──────────────────────
    struct PortFFChange {
        uint16_t line;
        uint8_t  value;
    };
    std::array<PortFFChange, MAX_CHANGES_PER_FRAME> port_ff_log_{};
    size_t   port_ff_count_         = 0;
    uint16_t current_line_          = 0;
    size_t   port_ff_render_cursor_ = 0;
    bool     port_ff_overflow_warned_ = false;
    uint8_t  baseline_port_ff_      = 0;
    void log_port_ff_change();

    // ── Per-scanline scroll change log (G08) ─────────────────────────────
    struct ScrollChange {
        uint16_t line;
        uint8_t  scroll_x_coarse;
        uint8_t  scroll_y;
        uint8_t  fine_scroll_x;
    };
    std::array<ScrollChange, MAX_SCROLL_CHANGES_PER_FRAME> scroll_change_log_{};
    size_t   scroll_change_count_    = 0;
    uint16_t current_scroll_line_    = 0;
    size_t   scroll_render_cursor_   = 0;
    bool     scroll_overflow_warned_ = false;
    uint8_t  baseline_scroll_x_coarse_ = 0;
    uint8_t  baseline_scroll_y_        = 0;
    uint8_t  baseline_fine_scroll_x_   = 0;
    void log_scroll_change();

    // -- Per-scanline active-palette select (G10) --------------------------
    bool    active_ula_palette_  = false;
    bool    active_l2_palette_   = false;
    bool    active_spr_palette_  = false;
    bool    active_tm_palette_   = false;

    std::array<PalSel43Change, MAX_PALSEL_CHANGES_PER_FRAME> palsel43_change_log_{};
    size_t   palsel43_change_count_     = 0;
    size_t   palsel43_render_cursor_    = 0;
    bool     palsel43_overflow_warned_  = false;
    bool     baseline_active_ula_pal_   = false;
    bool     baseline_active_l2_pal_    = false;
    bool     baseline_active_spr_pal_   = false;

    std::array<PalSel6bChange, MAX_PALSEL_CHANGES_PER_FRAME> palsel6b_change_log_{};
    size_t   palsel6b_change_count_     = 0;
    size_t   palsel6b_render_cursor_    = 0;
    bool     palsel6b_overflow_warned_  = false;
    bool     baseline_active_tm_pal_    = false;

    uint16_t palsel_current_line_       = 0;

    void log_palsel43_change();
    void log_palsel6b_change();

    /// Render a display row in STANDARD or STANDARD_1 mode.
    /// @param row         Pointer to the start of the output row (FB_WIDTH pixels).
    /// @param screen_row  ZX screen row [0, 191].
    /// @param pixel_base  Base address of pixel data (0x4000 or 0x6000).
    /// @param attr_base_row  Base address of attribute row: 0x5800+(row/8)*32
    ///                       or 0x7800+(row/8)*32 for alternate screen.
    /// @param mmu         MMU for VRAM access.
    /// @param border_dst  Optional per-pixel border-flag buffer (FB_WIDTH
    ///                    bools). When non-null, the left/right border
    ///                    strips set the corresponding cells to `true`;
    ///                    display-area cells are left untouched.
    void render_display_line(uint32_t* row, int screen_row,
                             uint16_t pixel_base_offset,
                             uint16_t attr_row_base,
                             Mmu& mmu,
                             bool* border_dst = nullptr);

    /// Render a display row in HI_COLOUR mode.
    /// Pixel data from primary screen (0x4000), per-row-column attribute from
    /// alternate screen (0x6000).  Attribute layout mirrors the standard pixel
    /// layout: attr(row, col) = mmu.read(0x6000 | pixel_addr_offset(row, col)).
    /// @param row         Pointer to the start of the output row (FB_WIDTH pixels).
    /// @param screen_row  ZX screen row [0, 191].
    /// @param mmu         MMU for VRAM access.
    /// @param border_dst  Optional border-flag buffer; see render_display_line.
    void render_display_line_hicolour(uint32_t* row, int screen_row, Mmu& mmu,
                                      bool* border_dst = nullptr);

    /// Render a display row in HI_RES mode.
    ///
    /// Native 512-pixel rendering per VHDL zxula.vhd:389: in HI_RES mode
    /// (`shift_screen_mode(2) = '1'`) the shift register is loaded with
    /// `shift_pbyte(15:8) & shift_abyte(15:8) & shift_pbyte(7:0) &
    /// shift_abyte(7:0)` and emitted MSB-first at the 14 MHz pixel clock.
    /// So per source-column pair the 32 emitted hi-res pixels are: 8 px from
    /// screen-0 col N (bits 7..0), then 8 px from screen-1 col N (bits 7..0),
    /// then 8 px from screen-0 col N+1, then 8 px from screen-1 col N+1.
    /// Border fills 64 cells either side.
    ///
    /// Ink / paper derivation per VHDL zxula.vhd:419, 426-427: in HI_RES
    /// (shift_screen_mode(2)='1') the WHOLE attr_reg is loaded with
    /// `border_clr_tmx <= "01" & (not port_ff(5:3)) & port_ff(5:3)`.  So
    /// BRIGHT=1 (implicit), ink colour = port_ff(5:3), paper colour =
    /// ~port_ff(5:3) & 7.  port_ff(5:3) is the user-controllable "screen
    /// colour"; there is no independent ink/paper field.
    /// @param row         Pointer to the start of the output row (FB_WIDTH pixels).
    /// @param screen_row  ZX screen row [0, 191].
    /// @param mmu         MMU for VRAM access.
    /// @param border_dst  Optional border-flag buffer; see render_display_line.
    void render_display_line_hires(uint32_t* row, int screen_row, Mmu& mmu,
                                   bool* border_dst = nullptr);

    /// Fill an entire output row with the border colour (FB_WIDTH = 640 cells).
    /// @param row         Pointer to the start of the output row (FB_WIDTH pixels).
    /// @param border_dst  Optional border-flag buffer (FB_WIDTH bools); when
    ///                    non-null, every cell is marked `true` (top/bottom
    ///                    border rows are entirely border).
    void render_border_line(uint32_t* row, bool* border_dst = nullptr);

    /// Look up a ULA colour by 8-bit `ula_pixel` (the encoder output)
    /// in the active ULA palette bank (NR 0x43 b1).  Uses PaletteManager
    /// when wired; else returns opaque black (production paths always
    /// have the palette set).  G102 — VHDL zxnext.vhd:6981.
    uint32_t lookup_colour(uint8_t ula_pixel) const;

    /// Read from ULA VRAM directly from physical bank 5 (or bank 7 for shadow).
    /// On real hardware, the ULA has a dedicated port to bank 5 RAM, bypassing
    /// the MMU entirely. The addr parameter is a CPU-space address (0x4000-0x7FFF);
    /// we convert it to a physical RAM offset in bank 5.
    /// Falls back to MMU reads if RAM is not wired (backward compat).
    uint8_t vram_read(uint16_t addr, Mmu& mmu) const;

    /// fetch_vram() with the bank chosen explicitly instead of read from
    /// `vram_use_bank7_`. The one place that knows how a 14-bit VRAM address
    /// maps onto bank 5 / bank 7 storage, so the dedicated-BRAM and legacy
    /// page-10/14 fallbacks cannot drift between the fetch path and
    /// screen_dump().
    uint8_t fetch_vram_bank(uint16_t vram_a, bool bank7) const;

    /// GH #305 — read one byte the ULA display fetches, as the ULA saw it at
    /// its fetch instant: the value AttributeMux replayed for the current
    /// render row, not the byte sitting in RAM at the end of the frame.
    /// `addr` is the CPU-space address (0x4000-based, as for vram_read());
    /// `slot` the display column; `kind` which of the slot's four fetches
    /// (primary/secondary pixel/attribute) this is -- see attribute_mux.h for
    /// the instants. Falls back to vram_read() when the per-frame lifecycle
    /// has not run (bare Ula+Mmu fixtures).
    uint8_t beam_vram_read(uint16_t addr, int slot, AttributeMux::Fetch kind,
                           Mmu& mmu) const;

    /// Compute the interleaved pixel address offset for (screen_row, col).
    /// Returns the offset from 0x4000 (or 0x6000) for the given position.
    static uint16_t pixel_addr_offset(int screen_row, int col);
};
