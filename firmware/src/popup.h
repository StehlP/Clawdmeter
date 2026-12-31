#pragma once

// What a button does, shown for a moment over the meters: the brightness and
// volume bars (drag them on a touchscreen), whether the sounds are on, and
// the countdown to power-off. One at a time, on the top layer. Nothing in
// minimal mode, except the countdown.
void popup_brightness(void);     // the level now
void popup_volume(void);
void popup_sounds(void);         // "Sounds on" / "Sounds off"
void popup_power_off(int secs);  // the whole screen, until popup_hide()
void popup_hide(void);
bool popup_brightness_visible(void);
bool popup_volume_visible(void);
// A bar or the countdown is up: taps are for it, not for Clawd.
bool popup_takes_taps(void);
void popup_tick(void);           // take it away once it has been left alone
