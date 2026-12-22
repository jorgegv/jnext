# The magic breakpoint and the magic port

Three features for putting hooks in your own code: two for debugging, one for
ending the run from inside the program.

**The magic breakpoint** is an opcode that stops the emulator. JNEXT
recognises two conventions:

- `ED FF` — the ZEsarUX / Spectaculator form
- `FD 00` — the CSpect form since 2.19.9.1, and what the sjasmplus `break`
  instruction assembles to (sjasmplus 1.21.0 and later, with `--zxnext=cspect`)

Enable it with `--magic-breakpoint`, or **Debug ▸ Magic Breakpoint** in the
emulator window; the menu item is ticked whenever it is enabled, whichever way
you did it. When one executes, the machine pauses and the debugger opens
itself if it was closed; execution then carries on right after its two bytes.

When the feature is disabled — and on real hardware — both are two-byte
no-ops, so you can leave them in the source.

**Why not `DD 01`.** Older CSpect and sjasmplus versions used `DD 01`, which
JNEXT does not honour: it runs exactly as on the hardware. It is not a no-op:
the `DD` prefix is ignored and `01 nn nn` runs as `LD BC,nn`, which takes the
two bytes after it as its operand and overwrites `BC`. Had JNEXT honoured it as
a breakpoint, a program using it would behave differently with the feature on and
off, and differently from the hardware. Use `FD 00` instead.

In C with z88dk:

```c
#define MAGIC_BP()  __asm__("defb 0xED, 0xFF")
```

In sjasmplus assembly:

```
        OPT --zxnext=cspect
        break                   ; FD 00: stops here under --magic-breakpoint
```

**The magic port** is a port that prints to the host. Writes to it are logged
to stderr, which makes it a `printf` for code that has nowhere to print. Enable
it with `--magic-port PORT` (the full 16-bit port address is decoded, so you can
pick a port the Next does not decode, such as `0xBEEF`: an even port is the
ULA's, and the Next decodes many odd ones too) and choose the format with
`--magic-port-mode`:

| Mode | Output |
|---|---|
| `hex` | `41` — one hex byte per line (the default) |
| `dec` | `65` — one decimal byte per line |
| `ascii` | Raw characters |
| `line` | Buffered until CR or LF, then the whole line |

`line` is usually what you want for text messages. The magic port is
write-only: reads from it are not intercepted and follow normal port decoding.

```
jnext --magic-port 0xBEEF --magic-port-mode line --load mygame.nex
```

**The magic script port** lets the program tell JNEXT what to do, and today
there is one thing to tell it: `exit`. Run a test program in the full Next
context, have it say when it is done, and get its result in the shell. Enable it
with `--magic-script-port PORT` (use a port the Next does not decode, as for
the magic port; it cannot be the same as `--magic-port`). The program writes a
command line to the port one byte at a time, with `OUT (C),r`:

| Rule | |
|---|---|
| End of line | CR, LF or NUL (a C string's terminator works); an empty line is ignored |
| Command | `exit` or `exit N`, in any case; N is a decimal number from 0 to 255 (default 0) |
| Line | at most 255 bytes, printable ASCII or TAB |
| An invalid line | logged with the reason; the final exit status becomes 1 (an `exit 0` cannot hide it, a non-zero `exit N` is kept); the machine keeps running |

JNEXT ends the run at the end of the frame in which the line was completed,
with status N, whichever frontend it runs in (in the window, quietly, as when it
receives SIGTERM). The program keeps running until then, so park it after the
command with `di` and `halt`. If it writes several `exit` lines in one frame, the
first wins. Without the option the port is not decoded at all, so the program
runs the same on real hardware and with the option off.

In assembly:

```
        ld   bc,$BEEF           ; the script port
        ld   hl,msg
next:   ld   a,(hl)
        or   a
        jr   z,done
        out  (c),a              ; one byte at a time
        inc  hl
        jr   next
done:   di
        halt                    ; wait for JNEXT to end the run
msg:    defm "exit 7", 10
        defb 0
```

In C with z88dk:

```c
#include <z80.h>
#include <intrinsic.h>

#define SCRIPT_PORT 0xBEEF

static void script(const char *line)
{
    while (*line) z80_outp(SCRIPT_PORT, (uint8_t)*line++);
}

int main(void)
{
    script("exit 7\n");
    intrinsic_di();
    for (;;) intrinsic_halt();
}
```

```
jnext --headless --magic-script-port 0xBEEF --load mytest.nex; echo $?
```

prints `7`.

Working examples of the first two are in `demo/magic_bp_demo/` and
`demo/magic_port_demo/` in the JNEXT source tree.

---

For the full list of command-line options mentioned here, see **jnext**(1) or
[USAGE.md](https://github.com/jorgegv/jnext/blob/main/USAGE.md).
