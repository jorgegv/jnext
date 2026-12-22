#!/usr/bin/env bash
#
# Integration tests for the `make package-*` targets. Each package type must
# produce a correctly-named, non-empty artifact that contains the jnext binary.
#
# Two entry points, because the suite has two very different halves (GH #61):
#
#   bash packaging-test.sh --contracts-only   (`make package-contract-test`)
#       The packaging-layer contract suites — six on the packaging
#       scripts, one on the package-* recipes themselves (GH #148), one on
#       the artifact selection the package rows below use, one on the CI cache keys, one on the remote-run driver, one on the Flatpak
#       manifest. Hermetic:
#       pure bash on throwaway fake roots, no compiler, no toolchain, ~4 s.
#       This half holds the highest-value rows (verify-bundle is the GH #46
#       gate; sync-version is GH #60), so it is a prerequisite of `make
#       unit-test` and runs on every local test run, exactly like docs-check.
#
#   bash packaging-test.sh                    (`make package-test`)
#       The above PLUS a real build of every package (src/rpm/deb/win)
#       with content assertions. ~4 minutes and toolchain-dependent, so it runs
#       as its own parallel job in ci.yml rather than inside `make unit-test`.
#
# Tooling: every row needs its build tool, and a missing one is a SKIP — which
# FAILS the run (owner, 2026-10-06: a row that was not tested is not a pass).
# The same on a dev box and in CI; ci.yml's `package` job installs what the rows
# need. macOS (.dmg) is deliberately excluded everywhere: it needs a Mac / the
# CI macos runner (see packaging/README.md). The Flatpak BUILD is not a row
# here either: the `flatpak` CI job builds and permission-gates the bundle on
# every push (and `make package-flatpak` does locally); only its tool-free
# manifest contract (`flatpak-manifest`) is checked below.
#
# Exits non-zero if any tested package FAILs.
#
# NOTE: no `pipefail` — the assertions below use `cmd | grep -q`, and grep -q
# exits on the first match, which SIGPIPEs the producer (tar/dpkg-deb/unzip);
# under pipefail that spurious failure would fail the whole assertion.
set -u

cd "$(dirname "$0")/../.." || exit 2   # repo root

mode=all
case "${1:-}" in
    --contracts-only) mode=contracts ;;
    "")               ;;
    *) echo "usage: $0 [--contracts-only]" >&2; exit 2 ;;
esac

RED='\033[0;31m'; GREEN='\033[0;32m'; YELLOW='\033[0;33m'; BOLD='\033[1m'; RESET='\033[0m'
LOGDIR=$(mktemp -d)
trap 'rm -rf "$LOGDIR"' EXIT

pass=0; fail=0; skip=0
ok()  { printf "  ${GREEN}PASS${RESET} %-16s %s\n" "$1" "$2"; pass=$((pass+1)); }
# bad <name> <message> [logfile] — a failure PRINTS its evidence.
#
# Every row here used to end "(see $LOGDIR/x.log)", but $LOGDIR is a mktemp
# directory removed by the EXIT trap above — so on a CI runner the log is gone
# before anyone can read it, and the pointer is worse than useless because it
# reads like the evidence exists. That is how a CI-only failure (PyYAML absent
# in the fedora:44 container) stood red across two pushes: the summary said
# add-release failed and there was no way to learn why without reproducing the
# container by hand. Print the tail inline instead.
bad() {
    printf "  ${RED}FAIL${RESET} %-16s %s\n" "$1" "$2"; fail=$((fail+1))
    if [ -n "${3:-}" ] && [ -s "$3" ]; then
        printf "    ---- %s (last 40 lines) ----\n" "$(basename "$3")"
        # `awk 1` normalises a MISSING final newline (a tool whose last line has
        # none would otherwise glue the footer onto it) without adding a blank
        # line to the common newline-terminated case.
        tail -40 "$3" | sed -e 's/^/    | /' | awk 1
        printf "    ---- end ----\n"
    fi
}
skp() { printf "  ${YELLOW}SKIP${RESET} %-16s %s\n" "$1" "$2"; skip=$((skip+1)); }

summary() {
    printf "\n${BOLD}=== Results ===${RESET}\n"
    printf "  ${GREEN}Pass: %d${RESET}  ${RED}Fail: %d${RESET}  ${YELLOW}Skip: %d${RESET}\n" "$pass" "$fail" "$skip"
    [ "$skip" -eq 0 ] || printf "  ${YELLOW}%d row(s) SKIPPED, i.e. not tested — a SKIP is not a pass${RESET}\n" "$skip"
}

# contract <row> <script> <logname> <ok message> — run one contract sub-test.
# Its exit status is not enough: a sub-test that prints SKIP lines and exits 0
# (sync-version-test.sh once did, with rpmspec absent) would read as PASS here
# and hide the skipped rows. A SKIP line in its log makes the ROW a SKIP.
contract() {
    local row=$1 script=$2 log="$LOGDIR/$3.log" okmsg=$4
    if ! bash "$script" >"$log" 2>&1; then
        bad "$row" "contract test failed" "$log"
    elif sed -e 's/\x1b\[[0-9;]*m//g' "$log" | grep -qE '^[[:space:]]*SKIP'; then
        skp "$row" "the sub-test reported a SKIP (a row it did not run); see its SKIP lines below"
        sed -e 's/\x1b\[[0-9;]*m//g' "$log" | grep -E '^[[:space:]]*SKIP' | sed 's/^/    | /'
    else
        ok "$row" "$okmsg"
    fi
}

MINGW_QT6=/usr/x86_64-w64-mingw32/sys-root/mingw/lib/cmake/Qt6/Qt6Config.cmake
MINGW_QT5=/usr/x86_64-w64-mingw32/sys-root/mingw/lib/cmake/Qt5/Qt5Config.cmake
MINGW32_QT5=/usr/i686-w64-mingw32/sys-root/mingw/lib/cmake/Qt5/Qt5Config.cmake

if [ "$mode" = contracts ]; then
    printf "${BOLD}=== jnext packaging contract tests (no builds) ===${RESET}\n\n"
else
    printf "${BOLD}=== jnext packaging integration tests ===${RESET}\n\n"
fi

# --- sync-version.sh contract (fast; runs on a throwaway copy) ----------------
# The version-consistency script the bump-* targets rely on. Kept first so a
# broken sync surfaces before the slow package builds.
contract sync-version test/packaging/sync-version-test.sh syncver "idempotent, consistent, fails loud (see log for detail)"

# --- add-release.sh contract (releases.yaml allowlist helper) ----------------
contract add-release test/packaging/add-release-test.sh addrel "starts/append/idempotent/fail-loud (see log for detail)"

# --- verify-bundle.sh contract (macOS self-containment gate, GH #46) ---------
# Runs everywhere: the gate's decision logic is tested against stubbed
# otool/file, so the Linux dev host covers it even though the .dmg itself
# cannot be built here.
contract verify-bundle test/packaging/verify-bundle-test.sh verifybundle "rejects Homebrew/absolute deps, nested files, empty bundles"

# --- prune-broken-plugins.sh contract (deletes files — both directions pinned)
contract prune-plugins test/packaging/prune-plugins-test.sh pruneplugins "removes unloadable plugins, keeps working ones, refuses on libqcocoa"

# --- complete-closure.sh contract (adds files to the shipped bundle) ---------
contract complete-closure test/packaging/complete-closure-test.sh closure "copies missing libs transitively, no-ops when complete"


# --- package-* recipe guard (a failing bundle step must abort, GH #148) ------
# The only contract row that reads the Makefile rather than a packaging script.
# It belongs with them: the package-win* recipes are hand-written and ship the
# published Windows artifacts, which is the same reason (#61) this half gates
# the scripts. package-win ran bundle-dlls.sh `;`-terminated inside a one-shell
# recipe, so a failed bundle still zipped, printed "ZIP(s) produced:" and exited
# 0 with no executable in the artifact.
contract package-recipe test/packaging/package-recipe-guard-test.sh pkgrecipe "every bundle-dlls.sh invocation aborts its recipe on failure"

# --- licence texts in every package (hermetic: lists and recipes only) -------
contract licenses test/packaging/licenses-test.sh licenses "every package recipe ships the third-party licence texts"

# --- flatpak permission gate contract (GH #271) ------------------------------
# verify-permissions.sh is what stops the shipped Flatpak losing --share=network
# again. jnext downloads its SD-card image and runs the ESP-01 WiFi emulation
# over real sockets, and the manifest never granted the sandbox a network
# namespace, so BOTH were dead on Flatpak while a manifest grep would have said
# nothing was wrong. Hermetic: fabricated `metadata` files + a stubbed flatpak,
# no build, so it belongs in this half; the REAL bundle is checked by the
# `flatpak` CI job (and `make package-flatpak`).
contract flatpak-perms test/packaging/flatpak-permissions-test.sh fpkperm "accepts shared=network, refuses the shipped 1.0.1 shape + near-misses"

# --- flatpak manifest contract (tool-free) -----------------------------------
# The Flatpak BUILD is covered by the `flatpak` CI job and `make
# package-flatpak`; what needs no tool is the concrete bug that once broke it:
# a manifest shipped with a placeholder sha256 in a source entry.
fpk_manifest=$(ls -1 packaging/flatpak/*.yml 2>/dev/null | head -1)
if [ -z "$fpk_manifest" ]; then
    bad flatpak-manifest "no manifest under packaging/flatpak/"
elif grep -q "REPLACE_WITH_REAL" "$fpk_manifest"; then
    bad flatpak-manifest "manifest still contains a placeholder sha256 ($fpk_manifest)"
else
    ok flatpak-manifest "$(basename "$fpk_manifest") carries no placeholder sha256"
fi

# --- artifact selection contract (the package rows below) --------------------
# The package rows pick their artifact through artifact-select.sh; this proves
# a previous version's leftover can no longer pass for the new build.
contract artifact-select test/packaging/artifact-select-test.sh artsel "current-version artifact only; stale leftovers fail loudly"

# --- regression-package contract (GH #487) ----------------------------------
contract regression-package test/packaging/regression-package-test.sh regpkg "unknown package, no or stale artifact, manifest pin, regression-win on the PGO tree"

# --- verify-stripped.sh contract (GH #572) ----------------------------------
contract verify-stripped test/packaging/verify-stripped-test.sh vstrip "ELF/PE/Mach-O: symbols or debug sections fail; an empty tree fails"

# --- verify-linux-metadata.sh contract (GH #620) ---------------------------
contract linux-metadata test/packaging/linux-metadata-test.sh linuxmeta "rpm/deb description, SPDX licence, hicolor Requires, no shared directories owned"

# --- CI cache-key contract (GH #494) ----------------------------------------
contract ci-cache-key test/packaging/ci-cache-key-test.sh cikey "the zip cache key and path name the distribution zip and sha256 jnext pins, one key for all jobs; fedora cache jobs upgrade first"

# --- remote-run driver + ci-deps.sh contract (GH #546) ------------------------
contract remote-run test/packaging/remote-run-test.sh remoterun "driver exit codes, refusals, fallback, summary, work-dir confinement; ci.yml uses ci-deps.sh"

# --- CI gate script contract (GH #547) ----------------------------------------
contract ci-gate test/packaging/ci-gate-test.sh cigate "dispatch/wait/verdict: a skipped, failed, cancelled or missing job is never CLEAN; the right run on the right sha"

# --- CI cache save contract (GH #547) -----------------------------------------
contract ci-cache-save test/packaging/ci-cache-save-test.sh cisave "ci.yml and flatpak-build.yml restore every cache and save only from a push to main"

# --- SD distribution zip fetch contract (cache, mirror, specnext.com) ------------
contract sd-distro-fetch test/packaging/sd-distro-fetch-test.sh sdfetch "cache hit uses no network; mirror sha256-checked, credentials on stdin only; specnext fallback; derive uses the local zip; workflow wiring"

# --- autonomous-run slot.sh contract (GH #547 stage 4) ------------------------
contract slot test/packaging/slot-test.sh slot "slot admission, NSLOTS, load limit, PAUSED; overflow of heavy runs to the remote-run driver"

# --- build-matrix.sh contract (GH #641) ---------------------------------------
contract build-matrix test/packaging/build-matrix-test.sh bmatrix "each combo's build tree removed once its result is known; ld's ENOSPC line shown; exit status kept"

# ---- end of the hermetic contract half --------------------------------------
# Everything above needs nothing but bash; everything below builds real
# packages. `make package-contract-test` (a prerequisite of `make unit-test`)
# stops here.
if [ "$mode" = contracts ]; then
    summary
    [ "$fail" -eq 0 ] && [ "$skip" -eq 0 ]
    exit
fi

# Every package row clears its earlier artifacts before building, then takes
# the ONE artifact named for version.yaml's version (artifact-select.sh). A
# row used to take `ls | head -1`, and a previous version's leftover sorted
# first and passed for the new build. A pick failure is appended to the row's
# log, so the bad() dump ends with the reason.
# shellcheck source=test/packaging/artifact-select.sh
. test/packaging/artifact-select.sh
# stripped <artifact> <log>: every binary in the package is stripped (GH #572).
# Unpacked under build/, not /tmp: a Windows zip is ~100 MB unpacked.
stripped() { TMPDIR="$PWD/build" bash packaging/verify-stripped.sh "$1" >>"$2" 2>&1; }
# metadata <artifact> <log>: description, licence, Requires, owned directories (GH #620).
metadata() { bash packaging/verify-linux-metadata.sh "$1" >>"$2" 2>&1; }
VER=$(artifact_version .) || { bad version "cannot read version.yaml"; summary; exit 1; }

# --- package-src (source tarball + release zip) ------------------------------
clear_artifacts build/dist '*.tar.gz'
clear_artifacts build/dist 'jnext-*-src.zip'
if make package-src >"$LOGDIR/src.log" 2>&1; then
    tb=$(pick_artifact build/dist '*.tar.gz' "v$VER.tar.gz" 2>>"$LOGDIR/src.log")
    if [ -n "$tb" ] && [ -s "$tb" ] && tar tzf "$tb" 2>/dev/null | grep -q "/CMakeLists.txt$" \
       && ! tar tzf "$tb" 2>/dev/null | grep -q "/data/48rom.map$"; then
        bad package-src "tarball has no data/48rom.map (the 48K ROM symbol map)" "$LOGDIR/src.log"
    elif [ -n "$tb" ] && [ -s "$tb" ] && tar tzf "$tb" 2>/dev/null | grep -q "/CMakeLists.txt$"; then
        ok package-src "$(basename "$tb") (+ data/48rom.map)"
    else
        bad package-src "no tarball, empty, or missing CMakeLists.txt" "$LOGDIR/src.log"
    fi
    # The release source zip: jnext-<ver>-src.zip must exist, be a valid zip,
    # contain the top-level CMakeLists.txt AND the vendored submodule content
    # (third_party/spdlog/CMakeLists.txt) a naive `git archive` would drop.
    z=$(pick_artifact build/dist 'jnext-*-src.zip' "jnext-$VER-src.zip" 2>>"$LOGDIR/src.log")
    if [ -n "$z" ] && [ -s "$z" ]; then
        zl=$(unzip -l "$z" 2>/dev/null)
        if printf '%s' "$zl" | grep -q "/CMakeLists.txt$" \
           && ! printf '%s' "$zl" | grep -q "/data/48rom.map$"; then
            bad package-src-zip "zip has no data/48rom.map (the 48K ROM symbol map)" "$LOGDIR/src.log"
        elif printf '%s' "$zl" | grep -q "/CMakeLists.txt$" \
           && printf '%s' "$zl" | grep -q "third_party/spdlog/CMakeLists.txt$"; then
            ok package-src-zip "$(basename "$z") (+ data/48rom.map)"
        else
            bad package-src-zip "zip missing CMakeLists.txt or vendored submodule content" "$LOGDIR/src.log"
        fi
    else
        bad package-src-zip "no jnext-<ver>-src.zip produced" "$LOGDIR/src.log"
    fi
else
    bad package-src "make package-src failed" "$LOGDIR/src.log"
fi

# --- package-rpm -------------------------------------------------------------
if command -v rpmbuild >/dev/null 2>&1; then
    clear_artifacts build/rpm-release 'jnext-*.x86_64.rpm'
    if make package-rpm >"$LOGDIR/rpm.log" 2>&1; then
        r=$(want=$(rpm_artifact_name "$VER") && pick_artifact build/rpm-release 'jnext-*.x86_64.rpm' "$want" 2>>"$LOGDIR/rpm.log")
        if [ -n "$r" ] && ! stripped "$r" "$LOGDIR/rpm.log"; then
            bad package-rpm "the rpm's binary is not stripped (GH #572)" "$LOGDIR/rpm.log"
        elif [ -n "$r" ] && ! metadata "$r" "$LOGDIR/rpm.log"; then
            bad package-rpm "the rpm's description, licence, Requires or owned directories are wrong (GH #620)" "$LOGDIR/rpm.log"
        elif [ -n "$r" ] && rpm -qlp "$r" 2>/dev/null | grep -q "bin/jnext$" \
           && ! rpm -qlp "$r" 2>/dev/null | grep -q "^/usr/share/jnext/48rom.map$"; then
            bad package-rpm "rpm has no /usr/share/jnext/48rom.map (the 48K ROM symbol map)" "$LOGDIR/rpm.log"
        elif [ -n "$r" ] && rpm -qlp "$r" 2>/dev/null | grep -q "bin/jnext$"; then
            ok package-rpm "$(basename "$r") (+ 48rom.map)"
        else
            bad package-rpm "no current-version .rpm, or missing bin/jnext" "$LOGDIR/rpm.log"
        fi
    else
        bad package-rpm "make package-rpm failed" "$LOGDIR/rpm.log"
    fi
else
    skp package-rpm "rpmbuild not installed"
fi

# --- package-deb -------------------------------------------------------------
if command -v dpkg-deb >/dev/null 2>&1; then
    clear_artifacts build/deb-release 'jnext_*_amd64.deb'
    if make package-deb >"$LOGDIR/deb.log" 2>&1; then
        d=$(pick_artifact build/deb-release 'jnext_*_amd64.deb' "jnext_${VER}_amd64.deb" 2>>"$LOGDIR/deb.log")
        if [ -n "$d" ] && ! stripped "$d" "$LOGDIR/deb.log"; then
            bad package-deb "the deb's binary is not stripped (GH #572)" "$LOGDIR/deb.log"
        elif [ -n "$d" ] && ! metadata "$d" "$LOGDIR/deb.log"; then
            bad package-deb "the deb's description is wrong (GH #620)" "$LOGDIR/deb.log"
        elif [ -n "$d" ] && dpkg-deb -c "$d" 2>/dev/null | grep -q "bin/jnext$" \
           && ! dpkg-deb -c "$d" 2>/dev/null | grep -q "\./usr/share/jnext/48rom.map$"; then
            bad package-deb "deb has no /usr/share/jnext/48rom.map (the 48K ROM symbol map)" "$LOGDIR/deb.log"
        elif [ -n "$d" ] && dpkg-deb -c "$d" 2>/dev/null | grep -q "bin/jnext$"; then
            ok package-deb "$(basename "$d") (+ 48rom.map)"
        else
            bad package-deb "no current-version .deb, or missing bin/jnext" "$LOGDIR/deb.log"
        fi
    else
        bad package-deb "make package-deb failed" "$LOGDIR/deb.log"
    fi
else
    skp package-deb "dpkg-deb not installed"
fi

# --- package-win (MinGW cross-build ZIP) -------------------------------------
# GH #297: the three published Windows zips (package-win, -win-qt5,
# -win32-qt5) are PGO builds whose instrumented exe is trained under wine, so
# each row needs wine as well as its MinGW toolchain. Without wine it SKIPs
# saying so — and, like a missing toolchain, FAILs in CI, which installs it.
HAVE_WINE=0
command -v wine >/dev/null 2>&1 && HAVE_WINE=1
NO_WINE="wine not installed (the zip's jnext.exe is a PGO build trained under wine; WIN_PGO=0 builds it without)"
TC=0
command -v mingw64-cmake >/dev/null 2>&1 && command -v x86_64-w64-mingw32-gcc >/dev/null 2>&1 && [ -f "$MINGW_QT6" ] && TC=1
if [ "$TC" = 1 ] && [ "$HAVE_WINE" = 1 ]; then
    clear_artifacts build/win-release '*.zip'
    if make package-win >"$LOGDIR/win.log" 2>&1; then
        z=$(pick_artifact build/win-release '*.zip' "jnext-$VER-windows-x64.zip" 2>>"$LOGDIR/win.log")
        # The ZIP must contain the exe AND its bundled runtime — the Qt6 core DLL,
        # the platforms/qwindows.dll plugin (no GUI without it), and SDL3.dll,
        # which jnext links directly (GH #57). SDL2.dll must be ABSENT: its
        # presence would mean the build resolved to mingw-sdl2-compat again,
        # which is the shim this migration removed and which drags in a
        # LoadLibrary()'d SDL3 that no import walk can see.
        if [ -n "$z" ]; then
            list=$(unzip -l "$z" 2>/dev/null)
            # GH #108 Phase B: the Windows provisioner is WinHTTP+BCrypt, so
            # NO curl DLL (nor any of its transitive-only deps) may appear in
            # the Qt6 bundle. libcrypto is allowed here only: Qt 6.12's
            # Qt6Core imports it (GH #637) and this zip's floor is Windows 10.
            # The SDL and Qt5 bundles still ban it (Win7 floor, PathCch).
            if ! stripped "$z" "$LOGDIR/win.log"; then
                bad package-win "a binary in the zip is not stripped (GH #572)" "$LOGDIR/win.log"
            elif printf '%s' "$list" | grep -qiE "libcurl|libssl|libssh|libidn2|libpsl|libunistring"; then
                bad package-win "curl/libssl chain DLLs leaked back into the zip (GH #108 Phase B regression)" "$LOGDIR/win.log"
            elif ! printf '%s' "$list" | grep -qE '[[:space:]]jnext-[^/]+/48rom\.map$'; then
                bad package-win "zip has no 48rom.map at its root (the 48K ROM symbol map)" "$LOGDIR/win.log"
            elif printf '%s' "$list" | grep -q "jnext.exe" \
               && printf '%s' "$list" | grep -q "jnext.com" \
               && printf '%s' "$list" | grep -q "Qt6Core.dll" \
               && printf '%s' "$list" | grep -q "Qt6Svg.dll" \
               && printf '%s' "$list" | grep -q "platforms/qwindows.dll" \
               && printf '%s' "$list" | grep -qi "SDL3.dll" \
               && ! printf '%s' "$list" | grep -qi "SDL2.dll"; then
                ok package-win "$(basename "$z") (jnext.exe + jnext.com + Qt6 Core/Svg + SDL3 DLLs + qwindows plugin + 48rom.map, no SDL2 shim, no curl/libssl chain, libcrypto allowed: Qt 6.12)"
            else
                bad package-win ".zip missing bundled DLLs/qwindows plugin/SDL3.dll, or the SDL2 shim leaked back in" "$LOGDIR/win.log"
            fi
        else
            bad package-win "no current-version .zip produced" "$LOGDIR/win.log"
        fi
    else
        bad package-win "make package-win failed" "$LOGDIR/win.log"
    fi
else
    if [ "$TC" = 1 ]; then skp package-win "$NO_WINE"
    else skp package-win "MinGW Qt6 cross toolchain not installed"; fi
fi

# --- package-win subsystem (GUI, not console) --------------------------------
# jnext.exe must be linked as a GUI-subsystem binary (PE Subsystem field = 2,
# IMAGE_SUBSYSTEM_WINDOWS_GUI) so a double-click launch opens no console window.
# A revert of -Wl,--subsystem,windows would silently drop back to console (3,
# which objdump prints as "Windows CUI"); this row makes that regression a FAIL.
# Discriminative: it requires "Windows GUI" and explicitly rejects the console
# "CUI" string.
WIN_EXE=build/win-release/jnext.exe
if command -v x86_64-w64-mingw32-objdump >/dev/null 2>&1 && [ -f "$WIN_EXE" ]; then
    subsys=$(x86_64-w64-mingw32-objdump -p "$WIN_EXE" 2>/dev/null | grep -i "^Subsystem")
    if printf '%s' "$subsys" | grep -qi "Windows GUI" \
       && ! printf '%s' "$subsys" | grep -qi "CUI"; then
        ok package-win-subsys "GUI subsystem ($(printf '%s' "$subsys" | tr -s ' '))"
    else
        bad package-win-subsys "not GUI subsystem — got: ${subsys:-<none>}"
    fi
else
    skp package-win-subsys "objdump or jnext.exe absent (package-win not built here)"
fi

# --- package-win UTF-8 manifest (GH #62) -------------------------------------
# jnext.exe must embed the activeCodePage=UTF-8 application manifest
# (packaging/assets/jnext.manifest, pulled in by jnext.rc as resource 1 of type
# RT_MANIFEST). Without it Windows' narrow CRT decodes jnext's UTF-8
# std::string paths as the ANSI code page, so any non-ASCII path (accented
# home directory) fails to open — that IS GH #62. The manifest XML is embedded
# verbatim (ASCII bytes) in the .rsrc section, so a binary grep for its
# distinctive element name is a zero-dependency presence check. A deleted
# manifest file or a dropped rc line must FAIL here, not resurface as #62.
if [ -f "$WIN_EXE" ]; then
    n=$(grep -a -c "activeCodePage" "$WIN_EXE" 2>/dev/null || true)
    if [ "${n:-0}" -ge 1 ]; then
        ok package-win-manifest "embeds activeCodePage=UTF-8 manifest ($n match)"
    else
        bad package-win-manifest "jnext.exe does NOT embed the activeCodePage manifest (GH #62 would regress)"
    fi
else
    skp package-win-manifest "jnext.exe absent (package-win not built here)"
fi

# --- package-win console output (GH #212) ------------------------------------
# `jnext.exe --help` run from a Windows console must behave like a command:
# print the help AND hand the prompt back. Two shipped regressions define the
# two assertions:
#
#   text     jnext.exe is GUI-subsystem (the row above pins that), so a console
#            launch hands it no stdio; win_attach_parent_console()'s reopen was
#            once suppressed by a guard that read the WIN32 standard handles
#            AFTER AttachConsole had repointed them, and every CLI invocation
#            printed nothing (the original #212).
#   prompt   cmd.exe does not WAIT for a GUI-subsystem child: it prompts again
#            immediately, the help lands AFTER that prompt, and with no fresh
#            prompt following it the session looks stuck until a keypress (the
#            #212 reopen — "it doesn't exit"). jnext now posts an Enter to the
#            console input at quick-CLI exit so cmd redraws its prompt; the
#            capture must show a prompt AFTER the help text. The first fix
#            shipped green because the old row asserted only `text`.
#
# Nothing cheaper can see either. Both need a REAL Win32 console: piping
# `wine jnext.exe --help` from a Unix shell passes the shell's own fds straight
# through, AttachConsole is never even reached, and a broken binary prints the
# help perfectly. So the check drives `wine cmd` on a pty (win-console-check.py,
# python3 stdlib only) and asserts on what the console received.
#
# What wine does and does not prove: wine's cmd/conhost reproduce the
# documented prompt-vs-GUI-child behaviour and the reporter's real-Windows
# transcript matches them, but wine's msvcrt is a reimplementation — final
# confirmation of a fix in shipped form needs a real-Windows retest (the
# "Windows Build (manual)" workflow exists for exactly that).
#
# These rows were written for the maintainer's local `make package-test`, when
# ci.yml's fedora:44 package job had no wine. Since GH #297 it installs wine
# (the Windows zips' PGO training runs under it), so in CI they run too whenever
# python3 is present.
#
# Discriminative both ways: against a binary without the reopen fix the `text`
# assertion passes and the `prompt` assertion fails; against the pre-#212
# binary both fail.
WIN_QT5_EXE=build/win-qt5-release/jnext.exe
# One shared prefix for every console row: created under build/ (so `make
# clean` removes it) and paid for once — the second and third sessions reuse
# the booted prefix instead of each running their own wineboot.
WIN_CONSOLE_PREFIX=$PWD/build/.wineprefix-win-console
win_console_driver=$PWD/test/packaging/win-console-check.py

# win_console_capture <exe-path> <logfile> [args...] — drive `<exe> args` in a
# wine cmd console; ANSI/CR-stripped capture lands in <logfile>. Returns the
# driver's status (0 = the command ran; nonzero = could not drive the console).
win_console_capture() {
    wcc_exe=$1; wcc_log=$2; shift 2
    wcc_dir=$(cd "$(dirname "$wcc_exe")" && pwd)
    # The outer timeout is deliberately far above the driver's own budget — it
    # is a hang stop, not a deadline, and a cold prefix pays for a wineboot
    # before anything else runs. --kill-after is what makes it a real stop:
    # SIGTERM alone bounds nothing a program chooses to ignore. No --foreground
    # here, unlike the jnext rows: without it timeout gives the driver its own
    # process group and the signals reach the wine tree underneath it.
    (cd "$wcc_dir" \
        && WINEPREFIX="$WIN_CONSOLE_PREFIX" WINEDEBUG=-all \
           timeout --kill-after=5s 600s python3 "$win_console_driver" \
           "$(basename "$wcc_exe")" "$@") >"$wcc_log.raw" 2>&1
    wcc_st=$?
    sed -e 's/\x1b\[[0-9;?]*[a-zA-Z]//g' "$wcc_log.raw" | tr -d '\r' >"$wcc_log"
    return $wcc_st
}

# win_console_help_row <row-name> <exe-path> — the two `--help` assertions.
win_console_help_row() {
    wch_row=$1; wch_exe=$2
    wch_log=$LOGDIR/$wch_row.log
    if ! win_console_capture "$wch_exe" "$wch_log" --help; then
        bad "$wch_row" "could not drive wine cmd on a pty" "$wch_log"
        return
    fi
    if ! grep -q "Print this help and exit" "$wch_log"; then
        bad "$wch_row" "--help printed NOTHING to a real Windows console (GH #212 regressed)" "$wch_log"
        return
    fi
    # "Print version and exit" is the final line of the help text by
    # construction; a prompt AFTER it is the completion signal. In the broken
    # case the driver's blind `exit` echoes with no prompt prefix, so the
    # marker cannot appear past the help at all.
    wch_last=$(grep -n "Print version and exit" "$wch_log" | tail -1 | cut -d: -f1)
    if [ -n "$wch_last" ] && tail -n +$((wch_last + 1)) "$wch_log" | grep -q "JNEXTRDY>"; then
        ok "$wch_row" "--help reaches the console AND the prompt returns (GH #212)"
    else
        bad "$wch_row" "--help printed but the prompt never returned — session looks stuck (GH #212 reopen regressed)" "$wch_log"
    fi
}

if command -v wine >/dev/null 2>&1 && command -v python3 >/dev/null 2>&1; then
    if [ -f "$WIN_EXE" ]; then
        win_console_help_row package-win-console "$WIN_EXE"
    else
        skp package-win-console "jnext.exe not built here (package-win)"
    fi
    # The same rows against the Qt5 -legacy exe run after package-win-qt5
    # below, which is what builds it.
    # Redirection through the same real console: `--version >file` must land
    # the version in the FILE (stdout stays on the shell's redirect handle —
    # the fc36a59b handle restoration — and --help/--version go to stdout,
    # GH #216). Identical CRT-level code in both legs, so one leg suffices.
    if [ -f "$WIN_EXE" ]; then
        win_redir_dir=$(cd "$(dirname "$WIN_EXE")" && pwd)
        rm -f "$win_redir_dir/jnext-212-redir.txt"
        if win_console_capture "$WIN_EXE" "$LOGDIR/win-console-redir.log" \
               --version '>jnext-212-redir.txt' \
           && grep -q "^jnext [0-9]" "$win_redir_dir/jnext-212-redir.txt" 2>/dev/null; then
            ok package-win-redirect "--version >file lands in the file from a real console (GH #212/#216)"
        else
            bad package-win-redirect "console redirect did NOT reach the file (GH #212 handle restoration regressed)" "$LOGDIR/win-console-redir.log"
        fi
        rm -f "$win_redir_dir/jnext-212-redir.txt"
    else
        skp package-win-redirect "jnext.exe not built here (package-win)"
    fi

    # --- package-win-download-prefix (GH #271) -------------------------------
    # The ONLY runtime coverage the WinHTTP download backend
    # (src/core/sdcard_provisioner_net_win.cpp) has. It is a whole-file
    # #ifdef _WIN32 twin, so no unit suite on the Linux dev host can compile
    # it, and the defect it guards is one both twins had: the backend framed
    # its own error AND provision_sd_card framed it again, so #271's bug
    # report contains the doubled text verbatim —
    #
    #   error: SD-card image: download failed: download failed: Could not
    #   resolve hostname
    #
    # No server and no network: JNEXT_SDCARD_DISTRO_URL (the documented test
    # seam) points the real WinHTTP path at an unsupported URL scheme, which
    # WinHttpCrackUrl rejects before any socket. JNEXT_CONFIG_DIR puts the
    # would-be SD directory inside the throwaway wine prefix, so the run
    # cannot find an existing image and must take the download branch.
    #
    # Discriminative both ways, proven against the pre-fix jnext.exe: it
    # printed "download failed: download failed: bad URL: xyzzy://nowhere".
    if [ -f "$WIN_EXE" ]; then
        win_dl_log=$LOGDIR/win-download-prefix.log
        win_dl_dir=$(cd "$(dirname "$WIN_EXE")" && pwd)
        rm -rf "$WIN_CONSOLE_PREFIX/drive_c/jnext-271-cfg"
        (cd "$win_dl_dir" \
            && WINEPREFIX="$WIN_CONSOLE_PREFIX" WINEDEBUG=-all \
               JNEXT_CONFIG_DIR='C:\jnext-271-cfg' \
               JNEXT_SDCARD_DISTRO_URL='xyzzy://nowhere' \
               timeout --kill-after=5s 300s \
               wine jnext.exe --headless --sdcard-download-confirm \
                    --delayed-automatic-exit 1) >"$win_dl_log.raw" 2>&1
        tr -d '\r' <"$win_dl_log.raw" >"$win_dl_log"
        rm -rf "$WIN_CONSOLE_PREFIX/drive_c/jnext-271-cfg"
        if ! grep -q "download: via WinHTTP" "$win_dl_log"; then
            bad package-win-download-prefix "the run never reached the WinHTTP download path" "$win_dl_log"
        elif grep -q "download failed: download failed" "$win_dl_log"; then
            bad package-win-download-prefix "WinHTTP backend double-prefixes the error (GH #271 regressed)" "$win_dl_log"
        elif grep -q "error: SD-card image: download failed: " "$win_dl_log"; then
            ok package-win-download-prefix "WinHTTP download error says 'download failed' once (GH #271)"
        else
            bad package-win-download-prefix "no recognisable download error in the output" "$win_dl_log"
        fi
    else
        skp package-win-download-prefix "jnext.exe not built here (package-win)"
    fi
else
    skp package-win-console "wine or python3 absent"
    skp package-win-redirect "wine or python3 absent"
    skp package-win-download-prefix "wine or python3 absent"
fi

# --- package-win-launcher-* (GH #646) ----------------------------------------
# cmd.exe does not wait for a GUI-subsystem child, so `jnext` typed at a prompt
# gave the prompt back at once and jnext's output landed after it, with no
# prompt when it exited. The zips ship jnext.com, a console-subsystem launcher
# that cmd resolves before jnext.exe (PATHEXT lists .COM first), runs jnext.exe
# with the same command line and handles, waits for it and returns its exit
# status. The rows run the STAGED zip layout under the same real Win32 console
# (wine cmd on a pty) as the GH #212 rows; those keep covering a direct
# `jnext.exe`. What wine cannot show: real conhost on Windows 8.1, Windows 7
# console pseudo-handles, PowerShell, Windows Terminal.
#
# Every assertion is on the console capture: the marker prompt (JNEXTRDY>)
# counts, relative to the echoed command and to jnext's last log line.
WIN_LAUNCHER_NEX=$PWD/test/00regression/nex/copper_demo.nex
WIN_LAUNCHER_SCRATCH=$PWD/build/.win-launcher-scratch

# win_launcher_capture <stage-dir> <logfile> [args...] — `jnext args` typed at
# a prompt in <stage-dir> (so cmd resolves jnext.com), waiting caller.
win_launcher_capture() {
    wlc_dir=$1; wlc_log=$2; shift 2
    # UTF-8 locale: wine maps a non-ASCII directory name through the locale, and a
    # container with none (CI) shows it as garbage in cwd, console and error text.
    LC_ALL=C.UTF-8 WIN_CONSOLE_WAITED=1 win_console_capture "$wlc_dir/jnext" "$wlc_log" "$@"
}

# win_launcher_prompts <log> <from-pattern> <to-pattern|""> — marker count on
# the lines after the first line matching <from> and, when <to> is given, up to
# the first line after that matching <to>; with no <to>, to the end.
win_launcher_prompts() {
    wlp_from=$(grep -n -m1 -- "$2" "$1" | cut -d: -f1)
    [ -n "$wlp_from" ] || { echo -1; return; }
    if [ -n "$3" ]; then
        wlp_to=$(tail -n +$((wlp_from + 1)) "$1" | grep -n -m1 -- "$3" | cut -d: -f1)
        [ -n "$wlp_to" ] || { echo -1; return; }
        tail -n +$((wlp_from + 1)) "$1" | head -n $((wlp_to - 1)) | grep -c "JNEXTRDY>" || true
    else
        tail -n +$((wlp_from + 1)) "$1" | grep -c "JNEXTRDY>" || true
    fi
}

# win_launcher_session_row <row> <stage-dir>
win_launcher_session_row() {
    wls_row=$1; wls_stage=$2
    wls_log=$LOGDIR/$wls_row.log
    wls_nexdir="$wls_stage/nex dir é"
    rm -rf "$wls_nexdir"; mkdir -p "$wls_nexdir"
    cp "$WIN_LAUNCHER_NEX" "$wls_nexdir/copper_demo.nex"
    if ! win_launcher_capture "$wls_stage" "$wls_log" \
           --headless --no-sdcard --load '"nex dir é\copper_demo.nex"' \
           --delayed-automatic-exit 2; then
        bad "$wls_row" "could not drive wine cmd on a pty" "$wls_log"
        rm -rf "$wls_nexdir"; return
    fi
    rm -rf "$wls_nexdir"
    # (a) cmd waited: no prompt between the echoed command and jnext's last line
    wls_before=$(win_launcher_prompts "$wls_log" 'JNEXTRDY>jnext --headless' 'Headless mode shutdown')
    # (c) exactly one prompt after it (two = the GH #212 Enter fired as well)
    wls_after=$(win_launcher_prompts "$wls_log" 'Headless mode shutdown' '')
    if [ "$wls_before" != 0 ]; then
        bad "$wls_row" "prompt before jnext's output ended (count $wls_before): the prompt did not wait for the session" "$wls_log"
    elif ! grep -q "NEX: loaded.*copper_demo.nex" "$wls_log"; then
        bad "$wls_row" "the NEX path (space + non-ASCII) never reached jnext: argument not forwarded verbatim" "$wls_log"
    elif [ "$wls_after" != 1 ]; then
        bad "$wls_row" "expected exactly one prompt after the session, saw $wls_after" "$wls_log"
    else
        ok "$wls_row" "jnext waits, output follows the command, one prompt after, path arg forwarded verbatim (GH #646)"
    fi
}

# win_launcher_scratch_copy <stage-dir> — hard-linked copy of the stage under a
# directory whose name has a space and a non-ASCII character; prints its path.
win_launcher_scratch_copy() {
    rm -rf "$WIN_LAUNCHER_SCRATCH"; mkdir -p "$WIN_LAUNCHER_SCRATCH"
    cp -al "$1" "$WIN_LAUNCHER_SCRATCH/jnext dir é"
    printf '%s' "$WIN_LAUNCHER_SCRATCH/jnext dir é"
}

if command -v wine >/dev/null 2>&1 && command -v python3 >/dev/null 2>&1; then
    WIN_STAGE=$PWD/build/win-release/dist/jnext-$VER-windows-x64
    if [ -f "$WIN_STAGE/jnext.com" ]; then
        if command -v x86_64-w64-mingw32-objdump >/dev/null 2>&1; then
            wl_pe=$(x86_64-w64-mingw32-objdump -p "$WIN_STAGE/jnext.com" 2>/dev/null)
            wl_subsys=$(printf '%s\n' "$wl_pe" | grep -i "^Subsystem" | tr -s ' \t' ' ')
            wl_dlls=$(printf '%s\n' "$wl_pe" | sed -n 's/^[[:space:]]*DLL Name: //p' | tr 'A-Z' 'a-z' | sort | tr '\n' ' ')
            if printf '%s' "$wl_subsys" | grep -q "(Windows CUI)" && [ "$wl_dlls" = "kernel32.dll msvcrt.dll " ]; then
                ok package-win-launcher-subsys "jnext.com is console subsystem, imports only KERNEL32 + msvcrt"
            else
                bad package-win-launcher-subsys "jnext.com subsystem/imports wrong: ${wl_subsys:-<none>} / ${wl_dlls:-<none>}"
            fi
        else
            bad package-win-launcher-subsys "x86_64-w64-mingw32-objdump absent although the zip was built"
        fi

        win_launcher_session_row package-win-launcher-session "$WIN_STAGE"

        wl_dir=$(win_launcher_scratch_copy "$WIN_STAGE")
        wl_log=$LOGDIR/launcher-redirect.log
        rm -f "$wl_dir/v.txt"
        if win_launcher_capture "$wl_dir" "$wl_log" --version '>v.txt' \
           && grep -q "^jnext [0-9]" "$wl_dir/v.txt" 2>/dev/null \
           && [ "$(win_launcher_prompts "$wl_log" 'JNEXTRDY>jnext --version' '')" = 1 ]; then
            ok package-win-launcher-redirect "jnext --version >file from a dir with a space and a non-ASCII char: file filled, one prompt (GH #646)"
        else
            bad package-win-launcher-redirect "redirect through jnext.com failed, or the prompt count after it is not 1" "$wl_log"
        fi

        wl_log=$LOGDIR/launcher-exitcode.log
        if win_launcher_capture "$wl_dir" "$wl_log" \
               --headless --definitely-bogus-flag '|| echo RC_NONZERO_SEEN' \
           && grep -qx "RC_NONZERO_SEEN" "$wl_log"; then
            wl_log2=$LOGDIR/launcher-exitcode0.log
            if win_launcher_capture "$wl_dir" "$wl_log2" \
                   --headless --version '&& echo RC_ZERO_SEEN' \
               && grep -qx "RC_ZERO_SEEN" "$wl_log2"; then
                ok package-win-launcher-exitcode "jnext's exit status reaches cmd (|| on an error, && on success)"
            else
                bad package-win-launcher-exitcode "a successful run did not report success to cmd" "$wl_log2"
            fi
        else
            bad package-win-launcher-exitcode "a failing run did not report failure to cmd" "$wl_log"
        fi

        # Ctrl+C reaches jnext.exe through the launcher (a handler routine in
        # the launcher, not the inherited ignore flag) and the prompt returns.
        mkdir -p "$wl_dir/nex dir é"; cp "$WIN_LAUNCHER_NEX" "$wl_dir/nex dir é/"
        wl_log=$LOGDIR/launcher-ctrlc.log
        if WIN_CONSOLE_CTRLC=1 win_launcher_capture "$wl_dir" "$wl_log" \
               --headless --no-sdcard --load '"nex dir é\copper_demo.nex"' \
           && [ "$(win_launcher_prompts "$wl_log" 'JNEXTRDY>jnext --headless' 'NEX: loaded')" = 0 ] \
           && [ "$(win_launcher_prompts "$wl_log" 'NEX: loaded' '')" = 1 ]; then
            ok package-win-launcher-ctrlc "Ctrl+C ends the session through the launcher and one prompt returns (GH #646)"
        else
            bad package-win-launcher-ctrlc "Ctrl+C did not end the session through jnext.com, or the prompt count is wrong" "$wl_log"
        fi
        rm -rf "$WIN_LAUNCHER_SCRATCH"

        # jnext.com alone, in a directory with a space and a non-ASCII char: the
        # error names the exact missing path on the console (UTF-16 writer) and,
        # with stderr redirected, in the file (UTF-8 writer).
        wl_alone="$WIN_LAUNCHER_SCRATCH/alone é"
        mkdir -p "$wl_alone"
        cp "$WIN_STAGE/jnext.com" "$wl_alone/"
        wl_log=$LOGDIR/launcher-notarget.log
        rm -f "$wl_alone/err.txt"
        if win_launcher_capture "$wl_alone" "$wl_log" --version '2>err.txt || echo RC_NONZERO_SEEN' \
           && grep -qx "RC_NONZERO_SEEN" "$wl_log" \
           && grep -q "jnext.exe" "$wl_alone/err.txt" 2>/dev/null \
           && grep -q "alone é.jnext.exe" "$wl_alone/err.txt" 2>/dev/null \
           && [ "$(win_launcher_prompts "$wl_log" 'JNEXTRDY>jnext --version' '')" = 1 ] \
           && win_launcher_capture "$wl_alone" "$wl_log.con" --version '|| echo RC_NONZERO_SEEN' \
           && tr -d '\n' <"$wl_log.con" | grep -q "alone é.jnext.exe" \
           && grep -qx "RC_NONZERO_SEEN" "$wl_log.con" \
           && [ "$(win_launcher_prompts "$wl_log.con" 'JNEXTRDY>jnext --version' '')" = 1 ]; then
            ok package-win-launcher-no-target "jnext.com without jnext.exe names the exact missing path on the console and in a redirected stderr, fails, prompt returns"
        else
            bad package-win-launcher-no-target "launcher without its jnext.exe did not fail loudly (console path, redirected stderr, status or prompt)" "$wl_log"
        fi

        # `jnext.com --version` typed in full (the form the guide names) must start
        # jnext.exe once, not the launcher itself.
        wl_dir2=$(win_launcher_scratch_copy "$WIN_STAGE")
        wl_log=$LOGDIR/launcher-explicit.log
        if LC_ALL=C.UTF-8 WIN_CONSOLE_WAITED=1 win_console_capture "$wl_dir2/jnext.com" "$wl_log" --version '&& echo RC_ZERO_SEEN' \
           && grep -qx "RC_ZERO_SEEN" "$wl_log" \
           && [ "$(win_launcher_prompts "$wl_log" 'JNEXTRDY>jnext.com --version' '')" = 1 ]; then
            ok package-win-launcher-explicit "jnext.com --version starts jnext.exe once, status 0, one prompt"
        else
            bad package-win-launcher-explicit "typing jnext.com in full did not run jnext.exe once" "$wl_log"
        fi
        rm -rf "$WIN_LAUNCHER_SCRATCH"
    else
        for r in subsys session redirect exitcode ctrlc no-target explicit; do
            skp "package-win-launcher-$r" "jnext.com not staged here (package-win)"
        done
    fi
else
    for r in subsys session redirect exitcode ctrlc no-target explicit; do
        skp "package-win-launcher-$r" "wine or python3 absent"
    done
fi

# --- package-win-sdl (SDL-only Windows 8+ variant, GH #108) ------------------
# The SDL-only zip must contain the exe and SDL3.dll (never SDL2.dll), and must NOT
# contain any Qt DLL or plugin: a leaked Qt6 DLL would silently re-raise the
# bundle's OS floor to Windows 10 (fedora's Qt6Gui hard-imports d3d12.dll —
# see doc/design/WINDOWS-COMPAT-PLAN.md). No Qt toolchain needed here.
if command -v mingw64-cmake >/dev/null 2>&1 && command -v x86_64-w64-mingw32-gcc >/dev/null 2>&1; then
    clear_artifacts build/win-sdl-release '*.zip'
    if make package-win-sdl >"$LOGDIR/win-sdl.log" 2>&1; then
        z=$(pick_artifact build/win-sdl-release '*.zip' "jnext-$VER-windows-x64-sdl.zip" 2>>"$LOGDIR/win-sdl.log")
        if [ -n "$z" ]; then
            list=$(unzip -l "$z" 2>/dev/null)
            # Same GH #108 Phase B assertion as package-win, but here it IS the
            # Win7 floor: libcrypto's PathCchRemoveFileSpec import was the one
            # post-Win7 import in this bundle (WINDOWS-COMPAT-PLAN.md §2).
            if ! stripped "$z" "$LOGDIR/win-sdl.log"; then
                bad package-win-sdl "a binary in the zip is not stripped (GH #572)" "$LOGDIR/win-sdl.log"
            elif printf '%s' "$list" | grep -qiE "libcurl|libcrypto|libssl|libssh|libidn2|libpsl|libunistring|iconv"; then
                bad package-win-sdl "curl/OpenSSL chain DLLs leaked back into the zip — Win7 floor regression (GH #108 Phase B)" "$LOGDIR/win-sdl.log"
            elif ! printf '%s' "$list" | grep -qE '[[:space:]]jnext-[^/]+/48rom\.map$'; then
                bad package-win-sdl "zip has no 48rom.map at its root (the 48K ROM symbol map)" "$LOGDIR/win-sdl.log"
            elif printf '%s' "$list" | grep -q "jnext.exe" \
               && printf '%s' "$list" | grep -q "jnext.com" \
               && printf '%s' "$list" | grep -qi "SDL3.dll" \
               && ! printf '%s' "$list" | grep -qi "SDL2.dll" \
               && ! printf '%s' "$list" | grep -q "Qt6" \
               && ! printf '%s' "$list" | grep -q "platforms/"; then
                ok package-win-sdl "$(basename "$z") (jnext.exe + jnext.com + SDL3 + 48rom.map, no SDL2 shim, no Qt, no curl/OpenSSL)"
            else
                bad package-win-sdl ".zip missing exe or SDL3.dll, or Qt files / the SDL2 shim leaked in" "$LOGDIR/win-sdl.log"
            fi
        else
            bad package-win-sdl "no current-version .zip produced" "$LOGDIR/win-sdl.log"
        fi
    else
        bad package-win-sdl "make package-win-sdl failed" "$LOGDIR/win-sdl.log"
    fi
else
    skp package-win-sdl "MinGW cross toolchain not installed"
fi

# GH #646: the SDL-only zip's launcher, same session row as the Qt6 leg.
if command -v wine >/dev/null 2>&1 && command -v python3 >/dev/null 2>&1; then
    WIN_SDL_STAGE=$PWD/build/win-sdl-release/dist/jnext-$VER-windows-x64-sdl
    if [ -f "$WIN_SDL_STAGE/jnext.com" ]; then
        win_launcher_session_row package-win-sdl-launcher-session "$WIN_SDL_STAGE"
    else
        skp package-win-sdl-launcher-session "jnext.com not staged here (package-win-sdl)"
    fi
else
    skp package-win-sdl-launcher-session "wine or python3 absent"
fi

# --- package-win-qt5 (Qt5 full-GUI Win7/8 legacy leg, GH #108 Phase A) -------
# The Qt5 zip must contain the exe, the Qt5 core DLL and the qwindows platform
# plugin, and must NOT contain any Qt6 DLL (a mixed bundle would re-raise the
# OS floor to Windows 10 via Qt6Gui's d3d12 import) nor the curl/OpenSSL chain
# (Phase B: Windows provisioning is WinHTTP+BCrypt; libcrypto's PathCch import
# would break the audited Win7 floor). Note: iconv.dll is legitimate here —
# fedora's Qt5Core imports it (audited Win7-clean); it is only forbidden in the
# SDL bundle's list. The exe must also be a GUI-subsystem binary, same
# assertion as package-win-subsys.
TC=0
command -v mingw64-cmake >/dev/null 2>&1 && command -v x86_64-w64-mingw32-gcc >/dev/null 2>&1 && [ -f "$MINGW_QT5" ] && TC=1
if [ "$TC" = 1 ] && [ "$HAVE_WINE" = 1 ]; then
    clear_artifacts build/win-qt5-release '*.zip'
    if make package-win-qt5 >"$LOGDIR/win-qt5.log" 2>&1; then
        z=$(pick_artifact build/win-qt5-release '*.zip' "jnext-$VER-windows-x64-legacy.zip" 2>>"$LOGDIR/win-qt5.log")
        if [ -n "$z" ]; then
            list=$(unzip -l "$z" 2>/dev/null)
            subsys=$(x86_64-w64-mingw32-objdump -p build/win-qt5-release/jnext.exe 2>/dev/null | grep -i "^Subsystem")
            if ! stripped "$z" "$LOGDIR/win-qt5.log"; then
                bad package-win-qt5 "a binary in the zip is not stripped (GH #572)" "$LOGDIR/win-qt5.log"
            elif printf '%s' "$list" | grep -qiE "libcurl|libcrypto|libssl|libssh|libidn2|libpsl|libunistring"; then
                bad package-win-qt5 "curl/OpenSSL chain DLLs in the zip — Win7 floor regression (GH #108)" "$LOGDIR/win-qt5.log"
            elif printf '%s' "$list" | grep -q "Qt6"; then
                bad package-win-qt5 "Qt6 DLLs leaked into the Qt5 bundle — Win10 floor regression (GH #108)" "$LOGDIR/win-qt5.log"
            elif ! printf '%s' "$subsys" | grep -qi "Windows GUI" \
               || printf '%s' "$subsys" | grep -qi "CUI"; then
                bad package-win-qt5 "jnext.exe not GUI subsystem — got: ${subsys:-<none>}" "$LOGDIR/win-qt5.log"
            elif ! printf '%s' "$list" | grep -qE '[[:space:]]jnext-[^/]+/48rom\.map$'; then
                bad package-win-qt5 "zip has no 48rom.map at its root (the 48K ROM symbol map)" "$LOGDIR/win-qt5.log"
            elif printf '%s' "$list" | grep -q "jnext.exe" \
               && printf '%s' "$list" | grep -q "jnext.com" \
               && printf '%s' "$list" | grep -q "Qt5Core.dll" \
               && printf '%s' "$list" | grep -q "Qt5Svg.dll" \
               && printf '%s' "$list" | grep -q "platforms/qwindows.dll" \
               && printf '%s' "$list" | grep -qi "SDL3.dll" \
               && ! printf '%s' "$list" | grep -qi "SDL2.dll"; then
                ok package-win-qt5 "$(basename "$z") (jnext.exe GUI-subsys + jnext.com + Qt5 Core/Svg + SDL3 DLLs + qwindows + 48rom.map, no SDL2 shim, no Qt6, no curl/OpenSSL)"
            else
                bad package-win-qt5 ".zip missing exe/Qt5 DLLs/qwindows plugin/SDL3.dll, or the SDL2 shim leaked back in" "$LOGDIR/win-qt5.log"
            fi
        else
            bad package-win-qt5 "no current-version .zip produced" "$LOGDIR/win-qt5.log"
        fi
    else
        bad package-win-qt5 "make package-win-qt5 failed" "$LOGDIR/win-qt5.log"
    fi
else
    if [ "$TC" = 1 ]; then skp package-win-qt5 "$NO_WINE"
    else skp package-win-qt5 "MinGW Qt5 cross toolchain not installed"; fi
fi

# --- package-win-console-qt5 (GH #212) ---------------------------------------
# The package-win console rows against the Qt5 -legacy exe: the Windows-8.1
# reporter of the #212 reopen runs THIS binary, and its startup path differs
# (qt5main WinMain bridge vs Qt6::EntryPointPrivate). It runs here, after
# package-win-qt5 has built the exe; placed with the other console rows it ran
# before that build, so on a fresh tree (every CI run) it always skipped.
if command -v wine >/dev/null 2>&1 && command -v python3 >/dev/null 2>&1; then
    if [ -f "$WIN_QT5_EXE" ]; then
        win_console_help_row package-win-console-qt5 "$WIN_QT5_EXE"
    else
        skp package-win-console-qt5 "legacy jnext.exe not built here (package-win-qt5)"
    fi
else
    skp package-win-console-qt5 "wine or python3 absent"
fi

# --- package-win32-sdl (SDL-only 32-bit i686 variant, GH #108 Phase C) -------
# Same assertions as the x64 SDL row: exe + SDL3.dll, no SDL2 shim, no Qt
# DLL/plugin, no curl/OpenSSL chain (each would silently raise the bundle's
# audited Win7 floor). Toolchain: mingw32-cmake + i686-w64-mingw32-gcc.
if command -v mingw32-cmake >/dev/null 2>&1 && command -v i686-w64-mingw32-gcc >/dev/null 2>&1; then
    clear_artifacts build/win32-sdl-release '*.zip'
    if make package-win32-sdl >"$LOGDIR/win32-sdl.log" 2>&1; then
        z=$(pick_artifact build/win32-sdl-release '*.zip' "jnext-$VER-windows-x86-sdl.zip" 2>>"$LOGDIR/win32-sdl.log")
        if [ -n "$z" ]; then
            list=$(unzip -l "$z" 2>/dev/null)
            if ! stripped "$z" "$LOGDIR/win32-sdl.log"; then
                bad package-win32-sdl "a binary in the zip is not stripped (GH #572)" "$LOGDIR/win32-sdl.log"
            elif printf '%s' "$list" | grep -qiE "libcurl|libcrypto|libssl|libssh|libidn2|libpsl|libunistring|iconv"; then
                bad package-win32-sdl "curl/OpenSSL chain DLLs leaked back into the zip — Win7 floor regression (GH #108 Phase B)" "$LOGDIR/win32-sdl.log"
            elif ! printf '%s' "$list" | grep -qE '[[:space:]]jnext-[^/]+/48rom\.map$'; then
                bad package-win32-sdl "zip has no 48rom.map at its root (the 48K ROM symbol map)" "$LOGDIR/win32-sdl.log"
            elif printf '%s' "$list" | grep -q "jnext.exe" \
               && printf '%s' "$list" | grep -q "jnext.com" \
               && printf '%s' "$list" | grep -qi "SDL3.dll" \
               && ! printf '%s' "$list" | grep -qi "SDL2.dll" \
               && ! printf '%s' "$list" | grep -q "Qt6" \
               && ! printf '%s' "$list" | grep -q "platforms/"; then
                ok package-win32-sdl "$(basename "$z") (jnext.exe + jnext.com + SDL3 + 48rom.map, no SDL2 shim, no Qt, no curl/OpenSSL)"
            else
                bad package-win32-sdl ".zip missing exe or SDL3.dll, or Qt files / the SDL2 shim leaked in" "$LOGDIR/win32-sdl.log"
            fi
        else
            bad package-win32-sdl "no current-version .zip produced" "$LOGDIR/win32-sdl.log"
        fi
    else
        bad package-win32-sdl "make package-win32-sdl failed" "$LOGDIR/win32-sdl.log"
    fi
else
    skp package-win32-sdl "MinGW i686 (mingw32) cross toolchain not installed"
fi

# --- package-win32-qt5 (Qt5 full-GUI 32-bit i686 leg, GH #108 Phase C) -------
# Same assertions as the x64 package-win-qt5 row: exe (GUI subsystem) + Qt5Core
# + qwindows plugin + SDL3, no Qt6 DLL (Win10 floor via Qt6Gui's d3d12 import),
# no curl/OpenSSL chain (Phase B — libcrypto's PathCch import breaks the Win7
# floor). iconv.dll is legitimate here too (Qt5Core imports it, audited
# Win7-clean). Toolchain: the i686 guard — mingw32-cmake + i686 gcc + the i686
# Qt5Config.cmake + the cross moc from mingw32-qt5-qmake.
TC=0
command -v mingw32-cmake >/dev/null 2>&1 && command -v i686-w64-mingw32-gcc >/dev/null 2>&1 \
   && [ -f "$MINGW32_QT5" ] && command -v i686-w64-mingw32-moc-qt5 >/dev/null 2>&1 && TC=1
if [ "$TC" = 1 ] && [ "$HAVE_WINE" = 1 ]; then
    clear_artifacts build/win32-qt5-release '*.zip'
    if make package-win32-qt5 >"$LOGDIR/win32-qt5.log" 2>&1; then
        z=$(pick_artifact build/win32-qt5-release '*.zip' "jnext-$VER-windows-x86-legacy.zip" 2>>"$LOGDIR/win32-qt5.log")
        if [ -n "$z" ]; then
            list=$(unzip -l "$z" 2>/dev/null)
            subsys=$(i686-w64-mingw32-objdump -p build/win32-qt5-release/jnext.exe 2>/dev/null | grep -i "^Subsystem")
            if ! stripped "$z" "$LOGDIR/win32-qt5.log"; then
                bad package-win32-qt5 "a binary in the zip is not stripped (GH #572)" "$LOGDIR/win32-qt5.log"
            elif printf '%s' "$list" | grep -qiE "libcurl|libcrypto|libssl|libssh|libidn2|libpsl|libunistring"; then
                bad package-win32-qt5 "curl/OpenSSL chain DLLs in the zip — Win7 floor regression (GH #108)" "$LOGDIR/win32-qt5.log"
            elif printf '%s' "$list" | grep -q "Qt6"; then
                bad package-win32-qt5 "Qt6 DLLs leaked into the Qt5 bundle — Win10 floor regression (GH #108)" "$LOGDIR/win32-qt5.log"
            elif ! printf '%s' "$subsys" | grep -qi "Windows GUI" \
               || printf '%s' "$subsys" | grep -qi "CUI"; then
                bad package-win32-qt5 "jnext.exe not GUI subsystem — got: ${subsys:-<none>}" "$LOGDIR/win32-qt5.log"
            elif ! printf '%s' "$list" | grep -qE '[[:space:]]jnext-[^/]+/48rom\.map$'; then
                bad package-win32-qt5 "zip has no 48rom.map at its root (the 48K ROM symbol map)" "$LOGDIR/win32-qt5.log"
            elif printf '%s' "$list" | grep -q "jnext.exe" \
               && printf '%s' "$list" | grep -q "jnext.com" \
               && printf '%s' "$list" | grep -q "Qt5Core.dll" \
               && printf '%s' "$list" | grep -q "Qt5Svg.dll" \
               && printf '%s' "$list" | grep -q "platforms/qwindows.dll" \
               && printf '%s' "$list" | grep -qi "SDL3.dll" \
               && ! printf '%s' "$list" | grep -qi "SDL2.dll"; then
                ok package-win32-qt5 "$(basename "$z") (jnext.exe GUI-subsys + jnext.com + Qt5 Core/Svg + SDL3 DLLs + qwindows + 48rom.map, no SDL2 shim, no Qt6, no curl/OpenSSL)"
            else
                bad package-win32-qt5 ".zip missing exe/Qt5 DLLs/qwindows plugin/SDL3.dll, or the SDL2 shim leaked back in" "$LOGDIR/win32-qt5.log"
            fi
        else
            bad package-win32-qt5 "no current-version .zip produced" "$LOGDIR/win32-qt5.log"
        fi
    else
        bad package-win32-qt5 "make package-win32-qt5 failed" "$LOGDIR/win32-qt5.log"
    fi
else
    if [ "$TC" = 1 ]; then skp package-win32-qt5 "$NO_WINE"
    else skp package-win32-qt5 "MinGW i686 (mingw32) Qt5 cross toolchain not installed"; fi
fi

# --- package-win-lto (GH #298) -----------------------------------------------
# Every Windows tree built above must be a Release build linked with LTO, like
# the Linux packages. The Windows configures once passed no CMAKE_BUILD_TYPE,
# so they fell back to RelWithDebInfo and LTO (Release-only) never ran: the
# zips shipped without it and nothing noticed. The build tree is the evidence:
# its cache holds the build type and jnext's link command holds the -flto that
# CMake's IPO adds. Dropping $(WIN_BUILD_TYPE) from any leg FAILs here.
win_lto_ok=""; win_lto_bad=""
for d in win-release win-qt5-release win32-qt5-release win-sdl-release win32-sdl-release; do
    [ -f "build/$d/jnext.exe" ] || continue
    if grep -q '^CMAKE_BUILD_TYPE:[A-Z]*=Release$' "build/$d/CMakeCache.txt" 2>/dev/null \
       && grep -q -- '-flto' "build/$d/CMakeFiles/jnext.dir/link.txt" 2>/dev/null; then
        win_lto_ok="$win_lto_ok $d"
    else
        win_lto_bad="$win_lto_bad $d"
    fi
done
if [ -n "$win_lto_bad" ]; then
    bad package-win-lto "not a Release build linked with -flto:$win_lto_bad"
elif [ ! -f build/win-release/jnext.exe ]; then
    skp package-win-lto "jnext.exe absent (package-win not built here)"
else
    ok package-win-lto "Release + LTO:$win_lto_ok"
fi

# --- regression-package rows (GH #487) ---------------------------------------
# test/regression-package.sh unpacks a package and runs the regression harness
# against the binary inside it. Here the harness is replaced by a stub (the
# script's test-only JNEXT_REGRESSION_PACKAGE_RUNNER seam), so each row proves
# what the script HANDS the harness, on the real artifacts built above, without
# paying for a suite run: the binary is the package's own, the Windows scratch
# copy is the zip's members plus the offscreen plugin, the rows are the declared
# set, and the script's verdict follows the harness's status, SKIP count and
# row total. The stub prints a Pass/Fail/Skip line from STUB_PASS/FAIL/SKIP.
rp_stub=$LOGDIR/rp-stub.sh
cat > "$rp_stub" <<'STUB'
#!/usr/bin/env bash
# Records what regression-package.sh gave the harness; for a Windows package it
# also compares the scratch copy with the zip while that copy still exists.
{
    echo "JNEXT=${JNEXT:-}"
    echo "JNEXT_TARGET_BUILD=${JNEXT_TARGET_BUILD:-}"
    echo "NARGS=$#"
    echo "ARGS=$*"
    if [ -n "${STUB_ZIP:-}" ]; then
        [ -f "${JNEXT_TARGET_BUILD:-/nonexistent}/platforms/qoffscreen.dll" ] && echo "PLUGIN=yes" || echo "PLUGIN=no"
        diffs=0
        while IFS= read -r m; do
            case "$m" in */) continue ;; esac
            unzip -p "$STUB_ZIP" "$m" | cmp -s - "$(dirname "$JNEXT_TARGET_BUILD")/$m" || diffs=$((diffs+1))
        done < <(unzip -Z1 "$STUB_ZIP")
        echo "MEMBER_DIFFS=$diffs"
        (cd "$JNEXT_TARGET_BUILD" && find . -type f | sed 's|^\./||' | sort) > "$STUB_RECORD.files"
    fi
} > "$STUB_RECORD"
echo "  Pass: ${STUB_PASS:-0}  Fail: ${STUB_FAIL:-0}  Skip: ${STUB_SKIP:-0}"
exit "${STUB_RC:-0}"
STUB
chmod +x "$rp_stub"
rp_shots=$(awk '!/^[[:space:]]*(#|$)/' test/00regression/regression_tests.conf | wc -l)
rp_func=17
rp_lints=$(sed -n 's/^ *reg_lints=\([0-9][0-9]*\).*/\1/p' test/00regression/regression.sh | head -n1)
rp_nargs=$((rp_shots + rp_func))

# rp_run <pkg> <pass> [fail] [skip] [rc] — run the script with the stub; the stub's
# record lands in $LOGDIR/rp-record, the script's output in $LOGDIR/rp-<pkg>.log.
rp_run() {
    local pkg=$1 zip=""
    case "$pkg" in win*) zip=$(rp_art "$pkg") ;; esac
    rm -f "$LOGDIR/rp-record"
    JNEXT_REGRESSION_PACKAGE_RUNNER=$rp_stub STUB_RECORD=$LOGDIR/rp-record STUB_ZIP=${zip:+$PWD/$zip} \
        STUB_PASS=$2 STUB_FAIL=${3:-0} STUB_SKIP=${4:-0} STUB_RC=${5:-0} \
        bash test/regression-package.sh "$pkg" >"$LOGDIR/rp-$pkg.log" 2>&1
}
rp_tree() { case "$1" in win) echo win-release ;; win-qt5) echo win-qt5-release ;; win32-qt5) echo win32-qt5-release ;; esac; }
rp_zipname() { case "$1" in
    win) echo "jnext-$VER-windows-x64.zip" ;; win-qt5) echo "jnext-$VER-windows-x64-legacy.zip" ;;
    win32-qt5) echo "jnext-$VER-windows-x86-legacy.zip" ;; esac; }
# rp_art <pkg> — the artifact the package row above built for THIS version (it cleared
# the older ones first), or nothing.
rp_art() {
    local f
    case "$1" in
        rpm) f=build/rpm-release/$(rpm_artifact_name "$VER" 2>/dev/null) ;;
        deb) f=build/deb-release/jnext_${VER}_amd64.deb ;;
        *)   f=build/$(rp_tree "$1")/$(rp_zipname "$1") ;;
    esac
    [ -f "$f" ] && printf '%s\n' "$f"
}
# rp_extras_ok <zip> <top-dir> — the copy's file list (recorded by the stub) minus the zip's
# members must be exactly the test plugin, nothing else: a file the zip
# lacks must NOT be put back. Sets rp_extras_why.
rp_extras_ok() {
    local members extras e
    members=$(unzip -Z1 "$1" | sed -n "s|^$2/||p" | sed '/\/$/d;/^$/d' | sort)
    extras=$(comm -13 <(printf '%s\n' "$members") "$LOGDIR/rp-record.files")
    [[ -n "$extras" ]] || { rp_extras_why="nothing was added"; return 1; }
    [[ "$extras" == platforms/qoffscreen.dll ]] || { rp_extras_why="more than the plugin was added: $extras"; return 1; }
    return 0
}
rp_field() { sed -n "s/^$1=//p" "$LOGDIR/rp-record"; }

# rp_linux_row <row> <pkg> <member-extract-cmd...>
rp_linux_row() {
    local row=$1 pkg=$2 art got args
    shift 2
    art=$(rp_art "$pkg") || { skp "$row" "$pkg not built here"; return; }
    if ! rp_run "$pkg" $((rp_lints + 1 + rp_nargs)); then
        bad "$row" "regression-package.sh $pkg failed against a green stub" "$LOGDIR/rp-$pkg.log"; return
    fi
    got=$(rp_field JNEXT); args=$(rp_field ARGS)
    if [ "$got" != "$PWD/build/regression-package/$pkg/usr/bin/jnext" ]; then
        bad "$row" "the harness got JNEXT='$got', not the unpacked package's usr/bin/jnext"
    elif ! "$@" "$art" | cmp -s - "$got"; then
        bad "$row" "the binary handed to the harness differs from the package payload's /usr/bin/jnext"
    elif [ "$(rp_field NARGS)" -ne "$rp_nargs" ] || [[ " $args " == *" --platform "* ]] \
         || [[ " $args " != *" boot-48k "* ]] || [[ " $args " != *" zrcp-qt-func "* ]]; then
        bad "$row" "the row list is not the $rp_shots screenshot + $rp_func functional rows (NARGS=$(rp_field NARGS)), or carries --platform"
    else
        ok "$row" "JNEXT = the unpacked package's own usr/bin/jnext (byte-identical to the payload), $rp_shots + $rp_func rows, no --platform"
    fi
}
rp_linux_row regression-package-rpm rpm \
    sh -c 'rpm2cpio "$1" | cpio -i --to-stdout --quiet ./usr/bin/jnext 2>/dev/null' sh
rp_linux_row regression-package-deb deb \
    sh -c 'dpkg-deb --fsys-tarfile "$1" | tar -xO ./usr/bin/jnext 2>/dev/null' sh

# Windows: the harness gets --platform and a scratch copy that holds every zip
# member unchanged plus the offscreen plugin; the zip itself is untouched.
for rp_p in win win-qt5 win32-qt5; do
    rp_row=regression-package-$rp_p
    rp_z=$(rp_art "$rp_p") || { skp "$rp_row" "package-$rp_p not built here"; continue; }
    rp_sha=$(sha256sum "$rp_z")
    rp_top=$(rp_zipname "$rp_p"); rp_top=${rp_top%.zip}
    if ! rp_run "$rp_p" $((1 + rp_nargs)); then
        bad "$rp_row" "regression-package.sh $rp_p failed against a green stub" "$LOGDIR/rp-$rp_p.log"; continue
    fi
    if [[ " $(rp_field ARGS) " != *" --platform "* ]]; then
        bad "$rp_row" "the harness was not run with --platform"
    elif [ "$(rp_field JNEXT_TARGET_BUILD)" != "$PWD/build/regression-package/$rp_p/$rp_top" ]; then
        bad "$rp_row" "the Qt tree is '$(rp_field JNEXT_TARGET_BUILD)', not the unpacked zip's scratch copy"
    elif [ "$(rp_field PLUGIN)" != yes ]; then
        bad "$rp_row" "the scratch copy has no platforms/qoffscreen.dll"
    elif [ "$(rp_field MEMBER_DIFFS)" != 0 ]; then
        bad "$rp_row" "$(rp_field MEMBER_DIFFS) zip member(s) differ in the scratch copy"
    elif ! rp_extras_ok "$rp_z" "$rp_top"; then
        bad "$rp_row" "the scratch copy is not the zip's members plus the offscreen plugin: $rp_extras_why"
    elif [ "$(sha256sum "$rp_z")" != "$rp_sha" ]; then
        bad "$rp_row" "the zip itself changed"
    elif [ -d "build/regression-package/$rp_p" ]; then
        bad "$rp_row" "a green run left its scratch copy (a wine prefix is ~1.7 GB)"
    else
        ok "$rp_row" "--platform on a scratch copy = every zip member unchanged + the offscreen plugin; zip untouched; scratch removed"
    fi
done

# A zip with files MISSING must stay that way in the scratch copy: bundle-dlls.sh stages a whole
# bundle, and putting back whatever the zip lacks (Qt6Svg.dll, SDL3.dll, qwindows.dll, qt.conf here)
# would let a broken package pass. Fixture = the real x64 zip minus those four members.
if rp_zw=$(rp_art win) && command -v zip >/dev/null 2>&1; then
    rp_top=$(rp_zipname win); rp_top=${rp_top%.zip}
    rp_fx=$LOGDIR/missing-files.zip
    cp "$rp_zw" "$rp_fx"
    zip -q -d "$rp_fx" "$rp_top/Qt6Svg.dll" "$rp_top/SDL3.dll" "$rp_top/platforms/qwindows.dll" "$rp_top/qt.conf" >/dev/null 2>&1
    rm -f "$LOGDIR/rp-record" "$LOGDIR/rp-record.files"
    if JNEXT_REGRESSION_PACKAGE_ARTIFACT=$rp_fx JNEXT_REGRESSION_PACKAGE_RUNNER=$rp_stub STUB_RECORD=$LOGDIR/rp-record STUB_ZIP=$rp_fx \
           STUB_PASS=$((1 + rp_nargs)) bash test/regression-package.sh win >"$LOGDIR/rp-missing.log" 2>&1; then
        rp_back=""
        for rp_m in Qt6Svg.dll SDL3.dll platforms/qwindows.dll qt.conf; do
            [[ -z "$(grep -Fx -- "$rp_m" "$LOGDIR/rp-record.files")" ]] || rp_back="$rp_back $rp_m"
        done
        if [ -n "$rp_back" ]; then
            bad regression-package-win-missing "files the zip lacks were put back into the scratch copy:$rp_back"
        elif [ "$(rp_field MEMBER_DIFFS)" != 0 ]; then
            bad regression-package-win-missing "a remaining member differs in the scratch copy"
        else
            ok regression-package-win-missing "a zip without Qt6Svg.dll, SDL3.dll, qwindows.dll and qt.conf still lacks them in the scratch copy"
        fi
    else
        bad regression-package-win-missing "regression-package.sh failed on the fixture zip" "$LOGDIR/rp-missing.log"
    fi
else
    skp regression-package-win-missing "package-win not built here, or zip not installed"
fi

# The script's verdict follows the harness: its exit status, Fail and Skip counts,
# and a total of exactly lints + 1 + rows (a filtered run has no completeness check).
rp_v=""
rp_art deb >/dev/null && rp_v=deb
rp_art rpm >/dev/null && rp_v=rpm
if [ -z "$rp_v" ]; then
    skp regression-package-verdict "neither the rpm nor the deb was built here"
else
    rp_ok=$((rp_lints + 1 + rp_nargs)); rp_bad=""
    rp_run "$rp_v" "$rp_ok" 0 0 0 || rp_bad="$rp_bad a green stub was refused;"
    rp_run "$rp_v" "$rp_ok" 0 0 1 && rp_bad="$rp_bad exit status 1 passed;"
    rp_run "$rp_v" "$rp_ok" 1 0 0 && rp_bad="$rp_bad Fail 1 passed;"
    rp_run "$rp_v" "$rp_ok" 0 1 0 && rp_bad="$rp_bad Skip 1 passed;"
    rp_run "$rp_v" $((rp_ok - 1)) 0 0 0 && rp_bad="$rp_bad one row short passed;"
    rp_run "$rp_v" $((rp_ok + 1)) 0 0 0 && rp_bad="$rp_bad one row over passed;"
    if [ -z "$rp_bad" ]; then
        ok regression-package-verdict "exit status, Fail, Skip and the row total each decide the verdict ($rp_v)"
    else
        bad regression-package-verdict "$rp_bad"
    fi
fi

# The offscreen plugin is staged into a test copy only; a shipped zip must never carry it.
rp_np_n=0; rp_np_bad=""
for rp_p in win win-qt5 win32-qt5; do
    rp_z=$(rp_art "$rp_p") || continue
    rp_np_n=$((rp_np_n + 1))
    rp_zl=$(unzip -Z1 "$rp_z" 2>/dev/null)
    [[ "$rp_zl" != *platforms/qoffscreen.dll* && "$rp_zl" != *wine-stack* ]] || rp_np_bad="$rp_np_bad $(basename "$rp_z")"
done
if [ -n "$rp_np_bad" ]; then
    bad package-win-no-test-plugin "a test tool (platforms/qoffscreen.dll or wine-stack*) is inside a shipped zip:$rp_np_bad"
elif [ "$rp_np_n" -eq 0 ]; then
    skp package-win-no-test-plugin "no Windows zip built here"
else
    ok package-win-no-test-plugin "none of the $rp_np_n Windows zip(s) built carries platforms/qoffscreen.dll or a wine-stack helper"
fi

summary
[ "$fail" -eq 0 ] && [ "$skip" -eq 0 ]
