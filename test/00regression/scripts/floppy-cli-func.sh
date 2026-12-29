#!/usr/bin/env bash
# One functional test of the regression suite. Sourced by regression.sh (the
# driver); also directly executable - the lib then self-initializes and
# standalone_summary prints the totals.
# shellcheck source=test/00regression/test-functions.inc
set -euo pipefail
source "$(dirname "${BASH_SOURCE[0]}")/../test-functions.inc"

# floppy-cli-func (GH #657): what the command line refuses and accepts.
#
#   C1  --floppy, --disk-a and --set floppy.disk_a= without --board issue5: exit 1, naming it.
#   C2  --disk-a of a missing file, and of a file that is no disk image: exit 1.
#   C3  --board issue5 --floppy on the Next: exit 0.
#   C4  --load of a .zip holding a disk image: the disk starts, and --disk-save does not write
#       into the archive (an unchanged disk asks for no write: exit 0).
if want floppy-cli-func; then
    begin_func floppy-cli-func
    fc_dir="$TMP_DIR/floppy-cli"
    rm -rf "$fc_dir"; mkdir -p "$fc_dir"
    fc_disk="$PROJECT_DIR/test/tools/plus3_disk.py"
    fc_faults=()
    python3 -I "$fc_disk" boot "$fc_dir/boot.dsk"
    head -c 4096 /dev/zero >"$fc_dir/junk.dsk"
    fc_run() { # LOG ARGS...
        local log="$1"; shift
        timeout --foreground --kill-after=5s 90s "$JNEXT" --headless "${SD_CARD_ARGS[@]}" \
            --rewind-buffer-size 0 --delayed-automatic-exit-frames 40 "$@" >"$log" 2>&1
    }
    fc_refused() { # LEG WANTED-TEXT ARGS...
        local leg="$1" text="$2" rc=0; shift 2
        fc_run "$fc_dir/$leg.log" "$@" || rc=$?
        [[ "$rc" -eq 1 ]] || fc_faults+=("$leg: exit status $rc, want 1")
        grep -qF -- "$text" "$fc_dir/$leg.log" || fc_faults+=("$leg: the message does not say '$text'")
    }
    fc_refused C1a "--board issue5" --machine plus3 --floppy
    fc_refused C1b "--board issue5" --machine plus3 --disk-a "$fc_dir/boot.dsk"
    fc_refused C1c "--board issue5" --machine plus3 --board issue4 --set "floppy.disk_a=$fc_dir/boot.dsk"
    fc_refused C2a "none.dsk" --machine plus3 --board issue5 --disk-a "$fc_dir/none.dsk"
    fc_refused C2b "junk.dsk" --machine plus3 --board issue5 --disk-a "$fc_dir/junk.dsk"
    fc_run "$fc_dir/C3.log" --machine next --board issue5 --floppy || fc_faults+=("C3: the run failed")

    (cd "$fc_dir" && python3 -I -m zipfile -c disk.zip boot.dsk)
    fc_rc=0
    timeout --foreground --kill-after=5s 90s "$JNEXT" --headless "${SD_CARD_ARGS[@]}" \
        --rewind-buffer-size 0 --machine plus3 --board issue5 --floppy --disk-save \
        --magic-port 0xCAFE --magic-port-mode line --load "$fc_dir/disk.zip" \
        --delayed-automatic-exit-frames 600 >"$fc_dir/C4.log" 2>&1 || fc_rc=$?
    grep -qxF "FLOPPY-BOOT OK" "$fc_dir/C4.log" || fc_faults+=("C4: the disk in the .zip did not start")
    [[ "$fc_rc" -eq 0 ]] || fc_faults+=("C4: exit status $fc_rc for an unchanged disk, want 0")
    if [[ ${#fc_faults[@]} -eq 0 ]]; then
        pass_row " (needs --board issue5; bad disk files are refused; a zipped disk starts)"
    else
        fail_row " ($(printf '%s; ' "${fc_faults[@]}"))"
    fi
fi

[[ "${BASH_SOURCE[0]}" != "$0" ]] || standalone_summary
