# 3.10.2 The Qt debugger

The Qt debugger is the debugger window with its panels, menus and toolbar,
in **`src/debugger/`** (target `jnext_debugger`, built when `ENABLE_DEBUGGER=ON`
in a Qt build). It reaches the machine only through the backend:
`DebuggerManager` and `DebuggerWindow` are constructed on the `Debugger` alone,
and `debug_qt_free_test` fails the run if any file there includes a core-layer
header or names `Emulator` ([3.9](09-debug-and-the-debugger.md)). For what the
window looks like and how to drive it, see chapter 6 of the user guide,
*The debugger*.

## The adapter: two clients

`DebuggerManager` holds the loop owner's `Debugger`, handed over by
`MainWindow::set_debugger()`. It is two clients of it.

**The window's client** is attached exactly while the debugger window is open.
Opening the window attaches it. What it then asks of the backend follows what is
on show (`DebuggerManager::apply_data_needs()`): call tracking while the Call Stack or
Variables panel is on show or a source Step Over or Step Out runs, the live raster
while the Video panel is, and the mixer source tap while the Audio panel is on show with its Scopes
sub-tab current (`AudioPanel::scopes_on_show()`; the panel's `sub_tab_changed` reaches
`panels_on_show_changed`, and the request is not made under `--silent`). Each request is sent only when it changes, from
`DebuggerWindow::panels_on_show_changed`, which fires once per switch of a group's tab (the dock that became visible announces it),
per close and reopen of a dock, and per change of floating.
`DebuggerWindow::panel_on_show()` is the one answer: a panel is
on show when the window is open and its dock is open and either floating or the shown tab of
its group (read from the group's tab bar). It is never `isVisible()`, which
stays true for a dock tabbed away behind another. A source-map load that
carries C variable records keeps tracking on whatever the window asks.
Closing it resumes a paused machine — whoever paused it — and
detaches. Every verb the window issues is attributed to this client. It is not
attached for the life of the process, because an attach arms the machine, and a
window that armed breakpoints while closed would make `--persistent-breakpoints`
the default (`debugger_persistent_bp_test` PBPUI-03 pins the opposite).

**The breakpoints' owner** is a non-arming observer client, attached by
`BreakpointModel` (`src/debugger/breakpoint_model.*`) for the manager's
lifetime. The GUI's breakpoints are its subscriptions: single-address
`Execute`, `Mem` and `Port` subscriptions (a `lo..hi` range on the first two, a port `mask`/`value`), and the
addressless `IntAck` and `Nmi` ones (the Interrupt and NMI types), and `AudioWrite` ones (the Audio Write type: a target, chip, register, value/mask and applied-or-dropped, as `BpAudio`), with `once = false`, and a condition when
the dialog gave one. A
breakpoint stops: action `Stop` and no handler. A *count-only* one is action `Continue`
plus a handler of the model that counts. READ, WRITE and READ_WRITE are one `Mem` subscription with an
access mask. An I/O address `00`-`FF` is a low-byte match (`port_mask 0x00FF`);
`0100` and up is exact. Because the observer never detaches and arms
nothing, a breakpoint survives closing the window, fires with the window shut
exactly when something else arms the machine, and costs a closed window
nothing.

`BreakpointModel::Type` and the codec's `BpSpec::Kind` are one numbering (a
`static_assert` pins it), and the codec owns the type-name table (`bp_kind_name()`)
and the port rule (`bp_port_mask_for()`): the model has no copy of either. Another
client's `IntAck` or `Nmi` Stop subscription is a typed but read-only row, with an empty
Address.

An Audio Write breakpoint's dialog fields map one to one onto `EventFilter` fields (`audio_filter()` in
`breakpoint_model.cpp`: the target to `audio_targets`, the chip, the register to `regs`, value and mask to
`value_match`/`value_mask`, *dropped only* to `audio_flags_all` and the default to `audio_flags_none`), and
`audio_of()` is its inverse: a subscription is the dialog's own row only when it is a filter the dialog can make
(a script's `reg 8..10` is listed read-only). The row text is `bp_audio_text()`, one function for the panel and
the codec's messages. The codec spells an applied AY register breakpoint as `on ay_write`, and every other audio
breakpoint (AY chip select, DAC, Any, dropped-only) as `on audio_write` with its target word, so saving never
refuses one.

**Hit counts need no backend counter** and follow the script engine's own split
(`account_static_stops` / `run_rule`). A Stop breakpoint stays a static Stop with no
handler (ZRCP's `other_breakpoint_at` and the step loops depend on that) and is counted
in the model's `on_paused()` from `PausedInfo::matched`, for its own ids only. A count-only
one counts in its handler, which captures the model (its destructor detaches the client,
which removes the subscription: SES-01). `extras_` holds what the backend cannot report
(which own ids are count-only), and `publish_()` prunes it and the counts with the listing.
`sync()` emits `hits_changed()` once when a count moved and the panel rewrites only its
Hits cells: never `changed()`, which would repaint the gutter every frame. A count dies
with its subscription (Edit = a new id) and is not saved. The `(type, address, space)`
API keeps meaning the plain breakpoint, and the gutters read plain members only, so a
count-only breakpoint at an address is a separate row. `QBPX-15` pins the GUI's counts to
the engine's `RuleView::hits` for the same rule.

**A breakpoint's identity is its full spec** (`BpSpec`: kind, address, range end, space, port mask, condition,
count-only). `add(const BpSpec&)` is idempotent on it, and a plain breakpoint and a conditional one at one address are
two rows. The `(type, address, space)` API and the gutters mean the *plain* breakpoint (`plain_()`: one address, the
address rule's mask, no condition). `extras_` (by id, own subscriptions only) holds what the backend cannot report:
count-only, the condition text and the shared slot its predicate writes a run-time error to. `type_of()` types a
subscription iff the dialog can make that exact one: another client's range or masked port is typed (so its Type and
Address texts read as before) but stays read-only, and its condition or handler stays typeless. A condition is compiled in
the kind's payload scope (`bp_scope()`, the checker's own `scope_of`) with `compile_expr`; the same
`bp_condition_problem()` check the dialog and the codec use refuses a text that does not read back as itself. A
run-time failure marks `hits_changed()` so the panel refreshes the Condition cell's tooltip.

**Run to Next Interrupt** (Debug menu, the `run_to_interrupt` keymap action, unbound by
default) is not a backend verb. `DebuggerManager::on_run_to_interrupt()` arms a
*transient* `IntAck` Stop subscription and calls `run()`: the transient is hidden from the
panel, exempt from the master switch, and dropped by the backend at the next stop or an
explicit `pause()` (the DeZog "arm, then continue" contract in `Impl::run_verb`). A refused
`run()` unsubscribes it. Rows: `QRTI-*` in `debugger_verbs_test`, `QKM-RTI-01` in
`debugger_keymap_test`.

The model also converts its own rows to and from the breakpoint file codec
(`script/bp_script.h`, see [3.10.6](13-the-debugger-scripting-language.md)):
`script_specs()` returns them as `BpSpec` in list order, and `add_specs()` adds a
file's breakpoints to the current set, applying the file's On state to each and
reusing a source-line group already armed on the same places (`add_source_line()` is
not idempotent). A source-line row is saved by the text it was set with, which the
model keeps per group (`group_lines_`) and the codec checks against the source map's
resolution. The manager's `on_save_breakpoints_script()` / `on_load_breakpoints_script()`
behind the Breakpoints menu's *Save as Script...* / *Load from Script...* do the file
dialogs, the write (`QSaveFile`) and the warning boxes; the last path is
remembered for the session only. Rows: `QBPJ-*` in `debugger_verbs_test`.

The Breakpoints panel, the disassembly gutter and context menu, and the window's
Breakpoints menu all edit this one model. The panel lists every client's
subscriptions; another client's are read-only and named by client id. The
master switch is the backend's (`set_master_enabled()`).

**The emulator window's Pause client** is a third Qt client, owned by
`MainWindow` rather than the adapter, so it exists in a Qt build with no
debugger too. It is a non-arming observer, attached lazily on the first press of
Machine > Pause (Alt+U or the Pause key) and detached with the window. With the debugger window
shut, the action pauses and resumes through this client; with it open, the action
calls the adapter's `on_pause()` / `on_run()`, the same verbs as the forwarded F9
and F5 keys. In a build with no debugger it is also the only way, from the GUI, to resume a
pause made by a magic breakpoint or a script.

## The pause state is pulled

A pause the window did not cause still opens it, with one exception: a pause
whose `by` is the emulator window's Pause client
(`set_emulator_window_pause_client()`; matched on the client id, so another
Gui or observer client still opens it) is exactly what that control exists to
make without the window. `check_breakpoint_hit()` reads
`state()` once per tick, after the pump, and brings the window to it in both
directions. A pause it has not shown gets the pause-edge sequence, opening the
window first if it is closed: a breakpoint, a magic breakpoint, a persistent
breakpoint, another client's pause. A resume it did not cause gets the running
sequence. What the window last showed is the one piece of state the adapter
keeps for this, and it is presentation state, not a copy of the machine's.
`apply_pause_state(bool)` is the one place both sequences live.
`MainWindow::sync_pause_state()` pulls the same `state()` once per tick, from
`QtApp::TickEffects::post_frames()`, for the Pause checkmark and the status
bar's Paused cell, with or without the debugger built in.

The listener records and returns: a listener runs inside `pump()` and does no window-wide UI
work. A breakpoint change another client made arrives as
`SubscriptionsChanged`; the model records it and the tick publishes it. `Reset` records a
restart of the CPU panel's T-state count and draws that one label.

## Panels

`DebuggerWindow::create_panels()` creates eighteen:

| Panel | Reads | Writes |
|---|---|---|
| CPU Registers | `registers()`, `paging_ports()`, `ula_screen_regs()`, `time()` (`tstates_total`), `time_epoch()` | `set_register()`, one register per call: an overlay `QLineEdit` over the value labels, a click on a flag (`reg_edit.h`); a click or the menu on an address-like value asks the window to show it (Disassembly, Memory, Source) |
| MMU | `mmu_slots()`, `paging_ports()` | — |
| Disassembly | `disasm_one()` over `memory_reader()`, with symbols, the PC line's hint (`disasm_hint::pc_hint()` over `registers()`, `memory_reader()` and `operand_reader()`), where the PC goes (`disasm_hint::pc_transfer()`, the destination marker), Follow (`disasm_hint::follow_target()`) and Back/Forward (`NavHistory`, `nav_history.h`), columns Mem, Addr, BP column (the breakpoint gutter), [Label], mnemonic, opcode bytes, and a selection you can copy as assembly | breakpoints, through the model |
| Memory | `peek(MemSpace::cpu())`, or a slot's or NR page's backing store; the whole view for Find, the block for Save | `poke`, one per chunk (`memtools::split_block`) |
| Stack | the words at and above SP, through `peek` | — |
| Call Stack | `call_stack()`, a shadow stack: a CALL, RST, INT or NMI opens a frame; a RET that lands on the newest CALL's return address (or the newest INT or NMI frame's interrupted PC) ends that frame, any other taken RET ends every frame whose return slot is below SP, and an esxDOS call the shim services ends its RST frame; a JP (HL)/(IX)/(IY) onto the newest CALL's return point, or taken with SP above its slot when the routine has stored no copy of its return address above SP (a callee prologue's PUSH or EX (SP)), ends that frame (sccz80's `EX (SP),HL` / `POP r; JP (r)` helpers and `l_case`; a `__z88dk_callee` body's internal jumps keep it); a routine that drops its return address and leaves by a direct JP keeps its frame until a later RET ends it by SP | — |
| Watches | byte, word or long at user addresses, through `peek`; an Expression row (`script::eval_expr()` at every refresh, paused or running; the dialog checks it with `compile_expr()` in the `None` scope); a C variable row (`read_c_value()`, `c_frames()`, `c_variables_status()`), read only while paused | — |
| Breakpoints | every client's subscriptions, through `BreakpointModel` | the GUI's own |
| Video | `raster()` in all four counter domains plus the ULA fetch phase, and `render_layer()` for each of the eight views | — |
| Sprites | `sprites()` | — |
| Graphics | `pattern_ram()`, `palette()`, `nextreg_peek()` (NR 0x43, 0x4B, 0x4C, 0x14, 0x6B, 0x6F), `peek(MemSpace::page())` of pages 0A/0B/0E, `active_ula_palette_bank()`, `palette_priority()` (the Palettes `Pri` column), `rgb333_to_argb()`; the decoders in `src/debug/gfx_decode.*` | — |
| Copper | `copper()` | — |
| NextREG | `nextreg_peek()` for the whole register file | `nextreg_write()` |
| Audio | `audio_state()`, `ctc_state()`, `dma_state()`, `ay_mode()`, `audio_log_entries()`, `audio_log_enabled()`, `audio_log_export()`; the Scopes tab (`AudioScopeView`): `audio_scope_samples()` | `set_audio_mute_mask()`, `set_audio_channel_mute_mask()`, `clear_audio_drops()`, `set_audio_log_enabled()` (from `DebuggerManager::apply_data_needs()`, only while the Log, Tracker or DAC & Beeper sub-tab is on show: `AudioPanel::log_on_show()`, `tracker_on_show()` or `dac_on_show()`, one request bit so the ring survives a switch between them, re-run on `AudioPanel::sub_tab_changed()`); DAC & Beeper's Pacing and Sample stream groups are `AudioStreamView`, which fetches the log incrementally (it asks from the newest seq it holds and starts over when the ring no longer holds it, the rule of `AudioLogView`), keeps the markers and the DAC entries of the last second and calls `dac_stream_stats()`; the panel emits `show_in_disassembly_requested` for a CPU-written dropped-write row and a CPU-written Log row, and `rewind_to_frame_requested` for a double-click on a rewindable Tracker row, which the window connects to `DebuggerManager::on_rewind_to_frame()`; the manager requests the source tap with `set_audio_scope_enabled()`, only while the Scopes sub-tab is on show (`AudioPanel::scopes_on_show()`); the Scopes tab's stems row (`AudioScopeView::start_stems_recording()` / `stop_stems_recording()`, `stems_record_start()` and `stems_record_stop()`) is a recording of the backend, not a view request, so a tab switch or closing the window does not stop it and `refresh()` re-reads `stems_recording()` |
| Script | the `ScriptHost`'s loaded scripts, their rules and hits, the verdict line and the script log | load, reload, unload, record |
| Source | `source_location()` (a pointer into the store) for the PC, and the source file it names | the source steps and loads, through `DebuggerManager` |
| Symbols | `symbols().symbols()` (the toolchain's labels and the user's), `shown_name()`, `source_page()`, `source_map().lookup()`, `state_revision()` | — |
| Variables | `c_frames()`, `c_locals()`, `c_globals()`, `c_children()`, `c_variables_status()`, `call_stack()`, `mmu_slots()`: the C variables of a call frame and the globals, as a tree, a value editable in place through `write_c_value()` ([3.9.5.7](09-5-source-level-debugging/07-frontends.md)) | — |

Five panels (CPU, Disassembly, Stack, Call Stack, Variables) update only while paused:
reading the register file every frame while the machine runs produces a blur,
at real cost. Everything else refreshes on `DebuggerManager`'s timer, except
the two views of the breakpoints.

**The CPU panel's T-state counter.** Where a count starts is a frontend choice, as with ZRCP's partial
counter (`get-tstates-partial` keeps its own base over `time().tstates_total`): the start point and the
Accumulate policy live in `jnext::TstateCounter` (`src/debugger/tstate_counter.h`, pure, no Qt), fed by
`CpuPanel::refresh()` on every paused redraw, so any stop counts, whoever caused it, and a redraw that moves no
time changes nothing. One mechanism detects a discontinuity: `Debugger::time_epoch()`, a token the Emulator
re-takes (from a process-wide counter, so a cold boot's new machine never repeats one) wherever time moves
without executing: `load_state()` (Step Back, a rewind in either direction, another client's
`load_state_bytes()`, a `.jns` restore, which runs through it), and a hard `init()` (a cold boot, a hard reset, every in-place
snapshot or program load, whoever or whatever started it). The counter restarts at the first stop that sees a
new epoch. A soft reset leaves the epoch alone: the total runs on through one. Two restarts are pushed because
the epoch cannot say where they start: `Reset` (a cold boot while running: counted from the reset, not from the
next stop) and opening the window (nothing is observed while it is closed), both through
`CpuPanel::restart_tstate_count()`. Rows: `TSC-01`..`TSC-11` (`tstate_counter_test`), `INS-07-04`..`INS-07-10`
(each epoch bump site, a remote client's included), `QPN-CPU-05`, `QTS-01`..`QTS-13`.

**Editing the CPU panel.** The value widgets stay `QLabel`s in their layouts (the rows that read the panel find
them there). An edit opens one `QLineEdit`, in no layout, over the label (a double-click, or the context menu's
Edit Value...); Enter commits, Escape and focus-out cancel, and `set_paused(false)` cancels without committing:
a value typed against one stop must not be written into the state after it. What a field is, how its text is
read (`SymbolTable::resolve()` for the 16-bit ones, the rule every address box uses), the flag toggle and the
refusal text are in `jnext::regedit` (`src/debugger/reg_edit.h`, pure, no Qt; `reg_edit_test`). A commit calls
`Debugger::set_register(client_, ...)`, one register per call (IFF is two), and only for a changed value: the
backend logs one `MUTATE` line and bumps `state_revision()`, so the next paused tick redraws every panel from the
register file, with no refresh path of the panel's own. The client is the window's (`set_panels_client()`). A
parse error or a refusal (RZX recording or playback) is the panel's `message()` signal, which the window shows with
`show_rewind_refusal()`: the one status message `update_rewind_ui()` does not rewrite. Rows: `REGED-01`..`08`,
`QREG-01`..`13`, `QREGW-01`..`04`.

**Navigation (Follow, Back, Forward).** `disasm_hint::follow_target(r, at, code, data)` (`src/debug/disasm_hint.h`, Qt-free,
beside `pc_hint()` and sharing its DD/FD prefix walk) says what Follow does on the instruction at `at`: a code address
(JP, CALL, JR, DJNZ and RST targets, a conditional's whether or not it holds; `JP (HL)/(IX)/(IY)`; RET, RETI and RETN
through `data`), a data address (the one memory operand `pc_hint()` reports) or nothing (`JP (C)` needs a port read, which no
debugger read does). The PC line reads its operand through `operand_reader()`, any other line through a `peek(Cpu)` reader (one helper, `follow_reader.h`, for the Disassembly and the Source tab).
History is `jnext::NavHistory<Loc>` (`src/debugger/nav_history.h`, pure; depth 100): the Disassembly's `Loc` is its top
line and caret, so Back is exact; the Source tab's is the address of the cursor line's first instruction mapped now. What
records is one rule: a jump the user (or another panel on their behalf) made through `show_address()`, the Address box or
Go to PC; the automatic re-centre on a stop, scrolling and the keys do not. The window's Follow, Back and Forward are
bindable actions (`follow`, `go_back`, `go_forward`; F12, Alt+Left, Alt+Right) installed by `apply_keymap()`, listed in the Go menu
(with Symbols, which raises the Symbols tab), acting on the Source tab when its text has the focus. A memory operand goes through
`show_in_memory_requested()` to `MemoryPanel::show_address()`, which leaves a slot or page view first. Rows: `FOLW-01`..`09`,
`NAVH-01`..`08`, `QNAV-*`, `QSRCN-*`, `QNAVW-*`.

**The Symbols tab** (`symbols_panel.cpp`) lists `symbols().symbols()` and rebuilds its rows only when `state_revision()`
moved; the greying of a paged label whose page is not what `source_page()` reports at its address is redone on every
refresh, because a page can be mapped with no revision change. It never jumps to an unmapped label (Show in Disassembly, Memory and Source are all disabled for one): the Disassembly and the
Source tab show the CPU's map. Rows: `QSYML-*`.

**Refresh cadence.** Running, `DebuggerManager::refresh_panels()` (`debugger_manager.cpp:1529`)
redraws the window on every `REFRESH_INTERVAL`-th tick (12, `REFRESH_INTERVAL`, `debugger_manager.h:539`: ~4 Hz). Paused, it
redraws only when a *stamp* changed since the last redraw (`paused_stamp()`, `debugger_manager.cpp:1514`; `PausedStamp`,
`debugger_manager.h:394`), and calls `update_actions()` on every tick, since their inputs (an RZX started from
the main window, the rewind buffer freed) have no verb. A paused machine with nothing happening used to redraw
everything, the Video tab's composited frame included, fifty times a second. A panel that is not on show (a closed
or tabbed-away dock) is not refreshed at a stop, in the local window as in a remote one; it refreshes when it comes
on show, and the NextREG panel reads only the rows it displays, again on a scroll or a resize. The Audio panel is the one
exception to the running cadence: while the window is open, the Audio dock is on show (`panel_on_show()`) and its
Chips sub-tab is the current one (`AudioPanel::chips_on_show()`), `refresh_panels()` calls
`AudioPanel::refresh_live()` on every tick, so the decoded chips follow the music. It is a refresh of its own,
counted by `take_audio_live_refresh_count()`, not a `refresh_window()` call, so no other panel's cadence moves.
With the Scopes sub-tab current instead, the same place calls `AudioPanel::refresh_scopes()` (counted by
`take_audio_scope_refresh_count()`): `AudioScopeView` fetches two 882-sample windows with
`audio_scope_samples()`, finds the latest rising edge through the middle of the block's range
(`scope_trigger()` in `src/debug/audio_math.h`, which free-runs when there is none and the lamp says `free`)
and draws one window from it, with a peak and RMS meter per source (`scope_meter()`, `audio_source_scale()`).
The stamp is:

- the whole CPU register file, compared field by field (a direct core write behind the backend, as the tests and
  host actions make);
- the master clock, `time().master_cycle` (steps, run-to, rewinds);
- the backend's `state_revision()`, a counter that `Impl::bump_revision()` advances (about forty call
  sites in `src/debug/`: `git grep -n 'bump_revision()' -- src/debug`) for every MUTATE line of any client (`log_mutate()`, `log_mutate_range()`), a cold boot
  (`on_cold_boot_done()`), a landing `recheck()` applied, and the metadata verbs: `load_map()` and
  `clear_symbols()`, `load_source_map()`, `clear_source_map()` and `load_program_sidecars()`, every
  subscription verb (`subscribe`, `subscribe_source_line`, the group, enable and master switches), the
  trace, call-stack, coverage and rewind settings, attach and detach, and the magic and persistent
  breakpoints, the annotation verbs (`set_user_label`, `remove_user_label`, `set_user_comment`,
  `replace_annotations`) and the audio verbs (`psg_record_start`/`stop`, `set_audio_log_enabled`,
  `audio_log_resize`, `set_audio_scope_enabled`, `stems_record_start`/`stop`). A map or SLD load needs no special call: it bumps the revision, so the tick redraws;
- the host-input epoch (`input_epoch_`): `DebuggerManager::eventFilter()` (`debugger_manager.cpp:244`), installed on `qApp`
  while the debugger is enabled, counts key press and release, shortcut, mouse-button press, release and
  double-click, and wheel events anywhere in the application. It is the generic catch-all for host-side
  changes made on user input (the CPU-speed menu writing NR 0x07). Mouse *movement* is not counted: hover
  and Kempston mouse capture must not redraw a paused window;
- a flag, `source_file_changed`: whether the loaded source file's modification time differs from the one
  loaded (`SourcePanel::file_changed_on_disk()`, `source_panel.cpp:626`), so an edit on disk still shows.

`refresh_window()` (`debugger_manager.cpp:1509`) takes the stamp after the redraw, because a panel may itself touch the backend and
that must not read as a change at the next tick. A change of the Source tab's own view that moves nothing in the
machine (a colour scheme, `follow_pc()`) repaints the tab itself. `take_panel_refresh_count()` counts the
redraws; the `ticks:` line reports it as `panel-refreshes=`. The emulator window's half of the same issue,
the framebuffer generation and the upload gate that stops a paused machine re-presenting an unchanged frame,
is in [2.3](../02-architecture/03-a-frame-end-to-end.md).

**The window's structure: docks.** `DebuggerWindow` keeps the menu bar, the bottom button bar and the rewind toolbar.
Its central widget is a `QScrollArea` whose widget is `dock_host_`, an inner `QMainWindow` with `Qt::Widget` flags:
docks cannot sit in a scroll area of the window that owns them, and docks on the outer window would make its minimum
the sum of theirs, the unshrinkable window again. The host's central widget is the Disassembly box (Qt does not
support a main window without a central widget, and every stop lands in the Disassembly); every other panel is the
widget of a `QDockWidget` in `docks_`, built in `create_panels()` from one table whose order is
`jnext::dock::kPanelIds`. Adding a panel is one row in that table plus its token in `kDefaultLayoutText`
(`src/debugger/dock_layout.h`); the Window > Panels menu lists each dock's own `toggleViewAction()`. Nesting is off (Qt's default),
the tab bars are on top, both bottom corners belong to the bottom area. Anything that raises a panel (Follow on a
memory operand, Show in Source, Go > Symbols, Debug > Source > Open Source File) goes through `raise_panel()`, which
reopens a closed dock and makes it its group's shown tab. Two Qt facts shape the code that reads the window:
a floating dock is a window of its own that Qt leaves on screen when its main window hides
(`hideEvent()` parks it in `parked_floats_`, `showEvent()` brings it back through `place_floating()`); the debugger's
window shortcuts keep working with the keyboard in a floating panel without help (measured, `QDOCK-11`). Three smaller facts: whether the tab bar
of a dock group scrolls is the style's choice (`SH_TabBar_PreferNoArrows`: off with Fusion, on with the macOS style), and
a bar that does not scroll has a minimum width equal to the sum of its tabs (`tune_tab_bars()` turns the scroll buttons
on, whenever Qt creates a bar; `QDOCK-19` runs under a style that prefers no arrows); a tabbed-away dock is not laid out until it is shown and keeps the size it was
created with, so `size_hidden_tabs()` gives it its group's size (a panel that is read while it is not the shown tab,
as the screenshot tool and some rows do, is then drawn at a real width); and the left column's panels carry an
explicit minimum width of 380, as the tab widget they replaced did, because a page's own `minimumSizeHint()` (Video's
is 700) would otherwise make the column wider than the widest page wants. A tabbed-away dock is still
`isVisible()` (Qt moves it off screen instead of hiding it); a consumer that needs to know whether a panel is on show
must use `QDockWidget::visibilityChanged()` or `visibleRegion()`, never the panel's `isVisible()`. The Graphics panel is the one consumer today: it draws only while on show (`on_show()` in `graphics_panel.cpp` asks the group's tab bar) and the window connects its dock's `visibilityChanged(true)` to a redraw, since selecting its tab sends the panel no `showEvent()` and a paused window that did not change is not redrawn.

**The saved layout.** `[debugger] layout` in `jnext.conf` is one line of plain text in a grammar of our own, not
`QMainWindow::saveState()` (a binary Qt blob that depends on the Qt version): `"v1" { area | float | closed }`, in
any order on input and canonical on output (areas, then floats, then closed). An area is `left|right|top|bottom
v|h THICKNESS` followed by groups, each `tabs EXTENT` and its tab IDs, the shown one marked `*`; a float is
`float ID X Y W H`; `closed ID` is a closed panel; the numbers are 0 to 32767 (X and Y down to -32768). The grammar,
`parse()`, `format()`, `complete()` and `default_layout()` are in `src/debugger/dock_layout.h`, Qt-free and tested by
`dock_layout_test` (`DLAY-01`..`12`). A value that is not `v1` or does not parse is refused whole and the default is
used; an unknown ID is dropped; a panel the value does not name (a layout saved before the panel existed) is added by
`complete()` to the group of its first default group-mate that is docked, else as a new group of its default area;
the first place of an ID named twice wins. `capture_layout()` reads Qt's own state (`dockWidgetArea()`,
`tabifiedDockWidgets()`, the group's `QTabBar`, `isFloating()`, `geometry()`) and clamps the numbers into the
grammar's ranges, since `format()` does not validate; `apply_layout()` docks every panel afresh and applies the sizes
once the host has been laid out (`apply_dock_sizes()`, queued from the first show: `resizeDocks()` before that is not
applied). A floating panel is clamped so its whole frame is inside a screen. A closed panel reopens at its default
place in a new session. The value is read through the same comma-joining rule as the other free-text keys, because
QSettings hands a hand-edited value with a comma back as a list. Rows: `QDOCK-01`..`14` in `debugger_dock_test`.

**The window's opening size.** A window opening at its default size grows to the size where
nothing scrolls, if the screen has room (`DebuggerWindow::grow_default_size_to_natural()`,
queued from the first `showEvent()`); a size restored from the config file is left
alone. The size is *measured*: the scroll ranges are the amount of panel area out of view, and the left dock area
is widened by what its panels' `sizeHint()` lack: the minimum width of the panels docked left and right is raised to their `sizeHint()` for the
length of the fit (`fit_raised_`, given back by `end_fit_()`), the host's minimum then grows, and the scroll pass
widens the window by the scroll range; a column found wider than its widest page afterwards is trimmed back with
`resizeDocks()` (a dock area keeps its width when the window widens, so there is no share to measure and the result
does not depend on the order of the passes; bounded by `kMaxInitialFitPasses` = 4
(`kMaxInitialFitPasses`, `debugger_window.h:295`) and `kMaxWidthFitPasses` = 8 (`kMaxWidthFitPasses`, `debugger_window.h:324`)). The frame, not the client area, must fit the screen
(`jnext::clamp_window_size_to_screen`). A window manager can answer the fit's requests late and out of order,
so the fit is bounded in time as well: a resize to a size the fit asked for or started a pass from
(`fit_sizes_`, `fit_known_size_()`) is the manager's answer, not the user's, and the request is asked again,
at most `kMaxFitEchoes` = 6 times: the answer queues a pass, and the pass asks again and counts it, once
(`resizeEvent()`, `debugger_window.cpp:631-641`); any other size is the user's and ends the fit
(`end_fit_()`, `debugger_window.cpp:612`). The fit also ends by itself `kFitGraceMs` = 1000 ms after its last pass started (every
pass restarts that wait, `kFitGraceMs`, `debugger_window.cpp:668-673`), after which every size is the user's and the remembered sizes are
dropped; the grace does not end the fit while a pass is still queued (`fit_passes_queued_`, `queue_fit_pass_()`), so a stalled event loop cannot
cut the fit short between a pass and the one it queued. Rows: `GR-06` (a stale answer inside the grace window is asked again), `GR-07` (after it every size is the user's), `GR-08` (an earlier request landing while a pass is queued), `GR-09` (a user resize while the fit runs stands), `GR-10` (each late answer counts once: the 7th stands) and `GR-11` (a loop stalled past the grace window does not end the fit), `GR-12` (the bound holds on the pass's own path), `GR-13` and `GR-14` (the grace waits for the pass a re-ask, or a late answer, queued), in `debugger_window_grow_test`; `GR-09` to `GR-14` use a window no window manager sees.

**The breakpoint views follow the model.** The Breakpoints list and the
disassembly gutter follow `BreakpointModel::changed(kinds)`, so a breakpoint
appears the instant it is set. `kinds` is the set of event kinds whose *listed*
state changed, found by diffing the backend's `subscriptions()` listing against
the last one published: the list acts on any kind, the gutter only on
`Execute`. A transient subscription (Step Over, Run to Here) is not listed and
notifies nobody; a master-switch flip notifies every kind. Every model mutator
publishes before it returns, so a new call site cannot forget to repaint. The
backend's `SubscriptionsChanged` push carries the *live* kinds, not the changed
ones, which is why the model diffs rather than trusting it.

**Writes are mutations.** A NextREG edit is `nextreg_write()`, so the register's
own handler runs exactly as for `NEXTREG nn,n`. A Memory hex edit in the CPU
view is `poke(MemSpace::cpu())`, which writes through the live map. Both are
attributed to the window's client — to no client while the window is closed;
`DebuggerManager::set_panels_client()` keeps the three writing panels told —
and each produces a `MUTATE` line. Both are refused while an RZX records or
plays: the NextREG cell shows the register's value again at the next refresh,
and the Memory byte does not change.

**A refused rewind says why in the status bar.** `DebuggerManager` is also a
`Listener` of the window's client, installed at attach and removed before
detach, and only its `on_log` does anything. It records a line that starts with
`REWIND REFUSED: ` ([3.9.1](09-1-the-backend-api.md)), minus that prefix and
the backend's ` [client N]` tag, and does no UI work in the push.
`on_step_back()` and `on_rewind_to_frame()` serve Step Back, Frame Back and the
slider. Each first clears the recorded line and any refusal still on show
(`DebuggerWindow::clear_rewind_refusal()`), because that refusal described the
previous verb. Each then calls the verb, and on a benign refusal hands the
recorded line to `DebuggerWindow::show_rewind_refusal()`.

That puts it in the debugger window's status bar for `kRewindRefusalMs`
(10 s), with no modal. Meanwhile `update_rewind_ui()` leaves the status bar
alone, instead of writing its rewind status line there on every tick.
`RefusedCorrupt` is reported differently: a "Rewind Failed" modal and a line in
the main window's status bar. `debugger_verbs_test`'s `QRF-*` rows pin each
reason's text, the hold and the clear.

**The Memory panel's slot view reads the physical backing store.** For a slot it
uses the `space` and `space_offset` that `mmu_slots()` reports — `Page{nr_page}`
for a RAM slot, `Rom{...}` for a ROM slot, whose `poke` is refused — at
`space_offset + (addr & 0x1FFF)`. It never composes a space from
`effective_page` and `is_rom`. So an overlay over the slot (DivMMC, Multiface,
Layer 2) does not show in it, and its "Page..." item reads any NR page, mapped or
not.

**The Video panel draws through the backend.** Each layer view is
`render_layer()` ([3.9.1](09-1-the-backend-api.md)). The panel keeps the
presentation: the `QImage`, the dark "not yet rendered" rows, the checkerboard
under every alpha-0 cell, the scaling, the red raster line and the titles.
Paused at a frame boundary (`Debugger::at_frame_boundary()`, raster row < 0) it
renders all 256 rows with no raster line: `begin_new_frame()` has not yet
re-baselined the per-scanline change logs, so they still hold the frame that just
ended. Paused in the top vblank of a frame in progress, it shows the placeholder.
Its raster block shows `hc`/`vc`, `hc_ula`/`vc_ula`, `cvc` and `phc` side by side,
each labelled with the VHDL signal it mirrors; `cvc` is labelled as what NR
0x1E/0x1F report. The derivation lives in `src/debug/raster_state.*` and takes
the live `VideoTiming` by reference, so there is no second table of raster
constants in `src/debugger/`.

**Which memory an address is in.** Every view names the memory behind an address through
`debug/long_address.h`, by way of `src/debugger/memory_text.h`; `DebuggerWindow` holds one
`AddressStyle` (Debug > Physical Addresses) and hands it to each panel and to the `BreakpointModel`.
Which space each view prints, and the columns that were added, are described in
[3.9.5.7](09-5-source-level-debugging/07-frontends.md).

### The Audio panel

`AudioPanel` (`src/debugger/audio_panel.cpp`) is a Sources strip (the five source mute boxes) above a
`QTabWidget`: Chips, DAC & Beeper, Log, Tracker and Scopes. No sub-tab is a placeholder (Scopes, the
last one, is `AudioScopeView`). The panel owns no audio state: every number comes from one `Debugger::audio_state()` per
refresh, and every note from `audio_math.h`, so the panel and a test read the same decode.

- **Chips** has the `.psg` row on top (`AudioPanel::start_psg_recording()` / `stop_psg_recording()`, which call
  `psg_record_start()` and `psg_record_stop()`; like the stems it is a recording of the backend and `refresh_psg_()`
  re-reads `psg_recording()`), and draws the three chip blocks from `AudioState::chips`, the nine channel rows (period, note and
  cents, T and N gates, volume or `Env`, a level bar from `AyChannelState::amplitude`) and the envelope line.
  Its Hex box swaps the table for the raw `regs` of the three chips.
- **DAC & Beeper** shows the DAC bars, the port-family and beeper lamps, the Pi and host lines, and the
  dropped-write table, one fixed row per `AudioDropReason`; a CPU-sourced row double-clicks into the
  Disassembly, and **Clear** calls `clear_audio_drops()`. `audio_drop_reason_text()` is shared with the Log
  tab, so the two cannot word a reason differently. Its Pacing group lists the CTC channels and the DMA with
  their computed rates (`ctc_state()`, `dma_state()`), and its Sample stream group is `AudioStreamView`, which
  fetches the log incrementally like Log and calls `dac_stream_stats()` ([3.4](04-audio.md), The sample stream).
- **Log** is `AudioLogView`, a `QAbstractTableModel` mirroring the backend ring: `refresh()` appends the
  entries newer than the row it holds and replaces everything when that row is no longer in the ring (an
  overflow, a rewind landing, a rebuilt ring). The filters sit on a proxy model; Export calls
  `audio_log_export()`.
- **Tracker** is `AudioTrackerView`: it groups the log with `AudioFrameAccumulator` and mirrors it through
  `fetch_audio_log()`, as Log does ([3.4](04-audio.md), Frame grouping and the tracker). Under its table a
  player timing strip (min / avg / max over a window of frames, the selected row's details, a dot plot) is
  computed by `update_timing()` from the model's own frames with `audio_timing_stats()`.
- **M and S** per channel call `set_audio_channel_mute_mask()`. A solo is the mask "everything but that
  channel": `channel_solo_clicked()` saves the mask it found (`pre_solo_mask_`) and un-solo restores it, a solo
  moved to another channel keeps the first saved mask, and any live mask that is not exactly a solo ends the
  solo (a script, another client), so restoring never undoes that change. The buttons follow the live mask.

What the panel asks of the backend follows the sub-tab on show. `DebuggerManager::apply_data_needs()` requests
the write log only while the Audio panel is on show with Log, Tracker or DAC & Beeper current (`AudioPanel::log_on_show()`, `tracker_on_show()`,
`dac_on_show()`: one request bit, so a switch between them keeps the ring), and drops
the request otherwise; the panel's `sub_tab_changed` signal makes the manager re-derive it. Chips is the one
sub-tab with the per-frame refresh described under the running cadence above.

## The key bindings are data

No shortcut in the debugger window is written at its call site. The inventory is
a table in `src/debug/debug_keymap.cpp` — each action with a config-file id, a
label and a compiled-in default — and `DebuggerWindow::apply_keymap()` is the
one place that pushes a `jnext::dbgkeys::Keymap` onto the `QAction`s. It also
rewrites every toolbar caption and tooltip that quotes a key, so `F5: Continue`
is generated from the binding rather than typed next to it.

**The model is Qt-free and lives in `jnext_debug`**, not in `src/debugger/`,
because `src/gui/` has to read and write the same table with
`ENABLE_DEBUGGER=OFF`: `AppConfig` must round-trip `[debugger_keys]` in a
debugger-less build, or the Preferences dialog would wipe a user's bindings. And
not in `src/gui/`, because `ENABLE_QT_UI=OFF` with `ENABLE_DEBUGGER=ON` is a
real build combination. The Qt conversions sit in the header-only
`src/qt/debug_keymap_qt.h`.

**The vocabulary is bounded.** `Key` is an enum of function keys, letters,
digits and named keys, not a mirror of `Qt::Key`. That lets `parse_combo()`
refuse a value by name, makes `render_combo()` canonical, and makes the grammar
testable without a widget. `validate_combo()` refuses the combinations that
would break something else: anything without Ctrl, Alt or Meta that is not
`F1`-`F12` (the Memory panel types hex with bare keys), `Alt`+letter (the menu
bar's), `Alt`+`1`..`8` (the script host keys), `Ctrl+C` / `Ctrl+A`, and, where
the host modifier is Command, Command+`L` (Reload Last File).

**A chord both windows bind is a warning, not a conflict.** `Qt::WindowShortcut`
matches against the active window, and each window keeps its own binding, so a
chord the emulator window binds (`harvest_host_chords()` reads them off the real
`QAction`s) is accepted with a warning. Two actions in *one* window's map are a
conflict: Qt dispatches identical sequences round-robin and breaks both. The
Preferences tab refuses such a capture. `build_keymap()` resolves a hand-edited
file deterministically — explicit beats default, the earlier action beats the
later, the loser is left unbound — and every refusal becomes a `LoadIssue` that
`MainWindow` logs at error level and the tab lists.

**File > Reload Last File is not a keymap action.** The debugger window's File menu holds its
OWN `QAction`, carrying the host chord (`host_shortcuts::sequence()`, Alt+L; Command+L on
macOS). `DebuggerManager::set_reload_action()` hands the manager the emulator window's
`reload_last_action_`, and `DebuggerWindow::set_reload_source()` connects the two: triggering
forwards to that action, and `QAction::changed` mirrors its enabled state. So there is one
handler (the File > Open route, with the Recent Files bookkeeping) and one enabled state.
Two designs were rejected. One shared `QAction` would be invisible to the guards, which walk
`findChildren()` of the debugger window, and `jnext_debugger` cannot name `MainWindow`.
`Debugger::load()` is an in-place load with no Recent Files bookkeeping, and it drops the
`SidecarLoad`, so a refused map would only be logged.

`MainWindow` keeps the map in effect in `debug_keys_`. Both its forwarding of
the five execution keys (`run`, `pause`, `step_into`, `step_over`, `step_out`)
and the push into `DebuggerWindow::set_keymap()` read that member, so the two
windows cannot disagree. The five source-step actions are keymap actions too
(`source_step_into` and the rest), but they are debugger-window only: the
forwarding stays at the five instruction-level keys.

## Symbols

The Map menu also imports and exports skoolkit control files and Ghidra symbol files: see [3.9.5.4.7](09-5-source-level-debugging/04-7-skoolkit-and-ghidra-exports.md).

The Map menu loads into the backend's one table with `load_map()`, and the Disassembly, Call Stack and
Breakpoints panels read `symbols()`. A breakpoint set on a symbol keeps its name in the list, and a symbol
any other client loads shows in the panels too. What each loader reads is
[3.9.5.4](09-5-source-level-debugging/04-formats.md); the Qt side is only the naming:

- The panels name an address in the memory that supplies it now (`Debugger::source_page()`), through
  `disasm_text::symbol_namer()` for the disassembly; a Breakpoints row uses its own page when it has one,
  a Call Stack frame the page its target was entered in, and a breakpoint dialog keeps the page of a name
  assembled for one (`resolve_key()`). The address fields of the breakpoint and watch dialogs go through
  `SymbolTable::resolve()`.
- A z88dk C symbol is shown by its C name (`lookup()`, design 10.6). The Disassembly copy asks
  `symbol_namer(..., true)` for the assembler name so the paste still assembles, the watch dialog labels an
  auto-filled watch with `SymbolTable::shown_name()`, and the Source tab's word menu offers the shown name
  too (rows `QCN-01` to `-05`, `DCN-01`/`02`, `QMAP-08`).
- The three Map > Load MAP File items (Z88DK, Simple, sjasmplus) are three handlers in `DebuggerManager`,
  each calling `load_map()` and then `refresh_panels()`. The Breakpoints Symbol column and the Call Stack's
  target names are computed in the panels' own `refresh()`, so a load that skipped it left the previous names
  on a paused machine (rows `QMAP-05` and `QMAP-06`). A file refused rather than unreadable has the
  backend's reason appended to the failure box (`on_load_map_z88dk()`, `on_load_map_simple()`, rows `QMAP-07`).

## Labels and comments of your own

The Disassembly and the Source tab share one menu builder, `add_annotation_actions()`
(`src/debugger/annotation_menu.cpp:77`), for Add / Rename Label…, Remove Label and Add / Edit Comment…;
`DisasmPanel` draws a **Label** column and the first line of a comment, and **Map ▸ Open / Save / Save As
Annotations** and the quit question about unsaved changes are `DebuggerManager`'s. The mechanism and its rows
are [3.9.5.4.6](09-5-source-level-debugging/04-6-user-annotations.md), section 10.

## Source

The Source tab (`source_panel.*`) shows the PC's line from the backend's source map and carries the
source-step buttons; it holds no state of its own beyond the loaded file, its modification time, where the
view was last put, and the sidecar reason `report_sidecars()` gave it. Its refresh, the file search path, the
highlighter and colour schemes, the gutter and breakpoint rows, the context menu, the selection sync with the
Disassembly and the Debug > Source actions are described in
[3.9.5.7](09-5-source-level-debugging/07-frontends.md), with the mechanism behind each. The menu tree and the
bindings are pinned by `debugger_accel_test` and `debugger_keymap_test`.

## Memory coverage

**Debug ▸ Coverage** (`Enable Coverage`, `Clear Coverage`) drives INS-21
(`mem_coverage_enable/clear`, [3.9.1](09-1-the-backend-api.md)); the check mirrors
the backend on every `refresh_panels()` and at construction, so a window built over
a backend that `--coverage` already switched on shows it ticked. All colours come
from `coverage_colors.h` (X green, R blue, W orange-red, the Source tint a pale
green), each through `palette_tint`; the Source tab alone takes its tint from the scheme
(`SchemeColours::coverage_line`: Light is `coverage_colors::exec_line()` of a light palette, Dark and
Borland their own dark greens, so every class colour reads on it, QSRC-195 clause 5, QSRC-200). The Disassembly paints a 3 px bar right of the
gutter separator on a line where `mem_coverage_fetch(addr)` has X, after the PC and
selection fills; the Memory panel asks `mem_coverage()` for each row through the
same `locate()` as the bytes and underlines each covered byte in thirds, X | R | W,
with a legend label in its top bar; the Source tab adds a full-width
`ExtraSelection`, in the scheme's tint, for each line in `executed_source_lines(file)` before the
current-line selection, so that one wins on its own line. Nothing is drawn while
coverage is off.

## Copying out of a custom-painted panel

The Disassembly panel paints itself, so there is no Qt text widget to inherit a
selection from. The selection is an **address range** — an anchor and a cursor —
not a pair of line indices, because the painted line list is rebuilt by every
scroll and refresh while an address survives all of them. The copied text comes
from `src/debug/disasm_text.*`, Qt-free, which re-disassembles the selected
range from live memory rather than reusing the painted lines, so a selection
copies in full after its lines have scrolled away. The same file holds
`apply_symbols()`, which the painter calls too, so the copied and the painted
text cannot drift. `debugger_disasm_copy_test` drives the real panel with real
events and reads the real clipboard.

## The PC-line hint

The hint at the end of the PC line (`[taken]`, `[($9005)=$3C]`) is computed by
`src/debug/disasm_hint.*`, Qt-free, so any frontend can use it and its suite runs
in every configuration. It is a small decoder of its own, next to `disasm.cpp`,
and `disasm_hint_test` pins the two together over the whole opcode space. The
rule for what counts as a memory operand is the operand the mnemonic names in
parentheses; ports, block transfers, `RRD`/`RLD`, `PUSH`/`POP` and the Z80N
opcodes get none. The instruction bytes are read through `memory_reader()` (the
bytes the CPU will fetch) and the operand through `Debugger::operand_reader()`,
the memory the instruction's own data cycles see. They differ at a DivMMC or
Multiface entry point, where the M1 has already switched the overlay
(`divmmc.vhd` loads `automap_hold` in the M1 and copies it to `automap_held` as
soon as MREQ goes high), and equal `peek(Cpu)` everywhere else. The panel
computes the hint in `disassemble_from()` and paints it only while paused, at
the comment's column; the user comment moves right of it.

Where a taken jump, call or return goes is `disasm_hint::pc_transfer()`, in the same
files: it is built from `pc_hint()` (a conditional is taken or not) and `follow_target()`
(every unconditional target), so no decoder is added. `Transfer::dir` is the unsigned
address compare, because the panel is a linear $0000-$FFFF listing (a `JR` that wraps
from $FFF0 to $0012 points up). `hidden` is set for `RET`, `RETI`, `RETN` and `JP (rr)`,
whose target the line does not write; `RET cc` is not hidden, its hint names the target.
`disassemble_from()` calls it through `follow_data_reader()` at the PC and marks the
entry whose start address is the target (an exact start, not "covers"), whether or not
the PC line is in view. The arrow and the `[<- PC]` marker are positioned in
`paintEvent()` but drawn after the comment, so the items before them keep their order;
`line_transfer()` and `line_destination()` are the accessors, and `line_hint()` is
unchanged.

## The Graphics tab

The Graphics tab (`GraphicsPanel`, `src/debugger/graphics_panel.*`) has three sub-tabs: **Patterns** (the
64 8-bit or 128 4-bit sprite patterns of pattern RAM), **Tiles** (the tilemap's tile definitions) and
**Palettes** (all eight banks, with `(active)` on the one each layer reads). It reads through the facade only
and draws only while its tab is the current one (`render_count()` is the test seam). Format and source follow the
live registers: the tile format, count and base come from NR 0x6B and NR 0x6F, and the transparency from NR 0x4B,
NR 0x4C and NR 0x14; only the palette bank and offset are the user's. A pattern or tile is drawn untransformed. The
tile bytes are read from the BRAM the tilemap fetches (pages 0A/0B for bank 5, 0E for bank 7), never from the
CPU map.

The Qt-free half is `src/debug/gfx_decode.*` (`jnext::dbg::gfx`, a sibling of `mem_tools.h`, not one of the frozen
facade headers): `decode_pattern()` and `decode_tile()` return, per pixel, the palette index the layer looks up and
whether the layer draws it, following `sprites.vhd` and `tilemap.vhd`, and `tile_byte_addr()` gives the tile's
byte address (the 6-bit base add that wraps inside the bank, and the 8 KB wrap of bank 7). The panel applies the
colour (`palette()` through `rgb333_to_argb()`) itself. `GfxAtlas` is the one widget both atlases use: its
`image()` is the unscaled picture, with alpha 0 where a pixel is transparent, painted over the Video panel's
checkerboard.

## The Memory panel's tools

Find, Save Block, Load Block and Fill Block live in the Memory panel's context menu
(`MemoryPanel::fill_context_menu()`, reached by `contextMenuEvent()`: right-click, the Menu key,
Shift+F10). The Qt-free half is `src/debug/mem_tools.*` (`jnext::dbg::memtools`): the pattern grammar
and matcher (hex pairs with `?` nibble wildcards and an optional mask, or ASCII text reduced to the same
bytes-and-mask form), the fill value, the hex length, and `split_block()`, which turns a block in a
space into the chunks the backend's verbs can take. It does no file I/O, so its suite runs in every
configuration; the panel does the `QFile` work.

A block is in the selected view's space (`locate()`): `Cpu` in the CPU view, the slot's `SlotInfo::space`
or the picked `Page{n}` in the others. A `Cpu` block is one chunk and never wraps; a `Page` block is one
chunk per 8K page, running on through the following pages to page `DF`; a ROM space is one chunk inside its
16K image. The panel checks the start against the 8K view before `locate()`, which masks the offset to 13
bits. Every write is then ONE `Debugger::poke()` per chunk, never a byte loop: a block lands as one MUTATE
line, one RZX check and one rewind mark per chunk, and a `Cpu` poke reports how many bytes landed (a
partial ROM drop is `RefusedReadOnly` with the count), which the message reports as `L of M`.

The tools answer through `MemoryPanel::message()`, which the window connects to `show_rewind_refusal()`
(the status bar, held), and a find hit with a CPU address through `show_in_disassembly_requested()` to
the Disassembly. The dialogs are stack `QDialog`s parented to the panel and gone when they return:
nothing may stay a child of the panel, because callers and rows find the Addr box and the view selector
with `findChild<>()`.

## Capabilities and the target

The window can be built over a facade whose target is not the local machine ([3.9.1](09-1-the-backend-api.md),
*The target seam*): such a facade serves only some of the 36 capabilities, and the window must show
that instead of offering a control that cannot work. Greying is driven by what the facade says,
`Debugger::capabilities()`, `why_unavailable()`, `target_info()` and `register_validity()`, read by
`DebuggerWindow::refresh_capabilities()` into one `CapabilityView`. It is applied only when it differs from
the last one applied (the 4 Hz running refresh and every paused tick call it, so an unchanged view costs one
comparison), from `set_debugger_manager()`, `update_actions()` and `refresh_panels()`.

**One table decides.** `src/debugger/capability_gate.h` has `kGates`, one row per `Surface` (a menu item, a
button, a panel or a panel-internal control) naming the one or two capabilities it needs, and `kNoSurface`,
each capability that has no surface in this window and why; together they name every capability
(`RTQ-01`). Nothing else decides which capability a surface needs: the window and the panels ask
`first_missing(Surface, CapabilitySet)`. Adding a control is a `Surface` row and a registration.

**One helper writes enabled state.** A gated widget is registered with `gate_(Surface, widget)`; every
writer of its enabled state calls `set_state_(widget, predicate)`, which records the predicate the caller
means (paused, a source map, the host action) and applies `enabled = predicate && capability`. The tooltip is
the target's reason while greyed and the widget's own otherwise (`set_normal_tip_()`, which `apply_keymap()`
uses, so a rebind made while greyed shows after the un-grey). That composition is what keeps a pause edge,
a `steps_available` re-emission, the Script menu's `aboutToShow` or the host's Reload Last File action
from re-enabling a greyed control: none of them writes `setEnabled` itself.

**A greyed tooltip is `Not available on <target>: <reason>`**, built by `unavailable_tooltip()` as forced
rich text with the content HTML-escaped. A panel whose capability is missing is covered by a
`PanelPlaceholder`, a plain-text label laid over it (the panel stays the dock's widget, which the window and
the suites rely on); the panel is not refreshed meanwhile, `panel_on_show()` answers false for it, so it asks
the target for no data, and it refreshes at once when the capability returns. The panels with their own
fields take the view through `set_capabilities()`: the CPU panel shows `?` for every register field the
validity mask does not cover (the core pairs, I, R and the flags by `Core`; each half of IFF, IM and the
halted state by their own bits), a reason line (the target's reason for `Run`, else "registers not known"),
refuses a register edit without `RegisterWrite` and shows `?` for T-states and the ULA screen; the MMU panel
shows `?` for the slots and the paging fields; the Memory selector disables its Slot and Page views; the
Disassembly and Source tab refuse a click or key that would add an execute breakpoint, or run to the cursor,
with the reason while removing a breakpoint stays allowed (the operand menu's Break on Read / Write entries follow
`Watchpoints` and its Watch entries `Memory`, in both views); the Breakpoints Add dialog disables the types the
target cannot hold; the Call Stack says why its list is reconstructed; the panels that would read the zeros `registers()` returns while `Core` is invalid as an SP or a PC honour the same
mask (`registers_unknown_reason()` is the one reason text): the Stack lists no SP-relative row and shows the reason;
the Memory panel paints no SP row; the Disassembly marks no PC line and draws no transfer hint (it still lists
memory), refuses Go to PC with the reason, refuses a Follow whose target comes from a register or a flag (RET, RETI,
RETN, JP (HL)/(IX)/(IY), a memory operand through (HL), (DE), (BC), (IX+d), (SP)) while the targets written in the
instruction (JP/CALL nn, JR, DJNZ, RST, the unprefixed LD (nn)) still follow, and offers no register-indirect entry in its operand
menu; the Source tab's location reads "PC not known: <reason>", its Follow refuses the same way and its operand menu
offers no register-indirect entry; the Call Stack lists no frame (the backend does not walk a remote target's stack from
zero SP and PC, and Step Out finds no innermost frame) and its header gives the reason. What does not read the mask is
the script host: a script's `PC`, `SP` and register names read the backend's `registers()`, which is zeros while `Core`
is invalid; the Disassembly's Mem column header reads "MMU only" when the
target lacks `FetchOverlays` (it sends the slot's page alone, so overlays are not in the identity).

Everything a target answers is untrusted text, a network peer's from the remote epic on: `display_text()`
drops control and format characters, folds whitespace, shows invalid UTF-8 as U+FFFD and cuts a name at 64
and a reason at 200 characters, and no markup it sends is interpreted.

A facade over a target serves few capabilities, so a suite cannot build "a target lacking exactly X" for most
of them; `debugger_capabilities_test` takes capabilities away through
`DebuggerWindow::set_capability_view_for_test()` on the local facade, and proves the production path with
`Debugger(FakeTarget&)`.

## Retargeting: one session per facade

The debugger can be shown on a second target without rebinding anything. `DebuggerManager::show_remote(target)` builds a
**session** that owns a facade over the target (`Debugger(Target&)`), a second `DebuggerManager` over it
(`Role::Session`: it makes no toolbar and does not wire the View > Debugger action), that manager's own
`BreakpointModel` and its own `DebuggerWindow`. So every panel of a window holds the facade of its own
target for the window's whole life, a window is never rebound, and breakpoints, annotations, the paused stamp
and the attached client are per target by construction. The local window is hidden, not rebuilt: its watches,
history and Source tab file are there when it comes back. Global settings are copied into a session when it starts: the keymap, the source search path and scheme are also
forwarded while it lasts, the attach and address overrides (which MainWindow sets once, at start-up) are only copied. A
directory the session's Source tab locates is handed back to the local manager, and the answer "keep it" reaches the
same save as in the local window, and every later session is given the directories located so far. The script host and the emulator window's
Reload Last File stay with the local manager. While a remote is shown, the manager's per-tick counters
(`take_panel_refresh_count()` and the two audio ones) report the session's.

**The saved settings are one record, not one per window.** The sticky window (`[debugger] attached`, the Window > Attach
toggle) and Debug > Physical Addresses (`physical_addresses`) live in `jnext.conf`, and whichever window toggles one
writes it at once (`DebuggerWindow::set_attach_enabled()`, `write_saved_attach()`). The local window, hidden while a
remote is shown, may therefore be stale when it returns: `open_window_()` calls `adopt_saved_settings()`, which re-reads
both and applies a difference (tick, snap or detach, address style). The Preferences box (User Interface tab, Sticky debugger
window) shows `DebuggerManager::saved_attach()`: the file, never a run's `--set debugger.attached=` override and never a
window it would have to build, and `apply` writes it only when the box changed, so an untouched OK keeps the override.
`set_saved_attach()` goes through the toggle of the window on screen (the remote session's when one is shown) and,
with no window, straight into the file, dropping the override. Where the window goes is `position_next_to()`, whose
arithmetic is the pure `window_attach.h`: it does nothing on a window system that forbids a client placing its own
toplevels (Wayland), stands down while the main window is fullscreen, clamps to the screen and flips to the left when the
right has no room.

Switching is the local debugger's close, for the machine: a paused local machine is resumed through the same
corruption gate as closing the debugger (a declined resume refuses the switch, nothing changes) and the local client
detaches, so the machine runs unarmed. Its breakpoints stay in its model and arm again when the local window
returns. `show_remote()` refuses (false, nothing changed) while a remote is shown or a switch is under way, and opens
the debugger when it was closed. The manager's tick (`refresh_panels()`, `check_breakpoint_hit()`) goes to the shown
session; the emulator window's Pause control and its forwarded debugger keys check `showing_remote()` and act on the
local machine as if the debugger were closed.

`show_local()` ends the session and shows the local window as opening the debugger does (attach, show, seed from the
machine, full refresh, data requests re-derived). Closing the remote window, or quitting, ends it and closes the
debugger as well. Everything the session owns is destroyed by one `deleteLater()` (safe from the window's own slot,
`closeEvent` or a nested event loop), in the order window, manager, facade, and then `remote_released()` is emitted:
from that signal on nothing reaches the target. A remote window names its target in its title and a permanent status
label (`Remote: <name> <version> at <link>`, each field through `display_text()`); the local window is unchanged. A
lost link does not end the session: the window stays on the target with its actions greyed and its panels showing the
reason, until the user disconnects.

### Connecting to a remote (Debug > Remote Target)

`DebuggerManager::connect_remote()` builds a `RemoteSession` (`src/remote/dzrp/remote_session.h`, Qt-free) from the
session copy of the `remote.*` settings (`set_remote_settings()`; MainWindow hands it the saved values under the
command line's) and starts it. Nothing blocks: the client takes one step per tick, and a connect or a `CMD_INIT` that
nothing answers ends at the connect or reply timeout (`Failed`, with the reason, which the dialog, the emulator
window's status bar and the log show). `check_breakpoint_hit()` runs `tick_remote_()` first, once per tick and never
re-entered (the corruption modal of `show_remote()` runs a nested loop): it steps the pending session and, at the
Ready edge, queues the switch (`finish_connect_()`) instead of making it inside the tick. A reconnect ends the session
on show first. `show_remote()` refusing (the resume declined) drops the new session with one `CMD_CLOSE`.

Three session slots keep a target alive as long as its facade: `pending_` (connecting), `shown_` (its target is on show;
its remote facade is pumped here every tick, since neither the local pump nor the target does it) and `retiring_`
(sessions whose window is going). Ending a session is one rule: every `show_local()` emits `target_changed(false)`,
which moves `shown_` to `retiring_`, and each `remote_released()` destroys the oldest one, so a target is destroyed only
after the facade that used it. `~DebuggerManager` destroys a remote window still alive synchronously before them. A lost link
(`RemoteSession::State::Lost`, noticed from the target) does not call `show_local()`: the window shows a notice in its
status bar, `set_lost_notice()`, with Reconnect and Disconnect buttons. The dialog (`RemoteTargetDialog`) is modeless,
one per manager, reads and writes nothing but the manager's settings and status; each input widget is named for the
`remote.*` key it edits. A connect started from the dialog remembers its values (`remote_settings_used()`, which MainWindow
saves), one started by `--remote-target` does not. The suites are `remote_session_test` (RSN) and
`remote_target_dialog_test` (RTD), and the regression row `remote-qt-func` runs the command-line route against a second jnext.

**Debug > Upload Program...** (`remoteUploadAction`, in the remote window's Debug menu only) asks for a `.nex` and
calls `DebuggerManager::upload_remote_program()`, which runs `upload_program()` synchronously under a wait cursor
(no progress dialog: its event loop would re-enter `tick_remote_()`). The action's enabled state and tooltip follow
`DzrpTarget::upload_unavailable()`, refreshed each remote tick. Success shows "Uploaded <file> (N pages)" in the status
bars and reports the sidecars; a failure shows "Upload failed: <reason>". There is no setting: `remote.program` still
only names a program already on the target.

## Tests

The Qt suites are gated on a Qt + debugger build and run in `make unit-test`:
`debugger_verbs_test` (the verbs, the pause edge and the rewind, trace and MAP
controls), `debugger_panels_test` (each panel's displayed text), `debugger_video_panel_test`, `debugger_audio_panel_test`,
`debugger_inspect_watchpoint_test`, `debugger_persistent_bp_test`,
`debugger_keymap_test`, `debugger_menu_test`, `debugger_disasm_copy_test`,
`debugger_capabilities_test` (the greying and the retargeting, `RTQ-*`), `debugger_quit_gate_test`, `debugger_variables_panel_test` (the Variables tab, `QVAR-*`, editing `QVARW-*`), and the window-geometry suites. The regression rows
`qt-host-probe-func` and `qt-host-order-func` exercise `QtApp`'s hosting. The hint's decoder suite, `disasm_hint_test` (`DHINT-*`), is not Qt-gated; the panel's rows are `QDHINT-*` in `debugger_panels_test`, and `operand_reader()`'s are `OPRD-*` in `source_debug_test`. The Memory panel tools' helper suite, `mem_tools_test` (`MEMT-*`), is not Qt-gated either; the panel's rows are `QMPT-*` in `debugger_panels_test` and the window's `QMPW-*` in `debugger_verbs_test`. The Graphics decoders' suite, `gfx_decode_test` (`GFXD-*`, VHDL as oracle), is not Qt-gated; the tab's rows are `QGFX-*` in `debugger_panels_test`.
