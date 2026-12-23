# 7.5 Beyond screenshots

Screenshots are the general-purpose check, but they are not the only one.

- **`--magic-port`** turns a chosen I/O port into a debug channel: your
  program writes to it, JNEXT prints to stderr. With `--magic-port-mode line`
  it buffers until a CR/LF, which makes it a `printf` your test can grep. JNEXT
  uses exactly this in `test/00regression/scripts/magic-port-func.sh`.
- **`--magic-script-port`** lets the program end the run itself with its own
  exit status (`exit 7` written to the port), and print its results with
  `printf`, to standard output or a file, so a test program can report its
  result to the shell ([The magic script
  port](../06-debugger/functions/22-the-magic-script-port.md)).
- **`--magic-breakpoint`** lets a program halt the emulator from inside itself
  (see chapter 6).
- **`--delayed-snapshot`** saves machine state rather than a picture, at a
  frame you choose — useful when what you want to assert is memory, not
  pixels.
- **`--delayed-pok-frames`** with **`--pok-trainers`** applies cheats from a
  `.pok` file at a frame you choose, so a run can be taken from "infinite
  lives" to a snapshot or a picture (see [5.11](../05-running-programs/11-pok-trainers.md)).
- **`--wav-record`** captures the mixed audio, including headless, so a sound
  change can be regression-tested too.
- **RZX** (`--rzx-record` / `--rzx-play`) replays a whole recorded session
  input-for-input.
- **`--esxdos-stub-root`** gives a directly loaded NEX a real host directory
  to read its data files from, so a test fixture does not have to be copied
  into the SD-card image first (see [5.8](../05-running-programs/08-host-files-for-a-loaded-program.md);
  note NextZXOS itself cannot see that directory).

The full option list is in [`jnext(1)`](https://github.com/jorgegv/jnext/blob/main/USAGE.md).
