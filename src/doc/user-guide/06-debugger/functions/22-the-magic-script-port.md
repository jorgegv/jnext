# The magic script port

The magic script port lets a program talk to JNEXT. It understands two
commands: `exit`, which ends the run with the program's own status, and
`printf`, which prints values from the machine. Together they turn a program
into a test: it prints its results, says when it is done, and the shell gets
both.

Enable it with `--magic-script-port PORT`. Use a port the Next does not decode:
an even port is the ULA's, and the Next decodes many odd ones too; `0xBEEF` is
free. The full 16-bit address is decoded, and the port cannot be the same as
`--magic-port`. Without the option the port is not decoded at all, so the program
runs the same on real hardware and with the option off.

## Sending a command

The program writes a command line to the port one byte at a time, with
`OUT (C),r`:

| Rule | |
|---|---|
| End of line | CR, LF or NUL (a C string's terminator works); an empty line is ignored |
| Command | `exit` or `printf`, in any case |
| Line | at most 255 bytes, printable ASCII or TAB |
| An invalid line | logged with the reason; the final exit status becomes 1 (an `exit 0` cannot hide it, a non-zero `exit N` is kept); the machine keeps running |

A line longer than 255 bytes is invalid; a longer output takes several
`printf` lines.

## exit

`exit` or `exit N`: N is a decimal number from 0 to 255 (default 0).

JNEXT ends the run at the end of the frame in which the line was completed,
with status N, whichever frontend it runs in (in the window, quietly, as when it
receives SIGTERM). The program keeps running until then, so park it after the
command with `di` and `halt`. If it writes several `exit` lines in one frame, the
first wins.

## printf

```
printf "FORMAT", EXPR, EXPR...
```

The format is C's `printf` format, in double quotes, and each conversion takes
the next argument, a [debugger script expression](../scripting/04-reading-the-machine.md).
The arguments are separated by commas. A comma inside brackets, as in
`phys[1, 2]`, does not separate arguments, and nothing but a comma may follow the
closing quote.

**What comes out** is only the bytes the format specifies: no log header, no
time stamp and no newline added, so write `\n` where you want one. The bytes go
to standard output, or to a file:

- `--magic-script-port-file FILE` writes them to FILE, which is truncated when
  JNEXT starts (and created even if nothing is ever printed). A hard reset does
  not truncate it again.
- `--magic-script-port-file-append` appends to FILE instead of truncating it.

Every `printf` is written and flushed at once, so a run cut short, by
`--delayed-automatic-exit` for example, has still left what the program printed.
The log, which goes to standard error, never carries the output.

### The format

The escapes are exactly these:

| Escape | Byte |
|---|---|
| `\n` | LF (0x0A) |
| `\t` | TAB (0x09) |
| `\\` | a backslash |
| `\"` | a double quote |
| `\xHH` | any byte, two hex digits in either case: `\x0D` is CR, `\x00` is a NUL byte |

Any other escape (`\r`, `\0`, `\q`...) is an error: write `\x0D` for CR.

A debugger script's [`log`](../scripting/05-actions.md#formatting-with-arguments)
takes the same format after a comma (`log "A=%02X", A`), and
[`log to`](../scripting/05-actions.md#log-targets) writes it to a file as this
port does, with no newline added. It has the escapes above except `\"`.

The conversions, on 32-bit values:

| Conversion | Prints |
|---|---|
| `%d` `%i` | a signed decimal number |
| `%u` | an unsigned decimal number |
| `%x` `%X` | hexadecimal, in lower or upper case: `%x` of -1 is `ffffffff` |
| `%o` | octal |
| `%c` | one byte, the low 8 bits of the value (`%c` of 0 is a NUL byte) |
| `%s` | a string read from memory: the argument is its address |
| `%%` | a percent sign (it takes no argument) |

Between the `%` and the letter, in this order, come C's optional parts:

| Part | Meaning |
|---|---|
| flags | `-` left-justify; `+` always a sign; a space, a space before a positive number; `0` pad with zeros; `#` the `0x`, `0X` or `0` prefix (`x X o` only) |
| width | a decimal number, 0 to 65535: the minimum field width |
| `.precision` | 0 to 65535: the minimum number of digits of an integer; the maximum number of bytes of `%s` (not allowed on `%c`) |

So `%04X` is a four-digit hex number, `%-8s|` pads a string on the right and
`%.3s` prints at most three bytes of it.

These are errors, and make the line invalid:

- floating point (`%f %e %g %a` and the capitals), `%p` and `%n`;
- length modifiers (`h l ll j z t L`): values are 32-bit, so write `%d`, not `%ld`;
- `*` for the width or the precision, and the `'` flag;
- flags that C leaves undefined for the conversion: `#` with `d i u c s`, `0`
  with `c s`, a precision with `c`;
- a lone `%` at the end of the format;
- an argument count that does not match the conversions.

### What `%s` reads

The argument is an address, 0 to 0xFFFF; any other value is an error. JNEXT reads
the bytes from the CPU's 64 KB view of memory as it is mapped at that moment, the
same view `mem[]` gives, until it finds a NUL (which it does not print), until
the precision is used up, or until it has read 64 KB: in that case it prints
those 65536 bytes and writes a warning to the log. The read wraps from 0xFFFF to
0x0000, as the Z80 does. Every byte is written as it is, including the bytes
above 0x7F (Spectrum graphics, UDGs) and control bytes: nothing is escaped.

### What an argument can name

An argument is an expression of the debugger script language, read once, now, and
only read: it never changes the machine.

| Works | What it needs |
|---|---|
| registers (`A F B C D E H L AF BC DE HL IX IY SP PC I R`, the shadow ones, `IFF1 IFF2 IM HALTED`), flags | nothing |
| `FRAME CYCLE TFRAME`, the raster counters, `MACHINE` | nothing |
| `mem[a] mem16[a] phys[page, offset] nextreg[r] mmu[slot] page[slot] stack[n]` | nothing |
| every operator, `true false`, the constants `CPU DMA COPPER` | nothing |
| `@symbol` | a symbol table: `--map FILE`, or a map loaded in the debugger (not in the browser build, which has no `--map`). An unknown name is an error |
| `cvar(path)` | `--source-map` with a z88dk `-debug` map (see below) |

Names are upper-case, as in a `.jds` script. [Reading the
machine](../scripting/04-reading-the-machine.md) describes them all.

These do not work, because there is no script and no event around the line:

| Not available | Why, and what to use |
|---|---|
| event names (`VALUE`, `PORT`, `ADDR`, ...) | there is no event. `A` is the byte an `OUT (C),A` writes |
| script variables, snapshot fields, `changed()`, `depth()` | there is no script |
| strings | an expression has no strings: a string is an address, for `%s` |
| actions (`set`, `log`, ...) | `printf` only reads |

**C variables, as measured with z88dk 2.4.** `cvar()` reads a variable by its C
name through the map's records, relative to the frame the CPU is in when the line
is completed. With a program built as `zcc +zxn -clib=new -debug -m --list
-subtype=nex -create-app` and loaded with `--load prog.nex` (which attaches its
map), the line written by a loop that calls `z80_outp()`, as in the examples
below, gave:

| Argument | Result |
|---|---|
| a global, `cvar(counter)` | works |
| a function static, `cvar(report::calls)` | works |
| a file static, `cvar(prog.c::hidden)` | works; the unqualified `cvar(hidden)` is `unknown name` |
| a local or a parameter of the calling function, `cvar(local)` | error `unknown name 'local'`: the CPU is in the library routine, not in the function |

A local or a parameter is read only when the `OUT` that ends the line is in the
function that owns it: with the sending loop written inline in that function
(`out (c),a` in an `__asm` block), `cvar(local)` and `cvar(arg)` gave their
values. Otherwise copy what you want to print into a global, and use `mem16[@_global]`
as the examples below do. Without a source map `cvar()` is an error. Any failure
makes the line invalid.

### When the arguments are read

The arguments are read when the `OUT` that writes the line's terminator
executes, with the machine as it is in the middle of that instruction. Contrast
`exit`, which takes effect at the end of the frame. For `OUT (C),A`:

- `PC` is the address of the `OUT` instruction itself;
- `A` is the terminator that is being written (10 for LF);
- every other register is as the instruction found it.

`FRAME` and `CYCLE` are the mid-frame values. A rewind that replays frames does
not print again: replayed writes are dropped.

### Errors and the exit status

A bad format, a bad expression, an argument count that does not match, an unknown
symbol, a `%s` address out of range and a write that fails all make the line
invalid. Nothing is printed for it, not even the part before the failing
argument; the log shows the reason (the line is an example, with the time stamp
and the `[emulator] [error]` prefix left out):

```
magic script port: printf argument 1 'cvar(local)': cvar(local): unknown name 'local': "printf "local=%d\n", cvar(local)" - the run will exit 1
```

The machine keeps running, and the final exit status is 1, unless a later
`exit N` with N other than 0 sets another one.

### The file flags

| Option | |
|---|---|
| `--magic-script-port-file FILE` | print to FILE instead of standard output; FILE is truncated when JNEXT starts |
| `--magic-script-port-file-append` | append to FILE instead of truncating it |

They are refused at startup, with exit status 1:

- `--magic-script-port-file` without `--magic-script-port`:
  `--magic-script-port-file requires --magic-script-port PORT.`
- `--magic-script-port-file-append` without `--magic-script-port-file`:
  `--magic-script-port-file-append requires --magic-script-port-file FILE.`
- a FILE that cannot be created, with a message that names it.

## A worked example in assembly

`prog.asm`, assembled with `z88dk-z80asm -b -m prog.asm`, sends two lines. The
first prints `BC`, `PC`, a string and the first byte of it; the second ends the run.
The assembler has no escapes in `defm`, so the quote and the backslash are
written as their codes, 34 and 92:

```
        org  $8000

start:  ld   bc,$BEEF           ; the script port
        ld   hl,lines
next:   ld   a,(hl)
        or   a
        jr   z,done
        out  (c),a              ; one byte at a time
        inc  hl
        jr   next
done:   di
        halt                    ; wait for JNEXT to end the run

lines:  defm "printf ", 34, "BC=%04X PC=%04X [%s] first=%d", 92, "n", 34
        defm ", BC, PC, @msg, mem[@msg]", 10
        defm "exit 0", 10
        defb 0

msg:    defm "hello"
        defb 0
```

```
jnext --headless --machine 48k --magic-script-port 0xBEEF --map prog.map --inject prog.bin --delayed-automatic-exit 10
```

prints, on standard output:

```
BC=BEEF PC=800A [hello] first=104
```

`@msg` is the address of the label, from the map; `mem[@msg]` is `h`, 104. `PC` is
0x800A, the address of the `out (c),a`.

## A worked example in C with z88dk

```c
#include <z80.h>
#include <intrinsic.h>

#define SCRIPT_PORT 0xBEEF

int  counter = 41;
char name[]  = "jnext";

static void script(const char *line)
{
    while (*line) z80_outp(SCRIPT_PORT, (unsigned char)*line++);
}

int main(void)
{
    counter++;
    script("printf \"counter=%d name=%s\\n\", mem16[@_counter], @_name\n");
    script("exit 0\n");
    intrinsic_di();
    for (;;) intrinsic_halt();
}
```

The C string literal escapes twice: `\"` is the quote that JNEXT's format needs,
and `\\n` is the backslash and `n` of its `\n`. The final `\n` is the line's LF.
The C names carry a leading underscore in the map, and `counter` is an `int`, so
`mem16[@_counter]` is its value, while `@_name` is the address of the array, which
is what `%s` takes:

```
zcc +zx -vn -SO3 -clib=sdcc_iy -startup=31 -pragma-define:CRT_ORG_CODE=32768 -pragma-define:REGISTER_SP=0xFF00 prog.c -o prog.bin -m
jnext --headless --machine 48k --magic-script-port 0xBEEF --map prog.map --inject prog_CODE.bin --delayed-automatic-exit 10
```

prints:

```
counter=42 name=jnext
```

To read the variable by its C name instead, build with `-debug` and load the
program (`--load prog.nex`): see
[What an argument can name](#what-an-argument-can-name) for what `cvar()` can reach.

## A test run for CI

A test program checks its results and prints one line for each, then says
whether it passed. This one (`test.c`, built like the C example) checks three
things, the third wrong on purpose:

```c
#include <z80.h>
#include <intrinsic.h>

#define SCRIPT_PORT 0xBEEF

const char *test_name;
int got, want, failures;

static void script(const char *line)
{
    while (*line) z80_outp(SCRIPT_PORT, (unsigned char)*line++);
}

static void check(const char *name, int g, int w)
{
    test_name = name;
    got = g;
    want = w;
    if (g == w) {
        script("printf \"PASS %s\\n\", mem16[@_test_name]\n");
    } else {
        ++failures;
        script("printf \"FAIL %s got=%d want=%d\\n\", mem16[@_test_name], mem16[@_got], mem16[@_want]\n");
    }
}

int main(void)
{
    check("add", 2 + 2, 4);
    check("shift", 1 << 3, 8);
    check("mul", 6 * 7, 41);          /* wrong on purpose */
    script(failures ? "exit 1\n" : "exit 0\n");
    intrinsic_di();
    for (;;) intrinsic_halt();
}
```

The shell step runs it, keeps the status, shows the results and passes the
status on:

```
jnext --headless --machine 48k --magic-script-port 0xBEEF --magic-script-port-file results.txt --map test.map --inject test_CODE.bin --delayed-automatic-exit 60
status=$?
cat results.txt
exit $status
```

`results.txt` then holds

```
PASS add
PASS shift
FAIL mul got=42 want=41
```

and the step exits 1. `--delayed-automatic-exit` is the safety bound: if the
program hangs and never sends `exit`, JNEXT stops after that many emulated
seconds ([Exit codes](../../07-automation-and-ci/03-exit-codes-and-the-capture-that-was-never-taken.md)).

## In the browser

Standard output is the page's browser console, which shows a line when it gets
its `\n`; a file lands in the page's in-memory file system.
