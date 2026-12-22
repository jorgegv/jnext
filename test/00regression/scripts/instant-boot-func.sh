#!/usr/bin/env bash
# One functional test of the regression suite. Sourced by regression.sh (the
# driver); also directly executable: the lib then self-initializes and
# standalone_summary prints the totals.
# shellcheck source=test/00regression/test-functions.inc
set -euo pipefail
source "$(dirname "${BASH_SOURCE[0]}")/../test-functions.inc"

# GH #643 - instant boot, end to end: a plain Next start restores a recording of the firmware
# boot (taken at its handover to NextZXOS) and runs NextZXOS's own start-up live. The unit suite
# (test/warm_start/instant_boot_test.cpp) proves the restored machine is byte-identical to a
# normal boot; this row proves the real binaries reach it, against the real card, with the
# card changes a user makes.
#
#   A  cold: --instant-boot records the boot (log) and caches it; the screenshot at machine
#      frame 577 is the committed boot-nextzxos-welcome reference, 0 px
#   B  warm: the same command restores it (log), records nothing, same screenshot, 0 px
#   E  --warm-start-regenerate --instant-boot records again over a valid cache
#   F  a card with no firmware: an error line, a normal boot, nothing cached, exit 0
#   G  Qt (offscreen): --instant-boot reaches the Qt frontend and restores
#   C  an edit to a /NEXTZXOS file (AUTOEXEC.1ST, one byte) is still a hit, and the machine at
#      a later frame equals a normal boot of the edited card (screenshots, 0 px)
#   D  an edit to a file the firmware reads (CONFIG.INI, one byte) is a miss and re-records
#   H  an edit to enAltZX.rom (a ROM the host extracts at power-on, not a sector the guest
#      reads as such) is a miss: the power-on digest is part of the key
#
# The legs that write the card use mtools on THIS row's clone (private-sd). The partition starts
# at byte 32256 on the distribution card, as bug-report-card-func has it.
if want instant-boot-func; then
    begin_func instant-boot-func

    ib_faults=()
    for tool in mcopy; do
        command -v "$tool" &>/dev/null || ib_faults+=("tool $tool absent: install mtools")
    done
    ib_dir="$TMP_DIR/instant-boot"
    rm -rf "$ib_dir"; mkdir -p "$ib_dir"
    ib_cache_dir="${JNEXT_CONFIG_DIR:-$HOME/.jnext}/warm-start"
    ib_card="$RUN_DIR/sdcard/${SD_CARD_NAME}"
    ib_ref="test/00regression/img/boot-nextzxos-welcome-reference.png"
    ib_off=32256
    export MTOOLS_SKIP_CHECK=1

    # One headless run: $1 log, $2 screenshot ("" = none), $3 the machine frame to shoot at, then
    # jnext's own arguments. The screenshot delay counts frames this frontend runs, so it is the
    # machine frame minus the one the restore left (read back from the log of this very run
    # needs the run to be over: use the frame the restore reports in a first dry call). A plain
    # boot (no restore) shoots at the machine frame itself.
    ib_run() {
        local log="$1" shot="$2" frame="$3"; shift 3
        local args=(--headless --machine next ${SD_CARD_ARGS[@]+"${SD_CARD_ARGS[@]}"} --sdcard-readonly --rtc "$NEXTZXOS_RTC")
        [[ -z "$shot" ]] || args+=(--delayed-screenshot "$shot" --delayed-screenshot-frames "$frame" \
                                   --delayed-automatic-exit-frames $((frame + 3)))
        timeout --foreground --kill-after=5s 300s "$JNEXT" "${args[@]}" "$@" >"$log" 2>&1 || true
    }
    # The machine frame the restore left, from a log: "(machine frame 486)".
    ib_frame() { sed -n 's/.*instant boot: .*(machine frame \([0-9][0-9]*\)).*/\1/p' "$1" | head -1; }
    ib_has() { grep -qF -- "$2" "$1" 2>/dev/null; }

    if [[ "${#ib_faults[@]}" -eq 0 && ! -f "$ib_card" ]]; then
        skip_row " (no SD-card image clone for this run)"
    elif [[ "${#ib_faults[@]}" -eq 0 ]]; then
        rm -rf "$ib_cache_dir"

        # --- A: cold ---
        # The first run has no frame to subtract yet: shoot a throwaway to learn it, then the real one.
        ib_run "$ib_dir/a0.log" "" 0 --instant-boot --delayed-automatic-exit-frames 3
        ib_has "$ib_dir/a0.log" "instant boot: cold-booting the firmware" \
            || ib_faults+=("A: a cold cache did not boot the firmware to record it")
        ib_has "$ib_dir/a0.log" "instant boot: recorded the firmware boot" \
            || ib_faults+=("A: the boot was not recorded and cached")
        compgen -G "$ib_cache_dir/boot-m*.jwss" >/dev/null || ib_faults+=("A: no boot-m<N>.jwss was written to $ib_cache_dir")
        if compgen -G "$ib_cache_dir/*.tmp" >/dev/null; then ib_faults+=("A: a .tmp file was left behind"); fi
        ib_f=$(ib_frame "$ib_dir/a0.log")
        [[ -n "$ib_f" ]] || ib_faults+=("A: the log names no restore frame")
        ib_f=${ib_f:-486}
        ib_run "$ib_dir/a.log" "$ib_dir/a.png" $((577 - ib_f)) --instant-boot
        if [[ -f "$ib_dir/a.png" ]]; then
            [[ "$(png_diff "$ib_dir/a.png" "$ib_ref")" == "0" ]] \
                || ib_faults+=("A: the instant boot's screenshot at machine frame 577 differs from boot-nextzxos-welcome")
        else
            ib_faults+=("A: no screenshot was written")
        fi

        # --- B: warm ---
        ib_run "$ib_dir/b.log" "$ib_dir/b.png" $((577 - ib_f)) --instant-boot
        ib_has "$ib_dir/b.log" "instant boot: restored the firmware boot from" \
            || ib_faults+=("B: the second run did not restore the cached boot")
        ib_has "$ib_dir/b.log" "cold-booting the firmware" \
            && ib_faults+=("B: the second run recorded again although a cache was present")
        if [[ -f "$ib_dir/b.png" ]]; then
            [[ "$(png_diff "$ib_dir/b.png" "$ib_ref")" == "0" ]] \
                || ib_faults+=("B: the restored boot's screenshot at machine frame 577 differs from boot-nextzxos-welcome")
        else
            ib_faults+=("B: no screenshot was written")
        fi

        # --- E: regenerate ---
        ib_run "$ib_dir/e.log" "" 0 --instant-boot --warm-start-regenerate --delayed-automatic-exit-frames 3
        ib_has "$ib_dir/e.log" "instant boot: recorded the firmware boot" \
            || ib_faults+=("E: --warm-start-regenerate did not record again")

        # --- F: a card with no firmware ---
        ib_junk="$ib_dir/no-firmware.img"
        ib_junk_cfg="$ib_dir/junk-cfg"
        mkdir -p "$ib_junk_cfg"
        dd if=/dev/zero of="$ib_junk" bs=1024 count=1024 status=none
        ib_f_rc=0
        JNEXT_CONFIG_DIR="$ib_junk_cfg" timeout --foreground --kill-after=5s 300s "$JNEXT" --headless \
            --machine next --sdcard "$ib_junk" --rtc "$NEXTZXOS_RTC" --instant-boot \
            --delayed-automatic-exit-frames 5 >"$ib_dir/f.log" 2>&1 || ib_f_rc=$?
        grep -qE "instant boot: .*(booting normally|not recording)" "$ib_dir/f.log" \
            || ib_faults+=("F: a card with no firmware fell back to a normal boot SILENTLY")
        [[ "$ib_f_rc" == "0" ]] || ib_faults+=("F: the fallback run exited $ib_f_rc")
        if compgen -G "$ib_junk_cfg/warm-start/boot-m*.jwss" >/dev/null; then
            ib_faults+=("F: a boot that failed was CACHED")
        fi
        rm -rf "$ib_junk_cfg" "$ib_junk"

        # --- G: the Qt frontend ---
        ib_g_rc=0
        env -u WAYLAND_DISPLAY QT_QPA_PLATFORM=offscreen timeout --foreground --kill-after=5s 300s "$JNEXT" \
            --machine next ${SD_CARD_ARGS[@]+"${SD_CARD_ARGS[@]}"} --sdcard-readonly --rtc "$NEXTZXOS_RTC" \
            --instant-boot --delayed-automatic-exit-frames 5 >"$ib_dir/g.log" 2>&1 || ib_g_rc=$?
        ib_has "$ib_dir/g.log" "instant boot: restored the firmware boot from" \
            || ib_faults+=("G: the Qt frontend did not restore the boot")

        # --- C: an edit to a /NEXTZXOS file ---
        # One byte of AUTOEXEC.1ST, in place. A hit, and equal to a normal boot of the edited card.
        mcopy -n -i "$ib_card@@$ib_off" "::/NEXTZXOS/AUTOEXEC.1ST" "$ib_dir/a1st" 2>/dev/null \
            || ib_faults+=("C: mcopy cannot read /NEXTZXOS/AUTOEXEC.1ST")
        if [[ -s "$ib_dir/a1st" ]]; then
            ib_byte=$(dd if="$ib_dir/a1st" bs=1 skip=200 count=1 status=none | od -An -tu1 | tr -d ' ')
            # shellcheck disable=SC2059
            printf "$(printf '\\%03o' $(( (ib_byte ^ 1) & 255 )))" | dd of="$ib_dir/a1st" bs=1 seek=200 count=1 conv=notrunc status=none
            mcopy -o -i "$ib_card@@$ib_off" "$ib_dir/a1st" "::/NEXTZXOS/AUTOEXEC.1ST" 2>/dev/null \
                || ib_faults+=("C: mcopy cannot write /NEXTZXOS/AUTOEXEC.1ST")
            ib_run "$ib_dir/c.log" "$ib_dir/c.png" $((700 - ib_f)) --instant-boot
            ib_has "$ib_dir/c.log" "instant boot: restored the firmware boot from" \
                || ib_faults+=("C: editing a /NEXTZXOS file invalidated the boot recording")
            ib_run "$ib_dir/c-normal.log" "$ib_dir/c-normal.png" 700
            if [[ -f "$ib_dir/c.png" && -f "$ib_dir/c-normal.png" ]]; then
                [[ "$(png_diff "$ib_dir/c.png" "$ib_dir/c-normal.png")" == "0" ]] \
                    || ib_faults+=("C: after the edit the instant boot differs from a normal boot of the edited card")
            else
                ib_faults+=("C: a screenshot is missing")
            fi
        fi

        # --- D: an edit to a file the firmware reads ---
        mcopy -n -i "$ib_card@@$ib_off" "::/MACHINES/NEXT/CONFIG.INI" "$ib_dir/config.ini" 2>/dev/null \
            || ib_faults+=("D: mcopy cannot read /MACHINES/NEXT/CONFIG.INI")
        if [[ -s "$ib_dir/config.ini" ]]; then
            printf '\n; instant-boot-func\n' >> "$ib_dir/config.ini"
            mcopy -o -i "$ib_card@@$ib_off" "$ib_dir/config.ini" "::/MACHINES/NEXT/CONFIG.INI" 2>/dev/null \
                || ib_faults+=("D: mcopy cannot write CONFIG.INI")
            ib_run "$ib_dir/d.log" "" 0 --instant-boot --delayed-automatic-exit-frames 3
            ib_has "$ib_dir/d.log" "instant boot: cold-booting the firmware" \
                || ib_faults+=("D: a changed CONFIG.INI did not invalidate the boot recording")
        fi

        # --- H: a ROM the host extracts at power-on ---
        # One byte of the 32 KB alternate ROM flipped IN PLACE on the card (a copy through mtools
        # would also rewrite the directory entry's time, a sector the firmware reads, and miss anyway).
        ib_mi=$(minfo -i "$ib_card@@$ib_off" :: 2>/dev/null)
        ib_res=$(sed -n 's/^reserved (boot) sectors: *//p' <<<"$ib_mi")
        ib_nf=$(sed -n 's/^fats: *//p' <<<"$ib_mi")
        ib_fl=$(sed -n 's/^Big fatlen=//p' <<<"$ib_mi")
        ib_cs=$(sed -n 's/^cluster size: *\([0-9]*\) sectors/\1/p' <<<"$ib_mi")
        ib_cl=$(mshowfat -i "$ib_card@@$ib_off" "::/MACHINES/NEXT/enAltZX.rom" 2>/dev/null \
            | sed -n 's/.*<\([0-9]*\)[-<>].*/\1/p' | head -n 1)
        if [[ -z "$ib_res" || -z "$ib_nf" || -z "$ib_fl" || -z "$ib_cs" || -z "$ib_cl" ]]; then
            ib_faults+=("H: cannot locate /MACHINES/NEXT/enAltZX.rom on the card (res=$ib_res nf=$ib_nf fl=$ib_fl cs=$ib_cs cl=$ib_cl)")
        else
            ib_pos=$(( ib_off + (ib_res + ib_nf * ib_fl + (ib_cl - 2) * ib_cs) * 512 + 300 ))
            ib_byte=$(dd if="$ib_card" bs=1 skip="$ib_pos" count=1 status=none | od -An -tu1 | tr -d ' ')
            # shellcheck disable=SC2059
            printf "$(printf '\\%03o' $(( (ib_byte ^ 1) & 255 )))" | dd of="$ib_card" bs=1 seek="$ib_pos" count=1 conv=notrunc status=none
            ib_run "$ib_dir/h.log" "" 0 --instant-boot --delayed-automatic-exit-frames 3
            ib_has "$ib_dir/h.log" "instant boot: cold-booting the firmware" \
                || ib_faults+=("H: a changed enAltZX.rom did not invalidate the boot recording")
        fi
    fi

    rm -rf "$ib_cache_dir"
    if [[ ${#ib_faults[@]} -eq 0 ]]; then
        pass_row " (record, restore, regenerate, no-firmware fallback, Qt, and the key: a /NEXTZXOS edit keeps it, a firmware-file or ROM edit re-records)"
    else
        fail_row " ($(IFS='; '; echo "${ib_faults[*]}"))"
        ib_ere='instant boot|\[error\]|\[warning\]|cannot|NextZXOS'
        for ib_l in a0 a b e f g c c-normal d h; do
            [[ -f "$ib_dir/$ib_l.log" ]] && show_output "$ib_l" "$(cat "$ib_dir/$ib_l.log")" "$ib_ere"
        done
    fi
fi

[[ "${BASH_SOURCE[0]}" != "$0" ]] || standalone_summary
