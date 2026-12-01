# Debugging a real Next

The debugger window can debug a **real ZX Spectrum Next** over WiFi. The Next runs the WiFi build of
the [dezogif_ng](https://github.com/jorgegv/dezogif_ng) debug stub, JNEXT's window connects to it, and from there it is
the same window as for [another JNEXT](19-debugging-a-remote-target.md): registers, memory, memory slots, NextREGs,
breakpoints, stepping, Run, Pause. A real Next has no debugger inside it, so what the stub cannot do is greyed, with the
reason in the tooltip; the sections below say what and why. The first thing to know is that **the Next has no program
to debug until you upload one**.

## What you need

- A Next whose core is **03.01.10 or later** (the stub needs the NMI that does not use the stack).
- The Next on your network: set its WiFi up once with `/apps/wifi/setup/wifi2.bas` (the ESP-01 keeps its own
  credentials). The stub listens on the Next's address, TCP port 11000.
- The **WiFi build** of the dezogif_ng ROM installed on the Next (next section).
- JNEXT with the Qt debugger window.

Only the WiFi build is served. A serial (UART) build, another dezogif version that does not answer DZRP 2.1.0 as
`dezogif v2.2.1`, CSpect and ZEsarUX are refused when you connect, with a reason that names what they are; a program that
uses the Next's ESP-01 itself cannot be debugged over WiFi, since there is only one.

## Install the WiFi ROM

dezogif_ng's own documentation is the reference for building and installing it
([github.com/jorgegv/dezogif_ng](https://github.com/jorgegv/dezogif_ng)): you build the ROM with sjasmplus and copy its
`build/deploy/` folder to the SD card's root. The ROM is the Multiface ROM, so it is installed the way the Multiface
firmware is:

- **`.mfinstall --load wifi`** from the NextZXOS command line installs it into the Next's Multiface memory, live at the
  next NMI button press, until power-off (`.mfinstall --auto` in `AUTOEXEC.BAS` installs whatever `mfselect/mfinstall.yml` names, at every start);
- **`mfselect`** replaces the Multiface ROM file on the card with it for good.

The card is the Next's own, not JNEXT's.

## Start the stub

Boot NextZXOS, then press the Next's **NMI button** (the yellow one). The stub takes the screen and shows its status;
the Next is now stopped, waiting for a debugger. Press the button again only to stop a program the stub cannot
pause itself (see the Copper note below).

## Connect

Use **Debug > Remote Target...** with the Next's address and port 11000, or start with
`jnext --remote-target tcp:ADDRESS:11000` ([Starting from the command line](18-starting-from-the-command-line.md)).
**Connect while the stub is stopped**: while a program runs on the Next, any byte that reaches it breaks the program
(the ESP-01's own `CONNECT` line included), so a connection made then stops it. The window opens on the Next with the title and the status bar naming
`dezogif v2.2.1`.

## Upload a program

Right after the connect there is **no program**: the stub has a machine to look at but nothing to debug. Run, Step Into,
Step Over, Step Out, Run to Cursor and the registers' Core group say so: *"no program loaded: upload one"*.

**Debug > Upload Program...** puts a `.nex` file on the Next and stops at its entry point, in RAM only (the Next's SD card is
never written). Once SP, PC and the memory slots are set the greyed items come to life. How an upload behaves, what is
refused (16K banks 45 to 47 are the stub's own; a V1.3 file; an expanded-RAM file) and what is not replicated is in
[Starting from the command line](18-starting-from-the-command-line.md). Every new connection starts again from "no program
loaded" (the window sets that state at each connect and clears it once an upload has set SP, PC and the slots), so upload
again after a reconnect.

Slots 1 to 7 show the stub's defaults right after a connect (ROM, ROM, 10, 11, 4, 5, 0 and 1); slot 7 is the one
the window uses for memory reads at 0xE000 and up. The stub itself sits in a bank of its own while it is stopped.

## What is greyed on a real Next, and why

Everything that [greys on another JNEXT](19-debugging-a-remote-target.md#what-works-and-what-is-greyed) is greyed here too.
A real Next adds these, each with its tooltip, `Not available on dezogif v2.2.1: <reason>`:

| What is greyed | Reason shown |
|---|---|
| Read and write watchpoints | dezogif_ng has no watchpoints |
| The Memory panel's page and ROM views | page and ROM views are not available on dezogif_ng |
| The Sprites panel | the Next cannot read sprite attributes or patterns back |
| Any edit that would need a command while the program runs, until it stops | dezogif_ng takes nothing but CMD_PAUSE while the program runs |
| Panel data read while the program runs (shown as the last stop, marked stale) | the stub is not executing while the program runs: reads show the last stop |
| Run, the step actions and Run to Cursor, until a program is uploaded | no program loaded: upload one |

The registers **IM, IFF1, IFF2, HALT and MEMPTR** show `?`: the stub cannot read them back. The window
refreshes its panels at each stop only, and only the ones you can see: a panel on a tab that is not showing is read when you bring
the tab to the front. Each read over WiFi costs real time, so expect a step over a C line to take about a quarter of a second and a
Step Out of a function about a fifth (measured on a Next Issue 4 over WiFi); the NextREG panel reads only the registers you can see, about a fifth of a second
more per step while its tab is in front (all 256 would be about two seconds).

## While the program runs

The stub does not execute while your program runs, so **the only thing that can reach a running program is Pause**. In
practice:

- The panels show the **last stop**, marked as stale, until the program stops again. Nothing is sent to the Next
  for a panel read while it runs.
- **Pause** stops the program (the stub polls for it once per frame). If the program does not stop, the log says so and
  tells you to press the Next's NMI button.
- **An edit to the breakpoints while the program runs** is a short **absorbed pause**: JNEXT pauses the program,
  applies the change and runs it again, and you see no stop. If Pause cannot reach the program, the edit is queued (the log says
  *queued: applied at the next stop*) and applies at the next stop.
- Closing the window or disconnecting while the program runs pauses it first, takes the breakpoints out and then
  closes.

## Breakpoints and stepping

Breakpoints are `RST 0` bytes that JNEXT writes into the program while it runs and takes out at every stop, so:

- They work **in RAM only**, not in ROM, and not at 0x0000-0x0007 or 0x0066-0x0073 (the addresses the stub itself uses).
- A program that **rewrites a breakpoint's byte** keeps what it wrote: JNEXT puts a byte back only where it still finds
  its own patch.
- Step Into, Step Over, Step Out and Run to Cursor use temporary breakpoints as they do on another JNEXT, and a step
  refuses at a forbidden address with its reason. Step Out runs to the return address of the innermost call found on the
  stack; when that address is in ROM or another place the stub cannot patch, it steps instruction by instruction instead. A real Next
  has no watchpoints, so a routine that consumes its return address and jumps into its caller (z88dk's `switch` helper) does not
  stop by itself: press Pause. `RST 8` (esxDOS calls) is stepped as one instruction.
- Continuing from a breakpoint is two continues: one that steps off it and one that runs.
- If the link is lost while the program runs, JNEXT says in its log which bytes were left in the Next, and asks at
  the next connection whether to restore them ([Starting from the command line](18-starting-from-the-command-line.md)).

## What the stub does to your program

While you debug, the Next is not running your program in isolation:

- The stub puts a **Copper list** in place that raises the NMI for Pause. A program that uses the Copper itself
  loses Pause (the stub cannot merge into a list it cannot read) unless it carries the stub's two Copper
  instructions, which dezogif_ng's own documentation shows, and then only the NMI button works. The **C** key on
  the stub's screen turns the Pause feature off.
- The poll costs a little processing time each frame, and the R register, which every instruction advances, the stub's
  included, shows a different value at a stop from an uninterrupted run.
- 16K banks 45 to 47 (8K pages 91 to 94) belong to the stub.
- The joystick ports are **not** taken over in WiFi mode, so a real joystick keeps working while you debug over WiFi (that
  caveat belongs to the serial build, which is not served here).

## Security

The stub listens on the Next's address on your network with **no authentication and no encryption**. While it runs, anyone on that
network can connect to port 11000 and read or write all of the Next's memory. Debug on a network you trust.
