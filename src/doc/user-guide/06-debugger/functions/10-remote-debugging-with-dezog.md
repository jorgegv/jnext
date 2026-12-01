# Remote debugging with DeZog

[DeZog](https://github.com/maziac/DeZog) is a Z80 debugger that runs inside
Visual Studio Code: breakpoints in your source files, stepping, registers,
memory and disassembly views. It talks to the machine it debugs over the DeZog
Remote Protocol (DZRP). JNEXT serves that protocol, so DeZog can debug a
program running in JNEXT the same way it debugs one in CSpect or on a real
Next.

## Starting JNEXT for DeZog

Give JNEXT a TCP port to listen on:

```console
$ jnext --dzrp-port 11000 --load mygame.nex
```

The log confirms it:

```
[13:10:21.837] [debugger] [info] dzrp: listening on 127.0.0.1:11000
```

`jnext --debugger mygame.nex` is the same with the machine already paused where the
program starts, and DZRP on port 11000 unless you give another protocol port or
`--dzrp-port` (see [Starting from the command line](18-starting-from-the-command-line.md)).

`--dzrp-port 0` lets the system pick a free port and prints it in that same
line, which is handy for scripts. The server is off unless you give the
option, and it works in every frontend — the Qt window, the SDL build and
`--headless`.

## Pointing DeZog at it

In your project's `.vscode/launch.json`, use a `cspect` remote with JNEXT's
port:

```json
{
    "type": "dezog",
    "request": "launch",
    "name": "JNEXT",
    "remoteType": "cspect",
    "cspect": { "hostname": "localhost", "port": 11000 },
    "sjasmplus": [ { "path": "mygame.sld" } ],
    "topOfStack": "stack_top"
}
```

The assembler and label settings are DeZog's, not JNEXT's; see DeZog's own
documentation for them. DeZog releases that have a `dzrp` remote type can use
that instead, with the same port.

Start debugging in VS Code. **Connecting pauses the machine** and DeZog shows
where it stopped.

## What to expect

- **DeZog's breakpoints are its own.** Breakpoints and watchpoints set from
  DeZog are kept apart from the ones in JNEXT's debugger window: they stop the
  machine whether that window is open or closed, and they are removed when
  DeZog disconnects. A DeZog session that crashes cannot leave the machine
  stopped on one of them.
  In JNEXT's debugger window DeZog's breakpoints appear in the Breakpoints panel as `Execute (client N)` and its
  watchpoints as `Read`, `Write` or `Read/Write (client N)`, all read-only. The breakpoints are not drawn as a dot in
  the Disassembly or Source breakpoint columns, and a click there does not remove them
  (see [Whose breakpoints the gutters show and change](../panels/08-breakpoints.md#whose-breakpoints-the-gutters-show-and-change)).
- **Disconnecting resumes the machine** if the pause was DeZog's own and
  nothing else is attached. If JNEXT's debugger window is open, or another
  remote debugger is connected, the machine stays paused and the pause becomes
  theirs. A pause you made yourself in JNEXT's debugger window stays.
- **Both can drive the machine.** JNEXT's debugger window and DeZog control the
  same machine, and whichever acted last wins. If something other than DeZog
  stops the machine while DeZog has it running — you press Pause in the
  debugger window, or a magic breakpoint fires — DeZog is told it stopped, and
  why.
- **A ROM slot is bank 0xFF.** The slot banks DeZog reads in `CMD_GET_REGISTERS` say
  0xFF for every slot that reads ROM, including a slot 0 or 1 whose NextREG 0x50 or 0x51
  holds 0xE0 to 0xFE (the Next reads ROM there). DZRP has no value for an overlay (DivMMC,
  Layer 2, the Multiface) or for a slot where nothing answers, so those show the slot's NextREG value.
- **One client at a time.** A second connection is closed straight away.
- **Hands off during an RZX.** While an RZX recording or playback is running,
  DeZog cannot read or write a port, or change memory, a register, a memory
  slot or the border: JNEXT refuses and logs a warning saying why. A recording
  cannot carry such a change, and a port read can disturb the device it reads.
- **Saving and restoring the state** (`-state save` and `-state restore` in
  DeZog's debug console) keeps the state inside JNEXT for the current session
  only; the file DeZog writes just refers to it. A state can be saved only at a
  frame boundary, so right after a breakpoint hit the save is refused — pause
  the machine by hand, then save.
- **Not served:** the commands a hardware stub uses to patch breakpoints into
  memory, and DeZog's `-dbg cmd_exec_asm`. JNEXT answers them empty and logs a
  warning, so DeZog never hangs waiting.

JNEXT can also be the client: its own debugger window can debug another JNEXT that serves DZRP, see
[Debugging another JNEXT](19-debugging-a-remote-target.md), or a real Next running the dezogif_ng stub, see
[Debugging a real Next](21-debugging-a-real-next.md) (set-up: [Setting up a real Next for debugging](20-setting-up-a-real-next.md)).

## Headless runs

With `--headless`, a client that holds the machine paused holds its frames
too: nothing is emulated, and JNEXT sleeps until the next command instead of
using the CPU. The automatic exit is still a hard bound — while a client holds
the machine paused, `--delayed-automatic-exit` (in either form) is counted in
wall time, one frame per 20 ms — so a run with a debugger attached still ends
on time.

## Security

The server listens on `127.0.0.1` only, so only programs on your own machine
can reach it. `--debug-listen-address` changes that (for example `0.0.0.0` to
debug from another computer), and it is refused unless a server port is given
too. **DZRP has no authentication**: anyone who can reach the port controls the
machine and can read and write all of its memory, so widen it only on a network
you trust.

A page can serve DZRP to DeZog too, through a bridge: see [8.6](../../08-web-page/06-debugging-from-the-page.md).

---

For the full list of command-line options mentioned here, see **jnext**(1) or
[USAGE.md](https://github.com/jorgegv/jnext/blob/main/USAGE.md).
