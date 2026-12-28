#!/usr/bin/env bash
# One functional test of the regression suite. Sourced by regression.sh (the
# driver); also directly executable: the lib then self-initializes and
# standalone_summary prints the totals.
# shellcheck source=test/00regression/test-functions.inc
set -euo pipefail
source "$(dirname "${BASH_SOURCE[0]}")/../test-functions.inc"

# board-boot-func (GH #656): NextZXOS boots on an emulated issue 4 and issue 5 board as it does on
# issue 2. The boot-nextzxos-menu screenshot row's own arguments (space at bf 577, shot at bf 627),
# the run's card clone, plus --board and a script that logs NR 0x0F: 0x02 and 0x03 (the board issue),
# and both menus are pixel-identical to the existing reference img/boot-nextzxos-menu-reference.png,
# which is never regenerated for this.
if want board-boot-func; then
    begin_func board-boot-func
    bb_w="$TMP_DIR/board-boot"
    mkdir -p "$bb_w"
    bb_faults=()
    cat > "$bb_w/nr.jds" <<'JDS'
on frame 150 once do log "BOARDID ${nextreg[0x0F]:x2}" end
JDS
    for bb_case in issue4:02 issue5:03; do
        bb_board="${bb_case%:*}"
        bb_id="${bb_case#*:}"
        bb_rc=0
        ( cd "$bb_w" && LANG=C timeout --foreground --kill-after=5s 200s "$JNEXT" --headless --machine next \
            "${SD_CARD_ARGS[@]}" --board "$bb_board" --rtc "$NEXTZXOS_RTC" --script "$bb_w/nr.jds" \
            --delayed-keypress-frames "$(bf 577)" space \
            --delayed-screenshot "$bb_w/$bb_board.png" --delayed-screenshot-frames "$(bf 627)" \
            --delayed-automatic-exit-frames "$(bf 637)" >"$bb_w/$bb_board.log" 2>&1 ) || bb_rc=$?
        [[ $bb_rc -eq 0 ]] || bb_faults+=("$bb_board: exit $bb_rc: $(tail -n 3 "$bb_w/$bb_board.log" | tr '\n' ' ')")
        grep -qF "BOARDID $bb_id" "$bb_w/$bb_board.log" \
            || bb_faults+=("$bb_board: NR 0x0F '$(grep -m1 BOARDID "$bb_w/$bb_board.log" || echo not logged)', want $bb_id")
        if [[ -f "$bb_w/$bb_board.png" ]]; then
            bb_px=$(png_diff "$bb_w/$bb_board.png" "$PROJECT_DIR/test/00regression/img/boot-nextzxos-menu-reference.png")
            [[ "$bb_px" == "0" ]] || bb_faults+=("$bb_board: the NextZXOS menu differs from the reference by $bb_px pixels")
        else
            bb_faults+=("$bb_board: no menu screenshot")
        fi
    done
    if [[ ${#bb_faults[@]} -eq 0 ]]; then
        pass_row " (issue4/issue5: NR 0x0F = 0x02/0x03; both NextZXOS menus equal the reference)"
    else
        fail_row " (${bb_faults[*]})"
    fi
fi

[[ "${BASH_SOURCE[0]}" != "$0" ]] || standalone_summary
