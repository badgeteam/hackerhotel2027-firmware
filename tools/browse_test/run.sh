#!/bin/sh
# Browsing with C and D, and standby with A, outside apps (ledmatrix.c), on the emulator
set -e
here=$(dirname "$0")
root="$here/../.."
make -s -C "$root/apps" >/dev/null  # the fire and nametag apps, which C and D skip
make -s -C "$root/tools/emu"
python3 "$here/emu_browse_test.py"
