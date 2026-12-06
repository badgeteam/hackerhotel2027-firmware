#include "menu.h"
#include <string.h>
#include "apps/hhapp.h"
#include "ch643_ledpwm.h"
#include "font.h"
#include "layout.h"
#include "persist.h"
#include "power.h"
#include "store.h"
#include "vsense.h"

#define FRAME_MS 33              // about 30 frames per second
#define HOLD_MS 700              // a press this long is a hold, shorter a tap
#define MENU_TIMEOUT_MS 20000    // no button: the menu closes
#define EDIT_TIMEOUT_MS 60000    // no button: the editor closes without saving
#define REPEAT_DELAY_MS 400      // previous / next held: repeat after this
#define REPEAT_MS 110            // and then every this
#define TEXT_Y 4                 // the label's top row
#define KEY_NEXT HH_BTN_D

// The menu's entries: the name tag, the store's items, then the settings
enum { ENTRY_NAMETAG, ENTRY_ITEM, ENTRY_EDIT, ENTRY_BRIGHTNESS, ENTRY_BATTERY, ENTRY_KEYS, ENTRY_SLEEP, ENTRY_UPDATE };
#define ENTRIES_BEFORE_ITEMS 1
#define ENTRIES_AFTER_ITEMS 6

// The characters of the name editor, in the order previous / next step
// through them
static const char s_chars[] = " ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-.!?'*:/#@&+_";

static const uint8_t s_levels[HH_BRIGHTNESS_LEVELS] = {8, 16, 32, 64, 128, 255};  // brightness

static unsigned s_cursor;  // the entry shown
static bool s_editing;
static uint32_t s_shown_ms;  // since the entry (or the editor's position) changed
static uint32_t s_idle_ms;   // since a button was last down
static uint32_t s_frame_ms = FRAME_MS;

static uint32_t s_a_ms;  // how long A has been down
static bool s_a_down, s_a_held, s_a_ignore;
static uint8_t s_repeat_key;
static uint32_t s_repeat_ms;

static char s_name[HH_NAME_MAX + 1];  // the editor's name, blank-padded
static uint8_t s_pos;                 // the editor's position

static uint8_t key_prev(void) { return Persist_Keys() == MENU_KEYS_VERTICAL ? HH_BTN_B : HH_BTN_C; }
static uint8_t key_back(void) { return Persist_Keys() == MENU_KEYS_VERTICAL ? HH_BTN_C : HH_BTN_B; }

static unsigned entry_count(void) { return ENTRIES_BEFORE_ITEMS + Store_Count() + ENTRIES_AFTER_ITEMS; }

static int entry_kind(unsigned e, uint8_t* item) {
    unsigned items = Store_Count();
    if (e < ENTRIES_BEFORE_ITEMS) return ENTRY_NAMETAG;
    if (e < ENTRIES_BEFORE_ITEMS + items) {
        *item = (uint8_t)(e - ENTRIES_BEFORE_ITEMS);
        return ENTRY_ITEM;
    }
    return ENTRY_EDIT + (int)(e - ENTRIES_BEFORE_ITEMS - items);
}

// Tap (1) or hold (2) of A, or nothing (0)
static int a_gesture(uint32_t elapsed_ms, uint8_t held) {
    bool down = held & HH_BTN_A;
    if (s_a_ignore) {  // the hold that opened the menu: wait for its release
        if (!down) s_a_ignore = false;
        return 0;
    }
    if (down) {
        s_a_ms = s_a_down ? s_a_ms + elapsed_ms : 0;
        s_a_down = true;
        if (!s_a_held && s_a_ms >= HOLD_MS) {
            s_a_held = true;
            return 2;
        }
        return 0;
    }
    int tap = s_a_down && !s_a_held;
    s_a_down = s_a_held = false;
    return tap;
}

// -1 / 1 for previous / next: on the press, and repeated while it is held
static int step(uint32_t elapsed_ms, uint8_t pressed, uint8_t held) {
    uint8_t prev = key_prev();
    if (pressed & (prev | KEY_NEXT)) {
        s_repeat_key = pressed & KEY_NEXT ? KEY_NEXT : prev;
        s_repeat_ms = 0;
        return s_repeat_key == KEY_NEXT ? 1 : -1;
    }
    if (!s_repeat_key || !(held & s_repeat_key)) {
        s_repeat_key = 0;
        return 0;
    }
    s_repeat_ms += elapsed_ms;
    if (s_repeat_ms < REPEAT_DELAY_MS) return 0;
    s_repeat_ms -= REPEAT_MS;
    return s_repeat_key == KEY_NEXT ? 1 : -1;
}

void Menu_StepBrightness(int dir) {
    uint8_t now = LEDMatrix_GetBrightness();
    unsigned n = sizeof s_levels;
    for (unsigned k = 0; k < n; k++) {
        unsigned i = dir > 0 ? k : n - 1 - k;
        if (dir > 0 ? s_levels[i] > now : s_levels[i] < now) {
            LEDMatrix_SetBrightness(s_levels[i]);
            return;
        }
    }
}

int Menu_BrightnessLevel(void) {
    uint8_t now = LEDMatrix_GetBrightness();
    int i = (int)sizeof s_levels - 1;
    while (i > 0 && s_levels[i] > now) i--;
    return i;
}

// HH_NONE (a grid cell without a LED) and anything past the LEDs: nothing
static void set_slot(uint16_t slot, uint8_t v) {
    LEDMatrix_SetSlot(slot, v);
}

void Menu_DrawBrightness(void) {
    for (int y = MENU_LEVEL_Y - 1; y <= MENU_LEVEL_Y + 1; y++)
        for (int x = 0; x < HH_GRID_W; x++) set_slot(layout_grid[y][x], 0);
    // Row 13 has LEDs in columns 3 .. 13: the dots in 3, 5, .. 13
    int level = Menu_BrightnessLevel();
    for (int i = 0; i < HH_BRIGHTNESS_LEVELS; i++) set_slot(layout_grid[MENU_LEVEL_Y][3 + 2 * i], i <= level ? 255 : 40);
}

// A battery icon, upright, columns 4..12 and rows 2..14: the same pixel
// math as the charging screen style (apps/nametag/styles.c, STYLE_BATTERY),
// redrawn here directly on the grid since the firmware has no style_draw of
// its own. `level` 0..10 fills it from empty; 11 and up is full and static.
static void draw_battery_icon(unsigned level) {
    for (int y = 0; y < HH_GRID_H; y++)
        for (int x = 0; x < HH_GRID_W; x++) {
            unsigned u = (unsigned)x - 4, w = (unsigned)y - 2;
            uint8_t v;
            if (u > 8 || w > 12 || (!w && u - 3 > 2))
                v = 0;  // off the icon
            else if (!w || u - 1 > 6 || w - 2 > 9)
                v = 120;  // the tip and the outline
            else
                v = u - 2 <= 4 && w - 3 <= 7 && w + level >= 11 ? 255 : 0;  // the fill
            set_slot(layout_grid[y][x], v);
        }
}

// A 3 x 5 digit, just for the voltage (X.XXv): font.c's 5 x 8 font is too
// wide to fit "4.98v" (5 characters, 29 columns at FONT_ADVANCE 6) in the
// grid's 17 columns without scrolling. One row per byte, bit 2 its left column.
static const uint8_t MINI_DIGITS[10][5] = {
    {0x7, 0x5, 0x5, 0x5, 0x7},  // 0
    {0x2, 0x6, 0x2, 0x2, 0x7},  // 1
    {0x7, 0x1, 0x7, 0x4, 0x7},  // 2
    {0x7, 0x1, 0x7, 0x1, 0x7},  // 3
    {0x5, 0x5, 0x7, 0x1, 0x1},  // 4
    {0x7, 0x4, 0x7, 0x1, 0x7},  // 5
    {0x7, 0x4, 0x7, 0x5, 0x7},  // 6
    {0x7, 0x1, 0x1, 0x1, 0x1},  // 7
    {0x7, 0x5, 0x7, 0x5, 0x7},  // 8
    {0x7, 0x5, 0x7, 0x1, 0x7},  // 9
};
static const uint8_t MINI_V[5] = {0x5, 0x5, 0x5, 0x5, 0x2};

static void draw_mini_glyph(int x, int y, const uint8_t rows[5], uint8_t value) {
    for (int r = 0; r < 5; r++)
        for (int c = 0; c < 3; c++)
            if (rows[r] >> (2 - c) & 1) set_slot(layout_grid[y + r][x + c], value);
}

// The voltage, X.XXv: 2 digits (3 cols) + the decimal point (1 col, sharing
// the gap after the first) + 2 digits (3 cols + 1 col gap, twice) + v (3
// cols) = 15 columns, centred with a 1-column margin either side.
static void draw_voltage(unsigned mv, int y, uint8_t value) {
    unsigned tenths = mv % 1000 / 10;
    int x = 1;
    draw_mini_glyph(x, y, MINI_DIGITS[mv / 1000 % 10], value);
    set_slot(layout_grid[y + 4][x + 3], value);  // the decimal point
    draw_mini_glyph(x + 4, y, MINI_DIGITS[tenths / 10], value);
    draw_mini_glyph(x + 8, y, MINI_DIGITS[tenths % 10], value);
    draw_mini_glyph(x + 12, y, MINI_V, value);
}

// A generic single-cell LiPo's open-circuit voltage at 1/8 steps of state
// of charge (12.5 % apart, to match the icon's 8 fill steps), lowest first:
// a guess, not a measurement (this reads VDD, not the cell itself, and the
// real curve depends on the cell, its age, the load and temperature).
static const uint16_t SOC_MV[8] = {3670, 3750, 3780, 3820, 3880, 3950, 4040, 4200};

static unsigned battery_level(unsigned mv) {
    unsigned level = 0;
    while (level < 8 && mv >= SOC_MV[level]) level++;
    return level;
}

// BATTERY in the menu: while the battery charges (power.h), the icon fills
// over and over, a row every 300 ms (PB22, the XT4054's CHRG output); while
// it does not, the voltage from the internal ADC (vsense.h) and the icon,
// filled to the step SOC_MV puts it at, alternate every 2 s, both ms since
// this entry was reached (s_shown_ms, as Text_DrawLabel uses for the title
// it replaces).
static void draw_battery(void) {
    if (Power_Charging()) {
        draw_battery_icon(s_shown_ms / 300 % 11);
        return;
    }
    if (s_shown_ms / 2000 % 2) {
        draw_battery_icon(battery_level(Vsense_MilliVolts()));
        return;
    }
    draw_voltage(Vsense_MilliVolts(), 6, 255);
}

// Charging: a bright green wave runs from the hub (rank 0) to the tip
// (rank 6) along every arm and loops, like current flowing into the cell;
// a cooling blue tint and a fading tail behind it. ARM_WAVE_MS: one sweep.
#define ARM_WAVE_MS 900
static void draw_arms_charging(uint32_t t) {
    int head = (int)(t % ARM_WAVE_MS) * 7 / ARM_WAVE_MS;  // the wave's leading edge, rank 0 .. 6
    for (int i = 0; i < HH_RGB_COUNT; i++) {
        const hh_rgb_t* led = &layout_rgb[i];
        int behind = head - led->rank;  // > 0: already swept over; 0: the bright head; < 0: not yet
        uint8_t g = behind < 0 ? 20 : behind == 0 ? 255 : behind < 3 ? (uint8_t)(200 - behind * 40) : 110;
        LEDMatrix_SetSlot(led->r, 0);
        LEDMatrix_SetSlot(led->g, g);
        LEDMatrix_SetSlot(led->b, (uint8_t)(g / 3));  // a cool cast, not a warm one
    }
}

// Not charging: battery_level() (0 .. 8) as how far up each arm is lit,
// rank 0 .. 6; red low, amber mid, green high. A dim ripple runs from the
// top of the lit part down to the hub and loops, like charge draining out.
// ARM_RIPPLE_MS: one sweep.
#define ARM_RIPPLE_MS 1500
static void draw_arms_draining(unsigned level, uint32_t t) {
    int lit = (int)level * 6 / 8;  // the topmost lit rank, 0 .. 6
    uint8_t cr = level <= 5 ? 220 : 0;
    uint8_t cg = level <= 2 ? 20 : level <= 5 ? 150 : 200;
    int ripple = lit - (int)((t % ARM_RIPPLE_MS) * (unsigned)(lit + 1) / ARM_RIPPLE_MS);
    for (int i = 0; i < HH_RGB_COUNT; i++) {
        const hh_rgb_t* led = &layout_rgb[i];
        int d = lit - led->rank;
        uint8_t v = d < 0 ? 0 : led->rank == (unsigned)ripple ? 60 : 255;  // past the charge: off; the ripple: dim
        LEDMatrix_SetSlot(led->r, (uint8_t)(cr * v / 255));
        LEDMatrix_SetSlot(led->g, (uint8_t)(cg * v / 255));
        LEDMatrix_SetSlot(led->b, 0);
    }
}

void Menu_Arms(uint8_t r, uint8_t g, uint8_t b) {
    for (int i = 0; i < HH_RGB_COUNT; i++) {
        const hh_rgb_t* led = &layout_rgb[i];
        LEDMatrix_SetSlot(led->r, r);
        LEDMatrix_SetSlot(led->g, g);
        LEDMatrix_SetSlot(led->b, b);
    }
}

// The outline lights the part from..to of 0..total, clockwise from the top
static void outline(unsigned from, unsigned to, unsigned total) {
    for (unsigned j = 0; j < HH_EDGE_COUNT; j++) {
        unsigned at = j * total;
        set_slot(layout_edge[j], at >= from * HH_EDGE_COUNT && at < to * HH_EDGE_COUNT ? 200 : 0);
    }
}

static void copy_label(char* dst, const char* src, unsigned max) {
    unsigned i = 0;
    for (; i < max && src[i]; i++) dst[i] = src[i];
    dst[i] = 0;
}

static void draw_menu(void) {
    LEDMatrix_Clear();
    char label[STORE_NAME_LEN + 1];
    uint8_t item = 0;
    int kind = entry_kind(s_cursor, &item);
    const store_item_t* it = kind == ENTRY_ITEM ? Store_Item(item) : NULL;
    // by entry kind; an item shows its name ("?" if it has gone)
    static const char* const LABELS[] = {"NAME TAG", "?", "EDIT NAME", "BRIGHTNESS", "BATTERY", "BUTTONS C D", "SLEEP", "UPDATE"};
    const char* text = LABELS[kind];
    if (it) text = it->name;
    if (kind == ENTRY_KEYS && Persist_Keys() == MENU_KEYS_VERTICAL) text = "BUTTONS B D";
    if (kind == ENTRY_BATTERY) {
        draw_battery();  // takes the whole grid; no title (it would clash with the icon)
    } else {
        copy_label(label, text, STORE_NAME_LEN);
        Text_DrawLabel(label, TEXT_Y, s_shown_ms, 255);
        if (kind == ENTRY_BRIGHTNESS) Menu_DrawBrightness();
    }
    outline(s_cursor, s_cursor + 1, entry_count());
    // The arms show the group: the name tag orange, animations purple,
    // texts blue, apps green, the badge's settings white
    if (kind == ENTRY_NAMETAG)
        Menu_Arms(255, 110, 0);
    else if (kind == ENTRY_ITEM && it && it->type == STORE_TYPE_ANIMATION)
        Menu_Arms(150, 0, 255);
    else if (kind == ENTRY_ITEM && it && it->type == STORE_TYPE_TEXT)
        Menu_Arms(0, 120, 255);
    else if (kind == ENTRY_ITEM)
        Menu_Arms(0, 255, 60);
    else if (kind == ENTRY_BATTERY && Power_Charging())
        draw_arms_charging(s_shown_ms);
    else if (kind == ENTRY_BATTERY)
        draw_arms_draining(battery_level(Vsense_MilliVolts()), s_shown_ms);
    else
        Menu_Arms(120, 120, 120);
}

static unsigned name_length(void) {  // without the blanks at the end
    unsigned n = HH_NAME_MAX;
    while (n && s_name[n - 1] == ' ') n--;
    return n;
}

static void draw_editor(void) {
    LEDMatrix_Clear();
    // The name, with the character being changed bright in the middle and
    // a blinking line under it
    int x = (HH_GRID_W - FONT_W) / 2 - s_pos * FONT_ADVANCE;
    Text_Draw(x, TEXT_Y, s_name, 80);
    char c[2] = {s_name[s_pos], 0};
    Text_Draw(x + s_pos * FONT_ADVANCE, TEXT_Y, c, 255);
    if (s_shown_ms % 600 < 400)
        for (int dx = 0; dx < FONT_W; dx++) set_slot(layout_grid[TEXT_Y + FONT_H][(HH_GRID_W - FONT_W) / 2 + dx], 255);
    unsigned len = name_length();
    outline(0, s_pos + 1u, (len > s_pos ? len : s_pos) + 1u);  // how far into the name
    Menu_Arms(120, 120, 120);
}

static void start_editor(void) {
    memset(s_name, ' ', HH_NAME_MAX);
    s_name[HH_NAME_MAX] = 0;
    const char* now = Persist_Name();
    for (unsigned i = 0; i < HH_NAME_MAX && now[i]; i++) s_name[i] = now[i];
    s_pos = 0;
    s_editing = true;
    s_shown_ms = 0;
}

static void edit_char(int dir) {
    const char* at = strchr(s_chars, s_name[s_pos]);
    int n = (int)sizeof s_chars - 1;
    int i = at && s_name[s_pos] ? (int)(at - s_chars) : 0;
    s_name[s_pos] = s_chars[(i + dir + n) % n];
}

void Menu_Open(uint8_t current) {
    s_editing = false;
    s_cursor = current < Store_Count() ? ENTRIES_BEFORE_ITEMS + current : 0;
    s_shown_ms = s_idle_ms = 0;
    s_frame_ms = FRAME_MS;
    s_a_ignore = true;  // A is still down from the hold that opened the menu
    s_a_down = s_a_held = false;
    s_repeat_key = 0;
}

menu_result_t Menu_Tick(uint32_t elapsed_ms, uint8_t pressed, uint8_t held, uint8_t* item) {
    int a = a_gesture(elapsed_ms, held);
    int dir = step(elapsed_ms, pressed, held);
    s_idle_ms = held ? 0 : s_idle_ms + elapsed_ms;
    s_shown_ms += elapsed_ms;

    if (s_editing) {
        if (s_idle_ms >= EDIT_TIMEOUT_MS) return MENU_KEEP;  // not saved
        if (dir) edit_char(dir);
        unsigned len = name_length();
        if (pressed & key_back()) s_pos = (uint8_t)(s_pos ? s_pos - 1u : len < HH_NAME_MAX ? len : HH_NAME_MAX - 1u);
        if (a == 1) {  // next position; one blank after the end, back to the start
            s_pos = (uint8_t)(s_pos >= len || s_pos + 1 >= HH_NAME_MAX ? 0 : s_pos + 1);
            s_shown_ms = 0;
        }
        if (a == 2) {
            Persist_SetName(s_name, len);
            return MENU_NAMETAG;
        }
    } else {
        unsigned count = entry_count();
        if (s_cursor >= count) s_cursor = count - 1;  // the store changed
        if (a == 2 || s_idle_ms >= MENU_TIMEOUT_MS) return MENU_KEEP;
        if (dir) {
            s_cursor = (s_cursor + count + (unsigned)dir) % count;
            s_shown_ms = 0;
        }
        if (a == 1) {
            switch (entry_kind(s_cursor, item)) {
                case ENTRY_NAMETAG: return MENU_NAMETAG;
                case ENTRY_ITEM: return MENU_RUN;
                case ENTRY_EDIT: start_editor(); break;
                case ENTRY_BRIGHTNESS:  // the next level, from the top back to the lowest
                    if (LEDMatrix_GetBrightness() >= s_levels[sizeof s_levels - 1])
                        LEDMatrix_SetBrightness(s_levels[0]);
                    else
                        Menu_StepBrightness(1);
                    break;
                case ENTRY_BATTERY: break;  // a view, not a setting: A does nothing
                case ENTRY_KEYS:
                    Persist_SetKeys(Persist_Keys() == MENU_KEYS_VERTICAL ? MENU_KEYS_HORIZONTAL : MENU_KEYS_VERTICAL);
                    s_shown_ms = 0;
                    break;
                case ENTRY_SLEEP: return MENU_SLEEP;
                default: return MENU_UPDATE;
            }
        }
    }

    s_frame_ms += elapsed_ms;
    if (s_frame_ms >= FRAME_MS || pressed) {
        s_frame_ms = 0;
        if (s_editing)
            draw_editor();
        else
            draw_menu();
    }
    return MENU_OPEN;
}
