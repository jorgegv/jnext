#!/usr/bin/env bash
# One functional test of the regression suite. Sourced by regression.sh (the
# driver); also directly executable — the lib then self-initializes and
# standalone_summary prints the totals.
# shellcheck source=test/00regression/test-functions.inc
set -euo pipefail
source "$(dirname "${BASH_SOURCE[0]}")/../test-functions.inc"

# SDL frontend Tape Play/Stop (GitHub issue #619): Alt+Y toggles the deck.
#
# WHY A FUNCTIONAL ROW. host_key_latch_test (HKL-TP-*) pins the chord predicate,
# the press/release tracker and the real SdlInput::poll() with a stand-in
# callback, but nothing in the unit tree runs SdlApp::run(), where the chord's
# action is wired to Emulator::tape_toggle_play(). Only the real binary shows
# that wiring (the same reason as quick-snapshot-sdl-func). The binary is
# build/sdl-release, as sdl-keypress-func.
#
# THE RUN: a real-time TAP is loaded; once BASIC is up, Alt+Y, Alt+Y, then a
# bare Y. The log carries exactly one "Tape: stopped" and one "Tape: play", in
# that order: the chord stops, then plays, and the bare Y toggles nothing.
# Bare function keys cannot be injected under this Xvfb, but a bare letter can.
# The Xvfb is started with -noreset (GH #318; HS-89 enforces it).

if want tape-play-sdl-func; then
    begin_func tape-play-sdl-func

    sdl_bin="$PROJECT_DIR/build/sdl-release/jnext"
    tap="$PROJECT_DIR/test/00regression/tap/rom_charset_test.tap"
    log="$TMP_DIR/tape_play_sdl.log"

    if [[ ! -x "$sdl_bin" ]]; then
        fail_row " (SDL-only binary not built: $sdl_bin; run 'make sdl-release')"
    elif ! command -v xvfb-run &>/dev/null; then
        skip_row " (xvfb-run not available; a windowed frontend needs a display)"
    elif ! command -v xdotool &>/dev/null; then
        skip_row " (xdotool not available; cannot inject host key events)"
    else
        rm -f "$log"
        # shellcheck disable=SC2016
        env -u WAYLAND_DISPLAY SDL_VIDEODRIVER=x11 SDL_AUDIODRIVER=dummy \
        timeout --kill-after=5s 120s \
        xvfb-run -d --server-args="-screen 0 1280x1024x24 -noreset" bash -c '
            set -uo pipefail
            bin="$1"; tap="$2"; log="$3"
            "$bin" --machine 48k --silent --tape-realtime --load "$tap" \
                --delayed-automatic-exit-frames 900 >"$log" 2>&1 &
            pid=$!
            wid=""
            for _ in $(seq 1 100); do
                wid=$(xdotool search --name JNEXT 2>/dev/null | head -1) || true
                [ -n "$wid" ] && break
                sleep 0.2
            done
            sleep 6
            if [ -n "$wid" ]; then
                xdotool windowactivate --sync "$wid" 2>/dev/null || true
                tap() { xdotool key "$1" 2>/dev/null || true; sleep 1.5; }
                tap alt+y; tap alt+y; tap y
            fi
            wait $pid
        ' _ "$sdl_bin" "$tap" "$log" >/dev/null 2>&1 && rc=0 || rc=$?

        n_stop=$(grep -c 'Tape: stopped' "$log" 2>/dev/null) || n_stop=0
        n_play=$(grep -c 'Tape: play' "$log" 2>/dev/null) || n_play=0
        first=$(grep -m1 -n 'Tape: stopped' "$log" 2>/dev/null | cut -d: -f1) || first=0
        second=$(grep -m1 -n 'Tape: play' "$log" 2>/dev/null | cut -d: -f1) || second=0
        tape_lines=$(grep -i 'tape' "$log" 2>/dev/null | tail -6 | tr '\n' '|') || tape_lines=""
        if [[ "$rc" -ne 0 ]]; then
            fail_row " (the SDL run exited $rc)"
        elif [[ "$n_stop" -ne 1 || "$n_play" -ne 1 ]]; then
            fail_row " (Alt+Y, Alt+Y, bare Y: 'Tape: stopped' x$n_stop, 'Tape: play' x$n_play; want one each: the chord is not wired to the deck, or a bare Y toggled it; log: $tape_lines)"
        elif [[ "${first:-0}" -ge "${second:-0}" ]]; then
            fail_row " (the log has Play before Stop: 'Tape: stopped' at line $first, 'Tape: play' at line $second)"
        else
            pass_row " (Alt+Y stopped the real-time tape, the second Alt+Y played it, a bare Y did nothing)"
        fi
    fi
fi

[[ "${BASH_SOURCE[0]}" != "$0" ]] || standalone_summary
