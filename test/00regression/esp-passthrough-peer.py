#!/usr/bin/env python3
"""The peer half of `esp-passthrough-func` (GH #650).

A tiny stand-in for a NextBestNetwork file server, written from the wire
behaviour of the `.nbnget` dot command as observed, so the row needs no
internet and no third-party server code. It serves ONE file over ONE TCP
connection:

    guest -> "GET <name>\\n"
    peer  -> version byte 2, u32 size, u32 blocks, u16 remainder (all
             little-endian), the file name, a NUL
    then, for each full 4096-byte block: guest -> "!\\r\\n" (or "<\\r\\n" =
    retry), peer -> 4096 bytes + a checksum byte (sum of the block mod 256);
    guest -> "!\\r\\n", peer -> the remainder bytes + a checksum byte;
    guest -> "!\\r\\n" (the final acknowledgement).

It binds the host's RFC1918 address (the emulated ESP denies loopback by
design, doc/design/ESP01-EMULATOR-DESIGN.md section 8.2), picks an ephemeral
port, and writes `<ip> <port>` to the ready file once it listens. A host with
no RFC1918 address exits 3 and the shell SKIPs the row.

Everything the guest sent is logged as `RX <hex>`, so the row can assert the
exact byte stream (and that `+++` never reaches the peer). The manifest file
gets `<name> <sha256>` of the served file.

Usage: esp-passthrough-peer.py <ready.txt> <manifest.txt>
"""

import hashlib
import os
import random
import socket
import struct
import sys
import time

NAME = "pt.bin"
BLOCK = 4096
FULL_BLOCKS = 3
REMAINDER = 123
WATCHDOG_S = 180


def log(msg):
    print(msg)
    sys.stdout.flush()


def local_ipv4():
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    try:
        s.connect(("192.0.2.1", 9))   # routing state only; nothing is sent
        return s.getsockname()[0]
    except OSError:
        return None
    finally:
        s.close()


def is_rfc1918(ip):
    try:
        p = [int(x) for x in ip.split(".")]
    except (AttributeError, ValueError):
        return False
    if len(p) != 4:
        return False
    return (p[0] == 10 or (p[0] == 172 and 16 <= p[1] <= 31)
            or (p[0] == 192 and p[1] == 168))


def make_file():
    # Deterministic and incompressible-looking: every byte value occurs, and a
    # dropped, duplicated or reordered byte changes the sha256.
    rng = random.Random(650)
    return bytes(rng.randrange(256) for _ in range(FULL_BLOCKS * BLOCK + REMAINDER))


def chunk_with_checksum(data):
    return data + bytes([sum(data) & 0xFF])


def serve(conn, data):
    """Serve one client. Returns True when the transfer was acknowledged."""
    blocks = [data[i * BLOCK:(i + 1) * BLOCK] for i in range(FULL_BLOCKS)]
    tail = data[FULL_BLOCKS * BLOCK:]
    rx = b""
    sent_header = False
    step = 0            # next chunk to send: 0..FULL_BLOCKS-1 blocks, FULL_BLOCKS the tail
    last = None
    finished = False
    conn.settimeout(1.0)
    deadline = time.time() + WATCHDOG_S
    while time.time() < deadline:
        try:
            got = conn.recv(4096)
        except socket.timeout:
            continue
        if not got:
            log("peer: client closed")
            return finished
        log("RX %s" % got.hex())
        rx += got
        while True:
            if not sent_header:
                nl = rx.find(b"\n")
                if nl < 0:
                    break
                line, rx = rx[:nl], rx[nl + 1:]
                log("peer: command %r" % line)
                if line != b"GET " + NAME.encode():
                    conn.sendall(b"E")   # a letter: not a protocol version byte
                    return False
                hdr = bytes([2]) + struct.pack("<IIH", len(data), FULL_BLOCKS, REMAINDER)
                conn.sendall(hdr + NAME.encode() + b"\0")
                log("TX header %d bytes" % (len(hdr) + len(NAME) + 1))
                sent_header = True
                continue
            end = rx.find(b"\r\n")
            if end < 0:
                break
            cmd, rx = rx[:end], rx[end + 2:]
            log("peer: status line %r" % cmd)
            # The card's `.nbnget` may follow the status byte with extra text
            # (a block counter): only the first byte is the status.
            status = cmd[:1]
            if status == b"<" and last is not None:
                conn.sendall(last)
                log("TX resend %d bytes" % len(last))
            elif status == b"!" and step <= FULL_BLOCKS:
                chunk = blocks[step] if step < FULL_BLOCKS else tail
                last = chunk_with_checksum(chunk)
                conn.sendall(last)
                log("TX chunk %d: %d bytes" % (step, len(last)))
                step += 1
            elif status == b"!":
                log("peer: final acknowledgement")
                finished = True
            else:
                log("peer: unexpected %r" % cmd)
    log("peer: watchdog expired")
    return finished


def main(argv):
    ready_path, manifest_path = argv[1], argv[2]
    ip = local_ipv4()
    if not is_rfc1918(ip):
        log("no RFC1918 IPv4 on this host (got %r); the ESP address policy denies "
            "loopback, so there is nowhere to listen" % (ip,))
        return 3
    data = make_file()
    srv = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    srv.bind((ip, 0))
    srv.listen(1)
    port = srv.getsockname()[1]
    with open(manifest_path, "w") as f:
        f.write("%s %s\n" % (NAME, hashlib.sha256(data).hexdigest()))
    with open(ready_path, "w") as f:    # written LAST: the shell waits for it
        f.write("%s %d\n" % (ip, port))
    log("peer: listening on %s:%d, serving %s (%d bytes)" % (ip, port, NAME, len(data)))

    parent = os.getppid()
    deadline = time.time() + WATCHDOG_S
    srv.settimeout(1.0)
    while time.time() < deadline and os.getppid() == parent:
        try:
            conn, addr = srv.accept()
        except socket.timeout:
            continue
        log("peer: connection from %s:%d" % addr)
        try:
            ok = serve(conn, data)
            log("peer: transfer %s" % ("complete" if ok else "NOT complete"))
        finally:
            conn.close()
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
