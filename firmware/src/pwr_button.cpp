#include "pwr_button.h"

static PwrEvent go(PwrButton* b, PwrState s, uint32_t now, PwrEvent e) {
    b->state = s;
    b->since_ms = now;
    return e;
}

PwrEvent pwr_button_step(PwrButton* b, bool pressed, bool long_pressed, bool released, bool at_once, uint32_t now) {
    const uint32_t in_state = now - b->since_ms;
    switch (b->state) {
    case PWR_ST_COUNTDOWN:
        if (released) return go(b, PWR_ST_IDLE, now, PWR_CANCELLED);
        if (in_state >= PWR_COUNT_MS) return go(b, PWR_ST_LET_GO, now, PWR_COUNTED);
        return PWR_NOTHING;
    case PWR_ST_LET_GO:
        if (released || in_state >= PWR_LET_GO_MS) return go(b, PWR_ST_IDLE, now, PWR_OFF);
        return PWR_NOTHING;
    default:
        break;
    }
    // A press waiting for its second is dropped: this hold is that second.
    if (long_pressed) return go(b, PWR_ST_COUNTDOWN, now, PWR_COUNTING);
    if (b->state == PWR_ST_ONE_PRESS) {
        if (pressed) return go(b, PWR_ST_IDLE, now, PWR_DOUBLE_PRESS);
        if (in_state >= PWR_DOUBLE_MS) return go(b, PWR_ST_IDLE, now, PWR_PRESS);
        return PWR_NOTHING;
    }
    if (!pressed) return PWR_NOTHING;
    if (at_once) return PWR_PRESS;
    return go(b, PWR_ST_ONE_PRESS, now, PWR_NOTHING);
}

int pwr_button_secs_left(const PwrButton* b, uint32_t now) {
    if (b->state != PWR_ST_COUNTDOWN) return 0;
    const uint32_t gone = now - b->since_ms;
    return gone >= PWR_COUNT_MS ? 1 : (int)((PWR_COUNT_MS - gone + 999) / 1000);
}
