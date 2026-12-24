// Proxima: nearby badges exchange infrared packets to gradually bring
// their red, green and blue fades into sync. After two silent broadcast
// intervals, each colour's fade rate starts to drift independently.
// A white ripple travels from the centre to the arm tips at startup
// and whenever another badge announces its arrival.

// Copyright (c) 2026, __robot@PLT
// SPDX-License-Identifier: CC0 OR MIT

#include <string.h>
#include "fx.h"
#include "hhapp.h"

// #define PROXIMA_DEBUG // Shows some debug-info on screen
#define PROXIMA_PACKET    'P'
#define MS_PER_QUARTER_MM 1
#define PULSE_MS          270
#define RIPPLE_MS         (255 * MS_PER_QUARTER_MM + PULSE_MS)
#define MAX_ADJUST_MS     50
#define REMAINING_UNIT_MS 5  // 255 steps cover the longest period (1254 ms).

static int32_t ripple_ms;
static uint32_t send_in_ms;
static bool init_pending;
// -1 excludes startup and any interval in which we heard a peer.
static int quiet_intervals;

static const hh_api_t* hh;

#define FLAG_INIT UINT8_C(0x01)

typedef struct {
    uint8_t flags;
    int8_t period_red;
    int8_t period_green;
    int8_t period_blue;
    uint8_t remaining_red;
    uint8_t remaining_green;
    uint8_t remaining_blue;
} packet_t;

typedef struct {
    // Period in 2ms increments difference from 1 second.
    int8_t period;
    uint32_t remaining_ms;
} fade_t;

static fade_t red, green, blue;

static fade_t random_fade(void) {
    int8_t period = (int8_t)hh->random();
    return (fade_t){.period = period, .remaining_ms = 1000 + 2 * period};
}

static uint8_t encode_remaining(const fade_t* fade) {
    return (fade->remaining_ms + REMAINING_UNIT_MS / 2) / REMAINING_UNIT_MS;
}

static fade_t drift(fade_t fade) {
    // Random walk by up to 8 ms per interval, keeping the same cycle phase.
    int offset = fade.period + (int)(hh->random() % 9) - 4;
    if (offset < INT8_MIN) offset = INT8_MIN;
    if (offset > INT8_MAX) offset = INT8_MAX;
    int old_period = 1000 + 2 * fade.period;
    int period = 1000 + 2 * offset;
    fade.remaining_ms = (fade.remaining_ms * period + old_period / 2) / old_period;
    fade.period = offset;
    return fade;
}

static void send_packet(void) {
    // The pending transmission ends this interval. Commit drift only on success.
    bool drifting = quiet_intervals >= 1;
    fade_t r = drifting ? drift(red) : red;
    fade_t g = drifting ? drift(green) : green;
    fade_t b = drifting ? drift(blue) : blue;
    packet_t packet = {
        .flags = init_pending ? FLAG_INIT : 0,
        .period_red = r.period,
        .period_green = g.period,
        .period_blue = b.period,
        .remaining_red = encode_remaining(&r),
        .remaining_green = encode_remaining(&g),
        .remaining_blue = encode_remaining(&b),
    };
    // A busy transmitter leaves the timer due for another try next tick.
    if (hh->ir_send_packet(PROXIMA_PACKET, &packet, sizeof(packet))) {
        red = r;
        green = g;
        blue = b;
        if (quiet_intervals < 2) quiet_intervals++;
        init_pending = false;
        send_in_ms = 1800 + hh->random() % 401;
    }
}

static void init(const hh_api_t* api) {
    hh = api;
    ripple_ms = 0;
    red = random_fade();
    green = random_fade();
    blue = random_fade();
    send_in_ms = 0;
    quiet_intervals = -1;
    init_pending = true;
    send_packet();
}

static uint8_t advance(fade_t* fade, uint32_t elapsed_ms) {
    uint32_t period = 1000 + 2 * fade->period;
    fade->remaining_ms = (fade->remaining_ms + period - elapsed_ms % period) % period;

    // Start dark, peak halfway through the cycle, then return to dark.
    uint8_t phase = fade->remaining_ms * 256 / period;
    return 255 - hh->sin8(phase + 64);
}

// The sender samples its counters just before transmission. Reconstruct the
// CRC byte too, since every one bit takes longer on air (ir_codec.c).
static int packet_age_ms(const hh_ir_packet_t* raw) {
    uint8_t crc = 0;
    unsigned ones = 0;
    for (unsigned i = 0; i < raw->length + 3u; i++) {
        uint8_t byte = i == 0 ? raw->type : i == 1 ? raw->length : i == raw->length + 2u ? crc : raw->data[i - 2];
        crc ^= byte;
        for (int bit = 0; bit < 8; bit++) {
            ones += (byte >> bit) & 1;
            crc = (crc << 1) ^ ((crc & 0x80) ? 0x07 : 0);
        }
    }
    // 38 kHz carrier cycles through the last data space: leader 171+86,
    // mark 21, zero space 21, one space 64. Allow half a 5 ms polling tick.
    unsigned cycles = 257 + (raw->length + 3) * 8 * 42 + ones * 43;
    return (cycles + 95 + 19) / 38;
}

static void adjust(fade_t* fade, int8_t new_period, uint8_t remaining, int age_ms) {
    int old_period = 1000 + 2 * fade->period;
    int difference = new_period - fade->period;
    // Walk toward the peer by a random step averaging about a quarter
    // of the gap. A minimum of one 2 ms unit closes even the smallest gap.
    if (difference) {
        int gap = difference < 0 ? -difference : difference;
        int period_step = 1 + hh->random() % ((gap + 1) / 2);
        fade->period += difference < 0 ? -period_step : period_step;
    }

    // Advance the sender's countdown, then compare phases in the same units.
    int remote_period = 1000 + 2 * new_period;
    int remote = (remaining * REMAINING_UNIT_MS + remote_period - age_ms) % remote_period;
    int period = 1000 + 2 * fade->period;
    int current = (fade->remaining_ms * period + old_period / 2) / old_period;
    int target = (remote * period + remote_period / 2) / remote_period;
    int delta = target - current;
    if (delta > period / 2) delta -= period;
    if (delta < -period / 2) delta += period;

    int step = hh->random() % (MAX_ADJUST_MS + 1);
    if (delta > step) delta = step;
    if (delta < -step) delta = -step;
    fade->remaining_ms = (current + delta + period) % period;
}

static void handle_packets(uint32_t elapsed_ms) {
    send_in_ms = elapsed_ms < send_in_ms ? send_in_ms - elapsed_ms : 0;

    hh_ir_packet_t raw;
    while (hh->ir_receive_packet(&raw)) {
        if (raw.type != PROXIMA_PACKET || raw.length < sizeof(packet_t)) {
            continue;
        }

        // Each valid Proxima packet postpones this transmission only.
        quiet_intervals = -1;
        send_in_ms += 500;
        packet_t packet;
        memcpy(&packet, raw.data, sizeof(packet_t));
        if (packet.flags & FLAG_INIT) {
            ripple_ms = -(hh->random() & 255);
        }
        int age_ms = packet_age_ms(&raw);
        adjust(&red, packet.period_red, packet.remaining_red, age_ms);
        adjust(&green, packet.period_green, packet.remaining_green, age_ms);
        adjust(&blue, packet.period_blue, packet.remaining_blue, age_ms);
    }

    if (!send_in_ms) send_packet();
}

static void ripple(uint32_t elapsed_ms) {
    if (ripple_ms >= RIPPLE_MS) return;

    // Delay the same smooth pulse by distance from the matrix centre.
    for (int i = 0; i < FX_MONO_COUNT; i++) {
        uint16_t slot = fx_mono(hh, i);
        int32_t delay = hh->polar[slot][0] * MS_PER_QUARTER_MM;
        if (ripple_ms < delay) continue;
        uint32_t age = ripple_ms - delay;
        if (age < PULSE_MS) {
            uint8_t phase = age * 256 / PULSE_MS;
            hh->set(slot, 255 - hh->sin8(phase + 64));
        }
    }

    ripple_ms += elapsed_ms;
}

#ifdef PROXIMA_DEBUG
// Rows 2..13 exist across all six columns of the octagonal grid.
static void debug_bars(int x, const fade_t* fade) {
    const unsigned height = HH_GRID_H - 4;
    uint32_t period = 1000 + 2 * fade->period;
    uint32_t elapsed = fade->remaining_ms ? period - fade->remaining_ms : 0;
    unsigned phase = 1 + elapsed * height / period;
    // The signed 2 ms offset spans 744..1254 ms. Keep at least one LED lit.
    unsigned interval = 1 + (fade->period + 128) * height / 256;
    for (unsigned i = 0; i < height; i++) {
        const uint16_t* row = hh->grid[HH_GRID_H - 3 - i];
        hh->set(row[x], i < phase ? 255 : 0);
        hh->set(row[x + 1], i < interval ? 128 : 0);
    }
}
#endif

static void tick(uint32_t elapsed_ms) {
    uint8_t r = advance(&red, elapsed_ms);
    uint8_t g = advance(&green, elapsed_ms);
    uint8_t b = advance(&blue, elapsed_ms);

    handle_packets(elapsed_ms);
    hh->clear();
    ripple(elapsed_ms);
#ifdef PROXIMA_DEBUG
    debug_bars(3, &red);
    debug_bars(7, &green);
    debug_bars(11, &blue);
#endif
    for (int i = 0; i < HH_RGB_COUNT; i++) {
        hh->set_rgb(i, r, g, b);
    }
}

HH_ANIMATION(init, tick);
