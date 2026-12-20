// SPDX-FileCopyrightText: 2026 Anne Jan Brouwer
// SPDX-License-Identifier: MIT
// A test app for tools/uart_test/emu_uart_test.py: the UART on J3
// (HH_API_VERSION 10). At init it prints "UARTTEST <what> <0 or 1>" for
// calls that must fail, then opens the UART and sends "hi". Then it sends
// back what comes in, with an event as '<' and its number, and
//   '!'  does not read for 300 ms, so the ring fills up
//   '#'  writes 200 bytes at once and prints how many were taken
//   '$'  goes into standby until a button is pressed
//   '~'  closes the UART and opens it again, receiving only
//
// On a badge, with J3 pins 1 and 2 to a USB-UART adapter (115200 8N1), it
// does the same.
#include "hhapp.h"

static const hh_api_t *hh;
static uint8_t s_buffer[HH_UART_BUFFER(31)];
static uint32_t s_wait;

static void report(const char *what, int number) {
    char line[40] = "UARTTEST ";
    unsigned n = 9;
    while (*what) line[n++] = *what++;
    line[n++] = ' ';
    if (number >= 10) line[n++] = (char)('0' + number / 10 % 10);
    line[n++] = (char)('0' + number % 10);
    line[n++] = '\n';
    line[n] = 0;
    hh->print(line);
}

static void init(const hh_api_t *api) {
    hh = api;
    uint8_t local[HH_UART_BUFFER(31)];
    report("closed-write", (int)hh->uart_write("no", 2));
    report("closed-read", hh->uart_read(local, sizeof local));
    report("stack", hh->uart_open(115200, HH_UART_8N1, local, sizeof local));
    report("past-the-end", hh->uart_open(115200, HH_UART_8N1, s_buffer, HH_APP_RAM_SIZE));
    report("small", hh->uart_open(115200, HH_UART_8N1, s_buffer, 8));
    report("slow", hh->uart_open(HH_UART_BAUD_MIN - 1, HH_UART_8N1, s_buffer, sizeof s_buffer));
    report("fast", hh->uart_open(HH_UART_BAUD_MAX + 1, HH_UART_8N1, s_buffer, sizeof s_buffer));
    report("open", hh->uart_open(115200, HH_UART_8N1 | HH_UART_OPEN_DRAIN, s_buffer, sizeof s_buffer));
    report("write", (int)hh->uart_write("hi", 2));
}

static void tick(uint32_t elapsed_ms) {
    s_wait = s_wait > elapsed_ms ? s_wait - elapsed_ms : 0;
    while (!s_wait) {
        uint8_t in[16];
        int n = hh->uart_read(in, sizeof in);
        if (!n) break;
        if (n < 0) {
            char event[2] = {'<', (char)('0' - n)};
            hh->uart_write(event, 2);
            continue;
        }
        hh->uart_write(in, (unsigned)n);
        if (in[n - 1] == '!') s_wait = 300;
        if (in[n - 1] == '#') {
            static uint8_t many[200];
            report("many", (int)hh->uart_write(many, sizeof many));
        }
        if (in[n - 1] == '$') hh->standby();
        if (in[n - 1] == '~') {
            report("again", hh->uart_open(250000, HH_UART_8N2 | HH_UART_NO_TX, s_buffer, sizeof s_buffer));
            report("no-tx", (int)hh->uart_write("no", 2));
        }
    }
}

HH_APP(init, tick);
