#!/usr/bin/env bash
# One functional test of the regression suite. Sourced by regression.sh (the
# driver); also directly executable - the lib then self-initializes and
# standalone_summary prints the totals.
# shellcheck source=test/00regression/test-functions.inc
set -euo pipefail
source "$(dirname "${BASH_SOURCE[0]}")/../test-functions.inc"

# GH #631: --experimental-core-30303 must reach the machine. Emulator::init logs one info line when
# EmulatorConfig::experimental_core_30303 is set, so the line is the end-to-end witness of the whole
# path (option table -> main.cpp parse -> cfg -> init). Control run: the same command without the flag
# logs no such line. Deleting either main.cpp statement, or the log line, fails this row.
if want experimental-core-30303-func; then
    begin_func experimental-core-30303-func
    line="experimental core 3.03.03 mode"
    log_on="$TMP_DIR/xcore-on.log"; log_off="$TMP_DIR/xcore-off.log"
    rc_on=0; rc_off=0
    timeout --foreground --kill-after=5s 60s "$JNEXT" --headless --machine plus3 \
        --experimental-core-30303 --delayed-automatic-exit 1 >"$log_on" 2>&1 || rc_on=$?
    timeout --foreground --kill-after=5s 60s "$JNEXT" --headless --machine plus3 \
        --delayed-automatic-exit 1 >"$log_off" 2>&1 || rc_off=$?
    if [[ "$rc_on" -ne 0 || "$rc_off" -ne 0 ]]; then
        fail_row " (exit status with the flag $rc_on, without it $rc_off)"
    elif ! grep -q "$line" "$log_on"; then
        fail_row " (--experimental-core-30303: the init info line is missing, the option did not reach the machine)"
    elif grep -q "$line" "$log_off"; then
        fail_row " (control run without the flag logs the experimental-mode line)"
    else
        pass_row " (the flag logs the experimental-mode line at init, the control run does not)"
    fi
fi

[[ "${BASH_SOURCE[0]}" != "$0" ]] || standalone_summary
