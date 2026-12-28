#include "nextreg.h"
#include "core/log.h"
#include "debug/debug_state.h"
#include "debug/event_table.h"
#include "core/saveable.h"
#include "save/state_desc.h"
#include "save/state_desc_bin.h"

NextReg::NextReg() : write_source_(jnext::dbg::EventSource::Cpu) {
    // PASS-5/PASS-8: install FPGA-power-on defaults BEFORE the first
    // reset(). The reset() function gates 0x82-0x85 / 0x86-0x89 on the
    // reset_type bits stored in 0x85 / 0x89, and PRESERVES across reset
    // every byte that has no reset clause in VHDL (initial-value-only
    // signals).  With `regs_{}` value-initialised to all zeros those
    // preservation paths would lock the cache at 0 forever, diverging
    // from the VHDL post-power-on read.  Seed the cache here with the
    // VHDL signal initialisers so that the first reset() preserves those
    // bytes and subsequent resets preserve whatever was last written.
    //
    // PASS-8: discriminate first-boot from "user wrote 0x00" by seeding
    // the power-on defaults explicitly here, NOT inferring from
    // `regs_[reg] == 0`.  A user writing NR 0x05 ← 0x00 (joy0 = joy1 =
    // Sinclair2) must have that value preserved across reset; a
    // post-power-on first reset must observe the FPGA defaults.
    //
    // VHDL signal initialisers:
    //   nr_82-84_internal_port_enable        := (others=>'1')   (:1226-1228)
    //   nr_85_internal_port_enable           := (others=>'1')   (:1229)
    //   nr_85_internal_port_reset_type       := '1'             (:1230)
    //   nr_86-88_bus_port_enable             := (others=>'1')   (:1231-1233)
    //   nr_89_bus_port_enable                := (others=>'1')   (:1234)
    //   nr_89_bus_port_reset_type            := '1'             (:1235)
    //   nr_7f_user_register_0                := X"FF"           (:1216)
    //   nr_05_joy0/joy1/5060/scandouble_en (:1105-1106, :1302-1303)
    //                                        composite read = 0x41
    //   nr_06_hotkey_*_en (:1107-1108) bits 7,5 = '1'
    //                                        composite power-on = 0xA0
    //                                        (also reasserted on reset)
    //   nr_0a_*                              (:1124-1128)
    //                                        composite read = 0x01
    //                                        (mouse_dpi="01")
    //   nr_10_coreid="00001" (:1133)         read mux = 0_00001_00 = 0x04
    //   nr_11_video_timing := g_video_def    (:1134), g_video_def = "000"
    //                                        (zxnext_top_issue2/4/5.vhd:36)
    regs_[0x82] = 0xFF;
    regs_[0x83] = 0xFF;
    regs_[0x84] = 0xFF;
    regs_[0x85] = 0x8F;
    regs_[0x86] = 0xFF;
    regs_[0x87] = 0xFF;
    regs_[0x88] = 0xFF;
    regs_[0x89] = 0x8F;
    regs_[0x7F] = 0xFF;
    regs_[0x05] = 0x41;
    regs_[0x06] = 0xA0;
    regs_[0x09] = 0x00;  // explicit — matches `0 & 0xEF` from reset()
    regs_[0x0A] = 0x01;
    regs_[0x10] = 0x04;
    regs_[0x11] = 0x00;   // g_video_def "000": zxnext_top_issue2.vhd:36
    reset();
}

void NextReg::reset() {
    // VHDL zxnext.vhd:5052-5057: on soft reset, NR 0x82-0x85 reload to
    // 0xFF only when reset_type (NR 0x85 bit 7) is 1. When reset_type=0,
    // the previous values are preserved across the reset.
    const bool reset_type_1 = (regs_[0x85] & 0x80) != 0;
    const uint8_t saved_82 = regs_[0x82];
    const uint8_t saved_83 = regs_[0x83];
    const uint8_t saved_84 = regs_[0x84];
    const uint8_t saved_85 = regs_[0x85];
    // VHDL zxnext.vhd:5061-5067: the bus-port enable group nr_86/87/88/89
    // is reset to 0xFF (and 0x8F for 0x89) ONLY when nr_89_bus_port_reset_type
    // (NR 0x89 bit 7) is 0. With bit 7 = 1 (the FPGA power-on default per
    // :1234-1235), the bytes survive the reset. PASS-5 fix — pre-pass-5 the
    // emulator unconditionally reset 0x86/0x87/0x88/0x89, an approximation
    // that breaks software which sets bit 7 of NR 0x89 to lock its bus-port
    // enable mask across resets. Note the polarity is INVERTED versus the
    // 0x82-0x84/0x85 group above: bit 7 = 1 here keeps the value (no reset).
    const bool bus_reset_type_0 = (regs_[0x89] & 0x80) == 0;
    const uint8_t saved_86 = regs_[0x86];
    const uint8_t saved_87 = regs_[0x87];
    const uint8_t saved_88 = regs_[0x88];
    const uint8_t saved_89 = regs_[0x89];

    // VHDL zxnext.vhd:2185-2186 — on reset, NR 0x80 expbus byte folds the
    // low nibble into the high nibble: `nr_80_expbus(7:4) <= nr_80_expbus(3:0)`.
    // Bits 3:0 (FDC enable, expbus-clken, NMI-debounce-disable bit, ULA
    // override) survive across reset; bits 7:4 (expbus-en, romcs replace,
    // disable IO/MEM) are reloaded from bits 3:0. PASS-5 fix — pre-pass-5
    // the entire byte was zeroed by `regs_.fill(0)` below.
    const uint8_t saved_80_lo = static_cast<uint8_t>(regs_[0x80] & 0x0F);
    const uint8_t computed_80 = static_cast<uint8_t>((saved_80_lo << 4) | saved_80_lo);

    // VHDL zxnext.vhd:1216 — NR 0x7F (`nr_7f_user_register_0`) has no
    // reset entry; the value survives both hard and soft reset. The
    // power-on default X"FF" is installed in the constructor after
    // reset() returns; subsequent resets preserve whatever value was
    // last written.
    const uint8_t saved_7f = regs_[0x7F];

    // VHDL zxnext.vhd:2255 — NR 0x8C altrom byte does the same lo→hi
    // nibble fold on reset as NR 0x80. The MMU-side path
    // (Mmu::set_nr_8c / Mmu::reset) already handles this for the MMU's
    // own `nr_8c_reg_` mirror; preserve `regs_[0x8C]` here too so the
    // NextReg cache stays consistent with the MMU mirror.
    const uint8_t saved_8c_lo = static_cast<uint8_t>(regs_[0x8C] & 0x0F);
    const uint8_t computed_8c = static_cast<uint8_t>((saved_8c_lo << 4) | saved_8c_lo);

    // PASS-6 NR 0x06 reset preservation. VHDL zxnext.vhd:1107-1113 declares
    // NR 0x06 as a per-bit signal split, with ONLY two bits in the reset
    // clause at zxnext.vhd:4932-4933:
    //   nr_06_hotkey_cpu_speed_en (bit 7) <= '1'
    //   nr_06_hotkey_5060_en      (bit 5) <= '1'
    // The remaining fields (bit 6 internal_speaker_beep, bit 4
    // button_drive_nmi_en, bit 3 button_m1_nmi_en, bit 2 ps2_mode, bits 1:0
    // psg_mode) have ONLY initial-value declarations (= power-on '0'); they
    // are NOT in the reset block, so they survive both hard and soft reset.
    // Pre-pass-6 jnext unconditionally re-applied 0xA0 here, clobbering any
    // user-set value of bits 4/3 (the Multiface / DivMMC NMI button enables)
    // on every soft reset — software that wrote NR 0x06 to enable an NMI
    // source and then issued NR 0x02 ← 0x01 (soft reset) would silently lose
    // the gate. Mirror the same save/restore pattern used for 0x82-0x85.
    const uint8_t saved_06 = regs_[0x06];
    // Bits 7 and 5 are re-asserted to '1' by the VHDL reset block; the other
    // bits are inherited verbatim from the pre-reset value.
    const uint8_t computed_06 = static_cast<uint8_t>((saved_06 & ~0xA0) | 0xA0);

    // PASS-7/PASS-8 NR 0x05 reset preservation. Same shape as NR 0x06.
    // VHDL zxnext.vhd:1105-1106, 1302-1303 declare the four NR 0x05 sub-
    // signals — `nr_05_joy0` ("001"), `nr_05_joy1` ("000"), `nr_05_5060`
    // ('0'), `nr_05_scandouble_en` ('1') — as initial-value-only.  No
    // `nr_05_*` field appears in the reset block at zxnext.vhd:4930+; the
    // dedicated processes for `nr_05_5060` (:5832-5843) and
    // `nr_05_scandouble_en` (:5845-5854) have NO `if reset='1'` branch
    // either, so the values survive both hard and soft reset.  The Joystick
    // subsystem owns joy0 / joy1 (read handler pulls them from
    // joystick_.mode_left/right); the cached byte is consumed for bits 2
    // (5060) and 0 (scandouble).  Pre-pass-7 jnext unconditionally re-
    // applied 0x41 here on every soft reset, wiping any user-toggled F2/F3
    // state.  PASS-8 — power-on default 0x41 is now seeded in the
    // constructor (NextReg::NextReg, see comment block there); reset()
    // unconditionally preserves the byte.
    const uint8_t saved_05 = regs_[0x05];

    // PASS-7 NR 0x09 reset preservation. Same shape as NR 0x06.
    // VHDL zxnext.vhd:1121-1123, 1304 declare four NR 0x09 sub-signals:
    //   nr_09_psg_mono [7:5]   = "000"  (initial-only)
    //   nr_09_sprite_tie [4]   = '0'    (RESET to '0' at :4937)
    //   nr_09_hdmi_audio_en[2] = '1'    (initial-only; stored as NOT
    //                                    nr_wr_dat(2), reads back inverted)
    //   nr_09_scanlines [1:0]  = "00"   (initial-only; written from
    //                                    nr_wr_dat(1:0) at :5859-5860)
    // ONLY `nr_09_sprite_tie` is in the reset block (line 4937).  The other
    // bits survive reset.  The cache `regs_[0x09]` round-trips bit 2
    // unchanged (write stores `v`, read returns `not nr_09_hdmi_audio_en`
    // which equals nr_wr_dat(2) → same as cached).  Preserve bits 7:5 / 3 /
    // 2 / 1:0; force bit 4 = 0 to mirror the VHDL reset clause.
    const uint8_t saved_09 = regs_[0x09];
    const uint8_t computed_09 = static_cast<uint8_t>(saved_09 & 0xEF);

    // PASS-8 NR 0x0A reset preservation. VHDL zxnext.vhd:1124-1128 declare
    // five NR 0x0A sub-signals:
    //   nr_0a_mf_type             [7:6] = "00"  (initial-only)
    //   nr_0a_sd_swap             [5]   = '0'   (initial-only)
    //   nr_0a_divmmc_automap_en   [4]   = '0'   (initial-only)
    //   nr_0a_mouse_button_reverse[3]   = '0'   (initial-only)
    //   nr_0a_mouse_dpi           [1:0] = "01"  (initial-only)
    // None of these appear in the master reset block at zxnext.vhd:4930+;
    // the only mutator is the NR 0x0A write handler at :5191-5198 (gated
    // on config_mode for bits 7:5). The values therefore SURVIVE both hard
    // and soft reset. NB: bit 2 reads back as '0' (VHDL :5912 — `'0'` in
    // the read mux). The NR 0x0A read handler sources from authoritative
    // subsystem state for ALL bits, so the cache exists primarily to
    // round-trip the last-written byte across reset. PASS-8 — power-on
    // default 0x01 (mouse_dpi="01" only) is seeded in the constructor
    // (NextReg::NextReg); reset() unconditionally preserves the byte.
    const uint8_t saved_0a = regs_[0x0A];

    // PASS-8 NR 0x10 reset preservation. VHDL zxnext.vhd:1132-1133 declare
    //   nr_10_flashboot [7] = '0'
    //   nr_10_coreid    [4:0] = "00001"
    // as initial-value-only signals. No reset clause anywhere in zxnext.vhd
    // — the only mutators are the NR 0x10 write paths at :5681 / :5683 /
    // :5699 / :5701. Both fields SURVIVE reset. Read mux at :5924 composes
    //   '0' & nr_10_coreid & i_SPKEY_BUTTONS(1:0)
    // → power-on byte = 0_00001_00 = 0x04 (with idle buttons). Power-on
    // default 0x04 is seeded in the constructor; reset() preserves
    // whatever value was last written. The buttons (bits 1:0) are a
    // runtime input; jnext models them as 0 (idle) — so the cached byte
    // does not need to track them, only the NR 0x10 writable fields.
    const uint8_t saved_10 = regs_[0x10];

    // PASS-8 NR 0x11 reset preservation. VHDL zxnext.vhd:1134 declares
    //   nr_11_video_timing := std_logic_vector(g_video_def);
    // (3 bits, board generic; g_video_def is "000" in every top level,
    // zxnext_top_issue2/4/5.vhd:36).
    // No reset clause anywhere; the only mutator is the NR 0x11 write
    // handler at :5208-5217 (gated on config_mode). Value SURVIVES reset.
    // The write handler in emulator.cpp stores the masked byte (bits 2:0
    // only) verbatim. Power-on default 0x00 is seeded in the constructor.
    const uint8_t saved_11 = regs_[0x11];

    // PASS-8 NR 0x8A reset preservation. VHDL zxnext.vhd:1236 declares
    //   nr_8a_bus_port_propagate : std_logic_vector(5 downto 0) := (others => '0');
    // No reset clause anywhere; the only mutator is the NR 0x8A write
    // handler at :5524-5525 (`nr_8a_bus_port_propagate <= nr_wr_dat(5:0)`).
    // Value SURVIVES reset. The C++ write_handler at emulator.cpp:2100-2102
    // canonicalises the byte to `(v & 0x3F)` matching the read mux at :6153
    // (`port_253b_dat <= "00" & nr_8a_bus_port_propagate`). Power-on default
    // 0x00 — the constructor's `regs_{}` value-init delivers it. Pre-pass-8
    // `regs_.fill(0)` would zero the cache on every reset, wiping any user-
    // set bus-port-propagate mask.
    const uint8_t saved_8a = regs_[0x8A];

    // GH #656: on issue 4/5 NR 0xF8..0xFA are registers with no reset clause
    // (zxnext.vhd:7553 on); on issue 2/3 they are wired to 0 (:7424-7429) and
    // the cache is wiped as before.
    const uint8_t saved_f8 = regs_[0xF8];
    const uint8_t saved_f9 = regs_[0xF9];
    const uint8_t saved_fa = regs_[0xFA];

    regs_.fill(0);
    if (board_issue_ >= 2) {
        regs_[0xF0] = 0x80;   // select = 1, XADC/DNA off (zxnext.vhd:7446-7469)
        regs_[0xF8] = saved_f8;
        regs_[0xF9] = saved_f9;
        regs_[0xFA] = saved_fa;
    }
    regs_[0x0F] = board_issue_;
    regs_[0x80] = computed_80;
    regs_[0x7F] = saved_7f;
    regs_[0x8C] = computed_8c;
    // Reset defaults from VHDL / ZX Next documentation
    // Machine ID: VHDL-faithful 0x0A (g_machine_id generic in
    // zxnext_top_issue{2,4,5}.vhd:35).
    // NextZXOS-boot fix (2026-07-09, ZXGO-COMPARISON doc): jnext used to
    // deviate to 0x08 (HWID_EMULATORS) on the belief that 0x0A pushes
    // NextZXOS into an FPGA-flash flow that fails under emulation. The
    // zx_go reference emulator documents the opposite: 0x08 made
    // NextZXOS's ROM1 machine-ID check take an emulator branch that broke
    // its boot, fixed by returning 0x0A — and it boots NextZXOS
    // end-to-end with 0x0A. Covered by test MID-01 in
    // test/nextreg/nextreg_integration_test.cpp.
    regs_[0x00] = 0x0A;
    regs_[0x01] = core_version_;  // core version, 3.02 by default (VHDL g_version = X"32")
    regs_[0x03] = 0x00;  // machine type: ZXNext
    // NR 0x05 power-on default: 0x41 per VHDL read formula at zxnext.vhd:5897.
    // VHDL signal defaults: nr_05_joy0 = "001" (Kempston1, :1105),
    // nr_05_joy1 = "000" (Sinclair2, :1106), nr_05_5060 = '0' (:1302),
    // nr_05_scandouble_en = '1' (:1303). Read formula composes these as
    //   joy0[1:0]<<6 | joy1[1:0]<<4 | joy0[2]<<3 | eff_5060<<2 |
    //   joy1[2]<<1  | eff_scandouble = 0x40 | 0x01 = 0x41.
    // PASS-7: preserved across reset — no `nr_05_*` reset clause anywhere
    // in zxnext.vhd. `saved_05` holds the pre-fill byte (or 0x41 on first
    // boot when value-init left it at 0).
    regs_[0x05] = saved_05;
    // NR 0x06 — write the preserved-with-bits-7,5-forced-to-'1' value. See
    // PASS-6 comment above for the VHDL rationale. On power-on the
    // constructor-time `regs_{}` value-init means saved_06 == 0, so
    // computed_06 == 0xA0 — matching the pre-pass-6 G125 power-on behaviour.
    // Subsequent resets preserve bits 6/4/3/2/1/0 of NR 0x06 verbatim.
    regs_[0x06] = computed_06;
    regs_[0x07] = 0x00;  // CPU speed: 3.5 MHz
    // NR 0x09 — PASS-7 preserved-with-bit-4-forced-to-'0' value. See the
    // PASS-7 comment block above (where saved_09 is captured) for the VHDL
    // rationale. Power-on read default is 0x00 — `regs_{}` value-init
    // delivers it; subsequent resets preserve bits 7:5/3/2/1:0 verbatim.
    regs_[0x09] = computed_09;
    // PASS-8 — NR 0x0A preserved across reset. See `saved_0a` capture above.
    // Power-on first-boot seeds 0x01 (mouse_dpi="01" only); subsequent
    // resets keep whatever was last written.
    regs_[0x0A] = saved_0a;
    regs_[0x0B] = 0x01;  // IO mode: VHDL zxnext.vhd:4939-4941 (iomode_0=1 on reset)
    // PASS-8 — NR 0x10 preserved across reset. See `saved_10` capture above.
    // VHDL zxnext.vhd:1133: `nr_10_coreid <= "00001"` (5 bits, bits 6:2 in
    // the read mux). Read mux at zxnext.vhd:5924 composes
    //   '0' & nr_10_coreid & i_SPKEY_BUTTONS(1:0)
    // → 0_00001_00 = 0x04 with buttons idle (jnext models them as 0). G56.
    // Power-on first-boot seeds 0x04; subsequent resets preserve whatever
    // value was last written via NR 0x10 (e.g. flashboot bit toggles).
    regs_[0x10] = saved_10;
    // PASS-8 — NR 0x11 preserved across reset. See `saved_11` capture above.
    // VHDL :1134 default = g_video_def (typically "011" for +3 timing).
    regs_[0x11] = saved_11;
    // PASS-8 — NR 0x8A preserved across reset. See `saved_8a` capture above.
    // VHDL :1236 declares `nr_8a_bus_port_propagate := (others => '0')` as
    // initial-only; no reset clause. Power-on default 0x00 — `regs_{}`
    // value-init delivers it.
    regs_[0x8A] = saved_8a;
    // PASS-8 — NR 0x14 / 0x4A / 0x4B / 0x4C VHDL master-reset-block defaults.
    // VHDL zxnext.vhd:4946 / 5014 / 5016 / 5018 reload these bytes on every
    // reset:
    //   nr_14_global_transparent_rgb     <= X"E3"
    //   nr_4a_fallback_rgb               <= X"E3"
    //   nr_4b_sprite_transparent_index   <= X"E3"
    //   nr_4c_tm_transparent_index       <= X"F" (4 bits — read mux at
    //                                             :6056 composes "0000" & idx)
    // Pre-pass-8 the cache was wiped to 0 by `regs_.fill(0)` and there are
    // no read handlers for these registers, so reads after reset returned 0
    // instead of the VHDL post-reset value. The renderer/palette
    // subsystems already reset their authoritative copies to 0xE3/0xE3/
    // 0xE3/0x0F (renderer.h:51, palette.cpp:88-90), so installing the
    // matching cache bytes here keeps NextReg::read aligned with the live
    // subsystem state on the cycle immediately after reset.
    regs_[0x14] = 0xE3;
    regs_[0x4A] = 0xE3;
    regs_[0x4B] = 0xE3;
    regs_[0x4C] = 0x0F;
    // Sub-version: VHDL g_sub_version = X"03" generic in
    // zxnext_top_issue2.vhd:38 (also issue4/issue5). Read mux at
    // zxnext.vhd:5917-5918 returns g_sub_version verbatim.
    regs_[0x0E] = core_sub_version_;
    // Port-enable registers: VHDL zxnext.vhd:1226-1230, 5052-5057.
    // When reset_type='1' (the power-on default), nr_82-85 enable[3:0]
    // bits reload to ones. The reset_type bit (NR 0x85 bit 7) itself is
    // never touched by the reset block (only by power-on init :1230 and
    // explicit writes :5509), so it always survives across reset_type_1
    // and reset_type_0 paths alike. 0x85 read mux composes
    //   reset_type & "000" & enable[3:0]
    // (zxnext.vhd:6138). When reset_type='0', the enables survive too.
    if (reset_type_1) {
        regs_[0x82] = 0xFF;
        regs_[0x83] = 0xFF;
        regs_[0x84] = 0xFF;
        regs_[0x85] = static_cast<uint8_t>((saved_85 & 0x80) | 0x0F);
    } else {
        regs_[0x82] = saved_82;
        regs_[0x83] = saved_83;
        regs_[0x84] = saved_84;
        // VHDL zxnext.vhd:6138 read mux composes 0x85 as
        //   reset_type & "000" & enable[3:0]
        // (bits 6:4 always read 0). Apply the same pack mask to the
        // stored byte so the cached value never leaks the dropped bits.
        regs_[0x85] = static_cast<uint8_t>(saved_85 & 0x8F);
    }
    // NR 0x86 / NR 0x87 / NR 0x88 / NR 0x89 bus port enables: VHDL
    // zxnext.vhd:1231-1235 — power-on defaults are (others=>'1') for the
    // enable bytes and reset_type='1' (bit 7 of 0x89). Read mux at
    // zxnext.vhd:6140-6150 returns each byte directly (0x89 composes
    // bit7=reset_type | "000" | enable[3:0]).
    //
    // PASS-5 FIX: VHDL zxnext.vhd:5061-5067 gates the reset on
    // `nr_89_bus_port_reset_type='0'` — the INVERSE polarity of the
    // 0x82-0x85 group. With bit 7 = 1 (the power-on default) the values
    // survive the reset; with bit 7 = 0 they reload to the power-on
    // defaults. The reset_type bit itself is never reset (only set at
    // power-on or by an explicit write at :5522), so it survives both
    // paths. Pre-pass-5 the emulator applied unconditional 0xFF/0x8F
    // here, clobbering software-locked bus-port masks on every reset.
    if (bus_reset_type_0) {
        regs_[0x86] = 0xFF;
        regs_[0x87] = 0xFF;
        regs_[0x88] = 0xFF;
        regs_[0x89] = static_cast<uint8_t>((saved_89 & 0x80) | 0x0F);
    } else {
        regs_[0x86] = saved_86;
        regs_[0x87] = saved_87;
        regs_[0x88] = saved_88;
        // VHDL zxnext.vhd:6150 read mux composes 0x89 the same way as 0x85:
        //   reset_type & "000" & enable[3:0]. Mask to 0x8F.
        regs_[0x89] = static_cast<uint8_t>(saved_89 & 0x8F);
    }
    // VHDL zxnext.vhd:4594-4596 — nr_register resets to 0x24.
    selected_   = 0x24;

    // G62: VHDL zxnext.vhd:1102 declares
    //   signal nr_03_config_mode : std_logic := '1';
    // The only mutator is the NR 0x03 write_handler at :5147-5151 (set on
    // bits[2:0]=111, clear on bits[2:0] ∈ {001..110}). NO explicit reset
    // clause anywhere in zxnext.vhd, so the latch survives both hard and
    // soft reset — only the signal initialiser at :1102 (FPGA power-on)
    // sets it to '1'. The C++ member initialiser in nextreg.h handles
    // power-on; reset() must NOT overwrite it. Same shape as G63
    // (nr_03_machine_type) — see CFG-07 unit row and CFG-08-INT integration row.
    // nr_03_config_mode_ NOT reset here — VHDL latch survives reset.

    // GH #194: nr_04_romram_bank is NOT reset here — same reasoning as G62/G63
    // immediately above, applied to the register this code used to clear.
    // VHDL zxnext.vhd:1104 declares
    //   signal nr_04_romram_bank : std_logic_vector(7 downto 0) := (others => '0');
    // and the ONLY other sites are the use at :3045 and the two NR 0x04 write
    // handlers at :5717 (gen_romram_234) / :5732 (gen_romram_5), each inside a
    // generate process whose sole clause is `if nr_04_we = '1'`. The signal is
    // ABSENT from the `if reset = '1'` block at :4930-5111, so the latch
    // survives both hard and soft reset; :1104 is an FPGA-configuration-time
    // initialiser, NOT a reset clause. The C++ member initialiser in nextreg.h
    // handles power-on, and a hardware hard reset (which reconfigures the FPGA)
    // is modelled by reconstructing the Emulator in emulator_cold_boot().
    // Rows: nextreg_integration RSTD-04-01 (soft preserves) / RSTD-04-02 (cold
    // boot clears); mmu_test MMU-CFG-06 / CFG-12 for the Mmu mirror.
    // nr_04_romram_bank_ NOT reset here — VHDL latch survives reset.

    // VHDL zxnext.vhd:1099-1103 — power-on defaults for the NR 0x03 state:
    //   nr_03_machine_timing = "011" (+3 timing)
    //   nr_03_user_dt_lock   = '0'
    //   nr_03_machine_type   = "011" (+3 machine type)
    // These survive the selected-register shuffle and are composed into the
    // NR 0x03 read at zxnext.vhd:5894.
    //
    // G63: nr_03_machine_type is only mutated by NR 0x03 writes (VHDL
    // zxnext.vhd:5137-5145, gated on config_mode='1'). It has NO explicit
    // reset clause anywhere in zxnext.vhd, so the latch survives both hard
    // and soft reset — only the signal initialiser at :1103 (FPGA
    // power-on) sets it to "011". The C++ member initialiser in
    // nextreg.h handles power-on; reset() must NOT overwrite it.
    // GH #237: nr_03_machine_timing is the SAME shape and is now treated
    // the same way. It is mutated only by the gated NR 0x03 write at
    // zxnext.vhd:5124-5135, it has no reset clause anywhere in zxnext.vhd
    // (:4930-5111 contains no assignment to it), and only the :1099
    // initialiser sets it to "011" at FPGA power-on. Clobbering it here was
    // load-bearing in the wrong direction: Emulator::init() derives the
    // ContentionModel / Mmu machine-timing axis, the pulse-mode /INT width
    // and — since GH #237 — the whole raster geometry from this field, so a
    // soft reset silently rewrote a 48K or 128K machine's timing axis to +3
    // and unwound a guest-committed tim_sel the guest can still legitimately
    // hold. A hard reset re-seeds it from the CLI machine type in
    // Emulator::init()'s `!preserve_memory` block, and a true power-on is
    // modelled by reconstructing the Emulator (member initialiser in
    // nextreg.h), so nothing needs the clobber.
    // Rows: videotiming VT-GH237-04/05/06.
    //
    // nr_03_user_dt_lock is preserved by VHDL too (:1100, likewise absent
    // from the reset block) but is left clobbered here: it gates tim_sel
    // writes only in the permissive direction (clearing it can never block
    // a write that hardware would allow), no jnext surface derives state
    // from it, and it is out of scope for GH #237. Untouched, not endorsed.
    nr_03_user_dt_lock_   = false;
    // nr_03_machine_timing_ NOT reset here — VHDL latch survives reset.
    // nr_03_machine_type_   NOT reset here — VHDL latch survives reset.
}

void NextReg::apply_nr_03_config_mode_transition(uint8_t low3) {
    // VHDL zxnext.vhd:5147-5151 state machine on NR 0x03 bits[2:0]:
    //   111           → set   (re-enter config_mode)
    //   000           → no change
    //   001..110 else → clear (exit config_mode; machine_type commit happens
    //                          in the emulator-tier handler, gated by the
    //                          CURRENT config_mode at write time per line 5137)
    const uint8_t t = low3 & 0x07;
    if (t == 0x07) {
        if (!nr_03_config_mode_) Log::nextreg()->debug("NR 0x03: config_mode <- 1 (write bits 111)");
        nr_03_config_mode_ = true;
    } else if (t != 0x00) {
        if (nr_03_config_mode_) Log::nextreg()->debug("NR 0x03: config_mode <- 0 (write bits {:03b})", t);
        nr_03_config_mode_ = false;
    }
    // t == 0x00: no change
}

void NextReg::select(uint8_t reg) { selected_ = reg; }

uint8_t NextReg::read_selected() { return read(selected_); }

void NextReg::write_selected(uint8_t val) { write(selected_, val); }

uint8_t NextReg::read(uint8_t reg) {
    uint8_t val;
    if (read_handlers_[reg]) {
        val = read_handlers_[reg]();
    } else {
        val = regs_[reg];
    }
    // Guarded: see the should_log() rationale in PortDispatch::read
    // (src/port/port_dispatch.cpp). spdlog does not gate the level at the call
    // site for the format-string-with-arguments overload, so an unguarded
    // trace() costs an out-of-line call on every NextREG access with tracing
    // off — write() alone peaks at 63k/s.
    if (Log::nextreg()->should_log(spdlog::level::trace))
        Log::nextreg()->trace("NextREG read  reg={:#04x} val={:#04x}", reg, val);
    return val;
}

void NextReg::write(uint8_t reg, uint8_t val) {
    if (Log::nextreg()->should_log(spdlog::level::trace))
        Log::nextreg()->trace("NextREG write reg={:#04x} val={:#04x}", reg, val);
    // GH #276 B2 §4.3 — the ONE NextRegWrite hook. See set_debug_state() and
    // set_write_source() in the header for the two gates and why a Copper MOVE
    // is excluded here. Latched BEFORE the handler runs so `prev` is the byte
    // that was there; DELIVERED after commit, at the next boundary the drain
    // reaches, which for a CPU write is one instruction later (§4.3).
    // The `has_kind()` pre-gate is not decoration: without it every guest NR
    // write ran `nr_would_match()`, a linear scan of EVERY subscription, out of
    // line. Now an unsubscribed kind costs one integer test.
    if (debug_state_ && debug_state_->guest_access() &&
        write_source_ != jnext::dbg::EventSource::Copper &&
        debug_state_->nextreg_events_armed())
        latch_nr_write_(reg, val);
    // PASS-8 read-only register guard. VHDL zxnext.vhd:5887, 5917, 5920
    // — NR 0x01 (g_version), NR 0x0E (g_sub_version), NR 0x0F
    // (g_board_issue) are RO board-generic constants; their read mux
    // composes from `g_*` generics, never from a stored register. There
    // is also no `nr_01_we` / `nr_0e_we` / `nr_0f_we` write-strobe in the
    // write decoder at :4860+. Software writes therefore have NO effect
    // in real hardware. Pre-pass-8 the raw byte was stored verbatim
    // (because no handler was registered), polluting the cache and
    // causing subsequent reads to return the polluted byte instead of
    // the static generic. Drop those writes silently — the install-time
    // values from reset() (regs_[0x01] / [0x0E] = the configured core
    // version, regs_[0x0F] = the configured board issue) become the read-back
    // source of truth.
    //
    // V22-NMP-01 (Pass-22) — REJECTED by independent reviewer. The
    // commented-out `nr_c2_we`/`nr_c3_we` at zxnext.vhd:5601-5605 are
    // vestigial duplicates inside a second clocked decoder process; the
    // ACTIVE strobe assignments are in the combinatorial decoder process
    // at :4894-4895 (NOT commented out). The latch elsif arms at
    // :2064-2067 ARE reachable from NextReg-port writes, and the read
    // mux at :6232-6236 returns the latched value. Pre-fix jnext was
    // VHDL-faithful via the `regs_[reg]=val` fall-through; adding 0xC2/
    // 0xC3 to the RO-guard would introduce a NEW divergence. NR 0xC2/
    // 0xC3 are STRUCTURALLY DIFFERENT from NR 0x01/0x0E/0x0F (which
    // have no `nr_XX_we` signal at all). The guard is correctly bounded
    // at NR 0x01/0x0E/0x0F only.
    //
    // Other RO-shaped registers (NR 0x00, NR 0x10, NR 0x14, NR 0x42) are
    // NOT guarded here:
    //   - NR 0x00 has its own read_handler that returns the static 0x08
    //     (HWID_EMULATORS), so the cache pollution is invisible to readers.
    //   - NR 0x10 IS writable in VHDL (:5681-5701) — bits 7 and 4:0 latch
    //     into `nr_10_flashboot` / `nr_10_coreid`. The handler's absence
    //     here means writes go through the cache, which IS correct.
    //   - NR 0x14 has a write_handler that fans out to subsystems.
    //   - NR 0x42 has a write_handler.
    if (reg == 0x01 || reg == 0x0E || reg == 0x0F) {
        return;
    }
    // G56 closure (Option C strategy b1): if a handler is registered, it
    // returns the canonical byte to be stored in regs_[reg]. Without a
    // handler, fall through to the raw written byte. Pre-G56 the raw byte
    // was always stored before calling the handler, which silently
    // overwrote any handler decision to mask reserved bits or reject
    // gated writes — making `regs_[]` diverge from the VHDL-faithful
    // value the handler had committed to subsystem state.
    if (write_handlers_[reg]) {
        // GH #230: hold the callable alive across its OWN invocation, rather
        // than calling through the array slot. The NR 0x02 write handler calls
        // Emulator::soft_reset() -> Emulator::init(), and init() re-registers
        // every NextREG handler — including write_handlers_[0x02]. Calling
        // through the slot therefore destroyed the std::function while its
        // body was still on the stack, which is undefined behaviour, and it is
        // reachable from ordinary guest code (any program writing NR 0x02
        // bit 0). It only ever appeared to work because the NR 0x02 handler
        // captures `this` alone: 8 bytes fit libstdc++'s small-object
        // buffer, so re-registering overwrote the capture in place with a
        // byte-identical one rather than freeing it.
        //
        // Cost: the copy allocates nothing for any handler registered today.
        // Their captures come in three shapes — `this` alone, nothing at
        // all, and `this` plus an `int` loop index (the NR 0x35/0x50/0x75
        // register banks) — of which the largest is 16 bytes, exactly
        // libstdc++'s inline capacity, and all are trivially copyable. So
        // none leaves the small-object buffer, and a NextREG write pays two
        // extra indirect calls (clone + destroy) and nothing else. Writes
        // come from the deferred CPU queue, Copper MOVEs and the debugger —
        // O(10^4-10^5)/s at worst, so this is noise.
        //
        // Semantics are unchanged: the handler still returns the canonical
        // byte stored in regs_[reg] (G56, above), and a handler that
        // re-registers its own slot still leaves the NEW handler installed.
        const auto handler = write_handlers_[reg];
        regs_[reg] = handler(val);
    } else {
        regs_[reg] = val;
    }
}

// G88: NMI return-address shadow latch.
// VHDL zxnext.vhd:2050-2085, 6232-6236 — at the NMIACK_LSB cycle the CPU pushes
// PCL to the stack and the same byte is latched into nr_c2_retn_address_lsb;
// at NMIACK_MSB the same happens for PCH → nr_c3_retn_address_msb. Both regs
// are read-only via the 0x243B/0x253B path (no software write handler), so we
// write directly into regs_[] rather than going through NextReg::write().
// GH #276 B2 — the out-of-line half of the NextRegWrite hook.
void NextReg::latch_nr_write_(uint8_t reg, uint8_t val) {
    jnext::dbg::EventTable* t = debug_state_->event_table();
    if (!t) return;
    if (!t->nr_would_match(reg, write_source_)) return;
    jnext::dbg::LatchEntry e;
    e.kind   = jnext::dbg::EventKind::NextRegWrite;
    e.source = write_source_;
    e.reg    = reg;
    e.value  = val;
    // peek(), not regs_[reg]: a register with a read handler composes its
    // canonical byte there, and peek() is the side-effect-free twin that
    // refuses a destructive handler it has no twin for.
    e.prev = peek(reg);
    debug_state_->latch_event(e);
}

void NextReg::set_nmi_return_address(uint16_t pc) {
    regs_[0xC2] = static_cast<uint8_t>(pc & 0xFF);
    regs_[0xC3] = static_cast<uint8_t>((pc >> 8) & 0xFF);
}

void NextReg::set_write_handler(uint8_t reg, std::function<uint8_t(uint8_t)> fn) {
    write_handlers_[reg] = std::move(fn);
}

void NextReg::set_read_handler(uint8_t reg, std::function<uint8_t()> fn) {
    read_handlers_[reg] = std::move(fn);
    // Installing a plain (non-destructive) handler RETIRES any destructive wiring for
    // this register. Otherwise re-registering NR 0x2C through this setter would leave
    // peek() calling a stale twin for a handler that no longer exists.
    peek_handlers_[reg]    = nullptr;
    destructive_read_[reg] = false;
}

void NextReg::set_destructive_read_handler(uint8_t reg,
                                           std::function<uint8_t()> read_fn,
                                           std::function<uint8_t()> peek_fn) {
    read_handlers_[reg]   = std::move(read_fn);
    peek_handlers_[reg]   = std::move(peek_fn);
    destructive_read_[reg] = true;
}

uint8_t NextReg::peek(uint8_t reg) const {
    // The debugger's read: the register's live value, with no side effect and no
    // trace line. Order matters — the destructive check must come BEFORE the read
    // handler, or peek() would call the very handler it exists to avoid.
    if (peek_handlers_[reg]) return peek_handlers_[reg]();
    if (destructive_read_[reg]) return regs_[reg];   // declared destructive, no twin
    if (read_handlers_[reg])   return read_handlers_[reg]();
    return regs_[reg];
}

// GH #27 S3 — the ONE field list (design §9.2). Block 3, 262 bytes.
//
// `bytes` rather than `blob` for the 256-byte register file: §6.1 puts guest
// memory and peripheral stores of 8 KB or more in a ZIP member, and a
// 256-byte file is neither — it becomes a 512-character hex string whose
// exact length the schema pins, so a descriptor that silently resized the
// array would fail validation.
//
// No field carries a DECLARED DEFAULT even though every one of them has a
// documented VHDL power-on value right there in the header: §12.2's gate for
// declared defaults is S6's, and this file is exactly where an ungated second
// copy would be most tempting and most wrong — the VHDL citations live on the
// member declarations, and a second copy here would be the one that drifted.
void NextReg::describe_state(jnext::save::StateDesc& d)
{
    d.u8("selected", selected_);
    d.bytes("regs", regs_.data(), regs_.size());
    // nr_03_config_mode_ appended at the end. Feeds the in-process rewind
    // ring buffer only, so snapshot format compatibility across builds is
    // not a concern here.
    d.boolean("nr_03_config_mode", nr_03_config_mode_);
    d.u8("nr_04_romram_bank", nr_04_romram_bank_);
    // NR 0x03 composed-read state (VHDL zxnext.vhd:1099-1103, :5894). The
    // 3-bit masks the restore applies are in `load_state`, not here: they are
    // a property of the restore, and in the declaration they would change
    // what the write direction emits.
    d.u8("nr_03_machine_timing", nr_03_machine_timing_);
    d.boolean("nr_03_user_dt_lock", nr_03_user_dt_lock_);
    d.u8("nr_03_machine_type", nr_03_machine_type_);
}

void NextReg::save_state(StateWriter& w) const
{
    jnext::save::save_via_desc(*this, w, /*machine_level=*/false);
}

void NextReg::load_state(StateReader& r)
{
    jnext::save::load_via_desc(*this, r, /*machine_level=*/false);
    // Both NR 0x03 sub-fields are 3 bits wide (VHDL zxnext.vhd:1099, :1103),
    // and every setter in this class masks them the same way.
    nr_03_machine_timing_ = static_cast<uint8_t>(nr_03_machine_timing_ & 0x07);
    nr_03_machine_type_   = static_cast<uint8_t>(nr_03_machine_type_ & 0x07);
    // Issue 2/4 force bit 7 of NR 0x04 to 0 (zxnext.vhd:5717); an issue 5 state
    // may hold it.
    if (board_issue_ < 3) nr_04_romram_bank_ &= 0x7F;
    // NR 0x01 / 0x0E are generics, not state (GH #630): the loaded file's copy
    // is replaced by this build's configured core version.
    regs_[0x01] = core_version_;
    regs_[0x0E] = core_sub_version_;
    // NR 0x0F is a generic too (GH #656): the running board wins, and a state
    // saved on another board says so once.
    if (regs_[0x0F] != board_issue_) {
        Log::nextreg()->warn(
            "loaded state was saved on a board issue {} Next; this machine is issue {} "
            "(NR 0x0F reads the running board)",
            static_cast<int>(regs_[0x0F]) + 2,
            static_cast<int>(board_issue_) + 2);
        regs_[0x0F] = board_issue_;
    }
}
