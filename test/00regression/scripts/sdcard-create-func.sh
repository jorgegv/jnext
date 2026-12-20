#!/usr/bin/env bash
# One functional test of the regression suite. Sourced by regression.sh (the
# driver); also directly executable: the lib then self-initializes and
# standalone_summary prints the totals.
# shellcheck source=test/00regression/test-functions.inc
set -euo pipefail
source "$(dirname "${BASH_SOURCE[0]}")/../test-functions.inc"

# GH #640 - `--sdcard-create FILE SIZE` makes a new empty SD card image: a sparse file with the
# distribution's MBR and one empty FAT32 volume. Nothing is committed: every card is made HERE at
# run time under $RUN_DIR/private (a reflink-capable filesystem, not the tmpfs), the boot set for
# the slot-1 leg is copied out of THIS RUN's clone of the suites' own master, and the harness's EXIT
# trap removes the lot (no trap of its own, GH #153).
#
# Oracles, none of them jnext's own reader:
#   MBR bytes   the distribution's shape (active, type 0C, LBA 63) read with od
#   fsck.vfat   (dosfstools) the volume is structurally sound, on the extracted partition
#   minfo/mdir  (mtools) the cluster size FatFs chose (ff.c's table: 64 MiB -> 512 B, 4 GiB -> 32 KiB)
#   du          the file really is sparse
#   NextZXOS    card 2: it reads a 512 B-cluster card as D: and runs MAGIC.NEX off it; card 1: it boots
#               from a 4 GiB card with the boot set copied on (SDHC block addressing past 2^32 bytes)
#
#   refused  an existing FILE (exit 4, untouched), a bad size (3, no file), given twice, with --load,
#            with another SD card command (1).
#   nocard   with an empty JNEXT_CONFIG_DIR the verb makes no card directory: nothing provisioned.
if want sdcard-create-func; then
    begin_func sdcard-create-func

    faults=()
    BASE="$RUN_DIR/private/sdcard-create"
    W="$BASE/work"
    rm -rf "$BASE"
    mkdir -p "$W"
    MASTER="$RUN_DIR/sdcard/${SD_CARD_NAME}"
    missing=()
    for tool in mdir mcopy minfo fsck.vfat od dd du; do
        command -v "$tool" &>/dev/null || missing+=("$tool")
    done

    if [[ ${#missing[@]} -gt 0 ]]; then
        fail_row " (tools absent: ${missing[*]})"
    elif [[ ! -f "$MASTER" ]]; then
        skip_row " (no SD-card image clone for this run)"
    else
        export MTOOLS_SKIP_CHECK=1
        OFF=$((63 * 512))
        NEX="$PROJECT_DIR/test/00regression/nex/magic_port_demo.nex"

        create() {   # create <label> [jnext args...]: runs the verb, leaves its rc in $rc
            local label=$1; shift
            rc=0
            timeout --foreground --kill-after=5s 120s "$JNEXT" "$@" > "$W/$label.log" 2>&1 || rc=$?
        }
        mbr_ok() {   # mbr_ok <card>: active, type 0C, start LBA 63, sectors to the end, 55AA
            local c=$1 sz sec
            sz=$(stat -c%s "$c")
            sec=$(( sz / 512 - 63 ))
            [[ "$(od -An -tx1 -j $((0x1BE)) -N1 "$c" | tr -d ' ')" == 80 ]] || return 1
            [[ "$(od -An -tx1 -j $((0x1BE + 4)) -N1 "$c" | tr -d ' ')" == 0c ]] || return 1
            [[ "$(od -An -tu4 -j $((0x1BE + 8)) -N4 "$c" | tr -d ' ')" == 63 ]] || return 1
            [[ "$(od -An -tu4 -j $((0x1BE + 12)) -N4 "$c" | tr -d ' ')" == "$sec" ]] || return 1
            [[ "$(od -An -tx1 -j 510 -N2 "$c" | tr -d ' ')" == 55aa ]] || return 1
        }
        check_card() {   # check_card <label> <file> <bytes> <cluster-sectors> <max-du-bytes>
            local label=$1 c=$2 bytes=$3 spc=$4 maxdu=$5 used
            [[ "$(stat -c%s "$c")" == "$bytes" ]] || faults+=("$label: the length is not $bytes")
            mbr_ok "$c" || faults+=("$label: the MBR is not the distribution's shape")
            used=$(du --block-size=1 "$c" | cut -f1)
            [[ "$used" -le "$maxdu" ]] || faults+=("$label: the card allocates $used bytes, over $maxdu (not sparse)")
            LANG=C minfo -i "$c@@$OFF" :: </dev/null > "$W/$label.minfo" 2>&1 \
                || faults+=("$label: minfo cannot read the volume")
            grep -qE "cluster size: *$spc sectors" "$W/$label.minfo" \
                || faults+=("$label: the cluster size is not $spc sector(s) ($(grep -i 'cluster size' "$W/$label.minfo" || true))")
            LANG=C mdir -i "$c@@$OFF" :: </dev/null > "$W/$label.mdir" 2>&1 \
                || faults+=("$label: mdir cannot list the volume")
            rm -f "$W/part.img"
            dd if="$c" of="$W/part.img" bs=1M conv=sparse iflag=skip_bytes,count_bytes \
               skip="$OFF" count=$((bytes - OFF)) status=none \
                || faults+=("$label: harness: cannot extract the partition")
            if LANG=C fsck.vfat -n "$W/part.img" > "$W/$label.fsck" 2>&1; then :; else
                faults+=("$label: fsck.vfat -n failed ($(tr '\n' ' ' < "$W/$label.fsck" | cut -c1-200))")
            fi
            rm -f "$W/part.img"
        }

        # --- the CLI: two cards, foreign-checked
        C64="$W/c64.img"; C4G="$W/c4g.img"
        create c64 --sdcard-create "$C64" 64M
        [[ $rc -eq 0 ]] || faults+=("--sdcard-create 64M exited $rc")
        grep -qF "Created '$C64': 64 MiB, FAT32," "$W/c64.log" || faults+=("c64: no 'Created' line on stdout")
        check_card c64 "$C64" $((64 * 1024 * 1024)) 1 $((2 * 1024 * 1024))
        create c4g --sdcard-create "$C4G" 4G
        [[ $rc -eq 0 ]] || faults+=("--sdcard-create 4G exited $rc")
        check_card c4g "$C4G" $((4 * 1024 * 1024 * 1024)) 64 $((4 * 1024 * 1024))

        # --- refusals
        sum_before=$(cksum < "$C64")
        create exists --sdcard-create "$C64" 64M
        [[ $rc -eq 4 ]] || faults+=("an existing FILE exited $rc, not 4")
        [[ "$(cksum < "$C64")" == "$sum_before" ]] || faults+=("an existing FILE was changed")
        for bad in 0M 1T 33G 64; do
            create "bad$bad" --sdcard-create "$W/bad$bad.img" "$bad"
            [[ $rc -eq 3 ]] || faults+=("size '$bad' exited $rc, not 3")
            [[ ! -e "$W/bad$bad.img" ]] || faults+=("size '$bad' left a file")
        done
        create twice --sdcard-create "$W/t1.img" 64M --sdcard-create "$W/t2.img" 64M
        [[ $rc -eq 1 ]] || faults+=("--sdcard-create given twice exited $rc, not 1")
        [[ ! -e "$W/t1.img" && ! -e "$W/t2.img" ]] || faults+=("--sdcard-create given twice made a file")
        create withload --sdcard-create "$W/l1.img" 64M --load "$NEX"
        [[ $rc -eq 1 ]] || faults+=("--sdcard-create with --load exited $rc, not 1")
        [[ ! -e "$W/l1.img" ]] || faults+=("--sdcard-create with --load made a file")
        create withadd --sdcard-create "$W/a1.img" 64M --sdcard-file-add "$NEX"
        [[ $rc -eq 1 ]] || faults+=("--sdcard-create with --sdcard-file-add exited $rc, not 1")
        [[ ! -e "$W/a1.img" ]] || faults+=("--sdcard-create with --sdcard-file-add made a file")

        # --- no card touched: an empty config directory stays without a card directory
        mkdir -p "$BASE/emptycfg"
        rc=0
        JNEXT_CONFIG_DIR="$BASE/emptycfg" timeout --foreground --kill-after=5s 120s \
            "$JNEXT" --sdcard-create "$W/nocard.img" 64M > "$W/nocard.log" 2>&1 || rc=$?
        [[ $rc -eq 0 ]] || faults+=("nocard: the verb exited $rc")
        [[ ! -e "$BASE/emptycfg/sdcard" ]] || faults+=("nocard: the verb made or provisioned a card directory")

        # --- guest, card 2: NextZXOS reads the 512 B-cluster card as D: and runs MAGIC.NEX off it
        create add --sdcard "$C64" --sdcard-file-add "$NEX" --sdcard-file-dest /MAGIC.NEX
        [[ $rc -eq 0 ]] || faults+=("--sdcard-file-add onto the new card exited $rc")
        listing=$(LANG=C mdir -i "$C64@@$OFF" :: </dev/null 2>/dev/null || true)
        grep -qi 'MAGIC *NEX' <<<"$listing" || faults+=("mdir does not list MAGIC.NEX on the new card")
        mkdir -p "$BASE/g2/sdcard"
        cp --reflink=auto "$MASTER" "$BASE/g2/sdcard/${SD_CARD_NAME}"
        sd_card_sidecars "$MASTER" "$BASE/g2/sdcard/${SD_CARD_NAME}"
        keys=()
        kadd() { local v; v=$(bf "$1") || exit 2; keys+=(--delayed-keypress-frames "$v" "$2"); }
        kadd 577 space; kadd 647 down; kadd 677 enter
        f=737
        for k in c d space sym+p d : sym+p enter; do kadd "$f" "$k"; f=$((f + 15)); done
        f=$((f + 60))
        for k in . n e x l o a d space m a g i c . n e x enter; do kadd "$f" "$k"; f=$((f + 15)); done
        exit_frame=$(bf $((f + 400)))
        rc=0
        env JNEXT_CONFIG_DIR="$BASE/g2" timeout --foreground --kill-after=5s 300s \
            "$JNEXT" --headless --machine next --rtc "$NEXTZXOS_RTC" \
                     --magic-port 0xCAFE --magic-port-mode line \
                     "${keys[@]}" --sdcard2 "$C64" \
                     --delayed-automatic-exit-frames "$exit_frame" > "$W/guest2.log" 2>&1 || rc=$?
        [[ $rc -eq 0 ]] || faults+=("guest2: the NextZXOS run exited $rc")
        grep -qF "Hello from ZX Next!" "$W/guest2.log" \
            || faults+=("guest2: NextZXOS did not run MAGIC.NEX from D: on the new 64M card")

        # --- guest, card 1: the boot set copied onto the 4 GiB card boots NextZXOS to its menu
        MOFF=$(( $(od -An -tu4 -j $((0x1BE + 8)) -N4 "$MASTER" | tr -d ' ') * 512 ))
        BOOT="$BASE/bootset"
        mkdir -p "$BOOT"
        for item in TBBLUE.FW MACHINES NEXTZXOS SYS DOT; do
            LANG=C mcopy -n -s -i "$MASTER@@$MOFF" "::$item" "$BOOT/" </dev/null > "$W/mcopy-out-$item.log" 2>&1 \
                || faults+=("harness: cannot copy $item out of the run's master")
        done
        LANG=C mcopy -n -i "$MASTER@@$MOFF" ::config.ini "$BOOT/" </dev/null >/dev/null 2>&1 || true
        LANG=C mcopy -n -s -i "$C4G@@$OFF" "$BOOT"/* :: </dev/null > "$W/mcopy-in.log" 2>&1 \
            || faults+=("harness: cannot copy the boot set onto the 4G card ($(tail -1 "$W/mcopy-in.log"))")
        rm -rf "$BOOT"
        mkdir -p "$BASE/g1"
        shot="$TMP_DIR/sdcard-create-menu.png"
        rc=0
        env JNEXT_CONFIG_DIR="$BASE/g1" timeout --foreground --kill-after=5s 120s \
            "$JNEXT" --headless --machine next --sdcard "$C4G" --rtc "$NEXTZXOS_RTC" \
                     --delayed-keypress-frames "$(bf 677)" space \
                     --delayed-screenshot "$shot" --delayed-screenshot-frames "$(bf 727)" \
                     --delayed-automatic-exit-frames "$(bf 737)" > "$W/guest1.log" 2>&1 || rc=$?
        [[ $rc -eq 0 ]] || faults+=("guest1: the run exited $rc")
        grep -qF "SD card image mounted: '$C4G'" "$W/guest1.log" || faults+=("guest1: the run did not mount the 4G card")
        if [[ -f "$shot" ]]; then
            d=$(png_diff "$shot" "test/00regression/img/boot-nextzxos-menu-reference.png")
            [[ "$d" == "0" ]] || faults+=("guest1: the NextZXOS menu from the new 4G card differs from the reference by $d pixels")
        else
            faults+=("guest1: no screenshot was written")
        fi
    fi

    if [[ ${#faults[@]} -eq 0 ]]; then
        pass_row " (64M and 4G cards: MBR, fsck.vfat, cluster sizes, sparse; refusals pinned; NextZXOS runs MAGIC.NEX from the new card as D: and boots from the 4G card)"
    else
        fail_row " (${#faults[@]} fault(s) in --sdcard-create)"
        printf '      %s\n' "${faults[@]}"
    fi
fi

[[ "${BASH_SOURCE[0]}" != "$0" ]] || standalone_summary
