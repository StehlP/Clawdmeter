#include "button_press.h"

static PressEvent go(ButtonPress* b, PressState s, uint32_t now, PressEvent e) {
    b->state = s;
    b->since_ms = now;
    return e;
}

PressEvent button_press_step(ButtonPress* b, const PressSetup& setup, const PressInput& in, uint32_t now) {
    const uint32_t in_state = now - b->since_ms;
    switch (b->state) {
    case PRESS_ST_COUNTDOWN:
        if (in.released) return go(b, PRESS_ST_IDLE, now, PRESS_CANCELLED);
        if (in_state >= PRESS_COUNT_MS) return go(b, PRESS_ST_LET_GO, now, PRESS_COUNTED);
        return PRESS_NOTHING;
    case PRESS_ST_LET_GO:
        if (in.released || in_state >= PRESS_LET_GO_MS) return go(b, PRESS_ST_IDLE, now, PRESS_OFF);
        return PRESS_NOTHING;
    default:
        break;
    }
    // A press waiting for its second is dropped: this hold is that second.
    if (in.held) {
        if (setup.counts_down) return go(b, PRESS_ST_COUNTDOWN, now, PRESS_COUNTING);
        return go(b, PRESS_ST_IDLE, now, setup.hold ? PRESS_HELD : PRESS_NOTHING);
    }
    if (b->state == PRESS_ST_ONE) {
        if (in.pressed) return go(b, PRESS_ST_IDLE, now, PRESS_TWO);
        // Down again: a second press on its way, however slow.
        if (in_state >= PRESS_DOUBLE_MS && !in.down) return go(b, PRESS_ST_IDLE, now, PRESS_ONE);
        return PRESS_NOTHING;
    }
    if (!in.pressed) return PRESS_NOTHING;
    if (setup.at_once || !setup.two) return PRESS_ONE;
    return go(b, PRESS_ST_ONE, now, PRESS_NOTHING);
}

int button_press_secs_left(const ButtonPress* b, uint32_t now) {
    if (b->state != PRESS_ST_COUNTDOWN) return 0;
    const uint32_t gone = now - b->since_ms;
    return gone >= PRESS_COUNT_MS ? 1 : (int)((PRESS_COUNT_MS - gone + 999) / 1000);
}
