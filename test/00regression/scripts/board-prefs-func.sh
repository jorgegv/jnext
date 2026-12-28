#!/usr/bin/env bash
# One functional test of the regression suite. Sourced by regression.sh (the
# driver); also directly executable: the lib then self-initializes and
# standalone_summary prints the totals.
# shellcheck source=test/00regression/test-functions.inc
set -euo pipefail
source "$(dirname "${BASH_SOURCE[0]}")/../test-functions.inc"

# board-prefs-func (GH #656): the saved startup.board and the Preferences Board field in the Qt
# window. The unit rows install their own callbacks and the --headless rows skip the merge with
# the saved file, so only the shipped window shows that main.cpp and qt_app.cpp are wired. The
# oracle is NextREG 0x0F (the board issue: 00, 02, 03) read by a --script, and the saved file.
#
#   B1  saved board=issue5 (offscreen): the machine reads 03.
#   B2  the same file with --board issue2: 00, and the file, which the run saved (the loaded tape
#       is in [recent] files), still says issue5.
#   B3  under Xvfb, saved machine_type=48k and no board: the machine reads 00; Preferences
#       (Alt+P), Tab Tab to Board, Down (issue 4), then Tab on to the "Hide the screen" check box
#       and Return (the dialog's OK; OK has no key of its own under every Qt platform theme),
#       Yes: the restarted machine reads 02 and the file says issue4. The run is ended as soon
#       as the second read is logged.
#
# No `trap`, every timeout escalates to SIGKILL, xvfb-run -d with -noreset, and no pipeline ends
# in a quiet grep.
if want board-prefs-func; then
    begin_func board-prefs-func

    bp_dir="$TMP_DIR/board-prefs"
    rm -rf "$bp_dir"; mkdir -p "$bp_dir"
    bp_conf="$JNEXT_CONFIG_DIR/jnext.conf"
    bp_tap="$PROJECT_DIR/test/00regression/tap/slow_gap.tap"
    bp_faults=()
    printf 'on frame 10 do log "NR0F=${nextreg[0x0F]:x2}" end\n' > "$bp_dir/nr0f.jds"

    # bp_ids <log>: every NR 0x0F value logged, in order, joined by a space.
    bp_ids() { sed -n 's/.*NR0F=\([0-9a-f][0-9a-f]\).*/\1/p' "$1" | tr '\n' ' '; }

    # --- B1, B2 ---
    for bp_case in B1:03: B2:00:issue2; do
        IFS=: read -r bp_leg bp_want bp_cli <<<"$bp_case"
        printf '[startup]\nboard=issue5\n' > "$bp_conf"
        bp_args=()
        [[ -z "$bp_cli" ]] || bp_args=(--board "$bp_cli")
        QT_QPA_PLATFORM=offscreen \
        timeout --foreground --kill-after=5s 120s "$JNEXT" --silent --machine 48k \
            "${SD_CARD_ARGS[@]}" --rewind-buffer-size 0 --script "$bp_dir/nr0f.jds" "${bp_args[@]}" \
            --load "$bp_tap" --delayed-automatic-exit-frames 40 >"$bp_dir/$bp_leg.log" 2>&1 \
            || bp_faults+=("$bp_leg: the Qt run failed")
        bp_got=$(bp_ids "$bp_dir/$bp_leg.log")
        [[ "$bp_got" == "$bp_want " ]] || bp_faults+=("$bp_leg: NR 0x0F is '${bp_got}', want $bp_want")
        grep -qF "slow_gap.tap" "$bp_conf" || bp_faults+=("$bp_leg: the file was not rewritten during the run")
        grep -qx "board=issue5" "$bp_conf" || bp_faults+=("$bp_leg: the file lost board=issue5: $(tr '\n' ' ' < "$bp_conf")")
    done

    # --- B3 ---
    if ! command -v xvfb-run >/dev/null 2>&1 || ! command -v xdotool >/dev/null 2>&1; then
        bp_faults+=("B3: xvfb-run / xdotool are not installed (the test job installs both)")
    else
        printf '[startup]\nmachine_type=48k\n' > "$bp_conf"
        # No desktop variables: the Qt platform theme they pick changes button keys and the Tab
        # order. Without them a developer's desktop behaves as the CI container does.
        env -u WAYLAND_DISPLAY -u XDG_CURRENT_DESKTOP -u XDG_SESSION_DESKTOP -u DESKTOP_SESSION \
            -u KDE_FULL_SESSION -u KDE_SESSION_VERSION -u GNOME_DESKTOP_SESSION_ID \
            -u QT_QPA_PLATFORMTHEME -u QT_STYLE_OVERRIDE \
            QT_QPA_PLATFORM=xcb SDL_AUDIODRIVER=dummy \
        timeout --kill-after=5s 330s \
        xvfb-run -d --server-args="-screen 0 1280x1024x24 -noreset" bash -c '
            set -uo pipefail
            log="$1"; shift
            "$@" >"$log" 2>&1 &
            pid=$!
            # Both waits last as long as the run lives, up to 75 s each: the window saves
            # jnext.conf (an fdatasync on the UI thread of the window) before it asks, and on a busy disk
            # that alone takes tens of seconds.
            # reads <n>: wait until <n> NR 0x0F reads are logged.
            reads() {
                end=$((SECONDS + 75))
                while [ "$SECONDS" -lt "$end" ]; do
                    [ "$(grep -c "NR0F=" "$log")" -ge "$1" ] && return 0
                    kill -0 "$pid" 2>/dev/null || return 1
                    sleep 0.2
                done
                return 1
            }
            # window <title>: the id of the visible window of that name, waited for.
            window() {
                end=$((SECONDS + 75))
                while [ "$SECONDS" -lt "$end" ]; do
                    w=$(xdotool search --onlyvisible --name "$1" 2>/dev/null | head -1) || true
                    [ -n "$w" ] && { echo "$w"; return 0; }
                    kill -0 "$pid" 2>/dev/null || return 1
                    sleep 0.2
                done
                return 1
            }
            # send <window id> <key>...: focus it, then one key at a time.
            send() {
                xdotool windowfocus --sync "$1" 2>/dev/null || true
                shift
                for k in "$@"; do sleep 0.5; xdotool key "$k" 2>/dev/null || true; done
            }
            if reads 1 && main=$(window "ZX Spectrum Next Emulator"); then
                send "$main" alt+p
                if prefs=$(window "Preferences"); then
                    sleep 0.5
                    send "$prefs" Tab Tab Down Tab Tab Tab Tab Tab Return
                    if ask=$(window "Change Board"); then
                        send "$ask" alt+y
                        reads 2 || echo "no second read"
                    else
                        echo "no Change Board question"
                    fi
                else
                    echo "no Preferences window"
                fi
            else
                echo "no window or no first read"
            fi
            kill "$pid" 2>/dev/null
            wait "$pid" 2>/dev/null
            exit 0
        ' _ "$bp_dir/B3.log" "$JNEXT" --silent "${SD_CARD_ARGS[@]}" --rewind-buffer-size 0 \
            --script "$bp_dir/nr0f.jds" --delayed-automatic-exit-frames 15000 >"$bp_dir/B3.driver" 2>&1 \
            || bp_faults+=("B3: the run did not finish")
        bp_got=$(bp_ids "$bp_dir/B3.log")
        [[ "$bp_got" == "00 02 " ]] \
            || bp_faults+=("B3: NR 0x0F reads '${bp_got}', want '00 02' ($(tr '\n' ' ' < "$bp_dir/B3.driver"))")
        grep -qx "board=issue4" "$bp_conf" || bp_faults+=("B3: the file does not say board=issue4: $(tr '\n' ' ' < "$bp_conf")")
    fi

    if [[ ${#bp_faults[@]} -eq 0 ]]; then
        pass_row " (saved board=issue5 reads 03, --board issue2 over it 00 and the file keeps issue5; Preferences Board + Yes restarts on issue 4: 00 then 02)"
    else
        fail_row " ($(IFS=';'; echo "${bp_faults[*]}"))"
    fi
fi

[[ "${BASH_SOURCE[0]}" != "$0" ]] || standalone_summary
