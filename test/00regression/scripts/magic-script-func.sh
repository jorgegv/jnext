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
# GH #652: `printf` prints raw bytes (no log header, no added newline) to stdout or
# --magic-script-port-file, its arguments read at the OUT that ends the line.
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
    # ms_prog_raw <tag> <line>...: one command line per argument, verbatim (no printf
    # escapes: a `\n` here is the two bytes backslash and n, as the format needs), then
    # a string `hello` at 0x8100, past the program and its lines.
    ms_prog_raw() {
        local tag=$1 line; shift
        { printf '\x01\xef\xbe\x21\x11\x80\x7e\xb7\x28\x05\xed\x79\x23\x18\xf7\xf3\x76'
          for line in "$@"; do printf '%s\n' "$line"; done
          printf '\x00'; } > "$ms_dir/$tag.bin"
        local size; size=$(stat -c %s "$ms_dir/$tag.bin")
        head -c $((0x100 - size)) /dev/zero >> "$ms_dir/$tag.bin"
        printf 'hello\x00' >> "$ms_dir/$tag.bin"
    }
    ms_prog_raw pf 'printf "A=%02X PC=%04X [%s] %5d|%-3c|\n", A, PC, 0x8100, 42, 66' 'exit 3'
    ms_prog_raw pfbad 'printf "%f", A' 'exit 0'
    printf 'A=0A PC=800A [hello]    42|B  |\n' > "$ms_dir/pf.want"

    # ms_run <frontend> <tag> <prog> <extra jnext args...>; prints the status,
    # the log is $ms_dir/<tag>.log. --magic-script-port is added by the caller.
    ms_run() {
        local fe=$1 tag=$2 prog=$3 rc=0; shift 3
        # fd 3 = stdout, fd 4 = stderr: one file (the log) by default; with
        # ms_split set, stdout goes to <tag>.out and stderr alone to the log.
        if [[ -n ${ms_split:-} ]]; then
            exec 3>"$ms_dir/$tag.out" 4>"$ms_dir/$tag.log"
        else
            exec 3>"$ms_dir/$tag.log" 4>&3
        fi
        case $fe in
            headless)
                timeout --foreground --kill-after=5s 60s "$JNEXT" --headless \
                    "${SD_CARD_ARGS[@]}" --machine 48k --inject "$ms_dir/$prog.bin" \
                    --delayed-automatic-exit-frames 3000 "$@" >&3 2>&4 || rc=$? ;;
            qt)
                env QT_QPA_PLATFORM=offscreen \
                timeout --foreground --kill-after=5s 60s "$JNEXT" --silent \
                    "${SD_CARD_ARGS[@]}" --machine 48k --inject "$ms_dir/$prog.bin" \
                    --delayed-automatic-exit-frames 3000 "$@" >&3 2>&4 || rc=$? ;;
            sdl)
                env -u WAYLAND_DISPLAY SDL_VIDEODRIVER=dummy SDL_AUDIODRIVER=dummy \
                timeout --foreground --kill-after=5s 60s "$ms_sdl" --silent \
                    "${SD_CARD_ARGS[@]}" --machine 48k --inject "$ms_dir/$prog.bin" \
                    --delayed-automatic-exit-frames 3000 "$@" >&3 2>&4 || rc=$? ;;
        esac
        exec 3>&- 4>&-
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

    # ms_pf <frontend> <tag> <prog> <want-status> <args...>: stdout and log apart.
    ms_pf() {
        local fe=$1 tag=$2 prog=$3 want=$4 rc; shift 4
        rc=$(ms_split=1 ms_run "$fe" "$tag" "$prog" "$@")
        [[ "$rc" == "$want" ]] || ms_faults+=("$tag: status $rc, wanted $want")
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

        # GH #652: printf. Raw bytes on stdout, none in the log; arguments read at the OUT.
        for fe in headless qt sdl; do
            ms_pf "$fe" "pf-$fe" pf 3 "${P[@]}"
            cmp -s "$ms_dir/pf-$fe.out" "$ms_dir/pf.want" ||
                ms_faults+=("pf-$fe: stdout is not exactly the format's bytes: $(head -c 200 "$ms_dir/pf-$fe.out" | od -c | head -3 | tr -s ' ' | tr '\n' '|')")
            ! grep -qF 'PC=800A' "$ms_dir/pf-$fe.log" || ms_faults+=("pf-$fe: the output is in the log")
        done
        printf 'junk' > "$ms_dir/pf.txt"
        ms_pf headless pf-file pf 3 "${P[@]}" --magic-script-port-file "$ms_dir/pf.txt"
        cmp -s "$ms_dir/pf.txt" "$ms_dir/pf.want" || ms_faults+=("pf-file: FILE is not the bytes alone (junk not truncated?)")
        [[ ! -s "$ms_dir/pf-file.out" ]] || ms_faults+=("pf-file: stdout is not empty")
        printf 'junk' > "$ms_dir/pf2.txt"
        ms_pf headless pf-app pf 3 "${P[@]}" --magic-script-port-file "$ms_dir/pf2.txt" --magic-script-port-file-append
        { printf 'junk'; cat "$ms_dir/pf.want"; } | cmp -s - "$ms_dir/pf2.txt" ||
            ms_faults+=("pf-app: FILE is not junk + the bytes")
        ms_pf headless pf-bad pfbad 1 "${P[@]}"
        grep -qF 'printf' "$ms_dir/pf-bad.log" && grep -qF 'not supported' "$ms_dir/pf-bad.log" ||
            ms_faults+=("pf-bad: the log does not say printf ... not supported")
        [[ ! -s "$ms_dir/pf-bad.out" ]] || ms_faults+=("pf-bad: stdout is not empty")

        if [[ ${#ms_faults[@]} -gt 0 ]]; then
            fail_row " ($(IFS=';'; echo "${ms_faults[*]}"))"
        else
            pass_row " (exit [N] ends the run with N in headless, Qt and SDL; an invalid line gives 1; inert without the option; a missed capture names the exit; printf writes raw bytes to stdout or FILE, appending with -append)"
        fi
    fi
fi

[[ "${BASH_SOURCE[0]}" != "$0" ]] || standalone_summary
