#!/usr/bin/env bash
# One functional test of the regression suite. Sourced by regression.sh (the
# driver); also directly executable - the lib then self-initializes and
# standalone_summary prints the totals.
# shellcheck source=test/00regression/test-functions.inc
set -euo pipefail
source "$(dirname "${BASH_SOURCE[0]}")/../test-functions.inc"

# floppy-basic-func (GH #657): +3 BASIC writes a file to a disk and reads it back. Keys are typed
# by a script (test/tools/plus3_disk.py); the saved program writes "A" to the magic port, so
# only a program that went to the disk and came back prints it.
#
#   S1  SAVE "a:t" without --disk-save: the host file does not change, and the run says so.
#   S2  SAVE "a:t" with --disk-save: the host file changes.
#   L   a new run: LOAD "a:t", then RUN: "A".
#   R   SAVE with --disk-a-readonly and --disk-save: the host file does not change.
if want floppy-basic-func; then
    begin_func floppy-basic-func
    fs_dir="$TMP_DIR/floppy-basic"
    rm -rf "$fs_dir"; mkdir -p "$fs_dir"
    fs_disk="$PROJECT_DIR/test/tools/plus3_disk.py"
    fs_faults=()
    python3 -I "$fs_disk" blank "$fs_dir/blank.dsk"
    fs_save_end=$(python3 -I "$fs_disk" type "$fs_dir/save.jds" '10 out 51966,65: out 51966,10' 'save "a:t"')
    # The empty line is the key that leaves the "0 OK" report.
    fs_load_end=$(python3 -I "$fs_disk" type "$fs_dir/load.jds" 'load "a:t"' '' 'run')
    fs_run() { # LOG DISK SCRIPT END ARGS...
        local log="$1" dsk="$2" jds="$3" end="$4"; shift 4
        timeout --foreground --kill-after=5s 90s "$JNEXT" --headless --machine plus3 --board issue5 \
            "${SD_CARD_ARGS[@]}" --rewind-buffer-size 0 --magic-port 0xCAFE --magic-port-mode line \
            --disk-a "$dsk" --script "$jds" "$@" \
            --delayed-automatic-exit-frames $((end + 500)) >"$log" 2>&1
    }
    cp "$fs_dir/blank.dsk" "$fs_dir/s1.dsk"
    fs_run "$fs_dir/s1.log" "$fs_dir/s1.dsk" "$fs_dir/save.jds" "$fs_save_end" \
        || fs_faults+=("S1: the run failed")
    cmp -s "$fs_dir/s1.dsk" "$fs_dir/blank.dsk" || fs_faults+=("S1: the host file was written")
    grep -qF "were not saved" "$fs_dir/s1.log" || fs_faults+=("S1: no warning about the unsaved disk")
    cp "$fs_dir/blank.dsk" "$fs_dir/s2.dsk"
    fs_run "$fs_dir/s2.log" "$fs_dir/s2.dsk" "$fs_dir/save.jds" "$fs_save_end" --disk-save \
        || fs_faults+=("S2: the run failed")
    ! cmp -s "$fs_dir/s2.dsk" "$fs_dir/blank.dsk" || fs_faults+=("S2: the host file was not written")
    fs_run "$fs_dir/l.log" "$fs_dir/s2.dsk" "$fs_dir/load.jds" "$fs_load_end" \
        || fs_faults+=("L: the run failed")
    grep -qx "A" "$fs_dir/l.log" || fs_faults+=("L: the loaded program did not print")
    cp "$fs_dir/blank.dsk" "$fs_dir/r.dsk"
    fs_run "$fs_dir/r.log" "$fs_dir/r.dsk" "$fs_dir/save.jds" "$fs_save_end" \
        --disk-a-readonly --disk-save || fs_faults+=("R: the run failed")
    cmp -s "$fs_dir/r.dsk" "$fs_dir/blank.dsk" || fs_faults+=("R: a write-protected disk was written")
    if [[ ${#fs_faults[@]} -eq 0 ]]; then
        pass_row " (SAVE and LOAD on the disk; the host file is written only with --disk-save)"
    else
        fail_row " ($(printf '%s; ' "${fs_faults[@]}"))"
    fi
fi

[[ "${BASH_SOURCE[0]}" != "$0" ]] || standalone_summary
