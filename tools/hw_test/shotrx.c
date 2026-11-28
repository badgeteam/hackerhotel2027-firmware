// A test app for tools/hw_test (section banana): every shot that passes the
// CRC raises the global brightness by 10 (from 30), so the host can count
// them in the status reply over USB. The last shot's command goes in the
// low bits: brightness = 30 + 10 * count + (command & 7).
#include "hhapp.h"

static const hh_api_t* hh;
static int count;

static void init(const hh_api_t* api) {
    hh = api;
    hh->set_brightness(30);
}

static void tick(uint32_t elapsed_ms) {
    (void)elapsed_ms;
    hh_ir_shot_t s;
    while (hh->ir_receive_shot(&s)) {
        count++;
        hh->set_brightness((uint8_t)(30 + 10 * count + (s.command & 7)));
    }
}

HH_APP(init, tick);
