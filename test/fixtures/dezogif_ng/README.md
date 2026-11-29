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
| Commit | `eb585244a19bd9693486ada82014d47886d4f53d` (the CHANGELOG commit that records the MIT relicensing of `4f988b9`) |
| Build | 00.26, WiFi transport, magic `DeZoGiFnG_WIFI_0026`, `dezogif v2.2.1`, DZRP 2.1.0 |
| sha256 | `d79d39b856f50108085fa49bb9332a73b694ecb84ee500742965c36e79acd838` |
| Size | 8192 bytes |

Publishing: the owner approved committing this ROM, with dezogif_ng's `LICENSE` and
`NOTICE` copied verbatim beside it, on 2026-11-29.

This is the build the owner's Next (issue 4 board) runs; see
`doc/testing/REMOTE-TARGET-VALIDATION.md`.

## Reproducing it

The build time is stamped into the ROM, so it has to be pinned:

```
git checkout eb585244a19bd9693486ada82014d47886d4f53d
make TRANSPORT=wifi BUILD_TIME=1786817488 mf-rom
sha256sum build/enNextMf-wifi.rom
```

With SjASMPlus v1.23.1 this gives the sha256 above (checked on 2026-11-29 in a
fresh clone). `SHA256SUMS` lists `LICENSE`, `NOTICE` and the ROM; the row
verifies it (`sha256sum -c --strict`) before booting anything.

## Updating it

A deliberate fixture change: a new build number and commit, the new `LICENSE`
and `NOTICE` copied, `SHA256SUMS` regenerated, the row's expected identity
strings, and a new record on a real Next
(`doc/testing/REMOTE-TARGET-VALIDATION.md`).

## Never put here

A SD-card image, a NextZXOS file, any Sinclair or Amstrad ROM, or any other
ROM. The row's card is the harness's private copy of the test-suite master,
made at run time.
