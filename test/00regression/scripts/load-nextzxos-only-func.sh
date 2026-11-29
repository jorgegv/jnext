#!/usr/bin/env bash
# One functional test of the regression suite. Sourced by regression.sh (the
# driver); also directly executable — the lib then self-initializes and
# standalone_summary prints the totals.
# shellcheck source=test/00regression/test-functions.inc
set -euo pipefail
source "$(dirname "${BASH_SOURCE[0]}")/../test-functions.inc"

# GH #587 - what JNEXT says when asked to load something only NextZXOS can start.
#
# Oracle: the owner's rule (2026-11-29): JNEXT points the user at File > SD Card
# File Manager / --sdcard-file-add and the NextZXOS Browser, and never writes to
# the user's SD card by itself. So, from the command line:
#   (a) a NextBASIC `.bas` is refused with exit 1, before the machine starts;
#   (b) a zip holding a `.bas` and no program JNEXT loads is refused the same way,
#       naming the member;
#   (c) a tape in a zip that also holds other files LOADS as before and the log
#       says it loaded alone, counting the files and naming where they would go.
# And in all three the card's size and mtime are the same afterwards.
#
# The fixtures are generated (a +3DOS-headed `.bas`, two zips, a `.TAP` holding
# `10 OUT 85,199`): nothing of any game is involved.
if want load-nextzxos-only-func; then
    begin_func load-nextzxos-only-func

    faults=()
    if ! command -v python3 &>/dev/null; then
        fail_row " (python3 is needed to generate the fixtures)"
    else
    W="$TMP_DIR/nextzxos-only"
    mkdir -p "$W"
    python3 - "$W" <<'PY'
import struct, sys, zipfile
out = sys.argv[1]

# a +3DOS-headed NextBASIC program: 10 REM
body = b"\x00\x0a" + struct.pack("<H", 2) + b"\xea\x0d"
hdr = bytearray(128)
hdr[0:8] = b"PLUS3DOS"
hdr[8] = 0x1A
hdr[9] = 1
struct.pack_into("<I", hdr, 11, 128 + len(body))
hdr[15] = 0
struct.pack_into("<HHH", hdr, 16, len(body), 10, len(body))
hdr[127] = sum(hdr[:127]) & 0xFF
bas = bytes(hdr) + body
open(out + "/g.bas", "wb").write(bas)

def num(n):
    return b"\x0e\x00\x00" + bytes([n & 0xFF, (n >> 8) & 0xFF]) + b"\x00"
line = b"\xdf" + b"85" + num(85) + b"," + b"199" + num(199) + b"\x0d"
prog = b"\x00\x0a" + struct.pack("<H", len(line)) + line
h = bytearray(b"\x00\x00" + b"gh587".ljust(10).encode()[:10])
h += struct.pack("<H", len(prog)) + struct.pack("<H", 10) + struct.pack("<H", len(prog))
c = 0
for b in h:
    c ^= b
h.append(c)
d = bytearray(b"\xff") + prog
c = 0
for b in d:
    c ^= b
d.append(c)
tap = struct.pack("<H", len(h)) + bytes(h) + struct.pack("<H", len(d)) + bytes(d)

with zipfile.ZipFile(out + "/g.zip", "w") as z:
    z.writestr("G/g.bas", bas)
    z.writestr("G/data/a.bin", b"\x01\x02\x03")
with zipfile.ZipFile(out + "/t.zip", "w") as z:
    z.writestr("T/t.tap", tap)
    z.writestr("T/data.bin", b"\x01\x02\x03")
    z.writestr("T/more.bin", b"\x04")
PY
    for f in g.bas g.zip t.zip; do
        [[ -s "$W/$f" ]] || faults+=("fixture $f not generated")
    done

    card_id() { stat -c '%s:%Y' "${SD_CARD_IMAGE:-$RUN_DIR/sdcard/${SD_CARD_NAME}}" 2>/dev/null || echo absent; }
    run_load() {   # run_load <log> <jnext args...> ; prints the exit status
        local log=$1 rc=0
        shift
        timeout --foreground --kill-after=5s 120s "$JNEXT" --headless "${SD_CARD_ARGS[@]}" "$@" \
            >"$log" 2>&1 || rc=$?
        echo "$rc"
    }

    if [[ ${#faults[@]} -eq 0 ]]; then
        before=$(card_id)
        rc=$(run_load "$W/a.log" --machine next --load "$W/g.bas" --delayed-automatic-exit 2)
        [[ "$rc" -eq 1 ]] || faults+=("(a) a lone .bas exited $rc, expected 1")
        grep -q "g.bas is a NextBASIC program, which only NextZXOS can start" "$W/a.log" \
            || faults+=("(a) the refusal does not say g.bas is a NextBASIC program only NextZXOS starts")
        grep -q "File > SD Card File Manager, or --sdcard-file-add" "$W/a.log" \
            || faults+=("(a) the refusal does not name the file manager and --sdcard-file-add")
        grep -q "unsupported file extension" "$W/a.log" \
            && faults+=("(a) the old 'unsupported file extension' text is still printed")

        rc=$(run_load "$W/b.log" --machine next --load "$W/g.zip" --delayed-automatic-exit 2)
        [[ "$rc" -eq 1 ]] || faults+=("(b) a zip holding a .bas exited $rc, expected 1")
        grep -q "holds the NextBASIC program G/g.bas, which only NextZXOS can start" "$W/b.log" \
            || faults+=("(b) the refusal does not name G/g.bas as a NextBASIC program only NextZXOS starts")
        grep -q "holds no program" "$W/b.log" \
            && faults+=("(b) the generic member-list refusal is still printed")

        rc=$(run_load "$W/c.log" --machine 48k --load "$W/t.zip" \
                 --magic-port 0x0055 --magic-port-mode dec --delayed-automatic-exit-frames 1500)
        [[ "$rc" -eq 0 ]] || faults+=("(c) the tape zip exited $rc, expected 0")
        n=$(grep -cx 199 "$W/c.log" || true)
        [[ "$n" -eq 1 ]] || faults+=("(c) the tape produced $n magic-port tokens, expected 1 (it must still load and run)")
        grep -q "loaded T/t.tap alone; the archive holds 2 other files beside it (T/data.bin, T/more.bin)" "$W/c.log" \
            || faults+=("(c) the log has no 'loaded T/t.tap alone; the archive holds 2 other files' notice")
        grep -q "File > SD Card File Manager, or --sdcard-file-add" "$W/c.log" \
            || faults+=("(c) the notice does not name the file manager and --sdcard-file-add")

        [[ "$(card_id)" == "$before" ]] || faults+=("the card's size or mtime changed ($before -> $(card_id)): a load must never write to it")
    fi

    if [[ ${#faults[@]} -eq 0 ]]; then
        pass_row " (a .bas and a .bas zip are refused with the NextZXOS route; a tape zip loads and says what it left behind; the card is untouched)"
    else
        fail_row " (${#faults[@]} fault(s) loading something only NextZXOS can start)"
        printf '      %s\n' "${faults[@]}"
        for f in a b c; do
            [[ -f "$W/$f.log" ]] && show_output "jnext $f" "$(tail -4 "$W/$f.log")"
        done
    fi
    fi
fi

[[ "${BASH_SOURCE[0]}" != "$0" ]] || standalone_summary
