# NextPi on the Raspberry Pi UART — Design

**Status:** implemented on branch `pi-uart` (PR #310).
**Last updated:** 2026-10-07.
**Audience:** jnext maintainers, and users who run NextPi software against jnext.

> **Authority.** Hardware behaviour is cited from the ZX Spectrum Next FPGA VHDL
> (`cores/zxnext/src/zxnext.vhd`) through the citations jnext already carries for the
> registers involved (NR 0xA0 in `emulator.h`, the UART muxes in `uart.h`). Guest
> behaviour is cited from the software that consumes the link: NextPi's `.pisend`
> 2.63 dot command, as shipped in `/DOT` on the official SD card image, read by
> disassembly. Where something is inferred rather than cited, it says so.

---

## 1. Use case

A real ZX Spectrum Next can carry a Raspberry Pi on its GPIO header, running
**NextPi** (a DietPi-based distribution). The Next talks to it over **UART 1** — a
plain 115200-baud serial console on which NextPi's *Supervisor* answers with a
`SUP>` prompt — and NextZXOS ships the tools that use it: `.pisend` (send a
command, upload a file), `.piget`/`.piput`, the NextPi UI, and programs that
offload audio (`nextpi-play_speech`, `nextpi-play_midiLQ`, SID/MOD players, TZX
streaming) to the Pi.

None of that can be developed or tried on jnext today. UART 1 with nothing
attached loops its transmitter back into its own receiver, so `.pisend -q`
"discovers" a Pi that is the guest talking to itself, and every command is lost.

The Pi side **can** run on a desktop: NextPi releases are SD-card images for a Pi
Zero, and QEMU's `raspi0` machine boots them, with the Pi's UART (`ttyAMA0`, the
Supervisor's console) as a QEMU chardev.

This feature puts the two together. jnext does **not** emulate the Pi. With
`--nextpi` it downloads NextPi on first use, starts QEMU on it, and connects
the Pi's console to UART 1 — the same way it uses ffmpeg when that is installed:
an external tool jnext drives, not code it contains.

```
 Z80 guest ── UART 1 ── NR 0xA0 GPIO mux ── PiUartDevice ── FIFO pair ── QEMU pipe chardev ── raspi0 ── NextPi
                                                     (jnext provisions NextPi, creates the FIFOs, spawns QEMU)
```

## 2. Functionality

### 2.1 One enabler, defaults for the rest

| Command line | Effect |
|------|--------|
| `--nextpi` | Start NextPi for this run. |
| `--no-nextpi` | Do not start it this run, whatever the saved preference says. |
| `--nextpi-dir DIR`, `--nextpi-release NAME`, `--nextpi-qemu PROGRAM`, `--nextpi-audio SPEC`, `--nextpi-qemu-args "ARGS"` | Optional (GH #407): set that setting for this run, over the saved one; given in any session, headless included. An empty value means the default. |

Everything else has a default, and lives in the `[nextpi]` section of
`~/.jnext/jnext.conf`, edited under **Settings > Preferences > NextPi** (each key
below also has its optional flag above):

| Key | Control | Default |
|-----|---------|---------|
| `enabled` | "Start NextPi (under QEMU) with jnext" tick | `false` |
| `dir` | NextPi directory | `~/.jnext/nextpi` (`$JNEXT_CONFIG_DIR/nextpi`) |
| `release` | NextPi release (editable: a release name, or `latest`) | `1_93D` |
| `qemu_binary` | QEMU | `qemu-system-arm` on `PATH`; `qemu-img` beside it |
| `qemu_args` | Extra QEMU arguments (a text box) | none; split on spaces, `'...'`/`"..."` literal, appended after jnext's own (§2.3) |
| `audio` | Pi audio (editable: empty, a QEMU `-audiodev` driver, `none`, `wav:FILE`) | the Next's mixer (§3.7, on every OS); `host` is the host output; a driver plays it straight to the host |

An empty value means the default, so a config file never pins a home directory.
`--nextpi`/`--no-nextpi` override `enabled` the way `--esp`/`--no-esp` override
`[esp] enabled`, and as for the ESP the saved preference is read only by a GUI
session. Changes made in Preferences take effect at the next launch: QEMU and the
download happen before the main window exists, and the Pi deliberately outlives
cold boots (§3.5), so there is nothing to toggle live. Apply logs that, as it
does for the ESP.

### 2.2 First use

The first start that needs the Pi finds no NextPi and offers to download it — the
SD card image's flow: a Yes/No question, a progress bar for the ~6 GB download,
then a busy indicator while the archive's MD5 is checked and the ~15 GB image
unpacked (a terminal session gets the same steps as prompts and a percentage).
Every later start finds the directory ready, touches no network and starts QEMU
at once. NextPi then takes about a minute to reach `SUP>`, after which:

```
.pisend -q
.pisend -c nextpi-play_speech "Hello from the Spectrum Next"
```

### 2.3 Choices made, and the alternatives

- **The enabler alone starts NextPi with defaults; every setting of the
  Preferences tab also has an optional CLI flag** (owner, 2026-10-29): `--nextpi`
  is the minimal switch, and `--nextpi-dir`, `--nextpi-release`, `--nextpi-qemu`,
  `--nextpi-audio` and `--nextpi-qemu-args` each set one setting for that run.
  (An earlier line here read "no CLI for the settings, only the enabler"; it
  misread the owner's review of PR #310.)
- **Extra QEMU arguments: a Preferences box, `[nextpi] qemu_args` and `--nextpi-qemu-args`**
  (GH #407). Split by `PiQemu::split_extra_args`: whitespace, `'...'` and
  `"..."` literal, adjacent pieces joined, backslash ordinary (a pasted Windows
  path is not changed), no expansion, no shell. Rejected: POSIX backslash escapes
  (they would turn `C:\Users\x` into `C:Usersx`), `QProcess::splitCommand`
  (Qt-only, no single quotes, accepts an unterminated quote), `wordexp` (expands).
  The arguments go AFTER jnext's own, so a user `-serial` is the Pi's second UART
  and the console stays on the first (verified with QEMU 10.2.2); overrides are
  neither policed nor promised. An unterminated quote refuses the start before
  the QEMU lookup and any download, through the usual start outcome.
- **A pinned release, with `latest` as an opt-in.** The default `1_93D` changes
  only when jnext does, so what a user runs is reproducible; `latest` follows
  the mirror's newest release, checked at each start, falling back to the
  installed one when the mirror cannot be reached.
- **jnext downloads and prepares NextPi itself**, rather than relying on a
  separately prepared directory: the extraction needs no external tool (zlib for
  the `.tar.gz`, jnext's own FAT32 reader for the boot partition, OpenSSL's MD5 —
  all already linked), so the only external requirement is QEMU itself.
- **The archive is deleted once unpacked** (6 GB saved); the image is kept (15 GB)
  because QEMU boots from it, through a copy-on-write overlay.
- **A Pi asked for with `--nextpi` that cannot start is an error; one enabled in
  Preferences is not.** The second is reported in a dialog and jnext starts
  without it, so a broken QEMU install cannot lock a user out of jnext.
  Declining the first-use download is neither: it is the user's choice, and
  jnext starts without the Pi either way. The policy is one pure function,
  `nextpi::start_outcome`, which `main()` applies.
- **Not in this PR:** a live start/stop from the running GUI, a progress bar for
  the unpack (it is a busy indicator; the download has the bar). The earlier manual-wiring flags (`--pi-uart-fifo`,
  `--pi-uart-pty`) were dropped in review.

## 3. Design

### 3.1 A `UartDevice` on UART 1

`UartDevice` (`peripheral/uart_device.h`) already names the Pi as UART 1's module,
and the ESP-01 already occupies UART 0 through the same seam. Attaching there gives
the link, without new UART code:

- guest → Pi at byte boundaries, after the guest's own baud has timed the byte
  (`UartDevice::receive`);
- Pi → guest paced into the 512-byte RX FIFO at UART 1's **current** programmed
  baud (`UartDevice::tick`, gated per instruction by `tick_wanted()`), so a burst
  from the Pi cannot overrun the FIFO;
- no loopback while attached;
- the joystick-connector mux's isolation of UART 1 (NR 0x0B, `zxnext.vhd:3340-3341`
  for RX, `:3526-3531` for TX), which `Uart::attach_device` and
  `UartChannel::deliver_tx_byte` already apply to any attached device.

### 3.2 The host half is reused, not copied

The joystick cable (`peripheral/joy_uart_link.*`, GH #252) already solved the host
side: non-blocking FIFO/pty endpoints that survive a peer coming and going, bounded
queues with backpressure, pacing off the receiving channel's baud, peer-loss
discard, a one-shot fault report, and an *inert* replay gate. `PiUartDevice` owns a
`JoyUartLink` and forwards to it; its `connector` is meaningless here and fixed at
0. The only addition to the link is `rx_pending()`, which the device mirrors into
its tick gate so an idle link costs the per-instruction path one `bool` load.

The joystick cable is *not* a `UartDevice` because it has no channel of its own
(its header explains why). The Pi has exactly one, so it is.

### 3.3 The NR 0xA0 GPIO gate

On the board, the Pi's UART pins (GPIO 14 and 15) reach UART 1 only through the
NR 0xA0 "Pi peripheral enable" mux (`zxnext.vhd:2278-2281`, reset `0x00` at
`:5080`). jnext already stores the register and names bit 5 `pi_uart_rxtx` and bit
4 `pi_uart_en`: one connects UART 1 to GPIO 14/15, the other chooses which way
round RX and TX are wired — for a Pi, or crossed for a Pi HAT.

The link is **connected only while both bits are set** (`(nr_a0 & 0x30) == 0x30`):

- with the UART not on the GPIO pins, neither side hears the other;
- with it on the pins but wired the other way round, the Next's TX drives the Pi's
  own TX pin and its RX listens to the Pi's RX pin, so again neither side hears
  the other.

*Inferred, and why it is safe:* which of bits 5 and 4 is the enable and which the
orientation does not change the gate — it requires both under either reading.
That `11` is the *Pi* orientation is cited from the consumer: `.pisend` 2.63 writes
`NEXTREG 0xA0,0x30` immediately before every exchange with the Pi (routine at
`$264F`, alongside its NR 0xA2 I2S set-up), and it works on real hardware.

When the gate is closed, Pi bytes are clocked out at UART 1's baud and dropped
(`JoyUartLink::dropped`), and guest bytes are dropped before the link
(`PiUartDevice::tx_disconnected`) — counted, not queued, because on hardware they
are gone. The first such loss is logged once at info level, because the common
case is benign (NextPi's boot log arriving before any program has set NR 0xA0),
and the uncommon one — a program that never sets it — is otherwise a silent no-op.

**Line settings.** The Pi's end of the cable is QEMU's PL011, and it keeps the
speed and format NextPi's software sets (GH #649). jnext reads IBRD, FBRD and
LCR_H (`xp /3wx 0x20201024` over QMP, §3.5, `core/pi_monitor.*`) once per frame;
`PiLine` is `64 * IBRD + FBRD` and LCR_H, the baud is 4 * 48 MHz / divisor. Until
the first reading, and with no monitor, the Pi is at `PiUartDevice::kBootLine`
(the 115200 8N1 of the kernel line of `core/pi_qemu.cpp`; NextPi's own
`/boot/cmdline.txt` is ignored by QEMU's `-kernel`). The Next's end is UART 1 as
programmed, with the system clock of NR 0x11's timing (`clk28_hz`).
`PiUartDevice::carries` is the wire between the two: the stop-bit sample must
fall inside the sender's stop bit. Pi to guest, `uart_rx.vhd` re-centres on the
sender's first edge of each period (line 188), so bytes 0x00 and 0xFF bound the
window, and the framing (data bits, parity and sense, Next stop bits no more than
the Pi's) must agree; guest to Pi the PL011 counts from the start edge, sampling
its own stop bit, and only the data bits must agree. A byte that would arrive
garbled is dropped and counted in both directions (`tx_line_mismatch`,
`rx_line_mismatch`), logged once; a Pi with no speed (IBRD 0) carries nothing.
Pi bytes leave at the Pi's own rate (`pi_byte_ticks`), not UART 1's.
**Order.** The pipe is drained first and the registers read after, every live
frame; a drained batch is judged against the readings before and after it and
passes when either carries it. One reading per batch cannot order a switch
against bytes of the same frame interval: a debugger pause between the Pi's
reply and its switch would drop the reply. The one divergence: in the frame in
which the Pi changes speed, a byte that crosses at either speed is let through.

### 3.4 Lifetime, resets and replay

- **Owned by `Emulator`**, declared after `uart_`, so it dies first and the RX sink
  capturing `&uart_` cannot outlive the UART. A cold boot (placement-new at the same
  address) rebuilds it from the config, re-opening the endpoint — exactly the
  joystick cable's posture.
- **A soft reset does not rebuild it**: the Pi on the far end never sees a
  Next-side reset. NR 0xA0 does reset to 0x00, so the guest must route UART 1 to
  the Pi again, as on hardware.
- **Replay:** the device is held inert while a rewind re-executes frames or an RZX
  is played back — a re-sent byte would reach the Pi twice, and a re-read one
  would be stolen from the resumed timeline. Nothing is serialised.
- **The RZX recording machine** does not open the link (cleared in the recording
  boot config alongside the joystick cable's endpoints).

### 3.5 Launching NextPi under QEMU (`core/pi_qemu.*`)

`PiQemu` starts `qemu-system-arm -M raspi0` with the directory's kernel, device
tree and overlay, the kernel command line nextpi-sandbox established (the Pi USB
driver's FIQ path off, because it hangs USB enumeration under QEMU; QEMU's USB
sound card made ALSA's default, which is what NextPi's players open), and the
Pi's console UART on a QEMU **`pipe` chardev**. That chardev is a pair of FIFOs,
`<base>.in` (QEMU reads) and `<base>.out` (QEMU writes), which jnext creates in a
private temporary directory and the Emulator opens as the link's far end
(`JoyUartEndpoint::open_fifo_paths`). No pty, TCP port or `socat`.

**QMP.** QEMU also serves QMP (`-qmp pipe:<base>.qmp` on POSIX: a second FIFO pair
`<base>.qmp.in/.out` in the same private directory; `-qmp stdio` on Windows, where
stdout is a pipe jnext reads and must drain every frame, since QEMU's stdio chardev
writes synchronously). `PiMonitor` reads the Pi's PL011 through it, bounded (10 ms
per reply, one request outstanding) and treating the stream as untrusted. The HMP
monitor is off. QMP is never put on a TCP port: any local user could drive it, and
it can write host files. `-mon chardev=...` is deprecated in QEMU 11; `-qmp` is not.

- **Owned by `main()`, not by `Emulator`.** A hard reset rebuilds the Emulator;
  the Pi must not reboot with it (NextPi takes a minute to boot, and a real Pi
  does not see a Next reset). The rebuilt Emulator re-opens the same FIFO paths,
  and QEMU, which holds both ends read-write, never sees an end-of-file.
- **Started before the machine boots**, after every quick argument check (so a
  typo never triggers a download), and before `Emulator::init()` opens the FIFOs.
  QEMU exiting within 300 ms is reported as a start failure.
- **The overlay** (`overlay.qcow2`, 16 GB copy-on-write via `qemu-img`) exists
  because QEMU's raspi SD card must be a power-of-two size and NextPi's image is
  not; it also keeps the image read-only.
- **Never orphaned — the watchdog.** QEMU runs under a small `/bin/sh` script
  whose fd 3 is the read end of a pipe only jnext holds the write end of (both
  ends close-on-exec in jnext, so no other child can keep it open — set
  atomically by `pipe2(O_CLOEXEC)` where it exists, Linux and FreeBSD). When jnext
  goes away however it goes — SIGKILL included, when no destructor runs — the
  kernel closes the write end, the script's `read` returns, and QEMU gets
  SIGTERM. Without it a killed jnext left QEMU running and holding the
  overlay's lock, so the next start failed.
- **Stopped when jnext exits:** `stop()` closes that pipe (the same SIGTERM
  path), waits up to three seconds, then SIGKILLs the process group QEMU and its
  watchdog run in, and removes the FIFO directory. A reaper thread logs a QEMU
  that exits on its own; the watchdog exits with QEMU's status, so it still sees
  that.
- **A failed start cleans up:** an overlay that start created is removed (one
  that was already there holds NextPi's saved state and is kept); `qemu.log`
  is kept, because the error points at it. No usable temporary directory for
  the FIFOs (`$TMPDIR` naming none) is such a failure, with an error that says
  so.
- **Child environment:** inherited, because QEMU's audio back-ends need the
  session's variables, with `LANG=C` and `LC_ALL=C` set in the child only, per
  the project rule: any `LANG` or `LC_ALL` jnext has is dropped first, so each
  appears exactly once (`PiQemu::child_environment`). Nothing parses QEMU's output: stdout and stderr go to
  `qemu.log`, and only exit statuses are consulted.
- **Child descriptors:** none of jnext's (the SD image, the FIFOs, sockets) —
  only stdin, stdout, stderr and the watchdog pipe. `POSIX_SPAWN_CLOEXEC_DEFAULT`
  on macOS, `posix_spawn_file_actions_addclosefrom_np` on glibc 2.34+, and
  elsewhere every other OPEN descriptor — listed from `/proc/self/fd` or
  `/dev/fd`, not every number up to a possibly huge `ulimit -n` — is marked
  close-on-exec before the spawn (`PiQemu::mark_close_on_exec_except`). The
  list leaves out the directory's own descriptor, closed by the time the list
  is acted on (`PiQemu::open_descriptors`). Only
  if neither list can be read does it walk the numbers, up to the descriptor
  limit capped at 65536 (and to 65536 when `sysconf` reports no limit, -1).

### 3.6 Provisioning NextPi (`core/nextpi_provisioner.*`)

`nextpi::provision` mirrors `sdcard::provision_sd_card` and uses its seams
(`DownloadFn`, `ConfirmFn`, `ProgressFn`, `BusyFn`), so `main()` wires the same
GUI dialogs (`SdcardGuiProvisioner`, now with configurable wording) or terminal
prompts to both.

- **Ready check:** the image, both boot files and a `release` marker. Matching
  the wanted release → done, no network.
- **Release names are validated** before they reach a file name or a URL:
  1-64 letters, digits, `.`, `_` and `-`, not starting with `.` or `-` — or
  `latest`. Names read from the mirror's listing go through the same check.
- **`latest`:** the mirror's index page is fetched and its `NextPi-<name>.tar.gz`
  links compared with `sort -V` ordering (`1_100` after `1_93D`).
- **Download:** the `.md5` first (tiny, and a release name the mirror lacks fails
  here, not after 6 GB), then the archive with progress. An archive left by an
  interrupted run is reused if its MD5 matches. A free-space check (~22 GB)
  precedes it.
- **Unpack:** the image is streamed out of the `.tar.gz` (zlib) by a small tar
  reader that handles what NextPi's GNU-format archive uses: the image is
  15 082 717 184 bytes, past the octal field's 8 GB, so its size is in GNU
  base-256 form; pax `path`/`size` records, GNU `L` long names and POSIX ustar
  `prefix` fields are handled too. A corrupt or hostile archive is an error, not
  an exception: name/pax records are capped at 1 MB and entries at 1 TB before
  anything is allocated or rounded, and a pax record's length is checked against
  what is left of its header (so `2^64-1` cannot wrap and reach the next one).
  `kernel.img` and `bcm2708-rpi-zero.dtb` are copied out of the image's first
  FAT32 partition with the lenient `fat32_read_tree` (the boot partition is
  under the FAT32 cluster minimum, which that reader tolerates). On the real
  1_93D release they come out byte-identical to `mtools`' extraction.
- **Install:** unpacked into `*.part` names first, so a failure while
  downloading or unpacking leaves any previous release untouched and usable.
  The swap itself cannot be atomic (a directory of files cannot be replaced in
  one step) but it is crash-safe: the `release` marker is removed first and
  written last (to a temporary name, renamed over), so an interrupted install is
  re-done at the next start rather than mistaken for a complete one. A release
  change discards the old `overlay.qcow2`, which only makes sense over the image
  it was made on. The archive and its `.md5` are deleted.
- **Declining** with nothing installed → no Pi; with an older release installed
  → that one is used, with a warning.
- **Test seam:** `$JNEXT_NEXTPI_MIRROR` replaces the mirror URL (as
  `$JNEXT_SDCARD_DISTRO_URL` does for the SD image); `file://` URLs work, which
  is how the real release was provisioned offline during development.

### 3.7 The Pi's sound into the Next's mixer (`audio/pi_audio.*`)

Added after #310, by agreement with the owner, in its own PR. On a real Next the
Pi's audio enters the FPGA over I2S and is summed into the mixer, gated by NR
0xA2 (`zxnext.vhd:2283-2290`, `:2358-2359`). jnext already modelled that side —
`I2s` and the mixer's 10-bit term (MX-06/07) — with nothing feeding it, which
is why MX-30 had been retired ("no Raspberry Pi to be the producer"). NextPi
under QEMU is one, so:

- **QEMU writes the Pi's sound to a FIFO.** With the default audio setting (on
  every OS; on Windows the "FIFO" is a named pipe, see below), `PiQemu` passes `-audiodev wav,...,path=<base>.audio,out.frequency=44100,
  out.channels=2,out.format=s16`: a 44-byte WAV header, then 16-bit stereo PCM
  at the mixer's own rate. Measured against real NextPi 1_93D: nothing is
  written while the Pi is silent, and while it plays the stream arrives in
  bursts averaging 44 100 frames/s.
- **`PiAudio` reads it** on a thread of its own into a lock-free single-producer
  single-consumer ring, so QEMU never blocks on a full pipe — not even while
  jnext is paused. The reader is opened before QEMU starts, because QEMU's open
  of its end blocks until a reader exists. It skips each writer's 44-byte WAV
  header and reassembles frames split across reads. A header is found two ways:
  after the EOF a departing writer leaves, and in-stream, at a frame boundary,
  by `RIFF`...`WAVE`, for a writer that follows the last with no read in
  between (bytes that may still be a header wait for the next read). It polls
  for 100 ms at a time with a writer connected and 20 ms without one; the short
  timeout bounds a reconnect's delay. Linux's `poll()` reports a gone writer
  at once (POLLHUP), so there a read that finds no writer is followed by a
  20 ms pause, or the thread would spin a core; macOS's never reports it
  (XNU's FIFO read filter fires only when data is queued), so there the
  timeout already paced the loop and the pause is taken only after a `poll()`
  that returned at once. A pause after a timeout was a second wait on the one
  timer macOS may stretch by tens of ms (GH #354).
  The stream parser (`consume` / `writer_gone`) is shared by both transports.
- **Windows: a named pipe jnext serves** (`audio/pi_audio_win.cpp`). QEMU 10.2 has
  no audio back-end that writes to a socket; its stream-out back-ends are `wav`
  (which `fopen`s a path, `audio/wavaudio.c:116`) and the host drivers. So the
  path is `\\.\pipe\jnext-pi-<pid>-<n>.audio`, `<n>` a per-process counter, and
  `PiAudio` is the pipe's SERVER: `CreateNamedPipe` duplex, byte mode, one
  instance, 64 KiB, overlapped, the configuration Wireshark's extcap code
  creates for a client that opens it with `fopen("wb")`. The pipe is created
  BEFORE QEMU is spawned (`fopen` of a missing pipe fails with ENOENT) and closed
  after QEMU is gone. The reader never polls: it waits on the I/O event and a
  stop event, so it wakes at once for data, a departing writer and `close()` (a
  pending `ConnectNamedPipe`/`ReadFile` is cancelled with `CancelIoEx`), and with
  no writer it sleeps (so the POSIX no-writer pause of GH #354, which exists only
  because Linux's `poll()` reports a gone writer at once, has no counterpart here:
  nothing returns early to be paced, and `no_writer_pauses()` stays 0). After a writer leaves, the pipe is disconnected and
  listens again. QEMU opens the wav file once per run (the usb-audio voice is
  opened at realize, `hw/usb/dev-audio.c:960`, and `wav_init_out` runs once,
  `audio/audio_template.h:520-545`), so the re-listen is a robustness path. The
  pipe is local only (`PIPE_REJECT_REMOTE_CLIENTS`; no row can pin the flag under
  wine, which accepts it either way) and carries the default security descriptor
  of the creating user: full control for the creator owner, Administrators and
  SYSTEM, read for Everyone, so QEMU (the same user) can connect and so can other
  local processes with those rights. Verified
  under wine with another process's `fopen`; **not verified on real Windows**:
  QEMU for Windows calls the narrow `fopen` of its own CRT, Wireshark the wide
  one (see §5).
- **The emulator latches one frame per mixer output sample**
  (`Emulator::feed_pi_audio`, from `advance_audio` at each sample boundary),
  converted to the hardware's 10-bit offset binary (`PiAudio::to_i2s`, 0 → 0x200
  per `i2s.vhd:177-180`). From there the existing model applies unchanged: NR 0xA2
  enables, mutes and routes it, it is summed with the beeper, AY and DAC, and
  `--record` / `--wav-record` capture it.
- **Clock drift.** QEMU runs on the host's clock, the mixer on the emulated
  one. The consumer prebuffers 50 ms before playing, plays silence (0x200) on an
  underrun and prebuffers again, and trims a backlog beyond 300 ms back to
  100 ms by dropping the oldest frames, so latency stays near 100 ms. A pause
  longer than the ring (about 3 s) overflows it; the producer then drops new
  frames and flags it, and the consumer's next pop flushes the stale ring and
  prebuffers fresh audio, rather than replaying a moment from inside the pause.
- **Tape mode.** While NR 0xA2 sends the Pi's audio to EAR (`I2s::ear_routed`:
  I2S enabled and bit 0 set), `feed_pi_audio` puts `PiAudio` in tape mode. A
  tape loader times every edge, and QEMU delivers in bursts of about 50 ms, so
  the 50 ms cushion ran dry on long loads and the refill's gap broke them. Tape
  mode prebuffers 250 ms and holds the level there: while it is more than 75 ms
  off (1.5 bursts, so the bursts' own swing is left alone), one frame (22.7 us)
  is skipped or repeated every 500th pop (0.2%), which no loader notices; only a
  backlog past 1 s is trimmed. Leaving tape mode trims back to 100 ms once. An
  underrun in tape mode is logged as a warning: harmless once a tape has ended,
  as every stream ends that way, but a load in progress will likely fail.
- **Replay.** RZX playback does not consume the stream (the Pi's output belongs
  to the live session) and holds the input silent; a rewind's replay never
  advances audio at all. What the GUEST can read of the sample, NR 0x2C/0x2E
  (`zxnext.vhd:6006-6015`), is gated the same way: during a rewind replay or an
  RZX playback it reads the rest value 0x200, because neither can reproduce a
  host-timed sample (`Emulator::guest_pi_audio`). An RZX recording is not
  gated: the recorder stores every `IN` value (`port_dispatch.cpp`), `IN 0x253B`
  included, so the guest reads the live sample and the playback reproduces it.
  A restored snapshot puts the latch back at 0x200 when a Pi is attached. A live
  run still reads the live sample, so a guest that polls it diverges from its
  own rewind: the same limit the UART link has, and unavoidable for input from
  outside the machine.
- **The rest value.** `I2s` resets to 0x200, offset-binary silence, on every
  machine with or without a Pi: the receiver resets its words to 0
  (`i2s_receive.vhd:129-130`) and `i2s.vhd:177-180` inverts the sign bit.
- The other settings keep sending the Pi's sound to the host or a file
  directly, bypassing the mixer: `host` (the platform's default output, `pa`
  on Linux, `coreaudio` with its buffer tuning on macOS and `dsound` on
  Windows), a QEMU driver
  name (`coreaudio`, `pa`, ..., `none`) or `wav:FILE`.

- **NR 0xA2 bit 0: the Pi's audio as the EAR input.** This is how a Next loads
  a tape NextPi plays over I2S (its TZX streaming): the program sets bit 0 and
  the ROM loader, or any loader polling port 0xFE bit 6, sees the Pi's audio as
  the tape signal. Bit 0 takes the Pi out of the mix (`zxnext.vhd:2358-2359`,
  already modelled) and drives `pi_fe_ear` (`I2s::fe_ear`,
  `zxnext.vhd:2361-2373`): a comparator with hysteresis on the raw samples,
  t = L(9:8) OR R(9:8), rising at 11, falling at 00, holding in between,
  forced to 0 unless I2S is enabled and bit 0 is set. It reaches port 0xFE bit
  6 through the board's `ear_relax` (`zxnext_top_issue2.vhd:663-677`): XORed
  with the EAR jack (a playing tape), and with no tape, a level held for 64
  ticks of the 512-cycle membrane enable (32768 master cycles, ~1.17 ms)
  relaxes to the issue-2 MIC level (`Emulator::audio_ear_in`, which the MIC
  output shares). With a tape playing, the tape's own level is passed through
  as before. Under a rewind replay or an RZX playback the Pi term is held off,
  like NR 0x2C/0x2E; the comparator is not in the snapshot and restarts from 0
  on a restore, where the input is put back at rest. `--silent` skips the mixer
  but still latches the Pi's samples, so EAR input keeps working.
  The MIC jack carries the same level (`tape_out_level`, `beep_mic_final`,
  `zxnext.vhd:6503`), so a tape save records every comparator edge: the recorder
  is sampled where `pi_fe_ear` changes (`with_pi_ear_tracking`), the only place
  that sees it move. The relaxation of that level, 1.17 ms after the last edge,
  is recorded late (§5).

End to end with real QEMU, a headless run typed `nextpi-play_speech` into the
UART with NR 0xA0 = 0x30 and NR 0xA2 = 0xC0: the `--wav-record` file is silent
until the command and carries the speech after it.

### 3.8 Platforms

Linux, macOS and Windows (GH #316). POSIX uses a FIFO pair on QEMU's `pipe`
chardev. Windows uses a loopback TCP socket: QEMU's Windows `pipe` chardev is a
named-pipe server that blocks QEMU's startup until a client connects, takes one
client and never listens again (`char-pipe.c`), so a hard reset would lose the Pi;
its `socket` chardev (`host=127.0.0.1,port=N,server=on,wait=off`) listens at once
and re-listens after a disconnect (`char-socket.c`). jnext picks the port, QEMU
listens, and the Emulator is the TCP client (`JoyUartEndpoint::open_tcp_client`).
The launch is `core/pi_qemu_win.cpp`: `CreateProcessW` with an explicit handle
list, a job object with kill-on-close (never orphaned), `LANG=C`/`LC_ALL=C` in a
Unicode environment block, and a graceful stop by QMP `quit` on QEMU's stdin (`-qmp stdio`), whose stdout is a pipe jnext reads (the Pi's PL011 reading, §3.5).
The MD5 of the archive is CNG on Windows, OpenSSL elsewhere. The socket transport
can be selected on POSIX too, so `nextpi_test` exercises it everywhere. The Pi's
sound reaches the Next's mixer over the named pipe of §3.7 (GH #331), created
before QEMU is spawned. **The rule for `audio=""`:** it is the Next's mixer on
every OS (`PiQemu::uses_mixer`); `host` is the host output (`audiodev_arg("host")`:
dsound, coreaudio, pa). Rows PIT-01..25 and `nextpi-link-func` (§4).

## 4. Testing

`test/uart/uart_posix_test.cpp` (POSIX-only, GH #214), group **PI** (plan:
`doc/testing/UART-I2C-TEST-PLAN-DESIGN.md`, Group 17). PI-01..05 drive the UART
link over real FIFOs; PI-06..09 run `PiQemu` against a shell-script stand-in for
QEMU that answers on the pipe chardev as QEMU does; PI-10..14 run the provisioner
offline against a fake mirror whose archive is built in the test (a GNU tar with a
base-256 size and a pax path, holding a tiny MBR disk with a hand-made FAT32 boot
partition); PI-15..27 cover what review found untested. No QEMU, network or
NextPi image is needed.

| Row | Proves |
|-----|--------|
| PI-01 | both directions over UART 1 with NR 0xA0 = 0x30; UART 0 untouched |
| PI-02 | the NR 0xA0 gate: 0x00, 0x10 and 0x20 carry nothing either way (counted); 0x30 does |
| PI-03 | no loopback on UART 1 while the Pi is attached |
| PI-04 | NR 0x0B's joystick mux isolates the Pi in both directions |
| PI-05 | a soft reset keeps the same device attached; NR 0xA0 resets to 0x00 |
| PI-06 | the QEMU command line: raspi0, kernel, dtb, overlay, pipe chardev, audio spec |
| PI-07 | refusals: incomplete directory, QEMU not installed, QEMU exiting at once — nothing left running |
| PI-08 | end to end with the stand-in: overlay and FIFOs created, guest reads `SUP> `, Pi hears the guest; stop is SIGTERM-prompt and removes the FIFOs |
| PI-09 | a rebuilt Emulator (hard reset) reaches the same running Pi through the same FIFOs |
| PI-10 | the mirror listing parse and release ordering |
| PI-11 | the tar reader: pax path, base-256 size, byte-exact output; a missing entry is an error |
| PI-12 | first use: asked once, MD5 + archive fetched, image and boot files installed, archive deleted; the next run asks and fetches nothing |
| PI-13 | declining installs nothing; an MD5 mismatch deletes the download and installs nothing |
| PI-14 | a release change replaces the install after asking and discards the overlay; `latest` picks the newest; offline it keeps the installed one with a warning |
| PI-15 | the replay gate: during a rewind/RZX replay nothing reaches the Pi and nothing is read from it; afterwards both flow |
| PI-16 | the warm-start recording boot gets no NextPi FIFOs |
| PI-17 | a QEMU ignoring SIGTERM is SIGKILLed with its watchdog after the grace period |
| PI-18 | the child runs with `LANG=C` / `LC_ALL=C` (each once); jnext's own locale is untouched |
| PI-19 | the child inherits none of jnext's descriptors (one held at fd 57 is not open in it, nor the watchdog's pipe at fd 3) |
| PI-20 | SIGKILLing the process running NextPi stops QEMU (the watchdog) |
| PI-21 | too little free space: refused with the amounts, nothing fetched |
| PI-22 | GNU `L` long names and POSIX ustar prefixes give the entry its full name |
| PI-23 | absurd long-name, pax header, entry and pax `size=` sizes each fail with their own "malformed" message, no exception |
| PI-24 | a failed upgrade leaves the installed release prepared and intact, no partial files |
| PI-25 | release names with `/`, spaces, a leading dot or URL syntax are refused before anything is asked or fetched |
| PI-26 | a failed start removes the overlay it created and keeps `qemu.log` |
| PI-27 | the start policy table (`nextpi::start_outcome`) |
| PI-28 | an install failing part-way (image or marker step) leaves no `release` marker |
| PI-29 | names in the mirror's listing are validated; `latest` never fetches an invalid one |
| PI-30 | `$TMPDIR` naming no directory: start fails with an error, no exception |
| PI-31 | a pax record whose length runs past its header is "malformed", not wrapped |
| PI-32 | a failed start keeps an overlay that was already there |
| PI-33 | `PiQemu::child_environment`: LANG / LC_ALL dropped, then each set to C once |
| PI-34 | QEMU's own exit status reaches jnext through the watchdog |
| PI-35 | every descriptor a start leaves open in jnext is close-on-exec |
| PI-36 | the replay gate during an RZX playback |
| PI-37 | the close-on-exec fallback marks open descriptors (fd 3 and the walk's last number included), spares the one kept and leaves 0-2 alone |
| PI-38 | whether NextPi starts (`nextpi::start_request`): CLI over Preferences, headless ignores them |
| PI-39 | a pax record after a valid one claiming more than is left (99, 2^64-1, 30 with a `\n` in the padding) is "malformed" |
| PI-40 | a pax record not ending on `\n` is "malformed" |
| PI-41 | a pax record whose length ends before its first space is "malformed" |
| PI-42 | a pax record with no space after its length is "malformed" |
| PI-43 | a `release` marker that cannot be removed stops the install before the image is put in place |
| PI-44 | the release-name length limit: 64 characters valid, 65 not |
| PI-45 | the fallback's number walk does the same; its limit is `sysconf`'s capped at 65536, and 65536 for -1 or 0 |
| PI-46 | the fallback reads `/proc/self/fd` where it exists, else `/dev/fd`, and walks the numbers only with no list |
| PI-47 | the open-descriptor list names open descriptors but not the directory's own, and leaves no descriptor open (reading it, or marking from it) |
| PI-48 | the Pi's sound reaches the mixer through QEMU's wav FIFO and `PiAudio`; NR 0xA2 = 0x00 silent, 0xC0 the stand-in's square wave, each channel on its own side at its exact level (left ±1024, right ±512) |
| PI-49 | neither a rewind replay nor an RZX playback consumes the stream; a replay produces no audio at all, an RZX playback outputs exactly 0 in both channels; the I2S input resets to 0x200 with or without a Pi; live again it is drawn at exactly one frame per mixer output sample |
| PI-50 | the warm-start recording boot gets no audio reader |
| PI-51 | when the audio FIFO cannot be created, `start()` fails with that error and starts no QEMU |
| PI-52 | the mixer's `-audiodev` value escapes a comma in the FIFO path |
| PI-53 | a QEMU driver setting (`none`) is passed to QEMU, and jnext makes no audio reader or FIFO |
| PI-54 | `host` gives QEMU the platform's default output; empty still means the mixer |
| PI-55 | NR 0x2C/0x2E read the live sample in a live run and during an RZX recording, and 0x200 in a rewind replay and an RZX playback; a restored snapshot puts the latch at rest |
| PI-56 | NR 0xA2 bit 0: port 0xFE bit 6 reads the EAR comparator, toggling with a Pi square wave; 0 with bit 0 clear and during a rewind replay |
| PI-57 | with a tape playing a steady high level, port 0xFE bit 6 is the tape XOR the comparator |
| PI-58 | a steady Pi EAR level relaxes to the issue-2 level 64 x 512 master cycles after its edge |
| PI-59 | under `--silent` the Pi's samples are still latched and the EAR path works |
| PI-60 | the relaxed level is the issue-2 MIC level: with issue-2 keyboard mode and MIC set, a fallen Pi level reads 0 for the hold and 1 after it |
| PI-61 | setting NR 0xA2 bit 0 with the sample already at t = 11 is an edge: bit 6 reads 1 at the write and for the hold |
| PI-62 | a restore taken while the comparator was 1 leaves it 0, and the relaxed MIC level reads at once |
| PI-63 | under `--silent` a rewind replay does not consume the Pi's sound; a live run does |
| PI-64 | a tape save made with the Pi on the EAR input records the comparator's edges (the MIC jack carries it) |
| PIT-57..64 | `nextpi_test` (every OS): the extra-arguments splitter, their place in `build_args`, and the real spawn, the `--nextpi-*` flags over the saved settings and the warning for one given with NextPi off (GH #407) |
| PIT-01..25 | `nextpi_test` (every OS): `md5_file`, the socket command line, the host audio back-end per OS, what an empty audio setting means (the mixer, PIT-16/17/18), the Pi audio pipe (writers coming and going, a full ring, a prompt `close()`, no spinning, an uncreatable pipe: PIT-19..23), the TCP endpoint (both directions, lazy connect, peer loss and reconnect), `link_config` and warm start, end to end with a stand-in QEMU, hard reset, refusals, force-kill, exit status, never orphaned, no inherited handles, child locale, the stop grace and the startup window are elapsed time, not a count of sleeps (PIT-24/25, GH #355) |
| `nextpi-link-func` | the real binary attaches the launcher's link to UART 1 over the platform's transport and stops QEMU the orderly way |

`test/audio/audio_posix_test.cpp` (POSIX-only: the rows use a real FIFO) adds **MX-41** (the stream retired MX-30 asked for; MX-30 itself stays retired, its ID not reused) and MX-31..40, MX-42..47, MX-50..57 and MX-59..61 for `PiAudio`
against a real FIFO: the stream frame for frame (header and frames split across
writes), the 10-bit mapping, a frame's level in the mix and the received count;
prebuffer and underrun (2205 frames, 50 ms); the latency trim (to 4410 frames,
100 ms) and its edge (13230 frames, 300 ms, kept; 13231 trimmed); the ring full
(131072 frames); a pause longer than the ring, flushed on resume, with the prebuffer
again; tape mode (MX-54..57, MX-59..61: the 11025-frame prebuffer,
single-frame skips and repeats every 500th pop and the band's edges at 14333 and
7717 frames, entering and leaving it, the tape trim at 44100 frames and the adjust timer restarting with each playback; MX-58 in
`audio_test` and PI-65 and PI-66 in `uart_posix_test` cover `I2s::ear_routed`, the
emulator switching the mode and its one-warning-per-underrun log in tape mode); a writer reconnecting with a fresh header, also one split at any read
boundary; audio that spells `RIFF` without `WAVE`; the open errors and
the FIFO's 0600 mode; the reader pausing, not spinning, while there is no
writer; the latency of a write, of `close()` and of a reconnect, and an idle
reader's CPU; a live writer's pause (EAGAIN) not ending the stream; one descriptor
on the FIFO, close-on-exec, released by `close()`; and a signal interrupting the
reader's `poll()` not ending it. The latency
and capacity rows assert the literal numbers, so changing a constant fails
them.

`main()` applying that policy is the functional regression row **nextpi-func**
(`test/00regression/scripts/`): through the real binary, `--nextpi` with no QEMU
on its `PATH` exits 1 with the install hint, and a declined download starts jnext
without NextPi (exit 0, nothing fetched). In a GUI session (Qt's offscreen
platform) whose preference enables NextPi, still with no QEMU, `--no-nextpi`
keeps it from even being tried, and without the flag the failure is logged and
jnext runs to its automatic exit (0) — the Preferences-only path. On the
offscreen platform the warning dialog is not shown, since nobody could dismiss
it; the log line before it carries the message.

The sound has its own row, **nextpi-audio-func** (every OS; the C++ stand-in QEMU
and the named pipe on Windows).
Its first fact is the sound end to end: a stand-in QEMU on the `PATH` plays a
square wave into the wav FIFO, a 6-byte program opens NR 0xA2, and
`--wav-record` must carry the tone with each channel at its own level. That is
the one place `main()` handing PiQemu's reader to the emulator (`cfg.pi_audio`)
is tested; setting it to null fails the row. Its second is the saved audio
preference: a GUI session with `[nextpi] audio=none` must start the stand-in
QEMU with `-audiodev none`, not the mixer's wav FIFO, which is the one test of
`main()` copying that preference into the start (`spec.audio =
saved.nextpi_audio`); dropping that line fails the row. Its third is NR 0xA2
bit 0 end to end: on a 48K machine an injected program sets NR 0xA2 = 0xC3,
waits for port 0xFE bit 6 to change once (tape mode plays nothing until it holds
250 ms, and the headless run is uncapped), then counts its changes over 60000
reads, reporting the count on the magic port; with the stand-in looping a square
wave in both channels it must see at least 20, and with the EAR path off it
never reports.

Settings: `test/gui/app_config_test.cpp` AC-71..74 (`[nextpi]` defaults and
round-trip) and `test/gui/preferences_apply_test.cpp` PA-20a..e (the tab's
controls, their enable-follows-tick behaviour, Apply, and an untouched dialog
handing every field back unchanged).

Extra QEMU arguments (GH #407): PIT-57..60 (the splitter: blanks, quotes, no
escapes and no expansion, the unterminated-quote error and its position),
PIT-61 (`build_args` puts them after jnext's own on both transports), PIT-63
(`merge_settings`: a `--nextpi-*` flag replaces its own saved setting only), PIT-64
(`given_flags`, the names warned about when NextPi is off), PIT-62
(the real spawn delivers the hard ones byte for byte, no shell; on Windows
through `quote_arg`), AC-91..93 (default, round-trip, and an unquoted comma in
any free-text key is read whole) and PA-28a/b (the box follows the tick and is
collected trimmed, unsplit). `nextpi-audio-func` fact 2 shows `main.cpp`
copying the preference into the start; `nextpi-func` fact 14 shows a malformed
value refusing the start before the QEMU lookup, fact 15 the same from
`--nextpi-qemu-args`, and fact 16 the warning for a setting flag given with NextPi
off; `nextpi-link-func` fact 5 shows the five flags reaching QEMU in a headless
session, `--nextpi-release` included (the offer to replace the installed release
must not appear).

Discrimination (all measured): removing `setup_pi_uart()` from `init()` fails
PI-01..05; removing the NR 0xA0 probe fails PI-02; in `PiQemu`, swapping the FIFO
ends fails PI-08/09, skipping the overlay fails PI-08, dropping the SIGTERM fails
PI-08; in the provisioner, reading sizes as octal only fails PI-11/12/14, keeping
the overlay on a release change fails PI-14, ignoring the MD5 fails PI-13, and
re-downloading a ready directory fails PI-12. For the review rows: no replay gate
fails PI-15; not clearing the warm-start FIFO fails PI-16; SIGKILLing only the
watchdog fails PI-17; no `LANG=C` fails PI-18; inherited descriptors fail PI-19;
no watchdog fails PI-08/20/26; no space check fails PI-21; ignoring `L` records
or the ustar prefix fails PI-22; no metadata bound makes the suite die (a 1 TB
allocation); no name validation fails PI-25; leaving the overlay fails PI-26;
"always exit" fails PI-27. Round 2, each failing exactly its row: dropping the
entry or the pax `size=` bound fails PI-23; not removing the marker first, or
writing it in place, fails PI-28; an unchecked listing fails PI-29; the throwing
`temp_directory_path` fails PI-30; the old pax length check fails PI-31;
removing an overlay the start did not create fails PI-32; not filtering
LANG/LC_ALL fails PI-33; the watchdog exiting 0 fails PI-34; an inheritable
write end fails PI-35; no RZX half in the gate fails PI-36; a fallback that
marks nothing fails PI-37; `asked_on_cli` true for `--no-nextpi` fails PI-38.
In **nextpi-func**, `start_outcome(true, …)` in `main()` fails fact 4 (exit 1)
and ignoring `--no-nextpi` fails fact 3. For the sound: not calling `feed_pi_audio`
fails PI-48/49, and calling it but not latching the frame into `I2s` fails
PI-48; feeding twice per output sample (the Pi at double speed) fails PI-49;
consuming during RZX playback fails PI-49, and so does an `I2s` reset value
other than 0x200; swapping the channels, feeding one from the other, or a one-step error in
either channel's 10-bit value fails PI-48; a
wrong rest value in either channel fails PI-49; keeping the reader in the
warm-start config fails PI-50; ignoring the audio FIFO's open error fails PI-51.
In `PiAudio`: not skipping the WAV header fails MX-31..34, MX-36, MX-41 and PI-49,
and skipping one byte too few fails MX-32/34/36/41 and PI-48 (MX-31 never looks at
sample values); prebuffering at `<=` fails MX-31; no trim fails MX-32; changing
the prebuffer by one frame fails MX-31, the target MX-32/36, and the maximum
latency MX-36, and trimming at `>=` fails MX-36; an off-by-one in the ring-full
check, not counting its drops, or a different capacity fails MX-33; not
flushing the ring after it overflowed fails MX-42; not resetting the
header skip or the half-frame carry when the writer goes fails MX-34; not
recognising a header in-stream, or taking one split at byte 6 for a frame, fails
MX-43, and ending the skip at the first read of a header split between bytes 12 and
44 fails MX-51; keeping the playing state through a flush fails MX-50; dropping
the `WAVE` check fails MX-52; polling for the wrong event fails MX-44 on Linux (latency) and MX-47
on macOS (a spinning core); a 1000 ms poll timeout fails MX-45 (`close()`
waits); a 200 ms no-writer pause fails MX-46 (reconnect latency); a FIFO
made 0666, or a regular file accepted, fails MX-35; no pause after a read that
finds no writer fails MX-37 on Linux; a pause after a `poll()` that timed out fails MX-53; treating
EAGAIN as the writer's end fails MX-38; no close-on-exec, a leaked descriptor
on re-open or close, or a stale one after `close()`, fails MX-39; giving up on a
`poll()` error (a signal's EINTR) fails MX-40; not escaping the FIFO path for
QEMU fails PI-52; ignoring a driver setting, or making the reader for one, fails
PI-53; not mapping `host` to the platform default fails PI-06 and PI-54; reading the
live sample during a replay or an RZX playback, gating it during an RZX recording, or keeping a
restored latch, fails PI-55. For NR 0xA2 bit 0: moving either threshold, or
using one channel, fails MX-48; dropping the enable or the bit-0 gate, or not
clearing on reset, fails MX-49; OR instead of XOR with the tape fails PI-57;
no relaxation, or a hold of half or twice 64 x 512 cycles, fails PI-58; no
replay gate fails PI-56; not latching under `--silent` fails PI-59; not
recording the comparator's edge time fails PI-56 and PI-59; relaxing to 0 instead
of the issue-2 MIC level fails PI-60; not stamping the edge a NR 0xA2 write
makes fails PI-61; a restore that keeps the comparator, or its edge time,
fails PI-62; latching under `--silent` during a replay fails PI-63; the MIC output
without the Pi term, or no sample at a comparator edge, fails PI-64.

## 5. Not done

- **No Pi emulation.** The Pi is real NextPi software under QEMU.
- **Windows: the audio pipe is untested on a real Windows.** A writer that reopens
  the pipe inside the re-listen window fails once (QEMU opens it once per run),
  and the CRT's narrow `fopen("wb")` on a byte-mode pipe is established from
  Wireshark's use of the wide one, not run. If QEMU logs `Failed to open wave
  file`, the rollback is the one-line Windows exception in `PiQemu::uses_mixer`.
- **No separate gain for the Pi.** Its level is the hardware's share of the mix
  (a 10-bit input among the 13-bit sum); the master gain raises it with the rest.
- **No GPIO, I2C1 or SPI0 to the Pi.** Only the UART crosses the wire.
- **A Pi-fed tape save records the MIC level's relaxation late.** With the Pi on
  EAR and no tape, `i_AUDIO_EAR` relaxes to the issue-2 MIC level 64 x 512
  master cycles after the last comparator edge (`zxnext_top_issue2.vhd:663-677`)
  and the MIC jack follows it (`zxnext.vhd:6503`). The recorder is sampled at
  comparator edges and at frame end, never at the relaxation instant, so that
  level change is written up to a frame (about 20 ms) late instead of 1.17 ms
  after the edge: in practice the trailing pulse after a block. Sampling there
  needs an event at edge + 32768 cycles; not done.
- **The comparator is not mixed in.** On the board the mixer's `mic_i` is the same
  `beep_mic_final` as the MIC jack (`zxnext.vhd:6503`, `:6516`;
  `audio_mixer.vhd:81`, `:128`), so while bit 0 takes the Pi out of the mix its
  comparator is faintly audible at the MIC level (128 of the 13-bit sum). jnext's
  mixer takes only the beeper's MIC bit and a playing tape, so with bit 0 set the
  Pi is silent there. The tape-out recording does carry it (PI-64). Modelling it
  means feeding comparator edges, which are latched at mixer-sample boundaries,
  into the beeper's per-instruction levels; not done.
- **A rewind re-run does not reproduce the Pi's audio.** Under a replay NR
  0x2C/0x2E read the rest value and the EAR comparator does not move, so a guest
  that polls them or loads a tape through the Pi diverges from its own rewind.
  The UART and ESP links have the same limit: input from outside the machine is
  host-timed. Owner decision (2026-10-12): accepted.
- **No live start/stop** from the running GUI; Preferences changes apply at the
  next launch.
