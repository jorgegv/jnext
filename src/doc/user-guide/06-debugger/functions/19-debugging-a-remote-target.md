# Debugging another JNEXT

The debugger window can debug a **second JNEXT** instead of the machine it runs: the other one is the *remote
target*, started with `--dzrp-port`, and the window shows its registers, memory, memory slots, NextREGs, sprites,
breakpoints and watchpoints, and steps and runs it, exactly as it does for its own machine. It talks to it over the
same protocol DeZog uses ([Remote debugging with DeZog](10-remote-debugging-with-dezog.md)), so the other JNEXT can
run in any frontend, on this computer or on another one.

One window has one target. While the window shows the remote, the local machine keeps running (nothing is armed on
it, and the emulator window's own Pause acts on it as if the debugger were closed), and the local debugger, with its
watches and its breakpoints, comes back untouched when you disconnect.

## Start the other JNEXT

On the machine to be debugged, give JNEXT a DZRP port:

```console
$ jnext --dzrp-port 11000 --load mygame.nex
```

`--debugger mygame.nex` does the same with the program already paused where it starts
([Starting from the command line](18-starting-from-the-command-line.md)). The remote must be a JNEXT: other DZRP
servers are listed under [Which remotes it accepts](#which-remotes-it-accepts).

## Connect

There are three ways, and they all end the same way:

- **Debug > Remote Target...** (in the emulator window and in the debugger window) opens a small dialog with the
  **Host**, the **Port**, the **Connect timeout** and the **Reply timeout**, and the buttons **Connect**,
  **Disconnect** and **Close**. It shows "Connecting...", then "Connected to ..." or "Failed: ..." with the reason.
  A connect that worked remembers its values.
- `jnext --remote-target tcp:HOST:PORT` opens the window on the remote at start (an IPv6 address is written in
  brackets, `tcp:[::1]:11000`). `--set remote.host=...`, `remote.port=...`, `remote.connect_timeout_ms=...` and
  `remote.response_timeout_ms=...` set the same four values; of the option and a `--set` the later one wins, and
  nothing is written to the configuration file.
- **Preferences**, on the Debugger tab, has a **Remote target** group with the saved values the dialog opens on.

The options and their rules are in [Starting from the command line](18-starting-from-the-command-line.md) and in
[Preferences](../../04-configuration/01-preferences.md).

![The Remote Target dialog (here connected to a real Next; to another JNEXT it looks the same)](../../img/real-next-remote-dialog.png)

**Connecting pauses the remote**: it stops where it was, the debugger window opens on it, and its title reads
`JNEXT Debugger - Remote: <name> <version> at tcp:HOST:PORT` (for example `JNEXT Debugger - Remote: jnext v1.4.34 at tcp:127.0.0.1:11000`)
and a permanent status-bar label reads `Remote: <name> <version> <protocol> at tcp:HOST:PORT` (for example `Remote: jnext v1.4.34 2.2.0 at tcp:127.0.0.1:11000`). **Disconnect** (the dialog's button or
the notice described below), or closing the debugger window, returns to the local debugger; the remote runs again
if the pause was the window's own, as with DeZog.

### When the link is lost

If the remote goes away, or stops answering within the Reply timeout, the window **stays on that target**, frozen:
its actions are greyed, its panels say why, and a notice in the status bar offers **Reconnect** and **Disconnect**.
The local machine is not touched at any point: it keeps running, and its own debugging servers (`--dzrp-port` and
the others) keep answering.

![The link-lost notice with Reconnect and Disconnect (here on a real Next; on another JNEXT it looks the same)](../../img/real-next-link-lost.png)

## What works, and what is greyed

Everything that needs only the remote's registers, memory, memory slots, NextREGs, ports, sprites and its run
control works: Run, Pause, Step Into, Step Over, Step Out, Run to Cursor, execute breakpoints, read and write
watchpoints, register and memory edits, the physical-page and ROM views, the NextREG, Memory, Sprites and
Breakpoints panels, symbols, labels, the Source tab and its line breakpoints, and the exports. A breakpoint
condition, a log action and `once` work too, with a cost (see below).

What the protocol cannot carry is **greyed**, and the tooltip of a greyed control says why:
`Not available on <remote's name>: <reason>`. A panel that cannot show its data shows the reason instead of its
content, and a field the remote does not report shows `?`. The reasons, as the product words them:

| What is greyed | Reason shown |
|---|---|
| Run to End of Frame, Run to End of Scanline, run to a cycle | cycle-exact: local only |
| Step Back, Frame Back, the rewind slider, source Back, Reverse Continue | rewind: local only |
| The Breakpoints dialog's port, NextREG, interrupt, NMI and audio-write types, Run to Next Interrupt, and the frame, Copper and DMA events | port, NextREG, interrupt, frame, Copper and DMA events: local only |
| The Mem column of the Disassembly (its header reads "MMU only") | fetch overlays: local only (the target sends the slot's page only) |
| The Copper panel | Copper: local only |
| The Video and Graphics panels | video: local only |
| The Audio panel | audio: local only |
| The CTC and DMA state | CTC and DMA state: local only |
| The Trace menu and the trace log | trace: local only |
| The Coverage menu and the coverage tints | coverage: local only |
| The Script menu and the script keys | scripts: local only |
| The magic breakpoint toggle | magic breakpoint: local only |
| Load program | load program: upload only |
| Reset | reset: local only |
| T-states, frame and raster position | machine time: local only |
| Key, joystick and NMI injection | input injection: local only |
| Screenshot and capture actions | capture: local only |
| Bookmarks, snapshots and state saves | machine state: local only |
| The paging-port and NextREG-select-latch fields | paging ports and the NextREG select latch: local only |

Two more things differ from the local machine without being greyed:

- The registers **IFF1, IFF2, HALT and MEMPTR** show `?`: the protocol does not carry them.
- The **Call Stack** is rebuilt by walking the stack at each stop instead of being tracked instruction by
  instruction, and says so.

If the remote does not serve a command the debugger needs, the control that needs it is greyed with
"the remote does not serve CMD_...".

### Stepping

Step Into, Step Over, Step Out and Run to Cursor work by placing temporary breakpoints at every address the next
instruction can reach and continuing, so they take one round trip each. Four things differ from the same action
on the local machine:

- An interrupt that arrives during a step runs its handler to completion before the step ends. Locally the step can
  stop on the handler's first instruction. A `HALT` with interrupts enabled therefore lands after the `HALT`
  remotely.
- A Single Step pushes one "stopped" to the window even though the machine was already stopped, which the local one
  does not; the window redraws its panels after either.
- A run of more than 65 `DD` or `FD` prefixes in a row is one step remotely; locally the step stops after each 65.
- If the remote was paused in the middle of such a prefix chain, the step is computed from the bytes at the program
  counter alone, without the prefix that is pending.

Step Out runs to the return address of the innermost call found on the stack. It differs from the local one in three cases:

- On a target without watchpoints (a real Next), a routine that consumes its return address and jumps into its caller
  (z88dk's `switch` helper, `POP HL ... JP (HL)`) does not stop by itself: press **Pause**.
- From code that was not entered by a `CALL`, such as an **interrupt handler** or a `PUSH addr : RET` dispatch, Step Out runs on to the
  return address of the nearest `CALL` on the stack, not to the end of the handler. If the interrupted code never returns (a
  `main` loop), it looks like a hang: press **Pause**.
- In a z88dk sccz80 `-debug` function, the local Step Out stops at the function's own last `RET` (inside the function); the remote
  one stops in the caller, where a second local Step Out would land.

### C variables

With a z88dk map attached, the Variables tab, the call frames and the Source tab's values work on the remote, as they do locally. A
variable placed in a banked page is read **only while one of the eight slots shows that page**: when none does, the tab says "page N is
not mapped now: this target reads pages only through the slots". The Call Stack lists the frames found on the stack at each stop.

`JP (C)` cannot be stepped remotely (its target is read from a port) and is refused, with a log line.

## Symbols and source for the remote

With a **Program** set (Preferences, or `--set remote.program=FILE`), the symbols and the source map that belong to
that program are loaded into the remote window after the connect, and the usual source-level features work on it.
A map describes a build, so JNEXT checks it against what the remote actually holds, by reading the memory pages that
hold the program's code and comparing them with the program file and the map's own binary identity. What you see
depends on the outcome:

- **A match** is written to the log only, ending `(the target's code matches 'FILE')`.
- **A mismatch** is the one outcome shown on the status bar, and it is also in the log. The map is refused as a whole,
  symbols included, and the first difference is named:
  `source map 'MAP' rejected: the program on the target is not the build these sources describe (P10+$0000: target $00, FILE $F3)`
  (page, offset, the remote's byte, the file's byte).
- **Not checked** is written to the log only: `... is not checked against the target: REASON` (the link was lost, or
  the program file could not be read). The map is then used, unverified.
- A page of the remote that could not be fetched is named in that text (`P14 could not be read`) and left out of the
  comparison.

A JNEXT that has nothing loaded is not left unjudged: its memory is compared like any other, and for a program whose
code sits in banks the bytes differ, so the map is refused as a mismatch. Load the program in the remote first, then
connect (or reconnect).

## What it costs

The remote is on the other side of a network round trip, and JNEXT is one program with one thread:

- A **condition** is evaluated by this JNEXT at each hit of the breakpoint, one round trip per hit; a breakpoint
  that hits thousands of times a second is slow. The same is true of a log action and a hit count.
- A **step** is a temporary breakpoint: one round trip per step. Step Out is one round trip when the routine returns by `RET`; more
  when it leaves its return address some other way.
- The panels are read **at each stop**, in one burst; what you look at after a stop comes from that snapshot, and a
  panel you open later asks for what it is missing in one more burst.
- A read that the remote does not answer **stalls this JNEXT** (its frames and sound too) for up to the Reply
  timeout, then the link is declared lost. Raise the timeout for a slow link, not for a hung remote.

## Which remotes it accepts

- **JNEXT** (a version that serves DZRP 2.2 or later): everything above.
- **A real Next running the WiFi build of dezogif_ng**: served, with limits (it has no program until you upload one, and
  only Pause reaches a running program). See [Setting up a real Next for debugging](20-setting-up-a-real-next.md) and [Debugging a real Next](21-debugging-a-real-next.md).
- **Any other DZRP server** (CSpect, ZEsarUX, another dezogif build, a serial link) is refused with a reason that
  names what it is.
- **This JNEXT's own server** is refused: "this is this jnext's own DZRP server". A JNEXT cannot debug itself,
  because the debugger and the server would be one thread waiting for each other.

## Security

DZRP has **no authentication and no encryption**. Anyone who can reach the remote's port controls that machine and
can read and write all of its memory. The *remote's* `--debug-listen-address` decides who can connect: it listens on
loopback only unless you widen it, and it refuses to be widened without a port. To debug a JNEXT on another computer,
keep both on a network you trust, or tunnel the port instead of exposing it, for example
`ssh -L 11000:127.0.0.1:11000 user@other-computer` and then `tcp:127.0.0.1:11000`.

The debugger window shows the remote's name, its version and the reasons it sends as plain text, cut to a fixed
length: a hostile remote cannot put markup or control characters on your screen.
