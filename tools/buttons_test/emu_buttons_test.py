#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Anne Jan Brouwer
# SPDX-FileCopyrightText: 2026 Renze Nicolai
# SPDX-License-Identifier: MIT
"""The buttons outside apps, without the menu, on the emulator
(tools/emu/headless.py). C and D (the brightness) are in
tools/brightness_test.

Next: a press of B (x / back) starts the next stop in the ring of the name
tag, then every animation and text in store order, then the name tag
again. Apps are not in the ring: an app keeps B for itself, so a press
that started one would end the stepping. From the name tag or the host's
drawing (custom mode) it starts the first animation or text; with none in
the store, the name tag stays. It acts on the press. In an app, B is the
app's; a press that went down in the menu or an app does not step.

Sleep: a tap of A (menu) puts the badge in standby on the release (a hold
opens the menu). Not with another button down during it, and not in an
app. Any button wakes the badge, and that press does nothing else.

Animation apps (HH_ANIMATION(), apps/hhapp.h, such as heart) are in the
ring of B, and in one the firmware keeps the buttons as for a stored
animation: B the next, C / D the brightness, a tap of A standby, A held
for 0.7 s the menu.

  python3 tools/buttons_test/emu_buttons_test.py
"""
import os
import subprocess
import sys
import tempfile
import time

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "emu"))
from headless import *  # noqa: E402,F403

CLEAR, STOP = 0x05, 0x26
MODE_CUSTOM, MODE_ITEM, MODE_APP, MODE_NAMETAG = 1, 2, 3, 4
TYPE_APP = 2
NAME = "BOB"
failures = 0


def check(cond, what):
    global failures
    print(("ok    " if cond else "FAIL  ") + what)
    if not cond:
        failures += 1


def text(s):
    """A text item (nametag.h): plain, 10 columns a second"""
    return b"HHT1" + bytes([10, 1, 0, 0]) + s.encode()


def animation():
    """A one-frame LA04 animation, from the web interface's encoder"""
    js = """
const fs = require('fs'), vm = require('vm'), path = require('path');
const ctx = {}; vm.createContext(ctx);
for (const f of ['layout_data.js', 'compression.js'])
    vm.runInContext(fs.readFileSync(path.join(process.argv[1], f), 'utf8'), ctx);
const frame = new Array(384).fill(0);
for (let i = 0; i < 208; i += 3) frame[i] = 255;
process.stdout.write(Buffer.from(vm.runInContext('compressPattern', ctx)({ fps: 10, frames: [frame] }, { quantBits: 1 })));
"""
    return subprocess.run(["node", "-e", js, os.path.join(ROOT, "webui")], check=True, capture_output=True).stdout


def app(name):
    return open(os.path.join(ROOT, "apps", "build", name + ".hhapp"), "rb").read()


def state(e):
    """(mode, running item) from the status reply"""
    r = e.usb(QUERY)
    return r[0], r[4]


def next_(e):
    """A press of B (x / back)"""
    e.press(BTN_B)
    time.sleep(0.05)


def brightness(e):
    return e.usb(QUERY)[1]


def menu(e, hold=0.8):
    """Holds A until the menu opens (1 s in an app), and lets go"""
    e.buttons(BTN_A)
    time.sleep(hold)
    e.buttons(0)
    time.sleep(0.15)


def run(e):
    e.wait_frames()
    e.set_name(NAME)
    # Apps first, between and last: the case of a badge with mostly apps
    check(e.store(TYPE_APP, "SNAKE", app("snake"))[2] == 0, "store SNAKE (item 0, an app)")
    check(e.store(TYPE_TEXT, "ONE", text("ONE"))[2] == 0, "store ONE (item 1, a text)")
    check(e.store(TYPE_APP, "NAMETAG", app("nametag"))[2] == 0, "store NAMETAG (item 2, an app)")
    check(e.store(TYPE_ANIMATION, "ANIM", animation())[2] == 0, "store ANIM (item 3, an animation)")
    check(e.store(TYPE_TEXT, "TWO", text("TWO"))[2] == 0, "store TWO (item 4, a text)")
    check(e.store(TYPE_APP, "SNAKE2", app("snake"))[2] == 0, "store SNAKE2 (item 5, an app)")
    e.usb(STOP)
    time.sleep(0.2)
    check(state(e)[0] == MODE_NAMETAG and shows_still(e.wait_frames(), NAME), "the name tag shows %s" % NAME)

    # The ring: name tag, ONE, ANIM, TWO, name tag; the apps are skipped
    e.buttons(BTN_B)
    time.sleep(0.15)
    check(state(e) == (MODE_ITEM, 1), "B down: ONE, the first text, on the press (the SNAKE app before it is skipped)")
    time.sleep(0.6)
    e.buttons(0)
    time.sleep(0.1)
    check(state(e) == (MODE_ITEM, 1), "B held for 0.75 s and released: still ONE (one step per press)")
    next_(e)
    check(state(e) == (MODE_ITEM, 3), "from ONE, B: ANIM (the NAMETAG app is skipped)")
    next_(e)
    check(state(e) == (MODE_ITEM, 4), "from ANIM, B: TWO")
    time.sleep(0.2)
    check(shows_still(e.wait_frames(), "TWO"), "and the grid shows TWO")
    next_(e)
    check(state(e)[0] == MODE_NAMETAG, "from TWO, B: the name tag again (the SNAKE2 app is skipped)")
    time.sleep(0.2)
    check(shows_still(e.wait_frames(), NAME), "and the grid shows %s" % NAME)
    next_(e)
    check(state(e) == (MODE_ITEM, 1), "B there: the first text again, ONE")

    # C and D are the brightness, not the ring
    level = brightness(e)
    e.press(BTN_D)
    e.press(BTN_C)
    check(state(e) == (MODE_ITEM, 1) and brightness(e) == level, "D then C: ONE stays, the brightness is back where it was")

    # An app keeps B. Leave it as a person does: hold A, then NAME TAG in
    # the menu (it opens on NAMETAG, item 2: C three times goes back past
    # ONE and SNAKE to NAME TAG). From there B starts the first text, not
    # the item after the app.
    e.usb(ITEM_RUN, 2, 0)
    time.sleep(0.15)
    check(state(e) == (MODE_APP, 2), "the host starts the NAMETAG app")
    next_(e)
    check(state(e) == (MODE_APP, 2), "in the app, B is the app's: NAMETAG still runs")
    menu(e, 1.2)
    for _ in range(3):
        e.press(BTN_C)
    e.press(BTN_A)
    time.sleep(0.15)
    check(state(e)[0] == MODE_NAMETAG, "hold A, NAME TAG in the menu: the name tag")
    next_(e)
    check(state(e) == (MODE_ITEM, 1), "B there: ONE, the first text (not ANIM, the item after the app)")

    # The menu has B while it is open: a press there does not step after it
    menu(e, 1.0)
    e.buttons(BTN_B)
    time.sleep(0.1)
    e.buttons(BTN_B | BTN_A)
    time.sleep(1.0)  # hold A: the menu closes, B still down
    e.buttons(0)
    time.sleep(0.2)
    check(state(e) == (MODE_ITEM, 1), "B pressed in the menu, released after it closed: ONE stays")

    # A press of B that went down in an app does not step when the badge
    # comes back from the app
    e.usb(ITEM_RUN, 0, 0)  # SNAKE
    time.sleep(0.15)
    e.buttons(BTN_B)
    time.sleep(0.1)
    e.usb(STOP)
    time.sleep(0.1)
    e.buttons(0)
    time.sleep(0.15)
    check(state(e)[0] == MODE_NAMETAG, "B down in SNAKE, STOP, B up on the name tag: no step")

    # From the host's drawing: the first animation or text
    check(e.usb(CLEAR)[0] == MODE_CUSTOM, "CLEAR: the host's custom mode")
    next_(e)
    check(state(e) == (MODE_ITEM, 1), "B there: ONE, the first text (not the SNAKE app)")


def run_apps_only(e):
    """A store of apps only: B has nothing to step to"""
    e.wait_frames()
    e.set_name(NAME)
    check(e.store(TYPE_APP, "SNAKE", app("snake"))[2] == 0, "apps only: store SNAKE (item 0)")
    check(e.store(TYPE_APP, "NAMETAG", app("nametag"))[2] == 0, "apps only: store NAMETAG (item 1)")
    e.usb(STOP)
    time.sleep(0.2)
    next_(e)
    time.sleep(0.2)
    check(state(e)[0] == MODE_NAMETAG and shows_still(e.wait_frames(), NAME), "apps only: B on the name tag changes nothing")
    check(e.usb(CLEAR)[0] == MODE_CUSTOM, "apps only: CLEAR, the host's custom mode")
    next_(e)
    time.sleep(0.2)
    check(state(e)[0] == MODE_NAMETAG and shows_still(e.wait_frames(), NAME), "apps only: B there gives the name tag, no app")


def run_unplayable(e):
    """An animation the store takes (it checks the LA04 magic and length)
    but the player cannot start: B skips it, and the items after it stay
    in the ring"""
    e.wait_frames()
    e.set_name(NAME)
    check(e.store(TYPE_TEXT, "ONE", text("ONE"))[2] == 0, "unplayable: store ONE (item 0, a text)")
    check(e.store(TYPE_ANIMATION, "BAD", b"LA04" + bytes(8))[2] == 0, "unplayable: store BAD (item 1, no frames)")
    check(e.store(TYPE_TEXT, "TWO", text("TWO"))[2] == 0, "unplayable: store TWO (item 2, a text)")
    e.usb(STOP)
    time.sleep(0.2)
    next_(e)
    check(state(e) == (MODE_ITEM, 0), "unplayable: B on the name tag: ONE")
    next_(e)
    check(state(e) == (MODE_ITEM, 2), "unplayable: from ONE, B: TWO (BAD cannot start, so it is skipped)")
    next_(e)
    check(state(e)[0] == MODE_NAMETAG, "unplayable: from TWO, B: the name tag")


def shows(e, text):
    """The text on the grid, standing still or scrolling"""
    frame = e.wait_frames()
    return shows_still(frame, text) or scroll_offset(frame, text) is not None


def run_anim_app(e):
    """An animation app (heart) is in the ring, and the firmware keeps its
    buttons; another app (snake) is not, and keeps its own"""
    e.wait_frames()
    e.set_name(NAME)
    check(e.store(TYPE_TEXT, "ONE", text("ONE"))[2] == 0, "anim app: store ONE (item 0, a text)")
    check(e.store(TYPE_APP, "HEART", app("heart"))[2] == 0, "anim app: store HEART (item 1, an animation app)")
    check(e.store(TYPE_APP, "SNAKE", app("snake"))[2] == 0, "anim app: store SNAKE (item 2, an app)")
    check(e.store(TYPE_TEXT, "TWO", text("TWO"))[2] == 0, "anim app: store TWO (item 3, a text)")
    e.usb(STOP)
    time.sleep(0.2)

    next_(e)
    check(state(e) == (MODE_ITEM, 0), "anim app: B on the name tag: ONE")
    next_(e)
    check(state(e) == (MODE_APP, 1), "anim app: from ONE, B: HEART")
    next_(e)
    check(state(e) == (MODE_ITEM, 3), "anim app: from HEART, B: TWO (the SNAKE app is skipped)")
    next_(e)
    check(state(e)[0] == MODE_NAMETAG, "anim app: from TWO, B: the name tag")

    # In HEART, C and D are the brightness, as on the name tag
    e.usb(ITEM_RUN, 1, 0)
    time.sleep(0.15)
    e.usb(0x32, 64)  # BRIGHTNESS
    e.press(BTN_C)
    check(brightness(e) == 32 and state(e) == (MODE_APP, 1), "anim app: C in HEART: 32, HEART still runs")
    e.press(BTN_D)
    e.press(BTN_D)
    check(brightness(e) == 128 and state(e) == (MODE_APP, 1), "anim app: D twice in HEART: 128")

    # A tap of A: standby, and HEART goes on after
    sleeps = e.sleeps
    e.press(BTN_A)
    check(wait_for(lambda: e.asleep, 0.5), "anim app: a tap of A in HEART: standby")
    time.sleep(0.2)
    e.press(BTN_B)
    check(wait_for(lambda: not e.asleep, 0.5), "anim app: B wakes the badge")
    time.sleep(0.3)
    check(state(e) == (MODE_APP, 1) and e.sleeps == sleeps + 1, "anim app: HEART goes on (the waking B does not step)")

    # A held for 0.7 s opens the menu, as outside apps (not 1 s, as in an app)
    e.buttons(BTN_A)
    time.sleep(0.85)
    e.buttons(0)
    check(wait_for(lambda: shows(e, "HEART"), 1.0), "anim app: A held 0.85 s in HEART: the menu, at HEART")
    check(not e.asleep and e.sleeps == sleeps + 1, "anim app: and no standby")
    menu(e, 0.8)  # hold A: the menu closes, HEART goes on
    time.sleep(0.2)
    check(state(e) == (MODE_APP, 1) and not e.asleep, "anim app: the menu closed: HEART still runs")

    # SNAKE is an app: B, C and D are its own
    e.usb(ITEM_RUN, 2, 0)
    time.sleep(0.15)
    for key in (BTN_B, BTN_C, BTN_D):
        e.press(key)
    check(state(e) == (MODE_APP, 2) and brightness(e) == 128, "anim app: B, C and D in SNAKE: still SNAKE, the brightness as it was")
    e.press(BTN_A)
    time.sleep(0.3)
    check(not e.asleep and e.sleeps == sleeps + 1, "anim app: a tap of A in SNAKE: no standby")


def wait_for(cond, seconds):
    end = time.time() + seconds
    while time.time() < end:
        if cond():
            return True
        time.sleep(0.02)
    return False


def run_sleep(e):
    """A tap of A outside apps: standby; any button wakes the badge, and
    what ran goes on"""
    e.wait_frames()
    e.set_name(NAME)
    check(e.store(TYPE_TEXT, "ONE", text("ONE"))[2] == 0, "sleep: store ONE (item 0, a text)")
    check(e.store(TYPE_APP, "SNAKE", app("snake"))[2] == 0, "sleep: store SNAKE (item 1, an app)")
    e.usb(STOP)
    time.sleep(0.2)
    check(not e.asleep and state(e)[0] == MODE_NAMETAG, "sleep: the name tag, awake")

    e.buttons(BTN_A)
    time.sleep(0.2)
    check(not e.asleep, "sleep: A down: not yet (it acts on the release)")
    e.buttons(0)
    check(wait_for(lambda: e.asleep, 0.5), "sleep: A released: standby")
    time.sleep(0.2)
    e.press(BTN_B)
    check(wait_for(lambda: not e.asleep, 0.5), "sleep: B wakes the badge")
    time.sleep(0.3)
    check(state(e)[0] == MODE_NAMETAG and shows_still(e.wait_frames(), NAME),
          "sleep: and the name tag goes on (the waking press of B does not step to ONE)")

    tap_a = lambda: e.press(BTN_A)  # noqa: E731
    tap_a()
    check(wait_for(lambda: e.asleep, 0.5), "sleep: another tap of A: standby")
    time.sleep(0.2)
    tap_a()
    check(wait_for(lambda: not e.asleep, 0.5), "sleep: a tap of A wakes the badge")
    time.sleep(0.4)
    check(not e.asleep and e.sleeps == 2, "sleep: and that press does not put it back in standby")

    menu(e, 0.8)
    time.sleep(0.2)
    check(not e.asleep and e.sleeps == 2, "sleep: A held: the menu, no standby")
    menu(e, 0.8)  # hold A: the menu closes
    time.sleep(0.2)
    check(not e.asleep and e.sleeps == 2, "sleep: the hold that closes the menu: no standby either")

    e.buttons(BTN_A)
    time.sleep(0.1)
    e.buttons(BTN_A | BTN_B)
    time.sleep(0.1)
    e.buttons(0)
    time.sleep(0.3)
    check(not e.asleep and e.sleeps == 2, "sleep: A with B down during it: no standby")

    e.usb(ITEM_RUN, 0, 0)
    time.sleep(0.15)
    check(state(e) == (MODE_ITEM, 0), "sleep: the host starts ONE")
    level = brightness(e)
    tap_a()
    check(wait_for(lambda: e.asleep, 0.5), "sleep: a tap of A while ONE plays: standby")
    e.press(BTN_C)
    check(wait_for(lambda: not e.asleep, 0.5), "sleep: C wakes the badge")
    time.sleep(0.3)
    check(state(e) == (MODE_ITEM, 0), "sleep: ONE still plays")
    check(brightness(e) == level, "sleep: the waking press of C leaves the brightness")

    e.usb(ITEM_RUN, 1, 0)
    time.sleep(0.15)
    check(state(e) == (MODE_APP, 1), "sleep: the host starts SNAKE")
    tap_a()
    time.sleep(0.3)
    check(not e.asleep and e.sleeps == 3, "sleep: in the app, a tap of A is the app's: no standby")

    e.buttons(BTN_A)
    time.sleep(0.1)
    e.usb(STOP)  # A went down in the app, and comes up on the name tag
    time.sleep(0.1)
    e.buttons(0)
    time.sleep(0.3)
    check(state(e)[0] == MODE_NAMETAG and not e.asleep and e.sleeps == 3,
          "sleep: A down in the app, up on the name tag: no standby")


def main():
    with tempfile.TemporaryDirectory() as tmp:
        for test, flash in ((run, "flash.bin"), (run_apps_only, "apps_only.bin"),
                            (run_unplayable, "unplayable.bin"), (run_sleep, "sleep.bin"),
                            (run_anim_app, "anim_app.bin")):
            e = Emu(os.path.join(tmp, flash))
            try:
                test(e)
            finally:
                e.stop()
    print("%s  buttons: %d failures" % ("FAIL" if failures else "ok  ", failures))
    sys.exit(1 if failures else 0)


if __name__ == "__main__":
    main()
