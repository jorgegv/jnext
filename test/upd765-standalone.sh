#!/usr/bin/env bash
# upd765-standalone.sh [<work-dir>]
#
# Checks that src/upd765 stands on its own: copies its tracked files out of the
# source tree, builds them there with nothing else, runs the three suites and
# compares their row counts with test/unit-tests.conf, runs the README's
# program, checks every #include, compiles each public header alone and links
# the controller and the medium each without the other layers.
# The last step is the check's own contract: a planted include must fail it.
set -euo pipefail

root=$(cd "$(dirname "$0")/.." && pwd)
work=${1:-$root/build/upd765-standalone}
cxx=${CXX:-c++}
jobs=${JOBS:-4}

die() { echo "upd765-standalone: FAIL: $*" >&2; exit 1; }

# Standard headers the library and its tests may use: no files, streams,
# threads, clocks or random numbers.
allowed=" algorithm array cstddef cstdint cstdio cstdlib cstring functional initializer_list map memory new optional string tuple utility vector "

# Print every #include of the tree at $1 that is neither the library's own nor
# allowed.
bad_includes() {
    local tree=$1 file line name
    while IFS= read -r file; do
        while IFS= read -r line; do
            name=${line#*include}
            name=${name#"${name%%[![:space:]]*}"}
            case $name in
                '<'*)
                    name=${name#<}; name=${name%%>*}
                    [[ $allowed == *" $name "* ]] || echo "${file#"$tree"/}: <$name>"
                    ;;
                '"'*)
                    name=${name#\"}; name=${name%%\"*}
                    [[ -f $tree/include/$name || -f $(dirname "$file")/$name ||
                       ($file == "$tree"/test/* && -f $tree/src/$name) ]] ||
                        echo "${file#"$tree"/}: \"$name\""
                    ;;
                *) echo "${file#"$tree"/}: $line" ;;
            esac
        done < <(grep -E '^[[:space:]]*#[[:space:]]*include' "$file" || true)
    done < <(find "$tree" -name '*.h' -o -name '*.cpp' | LC_ALL=C sort)
}

rm -rf "$work"
mkdir -p "$work/copy" "$work/planted"
(cd "$root" && git ls-files -z -- src/upd765 | xargs -0 -r cp --parents -t "$work/copy")
lib=$work/copy/src/upd765
[[ -f $lib/CMakeLists.txt ]] || die "no tracked src/upd765"

found=$(bad_includes "$lib")
[[ -z $found ]] || die "includes from outside the library:"$'\n'"$found"

launcher=()
command -v ccache >/dev/null && launcher=(-DCMAKE_CXX_COMPILER_LAUNCHER=ccache)
cmake -S "$lib" -B "$work/build" -DCMAKE_BUILD_TYPE=Release "${launcher[@]}" >"$work/configure.log" 2>&1 ||
    die "configure; see $work/configure.log"
cmake --build "$work/build" --parallel "$jobs" >"$work/build.log" 2>&1 || die "build; see $work/build.log"

for suite in upd765_controller_test upd765_medium_test upd765_drive_test; do
    rows=$(awk -v s="$suite" '$1 == s { print $2 }' "$root/test/unit-tests.conf")
    [[ -n $rows ]] || die "$suite is not in test/unit-tests.conf"
    log=$work/$suite.log
    timeout --foreground --kill-after=5s 600s "$work/build/test/$suite" >"$log" 2>&1 ||
        { cat "$log"; die "$suite failed"; }
    want=$(printf 'Total: %4d  Passed: %4d  Failed: %4d  Skipped: %4d' "$rows" "$rows" 0 0)
    grep -qxF -- "$want" "$log" || { cat "$log"; die "$suite: expected $rows rows, all passing"; }
done

timeout --foreground --kill-after=5s 60s "$work/build/upd765_readme" >"$work/readme.log" 2>&1 ||
    { cat "$work/readme.log"; die "the README's program failed"; }

flags=(-std=c++17 -Wall -Wextra -Werror "-I$lib/include")
for header in "$lib"/include/upd765/*.h; do
    printf '#include "upd765/%s"\n' "${header##*/}" |
        "$cxx" "${flags[@]}" -fsyntax-only -x c++ - || die "${header##*/} does not compile alone"
done

cat >"$work/only_controller.cpp" <<'CPP'
#include "upd765/controller.h"
struct NoDrive : upd765::DriveBus {
    upd765::DriveLines lines(unsigned, upd765::Clock) override { return {}; }
    void step(unsigned, bool, upd765::Clock) override {}
    void head_load(unsigned, bool, upd765::Clock) override {}
    upd765::Clock next_index(unsigned, upd765::Clock) override { return upd765::kNever; }
    bool next_mark(unsigned, unsigned, upd765::Encoding, upd765::Clock, upd765::Clock,
                   upd765::Mark&) override { return false; }
    upd765::Cell read(unsigned, unsigned, upd765::Encoding, upd765::Clock at) override
    { return {at, at + 128, 0}; }
    upd765::Cell write(unsigned, unsigned, upd765::Encoding, upd765::Clock at, std::uint8_t v,
                       upd765::Write) override { return {at, at + 128, v}; }
};
int main()
{
    NoDrive bus;
    upd765::Controller fdc(bus);
    return fdc.read_status(100) == 0x80 ? 0 : 1;
}
CPP
cat >"$work/only_medium.cpp" <<'CPP'
#include "upd765/image.h"
int main()
{
    const auto file = upd765::write_dsk(upd765::Disk::formatted({}));
    return upd765::read_dsk(file.bytes.data(), file.bytes.size()).disk ? 0 : 1;
}
CPP
for only in controller medium; do
    "$cxx" "${flags[@]}" "$work/only_$only.cpp" "$work/build/libupd765_$only.a" -o "$work/only_$only" ||
        die "the $only does not link on its own"
    timeout --foreground --kill-after=5s 60s "$work/only_$only" || die "the $only program failed"
done

# Contract: an include of something outside the library is refused.
cp -r "$lib" "$work/planted/upd765"
printf '#include "core/log.h"\n' >>"$work/planted/upd765/src/drive.cpp"
[[ -n $(bad_includes "$work/planted/upd765") ]] || die "a planted include was accepted"

echo "upd765-standalone: PASS"
