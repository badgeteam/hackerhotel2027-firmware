// SWOOSH keeps animating when the saved name has no glyphs in the badge font.
#include <assert.h>

#include "mock_hh.h"
#include "../../apps/swoosh/swoosh.c"

static void advance_frame(void) {
    mock_ms += FRAME_MS;
    tick(FRAME_MS);
    mock_tick_end();
}

int main(void) {
    init(&mock_api);
    mock_tick_end();
    uint8_t fallback[HH_SLOTS];
    memcpy(fallback, mock_leds, sizeof fallback);

    strcpy(mock_name, "Pascal");
    advance_frame();
    assert(memcmp(mock_leds, fallback, sizeof fallback) != 0);

    const char* blank_names[] = {"李", "   "};
    for (unsigned i = 0; i < sizeof blank_names / sizeof blank_names[0]; i++) {
        strcpy(mock_name, blank_names[i]);
        advance_frame();
        assert(memcmp(mock_leds, fallback, sizeof fallback) == 0);
        advance_frame();
        assert(scene_ms == FRAME_MS);
    }

    strcpy(mock_name, "A李");
    advance_frame();
    assert(memcmp(mock_leds, fallback, sizeof fallback) != 0);
    return 0;
}
