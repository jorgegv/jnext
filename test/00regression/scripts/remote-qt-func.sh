#!/usr/bin/env bash
# One functional test of the regression suite. Sourced by regression.sh (the
# driver); also directly executable — the lib then self-initializes and
# standalone_summary prints the totals.
# shellcheck source=test/00regression/test-functions.inc
set -euo pipefail
source "$(dirname "${BASH_SOURCE[0]}")/../test-functions.inc"
# shellcheck source=test/00regression/dzrp-functions.inc
source "$(dirname "${BASH_SOURCE[0]}")/../dzrp-functions.inc"

# GH #517 (epic #486 R2.5) — --remote-target end to end: the Qt window's debugger connects to ANOTHER jnext.
# A headless target (48K, DZRP on a system-chosen port), then a Qt GUI jnext (QT_QPA_PLATFORM=offscreen)
# started with `--remote-target tcp:127.0.0.1:1 --set remote.port=P`: the later --set wins, so the GUI must
# dial P (a port-1 dial would fail, and an --remote-target that did not reach remote.port would too).
#   1. the GUI log says it connected to "jnext v..." AT tcp:127.0.0.1:P, and the target saw the CMD_INIT;
#   2. the target is killed: the GUI log says the connection to it was lost;
#   3. the GUI jnext keeps running and exits 0 at its own --delayed-automatic-exit (the local machine is
#      untouched by the loss, the issue's acceptance).
# One card, one jnext: the GUI gets a private copy of the run's card (the target keeps the run's own).
if want remote-qt-func; then
    begin_func remote-qt-func
    tlog="$TMP_DIR/remote-qt-target.log"
    glog="$TMP_DIR/remote-qt-gui.log"
    gpid=""
    gcard="$TMP_DIR/remote-qt-gui.img"
    if ! cp --reflink=auto "$RUN_DIR/sdcard/${SD_CARD_NAME}" "$gcard"; then
        fail_row " (no private copy of the run's SD card: $RUN_DIR/sdcard/${SD_CARD_NAME})"
    elif ! dzrp_launch "$tlog"; then
        dzrp_stop
        fail_row " (the target never logged 'dzrp: listening on': $(tail -n 3 "$tlog" | tr '\n' ' '))"
    else
        LANG=C timeout --foreground --kill-after=5s 90s env QT_QPA_PLATFORM=offscreen SDL_AUDIODRIVER=dummy \
            "$JNEXT" --sdcard "$gcard" --silent --machine 48k --rewind-buffer-size 0 \
            --remote-target tcp:127.0.0.1:1 --set "remote.port=$DZRP_PORT" \
            --delayed-automatic-exit 14 >"$glog" 2>&1 &
        gpid=$!
        connected=0 lost=0
        for _ in $(seq 1 150); do
            if grep -aq 'remote target: connected to "jnext v' "$glog" 2>/dev/null; then connected=1; break; fi
            kill -0 "$gpid" 2>/dev/null || break
            sleep 0.1
        done
        at_ok=0
        grep -aq "remote target: connected to \"jnext v.*at tcp:127.0.0.1:$DZRP_PORT" "$glog" 2>/dev/null && at_ok=1
        init_ok=0
        grep -aq 'dzrp: CMD_INIT from' "$tlog" 2>/dev/null && init_ok=1
        dzrp_stop   # the target goes away
        for _ in $(seq 1 100); do
            if grep -aq "remote target: connection to tcp:127.0.0.1:$DZRP_PORT lost" "$glog" 2>/dev/null; then lost=1; break; fi
            kill -0 "$gpid" 2>/dev/null || break
            sleep 0.1
        done
        grc=0
        wait "$gpid" 2>/dev/null || grc=$?
        if [[ $connected -eq 1 && $at_ok -eq 1 && $init_ok -eq 1 && $lost -eq 1 && $grc -eq 0 ]]; then
            pass_row " (connected at the --set port, the loss was reported, the GUI exited 0)"
        else
            fail_row " (connected=$connected at_port=$at_ok target_saw_init=$init_ok lost=$lost gui_exit=$grc: $(grep -a 'remote target' "$glog" | tail -n 3 | tr '\n' ' ') / $(tail -n 3 "$glog" | tr '\n' ' '))"
        fi
    fi
fi

[[ "${BASH_SOURCE[0]}" != "$0" ]] || standalone_summary
