# Compositor Subsystem — VHDL-Derived Compliance Test Plan

Systematic compliance test plan for the video compositor / layer mixing
subsystem of the JNEXT ZX Spectrum Next emulator, derived exclusively from
the authoritative VHDL source
(`cores/zxnext/src/zxnext.vhd`, stage 2 of the video pipeline).

## Plan Rebuilt 2026-04-14 — RETRACTION OF PRIOR 74/74 CLAIM

The previous revision of this document (see git history) reported a
74/74 test pass rate. **That claim is retracted.** The Task 4 critical
review found the plan and its corresponding test code
(`test/compositor/compositor_test.cpp`) were suffering from three
structural problems that together made the pass rate coverage theatre:

1. **Wrong transparency model.** The test runner used ARGB alpha
   (`0xFF000000` vs `0x00000000`) as the transparency discriminator for
   every layer (see `compositor_test.cpp` line 69: `TRANSPARENT =
   0x00000000; // alpha=0`). The VHDL compositor does **not** look at
   ARGB alpha at all. It compares the upper 8 bits of the 9-bit palette
   output (`*_rgb_2(8 downto 1)`) against `transparent_rgb_2`
   (NR 0x14, 8 bits) for ULA, Tilemap (text mode only) and Layer 2, and
   uses the layer-engine-produced `pixel_en` signal for Sprites, Tilemap
   (non-text) and Layer 2 (empty pixels). Tests that rely on alpha
   therefore cannot detect the class of real bug where a layer pixel
   whose palette output equals NR 0x14 is erroneously treated as opaque,
   nor the inverse.

2. **Anti-tests locking in blend-mode bugs.** Several prior rows
   asserted that the U-layer delivered to blend modes 110/111 was the
   opaque ULA post-stencil RGB. The VHDL at lines 7141–7178 shows the
   blend path for `ula_blend_mode_2 = "00"` uses `ula_mix_rgb`
   (the raw, pre-stencil, pre-ulatm-merge ULA signal) — not
   `ula_final_rgb`. Those tests were pinning the wrong signal.

3. **~70% coverage missing.** The prior plan listed categories but
   never expanded them into per-row preconditions/stimulus/expected.
   It did not cover: the L2 priority bit promoting L2 **above the blend
   result** in modes 110/111 (line 7300, 7342); the non-trivial
   `mix_top/mix_bot` selection per `ula_blend_mode_2` (lines 7141–7177);
   the `ulatm_rgb` selector interaction with `tm_pixel_below_2`
   (line 7116); stencil AND semantics (line 7113); the "border
   exception" condition clause shared across modes 011/100/101; and the
   9-bit RGB extension `fallback_rgb & (fallback_rgb(1) or
   fallback_rgb(0))` on line 7214.

This rebuild derives every expected value from a specific line in
`zxnext.vhd`. No expected value is taken from the C++ implementation.

**Current status (2026-04-28, Task 8 t1):** compositor_test 140/136/0/4 (97%);
compositor_integration_test 7/7/0/0 (100%). Net 9 SKIP closures this session:

* **G108 (PFF-G108-01/02/03)** re-homed to compositor_integration_test
  with full Emulator harness. New `Emulator::port_ff_reg_` field +
  fan-out wiring in NR 0x69 (b5:0), NR 0x22 (b2), NR 0xC4 (b0
  inverted) handlers; port-0xFF write latches whole byte.
  Author of plan-comment correction at NR 0xC4 handler. 4 rows added
  (G108-01/02/02b/03/04 — last covers the port-FF priority).

* **G27 (BLANK-G27-01)** converted from skip() to a passing
  combinational-lockstep witness: the jnext compositor model is
  combinational, so `rgb_blank_n_6` vs `rgb_blank_n` cannot drift.
  Test pins the invariant via two adjacent columns (active/blank
  stylised edge) each picking up their own layer state.

* **G93 (L2P-19)** converted from skip() to a passing native-640
  witness: when L2 is rendered natively at 640px, both even and odd
  pixel columns observe priority promotion. Tests
  `composite_scanline(width=640)` with distinct stimuli.

* **G04 (PSCAN-G04-01)** — NR 0x14 transparent_rgb per-scanline
  snapshot landed on Renderer (`transparent_rgb_per_line_`); G04-02
  (NR 0x4B) and G04-03 (NR 0x4C) deferred to Sprites/Tilemap suites
  per cross-bucket gap-doc ownership.

* **G11 (PSCAN-G11-01/02/03)** — NR 0x68 b0 (stencil), b6:5
  (blend mode), b3 (ULA+) per-scanline snapshots landed on
  Renderer / Ula. Standard snapshot/init/getter idiom matching
  `fallback_per_line_` / `ula_enabled_per_line_` pattern.

* **G26 (UB-G26-01/02)** — both LIVE. UB-G26-02 landed earlier under
  the VHDL-as-oracle rule (no external confirmation needed, and none
  is available); UB-G26-01 landed 2026-09-24 (GH #201). The earlier
  "blocked on FPGA-team oracle confirmation" posture is withdrawn:
  the VHDL IS the oracle, and Open Questions §1/§2 below are answered
  by reading zxnext.vhd:7163-7177 rather than by asking anyone.

* **2026-07-13 (Task 43 + Task 45) — per-line snapshot *consumption*
  now covered, not just bookkeeping.** `stencil_mode_per_line_` /
  `blend_mode_per_line_` (Task 43) and `transparent_rgb_per_line_`
  (Task 45) each existed with a snapshot/init/getter trio but zero
  call sites in `composite_scanline`, so a mid-frame Copper MOVE to
  NR 0x68 b0/b6:5 or NR 0x14 took effect one scanline too early. Fixed
  in `src/video/renderer.cpp`/`src/core/emulator.cpp`; new deferral
  rows **TR-50/51**, **STEN-20/21**, **UTB-50/51** (Group TR/STEN/UTB
  below) prove the fix — see the note above Group BLANK for how they
  differ from the pre-existing PSCAN-G04-01/G11-01/G11-02 bookkeeping
  rows. `compositor_test` 187→189.

* **2026-07-13 (Task 46) — sixth and last instance of the same bug
  class, and the only one with a user-visible rendering consequence.**
  `Layer2::render_scanline` read a SEPARATE live member
  (`PaletteManager::global_transparency()`), not
  `Renderer::transparent_rgb_per_line_`, so it did not benefit from
  Task 45's fix at all. Worse than TR-50/51's case: Layer2
  *skip-writes* transparent pixels (`layer2.cpp`'s `continue` paths
  leave `dst[]` at the caller's TRANSPARENT sentinel), so a pixel
  Layer2 wrongly judged transparent during the stale-live window was
  DESTROYED before `composite_scanline`'s own NR 0x14 check
  (`renderer.cpp`'s `l2_transp` clause) ever saw it — that check can
  only narrow an already-written pixel to transparent, never recover
  one that was never written. Fixed by giving
  `Layer2::render_scanline` a mandatory `transparent_rgb` parameter
  and having `Renderer::render_row` pass
  `transparent_rgb_for_line(row)`. New rows **TR-52/53** (Group TR
  below) exercise the REAL `Layer2` via `Renderer::render_row` (not a
  hand-set `layer2_line_`), because the bug is one pipeline stage
  before `composite_scanline`.

  Also proved (exhaustive property check, all 512 RGB333 palette
  values × all 256 NR 0x14 values, 0 violations) that once Layer2 and
  the compositor read the SAME snapshot, `renderer.cpp`'s
  `(l2_px & 0xFFFFFF) == nr14_rgb` redundant check is provably
  unreachable whenever `is_transparent(l2_px)` is false — documented
  in place, not deleted (harmless, and a future change to either
  RGB-expansion function would silently resurrect a real bug if the
  guard were gone). **Independent review flagged that the initial
  check was a one-off scratch calculation with no committed
  artefact** — a comment cannot enforce an invariant. Committed as a
  permanent **L2EQ-01** row (Group L2EQ below) that re-derives the
  proof through the real production API
  (`PaletteManager::write_9bit`/`layer2_rgb8`/`layer2_colour`,
  `Renderer::rrrgggbb_to_argb`); re-running it under review caught a
  bug in the *test's own* first draft (an over-claimed biconditional
  that does not actually hold — the converse direction is genuinely
  false at `r3=g3=0, b3=1, X=0x00`) before it could ship, then
  mutation-confirmed the corrected one-directional row fails when
  either expansion function is deliberately broken.

  **Also, `Layer2::render_scanline_debug` initially shipped an
  INCORRECT architectural claim** — that the debugger's Layer 2
  panel views had "no meaningful per-line snapshot to defer to" and
  should therefore read the live NR 0x14 value on purpose. Independent
  review found this false: `src/debugger/video_panel.cpp`'s
  `replay_rewind()`/`replay_line()` already perform a genuine per-row
  replay of the paused frame for everything Layer2 itself owns
  (bank/scroll/clip); NR 0x14 was simply the one input this function
  still took from the live register instead of from that replay.
  Fixed by threading `transparent_rgb` through
  `render_scanline_debug` too and having the panel pass
  `Renderer::transparent_rgb_for_line(row)` at both the
  `LAYER2_ACTIVE` and `LAYER2_SHADOW` call sites — mirroring the
  `BACKGROUND` view's pre-existing `fallback_for_line(row)` read.
  Regression-guarded by new **DVP-21/21a/21b** in
  `test/debugger/video_panel_test.cpp` (`debugger_video_panel_test`
  80→83) — see that file's own header comment for detail; not
  duplicated here since it is a debugger-panel suite, not this one.

  `compositor_test` 189→192 (TR-52, TR-53, L2EQ-01).

* **2026-07-23 (GH #73) — NR 0x15 per-scanline replay (G02) WIRED; was
  dormant.** `Renderer::write_nr15` / `start_frame_nr15` /
  `apply_changes_for_line_nr15` existed with ZERO callers — only the
  change-log type had been built, never the wiring, so a mid-frame
  NR 0x15 write (layer priority b4:2 / sprite enable b0) collapsed to
  the frame-end value. Now wired end to end: the NR 0x15 dispatcher
  calls `write_nr15`, `Emulator::begin_new_frame` calls
  `start_frame_nr15`, `on_scanline` tags, and `render_frame` does the
  standard rewind/apply/flush. The line-by-line audit of the dormant
  code found it was missing the vblank drain every sibling log has —
  `flush_remaining_changes_nr15()` added (a one-time NR 0x15 write
  during vblank was otherwise lost forever). The sprite render gate in
  `render_row` now consumes the per-line-replayed `sprite_en_` instead
  of the engine's end-of-frame live flag (VHDL zxnext.vhd:6819/
  6906-6907/6934/7118 — sprites.vhd has no b0 input; the pixel gate
  lives in the video pipeline). New Group PSCAN sub-group **G02**
  rows PSCAN-G02-01..05 (see below) drive the real `render_frame` end
  to end; each was mutation-tested (unwired apply / zeroed baseline /
  removed flush / reverted gate / reordered cap check — each target
  row red, restore green). `compositor_test` 225→230.

* **2026-07-24 — the last 3 skips resolved; suite at 0 skips.** All
  three were `LR` rows owned by
  [LORES-TEST-PLAN-DESIGN.md](LORES-TEST-PLAN-DESIGN.md) (group 7/8
  there for the full record). **LR-140** skip→check: the "unobservable"
  ruling was a jnext gap, not a hardware unreachability — the missing
  `ula_select_bgnd` consumer (zxnext.vhd:6986-6991) was implemented in
  `Ula`'s ULAnext render branches, with `Renderer::render_row` pushing
  the per-line NR 0x4A ARGB; the live row asserts the LoRes bypass and
  carries a stimulus-validity guard leg (both legs mutation-tested:
  consumer reverted → guard leg red; LoRes substitution suppressed
  under ULAnext → LoRes leg red; restore → green). **LR-127/LR-128**
  retired-row tombstone `skip()`s removed under the owner-authorized
  zero-skip mandate; the retirement record lives in the LoRes plan.
  `compositor_test` 230→228 (2 tombstone rows gone; LR-140 now counted
  as pass), 0 fail, **0 skip**.

---

**Pre-Task 8 baseline (2026-04-17, commit `3fda139`):** **114/114 pass (100%), 0 fail, 0 skip.**
All 15 previously-failing tests fixed this session:
- (3) Stencil mode (NR 0x68 bit 0) implemented with tm_enabled gate.
- (5) L2 palette bit 15 priority promotion added across all 8 modes.
- (6) Border exception for modes 011/100/101 with correct 3-way VHDL condition.
- (7) NR 0x15[0] global sprite_en gating at compositor boundary.
- BL-27 test oracle corrected (VHDL 7314 gates sub formula on mix_rgb_transparent).
- Save/load state extended for sprite_en_, stencil_mode_, tm_enabled_.
- Per-scanline clear + hi-res doubling for layer2_priority_ and ula_border_ arrays.

**Known runtime wiring gaps** (compositor logic correct, data pipeline incomplete):
- layer2_priority_[] not populated at runtime (PaletteManager discards bit 15).
- ula_border_[] not populated at runtime (ULA render path doesn't mark border pixels).
- Both are driven directly by tests; full wiring deferred to a follow-up task.

### NR 0x15 bit-field clarification

The task brief claimed "NR 0x15 bits 2:0" control the priority mode.
**This is incorrect according to VHDL** and is noted here to prevent
future confusion. The authoritative mapping is `nr_wr_dat(4 downto 2)`
(`zxnext.vhd:5232`), stored into
`nr_15_layer_priority` (`zxnext.vhd:1141`), which is a
`std_logic_vector(2 downto 0)`:

| NR 0x15 bits | Function | Source |
|--------------|----------|--------|
| 7 | `nr_15_lores_en` (LoRes enable) | `zxnext.vhd:5229` |
| 6 | `nr_15_sprite_priority` (sprite zero on top) | `zxnext.vhd:5230` |
| 5 | `nr_15_sprite_border_clip_en` | `zxnext.vhd:5231` |
| 4:2 | `nr_15_layer_priority` (3-bit mode selector) | `zxnext.vhd:5232` |
| 1 | `nr_15_sprite_over_border_en` | `zxnext.vhd:5233` |
| 0 | `nr_15_sprite_en` (global sprite enable) | `zxnext.vhd:5234` |

The 8 encodings of the 3-bit mode are:

| `layer_priorities_2` | Mnemonic | Top → Bottom | VHDL `case` line |
|----------------------|----------|--------------|------------------|
| `000` | SLU | Sprite → Layer 2 → ULA | 7218 |
| `001` | LSU | Layer 2 → Sprite → ULA | 7230 |
| `010` | SUL | Sprite → ULA → Layer 2 | 7240 |
| `011` | LUS | Layer 2 → ULA → Sprite | 7252 |
| `100` | USL | ULA → Sprite → Layer 2 | 7262 |
| `101` | ULS | ULA → Layer 2 → Sprite | 7274 |
| `110` | Blend add | L2 + U additive (clamped to 7) | 7286 |
| `111` | Blend sub | L2 + U − 5 (clamped to [0,7]) | 7312 |

## Out-of-scope (delegated to other subsystem plans)

The following NR 0x15 bits and ULA sub-modes affect pixels that arrive at
the compositor but their **internal semantics** belong to other subsystem
test plans. The compositor plan only verifies that the signal crosses the
boundary correctly (see the explicit boundary rows in the PRI-BOUND and
TR groups).

| Feature | Delegated to | Reason |
|---------|--------------|--------|
| NR 0x15 bit 7 `nr_15_lores_en` (LoRes enable) | ULA / LoRes plan | LoRes is folded into the ULA pixel path before stage 2; the compositor only sees `ula_rgb_2`. See Open Question 3 and 5 below. |
| NR 0x15 bit 6 `nr_15_sprite_priority` (sprite-0 on top among sprites) | Sprites plan | Resolved inside `sprites.vhd` before `sprite_pixel_en_o` reaches the compositor. |
| NR 0x15 bit 5 `nr_15_sprite_border_clip_en` | Sprites plan | Gates the sprite clip window inside `sprites.vhd`; compositor only sees the resulting `sprite_pixel_en_2`. |
| ULA hi-res mode (NR 0x11, timing 256×192 at doubled pixel clock) | ULA plan | Produces a regular `ula_rgb_2` stream; compositor is resolution-agnostic at the ULA input boundary. |
| ULA hi-colour / ULAplus / ULANext attribute modes | ULA plan | Produce a regular `ula_rgb_2` stream through the ULA/TM shared palette; compositor sees only the post-palette 9-bit RGB. See boundary row TR-15. |
| Sprite transparent-index comparison (NR 0x4B) | Sprites plan | Comparison is inside `sprites.vhd:1067`; compositor verified at TRI-10/TRI-11 only. |
| Tilemap transparent-index nibble (NR 0x4C) | Tilemap plan | Comparison is inside `tilemap.vhd`; compositor verified at TRI-20 only. |

## Authoritative VHDL Source

All line numbers refer to `cores/zxnext/src/zxnext.vhd` unless stated
otherwise.

| Stage | Lines | Function |
|-------|-------|----------|
| Stage 0 | 6730–6832 | Per-scanline parameter capture |
| Stage 0.5 | 6834–6934 | Pixel data holding |
| Stage 1 | 6936–7005 | Dual-port palette RAM lookup |
| Stage 1.5 | 7006–7089 | Parameter propagation |
| Stage 2 | 7091–7356 | Transparency, SLU ordering, blend |
| Stage 3 | 7358–7415 | Output delay, blanking |

Supporting VHDL:
- `cores/zxnext/src/video/layer2.vhd` — Layer 2 pixel_en production.
- `cores/zxnext/src/video/sprites.vhd` — Sprite pixel_en production, including
  the sprite transparent-index comparison (NR 0x4B) at line 1067 and the
  clip/over-border gating.
- `cores/zxnext/src/video/tilemap.vhd` — Tilemap pixel_en and pixel_below
  production, text-mode attribute.
- `cores/zxnext/src/video/lores.vhd` — LoRes pixel generation (multiplexed
  into the ULA pixel data path).

## Transparency Oracle (The Historical Bug Epicentre)

There are **two distinct transparency mechanisms** in the Next video
pipeline and they must not be confused:

### 1. Index-based transparency (inside layer engines, pre-palette)

For sprites and tilemaps, the transparent **index** registers are
compared against the raw pixel index before palette lookup. These
comparisons live in `sprites.vhd` / `tilemap.vhd` and feed the
`pixel_en_o` output of those layers. Relevant NextREGs:

| NR | Signal | Comparison | Line |
|----|--------|------------|------|
| 0x4B | `nr_4b_sprite_transparent_index` (8 bit) | vs sprite index | `zxnext.vhd:4339` ties it into sprites.vhd `transp_colour_i` |
| 0x4C | `nr_4c_tm_transparent_index` (4 bit) | vs tilemap index (nibble) | `zxnext.vhd:4395` |

The sprite engine also uses the clip window and over-border gate to
produce `pixel_en_o` (`sprites.vhd:1067`). Layer 2 produces pixel_en
from its own bank mapping logic (see Layer 2 test plan).

### 2. RGB-based transparency (inside compositor, post-palette)

For ULA, Tilemap in **text mode**, and Layer 2, a second
transparency check compares the **upper 8 bits** of the 9-bit palette
output RAM word against the 8-bit NR 0x14 value
(`nr_14_global_transparent_rgb`, default `0xE3`):

| Layer | VHDL line | Formula |
|-------|-----------|---------|
| ULA (mix) | 7100 | `(ula_rgb_2(8 downto 1) = transparent_rgb_2) OR ula_clipped_2` |
| ULA (final) | 7103 | `ula_mix_transparent OR NOT ula_en_2` |
| Tilemap | 7109 | `(NOT tm_pixel_en_2) OR (tm_pixel_textmode_2 AND (tm_rgb_2(8 downto 1) = transparent_rgb_2)) OR (NOT tm_en_2)` |
| Sprite | 7118 | `NOT sprite_pixel_en_2` (no RGB compare — the index compare already ran upstream) |
| Layer 2 | 7121 | `(layer2_rgb_2(8 downto 1) = transparent_rgb_2) OR (NOT layer2_pixel_en_2)` |

Bit 0 of `*_rgb_2` (the synthesised LSB from the palette 9-bit
extension) is **not** compared. Tests must therefore distinguish two
cases that the prior alpha-based tests cannot:

- **Case A.** Palette output upper 8 bits equal NR 0x14 → **transparent**
  regardless of how the test runner synthesises "alpha".
- **Case B.** Palette output upper 8 bits differ from NR 0x14 → **opaque**
  even if the pixel was produced at a palette entry whose corresponding
  ARGB would have alpha=0 on the host platform.

### ARGB alpha plays no role

The ARGB32 surface output used by the JNEXT renderer is a convenience
of the host graphics stack. The VHDL compositor operates on 9-bit RGB
(R3G3B3 plus a synthetic LSB). Any test that asserts behaviour by
manipulating the alpha channel of a source buffer is asserting
emulator-internal convention, **not** VHDL semantics, and must be
replaced.

## Pipeline Architecture

### Layer sources entering Stage 2

| Source | Pixel signal | Palette RAM | Has RGB-compare transp? | Has index-compare transp? |
|--------|--------------|-------------|-------------------------|---------------------------|
| ULA    | `ula_pixel_1`    | ULA/TM shared | Yes (vs NR 0x14) | No |
| Tilemap| `tm_pixel_1`     | ULA/TM shared | Yes in text mode (vs NR 0x14) | Yes (vs NR 0x4C, in tilemap.vhd) |
| Layer 2| `layer2_pixel_1` | L2/Sprite shared | Yes (vs NR 0x14) | Yes (pixel_en from layer2.vhd) |
| Sprite | `sprite_pixel_1` | L2/Sprite shared | No | Yes (vs NR 0x4B, in sprites.vhd) |
| LoRes  | (replaces ULA)   | ULA/TM shared | Via ULA path | No |

### ULA/Tilemap merge — `ula_final_rgb`

Two NR 0x68 configuration bits control the ULA↔Tilemap merge before
the result enters the SLU selector:

- `ula_stencil_mode_2` (NR 0x68 bit 0)
- `ula_blend_mode_2` (NR 0x68 bits 6:5)

From `zxnext.vhd:7125–7137` the stencil path is:

```
if stencil_mode AND ula_en AND tm_en:
    ula_final_rgb  = stencil_rgb          -- (ula_rgb AND tm_rgb)
    ula_final_transparent = stencil_transparent
else:
    ula_final_rgb  = ulatm_rgb
    ula_final_transparent = ulatm_transparent
```

where (line 7116):

```
ulatm_rgb = tm_rgb   when (NOT tm_transparent) AND (NOT tm_pixel_below_2 OR ula_transparent)
          = ula_rgb  otherwise
ulatm_transparent = ula_transparent AND tm_transparent
```

### `mix_rgb` / `mix_top` / `mix_bot` selection

From `zxnext.vhd:7139–7178`, `ula_blend_mode_2` picks what feeds the
SLU mixer's U position and what floats as `mix_top`/`mix_bot`:

| blend | `mix_rgb`      | `mix_top` (above S) | `mix_bot` (below S) |
|-------|----------------|---------------------|---------------------|
| 00    | `ula_mix_rgb`  | `tm_rgb` gated by `tm_pixel_below_2=0` | `tm_rgb` gated by `tm_pixel_below_2=1` |
| 01    | `"0" & transp` | `ula_rgb` if `tm_pixel_below_2=1`; `tm_rgb` otherwise | `tm_rgb` if `tm_pixel_below_2=1`; `ula_rgb` otherwise |
| 10    | `ula_final_rgb`| always transparent  | always transparent |
| 11    | `tm_rgb`       | `ula_rgb` gated by `tm_pixel_below_2=1` | `ula_rgb` gated by `tm_pixel_below_2=0` |

Note: modes 01/11 are the *inversions* — TM replaces ULA in the U
slot, and ULA appears as a top/bot insertion — the prior plan got
these the wrong way around in table UTB-05/UTB-06.

### Border exception (modes 011 / 100 / 101)

Shared clause at lines 7256, 7266, 7278:

```
ula_final_transparent = '0' AND NOT (ula_border_2 = '1' AND
                                     tm_transparent = '1' AND
                                     sprite_transparent = '0')
```

That is: ULA is treated as non-transparent **unless** the current
pixel is in the border region, the tilemap contributes no pixel, and
an opaque sprite is present. In that one case ULA is suppressed so the
sprite may show through. This prevents the border colour from hiding
sprites in priority orderings where ULA sits above S.

### Layer 2 priority promotion bit

From `zxnext.vhd:7123`:

```
layer2_priority = layer2_priority_2   when layer2_transparent = '0'
                = '0'                 otherwise
```

and the case blocks at 7220, 7242, 7264, 7276, 7300, 7342. The L2
priority bit is sampled from palette entry bit 15 (see Layer 2 test
plan). It promotes L2 to the topmost position in modes **000, 010,
100, 101, 110, 111**. It has no effect in 001 or 011 (where L2 is
already at the top of the stack). In blend modes 110/111 it
**overrides the blend** and shows the blend-combined RGB as the top
pixel (lines 7300–7301, 7342–7343).

### Fallback colour

From `zxnext.vhd:7214` the 9-bit fallback RGB is built as:

```
rgb_out_2 <= fallback_rgb_2 & (fallback_rgb_2(1) or fallback_rgb_2(0))
```

i.e. the NR 0x4A 8-bit value is concatenated with a synthetic LSB
formed from `OR` of the two low bits of blue. Default `0xE3`
(`zxnext.vhd:` reset clause for `nr_4a_fallback_rgb`). The default is
only visible when **all** layer branches in the selected priority case
failed to assign `rgb_out_2`. Note: the fallback is also used inside
ULA background substitution (`zxnext.vhd:6987–6991`, different
mechanism).

## Retractions from Prior Plan

Rows removed and reasons. These must be replaced by the corresponding
new rows in the Test Case Catalog below.

| Old row | Problem | Replacement |
|---------|---------|-------------|
| TR-01..TR-14 (alpha-driven) | Used ARGB alpha as transparency discriminator; does not exercise RGB-vs-NR 0x14 comparison (line 7100/7109/7121). | New TR-1x and TRI-2x series splitting the two transparency mechanisms. |
| FB-03 (`0x4A & bit0=1 -> 0x095`) | Arithmetic wrong: `fallback(1) OR fallback(0)` of `0x4A = 0100 1010` yields bit 1=1, so LSB=1; correct 9-bit is `0x4A<<1 \| 1 = 0x095`. The number is right but derivation was opaque. | FB-3x row showing the bit-level derivation. |
| PRI-xx (alpha opaque everywhere) | Couldn't distinguish "layer pixel matching NR 0x14" from "layer pixel missing". | PRI-1x rewritten with explicit NR 0x14 values. |
| L2P-04 (L2 priority wins vs ULA in mode 100 USL) | Correct direction, but prior test asserted it with ULA alpha=0xFF and L2 alpha=0xFF; same in mode 100 ULA already wins over L2 without the priority bit, so the test did not actually exercise promotion. | L2P-2x rewritten with a sprite opaque above ULA so the promotion path is actually taken (L2 bit makes L2 beat S). |
| BL-09 ("ULA transparent → no subtraction") | Tautological — mode 111 subtraction is gated on `mix_rgb_transparent`, so if ULA (or the chosen blend source depending on `ula_blend_mode`) is transparent the subtraction path is skipped **but L2 still contributes unchanged only if another branch chose L2**. The old row said "no subtraction applied" which is ambiguous. | BL-4x rewritten against line 7314. |
| UTB-05 / UTB-06 (mode 01 with `below`) | Had `mix_top`/`mix_bot` assignments reversed — mode 01 mix_rgb is forced transparent (line 7152 in original, actually 7149–7155), and `ula_rgb`/`tm_rgb` flip on `tm_pixel_below_2`. Old table had below=0 and below=1 rows swapped. | UTB-3x and UTB-4x corrected against lines 7149–7178 (plus the `others =>` branch at 7163–7177). |
| "LINE-01..04" (per-line capture) | Tautological: the old rows said "change mid-line → old value until next line" without ever defining what happens if the change falls **exactly** at the horizontal blanking boundary. | LINE-1x with explicit pixel-column preconditions. |
| SOB-01/02 (sprite-over-border) | Tests were asserting at the **compositor** level what is actually a **sprite engine** decision (`sprites.vhd:1067`, which ANDs `over_border_s` into `pixel_en_o`). This plan removes them and delegates the semantics to the Sprites test plan, keeping only the compositor-side integration row SOB-1x. | See SOB-1x. |
| Any "return value matches emulator output for reset state" row | Tautological comparison against C++. | Removed. Reset defaults are cited against VHDL reset clauses and verified positively via the behavioural tests, not by reading the state back. |

## Test Case Catalog

Legend for every row: ID — Title — Preconditions — Stimulus — Expected
— VHDL citation. Expected values are derived from VHDL line(s); where
derivation is non-obvious, the arithmetic is shown inline.

### Group TR — RGB-based transparency comparison (compositor layer)

| ID | Title | Preconditions | Stimulus | Expected | VHDL |
|----|-------|---------------|----------|----------|------|
| TR-10 | ULA pixel with palette output ≠ NR 0x14 is opaque | NR 0x14=0xE3, NR 0x15[4:2]=000, L2/S/TM transparent | ULA pixel → palette entry RGB[8:1]=0x10 | `rgb_out_2 = ula_rgb_2` | 7100, 7104, 7226 |
| TR-11 | ULA pixel with palette output = NR 0x14 is transparent; fallback wins | NR 0x14=0xE3, all layers transparent otherwise | ULA pixel → palette entry RGB[8:1]=0xE3 | `rgb_out_2 = fallback_rgb_2 & extLSB` | 7100, 7214 |
| TR-12 | ULA palette entry whose LSB differs from NR 0x14 LSB is still transparent | NR 0x14=0xE3 | ULA palette entry 9-bit value `"11100011" & "0"` and `"11100011" & "1"` | both transparent | 7100 (only 8:1 compared) |
| TR-13 | `ula_clipped_2=1` forces ULA transparent regardless of RGB | NR 0x14=0x00, ULA pixel RGB=0xFF | set `ula_clipped_2=1` | ULA transparent | 7100 |
| TR-14 | `ula_en_2=0` forces ULA transparent even if mix_transparent=0 | — | Disable ULA (NR 0x68 bit 7=1) | `ula_transparent=1`, ULA does not win | 7103 |
| TR-15 | Compositor is resolution-agnostic at the ULA input boundary (hi-res / hi-colour / ULANext) | mode 000, L2/S/TM transparent, NR 0x14=0xE3 | Drive `ula_rgb_2`=0x1AA from the ULA path regardless of whether the ULA is in standard, hi-res, hi-colour or ULANext mode | `rgb_out_2 = 0x1AA` — stage 2 only consumes the post-palette 9-bit word; any hi-res/hi-colour semantics are resolved upstream of `ula_rgb_2` | 7100, 7104, 7226 |
| TR-16 | NR 0x14 = 0x00 with ULA palette output `RGB[8:1]=0x00` → ULA transparent (match succeeds) | NR 0x14=0x00, mode 000, L2/S/TM transparent, NR 0x4A=0x10 | ULA palette entry 9-bit = `"00000000" & "0"` | ULA transparent → fallback wins; `rgb_out_2 = 0x10<<1 \| 0 = 0x020` (bit1=0, bit0=0 → synthetic LSB=0) | 7100, 7214 |
| TR-17 | `ula_border_2` is ignored by stage-2 mix in modes 000/001/010 (only ULA's `ula_final_transparent` feeds the SLU selector) | mode 000, U opaque, `ula_border_2=1`, `ula_border_2=0` | Toggle `ula_border_2` with ULA identically opaque in both cases; L2/S/TM transparent | `rgb_out_2` identical for both — stage 2 branches at 7218–7248 reference `ula_final_transparent` only; the border exception clause is attached to `ula_final_transparent` exclusively at lines 7256/7266/7278 (modes 011/100/101), not at 7220/7232/7244 | 7218–7248, 7256, 7266, 7278 |
| TR-42 | NR 0x15[0] `nr_15_sprite_en = 0` forces every sprite-origin pixel transparent at the compositor output | mode 000, S palette RGB=0x1CC (opaque), L2/U transparent, NR 0x4A=0xE3 | Write NR 0x15 bit 0 = 0 while keeping a sprite that would otherwise produce `sprite_pixel_en=1` | `sprite_pixel_en_1 = sprite_pixel_en_1a AND sprite_en_1 = 0` → `sprite_pixel_en_2=0` → `sprite_transparent=1` at compositor → fallback wins (`rgb_out_2 = 0x1C7`), regardless of the sprite engine's internal pixel_en | 6934 (AND with `sprite_en_1`), 6819 (latch from NR 0x15[0]), 7118, 7214 |
| TR-20 | Tilemap text-mode RGB compare | NR 0x14=0xE3, tm_pixel_en=1, tm_textmode=1, **opaque ULA (RGB != NR 0x14), tm_below=0, NR 0x4A=0x10** | TM palette entry RGB[8:1]=0xE3 | tm_transparent=1, so the ULA shows through even though tm_below=0 would otherwise let the tile cover it (7116). **REWRITTEN 2026-09-24 (GH #201):** the row as implemented could not fail — its expected value was `vhdl_fallback_argb(0xE3)`, bit-identical to its own TM stimulus, and it never set `tm_pixel_textmode_`, so the clause it names was never entered. The preconditions above are now set by the row itself and the oracle is a value neither layer nor the fallback can supply by accident. | 7109, 7116 |
| TR-21 | Tilemap non-text (attribute) ignores RGB compare | NR 0x14=0xE3, tm_pixel_en=1, tm_textmode=0 (set explicitly since GH #201) | TM palette entry RGB[8:1]=0xE3 | tm_transparent=0 (opaque). TR-20's negative twin — same TM pixel, textmode flag clear — and only meaningful opposite a working TR-20. | 7109 (middle clause gated on textmode) |
| TR-22 | Tilemap `pixel_en=0` transparent regardless of mode | — | tm_pixel_en=0, textmode=0, RGB=0x10 | tm_transparent=1 | 7109 |
| TR-23 | `tm_en_2=0` forces TM transparent | — | Disable TM (NR 0x6B bit 7=0) | tm_transparent=1 | 7109 |
| TR-18 | PLOTIT colour: ULA colour 9-bit 0x005 is transparent for NR 0x14 = 0x02 | mode 000, L2/S/TM transparent, NR 0x4A distinct | ULA palette-producible colour `"00000010" & "1"` (blue 101) | ULA transparent; fallback wins | 7100, 7214 |
| TR-19 | NR 0x14 compares only colour bits 8:1 (ULA), exhaustive | mode 000, others transparent | all 256 NR 0x14 values v x 9th bit b: colour (v<<1)\|b, and ((v^(1<<k))<<1)\|b for each k=0..7 | 512 matching colours transparent (fallback); the 4096 with one compared bit k=0..7 flipped opaque (the ULA colour) | 7100 |
| TR-26 | Text-mode TM colour 9-bit 0x005 is transparent for NR 0x14 = 0x02 | opaque ULA, tm_below=0, text mode | TM colour `"00000010" & "1"` | tm_transparent=1; the ULA shows | 7109, 7116 |
| TR-27 | NR 0x14 compares only colour bits 8:1 (text-mode TM), exhaustive | opaque ULA colour v^0x81 (never transparent, never equal to the tile), tm_below=0 | TR-19 sweep on the TM colour | 512 matching transparent (ULA shows); 4096 with one bit flipped opaque (TM shows) | 7109 |
| TRB-01 | PLOTIT-lite state end to end: ULA paper and text-mode tile both colour 0x02 under NR 0x14 = 0x02 | NR 0x15=0x10, NR 0x6B=0x88, NR 0x4A distinct, Layer 2 white, via NR/port writes and a real frame | run one frame | display pixel = Layer 2 white | 7100, 7109, 7121 |
| TR-31 | Layer 2 `pixel_en=0` transparent | — | l2_pixel_en=0 | layer2_transparent=1 | 7121 |
| TR-32 | Layer 2 opaque pixel with non-zero `layer2_priority_2` propagates | l2 not transparent | palette bit 15 set | `layer2_priority=1` | 7123 |
| TR-33 | Layer 2 priority forced to 0 when layer is transparent | palette bit 15 set, l2_pixel_en=0 | — | `layer2_priority=0` (even though bit 15=1) | 7123 |
| TR-34 | NR 0x14 compares exactly colour bits 8:1 (Layer 2), exhaustive | mode 000, others transparent, NR 0x4A / fallback a word no palette produces | TR-19 sweep on the Layer 2 colour | 512 matching colours transparent (fallback); 4096 with one bit flipped opaque (the L2 colour) | 7121 |
| TR-40 | Sprite `pixel_en=0` transparent | — | sprite_pixel_en_2=0 | sprite_transparent=1 | 7118 |
| TR-41 | Sprite `pixel_en=1` opaque regardless of NR 0x14 | NR 0x14=any | sprite_pixel_en_2=1, sprite_rgb_2=0x1C6 | sprite_transparent=0 | 7118 (no RGB compare) |
| TR-50 | **Deferral** (Task 45): a mid-frame NR 0x14 write does not retroactively affect a row whose per-line snapshot already ran | Row 13's `transparent_rgb_per_line_` snapshot captured with NR 0x14=0xE3 (reset default); mode 000, opaque ULA pixel RGB=0xAA, all other layers transparent | Write NR 0x14 ← 0xAA (now matches the ULA pixel's RGB) but do **not** re-snapshot row 13; composite row 13 directly via `composite_scanline` (bypasses `composite_one()`'s auto-sync — see the deferral-methodology note in Group PSCAN) | Row still shows the OLD snapshot (0xE3 ≠ 0xAA) — ULA pixel stays opaque and wins | 1137, 5226, 6822, 6912–6913, 7078, 7100 |
| TR-51 | **Deferral** (Task 45): the SAME row takes the new NR 0x14 value only once its snapshot is refreshed | Continuation of TR-50 (same `Renderer`, same row) | Re-snapshot row 13 (mirrors the next `on_scanline()` capture), composite the SAME row again | ULA RGB (0xAA) now matches the refreshed NR 0x14 snapshot → ULA transparent → the NR 0x4A fallback colour wins | 1137, 5226, 6822, 6912–6913, 7078, 7100 |
| TR-52 | **Skip-write recovery** (Task 46): `Layer2::render_scanline` used a SEPARATE live member (`PaletteManager::global_transparency()`) instead of the per-line snapshot `composite_scanline` uses, so a mid-frame NR 0x14 write could make it wrongly skip-write (destroy) an opaque pixel one row too early — unlike TR-50/51 this drives the REAL `Layer2::render_scanline` via `Renderer::render_row` (not a hand-set `layer2_line_`), because the bug is one pipeline stage before `composite_scanline` | Row 32's `transparent_rgb_per_line_` snapshot captured with NR 0x14=0xE3 (reset default); a real `Layer2` (bank 8, palette index 0x01 = RGB 0xAA) painted via `render_row`; `set_layer_mask(LAYER_LAYER2)` isolates L2 (host-side test knob, not machine state) | `write_nr14(0xAA)` (mirrors the emulator.cpp handler: sets BOTH `PaletteManager::global_transparency()` and `Renderer::transparent_rgb_` — now matches the pixel's RGB) but do **not** re-snapshot row 32; call `render_row` for row 32 | Pixel SURVIVES using the pre-write deferred value (0xE3 ≠ 0xAA → opaque) — before Task 46, the stale live 0xAA would make Layer2 skip-write it, and `composite_scanline`'s own NR 0x14 check cannot recover a pixel that was never written (`is_transparent(l2_px)` is already true) | 7121, 1137, 5226, 6822, 6912–6913, 7078 |
| TR-53 | **Deferral round-trip** (Task 46): the SAME row's Layer 2 output takes the new NR 0x14 value only once its snapshot is refreshed | Continuation of TR-52 (same `Renderer`, same `Layer2`, same row) | Re-snapshot row 32 (mirrors the next `on_scanline()` capture), call `render_row` for row 32 again | Layer 2 RGB (0xAA) now matches the refreshed NR 0x14 snapshot → Layer2 correctly skip-writes the now-transparent pixel → the NR 0x4A fallback colour wins | 7121, 1137, 5226, 6822, 6912–6913, 7078 |

### Group L2EQ — enforced dead-clause equivalence proof (Task 46)

Not a VHDL-derived pixel-math row like the rest of this plan: an exhaustive
property check over the two RGB-expansion functions
(`PaletteManager::layer2_rgb8`/`layer2_colour`, `Renderer::rrrgggbb_to_argb`)
that makes `composite_scanline`'s redundant `l2_transp` RGB-match clause
(`renderer.cpp`, `(l2_px & 0xFFFFFF) == nr14_rgb`) provably unreachable once
Layer2 and the compositor read the same `transparent_rgb` snapshot (proved
by TR-52/53 above). Committed as an enforced regression guard, not left as
a one-off review calculation, per independent-review requirement — see the
2026-07-13 changelog entry above for the full story, including a bug this
row's own first draft caught in itself (an over-claimed biconditional; the
converse direction is genuinely false at `r3=g3=0, b3=1, X=0x00` because
Layer2's own gate treats that as transparent regardless, so the compositor
never gets a chance to check it — see the row's own Expected column).

| ID | Title | Preconditions | Stimulus | Expected | VHDL |
|----|-------|---------------|----------|----------|------|
| L2EQ-01 | Whenever Layer2's own transparency gate judges a pixel OPAQUE (writes it), the compositor's redundant RGB-match clause can never independently re-flag it transparent | For all 512 RGB333 palette entries (r3,g3,b3), written via two real `PaletteManager::write_9bit` calls | For all 256 NR 0x14 register values X, compare `layer2_rgb8(entry) != X` (Layer2's own gate says opaque) against `layer2_colour(entry) != rrrgggbb_to_argb(X)` (compositor's redundant full-precision check) | The implication holds in all 131072 cases (0 violations) — R/G use the identical injective expansion on both sides; B's two candidate 8-bit expansion sets `{0,36,73,109,146,182,219,255}` (3-bit) and `{0,85,170,255}` (2-bit) intersect only at the endpoints, which are exactly the b3 values already covered by the RGB8 comparison | 7121 |

### Group TRI — Index-based transparency (integration rows only)

These rows verify that the compositor uses the layer-engine-produced
`pixel_en` signal correctly. They do not test the index comparators
themselves (those live in the Sprites / Tilemap / Layer 2 plans).

| ID | Title | Preconditions | Stimulus | Expected | VHDL |
|----|-------|---------------|----------|----------|------|
| TRI-10 | Sprite index matching NR 0x4B produces pixel_en=0 → compositor ignores | NR 0x4B=0xE3 | sprite index=0xE3, non-zero palette RGB | sprite_transparent=1 | `sprites.vhd:1067`; `zxnext.vhd:7118` |
| TRI-11 | Sprite index ≠ NR 0x4B and inside active area → pixel_en=1 | NR 0x4B=0xE3 | sprite index=0x42, inside display area | sprite_transparent=0 | `sprites.vhd:1067`; 7118 |
| TRI-20 | Tilemap nibble matching NR 0x4C → pixel_en=0 | NR 0x4C=0xF | TM index nibble=0xF | tm_transparent=1 | `zxnext.vhd:4395`; 7109 |

### Group FB — Fallback colour (NR 0x4A)

| ID | Title | Preconditions | Stimulus | Expected | VHDL |
|----|-------|---------------|----------|----------|------|
| FB-10 | Fallback appears when all layers transparent (mode 000) | layer_priorities_2=000, S/L/U all transparent | NR 0x4A=0xE3 | `rgb_out_2 = "1110_0011" & "1"` = `0x1C7` | 7214 (fallback bit0 = `0x1`\|`0x1`=1) |
| FB-11 | Fallback=0x00 | all transparent | NR 0x4A=0x00 | `rgb_out_2 = 0x000` (bit0 = 0\|0 = 0) | 7214 |
| FB-12 | Fallback=0x4A = `0100_1010` | all transparent | — | `rgb_out_2 = 0x4A<<1 \| (1 \| 0) = 0x095` | 7214 |
| FB-13 | Fallback=0x01 = `0000_0001` | all transparent | — | `rgb_out_2 = 0x002 \| 1 = 0x003` | 7214 |
| FB-14 | Fallback=0x02 = `0000_0010` | all transparent | — | `rgb_out_2 = 0x004 \| 1 = 0x005` | 7214 (bit1 set) |
| FB-15 | Fallback not used when any layer opaque | S opaque, L/U transparent, mode 000 | NR 0x4A=0xE3 | `rgb_out_2 = sprite_rgb` not fallback | 7222 |
| FB-16 | Reset default is 0xE3 | power-on | read NR 0x4A | `0xE3` | `nr_4a_fallback_rgb` reset clause |
| FB-17 | All 8 priority modes converge on fallback when every layer transparent | for each of 000..111 | NR 0x4A=0x42 = `0100_0010` | `rgb_out_2 = 0x084 \| 1 = 0x085` for every mode | 7214 (default assignment before case) |
| FB9-01 | NR 0x4A is a 9-bit colour end to end: blue LSB = B1 or B0, display and border | ULA off (NR 0x68 b7), `render_row` | every NR 0x4A value 0..255 | fallback word = `{R3,G3,B3}` with `B3 = B1 B0 (B1\|B0)` expanded `x<<5\|x<<2\|x>>1` (blue 01 -> 0x6D, 10 -> 0xB6) | 7214 |
| FB9-02 | The ULAnext `select_bgnd` substitution takes the same 9-bit colour | ULAnext on, format 0x00, paper pixel | every NR 0x4A value but the NR 0x14 key | same word as FB9-01 | 6990 |

### Group PRI — Layer priority modes 000..101

All rows use distinct, non-NR 0x14 RGB values for each layer so winners
are identifiable by colour: `ula_rgb=0x1AA`, `layer2_rgb=0x1BB`,
`sprite_rgb=0x1CC`, NR 0x14=0xE3, fallback 0xE3. `tm_pixel_below_2=0`
unless stated, TM transparent unless stated, `ula_blend_mode_2=00`,
stencil off.

| ID | Title | Layer opacity | Mode | Expected winner | VHDL line |
|----|-------|---------------|------|-----------------|-----------|
| PRI-010-SLU-3 | Mode 000, all three opaque | S=✓ L=✓ U=✓ | 000 | Sprite | zxnext.vhd:7222 |
| PRI-010-SLU-LU | Mode 000, only L+U | S=✗ L=✓ U=✓ | 000 | Layer 2 | zxnext.vhd:7224 |
| PRI-010-SLU-U | Mode 000, only U | S=✗ L=✗ U=✓ | 000 | ULA | zxnext.vhd:7226 |
| PRI-010-SLU-0 | Mode 000, none | — | 000 | fallback | zxnext.vhd:7214 |
| PRI-011-LSU-3 | Mode 001, all three | S=✓ L=✓ U=✓ | 001 | Layer 2 | zxnext.vhd:7232 |
| PRI-011-LSU-SU | Mode 001, S+U only | S=✓ L=✗ U=✓ | 001 | Sprite | zxnext.vhd:7234 |
| PRI-011-LSU-U | Mode 001, U only | S=✗ L=✗ U=✓ | 001 | ULA | zxnext.vhd:7236 |
| PRI-010-SUL-3 | Mode 010, all three | S=✓ L=✓ U=✓ | 010 | Sprite | zxnext.vhd:7244 |
| PRI-010-SUL-UL | Mode 010, U+L | S=✗ L=✓ U=✓ | 010 | ULA | zxnext.vhd:7246 |
| PRI-010-SUL-L | Mode 010, L only | S=✗ L=✓ U=✗ | 010 | Layer 2 | zxnext.vhd:7248 |
| PRI-011-LUS-3 | Mode 011, all three | S=✓ L=✓ U=✓ | 011 | Layer 2 | zxnext.vhd:7254 |
| PRI-011-LUS-US | Mode 011, U(non-border)+S | S=✓ L=✗ U=✓, `ula_border_2=0` | 011 | ULA | zxnext.vhd:7256 |
| PRI-011-LUS-S | Mode 011, S only | S=✓ L=✗ U=✗ | 011 | Sprite | zxnext.vhd:7258 |
| PRI-011-LUS-border | Mode 011, U(border) + S + TM transp | `ula_border_2=1`, `tm_transparent=1`, S=✓, U=✓, L=✗ | 011 | Sprite (border exception) | zxnext.vhd:7256 |
| PRI-100-USL-3 | Mode 100, all three | S=✓ L=✓ U=✓ | 100 | ULA | zxnext.vhd:7266 |
| PRI-100-USL-border | Mode 100, U(border) + S, TM transp, L=✗ | 100 conditions | 100 | Sprite | zxnext.vhd:7266 |
| PRI-100-USL-L | Mode 100, L only | S=✗ L=✓ U=✗ | 100 | Layer 2 | zxnext.vhd:7270 |
| PRI-101-ULS-3 | Mode 101, all three | S=✓ L=✓ U=✓ | 101 | ULA | zxnext.vhd:7278 |
| PRI-101-ULS-border | Mode 101, U(border)+L+S, TM transp | conditions | 101 | Layer 2 | zxnext.vhd:7278,7280 |
| PRI-101-ULS-S | Mode 101, S only | S=✓ L=✗ U=✗ | 101 | Sprite | zxnext.vhd:7282 |

### Group PRI-BOUND — Boundary and default branch

| ID | Title | Stimulus | Expected | VHDL |
|----|-------|----------|----------|------|
| PRI-B-0 | In every mode 000..101 with all three transparent, fallback wins | 8 sub-rows | `rgb_out_2 = fallback_rgb_2 & extLSB` | 7214 default assignment before case branches |
| PRI-B-1 | Mode 000 with NR 0x14 = sprite_rgb[8:1] must not transparent-trigger sprite (sprite has no RGB compare) | Set sprite_rgb RGB[8:1]=NR 0x14 | sprite wins (opaque) | 7118 |
| PRI-B-2 | Mode 001: even if sprite opaque, L2 opaque beats it | S=✓ L=✓ U=✗ | Layer 2 wins | 7232 (L2 branch first) |

### Group L2P — Layer 2 priority bit promotion

All rows use `layer2_priority_2=1` sampled from palette bit 15 of a
non-transparent L2 pixel. `ula_blend_mode_2=00` unless stated.

| ID | Title | Mode | Opaque layers | Expected | VHDL |
|----|-------|------|---------------|----------|------|
| L2P-10 | Promotion in mode 000 over sprite | 000 | S=✓ L=✓ U=✗ | Layer 2 | 7220 |
| L2P-11 | Promotion in mode 010 over sprite | 010 | S=✓ L=✓ U=✗ | Layer 2 | 7242 |
| L2P-12 | Promotion in mode 100 over sprite (L2 above U) | 100 | S=✓ L=✓ U=✓ | Layer 2 | 7264 |
| L2P-13 | Promotion in mode 101 over sprite (L2 above U) | 101 | S=✓ L=✓ U=✓ | Layer 2 | 7276 |
| L2P-14 | No-op in mode 001 (L2 already top) | 001 | L=✓ | Layer 2 (L2 wins anyway) | 7232 |
| L2P-15 | No-op in mode 011 (L2 already top) | 011 | L=✓ | Layer 2 | 7254 |
| L2P-16 | `layer2_transparent=1` suppresses promotion | 000, L=✗, S=✓ | Sprite (not L2) | Sprite | 7123, 7222 |
| L2P-17 | Promotion in mode 110 (blend): L2 promoted shows blend output | 110, L=✓ S=✓ U=✓ | `layer2_priority=1` | blend RGB (clamped) | 7300 |
| L2P-18 | Promotion in mode 111 (blend): L2 promoted shows blend output | 111, L=✓ S=✓ U=✓ | `layer2_priority=1` | blend−5 RGB (clamped) | 7342 |
| L2P-19 | Native 640 mode + L2 priority bit set: both even and odd pixel columns observe priority promotion | 000 / native 640 | S=✓ L=✓ U=✗ | `layer2_priority_[x]` true for both even and odd `x`; compositor promotes L2 over sprite at every column (skip — see G93) | 7039-7050 |

### Group PFF — port_ff_reg NR-side fan-out (NR 0x69 / NR 0x22 / NR 0xC4)

Re-homed 2026-04-27 from the gap audit (G108). VHDL `zxnext.vhd:3617-3622`
fans three NextREG writes into the `port_ff_reg` storage that drives
Timex screen-mode + ULA-int gating. jnext `src/core/emulator.cpp:888-890`
forwards only NR 0x69 bit 7; bits 5:0 are dropped, NR 0x22 b2 has no
side-effect, NR 0xC4 b0 handler at `:983` carries an incorrect comment.
VHDL priority: a port-FF write wins over the NR-side mirror.

| ID            | Title                                                                            | Stimulus                                                                                | Expected                                                                                  | VHDL                  |
|---------------|----------------------------------------------------------------------------------|-----------------------------------------------------------------------------------------|-------------------------------------------------------------------------------------------|-----------------------|
| PFF-G108-01   | NR 0x69 bits 5:0 fan into `port_ff_reg(5:0)`                                     | reset; write NR 0x69 ← 0x3F; sample `port_ff_reg` low six bits                          | low six bits = 0x3F (skip — see G108)                                                     | zxnext.vhd:3617-3618  |
| PFF-G108-02   | NR 0x22 b2 fans into `port_ff_reg(6)`                                            | reset; write NR 0x22 ← 0x04 (bit 2 = 1); sample `port_ff_reg(6)`                        | bit 6 = 1 (skip — see G108)                                                               | zxnext.vhd:3619-3620  |
| PFF-G108-03   | NR 0xC4 b0 fans into `port_ff_reg(6)` as `not nr_wr_dat(0)` (inverted polarity)  | reset; write NR 0xC4 ← 0x00 (bit 0 = 0); sample `port_ff_reg(6)`                        | bit 6 = 1 (inversion); subsequent NR 0xC4 ← 0x01 sets bit 6 = 0 (skip — see G108)         | zxnext.vhd:3621-3622  |

### Group BL — Blend modes 110 and 111

Blend formulas (per channel, 3 bits at a time, `rgb(8:6)=R`,
`rgb(5:3)=G`, `rgb(2:0)=B`). Mode 110 computes `L2+U` clamped at 7
(`zxnext.vhd:7288–7298`). Mode 111 computes `L2+U−5` with the
asymmetric clamping from `zxnext.vhd:7316–7338`: if the 4-bit sum
`≤4` the result is 0; if the sum's top two bits equal `"11"` (≥12)
the result is 7; otherwise the result is `sum+0xB` mod 16 (i.e. −5).
The subtraction branch is only entered if `mix_rgb_transparent = '0'`
(line 7314).

| ID | Title | Mode | L2 channel | U (`mix_rgb`) channel | Expected | VHDL |
|----|-------|------|------------|-----------------------|----------|------|
| BL-10 | Add no clamp | 110 | R=3 G=2 B=1 | R=3 G=2 B=1 | R=6 G=4 B=2 | 7201–7210, 7286 |
| BL-11 | Add clamp hi | 110 | R=5 G=6 B=7 | R=5 G=6 B=7 | R=7 G=7 B=7 | 7288–7298 |
| BL-12 | Add 0+0 | 110 | 0 | 0 | 0 | 7201 |
| BL-13 | Add, `mix_top` opaque beats blend | 110 | L=✓ | U=✓ | mix_top_rgb (not the blend) | 7302 |
| BL-14 | Add, sprite between mix_top and mix_bot | 110 | L=✓ U=✗, S=✓ | mix_top transp | sprite | 7304 |
| BL-15 | Add, mix_bot wins after sprite transp | 110 | L=✓ | U=✓ as mix_bot | mix_bot_rgb | 7306 |
| BL-16 | Add, final fallback to blend | 110 | L=✓ S=✗ U=✗ (all mix_top/bot transp, L2 only opaque) | — | blend RGB | 7308 |
| BL-20 | Sub, ≤4 clamps to 0 | 111 | R=2 G=2 B=2 | R=2 G=2 B=2 | 0/0/0 (sum 4, ≤4) | 7316 |
| BL-21 | Sub, ≥12 clamps to 7 | 111 | R=7 G=7 B=7 | R=7 G=7 B=7 | 7/7/7 (sum 14) | 7318 |
| BL-22 | Sub, middle value | 111 | R=3 G=4 B=5 | R=3 G=4 B=5 | R=1 G=3 B=5 (6−5, 8−5, 10−5) | 7321 |
| BL-23 | Sub gated by `mix_rgb_transparent` | 111 | mix_rgb transparent | — | Pass-through via sprite / mix_top / mix_bot / L2 alone (no subtraction) | 7314 |
| BL-24 | Sub, mix_top opaque wins over blend | 111 | L=✓ U=✓ mix_top=✓ | | mix_top_rgb | 7344 |
| BL-25 | Sub, sprite between | 111 | | | sprite | 7346 |
| BL-26 | Sub, mix_bot fallback | 111 | | | mix_bot_rgb | 7348 |
| BL-27 | Sub, final L2-only fallback shows blended L2 | 111 | L=✓, all others transp | blend branch | subtracted RGB of `L2+0`, i.e. each channel=`L2-5` clamped | 7350 |
| BL-28 | L2 priority bit overrides blend (mode 110) | 110 | `layer2_priority=1` | | additive RGB always wins even with opaque mix_top | 7300 |
| BL-29 | L2 priority bit overrides blend (mode 111) | 111 | `layer2_priority=1` | | subtracted RGB always wins | 7342 |
| BLC-01 | Mode 110 blue is 3 bits: sum clamps at 7 | 110 | L2 blue x, ULA blue y, x,y in 0..7; R=G=0 | blue = `min(x+y, 7)` | 7203, 7286-7298 |
| BLC-02 | Mode 111 blue is 3 bits: subtractive rule | 111 | same 64 pairs | blue = `<=4 -> 0, >=12 -> 7, else sum-5` | 7203, 7312-7352 |
| BLC-03 | Stencil AND is over all 9 bits | stencil on, tm_en | ULA (7,5,x), TM (3,6,y), x,y in 0..7 | `(7&3, 5&6, x&y)` | 7113 |

### Group UTB — ULA/Tilemap blend mode (NR 0x68 bits 6:5)

| ID | Title | `ula_blend_mode_2` | `tm_pixel_below_2` | mix_rgb | mix_top | mix_bot | VHDL |
|----|-------|--------------------|--------------------|---------|---------|---------|------|
| UTB-10 | Mode 00, TM above | 00 | 0 | `ula_mix_rgb` | `tm_rgb` (opaque when TM opaque) | transparent | 7142–7148 |
| UTB-11 | Mode 00, TM below | 00 | 1 | `ula_mix_rgb` | transparent | `tm_rgb` | 7142–7148 |
| UTB-20 | Mode 10, stencil-off combined | 10 | either | `ula_final_rgb` (= `ulatm_rgb` when not stencil) | forced transparent | forced transparent | 7149–7155 |
| UTB-30 | Mode 11, TM as U, ULA floats below | 11 | 1 | `tm_rgb` | `ula_rgb` (below=1 → bot position; `mix_top_transparent = ula_transparent OR NOT tm_pixel_below_2` = `OR 0` = `ula_transparent`) — ULA goes to **top** | `ula_rgb` to bot gated `tm_pixel_below_2=0` → transparent | 7156–7162 |
| UTB-31 | Mode 11, TM as U, ULA floats above | 11 | 0 | `tm_rgb` | transparent (gate `NOT 0 = 1`) | `ula_rgb` (gate `tm_pixel_below_2 = 0`) → ULA goes to **bot** | 7156–7162 |
| UTB-40 | Mode 01 (`others`), below=0 | 01 | 0 | transparent | `tm_rgb` | `ula_rgb` | 7163–7176 (else branch) |
| UTB-41 | Mode 01, below=1 | 01 | 1 | transparent | `ula_rgb` | `tm_rgb` | 7163–7176 (if branch) |
| UB-G26-01 | Mode-01 `mix_top`/`mix_bot` swap on `tm_pixel_below_2`, checked through the output cascade | **LIVE since GH #201** — priority 110 + NR 0x68 b6:5 = 01, opaque ULA + opaque TM + **opaque sprite**, run for below = 1 and below = 0 | below=1 → ULA reaches the output (it is in `mix_top`, which beats the sprite); below=0 → TM does. The sprite is the discriminator: `mix_top > sprite > mix_bot` (zxnext.vhd:7300-7310), so without it both orderings give the same pixel. **The earlier "confirm with the FPGA team" framing is withdrawn** — the VHDL is the oracle. Not re-homed onto `UTB-40/41`: those composite at priority 000 and never reach the blend mux at all. `BL-31`/`BL-32` do reach it and are sound, but have no sprite, so they pin which slot wins and not where the slots sit in the cascade. | zxnext.vhd:7163-7177, 7300-7310 |
| UB-G26-02 | L2 priority bit in modes 110/111 *over* opaque `mix_top` matches FPGA-team intent | mode 110, L=✓ S=✓ U=✓ mix_top=opaque, L2 priority bit set | additive RGB wins over `mix_top_rgb` (per VHDL 7300/7342 first-`if`); FPGA-team confirms not a copy-paste artefact | zxnext.vhd:7300, 7342 |

| ID | Title | Preconditions | Stimulus | Expected | VHDL |
|----|-------|---------------|----------|----------|------|
| UTB-50 | **Deferral** (Task 43): a mid-frame NR 0x68 bits 6:5 write does not retroactively affect a row whose per-line snapshot already ran | Row 11's `blend_mode_per_line_` snapshot captured with blend_mode="00"; layer_priority=6 (mode 110, blend path), ULA+TM both opaque, `tm_pixel_below_2=0`, no L2/sprite | Write NR 0x68 bits 6:5 ← "10" (mode 10) but do **not** re-snapshot row 11; composite row 11 directly via `composite_scanline` (bypasses `composite_one()`'s auto-sync — see the deferral-methodology note in Group PSCAN) | Row still uses mode "00" (VHDL 7142–7148): TM opaque wins the `mix_top` cascade slot | 5446, 6811, 6900–6901, 7065 |
| UTB-51 | **Deferral** (Task 43): the SAME row takes the new blend mode only once its snapshot is refreshed | Continuation of UTB-50 (same `Renderer`, same row) | Re-snapshot row 11 (mirrors the next `on_scanline()` capture), composite the SAME row again | Row now uses mode "10" (VHDL 7149–7155): `mix_top`/`mix_bot` forced transparent; with no L2 pixel the additive cascade (VHDL 7300–7310) never fires → the NR 0x4A fallback colour wins | 7149–7155, 7300–7310 |

Note on UTB-30/UTB-31: the VHDL gating in mode 11 reads as
`mix_top_transparent <= ula_transparent or not tm_pixel_below_2`, i.e.
the ULA floats to the *top* when `tm_pixel_below_2=1` (because
`not 1 = 0` leaves only `ula_transparent` as the gate). This is
contrary to naive reading; the test title is chosen to reflect the
actual VHDL.

### Group STEN — Stencil mode (NR 0x68 bit 0)

Stencil is only active when both ULA and TM are enabled
(`ula_stencil_mode_2=1 AND ula_en_2=1 AND tm_en_2=1`, line 7130).
`stencil_rgb = ula_rgb AND tm_rgb`;
`stencil_transparent = ula_transparent OR tm_transparent`
(lines 7112–7113, 7131–7132). The result replaces `ula_final_rgb`.

| ID | Title | ULA rgb | TM rgb | Expected stencil rgb | VHDL |
|----|-------|---------|--------|----------------------|------|
| STEN-10 | Bitwise AND | 9'b111_111_111 | 9'b111_000_000 | 9'b111_000_000 | 7113 |
| STEN-11 | AND with zero | 9'b111_111_111 | 9'b000_000_000 | 9'b000_000_000 (not transparent — both opaque) | 7113 |
| STEN-12 | ULA transparent → stencil transparent | transparent | any opaque | `stencil_transparent=1` | 7112 |
| STEN-13 | TM transparent → stencil transparent | any opaque | transparent | `stencil_transparent=1` | 7112 |
| STEN-14 | Both transparent → transparent | transparent | transparent | `stencil_transparent=1` | 7112 |
| STEN-15 | Stencil inactive if `tm_en=0` (even with bit set) | ULA opaque, TM disabled | — | `ula_final_rgb = ulatm_rgb` (non-stencil path) | 7130, 7133 |
| STEN-16 | Stencil inactive if `ula_en=0` | — | — | non-stencil path | 7130 |
| STEN-17 | Stencil off (bit=0), both enabled | — | — | non-stencil path | 7130 |
| STEN-22 | `ula_en=0` with an opaque ULA pixel: stencil and ULA both absent | opaque, ULA disabled | opaque, below=1 | TM pixel | 7103, 7116, 7130 |

| ID | Title | Preconditions | Stimulus | Expected | VHDL |
|----|-------|---------------|----------|----------|------|
| STEN-20 | **Deferral** (Task 43): a mid-frame NR 0x68 bit 0 write does not retroactively affect a row whose per-line snapshot already ran | Row 7's `stencil_mode_per_line_` snapshot captured with stencil_mode=off; mode 000 (SLU), `tm_enabled_=1`, `ula_enabled_per_line_[7]=1`, ULA=0xE0 and TM=0x1F (opaque, distinct, non-AND-equal RGBs) | Write NR 0x68 bit 0 ← 1 (stencil on) but do **not** re-snapshot row 7; composite row 7 directly via `composite_scanline` (bypasses `composite_one()`'s auto-sync — see the deferral-methodology note in Group PSCAN) | Row still uses the pre-write non-stencil `ulatm` merge — TM (opaque, `tm_pixel_below=0`) wins | 5445, 6810, 6897–6898, 7064 |
| STEN-21 | **Deferral** (Task 43): the SAME row takes stencil mode only once its snapshot is refreshed | Continuation of STEN-20 (same `Renderer`, same row) | Re-snapshot row 7 (mirrors the next `on_scanline()` capture), composite the SAME row again | Row now takes the stencil AND-branch: `ula_rgb AND tm_rgb` (0xE0 AND 0x1F = 0x00) | 7112–7113, 7130 |

### Group UDIS — NR 0x68 bit 7 ULA disable + end-to-end blend assertion

Re-homed 2026-04-23 from `test/ula/ula_test.cpp` §12 (S12.02/03/04) per
`doc/design/TASK-COMPOSITOR-NR68-BLEND-PLAN.md`. Groups UTB and STEN above
exercise NR 0x68 bits 6:5 and bit 0 at the pipeline-stage level (mix_top /
mix_bot / stencil routing). The three rows below cover the gaps those groups
cannot reach without a full render fixture:

1. **bit 7 ULA-enable wiring**: NR 0x68 bit 7 (`nr_68_ula_en`) must reach
   the render pipeline's ULA gate. STEN-16 already assumes this gate exists
   but the wiring itself has not been observed end-to-end.
2. **Frame-buffer visibility** of the bit-7 toggle.
3. **Blend-mode (bits 6:5) visibility** in the final frame buffer, not just
   at the stage routing level (UTB-* cover stage routing only).

Rows start as `skip()` with reason `F-UDIS-RENDER`; they un-skip when a
frame-buffer comparison harness is available (likely the same full-Emulator
fixture `ula_integration_test.cpp` uses).

| ID      | Title                                                 | Stimulus                                                                                        | Expected                                                                                                   | VHDL                         |
|---------|-------------------------------------------------------|-------------------------------------------------------------------------------------------------|------------------------------------------------------------------------------------------------------------|------------------------------|
| UDIS-01 | NR 0x68 bit 7 wired into render pipeline              | Full-Emulator, render one frame with ULA content; write NR 0x68 ← 0x00 (bit 7 = 0); render again | Frame buffer ULA contribution must differ between the two renders (bit 7 = 1 shows ULA; 0 disables it)     | `zxnext.vhd:5445`            |
| UDIS-02 | NR 0x68 bit 7 toggle visible at frame-buffer level    | Same as UDIS-01 but cycle bit 7 mid-scanline via a Copper MOVE                                  | Scanlines above the MOVE retain old ULA state; scanlines below respect the new bit-7 value                 | `zxnext.vhd:5445`, 6809      |
| UDIS-03 | NR 0x68 blend mode (bits 6:5) visible end-to-end      | Full-Emulator, render one frame with ULA+TM content in mode 00; switch to mode 10; render again | Rendered output must differ per UTB-20 semantics — `ula_final_rgb` routing change is visible frame-to-frame | `zxnext.vhd:5445`, 7142–7176 |

### Group UBLD — ULA off (NR 0x68 bit 7) and blend mode 00

Two ULA transparency signals: `ula_mix_transparent` (NR 0x14 match or
clipped, zxnext.vhd:7100) has no `ula_en_2` and feeds blend mode 00
(:7142-7144), so a ULA turned off is still the Layer 2 blend colour;
`ula_transparent` (:7103) adds `ula_en_2` and feeds everything else.
UBLD-01..15 are full-Emulator rows in `compositor_integration_test.cpp`
(group `UBLD-INT`); UBLD-20..22 are line-level rows in `compositor_test.cpp`.
Colours: Layer 2 (2,2,3), ULA paper (4,4,5), border (3,3,3). ULA off unless
stated.

| ID | Stimulus | Expected | VHDL |
|----|----------|----------|------|
| UBLD-01 | order 110, blend 00, opaque paper | L2 + paper | 7142-7144, 7286-7298 |
| UBLD-02 | order 111, same | L2 + paper - 5 | 7142-7144, 7314-7338 |
| UBLD-03 | order 110, side and top border pixel | L2 + border | 7100; zxula.vhd:415,562 |
| UBLD-04 | order 111, same | L2 + border - 5 | same |
| UBLD-05 | 110 and 111, paper = NR 0x14 colour | Layer 2 unchanged | 7100, 7314 |
| UBLD-06 | 110 and 111, NR 0x1A clip: clipped paper, and a border pixel of the row | Layer 2; border as UBLD-03/04 | 7100; zxula.vhd:562 |
| UBLD-07 | 110 and 111, LoRes on | the LoRes pixel is the blend colour | 6980-6981, 7100 |
| UBLD-08 | blend 01, ULA on then off | ULA, then Layer 2 | 7163-7176 |
| UBLD-09 | blend 10, ULA on then off | the blend, then Layer 2 | 7149-7151, 7115 |
| UBLD-10 | blend 11, ULA on then off | ULA, then Layer 2 | 7156-7162 |
| UBLD-11 | blend 00, Layer 2 off, ULA on and off | NR 0x4A fallback | 7300-7352 |
| UBLD-12 | 110, Copper sets NR 0x68 b7 mid-frame | L2 + paper on every display row | 6809, 7142-7144 |
| UBLD-13 | 111, same | L2 + paper - 5 on every display row | same |
| UBLD-14 | 110 and 111, same Copper split, blend 11 | ULA above the split, Layer 2 from it | 6809, 7103, 7159-7162 |
| UBLD-15 | orders 000..101, Layer 2 on and off | Layer 2 or fallback | 7103, 7218-7284 |
| UBLD-20 | order 000, TM below the opaque ULA pixel | TM | 7103, 7116 |
| UBLD-21 | 110, blend 10, TM below | L2 + TM | 7115-7116, 7149-7151 |
| UBLD-22 | 110 and 111, blend 00, Layer 2 priority bit, TM opaque | L2 mixed with the ULA | 7300, 7342 |

### Group SOB — Sprite over border (compositor integration)

Only one row here — the actual gating lives in `sprites.vhd`.

| ID | Title | Stimulus | Expected | VHDL |
|----|-------|----------|----------|------|
| SOB-10 | Sprite rgb arrives at compositor with `sprite_pixel_en_2=1` in border when `nr_15_sprite_over_border_en=1`; opaque sprite should beat border-ULA in mode 000 | set NR 0x15[1]=1, border pixel, mode 000, only S opaque | Sprite | 7118, 7222 |

### Group LINE — Per-scanline parameter capture

`layer_priorities_0` and friends are latched at stage 0
(`zxnext.vhd:6799`) from `nr_15_layer_priority`. Writes to the
NextREG take effect on the **next** scanline's stage 0. Writes that
happen during hsync (before stage 0 of the next line) are captured;
writes after stage 0 are not.

| ID | Title | Stimulus | Expected | VHDL |
|----|-------|----------|----------|------|
| LINE-10 | Write NR 0x15[4:2] mid-line | Write at column 100, current line running mode 000 | Current line remains mode 000; next line is new mode | 6799 |
| LINE-11 | Write NR 0x14 mid-line | same | Current line keeps old NR 0x14; next line uses new | 6822 |
| LINE-12 | Write NR 0x4A mid-line | same | Current line keeps old fallback | 6730–6832 block |
| LINE-13 | Copper write to NR 0x15 at end of line | Copper writes at hblank | Next line uses new mode | 6799 |
| LINE-14 | Two writes in one line: only the last is visible next line | Write A, then write B | Line +1 uses B | 6799 |

### Group PSCAN — Per-scanline transparency-key replay (NR 0x14 / 0x4B / 0x4C, G04) and NR 0x68 bits (G11)

Three transparent-key NextREGs used to be read once per frame; mid-
frame Copper writes (sky-vs-foreground swap) collapsed to last-write.
NR 0x14 got its per-line snapshot first (PSCAN-G04-01). **NR 0x4B/0x4C
stayed a real gap until GH #256** (the 2026-08-01 GH #196 phase-1.1
review had already found the earlier re-homing to the Sprites/Tilemap
suites false): NR 0x4B is now `PSCAN-G04-02`, implemented end to end in
the companion suite; NR 0x4C is `TM-165` in the TILEMAP plan, whose
companion `tilemap_fetch_split_test` implements it, so its duplicate
here (PSCAN-G04-03) is gone. Three more rows cover NR 0x68 bit 0
(stencil), bits 6:5 (blend mode), and bit 3 (ULA+ enable) per-scanline
replay.

| ID            | Title                                                                          | Stimulus                                                                                          | Expected                                                                                          | VHDL                       |
|---------------|--------------------------------------------------------------------------------|---------------------------------------------------------------------------------------------------|---------------------------------------------------------------------------------------------------|----------------------------|
| PSCAN-G04-01  | NR 0x14 write logged with current scanline (RGB332 global transparent)         | start_frame; line=50 NR 0x14 ← 0xC3; line=100 NR 0x14 ← 0xE3                                      | nr_14 change-log holds (50, 0xC3) and (100, 0xE3); apply_changes_for_line replays them            | zxnext.vhd:1137,5226       |
| PSCAN-G04-02  | NR 0x4B (sprite transparent index) written mid-frame applies per scanline      | Full `Emulator` (companion suite): a sprite of index 0xE0 spanning rows 40..167; NR 0x4B = 0xE0 at frame start, Copper `WAIT 60; MOVE 0x4B,0xE3` | The sprite's column shows the NR 0x4A fallback above row `60+DISP_Y` and the sprite from it to its last row. Implemented for GH #256; before it NR 0x4B was read at its end-of-frame value | sprites.vhd:971-972; zxnext.vhd:4339 |
| PSCAN-G11-01  | NR 0x68 bit 0 (stencil) per-scanline replay                                    | start_frame; line=50 NR 0x68 ← 0x01 (stencil_mode=1)                                              | rows 0..49 see stencil_mode=0; rows 50..end see stencil_mode=1                                    | zxnext.vhd:5445, 7142-7176 |
| PSCAN-G11-02  | NR 0x68 bits 6:5 (blend mode) per-scanline replay                              | start_frame; line=100 NR 0x68 ← 0x40 (blend mode 10 / mix_rgb=ula_final)                          | rows 0..99 use blend mode 00; rows 100..end use 10 (mix_rgb routing changes)                      | zxnext.vhd:5445, 7142-7176 |
| PSCAN-G11-03  | NR 0x68 bit 3 (ULA+ gate) per-scanline replay                                  | start_frame; line=80 NR 0x68 ← 0x08 (ulap_en=1)                                                   | rows 0..79 use ULA path; rows 80..end use ULA+ palette path                                       | zxnext.vhd:5445, ulap_en   |

**PSCAN-G04-01 / G11-01 / G11-02 test the array's bookkeeping in
isolation, not `composite_scanline`'s consumption of it.** They drive
`snapshot_*_for_line()`/`init_*_per_line()`/`*_for_line()` directly and
assert the array holds the right value per row — they never call
`composite_scanline` at all, so a bug where the compositor reads the
*live* member instead of the per-line snapshot (the exact defect fixed
in Task 43 for stencil/blend and Task 45 for NR 0x14) would not be
caught by these rows. Do not conflate the two: the bookkeeping is
proven here; the *consumption* is proven by the deferral pairs below,
which call `composite_scanline` directly and assert an observable pixel
difference before vs. after the snapshot is refreshed for the SAME row:

- **TR-50 / TR-51** (Group TR below) — NR 0x14, `composite_scanline`'s own transparency check.
- **STEN-20 / STEN-21** (Group STEN below) — NR 0x68 bit 0 (stencil).
- **UTB-50 / UTB-51** (Group UTB below) — NR 0x68 bits 6:5 (blend mode).
- **PLRS-ULA-03** (Group PLRS below) — NR 0x68 bit 3 (ULA+), end to end
  through a Copper MOVE. PSCAN-G11-03's array had NO production caller at
  all until GH #256: it was filled by nothing and read by nothing, so the
  bookkeeping row passed while the renderer used the live bit.
- **TR-52 / TR-53** (Group TR below) — NR 0x14, `Layer2::render_scanline`'s
  gate one stage EARLIER than `composite_scanline` (Task 46). This pair is
  the odd one out structurally: it calls `Renderer::render_row` (which
  itself calls the real `Layer2::render_scanline`), not
  `composite_scanline` directly, because the Task 46 defect was Layer2
  reading a separate live member, not `composite_scanline` reading the
  wrong array. `composite_one()`'s auto-sync would be equally vacuous
  here for the same reason as the other three pairs.

All three `composite_scanline`-level pairs share one methodological
point worth stating once, here, rather than only in a code comment:
`test/compositor/compositor_test.cpp`'s `composite_one()` helper
auto-syncs every per-line snapshot (`snapshot_transparent_rgb_for_line`,
`snapshot_stencil_mode_for_line`, `snapshot_blend_mode_for_line`) for
its target row immediately before compositing, so every OTHER row in
the suite (which sets the live member and composites through
`composite_one()` in the same statement) tests pixel math given an
*already-effective* value, not deferral. A deferral row that used
`composite_one()` would have its withheld snapshot silently filled in
by the helper and could never fail — a vacuous test. TR-50/51,
STEN-20/21 and UTB-50/51 therefore call `r.composite_scanline()`
directly, bypassing `composite_one()`, so the snapshot they
deliberately withhold for the "before" assertion stays withheld.
TR-52/53 sidesteps `composite_one()` for the same reason by calling
`r.render_row()` directly instead.

#### PSCAN sub-group G02 — NR 0x15 change-log replay CONSUMPTION (GH #73, wired 2026-07-23)

Unlike the G04/G11 bookkeeping rows above, these drive the real
`Renderer::render_frame` end to end (the PSCAN-05 recipe: Ram/Rom/Mmu +
ULA ink screen + Layer 2 fill), so an unwired apply/flush, a dead
baseline snapshot, or a frame-end live read at the sprite render gate
is an observable pixel difference. VHDL: NR 0x15 write capture at
`zxnext.vhd:5229-5234`; b4:2 and b0 are latched into the video pipeline
every pixel clock (`6799 layer_priorities_0`, `6819 sprite_en_0` →
`6906-6907` → consumed at `7216 case layer_priorities_2` and `6934
sprite_pixel_en_1a and sprite_en_1` → `7118`), so a mid-frame write
takes effect at raster granularity — per-line under jnext's model.
Bit ownership decision (documented at the emulator's NR 0x15 dispatch):
the log applies ONLY b4:2 + b0; b7 stays with the LoRes per-line
snapshot (GH #63 — exactly one mechanism drives b7 per line); b6/b5/b1
stay SpriteEngine live state at frame granularity.

| ID           | Title                                                        | Stimulus                                                                                                     | Expected                                                                                                        | VHDL                        |
|--------------|--------------------------------------------------------------|--------------------------------------------------------------------------------------------------------------|-----------------------------------------------------------------------------------------------------------------|-----------------------------|
| PSCAN-G02-01 | Mid-frame priority change through render_frame               | Baseline USL (0x10); logged write SLU (0x00) tagged line 100; render_frame with opaque ULA + L2               | Rows <100 composite USL (ULA wins); rows >=100 composite SLU (L2 wins)                                          | 6799, 7216-7290             |
| PSCAN-G02-02 | Cross-frame persistence, no rewrite                          | Frame F: baseline SLU, write USL at line 100, render; frame F+1: start_frame_nr15 only, render                | F: rows <100 L2, >=100 ULA; F+1: ALL rows ULA (persisted nonzero value — a reset-to-default baseline fails)     | 5229-5234 (register holds)  |
| PSCAN-G02-03 | Vblank write survives via flush (audit finding: no flush)    | Baseline SLU; write 0x11 (USL+b0) tagged line 300 (>= FB_HEIGHT); render; start_frame_nr15; render again      | F visible rows all SLU; live state after F = 0x11 (prio 4, sprite_en); F+1 rows composite USL                   | 5229-5234; sibling flush    |
| PSCAN-G02-04 | Sprite enable b0 per-line at render gate + compositor        | 16px sprite spanning line 100; b0=1 at frame start, b0=0 written at line 100; engine live flag ends FALSE     | Sprite rows 90..99 show sprite pixels, rows 100..105 show ULA; a frame-end live read at either stage blanks all | 6819, 6906-6907, 6934, 7118 |
| PSCAN-G02-05 | Change-log cap + warn latch + live tracking past cap         | MAX_NR15_CHANGES_PER_FRAME+1 writes; one more write past cap; start_frame_nr15                                | Log caps at MAX; warn latch fires once, persists, re-arms at start_frame; live state tracks writes past the cap | (jnext log infrastructure)  |

Mutation evidence (2026-07-23, each restored to green): unwiring
`apply_changes_for_line_nr15` from `render_frame` → G02-01 red;
zeroing the `start_frame_nr15` baseline snapshot → G02-02 red;
removing the `flush_remaining_changes_nr15` call → exactly G02-03 red;
reverting the `render_row` gate to the engine's live
`sprites_visible()` → exactly G02-04 red; gating the live update
behind the cap check → exactly G02-05 red.

#### PSCAN sub-group G10 — NR 0x43 b2/b3 selector CONSUMPTION (GH #163, wired 2026-07-30)

Same shape as G02, on the palette-select lane. The NR 0x43 selector
change-log (`Ula::palsel_*`, b1 ULA / b2 Layer 2 / b3 sprite) had been
built and fed since G10, and the ULA lane was consumed — but **nothing
read the Layer 2 or sprite lane back out**: `PaletteManager`'s Layer 2
and sprite lookups took no bank and read the live `active_l2_second_` /
`active_spr_second_`, which at render time is the frame's LAST value.
`ShowAll512Colors/show512.nex` — whose Copper flips b2 halfway down a
32x16 field of palette indices 255..0 drawn twice — rendered 256 colours
instead of 512 (measured: 64 of 65536 pixels differed between the two
halves; after the fix 64576 differ and the field holds exactly 512
colours). VHDL: `zxnext.vhd:5391-5393` latch b1/b2/b3 as three
independent storage cells, `:6825-6828` read them in the active-palette
mux per pixel cycle.

These drive the real `render_frame` end to end (the G02 recipe). Every
expected value is a LITERAL ARGB derived by hand from the RRRGGGBB byte
the fixture programmes, never read back through the accessor under test
— otherwise an accessor that ignored its bank argument would collapse
the expectation exactly as it collapses the render.

| ID           | Title                                                        | Stimulus                                                                                                      | Expected                                                                                                     | VHDL                        |
|--------------|--------------------------------------------------------------|---------------------------------------------------------------------------------------------------------------|--------------------------------------------------------------------------------------------------------------|-----------------------------|
| PSCAN-G10-01 | Layer 2 colour lane: mid-frame NR 0x43 b2 flip               | L2 fills the display with index 0x5A; bank 0 entry red (0xE0), bank 1 green (0x1C); b2 set at line 100         | Rows <100 red (0xFFFF0000); the row it landed on and below green (0xFF00FF00)                                 | 5392, 6827                  |
| PSCAN-G10-02 | Layer 2 NR 0x14 transparency gate follows the same bank      | Same, but bank 0's entry RGB8 == NR 0x14 (0xE1, blue chosen so the compositor's own clause cannot heal it)     | Rows <100 transparent (ULA below shows); rows >=100 opaque green — isolates `layer2_rgb8`'s bank              | 5392, 6827, 7121            |
| PSCAN-G10-03 | Layer 2 palette PRIORITY bit follows the same bank           | Both banks hold the SAME colour; only the NR 0x44 priority bit differs (bank 1 set); sprite band spans line 98 | Rows <98 sprite wins (SLU); rows >=98 promoted L2 wins — colour held constant so only the priority bit varies | 5392, 6827, 7050, 7220      |
| PSCAN-G10-04 | Sprite colour lane: mid-frame NR 0x43 b3 flip                | Sprite band rows 90..105 of pattern index 0x07; bank 0 red, bank 1 green; b3 set at line 98                    | Row 94 red, row 102 green                                                                                    | 5391, 6828                  |
| PSCAN-G10-05 | Tilemap colour lane: mid-frame NR **0x6B b4** flip           | 40x32 tilemap of one tile, palette index 0x5A; bank 0 red (0xE0), bank 1 green (0x1C); b4 set at line 100      | Rows <100 red; the row it landed on and below green — and the LIVE selector is still bank 0                  | 5462, 6826, 6981            |

Mutation evidence (2026-07-30, each restored to green): `render_row`
passing a constant instead of `Ula::get_active_layer2_palette()` →
G10-01/02/03 red; the same for the sprite call → G10-04 red;
`layer2_colour(bank,…)` reverted to the live member → G10-01/02 red;
`layer2_rgb8` → exactly G10-02 red; `layer2_priority_high` → exactly
G10-03 red; `sprite_colour` → exactly G10-04 red;
`Layer2::render_scanline` dropping its bank parameter →
G10-01/02/03 red. The debugger video panel's own wiring is covered by
`debugger_video_panel_test`'s DVP-PALSEL rows.

G10-05 (GH #168, the third lane, wired 2026-07-30) closes the same gap
on the tilemap. Its selector is a DIFFERENT latch — `nr_6b_tm_control(4)`
(`zxnext.vhd:5462`), sampled into `tm_palette_select_0` at `:6826`,
pipelined at `:6921-6922` and used as the palette-RAM address MSB at
`:6981` — so it has its own 1-bit change-log (`Ula::palsel6b_*`) beside
the NR 0x43 3-bit one. `Ula::get_active_tilemap_palette()` had eight test
references and zero production callers; `PaletteManager::tilemap_colour`
gained the bank parameter and `Tilemap::render_scanline` now takes it
from the caller. Mutation evidence (2026-07-30, restored to green):
`tilemap_colour(bank,…)` at `tilemap.cpp` reverted to the live 1-arg form
→ G10-05 red (and DVP-PALSEL-TM red); `render_row` dropping the bank
argument → exactly G10-05 red; the debugger panel dropping it → exactly
DVP-PALSEL-TM red, G10-05 green.

### Group PLRS — Per-line render state, end to end (GH #256)

Companion suite `test/compositor/compositor_integration_test.cpp`. Every row
drives one real mid-frame Copper MOVE (the CPU for NR 0xFF, which a MOVE's
7-bit register field cannot address) through `run_frame` → `on_scanline` →
`render_frame`, and checks one column of every relevant row against
hand-computed literal colours. A write in the raw line of cvc N first shows on
row `N + DISP_Y`, the row the change-logs tag it with. Before GH #256 each of
these registers was read at render time, so the split collapsed to the frame's
last value — and the NR 0xFF poke never reached the screen at all, because
`rewind_to_baseline()` erased the unlogged write.

| ID          | Title | Stimulus | Expected | VHDL |
|-------------|-------|----------|----------|------|
| PLRS-SPR-01 | NR 0x19 sprite clip written mid-frame | Sprite at 320-grid x 64..79, rows 40..167; Copper `WAIT 60; MOVE 0x1C,0x02; MOVE 0x19 ×4 (x1 = 0x40 → x_s 96)` | Sprite visible above row 92, clipped from it | sprites.vhd:1037-1067; zxnext.vhd:4366-4369 |
| PLRS-SPR-02 | NR 0x15 b1 (over border) cleared mid-frame | Sprite in the left border (x 8..23), NR 0x15 = 0x03; Copper `MOVE 0x15,0x01` at cvc 60 | Border sprite visible above row 92, clipped from it | sprites.vhd:1043-1067; zxnext.vhd:4336 |
| PLRS-SPR-03 | NR 0x15 b5 (border clip enable) set mid-frame | Clip x1 = 0x40, NR 0x15 = 0x03 (window ignored); Copper `MOVE 0x15,0x23` at cvc 60 | Sprite visible above row 92, clipped (x_s = 128) from it | sprites.vhd:1043-1050; zxnext.vhd:4335 |
| PLRS-SPR-04 | NR 0x15 b6 (zero on top) set mid-frame | Sprites 0 (red) and 1 (green) overlapping; Copper `MOVE 0x15,0x41` at cvc 60 | Green (sprite 1 on top) above row 92, red (sprite 0) from it | sprites.vhd:972; zxnext.vhd:4334 |
| PLRS-ULA-01 | NR 0x43 b0 (ULAnext enable) set mid-frame | attr 0x38 paper; palette[0x17] red, [0x87] green; Copper `MOVE 0x43,0x01` at cvc 60 | Red above row 92, green (ULAnext paper index 0x87) from it | zxnext.vhd:6804-6815; zxula.vhd:485-529 |
| PLRS-ULA-02 | NR 0x42 (ULAnext format) changed mid-frame | ULAnext on, format 0x07 → 0x0F by Copper at cvc 60 | Paper index 0x87 (green) above row 92, 0x83 (blue) from it | zxnext.vhd:6814; zxula.vhd:506-529 |
| PLRS-ULA-03 | NR 0x68 b3 (ULA+ enable) set mid-frame | attr 0x38; palette[0x17] red, [0xCF] green; Copper `MOVE 0x68,0x08` at cvc 60 | Red above row 92, green (ULA+ index 0xCF) from it | zxnext.vhd:4550-4551,6815; zxula.vhd:531-541 |
| PLRS-ULA-04 | NR 0x69 b6 (shadow screen) set mid-frame | Bank 5 attr 0x38, bank 7 attr 0x20; Copper `MOVE 0x69,0x40` at cvc 60 | Bank 5's paper above row 92, bank 7's from it | zxnext.vhd:3660,3768,6647-6658; zxula.vhd:191 |
| PLRS-ULA-05 | LoRes follows the row's ULA+ and ULAnext enables | Radastan LoRes, offset 5, nibbles 3; Copper turns ULA+ on at cvc 60, ULAnext on at cvc 140 | Index 0x53 (red) above row 92, 0xD3 (green) rows 92..171, 0x53 again from 172 | zxnext.vhd:4246; lores.vhd:107 |
| PLRS-CMP-01 | NR 0x6B b7 (tm_en) in the stencil gate | Stencil on, ULA paper yellow, tile cyan; Copper `MOVE 0x6B,0x00` at cvc 60 | Stencil AND (green) above row 92, ULA yellow from it | zxnext.vhd:6820,6909-6910,7069,7130 |
| PLRS-PAL-01 | NR 0xFF ULA+ palette pokes made during a frame | ULA+ on, attr 0x07 paper (index 0xC8); CPU pokes red at frame start, polls NR 0x1F to cvc 100, pokes green | Red above row 132, green from it — before GH #256 the default (black) everywhere | zxnext.vhd:4906,4919,6957-6958 |

### Group EOF255 — The last visible row keeps the value it was drawn with (GH #264)

Companion suite `test/compositor/compositor_integration_test.cpp`. At 50 Hz on
the Next timing framebuffer row 255 is raw line 287 and the frame runs on to
raw line 310 (zxula_timing.vhd:195-204); the pipeline gathers every per-row
register from the live NextREGs once per pixel (zxnext.vhd:6767-6830), so a
write in raw lines 288-310 reaches no displayed pixel. Each 50 Hz row writes
one lane at cvc 230 (raw line 294) — by Copper MOVE, or by the CPU for port
0xFE — and checks row 255 kept the earlier value, through the pixels where the
lane shows on the bottom border row and through the per-line accessor where it
does not. Before GH #264 `Emulator::end_of_frame()` re-snapshotted row 255 for
every lane but the tilemap's (guarded by GH #16/#257), so each write repainted
the last row. EOF255-12 pins the other branch of the same guard: at 60 Hz row
255 is the frame's last raw line (263), no scanline event follows it, and the
end-of-frame snapshot is the only one it gets.

| ID | Title | Stimulus | Expected | VHDL |
|----|-------|----------|----------|------|
| EOF255-01 | NR 0x4A fallback below the display | ULA hidden, NR 0x4A = 0x03; `MOVE 0x4A,0xE0` at cvc 230 | Column 0 fallback blue on every row incl. 255; `fallback_for_line(255)` = 0x03; live NR 0x4A = 0xE0 | zxnext.vhd:6823; zxula_timing.vhd:195-204 |
| EOF255-02 | NR 0x68 b7 (ULA enable) below the display | ULA on, border 2, fallback blue; `MOVE 0x68,0x80` at cvc 230 | Column 0 border colour on every row incl. 255 (not fallback); ULA disabled at frame end | zxnext.vhd:6809,7103; zxula_timing.vhd:195-204 |
| EOF255-03 | NR 0x68 b0 (stencil) below the display | `MOVE 0x68,0x01` at cvc 230 | `stencil_mode_for_line(255)` = 0; live b0 = 1 | zxnext.vhd:6810; zxula_timing.vhd:195-204 |
| EOF255-04 | NR 0x68 b6:5 (blend) below the display | `MOVE 0x68,0x60` at cvc 230 | `blend_mode_for_line(255)` = 0; live = 11 | zxnext.vhd:6811; zxula_timing.vhd:195-204 |
| EOF255-05 | NR 0x6B b7 (stencil gate) below the display | `MOVE 0x6B,0x80` at cvc 230 | `tm_enabled_for_line(255)` = 0; live b7 = 1 | zxnext.vhd:6820; zxula_timing.vhd:195-204 |
| EOF255-06 | NR 0x14 below the display | `MOVE 0x14,0x00` at cvc 230 | `transparent_rgb_for_line(255)` = 0xE3; live 0x00 | zxnext.vhd:6822; zxula_timing.vhd:195-204 |
| EOF255-07 | NR 0x1A ULA clip below the display | `MOVE 0x1C,0x04`, four `MOVE 0x1A` at cvc 230 | `ula_clip_for_line(255)` = 00/FF/00/BF; live x1 = 0x40 | zxnext.vhd:6775-6783; zxula_timing.vhd:195-204 |
| EOF255-08 | NR 0x32 LoRes scroll below the display | `MOVE 0x32,0x10` at cvc 230 | LoRes `state_for_line(255).scroll_x` = 0; live 0x10 | zxnext.vhd:6772; zxula_timing.vhd:195-204 |
| EOF255-09 | Port 0xFE border below the display | Border 2; CPU polls NR 0x1F to cvc 230, `OUT (0xFE)` 5 | Column 0 border 2 on every row incl. 255; `border_for_line(255)` = 2; live 5 | zxnext.vhd:3587-3605; zxula_timing.vhd:195-204 |
| EOF255-10 | NR 0x15 b1 (sprites over border) below the display | Sprite in the left border, rows 200..327, NR 0x15 = 0x03; `MOVE 0x15,0x01` at cvc 230 | Sprite red at column 20 on rows 200..255 incl. 255 | sprites.vhd:1043-1067; zxnext.vhd:4336; zxula_timing.vhd:195-204 |
| EOF255-11 | NR 0x43 b0 (ULAnext, ULA control lane) below the display | `MOVE 0x43,0x01` at cvc 230 | `ulanext_en_for_line(255)` = 0; live b0 = 1 | zxnext.vhd:6813; zxula_timing.vhd:195-204 |
| EOF255-12 | 60 Hz: row 255's only snapshot is the end-of-frame one | 60 Hz; Copper at cvc 100 writes NR 0x4A, 0x68 (0xE1), 0x6B, 0x14, 0x1A, 0x32, 0x15 (over border), 0x43; CPU writes border 5 at cvc 100; zeroed tiles made transparent (NR 0x4C = 0) | Row 255 carries every new value: accessors for fallback, stencil, blend, tm_en, NR 0x14, clip, LoRes, border, ULAnext; pixels for ULA hidden (column 0 = NR 0x4A red) and the border sprite (column 20 red) | zxula_timing.vhd:229-238; zxnext.vhd:6767-6830 |

### Group SRST — A soft reset in the middle of a frame (GH #263)

Companion suite `test/compositor/compositor_integration_test.cpp`. NR 0x02 bit 0
pulses the core's one `reset` wire (zxnext.vhd:6370, :1730; `reset_hard or
reset_soft`, zxnext_top_issue2.vhd:840). It returns the flip-flops of the master
reset block (zxnext.vhd:4926-5111) and of the port, sprite and ULA processes to
their reset values and touches nothing else: memory has no reset port (the
palette RAMs are `dpram2`, zxnext.vhd:6960-6965, 7013-7024; the sprite attribute
and pattern RAMs, sprites.vhd:327-449, 561-572), and the video timing has no
reset at all (zxula_timing.vhd; `eff_nr_05_5060` loads only at
video_frame_sync, zxnext.vhd:6696-6703), so the frame goes on. The pipeline
gathers every per-row register from the live NextREGs once per pixel
(zxnext.vhd:6767-6830): rows drawn before the reset keep what they showed, rows
after it show the reset values. In jnext's row model a reset in the raw line of
cvc N applies from framebuffer row N + DISP_Y. Each row resets through a Copper
`MOVE NR 0x02,0x01` at cvc 100 (the Copper drives the same NextREG write port,
zxnext.vhd:4775-4777, 4839), so the split is row 132, and parks DI; HALT in the
ROM window the Z80 restarts in (SRAM page 0 on the firmware-less test machine).
Before GH #263 the palette's change log survived the reset and `render_frame()`
replayed it over the reset palette, while Layer 2, sprites, tilemap, ULA and
renderer `reset()`s wiped their logs and per-line arrays and repainted the rows
above the reset with reset values; palette and sprite RAM were cleared; and the
Z80 wrapper zeroed its frame-relative T-state count, so attribute writes after
the reset were tagged at the top of the frame.

| ID | Title | Stimulus | Expected | VHDL |
|----|-------|----------|----------|------|
| SRST-01 | Palette RAM survives a soft reset in the same frame (the issue's scenario) | Copper writes L2 palette entry 5 = 0xFF at cvc 50, resets at cvc 100; the restarted code reads it back through NR 0x41 | NR 0x41 reads 0xFF after the reset; L2[5] = 0xFFFFFFFF after the frame | zxnext.vhd:6370,7013-7024; dpram2.vhd:41-46 |
| SRST-02 | Host soft reset keeps all palette RAM, resets the palette flip-flops | One entry in each of the eight palettes, an L2 9-bit entry with priority, NR 0x43/0x40/0x14/0x4B/0x4C set; `soft_reset()` | Every entry reads back through NR 0x41, NR 0x44 keeps b7/b0; NR 0x43 = 0, NR 0x40 = 0, NR 0x14/0x4B = 0xE3, NR 0x4C = 0x0F, actives 0 | zxnext.vhd:4946,4999-5018,6960-6965,7013-7024 |
| SRST-03 | Layer 2 above the reset, off from it | L2 on, every pixel index 5 = green, over red ULA paper | Display column green above row 132, red from it; L2 disabled after | zxnext.vhd:3906-3913,6370 |
| SRST-04 | A sprite above the reset, none from it | Sprite on rows 40..167, NR 0x15 = 0x01 | Red on rows 40..131, no sprite pixel on 132..167 | zxnext.vhd:4948-4953,6370; sprites.vhd:327-449 |
| SRST-05 | Sprite attribute and pattern RAM survive a (host) soft reset | Sprite placed, frame run, `soft_reset()`, sprites turned back on | Sprite 0 shows with its pattern on rows 40..167; attribute X and pattern byte read back | sprites.vhd:327-449,561-572 |
| SRST-06 | Tilemap above the reset, off from it | Map at bank 5 0x2000 all tile 1 = green, NR 0x6B = 0x80 | Green above row 132, red ULA from it | zxnext.vhd:5036-5045,6370 |
| SRST-07 | Port 0xFF alternate file above the reset, primary from it | Alternate attributes 0x20 (green), port 0xFF = 0x01 | Green above row 132, red from it | zxnext.vhd:3613-3614,6370; zxula.vhd:191,218 |
| SRST-08 | ULA X scroll above the reset, 0 from it | Attribute column 0 red, the rest green; NR 0x26 = 8 | Left paper column green above row 132, red from it | zxnext.vhd:4987,6370; zxula.vhd:199 |
| SRST-09 | NR 0x43 ULA palette select above the reset, first palette from it | ULA palette 1 [0x17] green, NR 0x43 = 0x02 | Green above row 132, red from it | zxnext.vhd:5008,6825,6370 |
| SRST-10 | Border colour of the rows above the reset survives it; black from it | Border 2 | Rows 0..131 border 2 (paper pixel 0x12, and per-line), rows 132..255 black (paper pixel 0x10, per-line 0): the reset clears port_fe_reg; live border 0 | zxnext.vhd:3587-3605,6370 |
| SRST-11 | NR 0x4A / NR 0x68 b7 above the reset, reset values from it | ULA hidden, NR 0x4A blue | Fallback blue above row 132, red ULA paper from it | zxnext.vhd:5014,5026,6809,6823,6370 |
| SRST-12 | NR 0x15 layer priority above the reset | L2 green, ULA red, NR 0x15 = 0x14 (ULS) | Red above row 132 (ULA over L2) and from it; NR 0x15 reads 0 after the frame | zxnext.vhd:4948-4953,6799,6370 |
| SRST-13 | Every per-line lane: pre-reset rows above, reset values from the reset row | NR 0x68 = 0x61, NR 0x14, NR 0x1A x1, NR 0x6B b7, NR 0x15 b7 (LoRes), NR 0x43 b0 (ULAnext), NR 0x4A | Stencil, blend, NR 0x14, ULA clip, tm_en, LoRes, ULAnext and fallback per-line values: written values on rows 0..131, reset values on 132..255 | zxnext.vhd:4946-5034,6767-6830 |
| SRST-14 | Pausing right after the reset and resuming does not restart the frame | SRST-11's setup; PC breakpoint at 0x0000, run, resume | Paused at PC 0; SRST-11's split intact | zxnext.vhd:6370; zxula_timing.vhd (no reset) |
| SRST-15 | A soft reset at 60 Hz keeps the 60 Hz frame | 60 Hz committed, then SRST-11's setup | Split at row 132 (cvc 100 = raw 140, vblank_top 8); frame still 264 lines | zxnext.vhd:6696-6703; zxula_timing.vhd:229-238 |
| SRST-16 | Attribute writes after the reset land on the rows drawn after them | The code that runs after the reset writes attribute rows 0 and 23 green | Display lines 0..7 stay red (drawn before the reset), 184..191 green, the rest red | zxula.vhd:218-263; zxnext.vhd:6370 |
| SRST-17 | The FLASH phase runs on through a soft reset | FLASH attribute 0x87 over zero pixels; 20 frames, host soft reset, 13 more | Frames 20..31 drawn swapped (ink), frame 32 normal (paper) | zxula.vhd:470,474-480 |
| SRST-18 | A soft reset does not blank the picture | Frame 0 drawn (red paper); Copper resets at cvc 100 of frame 1 with a break at PC 0; then `soft_reset()` (F4) while paused | Paused at PC 0; the framebuffer is frame 0's, pixel for pixel, after both resets | zxnext.vhd:6370; zxula_timing.vhd (no reset input) |

### Group UCLIP — NR 0x1A ULA clip window per-line deferral

The last instance of the Task 43/45/46 per-line-deferral bug class.
`Renderer::apply_ula_clip` (the compositor-stage consumer of the ULA
clip — VHDL `zxula.vhd:562` `o_ula_clipped`, `zxnext.vhd:7063`/`7100`/`7103`,
`ula_clipped` feeds `ula_transparent`)
read the LIVE `Ula::clip_x1()/clip_x2()/clip_y1()/clip_y2()` getters at
render time, so a mid-frame NR 0x1A write (Copper MOVE / CPU racing the
beam) retroactively re-masked every row rendered after the write. Per
VHDL the clip comparators consume the live registers per pixel
(`zxnext.vhd:988-991` stage-0 register; NR 0x1A rotating 4-write cycle
plus the y2 >= 0xC0 clamp at `zxnext.vhd:6779-6783`), so a mid-frame
change takes effect exactly at the raster position where it lands —
never earlier. jnext now snapshots the four EFFECTIVE clip values per
scanline (`Renderer::snapshot_ula_clip_for_line` /
`init_ula_clip_per_line` / `ula_clip_for_line`, captured by
`Emulator::on_scanline`; the rotating write-cycle index is NOT part of
the snapshot), and `apply_ula_clip(row)` consumes the snapshot. The
rows drive `apply_ula_clip()` directly — no `composite_one()`-style
auto-sync exists for this array, so the deferral assertions cannot be
made vacuous by a helper. Window A (x1=128, x2=255) is deliberately
NOT the reset default (0/255/0/191) so a dead capture (array left at
the reset default) is distinguishable from a stale-but-captured
snapshot via display column 100, which A clips (100 < x1) and the reset
default keeps. The witnesses are display cells, never border cells: the
ULA's clip is forced to "not clipped" for every border cell
(`zxula.vhd:414-415` `border_active`, ORed into `o_ula_clipped` at `:562`),
so a border cell cannot distinguish the two windows. UCLIP-05..09 pin that
border rule itself, in the mode-independent function (05-08) and end to end
through `render_row` in Timex hi-res (09); LoRes is LR-129.

| ID       | Title                                                                                           | Stimulus                                                                                                                                       | Expected                                                                                                 | VHDL               |
|----------|-------------------------------------------------------------------------------------------------|------------------------------------------------------------------------------------------------------------------------------------------------|-----------------------------------------------------------------------------------------------------------|--------------------|
| UCLIP-01 | **Deferral**: mid-frame NR 0x1A write does not retroactively re-mask an already-snapshotted row | Row 52's clip snapshot captured with window A (128,255,0,191); write window B (0,127,0,191) live; `apply_ula_clip(row 52)` on a full-ink line | Display col 200 (fb cell 464) survives — stale window A masks the row; live window B would clip it        | 988-991, 6779-6783 |
| UCLIP-02 | Snapshot is genuinely CAPTURED, not the reset default                                           | Same buffer as UCLIP-01                                                                                                                        | Display col 100 (fb cell 264) clipped (snapshotted A has x1=128>100; the reset-default window would keep it) | 562; 6779-6783     |
| UCLIP-03 | The SAME row takes window B only once its snapshot is refreshed                                 | Re-snapshot row 52 (mirrors the next `on_scanline()` capture), re-apply on a fresh full-ink line                                               | Col 200 clipped (x2=127), col 100 kept (x1=0)                                                             | 562; 988-991, 6779-6783 |
| UCLIP-04 | Split frame: rows < S masked with window A, rows >= S with window B                             | Snapshot rows 32..51 under A, write B, snapshot rows 52..71; apply per row on fresh buffers                                                    | Every row < 52 shows A masking (col 200 kept, col 100 clipped); every row >= 52 shows B masking (inverse) | 562; 988-991       |
| UCLIP-05 | The border is never clipped by an x-narrowed window | Window (64,191,0,191), every fb row filled with `PIX_ULA`, `apply_ula_clip` | Every border cell kept; display src cols 64 and 191 kept (inclusive), cols 63 and 192 clipped | 415, 562 |
| UCLIP-06 | The border is never clipped by a y-narrowed window | Window (0,255,64,127), every fb row | Border rows and the left/right border of clipped display rows kept; clipped display rows lose the 512-cell strip only | 414-415, 562 |
| UCLIP-07 | `clip_ula(255,255,255,255)` (the nexlib call): raw y2 255 reads back 0xBF | Window (255,255,255,255), every fb row | Every display cell clipped, every border cell kept | 414-415, 562; 6779-6782 |
| UCLIP-08 | An inverted x window (x1 > x2) clips the display and never the border | Window (200,100,0,191), every fb row | Every display cell clipped, every border cell kept | 415, 562 |
| UCLIP-09 | Timex hi-res, end to end through `render_row` | `set_screen_mode(0x16)`, window (64,191,32,159), every fb row, against a default-window render | Border cells equal the default render and `border_clr_tmx` (paper pixel 0x1D); display cells inside the window unchanged, outside it the NR 0x4A fallback | 415, 419, 426-427, 562; 4446 |

Mutation coverage (verified at authoring time, each mutation alone on
`apply_ula_clip` or `snapshot_ula_clip_for_line`): reverting to the live
getters fails UCLIP-01/02/04; stubbing the capture (snapshot never writes)
fails UCLIP-02/03/04. For the border rule: restoring the top-border-row clear
fails UCLIP-06/07/09 and LR-129; the bottom-row clear, UCLIP-06/09 and LR-129;
the empty-window bottom clause alone, UCLIP-07; a whole-line clear of a
y-clipped row, UCLIP-06/07/09 and LR-129; a left-border clear when `cx1 > 0`
or a right-border clear when `cx2 < 255`, UCLIP-05/08/09 and LR-129; a
right-border clear when `cx1 > cx2` alone, UCLIP-08; dropping the x compare,
UCLIP-02/03/04/05/08/09 and LR-127a; dropping the y compare, UCLIP-06/07/09
and LR-127a; an exclusive left edge, UCLIP-05/06/09 and many LoRes rows; the
x compare run over the whole 640-cell row, UCLIP-05/06/08/09 and LR-129.
UCLIP-01 survives "drop the x compare" by design (it asserts a kept cell).

### Group BLANK — Output blanking

From `zxnext.vhd:7395–7412`:

```
if rgb_blank_n_6 = '1' then rgb_out_o <= rgb_out_6;
else                         rgb_out_o <= (others => '0');
```

| ID | Title | Stimulus | Expected | VHDL |
|----|-------|----------|----------|------|
| BLANK-10 | Active area passes through | `rgb_blank_n_6=1` | `rgb_out_6` | 7395–7412 |
| BLANK-11 | Horizontal blanking forces 0 | `rgb_blank_n_6=0` | 0 | 7395–7412 |
| BLANK-12 | Vertical blanking forces 0 | same | 0 | 7395–7412 |
| BLANK-13 | Fallback colour is NOT shown during blank | `rgb_blank_n_6=0`, NR 0x4A=0xFF | 0 | 7395–7412 |
| BLANK-G27-01 | `rgb_blank_n_6` lockstep with `rgb_out_6`: a 1-pixel desync at the active-area edge would surface as a single-pixel artefact at hblank entry/exit | drive a known opaque pixel exactly at the active-to-blank transition; sample `rgb_out_o` at the boundary column | edge sample matches `rgb_out_6` (not 0); no one-pixel desync visible | zxnext.vhd:7395-7412 |

### Group PAL — Palette lookup integration with compositor

These integration rows verify the compositor consumes the correct 9-bit
palette output. Comprehensive palette-select/offset tests live in the
Layer 2 / Sprites / ULA plans.

| ID | Title | Stimulus | Expected | VHDL |
|----|-------|----------|----------|------|
| PAL-10 | ULA pixel index → ULA/TM palette | set ULA/TM palette entry N to RGB X | ULA rgb = X (9-bit) | 6936–7005 |
| PAL-11 | ULA background substitution uses fallback | `ula_select_bgnd_1=1`, `lores_pixel_en_1=0` | `ula_rgb_1 = fallback_rgb_1 & extLSB` | 6987–6991 |
| PAL-12 | LoRes pixel overrides ULA background | `lores_pixel_en_1=1` | LoRes RGB | 6987–6991 else branch |
| PAL-13 | L2 palette select 0 vs 1 (NR 0x43[2]) | toggle bit | different RGB | palette RAM addressing |
| PAL-14 | L2 palette bit 15 surfaces as `layer2_priority_2` | pal entry bit 15=1 | `layer2_priority_2=1` | (propagated from palette RAM) |
| PAL-15 | Sprite palette is L2/Sprite RAM `sc(0)=1` | write sprite palette, read | sprite_rgb = written | 6936–7005 |

## Reset Defaults (compositor-relevant)

| Parameter | Default | VHDL reset clause |
|-----------|---------|-------------------|
| `nr_15_layer_priority` | `000` (SLU) | 4951 |
| `nr_15_sprite_en` | 0 | nr reset block |
| `nr_15_sprite_over_border_en` | 0 | nr reset block |
| `nr_14_global_transparent_rgb` | `0xE3` | 4946 |
| `nr_4a_fallback_rgb` | `0xE3` | nr reset block |
| `nr_4b_sprite_transparent_index` | `0xE3` | 5016 |
| `nr_4c_tm_transparent_index` | `0xF` | 5018 |
| `ula_en` | 1 (ULA on) | NR 0x68 bit 7 reset |
| `ula_blend_mode` | 00 | NR 0x68 bits 6:5 reset |
| `ula_stencil_mode` | 0 | NR 0x68 bit 0 reset |
| `tm_en` | 0 | NR 0x6B bit 7 reset |

### Group RST — Reset

| ID | Title | Stimulus | Expected | VHDL |
|----|-------|----------|----------|------|
| RST-10 | After reset, all layers are transparent (TM disabled, S disabled, L2 pixel_en=0) → fallback 0xE3 shown (9-bit 0x1C7) | power-on | `rgb_out_2 = 0x1C7` | 7214, 4946 |
| RST-11 | After reset, mode is 000 (SLU) | power-on, opaque L2 pixel | L2 wins in S-absent scenario | 4951, 7222 |
| RST-12 | After reset, NR 0x4A = 0xE3 | read NR 0x4A | 0xE3 | reset clause |
| RST-13 | After reset, NR 0x14 = 0xE3 | read NR 0x14 | 0xE3 | 4946 |

### Group LMASK — Host-side layer mask (`--delayed-screenshot-layers`, Task 22b)

The only non-hardware input to the compositor. `Renderer::set_layer_mask`
selects which layers the delayed screenshot composes; the frontends arm it
for exactly the captured frame. Its whole contract is an equivalence: a
masked-out layer must behave **identically to that layer's hardware enable
bit being clear** (with one exception: a masked ULA also adds nothing to
blend mode 00, which NR 0x68 b7 does not remove it from), so the oracle for
every row below is the corresponding VHDL "layer disabled" clause. Consequences that
must hold and are therefore tested: the NR 0x15 priority order, the ULA/TM
merge, the L2 priority-bit promotion, the blend mixer, the border exception
and the NR 0x4A fallback all keep behaving per the VHDL; the border, which
the ULA emits, disappears with `ula` and falls through to NR 0x4A; and
stencil, gated on `tm_en`, goes down with `tiles`.

**Row-ID note (GH #201, 2026-09-24):** the parser rows used to be written as
the two RANGE rows `LMASK-P01..P08` and `LMASK-E01..E14`, and the suite built
their IDs at run time with `snprintf("LMASK-P%02zu", i + 1)`. Both halves of
that are against the project rule that a row ID is a source-visible LITERAL:
the traceability generator greps the source for ID-shaped literals, found
none of the 22, and published every one of them as `missing` while they ran
green every night. The table below spells out all 22, and the suite now
carries the ID as a literal field in its own stimulus table.

Parser rows (LMASK-P/E/S) pin the CLI contract: comma-separated, lowercase,
exactly `ula` / `layer2` / `sprites` / `tiles` / `all`; empty lists, empty
elements, unknown names, wrong case and double-selection (including
`all,ula`) are loud errors, never silently folded away.

| ID | Title | Stimulus | Expected | VHDL |
|----|-------|----------|----------|------|
| LMASK-P01 | single name `ula` | `ula` | mask = LAYER_ULA; `error` cleared | — (CLI) |
| LMASK-P02 | single name `layer2` | `layer2` | mask = LAYER_LAYER2; `error` cleared | — (CLI) |
| LMASK-P03 | single name `sprites` | `sprites` | mask = LAYER_SPRITES; `error` cleared | — (CLI) |
| LMASK-P04 | single name `tiles` | `tiles` | mask = LAYER_TILES; `error` cleared | — (CLI) |
| LMASK-P05 | `all` selects every layer | `all` | mask = LAYER_ALL; `error` cleared | — (CLI) |
| LMASK-P06 | two names | `ula,layer2` | mask = ULA\|LAYER2; `error` cleared | — (CLI) |
| LMASK-P07 | order does not matter | `layer2,ula` | mask = ULA\|LAYER2; `error` cleared | — (CLI) |
| LMASK-P08 | all four names spelled out == `all` | `sprites,tiles,ula,layer2` | mask = LAYER_ALL; `error` cleared | — (CLI) |
| LMASK-E01 | Parser rejects: empty list is an error | `""` | returns false, `error` non-empty, `mask` untouched | — (CLI) |
| LMASK-E02 | Parser rejects: unknown name is an error | `bogus` | returns false, `error` non-empty, `mask` untouched | — (CLI) |
| LMASK-E03 | Parser rejects: names are lowercase only | `ULA` | returns false, `error` non-empty, `mask` untouched | — (CLI) |
| LMASK-E04 | Parser rejects: mixed case is unknown | `Layer2` | returns false, `error` non-empty, `mask` untouched | — (CLI) |
| LMASK-E05 | Parser rejects: one bad name in a good list still errors | `ula,bogus` | returns false, `error` non-empty, `mask` untouched | — (CLI) |
| LMASK-E06 | Parser rejects: no whitespace tolerance — the space is part of the name | `ula ,tiles` | returns false, `error` non-empty, `mask` untouched | — (CLI) |
| LMASK-E07 | Parser rejects: duplicate name is an error | `ula,ula` | returns false, `error` non-empty, `mask` untouched | — (CLI) |
| LMASK-E08 | Parser rejects: `all` plus another name double-selects | `all,ula` | returns false, `error` non-empty, `mask` untouched | — (CLI) |
| LMASK-E09 | Parser rejects: …in either order | `ula,all` | returns false, `error` non-empty, `mask` untouched | — (CLI) |
| LMASK-E10 | Parser rejects: `all` twice is an error | `all,all` | returns false, `error` non-empty, `mask` untouched | — (CLI) |
| LMASK-E11 | Parser rejects: trailing comma leaves an empty name | `ula,` | returns false, `error` non-empty, `mask` untouched | — (CLI) |
| LMASK-E12 | Parser rejects: leading comma leaves an empty name | `,ula` | returns false, `error` non-empty, `mask` untouched | — (CLI) |
| LMASK-E13 | Parser rejects: empty element in the middle | `ula,,tiles` | returns false, `error` non-empty, `mask` untouched | — (CLI) |
| LMASK-E14 | Parser rejects: a lone comma is an error | `,` | returns false, `error` non-empty, `mask` untouched | — (CLI) |
| LMASK-S01 | Mask → canonical name list | ALL / `ula|tiles` / 0 | `all` / `ula,tiles` / `none` | — (CLI) |
| LMASK-C01 | Default mask is LAYER_ALL and composes every layer | reset(); all four layers opaque, mode 000 | sprite wins (SLU), mask == 0x0F | 7218 |
| LMASK-C02 | `sprites` alone reaches the output regardless of priority position | all four opaque, mask = `sprites` | sprite pixel | zxnext.vhd:7118 |
| LMASK-C03 | `layer2` alone reaches the output even though SLU puts sprites on top | all four opaque, mask = `layer2` | Layer 2 pixel | zxnext.vhd:7121 |
| LMASK-C04 | `ula` alone reaches the output (TM masked, so no ULA/TM override) | all four opaque, mask = `ula` | ULA pixel | zxnext.vhd:7103 |
| LMASK-C05 | `tiles` alone reaches the output (ULA transparent, TM wins the merge) | all four opaque, mask = `tiles` | tilemap pixel | zxnext.vhd:7109 |
| LMASK-C06 | A selected-but-transparent layer does not resurrect the masked ones | ULA/S/TM opaque, L2 transparent, mask = `layer2` | NR 0x4A fallback | 7214 |
| LMASK-C07 | Excluding `ula` removes the BORDER as well | border cell painted by ULA, mask = `layer2` | fallback colour (== hardware `ula_en=0`) | 7103 |
| LMASK-C08 | `ula_border_2` is raster geometry, not an enable: the mode-100 border exception still fires with the ULA masked | border + opaque sprite, mask = `ula,sprites` vs `ula` | sprite wins; sprite masked ⇒ ULA wins | 7266 |
| LMASK-C10 | Masking `layer2` cancels its priority-bit promotion over sprites | L2 opaque with palette b15, sprite opaque, mask = `sprites` | sprite wins | 7220 |
| LMASK-C11 | Blend mode 110: masking `ula` zeroes the `mix_rgb` contribution | ULA+L2 opaque, priority 110, blend 00, mask = `layer2` | mixer emits L2 unchanged | 7101, 7122, 7288-7298 |
| LMASK-C12 | Blend mode 111: a masked `ula` adds nothing, ULA enabled or disabled | ULA+L2 opaque, priority 111, blend 00, mask = `layer2` | L2 unchanged both times (no "minus 5") | 7314 |

#### LMASK-C09 — the stencil 2×2 matrix (mask-ula × mask-tiles)

Enumerated in full, deliberately. VHDL zxnext.vhd:7130 takes the stencil
AND-branch only when **both** enables are set:

```vhdl
if ula_stencil_mode_2 = '1' and ula_en_2 = '1' and tm_en_2 = '1' then
   ula_final_rgb <= stencil_rgb;      -- ula_rgb and tm_rgb   (7113)
else
   ula_final_rgb <= ulatm_rgb;        -- ordinary merge       (7135)
```

and `stencil_rgb` is transparent whenever **either** input is (7112). So
masking either layer away must drop out of the AND-branch and show the
survivor — never erase it. The first cut of this feature gated stencil on
`tm_en` only; the `ula_en` half was missing, and the miss was invisible
because only one off-diagonal cell had a test. All four cells are pinned now.
Fixture for every cell: stencil on, `tm_en` on, ULA and TM both opaque, mode 000.

| ID | mask | Meaning | Expected | VHDL |
|----|------|---------|----------|------|
| LMASK-C09-00 | `all` | neither masked | AND-branch live: ULA `and` TM, per channel | 7130, 7112-7113 |
| LMASK-C09-01 | `ula` | `tiles` masked (≡ tm_en=0) | AND-branch off → ulatm merge shows the **ULA** | 7130, 7134-7135 |
| LMASK-C09-10 | `tiles` | `ula` masked (≡ ula_en=0) | AND-branch off → ulatm merge shows the **TILE**, *not* the fallback | 7130, 7134-7135 |
| LMASK-C09-11 | `layer2` | both masked | ulatm merge transparent → NR 0x4A fallback | 7214 |
| LMASK-C09-SPR | `layer2,sprites,tiles` | the mask the CLI actually builds for "everything except the ULA" | tile survives (guards against fixing only the single-layer spelling) | 7130 |

`LMASK-C09-10` and `LMASK-C09-SPR` are the discriminative rows: they **fail**
against a compositor whose stencil gate omits `ula_en` (the tile is composited
as the fallback colour) and pass once it is present. Screenshot-level twin:
`stencil-layers-tiles` (see below).

## Test Count Summary

| Category | Tests |
|----------|------:|
| TR (RGB-compare transparency)      | 19 |
| TRI (index-compare integration)    |  3 |
| FB (fallback)                      |  8 |
| PRI (6 priority modes, rows)       | 20 |
| PRI-BOUND                          |  3 |
| L2P (L2 priority promotion)        |  9 |
| BL (blend modes 110/111)           | 16 |
| UTB (ULA/TM blend)                 |  7 |
| STEN (stencil)                     |  9 |
| UBLD (ULA off and blend mode 00)   | 18 |
| SOB (sprite-over-border integ.)    |  1 |
| LINE (per-line latch)              |  5 |
| BLANK (output blanking)            |  4 |
| PAL (palette integration)          |  6 |
| RST (reset)                        |  4 |
| LMASK (host layer mask, Task 22b)  | 39 |

> The LMASK figure counts the 22 parser rows individually (GH #201 spelled
> `LMASK-P01..P08` / `LMASK-E01..E14` out); it was already the runtime count,
> because the suite always emitted 22 rows there.
| UCLIP (NR 0x1A per-line deferral + border never clipped) |  9 |
| **Total**                          |**180** |

## Open Questions (Honest)

1. ~~**`ula_blend_mode_2 = 01` `mix_top_rgb`/`mix_bot_rgb` reading.**~~
   **CLOSED 2026-09-24 (GH #201).** The VHDL has the mode-01 case as the
   `others =>` branch (lines 7163–7177) with `mix_rgb <= (others => '0')`
   and `mix_rgb_transparent <= '1'`, and the `mix_top`/`mix_bot` selection
   swaps on `tm_pixel_below_2`. The reading only *looks* inverted if
   "below" is taken to mean "lower in the output" — it does not: the flag
   names the tilemap's position relative to the ULA, so below=1 putting
   the **ULA** on top is the consistent reading, not a typo. There is no
   FPGA-team oracle to appeal to and the project rule is that the VHDL IS
   the oracle, so the question is resolved by reading it. `UB-G26-01`
   (added GH #201) now asserts the branch through the real blend mux with
   a sprite in the cascade slot between `mix_top` and `mix_bot`; note that
   `UTB-40`/`UTB-41` composite at priority 000 and never reach the mux,
   whatever their descriptions claim.

2. **`layer2_priority` in mode 110/111 with `mix_top` opaque.** Lines
   7300 and 7342 place `layer2_priority=1` as the first `if` in the
   case, so L2-promotion wins over every other branch including
   `mix_top`. This is more aggressive than the non-blend modes where
   L2-promotion only wins over layers that would otherwise be under
   L2. Worth re-confirming with the FPGA team that this is the
   intended semantics rather than a copy-paste artefact.

3. **LoRes transparency.** Lines 7106–7107 in the VHDL show a
   commented-out `lores_transparent` calculation. In the current VHDL,
   LoRes is folded into the ULA pixel path before stage 2, so the
   compositor has no separate LoRes transparent check. Worth
   verifying in the emulator that there is no orphan LoRes test
   comparing a non-existent signal.

4. **Per-line capture at exact hblank column.** The stage 0 latch
   happens at a specific column boundary. A write that lands at that
   exact column is ambiguous — VHDL simulation shows it goes to the
   next line, but a cycle-exact test may be difficult to write without
   deeper timing infrastructure. LINE-10/14 rows treat this as "next
   line" but a tighter rule may be warranted.

5. **Stencil with `lores_en=1`.** The VHDL code path for stencil gating
   is `ula_en AND tm_en AND stencil_mode`. LoRes shares the ULA
   enable, so stencil-with-lores is not separately tested. If LoRes
   were to be revived as a separate branch, stencil rows would need
   new cases.

6. **`rgb_blank_n_6` vs `rgb_blank_n`.** The blanking logic at stage 3
   uses the `_6` (pipelined 6 stages) version. We do not test that the
   blank signal is correctly delayed in lockstep with `rgb_out_6`; a
   timing drift would only show as a one-pixel edge artefact. Noted
   as a known untested edge case.

## Coverage notes (moved from the traceability matrix, GH #196)

The matrix is a generated artifact now and carries no prose of its own; it
links here instead. These notes were written alongside the rows they explain.

Created 2026-04-24 (UDIS plan closure) to host end-to-end UDIS-class rows that require a full `Emulator` fixture (NR 0x68 bit 7 ULA-disable observed at the framebuffer level, including Copper mid-frame MOVE NR 0x68,0x80). GH #256 added `PSCAN-G04-02` and Group PLRS (12 rows, all recorded in their groups above); GH #264 added Group EOF255 (12 rows, recorded above); GH #263 added Group SRST (18 rows, recorded above). Runtime: `Total:   50  Passed:   50  Failed:    0  Skipped:    0`. Each row is a live pass. Only the 2 UDIS rows are listed below. Of the other 6 live rows, `PFF-G108-01/02/03` are recorded in the parent `## Compositor` table — they are Compositor plan rows re-homed here 2026-04-28, not new rows; `PFF-G108-02b` is recorded only by sub-letter aliasing under `PFF-G108-02` (the script's `ALIASED` report); and `PFF-G108-04` + `PSCAN-VBLANK-COALESCE-01` are recorded nowhere (its `UNRECORDED` report). Both reports print on every run.

## GH #594: the full-border strip

`FBRD-01..13` (`compositor_integration_test`, group `FBRD-INT`) and `FBC-01..07`
(`full_border_test`). With the full border on, `Emulator::display_frame()` is the
640x256 framebuffer with the strip the Next's HDMI output also carries
(`VideoTiming::hdmi_window()`, `zxula_timing.vhd` `c_hdmi_*`). The strip is outside
the 320x256 window, where Layer 2, the tilemap and the sprites are clipped off
(`layer2.vhd:164-167`, `tilemap.vhd:416-419`, `sprites.vhd:1043-1067`), so it is the
ULA border pixel or the NR 0x4A fallback (`zxnext.vhd:7100-7310`):

- `FBRD-01` border colour 2: every strip row is ULA palette entry `0x10|2` and equals the framebuffer's border pixel (`zxula.vhd:418,543-553`).
- `FBRD-02` ULA off, Copper NR 0x4A split inside the window: the strip equals the framebuffer pixel on every row.
- `FBRD-03`, `FBRD-04` the same split in the top (raw line 24) and bottom (raw line 296) strip.
- `FBRD-05` every NR 0x15 priority x NR 0x68 blend x stencil x ULA enable x NR 0x14 match x tilemap enable x tiles layer mask against the real compositor (1024 combinations; the stencil needs the tilemap enabled and not masked, `zxnext.vhd:7130`).
- `FBRD-06` a loaded state decides the strip. `FBRD-07` a frame run without rendering publishes nothing.
- `FBRD-08` ULAnext format 0xFF gives the fallback (`zxula.vhd:498-502`). `FBRD-09` Timex hi-res paper 3 gives ULA palette entry `0x1C` (`zxula.vhd:419,543-553`). `FBRD-10` the host layer mask without the ULA gives the fallback.
- `FBRD-11` Timex mode x encoder: the framebuffer's border pixel of a display row, the strip and `Ula::border_argb()` agree.
- `FBRD-12` with the setting off nothing is tracked (zero cost when off): the shown picture is the plain framebuffer, switching on shows one live colour per strip row until the next frame records its own.
- `FBRD-13` each `set_full_border()` toggle advances the framebuffer generation, and on / off / on with the fallback colour changed in between and no frame run shows the new live colour.
- `FBC-01..07` the pure compose (`src/video/full_border.h`): output size, placement, the 60 Hz crop, per-row strip colour, the Pentagon window, the hidden (fast boot) picture, the interior byte for byte.

## GH #642: the border at its raster position

`BRAS-40..49` (`compositor_integration_test`, group `BRAS-INT`): a guest program writes port 0xFE
at a place the test sweeps one NOP (or one INC HL) at a time, an io observer records the bus
request edge of each write, and every pixel of the border columns is compared with an oracle
that scans the VHDL sample instants (`zxula.vhd:368-380,421-431`, `:443-448`;
`zxnext.vhd:3587-3605`), a different formulation than `border_timing::write_pos()`.

- `BRAS-40`, `BRAS-41` Next at 3.5 MHz, top border row 10, a 53-run sweep, then the same with
  6 T-states ahead (the other half cell). `BRAS-42` display row 100: strips only, paper untouched.
- `BRAS-43` a write after the row's last sample: that row keeps its colour, the next starts new.
- `BRAS-44` Next at 28 MHz, two writes a few T-states apart. `BRAS-45` Pentagon timing: the split
  is at a column that is not a multiple of 16.
- `BRAS-46` a DMA burst to port 0xFE: four writes, each at its own time in the burst
  (`zxnext.vhd:1829,1834`). `BRAS-47` a loaded state keeps row start colours and no split.
- `BRAS-50` the same DMA transfer without the prescaler, continuous and burst mode (one `execute_burst()` moves
  every byte with no clock advance between them): distinct, strictly increasing write times.
  `BRAS-51` the stress variant, 4096 alternating bytes in one continuous-mode transfer.
  `BRAS-52` a state saved from one Emulator and loaded into a fresh one returns the row start colours
  of rows 0 and 224..255 (the serialised `border_per_line` offset).
- `BRAS-49` the splits of one frame are gone in the next (the frame start re-baselines the border).
- `BRAS-48` full border on: the strip rows above the framebuffer and the left strip of a
  framebuffer row follow the splits; the in-window pixels are the framebuffer's.
