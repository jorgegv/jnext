#!/usr/bin/env bash
#
# provision-sjasmplus.sh — provide the sjasmplus assembler the zxnDDMA functional
# rows (GH #630) use to build the card's example sources at run time.
#
# WHY. The card's zxnDDMA examples ship as sjasmplus SOURCE only, and their
# licence does not let this repository commit them or a binary built from them.
# The rows extract each .asm from the run's own card clone and assemble it here.
# sjasmplus is not packaged by Fedora, and a missing tool fails the run (a SKIP
# is a failure), so it is provisioned like z88dk-gdb: `make regression` and
# `make regression-rows` run this first (`make sjasmplus`), it is a no-op once
# cached, and it needs the network once.
#
# WHAT. sjasmplus v1.23.1's release SOURCE tarball (BSD-3-Clause), pinned by
# sha256 and verified BEFORE it is unpacked, built with make under a 4 GB
# address-space cap into the user cache. Never committed, never shipped.
#
# HOW THE PIN WAS VERIFIED (2026-12-18): the sha256 below was computed from two
# independent downloads of the GitHub release asset (1 280 128 bytes). The
# project publishes no checksum file next to the asset.
#
# USAGE
#   bash test/provision-sjasmplus.sh               resolve, else download+build
#   bash test/provision-sjasmplus.sh --print-path  resolve only: print the path
#                                                  and exit 0, or exit 1
#
# RESOLUTION ORDER (the one place it is written down; the rows call --print-path):
#   $SJASMPLUS, sjasmplus on PATH, $HOME/src/spectrum/sjasmplus/sjasmplus,
#   then the cache: ${XDG_CACHE_HOME:-$HOME/.cache}/jnext/tools/sjasmplus-1.23.1/sjasmplus
#
# Env: JNEXT_SJASMPLUS_SHA256 / JNEXT_SJASMPLUS_URL override the pin / source
#      (the harness uses the first to prove a wrong checksum is refused).
set -euo pipefail

# Children's output must not depend on the user's locale (CLAUDE.md).
export LC_ALL=C LANG=C

VERSION=1.23.1
URL="${JNEXT_SJASMPLUS_URL:-https://github.com/z00m128/sjasmplus/releases/download/v${VERSION}/sjasmplus-${VERSION}-src.tar.xz}"
SHA256="${JNEXT_SJASMPLUS_SHA256:-0203a01199b16660027fbe04b0a87dc5aff299401b5e3e49bff8468a3801cc54}"

CACHE_ROOT="${XDG_CACHE_HOME:-$HOME/.cache}/jnext/tools"
CACHED="$CACHE_ROOT/sjasmplus-$VERSION/sjasmplus"

# An explicit override that is not usable is an error, never a quiet fall-through
# to some other assembler: the user asked for THAT one.
if [[ -n "${SJASMPLUS:-}" && ! -x "$SJASMPLUS" ]]; then
    echo "sjasmplus: SJASMPLUS='$SJASMPLUS' is not an executable file" >&2
    exit 2
fi

resolve() {
    local c
    if [[ -n "${SJASMPLUS:-}" && -x "$SJASMPLUS" ]]; then echo "$SJASMPLUS"; return 0; fi
    if c=$(command -v sjasmplus 2>/dev/null) && [[ -x "$c" ]]; then echo "$c"; return 0; fi
    for c in "$HOME/src/spectrum/sjasmplus/sjasmplus" "$CACHED"; do
        if [[ -x "$c" ]]; then echo "$c"; return 0; fi
    done
    return 1
}

if [[ "${1:-}" == "--print-path" ]]; then
    resolve
    exit
fi

if found=$(resolve); then
    echo "sjasmplus: using $found"
    exit 0
fi

echo "sjasmplus: not found; building sjasmplus $VERSION into $CACHED"

missing=""
for tool in curl sha256sum tar xz make c++; do
    command -v "$tool" >/dev/null 2>&1 || missing+=" $tool"
done
if [[ -n "$missing" ]]; then
    echo "sjasmplus: required tool(s) missing:$missing" >&2
    exit 1
fi

mkdir -p "$CACHE_ROOT"
WORK=$(mktemp -d "$CACHE_ROOT/sjasmplus-build.XXXXXX")
cleanup() { rm -rf "$WORK"; }
trap cleanup EXIT

TARBALL="$WORK/sjasmplus-$VERSION-src.tar.xz"
curl -fsSL --retry 3 --max-time 300 -o "$TARBALL" "$URL"

# Verify BEFORE unpacking. A checksum checked after the fact is theatre.
actual=$(sha256sum "$TARBALL" | cut -d' ' -f1)
if [[ "$actual" != "$SHA256" ]]; then
    echo "sjasmplus: SHA-256 MISMATCH for $URL" >&2
    echo "  expected $SHA256" >&2
    echo "  got      $actual" >&2
    exit 1
fi
echo "sjasmplus: sha256 verified"

tar -xJf "$TARBALL" -C "$WORK"
rm -f "$TARBALL"
SRC="$WORK/sjasmplus-$VERSION"

# A compiler run is capped (CLAUDE.md: foreign tools under ulimit -v 4194304).
( ulimit -v 4194304; make -C "$SRC" -j"$(nproc)" >"$WORK/build.log" 2>&1 ) || {
    echo "sjasmplus: build failed:" >&2; tail -n 20 "$WORK/build.log" >&2; exit 1; }
built="$SRC/sjasmplus"
[[ -x "$built" ]] || { echo "sjasmplus: build produced no $built" >&2; exit 1; }

# Prove it runs before installing: --version names the program.
banner=$("$built" --version 2>&1 </dev/null || true)
if ! grep -qF "SjASMPlus Z80 Cross-Assembler v$VERSION" <<<"$banner"; then
    echo "sjasmplus: the built assembler does not run (no banner from --version)" >&2
    exit 1
fi

mkdir -p "$(dirname "$CACHED")"
# mktemp in the target directory (never a fixed name): two first-time runs at
# once must not trample each other's half-copied file, and mv is atomic there.
inst=$(mktemp "$(dirname "$CACHED")/sjasmplus.XXXXXX")
cp "$built" "$inst"
chmod 755 "$inst"
mv -f "$inst" "$CACHED"
echo "sjasmplus: installed $CACHED"
