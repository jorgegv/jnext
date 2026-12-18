#!/usr/bin/env bash
# One functional test of the regression suite. Sourced by regression.sh (the
# driver); also directly executable: the lib then self-initializes and
# standalone_summary prints the totals.
# shellcheck source=test/00regression/test-functions.inc
set -euo pipefail
source "$(dirname "${BASH_SOURCE[0]}")/../test-functions.inc"
source "$(dirname "${BASH_SOURCE[0]}")/../zxnddma-common.inc"

# zxnddma-modes-func (GH #630): the card's zxnddma_modes.asm, assembled at run time, run with
# --experimental-core-30303. For each of the three Layer 2 modes (256x192 ROWS, 320x256 COLUMNS,
# 640x256 BYTES; E-mod:204-320) it draws a background, a panel, eight bars along the bottom
# (y = height - 24, each width/8 wide, 16 high) and six balls across the middle (ball width 16,
# 32 in 640x256, step = width * 3 / 2, first x = (width - (6 * step - width / 2)) / 2, y =
# height / 2 - 8), and re-enables Layer 2 (NextReg $69) when the picture is complete (E-mod:333).
# One screenshot per mode, on that write. Per mode: the 8 bars are 8 distinct colours, the panel is a
# colour of its own, a ball's body is not its transparent corner, and the corner shows the panel.
# Screenshot space: 320x256 -> (2x, 2y); 256x192 sits in the middle of it, +32,+32; 640x256 -> (x, 2y).
# Requirements: DDMA-X-03, X-04 (all three modes), K-01, K-04, L-01.
zm_map() {   # zm_map MODE X Y -> "sx sy"
    case $1 in
        0) echo "$(( 2 * ($2 + 32) )) $(( 2 * ($3 + 32) ))" ;;
        1) echo "$(( 2 * $2 )) $(( 2 * $3 ))" ;;
        2) echo "$2 $(( 2 * $3 ))" ;;
    esac
}
if want zxnddma-modes-func; then
    begin_func zxnddma-modes-func
    zm_w="$TMP_DIR/zdd-modes"
    zm_faults=()
    if ! zm_why=$(zdd_build zxnddma_modes "$zm_w"); then
        zm_faults+=("harness: $zm_why")
    else
        cat > "$zm_w/m.jds" <<'JDS'
var c = 0
var pend = 0
var w = 0
var d = 0
on nextreg 0x69 when VALUE == 0x80 do set pend = 1 set w = 0 end
on frame when pend == 1 do set w = w + 1 end
on frame when pend == 1 and w == 3 and c == 0 do screenshot "m0.png" end
on frame when pend == 1 and w == 3 and c == 1 do screenshot "m1.png" end
on frame when pend == 1 and w == 3 and c == 2 do screenshot "m2.png" end
on frame when pend == 1 and w == 3 do set pend = 0 set c = c + 1 end
on frame when c >= 3 do set d = d + 1 end
on frame when d >= 5 do exit 0 end
JDS
        zm_rc=0
        zdd_run zxnddma_modes "$zm_w" "$zm_w/m.jds" 3000 --experimental-core-30303 || zm_rc=$?
        [[ $zm_rc -eq 0 ]] || zm_faults+=("exit $zm_rc: $(tail -n 3 "$zm_w/zxnddma_modes.run.log" | tr '\n' ' ')")
        zm_dim=(256 320 640); zm_hgt=(192 256 256); zm_ballw=(16 16 32)
        for zm_m in 0 1 2; do
            zm_img="$zm_w/m$zm_m.png"
            if [[ ! -f "$zm_img" ]]; then zm_faults+=("mode $zm_m: no screenshot"); continue; fi
            [[ "$(zdd_size "$zm_img")" == 640x512 ]] || { zm_faults+=("mode $zm_m: screenshot is $(zdd_size "$zm_img"), not 640x512"); continue; }
            zm_W=${zm_dim[zm_m]}; zm_H=${zm_hgt[zm_m]}; zm_bw=${zm_ballw[zm_m]}
            zm_bars=()
            for zm_k in 0 1 2 3 4 5 6 7; do
                read -r zm_sx zm_sy < <(zm_map "$zm_m" $(( zm_k * zm_W / 8 + zm_W / 16 )) $(( zm_H - 16 )))
                zm_bars+=("$(zdd_rpx "$zm_img" "$zm_sx" "$zm_sy")")
            done
            zm_n=$(zdd_distinct "${zm_bars[@]}")
            [[ "$zm_n" == 8 ]] || zm_faults+=("mode $zm_m: the 8 bars show $zm_n colours (${zm_bars[*]})")
            read -r zm_sx zm_sy < <(zm_map "$zm_m" $(( zm_W / 2 )) 40); zm_panel=$(zdd_rpx "$zm_img" "$zm_sx" "$zm_sy")
            read -r zm_sx zm_sy < <(zm_map "$zm_m" 2 2); zm_bg=$(zdd_rpx "$zm_img" "$zm_sx" "$zm_sy")
            [[ "$zm_panel" != "$zm_bg" ]] || zm_faults+=("mode $zm_m: the panel ($zm_panel) is the background colour")
            zm_step=$(( zm_bw * 3 / 2 )); zm_x0=$(( (zm_W - (6 * zm_step - zm_bw / 2)) / 2 )); zm_by=$(( zm_H / 2 - 8 ))
            read -r zm_sx zm_sy < <(zm_map "$zm_m" $(( zm_x0 )) $(( zm_by ))); zm_corner=$(zdd_rpx "$zm_img" "$zm_sx" "$zm_sy")
            read -r zm_sx zm_sy < <(zm_map "$zm_m" $(( zm_x0 + zm_bw / 2 )) $(( zm_by + 8 ))); zm_body=$(zdd_rpx "$zm_img" "$zm_sx" "$zm_sy")
            [[ "$zm_corner" == "$zm_panel" ]] || zm_faults+=("mode $zm_m: the ball's corner is $zm_corner, the panel is $zm_panel")
            [[ "$zm_body" != "$zm_corner" ]] || zm_faults+=("mode $zm_m: the ball's centre equals its corner ($zm_body)")
        done
    fi
    if [[ ${#zm_faults[@]} -eq 0 ]]; then
        pass_row " (256x192, 320x256 and 640x256: bars, panel and transparent ball as the example draws them)"
    else
        fail_row " (${zm_faults[*]})"
    fi
fi

[[ "${BASH_SOURCE[0]}" != "$0" ]] || standalone_summary
