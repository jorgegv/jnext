#!/usr/bin/env bash
# diag GH #642 (planner experiment, reverted): positive control for the
# raster-border prototype. Screenshots taken MID-LOAD must contain rows whose
# border is not one colour (impossible with the per-line model). Always passes;
# the counts are the information.
# shellcheck source=test/00regression/test-functions.inc
set -euo pipefail
source "$(dirname "${BASH_SOURCE[0]}")/../test-functions.inc"

if want diag-border-split-func; then
    begin_func diag-border-split-func
    dbs_out=""
    dbs_run() {   # tag machine file frame extra...
        local tag="$1" mach="$2" file="$3" frame="$4"; shift 4
        local png="$TMP_DIR/dbs_$tag.png"
        rm -f "$png"
        if ! timeout --foreground --kill-after=5s 300s "$JNEXT" \
                --headless --machine "$mach" "${SD_CARD_ARGS[@]}" "$@" \
                --load "$file" \
                --delayed-screenshot "$png" --delayed-screenshot-frames "$frame" \
                --delayed-automatic-exit-frames "$((frame + 2))" &>/dev/null; then
            dbs_out+=" $tag:run-failed"
            return
        fi
        local n
        n=$(python3 - "$png" <<'PY'
import struct, sys, zlib
data = open(sys.argv[1], "rb").read()
pos, idat = 8, b""
while pos < len(data):
    (length,) = struct.unpack_from(">I", data, pos)
    kind = data[pos + 4:pos + 8]; body = data[pos + 8:pos + 8 + length]; pos += 12 + length
    if kind == b"IHDR": w, h, depth, colour = struct.unpack_from(">IIBB", body)
    elif kind == b"IDAT": idat += body
    elif kind == b"IEND": break
bpp = 3 if colour == 2 else 4
raw = zlib.decompress(idat); stride = w * bpp
rows = []; prev = bytearray(stride); p = 0
for y in range(h):
    f = raw[p]; line = bytearray(raw[p + 1:p + 1 + stride]); p += 1 + stride
    for x in range(stride):
        a = line[x - bpp] if x >= bpp else 0; b = prev[x]; c = prev[x - bpp] if x >= bpp else 0
        if f == 1: line[x] = (line[x] + a) & 255
        elif f == 2: line[x] = (line[x] + b) & 255
        elif f == 3: line[x] = (line[x] + ((a + b) >> 1)) & 255
        elif f == 4:
            pp = a + b - c; pa, pb, pc = abs(pp - a), abs(pp - b), abs(pp - c)
            pr = a if pa <= pb and pa <= pc else (b if pb <= pc else c)
            line[x] = (line[x] + pr) & 255
    rows.append(bytes(line)); prev = line
def px(r, x): return rows[r][x * bpp:x * bpp + 3]
split = 0; bands = 0; last = None
for fy in range(0, h, 2):
    r = fy; fbrow = fy // 2
    cols = list(range(0, 64)) + list(range(576, 640)) if 32 <= fbrow < 224 else list(range(640))
    cs = {px(r, x) for x in cols}
    if len(cs) > 1: split += 1
    c0 = px(r, 0)
    if last is not None and c0 != last: bands += 1
    last = c0
print("%d/%d" % (split, bands))
PY
        ) || n="unreadable"
        dbs_out+=" $tag=$n"
    }
    dbs_run xev300 48k "$PROJECT_DIR/test/tzx/Xevious_ZX0_DeciLoad12k8.tzx" 300 --tape-realtime
    dbs_run xev700 48k "$PROJECT_DIR/test/tzx/Xevious_ZX0_DeciLoad12k8.tzx" 700 --tape-realtime
    dbs_run gap300 48k "$PROJECT_DIR/test/00regression/tap/slow_gap.tap" 300 --tape-realtime
    dbs_run gap900 48k "$PROJECT_DIR/test/00regression/tap/slow_gap.tap" 900 --tape-realtime
    dbs_run gap2600 48k "$PROJECT_DIR/test/00regression/tap/slow_gap.tap" 2600 --tape-realtime
    dbs_run beep120 48k "$PROJECT_DIR/test/00regression/tap/beeper_demo.tap" 120 --tape-realtime
    dbs_run xevend 48k "$PROJECT_DIR/test/tzx/Xevious_ZX0_DeciLoad12k8.tzx" 1300 --tape-realtime
    pass_row " (rows-with-split/colour-changes-at-col0:$dbs_out)"
fi
