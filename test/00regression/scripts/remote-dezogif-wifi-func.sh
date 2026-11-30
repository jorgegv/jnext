#!/usr/bin/env bash
# One functional test of the regression suite. Sourced by regression.sh (the
# driver); also directly executable — the lib then self-initializes and
# standalone_summary prints the totals.
# shellcheck source=test/00regression/test-functions.inc
set -euo pipefail
source "$(dirname "${BASH_SOURCE[0]}")/../test-functions.inc"

# GH #524 (epic #486 R4.5): the REAL dezogif_ng WiFi debug stub, the Multiface ROM a real Next
# runs to be debugged over WiFi, running inside an emulated Next, with the R0.5 raw DZRP tool
# (dzrp_client_probe) talking to it over a real TCP socket. The ROM is the pinned fixture in
# test/fixtures/dezogif_ng/ (its README: provenance, licence, rebuild).
#
# Two phases on ONE NextZXOS boot (the order matters):
#   1. R0.5 parity: the probe's normal sequence against the stub FRESHLY entered from NextZXOS
#      shows the facts the owner's KS2 (issue 4, the same build) showed
#      (doc/testing/REMOTE-TARGET-VALIDATION.md 1.2-1.3): the CMD_INIT reply and name, the slot
#      bytes FF FF 0A 0B 04 05 00 01, NR 0x50-0x57 = FF FF 0A 0B 04 05 00 5E (0x5E = the stub's
#      own slot 7), the stub's Alt-ROM trampoline at 0x0000 (18 64 FB ED 92 57 F1 C9) and all
#      registers zero. A difference is a jnext emulation defect, never an edit of these values.
#   3. The reset premise: --send-unsupported 24 (a command outside the stub's set) gets no reply,
#      the stub resets, and a reconnect + CMD_INIT is served: the known answer behind the client's
#      own send gate.
# (Phase 2 is the facade scenario, added by a later stage.) Phase 3 comes last because it resets
# the stub.
#
# `serial`: the guest's listening port 11000 is fixed (as debugger-default-port-func); the row picks a free loopback ADDRESS (a random 127.x.y.z, else 127.0.0.1) so another run's holder of 127.0.0.1:11000 does not matter. `private-sd`:
# the ROM is written into the row's own card with jnext's own --sdcard-file-add (no --sdcard: the
# default-location image, which is the row's copy), so the host's copy of the Multiface ROM and the
# firmware's agree; a --sdcard-writes overlay would not be seen by the host reader.
#
# SYNCHRONISATION is on jnext's log lines, never a probing connect: a TCP connect is a byte to the
# stub, and one landing inside its AT+CIFSR scan loses the stub's first command (dezogif_ng bench,
# its issue 10). The bench's own measured values are reused: the NMI at frame 900 (NextZXOS has
# reached its welcome screen) and a 2 s settle after the AT+CIFSR line.
if want remote-dezogif-wifi-func; then
    begin_func remote-dezogif-wifi-func
    fixture="$PROJECT_DIR/test/fixtures/dezogif_ng"
    probe="$TEST_BIN_DIR/dzrp_client_probe"
    rprobe="$TEST_BIN_DIR/remote_target_probe"
    jlog="$TMP_DIR/remote-dezogif-wifi.log"
    add_log="$TMP_DIR/remote-dezogif-wifi-add.log"
    p1="$TMP_DIR/remote-dezogif-wifi-p1.txt"
    p2="$TMP_DIR/remote-dezogif-wifi-p2.txt"
    p3="$TMP_DIR/remote-dezogif-wifi-p3.txt"
    fails=()
    jpid=""

    # wait_log <pattern> <seconds>: the fixed string within <seconds> in the jnext log; false when
    # jnext died first or the bound passed.
    wait_log() {
        local pat=$1 n=$(( $2 * 5 )) i
        for (( i = 0; i < n; i++ )); do
            if grep -aqF -- "$pat" "$jlog" 2>/dev/null; then return 0; fi
            kill -0 "$jpid" 2>/dev/null || return 1
            sleep 0.2
        done
        return 1
    }
    # has <file> <fixed text>: the text is on a line of the file.
    has() { grep -aqF -- "$2" "$1" 2>/dev/null; }
    # next_line_has <file> <line-prefix> <expected>: the line AFTER the first line that starts with
    # the prefix starts with the expected text (the probe prints a read's bytes on the next line).
    next_line_has() {
        local f=$1 pre=$2 want_txt=$3 line seen=0
        while IFS= read -r line; do
            if (( seen )); then [[ $line == "$want_txt"* ]]; return; fi
            [[ $line == "$pre"* ]] && seen=1
        done < "$f"
        return 1
    }

    if ! ( cd "$fixture" && LANG=C sha256sum -c --strict SHA256SUMS >"$TMP_DIR/remote-dezogif-wifi-sha.log" 2>&1 ); then
        fail_row " (fixture sha256 mismatch: $(tr '\n' ' ' <"$TMP_DIR/remote-dezogif-wifi-sha.log"))"
    elif [[ ! -x "$probe" || ! -x "$rprobe" ]]; then
        fail_row " ($probe or $rprobe is not built: make unit-test-build)"
    elif ! command -v python3 >/dev/null 2>&1; then
        fail_row " (python3 is needed to test that port 11000 is free)"
    elif ! addr=$(LANG=C python3 -c '
import random, socket, sys
# The guest fixes the port (AT+CIPSERVER=1,11000) but the ADDRESS is ours to choose: another run on this
# host (debugger-default-port-func, a DeZog session, the dezogif_ng bench) may hold 127.0.0.1:11000.
# A few random 127.x.y.z first, 127.0.0.1 last (macOS configures only 127.0.0.1 on lo0). SO_REUSEADDR
# as jnext sets it, so a foreign TIME_WAIT is not "taken".
cands = ["127.%d.%d.%d" % (random.randint(1, 254), random.randint(0, 255), random.randint(1, 254)) for _ in range(4)]
cands.append("127.0.0.1")
for a in cands:
    s = socket.socket()
    s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    try:
        s.bind((a, 11000))
    except OSError:
        continue
    finally:
        s.close()
    print(a)
    sys.exit(0)
sys.exit(1)
' 2>/dev/null) || [[ -z "$addr" ]]; then
        fail_row " (no loopback address with port 11000 free on this host: tried 4 random 127.x.y.z and 127.0.0.1)"
    elif ! LANG=C timeout --foreground --kill-after=5s 120s "$JNEXT" \
            --sdcard-file-add "$fixture/enNextMf-wifi.rom" \
            --sdcard-file-dest /MACHINES/NEXT/enNextMf.rom --sdcard-file-force >"$add_log" 2>&1; then
        fail_row " (--sdcard-file-add of the WiFi ROM failed: $(tail -n 3 "$add_log" | tr '\n' ' '))"
    else
        LANG=C timeout --kill-after=5s 300s "$JNEXT" --headless --machine next \
            --rtc "2026-01-01 12:00:00" --esp --esp-listen-address "$addr" \
            --delayed-nmi-frames 900 nmi \
            --log-level "warn,esp01=trace,platform=info,emulator=info" >"$jlog" 2>&1 &
        jpid=$!
        up=1
        for pat in "Multiface ROM loaded from SD '/MACHINES/NEXT/enNextMf.rom' (8192 bytes)" \
                   "Delayed NMI button 'nmi' pressed" \
                   "AT+CIPSERVER=1,11000 - listening" \
                   'AT <- "AT+CIFSR"'; do
            if ! wait_log "$pat" 120; then
                fails+=("no '$pat' in the jnext log (address $addr): $(tail -n 3 "$jlog" | tr '\n' ' ' || true)")
                up=0
                break
            fi
        done
        if (( up )); then
            sleep 2   # the bench's measured settle for the stub's AT+CIFSR scan
            # --- phase 1: R0.5 parity ---
            rc=0
            LANG=C timeout --foreground --kill-after=5s 60s "$probe" --hex tcp:$addr:11000 >"$p1" 2>&1 || rc=$?
            (( rc == 0 )) || fails+=("phase 1: probe exit $rc: $(grep -a -m1 FAILED "$p1" | tr '\n' ' ' || true)")
            has "$p1" 'remote "dezogif v2.2.1"  DZRP 2.1.0  machine 4 (ZXNEXT)  profile dezogif_ng' ||
                fails+=("phase 1: CMD_INIT identity differs: $(grep -a -m1 'remote "' "$p1" || true)")
            has "$p1" 'reply 00 02 01 00 04' || fails+=("phase 1: CMD_INIT reply bytes differ")
            has "$p1" 'slots 0:FF 1:FF 2:0A 3:0B 4:04 5:05 6:00 7:01' || fails+=("phase 1: slot bytes differ")
            has "$p1" 'PC=0000 SP=0000 AF=0000 BC=0000 DE=0000 HL=0000 IX=0000 IY=0000' || fails+=("phase 1: registers not all zero")
            has "$p1" "AF'=0000 BC'=0000 DE'=0000 HL'=0000 R=00 I=00 IM=0" || fails+=("phase 1: shadow registers/R/I/IM not all zero")
            nr_want=(FF FF 0A 0B 04 05 00 5E)
            for r in 0 1 2 3 4 5 6 7; do
                has "$p1" "NR 0x5$r = 0x${nr_want[$r]}" || fails+=("phase 1: NR 0x5$r is not 0x${nr_want[$r]}")
            done
            next_line_has "$p1" 'CMD_READ_MEM' '  18 64 FB ED 92 57 F1 C9' ||
                fails+=("phase 1: the first CMD_READ_MEM (PC=0) is not the trampoline 18 64 FB ED 92 57 F1 C9")
            # --- phase 2: the facade scenario (the product's own client stack against the stub) ---
            rc=0
            LANG=C timeout --foreground --kill-after=5s 180s "$rprobe" --scenario dezogif --work-dir "$TMP_DIR" tcp:$addr:11000 >"$p2" 2>&1 || rc=$?
            (( rc == 0 )) || fails+=("phase 2: probe exit $rc: $(grep -a -m1 FAILED "$p2" | tr '\n' ' ' || true)")
            has "$p2" 'remote_target_probe: scenario dezogif: 19 steps, 0 failed' ||
                fails+=("phase 2: not 19 steps, 0 failed: $(grep -a 'scenario dezogif' "$p2" | tr '\n' ' ' || true)")
            # --- phase 2, the 00.27 behaviours on the wire (dezogif_ng #48, #47) ---
            # The jnext log (esp01=trace) holds every DZRP frame the stub sent, one `payload bytes:` line per
            # chunk. A poll break's NTF_PAUSE (07 00 00 00 | seq 0 | id 1 | reason | addr | bank+1 | 00) must come
            # AFTER the reply of the CMD_PAUSE that woke it (build 00.27, #48: the reply is a bare 5-byte
            # frame 01 00 00 00 SEQ): the chunk after a manual-break NTF is not one. A breakpoint stop at 0x8xxx
            # (slot 4, page 4) reports bank+1 = 5, the live slot. That check cannot tell 00.26 from 00.27: #47 only
            # changes slot 7, which the scenario's program never stops in, so it guards the live-slot path only.
            order=$(LANG=C python3 -I - "$jlog" <<'PY' 2>&1 || true
import re, sys
def dec(t):
    out = bytearray(); i = 0
    while i < len(t):
        c = t[i]
        if c == "\\" and i + 1 < len(t):
            n = t[i + 1]
            if n == "x":
                out.append(int(t[i + 2:i + 4], 16)); i += 4; continue
            out.append({"r": 13, "n": 10, "\\": 92}.get(n, ord(n))); i += 2; continue
        out.append(ord(c)); i += 1
    return bytes(out)
fr = []
for l in open(sys.argv[1], errors="replace"):
    m = re.search(r"payload bytes: (.*)$", l.rstrip("\n"))
    if m:
        fr.append(dec(m.group(1)))
manual = bad = bp = bpbad = 0
for i, f in enumerate(fr):
    if len(f) != 11 or f[:6] != b"\x07\x00\x00\x00\x00\x01":
        continue
    if f[6] == 1:
        manual += 1
        nxt = fr[i + 1] if i + 1 < len(fr) else b""
        if len(nxt) == 5 and nxt[:4] == b"\x01\x00\x00\x00":
            bad += 1
    elif f[6] == 2 and 0x8000 <= (f[7] | f[8] << 8) < 0xA000:
        bp += 1
        if f[9] != 5:
            bpbad += 1
if manual >= 3 and bad == 0 and bp >= 5 and bpbad == 0:
    print("ORDER-OK manual=%d bp=%d" % (manual, bp))
else:
    print("ORDER-BAD manual=%d with-the-pause-reply-after-them=%d bp=%d with-a-wrong-bank=%d of %d chunks" % (manual, bad, bp, bpbad, len(fr)))
PY
)
            [[ "$order" == ORDER-OK* ]] || fails+=("phase 2: the stub's frame order or bank bytes are not those of build 00.27: $order")
            # --- phase 3: the reset premise ---
            rc=0
            LANG=C timeout --foreground --kill-after=5s 60s "$probe" --send-unsupported 24 tcp:$addr:11000 >"$p3" 2>&1 || rc=$?
            (( rc == 0 )) || fails+=("phase 3: probe exit $rc: $(grep -a -m1 FAILED "$p3" | tr '\n' ' ' || true)")
            has "$p3" 'no reply within' || fails+=("phase 3: command 24 was answered (the stub did not reset)")
            has "$p3" 'reconnect + CMD_INIT' && has "$p3" '"dezogif v2.2.1" DZRP 2.1.0' ||
                fails+=("phase 3: no served reconnect + CMD_INIT: $(grep -a 'reconnect' "$p3" | tr '\n' ' ' || true)")
            kill -0 "$jpid" 2>/dev/null || fails+=("jnext died during the phases")
        fi
        kill -TERM "$jpid" 2>/dev/null || true
        wait "$jpid" 2>/dev/null || true
        if (( ${#fails[@]} == 0 )); then
            pass_row " (the WiFi stub: KS2 facts at CMD_INIT/registers/slots/NR 0x50-0x57/0x0000, the 19-step facade scenario, command 24 unanswered, reconnect served; $(grep -a '^summary:' "$p1" | tr '\n' ' ' || true); $(grep -a '^remote_target_probe: timing' "$p2" | cut -c1-150 | tr '\n' ' ' || true))"
        else
            fail_row " (loopback address $addr: ${fails[*]})"
        fi
    fi
fi

[[ "${BASH_SOURCE[0]}" != "$0" ]] || standalone_summary
