#!/usr/bin/env bash
# One functional test of the regression suite. Sourced by regression.sh (the
# driver); also directly executable — the lib then self-initializes and
# standalone_summary prints the totals.
# shellcheck source=test/00regression/test-functions.inc
set -euo pipefail
source "$(dirname "${BASH_SOURCE[0]}")/../test-functions.inc"

# GH #653 — debugger-script log targets, end to end through --script in headless:
#  (a) `log_target` truncates at load, `append` keeps; `log to` writes the rendered bytes only
#      (an explicit `\n`, no header, no added newline, nothing on stderr);
#  (b) a file that cannot be opened is a load error: exit 1 before the machine runs;
#  (c) a write that fails (/dev/full) is a run-time error: exit 1, named in the log.
if want jds-log-target-func; then
    begin_func jds-log-target-func
    fails=()
    d="$TMP_DIR/jds-log-target"
    rm -rf "$d"; mkdir -p "$d"
    jrun() {
        LANG=C timeout --foreground --kill-after=5s 60s "$JNEXT" --headless --machine 48k \
            "${SD_CARD_ARGS[@]}" --delayed-automatic-exit-frames 50 "$@" 2>&1
    }

    printf 'stale\n' > "$d/t1.txt"
    printf 'old\n' > "$d/t2.txt"
    cat > "$d/a.jds" <<JDS
log_target t1 "$d/t1.txt"
log_target t2 "$d/t2.txt" append
on frame 5 do
    log to t1 "x=%04X y=%-4d|\n", 0xBEEF, 7
    log to t2 "two\n"
end
on frame 10 do exit 0 end
JDS
    rc=0
    out=$(jrun --script "$d/a.jds") || rc=$?
    [[ $rc -eq 0 ]] || fails+=("a: exit $rc")
    [[ "$(cat "$d/t1.txt"; echo end)" == $'x=BEEF y=7   |\nend' ]] || fails+=("a: t1 is not the one truncated, formatted line")
    [[ "$(cat "$d/t2.txt"; echo end)" == $'old\ntwo\nend' ]] || fails+=("a: t2 is not old + two")
    if grep -qF "x=BEEF" <<<"$out"; then fails+=("a: a targeted line reached the log"); fi

    printf 'log_target t "%s/no-such-dir/x"\non frame 1 do log "ran" end\n' "$d" > "$d/b.jds"
    rc=0
    out=$(jrun --script "$d/b.jds") || rc=$?
    [[ $rc -eq 1 ]] || fails+=("b: exit $rc")
    grep -qF "cannot open" <<<"$out" || fails+=("b: no 'cannot open' in the log")
    if grep -qF "[jds F:" <<<"$out"; then fails+=("b: something ran"); fi

    cat > "$d/c.jds" <<'JDS'
log_target f "/dev/full"
on frame 5 do log to f "x" end
JDS
    rc=0
    out=$(jrun --script "$d/c.jds") || rc=$?
    [[ $rc -eq 1 ]] || fails+=("c: exit $rc")
    grep -qF "SCRIPT ERROR" <<<"$out" || fails+=("c: no SCRIPT ERROR")
    grep -qF "cannot write" <<<"$out" || fails+=("c: no 'cannot write'")

    if [[ ${#fails[@]} -eq 0 ]]; then
        pass_row " (log_target truncates or appends, log to writes the bytes only; an unopenable file is a load error, a failing write a run-time error: exit 1)"
    else
        fail_row " (${fails[*]})"
    fi
fi

[[ "${BASH_SOURCE[0]}" != "$0" ]] || standalone_summary
