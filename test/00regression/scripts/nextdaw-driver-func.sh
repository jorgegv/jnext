#!/usr/bin/env bash
# One functional test of the regression suite. Sourced by regression.sh (the
# driver); also directly executable — the lib then self-initializes and
# standalone_summary prints the totals.
# shellcheck source=test/00regression/test-functions.inc
set -euo pipefail
source "$(dirname "${BASH_SOURCE[0]}")/../test-functions.inc"

# GH #587 - a read of an MMU page the SRAM does not answer returns the SRAM
# port-A data latch (the last byte the SRAM gave port A), not 0xFF.
#
# Oracle: zxnext_top_issue2.vhd:1355-1370 (`sram_port_a_dat`, loaded only on a
# port-A SRAM read, no reset term, `zxn_ram_a_di`) and zxnext.vhd:1864-1865,
# 3060-3061 (`cpu_di <= i_RAM_A_DI` when nothing else claims the cycle, and a
# page >= 0xE0 raises no SRAM request).
#
# The program under test is the NextDAW music player the NextZXOS distribution
# ships: `.install` calls its driver, whose init points the song-page table at
# ROM (DE = 0x0000), maps MMU5/MMU7 = 0xF3 and reads the song header through
# them. The channel count is `ld b,(ix+6)` through MMU5 = 0xF3, a floating read:
# the hardware's answer is the last SRAM byte, the instruction's own displacement
# 0x06 (six channel records, inside the player's table of nine); a 0xFF there
# runs 255 records over the player's own code, and the next `DRIVER` call
# hangs the machine behind a black screen.
#
# The row types, at the NextZXOS command line, the sequence
#     .install <nextdaw.drv>
#     load "<Only You.ndr>" bank 20
#     driver 50,1,0,20: driver 50,2: driver 50,3
#     out 85,199
# and passes on exactly one 199 at the magic port: the `OUT` is only reached if
# the machine survived the driver calls. The files are the distribution's own,
# on the card the suite provisions at run time; nothing is committed. A card
# without them FAILS the row (it is never a SKIP).
if want nextdaw-driver-func; then
    begin_func nextdaw-driver-func

    faults=()
    if ! command -v python3 &>/dev/null; then
        fail_row " (python3 is needed to generate the key script)"
    else
    # A private reflink of the run's card, like tap-48k-browser-func: the guest
    # NextZXOS may write to it, the shared clone must stay as it is.
    BASE="$RUN_DIR/private/nextdaw-driver"
    W="$BASE/work"
    cfg="$BASE/cfg"
    mkdir -p "$W" "$cfg/sdcard"
    cp --reflink=auto "$RUN_DIR/sdcard/${SD_CARD_NAME}" "$cfg/sdcard/${SD_CARD_NAME}"

    # The two files the sequence names must be on the card.
    sdfile="$TEST_BIN_DIR/sdfile_tool"
    if [[ ! -x "$sdfile" ]]; then
        faults+=("$sdfile missing — run 'make unit-test-build'")
    else
        for f in "apps/audio/NextDAW-demo/nextdaw.drv" "apps/audio/NextDAW-demo/SongDotPlayer/Only You.NDR"; do
            if ! "$sdfile" get "$cfg/sdcard/${SD_CARD_NAME}" "$f" "$W/probe.bin" > "$W/probe.log" 2>&1 \
               || [[ ! -s "$W/probe.bin" ]]; then
                faults+=("the card has no /$f (the NextZXOS distribution's NextDAW demo): $(head -c 200 "$W/probe.log")")
            fi
        done
    fi

    if [[ ${#faults[@]} -eq 0 ]]; then
        # One key per rule, 10 frames apart (the auto-type queue caps at 16).
        # The frames are boot-timeline frames: the template carries {{bf N}}.
        python3 - "$W/keys.jds.in" <<'PY'
import sys
out = open(sys.argv[1], "w")
m = {'.': 'sym+m', '/': 'sym+v', '-': 'sym+j', ' ': 'space', ',': 'sym+n', '"': 'sym+p', ':': 'sym+z'}
def at(f, k):
    out.write('on frame {{bf %d}} do press "%s" for 5 end\n' % (f, k))
def typ(start, text):
    f = start
    for ch in text:
        at(f, m.get(ch, ch)); f += 10
    at(f, "enter")
at(577, "space")        # skip the welcome tour
at(647, "down")         # Browser -> Command Line
at(662, "enter")
typ(757, ".install /apps/audio/nextdaw-demo/nextdaw.drv")
typ(1357, 'load "/apps/audio/nextdaw-demo/songdotplayer/only you.ndr" bank 20')
typ(2157, "driver 50,1,0,20: driver 50,2: driver 50,3")
typ(2857, "out 85,199")
out.write('on frame {{bf 3159}} do exit 0 end\n')
PY
        bf_jds "$W/keys.jds.in" "$W/keys.jds"
        rc=0
        JNEXT_CONFIG_DIR="$cfg" timeout --foreground --kill-after=5s 600s \
            "$JNEXT" --headless --machine next --rtc "$NEXTZXOS_RTC" \
                     --magic-port 0x0055 --magic-port-mode dec \
                     --script "$W/keys.jds" \
            > "$W/boot.log" 2>&1 || rc=$?
        [[ $rc -eq 0 ]] || faults+=("the NextZXOS boot exited $rc")
        n=$(grep -cx 199 "$W/boot.log" || true)
        [[ "$n" -eq 1 ]] \
            || faults+=("the OUT after the NextDAW driver calls produced $n magic-port tokens, expected 1 (a floating read returning 0xFF instead of the SRAM latch hangs the machine in the driver)")
    fi

    if [[ ${#faults[@]} -eq 0 ]]; then
        pass_row " (NextDAW .install and DRIVER calls survive: a floating read returns the SRAM port-A latch)"
    else
        fail_row " (${#faults[@]} fault(s) driving the NextDAW player under NextZXOS)"
        printf '      %s\n' "${faults[@]}"
    fi
    fi
fi

[[ "${BASH_SOURCE[0]}" != "$0" ]] || standalone_summary
