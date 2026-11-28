// A test app for tools/hw_test (section ir): it sends a NEC frame, a packet,
// a shot and a raw frame, one every 1.5 s, once each, then stays quiet. The
// host reads the badge's own receiver through the raw IR log (USB command
// 0x50) and checks the marks and spaces against these.
#include "hhapp.h"

static const hh_api_t* hh;
static uint32_t t;
static int step;

// Sony-like; the last space keeps the line quiet after the frame
static const uint16_t raw[] = {2400, 600, 1200, 600, 600, 600, 1200, 600, 600, 25000};
// Command 0: a banana that hears it does nothing (no hit, no text)
static const hh_ir_shot_t shot = {0};

static void init(const hh_api_t* api) { hh = api; }

static void tick(uint32_t elapsed_ms) {
    t += elapsed_ms;
    if (step >= 4 || t < 1500u * (unsigned)(step + 1)) return;
    if (step == 0) hh->ir_send(0x00, 0x45), hh->print("IRTX nec\n");
    if (step == 1) hh->ir_send_packet('T', "HELLO", 5), hh->print("IRTX packet\n");
    if (step == 2) hh->ir_send_shot(&shot), hh->print("IRTX shot\n");
    if (step == 3) hh->ir_send_raw(raw, sizeof raw / sizeof *raw, 40000), hh->print("IRTX raw\n");
    step++;
}

HH_APP(init, tick);
