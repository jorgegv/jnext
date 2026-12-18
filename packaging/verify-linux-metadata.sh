#!/usr/bin/env bash
#
# verify-linux-metadata.sh <package.rpm|package.deb>
#
# Fail unless the package carries the metadata GNOME Software and apt show
# (GH #620). The expected values are read from this repository's own assets:
#
#   summary      == <summary> of the AppStream metainfo
#   description  == packaging/assets/description.txt   (CPack's generic
#                   placeholder, or the bare summary of a deb, fails)
#   rpm licence  == <project_license> of the metainfo   (an SPDX id: GNOME
#                   Software shows anything else as "Special License")
#   rpm Requires hicolor-icon-theme, the owner of the icon directories
#   rpm owns no directory but /usr/share/doc/jnext, /usr/share/jnext and
#   what is below them (checked by class, so a shared directory nobody
#   listed fails too: the rpm owned /usr/share/applications, /usr/share/icons
#   and other directories of `filesystem` and `hicolor-icon-theme`)
#
# A query that prints nothing fails: a check of nothing is not a pass.
# Exit 0 = ok, 1 = a fault (each named on stderr), 2 = usage.
#
set -euo pipefail

[ "$#" -eq 1 ] || { echo "usage: $0 <package.rpm|package.deb>" >&2; exit 2; }
pkg=$1
case "$pkg" in
    *.rpm|*.deb) ;;
    *) echo "usage: $0 <package.rpm|package.deb> (got: $pkg)" >&2; exit 2 ;;
esac
[ -f "$pkg" ] || { echo "error: no such file: $pkg" >&2; exit 2; }

assets=$(cd "$(dirname "$0")" && pwd)/assets
meta=$assets/io.github.zxjogv.jnext.metainfo.xml
desc_file=$assets/description.txt

# <tag> of the metainfo, first occurrence, on one line
xml1() { sed -n "s|^[[:space:]]*<$1>\(.*\)</$1>[[:space:]]*\$|\1|p" "$meta" | head -1; }

want_summary=$(xml1 summary)
want_license=$(xml1 project_license)
want_desc=$(cat "$desc_file")
[ -n "$want_summary" ] && [ -n "$want_license" ] && [ -n "$want_desc" ] \
    || { echo "error: cannot read the expected values from $assets" >&2; exit 2; }

bad=0
fail() { echo "BAD PACKAGE METADATA: $pkg: $1" >&2; bad=1; }

# query <what> <command...>: the command's output, or a fault when it fails or is empty
out=
query() {
    local what=$1; shift
    out=$("$@") || { fail "$what: query failed"; out=; return 1; }
    [ -n "$out" ] || { fail "$what: query printed nothing"; return 1; }
}

if [[ $pkg == *.rpm ]]; then
    if query summary rpm -qp --qf '%{SUMMARY}' "$pkg"; then
        [ "$out" = "$want_summary" ] || fail "summary is '$out', want '$want_summary'"
    fi
    if query description rpm -qp --qf '%{DESCRIPTION}' "$pkg"; then
        [ "$out" = "$want_desc" ] || fail "description is not packaging/assets/description.txt (got: ${out:0:80}...)"
    fi
    if query licence rpm -qp --qf '%{LICENSE}' "$pkg"; then
        [ "$out" = "$want_license" ] || fail "licence is '$out', want '$want_license' (the metainfo's project_license)"
    fi
    if query requires rpm -qp --requires "$pkg"; then
        grep -qx 'hicolor-icon-theme' <<<"$out" || fail "does not require hicolor-icon-theme"
    fi
    if query files rpm -qp --qf '[%{FILEMODES:perms} %{FILENAMES}\n]' "$pkg"; then
        while read -r mode path; do
            [[ $mode == d* ]] || continue
            case "$path" in
                /usr/share/doc/jnext|/usr/share/doc/jnext/*|/usr/share/jnext|/usr/share/jnext/*) ;;
                *) fail "owns the directory $path, which belongs to another package" ;;
            esac
        done <<<"$out"
    fi
else
    if query description dpkg-deb -f "$pkg" Description; then
        first=${out%%$'\n'*}
        [ "$first" = "$want_summary" ] || fail "summary is '$first', want '$want_summary'"
        long=
        if [[ $out == *$'\n'* ]]; then
            long=$(sed -e '1d' -e 's/^ \.$//' -e 's/^ //' <<<"$out")
        fi
        [ "$long" = "$want_desc" ] || fail "long description is not packaging/assets/description.txt (got: ${long:0:80}...)"
    fi
fi

[ "$bad" -eq 0 ] || { echo "verify-linux-metadata: FAILED" >&2; exit 1; }
echo "verify-linux-metadata: ok: $pkg"
