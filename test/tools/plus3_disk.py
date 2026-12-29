#!/usr/bin/env python3
"""Test disks and typed input for the +3 floppy rows (GH #657). Nothing here is third party.

    plus3_disk.py boot FILE         a +3 disk whose boot sector is our own program
    plus3_disk.py blank FILE        a formatted, empty +3 disk
    plus3_disk.py type FILE LINE... a jnext script that picks "+3 BASIC" in the +3 menu and types
                                    each LINE with ENTER; prints the frame of the last key

The disks are standard DSK images: 40 tracks, one side, nine 512-byte sectors R = 1..9. The +3 ROM
starts a disk whose first sector adds up to 3 (mod 256): it loads it at 0xFE00 and jumps to
0xFE10 (+3 manual, chapter 8 part 27). Our program there turns the border red and writes
"FLOPPY-BOOT OK" to the magic port 0xCAFE.
"""
import sys

TRACK = 256 + 9 * 512


def disk(boot=None):
    head = bytearray(256)
    head[0:34] = b"MV - CPCEMU Disk-File\r\nDisk-Info\r\n"
    head[0x30] = 40
    head[0x31] = 1
    head[0x32:0x34] = TRACK.to_bytes(2, "little")
    out = bytes(head)
    for c in range(40):
        info = bytearray(256)
        info[0:12] = b"Track-Info\r\n"
        info[0x10] = c
        info[0x14:0x18] = bytes([2, 9, 0x4E, 0xE5])
        for i in range(9):
            info[0x18 + 8 * i:0x18 + 8 * i + 4] = bytes([c, 0, i + 1, 2])
        data = bytearray(b"\xe5" * (9 * 512))
        if c == 0 and boot:
            data[0:512] = boot
        out += bytes(info) + bytes(data)
    return out


def boot_sector():
    message = b"FLOPPY-BOOT OK\n\0"
    # di / ld a,2 / out (0xFE),a / ld bc,0xCAFE
    code = bytes([0xF3, 0x3E, 0x02, 0xD3, 0xFE, 0x01, 0xFE, 0xCA])
    # ld hl,message / loop: ld a,(hl) / or a / jr z,done / out (c),a / inc hl / jr loop / done: jr $
    loop = bytes([0x7E, 0xB7, 0x28, 0x05, 0xED, 0x79, 0x23, 0x18, 0xF7, 0x18, 0xFE])
    at = 0xFE10 + len(code) + 3 + len(loop)
    code += bytes([0x21, at & 0xFF, at >> 8]) + loop + message
    sector = bytearray(512)
    # The disk specification of a +3 format disk (+3DOS), then the program at offset 16.
    sector[0:10] = bytes([0, 0, 40, 9, 2, 1, 3, 2, 0x2A, 0x52])
    sector[16:16 + len(code)] = code
    sector[15] = (3 - sum(sector)) % 256
    return bytes(sector)


def typed(lines):
    symbol = {":": "z", '"': "p", ",": "n"}
    out = []
    frame = 200

    def key(name, wait=10):
        nonlocal frame
        out.append(f'on frame {frame} do press "{name}" for 4 end')
        frame += wait

    # The +3 menu: cursor down to "+3 BASIC", ENTER.
    out.append(f'on frame {frame} do press "ext:down" end')
    out.append(f'on frame {frame + 6} do release "ext:down" end')
    frame += 30
    key("enter", 150)
    last = frame
    for line in lines:
        for c in line:
            if c in symbol:      # SYMBOL SHIFT (matrix 7,1) held around the key
                out.append(f'on frame {frame} do press "7,1" end')
                frame += 4
                key(symbol[c])
                out.append(f'on frame {frame} do release "7,1" end')
                frame += 6
            else:
                key("space" if c == " " else c)
        last = frame
        key("enter", 500)       # a +3DOS command spins the drive up and reads or writes
    return "\n".join(out) + "\n", last


def main(argv):
    if len(argv) >= 3 and argv[1] in ("boot", "blank"):
        with open(argv[2], "wb") as f:
            f.write(disk(boot_sector() if argv[1] == "boot" else None))
        return 0
    if len(argv) >= 3 and argv[1] == "type":
        script, last = typed(argv[3:])
        with open(argv[2], "w", encoding="ascii") as f:
            f.write(script)
        print(last)
        return 0
    print(__doc__, file=sys.stderr)
    return 2


if __name__ == "__main__":
    sys.exit(main(sys.argv))
