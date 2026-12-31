#pragma once
#include <lvgl.h>

// The scenery behind the clock (scenery.h): snow that settles, petals, a sun,
// falling leaves, stars, fireworks and lights, all in square pixels. One
// object under the digits; only the squares that move are redrawn. Nothing on
// a one-bit panel.
// `digits` and `date` are laid out already; `ground`: Clawd's floor is the
// bottom edge of the screen, so snow can settle on it.
void scenery_build(lv_obj_t* sheet, lv_obj_t* digits, lv_obj_t* date, bool ground);
void scenery_unbuild(void);   // the sheet goes: call before it is deleted
void scenery_step(void);      // every tick while the clock is up
