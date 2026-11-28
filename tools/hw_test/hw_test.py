#!/usr/bin/env python3
"""Hardware test: runs against a real badge on USB, in about a minute, and
puts the badge back as it was. Not part of tools/run_tests.sh or CI: it
needs a badge. Run it before you merge a firmware pull request, with the
badge on USB and the web interface disconnected.

  tools/hw_test/hw_test.sh                  every section
  tools/hw_test/hw_test.sh usb ir           only these sections
  tools/hw_test/hw_test.sh --no-banana      every section but banana
  tools/hw_test/hw_test.sh --serial SERIAL  one of several badges

Sections:
  usb     USB edge cases, as hosts and Chrome's WebUSB do them: SET_CONFIGURATION
          and SET_INTERFACE again, SET_FEATURE (a stall), CLEAR_FEATURE(ENDPOINT_HALT)
          (a known failure, #91), release and claim, commands without reading the
          replies, a cancelled IN read, descriptors during traffic, odd lengths,
          USB bus resets idle and during traffic
  fuzz    random and malformed commands: every one gets a reply, and the badge's
          own items stay as they were
  store   fills the free space of the item store, deletes in random order, again
  ir      an app (irtx.c) sends a NEC frame, a packet, a shot and a raw frame; the
          badge's own receiver hears them (the raw IR log, command 0x50), and the
          marks and spaces must be within IR_TOLERANCE of nominal
  banana  with a Hacker Hotel 2025 banana on USB (239a:80f4, CircuitPython, in its
          mode 0, pointed at the badge): the banana's text shots reach an app on
          the badge (shotrx.c), the badge's text shots reach the banana, and a shoot
          from the badge hits it. That takes one of the banana's 5 lives (at most 3,
          if its "Hit!" goes missing): hold its btn1 after game over. Skipped
          without a banana, or with --no-banana.

It builds its two test apps with the RISC-V GCC (PREFIX, as the Makefiles),
stores them, runs them and deletes them again. At the end, also when a
section fails, the badge's items, boot item, name and brightness are as
before. It never sends STORE_ERASE (0x20), PATTERN_BEGIN (0x10) or BOOT_ROM
(0x40), and it deletes only items it added (after the badge's own). It
never prints the owner's name. Needs pyusb, and pyserial for the banana.
"""
import argparse
import os
import random
import signal
import subprocess
import sys
import tempfile
import threading
import time

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.join(HERE, "..", "..")
sys.path.insert(0, os.path.join(ROOT, "tools"))
import badge as badge_py  # noqa: E402  (tools/badge.py: the Badge class)

SECTIONS = ["usb", "fuzz", "store", "ir", "banana"]
NONE = 0xFF
EP_OUT, EP_IN = badge_py.EP_OUT, badge_py.EP_IN
BANANA_VID, BANANA_PID = 0x239A, 0x80F4
# Commands never sent: STORE_ERASE, PATTERN_BEGIN and BOOT_ROM would lose the
# badge's items or leave the firmware; ITEM_DELETE only for items we added;
# IR_SHOT only on purpose (a banana counts hits); 0x52 is kept free.
FORBIDDEN = {0x10, 0x20, 0x27, 0x40, 0x51, 0x52}
IR_TOLERANCE = 0.12  # each mark and space within 12 % of nominal
BANANA_HIT_TRIES = 3  # at most this many of the banana's 5 lives per run


# --- Results -----------------------------------------------------------------

class Results:
    def __init__(self):
        self.rows = []  # (section, check, status, seconds, note)

    def add(self, section, check, status, seconds, note=""):
        self.rows.append((section, check, status, seconds, note))
        print("%-5s  %-6s %-48s %s" % (status, section, check, note), flush=True)

    def failed(self):
        return any(r[2] == "FAIL" for r in self.rows)

    def table(self):
        row = "%-7s %-48s %-6s %6s  %s"
        lines = ["", row % ("section", "check", "result", "time", "note")]
        for sec, check, status, secs, note in self.rows:
            lines.append(row % (sec, check, status, "%.1fs" % secs, note))
        counts = {}
        for r in self.rows:
            counts[r[2]] = counts.get(r[2], 0) + 1
        total = sum(r[3] for r in self.rows)
        lines.append("%d checks: %s, %.0f s" % (len(self.rows), ", ".join(
            "%d %s" % (counts[k], k.lower()) for k in ("PASS", "FAIL", "XFAIL", "XPASS", "SKIP") if k in counts), total))
        return "\n".join(lines)


class Check:
    """with Check(results, section, name) as c: ... c.note = "..."; raise
    Failure / Skip / KnownFailure to report; any other exception fails it."""
    def __init__(self, results, section, name):
        self.results, self.section, self.name, self.note = results, section, name, ""

    def __enter__(self):
        self.t0 = time.monotonic()
        return self

    def __exit__(self, kind, e, tb):
        secs = time.monotonic() - self.t0
        if kind is None:
            self.results.add(self.section, self.name, "PASS", secs, self.note)
        elif issubclass(kind, Skip):
            self.results.add(self.section, self.name, "SKIP", secs, str(e))
        elif issubclass(kind, KnownFailure):
            self.results.add(self.section, self.name, "XFAIL", secs, str(e))
        elif issubclass(kind, UnexpectedPass):
            self.results.add(self.section, self.name, "XPASS", secs, str(e))
        elif issubclass(kind, KeyboardInterrupt):
            self.results.add(self.section, self.name, "FAIL", secs, "interrupted")
            return False
        else:
            msg = str(e) if issubclass(kind, Failure) else "%s: %s" % (kind.__name__, e)
            self.results.add(self.section, self.name, "FAIL", secs, msg)
        return True


class Failure(Exception):
    pass


class Skip(Exception):
    pass


class KnownFailure(Exception):
    pass


class UnexpectedPass(Exception):
    pass


# --- The badge ---------------------------------------------------------------

class Conn:
    """The badge, through tools/badge.py's Badge; reopen() after a USB
    bus reset finds the same badge by its serial number."""
    def __init__(self, serial):
        self.serial = serial
        self.b = badge_py.Badge(serial)
        if self.b.serial not in ("?", "001"):
            self.serial = self.b.serial  # find this one again after a reset

    @property
    def dev(self):
        return self.b.dev

    def reopen(self, wait=15):
        import usb.core
        import usb.util
        try:
            usb.util.dispose_resources(self.b.dev)
        except Exception:  # noqa: BLE001  (gone already)
            pass
        end = time.monotonic() + wait
        while time.monotonic() < end:
            devs = list(usb.core.find(find_all=True, idVendor=badge_py.VID, idProduct=badge_py.PID))
            if self.serial:
                devs = [d for d in devs if badge_py.serial_of(d).upper() == self.serial.upper()]
            if devs:
                for d in devs:
                    usb.util.dispose_resources(d)
                try:
                    self.b = badge_py.Badge(self.serial)
                    return
                except SystemExit:  # not ready yet
                    pass
            time.sleep(0.2)
        raise Failure("the badge did not come back on USB")

    def transfer(self, data, timeout=6000):
        return self.b.transfer(bytes(data), timeout)

    def status(self):
        return self.transfer([0xFF])

    def item(self, i):
        r = self.transfer([0x24, i])
        if r[2]:
            raise Failure("ITEM_INFO %d: result %d" % (i, r[2]))
        return (r[8], int.from_bytes(r[9:13], "little"), r[13:33].rstrip(b"\0"))

    def items(self):
        return [self.item(i) for i in range(self.status()[3])]

    def name(self):
        return self.transfer([0x30])[8:40]

    def drain(self):
        """Read whatever replies wait on the IN endpoint"""
        import usb.core
        try:
            while True:
                self.dev.read(EP_IN, 64, timeout=50)
        except usb.core.USBError:
            pass

    def add_item(self, kind, name, data, timeout=15000):
        """Stores an item (it starts, and becomes the boot item). Returns
        the first non-zero result, or 0."""
        r = self.transfer([0x21, kind] + list(name), timeout)
        if r[2]:
            return r[2]
        for off in range(0, len(data), 60):
            r = self.transfer([0x22] + list(data[off:off + 60]))
            if r[2]:
                return r[2]
        return self.transfer([0x23], timeout)[2]


class State:
    """What the run must leave as it found: the items (type, length, name),
    the boot item, the name and the brightness. Also what runs, put back
    as well as it can be, but not checked."""
    def __init__(self, conn):
        s = conn.status()
        self.mode, self.brightness, self.count, self.running, self.boot, self.free, self.api = (
            s[0], s[1], s[3], s[4], s[5], s[6], s[7])
        self.items = conn.items()
        self.name = conn.name()

    def differences(self, other):
        out = []
        if self.items != other.items:
            out.append(items_diff(self.items, other.items))
        if self.boot != other.boot:
            out.append("boot item %d before, %d now" % (self.boot, other.boot))
        if self.brightness != other.brightness:
            out.append("brightness %d before, %d now" % (self.brightness, other.brightness))
        if self.name != other.name:
            out.append("the name changed")  # never print the name itself
        if self.free != other.free:
            out.append("%d free pages before, %d now" % (self.free, other.free))
        return out

    def summary(self):
        return "%d items, boot item %s, brightness %d, %d free pages, name %d bytes, app API %d" % (
            self.count, "none" if self.boot == NONE else self.boot, self.brightness, self.free,
            len(self.name.rstrip(b"\0")), self.api)


def items_diff(before, now):
    """How two item lists differ, without the names (a text's name can be
    personal)"""
    for i, a in enumerate(before):
        b = now[i] if i < len(now) else None
        if a != b:
            what = "gone" if b is None else "type %d, %d bytes%s" % (b[0], b[1], ", another name" if a[2] != b[2] else "")
            return "items: %d before, %d now; item %d was type %d, %d bytes, now %s" % (
                len(before), len(now), i, a[0], a[1], what)
    return "items: %d before, %d now" % (len(before), len(now))


def own_items_check(conn, orig):
    """The badge's own items, before ours, must be as they were"""
    now = conn.items()
    if now[:len(orig.items)] != orig.items:
        raise Failure("the badge's own items changed: " + items_diff(orig.items, now[:len(orig.items)]))
    return now


def delete_own_items(conn, orig):
    """Deletes the items after the badge's own, newest first, and only when
    the badge's own are as they were: never an item we did not add."""
    own_items_check(conn, orig)
    while True:
        n = conn.status()[3]
        if n <= len(orig.items):
            return
        r = conn.transfer([0x27, n - 1], 15000)
        if r[2]:
            raise Failure("deleting our item %d: result %d" % (n - 1, r[2]))


def restore(conn, orig):
    """Puts the badge back: our items deleted, then the name, the
    brightness, the boot item and what ran. Writes only what changed. Each
    step is tried even when one before it failed."""
    errors = []

    def step(f):
        try:
            f()
        except Exception as e:  # noqa: BLE001
            errors.append(str(e) or type(e).__name__)

    def boot():
        if conn.status()[5] == orig.boot:
            return
        if orig.boot != NONE:
            conn.transfer([0x25, orig.boot, 1])
        else:
            # no boot item before: an item of ours becomes the boot item
            # when it is stored, and deleting it leaves none
            conn.add_item(3, b"HWT", b"HHT1" + bytes([10, 1, 0, 0]) + b"HW TEST")
            delete_own_items(conn, orig)

    def running():
        s = conn.status()
        if orig.running != NONE and orig.running < s[3]:
            if s[4] != orig.running or s[0] not in (2, 3):
                conn.transfer([0x25, orig.running, 0])
        elif s[0] != 4:
            conn.transfer([0x26])  # the name tag

    step(conn.drain)
    step(lambda: conn.transfer([0x26]))  # STOP: a test app stops
    step(lambda: delete_own_items(conn, orig))
    step(lambda: conn.name() != orig.name and conn.transfer([0x31] + list(orig.name.rstrip(b"\0"))))
    step(lambda: conn.status()[1] != orig.brightness and conn.transfer([0x32, orig.brightness]))
    step(boot)
    step(running)
    time.sleep(2)  # the main loop writes the settings once they settle (1 s)
    if errors:
        raise Failure("putting the badge back: " + "; ".join(errors))


# --- Building the test apps ----------------------------------------------------

def build_app(src, out_dir):
    """An app from tools/hw_test/SRC.c, as tools/charge_test/run.sh builds one"""
    prefix = os.environ.get("PREFIX", "riscv64-elf")
    base = os.path.splitext(os.path.basename(src))[0]
    elf, image = os.path.join(out_dir, base + ".elf"), os.path.join(out_dir, base + ".hhapp")
    apps = os.path.join(ROOT, "apps")
    try:
        subprocess.run([prefix + "-gcc", "-march=rv32imac", "-mabi=ilp32", "-Os", "-ffreestanding", "-fno-builtin",
                        "-nostdlib", "-msmall-data-limit=0", "-Wall", "-Wextra", "-I" + apps,
                        "-T", os.path.join(apps, "app.ld"), "-Wl,--no-relax", "-Wl,--no-warn-rwx-segments",
                        "-nostartfiles", "-o", elf, os.path.join(HERE, src), os.path.join(apps, "sdk.c")],
                       check=True, capture_output=True, text=True)
        subprocess.run([prefix + "-objcopy", "-O", "binary", "-j", ".image", elf, image],
                       check=True, capture_output=True, text=True)
    except FileNotFoundError:
        raise Failure("no %s-gcc: install the RISC-V GCC, or set PREFIX (CONTRIBUTING.md, Build)" % prefix)
    except subprocess.CalledProcessError as e:
        raise Failure("building %s failed: %s" % (src, (e.stderr or "").strip()[:300]))
    return open(image, "rb").read()


def run_app(conn, name, image):
    """Stores the app; it starts at once"""
    err = conn.add_item(2, name, image)
    if err:
        raise Failure("storing the app %s: result %d" % (name.decode(), err))


# --- Section usb ----------------------------------------------------------------

def query(dev, api):
    dev.write(EP_OUT, bytes([0xFF]), timeout=1000)
    r = bytes(dev.read(EP_IN, 64, timeout=1000))
    if r[7] != api:
        raise Failure("a wrong status reply: %s" % r.hex())
    return r


def health(conn, api):
    """EP0 GET_STATUS, then a fresh bulk status query"""
    try:
        conn.dev.ctrl_transfer(0x80, 0, 0, 0, 2, timeout=1000)
        conn.drain()
        query(conn.dev, api)
    except Failure:
        raise
    except Exception as e:  # noqa: BLE001
        raise Failure("USB broken after it: %r" % e)


def with_traffic(conn, api, action, seconds):
    """Runs action() while another thread sends status queries; returns the
    errors that thread saw"""
    stop, errors = threading.Event(), []

    def traffic():
        while not stop.is_set():
            try:
                query(conn.dev, api)
            except Exception as e:  # noqa: BLE001
                errors.append(repr(e))
                time.sleep(0.05)
    t = threading.Thread(target=traffic)
    t.start()
    time.sleep(seconds)
    try:
        action()
    finally:
        time.sleep(seconds)
        stop.set()
        t.join()
    return errors


def bus_reset(conn):
    import usb.core
    try:
        conn.dev.reset()
    except usb.core.USBError:
        pass  # the device went away mid-request: expected
    time.sleep(1.5)
    conn.reopen()


def section_usb(ctx):
    import usb.core
    import usb.util
    conn, api, R = ctx.conn, ctx.orig.api, ctx.results
    dev = lambda: conn.dev  # noqa: E731  (a bus reset gives a new device object)

    def set_configuration():
        dev().ctrl_transfer(0x00, 9, 1, 0, None, timeout=1000)

    def set_interface():
        try:
            dev().ctrl_transfer(0x01, 11, 0, 0, None, timeout=1000)
        except usb.core.USBError as e:
            return "stalled (%s): allowed for alt 0" % e.strerror

    def set_feature():
        try:
            dev().ctrl_transfer(0x00, 3, 1, 0, None, timeout=1000)
        except usb.core.USBError as e:
            if e.errno == 32:
                return "stalled, as it must (no remote wakeup)"
            raise
        raise Failure("SET_FEATURE(DEVICE_REMOTE_WAKEUP) was accepted: it must stall")

    def clear_halt():
        problems = []
        for ep in (EP_OUT, EP_IN):
            try:
                dev().ctrl_transfer(0x02, 1, 0, ep, None, timeout=1000)
            except usb.core.USBError as e:
                problems.append("on 0x%02x: %s" % (ep, e.strerror or e))
        try:
            query(dev(), api)
        except usb.core.USBError as e:
            problems.append("the next reply was lost (%s)" % (e.strerror or e))
        if problems:
            raise KnownFailure("#91: " + "; ".join(problems))
        raise UnexpectedPass("unexpected pass: #91 looks fixed; make this a normal check")

    def release_claim():
        for _ in range(50):
            usb.util.release_interface(dev(), 0)
            usb.util.claim_interface(dev(), 0)
            query(dev(), api)

    def unread_replies():
        for _ in range(20):
            dev().write(EP_OUT, bytes([0xFF]), timeout=1000)

    def cancelled_read():
        try:
            dev().read(EP_IN, 64, timeout=30)
        except usb.core.USBError:
            pass
        usb.util.release_interface(dev(), 0)
        usb.util.claim_interface(dev(), 0)

    def descriptors():
        def burst():
            for _ in range(30):
                d = dev()
                d.ctrl_transfer(0x80, 6, 0x0100, 0, 18)
                d.ctrl_transfer(0x80, 6, 0x0200, 0, 255)
                d.ctrl_transfer(0x80, 6, 0x0F00, 0, 255)
                d.ctrl_transfer(0x80, 6, 0x0303, 0x0409, 255)
                d.ctrl_transfer(0xC0, 0x01, 0, 7, 255)
                d.ctrl_transfer(0xC0, 0x01, 1, 2, 255)
        errs = with_traffic(conn, api, burst, 0.2)
        if errs:
            raise Failure("%d bulk errors during it, the first %s" % (len(errs), errs[0]))

    def odd_lengths():
        for n in (1, 2, 8, 9, 63, 64, 65, 127, 128, 129, 161, 162, 200):
            dev().ctrl_transfer(0xC0, 0x01, 0, 7, n)
            dev().ctrl_transfer(0xC0, 0x01, 1, 2, n)
            dev().ctrl_transfer(0x80, 6, 0x0F00, 0, n)

    def reset_idle():
        bus_reset(conn)

    def reset_traffic():
        for i in range(10):
            stop = threading.Event()
            d = dev()

            def traffic():
                while not stop.is_set():
                    try:
                        query(d, api)
                    except Exception:  # noqa: BLE001  (the reset breaks it: expected)
                        time.sleep(0.05)
            t = threading.Thread(target=traffic)
            t.start()
            time.sleep(0.2)
            try:
                d.reset()
            except usb.core.USBError:
                pass
            stop.set()
            t.join()
            time.sleep(1.5)
            conn.reopen()
            try:
                health(conn, api)
            except Failure as e:
                raise Failure("after reset %d: %s" % (i + 1, e))
        return "10 resets"

    cases = [
        ("SET_CONFIGURATION 1 again (Chrome opens)", set_configuration),
        ("SET_INTERFACE 0, alt 0", set_interface),
        ("SET_FEATURE(DEVICE_REMOTE_WAKEUP) stalls", set_feature),
        ("CLEAR_FEATURE(ENDPOINT_HALT), both EPs", clear_halt),
        ("release + claim the interface x50", release_claim),
        ("20 commands, replies not read", unread_replies),
        ("a cancelled IN read (Chrome closes)", cancelled_read),
        ("descriptors during bulk traffic x30", descriptors),
        ("WebUSB, MS OS 2.0, BOS: odd lengths", odd_lengths),
        ("USB bus reset, idle", reset_idle),
        ("USB bus reset during traffic x10", reset_traffic),
    ]
    with Check(R, "usb", "health at the start"):
        health(conn, api)
    broken = False
    for name, f in cases:
        if broken:
            R.add("usb", name, "SKIP", 0, "USB broken by an earlier case")
            continue
        with Check(R, "usb", name) as c:
            c.note = f() or ""
            health(conn, api)
        try:  # also after a case that failed or is a known failure
            health(conn, api)
        except Failure as e:
            t0 = time.monotonic()
            try:  # a bus reset brings it back, for the other cases and sections
                bus_reset(conn)
                health(conn, api)
                R.add("usb", "  USB after it", "FAIL", time.monotonic() - t0, "%s; a bus reset fixed it" % e)
            except Exception as e2:  # noqa: BLE001
                R.add("usb", "  USB after it", "FAIL", time.monotonic() - t0, "%s; a bus reset did not help: %s" % (e, e2))
                broken = True


# --- Section fuzz ---------------------------------------------------------------

FUZZ_CMDS = [0x01, 0x02, 0x03, 0x05, 0x21, 0x22, 0x23, 0x24, 0x25, 0x26, 0x30, 0x31, 0x32, 0x41, 0x50, 0xFF, 0x11, 0x12]


def fuzz_packet(rnd, i, n_items):
    """One random or malformed command, or None to skip this step. Name
    and brightness writes (flash) only now and then; ITEM_RUN never makes
    an item the boot item."""
    kind = rnd.random()
    if kind < 0.6:
        cmd = rnd.choice(FUZZ_CMDS)
    elif kind < 0.9:
        cmd = rnd.randrange(256)
    else:
        pkt = bytearray(rnd.randrange(256) for _ in range(rnd.choice([1, 2, 63, 64])))
        cmd = pkt[0]
    if kind < 0.9:
        n = rnd.choice([0, 1, 2, 3, 5, 20, 21, 33, 59, 60, 61, 62, 63])
        args = bytes(rnd.randrange(256) for _ in range(n))
        if cmd == 0x21:  # a new item: keep it small, types 0 .. 4
            args = bytes([rnd.randrange(5)]) + bytes(rnd.choice(b"ABCXYZ") for _ in range(rnd.randrange(0, 24)))
        if cmd == 0x25 and rnd.random() < 0.5:  # run: often a valid index
            args = bytes([rnd.randrange(n_items + 2), 0])
        pkt = bytearray([cmd]) + args
    if cmd in FORBIDDEN:
        return None
    if cmd == 0x32 and i % 50:
        return None
    if cmd == 0x31 and i % 100:
        return None
    if cmd == 0x25 and len(pkt) >= 3:
        pkt[2] = 0
    return bytes(pkt)


def section_fuzz(ctx):
    import usb.core
    conn, orig, rnd = ctx.conn, ctx.orig, ctx.rnd
    with Check(ctx.results, "fuzz", "%d random commands, all replied" % ctx.args.fuzz) as c:
        t0, sent = time.monotonic(), 0
        try:
            for i in range(ctx.args.fuzz):
                pkt = fuzz_packet(rnd, i, len(orig.items))
                if pkt is None:
                    continue
                try:
                    conn.transfer(pkt)
                except usb.core.USBError as e:
                    raise Failure("no reply to %s: %r" % (pkt[:8].hex(), e))
                sent += 1
                if i % 250 == 0:
                    delete_own_items(conn, orig)  # also checks the badge's own items
        finally:
            conn.transfer([0x26])
            delete_own_items(conn, orig)
        c.note = "%d sent in %.0f s, own items unchanged" % (sent, time.monotonic() - t0)


# --- Section store ----------------------------------------------------------------

def section_store(ctx):
    conn, orig, rnd = ctx.conn, ctx.orig, ctx.rnd
    for rd in range(ctx.args.store_rounds):
        with Check(ctx.results, "store", "round %d: fill, delete in random order" % (rd + 1)) as c:
            added, err = [], 0
            try:
                while True:
                    name = b"HWT%d_%d" % (rd, len(added))
                    size = rnd.choice([10, 200, 250, 251, 500, 700])
                    text = b"HHT1" + bytes([10, 1, 0, 0]) + bytes(rnd.choice(b"ABCDEFGH ") for _ in range(size))
                    err = conn.add_item(3, name, text)
                    if err:
                        break
                    added.append((3, len(text), name))
                if err != 2:
                    raise Failure("storing item %d: result %d, not 2 (full)" % (len(added), err))
                full = conn.status()[6]
                mine = conn.items()[len(orig.items):]
                if mine != added:
                    raise Failure("our %d items do not read back as stored" % len(added))
                while conn.status()[3] > len(orig.items):
                    idx = rnd.randrange(len(orig.items), conn.status()[3])
                    r = conn.transfer([0x27, idx], 15000)
                    if r[2]:
                        raise Failure("deleting our item %d: result %d" % (idx, r[2]))
            finally:
                conn.transfer([0x26])
                delete_own_items(conn, orig)
            free = conn.status()[6]
            if free != orig.free:
                raise Failure("%d free pages after it, %d before" % (free, orig.free))
            c.note = "%d items until full (%d free pages left), own items unchanged" % (len(added), full)


# --- Section ir -------------------------------------------------------------------

def nec_bits(data):
    """Bytes as the bits on air, LSB of each byte first"""
    return [b >> k & 1 for b in data for k in range(8)]


def crc8(data):
    c = 0
    for b in data:
        c ^= b
        for _ in range(8):
            c = (c << 1 ^ 0x07 if c & 0x80 else c << 1) & 0xFF
    return c


def shot_crc(bits):
    """IrShot_Crc (ir_codec.c)"""
    c = 5
    for i in range(11, -1, -1):
        c = ((c << 1) ^ (3 if ((c >> 3) ^ (bits >> i)) & 1 else 0)) & 15
    return c


def shot_word(team, trigger, command, parameter):
    w = (team & 7) | (trigger & 1) << 3 | (command & 15) << 4 | (parameter & 15) << 8
    return w | shot_crc(w) << 12


def coded_frame(leader, mark, zero, one, bits):
    """Nominal marks and spaces of a pulse-distance frame (ir_codec.h)"""
    segs = list(leader)
    for b in bits:
        segs += [mark, one if b else zero]
    return segs + [mark]


PACKET = b"T" + bytes([5]) + b"HELLO"
IR_FRAMES = [  # what irtx.c sends, in order: name, nominal segments, bit count
    ("NEC frame", coded_frame((9000, 4500), 562, 562, 1687, nec_bits([0x00, 0xFF, 0x45, 0xBA])), 32),
    ("packet", coded_frame((4500, 2250), 562, 562, 1687, nec_bits(PACKET + bytes([crc8(PACKET)]))), 64),
    ("shot", coded_frame((8400, 4200), 526, 526, 1574, nec_bits(shot_word(0, 0, 0, 0).to_bytes(2, "little"))), 16),
    ("raw frame (40 kHz)", [2400, 600, 1200, 600, 600, 600, 1200, 600, 600], 0),
]


def split_frames(segments):
    """The raw log's (mark, us) pairs as frames: a frame starts with a mark
    and ends at a space of 15 ms or more"""
    frames, frame = [], []
    for m, us in segments:
        if not m and us >= 15000:
            if frame:
                frames.append(frame)
            frame = []
        elif frame or m:
            frame.append((m, us))
    if frame:
        frames.append(frame)
    return frames


def compare_frame(nominal, got, nbits):
    """Checks a received frame against the nominal one: (ok, note)"""
    if len(got) != len(nominal):
        return False, "%d marks and spaces, %d expected" % (len(got), len(nominal))
    if nbits:  # the bits, read as the receiver does: a long space is a 1
        want = [1 if nominal[3 + 2 * k] > 1000 else 0 for k in range(nbits)]
        bits = [1 if got[3 + 2 * k][1] > 1000 else 0 for k in range(nbits)]
        if bits != want:
            return False, "other bits: %s" % "".join(map(str, bits))
    dev = {True: [], False: []}
    for i, ((m, us), want) in enumerate(zip(got, nominal)):
        if m != (i % 2 == 0):
            return False, "segment %d is a %s, not a %s" % (i, "mark" if m else "space", "space" if m else "mark")
        dev[m].append((us - want) / want)
    worst = max(abs(d) for d in dev[True] + dev[False])
    note = "marks %+.1f..%+.1f%%, spaces %+.1f..%+.1f%%" % (
        100 * min(dev[True]), 100 * max(dev[True]), 100 * min(dev[False]), 100 * max(dev[False]))
    return worst <= IR_TOLERANCE, note


def section_ir(ctx):
    conn, R = ctx.conn, ctx.results
    with Check(R, "ir", "build and store irtx.c"):
        image = build_app("irtx.c", ctx.tmp)
        conn.b.ir_raw()  # drop what came in before
        run_app(conn, b"HWT IRTX", image)
    if conn.status()[0] != 3:
        for name, _, _ in IR_FRAMES:
            R.add("ir", name, "SKIP", 0, "irtx did not start")
        return
    t0 = time.monotonic()
    segments = []
    try:
        while time.monotonic() - t0 < 7.5:  # the app sends at 1.5, 3, 4.5 and 6 s
            segments += conn.b.ir_raw()  # as fast as USB goes: the log keeps 127
    finally:
        conn.transfer([0x26])
        delete_own_items(conn, ctx.orig)
    frames = split_frames(segments)
    secs = (time.monotonic() - t0) / len(IR_FRAMES)
    at = 0
    for name, nominal, nbits in IR_FRAMES:
        # the next frame with this frame's leader (within 20 %): in the
        # order sent, as a NEC leader would pass for a shot's
        got = None
        for k in range(at, len(frames)):
            f = frames[k]
            if len(f) >= 2 and all(abs(f[j][1] - nominal[j]) <= 0.2 * nominal[j] for j in range(2)):
                got, at = f, k + 1
                break
        if got is None:
            R.add("ir", name, "FAIL", secs, "not heard (%d frames in the log): is the receiver blocked?" % len(frames))
            continue
        ok, note = compare_frame(nominal, got, nbits)
        R.add("ir", name, "PASS" if ok else "FAIL", secs,
              note + ("" if ok else " (limit %d%%)" % round(100 * IR_TOLERANCE)))


# --- Section banana ---------------------------------------------------------------

def find_banana():
    """The banana's serial port, by its USB id only: no other serial device
    is ever opened. None if there is none."""
    from serial.tools import list_ports
    ports = sorted((p for p in list_ports.comports() if p.vid == BANANA_VID and p.pid == BANANA_PID),
                   key=lambda p: p.device)
    return ports[0].device if ports else None


class Banana:
    def __init__(self, port):
        import serial
        self.s = serial.Serial(port, 115200, timeout=0.05)  # held open: see docs
        time.sleep(0.3)
        self.s.reset_input_buffer()
        self.seen = b""

    def read(self, seconds):
        end = time.monotonic() + seconds
        while time.monotonic() < end:
            self.seen += self.s.read(256)
        return self.seen

    def wait_for(self, text, seconds):
        end = time.monotonic() + seconds
        while time.monotonic() < end:
            if text in self.seen:
                return True
            self.seen += self.s.read(256)
        return text in self.seen

    def close(self):
        self.s.close()


def badge_shot(conn, team, trigger, command, parameter):
    """IR_SHOT; waits while the badge still sends something"""
    for _ in range(20):
        if not conn.transfer([0x51, team, trigger, command, parameter])[2]:
            return
        time.sleep(0.05)
    raise Failure("the badge stayed busy sending")


def section_banana(ctx):
    R = ctx.results
    names = ["banana's text shots reach the badge", "badge's text shots reach the banana", "a shoot from the badge hits it"]
    if ctx.args.no_banana:
        for n in names:
            R.add("banana", n, "SKIP", 0, "--no-banana")
        return
    try:
        port = find_banana()
    except ImportError:
        port, why = None, "pyserial is not installed (pip install pyserial)"
    else:
        why = "no banana on USB (%04x:%04x)" % (BANANA_VID, BANANA_PID)
    if port is None:
        print("banana: skipped: %s" % why)
        for n in names:
            R.add("banana", n, "SKIP", 0, why)
        return
    conn = ctx.conn
    banana = Banana(port)
    answers = False
    try:
        # 1. The banana sends each byte written to it as a command-10 shot,
        # and echoes it. shotrx.c counts the shots in the brightness.
        with Check(R, "banana", names[0]) as c:
            image = build_app("shotrx.c", ctx.tmp)
            run_app(conn, b"HWT SHOTRX", image)
            time.sleep(0.5)
            if conn.status()[1] != 30:
                raise Failure("shotrx did not start (brightness %d, not 30)" % conn.status()[1])
            text = b"HH7"
            for ch in text:
                banana.s.write(bytes([ch]))
                banana.s.flush()
                time.sleep(0.8)
            echo = banana.read(0.3)
            answers = text in echo
            b = conn.status()[1]
            count = (b - 30) // 10
            if not answers:
                raise Failure("the banana did not echo the bytes: is it in mode 0 (left button), and not at game over "
                              "(red; hold its btn1)?")
            if b != 30 + 10 * len(text) + (10 & 7):  # command 10 in the low bits
                raise Failure("the badge counted %d of %d shots (brightness %d)" % (count, len(text), b))
            c.note = "%d of %d shots" % (count, len(text))
        conn.transfer([0x26])
        delete_own_items(conn, ctx.orig)
        conn.transfer([0x32, ctx.orig.brightness])

        if not answers:  # no use shooting at it
            for n in names[1:]:
                R.add("banana", n, "SKIP", 0, "the banana does not answer")
            return

        # 2. A command-10 shot from the badge: the banana prints its byte
        # (team, trigger and parameter bits), and takes no hit
        with Check(R, "banana", names[1]) as c:
            banana.read(0.2)
            banana.seen = b""
            text = b"OK"
            for ch in text:
                badge_shot(conn, ch >> 5, ch >> 4 & 1, 10, ch & 15)
                time.sleep(0.6)
            if not banana.wait_for(text, 1.0):
                raise Failure("the banana printed %r, not %r" % (banana.seen[-20:], text))
            c.note = "it printed %r" % text.decode()

        # 3. A shoot (command 1) from team 7, which no banana is on: the
        # banana prints "Hit!" and loses a life
        with Check(R, "banana", names[2]) as c:
            for tries in range(1, BANANA_HIT_TRIES + 1):
                banana.seen = b""
                badge_shot(conn, 7, 1, 1, 0)
                if banana.wait_for(b"Hit!", 2.0):
                    break
            else:
                raise Failure("no Hit! after %d shots (game over? hold the banana's btn1)" % BANANA_HIT_TRIES)
            c.note = "hit after %d shot%s" % (tries, "s" if tries > 1 else "")
            if b"Game over" in banana.read(1.2):
                c.note += "; game over now: hold the banana's btn1"
    finally:
        banana.close()


# --- Main -------------------------------------------------------------------------

class Ctx:
    pass


def interrupt(signum, frame):
    """Ctrl-C and SIGTERM (a timeout) both end the run through the finally
    that puts the badge back"""
    raise KeyboardInterrupt


def main(argv=None):
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("sections", nargs="*", metavar="SECTION", help="any of: %s (default: all)" % ", ".join(SECTIONS))
    p.add_argument("--serial", help="the badge with this serial number, when more than one is plugged in")
    p.add_argument("--no-banana", action="store_true", help="skip the banana section")
    p.add_argument("--seed", type=int, default=91, help="the random seed for fuzz and store (default 91)")
    p.add_argument("--fuzz", type=int, default=3000, metavar="N", help="random commands in fuzz (default 3000)")
    p.add_argument("--store-rounds", type=int, default=4, metavar="N",
                   help="fill-and-delete rounds in store (default 4; each erases the free pages)")
    args = p.parse_args(argv)
    for s in args.sections:
        if s not in SECTIONS:
            p.error("no section %r: %s" % (s, ", ".join(SECTIONS)))
    sections = [s for s in SECTIONS if s in args.sections] if args.sections else SECTIONS
    try:
        import usb.core  # noqa: F401
    except ImportError:
        sys.exit("needs pyusb: pip install pyusb")

    signal.signal(signal.SIGINT, interrupt)
    signal.signal(signal.SIGTERM, interrupt)
    ctx = Ctx()
    ctx.args, ctx.results, ctx.rnd = args, Results(), random.Random(args.seed)
    ctx.conn = Conn(args.serial)
    ctx.conn.drain()
    ctx.orig = State(ctx.conn)
    print("badge %s: %s" % (ctx.conn.b.serial, ctx.orig.summary()))
    print("sections: %s" % " ".join(sections))
    t0 = time.monotonic()
    interrupted = False
    with tempfile.TemporaryDirectory() as tmp:
        ctx.tmp = tmp
        try:
            for s in sections:
                try:
                    globals()["section_" + s](ctx)
                except Exception as e:  # noqa: BLE001  (a section that broke off: the next one)
                    ctx.results.add(s, "(the section broke off)", "FAIL", 0, "%s: %s" % (type(e).__name__, e))
        except KeyboardInterrupt:
            interrupted = True
            print("interrupted: putting the badge back")
        finally:
            # not interrupted again halfway (every USB call has a time limit)
            signal.signal(signal.SIGINT, signal.SIG_IGN)
            signal.signal(signal.SIGTERM, signal.SIG_IGN)
            with Check(ctx.results, "end", "badge as before (items, boot, name, brightness)") as c:
                try:
                    ctx.conn.status()
                except Exception:  # noqa: BLE001  (lost after a reset: find it again)
                    ctx.conn.reopen()
                restore(ctx.conn, ctx.orig)
                now = State(ctx.conn)
                diff = ctx.orig.differences(now)
                if diff:
                    raise Failure("; ".join(diff))
                c.note = now.summary()
    print(ctx.results.table())
    print("%.0f s in all%s" % (time.monotonic() - t0, ", interrupted" if interrupted else ""))
    return 130 if interrupted else 1 if ctx.results.failed() else 0


if __name__ == "__main__":
    sys.exit(main())
