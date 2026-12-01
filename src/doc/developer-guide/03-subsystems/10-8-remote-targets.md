# 3.10.8 Remote targets (the debugger as a DZRP client)

Every other frontend of this chapter is a server: it lets someone else debug THIS machine. A remote target is the
other direction: the debugger window, or any code with a `Debugger`, debugs ANOTHER jnext that serves DZRP
([3.10.3](10-the-dzrp-server.md)). It is one more facade, not a second debugger: the same
`jnext::dbg::Debugger` class, built over a `DzrpTarget` instead of an `Emulator`.

![A debugger window over another jnext](../img/remote-targets.svg)

## The seam

`Debugger(Target&)` serves the sixteen capabilities a target can carry ([3.9.1](09-1-the-backend-api.md), *The
target seam*; the stepping verbs are in [3.9.4](09-4-execution-control-and-rewind.md)). The facade keeps what is
about the DEBUGGER and never travels: the subscription table, conditions, handlers and `once`, hit counts,
the listener and client bookkeeping, labels, source maps, annotations and the call-stack reconstruction. The target
keeps what is about the MACHINE: registers, memory, slots, NextREGs, sprites, run state and the breakpoints the remote
holds. A window needs no knowledge of which it is talking to, only of the capabilities the facade reports: greying and
the one-session-per-facade rule are [3.10.2](10-2-the-qt-debugger.md) (*Capabilities and the target*, *Retargeting*,
*Connecting to a remote*).

The pieces, from the window down:

| Piece | Where | Job |
|---|---|---|
| `RemoteSession` | `src/remote/dzrp/remote_session.*` | one connection, from `start()` to a lost link: builds the link and the `DzrpClient`, steps the connect without blocking, hands a Ready client to a `DzrpTarget`; Qt-free, so the probe and the unit suites use it too |
| `DzrpTarget` | `src/remote/dzrp/dzrp_target.*` | the `Target` over DZRP: the cache, the capability table, run control, breakpoints and watchpoints |
| `DzrpClient` | `src/remote/dzrp/dzrp_client.*` | the session (`CMD_INIT`, the profile, the command probe), the send gate, `request()`, `request_all()`, `wait_pause()` |
| `ClientLink` | `src/remote/client_link.h`, `tcp_link.*`, `memory_link.*` | the byte pipe: a real socket, or an in-memory pair for the suites |

## The session and the profiles

The connect is asynchronous: `RemoteSession::tick()` takes one non-blocking step of the client (connect, `CMD_INIT`,
and for a jnext `CMD_GET_SUPPORTED_COMMANDS`), bounded by the connect and reply timeouts, and at the Ready edge builds
the target. `CMD_INIT` pauses the remote (DeZog assumes a stopped remote after it). The client's program name carries
the process's session token, which is how a server recognises a session with itself and refuses it: the client reports
"this is this jnext's own DZRP server" (the loopback suites give their clients a distinct token instead).

What the remote is decides what may be sent. One function, `select_profile()`, maps `CMD_INIT`'s name, version and
machine type:

| Remote | Profile | Served |
|---|---|---|
| `jnext v...`, DZRP 2.2 or later, machine ZXNEXT | `Jnext` | everything `GET_SUPPORTED_COMMANDS` names; window 15 |
| `dezogif v...`, DZRP 2.1, over TCP | `DezogifNg` | ids 1 to 23, 40 and 41; simple-mode breakpoints; window 1 (a second command in flight was not answered, on the KS2 and the emulated rig, 2026-11-30) |
| any other `dezogif` (2.2.0 or later, or 2.1 over another link) | refused, with the WiFi dezogif_ng reason | none |
| anything else | refused | none |

The send gate is in front of every command: the session must be Ready, the id must be in the profile's set, and on a
dezogif profile nothing but `CMD_PAUSE` goes while the program runs. A refusal writes no bytes and logs a client bug.

## The wait hook

jnext is one thread. A remote request therefore blocks the emulation loop while it waits for the reply, and the same loop
owes service to this process's OWN servers (a DeZog attached to the local machine, the GDB server) and to a loopback
peer in the same process. `DzrpClient` waits in a loop that polls the link and calls a *wait hook* each turn; the
product installs the LOCAL facade's `pump()`. Three rules follow:

- The hook is installed by whoever builds the client (`RemoteSession`'s constructor takes it); `DzrpTarget` does not
  install it.
- It must never be called from `run_frame()` or from inside an event delivery: `pump()` refuses there, and a wait made
  inside the hook is refused (`Reentrant`) rather than recursing.
- A wait is bounded by the response timeout, and a timeout ends the session: the target is lost, every verb returns
  `Unsupported`, and the window shows a notice. A slow remote therefore stalls the local machine for at most that long.

## The snapshot cache

Each read is a round trip, so `DzrpTarget` answers from a cache: CPU memory and pages in 256-byte lines, NextREGs in
lines of 16, sprites, patterns, palettes and the clip window whole. The first read after a stop sends the registers and
the memory around PC and SP in ONE round trip (`CMD_READ_MEM_BLOCKS` when the remote has it); a miss fetches every line
the request lacks in one burst. The cache is dropped at every resume, at every `service_once()` while the target runs
(so a read while running costs at most one fetch per remote pump) and after any write that can move memory; a write is
pipelined with the re-read of the lines it touched, so the next read shows what the remote holds, not what was sent.
On the dezogif_ng profile a reply of up to 240 bytes is one chunk (about 17 ms) and a 256-byte line waits about 49 ms more for its last
16 bytes, so a stack walk's candidate ranges (`prefetch_cpu`) are not fetched as lines: ranges up to 160 bytes apart are merged (up to
240 bytes a run, 0.04 ms a byte against 7 ms for a round trip) and each run is read exactly (`CMD_READ_MEM` of its own length)
into a byte cache (`spots_`) that `read()` consults next to the lines. The spots are dropped wherever a CPU line is: every
resume, every write, and the verify-and-restore of a patched byte. The jnext profile keeps line prefetch.

On dezogif_ng a stop takes the patches out of the program before anything else (`dz_on_pause`, `dz_restore`). The patch the stop ran
into (`NTF_PAUSE`'s address, in the bank the slot holds) is restored without a read: its byte was `0xC7` when it executed and nothing has run
since. The bytes of the other patches are read as exact runs (ranges up to 160 bytes apart are one run, up to 240 bytes), never as
256-byte lines, and a byte the program rewrote over a patch (self-modifying code) is left as written; so no cached line ever holds a
`0xC7`. While a source step runs its legs (`Target::set_lean_stops`) the stop reads the registers and the window around PC and not the
stack window: an intermediate leg never asks for the stack, and the step's last stop is read on demand by the panels.
The rules and their reasons are in [3.9.1](09-1-the-backend-api.md), *The remote jnext target*.
The sprite list (jnext profile only: the Next cannot read sprites back) is cached as the raw five attribute bytes of each sprite and decoded on this side by `SpriteEngine::sprite_info_from_attr()`, the same decode (`decode_info()`) the local engine's `sprite_info()` uses, so a remote and a local sprite row cannot disagree.

## Run control

The facade reconciles the subscription table with the remote's breakpoints whenever it changes
(`gates_changed()`): execute breakpoints become `CMD_ADD_BREAKPOINT` (one object per distinct address and page, shared by the entries that
have it) and watchpoints `CMD_ADD_WATCHPOINT`; a disabled entry is removed from the remote. A stop is delivered by the remote facade's `pump()` as `on_paused`; a condition
is evaluated THIS side, at each hit, with auto-continue when it is false (`once` is honoured the same way), so a
conditional breakpoint costs a round trip per hit. One `NTF_PAUSE` is owed per `CMD_CONTINUE` sent. Single Step, Step
Over, Step Out and Run to Cursor are a `CMD_CONTINUE` with temporary breakpoints at the addresses
`step_successors()` computes for the instruction; Step Out is one `CMD_CONTINUE` to the return address of the innermost frame
of the walked call stack (with a read watch on its slot where the target has watchpoints), and DeZog's loop of Step Overs,
ended by the predicate the local Step Out uses, where there is no frame or the address cannot be broken at. Their divergences from the local step are listed in [3.9.4](09-4-execution-control-and-rewind.md)
(*Stepping a target with no Emulator*).

## What a round trip costs

Against a headless jnext over loopback TCP a Single Step (the `CONTINUE`, the stop, the registers and the memory
around PC and SP) takes about 6 ms, and the slowest verb of the probe scenario, a condition that is false twice
before it is true, 15 ms: one round trip is far inside one 20 ms Qt tick (`doc/testing/REMOTE-TARGET-VALIDATION.md`,
section 3). The cost against a Qt jnext as the target, whose DZRP server is pumped once per tick, is **not measured**:
a wall-time figure taken on a loaded, shared host would mislead, so none is given.

On a real Next (a KS2, dezogif_ng build 00.27, over WiFi, measured on 2026-11-30) a one-byte command takes about 7 ms but a
256-byte read about 66 ms: a reply of up to 240 bytes is one chunk (about 17 ms) and the last 16 bytes of a 256-byte line come about
49 ms later, a wait on the stub's side, so a step costs its reads of 256 bytes, not its round trips. A Step Into is
about 290 ms (the stub's own run to the stop is about 55 ms, then the registers and three or four 256-byte cache-line reads), a C
source step is made of such steps (1.5 s for a Step Over of one line, about 5 s for a Step Out of a C function), and the 256
NextREGs of the NextREG panel cost 1.8 s. The client is never idle in these chains. A Step Out with no tracked frame (a plain
assembly program) sent about 100 reads and took 6.5 s before the stack walk was changed: Step Out now walks only to the innermost
frame, and a full walk reads its candidates as short exact runs. The pipelining window stays at 1 there: a second command in flight
was not answered (KS2 and emulated rig, 2026-11-30). The raw figures and the step breakdown are in
`doc/testing/REMOTE-TARGET-VALIDATION.md`, section 2.

**The delayed ACK.** Most of the 49 ms is the host's TCP, not the stub: the ESP-01 module reports a chunk as sent when the peer ACKs it, and
Linux holds an ACK back for up to 40 ms when it has nothing to send. The debugger's client link therefore asks for immediate
ACKs (`TcpLinkOptions::ack_every_segment`, on by default: `TCP_QUICKACK` re-armed after every `recv` on Linux, `SIO_TCP_SET_ACK_FREQUENCY` = 1 once per
connection on Windows, nothing on macOS, which may keep the delay). It is set on this client link only, never on an emulated ESP-01's
guest connections. Measured on the KS2 (2026-12): the wait from `CMD_CONTINUE` to the stop notice 56 -> 16 ms, a 256-byte read 63 -> 23 ms, 512 bytes
80 -> 40 ms. Reading a line as two requests (240 + 16 bytes) was tried and is slower with the knob on, so a line is one request.
`remote_target_probe` and `dzrp_client_probe` take `--quickack on|off` to repeat the comparison.

A source step on a real Next after that and the leg proof ([3.9.5.5](09-5-source-level-debugging/05-breakpoints-steps-history.md)): Step Over of a C line
0.23 s, Step Out of a function 0.19 s, Step Into 0.14-0.17 s a line (0.49 s into a new function), each with the window's own reads
(they were 1.1-1.5 s, 3.5 s and 1.0 s with the knob off and one leg per frame instruction). The debugger's panels that are not on
show (a tabbed-away or closed dock) are not refreshed at a stop and refresh when they come on show; the NextREG panel reads only the rows on screen
(about 7 ms a register, so about 0.2 s with the tab in front instead of 1.9 s) and the rows that scroll into view.

## Tests

- `remote_target_test` runs the whole stack over a memory link against the shipped `DzrpServer` on a real machine, each
  scenario also on a reference machine through the local facade: `RTG-INS`, `RTG-RUN`, `RTG-WP` and `RTG-STEP` are the
  parity rows, `RTP` the probe's own (below).
- `step_successors_test` pins the successor function against jnext's Z80 core, `remote_session_test` the session
  (`RSN`), `remote_target_dialog_test` the dialog (`RTD`), `debugger_capabilities_test` the greying (`RTQ`).
- **The probe**, `build/test/remote_target_probe`, is a test-support binary (never packaged, not a test, not built for
  WebAssembly). It builds the stack the window builds, with `RemoteSession`, `DzrpTarget` and a `Debugger` over it,
  against a real second jnext, and runs a named scenario. The scenario `jnext` writes a 19-byte Z80 program into the
  remote and checks every landing against the instruction encodings, not against the remote's own answers:

  ```console
  $ build/jnext --headless --dzrp-port 11000 &
  $ build/test/remote_target_probe --scenario jnext tcp:127.0.0.1:11000
  RTP connect ok  3.1 ms  "jnext v1.4.26" DZRP 2.2.0 profile jnext
  ...
  remote_target_probe: scenario jnext: 17 steps, 0 failed
  ```

  The scenario `source` (`--program FILE`, the NEX of a z88dk program stopped at its entry, its map and sources beside it)
  drives the C side over the same stack in 12 steps: connect, sidecars, line-bp, run-to-line, call-stack, c-frames,
  c-locals, c-global, c-write, step-out, source-step and disconnect, each against the program's own values.

  The scenario `dezogif-source` (`--program FILE`) runs the same C session on a dezogif_ng stub that holds no program: it
  uploads the NEX with its sidecars, reads every uploaded page back with raw `CMD_READ_MEM` (past the facade's cache) and
  compares it with the file, then runs the `source` steps and a conditional line breakpoint, a source Step Out and Into,
  a stop refresh (one step, the reads of a debugger window, the 256 NextREGs, each timed), a register write, a port read
  of NR 0x0F against `CMD_GET_TBBLUE_REG`, and the sprite palette and clip: 20 steps. Source Out and Into land where the
  reference machine's local source steps land (`RTP-DZS-01`). `--wire-log FILE` writes one line per frame written or read on
  the link (milliseconds since the start of the run, TX or RX, the byte count and, for a TX frame, its six header bytes; an RX
  chunk that starts a frame shows its five header bytes, any other RX chunk only its count: never a payload byte; exact at
  window 1, approximate when frames share a read) for a per-command breakdown of a step.
  `dzrp_client_probe --window W --burst K` sends K commands one by one and then together at window W and compares the
  replies, which is how the real stub's window was found.

  The steps of `jnext` are connect, capabilities, paused-at-connect, slots, load, breakpoint, step-into-call, step-into, step-out,
  step-into-jr, step-over, run-to-cursor, condition, watchpoint, run-pause, disconnect and
  resumed-after-disconnect. The first failed step ends the scenario, the session is still closed, and the exit status
  is 0 (all passed), 1 (a step failed or the connect did) or 2 (usage). `--timeout-ms`, `--connect-timeout-ms` and
  `--stop-timeout-ms` bound the waits; nothing in it waits without a bound.
- The probe's logic is `test/remote/remote_probe.*`, so `remote_target_test` runs it in-process (`RTP-01..07`): the
  honest scenario, usage errors, a refused connect, a wrong landing, a target that never stops, a target kept paused
  after the disconnect and a remote with a hostile name, each against a KNOWN answer, so a pass of the real run means
  something.
- Regression rows: `remote-jnext-func` runs the probe over real TCP against a headless jnext on all three OSes, and the scenario `source` against a second one holding a z88dk program (`RTPS-01..03` run it in-process);
  `remote-qt-func` starts the Qt GUI offscreen with `--remote-target` against a second jnext paused at a NEX's entry, and
  checks the connect, that the window is on the remote at that PC, the lost link, and that the GUI's own DZRP server still
  serves afterwards (Linux).

## Testing against the real stub

The dezogif_ng profile is tested at three levels, each answering a question the others cannot.

1. **Loopback** (`remote_target_test` against the shipped `DzrpServer`): does the client stack work at all? That server
   is jnext's, so it says nothing about a stub.
2. **`FakeDezogif`** (`test/remote/fake_dezogif.*`, rows `RTG-DZG` and `RTG-SMB`): does the profile do what the stub's
   *source* says it must, one fact at a time? The fake models the stub's wire behaviour (the commands it serves, the
   byte it patches, the order of its replies) over a real emulated machine running a real program. It is a model:
   everything it says comes from reading `dezogif_ng`, and a misreading is invisible to it.
3. **The real ROM inside jnext** (the row `remote-dezogif-wifi-func`): does the actual stub binary, executing on the
   emulated Next, do what the profile and the fake assume, and what a real Next did (the owner's recorded KS2 facts in
   `doc/testing/REMOTE-TARGET-VALIDATION.md`)?

### The fixture

`test/fixtures/dezogif_ng/` holds the WiFi ROM, `enNextMf-wifi.rom` (8192 bytes), as a prebuilt binary, with dezogif_ng's
`LICENSE` and `NOTICE` copied byte for byte (MIT asks for the notice in every copy), a `SHA256SUMS` the row verifies
before it boots anything, and a README with the provenance: the repository and commit, the build number, the
`BUILD_TIME` that makes the build reproducible (it is stamped into the ROM) and the rebuild recipe. The ROM is a test
fixture only: it is not built into a binary, and no package contains it other than the source tarball. It is not built
from source in the test run (that would be a new pinned toolchain, sjasmplus). **Updating it** is a deliberate change:
a new build number and commit, the new LICENSE and NOTICE copied, `SHA256SUMS` regenerated, the README's provenance
table, the row's expectations for that build, and a new record on a real Next.

### The row

`remote-dezogif-wifi-func` boots the emulated Next on NextZXOS from a private copy of the test-suite card (tag
`private-sd`: the ROM is written into the card with jnext's own `--sdcard-file-add`, to
`/MACHINES/NEXT/enNextMf.rom`), presses the NMI button at frame 900 with `--delayed-nmi-frames`, and lets the stub bring
up its TCP server on the ESP-01 (`--esp --esp-listen-address`). The guest's port, 11000, is fixed in the ROM, so the
row picks the *address* instead: a random loopback address `127.x.y.z` for which port 11000 binds (with `SO_REUSEADDR`,
as the ESP server sets it), falling back to `127.0.0.1` where only that exists (macOS). Another run on the host
holding `127.0.0.1:11000` (`debugger-default-port-func`, a DeZog session) then does not matter. The row is still tagged
`serial`. It synchronises on four lines of jnext's log, never on a connect: a TCP connect is a byte to the stub, and one
that lands in its `AT+CIFSR` scan loses its first command, hence the 2 s settle after the last line.

Three phases follow, on one boot, in this order:

1. **The recorded hardware facts** (`dzrp_client_probe`, the raw DZRP tool): the `CMD_INIT` reply, the slot bytes, NextREG
   0x50 to 0x57, the stub's trampoline at 0x0000 and the all-zero registers of a stub freshly entered from NextZXOS.
   They were all observed on a real Next; a difference is a jnext emulation defect (Multiface, Alt ROM, ESP, NMI), never
   an edit of the expected values. It comes first because the zero registers hold only for a fresh entry.
2. **The facade scenario** (`remote_target_probe --scenario dezogif`): the debugger's own stack, `RemoteSession`,
   `DzrpTarget` and `Debugger`, against the stub. The probe builds the NEX it uploads itself, with `test/nex_writer.h`, in
   `--work-dir` (a 19-byte program whose every landing follows from the Z80 encodings), then runs 19 steps: connect, the
   no-program state, the slots, the upload, a breakpoint, continuing from it, the step verbs, Run to Cursor, a
   breakpoint edit while the program runs (the absorbed pause), Pause, the two sides of the send gate (a command outside the
   stub's set, and any command while the program runs: both refused by the client with nothing sent), disconnect and
   reconnect. The probe's logic is in `test/remote/remote_probe.*`, so `remote_target_test` runs it in-process against
   the fake (`RTP-DZG-01..06`), each also with a known-answer perturbation. The row also reads the stub's frames from
   the jnext log (`esp01=trace`, one line per chunk the stub sent) and checks that a poll break's `NTF_PAUSE` comes after the reply of the
   `CMD_PAUSE` that woke it, and that a stop's bank byte is the live slot's page plus one.
3. **The reset premise** (`dzrp_client_probe --send-unsupported 24`): a command outside the stub's set gets no reply and
   resets the session, and a reconnect is served. This is the known answer behind the client's send gate, which exists
   because that reset would otherwise lose the user's session.

To run the rig by hand, copy the test-suite card, write the ROM with
`jnext --sdcard-file-add test/fixtures/dezogif_ng/enNextMf-wifi.rom --sdcard-file-dest /MACHINES/NEXT/enNextMf.rom --sdcard-file-force`
(against the copy, with its own `JNEXT_CONFIG_DIR`), start
`jnext --headless --machine next --esp --esp-listen-address 127.0.0.1 --delayed-nmi-frames 900 nmi`
and, when its log says `AT+CIPSERVER=1,11000 - listening` and the scan line `AT <- "AT+CIFSR"` has gone by, connect a probe
to `tcp:127.0.0.1:11000`.

## Which stub builds need which workaround

dezogif_ng 00.26 is the build the first real-Next record was made with; 00.27 fixed four things the client had been
working around. jnext serves both (users have either on their Next), so every workaround stays, and nothing in the client
depends on which one it talks to. What each build does:

| dezogif_ng | Build 00.26 | Build 00.27 | What the client does (works for both) | Pinned by |
|---|---|---|---|---|
| A manual break (Pause, the NMI button) during a step | leaves the step's two `RST 0` temporaries in the program | clears them | the step's temporaries are the client's own patches, taken out at every stop, never put in the stub's two temporary slots | `RTG-SMB-15`, `RTG-SMB-29` |
| `CMD_RESTORE_MEM` (14) | writes the original byte unconditionally | writes only over a byte that is still `RST 0` | reads the byte first and sends no restore for one the program rewrote | `RTG-SMB-07` |
| The bank byte of `NTF_PAUSE` | 0x5F (the stub's own bank) for every stop at 0xE000 and up | the debuggee's slot-7 bank | never uses the byte: a stop's page is the page of the patch that was hit | `RTG-SMB-06` |
| A poll break (Pause, a breakpoint edit while running) | `NTF_PAUSE` first, then the reply of the `CMD_PAUSE` | the reply first, then `NTF_PAUSE` (DZRP 2.2's order) | takes either order: the notification ends the wait, an open `CMD_PAUSE` that a manual break leaves gets a deadline and is answered or retired | `RTG-DZG-09`, `RTG-DZG-17`, `RTG-DZG-18`, `RTP-DZG-01`, `RTP-DZG-06` |

Which build a Next runs is shown on the stub's own screen and by `mfselect`; `CMD_INIT` says `dezogif v2.2.1` for both. The
emulated rig runs 00.27 (the fixture).
