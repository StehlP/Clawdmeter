#pragma once
#include <stdint.h>

// The screens a button set to Next screen (button_action.h) steps through:
// the meters, a large clock with the date, the board's own state (battery,
// Bluetooth, version) and, while the app has a 3D printer set, its print and
// its camera (printer_screen.h): one stop, which a sideways swipe swaps, or two
// without touch. The one shown stays until the next press; an
// alert shows over it, on a sign Clawd holds up (mascot_sign). An opaque sheet over the meters, under the top layer (his face,
// a button's bar, the update screen). Clawd stands on every one, on the bottom
// edge of the screen or on the printer's bar, unless
// a button took him off them (BTN_KIND_CLAWD_PAGES): then the sheet covers him too.
// The sessions page (sessions_screen.h) has him in its middle, drawn by itself.
// None of it in minimal mode.
// Which ones there are is chosen in the app, payload `sc`, a bit each (the
// meters always are), with what is particular to one above them.
#define SCREEN_SESSIONS 0x01
#define SCREEN_CLOCK    0x02
#define SCREEN_BOARD    0x04
#define SCREEN_PRINT    0x08
#define SCREEN_CAMERA   0x10
#define SCREENS_ALL     0x1F
#define SESSIONS_USAGE_5H   0x20   // usage in small at the foot of the sessions page
#define SESSIONS_USAGE_WEEK 0x40
#define SCREENS_MAX     0x7F
#define SCREENS_DEFAULT SCREENS_ALL
enum Page : uint8_t { PAGE_METERS, PAGE_SESSIONS, PAGE_CLOCK, PAGE_BOARD, PAGE_PRINT, PAGE_CAMERA, PAGE_COUNT };

void pages_next(void);
void pages_home(void);      // back to the meters: Clawd asked for by a button, in his seat
Page pages_shown(void);
void pages_set_clawd(bool on);   // Clawd on the other screens; clawd_prefs.cpp keeps it
bool pages_clawd(void);
bool pages_hide_mascot(void);     // the mascot can't be seen on the page shown: nothing to wait for
bool pages_clawd_gone(void);      // the page shown has no Clawd of its own on it (any more)
void pages_rebuild(void);   // the size or the colours changed; call before the screen is cleaned
// The printer and sessions pages take the touches (a swipe, a planet): a tap there is one for Clawd
// only once the finger lifts (director_page_tap). While something prints or a session is
// under way his face doesn't come up over them on its own.
bool pages_take_touch(void);
bool pages_hold_face(void);
void pages_tick(void);      // right before lv_timer_handler(), so nothing raised since shows over it
