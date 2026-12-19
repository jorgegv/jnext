#!/usr/bin/env bash
# One functional test of the regression suite. Sourced by regression.sh (the
# driver); also directly executable — the lib then self-initializes and
# standalone_summary prints the totals.
# shellcheck source=test/00regression/test-functions.inc
set -euo pipefail
source "$(dirname "${BASH_SOURCE[0]}")/../test-functions.inc"

# The user's controller mappings file (--gamepad-mappings, Preferences > Input,
# `[input] gamepad_mappings`), on the REAL binaries (GitHub issue #626).
#
# WHY A FUNCTIONAL ROW. input_integration_native_test drives GamepadHost::load_mappings
# and reload_mappings. The chain that reaches them at start-up is main.cpp (the command
# line merged over jnext.conf), QtApp::init and SdlApp::init (load BEFORE the first
# enumerate), and none of it can be built in a unit suite. This row starts the frontends.
#
# NO HARDWARE. JNEXT_TEST_VIRTUAL_JOYSTICKS attaches one SDL virtual pad and hides real
# ones. The mapping file has no `platform:` field, so it applies on every OS; the pad's id
# is read from the log, never hard-coded.
#
# THE LOG LINES ARE THE CONTRACT: "Gamepad mappings '<file>': N applied, ..." and the
# connect line's "SDL mapping: <id>,<name>,..." are what a user reads.
if want gamepad-mappings-func; then
    begin_func gamepad-mappings-func

    sdl_bin="$JNEXT_SDL"
    gm_spec="jnext pad A:1234:0001"
    # Off Linux: Qt's offscreen platform and SDL's dummy video driver (as joystick-picker-func).
    gm_xvfb=(xvfb-run -d --server-args="-screen 0 1280x1024x24"); gm_qpa=xcb; gm_vid=x11
    if [[ "${JNEXT_TARGET_OS:-linux}" != linux ]]; then gm_xvfb=(); gm_qpa=offscreen; gm_vid=dummy; fi

    gm_run() {   # $1 = binary, $2 = log, rest = jnext arguments
        local bin="$1" log="$2"; shift 2
        rm -f "$log"
        env -u WAYLAND_DISPLAY QT_QPA_PLATFORM=$gm_qpa SDL_VIDEODRIVER=$gm_vid SDL_AUDIODRIVER=dummy \
            JNEXT_TEST_VIRTUAL_JOYSTICKS="$gm_spec" \
        timeout --kill-after=5s 90s \
        ${gm_xvfb[@]+"${gm_xvfb[@]}"} \
            "$bin" --machine 48k --silent --delayed-automatic-exit-frames 100 "$@" \
            >"$log" 2>&1 || true
    }
    gm_conf() {   # no arguments = no config file; else the lines of the [input] group
        rm -f "$RUN_DIR/jnext.conf"
        if [[ $# -gt 0 ]]; then
            { echo "[input]"; printf '%s\n' "$@"; } >"$RUN_DIR/jnext.conf"
        fi
    }

    if [[ ${#gm_xvfb[@]} -gt 0 ]] && ! command -v xvfb-run &>/dev/null; then
        skip_row " (xvfb-run not available; a windowed frontend needs a display)"
    elif [[ ! -x "$sdl_bin" ]]; then
        fail_row " (SDL-only binary not built: $sdl_bin; run 'make sdl-release')"
    else
        failures=""
        note() { failures+=" [$1]"; }

        # F1 - Qt, no file: SDL's own mapping of the pad; read its id.
        log1="$TMP_DIR/gm_f1.log"
        gm_conf
        gm_run "$JNEXT" "$log1"
        g=$(sed -n "s/.*Joystick 1 connected: 'jnext pad A' \[\([0-9a-f]\{32\}\)\].*/\1/p" "$log1" | head -1)
        if [[ -z "$g" ]]; then
            note "F1: no 'Joystick 1 connected' line with an id"
        else
            grep -qF "SDL mapping: $g,jnext pad A,a:b0" "$log1" || note "F1: SDL's own mapping is not the baseline"

            map="$TMP_DIR/gm map.txt"      # a blank in the name, as a user's path may have
            printf '%s,jnext remapped pad,a:b1,b:b0,\n' "$g" >"$map"
            want_sum="Gamepad mappings '$map': 1 applied"
            want_map="SDL mapping: $g,jnext remapped pad,a:b1,b:b0,"

            # F2 - Qt, the flag: loaded before the first enumerate, so the connect line shows it.
            log2="$TMP_DIR/gm_f2.log"
            gm_conf
            gm_run "$JNEXT" "$log2" --gamepad-mappings "$map"
            grep -qF "$want_sum" "$log2" || note "F2: no '$want_sum' line"
            grep -qF "$want_map" "$log2" || note "F2: the connect line does not show the user's mapping"

            # F3 - Qt, the saved preference, no flag.
            log3="$TMP_DIR/gm_f3.log"
            gm_conf "gamepad_mappings=$map"
            gm_run "$JNEXT" "$log3"
            grep -qF "$want_sum" "$log3" || note "F3: the saved gamepad_mappings was not loaded"
            grep -qF "$want_map" "$log3" || note "F3: the connect line does not show the saved mapping"

            # F4 - Qt, the command line beats a saved path (here a missing file).
            log4="$TMP_DIR/gm_f4.log"
            gm_conf "gamepad_mappings=$TMP_DIR/none.txt"
            gm_run "$JNEXT" "$log4" --gamepad-mappings "$map"
            grep -qF "$want_map" "$log4" || note "F4: the flag did not win over the saved path"
            if grep -qF "none.txt" "$log4"; then note "F4: the saved path was loaded too"; fi

            # F5 - the SDL-only frontend: the command line is all.
            log5="$TMP_DIR/gm_f5.log"
            gm_conf
            gm_run "$sdl_bin" "$log5" --gamepad-mappings "$map"
            grep -qF "$want_sum" "$log5" || note "F5: SDL-only: no '$want_sum' line"
            grep -qF "$want_map" "$log5" || note "F5: SDL-only: the connect line does not show the user's mapping"

            # F6 - a file that is not there: said, the pad keeps SDL's mapping, the run goes on.
            log6="$TMP_DIR/gm_f6.log"
            gm_conf
            gm_run "$JNEXT" "$log6" --gamepad-mappings "$TMP_DIR/none.txt"
            grep -qF "cannot read it (no such file)" "$log6" || note "F6: no 'cannot read it (no such file)' line"
            grep -qF "SDL mapping: $g,jnext pad A,a:b0" "$log6" || note "F6: the pad lost SDL's own mapping"
        fi

        if [[ -z "$failures" ]]; then
            pass_row " (the mappings file loaded before the first enumerate: flag, saved preference, CLI over saved, SDL-only, missing file)"
        else
            fail_row " (GH #626:$failures)"
        fi
    fi
fi

[[ "${BASH_SOURCE[0]}" != "$0" ]] || standalone_summary
