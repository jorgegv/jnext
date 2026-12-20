#!/usr/bin/env python3
"""Provenance check of a border-raster-* reference (GH #642): is the picture the one the
demo's schedule makes when each port 0xFE write shows from the cell (Pentagon: pixel)
the ULA samples after it?

    python3 -I test/00regression/border-raster-provenance.py <machine> <png>
    machine: 48k | 128k | pentagon | next28

demo/border_raster writes port 0xFE every 12 T-states: OUT (C),r for r in A B D E H L
(colours 1..6, in rotation), 60 to a loop turn plus 18 T-states of loop overhead (94 turns
a frame; at 28 MHz 7 x 94, 29 T-states more per outer turn). The first write is at an unknown
instant t0 after the frame start (interrupt response, the HALT's phase): the script tries every
t0 and accepts the picture only when ONE t0 reproduces the border of every row the model can
place, exactly, with a one-to-one map between colour numbers and picture colours. A picture
that painted flat bands per line (the model before GH #642) cannot match: within one row it
has one colour.

The model is the VHDL rule, written again here (zxula.vhd:368-380, :421-431, :443-448;
zxnext.vhd:3587-3605): a write at master cycle W reaches the ULA at W + D, D = max(P/2, 1),
P = master cycles per CPU clock, and shows from the first cell whose sample instant
S_j = 4*(c_min_hactive - 31) + 2 + 32*j satisfies W + D < S_j (Pentagon: every column c,
S_c = ... + 2*c). Rows checked: the top border rows (no contention before the display);
on Pentagon and at 28 MHz, where nothing delays the CPU, every row.
"""
import bisect
import struct
import sys
import zlib

# name: (master cycles per line, c_min_hactive, vblank_top, pentagon, P, left strip px (7 MHz), top strip rows, fb rows total)
MACHINES = {
    '48k':      (1792, 128, 32, False, 8, 16, 16),
    '128k':     (1824, 136, 32, False, 8, 16, 16),
    'pentagon': (1792, 128, 48, True,  8, 20, 24),
    'next28':   (1824, 136, 32, False, 1, 16, 16),
}
OUTS_PER_TURN, TURN_T, TURNS, OUTER = 60, 18, 94, 7
# At 28 MHz the CPU model charges an OUT (C),r 14 master cycles (12 T-states and 2 of I/O wait), the loop
# overhead after the 60th OUT 23 more than a plain OUT, and 90 turns an outer turn; what the outer turn
# (dec iyh, jp nz, ld ixh) costs is not known here and is searched.
N28_OUT, N28_GAP, N28_TURNS = 14, 23, 90


def read_png(path):
    data = open(path, 'rb').read()
    assert data[:8] == b'\x89PNG\r\n\x1a\n', 'not a PNG'
    pos, idat, w = 8, b'', None
    while pos < len(data):
        n, typ = struct.unpack('>I4s', data[pos:pos + 8])
        body = data[pos + 8:pos + 8 + n]
        pos += 12 + n
        if typ == b'IHDR':
            w, h, depth, ctype, _, _, inter = struct.unpack('>IIBBBBB', body)
            assert depth == 8 and ctype in (2, 6) and inter == 0, 'unsupported PNG'
            bpp = 3 if ctype == 2 else 4
        elif typ == b'IDAT':
            idat += body
    raw = zlib.decompress(idat)
    stride = w * bpp
    rows, prev = [], bytearray(stride)
    for y in range(h):
        f = raw[y * (stride + 1)]
        line = bytearray(raw[y * (stride + 1) + 1:(y + 1) * (stride + 1)])
        for i in range(stride):
            a = line[i - bpp] if i >= bpp else 0
            b = prev[i]
            c = prev[i - bpp] if i >= bpp else 0
            if f == 1:
                line[i] = (line[i] + a) & 255
            elif f == 2:
                line[i] = (line[i] + b) & 255
            elif f == 3:
                line[i] = (line[i] + ((a + b) >> 1)) & 255
            elif f == 4:
                p = a + b - c
                pa, pb, pc = abs(p - a), abs(p - b), abs(p - c)
                pr = a if pa <= pb and pa <= pc else (b if pb <= pc else c)
                line[i] = (line[i] + pr) & 255
        rows.append(bytes(line))
        prev = line
    return w, h, bpp, rows


def model_writes(machine, t0, last_row, outer_extra=0):
    """The writes of the schedule from t0 on, placed: (keys, colours), keys = row*1000 + x + 500
    in time order, up to fb row last_row; the initial colour is the previous frame's last."""
    cpl, mh, vt, pent, P, _, _ = MACHINES[machine]
    D = max(P // 2, 1)
    base = 4 * (mh - 31) + 2
    n28 = machine == 'next28'
    n = OUTS_PER_TURN * (N28_TURNS * OUTER if n28 else TURNS)
    keys, cols = [], []
    for i in range(n):
        turns = i // OUTS_PER_TURN
        if n28:
            w = t0 + N28_OUT * i + N28_GAP * turns + outer_extra * (turns // N28_TURNS)
        else:
            w = t0 + P * (12 * i + TURN_T * turns)
        line, off = divmod(w + D, cpl)
        row = line - vt
        if row > last_row:
            break
        x = (off - base) // 2 + 1 if pent else 16 * ((off - base) // 32 + 1)
        keys.append(row * 1000 + x + 500)
        cols.append((i % 6) + 1)
    return keys, cols, ((n - 1) % 6) + 1


def colour_at(model, row, x):
    keys, cols, init = model
    k = bisect.bisect_right(keys, row * 1000 + x + 500)
    return cols[k - 1] if k else init


def main():
    if len(sys.argv) != 3 or sys.argv[1] not in MACHINES:
        sys.exit(__doc__)
    machine, path = sys.argv[1], sys.argv[2]
    cpl, mh, vt, pent, P, left, top = MACHINES[machine]
    w, h, bpp, rows = read_png(path)
    full = (w == 640 + 2 * (left + (24 if left == 16 else 20)))
    if full:
        ox, oy = 2 * left, top           # column offset of fb column 0, rows above fb row 0
    else:
        ox, oy = 0, 0
    nrows = (h // 2)
    # fb rows to check
    all_rows = pent or machine == 'next28'
    first = -oy if full else 0
    last = (nrows - oy - 1) if all_rows else 31
    last = min(last, nrows - oy - 1)
    # colour columns to check: cell starts (Pentagon: every column) over the shown columns
    cols = range(-ox, w - ox) if pent else range(-ox - (-ox) % 16, w - ox, 16)
    cols = [c for c in cols if 0 <= c + ox < w]

    def rgb(row, c):
        y = (row + oy) * 2
        px = rows[y][(c + ox) * bpp:(c + ox) * bpp + 3]
        return bytes(px)

    # the part of each row the model owns: border columns only (display rows: the strips)
    def border_col(row, c):
        return not (32 <= row < 224 and 64 <= c < 576)

    def fits(t0, rlo, rhi, ox_=0):
        model = model_writes(machine, t0, rhi, ox_)
        mp, pm = {}, {}
        for row in range(rlo, rhi + 1):
            for c in cols:
                if not border_col(row, c):
                    continue
                idx = colour_at(model, row, c)
                col = rgb(row, c)
                if mp.setdefault(idx, col) != col or pm.setdefault(col, idx) != idx:
                    return None
        return mp

    best = []
    stage1_last = min(last, 8 if machine == 'next28' else 31)   # next28: before the first outer turn (row 10)
    for t0 in range(0, 2 * cpl):
        if fits(t0, first, stage1_last) is not None:
            for oe in (range(20, 50) if machine == 'next28' else (0,)):
                m = fits(t0, first, last, oe)
                if m is not None:
                    best.append((t0, m))
                    if machine == 'next28':
                        print('t0 %d outer_extra %d' % (t0, oe))
                    break
    if len(best) == 0:
        print('NO MATCH: no t0 reproduces rows %d..%d of %s' % (first, last, path))
        sys.exit(1)
    # the same picture can come from t0 values that place every write in the same cells
    # (t0 steps of one master cycle): report the range
    print('%s: MATCH rows %d..%d, t0 = %d..%d master cycles (%d candidates), colours %s' % (
        path, first, last, best[0][0], best[-1][0], len(best),
        {k: v.hex() for k, v in sorted(best[0][1].items())}))
    # a picture of flat bands would also be matched by a trivial model only if every row were one colour
    multi = 0
    for row in range(first, last + 1):
        seen = {rgb(row, c) for c in cols if border_col(row, c)}
        multi += len(seen) > 1
    print('rows with more than one border colour: %d of %d' % (multi, last - first + 1))
    if multi == 0:
        print('FAIL: every row is one colour (a per-line border)')
        sys.exit(1)


main()
