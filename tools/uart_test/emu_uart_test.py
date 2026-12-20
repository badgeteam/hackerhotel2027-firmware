#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Anne Jan Brouwer
# SPDX-License-Identifier: MIT
"""The UART on J3 (uart_*, HH_API_VERSION 10) on an emulated badge
(tools/emu/headless.py), with the test app tools/uart_test/uart_app.c.

  python3 tools/uart_test/emu_uart_test.py UART_APP.hhapp
"""
import os
import sys
import tempfile
import time

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "emu"))
from headless import *  # noqa: E402,F403

TYPE_APP = 2
STOP = 0x26
RING = 31  # uart_app.c: HH_UART_BUFFER(31)

failures = 0


def check(cond, what):
    global failures
    print(("ok    " if cond else "FAIL  ") + what)
    if not cond:
        failures += 1


def wait_for(cond, seconds=5):
    end = time.time() + seconds
    while time.time() < end:
        if cond():
            return True
        time.sleep(0.01)
    return False


def reports(emu):
    """The app's "UARTTEST <what> <number>" lines: [(what, number)]"""
    words = [line.split() for line in list(emu.log)]
    return [(w[1], int(w[2])) for w in words if len(w) == 3 and w[0] == "UARTTEST"]


def answers(emu, what, want, name):
    """Sends what (a list for uart()), and checks what the badge sends back"""
    before = len(emu.uart_sent)
    for w in what:
        emu.uart(w)
    wait_for(lambda: len(emu.uart_sent) - before >= len(want))
    time.sleep(0.05)  # and nothing after it
    got = emu.uart_sent[before:]
    check(got == want, "%s (got %r)" % (name, got if len(got) < 80 else len(got)))


def run(emu, app):
    emu.uart(b"nobody listens")  # the UART is closed
    check(emu.store(TYPE_APP, "uarttest", app)[2] == 0, "the test app is stored and runs")
    want = [("closed-write", 0), ("closed-read", 0), ("stack", 0), ("past-the-end", 0), ("small", 0), ("slow", 0),
            ("fast", 0), ("open", 1), ("write", 2)]
    check(wait_for(lambda: len(reports(emu)) >= len(want)), "it reports all its first calls")
    for w, got in zip(want, reports(emu)):
        check(got == w, "%s returns %d (got %s)" % (w + (got,)))
    check(wait_for(lambda: emu.uart_sent == b"hi"), "it sends hi, and did not hear what came before it")

    answers(emu, [b"hello"], b"hello", "bytes come in and go out")
    answers(emu, [bytes([0, 255, 127, 128])], bytes([0, 255, 127, 128]), "0 and 255 are bytes like any other")
    answers(emu, [b"ab", "break", b"cd"], b"ab<1cd", "a break, at its place between the bytes")
    answers(emu, ["break", "break", "break", b"x"], b"<1x", "a long break is one event")
    answers(emu, [b"a", "error", b"b"], b"a<3b", "a bad byte is dropped, an event in its place")
    answers(emu, ["lost", b"b"], b"U<2b", "an overrun: the byte before it, the event, then the next")
    for i in range(20):  # many times round the ring, in uneven steps
        text = bytes((i * 17 + k) % 64 + 128 for k in range(1 + i * 7 % 29))
        if i % 5 == 4:
            answers(emu, [text, "break"], text + b"<1", "round the ring, %d and a break" % len(text))
        else:
            answers(emu, [text], text, "round the ring, %d" % len(text))

    before = len(emu.uart_sent)
    emu.uart(b"!")
    wait_for(lambda: len(emu.uart_sent) > before)
    emu.uart(bytes(range(65, 65 + RING + 9)))  # 9 too many while it does not read
    time.sleep(0.4)
    answers(emu, [b"z"], b"<2z", "after a full ring: lost, then the next byte")
    check(emu.uart_sent[before:] == b"!" + bytes(range(65, 65 + RING)) + b"<2z", "a full ring keeps the %d first" % RING)

    before = len(emu.uart_sent)
    emu.uart(b"#")
    check(wait_for(lambda: ("many", 62) in reports(emu)), "of 200 bytes at once it takes what fits behind the #")
    check(wait_for(lambda: len(emu.uart_sent) == before + 63), "and those all go out")

    emu.press(BTN_A, 1100)  # the menu over the app: the app waits, the ring fills
    emu.press(BTN_A)        # and closes
    answers(emu, [b"back"], b"back", "after the menu it goes on")

    before = len(emu.uart_sent)
    emu.uart(b"$")
    time.sleep(0.3)
    emu.uart(b"asleep")
    time.sleep(0.2)
    emu.press(BTN_B)  # it wakes
    time.sleep(0.2)
    answers(emu, [b"awake"], b"awake", "after standby it goes on")
    check(emu.uart_sent[before:] == b"$<2awake", "what came in during standby is lost, and the app knows")

    emu.uart(b"~")
    check(wait_for(lambda: reports(emu)[-2:] == [("again", 1), ("no-tx", 0)]), "open again to receive only: writes nothing")

    emu.usb(STOP)
    time.sleep(0.1)
    before = len(emu.uart_sent)
    emu.uart(b"x" * 400)  # no app: this must not go into its RAM
    emu.usb(ITEM_RUN, 0, 0)
    check(wait_for(lambda: emu.uart_sent[before:] == b"hi"), "stopped, and started again: the UART is closed in between")


def main():
    app = open(sys.argv[1], "rb").read()
    with tempfile.TemporaryDirectory() as tmp:
        emu = Emu(os.path.join(tmp, "flash.bin"))
        try:
            run(emu, app)
        finally:
            emu.stop()
    print("%s  UART: %d failures" % ("FAIL" if failures else "ok  ", failures))
    sys.exit(1 if failures else 0)


if __name__ == "__main__":
    main()
