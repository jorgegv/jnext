# Packaging jnext (Task 67)

Maintainer guide for producing distributable jnext packages. All packaging
inputs live under this directory; user-facing docs stay in the top-level
`README.md`/`USAGE.md`, which this file does not duplicate.

## App ID

The desktop file, AppStream metainfo and icon use the reverse-DNS id
**`io.github.zxjogv.jnext`** (the git author on this repo is `ZXjogv`). If
the project ever settles on a different GitHub org/user for releases,
rename the three `packaging/assets/io.github.zxjogv.jnext.*` files and the
Flatpak manifest's `app-id`/filename to match — nothing else depends on the
exact string.

## What CMake already does

`CMakeLists.txt` gained `install()` rules (Task 67) that are always present
(they don't gate any build option): the `jnext` binary, the `.desktop`
launcher, the AppStream metainfo, a scalable SVG + 512×512 PNG icon under
`hicolor`, `LICENSE`/`README.md`/`ChangeLog`/`USAGE.md` under `share/doc/jnext`, the 48K ROM
symbol map `48rom.map` under `share/jnext`,
the licence texts of the third-party code in the binary (`packaging/licenses.list`) under
`share/doc/jnext/licenses` (the `licenses/` folder at the root of the macOS .dmg, installed by the same rule; the Ubuntu .deb with a vendored SDL3 adds `sdl3.txt`; the native rpm spec lists the folder with `%license`; the Windows zips get the same folder from `bundle-dlls.sh`, which adds the licences of the bundled DLLs' Fedora packages under `licenses/bundled/`; on macOS `packaging/macos/bundle-licenses.sh` adds the Homebrew formulae's (MacPorts ports', for the Intel build) licences of the libraries bundled into the app, to `licenses/bundled/` at the image root),
and the man page at `share/man/man1/jnext.1` (pre-generated and committed, so
installing needs no doc toolchain — the formats compress it themselves, hence
the `jnext.1*` glob in the RPM `%files`). `include(CPack)`
at the end of the same file wires up TGZ/DEB/RPM package generation from any
configured build directory — no separate CPack config file.

The `packaging/assets/` icons are all derived from one artwork (source bundle
`jnext-icons.zip`, kept in `packaging/assets/` for reference):
`io.github.zxjogv.jnext.{svg,png}` (Linux
freedesktop), `jnext.ico` (embedded into `jnext.exe` on Windows via `jnext.rc`
+ windres), and `jnext.icns` (macOS `.app`/`.dmg`, via `CPACK_BUNDLE_ICON` —
unverified on the Linux dev host).

```sh
cmake -B build -DENABLE_QT_UI=ON -DENABLE_TESTS=OFF -DCMAKE_BUILD_TYPE=Release -DJNEXT_WERROR=OFF
cmake --build build -j"$(nproc)"
cd build && cpack -G TGZ        # or: cpack -G "TGZ;DEB;RPM"
```

Verified on the dev host (Fedora 44, 2026-07-16): **TGZ, RPM and DEB all produced a
package** (`jnext-<ver>-Linux.{tar.gz,rpm,deb}`). The DEB generator prints
"CPACK_DEBIAN_PACKAGE_DEPENDS not set, the package will have no
dependencies" — a known CPack-on-non-Debian-host limitation
(`dpkg-shlibdeps` integration is finicky outside a real Debian/Ubuntu
build); the `packaging/debian/` source package below computes dependencies
correctly via `${shlibs:Depends}` and is the one to actually ship.

`cmake --install` respects `DESTDIR`/`CMAKE_INSTALL_PREFIX` normally:

```sh
DESTDIR=/tmp/stage cmake --install build
```

## Building each package

The root `Makefile` wraps every packaging path in a `make package-*` target
(each configures its own git-ignored build dir, so they don't disturb
`build/`):

| Target                 | Produces                          | Tooling needed                                  | Verified on the Linux dev host? |
|------------------------|-----------------------------------|-------------------------------------------------|---------------------------------|
| `make package-src`     | source tarball (`build/dist/v<ver>.tar.gz`) — vendors submodule content | git                     | Yes                             |
| `make package-rpm`     | `.rpm` (via CPack, in `build/rpm-release/`), named `jnext-<ver>-<rel>.<arch>.rpm` with the host's dist tag in `<rel>` (`1.fc45`) | `cpack` + `rpmbuild` | Yes                     |
| `make package-deb`     | `.deb` (via CPack, in `build/deb-release/`), named `jnext_<ver>_<arch>.deb` | `cpack` + `dpkg`     | Yes (deps weak off-Debian, see above) |
| `make win-release` | Windows `jnext.exe` + its runtime DLLs bundled beside it in `build/win-release/` (runnable in place) | Fedora MinGW cross toolchain (see below)        | **Yes** (with the MinGW packages installed) |
| `make package-win`     | Windows `.zip` (`jnext-<ver>-windows-x64.zip` in `build/win-release/`) — exe + bundled Qt6/SDL2/SDL3 DLLs + Qt plugins | Fedora MinGW cross toolchain (see below)        | **Yes** (with the MinGW packages installed) |
| `make win-sdl-release` | SDL-only Windows `jnext.exe` (no Qt) + runtime DLLs in `build/win-sdl-release/` — repo-internal validation leg | Fedora MinGW cross toolchain (Qt6 not needed)   | **Yes** (with the MinGW packages installed) |
| `make package-win-sdl` | SDL-only Windows `.zip` (`jnext-<ver>-windows-x64-sdl.zip` in `build/win-sdl-release/`) — **Windows 7 SP1+** since GH #108 Phase B; repo-internal validation leg, not a published package (see below) | Fedora MinGW cross toolchain (Qt6 not needed) | **Yes** (with the MinGW packages installed) |
| `make win-qt5-release` | Qt5 full-GUI Windows `jnext.exe` + runtime DLLs in `build/win-qt5-release/` — **Windows 7 SP1+** (GH #108 Phase A) | Fedora MinGW **Qt5** cross toolchain (see below) | **Yes** (with the MinGW Qt5 packages installed) |
| `make package-win-qt5` | Qt5 full-GUI Windows `.zip` (`jnext-<ver>-windows-x64-legacy.zip` in `build/win-qt5-release/`) — **Windows 7 SP1+** (GH #108 Phase A, see below) | Fedora MinGW **Qt5** cross toolchain (see below) | **Yes** (with the MinGW Qt5 packages installed) |
| `make win32-sdl-release` | SDL-only **32-bit** (i686) Windows `jnext.exe` (no Qt) + runtime DLLs in `build/win32-sdl-release/` — **repo-internal validation target, not published** (GH #108 Phase C) | Fedora MinGW **i686** cross toolchain (`mingw32-*`, Qt not needed) | **Yes** (with the mingw32 packages installed) |
| `make package-win32-sdl` | SDL-only **32-bit** Windows `.zip` (`jnext-<ver>-windows-x86-sdl.zip` in `build/win32-sdl-release/`) — Win7-clean by import audit; **repo-internal, not a release artifact** (the published 32-bit leg is i686-Qt5 — see doc/design/WINDOWS-COMPAT-PLAN.md §7) | Fedora MinGW **i686** cross toolchain (`mingw32-*`, Qt not needed) | **Yes** (with the mingw32 packages installed) |
| `make win32-qt5-release` | Qt5 full-GUI **32-bit** (i686) Windows `jnext.exe` + runtime DLLs in `build/win32-qt5-release/` — **Windows 7 SP1+** (GH #108 Phase C) | Fedora MinGW **i686 Qt5** cross toolchain (`mingw32-qt5-*`, see below) | **Yes** (with the mingw32 Qt5 packages installed) |
| `make package-win32-qt5` | Qt5 full-GUI **32-bit** Windows `.zip` (`jnext-<ver>-windows-x86-legacy.zip` in `build/win32-qt5-release/`) — **Windows 7 SP1+**, **published** third Windows leg (GH #108 Phase C, see below) | Fedora MinGW **i686 Qt5** cross toolchain (`mingw32-qt5-*`, see below) | **Yes** (with the mingw32 Qt5 packages installed) |
| `make package-flatpak` | Flatpak bundle (`build/jnext-<ver>-x86_64.flatpak`, built via `build/flatpak-release/`), then `make verify-flatpak-permissions` on it | `flatpak-builder` + `org.kde.Sdk//6.10` + `org.kde.Platform//6.10` | **Yes** (with the KDE runtime + SDK installed, as they are here) |
| `make package-web`     | browser zip (`jnext-<ver>-web.zip` in `build/wasm-core/`): js + wasm, example pages, licence texts; self-verified, never holds a NextZXOS image | Emscripten SDK (provisioned by `test/provision-emsdk.sh`), `zip`, `python3` | **Yes** (the SDK is cached in `~/.cache/jnext/tools`) |
| `make package-macos`   | macOS `.dmg` — a self-contained `jnext.app`, verified with `otool` | a Mac / the GitHub Actions macos runner         | **No** — the target prints a SKIP and exits cleanly on non-Darwin |

`make package-test` (`test/packaging/packaging-test.sh`) runs every package
target above except macOS and asserts each produces a correctly-named artifact
containing the `jnext` binary. A package whose build tool is absent is a SKIP,
and **a SKIP fails the run** (owner, 2026-10-06), locally and in CI alike: install
the tool. The Flatpak BUILD is not a row of this suite (a multi-GB privileged
`org.kde.Sdk` install): the `flatpak` CI job builds and permission-gates the
bundle on every push, `make package-flatpak` does it locally, and `package-test`
keeps only the tool-free `flatpak-manifest` contract. Every
target
that cannot run detects the missing tooling/platform and exits with a clear
message (what to install, or that a Mac/CI runner is required) instead of a
cryptic mid-build failure.

### Shipped binaries are stripped (GH #572)

Every package carries stripped executables and libraries: no symbol table and
no debug sections. `CPACK_STRIP_FILES` strips the rpm and the deb at install
time; the macOS bundle's `install(CODE)` step strips `jnext` before macdeployqt
and the ad-hoc signature; the `package-win*` recipes run the MinGW `strip
--strip-all` over every `.exe` and `.dll` in the staging tree (the Fedora MinGW
`libstdc++-6.dll` alone drops from ~30 MB to ~2.5 MB). The Flatpak and the
browser build were already stripped (flatpak-builder; Emscripten's release
link).

`packaging/verify-stripped.sh <package|dir|binary>` is the check: it unpacks an
`.rpm`, `.deb` or `.zip`, finds the ELF, PE and Mach-O files by their magic
bytes, and fails on a symbol table (a Mach-O executable may keep only
`__mh_execute_header` and the weak definitions dyld coalesces, a dylib its
exported symbols), on debug sections, on a tool that cannot read a binary,
and on a package with no binary in it. `package-rpm`, `package-deb`,
`package-win*` and `verify-macos-dmg` run it on what they produce, the package
rows of `make package-test` run it on each artifact, and
`test/packaging/verify-stripped-test.sh` pins its decisions with stubbed tools.
The build trees (`build/win-release/jnext.exe` and the rest) stay unstripped,
for debugging.

`packaging/verify-linux-metadata.sh <rpm|deb>` checks what GNOME Software and
apt show: the summary and long description (`packaging/assets/description.txt`,
read by CPack for both packages), the rpm licence (the metainfo's SPDX
`project_license`), the rpm's `hicolor-icon-theme` Requires, and that the rpm
owns no directory but `/usr/share/doc/jnext` and `/usr/share/jnext` (the shared
ones are listed in `CPACK_RPM_EXCLUDE_FROM_AUTO_FILELIST_ADDITION`).
`package-rpm`, `package-deb` and the package rows run it;
`test/packaging/linux-metadata-test.sh` pins it with stubbed tools.

### Windows cross-build (Fedora MinGW)

`make package-win` cross-compiles with Fedora's MinGW wrapper `mingw64-cmake`.
(The embedded `nextboot.rom` is generated as a portable C array by
`src/core/embed_rom.cmake`, so there is no objcopy/object-format dependency on
any target.) Install the full toolchain + libraries first:

```sh
sudo dnf install mingw64-gcc mingw64-gcc-c++ mingw64-qt6-qtbase mingw64-qt6-qtsvg \
  mingw64-sdl2-compat mingw64-zlib \
  mingw64-libpng mingw64-winpthreads
```

`mingw64-filesystem` supplies `mingw64-cmake`; the native `qt6-qtbase-devel`
supplies the host `moc`/`rcc`/`uic` used during the cross-build;
`mingw64-qt6-qttools` is optional.

The cross-build produces a **console-subsystem** `jnext.exe` (so `--headless`/
`--version` stdout works). Making it link required a few portability fixes:
`src/core/anon_mem.h` (VirtualAlloc vs `mmap` for the rewind/profiler buffers),
gating Linux-only `sched_getcpu`, `std::filesystem` instead of POSIX `mkdir`,
and linking `Qt6::EntryPointPrivate` on Windows to supply the `WinMain`→`main`
bridge.

**DLL bundling** is handled by `packaging/windows/bundle-dlls.sh`. `jnext.exe`
cannot start on a stock Windows box on its own — it needs the Qt6/SDL2 runtime
DLLs and, critically, the `platforms/qwindows.dll` Qt platform plugin (without
it Qt aborts with "no Qt platform plugin could be initialized"). The script
resolves the transitive DLL closure of the exe and the shipped Qt plugins from
`/usr/x86_64-w64-mingw32/sys-root/mingw/bin` (skipping the DLLs Windows itself
provides), adds the jnext-built `libspdlog.dll`, copies the Qt plugins into
`platforms/`/`styles/`/`imageformats/` with a `qt.conf`, and **fails the build**
if any required non-system DLL is missing. It also handles one runtime-loaded
dependency objdump cannot see: Fedora's `mingw64-sdl2-compat` `SDL2.dll` is a
shim that `LoadLibrary`s `SDL3.dll` at runtime, so `SDL3.dll` is not in any
import table — the script detects the shim and bundles `SDL3.dll` too (without
it the exe dies with "Failed loading SDL3 library"). `win-release` runs it
against `build/win-release/` (exe runnable in place); `package-win` runs it
into a clean, correctly-named staging dir and zips that (not CPack `-G ZIP`,
whose `/usr` install prefix would give a broken `usr/bin/jnext.exe` layout on
Windows).

### The Windows package lineup (GH #108, owner-decided)

**Published** Windows packages: **x64-Qt6** (`package-win`, Windows 10 1703+,
the full-featured default), **x64-Qt5** (`package-win-qt5`, Windows 7 SP1+,
same full GUI + debugger), and **i686-Qt5** (`package-win32-qt5`, Windows 7
SP1+, 32-bit — GH #108 Phase C; same full GUI + debugger, built with the
`mingw32-qt5` cross stack and audited Win7-clean bundle-wide). The
**SDL-only** targets (`package-win-sdl` and the
32-bit `package-win32-sdl`) are **repo-internal validation legs**: they prove
the emulator core + packaging floor independently of Qt and remain buildable
and structurally tested, but they are not part of the published release
lineup.

### SDL-only Windows variant (repo-internal, GH #108)

The regular `package-win` zip has an audited hard **Windows 10 (1703) floor**:
fedora's Qt6Gui.dll statically imports `d3d12.dll` and Qt6Core/qwindows import
several Win10-only kernel32/user32 APIs — none fixable from jnext (evidence
and method: [doc/design/WINDOWS-COMPAT-PLAN.md](../doc/design/WINDOWS-COMPAT-PLAN.md),
re-runnable via `packaging/windows/pe-floor-audit.sh`).

The Qt6 zip itself carries `libcrypto-3-x64.dll` (Qt 6.12's Qt6Core imports it;
its Apache-2.0 licence comes from `license-fallbacks/openssl.txt`); the
SDL-only and Qt5 zips still must not (below).

`make package-win-sdl` builds the same emulator core with the SDL frontend
(`ENABLE_QT_UI=OFF`) and ships it without any Qt DLL. Its audited floor is
**Windows 7 SP1** since GH #108 Phase B replaced the Windows download/hash
path with OS-native WinHTTP + BCrypt and dropped the curl/OpenSSL DLL chain
(whose libcrypto `PathCch` import was the old Win8 blocker).
Trade-off: no menu bar, no preferences dialog, no Qt debugger GUI — CLI and
keyboard shortcuts only. The exe is GUI-subsystem like the Qt one and links
`SDL2::SDL2main` for the `WinMain`→`SDL_main` bridge (Qt's EntryPoint fills
that role in the Qt build). The target refuses to ship a bundle where Qt DLLs
leaked in or SDL2/SDL3 are missing; `make package-test` re-checks the zip
contents.

### Qt5 full-GUI Windows variant (Windows 7 SP1+, GH #108 Phase A)

`make package-win-qt5` ships the **same full Qt GUI + debugger** as
`package-win`, built against **Qt 5.15** (`-DJNEXT_FORCE_QT5=ON` — Qt6 stays
the default everywhere; the option exists only for the legacy Windows legs).
Qt 5.15 predates the D3D12/Win10-DPI imports that give Qt6 its floor, and the
whole bundle audits **Windows 7 SP1-clean** with `pe-floor-audit.sh` (zero
flags; evidence in
[doc/design/WINDOWS-COMPAT-PLAN.md](../doc/design/WINDOWS-COMPAT-PLAN.md) §7
Phase A). The port delta is four `#if QT_VERSION` guard sites plus a Qt5-only
HiDPI opt-in; a `qt5-guard` CI job (`make qt5-guard-build`, native Linux Qt5)
keeps the combination compiling. Extra toolchain on top of the Qt6 list:

```sh
sudo dnf install mingw64-qt5-qtbase mingw64-qt5-qtbase-devel mingw64-qt5-qmake mingw64-qt5-qtsvg
```

(`mingw64-qt5-qtbase` carries the Qt5 DLLs, `Qt5Config.cmake` and
`libqt5main.a`; `mingw64-qt5-qmake` carries the cross `moc`/`rcc`/`uic`
AUTOMOC needs.) The entry point differs from both other legs: fedora's
`Qt5::WinMain` ships bare, so the build adds `QT_NEEDS_QMAIN` (renames
`main`→`qMain` for `libqt5main.a`'s WinMain) and links `mingw32` before it —
the same ordering trick Qt6 encodes in its `EntryPointMinGW32` helper. The
target refuses to ship a bundle where Qt6 DLLs leaked in (that would re-raise
the floor to Windows 10) or Qt5Core/Qt5Svg/qwindows/SDL2/SDL3 are missing;
`make package-test` re-checks the zip contents, including that the exe is a
GUI-subsystem binary and the curl/OpenSSL chain stays absent.

The **32-bit leg** (`make package-win32-qt5`, GH #108 Phase C) is the exact
i686 twin: same CMake options via `mingw32-cmake`, same structural checks,
same Win7 SP1 floor (whole-bundle `pe-floor-audit.sh` exit 0 — evidence in
WINDOWS-COMPAT-PLAN.md §7 Phase C). Its toolchain is the mingw32 mirror:

```sh
sudo dnf install mingw32-gcc mingw32-gcc-c++ mingw32-qt5-qtbase \
  mingw32-qt5-qtbase-devel mingw32-qt5-qmake mingw32-qt5-qtsvg mingw32-sdl2-compat \
  mingw32-zlib mingw32-libpng mingw32-winpthreads
```

(the cross host tools are `i686-w64-mingw32-{moc,rcc,uic}-qt5`; the bundle
carries `libgcc_s_dw2-1.dll` — i686 uses the DWARF-2 unwinder where x64 uses
SEH.)

## Runtime dependencies — how they were derived

Not guessed: `ldd build/gui-release/jnext` was run on this host and the
**direct** (non-transitive) linked libraries were cross-referenced against
the `find_package()` calls in `CMakeLists.txt` / `src/*/CMakeLists.txt`:

| Library     | Where it's required                                             |
|-------------|-------------------------------------------------------------------|
| SDL2        | root `CMakeLists.txt`, `src/platform`, `src/gui`, `src/input`     |
| Qt6 Widgets (pulls Gui, Core) | `src/gui`, `src/debugger` (`ENABLE_QT_UI`/`ENABLE_DEBUGGER`) |
| libcurl     | root `CMakeLists.txt` — SD-card image download (POSIX only; Windows uses OS-native WinHTTP, GH #108) |
| OpenSSL (libcrypto) | root `CMakeLists.txt` — SHA-256 integrity check of the SD image (POSIX only; Windows uses OS-native BCrypt/CNG, GH #108) |
| zlib        | root `CMakeLists.txt` — SZX/RZX compression                      |
| libpng      | `src/platform` — PNG screenshots                                 |

`ffmpeg` is **not** linked — `src/core/video_recorder.cpp` shells out to it
via `system("ffmpeg -version …")` and a piped `ffmpeg -y …` command for the
`--record` feature. It is therefore a `Recommends`/soft dependency in both
the RPM spec and the Debian control file, never a hard `Requires`.

The transitive closure (Qt platform plugins, fontconfig, X11, ICU, etc.) is
left to each packaging format's native dependency resolver — `rpm`'s
auto-`Requires` generator (confirmed via `rpm -qp --requires` on the built
RPM) and Debian's `dpkg-shlibdeps` (`${shlibs:Depends}` in `debian/control`)
— rather than hand-listed, since that closure is Qt-version- and
distro-specific and the tooling gets it right automatically.

## RPM (Fedora)

Support policy (doc/RELEASE-PROTOCOL.md section 4): the two supported Fedora
releases, current and previous (now 44 and 45). `release.yml` builds one CPack
rpm per release, named with its dist tag (`jnext-<ver>-1.fc45.x86_64.rpm`).

`packaging/rpm/jnext.spec` builds from a source tarball via `cmake`. It is a
real, from-source spec (not merely a CPack wrapper), with explicit
`BuildRequires` matching the table above plus `cmake`/`gcc-c++`/`git`, and
validates the desktop file + metainfo at `%install` time.

**Submodule gotcha (found while verifying this spec):** `third_party/spdlog`
is a git submodule; a plain `git archive` tarball of the source tree
contains an *empty* `third_party/spdlog/` directory (a gitlink, no content),
which fails CMake configure with "does not contain a CMakeLists.txt file".
Use `packaging/make-dist-tarball.sh` to produce a correctly-vendored source
tarball (equivalent to `git clone --recursive`) before building the RPM:

```sh
packaging/make-dist-tarball.sh ~/rpmbuild/SOURCES   # writes v<version>.tar.gz
rpmbuild -bb --define "jnext_version $(awk '/^version:/{print $2}' version.yaml)" \
    packaging/rpm/jnext.spec
```

The spec does `%undefine _cmake_shared_libs` before `%cmake`: Fedora's macro
otherwise passes `-DBUILD_SHARED_LIBS=ON`, which builds the bundled spdlog as a
shared library that `jnext` links but the package does not install, so the rpm
would require a `libspdlog.so.1.x` the distro does not ship.

The spec carries no version of its own: `version.yaml` is the single source of
truth, so the version is passed in with `--define jnext_version`, and the spec
refuses to parse without it rather than build a wrong or empty version. Its top
`%changelog` entry is generated from the same value (dated today, or
`SOURCE_DATE_EPOCH` when set), so it always matches `Version:` and a bump never
edits the spec. Release notes are the `ChangeLog` file the package installs.

This was verified end-to-end on this host: `rpmbuild -bb` compiled the full
Qt6 GUI + debugger and produced an installable `jnext` RPM whose
auto-generated `Requires:` matched the table above (Qt6Core/Gui/Widgets,
SDL2, libcurl, libcrypto, libpng, zlib, GL libs, …).

## Debian / Ubuntu

Support policy: the release debs track the two latest Ubuntu LTS releases (now
24.04 and 26.04; doc/RELEASE-PROTOCOL.md section 4). The source package below
also targets Debian Stable + OldStable.

`packaging/debian/` (`control`, `rules`, `changelog.history`, `copyright`,
and `source/format`) is a standard `debhelper-compat (= 13)`, `dh
--buildsystem cmake` source package. Debian tooling expects `debian/` at the
repository root, so copy it there, generate its changelog, and build:

```sh
cp -r packaging/debian debian
bash packaging/gen-debian-changelog.sh > debian/changelog
dpkg-buildpackage -us -uc -b
rm -rf debian   # remove the copy afterwards; keep the tree clean
```

`dpkg-buildpackage` takes the package version from the top changelog entry,
and `version.yaml` is the single source of truth, so that entry is generated at
build time by `gen-debian-changelog.sh` (dated `SOURCE_DATE_EPOCH` when set,
else now) and followed by the committed history in `changelog.history`. A copy,
not a symlink: the generated file must not land in the tracked tree. The
history file is deliberately not called `changelog`, so a `debian/` copied
without the generation step has no changelog and the build stops instead of
packaging a stale version.

`debian/rules` passes `-DENABLE_QT_UI=ON -DENABLE_TESTS=OFF
-DCMAKE_BUILD_TYPE=Release -DJNEXT_WERROR=OFF` to the CMake configure step, matching how the
project actually builds its release binary (`make gui-release`).
`${shlibs:Depends}` in `debian/control` lets `dpkg-shlibdeps` compute the
real runtime dependency list from the built binary at package time.

## Flatpak

`packaging/flatpak/io.github.zxjogv.jnext.yml` targets the **KDE runtime**
(`org.kde.Platform`/`org.kde.Sdk`) rather than `org.freedesktop.Platform`,
because jnext's Qt6 GUI needs `Qt6::Widgets` and the KDE runtime ships a
full Qt6 stack — `org.freedesktop.Platform` would need Qt6 built as an
extra module, which the KDE runtime avoids. **Since GH #57 the manifest builds
nothing from source but jnext itself**: an `sdl2` module used to be pinned here
(tarball URL + `sha256`) because SDL2 was not part of the runtime, but
`org.kde.Platform//6.10` ships `libSDL3.so.0` and `org.kde.Sdk//6.10` ships its
headers and CMake package, so the module was deleted rather than re-pinned —
and with it a recurring bump-the-tarball-and-its-hash maintenance item.

jnext is built from a `git` source (so its own submodules are pulled by
CMakeLists.txt's existing `git submodule update --init --recursive` logic,
same submodule gotcha as the RPM case above — a `git` flatpak source has a
real `.git`, an `archive`/tarball source would not).

The manifest pins `runtime-version: '6.10'` and validates with
`flatpak-builder --show-manifest`. A full `flatpak-builder` run additionally
needs `org.kde.Sdk//6.10` + `org.kde.Platform//6.10` installed (large runtimes)
and the `flathub` remote enabled; they ARE installed on this dev host, so
`make package-flatpak` builds the bundle for real here. On a machine without
them the target says which to install and exits:

```sh
flatpak install flathub org.kde.Sdk//6.10 org.kde.Platform//6.10
make package-flatpak
```

Bump `runtime-version` (here and the CI image tag in
`.github/workflows/flatpak-build.yml`, which must stay in lockstep) when a newer
KDE runtime branch is targeted. That image tag now appears in exactly one place:
`release.yml` and `ci.yml` each call that workflow rather than repeating it.

### Sandbox permissions are a CONTRACT, checked on the built bundle (GH #271)

jnext is a networked application: the SD-card provisioner downloads the
NextZXOS distro zip over HTTPS, and the ESP-01 WiFi emulation opens real
sockets. The manifest shipped without `--share=network` until v1.0.x, which
left the sandbox with no network namespace and therefore no DNS at all — a
Flatpak user got libcurl's "Could not resolve hostname" for a host the same
machine resolved fine one shell out, and ESP-01 could not connect even to an
IP literal ("Network is unreachable").

`packaging/flatpak/verify-permissions.sh` is what stops that recurring. It
reads the **built artifact**, not the manifest: given the `.flatpak` bundle it
installs it into a throwaway `FLATPAK_USER_DIR` and reads the permissions back
with `flatpak info --show-permissions` (it also accepts a flatpak-builder app
directory, a `metadata` file, or an installed app id). A grep of the YAML would
prove only that a string is in a file.

It runs from two places, and both are pinned by
`test/packaging/flatpak-permissions-test.sh`:

* `make package-flatpak` calls `make verify-flatpak-permissions` as the last
  step of its own recipe (the same shape as `package-macos` → `verify-macos-dmg`);
* `.github/workflows/flatpak-build.yml` calls
  `make verify-flatpak-permissions BUNDLE=<bundle>` after the upstream
  flatpak-builder action, because that build deliberately does not go through
  `make package-flatpak` (see that file's header). It is the single definition
  of the CI Flatpak build: the `flatpak` jobs in `release.yml` and `ci.yml` are
  one `uses:` line each, and it also carries a `workflow_dispatch` trigger so
  the build and this gate can be run on demand from the Actions tab. Before
  that, the gate could not be exercised at all without cutting a public release
  — every artifact job in `release.yml` is skipped for a private tag — and
  `ci.yml` held a near-verbatim copy of the job that omitted the gate entirely.

To require a further permission, add its `shared=` token to `REQUIRED_SHARED`
in the script and the matching `finish-arg` to the manifest.

## Windows / macOS

**Windows** is cross-built through the project's own `make package-win` target
— a MinGW cross-build run in a Fedora container — so CI produces byte-for-byte
the same artifact a developer builds locally, with the Qt6/SDL2/SDL3 runtime
DLLs + the `qwindows` plugin bundled by `packaging/windows/bundle-dlls.sh`. The
exact recipe (package list + `make package-win`) has run green on a real
GitHub Actions runner: the v0.98.19 release published
`jnext-0.98.19-windows-x64.zip` from it, and the maintainer confirmed that
executable working on real Windows hardware. Nothing on the Windows BUILD path
is unexercised. The one Windows gap left in the code is a runtime one —
[GH #62](https://github.com/jorgegv/jnext/issues/62) (non-ASCII file paths) —
not packaging. ([GH #56](https://github.com/jorgegv/jnext/issues/56), MP4
recording, is fixed in code since v0.98.80 and open only pending confirmation
on real hardware; an earlier edit of this file listed it as an open code gap,
which was wrong.)

### Code signing (Windows): a settled decision NOT to

The `jnext.exe` in the Windows zip is **unsigned**, and this is a decision, not
an oversight or a to-do — do not re-litigate it as if the packaging were
unfinished, and do not promise code signing in any user-facing document. It is
the same call, on the same reasoning, as the macOS notarisation decision below.

The cost is the reason. Authenticode signing needs a certificate bought from a
commercial certificate authority: an OV certificate is a recurring annual bill,
and an EV certificate — the one that carries SmartScreen reputation from the
first release rather than earning it over time — costs more again and is issued
on a hardware token. On top of that come renewal, per-release signing in CI, and
the certificate plus its password held as CI secrets. For a hobby project that
is a permanent recurring cost and operational burden, and it would not make the
emulator better in any way a user can observe.

The consequence is that Windows SmartScreen warns about an unrecognised
publisher on first launch, and will keep doing so. What the project owes users
instead is instructions that work:
`src/doc/user-guide/02-installing/02-windows.md`
([GH #59](https://github.com/jorgegv/jnext/issues/59)) — the SmartScreen
click-path, unblocking the Mark-of-the-Web on the downloaded zip, or building
from source. **Those routes are derived from documented Windows behaviour, not
from a test on a Windows machine here** — there is none. The maintainer decided
(2026-07-22) to publish them unhedged and let real users report failures, so
this is a closed decision, not an open TODO.

What that buys is a triage rule rather than a task: **a user report IS the
deferred verification**. When one arrives, fix the route in place rather than
adding an untested alternative beside it — the macOS page's one instruction
silently stopped working on macOS 15, which is exactly how
[GH #55](https://github.com/jorgegv/jnext/issues/55) arose. The weakest claim,
and so the first to suspect, is that unblocking the zip *before* extraction
suppresses the prompt for the extracted `jnext.exe`.

**macOS** has no build host in this environment — the `macos` job builds it
natively on `macos-15` through the project's own `make package-macos`
target, so CI runs the same recipe a Mac developer would. There are two
packages, named by architecture so the release assets cannot collide:
`jnext-<ver>-macos-arm64.dmg` (Apple Silicon, Homebrew dependencies) and
`jnext-<ver>-macos-x64.dmg` (Intel, built by the `macos-intel` job on
`macos-15-intel`). Homebrew builds no bottles for Intel Macs any more and a
source build of Qt takes hours, so the Intel build takes its dependencies from
MacPorts' binary archives: `packaging/macos/install-macports.sh` installs a
pinned MacPorts and the ports (`port -b`, archives only: a port whose archive is
not published yet fails in seconds), and `MACPORTS_PREFIX=/opt/local` switches
`complete-closure.sh`, `bundle-licenses.sh` and the unit-test PATH over to it.
With the variable unset everything is Homebrew, as before. Both Intel runner
images are retired in fall 2027; the job is removed then.

The package is a **relocatable `jnext.app`** at the root of the `.dmg`. It has
to be: until v0.98.72 the `.dmg` held a bare executable under `usr/bin`, still
carrying the absolute `/opt/homebrew/...` install names it linked against, and
it aborted in dyld on the first Mac that was not the build machine
([GH #46](https://github.com/jorgegv/jnext/issues/46)). `macdeployqt` now copies
the Qt frameworks, the Cocoa platform plugin and the non-Qt Homebrew dylibs into
`Contents/Frameworks` and rewrites the install names to `@executable_path`.

**That deployment is not trusted — it is checked.**
`packaging/macos/verify-bundle.sh` walks every Mach-O in the bundle with
`otool -L` and fails if anything it **loads** points outside the bundle
(`/opt/homebrew`, `/usr/local`, `/opt/local`, any other absolute path that is
not `/usr/lib` or `/System`). It runs twice: at install/staging time from
`CMakeLists.txt`, and again by `make verify-macos-dmg` against the `.dmg` **as
mounted**, and checks the bundle carries `Contents/Resources/48rom.map`. There is
deliberately no launch smoke test (see the comment on that target). A failure fails the job, so
no `.dmg` is uploaded and the release simply carries no macOS package — the
right outcome when the alternative is one that aborts at launch.

The **minimum macOS** is explicit too. `MACOS_DEPLOYMENT_TARGET` (both builds pass
`15.0`) becomes `CMAKE_OSX_DEPLOYMENT_TARGET` in both PGO trees and
`LSMinimumSystemVersion` in `Info.plist`, and the mounted-`.dmg` run of
`verify-bundle.sh` (given `JNEXT_MACOS_MIN` by `make verify-macos-dmg`) reads the
minimum OS version of every Mach-O (`LC_BUILD_VERSION` `minos`, or
`LC_VERSION_MIN_MACOSX`) and fails on any file that needs a newer macOS, or
whose minimum it cannot read, or if `Info.plist` lacks the matching
`LSMinimumSystemVersion`: dyld refuses a library built for a newer macOS
than the running one, so a dependency bottled for the runner's OS would
otherwise raise the app's floor unnoticed. It always prints the highest minimum
and the file that carries it, set or not. `tools/pgo-build.sh` also runs the
FUSE Z80 suite natively on the macOS PGO build, as it does for Windows under wine.

Two more steps sit between deployment and verification, both learned from real
CI runs rather than guessed:

- **`prune-broken-plugins.sh`** removes Qt plugins that cannot load. macdeployqt
  deploys every plugin of the modules it finds, and on Homebrew's *split* Qt
  (separate `qtbase`/`qtsvg`/`qtdeclarative` prefixes) it cannot always resolve
  those plugins' own frameworks — it logs `Cannot resolve rpath
  "@rpath/QtSvg.framework/..."` and **exits 0 anyway**, leaving the plugin in the
  bundle with its framework absent. jnext needs none of those plugins (it links
  QtSvg itself, for the toolbar icons: a direct dependency of the executable,
  deployed and checked like any other library), and a plugin that
  cannot load is strictly worse than an absent one. The rule is generic (remove
  anything with an unresolvable reference) so it survives Qt reshuffling its
  modules; `platforms/libqcocoa.dylib` is exempt and **fails the build** instead
  — an .app with no platform plugin has no GUI at all.
- **Ad-hoc code signing.** Every `install_name_tool` rewrite macdeployqt performs
  invalidates the signature of the file it edits, and on Apple Silicon the kernel
  refuses to map invalidly-signed pages, killing the app at launch. This is Qt's
  own [QTBUG-138019](https://bugreports.qt.io/browse/QTBUG-138019); their CMake
  deploy API was fixed by always passing `-codesign=`, which raw macdeployqt does
  not. `verify-bundle.sh` then re-checks the signature with
  `codesign --verify --deep --strict`, because nothing else can see this: a
  `--version` launch returns before Qt loads its Cocoa plugin, so the rewritten
  plugins are never exercised until a user double-clicks.

### Notarisation: a settled decision NOT to

The `.dmg` is **ad-hoc signed and deliberately not notarised**. This is a
decision, not an oversight or a to-do — do not re-litigate it as if the
packaging were unfinished, and do not promise notarisation in any user-facing
document.

The cost is the reason. Notarisation needs a paid Apple Developer Program
membership (USD 99/year at the time of writing), which is the only way to get
the Developer ID certificate it requires; then per-release `notarytool submit`
+ `stapler staple`, hardened-runtime re-signing (ad-hoc signing is not
accepted), annual certificate renewal, and the certificate + its password held
as CI secrets. For a hobby project that is a recurring bill and a permanent
operational burden, and it would not make the emulator better in any way a user
can observe.

The consequence, measured by an external tester on macOS 26.5.2 arm64
([GH #46](https://github.com/jorgegv/jnext/issues/46)): `spctl -a` rejects the
app, `stapler validate` finds no ticket, the quarantined `.dmg` is refused on
double-click, and `open` returns LaunchServices error -128. All expected. What
the project owes users instead is instructions that work, which is
`src/doc/user-guide/02-installing/03-macos.md`
([GH #55](https://github.com/jorgegv/jnext/issues/55)) — System Settings →
Privacy & Security → **Open Anyway**, `xattr -dr com.apple.quarantine`, or
building from source. **Gatekeeper's behaviour changes between major macOS
releases** — the Control-click → Open route that page used to give stopped
working on macOS 15 — so that page needs re-checking on real hardware when a
new major macOS ships. Nothing in the packaging changes when it does.

A copied library's own install name (`LC_ID_DYLIB`, read with `otool -D`) is
reported but does **not** fail the build: macdeployqt leaves some frameworks
with their original absolute id, and dyld resolves every load from the
*referring* binary's `LC_LOAD_DYLIB`, never from the loaded file's id — so it
cannot break the shipped app. Note the id is indistinguishable from a
dependency in `otool -L` output, and for an *executable* the corresponding line
is a genuine dependency; reading it from `otool -D` instead is what keeps the
main binary — the one that carried this bug — fully checked.

The gate's own decision logic is tested on Linux against stubbed `otool`/`file`
(`test/packaging/verify-bundle-test.sh`, run by `make package-test`), because
the thing it guards cannot be built here.

## CI: `.github/workflows/release.yml`

One tag-triggered workflow — a `gate` job reads `releases.yaml` (from the tag's
own commit) and only lets the build + publish run for **listed** tags. See
[doc/RELEASE-PROTOCOL.md](../doc/RELEASE-PROTOCOL.md) for the full gated-release
policy. **Every artifact job is blocking** — as of 2026-08-02 no job in
`release.yml` carries `continue-on-error`, so a packaging failure on any
platform withholds the whole release rather than silently omitting that one
artifact (issue #61 for `macos`, v0.99.110 for `flatpak`). The per-OS build
jobs, when they run:

| Job       | Runner                        | Build                                                 | Package(s)                     | Verified locally? |
|-----------|-------------------------------|-------------------------------------------------------|--------------------------------|--------------------|
| `deb`     | `ubuntu-latest` + `ubuntu:24.04`/`ubuntu:26.04` (matrix) | `make package-deb` (in each pinned container) | 2× DEB (`build/deb-release/`), one per LTS, named `jnext_<ver>_ubuntu<rel>_amd64.deb` | Yes — both built + `apt install`ed in their own containers; the 24.04 deps carry the t64 names, 26.04's differ |
| `rpm`     | `ubuntu-latest` + `fedora:44`/`fedora:45` (matrix) | `make package-rpm` (in each pinned container) | 2× RPM (`build/rpm-release/`), one per supported Fedora, named `jnext-<ver>-1.fc<N>.x86_64.rpm` | Yes — built in a `fedora:44` container; deps are Fedora-native (`libcurl.so.4()(64bit)`, not the Ubuntu `CURL_OPENSSL_4` node). The dist-tagged name was checked on Fedora 45 (full build) and in a `fedora:44` container (CPack probe) |
| `src`     | `ubuntu-latest`               | `make package-src` (submodule-aware)                 | `jnext-<ver>-src.zip`          | Yes |
| `windows` | `ubuntu-latest` + `fedora:45` | `make package-win` + `package-win-qt5` + `package-win32-qt5` (MinGW cross-builds + DLL bundling) | 3× ZIP (`build/win-release/`, `build/win-qt5-release/`, `build/win32-qt5-release/`) | Yes — all three built here; the x64-Qt6 zip ran green on a real runner and shipped in v0.98.19, confirmed working on Windows hardware; both Qt5 zips confirmed by a tester on real Windows 8.1 (GH #108) |
| `flatpak` | `ubuntu-latest` + KDE 6.10     | one `uses:` line calling `.github/workflows/flatpak-build.yml`: `flatpak-builder` (org.kde.Sdk//6.10), then `make verify-flatpak-permissions` on the bundle | `.flatpak` bundle              | Yes — built here against the installed `org.kde.Sdk//6.10`, then installed from the bundle and run; its sandbox permissions are asserted in-job by `verify-permissions.sh` (GH #271). *Blocking since v0.99.110.* |
| `macos`   | `macos-15`                    | `make package-macos` (Homebrew + CPack + `macdeployqt`, `MACOS_DEPLOYMENT_TARGET=15.0`) | DragNDrop `jnext-<ver>-macos-arm64.dmg` (`build/mac-release/`) | No — no macOS runner locally; the bundle's self-containment is asserted in-job by `verify-bundle.sh`. *Blocking since issue #61.* |
| `macos-intel` | `macos-15-intel`          | `make package-macos` (MacPorts via `install-macports.sh`, `MACPORTS_PREFIX=/opt/local`, `MACOS_DEPLOYMENT_TARGET=15.0`) | DragNDrop `jnext-<ver>-macos-x64.dmg` (`build/mac-release/`) | No — no Intel Mac locally; same in-job gates, plus the minimum-macOS gate. Blocking: in `publish`'s `needs:`. |

This workflow is separate from `ci.yml` (which runs the test suite on push/PR).
`release.yml` does not run tests — it builds packages and, for tags listed in
`releases.yaml`, publishes them as a GitHub Release.
