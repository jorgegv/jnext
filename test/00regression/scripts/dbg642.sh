#!/usr/bin/env bash
set -euo pipefail
source "$(dirname "${BASH_SOURCE[0]}")/../test-functions.inc"
if want dbg642; then
    begin_func dbg642
    out=$(LANG=C timeout --foreground --kill-after=5s 120s "$JNEXT" --headless --machine next \
        "${SD_CARD_ARGS[@]}" --load "$PROJECT_DIR/test/00regression/nex/border_raster.nex" \
        --script "$PROJECT_DIR/test/scripts/dsl/dbg642.jds" --delayed-automatic-exit-frames 900 2>&1) || true
    echo "DBGBEGIN"; echo "$out" | grep -E "^.*(F [0-9]+ |W n|BW n|SCRIPT|error)" | head -150; echo "DBGEND"
    pass_row " (dbg)"
fi
[[ "${BASH_SOURCE[0]}" != "$0" ]] || standalone_summary
