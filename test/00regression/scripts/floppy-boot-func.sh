#!/usr/bin/env bash
# One functional test of the regression suite. Sourced by regression.sh (the
# driver); also directly executable - the lib then self-initializes and
# standalone_summary prints the totals.
# shellcheck source=test/00regression/test-functions.inc
set -euo pipefail
source "$(dirname "${BASH_SOURCE[0]}")/../test-functions.inc"

# floppy-boot-func (GH #657): the +3 ROM finds the floppy controller on the issue 5 board's
# expansion bus and starts a disk. The disk is made here (test/tools/plus3_disk.py): its boot
# sector, our own code, writes "FLOPPY-BOOT OK" to the magic port. --load inserts it in drive A
# and presses ENTER on the +3 menu's "Loader". The control: the same command without --floppy
# must fail and print nothing from the disk.
if want floppy-boot-func; then
    begin_func floppy-boot-func
    fb_dsk="$TMP_DIR/boot.dsk"
    python3 -I "$PROJECT_DIR/test/tools/plus3_disk.py" boot "$fb_dsk"
    fb_faults=()
    fb_run() { # LOG ARGS...
        local log="$1"; shift
        timeout --foreground --kill-after=5s 60s "$JNEXT" --headless --machine plus3 --board issue5 \
            "${SD_CARD_ARGS[@]}" --rewind-buffer-size 0 --magic-port 0xCAFE --magic-port-mode line \
            "$@" --load "$fb_dsk" --delayed-automatic-exit-frames 600 >"$log" 2>&1
    }
    fb_run "$TMP_DIR/fb-on.log" --floppy || fb_faults+=("the run with --floppy failed")
    grep -qxF "FLOPPY-BOOT OK" "$TMP_DIR/fb-on.log" || fb_faults+=("the disk's boot sector did not run")
    fb_rc=0
    fb_run "$TMP_DIR/fb-off.log" || fb_rc=$?
    [[ "$fb_rc" -eq 1 ]] || fb_faults+=("without --floppy the exit status is $fb_rc, want 1")
    ! grep -qF "FLOPPY-BOOT" "$TMP_DIR/fb-off.log" || fb_faults+=("without --floppy the disk ran")
    grep -qF -- "--board issue5 --floppy" "$TMP_DIR/fb-off.log" \
        || fb_faults+=("without --floppy the message does not say what to choose")
    if [[ ${#fb_faults[@]} -eq 0 ]]; then
        pass_row " (the +3 ROM starts the disk; without the interface it does not)"
    else
        fail_row " ($(printf '%s; ' "${fb_faults[@]}"))"
    fi
fi

[[ "${BASH_SOURCE[0]}" != "$0" ]] || standalone_summary
