#!/usr/bin/env python3
"""Dump the badge's boot ROM: the CH643's whole system flash, 0x1FFF0000 ..
0x1FFF0CFF (3328 bytes, CH643RM 1.2 and table 20-1), the bootloader WCH
put there. Over USB with the firmware's MEM_READ command (0x42,
webusb_protocol.h), 56 bytes at a time. Needs pyusb (pip install pyusb).

  tools/dump_bootrom.py                    writes bootrom.bin
  tools/dump_bootrom.py -o FILE            writes FILE
  tools/dump_bootrom.py --serial SERIAL    picks one of several badges

Close or disconnect the web interface first: only one program can talk to
the badge at a time.
"""
import argparse
import hashlib
import os
import struct
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from badge import Badge  # noqa: E402

BOOTROM_BASE = 0x1FFF0000
BOOTROM_SIZE = 0x0D00  # 3K + 256
MEM_READ = 0x42
CHUNK = 56  # MEM_READ_MAX: a 64-byte reply less the 8 status bytes


class DumpError(Exception):
    pass


def read(badge, addr, length):
    """length bytes from addr, with one MEM_READ"""
    r = badge.transfer(bytes([MEM_READ]) + struct.pack("<IB", addr, length), 2000)
    if len(r) < 8:
        raise DumpError("0x%08X: a short reply (%d bytes)" % (addr, len(r)))
    if r[2]:
        raise DumpError("0x%08X: the badge refused to read %d bytes there (result %d)" % (addr, length, r[2]))
    if len(r) != 8 + length:
        # firmware from before MEM_READ ignores the command: 8 bytes, result 0
        raise DumpError("the badge's firmware has no MEM_READ (0x42): update the firmware")
    return r[8:]


def dump(badge, base=BOOTROM_BASE, size=BOOTROM_SIZE, progress=None):
    out = bytearray()
    while len(out) < size:
        n = min(CHUNK, size - len(out))
        out += read(badge, base + len(out), n)
        if progress:
            progress(len(out), size)
    return bytes(out)


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("--serial", help="the badge with this serial number, when more than one is plugged in")
    p.add_argument("-o", "--output", default="bootrom.bin", help="the file to write (default bootrom.bin)")
    args = p.parse_args()

    badge = Badge(args.serial)
    tty = sys.stderr.isatty()

    def progress(done, total):
        if tty:
            print("\r%4d / %d bytes" % (done, total), end="", file=sys.stderr, flush=True)

    try:
        data = dump(badge, progress=progress)
    except DumpError as e:
        if tty:
            print(file=sys.stderr)
        sys.exit(str(e))
    if tty:
        print(file=sys.stderr)
    with open(args.output, "wb") as f:
        f.write(data)
    print("boot ROM 0x%08X .. 0x%08X, %d bytes, from badge %s -> %s" % (
        BOOTROM_BASE, BOOTROM_BASE + BOOTROM_SIZE - 1, len(data), badge.serial, args.output))
    print("sha256 %s" % hashlib.sha256(data).hexdigest())
    if len(set(data)) == 1:
        print("warning: every byte is 0x%02X: the chip may not let the firmware read its boot ROM" % data[0],
              file=sys.stderr)


if __name__ == "__main__":
    main()
