#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "bootloader.h"
#include "buttons.h"
#include "ch32fun.h"
#include "ch643_ledpwm.h"
#include "debug_output.h"
#include "infrared.h"
#include "app_host.h"
#include "layout.h"
#include "menu.h"
#include "nametag.h"
#include "pattern_player.h"
#include "persist.h"
#include "power.h"
#include "standby.h"
#include "store.h"
#include "vsense.h"
#include "webusb_protocol.h"

#define TICK_MS 5

int _write(int fd, const char* buf, int size) {
    // This is an override for the built-in write function, to prevent stalling
    // when the debug probe is not connected
    (void)fd;
    debug_output_write(buf, size);
    return size;
}

#define IR_ADDRESS           0x00
#define IR_COMMAND_TOP_ON    0x01  // first half of the rows 255, second half 0
#define IR_COMMAND_BOTTOM_ON 0x02  // first half of the rows 0, second half 255

static void fill_halves(uint8_t top, uint8_t bottom) {
    for (unsigned slot = 0; slot < LED_MATRIX_SLOTS; slot++) LEDMatrix_SetSlot(slot, slot < LED_MATRIX_SLOTS / 2 ? top : bottom);
}

// The buttons: A (PB20) menu, B (PC5) back, C (PC4) left / less, D (PB18)
// right / more. Hold A this long for the menu; in an app longer, since the
// app has A too. Outside apps, a shorter press of A (a tap) puts the badge
// in standby, B shows the next animation or text, and C / D make the
// LEDs darker / brighter.
#define MENU_HOLD_MS 700
#define MENU_HOLD_APP_MS 1000

// A badge that has never saved a brightness starts at 32 of 255 (12.5 %),
// as the old firmware did: full brightness dazzles and drains the battery
#define START_BRIGHTNESS 32

static uint8_t own_brightness(void) { return Persist_Brightness() ? Persist_Brightness() : START_BRIGHTNESS; }

// What the LEDs showed when the menu opened, to put back when it closes
static uint8_t s_saved_leds[LED_MATRIX_ROWS * LED_MATRIX_COLS];

static void save_leds(void) {
    LEDMatrix_GetFrame(s_saved_leds);
}

static void restore_leds(void) {
    LEDMatrix_SetFrame(s_saved_leds);
}

static bool item_runs(void) { return g_app_mode == APP_MODE_FLASH_PATTERN || g_app_mode == APP_MODE_APP; }

// The app that runs is an animation (HH_ANIMATION(), apps/hhapp.h): the
// firmware keeps the buttons, as for a stored animation
static bool s_anim_app;

// Whether the firmware has the buttons: outside apps, and in an animation app
static bool firmware_keys(void) { return g_app_mode != APP_MODE_APP || s_anim_app; }

// In the ring of B (browse_next): animations, texts and animation apps
static bool in_ring(const store_item_t* item) {
    return item && (item->type != STORE_TYPE_APP || AppHost_IsAnimation(Store_Payload(item)));
}

// Into the USB boot ROM (UPDATE in the menu, or BOOT_ROM from the web interface),
// writing a pending change to the persistent record first
static void enter_boot_rom(void) {
    AppHost_Stop();
    Persist_Flush(PERSIST_SETTLE_MS);
    jump_to_bootloader();
}

// Hold C + D this long, anywhere, for the boot ROM: also on a badge whose
// menu does not work. No app makes people hold both for this long.
#define BOOT_HOLD_MS 3000
#define BOOT_ARROW_MS 1000  // then the arrow runs this long

// An arrow runs down the grid for a second, so people see that the held
// C + D works. Then the badge goes into the boot ROM. `brightness` is the
// brightness from before C or D went down: an app may change it on C or D.
static void boot_rom_arrow(uint8_t brightness) {
    LEDMatrix_SetBrightness(brightness);
    Persist_SetBrightness(brightness);
    for (uint32_t ms = 0; ms < BOOT_ARROW_MS; ms += TICK_MS) {
        LEDMatrix_Clear();
        int shift = (int)(ms * 4 / BOOT_ARROW_MS);  // 4 rows in the second
        // the shaft 3 wide and 9 high, then the head: 7, 5, 3 and 1 wide
        for (int y = 0; y < 13; y++) {
            int half = y < 9 ? 1 : 12 - y;
            for (int x = HH_GRID_W / 2 - half; x <= HH_GRID_W / 2 + half; x++) {
                uint16_t slot = layout_grid[y + shift][x];
                LEDMatrix_SetSlot(slot, 255);
            }
        }
        LEDMatrix_Show();
        Delay_Ms(TICK_MS);
    }
    enter_boot_rom();
}

// In APP_MODE_FLASH_PATTERN: a text item plays (nametag.h), not an animation.
// Both play from the store's flash, so the store treats them the same.
static bool s_text_plays;

// The factory test (docs/FACTORY_TEST.md) is an app, apps/factory, stored
// as FACTORY: `make factory-image` puts it in a new badge's store, and
// tools/badge.py factory stores it. It runs at power-on until the test has
// passed. It runs at full brightness: that is not kept, and the badge's
// own comes back after it.
static bool s_factory;  // the factory app runs

static void factory_end(void) {
    if (s_factory) LEDMatrix_SetBrightness(own_brightness());
    s_factory = false;
}

// The factory app's index in the store, or STORE_NONE. Once the test has
// passed (the app records that, persist.h), the app goes from the store:
// after the pass screen, or at the next power-on if the badge lost power
// or the host stopped the app before that.
static uint8_t factory_item(void) {
    for (uint8_t i = 0; i < Store_Count(); i++) {
        const store_item_t* item = Store_Item(i);
        if (item->type != STORE_TYPE_APP || memcmp(item->name, "FACTORY", 8)) continue;
        if (!Persist_FactoryPassed()) return i;
        Store_Delete(i);
        break;
    }
    return STORE_NONE;
}

// Starts store item `index`: an animation or a text plays, an app runs.
// Whatever ran before stops; if the item cannot start, the badge shows the
// name tag.
static void run_item(uint8_t index) {
    AppHost_Stop();
    factory_end();
    g_app_mode = APP_MODE_NAMETAG;
    s_anim_app = false;
    const store_item_t* item = Store_Item(index);
    if (!item) return;
    g_running_item = index;
    s_text_plays = item->type == STORE_TYPE_TEXT;
    if (item->type == STORE_TYPE_ANIMATION) {
        if (PatternPlayer_Start(Store_Payload(item), item->length)) g_app_mode = APP_MODE_FLASH_PATTERN;
    } else if (s_text_plays) {
        if (Nametag_StartText(Store_Payload(item), item->length)) g_app_mode = APP_MODE_FLASH_PATTERN;
    } else if (item->type == STORE_TYPE_APP && AppHost_Start(Store_Payload(item), item->length, item->name)) {
        g_app_mode = APP_MODE_APP;
        s_factory = !memcmp(item->name, "FACTORY", 8);
        s_anim_app = AppHost_IsAnimation(Store_Payload(item));
    }
}

// A press of B (x / back) where the firmware has the buttons: the next
// stop in the ring of the name tag, then every animation, text and
// animation app (in_ring) in store order, then the name tag again. Other
// apps are not in the ring: such an app keeps B for itself, so stepping
// into one would end the stepping (leave an app with the menu). From the
// name tag or the host's drawing (custom mode): the first in the ring. An
// item that cannot start (the store checks less than the player) is
// skipped too, so it does not hide the items after it.
static void browse_next(void) {
    int i = g_app_mode == APP_MODE_FLASH_PATTERN || g_app_mode == APP_MODE_APP ? g_running_item + 1 : 0;
    for (; i < Store_Count(); i++) {
        if (in_ring(Store_Item((uint8_t)i))) {
            run_item((uint8_t)i);
            if (g_app_mode != APP_MODE_NAMETAG) return;
        }
    }
    AppHost_Stop();
    s_anim_app = false;
    g_app_mode = APP_MODE_NAMETAG;
}

// What the firmware does with the buttons where it has them (firmware_keys):
// C (left, less) and D (right, more) one brightness level down or up, B
// (x / back) the next in the ring, and a tap of A (menu) standby. `fresh`:
// the firmware did not have the buttons on the previous pass, so a press
// of A that went down before is no tap.
static void own_keys(uint8_t buttons, uint8_t held, bool fresh) {
    static bool a_tap;  // A went down while the firmware had the buttons, and so far it is a tap

    // C and D, on the press. Not the second of C + D: that press starts the
    // boot ROM chord, which puts back the brightness from before it.
    if ((buttons & HH_BTN_C) && !(held & HH_BTN_D)) Menu_StepBrightness(-1);
    if ((buttons & HH_BTN_D) && !(held & HH_BTN_C)) Menu_StepBrightness(1);

    // B: the next animation or text (browse_next), on the press
    if (buttons & HH_BTN_B) browse_next();

    // A tap of A: standby, on its release, as soon as it can be told from a
    // hold (which opens the menu). Not a tap: a press that started in an
    // app, the menu or the factory test, or one with another button down
    // during it.
    if (fresh) a_tap = false;
    if (buttons & HH_BTN_A) a_tap = true;
    if (held & ~HH_BTN_A) a_tap = false;
    if (a_tap && !(held & HH_BTN_A)) {
        a_tap = false;
        standby();
        buttons_ignore_held();  // the press that woke the badge
    }
}

int main(void) {
    SystemInit();
    funGpioInitAll();
    Layout_Init();  // the LEDs' gamma, before the row scan starts

    LEDMatrix_Init();
    buttons_init();
    WebUSB_Init();
    infrared_init();
    Power_Init();
    Vsense_Init();

    Persist_Init();
    // the brightness from last time (the menu, the host or an app set it)
    LEDMatrix_SetBrightness(own_brightness());

    // Start the boot item from the store, unless a button is held: then
    // the badge starts without it (in case it is an app that hangs).
    // Without a boot item, the name tag.
    g_app_mode = APP_MODE_NAMETAG;
    // The factory test first, while it is in the store and has not passed
    uint8_t factory = factory_item();
    if (factory != STORE_NONE) {
        run_item(factory);
    } else if (buttons_raw()) {
        buttons_ignore_held();  // that press is not a command
    } else if (Store_BootItem() != STORE_NONE) {
        run_item(Store_BootItem());
    }

    uint32_t last_tick = funSysTick32();
    uint32_t hold_ms = 0;   // how long A has been down
    uint32_t boot_ms = 0;   // how long C + D have been down together
    uint8_t chord_brightness = own_brightness();  // from before C or D went down
    uint8_t last_mode = 0;  // to start the name tag when it comes on
    bool menu_open = false;
    bool outside = false;      // the firmware had the buttons on the previous pass, to its end
    uint8_t menu_mode = 0, menu_item = STORE_NONE;  // what ran when it opened

    while (1) {
        LEDMatrix_Show();  // what the previous pass drew (the app, the menu, the name tag, the host)
        bool was_outside = outside;
        outside = false;
        WebUSB_HandleCommand();
        uint8_t run = WebUSB_TakeRunRequest();
        if (run != STORE_NONE) run_item(run);
        // a command from the host (custom mode, STOP, erase) ends the app
        if (g_app_mode != APP_MODE_APP) AppHost_Stop();
        if (!AppHost_Running()) factory_end();
        WebUSB_Poll();

        uint32_t elapsed_ms = (funSysTick32() - last_tick) / DELAY_MS_TIME;
        last_tick += elapsed_ms * DELAY_MS_TIME;

        // keep what the host, the app or the menu changed (not the
        // factory test's full brightness: factory_end() puts the badge's back)
        if (!s_factory) Persist_SetBrightness(LEDMatrix_GetBrightness());
        Persist_Flush(elapsed_ms);

        if (WebUSB_BootRomDue(elapsed_ms)) enter_boot_rom();

        // The charger's state, for apps' charging() and the factory test
        // (the NAMETAG app shows a charging screen)
        Power_Tick(elapsed_ms);
        Vsense_Tick(elapsed_ms);

        uint8_t buttons = buttons_poll();
        uint8_t held = buttons_down();

        // Hold C + D: the boot ROM, from the name tag, the menu, an app or
        // the factory test. The brightness is kept from before the chord,
        // but the badge's own from the factory test (not its full brightness).
        if (!(held & (HH_BTN_C | HH_BTN_D))) chord_brightness = s_factory ? own_brightness() : LEDMatrix_GetBrightness();
        boot_ms = (held & (HH_BTN_C | HH_BTN_D)) == (HH_BTN_C | HH_BTN_D) ? boot_ms + elapsed_ms : 0;
        if (boot_ms >= BOOT_HOLD_MS) boot_rom_arrow(chord_brightness);

        // Banana shots: outside apps (which take their own) they are taken
        // every pass, so none shows later; the name tag shows them, only
        // while it is on (and not those left from an app: see below)
        ir_shot_t shot;
        while (g_app_mode != APP_MODE_APP && infrared_receive_shot(&shot))
            if (g_app_mode == APP_MODE_NAMETAG && !menu_open)
                Nametag_Shot(shot.team, shot.command);

        // The menu (menu.h). While it is open, what ran before waits; a
        // command from the host that changes what runs closes it.
        if (menu_open && (g_app_mode != menu_mode || (item_runs() && g_running_item != menu_item))) menu_open = false;
        if (menu_open) {
            uint8_t item = STORE_NONE;
            menu_result_t r = Menu_Tick(elapsed_ms, buttons, held, &item);
            if (r != MENU_OPEN) {
                menu_open = false;
                hold_ms = 0;
                buttons_ignore_held();  // the press that closed it is not for what runs next
                if (r == MENU_RUN) {
                    run_item(item);
                } else if (r == MENU_NAMETAG) {
                    AppHost_Stop();
                    g_app_mode = APP_MODE_NAMETAG;
                } else if (r == MENU_UPDATE) {
                    enter_boot_rom();
                } else {  // KEEP or SLEEP: what ran goes on, as it was
                    restore_leds();
                    if (r == MENU_SLEEP) {
                        standby();
                        buttons_ignore_held();  // the press that woke the badge
                    }
                }
            }
            Delay_Ms(TICK_MS);
            continue;
        }

        // Hold A: the menu, also from an app (which gets the press of A too),
        // but not from the factory test
        hold_ms = held & HH_BTN_A && !s_factory ? hold_ms + elapsed_ms : 0;
        if (hold_ms >= (firmware_keys() ? MENU_HOLD_MS : MENU_HOLD_APP_MS)) {
            save_leds();
            menu_mode = g_app_mode;
            menu_item = g_running_item;
            Menu_Open(item_runs() ? g_running_item : STORE_NONE);
            menu_open = true;
            hold_ms = 0;
            Delay_Ms(TICK_MS);
            continue;
        }

        if (g_app_mode == APP_MODE_APP && s_anim_app) {
            // An animation app: the firmware has the buttons (it may start
            // the next item, or sleep), the app none
            own_keys(buttons, held, !was_outside);
            buttons = held = 0;
            outside = true;
        }
        if (g_app_mode == APP_MODE_APP) {
            // The app has the buttons and the infrared. The name tag starts
            // afresh after it, which drops the shots the app left queued.
            last_mode = APP_MODE_APP;
            if (!AppHost_Tick(elapsed_ms, buttons, held)) {
                AppHost_Stop();
                g_app_mode = APP_MODE_NAMETAG;
                buttons_ignore_held();
                if (s_factory) {  // the factory test is over: then the boot item, as at power-on
                    factory_end();
                    uint8_t left = factory_item();  // still stored: left, not passed
                    uint8_t boot = Store_BootItem();
                    if (boot != STORE_NONE && boot != left) run_item(boot);
                }
            }
            Delay_Ms(TICK_MS);
            continue;
        }

        // Outside apps the firmware has no use for packets (an app's, such
        // as the NAMETAG app's name swap): drop them, so none waits for the
        // next app
        infrared_packet_t packet;
        while (infrared_receive_packet(&packet)) {}

        // The buttons: B, C, D and a tap of A (own_keys). B may start an
        // animation app: it runs from the next pass.
        own_keys(buttons, held, !was_outside);
        if (g_app_mode == APP_MODE_APP) {
            outside = true;  // (only an animation app is in the ring)
            Delay_Ms(TICK_MS);
            continue;
        }

        infrared_nec_message_t message;
        while (infrared_receive(&message)) {
            if (message.address != IR_ADDRESS || message.repeat) continue;
            if (message.command == IR_COMMAND_TOP_ON) {
                fill_halves(255, 0);
                g_app_mode = APP_MODE_CUSTOM;
            }
            if (message.command == IR_COMMAND_BOTTOM_ON) {
                fill_halves(0, 255);
                g_app_mode = APP_MODE_CUSTOM;
            }
        }

        if (g_app_mode == APP_MODE_FLASH_PATTERN) {
            if (s_text_plays)
                Nametag_Tick(elapsed_ms);
            else
                PatternPlayer_Tick(elapsed_ms);
        }
        if (g_app_mode == APP_MODE_NAMETAG) {
            if (last_mode != APP_MODE_NAMETAG) Nametag_Start();
            Nametag_Tick(elapsed_ms);
        }
        last_mode = g_app_mode;
        outside = g_app_mode != APP_MODE_APP;

        Delay_Ms(TICK_MS);
    }
}
