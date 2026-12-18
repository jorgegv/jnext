# Shared by the zxnddma-*-func rows (GH #630). Sourced by their row scripts.
#
# The card's zxnDDMA examples are sjasmplus SOURCE only and their licence does not let this
# repository commit them (or a binary built from them). Each row extracts the .asm it needs
# from the run's own card clone, assembles it with the provisioned sjasmplus (make sjasmplus),
# and runs the NEX with --no-sdcard under a .jds script. Nothing the card holds is kept.
#
# Screenshots are 640x512; a Layer 2 320x256 pixel (x, y) is the 2x2 block at (2x, 2y).

# zdd_card_img: the run's clone of the SD card (read only here: mtools never writes it).
zdd_card_img() { printf '%s' "$RUN_DIR/sdcard/${SD_CARD_NAME}"; }

# zdd_build NAME DIR: extract examples/NAME.asm from the card and assemble DIR/NAME.nex + .sym.
# Prints a reason and returns 1 on any failure.
zdd_build() {
    local name=$1 dir=$2 img sjasm lba
    mkdir -p "$dir"
    img=$(zdd_card_img)
    [[ -f "$img" ]] || { echo "no card clone at $img"; return 1; }
    sjasm=$(bash "$PROJECT_DIR/test/provision-sjasmplus.sh" --print-path) \
        || { echo "sjasmplus is not provisioned (make sjasmplus)"; return 1; }
    lba=$(od -An -tu4 -j $((0x1BE + 8)) -N4 "$img" | tr -d ' ')
    mcopy -i "$img@@$(( ${lba:-0} * 512 ))" "::/docs/zxnDDMA/examples/$name.asm" "$dir/$name.asm" 2>"$dir/mcopy.err" \
        || { echo "mcopy of $name.asm failed: $(head -c 200 "$dir/mcopy.err")"; return 1; }
    ( cd "$dir" && LANG=C "$sjasm" --nologo --msg=none --sym="$name.sym" "$name.asm" >"$name.log" 2>&1 ) \
        || { echo "sjasmplus failed on $name.asm: $(head -c 300 "$dir/$name.log")"; return 1; }
    [[ -s "$dir/$name.nex" && -s "$dir/$name.sym" ]] \
        || { echo "sjasmplus produced no $name.nex / .sym"; return 1; }
}

# zdd_run NAME DIR JDS FRAMES [extra jnext args...]: run DIR/NAME.nex under JDS, log to DIR/NAME.run.log.
# The exit status is jnext's.
zdd_run() {
    local name=$1 dir=$2 jds=$3 frames=$4; shift 4
    ( cd "$dir" && LANG=C timeout --foreground --kill-after=5s 240s "$JNEXT" --headless --machine next --no-sdcard \
        "$@" --load "$dir/$name.nex" --map "$dir/$name.sym" --script "$jds" \
        --delayed-automatic-exit-frames "$frames" >"$dir/$name.run.log" 2>&1 )
}

# zdd_size SHOT: prints WxH.
zdd_size() { magick identify -format '%wx%h' "$1" 2>/dev/null; }

# zdd_crop SHOT X Y W H OUT: crop a Layer 2 (320x256) rectangle.
zdd_crop() { magick "$1" -crop "$(( $4 * 2 ))x$(( $5 * 2 ))+$(( $2 * 2 ))+$(( $3 * 2 ))" +repage "$6"; }

# zdd_ae A B: the number of differing pixels between two same-size images.
# A compare error (e.g. different sizes) prints "ERR", never a number a != 0 check could take for a difference.
zdd_ae() {
    local zae_n
    zae_n=$(compare -metric AE "$1" "$2" null: 2>&1 | awk '{print $1; exit}' || true)
    if [[ "$zae_n" =~ ^[0-9]+([.][0-9]+)?([eE][+-]?[0-9]+)?$ ]]; then awk -v n="$zae_n" 'BEGIN { printf "%d\n", n + 0.5 }'; else printf 'ERR %s\n' "$zae_n"; fi
}

# zdd_px SHOT X Y: the colour (RRGGBB) of Layer 2 pixel (X, Y).
zdd_px() { magick "$1" -format '%[hex:u.p{'"$(( $2 * 2 ))"','"$(( $3 * 2 ))"'}]' info: 2>/dev/null; }

# zdd_colours SHOT: the number of distinct colours.
zdd_colours() { magick "$1" -format '%k' info: 2>/dev/null; }

# zdd_rpx SHOT X Y: the colour (RRGGBB) of the RAW screenshot pixel (X, Y).
zdd_rpx() { magick "$1" -format '%[hex:u.p{'"$2"','"$3"'}]' info: 2>/dev/null; }

# zdd_distinct COLOUR...: the number of different values among the arguments.
zdd_distinct() { printf '%s\n' "$@" | sort -u | wc -l | tr -d ' '; }
