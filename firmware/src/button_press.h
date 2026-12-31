#pragma once
#include <stdint.h>

// Tells one press, two presses and a hold of the same button apart, and runs
// the countdown of a hold that switches the board off. Used by a button with
// a double press or a hold set (`bg`), and by PWR on a board that can switch
// itself off (BoardCaps::power_off). Pure: no Arduino, so it runs in the
// native tests (test/test_button_press).

#define PRESS_DOUBLE_MS   350UL    // a second press within this is a double press
#define PRESS_HOLD_MS     600UL    // held this long is a hold (PWR: its chip decides, ~1.5 s)
#define PRESS_COUNT_MS    3000UL   // the countdown to power-off, from the start of the hold
// The key is still down when the countdown ends, and a power chip could take
// it for "switch on" again: the power goes when it is let go, or after this.
#define PRESS_LET_GO_MS   2000UL

enum PressEvent {
    PRESS_NOTHING,
    PRESS_ONE,
    PRESS_TWO,
    PRESS_HELD,
    PRESS_COUNTING,     // the countdown started
    PRESS_CANCELLED,    // let go before it ended
    PRESS_COUNTED,      // it ended: go dark, and wait for the key
    PRESS_OFF,          // switch off now
};

// What the button is set to.
struct PressSetup {
    bool two;           // a double press does something: one press waits for a second
    bool hold;          // so does a hold
    bool counts_down;   // the hold switches the board off
    bool at_once;       // act on each press: its bar is on screen, and you are stepping it
};

// This loop's edges.
struct PressInput {
    bool pressed;       // a short press ended
    bool held;          // it turned into a hold
    bool released;
    bool down;          // it is down now (where the board can tell)
};

enum PressState { PRESS_ST_IDLE, PRESS_ST_ONE, PRESS_ST_COUNTDOWN, PRESS_ST_LET_GO };

struct ButtonPress {
    PressState state;
    uint32_t   since_ms;
};

PressEvent button_press_step(ButtonPress* b, const PressSetup& setup, const PressInput& in, uint32_t now_ms);

// Whole seconds left of the countdown, 1..3 while it runs.
int button_press_secs_left(const ButtonPress* b, uint32_t now_ms);
