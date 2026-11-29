#!/usr/bin/env bash
# Make the pinned NextZXOS distribution ZIP available locally, verified, and print its path.
#
# usage: sd-distro-fetch.sh          prints the zip's path on stdout and exits 0 when a zip whose
#                                    sha256 is the pinned one is in place; exits 1, printing
#                                    nothing, when none could be obtained (jnext's own provisioner
#                                    then makes its own download attempt, as it always did);
#                                    exits 2 when the pin cannot be read
#
# Why: specnext.com sometimes serves GitHub runners a body that is not the zip, and every job whose
# ~1 GB patched-image cache entry was evicted failed there. CI now caches this 69 MB ZIP once (key
# flatpak-source-<zip name>-<sha256>, path .flatpak-builder/downloads/<sha256>, shared by every job and OS); each job derives its card
# from it with jnext's own provisioning (tools/sd-master-ensure.sh points JNEXT_SDCARD_DISTRO_URL
# at the file). Order, first that works:
#   1. the zip already in $JNEXT_SD_DISTRO_DIR (a CI cache hit, or an earlier run): no network
#   2. the mirror (address $JNEXT_SD_MIRROR_URL, a secret in CI, never printed; no default), only when
#      JNEXT_SD_MIRROR_URL, JNEXT_SD_MIRROR_USER and JNEXT_SD_MIRROR_PASSWORD are all set and non-empty
#      (HTTP Basic; forks, pull requests and local runs have none, so they skip it)
#   3. specnext.com (kDistroUrl), up to 4 attempts
# Every candidate must hash to the pin; a mirror file that does not is reported loudly, naming both
# hashes, and discarded, and the next source is tried.
#
# The pin (file name and sha256) is read from src/core/sdcard_provisioner.cpp, the one place it is
# written (minimal_card::kDistribution; the URL is sdcard::kDistroUrl). Credentials are read from
# the environment, unset at once, and handed to curl on its standard input as a config ("-K -"):
# never on a command line, in a URL, or in a file.
#
# Test seams: JNEXT_SD_DISTRO_SRC (the source file read for the pin), JNEXT_SD_DISTRO_DIR,
# JNEXT_SD_MIRROR_URL, JNEXT_SD_SPECNEXT_URL, JNEXT_SD_FETCH_SLEEP (a command run as `<cmd> <seconds>`
# between attempts, default sleep). Portable to bash 3.2 (macOS).
set -u
export LC_ALL=C LANG=C

PROJECT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
src=${JNEXT_SD_DISTRO_SRC:-$PROJECT_DIR/src/core/sdcard_provisioner.cpp}
mirror=${JNEXT_SD_MIRROR_URL:-}
nap=${JNEXT_SD_FETCH_SLEEP:-sleep}
user=${JNEXT_SD_MIRROR_USER:-}
pass=${JNEXT_SD_MIRROR_PASSWORD:-}
unset JNEXT_SD_MIRROR_USER JNEXT_SD_MIRROR_PASSWORD JNEXT_SD_MIRROR_URL

say() { echo "sd-distro-fetch: $*" >&2; }

sha256_of() {
    if command -v sha256sum >/dev/null 2>&1; then sha256sum "$1" | cut -d' ' -f1
    else shasum -a 256 "$1" | cut -d' ' -f1; fi
}

# The pin: kDistribution's 2nd (file) and 4th (zip sha256) initializer; the URL from kDistroUrl.
want=$(awk '
    /^const Pins kDistribution = \{/ { on = 1; n = 0; next }
    on && /^\};/ { exit }
    on { s = $0; gsub(/^[ \t]+|[ \t]*,[ \t]*$/, "", s); n++; if (n == 4) { gsub(/"/, "", s); print s } }' "$src" 2>/dev/null)
name=$(awk '
    /^const Pins kDistribution = \{/ { on = 1; n = 0; next }
    on && /^\};/ { exit }
    on { s = $0; gsub(/^[ \t]+|[ \t]*,[ \t]*$/, "", s); n++; if (n == 2) { gsub(/"/, "", s); print s } }' "$src" 2>/dev/null)
url=$(sed -n '/^const char\* const kDistroUrl =$/{n;s#^ *"\(.*\)";$#\1#p;}' "$src" 2>/dev/null)
url=${JNEXT_SD_SPECNEXT_URL:-$url}
if ! [[ "$want" =~ ^[0-9a-f]{64}$ && "$name" =~ ^[A-Za-z0-9._-]+\.zip$ && -n "$url" ]]; then
    say "ERROR: cannot read the pinned distribution (file, sha256, URL) from $src"
    exit 2
fi
dir=${JNEXT_SD_DISTRO_DIR:-$PROJECT_DIR/.flatpak-builder/downloads/$want}   # flatpak-builder's own download layout, which the Flatpak job caches
dest="$dir/$name"

if [ -f "$dest" ]; then
    if [ "$(sha256_of "$dest")" = "$want" ]; then
        say "$name already present (sha256 $want), no download"
        printf '%s\n' "$dest"
        exit 0
    fi
    say "WARNING: $dest does not hash to the pin; discarding it"
    rm -f "$dest"
fi
mkdir -p "$dir" || { say "ERROR: cannot create $dir"; exit 1; }
part="$dest.part.$$"
# no leftover part file, and no empty directory (a cache save of one would poison the key)
trap 'rm -f "$part"; rmdir "$dir" 2>/dev/null' EXIT

curl_common=(--fail --silent --show-error --location --connect-timeout 30 --speed-limit 1024 --speed-time 30 --output "$part")
command -v curl >/dev/null 2>&1 || { say "ERROR: curl not found"; exit 1; }

# accept <label>: the candidate in $part is the pinned zip -> move it into place, print its path
accept() {
    local got
    got=$(sha256_of "$part")
    if [ "$got" = "$want" ]; then
        mv "$part" "$dest" && { say "$name fetched from $1 (sha256 verified)"; printf '%s\n' "$dest"; return 0; }
    fi
    say "ERROR: the file from $1 is not the pinned distribution $name: sha256 $got, pinned $want ($(wc -c < "$part" | tr -d ' ') bytes); discarded"
    rm -f "$part"
    return 1
}

if [ -n "$mirror" ] && [ -n "$user" ] && [ -n "$pass" ]; then
    rm -f "$part"
    # the config carries the secret on curl's stdin only; \ and " are escaped for curl's config syntax
    esc_u=${user//\\/\\\\}; esc_u=${esc_u//\"/\\\"}
    esc_p=${pass//\\/\\\\}; esc_p=${esc_p//\"/\\\"}
    if printf 'user = "%s:%s"\n' "$esc_u" "$esc_p" | curl -K - "${curl_common[@]}" "$mirror" 2>/dev/null; then   # stderr dropped: curl names the host in some errors
        accept "the mirror" && exit 0
    else
        say "WARNING: the mirror fetch failed; trying specnext.com"
        rm -f "$part"
    fi
else
    say "no mirror address or credentials set: the mirror is skipped"
fi
unset user pass esc_u esc_p

attempt=0; wait_s=2
while :; do
    rm -f "$part"
    if curl "${curl_common[@]}" "$url" && accept "$url"; then exit 0; fi
    [ "$attempt" -lt 3 ] || break
    attempt=$((attempt + 1))
    say "attempt $attempt of 4 from $url failed; retry in $wait_s s"
    $nap "$wait_s"
    wait_s=$((wait_s * 2))
done
say "no verified copy of $name could be obtained (cache, mirror and specnext.com tried)"
exit 1
