#!/usr/bin/env bash
# One functional test of the regression suite. Sourced by regression.sh (the
# driver); also directly executable: the lib then self-initializes and
# standalone_summary prints the totals.
# shellcheck source=test/00regression/test-functions.inc
set -euo pipefail
source "$(dirname "${BASH_SOURCE[0]}")/../test-functions.inc"

# core30303-boot-func (GH #630): NextZXOS boots under --experimental-core-30303 exactly as it does
# without it. The boot-nextzxos-menu screenshot row's own arguments (space at bf 577, shot at bf 627),
# the run's card clone, plus the option and a script that logs NR 0x01 and NR 0x0E: they read 0x33 and
# 0x03 (core 3.03.03; 3.02.03 without the option), and the menu is pixel-identical to the existing
# reference img/boot-nextzxos-menu-reference.png, which is never regenerated for this.
if want core30303-boot-func; then
    begin_func core30303-boot-func
    cb_w="$TMP_DIR/core30303"
    mkdir -p "$cb_w"
    cb_faults=()
    cat > "$cb_w/nr.jds" <<'JDS'
on frame 150 once do log "NRVERSION ${nextreg[0x01]:x2} ${nextreg[0x0E]:x2}" end
JDS
    cb_rc=0
    ( cd "$cb_w" && LANG=C timeout --foreground --kill-after=5s 200s "$JNEXT" --headless --machine next \
        "${SD_CARD_ARGS[@]}" --experimental-core-30303 --rtc "$NEXTZXOS_RTC" --script "$cb_w/nr.jds" \
        --delayed-keypress-frames "$(bf 577)" space \
        --delayed-screenshot "$cb_w/menu.png" --delayed-screenshot-frames "$(bf 627)" \
        --delayed-automatic-exit-frames "$(bf 637)" >"$cb_w/run.log" 2>&1 ) || cb_rc=$?
    [[ $cb_rc -eq 0 ]] || cb_faults+=("exit $cb_rc: $(tail -n 3 "$cb_w/run.log" | tr '\n' ' ')")
    grep -qF "NRVERSION 33 03" "$cb_w/run.log" \
        || cb_faults+=("NR 0x01/0x0E: '$(grep -m1 NRVERSION "$cb_w/run.log" || echo not logged)', want 33 03")
    if [[ -f "$cb_w/menu.png" ]]; then
        cb_px=$(png_diff "$cb_w/menu.png" "$PROJECT_DIR/test/00regression/img/boot-nextzxos-menu-reference.png")
        [[ "$cb_px" == "0" ]] || cb_faults+=("the NextZXOS menu differs from the reference by $cb_px pixels")
    else
        cb_faults+=("no menu screenshot")
    fi
    if [[ ${#cb_faults[@]} -eq 0 ]]; then
        pass_row " (NR 0x01/0x0E = 0x33/0x03; the NextZXOS menu equals the reference)"
    else
        fail_row " (${cb_faults[*]})"
    fi
fi

[[ "${BASH_SOURCE[0]}" != "$0" ]] || standalone_summary
