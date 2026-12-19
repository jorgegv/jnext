#!/usr/bin/env bash
# Self-test for the unit-test harness (test/run-unit-tests.sh).
#
# The harness is load-bearing for every number this project quotes. It shipped
# once with a bug that only appeared when a suite FAILED — the normal failure
# path — because it had been verified only against suites that pass. `set -e`
# killed the runner subshell before it recorded the exit code, and the aggregator
# then aborted, dropping every suite after the failing one. A harness that
# under-reports precisely when something is wrong is worse than no harness.
#
# So: each fault is injected against stub suites in a throwaway build dir, and
# the refusal is asserted. A guard that cannot be shown to fire is not a guard.
#
# Usage: bash test/harness-selftest.sh

set -uo pipefail

PROJECT_DIR="$(cd "$(dirname "$0")/.." && pwd)"
HARNESS="$PROJECT_DIR/test/run-unit-tests.sh"
export LC_ALL=C
# The candidate-card seams belong to the run that sets them (HS-171 sets them itself):
# inherited from the regression run that executes this self-test, they would turn
# every nested regression.sh below into a refusal or a run on another card.
unset JNEXT_REGRESSION_SD_STATE_DIR JNEXT_REGRESSION_SHOTS_DIR

pass=0; fail=0; total=0

# The pinned denominator (GH #79): without it, deleting a check here shrinks
# the declared and the reported side in lockstep — the exact silent-truncation
# move the harnesses this file guards were built to forbid. Adding or removing
# a check MUST update this number, deliberately.
EXPECTED_TOTAL=524  # 522 -> 524: HS-81c..d (the sjasmplus provisioner: a set-but-unusable SJASMPLUS exits 2 naming it; a wrong sha256 is refused and installs nothing; GH #630).  # 521 -> 522: HS-57d (a forbidden include in debug/target.h fails the include-graph lint and names it; GH #513).  # 520 -> 521: HS-208 (the SD master gate's distribution fetch is hermetic under the self-test seams).  # 519 -> 520: HS-207 (an inherited JNEXT does not reach the mutant-test stubs; GH #585).  # 513 -> 519: HS-206a..f (GH #579: the default card's names have one definition, the shell resolver follows the product's rule, a master with the old name or both is current, a replaced master loses both names' files).  # 510 -> 513: HS-204n..p (the SD master is provisioned by the script after the name checks; a harness that is refused at run time or dies of a signal or timeout is NO VERDICT; GH #585 review). HS-204d now pins that the unknown row is named twice.  # 497 -> 510: HS-204a..m (make mutant-test: names checked before any build, an empty or unknown suite or row is a banner-bearing exit 2, only the named suites are built and run, a kill stops the run, a build failure is no verdict; run-unit-tests.sh --only needs only the named suites built, --check; GH #585).  # 496 -> 497: HS-203c (the sdcard-provision row carries jnext's reason; GH #580 review).  # 494 -> 496: HS-203a..b (a failed SD derive prints jnext's own reason, in the gate and in pgo-train; GH #580).  # 493 -> 494: HS-202e (a limit above this shell's own hard limit is a refusal; GH #565 review).  # 489 -> 493: HS-202a..d (JNEXT_SUITE_VMEM_KB caps each suite's address space and nothing else; a non-number, zero, or a JNEXT_TEST_RUNNER beside it is a refusal; GH #565).  # 488 -> 489: HS-194m (a failing make named by a FULL plan fails the dispatch; GH #564).  # 487 -> 488: HS-194l (a FULL plan runs the make targets it names; GH #564).  # 484 -> 487: HS-200a..b (no suite or row reaches the developer's display), HS-201 (an --only run keeps a full run's summary and logs; GH #555 review).  # 482 -> 484: HS-199a..b (pgo-train and minimal-card-test with the seam unset; GH #555 review).  # 477 -> 482: HS-195..197 (the suites boot their own test master under ~/.jnext/sdcard/test-suite, never the user's card; GH #555), HS-198a..b (the user-card lint is preflight row 8).  # 476 -> 477: HS-194k (no MISS question outside the Linux Qt tree; round 3, GH #547). HS-194i also fails unit-test of a FULL plan, docs-check, a make target and regression-rows.  # 473 -> 476: HS-194g (rewritten: the full and docs dispatch), HS-194h..j (the subset dispatch in order, a failing step fails the target, the recipe hands over the plan). 471 -> 473: HS-194f..g (a failing suite under --only fails the subset run); HS-194d..e now test the stateless MISS (review round 1, GH #547).  # 465 -> 471: HS-194a..c, HS-194c2, HS-194d..e (run-unit-tests.sh --only: an undeclared name refused, the whole-manifest checks kept, the subset is labelled and pins its counts; the TEST-AFFECTED MISS line; GH #547).  # 464 -> 465: HS-193 (traceability-check lists sdcard-image as a prerequisite; GH #547).  # 453 -> 464: HS-192a..k (the browser specs' parallel runner: overlap at JOBS=2 and not at 1, a wrong row count, no Total line, a non-zero exit, a TERM-ignoring spec killed, :serial last and alone, bad JOBS refused, the shared fixtures read-only on the scratch root too, a writer caught by the fingerprint alone on any uid, a Failed or a Skipped count with exit 0 fails the run; GH #547). The generator rows are SELF-242..245 in test/traceability-citations-selftest.pl, run by `make traceability-selftest` inside `make unit-test`.  # (unchanged: HS-89 scanned-file pin 11 -> 12, fast-boot-hide-func.sh drives xdotool under xvfb-run -noreset; GH #544).  # (unchanged: HS-89 scanned-file pin 10 -> 11, fast-boot-func.sh drives xdotool under xvfb-run -noreset; GH #499).  # 450 -> 453: HS-04a..c (a suite SIGKILLed before its bound is KILLED, not TIMED OUT; a TERM-ignoring hang KILLed at its bound is still TIMED OUT).  # 442 -> 450 (merge of main v1.2.44): epic 442 + main +8 since the last merge (396 -> 404); recounted from the file.  # 438 -> 442 (merge of main v1.2.41): epic 438 + main +4 since the last merge (392 -> 396, HS-184a..d); recounted from the file.  # 436 -> 438: HS-189a..b (the WebAssembly sdcard-provision row: the default card takes the pinned commit frame without a probe; a candidate card is refused). The epic's bench rows were renumbered HS-171a..b -> HS-190a..b, HS-172a..c -> HS-185a..c, HS-173 -> HS-186, HS-174 -> HS-187, HS-175 -> HS-188 (they collided with main's IDs); histories below use the old numbers for those rows.  # 392 -> 436 (merge of main v1.2.39 into the epic): base 324, main +68, epic +44; recounted from the file.  # 367 -> 368: HS-185c (a zombie reads as gone: PID 1 of the CI container never reaps; CI 42712797516).  # 366 -> 367: HS-188 (no bare background child in a script that holds the bench lock).  # 365 -> 366: HS-187 (the bench lock descriptor does not leak into children).  # 362 -> 365: HS-185a..b (run-bounded.sh delivers INT and TERM to the bench driver) and HS-186 (one host-wide bench lock).  # 360 -> 362: HS-190a..b (bench.sh runs under a private JNEXT_CONFIG_DIR after one unmeasured priming run; GH #468).  # 358 -> 360: HS-170a..b (the bare in-place sed lint is wired into the preflight as row 7; macOS CI), merged from main onto the epic's 358 (recounted: base 314, main 324 = +10, epic 350 = +36).  # 350 -> 358: the main side, merged onto the epic's 350 (recounted from the file): 321 -> 322: HS-169 (the scratch HOME carries the git config, so a preflight lint still runs in a checkout owned by another uid, as in CI).  314 -> 321: HS-167, HS-168a..f (the self-test runs in a scratch HOME and never reaches the real ~/.jnext, and a guard that the real SD master is unchanged; owner decision 2026-11-07).  # 344 -> 350: HS-164a..d (GH #460: no run's cleanup removes the shared ~/.jnext/runs, so no concurrent run's mkdir under it can lose; unit and regression harness, another run's directory present or the parent empty) and HS-165a..b (a unit run that cannot make its private SD clone refuses to run instead of reading the shared master; owner decision 2026-11-07). 343 -> 344: HS-166n (screenshots.sh calls shot_wall_bound). 339 -> 343: HS-166j..m (the wasm run settings: SHOT_WALL_FACTOR and JNEXT_NATIVE plumbing, the wall-bound formula). 330 -> 339: HS-166a..i (GH #461: the emscripten platform run, its opt-in os= grammar and pin, the .js + .wasm binary check, node-run.sh --jnext). 315 -> 330: HS-162a..j (GH #460: the emscripten target OS, `# os: native`, the emulator-led add_test() and NAME.js + NAME.wasm) and HS-163a..e (test/node-run.sh) added. 312 -> 315: HS-160a..b, HS-161 added (GH #463: the Playwright provisioner refuses a wrong sha256 on each of its two pins and re-resolves under its lock). 311 -> 312: HS-159 added (GH #459 review: the emsdk provisioner re-resolves under its lock). 308 -> 311: HS-158a..c added (GH #459: the emsdk provisioner refuses a wrong sha256 on each of its three pins). 300 -> 308: HS-157a..h added (GH #443: a row name neither manifest declares, or an empty one, is a harness fault in every mode). 298 -> 300: HS-100, HS-101 added (GH #389: the skoolkit and Ghidra provisioners refuse a wrong sha256 and install nothing). 243 -> 298: HS-102..156 added (the developer-guide cite check, GH #430). 235 -> 243: HS-99a..t added (GH #383: D-Bus isolation, stall watchdog, per-thread capture, self-check) and 12 HS-98 rows retired (a, e, f, g, p, q, r, s, t, u, v, w). a/f/g/p/r/t pinned the TERM-time capture and its budget, which the watchdog removed; e/q (a winedbg that never answers) became HS-99s; s/w (INT forwarded, status 8) became HS-99o; u (a dead stderr must not kill the runner) became HS-99p, now on the USR1 announcement; v (the exit status through the handler's forks) pinned a fork the TERM handler no longer makes. HS-98b/c/d/h/i/j/k/l/m/n/o/x/y/z (the wine stall capture, GH #383), HS-97a..h (the ASCII-text lint, GH #382), HS-95f..i (the wine desktop keeper, GH #329), HS-96a..d (the detach lint, GH #328), HS-95a..e (the platform run's end-to-end accounting), HS-94g..i (stdin, DISPLAY) + HS-90a..e, HS-91a..g, HS-92a..b, HS-93a..d, HS-94a..f (GH #319: --platform, os= tags, per-OS pins, the wine runner; 24 rows) + 75 + HS-89 (xdotool Xvfb -noreset, GH #318) + HS-82..88d (19 rows: the target OS, `# os:`, .exe/runner, userland preflight, job cap; GH #214) + HS-81a..b + HS-78, HS-79, HS-80a..h (tool-missing / version-gap FAIL pins) + HS-76a..b + HS-77a..d (a SKIP fails the run, 2026-10-06) + HS-68a..e (the sourced-row counter guard) + HS-69a..o, HS-70a..e, HS-71a..p, HS-72, HS-73, HS-74a..c, HS-75a..b (GH #295)  # 379 -> 392 (merge of main v1.2.36): main's +13 since v1.2.35 (330 -> 343, below) added to this branch's +49 over main (330 -> 379).  # 341 -> 343: HS-183a..b (the self-check decoy is pinned: its record from the stub, and the no-decoy fault; review H1, GH #487).  # 338 -> 341: HS-182a..j added (the capture of a 32-bit exe: the exe found by a per-runner marker, a debugger-free stack helper, a self-check with a decoy and a survival clause, wine 11.20 measurements; GH #487) and HS-98c, HS-98d, HS-98j, HS-98k, HS-98m, HS-98x, HS-99j retired: they pinned the exact command-line / name-only process match and the winedbg attach session, which are gone. Real winedbg prints NO command line under a process, so the exact match never fired on real wine (the stub printed lines real winedbg does not), and its attach kills a 32-bit process; HS-182c/d replace them. HS-99s keeps the listing half, HS-182j the helper half.  # 333 -> 338: HS-180d..e (the PE check, its two sub-conditions apart) and HS-181a..c (an unpacked package gets no MinGW sysroot on its wine PATH, decided by wine-run.sh --jnext from the absent CMakeCache.txt; GH #487).  # 330 -> 333: HS-180a..c (a cache-less dir, an unpacked Windows package, takes its target OS from its jnext.exe PE header and is refused otherwise; GH #487).  # 377 -> 379: HS-177c (the next run after a distribution re-derive touches nothing), HS-178 (an unreadable kDistroUrl is a FAIL).  # 375 -> 377: HS-177a..b (the default master of another distribution is replaced).  # 374 -> 375: HS-176 (pgo-train honours the candidate-card override).  # 373 -> 374: HS-175d (sd_card_sidecars: a row's own copy of the clone gets the sidecars).  # 370 -> 373: HS-175a..c (the run's SD clone carries .distro and a declined sidecar for the default distribution, so a GUI row never meets the upgrade offer).  # 367 -> 370: HS-174a..c (the legacy name for a raw with no .distro; the seam's offline derive names the raw's own distribution; a .distro that is not a file name is not a verified raw).  # 361 -> 367: main's HS-69p..u (bound= tag) merged with this branch's +HS-171/172/173 rows.  # 328 -> 330: HS-69t (a killed tagged row names its own bound), HS-69u (the real conf's bound= tag reaches the driver's array and exceeds the row's inner bound).  # 324 -> 328: HS-69p, HS-69q..s (a row's bound= tag overrides the driver's kill bound; the tag parser refuses a malformed or doubled one).  # 358 -> 361: HS-173a..c (menu_index on synthetic menu files).  # 344 -> 358: HS-172a..k (the boot-ready helper: @bf expansion with the measured shift, shift 0 byte-identical, K, a malformed or unmeasurable shift is a fault, the default master pins its commit frame, bf_jds).  # 342 -> 344: HS-171s..t (the seam gate keeps a witnessed card with a missing or wrong recipe sidecar; a raw with a mismatching sidecar is not verified).  # 332 -> 342: HS-171i..r (a candidate card is never deleted or replaced by a download; ".." and "//" "/./" path refusals; the kept-PNG directory is created by the driver; the two leak guards).  # 324 -> 332: HS-171a..h (the candidate-card seams JNEXT_REGRESSION_SD_STATE_DIR and JNEXT_REGRESSION_SHOTS_DIR: refusals, the master in the seam dir, kept failing screenshots).  # 322 -> 324: HS-170a..b (the bare in-place sed lint is wired into the preflight as row 7; macOS CI).  # 321 -> 322: HS-169 (the scratch HOME carries the git config, so a preflight lint still runs in a checkout owned by another uid, as in CI).  # 314 -> 321: HS-167, HS-168a..f (the self-test runs in a scratch HOME and never reaches the real ~/.jnext, and a guard that the real SD master is unchanged; owner decision 2026-11-07).  # 308 -> 314: HS-164a..d (GH #460: no run's cleanup removes the shared ~/.jnext/runs, so no concurrent run's mkdir under it can lose; unit and regression harness, another run's directory present or the parent empty) and HS-165a..b (a unit run that cannot make its private SD clone refuses to run instead of reading the shared master; owner decision 2026-11-07).  # 300 -> 308: HS-157a..h added (GH #443: a row name neither manifest declares, or an empty one, is a harness fault in every mode). 298 -> 300: HS-100, HS-101 added (GH #389: the skoolkit and Ghidra provisioners refuse a wrong sha256 and install nothing). 243 -> 298: HS-102..156 added (the developer-guide cite check, GH #430). 235 -> 243: HS-99a..t added (GH #383: D-Bus isolation, stall watchdog, per-thread capture, self-check) and 12 HS-98 rows retired (a, e, f, g, p, q, r, s, t, u, v, w). a/f/g/p/r/t pinned the TERM-time capture and its budget, which the watchdog removed; e/q (a winedbg that never answers) became HS-99s; s/w (INT forwarded, status 8) became HS-99o; u (a dead stderr must not kill the runner) became HS-99p, now on the USR1 announcement; v (the exit status through the handler's forks) pinned a fork the TERM handler no longer makes. HS-98b/c/d/h/i/j/k/l/m/n/o/x/y/z (the wine stall capture, GH #383), HS-97a..h (the ASCII-text lint, GH #382), HS-95f..i (the wine desktop keeper, GH #329), HS-96a..d (the detach lint, GH #328), HS-95a..e (the platform run's end-to-end accounting), HS-94g..i (stdin, DISPLAY) + HS-90a..e, HS-91a..g, HS-92a..b, HS-93a..d, HS-94a..f (GH #319: --platform, os= tags, per-OS pins, the wine runner; 24 rows) + 75 + HS-89 (xdotool Xvfb -noreset, GH #318) + HS-82..88d (19 rows: the target OS, `# os:`, .exe/runner, userland preflight, job cap; GH #214) + HS-81a..b + HS-78, HS-79, HS-80a..h (tool-missing / version-gap FAIL pins) + HS-76a..b + HS-77a..d (a SKIP fails the run, 2026-10-06) + HS-68a..e (the sourced-row counter guard) + HS-69a..o, HS-70a..e, HS-71a..p, HS-72, HS-73, HS-74a..c, HS-75a..b (GH #295)  # 392 -> 396: HS-184a..d (a sed block closed without ';' fails the preflight sed lint, with its control; a clone without distribution sidecars fails sdcard-provision, with its control; macOS CI run 43653903261, GH #476).  # 379 -> 392 (merge of main v1.2.36): main's +13 since v1.2.35 (330 -> 343, below) added to this branch's +49 over main (330 -> 379).  # 341 -> 343: HS-183a..b (the self-check decoy is pinned: its record from the stub, and the no-decoy fault; review H1, GH #487).  # 338 -> 341: HS-182a..j added (the capture of a 32-bit exe: the exe found by a per-runner marker, a debugger-free stack helper, a self-check with a decoy and a survival clause, wine 11.20 measurements; GH #487) and HS-98c, HS-98d, HS-98j, HS-98k, HS-98m, HS-98x, HS-99j retired: they pinned the exact command-line / name-only process match and the winedbg attach session, which are gone. Real winedbg prints NO command line under a process, so the exact match never fired on real wine (the stub printed lines real winedbg does not), and its attach kills a 32-bit process; HS-182c/d replace them. HS-99s keeps the listing half, HS-182j the helper half.  # 333 -> 338: HS-180d..e (the PE check, its two sub-conditions apart) and HS-181a..c (an unpacked package gets no MinGW sysroot on its wine PATH, decided by wine-run.sh --jnext from the absent CMakeCache.txt; GH #487).  # 330 -> 333: HS-180a..c (a cache-less dir, an unpacked Windows package, takes its target OS from its jnext.exe PE header and is refused otherwise; GH #487).  # 377 -> 379: HS-177c (the next run after a distribution re-derive touches nothing), HS-178 (an unreadable kDistroUrl is a FAIL).  # 375 -> 377: HS-177a..b (the default master of another distribution is replaced).  # 374 -> 375: HS-176 (pgo-train honours the candidate-card override).  # 373 -> 374: HS-175d (sd_card_sidecars: a row's own copy of the clone gets the sidecars).  # 370 -> 373: HS-175a..c (the run's SD clone carries .distro and a declined sidecar for the default distribution, so a GUI row never meets the upgrade offer).  # 367 -> 370: HS-174a..c (the legacy name for a raw with no .distro; the seam's offline derive names the raw's own distribution; a .distro that is not a file name is not a verified raw).  # 361 -> 367: main's HS-69p..u (bound= tag) merged with this branch's +HS-171/172/173 rows.  # 328 -> 330: HS-69t (a killed tagged row names its own bound), HS-69u (the real conf's bound= tag reaches the driver's array and exceeds the row's inner bound).  # 324 -> 328: HS-69p, HS-69q..s (a row's bound= tag overrides the driver's kill bound; the tag parser refuses a malformed or doubled one).  # 358 -> 361: HS-173a..c (menu_index on synthetic menu files).  # 344 -> 358: HS-172a..k (the boot-ready helper: @bf expansion with the measured shift, shift 0 byte-identical, K, a malformed or unmeasurable shift is a fault, the default master pins its commit frame, bf_jds).  # 342 -> 344: HS-171s..t (the seam gate keeps a witnessed card with a missing or wrong recipe sidecar; a raw with a mismatching sidecar is not verified).  # 332 -> 342: HS-171i..r (a candidate card is never deleted or replaced by a download; ".." and "//" "/./" path refusals; the kept-PNG directory is created by the driver; the two leak guards).  # 324 -> 332: HS-171a..h (the candidate-card seams JNEXT_REGRESSION_SD_STATE_DIR and JNEXT_REGRESSION_SHOTS_DIR: refusals, the master in the seam dir, kept failing screenshots).  # 322 -> 324: HS-170a..b (the bare in-place sed lint is wired into the preflight as row 7; macOS CI).  # 321 -> 322: HS-169 (the scratch HOME carries the git config, so a preflight lint still runs in a checkout owned by another uid, as in CI).  # 314 -> 321: HS-167, HS-168a..f (the self-test runs in a scratch HOME and never reaches the real ~/.jnext, and a guard that the real SD master is unchanged; owner decision 2026-11-07).  # 308 -> 314: HS-164a..d (GH #460: no run's cleanup removes the shared ~/.jnext/runs, so no concurrent run's mkdir under it can lose; unit and regression harness, another run's directory present or the parent empty) and HS-165a..b (a unit run that cannot make its private SD clone refuses to run instead of reading the shared master; owner decision 2026-11-07).  # 300 -> 308: HS-157a..h added (GH #443: a row name neither manifest declares, or an empty one, is a harness fault in every mode). 298 -> 300: HS-100, HS-101 added (GH #389: the skoolkit and Ghidra provisioners refuse a wrong sha256 and install nothing). 243 -> 298: HS-102..156 added (the developer-guide cite check, GH #430). 235 -> 243: HS-99a..t added (GH #383: D-Bus isolation, stall watchdog, per-thread capture, self-check) and 12 HS-98 rows retired (a, e, f, g, p, q, r, s, t, u, v, w). a/f/g/p/r/t pinned the TERM-time capture and its budget, which the watchdog removed; e/q (a winedbg that never answers) became HS-99s; s/w (INT forwarded, status 8) became HS-99o; u (a dead stderr must not kill the runner) became HS-99p, now on the USR1 announcement; v (the exit status through the handler's forks) pinned a fork the TERM handler no longer makes. HS-98b/c/d/h/i/j/k/l/m/n/o/x/y/z (the wine stall capture, GH #383), HS-97a..h (the ASCII-text lint, GH #382), HS-95f..i (the wine desktop keeper, GH #329), HS-96a..d (the detach lint, GH #328), HS-95a..e (the platform run's end-to-end accounting), HS-94g..i (stdin, DISPLAY) + HS-90a..e, HS-91a..g, HS-92a..b, HS-93a..d, HS-94a..f (GH #319: --platform, os= tags, per-OS pins, the wine runner; 24 rows) + 75 + HS-89 (xdotool Xvfb -noreset, GH #318) + HS-82..88d (19 rows: the target OS, `# os:`, .exe/runner, userland preflight, job cap; GH #214) + HS-81a..b + HS-78, HS-79, HS-80a..h (tool-missing / version-gap FAIL pins) + HS-76a..b + HS-77a..d (a SKIP fails the run, 2026-10-06) + HS-68a..e (the sourced-row counter guard) + HS-69a..o, HS-70a..e, HS-71a..p, HS-72, HS-73, HS-74a..c, HS-75a..b (GH #295)  # 400 -> 404: HS-184a..d (a sed block closed without ';' fails the preflight sed lint, with its control; a clone without distribution sidecars fails sdcard-provision, with its control; macOS CI run 43653903261, GH #476).  # 396 -> 400: HS-88i..j (nproc = 2 overlaps; the getconf fallback), HS-88k..l (a multi-line FAIL row carries the time on its first line; review of GH #494).  # 394 -> 396: HS-88g..h (the per-suite wall time on the PASS and FAIL rows; GH #494).  # 392 -> 394: HS-88e..f (GH #494: the default job cap is one suite per CPU; an explicit 0 is still no cap).  # 379 -> 392 (merge of main v1.2.36): main's +13 since v1.2.35 (330 -> 343, below) added to this branch's +49 over main (330 -> 379).  # 341 -> 343: HS-183a..b (the self-check decoy is pinned: its record from the stub, and the no-decoy fault; review H1, GH #487).  # 338 -> 341: HS-182a..j added (the capture of a 32-bit exe: the exe found by a per-runner marker, a debugger-free stack helper, a self-check with a decoy and a survival clause, wine 11.20 measurements; GH #487) and HS-98c, HS-98d, HS-98j, HS-98k, HS-98m, HS-98x, HS-99j retired: they pinned the exact command-line / name-only process match and the winedbg attach session, which are gone. Real winedbg prints NO command line under a process, so the exact match never fired on real wine (the stub printed lines real winedbg does not), and its attach kills a 32-bit process; HS-182c/d replace them. HS-99s keeps the listing half, HS-182j the helper half.  # 333 -> 338: HS-180d..e (the PE check, its two sub-conditions apart) and HS-181a..c (an unpacked package gets no MinGW sysroot on its wine PATH, decided by wine-run.sh --jnext from the absent CMakeCache.txt; GH #487).  # 330 -> 333: HS-180a..c (a cache-less dir, an unpacked Windows package, takes its target OS from its jnext.exe PE header and is refused otherwise; GH #487).  # 377 -> 379: HS-177c (the next run after a distribution re-derive touches nothing), HS-178 (an unreadable kDistroUrl is a FAIL).  # 375 -> 377: HS-177a..b (the default master of another distribution is replaced).  # 374 -> 375: HS-176 (pgo-train honours the candidate-card override).  # 373 -> 374: HS-175d (sd_card_sidecars: a row's own copy of the clone gets the sidecars).  # 370 -> 373: HS-175a..c (the run's SD clone carries .distro and a declined sidecar for the default distribution, so a GUI row never meets the upgrade offer).  # 367 -> 370: HS-174a..c (the legacy name for a raw with no .distro; the seam's offline derive names the raw's own distribution; a .distro that is not a file name is not a verified raw).  # 361 -> 367: main's HS-69p..u (bound= tag) merged with this branch's +HS-171/172/173 rows.  # 328 -> 330: HS-69t (a killed tagged row names its own bound), HS-69u (the real conf's bound= tag reaches the driver's array and exceeds the row's inner bound).  # 324 -> 328: HS-69p, HS-69q..s (a row's bound= tag overrides the driver's kill bound; the tag parser refuses a malformed or doubled one).  # 358 -> 361: HS-173a..c (menu_index on synthetic menu files).  # 344 -> 358: HS-172a..k (the boot-ready helper: @bf expansion with the measured shift, shift 0 byte-identical, K, a malformed or unmeasurable shift is a fault, the default master pins its commit frame, bf_jds).  # 342 -> 344: HS-171s..t (the seam gate keeps a witnessed card with a missing or wrong recipe sidecar; a raw with a mismatching sidecar is not verified).  # 332 -> 342: HS-171i..r (a candidate card is never deleted or replaced by a download; ".." and "//" "/./" path refusals; the kept-PNG directory is created by the driver; the two leak guards).  # 324 -> 332: HS-171a..h (the candidate-card seams JNEXT_REGRESSION_SD_STATE_DIR and JNEXT_REGRESSION_SHOTS_DIR: refusals, the master in the seam dir, kept failing screenshots).  # 322 -> 324: HS-170a..b (the bare in-place sed lint is wired into the preflight as row 7; macOS CI).  # 321 -> 322: HS-169 (the scratch HOME carries the git config, so a preflight lint still runs in a checkout owned by another uid, as in CI).  # 314 -> 321: HS-167, HS-168a..f (the self-test runs in a scratch HOME and never reaches the real ~/.jnext, and a guard that the real SD master is unchanged; owner decision 2026-11-07).  # 308 -> 314: HS-164a..d (GH #460: no run's cleanup removes the shared ~/.jnext/runs, so no concurrent run's mkdir under it can lose; unit and regression harness, another run's directory present or the parent empty) and HS-165a..b (a unit run that cannot make its private SD clone refuses to run instead of reading the shared master; owner decision 2026-11-07).  # 300 -> 308: HS-157a..h added (GH #443: a row name neither manifest declares, or an empty one, is a harness fault in every mode). 298 -> 300: HS-100, HS-101 added (GH #389: the skoolkit and Ghidra provisioners refuse a wrong sha256 and install nothing). 243 -> 298: HS-102..156 added (the developer-guide cite check, GH #430). 235 -> 243: HS-99a..t added (GH #383: D-Bus isolation, stall watchdog, per-thread capture, self-check) and 12 HS-98 rows retired (a, e, f, g, p, q, r, s, t, u, v, w). a/f/g/p/r/t pinned the TERM-time capture and its budget, which the watchdog removed; e/q (a winedbg that never answers) became HS-99s; s/w (INT forwarded, status 8) became HS-99o; u (a dead stderr must not kill the runner) became HS-99p, now on the USR1 announcement; v (the exit status through the handler's forks) pinned a fork the TERM handler no longer makes. HS-98b/c/d/h/i/j/k/l/m/n/o/x/y/z (the wine stall capture, GH #383), HS-97a..h (the ASCII-text lint, GH #382), HS-95f..i (the wine desktop keeper, GH #329), HS-96a..d (the detach lint, GH #328), HS-95a..e (the platform run's end-to-end accounting), HS-94g..i (stdin, DISPLAY) + HS-90a..e, HS-91a..g, HS-92a..b, HS-93a..d, HS-94a..f (GH #319: --platform, os= tags, per-OS pins, the wine runner; 24 rows) + 75 + HS-89 (xdotool Xvfb -noreset, GH #318) + HS-82..88d (19 rows: the target OS, `# os:`, .exe/runner, userland preflight, job cap; GH #214) + HS-81a..b + HS-78, HS-79, HS-80a..h (tool-missing / version-gap FAIL pins) + HS-76a..b + HS-77a..d (a SKIP fails the run, 2026-10-06) + HS-68a..e (the sourced-row counter guard) + HS-69a..o, HS-70a..e, HS-71a..p, HS-72, HS-73, HS-74a..c, HS-75a..b (GH #295)

# Per-invocation bound on every end-to-end run of a REAL script (GH #81).
# run_harness and run_preflight each execute a real harness end to end, and a
# hanging fault anywhere in one — a slow cleanup body, a slow injected fault —
# used to hang this whole self-test at its first row, long before the bounded
# HS-43 probes were even reached (GH #79's verifiers had to shrink that
# issue's literal `sleep 300` to keep mutation testing tractable). Bounded per
# invocation, a hang is one loud timeout FAIL at the affected row — check()
# prints the rc: 124, or 137 when only the follow-up SIGKILL could end it
# (e.g. a TERM-trapped cleanup that just hangs again) — and the run
# continues. 120 s, because the slowest legitimate invocation is no longer
# HS-04 (~2.1 s): the HS-49/56/57/67 rows run the whole eight-lint preflight,
# ~4.7 s solo, and since GH #295 this self-test runs inside the regression's
# parallel phase — where HS-57b's preflight (a C++ preprocessing pass per
# published header) outlived the old 30 s bound at load 13 on 12 CPUs (exit
# 124). It is a hang bound, not a budget: wide on purpose, this project has
# been burned by tight wall-clock budgets on loaded boxes.
# HS-44 proves the bound fires; INVOKE_TIMEOUT_OVERRIDE is its hook (same
# pattern as HS-04's TIMEOUT_OVERRIDE) so proving it costs ~3 s, not 120.
INVOKE_TIMEOUT=120

# EVERY external tool a check's evidence depends on, verified before any check
# runs. A missing tool must be a loud refusal, never evidence: HS-70e once
# asked `pgrep`/`ps` (procps-ng, absent from the fedora:45 CI container) for
# the process it was about to signal, both failed silently behind `|| true`,
# and the row reported a broken harness that was not broken (GH #295 CI). With
# a tool missing from an INCOMPLETE list, the shape is the same, only louder:
# 45 rows "exit 127, wanted 0" (review of the first version of this list).
#
# HOW THIS LIST WAS DERIVED — and how to re-derive it after changing any code
# a check drives (this file, run-unit-tests.sh, regression.sh and its .inc
# files, regression-stamp.sh, the lints): trace every program the self-test
# actually executes, with the binaries built, and take the basenames:
#
#   strace -f -qq -e trace=execve -e status=successful -o hs.trace \
#       bash test/harness-selftest.sh
#   grep -oE 'execve\("[^"]+"' hs.trace | sed 's/execve("//; s/"$//; s|.*/||' | sort -u
#
# then drop the stub suites the self-test writes itself (*_test). Two
# substitutions: `cc1plus` is gcc's own (c++ stays), and `hostname`, absent
# from the fedora:45 CI container, is only a fallback-guarded call in regression-stamp.sh,
# whose fallback is `uname`. Process lookups read /proc (proc_* below), so
# procps is deliberately NOT here. No row re-derives the list on every run:
# strace is not installed in CI and roughly triples the self-test's time, and
# a static scan for command names in the scripts both misses tools (built
# argv, `env`/`timeout`/`xargs` wrappers) and flags prose — re-run the trace.
#
# A tool counts as present only if an EXECUTABLE of that name is on PATH
# (`type -P`, so a shell builtin such as `true`/`test` does not stand in for
# the program `flock ... true` runs) and running it does not end in 126/127,
# the shell's "cannot execute" / "not found". That also refuses a stub or a
# dangling wrapper that only pretends to be the tool.
tool_runnable() {   # tool_runnable <name>
    local p rc
    p=$(type -P "$1") || return 1
    "$p" --version </dev/null >/dev/null 2>&1; rc=$?
    [[ $rc -ne 126 && $rc -ne 127 ]]
}
missing_tools=""
for tool in awk basename bash c++ cat chmod cmp comm cp cut date dirname env find flock git grep \
            head ln ls make mkdir mktemp mv nproc perl rg rm rmdir sed seq sh sha256sum sleep \
            sort stat tail test timeout touch tr true uname uniq wc xargs; do
    tool_runnable "$tool" || missing_tools+=" $tool"
done
[[ -r /proc/self/stat && -r /proc/self/cmdline ]] || missing_tools+=" /proc"
if [[ -n "$missing_tools" ]]; then
    printf "  REFUSE harness-selftest: required tool(s) missing:%s — install them; a check cannot report evidence it has no tool to collect\n" "$missing_tools"
    exit 2
fi

# /proc readers, so no check depends on procps-ng (ps/pgrep).
proc_args() {   # proc_args <pid> — argv joined by single spaces; "" if gone
    local a
    a=$(tr '\0' ' ' 2>/dev/null < "/proc/$1/cmdline") || return 0
    echo "${a% }"
}
proc_ppid() {   # proc_ppid <pid> — the parent pid; "" if gone
    local s
    s=$(cat "/proc/$1/stat" 2>/dev/null) || return 0
    s=${s##*) }               # past "(comm) ": comm may itself contain spaces
    set -- $s                 # $1 = state, $2 = ppid
    echo "${2:-}"
}
proc_comm() { cat "/proc/$1/comm" 2>/dev/null || true; }   # proc_comm <pid>
proc_with_args() {   # proc_with_args <exact argv string> — the pids running it
    local d pid
    for d in /proc/[0-9]*; do
        pid=${d#/proc/}
        [[ "$(proc_args "$pid")" == "$1" ]] && echo "$pid"
    done
    return 0
}

T=$(mktemp -d)
trap 'rm -rf "$T"' EXIT

# Hermetic against the distribution fetch: every sd-master-ensure.sh call below runs a STUB jnext, and
# sd_rederive first runs tools/sd-distro-fetch.sh, which would download the 69 MB zip into the checkout
# (4 attempts and 14 s of backoff when specnext.com fails). The pinned zip lives in a scratch directory
# and specnext.com is an address that cannot be read; HS-208 pins that no network fetch is attempted.
export JNEXT_SD_DISTRO_DIR="$T/distro-zip" JNEXT_SD_SPECNEXT_URL=file:///nonexistent-no-fetch/sn-emulator.zip JNEXT_SD_FETCH_SLEEP=true

# A scratch $HOME for the WHOLE self-test. The real run-unit-tests.sh and regression_lib_init
# each clone the SD master from $HOME/.jnext/sdcard/test-suite into $HOME/.jnext/runs, and many rows run
# them end to end: 85 reads of the real 1 GB master per run (33 unit clones, 52 regression
# clones), each a full copy where reflink is unavailable (CI's ext4), and a SIGKILL leaks it.
# So no row reaches the real ~/.jnext. The master here is 4 bytes of non-image data: the
# clone modes only need a regular file to copy, and a row that sets its own HOME (HS-164,
# HS-165, the fixtures) keeps it. HS-167 pins the property, HS-168 guards the real master.
#
# The stand-in is written through SCRATCH_HOME, never through $HOME: a self-test whose export
# is lost (a mutation of this block, an edit) must not be able to write "card" over the real
# 1 GB master. That happened on 2026-11-07 (a mutation run replaced the export with `true`
# while the printf kept using $HOME). HS-168c is the hard guard: the real master's identity
# (size, mtime, inode) is recorded here and compared at the end of the run.
master_sig() {   # master_sig <file> -- "size:mtime:inode", or "absent"; metadata only, never opened
    stat -c '%s:%.9Y:%i' "$1" 2>/dev/null || echo absent   # %.9Y: an in-place write within the same second still shows
}
REAL_MASTER="${HOME:-/nonexistent}/.jnext/sdcard/test-suite/sdcard/jnext-sdcard.img"
REAL_MASTER_SIG=$(master_sig "$REAL_MASTER")
SCRATCH_HOME="$T/home"
mkdir -p "$SCRATCH_HOME/.jnext/sdcard/test-suite/sdcard"
printf card > "$SCRATCH_HOME/.jnext/sdcard/test-suite/sdcard/jnext-sdcard.img"
# The scratch HOME must still carry the user's git config: CI's checkout belongs to another uid
# and is trusted only by a global safe.directory in the real $HOME/.gitconfig, so without it
# every `git ls-files` in the preflight lints dies with "dubious ownership" (run 42460116296).
# Only the git config files are copied, never the real HOME. HS-169 pins it.
carry_git_config() {   # carry_git_config <from-home> <to-home>
    [[ -f "$1/.gitconfig" ]] && cp "$1/.gitconfig" "$2/.gitconfig"
    if [[ -f "$1/.config/git/config" ]]; then
        mkdir -p "$2/.config/git"; cp "$1/.config/git/config" "$2/.config/git/config"
    fi
    return 0
}
ORIG_HOME="${HOME:-/nonexistent}"
carry_git_config "$ORIG_HOME" "$SCRATCH_HOME"
export HOME="$SCRATCH_HOME"

# The harness reads the build's configuration out of its CMakeCache.txt to decide
# which `# gate:`d suites this build owes it (GH #273), so every fake build tree
# needs one. Default: the canonical configuration, both options ON, under which
# every gate is satisfied and the pre-#273 rows below behave exactly as they did.
ensure_cache() {
    [[ -f "$T/build/CMakeCache.txt" ]] || cache ON ON
}
# cache <qt> <dbg> [os] — (re)write the fake build tree's configuration. The
# target OS defaults to linux, under which every `# os:` is satisfied (GH #214).
cache() {
    mkdir -p "$T/build"
    { echo "ENABLE_QT_UI:BOOL=$1"; echo "ENABLE_DEBUGGER:BOOL=$2"
      echo "JNEXT_TARGET_OS:INTERNAL=${3:-linux}"; } > "$T/build/CMakeCache.txt"
}

# lit_ids <n> — n `report "ROW-i"` lines, each ID spelled out as a literal in the
# stub's text, the way a real suite spells its IDs in its source (the harness
# checks that every reported ID is a literal of the suite's sources, and a stub's
# source is the stub itself — see register).
lit_ids() { local i; for ((i = 1; i <= $1; i++)); do printf 'report "ROW-%d"\n' "$i"; done; }

# stub <name> <rows> <exit_code> [body]  — a fake suite binary. Like every real
# suite (test/row_id.h), it reports one distinct row ID per row it counts; a body
# that prints its own `Total:` line reports its own IDs (`report "ID"`, lit_ids).
stub() {
    local name=$1 rows=$2 rc=$3 body=${4:-}
    mkdir -p "$T/build/test"
    ensure_cache
    { echo '#!/usr/bin/env bash'
      echo 'report() { [[ -z "${JNEXT_TEST_ROW_IDS:-}" ]] || echo "$1" >>"$JNEXT_TEST_ROW_IDS"; }'
      [[ -n "$body" ]] && echo "$body"
      if [[ "$rows" -ge 0 ]]; then
          lit_ids "$rows"
          printf 'echo "Total: %4d  Passed: %4d  Failed: %4d  Skipped: %4d"\n' \
                 "$rows" "$rows" 0 0
      fi
      echo "exit $rc"
    } > "$T/build/test/$name"
    chmod +x "$T/build/test/$name"
}

# register <name...> — write a CTestTestfile.cmake naming exactly these binaries,
# and the suite -> sources map the harness checks row IDs against
# (JNEXT_UNIT_TEST_SOURCES): each stub is its own source.
register() {
    ensure_cache
    : > "$T/build/test/CTestTestfile.cmake"
    : > "$T/sources.tsv"
    for n in "$@"; do
        echo "add_test(${n}s \"$T/build/test/$n\")" >> "$T/build/test/CTestTestfile.cmake"
        printf '%s\t%s\n' "$n" "$T/build/test/$n" >> "$T/sources.tsv"
    done
}

# manifest <line...> — write the manifest, with a matching `# expect: N` pin.
# `# gate:` directives may be passed as lines too; they are not suites, so they
# do not count towards the pin.
manifest() {
    local n=0 l
    for l in "$@"; do [[ "$l" == \#* ]] || n=$((n + 1)); done
    { echo "# expect: $n"; printf '%s\n' "$@"; } > "$T/manifest.conf"
}
# manifest_pinned <pin> <line...> — same, but with a deliberately chosen pin
manifest_pinned() {
    local pin=$1; shift
    { echo "# expect: $pin"; printf '%s\n' "$@"; } > "$T/manifest.conf"
}

# JNEXT_SUITE_VMEM_KB is under test by HS-202a..d only: one in the caller's environment must not reach every stub run
unset JNEXT_SUITE_VMEM_KB
run_harness() {
    JNEXT_UNIT_TEST_CONF="$T/manifest.conf" JNEXT_UNIT_TEST_SOURCES="$T/sources.tsv" \
    JNEXT_SUITE_TIMEOUT="${TIMEOUT_OVERRIDE:-300}" \
        timeout --kill-after=5s "${INVOKE_TIMEOUT_OVERRIDE:-$INVOKE_TIMEOUT}s" \
        bash "$HARNESS" "$T/build" 2>&1
}

# check <id> <condition-description> <expected_rc> <actual_rc> <output> <pattern...>
check() {
    local id=$1 desc=$2 want_rc=$3 got_rc=$4 out=$5; shift 5
    total=$((total + 1))
    local ok=1 why=""
    if [[ "$got_rc" -ne "$want_rc" ]]; then ok=0; why="exit $got_rc, wanted $want_rc"; fi
    for pat in "$@"; do
        if ! grep -qF -- "$pat" <<<"$out"; then ok=0; why="${why:+$why; }missing '$pat'"; fi
    done
    if [[ "$ok" -eq 1 ]]; then
        pass=$((pass + 1))
        printf "  [PASS] %-12s %s\n" "$id" "$desc"
    else
        fail=$((fail + 1))
        printf "  FAIL %s: %s [%s]\n" "$id" "$desc" "$why"
        printf "%s\n" "$out" | sed -E 's/^/        | /' | head -20
    fi
}

echo "Unit-test harness self-test"
echo "==========================="
echo ""

# ---------------------------------------------------------------- happy path
stub good_test 10 0; stub other_test 5 0
register good_test other_test
manifest "good_test 10" "other_test 5"
out=$(run_harness); rc=$?
check "HS-01" "clean run: both suites reported, grand total, exit 0" 0 $rc "$out" \
    "Total: 15  Passed: 15  Failed: 0  Skipped: 0" "Suites: 2 pass, 0 fail"

# ---------------------------------------------------- a SKIP fails the run
# Owner decision 2026-10-06: a row that was not tested is not a pass. A suite
# with Skipped > 0 keeps its SKIP badge (it says what to install) and prints its
# SKIP lines, but the run exits 1 and is not counted as a passing suite.
stub skipping_test -1 0 "$(lit_ids 10)"$'\n''echo "  [SKIP] ROW-3: stub"'$'\n''echo "Total:   10  Passed:    9  Failed:    0  Skipped:    1"'
register skipping_test
manifest "skipping_test 10"
out=$(run_harness); rc=$?
check "HS-76a" "a suite reporting a SKIP fails the run, names the suite and the SKIP row, and is not a passing suite" 1 $rc "$out" \
    "SKIP" "skipping_test" "ROW-3" "a SKIP is not a pass" "Suites: 0 pass, 0 fail, 1 skipped"

stub failing_test -1 1 "$(lit_ids 10)"$'\n''echo "Total:   10  Passed:    9  Failed:    1  Skipped:    0"'
register skipping_test failing_test
manifest "skipping_test 10" "failing_test 10"
out=$(run_harness); rc=$?
check "HS-76b" "a SKIPping suite beside a FAILING one: both are named, both counted" 1 $rc "$out" \
    "skipping_test" "failing_test" "ROW-3" "Suites: 0 pass, 1 fail, 1 skipped"

# ------------------------------------------------- THE BUG THAT SHIPPED (a)
# A suite that FAILS (valid summary, non-zero exit). The failing row must be
# reported, every later suite must still be reported, and the grand total must
# still print. Before the fix: the runner subshell died under `set -e` without
# writing its .rc, the aggregator's `cat` failed, and the run aborted here.
stub failing_test -1 1 "$(lit_ids 10)"$'\n''echo "Total:   10  Passed:    9  Failed:    1  Skipped:    0"'
register failing_test other_test
manifest "failing_test 10" "other_test 5"
out=$(run_harness); rc=$?
check "HS-02" "a FAILING suite is reported and does not abort the run" 1 $rc "$out" \
    "failing_test" "FAIL" "other_test" "Failed: 1" "Suites: 1 pass, 1 fail"

# ------------------------------------------------- THE BUG THAT SHIPPED (b)
# Same, via a signal: a segfaulting suite must not eat the suites after it.
stub crashing_test -1 0 'kill -SEGV $$'
register crashing_test other_test
manifest "crashing_test 10" "other_test 5"
out=$(run_harness); rc=$?
check "HS-03" "a CRASHING suite is reported and does not abort the run" 1 $rc "$out" \
    "crashing_test" "FAIL" "other_test" "Suites: 1 pass, 1 fail"

# ------------------------------------------------------------------ timeout
stub hanging_test -1 0 'sleep 30'
register hanging_test other_test
manifest "hanging_test 10" "other_test 5"
out=$(TIMEOUT_OVERRIDE=2 run_harness); rc=$?   # NOT `X=1 out=$(...)`: that is an
# assignment list, not a command prefix, so the outer X would PERSIST into every later
# case and silently run them all with a 2 s suite timeout. Found in review.
check "HS-04" "a HANGING suite times out, is reported, run continues" 1 $rc "$out" \
    "hanging_test" "TIMED OUT" "other_test"

# A suite killed by SIGKILL well before its bound is not a timeout: the kernel's OOM
# killer took a WebAssembly suite whose one huge function made node compile gigabytes,
# and the row used to say "TIMED OUT after 300s" for a suite that ran 12 s.
stub killed_test -1 0 'kill -9 $$'
register killed_test other_test
manifest "killed_test 10" "other_test 5"
out=$(TIMEOUT_OVERRIDE=300 run_harness); rc=$?
check "HS-04a" "a suite SIGKILLed before its bound is reported as KILLED, naming the signal and the bound" 1 $rc "$out" \
    "killed_test" "KILLED by SIGKILL after" "before the 300s bound (out of memory?)" "other_test" "Suites: 1 pass, 1 fail"
check "HS-04b" "... and is not labelled a timeout" 1 $rc "TIMED_OUT_LINES=$(grep -cF 'TIMED OUT' <<<"$out" || true)" \
    "TIMED_OUT_LINES=0"
# The other half, so the label is decided by the clock and not by the signal alone: a
# suite that ignores TERM is KILLed by the timeout itself (also status 137) at the bound.
stub stubborn_test -1 0 'trap "" TERM; sleep 20'
register stubborn_test other_test
manifest "stubborn_test 10" "other_test 5"
out=$(TIMEOUT_OVERRIDE=2 run_harness); rc=$?
check "HS-04c" "a suite that ignores TERM and is KILLed at its bound is still reported TIMED OUT" 1 $rc "$out" \
    "stubborn_test" "TIMED OUT after 2s" "other_test"

# --------------------------------------------------------- manifest drift
stub good_test 10 0; stub other_test 5 0
register good_test other_test
manifest "good_test 10"
out=$(run_harness); rc=$?
check "HS-05" "registered by CMake but MISSING from the manifest (Task 32)" 2 $rc "$out" \
    "REFUSES TO RUN" "MISSING from" "other_test"

register good_test other_test
manifest "good_test 10" "other_test 5" "ghost_test 3"
out=$(run_harness); rc=$?
check "HS-06" "declared in the manifest but NOT registered by CMake" 2 $rc "$out" \
    "REFUSES TO RUN" "NOT registered by CMake" "ghost_test"

manifest "good_test 10" "other_test 5" "unbuilt_test 3"
register good_test other_test unbuilt_test    # registered, but no binary on disk
out=$(run_harness); rc=$?
check "HS-07" "declared and registered but NOT built (Task 35)" 2 $rc "$out" \
    "REFUSES TO RUN" "NOT built" "unbuilt_test"

register good_test other_test
manifest "good_test 10" "other_test 5" "good_test 10"
out=$(run_harness); rc=$?
check "HS-08" "declared TWICE (would run twice and inflate the count)" 2 $rc "$out" \
    "REFUSES TO RUN" "Declared twice"

# --------------------------------------------------------- the row-count pin
# Task 37's shape: the suite runs, exits 0, and quietly reports fewer rows.
stub shrunk_test 2 0
register shrunk_test other_test
manifest "shrunk_test 66" "other_test 5"
out=$(run_harness); rc=$?
check "HS-09" "a suite that SHRINKS its own row count (Task 37)" 1 $rc "$out" \
    "shrunk_test" "FAIL" "VANISHED"

stub grown_test 70 0
register grown_test other_test
manifest "grown_test 66" "other_test 5"
out=$(run_harness); rc=$?
check "HS-10" "a suite that GROWS its row count without a manifest update" 1 $rc "$out" \
    "grown_test" "FAIL" "update the manifest"

# ------------------------------------------------- a suite that asserts nothing
stub silent_test -1 0    # exits 0, prints no Total: line
register silent_test other_test
manifest "silent_test 10" "other_test 5"
out=$(run_harness); rc=$?
check "HS-11" "a suite that runs, exits 0 and asserts NOTHING" 1 $rc "$out" \
    "silent_test" "FAIL" "asserted nothing"

# ------------------------------------------------ row IDs (test/row_id.h)
# An ID is a global name: a suite that reports one ID for two rows puts ONE row in
# the traceability matrix and two in its count — GH #190's manufactured coverage,
# inside one suite, which traceability-dup-ids.pl (suite vs suite) cannot see. The
# source cannot answer it either (the same literal legitimately appears in a table
# and at its check()), so the harness reads what the run REPORTED. The duplicate
# carries a space on purpose: an anonymous row (rewind_test's CHECK) reports its
# message, and the whole line is the ID.
row_ids_body() {   # row_ids_body <rows> <id>... — count <rows> rows, report exactly these IDs
    local rows=$1 b='' id; shift
    for id in "$@"; do b+="report \"$id\"; "; done
    printf '%secho "Total: %4d  Passed: %4d  Failed:    0  Skipped:    0"' "$b" "$rows" "$rows"
}
stub dup_test -1 0 "$(row_ids_body 5 DUP-01 'a CHECK message' OTHER-01 DUP-01 'a CHECK message')"
stub other_test 5 0
register dup_test other_test
manifest "dup_test 5" "other_test 5"
out=$(run_harness); rc=$?
check "HS-58" "a suite reporting one row ID for two rows FAILS, naming every such ID" 1 $rc "$out" \
    "dup_test" "FAIL" "the same row ID more than once" "DUP-01  (x2)" "a CHECK message  (x2)" \
    "Suites: 1 pass, 1 fail"

# The control, from the same fixture with the IDs made distinct: without it HS-58
# would also pass on a harness that refused every suite reporting IDs at all.
stub dup_test -1 0 "$(row_ids_body 5 DUP-01 'a CHECK message' OTHER-01 DUP-01b 'a CHECK message b')"
out=$(run_harness); rc=$?
check "HS-59" "the control: the same suite with distinct row IDs passes" 0 $rc "$out" \
    "Total: 10  Passed: 10  Failed: 0  Skipped: 0" "Suites: 2 pass, 0 fail"

# The count, both directions. FEWER is the unwired row helper: it still counts its
# row but reports nothing, and a duplicate check alone would call that clean.
stub unwired_test -1 0 "$(row_ids_body 4 ROW-1 ROW-2 ROW-3)"
register unwired_test other_test
manifest "unwired_test 4" "other_test 5"
out=$(run_harness); rc=$?
check "HS-60" "a suite reporting FEWER row IDs than rows FAILS (an unwired row helper)" 1 $rc "$out" \
    "unwired_test" "FAIL" "reported 3 row ID(s) for 4 rows" "Suites: 1 pass, 1 fail"

# MORE: a report from something that is not a row, which would let a real row's
# ID be missing while the file still looked full.
stub unwired_test -1 0 "$(row_ids_body 4 ROW-1 ROW-2 ROW-3 ROW-4 EXTRA-01)"
out=$(run_harness); rc=$?
check "HS-61" "a suite reporting MORE row IDs than rows FAILS" 1 $rc "$out" \
    "unwired_test" "FAIL" "reported 5 row ID(s) for 4 rows" "Suites: 1 pass, 1 fail"

# A suite that fork()s before its first report, run through the REAL test/row_id.h
# (build/test/row_id_fork_probe — a stub cannot stand in for it, the property is
# the header's). Parent and child each open the ID file themselves; a truncating
# open ("w") would drop the child's row and this clean suite would FAIL on the
# count. A missing probe is a FAIL here, never a skip: `make harness-selftest`
# builds the test tree first.
if [[ -x "$PROJECT_DIR/build/test/row_id_fork_probe" ]]; then
    cp "$PROJECT_DIR/build/test/row_id_fork_probe" "$T/build/test/fork_test"
    register fork_test other_test
    printf 'fork_test\t%s\n' "$PROJECT_DIR/test/row_id_fork_probe.cpp" >> "$T/sources.tsv"
    manifest "fork_test 3" "other_test 5"
    out=$(run_harness); rc=$?
else
    out="build/test/row_id_fork_probe is not built"; rc=99
fi
check "HS-62" "a fork()ing suite's child and parent rows are all counted (row_id.h appends)" 0 $rc "$out" \
    "Total: 8  Passed: 8  Failed: 0  Skipped: 0" "Suites: 2 pass, 0 fail"

# Every reported row ID must be a LITERAL of the suite's sources (CLAUDE.md "A row
# ID must be a LITERAL"): an ID built at run time is a row no source reader can
# see. The stub's source holds the literal "RUN-0$n"; the ID it reports is RUN-02.
stub rt_test -1 0 'report "LIT-01"; n=2; report "RUN-0$n"
echo "Total:    2  Passed:    2  Failed:    0  Skipped:    0"'
stub other_test 5 0
register rt_test other_test
manifest "rt_test 2" "other_test 5"
out=$(run_harness); rc=$?
check "HS-63" "a suite reporting a row ID that is not a literal in its sources FAILS, naming it" 1 $rc "$out" \
    "rt_test" "FAIL" "not a literal in its sources" "RUN-02" "Suites: 1 pass, 1 fail"

# The declared exemption: a suite whose IDs are DATA (fuse_z80_test, z80n_test —
# case names from a checked-in fixture) passes the literal check, and is NAMED.
stub fuse_z80_test -1 0 'n=1; report "CASE-0$n"; report "CASE-0$((n + 1))"
echo "Total:    2  Passed:    2  Failed:    0  Skipped:    0"'
register fuse_z80_test other_test
manifest "fuse_z80_test 2" "other_test 5"
out=$(run_harness); rc=$?
check "HS-64" "an exempt data-ID suite passes the literal check, and the exemption is named" 0 $rc "$out" \
    "exempt from the row-ID literal check" "fuse_z80_test (case names from test/fuse/tests.in)" \
    "Suites: 2 pass, 0 fail"

# ...and an exemption that is no longer needed is refused, not carried forever.
stub fuse_z80_test -1 0 'report "CASE-01"; report "CASE-02"
echo "Total:    2  Passed:    2  Failed:    0  Skipped:    0"'
out=$(run_harness); rc=$?
check "HS-65" "an exempt suite whose IDs are all literals FAILS: drop the exemption" 1 $rc "$out" \
    "fuse_z80_test" "FAIL" "drop the exemption"

# A runnable suite with no sources to check its IDs against is a refusal, never a
# silently skipped check.
register good_test other_test
printf 'good_test\t%s\n' "$T/build/test/good_test" > "$T/sources.tsv"
manifest "good_test 10" "other_test 5"
out=$(run_harness); rc=$?
check "HS-66" "a runnable suite with no known sources is a refusal (the literal check cannot be skipped)" 2 $rc "$out" \
    "REFUSES TO RUN" "No sources known for" "other_test"

# --------------------------------------------------- build-gated suites (GH #273)
# '# gate: qt|dbg|qt+dbg' + '?name' says WHICH configurations own a suite, and the
# harness reads the configuration from the build tree's own CMakeCache.txt. So
# absence is CHECKED, not excused: expected where the gate is off, a refusal where
# it is on. Before #273 the '?' alone meant "skip it quietly if CMake did not
# register it", which is the same silent shrinking the manifest exists to forbid —
# HS-13a is the hole that closed.
stub good_test 10 0
register good_test                       # gated_test NOT registered
cache OFF OFF                            # ...and this configuration does not own it
manifest "good_test 10" "# gate: qt" "?gated_test 7"
out=$(run_harness); rc=$?
check "HS-12" "a suite gated out by this configuration: NOTICE, not silence" 0 $rc "$out" \
    "NOTICE" "gated out" "gated_test" "Suites: 1 pass, 0 fail" "ENABLE_QT_UI=OFF"

stub gated_test 7 0
register good_test gated_test            # owned by this configuration AND registered
cache ON ON
manifest "good_test 10" "# gate: qt" "?gated_test 7"
out=$(run_harness); rc=$?
check "HS-13" "a gated suite whose configuration owns it is run like any other" 0 $rc "$out" \
    "gated_test" "Total: 17"

register good_test                       # owned by this configuration but GONE from CMake
cache ON ON
manifest "good_test 10" "# gate: qt" "?gated_test 7"
out=$(run_harness); rc=$?
check "HS-13a" "a suite MISSING from the configuration that owns it is a refusal" 2 $rc "$out" \
    "REFUSES TO RUN" "gated_test" "NOT registered by CMake"

stub gated_test 7 0
register good_test gated_test            # present although the gate excludes it
cache OFF OFF
manifest "good_test 10" "# gate: qt" "?gated_test 7"
out=$(run_harness); rc=$?
check "HS-13b" "a suite PRESENT although its gate excludes it is a refusal" 2 $rc "$out" \
    "REFUSES TO RUN" "gated_test" "gates it to"

register good_test
cache ON ON
manifest "good_test 10" "# gate: qt" "gated_test 7"   # under a gate, but no '?'
out=$(run_harness); rc=$?
check "HS-13c" "a gated suite without the '?' marker is a refusal (the two must agree)" 2 $rc "$out" \
    "REFUSES TO RUN" "not marked"

register good_test
cache ON ON
manifest "?good_test 10"                              # '?' with no gate in force
out=$(run_harness); rc=$?
check "HS-13d" "a '?' suite under 'gate: none' is a refusal (the two must agree)" 2 $rc "$out" \
    "REFUSES TO RUN" "gate: none"

register good_test
cache ON ON
manifest "good_test 10" "# gate: gui" "?gated_test 7" # not one of the four gates
out=$(run_harness); rc=$?
check "HS-13e" "an unknown gate name is a refusal, not a gate that never applies" 2 $rc "$out" \
    "REFUSES TO RUN" "Unknown gate"

stub good_test 10 0
register good_test
rm -f "$T/build/CMakeCache.txt"          # configured tree, unreadable configuration
manifest "good_test 10"
out=$(run_harness); rc=$?
check "HS-13f" "a build tree whose configuration cannot be read is a refusal, not a guess" 2 $rc "$out" \
    "REFUSES TO RUN" "CMakeCache.txt"
cache ON ON

# ------------------------------------------------------------ malformed input
register good_test
manifest "good_test"                     # no row count
out=$(run_harness); rc=$?
check "HS-14" "a manifest line with no row count is rejected" 2 $rc "$out" \
    "REFUSES TO RUN" "Malformed line"

register good_test
manifest "good_test 0"                   # a pin of zero would make an empty suite "pass"
out=$(run_harness); rc=$?
check "HS-15" "a row-count pin of 0 is rejected (an empty suite must not pass)" 2 $rc "$out" \
    "REFUSES TO RUN" "Malformed line"

# ------------------------------ the CMake side must be checked by count, not membership
# One binary registered under two add_test() names: the manifest can only name it once
# (duplicates are rejected), so one registration would never run — while a plain
# set-membership check calls that "in agreement" and exits 0.
stub good_test 10 0; stub other_test 5 0
{ echo "add_test(other_a \"$T/build/test/other_test\" modeA)"
  echo "add_test(other_b \"$T/build/test/other_test\" modeB)"
  echo "add_test(good \"$T/build/test/good_test\")"
} > "$T/build/test/CTestTestfile.cmake"
manifest "good_test 10" "other_test 5"
out=$(run_harness); rc=$?
check "HS-16" "one binary registered under TWO add_test() names is rejected" 2 $rc "$out" \
    "REFUSES TO RUN" "more than one add_test" "other_test"

# ---------------------- add_test() from a CMakeLists other than test/ must still be seen
# Otherwise it is invisible to BOTH directions of the cross-check: not registered as far
# as the harness can see, so not required in the manifest, so never run, never faulted —
# Task 32 re-entering through a different door.
stub good_test 10 0; stub other_test 5 0
register good_test                                   # build/test/CTestTestfile.cmake
mkdir -p "$T/build/elsewhere"
echo "add_test(sneaky \"$T/build/test/other_test\")" > "$T/build/elsewhere/CTestTestfile.cmake"
manifest "good_test 10"                              # other_test NOT declared
out=$(run_harness); rc=$?
check "HS-17" "an add_test() outside build/test/ is still cross-checked" 2 $rc "$out" \
    "REFUSES TO RUN" "MISSING from" "other_test"
rm -rf "$T/build/elsewhere"

# --------------------------------------------------------- the suite-count pin
# Without it, "N declared == N registered" is a tautology against the edit that matters
# most: drop a suite's add_test() AND its manifest row and both sides shrink together.
stub good_test 10 0; stub other_test 5 0
register good_test other_test
manifest_pinned 3 "good_test 10" "other_test 5"      # pin says 3, only 2 declared
out=$(run_harness); rc=$?
check "HS-18" "the manifest's own suite-count pin is enforced" 2 $rc "$out" \
    "REFUSES TO RUN" "pins" "expect: 3"

register good_test other_test
printf 'good_test 10\nother_test 5\n' > "$T/manifest.conf"    # no pin line at all
out=$(run_harness); rc=$?
check "HS-19" "a manifest with NO suite-count pin is rejected (guard must not be dead)" 2 $rc "$out" \
    "REFUSES TO RUN" "expect: N"

# ------------------------------------------- nested build trees must NOT be swallowed
# build/sdl-debug and build/gui-debug live INSIDE build/ and configure with ENABLE_TESTS=ON.
# An unscoped find swallowed their CTestTestfile.cmake, saw every binary twice, and
# refused to run with a FALSE "registered twice" diagnosis after a plain `make gui-debug`.
# A directory with its own CMakeCache.txt is an independent build root.
stub good_test 10 0; stub other_test 5 0
register good_test other_test
touch "$T/build/CMakeCache.txt"          # the root IS a build root: -mindepth 1 must not prune it
mkdir -p "$T/build/gui-debug/test"
touch "$T/build/gui-debug/CMakeCache.txt"
{ echo "add_test(good \"$T/build/gui-debug/test/good_test\")"
  echo "add_test(other \"$T/build/gui-debug/test/other_test\")"
} > "$T/build/gui-debug/test/CTestTestfile.cmake"
manifest "good_test 10" "other_test 5"
out=$(run_harness); rc=$?
check "HS-20" "a nested build tree (own CMakeCache.txt) is NOT enumerated" 0 $rc "$out" \
    "Suites: 2 pass, 0 fail" "2 registered"
rm -rf "$T/build/gui-debug"

# ------------------------------------------- a build tree that registers NOTHING
# The other half of the dead-guard pair. `grep -hc` exits 1 when no file has an
# add_test line; under `set -e` + pipefail that killed the script at the assignment —
# bare exit 1, not one character of output, and the "No suites registered" die below it
# was unreachable. Revived with `|| true`, and it stayed 24/24 green when the reviewer
# re-killed it, because nothing tested it. This is that test.
stub good_test 10 0
: > "$T/build/test/CTestTestfile.cmake"      # configured, but zero add_test()
manifest "good_test 10"
out=$(run_harness); rc=$?
check "HS-25" "a build tree that registers NO suites is rejected, loudly" 2 $rc "$out" \
    "REFUSES TO RUN" "No suites registered"

# The parse-completeness guard: an add_test() line the regex cannot read must not be
# silently dropped from the registered set — that is the blindness this file prevents.
stub good_test 10 0
{ echo "add_test(good \"$T/build/test/good_test\")"
  echo "add_test(unquoted $T/build/test/other_test)"     # no quotes: counted, not parsed
} > "$T/build/test/CTestTestfile.cmake"
manifest "good_test 10"
out=$(run_harness); rc=$?
check "HS-26" "an add_test() line the parser cannot read is a refusal, not a silent drop" 2 $rc "$out" \
    "REFUSES TO RUN" "Parsed"

# ------------------------------------- agreement must NEVER be reported as drift (Task 88)
# The guard's contract has two sides, and this is the side nobody tested: when the
# manifest and the build DO agree, it must say so — every time, on every machine, under
# any load. It did not. Membership was `printf '%s\n' "${LIST[@]}" | grep -qx "$name"`,
# and this script sets `set -o pipefail`: `grep -q` exits the moment it matches, `printf`
# then dies of SIGPIPE (141), and pipefail promotes 141 to the pipeline's status — so a
# suite that IS declared reported as MISSING. Whether printf had finished writing before
# grep exited is a scheduling race, which is why it fired ~4% of the time on a loaded box,
# named a random suite, and pointed in a random direction — and why "just re-run it"
# looked like a fix. That reflex is the real damage: it is exactly how a REAL mismatch
# would get waved through.
#
# Provoking the race on purpose is a matter of MARGIN, and the margin has to clear two
# things, not one: the pipe capacity (64 KB on Linux) AND however much grep's first read()
# drains before it matches the FIRST entry and exits. Only if the writer is still blocked
# after that does SIGPIPE fire. Sizing to just past the pipe buffer is NOT enough — two
# 40 KB fillers were measured here at 25/50 false passes against the broken guard, i.e. a
# coin flip, which would have let the bug back in half the time it was reintroduced.
# 200 KB per filler clears both and was measured at 0/50 false passes (and 0/50 again post-
# fix, correctly passing). Treat that figure as the empirical floor, not as a proof: it is
# a race, so the honest claim is a large measured margin, not a guarantee. If this row ever
# flaps, the fix is MORE padding, never fewer iterations.
stub good_test 10 0
register good_test
# The fillers exist to make the DECLARED list huge; they are not registered, so
# they go under a gate this configuration does NOT satisfy (GH #273) — which is
# the only way a declared suite may legitimately be absent.
cache ON OFF
filler_a="pad_a_$(head -c 200000 /dev/zero | tr '\0' 'a')"
filler_b="pad_b_$(head -c 200000 /dev/zero | tr '\0' 'b')"
manifest "good_test 10" "# gate: dbg" "?$filler_a 1" "?$filler_b 1"
out=$(run_harness); rc=$?
check "HS-27" "manifest/build AGREEMENT is never reported as drift (no SIGPIPE race)" 0 $rc "$out" \
    "Total: 10  Passed: 10  Failed: 0  Skipped: 0" "Suites: 1 pass, 0 fail"
cache ON ON

# ------------------------------------- the per-invocation bound itself (GH #81)
# Every row above and every preflight row below runs a REAL script end to end,
# and the `timeout` inside run_harness/run_preflight is what keeps a hanging
# fault — a slow cleanup body, a slow injected fault — down to one loud rc=124
# FAIL instead of hanging this whole self-test at that row. A guard that
# cannot be shown to fire is not a guard, so: drive run_harness ITSELF (the
# real wrapper, not a copy of its invocation — a copy would stay green with
# the wrapper deleted) against a stub that sleeps far longer than every bound
# in play, and assert the row comes back 124, fast, and the self-test
# continues — HS-21 and everything after it still running IS the
# continuation claim.
#
# INVOKE_TIMEOUT_OVERRIDE=3 (HS-04's TIMEOUT_OVERRIDE pattern) keeps this row
# at ~3 s instead of 30. The OUTER `timeout 15s` is what lets the row report
# the very defect it guards against: with the inner wrapper removed,
# run_harness blocks until the harness's suite timeout — the outer bound
# kills it at 15 s and the row FAILs loudly, bounded, instead of this
# self-test hanging. rc alone cannot tell the two apart (either timeout
# yields 124), so the discriminator is WALL TIME: inner path ~3 s, outer path
# ~15 s, threshold 8 s — the same generous-headroom reasoning as HS-42's.
# The exports live inside the $( ) subshell and die with it; run_harness is
# exported as a function so the outer `timeout` (which cannot run a shell
# function) can reach it through `bash -c`.
#
# The bound ordering is deliberate, all four ways:
#   inner 3 s  <  threshold 8 s  <  outer 15 s  <  suite TIMEOUT_OVERRIDE 20 s
# so only the inner bound can produce fast=y, and with the inner wrapper
# removed the outer fires before the suite timeout can dress the hang up as
# an ordinary rc=1 "TIMED OUT" report. The suite timeout is overridden (and
# the stub's sleep finite) for hygiene, not semantics: each GNU `timeout`
# setpgid()s its command into a NEW process group, so the harness's
# suite-level `timeout` ESCAPES the invoke-level kill — the killed group is
# the harness's, and the {suite-timeout, stub, sleep} trio survives it,
# reparented to init, holding no fd of ours (the suite's stdout is a file,
# not this row's pipe — the capture returns promptly). It self-terminates
# when the suite timeout fires, so 20 s bounds the litter at ~17 s where the
# 300 s default would leave a sleeping trio behind for 5 minutes.
stub hang44_test -1 0 'sleep 60'
register hang44_test
manifest "hang44_test 10"
t0=$(date +%s%N)
out=$( export -f run_harness; export T HARNESS INVOKE_TIMEOUT
       timeout --kill-after=5s 15s \
           bash -c 'TIMEOUT_OVERRIDE=20 INVOKE_TIMEOUT_OVERRIDE=3 run_harness' ); rc=$?
t1=$(date +%s%N)
elapsed=$(( (t1 - t0) / 1000000 ))          # ms
fast=y; [[ "$elapsed" -gt 8000 ]] && fast=n
check "HS-44" "a hanging REAL-script invocation is bounded: rc=124, fast, run continues (GH #81)" 0 0 \
    "rc=$rc fast=$fast elapsed=${elapsed}ms" "rc=124 fast=y"

# ------------------------- the lint gate must stay WIRED to `make unit-test` (GH #129)
# test/lint-assertions.sh self-tests its own patterns on every invocation, so it can
# prove it still DETECTS a tautology. Nothing proved it still RUNS — and that is the
# defect: reachable only through the regression preflight, the lint never saw an
# author's `make unit-test` loop, so a check(..., true) row passed its author, passed
# an independent reviewer who mutation-tested everything around it, and turned CI red
# only after landing on main, from where three more branches inherited it. Deleting
# one word from the Makefile prerequisite restores exactly that state with every suite
# still green, which is the same "guard silently un-wired" shape as HS-30/HS-40.
#
# Probed BEHAVIOURALLY with `make -n` (a dry run: builds nothing, ~10 ms) rather than
# by grepping the Makefile text, so the row survives the wiring being expressed
# differently and fails only when the lint genuinely stops being reached. The pattern
# is anchored to the command form: recipe `@#` comment lines ARE printed under -n, so
# an unanchored match on the name could be satisfied by a comment alone.
#
# TWO facts, because reachability alone is not the property this gate sells. Moving
# the prerequisite to LAST keeps wired=y — the lint still runs, but only after the
# compile it exists to spare you, which is the whole headline ("fails in ~40 ms
# before any build"). So `first` pins that NOTHING precedes it.
#
# `first` rather than "precedes the `cmake --build` line", deliberately. It is the
# strictly stronger claim (first implies before-everything, so a demotion to any
# later slot is caught, not just a demotion past the build), and — the reason that
# matters here — it needs NO second text anchor: it is positional on the lint line
# itself. Anchoring on the build line would re-couple this row to recipe text
# (`$(CMAKE) --build build -j$(JOBS)`, which renders host-dependently as
# `cmake --build build -j12`), so a harmless rewording would turn the row red for a
# reason unrelated to the gate. That is the same argument that put this probe on
# `make -n` instead of a Makefile grep, applied once more.
#
# A deliberate future gate placed ahead of the lint therefore fails this row and must
# update it — the pin philosophy this file already runs on (EXPECTED_TOTAL, the
# manifest row counts, the conf `# expect:` lines): the claim is made on purpose.
#
# `first` is the first COMMAND, not the first printed line: `make -n` echoes recipe
# `@#` comments (they are suppressed only in a real run), and a comment is not a gate
# that can precede anything. Counting them made the row red the moment GH #140 moved
# lint-assertions' rationale into its recipe — a harmless rewording turning the row red
# for a reason unrelated to the gate, the exact failure the paragraph above rejects.
# A real gate placed ahead is still a non-comment line, so nothing is weakened.
#
# MAKEFLAGS is cleared because this self-test itself runs FROM a make recipe (`make
# harness-selftest`, and harness-selftest-func inside the regression suite): an
# inherited jobserver flag makes the nested make warn, and inherited goals would
# change what is being probed. Bounded like every other real invocation here (GH #81).
LINT_CMD_RE='^[[:space:]]*bash[[:space:]]+test/lint-assertions\.sh'
dry=$(MAKEFLAGS= timeout --kill-after=5s "${INVOKE_TIMEOUT}s" \
          make -C "$PROJECT_DIR" --no-print-directory -n unit-test 2>&1 || true)
dry_head=$(grep -vE '^[[:space:]]*(#|$)' <<<"$dry" | head -1)
wired=n; grep -qE "$LINT_CMD_RE" <<<"$dry"      && wired=y
first=n; grep -qE "$LINT_CMD_RE" <<<"$dry_head" && first=y
# The offending first line rides along in the tuple: on a demotion the row must say
# WHAT ran first, or the diagnosis costs a manual dry run. Truncated and newline-free
# so one pathological recipe line cannot swamp the report.
check "HS-45" "'make unit-test' reaches the lint, and reaches it FIRST (GH #129)" 0 0 \
    "wired=$wired first=$first head=[$(cut -c1-60 <<<"${dry_head//$'\n'/ }")]" \
    "wired=y" "first=y"

# ------------------ the help-listing lint must stay wired to BOTH entry points (GH #140)
# Same exposure as HS-45, one gate later: `make` (no target) is the project's index of
# targets, and eight of them advertised a sentence fragment because a rationale comment
# below the description silently replaced it. test/lint-makefile-help.sh self-tests its
# own scanner on every run, so it can prove it still DETECTS the shape; nothing but this
# row proves it still RUNS. Deleting one word from either prerequisite list restores the
# un-gated state with every suite green — the GH #129 shape exactly.
#
# Both entry points, because they are wired independently: `make unit-test` is the
# author's inner loop and `make regression` is what CI and the merge protocol run.
# `head2` (first two COMMAND lines of the unit-test dry run) pins that it is not
# demoted behind the build, without anchoring on any build-command text — the two
# cheap linters may swap with each other, and nothing else may precede them.
MKHELP_CMD_RE='^[[:space:]]*bash[[:space:]]+test/lint-makefile-help\.sh'
dry_reg=$(MAKEFLAGS= timeout --kill-after=5s "${INVOKE_TIMEOUT}s" \
              make -C "$PROJECT_DIR" --no-print-directory -n regression 2>&1 || true)
dry_head2=$(grep -vE '^[[:space:]]*(#|$)' <<<"$dry" | head -2)
u_wired=n; grep -qE "$MKHELP_CMD_RE" <<<"$dry"       && u_wired=y
r_wired=n; grep -qE "$MKHELP_CMD_RE" <<<"$dry_reg"   && r_wired=y
early=n;   grep -qE "$MKHELP_CMD_RE" <<<"$dry_head2" && early=y
check "HS-46" "the help-listing lint is wired to unit-test AND regression, ahead of the build (GH #140)" 0 0 \
    "unit=$u_wired regression=$r_wired early=$early" \
    "unit=y" "regression=y" "early=y"

# --------------- the detached-thread lint must stay wired AND must fire (GH #328)
# Same exposure as HS-46. lint-thread-detach.sh self-tests its pattern, but nothing else
# proves it is still REACHED from both entry points or that its verdict still turns red
# on a tree with a stray `.detach()`. The second row runs the real lint against a
# throwaway tree (its optional root argument): one offending file must exit 1 and name
# the file, a tree holding only the sanctioned POSIX twin must exit 0.
DETACH_CMD_RE='^[[:space:]]*bash[[:space:]]+test/lint-thread-detach\.sh'
d_u=n; grep -qE "$DETACH_CMD_RE" <<<"$dry"     && d_u=y
d_r=n; grep -qE "$DETACH_CMD_RE" <<<"$dry_reg" && d_r=y
check "HS-96a" "the detached-thread lint is wired to unit-test AND regression (GH #328)" 0 0 \
    "unit=$d_u regression=$d_r" "unit=y" "regression=y"

DT="$T/detach-tree"
rm -rf "$DT"; mkdir -p "$DT/src/esp01/src" "$DT/src/other" "$DT/test"
echo 'void s() { std::thread(f).detach(); }' > "$DT/src/esp01/src/esp_socket_posix.cpp"
out_clean=$(timeout --kill-after=5s "${INVOKE_TIMEOUT}s" bash "$PROJECT_DIR/test/lint-thread-detach.sh" "$DT" 2>&1); rc_clean=$?
echo 'void s() { std::thread(f).detach(); }' > "$DT/src/other/stray.cpp"
out_bad=$(timeout --kill-after=5s "${INVOKE_TIMEOUT}s" bash "$PROJECT_DIR/test/lint-thread-detach.sh" "$DT" 2>&1); rc_bad=$?
check "HS-96b" "the detached-thread lint passes the sanctioned twin alone and fails, naming the file, on a stray .detach() (GH #328)" 1 $rc_bad "$out_bad" \
    "src/other/stray.cpp:1" "start_detached"
# test/ is in scope too (test binaries run under wine): a stray there alone must fail.
rm -f "$DT/src/other/stray.cpp"
echo 'void s() { std::thread(f).detach(); }' > "$DT/test/stray_test.cpp"
out_t=$(timeout --kill-after=5s "${INVOKE_TIMEOUT}s" bash "$PROJECT_DIR/test/lint-thread-detach.sh" "$DT" 2>&1); rc_t=$?
check "HS-96d" "...and fails on a stray .detach() under test/ alone (the lint scans test/, not only src/)" 1 $rc_t "$out_t" \
    "test/stray_test.cpp:1"
check "HS-96c" "...and exits 0 on the tree holding only the sanctioned twin" 0 $rc_clean "$out_clean" "clean"

# ------------- the ASCII-text lint must stay wired AND must fire (GH #382)
# Same exposure as HS-96. test/lint-ascii-text.sh self-tests its lexer on every run, but
# nothing else proves it is still REACHED from both entry points, or that its verdict still
# turns red on a tree with an em dash, or other non-ASCII text, in a string literal. The
# rows below run the real lint against throwaway trees (its optional root argument). Every
# non-ASCII byte and every backslash-u escape is built with printf, so this file needs
# neither.
ASCII_CMD_RE='^[[:space:]]*bash[[:space:]]+test/lint-ascii-text\.sh'
at_u=n; grep -qE "$ASCII_CMD_RE" <<<"$dry"     && at_u=y
at_r=n; grep -qE "$ASCII_CMD_RE" <<<"$dry_reg" && at_r=y
check "HS-97a" "the ASCII-text lint is wired to unit-test AND regression (GH #382)" 0 0 \
    "unit=$at_u regression=$at_r" "unit=y" "regression=y"

AT="$T/ascii-tree"
EMD=$(printf '\342\200\224')        # U+2014
BSL='\'
ascii_lint() { timeout --kill-after=5s "${INVOKE_TIMEOUT}s" bash "$PROJECT_DIR/test/lint-ascii-text.sh" "$AT" 2>&1; }
rm -rf "$AT"; mkdir -p "$AT/src" "$AT/test"
printf 'void f() { g("x %s y"); }\n' "$EMD" > "$AT/src/a.cpp"
out_a=$(ascii_lint); rc_a=$?
check "HS-97b" "the ASCII-text lint fails, naming file and line, on an em dash in a string literal (GH #382)" 1 $rc_a "$out_a" \
    "src/a.cpp:1" "em dash"
rm -f "$AT/src/a.cpp"
printf 'void f() { g("x %su2014 y"); }\n' "$BSL" > "$AT/src/b.cpp"
out_b=$(ascii_lint); rc_b=$?
check "HS-97c" "...and on the escaped spelling of it alone, which no byte search sees" 1 $rc_b "$out_b" \
    "src/b.cpp:1"
rm -f "$AT/src/b.cpp"
printf '// x %s y\n/* %s */\nvoid f() { g("x - y"); }\n' "$EMD" "$EMD" > "$AT/src/c.cpp"
out_c=$(ascii_lint); rc_c=$?
check "HS-97d" "...and exits 0 on a tree whose only em dashes are in comments" 0 $rc_c "$out_c" "clean"
# Rule B (other non-ASCII text in product sources) and its declarations. Rule B stops at
# src/esp01/test/, rule A does not: HS-97h pins both halves of that boundary.
ARW=$(printf '\342\206\222')        # U+2192
rm -f "$AT/src/c.cpp"
printf 'void f() { g("a %s b"); }\n' "$ARW" > "$AT/src/d.cpp"
out_e=$(ascii_lint); rc_e=$?
check "HS-97e" "the ASCII-text lint fails, naming file and line, on other non-ASCII text in a literal (GH #382)" 1 $rc_e "$out_e" \
    "src/d.cpp:1" "non-ASCII U+2192"
printf 'src/d.cpp\ta %s b\tfixture\n' "$ARW" > "$AT/test/lint-ascii-text.conf"
out_f=$(ascii_lint); rc_f=$?
check "HS-97f" "...and passes once test/lint-ascii-text.conf declares exactly that literal" 0 $rc_f "$out_f" "clean"
printf 'src/d.cpp\ta %s c\tfixture\n' "$ARW" > "$AT/test/lint-ascii-text.conf"
out_g=$(ascii_lint); rc_g=$?
check "HS-97g" "...and fails, naming the conf line, when a declaration matches no literal in its file" 1 $rc_g "$out_g" \
    "test/lint-ascii-text.conf:1" "src/d.cpp:1"
rm -rf "$AT"; mkdir -p "$AT/src/esp01/test" "$AT/test"
printf 'void t() { check("X", "a %s b"); }\n' "$EMD" > "$AT/src/esp01/test/t.cpp"
out_h1=$(ascii_lint)
em=$(grep -c 'src/esp01/test/t.cpp:1: em dash' <<<"$out_h1" || true)
printf 'void t() { check("X", "a %s b"); }\n' "$ARW" > "$AT/src/esp01/test/t.cpp"
out_h2=$(ascii_lint); rc_h2=$?
arrow=$(grep -c 'non-ASCII' <<<"$out_h2" || true)
check "HS-97h" "rule A covers src/esp01/test/ (an em dash there fails) and rule B does not (an arrow there passes)" 0 $rc_h2 \
    "em=$em arrow=$arrow" "em=1" "arrow=0"

# ------------- the developer-guide cite check must stay wired AND must fire (GH #430)
# test/lint-devguide-cites.pl is a prerequisite of docs-check (so of unit-test and regression).
# Nothing else proves it is still REACHED, or that its verdict turns red on a cite that moved,
# has no symbol to anchor it, or cannot be resolved. The rows below run the real script against
# throwaway trees (its optional root argument): a one-file code tree plus one guide page.
DGC_CMD_RE='^[[:space:]]*perl[[:space:]]+test/lint-devguide-cites\.pl'
dg_u=n; grep -qE "$DGC_CMD_RE" <<<"$dry"     && dg_u=y
dg_r=n; grep -qE "$DGC_CMD_RE" <<<"$dry_reg" && dg_r=y
check "HS-102" "the developer-guide cite check COMMAND (perl test/lint-devguide-cites.pl) is in the unit-test AND regression dry runs, not just its target name (GH #430)" 0 0 \
    "unit=$dg_u regression=$dg_r" "unit=y" "regression=y"

DG="$T/dg-tree"
dg_lint() { timeout --kill-after=5s "${INVOKE_TIMEOUT}s" perl "$PROJECT_DIR/test/lint-devguide-cites.pl" "$DG" 2>&1; }
dg_tree() {     # $1 = the page body; src/a.cpp holds `alpha` on line 3 and `beta` on line 4
    rm -rf "$DG"; mkdir -p "$DG/src/doc/developer-guide" "$DG/src/core" "$DG/src/video"
    printf 'int x;\nint y;\nvoid alpha() {}\nint beta = 1;\n' > "$DG/src/core/a.cpp"
    printf '// row QSRC-195\nint gamma;\nvoid delta() {}\n' > "$DG/src/core/t.cpp"
    printf 'int alphabet;\nvoid alpha() {}\n' > "$DG/src/core/w.cpp"
    printf 'int bar;\n' > "$DG/src/core/support.cpp"
    printf 'say("hello world");\nsay("Version 2");\nsay("-----");\nsay("abc abcd");\n' > "$DG/src/core/s.cpp"
    mkdir -p "$DG/test/fixtures/z88dk" "$DG/packaging" "$DG/src/doc/developer-guide/diagrams"
    printf 'int x;\n' > "$DG/test/fixtures/main.c"
    printf 'int q;\n' > "$DG/test/fixtures/z88dk/s.c"
    printf 'Name: alpha\n' > "$DG/packaging/x.spec"
    printf 'alpha:\n' > "$DG/Makefile"
    printf 'tmpAb12.asm:\nB\t2\nC3\n' > "$DG/test/fixtures/e.lis"
    mkdir -p "$DG/test/fixtures/p" "$DG/test/fixtures/q"
    printf 'one\n' > "$DG/test/fixtures/p/same.lis"; printf 'one\n' > "$DG/test/fixtures/q/same.lis"
    printf '%s\n' "$1" > "$DG/src/doc/developer-guide/p.md"
}
dg_tree 'It is `alpha()` (`src/core/a.cpp:3`) and `beta` is in `a.cpp:4`; vhdl is `foo` at `zxnext.vhd:99999`.'
out_a=$(dg_lint); rc_a=$?
check "HS-103" "an exact cite passes, a bare-name cite resolves uniquely, and a .vhd cite is out of scope by declaration" 0 $rc_a "$out_a" \
    "checked 2 cites, 0 failed, 1 out of scope"
dg_tree 'The function `alpha()` lives at `src/core/a.cpp:4`.'
out_b=$(dg_lint); rc_b=$?
check "HS-104" "a cite shifted by ONE line fails, naming page:line, the cite, the anchor and what the cited line holds" 1 $rc_b "$out_b" \
    "p.md:1: src/core/a.cpp:4 | alpha | int beta = 1;" "1 failed"
dg_tree 'The code is in `src/core/a.cpp:3`.'
out_c=$(dg_lint); rc_c=$?
check "HS-105" "a cite with no backticked identifier in its sentence fails as unanchored, and an identifier of the previous sentence does not anchor it" 1 $rc_c "$out_c" \
    "unanchored" "1 failed"
dg_tree 'The `alpha()` is here. It is in `src/core/a.cpp:3`.'
out_c2=$(dg_lint); rc_c2=$?
check "HS-106" "...the sentence boundary is enforced: an anchor in the previous sentence fails" 1 $rc_c2 "$out_c2" "unanchored"
dg_tree 'See `alpha()` at `src/core/missing.cpp:3` and at `src/core/a.cpp:99`.'
out_d=$(dg_lint); rc_d=$?
check "HS-107" "a cite of a file that does not exist, and a line past the end of one that does, both fail" 1 $rc_d "$out_d" \
    "not in the repository" "a.cpp has 4 lines" "2 failed"
dg_tree 'See `alpha()` at `x.cpp:3`.'
printf 'void alpha() {}\n' > "$DG/src/video/x.cpp"; printf 'void alpha() {}\n' > "$DG/src/core/x.cpp"
out_e=$(dg_lint); rc_e=$?
check "HS-108" "a bare name that matches two repo files fails as ambiguous, naming both candidates" 1 $rc_e "$out_e" \
    "ambiguous" "src/core/x.cpp" "src/video/x.cpp"
dg_tree 'The `beta` is in `src/core/a.cpp:3-4` and `alpha` in `a.cpp:1-2`, then `alpha()` in `a.cpp:3`, `:4` and `beta` in `:4`.'
out_f=$(dg_lint); rc_f=$?
check "HS-109" "a range passes when its anchor is inside it and fails when the anchor is one line outside; a bare :N resolves to the last file named on the page" 1 $rc_f "$out_f" \
    "a.cpp:1-2 | alpha" "src/core/a.cpp:4 | alpha" "2 failed"
dg_tree 'Before it, `alpha()` is at `:3`. Then `src/core/a.cpp` is named, and `beta` is at `:4`.'
out_g=$(dg_lint); rc_g=$?
check "HS-110" "a bare :N with no file named earlier on the page fails; one after a named file passes" 1 $rc_g "$out_g" \
    "no file named earlier" "checked 2 cites, 1 failed"
dg_tree 'See `alpha()` at `a.cpp:3,4`, and `beta` at `a.cpp:4` in
```
a.cpp:1
```
and `beta` at `zzz.foo:3`.'
out_h=$(dg_lint); rc_h=$?
check "HS-111" "a comma list and a cite of an unknown (non-repo, non-declared) file fail; a cite inside a fenced block is not read" 1 $rc_h "$out_h" \
    "comma list" "zzz.foo:3" "2 failed"
# The cases the first review found unchecked (R1..R6): each row below fails under the mutation
# of the script that removes the behaviour it pins.
dg_tree 'The `alph` is at `src/core/w.cpp:1` and `alpha` at `src/core/w.cpp:2`.'
out=$(dg_lint); rc=$?
check "HS-112" "the anchor is a WHOLE word: alph does not match a line holding only alphabet, alpha matches alpha()" 1 $rc "$out" \
    "src/core/w.cpp:1 | alph | int alphabet;" "checked 2 cites, 1 failed"
dg_tree 'x'
printf 'digraph g {\n    // `alpha()` is here, and it spans\n    // two lines, at `alpha()` (src/core/a.cpp:3).\n    n [label="x"];\n    // `beta` sits at src/core/a.cpp:3.\n}\n' > "$DG/src/doc/developer-guide/diagrams/d.dot"
out=$(dg_lint); rc=$?
check "HS-113" "a .dot page is read: a // comment block anchors over its lines, and a shifted cite there fails naming the .dot page" 1 $rc "$out" \
    "diagrams/d.dot:5: src/core/a.cpp:3 | beta" "checked 2 cites, 1 failed"
dg_tree 'The `alpha()` is at line 3 in `src/core/a.cpp`, and `beta` at line 4 of `src/core/a.cpp`. Next, `beta` is in `src/core/a.cpp` (line 3). And `alpha()` is at `src/core/a.cpp`, line 3.'
out=$(dg_lint); rc=$?
check "HS-114" "every prose form (line N in/of FILE, FILE (line N), FILE, line N) is checked: three hold their symbol, the shifted one fails" 1 $rc "$out" \
    "src/core/a.cpp:3 | beta" "checked 4 cites, 1 failed"
dg_tree 'Row `QSRC-195` is at `src/core/t.cpp:1`; `QSRC-196` is at `src/core/t.cpp:1`.'
out=$(dg_lint); rc=$?
check "HS-115" "a test ID is an anchor: it passes on a line holding it and fails on a line that does not" 1 $rc "$out" \
    "src/core/t.cpp:1 | QSRC-196" "checked 2 cites, 1 failed"
dg_tree 'See `src/core/a.cpp` and `src/core/t.cpp`, where `delta()` is at `:3`. See `src/core/a.cpp` and `src/core/t.cpp`, where `alpha()` is at `:3`.'
out=$(dg_lint); rc=$?
check "HS-116" "a bare :N after two different files binds to the LAST one (delta passes in t.cpp, alpha fails there)" 1 $rc "$out" \
    "src/core/t.cpp:3 | alpha" "checked 2 cites, 1 failed"
dg_tree 'See `src/core/a.cpp` and [the page](src/core/t.cpp). Then `alpha()` is at `:3`.'
out=$(dg_lint); rc=$?
check "HS-117" "a file named only in a markdown link target is not a mention: the bare :N still binds to a.cpp" 0 $rc "$out" \
    "checked 1 cites, 0 failed"
dg_tree 'The `x` is at `main.c:17` (a program position), and `x` at `test/fixtures/main.c:1`, and `y` at `test/fixtures/main.c:2`.'
out=$(dg_lint); rc=$?
check "HS-118" "a BARE example-program name is out of scope; the same name with a directory is a repo cite and is checked" 1 $rc "$out" \
    "test/fixtures/main.c:2 | y" "checked 2 cites, 1 failed, 1 out of scope"
dg_tree 'In `main.c:17`, `alpha()` is at `:3`. In `zxnext.vhd:5`, `foo` is at `:7`.'
out=$(dg_lint); rc=$?
check "HS-119" "a bare :N bound to an example-program name or to an external file FAILS (name the file)" 1 $rc "$out" \
    "an example-program name: name the file" "an external file: name the file" "2 failed"
dg_tree '| a | `src/core/a.cpp` |
| `alpha()` | `:3` |

`beta` is on `:4`.'
out=$(dg_lint); rc=$?
check "HS-120" "a whole table is ONE paragraph for a bare :N, and a bare :N in a paragraph that names no file fails even if an earlier paragraph did" 1 $rc "$out" \
    "p.md:4: :4 | - | bare line cite with no file named earlier in its paragraph" "checked 2 cites, 1 failed"
dg_tree 'The `q` is at `test/fixtures/z88dk/s.c:1`, `z` at `test/fixtures/z88dk/s.c:1`, and `foo` at `support.cpp:1`.'
out=$(dg_lint); rc=$?
check "HS-121" "a path under the repo's own z88dk/ fixtures tree and a bare name that a repo file also has are CHECKED, never external" 1 $rc "$out" \
    "s.c:1 | z" "support.cpp:1 | foo" "checked 3 cites, 2 failed, 0 out of scope"
dg_tree 'The `alpha` is in `packaging/x.spec:1`, `Makefile:1` and `src/core/a.cpp`:3, but `beta` is not in `src/core/a.mm:4`, nor at `src/core/a.cpp`:3.'
out=$(dg_lint); rc=$?
check "HS-122" "any extension with a directory, Makefile and a colon outside the code span are all cites: three hold, a missing .mm file and a shifted cite fail" 1 $rc "$out" \
    "src/core/a.mm:4" "not in the repository" "src/core/a.cpp:3 | beta" "checked 5 cites, 2 failed"
dg_tree 'From `test/fixtures/e.lis` (lines 1-2 and 3):

```
tmpXXXXXXXX.asm:
B<TAB>2
```
```
C3
```'
out=$(dg_lint); rc=$?
check "HS-123" "an excerpt after a lines phrase equals the cited lines across several blocks, with the XXXXXXXX and <TAB> conventions" 0 $rc "$out" \
    "checked 1 cites, 0 failed"
dg_tree 'From `test/fixtures/e.lis` (lines 1-3):

```
tmpXXXXXXXX.asm:
B<TAB>2
CX
```'
out=$(dg_lint); rc=$?
dg_tree 'From `test/fixtures/e.lis` (lines 1-3):

```
tmpXXXXXXXX.asm:
B2
```'
out_b=$(dg_lint); rc_b=$?
dg_tree 'From `test/fixtures/e.lis` (the number is the line in the file):

```
2:B3
```'
out_c=$(dg_lint); rc_c=$?
check "HS-124" "a changed excerpt row, an excerpt with the wrong number of rows and a changed numbered row each FAIL, naming the row" 1 $(( rc == 1 && rc_b == 1 && rc_c == 1 ? 1 : 0 )) \
    "$out"$'\n'"$out_b"$'\n'"$out_c" "excerpt row 3" "cites 3 lines, the excerpt shows 2" "excerpt line 2"
dg_tree 'The `alpha()` is at `src/core/a.cpp:3`.

```
never closed'
out=$(dg_lint); rc=$?
check "HS-125" "a fence that is never closed FAILS, so it cannot hide the rest of a page" 1 $rc "$out" "never closed"
dg_tree 'Text.

````
```
src/core/a.cpp:99
```
````

The `beta` is at `src/core/a.cpp:3`.'
out=$(dg_lint); rc=$?
check "HS-126" "a closing fence must be as long as its opening one: a three-backtick line inside a four-backtick fence does not end it, so the prose after the fence is read" 1 $rc "$out" \
    "src/core/a.cpp:3 | beta" "checked 1 cites, 1 failed"
# Round 2 of the review (R2-1..R2-6): an unresolvable file is still the file a phrase binds to.
dg_tree 'The `alpha` is in `src/core/gone.cpp`, line 3.'
out=$(dg_lint); rc=$?
check "HS-127" "a lines phrase after a file that does not exist FAILS (a deleted or renamed file cannot go silent)" 1 $rc "$out" \
    "not in the repository" "1 failed"
dg_tree 'In `src/core/a.cpp`, see `alpha` in `src/core/gone.cpp`, line 3.'
out=$(dg_lint); rc=$?
check "HS-128" "a lines phrase after a.cpp and then gone.cpp binds to gone.cpp and fails; it is not checked against a.cpp" 1 $rc "$out" \
    "src/core/gone.cpp:3" "not in the repository"
dg_tree 'In `src/core/a.cpp` and `src/core/gone.cpp`, `alpha` is at `:3`.'
out=$(dg_lint); rc=$?
check "HS-129" "a bare :N after a.cpp and then gone.cpp binds to gone.cpp and fails (unresolvable), not to a.cpp" 1 $rc "$out" \
    "(src/core/gone.cpp)" "an unresolvable name: name the file"
dg_tree 'From `test/fixtures/nosuch.lis` (lines 1-2):

```
one
two
```'
out=$(dg_lint); rc=$?
check "HS-130" "an excerpt pointer to a fixture that does not exist FAILS instead of leaving the excerpt unverified" 1 $rc "$out" \
    "test/fixtures/nosuch.lis:1" "not in the repository"
dg_tree 'The sjasmplus manual, `docs/documentation.xml` chapter `c_sld_data`, line 5479.'
out=$(dg_lint); rc=$?
check "HS-131" "the sjasmplus manual (docs/documentation.xml) is a declared external file: its line cite is out of scope, not unresolvable" 0 $rc "$out" \
    "checked 0 cites, 0 failed, 1 out of scope"
dg_tree 'The `alpha()` is in `src/core/a.cpp`, see the fixtures in `src/core`, line 3.'
out=$(dg_lint); rc=$?
check "HS-132" "a token naming a repo directory is no file: a lines phrase after it binds to the file before it" 0 $rc "$out" \
    "checked 1 cites, 0 failed"
dg_tree '| `src/core/a.cpp` | b |
|---|---|
| `alpha` | x |
| y | `src/core/a.cpp:3` |'
out=$(dg_lint); rc=$?
check "HS-133" "a table row ends the sentence for the anchor search: an earlier row's symbol does not anchor a later row's cite" 1 $rc "$out" \
    "unanchored" "1 failed"
dg_tree 'From `same.lis` (the number is the line in the file):

```
1:one
```'
out=$(dg_lint); rc=$?
check "HS-134" "a numbered excerpt of an ambiguous file name FAILS, naming the candidates (first one visible)" 1 $rc "$out" \
    "ambiguous" "test/fixtures/p/same.lis"
dg_tree 'In `src/core/a.cpp`, `alpha` is at `:3,4`.'
out=$(dg_lint); rc=$?
check "HS-135" "a bare comma list of lines FAILS as a comma list" 1 $rc "$out" "comma list of lines"
dg_tree 'Text.

```
src/core/a.cpp:99
~~~

The `alpha()` is at `src/core/a.cpp:3`.'
out=$(dg_lint); rc=$?
check "HS-136" "a backtick fence is not closed by a tilde line: it is reported unclosed" 1 $rc "$out" "never closed"
dg_tree 'Text.

~~~
src/core/a.cpp:99
~~~

The `alpha()` is at `src/core/a.cpp:3`.'
out=$(dg_lint); rc=$?
check "HS-137" "a tilde fence is a fence: its content is not read, and the prose after it is" 0 $rc "$out" \
    "checked 1 cites, 0 failed"
dg_tree 'Here the number is the line in the file:

```
2:B3
```'
out=$(dg_lint); rc=$?
check "HS-138" "a numbered excerpt in a paragraph that names no file FAILS" 1 $rc "$out" \
    "no file named in the paragraph above it"
dg_tree 'From `test/fixtures/e.lis` (the number is the line in the file):

```
2:B<TAB>2
```'
out=$(dg_lint); rc=$?
check "HS-139" "a numbered excerpt uses the <TAB> convention too" 0 $rc "$out" \
    "checked 1 cites, 0 failed"
# Round 3 (the 17-line shift of emulator.cpp that the gate missed): a cite is attached to the
# symbol in ITS parenthesis, or the one right before the parenthesis; never to a symbol that
# merely appears elsewhere in the sentence.
dg_tree 'The emulator asks `beta`, two compares, first in `alpha()`'"'"'s armed block (`src/core/a.cpp:3`).'
out=$(dg_lint); rc=$?
check "HS-140" "a parenthesised cite after text that is not its symbol FAILS even though the sentence's nearest symbol (alpha) is on the line" 1 $rc "$out" \
    "unanchored" "in the cite's parenthesis" "1 failed"
dg_tree 'It is in `alpha()` (`src/core/a.cpp:3`) and in `beta` for a Step (`:4`).'
out=$(dg_lint); rc=$?
check "HS-141" "a bare :N continuation in a second parenthesis with no symbol of its own FAILS; the first parenthesis (symbol right before it) passes" 1 $rc "$out" \
    "p.md:1: :4 | - | unanchored" "checked 2 cites, 1 failed"
dg_tree 'The `alpha()` and `beta` differ, see `gamma` at `src/core/a.cpp:3`.'
out=$(dg_lint); rc=$?
check "HS-142" "a symbol elsewhere in the sentence that happens to be on the cited line does not anchor a cite attached to another symbol" 1 $rc "$out" \
    "src/core/a.cpp:3 | gamma" "1 failed"
dg_tree 'The `alpha()` (`src/core/a.cpp:3`), and **Then `beta`** (`src/core/a.cpp:4`), and the flag (`gamma`, `src/core/a.cpp:3`).'
out=$(dg_lint); rc=$?
check "HS-143" "a symbol right before the parenthesis (also through ** markup) anchors it; a symbol inside the parenthesis anchors it and nothing else does" 1 $rc "$out" \
    "src/core/a.cpp:3 | gamma" "checked 3 cites, 1 failed"
dg_tree 'It is (`alpha()`, `src/core/a.cpp:3` and `:3`).'
out=$(dg_lint); rc=$?
check "HS-144" "a bare :N continuation inside a parenthesis that has its symbol passes" 0 $rc "$out" \
    "checked 2 cites, 0 failed"
# Round 4 (review 4): the narrowing behaviours of the parenthesis rule, and the .dot grouping.
dg_tree 'The `alpha()` (`beta`, `src/core/a.cpp:3`).'
out=$(dg_lint); rc=$?
check "HS-145" "a symbol INSIDE the parenthesis wins over the span before it: beta is not on the line, so the cite fails although alpha() is" 1 $rc "$out" \
    "src/core/a.cpp:3 | beta" "1 failed"
dg_tree 'The `beta` (the `alpha` flag, read (`src/core/a.cpp:3`)).'
out=$(dg_lint); rc=$?
check "HS-146" "the INNERMOST parenthesis is the scope: an outer parenthesis's symbol does not anchor a cite in a nested one" 1 $rc "$out" \
    "unanchored" "1 failed"
dg_tree 'x'
printf 'digraph g {\n    // `alpha()` is here, and it is at\n    // src/core/a.cpp:3.\n    n [label="x"];\n    // `beta` is here, and it is at\n    // src/core/a.cpp:3.\n}\n' > "$DG/src/doc/developer-guide/diagrams/d.dot"
out=$(dg_lint); rc=$?
check "HS-147" "consecutive // comment lines are one sentence block in a .dot page: a bare cite on the second line takes its symbol from the first (pass), a wrong one fails" 1 $rc "$out" \
    "diagrams/d.dot:6: src/core/a.cpp:3 | beta" "checked 2 cites, 1 failed"
dg_tree 'The `alpha()` (`src/core/a.cpp:3`), set at `src/core/a.cpp:3`.'
out=$(dg_lint); rc=$?
check "HS-148" "a closed parenthesis ends its scope: a later cite in the same sentence is anchored by the sentence's nearest symbol again" 0 $rc "$out" \
    "checked 2 cites, 0 failed"
dg_tree 'It is set by `alpha()` (`src/core/a.cpp:3` and `:3`), and by `beta` (`src/core/a.cpp:4` and `:3`).'
out=$(dg_lint); rc=$?
check "HS-149" "a cite span inside a parenthesis is not a symbol of its own: a second cite there is anchored by the span before the parenthesis too (and fails on its own line)" 1 $rc "$out" \
    "src/core/a.cpp:3 | beta" "checked 4 cites, 1 failed"
dg_tree 'The `alpha()` (`QSRC-196`, `src/core/a.cpp:3`).'
out=$(dg_lint); rc=$?
dg_tree 'The `alpha()` (`QSRC-195`, `src/core/t.cpp:1`).'
out_b=$(dg_lint); rc_b=$?
check "HS-150" "a test ID inside the parenthesis is its own symbol: it fails where the ID is not on the line (alpha() is), and passes where it is" 1 $(( rc == 1 && rc_b == 0 ? 1 : 0 )) \
    "$out"$'\n'"$out_b" "src/core/a.cpp:3 | QSRC-196" "checked 1 cites, 1 failed" "checked 1 cites, 0 failed"
dg_tree 'The `main()` (`"hello world"`, `src/core/s.cpp:1`) and `main()` (`"goodbye"`, `src/core/s.cpp:1`) and `main()` (`"version 2"`, `src/core/s.cpp:2`).'
out=$(dg_lint); rc=$?
check "HS-151" "a backticked string literal anchors a cite when its text is on the cited line (hello world passes), fails when it is not (goodbye), and the match is case-sensitive (version 2 against Version 2)" 1 $rc "$out" \
    "src/core/s.cpp:1 | goodbye" "src/core/s.cpp:2 | version 2" "checked 3 cites, 2 failed"
dg_tree 'The `alpha()` flag (set early) is read at `src/core/a.cpp:3`.'
out=$(dg_lint); rc=$?
check "HS-152" "a closed parenthesis earlier in the sentence does not turn a later cite into a parenthesised one: the nearest symbol still anchors it" 0 $rc "$out" \
    "checked 1 cites, 0 failed"
dg_tree 'Here is the (`" "`, `src/core/s.cpp:1`) and the (`"y"`, `src/core/s.cpp:1`) and the (`"ab"`, `src/core/s.cpp:1`) and the (`"----"`, `src/core/s.cpp:3`) and the (`"abc"`, `src/core/s.cpp:4`) and the (`"abcd"`, `src/core/s.cpp:4`).'
out=$(dg_lint); rc=$?
check "HS-153" "a quoted text of fewer than 4 characters, or with no letter or digit, does not anchor a cite: five fail as unanchored ("----" is 4 characters with no letter or digit; "abc" is one character short) and "abcd", exactly 4 characters, anchors" 1 $rc "$out" \
    "unanchored" "checked 6 cites, 5 failed"
dg_tree 'The `main()` (`"Version 2"`, `src/core/s.cpp:1-2`) and `main()` (`"hello world"`, `src/core/s.cpp:1-2`).'
out=$(dg_lint); rc=$?
check "HS-154" "a quoted text on the LAST line of a range anchors it (the range rule holds for literals), as on its first line" 0 $rc "$out" \
    "checked 2 cites, 0 failed"
dg_tree 'The `alpha()` is at `src/core/a.cpp:3`.'
DUMPF="$T/dg-dump.txt"; rm -f "$DUMPF"
out=$(JNEXT_CITES_DUMP="$DUMPF" timeout --kill-after=5s "${INVOKE_TIMEOUT}s" perl "$PROJECT_DIR/test/lint-devguide-cites.pl" "$DG" 2>&1); rc=$?
dumped=$(cat "$DUMPF" 2>/dev/null | tr '\t' '|')
check "HS-155" "JNEXT_CITES_DUMP writes one OK row per checked repository cite, so the merge-time map procedure cannot silently go empty" 0 $rc "$out"$'\n'"$dumped" \
    "OK|src/doc/developer-guide/p.md:1|src/core/a.cpp:3"
rm -f "$DUMPF"
dg_tree 'The `get_int_param()` (`skoolkit/ctlparser.py:119`) and `ImportSymbolsScript.py:35` are the pinned foreign tools, but `skoolkit/other.py:3` is not declared.'
out=$(dg_lint); rc=$?
check "HS-156" "the pinned foreign tools (skoolkit ctlparser/__init__/sna2skool, Ghidra ImportSymbolsScript) are declared external; another skoolkit file is not" 1 $rc "$out" \
    "skoolkit/other.py:3" "checked 1 cites, 1 failed, 2 out of scope"
rm -rf "$DG"

# ------------- worktree-bootstrap must not call an unprovisioned tree "ready" (GH #149)
# `git worktree add` does not populate submodules, so a fresh worktree has an EMPTY
# third_party/spdlog — and the target CLAUDE.md sends every agent through first printed
# "worktree-bootstrap: ready." over it. The build usually self-heals (CMakeLists.txt
# inits submodules at configure time), which is exactly why nothing else catches this:
# it fails only when that fetch cannot run — offline, sandboxed, or a transient GitHub
# failure — and CMake's init failure is a message(WARNING), so configure then dies at
# add_subdirectory(third_party/spdlog). The claim under test is the readiness verdict,
# not the build.
#
# The REAL Makefile runs against a throwaway fixture tree (`make -C <fixture> -f <real
# Makefile>`), the way the packaging sub-tests sandbox the real scripts: there is no
# hand-maintained copy of the recipe to drift. HOME is redirected at a fixture SD master
# so the SD branch stays "ok" and the verdict line reflects the submodule alone.
# MAKEFLAGS is cleared and the invocation bounded for the same reasons as HS-45/46.
WTB="$T/wtb"
wtb_fixture() {   # wtb_fixture <populated:y|n>
    rm -rf "$WTB"
    mkdir -p "$WTB/roms" "$WTB/third_party/spdlog" "$WTB/home/.jnext/sdcard/test-suite/sdcard"
    : > "$WTB/roms/nextboot.rom"
    : > "$WTB/home/.jnext/sdcard/test-suite/sdcard/jnext-sdcard.img"
    printf '[submodule "third_party/spdlog"]\n\tpath = third_party/spdlog\n\turl = https://example.invalid/spdlog.git\n' \
        > "$WTB/.gitmodules"
    [[ "$1" == y ]] && : > "$WTB/third_party/spdlog/CMakeLists.txt"
    return 0
}
run_wtb() {
    MAKEFLAGS= HOME="$WTB/home" timeout --kill-after=5s "${INVOKE_TIMEOUT}s" \
        make -C "$WTB" -f "$PROJECT_DIR/Makefile" --no-print-directory worktree-bootstrap 2>&1
}

# Reported, not failed: the condition self-heals wherever the network is up, so exit 0
# is the contract (the SD master below behaves the same way). "not ready yet" and
# "ready." are the two arms of one if/else, so asserting the first proves the second
# did not print.
wtb_fixture n
out=$(run_wtb); rc=$?
check "HS-47" "worktree-bootstrap: an EMPTY submodule is reported, and the tree is not called ready (GH #149)" 0 $rc "$out" \
    "missing" "git submodule(s):" "third_party/spdlog" \
    "git submodule update --init --recursive" \
    "worktree-bootstrap: not ready yet"

# The other arm, from the same fixture: populating the submodule must flip the verdict.
# Without this row HS-47 would also pass on a target that printed "not ready" always.
wtb_fixture y
out=$(run_wtb); rc=$?
check "HS-48" "worktree-bootstrap: a POPULATED submodule reports ok and reaches ready (GH #149)" 0 $rc "$out" \
    "1 git submodule(s) populated" \
    "worktree-bootstrap: ready."

# ---------------- the trap lint must stay wired to the regression preflight (GH #153)
# Third instance of the HS-45/HS-46 shape, one entry point over. lint-traps.sh
# self-tests its own 86-case table on every invocation, so it can prove it still
# DETECTS a stray trap; nothing but this row proves it is still REACHED, and that its
# verdict still turns the preflight row red. Deleting the four-line `if bash
# .../lint-traps.sh` block from scripts/00-preflight-lint.sh restores the un-gated state
# with a leak that only shows up as ~/.jnext/runs/ filling a disk — the exact silence
# GH #153 was filed about.
#
# The row-count witness in regression.sh (`3 lint + 1 sdcard-provision + ...`) is a
# SECOND, independent check that catches the deletion too, but only via the total: it
# says a row went missing, not which, and it cannot see the call surviving with its exit
# status ignored. Both halves below close that.
#
# Driven through the REAL scripts/00-preflight-lint.sh (executed standalone — every row
# script is standalone-runnable by design), so the property proven is the wiring and not
# a restatement of the lint. JNEXT_LINT_TRAPS_DIR aims the lint at a fixture directory;
# it exists for this row alone and regression.sh never sets it.
LT_FIX="$T/lint-traps"
rm -rf "$LT_FIX"; mkdir -p "$LT_FIX/clean" "$LT_FIX/dirty"
: > "$LT_FIX/clean/row-func.sh"
printf '#!/usr/bin/env bash\ntrap %s EXIT\n' "'rm -rf \"\$W\"'" > "$LT_FIX/dirty/row-func.sh"
run_preflight_lint() {   # run_preflight_lint <clean|dirty>
    JNEXT_LINT_TRAPS_DIR="$LT_FIX/$1" timeout --kill-after=5s "${INVOKE_TIMEOUT}s" \
        bash "$PROJECT_DIR/test/00regression/scripts/00-preflight-lint.sh" 2>&1
}

# A clean fixture must reach the lint (its own "[lint-traps] scanned:" line is printed
# by lint-traps.sh, so seeing it proves the script actually ran) and pass, giving the
# preflight its documented 8 rows (assertions, traps, timeouts, hardcoded paths,
# debug-headers, pipe-grepq, sed-i, user-card — GH #204 added the third, the unescalated-timeout lint the
# fourth, GH #276 B0's published-header include-graph lint the fifth and the quiet-grep
# pipe lint the sixth and the bare in-place sed lint the seventh and the user-card lint (GH #555) the eighth; this count is deliberately pinned, so adding a ninth fails here
# first).
out=$(run_preflight_lint clean); rc=$?
check "HS-49a" "the trap lint is reached from the regression preflight, as row 2 (GH #153)" 0 $rc \
    "$out" "[lint-traps] scanned:" "no row script installs its own trap" "Pass: 8"

# The other arm: an offending fixture must turn that row red and fail the preflight.
# Without it HS-49a would also pass on a call whose exit status was discarded.
out=$(run_preflight_lint dirty); rc=$?
check "HS-49b" "an offending row script FAILS the preflight, not just the lint (GH #153)" 1 $rc \
    "$out" "a row script installs its own trap" "Fail: 1"

# ------------- the unescalated-timeout lint must stay wired to the same preflight
# Fourth instance of the HS-45/HS-46/HS-49 shape. test/lint-timeouts.sh self-tests its
# own 64-case table on every invocation, so it can prove it still DETECTS a bare
# `timeout`; nothing but these two rows proves it is still REACHED and that its verdict
# still turns the preflight row red. The failure it guards leaves no trace in any
# count: a `timeout N` that cannot escalate lets a wedged process outlive its row and
# load the box underneath the pacing-bound rows, which then report a FAIL nobody can
# reproduce. Deleting the four-line `if bash .../lint-timeouts.sh` block restores that
# silence, and the row-count witness in regression.sh only says a row went missing —
# not which, and not that the call survived with its status ignored.
#
# JNEXT_LINT_TIMEOUTS_DIR aims the lint at a fixture directory; it exists for these two
# rows alone and regression.sh never sets it.
LTO_FIX="$T/lint-timeouts"
rm -rf "$LTO_FIX"; mkdir -p "$LTO_FIX/clean" "$LTO_FIX/dirty"
printf '#!/usr/bin/env bash\ntimeout --foreground --kill-after=5s 60s jnext\n' > "$LTO_FIX/clean/row-func.sh"
printf '#!/usr/bin/env bash\ntimeout 60 jnext\n'                              > "$LTO_FIX/dirty/row-func.sh"
run_preflight_timeouts() {   # run_preflight_timeouts <clean|dirty>
    JNEXT_LINT_TIMEOUTS_DIR="$LTO_FIX/$1" timeout --kill-after=5s "${INVOKE_TIMEOUT}s" \
        bash "$PROJECT_DIR/test/00regression/scripts/00-preflight-lint.sh" 2>&1
}

out=$(run_preflight_timeouts clean); rc=$?
check "HS-56a" "the unescalated-timeout lint is reached from the regression preflight, as row 3" 0 $rc \
    "$out" "[lint-timeouts] scanned:" "every 'timeout' escalates to SIGKILL" "Pass: 8"

# The other arm: a bare `timeout` must turn that row red and fail the whole preflight.
# Without it HS-56a would also pass on a call whose exit status was discarded.
out=$(run_preflight_timeouts dirty); rc=$?
check "HS-56b" "a bare 'timeout' FAILS the preflight, not just the lint" 1 $rc \
    "$out" "runs 'timeout' with no escalation" "Fail: 1"

# ------------- the published-header include-graph lint must stay wired to the preflight
# Fifth instance of the HS-45/HS-46/HS-49/HS-56 shape, and it exists for the reason the
# lint itself does. Epic #276's defining property — a debugger frontend never holds an
# `Emulator*` — had NO gate at all: the four published headers cited design §9's
# `grep -l 'core/emulator.h' src/debugger/*.cpp`, which greps the Qt panels and says
# nothing about them, and `#include "core/emulator.h"` in inspect.h compiled clean.
# test/lint-debug-headers.sh closes that, and these two rows are the only thing proving
# it is still REACHED and that its verdict still turns the preflight row red: deleting
# the four-line `if bash .../lint-debug-headers.sh` block from
# scripts/00-preflight-lint.sh restores the un-gated state, and the row-count witness in
# regression.sh only says a row went missing, not which.
#
# The fixture is a SYMLINK FARM of the real src/ (`cp -as`) with one header overlaid, so
# the dirty arm poisons `debug/inspect.h` alone while every other header — including the
# `debug/result.h` the lint's own positive control looks for — stays the real file.
# JNEXT_LINT_DEBUG_HEADERS_SRC aims the lint at it and regression.sh never sets it.
DBH_FIX="$T/lint-debug-headers"
rm -rf "$DBH_FIX"; mkdir -p "$DBH_FIX"
cp -as "$PROJECT_DIR/src" "$DBH_FIX/clean"
cp -as "$PROJECT_DIR/src" "$DBH_FIX/dirty"
# Write to a temp file and MOVE it into place, rather than `rm -f` then redirect.
# The positional form works only because the `rm` runs first: a redirect into a
# path that is still a symlink FOLLOWS it and would truncate the real
# src/debug/inspect.h in the working tree. `mv` replaces the link itself, so the
# safety is structural rather than a property of statement order.
{ printf '#include "core/emulator.h"\n'; cat "$PROJECT_DIR/src/debug/inspect.h"; } \
    > "$DBH_FIX/poisoned-inspect.h"
mv -f "$DBH_FIX/poisoned-inspect.h" "$DBH_FIX/dirty/debug/inspect.h"
run_preflight_debug_headers() {   # run_preflight_debug_headers <clean|dirty>
    JNEXT_LINT_DEBUG_HEADERS_SRC="$DBH_FIX/$1" timeout --kill-after=5s "${INVOKE_TIMEOUT}s" \
        bash "$PROJECT_DIR/test/00regression/scripts/00-preflight-lint.sh" 2>&1
}

out=$(run_preflight_debug_headers clean); rc=$?
check "HS-57a" "the published-header include-graph lint is reached from the regression preflight, as row 5 (GH #276)" 0 $rc \
    "$out" "published header(s) checked" "no published debug header reaches a forbidden dependency" "Pass: 8"

# The other arm: a forbidden include must turn that row red and fail the whole preflight.
# Without it HS-57a would also pass on a call whose exit status was discarded — which is
# exactly how the two guards below shipped dead.
out=$(run_preflight_debug_headers dirty); rc=$?
check "HS-57b" "a forbidden include in a published header FAILS the preflight, not just the lint (GH #276)" 1 $rc \
    "$out" "reaches a FORBIDDEN dependency" "core/emulator.h" "Fail: 1"

# HS-57d (GH #513, epic #486 R0.1): `debug/target.h` is one of the published headers the lint gates. Poison it
# the same way (the `mv` technique above: a redirect into the symlink farm would truncate the real header) in
# a THIRD farm and the lint must exit 1 and NAME it. This is what kills "target.h dropped from HEADERS": with
# the header unlisted the poisoned copy is never preprocessed, the lint passes, and this row goes red.
cp -as "$PROJECT_DIR/src" "$DBH_FIX/dirty-target"
{ printf '#include "core/emulator.h"\n'; cat "$PROJECT_DIR/src/debug/target.h"; } \
    > "$DBH_FIX/poisoned-target.h"
mv -f "$DBH_FIX/poisoned-target.h" "$DBH_FIX/dirty-target/debug/target.h"
out=$(JNEXT_LINT_DEBUG_HEADERS_SRC="$DBH_FIX/dirty-target" timeout --kill-after=5s "${INVOKE_TIMEOUT}s" \
          bash "$PROJECT_DIR/test/lint-debug-headers.sh" 2>&1); rc=$?
check "HS-57d" "a forbidden include in debug/target.h FAILS the include-graph lint and names it (GH #513)" 1 $rc \
    "$out" "debug/target.h reaches a FORBIDDEN dependency" "core/emulator.h"

# ------------- the quiet-grep pipe lint must stay wired to the same preflight
# Sixth instance of the shape. test/lint-pipe-grepq.sh self-tests its own case table on
# every invocation, so it can prove it still DETECTS `producer | grep -q`; only these two
# rows prove it is still REACHED and that its verdict still turns the preflight row red.
# What it guards fails nothing on its own: a row whose `echo "$out" | grep -q` loses to
# SIGPIPE under load flips its verdict, and the next solo run passes.
# JNEXT_LINT_PIPE_GREPQ_DIR aims the lint at a fixture directory; it exists for these
# two rows alone and regression.sh never sets it.
LPG_FIX="$T/lint-pipe-grepq"
rm -rf "$LPG_FIX"; mkdir -p "$LPG_FIX/clean" "$LPG_FIX/dirty"
printf '#!/usr/bin/env bash\ngrep -q "x" <<<"$out"\n'    > "$LPG_FIX/clean/row-func.sh"
printf '#!/usr/bin/env bash\necho "$out" | grep -q "x"\n' > "$LPG_FIX/dirty/row-func.sh"
run_preflight_pipe_grepq() {   # run_preflight_pipe_grepq <clean|dirty>
    JNEXT_LINT_PIPE_GREPQ_DIR="$LPG_FIX/$1" timeout --kill-after=5s "${INVOKE_TIMEOUT}s" \
        bash "$PROJECT_DIR/test/00regression/scripts/00-preflight-lint.sh" 2>&1
}

out=$(run_preflight_pipe_grepq clean); rc=$?
check "HS-67a" "the quiet-grep pipe lint is reached from the regression preflight, as row 6" 0 $rc \
    "$out" "[lint-pipe-grepq] scanned:" "no pipeline ends in a quiet grep" "Pass: 8"

# The other arm: an offending pipe must turn that row red and fail the whole preflight.
out=$(run_preflight_pipe_grepq dirty); rc=$?
check "HS-67b" "a pipe into grep -q FAILS the preflight, not just the lint" 1 $rc \
    "$out" "a pipeline ends in a quiet grep under pipefail" "Fail: 1"

# ------------- the bare in-place sed lint must stay wired to the same preflight
# Seventh instance of the shape. test/lint-sed-inplace.sh self-tests its case table on
# every invocation; only these two rows prove it is still REACHED and that its verdict
# still turns the preflight row red. What it guards fails nothing on Linux: BSD sed
# (macOS) rejects `sed -i 's/a/b/' f`, and only CI's macos-regression sees it.
# JNEXT_LINT_SED_I_DIR aims the lint at a fixture directory (these rows alone).
LSI_FIX="$T/lint-sed-i"
rm -rf "$LSI_FIX"; mkdir -p "$LSI_FIX/clean" "$LSI_FIX/dirty"
printf '#!/usr/bin/env bash\nsed "s/a/b/" f >f.new && mv f.new f\n' > "$LSI_FIX/clean/row-func.sh"
printf '#!/usr/bin/env bash\nsed -i "s/a/b/" f\n'                  > "$LSI_FIX/dirty/row-func.sh"
run_preflight_sed_i() {   # run_preflight_sed_i <clean|dirty>
    JNEXT_LINT_SED_I_DIR="$LSI_FIX/$1" timeout --kill-after=5s "${INVOKE_TIMEOUT}s" \
        bash "$PROJECT_DIR/test/00regression/scripts/00-preflight-lint.sh" 2>&1
}

out=$(run_preflight_sed_i clean); rc=$?
check "HS-170a" "the bare in-place sed lint is reached from the regression preflight, as row 7" 0 $rc \
    "$out" "[lint-sed-i] scanned:" "no test script uses a bare in-place sed" "Pass: 8"

out=$(run_preflight_sed_i dirty); rc=$?
check "HS-170b" "a bare sed -i FAILS the preflight, not just the lint (BSD sed rejects it)" 1 $rc \
    "$out" "a test script runs a bare in-place sed" "Fail: 1"

# ---- the suites boot their OWN card, never the user's (GH #555) ----
# The master gate deletes and re-derives its card whenever the distribution or the recipe moves, so
# when its card was the user's ~/.jnext/sdcard/jnext-sdcard.img, a developer who kept an
# older card or saved files on it lost them to `make unit-test`. The test master is now
# ~/.jnext/sdcard/test-suite/sdcard/. Oracle: the issue's requirement that no test or build step
# touch the user's card (a sentinel card with an OLD distribution and a drifted hash must come out
# byte-identical, same mode and mtime).
TSD="$T/tsd"; rm -rf "$TSD"; mkdir -p "$TSD/home/.jnext/sdcard" "$TSD/bin" "$TSD/shim"
TSD_CARD="$TSD/home/.jnext/sdcard/jnext-sdcard.img"
printf USER > "$TSD_CARD"; printf 'sn-emulator-24.11.zip\n' > "$TSD_CARD.distro"; printf '1\n' > "$TSD_CARD.recipe"
printf '%s  jnext-sdcard.img\n' "$(printf OTHER | sha256sum | cut -d' ' -f1)" > "$TSD_CARD.sha256"
chmod 0444 "$TSD_CARD"; touch -d '2020-01-02 03:04:05' "$TSD_CARD"
tsd_sig() { stat -c '%s:%a:%Y' "$TSD_CARD"; printf '%s ' "$(cat "$TSD_CARD.distro")" "$(cat "$TSD_CARD.sha256")" "$(cat "$TSD_CARD.recipe")"; }
TSD_SIG=$(tsd_sig)
TSD_WANT=$(JNEXT_REGRESSION_LIB_NO_INIT=1 bash -c "PROJECT_DIR='$PROJECT_DIR'; source '$PROJECT_DIR/test/00regression/test-functions.inc'; echo \"\$(sd_expected_recipe) \$(sd_expected_distro)\"")
cat > "$TSD/bin/jnext-stub" <<STUB
#!/usr/bin/env bash
d="\$JNEXT_CONFIG_DIR/sdcard"; mkdir -p "\$d"
printf 'PRISTINE\n' > "\$d/jnext-sdcard.img"
printf '%s\n' '${TSD_WANT%% *}' > "\$d/jnext-sdcard.img.recipe"
printf '%s\n' '${TSD_WANT##* }' > "\$d/jnext-sdcard.img.distro"
STUB
chmod +x "$TSD/bin/jnext-stub"
out=$(env -u JNEXT_REGRESSION_SD_STATE_DIR HOME="$TSD/home" timeout --kill-after=5s "${INVOKE_TIMEOUT}s" \
        bash "$PROJECT_DIR/tools/sd-master-ensure.sh" "$TSD/bin/jnext-stub" 2>&1); rc=$?
out+=" sentinel=$([[ "$(tsd_sig)" == "$TSD_SIG" && "$(cat "$TSD_CARD")" == USER ]] && echo intact || echo CHANGED)"
out+=" test_master=$([[ -f "$TSD/home/.jnext/sdcard/test-suite/sdcard/jnext-sdcard.img" ]] && echo made || echo none)"
check "HS-195" "the SD master gate derives the suites' card under ~/.jnext/sdcard/test-suite and leaves a user card with an old distribution and a drifted hash byte-identical, same mode and mtime (GH #555)" 0 $rc "$out" \
    "derived $TSD/home/.jnext/sdcard/test-suite/sdcard/jnext-sdcard.img" "sentinel=intact" "test_master=made"

# HS-203a (GH #580): a failed derive says why. sd_rederive used to send jnext's output to /dev/null and every caller
# printed "(network?)": CI saw a derive fail within seconds, four attempts each, and nothing said what the server answered.
# Oracle: jnext's own failure text (src/core/sdcard_provisioner.cpp: "Download attempt N failed: ..." per retry, then
# "error: SD-card image: download failed: ..." with indented detail lines, on stderr). The stub plays it, with a CR and
# an ESC in one line (they must not reach the output) and leaves no image. The gate must exit 1, print both markers and
# not "(network?)", and leave no log in TMPDIR. A second stub that prints nothing and exits 3 gives the exit status.
H3="$T/hs203"; rm -rf "$H3"; mkdir -p "$H3/home" "$H3/tmp" "$H3/bin"
cat > "$H3/bin/jnext-stub" <<'STUB'
#!/usr/bin/env bash
printf 'Download attempt 1 failed: MARKER-A (HTTP 429)\r\033[2Jtail\n' >&2
echo 'progress noise that is not a reason' >&2
printf 'error: SD-card image: download failed: MARKER-B\n  URL: file:///x\n' >&2
exit 1
STUB
printf '#!/usr/bin/env bash\nexit 3\n' > "$H3/bin/jnext-silent"
chmod +x "$H3/bin/jnext-stub" "$H3/bin/jnext-silent"
out=$(env -u JNEXT_REGRESSION_SD_STATE_DIR HOME="$H3/home" TMPDIR="$H3/tmp" timeout --kill-after=5s "${INVOKE_TIMEOUT}s" \
        bash "$PROJECT_DIR/tools/sd-master-ensure.sh" "$H3/bin/jnext-stub" 2>&1); rc=$?
out+=" leftover=$(ls -A "$H3/tmp" | wc -l)"
out2=$(env -u JNEXT_REGRESSION_SD_STATE_DIR HOME="$H3/home" TMPDIR="$H3/tmp" timeout --kill-after=5s "${INVOKE_TIMEOUT}s" \
        bash "$PROJECT_DIR/tools/sd-master-ensure.sh" "$H3/bin/jnext-silent" 2>&1); rc2=$?
out+=" silent_rc=$rc2 silent=[$out2] leftover2=$(ls -A "$H3/tmp" | wc -l)"
check "HS-203a" "a failed SD derive prints jnext's own reason (each failed attempt and the final error), never a (network?) guess, strips control characters, falls back to the exit status, and leaves no log in TMPDIR (GH #580)" 1 $rc "$out" \
    "MARKER-A" "MARKER-B" "URL: file:///x" "leftover=0" "exited with status 3 and gave no reason" "leftover2=0"
[[ "$out" != *"(network?)"* && "$out" != *$'\033'* && "$out" != *$'\r'* && "$out" != *"progress noise"* ]] || { echo "  HS-203a: a (network?) guess, an ESC or CR byte or unrelated noise reached the output"; fail=$((fail + 1)); }

# the unit harness clones the TEST master for its suites, never the user's card
mkdir -p "$TSD/home/.jnext/sdcard/test-suite/sdcard" "$TSD/home/.jnext/runs"
printf TESTMASTER > "$TSD/home/.jnext/sdcard/test-suite/sdcard/jnext-sdcard.img"
printf '#!/usr/bin/env bash\necho "cp $*" >> "%s/cp.log"\nexec "%s" "$@"\n' "$TSD" "$(command -v cp)" > "$TSD/shim/cp"; chmod +x "$TSD/shim/cp"
: > "$TSD/cp.log"
cache ON ON linux; stub good_test 10 0; register good_test; manifest "good_test 10"
out=$( unset JNEXT_TEST_SD_IMAGE; export HOME="$TSD/home" PATH="$TSD/shim:$PATH"; run_harness ); rc=$?
out+=" from_test_master=$([[ $(grep -c "test-suite/sdcard/jnext-sdcard.img" "$TSD/cp.log") -ge 1 ]] && echo yes || echo no) from_user_card=$(grep -c "/.jnext/sdcard/jnext-""sdcard.img" "$TSD/cp.log")"
check "HS-196" "run-unit-tests.sh clones its per-run card from the test master, never from the user's card (GH #555)" 0 $rc "$out" \
    "from_test_master=yes" "from_user_card=0"

# the C++ suites and the shell harness name the test master with one spelling
hdr=$(grep -o '"/[.]jnext/sdcard/test-suite/sdcard"' "$PROJECT_DIR/test/test_sd_image.h" | tr -d '"')
inc=$(grep '^sd_test_state_dir()' "$PROJECT_DIR/test/00regression/test-functions.inc" | grep -o '/[.]jnext/sdcard/test-suite')
out="header=[$hdr] shell=[$inc/sdcard] same=$([[ -n "$hdr" && "$hdr" == "$inc/sdcard" ]] && echo yes || echo NO)"
check "HS-197" "test/test_sd_image.h and sd_test_state_dir name the same test master path (GH #555)" 0 0 "$out" "same=yes"

# GH #579: the default card's file name has ONE definition, sdcard::kFixedImageFileName; the shell harness reads it
# (sd_card_name) and the few files that cannot source the library carry the same literal.
SCN_NAME=$(JNEXT_REGRESSION_LIB_NO_INIT=1 PROJECT_DIR="$PROJECT_DIR" bash -c 'source "$PROJECT_DIR/test/00regression/test-functions.inc" && sd_card_name')
SCN_OLD=$(JNEXT_REGRESSION_LIB_NO_INIT=1 PROJECT_DIR="$PROJECT_DIR" bash -c 'source "$PROJECT_DIR/test/00regression/test-functions.inc" && printf "%s" "$SD_CARD_LEGACY_NAME"')
SCN_CARRY=""
for f in test/test_sd_image.h; do
    [[ -n "$SCN_NAME" && -n "$SCN_OLD" ]] && grep -qF -- "/$SCN_NAME" "$PROJECT_DIR/$f" && grep -qF -- "/$SCN_OLD" "$PROJECT_DIR/$f" || SCN_CARRY+=" $f"
done
out="name=[$SCN_NAME] old=[$SCN_OLD] not_carrying=[$SCN_CARRY]"
check "HS-206a" "sd_card_name reads both card names from src/core/sdcard_provisioner.cpp, and the one file that spells them itself (the unit-test header, which cannot call the shell resolver) spells those two (GH #579)" 0 0 "$out" \
    "name=[jnext-sdcard.img]" "old=[cspect-next-1gb-fixed.img]" "not_carrying=[]"
SCN_FIX="$T/hs204"; rm -rf "$SCN_FIX"; mkdir -p "$SCN_FIX"
printf 'const char* const kFixedImageFileName = "a.img";\n' > "$SCN_FIX/ok.cpp"
printf 'const char* const kFixedImageFileName = "a.img";\nconst char* const kFixedImageFileName = "b.img";\n' > "$SCN_FIX/doubled.cpp"
printf 'const char* const kFixedImageFileName =\n    "a.img";\n' > "$SCN_FIX/reworded.cpp"
out=""
for f in ok doubled reworded; do
    got=$(JNEXT_REGRESSION_LIB_NO_INIT=1 PROJECT_DIR="$PROJECT_DIR" bash -c 'source "$PROJECT_DIR/test/00regression/test-functions.inc" && sd_card_name "$1"' _ "$SCN_FIX/$f.cpp"); rc=$?
    out+=" $f=[$got]rc=$rc"
done
check "HS-206b" "sd_card_name prints the name from a one-line definition and prints nothing and fails when the definition is doubled or reworded (GH #579)" 0 0 "$out" \
    "ok=[a.img]rc=0" "doubled=[]rc=1" "reworded=[]rc=1"

# GH #579: the shell resolver (tools/sd-card-name.sh, sd_card_name_in) follows the product's rule: the new name when that file
# exists, else the old one when that exists, else the new one (HS-204c); and a gate over a master that has the old name only,
# or both names, finds it current: nothing is derived, renamed or deleted (HS-204d).
H5="$T/hs204c"; rm -rf "$H5"; mkdir -p "$H5/n" "$H5/o" "$H5/b" "$H5/x"
eval "$(JNEXT_REGRESSION_LIB_NO_INIT=1 PROJECT_DIR="$PROJECT_DIR" bash -c 'source "$PROJECT_DIR/test/00regression/test-functions.inc"; printf "SC_NEW=%q SC_OLD=%q SC_RECIPE=%q SC_DISTRO=%q\n" "$SD_CARD_NAME" "$SD_CARD_LEGACY_NAME" "$(sd_expected_recipe)" "$(sd_expected_distro)"')"
: > "$H5/n/$SC_NEW"; : > "$H5/o/$SC_OLD"; : > "$H5/b/$SC_NEW"; : > "$H5/b/$SC_OLD"
out=""
for d in n o b x; do out+=" $d=[$(bash "$PROJECT_DIR/tools/sd-card-name.sh" "$H5/$d")]"; done
check "HS-206c" "the shell resolver prints the new name for a directory with the new card, with both, and with neither, and the old name for a directory with the old card only (GH #579)" 0 0 "$out" \
    "n=[$SC_NEW]" "o=[$SC_OLD]" "b=[$SC_NEW]" "x=[$SC_NEW]"
mkdir -p "$H5/home/.jnext/sdcard/test-suite/sdcard" "$H5/bin"
SC_D="$H5/home/.jnext/sdcard/test-suite/sdcard"
: > "$H5/calls"
printf '#!/usr/bin/env bash\necho x >> "%s/calls"\nexit 0\n' "$H5" > "$H5/bin/jnext-stub"; chmod +x "$H5/bin/jnext-stub"
sc_card() {   # sc_card <name>: a current master under <name>, with its witness
    printf 'MASTER-BYTES\n' > "$SC_D/$1"
    printf '%s\n' "$SC_RECIPE" > "$SC_D/$1.recipe"; printf '%s\n' "$SC_DISTRO" > "$SC_D/$1.distro"
    printf '%s  %s\n' "$(sha256sum < "$SC_D/$1" | cut -d' ' -f1)" "$1" > "$SC_D/$1.sha256"
}
sc_ensure() { env -u JNEXT_REGRESSION_SD_STATE_DIR HOME="$H5/home" timeout --kill-after=5s "${INVOKE_TIMEOUT}s" bash "$PROJECT_DIR/tools/sd-master-ensure.sh" "$H5/bin/jnext-stub" 2>&1; }
sc_list() { (cd "$SC_D" && stat -c '%n:%s:%Y:%i' $(ls -A | grep -v '^[.]provision[.]lock$') | sort | tr '\n' ' '); }
sc_card "$SC_OLD"; before=$(sc_list)
out=$(sc_ensure); rc=$?; out+=" unchanged=$([[ "$(sc_list)" == "$before" ]] && echo y || echo n) calls=$(wc -l < "$H5/calls" 2>/dev/null || echo 0)"
sc_card "$SC_NEW"; ln -f "$SC_D/$SC_NEW" "$SC_D/$SC_OLD"; before2=$(sc_list)
out2=$(sc_ensure); rc2=$?; out2+=" unchanged=$([[ "$(sc_list)" == "$before2" ]] && echo y || echo n) calls=$(wc -l < "$H5/calls" 2>/dev/null || echo 0)"
check "HS-206d" "a gate over a master with the old name only, and over one with both names (hard links), finds it current: no derive, nothing renamed, rewritten or deleted (GH #579)" 0 $((rc + rc2)) "$out | $out2" \
    "unchanged=y calls=0 |" "unchanged=y calls=0"

# GH #579: a master the gate REPLACES loses the files of both names: a card left under the other name would be taken by
# jnext's default flow instead of a fresh derive (HS-204e). The stub jnext records what it finds in the directory.
rm -rf "$H5/home2"; mkdir -p "$H5/home2/.jnext/sdcard/test-suite/sdcard"
SC_D2="$H5/home2/.jnext/sdcard/test-suite/sdcard"
for n in "$SC_NEW" "$SC_OLD"; do
    printf 'STALE-%s\n' "$n" > "$SC_D2/$n"; printf '1\n' > "$SC_D2/$n.recipe"; printf 'sn-emulator-24.11.zip\n' > "$SC_D2/$n.distro"
    printf '%s  %s\n' "$(sha256sum < "$SC_D2/$n" | cut -d' ' -f1)" "$n" > "$SC_D2/$n.sha256"
done
cat > "$H5/bin/jnext-stub2" <<STUB
#!/usr/bin/env bash
d="\$JNEXT_CONFIG_DIR/sdcard"
{ cd "\$d" && ls -A | grep -v '^[.]provision[.]lock\$' | LC_ALL=C sort | tr '\n' ' '; echo; } > "$H5/seen"
printf 'DERIVED\n' > "\$d/$SC_NEW"; printf '%s\n' '$SC_RECIPE' > "\$d/$SC_NEW.recipe"; printf '%s\n' '$SC_DISTRO' > "\$d/$SC_NEW.distro"
exit 0
STUB
chmod +x "$H5/bin/jnext-stub2"
out=$(env -u JNEXT_REGRESSION_SD_STATE_DIR HOME="$H5/home2" timeout --kill-after=5s "${INVOKE_TIMEOUT}s" bash "$PROJECT_DIR/tools/sd-master-ensure.sh" "$H5/bin/jnext-stub2" 2>&1); rc=$?
out+=" seen=[$(cat "$H5/seen" 2>/dev/null)] after=[$(cd "$SC_D2" && ls -A | grep -v '^[.]provision[.]lock$' | LC_ALL=C sort | tr '\n' ' ')]"
check "HS-206e" "a master the gate replaces (recipe 1 under both names) loses the files of BOTH names before jnext derives, and the derive leaves only its own new-named card (GH #579)" 0 $rc "$out" \
    "seen=[]" "after=[$SC_NEW $SC_NEW.distro $SC_NEW.recipe $SC_NEW.sha256 ]"

# GH #579 review: a master under the OLD name only, replaced by the gate (stale recipe): the derive writes the new name, so the gate
# must look for the paths again afterwards; it then succeeds and the witness names the new card (HS-206f).
rm -rf "$H5/home3"; mkdir -p "$H5/home3/.jnext/sdcard/test-suite/sdcard"
SC_D3="$H5/home3/.jnext/sdcard/test-suite/sdcard"
printf 'STALE-OLD\n' > "$SC_D3/$SC_OLD"; printf '1\n' > "$SC_D3/$SC_OLD.recipe"; printf 'sn-emulator-24.11.zip\n' > "$SC_D3/$SC_OLD.distro"
printf '%s  %s\n' "$(sha256sum < "$SC_D3/$SC_OLD" | cut -d' ' -f1)" "$SC_OLD" > "$SC_D3/$SC_OLD.sha256"
out=$(env -u JNEXT_REGRESSION_SD_STATE_DIR HOME="$H5/home3" timeout --kill-after=5s "${INVOKE_TIMEOUT}s" bash "$PROJECT_DIR/tools/sd-master-ensure.sh" "$H5/bin/jnext-stub2" 2>&1); rc=$?
out+=" after=[$(cd "$SC_D3" && ls -A | grep -v '^[.]provision[.]lock$' | LC_ALL=C sort | tr '\n' ' ')] witness=[$(cat "$SC_D3/$SC_NEW.sha256" 2>/dev/null | awk '{print $2}')]"
check "HS-206f" "a master under the OLD name only that the gate replaces ends with the derive's new-named card and a witness naming it: the gate looks for the paths again after the derive (GH #579)" 0 $rc "$out" \
    "after=[$SC_NEW $SC_NEW.distro $SC_NEW.recipe $SC_NEW.sha256 ]" "witness=[$SC_NEW]"

# the user-card lint stays wired to the preflight (row 8)
ULC_FIX="$T/lint-user-card"; rm -rf "$ULC_FIX"; mkdir -p "$ULC_FIX/clean" "$ULC_FIX/dirty"
printf 'x="$HOME/.jnext/sdcard/test-suite/sdcard/jnext-sdcard.img"\n' > "$ULC_FIX/clean/row.sh"
printf 'x="$HOME/.jnext/sdcard/jnext-sdcard.img"\n' > "$ULC_FIX/dirty/row.sh"
run_preflight_user_card() {   # run_preflight_user_card <clean|dirty>
    JNEXT_LINT_USER_CARD_DIR="$ULC_FIX/$1" timeout --kill-after=5s "${INVOKE_TIMEOUT}s" \
        bash "$PROJECT_DIR/test/00regression/scripts/00-preflight-lint.sh" 2>&1
}
out=$(run_preflight_user_card clean); rc=$?
check "HS-198a" "the user-card lint is reached from the regression preflight, as row 8, and a test-master path passes (GH #555)" 0 $rc "$out" \
    "[lint-user-card] scanned: 1 file(s), 0 offending" "no test, tool or workflow names the user's SD card" "Pass: 8"
out=$(run_preflight_user_card dirty); rc=$?
check "HS-198b" "a file naming the user's SD card FAILS the preflight, not just the lint (GH #555)" 1 $rc "$out" \
    "row.sh:1:" "names the user's SD card" "Fail: 1"

# ---- bench.sh: a private config dir and one priming run (HS-190a/b) ----
# Oracle: the warm-start cache is keyed on the SD image's size and mtime (warm_start_cache.cpp), and
# the bench's reflinked clone has a new mtime, so with the user's own JNEXT_CONFIG_DIR the first NEX
# workload timed a cold boot inside its window and replaced the user's cache (baseline-2d2e86c7e.txt,
# copper-demo run 1 4.667 s against 2.81-2.90 s). Fixture: a copy of bench.sh in a scratch repo with a
# stub jnext that logs the config dir and argv of every invocation.
BH_FIX="$T/bench171"; BH_LOG="$BH_FIX/calls.log"
rm -rf "$BH_FIX"; mkdir -p "$BH_FIX/test/bench/nex" "$BH_FIX/test/00regression/nex" "$BH_FIX/test/00regression/tap" "$BH_FIX/build/gui-release-non-pgo"
cp "$PROJECT_DIR/test/bench/bench.sh" "$PROJECT_DIR/test/bench/bench-lock.sh" "$BH_FIX/test/bench/"
mkdir -p "$BH_FIX/tools"; cp "$PROJECT_DIR/tools/sd-card-name.sh" "$BH_FIX/tools/"; cp "$PROJECT_DIR/test/00regression/test-functions.inc" "$BH_FIX/test/00regression/"   # the card-name resolver the bench calls (GH #579)
for f in test/00regression/nex/copper_demo.nex test/00regression/nex/beast.nex test/00regression/tap/bifrost.tap \
         test/bench/nex/halt_idle_35.nex test/bench/nex/halt_idle_28.nex test/bench/nex/ctc_dac_28.nex; do : > "$BH_FIX/$f"; done
printf 'CMAKE_BUILD_TYPE:STRING=Release\n' > "$BH_FIX/build/gui-release-non-pgo/CMakeCache.txt"
cat > "$BH_FIX/build/gui-release-non-pgo/jnext" <<'STUB'
#!/usr/bin/env bash
printf 'cfg=%s args=%s\n' "${JNEXT_CONFIG_DIR:-UNSET}" "$*" >> "$BH_LOG"
if [[ " $* " == *" --benchmark "* ]]; then
    echo "BENCH workload=x frames=1 wall=1.000 fps=100.0 tstates_per_sec=1 tstates_per_frame=1 cpu=3.5MHz core=0@1kHz build=Release"
fi
STUB
chmod +x "$BH_FIX/build/gui-release-non-pgo/jnext"
printf 'sd' > "$BH_FIX/sd.img"
git -C "$BH_FIX" init -q && git -C "$BH_FIX" add -A && git -C "$BH_FIX" -c user.name=t -c user.email=t@t commit -qm fixture
out=$(BH_LOG="$BH_LOG" JNEXT_TEST_SD_IMAGE="$BH_FIX/sd.img" timeout --kill-after=5s 120s bash "$BH_FIX/test/bench/bench.sh" 2>&1); rc=$?
calls=$(wc -l < "$BH_LOG")
bad_cfg=$(grep -vc "^cfg=$HOME/.jnext/runs/bench-[^ /]*/config args=" "$BH_LOG" || true)
cfg_dir=$(sed -n 's/^cfg=\([^ ]*\) args=.*/\1/p' "$BH_LOG" | sort -u)
res="rc=$rc calls=$calls bad_cfg=$bad_cfg dirs=$(wc -l <<<"$cfg_dir") gone=$([[ -n "$cfg_dir" && ! -e "$cfg_dir" ]] && echo yes || echo NO)"
check "HS-190a" "every jnext the bench starts sees ONE private JNEXT_CONFIG_DIR under its run dir (never the user's), gone afterwards" 0 0 "$res" \
    "rc=0" "calls=41" "bad_cfg=0" "dirs=1" "gone=yes"
first=$(head -1 "$BH_LOG"); second=$(sed -n 2p "$BH_LOG")
res="first_load=$([[ "$first" == *" --load "*copper_demo.nex* ]] && echo yes || echo NO) first_benchmark=$([[ "$first" == *" --benchmark "* ]] && echo YES || echo no)"
res+=" second_benchmark=$([[ "$second" == *" --benchmark "* ]] && echo yes || echo NO) unmeasured=$(grep -vc -e '--benchmark' "$BH_LOG" || true)"
res+=" header=$(grep -c '^# warm start: primed' "$BH_FIX/test/bench/baseline-"*.txt || true)"
check "HS-190b" "the first invocation is the one unmeasured priming run (--load, no --benchmark) and the only one; the header says so" 0 0 "$res" \
    "first_load=yes" "first_benchmark=no" "second_benchmark=yes" "unmeasured=1" "header=1"

# ---- the bench driver gets INT and TERM; one host-wide bench lock (HS-185a/b, HS-186) ----
# Oracle (review of the browser bench, 2026-11-09): `timeout` runs its child in a process group of its own,
# which a terminal's SIGINT never reaches, and bash defers a trap until the foreground child ends: Ctrl-C
# was ignored until a multi-hour run finished, and a TERM left Firefox and Xvfb running with the scratch
# directory they keep writing into. run-bounded.sh runs the command in the background and forwards the
# signal. Fixture: a stub driver that starts a detached grandchild (its own process group, as Firefox is)
# and kills it on INT/TERM, as the real driver does. NOTE: run-bounded.sh is probed here under
# `env --default-signal`, so both signals arrive; in the real chain bash ignores SIGINT in a command it starts with
# `&`, so a terminal's Ctrl-C reaches the driver through browser-bench.sh's own cleanup (it forwards TERM to the
# background run-bounded.sh): that chain is what the live checks of the review exercised.
RB_FIX="$T/runbounded"; rm -rf "$RB_FIX"; mkdir -p "$RB_FIX"
cat > "$RB_FIX/stub.sh" <<'STUB'
#!/usr/bin/env bash
setsid sleep 300 &
gc=$!
echo "$gc" > "$RB_PIDFILE"
echo "$$" > "$RB_PIDFILE.stub"
trap 'kill -TERM "$gc" 2>/dev/null; exit 143' TERM INT
wait
STUB
# "No child left" means no process still RUNNING: a zombie runs nothing, and `kill -0` succeeds on one. In a CI
# container PID 1 is `tail -f /dev/null`, which never reaps, so the killed grandchild of the stub stays a zombie for
# ever (CI run 42712797516: HS-185a/b failed on an idle host; the host's systemd reaps it at once, so no local
# run could see it). This row is Linux-only, so /proc/<pid>/stat is there: state Z, or no file, is gone.
pid_running() {   # pid_running <pid>
    local s; s=$(cat "/proc/$1/stat" 2>/dev/null) || return 1
    s=${s##*) }                       # past "(comm) ": comm may hold spaces and parentheses
    [[ "${s%% *}" != Z ]]
}
rb_probe() {   # rb_probe <INT|TERM> -> "exit=<n> prompt=<y|n> grandchild=<gone|ALIVE>"
    local sig=$1 pidf="$RB_FIX/gc.$1" t0 rc=0
    rm -f "$pidf"
    RB_PIDFILE="$pidf" env --default-signal=INT --default-signal=TERM setsid bash "$PROJECT_DIR/test/bench/web/run-bounded.sh" 120 bash "$RB_FIX/stub.sh" >/dev/null 2>&1 &
    local rbpid=$!
    local i; for i in $(seq 1 50); do [[ -s "$pidf" ]] && break; sleep 0.1; done
    t0=$SECONDS
    kill -"$sig" "$rbpid" 2>/dev/null
    for i in $(seq 1 60); do kill -0 "$rbpid" 2>/dev/null || break; sleep 0.1; done
    local alive=n; kill -0 "$rbpid" 2>/dev/null && alive=y
    # a wrapper that ignored the signal is KILLED before the wait: a missing forward must fail this row by name,
    # not hang the whole suite until its bound
    [[ $alive == y ]] && kill -KILL "$rbpid" 2>/dev/null
    wait "$rbpid" 2>/dev/null; rc=$?
    local gc; gc=$(cat "$pidf" 2>/dev/null || echo 0)
    local gcs=gone; pid_running "$gc" && { gcs=ALIVE; kill -KILL "$gc" 2>/dev/null; }
    [[ $alive == y ]] && kill -KILL "$(cat "$pidf.stub" 2>/dev/null || echo 0)" 2>/dev/null
    echo "exit=$rc prompt=$([[ $alive == n && $((SECONDS - t0)) -le 6 ]] && echo y || echo n) grandchild=$gcs"
}
res=$(rb_probe INT)
check "HS-185a" "SIGINT to run-bounded.sh reaches the command: the wrapper exits 130 within seconds and the command's detached child is gone" 0 0 "$res" \
    "exit=130" "prompt=y" "grandchild=gone"
res=$(rb_probe TERM)
check "HS-185b" "SIGTERM likewise: exit 143, prompt, no child left (a TERM used to orphan Firefox and Xvfb for hours)" 0 0 "$res" \
    "exit=143" "prompt=y" "grandchild=gone"

# The reader itself (HS-185c): a zombie reads as gone, a live process as running, a missing one as gone. The zombie is
# made on purpose: a child that exits under a parent (an exec'd `sleep`) that never reaps it, as PID 1 of a CI container.
ZB="$T/zombie"; rm -rf "$ZB"; mkdir -p "$ZB"
# The child records its pid and exits only AFTER its parent has exec'd `sleep` (it polls the parent's /proc comm, at most
# 8 s, and holds none of the caller's pipes, so a parent that never execs cannot leave it behind): a
# child that finished first is reaped by the parent bash before the exec and reads as gone, not as a zombie (a loaded
# host does that; GH #547). The row then waits for the child to be in state Z before it reads anything. A pid that was
# never recorded reads `none`, which no kill -0 accepts (a 0 would signal the caller's own group and pass with no zombie).
bash -c 'bash -c "for _ in \$(seq 1 400); do [[ \$(cat /proc/\$PPID/comm 2>/dev/null) == sleep ]] && break; sleep 0.02; done; echo \$\$ > \"$1/z\"" >/dev/null 2>&1 & echo $$ > "$1/p"; exec sleep 8' _ "$ZB" &
zb_parent=$!
for i in $(seq 1 100); do [[ -s "$ZB/z" && -s "$ZB/p" ]] && break; sleep 0.1; done
zpid=$(cat "$ZB/z" 2>/dev/null || echo none); lpid=$(cat "$ZB/p" 2>/dev/null || echo 0)
for i in $(seq 1 100); do
    zs=$(cat "/proc/$zpid/stat" 2>/dev/null) || zs=""; zs=${zs##*) }
    [[ "${zs%% *}" == Z ]] && break
    sleep 0.05
done
res="zombie_kill0=$(kill -0 "$zpid" 2>/dev/null && echo alive || echo gone)"
res+=" zombie=$(pid_running "$zpid" && echo RUNNING || echo gone)"
res+=" live=$(pid_running "$lpid" && echo running || echo GONE)"
res+=" missing=$(pid_running 2147483646 && echo RUNNING || echo gone)"
kill -KILL "$zb_parent" 2>/dev/null; wait "$zb_parent" 2>/dev/null
check "HS-185c" "pid_running reads a zombie (state Z) as gone although kill -0 succeeds on it, a live process as running, a missing one as gone" 0 0 "$res" \
    "zombie_kill0=alive" "zombie=gone" "live=running" "missing=gone"

# One lock for the whole host: two copies of the scripts (two worktrees) share it, because it lives under
# the user's cache and not beside the scripts. Fixture: two directories with their own bench-lock.sh; A holds
# the lock, B must wait (and say so), then proceed when A is done.
LK_FIX="$T/benchlock"; rm -rf "$LK_FIX"; mkdir -p "$LK_FIX/a" "$LK_FIX/b"
cp "$PROJECT_DIR/test/bench/bench-lock.sh" "$LK_FIX/a/"; cp "$PROJECT_DIR/test/bench/bench-lock.sh" "$LK_FIX/b/"
printf 'source "$1/bench-lock.sh"; bench_take_lock; echo got-lock; sleep "$2"\n' > "$LK_FIX/run.sh"
bash "$LK_FIX/run.sh" "$LK_FIX/a" 4 >"$LK_FIX/a.out" 2>&1 &
lk_a=$!
for i in $(seq 1 30); do grep -q got-lock "$LK_FIX/a.out" 2>/dev/null && break; sleep 0.1; done
out=$(timeout --kill-after=2s 1.5s bash "$LK_FIX/run.sh" "$LK_FIX/b" 0 2>&1); rc=$?
res="blocked_rc=$rc says_waiting=$([[ "$out" == *"waiting for it to finish"* ]] && echo yes || echo NO) b_got=$([[ "$out" == *got-lock* ]] && echo YES || echo no)"
wait "$lk_a" 2>/dev/null
out=$(timeout --kill-after=2s 5s bash "$LK_FIX/run.sh" "$LK_FIX/b" 0 2>&1); rc=$?
res+=" after_rc=$rc after_got=$([[ "$out" == *got-lock* ]] && echo yes || echo NO)"
check "HS-186" "the bench lock is host-wide: a second copy of the scripts waits while the first holds it, and proceeds once it is released" 0 0 "$res" \
    "blocked_rc=124" "says_waiting=yes" "b_got=no" "after_rc=0" "after_got=yes"

# The lock descriptor must not leak into the bench's children (HS-187). Oracle (review of the browser bench,
# round 3): a Firefox group started after the driver was told to stop kept its Xvfb alive, re-parented, with the
# inherited fd 200 open, so the lock stayed held and every later bench on the host waited for ever. bench_spawn
# starts a child without the descriptor. Fixture: the lock taken, a stub child started through bench_spawn that
# starts a detached grandchild; no process of that tree may hold the lock file open, while the caller does.
LKS_FIX="$T/lockleak"; rm -rf "$LKS_FIX"; mkdir -p "$LKS_FIX"
cat > "$LKS_FIX/stub.sh" <<'STUB'
#!/usr/bin/env bash
echo "$$" > "$LK_PIDS/child"
setsid sleep 60 &
echo "$!" > "$LK_PIDS/grandchild"
wait
STUB
cat > "$LKS_FIX/run.sh" <<'RUN'
source "$PROJECT_DIR/test/bench/bench-lock.sh"
bench_take_lock
bench_spawn bash "$LK_PIDS/../stub.sh"
for i in $(seq 1 50); do [[ -s "$LK_PIDS/grandchild" ]] && break; sleep 0.1; done
lock=$(readlink -f "$HOME/.cache/jnext/bench.lock")
holds() { local f; for f in /proc/"$1"/fd/*; do [[ "$(readlink -f "$f" 2>/dev/null)" == "$lock" ]] && return 0; done; return 1; }
res="self=$(holds $$ && echo holds || echo NO)"
for w in child grandchild; do res+=" $w=$(holds "$(cat "$LK_PIDS/$w" 2>/dev/null || echo 0)" && echo HOLDS || echo free)"; done
echo "$res"
kill -KILL "$BENCH_CHILD_PID" "$(cat "$LK_PIDS/grandchild")" 2>/dev/null
RUN
mkdir -p "$LKS_FIX/pids"
res=$(LK_PIDS="$LKS_FIX/pids" PROJECT_DIR="$PROJECT_DIR" timeout --kill-after=2s 20s bash "$LKS_FIX/run.sh" 2>&1)
check "HS-187" "a child started with bench_spawn, and its detached grandchild, do not hold the bench lock file open (only the script that took it does)" 0 0 "$res" \
    "self=holds" "child=free" "grandchild=free"

# Lint (HS-188): a script that holds the bench lock starts no background child except through bench_spawn
# (which closes the lock descriptor). A bare `cmd &` would inherit fd 200 and, if it outlived the script, hold the
# lock for every later bench on the host (HS-187 pins bench_spawn itself; this pins that it is the only way).
bg_leaks() {   # bg_leaks <file...> -> "file:line" of every code line that ends in a lone `&`
    local f
    for f in "$@"; do
        grep -nE '(^|[^&])&[[:space:]]*$' "$f" | grep -vE '^[0-9]+:[[:space:]]*#' | sed "s|^|${f##*/}:|"
    done
}
LK_SCRIPTS=$(grep -lE 'source .*bench-lock\.sh' "$PROJECT_DIR"/test/bench/*.sh "$PROJECT_DIR"/test/bench/web/*.sh | sort)
mkdir -p "$T/bglint"
printf 'source bench-lock.sh\nbench_take_lock\nsleep 1 &\n' > "$T/bglint/bad.sh"
printf 'source bench-lock.sh\nbench_take_lock\nbench_spawn sleep 1\n[[ a == b ]] && echo x\n# sleep 1 &\n' > "$T/bglint/good.sh"
res="scripts=$(wc -w <<<"$LK_SCRIPTS") leaks=[$(bg_leaks $LK_SCRIPTS | tr '\n' ' ')] bad_found=$(bg_leaks "$T/bglint/bad.sh" | wc -l) good_found=$(bg_leaks "$T/bglint/good.sh" | wc -l)"
check "HS-188" "no script that takes the bench lock starts a bare background child (only bench_spawn does); the lint sees a bare '&' and ignores '&&', comments and bench_spawn" 0 0 "$res" \
    "scripts=2" "leaks=[]" "bad_found=1" "good_found=0"

# Where the run LIVES must not decide the verdict. The lint's patterns once saw
# absolute paths, so its own `mktemp -d` translation unit, or a source root under a
# directory ending in `qt`, matched the Qt pattern: HS-49a failed once on
# `/tmp/tmp.ZPHf7lfGqt/tu.cpp`. Both are forced here — TMPDIR and the (clean)
# source root sit under a `…qt` directory — and the clean tree must still pass.
mkdir -p "$DBH_FIX/xqt"
cp -as "$PROJECT_DIR/src" "$DBH_FIX/xqt/src"
out=$(TMPDIR="$DBH_FIX/xqt" JNEXT_LINT_DEBUG_HEADERS_SRC="$DBH_FIX/xqt/src" \
          timeout --kill-after=5s "${INVOKE_TIMEOUT}s" bash "$PROJECT_DIR/test/lint-debug-headers.sh" 2>&1); rc=$?
check "HS-57c" "the include-graph lint's verdict does not depend on its temp or source path (a '…qt/' component)" 0 $rc \
    "$out" "none reaches a forbidden dependency"

# =====================================================================================
# The regression harness's preflight (test/00regression/regression.sh --preflight-only).
# It had ZERO test coverage, and that is precisely where two guards shipped DEAD: a grep
# exiting 1 under `set -e` killed the script before the fault could print.
# =====================================================================================
REG="$PROJECT_DIR/test/00regression/regression.sh"
REG_CONF="$PROJECT_DIR/test/00regression/regression_tests.conf"
REG_FUNC="$PROJECT_DIR/test/00regression/functional_tests.conf"

run_preflight() {   # run_preflight <conf> <func_conf> [extra regression.sh args]
    local c=$1 f=$2; shift 2
    JNEXT_REGRESSION_CONF="$c" JNEXT_REGRESSION_FUNC_CONF="$f" \
        timeout --kill-after=5s "${INVOKE_TIMEOUT_OVERRIDE:-$INVOKE_TIMEOUT}s" \
        bash "$REG" --preflight-only "$@" 2>&1
}

out=$(run_preflight "$REG_CONF" "$REG_FUNC"); rc=$?
check "HS-21" "regression preflight: the real manifests pass" 0 $rc "$out" "preflight OK"

# a screenshot test quietly dropped from the conf (with its reference image deleted too,
# which is what defeated the reference-image witness)
grep -v '^odemo ' "$REG_CONF" > "$T/trunc.conf"
out=$(run_preflight "$T/trunc.conf" "$REG_FUNC"); rc=$?
check "HS-22" "regression preflight: a dropped screenshot test faults on the pin" 2 $rc "$out" \
    "HARNESS FAULT" "declares" "pins"

# a functional test quietly dropped from its conf
grep -v '^rzx-record-func' "$REG_FUNC" > "$T/trunc-func.conf"
out=$(run_preflight "$REG_CONF" "$T/trunc-func.conf"); rc=$?
check "HS-23" "regression preflight: a dropped functional test faults on the pin" 2 $rc "$out" \
    "HARNESS FAULT" "declares" "pins"

# no pin line at all — the guard that was dead on arrival
grep -v '^# expect:' "$REG_CONF" > "$T/nopin.conf"
out=$(run_preflight "$T/nopin.conf" "$REG_FUNC"); rc=$?
check "HS-24" "regression preflight: a manifest with NO pin is rejected, loudly" 2 $rc "$out" \
    "HARNESS FAULT" "expect: N"

# a functional test declared in the conf with NO scripts/<name>.sh to run it — that
# test could never report its row, so the driver must refuse before running anything.
# The doctored conf keeps its pin consistent, so only the script check can fire.
{ grep -v '^# expect:' "$REG_FUNC"; echo "ghost-func"
  echo "# expect: $(( $(grep -oP '^#\s*expect:\s*\K[0-9]+' "$REG_FUNC") + 1 ))"
} > "$T/ghost-func.conf"
out=$(run_preflight "$REG_CONF" "$T/ghost-func.conf"); rc=$?
check "HS-31" "regression preflight: a declared functional test with NO script is refused" 2 $rc "$out" \
    "HARNESS FAULT" "ghost-func" "NO test script"

# a stray scripts/*.sh not declared in the conf — a test dropped from the manifest
# while its script lives on. Injected via a copy of the real scripts directory so
# the real tree is never touched. Goes through run_preflight (the env prefix is
# exported to its children for the call), so it gets the same invocation bound
# as every other preflight row.
mkdir -p "$T/scripts"
cp "$PROJECT_DIR"/test/00regression/scripts/*.sh "$T/scripts/"
echo '#!/usr/bin/env bash' > "$T/scripts/bogus-func.sh"
out=$(JNEXT_REGRESSION_SCRIPTS_DIR="$T/scripts" run_preflight "$REG_CONF" "$REG_FUNC"); rc=$?
check "HS-32" "regression preflight: a stray scripts/*.sh not declared in the conf is refused" 2 $rc "$out" \
    "HARNESS FAULT" "bogus-func" "NOT declared"

# ---------------- a row name no manifest declares is a fault (GH #443) ----------------
# want() selects by exact name, so a mistyped name once selected nothing and the run
# passed on the lints alone. Oracle: the harness contract (a missing test is a LOUD FAILURE).
out=$(run_preflight "$REG_CONF" "$REG_FUNC" skoolkit-foreing-func); rc=$?
check "HS-157a" "a row name neither manifest declares is a harness fault naming it" 2 $rc "$out" \
    "HARNESS FAULT" "declared in neither" "skoolkit-foreing-func"
shot=$(awk '!/^[[:space:]]*(#|$)/ {print $1; exit}' "$REG_CONF")
if [[ -z "$shot" ]]; then   # an empty read would make 157b/d vacuous
    check "HS-157b" "the control: a declared screenshot name is accepted" 0 1 "no screenshot row could be read from $REG_CONF"
else
    out=$(run_preflight "$REG_CONF" "$REG_FUNC" "$shot"); rc=$?
    check "HS-157b" "the control: a declared screenshot name is accepted" 0 $rc "$out" "preflight OK"
fi
if ! grep -q '^magic-bp-func\([[:space:]]\|$\)' "$REG_FUNC"; then   # a renamed fixture row would make this control vacuous
    check "HS-157c" "the control: a declared functional name is accepted" 0 1 "fixture row magic-bp-func is missing from $REG_FUNC"
else
    out=$(run_preflight "$REG_CONF" "$REG_FUNC" magic-bp-func); rc=$?
    check "HS-157c" "the control: a declared functional name is accepted" 0 $rc "$out" "preflight OK"
fi
out=$(run_preflight "$REG_CONF" "$REG_FUNC" magic-bp-func skoolkit-foreing-func "$shot" --updat); rc=$?
check "HS-157d" "every unknown name is listed (declared ones excluded, a mistyped flag included)" 2 $rc "$out" \
    "skoolkit-foreing-func --updat"
out=$(run_preflight "$REG_CONF" "$REG_FUNC" --update bogus-shot); rc=$?
check "HS-157f" "--update with an unknown name is a harness fault naming it" 2 $rc "$out" \
    "declared in neither" "bogus-shot"
out=$(run_preflight "$REG_CONF" "$REG_FUNC" ""); rc=$?
check "HS-157h" "an empty row name is a harness fault, not a bash error" 2 $rc "$out" \
    "HARNESS FAULT" "an empty row name"

# ---------------- membership checks must never lose to SIGPIPE (Task 88b) ----------------
# The suite asks "is this name in that list?" in three places: want() in
# test-functions.inc, plus the rewind-func build guard and the end-of-run completeness
# cross-check in regression.sh. All three used
# `printf '%s\n' "${LIST[@]}" | grep -qx "$name"`, which is unsound under the
# `set -o pipefail` those files run under: grep -q exits the instant it matches, the
# printf subshell can then die of SIGPIPE (141), and pipefail promotes 141 to the
# PIPELINE's status — so a name that IS present reports as absent.
#
# Why these rows exist at all, given the real completeness check cannot be driven here:
# that check only runs on a FULL suite (no filter, not update mode), and this self-test is
# itself invoked BY the suite as harness-selftest-func — driving a second full run from
# here would recurse. So HS-28/29 pin the SEMANTICS of the membership pattern in isolation
# (bash-only, no jnext binary, sub-second), and HS-30 is what BINDS every suite source —
# the driver, test-functions.inc and each scripts/*.sh — to them by refusing the unsound
# idiom textually. The pair matters: without HS-30 these rows test a copy of the pattern
# and would happily stay green while the suite regressed.
#
# Determinism comes from SIZE, not from repetition. The writer must be BLOCKED in write()
# for SIGPIPE to land, so the payload has to exceed the pipe buffer (65536 on Linux):
# measured on this host at 0/60 false absents with a 32 KB payload, 13/60 at 64 KB and
# 60/60 at 130 KB. 200 KB is used here and was measured at 20/20 discrimination. If this
# row ever flaps, the fix is MORE padding, never fewer iterations.
membership_probe() {   # membership_probe <hash|pipe> <target> -> FOUND | ABSENT
    ( set -euo pipefail
      local pad; pad=$(head -c 200000 /dev/zero | tr '\0' 'z')
      local LIST=(alpha-func beta-func "pad_$pad")
      if [[ "$1" == hash ]]; then
          declare -A H; local n; for n in "${LIST[@]}"; do H["$n"]=1; done
          if [[ -n "${H[$2]:-}" ]]; then echo FOUND; else echo ABSENT; fi
      else
          if printf '%s\n' "${LIST[@]}" | grep -qx "$2"; then echo FOUND; else echo ABSENT; fi  # lint-pipe-grepq: allow (builds the hazard on purpose)
      fi )
}
probe_count() {        # probe_count <impl> <target> <n> -> "<found>/<n>"
    local f=0 i
    for ((i = 0; i < $3; i++)); do [[ "$(membership_probe "$1" "$2")" == FOUND ]] && f=$((f + 1)); done
    echo "$f/$3"
}

got=$(probe_count hash alpha-func 20)
check "HS-28" "membership: a PRESENT name is found every time, at any list size" 0 0 "$got" "20/20"

# Both directions, so a membership check that simply always says "yes" cannot pass.
present=$(probe_count hash beta-func 5)
absent=$(probe_count hash not-a-test-func 5)
check "HS-29" "membership: present name found, absent name NOT found (no blanket yes)" 0 0 \
    "present=$present absent=$absent" "present=5/5" "absent=0/5"

# The binding guard: no suite source may reintroduce the unsound idiom — the scan covers
# the driver, the shared lib and every scripts/*.sh. Comments are stripped first so the
# explanatory text above each fixed site does not self-trigger.
offenders=""
for src in "$REG" \
           "$PROJECT_DIR/test/00regression/test-functions.inc" \
           "$PROJECT_DIR"/test/00regression/scripts/*.sh; do
    hits=$(sed -E 's/^[[:space:]]*#.*$//' "$src" | grep -nE "printf.*\|[[:space:]]*grep[[:space:]]+-q" || true)
    [[ -z "$hits" ]] || offenders+="${src##*/}: ${hits}"$'\n'
done
check "HS-30" "no suite source reintroduces 'printf ... | grep -q' membership" 0 0 \
    "offenders=[${offenders}]" "offenders=[]"

# ------------------------------------------- SD clone cleanup on a signal
# GH #75: the harness clones the ~1 GB SD master into $HOME/.jnext/runs for
# the duration of a run. Cleaning that up on the NORMAL exit paths is the easy
# half and was already green while the script leaked a gigabyte per run twice
# over: first because a second `trap ... EXIT` REPLACES the first rather than
# adding to it, then because an EXIT-only trap does not fire at all when the
# shell is killed by an untrapped signal. Measured on that version, 20% of
# SIGINTs and 45% of SIGTERMs delivered mid-run leaked the clone — and `make
# unit-test` runs the harness as a foreground recipe in the terminal's process
# group, so Ctrl-C is the ordinary way a user ends a slow run.
#
# Neither leak was visible to any test: a green run cleans up correctly, and
# the whole triplet passed throughout. So it is pinned here.
#
# Hermetic and fast: a fake $HOME with a TINY file standing in for the master,
# so the clone is instant and the real ~/.jnext is never touched. The stub
# suite sleeps, so the signal lands in the parallel `wait` — the window that
# actually leaked. JNEXT_TEST_SD_IMAGE must be unset: inherited from an outer
# run it would make the harness report `preset` and skip cloning entirely,
# which would make this test pass without proving anything.
# This is a SOURCE-SCAN guard, like HS-30 above, and that is a deliberate
# choice over a functional one. Read this before "improving" it into a test
# that actually sends a signal.
#
# The leak is real: with EXIT-only traps, `timeout --signal=TERM <d>s` against
# this harness leaks the clone — measured here at 1/8 across d = 0.2 .. 1.6s,
# and independently at 20% (INT) / 45% (TERM) by review. With INT and TERM
# trapped it is 0/10 over the same sweep, including three repeats of the exact
# duration that leaked.
#
# But a functional row is a bad guard for it, and that was proven rather than
# assumed. A first attempt built a hermetic fixture (fake $HOME, tiny stand-in
# master, stub suite sleeping, signal sent once the clone appeared) and it
# PASSED WITH THE FIX REVERTED — bash does run an EXIT trap for most
# signal-death paths, so the vulnerable window is narrow and depends on where
# in the run the signal lands. A probabilistic row that passes against the bug
# ~7 times in 8 is worse than no row: it launders the bug as covered.
#
# So the guard asserts the property that closes the window, deterministically:
# every EXIT trap in the harness also lists INT and TERM. It cannot regress
# silently, and it costs nothing to run.
# Scans EVERY script that cleans up a ~1 GB SD clone, not just the unit
# harness. The bug appeared three times in one branch — run-unit-tests.sh
# twice, then bench.sh again 18 minutes after the second fix — and a guard
# covering only the file that happened to be fixed first would not have
# caught the third. test-functions.inc carried it from GH #65 and was found
# by the same review.
CLEANUP_SCRIPTS=("$HARNESS"
                 "$PROJECT_DIR/test/bench/bench.sh"
                 "$PROJECT_DIR/test/bench/ab-hotlatch.sh"
                 "$PROJECT_DIR/test/bench/perf-attach.sh"
                 "$PROJECT_DIR/test/bench/web/browser-bench.sh"
                 "$PROJECT_DIR/test/00regression/test-functions.inc")

# (a) each script handles INT and TERM at all.
missing=""
for src in "${CLEANUP_SCRIPTS[@]}"; do
    grep -qE "^[[:space:]]*trap[[:space:]].*[[:space:]]INT([[:space:]]|$)" "$src" || missing+="${src##*/}:INT "
    grep -qE "^[[:space:]]*trap[[:space:]].*[[:space:]]TERM([[:space:]]|$)" "$src" || missing+="${src##*/}:TERM "
done
check "HS-40" "every SD-clone cleanup script handles INT and TERM (GH #75)" 0 0 \
    "missing=[${missing}]" "missing=[]"

# (b) and each INT/TERM handler EXITS. This is the half that matters and the
# half a syntax check nearly missed: `trap 'cleanup' EXIT INT TERM` satisfies
# (a) but runs the handler and RESUMES, so regression.sh deleted its own SD
# clone and carried on for another four minutes producing 58 FAIL / 4 PASS
# against a missing image — failures indistinguishable from a real regression.
# The property that matters is that the process STOPS, and the nearest thing
# to it a source scan can assert is that the handler body calls exit.
#
# A trap listing EXIT alongside INT/TERM is also rejected outright: the same
# body cannot both be the normal-exit handler (which must NOT exit, or it
# recurses) and the signal handler (which must).
noexit=""
for src in "${CLEANUP_SCRIPTS[@]}"; do
    while IFS= read -r line; do
        [[ -z "$line" ]] && continue
        if grep -qE "[[:space:]]EXIT([[:space:]]|$)" <<<"$line"; then
            noexit+="${src##*/}: shares handler with EXIT: ${line}"$'\n'
        elif ! grep -qE "exit[[:space:]]+[0-9]+" <<<"$line"; then
            noexit+="${src##*/}: handler does not exit: ${line}"$'\n'
        fi
    done < <(grep -nE "^[[:space:]]*trap[[:space:]].*[[:space:]](INT|TERM)([[:space:]]|$)" "$src" || true)
done
check "HS-41" "every INT/TERM handler exits instead of resuming (GH #75)" 0 0 \
    "bad=[${noexit}]" "bad=[]"

# (c) and — the one that actually matters — the handler must TERMINATE the
# shell, which no source scan can establish. HS-41 asserts the handler body
# contains `exit <n>`; review broke that in one move with `(exit 130)`, which
# passes the regex and cleans up. Under the real scripts' `set -e` an
# UNGUARDED failing handler command self-terminates the shell via errexit
# (measured for GH #79: the probe dies ~500 ms after the signal, and the real
# harness prints nothing past it), so since the probe was aligned to that
# strict mode it correctly accepts the bare `(exit 130)` shape. The escapes
# that REALLY resume are handlers whose last status is success — a
# cleanup-only handler (the GH #75 incident shape), `(exit 130) || true`
# (still passes HS-41's regex), `; true`, a function call returning 0, a
# trailing `&` — and refining the regex against those is whack-a-mole
# against an unbounded pattern space.
#
# So run the REAL trap statements, lifted verbatim from each script, in a
# minimal shell with stub cleanup functions, signal it, and measure. This is
# viable where the leak test was not: termination is not a narrow race — every
# correct shape dies within a second of the signal and every broken one hangs
# indefinitely, measured across 35+ trials in review. Hermetic and ~1s total.
sig_terminates() {   # sig_terminates <trap-statement> <signal> -> "died=<y|n> cleaned=<y|n>"
    local line=$1 sig=$2
    local marker="$T/sigmarker-$$-$RANDOM" probe="$T/sigprobe-$$-$RANDOM.sh"
    [[ -n "$line" ]] || { echo "died=n cleaned=n"; return; }
    {   echo '#!/usr/bin/env bash'
        echo 'set -euo pipefail'
        echo "TMPDIR_RUN=$(printf %q "$T/sigtmp")"
        echo 'mkdir -p "$TMPDIR_RUN"'
        # One stub for whichever cleanup function this script's trap names.
        echo "unit_cleanup()       { touch $(printf %q "$marker"); return 0; }"
        echo "bench_cleanup()      { touch $(printf %q "$marker"); return 0; }"
        echo "regression_cleanup() { touch $(printf %q "$marker"); return 0; }"
        echo "$line"
        # A LOOP, not a single `sleep`. With one sleep the probe ends the moment
        # the signal kills that sleep, so even a handler that "cleans up and
        # resumes" terminates — the first version of this row did that and
        # passed against all three known-broken shapes. The loop reproduces
        # regression.sh's actual structure: a per-item loop that tolerates its
        # own errors (`|| true`), so a resuming handler keeps grinding. That
        # explicit tolerance is what lets the probe run under the real
        # scripts' full `set -euo pipefail` (GH #79 — it used to drop `-e`
        # instead, diverging from the environment it stands in for): without
        # it, the interrupted sleep's status 130 would trip errexit and even a
        # broken cleanup-and-resume handler would appear to terminate.
        echo 'for _ in $(seq 1 120); do sleep 0.5 || true; done'
    } > "$probe"
    # Measured by WALL TIME, not exit status: `timeout` returns 124 whenever it
    # had to signal at all, so the status says nothing about whether the process
    # then died — that mistake made the first version of this row fail against
    # correct code. --kill-after bounds a handler that never terminates.
    local t0 t1 elapsed
    t0=$(date +%s%N)
    timeout --signal="$sig" --kill-after=3s 0.5s bash "$probe" >/dev/null 2>&1
    t1=$(date +%s%N)
    elapsed=$(( (t1 - t0) / 1000000 ))          # ms
    # A correct handler exits at the signal (~500 ms). A broken one survives it
    # and is SIGKILLed 3s later (~3500 ms). The 2000 ms threshold leaves 1.5 s
    # of headroom either side — deliberately wide, because this project has
    # been burned by tight wall-clock budgets on a loaded box before
    # (audio-underrun-func / screenshot-paused-func, the reason JNEXT_TEST_JOBS
    # is capped). The extra second of runtime is worth not learning that again
    # on a CI runner.
    local died=y; [[ "$elapsed" -gt 2000 ]] && died=n
    local cleaned=n; [[ -e "$marker" ]] && cleaned=y
    rm -f "$marker" "$probe"
    echo "died=$died cleaned=$cleaned"
}

# EVERY registration is probed, not the first one found. run-unit-tests.sh
# arms its INT/TERM traps TWICE by design — once early to cover the preflight
# `die()` paths, then again before the suite loop, which replaces it and is the
# only one live during the parallel `wait` (the window that caused the original
# bug). An earlier version of this row took `grep ... | head -1` and therefore
# probed the early trap and never looked at the live one: review mutated only
# the second registration and got a 16-second hang past HS-40, HS-41 AND HS-42
# with all three green. `tail -1` would fix today's two-layer shape and break
# again silently on a third layer, so the loop probes them all.
sig_results=""
for src in "${CLEANUP_SCRIPTS[@]}"; do
    for sig in INT TERM; do
        n=0
        while IFS= read -r tline; do
            [[ -z "$tline" ]] && continue
            n=$((n + 1))
            r=$(sig_terminates "$tline" "$sig")
            [[ "$r" == "died=y cleaned=y" ]] || sig_results+="${src##*/}/${sig}#${n}: ${r} "
        done < <(grep -E "^[[:space:]]*trap[[:space:]].*[[:space:]]${sig}([[:space:]]|$)" "$src" || true)
        # A script with no registration at all for this signal is itself a
        # failure — HS-40 covers that, but say so here too rather than
        # silently probing nothing and reporting clean.
        [[ "$n" -gt 0 ]] || sig_results+="${src##*/}/${sig}: no registration "
    done
done
check "HS-42" "real INT/TERM trap statements clean up AND terminate (GH #75)" 0 0 \
    "bad=[${sig_results}]" "bad=[]"

# ------------------------------------------- SD clone cleanup BODIES (GH #79)
# HS-42 proves the trap WIRING terminates — with the three cleanup functions
# STUBBED. A defect inside a real cleanup BODY is therefore invisible to it:
# `sleep 300` at the top of the real unit_cleanup() left this whole self-test
# green while every real harness run hung on exit — same observable symptom as
# GH #75, different root cause. So each REAL body is lifted verbatim from its
# script and executed once in a minimal shell:
#   - under the real scripts' `set -euo pipefail`,
#   - bounded by `timeout 10s`, so a hanging body is a FAIL in seconds, never
#     a hang of this self-test,
#   - wall-time asserted well under that bound (2 s threshold vs ~50 ms
#     nominal — the same generous-headroom reasoning as HS-42's),
#   - every directory the body owns must be GONE afterwards (its one job),
#   - a sibling run directory must SURVIVE: concurrent runs are live by
#     design, so cleanup may remove only ITS OWN state, and the shared runs/
#     parent is pruned only when empty.
# Everything the body touches points into a purpose-built fixture (fake $HOME
# included), so the real ~/.jnext is never involved.
#
# Extraction is LOUD: a function that cannot be found, or whose extraction
# looks truncated (no close brace back at column 0, or more than one function
# definition swallowed), yields a tuple no pattern matches — the row FAILS
# rather than quietly probing the wrong text.
cleanup_body_probe() {   # cleanup_body_probe <script> <fn> <var>...
    # -> "rc=<n> fast=<y|n> gone=<y|n> sibling=<y|n>"  |  "extract=FAILED(...)"
    # A <var> written `file:NAME` names a single FILE the body removes (the
    # bench scripts' ~/tmp clone image) rather than a directory; its fixture
    # sits in the fake ~/tmp beside a sibling image that must survive.
    local script=$1 fn=$2; shift 2
    local body first last ndefs
    body=$(sed -n "/^${fn}() {/,/^}/p" "$script")
    first="${body%%$'\n'*}"; last="${body##*$'\n'}"
    ndefs=$(grep -cE '^[A-Za-z_][A-Za-z0-9_]*\(\) \{' <<<"$body" || true)
    if [[ -z "$body" || "$first" != "${fn}() {" || "$last" != "}" || "$ndefs" -ne 1 ]]; then
        echo "extract=FAILED($fn: defs=${ndefs:-0})"
        return 0
    fi
    # Fixture: a fake $HOME holding one directory per variable the body
    # removes (each with a payload file standing in for the ~1 GB clone) plus
    # the sibling. TMP_DIR is the one variable that does NOT live under
    # $HOME/.jnext/runs in reality (it is a mktemp scratch), so its fixture
    # lives outside the fake home too.
    local fh="$T/bodyfix-$fn" probe="$T/bodyprobe-$fn.sh"
    rm -rf "$fh" "$fh-scratch"
    mkdir -p "$fh/.jnext/runs/other-live-run"
    touch "$fh/.jnext/runs/other-live-run/payload.img"
    {   echo '#!/usr/bin/env bash'
        echo 'set -euo pipefail'
        echo "HOME=$(printf %q "$fh")"
    } > "$probe"
    local var d fixtures=() file_sib=""
    for var in "$@"; do
        if [[ "$var" == file:* ]]; then
            var=${var#file:}; d="$fh/tmp/fx-$var.img"
            file_sib="$fh/tmp/other-live-run.img"
            mkdir -p "$fh/tmp"; touch "$d" "$file_sib"
            fixtures+=("$d")
            echo "$var=$(printf %q "$d")" >> "$probe"
            continue
        fi
        if [[ "$var" == TMP_DIR ]]; then d="$fh-scratch"; else d="$fh/.jnext/runs/fx-$var"; fi
        mkdir -p "$d"; touch "$d/payload.img"
        fixtures+=("$d")
        echo "$var=$(printf %q "$d")" >> "$probe"
    done
    printf '%s\n' "$body" >> "$probe"
    echo "$fn" >> "$probe"
    local t0 t1 elapsed rc
    t0=$(date +%s%N)
    timeout --kill-after=3s 10s bash "$probe" >/dev/null 2>&1; rc=$?
    t1=$(date +%s%N)
    elapsed=$(( (t1 - t0) / 1000000 ))          # ms
    local fast=y; [[ "$elapsed" -gt 2000 ]] && fast=n
    local gone=y
    for d in "${fixtures[@]}"; do [[ -e "$d" ]] && gone=n; done
    local sibling=n; [[ -e "$fh/.jnext/runs/other-live-run/payload.img" ]] && sibling=y
    [[ -z "$file_sib" || -e "$file_sib" ]] || sibling=n
    rm -rf "$fh" "$fh-scratch" "$probe"
    echo "rc=$rc fast=$fast gone=$gone sibling=$sibling"
}

out=$(cleanup_body_probe "$HARNESS" unit_cleanup UNIT_RUN_DIR)
check "HS-43a" "REAL unit_cleanup body: bounded, removes only its run dir (GH #79)" 0 0 \
    "$out" "rc=0 fast=y gone=y sibling=y"

out=$(cleanup_body_probe "$PROJECT_DIR/test/bench/bench.sh" bench_cleanup BENCH_RUN_DIR)
check "HS-43b" "REAL bench_cleanup body: bounded, removes only its run dir (GH #79)" 0 0 \
    "$out" "rc=0 fast=y gone=y sibling=y"

out=$(cleanup_body_probe "$PROJECT_DIR/test/00regression/test-functions.inc" regression_cleanup RUN_DIR TMP_DIR)
check "HS-43c" "REAL regression_cleanup body: bounded, removes its dirs (GH #79)" 0 0 \
    "$out" "rc=0 fast=y gone=y sibling=y"

# The two bench scripts that clone the SD image to a per-run ~/tmp FILE.
# HS-42 covers their trap wiring against a STUB; these run the real bodies.
out=$(cleanup_body_probe "$PROJECT_DIR/test/bench/ab-hotlatch.sh" bench_cleanup file:CLONE)
check "HS-43d" "REAL ab-hotlatch bench_cleanup body: bounded, removes only its clone file" 0 0 \
    "$out" "rc=0 fast=y gone=y sibling=y"

out=$(cleanup_body_probe "$PROJECT_DIR/test/bench/perf-attach.sh" bench_cleanup file:CLONE)
check "HS-43e" "REAL perf-attach bench_cleanup body: bounded, removes only its clone file" 0 0 \
    "$out" "rc=0 fast=y gone=y sibling=y"

# ------------------------------------------------ host load (GH #245)
# The regression suite flags a FAIL that happened on a loaded host and names
# every failed row at the end, so whether a red row might be contention is
# answered by the harness rather than by a reader's memory of which rows are
# sensitive. These rows drive the REAL suite library (sourced whole, in a child
# shell with a fake $HOME so no SD clone is made) against a fake /proc/loadavg,
# and pin both halves: the warning appears on a loaded host and NOT on an idle
# one, and in neither case does the verdict change.
load_probe() {   # load_probe <1-min load> <cpus> <bash snippet>
    local fh="$T/loadfix"
    rm -rf "$fh"; mkdir -p "$fh"
    printf '%s 0.00 0.00 1/100 12345\n' "$1" > "$T/loadavg"
    HOME="$fh" JNEXT_REGRESSION_LOADAVG_FILE="$T/loadavg" JNEXT_REGRESSION_NPROC="$2" \
        timeout --kill-after=3s 10s bash -c \
        "set -euo pipefail; source '$PROJECT_DIR/test/00regression/test-functions.inc'; $3" 2>&1
}
# How many lines of <text> match <fixed string> — for the ABSENCE halves, which
# check() (patterns must be present) cannot express on its own.
count_of() { grep -cF -- "$2" <<<"$1" || true; }

out=$(load_probe 12.5 12 'CURRENT_ROW=fake-func; fail_row " (boom)"; echo "fail=$fail"'); rc=$?
check "HS-50" "a FAIL on a loaded host is flagged on the spot, and still counts as a FAIL (GH #245)" 0 $rc "$out" \
    "FAIL" " (boom)" "^ host load 12.5 on 12 CPUs when this row failed" "re-run it SOLO" "fail=1"

out=$(load_probe 3.0 12 'CURRENT_ROW=fake-func; fail_row " (boom)"; echo "fail=$fail"'); rc=$?
out+=$'\n'"warned=$(count_of "$out" "when this row failed")"
check "HS-51" "the control: the same FAIL on an idle host is NOT flagged, and still counts (GH #245)" 0 $rc "$out" \
    "FAIL" " (boom)" "fail=1" "warned=0"

loaded_run='load_report start; begin_func a-func; fail_row; begin_func b-func; pass_row; load_report end; load_summary'
out=$(load_probe 12.5 12 "$loaded_run"); rc=$?
out+=$'\n'"passed-row-listed=$(count_of "$out" "b-func (")"
check "HS-52" "a loaded run records the load at start and end, names every failed row, and warns (GH #245)" 0 $rc "$out" \
    "host load at start: 12.5 (1-min) on 12 CPUs" "host load at end: 12.5" "Failed rows:" \
    "a-func (1-min load 12.5)" "WARNING: this run was on a loaded host" \
    "The FAIL verdict above stands" "passed-row-listed=0"

out=$(load_probe 3.0 12 "$loaded_run"); rc=$?
out+=$'\n'"warned=$(count_of "$out" "loaded host")"
check "HS-53" "the control: an idle run still names its failed rows, but does NOT warn (GH #245)" 0 $rc "$out" \
    "Failed rows:" "a-func (1-min load 3.0)" "warned=0"

# No load average to read (not Linux, or /proc not mounted): say "unknown",
# never flag, never print the shell's own error, and still count the FAIL.
out=$(load_probe 12.5 12 "LOADAVG_FILE=$T/no-such-loadavg; $loaded_run; echo \"fail=\$fail\""); rc=$?
out+=$'\n'"warned=$(count_of "$out" "loaded host") noise=$(count_of "$out" "No such file")"
check "HS-55" "an unreadable load average reads 'unknown', is never flagged, and the FAIL still counts (GH #245)" 0 $rc "$out" \
    "host load at start: unknown" "a-func (1-min load unknown)" "fail=1" "warned=0 noise=0"

# ---------------- a sourced row must not clobber the counters (CI, v1.0.66) ----------------
# Rows are SOURCED into the harness shell. script-replay-edge-func did `skip=""`,
# which zeroed an earlier SKIP: CI (where gdb-z88dk-func skips) reported 214 of
# 215 rows and an empty `Skip:`, while every local run stayed green. The driver
# now wraps each row in row_counters_snapshot/row_counters_check; these rows
# drive that guard around REAL sourced stub rows, through the same library.
mkdir -p "$T/rows"
printf '%s\n' 'begin_func clobber-func' 'skip=""' 'pass_row' > "$T/rows/clobber-func.sh"
printf '%s\n' 'begin_func good-func' 'skip_row " (stub)"' > "$T/rows/good-func.sh"
printf '%s\n' 'begin_func twice-func' 'pass_row' 'pass_row' > "$T/rows/twice-func.sh"
printf '%s\n' 'if want quiet-func; then begin_func quiet-func; pass_row; fi' > "$T/rows/quiet-func.sh"
guarded() {   # guarded <row> — an earlier SKIP, then <row> sourced inside the guard
    echo "begin_func early-func; skip_row; row_counters_snapshot $1; source '$T/rows/$1.sh'; row_counters_check; echo \"after: \$pass/\$fail/\$skip\""
}

out=$(load_probe 0.5 12 "$(guarded clobber-func)"); rc=$?
out+=$'\n'"reached=$(count_of "$out" "after:")"
check "HS-68a" "a sourced row that clobbers \$skip after an earlier SKIP is a harness fault NAMING the row" 2 $rc "$out" \
    "HARNESS FAULT" "clobber-func" "left the harness counter" "\$skip" "0/0/1 pass/fail/skip before the row" "reached=0"

out=$(load_probe 0.5 12 "$(guarded good-func)"); rc=$?
out+=$'\n'"faults=$(count_of "$out" "HARNESS FAULT")"
check "HS-68b" "the NULL control: a row that leaves the counters alone and reports one result passes the guard" 0 $rc "$out" \
    "after: 0/0/2" "faults=0"

out=$(load_probe 0.5 12 "$(guarded twice-func)"); rc=$?
check "HS-68c" "a row that reports two results is a harness fault naming it" 2 $rc "$out" \
    "HARNESS FAULT" "twice-func" "reported" "a row reports exactly 1"

out=$(load_probe 0.5 12 "FILTER_TESTS=(other-func); IS_FILTERED=([other-func]=1); $(guarded quiet-func)"); rc=$?
out+=$'\n'"faults=$(count_of "$out" "HARNESS FAULT")"
check "HS-68d" "a row a name filter leaves out reports nothing, and the guard expects nothing of it" 0 $rc "$out" \
    "after: 0/0/1" "faults=0"

runner="$PROJECT_DIR/test/00regression/row-runner.sh"
out="snap=$(grep -cE '^[[:space:]]*row_counters_snapshot "\$row"$' "$runner") check=$(grep -cE '^[[:space:]]*row_counters_check$' "$runner")"
out+=" sourced=$(grep -cE '^[[:space:]]*source "\$row_script"$' "$runner")"
check "HS-68e" "the row runner wraps every sourced functional row in the counter guard (GH #295)" 0 0 "$out" "snap=1 check=1 sourced=1"

# The library is only half of it: the driver must call it, and the screenshot
# rows must name themselves (they report through fail_row without begin_func).
# Source-scan, like HS-30/HS-40 — a harness that quietly stopped calling the
# summary would leave HS-50..53 green.
reg="$PROJECT_DIR/test/00regression/regression.sh"
out="start=$(grep -cE '^load_report start$' "$reg") end=$(grep -cE '^load_report end$' "$reg")"
out+=" summary=$(grep -cE '^load_summary$' "$reg")"
out+=" shots=$(grep -cE '^[[:space:]]*CURRENT_ROW=\$test_name$' "$PROJECT_DIR/test/00regression/scripts/screenshots.sh")"
check "HS-54" "regression.sh reports the load at start and end and prints the summary; screenshot rows name themselves (GH #245)" 0 0 \
    "$out" "start=1 end=1 summary=1 shots=1"

# ---------------- parallel functional rows (GH #295) ----------------
# Every functional row now runs in a process of its own, several at once, and
# the driver merges the results. These rows drive the REAL scheduler
# (parallel-rows.inc) and the REAL row runner against stub rows, through the
# real suite library in a child shell with a fake $HOME, and inject each way a
# row process can go wrong. Each must be a loud, NAMED outcome — a harness
# fault where the accounting cannot be trusted, a FAIL where the row itself
# misbehaved — never a quietly shorter or longer total.
mkdir -p "$T/prows"
prow() { printf '%s\n' "${@:2}" > "$T/prows/$1.sh"; }   # prow <name> <line...>
prow ok-func     'begin_func ok-func' 'pass_row " (stub)"'
prow ok2-func    'begin_func ok2-func' 'pass_row " (stub)"'
prow skip-func   'begin_func skip-func' 'skip_row " (stub)"'
prow fail-func   'begin_func fail-func' 'fail_row " (stub)"'
prow slow1-func  'begin_func slow1-func' 'sleep 2' 'pass_row " (slow)"'
prow slow2-func  'begin_func slow2-func' 'sleep 2' 'pass_row " (slow)"'
prow twice-func  'begin_func twice-func' 'pass_row' 'pass_row'
prow silent-func ':'
prow crash-func  'begin_func crash-func' 'exit 3'
prow slowtag-func 'begin_func slowtag-func' 'sleep 4' 'pass_row " (slow, own bound)"'
prow hang2-func 'begin_func hang2-func' 'sleep 60' 'pass_row'
prow hang-func   'begin_func hang-func' 'sleep 60' 'pass_row'
prow intruder-func 'mkdir -p "$TMP_DIR/../victim-func"' 'begin_func intruder-func' 'pass_row'
prow victim-func 'begin_func victim-func' 'pass_row'
prow lateintruder-func 'mkdir -p "$TMP_DIR/../victim-func"; touch "$TMP_DIR/../victim-func/x"' 'begin_func lateintruder-func' 'pass_row'
prow trapper-func 'trap ":" EXIT' 'begin_func trapper-func' 'pass_row'
prow writer-func 'printf x >> "$RUN_DIR/sdcard/jnext-sdcard.img"' 'begin_func writer-func' 'pass_row'

par_probe() {   # par_probe <bash snippet> — the real scheduler, stub rows, fake $HOME
    local fh="$T/parfix"
    rm -rf "$fh"; mkdir -p "$fh"
    printf '0.50 0.00 0.00 1/100 12345\n' > "$T/loadavg-idle"
    HOME="$fh" JNEXT_REGRESSION_LOADAVG_FILE="$T/loadavg-idle" JNEXT_REGRESSION_NPROC=12 \
        timeout --kill-after=3s 40s bash -c \
        "set -euo pipefail
         source '$PROJECT_DIR/test/00regression/test-functions.inc'
         source '$PROJECT_DIR/test/00regression/parallel-rows.inc'
         SCRIPTS_DIR='$T/prows'; JNEXT=/bin/false; declare -A IS_PRIVATE_SD=() ROW_BOUND_OF=()
         $1" 2>&1
}
phase() {   # phase <lanes> <row...> — one phase, then the end-of-run checks and the tally
    echo "t0=\$SECONDS; func_phases_begin; run_func_phase stub $1 ${*:2}; func_phases_end; echo \"after: \$pass/\$fail/\$skip [\${REPORTED_FUNC[*]}] elapsed=\$(( SECONDS - t0 ))\""
}
# line_of <text> <fixed> — first line number holding <fixed>, 0 if none
line_of() { local n; n=$(grep -nF -- "$2" <<<"$1" | head -n 1 | cut -d: -f1); echo "${n:-0}"; }

out=$(par_probe "$(phase 3 slow1-func slow2-func ok-func)"); rc=$?
el=$(grep -oE 'elapsed=[0-9]+' <<<"$out" | cut -d= -f2)
a=$(line_of "$out" "[slow1-func]"); b=$(line_of "$out" "[slow2-func]"); c=$(line_of "$out" "[ok-func]")
out+=$'\n'"parallel=$(( ${el:-99} < 4 ? 1 : 0 )) ordered=$(( a > 0 && a < b && b < c ? 1 : 0 ))"
check "HS-69a" "the control: rows run at once, and are printed and merged in declared order (GH #295)" 0 $rc "$out" \
    "after: 3/0/0 [slow1-func slow2-func ok-func]" "parallel=1 ordered=1"

out=$(par_probe "$(phase 2 ok-func twice-func ok2-func)"); rc=$?
check "HS-69b" "a row that reports twice is a harness fault naming it (GH #295)" 2 $rc "$out" \
    "HARNESS FAULT" "twice-func" "raised a harness fault in its row process" "a row reports exactly 1"

out=$(par_probe "$(phase 2 ok-func silent-func)"); rc=$?
check "HS-69c" "a row that reports nothing is a harness fault naming it (GH #295)" 2 $rc "$out" \
    "HARNESS FAULT" "silent-func" "raised a harness fault in its row process" "a row reports exactly 1 (pass/fail/skip 0/0/0 -> 0/0/0)"

out=$(par_probe "$(phase 1 crash-func ok-func)"); rc=$?
check "HS-69d" "a row that dies before reporting is a FAIL naming it, and the run goes on (GH #295)" 0 $rc "$out" \
    "[crash-func]" "died with exit 3 before reporting" "after: 1/1/0 [crash-func ok-func]"

out=$(par_probe "ROW_BOUND=2; $(phase 2 hang-func ok-func)"); rc=$?
el=$(grep -oE 'elapsed=[0-9]+' <<<"$out" | cut -d= -f2)
out+=$'\n'"bounded=$(( ${el:-99} < 15 ? 1 : 0 ))"
check "HS-69e" "a row that hangs is killed at its bound and FAILs naming it; the others still run (GH #295)" 0 $rc "$out" \
    "outlived its 2 s bound" "after: 1/1/0 [hang-func ok-func]" "bounded=1"

out=$(par_probe "ROW_BOUND=2; ROW_BOUND_OF[slowtag-func]=30; $(phase 2 slowtag-func hang-func)"); rc=$?
el=$(grep -oE 'elapsed=[0-9]+' <<<"$out" | cut -d= -f2)
out+=$'\n'"bounded=$(( ${el:-99} < 15 ? 1 : 0 ))"
check "HS-69p" "a row's bound= tag replaces the driver bound for that row only: it outlives ROW_BOUND and passes, the untagged hang is still killed" 0 $rc "$out" \
    "(slow, own bound)" "outlived its 2 s bound" "after: 1/1/0 [slowtag-func hang-func]" "bounded=1"

out=$(par_probe "ROW_BOUND=2; ROW_BOUND_OF[hang2-func]=3; $(phase 2 hang2-func hang-func)"); rc=$?
check "HS-69t" "a killed row's FAIL names ITS bound: a tagged hanger 3 s, an untagged one 2 s" 0 $rc "$out" \
    "outlived its 3 s bound" "outlived its 2 s bound" "after: 0/2/0 [hang2-func hang-func]"

out=$(par_probe "$(phase 1 intruder-func victim-func)"); rc=$?
check "HS-69f" "a row that writes into a later row's directory is refused when that row starts (GH #295)" 2 $rc "$out" \
    "HARNESS FAULT" "victim-func" "already exists before the row started"

out=$(par_probe "$(phase 1 victim-func lateintruder-func)"); rc=$?
check "HS-69g" "a row that writes into a finished row's directory is a harness fault at the end (GH #295)" 2 $rc "$out" \
    "HARNESS FAULT" "entries left under the per-row directories" "victim-func"

out=$(par_probe "$(phase 1 trapper-func)"); rc=$?
check "HS-69h" "a row whose own trap replaces the library's cleanup is caught by its leftovers (GH #295)" 2 $rc "$out" \
    "HARNESS FAULT" "trapper-func" "exited but its directories are still there"

# The shared clone: an untagged row WRITING to it is a fault; tagged
# private-sd, the same row writes only its own copy. A one-line stand-in
# image keeps it to a few bytes.
shared='mkdir -p "$RUN_DIR/sdcard"; printf card > "$RUN_DIR/sdcard/jnext-sdcard.img"'
out=$(par_probe "$shared; $(phase 2 ok-func writer-func)"); rc=$?
check "HS-69i" "an untagged row that writes to the shared SD clone is a harness fault (GH #295)" 2 $rc "$out" \
    "HARNESS FAULT" "shared SD clone CHANGED" "private-sd"

out=$(par_probe "$shared; IS_PRIVATE_SD[writer-func]=1; $(phase 2 ok-func writer-func); echo \"card=\$(cat \"\$RUN_DIR/sdcard/jnext-sdcard.img\")\""); rc=$?
check "HS-69j" "the control: tagged private-sd, the same row writes its own copy and the run is clean (GH #295)" 0 $rc "$out" \
    "after: 2/0/0 [ok-func writer-func]" "card=card"

out=$(par_probe "$(phase 2 fail-func skip-func ok-func); load_summary"); rc=$?
check "HS-69k" "a row process's FAIL, its failed-row record and the tally all reach the driver (GH #295)" 0 $rc "$out" \
    "after: 1/1/1 [fail-func skip-func ok-func]" "Failed rows:" "fail-func (1-min load 0.50)"

out=$(par_probe "ROW_BOUND=4; JNEXT_REGRESSION_HEARTBEAT=1; $(phase 2 hang-func ok-func)"); rc=$?
check "HS-69l" "a heartbeat names the rows still running while the phase waits on them (GH #295)" 0 $rc "$out" \
    "[heartbeat] stub:" "still running: hang-func"

out=$(par_probe "$(phase 2 skip-func ok-func); echo \"skipped=[\${SKIPPED_ROWS[*]}]\""); rc=$?
check "HS-69m" "a row process's SKIP reaches the driver BY NAME, for the stamp's refusal (GH #295)" 0 $rc "$out" \
    "skipped=[skip-func]"

printf '20.00 0.00 0.00 1/100 12345\n' > "$T/loadavg-busy20"
solo='declare -A IS_DECLARED_FUNC=([a-func]=1 [b-func]=1); LOADAVG_FILE=$1;'
solo_case() {   # solo_case <loadavg> <fail-snippet>
    local fh="$T/solofix"; rm -rf "$fh"; mkdir -p "$fh"
    HOME="$fh" JNEXT_REGRESSION_NPROC=12 timeout --kill-after=3s 20s bash -c \
        "set -euo pipefail
         source '$PROJECT_DIR/test/00regression/test-functions.inc'
         source '$PROJECT_DIR/test/00regression/parallel-rows.inc'
         $solo $2
         if r=\$(solo_confirmable_fails); then echo \"eligible=[\$r]\"; else echo \"refused=[\$r]\"; fi" _ "$1" 2>&1
}
out=$(solo_case "$T/loadavg-busy20" 'CURRENT_ROW=a-func; fail_row; CURRENT_ROW=b-func; fail_row')
out+=$'\n'$(solo_case "$T/loadavg-idle" 'CURRENT_ROW=a-func; fail_row')
out+=$'\n'$(solo_case "$T/loadavg-busy20" 'CURRENT_ROW=a-func; fail_row; CURRENT_ROW=boot-48k; fail_row')
check "HS-69n" "only functional rows that FAILED ON A LOADED HOST may go to a solo re-run (GH #295)" 0 0 "$out" \
    "eligible=[a-func b-func]" "refused=[FAIL(s) that a solo re-run cannot confirm: a-func (failed on an idle host)]" \
    "boot-48k (not a functional row)"

# The cleanup path: a TERM to the driver while rows run must stop every row
# process and remove every directory (the review checked it by hand).
prow sleeper1-func 'echo $BASHPID >> "'"$T"'/sleeper.pids"' 'echo "$TMP_DIR" >> "'"$T"'/sleeper.dirs"' 'sleep 30 & echo $! >> "'"$T"'/sleeper.pids"; wait' 'begin_func sleeper1-func' 'pass_row'
prow sleeper2-func 'echo $BASHPID >> "'"$T"'/sleeper.pids"' 'sleep 30 & echo $! >> "'"$T"'/sleeper.pids"; wait' 'begin_func sleeper2-func' 'pass_row'
rm -f "$T/sleeper.pids" "$T/sleeper.dirs"
rm -f "$T/driver.pid"
par_probe "echo \$\$ > '$T/driver.pid'; $(phase 2 sleeper1-func sleeper2-func)" > "$T/sleeper.out" 2>&1 &
sp=$!
for _ in $(seq 1 50); do [[ $(wc -l < "$T/sleeper.pids" 2>/dev/null || echo 0) -ge 4 ]] && break; sleep 0.2; done
dp=$(cat "$T/driver.pid" 2>/dev/null || true)
t0=$SECONDS
kill -TERM "$dp" 2>/dev/null; wait "$sp" 2>/dev/null
sleep 1
alive=0; for p in $(cat "$T/sleeper.pids" 2>/dev/null); do kill -0 "$p" 2>/dev/null && alive=$(( alive + 1 )); done
rdir=$(head -n1 "$T/sleeper.dirs" 2>/dev/null); tdir=$(dirname "$(dirname "${rdir:-/nonexistent/x/y}")")
out="pids=$(wc -l < "$T/sleeper.pids" 2>/dev/null) alive=$alive tmp-gone=$([[ -n "$rdir" && ! -e "$tdir" ]] && echo y || echo n) runs-gone=$([[ -z "$(ls -A "$T/parfix/.jnext/runs" 2>/dev/null)" ]] && echo y || echo n) fast=$(( SECONDS - t0 < 15 ? 1 : 0 ))"
check "HS-69o" "a TERM to the driver stops every running row process and removes every directory (GH #295)" 0 0 "$out" \
    "pids=4 alive=0 tmp-gone=y runs-gone=y fast=1"

# ---------------- one full run per host, on a quiet host (GH #295) ----------------
# Driven through regression.sh itself: JNEXT_REGRESSION_LOCK=force makes the
# fast --preflight-only run take the same lock and load-wait a full run takes.
lockf="$T/reg.lock"
# The load is FAKED idle unless a row says otherwise: a forced-slot run also
# waits for a quiet host, so on a really loaded box (this self-test runs inside
# the regression's own parallel phase) HS-70a..c would otherwise measure the
# host instead of the lock — which is exactly how they first failed.
printf '0.50 0.00 0.00 1/100 12345\n' > "$T/loadavg-idle"
slot_run() {   # slot_run <env...> — a forced-slot preflight run, bounded
    env JNEXT_REGRESSION_LOCK_FILE="$lockf" JNEXT_REGRESSION_LOADAVG_FILE="$T/loadavg-idle" \
        JNEXT_REGRESSION_NPROC=12 "$@" \
        timeout --kill-after=5s 60s bash "$REG" --preflight-only 2>&1
}
flock "$lockf" sleep 7 & holder=$!
sleep 1
t0=$SECONDS
out=$(slot_run JNEXT_REGRESSION_LOCK=force); rc=$?
out+=$'\n'"waited=$(( SECONDS - t0 >= 4 ? 1 : 0 ))"
wait "$holder" 2>/dev/null
check "HS-70a" "a second full run waits for the host lock, says so, then runs (GH #295)" 0 $rc "$out" \
    "another FULL regression run holds the host lock" "preflight OK" "waited=1"

flock "$lockf" sleep 20 & holder=$!
sleep 1
out=$(slot_run JNEXT_REGRESSION_LOCK=force JNEXT_REGRESSION_LOCK_WAIT=5); rc=$?
kill "$holder" 2>/dev/null; wait "$holder" 2>/dev/null
check "HS-70b" "the lock wait is bounded: a lock held too long is a harness fault (GH #295)" 2 $rc "$out" \
    "HARNESS FAULT" "for the full-run lock"

flock "$lockf" sleep 8 & holder=$!
sleep 1
t0=$SECONDS
out=$(slot_run); rc=$?
out+=$'\n'"quick=$(( SECONDS - t0 < 4 ? 1 : 0 )) waits=$(count_of "$out" "holds the host lock")"
kill "$holder" 2>/dev/null; wait "$holder" 2>/dev/null
check "HS-70c" "the control: a targeted run never takes the lock, even while it is held (GH #295)" 0 $rc "$out" \
    "preflight OK" "quick=1 waits=0"

printf '50.00 0.00 0.00 1/100 12345\n' > "$T/loadavg-busy"
out=$(slot_run JNEXT_REGRESSION_LOCK=force JNEXT_REGRESSION_LOADAVG_FILE="$T/loadavg-busy" \
               JNEXT_REGRESSION_NPROC=12 JNEXT_REGRESSION_LOAD_WAIT=5); rc=$?
check "HS-70d" "a full run on a loaded host waits (bounded), says why, then starts with a loud note (GH #295)" 0 $rc "$out" \
    "waiting for the host to quieten: 1-min load 50.00 > 12 CPUs" "starting anyway" "preflight OK"

# A TERM to the OUTER regression.sh only (not its process group) must stop the
# locked run and free the lock; it used to leave flock + the run holding it.
# The busy fake load keeps the locked run waiting in its quiet-host wait.
slot_run JNEXT_REGRESSION_LOCK=force JNEXT_REGRESSION_LOADAVG_FILE="$T/loadavg-busy" \
         JNEXT_REGRESSION_NPROC=12 JNEXT_REGRESSION_LOAD_WAIT=60 > "$T/outer.out" 2>&1 &
op=$!
for _ in $(seq 1 50); do grep -q 'waiting for the host' "$T/outer.out" 2>/dev/null && break; sleep 0.2; done
outer=""   # the regression.sh whose parent is timeout (the locked run's parent is flock)
for p in $(proc_with_args "bash $REG --preflight-only"); do
    [[ "$(proc_comm "$(proc_ppid "$p")")" == timeout ]] && outer=$p
done
held=$(flock -n "$lockf" true && echo free || echo held)
t0=$SECONDS
kill -TERM "$outer" 2>/dev/null; wait "$op" 2>/dev/null
sleep 1
out="outer=${outer:+found} before=$held after=$(flock -n "$lockf" true && echo free || echo held) fast=$(( SECONDS - t0 < 10 ? 1 : 0 )) runs=$(proc_with_args "bash $REG --preflight-only" | wc -l)"
check "HS-70e" "a TERM to the outer regression.sh alone stops the locked run and frees the lock (GH #295)" 0 0 "$out" \
    "outer=found before=held after=free" "fast=1" "runs=0"

# ---------------- regression stamps (GH #295) ----------------
# The REAL stamp script, run inside a throwaway git repository (it keys the
# repository it lives in), with its own stamp directory.
SR="$T/stamprepo"; SD="$T/stamps"
mkdir -p "$SR/test" "$SR/src" "$SR/doc/formats" "$SR/doc/man"
cp "$PROJECT_DIR/test/regression-stamp.sh" "$SR/test/"
echo 'int main(){}' > "$SR/src/main.cpp"; echo '# readme' > "$SR/README.md"
echo '{}' > "$SR/doc/formats/s.json"; echo 'notes' > "$SR/doc/notes.txt"
sg() { git -C "$SR" -c user.name=t -c user.email=t@t "$@" >/dev/null 2>&1; }
stamp() { JNEXT_REGRESSION_STAMP_DIR="$SD" timeout --kill-after=5s 30s bash "$SR/test/regression-stamp.sh" "$@" 2>&1; }
sg init -q; sg add -A; sg commit -qm base
st=$(stamp state)
out=$(stamp write "$st" pass=3 fail=0 skip=0 rows=3); rc=$?
out+=$'\n'"files=$(find "$SD" -type f 2>/dev/null | wc -l)"
check "HS-71a" "a green run on a clean tree writes a stamp keyed on its content (GH #295)" 0 $rc "$out" \
    "regression stamp written" "files=1"

echo 'more' >> "$SR/README.md"; echo 'x' >> "$SR/doc/notes.txt"; sg commit -qam docs
out=$(stamp check); rc=$?
check "HS-71b" "a docs-only commit after the run is still covered by its stamp (GH #295)" 0 $rc "$out" \
    "STAMP OK" "pass=3"

echo 'int x;' >> "$SR/src/main.cpp"
st=$(stamp state)
out=$(stamp write "$st" pass=3 fail=0 skip=0 rows=3; stamp check); rc=$?
check "HS-71c" "an uncommitted source change: no stamp is written, and the check says why (GH #295)" 1 $rc "$out" \
    "no regression stamp: the tree had uncommitted non-doc changes" "src/main.cpp" "NO STAMP: the work tree has 1"

sg commit -qam code
out=$(stamp check); rc=$?
check "HS-71d" "after a committed non-doc change the old stamp no longer matches (GH #295)" 1 $rc "$out" \
    "NO STAMP for this tree"

k1=$(stamp key); echo '{"a":1}' > "$SR/doc/formats/s.json"; sg commit -qam schema; k2=$(stamp key)
out="formats-keyed=$([[ "$k1" != "$k2" ]] && echo 1 || echo 0)"
k1=$(stamp key); echo 'y' >> "$SR/doc/notes.txt"; sg commit -qam notes; k2=$(stamp key)
out+=" notes-keyed=$([[ "$k1" != "$k2" ]] && echo 1 || echo 0)"
check "HS-71e" "doc/formats/ is a test input and changes the key; a plain doc does not (GH #295)" 0 0 "$out" \
    "formats-keyed=1 notes-keyed=0"

echo 'dirty doc' >> "$SR/README.md"
st=$(stamp state)
out=$(stamp write "$st" pass=3 fail=0 skip=0 rows=3; stamp check); rc=$?
check "HS-71f" "an uncommitted DOC edit does not stop the stamp, nor the check (GH #295)" 0 $rc "$out" \
    "regression stamp written" "STAMP OK"

st=$(stamp state); echo 'int y;' >> "$SR/src/main.cpp"; sg commit -qam during
out=$(stamp write "$st" pass=3 fail=0 skip=0 rows=3); rc=$?
check "HS-71g" "a non-doc commit DURING the run: no stamp for either tree (GH #295)" 0 $rc "$out" \
    "no regression stamp: the tree's non-doc content changed during the run"

# --- the keyed-path matrix, on the REAL paths (review round 1) ---
# Each path is committed once, then changed and committed again; the row reads
# whether the key moved. Non-doc classes MUST move it, documentation must NOT,
# and the documentation files a regression gate reads as input MUST.
keymove() {   # keymove <path> — 1 if a committed change to <path> moves the key
    local k1 k2
    mkdir -p "$SR/$(dirname "$1")"; echo a > "$SR/$1"; sg add -A; sg commit -qm "add $1"
    k1=$(stamp key); echo b >> "$SR/$1"; sg add -A; sg commit -qm "change $1"; k2=$(stamp key)
    [[ "$k1" != "$k2" ]] && echo 1 || echo 0
}
out=""
for kp in Makefile CMakeLists.txt test/00regression/functional_tests.conf tools/pgo-train.sh \
          .github/workflows/ci.yml src/core/emulator.cpp test/00regression/scripts/x-func.sh; do
    out+="$kp=$(keymove "$kp") "
done
# a gitlink (a submodule pointer) moving to another commit
k1=$(stamp key)
sg update-index --add --cacheinfo "160000,$(git -C "$SR" rev-parse HEAD),third_party/sub"; sg commit -qm gitlink
k2=$(stamp key)
sg update-index --add --cacheinfo "160000,$(git -C "$SR" rev-parse HEAD~2),third_party/sub"; sg commit -qm gitlink2
k3=$(stamp key)
out+="gitlink=$([[ "$k1" != "$k2" && "$k2" != "$k3" ]] && echo 1 || echo 0)"
check "HS-71h" "every non-doc class of path moves the key — Makefile, CMake, a .conf, tools/, .github/, a gitlink (GH #295)" 0 0 "$out" \
    "Makefile=1 CMakeLists.txt=1 test/00regression/functional_tests.conf=1 tools/pgo-train.sh=1 .github/workflows/ci.yml=1 src/core/emulator.cpp=1 test/00regression/scripts/x-func.sh=1 gitlink=1"

out=""
for kp in doc/testing/X-TEST-PLAN-DESIGN.md doc/notes2.txt src/doc/user-guide/01-introduction/x.md \
          src/doc/developer-guide/diagrams/x.dot doc/user-guide/search/search_index.json \
          test/00regression/nextsync/README.md ChangeLog README.md; do
    out+="$kp=$(keymove "$kp") "
done
check "HS-71i" "documentation does not move the key — doc/, src/doc/, any *.md, ChangeLog, the rendered guides (GH #295)" 0 0 "$out" \
    "doc/testing/X-TEST-PLAN-DESIGN.md=0 doc/notes2.txt=0 src/doc/user-guide/01-introduction/x.md=0 src/doc/developer-guide/diagrams/x.dot=0 doc/user-guide/search/search_index.json=0 test/00regression/nextsync/README.md=0 ChangeLog=0 README.md=0"

out=""
for kp in doc/formats/jns-snapshot.schema.json doc/man/jnext.1.md doc/testing/CURRENT-REGRESSION-STATE.md \
          src/doc/user-guide/appendix-a-reference/01-command-line-options.md; do
    out+="$kp=$(keymove "$kp") "
done
check "HS-71j" "the documentation a regression gate READS moves the key: schema, man page, CLI guide page, regression state (GH #295)" 0 0 "$out" \
    "doc/formats/jns-snapshot.schema.json=1 doc/man/jnext.1.md=1 doc/testing/CURRENT-REGRESSION-STATE.md=1 src/doc/user-guide/appendix-a-reference/01-command-line-options.md=1"

# --- cleanliness at each end separately, and the counts (review round 1) ---
st=$(stamp state); echo 'int z;' >> "$SR/src/main.cpp"; st_dirty=$(stamp state); sg checkout -- src/main.cpp
out=$(stamp write "$st_dirty" pass=3 fail=0 skip=0; echo "files=$(find "$SD" -name "$(stamp key)" | wc -l)"); rc=$?
check "HS-71k" "dirty at the START only (clean again at the end): no stamp (GH #295)" 0 $rc "$out" \
    "no regression stamp: the tree had uncommitted non-doc changes (at start: 1, at end: 0" "files=0"

echo 'int z;' >> "$SR/src/main.cpp"
out=$(stamp write "$st" pass=3 fail=0 skip=0; echo "files=$(find "$SD" -name "$(git -C "$SR" rev-parse HEAD >/dev/null; stamp key)" | wc -l)"); rc=$?
sg checkout -- src/main.cpp
check "HS-71l" "clean at the start, dirty at the END only: no stamp (GH #295)" 0 $rc "$out" \
    "no regression stamp: the tree had uncommitted non-doc changes (at start: 0, at end: 1" "files=0"

st=$(stamp state)
out=$(stamp write "$st" pass=3 fail=0 skip=1; stamp write "$st" pass=3 fail=1 skip=0; stamp write "$st" pass=3)
out+=$'\n'"files=$(find "$SD" -name "$(stamp key)" | wc -l)"
check "HS-71m" "a SKIP, a FAIL, or no counts at all: never stamped (GH #295)" 0 0 "$out" \
    "this one: fail=0 skip=1" "this one: fail=1 skip=0" "this one: fail=missing skip=missing" "files=0"

# --- a loaded-host FAIL, pending, then confirmed solo (review round 1) ---
st=$(stamp state)
out=$(stamp pending "$st" "fails=b-func a-func" pass=3 fail=2 skip=0; stamp check; stamp pending-rows); rc=$?
check "HS-71n" "loaded-host FAILs are recorded as PENDING: not a stamp, and the check says what to re-run (GH #295)" 0 $rc "$out" \
    "NO STAMP YET: 2 row(s) failed on a loaded host" "NO STAMP for this tree" "PENDING solo re-runs of: b-func a-func" "b-func a-func"
out=$(stamp confirm "$st" "rows=a-func" fail=0 skip=0; stamp confirm "$st" "rows=a-func b-func" fail=1 skip=0; stamp check); rc=$?
check "HS-71o" "a solo re-run of the WRONG rows, or one that fails again, confirms nothing (GH #295)" 1 $rc "$out" \
    "the pending rows are 'b-func a-func'" "the pending FAIL stands" "NO STAMP for this tree"
out=$(stamp confirm "$st" "rows=a-func b-func" pass=8 fail=0 skip=0; stamp check; echo "pending-left=$(find "$SD" -name '*.pending' | wc -l)"); rc=$?
check "HS-71p" "every pending row passing solo stamps the run, naming them; the pending record is consumed (GH #295)" 0 $rc "$out" \
    "passed solo" "STAMP OK" "pass=5" "fail=0" "full_run_failed_on_loaded_host=b-func a-func" "confirmed_solo=a-func b-func" "pending-left=0"

# ---------------- display allocation must be race-free (review round 1) ----------------
# `xvfb-run -a` scans /tmp/.X<n>-lock for a free number, which is not atomic:
# with rows in parallel, two of them picked :101, one lost its X server and the
# row SKIPPED (no screenshot) — and the run stayed green. `-d` lets Xvfb choose
# the display itself (-displayfd): 64/64 concurrent starts clean under 16 busy
# loops, against 1/64 failing with -a. Banned in every tracked test script, and
# so is a fixed -n/--server-num, which two parallel rows would share.
XVFB_RACY_RE='xvfb-run([[:space:]]+(-[a-zA-Z]|--[a-z-]+(=("[^"]*"|'"'"'[^'"'"']*'"'"'|[^[:space:]]+))?))*[[:space:]]+(-a|--auto-servernum|-n|--server-num)([[:space:]=]|$)'
ctl=""
for t in 'xvfb-run -a cmd' 'xvfb-run --server-args="-screen 0 1x1x24" -a cmd' 'xvfb-run -n 99 cmd' 'xvfb-run --auto-servernum cmd'; do
    grep -qE "$XVFB_RACY_RE" <<<"$t" && ctl+=1 || ctl+=0
done
for t in 'xvfb-run -d cmd' 'xvfb-run -d --server-args="-screen 0 1x1x24" bash -c '"'"'head -n 5'"'"''; do
    grep -qE "$XVFB_RACY_RE" <<<"$t" && ctl+=1 || ctl+=0
done
# (this file is excluded: the control strings above are deliberate instances)
racy=$(cd "$PROJECT_DIR" && git ls-files 'test/*.sh' 'test/*.inc' 'tools/*.sh' | grep -vx 'test/harness-selftest.sh' \
       | xargs grep -nE "$XVFB_RACY_RE" 2>/dev/null || true)
check "HS-72" "no test script starts Xvfb on a non-atomically chosen display (xvfb-run -a/-n); the matcher's control (GH #295)" 0 0 \
    "control=$ctl racy=[${racy}]" "control=111100 racy=[]"

# ---------------- an xdotool-driven Xvfb must not reset (GH #318) ----------------
# Xvfb without -noreset REGENERATES whenever its last client disconnects, and a
# row that polls `xdotool search` while the app is still starting is exactly
# such a client: a poll that finds nothing closes the only connection, and an
# app connecting during the regeneration (it re-runs xkbcomp) is dropped
# (sdl-keypress-func SKIPped: `SDL_Init: x11 not available`). Measured under 12
# busy loops: 18 of 1000 fresh connections failed on a default server, 0 of
# 1000 with -noreset (Xserver(1): "prevents a server reset when the last client
# connection is closed"). Every non-comment `xvfb-run -...` line of a test
# script that mentions xdotool must therefore carry -noreset.
# MAY MISS: an `xvfb-run` with no option at all (the regex needs a dash after
# the command name; house style is always -d, and HS-72 does not ban it either).
xvfb_lines() {   # stdin: lines; prints the non-comment `xvfb-run -...` ones
    grep -E 'xvfb-run[[:space:]]+-' | grep -vE '^[[:space:]]*#' || true
}
xvfb_noreset_offender() { xvfb_lines | grep -vF -e '-noreset' || true; }
ctl=""
for t in 'xvfb-run -d --server-args="-screen 0 1x1x24" bash -c '"'" \
         'xvfb-run -d --server-args="-screen 0 1x1x24 -noreset" bash -c '"'" \
         'command -v xvfb-run &>/dev/null' '# xvfb-run only sets DISPLAY' \
         '    # xvfb-run -d --server-args="-screen 0 1x1x24" bash -c'; do
    [[ -n "$(xvfb_noreset_offender <<<"$t")" ]] && ctl+=1 || ctl+=0
done
# (this file is excluded: the control strings above are deliberate instances)
# scanned = the xdotool-mentioning files that hold a live `xvfb-run -...` line.
# It is part of the asserted output because every scanned file is compliant, so
# a lint whose file set went empty (a mistyped token, a dropped pathspec, a
# failed git ls-files) would otherwise report offenders=[] and PASS. Pinned like
# EXPECTED_TOTAL: adding an xdotool-driven xvfb-run script updates it deliberately.
noreset_files=$(cd "$PROJECT_DIR" && git ls-files 'test/*.sh' 'test/*.inc' 'tools/*.sh' | grep -vx 'test/harness-selftest.sh' \
                | xargs grep -l xdotool 2>/dev/null || true)
# noreset_scan <root> <newline-separated files relative to root>
# sets scan_n (files holding a live xvfb-run line) and scan_off (one offender
# per line, "file: line"). A function so the same code runs on the tree AND on
# a fixture: on the tree every file is compliant, so only the fixture proves an
# offender found in a real file reaches the output.
noreset_scan() {
    local root=$1 files=$2 f line
    scan_n=0; scan_off=""
    while read -r f; do
        [[ -n "$f" ]] || continue
        [[ -n "$(xvfb_lines <"$root/$f")" ]] || continue
        scan_n=$((scan_n + 1))
        while IFS= read -r line; do
            [[ -n "$line" ]] && scan_off+="${scan_off:+$'\n'}$f: $line"
        done < <(xvfb_noreset_offender <"$root/$f")
    done <<<"$files"
}
noreset_scan "$PROJECT_DIR" "$noreset_files"
scanned=$scan_n; noreset_off=$scan_off
# The same scan on a two-file fixture: one compliant file, one offender.
NR_FIX="$T/noreset-fixture"; mkdir -p "$NR_FIX"
printf 'xdotool key a\nxvfb-run -d --server-args="-screen 0 1x1x24 -noreset" bash -c x\n' >"$NR_FIX/good.sh"
printf 'xdotool key a\nxvfb-run -d --server-args="-screen 0 1x1x24" bash -c y\n' >"$NR_FIX/bad.sh"
noreset_scan "$NR_FIX" $'good.sh\nbad.sh'
check "HS-89" "every xvfb-run in an xdotool-driving test script passes -noreset; the matcher's controls, the scanned-file count and a fixture offender (GH #318)" 0 0 \
    "control=$ctl scanned=$scanned offenders=[${noreset_off}] fixture scanned=$scan_n offenders=[${scan_off}]" \
    "control=10000 scanned=13 offenders=[] fixture scanned=2 offenders=[bad.sh: xvfb-run -d --server-args=\"-screen 0 1x1x24\" bash -c y]"

# ---------------- a nested harness never waits on its ancestor's lock (GH #295) ----------------
# `make regression-confirm` could not pass harness-selftest-func: the confirm
# run holds the host lock, JNEXT_REGRESSION_STAMP=confirm leaked into the
# self-test's own `regression.sh --preflight-only` children, each of them
# therefore took the slot and waited for the lock its ancestor held, until its
# bound (HS-21..31 exit 124 at load 0.5). This row is that shape, end to end,
# in a throwaway repository holding the REAL driver, library, scheduler, row
# runner and stamp script: a pending record for one row; a confirm run of it,
# under its own lock file; and the row itself invokes the harness again,
# exactly as harness-selftest-func does. The confirm must complete and stamp.
CR="$T/confirmrepo"; CRT="$CR/test/00regression"
mkdir -p "$CRT/scripts" "$CRT/img" "$T/cfix" "$T/cstamps"
cp "$PROJECT_DIR/test/00regression/regression.sh" "$PROJECT_DIR/test/00regression/test-functions.inc" \
   "$PROJECT_DIR/test/00regression/parallel-rows.inc" "$PROJECT_DIR/test/00regression/row-runner.sh" "$CRT/"
cp "$PROJECT_DIR/test/regression-stamp.sh" "$CR/test/"
printf '# expect: 0\n' > "$CRT/regression_tests.conf"
printf '# expect: 1\nnested-func\n' > "$CRT/functional_tests.conf"
: > "$CRT/scripts/00-preflight-lint.sh"; : > "$CRT/scripts/01-sdcard-provision.sh"
printf 'ORDERED_TESTS=()\n' > "$CRT/scripts/screenshots.sh"
# Two nested runs: the self-test's own shape (a plain --preflight-only, which
# only took the slot because STAMP=confirm leaked into it), and one that asks
# for the slot outright (LOCK=force, as a nested full run would) — that one
# must recognise its ancestor's lock instead of waiting for it.
cat > "$CRT/scripts/nested-func.sh" <<'NESTED'
if want nested-func; then
    begin_func nested-func
    nested_a=$(timeout --kill-after=5s 60s bash "$SCRIPT_DIR/regression.sh" --preflight-only 2>&1); nested_ra=$?
    nested_b=$(JNEXT_REGRESSION_LOCK=force timeout --kill-after=5s 60s bash "$SCRIPT_DIR/regression.sh" --preflight-only 2>&1); nested_rb=$?
    if [[ $nested_ra -eq 0 && $nested_rb -eq 0 ]]; then
        pass_row " (the nested harness ran: plain $(grep -c 'preflight OK' <<<"$nested_a"), forced $(grep -c 'preflight OK' <<<"$nested_b"); $(grep -o 'nested inside a run that holds' <<<"$nested_b"))"
    else
        fail_row " (a nested harness did not complete: rc $nested_ra/$nested_rb: $(tail -n 2 <<<"$nested_a$nested_b" | tr '\n' ' '))"
    fi
fi
NESTED
# the binaries a no-filter preflight insists on, as stand-ins (ignored by git)
mkdir -p "$CR/build/test" "$CR/build/sdl-release"
printf '#!/bin/sh\nexit 0\n' > "$CR/build/test/rewind_test"; cp "$CR/build/test/rewind_test" "$CR/build/sdl-release/jnext"
chmod +x "$CR/build/test/rewind_test" "$CR/build/sdl-release/jnext"
printf 'build/\n' > "$CR/.gitignore"
sg_cr() { git -C "$CR" -c user.name=t -c user.email=t@t "$@" >/dev/null 2>&1; }
sg_cr init -q; sg_cr add -A; sg_cr commit -qm fixture
cst=$(JNEXT_REGRESSION_STAMP_DIR="$T/cstamps" bash "$CR/test/regression-stamp.sh" state)
JNEXT_REGRESSION_STAMP_DIR="$T/cstamps" bash "$CR/test/regression-stamp.sh" pending "$cst" \
    "fails=nested-func" pass=0 fail=1 skip=0 rows=1 >/dev/null 2>&1
t0=$SECONDS
out=$(cd "$CR" && HOME="$T/cfix" JNEXT=/bin/true JNEXT_REGRESSION_STAMP_DIR="$T/cstamps" \
      JNEXT_REGRESSION_LOCK_FILE="$T/confirm.lock" JNEXT_REGRESSION_LOCK_WAIT=6 \
      JNEXT_REGRESSION_LOADAVG_FILE="$T/loadavg-idle" JNEXT_REGRESSION_NPROC=12 JNEXT_REGRESSION_HEARTBEAT=0 \
      JNEXT_REGRESSION_STAMP=confirm JNEXT_TEST_JOBS=1 \
      timeout --kill-after=5s 120s bash "$CRT/regression.sh" nested-func 2>&1); rc=$?
out+=$'\n'"$(JNEXT_REGRESSION_STAMP_DIR="$T/cstamps" bash "$CR/test/regression-stamp.sh" check 2>&1)"
out+=$'\n'"fast=$(( SECONDS - t0 < 60 ? 1 : 0 ))"
check "HS-73" "a confirm run whose row runs the harness again completes and stamps — no wait on its own ancestor's lock (GH #295)" 0 $rc "$out" \
    "[nested-func]" "the nested harness ran: plain 1, forced 1; nested inside a run that holds" \
    "passed solo" "STAMP OK" "confirmed_solo=nested-func" "fast=1"

# ...and the marker is EVIDENCE, never a password (review of HS-73's fix). An
# entry counts only for a live ancestor, with its /proc start time, that holds
# the lock right now. A hand-exported marker, an entry naming a live ancestor
# that does NOT hold the lock, a stale entry of a run that has exited, and a
# live holder that is NOT an ancestor must each leave this run a normal second
# full run: it waits for the lock, bounded, and is a harness fault at the bound.
proc_start() { local st; st=$(cat "/proc/$1/stat" 2>/dev/null) || return 0; st=${st##*) }; set -- $st; echo "${20:-}"; }
flock "$lockf" sleep 40 & holder=$!
sleep 1
gone=$(bash -c 'echo $$'); gone_start=unknown   # a pid that has exited
out=""
for marker in "$lockf" "$lockf|$$|$(proc_start $$)" "$lockf|$gone|$gone_start"; do
    o=$(slot_run JNEXT_REGRESSION_LOCK=force JNEXT_REGRESSION_LOCK_WAIT=5 JNEXT_REGRESSION_ANCESTOR_LOCKS="$marker"); r=$?
    out+="rc=$r nested=$(count_of "$o" "nested inside") waited=$(count_of "$o" "holds the host lock") "
done
check "HS-74a" "a hand-exported, non-holding or stale ancestor-lock marker does NOT bypass the host lock (GH #295)" 0 0 "$out" \
    "rc=2 nested=0 waited=1 rc=2 nested=0 waited=1 rc=2 nested=0 waited=1"
o=$(slot_run JNEXT_REGRESSION_LOCK=force JNEXT_REGRESSION_LOCK_WAIT=5 \
             JNEXT_REGRESSION_ANCESTOR_LOCKS="$lockf|$holder|$(proc_start "$holder")"); r=$?
kill "$holder" 2>/dev/null; wait "$holder" 2>/dev/null
out="rc=$r nested=$(count_of "$o" "nested inside") waited=$(count_of "$o" "holds the host lock")"
check "HS-74b" "a marker naming the LIVE lock holder that is not an ancestor does not bypass it either (GH #295)" 0 0 "$out" \
    "rc=2 nested=0 waited=1"

# A SYMLINKED lock path: flock(1) locks the link's TARGET, so the holder check
# must compare the resolved file — comparing the link's own inode judged a
# genuine nested child "not held" and it waited on its ancestor (review). The
# same confirm path as HS-73, its lock file now a symlink.
ln -sfn "$T/confirm-real.lock" "$T/confirm-sym.lock"; : > "$T/confirm-real.lock"
JNEXT_REGRESSION_STAMP_DIR="$T/cstamps" bash "$CR/test/regression-stamp.sh" pending "$cst" \
    "fails=nested-func" pass=0 fail=1 skip=0 rows=1 >/dev/null 2>&1
t0=$SECONDS
out=$(cd "$CR" && HOME="$T/cfix" JNEXT=/bin/true JNEXT_REGRESSION_STAMP_DIR="$T/cstamps" \
      JNEXT_REGRESSION_LOCK_FILE="$T/confirm-sym.lock" JNEXT_REGRESSION_LOCK_WAIT=6 \
      JNEXT_REGRESSION_LOADAVG_FILE="$T/loadavg-idle" JNEXT_REGRESSION_NPROC=12 JNEXT_REGRESSION_HEARTBEAT=0 \
      JNEXT_REGRESSION_STAMP=confirm JNEXT_TEST_JOBS=1 \
      timeout --kill-after=5s 120s bash "$CRT/regression.sh" nested-func 2>&1); rc=$?
out+=$'\n'"fast=$(( SECONDS - t0 < 60 ? 1 : 0 ))"
check "HS-74c" "with a SYMLINKED lock file a genuine nested child still recognises its ancestor's lock (GH #295)" 0 $rc "$out" \
    "the nested harness ran: plain 1, forced 1; nested inside a run that holds)" "passed solo" "fast=1"

# ---------------- a SKIPPED row fails the regression driver (owner, 2026-10-06) ----------------
# A SKIP is a row that was not tested; the driver used to exit 0 on it (only the
# STAMP refused it), so `make regression` read green while a row had not run.
# Here: a throwaway repository holding the REAL driver, library, scheduler, row
# runner and stamp script, two rows (one passes, one calls skip_row), run as a
# full run (HS-77a), as a named-row run (HS-77b), the control with only the
# passing row (HS-77c), and a standalone row script (HS-77d).
SR="$T/skiprepo"; SRT="$SR/test/00regression"
mkdir -p "$SRT/scripts" "$SRT/img" "$T/sfix" "$T/sstamps"
cp "$PROJECT_DIR/test/00regression/regression.sh" "$PROJECT_DIR/test/00regression/test-functions.inc" \
   "$PROJECT_DIR/test/00regression/parallel-rows.inc" "$PROJECT_DIR/test/00regression/row-runner.sh" "$SRT/"
cp "$PROJECT_DIR/test/regression-stamp.sh" "$SR/test/"
printf '# expect: 0\n' > "$SRT/regression_tests.conf"
# the nine group rows a full run counts (8 lints + sdcard-provision), as stand-ins
cat > "$SRT/scripts/00-preflight-lint.sh" <<'GROUP'
for lint_n in 1 2 3 4 5 6 7 8; do CURRENT_ROW="lint-$lint_n"; pass_row; done
GROUP
printf 'CURRENT_ROW=sdcard-provision; pass_row\n' > "$SRT/scripts/01-sdcard-provision.sh"
printf 'ORDERED_TESTS=()\n' > "$SRT/scripts/screenshots.sh"
printf 'if want ok-func; then begin_func ok-func; pass_row; fi\n' > "$SRT/scripts/ok-func.sh"
printf 'if want skip-func; then begin_func skip-func; skip_row " (stub: tool missing)"; fi\n' > "$SRT/scripts/skip-func.sh"
mkdir -p "$SR/build/test" "$SR/build/sdl-release"
printf '#!/bin/sh\nexit 0\n' > "$SR/build/test/rewind_test"; cp "$SR/build/test/rewind_test" "$SR/build/sdl-release/jnext"
chmod +x "$SR/build/test/rewind_test" "$SR/build/sdl-release/jnext"
printf 'build/\n' > "$SR/.gitignore"
sg_sr() { git -C "$SR" -c user.name=t -c user.email=t@t "$@" >/dev/null 2>&1; }
skip_run() {   # skip_run <functional manifest rows, space separated> <regression.sh args...>
    local rows=$1; shift
    { echo "# expect: $(wc -w <<<"$rows")"; tr ' ' '\n' <<<"$rows"; } > "$SRT/functional_tests.conf"
    sg_sr init -q; sg_sr add -A; sg_sr commit -qm fixture --allow-empty
    ( cd "$SR" && HOME="$T/sfix" JNEXT=/bin/true JNEXT_REGRESSION_STAMP_DIR="$T/sstamps" \
      JNEXT_REGRESSION_LOCK_FILE="$T/skip.lock" JNEXT_REGRESSION_LOCK_WAIT=6 \
      JNEXT_REGRESSION_LOADAVG_FILE="$T/loadavg-idle" JNEXT_REGRESSION_NPROC=12 JNEXT_REGRESSION_HEARTBEAT=0 \
      JNEXT_REGRESSION_STAMP=1 JNEXT_TEST_JOBS=1 \
      timeout --kill-after=5s 120s bash "$SRT/regression.sh" "$@" 2>&1 )
}
out=$(skip_run "ok-func skip-func"); rc=$?
out+=$'\n'"$(JNEXT_REGRESSION_STAMP_DIR="$T/sstamps" bash "$SR/test/regression-stamp.sh" check 2>&1)"
check "HS-77a" "a full regression run with a SKIPPED row exits 1, names the row, says a SKIP is not a pass, and writes no stamp" 1 $rc "$out" \
    "SKIPPED, i.e. not tested: skip-func" "a SKIP is not a pass" "no regression stamp" "NO STAMP"
out=$(skip_run "ok-func skip-func" skip-func); rc=$?
check "HS-77b" "a named-row regression run whose row SKIPS exits 1 and names it" 1 $rc "$out" \
    "SKIPPED, i.e. not tested: skip-func" "a SKIP is not a pass"
rm -f "$SRT/scripts/skip-func.sh"   # a declared-less script is a harness fault, not the control
out=$(skip_run "ok-func"); rc=$?
out+=$'\n'"$(JNEXT_REGRESSION_STAMP_DIR="$T/sstamps" bash "$SR/test/regression-stamp.sh" check 2>&1)"
check "HS-77c" "the control: the same fixture with no SKIPPED row exits 0 and stamps" 0 $rc "$out" \
    "regression stamp written" "STAMP OK"
out=$(cd "$SR" && JNEXT=/bin/true timeout --kill-after=3s 30s bash -c \
      "set -euo pipefail; source '$SRT/test-functions.inc'; CURRENT_ROW=lone-row; skip_row ' (stub)'; standalone_summary" 2>&1); rc=$?
check "HS-77d" "a standalone row script that SKIPS exits 1 from standalone_summary" 1 $rc "$out" "a SKIP is not a pass"
out=$(skip_run "ok-func" ok-fnuc); rc=$?
out+=$'\n'"passes=$(count_of "$out" PASS)"
check "HS-157g" "a real (non-preflight) run with an unknown name is refused before any lint or provision row runs (GH #443)" 2 $rc "$out" \
    "declared in neither" "ok-fnuc" "passes=0"

# ---------------- a missing TOOL or renderer-version gap FAILS, never skips (owner, 2026-10-06) ----------------
# Every check below runs a REAL script of the project with a tool hidden from
# PATH (a directory of symlinks to everything on PATH except the named tools),
# or with a fake committed-renderer fingerprint, and expects a non-zero exit.
# Reverting any one of those branches to "SKIP, exit 0" turns exactly its row red.
shim_without() {   # shim_without <tool...> — echo a PATH that lacks them
    local d dir f b skip x
    d=$(mktemp -d "$T/shim.XXXXXX")
    local IFS=:
    for dir in $PATH; do
        [[ -d "$dir" ]] || continue
        for f in "$dir"/*; do
            [[ -x "$f" && ! -d "$f" ]] || continue
            b=${f##*/}; skip=0
            for x in "$@"; do [[ "$b" == "$x" ]] && skip=1; done
            [[ $skip -eq 1 || -e "$d/$b" ]] || ln -s "$f" "$d/$b"
        done
    done
    echo "$d"
}
mk_fake_fp() { printf 'a fingerprint no real renderer prints\n' > "$T/fakefp.txt"; echo "$T/fakefp.txt"; }
run_in_repo() {   # run_in_repo <PATH> <cmd...>
    local p=$1; shift
    ( cd "$PROJECT_DIR" && PATH="$p" timeout --kill-after=5s 300s "$@" 2>&1 )
}
# the ffmpeg row, standalone, with a stand-in jnext that always prints the warning
NOFF=$(shim_without ffmpeg ffprobe)
printf '#!/bin/sh\necho "ffmpeg not found in PATH"\n' > "$T/fakejnext.sh"; chmod +x "$T/fakejnext.sh"
out=$(cd "$PROJECT_DIR" && PATH="$NOFF" JNEXT="$T/fakejnext.sh" timeout --kill-after=5s 120s \
      bash test/00regression/scripts/ffmpeg-missing-warn-func.sh 2>&1); rc=$?
check "HS-78" "ffmpeg-missing-warn-func with no ffmpeg on the host SKIPS (exit 1), it does not PASS with its control half unrun" 1 $rc "$out" \
    "SKIP" "control not run" "a SKIP is not a pass"
# the real sync-version-test with rpmspec hidden: its rpm rows SKIP and the suite must exit non-zero
out=$(run_in_repo "$(shim_without rpmspec)" bash test/packaging/sync-version-test.sh); rc=$?
check "HS-79" "sync-version-test.sh with rpmspec hidden exits non-zero and says a SKIP is not a pass" 1 $rc "$out" \
    "SKIP" "rpmspec not installed" "a SKIP is not a pass"
out=$(run_in_repo "$(shim_without pandoc)" make docs-man-check); rc=$?
check "HS-80a" "docs-man-check without pandoc FAILS" 2 $rc "$out" "pandoc not installed"
out=$(run_in_repo "$PATH" make docs-man-check MAN_RENDERER="$(mk_fake_fp)"); rc=$?
check "HS-80b" "docs-man-check with a different pandoc than the committed renders FAILS" 2 $rc "$out" "different pandoc"
out=$(run_in_repo "$(shim_without mkdocs)" make docs-userguide-check); rc=$?
check "HS-80c" "docs-userguide-check without mkdocs FAILS" 2 $rc "$out" "mkdocs not installed"
out=$(run_in_repo "$PATH" make docs-userguide-check GUIDE_RENDERER="$(mk_fake_fp)"); rc=$?
check "HS-80d" "docs-userguide-check with a different mkdocs than the committed render FAILS" 2 $rc "$out" "different mkdocs/material"
out=$(run_in_repo "$(shim_without dot)" make docs-devguide-check); rc=$?
check "HS-80e" "docs-devguide-check without graphviz FAILS" 2 $rc "$out" "not installed"
out=$(run_in_repo "$PATH" make docs-devguide-check DEVGUIDE_RENDERER="$(mk_fake_fp)"); rc=$?
check "HS-80f" "docs-devguide-check with a different renderer than the committed render FAILS" 2 $rc "$out" "different mkdocs/material/graphviz"
out=$(run_in_repo "$(shim_without python3)" bash test/snapshot/verify-schema.sh); rc=$?
check "HS-80g" "verify-schema.sh without python3/jsonschema FAILS" 1 $rc "$out" "FAIL" "jsonschema is not available"
out=$(run_in_repo "$(shim_without unzip)" bash test/snapshot/verify-external-zip.sh); rc=$?
check "HS-80h" "verify-external-zip.sh without unzip FAILS" 1 $rc "$out" "FAIL" "unzip is not installed"

# A set-but-unusable Z88DK_GDB is an error, never a quiet fall-through to another client
out=$(Z88DK_GDB="$T/no-such-client" bash "$PROJECT_DIR/test/provision-z88dk-gdb.sh" --print-path 2>&1); rc=$?
check "HS-81a" "provision-z88dk-gdb.sh --print-path with Z88DK_GDB set to a non-executable exits 2, naming it" 2 $rc "$out" "Z88DK_GDB=" "not an executable file"
out=$(Z88DK_GDB="$T/no-such-client" bash "$PROJECT_DIR/test/provision-z88dk-gdb.sh" 2>&1); rc=$?
check "HS-81b" "...and so does the provisioning run itself (it does not go and build another one)" 2 $rc "$out" "not an executable file"

# provision-sjasmplus.sh (GH #630): the same two refusals. The wrong-pin run hides every assembler
# the host has (no PATH entry, a scratch HOME) so it reaches the download, and the fake archive is
# a file:// URL: the pin check must refuse it before anything is unpacked or installed.
out=$(SJASMPLUS="$T/no-such-asm" bash "$PROJECT_DIR/test/provision-sjasmplus.sh" --print-path 2>&1); rc=$?
check "HS-81c" "provision-sjasmplus.sh with SJASMPLUS set to a non-executable exits 2, naming it" 2 $rc "$out" "SJASMPLUS=" "not an executable file"
SJBAD=0000000000000000000000000000000000000000000000000000000000000000; SJ="$T/prov-sj"; mkdir -p "$SJ/home"; printf 'fake sjasmplus source\n' > "$SJ/src.tar.xz"
out=$(env -u SJASMPLUS PATH="$(shim_without sjasmplus)" HOME="$SJ/home" XDG_CACHE_HOME="$SJ/cache" \
      JNEXT_SJASMPLUS_URL="file://$SJ/src.tar.xz" JNEXT_SJASMPLUS_SHA256=$SJBAD \
      bash "$PROJECT_DIR/test/provision-sjasmplus.sh" 2>&1); rc=$?
left=$(find "$SJ/cache" -mindepth 3 2>/dev/null | head -3)
check "HS-81d" "provision-sjasmplus.sh with a wrong JNEXT_SJASMPLUS_SHA256 refuses (exit 1), names the mismatch and installs nothing, scratch removed (GH #630)" 1 $([[ $rc -eq 1 && -z "$left" ]] && echo 1 || echo 99) \
    "$out"$'\n'"left:[$left]" "SHA-256 MISMATCH" "expected $SJBAD" "left:[]"

# ---------------- the foreign-reader provisioners (GH #389) ----------------
# skoolkit and Ghidra are provisioned like z88dk-gdb: a pinned sha256, verified BEFORE
# anything is unpacked. The fake archives below are COMPLETE installs (a sna2skool.py that
# reports its version; a Ghidra tree with analyzeHeadless and the Jython script), so a
# provisioner that unpacked first and checked later would install them. With the wrong
# pin each must refuse, name the mismatch, and leave the cache empty.
PV="$T/prov-fake"; mkdir -p "$PV/skoolkit-10.1" "$PV/ghidra_12.2_PUBLIC/support" "$PV/ghidra_12.2_PUBLIC/Extensions/Ghidra"
printf 'import sys\nprint("SkoolKit 10.1")\n' > "$PV/skoolkit-10.1/sna2skool.py"
tar -czf "$PV/skoolkit.tgz" -C "$PV" skoolkit-10.1
printf '#!/bin/sh\n' > "$PV/ghidra_12.2_PUBLIC/support/analyzeHeadless"; chmod +x "$PV/ghidra_12.2_PUBLIC/support/analyzeHeadless"
python3 - "$PV" <<'PYEOF'
import sys, zipfile
d = sys.argv[1]
with zipfile.ZipFile(d + "/ghidra_12.2_PUBLIC/Extensions/Ghidra/fake_Jython.zip", "w") as z:
    z.writestr("Jython/ghidra_scripts/ImportSymbolsScript.py", "# fake\n")
with zipfile.ZipFile(d + "/ghidra.zip", "w") as z:
    z.write(d + "/ghidra_12.2_PUBLIC/support/analyzeHeadless", "ghidra_12.2_PUBLIC/support/analyzeHeadless")
    z.write(d + "/ghidra_12.2_PUBLIC/Extensions/Ghidra/fake_Jython.zip", "ghidra_12.2_PUBLIC/Extensions/Ghidra/fake_Jython.zip")
PYEOF
BADSHA=0000000000000000000000000000000000000000000000000000000000000000
XC1="$T/prov-cache-sk"; XC2="$T/prov-cache-gh"
out=$(XDG_CACHE_HOME="$XC1" JNEXT_SKOOLKIT_URL="file://$PV/skoolkit.tgz" JNEXT_SKOOLKIT_SHA256=$BADSHA \
      bash "$PROJECT_DIR/test/provision-skoolkit.sh" 2>&1); rc=$?
left=$(find "$XC1" -mindepth 3 2>/dev/null | head -3)
check "HS-100" "provision-skoolkit.sh with a wrong JNEXT_SKOOLKIT_SHA256 refuses (exit 1), names the mismatch and installs nothing, scratch removed (GH #389)" 1 $([[ $rc -eq 1 && -z "$left" ]] && echo 1 || echo 99) \
    "$out"$'\n'"left:[$left]" "SHA-256 MISMATCH" "expected $BADSHA" "left:[]"
out=$(XDG_CACHE_HOME="$XC2" JNEXT_GHIDRA_URL="file://$PV/ghidra.zip" JNEXT_GHIDRA_SHA256=$BADSHA \
      bash "$PROJECT_DIR/test/provision-ghidra.sh" 2>&1); rc=$?
left=$(find "$XC2" -mindepth 3 2>/dev/null | head -3)
check "HS-101" "provision-ghidra.sh with a wrong JNEXT_GHIDRA_SHA256 refuses (exit 1), names the mismatch and installs nothing, scratch removed (GH #389)" 1 $([[ $rc -eq 1 && -z "$left" ]] && echo 1 || echo 99) \
    "$out"$'\n'"left:[$left]" "SHA-256 MISMATCH" "expected $BADSHA" "left:[]"

# provision-emsdk.sh (GH #459) pins THREE archives and verifies each before it unpacks any: a wrong
# sha256 on the emsdk archive, on the release or on node is refused (exit 1), names the mismatch and
# leaves nothing in the cache. Fake file:// archives; for b and c the earlier pins are the fakes' real
# sha256, so the check failing is the one under test.
EM="$T/prov-emsdk"; mkdir -p "$EM"
printf 'fake emsdk\n' > "$EM/emsdk.tar.gz"; printf 'fake release\n' > "$EM/release.tar.xz"; printf 'fake node\n' > "$EM/node.tar.xz"
EM_OK=$(sha256sum "$EM/emsdk.tar.gz" | cut -d' ' -f1)
EM_REL_OK=$(sha256sum "$EM/release.tar.xz" | cut -d' ' -f1)
EM_NODE_OK=$(sha256sum "$EM/node.tar.xz" | cut -d' ' -f1)
for which in a b c; do
    case $which in
        a) em=$BADSHA; rel=$EM_REL_OK; nod=$EM_NODE_OK; what="the emsdk archive" ;;
        b) em=$EM_OK;  rel=$BADSHA;    nod=$EM_NODE_OK; what="the release tarball" ;;
        c) em=$EM_OK;  rel=$EM_REL_OK; nod=$BADSHA;     what="the node tarball" ;;
    esac
    XCE="$T/prov-cache-em-$which"
    out=$(XDG_CACHE_HOME="$XCE" JNEXT_EMSDK_URL="file://$EM/emsdk.tar.gz" JNEXT_EMSDK_SHA256=$em \
          JNEXT_EMSDK_RELEASE_URL="file://$EM/release.tar.xz" JNEXT_EMSDK_RELEASE_SHA256=$rel \
          JNEXT_EMSDK_NODE_URL="file://$EM/node.tar.xz" JNEXT_EMSDK_NODE_SHA256=$nod \
          bash "$PROJECT_DIR/test/provision-emsdk.sh" 2>&1); rc=$?
    left=$(find "$XCE" -mindepth 3 ! -name "*.lock" 2>/dev/null | head -3)
    badpin=$em; [[ $which == b ]] && badpin=$rel; [[ $which == c ]] && badpin=$nod
    case $which in
        a) hs_id=HS-158a ;; b) hs_id=HS-158b ;; c) hs_id=HS-158c ;;
    esac
    check "$hs_id" "provision-emsdk.sh with a wrong sha256 for $what refuses (exit 1), names the mismatch and installs nothing, scratch removed (GH #459)" 1 $([[ $rc -eq 1 && -z "$left" ]] && echo 1 || echo 99) \
        "$out"$'\n'"left:[$left]" "SHA-256 MISMATCH" "expected $badpin" "left:[]"
done

# provision-emsdk.sh (GH #459 review): the install is built in place, so a run that waited for the lock
# re-resolves and uses the tree the other run stamped instead of installing over it. Here the test holds
# the lock, starts the provisioner with unreachable URLs, then plants a stamped fake tree and releases the
# lock: the provisioner must print "using" and exit 0 without a download (a copy that skips the re-resolve
# goes on to the unreachable download and exits 1).
XL="$T/prov-cache-em-lock"; mkdir -p "$XL/jnext/tools"
EMT="$XL/jnext/tools/emsdk-6.0.13"
exec 8>"$XL/jnext/tools/emsdk-6.0.13.lock"; flock 8
( XDG_CACHE_HOME="$XL" JNEXT_EMSDK_URL="file://$T/none.tgz" JNEXT_EMSDK_SHA256=aa \
  JNEXT_EMSDK_RELEASE_URL="file://$T/none.xz" JNEXT_EMSDK_RELEASE_SHA256=bb \
  JNEXT_EMSDK_NODE_URL="file://$T/none2.xz" JNEXT_EMSDK_NODE_SHA256=cc \
  bash "$PROJECT_DIR/test/provision-emsdk.sh" > "$T/prov-lock.out" 2>&1; echo $? > "$T/prov-lock.rc" ) &
LOCKPID=$!
sleep 1
mkdir -p "$EMT/upstream/emscripten"; printf '#!/bin/sh\n' > "$EMT/upstream/emscripten/emcc"; chmod +x "$EMT/upstream/emscripten/emcc"
printf 'emsdk 6.0.13 aa bb cc\n' > "$EMT/.jnext-provisioned"
flock -u 8; exec 8>&-
wait $LOCKPID
out=$(cat "$T/prov-lock.out"); rc=$(cat "$T/prov-lock.rc")
check "HS-159" "provision-emsdk.sh re-resolves once it holds the lock: a tree stamped meanwhile is used (exit 0), nothing is downloaded or removed (GH #459)" 0 $rc "$out" "emsdk: using $EMT"
[[ -x "$EMT/upstream/emscripten/emcc" ]] || { echo "HS-159: the stamped tree was removed"; fail=$((fail + 1)); }

# provision-playwright.sh (GH #463) pins TWO archives and verifies each before it unpacks either: a wrong
# sha256 on playwright-core or on the headless shell is refused (exit 2), names the mismatch and leaves
# nothing in the cache. Fake file:// archives; for b the first pin is the fake's real sha256.
PW="$T/prov-pw"; mkdir -p "$PW"
printf 'fake playwright\n' > "$PW/pw.tgz"; printf 'fake browser\n' > "$PW/browser.zip"
PW_OK=$(sha256sum "$PW/pw.tgz" | cut -d' ' -f1)
PW_BR_OK=$(sha256sum "$PW/browser.zip" | cut -d' ' -f1)
for which in a b; do
    case $which in
        a) pw=$BADSHA; br=$PW_BR_OK; what="playwright-core"; badpin=$BADSHA ;;
        b) pw=$PW_OK;  br=$BADSHA;   what="the Chromium headless shell"; badpin=$BADSHA ;;
    esac
    XCP="$T/prov-cache-pw-$which"
    out=$(XDG_CACHE_HOME="$XCP" JNEXT_PLAYWRIGHT_URL="file://$PW/pw.tgz" JNEXT_PLAYWRIGHT_SHA256=$pw \
          JNEXT_PLAYWRIGHT_BROWSER_URL="file://$PW/browser.zip" JNEXT_PLAYWRIGHT_BROWSER_SHA256=$br \
          bash "$PROJECT_DIR/test/provision-playwright.sh" 2>&1); rc=$?
    left=$(find "$XCP" -mindepth 3 ! -name "*.lock" 2>/dev/null | head -3)
    case $which in a) hs_id=HS-160a ;; b) hs_id=HS-160b ;; esac
    check "$hs_id" "provision-playwright.sh with a wrong sha256 for $what refuses (exit 2), names the mismatch and installs nothing, scratch removed (GH #463)" 2 $([[ $rc -eq 2 && -z "$left" ]] && echo 2 || echo 99) \
        "$out"$'\n'"left:[$left]" "SHA-256 MISMATCH" "expected $badpin" "left:[]"
done

# provision-playwright.sh (GH #463): like the emsdk one, a run that waited for the lock re-resolves and
# uses the tree the other run stamped. The test holds the lock, starts the provisioner with unreachable
# URLs, plants a stamped fake tree and releases the lock: it must print "using" and exit 0.
PL="$T/prov-cache-pw-lock"; mkdir -p "$PL/jnext/tools"
PWT="$PL/jnext/tools/playwright-1.65.0"
exec 8>"$PL/jnext/tools/playwright-1.65.0.lock"; flock 8
( XDG_CACHE_HOME="$PL" JNEXT_PLAYWRIGHT_URL="file://$T/none.tgz" JNEXT_PLAYWRIGHT_SHA256=aa \
  JNEXT_PLAYWRIGHT_BROWSER_URL="file://$T/none.zip" JNEXT_PLAYWRIGHT_BROWSER_SHA256=bb \
  bash "$PROJECT_DIR/test/provision-playwright.sh" > "$T/prov-pwlock.out" 2>&1; echo $? > "$T/prov-pwlock.rc" ) &
LOCKPID=$!
sleep 1
mkdir -p "$PWT/chromium/chrome-headless-shell-linux64"
printf '#!/bin/sh\n' > "$PWT/chromium/chrome-headless-shell-linux64/chrome-headless-shell"; chmod +x "$PWT/chromium/chrome-headless-shell-linux64/chrome-headless-shell"
printf 'playwright 1.65.0 aa 158.0.8127.18 bb\n' > "$PWT/.jnext-provisioned"
flock -u 8; exec 8>&-
wait $LOCKPID
out=$(cat "$T/prov-pwlock.out"); rc=$(cat "$T/prov-pwlock.rc")
check "HS-161" "provision-playwright.sh re-resolves once it holds the lock: a tree stamped meanwhile is used (exit 0), nothing is downloaded or removed (GH #463)" 0 $rc "$out" "playwright: using $PWT"
[[ -x "$PWT/chromium/chrome-headless-shell-linux64/chrome-headless-shell" ]] || { echo "HS-161: the stamped tree was removed"; fail=$((fail + 1)); }

# ---------------- the harness's git keeps the user's own config (GH #295) ----------------
# The suite points XDG_CONFIG_HOME at a scratch dir for Qt, and git resolves
# its global excludes file through it: on the main checkout a file ignored only
# by ~/.config/git/ignore read as untracked and a 216/216 run got no stamp.
# Here: a throwaway repo, a fake ORIGINAL XDG_CONFIG_HOME whose git/ignore
# ignores one planted untracked file, and the stamp asked for from inside the
# REAL suite library (which isolates XDG_CONFIG_HOME). The globally-ignored
# file must not make the tree dirty; an untracked file nobody ignores must.
XR="$T/xdgrepo"; XO="$T/xdg-original"; XH="$T/xdg-home"
mkdir -p "$XR/test" "$XO/git" "$XH"
cp "$PROJECT_DIR/test/regression-stamp.sh" "$XR/test/"
echo 'int main(){}' > "$XR/main.cpp"
git -C "$XR" -c user.name=t -c user.email=t@t init -q && git -C "$XR" add -A \
    && git -C "$XR" -c user.name=t -c user.email=t@t commit -qm base
printf 'globally-ignored.txt\n' > "$XO/git/ignore"
echo local > "$XR/globally-ignored.txt"
# The child is an OUTERMOST run: when this self-test itself runs inside the
# suite (harness-selftest-func) it inherits the suite's captured original,
# which belongs to that run, not to this fake one — so it is dropped here.
xdg_stamp() {   # xdg_stamp — state + write, from inside the real suite library
    env -u JNEXT_REGRESSION_GIT_XDG_CONFIG_HOME \
    HOME="$XH" XDG_CONFIG_HOME="$XO" JNEXT_REGRESSION_STAMP_DIR="$T/xdgstamps" \
        timeout --kill-after=3s 30s bash -c \
        "set -euo pipefail
         source '$PROJECT_DIR/test/00regression/test-functions.inc'
         echo \"isolated=\$([[ \$XDG_CONFIG_HOME != '$XO' ]] && echo 1 || echo 0)\"
         st=\$(bash '$XR/test/regression-stamp.sh' state); echo \"\$st\"
         bash '$XR/test/regression-stamp.sh' write \"\$st\" pass=1 fail=0 skip=0" 2>&1
}
out=$(xdg_stamp); rc=$?
check "HS-75a" "an untracked file ignored only by the user's GLOBAL git ignore does not stop the stamp (GH #295)" 0 $rc "$out" \
    "isolated=1" "dirty=0" "regression stamp written"
echo other > "$XR/not-ignored.txt"
out=$(xdg_stamp); rc=$?
check "HS-75b" "the control: an untracked file nobody ignores still makes the tree dirty — no stamp (GH #295)" 0 $rc "$out" \
    "isolated=1" "dirty=1" "no regression stamp: the tree had uncommitted non-doc changes" "not-ignored.txt"


# ---------------- the target OS and `# os:` (GH #214) ----------------
# '# os: all|posix|linux' says which TARGET OSes own a suite, and the harness reads
# the OS from the build tree's own CMakeCache.txt (JNEXT_TARGET_OS), exactly as it
# reads the gates. Absence is CHECKED both ways, like the gates: HS-82/83.
stub good_test 10 0; stub posix_only_test 7 0
register good_test posix_only_test        # posix_only_test registered...
cache ON ON windows                       # ...on an OS its `# os: posix` excludes
manifest "good_test 10" "# os: posix" "?posix_only_test 7"
out=$(run_harness); rc=$?
check "HS-82" "a suite registered on an OS its '# os:' excludes is a refusal" 2 $rc "$out" \
    "REFUSES TO RUN" "posix_only_test" "gates it to"

register good_test                        # posix_only_test GONE from CMake...
cache ON ON macos                         # ...on an OS that owns it (posix = linux + macos)
manifest "good_test 10" "# os: posix" "?posix_only_test 7"
out=$(run_harness); rc=$?
check "HS-83" "a suite MISSING from an OS that owns it is a refusal" 2 $rc "$out" \
    "REFUSES TO RUN" "posix_only_test" "NOT registered by CMake"

register good_test                        # absent, and excluded: expected, NOTICE
cache ON ON macos                         # (`# os: linux` does not include macOS)
manifest "good_test 10" "# os: linux" "?posix_only_test 7"
out=$(run_harness); rc=$?
check "HS-83a" "a suite os-gated out by this target: NOTICE naming it and the OS, not silence" 0 $rc "$out" \
    "NOTICE" "gated out" "posix_only_test" "os=macos" "Suites: 1 pass, 0 fail"

register good_test
cache ON ON linux
manifest "good_test 10" "# os: bsd" "?posix_only_test 7"
out=$(run_harness); rc=$?
check "HS-84" "an unknown '# os:' value is a refusal, not an os that never applies" 2 $rc "$out" \
    "REFUSES TO RUN" "Unknown os"

register good_test
cache ON ON linux
manifest "good_test 10" "# os: posix" "posix_only_test 7"   # os-restricted, but no '?'
out=$(run_harness); rc=$?
check "HS-85a" "an os-restricted suite without the '?' marker is a refusal (the two must agree)" 2 $rc "$out" \
    "REFUSES TO RUN" "not marked"

register good_test
cache ON ON plan9
manifest "good_test 10"
out=$(run_harness); rc=$?
check "HS-85b" "a build tree naming an unknown target OS is a refusal, not a guess" 2 $rc "$out" \
    "REFUSES TO RUN" "Unknown target OS"

# ...and a cache that does not say WHICH OS is a refusal too, not a default of linux
# (the harness cannot know what the suites owe it from a guess).
register good_test
cache ON ON linux
sed -i '/^JNEXT_TARGET_OS/d' "$T/build/CMakeCache.txt"
manifest "good_test 10"
out=$(run_harness); rc=$?
check "HS-85c" "a CMakeCache without JNEXT_TARGET_OS is a refusal naming it, not an assumed linux" 2 $rc "$out" \
    "REFUSES TO RUN" "JNEXT_TARGET_OS"

# A Windows build registers NAME.exe and runs under a runner (wine). The manifest names
# the suite; the harness maps the .exe, checks the .exe is built, and prefixes the runner.
stub good_test 10 0
mv "$T/build/test/good_test" "$T/build/test/good_test.exe"
: > "$T/build/test/CTestTestfile.cmake"
echo "add_test(good_tests \"$T/build/test/good_test.exe\")" >> "$T/build/test/CTestTestfile.cmake"
printf 'good_test\t%s\n' "$T/build/test/good_test.exe" > "$T/sources.tsv"
cache ON ON windows
manifest "good_test 10"
out=$(run_harness); rc=$?
check "HS-86a" "a Windows build's NAME.exe registration matches the manifest and the suite runs" 0 $rc "$out" \
    "good_test" "Total: 10" "os=windows"
printf '#!/usr/bin/env bash\necho "runner ran $*" >"%s/runner.log"\nexec "$@"\n' "$T" > "$T/runner.sh"
chmod +x "$T/runner.sh"
out=$(JNEXT_TEST_RUNNER="$T/runner.sh" run_harness); rc=$?
runner_log=$(cat "$T/runner.log" 2>/dev/null || true)
check "HS-86b" "JNEXT_TEST_RUNNER prefixes every suite (the .exe is what it is handed)" 0 $rc "$out" "Total: 10"
check "HS-86c" "...and the runner really received the suite's .exe path" 0 $([[ "$runner_log" == "runner ran $T/build/test/good_test.exe" ]] && echo 0 || echo 1) "$runner_log" "runner ran"
rm -f "$T/build/test/good_test.exe"
out=$(run_harness); rc=$?
check "HS-86d" "a Windows build whose NAME.exe is not built is a refusal naming the .exe" 2 $rc "$out" \
    "REFUSES TO RUN" "NOT built" "good_test.exe"

# The userland preflight: bash >= 4, GNU timeout/grep -P, perl. A refusal naming what
# to install, never a quiet degradation (macOS ships bash 3.2 and BSD tools).
stub good_test 10 0
register good_test
cache ON ON linux
manifest "good_test 10"
out=$(JNEXT_PREFLIGHT_BASH_MAJOR=3 run_harness); rc=$?
check "HS-87a" "a bash older than 4 is a refusal that names the install line" 2 $rc "$out" \
    "REFUSES TO RUN" "bash >= 4" "brew install bash coreutils grep"
NOTIMEOUT=$(shim_without timeout)
out=$(JNEXT_UNIT_TEST_CONF="$T/manifest.conf" JNEXT_UNIT_TEST_SOURCES="$T/sources.tsv" \
      "$(type -P timeout)" --kill-after=5s 120s env PATH="$NOTIMEOUT" bash "$HARNESS" "$T/build" 2>&1); rc=$?
check "HS-87b" "a host without GNU timeout is a refusal, not a run that cannot bound its suites" 2 $rc "$out" \
    "REFUSES TO RUN" "GNU timeout"
# A grep that cannot do -P (BSD/macOS grep): a shim directory whose grep refuses the
# flag and defers to the real one otherwise, so only the preflight's own probe sees it.
NOGREPP=$(shim_without grep)
real_grep=$(type -P grep)
printf '#!/usr/bin/env bash\nfor a in "$@"; do case "$a" in -*P*) echo "grep: invalid option -- P" >&2; exit 2 ;; esac; done\nexec "%s" "$@"\n' "$real_grep" > "$NOGREPP/grep"
chmod +x "$NOGREPP/grep"
out=$(JNEXT_UNIT_TEST_CONF="$T/manifest.conf" JNEXT_UNIT_TEST_SOURCES="$T/sources.tsv" \
      "$(type -P timeout)" --kill-after=5s 120s env PATH="$NOGREPP" bash "$HARNESS" "$T/build" 2>&1); rc=$?
check "HS-87d" "a host whose grep cannot do -P is a refusal naming GNU grep" 2 $rc "$out" \
    "REFUSES TO RUN" "GNU grep"
NOPERL=$(shim_without perl)
out=$(PATH="$NOPERL" run_harness); rc=$?
check "HS-87c" "a host without perl is a refusal (the row-ID literal check needs it)" 2 $rc "$out" \
    "REFUSES TO RUN" "perl"

# JNEXT_UNIT_TEST_JOBS caps the suites running at once: with 1, two suites that each
# hold a lock for 0.3 s never overlap; with no cap they do (the control, so the row
# cannot pass because the stubs are too quick to collide).
overlap_body='if ! mkdir "'"$T"'/lock" 2>/dev/null; then echo overlap >>"'"$T"'/overlap"; else sleep 0.3; rmdir "'"$T"'/lock"; fi'
stub job_a_test 3 0 "$overlap_body"; stub job_b_test 4 0 "$overlap_body"
register job_a_test job_b_test
cache ON ON linux
manifest "job_a_test 3" "job_b_test 4"
rm -f "$T/overlap"; rmdir "$T/lock" 2>/dev/null || true
out=$(JNEXT_UNIT_TEST_JOBS=0 run_harness); rc=$?
uncapped_overlap=$([[ -f "$T/overlap" ]] && echo 1 || echo 0)
rm -f "$T/overlap"; rmdir "$T/lock" 2>/dev/null || true
out2=$(JNEXT_UNIT_TEST_JOBS=1 run_harness); rc2=$?
capped_overlap=$([[ -f "$T/overlap" ]] && echo 1 || echo 0)
check "HS-88a" "the control: with no cap the two lock-holding suites DO overlap" 0 $((uncapped_overlap == 1 ? 0 : 1)) "overlap=$uncapped_overlap" "overlap=1"
check "HS-88b" "JNEXT_UNIT_TEST_JOBS=1 runs them one at a time (no overlap) and both still count" 0 $rc2 "$out2" "Total: 7"
check "HS-88c" "...and the overlap flag stays unset under the cap" 0 $((capped_overlap == 0 ? 0 : 1)) "overlap=$capped_overlap" "overlap=0"
out=$(JNEXT_UNIT_TEST_JOBS=lots run_harness); rc=$?
check "HS-88d" "a non-numeric JNEXT_UNIT_TEST_JOBS is a refusal" 2 $rc "$out" "REFUSES TO RUN" "JNEXT_UNIT_TEST_JOBS"
# The default is one suite per CPU (GH #494): on a host whose nproc says 1, the two never
# overlap with the variable unset; an explicit 0 on the same host still means no cap.
mkdir -p "$T/nproc1"; printf '#!/usr/bin/env bash\necho 1\n' >"$T/nproc1/nproc"; chmod +x "$T/nproc1/nproc"
rm -f "$T/overlap"; rmdir "$T/lock" 2>/dev/null || true
out=$(unset JNEXT_UNIT_TEST_JOBS; PATH="$T/nproc1:$PATH" run_harness); rc=$?
default_overlap=$([[ -f "$T/overlap" ]] && echo 1 || echo 0)
rm -f "$T/overlap"; rmdir "$T/lock" 2>/dev/null || true
out2=$(PATH="$T/nproc1:$PATH" JNEXT_UNIT_TEST_JOBS=0 run_harness); rc2=$?
zero_overlap=$([[ -f "$T/overlap" ]] && echo 1 || echo 0)
check "HS-88e" "with no JNEXT_UNIT_TEST_JOBS the default is one suite per CPU: nproc=1 means no overlap, and both count" 0 $((rc != 0 || default_overlap == 1 ? 1 : 0)) "$out overlap=$default_overlap" "Total: 7" "overlap=0"
check "HS-88f" "an explicit JNEXT_UNIT_TEST_JOBS=0 on the same host is still no cap: the two DO overlap" 0 $((zero_overlap == 1 ? 0 : 1)) "overlap=$zero_overlap" "overlap=1"

# One suite per CPU is a function of the CPU count, not "always serial" (review of GH #494): with
# nproc = 2 the two lock-holding suites DO overlap; with no nproc at all the getconf fallback
# decides the cap (a getconf that says 2 lets them overlap, so a missing fallback, which would
# fall to 1, is caught).
mkdir -p "$T/nproc2" "$T/getconf2"
printf '#!/usr/bin/env bash\necho 2\n' >"$T/nproc2/nproc"; chmod +x "$T/nproc2/nproc"
printf '#!/usr/bin/env bash\necho 2\n' >"$T/getconf2/getconf"; chmod +x "$T/getconf2/getconf"
rm -f "$T/overlap"; rmdir "$T/lock" 2>/dev/null || true
out=$(unset JNEXT_UNIT_TEST_JOBS; PATH="$T/nproc2:$PATH" run_harness); rc=$?
nproc2_overlap=$([[ -f "$T/overlap" ]] && echo 1 || echo 0)
check "HS-88i" "with nproc = 2 and no JNEXT_UNIT_TEST_JOBS the cap is 2, not 1: the two lock-holding suites DO overlap" 0 $((rc != 0 || nproc2_overlap == 0 ? 1 : 0)) "$out overlap=$nproc2_overlap" "Total: 7" "overlap=1"
NONPROC=$(shim_without nproc getconf)
rm -f "$T/overlap"; rmdir "$T/lock" 2>/dev/null || true
out=$(unset JNEXT_UNIT_TEST_JOBS; PATH="$T/getconf2:$NONPROC" run_harness); rc=$?
getconf_overlap=$([[ -f "$T/overlap" ]] && echo 1 || echo 0)
check "HS-88j" "with no nproc the cap comes from getconf _NPROCESSORS_ONLN (a getconf saying 2: the suites overlap)" 0 $((rc != 0 || getconf_overlap == 0 ? 1 : 0)) "$out overlap=$getconf_overlap" "Total: 7" "overlap=1"

# Each suite's wall time is printed at the end of its PASS and FAIL rows, so a near miss of
# the per-suite bound shows in a green log (GH #494). Stubs that sleep 1 s: N is an integer
# of at least 1 and no more than a few seconds, on both rows.
stub timed_ok_test 3 0 'sleep 1'
stub timed_bad_test -1 1 "$(lit_ids 4)"$'\n''sleep 1'$'\n''echo "Total:    4  Passed:    3  Failed:    1  Skipped:    0"'
register timed_ok_test timed_bad_test
cache ON ON linux
manifest "timed_ok_test 3" "timed_bad_test 4"
out=$(JNEXT_UNIT_TEST_JOBS=0 run_harness); rc=$?
pass_n=$(grep -E ' PASS .*timed_ok|timed_ok_test.* PASS ' <<<"$out" | sed -nE 's/.*Skipped: +0 \(([0-9]+) s\)$/\1/p' | head -1)
fail_n=$(grep -E 'timed_bad_test' <<<"$out" | sed -nE 's/.*Skipped: +0 \(([0-9]+) s\)$/\1/p' | head -1)
timed_ok=1
[[ "$pass_n" =~ ^[0-9]+$ && "$fail_n" =~ ^[0-9]+$ ]] && (( pass_n >= 1 && pass_n <= 10 && fail_n >= 1 && fail_n <= 10 )) && timed_ok=0
check "HS-88g" "the PASS row and the FAIL row of a suite each end with its wall time, '(N s)' (a 1 s stub: 1 <= N <= 10)" 1 $rc "$out" "timed_ok_test" "(${pass_n:-?} s)"
check "HS-88h" "...and N is an integer for both rows (pass=$pass_n fail=$fail_n)" 0 $timed_ok "pass=$pass_n fail=$fail_n" "pass="

# A multi-line FAIL (a row count that disagrees with its pin) puts the time on its FIRST line, so the
# summary line stays one line: `name  FAIL  Total: ... (N s)`, then the explanation under it.
stub pinned_test 3 0 'sleep 1'
register pinned_test
cache ON ON linux
manifest "pinned_test 4"
out=$(JNEXT_UNIT_TEST_JOBS=0 run_harness); rc=$?
first_line=$(grep -E 'pinned_test.* FAIL ' <<<"$out" | head -1)
check "HS-88k" "a multi-line FAIL row (rows vs pin) ends its FIRST line with the wall time" 1 $rc "$out" "pinned_test" "pins 4"
check "HS-88l" "...the time is on that first line, not after the explanation" 0 $([[ "$first_line" =~ Skipped:\ +0\ \([0-9]+\ s\)$ ]] && echo 0 || echo 1) "first line: $first_line" "first line"

# ---------------- WebAssembly under node (GH #460) ----------------
# An Emscripten build run by node: JNEXT_TARGET_OS=emscripten, every add_test() led by
# the cross-compiling emulator CMake read from the cache (CMAKE_CROSSCOMPILING_EMULATOR),
# and a suite that is NAME.js + NAME.wasm, neither executable. `# os: native` is the class
# of Linux, macOS and Windows: everything but emscripten. The oracle is the harness
# contract (CLAUDE.md, the test manifests), and the add_test() format of a real wasm tree
# (an emulator-prefixed line, read from build/wasm-unit-test).
wasm_cache() {   # wasm_cache <os> [emulator] — the fake tree's cache, with a cross emulator
    cache ON ON "$1"
    [[ -z "${2:-}" ]] || echo "CMAKE_CROSSCOMPILING_EMULATOR:FILEPATH=$2" >> "$T/build/CMakeCache.txt"
}
wasm_suite() {   # wasm_suite <name> <rows> — NAME.js (a non-executable script) + NAME.wasm
    stub "$1" "$2" 0
    mv "$T/build/test/$1" "$T/build/test/$1.js"
    chmod 644 "$T/build/test/$1.js"
    : > "$T/build/test/$1.wasm"
}
wasm_register() {   # wasm_register <name...> — add_test(<n>s "/x/node" "<n>.js"), sources = the .js
    : > "$T/build/test/CTestTestfile.cmake"; : > "$T/sources.tsv"
    local n
    for n in "$@"; do
        echo "add_test(${n}s \"/x/node\" \"$T/build/test/$n.js\")" >> "$T/build/test/CTestTestfile.cmake"
        printf '%s\t%s\n' "$n" "$T/build/test/$n.js" >> "$T/sources.tsv"
    done
}
# The runner of these rows plays node: it is handed the .js and executes it with bash.
printf '#!/usr/bin/env bash\necho "runner ran $*" >"%s/runner.log"\nexec bash "$@"\n' "$T" > "$T/wasm-runner.sh"
chmod +x "$T/wasm-runner.sh"
run_wasm() { JNEXT_TEST_RUNNER="$T/wasm-runner.sh" run_harness; }

wasm_suite good_test 10
wasm_cache emscripten /x/node
wasm_register good_test
manifest "good_test 10"
out=$(run_wasm); rc=$?
check "HS-162a" "an emscripten tree: the emulator-led add_test(), a NAME.js that is not executable and a NAME.wasm run, and the config line names the OS" 0 $rc "$out" \
    "good_test" "Total: 10" "os=emscripten"
rm -f "$T/runner.log"
out=$(run_wasm); rc=$?
runner_log=$(cat "$T/runner.log" 2>/dev/null || true)
check "HS-162b" "the runner is handed NAME.js, the .js path of the suite, not the emulator and not the bare name" 0 $([[ "$runner_log" == "runner ran $T/build/test/good_test.js" ]] && echo 0 || echo 1) "$runner_log" "runner ran"
rm -f "$T/build/test/good_test.wasm"
out=$(run_wasm); rc=$?
check "HS-162c" "an emscripten suite whose .wasm is missing is not built: a refusal naming the .wasm" 2 $rc "$out" "REFUSES TO RUN" "NOT built" "good_test.wasm"
: > "$T/build/test/good_test.wasm"

wasm_suite other_test 5
wasm_register good_test other_test
sed -i 's|^add_test(other_tests "/x/node" |add_test(other_tests |' "$T/build/test/CTestTestfile.cmake"
manifest "good_test 10" "other_test 5"
out=$(run_wasm); rc=$?
check "HS-162d" "a cache naming a cross emulator and an add_test() line without it is a refusal naming that suite, not a guess at the suite word" 2 $rc "$out" \
    "REFUSES TO RUN" "other_tests" "cross-compiling emulator" "which argument is the suite"

wasm_register good_test other_test
manifest "good_test 10" "# os: native" "?other_test 5"
out=$(run_wasm); rc=$?
check "HS-162e" "an '# os: native' suite registered on emscripten is a refusal" 2 $rc "$out" \
    "REFUSES TO RUN" "other_test" "gates it to"

wasm_register good_test
manifest "good_test 10" "# os: native" "?other_test 5"
out=$(run_wasm); rc=$?
check "HS-162f" "an '# os: native' suite absent on emscripten is expected: NOTICE naming it and the OS, not silence" 0 $rc "$out" \
    "NOTICE" "gated out" "other_test" "os=emscripten" "Suites: 1 pass, 0 fail"

manifest "good_test 10" "# os: posix" "?other_test 5"
out=$(run_wasm); rc=$?
check "HS-162h" "an '# os: posix' suite absent on emscripten is expected: NOTICE naming it (posix does not include emscripten)" 0 $rc "$out" \
    "NOTICE" "gated out" "other_test" "os=emscripten"
wasm_register good_test other_test
out=$(run_wasm); rc=$?
check "HS-162i" "...and one registered there is a refusal" 2 $rc "$out" "REFUSES TO RUN" "other_test" "gates it to"

# native on the other OSes (Windows here): owed, so absent is a refusal and registered runs.
rm -f "$T/build/test/"*.js "$T/build/test/"*.wasm
stub good_test 10 0; stub other_test 5 0
register good_test
cache ON ON windows
manifest "good_test 10" "# os: native" "?other_test 5"
out=$(run_harness); rc=$?
check "HS-162g" "an '# os: native' suite absent on windows is a refusal: native includes windows" 2 $rc "$out" \
    "REFUSES TO RUN" "other_test" "NOT registered by CMake"
mv "$T/build/test/good_test" "$T/build/test/good_test.exe"; mv "$T/build/test/other_test" "$T/build/test/other_test.exe"
: > "$T/build/test/CTestTestfile.cmake"; : > "$T/sources.tsv"
for n in good_test other_test; do
    echo "add_test(${n}s \"$T/build/test/$n.exe\")" >> "$T/build/test/CTestTestfile.cmake"
    printf '%s\t%s\n' "$n" "$T/build/test/$n.exe" >> "$T/sources.tsv"
done
out=$(run_harness); rc=$?
check "HS-162j" "...and the control: registered on windows it runs" 0 $rc "$out" "Total: 15" "os=windows"
rm -f "$T/build/test/good_test.exe" "$T/build/test/other_test.exe"

# ---- test/node-run.sh: the runner behind make unit-test-wasm ----
NR="$T/nr"; mkdir -p "$NR/build/test" "$NR/bin"
NODE_RUN="$PROJECT_DIR/test/node-run.sh"
printf '#!/usr/bin/env bash\nprintf "%%s\\n" "$#" "$@" > "%s/argv.txt"\nexit 7\n' "$NR" > "$NR/node"
chmod +x "$NR/node"
echo "CMAKE_CROSSCOMPILING_EMULATOR:FILEPATH=$NR/node" > "$NR/build/CMakeCache.txt"
: > "$NR/build/test/x.js"; : > "$NR/build/test/x.wasm"
out=$(timeout --kill-after=5s 60s bash "$NODE_RUN" "$NR/build/test/x.js" "a b" c 2>&1); rc=$?
argv=$(tr '\n' '|' < "$NR/argv.txt" 2>/dev/null || true)
check "HS-163a" "node-run.sh hands the .js and the arguments to the cache's node intact (3 words: the module, 'a b', c) and returns its exit status" 7 $rc "$argv" \
    "3|$NR/build/test/x.js|a b|c|"

cat > "$NR/node" <<EOS
#!/usr/bin/env bash
n=\$(cat "$NR/count" 2>/dev/null || echo 0); echo \$((n + 1)) > "$NR/count"
env > "$NR/env.\$n"
echo "\$TMPDIR" >> "$NR/tmps"
[[ -d "\$TMPDIR" ]] && echo exists >> "$NR/during"
exit 0
EOS
rm -f "$NR/count" "$NR/tmps" "$NR/during" "$NR"/env.*
DISPLAY=:99 WAYLAND_DISPLAY=wayland-99 LC_ALL=es_ES.UTF-8 LANG=es_ES.UTF-8 \
    timeout --kill-after=5s 60s bash "$NODE_RUN" "$NR/build/test/x.js" >/dev/null 2>&1; rc=$?
DISPLAY=:99 WAYLAND_DISPLAY=wayland-99 LC_ALL=es_ES.UTF-8 LANG=es_ES.UTF-8 \
    timeout --kill-after=5s 60s bash "$NODE_RUN" "$NR/build/test/x.js" >/dev/null 2>&1; rc2=$?
env_ok=1
for f in "$NR"/env.0 "$NR"/env.1; do
    if ! { grep -qx 'LC_ALL=C' "$f" && grep -qx 'LANG=C' "$f" && ! grep -q '^DISPLAY=' "$f" && ! grep -q '^WAYLAND_DISPLAY=' "$f"; }; then env_ok=0; fi
done
t1=$(sed -n 1p "$NR/tmps" 2>/dev/null || true); t2=$(sed -n 2p "$NR/tmps" 2>/dev/null || true)
priv_ok=0
[[ -n "$t1" && -n "$t2" && "$t1" != "$t2" && ! -e "$t1" && ! -e "$t2" && "$(grep -c exists "$NR/during" 2>/dev/null)" == 2 ]] && priv_ok=1
check "HS-163b" "node-run.sh runs node with LC_ALL=C LANG=C and no DISPLAY / WAYLAND_DISPLAY, in a private TMPDIR that exists during the run, differs per run and is gone after" 0 $(( rc == 0 && rc2 == 0 && env_ok == 1 && priv_ok == 1 ? 0 : 1 )) \
    "rc=$rc rc2=$rc2 env_ok=$env_ok priv_ok=$priv_ok t1=$t1 t2=$t2"

printf '#!/usr/bin/env bash\ntouch "%s/path-node-ran"\n' "$NR" > "$NR/bin/node"; chmod +x "$NR/bin/node"
rm -f "$NR/path-node-ran"
echo "CMAKE_CROSSCOMPILING_EMULATOR:FILEPATH=$NR/no-such-node" > "$NR/build/CMakeCache.txt"
out=$(PATH="$NR/bin:/usr/bin:/bin" timeout --kill-after=5s 60s bash "$NODE_RUN" "$NR/build/test/x.js" 2>&1); rc=$?
check "HS-163c" "node-run.sh with a missing cache emulator exits 2 naming CMAKE_CROSSCOMPILING_EMULATOR and never runs a node found on PATH" 2 $rc \
    "$out"$([[ -e "$NR/path-node-ran" ]] && echo " PATH-NODE-RAN") "CMAKE_CROSSCOMPILING_EMULATOR"
[[ ! -e "$NR/path-node-ran" ]] || { echo "HS-163c: a node from PATH ran"; fail=$((fail + 1)); }
echo "CMAKE_CROSSCOMPILING_EMULATOR:FILEPATH=$NR/node" > "$NR/build/CMakeCache.txt"
rm -f "$NR/build/test/x.wasm"
out=$(timeout --kill-after=5s 60s bash "$NODE_RUN" "$NR/build/test/x.js" 2>&1); rc=$?
check "HS-163d" "node-run.sh with no NAME.wasm beside the .js exits 2 naming it" 2 $rc "$out" "x.wasm"
: > "$NR/build/test/x.wasm"

cat > "$NR/node" <<EOS
#!/usr/bin/env bash
echo "\$TMPDIR" > "$NR/term-tmp"
trap 'echo term > "$NR/term-marker"; exit 143' TERM
echo ready > "$NR/ready"
for ((i = 0; i < 300; i++)); do sleep 0.1; done
exit 0
EOS
rm -f "$NR/term-marker" "$NR/ready" "$NR/term-tmp"
bash "$NODE_RUN" "$NR/build/test/x.js" >/dev/null 2>&1 &
rpid=$!
for ((i = 0; i < 100; i++)); do [[ -e "$NR/ready" ]] && break; sleep 0.1; done
kill -TERM "$rpid" 2>/dev/null
rc=0; wait "$rpid" || rc=$?
tt=$(cat "$NR/term-tmp" 2>/dev/null || true)
check "HS-163e" "TERM sent to node-run.sh reaches node (its trap writes the marker), the runner exits with node's status 143 and removes the private TMPDIR" 143 $rc \
    "marker=$(cat "$NR/term-marker" 2>/dev/null) gone=$([[ -n "$tt" && ! -e "$tt" ]] && echo yes || echo no)" "marker=term" "gone=yes"

# ---------------------------------------------------------------------------
# GH #319: regression.sh --platform (macOS / wine runs), the os= tag grammar and
# the per-OS pins, and the wine runner's --jnext mode. The oracle is the harness
# contract itself (no VHDL involved).
# ---------------------------------------------------------------------------
plat_tree() {   # plat_tree <dir> <qt-os> <sdl-os> — two configured build trees' caches
    mkdir -p "$1/q" "$1/s"
    printf 'JNEXT_TARGET_OS:INTERNAL=%s\n' "$2" > "$1/q/CMakeCache.txt"
    printf 'JNEXT_TARGET_OS:INTERNAL=%s\n' "$3" > "$1/s/CMakeCache.txt"
}
run_plat() {   # run_plat <dir> <func_conf> [extra args] — a platform preflight
    local d=$1 fc=$2; shift 2
    JNEXT_TARGET_BUILD="$d/q" JNEXT_TARGET_SDL_BUILD="$d/s" \
    JNEXT_REGRESSION_CONF="$REG_CONF" JNEXT_REGRESSION_FUNC_CONF="$fc" \
        timeout --kill-after=5s "${INVOKE_TIMEOUT_OVERRIDE:-$INVOKE_TIMEOUT}s" \
        bash "$REG" --preflight-only --platform "$@" 2>&1
}
retag() {   # retag <out> <row> <tag-list> — the real conf with <row>'s os= replaced (or added)
    awk -v r="$2" -v t="$3" '$1 == r { print $1 " " t; next } { print }' "$REG_FUNC" > "$1"
}

retag "$T/os-bad.conf" magic-bp-func "os=linux,beos"
out=$(run_preflight "$REG_CONF" "$T/os-bad.conf"); rc=$?
check "HS-90a" "an os= tag naming an unknown OS is a refusal naming it" 2 $rc "$out" "HARNESS FAULT" "unknown OS" "beos"
retag "$T/fx-a.conf" magic-bp-func "os="
out=$(run_preflight "$REG_CONF" "$T/fx-a.conf"); rc=$?
check "HS-90b" "an empty os= tag is a refusal that says so" 2 $rc "$out" "HARNESS FAULT" "carries an empty"
retag "$T/os-nolinux.conf" magic-bp-func "os=macos,windows"
out=$(run_preflight "$REG_CONF" "$T/os-nolinux.conf"); rc=$?
check "HS-90c" "an os= list without linux is a refusal (a Linux run runs every row)" 2 $rc "$out" "HARNESS FAULT" "does not list linux"
# every OS kept, so no per-OS pin can fault first: only the grammar check can refuse this
retag "$T/fx-b.conf" magic-bp-func "os=linux,,macos,windows"
out=$(run_preflight "$REG_CONF" "$T/fx-b.conf"); rc=$?
check "HS-90d" "a malformed os= list (empty element) is a refusal that says so" 2 $rc "$out" "HARNESS FAULT" "carries a malformed"
# bound= tag grammar (the driver's per-row kill bound): refused like any malformed tag
retag "$T/bd-a.conf" magic-bp-func "bound=0"
out=$(run_preflight "$REG_CONF" "$T/bd-a.conf"); rc=$?
check "HS-69q" "bound=0 is a harness fault (positive integer only)" 2 $rc "$out" "HARNESS FAULT" "carries a malformed"
retag "$T/bd-b.conf" magic-bp-func "bound=x"
out=$(run_preflight "$REG_CONF" "$T/bd-b.conf"); rc=$?
check "HS-69r" "a non-numeric bound= is a harness fault" 2 $rc "$out" "HARNESS FAULT" "carries a malformed"
retag "$T/bd-c.conf" magic-bp-func "bound=5 bound=6"
out=$(run_preflight "$REG_CONF" "$T/bd-c.conf"); rc=$?
check "HS-69s" "two bound= tags on one row are a harness fault" 2 $rc "$out" "HARNESS FAULT" "carries two"
# the real conf's tag reaches the bound the driver applies, and exceeds the row's own inner bound
out=$(run_preflight "$REG_CONF" "$REG_FUNC"); rc=$?
inner=$(grep -oE 'timeout --foreground --kill-after=5s [0-9]+s' "$PROJECT_DIR/test/00regression/scripts/harness-selftest-func.sh" | grep -oE '[0-9]+s$' | tr -d s)
tagged=$(grep -oE 'harness-selftest-func=[0-9]+s' <<<"$out" | grep -oE '[0-9]+' )
out+=$'\n'"exceeds-inner=$(( ${tagged:-0} > ${inner:-99999} ? 1 : 0 )) inner=${inner:-none}"
check "HS-69u" "the real conf's bound= tag on harness-selftest-func reaches the driver's per-row bounds and exceeds the row's inner bound" 0 $rc "$out" \
    "row bounds: harness-selftest-func=1500s" "exceeds-inner=1 inner=1200"
# retagged rows change the per-OS counts, so the pins refuse them: the tags themselves are valid.
retag "$T/os-ok.conf" magic-bp-func "os=linux,macos,windows"
if ! grep -q '^magic-bp-func\([[:space:]]\|$\)' "$REG_FUNC"; then   # a renamed fixture row would make this control vacuous
    check "HS-90e" "the control: an explicit full os= list on one row is accepted (counts unchanged)" 0 1 "fixture row magic-bp-func is missing from $REG_FUNC"
else
    out=$(run_preflight "$REG_CONF" "$T/os-ok.conf"); rc=$?
    check "HS-90e" "the control: an explicit full os= list on one row is accepted (counts unchanged)" 0 $rc "$out" "preflight OK"
fi

# the live conf's own pins, read at run time: a row addition moves them, never this file
fn_total=$(grep -oP '^#\s*expect:\s*\K[0-9]+' "$REG_FUNC" | head -1)
fn_win=$(grep -oP '^#\s*expect-windows:\s*\K[0-9]+' "$REG_FUNC" | head -1)
fn_mac=$(grep -oP '^#\s*expect-macos:\s*\K[0-9]+' "$REG_FUNC" | head -1)
[[ -n "$fn_total" && -n "$fn_win" && -n "$fn_mac" ]] || { echo "  FAIL HS-91-pins: $REG_FUNC lacks an expect / expect-windows / expect-macos pin"; exit 1; }

plat_tree "$T/pt-ok" windows windows
out=$(run_plat "$T/pt-ok" "$REG_FUNC"); rc=$?
check "HS-91a" "a platform preflight names the target and the admitted / absent row counts" 0 $rc "$out" \
    "platform windows: $fn_win functional rows run, $(( fn_total - fn_win )) declared absent"
plat_tree "$T/pt-mac" macos macos
out=$(run_plat "$T/pt-mac" "$REG_FUNC"); rc=$?
check "HS-91b" "...macOS runs its pinned count and declares the rest absent" 0 $rc "$out" "platform macos: $fn_mac functional rows run, $(( fn_total - fn_mac )) declared absent"
plat_tree "$T/pt-none" windows windows; sed -i '/^JNEXT_TARGET_OS/d' "$T/pt-none/s/CMakeCache.txt"
out=$(run_plat "$T/pt-none" "$REG_FUNC"); rc=$?
check "HS-91c" "a build tree without JNEXT_TARGET_OS is a refusal naming it, not an assumed OS" 2 $rc "$out" "HARNESS FAULT" "JNEXT_TARGET_OS"
plat_tree "$T/pt-unk" windows haiku
out=$(run_plat "$T/pt-unk" "$REG_FUNC"); rc=$?
check "HS-91d" "an unknown target OS is a refusal" 2 $rc "$out" "HARNESS FAULT" "unknown target OS" "haiku"
plat_tree "$T/pt-dis" windows macos
out=$(run_plat "$T/pt-dis" "$REG_FUNC"); rc=$?
check "HS-91e" "Qt and SDL-only trees that disagree about the OS are a refusal" 2 $rc "$out" "HARNESS FAULT" "disagree"
plat_tree "$T/pt-lin" linux linux
out=$(run_plat "$T/pt-lin" "$REG_FUNC"); rc=$?
check "HS-91f" "--platform against Linux trees is a refusal (a Linux run is plain make regression)" 2 $rc "$out" "HARNESS FAULT" "targets linux"
out=$(JNEXT_REGRESSION_CONF="$REG_CONF" JNEXT_REGRESSION_FUNC_CONF="$REG_FUNC" timeout --kill-after=5s 120s \
      bash "$REG" --preflight-only --platform 2>&1); rc=$?
check "HS-91g" "--platform without JNEXT_TARGET_BUILD is a refusal naming it" 2 $rc "$out" "HARNESS FAULT" "JNEXT_TARGET_BUILD"

# GH #487: a dir with no CMakeCache.txt (an unpacked package) is a Windows tree iff its
# jnext.exe is a PE image: "MZ", e_lfanew at 0x3c, "PE\0\0" there. Never a caller's word.
pe_stub() {   # pe_stub <file> — the smallest PE the harness accepts: MZ + e_lfanew = 0x40 + "PE\0\0"
    { printf 'MZ'; head -c 58 /dev/zero; printf '\100\0\0\0'; printf 'PE\0\0'; } > "$1"
}
plat_tree "$T/pt-pkg" windows windows; rm -f "$T/pt-pkg/q/CMakeCache.txt"; pe_stub "$T/pt-pkg/q/jnext.exe"
out=$(run_plat "$T/pt-pkg" "$REG_FUNC"); rc=$?
check "HS-180a" "a cache-less Qt dir whose jnext.exe is a PE image is a Windows tree (an unpacked package)" 0 $rc "$out" \
    "platform windows: $fn_win functional rows run, $(( fn_total - fn_win )) declared absent"
printf '#!/bin/sh\necho not a PE\n' > "$T/pt-pkg/q/jnext.exe"
out=$(run_plat "$T/pt-pkg" "$REG_FUNC"); rc=$?
check "HS-180b" "a cache-less dir whose jnext.exe is not a PE image is a refusal naming the cache" 2 $rc "$out" "HARNESS FAULT" "CMakeCache.txt"
# The two sub-conditions apart: "MZ" with no PE signature at e_lfanew, and the signature with no "MZ".
{ printf 'MZ'; head -c 58 /dev/zero; printf '\100\0\0\0'; printf 'XE\0\0'; } > "$T/pt-pkg/q/jnext.exe"
out=$(run_plat "$T/pt-pkg" "$REG_FUNC"); rc=$?
check "HS-180d" "MZ without the PE signature at e_lfanew is a refusal" 2 $rc "$out" "HARNESS FAULT" "CMakeCache.txt"
{ printf 'ZZ'; head -c 58 /dev/zero; printf '\100\0\0\0'; printf 'PE\0\0'; } > "$T/pt-pkg/q/jnext.exe"
out=$(run_plat "$T/pt-pkg" "$REG_FUNC"); rc=$?
check "HS-180e" "the PE signature at e_lfanew without MZ is a refusal" 2 $rc "$out" "HARNESS FAULT" "CMakeCache.txt"
rm -f "$T/pt-pkg/q/jnext.exe"
out=$(run_plat "$T/pt-pkg" "$REG_FUNC"); rc=$?
check "HS-180c" "a cache-less dir with no jnext.exe is a refusal naming the cache" 2 $rc "$out" "HARNESS FAULT" "CMakeCache.txt"

out=$(run_plat "$T/pt-ok" "$REG_FUNC" video-record-func); rc=$?
check "HS-92a" "a named row this OS declares absent is refused in a platform run" 2 $rc "$out" "HARNESS FAULT" "declared absent on windows"
out=$(run_plat "$T/pt-ok" "$REG_FUNC" magic-bp-func); rc=$?
check "HS-92b" "...and a named admitted row is accepted" 0 $rc "$out" "preflight OK"
out=$(run_plat "$T/pt-ok" "$REG_FUNC" bogus-func); rc=$?
check "HS-157e" "an unknown name in a platform run is a harness fault naming it (GH #443)" 2 $rc "$out" "declared in neither" "bogus-func"

# per-OS pins, both directions
sed "s/^# expect-windows: $fn_win\$/# expect-windows: $(( fn_win - 1 ))/" "$REG_FUNC" > "$T/pin-lo.conf"
if cmp -s "$REG_FUNC" "$T/pin-lo.conf"; then   # a no-op edit would test the unmodified conf
    check "HS-93a" "a Windows pin one too low is a refusal naming the OS" 2 0 "the pin edit changed nothing (no '# expect-windows: $fn_win' line)"
else
    out=$(run_preflight "$REG_CONF" "$T/pin-lo.conf"); rc=$?
    check "HS-93a" "a Windows pin one too low is a refusal naming the OS" 2 $rc "$out" "HARNESS FAULT" "windows" "expect-windows: $(( fn_win - 1 ))"
fi
sed "s/^# expect-macos: $fn_mac\$/# expect-macos: $(( fn_mac + 1 ))/" "$REG_FUNC" > "$T/pin-hi.conf"
if cmp -s "$REG_FUNC" "$T/pin-hi.conf"; then
    check "HS-93b" "a macOS pin one too high is a refusal" 2 0 "the pin edit changed nothing (no '# expect-macos: $fn_mac' line)"
else
    out=$(run_preflight "$REG_CONF" "$T/pin-hi.conf"); rc=$?
    check "HS-93b" "a macOS pin one too high is a refusal" 2 $rc "$out" "HARNESS FAULT" "macos" "expect-macos: $(( fn_mac + 1 ))"
fi
grep -v '^# expect-macos:' "$REG_FUNC" > "$T/pin-none.conf"
out=$(run_preflight "$REG_CONF" "$T/pin-none.conf"); rc=$?
check "HS-93c" "os= tags without the per-OS pin are a refusal" 2 $rc "$out" "HARNESS FAULT" "No '# expect-macos: N' pin"
sed 's/^\(video-record-func\) .*/\1/' "$REG_FUNC" > "$T/untag.conf"
out=$(run_preflight "$REG_CONF" "$T/untag.conf"); rc=$?
check "HS-93d" "removing a row's os= tag without updating the pin is a refusal (the Windows count moved)" 2 $rc "$out" "HARNESS FAULT" "expect-windows"

# the wine runner's --jnext mode, against a stub wine
wstub="$T/wine-stub"
cat > "$wstub" <<'WEOF'
#!/bin/bash
# stub wine: report what a Windows process would see, per the first argument
if [[ "${1:-}" == winedbg ]]; then   # the stall capture's process listing (GH #383), mirroring REAL winedbg (measured, wine 11.20)
    case "${3:-}" in
        "info thread")   # real winedbg prints NO command line under a process (measured), only its id and name
            [[ -z "${STUB_DBG_HANG:-}" ]] || exec sleep 30
            [[ -z "${STUB_KILL_PID:-}" ]] || { kill -9 "$STUB_KILL_PID"; sleep 0.3; }
            printf 'process  tid      prio    name (all IDs are in hex)\r\nSTUB-INFO-THREAD\r\n'
            printf '00000100 fake.exe\r\n\t00000104    0     \r\n00000200 fake.exe\r\n\t00000204    0     \r\n'
            ;;
    esac
    exit 0
fi
case "${1:-}" in   # the stack helper (test/wine-stack.c), run by the capture through wine (GH #487)
    *wine-stack-x64.exe|*wine-stack-x86.exe)
        [[ -z "${STUB_HELPER_LOG:-}" ]] || echo "${1##*/}" >> "$STUB_HELPER_LOG"
        [[ -z "${STUB_HELPER_HANG:-}" ]] || exec sleep 30
        hb=${3:0:15}; hn=0; hf=
        for hd in /proc/[0-9]*; do
            { read -r hc < "$hd/comm"; } 2>/dev/null || continue
            [[ $hc == "$hb" ]] || continue
            he=$({ tr '\0' '\n' < "$hd/environ"; } 2>/dev/null || true)
            grep -qxF "$2" <<<"$he" || continue
            hf=${hd#/proc/}; hn=$((hn + 1))
        done
        [[ $hn -eq 1 ]] || { echo "matches=$hn"; exit 1; }
        printf 'match pid %08x %s\r\ncommand line: %s\r\n' "$hf" "$3" "$(tr '\0' ' ' < "/proc/$hf/cmdline")"
        printf 'Backtracing for thread %04x in process %04x:\r\nBacktrace:\r\n  1 0x1 ReadFile+0x112 in kernelbase\r\n' "$hf" "$hf"
        [[ -z "${STUB_HELPER_KILL:-}" ]] || kill -9 "$hf"
        exit 0 ;;
esac
case "${2:-}" in
    env)  echo "QPA=${QT_QPA_PLATFORM:-unset} WQPA=${WINEQT_QPA_PLATFORM:-unset} SDLV=${WINESDL_VIDEODRIVER:-unset}" ;;
    crlf) printf 'out line\r\n'; printf 'err line\r\n' >&2 ;;
    exit) exit 7 ;;
    stdin) echo "stdin=$(cat)" ;;
    disp) echo "D=${DISPLAY:-unset} W=${WAYLAND_DISPLAY:-unset} X=${XDG_RUNTIME_DIR:-unset}" ;;
    hang) trap 'echo got-term; exit 9' TERM; echo ready; while :; do sleep 0.1; done ;;
    hangq) trap 'exit 9' TERM; echo ready; while :; do :; done ;;
    dbus) echo "S=${DBUS_SESSION_BUS_ADDRESS-unset} Y=${DBUS_SYSTEM_BUS_ADDRESS-unset}" ;;
    winepath) echo "WP=${WINEPATH-unset}" ;;
    stall) exec perl -e '$| = 1; $SIG{TERM} = sub { print "got-term\n"; exit 9 }; print "ready\n"; $end = time + ($ENV{STUB_LIFE} || 1e6); select(undef, undef, undef, 0.1) while time < $end; print "bye\n"; exit 9' ;;
    burn) exec perl -e '$| = 1; $SIG{TERM} = sub { print "got-term\n"; exit 9 }; print "ready\n"; 1 while ((times)[0] + (times)[1] < ($ENV{STUB_BURN} || 2.6)); print "burned\n"; select(undef, undef, undef, 0.1) while 1' ;;
    hangint) exec perl -e '$| = 1; $SIG{INT} = sub { print "got-int\n"; exit 8 }; print "ready\n"; sleep 30' ;;
    p64) exec "$STUB_STANDIN" "${@:3}" ;;   # wine runs a 64-bit exe in the process it started (its comm becomes the exe's)
    p86) exec "$STUB_START" "${@:3}" ;;     # ...and a 32-bit one as `start.exe /exec <exe>`, which starts it as another process
esac
WEOF
chmod +x "$wstub"
wr() { JNEXT_WINE_BIN="$wstub" WINEPREFIX="$T/wp" bash "$PROJECT_DIR/test/wine-run.sh" --jnext "$T/fake.exe" "$@"; }
touch "$T/fake.exe"
wrun() { JNEXT_WINE_BIN="$wstub" WINEPREFIX="$T/wp" bash "$PROJECT_DIR/test/wine-run.sh" --jnext "$T/fake.exe" "$@"; }
out=$(QT_QPA_PLATFORM=offscreen SDL_VIDEODRIVER=dummy wrun env 2>&1); rc=$?
check "HS-94a" "the runner passes QT_* / SDL_* to a Windows process as WINEQT_* / WINESDL_*" 0 $rc "$out" "WQPA=offscreen" "SDLV=dummy"
# GH #487: a build tree (its dir holds a CMakeCache.txt) finds its DLLs through the MinGW sysroot
# on WINEPATH; an unpacked package (no cache beside the exe) must not, or a DLL the zip lacks
# would load from the sysroot and the run would pass. The decision is wine-run.sh --jnext's own.
mkdir -p "$T/bt" "$T/pk"; touch "$T/bt/fake.exe" "$T/pk/fake.exe" "$T/bt/CMakeCache.txt"
wrun_in() { JNEXT_WINE_BIN="$wstub" WINEPREFIX="$T/wp" MINGW_SYSROOT=/stub/sysroot bash "$PROJECT_DIR/test/wine-run.sh" --jnext "$1/fake.exe" winepath 2>&1; }
out=$(wrun_in "$T/bt"); rc=$?
check "HS-181a" "wine-run.sh --jnext on a build tree (CMakeCache.txt beside the exe) puts the MinGW sysroot bin on WINEPATH" 0 $rc "$out" "/stub/sysroot/bin"
out=$(wrun_in "$T/pk"); rc=$?
check "HS-181b" "...and on an unpacked package (no cache) keeps the spdlog dir and nothing else" 0 $rc "$out" "WP=$T/pk/third_party/spdlog"
check "HS-181c" "...with no sysroot anywhere in that WINEPATH" 0 $([[ "$out" != *"/stub/sysroot"* ]]; echo $?) "$out" "WP="
n=$(wrun crlf 2>/dev/null | tr -cd '\r' | wc -c)
check "HS-94b" "the runner folds CRLF to LF on stdout" 0 $((n == 0 ? 0 : 1)) "cr=$n" "cr=0"
n=$(wrun crlf 2>&1 >/dev/null | tr -cd '\r' | wc -c)
check "HS-94c" "...and on stderr" 0 $((n == 0 ? 0 : 1)) "cr=$n" "cr=0"
n=$(wrun crlf 2>&1 | tr -cd '\n' | wc -l)
check "HS-94d" "...and the text survives (both lines arrive)" 0 $((n == 2 ? 0 : 1)) "lines=$n" "lines=2"
out=$(wrun exit 2>&1); rc=$?
check "HS-94e" "wine's exit status is the runner's exit status" 7 $rc "$out"
# TERM: the runner is bounded by a watchdog (GH #81: a runner that swallowed TERM must not hang this file).
JNEXT_WINE_BIN="$wstub" WINEPREFIX="$T/wp" bash "$PROJECT_DIR/test/wine-run.sh" --jnext "$T/fake.exe" hang > "$T/hang.out" 2>&1 &
hang_pid=$!
( sleep 40; kill -KILL "$hang_pid" 2>/dev/null ) &
hang_dog=$!
for _ in $(seq 1 50); do grep -q ready "$T/hang.out" 2>/dev/null && break; sleep 0.1; done
kill -TERM "$hang_pid" 2>/dev/null
hang_rc=0; wait "$hang_pid" || hang_rc=$?
kill "$hang_dog" 2>/dev/null; wait "$hang_dog" 2>/dev/null || true
pkill -KILL -f -- "$wstub" 2>/dev/null || true   # a runner that swallowed TERM would leave the stub's loop behind
out=$(cat "$T/hang.out")
check "HS-94f" "a TERM sent to the runner reaches wine (the stub saw it; its status 9 comes back), bounded" 9 $hang_rc "$out" "got-term"
out=$(echo "hello from the row" | wrun stdin 2>&1); rc=$?
check "HS-94g" "the row's stdin reaches wine (the runner must not replace it with /dev/null)" 0 $rc "$out" "stdin=hello from the row"
out=$(DISPLAY=:0 WAYLAND_DISPLAY=wayland-0 XDG_RUNTIME_DIR=/run/user/1000 XAUTHORITY=/srv/session/Xauthority wrun disp 2>&1); rc=$?
check "HS-94h" "a desktop DISPLAY / WAYLAND_DISPLAY is never passed to wine (no window on the developer's desktop)" 0 $rc "$out" "D=unset W=unset X=unset"
out=$(DISPLAY=:99 WAYLAND_DISPLAY=wayland-0 XAUTHORITY=/tmp/xvfb-run.AbC123/Xauthority wrun disp 2>&1); rc=$?
check "HS-94i" "...but an xvfb-run display is kept" 0 $rc "$out" "D=:99 W=unset"

# ---------------- the platform run's run-time accounting, end to end (GH #319) ----------------
# A throwaway repository holding the REAL driver, library, scheduler and row
# runner (as HS-73/HS-77 do), with stub group scripts, stub rows and stub build
# trees for macOS; no SD image and no wine are needed. Rows: adm-a (every OS),
# adm-b (linux,macos) and abs-c (linux,windows: ABSENT on macOS). The lint stub
# and abs-c's script leave marker files, so "the lints did not run" and "an
# absent row was never started" are observed, not assumed.
PL="$T/platrepo"; PLT="$PL/test/00regression"; PLM="$T/plmarks"
mkdir -p "$PLT/scripts" "$PLT/img" "$T/plfix" "$PL/bq" "$PL/bs" "$PL/helpers" "$PLM"
cp "$PROJECT_DIR/test/00regression/regression.sh" "$PROJECT_DIR/test/00regression/test-functions.inc" \
   "$PROJECT_DIR/test/00regression/parallel-rows.inc" "$PROJECT_DIR/test/00regression/row-runner.sh" "$PLT/"
cp "$PROJECT_DIR/test/regression-stamp.sh" "$PL/test/"
printf '# expect: 2\nshot-a\nshot-b\n' > "$PLT/regression_tests.conf"
printf 'touch "%s/lint-ran"\nfor lint_n in 1 2 3 4 5 6 7 8; do CURRENT_ROW="lint-$lint_n"; pass_row; done\n' "$PLM" > "$PLT/scripts/00-preflight-lint.sh"
printf 'echo "jnext_native=${JNEXT_NATIVE:-unset}"\nCURRENT_ROW=sdcard-provision; pass_row\n' > "$PLT/scripts/01-sdcard-provision.sh"
printf 'echo "shot_wall_factor=${SHOT_WALL_FACTOR:-unset}"\nORDERED_TESTS=(shot-a shot-b)\nfor shot_n in shot-a shot-b; do CURRENT_ROW=$shot_n; pass_row; done\n' > "$PLT/scripts/screenshots.sh"
printf 'if want adm-a-func; then begin_func adm-a-func; pass_row; fi\n' > "$PLT/scripts/adm-a-func.sh"
printf 'if want adm-b-func; then begin_func adm-b-func; pass_row; fi\n' > "$PLT/scripts/adm-b-func.sh"
printf 'if want abs-c-func; then touch "%s/ran-abs-c"; begin_func abs-c-func; pass_row; fi\n' "$PLM" > "$PLT/scripts/abs-c-func.sh"
printf '# expect: 3\n# expect-macos: 2\n# expect-windows: 2\nadm-a-func\n# os: stub\nadm-b-func os=linux,macos\n# os: stub\nabs-c-func os=linux,windows\n' > "$PLT/functional_tests.conf"
for pl_d in bq bs; do
    printf 'JNEXT_TARGET_OS:INTERNAL=macos\n' > "$PL/$pl_d/CMakeCache.txt"
    printf '#!/bin/sh\nexit 0\n' > "$PL/$pl_d/jnext"; chmod +x "$PL/$pl_d/jnext"
done
printf 'build/\n' > "$PL/.gitignore"
sg_pl() { git -C "$PL" -c user.name=t -c user.email=t@t "$@" >/dev/null 2>&1; }
sg_pl init -q; sg_pl add -A; sg_pl commit -qm fixture --allow-empty
pl_run() {   # pl_run <regression.sh args...>
    rm -f "$PLM/lint-ran" "$PLM/ran-abs-c"
    ( cd "$PL" && SHOT_WALL_FACTOR=9 HOME="$T/plfix" JNEXT=/bin/true JNEXT_TARGET_BUILD="$PL/bq" JNEXT_TARGET_SDL_BUILD="$PL/bs" TEST_BIN_DIR="$PL/helpers" \
      JNEXT_REGRESSION_LOCK_FILE="$T/pl.lock" JNEXT_REGRESSION_LOCK_WAIT=6 \
      JNEXT_REGRESSION_LOADAVG_FILE="$T/loadavg-idle" JNEXT_REGRESSION_NPROC=12 JNEXT_REGRESSION_HEARTBEAT=0 \
      JNEXT_TEST_JOBS=1 timeout --kill-after=5s 120s bash "$PLT/regression.sh" "$@" 2>&1 )
}
pl_marks() { echo "abs_ran=$([[ -e "$PLM/ran-abs-c" ]] && echo 1 || echo 0) lint_ran=$([[ -e "$PLM/lint-ran" ]] && echo 1 || echo 0)"; }
out=$(pl_run --platform); rc=$?; out+=$'\n'"$(pl_marks)"
check "HS-95a" "a full platform run starts only the admitted rows and reports provision + screenshots + admitted (5/5), no lints" 0 $rc "$out" \
    "[adm-a-func]" "[adm-b-func]" "5/5 declared tests reported" "abs_ran=0 lint_ran=0"
check "HS-95b" "...and prints the absent row by name" 0 $rc "$out" "absent: abs-c-func" "1 declared absent on macos"
check "HS-166j" "a macOS platform run has SHOT_WALL_FACTOR=1 although the caller exported 9 (the wasm widening cannot leak)" 0 $rc "$out" "shot_wall_factor=1"
# an admitted row that reports nothing
cp "$PLT/scripts/adm-b-func.sh" "$T/adm-b.good"
printf 'if want adm-b-func; then :; fi\n' > "$PLT/scripts/adm-b-func.sh"
out=$(pl_run --platform); rc=$?
check "HS-95c" "an admitted row that reports nothing is a harness fault, not a pass" 2 $rc "$out" "HARNESS FAULT" "adm-b-func"
# an ABSENT row that reports (through an admitted row's script, one result in all)
printf 'if want adm-b-func; then begin_func abs-c-func; pass_row; fi\n' > "$PLT/scripts/adm-b-func.sh"
out=$(pl_run --platform); rc=$?
check "HS-95d" "a row declared absent on the OS that reports a result is a harness fault naming it" 2 $rc "$out" "HARNESS FAULT" "reported pass/fail/skip" "under the name(s) 'abs-c-func'"
cp "$T/adm-b.good" "$PLT/scripts/adm-b-func.sh"
# two os= tags on one row
printf '# expect: 3\n# expect-macos: 2\n# expect-windows: 2\nadm-a-func\nadm-b-func os=linux,macos\nabs-c-func os=linux os=windows\n' > "$PLT/functional_tests.conf"
out=$(pl_run --platform --preflight-only); rc=$?
check "HS-95e" "two os= tags on one row are a refusal that says so" 2 $rc "$out" "HARNESS FAULT" "carries two"

# GH #329: the wine desktop process --serve records must be the one running at the
# end of the run. A stub wine-run.sh (--serve prints the pid of a stand-in
# "explorer.exe", a copy of sleep) and stub wine / wineserver on PATH; no wine needed.
cp "$(command -v sleep)" "$T/explorer.exe"
mkdir -p "$T/plwin-bin" "$PL/bw" "$PL/bsw"
printf '#!/bin/sh\nexit 0\n' > "$T/plwin-bin/wine"; cp "$T/plwin-bin/wine" "$T/plwin-bin/wineserver"; chmod +x "$T/plwin-bin/"*
for pl_d in bw bsw; do
    printf 'JNEXT_TARGET_OS:INTERNAL=windows\n' > "$PL/$pl_d/CMakeCache.txt"
    printf '#!/bin/sh\nexit 0\n' > "$PL/$pl_d/jnext.exe"; chmod +x "$PL/$pl_d/jnext.exe"
done
printf '#!/bin/sh\nexit 0\n' > "$PL/jnext"; chmod +x "$PL/jnext"
printf '# expect: 3\n# expect-macos: 2\n# expect-windows: 2\nadm-a-func\n# os: stub\nadm-b-func os=linux,macos\n# os: stub\nabs-c-func os=linux,windows\n' > "$PLT/functional_tests.conf"
# The stub runner's --jnext arm is the driver's once-per-run self-check (GH #383): it writes a
# capture with a ReadFile frame, prints the runner's "state saved to" line and waits for TERM.
PLW_SC_PASS='case " $* " in
*" 128k "*) [ -z "${PLW_DECOY_MARK:-}" ] || echo ran >> "$PLW_DECOY_MARK"; [ "${PLW_V:-}" = nodecoy ] && exit 0; echo "No SD-card image was found at ~/.jnext/."; read -r a; echo "error: no SD-card image available."; exit 1 ;;
esac
[ "${PLW_V:-}" = nofile ] && exit 0
d=$JNEXT_WINE_CAPTURE_DIR; mkdir -p "$d"; f=$d/wine-stall-sc.txt
{ echo "== header"; echo "target: stub"; echo; echo "== target threads (tid comm state cpu-ticks wchan syscall)"; echo "7 ${PLW_TCOMM:-jnext.exe} S 1 x syscall: 0"; echo
  case "${PLW_V:-}" in
  nobt) ;;
  refuse) printf "WineDbg can\047t debug several processes at once\n" ;;
  noread) printf "Backtrace:\n=>0 0x1 in ntdll\n" ;;
  *) echo "== wine-stack (stub)"; echo "command line: \"Z:\\x\\jnext.exe\" --headless --machine ${PLW_CMD:-48k}"
     printf "Backtrace:\n  1 0x2 ReadFile+0x110 in kernelbase\n" ;;
  esac; } > "$f"
[ "${PLW_V:-}" = two ] && cp "$f" "$d/wine-stall-sc2.txt"
echo "No SD-card image was found at ~/.jnext/."
echo "wine-run: jnext.exe (pid 1) made no progress for 2 s at age 3 s; state saved to $f" >&2
[ "${PLW_V:-}" = dead ] && exit 5
read -r a
[ "${PLW_V:-}" = rc0 ] && exit 0
[ "${PLW_V:-}" = unclean ] && echo "Unhandled exception: page fault on execute access"
echo "error: no SD-card image available."; exit 1'
mkdir -p "$PL/build/wine-stack"; : > "$PL/build/wine-stack/wine-stack-x64.exe"; chmod +x "$PL/build/wine-stack/wine-stack-x64.exe"   # the driver refuses a run without its stack helper (GH #487)
plw_serve() {   # plw_serve <serve behaviour> [<--jnext behaviour; default: the self-check passes>]: write the stub runner
    printf '#!/bin/bash\ncase "$1" in\n--init) exit 0 ;;\n--pe-machine) echo x64 ;;\n--serve) %s ;;\n--jnext) %s ;;\nesac\n' "$1" "${2:-$PLW_SC_PASS}" > "$PL/test/wine-run.sh"
}
plw_run() {
    rm -f "$PLM/lint-ran" "$PLM/ran-abs-c"
    ( cd "$PL" && SHOT_WALL_FACTOR=9 PATH="$T/plwin-bin:$PATH" HOME="$T/plfix" JNEXT=/bin/true JNEXT_TARGET_BUILD="$PL/bw" JNEXT_TARGET_SDL_BUILD="$PL/bsw" TEST_BIN_DIR="$PL/helpers" \
      JNEXT_REGRESSION_LOCK_FILE="$T/pl.lock" JNEXT_REGRESSION_LOCK_WAIT=6 \
      JNEXT_REGRESSION_LOADAVG_FILE="$T/loadavg-idle" JNEXT_REGRESSION_NPROC=12 JNEXT_REGRESSION_HEARTBEAT=0 \
      JNEXT_TEST_JOBS=1 timeout --kill-after=5s 120s bash "$PLT/regression.sh" --platform "$@" 2>&1 )
}
plw_serve "\"$T/explorer.exe\" 600 </dev/null >/dev/null 2>&1 & echo \$! | tee \"$T/expl.pid\""
out=$(plw_run); rc=$?
kill "$(cat "$T/expl.pid")" 2>/dev/null || true
check "HS-95f" "a windows platform run whose recorded wine desktop process survives the run passes" 0 $rc "$out" "[abs-c-func]"
check "HS-166k" "a windows platform run has SHOT_WALL_FACTOR=1 (caller exported 9) and the host's own jnext as JNEXT_NATIVE" 0 $rc "$out" "shot_wall_factor=1" "jnext_native=$PL/jnext"
cp "$PLT/scripts/adm-a-func.sh" "$T/adm-a.good"
printf 'if want adm-a-func; then begin_func adm-a-func; kill "$(cat "%s/expl.pid")"; sleep 0.3; pass_row; fi\n' "$T" > "$PLT/scripts/adm-a-func.sh"
plw_serve "\"$T/explorer.exe\" 600 </dev/null >/dev/null 2>&1 & echo \$! | tee \"$T/expl.pid\""
out=$(plw_run); rc=$?
check "HS-95g" "a wine desktop process that is gone at the end of the run is a harness fault naming its pid (GH #329)" 2 $rc "$out" "HARNESS FAULT" "wine desktop process" "was restarted during the run"
cp "$T/adm-a.good" "$PLT/scripts/adm-a-func.sh"
plw_serve 'exit 2'
out=$(plw_run); rc=$?
check "HS-95h" "a --serve that cannot provide the desktop keeper is a harness fault" 2 $rc "$out" "HARNESS FAULT" "persistent wineserver and wine desktop"
# the CI container has no procps-ng (GH #295): wine-run.sh must not call pgrep / pkill
n=$(grep -v '^[[:space:]]*#' "$PROJECT_DIR/test/wine-run.sh" | grep -cE '\b(pgrep|pkill)\b' || true)
check "HS-95i" "wine-run.sh needs no procps-ng (no pgrep / pkill call; the CI container lacks it)" 0 $((n == 0 ? 0 : 1)) "calls=$n" "calls=0"

# GH #461: the WebAssembly platform run. The oracle is the harness contract (the os= grammar and the
# per-OS pins of GH #319, where emscripten is OPT-IN: it runs a row only when the tag names it).
plat_tree "$T/pt-wasm" emscripten emscripten
out=$(run_plat "$T/pt-wasm" "$REG_FUNC"); rc=$?
check "HS-166a" "an emscripten platform preflight on the real manifests runs 0 functional rows and declares every one absent" 0 $rc "$out" \
    "platform emscripten: 0 functional rows run, $fn_total declared absent"
# one untagged row opts in, keeping its macos and windows admission so no other pin moves
retag "$T/wasm-one.conf" magic-bp-func "os=linux,macos,windows,emscripten"
sed -i 's/^# expect-emscripten: 0$/# expect-emscripten: 1/' "$T/wasm-one.conf"
out=$(run_plat "$T/pt-wasm" "$T/wasm-one.conf"); rc=$?
out_mac=$(run_plat "$T/pt-mac" "$T/wasm-one.conf")
out_win=$(run_plat "$T/pt-ok" "$T/wasm-one.conf")
check "HS-166b" "emscripten runs exactly the row whose tag names it (untagged rows stay absent); macos and windows runs are unchanged" 0 $rc \
    "$out | $out_mac | $out_win" "platform emscripten: 1 functional rows run, $(( fn_total - 1 )) declared absent" \
    "platform macos: $fn_mac functional rows run" "platform windows: $fn_win functional rows run"
grep -v '^# expect-emscripten:' "$T/wasm-one.conf" > "$T/wasm-nopin.conf"
out=$(run_plat "$T/pt-wasm" "$T/wasm-nopin.conf"); rc=$?
check "HS-166c" "a row that names emscripten without the '# expect-emscripten: N' pin is a refusal" 2 $rc "$out" "HARNESS FAULT" "No '# expect-emscripten: N' pin"
sed 's/^# expect-emscripten: 1$/# expect-emscripten: 2/' "$T/wasm-one.conf" > "$T/wasm-hi.conf"
out=$(run_plat "$T/pt-wasm" "$T/wasm-hi.conf"); rc=$?
check "HS-166d" "an emscripten pin one too high is a refusal naming it" 2 $rc "$out" "HARNESS FAULT" "expect-emscripten: 2"
out=$(run_plat "$T/pt-wasm" "$REG_FUNC" magic-bp-func); rc=$?
check "HS-166e" "a named untagged row on an emscripten run is refused as absent" 2 $rc "$out" "HARNESS FAULT" "declared absent on emscripten"
# the stub platform run (HS-95 shape) on emscripten trees: neither jnext.js nor jnext.wasm is executable
for pe_d in pe1 pe2; do
    mkdir -p "$PL/$pe_d"
    printf 'JNEXT_TARGET_OS:INTERNAL=emscripten\n' > "$PL/$pe_d/CMakeCache.txt"
    : > "$PL/$pe_d/jnext.js"; : > "$PL/$pe_d/jnext.wasm"; chmod 644 "$PL/$pe_d/jnext.js" "$PL/$pe_d/jnext.wasm"
done
pe_run() {
    rm -f "$PLM/lint-ran" "$PLM/ran-abs-c"
    ( cd "$PL" && SHOT_WALL_FACTOR=9 HOME="$T/plfix" JNEXT=/bin/true JNEXT_TARGET_BUILD="$PL/pe1" JNEXT_TARGET_SDL_BUILD="$PL/pe2" TEST_BIN_DIR="$PL/helpers" \
      JNEXT_REGRESSION_LOCK_FILE="$T/pl.lock" JNEXT_REGRESSION_LOCK_WAIT=6 \
      JNEXT_REGRESSION_LOADAVG_FILE="$T/loadavg-idle" JNEXT_REGRESSION_NPROC=12 JNEXT_REGRESSION_HEARTBEAT=0 \
      JNEXT_TEST_JOBS=1 timeout --kill-after=5s 120s bash "$PLT/regression.sh" --platform "$@" 2>&1 )
}
out=$(pe_run); rc=$?; out+=$'\n'"$(pl_marks)"
check "HS-166f" "the control: a complete emscripten tree (non-executable .js and .wasm) runs: provision + screenshots, every functional row absent by name" 0 $rc "$out" \
    "(Qt: $PL/pe1/jnext.js, SDL-only: $PL/pe2/jnext.js)" "3/3 declared tests reported" "absent: adm-a-func" "absent: abs-c-func" "abs_ran=0 lint_ran=0"
check "HS-166l" "an emscripten platform run sets SHOT_WALL_FACTOR=4 (caller exported 9) and the SDL unit-test tree's jnext as JNEXT_NATIVE" 0 $rc "$out" "shot_wall_factor=4" "jnext_native=$PL/jnext"
SW=$(HOME="$T/plfix" bash -c 'source "$1/test/00regression/test-functions.inc"; echo "$(SHOT_WALL_FACTOR=4 shot_wall_bound 125) $(unset SHOT_WALL_FACTOR; shot_wall_bound 125)"' _ "$PROJECT_DIR" 2>&1 | tail -1)
check "HS-166m" "the screenshot wall bound is (exit_delay + 5) * 4 * SHOT_WALL_FACTOR: 2080 s at factor 4, 520 s with it unset, for a 125 s exit delay" 0 $(( ${#SW} > 0 ? 0 : 1 )) "$SW" "2080 520"
n=$(grep -c 'wall_timeout=$(shot_wall_bound "$exit_delay")' "$PROJECT_DIR/test/00regression/scripts/screenshots.sh" || true)
check "HS-166n" "screenshots.sh takes its timeout bound from shot_wall_bound (one call, no hand-written formula)" 0 $((n == 1 ? 0 : 1)) "calls=$n" "calls=1"
mv "$PL/pe2/jnext.wasm" "$PL/pe2/jnext.wasm.away"
out=$(pe_run); rc=$?
check "HS-166g" "an emscripten tree whose jnext.wasm is missing is a harness fault naming the .wasm" 2 $rc "$out" "HARNESS FAULT" "not built" "pe2/jnext.wasm"
mv "$PL/pe2/jnext.wasm.away" "$PL/pe2/jnext.wasm"
rm -f "$PL/pe2/jnext.js"
out=$(pe_run); rc=$?
check "HS-166h" "...and one whose jnext.js is missing names the .js (both files are checked, in both trees)" 2 $rc "$out" "HARNESS FAULT" "not built" "pe2/jnext.js"
# node-run.sh --jnext: the build tree is the .js's own directory; PATH is never trusted
mkdir -p "$NR/jbuild"
printf '#!/usr/bin/env bash\nprintf "%%s\\n" "$#" "$@" > "%s/jargv.txt"\necho "stdin=$(cat)" > "%s/jstdin.txt"\nexit 5\n' "$NR" "$NR" > "$NR/jnode"
chmod +x "$NR/jnode"
echo "CMAKE_CROSSCOMPILING_EMULATOR:FILEPATH=$NR/jnode" > "$NR/jbuild/CMakeCache.txt"
: > "$NR/jbuild/jnext.js"; : > "$NR/jbuild/jnext.wasm"
out=$(echo "hello row" | PATH=/nonexistent /usr/bin/timeout --kill-after=5s 60s /bin/bash "$NODE_RUN" --jnext "$NR/jbuild/jnext.js" --headless "a b" 2>&1); rc=$?
check "HS-166i" "node-run.sh --jnext with an empty PATH: the arguments and stdin reach node, its status 5 comes back" 5 $rc \
    "$out argv=$(tr '\n' '|' < "$NR/jargv.txt" 2>/dev/null) $(cat "$NR/jstdin.txt" 2>/dev/null)" \
    "argv=3|$NR/jbuild/jnext.js|--headless|a b|" "stdin=hello row"

# GH #383: the stalled process's state is saved by a watchdog while it is alive, never at TERM.
# The oracle is the runner's contract (wine-run.sh header) and what REAL wine and winedbg do,
# measured in GH #383 (the stub winedbg mirrors both: `bt all` is refused, `--file` backtraces).
export STUB_EXE="$T/fake.exe"

# F0: the D-Bus addresses of the developer's session never reach a Windows process. Measured:
# unsetting only the session bus leaves libdbus a fallback to the system bus (RTKit), so BOTH
# are overridden (every mode of the runner).
DB_ENV=(DBUS_SESSION_BUS_ADDRESS=unix:path=/run/user/1000/bus DBUS_SYSTEM_BUS_ADDRESS=unix:path=/run/dbus/system_bus_socket)
out=$(env "${DB_ENV[@]}" bash -c 'JNEXT_WINE_BIN="$1" WINEPREFIX="$2" exec bash "$3/test/wine-run.sh" --jnext "$4" dbus' _ "$wstub" "$T/wp" "$PROJECT_DIR" "$T/fake.exe" 2>&1); rc=$?
check "HS-99a" "--jnext: a Windows process sees BOTH D-Bus addresses disabled, whatever the caller's session has (GH #383)" 0 $rc "$out" "S=disabled: Y=disabled:"
mkdir -p "$T/plainbin"; cp "$wstub" "$T/plainbin/wine"
out=$(env "${DB_ENV[@]}" PATH="$T/plainbin:$PATH" WINEPREFIX="$T/wp" bash "$PROJECT_DIR/test/wine-run.sh" "$T/fake.exe" dbus 2>&1); rc=$?
check "HS-99b" "...and so does the plain unit-test mode (make unit-test-win)" 0 $rc "$out" "S=disabled: Y=disabled:"
mkdir -p "$T/srvbin"
printf '#!/bin/bash\necho "$1 S=${DBUS_SESSION_BUS_ADDRESS-unset} Y=${DBUS_SYSTEM_BUS_ADDRESS-unset}" >> "$SRV_ENV"\n[[ $1 == start ]] && exec "$SRV_EXPLORER" 600\nexit 0\n' > "$T/srvbin/wine"
printf '#!/bin/bash\nexit 0\n' > "$T/srvbin/wineserver"; chmod +x "$T/srvbin/wine" "$T/srvbin/wineserver"
rm -f "$T/srv.env"
out=$(env "${DB_ENV[@]}" SRV_ENV="$T/srv.env" SRV_EXPLORER="$T/explorer.exe" JNEXT_WINE_BIN="$T/srvbin/wine" JNEXT_WINESERVER_BIN="$T/srvbin/wineserver" WINEPREFIX="$T/wp" \
      timeout --kill-after=5s 90s bash "$PROJECT_DIR/test/wine-run.sh" --serve "$T" 2>&1); rc=$?
kill "$(tail -1 <<<"$out")" 2>/dev/null || true
check "HS-99c" "--serve: the services warm-up (cmd) and the desktop keeper (start) both start with both D-Bus addresses disabled" 0 $rc "$(cat "$T/srv.env" 2>/dev/null)" \
    "cmd S=disabled: Y=disabled:" "start S=disabled: Y=disabled:"

# F1: the watchdog. Helpers: the runner in the background on the stub's `stall` mode (a perl loop
# that uses no CPU and no fork, so "flat" is exact), `burn` (2.6 s of CPU, then idle), `hangq` (busy).
wd_start() {   # wd_start <capture dir | -> <mode>: sets wd_pid wd_dog (env: JNEXT_WINE_STALL_*, STUB_*)
    local d=$1 mode=$2 _
    rm -rf "$T/cap"; : > "$T/wd.out"
    if [[ -n ${WD_DEADERR:-} ]]; then   # stderr into a pipe whose reader has already exited
        ( if [[ $d == - ]]; then unset JNEXT_WINE_CAPTURE_DIR; else export JNEXT_WINE_CAPTURE_DIR=$d; fi
          export STUB_LIFE=${STUB_LIFE:-60}
          JNEXT_WINE_BIN="$wstub" WINEPREFIX="$T/wp" exec perl -e '$SIG{INT} = "DEFAULT"; exec @ARGV' bash "$PROJECT_DIR/test/wine-run.sh" --jnext "${WD_EXE:-$T/fake.exe}" "$mode" ${WD_ARGS:-} ) \
            > "$T/wd.out" 2> >(exec head -c0) &
    else
        ( if [[ $d == - ]]; then unset JNEXT_WINE_CAPTURE_DIR; else export JNEXT_WINE_CAPTURE_DIR=$d; fi
          export STUB_LIFE=${STUB_LIFE:-60}   # an orphaned stub (a mutant that kills its runner) ends by itself
          JNEXT_WINE_BIN="$wstub" WINEPREFIX="$T/wp" exec perl -e '$SIG{INT} = "DEFAULT"; exec @ARGV' bash "$PROJECT_DIR/test/wine-run.sh" --jnext "${WD_EXE:-$T/fake.exe}" "$mode" ${WD_ARGS:-} ) \
            > "$T/wd.out" 2>&1 &
    fi
    wd_pid=$!
    ( sleep 90; kill -KILL "$wd_pid" 2>/dev/null ) &
    wd_dog=$!
    for _ in $(seq 1 100); do grep -q ready "$T/wd.out" 2>/dev/null && break; sleep 0.1; done
}
wd_saved() {   # wd_saved <text> [seconds]: wait for <text> in the runner's output (default: the capture is reported)
    local _
    for _ in $(seq 1 $(( ${2:-20} * 10 ))); do grep -qF -- "${1:-state saved to}" "$T/wd.out" 2>/dev/null && return 0; sleep 0.1; done
    return 1
}
wd_end() {   # wd_end [signal]: send it, wait for the runner; sets cap_rc cap_ms cap_out
    local t0 t1
    t0=$EPOCHREALTIME
    kill -"${1:-TERM}" "$wd_pid" 2>/dev/null
    cap_rc=0; wait "$wd_pid" || cap_rc=$?
    t1=$EPOCHREALTIME
    kill "$wd_dog" 2>/dev/null; wait "$wd_dog" 2>/dev/null || true
    pkill -KILL -f -- "$wstub" 2>/dev/null || true
    pkill -KILL -f -- "$T/standin/" 2>/dev/null || true
    cap_ms=$(( (${t1/./} - ${t0/./}) / 1000 ))
    cap_out=$(cat "$T/wd.out")
}
cap_direct() {   # cap_direct <live pid> <exe> [args...]: the --capture mode alone, under an outer bound; sets capd_txt
    local pid=$1; shift
    rm -f "$T"/capd.txt*
    WINEPREFIX="$T/wp" JNEXT_WINE_BIN="$wstub" timeout --kill-after=2s 20s \
        bash "$PROJECT_DIR/test/wine-run.sh" --capture "$pid" "$T/capd.txt" "$@" </dev/null >/dev/null 2>&1
    capd_txt=$(cat "$T/capd.txt" 2>/dev/null || true)
}
cap_file() { local f; for f in "$T"/cap/wine-stall-*.txt; do [[ -e $f ]] && echo "$f"; done; return 0; }
cap_n() { cap_file | wc -l; }
cap_hdrs() { cat "$T"/cap/wine-stall-*.txt 2>/dev/null | grep -c '^== header' || true; }
wd_find() {   # wd_find <capture dir>: pids of the --watchdog processes naming it (one grep over /proc, not a fork per process)
    local f p
    for f in $(grep -laF -- "$1" /proc/[0-9]*/cmdline 2>/dev/null); do
        p=${f#/proc/}; p=${p%/cmdline}
        [[ "$(tr '\0' ' ' 2>/dev/null < "$f")" == *--watchdog* ]] && echo "$p"
    done
    return 0
}
wd_poll() {   # wd_poll <capture dir>: wait (<= 10 s) for the watchdog to exist; sets wd_wpid
    local _
    wd_wpid=
    for _ in $(seq 1 100); do wd_wpid=$(wd_find "$1" | head -1); [[ -n $wd_wpid ]] && return 0; sleep 0.1; done
    return 1
}

JNEXT_WINE_STALL_AFTER_S=1 JNEXT_WINE_STALL_FLAT_S=1 STUB_ARGS_TARGET=stall wd_start "$T/cap" stall
wd_saved 'state saved to' 10 || true   # the thresholds are 1 s / 1 s here: the default 20 s / 10 s would miss this
n_before=$(cap_n); h_before=$(cap_hdrs)
sleep 2.5
h_mid=$(cap_hdrs)
kill -0 "$wd_pid" 2>/dev/null && alive=alive || alive=dead
cap1=$(cap_file | head -1)
cap_txt=$(cat "$cap1" 2>/dev/null || true)
gone=$(grep -c 'is gone' <<<"$cap_txt" || true)
wd_end TERM
check "HS-99d" "a process with flat CPU past the thresholds gets exactly ONE capture, written while it is alive and BEFORE any TERM; TERM then still reaches it (rc 9)" 9 $cap_rc \
    "$cap_out"$'\n'"files=$n_before headers=$h_before 2.5 s later headers=$h_mid target=$alive gone=$gone"$'\n'"$cap_txt" \
    "got-term" "files=1 headers=1 2.5 s later headers=1 target=alive gone=0" "age: "
cap_thr=$(sed -n '/^== target threads/,/^$/p' <<<"$cap_txt")
check "HS-98b" "...it holds the blocked process's own /proc threads (comm, state, syscall) and the command's args" 0 0 "$cap_thr"$'\n'"$cap_txt" "perl" "syscall:" "command: $T/fake.exe stall"
n=$(grep -c 'STUB-INFO-THREAD\|STUB-BT\|Backtrace' <<<"$cap_out" || true)
check "HS-99n" "a capture is announced on the row's stderr in ONE line naming the file; winedbg's output never reaches the row" 9 $cap_rc "$cap_out"$'\n'"leaked=$n" \
    "wine-run: fake.exe (pid " "made no progress for 1 s at age 1 s; state saved to $cap1" "leaked=0"


JNEXT_WINE_STALL_AFTER_S=1 JNEXT_WINE_STALL_FLAT_S=1 wd_start "$T/cap" hangq
sleep 3.5
n=$(cap_n)
wd_end TERM
check "HS-99e" "a process whose CPU keeps advancing (busy, or starved but runnable) is never captured, however old" 9 $cap_rc "files=$n" "files=0"

JNEXT_WINE_STALL_AFTER_S=1 JNEXT_WINE_STALL_FLAT_S=1 wd_start "$T/cap" burn
wd_saved burned 60 || true
sleep 3
n=$(cap_n)
wd_end TERM
check "HS-99f" "a process that worked (2.6 s of CPU, over the 2 s cap) and then went idle is never captured" 9 $cap_rc "$cap_out"$'\n'"files=$n" "burned" "files=0"

wd_start "$T/cap" stall
sleep 0.5
wd_end TERM
n=$(cap_n)   # AFTER the runner has returned: a capture taken in the TERM handler is on disk by then
check "HS-99g" "TERM at the bound with the capture dir set captures NOTHING and is forwarded at once (ms=$cap_ms < 1000, rc 9)" 9 $cap_rc "$cap_out"$'\n'"files=$n ms=$(( cap_ms < 1000 ? 1 : 0 ))" "got-term" "files=0" "ms=1"

# The watchdog ends with wine. Its sampling interval is stretched to 20 s (test-only), so a watchdog
# the runner failed to stop is still there when the runner returns: no race against its own exit.
rm -rf "$T/caph"
( JNEXT_WINE_CAPTURE_DIR="$T/caph" JNEXT_WINE_STALL_AFTER_S=30 JNEXT_WINE_STALL_FLAT_S=30 JNEXT_WINE_STALL_POLL_S=20 STUB_LIFE=2.5 wrun stall > "$T/h.out" 2>&1; echo $? > "$T/h.rc" ) &
h_bg=$!
wd_poll "$T/caph" && h_found=1 || h_found=0
h_pid=$wd_wpid
wait "$h_bg" 2>/dev/null || true
h_left=0
if [[ -n $h_pid && -e /proc/$h_pid/cmdline ]] && grep -qa -- '--watchdog' /proc/$h_pid/cmdline 2>/dev/null; then h_left=1; kill "$h_pid" 2>/dev/null || true; fi
check "HS-99h" "wine ending by itself: the runner returns wine's status (9), and the watchdog it started is gone when it does" 9 "$(cat "$T/h.rc")" "$(cat "$T/h.out")"$'\n'"watchdog-seen=$h_found left=$h_left" "bye" "watchdog-seen=1 left=0"

# The row's pipes: the watchdog holds none (a row's \$(...) would wait for it), checked on its own fds and on timing.
rm -rf "$T/capi"
( JNEXT_WINE_CAPTURE_DIR="$T/capi" JNEXT_WINE_STALL_AFTER_S=30 JNEXT_WINE_STALL_FLAT_S=30 STUB_LIFE=5 wrun stall 2>&1 | cat > "$T/pi.out" ) &
pi_bg=$!
wd_found=0; wd_pipes=0
if wd_poll "$T/capi"; then
    wd_found=1
    for fdl in /proc/$wd_wpid/fd/*; do [[ "$(readlink "$fdl" 2>/dev/null)" == pipe:* ]] && wd_pipes=$((wd_pipes + 1)); done
fi
wait "$pi_bg" 2>/dev/null || true
t0=$EPOCHREALTIME
out=$(JNEXT_WINE_CAPTURE_DIR="$T/capi" JNEXT_WINE_STALL_AFTER_S=1 JNEXT_WINE_STALL_FLAT_S=1 STUB_LIFE=2 wrun stall 2>&1); rc=$?
t1=$EPOCHREALTIME
ms=$(( (${t1/./} - ${t0/./}) / 1000 ))
check "HS-99i" "the watchdog holds none of the row's pipes (no pipe among its fds, polled for), and a row-style \$(...) returns when wine does (ms=$ms < 5000)" 9 $rc \
    "$out"$'\n'"watchdog=$wd_found pipes=$wd_pipes ms=$(( ms < 5000 ? 1 : 0 ))" "watchdog=1 pipes=0 ms=1"

# INT is forwarded at once and the status is wine's (the watchdog is running: it must not get in the way)
wd_start "$T/cap" hangint
wd_end INT
check "HS-99o" "INT reaches wine at once (the stub saw it; status 8, ms=$cap_ms < 1000) with the watchdog running" 8 $cap_rc "$cap_out"$'\n'"ms=$(( cap_ms < 1000 ? 1 : 0 ))" "got-int" "ms=1"

# The capture is announced on the runner's stderr from the USR1 handler: a dead stderr must neither kill the
# runner (SIGPIPE, rc 141) nor keep a later TERM from reaching wine.
WD_DEADERR=1 STUB_LIFE=25 JNEXT_WINE_STALL_AFTER_S=1 JNEXT_WINE_STALL_FLAT_S=1 STUB_ARGS_TARGET=stall wd_start "$T/cap" stall
for _ in $(seq 1 150); do grep -qs 'Backtrace:' "$T"/cap/wine-stall-*.txt && break; sleep 0.1; done
sleep 1.5   # the announcement follows the finished capture
kill -0 "$wd_pid" 2>/dev/null && runner=alive || runner=dead
wd_end TERM
check "HS-99p" "the capture's announcement into a dead stderr leaves the runner alive, and TERM then still reaches wine (rc 9)" 9 $cap_rc "$(cat "$T/wd.out")"$'\n'"runner=$runner" "got-term" "runner=alive"

# The age gate: flat CPU alone is not a stall. Young (<6 s) and flat for 1 s: nothing; at 6 s: the capture.
JNEXT_WINE_STALL_AFTER_S=6 JNEXT_WINE_STALL_FLAT_S=1 wd_start "$T/cap" stall
sleep 3
young=$(cap_n)
wd_saved 'state saved to' 15 || true
later=$(cap_n)
wd_end TERM
check "HS-99q" "a process that is flat but younger than the age threshold is not captured (3 s into a 6 s threshold), and is once it reaches it" 9 $cap_rc "young=$young later=$later" "young=0 later=1"

# The CPU cap: a process that spent 1.5 s (under the 2 s cap) and went idle IS captured.
JNEXT_WINE_STALL_AFTER_S=1 JNEXT_WINE_STALL_FLAT_S=1 STUB_BURN=1.5 STUB_ARGS_TARGET=stall wd_start "$T/cap" burn
wd_saved burned 60 || true
wd_saved 'state saved to' 15 || true
n=$(cap_n)
wd_end TERM
check "HS-99r" "a process under the 2 s CPU cap (1.5 s of work, then idle) is captured" 9 $cap_rc "$cap_out"$'\n'"files=$n" "burned" "files=1"

# F2: the capture's pieces, one by one.
mkdir -p "$T/pp" "$T/pp2" "$T/wdv1" "$T/wdv2"
cp "$(command -v sleep)" "$T/pp/plugplay.exe"; cp "$(command -v sleep)" "$T/pp/fake.exe"; cp "$(command -v sleep)" "$T/pp2/fake.exe"
cp "$(command -v sleep)" "$T/wdv1/winedevice.exe"; cp "$(command -v sleep)" "$T/wdv2/winedevice.exe"
WINEPREFIX="$T/wp" "$T/pp/plugplay.exe" 300 </dev/null >/dev/null 2>&1 &
pid_pp=$!
WINEPREFIX="$T/wp" "$T/pp/fake.exe" 300 </dev/null >/dev/null 2>&1 &
pid_a=$!
WINEPREFIX="$T/wp" "$T/wdv1/winedevice.exe" 300 </dev/null >/dev/null 2>&1 &
pid_w1=$!
WINEPREFIX="$T/wp" "$T/wdv2/winedevice.exe" 300 </dev/null >/dev/null 2>&1 &
pid_w2=$!
sleep 0.3
JNEXT_WINE_DBG_BOUND_S=1 STUB_DBG_HANG=1 cap_direct "$pid_a" "$T/fake.exe" hang
bound_txt=$capd_txt
n=$(grep -c 'no answer within 1s' <<<"$bound_txt" || true)
check "HS-99s" "a winedbg that never answers is cut by its own bound in the listing (the file says so; the helper's bound is HS-182j)" 0 0 "$bound_txt"$'\n'"answers=$n" \
    "winedbg --command info thread: no answer within 1s" "answers=1"
cap_direct "$pid_pp" "$T/pp/plugplay.exe"
wd_sec=$(sed -n '/^== winedevice processes/,/^$/p' <<<"$capd_txt")
check "HS-99k" "the capture lists the threads of every winedevice.exe of the prefix from /proc (both stand-ins, pid and tid)" 0 0 "$wd_sec" \
    "$pid_w1 $pid_w1 winedevice.exe S" "$pid_w2 $pid_w2 winedevice.exe S"
dead=$(sleep 0 & echo $!); sleep 0.3
STUB_DBG_ONE=1 cap_direct "$dead" "$T/fake.exe" other-args
n=$(grep -c 'STUB-BT\|STUB-INFO-THREAD' <<<"$capd_txt" || true)
kill -0 "$pid_a" 2>/dev/null && alive=alive || alive=dead
check "HS-98l" "a target that is gone starts NO winedbg or helper (the only fake.exe left is another row's, which stays untouched)" 0 $((n == 0 ? 0 : 1)) "$capd_txt"$'\n'"other=$alive" "is gone" "other=alive"
out=$(WINEPREFIX="$T/wp" bash "$PROJECT_DIR/test/wine-run.sh" --prefix-state 2>&1); rc=$?
check "HS-98n" "--prefix-state prints the prefix's processes with their thread counts (the line the plugplay hypothesis needs)" 0 $rc "$out" "plugplay.exe=1" "(threads)"
cap_direct "$pid_pp" "$T/pp/plugplay.exe"
cap_sec=$(sed -n '/^== prefix processes/,/^$/p' <<<"$capd_txt")
check "HS-98o" "the capture lists the prefix's processes with pid, thread count and state (plugplay.exe 1 S)" 0 0 "$cap_sec" "plugplay.exe 1 "
kill "$pid_pp" "$pid_a" "$pid_w1" "$pid_w2" 2>/dev/null; wait "$pid_pp" "$pid_a" "$pid_w1" "$pid_w2" 2>/dev/null || true

# F6: the guards of the debugger and helper start, each with a stub that crosses them.
tpid=$( (WINEPREFIX="$T/wp" "$T/pp/fake.exe" 300 </dev/null >/dev/null 2>&1 & echo $!) )
sleep 0.3
STUB_KILL_PID=$tpid cap_direct "$tpid" "$T/fake.exe" hang
n=$(grep -c 'STUB-BT' <<<"$capd_txt" || true)
check "HS-98y" "a target that dies while winedbg lists processes gets no backtrace attempt" 0 $((n == 0 ? 0 : 1)) "$capd_txt" "is gone: no backtrace"
bash -c 'sleep 0 & echo $! > "$1"; exec sleep 5 >/dev/null' _ "$T/zpid" </dev/null >/dev/null 2>&1 &
sleep 0.5
zp=$(cat "$T/zpid")
cap_direct "$zp" "$T/fake.exe" hang
n=$(grep -c 'STUB-INFO-THREAD' <<<"$capd_txt" || true)
check "HS-98z" "a zombie target starts no winedbg" 0 $((n == 0 ? 0 : 1)) "$capd_txt" "is gone"
unset STUB_EXE

# GH #487: the capture of a 32-bit exe. Wine 11.20 runs a 64-bit exe in the process the runner started
# but a 32-bit one as `start.exe /exec <exe>`, which starts it as ANOTHER process (measured: /proc showed
# start.exe, then a separate exe reparented to the user's subreaper). The stub wine mirrors both: mode p64
# execs the stand-in exe itself; mode p86 execs a script named start.exe that starts the stand-in detached
# (same environment), waits for it, ends on TERM by killing it, and ignores INT, as start.exe does.
mkdir -p "$T/pe64" "$T/pe86" "$T/standin" "$T/stk" "$T/nostk"
pe_with_machine() {   # pe_with_machine <file> <machine as printf octal bytes>
    { printf 'MZ'; head -c 58 /dev/zero; printf '\100\0\0\0'; printf 'PE\0\0'; printf "$2"; } > "$1"
}
pe_with_machine "$T/pe64/fake.exe" '\144\206'   # 0x8664
pe_with_machine "$T/pe86/fake.exe" '\114\001'   # 0x014c
printf '#!%s\n$| = 1; my $m = $ARGV[0] // "stall";\n$SIG{TERM} = sub { print "got-term\\n"; exit 9 };\n$SIG{INT} = sub { print "got-int\\n"; exit 8 } if $m eq "int";\nprint "ready\\n";\nif ($m eq "busy") { 1 while 1 } else { select(undef, undef, undef, 0.1) while 1 }\n' "$(command -v perl)" > "$T/standin/fake.exe"
printf '#!/bin/bash\nkid=\ntrap '"'"'[ -z "$kid" ] || kill -TERM "$kid" 2>/dev/null; exit 143'"'"' TERM\ntrap "" INT\n( setsid "$STUB_STANDIN" "$@" </dev/null & echo $! > "$STUB_KIDFILE" )\nsleep 0.3\nkid=$(cat "$STUB_KIDFILE")\n# a zombie is dead: the stand-in is an orphan, and under a PID 1 that never reaps (a CI container) it stays a zombie for ever, which `kill -0` still sees\nalive() { local s; s=$(cat "/proc/$kid/stat" 2>/dev/null) || return 1; s=${s##*) }; [ "${s:0:1}" != Z ]; }\nwhile alive; do sleep 0.1; done\n' > "$T/standin/start.exe"
: > "$T/stk/wine-stack-x64.exe"; : > "$T/stk/wine-stack-x86.exe"
chmod +x "$T/standin/fake.exe" "$T/standin/start.exe" "$T/stk/"*
export STUB_STANDIN="$T/standin/fake.exe" STUB_START="$T/standin/start.exe" STUB_KIDFILE="$T/standin/kid"
cap32() {   # cap32 <mode> <exe> <args...> : the watchdog on the stub (1 s / 1 s) with the stack helper dir $T/stk, until saved or 6 s
    JNEXT_WINE_STALL_AFTER_S=1 JNEXT_WINE_STALL_FLAT_S=1 JNEXT_WINE_STACK_DIR=${CAP32_STK:-$T/stk} WD_EXE=$2 WD_ARGS="${*:3}" wd_start "$T/cap" "$1"
}
cap32 p86 "$T/pe86/fake.exe" busy
sleep 3.5
n=$(cap_n)
wd_end TERM
check "HS-182a" "32-bit exe: a BUSY exe behind a flat start.exe is never captured (the watchdog measures the exe, not start.exe); TERM ends start.exe (rc 143)" 143 $cap_rc "$cap_out"$'\n'"files=$n" "files=0"
rm -f "$T/hl86"
STUB_HELPER_LOG="$T/hl86" cap32 p86 "$T/pe86/fake.exe" stall tgt86
wd_saved 'state saved to' 15 || true
cap86=$(cat "$(cap_file | head -1)" 2>/dev/null || true)
n=$(cap_n)
wd_end TERM
thr=$(sed -n '/^== target threads/,/^$/p' <<<"$cap86")
tgtl=$(grep -m1 '^target:' <<<"$cap86" || true)
check "HS-182b" "32-bit exe: a stalled exe is captured ONCE; its target threads are the exe's (fake.exe), not start.exe's, and the target line says it was re-run through start.exe" 0 $([[ $n -eq 1 && $thr != *start.exe* ]] && echo 0 || echo 1) \
    "files=$n"$'\n'"$thr"$'\n'"$tgtl" "files=1" " fake.exe " "re-run in its own process" "(comm start.exe)"
# the helper names THIS runner's exe: a decoy from another runner (other marker, started first, same exe name)
( unset JNEXT_WINE_CAPTURE_DIR; export STUB_LIFE=60 WINEPREFIX="$T/wp" JNEXT_WINE_BIN="$wstub" STUB_KIDFILE="$T/standin/kid-d"
  exec perl -e '$SIG{INT} = "DEFAULT"; exec @ARGV' bash "$PROJECT_DIR/test/wine-run.sh" --jnext "$T/pe86/fake.exe" p86 stall decoy86 ) > "$T/dec86.out" 2>&1 &
dec86=$!
for _ in $(seq 1 100); do grep -q ready "$T/dec86.out" 2>/dev/null && break; sleep 0.1; done
STUB_KIDFILE="$T/standin/kid-t" STUB_HELPER_LOG="$T/hl86c" cap32 p86 "$T/pe86/fake.exe" stall tgt86
wd_saved 'state saved to' 15 || true
capc=$(cat "$(cap_file | head -1)" 2>/dev/null || true)
kid_t=$(cat "$T/standin/kid-t" 2>/dev/null || true)
wd_end TERM
kill "$dec86" 2>/dev/null; wait "$dec86" 2>/dev/null || true; pkill -KILL -f -- "$T/standin/" 2>/dev/null || true
cl=$(grep '^command line:' <<<"$capc" || true)
tgtp=$(grep -m1 '^target:' <<<"$capc" || true)
check "HS-182c" "the capture names THIS runner's exe by its marker, among two of the same name: its target line carries the target's pid ($kid_t) and the helper's command line is the target's (tgt86), never the decoy's (decoy86, started first)" 0 \
    $([[ $cl == *tgt86* && $cl != *decoy86* && -n $kid_t && $tgtp == *"(pid $kid_t)"* ]] && echo 0 || echo 1) "$capc" "tgt86" "Backtrace:" "(pid $kid_t)"
rm -f "$T/hl64" "$T/hl86d"
STUB_HELPER_LOG="$T/hl64" cap32 p64 "$T/pe64/fake.exe" stall x64
wd_saved 'state saved to' 15 || true
wd_end TERM
STUB_HELPER_LOG="$T/hl86d" cap32 p86 "$T/pe86/fake.exe" stall x86
wd_saved 'state saved to' 15 || true
wd_end TERM
check "HS-182d" "the helper follows the exe's PE machine: a 0x8664 exe runs wine-stack-x64.exe, a 0x14c exe runs wine-stack-x86.exe" 0 $([[ "$(cat "$T/hl64" 2>/dev/null)" == wine-stack-x64.exe && "$(cat "$T/hl86d" 2>/dev/null)" == wine-stack-x86.exe ]] && echo 0 || echo 1) \
    "x64 run: $(cat "$T/hl64" 2>/dev/null) / x86 run: $(cat "$T/hl86d" 2>/dev/null)" "wine-stack-x64.exe" "wine-stack-x86.exe"
CAP32_STK="$T/nostk" cap32 p64 "$T/pe64/fake.exe" stall nohelper
wd_saved 'state saved to' 15 || true
capn=$(cat "$(cap_file | head -1)" 2>/dev/null || true)
wd_end TERM
cap32 p64 "$T/fake.exe" stall nomachine
wd_saved 'state saved to' 15 || true
capm=$(cat "$(cap_file | head -1)" 2>/dev/null || true)
wd_end TERM
nb=$(grep -c '^Backtrace:' <<<"$capn"$'\n'"$capm" || true)
check "HS-182e" "a missing helper or an exe that is not a PE of a known machine: the capture says 'no stack helper for ...' and holds no Backtrace" 0 $((nb == 0 ? 0 : 1)) \
    "$capn"$'\n'"$capm" "no stack helper for x64" "no stack helper for none"
JNEXT_WINE_STALL_AFTER_S=999 WD_EXE="$T/pe86/fake.exe" WD_ARGS=int wd_start - p86
wd_end INT
check "HS-182f" "INT reaches a 32-bit exe through start.exe (which ignores it): the stand-in's own handler runs at once (ms=$cap_ms < 1000)" 0 $(( cap_ms < 1000 ? 0 : 1 )) "$cap_out"$'\n'"ms=$cap_ms" "got-int"
JNEXT_WINE_DBG_BOUND_S=1 STUB_HELPER_HANG=1 cap32 p64 "$T/pe64/fake.exe" stall hang
wd_saved 'state saved to' 15 || true
caph=$(cat "$(cap_file | head -1)" 2>/dev/null || true)
wd_end TERM
check "HS-182j" "a helper that never answers is cut by its own bound and the file says so" 0 0 "$caph" "wine-stack: no answer within 1s"

# the driver: exports the capture dir, reports captures and the prefix line, never changes a verdict
cp "$PLT/scripts/adm-a-func.sh" "$T/adm-a.good"
printf 'if want adm-a-func; then begin_func adm-a-func; mkdir -p "$JNEXT_WINE_CAPTURE_DIR"; printf "== header\\nx\\n\\n== target threads (tid comm)\\n7 stub-thread-line\\n\\n== winedbg\\n" > "$JNEXT_WINE_CAPTURE_DIR/wine-stall-x.txt"; pass_row; fi\n' > "$PLT/scripts/adm-a-func.sh"
plw_serve "\"$T/explorer.exe\" 600 </dev/null >/dev/null 2>&1 & echo \$! | tee \"$T/expl.pid\""
rm -rf "$PL/build/regression-artifacts"
out=$(plw_run); rc=$?
kill "$(cat "$T/expl.pid")" 2>/dev/null || true
check "HS-98h" "a capture a row leaves in \$JNEXT_WINE_CAPTURE_DIR is listed with its threads, and the verdict stays green (GH #383)" 0 $rc "$out" \
    "wine stall captures (GH #383): 1" "wine-stall-x.txt" "stub-thread-line"
printf 'if want adm-a-func; then begin_func adm-a-func; mkdir -p "$JNEXT_WINE_CAPTURE_DIR"; pass_row; fi\n' > "$PLT/scripts/adm-a-func.sh"
plw_serve "\"$T/explorer.exe\" 600 </dev/null >/dev/null 2>&1 & echo \$! | tee \"$T/expl.pid\""
rm -rf "$PL/build/regression-artifacts"
out=$(plw_run); rc=$?
kill "$(cat "$T/expl.pid")" 2>/dev/null || true
left=$(find "$PL/build/regression-artifacts/wine-stall" -mindepth 1 2>/dev/null | wc -l)
n=$(grep -c 'wine stall captures' <<<"$out" || true)
check "HS-98i" "a run with no capture prints the prefix line, no captures line, and leaves no empty per-run dir" 0 $rc "$out"$'\n'"left=$left caps=$n" \
    "wine prefix at the end:" "left=0 caps=0"
# F3: a capture that cannot name a blocked call is a harness fault, not a quiet pass. The stub
# runner's --jnext arm (PLW_SC_PASS) plays the decoy and the target; PLW_V picks what it gets wrong.
sc_serve="\"$T/explorer.exe\" 600 </dev/null >/dev/null 2>&1 & echo \$! | tee \"$T/expl.pid\""
sc_one() {   # sc_one <variant> [VAR=value...]: prints the run's output, then "rc=<n>"
    local v=$1 o r; shift
    plw_serve "$sc_serve"
    o=$( export PLW_V=$v; for kv in "$@"; do export "$kv"; done; plw_run ); r=$?
    kill "$(cat "$T/expl.pid")" 2>/dev/null || true
    printf '%s\nrc=%s\n' "$o" "$r"
}
out1=$(sc_one nobt); out2=$(sc_one refuse); out3=$(sc_one noread); out4=$(sc_one nofile); out5=$(sc_one two)
rcs=0; for o in "$out1" "$out2" "$out3" "$out4" "$out5"; do [[ "$o" == *$'\nrc=2' ]] || rcs=1; done
check "HS-99m" "a self-check capture with no backtrace, with only winedbg's refusal, with a backtrace that names no read, no capture at all, or two captures is a harness fault (exit 2) naming GH #383" 0 $rcs \
    "$out1"$'\n'"$out2"$'\n'"$out3"$'\n'"$out4"$'\n'"$out5" "HARNESS FAULT" "cannot name a blocked call (GH #383)" "the capture holds no Backtrace:" \
    "winedbg refused" "no Backtrace: names ReadFile or ReadConsole" "0 capture files" "2 capture files" "selfcheck-fault"
# GH #487 (F1, F4, F3 of the 32-bit analysis): the self-check refuses a capture of the wrong process or one that harmed its target
out1=$(sc_one start PLW_TCOMM=start.exe)
check "HS-182g" "the self-check refuses (exit 2, GH #383 message) a capture whose target threads are wine's start.exe, not the exe" 0 $([[ "$out1" == *$'\nrc=2' ]] && echo 0 || echo 1) \
    "$out1" "HARNESS FAULT" "cannot name a blocked call (GH #383)" "not the exe's (jnext.exe), but wine's launcher"
out1=$(sc_one decoycmd PLW_CMD=128k)
check "HS-182h" "...a capture whose command line is the decoy's (--machine 128k), not the target's" 0 $([[ "$out1" == *$'\nrc=2' ]] && echo 0 || echo 1) \
    "$out1" "HARNESS FAULT" "the capture is not of the target"
out1=$(sc_one dead); out2=$(sc_one rc0); out3=$(sc_one unclean)
rcs=0; for o in "$out1" "$out2" "$out3"; do [[ "$o" == *$'\nrc=2' ]] || rcs=1; done
check "HS-182i" "...and a target that did not survive the capture (it died, or ended with status 0, or crashed) is a harness fault saying it was killed or wedged" 0 $rcs \
    "$out1"$'\n'"$out2"$'\n'"$out3" "HARNESS FAULT" "the capture killed or wedged its target or the decoy" "the target ended with status 5" "the target ended with status 0" "did not both decline cleanly"
out1=$(sc_one ok); n=$(grep -c 'wine stall captures' <<<"$out1" || true)
check "HS-99l" "the once-per-run self-check passes on a capture with a ReadFile frame (decoy picked past, both survive), says so, and its capture is not counted among the run's stall captures" 0 $([[ "$out1" == *$'\nrc=0' ]] && echo 0 || echo 1) "$out1"$'\n'"caps=$n" \
    "wine stall capture self-check passed" "target picked among 2, both survived" "caps=0"
# GH #487 (review 4, H1): the decoy is what makes the identity check discriminate, so it is pinned: the stub's
# 128k arm records that it ran, a passing self-check requires that record, a decoy that never reaches its
# prompt is a harness fault, and "among 2" is printed only when the decoy check passed.
rm -f "$T/decoy.mark"
out1=$(sc_one ok PLW_DECOY_MARK="$T/decoy.mark")
check "HS-183a" "a passing self-check ran the decoy (the stub's --machine 128k arm left its record exactly once) and says 'picked among 2'" 0 $([[ "$out1" == *$'\nrc=0' && "$(cat "$T/decoy.mark" 2>/dev/null)" == ran ]] && echo 0 || echo 1) \
    "$out1"$'\n'"mark=$(cat "$T/decoy.mark" 2>/dev/null)" "target picked among 2, both survived" "mark=ran"
out1=$(sc_one nodecoy)
check "HS-183b" "a decoy that never reaches its SD-card prompt is a harness fault naming it (no self-check without a decoy), and the success line is not printed" 0 $([[ "$out1" == *$'\nrc=2' && "$out1" != *"self-check passed"* ]] && echo 0 || echo 1) \
    "$out1" "HARNESS FAULT" "the decoy jnext.exe never reached its SD-card prompt"
# The test-only overrides never reach a real row, even when a developer has them exported
printf 'if want adm-a-func; then begin_func adm-a-func; echo "env=${JNEXT_WINE_STALL_AFTER_S-unset}/${JNEXT_WINE_STALL_FLAT_S-unset}/${JNEXT_WINE_STALL_POLL_S-unset}/${JNEXT_WINE_DBG_BOUND_S-unset}" > "%s/rowenv"; pass_row; fi\n' "$T" > "$PLT/scripts/adm-a-func.sh"
plw_serve "\"$T/explorer.exe\" 600 </dev/null >/dev/null 2>&1 & echo \$! | tee \"$T/expl.pid\""
rm -f "$T/rowenv"
out=$(JNEXT_WINE_STALL_AFTER_S=7 JNEXT_WINE_STALL_FLAT_S=8 JNEXT_WINE_STALL_POLL_S=9 JNEXT_WINE_DBG_BOUND_S=10 plw_run); rc=$?
kill "$(cat "$T/expl.pid")" 2>/dev/null || true
check "HS-99t" "the test-only watchdog and winedbg overrides a developer has exported never reach the rows (GH #383)" 0 $rc "$out"$'\n'"$(cat "$T/rowenv" 2>/dev/null)" "env=unset/unset/unset/unset"
cp "$T/adm-a.good" "$PLT/scripts/adm-a-func.sh"

# ---- a run's cleanup never removes the shared ~/.jnext/runs (GH #460) ----
# Every run used to prune the (empty) $HOME/.jnext/runs when it ended. That rmdir could land
# between a concurrent run's `mkdir -p`/`mktemp -d` creating the parent and creating its leaf,
# which then failed with ENOENT: the unit harness fell back to the shared master (a warning,
# green), the regression harness gave a spurious sdcard-provision FAIL (measured: 6 in 4290 and
# 2 in 4284 attempts under two concurrent loops). The cause is removed rather than retried
# around: only a run's OWN directory is removed, and the parent stays, so no create under it can
# lose at any site. Pinned for both harnesses, with another run's directory in the parent and
# with the parent empty (HS-69o reads `ls -A`, so an empty runs/ counts as clean there too).
# Oracle: the harness contract (an isolated clone per run, GH #75; no run disturbs another).
RUNSFIX="$T/runsfix"
runs_probe() {   # runs_probe <unit|regr> <other|empty> -- after one run: own dir, parent, other run's dir
    local who=$1 mode=$2 h="$RUNSFIX/$1-$2"
    rm -rf "$h"; mkdir -p "$h/.jnext/sdcard/test-suite/sdcard"
    printf card > "$h/.jnext/sdcard/test-suite/sdcard/jnext-sdcard.img"
    if [[ $who == unit ]]; then
        cache ON ON linux
        stub good_test 10 0; register good_test; manifest "good_test 10"
        if [[ $mode == other ]]; then mkdir -p "$h/.jnext/runs/other-live-run"; : > "$h/.jnext/runs/other-live-run/payload.img"; fi
        ( unset JNEXT_TEST_SD_IMAGE; export HOME="$h"; run_harness ) > "$h.out" 2>&1 || true
    else
        HOME="$h" OTHER_MODE="$mode" timeout --kill-after=3s 40s bash -c \
            "set -euo pipefail
             source '$PROJECT_DIR/test/00regression/test-functions.inc'
             if [[ \$OTHER_MODE == other ]]; then mkdir -p \"\$HOME/.jnext/runs/other-live-run\"; : > \"\$HOME/.jnext/runs/other-live-run/payload.img\"; fi
             [[ -d \"\$RUN_DIR\" ]] && echo own-existed=y
             regression_cleanup" > "$h.out" 2>&1 || true
    fi
    local own parent other
    own=$(find "$h/.jnext/runs" -mindepth 1 -maxdepth 1 -not -name other-live-run 2>/dev/null | wc -l)
    [[ -d "$h/.jnext/runs" ]] && parent=kept || parent=gone
    [[ -e "$h/.jnext/runs/other-live-run/payload.img" ]] && other=intact || other=none
    echo "own-left=$own parent=$parent other=$other ran=$(grep -c "clone for this run\|own-existed=y" "$h.out")"
}
out=$(runs_probe unit other)
check "HS-164a" "the unit harness's cleanup removes its own run directory and leaves the shared runs/ parent, with another run's directory in it, untouched (GH #460)" 0 0 "$out" \
    "own-left=0 parent=kept other=intact ran=1"
out=$(runs_probe unit empty)
check "HS-164b" "...and leaves an EMPTY runs/ parent in place (GH #460)" 0 0 "$out" "own-left=0 parent=kept other=none ran=1"
out=$(runs_probe regr other)
check "HS-164c" "the regression harness's cleanup removes its own run directory and leaves the shared runs/ parent, with another run's directory in it, untouched (GH #460)" 0 0 "$out" \
    "own-left=0 parent=kept other=intact ran=1"
out=$(runs_probe regr empty)
check "HS-164d" "...and leaves an EMPTY runs/ parent in place (GH #460)" 0 0 "$out" "own-left=0 parent=kept other=none ran=1"

# ---- a unit run that cannot make its private SD clone FAILS (owner, 2026-11-07) ----
# It used to warn and read the shared master, which every other run clones from, and stay
# green. Now it refuses (exit 2) naming the master, the clone and the cause. Two causes: the
# run directory cannot be created (runs/ is a plain file here) and the copy itself fails (a
# `cp` first on PATH that reports a full disk). Oracle: the regression harness's rule, which
# fails the run when its clone fails.
CLF="$T/clonefail"; rm -rf "$CLF"; mkdir -p "$CLF/home1/.jnext/sdcard/test-suite/sdcard" "$CLF/home2/.jnext/sdcard/test-suite/sdcard" "$CLF/shim"
printf card > "$CLF/home1/.jnext/sdcard/test-suite/sdcard/jnext-sdcard.img"; printf card > "$CLF/home2/.jnext/sdcard/test-suite/sdcard/jnext-sdcard.img"
: > "$CLF/home1/.jnext/runs"
printf '#!/usr/bin/env bash\necho "cp: error writing: No space left on device" >&2\nexit 1\n' > "$CLF/shim/cp"; chmod +x "$CLF/shim/cp"
cache ON ON linux; stub good_test 10 0; register good_test; manifest "good_test 10"
out=$( unset JNEXT_TEST_SD_IMAGE; export HOME="$CLF/home1"; run_harness ); rc=$?
check "HS-165a" "a unit run whose private SD clone cannot be created refuses to run, naming the master and the cause, and does not read the shared master (owner decision 2026-11-07)" 2 $rc "$out" \
    "REFUSES TO RUN" "Cannot make this run's private clone of the SD master" "master: $CLF/home1/.jnext/sdcard/test-suite/sdcard/jnext-sdcard.img" "cause:"
[[ "$out" != *"Total:"* ]] || { echo "  HS-165a: a suite ran after the clone failed"; fail=$((fail + 1)); }
out=$( unset JNEXT_TEST_SD_IMAGE; export HOME="$CLF/home2" PATH="$CLF/shim:$PATH"; run_harness ); rc=$?
check "HS-165b" "...and so does a copy that fails (cause: the cp error is shown), again with no suite run (owner decision 2026-11-07)" 2 $rc "$out" \
    "REFUSES TO RUN" "No space left on device"
[[ "$out" != *"Total:"* ]] || { echo "  HS-165b: a suite ran after the clone failed"; fail=$((fail + 1)); }

# ---- the self-test never reaches the real ~/.jnext (HS-167) ----
# The scratch $HOME exported at the top of this file is what keeps run-unit-tests.sh and
# regression_lib_init away from the real SD master and the real runs/ parent. Pinned from the
# real scripts, end to end: a unit run's suite sees its private clone under the scratch HOME,
# a regression library init puts RUN_DIR there. The real ~/.jnext is deliberately not read,
# not even listed: a clone made under the scratch HOME cannot be one made under the real one,
# and another agent's concurrent runs cannot disturb the row.
# Oracle: the harness contract (an isolated clone per run, GH #75) and the owner's rule of
# 2026-11-07 (a self-test never reads or clones the real master).
cache ON ON linux
stub sdhome_test 10 0 'echo "SDIMG=${JNEXT_TEST_SD_IMAGE:-unset}" >> "$T_SDHOME_OUT"'
register sdhome_test; manifest "sdhome_test 10"
rm -f "$T/sdhome.out"
out=$( unset JNEXT_TEST_SD_IMAGE; T_SDHOME_OUT="$T/sdhome.out" run_harness ); rc=$?
unit_img=$(sed -n 's/^SDIMG=//p' "$T/sdhome.out" 2>/dev/null | head -1)
regr_out=$(timeout --kill-after=3s 40s bash -c \
    "set -euo pipefail
     source '$PROJECT_DIR/test/00regression/test-functions.inc'
     echo \"RUN_DIR=\$RUN_DIR\"
     regression_cleanup" 2>&1 || true)
regr_dir=$(sed -n 's/.*RUN_DIR=//p' <<<"$regr_out" | head -1)
res="home=$([[ "$HOME" == "$T/home" ]] && echo scratch || echo REAL)"
res+=" unit=$([[ "$unit_img" == "$T/home/.jnext/runs/unit-"* ]] && echo scratch || echo "OTHER:$unit_img")"
res+=" regr=$([[ "$regr_dir" == "$T/home/.jnext/runs/"* ]] && echo scratch || echo "OTHER:$regr_dir")"
check "HS-167" "a self-test run clones the SD master only inside its scratch HOME: unit suite image and regression RUN_DIR (owner decision 2026-11-07)" 0 $rc "$res" \
    "home=scratch unit=scratch regr=scratch"

# ---- the scratch HOME carries the git config (HS-169) ----
# Oracle: CI run 42460116296: the checkout's owner differs from the runner's uid, git trusts it
# only through the global safe.directory of the real HOME, and the preflight lints (git
# ls-files) failed under the scratch HOME. Fixture: a fake home with a safe.directory entry;
# live: the scratch HOME must report the same safe.directory list as the original HOME.
cgf="$T/cgfix"; mkdir -p "$cgf/from/.config/git" "$cgf/to"
printf '[safe]\n\tdirectory = /selftest/marker-dir\n' > "$cgf/from/.gitconfig"
printf '[safe]\n\tdirectory = /selftest/marker-xdg\n' > "$cgf/from/.config/git/config"
carry_git_config "$cgf/from" "$cgf/to"
# git's own lookup (both the home file and the XDG one, as the ownership check reads them);
# --global would ignore the XDG file whenever ~/.gitconfig exists.
git_safe_dirs() {   # git_safe_dirs <home>
    (cd / && env -u XDG_CONFIG_HOME GIT_CONFIG_NOSYSTEM=1 HOME="$1" git config --get-all safe.directory 2>&1 | sort | tr "\n" " ")
}
res="fixture=$(git_safe_dirs "$cgf/to")"
res+=" live=$([[ "$(git_safe_dirs "$ORIG_HOME")" == "$(git_safe_dirs "$HOME")" ]] && echo same || echo DIFFERENT)"
check "HS-169" "the scratch HOME carries both git config files (~/.gitconfig and ~/.config/git/config, safe.directory), so the preflight lints work in a checkout owned by another uid (CI run 42460116296)" 0 0 "$res" \
    "fixture=/selftest/marker-dir /selftest/marker-xdg" "live=same"

# ---------------- the candidate-card seams (HS-171) ----------------
# JNEXT_REGRESSION_SD_STATE_DIR points the run's SD master at another jnext state dir and
# JNEXT_REGRESSION_SHOTS_DIR keeps a failing screenshot's actual PNG, so a candidate NextZXOS
# card can be evaluated without touching the shared master. Oracle: the harness contract
# (a seam run is never stamped and never regenerates references; neither path may sit inside
# the checkout; unset, nothing changes). A throwaway repository holds the REAL driver, library,
# scheduler, row runner, stamp script, the REAL 01-sdcard-provision.sh and screenshots.sh, with
# a fake jnext that records its JNEXT_CONFIG_DIR and writes the card + recipe sidecar there.
SQ="$T/seamrepo"; SQT="$SQ/test/00regression"
mkdir -p "$SQT/scripts" "$SQT/img" "$SQ/src/core" "$SQ/build/test" "$SQ/build/sdl-release" "$T/seamfix" "$T/seamstamps" "$T/seamstate" "$T/seamshots"
cp "$PROJECT_DIR/test/00regression/regression.sh" "$PROJECT_DIR/test/00regression/test-functions.inc" \
   "$PROJECT_DIR/test/00regression/parallel-rows.inc" "$PROJECT_DIR/test/00regression/row-runner.sh" "$SQT/"
cp "$PROJECT_DIR/test/00regression/scripts/01-sdcard-provision.sh" "$PROJECT_DIR/test/00regression/scripts/screenshots.sh" "$SQT/scripts/"
cp "$PROJECT_DIR/test/regression-stamp.sh" "$SQ/test/"
printf 'const char* const kFixedImageFileName = "jnext-sdcard.img";\nconst char* const kLegacyFixedImageFileName = "cspect-next-1gb-fixed.img";\nconst int kFixedImageRecipe = 2;\nconst char* const kDistroUrl =\n    "https://www.specnext.com/distro/26.11/sn-emulator-26.11.zip";\n' > "$SQ/src/core/sdcard_provisioner.cpp"
printf '# expect: 3\nshot-x 48k BOOT 5\nshot-bf 48k BOOT @bf:400 --delayed-keypress-frames @bf:400 space\nshot-lit 48k BOOT 400 --delayed-keypress-frames 400 space\n' > "$SQT/regression_tests.conf"
printf '# expect: 9\nok-func\nsdcard-provision-func\nbf-probe-func\nbfjds-func\nbfjds-bad-func\nbfkeys-func\nbfneg-func\nclone-probe-func\nclone-copy-func\n' > "$SQT/functional_tests.conf"
printf 'if want bfneg-func; then begin_func bfneg-func; v=$(bf 150); pass_row " (bf=$v)"; fi\n' > "$SQT/scripts/bfneg-func.sh"
printf 'if want bfkeys-func; then begin_func bfkeys-func; bf_keys 400 space 470 down; pass_row " (keys=${BF_KEYS[*]})"; fi\n' > "$SQT/scripts/bfkeys-func.sh"
cp "$PROJECT_DIR/test/00regression/boot-commit-probe.jds" "$SQT/"
printf 'if want clone-probe-func; then begin_func clone-probe-func; pass_row " (clone=$(cd "$RUN_DIR/sdcard" && for f in jnext-sdcard.img.distro jnext-sdcard.img.distro-declined; do [ -f "$f" ] && printf "%%s=%%s " "$f" "$(tr -d "\\n" < "$f")"; done))"; fi\n' > "$SQT/scripts/clone-probe-func.sh"
printf 'if want clone-copy-func; then begin_func clone-copy-func; mkdir -p "$TMP_DIR/c/sdcard"; cp "$RUN_DIR/sdcard/jnext-sdcard.img" "$TMP_DIR/c/sdcard/"; sd_card_sidecars "$RUN_DIR/sdcard/jnext-sdcard.img" "$TMP_DIR/c/sdcard/jnext-sdcard.img"; pass_row " (copy=$(cd "$TMP_DIR/c/sdcard" && for f in jnext-sdcard.img.distro jnext-sdcard.img.distro-declined; do [ -f "$f" ] && printf "%%s=%%s " "$f" "$(tr -d "\\n" < "$f")"; done))"; fi\n' > "$SQT/scripts/clone-copy-func.sh"
printf 'if want bf-probe-func; then begin_func bf-probe-func; v=$(bf 450 2); pass_row " (bf=$v)"; fi\n' > "$SQT/scripts/bf-probe-func.sh"
printf 'if want bfjds-func; then begin_func bfjds-func; printf "on frame {{bf 470}} then {{bf 100 2}}\\n" > "$TMP_DIR/t.jds.in"; bf_jds "$TMP_DIR/t.jds.in" "$TMP_DIR/t.jds"; pass_row " (jds=$(cat "$TMP_DIR/t.jds"))"; fi\n' > "$SQT/scripts/bfjds-func.sh"
printf 'if want bfjds-bad-func; then begin_func bfjds-bad-func; printf "on frame {{bf 470}} {{other 1}}\\n" > "$TMP_DIR/t.jds.in"; bf_jds "$TMP_DIR/t.jds.in" "$TMP_DIR/t.jds"; pass_row " (expanded)"; fi\n' > "$SQT/scripts/bfjds-bad-func.sh"
cp "$PROJECT_DIR/test/00regression/scripts/sdcard-provision-func.sh" "$SQT/scripts/"
printf 'if want ok-func; then begin_func ok-func; pass_row; fi\n' > "$SQT/scripts/ok-func.sh"
printf 'for lint_n in 1 2 3 4 5 6 7 8; do CURRENT_ROW="lint-$lint_n"; pass_row; done\n' > "$SQT/scripts/00-preflight-lint.sh"
printf '#!/bin/sh\nexit 0\n' > "$SQ/build/test/rewind_test"
chmod +x "$SQ/build/test/rewind_test"
cp "$SQ/build/test/rewind_test" "$SQ/build/sdl-release/jnext"
# the fake jnext: provisions a card + recipe in $JNEXT_CONFIG_DIR, logs that dir, and writes the
# screenshot it is asked for (shot-a.png) so the row compares it against its reference
# (the screenshot row itself needs ImageMagick: magick, else convert)
if command -v magick &>/dev/null; then seam_im=(magick); else seam_im=(convert); fi
"${seam_im[@]}" -size 4x4 xc:red "$T/shot-a.png" 2>/dev/null; "${seam_im[@]}" -size 4x4 xc:blue "$T/shot-b.png" 2>/dev/null
cat > "$T/seam-jnext" <<FAKE
#!/bin/sh
# the boot-ready probe (boot-commit-probe.jds): answer with FAKE_COMMIT (default 476, the default card's), or with nothing
case " \$* " in *boot-commit-probe*)
    # FAKE_BY_CARD: answer by the card the probe was started on (the seam card holds STAYS), as a real boot does
    if [ -n "\$FAKE_BY_CARD" ]; then
        if [ "\$(cat "\$JNEXT_CONFIG_DIR/sdcard/jnext-sdcard.img" 2>/dev/null)" = STAYS ]; then FAKE_COMMIT=649; else FAKE_COMMIT=476; fi
    fi
    [ -n "\$FAKE_PROBE_NONE" ] || echo "[jds F:\$FAKE_COMMIT C:1] BOOT-COMMIT FRAME=\${FAKE_COMMIT:-476} NR03=B3 [client 2]"
    exit 0 ;;
esac
echo "\$*" >> "$T/seam-argv.log"
echo "cfg=\$JNEXT_CONFIG_DIR url=\$JNEXT_SDCARD_DISTRO_URL" >> "$T/seam-jnext.log"
# a real jnext provisions only when asked to download/derive; the screenshot call must not touch the card dir
case " \$* " in *" --sdcard-download-confirm "*)
    mkdir -p "\$JNEXT_CONFIG_DIR/sdcard"
    [ -f "\$JNEXT_CONFIG_DIR/sdcard/jnext-sdcard.img" ] || printf card > "\$JNEXT_CONFIG_DIR/sdcard/jnext-sdcard.img"
    [ -f "\$JNEXT_CONFIG_DIR/sdcard/jnext-sdcard.img.recipe" ] || printf '2\n' > "\$JNEXT_CONFIG_DIR/sdcard/jnext-sdcard.img.recipe"
    [ -f "\$JNEXT_CONFIG_DIR/sdcard/jnext-sdcard.img.distro" ] || printf 'sn-emulator-26.11.zip\n' > "\$JNEXT_CONFIG_DIR/sdcard/jnext-sdcard.img.distro"
    ;;
esac
while [ \$# -gt 0 ]; do
    [ "\$1" = --delayed-screenshot ] && cp "$T/shot-a.png" "\$2"
    shift
done
exit 0
FAKE
chmod +x "$T/seam-jnext"
printf 'build/\n' > "$SQ/.gitignore"
git -C "$SQ" -c user.name=t -c user.email=t@t init -q >/dev/null 2>&1
git -C "$SQ" add -A >/dev/null 2>&1; git -C "$SQ" -c user.name=t -c user.email=t@t commit -qm fixture >/dev/null 2>&1
seam_run() {   # seam_run <VAR=value ...> -- <regression.sh args...>   (a fresh scratch HOME per call)
    local envs=()
    while [[ "$1" != -- ]]; do envs+=("$1"); shift; done; shift
    rm -rf "$T/seamfix"; mkdir -p "$T/seamfix"
    ( cd "$SQ" && env HOME="$T/seamfix" JNEXT="$T/seam-jnext" \
      JNEXT_REGRESSION_STAMP_DIR="$T/seamstamps" JNEXT_REGRESSION_LOCK_FILE="$T/seam.lock" \
      JNEXT_REGRESSION_LOCK_WAIT=6 JNEXT_REGRESSION_LOADAVG_FILE="$T/loadavg-idle" \
      JNEXT_REGRESSION_NPROC=12 JNEXT_REGRESSION_HEARTBEAT=0 JNEXT_TEST_JOBS=1 "${envs[@]}" \
      timeout --kill-after=5s 120s bash "$SQT/regression.sh" "$@" 2>&1 )
}
out=$(seam_run JNEXT_REGRESSION_SD_STATE_DIR="$T/seamstate" JNEXT_REGRESSION_STAMP=1 -- shot-x); rc=$?
check "HS-171a" "a candidate-card run that asks for a stamp is a harness fault naming the variable" 2 $rc "$out" \
    "HARNESS FAULT" "JNEXT_REGRESSION_SD_STATE_DIR" "never stamped"
out=$(seam_run JNEXT_REGRESSION_SD_STATE_DIR="$T/seamstate" -- --update shot-x); rc=$?
check "HS-171b" "a candidate-card run with --update is a harness fault naming the variable" 2 $rc "$out" \
    "HARNESS FAULT" "JNEXT_REGRESSION_SD_STATE_DIR" "--update"
out=$(seam_run JNEXT_REGRESSION_SD_STATE_DIR=rel/state -- shot-x); rc=$?
check "HS-171c" "a relative candidate-card path is a harness fault naming the variable" 2 $rc "$out" \
    "HARNESS FAULT" "JNEXT_REGRESSION_SD_STATE_DIR" "absolute"
out=$(seam_run JNEXT_REGRESSION_SD_STATE_DIR="$SQ/state" -- shot-x); rc=$?
check "HS-171d" "a candidate-card path inside the checkout is a harness fault naming the variable" 2 $rc "$out" \
    "HARNESS FAULT" "JNEXT_REGRESSION_SD_STATE_DIR" "inside the checkout"
out=$(seam_run JNEXT_REGRESSION_SHOTS_DIR=rel/shots -- shot-x); rc=$?
check "HS-171e" "a relative kept-screenshot path is a harness fault naming the variable" 2 $rc "$out" \
    "HARNESS FAULT" "JNEXT_REGRESSION_SHOTS_DIR" "absolute"
out=$(seam_run JNEXT_REGRESSION_SHOTS_DIR="$SQ/shots" -- shot-x); rc=$?
check "HS-171f" "a kept-screenshot path inside the checkout is a harness fault naming the variable" 2 $rc "$out" \
    "HARNESS FAULT" "JNEXT_REGRESSION_SHOTS_DIR" "inside the checkout"
# g: the REAL 01-sdcard-provision.sh derives into the seam dir, and the default HOME master is not made
cp "$T/shot-a.png" "$SQT/img/shot-x-reference.png"
rm -rf "$T/seamstate"; mkdir -p "$T/seamstate/sdcard"; : > "$T/seam-jnext.log"
# a candidate dir that can be derived: the raw and the sidecar that verifies it
printf RAW > "$T/seamstate/sdcard/cspect-next-1gb.img"
printf '%s  cspect-next-1gb.img\n' "$(printf RAW | sha256sum | cut -d' ' -f1)" > "$T/seamstate/sdcard/cspect-next-1gb.img.sha256"
out=$(seam_run JNEXT_REGRESSION_SD_STATE_DIR="$T/seamstate" -- shot-x); rc=$?
out+=" derived_in_seam=$([[ -f "$T/seamstate/sdcard/jnext-sdcard.img" ]] && echo yes || echo no)"
out+=" home_master=$([[ -e "$T/seamfix/.jnext/sdcard/test-suite/sdcard/jnext-sdcard.img" ]] && echo made || echo none)"
out+=" $(tr '\n' ' ' < "$T/seam-jnext.log")"
check "HS-171g" "with the seam set the sdcard-provision row derives the master in the seam dir (jnext ran with that JNEXT_CONFIG_DIR), names it, and the HOME master is not made" 0 $rc "$out" \
    "derived_in_seam=yes" "home_master=none" "cfg=$T/seamstate" "master in use $T/seamstate/sdcard/jnext-sdcard.img"
# h: a PASSING screenshot row keeps nothing, a FAILING one keeps its actual PNG
rm -rf "$T/seamshots"   # not created here: the driver must make the directory itself
out=$(seam_run JNEXT_REGRESSION_SHOTS_DIR="$T/seamshots" -- shot-x); rc=$?
out+=" kept_on_pass=$(find "$T/seamshots" -type f | wc -l)"
cp "$T/shot-b.png" "$SQT/img/shot-x-reference.png"
out+=" $(seam_run JNEXT_REGRESSION_SHOTS_DIR="$T/seamshots" -- shot-x | tr '\n' ' ')"
out+=" kept_on_fail=$(find "$T/seamshots" -type f -name 'shot-x.png' | wc -l)"
out+=" same_bytes=$(cmp -s "$T/seamshots/shot-x.png" "$T/shot-a.png" && echo yes || echo no)"
check "HS-171h" "with the kept-screenshot seam set, a passing screenshot row leaves nothing and a failing one leaves its actual PNG (the bytes the emulator wrote)" 0 $rc "$out" \
    "kept_on_pass=0" "kept_on_fail=1" "same_bytes=yes"

# i..l: the candidate card is never deleted and nothing is downloaded. Fake jnext calls are
# logged (cfg= and url=), so "no call" and "offline" are observed, not assumed.
cp "$T/shot-a.png" "$SQT/img/shot-x-reference.png"
seam_state() {   # seam_state <dir> -- a fresh candidate dir
    rm -rf "$1"; mkdir -p "$1/sdcard"; : > "$T/seam-jnext.log"
}
seam_state "$T/seam-i"; printf STAYS > "$T/seam-i/sdcard/jnext-sdcard.img"; printf '2\n' > "$T/seam-i/sdcard/jnext-sdcard.img.recipe"
out=$(seam_run JNEXT_REGRESSION_SD_STATE_DIR="$T/seam-i" -- shot-x); rc=$?
out+=" calls=$(grep -c "cfg=$T/seam-i " "$T/seam-jnext.log" || true) card=$(cat "$T/seam-i/sdcard/jnext-sdcard.img") witness=$([[ -s "$T/seam-i/sdcard/jnext-sdcard.img.sha256" ]] && echo yes || echo no)"
check "HS-171i" "a candidate card with no raw and no witness is used as it is and witnessed: no jnext call, the card kept" 0 $rc "$out" \
    "candidate card used as it is" "calls=0" "card=STAYS" "witness=yes"
seam_state "$T/seam-j"
out=$(seam_run JNEXT_REGRESSION_SD_STATE_DIR="$T/seam-j" -- shot-x); rc=$?
out+=" calls=$(grep -c "cfg=$T/seam-j " "$T/seam-jnext.log" || true)"
check "HS-171j" "a candidate dir with no card and no verified raw FAILS the row saying so, and runs no jnext to derive or download (nothing is downloaded)" 1 $rc "$out" \
    "no card in the seam dir and no raw whose sidecar verifies" "calls=0"
seam_state "$T/seam-k"; printf DRIFT > "$T/seam-k/sdcard/jnext-sdcard.img"; printf 'deadbeef  jnext-sdcard.img\n' > "$T/seam-k/sdcard/jnext-sdcard.img.sha256"
out=$(seam_run JNEXT_REGRESSION_SD_STATE_DIR="$T/seam-k" -- shot-x); rc=$?
out+=" calls=$(grep -c "cfg=$T/seam-k " "$T/seam-jnext.log" || true) card=$(cat "$T/seam-k/sdcard/jnext-sdcard.img")"
check "HS-171k" "a candidate card that drifted from its witness, with no verified raw, FAILS the row and is NOT deleted or re-derived" 1 $rc "$out" \
    "drifted from its witness" "calls=0" "card=DRIFT"
seam_state "$T/seam-l"; printf RAW > "$T/seam-l/sdcard/cspect-next-1gb.img"
printf '%s  cspect-next-1gb.img\n' "$(printf RAW | sha256sum | cut -d' ' -f1)" > "$T/seam-l/sdcard/cspect-next-1gb.img.sha256"
out=$(seam_run JNEXT_REGRESSION_SD_STATE_DIR="$T/seam-l" -- shot-x); rc=$?
out+=" $(tr '\n' ' ' < "$T/seam-jnext.log") card=$([[ -f "$T/seam-l/sdcard/jnext-sdcard.img" ]] && echo made || echo none)"
check "HS-171l" "a candidate dir holding a raw whose sidecar verifies is re-derived from it, in the seam dir, with a download address that cannot be fetched" 0 $rc "$out" \
    "cfg=$T/seam-l url=file:///nonexistent-candidate-card-never-download" "card=made"
seam_state "$T/seam-l2"; printf RAW > "$T/seam-l2/sdcard/cspect-next-1gb.img"
printf '%s  cspect-next-1gb.img\n' "$(printf RAW | sha256sum | cut -d' ' -f1)" > "$T/seam-l2/sdcard/cspect-next-1gb.img.sha256"
printf 'sn-emulator-26.11.zip\n' > "$T/seam-l2/sdcard/cspect-next-1gb.img.distro"
out=$(seam_run JNEXT_REGRESSION_SD_STATE_DIR="$T/seam-l2" -- shot-x); rc=$?
out+=" $(tr '\n' ' ' < "$T/seam-jnext.log")"
check "HS-174a" "the offline derive's address ends in the raw's own distribution name (its .distro sidecar), so jnext accepts the raw the harness verified" 0 $rc "$out" \
    "cfg=$T/seam-l2 url=file:///nonexistent-candidate-card-never-download/sn-emulator-26.11.zip"
seam_state "$T/seam-l3"; printf RAW > "$T/seam-l3/sdcard/cspect-next-1gb.img"
printf '%s  cspect-next-1gb.img\n' "$(printf RAW | sha256sum | cut -d' ' -f1)" > "$T/seam-l3/sdcard/cspect-next-1gb.img.sha256"
printf 'x/../y.zip\n' > "$T/seam-l3/sdcard/cspect-next-1gb.img.distro"
out=$(seam_run JNEXT_REGRESSION_SD_STATE_DIR="$T/seam-l3" -- shot-x); rc=$?
out+=" calls=$(grep -c "cfg=$T/seam-l3 " "$T/seam-jnext.log" || true)"
check "HS-174b" "a raw whose .distro is not a plain file name is not a verified raw: no card and no raw to trust FAILS the row, and no jnext is run" 1 $rc "$out" \
    "no card in the seam dir and no raw whose sidecar verifies" "calls=0"
seam_state "$T/seam-l4"; printf RAW > "$T/seam-l4/sdcard/cspect-next-1gb.img"
printf '%s  cspect-next-1gb.img\n' "$(printf RAW | sha256sum | cut -d' ' -f1)" > "$T/seam-l4/sdcard/cspect-next-1gb.img.sha256"
out=$(seam_run JNEXT_REGRESSION_SD_STATE_DIR="$T/seam-l4" -- shot-x); rc=$?
out+=" $(tr '\n' ' ' < "$T/seam-jnext.log")"
check "HS-174c" "a raw with no .distro sidecar is the legacy distribution: the offline derive's address ends in sn-emulator-24.11.zip" 0 $rc "$out" \
    "cfg=$T/seam-l4 url=file:///nonexistent-candidate-card-never-download/sn-emulator-24.11.zip"
# m..p: a '..' component, and '//' or '/./' in front of the checkout prefix, are refused
out=$(seam_run JNEXT_REGRESSION_SD_STATE_DIR="$T/seamstate/../x" -- shot-x); rc=$?
check "HS-171m" "a '..' component in the candidate-card path is a harness fault naming the variable" 2 $rc "$out" \
    "HARNESS FAULT" "JNEXT_REGRESSION_SD_STATE_DIR" "'..' component"
out=$(seam_run JNEXT_REGRESSION_SHOTS_DIR="$T/x/../y" -- shot-x); rc=$?
check "HS-171n" "a '..' component in the kept-screenshot path is a harness fault naming the variable" 2 $rc "$out" \
    "HARNESS FAULT" "JNEXT_REGRESSION_SHOTS_DIR" "'..' component"
out=""; worst=2
for v in "$SQ//state" "/$SQ/state" "$SQ/./state" "$SQ/." "${SQ%/*}/./${SQ##*/}/state"; do
    o=$(seam_run JNEXT_REGRESSION_SD_STATE_DIR="$v" -- shot-x); r=$?
    [[ $r == 2 ]] || worst=$r
    out+="$o"$'\n'
done
out+="refused=$(grep -c 'inside the checkout' <<< "$out")"
check "HS-171o" "a doubled slash, a '/./' or a trailing '/.' does not hide the checkout prefix of the candidate-card path (5 spellings, all refused, one with the "/./" BEFORE the checkout prefix)" 2 $worst "$out" \
    "refused=5"
out=$(seam_run JNEXT_REGRESSION_SHOTS_DIR="$SQ//shots" -- shot-x); rc=$?
check "HS-171p" "a doubled slash does not hide the checkout prefix of the kept-screenshot path" 2 $rc "$out" \
    "HARNESS FAULT" "JNEXT_REGRESSION_SHOTS_DIR" "inside the checkout"
# s, t: the gate's two quiet guards (R2). s: a WITNESSED card whose recipe sidecar is absent or
# wrong, with no raw, is kept (a fix-sdcard-image.sh or minimal card): no jnext call, PASS. t: a raw
# whose sidecar does NOT match its sha is not a verified raw: next to a drifted card the row FAILS.
out=""; worst=0
for rc_variant in none 9; do
    seam_state "$T/seam-s"; printf STAYS > "$T/seam-s/sdcard/jnext-sdcard.img"
    printf '%s  jnext-sdcard.img\n' "$(printf STAYS | sha256sum | cut -d' ' -f1)" > "$T/seam-s/sdcard/jnext-sdcard.img.sha256"
    [[ "$rc_variant" == none ]] || printf '%s\n' "$rc_variant" > "$T/seam-s/sdcard/jnext-sdcard.img.recipe"
    o=$(seam_run JNEXT_REGRESSION_SD_STATE_DIR="$T/seam-s" -- shot-x); r=$?
    [[ $r == 0 ]] || worst=$r
    out+="$o recipe=$rc_variant calls=$(grep -c "cfg=$T/seam-s " "$T/seam-jnext.log" || true) card=$(cat "$T/seam-s/sdcard/jnext-sdcard.img")"$'\n'
done
check "HS-171s" "a witnessed candidate card whose recipe sidecar is absent or wrong, with no raw, is kept as it is: no jnext call, the row passes" 0 $worst "$out" \
    "candidate card unchanged since it was witnessed" "recipe=none calls=0 card=STAYS" "recipe=9 calls=0 card=STAYS"
seam_state "$T/seam-t"; printf DRIFT > "$T/seam-t/sdcard/jnext-sdcard.img"; printf 'deadbeef  jnext-sdcard.img\n' > "$T/seam-t/sdcard/jnext-sdcard.img.sha256"
printf RAWX > "$T/seam-t/sdcard/cspect-next-1gb.img"; printf '%s  cspect-next-1gb.img\n' "$(printf OTHER | sha256sum | cut -d' ' -f1)" > "$T/seam-t/sdcard/cspect-next-1gb.img.sha256"
out=$(seam_run JNEXT_REGRESSION_SD_STATE_DIR="$T/seam-t" -- shot-x); rc=$?
out+=" calls=$(grep -c "cfg=$T/seam-t " "$T/seam-jnext.log" || true) card=$(cat "$T/seam-t/sdcard/jnext-sdcard.img")"
check "HS-171t" "a raw whose sidecar does not match its sha is not a verified raw: next to a drifted card the row FAILS, the card is kept, no jnext call" 1 $rc "$out" \
    "no raw whose sidecar verifies" "calls=0" "card=DRIFT"

# HS-172: the boot-ready helper. The REAL driver, screenshots.sh, 01-sdcard-provision.sh and
# test-functions.inc run against the fake jnext, which answers the commit probe with FAKE_COMMIT
# and records every other argv. A candidate dir (seam) lets the commit be anywhere; the default
# master (a pristine card under the scratch HOME) must give BOOT_DEFAULT_COMMIT.
cp "$T/shot-a.png" "$SQT/img/shot-x-reference.png"; cp "$T/shot-a.png" "$SQT/img/shot-bf-reference.png"; cp "$T/shot-a.png" "$SQT/img/shot-lit-reference.png"
seam_state "$T/seam-bf"; printf STAYS > "$T/seam-bf/sdcard/jnext-sdcard.img"; printf '2\n' > "$T/seam-bf/sdcard/jnext-sdcard.img.recipe"
argv_of() {   # argv_of <name> -- the recorded jnext argv of the screenshot row <name>, path blanked
    grep -- "$1.png" "$T/seam-argv.log" | sed "s|[^ ]*$1.png|PNG|" | head -1
}
: > "$T/seam-argv.log"
out=$(seam_run JNEXT_REGRESSION_SD_STATE_DIR="$T/seam-bf" FAKE_COMMIT=649 -- shot-bf); rc=$?
out+=" argv=$(argv_of shot-bf)"
check "HS-172a" "@bf:400 in a screenshot row's frame field and in its --delayed-keypress-frames argument is expanded with the measured shift (commit 649, reference 472: 400 -> 577)" 0 $rc "$out" \
    "--delayed-screenshot-frames 577" "--delayed-keypress-frames 577 space"
: > "$T/seam-argv.log"
out=$(seam_run JNEXT_REGRESSION_SD_STATE_DIR="$T/seam-bf" FAKE_COMMIT=472 -- shot-bf shot-lit); rc=$?
a_bf=$(argv_of shot-bf); a_lit=$(argv_of shot-lit)
out+=" same=$([[ -n "$a_bf" && "$a_bf" == "$a_lit" ]] && echo yes || echo no) argv=$a_bf"
check "HS-172b" "with shift 0 (commit = the reference) the expanded row's argv is byte-identical to the literal row's" 0 $rc "$out" \
    "same=yes" "--delayed-screenshot-frames 400"
out=$(seam_run JNEXT_REGRESSION_SD_STATE_DIR="$T/seam-bf" FAKE_COMMIT=649 -- bf-probe-func); rc=$?
check "HS-172c" "bf N K adds K shifts: bf 450 2 with commit 649 (shift 177) is 804" 0 $rc "$out" "bf=804"
out=$(seam_run JNEXT_REGRESSION_SD_STATE_DIR="$T/seam-bf" FAKE_PROBE_NONE=1 -- bf-probe-func); rc=$?
check "HS-172d" "an unmeasurable shift (no BOOT-COMMIT line) is a harness fault (exit 2) for a row that needs it, never a literal pass-through" 2 $rc "$out" \
    "never committed a machine type within 1500 frames"
printf '# expect: 4\nshot-x 48k BOOT 5\nshot-bf 48k BOOT @bf:400 --delayed-keypress-frames @bf:400 space\nshot-lit 48k BOOT 400 --delayed-keypress-frames 400 space\nshot-bad 48k BOOT @bf:4x0\n' > "$SQT/regression_tests.conf"
cp "$T/shot-a.png" "$SQT/img/shot-bad-reference.png"
out=$(seam_run JNEXT_REGRESSION_SD_STATE_DIR="$T/seam-bf" FAKE_COMMIT=649 -- shot-bad); rc=$?
check "HS-172d2" "a malformed @bf:4x0 in a screenshot row is a harness fault (exit 2) naming it" 2 $rc "$out" \
    "not non-negative integers"
printf '# expect: 3\nshot-x 48k BOOT 5\nshot-bf 48k BOOT @bf:400 --delayed-keypress-frames @bf:400 space\nshot-lit 48k BOOT 400 --delayed-keypress-frames 400 space\n' > "$SQT/regression_tests.conf"
rm -f "$SQT/img/shot-bad-reference.png"
# e: the default master must commit at the pinned frame
def_run() {   # def_run <VAR=value ...> -- <regression.sh args...>: a pristine default master under a fresh HOME
    local envs=()
    while [[ "$1" != -- ]]; do envs+=("$1"); shift; done; shift
    if [[ -z "${DEF_KEEP:-}" ]]; then   # DEF_KEEP=1: the master a previous def_run left (and maybe changed)
        rm -rf "$T/deffix"; mkdir -p "$T/deffix/.jnext/sdcard/test-suite/sdcard"
        printf card > "$T/deffix/.jnext/sdcard/test-suite/sdcard/jnext-sdcard.img"
        printf '2\n' > "$T/deffix/.jnext/sdcard/test-suite/sdcard/jnext-sdcard.img.recipe"
        printf '%s\n' "${DEF_DISTRO:-sn-emulator-26.11.zip}" > "$T/deffix/.jnext/sdcard/test-suite/sdcard/jnext-sdcard.img.distro"
        printf '%s  jnext-sdcard.img\n' "$(printf card | sha256sum | cut -d' ' -f1)" > "$T/deffix/.jnext/sdcard/test-suite/sdcard/jnext-sdcard.img.sha256"
    fi
    ( cd "$SQ" && env HOME="$T/deffix" JNEXT="$T/seam-jnext" \
      JNEXT_REGRESSION_STAMP_DIR="$T/seamstamps" JNEXT_REGRESSION_LOCK_FILE="$T/seam.lock" \
      JNEXT_REGRESSION_LOCK_WAIT=6 JNEXT_REGRESSION_LOADAVG_FILE="$T/loadavg-idle" \
      JNEXT_REGRESSION_NPROC=12 JNEXT_REGRESSION_HEARTBEAT=0 JNEXT_TEST_JOBS=1 "${envs[@]}" \
      timeout --kill-after=5s 120s bash "$SQT/regression.sh" "$@" 2>&1 )
}
out=$(def_run FAKE_COMMIT=477 -- ok-func); rc=$?
check "HS-172e" "on the DEFAULT master a commit at frame 477 FAILS sdcard-provision, naming 477 and the pinned 476" 1 $rc "$out" \
    "commits the machine type at frame 477" "must commit at frame 476"
out=$(def_run FAKE_COMMIT=476 -- ok-func); rc=$?
check "HS-172e2" "the control: a commit at the pinned frame passes sdcard-provision on the default master and the row reports the shift" 0 $rc "$out" \
    "commits the machine type at frame 476 (reference 472): boot-relative frames shift by 4"
out=$(def_run FAKE_PROBE_NONE=1 -- ok-func); rc=$?
check "HS-172f" "a probe with no BOOT-COMMIT line FAILS sdcard-provision: the firmware never committed within 1500 frames" 1 $rc "$out" \
    "the firmware never committed a machine type within 1500 frames"
out=$(seam_run JNEXT_REGRESSION_SD_STATE_DIR="$T/seam-bf" FAKE_COMMIT=649 -- bfjds-func); rc=$?
out2=$(seam_run JNEXT_REGRESSION_SD_STATE_DIR="$T/seam-bf" FAKE_COMMIT=649 -- bfjds-bad-func); rc2=$?
check "HS-172g" "bf_jds expands {{bf 470}} (-> 647) and {{bf 100 2}} (-> 454), and refuses an output that still holds a {{ placeholder" 0 $rc "$out" \
    "jds=on frame 647 then 454"
check "HS-172g2" "...and a template with an unknown placeholder is a harness fault naming it" 2 $rc2 "$out2" \
    "an unexpanded placeholder is left"
out=$(seam_run JNEXT_REGRESSION_SD_STATE_DIR="$T/seam-bf" FAKE_COMMIT=649 -- bfkeys-func); rc=$?
check "HS-172h" "bf_keys builds the --delayed-keypress-frames arguments with every frame shifted (commit 649: 400 -> 577, 470 -> 647)" 0 $rc "$out" \
    "keys=--delayed-keypress-frames 577 space --delayed-keypress-frames 647 down"
out=$(BOOT_COMMIT_MEASURED=472 seam_run JNEXT_REGRESSION_SD_STATE_DIR="$T/seam-bf" FAKE_PROBE_NONE=1 -- bf-probe-func); rc=$?
check "HS-172i" "a boot anchor inherited from an enclosing run (BOOT_COMMIT_MEASURED in the environment) never hides an unmeasurable boot: the driver drops it and the row is still a harness fault" 2 $rc "$out" \
    "never committed a machine type within 1500 frames"
out=$(seam_run JNEXT_REGRESSION_SD_STATE_DIR="$T/seam-bf" FAKE_BY_CARD=1 -- ok-func); rc=$?
check "HS-172j" "the probe boots the RUN's card: a candidate (seam) run reports the candidate's commit (649, shift 177), not the default master's (476)" 0 $rc "$out" \
    "commits the machine type at frame 649 (reference 472): boot-relative frames shift by 177"
out=$(seam_run JNEXT_REGRESSION_SD_STATE_DIR="$T/seam-bf" FAKE_COMMIT=100 -- bfneg-func); rc=$?
check "HS-172k" "a frame that the shift would make negative (commit 100, shift -372, bf 150) is a harness fault naming it, never a negative or wrapped frame" 2 $rc "$out" \
    "gives a negative frame"
# HS-189: the WebAssembly build has no debugger, so its sdcard-provision row cannot run the commit probe.
# On the default card it takes BOOT_DEFAULT_COMMIT (the number the native run pins); on a candidate card
# (the seam) it FAILS instead of assuming it. The REAL 01-sdcard-provision.sh runs standalone with
# JNEXT_TARGET_OS=emscripten against the seam fixture's fake jnext; FAKE_PROBE_NONE=1 makes any probe
# call fail the row ("never committed"), so a pass proves none ran.
em_provision() {   # em_provision <VAR=value ...>
    rm -rf "$T/em-home"; mkdir -p "$T/em-home"
    ( cd "$SQ" && env HOME="$T/em-home" JNEXT="$T/seam-jnext" JNEXT_TARGET_OS=emscripten FAKE_PROBE_NONE=1 "$@" \
        timeout --kill-after=5s 60s bash "$SQT/scripts/01-sdcard-provision.sh" 2>&1 )
}
out=$(em_provision); rc=$?
check "HS-189a" "an emscripten sdcard-provision on the default card takes the pinned commit frame 476, runs no probe and passes" 0 $rc "$out" \
    "the boot anchor is the default card's pinned commit frame 476 (boot-relative frames shift by 4)" "Pass: 1"
out=$(em_provision JNEXT_REGRESSION_SD_STATE_DIR="$T/seam-bf"); rc=$?
check "HS-189b" "an emscripten sdcard-provision on a candidate card (the seam) FAILS saying its commit frame cannot be measured without a debugger, never assuming 476" 1 $rc "$out" \
    "cannot be measured without a debugger" "Fail: 1"

# HS-203c (GH #580): the REAL 01-sdcard-provision.sh, run standalone against a jnext that cannot derive the card,
# carries that jnext's own reason in its FAIL text, joined with ';' on one line (a row's text is one line).
printf '#!/bin/sh\necho "Download attempt 1 failed: MARKER-D (HTTP 503)" >&2\necho "error: SD-card image: download failed: MARKER-E" >&2\nexit 1\n' > "$T/hs203c-jnext"; chmod +x "$T/hs203c-jnext"
out=$(em_provision JNEXT="$T/hs203c-jnext" JNEXT_TARGET_OS=linux FAKE_PROBE_NONE=); rc=$?
rowtext=$(grep -F 'provisioning failed' <<<"$out")
check "HS-203c" "sdcard-provision FAILS with jnext's own reason (every failed attempt and the final error) in its row text, on one line, when the card cannot be derived (GH #580)" 1 $rc "$out" \
    "provisioning failed" "MARKER-D" "MARKER-E" "Fail: 1"
[[ "$rowtext" == *"MARKER-D"*";"*"MARKER-E"* && "$rowtext" != *"was not produced"$'\n'* ]] || { echo "  HS-203c: the reason is not joined with ';' on the row's own line"; fail=$((fail + 1)); }

# HS-175: the run's SD clone carries the master's distribution sidecar, and "do not ask again" for the
# default distribution when the master is another one, so a GUI row is never blocked by the upgrade offer.
seam_state "$T/seam-c1"; printf card > "$T/seam-c1/sdcard/jnext-sdcard.img"; printf '2\n' > "$T/seam-c1/sdcard/jnext-sdcard.img.recipe"
out=$(seam_run JNEXT_REGRESSION_SD_STATE_DIR="$T/seam-c1" -- clone-probe-func); rc=$?
check "HS-175a" "a candidate card with no .distro (a legacy 24.11 card) is cloned with a .distro-declined naming the default distribution and no .distro" 0 $rc "$out" \
    "clone=jnext-sdcard.img.distro-declined=sn-emulator-26.11.zip "
out=$(DEF_DISTRO=sn-emulator-26.11.zip def_run -- clone-probe-func); rc=$?
check "HS-175b" "a master that IS the default distribution is cloned with its .distro and NO declined sidecar (the control): the probe lists exactly one sidecar" 0 $rc "$out" \
    "(clone=jnext-sdcard.img.distro=sn-emulator-26.11.zip )"
seam_state "$T/seam-c3"; printf card > "$T/seam-c3/sdcard/jnext-sdcard.img"; printf '2\n' > "$T/seam-c3/sdcard/jnext-sdcard.img.recipe"
printf 'sn-emulator-24.11.zip\n' > "$T/seam-c3/sdcard/jnext-sdcard.img.distro"
out=$(seam_run JNEXT_REGRESSION_SD_STATE_DIR="$T/seam-c3" -- clone-probe-func); rc=$?
check "HS-175c" "a candidate card whose .distro names another distribution keeps it in the clone and gets the declined sidecar for the default one" 0 $rc "$out" \
    "clone=jnext-sdcard.img.distro=sn-emulator-24.11.zip jnext-sdcard.img.distro-declined=sn-emulator-26.11.zip "

out=$(seam_run JNEXT_REGRESSION_SD_STATE_DIR="$T/seam-c1" -- clone-copy-func); rc=$?
check "HS-175d" "a row that copies the clone into a config directory of its own (sd_card_sidecars) gets the .distro-declined too, so its GUI runs meet no upgrade offer" 0 $rc "$out" \
    "copy=jnext-sdcard.img.distro-declined=sn-emulator-26.11.zip "

# HS-177: the DEFAULT master is replaced when it was made from another distribution than the default, however
# healthy its witness and recipe (the state a tree that still defaulted to the previous distribution leaves).
out=$(DEF_DISTRO=sn-emulator-24.11.zip def_run -- ok-func); rc=$?
check "HS-177a" "a healthy default master made from another distribution (.distro 24.11) is re-derived and sdcard-provision names the reason" 0 $rc "$out" \
    "made from distribution sn-emulator-24.11.zip - re-derived from the default sn-emulator-26.11.zip"
out=$(DEF_KEEP=1 def_run -- ok-func); rc=$?
check "HS-177c" "...and the NEXT run on that master touches nothing: the derive left a master of the default distribution (the old .distro is dropped before it)" 0 $rc "$out" \
    "unchanged since it was derived"
out=$(def_run -- ok-func); rc=$?
check "HS-177b" "the control: a healthy default master of the default distribution is left alone" 0 $rc "$out" \
    "unchanged since it was derived"

# HS-178: a tree whose kDistroUrl cannot be read is a FAIL, never a master re-derived on every run.
cp "$SQ/src/core/sdcard_provisioner.cpp" "$T/sdprov.cpp.keep"
printf 'const char* const kFixedImageFileName = "jnext-sdcard.img";\nconst char* const kLegacyFixedImageFileName = "cspect-next-1gb-fixed.img";\nconst int kFixedImageRecipe = 2;\n' > "$SQ/src/core/sdcard_provisioner.cpp"
out=$(def_run -- ok-func); rc=$?
cp "$T/sdprov.cpp.keep" "$SQ/src/core/sdcard_provisioner.cpp"
check "HS-178" "sdcard-provision FAILS when kDistroUrl cannot be read from the provisioner source, naming it" 1 $rc "$out" \
    "cannot read kDistroUrl from src/core/sdcard_provisioner.cpp"

# HS-184: the clone without its distribution sidecars is never presented as usable. BSD sed (macOS) rejected
# sd_expected_distro's `p}`, so the clone got no sidecars and every Qt GUI row blocked on the upgrade offer
# (CI run 43653903261, GH #476). 184a..b: the preflight sed lint names that spelling; 184c..d: the provision row.
mkdir -p "$LSI_FIX/blk" "$LSI_FIX/blkok"
printf '%s\n' "n=\$(sed -n '/^const char\\* const kDistroUrl =\$/{n;s#.*/\\([^/\"]*\\)\";\$#\\1#p}' \"\$src\" 2>/dev/null)" > "$LSI_FIX/blk/row-func.sh"
{ printf '%s\n' "n=\$(sed -n '/^const char\\* const kDistroUrl =\$/{n;s#.*/\\([^/\"]*\\)\";\$#\\1#p;}' \"\$src\" 2>/dev/null)"
  printf '%s\n' 'sed -n "${first}p" f' "sed 's/a\\{2\\}/b/' f" "sed -n '/^menu_index() {/,/^}/p' f"; } > "$LSI_FIX/blkok/row-func.sh"
out=$(run_preflight_sed_i blk); rc=$?
check "HS-184a" "the pre-fix sd_expected_distro line (a sed block closed with p}) FAILS preflight row 7, naming the class" 1 $rc "$out" \
    "a sed block closed without ';', which BSD sed (macOS) rejects" "[sed block closed without ';']" "Fail: 1"
out=$(run_preflight_sed_i blkok); rc=$?
check "HS-184b" "the control: the fixed spelling p;} plus a \${var}p script, a brace in an s RE and a brace in an address RE PASS row 7" 0 $rc "$out" \
    "[lint-sed-i] scanned:" "Pass: 8"
cp "$SQ/src/core/sdcard_provisioner.cpp" "$T/sdprov.cpp.keep"
printf 'const char* const kFixedImageFileName = "jnext-sdcard.img";\nconst char* const kLegacyFixedImageFileName = "cspect-next-1gb-fixed.img";\nconst int kFixedImageRecipe = 2;\n' > "$SQ/src/core/sdcard_provisioner.cpp"
out=$(def_run -- ok-func); rc=$?
cp "$T/sdprov.cpp.keep" "$SQ/src/core/sdcard_provisioner.cpp"
check "HS-184c" "with kDistroUrl unreadable the provision row also says the run's card carries no distribution sidecars" 1 $rc "$out" \
    "carries no distribution sidecars"
out=$(def_run -- ok-func); rc=$?
check "HS-184d" "the control: a healthy default master passes and does NOT print the no-sidecars clause" 0 $([[ $rc -eq 0 && "$out" != *"carries no distribution sidecars"* ]]; echo $?) "$out" \
    "unchanged since it was derived" "run image"

# HS-176: tools/pgo-train.sh honours JNEXT_REGRESSION_SD_STATE_DIR like the suite, so a PGO build can train on
# a private card: with a stub instrumented jnext and a state directory holding no card, it looks for the card
# there, asks the (stub) jnext to provision into that directory, and never reads or creates anything under $HOME/.jnext.
PG="$T/pgo"; rm -rf "$PG"; mkdir -p "$PG/build" "$PG/home" "$PG/state" "$PG/prof"
printf 'CMAKE_CXX_COMPILER:FILEPATH=%s\n' "$(command -v g++ || command -v c++)" > "$PG/build/CMakeCache.txt"
printf '#!/bin/sh\necho "cfg=$JNEXT_CONFIG_DIR" >> "%s/stub.log"\nexit 0\n' "$PG" > "$PG/build/jnext"; chmod +x "$PG/build/jnext"
out=$(HOME="$PG/home" JNEXT_REGRESSION_SD_STATE_DIR="$PG/state" timeout --kill-after=5s 120s bash "$PROJECT_DIR/tools/pgo-train.sh" "$PG/build/jnext" "$PG/prof" 2>&1); rc=$?
out+=" $(cat "$PG/stub.log" 2>/dev/null | tr '\n' ' ') home_sdcard=$([[ -e "$PG/home/.jnext/sdcard/test-suite/sdcard/jnext-sdcard.img" ]] && echo made || echo none)"
check "HS-176" "pgo-train with JNEXT_REGRESSION_SD_STATE_DIR set looks for its card in that directory, provisions into it and touches no ~/.jnext/sdcard" 1 $rc "$out" \
    "no SD image at $PG/state/sdcard/jnext-sdcard.img" "cfg=$PG/state" "home_sdcard=none"

# HS-203b (GH #580): the non-native derive in pgo-train (a runner, macOS, a candidate card) discarded jnext's output too.
# With the seam set (the path HS-176 drives) and a stub jnext that fails with jnext's own error line, pgo-train exits 1,
# prints the reason, and leaves no log in TMPDIR.
PG3="$T/pgo3"; rm -rf "$PG3"; mkdir -p "$PG3/build" "$PG3/home" "$PG3/state" "$PG3/prof" "$PG3/tmp"
printf 'CMAKE_CXX_COMPILER:FILEPATH=%s\n' "$(command -v g++ || command -v c++)" > "$PG3/build/CMakeCache.txt"
printf '#!/bin/sh\necho "error: SD-card image: download failed: MARKER-C" >&2\nexit 1\n' > "$PG3/build/jnext"; chmod +x "$PG3/build/jnext"
out=$(HOME="$PG3/home" TMPDIR="$PG3/tmp" JNEXT_REGRESSION_SD_STATE_DIR="$PG3/state" timeout --kill-after=5s 120s bash "$PROJECT_DIR/tools/pgo-train.sh" "$PG3/build/jnext" "$PG3/prof" 2>&1); rc=$?
out+=" leftover=$(ls -A "$PG3/tmp" | wc -l)"
check "HS-203b" "pgo-train's non-native derive prints jnext's reason when it fails, not a (network?) guess, and leaves no log in TMPDIR (GH #580)" 1 $rc "$out" \
    "MARKER-C" "leftover=0"
[[ "$out" != *"(network?)"* ]] || { echo "  HS-203b: a (network?) guess reached the output"; fail=$((fail + 1)); }

# HS-199 (GH #555 review, S1 round 2): the default of the suites' state dir has ONE definition, and the two
# consumers that spelled it themselves are pinned with the seam UNSET (HS-176's sibling). a: pgo-train.sh in a
# scratch HOME that holds a sentinel USER card: its jnext is asked to provision into ~/.jnext/sdcard/test-suite
# and never into ~/.jnext, and the sentinel is untouched. b: minimal-card-test.sh looks for the raw distribution
# in test-suite/ (it names the path it misses), never at the user's path.
PG2="$T/pgo2"; rm -rf "$PG2"; mkdir -p "$PG2/build" "$PG2/home/.jnext/sdcard" "$PG2/prof"
printf 'CMAKE_CXX_COMPILER:FILEPATH=%s\n' "$(command -v g++ || command -v c++)" > "$PG2/build/CMakeCache.txt"
# The stub plays the instrumented jnext: asked to derive, it makes a test master ("TESTMASTER") with this
# tree's recipe and distribution (TSD_WANT, HS-195); run on a card, it logs that card's first bytes, so
# the log shows WHICH card pgo-train cloned for its training runs.
cat > "$PG2/build/jnext" <<STUB
#!/usr/bin/env bash
echo "cfg=\$JNEXT_CONFIG_DIR" >> "$PG2/stub.log"
case " \$* " in *" --sdcard-download-confirm "*)
    d="\$JNEXT_CONFIG_DIR/sdcard"; mkdir -p "\$d"
    printf 'TESTMASTER\n' > "\$d/jnext-sdcard.img"
    printf '%s\n' '${TSD_WANT%% *}' > "\$d/jnext-sdcard.img.recipe"
    printf '%s\n' '${TSD_WANT##* }' > "\$d/jnext-sdcard.img.distro" ;; esac
prev=""; for a in "\$@"; do [ "\$prev" = --sdcard ] && echo "sdcontent=\$(head -c 10 "\$a")" >> "$PG2/stub.log"; prev=\$a; done
exit 0
STUB
chmod +x "$PG2/build/jnext"
printf USER > "$PG2/home/.jnext/sdcard/jnext-sdcard.img"; chmod 0444 "$PG2/home/.jnext/sdcard/jnext-sdcard.img"
touch -d '2020-01-02 03:04:05' "$PG2/home/.jnext/sdcard/jnext-sdcard.img"
pg2_sig=$(stat -c '%s:%a:%Y' "$PG2/home/.jnext/sdcard/jnext-sdcard.img")
out=$(env -u JNEXT_REGRESSION_SD_STATE_DIR HOME="$PG2/home" timeout --kill-after=5s 120s bash "$PROJECT_DIR/tools/pgo-train.sh" "$PG2/build/jnext" "$PG2/prof" 2>&1); rc=$?
out+=" $(cat "$PG2/stub.log" 2>/dev/null | tr '\n' ' ') sentinel=$([[ "$(stat -c '%s:%a:%Y' "$PG2/home/.jnext/sdcard/jnext-sdcard.img")" == "$pg2_sig" && "$(cat "$PG2/home/.jnext/sdcard/jnext-sdcard.img")" == USER ]] && echo intact || echo CHANGED)"
check "HS-199a" "pgo-train with the seam UNSET provisions into ~/.jnext/sdcard/test-suite, trains on a clone of THAT master (never of the user card) and leaves the user card untouched (GH #555)" 1 $rc "$out" \
    "cfg=$PG2/home/.jnext/sdcard/test-suite " "sdcontent=TESTMASTER" "sentinel=intact"
[[ "$out" != *"cfg=$PG2/home/.jnext "* && "$out" != *"sdcontent=USER"* ]] || { echo "  HS-199a: pgo-train provisioned into, or trained on a clone of, the user's ~/.jnext card"; fail=$((fail + 1)); }
MC2="$T/mincard"; rm -rf "$MC2"; mkdir -p "$MC2/home/.jnext/sdcard"
printf RAW > "$MC2/home/.jnext/sdcard/cspect-next-1gb.img"
out=$(env -u JNEXT_REGRESSION_SD_STATE_DIR HOME="$MC2/home" MAKE_MINIMAL_CARD=/bin/true timeout --kill-after=5s 60s bash "$PROJECT_DIR/test/minimal-card-test.sh" 2>&1); rc=$?
check "HS-199b" "minimal-card-test.sh with the seam UNSET looks for the raw distribution in ~/.jnext/sdcard/test-suite/sdcard, not at the user's path (GH #555)" 1 $rc "$out" \
    "missing source image $MC2/home/.jnext/sdcard/test-suite/sdcard/cspect-next-1gb.img"

# HS-173: menu_index (test-functions.inc) finds a row's `default=` in the card's own menu file, counting
# as the firmware does (config.c:345-405). The menu files are synthetic, written here (never card
# content), and sdfile_tool is a fake that serves them: `get IMG PATH OUT` copies $FAKE_MENU_DIR/<name>.
MI="$T/menuidx"; mkdir -p "$MI/bin" "$MI/files" "$MI/tmp"
cat > "$MI/bin/sdfile_tool" <<'FAKE'
#!/bin/sh
# get <image> <path-on-card> <out>
[ "$1" = get ] || exit 2
cp "$FAKE_MENU_DIR/$(basename "$3")" "$4" 2>/dev/null || exit 1
FAKE
chmod +x "$MI/bin/sdfile_tool"
sed -n '/^menu_index() {/,/^}/p' "$PROJECT_DIR/test/00regression/test-functions.inc" > "$MI/menu_index.sh"
mi() {   # mi <mode> <rom> -- prints "rc=<n> idx=<out>"
    local o rc=0
    o=$(FAKE_MENU_DIR="$MI/files" TEST_BIN_DIR="$MI/bin" TMP_DIR="$MI/tmp" bash -c 'source "$1"; menu_index card.img "$2" "$3"' _ "$MI/menu_index.sh" "$1" "$2") || rc=$?
    echo "rc=$rc idx=$o"
}
rm -f "$MI/files/"*
printf 'ignored=x\r\nmenu=A,0,8,48.rom\r\nmenu=No ROM,0,8,\r\nmenu=B,1,8,128.rom\r\nmenu=C,3,8,128.rom\r\nmenu=D,2,8,plus3.rom\r\n' > "$MI/files/menu.def"
out="$(mi 3 128.rom) $(mi 1 128.rom) $(mi 0 48.rom) $(mi 2 plus3.rom)"
check "HS-173a" "menu_index counts only menu= lines with a ROM field (a CRLF file, a line with an empty ROM and a non-menu line before): (3,128.rom) is 2, (1,128.rom) 1, (0,48.rom) 0, (2,plus3.rom) 3" 0 0 "$out" \
    "rc=0 idx=2 rc=0 idx=1 rc=0 idx=0 rc=0 idx=3"
printf 'menu=A,3,8,128.rom\nmenu=B,3,8,128.rom\n' > "$MI/files/menu.def"
out="$(mi 3 128.rom) $(mi 1 128.rom)"
check "HS-173b" "a duplicate (mode, ROM) key and a key with no line both fail with no index: the row must never guess" 0 0 "$out" \
    "rc=1 idx= rc=1 idx="
printf 'menu=X,0,8,48.rom\nmenu=Y,3,8,128.rom\n' > "$MI/files/menu.ini"
printf 'menu=Y,3,8,128.rom\nmenu=X,0,8,48.rom\n' > "$MI/files/menu.def"
out="$(mi 3 128.rom)"; rm -f "$MI/files/menu.ini"; out+=" $(mi 3 128.rom)"; rm -f "$MI/files/menu.def"; out+=" $(mi 3 128.rom)"
check "HS-173c" "menu.ini is read ahead of menu.def (index 1 from the ini, 0 from the def once it is gone), and a card with neither fails" 0 0 "$out" \
    "rc=0 idx=1 rc=0 idx=0 rc=1 idx="

# q: the leak guards. The REAL sdcard-provision-func row, with the seam exported, must pass
# (its stub run keeps the scratch HOME's master); and the self-test's own preamble must drop
# both seams before anything nested runs.
seam_state "$T/seam-q"; printf STAYS > "$T/seam-q/sdcard/jnext-sdcard.img"; printf '2\n' > "$T/seam-q/sdcard/jnext-sdcard.img.recipe"
out=$(seam_run JNEXT_REGRESSION_SD_STATE_DIR="$T/seam-q" -- sdcard-provision-func); rc=$?
check "HS-171q" "the real sdcard-provision-func row passes with the candidate-card seam exported (it must not read the seam)" 0 $rc "$out" \
    "[sdcard-provision-func]" "PASS"
hs_head="$T/hs-head.sh"
sed -n '1,/^pass=0; fail=0; total=0$/p' "$PROJECT_DIR/test/harness-selftest.sh" > "$hs_head"
echo 'echo "seams=[${JNEXT_REGRESSION_SD_STATE_DIR-unset}][${JNEXT_REGRESSION_SHOTS_DIR-unset}]"' >> "$hs_head"
out=$(JNEXT_REGRESSION_SD_STATE_DIR=/x JNEXT_REGRESSION_SHOTS_DIR=/y bash "$hs_head" 2>&1); rc=$?
check "HS-171r" "the self-test's preamble drops both candidate-card seams, so a nested regression.sh never sees them" 0 $rc "$out" \
    "seams=[unset][unset]"

# ---- the real SD master is never touched by the self-test (HS-168) ----
# Hard guard, from the 2026-11-07 incident (the real master became the 4-byte stand-in).
# a/b prove the guard on scratch files (an unchanged file reads the same, an appended byte
# reads different), c compares the REAL master's size/mtime/inode with the start of the run.
# It is metadata only. A false red needs another process re-provisioning the master DURING
# this run: loud on purpose, rerun once to confirm.
gf="$T/guardfix"; printf 'abcd' > "$gf"; g0=$(master_sig "$gf")
res="same=$([[ "$(master_sig "$gf")" == "$g0" ]] && echo yes || echo no)"
check "HS-168a" "the master guard reads an untouched file as unchanged (the 2026-11-07 incident)" 0 0 "$res" "same=yes"
printf x >> "$gf"
res="same=$([[ "$(master_sig "$gf")" == "$g0" ]] && echo yes || echo no) absent=$(master_sig "$T/nonexistent-file")"
check "HS-168b" "...and an appended byte (a write to the master) reads as changed; a missing file reads absent" 0 0 "$res" "same=no" "absent=absent"
# One fixture per signature field: each changes ONE field and restores the others, so a
# signature that dropped that field would read "same".
sigfix() {   # sigfix <size|mtime|inode> -- one field changes, the other two are kept exactly
    local f="$T/guardfix-$1"
    printf 'abcd' > "$f"; touch -d '@1700000000.123456789' "$f"; touch -r "$f" "$f.ref"
    local s0 r0; s0=$(master_sig "$f"); r0=$(stat -c '%s %.9Y %i' "$f")
    case $1 in
        size)  truncate -s +1 "$f"; touch -r "$f.ref" "$f" ;;
        mtime) touch -d '@1700000000.987654321' "$f" ;;   # same second: only the fraction differs
        inode) cp -p "$f" "$f.new"; mv "$f.new" "$f" ;;
    esac
    # An independent stat (not master_sig) names the fields that really changed, so a broken
    # restore cannot pass for the single-field change the row claims.
    local r1 a b ch=""; r1=$(stat -c '%s %.9Y %i' "$f")
    read -r -a a <<<"$r0"; read -r -a b <<<"$r1"
    [[ ${a[0]} == "${b[0]}" ]] || ch+="size,"
    [[ ${a[1]} == "${b[1]}" ]] || ch+="mtime,"
    [[ ${a[2]} == "${b[2]}" ]] || ch+="inode,"
    echo "same=$([[ "$(master_sig "$f")" == "$s0" ]] && echo yes || echo no) changed=${ch%,}; before=$s0 after=$(master_sig "$f")"
}
res=$(sigfix size)
check "HS-168d" "the master guard sees a SIZE-only change (mtime and inode kept)" 0 0 "$res" "same=no" "changed=size;"
res=$(sigfix mtime)
check "HS-168e" "the master guard sees an MTIME-only change (size and inode kept)" 0 0 "$res" "same=no" "changed=mtime;"
res=$(sigfix inode)
check "HS-168f" "the master guard sees an INODE-only change (replacement with the same size and mtime)" 0 0 "$res" "same=no" "changed=inode;"
res="watch=$([[ "$REAL_MASTER" != "$T"/* && "$REAL_MASTER" == */.jnext/sdcard/test-suite/sdcard/jnext-sdcard.img ]] && echo real || echo NOT-REAL)"
res+=" same=$([[ "$(master_sig "$REAL_MASTER")" == "$REAL_MASTER_SIG" ]] && echo yes || echo no)"
res+=" before=$REAL_MASTER_SIG after=$(master_sig "$REAL_MASTER") path=$REAL_MASTER"
res+=" note=if same=no another process may have rewritten the master during this run (re-provisioning): rerun once, a second red is real"
check "HS-168c" "the REAL SD master (a path outside the scratch tree) has the same size, mtime and inode as at the start of the self-test (the 2026-11-07 incident)" 0 0 "$res" "watch=real" "same=yes"

# ---- GH #547: the browser specs run in parallel (HS-192a..h) ----
# Oracle: test/browser/spec-runner.inc is the runner browser-smoke.sh sources. It is driven here with stub specs
# (bash scripts) and a stub `node` that just runs the spec, so no emsdk, Chromium or SD image is needed. Order and
# overlap are read from start/end stamps the stubs write, never from a wall-clock bound: a bound would flake on a
# loaded host, a stamp comparison cannot. Fixture scratch: out/ and work/ plus one shared fixture file.
BR="$T/browser547"
rm -rf "$BR"; mkdir -p "$BR/specs" "$BR/stamps"
printf '#!/bin/bash\nexec bash "$1"\n' > "$BR/node"; chmod +x "$BR/node"
export BR
# mkspec <name> <body>: the body runs after the start stamp and before the end stamp; a trailing Total line is the caller's.
mkspec() { printf '#!/bin/bash\nn=$(basename "$0"); date +%%s.%%N > "$BR/stamps/$n.s"\n%s\ndate +%%s.%%N > "$BR/stamps/$n.e"\n' "$2" > "$BR/specs/$1"; }
tot() { printf 'echo "Total: %4d  Passed: %4d  Failed: %4d  Skipped: %4d"' "$1" "$2" "$3" "$4"; }
# br_drive <jobs> <freeze:0|1> <spec>...: a fresh scratch each time; prints the runner's output; its status is the runner's.
br_drive() {
    local jobs=$1 freeze=$2; shift 2
    rm -rf "$BR/s" "$BR/stamps"; mkdir -p "$BR/s/out" "$BR/s/work" "$BR/stamps"; echo fixture > "$BR/s/shared.txt"; export SC="$BR/s"
    JNEXT_BROWSER_JOBS=$jobs FREEZE=$freeze timeout --kill-after=5s 60s bash -c '
        . "$1"; shift
        [[ "$FREEZE" == 1 ]] && br_freeze "$2"
        br_run_specs "$@"; rc=$?
        br_thaw "$2"; exit $rc' _ "$PROJECT_DIR/test/browser/spec-runner.inc" "$BR/node" "$BR/s" "$BR/specs" "$@" 2>&1
    local rc=$?
    chmod -R u+w "$BR/s" 2>/dev/null
    return $rc
}
# overlap <a> <b>: yes when the two stubs' [start,end] intervals intersect.
overlap() { awk -v as="$(cat "$BR/stamps/$1.s")" -v ae="$(cat "$BR/stamps/$1.e")" -v bs="$(cat "$BR/stamps/$2.s")" -v be="$(cat "$BR/stamps/$2.e")" \
    'BEGIN { print ((as < be && bs < ae) ? "yes" : "no") }'; }
mkspec one.sh "sleep 1; echo '  PASS A-1'; $(tot 1 1 0 0)"
mkspec two.sh "sleep 1; echo '  PASS B-1'; $(tot 1 1 0 0)"
out=$(br_drive 2 0 one.sh:1 two.sh:1); rc2=$?; ov2=$(overlap one.sh two.sh); sum2=$(grep '^Total:' <<<"$out" | tail -1)
out1=$(br_drive 1 0 one.sh:1 two.sh:1); rc1=$?; ov1=$(overlap one.sh two.sh)
res="j2_rc=$rc2 j2_overlap=$ov2 j2_$(tr -s " " <<<"$sum2") j1_rc=$rc1 j1_overlap=$ov1"
check "HS-192a" "two specs run at once with JNEXT_BROWSER_JOBS=2 and one after another with =1, and both specs are counted" 0 0 "$res" \
    "j2_rc=0" "j2_overlap=yes" "j2_Total: 2 Passed: 2 Failed: 0 Skipped: 0" "j1_rc=0" "j1_overlap=no"
mkspec badcount.sh "echo '  PASS C-1'; $(tot 3 3 0 0)"
out=$(br_drive 2 0 badcount.sh:1); rc=$?
check "HS-192b" "a spec whose row count is not the pinned one fails the run and is named" 1 $rc "$out" "badcount.sh reported 3 rows, expected 1"
mkspec nototal.sh "echo '  PASS D-1'"
out=$(br_drive 2 0 nototal.sh:1); rc=$?
check "HS-192c" "a spec that prints no Total line fails the run and is named" 1 $rc "$out" "nototal.sh printed no Total line"
mkspec exits3.sh "echo '  PASS E-1'; $(tot 1 1 0 0); exit 3"
out=$(br_drive 2 0 exits3.sh:1); rc=$?
check "HS-192d" "a spec that exits non-zero after a correct Total fails the run and is named" 1 $rc "$out" "exits3.sh exited 3"
# A spec that ignores TERM, under a 1 s bound with a 1 s kill-after: it must be KILLED, not waited for.
mkspec hangs.sh "trap '' TERM; while :; do sleep 1; done"
t0=$SECONDS
out=$(JNEXT_BROWSER_SPEC_BOUND=1 JNEXT_BROWSER_SPEC_KILL_AFTER=1 br_drive 2 0 hangs.sh:1); rc=$?
out+=$'\n'"killed_within_30s=$([[ $((SECONDS - t0)) -lt 30 ]] && echo yes || echo NO)"
check "HS-192e" "a spec that ignores TERM past its bound is killed (timeout --kill-after), fails the run and is named" 1 $rc "$out" \
    "hangs.sh printed no Total line" "killed_within_30s=yes"
mkspec par1.sh "sleep 1; echo '  PASS F-1'; $(tot 1 1 0 0)"
mkspec par2.sh "sleep 1; echo '  PASS F-2'; $(tot 1 1 0 0)"
mkspec ser.sh "echo '  PASS F-3'; $(tot 1 1 0 0)"
out=$(br_drive 4 0 ser.sh:1:serial par1.sh:1 par2.sh:1); rc=$?
res=$(awk -v s="$(cat "$BR/stamps/ser.sh.s")" -v e1="$(cat "$BR/stamps/par1.sh.e")" -v e2="$(cat "$BR/stamps/par2.sh.e")" \
    'BEGIN { print "serial_after_all_parallel=" ((s >= e1 && s >= e2) ? "yes" : "NO") }')
res+=" rc=$rc parallel_overlap=$(overlap par1.sh par2.sh)"
check "HS-192f" "a :serial spec runs after every parallel one, alone, wherever it is listed" 0 0 "$res" \
    "serial_after_all_parallel=yes" "rc=0" "parallel_overlap=yes"
out0=$(br_drive 0 0 one.sh:1); rc0=$?
outx=$(br_drive x 0 one.sh:1); rcx=$?
res="zero_rc=$rc0 zero_msg=$(grep -c 'JNEXT_BROWSER_JOBS must be a positive integer' <<<"$out0") x_rc=$rcx x_msg=$(grep -c 'JNEXT_BROWSER_JOBS must be a positive integer' <<<"$outx")"
check "HS-192g" "JNEXT_BROWSER_JOBS=0 and =x are refused with exit 2" 0 0 "$res" "zero_rc=2" "zero_msg=1" "x_rc=2" "x_msg=1"
# The shared-fixture guard: after br_freeze the shared files have no write bit while out/ and work/ keep theirs, and a
# spec that writes into the shared area fails the run (EACCES for a user; for root, for whom a mode bit is no guard,
# the fingerprint of the shared area catches it).
mkspec writer.sh "echo x >> \"\$SC/shared.txt\" || exit 7; echo '  PASS G-1'; $(tot 1 1 0 0)"
rm -rf "$BR/s"; mkdir -p "$BR/s/out" "$BR/s/work" "$BR/s/sub"; echo f > "$BR/s/shared.txt"; echo f > "$BR/s/sub/f.txt"
( . "$PROJECT_DIR/test/browser/spec-runner.inc"; br_freeze "$BR/s" )
res="root_w=$(stat -c %A "$BR/s" | grep -c w) shared_w=$(stat -c %A "$BR/s/shared.txt" | grep -c w) sub_w=$(stat -c %A "$BR/s/sub/f.txt" | grep -c w) out_w=$(stat -c %A "$BR/s/out" | cut -c3) work_w=$(stat -c %A "$BR/s/work" | cut -c3)"
chmod -R u+w "$BR/s"
out=$(br_drive 2 1 writer.sh:1); rc=$?
res+=" writer_rc=$rc writer_caught=$(grep -qE 'shared.txt: Permission denied|a spec wrote into the shared fixtures' <<<"$out" && echo yes || echo no)"
check "HS-192h" "br_freeze makes the shared fixtures read-only (out/ and work/ stay writable) and a spec that writes into them fails the run" 0 0 "$res" \
    "root_w=0" "shared_w=0" "sub_w=0" "out_w=w" "work_w=w" "writer_rc=1" "writer_caught=yes"
# F2/F3 of the GH #547 review. The fingerprint alone (no br_freeze, so the write succeeds on any uid) must fail the run; and
# a spec that reports a Failed or a Skipped row with exit 0 must fail it (a SKIP is not a pass).
mkspec writer2.sh "echo x >> \"\$SC/shared.txt\"; echo '  PASS H-1'; $(tot 1 1 0 0)"
out=$(br_drive 2 0 writer2.sh:1); rc=$?
out+=$'\n'"mode_w=$(stat -c %A "$BR/s/shared.txt" | grep -c w)"
check "HS-192i" "a spec that writes into the shared fixtures is caught by the fingerprint alone (no freeze, any uid): the run fails and says so" 1 $rc "$out" \
    "a spec wrote into the shared fixtures" "mode_w=1"
mkspec failed1.sh "echo '  FAIL I-1: boom'; $(tot 1 0 1 0)"
out=$(br_drive 2 0 failed1.sh:1); rc=$?
check "HS-192j" "a spec that reports a Failed row with exit 0 fails the run" 1 $rc "$out" "Total:    1  Passed:    0  Failed:    1  Skipped:    0"
mkspec skipped1.sh "echo '  SKIP I-2: no tool'; $(tot 1 0 0 1)"
out=$(br_drive 2 0 skipped1.sh:1); rc=$?
check "HS-192k" "a spec that reports a Skipped row with exit 0 fails the run (a SKIP is not a pass)" 1 $rc "$out" "Total:    1  Passed:    0  Failed:    0  Skipped:    1"

# `make traceability-check` run on its own runs every traced suite, and several read the SD master: with none, they
# fail and the check reports a misleading "matrix is stale". So it lists sdcard-image as a prerequisite (found by
# the review of the two-lane remote-run work). The pattern is the one sdcard-ensure-func uses for `unit-test`; the
# control is the same Makefile with the word removed, which must NOT match.
TC_RE='^traceability-check:.* sdcard-image( |$)'
tc_real=$(grep -cE "$TC_RE" "$PROJECT_DIR/Makefile" || true)
tc_ctl=$(sed 's/^\(traceability-check:.*\) sdcard-image/\1/' "$PROJECT_DIR/Makefile" | grep -cE "$TC_RE" || true)
check "HS-193" "traceability-check lists sdcard-image as a prerequisite (a fresh host gets the card before the suites it runs, not a false 'matrix is stale'); the control without it does not match" 0 0 \
    "real=$tc_real control=$tc_ctl" "real=1" "control=0"

# ------------------------------------------------------------------ GH #547: --only and the MISS line
# `make test-affected` runs a subset through `run-unit-tests.sh --only`. Every manifest check still applies
# to the WHOLE manifest, and the summary says it is a subset, so it can never pass for the full run.
run_harness_only() {   # run_harness_only <comma list>
    JNEXT_UNIT_TEST_CONF="$T/manifest.conf" JNEXT_UNIT_TEST_SOURCES="$T/sources.tsv" \
    JNEXT_SUITE_TIMEOUT="${TIMEOUT_OVERRIDE:-300}" \
        timeout --kill-after=5s "${INVOKE_TIMEOUT_OVERRIDE:-$INVOKE_TIMEOUT}s" \
        bash "$HARNESS" --only "$1" "$T/build" 2>&1
}
rm -f "$T/build/test-affected.last"
stub good_test 10 0; stub other_test 5 0
register good_test other_test
manifest "good_test 10" "other_test 5"
out=$(run_harness_only "nope_test"); rc=$?
check "HS-194a" "--only with a suite the manifest does not declare refuses to run (exit 2) and names it" 2 $rc "$out" \
    "TEST HARNESS REFUSES TO RUN" "nope_test"

register good_test
out=$(run_harness_only "good_test"); rc=$?
check "HS-194b" "--only still refuses a manifest/registry mismatch OUTSIDE the subset (other_test declared, not registered)" 2 $rc "$out" \
    "TEST HARNESS REFUSES TO RUN" "other_test" "NOT registered by CMake"

register good_test other_test
out=$(run_harness_only "good_test"); rc=$?
check "HS-194c" "a subset run says 'subset run: 1 of 2 suites -- not a gate', runs only the named suite and pins its row count" 0 $rc "$out" \
    "subset run: 1 of 2 suites -- not a gate" "good_test" "Total: 10  Passed: 10  Failed: 0  Skipped: 0"
manifest "good_test 11" "other_test 5"
out=$(run_harness_only "good_test"); rc=$?
check "HS-194c2" "a subset run still pins the selected suite's own row count (10 reported, 11 pinned: fails)" 1 $rc "$out" \
    "good_test" "pins 11"

# The MISS line (stateless): after a failing full run the harness asks the planner (here a stub, through
# JNEXT_TEST_AFFECTED_TOOL) about the failing suites against the merge base, and prints what it answers.
manifest "good_test 10" "failing_test 10"
stub failing_test -1 1 "$(lit_ids 10)"$'\n''echo "Total:   10  Passed:    9  Failed:    1  Skipped:    0"'
register good_test failing_test
cat >"$T/ta-miss.sh" <<'TAEOF'
#!/usr/bin/env bash
# stub planner: records its arguments, answers that the failing suite was not selected
echo "$*" >"$TA_ARGS_OUT"
echo "TEST-AFFECTED MISS: failing_test was not selected for src/x.cpp"
TAEOF
cat >"$T/ta-hit.sh" <<'TAEOF'
#!/usr/bin/env bash
echo "$*" >"$TA_ARGS_OUT"
TAEOF
export TA_ARGS_OUT="$T/ta-args.txt"
out=$(JNEXT_TEST_AFFECTED_TOOL="$T/ta-miss.sh" run_harness); rc=$?
check "HS-194d" "a suite failing in the full run that the planner would not have selected prints TEST-AFFECTED MISS naming it and the files; the planner got the failing suite and the build dir" 1 $rc "$out" \
    "TEST-AFFECTED MISS" "failing_test was not selected for src/x.cpp"
args_d=$(cat "$T/ta-args.txt")
out_sel=$(JNEXT_TEST_AFFECTED_TOOL="$T/ta-hit.sh" run_harness); rc_sel=$?
miss_b=$(grep -c 'TEST-AFFECTED MISS' <<<"$out_sel" || true)
res="miss_hit=$miss_b rc_hit=$rc_sel args=[$args_d]"
check "HS-194e" "no MISS line when the planner selected the failing suite (the run still fails); the planner is asked --explain-miss with the failing suite" 0 0 "$res" \
    "miss_hit=0" "rc_hit=1" "--explain-miss failing_test"
unset TA_ARGS_OUT

# A subset run leaves a full run's summary and logs alone (GH #555 review R2-1): make test-affected's
# smoke set must not delete the files the traceability and dashboard checks read.
manifest "good_test 10" "other_test 5"
register good_test other_test
stub good_test 10 0; stub other_test 5 0
out=$(run_harness); rc=$?
sum_a=$(cksum <"$T/build/test-summary.tsv" 2>/dev/null || echo none); nlogs_a=$(find "$T/build/test-logs" -type f 2>/dev/null | wc -l)
out_only=$(run_harness_only "good_test"); rc_only=$?
sum_b=$(cksum <"$T/build/test-summary.tsv" 2>/dev/null || echo none); nlogs_b=$(find "$T/build/test-logs" -type f 2>/dev/null | wc -l)
kept_s=0; [[ "$sum_a" == "$sum_b" && "$sum_a" != none ]] && kept_s=1
kept_l=0; [[ "$nlogs_a" == "$nlogs_b" && "$nlogs_a" -gt 0 ]] && kept_l=1
res="full_rc=$rc only_rc=$rc_only summary_kept=$kept_s logs_kept=$kept_l"
check "HS-201" "an --only run leaves the summary and logs of an earlier full run untouched" 0 0 "$res" \
    "full_rc=0" "only_rc=0" "summary_kept=1" "logs_kept=1"

# No suite and no regression row reaches the developer's display (GH #555: a start-up error box on the
# owner's desktop). run-unit-tests.sh unsets DISPLAY / WAYLAND_DISPLAY for its suites; regression.sh does
# it before it sources the library, so every row, screenshot and preflight inherits none.
manifest "good_test 10"
register good_test
export DISPLAY_PROBE_OUT="$T/display-probe.txt"; rm -f "$DISPLAY_PROBE_OUT"
stub good_test 10 0 'echo "D=${DISPLAY-unset} W=${WAYLAND_DISPLAY-unset}" >"$DISPLAY_PROBE_OUT"'
out=$(DISPLAY=:0 WAYLAND_DISPLAY=wayland-0 run_harness); rc=$?
out+=$'\n'"$(cat "$DISPLAY_PROBE_OUT" 2>/dev/null)"
check "HS-200a" "a unit suite runs with DISPLAY and WAYLAND_DISPLAY unset even when the caller has a desktop" 0 $rc "$out" "D=unset W=unset"
unset DISPLAY_PROBE_OUT
# JNEXT_SUITE_VMEM_KB (GH #565, the owner's 3 GB mutant rule): each suite runs under `ulimit -v` of that many KiB, set in
# the suite's own subshell; unset, a suite inherits the caller's limit and nothing else; a value that is not a positive
# number, or one beside JNEXT_TEST_RUNNER (wine and node reserve far more address space than they use), is a refusal.
export VM_OUT="$T/vmem-probe.txt"; rm -f "$VM_OUT"
stub good_test 10 0 'echo "VM=$(ulimit -v)" >"$VM_OUT"'
out=$(JNEXT_SUITE_VMEM_KB=3145728 run_harness); rc=$?
out+=$'\n'"$(cat "$VM_OUT" 2>/dev/null)"
check "HS-202a" "JNEXT_SUITE_VMEM_KB=3145728: the suite runs under ulimit -v 3145728 and the run is green" 0 $rc "$out" "VM=3145728" "Total: 10"
rm -f "$VM_OUT"
own_limit=$(ulimit -v)
out=$(run_harness); rc=$?
out+=$'\n'"$(cat "$VM_OUT" 2>/dev/null)"
check "HS-202b" "no JNEXT_SUITE_VMEM_KB: the suite inherits the caller's own limit ($own_limit), nothing new" 0 $rc "$out" "VM=$own_limit" "Total: 10"
rm -f "$VM_OUT"
out1=$(JNEXT_SUITE_VMEM_KB=abc run_harness); rc1=$?
out2=$(JNEXT_SUITE_VMEM_KB=0 run_harness); rc2=$?
started=$([[ -e "$VM_OUT" ]] && echo started || echo not-started)
check "HS-202c" "a JNEXT_SUITE_VMEM_KB that is not a positive number (abc, 0) is a refusal naming it, and no suite started" 2 $((rc1 == 2 && rc2 == 2 ? 2 : 0)) \
    "$out1"$'\n'"$out2"$'\n'"$started" "REFUSES TO RUN" "JNEXT_SUITE_VMEM_KB" "not-started"
out=$(JNEXT_SUITE_VMEM_KB=3145728 JNEXT_TEST_RUNNER=env run_harness); rc=$?
started=$([[ -e "$VM_OUT" ]] && echo started || echo not-started)
check "HS-202d" "JNEXT_SUITE_VMEM_KB beside JNEXT_TEST_RUNNER is a refusal naming both, no suite started" 2 $rc "$out"$'\n'"$started" \
    "REFUSES TO RUN" "JNEXT_SUITE_VMEM_KB" "JNEXT_TEST_RUNNER" "not-started"
out=$( ( ulimit -v 2097152; JNEXT_SUITE_VMEM_KB=3145728 run_harness ) ); rc=$?
started=$([[ -e "$VM_OUT" ]] && echo started || echo not-started)
check "HS-202e" "JNEXT_SUITE_VMEM_KB above the caller's own hard limit is a refusal (exit 2), not a silent tighter cap" 2 $rc "$out"$'\n'"$started" \
    "REFUSES TO RUN" "JNEXT_SUITE_VMEM_KB" "not-started"
unset VM_OUT
stub good_test 10 0; register good_test failing_test   # the state the next rows (HS-194f) were written against
ul=$(grep -nE '^unset DISPLAY WAYLAND_DISPLAY$' "$reg" | head -n 1 | cut -d: -f1)
sl=$(grep -nE '^source .*test-functions\.inc|^\. .*test-functions\.inc' "$reg" | head -n 1 | cut -d: -f1)
ru=$(grep -cE '^unset DISPLAY WAYLAND_DISPLAY$' "$PROJECT_DIR/test/run-unit-tests.sh")
out="reg_unset_line=${ul:-0} reg_source_line=${sl:-0} before=$(( ${ul:-0} > 0 && ${ul:-0} < ${sl:-0} ? 1 : 0 )) unit_unset=$ru"
check "HS-200b" "regression.sh unsets DISPLAY and WAYLAND_DISPLAY before it sources the suite library (source scan)" 0 0 "$out" "before=1" "unit_unset=1"

# A failing SELECTED suite fails the subset run (the exit status make test-affected relays).
manifest "good_test 10" "failing_test 10"
out=$(run_harness_only "failing_test"); rc=$?
check "HS-194f" "a failing suite under --only fails the subset run (exit 1) and says it is a subset" 1 $rc "$out" \
    "failing_test" "subset run: 1 of 2 suites -- not a gate"

# The make test-affected dispatch (test/test-affected-run.sh), run against stub tools and a stub plan.
cat >"$T/ta-tool.sh" <<'TAEOF'
#!/usr/bin/env bash
# stub for make / run-unit-tests.sh / regression.sh: logs the call, fails when it matches TA_FAIL
echo "$(basename "$0" .sh) $*" >>"$TA_LOG"
[[ -z "${TA_FAIL:-}" || "$*" != *"$TA_FAIL"* ]]
TAEOF
chmod +x "$T/ta-tool.sh"
for n in ta-make ta-unit ta-reg; do cp "$T/ta-tool.sh" "$T/$n.sh"; done
export TA_LOG="$T/ta-calls.log"
ta_run() {   # ta_run <plan text>: runs the dispatch with the stubs; sets TA_OUT, TA_RC and the log
    printf '%s\n' "$1" >"$T/ta.plan"; : >"$TA_LOG"
    TA_OUT=$(TA_MAKE="$T/ta-make.sh" TA_UNIT="$T/ta-unit.sh" TA_REG="$T/ta-reg.sh" TA_JNEXT=/j SMOKE_ROW=smoke-row \
             bash "$PROJECT_DIR/test/test-affected-run.sh" "$T/ta.plan" 2>&1); TA_RC=$?
    TA_CALLS=$(tr '\n' '|' <"$TA_LOG")
}
ta_run $'mode=full\nsuites=a,b\nrows=\nmakes=\ndocs=0'
full_calls=$TA_CALLS; full_rc=$TA_RC
ta_run $'mode=docs\nsuites=\nrows=\nmakes=\ndocs=1'
docs_calls=$TA_CALLS
check "HS-194g" "a FULL plan runs make unit-test and nothing else; a docs plan runs docs-check only" 0 0 \
    "full=[$full_calls] full_rc=$full_rc docs=[$docs_calls]" \
    "full=[ta-make --no-print-directory unit-test|] full_rc=0" "docs=[ta-make --no-print-directory docs-check|]"

ta_run $'mode=full\nsuites=a\nrows=\nmakes=m1 m2\ndocs=0'
check "HS-194l" "a FULL plan that also names make targets (a test script: lint-test-scripts, GH #564) runs make unit-test, then each target" 0 0 \
    "calls=[$TA_CALLS]" \
    "calls=[ta-make --no-print-directory unit-test|ta-make --no-print-directory m1|ta-make --no-print-directory m2|]"

ta_run $'mode=subset\nsuites=a,b\nrows=r1 r2\nmakes=m1 m2\ndocs=0'
check "HS-194h" "a subset plan runs docs-check, cli-check, the subset run, the smoke row (against the given jnext), each make target and the named rows, in that order" 0 0 \
    "calls=[$TA_CALLS]" \
    "calls=[ta-make --no-print-directory docs-check|ta-make --no-print-directory cli-check|ta-unit --only a,b build|ta-reg smoke-row|ta-make --no-print-directory m1|ta-make --no-print-directory m2|ta-make --no-print-directory regression-rows ROWS=r1 r2|]"

printf 'mode=subset\nsuites=a\nrows=\nmakes=\ndocs=0\n' >"$T/ta.plan"; : >"$TA_LOG"
TA_OUT=$(TA_FAIL="--only" TA_MAKE="$T/ta-make.sh" TA_UNIT="$T/ta-unit.sh" TA_REG="$T/ta-reg.sh" bash "$PROJECT_DIR/test/test-affected-run.sh" "$T/ta.plan" 2>&1); fail_unit_rc=$?
unit_then_reg=$(grep -c '^ta-reg' "$TA_LOG")
TA_OUT=$(TA_FAIL="cli-check" TA_MAKE="$T/ta-make.sh" TA_UNIT="$T/ta-unit.sh" TA_REG="$T/ta-reg.sh" bash "$PROJECT_DIR/test/test-affected-run.sh" "$T/ta.plan" 2>&1); fail_cli_rc=$?
TA_OUT=$(TA_FAIL="smoke" TA_MAKE="$T/ta-make.sh" TA_UNIT="$T/ta-unit.sh" TA_REG="$T/ta-reg.sh" SMOKE_ROW=smoke bash "$PROJECT_DIR/test/test-affected-run.sh" "$T/ta.plan" 2>&1); fail_reg_rc=$?
ta_fail() {   # ta_fail <TA_FAIL text> <plan text>: the dispatch exit status with the stub that fails on that text
    printf '%s\n' "$2" >"$T/ta.plan"; : >"$TA_LOG"
    TA_OUT=$(TA_FAIL="$1" TA_MAKE="$T/ta-make.sh" TA_UNIT="$T/ta-unit.sh" TA_REG="$T/ta-reg.sh" SMOKE_ROW=smoke bash "$PROJECT_DIR/test/test-affected-run.sh" "$T/ta.plan" 2>&1); TA_RC=$?
}
ta_fail unit-test $'mode=full\nsuites=a\nrows=\nmakes=\ndocs=0'; full_unit_rc=$TA_RC
ta_fail docs-check $'mode=docs\nsuites=\nrows=\nmakes=\ndocs=1'; docs_rc=$TA_RC
ta_fail m1 $'mode=subset\nsuites=a\nrows=\nmakes=m1 m2\ndocs=0'; make_rc=$TA_RC; make_after=$(grep -c ' m2$' "$TA_LOG")
ta_fail m1 $'mode=full\nsuites=a\nrows=\nmakes=m1 m2\ndocs=0'; fullmake_rc=$TA_RC; fullmake_after=$(grep -c ' m2$' "$TA_LOG")
check "HS-194m" "a FULL plan exits 1 when a make target it names fails (lint-test-scripts, GH #564) and still runs the targets after it" 0 0 \
    " rc=$fullmake_rc after=$fullmake_after " " rc=1 " " after=1 "
ta_fail regression-rows $'mode=subset\nsuites=a\nrows=r1\nmakes=\ndocs=0'; rows_rc=$TA_RC
check "HS-194i" "the dispatch exits 1 when any step fails (make unit-test of a FULL plan, docs-check, the subset run, cli-check, the smoke row, a make target, regression-rows) and still runs the steps after a failure" 0 0 \
    " only_rc=$fail_unit_rc cli_rc=$fail_cli_rc reg_rc=$fail_reg_rc reg_after_only_failure=$unit_then_reg fullrun_rc=$full_unit_rc docs_rc=$docs_rc make_rc=$make_rc make_after=$make_after rows_rc=$rows_rc " \
    " only_rc=1 " " cli_rc=1 " " reg_rc=1 " " reg_after_only_failure=1 " " fullrun_rc=1 " " docs_rc=1 " " make_rc=1 " " make_after=1 " " rows_rc=1 "

ta_recipe=$(awk '/^test-affected:/{f=1} f&&/^$/{exit} f' "$PROJECT_DIR/Makefile")
ta_call=$(grep -c 'bash test/test-affected-run.sh \$\$plan' <<<"$ta_recipe" || true)
ta_planner=$(grep -c 'perl test/test-affected.pl .*--plan \$\$plan.* || exit \$\$?' <<<"$ta_recipe" || true)
check "HS-194j" "the test-affected recipe stops when the planner fails and otherwise hands the plan to the dispatch script, whose status is the target's" 0 0 \
    "dispatch=$ta_call planner=$ta_planner" "dispatch=1" "planner=1"

# The MISS question is asked only for the Linux Qt tree (the tree make test-affected runs): a failing suite in the
# SDL-only tree gets no MISS line and the planner is never called.
manifest "good_test 10" "failing_test 10"
stub failing_test -1 1 "$(lit_ids 10)"$'\n''echo "Total:   10  Passed:    9  Failed:    1  Skipped:    0"'
register good_test failing_test
cache OFF OFF
rm -f "$T/ta-args.txt"; export TA_ARGS_OUT="$T/ta-args.txt"
out=$(JNEXT_TEST_AFFECTED_TOOL="$T/ta-miss.sh" run_harness); rc=$?
asked=$([[ -e "$T/ta-args.txt" ]] && echo yes || echo no)
unset TA_ARGS_OUT
cache ON ON
check "HS-194k" "in a tree built without Qt a failing suite fails the run but the planner is never asked and no MISS line is printed" 0 0 \
    "rc=$rc asked=$asked miss=$(grep -c 'TEST-AFFECTED MISS' <<<"$out" || true)" "rc=1" "asked=no" "miss=0"

# ------------------------------------------------------------------ GH #585: make mutant-test
# test/mutant-test.sh builds and runs only the named suites and rows. Oracle: the issue's exit contract
# (0 survived, 1 killed, 2 no verdict) and test/remote-run.sh's banner rule (a patch run is "no verdict" only when
# the log holds TEST HARNESS REFUSES TO RUN alone on a line, after stripping ANSI). Stub make/cmake/unit/regression.
MT="$PROJECT_DIR/test/mutant-test.sh"
cat >"$T/mt-tool.sh" <<'MTEOF'
#!/usr/bin/env bash
# stub for make / cmake / run-unit-tests.sh / regression.sh: logs the call (and JNEXT), fails with MT_FAIL_RC when
# the arguments contain MT_FAIL_ON
echo "$(basename "$0" .sh) ${JNEXT:+JNEXT=$JNEXT }$*" >>"$MT_LOG"
if [[ -n "${MT_FAIL_ON:-}" && "$*" == *"$MT_FAIL_ON"* ]]; then exit "${MT_FAIL_RC:-1}"; fi
exit 0
MTEOF
chmod +x "$T/mt-tool.sh"
for n in mt-make mt-cmake mt-unit mt-reg; do cp "$T/mt-tool.sh" "$T/$n.sh"; done
cat >"$T/mt-unit-real.sh" <<MTEOF
#!/usr/bin/env bash
# the real run-unit-tests.sh against the fake build tree: the last argument (the build dir) is replaced
args=("\$@"); args[-1]="$T/build"
JNEXT_UNIT_TEST_CONF="$T/manifest.conf" JNEXT_UNIT_TEST_SOURCES="$T/sources.tsv" bash "$HARNESS" "\${args[@]}"
MTEOF
export MT_LOG="$T/mt-calls.log"
# The stubs log any JNEXT they inherit, and `make regression-rows` and mutant-test.sh export one to the row: env -u JNEXT keeps it out.
mt_run() {   # mt_run <suites> <rows> [VAR=value ...]: sets MT_OUT, MT_RC and MT_CALLS (the stubs' log, one line per call)
    local s=$1 r=$2; shift 2; : >"$MT_LOG"
    MT_OUT=$(cd "$PROJECT_DIR" && env -u JNEXT MT_MAKE="$T/mt-make.sh" MT_CMAKE="$T/mt-cmake.sh" MT_UNIT="$T/mt-unit.sh" MT_REG="$T/mt-reg.sh" \
             MT_JOBS=3 MT_SUITES="$s" MT_ROWS="$r" "$@" timeout --kill-after=5s 120s bash "$MT" 2>&1); MT_RC=$?
    MT_CALLS=$(tr '\n' '|' <"$MT_LOG")
}
mt_banner() {   # the exact remote-run.sh test: the banner alone on a line once ANSI is stripped
    sed -e 's/\x1b\[[0-9;]*m//g' <<<"$1" | grep -cE '^[[:space:]]*TEST HARNESS REFUSES TO RUN[[:space:]]*$' || true
}

mt_run "" ""
check "HS-204a" "no SUITES and no ROWS: exit 2, the banner alone on its line, NO VERDICT, nothing configured or built" 0 0 \
    "rc=$MT_RC banner=$(mt_banner "$MT_OUT") verdict=$(grep -c 'mutant-test: NO VERDICT' <<<"$MT_OUT" || true) calls=[$MT_CALLS]" "rc=2 banner=1 verdict=1 calls=[]"
mt_run "a,,b" ""; r1=$MT_RC; c1=$MT_CALLS; b1=$(mt_banner "$MT_OUT")
mt_run ",a" ""; r2=$MT_RC; c2=$MT_CALLS
mt_run "a," ""; r3=$MT_RC; c3=$MT_CALLS
check "HS-204b" "an empty item in SUITES (double, leading or trailing comma) is exit 2 with the banner, nothing called" 0 0 \
    "rc=$r1$r2$r3 banner=$b1 calls=[$c1$c2$c3]" "rc=222 banner=1 calls=[]"

# The real harness on a fake tree where other_test is declared and registered but NOT built: only --check can
# refuse a bad name before a build, and a name outside the subset need not be built.
stub good_test 10 0; stub other_test 5 0; register good_test other_test; manifest "good_test 10" "other_test 5"
rm -f "$T/build/test/other_test"
mt_real() {   # mt_real <suites>: mutant-test.sh with the real run-unit-tests.sh; sets MT_OUT, MT_RC
    : >"$MT_LOG"
    MT_OUT=$(cd "$PROJECT_DIR" && env -u JNEXT MT_MAKE="$T/mt-make.sh" MT_CMAKE="$T/mt-cmake.sh" MT_UNIT="bash $T/mt-unit-real.sh" MT_REG="$T/mt-reg.sh" \
             MT_SUITES="$1" MT_ROWS="" MT_JOBS=3 timeout --kill-after=5s 120s bash "$MT" 2>&1); MT_RC=$?
}
mt_names=""
for bad in nope_test 'a;b' 'x*' jnext good_tes; do
    mt_real "good_test,$bad"
    mt_names+="[$bad rc=$MT_RC banner=$(mt_banner "$MT_OUT") cmake=$(grep -c '^mt-cmake' "$MT_LOG" || true) verdict=$(grep -c 'NO VERDICT' <<<"$MT_OUT" || true)]"
done
check "HS-204c" "an unknown suite (a typo, metacharacters, a glob, a CMake target that is no suite, a prefix) is refused by --check before any build: exit 2, banner, NO VERDICT, cmake never called" 0 0 \
    "$mt_names" "[nope_test rc=2 banner=1 cmake=0 verdict=1]" "[a;b rc=2 banner=1 cmake=0 verdict=1]" "[x* rc=2 banner=1 cmake=0 verdict=1]" \
    "[jnext rc=2 banner=1 cmake=0 verdict=1]" "[good_tes rc=2 banner=1 cmake=0 verdict=1]"

mt_names=""
for bad in nope-row boot-4 '#' 'r;x'; do
    mt_run "" "$bad"
    mt_names+="[$bad rc=$MT_RC banner=$(mt_banner "$MT_OUT") named=$(grep -cF -- "'$bad'" <<<"$MT_OUT" || true) calls=$MT_CALLS]"
done
mt_run "good_test" "boot-48k nope-row"; mixed="rc=$MT_RC banner=$(mt_banner "$MT_OUT") named=$(grep -cF -- "'nope-row'" <<<"$MT_OUT" || true) calls=[$MT_CALLS]"
check "HS-204d" "an unknown row (a typo, a prefix, a comment marker, metacharacters, one among valid ones) is exit 2 with the banner, naming it, before configure or build" 0 0 \
    "$mt_names mixed:$mixed" "[nope-row rc=2 banner=1 named=2 calls=]" "[boot-4 rc=2 banner=1 named=2 calls=]" "[# rc=2 banner=1 named=2 calls=]" "[r;x rc=2 banner=1 named=2 calls=]" \
    "mixed:rc=2 banner=1 named=2 calls=[]"

pins=$(( $(sed -n 's/^# expect: *\([0-9]*\).*/\1/p' "$PROJECT_DIR/test/00regression/regression_tests.conf") + $(sed -n 's/^# expect: *\([0-9]*\).*/\1/p' "$PROJECT_DIR/test/00regression/functional_tests.conf") ))
mt_run "good_test" "boot-48k" MT_COUNT_ROWS=1; accepted=$MT_OUT
mkdir -p "$T/mtconf"; printf '# a-row-in-a-comment x\n\nreal-row 1\n   \n' >"$T/mtconf/reg.conf"; : >"$T/mtconf/func.conf"
mt_run "good_test" "a-row-in-a-comment" MT_REG_CONF="$T/mtconf/reg.conf" MT_FUNC_CONF="$T/mtconf/func.conf"; cmt=$MT_RC
mt_run "good_test" "real-row" MT_REG_CONF="$T/mtconf/reg.conf" MT_FUNC_CONF="$T/mtconf/func.conf"; real=$MT_RC
check "HS-204e" "the accepted row names are the declared ones (their count is the two manifests' # expect: pins); a name inside a #-led line is refused, the first word of a plain line accepted" 0 0 \
    "accepted=$accepted pins=$pins comment_rc=$cmt real_rc=$real" "accepted=$pins pins=$pins comment_rc=2 real_rc=0"

mt_run "a,b" ""
check "HS-204f" "suites only, passing: exit 0, last line SURVIVED, configure, --check, cmake --build --target <named suites> (not the whole tree), the run; no docs-check, cli-check, unit-test-build or regression" 0 0 \
    "rc=$MT_RC last=[$(tail -n 1 <<<"$MT_OUT")] calls=[$MT_CALLS]" "rc=0 last=[mutant-test: SURVIVED]" \
    "calls=[mt-make --no-print-directory unit-test-configure|mt-unit --only a,b --check build|mt-make --no-print-directory sdcard-image|mt-cmake --build build -j3 --target a b|mt-unit --only a,b build|]"

mt_run "a,b" "boot-48k" MT_FAIL_ON="--only a,b build"
check "HS-204g" "a named suite that fails (the harness exits 1) is KILLED: exit 1, the last line says the rows were not run, the rows' build and the regression harness are never called" 0 0 \
    "rc=$MT_RC last=[$(tail -n 1 <<<"$MT_OUT")] reg=$(grep -c '^mt-reg' "$MT_LOG" || true) build=$(grep -c 'unit-test-build' "$MT_LOG" || true)" \
    "rc=1 last=[mutant-test: KILLED by the suites; rows not run] reg=0 build=0"

mt_run "a" "" MT_FAIL_ON="--target"
bf="rc=$MT_RC banner=$(mt_banner "$MT_OUT") verdict=$(grep -c 'NO VERDICT: the build failed' <<<"$MT_OUT" || true) ran=$(grep -c 'mt-unit --only a build' "$MT_LOG" || true)"
mt_run "" "boot-48k" MT_FAIL_ON="unit-test-build"
bf2="rc=$MT_RC banner=$(mt_banner "$MT_OUT") reg=$(grep -c '^mt-reg' "$MT_LOG" || true)"
mt_run "a" "" MT_FAIL_ON="unit-test-configure"
bf3="rc=$MT_RC banner=$(mt_banner "$MT_OUT")"
check "HS-204h" "a build failure (suite build, row build) or a configure failure is NO VERDICT, not a kill: exit 2, banner, NO VERDICT, the suites (or rows) never run" 0 0 \
    "suites[$bf] rows[$bf2] configure[$bf3]" "suites[rc=2 banner=1 verdict=1 ran=0]" "rows[rc=2 banner=1 reg=0]" "configure[rc=2 banner=1]"

mt_run "" "boot-48k boot-128k"
ok_rows="rc=$MT_RC calls=[$MT_CALLS]"
mt_run "" "boot-48k" MT_FAIL_ON="boot-48k"; r_kill="rc=$MT_RC last=[$(tail -n 1 <<<"$MT_OUT")]"
mt_run "" "boot-48k" MT_FAIL_ON="boot-48k" MT_FAIL_RC=2; r_fault="rc=$MT_RC banner=$(mt_banner "$MT_OUT")"
check "HS-204i" "with ROWS the whole build/ tree, the SDL binary and the tools are built, the rows run against build/jnext; a failing row is KILLED (exit 1), a regression harness fault (exit 2) is NO VERDICT with the banner; a pass is exit 0" 0 0 \
    "pass:$ok_rows kill:[$r_kill] fault:[$r_fault]" \
    "pass:rc=0 calls=[mt-make --no-print-directory unit-test-configure|mt-make --no-print-directory sdcard-image|mt-make --no-print-directory unit-test-build sdl-release z88dk-gdb sjasmplus skoolkit ghidra|mt-reg JNEXT=$PROJECT_DIR/build/jnext boot-48k boot-128k|]" \
    "kill:[rc=1 last=[mutant-test: KILLED by the rows]]" "fault:[rc=2 banner=1]"

# F3/F2 of the GH #585 review. The SD master is provisioned by the script after the names are checked, never as a make
# prerequisite (which could build the whole SDL tree, mutant included, before any name check); a failure is NO VERDICT. A harness
# that is refused at run time (exit 2) or dies of a signal or timeout (124, 137) says nothing about the mutant: NO VERDICT, never
# KILLED and never SURVIVED, for the suites, for --check and for the rows. Statuses 0 and 1 keep their meaning (HS-204f/g/i).
mt_run "a,b" "boot-48k" MT_FAIL_ON="sdcard-image"
sd_fail="rc=$MT_RC banner=$(mt_banner "$MT_OUT") verdict=$(grep -c 'NO VERDICT: provisioning the SD master failed' <<<"$MT_OUT" || true) cmake=$(grep -c '^mt-cmake' "$MT_LOG" || true) build=$(grep -c 'unit-test-build' "$MT_LOG" || true)"
mt_run "x" "" MT_FAIL_ON="sdcard-image" MT_UNIT="$T/mt-unit-real.sh" MT_SUITES="nope_test"
sd_names="rc=$MT_RC sdcard_called=$(grep -c 'sdcard-image' "$MT_LOG" || true)"
check "HS-204n" "the SD master is provisioned by the script after the name checks: a failing provision is exit 2 with the banner and a NO VERDICT line, nothing built; an unknown suite is refused before it is ever provisioned" 0 0 \
    "provision[$sd_fail] names[$sd_names]" "provision[rc=2 banner=1 verdict=1 cmake=0 build=0]" "names[rc=2 sdcard_called=0]"
mt_run "a,b" "boot-48k" MT_FAIL_ON="--only a,b build" MT_FAIL_RC=2
rt="rc=$MT_RC banner=$(mt_banner "$MT_OUT") verdict=$(grep -c 'mutant-test: NO VERDICT' <<<"$MT_OUT" || true) killed=$(grep -c 'mutant-test: KILLED' <<<"$MT_OUT" || true) reg=$(grep -c '^mt-reg' "$MT_LOG" || true)"
mt_run "a,b" "" MT_FAIL_ON="--check" MT_FAIL_RC=137
ck="rc=$MT_RC banner=$(mt_banner "$MT_OUT") verdict=$(grep -c 'mutant-test: NO VERDICT' <<<"$MT_OUT" || true) cmake=$(grep -c '^mt-cmake' "$MT_LOG" || true)"
check "HS-204o" "a run-time refusal of the unit harness (exit 2 after --check passed) is NO VERDICT with no second banner (the harness printed its own), never KILLED, and the rows are not run; --check dying of a signal (137) is NO VERDICT with the banner and nothing built" 0 0 \
    "runtime[$rt] check[$ck]" "runtime[rc=2 banner=0 verdict=1 killed=0 reg=0]" "check[rc=2 banner=1 verdict=1 cmake=0]"
mt_run "a,b" "boot-48k" MT_FAIL_ON="--only a,b build" MT_FAIL_RC=137
sg="rc=$MT_RC banner=$(mt_banner "$MT_OUT") verdict=$(grep -c 'mutant-test: NO VERDICT' <<<"$MT_OUT" || true) killed=$(grep -c 'mutant-test: KILLED' <<<"$MT_OUT" || true) survived=$(grep -c 'mutant-test: SURVIVED' <<<"$MT_OUT" || true) reg=$(grep -c '^mt-reg' "$MT_LOG" || true)"
mt_run "a" "" MT_FAIL_ON="--only a build" MT_FAIL_RC=124
to="rc=$MT_RC verdict=$(grep -c 'mutant-test: NO VERDICT' <<<"$MT_OUT" || true) survived=$(grep -c 'mutant-test: SURVIVED' <<<"$MT_OUT" || true)"
mt_run "" "boot-48k" MT_FAIL_ON="boot-48k" MT_FAIL_RC=137
rw="rc=$MT_RC banner=$(mt_banner "$MT_OUT") verdict=$(grep -c 'mutant-test: NO VERDICT' <<<"$MT_OUT" || true) killed=$(grep -c 'mutant-test: KILLED' <<<"$MT_OUT" || true) survived=$(grep -c 'mutant-test: SURVIVED' <<<"$MT_OUT" || true)"
check "HS-204p" "a unit or regression harness that dies of a signal or a timeout (137, 124) is NO VERDICT: never SURVIVED, never KILLED, the rows never run after it" 0 0 \
    "suites137[$sg] suites124[$to] rows137[$rw]" "suites137[rc=2 banner=1 verdict=1 killed=0 survived=0 reg=0]" "suites124[rc=2 verdict=1 survived=0]" "rows137[rc=2 banner=1 verdict=1 killed=0 survived=0]"

# run-unit-tests.sh --only on a tree built only for the named suites, and --check (the real harness, the fake tree).
register good_test other_test
out=$(run_harness_only "good_test"); rc=$?
out_o=$(run_harness_only "other_test"); rc_o=$?
check "HS-204j" "--only checks buildness of the NAMED suites only: other_test is declared and registered but not built, so --only good_test runs (exit 0, subset 1 of 2) while --only other_test is refused as NOT built (exit 2)" 0 0 \
    "named_rc=$rc $(grep -o 'subset run: 1 of 2 suites' <<<"$out" | head -1) other_rc=$rc_o refused=$(grep -c 'NOT built' <<<"$out_o" || true)" \
    "named_rc=0 subset run: 1 of 2 suites other_rc=2 refused=1"

rm -f "$T/build/test/good_test" "$T/build/test/other_test"; rm -f "$T/ran.marker"
stub good_test 10 0 'touch "'$T'/ran.marker"'; rm -f "$T/build/test/good_test"
runs_before=$(find "$HOME/.jnext/runs" -mindepth 1 -maxdepth 1 2>/dev/null | wc -l)
out=$(JNEXT_UNIT_TEST_CONF="$T/manifest.conf" JNEXT_UNIT_TEST_SOURCES="$T/sources.tsv" bash "$HARNESS" --only good_test --check "$T/build" 2>&1); rc=$?
check "HS-204k" "--only good_test --check with NO binary built: exit 0, 'check OK: 1 suite(s)', no suite ran, no SD clone made" 0 0 \
    "rc=$rc ran=$([[ -e $T/ran.marker ]] && echo yes || echo no) clone=$(grep -c 'sd-clone' <<<"$out" || true) $(grep -o 'check OK: [0-9]* suite(s) declared and registered' <<<"$out")" \
    "rc=0 ran=no clone=0 check OK: 1 suite(s) declared and registered"

manifest "good_test 10" "# gate: qt" "?gated_test 7"
cache ON ON; register good_test; : >"$T/sources.tsv"; printf 'good_test\t%s\n' "$T/build/test/good_test" >>"$T/sources.tsv"
cache OFF OFF
out_c=$(JNEXT_UNIT_TEST_CONF="$T/manifest.conf" JNEXT_UNIT_TEST_SOURCES="$T/sources.tsv" bash "$HARNESS" --only gated_test --check "$T/build" 2>&1); rc_c=$?
stub good_test 10 0; register good_test
out_n=$(run_harness_only "gated_test"); rc_n=$?
out_w=$(JNEXT_UNIT_TEST_CONF="$T/manifest.conf" JNEXT_UNIT_TEST_SOURCES="$T/sources.tsv" bash "$HARNESS" --check "$T/build" 2>&1); rc_w=$?
cache ON ON
check "HS-204l" "--only <gated-out suite> --check is a refusal (exit 2, names it); plain --only keeps its NOTICE (exit 0); --check without --only is a usage refusal (exit 2)" 0 0 \
    "check_rc=$rc_c named=$(grep -c 'gated_test' <<<"$out_c" || true) plain_rc=$rc_n notice=$(grep -c 'gated out by this configuration, NOT RUN' <<<"$out_n" || true) bare_rc=$rc_w" \
    "check_rc=2 named=" "plain_rc=0 notice=1 bare_rc=2"

mt_recipe=$(awk '/^mutant-test:/{f=1} f&&/^$/{exit} f' "$PROJECT_DIR/Makefile")
ub_recipe=$(awk '/^unit-test-build:/{f=1} f&&/^$/{exit} f' "$PROJECT_DIR/Makefile")
check "HS-204m" "the mutant-test recipe hands SUITES, ROWS, JOBS and \$(MAKE) to test/mutant-test.sh and has no prerequisite (the script provisions the SD master after the name checks); unit-test-build depends on unit-test-configure and no longer configures itself" 0 0 \
    "mt_deps=$(grep -c '^mutant-test:$' <<<"$mt_recipe" || true) mt_sd=$(grep -c 'sdcard-image' <<<"$mt_recipe" || true) mt_args=$(grep -c 'MT_MAKE="\$(MAKE)" MT_JOBS=\$(JOBS) MT_SUITES="\$(SUITES)" MT_ROWS="\$(ROWS)" bash test/mutant-test.sh' <<<"$mt_recipe" || true) ub_dep=$(grep -c '^unit-test-build: unit-test-configure' <<<"$ub_recipe" || true) ub_cmake_b=$(grep -c 'cmake.*-B build\|CMAKE) -B' <<<"$ub_recipe" || true)" \
    "mt_deps=1 mt_sd=0 mt_args=1 ub_dep=1 ub_cmake_b=0"

# GH #585: a JNEXT in the caller's environment (make regression-rows, make mutant-test) must not reach the stubs
JNEXT=/nonexistent/jnext mt_run "a,b" ""
check "HS-207" "an inherited JNEXT does not reach the mutant-test stubs: the suites-only run records the same calls as without one" 0 0 \
    "rc=$MT_RC calls=[$MT_CALLS]" "rc=0" \
    "calls=[mt-make --no-print-directory unit-test-configure|mt-unit --only a,b --check build|mt-make --no-print-directory sdcard-image|mt-cmake --build build -j3 --target a b|mt-unit --only a,b build|]"

# HS-208: the distro fetch is hermetic under the seams: a fake curl on PATH sees no http(s) call when the
# gate derives with a stub jnext (specnext's address is an unreadable file:// one, the sleeps are no-ops, and the zip dir is scratch).
H208="$T/h208"; mkdir -p "$H208/home" "$H208/bin"
printf '#!/usr/bin/env bash\necho "$@" >> "%s/curl.log"\nexit 22\n' "$H208" > "$H208/bin/curl"
printf '#!/usr/bin/env bash\nexit 1\n' > "$H208/bin/jnext-stub"
chmod +x "$H208/bin/curl" "$H208/bin/jnext-stub"
: > "$H208/curl.log"
H208_BEFORE=$(ls -lR "$PROJECT_DIR/.flatpak-builder" 2>&1 || true)
out=$(env -u JNEXT_REGRESSION_SD_STATE_DIR HOME="$H208/home" PATH="$H208/bin:$PATH" \
        timeout --kill-after=5s "${INVOKE_TIMEOUT}s" bash "$PROJECT_DIR/tools/sd-master-ensure.sh" "$H208/bin/jnext-stub" 2>&1); rc=$?
out+=" http_calls=$(grep -c "http" "$H208/curl.log") zip_dir=$([[ -e "$JNEXT_SD_DISTRO_DIR" ]] && echo left || echo none) checkout_dir=$([[ "$(ls -lR "$PROJECT_DIR/.flatpak-builder" 2>&1)" == "$H208_BEFORE" ]] && echo untouched || echo touched)"
check "HS-208" "the SD master gate's distribution fetch stays off the network and out of the checkout under the self-test seams" 1 $rc "$out" \
    "http_calls=0" "zip_dir=none" "checkout_dir=untouched"

echo ""
echo "====================================="
printf "Total: %4d  Passed: %4d  Failed: %4d  Skipped: %4d\n" "$total" "$pass" "$fail" 0
if [[ "$total" -ne "$EXPECTED_TOTAL" ]]; then
    printf "  FAIL selftest-pin: ran %d checks but EXPECTED_TOTAL pins %d — a check was added or removed without updating the pin\n" \
           "$total" "$EXPECTED_TOTAL"
    exit 2
fi
[[ "$fail" -eq 0 ]] || exit 1
exit 0
