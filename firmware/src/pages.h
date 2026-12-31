#pragma once
#include <stdint.h>

// The screens a button set to Next screen (button_action.h) steps through:
// the meters, a large clock with the date, and the board's own state
// (battery, Bluetooth, version). The one shown stays until the next press or
// an alert. An opaque sheet over the meters and Clawd's seat, under the
// top layer (his face, a button's bar, the update screen).
// None of it in minimal mode.
enum Page : uint8_t { PAGE_METERS, PAGE_CLOCK, PAGE_BOARD, PAGE_COUNT };

void pages_next(void);
void pages_home(void);      // back to the meters: an alert, or Clawd asked for by a button
Page pages_shown(void);
void pages_rebuild(void);   // the size or the colours changed; call before the screen is cleaned
void pages_tick(void);      // right before lv_timer_handler(), so nothing raised since shows over it
