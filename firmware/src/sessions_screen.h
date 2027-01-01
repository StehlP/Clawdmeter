#pragma once
#include <stddef.h>
#include <stdint.h>
#include <lvgl.h>

#include "data.h"

// The sessions page (pages.h): Clawd in the middle of a black sky, a planet
// for each Claude Code session (sessions.h) with someone at a desk on it, all
// turning slowly around him. It exists once the app has sent its sessions.
//
// He is drawn here, not by the corner mascot, which is covered meanwhile
// (mascot_cover): on his platform, or walking off it and back. The director
// takes him for the big face or a scene (director_takes_clawd) and waits
// until he has left (sessions_clawd_gone), so there is only ever one.
//
// Everything is squares filled as they are drawn, without a buffer of the
// screen, so boards without PSRAM have it too.

void sessions_on_frame(const uint8_t* data, size_t n);   // from the Bluetooth task
void sessions_tick(bool shown);                          // every loop, from pages_tick()

// The latest usage, for the small figures at its foot (SESSIONS_USAGE_5H, _WEEK).
void sessions_usage(const UsageData& u);

bool sessions_present(void);
bool sessions_busy(void);           // one is working or waiting: worth keeping in sight
bool sessions_clawd_gone(void);     // he is off the page

void sessions_build(lv_obj_t* sheet);
void sessions_unbuild(void);        // the sheet is gone
// A tap at x, y: true when it was a planet, whose session the app then opens.
bool sessions_tap(int x, int y);
