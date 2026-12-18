#!/usr/bin/env bash
# One functional test of the regression suite. Sourced by regression.sh (the
# driver); also directly executable: the lib then self-initializes and
# standalone_summary prints the totals.
# shellcheck source=test/00regression/test-functions.inc
set -euo pipefail
source "$(dirname "${BASH_SOURCE[0]}")/../test-functions.inc"
source "$(dirname "${BASH_SOURCE[0]}")/../zxnddma-common.inc"

# zxnddma-compare-func (GH #630): the card's zxnddma_compare.asm, assembled at run time, run
# twice. It draws the same 16x2 ball field five ways (E-cmp:329-355) and the backgrounds of
# every band are identical (E-cmp:760-779). Band y starts at 32 and gains 44 per way
# (E-cmp:254, :298-300); the balls of way w sit at Layer 2 y = 32 + 44(w-1) + 10, x = 8, 301x32.
#   option on : have_zxnddma = 1, ways 1 (CPU LDIR), 3 (zxnDMA), 4 (zxnDDMA opaque) draw the SAME
#               pixels, 2 (CPU skip) and 5 (zxnDDMA transparent) the same as each other, and 4 != 2
#   option off: have_zxnddma = 0, way 4 and way 5 are not drawn (they print NOT ON THIS CORE),
#               way 3 (plain zxnDMA) still equals way 1
# Requirements: DDMA-G-02/03/05, P-01/04, X-01/04/06, D-01/02, K-01/02, R-01, S-03.
if want zxnddma-compare-func; then
    begin_func zxnddma-compare-func
    zc_w="$TMP_DIR/zdd-compare"
    zc_faults=()
    if ! zc_why=$(zdd_build zxnddma_compare "$zc_w"); then
        zc_faults+=("harness: $zc_why")
    else
        cat > "$zc_w/cmp.jds" <<'JDS'
var shot = 0
on frame when shot == 0 and mem[@band_y] == 252 do
    log "have_zxnddma=${mem[@have_zxnddma]}"
    screenshot "cmp.png"
    set shot = 1
end
on frame when shot >= 1 do set shot = shot + 1 end
on frame when shot >= 6 do exit 0 end
JDS
        zc_rc=0
        for zc_opt in on off; do
            zc_args=(); [[ $zc_opt == on ]] && zc_args=(--experimental-core-30303)
            rm -f "$zc_w/cmp.png"
            zc_rc=0
            zdd_run zxnddma_compare "$zc_w" "$zc_w/cmp.jds" 4000 "${zc_args[@]}" || zc_rc=$?
            if [[ $zc_rc -ne 0 || ! -f "$zc_w/cmp.png" ]]; then
                zc_faults+=("$zc_opt: exit $zc_rc or no screenshot: $(tail -n 3 "$zc_w/zxnddma_compare.run.log" | tr '\n' ' ')")
                continue
            fi
            cp "$zc_w/cmp.png" "$zc_w/cmp-$zc_opt.png"
            zc_img="$zc_w/cmp-$zc_opt.png"
            [[ "$(zdd_size "$zc_img")" == 640x512 ]] || { zc_faults+=("$zc_opt: screenshot is $(zdd_size "$zc_img"), not 640x512"); continue; }
            zc_have=$(sed -n 's/.*have_zxnddma=\([0-9]*\).*/\1/p' "$zc_w/zxnddma_compare.run.log" | head -n1)
            for zc_way in 1 2 3 4 5; do
                zdd_crop "$zc_img" 8 $(( 32 + 44 * (zc_way - 1) + 10 )) 301 32 "$zc_w/$zc_opt-w$zc_way.png"
            done
            ae() { zdd_ae "$zc_w/$zc_opt-w$1.png" "$zc_w/$zc_opt-w$2.png"; }
            if [[ $zc_opt == on ]]; then
                [[ "$zc_have" == 1 ]] || zc_faults+=("on: have_zxnddma='$zc_have', want 1")
                [[ "$(ae 4 1)" == 0 ]] || zc_faults+=("on: way 4 (zxnDDMA opaque) differs from way 1 (CPU): $(ae 4 1) px")
                [[ "$(ae 5 2)" == 0 ]] || zc_faults+=("on: way 5 (zxnDDMA transparent) differs from way 2 (CPU skip): $(ae 5 2) px")
                [[ "$(ae 3 1)" == 0 ]] || zc_faults+=("on: way 3 (zxnDMA) differs from way 1: $(ae 3 1) px")
                [[ "$(ae 4 2)" =~ ^[1-9][0-9]*$ ]] || zc_faults+=("on: way 4 equals way 2: the transparent variant is not told from the opaque one")
            else
                [[ "$zc_have" == 0 ]] || zc_faults+=("off: have_zxnddma='$zc_have', want 0")
                [[ "$(ae 4 5)" == 0 ]] || zc_faults+=("off: ways 4 and 5 differ ($(ae 4 5) px): not both left undrawn")
                [[ "$(ae 4 1)" =~ ^[1-9][0-9]*$ ]] || zc_faults+=("off: way 4 equals way 1: the zxnDDMA drew without the option")
                [[ "$(ae 3 1)" == 0 ]] || zc_faults+=("off: way 3 (plain zxnDMA) differs from way 1: $(ae 3 1) px")
            fi
        done
    fi
    if [[ ${#zc_faults[@]} -eq 0 ]]; then
        pass_row " (option on: zxnDDMA ways equal the CPU's, have=1; option off: have=0, ways 4/5 undrawn, way 3 unchanged)"
    else
        fail_row " (${zc_faults[*]})"
    fi
fi

[[ "${BASH_SOURCE[0]}" != "$0" ]] || standalone_summary
