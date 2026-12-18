#!/usr/bin/env bash
# One functional test of the regression suite. Sourced by regression.sh (the
# driver); also directly executable: the lib then self-initializes and
# standalone_summary prints the totals.
# shellcheck source=test/00regression/test-functions.inc
set -euo pipefail
source "$(dirname "${BASH_SOURCE[0]}")/../test-functions.inc"
source "$(dirname "${BASH_SOURCE[0]}")/../zxnddma-common.inc"

# zxnddma-demos-func (GH #630): a SMOKE row. The card's other six zxnDDMA programs (sprites, clip,
# lemmings, windows, scroll, scroller), assembled at run time, each run 300 frames under
# --experimental-core-30303: the run reaches its exit bound with status 0 (so the program did not hang
# the frame loop), logs no error, and the frame at 290 shows more than 4 colours. It proves "runs
# and draws", not pixel correctness: that is zxnddma-compare/examples/modes-func and the unit rows.
if want zxnddma-demos-func; then
    begin_func zxnddma-demos-func
    zs_w="$TMP_DIR/zdd-demos"
    zs_faults=()
    for zs_n in sprites clip lemmings windows scroll scroller; do
        zs_name="zxnddma_$zs_n"
        if ! zs_why=$(zdd_build "$zs_name" "$zs_w/$zs_n"); then zs_faults+=("$zs_n: $zs_why"); continue; fi
        : > "$zs_w/$zs_n/none.jds"
        zs_rc=0
        zdd_run "$zs_name" "$zs_w/$zs_n" "$zs_w/$zs_n/none.jds" 300 --experimental-core-30303 \
            --delayed-screenshot "$zs_w/$zs_n/end.png" --delayed-screenshot-frames 290 || zs_rc=$?
        [[ $zs_rc -eq 0 ]] || { zs_faults+=("$zs_n: exit $zs_rc: $(tail -n 2 "$zs_w/$zs_n/$zs_name.run.log" | tr '\n' ' ')"); continue; }
        grep -q "\[error\]" "$zs_w/$zs_n/$zs_name.run.log" && zs_faults+=("$zs_n: an error was logged: $(grep -m1 '\[error\]' "$zs_w/$zs_n/$zs_name.run.log")")
        if [[ -f "$zs_w/$zs_n/end.png" ]]; then
            zs_k=$(zdd_colours "$zs_w/$zs_n/end.png")
            [[ "$zs_k" -gt 4 ]] || zs_faults+=("$zs_n: the final frame has only $zs_k colours")
        else
            zs_faults+=("$zs_n: no screenshot")
        fi
    done
    if [[ ${#zs_faults[@]} -eq 0 ]]; then
        pass_row " (sprites, clip, lemmings, windows, scroll and scroller run 300 frames and draw)"
    else
        fail_row " (${zs_faults[*]})"
    fi
fi

[[ "${BASH_SOURCE[0]}" != "$0" ]] || standalone_summary
