#!/usr/bin/env bash
# One functional test of the regression suite. Sourced by regression.sh (the
# driver); also directly executable — the lib then self-initializes and
# standalone_summary prints the totals.
# shellcheck source=test/00regression/test-functions.inc
set -euo pipefail
source "$(dirname "${BASH_SOURCE[0]}")/../test-functions.inc"

# GH #650 — the emulated ESP-01's transparent (passthrough) mode, end to end,
# with the REAL `.nbnget` dot command the NextZXOS distribution ships.
#
# `.nbnget` sends `AT+CIPMODE=1`, then a bare `AT+CIPSEND`, and talks to its
# server in raw bytes; before this mode existed jnext answered ERROR and the
# command died with "ESP AT protocol error". Oracle: Espressif's AT+CIPMODE /
# AT+CIPSEND documentation (the `+++` escape, the 20 ms packet gap, no `+IPD`
# header in passthrough); the peer's byte stream is the second witness.
#
# The peer is `esp-passthrough-peer.py`, written here from the wire behaviour
# of the command; it serves a 12411-byte file (3 blocks of 4096 + 123). The row
# needs no internet and no third-party server. `/dot/nbnget` is read at run
# time from this run's private SD clone; nothing from the card is committed
# and a card without the command FAILS the row.
#
# WHAT IT ASSERTS:
#   1. the guest dialled the peer and the ESP accepted `AT+CIPMODE=1` and the
#      bare `AT+CIPSEND` (esp01 debug log);
#   2. the peer received `GET pt.bin\n` followed by `!` status lines (at least
#      five) and no retry request;
#   3. `pt.bin` read back out of the card clone is byte-identical (sha256).
if want esp-passthrough-func; then
    begin_func esp-passthrough-func

    faults=()
    peer_pid=""
    settled=""
    if ! command -v python3 &>/dev/null; then
        fail_row " (python3 is needed to host the peer and generate the key script)"
    else
    peer_py="$SCRIPT_DIR/esp-passthrough-peer.py"
    sdfile="$TEST_BIN_DIR/sdfile_tool"
    BASE="$RUN_DIR/private/esp-passthrough"
    W="$BASE/work"
    cfg="$BASE/cfg"
    mkdir -p "$W" "$cfg/sdcard"
    sd_image="$cfg/sdcard/${SD_CARD_NAME}"
    cp --reflink=auto "$RUN_DIR/sdcard/${SD_CARD_NAME}" "$sd_image"
    ready="$W/ready"; manifest="$W/manifest"; peer_log="$W/peer.log"; run_log="$W/boot.log"
    rm -f "$ready" "$manifest" "$peer_log" "$run_log"

    if [[ ! -x "$sdfile" ]]; then
        faults+=("$sdfile missing — run 'make unit-test-build'")
    elif ! "$sdfile" get "$sd_image" "dot/nbnget" "$W/nbnget.probe" >"$W/probe.log" 2>&1 \
         || [[ ! -s "$W/nbnget.probe" ]]; then
        faults+=("the card has no /dot/nbnget (the NextZXOS distribution's own): $(head -c 200 "$W/probe.log")")
    fi

    if [[ ${#faults[@]} -eq 0 && -z "$settled" ]]; then
        python3 "$peer_py" "$ready" "$manifest" >"$peer_log" 2>&1 &
        peer_pid=$!
        for _ in $(seq 1 100); do
            [[ -s "$ready" ]] && break
            kill -0 "$peer_pid" 2>/dev/null || break
            sleep 0.1
        done
        if [[ ! -s "$ready" ]]; then
            wait "$peer_pid" 2>/dev/null && rc=0 || rc=$?
            peer_pid=""
            if [[ "$rc" -eq 3 ]]; then
                skip_row " ($(tr -d '\n' <"$peer_log"))"
            else
                fail_row " (peer never became ready: $(tr -d '\n' <"$peer_log"))"
            fi
            settled=1
        fi
    fi

    if [[ ${#faults[@]} -eq 0 && -z "$settled" ]]; then
        read -r peer_ip peer_port <"$ready"
        # One key per rule, 10 frames apart (the auto-type queue caps at 16).
        python3 -I - "$W/keys.jds.in" "$peer_ip" "$peer_port" <<'PY'
import sys
out = open(sys.argv[1], "w")
m = {'.': 'sym+m', '/': 'sym+v', '-': 'sym+j', ' ': 'space', ',': 'sym+n', '"': 'sym+p', ':': 'sym+z'}
def at(f, k):
    out.write('on frame {{bf %d}} do press "%s" for 5 end\n' % (f, k))
def typ(start, text):
    f = start
    for ch in text:
        at(f, m.get(ch, ch)); f += 10
    at(f, "enter")
at(577, "space")        # skip the welcome tour
at(647, "down")         # Browser -> Command Line
at(662, "enter")
typ(757, ".nbnget -s %s -p %s pt.bin" % (sys.argv[2], sys.argv[3]))
out.write('on frame {{bf 3600}} do exit 0 end\n')
PY
        bf_jds "$W/keys.jds.in" "$W/keys.jds"
        rc=0
        JNEXT_CONFIG_DIR="$cfg" timeout --foreground --kill-after=5s 600s \
            "$JNEXT" --headless --machine next --rtc "$NEXTZXOS_RTC" \
                     --esp --esp-allow "$peer_ip" \
                     --log-level info,esp01=debug \
                     --script "$W/keys.jds" \
            >"$run_log" 2>&1 || rc=$?
        [[ $rc -eq 0 ]] || faults+=("the NextZXOS boot exited $rc")

        grep -aq 'AT <- "AT+CIPMODE=1"' "$run_log" \
            || faults+=("the guest never sent AT+CIPMODE=1 (esp01 log)")
        grep -aq 'AT+CIPSEND: entering passthrough' "$run_log" \
            || faults+=("the ESP never entered passthrough: AT+CIPMODE=1 or the bare AT+CIPSEND was refused")

        # What the peer was sent: the GET line, then status lines that all start
        # with '!' (the card's v0.2.0 writes "!1" or "!" in them: the first byte
        # is the status), at least five of them (one per block, the remainder
        # request, the final acknowledgement), and then the exit chatter. The
        # card's v0.2.0 sends its first `+++` glued to the last acknowledgement
        # (`!\r\n!\r\n+++`), which the firmware takes as data (a packet is `+++`
        # only when alone), then `AT+CIPMODE=0` as a packet of its own, also
        # data; it times out waiting for the OK, retries `+++` after its own
        # guard time, and that one escapes. The peer therefore sees the glued
        # `+++` and the `AT+CIPMODE=0`; the log assertions below check the escape.
        # A retry '<' or anything else fails the peer check.
        rx_check=$(python3 -I - "$peer_log" <<'PY'
import sys
data = b""
for line in open(sys.argv[1]):
    if line.startswith("RX "):
        data += bytes.fromhex(line[3:].strip())
head, _, rest = data.partition(b"\n")
lines = rest.split(b"\r\n")
status = []
for l in lines:
    if l.startswith(b"+++") or not l:
        break
    status.append(l)
ok = (head == b"GET pt.bin" and len(status) >= 5 and all(l[:1] == b"!" for l in status))
print("ok" if ok else "bad %r" % data)
PY
)
        [[ "$rx_check" == ok ]] \
            || faults+=("the peer was sent ${rx_check#bad }, expected GET pt.bin and at least five '!' status lines, no retry")
        # The real client leaves passthrough (its retried +++ escapes) and then
        # runs its exit commands as commands: CIPMODE=0, then CIPCLOSE.
        grep -aq '+++ - leaving passthrough' "$run_log" \
            || faults+=("nbnget never left passthrough: no '+++ - leaving passthrough' in the esp01 log")
        grep -aq 'AT <- "AT+CIPCLOSE"' "$run_log" \
            || faults+=("nbnget never ran AT+CIPCLOSE after leaving passthrough")
        grep -aq 'peer: transfer complete' "$peer_log" \
            || faults+=("the peer never saw the final acknowledgement")

        # THE assertion: the file read back out of the card clone.
        read -r _ want_hash <"$manifest"
        got=""
        for cand in pt.bin nextzxos/pt.bin dot/pt.bin tmp/pt.bin; do
            if "$sdfile" get "$sd_image" "$cand" "$W/got.bin" >"$W/get.log" 2>&1 && [[ -s "$W/got.bin" ]]; then
                got=$cand; break
            fi
        done
        if [[ -z "$got" ]]; then
            faults+=("pt.bin never arrived on the card clone")
        else
            got_hash=$(sha256sum "$W/got.bin" | cut -d' ' -f1)
            [[ "$got_hash" == "$want_hash" ]] \
                || faults+=("$got is CORRUPT: sha256 $got_hash, expected $want_hash")
        fi
    fi

    # The peer's whole life: this kill, on every path out. No trap (GH #153).
    if [[ -n "$peer_pid" ]]; then
        kill "$peer_pid" 2>/dev/null || true
        wait "$peer_pid" 2>/dev/null || true
    fi

    if [[ -n "$settled" ]]; then
        :   # skip_row / fail_row already reported
    elif [[ ${#faults[@]} -eq 0 ]]; then
        pass_row " (.nbnget downloaded 12411 bytes through AT+CIPMODE=1 passthrough, byte-identical)"
    else
        fail_row " (${#faults[@]} fault(s) running .nbnget through passthrough)"
        printf '      %s\n' "${faults[@]}"
        echo "      --- peer log ---"; sed -n '1,40s/^/      | /p' "$peer_log"
        echo "      --- esp01 lines ---"; grep -a -m 40 "esp01\|AT <-\|passthrough" "$run_log" | sed 's/^/      | /'
    fi
    fi
fi

[[ "${BASH_SOURCE[0]}" != "$0" ]] || standalone_summary
