#!/usr/bin/env bash
# One functional test of the regression suite. Sourced by regression.sh (the
# driver); also directly executable — the lib then self-initializes and
# standalone_summary prints the totals.
# shellcheck source=test/00regression/test-functions.inc
set -euo pipefail
source "$(dirname "${BASH_SOURCE[0]}")/../test-functions.inc"
# shellcheck source=test/00regression/dzrp-functions.inc
source "$(dirname "${BASH_SOURCE[0]}")/../dzrp-functions.inc"
# shellcheck source=test/00regression/debugger-start-functions.inc
source "$(dirname "${BASH_SOURCE[0]}")/../debugger-start-functions.inc"

# GH #517 (epic #486 R2.5) - --remote-target end to end: the Qt window's debugger connects to ANOTHER jnext.
# A headless target (48K, DZRP on a system-chosen port) and a Qt GUI jnext (QT_QPA_PLATFORM=offscreen), twice:
#   A. `--set remote.port=1 --remote-target tcp:127.0.0.1:P`: the flag is the LATER one, so the GUI must dial P.
#      This is the order that needs --remote-target to feed remote.port itself (with --set later the port
#      would come from --set whether or not the flag fed it): a flag that did not reach remote.port dials 1.
#   B. `--remote-target tcp:127.0.0.1:1 --set remote.port=P`: --set is later and wins (a flag applied after
#      every --set would dial 1). The GUI log says it connected to "jnext v..." AT tcp:127.0.0.1:P and the
#      target saw the CMD_INIT; then the target is killed: the GUI log says the connection was lost, and the
#      GUI keeps running and exits 0 at its own --delayed-automatic-exit (the local machine is untouched).
#   GH #518 extends B: the target is a jnext on a NEX with no card at all (`--no-sdcard --debugger --load`, held
#   paused at the NEX entry, which the row reads from the NEX header, not from jnext), so the GUI's log must say
#   its window is on that remote AT that PC (the local machine is a 48K in ROM: a window still on it could not
#   say it); and after the loss the GUI's OWN DZRP server (`--dzrp-port 0`) still serves a client (the existing
#   dzrp-peer.py gui-drain scenario), i.e. the local machine kept running and is still debuggable.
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
        # -- B: --remote-target first, --set later; the NEX target; the loss; the GUI's own server --
        tlog="$TMP_DIR/remote-qt-target.log"
        glog="$TMP_DIR/remote-qt-gui.log"
        entry=$(dbgstart_pc_of nex "$DBGSTART_NEX")
        printf -v want_pc '$%04X' "$((entry))"
        if ! command -v python3 &>/dev/null; then
            skip_row " (python3 not available to run the DZRP client)"
        elif ! dzrp_launch_cmd "$tlog" "$JNEXT" --headless --no-sdcard --debugger --dzrp-port 0 --load "$DBGSTART_NEX"; then
            dzrp_stop
            fail_row " (the target never logged 'dzrp: listening on': $(tail -n 3 "$tlog" | tr '\n' ' '))"
        elif ! dbgstart_wait_stop "$tlog" "$DZRP_PID"; then
            dzrp_stop
            fail_row " (the target never stopped at the NEX entry: $(tail -n 3 "$tlog" | tr '\n' ' '))"
        else
            tpid=$DZRP_PID tport=$DZRP_PORT
            if ! dzrp_launch_cmd "$glog" env QT_QPA_PLATFORM=offscreen SDL_AUDIODRIVER=dummy \
                    "$JNEXT" --sdcard "$gcard" --silent --machine 48k --rewind-buffer-size 0 --dzrp-port 0 \
                    --remote-target tcp:127.0.0.1:1 --set "remote.port=$tport" --delayed-automatic-exit 20; then
                dzrp_stop
                kill -TERM "$tpid" 2>/dev/null || true
                wait "$tpid" 2>/dev/null || true
                fail_row " (the GUI never logged 'dzrp: listening on': $(tail -n 3 "$glog" | tr '\n' ' '))"
            else
                gpid=$DZRP_PID gport=$DZRP_PORT
                connected=0 shown=0 lost=0 alive=0 drain=0
                for _ in $(seq 1 300); do
                    if grep -aq 'remote target: connected to "jnext v' "$glog" 2>/dev/null; then connected=1; break; fi
                    kill -0 "$gpid" 2>/dev/null || break
                    sleep 0.1
                done
                at_ok=0
                grep -aq "remote target: connected to \"jnext v.*at tcp:127.0.0.1:$tport" "$glog" 2>/dev/null && at_ok=1
                init_ok=0
                grep -aq 'dzrp: CMD_INIT from' "$tlog" 2>/dev/null && init_ok=1
                shown_re="remote target: window on \"jnext v.*at tcp:127.0.0.1:$tport, paused at [$]${want_pc#?}\$"
                for _ in $(seq 1 300); do
                    if grep -aq "$shown_re" "$glog" 2>/dev/null; then shown=1; break; fi
                    kill -0 "$gpid" 2>/dev/null || break
                    sleep 0.1
                done
                kill -TERM "$tpid" 2>/dev/null || true   # the target goes away
                wait "$tpid" 2>/dev/null || true
                for _ in $(seq 1 100); do
                    if grep -aq "remote target: connection to tcp:127.0.0.1:$tport lost" "$glog" 2>/dev/null; then lost=1; break; fi
                    kill -0 "$gpid" 2>/dev/null || break
                    sleep 0.1
                done
                sleep 2
                kill -0 "$gpid" 2>/dev/null && alive=1
                drain_out=""
                if [[ $alive -eq 1 ]]; then
                    DZRP_PORT=$gport
                    if dzrp_peer gui-drain; then drain=1; fi
                    drain_out=$DZRP_OUT
                fi
                grc=0
                wait "$gpid" 2>/dev/null || grc=$?
                if [[ $a_ok -eq 1 && $connected -eq 1 && $at_ok -eq 1 && $init_ok -eq 1 && $shown -eq 1 && $lost -eq 1 &&
                      $alive -eq 1 && $drain -eq 1 && $grc -eq 0 ]]; then
                    pass_row " (later flag and later --set each reached the right port, the window showed the remote paused at $want_pc, the loss was reported, the GUI's own DZRP server still served: ${drain_out#PASS }, the GUI exited 0)"
                else
                    fail_row " (flag-later=$a_ok connected=$connected at_port=$at_ok target_saw_init=$init_ok window_on_remote_at_$want_pc=$shown lost=$lost alive_after_loss=$alive own_server_served=$drain gui_exit=$grc: $(grep -a 'remote target' "$glogA" | tail -n 2 | tr '\n' ' ') / $(grep -a 'remote target' "$glog" | tail -n 4 | tr '\n' ' ') / $drain_out / $(tail -n 3 "$glog" | tr '\n' ' '))"
                fi
            fi
        fi
    fi
fi

[[ "${BASH_SOURCE[0]}" != "$0" ]] || standalone_summary
