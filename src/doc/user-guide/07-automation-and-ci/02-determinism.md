# 7.2 Determinism

A screenshot is only useful as a test if the same input always produces the
same image. Three things make that true.

**Count frames, not seconds.** `--delayed-screenshot-time` counts *emulated*
seconds, not the host's, so a slow CI runner and a fast desktop agree on it.
What it depends on is the refresh rate the program selects: a frame at 50 Hz
counts 1/50 s and one at 60 Hz counts 1/60 s, so the frame it lands on moves
if the program switches. `--delayed-screenshot-frames` names one exact frame.
The same applies to the exit bound: `--delayed-automatic-exit-frames`
overrides `--delayed-automatic-exit` when both are given. **Use the frame forms
for anything you intend to compare.**

**Fast boot never gets in the way.** The Next's fast boot (the first 15 seconds
of a plain start at full speed) is not armed when the command line schedules
work on the emulated timeline, loads a program or records, it has no effect
under `--headless`, and it never changes the emulated machine, only how fast
the host runs it.

**Instant boot and frame numbers.** With `--instant-boot` the machine starts from a recording
of the firmware boot, so the first frames (about 486 of them, the firmware's) never run:
`on frame N` rules and breakpoints below that point never fire, and a breakpoint in the firmware
does not stop. Frame numbers are not rebased: frame N after an instant boot is frame N of a
normal boot, so `on frame N` rules keep their meaning above the handover. The `--delayed-*`
options (screenshots, exit, key presses, and their seconds forms) count from the launch, not from
the machine's frame 0, so after an instant boot they land about 486 machine frames later than
after a normal one: subtract the frame the log reports (`instant boot: restored ... (machine frame
N)`). Do not use it
where the firmware's own start-up is under test.

**Pin the clock.** Anything that draws the date or time — the NextZXOS menu,
most obviously — changes between runs. `--rtc` freezes it:

```console
$ jnext --headless --rtc "2026-01-01 00:00:00" ...
```

**Inject keys by frame.** `--delayed-keypress-frames N KEY` presses a key
after exactly *N* emulated frames, and repeats:

```console
$ jnext --headless --load myprog.nex \
      --delayed-keypress-frames 100 space \
      --delayed-keypress-frames 160 enter \
      --delayed-screenshot level2.png --delayed-screenshot-frames 250 \
      --delayed-automatic-exit-frames 300
```

*KEY* is case-insensitive: a single character, or `ENTER`, `RETURN`, `SPACE`,
`UP`, `DOWN`, `LEFT`, `RIGHT`, or a `sym+`/`caps+` compound (`sym+m` is `.`).
Keys are held briefly and released, so leave a gap of at least ~15 frames
between presses.

`--delayed-screenshot-layers` narrows a capture to `ula`, `layer2`, `sprites`
or `tiles`, which makes a failure say *which* layer changed rather than just
"the frame changed". Excluding `ula` also removes the border — the ULA is what
draws it.
