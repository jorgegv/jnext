#!/usr/bin/env bash
# One functional test of the regression suite. Sourced by regression.sh (the
# driver); also directly executable: the lib then self-initializes and
# standalone_summary prints the totals.
# shellcheck source=test/00regression/test-functions.inc
set -euo pipefail
source "$(dirname "${BASH_SOURCE[0]}")/../test-functions.inc"
source "$(dirname "${BASH_SOURCE[0]}")/../zxnddma-common.inc"

# zxnddma-examples-func (GH #630): the card's zxnddma_examples.asm, assembled at run time, run
# with --experimental-core-30303. `squares` is called after each of its four examples
# (E-ex:96-120); a screenshot is taken on each of the four calls. Geometry from E-ex:
#   1 fill (E-ex:159-182)        : the whole screen below y = 16 is ONE colour
#   2 boxes (E-ex:205-216)       : eight 40 px bars, all distinct; the grey box differs from the black one
#   3 balls, transparent         : the ball at x = 72, y = 30 (E-ex:290-311, 466-483) is over bar 1 ($F4)
#                                  and its corner byte $E3 leaves that bar showing; its centre is the
#                                  body colour $FC = bar 2; its rim byte $E0 = bar 0
#   4 hidden screen + 80K copy   : (160,245) and (310,128) are the dark blue, (160,236) and (300,128) the
#                                  green frame; (300,128) lies past the 64K boundary (E-ex:370-437)
# The NEX asks for core 3.02.21 (E-ex:486): the option reports 3.03.03, so the run logs no core warning.
# Requirements: DDMA-F-01..07, P-01/04/05, X-01..07/09, D-01..03, K-01/02, L-01, R-01, S-03.
if want zxnddma-examples-func; then
    begin_func zxnddma-examples-func
    ze_w="$TMP_DIR/zdd-examples"
    ze_faults=()
    if ! ze_why=$(zdd_build zxnddma_examples "$ze_w"); then
        ze_faults+=("harness: $ze_why")
    else
        cat > "$ze_w/ex.jds" <<'JDS'
var c = 0
var pend = 0
var w = 0
var d = 0
on execute @squares do set pend = 1 set w = 0 end
on frame when pend == 1 do set w = w + 1 end
on frame when pend == 1 and w == 3 and c == 0 do screenshot "ex1.png" end
on frame when pend == 1 and w == 3 and c == 1 do screenshot "ex2.png" end
on frame when pend == 1 and w == 3 and c == 2 do screenshot "ex3.png" end
on frame when pend == 1 and w == 3 and c == 3 do screenshot "ex4.png" end
on frame when pend == 1 and w == 3 do set pend = 0 set c = c + 1 end
on frame when c >= 4 do set d = d + 1 end
on frame when d >= 5 do exit 0 end
JDS
        ze_rc=0
        zdd_run zxnddma_examples "$ze_w" "$ze_w/ex.jds" 3000 --experimental-core-30303 || ze_rc=$?
        [[ $ze_rc -eq 0 ]] || ze_faults+=("exit $ze_rc: $(tail -n 3 "$ze_w/zxnddma_examples.run.log" | tr '\n' ' ')")
        ! grep -qi "asks for core" "$ze_w/zxnddma_examples.run.log" || ze_faults+=("the NEX core-version warning was logged under the option")
        for ze_i in 1 2 3 4; do
            if [[ ! -f "$ze_w/ex$ze_i.png" ]]; then ze_faults+=("no ex$ze_i.png"); continue; fi
            [[ "$(zdd_size "$ze_w/ex$ze_i.png")" == 640x512 ]] || ze_faults+=("ex$ze_i.png is $(zdd_size "$ze_w/ex$ze_i.png"), not 640x512")
        done
        if [[ ${#ze_faults[@]} -eq 0 ]]; then
            # 1: a fill
            zdd_crop "$ze_w/ex1.png" 60 60 250 190 "$ze_w/fill.png"
            ze_k=$(zdd_colours "$ze_w/fill.png")
            [[ "$ze_k" == 1 ]] || ze_faults+=("1: the filled screen has $ze_k colours, want 1")
            # $49 through the default Layer 2 palette (R=010 G=010 B=01, blue's low bit set): an unfilled bank is index 0, black.
            ze_fc=$(zdd_px "$ze_w/ex1.png" 100 100)
            [[ "$ze_fc" == 49496D ]] || ze_faults+=("1: the fill colour is $ze_fc, want 49496D (index \$49)")
            # 2: eight bars, two boxes
            ze_bars=()
            for ze_b in 0 1 2 3 4 5 6 7; do ze_bars+=("$(zdd_px "$ze_w/ex2.png" $(( 20 + 40 * ze_b )) 50)"); done
            ze_n=$(zdd_distinct "${ze_bars[@]}")
            [[ "$ze_n" == 8 ]] || ze_faults+=("2: the 8 bars show $ze_n colours (${ze_bars[*]}), want 8")
            ze_black=$(zdd_px "$ze_w/ex2.png" 70 70); ze_grey=$(zdd_px "$ze_w/ex2.png" 160 128)
            [[ "$ze_black" != "$ze_grey" ]] || ze_faults+=("2: the grey box ($ze_grey) is the black box's colour")
            [[ "$ze_black" != "${ze_bars[1]}" ]] || ze_faults+=("2: the black box ($ze_black) is a bar's colour")
            # 3: transparent balls
            ze_in3_bar1=$(zdd_px "$ze_w/ex3.png" 72 50)
            ze_corner=$(zdd_px "$ze_w/ex3.png" 72 30); ze_body=$(zdd_px "$ze_w/ex3.png" 80 38)
            ze_rim=$(zdd_px "$ze_w/ex3.png" 73 38); ze_bar2=$(zdd_px "$ze_w/ex3.png" 100 50); ze_bar0=$(zdd_px "$ze_w/ex3.png" 20 50)
            [[ "$ze_corner" == "$ze_in3_bar1" ]] || ze_faults+=("3: the ball's transparent corner is $ze_corner, bar 1 is $ze_in3_bar1")
            [[ "$ze_body" == "$ze_bar2" ]] || ze_faults+=("3: the ball's centre is $ze_body, want the body colour $ze_bar2")
            [[ "$ze_rim" == "$ze_bar0" ]] || ze_faults+=("3: the ball's rim is $ze_rim, want $ze_bar0; row y=38 x=70..77: $(for ze_x in 70 71 72 73 74 75 76 77; do printf '%s ' "$(zdd_px "$ze_w/ex3.png" $ze_x 38)"; done)")
            [[ "$ze_corner" != "$ze_body" ]] || ze_faults+=("3: corner equals centre: nothing was left transparent")
            # 4: hidden screen drawn, copied across the 64K boundary
            ze_blue=$(zdd_px "$ze_w/ex4.png" 160 245); ze_green=$(zdd_px "$ze_w/ex4.png" 160 236)
            ze_green2=$(zdd_px "$ze_w/ex4.png" 300 128); ze_blue2=$(zdd_px "$ze_w/ex4.png" 310 128)
            [[ "$ze_blue" == "$ze_blue2" && "$ze_green" == "$ze_green2" && "$ze_blue" != "$ze_green" ]] \
                || ze_faults+=("4: the copy is wrong: (160,245)=$ze_blue (310,128)=$ze_blue2 (160,236)=$ze_green (300,128)=$ze_green2")
            [[ "$ze_blue" != "$ze_black" && "$ze_blue" != "$ze_grey" ]] || ze_faults+=("4: the blue is a colour of example 2")
        fi
    fi
    if [[ ${#ze_faults[@]} -eq 0 ]]; then
        pass_row " (fill, boxes, transparent balls and the hidden-screen copy across 64K, all as the example documents)"
    else
        fail_row " (${ze_faults[*]})"
    fi
fi

[[ "${BASH_SOURCE[0]}" != "$0" ]] || standalone_summary
