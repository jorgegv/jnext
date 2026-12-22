#!/usr/bin/env bash
# One functional test of the regression suite. Sourced by regression.sh (the
# driver); also directly executable: the lib then self-initializes and
# standalone_summary prints the totals.
# shellcheck source=test/00regression/test-functions.inc
set -euo pipefail
source "$(dirname "${BASH_SOURCE[0]}")/../test-functions.inc"

# GH #643 - instant boot, the launch wiring of src/main.cpp. instant_boot_test pins the decision
# table (instant_boot.h) and instant-boot-func the recording against the real card; neither
# reaches the terms main.cpp feeds the table or the use it makes of the answer, so this row runs
# the real binaries and reads their log ("the unit rows pin the rules; this row pins that they are
# connected", as fast-boot-func does for fast boot).
#
#   P  headless --instant-boot: records the boot into this row's cache and reports the restore
#      frame F every later leg uses
#   A  Qt, the SAVED preference: jnext.conf [startup] instant_boot=true, a plain Next start:
#      restored. The same with --set startup.instant_boot=false: `instant boot: off (off)`,
#      nothing restored
#   B  the SDL-only build and --headless, --set startup.instant_boot=true: restored
#   C  --instant-boot declined with its reason: --load, --inject, --rzx-play (a program is
#      loaded at start), --machine 48k (not the Next machine), --no-sdcard (no SD card is mounted)
#   D  Qt windowed, --fast-boot 15 --instant-boot: the window is shortened by the restore frame,
#      15 s = 750 frames, 750 - F frames armed
#   E  --cpu-speed with --instant-boot: NR 0x07 at the first frame after the restore is the
#      recording's own, not the starting speed the option writes
#
# Each windowed run is ended with SIGTERM once its line is seen. No `trap`, every timeout
# escalates to SIGKILL, xvfb-run -d with -noreset, and no pipeline ends in a quiet grep.
if want instant-boot-wiring-func; then
    begin_func instant-boot-wiring-func

    iw_dir="$TMP_DIR/instant-boot-wiring"
    rm -rf "$iw_dir"; mkdir -p "$iw_dir"
    iw_sdl="$JNEXT_SDL"
    iw_conf="$JNEXT_CONFIG_DIR/jnext.conf"
    iw_faults=()
    iw_common=(--machine next ${SD_CARD_ARGS[@]+"${SD_CARD_ARGS[@]}"} --sdcard-readonly --rtc "$NEXTZXOS_RTC")

    iw_has() { grep -qF -- "$2" "$1" 2>/dev/null; }
    iw_frame() { sed -n 's/.*instant boot: .*(machine frame \([0-9][0-9]*\)).*/\1/p' "$1" | head -1; }

    # One windowed run: $1 binary, $2 log, $3 pattern to wait for, then jnext's arguments.
    # shellcheck disable=SC2016
    iw_win() {
        local bin="$1" log="$2" pat="$3"; shift 3
        rm -f "$log"
        env -u WAYLAND_DISPLAY QT_QPA_PLATFORM=xcb SDL_VIDEODRIVER=x11 SDL_AUDIODRIVER=dummy \
        timeout --kill-after=5s 240s \
        xvfb-run -d --server-args="-screen 0 1280x1024x24 -noreset" bash -c '
            set -uo pipefail
            bin="$1"; log="$2"; pat="$3"; shift 3
            "$bin" "$@" >"$log" 2>&1 &
            pid=$!
            for _ in $(seq 1 1100); do
                grep -q "$pat" "$log" 2>/dev/null && break
                sleep 0.2
            done
            sleep 1
            kill -TERM "$pid" 2>/dev/null
            wait "$pid" 2>/dev/null
            exit 0
        ' _ "$bin" "$log" "$pat" "$@" >/dev/null 2>&1 || true
    }
    # One headless run: $1 log, then jnext's arguments.
    iw_head() {
        local log="$1"; shift
        timeout --foreground --kill-after=5s 300s "$JNEXT" --headless "$@" >"$log" 2>&1 || true
    }

    if ! command -v xvfb-run &>/dev/null; then
        skip_row " (xvfb-run not available; a windowed frontend needs a display)"
    elif [[ ! -x "$iw_sdl" ]]; then
        fail_row " (SDL-only binary not built: $iw_sdl; run 'make sdl-release')"
    else
        rm -rf "${JNEXT_CONFIG_DIR:?}/warm-start"

        # --- P: record, learn F ---
        iw_head "$iw_dir/p.log" "${iw_common[@]}" --instant-boot --delayed-automatic-exit-frames 3
        iw_has "$iw_dir/p.log" "instant boot: recorded the firmware boot" \
            || iw_faults+=("P: the priming run did not record the boot")
        iw_head "$iw_dir/p2.log" "${iw_common[@]}" --instant-boot --delayed-automatic-exit-frames 3
        iw_f=$(iw_frame "$iw_dir/p2.log")
        [[ -n "$iw_f" ]] || iw_faults+=("P: the second run names no restore frame")
        iw_f=${iw_f:-486}

        # --- A: Qt, the saved preference, and --set over it ---
        printf '[startup]\ninstant_boot=true\n' > "$iw_conf"
        iw_win "$JNEXT" "$iw_dir/a.log" "instant boot: " "${iw_common[@]}"
        iw_has "$iw_dir/a.log" "instant boot: restored the firmware boot from" \
            || iw_faults+=("A: the saved Preference did not restore the boot")
        iw_win "$JNEXT" "$iw_dir/a2.log" "instant boot: " "${iw_common[@]}" --set startup.instant_boot=false
        iw_has "$iw_dir/a2.log" "instant boot: off (off)" \
            || iw_faults+=("A2: --set startup.instant_boot=false over the saved Preference left no 'off (off)' line")
        if iw_has "$iw_dir/a2.log" "instant boot: restored"; then
            iw_faults+=("A2: restored although --set startup.instant_boot=false")
        fi
        rm -f "$iw_conf"

        # --- B: SDL-only build and headless, --set ---
        iw_win "$iw_sdl" "$iw_dir/b.log" "instant boot: " "${iw_common[@]}" --set startup.instant_boot=true
        iw_has "$iw_dir/b.log" "instant boot: restored the firmware boot from" \
            || iw_faults+=("B: SDL: --set startup.instant_boot=true did not restore")
        iw_head "$iw_dir/b2.log" "${iw_common[@]}" --set startup.instant_boot=true --delayed-automatic-exit-frames 3
        iw_has "$iw_dir/b2.log" "instant boot: restored the firmware boot from" \
            || iw_faults+=("B: headless: --set startup.instant_boot=true did not restore")

        # --- C: every decline arm ---
        printf '\xc9' > "$iw_dir/inject.bin"
        iw_head "$iw_dir/c-mkrzx.log" --machine 48k --rzx-record "$iw_dir/in.rzx" --delayed-automatic-exit-frames 60
        [[ -s "$iw_dir/in.rzx" ]] || iw_faults+=("C: could not record the .rzx fixture")
        # iw_decline NAME REASON jnext-args...
        iw_decline() {
            local name="$1" reason="$2"; shift 2
            local log="$iw_dir/c-$name.log"
            iw_head "$log" "$@" --instant-boot --delayed-automatic-exit-frames 3
            grep -qE "warning.*instant boot: off \($reason\)" "$log" 2>/dev/null \
                || iw_faults+=("C $name: no warn line 'instant boot: off ($reason)'")
            if iw_has "$log" "instant boot: restored"; then iw_faults+=("C $name: restored although declined"); fi
        }
        iw_decline load    "a program is loaded at start" "${iw_common[@]}" --load "$PROJECT_DIR/test/00regression/nex/tilemap_demo.nex"
        iw_decline inject  "a program is loaded at start" "${iw_common[@]}" --inject "$iw_dir/inject.bin"
        iw_decline rzxplay "a program is loaded at start" "${iw_common[@]}" --rzx-play "$iw_dir/in.rzx"
        iw_decline m48k    "not the Next machine" --machine 48k ${SD_CARD_ARGS[@]+"${SD_CARD_ARGS[@]}"} --sdcard-readonly
        # --no-sdcard needs --load of a .nex, so the program arm would also apply: the no-card arm comes first.
        iw_decline nocard  "no SD card is mounted" --machine next --no-sdcard --load "$PROJECT_DIR/test/00regression/nex/tilemap_demo.nex"

        # --- D: fast boot's window is shortened by the restore frame ---
        iw_want=$((750 - iw_f))
        iw_win "$JNEXT" "$iw_dir/d.log" "fast boot: " "${iw_common[@]}" --fast-boot 15 --instant-boot
        iw_has "$iw_dir/d.log" "instant boot: restored the firmware boot from" \
            || iw_faults+=("D: the windowed Qt run did not restore")
        iw_has "$iw_dir/d.log" "fast boot: the first 15 s ($iw_want frames) run at maximum speed" \
            || iw_faults+=("D: no armed line for $iw_want frames (15 s minus the restore frame $iw_f)")

        # --- E: the starting CPU speed is replaced by the recording's own ---
        printf 'on frame %s once do log "SPEED ${nextreg[0x07]:x2}" end\n' "$((iw_f + 1))" > "$iw_dir/speed.jds"
        iw_head "$iw_dir/e0.log" "${iw_common[@]}" --instant-boot --script "$iw_dir/speed.jds" --delayed-automatic-exit-frames 8
        iw_head "$iw_dir/e1.log" "${iw_common[@]}" --instant-boot --cpu-speed 3.5 --script "$iw_dir/speed.jds" --delayed-automatic-exit-frames 8
        iw_s0=$(sed -n 's/.*SPEED \([0-9a-f][0-9a-f]\).*/\1/p' "$iw_dir/e0.log" | head -1)
        iw_s1=$(sed -n 's/.*SPEED \([0-9a-f][0-9a-f]\).*/\1/p' "$iw_dir/e1.log" | head -1)
        if [[ -z "$iw_s0" || -z "$iw_s1" ]]; then
            iw_faults+=("E: the script logged no NR 0x07 (plain '$iw_s0', --cpu-speed 3.5 '$iw_s1')")
        elif [[ "$iw_s0" != "$iw_s1" ]]; then
            iw_faults+=("E: --cpu-speed 3.5 changed NR 0x07 after the restore ($iw_s0 -> $iw_s1); the recording's speed should win")
        elif (( (0x$iw_s0 & 3) == 0 )); then
            iw_faults+=("E: the recording's own speed is already 3.5 MHz ($iw_s0): the leg cannot tell the two apart")
        fi

        rm -rf "${JNEXT_CONFIG_DIR:?}/warm-start" "$iw_conf"
        if [[ ${#iw_faults[@]} -eq 0 ]]; then
            pass_row " (Qt saved preference and --set over it, SDL and headless --set, every decline arm, fast boot's window shortened by the restore frame, the recording's CPU speed wins)"
        else
            fail_row " ($(IFS=';'; echo "${iw_faults[*]}"))"
            for iw_l in p2 a a2 b b2 c-load c-inject c-rzxplay c-m48k c-nocard d e0 e1; do
                [[ -f "$iw_dir/$iw_l.log" ]] && show_output "$iw_l" "$(cat "$iw_dir/$iw_l.log")" 'instant boot|fast boot|SPEED|\[error\]|\[warning\]'
            done
        fi
    fi
fi

[[ "${BASH_SOURCE[0]}" != "$0" ]] || standalone_summary
