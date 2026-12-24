# Hacker Hotel 2027 starfish badge firmware

[![Tests](https://github.com/badgeteam/hackerhotel2027-firmware/actions/workflows/test.yml/badge.svg?branch=main)](https://github.com/badgeteam/hackerhotel2027-firmware/actions/workflows/test.yml)

This is the firmware for the Hacker Hotel 2027 starfish badge, a WCH
CH643Q with 384 LED channels. It is written in C, on
[ch32fun](https://github.com/cnlohr/ch32fun).

You control the badge from a web interface over WebUSB (`webui/`). From
the web interface you can:

- draw on the LEDs,
- make animations from video, animated GIF (or WebP, PNG) or text,
- store animations and apps on the badge,
- set your name.

When nothing else runs, the badge shows its **name tag**: your name on the
centre grid, or "HACKER HOTEL 2027" while no name is set. Shoot it with a
Hacker Hotel 2025 banana and a ring goes out, with the arms blinking in
the shooter's team colour; a heal pulses them green.

## Flash and RAM

The CH643 has **62 KB of flash and 20 KB of RAM**. That is small for a
badge with 384 LEDs, a web interface and apps, so every feature has to
earn its place. This is how the space is split, and what uses it now:

| Memory | Size | Use | In use now |
|---|---|---|---|
| Flash | 30 KB | firmware | 23.3 KB |
| Flash | 31 KB | item store: animations, texts and apps | what you store |
| Flash | 1 KB | persistent record: name, brightness, boot item, app data | 2 × 512 B |
| RAM | 8 KB | firmware data and stack | 4.9 KB data, the rest is stack |
| RAM | 12 KB | the app that runs (its code and data); while an animation plays, the animation decoder | snake: 1.4 KB code + 0.6 KB data; the decoder 4 KB |

How we juggle space and usability:

- **The firmware does only what every badge needs, or what must be
  fast:**
  - the LED driver, USB, infrared, the buttons and standby;
  - the item store and the persistent record;
  - the animation player and the app host;
  - the font, the name tag and the menu.

  Everything else is an item in the store. You only pay space for what
  you put on your badge.
- **Shared things live in the firmware, once, so apps stay small.** The
  font is in the firmware and every app can use it, instead of every app
  bringing its own
  ([#5](https://github.com/badgeteam/hackerhotel2027-firmware/issues/5)). The LED layout tables reach apps the same way. A UART for
  apps is proposed in [#22](https://github.com/badgeteam/hackerhotel2027-firmware/issues/22) and [#10](https://github.com/badgeteam/hackerhotel2027-firmware/issues/10).
- **Apps are native code, copied into RAM to run.** That makes them
  small: sparkle is 0.6 KB and snake 1.4 KB. So many fit in the store, and
  the old firmware's games and animations can come back as apps
  ([#17](https://github.com/badgeteam/hackerhotel2027-firmware/issues/17), [#18](https://github.com/badgeteam/hackerhotel2027-firmware/issues/18)). The price: one app runs at a time, in at
  most 12 KB, code and data together.
- **Animations are the big users of the store.** The web interface
  compresses them (LA04, `docs/ANIMATION_FORMAT.md`) and shows the size
  before you store one. LA04 makes them two to four times smaller than
  its predecessor (video about 1.3 times). For that the firmware spends
  3 KB more flash on the decoder, and the decoder borrows the app RAM
  while an animation plays, because no app runs then. Fewer brightness
  levels, fewer frames or a lower frame rate make an animation smaller.
- **The store works in 256-byte flash pages.** Every item takes whole
  pages, plus a 32-byte header. The web interface shows what each item
  takes.
- **The persistent record is small and written rarely.**
  - It holds 28 bytes per app, for high scores and settings.
  - It is written 1 s after the last change, not on every change, because
    every flash write wears the flash.
  - It is kept twice, so a power loss leaves the previous copy.

## Buttons

Seen from the front: A top left, B top right, C bottom left, D bottom
right. Prototype 1 has these letters on the back. Later boards have icons
there: a dot (A), a cross (B), and arrows that point outwards (C and D).

| Letter | Name | Pin |
|---|---|---|
| A | menu | PB20 |
| B | x / back | PC5 |
| C | left / less | PC4 |
| D | right / more | PB18 |

| Button | |
|---|---|
| **Hold A** (menu) | the menu, also from an app (hold it for a second in an app that is no animation) |
| **Tap A** (menu) | sleep (when no app or an animation app runs): see SLEEP below |
| **B** (x / back) | the next animation or text (when no app or an animation app runs): see below |
| **C** (left / less) / **D** (right / more) | one brightness level darker / brighter (when no app or an animation app runs) |
| **Hold C + D** for 3 s | the USB boot ROM, from anywhere: see UPDATE below |

When no app runs and the menu is closed (the name tag, an animation or a
text plays, or the host's drawing shows), and in an animation app (heart,
fire, galaxy, hotel, life, proxima, ripple, twinkle, sparkle: see below):

- **A tap of A** puts the badge to sleep, as SLEEP in the menu does. It
  acts when you let go of A, before the press becomes a hold (which opens
  the menu). A with another button down at any moment of the press is no
  tap.
- **B** starts the next animation, text or animation app, in the menu's
  order, when you press it. After the last one comes the name tag, and
  after the name tag the first stored one. With none stored, the name
  tag stays.
- **Animation apps** only show something, as a stored animation does
  (they are declared with `HH_ANIMATION()`, see `docs/APP_API.md`). The
  buttons work there as listed here, and B steps into and out of them.
  Hold A for 0.7 s for the menu, as on the name tag.
- **B skips other apps.** Such an app (a game, the NAMETAG app, eye)
  gets the buttons itself, so B does not step while it runs, and never
  starts one: start it from the menu. That includes the app a badge
  starts at power-on (the recommended set starts the NAMETAG app, which
  looks like the name tag). To step from such an app, hold A for the
  menu and pick NAME TAG: B then starts the first animation.
- **C** makes the LEDs one level darker, **D** one level brighter, when
  you press it: the same six levels as BRIGHTNESS in the menu. The badge
  keeps the level. C + D is the boot ROM chord: the second of the two
  changes nothing, and the boot ROM puts back the brightness from before
  the first.

**The menu** lists the name tag, every stored animation, text and app,
and the badge's settings. The name of the entry shows on the grid, the
outline shows where you are in the list, and the arms show the group:
orange the name tag, purple animations, blue texts, green apps, white
settings.

| In the menu | |
|---|---|
| **C** / **D** | previous / next entry |
| **Tap A** | start it (or change the setting) |
| **Hold A** | close the menu, and go on with what ran before |
| no button for 20 s | the menu closes |

The settings in the menu:

- **EDIT NAME:** type your name on the badge.
  - C / D: previous / next character (hold to keep going).
  - Tap A: next position. One blank after the end, it goes back to the
    first character.
  - B: previous position.
  - Hold A: save, and show the name tag.

  The characters come in this order: blank, A–Z, a–z, 0–9, then signs.
  To make the name shorter, set the characters at the end to blank. After
  a minute without a button, the editor closes without saving.
- **BRIGHTNESS:** each tap is one level brighter, then back to the
  dimmest. Six dots under the label show the level. A new badge starts
  at the third level (32 of 255, 12.5 %).
- **SLEEP:** standby until you press a button. USB disconnects while the
  badge sleeps. A tap of A outside the menu does the same, when no app
  runs.
- **UPDATE:** reboot into the USB boot ROM, to flash new firmware.
  Holding C and D together for 3 s does the same from anywhere: on the
  name tag, in the menu, in an app or in the factory test. An arrow runs
  down the grid for a second, then the boot ROM starts. This also works
  on a badge whose menu does not work, and with C + D held while the
  badge powers on.

Further:

- **Apps.** While an app runs, the app gets all four buttons. Holding A
  for a second opens the menu, and the app waits. The app also gets that
  press of A. Close the menu (hold A) and the app goes on; choose another
  entry and the app stops.
- **Safe start.** Hold any button while the badge powers on. The badge
  then does not start the boot item, so an app that hangs cannot lock up
  the badge.
- **Brightness.** The badge keeps the brightness when it is powered off.
- **Charging.** When the battery starts to charge (plug in USB, also
  with the badge already on), the NAMETAG app (the boot item of the
  recommended set) shows a battery on the grid that fills up row by row,
  over and over. The badge cannot tell how full the battery is. Tap any
  button to hide it: that tap does nothing else, so B and D do not
  change the style. It goes by itself when charging stops, and comes
  back only when charging starts again. If the app starts while the
  battery already charges (from the menu, after a web upload, after the
  factory test), it shows no battery until charging starts again. The
  firmware itself shows no charging screen
  (not on its own name tag, not over other apps); apps can ask with
  `charging()` (`docs/APP_API.md`).

## Build

You need `riscv64-elf-gcc`. The ch32fun tree in `ch32fun/` contains the
rest.

```sh
make -C ch32fun/minichlink                    # once: the flash tool
make MINICHLINK=ch32fun/minichlink ledmatrix.bin
```

The Makefile looks for `minichlink` with `which`. If minichlink is on
your `PATH`, plain `make` builds and flashes in one step.

## Flash over USB

The CH643's boot ROM speaks USB ISP. It shows up as `1a86:55e0` and
waits about 5 s for a host. Do the steps in this order:

1. Start the flash first, so that it waits for the boot ROM:

   ```sh
   until lsusb -d 1a86:55e0 >/dev/null; do sleep 0.1; done
   ch32fun/minichlink/minichlink -w ledmatrix.bin flash -b
   ```

2. On the badge, open the menu (hold **A**) and choose **UPDATE**, or
   hold **C** + **D** for 3 s.

Flashing the firmware does not erase the stored items, the name or the
other settings: minichlink writes only the firmware's own pages.

On Linux, give your user access to the boot ROM and to the badge with a
udev rule, for example in `/etc/udev/rules.d/99-hh27-starfish.rules`:

```
SUBSYSTEM=="usb", ATTRS{idVendor}=="1a86", ATTRS{idProduct}=="55e0", MODE="0666"
SUBSYSTEM=="usb", ATTRS{idVendor}=="1209", ATTRS{idProduct}=="d643", MODE="0666"
```

Then run `sudo udevadm control --reload` and plug the badge in again.

On Windows, the badge needs no driver: its firmware tells Windows to use
WinUSB (a Microsoft OS 2.0 descriptor). A badge with firmware from before
that change needs the WinUSB driver once, for example with
[Zadig](https://zadig.akeo.ie/). The boot ROM (`1a86:55e0`) is a separate
device and always needs it once.

## Flash with a WCH-Link probe

With a WCH-LinkE (or another WCH-Link) on the badge's SWD pads, you can
flash with [wlink](https://github.com/ch32-rs/wlink)
(`cargo install wlink`). This also works on a badge whose firmware does
not start, or that has no firmware yet, where the USB way above cannot.

1. Put the probe in RISC-V mode. `lsusb` must show
   `1a86:8010 QinHeng Electronics WCH-Link`. If it shows `1a86:8012`, the
   probe is in DAP mode; switch it once with:

   ```sh
   wlink mode-switch --rv
   ```

   `1a86:55e0` is not the probe: that is the CH643's own USB boot ROM,
   used by the USB way above.
2. Connect GND, SWDIO and 3V3. If the probe's 3V3 is not enough for the
   badge, power the badge from USB as well.
3. Flash:

   ```sh
   wlink --speed low --chip CH643 reset   # must print "Attached chip: CH643"
   wlink --speed low --chip CH643 flash --address 0x08000000 ledmatrix.bin
   ```

   - `--speed low` is needed: at the default speed the probe gives
     `WCH-Link underlying protocol error: 0x55`.
   - Reset first, otherwise the flash can fail.
   - The same `0x55` error also means the chip did not answer: no
     contact on a pin, or no power.

`wlink flash` does not erase the chip first. `wlink erase` (or
`wlink flash --erase`) erases all of it: the stored items, the name and
the settings too.

## Flash for the flashing table

A new badge gets the factory image, not only the firmware:

```sh
make MINICHLINK=ch32fun/minichlink factory-image   # writes factory.bin
```

`factory.bin` fills the 62 KB of flash but its last page: the firmware,
a store with only the factory test app (`apps/factory`), and an empty
persistent record. Flash it as above, with `factory.bin` in place of
`ledmatrix.bin` (writing it over the boot ROM is still to confirm on
prototype 1). It erases the stored items, the name and the settings. The
badge then runs the factory test at power-on until it passes, and the
test deletes itself from the store. Install the recommended apps only
after that: erasing the store takes the test with it. See
`docs/FACTORY_TEST.md`. A firmware update starts no test;
`tools/badge.py factory` runs it again.

## Web interface

WebUSB needs Chrome, Edge or Opera, and a secure context: localhost is
sufficient.

```sh
cd webui && python3 -m http.server 8027 --bind 127.0.0.1
```

Open http://127.0.0.1:8027/ and click **Connect badge**. In the
browser's box, pick **Hackerhotel 2027 starfish**. The **Your badge**
panel then shows the badge's state and lets you set your name
(**Save name**) and the brightness (**Brightness**, the six levels of the
badge's menu; `tools/badge.py brightness N` sets any value from 1 to
255). The **On your badge** panel shows what is stored on the badge. In
that panel you can:

- start an item (**Start**),
- choose the item that starts at power-on (the star button),
- delete an item (the trash button),
- add a `.hhapp`, a `.ledanim` or a `.txt` (**Add from file…**),
- type a text and add it (**Show a text**, **Add text to badge**),
- stop what plays (**Stop playing**),
- erase the store (**Erase the badge**, **Erase all items**).

The **App library** panel adds or updates the apps in `apps/`, built into
`webui/apps/` by `make -C apps webui`.

In **Create an animation**, **Save to badge and play** stores the
animation you made.

With **Show on badge while drawing** on, the badge shows what you draw
and the frames of **▶ Play**. If the badge cannot keep up with the speed,
it skips frames. **Start**, **Stop playing** and an upload in the
**On your badge** panel stop **▶ Play**. The badge then runs that item
until you draw again.

To put the web interface on a web server (HTTPS; WebUSB needs a secure
context), use `tools/deploy_webui.sh HOST:PATH` (a dry run; add `--go`).
It deploys the committed `webui/` of the current commit, and the page
shows that commit in its footer. When a badge's firmware is older than
the page expects, the **Your badge** panel says so and shows an
**Update firmware** button that takes you to the **Firmware** panel.

The **Firmware** panel flashes new firmware. **Update firmware to
VERSION** flashes the firmware built from the page's own commit;
**Advanced: flash a .bin file** flashes a `.bin` you choose. Click
**Flash now**, then pick "Unknown device from QinHeng Electronics" in the
browser's box. The items, the name and the settings stay.
`docs/FIRMWARE_UPDATE.md` describes how it works. Served from this
checkout, the panel flashes what `make webui-firmware` copied to
`webui/firmware/`.

Only one program at a time can have the badge open. Click
**Disconnect** before you use `tools/badge.py`.

## Emulator

The emulator runs the firmware on a PC: the main loop, the item store, the
persistent record, the animation player and the app host, built from the
same C files. Apps run in a small RISC-V interpreter, so the emulator runs
the same `.hhapp` files as the badge.

```sh
make -C tools/emu
python3 tools/emu/emu.py --web
```

The window shows the badge. Use these keys:

| Key | |
|---|---|
| **A**, **B**, **C**, **D** | the buttons (you can also click them) |
| **V** | USB power in and out |
| **U** | the battery: it does not charge, it charges, or there is none |
| **R** | power off and on; a button held then is held at power-on, for a safe start |
| **Esc** | quit |

The two buttons under the board do the same as **V** and **U**.

- **Flash.** The emulated flash is a file, `~/.cache/hh27-emu/flash.bin`
  by default (`--flash` to change). Your items, name and settings stay
  there after **R** and after you close the emulator.
- **Web interface.** With `--web`, the emulator serves the web interface on
  http://127.0.0.1:8027/ (`--port` to change). There, click **Connect
  emulator**. This works in every browser, not only in the ones with
  WebUSB.
- **Infrared.** All emulators on one PC share an infrared "room", so apps
  on two emulators can reach each other.
- **USB power and the battery.** The emulated badge starts on USB power,
  with a battery that does not charge. The firmware reads both from the
  same pins as on the badge: PC3 for USB power, the charger's CHRG (PB22)
  for charging. Without USB power the charger is off, and the badge gets
  no USB packets: the web interface shows the badge as disconnected, as
  when you unplug a badge. Without a battery, CHRG toggles every 100 ms,
  as the charger does.
- **Fresh start.** `--fresh` starts as a badge newly flashed with the
  factory image, but the items stay: the persistent record (name,
  settings, boot item, factory test passed, and what apps saved, such as
  high scores) is erased, and the factory test app
  (`apps/build/factory.hhapp`, `make -C apps`) is stored after the items,
  so the factory test runs. It runs on a copy of the flash file, so your
  own file stays as it was. `--fresh --keep` changes the file itself.
  `--flash factory.bin` starts from the factory image itself, always on
  a copy, so `factory.bin` keeps its test.
- **Log.** The firmware's log appears in the terminal.

`tools/emu/rv32_test/run.sh` checks the interpreter against the same
code built for the PC.

## Meeting other badges

The **NAMETAG** app (`apps/nametag`, in the recommended set, and the item
a badge starts at power-on) swaps names over infrared. Badges that run it
learn each other's names by themselves and show `HI` and the other's
name. Tap **C** to see how many hackers you met and who is near; that
also says hello at once. Hold your badge so that its infrared LED and
receiver face the other badge, close by.

The firmware itself does not swap names: outside apps, a badge answers no
HELLO and drops the packets. Badges with older firmware still have SAY HI
in the menu; the NAMETAG app answers it, and they answer the app's HELLO.

An upload makes the new item the one that starts at power-on, so after
an upload the badge swaps no names. To swap names again, choose NAMETAG
among the apps (green) in the menu, or star it in the web interface. The
menu's NAME TAG entry (orange) is the plain name tag, and it does not
swap names.

**4 in a row** (`apps/four`, in the web interface's App library) plays
against another badge over infrared. Start it on both badges and point
them at each other: they pair up by themselves, and the badge that asked
first starts. C / D aim, B drops. Drop a disc before another badge
answers, and you play against your own badge. After 20 s without an
answer from the other badge, the game ends.

**Proxima** (`apps/proxima`, in the App library) synchronizes the red,
green and blue fades of nearby badges over infrared. Start it on two or
more badges and point them at each other. A white ripple travels from
the centre to the arm tips when a badge joins. After two broadcast
intervals without hearing another badge, the colours drift independently.

An app gets the infrared to itself. The packets (`ir_codec.h`) can carry up to 32 bytes, and apps can
send and receive them too (`apps/README.md`).

## What the badge stores

The top 32 KB of flash is the item store (`store.h`):

- animations, texts and apps, one after the other;
- in the last 1 KB, a persistent record (`persist.h`) with the boot item,
  your name, the brightness, and 28 bytes of data for each app (high
  scores and the like).

The record is kept twice, so a power loss while it is written leaves the
previous copy. **Erase all items** removes the items but keeps the record.

A **text** is stored as its characters, one byte each, so the store holds
about 31 000 of them. The badge shows a text as the name tag shows your
name: still if it fits, else scrolling. Add one in the web interface (**On
your badge**, **Show a text**, or a `.txt` file) or with `tools/badge.py add
FILE.txt`. The badge shows printable ASCII: the web interface drops
accents, and shows other characters as `?`. The format is in `nametag.h`.

When you delete an item, the items after it move down to fill the gap.
Keep the badge powered until the delete is done: a power loss during
the move can lose the items after the deleted one.

In flash, the firmware is at 0 .. 30 KB, the items at 30 .. 61 KB, and
the persistent record at 61 .. 62 KB. In RAM, the firmware is at
0 .. 8 KB, and the running app at 8 .. 20 KB (see
[Flash and RAM](#flash-and-ram)).

## More

| | |
|---|---|
| `apps/README.md` | write and build an app (`apps/hhapp.h` is the interface) |
| `docs/ANIMATION_FORMAT.md` | the `.ledanim` animation format, LA04 |
| `docs/LEDPWM_MATRIX.md` | how the LEDs are wired, and the slot numbers |
| `docs/BRINGUP.md` | the checklist for a newly assembled board: power, the charger, the first flash, USB, the LED walk, buttons, IR, standby |
| `docs/FIRMWARE_UPDATE.md` | the firmware update from the web interface, and the boot ROM's protocol |
| `docs/OLD_FIRMWARE.md` | what the old firmware had, feature by feature, and where each feature stands now |
| `webusb_protocol.h` | the USB protocol |
| `usb_descriptors.h` | the USB descriptors: WinUSB for Windows (Microsoft OS 2.0), the WebUSB landing page, the serial number |
| `tools/badge.py` | the item store, the name, run and stop, from the command line (needs pyusb); `--serial` picks one of several badges; `bringup` lights the LEDs one at a time and prints their designators |
| `tools/hw_test/hw_test.sh` | tests a real badge on USB: USB edge cases, a protocol fuzz, the item store, infrared timing, and shots with a HH2025 banana. Leaves the badge as it was. Not in CI. See `CONTRIBUTING.md` |
| `tools/deploy_webui.sh` | publishes `webui/` of the current commit to a web server |
| `tools/extract_board_data.py` | makes `webui/board_data.js` from the KiCad board in the hardware repository |
| `tools/gen_layout.py` | makes `layout.c` and `webui/layout_data.js` from `webui/board_data.js` |
| `tools/run_tests.sh` | runs every test below at the same time, then prints their logs and a table of the results (`-j 1`: one at a time; `tools/run_tests.sh four ir`: only those tests). See `CONTRIBUTING.md` |
| `tools/codec_test/run.sh` | checks that the web interface and the firmware decode animations the same way |
| `tools/app_test/run.sh` | checks the apps: game rules on the PC (`mock_hh.h` stands in for the firmware), that no app draws over its own text in the same tick (`overdraw_run.c`, `MOCK_OVERDRAW=all` lists the octagon's clipped pixels too; a text read back with `get()` and then cleared is a mask, as in the name tag, and not checked, nor is what the app draws over that pixel later in the tick), then every app in the emulator with random buttons |
| `tools/text_test/run.sh` | checks text items: the web interface's payloads, played on the emulator |
| `tools/four_test/run.sh` | checks 4 in a row: its rules on the PC, and whole games on two emulators |
| `tools/ir_test/run.sh` | checks the infrared codec with a model of the receiver, and raw frames from an app on the emulator |
| `tools/board_test/run.sh` | checks that `tools/extract_board_data.py` makes the committed `webui/board_data.js` from the board (SKIP without it) |
| `tools/bringup_test/run.sh` | checks `tools/badge.py bringup` on the emulator: the LED of each printed designator lights, and the badge shows its name tag after |
| `tools/nametag_test/run.sh` | checks how the name tag shows banana shots, on the emulator |
| `tools/usb_test/run.sh` | checks the USB descriptors' lengths on the PC, and the C + D boot ROM chord on the emulator |
| `tools/nametag_app_test/run.sh` | checks the NAMETAG app (`apps/nametag`): badges that meet, the panel, a power cycle, a plain badge that drops packets, a badge with older firmware (SAY HI), banana shots, on emulators (its charging screen: `tools/charge_test/run.sh`) |
| `tools/brightness_test/run.sh` | checks the brightness on the emulator: the start value, the USB command and `tools/badge.py brightness`, C / D outside apps, the level on the grid |
| `tools/buttons_test/run.sh` | checks that B steps through the animations, texts and animation apps on the emulator and skips the other apps, that a tap of A puts the badge to sleep, and that an animation app leaves the buttons to the firmware |
| `tools/emu/headless.py` | the emulator without a window, for tests: USB, buttons, infrared, USB power and charging, a fresh start, the text on the grid |
| `tools/isp_test/isp_test.js` | tests the web interface's firmware update offline (`node tools/isp_test/isp_test.js`) |
| `tools/emu/` | the emulator (see above); `hw.c` stands in for the hardware, `rv32.c` runs the apps |

## Contributing

`CONTRIBUTING.md` explains how to build, test and send a change.
`SECURITY.md` explains how to report a security problem privately.

## License

MIT, see `LICENSE`. Copyright (c) 2026 the badge.team contributors.

`ch32fun/` is a copy of [ch32fun](https://github.com/cnlohr/ch32fun) and
keeps its own MIT license, in `ch32fun/LICENSE`.
