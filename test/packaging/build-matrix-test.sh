#!/usr/bin/env bash
#
# Contract test for test/build-matrix.sh (GH #641): each combination's build tree is removed once its
# result is known (disk use is one tree at a time; the CI runner's disk filled with all four kept),
# its log is kept, and a failing build shows ld's own "No space left on device" line.
# Hermetic: a stub `cmake` first on PATH creates the tree and fails on request; nothing is built.
#
# Oracle: the issue's stated behaviour (GH #641), not the script. No VHDL: this is tooling.
#
#   BMX-01  every combo passes: exit 0, no build tree left, all four logs kept
#   BMX-02  while a combo builds, no earlier combo's tree exists (one tree at a time)
#   BMX-03  a build failing with ld's ENOSPC line: that line is printed, exit 1, its tree is gone,
#           every other combo was still built
#   BMX-04  a configure failure: exit 1, its tree is gone, every other combo was still built
#   BMX-05  undefined-reference lines are still printed for a failing build
#   BMX-06  ld's ENOSPC line is shown even behind more than 15 earlier `error:` lines
#   BMX-07  a non-ENOSPC `final link failed: memory exhausted` line is shown too
#   BMX-08  the script runs its children under LC_ALL=C even when invoked with another locale
#   BMX-09  the same with LC_ALL unset and LANG=es_ES.UTF-8 (the owner's host shape): needs the export
#   BMX-10  ld's `cannot open output file X: No space left on device` line (no `final link failed`) is shown
#   (BMX-03 and BMX-04 also pin that all four logs are kept and the failing combo's log holds its failure text)
set -uo pipefail

ROOT=$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)
SCRIPT=$ROOT/test/build-matrix.sh
EXPECTED_ROWS=10

total=0; passed=0; failed=0
ids_seen=" "
row() {
    local id=$1 ok=$2 text=$3
    total=$((total + 1))
    if [[ "$ids_seen" == *" $id "* ]]; then
        echo "  FAIL $id duplicate row id"; failed=$((failed + 1)); return
    fi
    ids_seen+="$id "
    if [[ "$ok" == 1 ]]; then echo "  PASS $id $text"; passed=$((passed + 1))
    else echo "  FAIL $id $text"; failed=$((failed + 1)); fi
}
finish() {
    printf 'Total: %4d  Passed: %4d  Failed: %4d  Skipped: %4d\n' "$total" "$passed" "$failed" 0
    if [[ $total -ne $EXPECTED_ROWS ]]; then echo "FAIL: reported $total rows, expected $EXPECTED_ROWS"; exit 1; fi
    [[ $failed -eq 0 ]] || exit 1
    exit 0
}

TMP=$(mktemp -d "${TMPDIR:-/tmp}/build-matrix-test.XXXXXX")
trap 'rm -rf "$TMP"' EXIT
mkdir -p "$TMP/bin"

# Stub cmake. Configure (`-S . -B <dir> ...`) creates <dir> with a 1 MB-class marker; build
# (`--build <dir> ...`) records the sibling trees present, then fails per STUB_FAIL_BUILD /
# STUB_FAIL_CONFIGURE (a tree basename, e.g. qtON_dbgON).
cat > "$TMP/bin/cmake" <<'S'
#!/usr/bin/env bash
if [[ "$1" == "--build" ]]; then
    dir=$2; tag=$(basename "$dir")
    echo "build $tag" >> "$STUB_STATE/calls"
    echo "${LC_ALL:-unset}" >> "$STUB_STATE/locale"
    echo "$tag: $(ls "$(dirname "$dir")" | grep -v '\.log$' | tr '\n' ' ')" >> "$STUB_STATE/siblings"
    if [[ "${STUB_FAIL_BUILD:-}" == "$tag" ]]; then
        echo "[100%] Linking CXX executable jnext"
        if [[ "${STUB_FAIL_KIND:-enospc}" == "many" ]]; then
            for n in $(seq 1 20); do echo "x$n.cpp:1:1: error: stub $n"; done
            echo "/usr/bin/ld: final link failed: No space left on device"
        elif [[ "${STUB_FAIL_KIND:-enospc}" == "open" ]]; then
            echo "/usr/bin/ld: cannot open output file jnext: No space left on device"
        elif [[ "${STUB_FAIL_KIND:-enospc}" == "mem" ]]; then
            echo "/usr/bin/ld: final link failed: memory exhausted"
        elif [[ "${STUB_FAIL_KIND:-enospc}" == "undef" ]]; then
            echo "foo.o: undefined reference to \`bar()'"
        else
            echo "/usr/bin/ld: final link failed: No space left on device"
        fi
        echo "collect2: error: ld returned 1 exit status"
        exit 1
    fi
    exit 0
fi
while [[ $# -gt 0 ]]; do
    if [[ "$1" == "-B" ]]; then dir=$2; fi
    shift
done
tag=$(basename "$dir")
echo "configure $tag" >> "$STUB_STATE/calls"
mkdir -p "$dir"; echo x > "$dir/CMakeCache.txt"
[[ "${STUB_FAIL_CONFIGURE:-}" == "$tag" ]] && { echo "CMake Error: stub"; exit 1; }
exit 0
S
chmod +x "$TMP/bin/cmake"

# run_matrix <name> [VAR=value ...]: runs the script in its own out dir; sets OUT, RC, OUTDIR, STATE.
run_matrix() {
    local name=$1; shift
    OUTDIR=$TMP/$name/out; STATE=$TMP/$name/state
    mkdir -p "$STATE"
    OUT=$(env "$@" PATH="$TMP/bin:$PATH" STUB_STATE="$STATE" JNEXT_BUILD_MATRIX_DIR="$OUTDIR" \
          JNEXT_BUILD_JOBS=1 bash "$SCRIPT" 2>&1)
    RC=$?
}
trees() { find "$OUTDIR" -mindepth 1 -maxdepth 1 -type d | wc -l; }
logs()  { find "$OUTDIR" -maxdepth 1 -name '*.log' | wc -l; }
builds() { grep -c '^build ' "$STATE/calls"; }

run_matrix ok
[[ $RC -eq 0 && $(trees) -eq 0 && $(logs) -eq 4 ]]; row BMX-01 $((! $?)) "all pass: exit 0, no tree left, four logs kept (rc=$RC trees=$(trees) logs=$(logs))"

# Every build saw only its own tree: the sibling listing of each build call is exactly that tree.
bad=0
while read -r tag rest; do
    [[ "$(echo "$rest" | xargs)" == "${tag%:}" ]] || bad=1
done < "$STATE/siblings"
[[ $bad -eq 0 && $(wc -l < "$STATE/siblings") -eq 4 ]]; row BMX-02 $((! $?)) "one tree at a time during the builds"

run_matrix enospc STUB_FAIL_BUILD=qtON_dbgOFF
[[ $RC -eq 1 && "$OUT" == *"ld: final link failed: No space left on device"* && $(trees) -eq 0 \
   && $(builds) -eq 4 && $(logs) -eq 4 && -f "$OUTDIR/qtON_dbgOFF.log" ]] \
   && grep -q "final link failed: No space left on device" "$OUTDIR/qtON_dbgOFF.log"; row BMX-03 $((! $?)) "ENOSPC ld line shown, exit 1, tree gone, all four built (rc=$RC trees=$(trees) builds=$(builds))"

run_matrix conf STUB_FAIL_CONFIGURE=qtOFF_dbgON
[[ $RC -eq 1 && $(trees) -eq 0 && $(builds) -eq 3 && $(logs) -eq 4 ]] \
   && grep -q "CMake Error: stub" "$OUTDIR/qtOFF_dbgON.log"; row BMX-04 $((! $?)) "configure failure: exit 1, tree gone, other three built (rc=$RC trees=$(trees) builds=$(builds))"

run_matrix undef STUB_FAIL_BUILD=qtON_dbgON STUB_FAIL_KIND=undef
[[ $RC -eq 1 && "$OUT" == *"undefined reference to"* && $(trees) -eq 0 ]]; row BMX-05 $((! $?)) "undefined reference lines still shown (rc=$RC)"

run_matrix many STUB_FAIL_BUILD=qtON_dbgON STUB_FAIL_KIND=many
[[ $RC -eq 1 && "$OUT" == *"final link failed: No space left on device"* ]]; row BMX-06 $((! $?)) "ENOSPC line shown behind more than 15 error: lines (rc=$RC)"

run_matrix mem STUB_FAIL_BUILD=qtON_dbgON STUB_FAIL_KIND=mem
[[ $RC -eq 1 && "$OUT" == *"final link failed: memory exhausted"* ]]; row BMX-07 $((! $?)) "a non-ENOSPC final link failed line is shown (rc=$RC)"

run_matrix loc LC_ALL=es_ES.UTF-8
[[ $RC -eq 0 && $(sort -u "$STATE/locale") == "C" ]]; row BMX-08 $((! $?)) "children run under LC_ALL=C (saw: $(sort -u "$STATE/locale" | tr '\n' ' '))"

run_matrix locunset -u LC_ALL LANG=es_ES.UTF-8
[[ $RC -eq 0 && $(sort -u "$STATE/locale") == "C" ]]; row BMX-09 $((! $?)) "children run under LC_ALL=C with LC_ALL unset and LANG=es_ES.UTF-8 (saw: $(sort -u "$STATE/locale" | tr '\n' ' '))"

run_matrix open STUB_FAIL_BUILD=qtON_dbgON STUB_FAIL_KIND=open
[[ $RC -eq 1 && "$OUT" == *"cannot open output file jnext: No space left on device"* ]]; row BMX-10 $((! $?)) "ld's cannot-open-output ENOSPC line is shown (rc=$RC)"

finish
