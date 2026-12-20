# VideoTiming Expansion Compliance Test Plan

VHDL-derived compliance test plan for the per-machine expansion of the
`VideoTiming` subsystem of the JNEXT ZX Spectrum Next emulator. All
expected behaviour is taken directly from the FPGA VHDL sources
(`video/zxula_timing.vhd`, cross-referenced with `video/zxula.vhd`),
not from the C++ implementation.

## Purpose

`VideoTiming` owns the raster-counter state shared by every display
subsystem (ULA, Layer 2, Sprites, Tilemap, Copper, compositor). The
VHDL `zxula_timing` block parameterises seven per-machine timing
variants — 48K 50 Hz, 48K 60 Hz, 128K 50 Hz, 128K 60 Hz, +3 50 Hz,
+3 60 Hz, and Pentagon (the 128K/+3 split is driven by `i_timing(0)`
and the 50/60 Hz split by `i_50_60`; Pentagon is a third branch of
`i_timing`) — via a process that selects `c_min_hactive`,
`c_min_vactive`, `c_max_hc`, `c_max_vc`, `c_int_h`, and `c_int_v`
from those inputs (`zxula_timing.vhd:147-312`). The current
`VideoTiming` exposes `hc_max_`/`vc_max_` for each of 48K, 128K/+3,
Pentagon, but does **not** expose the per-machine active-display
origin (`c_min_hactive`/`c_min_vactive`), does not expose the
12-cycle-prefetch ULA origin (`c_min_hactive - 12`), and does not
expose per-machine interrupt position (`c_int_h`/`c_int_v`). 60 Hz
variants are not modelled at all.

This plan defines the compliance surface for the per-machine accessors
owned by `VideoTiming`, under the VHDL-as-oracle rule in
[doc/testing/UNIT-TEST-PLAN-EXECUTION.md](UNIT-TEST-PLAN-EXECUTION.md).
Every row's expected value is a direct reading of
`zxula_timing.vhd`; a row that fails is a claim about the emulator,
never about the plan.

## Current status

**FULLY CLOSED 2026-04-28 — all 27 rows live, ZERO skips
(27/27/0/0)**. Section 7 production-scheduler wiring (G71 + G106 +
G107 + G109) landed on branch `task8-t1-videotiming` (Task 8 Wave 1).
The Emulator scheduler now reads:
  - frame-INT firing offset from `VideoTiming::frame_int_master_cycle_offset()`
    (per-machine `c_int_h` / `c_int_v`), closing G107.
  - line-INT firing offset from `VideoTiming::line_int_master_cycle_offset()`,
    which honours the VHDL `int_line_num` mapping (target=0 → c_max_vc,
    target=N → N-1) and the `cu_offset` shift at `ula_min_vactive`,
    closing G106 + G109.
  - the `Emulator::line_int_enabled_` / `line_int_value_` shadow
    fields are removed; the production state lives on
    `VideoTiming::{set_line_interrupt_enable, set_line_interrupt_target,
    set_interrupt_enable, set_cu_offset}`, closing G71.

**Earlier closure (2026-04-26)** — 22/22/0/0 sections 1-6. Plan
landed in 3 cherry-picked commits on main: `34b6710` (Branch A V1
rebase + S1+S6, 7 rows), `832551a` (Branch B display_origin +
prefetch, 6 rows), `b1bf9ce` (Branch C int_position + 60 Hz toggle,
9 rows). See task plan `doc/design/TASK-VIDEOTIMING-EXPANSION-PLAN.md`
for the per-section write-up.

### Historical opening state

The plan opens with **7 rows re-homed from**
`test/ula/ula_test.cpp` **§13 + §14** during the ULA Phase-0 closure
on 2026-04-23 (see Task `doc/design/TASK-VIDEOTIMING-EXPANSION-PLAN.md`
— the authoritative re-home manifest). Rows are labelled `VT-NN`
within this plan; the prior `S13.05`/`S13.06`/`S13.07`/`S13.08` and
`S14.01`/`S14.02`/`S14.03` IDs are preserved in the "Origin" column
for traceability.

- `VideoTiming` class exists at `src/video/timing.h:29-160` +
  `src/video/timing.cpp:1-103`; reset/init/advance/frame-done and the
  48K-flavour `DISPLAY_LEFT/TOP/W/H` display-window constants are
  live, along with test-only line-interrupt pulse counters.
- Neither per-machine display origin nor per-machine interrupt
  position is exposed. **Most rows start as `skip()` with an
  `F-VT-ACCESSOR`-class reason** and flip to live `check()` when the
  accessors land; Section 1 rows use `F-VT-MAX-REBASE` because they
  require a semantic rebase of an already-existing accessor, not the
  addition of a new one (phase ladder in
  `TASK-VIDEOTIMING-EXPANSION-PLAN.md` §Approach). See §Skip-reason
  taxonomy below for the distinction.
- No existing failing rows in `videotiming_test.cpp` (the suite does
  not yet exist; the test-plan-execution protocol requires the
  skip-scaffolded suite to materialise before any row flip).
- The Wave E pulse-counter surface already added to the class during
  the ULA plan closure (`src/video/timing.h:97-134`,
  `src/video/timing.cpp:53-94`) is **test-only dead code in
  production** — see the "Coupling with production-wiring backlog"
  section below.

#### V1 `vc_max_` semantic rebase — caller audit

User decision (2026-04-24): the implementation path for reconciling
Section 1 and Section 6 is **V1 — rebase `vc_max_` to the VHDL
`c_max_vc` semantics** (48K: 311, 128K/+3: 310, Pentagon: 319, 48K/128K
60 Hz: 263), simultaneously dropping the `-1` in `int_line_num()` so
the existing VHDL-faithful return value is preserved. The two changes
MUST land in one commit; see §Implementation coupling.

The plan does NOT add a new `c_max_vc()`-style accessor — `vc_max()`
itself is rebased. Every caller that assumed the current count-based
semantics (48K: 312, 128K/+3: 311, Pentagon: 320, 60 Hz: 264) must
therefore be audited and updated.

Current `vc_max_` writes / `vc_max()` consumers in the repo (grep of
`src/` + `test/` for `vc_max` at the time of this plan's writing):

- `src/video/timing.h:73` — the `vc_max()` getter itself (no-op under
  V1; returns the rebased value).
- `src/video/timing.h:143` — `vc_max_` member default
  (`VC_MAX_DEFAULT = 312`). V1 makes this **311** (48K `c_max_vc`).
- `src/video/timing.h:157` — `int_line_num()` returns `vc_max_ - 1`
  for target=0. V1 drops the `-1` (returns `vc_max_`).
- `src/video/timing.cpp:23` — 128K/+3 branch: `vc_max_ = 311`. V1 makes
  it **310**.
- `src/video/timing.cpp:29` — Pentagon branch: `vc_max_ = 320`. V1
  makes it **319**.
- `src/video/timing.cpp:35` — 48K branch: `vc_max_ = 312`. V1 makes it
  **311**.
- `src/video/timing.cpp:40` — ZXN_ISSUE2 branch: `vc_max_ = 311`. V1
  makes it **310** (follows 128K/+3).
- `src/video/timing.cpp:85` — `vc_ >= static_cast<uint16_t>(vc_max_)`
  frame-wrap guard. Under V1 the comparison must become `vc_ >
  static_cast<uint16_t>(vc_max_)` (strict `>`) so that the frame
  boundary still fires at `vc_ == c_max_vc + 1 == line-count`. This is
  the semantic-rebase hot-spot; getting it wrong flips frame-length
  timing.

No non-test `src/` file outside `src/video/timing.{h,cpp}` references
`vc_max` at the time of writing — the blast radius is contained to the
one file pair.

Test-side callers (not in scope for V1 src/ changes, but the future
implementer must also retarget these to preserve meaning):

- `test/ula/ula_test.cpp:1288, 1291, 1292, 1298, 1301, 1302, 1308,
  1311, 1312, 1340` — frame-length computations of the form
  `hc_max() * vc_max() / 2`. Under the current count-based semantics
  these yield 69888 / 70908 / 71680 T-states. Under V1 the expression
  must become `hc_max() * (vc_max() + 1) / 2` to preserve those
  T-state totals; leaving it unchanged will silently drop one line's
  worth of T-states per frame.

## Scope

| Area                                              | VHDL Source                                       | Section |
|---------------------------------------------------|---------------------------------------------------|---------|
| Per-machine max_hc/max_vc (frame envelope)        | `zxula_timing.vhd:147-312`                        | 1       |
| Per-machine active-display origin (hactive/vactive) | `zxula_timing.vhd:147-312`                      | 2       |
| ULA prefetch origin (`hactive - 12`) / vc reset   | `zxula_timing.vhd:423-451`                        | 3       |
| Per-machine interrupt position (`c_int_h`/`c_int_v`) | `zxula_timing.vhd:155-293`, `zxula_timing.vhd:548-557` | 4       |
| 60 Hz variant (48K / 128K / +3)                   | `zxula_timing.vhd:214-308`                        | 5       |
| Line-interrupt target mapping (`int_line_num`)    | `zxula_timing.vhd:566-570`                        | 6       |

Section 5 covers the missing 60 Hz machine variant. Section 6 is a
neighbour-expansion from VHDL: the `i_int_line` → `int_line_num`
mapping is already implemented by the pulse-counter surface
(`src/video/timing.h:152-159`) but has no deterministic row
pinning the wrap behaviour at the per-machine `c_max_vc`; it is
called out here for un-skip because the line-interrupt target
observer is the natural consumer of the per-machine `vc_max()`
accessor and should be verified against all four machines in one
sweep.

## Architecture

### Test approach

**Unit-level tests against a bare `VideoTiming` instance** are the
default. The seven re-homed rows ask purely about static per-machine
constants and the one-shot pulse conditions; they do not require a
full `Emulator` fixture and do not exercise cross-subsystem wiring.
The canonical harness pattern is:

1. Construct a fresh `VideoTiming`.
2. Call `init(MachineType::ZX48K | ZX128K | ZX_PLUS3 | PENTAGON)` —
   and, where the new 60 Hz accessor lands, a 60 Hz variant toggle.
3. Read the new accessors (`display_origin()`,
   `ula_prefetch_origin()`, `int_position()`) and compare byte-for-byte
   against the VHDL-derived constants.
4. For pulse-counter rows: drive `advance(tstates)` and read back
   `ula_int_pulse_count()` / `line_int_pulse_count()`.

The suite lives at `test/videotiming/videotiming_test.cpp` and
registers itself in `test/CMakeLists.txt` + the top-level `Makefile`
alongside `ula_test` / `ctc_test`. The scaffolding in the first
commit of this plan's execution will register 7 `skip()` rows so the
dashboard pass/fail counters stay honest. Flip to `check()` happens
only when the corresponding production accessor is committed
(1:1:1 per UNIT-TEST-PLAN-EXECUTION §4).

### Phase 0 design question — accessors on `VideoTiming` vs merged onto `Emulator`

`TASK-VIDEOTIMING-EXPANSION-PLAN.md` §Phase 0 leaves open: per-machine
origins + int-positions either (a) as lookup tables on `VideoTiming`
or (b) merged with `MachineTiming` on `Emulator`. **This plan
commits to option (a)** — `VideoTiming`-owned accessors — on three
grounds:

- `VideoTiming::init(MachineType)` already owns the per-machine
  `hc_max_`/`vc_max_` switch (`src/video/timing.cpp:17-44`). Adding a
  sibling switch for origin and int-position keeps the
  per-machine constant table in one place.
- The seven re-homed rows all ask questions that the VHDL answers
  inside `zxula_timing`; a bare `VideoTiming` instance is the minimal
  oracle.
- Option (b) is strictly weaker for unit-test isolation — it would
  require a full `Emulator` fixture in the suite for pure
  combinational queries.

Should a later refactor unify `VideoTiming` with a new
`MachineTiming` record on `Emulator`, the accessors can be forwarded
without breaking this suite. See the coupling section below for the
one case where option (b) might win.

### File layout

```
test/
  videotiming/
    videotiming_test.cpp          # Unit-level test runner (new suite)
doc/testing/
  VIDEOTIMING-TEST-PLAN-DESIGN.md # This document
doc/design/
  TASK-VIDEOTIMING-EXPANSION-PLAN.md  # 7-row re-home manifest (authoritative scope)
```

## Section 1: Per-machine frame envelope (max_hc / max_vc)

### VHDL reference

The timing process in `zxula_timing.vhd:147-312` drives
`c_max_hc`/`c_max_vc` from `i_timing` and `i_50_60`. Values:

| Machine      | `c_max_hc` | `c_max_vc` | VHDL cite                |
|--------------|-----------:|-----------:|--------------------------|
| 48K 50 Hz    | 447        | 311        | `zxula_timing.vhd:262,270` |
| 48K 60 Hz    | 447        | 263        | `zxula_timing.vhd:290,298` |
| 128K 50 Hz   | 455        | 310        | `zxula_timing.vhd:196,204` |
| +3 50 Hz     | 455        | 310        | `zxula_timing.vhd:196,204` (with `i_timing(0)='1'` selecting +3 `c_int_h`) |
| 128K 60 Hz   | 455        | 263        | `zxula_timing.vhd:230,238` |
| Pentagon     | 447        | 319        | `zxula_timing.vhd:160,168` |

The C++ `VideoTiming::hc_max()`/`vc_max()` already exist
(`src/video/timing.cpp:17-44`). `hc_max()` already returns the
VHDL-faithful `c_max_hc + 1` (448/456/448) — which is one higher than
the VHDL `c_max_hc` constant proper — and `vc_max()` currently returns
the **count-based** value (312/311/320), one higher than VHDL
`c_max_vc`. The plan pins the VHDL-faithful expected values (447,
310, 319, etc.), so both accessors need attention. **V1 rebases
`vc_max_` to hold `c_max_vc` directly**; the comparable rebase of
`hc_max_` to `c_max_hc` is not strictly required by this plan's rows
but is the companion symmetry fix. Rows VT-01..VT-03 pin the mapping
as a precondition for the remaining sections and, by virtue of the
semantic rebase, are coupled with Section 6 (see §Implementation
coupling below).

### Test cases

| # | Row ID | Origin | Test | Expected | Status |
|---|--------|--------|------|---------:|--------|
| 1 | VT-01  | new    | 48K `hc_max()` and `vc_max()` after `init(ZX48K)` | 447, 311 | skip (F-VT-MAX-REBASE) |
| 2 | VT-02  | new    | 128K `hc_max()` and `vc_max()` after `init(ZX128K)` | 455, 310 | skip (F-VT-MAX-REBASE) |
| 3 | ~~VT-03~~ | new | ~~Pentagon `hc_max()` and `vc_max()` after `init(PENTAGON)`~~ | ~~447, 319~~ | **RETIRED 2026-09-24 (GH #201)** — covered live by `VT-T51-01`; see the retirement note in § Planned rows carried over |

Rows 1-3 are justified as neighbour-expansion: they pin the
VHDL-faithful `c_max_hc`/`c_max_vc` values that the C++ `init()`
comments currently quote in count form as "448 / 456 / 448
ticks-per-line" (off-by-one in the narrative vs the VHDL `c_max_*`
convention, which is max-reached-before-wrap, not count). They are
cheap, catch future drift, and are the precondition for every
origin/int-position row that follows. They also form the coupled pair
with Section 6 — flipping these rows to `check()` requires dropping
the `-1` in `int_line_num()` in the same commit (see §Implementation
coupling).

## Section 2: Per-machine active-display origin

### VHDL reference

`c_min_hactive` / `c_min_vactive` define the top-left pixel of the
256x192 active-display window. The VHDL selects per machine (all
cites `zxula_timing.vhd`):

| Machine      | `c_min_hactive` | `c_min_vactive` | VHDL cite   |
|--------------|----------------:|----------------:|-------------|
| 48K 50 Hz    | 128             | 64              | :261, :269  |
| 48K 60 Hz    | 128             | 40              | :289, :297  |
| 128K 50 Hz   | 136             | 64              | :195, :203  |
| +3 50 Hz    | 136             | 64              | :195, :203  |
| 128K 60 Hz   | 136             | 40              | :229, :237  |
| Pentagon     | 128             | 80              | :159, :167  |

The current C++ class exposes only the 48K values as
`DISPLAY_LEFT = 128` / `DISPLAY_TOP = 64`
(`src/video/timing.h:36-37`). Pentagon's `min_vactive=80` and 128K's
`min_hactive=136` are absent. The proposed accessor is
`RasterPos VideoTiming::display_origin() const` returning
`{c_min_hactive, c_min_vactive}` for the current machine
(option (a) above). `in_display()` in
`src/video/timing.cpp:99-103` should also become machine-parameterised
as a natural follow-on, but that is not in this plan's re-home scope.

### Test cases

| # | Row ID | Origin | Test | Expected | Status |
|---|--------|--------|------|---------:|--------|
| 1 | VT-04  | S13.05 | 128K `display_origin()` after `init(ZX128K)` | hc=136, vc=64 | skip (F-VT-ACCESSOR) |
| 2 | ~~VT-05~~ | S13.06 | ~~Pentagon `display_origin()` after `init(PENTAGON)`~~ | ~~hc=128, vc=80~~ | **RETIRED 2026-09-24 (GH #201)** — covered live by `VT-T51-01`; see the retirement note in § Planned rows carried over |
| 3 | VT-06  | new    | 48K `display_origin()` after `init(ZX48K)` — symmetry baseline | hc=128, vc=64 | skip (F-VT-ACCESSOR) |

VT-06 is the symmetry partner of VT-04/05; it pins the 48K VHDL
constant (currently the class's de-facto default) so the three
50 Hz machines form a complete per-machine sweep. It is a direct
VHDL reading (`zxula_timing.vhd:261,269`), not plan invention.

## Section 3: ULA prefetch origin and vc_ula reset

### VHDL reference

The ULA fetches display data 12 pixel ticks early
(`zxula_timing.vhd:423`):

```vhdl
ula_min_hactive <= c_min_hactive - 12;
ula_max_hc <= '1' when hc = ula_min_hactive else '0';
ula_min_vactive <= '1' when vc = c_min_vactive else '0';
```

`hc_ula` resets to 0 at `ula_min_hactive`
(`zxula_timing.vhd:429-436`); `vc_ula` resets at `ula_min_vactive`
(`zxula_timing.vhd:441-451`). This 12-cycle prefetch is where
`zxula.vhd`'s `shift_reg_32` lane alignment is kicked off: the
`sload_0`/`sload_1` one-shots fire at `i_hc(3 downto 0) = X"C"` /
`X"4"` (`zxula.vhd:368-380`), and the resulting `sload` rising edge
gates the `shift_reg_32 <- shift_reg_ld` transfer at
`zxula.vhd:400, :424`. That is the behavioural coupling site; the
signal declarations for `sload_*` / `shift_reg_*` live earlier at
`zxula.vhd:147-159`. The prefetch is a constant VHDL offset
independent of machine, so all four machines must satisfy the same
`ula_min_hactive == c_min_hactive - 12` invariant.

The proposed accessor is `int VideoTiming::ula_prefetch_origin_hc()
const` returning `display_origin().hc - 12` (or equivalently the raw
`c_min_hactive - 12` value for the active machine). `vc_ula`
resetting at `c_min_vactive` is covered by `display_origin().vc`;
no new accessor is needed there.

### Test cases

| # | Row ID | Origin | Test | Expected | Status |
|---|--------|--------|------|---------:|--------|
| 1 | VT-07  | S13.07 | 48K `ula_prefetch_origin_hc()` = 128 - 12 = 116 | 116 | skip (F-VT-ACCESSOR) |
| 2 | VT-08  | new    | 128K `ula_prefetch_origin_hc()` = 136 - 12 = 124 | 124 | skip (F-VT-ACCESSOR) |

VT-08 is a neighbour-expansion of the re-homed S13.07 row: the
VHDL applies the `-12` offset to every machine (constant appears
literally at `zxula_timing.vhd:423`), so a per-machine sweep is
the honest VHDL reading. Both rows check a single arithmetic
relation (`display_origin().hc - 12`) against the accessor,
catching future drift should someone hard-code `116`.

## Section 4: Per-machine interrupt position

### VHDL reference

`c_int_h` / `c_int_v` define the `(hc, vc)` at which the per-frame
ULA interrupt pulse fires (`zxula_timing.vhd:548-557`):

```vhdl
if (i_inten_ula_n = '0') and (hc = c_int_h) and (vc = c_int_v) then
   int_ula <= '1';
else
   int_ula <= '0';
end if;
```

Values, read directly from the timing process:

| Machine      | `c_int_h` (expression)      | `c_int_h` (value) | `c_int_v` | VHDL cite    |
|--------------|------------------------------|------------------:|----------:|--------------|
| 48K 50 Hz    | `128 + 0 - 12`               | 116               | 0         | :257, :265   |
| 48K 60 Hz    | `128 + 0 - 12`               | 116               | 0         | :285, :293   |
| 128K 50 Hz   | `136 + 4 - 12`               | 128               | 1         | :187, :199   |
| +3 50 Hz     | `136 + 2 - 12`               | 126               | 1         | :189, :199   |
| 128K 60 Hz   | `136 + 4 - 12` (128K)        | 128               | 0         | :221, :233   |
| +3 60 Hz     | `136 + 2 - 12` (+3)          | 126               | 0         | :223, :233   |
| Pentagon     | `448 + 3 - 12`               | 439               | 319       | :155, :163   |

Proposed accessor: `RasterPos VideoTiming::int_position() const`
returning `{c_int_h, c_int_v}` for the current machine. Note the
`-12` relative shift: VHDL references `c_int_h` in the same
`hc`-domain as `c_min_hactive` (both come from the shared `hc`
counter, not `hc_ula`). The emulator's existing scheduler asks the
"where does the IRQ fire" question via local fields on `Emulator`
(`emulator.cpp:2138, :2154` per the 2026-04-23 prompt backlog
annotation), so un-skipping VT-10..VT-12 requires Phase 1 scaffold
plus the scheduler remaining the sole production consumer — the
accessor is an observation surface, not a behaviour change.

### Test cases

| # | Row ID | Origin | Test | Expected | Status |
|---|--------|--------|------|---------:|--------|
| 1 | VT-10  | S14.01 | 48K `int_position()` after `init(ZX48K)` | hc=116, vc=0 | skip (F-VT-ACCESSOR) |
| 2 | VT-11  | S14.02 | 128K `int_position()` after `init(ZX128K)` | hc=128, vc=1 | skip (F-VT-ACCESSOR) |
| 3 | ~~VT-12~~ | S14.03 | ~~Pentagon `int_position()` after `init(PENTAGON)`~~ | ~~hc=439, vc=319~~ | **RETIRED 2026-09-24 (GH #201)** — covered live by `VT-T51-01`; see the retirement note in § Planned rows carried over |
| 4 | VT-13  | new    | +3 `int_position()` after `init(ZX_PLUS3)` — VHDL `i_timing(0)='1'` selects the 126 variant | hc=126, vc=1 | skip (F-VT-ACCESSOR) |

VT-13 is the VHDL-justified neighbour of VT-11: the same
`zxula_timing.vhd:186-190` block distinguishes 128K (`c_int_h=128`)
from +3 (`c_int_h=126`). A plan that tests 128K but skips +3
silently claims these machines are equivalent — they are not. The
corresponding 60 Hz split (`zxula_timing.vhd:220-224` distinguishes
128K-60Hz `c_int_h=128` from +3-60Hz `c_int_h=126`) is covered by
row VT-17b in Section 5 below.

## Section 5: 60 Hz variant

### VHDL reference

`i_50_60 = '1'` selects the 60 Hz variant
(`zxula_timing.vhd:214-248, :280-308`). Constants differ in
vertical dimension + vertical-int position + (for 128K/+3) `c_int_h`:

| Machine         | `c_max_vc` | `c_min_vactive` | `c_int_h` | `c_int_v` | VHDL cite              |
|-----------------|-----------:|----------------:|----------:|----------:|------------------------|
| 48K 60 Hz       | 263        | 40              | 116       | 0         | :298, :297, :285, :293 |
| 128K 60 Hz      | 263        | 40              | 128       | 0         | :238, :237, :221, :233 |
| +3 60 Hz        | 263        | 40              | 126       | 0         | :238, :237, :223, :233 |

`c_max_hc` at 60 Hz matches the 50 Hz machine. `c_int_h` also matches
the 50 Hz machine **per-machine** (48K 50 Hz and 48K 60 Hz both 116;
128K 50 Hz and 128K 60 Hz both 128; +3 50 Hz and +3 60 Hz both 126) —
the 128K/+3 split on `c_int_h` is present on both refresh rates.
Frame length is `(c_max_hc+1) * (c_max_vc+1) / 2` T-states:

- 48K 60 Hz: `448 * 264 / 2 = 59_136` T-states.
- 128K 60 Hz: `456 * 264 / 2 = 60_192` T-states.
- +3 60 Hz:   `456 * 264 / 2 = 60_192` T-states (same `c_max_hc` as 128K).

(ULA plan §13 Row 8 quotes 59_136 for 48K 60 Hz —
`ULA-VIDEO-TEST-PLAN-DESIGN.md:644`. That row is now re-homed here as
VT-14.)

No 60 Hz machine enum / accessor exists in `VideoTiming` today; Phase
1 of `TASK-VIDEOTIMING-EXPANSION-PLAN.md` calls for a 60 Hz toggle
(either a new enum variant or a `set_refresh_60hz(bool)` switch).
Row VT-15 is the 128K 60 Hz symmetry partner; VT-17b covers the
+3 60 Hz `c_int_h=126` split. All are direct VHDL readings, not plan
invention.

### Test cases

| # | Row ID | Origin | Test | Expected | Status |
|---|--------|--------|------|---------:|--------|
| 1 | VT-14  | S13.08 | 48K 60 Hz: `vc_max()=263`, frame length = 448 * 264 / 2 = 59_136 T-states | vc_max=263; 59_136 | skip (F-VT-ACCESSOR) |
| 2 | VT-15  | new    | 128K 60 Hz: `vc_max()=263`, frame length = 456 * 264 / 2 = 60_192 T-states | vc_max=263; 60_192 | skip (F-VT-ACCESSOR) |
| 3 | VT-16  | new    | 60 Hz `display_origin().vc` = 40 (VHDL `c_min_vactive`) for both 48K/128K 60 Hz | vc=40 | skip (F-VT-ACCESSOR) |
| 4 | VT-17  | new    | 60 Hz `int_position().vc` = 0 for both 48K 60 Hz and 128K 60 Hz | vc=0 | skip (F-VT-ACCESSOR) |
| 5 | VT-17b | new    | +3 60 Hz `int_position().hc` = 126 (VHDL `i_timing(0)='1'` selects 136+2-12, `zxula_timing.vhd:223`) vs 128K 60 Hz = 128 (`zxula_timing.vhd:221`) | +3-60Hz hc=126; 128K-60Hz hc=128 | skip (F-VT-ACCESSOR) |

Frame-length rows use `advance(1)` stepping and observe
`frame_complete()` to confirm the wrap at the expected T-state
count, which is the existing observation pattern in the current
`VideoTiming` class (`src/video/timing.cpp:85-93`).

VT-17b is the 60 Hz symmetry partner of VT-13 (+3 50 Hz). The VHDL at
`zxula_timing.vhd:220-224` makes exactly the same 128K-vs-+3
distinction on `c_int_h` at 60 Hz as the 50 Hz branch at
`zxula_timing.vhd:186-190` does; skipping it silently claims the 60 Hz
variants are 128K/+3-equivalent — they are not.

## Section 6: Line-interrupt target mapping

### VHDL reference

The line-interrupt target register (`i_int_line`) is mapped to the
comparison value (`zxula_timing.vhd:566-570`):

```vhdl
if i_int_line = 0 then
   int_line_num <= c_max_vc;
else
   int_line_num <= unsigned(i_int_line) - 1;
end if;
```

The pulse fires on the clock tick where `hc_ula = 255` and
`cvc = int_line_num` (`zxula_timing.vhd:577`). The current C++ at
`src/video/timing.h:155-158` computes `vc_max() - 1` for target=0,
which **correctly yields `c_max_vc`** (311/310/319) under the current
count-based `vc_max_` semantics (312/311/320). The existing code is
VHDL-correct as written — this is **not** a bug-witness row.

The coupling surfaces because V1 rebases `vc_max_` to hold `c_max_vc`
directly (see Section 1 and §Implementation coupling). When that
rebase lands, the `-1` in `int_line_num()` MUST be dropped in the
**same commit** to preserve the existing VHDL-faithful return value.
Section 1 rows (which assert `vc_max() == 311/310/319`) and Section 6
rows (which assert `int_line_num() == 311/310/319` for target=0) are
therefore coupled — they flip to `check()` together or not at all.
Flipping one set without the other produces either an all-off-by-one
Section 1 table or an all-off-by-one Section 6 table.

### Test cases

| # | Row ID | Origin | Test | Expected | Status |
|---|--------|--------|------|---------:|--------|
| 1 | VT-18  | new    | 48K: target=0 → `int_line_num() == c_max_vc == 311` | 311 | skip (F-VT-MAX-REBASE) |
| 2 | VT-19  | new    | 128K: target=0 → `int_line_num() == 310` | 310 | skip (F-VT-MAX-REBASE) |
| 3 | VT-21  | new    | Any machine: target=10 → `int_line_num() == 9` | 9 | skip (F-VT-ACCESSOR) |

Rows VT-18, VT-19, and VT-21 are justified from VHDL: the plan
needs at least one row pinning the target=0 special case per
machine (the mapping depends on `c_max_vc`, which is
per-machine). VT-21 pins the non-zero branch of the VHDL `if`.

**Coupling reminder:** these rows share an implementation commit with
Section 1 (V1 rebase). The current C++ at `src/video/timing.h:157`
(`return static_cast<uint16_t>(vc_max_ - 1)`) is correct today because
`vc_max_` holds the count value 312/311/320. V1 rebases `vc_max_` to
hold `c_max_vc` (311/310/319) and drops the `-1` in the same commit.
Expected values here (311/310/9) are the VHDL-faithful answers and
hold under both pre- and post-rebase code — they are the invariant.
The only wrong thing to do is to land V1 in Section 1 without dropping
the `-1` (rows here flip to FAIL) or drop the `-1` without the rebase
(rows here flip to FAIL in a different way). See §Implementation
coupling.

## Section 7: Production scheduler wiring (G106 / G107 / G109)

### VHDL reference

`zxula_timing.vhd:563-583` defines the per-frame line-interrupt:
`int_line_num <= c_max_vc when i_int_line=0 else unsigned(i_int_line)-1;`
pulse on `(hc_ula = 255) and (cvc = int_line_num)`. `cvc` is
offset-adjusted Copper VC, reloaded from `'0' & i_cu_offset` at
`zxula_timing.vhd:455-466` (NR 0x64). Per-machine frame-INT position
comes from `c_int_h`/`c_int_v` per machine (Section 4).

The existing scheduler at `src/core/emulator.cpp:2540-2550` schedules
`frame_cycle + line_int_value_ * master_cycles_per_line` with **no**
target-wrap transform and **no** `cu_offset` adjustment. The helper
`VideoTiming::int_line_num()` exists at `src/video/timing.h:178-186`
but is never read by the scheduler. The frame-INT scheduler at
`src/core/emulator.cpp:2523` uses `tstates_per_line * 8` machine-blind,
ignoring the per-machine `c_int_h`/`c_int_v` exposed by Section 4's
`VideoTiming::int_position()`.

This Section pins three user-visible bugs from
`doc/issues/KNOWN-FUNCTIONALITY-GAPS-AND-PLAN.md`:

- **G106** — line-int fires one full line late; target=0 silently
  misfires at frame top instead of `c_max_vc` (last line). Reframes
  G71.
- **G107** — Pentagon/+3 frame-INT off-position by ≤1 line;
  T-state-counted demos misalign on non-48K machines.
- **G109** — NR 0x64 ≠ 0 + line-IRQ raster split misaligned (Copper
  internal compares are correct; the line-int comparator is not).

### Test cases

| # | Row ID | Test                                                                                           | Expected                                       | Status                |
|---|--------|------------------------------------------------------------------------------------------------|-----------------------------------------------:|-----------------------|
| 1 | VT-22  | 48K target=10: line-int fires at `cvc=9, hc_ula=255` (zxula_timing.vhd:563-583)                | One pulse at vc=73 (= min_vactive+9, cu_offset=0) | live (G106 closed)    |
| 2 | VT-23  | 48K target=0: line-int fires at `cvc=c_max_vc=311, hc_ula=255` (zxula_timing.vhd:566-570)      | One pulse per frame (at vc=63, cvc=311)        | live (G106 closed)    |
| 3 | VT-24  | 128K frame-INT fires at `(hc=128, vc=1)` per `c_int_h`/`c_int_v` (zxula_timing.vhd:187,199)    | `frame_int_master_cycle_offset()` == 2336      | live (G107 closed)    |
| 4 | VT-25  | NR 0x64 = 5 → line-int compare uses `cvc` offset-adjusted, not raw `vc` (zxula_timing.vhd:577) | One pulse at vc=68 (cvc=9, min_vactive=64)     | live (G109 closed)    |
| 5 | VT-26  | Once G106 + G107 land per VT-22..VT-24, `Emulator::line_int_enabled_` / `line_int_value_` MUST be removed; VideoTiming becomes the single source of truth for line-int enable + 9-bit target (`zxula_timing.vhd:563-583`) | `line_int_enabled_/value_` removed from `src/core/emulator.{cpp,h}`; round-trip enable + target through `VideoTiming::{set_,_}line_interrupt_*` API; `int_line_num(0x123) == 0x122` | live (G71 closed)     |

VT-22 and VT-23 are paired — VT-22 pins the off-by-one
(`target-1` mapping); VT-23 pins the wrap (`target=0 → c_max_vc`).
Both fail today with the un-transformed `line_int_value_ *
master_cycles_per_line` arithmetic at
`src/core/emulator.cpp:2540-2550`.

VT-24 promotes the existing `VideoTiming::int_position()` accessor
(landed via VT-10..VT-13) into the scheduler hot path. Phase 1 of
this Section is the production-wiring refactor described in §Coupling
with VideoTiming production-wiring backlog. It is the narrow,
user-visible-bug-driven version of the "academic cleanup" deferred
there — G107 elevates it to High user impact.

VT-25 pins the Copper-offset coupling: the same scheduler that
consumes `int_line_num()` must read the `cu_offset` Copper register
(NR 0x64, currently not exposed to `VideoTiming`). Adding a
`VideoTiming::set_cu_offset(uint16_t)` accessor — and threading the
NR 0x64 write-handler at `src/core/emulator.cpp` (TBD — currently the
NR-dispatch table for 0x64 stores raw byte) — is the unblock.

### Skip-reason taxonomy extension — CLOSED 2026-04-28

All four reason codes below are CLOSED as of branch
`task8-t1-videotiming` (Task 8 Wave 1). The single-commit
production-wiring refactor described in §Coupling landed exactly as
the plan predicted; the rows flipped from skip → live `check()`
together. Retained here as historical record.

| Reason code        | Semantics                                                                                                  | Rows  | Closure |
|--------------------|------------------------------------------------------------------------------------------------------------|-------|---------|
| `F-G106-LINEINT`   | Line-int scheduler refactor: target-1 mapping + target=0 wrap + scheduler reads `int_line_num()`.          | VT-22, VT-23 | landed |
| `F-G107-FRAMEINT`  | Frame-int scheduler reads per-machine `int_position()` instead of machine-blind `tstates_per_line * 8`.    | VT-24 | landed |
| `F-G109-CUOFFSET`  | Add `set_cu_offset(uint8_t)` to `VideoTiming` + thread NR 0x64 write-handler; line-int compare uses `cvc`.| VT-25 | landed |
| `G-VT-CLEANUP`     | Walkback row: drop `Emulator::line_int_enabled_/_value_` shadow fields; VideoTiming becomes single source of truth. Class `G` per UNIT-TEST-PLAN-EXECUTION.md taxonomy. | VT-26 | landed |

## Implementation coupling — Section 1 ↔ Section 6 (V1 rebase)

> **BLOCKING CALLOUT for future implementers.** Section 1 rows
> (VT-01..VT-03) and Section 6 rows (VT-18..VT-19) **MUST flip to
> `check()` in a single implementation commit**. They cannot be
> un-skipped independently. Row VT-21 (target=10 → 9) is the only
> Section 6 row that is decoupled from the rebase.

The mechanism:

1. Current `src/video/timing.cpp:23,29,35,40` sets `vc_max_` to
   **count** values: 128K/+3 → 311, Pentagon → 320, 48K (default) →
   312, ZXN_ISSUE2 → 311.
2. Current `src/video/timing.h:155-158` returns `vc_max_ - 1` for
   target=0, yielding 310/319/311/310 — equal to VHDL `c_max_vc` per
   machine.
3. **User decision (V1):** rebase `vc_max_` to hold `c_max_vc`
   directly. New init values: 128K/+3 → 310, Pentagon → 319, 48K →
   311, ZXN_ISSUE2 → 310 — the VHDL-faithful table used by Section 1
   expected column.
4. Simultaneously drop the `-1` in `int_line_num()`: it becomes
   `return static_cast<uint16_t>(vc_max_);` for target=0.
5. Also adjust `src/video/timing.cpp:85` from
   `vc_ >= static_cast<uint16_t>(vc_max_)` to
   `vc_ > static_cast<uint16_t>(vc_max_)` (strict `>`) so the frame
   wrap still fires at line `c_max_vc + 1`. Equivalent alternative:
   keep `>=` and change the trigger to `vc_max_ + 1`; pick whichever
   reads more clearly against the VHDL.
6. Audit all other callers of `vc_max()` / `vc_max_` per the list in
   §Current status §V1 `vc_max_` semantic rebase — caller audit.

If step 3 lands without step 4, Section 6 rows (VT-18..VT-19) will FAIL
(they'll see `c_max_vc - 1`). If step 4 lands without step 3, Section 1
AND Section 6 rows will FAIL (they'll see the count values, because
`int_line_num()` now returns raw `vc_max_` and the storage still holds
the count). The only correct un-skip is the joint commit.

The companion symmetry fix for `hc_max_` (current code returns 448 /
456 / 448 — one higher than VHDL `c_max_hc`) is **not** in V1's scope
per user decision; Section 1 expected values for `hc_max()` remain
447 / 455 / 447 (VHDL-faithful), which means V1 must also rebase
`hc_max_` alongside `vc_max_` OR the plan must be revisited. Reading
the user's decision strictly as "rebase `vc_max_`", the `hc_max_`
rebase is the analogous follow-on; implementers should either do both
together (simplest) or split the commit cleanly (vc_max_ first,
hc_max_ second — each commit still VHDL-faithful, Section 1 rows can
then flip in two phases: VT-01..VT-03 vc_max column lands with the
vc_max rebase, hc_max column with the hc_max rebase).

## Skip-reason taxonomy

| Reason code            | Semantics                                                                                  | Rows                                |
|------------------------|--------------------------------------------------------------------------------------------|-------------------------------------|
| `F-VT-ACCESSOR`        | New accessor must be added; row flips when accessor lands. No existing-caller audit.       | VT-04..VT-17, VT-17b, VT-21         |
| `F-VT-MAX-REBASE`    | Semantic rebase of an **existing** accessor (and possibly its storage). Requires caller audit in `src/` + `test/` and the coupled-commit constraint described in §Implementation coupling. | VT-01..VT-03, VT-18..VT-19          |

Both codes are class-`F` per UNIT-TEST-PLAN-EXECUTION §Skip taxonomy:
"real TODO blocked on emulator change". The suffix distinguishes
*add-a-new-getter* (F-VT-ACCESSOR, low-risk, single-file) from
*change-what-an-existing-getter-returns* (F-VT-MAX-REBASE, caller
audit required, multi-file blast radius). Future subsystem plans may
want to adopt the same two-level suffix convention for clarity.

## Coupling with VideoTiming production-wiring backlog

`.prompts/2026-04-23.md` entry "VideoTiming pulse-counter production
wiring" (annotated "purely academic, no user-visible impact")
describes a ~60-line architectural refactor: drop the local
`line_int_enabled_`/`line_int_value_` fields on `Emulator`
(`emulator.cpp:2138, :2154`) and route the scheduler through
`VideoTiming` so the existing test-only pulse counters
(`src/video/timing.h:116-134`) become the single source of truth.

Two scenarios:

1. **Production-wiring refactor lands first.** The
   `VideoTiming::int_position()` accessor added in this plan becomes
   the natural consumer: the scheduler asks `videotiming_.next_int_pos()`
   each line. This plan's phase 1 scaffold slots in as a free
   pre-condition of the refactor.
2. **This plan lands first.** The accessors are added but read only
   by the unit test. The scheduler continues to consume local
   `Emulator` fields. A later wave merges the two state stores.

The decision criterion when a future session picks this up:

- If the session also closes the production-wiring backlog, **merge
  the two plan docs** — the accessor design and the scheduler
  refactor share a single set of regression risks (interrupt cadence,
  screenshot-test sensitivity).
- If the session closes only this plan, keep it separate. The
  accessors are pure observation, do not touch the hot path, and do
  not threaten screenshot-test interrupt cadence.

The pulse counters already present on the class
(`src/video/timing.h:97-134`, added during ULA Wave E, 2026-04-23)
are **not in this plan's scope**. They are covered by the
walked-back `S14.04/05/06` rows (now `// G:` source comments in
`test/ula/ula_test.cpp` post-ULA Phase-4 amendments); resurrecting
them is the production-wiring refactor's job.

## Nominal test count summary

| Section | Area                                | Rows |
|---------|-------------------------------------|-----:|
| 1       | Per-machine frame envelope          | 3    |
| 2       | Per-machine active-display origin   | 3    |
| 3       | ULA prefetch origin                 | 2    |
| 4       | Per-machine interrupt position      | 4    |
| 5       | 60 Hz variant                       | 5    |
| 6       | Line-interrupt target mapping       | 3    |
| 7       | Production scheduler wiring (G106/G107/G109) | 4 |
|         | **Total**                           | **24** |

Of these 20 rows, **7 are the direct re-homes** from ULA §13+§14
(VT-04, VT-05, VT-07, VT-10, VT-11, VT-12, VT-14 — mapped from
S13.05/06/07/08 + S14.01/02/03). The remaining **13 rows** are
VHDL-justified neighbour expansions, all citing lines the author read
during plan authoring:

- 3 (VT-01..03): per-machine `hc_max`/`vc_max` readback, the
  precondition for every other row. `F-VT-MAX-REBASE` reason.
- 1 (VT-06): 48K `display_origin()` symmetry partner of VT-04/05.
- 1 (VT-08): 128K ULA prefetch origin, neighbour-expansion of
  the re-homed VT-07.
- 1 (VT-13): +3 50 Hz `int_position()` — VHDL-distinct from 128K
  50 Hz, must be tested separately.
- 4 (VT-15..17, VT-17b): 128K 60 Hz frame length, 60 Hz
  `display_origin().vc`, 60 Hz `int_position().vc`, and +3 60 Hz
  `int_position().hc` (VHDL 128K/+3 split is present at 60 Hz too) —
  VHDL provides the 60 Hz branch, so the re-homed VT-14 row implicitly
  requires its sweep.
- 3 (VT-18, VT-19, VT-21): line-interrupt target mapping — VT-18
  and VT-19 share the `F-VT-MAX-REBASE` coupled-commit constraint
  per §Implementation coupling.

## Open questions

1. **Phase 0 design.** This plan commits to option (a) —
   per-machine accessors on `VideoTiming` — per the rationale in
   §Architecture. If the user prefers option (b) (merged
   `MachineTiming` record on `Emulator`), the rows still hold but
   the calling convention changes. **Recommended: ratify option (a)
   before Phase 1 scaffold.**
2. **60 Hz machine representation.** The plan assumes Phase 1 adds
   either a new `MachineType` enum variant (e.g., `ZX48K_60HZ`) or a
   `set_refresh_60hz(bool)` switch on `VideoTiming`. Which one?
   The VHDL `i_50_60` input is a runtime signal, so the switch form
   is more VHDL-faithful; an enum variant is more C++-idiomatic.
   Sub-question: how does `ZXN_ISSUE2` (Next machine) select 60 Hz?
   Current `init()` hard-codes it to 128K 50 Hz parameters
   (`src/video/timing.cpp:37-41`).
3. **`vc_max_` semantics. RESOLVED 2026-04-24 — V1 (VHDL-faithful
   rebase).** The C++ `vc_max_` currently holds count values
   (312/311/320) and `int_line_num()` uses `vc_max_ - 1` for target=0.
   That arithmetic yields the VHDL `c_max_vc` correctly — so existing
   code is behaviourally VHDL-faithful, just semantically-count. User
   picked V1: **rebase `vc_max_` to hold `c_max_vc`** (311/310/319)
   and drop the `-1` in `int_line_num()` in the same commit. See
   §Implementation coupling for the full checklist. The `hc_max_`
   symmetry fix is the obvious companion (current `hc_max_` = count,
   448/456/448; VHDL `c_max_hc` = 447/455/447); do both together for
   symmetry unless intentionally splitting.
4. **Merge with the production-wiring backlog.** See coupling
   section. User to decide at session-pick-up time.
5. **`in_display()` per-machine**. The current
   `VideoTiming::in_display()` (`src/video/timing.cpp:99-103`)
   hard-codes 48K constants. A per-machine variant is a natural
   follow-on of Section 2 but is **not** in this plan's re-home
   scope; tag as a post-closure amendment candidate.

## Implementation notes

### Accessor surface summary (proposed)

| Accessor                                       | Returns                        | VHDL source       |
|-----------------------------------------------|--------------------------------|-------------------|
| `int VideoTiming::hc_max() const` (exists; V1-rebase candidate†) | `c_max_hc` per machine         | :160/196/230/262/290 |
| `int VideoTiming::vc_max() const` (exists; **V1-rebase required**†) | `c_max_vc` per machine         | :168/204/238/270/298 |
| `RasterPos VideoTiming::display_origin() const` (new) | `{c_min_hactive, c_min_vactive}` | :159/167/195/203/229/237/261/269/289/297 |
| `int VideoTiming::ula_prefetch_origin_hc() const` (new) | `c_min_hactive - 12`     | :423              |
| `RasterPos VideoTiming::int_position() const` (new) | `{c_int_h, c_int_v}`        | :155/163/187/189/199/221/223/233/257/265/285/293 |
| `uint16_t VideoTiming::int_line_num() const` (exists; private; **coupled with V1**†) | per-machine target mapping | :566-570 |

† **V1 rebase** — these accessors exist today but return values under
a **count-based** convention (48K: `hc_max()=448`, `vc_max()=312`).
V1 rebases the storage fields to VHDL `c_max_*` directly (447/311) and
drops the `-1` in `int_line_num()` in the same commit. Rows flip to
`check()` only when all three changes land together (see
§Implementation coupling). Until then, Section 1 + Section 6
`F-VT-MAX-REBASE` rows stay skipped.

The last entry exists but is `private` in
`src/video/timing.h:155-159`. Section 6 rows require either making
it `public` or adding a narrow friend-style observer accessor such as
`uint16_t VideoTiming::line_interrupt_num() const { return int_line_num(); }`.
Phase 1 author's discretion; the rows are neutral to the naming
choice.

### Priority of test sections

1. **Critical** (blocks 7 re-homed rows from ULA plan): Sections 2,
   3, 4, 5.
2. **High** (invariant scaffolding that the above rely on):
   Section 1.
3. **Medium** (VHDL-oracle witness for pre-existing code):
   Section 6.

### Relationship to existing suites

- `test/ula/ula_test.cpp` §13+§14 — the 7 rows here originated as
  skips there. Once this suite's rows un-skip, the ULA rows stay as
  `// RE-HOME:` source-comment pointers (no duplicate coverage).
- `test/ula/ula_integration_test.cpp` — full-Emulator fixture,
  unrelated; no overlap.
- `test/ctc/ctc_test.cpp` line-interrupt rows (ULA-INT-04/06 per
  `CTC-INTERRUPTS-TEST-PLAN-DESIGN.md` §Current status) already
  consume line-interrupt state; those rows live in the CTC plan and
  do not move here. If the production-wiring refactor lands and the
  scheduler routes through `VideoTiming`, the CTC plan's ULA-INT
  rows may flip to depend on the accessors defined here — track as a
  post-coupling amendment.

## Section 10 — Task 51: init_timing() (tim_sel axis) + Pentagon block (2026-07-14)

The VHDL keys every `c_*` constant on the TIMING axis (`i_timing`,
`zxula_timing.vhd:147-280`), fed from `eff_nr_03_machine_timing`
(`zxnext.vhd:6694-6703`). Task 51 adds `VideoTiming::init_timing(
MachineTimingMode, refresh_60hz)` as the tim_sel entry point (the
MachineType `init()` now delegates through
`default_machine_timing_for()`), restores the Pentagon block lost with
the standalone Pentagon machine type (Wave 0.3), and re-pushes all
timing surfaces at the frame-edge NR 0x03 commit.

| Row | Asserts | VHDL |
|---|---|---|
| VT-T51-01 | Pentagon constants: hc_max 447, vc_max 319, display (128,80), INT (439,319) | zxula_timing.vhd:155,159,160,163,167,168 |
| VT-T51-02 | init(MachineType) == init_timing(default_machine_timing_for(type)) for all 4 types | delegation equivalence |
| VT-T51-03 | 60 Hz override honoured on 128K, ignored on Pentagon (block outside i_50_60 split) | zxula_timing.vhd:214-308 vs :150-168 |

The end-to-end frame-edge re-push row (T51-INT-01) lives in
`test/contention/contention_test.cpp` beside D3-CONTENTION-04 (same
fixture and commit seam); see CONTENTION-TEST-PLAN-DESIGN.md.

Mutation-tested: breaking the Pentagon `min_vactive` turns VT-T51-01
red; removing the Pentagon 60 Hz exemption turns VT-T51-03 red;
disabling the frame-edge re-push turns T51-INT-01 red.

## Section 11 — Task 56: runtime NR 0x05 bit-2 (nr_05_5060) 50/60 Hz commit (2026-07-14)

The 50/60 Hz selection is frame-edge-latched exactly like tim_sel:
`zxnext.vhd:6697-6700` latches `eff_nr_05_5060 <= nr_05_5060` at
`video_frame_sync = '1'` (comment at :6692 — "changes to video timing
occur during vsync"); :6720 feeds it to `zxula_timing`'s `i_50_60`. The
pending FF (`zxnext.vhd:5834-5842`) is Pentagon-forced to '0'
continuously (:5835-5836), else written from NR 0x05 bit 2, else
toggled by the F3 hotkey (which in jnext routes through
`nextreg().write(0x05, ..)` — same path). Task 56 makes
`repush_video_timing_from_machine_timing()` derive `refresh_60hz` from
the NR 0x05 cache bit 2 (the pending-FF model) and triggers the re-push
from `begin_new_frame()` when the pending value differs from the
effective one. Full-Emulator tier (ZX128K fixture, NR writes via the
real port path).

| Row | Asserts | VHDL |
|---|---|---|
| VT-T56-01 | Runtime NR 0x05 bit-2 write (50→60 Hz): deferred until run_frame, then vc_max 310→263, display origin vc 64→40, INT (128,1)→(128,0) | zxnext.vhd:6697-6700; zxula_timing.vhd:233,237,238 |
| VT-T56-02 | Reverse (60→50 Hz): deferred, then vc_max 263→310, INT back to (128,1) | zxnext.vhd:6697-6700; zxula_timing.vhd:199,203,204 |
| VT-T56-03 | Pentagon entry clears the pending FF: 128K@60Hz → Pentagon (50 Hz) → back to 128K at 50 Hz — 60 Hz does not resurrect | zxnext.vhd:5835-5836; zxula_timing.vhd:150-168 |
| VT-T56-04 | save/load round-trips 60 Hz: snapshot at 60 Hz restores vc_max=263 / INT vc=0 into a fresh 50 Hz emulator | zxnext.vhd:6697-6700 |

The combined-axis end-to-end row (T56-INT-01: NR 0x03 tim_sel + NR 0x05
bit 2 written in the same frame, committed together at one frame edge)
lives in `test/contention/contention_test.cpp` beside T51-INT-01; see
CONTENTION-TEST-PLAN-DESIGN.md.

Mutation-tested (2026-07-14): (A) reverting the repush derive to
"preserve current refresh_60hz()" turns VT-T56-01..04 AND T56-INT-01
red; (B) dropping the `pend_60hz != refresh_60hz()` trigger term in
begin_new_frame() turns VT-T56-01..04 red (T56-INT-01 survives B by
design — its simultaneous tim change fires the re-push; the trigger
term is discriminated by the VT rows).

## GH #257 append — line interrupt and NR 0x1E/0x1F on the hc_ula line

The line-interrupt pulse fires when `hc_ula == 255` on the line whose `cvc`
is `int_line_num` (`zxula_timing.vhd:560-583`), and `cvc` — which NR 0x1E/0x1F
read back (`zxnext.vhd:5982-5986`) — steps on the same registered `ula_max_hc`
pulse that zeroes `hc_ula` (`:423-436`, `:457-470`), i.e. at raw hc
`c_min_hactive - 11`. jnext anchored both at raw hc 0 of the line: the pulse
~380 pixels early, the readback ~125 early. That put a line-interrupt
handler's writes on the line BEFORE the one they land on in hardware, and was
the only reason the tilemap's start-of-line latch looked right for GH #16.

| ID | Test | Expected | VHDL file:line |
|----|------|----------|----------------|
| VT-GH257-01 | Next: `line_int_master_cycle_offset()`, target 208 | raw line (207+64) mod 311 = 271, raw hc 125+255 = 380: `(271*456+380)*4` = 495824 | zxula_timing.vhd:423-436,566-570,577 |
| VT-GH257-02 | 48K timing, target 208 | raw (271, 117+255 = 372): `(271*448+372)*4` = 487120 | zxula_timing.vhd:257-270,423-436,577 |
| VT-GH257-03 | Pentagon timing, target 208 | raw ((207+80) mod 320 = 287, 372): `(287*448+372)*4` = 515792 | zxula_timing.vhd:155-168,423-436,577 |
| VT-GH257-04 | Next, target 0 (`int_line_num = c_max_vc = 310`) | raw ((310+64) mod 311 = 63, 380): `(63*456+380)*4` = 116432 | zxula_timing.vhd:566-570,577 |
| VT-GH257-05 | Full `Emulator`: the target-208 line interrupt is raised in the instruction that crosses master cycle 495824, not the one crossing raw hc 0 of line 271 | fire count 0 → 1 in a step `(before, after]` containing 495824 | zxula_timing.vhd:423-436,577; zxnext.vhd:6752-6758 |
| VT-GH257-06 | Full `Emulator`: NR 0x1E/0x1F on raw line 64, clock advanced to the exact master cycle | 310 at raw hc 0 and at cycle 499 (still raw line 63's cvc), 0 from cycle 500 (raw hc 125) | zxula_timing.vhd:423-436,457-470; zxnext.vhd:5982-5986 |

`RO-06` (nextreg_integration_test) was re-pinned by the same change: at the
exact frame start (raw vc 0, raw hc 0) `cvc` still holds raw line 310's value,
`(310-64) mod 311 = 246`, not 247.

## GH #265 append — NR 0x1E/0x1F sampled at the IN's I/O cycle

An IN from port 0x253B returns `port_253b_dat_0` (`zxnext.vhd:2819`), which is
reloaded from `port_253b_dat` on every CLK_CPU falling edge (`:5871-5876`);
`port_253b_dat` follows `cvc` on CLK_28 (`:5878-5882,5982-5986`). The T80 latches the
data bus into `DI_Reg` on the falling edge of the I/O cycle's T3
(`t80na.vhd:214-222`), and with `IOWait = 1` that cycle is four clocks
(`t80n.vhd:1781-1782`, `TStates = 3` at `t80n_mcode.vhd:235`, `T_Res` at
`t80n.vhd:412`), so `DI_Reg` takes the value reloaded on the PREVIOUS falling
edge — 2.5 T-states into the I/O cycle — which is `cvc` as it stood just before
that edge. jnext read `cvc` at `clock_`, the start of the instruction, because
the master clock only advances when an instruction completes: 10.5 T-states
early for `IN A,(C)`, 9.5 for `IN A,(n)`. A loop polling for a line therefore
left it one turn LATE (the value lags), not early as the issue text had it.

Fixture: Next timing, 1824 master cycles a line, 8 a T-state; `cvc` steps
310 → 0 at master cycle `64*1824 + 500 = 117236` (VT-GH257-06). Code at 0x8000
and port 0x253B are uncontended. `IN A,(C)`'s reload edge is 84 master cycles
after the instruction starts (two M1s, then 2.5 T), `IN A,(n)`'s 76 (M1 +
operand read). The clock-phase assumption — CPU T-states begin on master
cycles that are multiples of 8, so a 3.5 MHz falling edge lands on raw hc 125
exactly — is the one the contention model already makes (CT-GH183-01..05).

| ID | Test | Expected | VHDL file:line |
|----|------|----------|----------------|
| VT-GH265-01 | `IN A,(C)` of NR 0x1F starting at step − 36 | 0x00 (edge 48 past the step); start-of-instruction sampling reads 310 & 0xFF = 0x36 | zxnext.vhd:2819,5871-5876,5985-5986; t80na.vhd:214-222 |
| VT-GH265-02 | Same instruction, NR 0x1E | 0x00 (cvc bit 8 of 0); pre-fix 0x01 (bit 8 of 310) | zxnext.vhd:2819,5871-5876,5982-5983 |
| VT-GH265-03 | `IN A,(C)` of NR 0x1F starting at step − 84, and at step − 76 | 0x36 (edge ON the step: the latch sees the old line), then 0x00 | zxnext.vhd:5871-5876; t80na.vhd:214-222; t80n.vhd:1781-1782 |
| VT-GH265-04 | `IN A,(n)` of NR 0x1F starting at step − 76, and at step − 68 | 0x36, then 0x00 (its I/O cycle is one T-state earlier than `IN A,(C)`'s) | zxnext.vhd:5871-5876; t80na.vhd:214-222 |
| VT-GH265-05 | `IN A,(C) / OR A / JR NZ` loop waiting for NR 0x1F = 0, started at step − 708, run through `execute_single_instruction()` | leaves after 4 INs: 12 instructions, clock = start + 3·224 + 23·8; pre-fix 15 | zxnext.vhd:5871-5876,5985-5986; t80na.vhd:214-222 |
| VT-GH265-06 | An IN executes, then the clock is moved to step − 8 and NR 0x1F is read through the port with no instruction running | 0x36 — a read outside an instruction samples at the clock, with no leftover offset | zxnext.vhd:5985-5986; zxula_timing.vhd:457-470 |

*GH #265 follow-up (2026-09-22).* The I/O cycle is now charged clock by
clock, each clock's contention stretch before it (CONTENTION-TEST-PLAN-DESIGN.md,
CT-IOC), and the reload edge is placed as "the falling edge of the I/O
cycle's third clock (index 2), after every stretch up to it"
(`Emulator::io_read_sample_cycle(2)`) instead of a fixed 2.5 T-states. In an
unstretched cycle the two are the same instant, so VT-GH265-01..06 are
unchanged; they differ only when the port's page is contended (e.g. MMU1 on
a contended page under 48K/128K timing), where a stretch delays the edge as
it delays CLK_CPU (`zxula.vhd:587-595`). That stretch-inclusion is the same
function the floating bus uses and is pinned there (FB-FUSE-128-CONT).

## GH #290 append — `cvc` reloads from NR 0x64 once per frame

`cvc` (`o_vc_cu`) is loaded from `i_cu_offset` only on the `ula_max_hc` pulse
of the `ula_min_vactive` line, and merely increments (wrapping at `c_max_vc`)
at every other line boundary (`zxula_timing.vhd:423-425,457-470`).
`i_cu_offset` is the NR 0x64 register itself (`zxnext.vhd:6723`), which a write
updates at once and whose readback is last-write-wins (`:5442`, `:6090`). So a
mid-frame NR 0x64 write reaches `cvc` — and with it the NR 0x1E/0x1F readback
(`:5982-5986`), the line-interrupt compare (`zxula_timing.vhd:577`) and the
Copper (`zxnext.vhd:3950`) — at the next frame's reload, raw
(`c_min_vactive`, `c_min_hactive - 11`). jnext applied the register to all
three at once. VT-25 set the offset before any line ran, so it could not see
either side.

A frame whose reload loads a different value counts from TWO offsets: the lines
before the reload from the previous frame's, the rest from the new one. A cvc
value can then occur twice in the frame (the line interrupt fires twice, `:577`
being evaluated every pixel) or not at all.

Fixture: Next timing at 50 Hz (`c_min_vactive` 64, `c_max_vc` 310,
`c_min_hactive` 136 — `zxula_timing.vhd:195,203,204` — so the reload is at raw
(64, 125)), CPU parked in `JR $` with interrupts off, frames run by `run_frame()`
(the reload is a per-frame event), positions reached with the debugger's
run-to-cycle. `cvc(line, off) = (line - 64 + off) mod 311` for the part of a
raw line from raw hc 125 on.

| ID | Test | Expected | VHDL file:line |
|----|------|----------|----------------|
| VT-GH290-01 | NR 0x64 = 20 at raw line 100 (after the reload); NR 0x1E/0x1F at once and at line 150 | 36 and 86 — still counting from 0; pre-fix 56 and 106 | zxula_timing.vhd:457-466; zxnext.vhd:5982-5986 |
| VT-GH290-02 | …the next frame at line 10, and on line 64 at raw hc 60 (before hc_ula 0) | 257 and 310 — still 0; pre-fix 277 and 19 | zxula_timing.vhd:423-425,457-470 |
| VT-GH290-03 | …line 64 at raw hc 160, and line 100 | 20 and 56 — the reload loaded 20 | zxula_timing.vhd:457-462 |
| VT-GH290-04 | NR 0x64 read right after the write | 20 — the register is last-write-wins while `cvc` has not taken it | zxnext.vhd:5442,6090 |
| VT-GH290-05 | NR 0x64 = 20 at raw line 10 (before the reload); readback at line 10 and line 100 | 257 (old), then 56 (same frame's reload loaded 20); pre-fix 277 at line 10 | zxula_timing.vhd:457-462 |
| VT-GH290-06 | NR 0x64 = 20 at line 100, then NR 0x23 = 150 / NR 0x22 = 0x02 (int_line_num 149) | no fire by line 200, one by line 220 — raw 213 (offset 0), not 193; pre-fix fired at 193 | zxula_timing.vhd:462,566-570,577 |
| VT-GH290-07 | …the next frame | fires at raw 193 and not also at 213 (2 by line 200, still 2 by line 220) | zxula_timing.vhd:457-462,577 |
| VT-GH290-08 | Line int (target 150) armed in F1 with offset 0; NR 0x64 = 20 at F2 line 10, before F2's reload | F2 fires at raw 193 only: the reload re-derives the schedule the frame began with; pre-fix fired at the stale 213 | zxula_timing.vhd:457-462,577 |
| VT-GH290-09 | F1 reloads 10, NR 0x64 = 0 after it; target 6 (int_line_num 5) | F2 fires at raw 59 (cvc 5 counting from 10) AND raw 69 (counting from 0), and nowhere else; pre-fix once | zxula_timing.vhd:457-466,577 |
| VT-GH290-10 | Offset 0, NR 0x64 = 10 at F1 line 100; target 6 | no fire in F2 (cvc 247..310, then 10..256), then F3 raw 59; pre-fix F2 raw 59 | zxula_timing.vhd:457-466,577 |
| VT-GH290-11 | At a frame boundary with `cvc` counting from 10 and NR 0x64 = 20: `save_state` into a fresh machine | NR 0x64 = 20; line 10 reads 267 (from 10), line 100 reads 56 (reload loads 20); the stream re-saves byte-identical | zxula_timing.vhd:457-466 |
| VT-GH290-12 | The same through `save_jns` / `load_jns` | as VT-GH290-11 | zxula_timing.vhd:457-466 |
| VT-GH290-13 | The same machine with a rewind ring, run to F2 line 150 (counting from 20), `rewind_to_cycle` F2 line 10 | 106 before the rewind, 267 after it (10 restored), 56 after the replayed reload | zxula_timing.vhd:457-466 |
| VT-GH290-14 | `describe_tail()` read from a JSON tail block without `cvc_offset_delta` (a pre-#290 `.jns`) | not refused; `cvc` counts from NR 0x64 (20) — what that jnext's did | NEXT-SNAPSHOT-FORMAT.md §12.2 |
| VT-GH290-15 | An in-place hard `init()` of a machine counting from 10 with NR 0x64 = 20; §12.2's `DefaultCheckDesc` over the tail block | no mismatch, one defaulted field, offset 0 | zxnext.vhd:5024 |
| VT-GH290-16 | `soft_reset()` at line 100 with `cvc` counting from 10 and NR 0x64 = 20 | NR 0x64 = 0; line 150 still reads 96 (from 10); next frame's line 100 reads 36 (reload loaded the cleared 0); pre-fix 106 and 56 | zxnext.vhd:5024; zxula_timing.vhd:457-466 (no reset input) |
| VT-GH290-17 | `VideoTiming::cvc_reload_master_cycle_offset()` on 48K, 128K, +3, Pentagon, 48K 60 Hz, 128K 60 Hz | `(c_min_vactive * (c_max_hc + 1) + c_min_hactive - 11) * 4` with the VHDL constants | zxula_timing.vhd:159-167,195-204,229-238,261-270,289-298,423-425,457-462 |
| VT-GH290-18 | Next at 60 Hz (`c_min_vactive` 40, `c_max_vc` 263): NR 0x64 = 20 mid-frame, the next frame's line 40 at raw hc 60 and 160 | 263 (old), then 20 — the reload follows the timing's `c_min_vactive` | zxula_timing.vhd:237-238,457-462 |
| VT-GH290-19 | Section 14's fixture (no frames run), NR 0x64 = 20 written first: `IN A,(C)` of NR 0x1F sampling cycle P − 1, and one sampling P + 7 (P = 64·1824 + 500) | 0x36 (line 63 counting from 0), then 0x14 (the value the reload loads, read inside the instruction whose end would run the reload); pre-fix 0x13 at P − 1 | zxula_timing.vhd:423-425,457-462; zxnext.vhd:5871-5876 |
| VT-GH290-20 | Running frame: `OUT (C),A` writing NR 0x64 = 20, started at P − 76 so its commit edge (io_request_edge + 2 = start + 74) is P − 2 | loaded by the reload: line 100 reads 56 | zxula_timing.vhd:457-462; zxnext.vhd:4739-4777,5442 |
| VT-GH290-21 | The same started at P − 68: commit edge P + 6 | not loaded: line 100 reads 36, NR 0x64 reads 20; pre-fix 56 | zxula_timing.vhd:457-462; zxnext.vhd:4739-4777,5442,6090 |
| VT-GH290-22 | No frame events (Section 8's harness, so no reload ever runs): NR 0x64 = 20, then NR 0x23 = 150 / NR 0x22 = 0x02 | fires by line 200 (raw 193): the lines from the reload's position on count from NR 0x64, the rule the readback follows (VT-GH290-19) | zxula_timing.vhd:457-462,566-570,577 |
| VT-GH290-23 | No frame events: NR 0x64 = 20, target 6 (int_line_num 5) | no fire in the first frame (raw 69 lies after the reload's position, raw 49 before it); rolls into the next frame's lines before that position, counting from NR 0x64: raw 49 | zxula_timing.vhd:457-466,577 |
| VT-GH290-24 | Running frame, the SECOND one run: NR 0x64 = 20 at line 10, `IN A,(C)` of NR 0x1F sampling P + 7 | 0x14 — "this frame's reload has run" is cleared at every frame end, so the IN reads the value the reload is about to load, not the previous frame's 0 | zxula_timing.vhd:457-462; zxnext.vhd:5871-5876 |
| VT-GH290-25 | `load_state` of VT-GH290-11's stream into a machine paused PAST its own reload, then the same IN | 0x14, not 0x0A — a restore sits before the frame's reload whatever the machine was doing | zxula_timing.vhd:457-462 |
| VT-GH290-26 | No frame events, NR 0x64 = 20: `IN A,(C)` of NR 0x1F started at P − 83, so it samples P itself | 0x14 — `cvc` loads on the edge that starts P, so P is the first cycle carrying the new value | zxula_timing.vhd:457-462; zxnext.vhd:5871-5876 |
| VT-GH290-27 | The same in a running frame (NR 0x64 = 20 at line 10), the IN run through the per-instruction path | 0x14, read inside the instruction whose end runs the reload event | zxula_timing.vhd:457-462 |
| VT-GH290-28 | Line int enabled with a passed target; clock moved to exactly the compare cycle c of target 87 (raw line 150, raw hc 380), then NR 0x23 = 87 written | no fire this frame, one the next: `int_line_num` loads on the edge that starts pixel c, so a target landing on c is one pixel late | zxula_timing.vhd:563-572,574-583 |
| VT-GH290-29 | The same written at c − 1 | fires this frame (and again the next) | zxula_timing.vhd:563-572,574-583 |
| VT-GH290-30 | No frame events: NR 0x64 = 20, target 150 written at line 200, after its line (raw 193) has passed | rolls into the next frame at raw 193 (counting from NR 0x64), not 213 | zxula_timing.vhd:457-466,577 |
| VT-GH290-31 | Target 87 with the line int DISABLED; NR 0x22 = 0x02 (enable) written with the clock at c + 3 | fires this frame: the compare takes `i_inten_line` as it stands in its last cycle; pre-fix not until the next frame | zxula_timing.vhd:574-583; zxnext.vhd:6752 |
| VT-GH290-32 | The same enable written at c + 4 | no fire this frame (the compare was registered on the edge the write lands on), one the next | zxula_timing.vhd:574-583 |
| VT-GH290-33 | Target 87 enabled and armed; NR 0x22 = 0x02 rewritten unchanged at c + 2 | still fires this frame; pre-fix the rewrite superseded it | zxula_timing.vhd:563-583 |
| VT-GH290-34 | Target 87 enabled and armed; NR 0x23 = 100 written at c (on the compare cycle) | the OLD target still fires at raw 150 (`int_line_num` was loaded on the edge that started the pixel), then 100 at raw 163; pre-fix only 163 | zxula_timing.vhd:563-572,574-583 |
| VT-GH290-35 | The same NR 0x23 = 100 written at c − 1 | no fire at raw 150, one at raw 163 | zxula_timing.vhd:563-572 |
| VT-GH290-36 | NR 0x23 = 87 (from a passed target) by `OUT (C),A` started at c − 80: commit edge c − 6, instruction end c + 16 | fires this frame — the write lands on its commit edge, not at the instruction's end; pre-fix missed | zxnext.vhd:4739-4777; zxula_timing.vhd:563-583 |
| VT-GH290-37 | Target 87 armed; NR 0x23 = 100 by `OUT (C),A` started at c − 64: commit edge c + 10 | the compare at c (registered at c + 4) fires on the old target, then 100 at raw 163; pre-fix the flush superseded it | zxnext.vhd:4739-4777; zxula_timing.vhd:563-583 |
| VT-GH290-38 | Target 87 enabled and armed; NR 0x22 = 0x00 (disable) at c + 3 | no fire — in time for the compare's enable | zxula_timing.vhd:574-583; zxnext.vhd:6752 |
| VT-GH290-39 | The same disable at c + 4 | fires — the compare was registered on that edge with the old enable, so its scheduled event survives the reschedule; pre-fix dropped | zxula_timing.vhd:574-583 |
| VT-GH290-40 | Machine b arms target 87, then `load_state` of a stream (line int off, clock past b's compare); one instruction, then a whole frame | no fire at all — a restore drops the replaced machine's live events (b's `irq_scheduler_` is not state) | — (jnext model: `line_int_pending_` hygiene) |
| VT-GH290-41 | A machine with target 87 armed is re-initialised in place (hard), stepped without frames past that compare, then writes NR 0x22 = 0 | nothing fires — a hard init leaves no live event to keep | — (jnext model: `line_int_pending_` hygiene) |
| VT-GH290-42 | Target 300 (int_line_num 299, compare at raw 52 of F2, before the reload) enabled; NR 0x22 = 0x02 (clears the target MSB → 44, raw 107) written 1 cycle into that compare pixel | target 300 still fires at raw 52, then 44 at raw 107 — NR 0x22 bit 0 is a TARGET change and the pixel's compare reads the old one | zxula_timing.vhd:563-572,574-583 |
| VT-GH290-43 | The same written the cycle before the pixel | only raw 107 fires | zxula_timing.vhd:563-572 |
| VT-GH290-44 | Target 87 disabled; `OUT (C),A` NR 0x22 = 0x02 started at c − 80 (commits c − 6, instruction ends c + 16) | fires this frame — the enable lands on its commit edge, not at the instruction end | zxnext.vhd:4739-4777,6752; zxula_timing.vhd:574-583 |
| VT-GH290-45 | Target 87 armed; `OUT (C),A` NR 0x22 = 0x00 started at c − 72 (commits c + 2, ends c + 24) | no fire — the disable lands inside the pixel, before the enable is sampled in c + 3 | zxnext.vhd:4739-4777,6752; zxula_timing.vhd:574-583 |
| VT-GH290-46 | As VT-GH290-44 through NR 0xC4 = 0x03 (bit 1 is the same flip-flop) | fires this frame | zxnext.vhd:5607-5610; zxula_timing.vhd:574-583 |
| VT-GH290-47 | As VT-GH290-45 through NR 0xC4 = 0x01 | no fire | zxnext.vhd:5607-5610; zxula_timing.vhd:574-583 |

Fixture for 31-37: as VT-GH290-28/29 — target 87 compares at c = raw line 150, raw hc 380; the line int is configured at line 100; a write outside an instruction lands at the clock, which is moved to exactly c + delta. The three regions, for a change visible from cycle e: a compare at c ≤ e − 4 reads old enable and old target (an event already scheduled for it survives the reschedule); e − 3 ≤ c ≤ e reads the NEW enable with the OLD target; c ≥ e + 1 reads both new. The Copper side is COP-GH290-06/07.

`DVP-RAS-04` (debugger_video_panel_test) was re-pinned by the same change: it
asserted that a mid-frame NR 0x64 write moved the panel's `cvc` at once, which
is the live read this fix removes. It now asserts the write moves neither `cvc`
nor `vc_ula`, and fails on the pre-fix tree. The Copper side is
`COP-GH290-01/02` in COPPER-TEST-PLAN-DESIGN.md.

## Planned rows carried over from the traceability matrix (GH #196)

These rows were recorded only in `TRACEABILITY-MATRIX.md`, which is now a
generated artifact and can no longer hold a claim of its own. They are
planned and NOT implemented, so they are recorded here — the one place the
generator reads planned rows from — and the matrix emits them as `missing`,
which is what they are.

| ID | Description | VHDL file:line |
|----|-------------|----------------|
| ~~VT-03~~ | ~~Pentagon `hc_max()`/`vc_max()` after `init(PENTAGON)` = 447, 319~~ | ~~zxula_timing.vhd:160,168~~ |
| ~~VT-05~~ | ~~Pentagon `display_origin()` = {128, 80}~~ | ~~zxula_timing.vhd:159,167~~ |
| ~~VT-12~~ | ~~Pentagon `int_position()` = {439, 319}~~ | ~~zxula_timing.vhd:155,163~~ |

**All three RETIRED 2026-09-24 (GH #201) onto `VT-T51-01`.** The prior
phase (GH #196 phase 1.4) had already verified the citations and written
the disposition into the row text, but left the rows unstruck, so the
generator kept emitting three `missing` entries for facts that pass on
every run.

The retirement was checked rather than inherited: `VT-T51-01`'s `check()`
(Section 10, `videotiming_test.cpp`) is a single conjunction over
**all six** constants these three rows name —

```cpp
vt.init_timing(MachineTimingMode::TimingPentagon);
const bool ok = vt.hc_max() == 447 && vt.vc_max() == 319 &&
                vt.display_origin().hc == 128 &&
                vt.display_origin().vc == 80 &&
                vt.int_position().hc == 439 &&
                vt.int_position().vc == 319;
```

— so VT-03 (`hc_max`/`vc_max`), VT-05 (`display_origin`) and VT-12
(`int_position`) are each fully contained in it, against the same VHDL
lines. Mutation-confirmed: setting the Pentagon `vc_max_` to 318 fails
`VT-T51-01`.

Only the API these rows were written against is gone. `MachineType::Pentagon`
was dropped in Wave 0.3 (2026-05-04); Pentagon *timing* was not, and NR 0x03
`tim_sel` bit 2 still selects it at runtime through
`init_timing(MachineTimingMode::TimingPentagon)`. Rewriting the three rows
against that entry point would restate `VT-T51-01` three times over.

## Coverage notes (moved from the traceability matrix, GH #196)

The matrix is a generated artifact now and carries no prose of its own; it
links here instead. These notes were written alongside the rows they explain.

Plan: `doc/testing/VIDEOTIMING-TEST-PLAN-DESIGN.md`. The VideoTiming expansion plan was closed 2026-04-26 once the per-machine accessors landed (V1 rebase, `display_origin()`, `ula_prefetch_origin_hc()`, `int_position()`, 60 Hz toggle, `int_line_num()` promotion). All 22 originally-scoped rows (Sections 1-6, VT-01..VT-21) flipped from skip() to live `check()` and pass. Task 7 round 1 added Section 7 ("Production scheduler wiring") with VT-22..VT-25 as F-skips for the production-wiring gaps tracked under G106 / G107 / G109 in `doc/issues/KNOWN-FUNCTIONALITY-GAPS-AND-PLAN.md`. Task 7 round 2 added VT-26, a class-G walkback row pinning the test-only pulse-counter accessors at `src/video/timing.h:97-134` as dead-code-pending-removal — the cleanup lands as a consequence of the G106/G107 fixes (see G71). Final per-row tally: 22 pass, 4 skip (F-blocked on the scheduler refactor), 1 skip (G-walkback).

## GH #324: Pentagon machine type

`PENT-08` (`videotiming_test`, group `VT-GH324-PENTAGON`): `--machine pentagon`
runs the 448 x 320 frame (`c_max_hc` 447, `c_max_vc` 319, `c_int_v` 319,
`zxula_timing.vhd:150-168`): 71680 T-states, 573440 master cycles.
The retired `VT-03`/`VT-05`/`VT-09`/`VT-12` rows tested a `VideoTiming::init`
Pentagon branch; the geometry now arrives through the tim_sel axis.

## GH #594: the HDMI picture window

`HDMIW-01..07` (`videotiming_test`, group `VT-S17-GH594-HDMI-WINDOW`):
`VideoTiming::hdmi_window()` is the VHDL `c_hdmi_xmin/xmax/ymin/ymax`
(`zxula_timing.vhd:172-175` Pentagon, `:208-211` / `:242-245` 128K and +3 at 50 / 60 Hz,
`:274-277` / `:302-305` 48K at 50 / 60 Hz) around jnext's 320x256 window (origin
`c_min_hactive-32`, `c_min_vactive-32`), in 7 MHz pixels. The 50 Hz modes carry
16 (20 on Pentagon) pixels left, 24 (20) right and 16 (24 / 8) rows top and
bottom; the 60 Hz modes crop 8 rows at the top and bottom (negative
top/bottom). Pentagon has no 60 Hz branch.

## GH #642: the border at its raster position

`BRAS-01..13` (`videotiming_test`, group `VT-S18-GH642-BORDER-RASTER`):
`border_timing::write_pos()` places a port 0xFE write at the first cell the ULA samples after
it. The ULA loads `attr_reg` with `border_clr` on `sload` (`hc_ula(3:0)` = 0xC or 0x4,
`zxula.vhd:368-380`, `:418`, `:421-431`); with Pentagon timing it reloads on every CLK_14
edge (`:443-448`). The write reaches `port_fe_border` through `port_fe_reg` and the falling
CLK_CPU edge (`zxnext.vhd:3587-3605`), so it shows when `W + D < S`, `D = max(cpu_divisor/2, 1)`,
`S` the sample instant (`4*(c_min_hactive-31) + 2 + 32 j` for cell `j`; a tie is not visible).
The rows pin the cell boundaries at 3.5, 7, 14 and 28 MHz on 48K, 128K and Pentagon timing,
the first and last cell of a line, the position past the last sample (the next row), the rows
of vblank and past the frame, and 60 Hz (`vblank_top` 8).
