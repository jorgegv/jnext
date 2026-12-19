#!/usr/bin/env bash
# One functional test of the regression suite. Sourced by regression.sh (the
# driver); also directly executable — the lib then self-initializes and
# standalone_summary prints the totals.
# shellcheck source=test/00regression/test-functions.inc
set -euo pipefail
source "$(dirname "${BASH_SOURCE[0]}")/../test-functions.inc"

# GH #636 — the +3 wait phase measurement program (demo/p3_wait_phase) run in
# jnext: test/scripts/p3_wait_phase.jds pins the 16 e* values jnext's current
# model gives (the T1 placement), D = 7 on every row, and the +3 I/O row equal
# to the +3 read row. The values are jnext's, not the hardware's: the same
# program on a real Next is the measurement the issue waits for.
if want p3-wait-phase-func; then
    begin_func p3-wait-phase-func
    out=$(LANG=C timeout --foreground --kill-after=5s 300s "$JNEXT" --headless --machine next \
        "${SD_CARD_ARGS[@]}" --load "$PROJECT_DIR/test/00regression/nex/p3_wait_phase.nex" \
        --map "$PROJECT_DIR/test/00regression/nex/p3_wait_phase.map" \
        --script "$PROJECT_DIR/test/scripts/p3_wait_phase.jds" \
        --delayed-automatic-exit-frames 12000 2>&1) && rc=0 || rc=$?
    # WIP-SHOT (removed before the final commit): the reference screenshot, as base64 in the log
    LANG=C timeout --foreground --kill-after=5s 120s "$JNEXT" --headless "${SD_CARD_ARGS[@]}" --machine next \
        --delayed-screenshot "$TMP_DIR/p3shot.png" --delayed-screenshot-frames 1700 --delayed-automatic-exit 80 \
        --load "$PROJECT_DIR/test/00regression/nex/p3_wait_phase.nex" >/dev/null 2>&1 || true
    echo "WIPLOG $(grep -E 'RUN [12] frame|ESTAR|DRES|ASSERT' <<<"$out" | sed -e 's/^.*\] //' | tr '\n' ';')"
    echo "SHOTB64 $(base64 -w0 "$TMP_DIR/p3shot.png")"
    if [[ $rc -eq 0 ]] && grep -qF "PASS p3-wait-phase: 16 e* pinned, D = 7 on every row" <<<"$out"; then
        pass_row " (16 e* pinned, D = 7 on every row, +3 I/O unstretched)"
    else
        fail_row " (exit $rc: $(grep -E 'RUN |ESTAR|DRES|ASSERT|STOP|SCRIPT ERROR|never ran' <<<"$out" | tail -n 5 | tr '\n' ';'))"
    fi
fi

[[ "${BASH_SOURCE[0]}" != "$0" ]] || standalone_summary
