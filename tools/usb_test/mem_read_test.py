#!/usr/bin/env python3
"""MEM_READ (0x42, webusb_protocol.h) and tools/dump_bootrom.py.

tools/dump_bootrom.py against a stand-in badge: it reads the whole boot
ROM in order, 56 bytes at a time, and stops with a message when the badge
refuses or has older firmware. Then the firmware on the emulator
(tools/emu/headless.py): there it refuses every read, also a malformed
one, with result 1 and the 8 status bytes only, and goes on as before.

  python3 tools/usb_test/mem_read_test.py
"""
import os
import struct
import sys
import tempfile

here = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(here, ".."))
sys.path.insert(0, os.path.join(here, "..", "emu"))
import dump_bootrom  # noqa: E402
from headless import Emu  # noqa: E402

failures = 0


def check(cond, what):
    global failures
    print(("ok    " if cond else "FAIL  ") + what)
    if not cond:
        failures += 1


class FakeBadge:
    """Replies as the firmware does, from `memory` at `base`. old: firmware
    from before MEM_READ (it ignores the command). refuse: this address."""

    def __init__(self, base, memory, old=False, refuse=None):
        self.base, self.memory, self.old, self.refuse = base, memory, old, refuse
        self.reads = []

    def transfer(self, data, timeout):
        status = bytearray([4, 255, 0, 0, 0xFF, 0xFF, 128, 9])
        if self.old or data[0] != 0x42:
            return bytes(status)
        addr, n = struct.unpack("<IB", data[1:6])
        self.reads.append((addr, n))
        off = addr - self.base
        if addr == self.refuse or not 1 <= n <= 56 or off < 0 or off + n > len(self.memory):
            status[2] = 1
            return bytes(status)
        return bytes(status) + self.memory[off:off + n]


def refused(f):
    try:
        f()
    except dump_bootrom.DumpError as e:
        return str(e)
    return None


def script_tests():
    rom = bytes((i * 7 + (i >> 8)) & 0xFF for i in range(dump_bootrom.BOOTROM_SIZE))
    fake = FakeBadge(dump_bootrom.BOOTROM_BASE, rom)
    check(dump_bootrom.dump(fake) == rom, "dump_bootrom: the whole boot ROM, byte for byte")
    check(all(n <= 56 and n % 4 == 0 and a % 4 == 0 for a, n in fake.reads),
          "dump_bootrom: at most 56 bytes a read, whole words (%d reads)" % len(fake.reads))
    check([a for a, _ in fake.reads] == list(range(0x1FFF0000, 0x1FFF0D00, 56)),
          "dump_bootrom: 0x1FFF0000 .. 0x1FFF0CFF in order")
    msg = refused(lambda: dump_bootrom.dump(FakeBadge(dump_bootrom.BOOTROM_BASE, rom, old=True)))
    check(msg is not None and "update the firmware" in msg, "dump_bootrom: older firmware: %s" % msg)
    msg = refused(lambda: dump_bootrom.dump(FakeBadge(dump_bootrom.BOOTROM_BASE, rom, refuse=0x1FFF0070)))
    check(msg is not None and "0x1FFF0070" in msg, "dump_bootrom: a refused read: %s" % msg)


def emu_tests():
    with tempfile.TemporaryDirectory() as tmp:
        e = Emu(os.path.join(tmp, "flash.bin"))
        try:
            e.wait_frames()
            before = e.usb(0xFF)
            for what, packet in [
                ("the boot ROM", b"\x42" + struct.pack("<IB", 0x1FFF0000, 56)),
                ("SRAM, one byte", b"\x42" + struct.pack("<IB", 0x20000000, 1)),
                ("an unmapped address", b"\x42" + struct.pack("<IB", 0x30000000, 4)),
                ("57 bytes", b"\x42" + struct.pack("<IB", 0x20000000, 57)),
                ("0 bytes", b"\x42" + struct.pack("<IB", 0x20000000, 0)),
                ("no length", b"\x42\x00\x00\x00\x20"),
                ("nothing after the command", b"\x42"),
            ]:
                r = e.usb(*packet)
                check(len(r) == 8 and r[2] == 1, "emulator: MEM_READ %s: refused, 8 bytes (%s)" % (what, r.hex()))
            after = e.usb(0xFF)
            check(after == before, "emulator: QUERY after it: the same status as before")
        finally:
            e.stop()


def main():
    script_tests()
    emu_tests()
    if failures:
        sys.exit("%d failed" % failures)
    print("all ok")


if __name__ == "__main__":
    main()
