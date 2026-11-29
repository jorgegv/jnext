#!/usr/bin/env bash
# One functional test of the regression suite. Sourced by regression.sh (the
# driver); also directly executable — the lib then self-initializes and
# standalone_summary prints the totals.
# shellcheck source=test/00regression/test-functions.inc
set -euo pipefail
source "$(dirname "${BASH_SOURCE[0]}")/../test-functions.inc"
# shellcheck source=test/00regression/dzrp-functions.inc
source "$(dirname "${BASH_SOURCE[0]}")/../dzrp-functions.inc"

# GH #517 (epic #486 R2.5) - --remote-target end to end: the Qt window's debugger connects to ANOTHER jnext.
# A headless target (48K, DZRP on a system-chosen port) and a Qt GUI jnext (QT_QPA_PLATFORM=offscreen), twice:
#   A. `--set remote.port=1 --remote-target tcp:127.0.0.1:P`: the flag is the LATER one, so the GUI must dial P.
#      This is the order that needs --remote-target to feed remote.port itself (with --set later the port
#      would come from --set whether or not the flag fed it): a flag that did not reach remote.port dials 1.
#   B. `--remote-target tcp:127.0.0.1:1 --set remote.port=P`: --set is later and wins (a flag applied after
#      every --set would dial 1). The GUI log says it connected to "jnext v..." AT tcp:127.0.0.1:P and the
#      target saw the CMD_INIT; then the target is killed: the GUI log says the connection was lost, and the
#      GUI keeps running and exits 0 at its own --delayed-automatic-exit (the local machine is untouched).
# One card, one jnext: the GUI gets a private copy of the run's card under $RUN_DIR (a disk, not the RAM-backed
# $TMP_DIR); the target keeps the run's own, as the other dzrp rows do.
if want remote-qt-func; then
    begin_func remote-qt-func
    gdir="$RUN_DIR/private/remote-qt-func"
    gcard="$gdir/remote-qt-gui.img"
    mkdir -p "$gdir"
    if ! cp --reflink=auto "$RUN_DIR/sdcard/${SD_CARD_NAME}" "$gcard"; then
        fail_row " (no private copy of the run's SD card: $RUN_DIR/sdcard/${SD_CARD_NAME})"
    else
        # -- A: --set first, --remote-target later --
        tlogA="$TMP_DIR/remote-qt-target-a.log"
        glogA="$TMP_DIR/remote-qt-gui-a.log"
        a_ok=0
        if dzrp_launch "$tlogA"; then
            LANG=C timeout --foreground --kill-after=5s 60s env QT_QPA_PLATFORM=offscreen SDL_AUDIODRIVER=dummy \
                "$JNEXT" --sdcard "$gcard" --silent --machine 48k --rewind-buffer-size 0 \
                --set remote.port=1 --remote-target "tcp:127.0.0.1:$DZRP_PORT" \
                --delayed-automatic-exit 30 >"$glogA" 2>&1 &
            apid=$!
            for _ in $(seq 1 150); do
                if grep -aq "remote target: connected to \"jnext v.*at tcp:127.0.0.1:$DZRP_PORT" "$glogA" 2>/dev/null; then a_ok=1; break; fi
                kill -0 "$apid" 2>/dev/null || break
                sleep 0.1
            done
            kill -TERM "$apid" 2>/dev/null || true
            wait "$apid" 2>/dev/null || true
        fi
        dzrp_stop
        # -- B: --remote-target first, --set later; the loss --
        tlog="$TMP_DIR/remote-qt-target.log"
        glog="$TMP_DIR/remote-qt-gui.log"
        if ! dzrp_launch "$tlog"; then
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
            if [[ $a_ok -eq 1 && $connected -eq 1 && $at_ok -eq 1 && $init_ok -eq 1 && $lost -eq 1 && $grc -eq 0 ]]; then
                pass_row " (later flag and later --set each reached the right port, the loss was reported, the GUI exited 0)"
            else
                fail_row " (flag-later=$a_ok connected=$connected at_port=$at_ok target_saw_init=$init_ok lost=$lost gui_exit=$grc: $(grep -a 'remote target' "$glogA" | tail -n 2 | tr '\n' ' ') / $(grep -a 'remote target' "$glog" | tail -n 3 | tr '\n' ' ') / $(tail -n 3 "$glog" | tr '\n' ' '))"
            fi
        fi
    fi
fi

[[ "${BASH_SOURCE[0]}" != "$0" ]] || standalone_summary
