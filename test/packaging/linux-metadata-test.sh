#!/usr/bin/env bash
#
# Contract tests for packaging/verify-linux-metadata.sh (GH #620).
#
# That script fails a package recipe whose rpm or deb carries CPack's
# placeholder description, a licence GNOME Software shows as "Special
# License", or (rpm) owns directories of other packages. The oracle is the
# repository's own assets (description.txt, the metainfo): good fixtures are
# built FROM them, bad ones are the 1.5.0 values.
#
# Hermetic: `rpm` and `dpkg-deb` are stubs on PATH answering from a fixture
# directory <package>.d (summary, description, license, requires, files,
# deb-description). The real packages are checked by the package recipes and
# the package rows of packaging-test.sh.
#
set -u

cd "$(dirname "$0")/../.." || exit 2   # repo root

SCRIPT=$PWD/packaging/verify-linux-metadata.sh
DESC=$PWD/packaging/assets/description.txt
META=$PWD/packaging/assets/io.github.zxjogv.jnext.metainfo.xml
RED='\033[0;31m'; GREEN='\033[0;32m'; RESET='\033[0m'

WORK=$(mktemp -d)
trap 'rm -rf "$WORK"' EXIT

pass=0; fail=0
ok()  { printf "  ${GREEN}PASS${RESET} %-10s %s\n" "$1" "$2"; pass=$((pass+1)); }
bad() { printf "  ${RED}FAIL${RESET} %-10s %s\n" "$1" "$2"; fail=$((fail+1)); }

SUMMARY=$(sed -n 's|^[[:space:]]*<summary>\(.*\)</summary>.*|\1|p' "$META" | head -1)
LICENSE=$(sed -n 's|^[[:space:]]*<project_license>\(.*\)</project_license>.*|\1|p' "$META" | head -1)
GENERIC=$(grep -v '^$' /usr/share/cmake*/Templates/CPack.GenericDescription.txt 2>/dev/null | head -3)
[ -n "$GENERIC" ] || GENERIC=$'DESCRIPTION\n===========\nThis is an installer created using CPack (https://cmake.org).'

BIN=$WORK/bin
mkdir -p "$BIN"
cat > "$BIN/rpm" <<'STUB'
#!/usr/bin/env bash
pkg=${@: -1}; d=$pkg.d
[ "$1" = -qp ] || { echo "rpm stub: bad args: $*" >&2; exit 2; }
case "$*" in
    *'%{SUMMARY}'*)     cat "$d/summary" ;;
    *'%{DESCRIPTION}'*) cat "$d/description" ;;
    *'%{LICENSE}'*)     cat "$d/license" ;;
    *--requires*)       cat "$d/requires" ;;
    *FILEMODES*)        cat "$d/files" ;;
    *) echo "rpm stub: unknown query: $*" >&2; exit 2 ;;
esac
[ -e "$d/fail" ] && exit 1
exit 0
STUB
cat > "$BIN/dpkg-deb" <<'STUB'
#!/usr/bin/env bash
[ "$1" = -f ] && [ "$3" = Description ] || { echo "dpkg-deb stub: bad args: $*" >&2; exit 2; }
cat "$2.d/deb-description"
[ -e "$2.d/fail" ] && exit 1
exit 0
STUB
chmod +x "$BIN"/*

GOODFILES=$'drwxr-xr-x /usr/share/doc/jnext\ndrwxr-xr-x /usr/share/doc/jnext/licenses\ndrwxr-xr-x /usr/share/jnext\n-rwxr-xr-x /usr/bin/jnext\n-rw-r--r-- /usr/share/applications/io.github.zxjogv.jnext.desktop\n-rw-r--r-- /usr/share/jnext/48rom.map'

# mkrpm <name> [field=value ...]: a fixture rpm, the good one with fields overridden
mkrpm() {
    local n=$1; shift
    local p=$WORK/$n.rpm d=$WORK/$n.rpm.d
    mkdir -p "$d"; : > "$p"
    printf '%s\n' "$SUMMARY" > "$d/summary"
    cp "$DESC" "$d/description"
    printf '%s\n' "$LICENSE" > "$d/license"
    printf 'libc.so.6()(64bit)\nhicolor-icon-theme\nrpmlib(CompressedFileNames) <= 3.0.4-1\n' > "$d/requires"
    printf '%s\n' "$GOODFILES" > "$d/files"
    local kv
    for kv in "$@"; do printf '%b\n' "${kv#*=}" > "$d/${kv%%=*}"; done
}
# mkdeb <name> <description text>
mkdeb() {
    local p=$WORK/$1.deb; mkdir -p "$p.d"; : > "$p"; printf '%s\n' "$2" > "$p.d/deb-description"
}

# run_case <id> <desc> <want_rc> <path> -- <pattern...>  ('!pat' must be absent)
run_case() {
    local id=$1 desc=$2 want_rc=$3 path=$4; shift 4
    [ "${1:-}" = -- ] && shift
    local out rc p okrow=1 why=""
    out=$(PATH="$BIN:$PATH" bash "$SCRIPT" "$path" 2>&1); rc=$?
    [ "$rc" -eq "$want_rc" ] || { okrow=0; why="exit $rc, wanted $want_rc"; }
    for p in "$@"; do
        case "$p" in
            '!'*) grep -qF -- "${p#!}" <<<"$out" && { okrow=0; why="${why:+$why; }present '${p#!}'"; } ;;
            *)    grep -qF -- "$p"    <<<"$out" || { okrow=0; why="${why:+$why; }missing '$p'"; } ;;
        esac
    done
    if [ "$okrow" -eq 1 ]; then ok "$id" "$desc"
    else bad "$id" "$desc [$why]"; printf '%s\n' "$out" | sed -e 's/^/        | /' | head -20; fi
}

mkrpm good
run_case PKGMETA-01 "good rpm: summary, description, licence, Requires, only its own directories" 0 "$WORK/good.rpm" -- \
    "verify-linux-metadata: ok" '!BAD PACKAGE'
mkrpm generic "description=$(printf '%s' "$GENERIC")"
run_case PKGMETA-02 "rpm with CPack's generic description fails, naming the description" 1 "$WORK/generic.rpm" -- \
    "description is not packaging/assets/description.txt"
mkrpm nodesc description=
run_case PKGMETA-03 "rpm with an empty description fails" 1 "$WORK/nodesc.rpm" -- "description: query printed nothing"
mkrpm oldlic license=GPLv3
run_case PKGMETA-04 "rpm licence GPLv3 (the 1.5.0 value) fails, naming the licence" 1 "$WORK/oldlic.rpm" -- \
    "licence is 'GPLv3'"
mkrpm onlylic license=GPL-3.0-only
run_case PKGMETA-05 "rpm licence GPL-3.0-only (valid SPDX, not the metainfo's) fails" 1 "$WORK/onlylic.rpm" -- \
    "licence is 'GPL-3.0-only'"
mkrpm ownapps "files=$GOODFILES\ndrwxr-xr-x /usr/share/applications"
run_case PKGMETA-06 "rpm owning /usr/share/applications fails, naming it" 1 "$WORK/ownapps.rpm" -- \
    "owns the directory /usr/share/applications,"
mkrpm owndeep "files=$GOODFILES\ndrwxr-xr-x /usr/share/icons/hicolor/512x512/apps"
run_case PKGMETA-07 "rpm owning a deep shared directory fails, naming it" 1 "$WORK/owndeep.rpm" -- \
    "owns the directory /usr/share/icons/hicolor/512x512/apps,"
mkrpm nohicolor 'requires=libc.so.6()(64bit)\nrpmlib(CompressedFileNames) <= 3.0.4-1'
run_case PKGMETA-08 "rpm without hicolor-icon-theme in Requires fails" 1 "$WORK/nohicolor.rpm" -- \
    "does not require hicolor-icon-theme"
mkrpm empty files=
run_case PKGMETA-09 "an rpm whose file query prints nothing fails: a check of nothing is not a pass" 1 "$WORK/empty.rpm" -- \
    "files: query printed nothing"
mkrpm othersum "summary=An emulator"
run_case PKGMETA-10 "rpm summary differing from the metainfo's fails" 1 "$WORK/othersum.rpm" -- \
    "summary is 'An emulator'"

LONG=$(sed -e 's/^$/ ./' -e 's/^\([^ .]\)/ \1/' "$DESC")
mkdeb good "$SUMMARY"$'\n'"$LONG"
run_case PKGMETA-11 "good deb: summary line then the description paragraph" 0 "$WORK/good.deb" -- \
    "verify-linux-metadata: ok" '!BAD PACKAGE'
mkdeb summaryonly "$SUMMARY"
run_case PKGMETA-12 "deb with the summary only (the 1.5.0 output) fails" 1 "$WORK/summaryonly.deb" -- \
    "long description is not packaging/assets/description.txt"
mkdeb oneword "$SUMMARY"$'\n'"$(sed 's/emulator/emulators/' <<<"$LONG")"
run_case PKGMETA-13 "deb long description differing by one word fails" 1 "$WORK/oneword.deb" -- \
    "long description is not packaging/assets/description.txt"
: > "$WORK/pkg.tar"
run_case PKGMETA-14 "a path that is neither .rpm nor .deb is a usage error (exit 2)" 2 "$WORK/pkg.tar" -- "usage:"

# ----- gaps found in review round 1
mkdeb othersum "An emulator"$'\n'"$LONG"
run_case PKGMETA-19 "deb whose first line is not the metainfo summary fails" 1 "$WORK/othersum.deb" -- \
    "summary is 'An emulator'"
mkrpm rpmfail
: > "$WORK/rpmfail.rpm.d/fail"
run_case PKGMETA-20 "rpm query printing good output then exiting non-zero fails: query failed" 1 "$WORK/rpmfail.rpm" -- \
    "query failed"
mkdeb debfail "$SUMMARY"$'\n'"$LONG"
: > "$WORK/debfail.deb.d/fail"
run_case PKGMETA-21 "dpkg-deb query printing good output then exiting non-zero fails: query failed" 1 "$WORK/debfail.deb" -- \
    "query failed"
mkrpm nearmiss 'requires=libc.so.6()(64bit)\nhicolor-icon-theme-devel'
run_case PKGMETA-22 "rpm requiring only hicolor-icon-theme-devel fails (exact match)" 1 "$WORK/nearmiss.rpm" -- \
    "does not require hicolor-icon-theme"

# ----- real files: the sources the CPack and spec packages are made from agree
norm() { tr -s '[:space:]' ' ' | sed -e 's/^ //' -e 's/ $//'; }
specdesc=$(sed -n '/^%description/,/^%prep/p' packaging/rpm/jnext.spec | sed -e '1d' -e '$d' | norm)
if [ -n "$specdesc" ] && [ "$specdesc" = "$(norm < "$DESC")" ]; then
    ok PKGMETA-15 "spec %description equals packaging/assets/description.txt"
else
    bad PKGMETA-15 "spec %description differs from packaging/assets/description.txt"
fi
speclic=$(sed -n 's/^License:[[:space:]]*//p' packaging/rpm/jnext.spec | head -1)
if [ -n "$LICENSE" ] && [ "$speclic" = "$LICENSE" ]; then
    ok PKGMETA-16 "spec License equals the metainfo's project_license ($LICENSE)"
else
    bad PKGMETA-16 "spec License '$speclic' differs from the metainfo's '$LICENSE'"
fi
if [ "$LICENSE" = GPL-3.0-or-later ] && tr -s '[:space:]' ' ' < README.md | grep -qF 'either version 3 of the License, or (at your option) any later version'; then
    ok PKGMETA-17 "project_license is GPL-3.0-or-later, as the README grant says"
else
    bad PKGMETA-17 "project_license '$LICENSE' does not match the README's or-later grant"
fi
cp_lic() { awk -v f="$1" '$0=="Files: " f {getline; getline; sub(/^License: /,""); print; exit}' packaging/debian/copyright; }
if [ "$(cp_lic '*')" = GPL-3+ ] && [ "$(cp_lic 'third_party/fuse-z80/*')" = GPL-2+ ]; then
    ok PKGMETA-18 "debian/copyright: jnext GPL-3+, FUSE GPL-2+"
else
    bad PKGMETA-18 "debian/copyright: jnext '$(cp_lic '*')', FUSE '$(cp_lic 'third_party/fuse-z80/*')'"
fi

printf '\nTotal: %d  Passed: %d  Failed: %d\n' "$((pass + fail))" "$pass" "$fail"
[ "$fail" -eq 0 ]
