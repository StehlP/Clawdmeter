#include "sounds.h"

#include <Arduino.h>
#include <Preferences.h>

#include "hal/console.h"
#include "hal/sound_hal.h"
#include "idle.h"
#include "level_step.h"

#define PREVIEW_DELAY_MS 250UL    // after the last change
#define PREVIEW_GAP_MS   1900UL   // a ding in progress can't be restarted

static bool loaded = false;
static bool on = true;
static int  volume = 100;
static bool preview_due = false;
static uint32_t changed_ms = 0, played_ms = 0;

// On first use: the boot ding asks before the other settings are loaded.
static void load(void) {
    if (loaded) return;
    loaded = true;
    Preferences prefs;
    prefs.begin("clawdmeter", true);
    on = prefs.getUChar("snd_on", 1) != 0;
    volume = level_clamp(prefs.getUChar("snd_vol", 100), VOLUME_MIN);
    prefs.end();
}

static void save(const char* key, uint8_t v) {
    Preferences prefs;
    prefs.begin("clawdmeter", false);
    prefs.putUChar(key, v);
    prefs.end();
}

bool sounds_on(void) {
    load();
    return on;
}

void sounds_set_on(bool v) {
    load();
    if (v == on) return;
    on = v;
    if (!on) preview_due = false;
    save("snd_on", on ? 1 : 0);
    device_console().printf("Sounds: %s\n", on ? "on" : "off");
}

int sounds_volume(void) {
    load();
    return volume;
}

void sounds_set_volume(int pct, bool keep) {
    sounds_set_on(true);
    volume = level_clamp(pct, VOLUME_MIN);
    if (!keep) return;
    save("snd_vol", (uint8_t)volume);
    device_console().printf("Sounds: volume %d%%\n", volume);
}

void sounds_chime(void) {
    if (!sounds_on() || idle_in_quiet_hours()) return;
    played_ms = millis();
    sound_hal_chime();
}

void sounds_preview(void) {
    preview_due = true;
    changed_ms = millis();
}

void sounds_tick(void) {
    const uint32_t now = millis();
    if (!preview_due || now - changed_ms < PREVIEW_DELAY_MS || now - played_ms < PREVIEW_GAP_MS) return;
    preview_due = false;
    sounds_chime();
}
