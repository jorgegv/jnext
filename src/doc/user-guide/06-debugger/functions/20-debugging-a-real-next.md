# Debugging a real Next

The debugger window can debug a **real ZX Spectrum Next** over WiFi. The Next runs the WiFi build of
the [dezogif_ng](https://github.com/jorgegv/dezogif_ng) debug stub, JNEXT's window connects to it, and from there it is
the same window as for [another JNEXT](19-debugging-a-remote-target.md): registers, memory, memory slots, NextREGs,
breakpoints, stepping, Run, Pause. A real Next has no debugger inside it, so what the stub cannot do is greyed, with the
reason in the tooltip; the reference sections after the procedure say what and why. The first thing to know is that
**the Next has no program to debug until you upload one**.

This page starts with a step-by-step procedure, from nothing installed to a first source-level session, then has a
troubleshooting section and the reference material. dezogif_ng does not publish ready-made binaries yet, so the
procedure builds the ROM yourself; the build was tested with dezogif_ng **build 00.27**, the build number its screen shows
and the one this page was checked against.

## Set-up, step by step

### 1. What you need

On the Next:

- A Next whose core is **03.01.10 or later** (the stub needs the NMI that does not use the stack), with a machine
  configuration that has the **Multiface** enabled: the stub *is* the Multiface ROM, and it is the NMI (yellow) button
  that starts it.
- The Next on your WiFi network, with its on-board ESP-01 module (step 5).
- An SD card you can put in a computer (a card reader), or another way to copy files to it: the files are plain files
  in two folders (step 3).

On the computer you build on:

- `git`, `make`, `python3` (the build uses it to make the ROM's checksum), and **sjasmplus** (dezogif_ng's own build is
  made with version 1.23.1).
- **z88dk** (`zcc`), only to build the two small NextZXOS tools that install the ROM (`.mfinstall` and `mfselect`). The
  ROM itself needs only sjasmplus. The z88dk used for the build here is 2.4.
- A network path from the computer running JNEXT to the Next (same network, nothing between them that blocks TCP port 11000).

On the computer you debug from: JNEXT with the Qt debugger window.

Only the WiFi build is served. A serial (UART) build, another dezogif version that does not answer DZRP 2.1.0 as
`dezogif v2.2.1`, CSpect and ZEsarUX are refused when you connect, with a reason that names what they are; a program that
uses the Next's ESP-01 itself cannot be debugged over WiFi, since there is only one.

### 2. Get and build the WiFi ROM

```console
$ git clone https://github.com/jorgegv/dezogif_ng
$ cd dezogif_ng
$ make mfinstall
```

`make mfinstall` builds the WiFi ROM, the serial ROM (it builds both, and you will use only the WiFi one), the
`.mfinstall` dot command and `mfselect`, and ends by printing the list of files to copy. Running `make` with no target
lists every target; `make mf-rom-wifi` alone builds only the WiFi ROM (`build/enNextMf-wifi.rom`, 8192 bytes) and needs
no z88dk, but then you have no tool to install it with, so use `make mfinstall`. If `sjasmplus` or `zcc` is not on your `PATH`,
the build stops with an error naming the missing program; `make SJASMPLUS=/path/to/sjasmplus` points the build at one.

Where everything lands: the card's files are in **`build/deploy/`**, already laid out as the card expects them:

```
build/deploy/
    dot/mfinstall
    mfselect/dezowifi.rom
    mfselect/dezowifi.sum
    mfselect/dezouart.rom
    mfselect/dezouart.sum
    mfselect/mfinstall.yml
    mfselect/mfselect.nex
```

Nothing needs renaming. The `.rom` and `.sum` files come from the same build and must stay together: a `.rom` with a
`.sum` from another build is refused by the tools.

**Check the build number.** The ROM carries its build in a text field, and the stub's screen shows it later as
`dezogif_ng WiFi build 00.27`. On the computer:

```console
$ grep -a -o 'DeZoGiFnG_WIFI_[0-9A-F]*' build/deploy/mfselect/dezowifi.rom
DeZoGiFnG_WIFI_0027
```

The last four digits are the build number, shown on the Next as `00.27` (high byte, dot, low byte). It is also the
`build_number` line of `version.yaml` in the checkout. This is the number to quote if you ask for help.

### 3. Copy the files to the Next's SD card

Put the Next's SD card in a card reader, and copy the *contents* of `build/deploy/` to the **root of the card**, keeping
the folders:

```console
$ cp -r build/deploy/* /path/to/the/mounted/card/
```

so that the card has `/dot/mfinstall` and the `/mfselect/` folder with the six files above. The folder name
`/mfselect/` is fixed: the tools look for their files there and nowhere else, and `.mfinstall` itself must be in `/dot/`
(NextZXOS looks up dot commands there). Unmount the card properly (so that every write has reached it), put it back in the
Next, and boot NextZXOS.

The card is the Next's own, not JNEXT's. These files are new files in two folders; no existing ROM is touched by the copy.

### 4. Install the stub

The stub *is* the Next's Multiface ROM, so installing it means replacing the Multiface ROM. There are two ways, with
different reach. Do the first-time step, then choose one.

**First time only: let `mfselect` keep a copy of the stock ROM.** From the NextZXOS command line:

```
.nexload /mfselect/mfselect.nex
```

On its first run `mfselect` offers to save the Multiface ROM that is currently installed as the original, and asks you
to confirm; answer yes, then choose **Exit without changes** (arrow keys and ENTER). It refuses to save a copy when the
installed ROM is already dezogif_ng's, so that the debug stub is never saved as "the stock ROM": if you have installed the
stub by hand before, restore the stock ROM first. This copy (`/mfselect/original.rom`) is what the way back needs.

**Way A, recommended: `.mfinstall --load wifi`, until power-off.** From the NextZXOS command line:

```
.mfinstall --load wifi
```

The screen blanks for a moment in the middle of the operation; that is expected. The last line says whether it worked and
names the live ROM, for example `Live ROM: dezogif_ng WiFi 00.27`. The stub is then live at the next NMI button press,
with no reset and no power cycle.

- *What it changes on the card*: nothing. The ROM is written into the Multiface's memory, never to the card.
- *How long it lasts*: until power-off. After the next power-on the card's ROM is what loads again, so run the command
  again each session; `.mfinstall --auto` does it from a `c:/nextzxos/autoexec.bas` saved with `LINE 10` (the file
  `mfselect/mfinstall.yml` says which build `--auto` installs; it ships saying `wifi`, and
  `.mfinstall --configure none` makes `--auto` do nothing).
- *How to undo it*: `.mfinstall --unload` puts the stock ROM back at once (it needs the copy made above), or
  switch the Next off.

**Way B: `mfselect`, permanently.** Run `.nexload /mfselect/mfselect.nex`, choose **dezogif_ng WiFi (ESP-01)** and press
ENTER. It replaces `machines/next/enNextMf.rom` **on the card** with the stub, verifies the copy by reading it back, and
tells you to **power-cycle**: the Multiface ROM is read at power-on. The stub is then there on every boot.

- *What it changes on the card*: the one file `machines/next/enNextMf.rom`.
- *How to undo it*: run `mfselect` again, choose **Official Multiface NMI ROM**, and power-cycle.

While the stub is installed, the NMI button no longer opens the stock Multiface; that is the price of the permanent way,
and the reason Way A is the recommended one.

### 5. Put the Next on your WiFi, and find its address

The stub never joins a network: it only uses the ESP-01 as it finds it. Set the WiFi up **once**, with NextZXOS's own
wizard, `/apps/wifi/setup/wifi2.bas` (run it from the Browser, or `LOAD "/apps/wifi/setup/wifi2.bas"`): choose
**1 Set Manual SSID**, enter the network and its passphrase. Not `wifi.bas`, which is the older wizard. The ESP-01 keeps
the credentials in its own memory, so this is once per machine, not once per session.

Re-run the wizard to check: **Connected to:** must name your network and **IP Address:** must show an address. The stub
shows the same address on its own screen (next step). A fixed address for the Next (a DHCP reservation on your router)
saves you from looking it up again.

Nothing else may use the ESP-01 while you debug: NextSync, NXtel and similar reconfigure the module under the stub.

### 6. Start the stub

Boot NextZXOS and press the Next's **NMI button** (the yellow one; dezogif_ng calls it M1). The stub takes the screen and
the Next is stopped, waiting for a debugger. The screen looks like this:

```
dezogif_ng WiFi build 00.27
DZRP v2.1.0
Core: 03.02.03
ESP Baudrate: 460800
Video timing: 0

Remote debugger ACTIVE
Connect at 192.168.1.42:11000
No debug session yet.

Keys:
R = Reset
B = Border
C = PC break
```

(The core, the baud rate and the address are your Next's own.) The line to read is **`Connect at ADDRESS:11000`**: that
is the address and port JNEXT connects to. The WiFi status is checked again about once a minute while the stub is idle, so
a Next that came up before its router corrects the line by itself. Instead of an address you may see **No WiFi address.
Set the Next up first: run wifi2.bas** (step 5 is not done, or the Next has not joined yet) or **ESP-01 setup failed. Check
it is fitted and enabled.** (the module is absent, disabled or not answering at the speed the stub uses). While idle the
border cycles in colour.

To start the stub afresh later, hold Symbol Shift (or CTRL) while pressing the button.

### 7. Connect from JNEXT

Use **Debug > Remote Target...**: type the **Host** (the address from the stub's screen) and the **Port** (11000), leave
the two timeouts at 5000 and 2000 ms, and press **Connect**. Or start JNEXT on the Next directly:

```console
$ jnext --remote-target tcp:192.168.1.42:11000
```

([Starting from the command line](18-starting-from-the-command-line.md) has the option's rules.) **Connect while the stub is
stopped**: while a program runs on the Next, any byte that reaches it breaks the program (the ESP-01's own `CONNECT` line
included), so a connection made then stops it.

The dialog shows "Connecting...", then "Connected to ...". The debugger window opens on the Next, with `dezogif v2.2.1` in
its title and in the status bar (the stub's program name; the build number is on the Next's screen), and the stub's screen
reads **Session opened - CMD_INIT**. The panels show the Next as it is: registers all zero, memory slots 1 to 7 at the
stub's defaults. Run, the steps and Run to Cursor are greyed with *no program loaded: upload one*.

### 8. Upload a program and debug it, with a z88dk C program

The program is the one of [A first session](../source-debugger/01-a-first-session.md) (four small files: `main.c`,
`util.c`, `util.h`, `asmfn.asm`). Build it on your computer with the line that gives the Source tab its C lines:

```console
$ zcc +zxn -clib=new -debug -m --list -subtype=nex -create-app -o prog main.c util.c asmfn.asm
```

`-debug -m` writes the map, `--list` the listings, `-create-app` the `prog.nex` you upload. Keep `prog.nex`, `prog.map`,
`prog_CODE.bin` and the `.lis` files together, and the sources where the compiler saw them ([Building programs with
z88dk](../source-debugger/02-building-with-z88dk.md) says why and what else works).

1. In the debugger window choose **Debug > Upload Program...** and pick `prog.nex`. The window waits while the pages are sent
   over WiFi, then stops at the program's entry point: the log lines name the symbols
   and source lines loaded from `prog.map`, and the greyed items come to life. The Next's SD card is never written.
2. The Source tab shows z88dk's start-up code at the entry, as in the first session. In the **Breakpoints** panel press
   **Add**, leave the type on Execute, and enter `main.c:19`.
3. Press **F5: Continue**. The program runs on the Next and the window stops at `main.c:19`, shown in the Source tab.
4. **Step Over** (Ctrl+F7) runs one line; **Step Into** (Ctrl+F6) enters `square`; **Step Out** (Ctrl+F8) returns. Each step is
   several round trips over WiFi and takes a fraction of a second (about a quarter of a second for a step over a C line, a
   fifth for a Step Out).
5. **Continue** again and, while the program loops, press **Pause** to stop it where it is.

The addresses and the exact stops depend on the z88dk build ([A first session](../source-debugger/01-a-first-session.md)
lists those of z88dk 2.4). Uploading puts the program in the Next's RAM only; to run the same program again, upload it again
(every new connection starts again from "no program loaded").

### 9. Disconnect, and go back to NextZXOS

Press **Disconnect** in **Debug > Remote Target...**, or close the debugger window. A program that is running is paused first,
the breakpoints are taken out, and the window closes; a program that is stopped is left stopped. The stub's screen
reads **Session closed - CMD_CLOSE** and it is again waiting for a debugger: you can connect again, from this JNEXT or another.

The Next is now running the stub, not NextZXOS. To go back to NextZXOS, press **R** on the stub's screen (it resets the
Next) or power-cycle the Next. Then, with Way A, the Next is back to its stock Multiface ROM at the next power-on; with
Way B the stub stays installed (undo it as in step 4).

## Troubleshooting

| What you see | Cause | What to do |
|---|---|---|
| The connect ends with `connect to tcp:HOST:PORT timed out after 5000 ms`, or never answers | The Next's TCP server is not reachable: the stub is not up, the address is wrong, or something blocks the route | Check the Next shows the waiting screen with `Connect at ADDRESS:11000` (press **NMI** if it shows NextZXOS: the stub starts only when you press the button); use that address; check both are on the same network and that nothing blocks TCP 11000 (a router with "client isolation", a firewall between the networks); try the address from another machine |
| The TCP connection is made but the stub never answers the first command, and the window does not open | The stub is not in its idle waiting state (it has gone silent, as seen on a real Next) | Press the **NMI** button on the Next so that the stub is on its screen and waiting, then connect again |
| `unsupported DZRP remote "dezogif v..." (DZRP ...); only the WiFi dezogif_ng stub (DZRP 2.1.0 over TCP) is supported`, or the same with another name | The ROM on the Next is not the WiFi build (it is the serial build, or another dezogif), or a build that does not answer as `dezogif v2.2.1` | Read the first line of the stub's screen: it must say `dezogif_ng WiFi build NN.NN`. Install the WiFi ROM (step 4) and check the build number (step 2) |
| The program stops when you connect | You connected while a program ran: the ESP-01's `CONNECT` line reached it, and any byte breaks a running program | Connect only while the stub is stopped (press **NMI** first). The stop is harmless; upload or continue as usual |
| The stub's screen says **Command not supported** | The stub was sent a command it does not serve. A second command sent before the first was answered is one cause | Nothing to do: the stub resets its session and JNEXT can connect again. No reset of the Next is needed |
| The stub's screen says **Session lost - client gone** | The stub noticed that the client went away without closing (JNEXT closed, the network dropped, the computer slept) | Nothing to do: the stub went back to idle by itself. Connect again |
| The window freezes and says the link is lost, with **Reconnect** and **Disconnect** | The Next stopped answering within the Reply timeout | **Reconnect**. If it does not connect, wait a few minutes: a Next whose old connection vanished refuses new ones until the module drops it (about five to thirty minutes), and its keys still work (**B** toggles the border) while it is idle. **Disconnect** returns to the local debugger. Raise the Reply timeout only for a slow network |
| **No WiFi address. Set the Next up first: run wifi2.bas** on the stub's screen | The ESP-01 has no address | Step 5. Check **Connected to:** and **IP Address:** in `wifi2.bas`; power-cycle the Next; check nothing else uses the ESP-01 |
| **ESP-01 setup failed. Check it is fitted and enabled.** | The module is absent, disabled, or its speed was changed (`.ESPBAUD`) | Power-cycle; do not run NextSync, NXtel or `.UART` before the stub |
| **Core Version not supported, should be >= 03.01.10** | The Next's core is older than the stub needs | Update the Next's core |
| The NMI button shows the stock Multiface and not the stub's screen | The stub is not installed (Way A lasts only until power-off) | Run `.mfinstall --load wifi` again (step 4) |

If **Pause** does not stop a program, JNEXT's log says so and tells you to press the Next's NMI button ([While the program
runs](#while-the-program-runs)).

## About the upload

Right after the connect there is **no program**: the stub has a machine to look at but nothing to debug. Run, Step Into,
Step Over, Step Out, Run to Cursor and the registers' Core group say so: *"no program loaded: upload one"*.

**Debug > Upload Program...** puts a `.nex` file on the Next and stops at its entry point, in RAM only. Once SP, PC and the
memory slots are set the greyed items come to life. How an upload behaves, what is refused (16K banks 45 to 47 are the
stub's own; a V1.3 file; an expanded-RAM file) and what is not replicated is in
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
