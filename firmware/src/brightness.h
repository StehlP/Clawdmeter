#pragma once
#include <stdint.h>

// User-controlled display brightness in percent, persisted to NVS. A button
// steps it in tens; the bar it brings up (popup.h) takes any level.
// idle owns the actual panel brightness, so this routes the chosen level
// through idle_set_awake_brightness().
void brightness_init(void);                  // load the saved level and apply it
void brightness_step(void);                  // the next ten, saved
void brightness_set(int pct, bool save);     // BRIGHTNESS_MIN..100
int  brightness_get(void);
