#!/bin/sh
# SPDX-FileCopyrightText: 2026 Anne Jan Brouwer
# SPDX-FileCopyrightText: 2026 Renze Nicolai
# SPDX-License-Identifier: MIT
# The buttons outside apps (ledmatrix.c): B the next animation or text,
# a tap of A standby; on the emulator
set -e
here=$(dirname "$0")
root="$here/../.."
make -s -C "$root/apps" >/dev/null  # the fire, nametag and snake apps, which B skips, and heart, which it does not
make -s -C "$root/tools/emu"
python3 "$here/emu_buttons_test.py"
