// Builds one app for anim_test.c under a prefix: APP_PREFIX_init and _tick
// instead of the static init / tick and the hh_header HH_APP() declares.
// HH_ANIMATION() also sets APP_PREFIX_animation to 1 (HH_APP(): 0).
//   cc -DAPP_PREFIX=ripple -DAPP_FILE='"../../apps/ripple/ripple.c"' -c anim_wrap.c
#include "hhapp.h"
#undef HH_APP
#define CAT2(a, b) a##b
#define CAT(a, b) CAT2(a, b)
#undef HH_ANIMATION
#define HH_APP_FLAGS(i, t, f)                                        \
    void CAT(APP_PREFIX, _init)(const hh_api_t* api) { i(api); }   \
    void CAT(APP_PREFIX, _tick)(uint32_t ms) { t(ms); }            \
    const int CAT(APP_PREFIX, _animation) = (f) == HH_APP_ANIMATION;
#define HH_APP(i, t) HH_APP_FLAGS(i, t, 0)
#define HH_ANIMATION(i, t) HH_APP_FLAGS(i, t, HH_APP_ANIMATION)
#include APP_FILE

#ifdef LIFE  // for the test: the population, and a board that died out
uint32_t life_population(void) { return (uint32_t)population(); }
void life_kill(void) {
    for (int r = 0; r < HH_GRID_H; r++) cells[r] = prev[r] = 0;
}
#endif
