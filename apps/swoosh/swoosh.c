// SPDX-FileCopyrightText: 2026 Pascal
// SPDX-License-Identifier: CC0-1.0 OR MIT
//
// Vibe coded by Pascal, SWOOSH spins and zooms your name with synchronized
// color sweeps on the arms. Long names scroll in a continuous loop.
#include "hhapp.h"

#define FRAME_MS 20
#define TURN_MS 1800
#define TURN_OVERLAP_MS 300
#define MIN_PAN_MS 620
#define PAN_COLUMN_MS 34
#define HOLD_MS 440
#define COLUMN_MS 128
#define NORMAL_NAME_CHARS 6
#define FAST_NAME_CHARS 17
#define PULSE_MS 630
#define ONE 256
#define EASE_ONE 1024
#define CENTER_X ((HH_GRID_W - 1) * ONE / 2)
#define CENTER_Y ((HH_GRID_H - 1) * ONE / 2)
#define TEXT_Y ((HH_GRID_H - HH_FONT_H) / 2)

static const hh_api_t* hh;
static const char fallback_name[] = "HACKER HOTEL 2027";
static char cached_name[HH_NAME_MAX + 1];
static uint8_t columns[HH_NAME_MAX * HH_FONT_ADVANCE];
static int text_width;
static uint32_t last_frame;
static uint32_t scene_ms;
static struct {
    int start_x, end_x;  // full-size text offsets from its centered position, in columns
    int pan_ms;
    int read_ms;
    uint32_t loop_ms;
} scroll;

typedef struct {
    int angle;           // 256 units per turn
    int scale;           // 256 is full size
    int x;               // horizontal offset in 1/256 pixels
} pose_t;

static int clamp(int value, int lo, int hi) {
    return value < lo ? lo : value > hi ? hi : value;
}

static int ease(int t) {
    return t * t * (3 * EASE_ONE - 2 * t) / (EASE_ONE * EASE_ONE);
}

static int glyph_edge(int glyph, bool left) {
    // Each grid row is contiguous. A glyph's lit pixels in the clipped
    // top and bottom rows can limit how close it gets to the edge.
    int origin = left ? 1 - HH_FONT_W : HH_GRID_W - 1;
    for (int row = 0; row < HH_FONT_H; row++) {
        int edge = left ? 0 : HH_GRID_W - 1;
        int step = left ? 1 : -1;
        while (hh->grid[TEXT_Y + row][edge] == HH_NONE) edge += step;
        for (int col = 0; col < HH_FONT_W; col++) {
            if (!(columns[glyph + col] & (1u << row))) continue;
            int limit = edge - col;
            if (left ? origin < limit : origin > limit) origin = limit;
        }
    }
    return origin - glyph + (text_width - HH_GRID_W) / 2;
}

static bool capture_name(const char* name) {
    int x = 0;
    int first = -1, last = -1;
    for (int i = 0; i < HH_NAME_MAX && name[i]; i++, x += HH_FONT_ADVANCE) {
        char glyph[] = {name[i], 0};
        hh->clear();
        hh->draw_text(6, TEXT_Y, glyph, 255);
        for (int col = 0; col < HH_FONT_W; col++) {
            uint8_t bits = 0;
            for (int row = 0; row < HH_FONT_H; row++) {
                if (hh->get(hh->grid[TEXT_Y + row][6 + col])) bits |= 1u << row;
            }
            columns[x + col] = bits;
            if (bits) {
                if (first < 0) first = x;
                last = x;
            }
        }
    }
    if (first < 0) return false;
    text_width = x - (HH_FONT_ADVANCE - HH_FONT_W);
    scroll.start_x = glyph_edge(first, true);
    scroll.end_x = glyph_edge(last, false);
    if (scroll.start_x <= scroll.end_x) {
        // A name that fits can stay near the center at full size.
        scroll.start_x = scroll.end_x = clamp(0, scroll.start_x, scroll.end_x);
    }
    int travel = scroll.start_x - scroll.end_x;
    // Six-character names keep their pace. Ramp up to 3x by 17 characters.
    int range = FAST_NAME_CHARS - NORMAL_NAME_CHARS;
    int extra = clamp(x / HH_FONT_ADVANCE - NORMAL_NAME_CHARS, 0, range);
    int speed = range + 2 * extra;
    scroll.pan_ms = clamp((travel * PAN_COLUMN_MS * range + speed - 1) / speed,
                          MIN_PAN_MS, HH_NAME_MAX * HH_FONT_ADVANCE * PAN_COLUMN_MS);
    scroll.read_ms = TURN_MS + scroll.pan_ms + HOLD_MS;
    int pass_ms = travel ? (travel * COLUMN_MS * range + speed - 1) / speed : 1200;
    // An even duration gives the opposing pans an exact shared midpoint.
    scroll.loop_ms = 2 * scroll.read_ms + pass_ms + (pass_ms & 1);
    return true;
}

static bool refresh_name(void) {
    const char* name = hh->name();
    if (!name[0]) name = fallback_name;

    // The firmware returns the same buffer after a WebUSB name change.
    // Keep a copy to compare its contents before rebuilding the glyph strip.
    int i = 0;
    while (name[i] && name[i] == cached_name[i]) i++;
    if (name[i] == cached_name[i]) return false;
    for (; name[i]; i++) cached_name[i] = name[i];
    cached_name[i] = '\0';
    // Keep the saved spelling in the cache even when the font draws it blank.
    if (!capture_name(cached_name)) capture_name(fallback_name);
    return true;
}

static pose_t name_pose(uint32_t t) {
    // Fit short names across the center and keep the middle of very long
    // names large enough to see during the spin.
    int fit = clamp((HH_GRID_W - 1) * ONE / text_width, 112, ONE);
    pose_t p = {.scale = fit};
    int side = t <= scroll.loop_ms / 2 ? 1 : -1;
    int mirrored = (int)(side > 0 ? t : scroll.loop_ms - t);
    if (mirrored < TURN_MS) {
        int u = (int)mirrored * EASE_ONE / TURN_MS;
        int zoom = hh->sin8((uint8_t)(u * ONE / EASE_ONE)) - 128;
        if (side > 0) p.angle = 2 * ONE * ease(u) / EASE_ONE;
        p.scale = fit * (ONE + zoom * (zoom >= 0 ? 8 : 5) / 5) / ONE;
    } else if (mirrored < scroll.read_ms) {
        int u = ease(clamp((mirrored - TURN_MS) * EASE_ONE / scroll.pan_ms, 0, EASE_ONE));
        p.scale += (ONE - fit) * u / EASE_ONE;
        int target = side > 0 ? scroll.start_x : scroll.end_x;
        p.x = target * ONE * u / EASE_ONE;
    } else {
        int u = ease(((int)t - scroll.read_ms) * EASE_ONE / ((int)scroll.loop_ms - 2 * scroll.read_ms));
        p.scale = ONE;
        p.x = scroll.start_x * ONE + (scroll.end_x - scroll.start_x) * ONE * u / EASE_ONE;
    }
    // Start the closing turn during the return pan so it is already moving
    // when the zoom reaches the centered pose.
    if (side < 0 && mirrored < TURN_MS + TURN_OVERLAP_MS) {
        int u = EASE_ONE - mirrored * EASE_ONE / (TURN_MS + TURN_OVERLAP_MS);
        p.angle = -2 * ONE * ease(u) / EASE_ONE;
    }
    return p;
}

static int ink(int x, int y) {
    return x >= 0 && x < text_width && y >= 0 && y < HH_FONT_H && (columns[x] & (1u << y));
}

// Sample the glyph strip backwards through the transform. Blending the four
// surrounding pixels keeps strokes continuous as they turn or shrink.
static int sample(int x, int y) {
    int col = x >> 8, row = y >> 8;
    int dx = x & 255, dy = y & 255;
    int top = ink(col, row) * (ONE - dx) + ink(col + 1, row) * dx;
    int bottom = ink(col, row + 1) * (ONE - dx) + ink(col + 1, row + 1) * dx;
    return (top * (ONE - dy) + bottom * dy) >> 8;
}

static int light(int phase, int width, int peak) {
    int distance = ((phase + 128) & 255) - 128;
    if (distance < 0) distance = -distance;
    return distance < width ? peak * (width - distance) / width : 0;
}

static int pulse(uint32_t t, uint32_t start, int radius) {
    if (t < start || t >= start + PULSE_MS) return 0;
    int front = -32 + (int)(t - start) * 320 / PULSE_MS;
    int distance = front - radius;
    if (distance < 0) distance = -distance;
    return clamp(152 - 5 * distance, 0, 152);
}

static int flash(uint32_t t, uint32_t cycle, int radius) {
    uint32_t start = TURN_MS / 4 - 150;
    return pulse(t, start, radius) + pulse(t, cycle - start - PULSE_MS, radius);
}

static void draw(uint32_t t) {
    pose_t p = name_pose(t);
    uint32_t cycle = scroll.loop_ms;
    int sine = (hh->sin8((uint8_t)p.angle) - 128) * ONE * ONE / (127 * p.scale);
    int cosine = (hh->sin8((uint8_t)(p.angle + 64)) - 128) * ONE * ONE / (127 * p.scale);
    int source_x = (text_width - 1) * ONE / 2;
    int source_y = (HH_FONT_H - 1) * ONE / 2;
    int diagonal_a = (cosine + sine) / 4;
    int diagonal_b = (cosine - sine) / 4;
    int antialias = clamp(224 - p.scale, 0, 64);
    int sweep_ms = (int)cycle - 2 * TURN_MS - TURN_OVERLAP_MS;
    int sweep = clamp((int)t - TURN_MS, 0, sweep_ms);
    int spin = 3 * ONE * ease(sweep * EASE_ONE / sweep_ms) / EASE_ONE + p.angle;
    int color_cycle = (int)(t * ONE / cycle);

    hh->clear();
    for (int y = 0; y < HH_GRID_H; y++) {
        for (int x = 0; x < HH_GRID_W; x++) {
            uint16_t slot = hh->grid[y][x];
            if (slot == HH_NONE) continue;
            int dx = x * ONE - CENTER_X - p.x;
            int dy = y * ONE - CENTER_Y;
            int sx = source_x + (cosine * dx + sine * dy) / ONE;
            int sy = source_y + (cosine * dy - sine * dx) / ONE;
            int coverage = sample(sx, sy);
            if (antialias) {
                int average = (sample(sx + diagonal_a, sy + diagonal_b) + sample(sx - diagonal_a, sy - diagonal_b) +
                               sample(sx + diagonal_b, sy - diagonal_a) + sample(sx - diagonal_b, sy + diagonal_a)) / 4;
                coverage += (average - coverage) * antialias / 64;
            }
            int level = coverage * 235 / ONE;
            hh->set(slot, (uint8_t)clamp(level + level * flash(t, cycle, hh->polar[slot][0]) / 400, 0, 255));
        }
    }
    for (int i = 0; i < HH_EDGE_COUNT; i++) {
        uint16_t slot = hh->edge[i];
        int radius = hh->polar[slot][0];
        int phase = hh->polar[slot][1] - spin + radius / 2;
        int level = 5 + light(phase, 36, 118) + light(phase + 128, 36, 118);
        hh->set(slot, (uint8_t)clamp(level + flash(t, cycle, radius), 0, 255));
    }
    for (int i = 0; i < HH_RGB_COUNT; i++) {
        uint16_t slot = hh->rgb[i].r;
        int radius = hh->polar[slot][0];
        int phase = hh->polar[slot][1] - spin + radius / 2;
        int burst = flash(t, cycle, radius);
        int level = 16 + light(phase, 54, 158) + light(phase + 128, 54, 158) + burst;
        uint8_t hue = (uint8_t)(color_cycle + 2 * hh->polar[slot][1] + radius / 2);
        uint32_t color = hh->hsv(hue, (uint8_t)(235 - burst), (uint8_t)clamp(level, 0, 255));
        hh->set_rgb(i, HH_RED(color), HH_GREEN(color), HH_BLUE(color));
    }
}

static void init(const hh_api_t* api) {
    hh = api;
    cached_name[0] = '\0';
    refresh_name();
    scene_ms = 0;
    last_frame = hh->millis();
    draw(scene_ms);
}

static void tick(uint32_t elapsed_ms) {
    (void)elapsed_ms;
    uint32_t now = hh->millis();
    uint32_t elapsed = now - last_frame;
    if (elapsed < FRAME_MS) return;
    last_frame = now;
    bool changed = refresh_name();
    uint32_t cycle = scroll.loop_ms;
    scene_ms = changed ? 0 : (scene_ms + elapsed % cycle) % cycle;
    draw(scene_ms);
}

HH_ANIMATION(init, tick);
