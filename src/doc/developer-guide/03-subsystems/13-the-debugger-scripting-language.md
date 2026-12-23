# 3.10.6 The debugger scripting language

A debugger script (`.jds`) is a list of
rules. Each rule is an event and the actions to run when it happens. The
language lives in **`src/script/`** (CMake target `jnext_script`). It has no
toolkit dependency, so it is built in every configuration, and it reaches the
machine only through the published `jnext::dbg::Debugger` facade of
[3.9.1](09-1-the-backend-api.md) — never through `Emulator`. The record /
replay workflow is built on top of it (the recorder, below).

The design and the reason behind each rule is
`doc/design/debug-subsystem/dsl-frontend.md`. Its "as built" appendices (G to
M) record every choice made where the design was silent, and every place the
code departs from it. This page describes the code.

![The scripting language](../img/script-pipeline.svg)

## The pieces

| File | What it holds |
|---|---|
| `lexer.{h,cpp}` | tokens; comments `;` `//` `#`; integers (decimal, `0x`, `$`, `0b`, 32-bit wrapping); strings with `${expr[:x2\|x4\|d]}` interpolation; `file:line` as one `FileLine` token, recognised by lookahead; the bracketed accessors (`mem[`, `mem16[`, `phys[`, `nextreg[`, `mmu[`, `page[`, `stack[`, `changed(`, `depth(`, `ay[`) as single tokens; `cvar(PATH)` as one `CVar` token carrying the raw C path |
| `parser.{h,cpp}`, `ast.h` | recursive descent over the grammar; the syntax tree (`Script`, `Rule`, `EventSpec`, `Action`, `Expr`) |
| `names.{h,cpp}` | the one table of reserved words, built-in state names (`LIVE`) and payload names (`PAYLOAD`); which names `set` may assign |
| `check.{h,cpp}` | the load-time checks and BINDING: each upper-case name resolved to what it reads in its scope; `payload_legal()` — the per-event payload table |
| `value.h`, `state.{h,cpp}` | the value model; the interpreter state: variables and the snapshot stacks |
| `evaluator.{h,cpp}` | evaluation over a checked tree; `make_condition()` (a rule's `when` as a backend predicate); `machine_code()` |
| `expr_compiler.{h,cpp}` | the public library surface: `compile_expr()`, `eval_expr()` |
| `script_engine.{h,cpp}` | `ScriptEngine`: loaded scripts as backend subscriptions; the actions; stop and exit |
| `bp_script.{h,cpp}` | the Breakpoints panel's breakpoint file: `bp_script_text()` spells a list of `BpSpec` (the panel's breakpoint types, including the addressless `on interrupt` / `on nmi`, a symbol-qualified Execute, a source line) as plain `LABEL: on EVENT FILTER [when COND] do stop end` rules (`do end` for a count-only one; the filter a single address, a `lo..hi` range or an IO `mask M value V`) and refuses what has no faithful spelling (a `; not saved:` comment and a `refused` line, never `page N`); `bp_specs_from_script()` reads such a file back, all or nothing, refusing everything that is not one `stop` or empty-body (count-only) breakpoint (a `when` is read from `Rule::when_text`, the parser's record of the expression's source, and must pass `bp_condition_problem()`). Qt-free: `BreakpointModel::script_specs()` / `add_specs()` are the Qt glue |
| `script_host.{h,cpp}` | `ScriptHost`: what the three loop owners hold to run `--script`, `--script-key`, `--map` and `--record-script` |
| `recorder.{h,cpp}`, `key_names.{h,cpp}` | the recorder, and the key names it writes |
| `src/platform/recording_info.h` | `recording_info_of()`: the recorder's header facts, taken from the booted machine |
| `src/platform/host_key_latch.h`, `host_key_wiring.h` | the script host keys (Alt+1..Alt+8) in the emulator windows |
| `src/debugger/script_panel.*`, `debugger_window.cpp` | the Qt Script tab and Script menu |

**Audio events.** `on ay_write [chip] [reg] [mask value]` and `on audio_write [ay_reg | ay_select | dac]
[chip] [reg] [mask value] [dropped]` are one `EventKind::AudioWrite` subscription: `subscriptions_for()` builds the
target mask, the chip, the register set, the value/mask pair and the flags (`ay_write` is `audio_write ay_reg`;
both are applied-only unless `dropped`, through `audio_flags_none`), and the parser enforces which qualifier
needs which target. The payload is `TARGET CHIP REG VALUE PREV` (`P_TARGET`, `P_CHIP`; the other three are
shared with `nextreg`). `ay[chip, reg]` is `ExprKind::Ay`, evaluated through `Debugger::ay_registers()`, which is
`AyChip::read_register()`: the value a CPU read of the register returns (the Audio panel's table shows the same), not the
raw latch (AY mode masks R1/R3/R5/R13 to 4 bits and R6/R8/R9/R10 to 5, and R14/R15 read 0xFF while their port is in input
mode). It is read-only (`parse_lvalue` refuses it), bounds-checked at run time. `ay_write`, `audio_write`,
`chip`, `reg`, `ay_reg`, `ay_select`, `dac`, `dropped` and `ay` are reserved words.

## From text to a checked script

`parse_script()` stops at the first syntax error and reports it as
`line:column: message`. It also bounds nesting:

- an expression tree is at most `MAX_EXPR_DEPTH` (200) levels tall;
- `if` is nested at most `MAX_IF_DEPTH` (64) deep.

A chain of operators counts one level per operator, so `a or b or …` stops at
200 terms. Every later pass recurses over these trees and nothing else, so this
one bound is what keeps a pathological script, or a ZRCP expression, from
overflowing the stack.

`check_script()` then reports every load-time error with its position, not just
the first. It binds each name in place (`Expr::builtin`), and the binding
depends on the scope:

- `PC` is the CAUSING instruction's PC in an event rule, and the CPU's PC in a
  filter bound or a `var` initializer;
- `HC_ULA` and `CVC` are the Copper step's position in a `copper` rule, and the
  live raster elsewhere;
- a payload name is admitted only where `payload_legal()` says the backend's
  `Event` carries it. `PREV` needs a write, `CPC` needs a `copper` rule, and
  filter bounds and initializers have no payload at all.

Types are fixed here too. Strings only compare and interpolate; they never go
into arithmetic or a condition. `@symbol`s are resolved against the backend's
one symbol table (CAP-SYM, filled by `--map` or **Map > Load MAP**). A z88dk
map's `; addr` lines name addresses; its `; const` lines (sizes, and section
bounds such as `__data_crt_head`) are kept in a separate name-only table, so
`@__data_crt_head` resolves while the disassembler and `lookup(addr)` never
name an address after a constant (`SymbolTable::lookup_name()`). A name defined
twice resolves to its first definition, a constant as an address; a name that
is both is the address (row SYM-13). A z88dk C symbol (module `<file>_c`) also resolves by its C name,
`@counter` for `_counter`, after the exact names and constants (rows SCRIPT-HOST-CN-01/02).
The `-debug` records of a map (names starting `__C_LINE_`, `__ASM_LINE_` or
`__CDBINFO__`) are not symbols: the loader drops them (rows SYM-14 to SYM-18).

**`cvar(PATH)`** ([3.9.5.7](09-5-source-level-debugging/07-frontends.md)) is the atom that reads a C variable of frame 0, as
an int32. Its path is not the DSL's grammar (`->`, `::`, `*`, `$1F`, a file name with a `.`), so `lex_ident()` takes `cvar` directly
followed by `(` as one `Tok::CVar` and `lex_cvar()` (`lexer.cpp:196`) captures the raw text to the first `)` on the line, trimmed;
a `(`, a `"`, a missing `)` and an empty path are lexical errors, and `cvar` is a reserved word (`RESERVED` in `names.cpp`, as `depth` and `changed` are), so `var cvar` is refused at load. The word was
not free before: `dump_mem` and `out` take two expressions side by side, so `dump_mem cvar(4)` with a `var cvar` was two operands; it
now fails to load, loudly, rather than meaning something else. Inside a `${...}` interpolation a `::` is not the format separator. `parse_primary()` makes an
`ExprKind::CVar` whose `text` is the path (`parse_lvalue()` also accepts it as a `set` target: `ActionKind::Set` calls `write_c_value(cid_, 0, path, int32)`, and a refusal is `fail()` with the facade's reason).
`check_script()` checks the syntax with `c_parse_path()` at load, in every scope (it reads the machine, like `mem[]`); what the path
names is looked up at each evaluation, by `eval_int()`, as `read_c_value(0, path)` then `c_int32_scalar()`. Every refusal is an
`EvalError` carrying the facade's reason, which in a `when` disables the rule; none is a 0. The `-Werror=switch` of `jnext_script`
is what forced the arms in both switches.

An sjasmplus `--sym` / `--exp` file loads into the same table (`--map` picks it
by contents). Its names are dotted (`main.loop`, `gfx.draw.loop`), so
`lex_symbol()` lets a `.` continue an `@name` when a letter or `_` follows it: `@a..@b`
is still a range, `@a.1` is `@a`, `.`, `1`, and no script that parsed before
changes meaning, since a `.` after a symbol was an error (rows LEX-26,
EVAL-SYMBOL-DOTTED). A name with `?`, `!`, `#` or `@` in it cannot be written
after `@`; it still shows in the disassembly and resolves in an address field.

## Values, state and the snapshot stacks

Integers are 32-bit signed and wrap. Comparisons, `and`, `or` and `not` yield
1 or 0, and `and`/`or` short-circuit.

Each loaded script has its own variables, labels and snapshot stacks
(`ScriptState`). A snapshot (`snap NAME`) records:

- the registers, with IFF1, IFF2, IM, SP and PC;
- the word at SP;
- the eight MMU slots;
- FRAME and CYCLE.

All of it is read through the side-effect-free inspection surface. Each name is
a stack, so nested entries pair with their own exits. `changed(NAME, regs)`,
`changed(NAME, mmu)`, `changed(NAME, iff1)` and `changed(NAME, stack0)` and
`dump_diff NAME` compare the machine against the TOP entry.

A stack holds at most `MAX_SNAPSHOT_DEPTH` (4096) entries. A full stack on
`snap`, or an empty one on `unsnap` / a field / `changed()`, is a run-time
error, never a silent drop. `depth()` of an empty stack is 0, not an error.

Run-time failures (division by zero, an address out of range, an empty stack)
throw `EvalError` with the failing node's position. The engine catches it,
disables the rule and logs `SCRIPT ERROR file:L:C: … - rule X disabled`.

## The expression compiler as a library

`expr_compiler.h` is the stable surface other frontends call, and it names no
AST type:

- `compile_expr(text, scope)` returns a `dbg::Condition` — the backend's
  CAP-EVT predicate — for events of a `PayloadScope`;
- `eval_expr(text, debugger)` evaluates once, in the no-event scope.

The engine compiles every `when` through the same code, via `make_condition()`
in the evaluator. The Qt Watches panel calls `eval_expr()` at every refresh for its
Expression rows, and `compile_expr()` in the no-event scope to check one when it
is added. The ZRCP server ([3.10.5](12-the-zrcp-server.md)) is another
caller: `src/remote/zrcp/zrcp_condition.*` translates ZEsarUX's breakpoint
dialect into this grammar — tokenising and grouping as ZEsarUX does, emitting a
fully bracketed expression — and compiles it here, so it owns no evaluator. The
one thing the language cannot read is whether a slot holds ROM, so ZEsarUX's
`SEGn` / `ROM` / `RAM` are evaluated by the adapter.

## The engine: rules as backend subscriptions

`ScriptEngine` is ONE backend client (`ClientKind::Script`), and it is also its
own `Listener`. `load(text, file)` does four things, in this order:

1. parses and checks the text;
2. runs the `var` initializers;
3. evaluates every filter bound (`@__data_crt_head - 1` and the like);
4. only then registers each rule (`subscriptions_for()`).

A script with any error registers nothing.

`on read_write ADDR` is `read` and `write` in one rule: the same filters as `write`, registered as one
`Mem` subscription whose access is `ReadWrite` (what the Breakpoints panel's Read/Write type is), with
no `PREV`, since a read has no previous byte.

`on execute FILE:LINE` is resolved here, in `subscriptions_for()`, by
`SourceMap::resolve()` (the resolver the GUI's source breakpoints use): one
template per start, `filter.lo = hi = address` and `filter.space` the start's
memory, `page = PAGE_ANY`; `once`, `enable` and `unload` treat them as the
`execute page P..Q` subscriptions. `describe_event()` lists every start. An
`on execute @name` with one paged label (no range, no `page`) takes the
label's memory (`SymbolTable::find_name()`) the same way.

The DSL's `page` is the legacy page-number qualifier (3.9.1): it compares the
MMU page number only, as DZRP's `bank+1` does.

A rule is one subscription, with one exception: `on execute … page P1..P2` is
one subscription per page, because the Execute filter takes a single page
(`MAX_EXECUTE_PAGES` = 16). The engine spends the sibling subscriptions of a
fired `once` rule itself.

The subscription's `Condition` is the compiled `when`, plus two refinements the
backend filter cannot express: a port range, and the destination of a
`dma byte` range. So the backend evaluates the predicate, and a non-matching
hit never enters the interpreter. The `Handler` runs the body at the delivery,
with the machine at an instruction boundary, and returns the verdict.

**A stop-only `execute` rule** — its body exactly `stop ["msg"]` — is
registered as a static `Stop` with no handler. That is the shape every frontend
breakpoint has, so other clients see it:

- `probe_execute(pc)` lists it whenever its `when` holds at `pc` (the backend
  evaluates the condition), which is how a ZRCP `run` stops on it;
- `subscriptions()` reports `action Stop`, no handler.

Its bookkeeping happens in `on_paused()` from `PausedInfo::matched` (see
`account_static_stops()`): the hit, `once`, the `SCRIPT STOP` line, the status
and `REASON`.

**Where actions run**:

| Action | When it takes effect |
|---|---|
| `log`, `dump_*`, `snap`, `assert`, `stop`, `exit`, `enable` / `disable`, `set` / `out` | in the delivery |
| `press` / `release` | through IN-01 / IN-02, which queue for the frame edge themselves |
| `joystick`, `compare_scr` issued outside a `frame` rule | the engine's own every-frame subscription (`ensure_edge()` / `run_edge()`); issued inside a `frame` rule, at once — that rule already runs at the edge. An `exit` issued while a `compare_scr` is pending is queued behind it and taken at the same edge |
| `screenshot` | CAP-01 defers it to the next rendered frame |
| `save_snapshot` | `on_frame_ended()`, the first `pump()` at a frame boundary: the backend refuses a save inside a delivery |
| `on stop` rule bodies | `on_paused()` |

Mutations (`set`, `out`) go through the debugger's write paths (`set_register`,
`poke`, `nextreg_write`, `port_out`, `set_audio_mute_mask`, `set_audio_channel_mute_mask`). These raise no
events, and the backend logs each as a `MUTATE` line. With a rewind buffer
active, the first mutation logs a warning.

Every engine log line is stamped `[jds F:frame C:cycle]`.

**Log targets.** `log_target NAME "file" [append]` is a top-level declaration
(`Script::targets`, one `LogTargetDecl` each; `log_target`, `append` and `to` are
reserved words); `log to NAME` is `Action::name` / `name_pos`, resolved by the
checker to `Action::slot`, the index into `Script::targets`. The `ScriptEngine::Unit`
owns the open files (`sinks`, one `FILE*` per target) and `load()` opens them in two
phases, as its last step, after every other check has passed and the subscriptions are
registered: every target is opened for append, which creates a missing file and truncates
nothing, and only when all have opened are the ones without `append` truncated (a second
`fopen "wb"` closed at once). So a script rejected for any other reason has emptied none of
its files, and an open error is positioned at the file string and unregisters the rules.
(One host-file case remains: if a `wb` open fails after an earlier target was truncated,
that earlier file stays empty.) The handles stay append-only, so two targets
or two scripts on one file (an alias of any kind) interleave lines in write order and
never overwrite one another; truncation happens only at load, which is why a reload
(`unload_all()` closes the files through `units_.clear()`) empties the files again.
The files are binary and each targeted line is one `fwrite` and an `fflush`; a failure
of either is an `EvalError`, a run-time error like any other. `bp_specs_from_script()`
refuses a `log_target`, as it does a `var`.

**The format of `log`.** A `log` with a target or arguments is *decoded*
(`Action::decoded`): the parser (`decode_log()`) decodes the escapes `\n \t \\ \xHH`
(the magic script port's set; `\"` is not one, since the lexer ends a string at its first
`"` and cannot know what follows), and with arguments parses each `%` conversion
through `MagicScript::parse_conversion()`, the function `MagicScript::feed()` uses for the
port's `printf` (so the two share one grammar), into `Action::fmt`, parallel to the string's
parts (an interpolation has none: its output is never scanned). At run time the engine
builds a `MagicScript::Result` from those pieces plus each interpolation as a literal piece
and calls `MagicScript::render()` with a CPU-view `peek`; nothing is written when an argument
or the render fails. The text of a targeted line is written as rendered, with no header and
no added newline; an untargeted one is logged as before (its `\n` breaks the line inside the
log). A plain `log` is not decoded at all.

## Stop, exit and the exit code

There are three verdicts:

- **`stop`, and a failed `assert` or `compare_scr`**, return `Verdict::Stop`.
  The backend pauses at the boundary — the end of the offending instruction
  for a write — and applies the loop owner's stop policy (`StopPolicy`): Qt
  pauses; headless and SDL request exit 3. The engine logs `SCRIPT STOP:
  <reason> at PC=… FRAME=… CYCLE=…`. **The rest of the body still runs**, so a
  span script's `unsnap` keeps its stack balanced.
- **`exit n`** (0..255; any other value is a run-time error, since a process
  status is 8 bits and `exit 256` would read as 0) is recorded (`take_exit()`)
  and returns `Stop` too, so the
  machine pauses. It is handed to `EngineHost::exit` only at that pause, in
  `on_paused()` (`hand_over_exit()`), when every stop of the boundary is known.
  While an exit is pending, `ScriptHost`'s listener leaves the backend's own
  ExitRequested(3) to that hand-over. The backend's first `pump()` only takes
  its baseline and pushes no pause, so `ScriptHost::start()` pumps once before
  the loop's first tick: an `exit` at frame 0 still reaches `on_paused()`.
  Before the hand-over, `take_exit()` calls
  `flush_captures()`: a screenshot still pending or failed, or a
  `save_snapshot` still queued, turns `exit 0` into 1.
- **A run-time error** disables the rule and asks for exit 1 at the next frame
  edge.

**A failure wins over a success at the same boundary.** Every failure marks the
boundary by master cycle (`mark_failure()`): a `stop`, a failed `assert` or
`compare_scr`, a static stop (counted in `account_static_stops()`), and a
run-time error (code 1). At the hand-over, an `exit 0` at a failed boundary
becomes the failure's code. It is logged
`SCRIPT EXIT 0 not taken: "reason" failed at the same boundary (exit 3)`. It
does not matter which rule failed, or whether before or after the exit. The
first failure of the boundary names it, and of two exits at one boundary the
first is taken. A non-zero `exit n` is kept: it already reports a failure. A
stop at an EARLIER boundary (paused and resumed under `StopPolicy::Pause`)
does not take a later `exit 0` away. An `exit` inside an `on stop` rule never
changes the status: the pause that ran it already decided it (a stop's 3, an
`exit`'s own code; SCRIPT-EV-EXIT-IN-ON-STOP). Other clients' breakpoints are
not script failures.

**An exit waits for a pending `compare_scr`.** An `exit` issued while any
`compare_scr` waits for its frame edge is queued behind it
(`Deferred::Kind::Exit`) and taken at that edge, after the compare. So
`on write … do compare_scr … exit 0 end` reports a mismatch instead of exiting
first.

`unreached_verdicts()` counts what a run never got to: rules holding `exit` or
`compare_scr` that never fired, deferred actions still pending, and
`--script-key`s not yet delivered. The headless and SDL loops ask for it at the
`--delayed-automatic-exit*` bound and exit 3 when it is non-zero.

`status()` gives the first exit code actually taken, the stop count with the
last reason, the run-time errors and the unreached count. It is the Script
tab's verdict line.

## The host: `ScriptHost`

`HeadlessApp`, `SdlApp` and `QtApp` each hold a `ScriptHost` beside their
`DebugServers`. It is declared after `debugger_`, so it is destroyed first.

`start()` loads `--map` into the symbol table, then each `--script` in order,
and schedules `--script-key`. Any failure is logged and fails the start, so the
loop owner exits 1 before the machine runs.

A script that names a source line, an `@symbol` unknown at `start()` (the sidecar
map brings it) or a `bind_at_load` symbol (a z88dk `--map` rule-4 symbol, bound to
the page the load maps) cannot be resolved before the `--load` program and its maps
are in, and the frontends load the program after `start()`. `needs_program()` decides
from the parse, the tokens and `SymbolTable::find_name()`; a script whose symbols are
all known with a final binding loads at once. A held script's rules start at the load,
so an `on frame N` or `--script-key` due earlier (a `.tzx`/`.wav` load runs ~100 frames
in) never fires. So with `ScriptHostOptions::program_pending` (a
CLI `--load`, not an `.rzx`; `load_pending_for_scripts()`) `start()` reads and
parses every script at once (read and parse errors fail the start), and such a
script, and every script after it, has its check, resolution and registration
held back; each frontend calls
`program_loaded()` right after its `--load` block (also when the load failed), which
loads them through the normal path. A failure there unloads every script, logs it
and, in headless and SDL, requests exit 1.

It hears exit codes in two ways: from the engine (`EngineHost::exit`), and from
the backend's `ExitRequested`, through a NON-ARMING listener client
(`ClientInfo::observer`). The first code wins. The Qt GUI starts it with
`exits = false`, so a script there pauses and never exits.

The GUI side of the host:

- `load_file()`, `unload_all()` (which destroys the engine — its client arms
  the machine), `reload()`;
- a 2000-line log ring of the engine's and the recorder's lines (with the
  backend's `[client N]` tag removed), read with `log_since()`.

## Host keys

Script host keys are the backend's `Host` events named `script1` … `script8`.
They are reached in four ways:

- **The emulator windows**, Qt and SDL alike, go through the shared key
  `Router` (`host_key_latch.h`). Alt (left or right) with no Ctrl, Shift or GUI,
  plus a digit 1..8, calls the callback `wire_script_keys()` installs. That
  callback runs `Debugger::raise_host_event("scriptN")`. The digit's press and
  release are both swallowed, script loaded or not. An autorepeat of a held
  chord raises nothing, and `release_all()` / `attach()` forget a held chord.
  See [3.7 Input](07-input.md).
- **The debugger window** has eight `Qt::WindowShortcut` `QAction`s with
  auto-repeat off. They are window-scoped, so a key pressed in the emulator
  window is raised once, by the Router.
- **The keymap** refuses Alt+1..Alt+8 as a debugger binding (`validate_combo()`
  in `debug_keymap.cpp`).
- **Headless**: `--script-key FRAME N` queues the key in the engine
  (`queue_host_key()`). `run_edge()` raises it at the edge of that frame,
  before the deferred actions run.

## The recorder and `compare_scr`

`Recorder` is a second backend client (`ClientKind::Script`, arming). It
OBSERVES and never drives. Its frame-edge handler does the work:

- **Input edges.** At every frame edge E_K it reads INS-16 `input_state()` and
  writes one level edge per change since E_K-1, stamped `on frame K-1`:
    - a matrix bit, by its `key_names.cpp` name, or `row,col` for CAPS SHIFT and
      SYMBOL SHIFT;
    - an extended key, as `ext:<name>`;
    - a joystick connector's whole 12-bit state.

    The `Frame` delivery precedes the edge's injection drain and
    `tick_auto_type()`. So a change applied at E_K-1, by a host key or a script
    alike, is first seen at E_K, and replaying it at E_K-1 shows it to the guest
    from frame K, as the original did.

- **Captures.** A capture (host key `script8`, or `capture()`) is taken at the
  NEXT frame edge, where a replay's `on frame K` rule runs:
    - **`.scr`** when only the ULA is on (NR 0x68 b7, NR 0x15 b0/b7, NR 0x69 b7
      and NR 0x6B b7 all clear). The recorder writes `ula_screen_dump()` itself
      and emits `compare_scr`.
    - **PNG** otherwise: through CAP-01 `screenshot()`, with a `screenshot` line
      naming a `-replay.png`.
- **The script.** `stop()` calls `flush_captures()`, so a PNG still pending is
  dropped together with its line. It then writes the script: a header, `once`
  asserts on `MACHINE` and `nextreg[0x05]`, the warnings (as comments and as
  `log` lines), the edges and captures, and `exit 0` two frames after the last
  recorded one.
- **Cold boot.** A `Reset{Hard}` — a hard reset, or a menu load — restarts the
  recording and re-reads the header's facts through `recording_info_of()`.

`ScriptHost` owns the recorder: `start_recording()`, `capture_screen()`,
`stop_recording()`. `--record-script` starts it before the first frame, in any
frontend. The host's destructor writes the script on the way out (through
`~Recorder`).

`compare_scr` byte-compares `ula_screen_dump()` with a file. A mismatch logs
the first differing offset (or the sizes) and `ASSERT FAILED: msg`, then stops.
A file that cannot be read is a run-time error.

## Adding a built-in name

1. **`ast.h`**: add the `Builtin` enumerator. Payload names go after `P_ADDR`,
   which is how the evaluator tells the two apart.
2. **`names.cpp`**: add the spelling to `LIVE` or `PAYLOAD`. If a script may
   `set` it, add it to `is_assignable()` too.
3. **`check.cpp`**: for a payload name, admit it in `payload_legal()` for
   exactly the events whose `dbg::Event` carries it.
4. **`evaluator.cpp`**: read it in `read_builtin()`'s switch. That switch has
   a `default`, so a missing arm is NOT a build failure: the name parses, and
   reading it fails at run time with `internal: unbound name`. Only a row that
   reads the name finds it (step 5). For `set`, add the write path in
   `ScriptEngine::exec()`'s `ActionKind::Set` case, through a debugger verb.
5. **Tests**:
    - add the name to `script_parse_test`'s `EVAL-*` state-name rows, which read
      each name against a real `Debugger`'s own answer, and to
      `script_eval_test`'s `SEV-BUILTINS`; these are the rows that catch a
      missing `read_builtin()` arm. `script_parse_test` also pins the payload
      table both ways;
    - `script_eval_test` covers the value model;
    - `script_events_test` covers a payload as delivered.

    Pin each count in `test/unit-tests.conf`.

6. **Docs**: §2.3 of the design, and the user guide's language reference.

## Adding an event kind

The backend comes first. The event must exist in `src/debug/events.h`
(`EventKind`, its `EventFilter` fields, its `Event` payload), be latched at its
site and matched by `EventTable` (see [3.9.2](09-2-event-delivery-and-mutation.md)
and [3.10.7](10-7-extending-the-debug-subsystem.md)), and have its own
`debugger_backend_test` rows. Then the DSL:

1. **`names.cpp`**: add the keyword to `RESERVED`.
2. **`ast.h`**: add an `EventType` (and a sub-kind enum, like `CopperSub`, if it
   has one).
3. **`parser.cpp`**: in `parse_event()`, parse its filter into `EventSpec`.
4. **`check.cpp`**: `scope_of()` maps it to a `PayloadScope`, and
   `payload_legal()` admits its payload names.
5. **`script_engine.cpp`**:
    - in `subscriptions_for()`, build the `dbg::Subscription` (kind, filter, and
      any engine refinement in the `Condition`);
    - in `describe_event()`, describe it for the Script tab.
6. **`evaluator.cpp`**: read any new payload field from the `dbg::Event`.
7. **Tests**:
    - `script_parse_test`: the grammar, the payload table, what the rule
      registers as;
    - `script_events_test`: a SCRIPT-EV row that drives it on a real machine and
      asserts the payload;
    - if it is user-visible, a `script-*-func` row. The suite's demo is
      `demo/dsl_demo/` — its fixtures live under `test/00regression/nex/` and its
      scripts in `test/scripts/dsl/`.

## Tests

| Suite / rows | What it pins |
|---|---|
| `script_parse_test` | grammar, error positions, precedence, the payload table, every name against a real `Debugger`, every worked script of the design |
| `script_eval_test` | the value model, the snapshot stacks, interpolation |
| `script_events_test` | the engine on real 48K and Next machines, the `ScriptHost` (SCRIPT-HOST-*) and the stop/exit rules; the log targets (SCRIPT-EV-LOGT-*, SCRIPT-HOST-LOGT-01) |
| `bp_script_test` | the breakpoint file codec (BPJ-*): the spelling of every breakpoint type (Interrupt, NMI and count-only included), each refusal, the round trip, the decoder's refusals, and the engine as an independent reader of the saved text |
| `script_record_test` | the recorder, including a record → emit → replay round trip on a fresh machine (REC-RT-*) |
| QBPJ-* (`debugger_verbs_test`) | Breakpoints > Save as Script / Load from Script through the real menu, dialogs and boxes, and a round trip into a fresh session |
| QSCR-* (`debugger_panels_test`), DKSK-* (`debugger_keymap_test`), H-SCRIPT-* (`host_hotkey_test`), HKL-SK-* (`host_key_latch_test`) | the Qt Script tab and menu, the host keys in both windows |
| `script-*-func` (regression) | the binary end to end |
| `jds-log-target-func` (regression, Linux) | `--script` with log targets: truncate and append, the bytes written, an unopenable file at load, a failing write (`/dev/full`) |

The `script-*-func` regression rows cover:

- the three frontends' exit codes;
- the dsl_demo suite, each row with a red twin against `dsl_demo_buggy.nex`. The
  three ChaseTheBug cases are `script-guard-func`, `script-mmu-func` and
  `script-isr-func`;
- the two DAPR recordings;
- a headless record → replay round trip;
- a recording from a real SDL window, in `script-replay-edge-func`.
