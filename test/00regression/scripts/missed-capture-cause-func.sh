#!/usr/bin/env bash
# One functional test of the regression suite. Sourced by regression.sh (the
# driver); also directly executable — the lib then self-initializes and
# standalone_summary prints the totals.
# shellcheck source=test/00regression/test-functions.inc
set -euo pipefail
source "$(dirname "${BASH_SOURCE[0]}")/../test-functions.inc"
# shellcheck source=test/00regression/debugger-start-functions.inc
source "$(dirname "${BASH_SOURCE[0]}")/../debugger-start-functions.inc"

# missed-capture-cause-func: a --delayed-screenshot / --delayed-snapshot that
# was asked for and never taken names what ENDED the run (GH #622).
#
# WHY THIS ROW EXISTS. Each frontend's shutdown() reported the miss, but its
# text said what the frontend's author guessed had ended the run: headless
# blamed --delayed-automatic-exit even when a script `exit 0` at frame 50 had
# ended it (capture due at 200, automatic exit at 300), Qt always said the
# debugger was paused. The cause is now recorded where the loop ends (RunEnd,
# src/platform/run_end.h) and the first one wins.
#
# THE LEGS (every run: 48K, no rewind buffer; the exit status stays 1 for a
# miss, the signal's for a signal):
#   A  headless, script `exit 0` at frame 50, capture at 200, auto exit at 300:
#      the issue's own run, 150 frames short, never blames the automatic exit
#   B  the same through the SDL-only binary
#   C  the same with a --delayed-snapshot (.sna)
#   D  --benchmark 20 with a capture at 200
#   E  Qt, automatic exit at frame 30 before a capture at 5000: names the
#      automatic exit and no longer says the debugger was paused
#   F  a refused --break-at at each startup-stop site (power-on, --load, --inject,
#      --rzx-play) of each frontend: "the error above"
#   K  the automatic exit before the capture: the pre-fix headless line byte for
#      byte, and the SDL-only binary the same
#   G/H/I  SIGTERM with a capture outstanding, in headless, SDL-only and Qt:
#      qs_case's own checks (dies BY the signal, one "received: quitting")
#      plus the cause named
#   J  a .jns --delayed-snapshot no longer ends the headless run: the later
#      screenshot is taken and the run exits 0 at its own bound
# The Qt window close is covered by the unit rows RUNEND-05 and SDLT-18.
if want missed-capture-cause-func; then
    begin_func missed-capture-cause-func

    mc_dir="$TMP_DIR/missed-capture-cause"
    rm -rf "$mc_dir"; mkdir -p "$mc_dir"
    mc_faults=()
    qs_dir="$mc_dir"
    qs_sdl="$JNEXT_SDL"
    qs_rc=0
    qs_faults=()
    source "$(dirname "${BASH_SOURCE[0]}")/quit-signal-functions.inc"

    jds="$mc_dir/exit50.jds"
    echo 'on frame 50 do exit 0 end' >"$jds"

    # mc_run <tag> <want-rc> <env-or-binary...> -- <args...>; sets mc_out.
    # The binary line is whatever precedes "--".
    mc_run() {
        local tag=$1 want=$2 rc=0
        shift 2
        local pre=()
        while [[ $1 != -- ]]; do pre+=("$1"); shift; done
        shift
        mc_out=$(LANG=C timeout --foreground --kill-after=5s 90s "${pre[@]}" "$@" 2>&1) || rc=$?
        [[ $rc -eq $want ]] || mc_faults+=("$tag: exit $rc, want $want")
    }
    mc_has() {   # <tag> <needle>
        grep -aqF -- "$2" <<<"$mc_out" && return 0
        local got
        got=$(grep -aF "NO s" <<<"$mc_out" | head -n 1 | cut -c1-400) || true
        mc_faults+=("$1: log lacks '$2' (got: ${got:-no NO-capture line})")
    }
    mc_lacks() {   # <tag> <needle>
        ! grep -aqF -- "$2" <<<"$mc_out" || mc_faults+=("$1: log has '$2'")
    }
    mc_nofile() {   # <tag> <file>
        [[ ! -e "$2" ]] || mc_faults+=("$1: wrote $2")
    }

    common=(--machine 48k --rewind-buffer-size 0 "${SD_CARD_ARGS[@]}")

    # A: headless script exit
    mc_run A 1 "$JNEXT" -- --headless "${common[@]}" --script "$jds" \
        --delayed-screenshot "$mc_dir/a.png" --delayed-screenshot-frames 200 \
        --delayed-automatic-exit-frames 300
    mc_nofile A "$mc_dir/a.png"
    mc_has A "a script exit (status 0) ended the run 150 frame(s) before the capture was due"
    mc_lacks A "--delayed-automatic-exit fired"

    # B: SDL-only script exit
    if [[ ! -x "$JNEXT_SDL" ]]; then
        mc_faults+=("B: SDL-only binary not built: $JNEXT_SDL; run 'make sdl-release'")
    else
        mc_run B 1 env -u WAYLAND_DISPLAY SDL_VIDEODRIVER=dummy SDL_AUDIODRIVER=dummy "$JNEXT_SDL" -- \
            --silent "${common[@]}" --script "$jds" \
            --delayed-screenshot "$mc_dir/b.png" --delayed-screenshot-frames 200 \
            --delayed-automatic-exit-frames 300
        mc_nofile B "$mc_dir/b.png"
        mc_has B "a script exit (status 0) ended the run 150 frame(s) before the capture was due"
        mc_lacks B "--delayed-automatic-exit fired"
    fi

    # C: headless snapshot cut off by the script exit
    mc_run C 1 "$JNEXT" -- --headless "${common[@]}" --script "$jds" \
        --delayed-snapshot "$mc_dir/c.sna" --delayed-snapshot-frames 200 \
        --delayed-automatic-exit-frames 300
    mc_nofile C "$mc_dir/c.sna"
    mc_has C "--delayed-snapshot: NO snapshot was written to '$mc_dir/c.sna'; a script exit (status 0) ended the run 150 frame(s) before the save was due. Exiting non-zero."
    mc_lacks C "--delayed-automatic-exit fired"

    # D: --benchmark
    mc_run D 1 "$JNEXT" -- --headless "${common[@]}" --benchmark 20 \
        --delayed-screenshot "$mc_dir/d.png" --delayed-screenshot-frames 200
    mc_nofile D "$mc_dir/d.png"
    mc_has D "--benchmark ended the run"

    # E: Qt, the automatic exit before the capture point
    mc_run E 1 env QT_QPA_PLATFORM=offscreen SDL_AUDIODRIVER=dummy "$JNEXT" -- \
        "${common[@]}" --delayed-screenshot "$mc_dir/e.png" --delayed-screenshot-frames 5000 \
        --delayed-automatic-exit-frames 30
    mc_nofile E "$mc_dir/e.png"
    mc_has E "--delayed-automatic-exit fired"
    mc_has E "before the capture was due"
    mc_lacks E "came due while the debugger was paused"

    # F: a refused --break-at ends the run at each of the startup-stop sites of each
    # frontend: power-on (no program), the --load landing, the --inject landing and
    # the --rzx-play landing.
    printf '\311' >"$mc_dir/inj.bin"
    # a valid recording to play (a failed load never refuses the stop: it waits)
    timeout --foreground --kill-after=5s 120s "$JNEXT" --headless "${common[@]}" \
        --rzx-record "$mc_dir/in.rzx" --delayed-automatic-exit-frames 60 >"$mc_dir/mkrzx.log" 2>&1 || true
    [[ -s "$mc_dir/in.rzx" ]] || mc_faults+=("F: could not record the .rzx fixture")
    for fe in headless sdl qt; do
        case $fe in
            headless) fpre=("$JNEXT"); fpost=(--headless) ;;
            sdl)      fpre=(env -u WAYLAND_DISPLAY SDL_VIDEODRIVER=dummy SDL_AUDIODRIVER=dummy "$JNEXT_SDL"); fpost=(--silent) ;;
            qt)       fpre=(env QT_QPA_PLATFORM=offscreen SDL_AUDIODRIVER=dummy "$JNEXT"); fpost=() ;;
        esac
        for form in poweron load inject rzx; do
            case $form in
                poweron) fargs=() ;;
                load)    fargs=(--load "$DBGSTART_NEX") ;;
                inject)  fargs=(--inject "$mc_dir/inj.bin" --inject-org 8000 --inject-pc 8000) ;;
                rzx)     fargs=(--rzx-play "$mc_dir/in.rzx") ;;
            esac
            ft="F-$fe-$form"
            # Qt: power-on and rzx share stop_failed; SDL and headless have a site of each.
            [[ $fe != sdl || -x "$JNEXT_SDL" ]] || continue
            mc_run "$ft" 1 "${fpre[@]}" -- ${fpost[@]+"${fpost[@]}"} "${common[@]}" --break-at no_such_symbol_622 \
                ${fargs[@]+"${fargs[@]}"} \
                --delayed-screenshot "$mc_dir/$ft.png" --delayed-screenshot-frames 5000 \
                --delayed-automatic-exit-frames 6000
            mc_nofile "$ft" "$mc_dir/$ft.png"
            mc_has "$ft" "the error above ended the run"
        done
    done

    # K: the automatic exit before the capture is due: the pre-fix headless line,
    # byte for byte (149 is the count the unfixed build printed, 70e5154b2), and
    # the SDL-only binary the same.
    kline="--delayed-automatic-exit fired 149 frame(s) before the capture was due. Exiting non-zero."
    mc_run K-headless 1 "$JNEXT" -- --headless "${common[@]}" \
        --delayed-screenshot "$mc_dir/k1.png" --delayed-screenshot-frames 200 \
        --delayed-automatic-exit-frames 50
    mc_nofile K-headless "$mc_dir/k1.png"
    mc_has K-headless "--delayed-screenshot: NO screenshot was written to '$mc_dir/k1.png' (layers: all); $kline"
    if [[ -x "$JNEXT_SDL" ]]; then
        mc_run K-sdl 1 env -u WAYLAND_DISPLAY SDL_VIDEODRIVER=dummy SDL_AUDIODRIVER=dummy "$JNEXT_SDL" -- \
            --silent "${common[@]}" \
            --delayed-screenshot "$mc_dir/k2.png" --delayed-screenshot-frames 200 \
            --delayed-automatic-exit-frames 50
        mc_nofile K-sdl "$mc_dir/k2.png"
        mc_has K-sdl "--delayed-screenshot: NO screenshot was written to '$mc_dir/k2.png' (layers: all); $kline"
    fi

    # G/H/I: SIGTERM with a capture outstanding
    qs_case headless mc-headless-term TERM --delayed-screenshot "$mc_dir/g.png" --delayed-screenshot-frames 100000000
    qs_case sdl      mc-sdl-term      TERM --delayed-screenshot "$mc_dir/h.png" --delayed-screenshot-frames 100000000
    qs_case qt       mc-qt-term       TERM --delayed-screenshot "$mc_dir/i.png" --delayed-screenshot-frames 100000000
    for t in mc-headless-term mc-sdl-term mc-qt-term; do
        if [[ -f "$mc_dir/$t.log" ]]; then
            mc_out=$(<"$mc_dir/$t.log")
            mc_has "$t" "SIGTERM ended the run"
            mc_has "$t" "before the capture was due"
        else
            mc_faults+=("$t: no log")
        fi
    done

    # J: a .jns delayed snapshot no longer ends the run
    mc_run J 0 "$JNEXT" -- --headless "${common[@]}" \
        --delayed-snapshot "$mc_dir/j.jns" --delayed-snapshot-frames 20 \
        --delayed-screenshot "$mc_dir/j.png" --delayed-screenshot-frames 40 \
        --delayed-automatic-exit-frames 60
    [[ -s "$mc_dir/j.jns" ]] || mc_faults+=("J: no j.jns")
    [[ -s "$mc_dir/j.png" ]] || mc_faults+=("J: no j.png (the .jns snapshot ended the run)")
    mc_lacks J "NO screenshot was written"

    faults=(${mc_faults[@]+"${mc_faults[@]}"} ${qs_faults[@]+"${qs_faults[@]}"})
    if [[ ${#faults[@]} -gt 0 ]]; then
        fail_row " ($(IFS=';'; echo "${faults[*]}"))"
        show_output "last run" "${mc_out:-}"
    else
        pass_row " (script exit, benchmark, auto exit, refused startup, SIGTERM in three frontends and a .jns snapshot: each missed capture names its real cause)"
    fi
fi

[[ "${BASH_SOURCE[0]}" != "$0" ]] || standalone_summary
