#!/usr/bin/env bash
# One functional test of the regression suite. Sourced by regression.sh (the
# driver); also directly executable — the lib then self-initializes and
# standalone_summary prints the totals.
# shellcheck source=test/00regression/test-functions.inc
set -euo pipefail
source "$(dirname "${BASH_SOURCE[0]}")/../test-functions.inc"

# GH #593: the new-version check. When the Qt window opens it reads GitHub's
# "latest release" reply on a worker thread and, for a strictly newer tag, shows
# a NON-modal box (so a timed exit is not blocked) and logs one line.
#
# WHY A FUNCTIONAL ROW. AC-113 and PA-44 cover the setting and the dialog in
# isolation, UPD-* the version logic, UPDUI-* the box and the thread. This row is
# the one place where main.cpp's gate, the thread, the queued delivery and the
# real libcurl fetch of a file:// URL are seen together in the shipped binary.
# The reply is a fixture written here (JNEXT_UPDATE_CHECK_URL, the test seam the
# harness also points at a dead URL for every other row): no row calls GitHub.
#
#   F1  a fixture naming v99.0.0: "update check: JNEXT v99.0.0 is available", exit 0.
#   F2  a fixture naming v1.0.0: "update check: up to date", no "is available".
#   F3  F1's fixture and --set startup.check_for_updates=false: no "update check:" line.
#   F4  F1's fixture and a saved [startup] check_for_updates=false: no "update check:" line.
#   F5  the harness default (a nonexistent file URL): "update check: failed", exit 0.
#   F6  F1's fixture under --headless: no "update check:" line.
if want update-check-func; then
    begin_func update-check-func
    uc_dir="$TMP_DIR/update-check"
    rm -rf "$uc_dir"; mkdir -p "$uc_dir"
    uc_conf="$JNEXT_CONFIG_DIR/jnext.conf"
    uc_faults=()
    printf '{"url":"x","tag_name":"v99.0.0","draft":false,"prerelease":false}\n' > "$uc_dir/newer.json"
    printf '{"url":"x","tag_name":"v1.0.0","draft":false,"prerelease":false}\n' > "$uc_dir/older.json"

    # uc_run <log> <url|-> <args...>: one Qt run (a dash keeps the harness's dead URL), 48K, 150 frames; sets uc_rc.
    uc_rc=0
    uc_run() { local log=$1 url=$2; shift 2
        local envv=()
        [[ "$url" == - ]] || envv=("JNEXT_UPDATE_CHECK_URL=$url")
        uc_rc=0
        env ${envv[@]+"${envv[@]}"} QT_QPA_PLATFORM=offscreen \
        timeout --foreground --kill-after=5s 120s "$JNEXT" --silent --machine 48k \
            "${SD_CARD_ARGS[@]}" --rewind-buffer-size 0 "$@" \
            --delayed-automatic-exit-frames 150 >"$log" 2>&1 || uc_rc=$?; }
    uc_has() { grep -qF -- "$2" "$1"; }

    rm -f "$uc_conf"
    uc_run "$uc_dir/f1.log" "file://$uc_dir/newer.json"
    [[ $uc_rc -eq 0 ]] || uc_faults+=("F1: exit $uc_rc (the box must not block the timed exit)")
    uc_has "$uc_dir/f1.log" "update check: JNEXT v99.0.0 is available" || uc_faults+=("F1: no 'is available' line")

    uc_run "$uc_dir/f2.log" "file://$uc_dir/older.json"
    [[ $uc_rc -eq 0 ]] || uc_faults+=("F2: exit $uc_rc")
    uc_has "$uc_dir/f2.log" "update check: up to date" || uc_faults+=("F2: no 'up to date' line")
    ! uc_has "$uc_dir/f2.log" "is available" || uc_faults+=("F2: 'is available' for an older release")

    uc_run "$uc_dir/f3.log" "file://$uc_dir/newer.json" --set startup.check_for_updates=false
    [[ $uc_rc -eq 0 ]] || uc_faults+=("F3: exit $uc_rc")
    ! uc_has "$uc_dir/f3.log" "update check:" || uc_faults+=("F3: a check ran with --set startup.check_for_updates=false")

    printf '[startup]\ncheck_for_updates=false\n' > "$uc_conf"
    uc_run "$uc_dir/f4.log" "file://$uc_dir/newer.json"
    rm -f "$uc_conf"
    [[ $uc_rc -eq 0 ]] || uc_faults+=("F4: exit $uc_rc")
    ! uc_has "$uc_dir/f4.log" "update check:" || uc_faults+=("F4: a check ran with the saved check_for_updates=false")

    uc_run "$uc_dir/f5.log" -
    [[ $uc_rc -eq 0 ]] || uc_faults+=("F5: exit $uc_rc")
    uc_has "$uc_dir/f5.log" "update check: failed" || uc_faults+=("F5: no 'failed' line for the dead URL")
    ! uc_has "$uc_dir/f5.log" "is available" || uc_faults+=("F5: 'is available' from a dead URL")

    uc_rc=0
    env JNEXT_UPDATE_CHECK_URL="file://$uc_dir/newer.json" \
        timeout --foreground --kill-after=5s 120s "$JNEXT" --headless --silent --machine 48k \
        "${SD_CARD_ARGS[@]}" --rewind-buffer-size 0 --delayed-automatic-exit-frames 150 \
        >"$uc_dir/f6.log" 2>&1 || uc_rc=$?
    [[ $uc_rc -eq 0 ]] || uc_faults+=("F6: exit $uc_rc")
    ! uc_has "$uc_dir/f6.log" "update check:" || uc_faults+=("F6: a check ran under --headless")

    if [[ ${#uc_faults[@]} -eq 0 ]]; then
        pass_row " (a newer fixture logs 'is available' and the timed exit is not blocked, an older one says up to date, --set and the saved file switch it off, a dead URL fails silently, --headless never checks)"
    else
        fail_row " ($(IFS=';'; echo "${uc_faults[*]}"))"
    fi
fi

[[ "${BASH_SOURCE[0]}" != "$0" ]] || standalone_summary
