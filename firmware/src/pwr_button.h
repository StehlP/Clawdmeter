#pragma once
#include <stdint.h>

// The PWR button on a board that can switch itself off (BoardCaps::power_off):
//   one press       its configured action, once no second press has followed
//   two presses     the panel goes dark until a touch or a button
//   hold            a countdown to power-off; letting go before it ends cancels
// Pure: no Arduino, so it runs in the native tests (test/test_pwr_button).

#define PWR_DOUBLE_MS      350UL    // a second press within this is a double press
#define PWR_COUNT_MS       3000UL   // the countdown, from the long-press edge (~1.5 s in)
// The key is still down when the countdown ends, and a power chip could take
// it for "switch on" again: the power goes when it is let go, or after this.
#define PWR_LET_GO_MS      2000UL

enum PwrEvent {
    PWR_NOTHING,
    PWR_PRESS,          // a single press
    PWR_DOUBLE_PRESS,
    PWR_COUNTING,       // the countdown started
    PWR_CANCELLED,      // let go before it ended
    PWR_COUNTED,        // it ended: go dark, and wait for the key
    PWR_OFF,            // switch off now
};

enum PwrState { PWR_ST_IDLE, PWR_ST_ONE_PRESS, PWR_ST_COUNTDOWN, PWR_ST_LET_GO };

struct PwrButton {
    PwrState state;
    uint32_t since_ms;
};

// One step per loop with the HAL's edges. `at_once`: a press acts without
// waiting for a second one (its bar is on screen, and you are stepping it).
PwrEvent pwr_button_step(PwrButton* b, bool pressed, bool long_pressed, bool released, bool at_once, uint32_t now_ms);

// Whole seconds left of the countdown, 1..3 while it runs.
int pwr_button_secs_left(const PwrButton* b, uint32_t now_ms);
