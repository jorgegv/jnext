#!/usr/bin/env bash
# One functional test of the regression suite. Sourced by regression.sh (the
# driver); also directly executable — the lib then self-initializes and
# standalone_summary prints the totals.
# shellcheck source=test/00regression/test-functions.inc
set -euo pipefail
source "$(dirname "${BASH_SOURCE[0]}")/../test-functions.inc"
# shellcheck source=test/00regression/dzrp-functions.inc
source "$(dirname "${BASH_SOURCE[0]}")/../dzrp-functions.inc"

# GH #518 (epic #486 R2.8) - the debugger's remote stack end to end over a real TCP socket: the test
# binary remote_target_probe (RemoteSession -> DzrpTarget -> Debugger, the stack the Qt window uses)
# drives ANOTHER jnext (headless 48K, --dzrp-port 0, the port the system chose, read from its log). The
# probe writes a 19-byte Z80 program and checks every landing against the Z80 encodings: breakpoint,
# step into / over / out, run to cursor, a condition, a write watch, run and pause, then CMD_CLOSE and a
# second session that must find the target running again. The row passes only if the probe exits 0, its
# summary line says 17 steps and 0 failed (a probe that stops early prints a smaller number), the
# target logged the CMD_INITs of those two sessions (2, or up to 7 when the last step had to look again) and is still alive afterwards.
if want remote-jnext-func; then
    begin_func remote-jnext-func
    probe="$TEST_BIN_DIR/remote_target_probe"
    tlog="$TMP_DIR/remote-jnext-target.log"
    pout="$TMP_DIR/remote-jnext-probe.out"
    if [[ ! -x "$probe" ]]; then
        fail_row " (no $probe: run 'make unit-test-build')"
    elif ! dzrp_launch "$tlog"; then
        dzrp_stop
        fail_row " (the target never logged 'dzrp: listening on': $(tail -n 3 "$tlog" | tr '\n' ' '))"
    else
        prc=0
        LANG=C timeout --foreground --kill-after=5s 90s "$probe" --scenario jnext \
            "tcp:127.0.0.1:$DZRP_PORT" >"$pout" 2>&1 || prc=$?
        alive=1
        kill -0 "$DZRP_PID" 2>/dev/null || alive=0
        dzrp_stop
        summary=$(grep -a '^remote_target_probe: scenario jnext:' "$pout" || true)
        # GH #521 (R3.6): the same stack against a second jnext holding a z88dk program stopped at its NEX entry (--debugger): the probe's
        # scenario source loads its sidecars and reads the call stack, the C frames, locals and globals, writes a local, steps out and
        # steps by source line, over TCP. It passes only with 12 steps and 0 failed, one CMD_INIT at the target and the target alive.
        nex="$PROJECT_DIR/test/fixtures/z88dk/master/sccz80-cvars/prog.nex"
        tlog2="$TMP_DIR/remote-jnext-target-src.log"
        pout2="$TMP_DIR/remote-jnext-probe-src.out"
        src_ok=0; src_rc=0; src_alive=0; src_inits=0; src_summary=""
        if dzrp_launch_cmd "$tlog2" "$JNEXT" --headless --no-sdcard --machine next --debugger --dzrp-port 0 --load "$nex"; then
            LANG=C timeout --foreground --kill-after=5s 90s "$probe" --scenario source --program "$nex" \
                "tcp:127.0.0.1:$DZRP_PORT" >"$pout2" 2>&1 || src_rc=$?
            kill -0 "$DZRP_PID" 2>/dev/null && src_alive=1
            src_summary=$(grep -a '^remote_target_probe: scenario source:' "$pout2" || true)
            src_inits=$(grep -ac 'dzrp: CMD_INIT from "jnext v' "$tlog2" || true)
            [[ $src_rc -eq 0 && "$src_summary" == "remote_target_probe: scenario source: 12 steps, 0 failed" && $src_inits -eq 1 && $src_alive -eq 1 ]] && src_ok=1
        fi
        dzrp_stop
        inits=$(grep -ac 'dzrp: CMD_INIT from "jnext v' "$tlog" || true)
        # Two sessions, plus one more per retry of the last step: its counters coincide with the old ones some of the time.
        if [[ $prc -eq 0 && "$summary" == "remote_target_probe: scenario jnext: 17 steps, 0 failed" &&
              $inits -ge 2 && $inits -le 7 && $alive -eq 1 && $src_ok -eq 1 ]]; then
            pass_row " (17 steps over TCP + the source scenario's 12: $(grep -a '^RTP resumed-after-disconnect' "$pout" | sed 's/^RTP //'); $(grep -a 'remote_target_probe: timing' "$pout" | sed 's/^remote_target_probe: //'))"
        else
            fail_row " (probe exit $prc, target alive=$alive, CMD_INITs=$inits: ${summary:-no summary line}; source scenario: exit $src_rc, alive=$src_alive, CMD_INITs=$src_inits, ${src_summary:-no summary line}, $(grep -a '^RTP .* FAILED' "$pout2" 2>/dev/null | head -n 1); $(grep -a '^RTP .* FAILED' "$pout" | head -n 1); $(grep -a '^RTP resumed-after-disconnect' "$pout" | head -n 1))"
        fi
    fi
fi

[[ "${BASH_SOURCE[0]}" != "$0" ]] || standalone_summary
