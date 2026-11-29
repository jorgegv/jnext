#!/usr/bin/env bash
#
# Contract test: the NextZXOS distribution ZIP cache key in .github/workflows names the zip and the
# sha256 that jnext itself pins (GH #494, reworked when the cache moved from the ~1 GB derived card to the
# 69 MB zip: tools/sd-distro-fetch.sh).
#
# The key is `flatpak-source-<zip name>-<sha256>` and the path `.flatpak-builder/downloads/<sha256>` (the
# Flatpak job's own entry, now shared by every job and OS). Those were hand-kept copies of
# minimal_card::kDistribution in src/core/sdcard_provisioner.cpp, and the old per-image key drifted once
# (the Intel macOS jobs kept 24.11 after every other key moved to 26.11, so every Intel job missed the
# cache). The source is the oracle; this reads it with sed/awk only, spelled the portable way.
#
#   CIKEY-01  every zip cache key is exactly flatpak-source-<name>-<sha256> read from the source
#   CIKEY-02  there is ONE key (every job and OS shares the cache entry)
#   CIKEY-03  the parser fails loud: it reads a fixture source and fixture workflows correctly, and
#             refuses (never passes) a stale key, a source with no definition and a directory with no keys
#   CIKEY-04  the compare is exact: a distribution name with a trailing letter ("26.11a") must keep it,
#             and a sha256 that differs in its last character is refused
#   CIKEY-05  every zip cache path is .flatpak-builder/downloads/<sha256> (a stale sha in the path is refused)
#   CIKEY-06  every fedora container job that uses actions/cache runs `dnf upgrade -y` (or
#             test/ci-deps.sh, which does) before its first cache step (GH #580)
#
set -u
cd "$(dirname "$0")/../.." || exit 2   # repo root

RED='\033[0;31m'; GREEN='\033[0;32m'; RESET='\033[0m'
pass=0; fail=0
ok()  { printf "  ${GREEN}PASS${RESET} %s\n" "$1"; pass=$((pass+1)); }
bad() { printf "  ${RED}FAIL${RESET} %s\n" "$1"; fail=$((fail+1)); }

tmp=$(mktemp -d); trap 'rm -rf "$tmp"' EXIT

# read_expected <source.cpp> - print "<zip name> <sha256>" (kDistribution's 2nd and 4th initializer); fail printing nothing.
read_expected() {
    local src=$1 out name sha
    out=$(awk '
        /^const Pins kDistribution = \{/ { on = 1; n = 0; next }
        on && /^\};/ { exit }
        on { s = $0; gsub(/^[ \t]+|[ \t]*,[ \t]*$/, "", s); gsub(/"/, "", s); n++; if (n == 2) print s; if (n == 4) print s }' "$src" 2>/dev/null)
    name=$(sed -n 1p <<<"$out"); sha=$(sed -n 2p <<<"$out")
    [[ "$name" =~ ^sn-emulator-[0-9][0-9.]*[a-z]?\.zip$ && "$sha" =~ ^[0-9a-f]{64}$ ]] || return 1
    printf '%s %s\n' "$name" "$sha"
}

# keys <workflow dir> - every `flatpak-source-*` cache key, one per line
keys() { grep -rhoE 'flatpak-source-[A-Za-z0-9._-]+' "$1"/*.yml 2>/dev/null | sort; }
# paths <workflow dir> - every zip cache path
paths() { grep -rhoE 'path: \.flatpak-builder/downloads/[A-Za-z0-9._-]*' "$1"/*.yml 2>/dev/null | sed 's/^path: //' | sort; }

# check_keys <workflow dir> <source.cpp> - print the offending keys; fail loud when it
# cannot read the source or finds no key at all (a check that finds nothing proves nothing).
check_keys() {
    local dir=$1 src=$2 exp want k bad="" n=0
    exp=$(read_expected "$src") || { echo "cannot read kDistribution from $src"; return 2; }
    want="flatpak-source-${exp% *}-${exp#* }"
    while IFS= read -r k; do
        [ -n "$k" ] || continue
        n=$((n + 1))
        [[ "$k" == "$want" ]] || bad="$bad $k"
    done < <(keys "$dir")
    [ "$n" -gt 0 ] || { echo "no flatpak-source key found under $dir"; return 2; }
    [ -z "$bad" ] || { echo "keys not $want:$bad"; return 1; }
    return 0
}

check_paths() {
    local dir=$1 src=$2 exp want k bad="" n=0
    exp=$(read_expected "$src") || { echo "cannot read kDistribution from $src"; return 2; }
    want=".flatpak-builder/downloads/${exp#* }"
    while IFS= read -r k; do
        [ -n "$k" ] || continue
        n=$((n + 1))
        [[ "$k" == "$want" ]] || bad="$bad $k"
    done < <(paths "$dir")
    [ "$n" -gt 0 ] || { echo "no zip cache path found under $dir"; return 2; }
    [ -z "$bad" ] || { echo "paths not $want:$bad"; return 1; }
    return 0
}

# upgrade_order <workflow dir> - GH #580: in a fedora container, installing a -devel from `updates` upgrades its
# runtime library but not the base image's CLI of the same package (libzstd 1.6.0 beside zstd 1.5.7, whose CLI
# refuses it), and actions/cache runs the container's tar --use-compress-program unzstd: every restore failed. So a
# job whose container is fedora:* and that uses actions/cache must run `dnf upgrade -y` or `bash test/ci-deps.sh `
# (which upgrades) on a line BEFORE its first cache step. Prints "<file>:<job>" per offender; fails loud (2) when it
# finds no fedora job with a cache (a check that finds nothing proves nothing).
upgrade_order() {
    local out
    out=$(awk '
        function flush() {
            if (fed && cache) { n++; if (!upg || upg > cache) print FILENAME ":" job }
            fed = 0; cache = 0; upg = 0
        }
        FNR == 1 { flush(); job = "" }
        /^  [A-Za-z0-9_-]+:[ \t]*$/ { flush(); job = $1; sub(/:$/, "", job); next }
        /^[ \t]*#/ { next }
        /^[ \t]+(container|image):[ \t]*fedora:/ { fed = 1 }
        /uses:[ \t]*actions\/cache/ { if (!cache) cache = FNR }
        /dnf upgrade -y|bash test\/ci-deps\.sh / { if (!upg) upg = FNR }
        END { flush(); print "N=" n + 0 }' "$1"/*.yml)
    grep -q '^N=[1-9]' <<<"$out" || { echo "no fedora job with an actions/cache step found under $1"; return 2; }
    out=$(grep -v '^N=' <<<"$out" || true)
    [ -z "$out" ] || { echo "$out"; return 1; }
    return 0
}

SRC=src/core/sdcard_provisioner.cpp
WF=.github/workflows

out=$(check_keys "$WF" "$SRC"); rc=$?
if [ "$rc" -eq 0 ]; then ok "CIKEY-01 every zip cache key is flatpak-source-$(read_expected "$SRC" | tr ' ' '-') (kDistribution of $SRC)"
else bad "CIKEY-01 $out"; fi

distinct=$(keys "$WF" | sort -u)
if [ "$(wc -l <<<"$distinct")" -eq 1 ] && [ -n "$distinct" ]; then ok "CIKEY-02 one cache key for every job and OS ($distinct)"
else bad "CIKEY-02 the zip cache keys are not one key: $(tr '\n' ' ' <<<"$distinct")"; fi

# CIKEY-03: fixtures. A source and workflows that agree parse and pass; a stale key, a
# source with no definition, and a directory with no keys are each refused.
SHA1=1111111111111111111111111111111111111111111111111111111111111111
SHA2=1111111111111111111111111111111111111111111111111111111111111112
mksrc() { printf 'const Pins kDistribution = {\n    sdcard::kDistroUrl,\n    "%s",\n    123ull,\n    "%s",\n    "e2b6",\n};\n' "$1" "$2"; }
mkdir -p "$tmp/wf-ok" "$tmp/wf-stale" "$tmp/wf-none"
mksrc sn-emulator-99.12.zip $SHA1 > "$tmp/src-ok.cpp"
printf 'x: flatpak-source-sn-emulator-99.12.zip-%s\ny: flatpak-source-sn-emulator-99.12.zip-%s\n' $SHA1 $SHA1 > "$tmp/wf-ok/a.yml"
printf 'x: flatpak-source-sn-emulator-99.12.zip-%s\ny: flatpak-source-sn-emulator-99.11.zip-%s\n' $SHA1 $SHA1 > "$tmp/wf-stale/a.yml"
printf 'nothing: here\n' > "$tmp/wf-none/a.yml"
printf 'const int kFixedImageRecipe = 7;\n' > "$tmp/src-nodef.cpp"
msg=""
[ "$(read_expected "$tmp/src-ok.cpp")" = "sn-emulator-99.12.zip $SHA1" ] || msg="$msg reader-wrong;"
check_keys "$tmp/wf-ok" "$tmp/src-ok.cpp" >/dev/null || msg="$msg agreeing-fixture-refused;"
check_keys "$tmp/wf-stale" "$tmp/src-ok.cpp" >/dev/null && msg="$msg stale-key-accepted;"
check_keys "$tmp/wf-ok" "$tmp/src-nodef.cpp" >/dev/null && msg="$msg missing-definition-accepted;"
check_keys "$tmp/wf-none" "$tmp/src-ok.cpp" >/dev/null && msg="$msg no-keys-accepted;"
if [ -z "$msg" ]; then ok "CIKEY-03 the parser reads a fixture source, and refuses a stale key, a missing definition and a directory with no keys"
else bad "CIKEY-03 $msg"; fi

# CIKEY-04: SpecNext's point releases carry a letter (sn-emulator-26.11a.zip); the compare is exact.
mkdir -p "$tmp/wf-noletter" "$tmp/wf-lastchar" "$tmp/wf-a"
mksrc sn-emulator-99.12a.zip $SHA1 > "$tmp/src-a.cpp"
printf 'x: flatpak-source-sn-emulator-99.12a.zip-%s\n' $SHA1 > "$tmp/wf-a/a.yml"
printf 'x: flatpak-source-sn-emulator-99.12.zip-%s\n' $SHA1 > "$tmp/wf-noletter/a.yml"
printf 'x: flatpak-source-sn-emulator-99.12.zip-%s\n' $SHA2 > "$tmp/wf-lastchar/a.yml"
msg=""
check_keys "$tmp/wf-a" "$tmp/src-a.cpp" >/dev/null || msg="$msg agreeing-letter-fixture-refused;"
check_keys "$tmp/wf-noletter" "$tmp/src-a.cpp" >/dev/null && msg="$msg letterless-key-accepted-for-letter-source;"
check_keys "$tmp/wf-lastchar" "$tmp/src-ok.cpp" >/dev/null && msg="$msg last-char-sha-difference-accepted;"
if [ -z "$msg" ]; then ok "CIKEY-04 a trailing letter in the distribution name and the last hex digit of the sha256 are compared exactly"
else bad "CIKEY-04 $msg"; fi

# CIKEY-05: the cached path carries the sha256 too (the Flatpak job's download layout).
mkdir -p "$tmp/wp-ok" "$tmp/wp-stale"
printf 'path: .flatpak-builder/downloads/%s\n' $SHA1 > "$tmp/wp-ok/a.yml"
printf 'path: .flatpak-builder/downloads/%s\npath: .flatpak-builder/downloads/%s\n' $SHA1 $SHA2 > "$tmp/wp-stale/a.yml"
msg=""
out=$(check_paths "$WF" "$SRC") || msg="$msg real:$out;"
check_paths "$tmp/wp-ok" "$tmp/src-ok.cpp" >/dev/null || msg="$msg agreeing-path-refused;"
check_paths "$tmp/wp-stale" "$tmp/src-ok.cpp" >/dev/null && msg="$msg stale-path-accepted;"
check_paths "$tmp/wf-none" "$tmp/src-ok.cpp" >/dev/null && msg="$msg no-paths-accepted;"
if [ -z "$msg" ]; then ok "CIKEY-05 every zip cache path is .flatpak-builder/downloads/<sha256 of the source> (a stale one is refused)"
else bad "CIKEY-05 $msg"; fi

# CIKEY-06 (GH #580): the real workflows pass; fixtures pin the rule both ways.
mkdir -p "$tmp/up-comment" "$tmp/up-bad" "$tmp/up-ok" "$tmp/up-late" "$tmp/up-ubuntu" "$tmp/up-deps" "$tmp/up-none"
job() {   # job <container> <steps...>: a one-job workflow on stdout
    printf 'jobs:\n  build:\n    runs-on: ubuntu-latest\n    container: %s\n    steps:\n' "$1"; shift
    printf '%s\n' "$@"
}
job fedora:45 '      - run: dnf install -y git' '      - uses: actions/cache@v5' > "$tmp/up-bad/a.yml"
job fedora:45 '      - run: |' '          dnf upgrade -y' '          dnf install -y git' '      - uses: actions/cache/restore@v5' > "$tmp/up-ok/a.yml"
job fedora:45 '      - uses: actions/cache@v5' '      - run: dnf upgrade -y' > "$tmp/up-late/a.yml"
job ubuntu:24.04 '      - run: apt-get install -y git' '      - uses: actions/cache@v5' > "$tmp/up-ubuntu/a.yml"
job fedora:45 '      # dnf upgrade -y (commented out: does not count)' '      - run: dnf install -y git' '      - uses: actions/cache@v5' > "$tmp/up-comment/a.yml"
job fedora:45 '      # dnf upgrade -y (a comment does not count)' '      - run: bash test/ci-deps.sh test' '      - uses: actions/cache@v5' > "$tmp/up-deps/a.yml"
job fedora:45 '      - run: dnf install -y git' > "$tmp/up-none/a.yml"
out=$(upgrade_order "$WF"); rc=$?
msg=""
[ "$rc" -eq 0 ] || msg="$msg real-workflows: $out;"
upgrade_order "$tmp/up-bad" >/dev/null && msg="$msg no-upgrade-accepted;"
upgrade_order "$tmp/up-ok" >/dev/null || msg="$msg upgrade-before-cache-refused;"
upgrade_order "$tmp/up-late" >/dev/null && msg="$msg upgrade-after-cache-accepted;"
upgrade_order "$tmp/up-ubuntu" >/dev/null 2>&1 && msg="$msg ubuntu-only-treated-as-found;"
upgrade_order "$tmp/up-deps" >/dev/null || msg="$msg ci-deps-before-cache-refused;"
upgrade_order "$tmp/up-comment" >/dev/null && msg="$msg commented-upgrade-accepted;"
upgrade_order "$tmp/up-none" >/dev/null && msg="$msg no-cache-job-accepted;"
if [ -z "$msg" ]; then ok "CIKEY-06 every fedora container job that uses actions/cache upgrades the image before its first cache step (and a job without it, or with it after the cache, is refused)"
else bad "CIKEY-06 $msg"; fi

printf '\nTotal: %d  Pass: %d  Fail: %d\n' $((pass+fail)) "$pass" "$fail"
[ "$fail" -eq 0 ]
