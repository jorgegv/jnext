# dezogif_ng WiFi ROM (test fixture)

`enNextMf-wifi.rom` is the WiFi build of the dezogif_ng debug stub: the 8 KB
Multiface ROM a real ZX Spectrum Next runs, entered with the NMI button, to be
debugged over WiFi (DZRP over TCP port 11000). jnext's regression row
`remote-dezogif-wifi-func` runs it inside an emulated Next. It is not built
into or linked into any jnext binary and is in no binary package; the source tarball
(`make package-src`, a `git archive`) carries it with its LICENSE and NOTICE.

## Licence

MIT, under dezogif_ng's own `LICENSE` and `NOTICE` in this directory, copied
byte for byte from the commit below. They must travel with the ROM. The ROM is
not relicensed (MIT is compatible with jnext's GPLv3).

## Provenance

| | |
|---|---|
| Repository | <https://github.com/jorgegv/dezogif_ng> |
| Commit | `2b19ddbeeed5e29e658d3dcc45f89745a474805b` ("bump: 00.27", origin/main on 2026-11-29; MIT since `4f988b9`) |
| Build | 00.27, WiFi transport, magic `DeZoGiFnG_WIFI_0027`, `dezogif v2.2.1`, DZRP 2.1.0 |
| sha256 | `7956351a37b6fff2458d19bff193d9a4c3930a322bf328f88df4fb4662ca68d5` |
| Size | 8192 bytes |

Publishing: the owner approved committing this ROM, with dezogif_ng's `LICENSE` and
`NOTICE` copied verbatim beside it, on 2026-11-29.

This is the build the owner's Next (issue 4 board) runs; see
`doc/testing/REMOTE-TARGET-VALIDATION.md`.

## Reproducing it

The build time is stamped into the ROM, so it has to be pinned. `1795972356` is that
commit's committer timestamp (2026-11-29 18:12:36 +0100):

```
git checkout 2b19ddbeeed5e29e658d3dcc45f89745a474805b
make TRANSPORT=wifi BUILD_TIME=1795972356 mf-rom
sha256sum build/enNextMf-wifi.rom
```

With SjASMPlus v1.23.1 this gives the sha256 above (built twice on 2026-11-29 in a
fresh clone, same sha256 both times). `SHA256SUMS` lists `LICENSE`, `NOTICE` and the ROM; the row
verifies it (`sha256sum -c --strict`) before booting anything.

## deploy/: the card files of the set-up procedure

`deploy/` holds the files of the user guide's "Setting up a real Next" step 3 that the pictures of that page need,
built from the SAME commit and build time as the ROM above (`make BUILD_TIME=1795972356 mfinstall`, z88dk
v23854-4d530b6eb7-20251005 for the two NextZXOS tools; sjasmplus 1.23.1 for the ROM):

| File | What |
|---|---|
| `deploy/dot/mfinstall` | the `.mfinstall` dot command |
| `deploy/mfselect/mfselect.nex` | the mfselect menu program |
| `deploy/mfselect/dezowifi.sum` | the checksum of the WiFi ROM above (the tools refuse a ROM whose `.sum` does not match) |
| `deploy/mfselect/mfinstall.yml` | `.mfinstall`'s default configuration (`wifi`) |

`dezowifi.rom` is not duplicated: it is `enNextMf-wifi.rom` above (sha256 `7956351a...`, which the build above gives
byte for byte), put on the card as `/mfselect/dezowifi.rom`. The serial (UART) ROM and its `.sum` are not here: nothing
reads them. The files are dezogif_ng's own MIT code under the `LICENSE` and `NOTICE` of this directory; the two
NextZXOS tools are built with z88dk, whose licence (Clarified Artistic License, section 6) leaves the output of its
programs to whoever generated them. `deploy/SHA256SUMS` lists the four files; `tools/docshot/real-next-shots.sh`
verifies it (`sha256sum -c --strict`) before it boots anything.

`make docs-screenshots-real-next` puts them on a scratch copy of the test-suite card and runs the whole procedure
in an emulated Next to take the pictures of that page.

## Updating it

A deliberate fixture change: a new build number and commit, the new `LICENSE`
and `NOTICE` copied, `SHA256SUMS` regenerated, the row's expected identity
strings, and a new record on a real Next
(`doc/testing/REMOTE-TARGET-VALIDATION.md`). Rebuild `deploy/` from the same commit, regenerate
its `SHA256SUMS`, re-run `make docs-screenshots-real-next` and commit the images: four of them show the build number.

## Never put here

A SD-card image, a NextZXOS file, any Sinclair or Amstrad ROM, or any other
ROM. The row's card is the harness's private copy of the test-suite master,
made at run time.
