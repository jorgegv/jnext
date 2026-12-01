# Setting up a real Next for debugging

This page takes you from nothing installed to a first source-level session on a **real ZX Spectrum Next**, debugged over
WiFi from JNEXT's debugger window: build the dezogif_ng WiFi debug stub, install it on the Next, connect, upload a program
and step through it. What the window then does and does not do on a real Next is in
[Debugging a real Next](21-debugging-a-real-next.md). dezogif_ng does not publish ready-made binaries yet, so the procedure
builds the ROM yourself; this page was checked against dezogif_ng **build 00.27** (the number its screen shows).

### 1. What you need

On the Next:

- A Next whose core is **03.01.10 or later** (the stub needs the NMI that does not use the stack). The stub *is* the
  Multiface ROM, and it is the NMI (yellow) button that starts it.
- The Next on your WiFi network, with its on-board ESP-01 module (step 5).
- An SD card you can put in a computer (a card reader), or another way to copy files to it: the files are plain files
  in two folders (step 3).

On the computer you build on:

- `git`, `make`, `python3` (the build uses it to make the ROM's checksum), and **sjasmplus** (dezogif_ng's own build is
  made with version 1.23.1).
- **z88dk** (`zcc`), only to build the two small NextZXOS tools that install the ROM (`.mfinstall` and `mfselect`). The
  ROM itself needs only sjasmplus. The z88dk used for the build here is 2.4.

On the computer you debug from:

- JNEXT with the Qt debugger window.
- A network path to the Next (same network, nothing between them that blocks TCP port 11000).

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
lists every target. If `sjasmplus` or `zcc` is not on your `PATH`,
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

![mfselect's first run asks whether to save the installed Multiface ROM as the original](../../img/real-next-mfselect-first-run.png)

**Way A, recommended: `.mfinstall --load wifi`, until power-off.** From the NextZXOS command line:

```
.mfinstall --load wifi
```

The screen blanks for a moment in the middle of the operation; that is expected. After the blank the screen says
`Live ROM: dezogif_ng WiFi 00.27` and `Live now. Press NMI to enter.` The stub is then live at the next NMI button press,
with no reset and no power cycle.

![The screen after .mfinstall --load wifi: Live ROM: dezogif_ng WiFi 00.27, Live now. Press NMI to enter.](../../img/real-next-mfinstall.png)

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

![mfselect's menu with dezogif_ng WiFi (ESP-01) selected](../../img/real-next-mfselect-menu.png)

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

![The dezogif_ng stub waiting for a debugger: Connect at 192.168.1.42:11000, No debug session yet.](../../img/real-next-stub-waiting.png)

(The core, the baud rate and the address are your Next's own.) **B** toggles the idle border colour change, and **C** the PC break, which lets **Pause** stop a running program. The line to read is **`Connect at ADDRESS:11000`**: that
is the address and port JNEXT connects to. The WiFi status is checked again about once a minute while the stub is idle, so
a Next that came up before its router corrects the line by itself. Instead of an address you may see **No WiFi address.
Set the Next up first: run wifi2.bas** (step 5 is not done, or the Next has not joined yet) or **ESP-01 setup failed. Check
it is fitted and enabled.** (the module is absent, disabled or not answering at the speed the stub uses). While idle the
border cycles in colour.

To start the stub afresh later, hold Symbol Shift (or CTRL) while pressing the button.

### 7. Connect from JNEXT

Use **Debug > Remote Target...**: type the **Host** (the address from the stub's screen) and the **Port** (11000), leave
the two timeouts at 5000 and 2000 ms, and press **Connect**.

![The Remote Target dialog connected to 192.168.1.42, port 11000](../../img/real-next-remote-dialog.png)

Or start JNEXT already connected to the Next:

```console
$ jnext --remote-target tcp:192.168.1.42:11000
```

([Starting from the command line](18-starting-from-the-command-line.md) has the option's rules.) **Connect while the stub is
stopped**: while a program runs on the Next, any byte that reaches it breaks the program (the ESP-01's own `CONNECT` line
included), so a connection made then stops it.

The dialog shows "Connecting...", then "Connected to ...". The debugger window opens on the Next, with `dezogif v2.2.1` in
its title and in the status bar (the stub's program name; the build number is on the Next's screen), and the stub's screen
reads **Session opened - CMD_INIT**. The panels show the Next as it is: registers showing `?`, memory slots 0 to 7 at the
stub's defaults. Run, the steps and Run to Cursor are greyed with *no program loaded: upload one*.

![The debugger window on the Next before an upload: registers show ?, Run and the steps are greyed](../../img/real-next-connected.png)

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

   ![The debugger window on the Next, stopped at main.c:19 in the Source tab](../../img/real-next-source.png)
4. **Step Over** (Ctrl+F7) runs one line; **Step Into** (Ctrl+F6) enters `square`; **Step Out** (Ctrl+F8) returns. Each step is
   several round trips over WiFi and takes about a third of a second.
5. **Continue** again and, while the program loops, press **Pause** to stop it where it is.

The addresses and the exact stops depend on the z88dk build ([A first session](../source-debugger/01-a-first-session.md)
lists those of z88dk 2.4). Uploading puts the program in the Next's RAM only; to run the same program again, upload it again
(every new connection starts again from "no program loaded").

### 9. Disconnect, and go back to NextZXOS

Press **Disconnect** in **Debug > Remote Target...** (the debugger window stays open, on the local machine), or close the debugger window. A program that is running is paused first
and its breakpoints are taken out; a program that is stopped is left stopped. The stub's screen
reads **Session closed - CMD_CLOSE** and it is again waiting for a debugger: you can connect again, from this JNEXT or another.

The Next is now running the stub, not NextZXOS. To go back to NextZXOS, press **R** on the stub's screen (it resets the
Next) or power-cycle the Next. Then, with Way A, the Next is back to its stock Multiface ROM at the next power-on; with
Way B the stub stays installed (undo it as in step 4).

## Troubleshooting

| What you see | Cause | What to do |
|---|---|---|
| The connect ends with `connect to tcp:HOST:PORT timed out after 5000 ms` | The Next's TCP server is not reachable: the stub is not up, the address is wrong, or something blocks the route | Check the Next shows the waiting screen with `Connect at ADDRESS:11000` (press **NMI** if it shows NextZXOS: the stub starts only when you press the button); use that address; check both are on the same network and that nothing blocks TCP 11000 |
| The connect ends at once with `connect to tcp:HOST:PORT failed: connect failed: Connection refused` (the last words are the operating system's own text; Windows words them differently) | Nothing is listening on port 11000: the Next is on the network but the stub is not running (it shows NextZXOS) | Press **NMI** on the Next to start the stub, then connect again |
| The connect ends with `no reply to CMD_INIT (seq 1) within 2000 ms`: the TCP connection is made but the stub never answers the first command, and the window does not open | The stub is not in its idle waiting state (it has gone silent, as seen on a real Next) | Press the **NMI** button on the Next so that the stub is on its screen and waiting, then connect again |
| `unsupported DZRP remote "dezogif v..." (DZRP ...); only the WiFi dezogif_ng stub (DZRP 2.1.0 over TCP) is supported`, or the same with another name | The ROM on the Next is not the WiFi build (it is the serial build, or another dezogif), or a build that does not answer as `dezogif v2.2.1` | Read the first line of the stub's screen: it must say `dezogif_ng WiFi build NN.NN`. Install the WiFi ROM (step 4) and check the build number (step 2) |
| The program stops when you connect | You connected while a program ran: the ESP-01's `CONNECT` line reached it, and any byte breaks a running program | Connect only while the stub is stopped (press **NMI** first). The stop is harmless; upload or continue as usual |
| The stub's screen says **Command not supported** | The stub was sent a command it does not serve. A second command sent before the first was answered is one cause | Nothing to do: the stub resets its session and JNEXT can connect again. No reset of the Next is needed |
| The stub's screen says **Session lost - client gone** | The stub noticed that the client went away without closing (JNEXT closed, the network dropped, the computer slept) | Nothing to do: the stub went back to idle by itself. Connect again |
| The window freezes and says the link is lost, with **Reconnect** and **Disconnect** | The Next stopped answering within the Reply timeout | **Reconnect**. If that fails, either wait 5 to 30 minutes for the Next's WiFi module to drop the old connection, or power-cycle the Next and, with Way A, run `.mfinstall --load wifi` again and press NMI. **Disconnect** returns to the local debugger. Raise the Reply timeout only for a slow network |
| **No WiFi address. Set the Next up first: run wifi2.bas** on the stub's screen | The ESP-01 has no address | Step 5. Check **Connected to:** and **IP Address:** in `wifi2.bas`; power-cycle the Next; check nothing else uses the ESP-01 |
| **ESP-01 setup failed. Check it is fitted and enabled.** | The module is absent, disabled, or its speed was changed (`.ESPBAUD`) | Power-cycle; do not run NextSync, NXtel or `.UART` before the stub |
| **Core Version not supported, should be >= 03.01.10** | The Next's core is older than the stub needs | Update the Next's core |
| The NMI button shows the stock Multiface and not the stub's screen | The stub is not installed (Way A lasts only until power-off) | Run `.mfinstall --load wifi` again (step 4) |

When the link is lost the window freezes and offers Reconnect and Disconnect:

![The link-lost notice with Reconnect and Disconnect](../../img/real-next-link-lost.png)

If **Pause** does not stop a program, JNEXT's log says so and tells you to press the Next's NMI button ([While the program
runs](21-debugging-a-real-next.md#while-the-program-runs)).
