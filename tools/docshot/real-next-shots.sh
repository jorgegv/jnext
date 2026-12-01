#!/usr/bin/env bash
# real-next-shots.sh - regenerate the eight pictures of the user guide's "Setting up a real Next for debugging"
# page (src/doc/user-guide/06-debugger/functions/20-setting-up-a-real-next.md) from the running product:
# `make docs-screenshots-real-next`. Run it from the repository root, with the Qt tree built (build/jnext, build/docshot).
#
# WHAT IT DOES. JNEXT runs the whole procedure the page describes on an EMULATED Next, so no real Next is needed and
# nothing on a picture is drawn by hand:
#
#   run A  boots NextZXOS on a scratch copy of the test-suite card with dezogif_ng's mfselect on it, types
#          `.nexload /mfselect/mfselect.nex`, and takes
#            real-next-mfselect-first-run.png   mfselect's first-run question (save the installed ROM as the original?)
#            real-next-mfselect-menu.png        its menu, "dezogif_ng WiFi (ESP-01)" highlighted
#          after answering `y` (checked afterwards: the card holds /mfselect/original.rom, identical to the ROM
#          NextZXOS had installed, which proves the `y` reached the prompt).
#   run B  boots a second copy, types `.mfinstall --load wifi`, and takes
#            real-next-mfinstall.png             the screen after the install: "Live ROM: ..." / "Live now. ..."
#          presses the NMI (--delayed-nmi-frames) and takes
#            real-next-stub-waiting.png          the dezogif_ng stub's own idle screen, "Connect at ADDRESS:11000"
#          then keeps running as the Next the debugger connects to. The stock Multiface ROM is never replaced on the
#          card, so the stub's AT+CIPSERVER line in the log proves .mfinstall --load wifi worked.
#   docshot (tools/docshot/docshot.cpp, Group 5) connects the real DebuggerManager to that Next through Debug >
#          Remote Target..., uploads a program, stops at main.c:19, then stops the Next (SIGSTOP) to show a lost link:
#            real-next-remote-dialog.png  real-next-connected.png  real-next-source.png  real-next-link-lost.png
#
# ONE ADDRESS EVERYWHERE, NEVER THE HOST'S. The emulated ESP-01 reports the address given with --esp-ip-address (the
# stub prints it) and listens on --esp-listen-address, which is a real socket. The whole run happens inside a private
# network namespace (unshare -rn, no privileges) in which 192.168.1.42 is a loopback address: the stub's screen, the
# dialog and the status bar all read 192.168.1.42, the page's own example, no picture carries a host address, and
# port 11000 cannot collide with another run on the host.
#
# FRAMES. The keys of runs A and B are placed on the boot timeline the regression suite uses: the firmware's
# machine-type commit is measured on this card (test/00regression/boot-commit-probe.jds) and every frame is the
# reference frame plus the card's shift (BOOT_REF_COMMIT in test-functions.inc). Menu keys of mfselect are at least
# 40 frames apart (its key-release wait misreads keys closer than that).
#
# INPUTS. build/jnext, build/docshot, the fixtures test/fixtures/dezogif_ng (checked against their SHA256SUMS), and
# the test-suite master card: $JNEXT_TEST_SD_IMAGE, else ~/.jnext/sdcard/test-suite/sdcard/ (never the user's card).
# The card is only ever COPIED (reflink) to ~/.jnext/runs/real-next-shots-PID, deleted on the way out. No SD image
# and no NextZXOS file is ever written to the repository: the pictures are screenshots, nothing more.
#
# OUTPUT. src/doc/user-guide/img/real-next-*.png, written only when EVERY step and check passed (the images are
# staged and moved at the end), never partly. Every failure is a FAIL with its reason and a non-zero exit; nothing
# is skipped. A picture is no byte gate (a Qt, font or NextZXOS-release change moves pixels without staleness): the
# script reports changed/unchanged and the author LOOKS at the pictures.
set -euo pipefail

IP=192.168.1.42
PORT=11000
RTC=2026-07-10T08:55:00
BOOT_REF_COMMIT=472
OUT=src/doc/user-guide/img
FX=test/fixtures/dezogif_ng
IMAGES=(real-next-mfselect-first-run real-next-mfselect-menu real-next-mfinstall real-next-stub-waiting
        real-next-remote-dialog real-next-connected real-next-source real-next-link-lost)

die() { echo "FAIL real-next-shots: $*" >&2; exit 1; }

cd "$(dirname "${BASH_SOURCE[0]}")/../.."
ROOT=$PWD
JNEXT=$ROOT/build/jnext
DOCSHOT=$ROOT/build/docshot

if [[ ${1:-} != --inside ]]; then
    # ---- outside the namespace: preflight, then re-run inside one ----
    [[ -x $JNEXT && -x $DOCSHOT ]] || die "build/jnext or build/docshot is not built (make docs-screenshots-real-next builds them)"
    for d in "$FX" "$FX/deploy"; do
        (cd "$d" && LANG=C sha256sum -c --strict --quiet SHA256SUMS >/dev/null 2>&1) \
            || die "the fixture $d does not match its SHA256SUMS"
    done
    command -v ip >/dev/null 2>&1 || die "needs the 'ip' command (iproute2) to set up the private network"
    LANG=C unshare --map-root-user --net true >/dev/null 2>&1 \
        || die "needs unprivileged user and network namespaces (unshare --map-root-user --net) and this host refuses them"
    exec unshare --map-root-user --net bash "${BASH_SOURCE[0]}" --inside
fi

# ---- inside the namespace ----
ip link set lo up
ip addr add "$IP/32" dev lo

if [[ -n ${JNEXT_TEST_SD_IMAGE:-} ]]; then
    MASTER=$JNEXT_TEST_SD_IMAGE
else
    SD_DIR=$HOME/.jnext/sdcard/test-suite/sdcard
    MASTER=$SD_DIR/$(bash tools/sd-card-name.sh "$SD_DIR")
fi
[[ -f $MASTER ]] || die "no test-suite SD image at $MASTER (provision it: JNEXT_CONFIG_DIR=\$HOME/.jnext/sdcard/test-suite ./build/jnext --headless --sdcard-download-confirm)"

RUN=$HOME/.jnext/runs/real-next-shots-$$
JPID=""
cleanup() {
    local rc=$?
    if [[ -n $JPID ]] && kill -0 "$JPID" 2>/dev/null; then
        kill -CONT "$JPID" 2>/dev/null || true
        kill -TERM "$JPID" 2>/dev/null || true
        for _ in 1 2 3 4 5 6 7 8 9 10; do kill -0 "$JPID" 2>/dev/null || break; sleep 0.5; done
        kill -KILL "$JPID" 2>/dev/null || true
    fi
    [[ -n $RUN ]] && rm -rf "$RUN"
    return $rc
}
trap cleanup EXIT
trap 'exit 130' INT
trap 'exit 143' TERM
mkdir -p "$RUN/shots" "$RUN/work"

# clone <name>: a scratch copy of the master card (and its distribution sidecars) with the dezogif_ng files on it,
# put there by the product's own --sdcard-file-add; the card path is $RUN/<name>/sd.img, its config dir $RUN/<name>.
clone() {
    local n=$1 sc
    mkdir -p "$RUN/$n"
    cp --reflink=auto "$MASTER" "$RUN/$n/sd.img"
    for sc in distro distro-declined; do
        if [[ -f $MASTER.$sc ]]; then cp "$MASTER.$sc" "$RUN/$n/sd.img.$sc"; fi
    done
    LANG=C JNEXT_CONFIG_DIR=$RUN/$n timeout --foreground --kill-after=5s 180s "$JNEXT" --sdcard "$RUN/$n/sd.img" \
        --sdcard-file-add "$RUN/stage" --sdcard-file-dest / --sdcard-file-force >"$RUN/$n.add.log" 2>&1 \
        || die "putting the dezogif_ng files on the card failed: $(tail -n 3 "$RUN/$n.add.log" | tr '\n' ' ')"
}

# the files the page's step 3 copies, laid out as the card expects them; the ROM is the pinned fixture (not duplicated
# in deploy/), and the .sum beside it is the one built from it
mkdir -p "$RUN/stage/dot" "$RUN/stage/mfselect"
cp "$FX/deploy/dot/mfinstall" "$RUN/stage/dot/"
cp "$FX/deploy/mfselect/"{mfselect.nex,dezowifi.sum,mfinstall.yml} "$RUN/stage/mfselect/"
cp "$FX/enNextMf-wifi.rom" "$RUN/stage/mfselect/dezowifi.rom"
clone A
clone B

# ---- the boot timeline of this card ----
probe=$(LANG=C JNEXT_CONFIG_DIR=$RUN/A timeout --foreground --kill-after=5s 120s "$JNEXT" --headless --machine next \
            --sdcard "$RUN/A/sd.img" --rtc "$RTC" --script test/00regression/boot-commit-probe.jds \
            --delayed-automatic-exit-frames 1500 </dev/null 2>&1 || true)
commit=$(sed -n 's/.*BOOT-COMMIT FRAME=\([0-9][0-9]*\).*/\1/p' <<<"$probe" | head -n 1)
[[ -n $commit ]] || die "the firmware never committed a machine type within 1500 frames on this card"
SHIFT=$(( commit - BOOT_REF_COMMIT ))
bf() { echo $(( $1 + SHIFT )); }
echo "real-next-shots: boot commit at frame $commit (shift $SHIFT)"

# keys <file> <frame> <text>: the .jds lines that type <text> from <frame>, 15 frames per key; prints the next free
# frame. Only the characters the two command lines need.
keys() {
    local f=$1 at=$2 text=$3 i c k
    for (( i = 0; i < ${#text}; i++ )); do
        c=${text:i:1}
        case $c in
            ' ') k=space ;;
            '/') k=sym+v ;;
            '-') k=sym+j ;;
            [a-z.]) k=$c ;;
            *) die "keys: no key for '$c'" ;;
        esac
        printf 'on frame %d do press "%s" for 5 end\n' "$at" "$k" >>"$f"
        at=$(( at + 15 ))
    done
    echo "$at"
}
# the NextZXOS menu keys of the regression suite's boot-nextzxos-dotls row: space, down, enter reach the command line
menu_to_command_line() {
    local f=$1
    printf 'on frame %d do press "space" for 5 end\n' "$(bf 577)" >>"$f"
    printf 'on frame %d do press "down" for 5 end\n' "$(bf 647)" >>"$f"
    printf 'on frame %d do press "enter" for 5 end\n' "$(bf 677)" >>"$f"
}

# ---- run A: mfselect ----
JA=$RUN/work/A.jds
: >"$JA"
menu_to_command_line "$JA"
e=$(keys "$JA" "$(bf 737)" ".nexload /mfselect/mfselect.nex")
printf 'on frame %d do press "enter" for 5 end\n' "$e" >>"$JA"
cat >>"$JA" <<EOF
on frame $(( e + 160 )) do screenshot "$RUN/shots/real-next-mfselect-first-run.png" end
on frame $(( e + 200 )) do press "y" for 5 end
on frame $(( e + 300 )) do press "space" for 5 end
on frame $(( e + 500 )) do press "down" for 5 end
on frame $(( e + 620 )) do screenshot "$RUN/shots/real-next-mfselect-menu.png" end
on frame $(( e + 680 )) do exit 0 end
EOF
echo "real-next-shots: run A (mfselect)"
LANG=C JNEXT_CONFIG_DIR=$RUN/A timeout --foreground --kill-after=5s 300s "$JNEXT" --headless --machine next \
    --sdcard "$RUN/A/sd.img" --rtc "$RTC" --script "$JA" --log-level "warn,platform=info" >"$RUN/work/A.log" 2>&1 \
    || die "run A (mfselect) failed: $(tail -n 3 "$RUN/work/A.log" | tr '\n' ' ')"
for n in real-next-mfselect-first-run real-next-mfselect-menu; do
    grep -aqF "screenshot saved to '$RUN/shots/$n.png'" "$RUN/work/A.log" || die "run A did not save $n.png"
done
# the `y` reached mfselect's question: the original ROM it saved is the one NextZXOS had installed
mkdir -p "$RUN/work/ex1" "$RUN/work/ex2"
(cd "$RUN/work/ex1" && LANG=C JNEXT_CONFIG_DIR=$RUN/A timeout --foreground --kill-after=5s 120s "$JNEXT" --sdcard "$RUN/A/sd.img" \
    --sdcard-file-extract /mfselect/original.rom >"$RUN/work/ex1.log" 2>&1) \
    || die "mfselect saved no /mfselect/original.rom: the first-run question was not answered ($(tail -n 2 "$RUN/work/ex1.log" | tr '\n' ' '))"
(cd "$RUN/work/ex2" && LANG=C JNEXT_CONFIG_DIR=$RUN/A timeout --foreground --kill-after=5s 120s "$JNEXT" --sdcard "$RUN/A/sd.img" \
    --sdcard-file-extract /MACHINES/NEXT/enNextMf.rom >"$RUN/work/ex2.log" 2>&1) \
    || die "cannot read the installed Multiface ROM back from the card"
cmp -s "$RUN/work/ex1/original.rom" "$RUN/work/ex2/enNextMf.rom" || die "original.rom is not the card's installed Multiface ROM"
[[ $(stat -c %s "$RUN/work/ex1/original.rom") -eq 8192 ]] || die "original.rom is not 8192 bytes"

# ---- run B: .mfinstall --load wifi, the NMI, the stub waiting; it then keeps running for docshot ----
JB=$RUN/work/B.jds
: >"$JB"
menu_to_command_line "$JB"
e=$(keys "$JB" "$(bf 737)" ".mfinstall --load wifi")
printf 'on frame %d do press "enter" for 5 end\n' "$e" >>"$JB"
NMI=$(( e + 700 ))
cat >>"$JB" <<EOF
on frame $(( e + 600 )) do screenshot "$RUN/shots/real-next-mfinstall.png" end
on frame $(( NMI + 700 )) do screenshot "$RUN/shots/real-next-stub-waiting.png" end
EOF
echo "real-next-shots: run B (.mfinstall, NMI, the stub)"
JLOG=$RUN/work/B.log
LANG=C JNEXT_CONFIG_DIR=$RUN/B "$JNEXT" --headless --machine next --sdcard "$RUN/B/sd.img" --rtc "$RTC" \
    --esp --esp-ip-address "$IP" --esp-listen-address "$IP" --delayed-nmi-frames "$NMI" nmi \
    --script "$JB" --log-level "warn,esp01=trace,platform=info,emulator=info" >"$JLOG" 2>&1 &
JPID=$!
# the wall-clock backstop: the Next is killed after 15 minutes whatever happens to this script
( timeout --kill-after=5s 900s tail --pid="$JPID" -f /dev/null >/dev/null 2>&1; [[ $? != 124 ]] || kill -KILL "$JPID" 2>/dev/null || true ) >/dev/null 2>&1 &

wait_log() {   # <fixed text> <seconds>: in the Next's log, or false when it died or the bound passed
    local i
    for (( i = 0; i < $2 * 5; i++ )); do
        if grep -aqF -- "$1" "$JLOG" 2>/dev/null; then return 0; fi
        kill -0 "$JPID" 2>/dev/null || return 1
        sleep 0.2
    done
    return 1
}
for pat in "screenshot saved to '$RUN/shots/real-next-mfinstall.png'" \
           "Delayed NMI button 'nmi' pressed" \
           "AT+CIPSERVER=1,$PORT - listening" \
           'AT <- "AT+CIFSR"' \
           "screenshot saved to '$RUN/shots/real-next-stub-waiting.png'"; do
    wait_log "$pat" 300 || die "run B: no '$pat' in the log: $(tail -n 3 "$JLOG" | tr '\n' ' ')"
done
# the waiting screen is the screen AFTER the stub's WiFi set-up, and the address it prints is the dialog's host
cifsr=$(grep -anF 'AT <- "AT+CIFSR"' "$JLOG" | head -n 1 | cut -d: -f1)
shot=$(grep -anF "screenshot saved to '$RUN/shots/real-next-stub-waiting.png'" "$JLOG" | head -n 1 | cut -d: -f1)
(( cifsr < shot )) || die "run B: the stub-waiting picture was taken before the stub's AT+CIFSR (log lines $shot < $cifsr)"
grep -aF 'AT -> ' "$JLOG" | grep -aqF "$IP" || die "run B: the emulated ESP never answered with $IP"
sleep 2   # the settle the regression row measured after AT+CIFSR

# ---- docshot, Group 5 ----
echo "real-next-shots: docshot connects to tcp:$IP:$PORT"
LANG=C timeout --foreground --kill-after=5s 300s "$DOCSHOT" --remote "tcp:$IP:$PORT" --remote-pid "$JPID" --out "$RUN/shots" \
    || die "docshot did not write its four images"
kill -0 "$JPID" 2>/dev/null || die "the emulated Next died during the capture"

# ---- everything passed: publish the eight ----
for n in "${IMAGES[@]}"; do
    [[ -s $RUN/shots/$n.png ]] || die "$n.png was not produced"
done
for n in "${IMAGES[@]}"; do
    state=new
    if git ls-files --error-unmatch -- "$ROOT/$OUT/$n.png" >/dev/null 2>&1; then
        if cmp -s "$RUN/shots/$n.png" "$ROOT/$OUT/$n.png"; then state=unchanged; else state=changed; fi
    fi
    cp "$RUN/shots/$n.png" "$ROOT/$OUT/$n.png"
    printf '  %-34s %s\n' "$n.png" "$state"
done
echo "OK real-next-shots: ${#IMAGES[@]} images written to $OUT"
echo "    LOOK AT THEM, then run 'make docs-userguide' and commit both copies"
