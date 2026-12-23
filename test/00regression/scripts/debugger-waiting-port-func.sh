#!/usr/bin/env bash
# One functional test of the regression suite. Sourced by regression.sh (the
# driver); also directly executable — the lib then self-initializes and
# standalone_summary prints the totals.
# shellcheck source=test/00regression/test-functions.inc
set -euo pipefail
source "$(dirname "${BASH_SOURCE[0]}")/../test-functions.inc"
# shellcheck source=test/00regression/debugger-start-functions.inc
source "$(dirname "${BASH_SOURCE[0]}")/../debugger-start-functions.inc"

# GH #621: `--debugger`'s `debugger: waiting for a debugger on <proto> <addr>:<port>` line names the
# endpoint the server BOUND, text-equal to that server's own `<proto>: listening on <addr>:<port>`
# line (the oracle of every leg; no value is computed here). It used to print the configured port,
# so `--<proto>-port 0` said `:0`, and the raw `--debug-listen-address` text.
#   1. headless, all three servers on port 0: per protocol one listening and one waiting line,
#      equal, the port non-zero;
#   2. the same on the SDL-only binary;
#   3. `--debug-listen-address 127.1` (inet_aton form): the waiting line carries the normalised
#      `127.0.0.1`, as the listening line does (or the platform refuses the spelling, documented);
#   4. `--debug-listen-address ::1`: equal to the listening line (or no IPv6 loopback: the documented
#      bind error);
#   5. the Qt GUI, whose debugger window IS the debugger: no waiting line at all.
if want debugger-waiting-port-func; then
    begin_func debugger-waiting-port-func
    fails=()
    notes=()

    # wp_launch <log> <cmd...>: run in the background, return once the stop line is in (the waiting
    # lines are written before it) or the process has died; the caller ends it with wp_end.
    wp_launch() {
        local log=$1 i
        shift
        LANG=C timeout --foreground --kill-after=5s 120s "$@" >"$log" 2>&1 &
        WP_PID=$!
        for i in $(seq 1 900); do
            grep -aq "debugger: stopped at" "$log" && return 0
            kill -0 "$WP_PID" 2>/dev/null || return 1
            sleep 0.1
        done
        return 1
    }
    wp_end() {
        kill -TERM "$WP_PID" 2>/dev/null || true
        wait "$WP_PID" 2>/dev/null || true
    }
    # wp_lines <log> <proto> <which>: the endpoint texts of that line kind, one per line, CR stripped.
    wp_lines() {
        if [[ $3 == listening ]]; then
            sed -n "s/.*$2: listening on \(.*\)\$/\1/p" "$1" | tr -d '\r'
        else
            sed -n "s/.*debugger: waiting for a debugger on $2 \(.*\)\$/\1/p" "$1" | tr -d '\r'
        fi
    }
    # wp_check <label> <log> <port-nonzero:1|0> <protos...>: one listening and one waiting line per
    # protocol, equal; with the first argument 1 the port must not be 0.
    wp_check() {
        local label=$1 log=$2 nz=$3 p l w
        shift 3
        for p in "$@"; do
            l=$(wp_lines "$log" "$p" listening)
            w=$(wp_lines "$log" "$p" waiting)
            if [[ -z $l || $l == *$'\n'* ]]; then
                fails+=("$label: $p: not exactly one listening line ($(tail -n 3 "$log" | tr '\n' ' '))")
            elif [[ -z $w || $w == *$'\n'* ]]; then
                fails+=("$label: $p: not exactly one waiting line (listening '$l')")
            elif [[ $w != "$l" ]]; then
                fails+=("$label: $p: waiting '$w' differs from listening '$l'")
            elif [[ $nz == 1 && ! $w =~ :[1-9][0-9]*$ ]]; then
                fails+=("$label: $p: the waiting port is not a bound one: '$w'")
            fi
        done
    }

    # wp_order <label> <log>: the waiting lines come in the order dzrp, zrcp, gdb.
    wp_order() {
        local got
        got=$(sed -n 's/.*debugger: waiting for a debugger on \([a-z]*\) .*/\1/p' "$2" | tr '\n' ' ')
        [[ $got == "dzrp zrcp gdb " ]] || fails+=("$1: waiting lines in the order '$got', not dzrp zrcp gdb")
    }

    ports=(--dzrp-port 0 --zrcp-port 0 --gdb-port 0)

    # 1: headless.
    log="$TMP_DIR/debugger-waiting-port-1.log"
    wp_launch "$log" "$JNEXT" --headless --machine 48k "${SD_CARD_ARGS[@]}" --debugger "${ports[@]}" ||
        fails+=("headless: no stop line: $(tail -n 3 "$log" | tr '\n' ' ')")
    wp_end
    wp_check headless "$log" 1 dzrp zrcp gdb
    wp_order headless "$log"

    # 2: SDL-only.
    sdl_bin="$JNEXT_SDL"
    if [[ ! -x "$sdl_bin" ]]; then
        fails+=("SDL-only binary not built: $sdl_bin; run 'make sdl-release'")
    else
        log="$TMP_DIR/debugger-waiting-port-2.log"
        wp_launch "$log" env -u WAYLAND_DISPLAY SDL_VIDEODRIVER=dummy SDL_AUDIODRIVER=dummy \
            "$sdl_bin" --silent "${SD_CARD_ARGS[@]}" --debugger "${ports[@]}" ||
            fails+=("SDL: no stop line: $(tail -n 3 "$log" | tr '\n' ' ')")
        wp_end
        wp_check SDL "$log" 1 dzrp zrcp gdb
        wp_order SDL "$log"
    fi

    # 3: a non-canonical IPv4 spelling.
    log="$TMP_DIR/debugger-waiting-port-3.log"
    if wp_launch "$log" "$JNEXT" --headless --machine 48k "${SD_CARD_ARGS[@]}" --debugger \
            --zrcp-port 0 --debug-listen-address 127.1; then
        wp_end
        wp_check "127.1" "$log" 1 zrcp
        [[ $(wp_lines "$log" zrcp waiting) == 127.0.0.1:* ]] ||
            fails+=("127.1: the waiting line is not the normalised 127.0.0.1")
        notes+=("127.1 accepted")
    else
        wp_end
        if grep -aq -- "--debug-listen-address: ADDR must be a numeric IP address" "$log"; then
            notes+=("127.1 refused by this platform, as documented")
        else
            fails+=("127.1: neither a stop nor the documented refusal: $(tail -n 3 "$log" | tr '\n' ' ')")
        fi
    fi

    # 4: IPv6 loopback.
    log="$TMP_DIR/debugger-waiting-port-4.log"
    if wp_launch "$log" "$JNEXT" --headless --machine 48k "${SD_CARD_ARGS[@]}" --debugger \
            --gdb-port 0 --debug-listen-address ::1; then
        wp_end
        wp_check "::1" "$log" 1 gdb
        [[ $(wp_lines "$log" gdb waiting) == \[* ]] ||
            fails+=("::1: the waiting address is not bracketed")
        notes+=("::1 bound")
    else
        wp_end
        if grep -aqE "gdb: cannot listen on \[(::1|0:0:0:0:0:0:0:1)\]:0 " "$log"; then
            notes+=("::1 not available on this host, as documented")
        else
            fails+=("::1: neither a stop nor the documented bind error: $(tail -n 3 "$log" | tr '\n' ' ')")
        fi
    fi

    # 5: Qt with its debugger window: the window is the debugger, nothing is waited on.
    log="$TMP_DIR/debugger-waiting-port-5.log"
    wp_launch "$log" env QT_QPA_PLATFORM=offscreen SDL_AUDIODRIVER=dummy "$JNEXT" "${SD_CARD_ARGS[@]}" \
        --silent --rewind-buffer-size 0 --debugger --zrcp-port 0 --load "$DBGSTART_NEX" ||
        fails+=("Qt: no stop line: $(tail -n 3 "$log" | tr '\n' ' ')")
    sleep 0.5
    wp_end
    ! grep -aq "waiting for a debugger" "$log" || fails+=("Qt: a waiting line with a debugger window")
    grep -aq "zrcp: listening on" "$log" || fails+=("Qt: --zrcp-port 0 never listened (the leg proves nothing)")

    if (( ${#fails[@]} == 0 )); then
        pass_row " (headless and SDL: dzrp, zrcp, gdb waiting lines equal their listening lines; ${notes[*]}; Qt: none)"
    else
        fail_row " (${fails[*]})"
    fi
fi

[[ "${BASH_SOURCE[0]}" != "$0" ]] || standalone_summary
