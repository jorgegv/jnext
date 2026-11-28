#!/usr/bin/env bash
#
# Contract test: tools/sd-distro-fetch.sh and its CI wiring. No network: a fake curl stands in.
#
# Why: specnext.com serves GitHub runners a non-zip body and every job whose SD cache entry was evicted
# failed. The pinned distribution ZIP is now cached once and fetched from cache, then a Basic-auth mirror,
# then specnext.com, each candidate checked against the one sha256 pinned in src/core/sdcard_provisioner.cpp.
# Oracle: that order and those rules, and the pin in the source (read here with a second, independent grep).
# No VHDL: this is tooling.
#
#   SDF-01  a cached zip with the pinned sha256 is used: no curl call at all
#   SDF-02  no credentials: the mirror is skipped (never contacted), specnext.com is used and verified
#   SDF-03  credentials + a mirror file with the pinned sha256: accepted, specnext.com not contacted;
#           the credentials reach curl on stdin only (never argv, never the URL) and no file keeps them
#   SDF-04  credentials + a mirror file with the WRONG sha256: loud error naming both hashes, the file is
#           discarded, specnext.com is used
#   SDF-05  a mirror curl failure falls back to specnext.com; a wrong cached zip is discarded and refetched
#   SDF-06  nothing works: exit 1, nothing on stdout, no empty directory left behind (a cache save of one
#           would poison the key); a WRONG specnext body is never accepted
#   SDF-07  an unreadable pin is exit 2; the real source's pin is the one the script reports
#   SDF-08  the derive (tools/sd-master-ensure.sh -> sd_rederive) hands jnext the local zip as a file://
#           address, and leaves the caller's own JNEXT_SDCARD_DISTRO_URL alone
#   SDF-09  workflows: every zip cache key and path carry the pinned sha256, the secrets (user, password,
#           mirror URL) appear only in the env of `make sd-distro-fetch` steps, each of which passes all
#           three, and no upload-artifact step can carry the zip
#   SDF-11  tools/pgo-train.sh's non-native paths (macOS, wine) hand jnext the local zip too: file://<zip>, and
#           file:///Z:<zip> under wine (WinHTTP cannot read file://); a caller's own address wins
#   SDF-12  with the candidate-card seam (JNEXT_REGRESSION_SD_STATE_DIR) set and a zip present, neither sd_rederive nor
#           pgo-train fetches or passes the zip: the offline candidate address / no address reaches jnext
#   SDF-10  the mirror URL from JNEXT_SD_MIRROR_URL is the one fetched; no default: unset or empty, or a
#           credential missing, skips the mirror; it is never printed
set -uo pipefail

ROOT=$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)
SCRIPT=$ROOT/tools/sd-distro-fetch.sh
REAL_SRC=$ROOT/src/core/sdcard_provisioner.cpp
EXPECTED_ROWS=12
total=0; passed=0; failed=0
row() {
    local id=$1 ok=$2 text=$3
    total=$((total + 1))
    if [[ "$ok" == 1 ]]; then echo "  PASS $id $text"; passed=$((passed + 1))
    else echo "  FAIL $id $text"; failed=$((failed + 1)); fi
}
finish() {
    printf 'Total: %4d  Passed: %4d  Failed: %4d  Skipped: %4d\n' "$total" "$passed" "$failed" 0
    [[ $total -eq $EXPECTED_ROWS ]] || { echo "FAIL: reported $total rows, expected $EXPECTED_ROWS"; exit 1; }
    [[ $failed -eq 0 ]]
    exit
}

T=$(mktemp -d "${TMPDIR:-/tmp}/sd-distro-fetch-test.XXXXXX"); trap 'rm -rf "$T"' EXIT
GOOD='pretend distribution zip'          # the content the fake pin names
GOODSHA=$(printf '%s' "$GOOD" | sha256sum | cut -d' ' -f1)
USER_SECRET='mirror-user-7f3a'; PASS_SECRET='p4ss"w\ord-9c1e'

# a source file with a pin for GOOD (same shape as the real one)
cat > "$T/src.cpp" <<CPP
const char* const kDistroUrl =
    "https://specnext.example/distro/26.11a/sn-emulator-26.11a.zip";
const Pins kDistribution = {
    sdcard::kDistroUrl,
    "sn-emulator-26.11a.zip",
    24ull,
    "$GOODSHA",
    "e2b635a27703741ef20bfb4597f3a2dd46257af175fa44ddd8f0b9dba8408b23",
};
CPP

# fake curl: logs argv and stdin; the body/exit status by URL come from $FAKE_*; honours --output
mkdir -p "$T/bin"
cat > "$T/bin/curl" <<'FAKE'
#!/usr/bin/env bash
out=""; url=""; cfg=""
while [ $# -gt 0 ]; do
    case "$1" in
        --output) out=$2; shift ;;
        -K) cfg=$2; shift ;;
        --*) ;;
        *) url=$1 ;;
    esac
    shift
done
{ echo "ARGV-URL $url"; echo "ENV-SECRETS $(env | grep -c '^JNEXT_SD_MIRROR_')"; } >> "$FAKE_LOG"
[ "$cfg" = - ] && cat > "$FAKE_LOG.stdin"
case "$url" in
    "$FAKE_MIRROR_URL") body=${FAKE_MIRROR_BODY-}; rc=${FAKE_MIRROR_RC:-0} ;;
    *)                  body=${FAKE_SPECNEXT_BODY-}; rc=${FAKE_SPECNEXT_RC:-0} ;;
esac
[ "$rc" -ne 0 ] && echo "curl: (22) error fetching $url" >&2
[ "$rc" -eq 0 ] && printf '%s' "$body" > "$out"
exit "$rc"
FAKE
chmod +x "$T/bin/curl"
cat > "$T/bin/nap" <<'NAP'
#!/usr/bin/env bash
exit 0
NAP
chmod +x "$T/bin/nap"

export JNEXT_SD_DISTRO_SRC=$T/src.cpp JNEXT_SD_MIRROR_URL=https://mirror.example/m.zip \
       JNEXT_SD_FETCH_SLEEP=$T/bin/nap FAKE_MIRROR_URL=https://mirror.example/m.zip FAKE_LOG=$T/curl.log

# run <dirname> [VAR=value ...]: run the script with the fake curl first in PATH; sets rc, out (stdout), err
run() {
    local d=$1; shift
    : > "$FAKE_LOG"; rm -f "$FAKE_LOG.stdin"
    out=$(env PATH="$T/bin:$PATH" JNEXT_SD_DISTRO_DIR="$T/$d" "$@" bash "$SCRIPT" 2>"$T/err"); rc=$?
    err=$(cat "$T/err")
}
calls() { grep -c "^ARGV-URL" "$FAKE_LOG" 2>/dev/null || true; }
mirror_calls_to() { grep -c "^ARGV-URL $1\$" "$FAKE_LOG" 2>/dev/null || true; }
mirror_calls() { grep -c "^ARGV-URL $FAKE_MIRROR_URL" "$FAKE_LOG" 2>/dev/null || true; }

# SDF-01
mkdir -p "$T/d1"; printf '%s' "$GOOD" > "$T/d1/sn-emulator-26.11a.zip"
run d1 JNEXT_SD_MIRROR_USER=u JNEXT_SD_MIRROR_PASSWORD=p
[[ $rc -eq 0 && "$out" == "$T/d1/sn-emulator-26.11a.zip" && "$(calls)" == 0 ]] \
    && row SDF-01 1 "a cached zip with the pinned sha256 is used, no network" \
    || row SDF-01 0 "rc=$rc out=$out calls=$(calls) err=$err"

# SDF-02
run d2 FAKE_SPECNEXT_BODY="$GOOD"
ok2=0
[[ $rc -eq 0 && "$out" == "$T/d2/sn-emulator-26.11a.zip" && "$(mirror_calls)" == 0 && "$(calls)" == 1 \
   && "$err" == *"mirror is skipped"* && "$(cat "$out")" == "$GOOD" \
   && "$(grep -c '^ARGV-URL https://specnext.example/distro/26.11a/sn-emulator-26.11a.zip$' "$FAKE_LOG")" == 1 ]] && ok2=1
# one credential alone is no credentials
run d2b FAKE_SPECNEXT_BODY="$GOOD" JNEXT_SD_MIRROR_USER=u
[[ $rc -eq 0 && "$(mirror_calls)" == 0 ]] || ok2=0
[[ $ok2 -eq 1 ]] && row SDF-02 1 "no credentials (or only one): mirror never contacted, specnext.com used and verified" \
                 || row SDF-02 0 "rc=$rc out=$out mirror_calls=$(mirror_calls) calls=$(calls) err=$err"

# SDF-03
run d3 FAKE_MIRROR_BODY="$GOOD" FAKE_SPECNEXT_BODY=wrong JNEXT_SD_MIRROR_USER="$USER_SECRET" JNEXT_SD_MIRROR_PASSWORD="$PASS_SECRET"
leak=0
grep -qF -e "$USER_SECRET" -e "$PASS_SECRET" "$FAKE_LOG" && leak=1                     # argv and URLs
grep -qF -e "$USER_SECRET" -e "$PASS_SECRET" <<<"$err$out" && leak=1                    # the script's own output
[[ -f "$FAKE_LOG.stdin" ]] || leak=1
grep -qE "^ENV-SECRETS [1-9]" "$FAKE_LOG" && leak=1                                   # the secrets are unset before curl runs
want_cfg='user = "mirror-user-7f3a:p4ss\"w\\ord-9c1e"'                                  # " and \ escaped for curl -K
[[ "$(cat "$FAKE_LOG.stdin" 2>/dev/null)" == "$want_cfg" ]] || leak=1
left=$(grep -rlF -e "$USER_SECRET" -e "$PASS_SECRET" "$T/d3" 2>/dev/null | head -1)
[[ $rc -eq 0 && "$out" == "$T/d3/sn-emulator-26.11a.zip" && "$(calls)" == 1 && "$(mirror_calls)" == 1 && $leak -eq 0 && -z "$left" ]] \
    && row SDF-03 1 "mirror file with the pinned sha256 accepted; credentials only on curl's stdin (escaped), nowhere else" \
    || row SDF-03 0 "rc=$rc calls=$(calls) leak=$leak left=$left stdin=$(cat "$FAKE_LOG.stdin" 2>/dev/null) err=$err"

# SDF-04
run d4 FAKE_MIRROR_BODY="a stale file" FAKE_SPECNEXT_BODY="$GOOD" JNEXT_SD_MIRROR_USER=u JNEXT_SD_MIRROR_PASSWORD=p
STALESHA=$(printf '%s' "a stale file" | sha256sum | cut -d' ' -f1)
ls "$T/d4" > "$T/d4.ls"
[[ $rc -eq 0 && "$err" == *ERROR*"$STALESHA"*"$GOODSHA"* && "$(calls)" == 2 && "$(cat "$out")" == "$GOOD" \
   && "$(cat "$T/d4.ls")" == "sn-emulator-26.11a.zip" ]] \
    && row SDF-04 1 "a wrong mirror file is a loud error naming both hashes, discarded; specnext.com used" \
    || row SDF-04 0 "rc=$rc calls=$(calls) ls=$(cat "$T/d4.ls") err=$err"

# SDF-05
run d5 FAKE_MIRROR_RC=22 FAKE_SPECNEXT_BODY="$GOOD" JNEXT_SD_MIRROR_USER=u JNEXT_SD_MIRROR_PASSWORD=p
ok5=0; [[ $rc -eq 0 && "$(calls)" == 2 && "$err" == *"mirror fetch failed"* ]] && ok5=1
mkdir -p "$T/d5b"; printf 'tampered' > "$T/d5b/sn-emulator-26.11a.zip"
run d5b FAKE_SPECNEXT_BODY="$GOOD"
[[ $rc -eq 0 && "$(cat "$out")" == "$GOOD" && "$err" == *"does not hash to the pin"* ]] || ok5=0
[[ $ok5 -eq 1 ]] && row SDF-05 1 "a failed mirror falls back to specnext.com; a wrong cached zip is discarded and refetched" \
                 || row SDF-05 0 "ok5=$ok5 rc=$rc err=$err"

# SDF-06
run d6 FAKE_SPECNEXT_BODY="<html>not a zip</html>" JNEXT_SD_MIRROR_USER=u JNEXT_SD_MIRROR_PASSWORD=p FAKE_MIRROR_RC=22
ok6=0; [[ $rc -eq 1 && -z "$out" && ! -e "$T/d6" && "$err" == *"no verified copy"* && "$(calls)" == 5 ]] && ok6=1   # mirror + 4 specnext attempts
run d6b FAKE_SPECNEXT_RC=22
[[ $rc -eq 1 && -z "$out" && ! -e "$T/d6b" ]] || ok6=0
[[ $ok6 -eq 1 ]] && row SDF-06 1 "nothing obtainable: exit 1, empty stdout, no directory left; a wrong specnext body is never accepted" \
                 || row SDF-06 0 "ok6=$ok6 rc=$rc calls=$(calls) err=$err"

# SDF-07
run d7 JNEXT_SD_DISTRO_SRC="$T/nopin.cpp"
ok7=0; [[ $rc -eq 2 && -z "$out" && "$err" == *"cannot read the pinned"* ]] && ok7=1
# the real source: the sha256 the script pins must be the first 64-hex literal of the real kDistribution block
real=$(awk '/^const Pins kDistribution = \{/{on=1;next} on && /^    "[0-9a-f]{64}",$/{gsub(/[" ,]/,""); print; exit}' "$REAL_SRC")
run d7b JNEXT_SD_DISTRO_SRC="$REAL_SRC" FAKE_SPECNEXT_BODY="not the distribution"
[[ "$real" =~ ^[0-9a-f]{64}$ && "$err" == *"pinned $real"* && $rc -eq 1 ]] || ok7=0
[[ $ok7 -eq 1 ]] && row SDF-07 1 "an unreadable pin is exit 2; the real source's pin is the one enforced" \
                 || row SDF-07 0 "ok7=$ok7 real=$real rc=$rc err=$err"

# SDF-08: sd-master-ensure.sh in a scratch HOME with a fake jnext that records its address
H=$T/home; mkdir -p "$H/.jnext" "$T/d8"; printf '%s' "$GOOD" > "$T/d8/sn-emulator-26.11a.zip"
cat > "$T/jnext" <<'J'
#!/usr/bin/env bash
echo "URL=${JNEXT_SDCARD_DISTRO_URL-unset}" >> "$FAKE_JNEXT_LOG"
exit 1
J
chmod +x "$T/jnext"
sdens() {  # sdens <log> [env...]
    local log=$1; shift
    : > "$log"
    env -u JNEXT_SDCARD_DISTRO_URL -u JNEXT_REGRESSION_SD_STATE_DIR HOME="$H" PATH="$T/bin:$PATH" FAKE_JNEXT_LOG="$log" \
        JNEXT_SD_DISTRO_DIR="$T/d8" "$@" bash "$ROOT/tools/sd-master-ensure.sh" "$T/jnext" >/dev/null 2>&1 || true
}
sdens "$T/j1.log"
sdens "$T/j2.log" JNEXT_SDCARD_DISTRO_URL=file:///caller/chose.zip
[[ "$(cat "$T/j1.log")" == "URL=file://$T/d8/sn-emulator-26.11a.zip" && "$(cat "$T/j2.log")" == "URL=file:///caller/chose.zip" ]] \
    && row SDF-08 1 "the derive passes jnext the verified local zip as file://; a caller's own address wins" \
    || row SDF-08 0 "j1=$(cat "$T/j1.log") j2=$(cat "$T/j2.log")"

# SDF-09: the real workflows
if ! command -v python3 >/dev/null 2>&1; then row SDF-09 0 "python3 missing"; else
    why=$(python3 -I - "$ROOT" <<'PY' 2>&1
import sys, glob, re, yaml
root = sys.argv[1]
src = open(root + "/src/core/sdcard_provisioner.cpp").read()
m = re.search(r'const Pins kDistribution = \{\s*[^\n]*\n\s*"([^"]+)",\s*\n\s*\d+ull,\s*\n\s*"([0-9a-f]{64})"', src)
name, sha = m.group(1), m.group(2)
bad, zipkeys, fetch = [], 0, 0
for f in sorted(glob.glob(root + "/.github/workflows/*.yml")):
    text = open(f).read()
    d = yaml.safe_load(text)
    for k in (d.get("env") or {}):
        if str(k).startswith("JNEXT_SD_MIRROR"): bad.append("mirror secret in the workflow-level env: " + f)
    for jn, j in (d.get("jobs") or {}).items():
        for k in (j.get("env") or {}):
            if str(k).startswith("JNEXT_SD_MIRROR"): bad.append("mirror secret in the job-level env: %s/%s" % (f, jn))
        for st in j.get("steps") or []:
            w = st.get("with") or {}
            u = str(st.get("uses", ""))
            key, path = str(w.get("key", "")), str(w.get("path", ""))
            where = "%s/%s/%s" % (f.rsplit("/", 1)[1], jn, st.get("name", "?"))
            if u.startswith("actions/cache") and ("sd-distro" in key or "flatpak-source" in key or "downloads" in path or "sdcard" in path or "sdcard" in key):
                zipkeys += 1
                if key != "flatpak-source-%s-%s" % (name, sha) or path != ".flatpak-builder/downloads/" + sha:
                    bad.append("zip cache key/path not the pin's: " + where)
            if u.startswith("actions/upload-artifact") and re.search(r"sd-distro|flatpak-builder|\.zip|sdcard|\.img", path):
                if not re.search(r"jnext-.*(\.zip|\.dmg)|build/|dist", path): bad.append("upload-artifact may carry the zip: " + where)
                if ".flatpak-builder" in path or "sdcard" in path or ".img" in path: bad.append("upload-artifact path names the zip/card: " + where)
            env = st.get("env") or {}
            has = [k for k in env if k.startswith("JNEXT_SD_MIRROR_")]
            if has:
                fetch += 1
                if sorted(has) != ["JNEXT_SD_MIRROR_PASSWORD", "JNEXT_SD_MIRROR_URL", "JNEXT_SD_MIRROR_USER"]: bad.append("fetch step does not pass exactly user, password and URL: " + where)
                if st.get("run") != "make sd-distro-fetch": bad.append("mirror secrets in a step that is not `make sd-distro-fetch`: " + where)
    # the secrets may appear nowhere else: every mention is one of those env lines
    for i, line in enumerate(text.splitlines()):
        if "secrets.JNEXT_SD_MIRROR" in line and not re.match(r"\s+JNEXT_SD_MIRROR_(USER|PASSWORD|URL): \$\{\{ secrets\.JNEXT_SD_MIRROR_(USER|PASSWORD|URL) \}\}$", line):
            bad.append("secret used outside a step env line: %s:%d" % (f, i + 1))
        if "JNEXT_SD_MIRROR" in line and re.search(r"run:.*JNEXT_SD_MIRROR|curl .*JNEXT_SD_MIRROR", line):
            bad.append("secret on a command line: %s:%d" % (f, i + 1))
if zipkeys < 8 or fetch < 8: bad.append("too few zip cache steps (%d) or fetch steps (%d): the check found nothing" % (zipkeys, fetch))
print("\n".join(bad)); sys.exit(1 if bad else 0)
PY
    ) && row SDF-09 1 "every zip cache key/path is the pin's, secrets only in make sd-distro-fetch step envs, no upload of the zip" \
      || row SDF-09 0 "$why"
fi

# SDF-10
SECRET_URL=https://secret-host-1b7e.example/private/path-42.zip
run d10 FAKE_MIRROR_URL=$SECRET_URL JNEXT_SD_MIRROR_URL=$SECRET_URL FAKE_MIRROR_BODY="$GOOD" JNEXT_SD_MIRROR_USER=u JNEXT_SD_MIRROR_PASSWORD=p
ok10=0; [[ $rc -eq 0 && "$(mirror_calls_to "$SECRET_URL")" == 1 && "$(calls)" == 1 && "$err" != *secret-host* ]] && ok10=1
run d10b FAKE_MIRROR_URL=$SECRET_URL JNEXT_SD_MIRROR_URL=$SECRET_URL FAKE_MIRROR_RC=22 FAKE_SPECNEXT_BODY="$GOOD" JNEXT_SD_MIRROR_USER=u JNEXT_SD_MIRROR_PASSWORD=p
[[ $rc -eq 0 && "$err" != *secret-host* && "$err" != *path-42* ]] || ok10=0
# no address: the mirror is skipped even with both credentials, and no URL but specnext's is ever fetched
run d10c JNEXT_SD_MIRROR_URL= FAKE_SPECNEXT_BODY="$GOOD" JNEXT_SD_MIRROR_USER=u JNEXT_SD_MIRROR_PASSWORD=p
[[ $rc -eq 0 && "$(calls)" == 1 && "$(grep -c '^ARGV-URL https://specnext.example/' "$FAKE_LOG")" == 1 ]] || ok10=0
# an address but one credential missing: skipped
run d10d JNEXT_SD_MIRROR_URL=$SECRET_URL FAKE_MIRROR_URL=$SECRET_URL FAKE_SPECNEXT_BODY="$GOOD" JNEXT_SD_MIRROR_USER=u JNEXT_SD_MIRROR_PASSWORD=
[[ $rc -eq 0 && "$(calls)" == 1 && "$(mirror_calls_to "$SECRET_URL")" == 0 ]] || ok10=0
[[ $ok10 -eq 1 ]] && row SDF-10 1 "JNEXT_SD_MIRROR_URL is the mirror fetched is the only mirror (none when empty or a credential is missing), and is never printed" \
                  || row SDF-10 0 "ok10=$ok10 rc=$rc err=$err"

# SDF-11: pgo-train.sh with a runner (the macOS / wine branch) and a stub jnext that records its address
P=$T/pgo; mkdir -p "$P/tree" "$P/prof" "$P/d11" "$P/home"
printf 'CMAKE_CXX_COMPILER:FILEPATH=/usr/bin/c++\n' > "$P/tree/CMakeCache.txt"
printf '%s' "$GOOD" > "$P/d11/sn-emulator-26.11a.zip"
printf '#!/usr/bin/env bash\necho "URL=${JNEXT_SDCARD_DISTRO_URL-unset}" >> "$FAKE_JNEXT_LOG"\nexit 1\n' > "$P/tree/jnext"
printf '#!/bin/sh\nexec "$@"\n' > "$T/bin/wine"
chmod +x "$P/tree/jnext" "$T/bin/wine"
pgo() {  # pgo <log> <runner> [env...]
    local log=$1 runner=$2; shift 2
    : > "$log"
    env -u JNEXT_SDCARD_DISTRO_URL -u JNEXT_REGRESSION_SD_STATE_DIR HOME="$P/home" PATH="$T/bin:$PATH" FAKE_JNEXT_LOG="$log" \
        JNEXT_SD_DISTRO_DIR="$P/d11" JNEXT_PGO_RUNNER="$runner" "$@" bash "$ROOT/tools/pgo-train.sh" "$P/tree/jnext" "$P/prof" >/dev/null 2>&1 || true
}
pgo "$T/p1.log" env
pgo "$T/p2.log" wine
pgo "$T/p3.log" env JNEXT_SDCARD_DISTRO_URL=file:///caller/chose.zip
[[ "$(cat "$T/p1.log")" == "URL=file://$P/d11/sn-emulator-26.11a.zip" && "$(cat "$T/p2.log")" == "URL=file:///Z:$P/d11/sn-emulator-26.11a.zip" \
   && "$(cat "$T/p3.log")" == "URL=file:///caller/chose.zip" ]] \
    && row SDF-11 1 "pgo-train's runner branch hands jnext file://<zip> (file:///Z:<zip> under wine); a caller's address wins" \
    || row SDF-11 0 "p1=$(cat "$T/p1.log") p2=$(cat "$T/p2.log") p3=$(cat "$T/p3.log")"

# SDF-12: the candidate-card seam, with the real zip present (a fake pin via the source seam)
C=$T/cand; mkdir -p "$C/sdcard"
printf 'raw' > "$C/sdcard/cspect-next-1gb.img"
printf '%s  cspect-next-1gb.img\n' "$(printf raw | sha256sum | cut -d' ' -f1)" > "$C/sdcard/cspect-next-1gb.img.sha256"
printf 'sn-emulator-26.11a.zip\n' > "$C/sdcard/cspect-next-1gb.img.distro"
: > "$T/c1.log"
env -u JNEXT_SDCARD_DISTRO_URL HOME="$P/home" PATH="$T/bin:$PATH" FAKE_JNEXT_LOG="$T/c1.log" JNEXT_REGRESSION_SD_STATE_DIR="$C" \
    JNEXT_SD_DISTRO_DIR="$P/d11" JNEXT_REGRESSION_LIB_NO_INIT=1 PROJECT_DIR="$ROOT" JNEXT="$P/tree/jnext" \
    bash -c 'source "$PROJECT_DIR/test/00regression/test-functions.inc"; sd_master_gate' >/dev/null 2>&1 || true
pgo "$T/c2.log" env JNEXT_REGRESSION_SD_STATE_DIR="$C"
[[ "$(cat "$T/c1.log")" == "URL=file:///nonexistent-candidate-card-never-download/sn-emulator-26.11a.zip" && "$(cat "$T/c2.log")" == "URL=" ]] \
    && row SDF-12 1 "under the candidate-card seam a present zip is never handed to jnext (sd_rederive, pgo-train)" \
    || row SDF-12 0 "c1=$(cat "$T/c1.log") c2=$(cat "$T/c2.log")"

finish
