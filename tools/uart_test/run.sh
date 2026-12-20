#!/bin/sh
# SPDX-FileCopyrightText: 2026 Anne Jan Brouwer
# SPDX-License-Identifier: MIT
# The UART on J3: a test app (uart_app.c) on the emulator, which runs the
# firmware's own uart.c with its interrupt handler.
set -e
here=$(dirname "$0")
root="$here/../.."
out=$(mktemp -d)
trap 'rm -rf "$out"' EXIT
make -s -C "$root/tools/emu"
# flags as apps/Makefile
"${PREFIX:-riscv64-elf}-gcc" -march=rv32imac -mabi=ilp32 -Os -ffreestanding -fno-builtin -nostdlib -msmall-data-limit=0 \
    -Wall -Wextra -I"$root/apps" -T "$root/apps/app.ld" -Wl,--gc-sections -Wl,--no-relax -Wl,--no-warn-rwx-segments \
    -nostartfiles -o "$out/uart_app.elf" "$here/uart_app.c" "$root/apps/sdk.c"
"${PREFIX:-riscv64-elf}-objcopy" -O binary -j .image "$out/uart_app.elf" "$out/uart_app.hhapp"
python3 "$here/emu_uart_test.py" "$out/uart_app.hhapp"
