#!/usr/bin/env bash
# One functional test of the regression suite. Sourced by regression.sh (the
# driver); also directly executable — the lib then self-initializes and
# standalone_summary prints the totals.
# shellcheck source=test/00regression/test-functions.inc
set -euo pipefail
source "$(dirname "${BASH_SOURCE[0]}")/../test-functions.inc"

# magic-script-func: --magic-script-port (GH #644). A program writes `exit [N]`
# to the port with OUT (C),A and the run ends with status N, in every frontend;
# an invalid line makes the status 1; with the option off the port is inert.
#
# The program is built inline (`--inject`, default org 0x8000, 48K):
#   8000 LD BC,0xBEEF / LD HL,0x8011 / loop: LD A,(HL) / OR A / JR Z,done /
#        OUT (C),A / INC HL / JR loop / done: DI / HALT ; 8011 message, NUL
# 0xBEEF decodes to nothing on the Next (odd, LSB EF is no decoded port).
if want magic-script-func; then
    begin_func magic-script-func

    ms_dir="$TMP_DIR/magic-script"
    rm -rf "$ms_dir"; mkdir -p "$ms_dir"
    ms_sdl="$JNEXT_SDL"
    ms_faults=()

    # ms_prog <tag> <message printf format>: writes $ms_dir/<tag>.bin
    ms_prog() {
        { printf '\x01\xef\xbe\x21\x11\x80\x7e\xb7\x28\x05\xed\x79\x23\x18\xf7\xf3\x76'
          printf "$2"; printf '\x00'; } > "$ms_dir/$1.bin"
    }
    ms_prog exit7  'exit 7\n'
    ms_prog exit0  'exit\n'
    ms_prog exit00 'exit 0\n'
    ms_prog typo   'exti 7\n'

    # ms_run <frontend> <tag> <prog> <extra jnext args...>; prints the status,
    # the log is $ms_dir/<tag>.log. --magic-script-port is added by the caller.
    ms_run() {
        local fe=$1 tag=$2 prog=$3 rc=0; shift 3
        case $fe in
            headless)
                timeout --foreground --kill-after=5s 60s "$JNEXT" --headless \
                    "${SD_CARD_ARGS[@]}" --machine 48k --inject "$ms_dir/$prog.bin" \
                    --delayed-automatic-exit-frames 3000 "$@" >"$ms_dir/$tag.log" 2>&1 || rc=$? ;;
            qt)
                env QT_QPA_PLATFORM=offscreen \
                timeout --foreground --kill-after=5s 60s "$JNEXT" --silent \
                    "${SD_CARD_ARGS[@]}" --machine 48k --inject "$ms_dir/$prog.bin" \
                    --delayed-automatic-exit-frames 3000 "$@" >"$ms_dir/$tag.log" 2>&1 || rc=$? ;;
            sdl)
                env -u WAYLAND_DISPLAY SDL_VIDEODRIVER=dummy SDL_AUDIODRIVER=dummy \
                timeout --foreground --kill-after=5s 60s "$ms_sdl" --silent \
                    "${SD_CARD_ARGS[@]}" --machine 48k --inject "$ms_dir/$prog.bin" \
                    --delayed-automatic-exit-frames 3000 "$@" >"$ms_dir/$tag.log" 2>&1 || rc=$? ;;
        esac
        echo "$rc"
    }
    # ms_expect <frontend> <tag> <prog> <want-status> <must-have|-> <must-not|-> <args...>
    ms_expect() {
        local fe=$1 tag=$2 prog=$3 want=$4 has=$5 hasnot=$6 rc; shift 6
        rc=$(ms_run "$fe" "$tag" "$prog" "$@")
        [[ "$rc" == "$want" ]] || ms_faults+=("$tag: status $rc, wanted $want")
        if [[ "$has" != - ]] && ! grep -qF -- "$has" "$ms_dir/$tag.log"; then
            ms_faults+=("$tag: log lacks '$has'")
        fi
        if [[ "$hasnot" != - ]] && grep -qF -- "$hasnot" "$ms_dir/$tag.log"; then
            ms_faults+=("$tag: log has '$hasnot'")
        fi
    }

    if [[ ! -x "$ms_sdl" ]]; then
        fail_row " (SDL-only binary not built: $ms_sdl; run 'make sdl-release')"
    else
        P=(--magic-script-port 0xBEEF)
        ms_expect headless hl-exit7  exit7  7 "program requested exit 7" "automatic exit triggered" "${P[@]}"
        ms_expect qt       qt-exit7  exit7  7 "program requested exit 7" "automatic exit triggered" "${P[@]}"
        ms_expect sdl      sdl-exit7 exit7  7 "program requested exit 7" "automatic exit triggered" "${P[@]}"
        ms_expect headless hl-exit0  exit0  0 - "automatic exit triggered" "${P[@]}"
        ms_expect headless hl-off    exit7  0 "automatic exit triggered" "program requested exit" 
        ms_expect headless hl-typo   typo   1 "magic script port: unknown command" "program requested exit" "${P[@]}"
        ms_expect headless hl-shot   exit00 1 "magic script exit" - "${P[@]}" \
            --delayed-screenshot "$ms_dir/shot.png" --delayed-screenshot-frames 2500

        if [[ ${#ms_faults[@]} -gt 0 ]]; then
            fail_row " ($(IFS=';'; echo "${ms_faults[*]}"))"
        else
            pass_row " (exit [N] ends the run with N in headless, Qt and SDL; an invalid line gives 1; inert without the option; a missed capture names the exit)"
        fi
    fi
fi

[[ "${BASH_SOURCE[0]}" != "$0" ]] || standalone_summary
