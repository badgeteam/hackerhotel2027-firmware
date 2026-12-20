#include "app_host.h"
#include "app_util.h"
#include <stdio.h>
#include <string.h>
#include "buttons.h"
#include "ch32fun.h"
#include "ch643_ledpwm.h"
#include "debug_output.h"
#include "font.h"
#include "infrared.h"
#include "layout.h"
#include "menu.h"
#include "persist.h"
#include "power.h"
#include "store.h"
#include "standby.h"
#include "uart.h"
#ifdef HH_EMU
#include "emu.h"  // tools/emu: the app runs in an RV32 interpreter there
#endif

static const hh_app_header_t* s_app;  // the running app's header, in app RAM
static bool s_exit;
static uint8_t s_pressed, s_held;
static uint32_t s_millis;  // since the app started, counted in ticks
// The app's name in the store (the persist.h key). A copy: Store_Delete()
// can move the item while the app runs.
static char s_name[STORE_NAME_LEN];

static void api_set(uint16_t slot, uint8_t value) {
    LEDMatrix_SetSlot(slot, value);
}

static uint8_t api_get(uint16_t slot) { return LEDMatrix_GetSlot(slot); }

static uint8_t api_pressed(void) { return s_pressed; }
static uint8_t api_held(void) { return s_held; }

static uint32_t api_millis(void) { return s_millis; }

static bool api_ir_receive(hh_ir_t* message) {
    infrared_nec_message_t m;
    if (!infrared_receive(&m)) return false;
    message->address = m.address;
    message->command = m.command;
    message->repeat = m.repeat;
    return true;
}

static bool api_ir_send_packet(uint8_t type, const void* data, uint8_t length) {
    return infrared_send_packet(type, (const uint8_t*)data, length);
}

// The firmware reads us[] while the frame goes out, after this returns: it
// must be the app's own data (a const table or a global), all of it in the
// app's RAM. An array on the stack (below HH_APP_RAM_BASE) is reused as soon
// as tick() returns, so it is refused.
static bool api_ir_send_raw(const uint16_t* us, uint16_t count, uint32_t carrier_hz) {
#ifndef HH_EMU  // the emulator checks the app's address (tools/emu/app.c)
    uint32_t a = (uint32_t)(uintptr_t)us;
    if ((a & 1) || a < HH_APP_RAM_BASE || a + 2u * count > (uint32_t)(uintptr_t)s_app->bss_end) return false;
#endif
    return infrared_send_raw(us, count, carrier_hz);
}

static bool api_ir_receive_packet(hh_ir_packet_t* packet) {
    infrared_packet_t p;
    if (!infrared_receive_packet(&p)) return false;
    packet->type = p.type;
    packet->length = p.length;
    memcpy(packet->data, p.data, p.length);
    return true;
}

static void api_standby(void) {
    standby();
    buttons_ignore_held();  // the press that woke us is not a press for the app
    s_pressed = 0;
}

static void api_exit(void) { s_exit = true; }

static void api_print(const char* text) { debug_output_write(text, (int)strlen(text)); }

static void api_set_name(const char* name) { Persist_SetName(name, strlen(name)); }
static bool api_load(void* data, unsigned len) { return Persist_LoadApp(s_name, data, len); }
static bool api_save(const void* data, unsigned len) { return Persist_SaveApp(s_name, data, len); }

static int api_draw_text(int x, int y, const char* text, uint8_t value) {
    if (x == HH_CENTER) x = (HH_GRID_W - Text_Width(text)) / 2;
    return Text_Draw(x, y, text, value);
}

static int api_draw_number(int x, int y, int32_t n, uint8_t value) {
    char text[12];
    return api_draw_text(x, y, AppUtil_Decimal(n, text), value);
}

static void api_set_rgb(int index, uint8_t r, uint8_t g, uint8_t b) {
    if (index < 0 || index >= HH_RGB_COUNT) return;
    api_set(layout_rgb[index].r, r);
    api_set(layout_rgb[index].g, g);
    api_set(layout_rgb[index].b, b);
}

static void api_set_linear(uint16_t slot, uint8_t value) { api_set(slot, AppUtil_Linear(layout_gamma, value)); }

static int api_step_brightness(int dir) {
    if (dir) Menu_StepBrightness(dir);
    return Menu_BrightnessLevel();
}

static bool api_ir_receive_shot(hh_ir_shot_t* shot) {
    ir_shot_t s;
    if (!infrared_receive_shot(&s)) return false;
    shot->team = s.team;
    shot->trigger = s.trigger;
    shot->command = s.command;
    shot->parameter = s.parameter;
    return true;
}

static bool api_ir_send_shot(const hh_ir_shot_t* shot) {
    ir_shot_t s = {shot->team, shot->trigger, shot->command, shot->parameter};
    return infrared_send_shot(IrShot_Encode(&s));
}

// Written at once, not a second later: the badge may be unplugged as soon
// as the pass shows
static void api_factory_passed(void) {
    Persist_SetFactoryPassed(true);
    Persist_Flush(PERSIST_SETTLE_MS);
}

// As for api_ir_send_raw: the firmware fills the buffer between ticks
static bool api_uart_open(uint32_t baud, uint8_t format, void* buffer, unsigned size) {
#ifndef HH_EMU
    uint32_t a = (uint32_t)(uintptr_t)buffer, end = (uint32_t)(uintptr_t)s_app->bss_end;
    if (a < HH_APP_RAM_BASE || a > end || size > end - a) return false;
#endif
    return Uart_Open(baud, format, buffer, size);
}

static const hh_api_t s_api = {
    .version = HH_API_VERSION,
    .size = sizeof(hh_api_t),
    .set = api_set,
    .get = api_get,
    .clear = LEDMatrix_Clear,
    .set_brightness = LEDMatrix_SetBrightness,
    .brightness = LEDMatrix_GetBrightness,
    .grid = layout_grid,
    .edge = layout_edge,
    .rgb = layout_rgb,
    .pressed = api_pressed,
    .held = api_held,
    .millis = api_millis,
    .random = AppUtil_Random,
    .ir_send = infrared_send_nec,
    .ir_receive = api_ir_receive,
    .standby = api_standby,
    .exit = api_exit,
    .print = api_print,
    .name = Persist_Name,
    .set_name = api_set_name,
    .load = api_load,
    .save = api_save,
    .draw_text = api_draw_text,
    .text_width = Text_Width,
    .polar = layout_polar,
    .set_rgb = api_set_rgb,
    .set_linear = api_set_linear,
    .sin8 = AppUtil_Sin8,
    .hsv = AppUtil_Hsv,
    .isqrt = AppUtil_Isqrt,
    .atan8 = AppUtil_Atan8,
    .draw_number = api_draw_number,
    .step_brightness = api_step_brightness,
    .ir_send_packet = api_ir_send_packet,
    .ir_receive_packet = api_ir_receive_packet,
    .ir_receive_shot = api_ir_receive_shot,
    .ir_send_shot = api_ir_send_shot,
    .ir_send_raw = api_ir_send_raw,
    .charging = Power_Charging,
    .usb_power = Power_Usb,
    .ir_loopback = infrared_set_loopback,
    .factory_passed = api_factory_passed,
    .uart_open = api_uart_open,
    .uart_close = Uart_Close,
    .uart_read = Uart_Read,
    .uart_write = Uart_Write,
};
_Static_assert(HH_IR_PACKET_MAX == IR_PACKET_DATA_MAX, "hhapp.h and infrared.h agree on the packet size");
_Static_assert(IR_RAW_CARRIER_MIN == 20000 && IR_RAW_CARRIER_MAX == 60000, "hhapp.h gives the raw carrier range");

static bool in_image(uint32_t addr, uint32_t load_end) {
    return addr >= HH_APP_RAM_BASE + sizeof(hh_app_header_t) && addr < load_end;
}

bool AppHost_Check(const hh_app_header_t* h, uint32_t length) {
    uint32_t load_end = (uint32_t)(uintptr_t)h->load_end, bss_end = (uint32_t)(uintptr_t)h->bss_end;
    return h->magic == HH_APP_MAGIC && h->api >= 1 && h->api <= HH_API_VERSION && h->flags == 0 &&
           load_end >= HH_APP_RAM_BASE + sizeof(hh_app_header_t) && load_end - HH_APP_RAM_BASE <= length &&
           bss_end >= load_end && bss_end <= HH_APP_RAM_BASE + HH_APP_RAM_SIZE &&
           in_image((uint32_t)(uintptr_t)h->init, load_end) && in_image((uint32_t)(uintptr_t)h->tick, load_end);
}

bool AppHost_Start(const uint8_t* image, uint32_t length, const char* name) {
    const hh_app_header_t* h = (const hh_app_header_t*)image;
    if (!AppHost_Check(h, length)) return false;
    char* load_end = (char*)(uintptr_t)h->load_end;
    char* bss_end = (char*)(uintptr_t)h->bss_end;
    memcpy((void*)(uintptr_t)HH_APP_RAM_BASE, image, (uint32_t)(uintptr_t)load_end - HH_APP_RAM_BASE);
    memset(load_end, 0, (size_t)(bss_end - load_end));
#ifndef HH_EMU
    // fence.i (the build has no Zifencei, so spelled out): the copy is code now
    __asm__ volatile(".insn i 0x0F, 1, x0, x0, 0" ::: "memory");
#endif

    s_app = (const hh_app_header_t*)HH_APP_RAM_BASE;
    s_exit = false;
    s_pressed = s_held = 0;
    s_millis = 0;
    memcpy(s_name, name, STORE_NAME_LEN);
    g_random = funSysTick32() ^ ESIG->UID0 ^ 0x9E3779B9u;
    if (!g_random) g_random = 1;
    ir_shot_t stale;  // shots from before the app (another app that ignored them) are not for it
    while (infrared_receive_shot(&stale)) {}
    LEDMatrix_Clear();
#ifdef HH_EMU
    if (!emu_app_init(s_app->init, &s_api)) {
        s_app = NULL;
        return false;
    }
#else
    s_app->init(&s_api);
#endif
    return true;
}

bool AppHost_Tick(uint32_t elapsed_ms, uint8_t pressed, uint8_t held) {
    if (!s_app) return false;
    s_pressed = pressed;
    s_held = held;
    s_millis += elapsed_ms;
#ifdef HH_EMU
    if (!emu_app_tick(s_app->tick, elapsed_ms)) return false;  // it faulted or hangs: stop it
#else
    s_app->tick(elapsed_ms);
#endif
    return !s_exit;
}

void AppHost_Stop(void) {
    if (!s_app) return;
    infrared_set_loopback(false);
    Uart_Close();          // its buffer too is in the app's RAM
    infrared_abort_raw();  // its marks and spaces are in the app's RAM
    s_app = NULL;
    LEDMatrix_Clear();
}

bool AppHost_Running(void) { return s_app != NULL; }
