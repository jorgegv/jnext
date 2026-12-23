#!/usr/bin/env bash
#
# bundle-dlls.sh <jnext.exe> <dest-dir>
#
# Copy every runtime DLL and Qt plugin that the MinGW-cross-built jnext.exe
# needs to run on a stock Windows machine, next to the executable in <dest-dir>.
# Without this, jnext.exe on a clean Windows box fails to start (missing
# Qt6Core.dll, and — even with the DLLs present — "no Qt platform plugin could
# be initialized" when platforms/qwindows.dll is absent).
#
# What it copies:
#   - the transitive closure of non-system DLL imports of jnext.exe and of the
#     shipped Qt plugins, resolved from the Fedora MinGW sysroot bin directory
#     (flat, next to the exe)
#   - libspdlog.dll — jnext's own shared build; it lives in the build tree, not
#     in the sysroot, so it is found relative to the exe
#   - Qt plugins, in the subdirectories where Qt looks for them:
#       platforms/qwindows.dll            (mandatory — no GUI without it)
#       styles/qmodernwindowsstyle.dll    (native Windows look)
#       imageformats/{qgif,qico,qjpeg}.dll
#   - qt.conf, so Qt resolves the plugin subdirs from the exe directory
#
# DLLs that Windows itself provides are never bundled (see SYS_DLL_RE).
#
# Env overrides: MINGW_SYSROOT, MINGW_OBJDUMP.
#
set -euo pipefail

if [ "$#" -ne 2 ]; then
    echo "usage: $0 <jnext.exe> <dest-dir>" >&2
    exit 2
fi

EXE=$1
DEST=$2

[ -f "$EXE" ]     || { echo "error: exe not found: $EXE" >&2; exit 1; }

# --- architecture detection (GH #108 Phase C) --------------------------------
# One script serves both the x86_64 and the i686 (win32) packages: the default
# sysroot and objdump derive from the exe's own PE COFF Machine field, read
# straight out of the file (e_lfanew dword at 0x3c -> "PE\0\0" -> Machine word;
# 014c = i386, 8664 = x86-64). No toolchain needed for the detection itself,
# which avoids a chicken-and-egg on hosts with only one cross stack installed.
# MINGW_SYSROOT / MINGW_OBJDUMP env overrides still win.
pe_off=$(od -An -tu4 -j 0x3c -N 4 "$EXE" | tr -d ' ')
machine=$(od -An -tx2 -j "$((pe_off + 4))" -N 2 "$EXE" | tr -d ' ')
case "$machine" in
    014c) ARCH=i686 ;;
    8664) ARCH=x86_64 ;;
    *) echo "error: unrecognised PE Machine field '$machine' in $EXE" >&2; exit 1 ;;
esac

SYSROOT=${MINGW_SYSROOT:-/usr/$ARCH-w64-mingw32/sys-root/mingw}
OBJDUMP=${MINGW_OBJDUMP:-$ARCH-w64-mingw32-objdump}
BIN="$SYSROOT/bin"
QT_PLUGINS="$SYSROOT/lib/qt6/plugins"
[ -d "$BIN" ]     || { echo "error: MinGW sysroot bin not found: $BIN" >&2; exit 1; }
command -v "$OBJDUMP" >/dev/null 2>&1 || { echo "error: $OBJDUMP not found" >&2; exit 1; }

# DLLs supplied by Windows itself — resolving/bundling these is wrong.
SYS_DLL_RE='^(kernel32|user32|gdi32|shell32|shcore|advapi32|ole32|oleaut32|msvcrt|ws2_32|comdlg32|comctl32|winmm|imm32|setupapi|version|winspool|shlwapi|crypt32|dwmapi|mscms|uxtheme|rpcrt4|iphlpapi|netapi32|userenv|wtsapi32|dnsapi|secur32|bcrypt|ncrypt|winhttp|authz|d3d9|d3d11|d3d12|dxgi|dwrite|opengl32|glu32|mpr|normaliz|wldap32|ntdll|api-ms-win.*)\.dll$'

# Qt major is detected from the exe's imports further down (qt6core.dll vs
# qt5core.dll — the Qt5 leg is GH #108 Phase A); plugin root and the native
# style plugin name differ per major. qwindows is the only mandatory plugin;
# the rest are graceful (warn, don't fail, if absent).
QT_PLUGIN_LIST_COMMON="platforms/qwindows.dll imageformats/qgif.dll imageformats/qico.dll imageformats/qjpeg.dll"
QT6_STYLE_PLUGIN="styles/qmodernwindowsstyle.dll"
QT5_STYLE_PLUGIN="styles/qwindowsvistastyle.dll"

mkdir -p "$DEST"

# --- direct DLL imports of a PE file (lowercased basenames) -----------------
imports() { "$OBJDUMP" -p "$1" 2>/dev/null | awk '/DLL Name:/{print tolower($3)}'; }

# --- transitive closure resolver --------------------------------------------
# QUEUE is a bash array of DLL basenames to resolve; SEEN tracks processed ones.
# resolve_queue() copies each resolvable non-system DLL flat into $DEST and
# enqueues its own imports, until the queue drains.
declare -A SEEN
QUEUE=()
BUNDLED=()      # sysroot files copied into the bundle (their licences are shipped)
UNRESOLVED=0   # set if any non-system, non-sysroot DLL import is left unsatisfied

resolve_queue() {
    while [ "${#QUEUE[@]}" -gt 0 ]; do
        local d="${QUEUE[0]}"
        QUEUE=("${QUEUE[@]:1}")
        [ -z "$d" ] && continue
        [ -n "${SEEN[$d]:-}" ] && continue
        SEEN[$d]=1
        [[ "$d" =~ $SYS_DLL_RE ]] && continue
        local f
        f=$(find "$BIN" -maxdepth 1 -iname "$d" | head -n1)
        if [ -z "$f" ]; then
            # A required (non-delay) import that is neither a Windows system DLL
            # (SYS_DLL_RE) nor present in the sysroot would leave the bundle
            # unable to start — the exact failure this script exists to prevent.
            # Fail loud rather than ship a silently-broken zip. If a legitimately
            # new Windows system DLL surfaces here, add it to SYS_DLL_RE.
            echo "error: unresolved DLL (not in sysroot, not a known system DLL): $d" >&2
            UNRESOLVED=1
            continue
        fi
        cp -f "$f" "$DEST/"
        BUNDLED+=("$f")
        local sub
        for sub in $(imports "$f"); do QUEUE+=("$sub"); done
    done
}

# --- jnext's own shared spdlog build (lives in the build tree) --------------
# Copied and marked SEEN before resolving the exe's imports: the exe imports
# libspdlog.dll, which is NOT in the sysroot (it is a jnext build output), so
# resolving it via the sysroot would spuriously warn.
# Take the build output itself, third_party/spdlog/ under the exe's build
# tree. Other copies live in the tree too — one beside the exe from an earlier
# in-place bundle, one per earlier package under dist/ — and picking among them
# by find's order made `cp` copy the file onto itself on CI's filesystem
# (GH #298), or could bundle a stale copy.
build_root=$(dirname "$EXE")
spdlog=$(find "$build_root/third_party/spdlog" -maxdepth 1 -iname 'libspdlog*.dll' 2>/dev/null | sort | head -n1)
if [ -n "$spdlog" ]; then
    [ "$spdlog" -ef "$DEST/$(basename "$spdlog")" ] || cp -f "$spdlog" "$DEST/"
    SEEN["$(basename "$spdlog" | tr '[:upper:]' '[:lower:]')"]=1
    for sub in $(imports "$spdlog"); do QUEUE+=("$sub"); done
else
    echo "warning: libspdlog.dll not found under $build_root — jnext.exe imports it" >&2
fi

# seed with the exe's own imports, then resolve
for d in $(imports "$EXE"); do QUEUE+=("$d"); done
resolve_queue

# --- Qt plugins (+ their own DLL closure) -----------------------------------
# Only for a Qt-linked exe: the SDL-only build (ENABLE_QT_UI=OFF, GH #108)
# imports no qtNcore.dll and needs neither plugins nor qt.conf. The import
# tells us the Qt major, which picks the plugin root + style plugin name.
QT_EXE=0
QT_PLUGIN_LIST=""
QT_PLUGINS=""
if imports "$EXE" | grep -q '^qt6core\.dll$'; then
    QT_EXE=1
    QT_PLUGINS="$SYSROOT/lib/qt6/plugins"
    QT_PLUGIN_LIST="$QT_PLUGIN_LIST_COMMON $QT6_STYLE_PLUGIN"
elif imports "$EXE" | grep -q '^qt5core\.dll$'; then
    QT_EXE=1
    QT_PLUGINS="$SYSROOT/lib/qt5/plugins"
    QT_PLUGIN_LIST="$QT_PLUGIN_LIST_COMMON $QT5_STYLE_PLUGIN"
fi

# BUNDLE_EXTRA_QT_PLUGINS: extra plugin paths, for a NON-shipped bundle only —
# tools/pgo-build.sh adds platforms/qoffscreen.dll so the instrumented exe can
# run its GUI training under wine with no display (GH #297, #299). Never set
# by a package-* target.
QT_PLUGIN_LIST="$QT_PLUGIN_LIST ${BUNDLE_EXTRA_QT_PLUGINS:-}"

[ "$QT_EXE" -eq 1 ] && for rel in $QT_PLUGIN_LIST; do
    src="$QT_PLUGINS/$rel"
    if [ ! -f "$src" ]; then
        if [ "$rel" = "platforms/qwindows.dll" ]; then
            echo "error: mandatory Qt platform plugin missing: $src" >&2
            exit 1
        fi
        echo "warning: optional Qt plugin missing: $rel" >&2
        continue
    fi
    mkdir -p "$DEST/$(dirname "$rel")"
    cp -f "$src" "$DEST/$rel"
    BUNDLED+=("$src")
    # a plugin may drag in extra libs (e.g. qjpeg -> libjpeg); resolve them too
    for sub in $(imports "$src"); do QUEUE+=("$sub"); done
done
resolve_queue

# NOTE (GH #57): a runtime-loaded-dependency step used to live here. Fedora's
# mingw64-sdl2-compat ships an SDL2.dll that is a shim implementing the SDL2
# API on top of SDL3 — it LoadLibrary("SDL3.dll")s at runtime, so SDL3.dll was
# NOT in SDL2.dll's PE import table and the import closure above could not see
# it; without an explicit rule the exe died with "Failed loading SDL3 library".
# jnext links SDL3 DIRECTLY now, so SDL3.dll is a real import entry that
# `imports`/resolve_queue pick up like any other DLL. The step was deleted with
# the bug class rather than left as a no-op. If a LoadLibrary()'d dependency is
# ever introduced again it must be named explicitly here — no import walk will
# find it.

# --- ensure the exe itself is in the bundle ---------------------------------
if [ "$(cd "$(dirname "$EXE")" && pwd)/$(basename "$EXE")" != "$(cd "$DEST" && pwd)/$(basename "$EXE")" ]; then
    cp -f "$EXE" "$DEST/"
fi

# --- qt.conf: let Qt find the plugin subdirs from the exe directory ---------
[ "$QT_EXE" -eq 1 ] && printf '[Paths]\nPlugins=.\n' > "$DEST/qt.conf"

# Fail loud if any required non-system DLL could not be resolved — a partially
# bundled zip would fail to start on Windows just like the bare exe does.
if [ "$UNRESOLVED" -ne 0 ]; then
    echo "error: bundle is incomplete (unresolved DLLs above) — not shipping it" >&2
    exit 1
fi

# --- licences ----------------------------------------------------------------
# licenses/: jnext's third-party texts (packaging/licenses.list) and, per bundled
# sysroot DLL, the licence files of the Fedora package that owns it
# (licenses/bundled/<package>/). A package without licence files (Fedora's
# mingw bzip2, openssl, win-iconv and zlib) uses packaging/windows/license-fallbacks/
# <name>.txt; no fallback either = the bundle is refused. %doc files are never
# used: the CI containers install none.
ROOT=$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)
FALLBACKS=${LICENSE_FALLBACKS:-$ROOT/packaging/windows/license-fallbacks}
rm -rf "$DEST/licenses"
mkdir -p "$DEST/licenses/bundled"
while IFS='|' read -r name src; do
    case "$name" in ''|'#'*) continue ;; esac
    cp -f "$ROOT/$src" "$DEST/licenses/$name" || { echo "error: licence missing: $src" >&2; exit 1; }
done < "$ROOT/packaging/licenses.list"
command -v rpm >/dev/null 2>&1 || { echo "error: rpm not found (needed to find the DLLs' licences)" >&2; exit 1; }
for f in "${BUNDLED[@]}"; do
    pkg=$(rpm -qf --qf '%{NAME}\n' "$f" | head -n1)
    [ -n "$pkg" ] || { echo "error: no package owns $f" >&2; exit 1; }
    out="$DEST/licenses/bundled/$pkg"
    [ -d "$out" ] && continue
    mkdir -p "$out"
    rpm -qL "$pkg" | while read -r l; do if [ -f "$l" ]; then cp -f "$l" "$out/"; fi; done
    if [ -z "$(ls -A "$out")" ]; then
        fb="$FALLBACKS/${pkg#mingw??-}.txt"
        if [ -f "$fb" ]; then cp -f "$fb" "$out/"; fi
    fi
    [ -n "$(ls -A "$out")" ] || { echo "error: no licence file for package $pkg ($f)" >&2; exit 1; }
done

# Count DLLs only — $DEST may be the build dir itself (in-place bundling), whose
# total file count includes the whole CMake tree and would be meaningless here.
n=$(find "$DEST" -iname '*.dll' | wc -l)
if [ "$QT_EXE" -eq 1 ]; then
    echo "bundled $n DLLs (+ Qt plugins + qt.conf) into $DEST"
else
    echo "bundled $n DLLs (SDL-only exe: no Qt plugins/qt.conf) into $DEST"
fi
