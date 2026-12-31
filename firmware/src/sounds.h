#pragma once

// The device's own sounds: on or off, and how loud. Changed by the board's
// buttons (BTN_ACT_SOUNDS, BTN_ACT_SOUND_VOLUME) and kept in NVS.
bool sounds_on(void);
void sounds_set_on(bool on);
int  sounds_volume(void);          // percent of the board's own level, VOLUME_MIN..100
// Also switches the sounds on. `save` false while a finger is still moving
// the slider.
void sounds_set_volume(int pct, bool save);

// Play the ding, unless the sounds are off or it's the quiet hours.
void sounds_chime(void);
// Play it soon, once the level stops changing.
void sounds_preview(void);
void sounds_tick(void);
