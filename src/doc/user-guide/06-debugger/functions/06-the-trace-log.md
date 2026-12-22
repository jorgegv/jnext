# The trace log

The trace log records the machine state *before* every instruction executed: the
master cycle count, `PC`, the instruction's raw bytes and its decoded form, all
main and alternate registers, `IX`, `IY`, `SP`,
the word on top of the stack, `I`, `R`, the interrupt mode and both interrupt
flip-flops, the memory page mapped in each of the eight slots and which of them
held ROM, the memory the instruction was fetched from and the decoded flags. It is a ring buffer of 10 000
entries, so it always holds the last 10 000 instructions.

A HALT is recorded once when it runs and once more for the latest moment the CPU
spent halted in it (or the interrupt that ended it). The repeats in between are
not recorded, so a program waiting for the next frame cannot push its own
instructions out of the trace. The cycle count between the two lines is how long
it waited.

To capture a routine, stop at its end (a breakpoint on its last instruction or
on its return address). Breaking by hand later keeps only the newest 10 000
instructions, which by then are the program's idle loop.

- **F2**, the toolbar `F2: Trace` button (its indicator turns green), or
  **Debug ▸ Trace ▸ Enable Trace** switches it on.
- **Debug ▸ Trace ▸ Clear Trace** empties it.
- **F3**, the `F3: Export Trace` button, or **Debug ▸ Trace ▸ Export Trace…**
  writes it to a text file, one instruction per line (lines end in LF: on
  Windows 8.1 and older, open it in WordPad or a programmer's editor, since
  Notepad there shows one long line). `ROM=` is a hex mask of
  the slots that held ROM: bit 0 is slot 0, so `ROM=03` means slots 0 and 1.
  `FETCH=` names the memory the instruction itself was fetched from, which a
  slot's page number cannot say when an overlay answers; it is one of the tags
  in the table below.
- `--trace` on the command line starts with it enabled.

A line of the exported file reads, left to right: the cycle count, the address,
the instruction's bytes, the instruction as the Disassembly panel spells it (without labels), the
registers, `(SP)=` (the word on top of the stack), `I=`, `R=`, `IM`, `IFF1=`,
`IFF2=`, `MMU=` (the eight slot pages), `ROM=`, `FETCH=` and the flags in
brackets:

```
002284384712  $0CB5  76           HALT              AF=03A2 BC=0AA4 ...  FETCH=ROM0  [S-5---N-]
```

The instruction is decoded from the bytes the entry recorded, so it shows what
ran even if the program has since overwritten that memory. An instruction longer
than four bytes (only a chain of redundant `DD`/`FD` prefixes) shows its first
four bytes and `?` as its instruction.

**F2** and **F3** are the defaults and can be rebound — see
[Changing the keys](09-changing-the-keys.md).

| `FETCH=` tag | Memory |
|---|---|
| `P0E` | RAM page 0x0E (two hex digits, 00 to DF) |
| `ROM0` to `ROM3` | ROM image 0 to 3 |
| `BOOT` | boot ROM |
| `MFROM` / `MFRAM` | Multiface ROM / RAM |
| `DIVROM` | DivMMC ROM |
| `DIVRAM3` | DivMMC RAM bank 0 to 15 (decimal) |
| `ALTROM0` / `ALTROM1` | alternate ROM: 0 = 128K, 1 = 48K |
| `L2P12` | Layer 2 read mapping, Layer 2 page 0x12 |
| `CFG17` | config mode, NR 0x04 bank 0x17 |
| `FLOAT` | floating bus (no memory answers) |

The spelling of a tag is stable: capital letters and digits only, never changed
between versions.

An interrupt or NMI fetches no instruction; its line shows the bytes and
instruction it delayed, and names the memory that instruction will come from.

The trace is what makes "how did we get *here*?" answerable after a breakpoint
fires. It is also a prerequisite for stepping backwards.
